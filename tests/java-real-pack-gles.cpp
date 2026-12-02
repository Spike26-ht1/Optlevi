// Real, externally supplied Java shaderpack compile/link preflight.
// No third-party shader source is included or emitted by this test.
// It does not claim Minecraft scene execution.
#include <algorithm>
#include <array>
#include <cmath>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>
#define STB_IMAGE_IMPLEMENTATION
#include <stb/stb_image.h>
#include "../src/android/ShaderWorldRuntime.cpp"
namespace paths {static std::filesystem::path selfDir(){return std::filesystem::temp_directory_path();}}
#include "../src/ui/OptLeviShaderCatalog.inc"
#include "../src/ui/OptLeviShaderGlesTest.inc"
using namespace modmenu::android::shaderworld;
static GLuint linkPair(std::string const& vs,std::string const& fs,std::string& error){
    auto a=compile(GL_VERTEX_SHADER,vs,error);if(!a)return 0;
    auto b=compile(GL_FRAGMENT_SHADER,fs,error);if(!b){glDeleteShader(a);return 0;}
    auto p=glCreateProgram();glAttachShader(p,a);glAttachShader(p,b);glLinkProgram(p);
    glDeleteShader(a);glDeleteShader(b);
    GLint ok=0;glGetProgramiv(p,GL_LINK_STATUS,&ok);
    if(!ok){error=shaderLog(p,true);glDeleteProgram(p);return 0;}
    return p;
}
// Draw the original BSL programs through the runtime's real shadow,
// G-buffer, deferred and composite implementation. The geometry, texture
// and environment here are controlled test fixtures, not Minecraft data.
// This function is never compiled into the Android mod.
static constexpr int fixtureWidth=160,fixtureHeight=90;
static bool drawBslFixture(unsigned frame,std::array<unsigned char,4>& rgba,std::string& error){
    using modmenu::android::shaderbridge::camera::Matrix;
    const Matrix view{1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1};
    const float near=0.05f,far=128.0f;
    const Matrix proj{1,0,0,0, 0,1,0,0, 0,0,-(far+near)/(far-near),-1,
        0,0,-2*far*near/(far-near),0};
    if(!publishJavaCamera({0,64,0},view,proj,error)||
       !beginJavaFrame(fixtureWidth,fixtureHeight,error)||!publishNativeBiome("minecraft:plains",error))return false;
    std::vector<WorldUniform> values;
    auto real=[&](char const* name,float value){
        WorldUniform v;v.name=name;v.glType=GL_FLOAT;v.floats[0]=value;values.push_back(v);
    };
    auto integer=[&](char const* name,int value){
        WorldUniform v;v.name=name;v.glType=GL_INT;v.ints[0]=value;values.push_back(v);
    };
    real("sunAngle",0.25f);real("rainStrength",0);real("thunderStrength",0);
    // Test the same explicit outdoor input helper used on Android.
    // Supply one real fixture value to verify it is not overwritten.
    real("nightVision",0.125f);real("wetness",0);
    integer("worldTime",6000);integer("worldDay",0);integer("moonPhase",0);
    integer("blockEntityId",-1);
    if(!publishWorldUniforms(values,error))return false;
    std::string assumed;
    if(!publishControlledOutdoorInputs(assumed,error))return false;
    auto measuredNightVision=named(depthFrame.uniforms,"nightVision");
    auto eyes=named(depthFrame.uniforms,"eyeBrightnessSmooth");
    if(!measuredNightVision||measuredNightVision->floats[0]!=0.125f||!eyes||eyes->ints[0]!=0||eyes->ints[1]!=240||
       assumed.find("nightVision")!=std::string::npos){
        error="Controlled outdoor helper overwrote native input or failed to supply test inputs";return false;
    }
    // An opaque stone face and an adjacent translucent water face are
    // independently mapped through the Java material and attribute ABI.
    auto face=[](std::string name,float x0,float x1,float z){
        TerrainQuad quad;quad.canonicalName=std::move(name);
        quad.center={(x0+x1)*0.5f,0,z-0.5f};
        const float coords[4][3]={{x0,-1.0f,z},{x1,-1.0f,z},{x1,1.0f,z},{x0,1.0f,z}};
        for(unsigned i=0;i<4;++i){
            auto& v=quad.vertices[i];v.position={coords[i][0],coords[i][1],coords[i][2]};
            v.color={1,1,1,1};v.packedUV={i==0||i==3?0.125f:0.375f,i<2?0.125f:0.375f};
            v.packedLight=15.0f/65535.0f;
        }
        return quad;
    };
    // Exercise the SAME native provider transaction intended for the game,
    // with a real reflected packed RenderChunk-shaped VAO and CPU producer.
    // Geometry and uniforms remain controlled host fixture data.
    struct Packed {float p[3];std::uint8_t c[4];std::uint16_t uv[2],light[2];};
    static_assert(sizeof(Packed)==24);
    GLuint native=linkPair(R"GLSL(#version 300 es
layout(location=0) in vec3 a_position;
layout(location=1) in vec4 a_color0;
layout(location=2) in vec2 a_texcoord0;
layout(location=3) in vec2 a_texcoord1;
out vec4 v;
void main(){gl_Position=vec4(a_position,1.0);v=a_color0+vec4(a_texcoord0,a_texcoord1);}
)GLSL",R"GLSL(#version 300 es
precision highp float;
in vec4 v;uniform sampler2D s_MatTexture;out vec4 color;
void main(){color=texture(s_MatTexture,v.xy)+v;}
)GLSL",error);
    if(!native)return false;
    GLuint atlas=0,vao[2]{},vbo[2]{},ebo[2]{};
    std::uint64_t ticket=0,token=0;
    auto* api=optlevi_get_world_api_v1();
    auto cleanup=[&](bool ok){
        if(!ok&&error.empty())error=api->last_error();
        if(token&&!nativeFrame.finished)api->abort_frame(token);
        if(ticket)optlevi_async_cancel_v1(ticket);
        if(token){
            // The provider owns translated buffers independently of the
            // original VAOs, until presentation or abort.
            for(unsigned i=0;i<2;++i)api->release_batch(i+1,1);
        }
        glUseProgram(0);glBindVertexArray(0);glBindBuffer(GL_ARRAY_BUFFER,0);
        glDeleteVertexArrays(2,vao);glDeleteBuffers(2,vbo);glDeleteBuffers(2,ebo);
        glDeleteTextures(1,&atlas);glDeleteProgram(native);
        return ok;
    };
    glGenTextures(1,&atlas);glActiveTexture(GL_TEXTURE0);glBindSampler(0,0);
    glBindTexture(GL_TEXTURE_2D,atlas);
    const unsigned char stoneTexels[16]={150,140,110,255,130,120,100,255,160,150,120,255,120,110,90,255};
    const unsigned char blueTexels[16]={20,50,230,255,10,40,210,255,20,60,240,255,10,30,200,255};
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,2,2,0,GL_RGBA,GL_UNSIGNED_BYTE,frame%2==0?stoneTexels:blueTexels);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    glUseProgram(native);glUniform1i(glGetUniformLocation(native,"s_MatTexture"),0);
    namespace mirror=modmenu::android::shaderbridge::buffermirror;
    const auto ctx=eglGetCurrentContext();
    const auto ctxKey=reinterpret_cast<std::uintptr_t>(ctx);
    mirror::mirror.configure(true);mirror::mirror.beginFrame(ctxKey,true);
    collectObservedBufferSnapshots(ctx);
    const std::array<TerrainQuad,2> quads{face("minecraft:stone",-2.0f,2.0f,-3.0f),
                                           face("minecraft:water",0.0f,1.5f,-2.0f)};
    const std::uint16_t indices[]={0,1,2,0,2,3};
    glGenVertexArrays(2,vao);glGenBuffers(2,vbo);glGenBuffers(2,ebo);
    for(unsigned mesh=0;mesh<2;++mesh){
        Packed vertices[4]{};
        for(unsigned i=0;i<4;++i){
            auto const& src=quads[mesh].vertices[i];auto& dst=vertices[i];
            std::copy(src.position.begin(),src.position.end(),dst.p);
            std::fill_n(dst.c,4,255);
            for(unsigned k=0;k<2;++k)dst.uv[k]=std::uint16_t(std::lround(src.packedUV[k]*65535));
            dst.light[1]=15;
        }
        glBindVertexArray(vao[mesh]);glBindBuffer(GL_ARRAY_BUFFER,vbo[mesh]);
        glBufferData(GL_ARRAY_BUFFER,sizeof(vertices),vertices,GL_STATIC_DRAW);
        glVertexAttribPointer(0,3,GL_FLOAT,GL_FALSE,sizeof(Packed),nullptr);
        glVertexAttribPointer(1,4,GL_UNSIGNED_BYTE,GL_TRUE,sizeof(Packed),reinterpret_cast<void*>(offsetof(Packed,c)));
        glVertexAttribPointer(2,2,GL_UNSIGNED_SHORT,GL_TRUE,sizeof(Packed),reinterpret_cast<void*>(offsetof(Packed,uv)));
        glVertexAttribPointer(3,2,GL_UNSIGNED_SHORT,GL_TRUE,sizeof(Packed),reinterpret_cast<void*>(offsetof(Packed,light)));
        for(unsigned k=0;k<4;++k)glEnableVertexAttribArray(k);
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,ebo[mesh]);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER,sizeof(indices),indices,GL_STATIC_DRAW);
        mirror::mirror.allocation(ctxKey,vbo[mesh],sizeof(vertices),vertices);
        mirror::mirror.allocation(ctxKey,ebo[mesh],sizeof(indices),indices);
    }
    // Move the fixture world data through the actual owned async inputs ABI.
    std::vector<OptLeviUniformV1> frameUniforms;
    for(auto const& u:depthFrame.uniforms){
        bool camera=false;
        for(auto n:{"cameraPosition","cameraPositionInt","cameraPositionFract","gbufferModelView",
            "gbufferModelViewInverse","gbufferProjection","gbufferProjectionInverse","eyeAltitude","near","far"})
            camera|=u.name==n;
        if(camera)continue;
        OptLeviUniformV1 v{};v.name=u.name.c_str();v.gl_type=u.glType;
        std::copy_n(u.floats.begin(),16,v.floats);std::copy_n(u.ints.begin(),4,v.ints);
        frameUniforms.push_back(v);
    }
    OptLeviAsyncFrameInputsV1 inputs{};inputs.struct_size=sizeof(inputs);
    inputs.eye[1]=64;std::copy(view.begin(),view.end(),inputs.view);
    std::copy(proj.begin(),proj.end(),inputs.projection);inputs.native_biome="minecraft:plains";
    inputs.uniform_count=std::uint32_t(frameUniforms.size());inputs.uniforms=frameUniforms.data();
    OptLeviUniformV1 uniforms[3]{};
    uniforms[0].name="optTextureMatrix0";uniforms[0].gl_type=GL_FLOAT_MAT4;
    std::copy(view.begin(),view.end(),uniforms[0].floats);
    uniforms[1].name="optTextureMatrix1";uniforms[1].gl_type=GL_FLOAT_MAT4;
    const Matrix lightMatrix{1.f/256,0,0,0,0,1.f/256,0,0,0,0,1,0,8.f/256,8.f/256,0,1};
    std::copy(lightMatrix.begin(),lightMatrix.end(),uniforms[1].floats);
    uniforms[2].name="atlasSize";uniforms[2].gl_type=GL_INT_VEC2;
    uniforms[2].ints[0]=uniforms[2].ints[1]=2;
    const OptLeviSamplerV1 samplers[]={{"s_MatTexture","optGeometryAtlas"},{"s_MatTexture","tex"}};
    OptLeviFaceV1 metadata[2]{};
    OptLeviPackedDrawV1 draws[2]{};
    for(unsigned i=0;i<2;++i){
        metadata[i].block=quads[i].canonicalName.c_str();
        std::copy(quads[i].center.begin(),quads[i].center.end(),metadata[i].center);
        auto& d=draws[i];d.struct_size=sizeof(d);d.batch_key=i+1;d.revision=1;
        d.light_component=1;std::fill_n(d.scale,3,1.f);
        d.faces=&metadata[i];d.face_count=1;d.uniforms=uniforms;d.uniform_count=3;
        d.samplers=samplers;d.sampler_count=2;
    }
    // Hand is explicitly empty for this terrain fixture; no fake hand/sky.
    const uint32_t counts[]={1,1,1,0,1};
    const unsigned phases[]={0,1,2,4},meshes[]={0,1,0,1};
    const char* programs[]={"shadow","shadow","gbuffers_terrain","gbuffers_water"};
    bool produced=false;
    std::thread producer([&]{
        produced=optlevi_async_begin_v1(counts,&ticket)&&optlevi_async_set_frame_inputs_v1(ticket,&inputs);
        for(unsigned i=0;i<4&&produced;++i){
            OptLeviAsyncCommandV1 c{};c.struct_size=sizeof(c);c.phase=phases[i];
            c.kind=OPTLEVI_ASYNC_BOUND_PACKED;c.command_id=i+1;c.material_revision=1;
            c.java_program=programs[i];c.bound_packed=&draws[meshes[i]];
            produced=optlevi_async_record_v1(ticket,&c);
        }
        produced=produced&&optlevi_async_close_v1(ticket);
    });producer.join();
    if(!produced){error="Original BSL packed async manifest rejected";return cleanup(false);}
    const float fog[]={0.2f,0.4f,0.6f,1};
    if(!optlevi_async_attach_v1(ticket,fixtureWidth,fixtureHeight,fog,&token))return cleanup(false);
    ticket=0;
    if(!nativeProviderOwnsFrame()){error="Provider failed to take frame ownership";return cleanup(false);}
    glBindFramebuffer(GL_FRAMEBUFFER,0);glViewport(0,0,fixtureWidth,fixtureHeight);
    glDisable(GL_CULL_FACE);glDisable(GL_STENCIL_TEST);glDisable(GL_SCISSOR_TEST);
    glDisable(GL_POLYGON_OFFSET_FILL);glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);glDisable(GL_RASTERIZER_DISCARD);
    glEnable(GL_DEPTH_TEST);glDepthFunc(GL_LEQUAL);glDepthRangef(0,1);
    glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
    glBlendEquationSeparate(GL_FUNC_ADD,GL_FUNC_ADD);
    glBlendFuncSeparate(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA,GL_ONE,GL_ONE_MINUS_SRC_ALPHA);
    // Execute out of Java phase order, exactly as an asynchronous backend
    // may do. The manifest must restore the explicit semantic ordering.
    for(unsigned i:{2u,0u,3u,1u}){
        glBindVertexArray(vao[meshes[i]]);
        if(phases[i]==4){glEnable(GL_BLEND);glDepthMask(GL_FALSE);}
        else{glDisable(GL_BLEND);glDepthMask(GL_TRUE);}
        OptLeviAsyncDrawV1 actual{sizeof(actual),native,GL_UNSIGNED_SHORT,6,0,1,0,0};
        if(!optlevi_async_arm_draw_v1(token,i+1,1,&actual)||
           !consumeArmedNativeDraw(native,GL_TRIANGLES,6,0,1,GL_UNSIGNED_SHORT,0,0)||nativeFrame.failed)
            return cleanup(false);
    }
    // Original packed buffers can disappear after translation. Only the
    // provider's owned meshes and borrowed atlas remain for presentation.
    glBindVertexArray(0);glDeleteVertexArrays(2,vao);glDeleteBuffers(2,vbo);glDeleteBuffers(2,ebo);
    std::fill_n(vao,2,0);std::fill_n(vbo,2,0);std::fill_n(ebo,2,0);
    bool ok=optlevi_async_finish_v1(token,0)!=0;
    if(ok){
        glBindFramebuffer(GL_READ_FRAMEBUFFER,0);
        glReadPixels(fixtureWidth*9/32,fixtureHeight/2,1,1,GL_RGBA,GL_UNSIGNED_BYTE,rgba.data());
        if(glGetError()!=GL_NO_ERROR){error="Original BSL final provider readback failed";ok=false;}
        else if(rgba[0]==0&&rgba[1]==0&&rgba[2]==0){error="Original BSL provider rendered black";ok=false;}
        else std::cout<<"Original BSL packed async frame "<<frame<<" final pixel: "<<int(rgba[0])<<","<<int(rgba[1])<<","<<int(rgba[2])<<"\n";
    }
    return cleanup(ok);
}

// The fixture explicitly completes the host GPU queue between frames.
// The production observed path itself uses only zero-timeout fence polling.
static bool testObservedSnapshots(std::string& error){
    namespace mirror=modmenu::android::shaderbridge::buffermirror;
    auto ctx=eglGetCurrentContext();
    auto key=reinterpret_cast<std::uintptr_t>(ctx);
    GLint oldVao=0,oldVbo=0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING,&oldVao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING,&oldVbo);
    GLuint vao=0,vbo=0,ebo=0;
    glGenVertexArrays(1,&vao);glBindVertexArray(vao);
    glGenBuffers(1,&vbo);glBindBuffer(GL_ARRAY_BUFFER,vbo);
    struct Vertex{std::uint16_t pos[4];std::uint8_t color[4];std::uint16_t uv[2],light[2];};
    const Vertex vertices[]={
        {{0xbc00,0xbc00,0,0x3c00},{150,140,130,255},{6554,6554},{0,15}},
        {{0x3c00,0xbc00,0,0x3c00},{150,140,130,255},{13107,6554},{0,15}},
        {{0x3c00,0x3c00,0,0x3c00},{150,140,130,255},{13107,13107},{0,15}},
        {{0xbc00,0x3c00,0,0x3c00},{150,140,130,255},{6554,13107},{0,15}}
    };
    glBufferData(GL_ARRAY_BUFFER,sizeof(vertices),vertices,GL_STATIC_DRAW);
    glVertexAttribPointer(0,4,GL_HALF_FLOAT,GL_FALSE,sizeof(Vertex),reinterpret_cast<void*>(offsetof(Vertex,pos)));
    glVertexAttribPointer(1,4,GL_UNSIGNED_BYTE,GL_TRUE,sizeof(Vertex),reinterpret_cast<void*>(offsetof(Vertex,color)));
    glVertexAttribPointer(2,2,GL_UNSIGNED_SHORT,GL_TRUE,sizeof(Vertex),reinterpret_cast<void*>(offsetof(Vertex,uv)));
    glVertexAttribPointer(3,2,GL_UNSIGNED_SHORT,GL_TRUE,sizeof(Vertex),reinterpret_cast<void*>(offsetof(Vertex,light)));
    for(unsigned i=0;i<4;++i)glEnableVertexAttribArray(i);
    glGenBuffers(1,&ebo);glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,ebo);
    const std::uint16_t indices[]={0,1,2,0,2,3};
    glBufferData(GL_ELEMENT_ARRAY_BUFFER,sizeof(indices),indices,GL_STATIC_DRAW);
    mirror::mirror.configure(true);mirror::mirror.beginFrame(key,true);
    collectObservedBufferSnapshots(ctx);
    auto finish=[&](bool ok){
        mirror::mirror.beginFrame(key,false);collectObservedBufferSnapshots(ctx);
        mirror::mirror.configure(false);
        glBindVertexArray(GLuint(oldVao));glBindBuffer(GL_ARRAY_BUFFER,GLuint(oldVbo));
        glDeleteVertexArrays(1,&vao);glDeleteBuffers(1,&vbo);glDeleteBuffers(1,&ebo);
        return ok;
    };
    PackedTerrainSource source;source.position=0;source.color=1;source.uv=2;source.light=3;
    source.indexType=GL_UNSIGNED_SHORT;source.scale={1,1,1};
    std::vector<std::array<mesh::NativeVertex,4>> faces;
    if(readPackedTerrainFaces(source,1,faces,error,true)||pendingSnapshots.size()!=1){
        error="Uncached native EBO did not defer its snapshot";return finish(false);
    }
    glFinish();collectObservedBufferSnapshots(ctx);
    if(readPackedTerrainFaces(source,1,faces,error,true)||pendingSnapshots.size()!=1){
        error="Uncached native VBO did not defer its snapshot";return finish(false);
    }
    glFinish();collectObservedBufferSnapshots(ctx);
    if(!readPackedTerrainFaces(source,1,faces,error,true)||faces.size()!=1||
       faces[0][0].position!=mesh::V3{-1,-1,0}||
       std::abs(faces[0][0].packedLight-15.0f/65535.0f)>1e-7f){
        error="Asynchronous packed terrain reconstruction failed: "+error;return finish(false);
    }
    // A write after scheduling must make the in-flight copy ineligible.
    mirror::mirror.invalidate(vbo);
    if(readPackedTerrainFaces(source,1,faces,error,true)||pendingSnapshots.size()!=1){
        error="Invalidated native VBO did not defer";return finish(false);
    }
    mirror::mirror.invalidate(vbo);glFinish();collectObservedBufferSnapshots(ctx);
    std::vector<unsigned char> stale;
    if(mirror::mirror.read(key,vbo,0,sizeof(vertices),stale)){
        error="Stale async native copy survived mutation";return finish(false);
    }
    // An actual observed CPU upload supplies the data without staging.
    mirror::mirror.allocation(key,vbo,sizeof(vertices),vertices);
    if(!readPackedTerrainFaces(source,1,faces,error,true)||!pendingSnapshots.empty()){
        error="Observed CPU upload did not avoid staging";return finish(false);
    }
    // Run the generic live decoder against the same real VAO and EBO,
    // with actual active native-style inputs, not synthetic reflection.
    GLuint program=linkPair(R"GLSL(#version 300 es
layout(location=0) in vec4 a_position;
layout(location=1) in vec4 a_color0;
layout(location=2) in vec2 a_texcoord0;
layout(location=3) in vec2 a_texcoord1;
out vec4 v;
void main(){gl_Position=a_position;v=a_color0+vec4(a_texcoord0,a_texcoord1);}
)GLSL",R"GLSL(#version 300 es
precision highp float;
in vec4 v;out vec4 color;void main(){color=v;}
)GLSL",error);
    if(!program)return finish(false);
    GLint previousProgram=0;glGetIntegerv(GL_CURRENT_PROGRAM,&previousProgram);glUseProgram(program);
    namespace lm=modmenu::android::shaderbridge::livemesh;
    using modmenu::android::shaderbridge::materialcontract::Family;
    lm::Mesh decoded;
    bool recognized=recognizeNativeMesh(program,Family::Terrain,GL_TRIANGLES,6,0,1,
        GL_UNSIGNED_SHORT,0,0,decoded,error);
    bool geometry=recognized&&decoded.vertexCount()==4&&decoded.indices==std::vector<std::uint32_t>({0,1,2,0,2,3})&&
        decoded.find("a_position")&&decoded.find("a_position")->values[0][0]==-1.0&&
        decoded.find("a_color0")&&std::abs(decoded.find("a_color0")->values[0][0]-150.0/255)<1e-9&&
        decoded.find("a_texcoord1")&&std::abs(decoded.find("a_texcoord1")->values[0][1]-15.0/65535)<1e-9;
    mirror::mirror.invalidate(vbo);
    bool rejected=!recognizeNativeMesh(program,Family::Terrain,GL_TRIANGLES,6,0,1,
        GL_UNSIGNED_SHORT,0,0,decoded,error);
    glUseProgram(GLuint(previousProgram));glDeleteProgram(program);
    if(!geometry||!rejected){error="Live VAO mesh recognition or stale revision rejection failed: "+error;return finish(false);}
    std::cout<<"Live mesh recognition: real VAO/EBO, 4 vertices, 2 triangles, 4 typed streams, invalidation OK\n";
    std::cout<<"Native buffer snapshot regression: deferred index + vertex copies, stale rejection, CPU upload cache hit OK\n";
    error.clear();return finish(true);
}
// Regression for the observed-path immutable GPU mesh cache. The fixture
// passes real translated data, never uses a native GL name as identity.
static bool testObservedMeshCache(std::string& error){
    mesh::JavaVertex a{},b{},c{},d{};
    a.position={0,0,0,1};b.position={1,0,0,1};c.position={1,1,0,1};d.position={0,1,0,1};
    std::vector<mesh::JavaVertex> vertices{a,b,c,d};
    const std::vector<std::uint32_t> indices{0,1,2,0,2,3};
    CachedTerrainMesh first{},same{},changed{},maskChange{};
    bool retained=false;
    auto fail=[&](const char* reason){error=reason;clearTerrainMeshes(true);return false;};
    if(!acquireObservedMesh(vertices,indices,0x1ff,1,first,retained,error)||!retained)
        return fail("Initial observed mesh was not retained");
    if(!acquireObservedMesh(vertices,indices,0x1ff,2,same,retained,error)||
       !retained||first.vao!=same.vao||observedMeshHits!=1)
        return fail("Unchanged translated geometry was uploaded again");
    vertices[0].entity[0]=123.0f;
    if(!acquireObservedMesh(vertices,indices,0x1ff,2,changed,retained,error)||
       !retained||changed.vao==first.vao)
        return fail("Changed material reused stale geometry");
    if(!acquireObservedMesh(vertices,indices,0xdf,2,maskChange,retained,error)||
       !retained||maskChange.vao==changed.vao)
        return fail("Different attribute mask reused incompatible VAO");
    if(observedMeshCache.size()!=3||observedMeshMisses!=3||
       observedMeshCacheBytes!=terrainMeshBytes||!glIsVertexArray(first.vao))
        return fail("Observed mesh cache accounting or frame pinning failed");
    clearTerrainMeshes(true);
    if(observedMeshCacheBytes||terrainMeshBytes||!observedMeshCache.empty()||
       glIsVertexArray(first.vao)||glIsVertexArray(changed.vao))
        return fail("Observed mesh resources survived invalidation");
    std::cout<<"Observed GPU mesh cache: reuse, material/mask invalidation, cleanup OK\n";
    return true;
}
static bool testBoundSurfaceFrame(std::string& error,bool asynchronous=false){
    namespace mirror=modmenu::android::shaderbridge::buffermirror;
    // Separate original fixture sources from the real BSL pack: verifies
    // provider acquisition, instance transform, GPU ownership and presentation.
    requestDisable();beforeSwap(fixtureWidth,fixtureHeight);
    Pass pass;
    pass.name="bound_surface_final";pass.finalPass=true;pass.targets={0};pass.colorFormats={{0,"RGBA8"}};
    pass.fragment=R"GLSL(#version 300 es
precision highp float;
in vec2 vTexCoord;
uniform sampler2D colortex0;
out vec4 color;
void main(){color=texture(colortex0,vTexCoord);}
)GLSL";
    GeometryProgram g;g.name="gbuffers_entities";
    g.vertex=R"GLSL(#version 300 es
in vec4 optPosition;
in vec4 optColor;
out vec4 v;
void main(){gl_Position=optPosition;v=optColor;}
)GLSL";
    g.fragment=R"GLSL(#version 300 es
precision highp float;
in vec4 v;
uniform vec4 AsyncTint;
layout(location=0) out vec4 optRouteTarget0;
void main(){optRouteTarget0=mix(v,AsyncTint,0.75);}
)GLSL";
    pass.geometryPrograms.push_back(g);
    requestPipeline({pass},"Bound surface integration fixture");beforeSwap(fixtureWidth,fixtureHeight);
    GLuint native=linkPair(R"GLSL(#version 300 es
layout(location=0) in vec3 a_position;
layout(location=1) in vec4 a_color0;
layout(location=2) in vec4 i_data1;
layout(location=3) in vec4 i_data2;
layout(location=4) in vec4 i_data3;
out vec4 v;
void main(){
    vec4 p=vec4(a_position,1.0);
    gl_Position=vec4(dot(i_data1,p),dot(i_data2,p),dot(i_data3,p),1.0);v=a_color0;
}
)GLSL",R"GLSL(#version 300 es
precision highp float;
in vec4 v;out vec4 color;void main(){color=v;}
)GLSL",error);
    if(!native)return false;
    GLuint vao=0,vbo=0,instances=0;
    glGenVertexArrays(1,&vao);glBindVertexArray(vao);
    glGenBuffers(1,&vbo);glBindBuffer(GL_ARRAY_BUFFER,vbo);
    struct V {float position[3],color[4];};
    V vertices[]={{{-0.9f,-0.9f,0},{1,0,0,1}},{{0.9f,-0.9f,0},{1,0,0,1}},{{0,0.9f,0},{1,0,0,1}}};
    glBufferData(GL_ARRAY_BUFFER,sizeof(vertices),vertices,GL_STATIC_DRAW);
    glVertexAttribPointer(0,3,GL_FLOAT,GL_FALSE,sizeof(V),nullptr);
    glVertexAttribPointer(1,4,GL_FLOAT,GL_FALSE,sizeof(V),reinterpret_cast<void*>(offsetof(V,color)));
    glEnableVertexAttribArray(0);glEnableVertexAttribArray(1);
    const float rows[2][12]={{1,0,0,0,0,1,0,0,0,0,1,0},{1,0,0,2,0,1,0,0,0,0,1,0}};
    glGenBuffers(1,&instances);glBindBuffer(GL_ARRAY_BUFFER,instances);
    glBufferData(GL_ARRAY_BUFFER,sizeof(rows),rows,GL_STATIC_DRAW);
    for(unsigned i=0;i<3;++i){
        glVertexAttribPointer(2+i,4,GL_FLOAT,GL_FALSE,48,reinterpret_cast<void*>(std::uintptr_t(i*16)));
        glVertexAttribDivisor(2+i,1);glEnableVertexAttribArray(2+i);
    }
    auto ctx=eglGetCurrentContext();auto key=reinterpret_cast<std::uintptr_t>(ctx);
    mirror::mirror.configure(true);mirror::mirror.beginFrame(key,true);collectObservedBufferSnapshots(ctx);
    mirror::mirror.allocation(key,vbo,sizeof(vertices),vertices);
    mirror::mirror.allocation(key,instances,sizeof(rows),rows);
    glUseProgram(native);glBindFramebuffer(GL_FRAMEBUFFER,0);
    glDisable(GL_BLEND);glDisable(GL_CULL_FACE);glDisable(GL_SCISSOR_TEST);glDisable(GL_STENCIL_TEST);
    glEnable(GL_DEPTH_TEST);glDepthMask(GL_TRUE);glDepthFunc(GL_LEQUAL);glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
    glDepthRangef(0,1);glViewport(0,0,fixtureWidth,fixtureHeight);
    const auto* api=optlevi_get_world_api_v1();
    namespace material=modmenu::android::shaderbridge::nativematerial;
    if(asynchronous)material::registry.worldChanged(1,1); // isolated host fixture only
    std::uint64_t token=0;
    auto finish=[&](bool ok){
        if(!ok&&error.empty())error=api->last_error();
        if(token&&!nativeFrame.finished)api->abort_frame(token);
        mirror::mirror.beginFrame(key,false);collectObservedBufferSnapshots(ctx);mirror::mirror.configure(false);
        glUseProgram(0);glBindVertexArray(0);glBindBuffer(GL_ARRAY_BUFFER,0);
        glDeleteVertexArrays(1,&vao);glDeleteBuffers(1,&vbo);glDeleteBuffers(1,&instances);glDeleteProgram(native);
        beforeSwap(fixtureWidth,fixtureHeight);requestDisable();beforeSwap(fixtureWidth,fixtureHeight);
        if(asynchronous)material::registry.worldChanged(0,0);
        return ok;
    };
    const float fog[]={0,0,0,1};
    if(!asynchronous&&(!api->begin_frame(fixtureWidth,fixtureHeight,fog,&token)||
       !api->seal_phase(token,OPTLEVI_SHADOW_OPAQUE)||!api->seal_phase(token,OPTLEVI_SHADOW_TRANSLUCENT)))return finish(false);
    OptLeviBoundSurfaceV1 draw{};
    draw.struct_size=sizeof(draw);draw.native_program=native;draw.count=3;draw.instances=2;
    draw.transform=OPTLEVI_BOUND_INSTANCE_ROWS;draw.attributes=OPTLEVI_SURFACE_POSITION|OPTLEVI_SURFACE_COLOR;
    draw.java_program="gbuffers_entities";draw.uv_scale_offset[0]=draw.uv_scale_offset[1]=1;
    OptLeviUniformV1 tint{};tint.name="AsyncTint";tint.gl_type=GL_FLOAT_VEC4;tint.floats[0]=tint.floats[3]=1;
    draw.uniforms=&tint;draw.uniform_count=1;
    if(asynchronous){
        const uint32_t expected[]={0,0,2,0,0};
        std::uint64_t ticket=0;bool produced=false;
        std::thread producer([&]{
            OptLeviAsyncCommandV1 cmd{sizeof(cmd),2,OPTLEVI_ASYNC_BOUND_SURFACE,1,102,9,"gbuffers_entities",&draw};
            produced=optlevi_async_begin_v1(expected,&ticket)&&optlevi_async_record_v1(ticket,&cmd);
            cmd.sequence=0;cmd.command_id=101;tint.floats[0]=0;tint.floats[1]=1;
            produced=produced&&optlevi_async_record_v1(ticket,&cmd)&&optlevi_async_close_v1(ticket);
            tint.floats[0]=tint.floats[1]=0;tint.floats[2]=1; // prove deep-copy ownership
        });producer.join();
        if(!produced){error="Async fixture manifest production failed";return finish(false);}
        if(!optlevi_async_attach_v1(ticket,fixtureWidth,fixtureHeight,fog,&token))return finish(false);
        OptLeviAsyncDrawV1 actual{sizeof(actual),native,0,3,0,2,0,0};
        // Commands execute in reverse producer sequence. The Java frame
        // reorders spans, retaining the per-command instance order.
        if(!optlevi_async_arm_draw_v1(token,102,9,&actual)||
           !consumeArmedNativeDraw(native,GL_TRIANGLES,3,0,2,0,0,0)||nativeFrame.failed||
           !optlevi_async_arm_draw_v1(token,101,9,&actual)||
           !consumeArmedNativeDraw(native,GL_TRIANGLES,3,0,2,0,0,0)||nativeFrame.failed)
            return finish(false);
        if(nativeFrame.asyncSpans.size()!=2||nativeFrame.asyncSpans[0].sequence!=1||
           nativeFrame.asyncSpans[1].sequence!=0){error="Async arrival order not captured";return finish(false);}
    }else if(!optlevi_submit_bound_surface_v1(token,OPTLEVI_OPAQUE,&draw))return finish(false);
    if(nativeFrame.scene.opaque.size()!=(asynchronous?4u:2u)||nativeFrame.ownedSurfaces.size()!=(asynchronous?4u:2u)){
        error="Bound surface instance expansion did not submit both actual meshes";return finish(false);
    }
    GLuint owned=nativeFrame.ownedSurfaces[0].vao;
    if(asynchronous){if(!optlevi_async_finish_v1(token,0))return finish(false);}
    else if(!api->seal_phase(token,OPTLEVI_OPAQUE)||!api->seal_phase(token,OPTLEVI_HAND)||
       !api->seal_phase(token,OPTLEVI_TRANSLUCENT)||!api->finish_frame(token,0))return finish(false);
    std::array<unsigned char,4> pixel{};
    glBindFramebuffer(GL_READ_FRAMEBUFFER,0);
    glReadPixels(fixtureWidth/2,fixtureHeight/2,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel.data());
    if(glGetError()!=GL_NO_ERROR||pixel[0]<240||pixel[1]>10||pixel[2]>10||
       glIsVertexArray(owned)||!nativeFrame.ownedSurfaces.empty()){
        error="Bound surface final pixels or owned GPU cleanup invalid";return finish(false);
    }
    std::cout<<(asynchronous?"Async producer/consumer mesh manifest: reverse execution order -> verified Java phase order -> final pixel OK\n":"Bound native instance mesh: two real VAO instances -> phase transaction -> final pixel and ownership OK\n");
    return finish(true);
}
// Use the actual imported Deferred Probe, not a synthetic translated pass.
// Reflect packed native attributes, execute the existing observed-world
// graph, then match its depth against the original world framebuffer.
static bool drawDeferredProbe(std::string& error){
    using modmenu::android::shaderbridge::camera::Matrix;
    const Matrix view{1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
    Matrix model=view;model[14]=-3;
    const Matrix projection{1,0,0,0,0,1,0,0,0,0,-11.f/9,-1,0,0,-20.f/9,0};
    GLuint native=linkPair(R"GLSL(#version 300 es
layout(location=0) in vec4 a_position;
layout(location=1) in vec4 a_color0;
layout(location=2) in vec2 a_texcoord0;
layout(location=3) in vec2 a_texcoord1;
uniform mat4 u_model[1],u_view,u_proj;
uniform vec4 MeshContext;
out vec4 tint;out vec2 uv,lightUV;
void main(){
    gl_Position=u_proj*u_view*u_model[0]*a_position+MeshContext;
    tint=a_color0;uv=a_texcoord0;lightUV=a_texcoord1;
}
)GLSL",R"GLSL(#version 300 es
precision highp float;
in vec4 tint;in vec2 uv,lightUV;
uniform sampler2D s_MatTexture,s_LightMapTexture;
uniform vec4 FogColor;
out vec4 color;
void main(){color=mix(tint*texture(s_MatTexture,uv)*texture(s_LightMapTexture,lightUV),FogColor,0.00001);}
)GLSL",error);
    if(!native)return false;
    GLuint vao=0,vbo=0,ebo=0,tex[2]{};
    auto cleanup=[&](bool ok){
        glUseProgram(0);glBindVertexArray(0);
        glDeleteVertexArrays(1,&vao);glDeleteBuffers(1,&vbo);glDeleteBuffers(1,&ebo);
        glDeleteTextures(2,tex);glDeleteProgram(native);return ok;
    };
    glBindFramebuffer(GL_FRAMEBUFFER,0);glViewport(0,0,fixtureWidth,fixtureHeight);
    glDisable(GL_BLEND);glDisable(GL_CULL_FACE);glDisable(GL_SCISSOR_TEST);glDisable(GL_STENCIL_TEST);
    glDisable(GL_POLYGON_OFFSET_FILL);glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);glDisable(GL_RASTERIZER_DISCARD);
    glEnable(GL_DEPTH_TEST);glDepthMask(GL_TRUE);glDepthFunc(GL_LESS);glDepthRangef(0,1);
    glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
    glClearColor(0.2f,0.4f,0.6f,1);glClearDepthf(1);glClear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);
    glUseProgram(native);
    glUniformMatrix4fv(glGetUniformLocation(native,"u_model[0]"),1,GL_FALSE,model.data());
    glUniformMatrix4fv(glGetUniformLocation(native,"u_view"),1,GL_FALSE,view.data());
    glUniformMatrix4fv(glGetUniformLocation(native,"u_proj"),1,GL_FALSE,projection.data());
    glUniform4f(glGetUniformLocation(native,"MeshContext"),0,0,0,0);
    glUniform4f(glGetUniformLocation(native,"FogColor"),0.2f,0.4f,0.6f,1);
    glGenTextures(2,tex);
    const unsigned char texels[2][4]={{128,64,32,255},{255,255,255,255}};
    for(unsigned i=0;i<2;++i){
        glActiveTexture(GL_TEXTURE0+i);glBindSampler(i,0);glBindTexture(GL_TEXTURE_2D,tex[i]);
        glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,1,1,0,GL_RGBA,GL_UNSIGNED_BYTE,texels[i]);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    }
    glUniform1i(glGetUniformLocation(native,"s_MatTexture"),0);
    glUniform1i(glGetUniformLocation(native,"s_LightMapTexture"),1);
    struct Packed {std::uint16_t p[4];std::uint8_t c[4];std::uint16_t uv[2],light[2];};
    const Packed vertices[]={
        {{0xbc00,0xbc00,0,0x3c00},{255,255,255,255},{0x1000,0x1000},{0,15}},
        {{0x3c00,0xbc00,0,0x3c00},{255,255,255,255},{0x2000,0x1000},{0,15}},
        {{0x3c00,0x3c00,0,0x3c00},{255,255,255,255},{0x2000,0x2000},{0,15}},
        {{0xbc00,0x3c00,0,0x3c00},{255,255,255,255},{0x1000,0x2000},{0,15}}
    };
    const std::uint16_t indices[]={0,1,2,0,2,3};
    glGenVertexArrays(1,&vao);glBindVertexArray(vao);
    glGenBuffers(1,&vbo);glBindBuffer(GL_ARRAY_BUFFER,vbo);
    glBufferData(GL_ARRAY_BUFFER,sizeof(vertices),vertices,GL_STATIC_DRAW);
    glVertexAttribPointer(0,4,GL_HALF_FLOAT,GL_FALSE,sizeof(Packed),nullptr);
    glVertexAttribPointer(1,4,GL_UNSIGNED_BYTE,GL_TRUE,sizeof(Packed),reinterpret_cast<void*>(offsetof(Packed,c)));
    glVertexAttribPointer(2,2,GL_UNSIGNED_SHORT,GL_TRUE,sizeof(Packed),reinterpret_cast<void*>(offsetof(Packed,uv)));
    glVertexAttribPointer(3,2,GL_UNSIGNED_SHORT,GL_TRUE,sizeof(Packed),reinterpret_cast<void*>(offsetof(Packed,light)));
    for(unsigned k=0;k<4;++k)glEnableVertexAttribArray(k);
    glGenBuffers(1,&ebo);glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,ebo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER,sizeof(indices),indices,GL_STATIC_DRAW);
    if(!publishJavaCamera({0,64,0},view,projection,error))return cleanup(false);
    if(!replayObservedTerrainDraw(native,6,1,GL_TRIANGLES,GL_UNSIGNED_SHORT,0,0,error))return cleanup(false);
    if(terrainReplay.info.batches!=1||terrainReplay.scene.opaque.size()!=1||
       !terrainReplay.scene.shadowOpaque.empty()){
        error="Deferred probe did not capture exactly one shadowless opaque batch";return cleanup(false);
    }
    // Submit the original native draw and create a nearer occluder inside
    // it. Only pixels with matching Java and native depth may change.
    glDrawElements(GL_TRIANGLES,6,GL_UNSIGNED_SHORT,nullptr);
    glEnable(GL_SCISSOR_TEST);glScissor(fixtureWidth/2-12,fixtureHeight/2-6,4,4);
    glClearDepthf(0.1f);glClear(GL_DEPTH_BUFFER_BIT);glClearDepthf(1);glDisable(GL_SCISSOR_TEST);
    std::array<unsigned char,4> original{},after{},occluder{},background{};
    glReadPixels(fixtureWidth/2,fixtureHeight/2,1,1,GL_RGBA,GL_UNSIGNED_BYTE,original.data());
    if(!presentObservedTerrainDepthMatched(0,fixtureWidth,fixtureHeight,error))return cleanup(false);
    glReadPixels(fixtureWidth/2,fixtureHeight/2,1,1,GL_RGBA,GL_UNSIGNED_BYTE,after.data());
    glReadPixels(fixtureWidth/2-10,fixtureHeight/2-4,1,1,GL_RGBA,GL_UNSIGNED_BYTE,occluder.data());
    glReadPixels(2,2,1,1,GL_RGBA,GL_UNSIGNED_BYTE,background.data());
    std::cout<<"Deferred Probe native pixel "<<int(original[0])<<","<<int(original[1])<<","<<int(original[2])
             <<" -> "<<int(after[0])<<","<<int(after[1])<<","<<int(after[2])<<"\n";
    if(glGetError()!=GL_NO_ERROR||std::abs(int(after[0])-23)>3||
       std::abs(int(after[1])-141)>3||std::abs(int(after[2])-198)>3||
       std::abs(int(occluder[0])-128)>2||std::abs(int(occluder[1])-64)>2||
       std::abs(int(background[0])-51)>2||std::abs(int(background[1])-102)>2){
        error="Deferred probe final color or native depth preservation mismatch";return cleanup(false);
    }
    std::cout<<"Imported Deferred Probe: packed terrain -> G-buffer 0/2 -> depth-aware deferred -> final -> matched native pixels; occluder and background unchanged\n";
    return cleanup(true);
}

int main(int argc,char** argv){
    if(argc!=3&&argc!=4)return 2;
    bool drawFixture=argc==4&&std::string_view(argv[3])=="--draw-bsl";
    bool deferredFixture=argc==4&&std::string_view(argv[3])=="--draw-deferred";
    if(argc==4&&!drawFixture&&!deferredFixture)return 2;
    EGLDisplay d=eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint major=0,minor=0;
    if(d==EGL_NO_DISPLAY||!eglInitialize(d,&major,&minor)||!eglBindAPI(EGL_OPENGL_ES_API))return 3;
    const EGLint attrs[]={EGL_SURFACE_TYPE,EGL_PBUFFER_BIT,EGL_RENDERABLE_TYPE,0x40,
        EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_ALPHA_SIZE,8,EGL_DEPTH_SIZE,24,EGL_NONE};
    EGLConfig config{};EGLint found=0;
    if(!eglChooseConfig(d,attrs,&config,1,&found)||!found)return 3;
    const EGLint surfaceAttrs[]={EGL_WIDTH,fixtureWidth,EGL_HEIGHT,fixtureHeight,EGL_NONE};
    const EGLint ctxAttrs[]={EGL_CONTEXT_CLIENT_VERSION,3,EGL_NONE};
    EGLSurface surface=eglCreatePbufferSurface(d,config,surfaceAttrs);
    EGLContext ctx=eglCreateContext(d,config,EGL_NO_CONTEXT,ctxAttrs);
    if(surface==EGL_NO_SURFACE||ctx==EGL_NO_CONTEXT||!eglMakeCurrent(d,surface,surface,ctx))return 3;
    if(geometryFallback("gbuffers_particles_translucent")!="gbuffers_particles"||
       geometryFallback("gbuffers_particles")!="gbuffers_textured_lit"||
       geometryFallback("gbuffers_water")!="gbuffers_terrain"||
       geometryFallback("shadow_water")!="shadow"||
       !geometryFallback("unknown_program").empty()){
        std::cerr<<"Java program family resolution failed\n";return 4;
    }
    auto pack=optReadPack(argv[1]);std::vector<Pass> passes;std::string error;
    {
        std::string fragment;
        auto modern=R"GLSL(#version 330 core
/* RENDERTARGETS: 0,3 */
layout(location=0) out vec4 color;
layout(location=1) out vec4 normal;
void main(){color=vec4(0.25,0.5,0.75,1.0);normal=vec4(1.0);}
)GLSL";
        if(!optTranslateRoutedComposite(modern,false,fragment,error)){
            std::cerr<<"Modern fragment translation failed: "<<error<<"\n";return 4;
        }
        GLuint program=linkPair("#version 300 es\nvoid main(){gl_Position=vec4(0.0,0.0,0.0,1.0);}",fragment,error);
        if(!program||glGetFragDataLocation(program,"optRouteTarget0")!=0||
           glGetFragDataLocation(program,"optRouteTarget3")!=1){
            if(program)glDeleteProgram(program);
            std::cerr<<"Modern output reflection failed: "<<error<<"\n";return 4;
        }
        glDeleteProgram(program);
        std::cout<<"Modern desktop vec4 output routing linked on GLES\n";
    }
    if(!optBuildJavaPipeline(pack,passes,error,argv[2])){
        std::cerr<<"Real pack parser failed: "<<error<<"\n";return 4;
    }
    std::cout<<"Real pack: "<<passes.size()<<" composite/deferred passes, "
             <<passes.front().geometryPrograms.size()<<" geometry programs; profile="<<argv[2]<<"\n";
    unsigned failures=0,linked=0;
    for(auto const& pass:passes){
        bool enabled=true;std::uint32_t mip=0,history=0;
        if(!evaluateEnabled(pass,enabled,mip,history,error)){
            std::cerr<<pass.name<<" probe failed: "<<error<<"\n";++failures;continue;
        }
        if(!enabled)continue;
        if(pass.vertex.empty()){std::cerr<<pass.name<<" missing original vertex\n";++failures;continue;}
        GLuint p=linkPair(pass.vertex,pass.fragment,error);
        if(!p){std::cerr<<pass.name<<" link/compile failed: "<<error<<"\n";++failures;continue;}
        ++linked;std::cout<<pass.name<<" linked; reflected uniforms:";
        GLint count=0;glGetProgramiv(p,GL_ACTIVE_UNIFORMS,&count);
        for(GLint i=0;i<count;++i){
            char name[128]{};GLsizei length=0;GLint size=0;GLenum type=0;
            glGetActiveUniform(p,GLuint(i),sizeof(name),&length,&size,&type,name);
            std::cout<<" "<<name<<"("<<type<<","<<size<<")";
        }
        std::cout<<"\n";glDeleteProgram(p);
    }
    std::cout<<"Declared main buffer clears="<<passes.front().declaredBufferClears<<"; formats:";
    for(auto const& entry:passes.front().colorFormats)std::cout<<" "<<entry.first<<":"<<entry.second;
    std::cout<<"\n";
    auto sources=passes.front().geometryPrograms;
    passes.front().observedWorldTest=true;
    passes.front().controlledWorldTest=drawFixture;
    requestPipeline(std::move(passes),"Actual Java pack geometry compile");
    beforeSwap(fixtureWidth,fixtureHeight);
    for(auto const& source:sources){
        if(source.name!="gbuffers_terrain"&&source.name!="gbuffers_water"&&source.name!="shadow")continue;
        Pass probe;probe.enabledProbe=source.enabledProbe;
        bool enabled=true;std::uint32_t mip=0,history=0;
        if(!evaluateEnabled(probe,enabled,mip,history,error)){
            ++failures;std::cerr<<source.name<<" probe failed: "<<error<<"\n";continue;
        }
        if(!enabled)continue;
        GeometryHandle g;
        if(!acquireGeometryProgram(source.name,g,error)){
            std::cerr<<source.name<<" runtime link failed: "<<error<<"\n";++failures;continue;
        }
        ++linked;std::cout<<source.name<<" runtime linked; reflected uniforms:";
        GLint count=0;glGetProgramiv(g.program,GL_ACTIVE_UNIFORMS,&count);
        for(GLint i=0;i<count;++i){
            char name[128]{};GLsizei length=0;GLint size=0;GLenum type=0;
            glGetActiveUniform(g.program,GLuint(i),sizeof(name),&length,&size,&type,name);
            std::cout<<" "<<name<<"("<<type<<","<<size<<")";
        }
        std::cout<<"\n";
    }
    if(deferredFixture&&!failures&&!drawDeferredProbe(error)){
        ++failures;std::cerr<<"Imported Deferred Probe execution: "<<error<<"\n";
    }
    if(drawFixture&&!failures&&!testObservedMeshCache(error)){
        ++failures;std::cerr<<"Observed terrain mesh cache regression: "<<error<<"\n";
    }
    if(drawFixture&&!failures&&!testObservedSnapshots(error)){
        ++failures;std::cerr<<"Native asynchronous buffer regression: "<<error<<"\n";
    }
    if(drawFixture&&!failures){
        constexpr unsigned frames=60;
        std::array<unsigned char,4> previous{},current{};
        std::string assumed;
        if(publishControlledOutdoorInputs(assumed,error)){
            ++failures;std::cerr<<"Controlled outdoor inputs accepted missing camera/biome\n";
        }
        const auto* renderer=glGetString(GL_RENDERER);
        std::cout<<"Continuous BSL host fixture "<<fixtureWidth<<"x"<<fixtureHeight
                 <<"; renderer="<<(renderer?reinterpret_cast<char const*>(renderer):"unknown")<<"\n";
        namespace material=modmenu::android::shaderbridge::nativematerial;
        material::registry.worldChanged(1,1); // isolated host-only world identity
        unsigned completed=0,changed=0;
        double measuredSeconds=0;
        for(unsigned frame=0;frame<frames&&!failures;++frame){
            auto start=std::chrono::steady_clock::now();
            if(!drawBslFixture(frame,current,error)){
                ++failures;std::cerr<<"Original BSL frame "<<frame<<": "<<error<<"\n";break;
            }
            ++completed;
            if(frame){
                int delta=std::abs(int(previous[0])-int(current[0]))+
                          std::abs(int(previous[1])-int(current[1]))+
                          std::abs(int(previous[2])-int(current[2]));
                if(delta>=8)++changed;
                else {++failures;std::cerr<<"Unresponsive BSL output at frame "<<frame<<"\n";}
            }
            previous=current;
            beforeSwap(fixtureWidth,fixtureHeight);
            // readback synchronizes the draw; finish includes cleanup and
            // frame rollover. Exclude initial shader/target initialization.
            glFinish();
            if(frame)measuredSeconds+=std::chrono::duration<double>(
                std::chrono::steady_clock::now()-start).count();
        }
        std::cout<<"Original BSL continuous execution: "<<completed<<"/"<<frames
                 <<" frames; material-responsive transitions="<<changed
                 <<"; host FPS (excluding first frame)="
                 <<(completed>1&&measuredSeconds>0?(completed-1)/measuredSeconds:0)
                 <<" (software/host fixture, not Android FPS)\n";
        if(completed!=frames||changed!=frames-1)++failures;
        material::registry.worldChanged(0,0);
        modmenu::android::shaderbridge::buffermirror::mirror.beginFrame(reinterpret_cast<std::uintptr_t>(eglGetCurrentContext()),false);
    }
    if(drawFixture&&!failures&&(!testBoundSurfaceFrame(error)||!testBoundSurfaceFrame(error,true))){
        ++failures;std::cerr<<"Bound native surface integration: "<<error<<"\n";
    }
    requestDisable();beforeSwap(fixtureWidth,fixtureHeight);
    eglMakeCurrent(d,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);
    eglDestroyContext(d,ctx);eglDestroySurface(d,surface);eglTerminate(d);
    std::cout<<"Real pack linked stages="<<linked<<" failures="<<failures<<" (not a device draw test)\n";
    return failures?1:0;
}
