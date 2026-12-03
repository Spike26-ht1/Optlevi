#include "Deferred.h"
#include "Atmosphere.h"
#include "TerrainMirror.h"
#include "../../compiler/Program.h"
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
uniform float shadowStrength,lightWeight;
uniform mat4 inverseProjection;
uniform vec3 towardLight;
uniform int hasEffects,shadowActive,fogEnabled,cloudsEnabled,celestialValid;
uniform vec3 nativeFog,celestialWorld;
uniform highp sampler2D effectsTexture;
layout(location=0) out vec4 color;
// Four-tap depth-aware reconstruction rejects other surfaces and sky.
vec4 readEffects(vec2 uv,float d){
    ivec2 sz=textureSize(effectsTexture,0);
    vec2 q=uv*vec2(sz)-0.5,f=fract(q);
    ivec2 base=ivec2(floor(q));
    vec4 sum=vec4(0);float weights=0.0;
    for(int y=0;y<2;++y)for(int x=0;x<2;++x){
        ivec2 p=clamp(base+ivec2(x,y),ivec2(0),sz-1);
        float sd=texture(sceneDepth,(vec2(p)+0.5)/vec2(sz)).r;
        if((d>=1.0)!=(sd>=1.0))continue;
        float limit=max(0.00008,(1.0-d)*0.04);
        float w=(x==0?1.0-f.x:f.x)*(y==0?1.0-f.y:f.y);
        w*=1.0-smoothstep(limit,limit*4.0,abs(d-sd));
        sum+=texelFetch(effectsTexture,p,0)*w;weights+=w;
    }
    return weights>0.0001?sum/weights:vec4(0);
}
void main(){
    ivec2 p=ivec2(gl_FragCoord.xy), size=textureSize(sceneDepth,0);
    float d=texelFetch(sceneDepth,p,0).r;
    vec3 base=texelFetch(sceneColor,p,0).rgb;
    vec4 effects=hasEffects!=0?readEffects((vec2(p)+0.5)/vec2(size),d):vec4(0.0);
    if(d>=1.0){
        float glow=fogEnabled!=0?effects.g:0.0;
        if((cloudsEnabled==0||effects.a<=0.001)&&glow<=0.001)discard;
        // Integrate celestial haze behind clouds, not over the HUD.
        if(glow>0.0){
            float sunset=1.0-smoothstep(0.07,0.40,celestialWorld.y);
            vec3 shaftColor=mix(vec3(1.0,0.96,0.86),vec3(1.0,0.58,0.30),sunset);
            base+=mix(nativeFog,shaftColor,0.65)*glow*0.70;
        }
        float confidence=celestialValid!=0?smoothstep(0.02,0.15,celestialWorld.y)*lightWeight:0.0;
        vec3 litColor=mix(vec3(0.88,0.59,0.42),vec3(0.93,0.95,1.0),smoothstep(0.04,0.45,celestialWorld.y));
        vec3 cloudColor=mix(vec3(0.90,0.92,0.96),litColor,confidence);
        color=vec4(cloudsEnabled!=0?base*(1.0-effects.a)+cloudColor*effects.b:base,1.0);return;
    }
    float contact=0.0;
    if(shadowActive!=0)for(int i=0;i<4;i++){
        ivec2 o=i==0?ivec2(2,0):i==1?ivec2(-2,0):i==2?ivec2(0,2):ivec2(0,-2);
        float n=texelFetch(sceneDepth,clamp(p+o,ivec2(0),size-1),0).r;
        contact+=smoothstep(0.00025,0.015,d-n);
    }
    float local=clamp(shadowStrength*contact*(celestialValid!=0?0.48:1.0),0.0,0.62);
    float confidence=celestialValid!=0?smoothstep(0.02,0.15,celestialWorld.y)*lightWeight:0.0;
    float directionalOcclusion=effects.r*clamp(shadowStrength*2.5,0.0,0.60)*confidence;
    vec3 shaded=base*(1.0-max(local,directionalOcclusion));
    if(fogEnabled!=0){
        shaded=mix(shaded,nativeFog,effects.g);
        // Native fog supplies the ambient hue; warm/cool celestial
        // identity is not established, so keep the added light neutral.
        if(celestialValid!=0){
            vec2 uv=(vec2(p)+0.5)/vec2(size);
            vec4 q=inverseProjection*vec4(uv*2.0-1.0,0.96,1.0);
            vec3 ray=normalize(q.xyz/q.w);
            float mu=clamp(dot(ray,towardLight),-1.0,1.0);
            const float g=0.55;
            float phase=(1.0-g*g)/pow(max(1.0+g*g-2.0*g*mu,0.001),1.5);
            float scatter=effects.g*clamp(phase/7.7,0.0,1.0)*confidence*smoothstep(0.35,0.95,mu);
            float sunset=1.0-smoothstep(0.07,0.40,celestialWorld.y);
            vec3 shaftColor=mix(vec3(1.0,0.96,0.86),vec3(1.0,0.58,0.30),sunset);
            shaded+=mix(nativeFog,shaftColor,0.65)*scatter*0.45;
        }
    }
    if(cloudsEnabled!=0&&effects.a>0.0){
        vec3 litColor=mix(vec3(0.88,0.59,0.42),vec3(0.93,0.95,1.0),smoothstep(0.04,0.45,celestialWorld.y));
        vec3 cloudColor=mix(vec3(0.90,0.92,0.96),litColor,confidence);
        shaded=shaded*(1.0-effects.a)+cloudColor*effects.b;
    }
    color=vec4(mode==1?mix(shaded,vec3(0.04,0.76,0.90),0.55):shaded,1.0);
}
)GLSL";
struct State {
    GLint read=0,draw=0,readBuffer=0,program=0,vao=0,active=0,unpack=0,depthFunc=0;
    GLint viewport[4]{},tex[5]{},sampler[5]{};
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
        for(unsigned i=0;i<5;++i){glActiveTexture(GL_TEXTURE0+i);glGetIntegerv(GL_TEXTURE_BINDING_2D,&tex[i]);glGetIntegerv(GL_SAMPLER_BINDING,&sampler[i]);}
        glActiveTexture(active);
    }
    ~State(){
        glBindFramebuffer(GL_READ_FRAMEBUFFER,read);glReadBuffer(readBuffer);glBindFramebuffer(GL_DRAW_FRAMEBUFFER,draw);
        glUseProgram(program);glBindVertexArray(vao);glBindBuffer(GL_PIXEL_UNPACK_BUFFER,unpack);
        glViewport(viewport[0],viewport[1],viewport[2],viewport[3]);glDepthFunc(depthFunc);glDepthRangef(range[0],range[1]);
        glDepthMask(depthMask);glColorMask(mask[0],mask[1],mask[2],mask[3]);
        for(unsigned i=0;i<caps.size();++i){if(enabled[i])glEnable(caps[i]);else glDisable(caps[i]);}
        for(unsigned i=0;i<5;++i){glActiveTexture(GL_TEXTURE0+i);glBindTexture(GL_TEXTURE_2D,tex[i]);glBindSampler(i,sampler[i]);}
        glActiveTexture(active);
    }
};
}
void Renderer::abandon(){mirrorProgram_=mirrorFbo_=mirrorNormal_=0;mirrorW_=mirrorH_=0;for(auto& p:composites_)p->abandon();composites_.clear();pingFbo_[0]=pingFbo_[1]=pingColor_[0]=pingColor_[1]=0;pingW_=pingH_=0;javaFinal_.abandon();finalSource_.reset();finalFailure_.clear();finalAttempted_=false;program_=vao_=fbo_=color_=depth_=effectsProgram_=effectsFbo_=effects_=0;width_=height_=stencil_=effectsW_=effectsH_=0;}
void Renderer::release(){
    if(mirrorProgram_)glDeleteProgram(mirrorProgram_);
    if(mirrorFbo_)glDeleteFramebuffers(1,&mirrorFbo_);
    if(mirrorNormal_)glDeleteTextures(1,&mirrorNormal_);
    javaFinal_.release();
    for(auto& p:composites_)p->release();
    glDeleteFramebuffers(2,pingFbo_);glDeleteTextures(2,pingColor_);
    if(program_)glDeleteProgram(program_);
    if(effectsProgram_)glDeleteProgram(effectsProgram_);
    if(effectsFbo_)glDeleteFramebuffers(1,&effectsFbo_);
    if(effects_)glDeleteTextures(1,&effects_);
    if(vao_)glDeleteVertexArrays(1,&vao_);
    if(fbo_)glDeleteFramebuffers(1,&fbo_);
    if(color_)glDeleteTextures(1,&color_);
    if(depth_)glDeleteTextures(1,&depth_);
    abandon();
}
bool Renderer::prepare(int w,int h,int stencil,std::string& error){
    if(!program_){
        program_=compiler::link(vertex,fragment,error);
        if(!program_)return false;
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
bool Renderer::prepareEffects(int w,int h,std::string& error){
    if(!effectsProgram_){
        effectsProgram_=compiler::link(vertex,effectsFragment,error);
        if(!effectsProgram_)return false;
        glGenFramebuffers(1,&effectsFbo_);glGenTextures(1,&effects_);
    }
    if(!effectsFbo_||!effects_){error="Effect target allocation failed";return false;}
    if(w==effectsW_&&h==effectsH_)return true;
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER,0);glActiveTexture(GL_TEXTURE2);glBindSampler(2,0);
    glBindTexture(GL_TEXTURE_2D,effects_);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,w,h,0,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    glBindFramebuffer(GL_FRAMEBUFFER,effectsFbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,effects_,0);
    GLenum route=GL_COLOR_ATTACHMENT0;glDrawBuffers(1,&route);glReadBuffer(route);
    if(glCheckFramebufferStatus(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE||glGetError()!=GL_NO_ERROR){
        error="Effect target unavailable";return false;
    }
    effectsW_=w;effectsH_=h;return true;
}
bool Renderer::prepareMirror(int w,int h,std::string& error){
    if(!mirrorProgram_){mirrorProgram_=compiler::link(vertex,mirrorFragment,error);if(!mirrorProgram_)return false;}
    if(!mirrorFbo_)glGenFramebuffers(1,&mirrorFbo_);
    if(!mirrorNormal_)glGenTextures(1,&mirrorNormal_);
    if(!mirrorFbo_||!mirrorNormal_){error="Terrain mirror allocation failed";return false;}
    if(mirrorW_==w&&mirrorH_==h)return true;
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER,0);glActiveTexture(GL_TEXTURE2);glBindSampler(2,0);
    glBindTexture(GL_TEXTURE_2D,mirrorNormal_);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,w,h,0,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    glBindFramebuffer(GL_FRAMEBUFFER,mirrorFbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,mirrorNormal_,0);
    GLenum route=GL_COLOR_ATTACHMENT0;glDrawBuffers(1,&route);glReadBuffer(route);
    if(glCheckFramebufferStatus(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE||glGetError()!=GL_NO_ERROR){error="Terrain mirror target unavailable";return false;}
    mirrorW_=w;mirrorH_=h;return true;
}
bool Renderer::preparePing(int w,int h,std::string& error){
    if(pingW_==w&&pingH_==h&&pingColor_[0]&&pingColor_[1])return true;
    if(!pingColor_[0]){glGenTextures(2,pingColor_);glGenFramebuffers(2,pingFbo_);}
    glBindBuffer(GL_PIXEL_UNPACK_BUFFER,0);
    glActiveTexture(GL_TEXTURE0);glBindSampler(0,0);
    for(int i=0;i<2;++i){
        glBindTexture(GL_TEXTURE_2D,pingColor_[i]);
        glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,w,h,0,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        glBindFramebuffer(GL_FRAMEBUFFER,pingFbo_[i]);
        glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,pingColor_[i],0);
        GLenum route=GL_COLOR_ATTACHMENT0;glDrawBuffers(1,&route);glReadBuffer(route);
        if(!pingColor_[i]||!pingFbo_[i]||glCheckFramebufferStatus(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE||glGetError()!=GL_NO_ERROR){
            error="JSE ping-pong target unavailable";return false;
        }
    }
    pingW_=w;pingH_=h;return true;
}
bool Renderer::apply(int w,int h,Mode mode,std::string& error,GLuint* coverage,float strength,DirectionalLight const* light,unsigned quality,bool fog,bool clouds,std::shared_ptr<const shaderpack::Pack> pack){
    error.clear();
    const bool javaProbe=mode==Mode::JavaProbe;
    if(javaProbe){fog=false;clouds=false;}
    bool directional=light&&light->valid&&shadowEnabled(mode)&&mode!=Mode::Proof;
    fog=fog&&mode!=Mode::Proof&&mode!=Mode::Off&&light&&light->cameraValid&&light->fogValid;
    clouds=clouds&&mode!=Mode::Proof&&mode!=Mode::Off&&light&&light->cameraValid&&light->timeValid;
    if(!shadowEnabled(mode)&&!fog&&!clouds&&!javaProbe){error="No enabled effects with verified inputs";return false;}
    bool reduced=directional||fog||clouds;
    int scale=quality==1?4:quality==2?1:2;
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
    bool mirrorNeeded=false, nativeEffectsNeeded=false;
    if(javaProbe){
        if(finalSource_!=pack){
            javaFinal_.release();for(auto& p:composites_)p->release();composites_.clear();
            finalSource_=pack;finalAttempted_=false;finalFailure_.clear();
        }
        if(!finalAttempted_){
            finalAttempted_=true;
            if(pack&&!pack->executable())finalFailure_=pack->reason;
            else if(!javaFinal_.prepare(pack?std::string_view(pack->vertex):shaderpack::probeVertex,
                                       pack?std::string_view(pack->fragment):shaderpack::probeFragment,finalFailure_)){
                if(finalFailure_.empty())finalFailure_="Final compilation failed";
            }
        }
        if(javaFinal_.ready()&&pack&&composites_.empty()&&!pack->composite.empty()&&finalFailure_.empty()){
            for(auto const& stage:pack->composite){
                auto p=std::make_unique<shaderpack::FinalPass>();
                if(!p->prepare(stage.vertex,stage.fragment,finalFailure_)){
                    finalFailure_=stage.name+": "+finalFailure_;javaFinal_.release();
                    for(auto& old:composites_)old->release();composites_.clear();break;
                }
                composites_.push_back(std::move(p));
            }
        }
        if(!javaFinal_.ready()){error=finalFailure_;return false;}
        if(!javaFinal_.validate(w,h,light,error))return false;
        for(auto const& p:composites_)if(!p->validate(w,h,light,error))return false;
        mirrorNeeded=javaFinal_.needsMirror();nativeEffectsNeeded=javaFinal_.needsEffects();
        for(auto const& pass:composites_){mirrorNeeded|=pass->needsMirror();nativeEffectsNeeded|=pass->needsEffects();}
        if(nativeEffectsNeeded){fog=true;clouds=true;directional=light->valid;reduced=true;}
        if(mirrorNeeded&&!prepareMirror(w,h,error))return false;
        if(!composites_.empty()&&!preparePing(w,h,error))return false;
    }
    // Imported effects use the full-resolution contract, native rendering retains its quality setting.
    if(reduced&&!prepareEffects(nativeEffectsNeeded?w:(w+scale-1)/scale,nativeEffectsNeeded?h:(h+scale-1)/scale,error))return false;
    // Snapshot depth/color only once. External stages share the same
    // verified depth input; no CPU readback or glFinish is used.
    glDisable(GL_SCISSOR_TEST);
    glBindFramebuffer(GL_READ_FRAMEBUFFER,0);glReadBuffer(GL_BACK);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,fbo_);
    glBlitFramebuffer(0,0,w,h,0,0,w,h,GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT,GL_NEAREST);
    if(glGetError()!=GL_NO_ERROR){error="Native color/depth copy rejected by driver";return false;}
    glDisable(GL_BLEND);glDisable(GL_CULL_FACE);glDisable(GL_STENCIL_TEST);
    glDisable(GL_RASTERIZER_DISCARD);glDisable(GL_POLYGON_OFFSET_FILL);
    // Snapshot and output use the very same target with no intervening
    // native draw. The fragment discards unoccupied depth; rewriting a
    // quantized depth with GL_EQUAL is unnecessary and can reject all pixels.
    glDisable(GL_DEPTH_TEST);glDepthMask(GL_FALSE);
    glBindVertexArray(vao_);
    if(mirrorNeeded){
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER,mirrorFbo_);glViewport(0,0,w,h);
        glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
        glActiveTexture(GL_TEXTURE1);glBindSampler(1,0);glBindTexture(GL_TEXTURE_2D,depth_);
        glUseProgram(mirrorProgram_);
        glUniform1i(glGetUniformLocation(mirrorProgram_,"sceneDepth"),1);
        glUniformMatrix4fv(glGetUniformLocation(mirrorProgram_,"inverseProjection"),1,GL_FALSE,light->inverseProjection.data());
        glDrawArrays(GL_TRIANGLES,0,3);
        if(glGetError()!=GL_NO_ERROR){error="Terrain mirror draw failed";return false;}
    }
    if(javaProbe){
        glActiveTexture(GL_TEXTURE2);glBindSampler(2,0);glBindTexture(GL_TEXTURE_2D,mirrorNeeded?mirrorNormal_:0);
        glActiveTexture(GL_TEXTURE3);glBindSampler(3,0);glBindTexture(GL_TEXTURE_2D,color_);
    }
    if(reduced){
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER,effectsFbo_);
        glViewport(0,0,effectsW_,effectsH_);glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
        glUseProgram(effectsProgram_);
        glActiveTexture(GL_TEXTURE1);glBindSampler(1,0);glBindTexture(GL_TEXTURE_2D,depth_);
        glUniform1i(glGetUniformLocation(effectsProgram_,"sceneDepth"),1);
        glUniform2f(glGetUniformLocation(effectsProgram_,"targetSize"),float(effectsW_),float(effectsH_));
        glUniformMatrix4fv(glGetUniformLocation(effectsProgram_,"projection"),1,GL_FALSE,light->projection.data());
        glUniformMatrix4fv(glGetUniformLocation(effectsProgram_,"inverseProjection"),1,GL_FALSE,light->inverseProjection.data());
        glUniform3fv(glGetUniformLocation(effectsProgram_,"towardLight"),1,light->towardView.data());
        glUniformMatrix4fv(glGetUniformLocation(effectsProgram_,"inverseModelView"),1,GL_FALSE,light->inverseModelView.data());
        glUniform3fv(glGetUniformLocation(effectsProgram_,"towardWorld"),1,light->towardWorld.data());
        glUniform1i(glGetUniformLocation(effectsProgram_,"directional"),directional);
        glUniform1i(glGetUniformLocation(effectsProgram_,"raySteps"),quality==1?12:20);
        glUniform1i(glGetUniformLocation(effectsProgram_,"celestialValid"),light->valid);
        glUniform1i(glGetUniformLocation(effectsProgram_,"fogEnabled"),fog);
        glUniform1i(glGetUniformLocation(effectsProgram_,"cloudsEnabled"),clouds);
        glUniform1f(glGetUniformLocation(effectsProgram_,"nativeTime"),light->nativeTime);
        glUniform1f(glGetUniformLocation(effectsProgram_,"lightWeight"),light->lightWeight);
        glUniform1i(glGetUniformLocation(effectsProgram_,"absoluteCameraValid"),light->absoluteCameraValid);
        glUniform3f(glGetUniformLocation(effectsProgram_,"cameraPosition"),
            float(light->cameraPosition[0]),float(light->cameraPosition[1]),float(light->cameraPosition[2]));
        if(glGetError()!=GL_NO_ERROR){error="Effect pass setup failed";return false;}
        glDrawArrays(GL_TRIANGLES,0,3);
        if(glGetError()!=GL_NO_ERROR){error="Effect pass rejected";return false;}
    }
    if(javaProbe){glActiveTexture(GL_TEXTURE4);glBindSampler(4,0);glBindTexture(GL_TEXTURE_2D,nativeEffectsNeeded?effects_:0);}
    // Read the previous color, write a different attachment. Seed the
    // destination so discard preserves the incoming scene. Native framebuffer
    // is untouched until all intermediate passes complete successfully.
    GLuint javaColor=color_;
    if(javaProbe&&!composites_.empty()){
        GLuint sourceFbo=fbo_;
        for(size_t i=0;i<composites_.size();++i){
            unsigned target=unsigned(i%2);
            glBindFramebuffer(GL_READ_FRAMEBUFFER,sourceFbo);glReadBuffer(GL_COLOR_ATTACHMENT0);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER,pingFbo_[target]);
            glBlitFramebuffer(0,0,w,h,0,0,w,h,GL_COLOR_BUFFER_BIT,GL_NEAREST);
            glViewport(0,0,w,h);glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
            glActiveTexture(GL_TEXTURE0);glBindSampler(0,0);glBindTexture(GL_TEXTURE_2D,javaColor);
            glActiveTexture(GL_TEXTURE1);glBindSampler(1,0);glBindTexture(GL_TEXTURE_2D,depth_);
            if(!composites_[i]->bind(w,h,light,error))return false;
            glDrawArrays(GL_TRIANGLES,0,3);
            if(glGetError()!=GL_NO_ERROR){error="JSE composite draw failed";return false;}
            javaColor=pingColor_[target];sourceFbo=pingFbo_[target];
        }
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER,0);glViewport(0,0,w,h);
    glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_FALSE);
    glActiveTexture(GL_TEXTURE0);glBindSampler(0,0);glBindTexture(GL_TEXTURE_2D,javaProbe?javaColor:color_);
    glActiveTexture(GL_TEXTURE1);glBindSampler(1,0);glBindTexture(GL_TEXTURE_2D,depth_);
    if(javaProbe){
        if(!javaFinal_.bind(w,h,light,error))return false;
    }else{
    glUseProgram(program_);
    glUniform1i(glGetUniformLocation(program_,"sceneColor"),0);
    glUniform1i(glGetUniformLocation(program_,"sceneDepth"),1);
    glUniform1i(glGetUniformLocation(program_,"mode"),int(mode));
    glUniform1f(glGetUniformLocation(program_,"shadowStrength"),std::clamp(strength,0.f,0.24f));
    glActiveTexture(GL_TEXTURE2);glBindSampler(2,0);glBindTexture(GL_TEXTURE_2D,reduced?effects_:color_);
    glUniform1i(glGetUniformLocation(program_,"effectsTexture"),2);
    glUniform1i(glGetUniformLocation(program_,"hasEffects"),reduced);
    glUniform1i(glGetUniformLocation(program_,"shadowActive"),shadowEnabled(mode));
    glUniform1i(glGetUniformLocation(program_,"fogEnabled"),fog);
    glUniform1i(glGetUniformLocation(program_,"cloudsEnabled"),clouds);
    if(fog)glUniform3fv(glGetUniformLocation(program_,"nativeFog"),1,light->fogColor.data());
    glUniform1i(glGetUniformLocation(program_,"celestialValid"),light&&light->valid);
    if(light){
        glUniform3fv(glGetUniformLocation(program_,"celestialWorld"),1,light->towardWorld.data());
        glUniform1f(glGetUniformLocation(program_,"lightWeight"),light->lightWeight);
        glUniform3fv(glGetUniformLocation(program_,"towardLight"),1,light->towardView.data());
        glUniformMatrix4fv(glGetUniformLocation(program_,"inverseProjection"),1,GL_FALSE,light->inverseProjection.data());
    }
    }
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
