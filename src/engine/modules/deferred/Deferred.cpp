#include "Deferred.h"
#include "../../compiler/GlslEs.h"
#include <array>
#include <algorithm>
namespace optlevi::engine::deferred {
namespace {
constexpr auto vertex=R"GLSL(#version 330 core
void main(){
    vec2 p=vec2(float((gl_VertexID<<1)&2),float(gl_VertexID&2));
    gl_Position=vec4(p*2.0-1.0,0.0,1.0);
}
)GLSL";
constexpr auto fragment=R"GLSL(#version 330 core
uniform sampler2D sceneColor;
uniform highp sampler2D sceneDepth;
uniform int mode;
layout(location=0) out vec4 color;
void main(){
    ivec2 p=ivec2(gl_FragCoord.xy), size=textureSize(sceneDepth,0);
    float d=texelFetch(sceneDepth,p,0).r;
    if(d>=1.0)discard;
    vec3 base=texelFetch(sceneColor,p,0).rgb;
    float contact=0.0;
    for(int i=0;i<4;i++){
        ivec2 o=i==0?ivec2(2,0):i==1?ivec2(-2,0):i==2?ivec2(0,2):ivec2(0,-2);
        float n=texelFetch(sceneDepth,clamp(p+o,ivec2(0),size-1),0).r;
        contact+=smoothstep(0.00025,0.015,d-n);
    }
    vec3 shaded=base*(1.0-0.16*contact);
    color=vec4(mode==1?mix(shaded,vec3(0.04,0.76,0.90),0.55):shaded,1.0);
}
)GLSL";
GLuint compile(GLenum type,const char* source,std::string& error){
    auto translated=compiler::translate(source);
    if(!translated){error=translated.error;return 0;}
    GLuint s=glCreateShader(type);
    if(!s){error="Create shader failed";return 0;}
    auto p=translated.source.c_str();glShaderSource(s,1,&p,nullptr);glCompileShader(s);
    GLint ok=0;glGetShaderiv(s,GL_COMPILE_STATUS,&ok);
    if(!ok){char log[2048]{};glGetShaderInfoLog(s,sizeof(log),nullptr,log);error=log;glDeleteShader(s);return 0;}
    return s;
}
struct State {
    GLint read=0,draw=0,readBuffer=0,program=0,vao=0,active=0,unpack=0,depthFunc=0;
    GLint viewport[4]{},tex[2]{},sampler[2]{};
    GLfloat range[2]{};
    GLboolean mask[4]{},depthMask=0;
    const std::array<GLenum,7> caps{GL_SCISSOR_TEST,GL_BLEND,GL_DEPTH_TEST,GL_CULL_FACE,GL_STENCIL_TEST,GL_RASTERIZER_DISCARD,GL_POLYGON_OFFSET_FILL};
    std::array<GLboolean,7> enabled{};
    State(){
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING,&read);glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&draw);
        glGetIntegerv(GL_READ_BUFFER,&readBuffer);glGetIntegerv(GL_CURRENT_PROGRAM,&program);
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING,&vao);glGetIntegerv(GL_ACTIVE_TEXTURE,&active);
        glGetIntegerv(GL_PIXEL_UNPACK_BUFFER_BINDING,&unpack);glGetIntegerv(GL_DEPTH_FUNC,&depthFunc);
        glGetIntegerv(GL_VIEWPORT,viewport);glGetFloatv(GL_DEPTH_RANGE,range);
        glGetBooleanv(GL_COLOR_WRITEMASK,mask);glGetBooleanv(GL_DEPTH_WRITEMASK,&depthMask);
        for(unsigned i=0;i<caps.size();++i)enabled[i]=glIsEnabled(caps[i]);
        for(unsigned i=0;i<2;++i){glActiveTexture(GL_TEXTURE0+i);glGetIntegerv(GL_TEXTURE_BINDING_2D,&tex[i]);glGetIntegerv(GL_SAMPLER_BINDING,&sampler[i]);}
        glActiveTexture(active);
    }
    ~State(){
        glBindFramebuffer(GL_READ_FRAMEBUFFER,read);glReadBuffer(readBuffer);glBindFramebuffer(GL_DRAW_FRAMEBUFFER,draw);
        glUseProgram(program);glBindVertexArray(vao);glBindBuffer(GL_PIXEL_UNPACK_BUFFER,unpack);
        glViewport(viewport[0],viewport[1],viewport[2],viewport[3]);glDepthFunc(depthFunc);glDepthRangef(range[0],range[1]);
        glDepthMask(depthMask);glColorMask(mask[0],mask[1],mask[2],mask[3]);
        for(unsigned i=0;i<caps.size();++i){if(enabled[i])glEnable(caps[i]);else glDisable(caps[i]);}
        for(unsigned i=0;i<2;++i){glActiveTexture(GL_TEXTURE0+i);glBindTexture(GL_TEXTURE_2D,tex[i]);glBindSampler(i,sampler[i]);}
        glActiveTexture(active);
    }
};
}
void Renderer::abandon(){program_=vao_=fbo_=color_=depth_=0;width_=height_=stencil_=0;}
void Renderer::release(){
    if(program_)glDeleteProgram(program_);
    if(vao_)glDeleteVertexArrays(1,&vao_);
    if(fbo_)glDeleteFramebuffers(1,&fbo_);
    if(color_)glDeleteTextures(1,&color_);
    if(depth_)glDeleteTextures(1,&depth_);
    abandon();
}
bool Renderer::prepare(int w,int h,int stencil,std::string& error){
    if(!program_){
        auto v=compile(GL_VERTEX_SHADER,vertex,error);if(!v)return false;
        auto f=compile(GL_FRAGMENT_SHADER,fragment,error);if(!f){glDeleteShader(v);return false;}
        program_=glCreateProgram();glAttachShader(program_,v);glAttachShader(program_,f);glLinkProgram(program_);
        glDeleteShader(v);glDeleteShader(f);GLint ok=0;glGetProgramiv(program_,GL_LINK_STATUS,&ok);
        if(!ok){char log[2048]{};glGetProgramInfoLog(program_,sizeof(log),nullptr,log);error=log;release();return false;}
        glGenVertexArrays(1,&vao_);glGenFramebuffers(1,&fbo_);glGenTextures(1,&color_);glGenTextures(1,&depth_);
    }
    if(!vao_||!fbo_||!color_||!depth_){error="Deferred allocation failed";release();return false;}
    if(width_==w&&height_==h&&stencil_==stencil)return true;
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER,0);glActiveTexture(GL_TEXTURE0);glBindSampler(0,0);
    auto alloc=[&](GLuint tex,GLint internal,GLenum format,GLenum type){
        glBindTexture(GL_TEXTURE_2D,tex);glTexImage2D(GL_TEXTURE_2D,0,internal,w,h,0,format,type,nullptr);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    };
    alloc(color_,GL_RGBA8,GL_RGBA,GL_UNSIGNED_BYTE);
    alloc(depth_,stencil?GL_DEPTH24_STENCIL8:GL_DEPTH_COMPONENT24,stencil?GL_DEPTH_STENCIL:GL_DEPTH_COMPONENT,stencil?GL_UNSIGNED_INT_24_8:GL_UNSIGNED_INT);
    glBindFramebuffer(GL_FRAMEBUFFER,fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,color_,0);
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_TEXTURE_2D,depth_,0);
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_STENCIL_ATTACHMENT,GL_TEXTURE_2D,stencil?depth_:0,0);
    GLenum route=GL_COLOR_ATTACHMENT0;glDrawBuffers(1,&route);glReadBuffer(route);
    if(glCheckFramebufferStatus(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE||glGetError()!=GL_NO_ERROR){
        error="Deferred snapshot framebuffer unavailable";release();return false;
    }
    width_=w;height_=h;stencil_=stencil;return true;
}
bool Renderer::apply(int w,int h,Mode mode,std::string& error,GLuint* coverage){
    error.clear();
    if(!shadowEnabled(mode))return false;
    if(w<64||h<64||w>4096||h>4096){error="Unsupported Deferred dimensions";return false;}
    GLint fbo=0,samples=0,depthBits=0,stencilBits=0,red=0,route=0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&fbo);glGetIntegerv(GL_SAMPLES,&samples);
    glGetIntegerv(GL_DEPTH_BITS,&depthBits);glGetIntegerv(GL_STENCIL_BITS,&stencilBits);
    glGetIntegerv(GL_RED_BITS,&red);glGetIntegerv(GL_DRAW_BUFFER0,&route);
    if(fbo||samples||depthBits!=24||(stencilBits!=0&&stencilBits!=8)||red!=8||route!=GL_BACK){
        error="Requires default single-sample RGBA8 D24 framebuffer";return false;
    }
    if(glGetError()!=GL_NO_ERROR){error="Pre-existing GLES error; skipped";return false;}
    GLint active=0,conservative=0;GLboolean feedback=GL_FALSE,paused=GL_FALSE;
    glGetQueryiv(GL_ANY_SAMPLES_PASSED,GL_CURRENT_QUERY,&active);
    glGetQueryiv(GL_ANY_SAMPLES_PASSED_CONSERVATIVE,GL_CURRENT_QUERY,&conservative);
    glGetBooleanv(GL_TRANSFORM_FEEDBACK_ACTIVE,&feedback);glGetBooleanv(GL_TRANSFORM_FEEDBACK_PAUSED,&paused);
    if(active||conservative||(feedback&&!paused)){error="Native query/feedback active; skipped";return false;}
    State state;
    if(!prepare(w,h,stencilBits,error))return false;
    glDisable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER,0);glReadBuffer(GL_BACK);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,fbo_);
    glBlitFramebuffer(0,0,w,h,0,0,w,h,GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT,GL_NEAREST);
    if(glGetError()!=GL_NO_ERROR){error="Native color/depth copy rejected by driver";return false;}
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,0);
    glViewport(0,0,w,h);glDisable(GL_BLEND);glDisable(GL_CULL_FACE);glDisable(GL_STENCIL_TEST);
    glDisable(GL_RASTERIZER_DISCARD);glDisable(GL_POLYGON_OFFSET_FILL);
    // Snapshot and output use the very same target with no intervening
    // native draw. The fragment discards unoccupied depth; rewriting a
    // quantized depth with GL_EQUAL is unnecessary and can reject all pixels.
    glDisable(GL_DEPTH_TEST);glDepthMask(GL_FALSE);
    glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_FALSE);
    glUseProgram(program_);glBindVertexArray(vao_);
    glActiveTexture(GL_TEXTURE0);glBindSampler(0,0);glBindTexture(GL_TEXTURE_2D,color_);
    glActiveTexture(GL_TEXTURE1);glBindSampler(1,0);glBindTexture(GL_TEXTURE_2D,depth_);
    glUniform1i(glGetUniformLocation(program_,"sceneColor"),0);
    glUniform1i(glGetUniformLocation(program_,"sceneDepth"),1);
    glUniform1i(glGetUniformLocation(program_,"mode"),int(mode));
    if(glGetError()!=GL_NO_ERROR){error="Deferred state setup failed";return false;}
    GLuint query=0;
    if(coverage&&!*coverage){
        glGenQueries(1,&query);
        if(query)glBeginQuery(GL_ANY_SAMPLES_PASSED,query);
        if(glGetError()!=GL_NO_ERROR){
            if(query)glDeleteQueries(1,&query);
            error="Deferred coverage setup failed";return false;
        }
    }
    glDrawArrays(GL_TRIANGLES,0,3);
    if(query)glEndQuery(GL_ANY_SAMPLES_PASSED);
    if(glGetError()!=GL_NO_ERROR){
        if(query)glDeleteQueries(1,&query);
        error="Deferred presentation draw failed";return false;
    }
    if(query)*coverage=query;
    return true;
}
}
