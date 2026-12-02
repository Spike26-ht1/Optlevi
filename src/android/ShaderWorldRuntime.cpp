#include "ShaderWorldRuntime.h"
#include "ShaderNativeMaterialBridge.h"
#include "ShaderNativeMaterialContract.h"
#include "ShaderNativeSurface.h"
#include "ShaderAsyncCommands.h"
#include "ShaderReplayBudget.h"
#include "ShaderNativeBufferMirror.h"
#include "OptLeviWorldProvider.h"
#include "ShaderDiagnostics.h"
#include "ShaderNativeMeshSample.h"
#include <cstddef>
#include "ShaderCameraMath.h"

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <atomic>
#include <chrono>
#include <cmath>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace modmenu::android::shaderworld {
namespace {
std::mutex mu;
std::vector<Pass> pendingPasses;
std::string pendingLabel;
std::string lastStatus="No world shader active";
int pendingAction=0; // 0 none, 1 enable, 2 disable
std::atomic<bool> requestedActive{false};
std::atomic<bool> wantsNativeCapture{false};
std::atomic<bool> wantsNativeTerrain{false};
bool nativeTerrainRendered=false;
bool failed=false;
RenderMetrics renderMetrics;

// GPU state is touched exclusively from the selected game's EGL swap thread.
EGLContext context=EGL_NO_CONTEXT;
constexpr unsigned kBuffers=16;
constexpr unsigned kMaxPasses=24;
struct FormatInfo {
    GLint internal=GL_RGBA8;
    GLenum channels=GL_RGBA,type=GL_UNSIGNED_BYTE;
    unsigned bytes=4;
};
std::array<FormatInfo,kBuffers> colorFormats{};
std::array<std::array<float,2>,kBuffers> bufferScales{};
std::array<int,kBuffers> targetWidths{},targetHeights{};
void resetBufferScales(){
    for(auto& scale:bufferScales)scale={1,1};
    targetWidths={};targetHeights={};
}
int scaledWidth(unsigned n,int width){return std::max(1,int(std::lround(width*bufferScales[n][0])));}
int scaledHeight(unsigned n,int height){return std::max(1,int(std::lround(height*bufferScales[n][1])));}

FormatInfo resolveColorFormat(std::string const& name){
    // Memory accounting conservatively rounds RGB storage to four channels.
    if(name=="RGBA"||name=="RGBA8")return {};
    if(name=="RGB"||name=="RGB8")return {GL_RGB8,GL_RGB,GL_UNSIGNED_BYTE,4};
    if(name=="R8")return {GL_R8,GL_RED,GL_UNSIGNED_BYTE,1};
    if(name=="RG8")return {GL_RG8,GL_RG,GL_UNSIGNED_BYTE,2};
    if(name=="RGB10_A2")return {GL_RGB10_A2,GL_RGBA,GL_UNSIGNED_INT_2_10_10_10_REV,4};
    if(name=="R11F_G11F_B10F")return {GL_R11F_G11F_B10F,GL_RGB,GL_UNSIGNED_INT_10F_11F_11F_REV,4};
    // GL_RGBA16_EXT (EXT_texture_norm16); actual driver allocation and
    // framebuffer validation must succeed, otherwise reject the graph.
    if(name=="RGBA16")return {0x805B,GL_RGBA,GL_UNSIGNED_SHORT,8};
    if(name=="RGB16F")return {GL_RGB16F,GL_RGB,GL_HALF_FLOAT,8};
    if(name=="RGBA16F")return {GL_RGBA16F,GL_RGBA,GL_HALF_FLOAT,8};
    if(name=="R16F")return {GL_R16F,GL_RED,GL_HALF_FLOAT,2};
    if(name=="RG16F")return {GL_RG16F,GL_RG,GL_HALF_FLOAT,4};
    if(name=="RGBA32F")return {GL_RGBA32F,GL_RGBA,GL_FLOAT,16};
    return {0,0,0,0};
}

constexpr std::uint64_t kMemoryLimit=128ull*1024*1024;
constexpr std::uint64_t kPackTextureLimit=16ull*1024*1024;
struct Binding { GLint location; int buffer; int packTexture; unsigned unit; int depth=-1,shadowColor=-1; bool compareDepth=false; };
struct DepthSnapshot {
    GLuint tex=0,fbo=0;
    GLenum format=0;
    int width=0,height=0;
    std::uint64_t bytes=0;
    bool fresh=false;
};
struct SceneColorSnapshot {
    std::uint64_t serial=0;
    GLuint tex=0,fbo=0;
    FormatInfo format{};
    int width=0,height=0;
    std::uint64_t bytes=0;
    bool fresh=false;
};
// Only the game EGL thread owns these snapshots. Context or surface changes
// invalidate them. They are never sampled as color buffers.
struct DepthFrame {
    EGLContext ctx=EGL_NO_CONTEXT;
    EGLSurface surface=EGL_NO_SURFACE;
    std::array<DepthSnapshot,6> images{}; // scene 0..2, shadow 3..4, native terrain 5
    std::array<SceneColorSnapshot,kBuffers+2> colors{}; // scene and shadow
    std::vector<WorldUniform> uniforms,derived,previousCamera,customValues,shadowValues;
    std::optional<shaderbridge::camera::FrameCamera> javaCamera;
    std::string nativeBiomeSymbol;
    custom::Smooth smoothPrevious,smoothNext;
    shaderbridge::eyeinputs::Smoother eyeSmooth;
    bool eyePublished=false;
    std::chrono::steady_clock::time_point previousTime{},frameTime{};
};
thread_local DepthFrame depthFrame;
std::uint64_t colorTargetBytes=0;
std::uint64_t terrainMeshBytes=0;
constexpr std::uint64_t kTerrainMeshLimit=24ull*1024*1024;
struct CachedTerrainMesh {
    std::uint64_t key=0,revision=0,token=0,bytes=0,world=0;
    GLuint vao=0,vbo=0,ebo=0;
    int count=0;
};
std::vector<CachedTerrainMesh> terrainMeshes;
// The observed native path does not have a stable chunk mesh token yet.
// Cache the *exact translated vertex/index content*, not a guessed native
// GL name or a position. Always revalidate current materials before reuse.
struct ObservedMeshCacheEntry {
    CachedTerrainMesh mesh;
    std::vector<mesh::JavaVertex> vertices;
    std::vector<std::uint32_t> indices;
    std::uint64_t hash=0,lastFrame=0;
    unsigned mask=0;
};
constexpr std::uint64_t kObservedMeshCacheLimit=8ull*1024*1024;
std::vector<ObservedMeshCacheEntry> observedMeshCache;
std::uint64_t observedMeshCacheBytes=0,observedMeshHits=0,observedMeshMisses=0;
std::uint64_t nextTerrainToken=1;
void deleteTerrainBuffers(CachedTerrainMesh const& m){
    if(m.vao)glDeleteVertexArrays(1,&m.vao);
    if(m.vbo)glDeleteBuffers(1,&m.vbo);
    if(m.ebo)glDeleteBuffers(1,&m.ebo);
}
void pruneStaleProviderTerrain(std::uint64_t world){
    for(auto it=terrainMeshes.begin();it!=terrainMeshes.end();){
        if(it->world==world){++it;continue;}
        deleteTerrainBuffers(*it);terrainMeshBytes-=it->bytes;it=terrainMeshes.erase(it);
    }
}
void clearTerrainMeshes(bool deleteNames){
    if(deleteNames){
        for(auto const& m:terrainMeshes)deleteTerrainBuffers(m);
        for(auto const& entry:observedMeshCache)deleteTerrainBuffers(entry.mesh);
    }
    terrainMeshes.clear();observedMeshCache.clear();
    observedMeshCacheBytes=terrainMeshBytes=0;
    observedMeshHits=observedMeshMisses=0;
}
std::uint64_t depthBytes(){
    std::uint64_t bytes=0;
    for(auto const& d:depthFrame.images)bytes+=d.bytes;
    for(auto const& d:depthFrame.colors)bytes+=d.bytes;
    return bytes;
}
void releaseDepth(DepthSnapshot& d){
    if(d.tex)glDeleteTextures(1,&d.tex);
    if(d.fbo)glDeleteFramebuffers(1,&d.fbo);
    d={};
}
void releaseColor(SceneColorSnapshot& d){
    if(d.tex)glDeleteTextures(1,&d.tex);
    if(d.fbo)glDeleteFramebuffers(1,&d.fbo);
    d={};
}
void syncDepthContext(){
    auto ctx=eglGetCurrentContext();
    auto surface=eglGetCurrentSurface(EGL_DRAW);
    if(depthFrame.ctx==ctx&&depthFrame.surface==surface)return;
    if(ctx!=EGL_NO_CONTEXT&&ctx==depthFrame.ctx){
        for(auto& d:depthFrame.images)releaseDepth(d);
        for(auto& d:depthFrame.colors)releaseColor(d);
    }
    depthFrame={};depthFrame.ctx=ctx;depthFrame.surface=surface;
}
struct CameraPair { char const* current;char const* previous;char const* inverse;unsigned type; };
constexpr CameraPair cameraPairs[]={
    {"gbufferProjection","gbufferPreviousProjection","gbufferProjectionInverse",GL_FLOAT_MAT4},
    {"gbufferModelView","gbufferPreviousModelView","gbufferModelViewInverse",GL_FLOAT_MAT4},
    {"cameraPosition","previousCameraPosition",nullptr,GL_FLOAT_VEC3}
};
WorldUniform const* named(std::vector<WorldUniform> const& values,std::string const& name){
    for(auto const& v:values)if(v.name==name)return &v;return nullptr;
}
void deriveCamera(){
    depthFrame.derived.clear();
    for(auto const& pair:cameraPairs){
        auto current=named(depthFrame.uniforms,pair.current);
        if(!current||current->glType!=pair.type)continue;
        if(pair.inverse&&!named(depthFrame.uniforms,pair.inverse)){
            WorldUniform inverse;inverse.name=pair.inverse;inverse.glType=pair.type;
            if(modmenu::android::shaderbridge::camera::invert(current->floats,inverse.floats))
                depthFrame.derived.push_back(std::move(inverse));
        }
        if(!named(depthFrame.uniforms,pair.previous)){
            // On the first valid frame the current actual value seeds history.
            // Never reuse a camera from an interrupted or failed frame.
            auto previous=named(depthFrame.previousCamera,pair.current);
            WorldUniform value=previous?*previous:*current;
            value.name=pair.previous;depthFrame.derived.push_back(std::move(value));
        }
    }
}
struct ConsumeDepthFrame {
    bool rendered=false;
    ~ConsumeDepthFrame(){
        depthFrame.previousCamera.clear();
        if(rendered)for(auto const& pair:cameraPairs){
            auto v=named(depthFrame.uniforms,pair.current);
            if(v&&v->glType==pair.type)depthFrame.previousCamera.push_back(*v);
        }
        for(auto& d:depthFrame.images)d.fresh=false;
        for(auto& d:depthFrame.colors)d.fresh=false;
        depthFrame.javaCamera.reset();depthFrame.nativeBiomeSymbol.clear();
        depthFrame.uniforms.clear();depthFrame.derived.clear();depthFrame.customValues.clear();depthFrame.shadowValues.clear();
        if(rendered){depthFrame.smoothPrevious=std::move(depthFrame.smoothNext);depthFrame.previousTime=depthFrame.frameTime;}
        else {depthFrame.smoothPrevious.clear();depthFrame.previousTime={};}
        depthFrame.smoothNext.clear();depthFrame.frameTime={};
        if(!rendered||!depthFrame.eyePublished)depthFrame.eyeSmooth.clear();
        depthFrame.eyePublished=false;
    }
};
std::string resourceSignature(){
    // Ignore values and object names: world data changes every frame.
    // Recompile only when the actual set/type/shape of available inputs changes.
    std::string signature;
    auto append=[&](char kind,unsigned index,int width,int height,unsigned format){
        signature+=kind;signature+=std::to_string(index)+":"+
            std::to_string(width)+":"+std::to_string(height)+":"+std::to_string(format)+";";
    };
    for(unsigned i=0;i<depthFrame.images.size();++i){
        auto const& d=depthFrame.images[i];
        if(d.fresh)append('d',i,d.width,d.height,d.format);
    }
    for(unsigned i=0;i<depthFrame.colors.size();++i){
        auto const& d=depthFrame.colors[i];
        if(d.fresh)append('c',i,d.width,d.height,unsigned(d.format.internal));
    }
    std::vector<std::string> uniforms;
    for(auto const& v:depthFrame.uniforms)uniforms.push_back(v.name+":"+std::to_string(v.glType));
    for(auto const& v:depthFrame.derived)uniforms.push_back(v.name+":"+std::to_string(v.glType));
    for(auto const& v:depthFrame.customValues)uniforms.push_back(v.name+":"+std::to_string(v.glType));
    for(auto const& v:depthFrame.shadowValues)uniforms.push_back(v.name+":"+std::to_string(v.glType));
    std::sort(uniforms.begin(),uniforms.end());
    for(auto const& u:uniforms)signature+="u"+u+";";
    return signature;
}

int depthIndex(std::string const& name){
    if(name=="depthtex0")return 0;
    if(name=="depthtex1")return 1;
    if(name=="depthtex2")return 2;
    if(name=="shadowtex0")return 3;
    if(name=="shadowtex1")return 4;
    if(name=="optNativeTerrainDepth")return 5;
    return -1;
}
int uniformComponents(unsigned type){
    switch(type){
        case GL_FLOAT:case GL_INT:case GL_BOOL:return 1;
        case GL_FLOAT_VEC2:case GL_INT_VEC2:case GL_BOOL_VEC2:return 2;
        case GL_FLOAT_VEC3:case GL_INT_VEC3:case GL_BOOL_VEC3:return 3;
        case GL_FLOAT_VEC4:case GL_INT_VEC4:case GL_BOOL_VEC4:return 4;
        case GL_FLOAT_MAT2:return 4;
        case GL_FLOAT_MAT3:return 9;
        case GL_FLOAT_MAT4:return 16;
        default:return 0;
    }
}
bool integerUniform(unsigned type){
    return type==GL_INT||type==GL_INT_VEC2||type==GL_INT_VEC3||type==GL_INT_VEC4||
        type==GL_BOOL||type==GL_BOOL_VEC2||type==GL_BOOL_VEC3||type==GL_BOOL_VEC4;
}
WorldUniform const* findWorldUniform(std::string const& name){
    if(auto value=named(depthFrame.customValues,name))return value;
    if(auto value=named(depthFrame.uniforms,name))return value;
    if(auto value=named(depthFrame.shadowValues,name))return value;
    return named(depthFrame.derived,name);
}
struct WorldBinding { std::string name; GLenum type; GLint location; };
void uploadWorldUniform(WorldBinding const& b,WorldUniform const& v){
    auto f=v.floats.data();auto i=v.ints.data();
    switch(b.type){
        case GL_FLOAT:glUniform1fv(b.location,1,f);break;
        case GL_FLOAT_VEC2:glUniform2fv(b.location,1,f);break;
        case GL_FLOAT_VEC3:glUniform3fv(b.location,1,f);break;
        case GL_FLOAT_VEC4:glUniform4fv(b.location,1,f);break;
        case GL_INT:case GL_BOOL:glUniform1iv(b.location,1,i);break;
        case GL_INT_VEC2:case GL_BOOL_VEC2:glUniform2iv(b.location,1,i);break;
        case GL_INT_VEC3:case GL_BOOL_VEC3:glUniform3iv(b.location,1,i);break;
        case GL_INT_VEC4:case GL_BOOL_VEC4:glUniform4iv(b.location,1,i);break;
        case GL_FLOAT_MAT2:glUniformMatrix2fv(b.location,1,GL_FALSE,f);break;
        case GL_FLOAT_MAT3:glUniformMatrix3fv(b.location,1,GL_FALSE,f);break;
        case GL_FLOAT_MAT4:glUniformMatrix4fv(b.location,1,GL_FALSE,f);break;
    }
}
struct GpuPackTexture { std::string sampler; GLuint texture=0; };
std::vector<GpuPackTexture> packGpu;
std::uint64_t packGpuBytes=0;
bool packResourcesReady=false;
unsigned frameCounter=0;
struct CompiledPass {
    GLuint program=0;
    std::string name;
    std::vector<unsigned> targets;
    std::vector<Binding> samplers;
    std::vector<WorldBinding> worldUniforms;
    bool finalPass=false;
    bool customVertex=false;
    bool deferred=false;
    std::uint32_t mipmapInputs=0;
};
std::vector<CompiledPass> pipeline;
std::array<std::array<GLuint,2>,kBuffers> textures{};
std::array<unsigned,kBuffers> front{};
std::array<bool,kBuffers> needed{},mipNeeded{},historyNeeded{},sceneNeeded{};
std::array<bool,kBuffers> deferredInputs{},deferredOutputs{};
std::array<std::uint64_t,kBuffers> opaqueSerial{};
std::uint64_t snapshotSerial=0;
bool deferredReady=false,worldSceneRendered=false,worldScenePresented=false;
struct NativeFrameTransaction {
    std::uint64_t token=0,world=0;
    EGLContext context=EGL_NO_CONTEXT;
    EGLSurface surface=EGL_NO_SURFACE;
    WorldScene scene;
    unsigned nextPhase=0;
    std::size_t batches=0;
    bool failed=false,finished=false;
    std::vector<CachedTerrainMesh> ownedSurfaces;
    std::uint64_t surfaceBytes=0;
    std::optional<asynccommands::Frame> async;
    struct Span {unsigned phase,sequence;std::size_t first,count;};
    std::vector<Span> asyncSpans;
    const asynccommands::Command* activeCommand=nullptr;
    struct Armed {std::uint64_t id,revision;OptLeviAsyncDrawV1 expected;};
    std::optional<Armed> armed;
    std::unordered_map<std::uint64_t,std::uint64_t> packedRevisions;
};
NativeFrameTransaction nativeFrame;
bool nativeFrameWorldCurrent(){
    return nativeFrame.world==shaderbridge::nativematerial::registry.activeGeneration();
}
bool phaseOpen(unsigned phase){
    return nativeFrameWorldCurrent()&&phase<5&&(nativeFrame.async?
        nativeFrame.activeCommand&&nativeFrame.activeCommand->phase==phase:
        phase==nativeFrame.nextPhase);
}
std::size_t phaseSize(unsigned phase){
    auto const& s=nativeFrame.scene;
    switch(phase){case 0:return s.shadowOpaque.size();case 1:return s.shadowTranslucent.size();
        case 2:return s.opaque.size();case 3:return s.hand.size();case 4:return s.translucent.size();default:return 0;}
}
template<class T> bool reorderAsyncPhase(unsigned phase,std::vector<T>& batches){
    std::vector<NativeFrameTransaction::Span> spans;
    for(auto const& s:nativeFrame.asyncSpans)if(s.phase==phase)spans.push_back(s);
    if(spans.size()!=nativeFrame.async->expected[phase])return false;
    std::sort(spans.begin(),spans.end(),[](auto const& a,auto const& b){return a.sequence<b.sequence;});
    std::vector<T> ordered;ordered.reserve(batches.size());
    unsigned sequence=0;
    for(auto const& s:spans){
        if(s.sequence!=sequence++||s.first>batches.size()||s.count>batches.size()-s.first||!s.count)return false;
        for(std::size_t i=0;i<s.count;++i)ordered.push_back(std::move(batches[s.first+i]));
    }
    if(ordered.size()!=batches.size())return false;
    batches=std::move(ordered);return true;
}
void releaseNativeSurfaceMeshes(){
    if(nativeFrame.context==eglGetCurrentContext())
        for(auto const& m:nativeFrame.ownedSurfaces)deleteTerrainBuffers(m);
    terrainMeshBytes-=std::min(terrainMeshBytes,nativeFrame.surfaceBytes);
    nativeFrame.ownedSurfaces.clear();nativeFrame.surfaceBytes=0;
}
std::uint64_t nextNativeFrameToken=1;
bool nativeFrameMatches(std::uint64_t token){
    return token&&nativeFrame.token==token&&nativeFrame.context==eglGetCurrentContext()&&
        nativeFrame.surface==eglGetCurrentSurface(EGL_DRAW);
}
void invalidateNativeFrame(){
    nativeFrame.failed=true;
    nativeFrame.activeCommand=nullptr;nativeFrame.armed.reset();nativeFrame.scene={};releaseNativeSurfaceMeshes();
}
float frameTime=0,frameDelta=0;
bool frameClockReady=false;
int frameViewWidth=0,frameViewHeight=0;
void beginFrameTiming();
std::array<std::array<bool,2>,kBuffers> mipValid{};
GLuint triangleVao=0,passFbo=0,outputTex=0,shadowCompareSampler=0;
GLuint depthMatchedProgram=0;
int textureWidth=0,textureHeight=0;
std::string activeLabel;
bool renderedFrame=false;
// Render-thread-owned selected source; retain it across temporary absence
// of native world resources, but never render with stale attachments.
std::vector<Pass> selectedSource;
// Built-ins belong to the shader engine, not the native material ABI.
std::optional<WorldUniform> frameBuiltin(std::string const& name){
    WorldUniform u;u.name=name;u.glType=GL_FLOAT;
    if(name=="frameCounter"){u.glType=GL_INT;u.ints[0]=int(frameCounter);}
    else if(name=="framemod8")u.floats[0]=float(frameCounter%8);
    else if(name=="framemod2")u.floats[0]=float(frameCounter%2);
    else if(name=="frameTime"&&frameClockReady)u.floats[0]=frameDelta;
    else if(name=="frameTimeCounter"&&frameClockReady)u.floats[0]=frameTime;
    else if(name=="viewWidth"&&frameViewWidth>0)u.floats[0]=float(frameViewWidth);
    else if(name=="viewHeight"&&frameViewHeight>0)u.floats[0]=float(frameViewHeight);
    else if(name=="aspectRatio"&&frameViewWidth>0&&frameViewHeight>0)
        u.floats[0]=float(frameViewWidth)/float(frameViewHeight);
    else return {};
    return u;
}
bool computeShadowCamera(shaderbridge::camera::ShadowCamera& camera,int& resolution){
    if(selectedSource.empty()||!selectedSource.front().shadowSettings)return false;
    auto sun=named(depthFrame.uniforms,"sunAngle");
    auto position=named(depthFrame.uniforms,"cameraPosition");
    if(!sun||sun->glType!=GL_FLOAT||!position||position->glType!=GL_FLOAT_VEC3)return false;
    auto const& settings=*selectedSource.front().shadowSettings;
    shaderbridge::camera::Vec eye{position->floats[0],position->floats[1],position->floats[2]};
    if(depthFrame.javaCamera)eye=depthFrame.javaCamera->eye;
    if(!shaderbridge::camera::shadowCamera(settings,sun->floats[0],eye,camera))return false;
    resolution=settings.resolution;return true;
}
void refreshShadowUniforms(){
    depthFrame.shadowValues.clear();
    // Never mix explicitly supplied matrices and a computed camera.
    for(auto const* name:{"shadowModelView","shadowProjection","shadowModelViewInverse","shadowProjectionInverse"})
        if(named(depthFrame.uniforms,name))return;
    shaderbridge::camera::ShadowCamera camera;int resolution=0;
    if(!computeShadowCamera(camera,resolution))return;
    auto add=[&](char const* name,shaderbridge::camera::Matrix const& m){
        WorldUniform u;u.name=name;u.glType=GL_FLOAT_MAT4;u.floats=m;
        depthFrame.shadowValues.push_back(std::move(u));
    };
    add("shadowModelView",camera.view);add("shadowProjection",camera.projection);
    add("shadowModelViewInverse",camera.viewInverse);add("shadowProjectionInverse",camera.projectionInverse);
    // Celestial direction is derived in Java view space from the same
    // time, rotation and camera that produced the shadow matrix.
    auto sun=named(depthFrame.uniforms,"sunAngle");
    auto const& view=depthFrame.javaCamera;
    if(sun&&view){
        auto vector=[&](char const* name,std::array<float,3> world){
            if(named(depthFrame.uniforms,name))return;
            WorldUniform u;u.name=name;u.glType=GL_FLOAT_VEC3;
            for(unsigned r=0;r<3;++r)for(unsigned k=0;k<3;++k)
                u.floats[r]+=view->view[k*4+r]*world[k];
            depthFrame.shadowValues.push_back(u);
        };
        float sign=sun->floats[0]>0.5f?-1.0f:1.0f;
        std::array<float,3> light{100*camera.view[2],100*camera.view[6],100*camera.view[10]};
        vector("shadowLightPosition",light);
        vector("sunPosition",{sign*light[0],sign*light[1],sign*light[2]});
        vector("moonPosition",{-sign*light[0],-sign*light[1],-sign*light[2]});
        vector("upPosition",{0,100,0});
    }
}
void refreshCustomUniforms(){
    refreshShadowUniforms();
    depthFrame.customValues.clear();depthFrame.smoothNext.clear();
    if(selectedSource.empty()||selectedSource.front().customUniforms.empty())return;
    if(depthFrame.frameTime==std::chrono::steady_clock::time_point{})
        depthFrame.frameTime=std::chrono::steady_clock::now();
    double ticks=depthFrame.previousTime==std::chrono::steady_clock::time_point{}?0:
        20*std::chrono::duration<double>(depthFrame.frameTime-depthFrame.previousTime).count();
    auto lookup=[](std::string const& key)->custom::Number{
        if(key.rfind("biome-match:",0)==0&&!depthFrame.nativeBiomeSymbol.empty()){
            return key.substr(12)==depthFrame.nativeBiomeSymbol?1.0:0.0;
        }
        if(auto builtin=frameBuiltin(key))
            return builtin->glType==GL_INT?double(builtin->ints[0]):double(builtin->floats[0]);
        auto dot=key.find('.');auto name=key.substr(0,dot);
        auto v=named(depthFrame.uniforms,name);if(!v)v=named(depthFrame.derived,name);
        if(!v)return {};
        unsigned i=0;
        if(dot!=std::string::npos){
            if(dot+2!=key.size())return {};
            auto c=key[dot+1];if(c=='x'||c=='r')i=0;else if(c=='y'||c=='g')i=1;
            else if(c=='z'||c=='b')i=2;else if(c=='w'||c=='a')i=3;else return {};
        }
        if(v->glType==GL_FLOAT_MAT2||v->glType==GL_FLOAT_MAT3||v->glType==GL_FLOAT_MAT4)return {};
        int n=uniformComponents(v->glType);
        if(int(i)>=n||(dot==std::string::npos&&n!=1))return {};
        return integerUniform(v->glType)?double(v->ints[i]):double(v->floats[i]);
    };
    custom::Evaluation evaluation{selectedSource.front().customUniforms,lookup,depthFrame.smoothPrevious,ticks};
    for(auto const& rule:selectedSource.front().customUniforms)if(rule.uniform){
        auto n=evaluation.get(rule.name);
        if(n&&std::isfinite(float(*n))){
            WorldUniform v;v.name=rule.name;v.glType=GL_FLOAT;v.floats[0]=float(*n);
            depthFrame.customValues.push_back(std::move(v));
        }
    }
    depthFrame.smoothNext=std::move(evaluation.next);
}
std::vector<GeometryHandle> geometryHandles;
std::vector<std::string> geometryNames;
std::string selectedLabel,lastResourceSignature;
bool waitingForResources=false,attemptedResources=false;
EGLSurface pipelineSurface=EGL_NO_SURFACE;

void statusMessage(bool ok,std::string message) {
    std::lock_guard lock(mu);
    failed=!ok;
    if(lastStatus!=message)shaderdiagnostics::record(ok?"Runtime":"Runtime waiting/error",message);
    lastStatus=std::move(message);
}

void abandonContext() {
    // Names from the previous EGL context are invalid in this one.
    context=eglGetCurrentContext();
    clearTerrainMeshes(false);
    geometryHandles.clear();geometryNames.clear();
    pipeline.clear();
    packGpu.clear();packGpuBytes=0;packResourcesReady=false;frameCounter=0;
    textures={};front={};needed={};mipNeeded={};historyNeeded={};sceneNeeded={};deferredInputs={};deferredOutputs={};deferredReady=false;mipValid={};colorFormats={};resetBufferScales();triangleVao=passFbo=outputTex=shadowCompareSampler=depthMatchedProgram=0;
    textureWidth=textureHeight=0;colorTargetBytes=0;
    renderedFrame=false;
    requestedActive=false;
}

void discardGeometry(){
    clearTerrainMeshes(true);
    for(auto const& g:geometryHandles)if(g.program)glDeleteProgram(g.program);
    geometryHandles.clear();geometryNames.clear();
}
void discardPackResources(){
    for(auto& p:packGpu)if(p.texture)glDeleteTextures(1,&p.texture);
    packGpu.clear();packGpuBytes=0;packResourcesReady=false;
}
void discardGpu() {
    if(depthMatchedProgram){glDeleteProgram(depthMatchedProgram);depthMatchedProgram=0;}
    for(auto& p:pipeline) if(p.program)glDeleteProgram(p.program);
    pipeline.clear();
    frameCounter=0;
    for(auto& pair:textures) glDeleteTextures(2,pair.data());
    textures={};front={};needed={};mipNeeded={};historyNeeded={};sceneNeeded={};deferredInputs={};deferredOutputs={};deferredReady=false;mipValid={};colorFormats={};resetBufferScales();
    if(outputTex){glDeleteTextures(1,&outputTex);outputTex=0;}
    if(passFbo){glDeleteFramebuffers(1,&passFbo);passFbo=0;}
    if(triangleVao){glDeleteVertexArrays(1,&triangleVao);triangleVao=0;}
    if(shadowCompareSampler){glDeleteSamplers(1,&shadowCompareSampler);shadowCompareSampler=0;}
    textureWidth=textureHeight=0;colorTargetBytes=0;
    renderedFrame=false;
    requestedActive=false;
}

std::string shaderLog(GLuint shader,bool isProgram=false) {
    GLint size=0;
    if(isProgram)glGetProgramiv(shader,GL_INFO_LOG_LENGTH,&size);
    else glGetShaderiv(shader,GL_INFO_LOG_LENGTH,&size);
    if(size<=1)return {};
    std::string s(static_cast<size_t>(std::min(size,4096)),'\0');
    GLsizei read=0;
    if(isProgram)glGetProgramInfoLog(shader,GLsizei(s.size()),&read,s.data());
    else glGetShaderInfoLog(shader,GLsizei(s.size()),&read,s.data());
    s.resize(size_t(std::max(0,int(read))));
    return s;
}

GLuint compile(GLenum kind,std::string const& source,std::string& error) {
    GLuint obj=glCreateShader(kind);
    if(!obj){error="glCreateShader failed";return 0;}
    char const* p=source.c_str();
    glShaderSource(obj,1,&p,nullptr);
    glCompileShader(obj);
    GLint ok=0;glGetShaderiv(obj,GL_COMPILE_STATUS,&ok);
    if(!ok) {
        error=shaderLog(obj);
        glDeleteShader(obj);
        return 0;
    }
    return obj;
}


bool evaluateEnabled(Pass const& pass,bool& enabled,std::uint32_t& mipmapInputs,std::uint32_t& historyInputs,std::string& error){
    enabled=true;mipmapInputs=0;historyInputs=0;
    if(pass.enabledProbe.empty())return true;
    static char const* vertex=R"(#version 300 es
void main(){gl_Position=vec4(0.0,0.0,0.0,1.0);}
)";
    GLuint vs=compile(GL_VERTEX_SHADER,vertex,error);
    if(!vs)return false;
    GLuint fs=compile(GL_FRAGMENT_SHADER,pass.enabledProbe,error);
    if(!fs){glDeleteShader(vs);return false;}
    GLuint program=glCreateProgram();
    if(!program){glDeleteShader(vs);glDeleteShader(fs);error="Cannot allocate enabled probe";return false;}
    glAttachShader(program,vs);glAttachShader(program,fs);glLinkProgram(program);
    glDeleteShader(vs);glDeleteShader(fs);
    GLint linked=0;glGetProgramiv(program,GL_LINK_STATUS,&linked);
    if(!linked){error=shaderLog(program,true);glDeleteProgram(program);return false;}
    bool yes=glGetFragDataLocation(program,"optEnabledOutput")==0;
    bool no=glGetFragDataLocation(program,"optDisabledOutput")==0;
    if(yes)for(unsigned n=0;n<kBuffers;++n){
        auto name="optMipInput"+std::to_string(n);
        if(glGetUniformLocation(program,name.c_str())>=0)mipmapInputs|=std::uint32_t(1)<<n;
        name="optHistory"+std::to_string(n);
        if(glGetUniformLocation(program,name.c_str())>=0)historyInputs|=std::uint32_t(1)<<n;
    }
    glDeleteProgram(program);
    if(yes==no){error="Ambiguous program.enabled probe";return false;}
    enabled=yes;return true;
}

int bufferIndex(std::string const& name) {
    if(name=="gcolor"||name=="texture"||name=="tex")return 0;
    if(name=="gdepth")return 1;
    if(name=="gnormal")return 2;
    if(name=="composite")return 3;
    if(name.size()==5&&name.compare(0,4,"gaux")==0&&name[4]>='1'&&name[4]<='4')
        return name[4]-'1'+4;
    if(name.size()>8&&name.size()<=10&&name.compare(0,8,"colortex")==0){
        unsigned n=0;
        for(size_t i=8;i<name.size();++i){
            if(name[i]<'0'||name[i]>'9')return -1;
            n=n*10+unsigned(name[i]-'0');
        }
        if(n<kBuffers)return int(n);
    }
    return -1;
}
bool compileProgram(Pass const& pass,std::array<bool,kBuffers> const& available,
                    CompiledPass& result,std::string& error,bool stagedGraph) {
    static char const* vertex=R"(#version 300 es
precision highp float;
out vec2 texcoord;
out vec2 texCoord;
out vec2 vTexCoord;
void main() {
    vec2 uv=vec2(float((gl_VertexID<<1)&2),float(gl_VertexID&2));
    texcoord=uv;
    texCoord=uv;
    vTexCoord=uv;
    gl_Position=vec4(uv*2.0-1.0,0.0,1.0);
}
)";

    GLuint vs=compile(GL_VERTEX_SHADER,pass.vertex.empty()?std::string(vertex):pass.vertex,error);
    if(!vs)return false;
    GLuint fs=compile(GL_FRAGMENT_SHADER,pass.fragment,error);
    if(!fs){glDeleteShader(vs);return false;}
    GLuint linked=glCreateProgram();
    if(!linked){glDeleteShader(vs);glDeleteShader(fs);error="Cannot allocate GL program";return false;}
    glAttachShader(linked,vs);glAttachShader(linked,fs);glLinkProgram(linked);
    glDeleteShader(vs);glDeleteShader(fs);
    GLint ok=0;glGetProgramiv(linked,GL_LINK_STATUS,&ok);
    if(!ok){error=shaderLog(linked,true);glDeleteProgram(linked);return false;}
    auto fail=[&](std::string message){error=std::move(message);glDeleteProgram(linked);return false;};
    // An original Java vertex stage may need vertex attributes that the
    // fullscreen renderer cannot supply. Never silently bind zero attributes.
    GLint attributes=0;
    glGetProgramiv(linked,GL_ACTIVE_ATTRIBUTES,&attributes);
    for(GLint i=0;i<attributes;++i){
        GLchar name[256]{};
        GLsizei len=0;GLint size=0;GLenum type=0;
        glGetActiveAttrib(linked,GLuint(i),sizeof(name),&len,&size,&type,name);
        if(glGetAttribLocation(linked,name)>=0)
            return fail("Unsupported fullscreen vertex attribute: "+std::string(name));
    }
    std::string missing;
    auto reportMissing=[&](std::string const& name){
        if(missing.size()<3500){if(!missing.empty())missing+=", ";missing+=name;}
    };
    GLint count=0;
    glGetProgramiv(linked,GL_ACTIVE_UNIFORMS,&count);
    for(GLint i=0;i<count;i++) {
        GLchar name[256]{};
        GLsizei len=0;GLint arraySize=0;GLenum type=0;
        glGetActiveUniform(linked,GLuint(i),sizeof(name),&len,&arraySize,&type,name);
        std::string uniform(name,size_t(std::max(0,int(len))));
        int index=bufferIndex(uniform);
        int packIndex=-1;
        for(size_t k=0;k<packGpu.size();++k)
            if(packGpu[k].sampler==uniform){packIndex=int(k);break;}
        int depth=depthIndex(uniform);
        int shadowColor=uniform=="shadowcolor0"?int(kBuffers):uniform=="shadowcolor1"?int(kBuffers+1):-1;
        if(depth>=0&&arraySize==1&&(type==GL_SAMPLER_2D||(type==GL_SAMPLER_2D_SHADOW&&depth>=3&&depth<5))){
            if(!stagedGraph&&!depthFrame.images[unsigned(depth)].fresh){
                reportMissing(uniform+" (depth phase)");continue;
            }
            if(result.samplers.size()>=kBuffers)
                return fail("Too many active texture samplers in "+pass.name);
            result.samplers.push_back({glGetUniformLocation(linked,name),-1,-1,
                                        unsigned(result.samplers.size()),depth,-1,type==GL_SAMPLER_2D_SHADOW});
        }else if(type==GL_SAMPLER_2D&&shadowColor>=0&&arraySize==1){
            if(!stagedGraph&&!depthFrame.colors[unsigned(shadowColor)].fresh){
                reportMissing(uniform+" (shadow color)");continue;
            }
            if(result.samplers.size()>=kBuffers)
                return fail("Too many active texture samplers in "+pass.name);
            result.samplers.push_back({glGetUniformLocation(linked,name),-1,-1,
                                         unsigned(result.samplers.size()),-1,shadowColor});
        }else if(type==GL_SAMPLER_2D&&(index>=0||packIndex>=0)&&arraySize==1){
            if(!stagedGraph&&packIndex<0&&!available[unsigned(index)]){
                reportMissing(uniform+" (geometry buffer)");continue;
            }
            if(result.samplers.size()>=kBuffers)
                return fail("Too many active texture samplers in "+pass.name);
            result.samplers.push_back({glGetUniformLocation(linked,name),index,packIndex,
                                       unsigned(result.samplers.size())});
        }else if(type==GL_INT&&arraySize==1&&uniform=="frameCounter"){
            // Actual rendered frame counter, not an invented world tick.
        }else if(type==GL_FLOAT&&arraySize==1&&
                 (uniform=="viewWidth"||uniform=="viewHeight"||
                  uniform=="aspectRatio"||uniform=="frameTimeCounter"||
                  uniform=="frameTime"||uniform=="framemod8"||uniform=="framemod2")){
            // Actual viewport, timing and pack-declared frame modulo values.
        }else if(arraySize==1&&uniformComponents(type)){
            auto const* value=findWorldUniform(uniform);
            if(!value&&!stagedGraph){reportMissing(uniform+" (world uniform)");continue;}
            if(value&&value->glType!=type){reportMissing(uniform+" (world uniform type mismatch)");continue;}
            GLint location=glGetUniformLocation(linked,name);
            if(location<0){reportMissing(uniform+" (uniform block unsupported)");continue;}
            result.worldUniforms.push_back({uniform,type,location});
        }else{
            reportMissing(uniform+" (unsupported type)");
        }
    }
    if(!missing.empty()){
        // Preserve the old geometry failure wording used by callers/tests.
        return fail("Missing real input "+missing+"; Unsupported world shader uniform or renderer resource");
    }
    result.targets=pass.targets;
    if(pass.routedOutputs){
        // Names encode the chosen colortex. The driver has already evaluated
        // the original preprocessor conditions; no guessed first directive.
        std::array<int,kBuffers> byLocation{};
        byLocation.fill(-1);
        unsigned count=0;
        for(unsigned t=0;t<kBuffers;++t){
            std::string name="optRouteTarget"+std::to_string(t);
            GLint loc=glGetFragDataLocation(linked,name.c_str());
            if(loc<0)continue;
            if(loc>=int(kBuffers)||byLocation[unsigned(loc)]!=-1)
                return fail("Invalid linked conditional output location");
            byLocation[unsigned(loc)]=int(t);++count;
        }
        if(count==0)return fail("No linked conditional render targets");
        result.targets.clear();
        for(unsigned i=0;i<count;++i){
            if(byLocation[i]<0)return fail("Noncontiguous linked render targets");
            result.targets.push_back(unsigned(byLocation[i]));
        }
    }
    result.program=linked;
    result.name=pass.name;
    result.finalPass=pass.finalPass;
    result.customVertex=!pass.vertex.empty();
    result.deferred=pass.deferred;
    return true;
}

bool uploadPackTextures(std::vector<PackTexture> const& inputs,std::string& error){
    if(inputs.size()>8){error="Too many pack textures";return false;}
    glActiveTexture(GL_TEXTURE0);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER,0);
    glPixelStorei(GL_UNPACK_ALIGNMENT,1);
    glPixelStorei(GL_UNPACK_ROW_LENGTH,0);
    glPixelStorei(GL_UNPACK_SKIP_ROWS,0);
    glPixelStorei(GL_UNPACK_SKIP_PIXELS,0);
    for(auto const& image:inputs){
        if(image.width<=0||image.height<=0||image.width>2048||image.height>2048||
           image.rgba.size()!=std::uint64_t(image.width)*image.height*4||
           packGpuBytes+image.rgba.size()>kPackTextureLimit||
           colorTargetBytes+packGpuBytes+terrainMeshBytes+depthBytes()+image.rgba.size()>kMemoryLimit){
            error="Invalid or oversized pack texture "+image.sampler;return false;
        }
        for(auto const& old:packGpu)if(old.sampler==image.sampler){
            error="Duplicate pack texture "+image.sampler;return false;
        }
        packGpu.push_back({image.sampler,0});
        auto& tex=packGpu.back().texture;
        glGenTextures(1,&tex);
        if(!tex){error="Cannot allocate pack texture";return false;}
        glBindTexture(GL_TEXTURE_2D,tex);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,image.nearest?GL_NEAREST:GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,image.nearest?GL_NEAREST:GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_REPEAT);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_REPEAT);
        glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,image.width,image.height,0,GL_RGBA,
                     GL_UNSIGNED_BYTE,image.rgba.data());
        if(glGetError()!=GL_NO_ERROR){error="Cannot upload pack texture "+image.sampler;return false;}
        packGpuBytes+=image.rgba.size();
    }
    return true;
}

bool compilePipeline(std::vector<Pass> const& passes,std::string& error) {
    if(passes.empty()||passes.size()>kMaxPasses||!passes.back().finalPass){
        error="Invalid composite pipeline: missing final pass or too many passes";return false;
    }
    GLint maxDraw=0,maxColor=0,maxUnits=0;
    glGetIntegerv(GL_MAX_DRAW_BUFFERS,&maxDraw);
    glGetIntegerv(GL_MAX_COLOR_ATTACHMENTS,&maxColor);
    glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS,&maxUnits);
    if(maxDraw<1||maxColor<1||maxUnits<int(kBuffers)){
        error="Insufficient GLES3 render targets or fragment texture units";return false;
    }
    if(!packResourcesReady){error="Java pack textures not prepared";return false;}
    for(auto const& entry:passes.front().colorFormats){
        if(entry.first>=kBuffers){error="Invalid colortex format index";return false;}
        colorFormats[entry.first]=resolveColorFormat(entry.second);
    }
    for(auto const& size:passes.front().bufferScales){
        if(size.index>=kBuffers||!std::isfinite(size.width)||!std::isfinite(size.height)||
           size.width<0.125f||size.width>1.0f||size.height<0.125f||size.height>1.0f){
            error="Unsupported Java buffer scaling directive";return false;
        }
        bufferScales[size.index]={size.width,size.height};
    }
    // Collect metadata from all active programs before validating graph
    // dependencies: temporal resources can be read before their first writer.
    struct Metadata { bool enabled=true; std::uint32_t mip=0,history=0; };
    std::vector<Metadata> metadata(passes.size());
    std::array<bool,kBuffers> available{},produced{};
    available[0]=true;needed[0]=true;
    for(unsigned n=0;n<kBuffers;++n)if(depthFrame.colors[n].fresh)available[n]=true;
    // A pack with main-world geometry is not a fullscreen-only pack,
    // even when its profile disables every deferred pass. A captured
    // backbuffer has no verified Java G-buffer encoding.
    const bool mainGeometry=std::any_of(passes.front().geometryPrograms.begin(),
        passes.front().geometryPrograms.end(),[](auto const& g){return !g.shadow;});
    sceneNeeded[0]=depthFrame.colors[0].fresh||mainGeometry;
    for(size_t i=0;i<passes.size();++i){
        auto& m=metadata[i];
        if(!evaluateEnabled(passes[i],m.enabled,m.mip,m.history,error)){
            error=passes[i].name+" program metadata: "+error;return false;
        }
        if(m.enabled)for(unsigned n=0;n<kBuffers;++n)
            if(m.history&(std::uint32_t(1)<<n)){
                // colortex0 is replaced by a new real scene every frame.
                if(n==0){error="Persistent colortex0 conflicts with captured scene";return false;}
                historyNeeded[n]=true;available[n]=true;needed[n]=true;
            }
    }
    bool stagedGraph=false;
    for(size_t i=0;i<passes.size();++i)stagedGraph|=metadata[i].enabled&&passes[i].deferred;
    bool compositeSeen=false;
    for(size_t i=0;i<passes.size();++i) {
        auto const& pass=passes[i];
        auto const& m=metadata[i];
        std::uint32_t mipmapInputs=m.mip;
        if(!m.enabled){
            if(pass.finalPass){error="Final pass cannot be disabled";return false;}
            continue;
        }
        if(pass.deferred&&(compositeSeen||pass.finalPass)){
            error="Deferred pass outside opaque stage: "+pass.name;return false;
        }
        if(!pass.deferred)compositeSeen=true;
        if(pass.finalPass!=(i+1==passes.size())||pass.targets.empty()||
           pass.targets.size()>size_t(std::min(maxDraw,maxColor))||
           (pass.finalPass&&pass.targets.size()!=1)){
            error="Invalid output targets for "+pass.name;return false;
        }
        std::array<bool,kBuffers> unique{};
        for(auto target:pass.targets){
            if(target>=kBuffers||unique[target]){
                error="Unsupported or repeated colortex target in "+pass.name;return false;
            }
            unique[target]=true;
        }
        CompiledPass p;
        if(!compileProgram(pass,available,p,error,stagedGraph)){
            error=pass.name+": "+error;return false;
        }
        if(p.targets.empty()||p.targets.size()>size_t(std::min(maxDraw,maxColor))||
           (p.finalPass&&p.targets.size()!=1)){
            glDeleteProgram(p.program);
            error="Active output mapping exceeds driver limits in "+pass.name;return false;
        }
        p.mipmapInputs=mipmapInputs;
        for(auto const& binding:p.samplers)if(binding.depth<0&&binding.shadowColor<0&&binding.packTexture<0){
            unsigned n=unsigned(binding.buffer);
            if(mipmapInputs&(std::uint32_t(1)<<n))mipNeeded[n]=true;
            if(!produced[n]&&!historyNeeded[n]&&(stagedGraph||depthFrame.colors[n].fresh)){
                // A stage may declare an external input before its actual
                // geometry/depth producer runs. No texture is considered
                // initialized until the corresponding stage validates it.
                sceneNeeded[n]=true;needed[n]=true;
                if(p.deferred)deferredInputs[n]=true;
            }
            if(stagedGraph&&n==0&&!produced[n]){
                // A final-frame backbuffer is never a staged G-buffer source.
                sceneNeeded[0]=true;
                if(p.deferred)deferredInputs[0]=true;
            }
        }
        if(!p.finalPass)for(auto t:p.targets){available[t]=true;needed[t]=true;produced[t]=true;if(p.deferred)deferredOutputs[t]=true;}
        pipeline.push_back(std::move(p));
    }
    for(unsigned i=0;i<kBuffers;++i)if(sceneNeeded[i]&&
       (bufferScales[i][0]!=1.0f||bufferScales[i][1]!=1.0f)){
        error="Scaled external geometry colortex"+std::to_string(i)+" is not yet supported";return false;
    }
    for(unsigned i=0;i<kBuffers;++i)if(historyNeeded[i]&&depthFrame.colors[i].fresh){
        error="Native scene input and persistent history conflict at colortex"+std::to_string(i);return false;
    }
    for(unsigned i=0;i<kBuffers;++i)if(historyNeeded[i]&&!produced[i]){
        error="Persistent colortex"+std::to_string(i)+" has no active producer";return false;
    }
    for(unsigned i=0;i<kBuffers;++i)if(needed[i]&&!colorFormats[i].bytes){
        error="Unsupported color attachment format for colortex"+std::to_string(i);return false;
    }
    bool compare=false;
    for(auto const& p:pipeline)for(auto const& b:p.samplers)compare|=b.compareDepth;
    if(compare){
        glGenSamplers(1,&shadowCompareSampler);
        if(!shadowCompareSampler){error="Cannot allocate shadow comparison sampler";return false;}
        glSamplerParameteri(shadowCompareSampler,GL_TEXTURE_COMPARE_MODE,GL_COMPARE_REF_TO_TEXTURE);
        glSamplerParameteri(shadowCompareSampler,GL_TEXTURE_COMPARE_FUNC,GL_LEQUAL);
        glSamplerParameteri(shadowCompareSampler,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
        glSamplerParameteri(shadowCompareSampler,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        glSamplerParameteri(shadowCompareSampler,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        glSamplerParameteri(shadowCompareSampler,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        if(glGetError()!=GL_NO_ERROR){error="Cannot configure shadow comparison sampler";return false;}
    }
    glGenVertexArrays(1,&triangleVao);
    glGenFramebuffers(1,&passFbo);
    return triangleVao&&passFbo;
}

struct SavedState {
    GLint program=0,vao=0,readFbo=0,drawFbo=0;
    GLint activeTex=GL_TEXTURE0,readBuffer=GL_BACK;
    std::array<GLint,kBuffers> tex{},sampler{};
    GLint viewport[4]{},scissorBox[4]{};
    GLint unpackPbo=0,unpackAlign=4,unpackRow=0,unpackSkipRows=0,unpackSkipPixels=0;
    GLboolean blend=false,depth=false,scissor=false,stencil=false,cull=false,discard=false;
    GLboolean depthMask=GL_TRUE,colorMask[4]{};
    SavedState() {
        glGetIntegerv(GL_CURRENT_PROGRAM,&program);
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING,&vao);
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING,&readFbo);
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&drawFbo);
        glGetIntegerv(GL_READ_BUFFER,&readBuffer);
        glGetIntegerv(GL_ACTIVE_TEXTURE,&activeTex);
        for(unsigned i=0;i<kBuffers;++i){
            glActiveTexture(GL_TEXTURE0+i);
            glGetIntegerv(GL_TEXTURE_BINDING_2D,&tex[i]);
            glGetIntegerv(GL_SAMPLER_BINDING,&sampler[i]);
        }
        glActiveTexture(GLenum(activeTex));
        glGetIntegerv(GL_VIEWPORT,viewport);
        glGetIntegerv(GL_SCISSOR_BOX,scissorBox);
        glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING,&unpackPbo);
        glGetIntegerv(GL_UNPACK_ALIGNMENT,&unpackAlign);
        glGetIntegerv(GL_UNPACK_ROW_LENGTH,&unpackRow);
        glGetIntegerv(GL_UNPACK_SKIP_ROWS,&unpackSkipRows);
        glGetIntegerv(GL_UNPACK_SKIP_PIXELS,&unpackSkipPixels);
        blend=glIsEnabled(GL_BLEND);
        depth=glIsEnabled(GL_DEPTH_TEST);
        scissor=glIsEnabled(GL_SCISSOR_TEST);
        stencil=glIsEnabled(GL_STENCIL_TEST);
        cull=glIsEnabled(GL_CULL_FACE);
        discard=glIsEnabled(GL_RASTERIZER_DISCARD);
        glGetBooleanv(GL_DEPTH_WRITEMASK,&depthMask);
        glGetBooleanv(GL_COLOR_WRITEMASK,colorMask);
    }
    void restore() const {
        glBindFramebuffer(GL_READ_FRAMEBUFFER,GLuint(readFbo));
        glReadBuffer(GLenum(readBuffer));
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER,GLuint(drawFbo));
        glUseProgram(GLuint(program));
        glBindVertexArray(GLuint(vao));
        glViewport(viewport[0],viewport[1],viewport[2],viewport[3]);
        glScissor(scissorBox[0],scissorBox[1],scissorBox[2],scissorBox[3]);
        if(blend)glEnable(GL_BLEND);else glDisable(GL_BLEND);
        if(depth)glEnable(GL_DEPTH_TEST);else glDisable(GL_DEPTH_TEST);
        if(scissor)glEnable(GL_SCISSOR_TEST);else glDisable(GL_SCISSOR_TEST);
        if(stencil)glEnable(GL_STENCIL_TEST);else glDisable(GL_STENCIL_TEST);
        if(cull)glEnable(GL_CULL_FACE);else glDisable(GL_CULL_FACE);
        if(discard)glEnable(GL_RASTERIZER_DISCARD);else glDisable(GL_RASTERIZER_DISCARD);
        glDepthMask(depthMask);
        glColorMask(colorMask[0],colorMask[1],colorMask[2],colorMask[3]);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER,GLuint(unpackPbo));
        glPixelStorei(GL_UNPACK_ALIGNMENT,unpackAlign);
        glPixelStorei(GL_UNPACK_ROW_LENGTH,unpackRow);
        glPixelStorei(GL_UNPACK_SKIP_ROWS,unpackSkipRows);
        glPixelStorei(GL_UNPACK_SKIP_PIXELS,unpackSkipPixels);
        for(unsigned i=0;i<kBuffers;++i){
            glActiveTexture(GL_TEXTURE0+i);
            glBindTexture(GL_TEXTURE_2D,GLuint(tex[i]));
            glBindSampler(i,GLuint(sampler[i]));
        }
        glActiveTexture(GLenum(activeTex));
    }
};

bool allocateTexture(GLuint& texture,int w,int h,FormatInfo const& format) {
    glGenTextures(1,&texture);
    if(!texture)return false;
    glBindTexture(GL_TEXTURE_2D,texture);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D,0,format.internal,w,h,0,format.channels,format.type,nullptr);
    return glGetError()==GL_NO_ERROR;
}

bool preparePackResources(std::string& error){
    if(packResourcesReady)return true;
    if(selectedSource.empty()){error="No selected Java pack";return false;}
    SavedState saved;
    bool ok=uploadPackTextures(selectedSource.front().packTextures,error);
    saved.restore();
    if(!ok){discardPackResources();return false;}
    packResourcesReady=true;
    return true;
}
bool ensureTargets(int width,int height,std::string& error) {
    if(width==textureWidth&&height==textureHeight&&outputTex)return true;
    for(auto& pair:textures){glDeleteTextures(2,pair.data());pair={};}
    if(outputTex){glDeleteTextures(1,&outputTex);outputTex=0;}
    textureWidth=textureHeight=0;colorTargetBytes=0;mipValid={};front={};
    if(width<=0||height<=0||width>4096||height>4096){error="Unsupported viewport size";return false;}
    std::uint64_t basePixels=std::uint64_t(width)*height;
    std::uint64_t bytes=basePixels*4+packGpuBytes;
    for(unsigned i=0;i<kBuffers;++i)if(needed[i]){
        targetWidths[i]=scaledWidth(i,width);targetHeights[i]=scaledHeight(i,height);
        std::uint64_t pixels=std::uint64_t(targetWidths[i])*targetHeights[i];
        std::uint64_t chain=pixels;
        if(mipNeeded[i])for(int w=targetWidths[i],h=targetHeights[i];w>1||h>1;){
            w=std::max(1,w/2);h=std::max(1,h/2);chain+=std::uint64_t(w)*h;
        }
        bytes+=2*(mipNeeded[i]?chain:pixels)*colorFormats[i].bytes;
    }
    if(bytes+terrainMeshBytes+depthBytes()>kMemoryLimit){error="Cannot allocate independent GLES3 targets within 128 MiB budget";return false;}
    glActiveTexture(GL_TEXTURE0);
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER,0);
    glPixelStorei(GL_UNPACK_ALIGNMENT,1);
    for(unsigned i=0;i<kBuffers;++i)if(needed[i]){
        for(auto& t:textures[i])
            if(!allocateTexture(t,targetWidths[i],targetHeights[i],colorFormats[i])){
            error="Driver cannot allocate declared color format for colortex"+std::to_string(i);return false;
        }
    }
    if(!allocateTexture(outputTex,width,height,FormatInfo{})){error="Cannot allocate final color target";return false;}
    // Defined initial history only; subsequent frames read the actual
    // previous shader output. Do not initialize nonexistent geometry.
    glBindFramebuffer(GL_FRAMEBUFFER,passFbo);
    GLint maxDraw=0,maxColor=0;
    glGetIntegerv(GL_MAX_DRAW_BUFFERS,&maxDraw);
    glGetIntegerv(GL_MAX_COLOR_ATTACHMENTS,&maxColor);
    for(int n=0;n<std::min({maxDraw,maxColor,int(kBuffers)});++n)
        glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0+n,GL_TEXTURE_2D,0,0);
    const GLenum draw=GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1,&draw);glReadBuffer(draw);
    glDisable(GL_SCISSOR_TEST);glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
    const GLfloat zero[4]={0,0,0,0};
    for(unsigned i=0;i<kBuffers;++i)if(historyNeeded[i]){
        for(GLuint t:textures[i]){
            glFramebufferTexture2D(GL_FRAMEBUFFER,draw,GL_TEXTURE_2D,t,0);
            if(glCheckFramebufferStatus(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE){
                error="Cannot initialize history attachment colortex"+std::to_string(i);return false;
            }
            glClearBufferfv(GL_COLOR,0,zero);
        }
    }
    glFramebufferTexture2D(GL_FRAMEBUFFER,draw,GL_TEXTURE_2D,0,0);
    glBindFramebuffer(GL_FRAMEBUFFER,0);glReadBuffer(GL_BACK);
    if(glGetError()!=GL_NO_ERROR){error="Cannot initialize history buffers";return false;}
    textureWidth=width;textureHeight=height;colorTargetBytes=bytes-packGpuBytes;
    return true;
}

void setUniforms(CompiledPass const& pass,int width,int height,float time,float dt) {
    glUseProgram(pass.program);
    for(auto const& b:pass.samplers){
        unsigned unit=b.unit;
        glActiveTexture(GL_TEXTURE0+unit);
        glBindSampler(unit,b.compareDepth?shadowCompareSampler:0);
        GLuint texture=b.depth>=0?depthFrame.images[unsigned(b.depth)].tex:
                      b.shadowColor>=0?depthFrame.colors[unsigned(b.shadowColor)].tex:
                      b.packTexture>=0?packGpu[unsigned(b.packTexture)].texture:
                      textures[unsigned(b.buffer)][front[unsigned(b.buffer)]];
        glBindTexture(GL_TEXTURE_2D,texture);
        if(b.depth<0&&b.shadowColor<0&&b.packTexture<0){
            unsigned index=unsigned(b.buffer),side=front[index];
            bool mip=(pass.mipmapInputs&(std::uint32_t(1)<<index))!=0;
            if(mip&&!mipValid[index][side]){
                glGenerateMipmap(GL_TEXTURE_2D);
                mipValid[index][side]=true;
            }
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,mip?GL_LINEAR_MIPMAP_LINEAR:GL_LINEAR);
        }
        if(b.location>=0)glUniform1i(b.location,int(unit));
    }
    auto set=[&](char const* name,float value){
        GLint loc=glGetUniformLocation(pass.program,name);
        if(loc>=0)glUniform1f(loc,value);
    };
    set("viewWidth",float(width));set("viewHeight",float(height));
    set("aspectRatio",float(width)/float(height));set("frameTimeCounter",time);
    set("frameTime",dt);
    set("framemod8",float(frameCounter%8));set("framemod2",float(frameCounter%2));
    GLint frameLoc=glGetUniformLocation(pass.program,"frameCounter");
    if(frameLoc>=0)glUniform1i(frameLoc,int(frameCounter));
    for(auto const& binding:pass.worldUniforms)
        uploadWorldUniform(binding,*findWorldUniform(binding.name));
}

bool hasDeferred(){return std::any_of(pipeline.begin(),pipeline.end(),[](auto const& p){return p.deferred;});}

bool validateStage(bool deferred,int width,int height,std::string& error){
    for(auto const& pass:pipeline)if(pass.deferred==deferred)for(auto const& binding:pass.samplers){
        if(binding.depth>=0){
            auto const& d=depthFrame.images[unsigned(binding.depth)];
            bool scene=binding.depth<3||binding.depth==5;
            if(!d.fresh||(scene&&(d.width!=width||d.height!=height))){
                auto name=binding.depth==5?"optNativeTerrainDepth":scene?"depthtex"+std::to_string(binding.depth):
                    "shadowtex"+std::to_string(binding.depth-3);
                error="Missing or mismatched current-frame "+name+" in "+pass.name;return false;
            }
        }
        if(binding.shadowColor>=0&&!depthFrame.colors[unsigned(binding.shadowColor)].fresh){
            error="Missing current-frame shadowcolor"+std::to_string(binding.shadowColor-int(kBuffers))+" in "+pass.name;return false;
        }
    }
    for(auto const& pass:pipeline)if(pass.deferred==deferred)for(auto const& binding:pass.worldUniforms){
        auto const* value=findWorldUniform(binding.name);
        if(!value||value->glType!=binding.type){
            error="Missing current-frame world uniform "+binding.name+" in "+pass.name;
            return false;
        }
    }
    return true;
}
bool seedScene(unsigned index,int width,int height,std::string& error){
    auto const& d=depthFrame.colors[index];
    if(!d.fresh||d.width!=width||d.height!=height||d.format.internal!=colorFormats[index].internal){
        error="Missing or mismatched native scene colortex"+std::to_string(index)+
            " (fresh="+std::to_string(d.fresh)+", size="+std::to_string(d.width)+"x"+std::to_string(d.height)+
            ", actual format="+std::to_string(d.format.internal)+", expected="+std::to_string(colorFormats[index].internal)+")";return false;
    }
    glBindFramebuffer(GL_FRAMEBUFFER,passFbo);
    GLint maxDraw=0,maxColor=0;
    glGetIntegerv(GL_MAX_DRAW_BUFFERS,&maxDraw);
    glGetIntegerv(GL_MAX_COLOR_ATTACHMENTS,&maxColor);
    for(int n=0;n<std::min({maxDraw,maxColor,int(kBuffers)});++n)
        glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0+n,GL_TEXTURE_2D,0,0);
    const GLenum draw=GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1,&draw);glReadBuffer(draw);
    glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER,draw,GL_TEXTURE_2D,textures[index][front[index]],0);
    if(glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE){
        error="Incomplete native scene target colortex"+std::to_string(index);return false;
    }
    glDisable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER,d.fbo);
    glBlitFramebuffer(0,0,width,height,0,0,width,height,GL_COLOR_BUFFER_BIT,GL_NEAREST);
    if(glGetError()!=GL_NO_ERROR){error="Cannot seed native scene colortex"+std::to_string(index);return false;}
    mipValid[index][front[index]]=false;return true;
}
void beginFrameTiming(){
    if(frameClockReady)return;
    static const auto started=std::chrono::steady_clock::now();
    static auto last=started;
    auto now=std::chrono::steady_clock::now();
    frameTime=std::chrono::duration<float>(now-started).count();
    frameDelta=std::chrono::duration<float>(now-last).count();last=now;
    frameClockReady=true;
    depthFrame.frameTime=now;
}
bool drawStage(bool deferred,int width,int height,std::string& error){
    glDisable(GL_BLEND);glDisable(GL_DEPTH_TEST);glDisable(GL_STENCIL_TEST);
    glDisable(GL_SCISSOR_TEST);glDisable(GL_CULL_FACE);glDisable(GL_RASTERIZER_DISCARD);
    glDepthMask(GL_FALSE);glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
    glViewport(0,0,width,height);glBindVertexArray(triangleVao);
    glBindFramebuffer(GL_FRAMEBUFFER,passFbo);
    for(auto const& pass:pipeline){
        if(pass.deferred!=deferred)continue;
        // Attach write-side texture(s) distinct from every sampled read-side.
        // MRT locations index the directive list, not the colortex number.
        int passWidth=width,passHeight=height;
        if(!pass.finalPass){
            passWidth=targetWidths[pass.targets[0]];
            passHeight=targetHeights[pass.targets[0]];
            for(auto index:pass.targets)if(targetWidths[index]!=passWidth||
                targetHeights[index]!=passHeight){
                error=pass.name+": scaled MRT targets have incompatible sizes";
                return false;
            }
        }
        glViewport(0,0,passWidth,passHeight);
        GLint maxDraw=0,maxColor=0;
        glGetIntegerv(GL_MAX_DRAW_BUFFERS,&maxDraw);
        glGetIntegerv(GL_MAX_COLOR_ATTACHMENTS,&maxColor);
        unsigned slots=unsigned(std::min({maxDraw,maxColor,int(kBuffers)}));
        for(unsigned i=0;i<slots;++i)
            glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0+i,GL_TEXTURE_2D,0,0);
        std::vector<GLenum> draws;
        for(unsigned i=0;i<pass.targets.size();++i){
            unsigned t=pass.targets[i];
            GLenum attachment=GL_COLOR_ATTACHMENT0+i;
            GLuint write=pass.finalPass?outputTex:textures[t][1-front[t]];
            glFramebufferTexture2D(GL_FRAMEBUFFER,attachment,GL_TEXTURE_2D,write,0);
            draws.push_back(attachment);
        }
        glDrawBuffers(GLsizei(draws.size()),draws.data());
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        if(glCheckFramebufferStatus(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE){
            error=pass.name+": incomplete render-target framebuffer";return false;
        }
        // Deterministic initialization of newly produced buffers. No synthetic
        // scene depth, shadow or normal textures are ever provided as inputs.
        const GLfloat zero[4]={0,0,0,0};
        for(unsigned i=0;i<draws.size();++i)glClearBufferfv(GL_COLOR,i,zero);
        setUniforms(pass,width,height,frameTime,frameDelta);
        if(pass.customVertex)glDrawArrays(GL_TRIANGLES,0,6);
        else glDrawArrays(GL_TRIANGLES,0,3);
        if(glGetError()!=GL_NO_ERROR){error=pass.name+": GLES3 pass execution failed";return false;}
        if(!pass.finalPass)for(auto t:pass.targets){front[t]=1-front[t];mipValid[t][front[t]]=false;}
    }
    return true;
}
bool renderOpaqueStage(int width,int height,std::string& error){
    if(!hasDeferred()){error="No active deferred graph";return false;}
    if(deferredReady){error="Deferred phase already executed";return false;}
    if(!validateStage(true,width,height,error)||!ensureTargets(width,height,error))return false;
    for(unsigned i=0;i<kBuffers;++i)if(!historyNeeded[i])front[i]=0;
    for(unsigned i=0;i<kBuffers;++i){
        opaqueSerial[i]=depthFrame.colors[i].serial;
        if(deferredInputs[i]&&!seedScene(i,width,height,error))return false;
    }
    beginFrameTiming();
    if(!drawStage(true,width,height,error))return false;
    deferredReady=true;return true;
}
bool renderPipeline(int width,int height,std::string& error,GLuint destination=0,bool publish=true){
    bool staged=hasDeferred();
    if(staged&&(!deferredReady||width!=textureWidth||height!=textureHeight)){
        error="Missing current-frame opaque deferred phase";return false;
    }
    if(!validateStage(false,width,height,error))return false;
    glBindFramebuffer(GL_FRAMEBUFFER,0);glReadBuffer(GL_BACK);
    if(!ensureTargets(width,height,error))return false;
    if(!staged){
        for(unsigned i=0;i<kBuffers;++i)if(!historyNeeded[i])front[i]=0;
        beginFrameTiming();
    }
    // In staged mode only a newly captured native attachment may replace
    // an opaque input or a deferred output. This is how the adapter submits
    // the result of subsequent translucent geometry into the shared graph.
    for(unsigned i=0;i<kBuffers;++i){
        auto const& d=depthFrame.colors[i];
        bool updated=staged&&d.fresh&&d.serial>opaqueSerial[i]&&needed[i]&&!historyNeeded[i];
        if(updated|| (sceneNeeded[i]&&(!staged||!deferredInputs[i])&&!deferredOutputs[i])){
            if(!seedScene(i,width,height,error))return false;
        }
    }
    if(!sceneNeeded[0]&&!staged){
        if(!publish){error="Private world graph requires mapped scene color";return false;}
        glBindFramebuffer(GL_READ_FRAMEBUFFER,0);glReadBuffer(GL_BACK);
        glActiveTexture(GL_TEXTURE0);glBindSampler(0,0);
        glBindTexture(GL_TEXTURE_2D,textures[0][0]);
        glCopyTexSubImage2D(GL_TEXTURE_2D,0,0,0,0,0,width,height);
        mipValid[0][0]=false;
        if(glGetError()!=GL_NO_ERROR){error="Cannot capture actual Bedrock backbuffer";return false;}
    }
    if(staged&&!deferredOutputs[0]&&!deferredInputs[0]&&!depthFrame.colors[0].fresh){
        error="Missing current-frame staged scene color";return false;
    }
    if(!drawStage(false,width,height,error))return false;
    // Private terrain candidates never replace the native world or HUD.
    if(publish){
        glBindFramebuffer(GL_READ_FRAMEBUFFER,passFbo);
        glReadBuffer(GL_COLOR_ATTACHMENT0);
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER,destination);
        glBlitFramebuffer(0,0,width,height,0,0,width,height,GL_COLOR_BUFFER_BIT,GL_NEAREST);
        if(glGetError()!=GL_NO_ERROR){error="Cannot present Java composite output";return false;}
    }
    frameCounter=(frameCounter+1)%720720;
    return true;
}

} // namespace

void requestPipeline(std::vector<Pass> passes,std::string label) {
    shaderdiagnostics::record("Shader request",label+"; passes="+std::to_string(passes.size()));
    size_t total=0,images=0;
    bool badImages=false;
    for(size_t i=0;i<passes.size();++i){
        auto const& p=passes[i];
        total+=p.fragment.size()+p.vertex.size()+p.enabledProbe.size();
        if(i!=0&&(!p.packTextures.empty()||!p.colorFormats.empty()||!p.bufferScales.empty()||
                 !p.geometryPrograms.empty()||!p.blockRules.empty()||!p.customUniforms.empty()||p.declaredBufferClears))badImages=true;
        if(p.bufferScales.size()>kBuffers)badImages=true;
        std::array<bool,kBuffers> scalesSeen{};
        for(auto const& scale:p.bufferScales){
            if(scale.index>=kBuffers){badImages=true;continue;}
            if(scalesSeen[scale.index]||scale.index==0||
                !std::isfinite(scale.width)||!std::isfinite(scale.height)||
                scale.width<0.125f||scale.width>1.0f||scale.height<0.125f||scale.height>1.0f)badImages=true;
            scalesSeen[scale.index]=true;
        }
        if(p.customUniforms.size()>256)badImages=true;
        if(p.shadowSettings&&(i!=0||!shaderbridge::camera::validShadowSettings(*p.shadowSettings)))badImages=true;
        if(p.nativeTerrainPhase&&(i!=0||!p.geometryPrograms.empty()||p.shadowSettings))badImages=true;
        if(p.controlledWorldTest&&(i!=0||!p.observedWorldTest))badImages=true;
        if(p.observedWorldTest){
            const bool shadowProgram=std::any_of(p.geometryPrograms.begin(),p.geometryPrograms.end(),
                [](auto const& g){return g.name=="shadow"&&g.shadow;});
            const bool deferredProgram=std::any_of(passes.begin(),passes.end(),[](auto const& pass){return pass.deferred;});
            if(i!=0||p.nativeTerrainPhase||p.directTerrainColor||
               bool(p.shadowSettings)!=shadowProgram||(!shadowProgram&&!deferredProgram)||
               (p.controlledWorldTest&&!shadowProgram)||
               std::none_of(p.geometryPrograms.begin(),p.geometryPrograms.end(),[](auto const& g){return g.name=="gbuffers_terrain"&&!g.shadow;}))
                badImages=true;
        }
        if(p.directTerrainColor&&(i!=0||p.nativeTerrainPhase||p.shadowSettings||p.deferred||
           passes.size()!=1||!p.finalPass||p.targets!=std::vector<unsigned>{0}||
           p.geometryPrograms.size()!=1||p.geometryPrograms.front().name!="gbuffers_terrain"||
           p.geometryPrograms.front().shadow||!p.bufferScales.empty()||!p.blockRules.empty()))
            badImages=true;
        for(auto const& rule:p.customUniforms)if(rule.nodes.empty()||rule.nodes.size()>512)badImages=true;
        if(p.blockRules.size()>32768)badImages=true;
        if(p.geometryPrograms.size()>32)badImages=true;
        std::vector<std::string> names;
        for(auto const& g:p.geometryPrograms){
            if(g.name.empty()||g.name.size()>64||g.vertex.empty()||g.fragment.empty()||
                std::find(names.begin(),names.end(),g.name)!=names.end())badImages=true;
            names.push_back(g.name);
            total+=g.vertex.size()+g.fragment.size()+g.enabledProbe.size();
        }
        if(p.colorFormats.size()>kBuffers)badImages=true;
        std::array<bool,kBuffers> formatSeen{};
        for(auto const& entry:p.colorFormats){
            if(entry.first>=kBuffers||entry.second.empty()||entry.second.size()>32){badImages=true;continue;}
            if(formatSeen[entry.first])badImages=true;
            formatSeen[entry.first]=true;
        }
        if(p.packTextures.size()>8)badImages=true;
        for(auto const& image:p.packTextures){
            if(image.rgba.size()>kPackTextureLimit-images){badImages=true;break;}
            images+=image.rgba.size();
        }
    }
    std::lock_guard lock(mu);
    if(passes.empty()||passes.size()>kMaxPasses||total>12*1024*1024||badImages){
        pendingAction=2;requestedActive=false;wantsNativeCapture=false;
        pendingPasses.clear();
        failed=true;lastStatus="Java composite graph exceeds pass/source budget";
        shaderdiagnostics::record("Runtime waiting/error",lastStatus);
        return;
    }
    wantsNativeCapture=true;
    wantsNativeTerrain=passes.front().nativeTerrainPhase;
    pendingPasses=std::move(passes);
    pendingLabel=std::move(label);
    pendingAction=1;lastStatus="Compiling ordered Java composite graph";
    failed=false;
}

void requestEnable(std::string fragment,std::string label) {
    requestPipeline({Pass{"final",std::move(fragment),{0},true}},std::move(label));
}

void requestDisable() {
    shaderdiagnostics::record("Shader request","Disabled");
    wantsNativeTerrain=false;
    wantsNativeCapture=false;
    requestedActive=false;
    std::lock_guard lock(mu);
    pendingAction=2;pendingPasses.clear();
    lastStatus="World postprocess disabled";failed=false;
}

bool captureRequested(){return wantsNativeCapture.load(std::memory_order_relaxed);}
bool nativeTerrainRequested(){return wantsNativeTerrain.load(std::memory_order_relaxed)&&captureRequested();}
bool directTerrainRequested(){
    return captureRequested()&&eglGetCurrentContext()!=EGL_NO_CONTEXT&&
        eglGetCurrentContext()==context&&eglGetCurrentSurface(EGL_DRAW)==pipelineSurface&&
        !selectedSource.empty()&&selectedSource.front().directTerrainColor;
}

Status status() {
    std::lock_guard lock(mu);
    return {requestedActive.load()&&!failed,failed,lastStatus};
}
RenderMetrics metrics(){
    std::lock_guard lock(mu);
    return renderMetrics;
}

static bool captureColorAttachment(unsigned colortex,unsigned framebuffer,unsigned attachment,
                       std::string const& format,int width,int height,std::string& error){
    if(eglGetCurrentContext()==EGL_NO_CONTEXT){error="No EGL render context";return false;}
    syncDepthContext();
    if(colortex>=depthFrame.colors.size()){error="Invalid color snapshot index";return false;}
    auto& d=depthFrame.colors[colortex];d.fresh=false;
    FormatInfo fmt=resolveColorFormat(format);
    if(!fmt.bytes||width<=0||height<=0||width>4096||height>4096){
        error="Unsupported scene color format or dimensions";return false;
    }
    std::uint64_t bytes=std::uint64_t(width)*height*fmt.bytes;
    if(colorTargetBytes+packGpuBytes+terrainMeshBytes+depthBytes()-d.bytes+bytes>kMemoryLimit){
        error="Scene color exceeds GPU memory budget";return false;
    }
    SavedState saved;
    GLint sourceRead=GL_NONE;
    bool sourceBound=false;
    auto finish=[&](bool ok,char const* message){
        if(sourceBound){
            glBindFramebuffer(GL_READ_FRAMEBUFFER,GLuint(framebuffer));
            glReadBuffer(GLenum(sourceRead));
        }
        saved.restore();
        if(!ok){error=message;d.fresh=false;}
        return ok;
    };
    if(glGetError()!=GL_NO_ERROR)return finish(false,"Pre-existing GLES error at scene color capture");
    GLint maxColor=0;glGetIntegerv(GL_MAX_COLOR_ATTACHMENTS,&maxColor);
    if(framebuffer?(attachment>=unsigned(maxColor)):(attachment!=0))
        return finish(false,"Invalid native scene attachment");
    GLenum read=framebuffer?GL_COLOR_ATTACHMENT0+attachment:GL_BACK;
    glBindFramebuffer(GL_FRAMEBUFFER,GLuint(framebuffer));
    GLint samples=0;glGetIntegerv(GL_SAMPLES,&samples);
    if(samples!=0||glCheckFramebufferStatus(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE)
        return finish(false,"Scene source must be a complete single-sample framebuffer");
    GLint red=0;
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER,read,
        GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE,&red);
    if(red<=0||glGetError()!=GL_NO_ERROR)return finish(false,"Native color attachment not present");
    glGetIntegerv(GL_READ_BUFFER,&sourceRead);
    sourceBound=true;
    if(!d.tex||d.width!=width||d.height!=height||d.format.internal!=fmt.internal){
        releaseColor(d);
        glActiveTexture(GL_TEXTURE0);glBindSampler(0,0);
        glBindBuffer(GL_PIXEL_UNPACK_BUFFER,0);
        if(!allocateTexture(d.tex,width,height,fmt)){
            releaseColor(d);return finish(false,"Cannot allocate native scene color texture");
        }
        glGenFramebuffers(1,&d.fbo);
        glBindFramebuffer(GL_FRAMEBUFFER,d.fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,d.tex,0);
        const GLenum draw=GL_COLOR_ATTACHMENT0;glDrawBuffers(1,&draw);glReadBuffer(draw);
        if(!d.fbo||glCheckFramebufferStatus(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE||
           glGetError()!=GL_NO_ERROR){
            releaseColor(d);return finish(false,"Cannot allocate native scene color framebuffer");
        }
        d.width=width;d.height=height;d.format=fmt;d.bytes=bytes;
    }
    glDisable(GL_SCISSOR_TEST);glDisable(GL_RASTERIZER_DISCARD);
    glBindFramebuffer(GL_READ_FRAMEBUFFER,GLuint(framebuffer));
    glReadBuffer(read);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,d.fbo);
    glBlitFramebuffer(0,0,width,height,0,0,width,height,GL_COLOR_BUFFER_BIT,GL_NEAREST);
    if(glGetError()!=GL_NO_ERROR)return finish(false,"Native scene color copy failed");
    d.serial=++snapshotSerial;d.fresh=true;return finish(true,"");
}

bool captureSceneColor(unsigned colortex,unsigned framebuffer,unsigned attachment,
                       std::string const& format,int width,int height,std::string& error){
    if(colortex>=kBuffers){error="Invalid scene color index";return false;}
    return captureColorAttachment(colortex,framebuffer,attachment,format,width,height,error);
}
bool captureShadowColor(unsigned index,unsigned framebuffer,unsigned attachment,
                       std::string const& format,int width,int height,std::string& error){
    if(index>=2){error="Invalid shadow color index";return false;}
    return captureColorAttachment(kBuffers+index,framebuffer,attachment,format,width,height,error);
}

bool publishWorldUniforms(std::vector<WorldUniform> const& values,std::string& error){
    if(eglGetCurrentContext()==EGL_NO_CONTEXT){error="No EGL render context";return false;}
    syncDepthContext();
    if(values.size()>128){error="Too many world uniforms";return false;}
    // Validate the whole batch before committing it to the frame.
    auto next=depthFrame.uniforms;
    for(auto const& v:values){
        int components=uniformComponents(v.glType);
        bool valid=!v.name.empty()&&v.name.size()<128&&components>0;
        for(char c:v.name)if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||
                               (c>='0'&&c<='9')||c=='_'))valid=false;
        if(valid&&!integerUniform(v.glType))
            for(int i=0;i<components;++i)if(!std::isfinite(v.floats[i]))valid=false;
        if(!valid){error="Invalid world uniform "+v.name;return false;}
        auto old=std::find_if(next.begin(),next.end(),[&](auto const& x){return x.name==v.name;});
        if(old!=next.end()){
            if(old->glType!=v.glType){error="World uniform type changed: "+v.name;return false;}
            *old=v;
        }else next.push_back(v);
        if(next.size()>128){error="Too many world uniforms in frame";return false;}
    }
    // An independent camera update cannot leave a previously validated
    // atomic camera snapshot available for chunk transforms.
    for(auto const& v:values)if(v.name=="cameraPosition"||v.name=="gbufferModelView"||
        v.name=="gbufferProjection"||v.name=="gbufferModelViewInverse"||
        v.name=="gbufferProjectionInverse"||v.name=="near"||v.name=="far")
        depthFrame.javaCamera.reset();
    depthFrame.uniforms=std::move(next);deriveCamera();refreshCustomUniforms();
    return true;
}

bool publishNativeEyeInputs(shaderbridge::eyeinputs::Sample const& sample,shaderbridge::camera::Vec const& camera,std::string& error){
    namespace eye=shaderbridge::eyeinputs;
    if(eglGetCurrentContext()==EGL_NO_CONTEXT||eglGetCurrentContext()!=context||
       eglGetCurrentSurface(EGL_DRAW)!=pipelineSurface||!captureRequested()||
       !eye::matches(sample,shaderbridge::nativematerial::registry.activeGeneration(),camera)){
        error="Eye inputs require matching live-world and camera evidence";return false;
    }
    syncDepthContext();
    std::vector<WorldUniform> values;
    if(auto relative=eye::relative(sample,camera)){
        WorldUniform position;position.name="eyePosition";position.glType=GL_FLOAT_VEC3;
        WorldUniform offset;offset.name="relativeEyePosition";offset.glType=GL_FLOAT_VEC3;
        for(unsigned i=0;i<3;++i){position.floats[i]=float((*sample.eye)[i]);offset.floats[i]=float((*relative)[i]);}
        values.push_back(position);values.push_back(offset);
    }
    if(sample.medium&&*sample.medium>=0&&*sample.medium<=3){
        WorldUniform u;u.name="isEyeInWater";u.glType=GL_INT;u.ints[0]=*sample.medium;values.push_back(u);
    }
    auto next=depthFrame.eyeSmooth;
    bool lightPublished=false;
    if(sample.light&&sample.light->valid()&&!selectedSource.empty()){
        auto smoothed=next.update(sample.world,*sample.light,selectedSource.front().eyeBrightnessHalfLife,
            shaderbridge::nativecamera::Clock::now());
        if(smoothed){
            auto raw=sample.light->java();
            WorldUniform a;a.name="eyeBrightness";a.glType=GL_INT_VEC2;a.ints[0]=raw[0];a.ints[1]=raw[1];
            WorldUniform b;b.name="eyeBrightnessSmooth";b.glType=GL_INT_VEC2;b.ints[0]=(*smoothed)[0];b.ints[1]=(*smoothed)[1];
            values.push_back(a);values.push_back(b);lightPublished=true;
        }
    }
    if(values.empty()){error="No verified native eye inputs";return false;}
    if(!publishWorldUniforms(values,error))return false;
    if(lightPublished){depthFrame.eyeSmooth=next;depthFrame.eyePublished=true;}
    return true;
}

bool publishNativeBiome(std::string const& name,std::string& error){
    if(eglGetCurrentContext()==EGL_NO_CONTEXT||eglGetCurrentContext()!=context||
       eglGetCurrentSurface(EGL_DRAW)!=pipelineSurface||!captureRequested()){
        error="Native biome requires current render context";return false;
    }
    syncDepthContext();
    depthFrame.nativeBiomeSymbol=shaderbridge::nativecamera::biomeSymbol(name);
    refreshCustomUniforms();
    if(depthFrame.nativeBiomeSymbol.empty()){error="Unknown native biome";return false;}
    error.clear();return true;
}

bool publishJavaCamera(shaderbridge::camera::Vec const& eye,
    shaderbridge::camera::Matrix const& view,shaderbridge::camera::Matrix const& projection,
    std::string& error){
    shaderbridge::camera::FrameCamera f;
    if(!shaderbridge::camera::frameCamera(eye,view,projection,f)){
        error="Invalid verified Java camera matrices or position";return false;
    }
    if(eglGetCurrentContext()==EGL_NO_CONTEXT||eglGetCurrentContext()!=context||
       eglGetCurrentSurface(EGL_DRAW)!=pipelineSurface||!captureRequested()){
        error="Java camera requires selected render context";return false;
    }
    std::vector<WorldUniform> values;
    auto matrix=[&](char const* name,shaderbridge::camera::Matrix const& m){
        WorldUniform u;u.name=name;u.glType=GL_FLOAT_MAT4;u.floats=m;values.push_back(u);
    };
    matrix("gbufferModelView",f.view);matrix("gbufferModelViewInverse",f.viewInverse);
    matrix("gbufferProjection",f.projection);matrix("gbufferProjectionInverse",f.projectionInverse);
    WorldUniform pos;pos.name="cameraPosition";pos.glType=GL_FLOAT_VEC3;
    for(unsigned i=0;i<3;++i)pos.floats[i]=float(eye[i]);
    values.push_back(pos);
    WorldUniform frac;frac.name="cameraPositionFract";frac.glType=GL_FLOAT_VEC3;
    WorldUniform whole;whole.name="cameraPositionInt";whole.glType=GL_INT_VEC3;
    for(unsigned i=0;i<3;++i){
        double floor=std::floor(eye[i]);
        frac.floats[i]=float(eye[i]-floor);whole.ints[i]=int(floor);
    }
    values.push_back(frac);values.push_back(whole);
    WorldUniform altitude;altitude.name="eyeAltitude";altitude.glType=GL_FLOAT;
    altitude.floats[0]=float(eye[1]);values.push_back(altitude);
    for(auto const& clip:std::array<std::pair<char const*,float>,2>{{{"near",f.nearClip},{"far",f.farClip}}}){
        WorldUniform u;u.name=clip.first;u.glType=GL_FLOAT;u.floats[0]=clip.second;values.push_back(u);
    }
    if(!publishWorldUniforms(values,error))return false;
    depthFrame.javaCamera=f;refreshCustomUniforms();error.clear();return true;
}

bool captureProgramUniforms(unsigned program,std::vector<UniformMapping> const& mappings,
                            std::string& error){
    if(eglGetCurrentContext()==EGL_NO_CONTEXT||!program||!glIsProgram(program)){
        error="No valid native GLES program";return false;
    }
    if(mappings.empty()||mappings.size()>128){error="Invalid uniform mapping count";return false;}
    GLint linked=0,count=0;
    glGetProgramiv(program,GL_LINK_STATUS,&linked);
    if(!linked){error="Native program not linked";return false;}
    glGetProgramiv(program,GL_ACTIVE_UNIFORMS,&count);
    std::vector<WorldUniform> values;
    for(auto const& mapping:mappings){
        if(!uniformComponents(mapping.glType)){error="Unsupported mapped type";return false;}
        bool matched=false;
        for(GLint n=0;n<count;++n){
            GLchar name[256]{};GLsizei len=0;GLint size=0;GLenum type=0;
            glGetActiveUniform(program,GLuint(n),sizeof(name),&len,&size,&type,name);
            if(mapping.nativeName!=std::string(name,size_t(std::max(0,int(len)))))continue;
            if(size!=1||type!=mapping.glType)break;
            GLint location=glGetUniformLocation(program,name);
            if(location<0)break;
            WorldUniform value;value.name=mapping.javaName;value.glType=type;
            if(integerUniform(type))glGetUniformiv(program,location,value.ints.data());
            else glGetUniformfv(program,location,value.floats.data());
            values.push_back(std::move(value));matched=true;break;
        }
        if(!matched){error="Native uniform missing or wrong type: "+mapping.nativeName;return false;}
    }
    if(glGetError()!=GL_NO_ERROR){error="Native uniform capture failed";return false;}
    return publishWorldUniforms(values,error);
}

static bool captureDepthAttachment(unsigned n,unsigned framebuffer,unsigned internalFormat,
                       int width,int height,std::string& error){
    if(eglGetCurrentContext()==EGL_NO_CONTEXT){error="No EGL render context";return false;}
    syncDepthContext();
    if(n>=depthFrame.images.size()){error="Unknown depth snapshot";return false;}
    auto& d=depthFrame.images[n];d.fresh=false;
    GLenum fmt=GLenum(internalFormat);
    bool stencil=fmt==GL_DEPTH24_STENCIL8||fmt==GL_DEPTH32F_STENCIL8;
    unsigned bpp=fmt==GL_DEPTH_COMPONENT16?2:
        fmt==GL_DEPTH_COMPONENT24||fmt==GL_DEPTH_COMPONENT32F||fmt==GL_DEPTH24_STENCIL8?4:
        fmt==GL_DEPTH32F_STENCIL8?8:0;
    if(!bpp||width<=0||height<=0||width>4096||height>4096){
        error="Unsupported scene depth format or dimensions";return false;
    }
    std::uint64_t bytes=std::uint64_t(width)*height*bpp;
    if(colorTargetBytes+packGpuBytes+terrainMeshBytes+depthBytes()-d.bytes+bytes>kMemoryLimit){
        error="Scene depth exceeds GPU memory budget";return false;
    }
    SavedState saved;
    auto finish=[&](bool ok,char const* message){
        saved.restore();
        if(!ok){error=message;d.fresh=false;}
        return ok;
    };
    // The caller identifies the phase and attachment format. GLES validates
    // source/destination compatibility rather than sampling a dummy texture.
    if(glGetError()!=GL_NO_ERROR)return finish(false,"Pre-existing GLES error at depth capture");
    glBindFramebuffer(GL_FRAMEBUFFER,GLuint(framebuffer));
    GLint samples=0;glGetIntegerv(GL_SAMPLES,&samples);
    if(samples!=0||glCheckFramebufferStatus(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE)
        return finish(false,"Depth source must be a complete single-sample framebuffer");
    GLint bits=0,stencilBits=0;
    GLenum attachment=framebuffer?GL_DEPTH_ATTACHMENT:GL_DEPTH;
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER,attachment,
        GL_FRAMEBUFFER_ATTACHMENT_DEPTH_SIZE,&bits);
    if(stencil)glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER,
        framebuffer?GL_STENCIL_ATTACHMENT:GL_STENCIL,
        GL_FRAMEBUFFER_ATTACHMENT_STENCIL_SIZE,&stencilBits);
    int expected=fmt==GL_DEPTH_COMPONENT16?16:
        fmt==GL_DEPTH_COMPONENT32F||fmt==GL_DEPTH32F_STENCIL8?32:24;
    if(bits!=expected||(stencil&&stencilBits==0)||glGetError()!=GL_NO_ERROR)
        return finish(false,"Depth source attachment format mismatch");
    if(!d.tex||d.width!=width||d.height!=height||d.format!=fmt){
        releaseDepth(d);
        glActiveTexture(GL_TEXTURE0);glBindSampler(0,0);
        glGenTextures(1,&d.tex);glBindTexture(GL_TEXTURE_2D,d.tex);
        glTexStorage2D(GL_TEXTURE_2D,1,fmt,width,height);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_COMPARE_MODE,GL_NONE);
        glGenFramebuffers(1,&d.fbo);
        glBindFramebuffer(GL_FRAMEBUFFER,d.fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER,stencil?GL_DEPTH_STENCIL_ATTACHMENT:GL_DEPTH_ATTACHMENT,
            GL_TEXTURE_2D,d.tex,0);
        const GLenum none=GL_NONE;glDrawBuffers(1,&none);glReadBuffer(GL_NONE);
        if(!d.tex||!d.fbo||glCheckFramebufferStatus(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE||
           glGetError()!=GL_NO_ERROR){
            releaseDepth(d);return finish(false,"Cannot allocate a real depth snapshot");
        }
        d.width=width;d.height=height;d.format=fmt;d.bytes=bytes;
    }
    glDisable(GL_SCISSOR_TEST);glDisable(GL_RASTERIZER_DISCARD);
    glBindFramebuffer(GL_READ_FRAMEBUFFER,GLuint(framebuffer));
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,d.fbo);
    glBlitFramebuffer(0,0,width,height,0,0,width,height,GL_DEPTH_BUFFER_BIT,GL_NEAREST);
    if(glGetError()!=GL_NO_ERROR)return finish(false,"Real scene depth copy failed");
    d.fresh=true;
    return finish(true,"");
}

// Infer only a format supported by the actual bound depth attachment.
// No phase guesses or fake Java depth aliases are made here.
bool renderNativeTerrainPhase(unsigned framebuffer,int width,int height,std::string& error){
    if(!nativeTerrainRequested()||selectedSource.empty()||!selectedSource.front().nativeTerrainPhase||
       nativeTerrainRendered||eglGetCurrentContext()!=context||
       eglGetCurrentSurface(EGL_DRAW)!=pipelineSurface){
        error="Native terrain shader is not ready on this surface";return false;
    }
    {std::lock_guard lock(mu);if(pendingAction){error="Shader selection changing";return false;}}
    if(width<=0||height<=0||width>4096||height>4096){error="Invalid native viewport";return false;}
    syncDepthContext();
    SavedState saved;
    auto finish=[&](bool ok){
        saved.restore();
        if(!ok){
            depthFrame.images[5].fresh=false;depthFrame.colors[0].fresh=false;
            std::lock_guard lock(mu);++renderMetrics.failedFrames;
            failed=true;lastStatus="Native terrain phase: "+error;
        }
        return ok;
    };
    glBindFramebuffer(GL_FRAMEBUFFER,framebuffer);
    GLint samples=0,draw=0,bits=0,stencilBits=0,component=0,red=0;
    glGetIntegerv(GL_SAMPLES,&samples);glGetIntegerv(GL_DRAW_BUFFER0,&draw);
    GLenum color=framebuffer?GL_COLOR_ATTACHMENT0:GL_BACK;
    if(samples||draw!=GLint(color)||glCheckFramebufferStatus(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE){
        error="Native terrain framebuffer is not a single-sample color target";return finish(false);
    }
    // Reject additional draw outputs: a framebuffer blit must not overwrite
    // normals or other native attachments.
    GLint maxDraw=0;glGetIntegerv(GL_MAX_DRAW_BUFFERS,&maxDraw);
    for(int i=1;i<maxDraw;++i){GLint out=0;glGetIntegerv(GL_DRAW_BUFFER0+i,&out);
        if(out!=GL_NONE){error="Native terrain framebuffer has multiple active color targets";return finish(false);}}
    GLenum attachment=framebuffer?GL_DEPTH_ATTACHMENT:GL_DEPTH;
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER,attachment,GL_FRAMEBUFFER_ATTACHMENT_DEPTH_SIZE,&bits);
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER,attachment,GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE,&component);
    // Query stencil size only if a stencil attachment exists. Some GLES
    // drivers reject parameter queries on a missing attachment.
    GLint stencilObject=0;
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER,framebuffer?GL_STENCIL_ATTACHMENT:GL_STENCIL,
        GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE,&stencilObject);
    if(stencilObject!=GL_NONE)
        glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER,framebuffer?GL_STENCIL_ATTACHMENT:GL_STENCIL,
            GL_FRAMEBUFFER_ATTACHMENT_STENCIL_SIZE,&stencilBits);
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER,color,GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE,&red);
    // Restrict the first-party pack to normalized 8-bit RGBA/RGB targets.
    GLint colorType=0;
    glGetFramebufferAttachmentParameteriv(GL_FRAMEBUFFER,color,GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE,&colorType);
    if(glGetError()!=GL_NO_ERROR||red!=8||colorType!=GL_UNSIGNED_NORMALIZED){
        error="Native terrain color/depth attachment inspection failed";return finish(false);
    }
    GLenum format=0;
    if(bits==16&&!stencilBits)format=GL_DEPTH_COMPONENT16;
    else if(bits==24)format=stencilBits?GL_DEPTH24_STENCIL8:GL_DEPTH_COMPONENT24;
    else if(bits==32&&component==GL_FLOAT)format=stencilBits?GL_DEPTH32F_STENCIL8:GL_DEPTH_COMPONENT32F;
    if(!format){error="Unsupported actual native depth format";return finish(false);}
    // The native terrain shader is a distinct contract. Never expose this
    // snapshot as Java depthtex0, depthtex1 or a light-space shadow map.
    if(!captureDepthAttachment(5,framebuffer,format,width,height,error)||
       !captureSceneColor(0,framebuffer,0,"RGBA8",width,height,error))return finish(false);
    if(!beginJavaFrame(width,height,error))return finish(false);
    refreshCustomUniforms();
    if(!preparePackResources(error))return finish(false);
    if(waitingForResources||pipeline.empty()){
        discardGpu();
        if(!compilePipeline(selectedSource,error)){discardGpu();waitingForResources=true;return finish(false);}
        waitingForResources=false;activeLabel=selectedLabel;requestedActive=true;
    }
    if(hasDeferred()){error="Native terrain effect cannot run a Java deferred graph";return finish(false);}
    auto started=std::chrono::steady_clock::now();
    if(!renderPipeline(width,height,error,framebuffer))return finish(false);
    float ms=std::chrono::duration<float,std::milli>(std::chrono::steady_clock::now()-started).count();
    nativeTerrainRendered=true;
    {
        std::lock_guard lock(mu);
        auto& m=renderMetrics;m.width=width;m.height=height;
        ++m.presentedFrames;m.lastCpuMs=ms;
        m.averageCpuMs=m.presentedFrames==1?ms:m.averageCpuMs*0.9f+ms*0.1f;
        failed=false;
        lastStatus="Native terrain depth effect rendered: "+activeLabel+" (screen-space contact shading)";
    }
    return finish(true);
}

bool captureSceneDepth(DepthPhase phase,unsigned framebuffer,unsigned internalFormat,
                       int width,int height,std::string& error){
    unsigned n=unsigned(phase);
    if(n>=3){error="Unknown depth phase";return false;}
    return captureDepthAttachment(n,framebuffer,internalFormat,width,height,error);
}
bool getShadowCamera(shaderbridge::camera::ShadowCamera& camera,int& resolution,std::string& error){
    if(eglGetCurrentContext()==EGL_NO_CONTEXT||eglGetCurrentContext()!=context||
       eglGetCurrentSurface(EGL_DRAW)!=pipelineSurface||!computeShadowCamera(camera,resolution)){
        error="Missing real Java sun angle/camera or unsupported shadow settings";return false;
    }
    for(auto const* name:{"shadowModelView","shadowProjection","shadowModelViewInverse","shadowProjectionInverse"})
        if(named(depthFrame.uniforms,name)){error="Explicit shadow matrices already supplied";return false;}
    return true;
}
bool captureShadowDepth(unsigned index,unsigned framebuffer,unsigned internalFormat,
                        int width,int height,std::string& error){
    if(index>=2){error="Invalid shadow depth index";return false;}
    return captureDepthAttachment(3+index,framebuffer,internalFormat,width,height,error);
}

// Iris program families; resolve only missing source, never silently hide a
// compiler failure or a pack's explicit program.enabled decision.
static std::string_view geometryFallback(std::string_view name){
    using Pair=std::pair<std::string_view,std::string_view>;
    static constexpr Pair rules[]={
        {"gbuffers_line","gbuffers_basic"},{"gbuffers_textured","gbuffers_basic"},
        {"gbuffers_textured_lit","gbuffers_textured"},{"gbuffers_skybasic","gbuffers_basic"},
        {"gbuffers_skytextured","gbuffers_textured"},{"gbuffers_clouds","gbuffers_textured"},
        {"gbuffers_terrain","gbuffers_textured_lit"},{"gbuffers_terrain_solid","gbuffers_terrain"},
        {"gbuffers_terrain_cutout","gbuffers_terrain"},{"gbuffers_damagedblock","gbuffers_terrain"},
        {"gbuffers_block","gbuffers_terrain"},{"gbuffers_block_translucent","gbuffers_block"},
        {"gbuffers_beaconbeam","gbuffers_textured"},{"gbuffers_entities","gbuffers_textured_lit"},
        {"gbuffers_entities_translucent","gbuffers_entities"},{"gbuffers_lightning","gbuffers_entities"},
        {"gbuffers_armor_glint","gbuffers_textured"},{"gbuffers_spidereyes","gbuffers_textured"},
        {"gbuffers_hand","gbuffers_textured_lit"},{"gbuffers_weather","gbuffers_textured_lit"},
        {"gbuffers_water","gbuffers_terrain"},{"gbuffers_hand_water","gbuffers_hand"},
        {"gbuffers_particles","gbuffers_textured_lit"},{"gbuffers_particles_translucent","gbuffers_particles"},
        {"shadow_solid","shadow"},{"shadow_cutout","shadow"},{"shadow_water","shadow"},
        {"shadow_entities","shadow"},{"shadow_block","shadow"}
    };
    for(auto const& rule:rules)if(rule.first==name)return rule.second;
    return {};
}
bool acquireGeometryProgram(std::string const& name,GeometryHandle& result,std::string& error){
    result={};
    if(eglGetCurrentContext()==EGL_NO_CONTEXT||eglGetCurrentContext()!=context||
       eglGetCurrentSurface(EGL_DRAW)!=pipelineSurface||!captureRequested()||selectedSource.empty()){
        error="No selected Java geometry graph on this render surface";return false;
    }
    {
        std::lock_guard lock(mu);
        if(pendingAction!=0){error="Java shader selection is changing";return false;}
    }
    auto const& sources=selectedSource.front().geometryPrograms;
    auto source=sources.end();
    for(std::string_view candidate=name;!candidate.empty();candidate=geometryFallback(candidate)){
        source=std::find_if(sources.begin(),sources.end(),[&](auto const& g){return g.name==candidate;});
        if(source!=sources.end())break;
    }
    if(source==sources.end()){error="Java geometry program unavailable: "+name;return false;}
    if(source->shadow!=(name.rfind("shadow",0)==0)){error="Geometry program family mismatch: "+name;return false;}
    for(size_t i=0;i<geometryNames.size();++i)if(geometryNames[i]==source->name){
        result=geometryHandles[i];return true;
    }
    if(!preparePackResources(error))return false;
    if(!source->enabledProbe.empty()){
        Pass metadata;metadata.enabledProbe=source->enabledProbe;
        bool enabled=true;std::uint32_t mip=0,history=0;
        if(!evaluateEnabled(metadata,enabled,mip,history,error)){
            error=name+" program.enabled: "+error;return false;
        }
        if(!enabled){error="Java geometry program disabled by shader-pack settings: "+name;return false;}
    }
    GLuint vs=compile(GL_VERTEX_SHADER,source->vertex,error);
    if(!vs){error=name+" vertex: "+error;return false;}
    GLuint fs=compile(GL_FRAGMENT_SHADER,source->fragment,error);
    if(!fs){glDeleteShader(vs);error=name+" fragment: "+error;return false;}
    GLuint program=glCreateProgram();
    if(!program){glDeleteShader(vs);glDeleteShader(fs);error="Cannot create geometry program";return false;}
    glAttachShader(program,vs);glAttachShader(program,fs);
    // Fixed semantic locations for a separately constructed real geometry VAO.
    static char const* attrs[]={"optPosition","optColor","optNormal","optUV0","optUV1",
        "mc_Entity","mc_midTexCoord","at_tangent","at_midBlock"};
    for(unsigned i=0;i<sizeof(attrs)/sizeof(attrs[0]);++i)glBindAttribLocation(program,i,attrs[i]);
    glLinkProgram(program);glDeleteShader(vs);glDeleteShader(fs);
    auto fail=[&](std::string message){glDeleteProgram(program);error=name+": "+message;return false;};
    GLint ok=0;glGetProgramiv(program,GL_LINK_STATUS,&ok);
    if(!ok)return fail(shaderLog(program,true));
    GeometryHandle g;g.program=program;g.shadow=source->shadow;
    GLint count=0;glGetProgramiv(program,GL_ACTIVE_ATTRIBUTES,&count);
    for(GLint i=0;i<count;++i){
        GLchar attr[128]{};GLsizei len=0;GLint size=0;GLenum type=0;
        glGetActiveAttrib(program,GLuint(i),sizeof(attr),&len,&size,&type,attr);
        auto loc=glGetAttribLocation(program,attr);
        if(loc<0)continue;
        bool known=false;
        for(unsigned j=0;j<sizeof(attrs)/sizeof(attrs[0]);++j)
            if(std::string(attr)==attrs[j]&&unsigned(loc)==j&&size==1)known=true;
        if(!known)return fail("Unsupported geometry vertex input "+std::string(attr));
        g.attributes.emplace_back(attr,unsigned(loc));
    }
    std::array<int,16> routes{};routes.fill(-1);
    GLint limit=0;glGetIntegerv(GL_MAX_DRAW_BUFFERS,&limit);
    for(unsigned i=0;i<16;++i){
        auto out="optRouteTarget"+std::to_string(i);
        auto loc=glGetFragDataLocation(program,out.c_str());
        if(loc<0)continue;
        if(loc>=16||loc>=limit||routes[unsigned(loc)]!=-1)return fail("Invalid geometry output route");
        routes[unsigned(loc)]=int(i);
    }
    bool gap=false;
    for(auto i:routes){if(i<0)gap=true;else{if(gap)return fail("Noncontiguous geometry route");g.targets.push_back(unsigned(i));}}
    if(g.targets.empty())return fail("No reflected geometry output");
    geometryNames.push_back(source->name);geometryHandles.push_back(g);result=std::move(g);return true;
}

bool translateTerrainQuad(std::string const& canonicalName,mesh::State const& states,
    std::array<mesh::NativeVertex,4> const& vertices,mesh::V3 center,
    std::array<mesh::JavaVertex,4>& output,std::string& error){
    if(eglGetCurrentContext()==EGL_NO_CONTEXT||eglGetCurrentContext()!=context||
       eglGetCurrentSurface(EGL_DRAW)!=pipelineSurface||!captureRequested()||selectedSource.empty()){
        error="No selected Java terrain graph";return false;
    }
    {std::lock_guard lock(mu);if(pendingAction!=0){error="Java shader selection changing";return false;}}
    int id=0;
    if(canonicalName.empty()||canonicalName.find(':')==std::string::npos){
        error="Missing canonical Java block name";return false;
    }
    auto match=mesh::resolveBlockId(selectedSource.front().blockRules,canonicalName,states,id);
    if(match==mesh::BlockMatch::Ambiguous){error="Ambiguous Java block state: "+canonicalName;return false;}
    // A verified ordinary block absent from block.properties has ID zero,
    // distinct from an unknown native block identity or conflicting rule.
    if(match==mesh::BlockMatch::Unlisted)id=0;
    return mesh::translateQuad(vertices,center,id,output,error);
}

// GLES 3.1+ exposes the actual bound mip's dimensions. Query only the
// live atlas object, never a guessed resource-pack resolution.
static bool boundAtlasSize(WorldUniform& size){
    GLint major=0,minor=0;
    glGetIntegerv(GL_MAJOR_VERSION,&major);glGetIntegerv(GL_MINOR_VERSION,&minor);
    if(major<3||(major==3&&minor<1))return false;
    using Query=void(*)(GLenum,GLint,GLenum,GLint*);
    auto query=reinterpret_cast<Query>(eglGetProcAddress("glGetTexLevelParameteriv"));
    if(!query)return false;
    GLint w=0,h=0;
    query(GL_TEXTURE_2D,0,0x1000,&w); // GL_TEXTURE_WIDTH
    query(GL_TEXTURE_2D,0,0x1001,&h); // GL_TEXTURE_HEIGHT
    if(w<=0||h<=0||w>32768||h>32768)return false;
    size.name="atlasSize";size.glType=GL_INT_VEC2;size.ints[0]=w;size.ints[1]=h;return true;
}

bool captureGeometryTextures(unsigned nativeProgram,
    std::vector<NativeSamplerMapping> const& mappings,GeometryDraw& draw,std::string& error){
    OwnedGpuScope owned;
    if(eglGetCurrentContext()==EGL_NO_CONTEXT||eglGetCurrentContext()!=context||
       eglGetCurrentSurface(EGL_DRAW)!=pipelineSurface||!captureRequested()||
       !nativeProgram||!glIsProgram(nativeProgram)||mappings.empty()||mappings.size()>16){
        error="Invalid native texture capture context or mapping";return false;
    }
    GLint current=0,linked=0,count=0,units=0,active=0;
    glGetIntegerv(GL_CURRENT_PROGRAM,&current);
    glGetProgramiv(nativeProgram,GL_LINK_STATUS,&linked);
    glGetProgramiv(nativeProgram,GL_ACTIVE_UNIFORMS,&count);
    glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS,&units);
    glGetIntegerv(GL_ACTIVE_TEXTURE,&active);
    if(GLuint(current)!=nativeProgram||!linked||count<0||count>1024||units<=0){
        error="Native sampler program not current and linked";return false;
    }
    struct Restore {GLenum active;~Restore(){glActiveTexture(active);}} restore{GLenum(active)};
    auto textures=draw.textures2D;auto samplers=draw.samplers2D;
    auto uniforms=draw.uniforms;
    for(auto const& map:mappings){
        if(map.nativeName.empty()||map.javaName.empty()||map.nativeName.size()>127||map.javaName.size()>127||
           std::any_of(textures.begin(),textures.end(),[&](auto const& x){return x.first==map.javaName;})||
           std::any_of(samplers.begin(),samplers.end(),[&](auto const& x){return x.first==map.javaName;})){
            error="Duplicate or invalid native sampler mapping";return false;
        }
        bool found=false;
        for(GLint i=0;i<count;++i){
            GLchar name[256]{};GLsizei len=0;GLint size=0;GLenum type=0;
            glGetActiveUniform(nativeProgram,GLuint(i),sizeof(name),&len,&size,&type,name);
            if(map.nativeName!=name)continue;
            if(size!=1||type!=GL_SAMPLER_2D)break;
            GLint loc=glGetUniformLocation(nativeProgram,name),unit=-1;
            if(loc<0)break;
            glGetUniformiv(nativeProgram,loc,&unit);
            if(unit<0||unit>=units)break;
            glActiveTexture(GL_TEXTURE0+unit);
            GLint object=0,sampler=0;
            glGetIntegerv(GL_TEXTURE_BINDING_2D,&object);
            glGetIntegerv(GL_SAMPLER_BINDING,&sampler);
            if(!object||!glIsTexture(GLuint(object))||(sampler&&!glIsSampler(GLuint(sampler))))break;
            textures.emplace_back(map.javaName,GLuint(object));
            samplers.emplace_back(map.javaName,GLuint(sampler));
            if(map.nativeName=="s_MatTexture"){
                WorldUniform dimensions;
                if(boundAtlasSize(dimensions)){
                    auto old=std::find_if(uniforms.begin(),uniforms.end(),
                        [](auto const& u){return u.name=="atlasSize";});
                    if(old!=uniforms.end()){
                        if(old->glType!=GL_INT_VEC2||old->ints[0]!=dimensions.ints[0]||
                           old->ints[1]!=dimensions.ints[1]){
                            error="Native atlas size conflicts with supplied geometry uniform";return false;
                        }
                    }else uniforms.push_back(dimensions);
                }
            }
            found=true;break;
        }
        if(!found){error="Missing or unsupported native sampler: "+map.nativeName;return false;}
    }
    if(textures.size()>16||samplers.size()>16||glGetError()!=GL_NO_ERROR){
        error="Native texture capture exceeded budget or GLES error";return false;
    }
    if(uniforms.size()>128){error="Native texture uniform budget exceeded";return false;}
    draw.textures2D=std::move(textures);draw.samplers2D=std::move(samplers);
    draw.uniforms=std::move(uniforms);
    error.clear();return true;
}

static bool drawGeometryInternal(GeometryDraw const& draw,std::string& error,bool direct){
    OwnedGpuScope owned;
    if(direct&&(!directTerrainRequested()||draw.terrainMesh||draw.useFrameCamera)){
        error="Invalid direct terrain geometry contract";return false;
    }
    if(draw.terrainMesh){
        if(draw.vao||draw.instances!=1||eglGetCurrentContext()!=context||
           eglGetCurrentSurface(EGL_DRAW)!=pipelineSurface||!captureRequested()){
            error="Invalid cached terrain draw";return false;
        }
        auto entry=std::find_if(terrainMeshes.begin(),terrainMeshes.end(),
            [&](auto const& m){return m.token==draw.terrainMesh&&m.world==shaderbridge::nativematerial::registry.activeGeneration();});
        if(entry==terrainMeshes.end()){error="Expired terrain mesh token";return false;}
        auto resolved=draw;
        resolved.terrainMesh=0;resolved.vao=entry->vao;resolved.count=entry->count;
        resolved.first=0;resolved.indexType=GL_UNSIGNED_INT;resolved.indexOffset=0;
        return drawGeometryInternal(resolved,error,false);
    }
    GeometryHandle g;
    if(!acquireGeometryProgram(draw.program,g,error))return false;
    auto offset=draw.terrainOffset;
    if(draw.chunkWorldOrigin){
        if(offset!=mesh::V3{}||!depthFrame.javaCamera||
           !shaderbridge::camera::chunkOffset(*draw.chunkWorldOrigin,depthFrame.javaCamera->eye,offset)){
            error="Missing verified camera or conflicting chunk origin";return false;
        }
    }
    if(draw.useFrameCamera&&!g.shadow&&!depthFrame.javaCamera){
        error="Missing current-frame verified Java camera";return false;
    }
    bool shifted=false;
    for(float x:offset){
        if(!std::isfinite(x)){error="Nonfinite terrain draw offset";return false;}
        shifted|=x!=0;
    }
    if(shifted&&glGetUniformLocation(g.program,"optTerrainOffset")<0){
        error="Geometry program does not support local terrain offset";return false;
    }
    if(!draw.vao||!glIsVertexArray(draw.vao)||
       (!direct&&!draw.framebuffer)||(draw.framebuffer&&!glIsFramebuffer(draw.framebuffer))||
       draw.width<=0||draw.height<=0||
       draw.width>4096||draw.height>4096||draw.count<=0||draw.first<0||draw.instances<=0||
       (draw.indexType&&draw.indexType!=GL_UNSIGNED_SHORT&&draw.indexType!=GL_UNSIGNED_INT)){
        error="Invalid native geometry draw";return false;
    }
    if(draw.uniforms.size()>128||draw.textures2D.size()>16||draw.samplers2D.size()>16){
        error="Native geometry binding budget exceeded";return false;
    }
    if(!g.shadow&&!beginJavaFrame(draw.width,draw.height,error))return false;
    beginFrameTiming();
    refreshCustomUniforms();
    SavedState saved;
    std::vector<GLenum> oldDraws;
    bool changed=false;
    auto finish=[&](bool ok,std::string message){
        if(changed){
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER,draw.framebuffer);
            glDrawBuffers(GLsizei(oldDraws.size()),oldDraws.data());
        }
        saved.restore();
        if(!ok)error=std::move(message);
        return ok;
    };
    glBindVertexArray(draw.vao);
    for(auto const& attr:g.attributes){
        GLint enabled=0,buffer=0;
        glGetVertexAttribiv(attr.second,GL_VERTEX_ATTRIB_ARRAY_ENABLED,&enabled);
        glGetVertexAttribiv(attr.second,GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING,&buffer);
        if(!enabled||!buffer)return finish(false,"Missing mapped geometry attribute "+attr.first);
    }
    if(draw.indexType){
        GLint buffer=0;glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING,&buffer);
        if(!buffer)return finish(false,"Missing geometry index buffer");
        GLint64 bytes=0;glGetBufferParameteri64v(GL_ELEMENT_ARRAY_BUFFER,GL_BUFFER_SIZE,&bytes);
        unsigned stride=draw.indexType==GL_UNSIGNED_SHORT?2:4;
        if(draw.indexOffset%stride||bytes<0||draw.indexOffset>std::uint64_t(bytes)||
           std::uint64_t(draw.count)*stride>std::uint64_t(bytes)-draw.indexOffset)
            return finish(false,"Geometry index range exceeds buffer");
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,draw.framebuffer);
    GLint maxDraw=0,maxColor=0;
    glGetIntegerv(GL_MAX_DRAW_BUFFERS,&maxDraw);
    glGetIntegerv(GL_MAX_COLOR_ATTACHMENTS,&maxColor);
    if(g.targets.size()>size_t(maxDraw)||g.targets.size()>size_t(maxColor))
        return finish(false,"Geometry route exceeds native attachments");
    std::vector<GLenum> routes;
    std::vector<GLuint> attachedTextures;
    auto attachment=[&](GLenum slot,bool required){
        GLint type=0,object=0;
        glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,slot,
            GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE,&type);
        if(type==GL_NONE)return !required;
        if(type==GL_TEXTURE){
            glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,slot,
                GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME,&object);
            attachedTextures.push_back(GLuint(object));
        }
        return true;
    };
    if(direct){
        // The original native draw has already executed. Only replace color
        // at equal native depth; never change depth or draw-buffer routing.
        if(g.shadow||g.targets!=std::vector<unsigned>{0})
            return finish(false,"Direct terrain requires a single display color output");
        GLint active=0,samples=0,depthBits=0,redBits=0,component=0;
        glGetIntegerv(GL_DRAW_BUFFER0,&active);glGetIntegerv(GL_SAMPLES,&samples);
        GLenum color=draw.framebuffer?GL_COLOR_ATTACHMENT0:GL_BACK;
        GLenum depth=draw.framebuffer?GL_DEPTH_ATTACHMENT:GL_DEPTH;
        if(samples||active!=GLint(color)||!attachment(color,true)||!attachment(depth,true))
            return finish(false,"Direct terrain requires a native single-sample color/depth target");
        for(int i=1;i<maxDraw;++i){
            GLint output=0;glGetIntegerv(GL_DRAW_BUFFER0+i,&output);
            if(output!=GL_NONE)return finish(false,"Direct terrain rejects multiple native color targets");
        }
        glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,depth,GL_FRAMEBUFFER_ATTACHMENT_DEPTH_SIZE,&depthBits);
        glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,color,GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE,&redBits);
        glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,color,GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE,&component);
        if(depthBits<16||redBits!=8||component!=GL_UNSIGNED_NORMALIZED)
            return finish(false,"Unsupported direct terrain color or depth format");
        attachment(draw.framebuffer?GL_STENCIL_ATTACHMENT:GL_STENCIL,false);
    }else{
        for(int i=0;i<maxColor;++i){
            GLenum slot=GL_COLOR_ATTACHMENT0+i;
            bool required=size_t(i)<g.targets.size();
            if(!attachment(slot,required))return finish(false,"Missing geometry color target");
            if(required)routes.push_back(slot);
        }
        if(!attachment(GL_DEPTH_ATTACHMENT,true))return finish(false,"Missing geometry depth target");
        attachment(GL_STENCIL_ATTACHMENT,false);
        for(int i=0;i<maxDraw;++i){
            GLint value=0;glGetIntegerv(GL_DRAW_BUFFER0+i,&value);
            oldDraws.push_back(GLenum(value));
        }
        glDrawBuffers(GLsizei(routes.size()),routes.data());changed=true;
    }
    if(glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE)
        return finish(false,"Incomplete geometry framebuffer");
    struct Input { GLint loc; GLuint texture; GLenum type; GLuint sampler; };
    std::vector<Input> inputs;
    std::vector<std::pair<WorldBinding,WorldUniform>> values;
    GLint count=0;glGetProgramiv(g.program,GL_ACTIVE_UNIFORMS,&count);
    for(GLint i=0;i<count;++i){
        char name[256]{};GLsizei length=0;GLint size=0;GLenum type=0;
        glGetActiveUniform(g.program,GLuint(i),sizeof(name),&length,&size,&type,name);
        GLint loc=glGetUniformLocation(g.program,name);
        if(size!=1||loc<0)return finish(false,"Unsupported geometry array/block "+std::string(name));
        if(type==GL_SAMPLER_2D||type==GL_SAMPLER_2D_SHADOW){
            auto tex=std::find_if(draw.textures2D.begin(),draw.textures2D.end(),[&](auto const& t){return t.first==name;});
            GLuint object=tex==draw.textures2D.end()?0:tex->second;
            if(!object){
                auto pack=std::find_if(packGpu.begin(),packGpu.end(),[&](auto const& t){return t.sampler==name;});
                if(pack!=packGpu.end())object=pack->texture;
            }
            if(!object&&!direct){
                int depth=depthIndex(name);
                if(depth>=0&&depthFrame.images[unsigned(depth)].fresh)
                    object=depthFrame.images[unsigned(depth)].tex;
                int shadow=std::string(name)=="shadowcolor0"?0:std::string(name)=="shadowcolor1"?1:-1;
                if(shadow>=0&&depthFrame.colors[kBuffers+unsigned(shadow)].fresh)
                    object=depthFrame.colors[kBuffers+unsigned(shadow)].tex;
                int color=bufferIndex(name);
                // "texture", "tex" and the translated atlas are material
                // samplers, not aliases for the world color in geometry.
                if(color>=0&&std::string(name)!="texture"&&std::string(name)!="tex"){
                    unsigned n=unsigned(color);
                    if(deferredReady&&deferredOutputs[n])object=textures[n][front[n]];
                    else if(depthFrame.colors[n].fresh)object=depthFrame.colors[n].tex;
                }
            }
            if(!object||!glIsTexture(object)||inputs.size()>=kBuffers||
               std::find(attachedTextures.begin(),attachedTextures.end(),object)!=attachedTextures.end())
                return finish(false,"Missing or feedback geometry texture "+std::string(name));
            auto sampler=std::find_if(draw.samplers2D.begin(),draw.samplers2D.end(),[&](auto const& x){return x.first==name;});
            GLuint nativeSampler=sampler==draw.samplers2D.end()?0:sampler->second;
            if(sampler!=draw.samplers2D.end()&&(tex==draw.textures2D.end()||!tex->second||
               type!=GL_SAMPLER_2D||(nativeSampler&&!glIsSampler(nativeSampler))))
                return finish(false,"Invalid borrowed geometry sampler "+std::string(name));
            inputs.push_back({loc,object,type,nativeSampler});
        }else{
            // Internal ABI uniform: supplied every draw, including zero,
            // so the previous chunk's translation cannot leak.
            if(std::string_view(name)=="optTerrainOffset"){
                if(type!=GL_FLOAT_VEC3)return finish(false,"Invalid terrain offset uniform type");
                WorldUniform u;u.name=name;u.glType=GL_FLOAT_VEC3;
                std::copy(offset.begin(),offset.end(),u.floats.begin());
                values.push_back({{name,type,loc},u});continue;
            }
            if(draw.useFrameCamera&&!g.shadow){
                auto const& cam=*depthFrame.javaCamera;
                WorldUniform u;u.name=name;u.glType=GL_FLOAT_MAT4;
                bool matched=true;
                if(u.name=="optModelView")u.floats=cam.view;
                else if(u.name=="optProjection")u.floats=cam.projection;
                else if(u.name=="optModelViewProjection")u.floats=cam.mvp;
                else if(u.name=="optNormalMatrix"){
                    u.glType=GL_FLOAT_MAT3;std::copy(cam.normal.begin(),cam.normal.end(),u.floats.begin());
                }else matched=false;
                if(matched){
                    if(type!=u.glType)return finish(false,"Verified camera geometry ABI mismatch");
                    values.push_back({{name,type,loc},u});continue;
                }
            }
            auto builtin=frameBuiltin(name);
            auto value=builtin?&*builtin:named(draw.uniforms,name);
            if(!value)value=findWorldUniform(name);
            int components=uniformComponents(type);
            if(!value||value->glType!=type||!components)return finish(false,"Missing geometry uniform "+std::string(name));
            if(!integerUniform(type))for(int j=0;j<components;++j)
                if(!std::isfinite(value->floats[j]))return finish(false,"Nonfinite geometry uniform "+std::string(name));
            values.push_back({{name,type,loc},*value});
        }
    }
    GLint vertexUnits=0,fragmentUnits=0,combinedUnits=0;
    glGetIntegerv(GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS,&vertexUnits);
    glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS,&fragmentUnits);
    glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS,&combinedUnits);
    if(inputs.size()>size_t(combinedUnits)||inputs.size()>size_t(fragmentUnits))
        return finish(false,"Insufficient geometry texture units");
    if(glGetError()!=GL_NO_ERROR)return finish(false,"Native geometry validation generated GL error");
    // The standard adapter owns its FBO. Only the explicitly selected
    // direct-color contract may use the already drawn native target.
    glUseProgram(g.program);glViewport(0,0,draw.width,draw.height);
    GLuint compare=0;
    if(std::any_of(inputs.begin(),inputs.end(),[](auto const& t){return t.type==GL_SAMPLER_2D_SHADOW;})){
        glGenSamplers(1,&compare);
        glSamplerParameteri(compare,GL_TEXTURE_COMPARE_MODE,GL_COMPARE_REF_TO_TEXTURE);
        glSamplerParameteri(compare,GL_TEXTURE_COMPARE_FUNC,GL_LEQUAL);
        glSamplerParameteri(compare,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
        glSamplerParameteri(compare,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        glSamplerParameteri(compare,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        glSamplerParameteri(compare,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    }
    for(unsigned i=0;i<inputs.size();++i){
        auto const& t=inputs[i];
        glActiveTexture(GL_TEXTURE0+i);glBindTexture(GL_TEXTURE_2D,t.texture);
        glBindSampler(i,t.type==GL_SAMPLER_2D_SHADOW?compare:t.sampler);glUniform1i(t.loc,GLint(i));
    }
    for(auto const& v:values)uploadWorldUniform(v.first,v.second);
    bool bound=glGetError()==GL_NO_ERROR;
    if(bound){
        if(draw.indexType)glDrawElementsInstanced(GL_TRIANGLES,draw.count,draw.indexType,
            reinterpret_cast<void const*>(draw.indexOffset),draw.instances);
        else glDrawArraysInstanced(GL_TRIANGLES,draw.first,draw.count,draw.instances);
    }
    bool ok=bound&&glGetError()==GL_NO_ERROR;
    if(compare)glDeleteSamplers(1,&compare);
    return finish(ok,ok?"":"Native Java geometry draw failed");
}

bool drawGeometry(GeometryDraw const& draw,std::string& error){
    return drawGeometryInternal(draw,error,false);
}

bool renderShadowScene(std::vector<GeometryDraw> const& opaque,
                       std::vector<GeometryDraw> const& translucent,std::string& error){
    if(opaque.size()+translucent.size()==0||opaque.size()+translucent.size()>65536){
        error="No supplied world shadow geometry or excessive batch count";return false;
    }
    shaderbridge::camera::ShadowCamera light;int size=0;
    if(!getShadowCamera(light,size,error)||size>4096)return false;
    syncDepthContext();
    std::array<bool,2> colors{};
    auto inspect=[&](std::vector<GeometryDraw> const& draws){
        for(auto const& draw:draws){
            GeometryHandle g;
            if(!acquireGeometryProgram(draw.program,g,error))return false;
            if(!g.shadow){error="Non-shadow program in light-space pass";return false;}
            for(auto target:g.targets){
                if(target>=2){error="Unsupported shadow color target";return false;}
                colors[target]=true;
            }
        }
        return true;
    };
    // Invalidate old data even if a new scene fails validation.
    auto& all=depthFrame.images[3];auto& solid=depthFrame.images[4];
    all.fresh=solid.fresh=false;
    for(unsigned i=0;i<2;++i)depthFrame.colors[kBuffers+i].fresh=false;
    if(!inspect(opaque)||!inspect(translucent))return false;
    SavedState saved;
    GLint oldDepthFunc=GL_LESS;GLfloat oldRange[2]{};
    glGetIntegerv(GL_DEPTH_FUNC,&oldDepthFunc);glGetFloatv(GL_DEPTH_RANGE,oldRange);
    GLuint work=0;
    auto finish=[&](bool ok){
        if(work)glDeleteFramebuffers(1,&work);
        glDepthFunc(GLenum(oldDepthFunc));glDepthRangef(oldRange[0],oldRange[1]);
        saved.restore();
        if(!ok){
            all.fresh=solid.fresh=false;
            for(unsigned i=0;i<2;++i)depthFrame.colors[kBuffers+i].fresh=false;
        }
        return ok;
    };
    if(glGetError()!=GL_NO_ERROR){error="Pre-existing GLES error at shadow pass";return finish(false);}
    std::uint64_t pixels=std::uint64_t(size)*size;
    std::uint64_t oldBytes=all.bytes+solid.bytes;
    unsigned channels=0;
    for(unsigned i=0;i<2;++i){
        oldBytes+=depthFrame.colors[kBuffers+i].bytes;
        channels+=colors[i]?1:0;
    }
    if(colorTargetBytes+packGpuBytes+terrainMeshBytes+depthBytes()-oldBytes+pixels*(8+4*channels)>kMemoryLimit){
        error="Java shadow scene exceeds GPU memory budget";return finish(false);
    }
    glActiveTexture(GL_TEXTURE0);glBindSampler(0,0);glBindBuffer(GL_PIXEL_UNPACK_BUFFER,0);
    auto depth=[&](DepthSnapshot& d){
        if(d.tex&&d.fbo&&d.width==size&&d.height==size&&d.format==GL_DEPTH_COMPONENT24)return true;
        releaseDepth(d);
        glGenTextures(1,&d.tex);glBindTexture(GL_TEXTURE_2D,d.tex);
        glTexStorage2D(GL_TEXTURE_2D,1,GL_DEPTH_COMPONENT24,size,size);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_COMPARE_MODE,GL_NONE);
        glGenFramebuffers(1,&d.fbo);glBindFramebuffer(GL_FRAMEBUFFER,d.fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_TEXTURE_2D,d.tex,0);
        const GLenum none=GL_NONE;glDrawBuffers(1,&none);glReadBuffer(GL_NONE);
        if(!d.tex||!d.fbo||glCheckFramebufferStatus(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE||
           glGetError()!=GL_NO_ERROR){releaseDepth(d);return false;}
        d.width=d.height=size;d.format=GL_DEPTH_COMPONENT24;d.bytes=pixels*4;
        return true;
    };
    if(!depth(all)||!depth(solid)){error="Cannot allocate Java shadow depth targets";return finish(false);}
    for(unsigned i=0;i<2;++i){
        auto& d=depthFrame.colors[kBuffers+i];
        if(!colors[i]){releaseColor(d);continue;}
        if(d.tex&&d.width==size&&d.height==size&&d.format.internal==GL_RGBA8)continue;
        releaseColor(d);
        d.format=resolveColorFormat("RGBA8");
        if(!allocateTexture(d.tex,size,size,d.format)){
            releaseColor(d);error="Cannot allocate Java shadow color target";return finish(false);
        }
        d.width=d.height=size;d.bytes=pixels*4;
    }
    glGenFramebuffers(1,&work);glBindFramebuffer(GL_FRAMEBUFFER,work);
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_TEXTURE_2D,all.tex,0);
    glDisable(GL_BLEND);glDisable(GL_SCISSOR_TEST);glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);glDisable(GL_RASTERIZER_DISCARD);
    glEnable(GL_DEPTH_TEST);glDepthMask(GL_TRUE);glDepthFunc(GL_LEQUAL);glDepthRangef(0,1);
    glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
    const GLfloat farDepth=1;
    // Clear each owned color attachment once. Default white is the empty
    // light transmission value, not a fabricated finished shadow map.
    const GLfloat white[4]={1,1,1,1};
    const GLenum first=GL_COLOR_ATTACHMENT0;
    glDrawBuffers(1,&first);glReadBuffer(first);
    for(unsigned i=0;i<2;++i)if(colors[i]){
        glFramebufferTexture2D(GL_FRAMEBUFFER,first,GL_TEXTURE_2D,depthFrame.colors[kBuffers+i].tex,0);
        if(glCheckFramebufferStatus(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE){
            error="Incomplete shadow color framebuffer";return finish(false);
        }
        glClearBufferfv(GL_COLOR,0,white);
    }
    glClearBufferfv(GL_DEPTH,0,&farDepth);
    if(!work||glGetError()!=GL_NO_ERROR){error="Cannot clear Java shadow targets";return finish(false);}
    auto render=[&](std::vector<GeometryDraw> const& draws){
        for(auto draw:draws){
            GeometryHandle g;
            if(!acquireGeometryProgram(draw.program,g,error))return false;
            glBindFramebuffer(GL_FRAMEBUFFER,work);
            for(unsigned slot=0;slot<2;++slot){
                GLuint texture=slot<g.targets.size()?depthFrame.colors[kBuffers+g.targets[slot]].tex:0;
                glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0+slot,GL_TEXTURE_2D,texture,0);
            }
            glReadBuffer(GL_COLOR_ATTACHMENT0);
            draw.framebuffer=work;draw.width=draw.height=size;
            auto matrix=[&](char const* name,shaderbridge::camera::Matrix const& m){
                draw.uniforms.erase(std::remove_if(draw.uniforms.begin(),draw.uniforms.end(),
                    [&](auto const& u){return u.name==name;}),draw.uniforms.end());
                WorldUniform u;u.name=name;u.glType=GL_FLOAT_MAT4;u.floats=m;
                draw.uniforms.push_back(std::move(u));
            };
            // Mesh input coordinates must already be camera-relative; a
            // separate native chunk-local transform must be applied by caller.
            matrix("optModelView",light.view);matrix("optProjection",light.projection);
            matrix("optModelViewProjection",shaderbridge::camera::multiply(light.projection,light.view));
            WorldUniform normal;normal.name="optNormalMatrix";normal.glType=GL_FLOAT_MAT3;
            for(unsigned c=0;c<3;++c)for(unsigned r=0;r<3;++r)normal.floats[c*3+r]=light.view[c*4+r];
            draw.uniforms.erase(std::remove_if(draw.uniforms.begin(),draw.uniforms.end(),
                [](auto const& u){return u.name=="optNormalMatrix";}),draw.uniforms.end());
            draw.uniforms.push_back(normal);
            if(!drawGeometry(draw,error))return false;
        }
        return true;
    };
    if(!render(opaque))return finish(false);
    // shadowtex1 excludes translucent casters; shadowtex0 includes them.
    glBindFramebuffer(GL_READ_FRAMEBUFFER,all.fbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,solid.fbo);
    glBlitFramebuffer(0,0,size,size,0,0,size,size,GL_DEPTH_BUFFER_BIT,GL_NEAREST);
    if(glGetError()!=GL_NO_ERROR){error="Cannot preserve opaque shadow depth";return finish(false);}
    if(!render(translucent))return finish(false);
    all.fresh=solid.fresh=true;
    for(unsigned i=0;i<2;++i)if(colors[i])depthFrame.colors[kBuffers+i].fresh=true;
    return finish(true);
}

bool assembleIndexedTerrainQuads(std::vector<mesh::NativeVertex> const& vertices,
    std::vector<std::uint32_t> const& indices,int baseVertex,
    std::vector<TerrainFaceMetadata> const& metadata,
    std::vector<TerrainQuad>& output,std::string& error){
    if(metadata.empty()||metadata.size()>16384||indices.size()!=metadata.size()*6||
       vertices.empty()||vertices.size()>1048576){
        error="Invalid indexed terrain batch size";return false;
    }
    std::vector<TerrainQuad> result;
    result.reserve(metadata.size());
    for(std::size_t i=0;i<metadata.size();++i){
        auto const& meta=metadata[i];
        if(meta.canonicalName.empty()||meta.canonicalName.size()>256||
           meta.canonicalName.find(':')==std::string::npos){
            error="Missing canonical block identity for face "+std::to_string(i);return false;
        }
        std::array<std::uint32_t,6> pair{};
        std::copy_n(indices.begin()+i*6,6,pair.begin());
        std::array<std::size_t,4> order{};
        if(!mesh::indexedQuad(pair,baseVertex,vertices.size(),order)){
            error="Invalid indexed quad topology at face "+std::to_string(i);return false;
        }
        TerrainQuad face;face.canonicalName=meta.canonicalName;face.states=meta.states;face.center=meta.center;
        for(unsigned k=0;k<4;++k)face.vertices[k]=vertices[order[k]];
        result.push_back(std::move(face));
    }
    output=std::move(result);error.clear();return true;
}

// Missing pre-existing GPU buffers are staged once and collected only
// after a fence has signaled on a later swap. Never wait for the GPU in
// an observed terrain draw. Mutation hooks invalidate the snapshot ticket.
namespace {
namespace bm=shaderbridge::buffermirror;
struct PendingBufferSnapshot {
    bm::Mirror::Ticket ticket;
    GLuint staging=0;
    GLsync fence=nullptr;
    std::size_t bytes=0;
    unsigned age=0;
};
thread_local std::vector<PendingBufferSnapshot> pendingSnapshots;
thread_local EGLContext snapshotContext=EGL_NO_CONTEXT;
thread_local unsigned snapshotsScheduled=0;
void collectObservedBufferSnapshots(EGLContext current){
    if(snapshotContext!=current){
        // Old GL names belong to a different context; do not delete them here.
        pendingSnapshots.clear();snapshotContext=current;
    }
    snapshotsScheduled=0;
    if(pendingSnapshots.empty())return;
    GLint old=0;glGetIntegerv(GL_COPY_WRITE_BUFFER_BINDING,&old);
    for(auto it=pendingSnapshots.begin();it!=pendingSnapshots.end();){
        auto& q=*it;
        bool valid=bm::mirror.current(q.ticket)&&++q.age<=120;
        auto result=valid?glClientWaitSync(q.fence,0,0):GL_WAIT_FAILED;
        if(result==GL_TIMEOUT_EXPIRED){++it;continue;}
        if(valid&&(result==GL_ALREADY_SIGNALED||result==GL_CONDITION_SATISFIED)){
            glBindBuffer(GL_COPY_WRITE_BUFFER,q.staging);
            auto data=static_cast<unsigned char const*>(glMapBufferRange(GL_COPY_WRITE_BUFFER,0,GLsizeiptr(q.bytes),GL_MAP_READ_BIT));
            if(data){
                // A signaled fence protects the staging allocation. Verify
                // unmap success before making the copied bytes visible.
                std::vector<unsigned char> copy;
                try{copy.assign(data,data+q.bytes);}catch(...){}
                bool ok=glUnmapBuffer(GL_COPY_WRITE_BUFFER)==GL_TRUE;
                if(ok&&copy.size()==q.bytes)bm::mirror.complete(q.ticket,copy.data(),copy.size());
            }
        }
        glDeleteSync(q.fence);glDeleteBuffers(1,&q.staging);it=pendingSnapshots.erase(it);
    }
    glBindBuffer(GL_COPY_WRITE_BUFFER,GLuint(old));
}
void scheduleObservedBufferSnapshot(GLuint object){
    if(!bm::mirror.active()||snapshotsScheduled>=2||pendingSnapshots.size()>=4)return;
    auto current=eglGetCurrentContext();
    if(current==EGL_NO_CONTEXT||snapshotContext!=current)return;
    auto ticket=bm::mirror.ticket(reinterpret_cast<std::uintptr_t>(current),object);
    if(!ticket.id||std::any_of(pendingSnapshots.begin(),pendingSnapshots.end(),[&](auto const& q){
        return q.ticket.id==object&&q.ticket.revision==ticket.revision;
    }))return;
    GLint oldRead=0,oldWrite=0;
    glGetIntegerv(GL_COPY_READ_BUFFER_BINDING,&oldRead);
    glGetIntegerv(GL_COPY_WRITE_BUFFER_BINDING,&oldWrite);
    glBindBuffer(GL_COPY_READ_BUFFER,object);
    GLint64 size=0;GLint mapped=0;
    glGetBufferParameteri64v(GL_COPY_READ_BUFFER,GL_BUFFER_SIZE,&size);
    glGetBufferParameteriv(GL_COPY_READ_BUFFER,GL_BUFFER_MAPPED,&mapped);
    GLuint staging=0;GLsync fence=nullptr;
    if(!mapped&&size>0&&std::uint64_t(size)<=bm::Mirror::maxObject){
        glGenBuffers(1,&staging);
        if(staging){
            glBindBuffer(GL_COPY_WRITE_BUFFER,staging);
            glBufferData(GL_COPY_WRITE_BUFFER,GLsizeiptr(size),nullptr,GL_STREAM_READ);
            glCopyBufferSubData(GL_COPY_READ_BUFFER,GL_COPY_WRITE_BUFFER,0,0,GLsizeiptr(size));
            if(glGetError()==GL_NO_ERROR)fence=glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE,0);
        }
    }
    glBindBuffer(GL_COPY_READ_BUFFER,GLuint(oldRead));
    glBindBuffer(GL_COPY_WRITE_BUFFER,GLuint(oldWrite));
    if(fence&&staging){
        ++snapshotsScheduled;
        pendingSnapshots.push_back({ticket,staging,fence,std::size_t(size),0});
    }else if(staging)glDeleteBuffers(1,&staging);
}
}
bool recognizeNativeMesh(unsigned nativeProgram,shaderbridge::materialcontract::Family family,
    unsigned mode,int count,int first,int instances,unsigned indexType,std::uintptr_t indexOffset,
    int baseVertex,shaderbridge::livemesh::Mesh& output,std::string& error){
    OwnedGpuScope owned;
    namespace lm=shaderbridge::livemesh;
    using shaderbridge::materialcontract::Family;
    if(family==Family::Unknown||family==Family::Count||!captureRequested()||
       eglGetCurrentContext()==EGL_NO_CONTEXT||eglGetCurrentContext()!=context||
       eglGetCurrentSurface(EGL_DRAW)!=pipelineSurface||!bm::mirror.active()||
       mode!=GL_TRIANGLES||instances<1||instances>1024||count<3||count>98304||count%3){
        error="Native mesh capture unavailable or unsupported draw";return false;
    }
    GLint program=0,vao=0,ebo=0,attributes=0;
    glGetIntegerv(GL_CURRENT_PROGRAM,&program);glGetIntegerv(GL_VERTEX_ARRAY_BINDING,&vao);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING,&ebo);
    if(!vao||GLuint(program)!=nativeProgram||(indexType&&!ebo)){
        error="Native mesh VAO or index binding unavailable";return false;
    }
    glGetProgramiv(nativeProgram,GL_ACTIVE_ATTRIBUTES,&attributes);
    if(attributes<1||attributes>16){error="Native mesh attribute count unsupported";return false;}
    lm::Draw draw;draw.mode=mode;draw.count=count;draw.first=first;draw.instances=instances;
    draw.indexType=indexType;draw.elementBuffer=GLuint(ebo);draw.indexOffset=indexOffset;draw.baseVertex=baseVertex;
    for(GLint i=0;i<attributes;++i){
        GLchar name[128]{};GLsizei len=0;GLint arraySize=0;GLenum shaderType=0;
        glGetActiveAttrib(nativeProgram,GLuint(i),sizeof(name),&len,&arraySize,&shaderType,name);
        GLint loc=glGetAttribLocation(nativeProgram,name);
        if(loc<0)continue;
        if(len<=0||arraySize!=1||shaderType==GL_FLOAT_MAT2||shaderType==GL_FLOAT_MAT3||
           shaderType==GL_FLOAT_MAT4){error="Unsupported native mesh attribute declaration";return false;}
        GLint enabled=0,type=0,components=0,normalized=0,integer=0,divisor=0,buffer=0,stride=0;
        void* offset=nullptr;
        glGetVertexAttribiv(loc,GL_VERTEX_ATTRIB_ARRAY_ENABLED,&enabled);
        glGetVertexAttribiv(loc,GL_VERTEX_ATTRIB_ARRAY_TYPE,&type);
        glGetVertexAttribiv(loc,GL_VERTEX_ATTRIB_ARRAY_SIZE,&components);
        glGetVertexAttribiv(loc,GL_VERTEX_ATTRIB_ARRAY_NORMALIZED,&normalized);
        glGetVertexAttribiv(loc,GL_VERTEX_ATTRIB_ARRAY_INTEGER,&integer);
        glGetVertexAttribiv(loc,GL_VERTEX_ATTRIB_ARRAY_DIVISOR,&divisor);
        glGetVertexAttribiv(loc,GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING,&buffer);
        glGetVertexAttribiv(loc,GL_VERTEX_ATTRIB_ARRAY_STRIDE,&stride);
        glGetVertexAttribPointerv(loc,GL_VERTEX_ATTRIB_ARRAY_POINTER,&offset);
        if(!enabled||!buffer||divisor<0||stride<0||components<1||components>4||!lm::scalarBytes(type)){
            error="Unsupported native mesh storage or instance attribute: "+std::string(name);return false;
        }
        draw.attributes.push_back({std::string(name,size_t(len)),GLuint(buffer),GLuint(type),GLuint(components),
            reinterpret_cast<std::uintptr_t>(offset),std::uint64_t(stride),bool(normalized),bool(integer),unsigned(divisor)});
    }
    const auto ctx=reinterpret_cast<std::uintptr_t>(eglGetCurrentContext());
    bm::ReadSet reads(bm::mirror,ctx);
    lm::Mesh mesh;
    auto read=[&](unsigned object,std::size_t offset,std::size_t bytes,std::vector<unsigned char>& data){
        if(reads.read(object,offset,bytes,data))return true;
        scheduleObservedBufferSnapshot(object);return false;
    };
    if(!lm::decode(draw,read,mesh,error))return false;
    if(!reads.complete()){error="Native mesh source buffers changed during capture";return false;}
    mesh.family=family;output=std::move(mesh);return true;
}
static bool readPackedTerrainFaces(PackedTerrainSource const& source,std::size_t faceCount,
    std::vector<std::array<mesh::NativeVertex,4>>& output,std::string& error,bool uploadOnly=false){
    OwnedGpuScope owned;
    using namespace shaderbridge::meshsample;
    if(eglGetCurrentContext()==EGL_NO_CONTEXT||eglGetCurrentContext()!=context||
       eglGetCurrentSurface(EGL_DRAW)!=pipelineSurface||!captureRequested()){
        error="Packed terrain capture requires the selected render context";return false;
    }
    if(!faceCount||faceCount>16384||source.lightComponent>1){
        error="Invalid packed terrain face count";return false;
    }
    for(unsigned i=0;i<3;++i)if(!std::isfinite(source.scale[i])||source.scale[i]<=0||
        !std::isfinite(source.translation[i])){
        error="Unverified packed terrain coordinate mapping";return false;
    }
    unsigned indexBytes=source.indexType==GL_UNSIGNED_BYTE?1:source.indexType==GL_UNSIGNED_SHORT?2:
        source.indexType==GL_UNSIGNED_INT?4:0;
    if(!indexBytes||source.indexOffset%indexBytes){error="Invalid packed terrain index type or offset";return false;}
    GLint vao=0,ebo=0,maxAttrib=0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING,&vao);glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING,&ebo);
    glGetIntegerv(GL_MAX_VERTEX_ATTRIBS,&maxAttrib);
    if(!vao||!ebo){error="Packed terrain requires native VAO and EBO";return false;}
    struct Attr {unsigned loc,type,components,bytes;bool normalized;GLint buffer=0,stride=0;std::uintptr_t offset=0;};
    std::array<Attr,4> a{{
        {source.position,GL_HALF_FLOAT,4,8,false},
        {source.color,GL_UNSIGNED_BYTE,4,4,true},
        {source.uv,GL_UNSIGNED_SHORT,2,4,true},
        {source.light,GL_UNSIGNED_SHORT,2,4,true}
    }};
    for(unsigned k=0;k<a.size();++k){
        auto& x=a[k];
        if(x.loc>=unsigned(maxAttrib)){error="Invalid native attribute location";return false;}
        for(unsigned j=0;j<k;++j)if(a[j].loc==x.loc){error="Duplicate native attribute location";return false;}
        GLint enabled=0,type=0,size=0,norm=0,integer=0,divisor=0;
        void* pointer=nullptr;
        glGetVertexAttribiv(x.loc,GL_VERTEX_ATTRIB_ARRAY_ENABLED,&enabled);
        glGetVertexAttribiv(x.loc,GL_VERTEX_ATTRIB_ARRAY_TYPE,&type);
        glGetVertexAttribiv(x.loc,GL_VERTEX_ATTRIB_ARRAY_SIZE,&size);
        glGetVertexAttribiv(x.loc,GL_VERTEX_ATTRIB_ARRAY_NORMALIZED,&norm);
        glGetVertexAttribiv(x.loc,GL_VERTEX_ATTRIB_ARRAY_INTEGER,&integer);
        glGetVertexAttribiv(x.loc,GL_VERTEX_ATTRIB_ARRAY_DIVISOR,&divisor);
        glGetVertexAttribiv(x.loc,GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING,&x.buffer);
        glGetVertexAttribiv(x.loc,GL_VERTEX_ATTRIB_ARRAY_STRIDE,&x.stride);
        glGetVertexAttribPointerv(x.loc,GL_VERTEX_ATTRIB_ARRAY_POINTER,&pointer);
        x.offset=reinterpret_cast<std::uintptr_t>(pointer);
        // Compiled RenderChunk uses vec3 position; storage may provide
        // 3 or 4 components, half or full float. Read only xyz.
        if(k==0&&(type==GL_HALF_FLOAT||type==GL_FLOAT)&&(size==3||size==4)){
            x.type=unsigned(type);x.components=unsigned(size);
            x.bytes=x.components*(x.type==GL_HALF_FLOAT?2u:4u);
        }
        if(!enabled||!x.buffer||integer||divisor||type!=int(x.type)||
           size!=int(x.components)||bool(norm)!=x.normalized||x.stride<0){
            error="Unsupported reflected packed terrain attribute "+std::to_string(k);return false;
        }
        if(!x.stride)x.stride=int(x.bytes);
    }
    if(glGetError()!=GL_NO_ERROR){error="Native attribute reflection failed";return false;}
    // At most five contiguous staging transfers per batch. No per-vertex
    // GPU synchronization, no mapping live game buffers, no retained GL names.
    constexpr std::uint64_t budget=16*1024*1024;
    std::uint64_t used=0;
    GLint oldRead=0,oldWrite=0;
    glGetIntegerv(GL_COPY_READ_BUFFER_BINDING,&oldRead);glGetIntegerv(GL_COPY_WRITE_BUFFER_BINDING,&oldWrite);
    GLuint staging=0;
    if(!uploadOnly)glGenBuffers(1,&staging);
    const auto mirrorContext=reinterpret_cast<std::uintptr_t>(eglGetCurrentContext());
    bm::ReadSet reads(bm::mirror,mirrorContext);
    struct Restore {
        GLint read,write;GLuint staging;
        ~Restore(){glBindBuffer(GL_COPY_READ_BUFFER,GLuint(read));glBindBuffer(GL_COPY_WRITE_BUFFER,GLuint(write));
            if(staging)glDeleteBuffers(1,&staging);}
    } restore{oldRead,oldWrite,staging};
    if(!uploadOnly&&!staging){error="Cannot allocate packed terrain staging buffer";return false;}
    if(uploadOnly&&!bm::mirror.active()){error="Native upload mirror unavailable; blocking GPU readback disabled";return false;}
    auto read=[&](GLuint object,std::uint64_t offset,std::uint64_t length,std::vector<unsigned char>& data){
        if(!length||length>budget-used||offset>std::uint64_t(std::numeric_limits<GLintptr>::max()))return false;
        if(uploadOnly){
            if(reads.read(object,std::size_t(offset),std::size_t(length),data)){
                used+=length;return true;
            }
            scheduleObservedBufferSnapshot(object);
            return false;
        }
        glBindBuffer(GL_COPY_READ_BUFFER,object);
        GLint64 size=0;GLint mapped=0;
        glGetBufferParameteri64v(GL_COPY_READ_BUFFER,GL_BUFFER_SIZE,&size);
        glGetBufferParameteriv(GL_COPY_READ_BUFFER,GL_BUFFER_MAPPED,&mapped);
        if(mapped||size<0||offset>std::uint64_t(size)||length>std::uint64_t(size)-offset)return false;
        glBindBuffer(GL_COPY_WRITE_BUFFER,staging);
        glBufferData(GL_COPY_WRITE_BUFFER,GLsizeiptr(length),nullptr,GL_STREAM_READ);
        glCopyBufferSubData(GL_COPY_READ_BUFFER,GL_COPY_WRITE_BUFFER,GLintptr(offset),0,GLsizeiptr(length));
        if(glGetError()!=GL_NO_ERROR)return false;
        auto ptr=static_cast<unsigned char const*>(glMapBufferRange(GL_COPY_WRITE_BUFFER,0,GLsizeiptr(length),GL_MAP_READ_BIT));
        if(!ptr)return false;
        data.assign(ptr,ptr+length);
        bool ok=glUnmapBuffer(GL_COPY_WRITE_BUFFER)==GL_TRUE&&glGetError()==GL_NO_ERROR;
        if(ok)used+=length;return ok;
    };
    // Reject mixed revisions of the actual EBO/VBO objects, not unrelated uploads.
    std::vector<unsigned char> raw;
    auto count=faceCount*6;
    if(!read(GLuint(ebo),source.indexOffset,count*indexBytes,raw)){
        error=uploadOnly?"Waiting for native index upload or asynchronous snapshot":"Cannot read packed terrain indices";return false;
    }
    std::vector<std::uint32_t> indices(count);
    std::uint32_t low=UINT32_MAX,high=0;
    for(std::size_t i=0;i<count;++i){
        auto p=raw.data()+i*indexBytes;
        auto n=std::int64_t(indexBytes==1?*p:indexBytes==2?u16(p):u32(p))+source.baseVertex;
        if(n<0||n>UINT32_MAX){error="Packed terrain effective index out of range";return false;}
        indices[i]=std::uint32_t(n);low=std::min(low,indices[i]);high=std::max(high,indices[i]);
    }
    std::uint64_t span=std::uint64_t(high)-low+1;
    if(span>262144){error="Packed terrain vertex span exceeds budget";return false;}
    // The observed 20-byte layout interleaves every attribute in one VBO.
    // Merge overlapping ranges by buffer name so this common case requires
    // one vertex staging transfer rather than four GPU synchronization points.
    // Separate VBOs and disjoint ranges remain supported without overreading.
    struct Range {GLuint buffer;std::uint64_t begin,end;unsigned attribute;};
    std::array<Range,4> ranges{};
    for(unsigned k=0;k<a.size();++k){
        auto const& x=a[k];
        std::uint64_t start=0,end=0;
        if(!attributeRange(x.offset,x.stride,low,x.bytes,std::uint64_t(std::numeric_limits<GLintptr>::max()),start)||
           !attributeRange(x.offset,x.stride,high,x.bytes,std::uint64_t(std::numeric_limits<GLintptr>::max()),end)){
            error="Invalid packed terrain attribute range "+std::to_string(k);return false;
        }
        ranges[k]={GLuint(x.buffer),start,end+x.bytes,k};
    }
    std::sort(ranges.begin(),ranges.end(),[](auto const& l,auto const& r){
        return l.buffer!=r.buffer?l.buffer<r.buffer:l.begin<r.begin;
    });
    struct Region {GLuint buffer;std::uint64_t begin,end;std::vector<unsigned char> bytes;};
    std::vector<Region> regions;
    std::array<unsigned,4> regionFor{};
    std::array<std::uint64_t,4> offsetInRegion{};
    for(auto const& range:ranges){
        if(regions.empty()||regions.back().buffer!=range.buffer||range.begin>regions.back().end)
            regions.push_back({range.buffer,range.begin,range.end,{}});
        else regions.back().end=std::max(regions.back().end,range.end);
        regionFor[range.attribute]=unsigned(regions.size()-1);
        offsetInRegion[range.attribute]=range.begin-regions.back().begin;
    }
    for(auto& region:regions)
        if(!read(region.buffer,region.begin,region.end-region.begin,region.bytes)){
            error=uploadOnly?"Waiting for native vertex upload or asynchronous snapshot":"Cannot stage packed terrain vertex buffer";return false;
        }
    auto attribute=[&](unsigned k,std::uint32_t i){
        return regions[regionFor[k]].bytes.data()+offsetInRegion[k]+std::size_t(i)*a[k].stride;
    };
    std::vector<mesh::NativeVertex> vertices(static_cast<std::size_t>(span));
    std::vector<bool> decoded(static_cast<std::size_t>(span),false);
    for(auto& i:indices){
        i-=low;
        if(decoded[i])continue;
        auto& v=vertices[i];
        auto p=attribute(0,i);
        auto c=attribute(1,i);
        auto uv=attribute(2,i);
        auto light=attribute(3,i);
        for(unsigned k=0;k<3;++k){
            float coord=0;
            if(a[0].type==GL_HALF_FLOAT)coord=half(u16(p+k*2));
            else std::memcpy(&coord,p+k*4,sizeof(coord));
            v.position[k]=coord*source.scale[k]+source.translation[k];
            if(!std::isfinite(v.position[k])){error="Nonfinite decoded terrain position";return false;}
        }
        for(unsigned k=0;k<4;++k)v.color[k]=float(c[k])/255.0f;
        for(unsigned k=0;k<2;++k)v.packedUV[k]=float(u16(uv+k*2))/65535.0f;
        v.packedLight=float(u16(light+source.lightComponent*2))/65535.0f;
        decoded[i]=true;
    }
    std::vector<std::array<mesh::NativeVertex,4>> faces;
    faces.reserve(faceCount);
    for(std::size_t i=0;i<faceCount;++i){
        std::array<std::uint32_t,6> pair{};
        std::copy_n(indices.begin()+i*6,6,pair.begin());
        std::array<std::size_t,4> order{};
        if(!mesh::indexedQuad(pair,0,vertices.size(),order)){
            error="Invalid indexed quad topology at face "+std::to_string(i);return false;
        }
        std::array<mesh::NativeVertex,4> face{};
        for(unsigned k=0;k<4;++k)face[k]=vertices[order[k]];
        faces.push_back(face);
    }
    if(uploadOnly&&!reads.complete()){
        error="Native buffer changed during capture";return false;
    }
    output=std::move(faces);error.clear();return true;
}

bool capturePackedTerrainQuads(PackedTerrainSource const& source,
    std::vector<TerrainFaceMetadata> const& metadata,
    std::vector<TerrainQuad>& output,std::string& error,bool uploadOnly){
    std::vector<std::array<mesh::NativeVertex,4>> faces;
    if(!readPackedTerrainFaces(source,metadata.size(),faces,error,uploadOnly))return false;
    std::vector<TerrainQuad> result;
    result.reserve(faces.size());
    for(std::size_t i=0;i<faces.size();++i){
        auto const& meta=metadata[i];
        if(meta.canonicalName.empty()||meta.canonicalName.size()>256||
           meta.canonicalName.find(':')==std::string::npos){
            error="Missing canonical block identity for face "+std::to_string(i);return false;
        }
        result.push_back({meta.canonicalName,meta.states,faces[i],meta.center});
    }
    output=std::move(result);error.clear();return true;
}

static bool uploadMappedTerrainMesh(std::vector<mesh::JavaVertex> const& vertices,
    std::vector<std::uint32_t> const& indices,GLenum usage,unsigned attributeMask,
    CachedTerrainMesh& result,std::string& error){
    if(vertices.empty()||indices.empty()){error="Empty mapped terrain";return false;}
    auto bytes=std::uint64_t(vertices.size())*sizeof(mesh::JavaVertex)+
        std::uint64_t(indices.size())*sizeof(std::uint32_t);
    if(bytes>kTerrainMeshLimit||
       colorTargetBytes+packGpuBytes+terrainMeshBytes+depthBytes()+bytes>kMemoryLimit){
        error="Mapped terrain exceeds GPU budget";return false;
    }
    GLint oldVao=0,oldArray=0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING,&oldVao);
    glGetIntegerv(GL_ARRAY_BUFFER_BINDING,&oldArray);
    GLuint vao=0,vbo=0,ebo=0;
    glGenVertexArrays(1,&vao);glGenBuffers(1,&vbo);glGenBuffers(1,&ebo);
    auto restore=[&](){
        glBindVertexArray(GLuint(oldVao));glBindBuffer(GL_ARRAY_BUFFER,GLuint(oldArray));
    };
    auto cleanup=[&](){restore();deleteTerrainBuffers({0,0,0,0,vao,vbo,ebo,0});};
    if(!vao||!vbo||!ebo){cleanup();error="Cannot allocate mapped terrain buffers";return false;}
    glBindVertexArray(vao);glBindBuffer(GL_ARRAY_BUFFER,vbo);
    glBufferData(GL_ARRAY_BUFFER,GLsizeiptr(vertices.size()*sizeof(mesh::JavaVertex)),vertices.data(),usage);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,ebo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER,GLsizeiptr(indices.size()*sizeof(std::uint32_t)),indices.data(),usage);
    using V=mesh::JavaVertex;
    const std::array<std::pair<GLint,size_t>,9> attrs={{
        {4,offsetof(V,position)},{4,offsetof(V,color)},{3,offsetof(V,normal)},
        {4,offsetof(V,uv0)},{4,offsetof(V,uv1)},{4,offsetof(V,entity)},
        {4,offsetof(V,midUV)},{4,offsetof(V,tangent)},{3,offsetof(V,midBlock)}
    }};
    for(unsigned i=0;i<attrs.size();++i){
        if(!(attributeMask&(1u<<i)))continue;
        glVertexAttribPointer(i,attrs[i].first,GL_FLOAT,GL_FALSE,sizeof(V),
            reinterpret_cast<void const*>(attrs[i].second));
        glEnableVertexAttribArray(i);
    }
    bool ok=glGetError()==GL_NO_ERROR;
    if(!ok){cleanup();error="Mapped terrain buffer upload failed";return false;}
    restore();result.vao=vao;result.vbo=vbo;result.ebo=ebo;
    result.bytes=bytes;result.count=int(indices.size());return true;
}

// GPU uploads are expensive even for a small partial terrain batch. A
// content-addressed, byte-verified LRU reuses immutable VAOs and buffers
// across frames while preserving block edits and shader material changes.
// Entries used in this frame are pinned until its shadow/scene draws end.
static bool acquireObservedMesh(std::vector<mesh::JavaVertex> const& vertices,
    std::vector<std::uint32_t> const& indices,unsigned mask,std::uint64_t frameId,
    CachedTerrainMesh& result,bool& retained,std::string& error){
    retained=false;
    static_assert(sizeof(mesh::JavaVertex)==34*sizeof(float),"JavaVertex must be packed floats");
    const auto vb=vertices.size()*sizeof(mesh::JavaVertex);
    const auto ib=indices.size()*sizeof(std::uint32_t);
    const auto bytes=std::uint64_t(vb)+ib;
    if(!vb||!ib||!frameId){error="Invalid observed mesh cache input";return false;}
    std::uint64_t hash=14695981039346656037ull;
    auto mix=[&](void const* data,std::size_t size){
        auto p=static_cast<unsigned char const*>(data);
        for(std::size_t i=0;i<size;++i){hash^=p[i];hash*=1099511628211ull;}
    };
    mix(vertices.data(),vb);mix(indices.data(),ib);
    for(auto& entry:observedMeshCache){
        if(entry.hash!=hash||entry.mask!=mask||entry.vertices.size()!=vertices.size()||
           entry.indices.size()!=indices.size())continue;
        // A hash match alone is never proof of geometry identity.
        if(std::memcmp(entry.vertices.data(),vertices.data(),vb)||
           std::memcmp(entry.indices.data(),indices.data(),ib))continue;
        entry.lastFrame=frameId;result=entry.mesh;retained=true;++observedMeshHits;
        error.clear();return true;
    }
    ++observedMeshMisses;
    if(bytes<=kObservedMeshCacheLimit){
        while(observedMeshCacheBytes+bytes>kObservedMeshCacheLimit||observedMeshCache.size()>=256){
            auto oldest=observedMeshCache.end();
            for(auto it=observedMeshCache.begin();it!=observedMeshCache.end();++it)
                if(it->lastFrame!=frameId&&(oldest==observedMeshCache.end()||it->lastFrame<oldest->lastFrame))oldest=it;
            if(oldest==observedMeshCache.end())break;
            deleteTerrainBuffers(oldest->mesh);
            observedMeshCacheBytes-=oldest->mesh.bytes;terrainMeshBytes-=oldest->mesh.bytes;
            observedMeshCache.erase(oldest);
        }
        if(observedMeshCacheBytes+bytes<=kObservedMeshCacheLimit&&observedMeshCache.size()<256){
            ObservedMeshCacheEntry entry;
            entry.hash=hash;entry.mask=mask;entry.lastFrame=frameId;
            // If host allocation fails, fall back to a temporary owned mesh.
            bool copied=false;
            try{entry.vertices=vertices;entry.indices=indices;observedMeshCache.reserve(observedMeshCache.size()+1);copied=true;}
            catch(...){}
            if(copied&&uploadMappedTerrainMesh(vertices,indices,GL_STATIC_DRAW,mask,entry.mesh,error)){
                result=entry.mesh;observedMeshCacheBytes+=entry.mesh.bytes;terrainMeshBytes+=entry.mesh.bytes;
                observedMeshCache.push_back(std::move(entry));retained=true;error.clear();return true;
            }
        }
    }
    return uploadMappedTerrainMesh(vertices,indices,GL_STREAM_DRAW,mask,result,error);
}

static bool uploadTerrainMesh(std::vector<TerrainQuad> const& faces,GLenum usage,
    CachedTerrainMesh& result,std::string& error){
    if(faces.empty()||faces.size()>16384){error="Unsupported terrain batch size";return false;}
    std::vector<mesh::JavaVertex> vertices;
    std::vector<std::uint32_t> indices;
    vertices.reserve(faces.size()*4);indices.reserve(faces.size()*6);
    for(auto const& face:faces){
        std::array<mesh::JavaVertex,4> mapped{};
        if(!translateTerrainQuad(face.canonicalName,face.states,face.vertices,face.center,mapped,error))return false;
        auto base=std::uint32_t(vertices.size());
        vertices.insert(vertices.end(),mapped.begin(),mapped.end());
        for(auto i:{0u,1u,2u,0u,2u,3u})indices.push_back(base+i);
    }
    return uploadMappedTerrainMesh(vertices,indices,usage,0x1ffu,result,error);
}

bool prepareTerrainMesh(std::uint64_t batchKey,std::uint64_t revision,
    std::vector<TerrainQuad> const& faces,std::uint64_t& token,std::string& error){
    OwnedGpuScope owned;
    if(!batchKey||!revision||eglGetCurrentContext()==EGL_NO_CONTEXT||
       eglGetCurrentContext()!=context||eglGetCurrentSurface(EGL_DRAW)!=pipelineSurface||
       !captureRequested()||selectedSource.empty()){
        error="Invalid terrain cache identity or context";return false;
    }
    {std::lock_guard lock(mu);if(pendingAction){error="Java shader selection changing";return false;}}
    const auto cacheWorld=shaderbridge::nativematerial::registry.activeGeneration();
    pruneStaleProviderTerrain(cacheWorld);
    auto it=std::find_if(terrainMeshes.begin(),terrainMeshes.end(),
        [&](auto const& m){return m.key==batchKey&&m.world==cacheWorld;});
    if(it!=terrainMeshes.end()&&it->revision==revision){token=it->token;error.clear();return true;}
    // A revision mismatch immediately invalidates the old data, even if
    // replacement fails. Never silently render stale chunk geometry.
    if(it!=terrainMeshes.end()){
        deleteTerrainBuffers(*it);terrainMeshBytes-=it->bytes;terrainMeshes.erase(it);
    }
    if(faces.empty()||faces.size()>16384||terrainMeshes.size()>=2048||!nextTerrainToken){
        error="Terrain cache miss or entry limit";return false;
    }
    auto bytes=std::uint64_t(faces.size())*(4*sizeof(mesh::JavaVertex)+6*sizeof(std::uint32_t));
    if(terrainMeshBytes+bytes>kTerrainMeshLimit){error="Terrain cache budget exceeded; release unloaded batches";return false;}
    CachedTerrainMesh entry;
    if(!uploadTerrainMesh(faces,GL_STATIC_DRAW,entry,error))return false;
    entry.key=batchKey;entry.revision=revision;entry.world=cacheWorld;entry.token=nextTerrainToken++;
    terrainMeshes.push_back(entry);terrainMeshBytes+=entry.bytes;token=entry.token;error.clear();return true;
}

bool preparePackedTerrainDraw(unsigned nativeProgram,PackedTerrainSource const& source,
    std::uint64_t batchKey,std::uint64_t revision,
    std::vector<TerrainFaceMetadata> const& metadata,
    std::vector<NativeSamplerMapping> const& mappings,
    GeometryDraw const& prototype,GeometryDraw& output,std::string& error){
    OwnedGpuScope owned;
    if(!batchKey||!revision||prototype.vao||prototype.terrainMesh||
       prototype.instances!=1||prototype.program.empty()||
       eglGetCurrentContext()==EGL_NO_CONTEXT||eglGetCurrentContext()!=context||
       eglGetCurrentSurface(EGL_DRAW)!=pipelineSurface||!captureRequested()){
        error="Invalid packed draw submission";return false;
    }
    {std::lock_guard lock(mu);if(pendingAction){error="Java shader selection changing";return false;}}
    const auto cacheWorld=shaderbridge::nativematerial::registry.activeGeneration();
    pruneStaleProviderTerrain(cacheWorld);
    auto it=std::find_if(terrainMeshes.begin(),terrainMeshes.end(),
        [&](auto const& m){return m.key==batchKey&&m.world==cacheWorld;});
    // Invalidate obsolete revisions even when later material capture fails.
    if(it!=terrainMeshes.end()&&it->revision!=revision){
        deleteTerrainBuffers(*it);terrainMeshBytes-=it->bytes;
        terrainMeshes.erase(it);it=terrainMeshes.end();
    }
    GeometryDraw result=prototype;
    if(!mappings.empty()&&!captureGeometryTextures(nativeProgram,mappings,result,error))return false;
    if(mappings.empty()){
        GLint current=0;glGetIntegerv(GL_CURRENT_PROGRAM,&current);
        if(!nativeProgram||GLuint(current)!=nativeProgram||!glIsProgram(nativeProgram)){
            error="Packed draw requires current native program";return false;
        }
    }
    std::uint64_t token=0;
    if(it!=terrainMeshes.end())token=it->token;
    else {
        std::vector<TerrainQuad> faces;
        if(!capturePackedTerrainQuads(source,metadata,faces,error,nativeFrame.async.has_value())||
           !prepareTerrainMesh(batchKey,revision,faces,token,error))return false;
    }
    result.terrainMesh=token;
    result.first=result.count=0;result.indexType=0;result.indexOffset=0;
    output=std::move(result);error.clear();return true;
}

bool releaseTerrainMesh(std::uint64_t token){
    OwnedGpuScope owned;
    if(!token||eglGetCurrentContext()==EGL_NO_CONTEXT||eglGetCurrentContext()!=context||
       eglGetCurrentSurface(EGL_DRAW)!=pipelineSurface)return false;
    auto it=std::find_if(terrainMeshes.begin(),terrainMeshes.end(),
        [&](auto const& m){return m.token==token;});
    if(it==terrainMeshes.end())return false;
    deleteTerrainBuffers(*it);terrainMeshBytes-=it->bytes;terrainMeshes.erase(it);return true;
}

bool drawTerrainQuads(GeometryDraw const& draw,std::vector<TerrainQuad> const& faces,std::string& error){
    OwnedGpuScope owned;
    if(draw.instances!=1||draw.terrainMesh){error="Unsupported terrain batch instancing or cached token";return false;}
    CachedTerrainMesh temporary;
    if(!uploadTerrainMesh(faces,GL_STREAM_DRAW,temporary,error))return false;
    auto batch=draw;batch.vao=temporary.vao;batch.count=temporary.count;
    batch.first=0;batch.indexType=GL_UNSIGNED_INT;batch.indexOffset=0;
    bool ok=drawGeometry(batch,error);deleteTerrainBuffers(temporary);return ok;
}

// This stream owns private GPU outputs. It does not label them as complete
// Java scene resources; only a semantic phase provider can do that.
namespace {
struct TerrainReplayState {
    std::uint64_t world=0;
    EGLContext ctx=EGL_NO_CONTEXT;
    EGLSurface surface=EGL_NO_SURFACE;
    GLuint fbo=0,depth=0;
    std::vector<GLuint> colors;
    ObservedTerrainBuffers info;
    std::uint64_t bytes=0,queuedBytes=0,transientBytes=0;
    bool rejected=false,graph=false,executed=false,graphOk=false,livePresented=false;
    bool depthMatchConfirmed=false;
    unsigned skipped=0,skippedFaces=0;
    shaderbridge::replaybudget::FrameBudget budget;
    bool prerequisiteRejected=false;
    bool controlledInputsReady=false;
    std::string lastError;
    GLuint nativeFbo=0;
    WorldScene scene;
    std::vector<CachedTerrainMesh> meshes;
};
thread_local TerrainReplayState terrainReplay;
// A single slow driver call cannot be interrupted safely. Back off on
// later frames instead of repeating it on every native draw.
thread_local unsigned observedCooldown=0;
thread_local std::uint64_t replayFrameSerial=1;
struct DepthMatchQuery {
    EGLContext ctx=EGL_NO_CONTEXT;
    GLuint name=0;
    std::uint64_t serial=0;
    unsigned age=0;
};
thread_local DepthMatchQuery pendingDepthMatch;
void pollDepthMatch(){
    auto& q=pendingDepthMatch;
    if(!q.name)return;
    if(q.ctx!=eglGetCurrentContext()){q={};return;}
    GLuint available=0;
    glGetQueryObjectuiv(q.name,GL_QUERY_RESULT_AVAILABLE,&available);
    if(available){
        GLuint passed=0;
        glGetQueryObjectuiv(q.name,GL_QUERY_RESULT,&passed);
        if(q.serial==replayFrameSerial){
            terrainReplay.livePresented=passed!=0;
            terrainReplay.depthMatchConfirmed=passed!=0;
        }
        shaderdiagnostics::record("Java depth coverage",passed?
            "Native depth query confirmed matching shader samples":
            "Native depth query found zero matching samples",true);
    }
    if(available||++q.age>120){glDeleteQueries(1,&q.name);q={};}
}
void releaseTerrainReplay(){
    ++replayFrameSerial;
    auto& r=terrainReplay;
    if(r.ctx!=EGL_NO_CONTEXT&&r.ctx==eglGetCurrentContext()){
        if(r.fbo)glDeleteFramebuffers(1,&r.fbo);
        if(r.depth)glDeleteRenderbuffers(1,&r.depth);
        if(!r.colors.empty())glDeleteTextures(GLsizei(r.colors.size()),r.colors.data());
        for(auto const& m:r.meshes)deleteTerrainBuffers(m);
    }
    terrainMeshBytes-=std::min(terrainMeshBytes,r.transientBytes);
    r={};
}
bool readNativeMatrix(GLuint program,char const* name,shaderbridge::camera::Matrix& matrix){
    GLint count=0;glGetProgramiv(program,GL_ACTIVE_UNIFORMS,&count);
    if(count<0||count>512)return false;
    for(GLint i=0;i<count;++i){
        GLchar raw[128]{};GLsizei len=0;GLint size=0;GLenum type=0;
        glGetActiveUniform(program,GLuint(i),sizeof(raw),&len,&size,&type,raw);
        if(std::string_view(raw)!=name)continue;
        if(type!=GL_FLOAT_MAT4||(size!=1&&!shaderbridge::materialcontract::modelElement(raw,size)))return false;
        GLint loc=glGetUniformLocation(program,raw);
        if(loc<0)return false;
        glGetUniformfv(program,loc,matrix.data());
        return std::all_of(matrix.begin(),matrix.end(),[](float x){return std::isfinite(x);});
    }
    return false;
}
bool zeroMeshContext(GLuint program){
    GLint loc=glGetUniformLocation(program,"MeshContext");
    if(loc<0)return false;
    // Query the actual uniform type before reading it.
    GLint count=0;glGetProgramiv(program,GL_ACTIVE_UNIFORMS,&count);
    if(count<0||count>512)return false;
    for(GLint i=0;i<count;++i){
        GLchar raw[128]{};GLsizei len=0;GLint size=0;GLenum type=0;
        glGetActiveUniform(program,GLuint(i),sizeof(raw),&len,&size,&type,raw);
        if(std::string_view(raw)!="MeshContext")continue;
        if(size!=1||type!=GL_FLOAT_VEC4)return false;
        std::array<float,4> v{};glGetUniformfv(program,loc,v.data());
        return std::all_of(v.begin(),v.end(),[](float x){return x==0.0f;});
    }
    return false;
}
}
bool observedTerrainBuffers(ObservedTerrainBuffers& out){
    auto const& r=terrainReplay;
    if(r.rejected||!r.fbo||!r.info.batches||r.ctx!=eglGetCurrentContext()||
       r.surface!=eglGetCurrentSurface(EGL_DRAW))return false;
    out=r.info;return true;
}
static bool publishControlledOutdoorInputs(std::string& used,std::string& error);
bool replayObservedTerrainDraw(unsigned nativeProgram,int count,int instances,
    unsigned mode,unsigned indexType,std::uintptr_t indexOffset,int baseVertex,
    std::string& error){
    OwnedGpuScope owned;
    if(!captureRequested()||selectedSource.empty()||nativeFrame.token||worldSceneRendered||
       eglGetCurrentContext()!=context||context==EGL_NO_CONTEXT||
       eglGetCurrentSurface(EGL_DRAW)!=pipelineSurface)return false;
    {std::lock_guard lock(mu);if(pendingAction)return false;}
    // A rejected frame is closed before any new driver state reads.
    // The following native draws must not keep doing work for a graph
    // whose prerequisite already failed.
    if(terrainReplay.ctx==context&&terrainReplay.surface==pipelineSurface&&
       terrainReplay.world==shaderbridge::nativematerial::registry.activeGeneration()&&
       (terrainReplay.rejected||terrainReplay.executed||terrainReplay.prerequisiteRejected))return false;
    const bool direct=directTerrainRequested();
    auto const& programs=selectedSource.front().geometryPrograms;
    const bool shadowGraph=!direct&&selectedSource.front().shadowSettings.has_value()&&
        std::any_of(programs.begin(),programs.end(),[](auto const& g){return g.name=="shadow"&&g.shadow;});
    const bool deferredGraph=!direct&&selectedSource.front().observedWorldTest&&
        std::any_of(selectedSource.begin(),selectedSource.end(),[](auto const& p){return p.deferred;});
    const bool graph=shadowGraph||deferredGraph;
    if(std::none_of(programs.begin(),programs.end(),[](auto const& g){
        return g.name=="gbuffers_terrain"&&!g.shadow;
    }))return false;
    const auto world=shaderbridge::nativematerial::registry.activeGeneration();
    if(terrainReplay.ctx!=context||terrainReplay.surface!=pipelineSurface||terrainReplay.world!=world){
        releaseTerrainReplay();terrainReplay.ctx=context;terrainReplay.surface=pipelineSurface;terrainReplay.world=world;
    }
    auto& r=terrainReplay;
    r.graph=graph;
    if(r.rejected||r.executed||r.prerequisiteRejected)return false;
    const bool bounded=graph&&selectedSource.front().observedWorldTest;
    if(bounded&&observedCooldown){
        r.lastError="Performance backoff; native rendering preserved";return false;
    }
    auto fail=[&](std::string why){
        if(graph){++r.skipped;r.lastError=why;}else r.rejected=true;
        error=std::move(why);return false;
    };
    // The reflected candidate contract supports indexed, non-instanced quads.
    if(mode!=GL_TRIANGLES||instances!=1||count<=0||count%6||count>16384*6)
        return fail("Unsupported native indexed quad draw");
    // Do not read GPU buffers or compile geometry repeatedly when no
    // verified absolute camera/environment can make the graph executable.
    if(graph&&!depthFrame.javaCamera){
        r.lastError="Waiting for correlated absolute camera";return false;
    }
    if(bounded&&selectedSource.front().controlledWorldTest&&!r.controlledInputsReady){
        // Supply the explicitly authorized compatibility inputs before
        // capturing any batches. Geometry and shadow programs see the
        // same uniforms as the later deferred/final stages.
        std::string assumed;
        if(!publishControlledOutdoorInputs(assumed,error)){
            r.prerequisiteRejected=true;return fail(error);
        }
        r.controlledInputsReady=true;
        if(!assumed.empty())shaderdiagnostics::record("Controlled outdoor test assumptions",assumed,true);
    }
    unsigned captureFaces=unsigned(count/6);
    if(bounded){
        captureFaces=r.budget.reserve(captureFaces);
        if(!captureFaces){r.lastError="Per-frame terrain capture budget reached";return false;}
    }
    struct WorkTimer {
        shaderbridge::replaybudget::FrameBudget* budget;
        shaderbridge::replaybudget::FrameBudget::Clock::time_point start=shaderbridge::replaybudget::FrameBudget::Clock::now();
        ~WorkTimer(){if(budget)budget->add(shaderbridge::replaybudget::FrameBudget::Clock::now()-start);}
    } workTimer{bounded?&r.budget:nullptr};
    const bool blended=glIsEnabled(GL_BLEND);
    if(deferredGraph&&!shadowGraph&&blended&&
       std::none_of(programs.begin(),programs.end(),[](auto const& g){return g.name=="gbuffers_water";}))
        return fail("No translucent geometry program in opaque deferred test");
    GLboolean depthWrite=GL_FALSE,colorMask[4]{};
    glGetBooleanv(GL_DEPTH_WRITEMASK,&depthWrite);
    glGetBooleanv(GL_COLOR_WRITEMASK,colorMask);
    if((!depthWrite&&!blended)||!glIsEnabled(GL_DEPTH_TEST)||(!graph&&blended)||
       glIsEnabled(GL_STENCIL_TEST)||glIsEnabled(GL_RASTERIZER_DISCARD)||
       (!graph&&(glIsEnabled(GL_POLYGON_OFFSET_FILL)||glIsEnabled(GL_SAMPLE_ALPHA_TO_COVERAGE)))||
       !colorMask[0]||!colorMask[1]||!colorMask[2]||(!graph&&!colorMask[3]))
        return fail("Unsupported native raster: depthWrite="+std::to_string(bool(depthWrite))+
            " blend="+std::to_string(blended)+" rgba="+std::to_string(bool(colorMask[0]))+
            std::to_string(bool(colorMask[1]))+std::to_string(bool(colorMask[2]))+std::to_string(bool(colorMask[3]))+
            " stencil="+std::to_string(bool(glIsEnabled(GL_STENCIL_TEST))));
    GLint viewport[4]{},samples=0;
    glGetIntegerv(GL_VIEWPORT,viewport);glGetIntegerv(GL_SAMPLES,&samples);
    if(samples||viewport[0]||viewport[1]||viewport[2]<=0||viewport[3]<=0||
       viewport[2]>4096||viewport[3]>4096)return fail("Unsupported native terrain viewport");
    // Replay uses the same viewport origin and dimensions as the native
    // draw. Its actual scissor rectangle can therefore be preserved exactly
    // (including the changing subrectangles observed on the phone).
    const bool nativeScissor=glIsEnabled(GL_SCISSOR_TEST);
    if(nativeScissor){
        GLint scissor[4]{};glGetIntegerv(GL_SCISSOR_BOX,scissor);
        if(scissor[2]<=0||scissor[3]<=0)return fail("Empty terrain scissor");
    }
    GLfloat depthRange[2]{};glGetFloatv(GL_DEPTH_RANGE,depthRange);
    if(!graph&&(depthRange[0]!=0||depthRange[1]!=1))return fail("Nonstandard native depth range");
    GLint nativeFbo=0,nativeDepthFunc=0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&nativeFbo);
    glGetIntegerv(GL_DEPTH_FUNC,&nativeDepthFunc);
    if(direct&&nativeDepthFunc!=GL_LESS&&nativeDepthFunc!=GL_LEQUAL)return false;
    if(r.info.faces+unsigned(count/6)>262144u||r.info.batches>=1024u)
        return fail("Terrain replay exceeded per-frame geometry budget");
    GLint current=0;glGetIntegerv(GL_CURRENT_PROGRAM,&current);
    if(GLuint(current)!=nativeProgram||!zeroMeshContext(nativeProgram))
        return fail("Native program or MeshContext not compatible");
    shaderbridge::camera::Matrix model{},view{},projection{},inverse{};
    shaderbridge::camera::Projection validated;
    if(!readNativeMatrix(nativeProgram,"u_model[0]",model)&&
       !readNativeMatrix(nativeProgram,"u_model",model))return fail("Missing native model matrix");
    // This observed layout stores a translation in u_model[0]. Reject a
    // different basis; do not reinterpret arbitrary native mesh transforms.
    for(unsigned i=0;i<12;++i)if(std::abs(model[i]-(i%5==0?1.0f:0.0f))>1e-5f)return fail("Nontranslation terrain model");
    if(std::abs(model[15]-1.0f)>1e-5f||
       !readNativeMatrix(nativeProgram,"u_view",view)||
       !readNativeMatrix(nativeProgram,"u_proj",projection)||
       !shaderbridge::camera::directProjection(projection,validated)||
       !shaderbridge::camera::invert(view,inverse))return fail("Native view/projection matrices not compatible");
    if(std::abs(view[3])>1e-5f||std::abs(view[7])>1e-5f||
       std::abs(view[11])>1e-5f||std::abs(view[15]-1.0f)>1e-5f)return fail("Nonaffine terrain view");
    GeometryHandle g,shadow;
    const std::string programName=blended?"gbuffers_water":"gbuffers_terrain";
    if(!acquireGeometryProgram(programName,g,error)){
        if(bounded)r.prerequisiteRejected=true;
        return fail(error);
    }
    // The observed blend/depth classification establishes only translucent
    // vs opaque terrain. Use the pack's water shadow program for translucent
    // terrain; keep the base shadow program for unsplit solid/cutout batches.
    const std::string shadowName=blended?"shadow_water":"shadow";
    if(shadowGraph&&!acquireGeometryProgram(shadowName,shadow,error)){
        if(bounded)r.prerequisiteRejected=true;
        return fail(error);
    }
    // Strict native mode must not read/upload batches for a pack whose
    // active player-specific uniforms have not been sourced yet.
    if(bounded&&!r.info.batches){
        for(auto name:{"relativeEyePosition","nightVision","blindness","darknessFactor",
                       "darknessLightFactor","isEyeInWater","eyeBrightnessSmooth",
                       "heldBlockLightValue","heldBlockLightValue2"}){
            if((glGetUniformLocation(g.program,name)>=0||
                (shadowGraph&&glGetUniformLocation(shadow.program,name)>=0))&&!findWorldUniform(name)){
                r.prerequisiteRejected=true;
                return fail(std::string(selectedSource.front().controlledWorldTest?
                    "Controlled compatibility mode missing ":"Strict native mode waiting for ")+name);
            }
        }
    }
    // Real geometry can derive all of these attributes. Block IDs and block
    // centers are not inferred, and their VAO slots remain disabled.
    constexpr unsigned geometricMask=0xdfu;
    bool needsMaterial=false;
    for(auto const* handle:{&g,&shadow})for(auto const& attr:handle->attributes){
        if(attr.second>=9)return fail("Unsupported Java terrain attribute: "+attr.first);
        if(!(geometricMask&(1u<<attr.second)))needsMaterial=true;
    }
    if(g.targets.empty()||g.targets.size()>kBuffers)return fail("Invalid terrain output routes");
    if(direct&&g.targets!=std::vector<unsigned>{0})
        return fail("Direct terrain color requires colortex0 only");
    PackedTerrainSource source;
    auto attr=[&](char const* name,unsigned& dst){
        GLint a=glGetAttribLocation(nativeProgram,name);
        if(a<0)return false;dst=unsigned(a);return true;
    };
    if(!attr("a_position",source.position)||!attr("a_color0",source.color)||
       !attr("a_texcoord0",source.uv)||!attr("a_texcoord1",source.light))return false;
    source.scale={1,1,1};source.indexType=indexType;source.indexOffset=indexOffset;
    source.baseVertex=baseVertex;
    // Packed UV/light decoding is the RenderChunk convention already used by
    // the verified provider path. Do not publish absolute Java camera state.
    GeometryDraw draw;draw.program=programName;draw.width=viewport[2];draw.height=viewport[3];
    // This draw represents RenderChunk terrain, never a block entity.
    // Iris's non-block-entity sentinel is -1. The shadow program uses
    // this value to distinguish ordinary blocks from block-entity draws.
    WorldUniform blockEntity;blockEntity.name="blockEntityId";blockEntity.glType=GL_INT;
    blockEntity.ints[0]=-1;draw.uniforms.push_back(blockEntity);
    // A RenderChunk model translation belongs to the vertex position, not
    // to the Java global gbufferModelView. This matters for shader expressions
    // that use gl_Vertex for camera-relative geometry, not only ftransform().
    const bool hasOffset=glGetUniformLocation(g.program,"optTerrainOffset")>=0;
    if(hasOffset)draw.terrainOffset={model[12],model[13],model[14]};
    auto mv=hasOffset?view:shaderbridge::camera::multiply(view,model);
    auto matrix=[&](char const* name,shaderbridge::camera::Matrix const& value){
        WorldUniform u;u.name=name;u.glType=GL_FLOAT_MAT4;u.floats=value;draw.uniforms.push_back(u);
    };
    matrix("optModelView",mv);matrix("optProjection",projection);
    matrix("optModelViewProjection",shaderbridge::camera::multiply(projection,mv));
    // Local replay supplies only the observed camera-relative matrices and
    // clip distances. No absolute eye, previous frame, sun or world state.
    matrix("gbufferModelView",view);matrix("gbufferModelViewInverse",inverse);
    matrix("gbufferProjection",projection);matrix("gbufferProjectionInverse",validated.inverse);
    for(auto const& clip:{std::pair{"near",validated.nearClip},std::pair{"far",validated.farClip}}){
        WorldUniform u;u.name=clip.first;u.glType=GL_FLOAT;u.floats[0]=clip.second;draw.uniforms.push_back(u);
    }
    // Atlas coordinates were decoded to normalized values by mesh mapping.
    // The legacy Java light attribute is reconstructed in the translator;
    // its texture transform maps 0..240 to the centers of 16 light levels.
    const shaderbridge::camera::Matrix atlasMatrix{1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
    const shaderbridge::camera::Matrix lightMatrix{
        1.0f/256,0,0,0,0,1.0f/256,0,0,0,0,1,0,8.0f/256,8.0f/256,0,1};
    matrix("optTextureMatrix0",atlasMatrix);matrix("optTextureMatrix1",lightMatrix);
    WorldUniform normal;normal.name="optNormalMatrix";normal.glType=GL_FLOAT_MAT3;
    for(unsigned col=0;col<3;++col)for(unsigned row=0;row<3;++row)
        normal.floats[col*3+row]=inverse[row*4+col];
    draw.uniforms.push_back(normal);
    std::vector<NativeSamplerMapping> mappings;
    for(auto const* handle:{&g,&shadow}){
        if(!handle->program)continue;
        GLint uniforms=0;glGetProgramiv(handle->program,GL_ACTIVE_UNIFORMS,&uniforms);
        if(uniforms<0||uniforms>512)return fail("Invalid Java terrain uniform count");
        for(GLint i=0;i<uniforms;++i){
            GLchar name[128]{};GLsizei len=0;GLint size=0;GLenum type=0;
            glGetActiveUniform(handle->program,GLuint(i),sizeof(name),&len,&size,&type,name);
            if(type!=GL_SAMPLER_2D||size!=1)continue;
            std::string_view n(name);
            if(std::any_of(mappings.begin(),mappings.end(),[&](auto const& m){return m.javaName==n;}))continue;
            if(n=="texture"||n=="tex"||n=="gtexture"||n=="optGeometryAtlas")
                mappings.push_back({"s_MatTexture",name});
            else if(n=="lightmap"||n=="optLightmap")
                mappings.push_back({"s_LightMapTexture",name});
        }
    }
    if(!mappings.empty()&&!captureGeometryTextures(nativeProgram,mappings,draw,error))return fail(error);
    std::vector<std::array<mesh::NativeVertex,4>> faces;
#if defined(__ANDROID__)
    const bool uploadOnly=graph; // Never block the Android Java graph on glMapBufferRange.
#else
    const bool uploadOnly=false; // Portable explicit provider/fixture remains synchronous.
#endif
    if(!readPackedTerrainFaces(source,captureFaces,faces,error,uploadOnly))return fail(error);
    std::vector<std::array<mesh::JavaVertex,4>> materialFaces;
    if(needsMaterial){
        shaderbridge::camera::Vec origin{};
        if(!depthFrame.javaCamera||
           !shaderbridge::nativecamera::chunkOrigin(depthFrame.javaCamera->eye,model,origin)){
            return fail("Java terrain requires native block metadata and correlated absolute camera");
        }
        unsigned omitted=0;
        auto* partial=selectedSource.front().observedWorldTest?&omitted:nullptr;
        GLint front=GL_CCW,cull=GL_BACK;
        glGetIntegerv(GL_FRONT_FACE,&front);glGetIntegerv(GL_CULL_FACE_MODE,&cull);
        bool cubeLookup=partial&&!blended&&glIsEnabled(GL_CULL_FACE)&&cull==GL_BACK;
        bool mapped=shaderbridge::nativematerial::registry.map(selectedSource.front().blockRules,faces,origin,materialFaces,error,partial,cubeLookup,front==GL_CW);
        r.skippedFaces+=omitted;
        if(!mapped)return fail(error);
    }
    std::vector<mesh::JavaVertex> vertices;std::vector<std::uint32_t> indices;
    vertices.reserve(faces.size()*4);indices.reserve(faces.size()*6);
    const auto mappedCount=needsMaterial?materialFaces.size():faces.size();
    for(std::size_t i=0;i<mappedCount;++i){
        std::array<mesh::JavaVertex,4> mapped{};
        if(needsMaterial)mapped=materialFaces[i];
        else if(!mesh::translateQuadGeometry(faces[i],mapped,error))return fail(error);
        auto base=std::uint32_t(vertices.size());
        vertices.insert(vertices.end(),mapped.begin(),mapped.end());
        for(auto j:{0u,1u,2u,0u,2u,3u})indices.push_back(base+j);
    }
    if(graph){
        // Collect a bounded, owned mesh once, then reuse it in the pack's
        // real light-space and camera-space programs. Native atlas textures
        // are frame-local and validated by the actual geometry binding path.
        if(!depthFrame.javaCamera)return fail("Terrain graph requires correlated camera");
        if(r.info.batches&&(r.scene.width!=draw.width||r.scene.height!=draw.height||
            r.nativeFbo!=GLuint(nativeFbo)))return fail("Terrain graph target changed");
        if(!hasOffset||(shadowGraph&&glGetUniformLocation(shadow.program,"optTerrainOffset")<0))
            return fail("Terrain graph requires camera-relative chunk offsets");
        if(view!=depthFrame.javaCamera->view||projection!=depthFrame.javaCamera->projection)
            return fail("Terrain graph camera changed within frame");
        WorldBatch batch;
        // Private Java targets have different color/depth attachments.
        // Native alpha masking and polygon offsets must not mask their data.
        NativeRasterState raster;
        GLint cull=GL_BACK,front=GL_CCW;
        glGetIntegerv(GL_CULL_FACE_MODE,&cull);glGetIntegerv(GL_FRONT_FACE,&front);
        raster.cullMode=unsigned(cull);raster.frontFace=unsigned(front);
        raster.depthFunc=GL_LEQUAL;
        raster.equationRgb=raster.equationAlpha=GL_FUNC_ADD;
        raster.srcRgb=raster.srcAlpha=GL_ONE;
        raster.dstRgb=raster.dstAlpha=GL_ZERO;
        if(nativeScissor){std::array<int,4> box{};glGetIntegerv(GL_SCISSOR_BOX,box.data());raster.scissor=box;}
        if(blended){
            auto read=[&](GLenum name,unsigned& out){GLint v=0;glGetIntegerv(name,&v);out=unsigned(v);};
            read(GL_BLEND_SRC_RGB,raster.srcRgb);read(GL_BLEND_DST_RGB,raster.dstRgb);
            read(GL_BLEND_SRC_ALPHA,raster.srcAlpha);read(GL_BLEND_DST_ALPHA,raster.dstAlpha);
            read(GL_BLEND_EQUATION_RGB,raster.equationRgb);read(GL_BLEND_EQUATION_ALPHA,raster.equationAlpha);
            glGetFloatv(GL_BLEND_COLOR,raster.blendColor.data());
        }
        batch.blend=blended;batch.depthTest=true;batch.depthWrite=depthWrite;
        batch.cull=glIsEnabled(GL_CULL_FACE);batch.raster=raster;
        if(!r.info.batches){
            auto fogLoc=glGetUniformLocation(nativeProgram,"FogColor");
            GLint n=0;glGetProgramiv(nativeProgram,GL_ACTIVE_UNIFORMS,&n);
            bool found=false;
            for(GLint i=0;i<n&&i<512;++i){
                GLchar name[128]{};GLsizei len=0;GLint size=0;GLenum type=0;
                glGetActiveUniform(nativeProgram,GLuint(i),sizeof(name),&len,&size,&type,name);
                if(std::string_view(name)=="FogColor"&&size==1&&type==GL_FLOAT_VEC4)found=true;
            }
            if(!found||fogLoc<0)return fail("Terrain graph requires observed fog color");
            glGetUniformfv(nativeProgram,fogLoc,r.scene.fogClear.data());
            WorldUniform fog;fog.name="fogColor";fog.glType=GL_FLOAT_VEC3;
            std::copy_n(r.scene.fogClear.begin(),3,fog.floats.begin());
            if(!publishWorldUniforms({fog},error))return fail(error);
            r.scene.width=draw.width;r.scene.height=draw.height;r.nativeFbo=GLuint(nativeFbo);
        }
        auto bytes=std::uint64_t(vertices.size())*sizeof(mesh::JavaVertex)+indices.size()*sizeof(std::uint32_t);
        if(r.queuedBytes+bytes>kTerrainMeshLimit)return fail("Terrain graph mesh budget exceeded");
        CachedTerrainMesh temporary;
        bool retained=false;
        if(!acquireObservedMesh(vertices,indices,needsMaterial?0x1ffu:geometricMask,
            replayFrameSerial,temporary,retained,error))return fail(error);
        draw.vao=temporary.vao;draw.count=temporary.count;draw.indexType=GL_UNSIGNED_INT;
        batch.geometry=draw;
        auto caster=draw;caster.program=shadowName;
        // Keep the camera matrices needed by pack uniforms, but the legacy
        // gl_ModelViewProjectionMatrix is replaced by renderShadowScene.
        r.queuedBytes+=temporary.bytes;
        if(!retained){r.meshes.push_back(temporary);r.transientBytes+=temporary.bytes;terrainMeshBytes+=temporary.bytes;}
        if(blended){
            r.scene.translucent.push_back(std::move(batch));
            if(shadowGraph)r.scene.shadowTranslucent.push_back(std::move(caster));
        }else{
            r.scene.opaque.push_back(std::move(batch));
            if(shadowGraph)r.scene.shadowOpaque.push_back(std::move(caster));
        }
        r.info.width=draw.width;r.info.height=draw.height;
        ++r.info.batches;r.info.faces+=unsigned(mappedCount);error.clear();return true;
    }
    // No borrowed native buffers survive this call.
    SavedState saved;
    GLint oldRenderbuffer=0;glGetIntegerv(GL_RENDERBUFFER_BINDING,&oldRenderbuffer);
    struct Restore {
        SavedState& state;GLint rb;
        ~Restore(){glBindRenderbuffer(GL_RENDERBUFFER,GLuint(rb));state.restore();}
    } restore{saved,oldRenderbuffer};
    if(direct){
        // A second draw of the selected Java material changes only pixels
        // already occupied at the same depth by the native terrain draw.
        // No guessed end-of-world boundary or fullscreen overwrite.
        if(r.info.batches&&(r.info.width!=draw.width||r.info.height!=draw.height))
            return fail("Direct terrain viewport changed during frame");
        draw.framebuffer=GLuint(nativeFbo);
    }else if(!r.fbo){
        GLint maxDraw=0,maxColor=0;
        glGetIntegerv(GL_MAX_DRAW_BUFFERS,&maxDraw);glGetIntegerv(GL_MAX_COLOR_ATTACHMENTS,&maxColor);
        if(g.targets.size()>std::size_t(std::min(maxDraw,maxColor)))return fail("Terrain G-buffer route limit");
        std::vector<FormatInfo> formats;
        std::uint64_t bytesPerPixel=4;
        for(unsigned target:g.targets){
            FormatInfo fmt{};
            for(auto const& entry:selectedSource.front().colorFormats)
                if(entry.first==target)fmt=resolveColorFormat(entry.second);
            if(!fmt.bytes)return fail("Unsupported terrain G-buffer format");
            for(auto const& scale:selectedSource.front().bufferScales)
                if(scale.index==target&&(scale.width!=1||scale.height!=1))
                    return fail("Scaled terrain G-buffer is unsupported");
            formats.push_back(fmt);bytesPerPixel+=fmt.bytes;
        }
        r.bytes=std::uint64_t(draw.width)*draw.height*bytesPerPixel;
        if(r.bytes>32ull*1024*1024||
           r.bytes+colorTargetBytes+packGpuBytes+terrainMeshBytes+depthBytes()>kMemoryLimit)
            return fail("Terrain G-buffer memory budget exceeded");
        glGenFramebuffers(1,&r.fbo);glBindFramebuffer(GL_FRAMEBUFFER,r.fbo);
        glGenRenderbuffers(1,&r.depth);glBindRenderbuffer(GL_RENDERBUFFER,r.depth);
        glRenderbufferStorage(GL_RENDERBUFFER,GL_DEPTH_COMPONENT24,draw.width,draw.height);
        glFramebufferRenderbuffer(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_RENDERBUFFER,r.depth);
        glActiveTexture(GL_TEXTURE0);glBindSampler(0,0);glBindBuffer(GL_PIXEL_UNPACK_BUFFER,0);
        r.colors.resize(g.targets.size());
        std::vector<GLenum> routes;
        for(unsigned i=0;i<g.targets.size();++i){
            if(!allocateTexture(r.colors[i],draw.width,draw.height,formats[i]))
                return fail("Cannot allocate terrain G-buffer color");
            GLenum attachment=GL_COLOR_ATTACHMENT0+i;
            glFramebufferTexture2D(GL_FRAMEBUFFER,attachment,GL_TEXTURE_2D,r.colors[i],0);
            routes.push_back(attachment);
        }
        glDrawBuffers(GLsizei(routes.size()),routes.data());glReadBuffer(GL_COLOR_ATTACHMENT0);
        if(!r.fbo||!r.depth||glCheckFramebufferStatus(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE)
            return fail("Incomplete terrain G-buffer");
        glDisable(GL_SCISSOR_TEST);
        const GLfloat zero[4]={0,0,0,0},farDepth=1;
        for(unsigned i=0;i<routes.size();++i)glClearBufferfv(GL_COLOR,i,zero);
        glClearBufferfv(GL_DEPTH,0,&farDepth);
        r.info.framebuffer=r.fbo;r.info.width=draw.width;r.info.height=draw.height;r.info.targets=g.targets;
    }else if(r.info.width!=draw.width||r.info.height!=draw.height||r.info.targets!=g.targets)
        return fail("Terrain G-buffer shape changed within frame");
    auto meshBytes=std::uint64_t(vertices.size())*sizeof(mesh::JavaVertex)+indices.size()*sizeof(std::uint32_t);
    if(r.bytes+meshBytes+colorTargetBytes+packGpuBytes+terrainMeshBytes+depthBytes()>kMemoryLimit)
        return fail("Terrain replay mesh budget exceeded");
    CachedTerrainMesh temporary;
    if(!uploadMappedTerrainMesh(vertices,indices,GL_STREAM_DRAW,needsMaterial?0x1ffu:geometricMask,temporary,error))return fail(error);
    if(!direct)draw.framebuffer=r.fbo;
    draw.vao=temporary.vao;draw.count=temporary.count;draw.indexType=GL_UNSIGNED_INT;
    if(nativeScissor)glEnable(GL_SCISSOR_TEST);else glDisable(GL_SCISSOR_TEST);
    struct RestoreDepthFunc {GLint value;~RestoreDepthFunc(){glDepthFunc(GLenum(value));}}
        restoreDepthFunc{nativeDepthFunc};
    if(direct){glDepthFunc(GL_EQUAL);glDepthMask(GL_FALSE);}
    // Candidate replay must not set the dimensions of the verified Java
    // frame; the actual presentation/phase adapter still owns that state.
    const int oldWidth=frameViewWidth,oldHeight=frameViewHeight;
    frameViewWidth=frameViewHeight=0;
    struct RestoreDimensions {int w,h;~RestoreDimensions(){frameViewWidth=w;frameViewHeight=h;}}
        dimensions{oldWidth,oldHeight};
    bool ok=drawGeometryInternal(draw,error,direct);deleteTerrainBuffers(temporary);
    if(!ok)return fail(error);
    if(direct){r.info.width=draw.width;r.info.height=draw.height;}
    ++r.info.batches;r.info.faces+=unsigned(faces.size());
    error.clear();return true;
}

bool beginJavaFrame(int width,int height,std::string& error){
    if(eglGetCurrentContext()==EGL_NO_CONTEXT||eglGetCurrentContext()!=context||
       eglGetCurrentSurface(EGL_DRAW)!=pipelineSurface||selectedSource.empty()){
        error="No selected Java frame on this EGL surface";return false;
    }
    if(width<=0||height<=0||width>4096||height>4096){
        error="Invalid Java frame viewport";return false;
    }
    if(frameViewWidth>0&&(width!=frameViewWidth||height!=frameViewHeight)){
        error="Java frame viewport changed during rendering";return false;
    }
    frameViewWidth=width;frameViewHeight=height;
    beginFrameTiming();
    return true;
}
bool captureNativeRasterState(WorldBatch& batch,std::string& error,bool allowScissor){
    if(eglGetCurrentContext()==EGL_NO_CONTEXT||eglGetCurrentContext()!=context||
       eglGetCurrentSurface(EGL_DRAW)!=pipelineSurface||!captureRequested()){
        error="Raster capture requires selected render context";return false;
    }
    // These states require a separate pass/attachment mapping. Reject them
    // instead of silently replaying a different draw.
    if(glIsEnabled(GL_STENCIL_TEST)||glIsEnabled(GL_RASTERIZER_DISCARD)||
       (!allowScissor&&glIsEnabled(GL_SCISSOR_TEST))||glIsEnabled(GL_POLYGON_OFFSET_FILL)||
       glIsEnabled(GL_SAMPLE_ALPHA_TO_COVERAGE)){
        error="Unsupported native terrain raster state";return false;
    }
    GLboolean mask=GL_FALSE,colors[4]{};
    GLfloat range[2]{};
    glGetBooleanv(GL_DEPTH_WRITEMASK,&mask);glGetBooleanv(GL_COLOR_WRITEMASK,colors);
    glGetFloatv(GL_DEPTH_RANGE,range);
    if(!colors[0]||!colors[1]||!colors[2]||!colors[3]||range[0]!=0||range[1]!=1){
        error="Unsupported native color mask or depth range";return false;
    }
    NativeRasterState r;
    if(glIsEnabled(GL_SCISSOR_TEST)){
        std::array<int,4> box{};glGetIntegerv(GL_SCISSOR_BOX,box.data());r.scissor=box;
    }
    auto read=[&](GLenum name,unsigned& out){GLint v=0;glGetIntegerv(name,&v);out=unsigned(v);};
    read(GL_DEPTH_FUNC,r.depthFunc);read(GL_BLEND_SRC_RGB,r.srcRgb);read(GL_BLEND_DST_RGB,r.dstRgb);
    read(GL_BLEND_SRC_ALPHA,r.srcAlpha);read(GL_BLEND_DST_ALPHA,r.dstAlpha);
    read(GL_BLEND_EQUATION_RGB,r.equationRgb);read(GL_BLEND_EQUATION_ALPHA,r.equationAlpha);
    read(GL_CULL_FACE_MODE,r.cullMode);read(GL_FRONT_FACE,r.frontFace);
    glGetFloatv(GL_BLEND_COLOR,r.blendColor.data());
    bool blend=glIsEnabled(GL_BLEND),depth=glIsEnabled(GL_DEPTH_TEST),cull=glIsEnabled(GL_CULL_FACE);
    if(glGetError()!=GL_NO_ERROR){error="Native raster capture failed";return false;}
    batch.blend=blend;batch.depthTest=depth;batch.depthWrite=mask;batch.cull=cull;batch.raster=r;
    error.clear();return true;
}

bool renderJavaWorldScene(WorldScene const& scene,std::string& error){
    OwnedGpuScope owned;
    if(worldSceneRendered){error="Java world scene already executed this frame";return false;}
    if(scene.opaque.empty()||scene.opaque.size()+scene.hand.size()+scene.translucent.size()>65536){
        error="No supplied opaque world geometry or excessive batch count";return false;
    }
    for(float v:scene.fogClear)if(!std::isfinite(v)){error="Invalid world fog clear color";return false;}
    if(!beginJavaFrame(scene.width,scene.height,error))return false;
    syncDepthContext();
    std::array<bool,kBuffers> used{},geometryInputs{};
    std::vector<GLuint> inspectedPrograms;
    std::array<FormatInfo,kBuffers> formats{};
    for(auto const& entry:selectedSource.front().colorFormats)formats[entry.first]=resolveColorFormat(entry.second);
    auto inspect=[&](std::vector<WorldBatch> const& draws){
        for(auto const& batch:draws){
            GeometryHandle g;
            if(!acquireGeometryProgram(batch.geometry.program,g,error))return false;
            if(g.shadow){error="Shadow program in main geometry stage";return false;}
            if(std::find(inspectedPrograms.begin(),inspectedPrograms.end(),g.program)!=inspectedPrograms.end())continue;
            inspectedPrograms.push_back(g.program);
            GLint uniforms=0;glGetProgramiv(g.program,GL_ACTIVE_UNIFORMS,&uniforms);
            for(GLint i=0;i<uniforms;++i){
                char name[256]{};GLsizei len=0;GLint size=0;GLenum type=0;
                glGetActiveUniform(g.program,GLuint(i),sizeof(name),&len,&size,&type,name);
                std::string_view n(name);
                if(type!=GL_SAMPLER_2D||size!=1||n=="tex"||n=="texture"||n=="optGeometryAtlas")continue;
                if(std::any_of(packGpu.begin(),packGpu.end(),[&](auto const& p){return p.sampler==n;}))continue;
                auto idx=bufferIndex(std::string(n));
                if(idx>=0&&idx<int(kBuffers))geometryInputs[unsigned(idx)]=true;
            }
            for(auto i:g.targets){
                if(i>=kBuffers||!formats[i].bytes||historyNeeded[i]||
                   bufferScales[i][0]!=1.0f||bufferScales[i][1]!=1.0f){
                    error="Unsupported main geometry output or temporal conflict";return false;
                }
                used[i]=true;
            }
        }
        return true;
    };
    // The set is taken from the linked, active geometry programs, not
    // arbitrary requested samplers that would turn into fake buffers.
    if(!inspect(scene.opaque)||!inspect(scene.hand)||!inspect(scene.translucent))return false;
    if(!used[0]){error="No actual main scene color producer";return false;}
    // Iris clears declared attachments at frame start, including a buffer
    // whose geometry writer is disabled by the current pack profile. A
    // clear value is real pack-defined state, not an invented G-buffer.
    // Keep history attachments and scaled postprocess-only targets separate.
    auto allocated=used;
    if(selectedSource.front().declaredBufferClears){
        // Active staged programs can link before scene/depth data exists.
        // Discover real sampled inputs before allocating declared targets;
        // an unused desktop RGB16F attachment must not block mobile LOW.
        bool staged=hasDeferred();
        auto persistent=historyNeeded;
        if(pipeline.empty()||waitingForResources){
            for(auto const& pass:selectedSource){
                bool enabled=true;std::uint32_t mip=0,history=0;
                if(!evaluateEnabled(pass,enabled,mip,history,error))return false;
                if(enabled){
                    staged|=pass.deferred;
                    for(unsigned i=0;i<kBuffers;++i)
                        persistent[i]|=(history&(std::uint32_t(1)<<i))!=0;
                }
            }
            if(staged){
                SavedState linkState;
                bool linked=preparePackResources(error);
                if(linked){discardGpu();linked=compilePipeline(selectedSource,error);}
                if(!linked){discardGpu();waitingForResources=true;linkState.restore();return false;}
                waitingForResources=false;activeLabel=selectedLabel;
                linkState.restore();
            }
        }
        for(auto const& entry:selectedSource.front().colorFormats){
            auto i=entry.first;
            bool scaled=std::any_of(selectedSource.front().bufferScales.begin(),
                selectedSource.front().bufferScales.end(),[&](auto const& scale){
                    return scale.index==i&&(scale.width!=1.0f||scale.height!=1.0f);
                });
            if(i<kBuffers&&i!=0&&!persistent[i]&&!scaled&&formats[i].bytes&&
               (!staged||sceneNeeded[i]||geometryInputs[i]))allocated[i]=true;
        }
    }
    SavedState saved;
    GLint oldDepthFunc=GL_LESS,srcRgb=0,dstRgb=0,srcAlpha=0,dstAlpha=0,eqRgb=0,eqAlpha=0;
    GLfloat oldRange[2]{},oldBlendColor[4]{};
    GLint oldCull=GL_BACK,oldFront=GL_CCW;
    glGetIntegerv(GL_CULL_FACE_MODE,&oldCull);glGetIntegerv(GL_FRONT_FACE,&oldFront);
    glGetFloatv(GL_BLEND_COLOR,oldBlendColor);
    glGetIntegerv(GL_DEPTH_FUNC,&oldDepthFunc);glGetFloatv(GL_DEPTH_RANGE,oldRange);
    glGetIntegerv(GL_BLEND_SRC_RGB,&srcRgb);glGetIntegerv(GL_BLEND_DST_RGB,&dstRgb);
    glGetIntegerv(GL_BLEND_SRC_ALPHA,&srcAlpha);glGetIntegerv(GL_BLEND_DST_ALPHA,&dstAlpha);
    glGetIntegerv(GL_BLEND_EQUATION_RGB,&eqRgb);glGetIntegerv(GL_BLEND_EQUATION_ALPHA,&eqAlpha);
    GLuint work=0,read=0;
    auto invalidate=[&](){
        for(unsigned i=0;i<3;++i)depthFrame.images[i].fresh=false;
        for(unsigned i=0;i<kBuffers;++i)depthFrame.colors[i].fresh=false;
        deferredReady=false;
    };
    auto finish=[&](bool ok){
        if(work)glDeleteFramebuffers(1,&work);
        if(read)glDeleteFramebuffers(1,&read);
        glDepthFunc(GLenum(oldDepthFunc));glDepthRangef(oldRange[0],oldRange[1]);
        glBlendFuncSeparate(GLenum(srcRgb),GLenum(dstRgb),GLenum(srcAlpha),GLenum(dstAlpha));
        glBlendEquationSeparate(GLenum(eqRgb),GLenum(eqAlpha));
        glBlendColor(oldBlendColor[0],oldBlendColor[1],oldBlendColor[2],oldBlendColor[3]);
        glCullFace(GLenum(oldCull));glFrontFace(GLenum(oldFront));
        saved.restore();
        if(!ok)invalidate();
        worldSceneRendered=ok;return ok;
    };
    invalidate();
    if(glGetError()!=GL_NO_ERROR){error="Pre-existing GLES error at Java world stage";return finish(false);}
    if(!scene.shadowOpaque.empty()||!scene.shadowTranslucent.empty()){
        if(!renderShadowScene(scene.shadowOpaque,scene.shadowTranslucent,error))return finish(false);
    }
    auto& depth=depthFrame.images[0];
    auto pixels=std::uint64_t(scene.width)*scene.height;
    std::uint64_t oldBytes=0,bytes=pixels*12; // complete, pre-hand, pre-translucent
    for(unsigned i=0;i<3;++i)oldBytes+=depthFrame.images[i].bytes;
    for(unsigned i=0;i<kBuffers;++i){
        oldBytes+=depthFrame.colors[i].bytes;
        if(allocated[i])bytes+=pixels*formats[i].bytes;
    }
    if(colorTargetBytes+packGpuBytes+terrainMeshBytes+depthBytes()-oldBytes+bytes>kMemoryLimit){
        error="Java world geometry targets exceed GPU memory budget";return finish(false);
    }
    glActiveTexture(GL_TEXTURE0);glBindSampler(0,0);glBindBuffer(GL_PIXEL_UNPACK_BUFFER,0);
    if(!depth.tex||!depth.fbo||depth.width!=scene.width||depth.height!=scene.height||
       depth.format!=GL_DEPTH_COMPONENT24){
        releaseDepth(depth);
        glGenTextures(1,&depth.tex);glBindTexture(GL_TEXTURE_2D,depth.tex);
        glTexStorage2D(GL_TEXTURE_2D,1,GL_DEPTH_COMPONENT24,scene.width,scene.height);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_COMPARE_MODE,GL_NONE);
        glGenFramebuffers(1,&depth.fbo);glBindFramebuffer(GL_FRAMEBUFFER,depth.fbo);
        glFramebufferTexture2D(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_TEXTURE_2D,depth.tex,0);
        const GLenum none=GL_NONE;glDrawBuffers(1,&none);glReadBuffer(GL_NONE);
        if(!depth.tex||!depth.fbo||glCheckFramebufferStatus(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE||
            glGetError()!=GL_NO_ERROR){
            releaseDepth(depth);error="Cannot allocate main geometry depth";return finish(false);
        }
        depth.width=scene.width;depth.height=scene.height;depth.format=GL_DEPTH_COMPONENT24;depth.bytes=pixels*4;
    }
    glDisable(GL_SCISSOR_TEST);glDisable(GL_STENCIL_TEST);glDisable(GL_RASTERIZER_DISCARD);
    glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);glDepthMask(GL_TRUE);
    glDepthFunc(GL_LEQUAL);glDepthRangef(0,1);
    const GLfloat farDepth=1;
    glBindFramebuffer(GL_FRAMEBUFFER,depth.fbo);glClearBufferfv(GL_DEPTH,0,&farDepth);
    const GLenum first=GL_COLOR_ATTACHMENT0;
    for(unsigned i=0;i<kBuffers;++i){
        auto& d=depthFrame.colors[i];
        if(!allocated[i]){releaseColor(d);continue;}
        if(!d.tex||!d.fbo||d.width!=scene.width||d.height!=scene.height||d.format.internal!=formats[i].internal){
            releaseColor(d);d.format=formats[i];
            if(!allocateTexture(d.tex,scene.width,scene.height,d.format)){
                releaseColor(d);error="Cannot allocate geometry colortex"+std::to_string(i);return finish(false);
            }
            glGenFramebuffers(1,&d.fbo);glBindFramebuffer(GL_FRAMEBUFFER,d.fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER,first,GL_TEXTURE_2D,d.tex,0);
            glDrawBuffers(1,&first);glReadBuffer(first);
            if(!d.fbo||glCheckFramebufferStatus(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE||
                glGetError()!=GL_NO_ERROR){
                releaseColor(d);error="Incomplete geometry color target";return finish(false);
            }
            d.width=scene.width;d.height=scene.height;d.bytes=pixels*d.format.bytes;
        }
        glBindFramebuffer(GL_FRAMEBUFFER,d.fbo);
        const GLfloat white[4]={1,1,1,1},black[4]={0,0,0,0};
        glClearBufferfv(GL_COLOR,0,i==0?scene.fogClear.data():i==1?white:black);
    }
    glGenFramebuffers(1,&work);glGenFramebuffers(1,&read);
    if(!work||!read||glGetError()!=GL_NO_ERROR){error="Cannot initialize world geometry FBOs";return finish(false);}
    glBindFramebuffer(GL_FRAMEBUFFER,work);
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_TEXTURE_2D,depth.tex,0);
    GLint maxColor=0,maxDraw=0;
    glGetIntegerv(GL_MAX_COLOR_ATTACHMENTS,&maxColor);glGetIntegerv(GL_MAX_DRAW_BUFFERS,&maxDraw);
    unsigned slots=unsigned(std::min({maxColor,maxDraw,int(kBuffers)}));
    auto drawStage=[&](std::vector<WorldBatch> const& draws,bool updateSerial){
        for(auto const& batch:draws){
            auto draw=batch.geometry;GeometryHandle g;
            if(!batch.terrainFaces.empty()&&(draw.vao||draw.terrainMesh)){error="Ambiguous terrain batch: both VAO and CPU faces";return false;}
            if(!acquireGeometryProgram(draw.program,g,error))return false;
            if(g.targets.size()>slots){error="Geometry outputs exceed driver limits";return false;}
            glBindFramebuffer(GL_FRAMEBUFFER,work);
            for(unsigned i=0;i<slots;++i){
                GLuint tex=i<g.targets.size()?depthFrame.colors[g.targets[i]].tex:0;
                glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0+i,GL_TEXTURE_2D,tex,0);
            }
            glReadBuffer(first);
            if(batch.blend)glEnable(GL_BLEND);else glDisable(GL_BLEND);
            if(batch.depthTest)glEnable(GL_DEPTH_TEST);else glDisable(GL_DEPTH_TEST);
            if(batch.cull)glEnable(GL_CULL_FACE);else glDisable(GL_CULL_FACE);
            glDepthMask(batch.depthWrite?GL_TRUE:GL_FALSE);
            if(batch.raster&&batch.raster->scissor){
                auto const& box=*batch.raster->scissor;
                glEnable(GL_SCISSOR_TEST);glScissor(box[0],box[1],box[2],box[3]);
            }else glDisable(GL_SCISSOR_TEST);
            if(batch.raster){
                auto const& r=*batch.raster;
                glDepthFunc(r.depthFunc);glCullFace(r.cullMode);glFrontFace(r.frontFace);
                glBlendEquationSeparate(r.equationRgb,r.equationAlpha);
                glBlendFuncSeparate(r.srcRgb,r.dstRgb,r.srcAlpha,r.dstAlpha);
                glBlendColor(r.blendColor[0],r.blendColor[1],r.blendColor[2],r.blendColor[3]);
            }else{
                glDepthFunc(GL_LEQUAL);glCullFace(GL_BACK);glFrontFace(GL_CCW);
                glBlendEquationSeparate(GL_FUNC_ADD,GL_FUNC_ADD);
                glBlendFuncSeparate(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA,GL_ONE,GL_ONE_MINUS_SRC_ALPHA);
                glBlendColor(0,0,0,0);
            }
            draw.framebuffer=work;draw.width=scene.width;draw.height=scene.height;
            if(batch.terrainFaces.empty()){
                if(!drawGeometry(draw,error))return false;
            }else if(!drawTerrainQuads(draw,batch.terrainFaces,error))return false;
            if(updateSerial)for(auto i:g.targets)depthFrame.colors[i].serial=++snapshotSerial;
        }
        glDisable(GL_SCISSOR_TEST);
        return true;
    };
    if(!drawStage(scene.opaque,false))return finish(false);
    // Iris 1.21: depthtex2 excludes hand AND translucent geometry.
    if(!captureSceneDepth(DepthPhase::BeforeHand,depth.fbo,GL_DEPTH_COMPONENT24,scene.width,scene.height,error))
        return finish(false);
    if(!drawStage(scene.hand,false))return finish(false);
    if(!captureSceneDepth(DepthPhase::BeforeTranslucent,depth.fbo,GL_DEPTH_COMPONENT24,scene.width,scene.height,error))
        return finish(false);
    for(unsigned i=0;i<kBuffers;++i)if(allocated[i]){
        auto& d=depthFrame.colors[i];d.fresh=true;d.serial=++snapshotSerial;
    }
    // depthtex0 is the currently rendered main depth texture; at the
    // opaque boundary it contains the same geometry as depthtex1.
    depth.fresh=true;
    // A geometry pack can reach its first complete opaque phase before
    // swap has linked the composite graph. Link against these actual inputs.
    if(pipeline.empty()||waitingForResources){
        refreshCustomUniforms();
        if(!preparePackResources(error))return finish(false);
        discardGpu();
        if(!compilePipeline(selectedSource,error)){
            discardGpu();waitingForResources=true;return finish(false);
        }
        waitingForResources=false;activeLabel=selectedLabel;requestedActive=true;
    }
    if(hasDeferred()){
        if(!renderDeferred(scene.width,scene.height,error))return finish(false);
        // Preserve deferred output as the destination for later geometry.
        // The separate deferred texture remains the sampled source.
        for(unsigned i=0;i<kBuffers;++i)if(used[i]&&deferredOutputs[i]){
            GLuint src=deferredTexture(i);
            if(!src){error="Missing deferred output for geometry";return finish(false);}
            glBindFramebuffer(GL_READ_FRAMEBUFFER,read);
            glFramebufferTexture2D(GL_READ_FRAMEBUFFER,first,GL_TEXTURE_2D,src,0);glReadBuffer(first);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER,depthFrame.colors[i].fbo);
            if(glCheckFramebufferStatus(GL_READ_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE){
                error="Incomplete deferred output source";return finish(false);
            }
            glBlitFramebuffer(0,0,scene.width,scene.height,0,0,scene.width,scene.height,GL_COLOR_BUFFER_BIT,GL_NEAREST);
            if(glGetError()!=GL_NO_ERROR){error="Cannot seed translucent geometry from deferred output";return finish(false);}
            depthFrame.colors[i].serial=++snapshotSerial;
        }
    }
    if(!drawStage(scene.translucent,true))return finish(false);
    // The same owned depth attachment now includes translucent geometry.
    depth.fresh=true;
    return finish(true);
}

bool renderDeferred(int width,int height,std::string& error){
    OwnedGpuScope owned;
    if(eglGetCurrentContext()==EGL_NO_CONTEXT||eglGetCurrentContext()!=context||
        eglGetCurrentSurface(EGL_DRAW)!=pipelineSurface||!captureRequested()||!hasDeferred()||waitingForResources){
        error="Deferred graph is not prepared for this EGL surface";return false;
    }
    // Presentation status is not graph readiness: a failed native depth
    // match or an unpresented private frame must not disable future draws.
    {std::lock_guard lock(mu);if(pendingAction){error="Shader selection changing";return false;}}
    if(!beginJavaFrame(width,height,error))return false;
    refreshCustomUniforms();
    // Preserve native GL bindings. No deferred result is presented here.
    SavedState saved;
    bool ok=renderOpaqueStage(width,height,error);
    saved.restore();
    return ok;
}
bool presentJavaWorldScene(unsigned framebuffer,int width,int height,std::string& error){
    OwnedGpuScope owned;
    if(!worldSceneRendered||worldScenePresented){
        error="No unpresented mapped Java world this frame";return false;
    }
    if(!beginJavaFrame(width,height,error))return false;
    {
        std::lock_guard lock(mu);
        if(pendingAction!=0){error="Java shader selection is changing";return false;}
    }
    SavedState saved;
    auto finish=[&](bool ok){saved.restore();return ok;};
    if(framebuffer&&!glIsFramebuffer(framebuffer)){
        error="Invalid verified world destination";return finish(false);
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,framebuffer);
    GLint samples=0,draw=0;glGetIntegerv(GL_SAMPLES,&samples);glGetIntegerv(GL_DRAW_BUFFER0,&draw);
    if(glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE||
       samples>1||draw!=(framebuffer?GL_COLOR_ATTACHMENT0:GL_BACK)||glGetError()!=GL_NO_ERROR){
        error="Unsupported world destination framebuffer";return finish(false);
    }
    refreshCustomUniforms();
    if(!preparePackResources(error))return finish(false);
    if(pipeline.empty()||waitingForResources){
        discardGpu();
        if(!compilePipeline(selectedSource,error)){discardGpu();waitingForResources=true;return finish(false);}
        waitingForResources=false;activeLabel=selectedLabel;requestedActive=true;
    }
    // Only the mapped scene is valid input here, never a HUD/backbuffer copy.
    if(!sceneNeeded[0]||!depthFrame.colors[0].fresh){
        error="Missing mapped Java scene color";return finish(false);
    }
    auto started=std::chrono::steady_clock::now();
    if(!renderPipeline(width,height,error,framebuffer)){
        statusMessage(false,error+"; native world preserved");
        return finish(false);
    }
    worldScenePresented=true;renderedFrame=true;
    float ms=std::chrono::duration<float,std::milli>(std::chrono::steady_clock::now()-started).count();
    {
        std::lock_guard lock(mu);
        auto& m=renderMetrics;m.width=width;m.height=height;
        ++m.presentedFrames;m.lastCpuMs=ms;
        m.averageCpuMs=m.presentedFrames==1?ms:m.averageCpuMs*0.9f+ms*0.1f;
    }
    statusMessage(true,"Java mapped world presented before HUD: "+activeLabel);
    return finish(true);
}
unsigned deferredTexture(unsigned colortex){
    if(colortex>=kBuffers||!deferredReady||!deferredOutputs[colortex]||
       eglGetCurrentContext()!=context||eglGetCurrentSurface(EGL_DRAW)!=pipelineSurface)return 0;
    return textures[colortex][front[colortex]];
}
bool beginNativeWorldFrame(int width,int height,std::array<float,4> const& fog,
    std::uint64_t& token,std::string& error){
    OwnedGpuScope owned;
    if(nativeFrame.token||worldSceneRendered||!nextNativeFrameToken||
       !captureRequested()||selectedSource.empty()||selectedSource.front().geometryPrograms.empty()){
        error="Native world frame unavailable or already started";return false;
    }
    for(float x:fog)if(!std::isfinite(x)){error="Invalid native frame fog";return false;}
    // A semantic provider takes priority over the incomplete candidate
    // stream and releases its private GPU allocation before opening a frame.
    releaseTerrainReplay();
    if(!beginJavaFrame(width,height,error))return false;
    {std::lock_guard lock(mu);if(pendingAction){error="Java shader selection changing";return false;}}
    nativeFrame.token=nextNativeFrameToken++;
    nativeFrame.world=shaderbridge::nativematerial::registry.activeGeneration();
    nativeFrame.context=eglGetCurrentContext();nativeFrame.surface=eglGetCurrentSurface(EGL_DRAW);
    nativeFrame.scene.width=width;nativeFrame.scene.height=height;nativeFrame.scene.fogClear=fog;
    token=nativeFrame.token;error.clear();return true;
}
bool submitNativeWorldBatch(std::uint64_t token,NativeWorldPhase phase,
    WorldBatch const& batch,std::string& error){
    OwnedGpuScope owned;
    if(!nativeFrameMatches(token)||nativeFrame.failed||nativeFrame.finished){
        error="Expired or aborted native world frame";return false;
    }
    auto fail=[&](char const* msg){error=msg;invalidateNativeFrame();return false;};
    unsigned p=unsigned(phase);
    if(!phaseOpen(p))return fail("Native batch submitted outside its open phase");
    // Queued batches use owned mesh tokens or provider-owned VAOs. CPU face
    // payloads are not retained in the transaction (map/cache before submit).
    auto const& draw=batch.geometry;
    if(nativeFrame.batches>=16384||!batch.terrainFaces.empty()||
       bool(draw.vao)==bool(draw.terrainMesh)||draw.program.empty()||
       draw.uniforms.size()>128||draw.textures2D.size()>16||draw.samplers2D.size()>16)
        return fail("Invalid or excessive native batch");
    GeometryHandle g;
    if(!acquireGeometryProgram(draw.program,g,error)){invalidateNativeFrame();return false;}
    if(g.shadow!=(p<2))return fail("Native batch program does not match phase");
    if(p==0)nativeFrame.scene.shadowOpaque.push_back(draw);
    else if(p==1)nativeFrame.scene.shadowTranslucent.push_back(draw);
    else if(p==2)nativeFrame.scene.opaque.push_back(batch);
    else if(p==3)nativeFrame.scene.hand.push_back(batch);
    else nativeFrame.scene.translucent.push_back(batch);
    ++nativeFrame.batches;error.clear();return true;
}
bool submitBoundPackedTerrainBatch(std::uint64_t token,NativeWorldPhase phase,
    unsigned nativeProgram,int indexCount,PackedTerrainSource const& source,
    std::uint64_t batchKey,std::uint64_t revision,
    std::vector<TerrainFaceMetadata> const& metadata,
    std::vector<NativeSamplerMapping> const& mappings,
    GeometryDraw const& prototype,std::string& error){
    OwnedGpuScope owned;
    if(!nativeFrameMatches(token)||nativeFrame.failed||nativeFrame.finished){
        error="Expired or aborted native world frame";return false;
    }
    auto fail=[&](char const* msg){error=msg;invalidateNativeFrame();return false;};
    if(!phaseOpen(unsigned(phase))||
       indexCount<=0||indexCount%6||indexCount>16384*6)
        return fail("Invalid bound terrain phase or topology");
    auto [revisionIt,inserted]=nativeFrame.packedRevisions.emplace(batchKey,revision);
    if(!inserted&&revisionIt->second!=revision)return fail("Conflicting packed mesh revisions inside one frame");
    pruneStaleProviderTerrain(nativeFrame.world);
    auto cached=std::find_if(terrainMeshes.begin(),terrainMeshes.end(),
        [&](auto const& m){return m.key==batchKey&&m.revision==revision&&m.world==nativeFrame.world;});
    if((cached!=terrainMeshes.end()&&cached->count!=indexCount)||
       (cached==terrainMeshes.end()&&metadata.size()!=std::size_t(indexCount/6)))
        return fail("Native draw count does not match mesh metadata/revision");
    WorldBatch batch;
    if(unsigned(phase)>=2&&!captureNativeRasterState(batch,error)){
        invalidateNativeFrame();return false;
    }
    if(!preparePackedTerrainDraw(nativeProgram,source,batchKey,revision,metadata,mappings,
        prototype,batch.geometry,error)){
        invalidateNativeFrame();return false;
    }
    return submitNativeWorldBatch(token,phase,batch,error);
}
bool sealNativeWorldPhase(std::uint64_t token,NativeWorldPhase phase,std::string& error){
    if(!nativeFrameMatches(token)||nativeFrame.failed||nativeFrame.finished){
        error="Expired or aborted native world frame";return false;
    }
    if(nativeFrame.async||unsigned(phase)>=5||unsigned(phase)!=nativeFrame.nextPhase){
        invalidateNativeFrame();error="Native phases must be sealed in order";return false;
    }
    ++nativeFrame.nextPhase;error.clear();return true;
}
bool finishNativeWorldFrame(std::uint64_t token,unsigned verifiedPreHudFramebuffer,std::string& error){
    OwnedGpuScope owned;
    if(!nativeFrameMatches(token)||nativeFrame.failed||nativeFrame.finished){
        error="Expired or aborted native world frame";return false;
    }
    if(!nativeFrameWorldCurrent()||nativeFrame.async||nativeFrame.nextPhase!=5||nativeFrame.scene.opaque.empty()){
        invalidateNativeFrame();error="Incomplete or stale native world phases";return false;
    }
    auto& scene=nativeFrame.scene;
    if(!renderJavaWorldScene(scene,error)){
        invalidateNativeFrame();return false;
    }
    if(!nativeFrameWorldCurrent()){
        invalidateNativeFrame();error="World changed before native frame presentation";return false;
    }
    if(!presentJavaWorldScene(verifiedPreHudFramebuffer,scene.width,scene.height,error)){
        invalidateNativeFrame();return false;
    }
    nativeFrame.finished=true;
    shaderdiagnostics::record("Native world frame","Verified provider transaction presented; batches="+
        std::to_string(nativeFrame.batches),true);
    nativeFrame.scene={};releaseNativeSurfaceMeshes();error.clear();return true;
}
bool nativeProviderOwnsFrame(){return nativeFrameMatches(nativeFrame.token);}
bool abortNativeWorldFrame(std::uint64_t token){
    if(!nativeFrameMatches(token)||nativeFrame.finished)return false;
    invalidateNativeFrame();return true;
}

// Controlled on-device compatibility inputs. These describe a labeled
// outdoor LOW test setup, not sampled Minecraft data. Native values always
// win; no camera, celestial, biome, geometry, or texture is synthesized.
static bool publishControlledOutdoorInputs(std::string& used,std::string& error){
    used.clear();
    if(selectedSource.empty()||!selectedSource.front().controlledWorldTest)return true;
    if(!depthFrame.javaCamera||!named(depthFrame.uniforms,"sunAngle")||
       !named(depthFrame.uniforms,"rainStrength")||depthFrame.nativeBiomeSymbol.empty()){
        error="Controlled test still requires verified camera, celestial and native biome";return false;
    }
    std::vector<WorldUniform> assumptions;
    auto missing=[&](WorldUniform v){
        if(named(depthFrame.uniforms,v.name))return;
        if(!used.empty())used+=", ";
        used+=v.name;assumptions.push_back(std::move(v));
    };
    for(auto name:{"blindness","nightVision","darknessFactor","darknessLightFactor"}){
        WorldUniform v;v.name=name;v.glType=GL_FLOAT;missing(v);
    }
    for(auto name:{"isEyeInWater","heldBlockLightValue","heldBlockLightValue2"}){
        WorldUniform v;v.name=name;v.glType=GL_INT;missing(v);
    }
    for(auto name:{"eyeBrightness","eyeBrightnessSmooth"}){
        WorldUniform v;v.name=name;v.glType=GL_INT_VEC2;v.ints={0,240,0,0};missing(v);
    }
    WorldUniform relative;relative.name="relativeEyePosition";relative.glType=GL_FLOAT_VEC3;
    missing(relative);
    return assumptions.empty()||publishWorldUniforms(assumptions,error);
}

bool executeObservedTerrainGraph(unsigned& framebuffer,std::string& error){
    OwnedGpuScope owned;
    framebuffer=0;
    auto& r=terrainReplay;
    if(!r.graph||r.executed||r.scene.opaque.empty()||nativeFrame.token||
       r.world!=shaderbridge::nativematerial::registry.activeGeneration()||
       r.ctx!=eglGetCurrentContext()||r.surface!=eglGetCurrentSurface(EGL_DRAW)){
        error="No complete captured opaque terrain batch";return false;
    }
    {std::lock_guard lock(mu);if(pendingAction){error="Shader selection changed";return false;}}
    r.executed=true;
    auto start=shaderbridge::replaybudget::FrameBudget::Clock::now();
    struct GraphTimer {
        shaderbridge::replaybudget::FrameBudget& budget;
        shaderbridge::replaybudget::FrameBudget::Clock::time_point start;
        ~GraphTimer(){budget.add(shaderbridge::replaybudget::FrameBudget::Clock::now()-start);}
    } graphTimer{r.budget,start};
#if defined(__ANDROID__)
    if(r.budget.slow()){error="Capture took too long; skip experimental shader frame";return false;}
#endif
    std::string assumed;
    if(!publishControlledOutdoorInputs(assumed,error))return false;
    if(!assumed.empty())shaderdiagnostics::record("Controlled outdoor test assumptions",assumed,true);
    SavedState saved;
    const bool polygonOffset=glIsEnabled(GL_POLYGON_OFFSET_FILL);
    const bool alphaCoverage=glIsEnabled(GL_SAMPLE_ALPHA_TO_COVERAGE);
    glDisable(GL_POLYGON_OFFSET_FILL);glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    bool ok=renderJavaWorldScene(r.scene,error);
    if(polygonOffset)glEnable(GL_POLYGON_OFFSET_FILL);
    if(alphaCoverage)glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    if(ok){
        requestedActive=true;
        ok=renderPipeline(r.scene.width,r.scene.height,error,0,false);
    }
    saved.restore();
    if(ok)framebuffer=passFbo;
    r.graphOk=ok;
    // Only an explicit native provider may claim or present a complete frame.
    requestedActive=false;
    worldSceneRendered=false;
    return ok;
}

// Experimental pre-clear presentation. The candidate boundary comes from
// the native clear sequence, not a claimed complete Iris phase. GL_EQUAL
// against the original depth buffer limits output to actual matched terrain
// pixels. Unmatched terrain, entities, sky, HUD and depth are left intact.
bool presentObservedTerrainDepthMatched(unsigned framebuffer,int width,int height,std::string& error){
    OwnedGpuScope owned;
    auto& r=terrainReplay;
    if(selectedSource.empty()||!selectedSource.front().observedWorldTest||
       !r.graph||r.livePresented||r.world!=shaderbridge::nativematerial::registry.activeGeneration()||
       r.nativeFbo!=framebuffer||r.scene.width!=width||
       r.scene.height!=height||r.ctx!=eglGetCurrentContext()||
       r.surface!=eglGetCurrentSurface(EGL_DRAW)||nativeFrame.token){
        error="No current terrain graph for native depth boundary";return false;
    }
    {std::lock_guard lock(mu);if(pendingAction){error="Shader selection changed";return false;}}
    GLint native=0,samples=0,bits=0,draw=0,viewport[4]{},activeQuery=0,activeConservative=0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&native);
    glGetIntegerv(GL_SAMPLES,&samples);glGetIntegerv(GL_DEPTH_BITS,&bits);
    glGetIntegerv(GL_DRAW_BUFFER0,&draw);glGetIntegerv(GL_VIEWPORT,viewport);
    glGetQueryiv(GL_ANY_SAMPLES_PASSED,GL_CURRENT_QUERY,&activeQuery);
    glGetQueryiv(GL_ANY_SAMPLES_PASSED_CONSERVATIVE,GL_CURRENT_QUERY,&activeConservative);
    GLfloat range[2]{};glGetFloatv(GL_DEPTH_RANGE,range);
    if(unsigned(native)!=framebuffer||samples||bits!=24||activeQuery||activeConservative||
       viewport[0]||viewport[1]||viewport[2]!=width||viewport[3]!=height||
       range[0]!=0||range[1]!=1||(framebuffer==0?draw!=GL_BACK:draw!=GL_COLOR_ATTACHMENT0)||
       glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE||
       glGetError()!=GL_NO_ERROR){
        error="Native depth-match framebuffer unavailable";return false;
    }
    if(!r.executed){
        unsigned result=0;
        if(!executeObservedTerrainGraph(result,error))return false;
    }
    auto const& depth=depthFrame.images[0];
    if(!r.graphOk||!depth.fresh||!depth.tex||depth.format!=GL_DEPTH_COMPONENT24||
       depth.width!=width||depth.height!=height||!outputTex||!triangleVao){
        error="No current Java depth and final color";return false;
    }
    if(!depthMatchedProgram){
        const char* vs=R"(#version 300 es
void main(){vec2 uv=vec2(float((gl_VertexID<<1)&2),float(gl_VertexID&2));
gl_Position=vec4(uv*2.0-1.0,0.0,1.0);}
)";
        const char* fs=R"(#version 300 es
precision highp float;
uniform highp sampler2D javaDepth;
uniform sampler2D javaColor;
layout(location=0) out vec4 color;
void main(){
    ivec2 p=ivec2(gl_FragCoord.xy);
    float d=texelFetch(javaDepth,p,0).r;
    if(d>=1.0 || d<0.0)discard;
    gl_FragDepth=d;
    color=texelFetch(javaColor,p,0);
}
)";
        GLuint a=compile(GL_VERTEX_SHADER,vs,error);if(!a)return false;
        GLuint z=compile(GL_FRAGMENT_SHADER,fs,error);
        if(!z){glDeleteShader(a);return false;}
        GLuint p=glCreateProgram();
        if(!p){glDeleteShader(a);glDeleteShader(z);error="Cannot allocate depth-match program";return false;}
        glAttachShader(p,a);glAttachShader(p,z);glLinkProgram(p);
        glDeleteShader(a);glDeleteShader(z);
        GLint ok=0;glGetProgramiv(p,GL_LINK_STATUS,&ok);
        if(!ok){error=shaderLog(p,true);glDeleteProgram(p);return false;}
        depthMatchedProgram=p;
    }
    SavedState saved;
    GLint oldDepth=0;glGetIntegerv(GL_DEPTH_FUNC,&oldDepth);
    const bool polygon=glIsEnabled(GL_POLYGON_OFFSET_FILL),coverage=glIsEnabled(GL_SAMPLE_ALPHA_TO_COVERAGE);
    GLuint query=0;
    if(!pendingDepthMatch.name)glGenQueries(1,&query);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,framebuffer);
    glViewport(0,0,width,height);
    glDisable(GL_SCISSOR_TEST);glDisable(GL_BLEND);glDisable(GL_CULL_FACE);
    glDisable(GL_STENCIL_TEST);glDisable(GL_RASTERIZER_DISCARD);
    glDisable(GL_POLYGON_OFFSET_FILL);glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    glEnable(GL_DEPTH_TEST);glDepthFunc(GL_EQUAL);glDepthMask(GL_FALSE);
    glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_FALSE);
    glUseProgram(depthMatchedProgram);glBindVertexArray(triangleVao);
    glActiveTexture(GL_TEXTURE0);glBindSampler(0,0);glBindTexture(GL_TEXTURE_2D,depth.tex);
    glUniform1i(glGetUniformLocation(depthMatchedProgram,"javaDepth"),0);
    glActiveTexture(GL_TEXTURE1);glBindSampler(1,0);glBindTexture(GL_TEXTURE_2D,outputTex);
    glUniform1i(glGetUniformLocation(depthMatchedProgram,"javaColor"),1);
    bool ok=glGetError()==GL_NO_ERROR;
    if(ok){
        bool measuring=false;
        if(query){
            glBeginQuery(GL_ANY_SAMPLES_PASSED,query);
            measuring=glGetError()==GL_NO_ERROR;
        }
        glDrawArrays(GL_TRIANGLES,0,3);
        if(measuring)glEndQuery(GL_ANY_SAMPLES_PASSED);
        ok=glGetError()==GL_NO_ERROR;
        if(ok&&measuring){
            pendingDepthMatch={eglGetCurrentContext(),query,replayFrameSerial,0};
            query=0; // poll only when result is available
        }
    }
    if(query)glDeleteQueries(1,&query);
    glDepthFunc(GLenum(oldDepth));
    if(polygon)glEnable(GL_POLYGON_OFFSET_FILL);
    if(coverage)glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    saved.restore();
    r.livePresented=ok;
    if(!ok){error="Native depth-match draw submission failed";return false;}
    shaderdiagnostics::record("Java world test","Actual Java depth-matched draw submitted before native clear; sample coverage pending (partial scene)",true);
    error.clear();return true;
}

bool presentObservedWorldTest(int width,int height,std::string& error){
    OwnedGpuScope owned;
    auto const& r=terrainReplay;
    if(selectedSource.empty()||!selectedSource.front().observedWorldTest||
       !r.graphOk||!r.executed||r.world!=shaderbridge::nativematerial::registry.activeGeneration()||
       !passFbo||!glIsFramebuffer(passFbo)||
       r.ctx!=eglGetCurrentContext()||r.surface!=eglGetCurrentSurface(EGL_DRAW)||
       width!=r.scene.width||height!=r.scene.height||width<16||height<16){
        error="No current private Java test frame";return false;
    }
    {std::lock_guard lock(mu);if(pendingAction){error="Shader selection changed";return false;}}
    SavedState saved;
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,0);
    GLint samples=0,draw=0;glGetIntegerv(GL_SAMPLES,&samples);glGetIntegerv(GL_DRAW_BUFFER0,&draw);
    glBindFramebuffer(GL_READ_FRAMEBUFFER,passFbo);glReadBuffer(GL_COLOR_ATTACHMENT0);
    if(samples>1||draw!=GL_BACK||glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE||
       glCheckFramebufferStatus(GL_READ_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE||glGetError()!=GL_NO_ERROR){
        saved.restore();error="Unsupported native test preview framebuffer";return false;
    }
    // Center the half-size comparison image. Do not replace the whole
    // framebuffer or claim a verified pre-HUD boundary.
    glDisable(GL_SCISSOR_TEST);
    int x=width/4,y=height/4;
    glBlitFramebuffer(0,0,width,height,x,y,x+width/2,y+height/2,GL_COLOR_BUFFER_BIT,GL_NEAREST);
    bool ok=glGetError()==GL_NO_ERROR;
    saved.restore();
    if(!ok){error="Cannot display private Java test image";return false;}
    error.clear();return true;
}

void beforeSwap(int width,int height) {
    OwnedGpuScope owned;
    EGLContext now=eglGetCurrentContext();
    if(now==EGL_NO_CONTEXT)return;
    auto surface=eglGetCurrentSurface(EGL_DRAW);
    bm::mirror.beginFrame(reinterpret_cast<std::uintptr_t>(now),captureRequested());
    collectObservedBufferSnapshots(now);
    pollDepthMatch();
    // The private, incomplete terrain stream is never presented at swap.
    // A future verified provider can consume it before this boundary.
    const unsigned directBatches=directTerrainRequested()&&terrainReplay.ctx==now&&
        terrainReplay.surface==surface?terrainReplay.info.batches:0;
    const bool directRejected=terrainReplay.rejected;
    const bool candidateGraph=terrainReplay.graph&&terrainReplay.ctx==now&&terrainReplay.surface==surface;
    bool candidateOk=terrainReplay.graphOk,previewOk=terrainReplay.livePresented;
    const bool liveTerrain=terrainReplay.livePresented;
    const bool liveConfirmed=terrainReplay.depthMatchConfirmed;
    const bool testSelected=!selectedSource.empty()&&selectedSource.front().observedWorldTest;
    std::string candidateError;
    auto testStart=std::chrono::steady_clock::now();
    if(candidateGraph&&!terrainReplay.executed){
        unsigned privateFbo=0;
        candidateOk=executeObservedTerrainGraph(privateFbo,candidateError);
        if(candidateOk)shaderdiagnostics::record("Java terrain graph",
            "Actual captured terrain through world + deferred/final stages (shadows when declared), private output; batches="+
            std::to_string(terrainReplay.info.batches)+" skipped="+std::to_string(terrainReplay.skipped),true);
    }
    if(candidateGraph&&candidateOk&&testSelected&&!liveTerrain)
        previewOk=presentObservedWorldTest(width,height,candidateError);
    const bool controlledSelected=testSelected&&selectedSource.front().controlledWorldTest;
    auto captureMs=std::chrono::duration<float,std::milli>(terrainReplay.budget.work).count();
    const bool slowFrame=terrainReplay.graph&&terrainReplay.budget.slow();
    if(observedCooldown)--observedCooldown;
    if(slowFrame)observedCooldown=30;
    const auto testCounts=std::string(controlledSelected?"CONTROLLED OUTDOOR INPUTS; ":"")+
        "work="+std::to_string(int(captureMs))+"ms; attempts="+std::to_string(terrainReplay.budget.attempts)+
        (terrainReplay.budget.limited?" limited; ":"; ")+"batches="+std::to_string(terrainReplay.info.batches)+
        " faces="+std::to_string(terrainReplay.info.faces)+
        " skipped batches="+std::to_string(terrainReplay.skipped)+
        " unmatched faces="+std::to_string(terrainReplay.skippedFaces)+
        "; mesh cache hits="+std::to_string(observedMeshHits)+" misses="+std::to_string(observedMeshMisses)+
        " bytes="+std::to_string(observedMeshCacheBytes);
    if(!candidateOk&&!terrainReplay.lastError.empty())
        candidateError+="; last draw: "+terrainReplay.lastError;
    if(terrainReplay.fbo&&terrainReplay.info.batches&&!terrainReplay.rejected)
        shaderdiagnostics::record("Java terrain replay",
            "Translated geometry drawn into private G-buffer; batches="+
            std::to_string(terrainReplay.info.batches)+" faces="+
            std::to_string(terrainReplay.info.faces),true);
    releaseTerrainReplay();
    // Discard unconsumed owned surfaces before a context/selection teardown.
    releaseNativeSurfaceMeshes();
    syncDepthContext();
    ConsumeDepthFrame consumeDepth;
    struct EndDeferredFrame {
        ~EndDeferredFrame(){nativeFrame={};deferredReady=false;worldSceneRendered=false;worldScenePresented=false;nativeTerrainRendered=false;frameClockReady=false;frameViewWidth=frameViewHeight=0;}
    } endDeferredFrame;
    if(context!=now||pipelineSurface!=surface){
        if(context!=now)abandonContext();else{discardGeometry();discardGpu();}
        pipelineSurface=surface;
        if(!selectedSource.empty()){
            waitingForResources=true;attemptedResources=false;
            statusMessage(false,"Graphics surface changed; waiting for current-frame resources");
        }
    }
    int action=0;
    std::vector<Pass> passes;
    std::string label;
    {
        std::lock_guard lock(mu);
        action=std::exchange(pendingAction,0);
        if(action==1){passes=std::move(pendingPasses);label=std::move(pendingLabel);}
    }
    if(action==2){
        asynccommands::mailbox.clear();
        observedCooldown=0;
        {std::lock_guard lock(mu);renderMetrics={};}
        discardGeometry();discardGpu();discardPackResources();
        for(auto& d:depthFrame.images)releaseDepth(d);
        for(auto& d:depthFrame.colors)releaseColor(d);
        selectedSource.clear();selectedLabel.clear();lastResourceSignature.clear();
        waitingForResources=false;attemptedResources=false;
        return;
    }
    if(action==1){
        asynccommands::mailbox.clear();
        observedCooldown=0;
        {std::lock_guard lock(mu);renderMetrics={};}
        discardGeometry();discardGpu();discardPackResources();
        depthFrame.previousCamera.clear();deriveCamera();
        depthFrame.smoothPrevious.clear();depthFrame.previousTime={};depthFrame.frameTime={};
        depthFrame.eyeSmooth.clear();depthFrame.eyePublished=false;
        selectedSource=std::move(passes);selectedLabel=std::move(label);
        waitingForResources=true;attemptedResources=false;
    }
    if(worldScenePresented&&action==0){
        consumeDepth.rendered=true;
        return; // The game's HUD may already be present. Never overwrite it.
    }
    if(nativeFrame.token&&action==0){
        // A provider transaction that did not present successfully may not
        // fall through to swap and overwrite the native HUD or partial world.
        {std::lock_guard lock(mu);++renderMetrics.waitingFrames;}
        renderedFrame=false;
        statusMessage(false,"Incomplete native world transaction; vanilla preserved");
        return;
    }
    if((testSelected&&action==0)||(action==1&&!selectedSource.empty()&&selectedSource.front().observedWorldTest)){
        consumeDepth.rendered=candidateOk;
        requestedActive=previewOk;
        {
            std::lock_guard lock(mu);
            renderMetrics.width=width;renderMetrics.height=height;
            if(previewOk){
                ++renderMetrics.presentedFrames;
                auto ms=std::max(captureMs,std::chrono::duration<float,std::milli>(std::chrono::steady_clock::now()-testStart).count());
                renderMetrics.lastCpuMs=ms;
                renderMetrics.averageCpuMs=renderMetrics.presentedFrames==1?ms:renderMetrics.averageCpuMs*0.9f+ms*0.1f;
            }else ++renderMetrics.waitingFrames;
        }
        statusMessage(previewOk,previewOk?(liveTerrain?(liveConfirmed?"World Test native depth match (partial terrain; not full BSL): ":"World Test depth draw submitted (partial terrain; sample coverage pending): "):"World Test inset (partial terrain; not full BSL): ")+testCounts:
            "World Test waiting: "+(candidateError.empty()?std::string("enter Overworld and load fresh chunks"):candidateError)+
            "; vanilla preserved; "+testCounts);
        return;
    }
    if(candidateGraph&&action==0){
        consumeDepth.rendered=candidateOk;
        requestedActive=false;
        statusMessage(false,candidateOk?"Java terrain graph executed privately; full world/phase provider still required":
            "Terrain graph waiting: "+candidateError+"; vanilla preserved");
        return;
    }
    if(!selectedSource.empty()&&selectedSource.front().directTerrainColor){
        // Geometry shader output is display-ready by explicit pack contract.
        // No final/composite pass runs over the native HUD at EGL swap.
        bool ok=action==0&&directBatches>0;
        requestedActive=ok;
        {
            std::lock_guard lock(mu);
            renderMetrics.width=width;renderMetrics.height=height;
            if(ok)++renderMetrics.presentedFrames;else ++renderMetrics.waitingFrames;
        }
        if(ok){
            frameCounter=(frameCounter+1)%720720;
            statusMessage(true,"Direct Java terrain color: "+selectedLabel+
                (directRejected?" (partial submissions)":" (terrain-only; no deferred or shadows)"));
        }else statusMessage(false,"Waiting for compatible direct Java terrain draws; vanilla preserved");
        return;
    }
    if(!selectedSource.empty()&&selectedSource.front().nativeTerrainPhase){
        consumeDepth.rendered=nativeTerrainRendered;
        if(!nativeTerrainRendered){
            std::lock_guard lock(mu);++renderMetrics.waitingFrames;
            if(!failed){
                lastStatus="Waiting for verified native terrain phase provider; vanilla preserved";
                shaderdiagnostics::record("Runtime waiting/error",lastStatus);
            }
            failed=true;
        }
        return;
    }
    if(!selectedSource.empty()){
        std::string error;
        if(!beginJavaFrame(width,height,error)){
            statusMessage(false,error+"; vanilla preserved");return;
        }
    }
    refreshCustomUniforms();
    if(!selectedSource.empty()&&!packResourcesReady){
        std::string error;
        if(!preparePackResources(error)){
            selectedSource.clear();waitingForResources=false;wantsNativeCapture=false;
            statusMessage(false,"Java pack resource initialization failed: "+error);
            return;
        }
    }
    if(waitingForResources&&!selectedSource.empty()){
        auto signature=resourceSignature();
        if(!attemptedResources||signature!=lastResourceSignature){
            attemptedResources=true;lastResourceSignature=std::move(signature);
            SavedState saved;
            discardGpu();
            std::string error;
            bool ok=compilePipeline(selectedSource,error);
            saved.restore();
            if(!ok){
                discardGpu();
                bool transient=error.find("Missing real input ")!=std::string::npos&&
                    error.find("(unsupported type)")==std::string::npos&&
                    error.find("(uniform block unsupported)")==std::string::npos&&
                    error.find("(world uniform type mismatch)")==std::string::npos;
                if(transient){
                    statusMessage(false,"Waiting for verified world resources: "+error);
                }else{
                    discardGeometry();discardPackResources();
                    selectedSource.clear();waitingForResources=false;wantsNativeCapture=false;
                    statusMessage(false,"Java pipeline rejected: "+error);
                }
                return;
            }
            waitingForResources=false;
            activeLabel=selectedLabel;
            requestedActive=true;
            renderedFrame=false;
            statusMessage(true,"Compiled Java composite graph; awaiting rendered frame");
        }
    }
    if(requestedActive.load()&&!pipeline.empty()){
        if(hasDeferred()&&!deferredReady){
            {std::lock_guard lock(mu);++renderMetrics.waitingFrames;}
            renderedFrame=false;
            statusMessage(false,"Waiting for verified opaque deferred phase; vanilla preserved");
            return;
        }
        SavedState saved;
        std::string error;
        auto started=std::chrono::steady_clock::now();
        bool ok=renderPipeline(width,height,error);
        auto elapsed=std::chrono::duration<float,std::milli>(
            std::chrono::steady_clock::now()-started).count();
        {
            std::lock_guard lock(mu);
            renderMetrics.width=width;renderMetrics.height=height;
            if(ok){
                ++renderMetrics.presentedFrames;
                renderMetrics.lastCpuMs=elapsed;
                if(renderMetrics.presentedFrames==1)renderMetrics.averageCpuMs=elapsed;
                else renderMetrics.averageCpuMs=
                    renderMetrics.averageCpuMs*0.9f+elapsed*0.1f;
            }else ++renderMetrics.failedFrames;
        }
        consumeDepth.rendered=ok;
        saved.restore();
        if(!ok){
            bool staged=hasDeferred();
            bool transient=error.rfind("Missing current-frame ",0)==0||
                error.rfind("Missing or mismatched current-frame ",0)==0||
                error.rfind("Missing or mismatched native scene ",0)==0;
            if(transient&&staged&&!selectedSource.empty()){
                // Keep linked programs ready for the next opaque phase.
                // Discard potentially partially written textures/history.
                for(auto& pair:textures){glDeleteTextures(2,pair.data());pair={};}
                if(outputTex){glDeleteTextures(1,&outputTex);outputTex=0;}
                textureWidth=textureHeight=0;colorTargetBytes=0;
                front={};mipValid={};frameCounter=0;renderedFrame=false;
                statusMessage(false,"Waiting for verified world resources: "+error+"; vanilla restored");
            }else if(transient&&!selectedSource.empty()){
                discardGpu();
                waitingForResources=true;attemptedResources=true;
                lastResourceSignature=resourceSignature();
                // A staged graph compiles before its live input set is complete.
                // Rebuild it on the next swap even when that set is unchanged,
                // so the next opaque callback can run instead of deadlocking.
                if(std::any_of(selectedSource.begin(),selectedSource.end(),[](auto const& p){return p.deferred;}))
                    attemptedResources=false;
                statusMessage(false,"Waiting for verified world resources: "+error+"; vanilla restored");
            }else{
                discardGpu();discardGeometry();discardPackResources();
                selectedSource.clear();waitingForResources=false;wantsNativeCapture=false;
                statusMessage(false,error+"; vanilla restored");
            }
        }else if(!renderedFrame){
            renderedFrame=true;
            statusMessage(true,(worldSceneRendered?std::string("Java mapped world rendered: "):
                         sceneNeeded[0]?std::string("Native supplied color composite rendered: "):
                         std::string("Fullscreen postprocess rendered (no Java terrain/shadows): "))+
                         activeLabel+" ("+std::to_string(pipeline.size())+" passes)");
        }
    }
}
void stop(){requestDisable();}
} // namespace modmenu::android::shaderworld

namespace modmenu::android::shaderworld {
namespace {
thread_local std::string providerError;
template<class F> int providerCall(F&& f){
    providerError.clear();
    try{return f()?1:0;}catch(...){providerError="Native provider allocation or runtime exception";return 0;}
}
bool providerReject(char const* error){providerError=error;return false;}
bool providerString(char const* in,std::size_t max,std::string& out){
    if(!in)return false;
    std::size_t n=0;while(n<=max&&in[n])++n;
    if(!n||n>max)return false;
    out.assign(in,n);return true;
}
bool providerUniforms(OptLeviUniformV1 const* in,unsigned count,std::vector<WorldUniform>& out){
    if(count>128||(count&&!in))return false;
    for(unsigned i=0;i<count;++i){
        WorldUniform v;
        if(!providerString(in[i].name,127,v.name)||!uniformComponents(in[i].gl_type))return false;
        v.glType=in[i].gl_type;
        std::copy_n(in[i].floats,16,v.floats.begin());
        std::copy_n(in[i].ints,4,v.ints.begin());out.push_back(std::move(v));
    }
    return true;
}
int abiBegin(int32_t width,int32_t height,float const* fog,uint64_t* token){
    return providerCall([&]{
        if(!fog||!token)return providerReject("Missing frame output or fog");
        std::array<float,4> color{};std::copy_n(fog,4,color.begin());
        return beginNativeWorldFrame(width,height,color,*token,providerError);
    });
}
int abiCamera(double const* eye,float const* view,float const* projection){
    return providerCall([&]{
        if(nativeFrame.async&&nativeFrame.async->inputs)return providerReject("Sealed async camera is authoritative");
        if(!eye||!view||!projection)return providerReject("Missing camera input");
        shaderbridge::camera::Vec e{};shaderbridge::camera::Matrix v{},p{};
        std::copy_n(eye,3,e.begin());std::copy_n(view,16,v.begin());std::copy_n(projection,16,p.begin());
        return publishJavaCamera(e,v,p,providerError);
    });
}
int abiUniforms(OptLeviUniformV1 const* input,uint32_t count){
    return providerCall([&]{
        std::vector<WorldUniform> values;
        if(nativeFrame.async&&nativeFrame.async->inputs)return providerReject("Sealed async world inputs are authoritative");
        if(!providerUniforms(input,count,values))return providerReject("Invalid provider uniforms");
        return publishWorldUniforms(values,providerError);
    });
}
int abiSubmit(uint64_t token,uint32_t phase,OptLeviPackedDrawV1 const* in){
    int ok=providerCall([&]{
        if(!in||in->struct_size!=sizeof(OptLeviPackedDrawV1)||phase>4||
           in->face_count>16384||(in->face_count&&!in->faces)||
           in->sampler_count>16||(in->sampler_count&&!in->samplers)||
           in->has_chunk_origin>1||in->index_offset>UINTPTR_MAX)
            return providerReject("Invalid packed provider ABI payload");
        // Bound aggregate metadata size, not only face count.
        std::size_t metadataBytes=0;
        std::vector<TerrainFaceMetadata> faces;faces.reserve(in->face_count);
        for(unsigned i=0;i<in->face_count;++i){
            auto const& src=in->faces[i];TerrainFaceMetadata f;
            if(!providerString(src.block,256,f.canonicalName)||src.property_count>32||
               (src.property_count&&!src.properties))return providerReject("Invalid provider face metadata");
            metadataBytes+=f.canonicalName.size();
            std::copy_n(src.center,3,f.center.begin());
            for(unsigned j=0;j<src.property_count;++j){
                std::string name,value;
                if(!providerString(src.properties[j].name,127,name)||
                   !providerString(src.properties[j].value,127,value)||
                   std::any_of(f.states.begin(),f.states.end(),[&](auto const& x){return x.first==name;}))
                    return providerReject("Invalid or duplicate block property");
                metadataBytes+=name.size()+value.size();f.states.emplace_back(std::move(name),std::move(value));
            }
            if(metadataBytes>4*1024*1024)return providerReject("Provider metadata budget exceeded");
            faces.push_back(std::move(f));
        }
        std::vector<NativeSamplerMapping> mappings;
        for(unsigned i=0;i<in->sampler_count;++i){
            NativeSamplerMapping m;
            if(!providerString(in->samplers[i].native_name,127,m.nativeName)||
               !providerString(in->samplers[i].java_name,127,m.javaName))
                return providerReject("Invalid provider sampler mapping");
            mappings.push_back(std::move(m));
        }
        PackedTerrainSource source;
        source.position=in->position;source.color=in->color;source.uv=in->uv;source.light=in->light;
        source.lightComponent=in->light_component;source.indexType=in->index_type;
        source.indexOffset=std::uintptr_t(in->index_offset);source.baseVertex=in->base_vertex;
        std::copy_n(in->scale,3,source.scale.begin());std::copy_n(in->translation,3,source.translation.begin());
        GeometryDraw prototype;
        if(!providerString(in->java_program,64,prototype.program)||
           !providerUniforms(in->uniforms,in->uniform_count,prototype.uniforms))
            return providerReject("Invalid provider program or uniforms");
        prototype.useFrameCamera=true;
        std::copy_n(in->terrain_offset,3,prototype.terrainOffset.begin());
        if(in->has_chunk_origin){
            shaderbridge::camera::Vec origin{};std::copy_n(in->chunk_origin,3,origin.begin());
            prototype.chunkWorldOrigin=origin;
        }
        return submitBoundPackedTerrainBatch(token,NativeWorldPhase(phase),in->native_program,
            in->index_count,source,in->batch_key,in->revision,faces,mappings,prototype,providerError);
    });
    if(!ok)abortNativeWorldFrame(token);
    return ok;
}
int abiMapped(uint64_t token,uint32_t phase,OptLeviMappedDrawV1 const* in){
    int ok=providerCall([&]{
        if(!in||in->struct_size!=sizeof(OptLeviMappedDrawV1)||phase>4||
           !in->vao||!glIsVertexArray(in->vao)||in->first<0||in->count<=0||
           in->count%3||in->instances<=0||in->instances>65536||
           in->index_offset>UINTPTR_MAX||
           (in->index_type&&in->index_type!=GL_UNSIGNED_SHORT&&in->index_type!=GL_UNSIGNED_INT)||
           in->sampler_count>16||(in->sampler_count&&!in->samplers))
            return providerReject("Invalid mapped provider draw");
        WorldBatch batch;
        auto& draw=batch.geometry;
        if(!providerString(in->java_program,64,draw.program)||
           !providerUniforms(in->uniforms,in->uniform_count,draw.uniforms))
            return providerReject("Invalid mapped provider program or uniforms");
        draw.vao=in->vao;draw.first=in->first;draw.count=in->count;draw.instances=in->instances;
        draw.indexType=in->index_type;draw.indexOffset=std::uintptr_t(in->index_offset);
        draw.useFrameCamera=true;
        std::copy_n(in->terrain_offset,3,draw.terrainOffset.begin());
        std::vector<NativeSamplerMapping> mappings;
        for(unsigned i=0;i<in->sampler_count;++i){
            NativeSamplerMapping m;
            if(!providerString(in->samplers[i].native_name,127,m.nativeName)||
               !providerString(in->samplers[i].java_name,127,m.javaName))
                return providerReject("Invalid mapped provider sampler");
            mappings.push_back(std::move(m));
        }
        if(!mappings.empty()&&!captureGeometryTextures(in->native_program,mappings,draw,providerError))return false;
        if(phase>=2&&!captureNativeRasterState(batch,providerError))return false;
        return submitNativeWorldBatch(token,NativeWorldPhase(phase),batch,providerError);
    });
    if(!ok)abortNativeWorldFrame(token);
    return ok;
}
int abiSurface(uint64_t token,uint32_t phase,OptLeviSurfaceDrawV1 const* in){
    int ok=providerCall([&]{
        OwnedGpuScope owned;
        if(!in||in->struct_size!=sizeof(OptLeviSurfaceDrawV1)||phase>4||
           !nativeFrameMatches(token)||nativeFrame.failed||nativeFrame.finished||!phaseOpen(phase)||
           in->sampler_count>16||(in->sampler_count&&!in->samplers))
            return providerReject("Invalid native surface transaction");
        WorldBatch batch;
        auto& draw=batch.geometry;
        if(!providerString(in->java_program,64,draw.program)||
           !providerUniforms(in->uniforms,in->uniform_count,draw.uniforms))
            return providerReject("Invalid native surface program or uniforms");
        GeometryHandle geometry;
        if(!acquireGeometryProgram(draw.program,geometry,providerError))return false;
        if(geometry.shadow!=(phase<2))return providerReject("Surface program/phase mismatch");
        if(phase==3&&in->use_frame_camera)
            return providerReject("Hand surface requires verified hand projection");
        unsigned required=1;
        for(auto const& attribute:geometry.attributes){
            if(attribute.second>=9)return providerReject("Unsupported native surface vertex ABI");
            required|=1u<<attribute.second;
        }
        std::vector<mesh::JavaVertex> vertices;
        std::vector<std::uint32_t> indices;
        if(!surface::map(*in,required,vertices,indices,providerError))return false;
        std::vector<NativeSamplerMapping> mappings;
        for(unsigned i=0;i<in->sampler_count;++i){
            NativeSamplerMapping m;
            if(!providerString(in->samplers[i].native_name,127,m.nativeName)||
               !providerString(in->samplers[i].java_name,127,m.javaName))
                return providerReject("Invalid native surface sampler mapping");
            mappings.push_back(std::move(m));
        }
        if(!mappings.empty()&&!captureGeometryTextures(in->native_program,mappings,draw,providerError))return false;
        if(phase>=2&&!captureNativeRasterState(batch,providerError,true))return false;
        const auto bytes=std::uint64_t(vertices.size())*sizeof(mesh::JavaVertex)+indices.size()*sizeof(std::uint32_t);
        if(nativeFrame.ownedSurfaces.size()>=2048||nativeFrame.surfaceBytes+bytes>8ull*1024*1024)
            return providerReject("Native surface frame budget exceeded");
        nativeFrame.ownedSurfaces.emplace_back();
        auto& m=nativeFrame.ownedSurfaces.back();
        if(!uploadMappedTerrainMesh(vertices,indices,GL_STREAM_DRAW,in->attributes,m,providerError)){
            nativeFrame.ownedSurfaces.pop_back();return false;
        }
        nativeFrame.surfaceBytes+=m.bytes;terrainMeshBytes+=m.bytes;
        draw.vao=m.vao;draw.count=m.count;draw.indexType=GL_UNSIGNED_INT;
        draw.useFrameCamera=in->use_frame_camera!=0;
        return submitNativeWorldBatch(token,NativeWorldPhase(phase),batch,providerError);
    });
    if(!ok)abortNativeWorldFrame(token);
    return ok;
}
// Read the actual reflected mat4 bone array element-by-element. A
// successful glGetUniformLocation alone is not sufficient ABI evidence.
bool boundBones(GLuint program,std::vector<float>& bones){
    GLint count=0;glGetProgramiv(program,GL_ACTIVE_UNIFORMS,&count);
    if(count<0||count>512)return false;
    for(GLint i=0;i<count;++i){
        GLchar name[128]{};GLsizei len=0;GLint size=0;GLenum type=0;
        glGetActiveUniform(program,GLuint(i),sizeof(name),&len,&size,&type,name);
        if(std::string_view(name)!="Bones[0]"&&std::string_view(name)!="Bones")continue;
        if(type!=GL_FLOAT_MAT4||size<1||size>8)return false;
        bones.resize(std::size_t(size)*16);
        for(GLint k=0;k<size;++k){
            auto element="Bones["+std::to_string(k)+"]";
            auto loc=glGetUniformLocation(program,element.c_str());
            if(loc<0)return false;
            glGetUniformfv(program,loc,bones.data()+16*k);
        }
        return surface::finite(bones.data(),unsigned(bones.size()));
    }
    return false;
}
int abiBoundSurface(uint64_t token,uint32_t phase,OptLeviBoundSurfaceV1 const* in){
    int ok=providerCall([&]{
        OwnedGpuScope owned;
        if(!in||in->struct_size!=sizeof(OptLeviBoundSurfaceV1)||phase>4||
           !nativeFrameMatches(token)||nativeFrame.failed||nativeFrame.finished||!phaseOpen(phase)||
           in->instances<1||in->instances>64||in->transform>OPTLEVI_BOUND_INSTANCE_ROWS_BONES||
           in->index_offset>UINTPTR_MAX||in->use_frame_camera>1||in->packed_uv>1||
           (in->transform<OPTLEVI_BOUND_INSTANCE_COLUMNS&&in->instances!=1))
            return providerReject("Invalid bound native surface transaction");
        // Caller supplies the verified semantic phase/program. Recognition
        // reads real streams without inferring that semantic from GL names.
        using Family=shaderbridge::materialcontract::Family;
        shaderbridge::livemesh::Mesh mesh;
        const bool skinned=in->transform==OPTLEVI_BOUND_BONES||in->transform==OPTLEVI_BOUND_INSTANCE_ROWS_BONES;
        const bool rows=in->transform>=OPTLEVI_BOUND_INSTANCE_ROWS;
        if(!recognizeNativeMesh(in->native_program,skinned?Family::Actor:Family::HandCandidate,
            GL_TRIANGLES,in->count,in->first,in->instances,in->index_type,std::uintptr_t(in->index_offset),
            in->base_vertex,mesh,providerError))return false;
        if(mesh.vertexCount()*mesh.instances>65536||mesh.indices.size()*mesh.instances>196608)
            return providerReject("Expanded instance geometry exceeds frame budget");
        shaderbridge::camera::Matrix model{};
        if((in->transform<OPTLEVI_BOUND_INSTANCE_COLUMNS||(rows&&(in->attributes&OPTLEVI_SURFACE_NORMAL)))&&
           !readNativeMatrix(in->native_program,"u_model[0]",model)&&
           !readNativeMatrix(in->native_program,"u_model",model))
            return providerReject("Missing native surface model matrix");
        std::vector<float> bones;
        if(skinned&&!boundBones(in->native_program,bones))
            return providerReject("Missing reflected native bone matrices");
        const auto normalModel=model;
        if(rows&&(in->attributes&(OPTLEVI_SURFACE_TANGENT|OPTLEVI_SURFACE_MID_BLOCK)))
            return providerReject("Three-row native tangent/mid-block semantics require an explicit mapped surface");
        for(unsigned i=0;i<mesh.instances;++i){
            if(in->transform==OPTLEVI_BOUND_INSTANCE_COLUMNS&&!surface::instanceMatrix(mesh,i,model))
                return providerReject("Missing verified four-column native instance matrix");
            std::vector<OptLeviSurfaceVertexV1> vertices;
            std::vector<std::uint32_t> indices;
            if(!surface::fromLive(mesh,*in,i,vertices,indices,providerError))return false;
            // Compiled actor/hand three-row variants transform positions
            // via the instance matrix, but normals via model or model*bone.
            // Bake both independently and submit an identity local transform.
            if(rows){
                if(!surface::instanceRows(mesh,i,model))
                    return providerReject("Missing native three-row instance matrix");
                for(auto& v:vertices){
                    auto p=surface::transform(model,v.position,1);
                    std::copy(p.begin(),p.end(),v.position);
                    if(in->attributes&OPTLEVI_SURFACE_NORMAL){
                        auto nModel=normalModel;
                        if(skinned){
                            if(v.bone_index>=bones.size()/16)return providerReject("Native instance bone index out of range");
                            shaderbridge::camera::Matrix bone{};
                            std::copy_n(bones.data()+16*v.bone_index,16,bone.begin());
                            if(!surface::affine(bone))return providerReject("Invalid native bone matrix");
                            nModel=shaderbridge::camera::multiply(normalModel,bone);
                        }
                        // Match the actual compiled shader's forward normal transform.
                        auto n=surface::transform(nModel,v.normal,0);
                        if(!mesh::unit(n))return providerReject("Invalid native instance normal");
                        std::copy(n.begin(),n.end(),v.normal);
                    }
                    v.bone_index=0;
                }
                model={};model[0]=model[5]=model[10]=model[15]=1;
            }
            OptLeviSurfaceDrawV1 draw{};
            draw.struct_size=sizeof(draw);draw.attributes=in->attributes;
            draw.java_program=in->java_program;draw.use_frame_camera=in->use_frame_camera;
            draw.vertices=vertices.data();draw.vertex_count=uint32_t(vertices.size());
            draw.indices=indices.data();draw.index_count=uint32_t(indices.size());
            std::copy(model.begin(),model.end(),draw.model);
            draw.bones=rows||bones.empty()?nullptr:bones.data();draw.bone_count=rows?0:uint32_t(bones.size()/16);
            draw.native_program=in->native_program;draw.samplers=in->samplers;draw.sampler_count=in->sampler_count;
            draw.uniforms=in->uniforms;draw.uniform_count=in->uniform_count;
            // UVs have already been decoded and transformed by fromLive.
            if(!abiSurface(token,phase,&draw))return false;
        }
        return true;
    });
    if(!ok)abortNativeWorldFrame(token);
    return ok;
}
int asyncBegin(const uint32_t* counts,uint64_t* ticket){
    return providerCall([&]{
        if(!counts||!ticket||!captureRequested())return providerReject("Async producer unavailable");
        std::array<unsigned,5> expected{};std::copy_n(counts,5,expected.begin());
        return asynccommands::mailbox.begin(shaderbridge::nativematerial::registry.activeGeneration(),expected,*ticket)||
            providerReject("Invalid async frame manifest or queue full");
    });
}
int asyncRecord(uint64_t ticket,OptLeviAsyncCommandV1 const* command){
    return providerCall([&]{return (command&&captureRequested()&&asynccommands::mailbox.record(ticket,*command))||
        providerReject("Invalid, duplicate or excessive async command");});
}
int asyncSetInputs(uint64_t ticket,OptLeviAsyncFrameInputsV1 const* in){
    return providerCall([&]{
        if(!captureRequested()||!in||in->struct_size!=sizeof(*in))
            return providerReject("Missing asynchronous frame inputs");
        std::vector<WorldUniform> values;
        if(!providerUniforms(in->uniforms,in->uniform_count,values))
            return providerReject("Invalid asynchronous world uniforms");
        for(auto const& u:values){
            for(char c:u.name)if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||
                                  (c>='0'&&c<='9')||c=='_'))return providerReject("Invalid asynchronous uniform name");
            if(!integerUniform(u.glType))for(int i=0;i<uniformComponents(u.glType);++i)
                if(!std::isfinite(u.floats[i]))return providerReject("Nonfinite asynchronous uniform");
        }
        return asynccommands::mailbox.setInputs(ticket,*in)||providerReject("Invalid or already sealed asynchronous frame inputs");
    });
}
int asyncClose(uint64_t ticket){return providerCall([&]{return asynccommands::mailbox.close(ticket)||
    providerReject("Incomplete async producer manifest");});}
int asyncCancel(uint64_t ticket){return providerCall([&]{return asynccommands::mailbox.cancel(ticket)||
    providerReject("Unknown pending async frame");});}
int asyncAttach(uint64_t ticket,int32_t width,int32_t height,const float* fog,uint64_t* token){
    return providerCall([&]{
        if(!fog||!token)return providerReject("Missing async frame inputs");
        auto frame=asynccommands::mailbox.take(ticket,shaderbridge::nativematerial::registry.activeGeneration());
        if(!frame)return providerReject("Async manifest incomplete, busy or stale");
        std::array<float,4> color{};std::copy_n(fog,4,color.begin());
        std::uint64_t attached=0;
        *token=0;
        if(!beginNativeWorldFrame(width,height,color,attached,providerError))return false;
        if(frame->world!=nativeFrame.world){
            invalidateNativeFrame();return providerReject("World changed during async attach");
        }
        if(frame->inputs){
            auto const& inputs=*frame->inputs;
            std::vector<WorldUniform> values;
            for(auto const& u:inputs.uniforms){
                WorldUniform v;v.name=u.name;v.glType=u.value.gl_type;
                std::copy_n(u.value.floats,16,v.floats.begin());
                std::copy_n(u.value.ints,4,v.ints.begin());values.push_back(std::move(v));
            }
            // The sealed snapshot is authoritative: do not mix inputs from
            // unrelated same-swap observations or a previous world.
            depthFrame.uniforms.clear();depthFrame.javaCamera.reset();
            depthFrame.nativeBiomeSymbol.clear();deriveCamera();refreshCustomUniforms();
            // The frame's declared fog clear is also a real world input;
            // it must agree with the fog used to clear the G-buffer.
            if(!named(values,"fogColor")){
                WorldUniform fogUniform;fogUniform.name="fogColor";fogUniform.glType=GL_FLOAT_VEC3;
                std::copy_n(color.begin(),3,fogUniform.floats.begin());values.push_back(fogUniform);
            }
            if(!publishWorldUniforms(values,providerError)||
               !publishJavaCamera(inputs.eye,inputs.view,inputs.projection,providerError)||
               !publishNativeBiome(inputs.biome,providerError)||!nativeFrameWorldCurrent()){
                depthFrame.uniforms.clear();depthFrame.javaCamera.reset();
                depthFrame.nativeBiomeSymbol.clear();deriveCamera();refreshCustomUniforms();
                invalidateNativeFrame();
                if(providerError.empty())providerError="World changed during async input publication";
                return false;
            }
        }
        nativeFrame.async=std::move(frame);*token=attached;return true;
    });
}
template<class Submit>
int asyncSubmit(uint64_t token,uint64_t id,uint64_t revision,unsigned kind,const char* program,Submit&& submit){
    int ok=providerCall([&]{
        if(!nativeFrameMatches(token)||nativeFrame.failed||nativeFrame.finished||!nativeFrame.async||nativeFrame.activeCommand||nativeFrame.armed||
           nativeFrame.async->world!=shaderbridge::nativematerial::registry.activeGeneration())
            return providerReject("Async frame expired or world changed");
        std::string name;
        const bool owned=kind==OPTLEVI_ASYNC_BOUND_SURFACE||kind==OPTLEVI_ASYNC_BOUND_PACKED;
        if(!owned&&!providerString(program,64,name))return providerReject("Missing async program identity");
        auto* command=nativeFrame.async->claim(id,revision,kind,owned?nullptr:&name);
        if(!command)return providerReject("Unmatched async command identity/revision");
        auto phase=command->phase;auto first=phaseSize(phase);
        nativeFrame.activeCommand=command;
        bool result=submit(*command);
        nativeFrame.activeCommand=nullptr;
        if(!result)return false;
        auto end=phaseSize(phase);
        if(end<=first)return providerReject("Async command produced no geometry");
        nativeFrame.asyncSpans.push_back({phase,command->sequence,first,end-first});
        return true;
    });
    if(!ok)abortNativeWorldFrame(token);
    return ok;
}
int asyncBound(uint64_t token,uint64_t id,uint64_t revision,OptLeviAsyncDrawV1 const* in){
    return asyncSubmit(token,id,revision,OPTLEVI_ASYNC_BOUND_SURFACE,nullptr,[&](asynccommands::Command const& c){
        if(!in||in->struct_size!=sizeof(*in)||!c.bound)return providerReject("Invalid async bound draw");
        std::vector<OptLeviSamplerV1> samplers;std::vector<OptLeviUniformV1> uniforms;
        auto draw=c.bound->bind(c.program,*in,samplers,uniforms);
        return abiBoundSurface(token,c.phase,&draw)!=0;
    });
}
int asyncPacked(uint64_t token,uint64_t id,uint64_t revision,OptLeviPackedDrawV1 const* in){
    return asyncSubmit(token,id,revision,OPTLEVI_ASYNC_PACKED,in?in->java_program:nullptr,[&](auto const& c){
        if(!in||in->revision!=c.revision)return providerReject("Packed payload revision differs from async command");
        return abiSubmit(token,c.phase,in)!=0;
    });
}
int asyncMapped(uint64_t token,uint64_t id,uint64_t revision,OptLeviMappedDrawV1 const* in){
    return asyncSubmit(token,id,revision,OPTLEVI_ASYNC_MAPPED,in?in->java_program:nullptr,[&](auto const& c){
        return abiMapped(token,c.phase,in)!=0;
    });
}
int asyncSurface(uint64_t token,uint64_t id,uint64_t revision,OptLeviSurfaceDrawV1 const* in){
    return asyncSubmit(token,id,revision,OPTLEVI_ASYNC_SURFACE,in?in->java_program:nullptr,[&](auto const& c){
        return abiSurface(token,c.phase,in)!=0;
    });
}
int asyncBoundPacked(uint64_t token,uint64_t id,uint64_t revision,OptLeviAsyncDrawV1 const* in){
    return asyncSubmit(token,id,revision,OPTLEVI_ASYNC_BOUND_PACKED,nullptr,[&](asynccommands::Command const& c){
        if(!in||in->struct_size!=sizeof(*in)||!c.packed||!in->native_program||!in->index_type||
           in->instances!=1||in->count<=0||in->count%6)return providerReject("Invalid native packed command");
        std::vector<OptLeviFaceV1> faces;std::vector<std::vector<OptLeviPropertyV1>> properties;
        std::vector<OptLeviSamplerV1> samplers;std::vector<OptLeviUniformV1> uniforms;
        auto draw=c.packed->bind(c.program,*in,faces,properties,samplers,uniforms);
        auto attrib=[&](char const* name,uint32_t& out){
            auto loc=glGetAttribLocation(in->native_program,name);
            if(loc<0)return false;out=uint32_t(loc);return true;
        };
        if(!attrib("a_position",draw.position)||!attrib("a_color0",draw.color)||
           !attrib("a_texcoord0",draw.uv)||!attrib("a_texcoord1",draw.light))
            return providerReject("Native packed command attributes unavailable");
        return abiSubmit(token,c.phase,&draw)!=0;
    });
}
int asyncArm(uint64_t token,uint64_t id,uint64_t revision,OptLeviAsyncDrawV1 const* expected){
    int ok=providerCall([&]{
        if(!expected||expected->struct_size!=sizeof(*expected)||!expected->native_program||
           expected->count<=0||expected->count%3||expected->instances<1||expected->first<0||
           expected->index_offset>UINTPTR_MAX||!nativeFrameMatches(token)||nativeFrame.failed||
           nativeFrame.finished||!nativeFrame.async||nativeFrame.armed||nativeFrame.activeCommand)
            return providerReject("Invalid native executor arm");
        auto it=nativeFrame.async->commands.find(id);
        if(it==nativeFrame.async->commands.end()||it->second.consumed||it->second.revision!=revision||
           (it->second.kind!=OPTLEVI_ASYNC_BOUND_SURFACE&&it->second.kind!=OPTLEVI_ASYNC_BOUND_PACKED))
            return providerReject("Native executor command identity unavailable");
        nativeFrame.armed=NativeFrameTransaction::Armed{id,revision,*expected};return true;
    });
    if(!ok)abortNativeWorldFrame(token);
    return ok;
}
int asyncCancelDraw(uint64_t token){
    return providerCall([&]{return (nativeFrameMatches(token)&&nativeFrame.armed&&abortNativeWorldFrame(token))||
        providerReject("No armed native command to cancel");});
}
int asyncFinish(uint64_t token,uint32_t fbo){
    int ok=providerCall([&]{
        if(!nativeFrameMatches(token)||nativeFrame.failed||nativeFrame.finished||!nativeFrame.async||
           nativeFrame.activeCommand||nativeFrame.armed||!nativeFrame.async->complete()||
           nativeFrame.async->world!=shaderbridge::nativematerial::registry.activeGeneration())
            return providerReject("Incomplete or stale async world frame");
        auto& s=nativeFrame.scene;
        if(!reorderAsyncPhase(0,s.shadowOpaque)||!reorderAsyncPhase(1,s.shadowTranslucent)||
           !reorderAsyncPhase(2,s.opaque)||!reorderAsyncPhase(3,s.hand)||!reorderAsyncPhase(4,s.translucent))
            return providerReject("Async phase order verification failed");
        nativeFrame.async.reset();nativeFrame.asyncSpans.clear();nativeFrame.nextPhase=5;
        return finishNativeWorldFrame(token,fbo,providerError);
    });
    if(!ok)abortNativeWorldFrame(token);
    return ok;
}
int abiSeal(uint64_t token,uint32_t phase){
    return providerCall([&]{
        return sealNativeWorldPhase(token,NativeWorldPhase(phase),providerError);
    });
}
int abiFinish(uint64_t token,uint32_t fbo){
    int ok=providerCall([&]{return finishNativeWorldFrame(token,fbo,providerError);});
    if(!ok)abortNativeWorldFrame(token);
    return ok;
}
int abiAbort(uint64_t token){return providerCall([&]{return abortNativeWorldFrame(token)||providerReject("No active provider frame");});}
int abiRelease(uint64_t key,uint64_t revision){
    return providerCall([&]{
        if(eglGetCurrentContext()==EGL_NO_CONTEXT||eglGetCurrentContext()!=context||
           eglGetCurrentSurface(EGL_DRAW)!=pipelineSurface)return providerReject("Invalid release context");
        if(nativeFrame.token&&!nativeFrame.finished&&!nativeFrame.failed)return providerReject("Cannot release a batch during an active native frame");
        auto it=std::find_if(terrainMeshes.begin(),terrainMeshes.end(),
            [&](auto const& m){return m.key==key&&m.revision==revision;});
        return (it!=terrainMeshes.end()&&releaseTerrainMesh(it->token))||providerReject("Unknown provider batch revision");
    });
}
char const* abiError(){return providerError.c_str();}
const OptLeviWorldApiV1 providerApi{1,sizeof(OptLeviWorldApiV1),abiBegin,abiCamera,abiUniforms,
    abiSubmit,abiMapped,abiSeal,abiFinish,abiAbort,abiRelease,abiError};
}
}
namespace modmenu::android::shaderworld {
bool consumeArmedNativeDraw(unsigned program,unsigned mode,int count,int first,int instances,
    unsigned indexType,std::uintptr_t offset,int baseVertex){
    if(!nativeFrame.armed||!nativeFrameMatches(nativeFrame.token))return false;
    auto armed=*nativeFrame.armed;nativeFrame.armed.reset();
    const auto& e=armed.expected;const auto token=nativeFrame.token;
    if(mode!=GL_TRIANGLES||program!=e.native_program||count!=e.count||first!=e.first||
       instances!=e.instances||indexType!=e.index_type||offset!=e.index_offset||baseVertex!=e.base_vertex){
        abortNativeWorldFrame(token);
        shaderdiagnostics::record("Native async command","Armed command did not match intercepted GLES draw; vanilla preserved");
        return true;
    }
    OptLeviAsyncDrawV1 actual{sizeof(actual),program,indexType,count,first,instances,baseVertex,offset};
    if(!nativeFrame.async){
        abortNativeWorldFrame(token);
        return true;
    }
    const auto command=nativeFrame.async->commands.find(armed.id);
    if(command==nativeFrame.async->commands.end()||command->second.consumed||
       command->second.revision!=armed.revision||
       nativeFrame.async->world!=shaderbridge::nativematerial::registry.activeGeneration()){
        abortNativeWorldFrame(token);
        shaderdiagnostics::record("Native async command","Armed command expired; vanilla preserved");
        return true;
    }
    const auto kind=command->second.kind;
    int ok=kind==OPTLEVI_ASYNC_BOUND_PACKED?asyncBoundPacked(token,armed.id,armed.revision,&actual):
        asyncBound(token,armed.id,armed.revision,&actual);
    if(!ok)shaderdiagnostics::record("Native async command",providerError+"; vanilla preserved");
    return true;
}
}
extern "C" int optlevi_async_arm_draw_v1(uint64_t token,uint64_t id,uint64_t rev,const OptLeviAsyncDrawV1* draw){return modmenu::android::shaderworld::asyncArm(token,id,rev,draw);}
extern "C" int optlevi_async_cancel_draw_v1(uint64_t token){return modmenu::android::shaderworld::asyncCancelDraw(token);}
extern "C" int optlevi_async_begin_v1(const uint32_t counts[5],uint64_t* ticket){return modmenu::android::shaderworld::asyncBegin(counts,ticket);}
extern "C" int optlevi_async_record_v1(uint64_t ticket,const OptLeviAsyncCommandV1* command){return modmenu::android::shaderworld::asyncRecord(ticket,command);}
extern "C" int optlevi_async_set_frame_inputs_v1(uint64_t ticket,const OptLeviAsyncFrameInputsV1* in){return modmenu::android::shaderworld::asyncSetInputs(ticket,in);}
extern "C" int optlevi_async_close_v1(uint64_t ticket){return modmenu::android::shaderworld::asyncClose(ticket);}
extern "C" int optlevi_async_cancel_v1(uint64_t ticket){return modmenu::android::shaderworld::asyncCancel(ticket);}
extern "C" int optlevi_async_attach_v1(uint64_t ticket,int32_t w,int32_t h,const float fog[4],uint64_t* token){return modmenu::android::shaderworld::asyncAttach(ticket,w,h,fog,token);}
extern "C" int optlevi_async_submit_bound_v1(uint64_t token,uint64_t id,uint64_t rev,const OptLeviAsyncDrawV1* draw){return modmenu::android::shaderworld::asyncBound(token,id,rev,draw);}
extern "C" int optlevi_async_submit_packed_v1(uint64_t token,uint64_t id,uint64_t rev,const OptLeviPackedDrawV1* draw){return modmenu::android::shaderworld::asyncPacked(token,id,rev,draw);}
extern "C" int optlevi_async_submit_mapped_v1(uint64_t token,uint64_t id,uint64_t rev,const OptLeviMappedDrawV1* draw){return modmenu::android::shaderworld::asyncMapped(token,id,rev,draw);}
extern "C" int optlevi_async_submit_surface_v1(uint64_t token,uint64_t id,uint64_t rev,const OptLeviSurfaceDrawV1* draw){return modmenu::android::shaderworld::asyncSurface(token,id,rev,draw);}
extern "C" int optlevi_async_finish_v1(uint64_t token,uint32_t fbo){return modmenu::android::shaderworld::asyncFinish(token,fbo);}
extern "C" int optlevi_submit_bound_surface_v1(uint64_t token,uint32_t phase,const OptLeviBoundSurfaceV1* draw){
    return modmenu::android::shaderworld::abiBoundSurface(token,phase,draw);
}
extern "C" int optlevi_submit_surface_v1(uint64_t token,uint32_t phase,const OptLeviSurfaceDrawV1* draw){
    return modmenu::android::shaderworld::abiSurface(token,phase,draw);
}
extern "C" const OptLeviWorldApiV1* optlevi_get_world_api_v1(void){
    return &modmenu::android::shaderworld::providerApi;
}
