#include "../src/engine/modules/deferred/Water.h"
#include "../src/engine/modules/deferred/Deferred.h"
#include "../src/engine/compiler/Program.h"
#include <EGL/egl.h>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <cstdlib>
using namespace optlevi::engine;
int main(){
    EGLDisplay d=eglGetDisplay(EGL_DEFAULT_DISPLAY);assert(eglInitialize(d,nullptr,nullptr));
    assert(eglBindAPI(EGL_OPENGL_ES_API));
    const EGLint cfg[]={EGL_SURFACE_TYPE,EGL_PBUFFER_BIT,EGL_RENDERABLE_TYPE,EGL_OPENGL_ES3_BIT,EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_ALPHA_SIZE,8,EGL_DEPTH_SIZE,24,EGL_NONE};
    EGLConfig c{};EGLint n=0;assert(eglChooseConfig(d,cfg,&c,1,&n)&&n);
    const EGLint size[]={EGL_WIDTH,64,EGL_HEIGHT,64,EGL_NONE},attrs[]={EGL_CONTEXT_CLIENT_VERSION,3,EGL_NONE};
    EGLSurface surface=eglCreatePbufferSurface(d,c,size);EGLContext ctx=eglCreateContext(d,c,EGL_NO_CONTEXT,attrs);
    assert(eglMakeCurrent(d,surface,surface,ctx));
    // Controlled RenderChunk-like shader. These uniforms and stream names
    // match the adapter, but the geometry is NOT a Minecraft device capture.
    std::string error;
    GLuint native=compiler::link(R"GLSL(#version 330 core
layout(location=0) in vec3 a_position;
layout(location=1) in vec4 a_color0;
layout(location=2) in vec2 a_texcoord0;
layout(location=3) in vec2 a_texcoord1;
uniform mat4 u_model[1],u_view,u_proj;
uniform vec4 SubPixelOffset,MeshContext,ViewPositionAndTime;
out vec4 tint;out vec2 uv,lightUV;
void main(){
    mat4 p=u_proj;p[2].xy+=vec2(SubPixelOffset.x,-SubPixelOffset.y);
    gl_Position=p*u_view*u_model[0]*vec4(a_position,1.0);
    tint=a_color0+(MeshContext+ViewPositionAndTime)*0.00001;
    uv=a_texcoord0;lightUV=a_texcoord1;
}
)GLSL",R"GLSL(#version 330 core
in vec4 tint;in vec2 uv,lightUV;
uniform sampler2D s_MatTexture,s_LightMapTexture;
layout(location=0) out vec4 color;
void main(){color=texture(s_MatTexture,uv)*texture(s_LightMapTexture,lightUV)*tint;}
)GLSL",error);
    if(!native){std::cerr<<error<<"\n";return 1;}
    struct V {float p[3];std::uint8_t c[4];float uv[2],light[2];};
    const V vertices[]={
        {{-.9f,-.8f,0},{90,130,220,150},{0,0},{0,0}},{{-.1f,-.8f,0},{90,130,220,150},{1,0},{0,0}},
        {{-.1f,.8f,0},{90,130,220,150},{1,1},{0,0}},{{-.9f,.8f,0},{90,130,220,150},{0,1},{0,0}},
        {{.1f,-.8f,0},{210,80,20,150},{0,0},{0,0}},{{.9f,-.8f,0},{210,80,20,150},{1,0},{0,0}},
        {{.9f,.8f,0},{210,80,20,150},{1,1},{0,0}},{{.1f,.8f,0},{210,80,20,150},{0,1},{0,0}}
    };
    const std::uint16_t indices[]={0,1,2,0,2,3,4,5,6,4,6,7};
    GLuint vao=0,vbo=0,ebo=0,tex[2]{};
    glGenVertexArrays(1,&vao);glBindVertexArray(vao);
    glGenBuffers(1,&vbo);glBindBuffer(GL_ARRAY_BUFFER,vbo);glBufferData(GL_ARRAY_BUFFER,sizeof(vertices),vertices,GL_STATIC_DRAW);
    glVertexAttribPointer(0,3,GL_FLOAT,GL_FALSE,sizeof(V),nullptr);
    glVertexAttribPointer(1,4,GL_UNSIGNED_BYTE,GL_TRUE,sizeof(V),reinterpret_cast<void*>(offsetof(V,c)));
    glVertexAttribPointer(2,2,GL_FLOAT,GL_FALSE,sizeof(V),reinterpret_cast<void*>(offsetof(V,uv)));
    glVertexAttribPointer(3,2,GL_FLOAT,GL_FALSE,sizeof(V),reinterpret_cast<void*>(offsetof(V,light)));
    for(unsigned i=0;i<4;++i)glEnableVertexAttribArray(i);
    glGenBuffers(1,&ebo);glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,ebo);glBufferData(GL_ELEMENT_ARRAY_BUFFER,sizeof(indices),indices,GL_STATIC_DRAW);
    glUseProgram(native);
    const float identity[]={1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
    for(auto name:{"u_model[0]","u_view","u_proj"})glUniformMatrix4fv(glGetUniformLocation(native,name),1,GL_FALSE,identity);
    for(auto name:{"SubPixelOffset","MeshContext","ViewPositionAndTime"})glUniform4f(glGetUniformLocation(native,name),0,0,0,0);
    glGenTextures(2,tex);
    const unsigned char white[]={255,255,255,255};
    for(unsigned i=0;i<2;++i){
        glActiveTexture(GL_TEXTURE0+i);glBindTexture(GL_TEXTURE_2D,tex[i]);
        glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,1,1,0,GL_RGBA,GL_UNSIGNED_BYTE,white);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    }
    glUniform1i(glGetUniformLocation(native,"s_MatTexture"),0);glUniform1i(glGetUniformLocation(native,"s_LightMapTexture"),1);
    glViewport(0,0,64,64);glEnable(GL_DEPTH_TEST);glDepthFunc(GL_LESS);
    glEnable(GL_BLEND);glBlendEquationSeparate(GL_FUNC_ADD,GL_FUNC_ADD);glBlendFuncSeparate(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA,GL_ONE,GL_ZERO);
    auto scene=[](){
        glDepthMask(GL_TRUE);glClearDepthf(1);glClearColor(.2f,.3f,.4f,1);glClear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);
        glDepthMask(GL_FALSE);glDrawElements(GL_TRIANGLES,12,GL_UNSIGNED_SHORT,nullptr);
    };
    auto read=[](){std::array<unsigned char,64*64*4> p{};glReadPixels(0,0,64,64,GL_RGBA,GL_UNSIGNED_BYTE,p.data());return p;};
    scene();auto original=read();
    deferred::Water water;GLuint coverage=0;
    if(!water.draw(native,12,GL_UNSIGNED_SHORT,nullptr,0.25f,error,&coverage)){std::cerr<<"Water draw 1: "<<error<<"\n";return 1;}
    auto first=read();assert(coverage);
    glFinish();GLuint covered=0;glGetQueryObjectuiv(coverage,GL_QUERY_RESULT,&covered);glDeleteQueries(1,&coverage);coverage=0;assert(covered);
    GLint bound=0,blendAlpha=0;GLboolean depthMask=1,mask[4]{};
    glGetIntegerv(GL_CURRENT_PROGRAM,&bound);glGetIntegerv(GL_BLEND_DST_ALPHA,&blendAlpha);
    glGetBooleanv(GL_DEPTH_WRITEMASK,&depthMask);glGetBooleanv(GL_COLOR_WRITEMASK,mask);
    assert(GLuint(bound)==native&&!depthMask&&mask[3]&&blendAlpha==GL_ZERO);
    scene();
    if(!water.draw(native,12,GL_UNSIGNED_SHORT,nullptr,1.15f,error)){std::cerr<<"Water draw 2: "<<error<<"\n";return 1;}
    auto second=read();
    unsigned effect=0,animation=0,controls=0;
    for(unsigned y=0;y<64;++y)for(unsigned x=0;x<64;++x){
        unsigned p=(y*64+x)*4;
        bool e=false,a=false;
        for(unsigned k=0;k<4;++k){e|=first[p+k]!=original[p+k];a|=first[p+k]!=second[p+k];}
        if(x<32){effect+=e;animation+=a;}else controls+=e||a;
    }
    std::cout<<"Deferred water candidate: changed="<<effect<<" animated="<<animation<<" non-water changes="<<controls<<"; real GPU samples="<<covered<<std::endl;
    assert(effect>100&&animation>100&&controls==0&&glGetError()==GL_NO_ERROR);
    // Split the same GPU geometry into 24 disjoint scissor batches.
    // The exact FrameGate used by Android must not depend on seeing an
    // opaque draw first or on the ordinal of a translucent draw.
    auto batched=[&](bool reverse){
        scene();
        deferred::FrameGate gate;gate.colorClear();
        assert(gate.waterOpen()&&!gate.terrain);
        std::array<GLuint,24> queries{};
        glEnable(GL_SCISSOR_TEST);
        for(int j=0;j<24;++j){
            int i=reverse?23-j:j;
            glScissor(0,8+2*i,64,2);
            assert(gate.waterOpen());
            if(!water.draw(native,12,GL_UNSIGNED_SHORT,nullptr,0.25f,error,&queries[i])){
                std::cerr<<"Batch "<<i<<": "<<error<<"\n";std::abort();
            }
        }
        gate.closeWater();assert(!gate.waterOpen());gate.colorClear();assert(!gate.waterOpen());
        glDisable(GL_SCISSOR_TEST);
        glFinish();
        unsigned hits=0;
        for(auto q:queries){assert(q);GLuint hit=0;glGetQueryObjectuiv(q,GL_QUERY_RESULT,&hit);hits+=bool(hit);glDeleteQueries(1,&q);}
        assert(hits==24);
        return read();
    };
    auto forward=batched(false),reverse=batched(true);
    assert(forward==reverse);
    unsigned changedRows=0;
    for(unsigned y=8;y<56;++y){
        bool changed=false;
        for(unsigned x=4;x<28;++x){
            auto p=(y*64+x)*4;
            for(unsigned k=0;k<3;++k)changed|=forward[p+k]!=original[p+k];
        }
        changedRows+=changed;
    }
    assert(changedRows==48);
    scene();assert(water.draw(native,12,GL_UNSIGNED_SHORT,nullptr,0.25f,error,nullptr,0.55f));auto low=read();
    scene();assert(water.draw(native,12,GL_UNSIGNED_SHORT,nullptr,0.25f,error,nullptr,1.35f));auto high=read();
    assert(low!=high&&glGetError()==GL_NO_ERROR);
    std::cout<<"Water batch regression: 24/24 forward and reverse coverage; identical output; 48/48 rows modified; intensity effective\n";
    water.release();glDeleteProgram(native);glDeleteTextures(2,tex);glDeleteBuffers(1,&vbo);glDeleteBuffers(1,&ebo);glDeleteVertexArrays(1,&vao);
    eglMakeCurrent(d,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);eglDestroyContext(d,ctx);eglDestroySurface(d,surface);eglTerminate(d);
}
