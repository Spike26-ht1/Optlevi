#pragma once
#include "../compiler/Program.h"
#include "../world/FrameResources.h"
#include <array>
#include <vector>
#include <cmath>
namespace optlevi::engine::shaderpack {
// Portable final-stage subset. Color/depth are snapshots of the native
// world boundary, NOT a full Iris G-buffer. No geometry phase or missing
// uniform is manufactured. This class does not own the framebuffer or
// textures; the caller owns their lifetime and restores the GL state.
class FinalPass {
    enum class Kind { Color,Depth,MirrorNormal,NativeColor,NativeEffects,Width,Height,Aspect,Projection,InverseProjection,View,InverseView,Camera,Fog,FrameTime,FrameTimeCounter,ObservedLight };
    struct Binding { GLint location;Kind kind; };
    GLuint program_=0;
    std::vector<Binding> bindings_;
public:
    FinalPass()=default;
    FinalPass(FinalPass const&)=delete;
    FinalPass& operator=(FinalPass const&)=delete;
    void abandon(){program_=0;bindings_.clear();}
    void release(){if(program_)glDeleteProgram(program_);abandon();}
    bool ready()const{return program_!=0;}
    bool prepare(std::string_view vertex,std::string_view fragment,std::string& error){
        GLuint p=compiler::link(vertex,fragment,error);
        if(!p)return false;
        auto reject=[&](std::string s){error=std::move(s);glDeleteProgram(p);return false;};
        GLint count=0;glGetProgramiv(p,GL_ACTIVE_UNIFORMS,&count);
        if(count<0||count>32)return reject("Unsupported final uniform count");
        GLint attrs=0;glGetProgramiv(p,GL_ACTIVE_ATTRIBUTES,&attrs);
        for(GLint i=0;i<attrs;++i){
            char name[128]{};GLsizei length=0;GLint size=0;GLenum type=0;
            glGetActiveAttrib(p,GLuint(i),sizeof(name),&length,&size,&type,name);
            if(std::string_view(name).substr(0,3)!="gl_")return reject("Final vertex stage requires unsupported vertex stream");
        }
        struct Supported {const char* name;GLenum type;Kind kind;};
        static constexpr Supported supported[]={
            {"colortex0",GL_SAMPLER_2D,Kind::Color},{"depthtex0",GL_SAMPLER_2D,Kind::Depth},
            {"optleviViewNormal",GL_SAMPLER_2D,Kind::MirrorNormal},{"optleviNativeColor",GL_SAMPLER_2D,Kind::NativeColor},
            {"optleviNativeEffects",GL_SAMPLER_2D,Kind::NativeEffects},
            {"viewWidth",GL_FLOAT,Kind::Width},{"viewHeight",GL_FLOAT,Kind::Height},
            {"aspectRatio",GL_FLOAT,Kind::Aspect},
            {"gbufferProjection",GL_FLOAT_MAT4,Kind::Projection},
            {"gbufferProjectionInverse",GL_FLOAT_MAT4,Kind::InverseProjection},
            {"gbufferModelView",GL_FLOAT_MAT4,Kind::View},
            {"gbufferModelViewInverse",GL_FLOAT_MAT4,Kind::InverseView},
            {"cameraPosition",GL_FLOAT_VEC3,Kind::Camera},
            {"fogColor",GL_FLOAT_VEC3,Kind::Fog},
            {"frameTime",GL_FLOAT,Kind::FrameTime},
            {"frameTimeCounter",GL_FLOAT,Kind::FrameTimeCounter},
            // Explicit OptLevi extension: not a guessed Iris sun/moon identity.
            {"optleviLightDirection",GL_FLOAT_VEC3,Kind::ObservedLight}
        };
        std::vector<Binding> next;
        for(GLint i=0;i<count;++i){
            char name[128]{};GLsizei length=0;GLint size=0;GLenum type=0;
            glGetActiveUniform(p,GLuint(i),sizeof(name),&length,&size,&type,name);
            if(length<=0||length>=127||size!=1)return reject("Unsupported final uniform array or name");
            bool found=false;
            for(auto const& s:supported)if(std::string_view(name)==s.name){
                auto loc=glGetUniformLocation(p,name);
                if(s.type!=type||loc<0)return reject(std::string("Unsupported final uniform type: ")+name);
                next.push_back({loc,s.kind});found=true;break;
            }
            if(!found)return reject(std::string("Unavailable final resource: ")+name);
        }
        release();program_=p;bindings_=std::move(next);return true;
    }
    bool needsEffects()const{for(auto b:bindings_)if(b.kind==Kind::NativeEffects)return true;return false;}
    bool needsMirror()const{for(auto b:bindings_)if(b.kind==Kind::MirrorNormal)return true;return false;}
    bool validate(int w,int h,world::FrameResources const* r,std::string& error)const{
        if(!program_||w<=0||h<=0){error="Invalid final program/target";return false;}
        // Validate all resources before touching the current program.
        for(auto b:bindings_){
            switch(b.kind){
                case Kind::MirrorNormal:case Kind::Projection:case Kind::InverseProjection:case Kind::View:case Kind::InverseView:
                    if(!r||!r->cameraValid){error="Final requires current correlated matrices";return false;}break;
                case Kind::NativeEffects:
                    if(!r||!r->cameraValid||!r->fogValid||!r->timeValid||!r->absoluteCameraValid||r->dimension!=0||!r->worldGeneration){error="Native effects require verified Overworld camera, fog and clock";return false;}
                    break;
                case Kind::Camera:
                    if(!r||!r->absoluteCameraValid){error="Final requires verified absolute cameraPosition";return false;}
                    for(double x:r->cameraPosition)if(!std::isfinite(x)||std::abs(x)>30000.0){
                        error="Final cameraPosition wrapping is not implemented outside the supported coordinate range";return false;
                    }break;
                case Kind::Fog:
                    if(!r||!r->fogValid){error="JSE requires observed native fogColor";return false;}break;
                case Kind::FrameTime:case Kind::FrameTimeCounter:
                    if(!r||!r->frameClockValid||!std::isfinite(r->frameTime)||!std::isfinite(r->frameTimeCounter)){
                        error="JSE requires measured frame clock";return false;
                    }break;
                case Kind::ObservedLight:
                    if(!r||!r->valid){error="JSE requires observed celestial direction";return false;}break;
                default:break;
            }
        }
        return true;
    }
    bool bind(int w,int h,world::FrameResources const* r,std::string& error)const{
        if(!validate(w,h,r,error))return false;
        glUseProgram(program_);
        for(auto b:bindings_)switch(b.kind){
            case Kind::Color:glUniform1i(b.location,0);break;
            case Kind::Depth:glUniform1i(b.location,1);break;
            case Kind::MirrorNormal:glUniform1i(b.location,2);break;
            case Kind::NativeColor:glUniform1i(b.location,3);break;
            case Kind::NativeEffects:glUniform1i(b.location,4);break;
            case Kind::Width:glUniform1f(b.location,float(w));break;
            case Kind::Height:glUniform1f(b.location,float(h));break;
            case Kind::Aspect:glUniform1f(b.location,float(w)/float(h));break;
            case Kind::Projection:glUniformMatrix4fv(b.location,1,GL_FALSE,r->projection.data());break;
            case Kind::InverseProjection:glUniformMatrix4fv(b.location,1,GL_FALSE,r->inverseProjection.data());break;
            case Kind::View:glUniformMatrix4fv(b.location,1,GL_FALSE,r->modelView.data());break;
            case Kind::InverseView:glUniformMatrix4fv(b.location,1,GL_FALSE,r->inverseModelView.data());break;
            case Kind::Camera:glUniform3f(b.location,float(r->cameraPosition[0]),float(r->cameraPosition[1]),float(r->cameraPosition[2]));break;
            case Kind::Fog:glUniform3fv(b.location,1,r->fogColor.data());break;
            case Kind::FrameTime:glUniform1f(b.location,r->frameTime);break;
            case Kind::FrameTimeCounter:glUniform1f(b.location,r->frameTimeCounter);break;
            case Kind::ObservedLight:glUniform3fv(b.location,1,r->towardView.data());break;
        }
        return true;
    }
};
// Original, portable Java-style final pair. This is not third-party pack
// execution: the program is intentionally restricted to the resources we
// can provide today, and the normal snapshot/restore path runs it.
inline constexpr auto probeVertex=R"GLSL(#version 330 core
void main(){
    vec2 p=vec2(float((gl_VertexID<<1)&2),float(gl_VertexID&2));
    gl_Position=vec4(p*2.0-1.0,0.0,1.0);
}
)GLSL";
inline constexpr auto probeFragment=R"GLSL(#version 330 core
uniform sampler2D colortex0;
uniform highp sampler2D depthtex0;
uniform float viewWidth,viewHeight;
uniform mat4 gbufferProjectionInverse;
layout(location=0) out vec4 color;
void main(){
    vec2 uv=gl_FragCoord.xy/vec2(viewWidth,viewHeight);
    float d=texture(depthtex0,uv).r;
    if(d>=1.0)discard;
    vec4 q=gbufferProjectionInverse*vec4(uv*2.0-1.0,d*2.0-1.0,1.0);
    float distance=length(q.xyz/q.w);
    vec3 base=texture(colortex0,uv).rgb;
    vec3 warm=base*vec3(1.12,0.91,0.70);
    vec3 diagnostic=vec3(0.76,0.35,0.08);
    color=vec4(mix(warm,diagnostic,0.20+0.30*smoothstep(4.0,64.0,distance)),1.0);
}
)GLSL";
}
