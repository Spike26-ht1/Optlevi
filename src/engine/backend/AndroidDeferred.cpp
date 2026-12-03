#include "AndroidDeferred.h"
#include "ShaderImportBridge.h"
#include "NativeWorld.h"
#include "ShaderDiagnostics.h"
#include "../modules/deferred/Water.h"
#include <chrono>
#include "core/Paths.h"
#include "core/Util.h"
#include <pl/memory/Hook.hpp>
#include <dlfcn.h>
#include <array>
#include <algorithm>
#include <atomic>
#include <mutex>
#include <string>
#include <vector>

namespace optlevi::engine::android {
namespace {
using deferred::Mode;
namespace journal=modmenu::android::shaderdiagnostics;
std::atomic<uint32_t> selected{deferred::Settings{}.encode()};
std::shared_ptr<const shaderpack::Pack> externalPack;
std::mutex selectionMu;
std::mutex statusMu,hookMu;
std::string message="Deferred disabled";
void report(std::string const& s){
    {std::lock_guard lock(statusMu);message=s;}
    journal::record("Deferred v2",s,true);
}
struct Frame {
    EGLContext context=EGL_NO_CONTEXT;
    EGLSurface surface=EGL_NO_SURFACE;
    EGLint width=0,height=0;
    deferred::FrameGate gate;
    deferred::LightFrame light;
    deferred::LightContinuity lightContinuity;
    std::uint64_t anchoredWorld=0;
    nativeworld::source::Clock::time_point matchedTime{};
    nativeworld::source::FrameMatch absoluteMatch;
    nativeworld::camera::FrameCamera absoluteCamera{};
    std::uint64_t matchedWorld=0;
    int matchedDimension=-1;
    GLuint terrainProgram=0;
    unsigned cameraAttempts=0;
    bool absoluteValid=false;
    deferred::Renderer renderer;
    deferred::Water water;
    GLuint coverage=0;
    std::array<GLuint,64> waterQueries{};
    unsigned waterQueryCount=0,waterQueryReady=0,waterQueryHits=0,waterQueryUnmeasured=0;
    bool sampleWater=false;
    std::string lastSample="not sampled",lastWaterReject;
    unsigned frameNumber=0,waterAttempts=0,waterDraws=0,waterRejected=0,waterInstanced=0;
    std::chrono::steady_clock::time_point lastWaterTime{};
    float waterPhase=0.f;
    float frameTime=0.f,frameTimeCounter=0.f;
    bool frameClockValid=false;
    unsigned attempts=0,programCount=0;
    std::array<GLuint,48> programs{};
};
thread_local Frame frame;
thread_local unsigned nesting=0;
struct Scope {bool outer;Scope():outer(++nesting==1){}~Scope(){--nesting;}};
bool current(){
    return !modmenu::android::shaderimport::pickerOpen()&&mode()!=Mode::Off&&frame.context!=EGL_NO_CONTEXT&&
        eglGetCurrentContext()==frame.context&&eglGetCurrentSurface(EGL_DRAW)==frame.surface;
}
bool fullTarget(){
    GLint fbo=0,v[4]{};
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&fbo);glGetIntegerv(GL_VIEWPORT,v);
    return !fbo&&!v[0]&&!v[1]&&v[2]==frame.width&&v[3]==frame.height;
}
bool fullClear(){
    if(!fullTarget())return false;
    if(!glIsEnabled(GL_SCISSOR_TEST))return true;
    GLint s[4]{};glGetIntegerv(GL_SCISSOR_BOX,s);
    return s[0]<=0&&s[1]<=0&&s[2]>=frame.width&&s[3]>=frame.height;
}
bool readUniform(GLuint p,const char* name,GLenum expected,float* out,unsigned n){
    const GLchar* names[]={name};GLuint index=GL_INVALID_INDEX;
    glGetUniformIndices(p,1,names,&index);
    if(index==GL_INVALID_INDEX)return false;
    GLint type=0;glGetActiveUniformsiv(p,1,&index,GL_UNIFORM_TYPE,&type);
    if(GLenum(type)!=expected)return false;
    GLint loc=glGetUniformLocation(p,name);if(loc<0)return false;
    glGetUniformfv(p,loc,out);
    for(unsigned i=0;i<n;++i)if(!std::isfinite(out[i]))return false;
    return true;
}
void observeCelestial(GLenum primitive,GLsizei count,GLsizei instances){
    // SunMoon material, non-instanced variant from supplied native ESSL.
    // A model center above the horizon is only a celestial candidate.
    if(!frame.gate.cleared||frame.gate.attempted||!settings().postprocess()||
       mode()==Mode::Proof||instances!=1||count<3||count>36||primitive!=GL_TRIANGLES||!current()||!fullTarget())return;
    GLint p=0;glGetIntegerv(GL_CURRENT_PROGRAM,&p);
    if(p<=0||glGetUniformLocation(p,"SunMoonColor")<0||
       glGetUniformLocation(p,"s_SunMoonTexture")<0||
       glGetAttribLocation(p,"a_position")<0||glGetAttribLocation(p,"a_texcoord0")<0)return;
    deferred::Mat4 model{},vp{};
    if(readUniform(p,"u_model[0]",GL_FLOAT_MAT4,model.data(),16)&&
       readUniform(p,"u_viewProj",GL_FLOAT_MAT4,vp.data(),16))
        frame.light.observeCelestial(model,vp);
}
void observeDraw(GLenum mode,GLsizei count,GLsizei instances){
    if(!frame.gate.cleared||frame.gate.terrain||frame.gate.attempted||
       mode!=GL_TRIANGLES||count<6||instances<1||frame.attempts>=512||!current())return;
    ++frame.attempts;
    GLint p=0;glGetIntegerv(GL_CURRENT_PROGRAM,&p);
    if(p<=0||frame.programCount>=frame.programs.size())return;
    for(unsigned i=0;i<frame.programCount;++i)if(frame.programs[i]==GLuint(p))return;
    // Only classify at a compatible target, so a program used earlier on
    // a different target does not prevent its later world observation.
    GLboolean depth=GL_FALSE;glGetBooleanv(GL_DEPTH_WRITEMASK,&depth);
    if(!glIsEnabled(GL_DEPTH_TEST)||!fullTarget())return;
    const bool opaque=depth&&!glIsEnabled(GL_BLEND);
    if(!opaque&&!settings().atmosphere())return;
    // A translucent observation must not suppress a later opaque use of the same program.
    if(opaque)frame.programs[frame.programCount++]=GLuint(p);
    // These public shader reflection names were observed in the prior
    // device logs. This is a terrain candidate, not a native semantic phase.
    for(auto n:{"s_MatTexture","s_LightMapTexture","MeshContext","u_view","u_proj"})
        if(glGetUniformLocation(GLuint(p),n)<0)return;
    if(glGetUniformLocation(GLuint(p),"u_model[0]")<0&&glGetUniformLocation(GLuint(p),"u_model")<0)return;
    for(auto n:{"a_position","a_color0","a_texcoord0","a_texcoord1"})
        if(glGetAttribLocation(GLuint(p),n)<0)return;
    if(opaque){frame.gate.terrainDraw();frame.terrainProgram=GLuint(p);}
    else if(frame.light.camera)return;
    if(settings().postprocess()&&optlevi::engine::android::mode()!=Mode::Proof){
        deferred::Mat4 view{},proj{};std::array<float,4> jitter{};
        if(readUniform(p,"u_view",GL_FLOAT_MAT4,view.data(),16)&&
           readUniform(p,"u_proj",GL_FLOAT_MAT4,proj.data(),16)&&
           readUniform(p,"SubPixelOffset",GL_FLOAT_VEC4,jitter.data(),4))
            frame.light.setCamera(view,proj,jitter[0],jitter[1]);
        std::array<float,4> input{};
        if(readUniform(p,"FogColor",GL_FLOAT_VEC4,input.data(),4)){
            frame.light.fogColor={input[0],input[1],input[2]};
            frame.light.fogValid=std::all_of(input.begin(),input.begin()+3,[](float v){return v>=0&&v<=1;});
        }
        if(readUniform(p,"ViewPositionAndTime",GL_FLOAT_VEC4,input.data(),4)){
            frame.light.nativeTime=input[3];frame.light.timeValid=true;
        }
        if(frame.light.camera)frame.gate.atmosphereDraw();
    }
}
void resetAbsolute(){
    frame.absoluteMatch.reset();frame.absoluteValid=false;frame.matchedWorld=0;
    frame.matchedDimension=-1;frame.terrainProgram=0;frame.cameraAttempts=0;
}
void observeAbsoluteCamera(GLenum primitive,GLsizei count,GLsizei instances){
    if(frame.absoluteValid||!frame.terrainProgram||!frame.light.camera||frame.gate.attempted||
       frame.cameraAttempts>=64||primitive!=GL_TRIANGLES||count<6||instances!=1||!current())return;
    auto sample=nativeworld::latest();if(!sample)return;
    if(frame.matchedWorld!=sample->world){frame.absoluteMatch.reset();frame.matchedWorld=sample->world;}
    ++frame.cameraAttempts;
    GLint p=0;glGetIntegerv(GL_CURRENT_PROGRAM,&p);
    if(GLuint(p)!=frame.terrainProgram||glIsEnabled(GL_BLEND)||!fullTarget())return;
    deferred::Mat4 model{},view{},proj{};
    if(!readUniform(p,"u_model[0]",GL_FLOAT_MAT4,model.data(),16)||
       !readUniform(p,"u_view",GL_FLOAT_MAT4,view.data(),16)||
       !readUniform(p,"u_proj",GL_FLOAT_MAT4,proj.data(),16))return;
    if(view!=frame.light.view)return;
    std::array<float,4> jitter{};
    if(!readUniform(p,"SubPixelOffset",GL_FLOAT_VEC4,jitter.data(),4))return;
    auto actual=proj;actual[8]+=jitter[0];actual[9]-=jitter[1];
    if(actual!=frame.light.projection)return;
    if(frame.absoluteMatch.observe(sample->sample,model,view,proj,frame.absoluteCamera)){
        frame.absoluteValid=true;frame.matchedDimension=sample->dimension;frame.matchedTime=sample->sample.time;
    }
}
void observeClear(GLbitfield mask){
    if(!current()||!fullClear())return;
    if(mask&GL_COLOR_BUFFER_BIT){
        frame.gate.colorClear();frame.light.reset();resetAbsolute();frame.programCount=0;frame.attempts=0;return;
    }
    if(!(mask&GL_DEPTH_BUFFER_BIT))return;
    GLboolean write=GL_FALSE;glGetBooleanv(GL_DEPTH_WRITEMASK,&write);
    if(!write)return;
    // Close the translucent candidate window even if no opaque terrain
    // was visible in this camera direction. Do not reopen on later HUD clears.
    if(frame.gate.cleared&&(frame.gate.terrain||frame.waterAttempts))frame.gate.closeWater();
    deferred::Settings config;
    std::shared_ptr<const shaderpack::Pack> pack;
    {std::lock_guard lock(selectionMu);config=settings();pack=externalPack;}
    auto world=nativeworld::latest();
    const bool atmosphereOnly=config.atmosphere()&&world&&world->world==frame.anchoredWorld&&world->dimension==0&&frame.light.camera;
    if(!frame.gate.takeDepthClear(atmosphereOnly)||!config.postprocess())return;
    std::string error;
    auto light=frame.light.light();
    light.frameTime=frame.frameTime;light.frameTimeCounter=frame.frameTimeCounter;light.frameClockValid=frame.frameClockValid;
    if(frame.absoluteValid&&world&&world->world==frame.matchedWorld&&
       world->dimension==frame.matchedDimension&&
       nativeworld::source::Clock::now()-frame.matchedTime<=std::chrono::milliseconds(150)){
        light.cameraPosition=frame.absoluteCamera.eye;light.absoluteCameraValid=true;
        light.worldGeneration=world->world;light.dimension=world->dimension;
        journal::record("World resources","Absolute camera correlated with two distinct native subchunks; dimension="+std::to_string(light.dimension),true);
    }
    // Once two subchunks establish the exact native camera source, retain
    // a fresh same-world sample through isolated missing chunk matches.
    auto now=nativeworld::source::Clock::now();
    if(world&&frame.anchoredWorld!=world->world)frame.anchoredWorld=0;
    if(light.absoluteCameraValid){
        frame.anchoredWorld=light.worldGeneration;
    }else if(light.cameraValid&&world&&world->world==frame.anchoredWorld&&world->dimension==0&&
             now>=world->sample.time&&now-world->sample.time<=std::chrono::milliseconds(250)){
        light.cameraPosition=world->sample.eye;light.absoluteCameraValid=true;
        light.worldGeneration=world->world;light.dimension=world->dimension;
        journal::record("World resources","Same-world camera source retained across missing subchunk match",true);
    }else{
        journal::record("World resources","Absolute camera unavailable; world clouds skipped",true);
    }
    // Never swap to a camera-relative cloud slab mid-world.
    if(!light.absoluteCameraValid)config.clouds=false;
    // A known non-Overworld dimension is not an atmospheric sky.
    if(world&&world->dimension!=0){config.fog=false;config.clouds=false;}
    frame.lightContinuity.resolve(light,world&&world->dimension==0?world->world:0,frame.light.ambiguous);
    if(config.mode()!=Mode::Proof&&config.mode()!=Mode::JavaProbe){
        if(light.valid){
            auto const& v=light.towardWorld;
            journal::record("Deferred celestial direction","Candidate x="+std::to_string(v[0])+" y="+std::to_string(v[1])+" z="+std::to_string(v[2])+" held="+std::to_string(light.lightHeld),true);
        }else journal::record("Deferred celestial direction",
            "Unavailable; contact fallback, ambient atmosphere if inputs valid (camera="+std::to_string(frame.light.camera)+
            " celestial="+std::to_string(frame.light.celestial)+" ambiguous="+std::to_string(frame.light.ambiguous)+")",true);
    }
    if(frame.renderer.apply(frame.width,frame.height,config.mode(),error,&frame.coverage,config.shadowStrength(),&light,config.quality,config.fog,config.clouds,pack)){
        if(config.mode()==Mode::JavaProbe&&pack)journal::record("JSE","Executed "+pack->name+" deferred/composite="+std::to_string(pack->composite.size())+" final=1",true);
        report("Deferred effects submitted: javaFinalProbe="+std::to_string(config.mode()==Mode::JavaProbe)+
            " directional="+std::to_string(light.valid&&deferred::shadowEnabled(config.mode())&&config.mode()!=Mode::Proof)+
            " scale="+std::to_string(config.quality==1?4:config.quality==2?1:2)+
            " fog="+std::to_string(config.atmosphere()&&config.fog&&light.cameraValid&&light.fogValid)+
            " clouds="+std::to_string(config.atmosphere()&&config.clouds&&light.cameraValid&&light.timeValid));
    }else report("Candidate pre-clear rejected: "+error);
}
void observeWater(GLenum primitive,GLsizei count,GLenum type,const void* offset,GLsizei instances){
    auto config=settings();
    if(!deferred::waterEnabled(config.mode())||!frame.gate.waterOpen()||
       primitive!=GL_TRIANGLES||count<3||!current())return;
    if(!glIsEnabled(GL_BLEND)||!fullTarget())return;
    ++frame.waterAttempts;
    // Multiple-instance native transforms are not yet known. Never
    // guess them. Count omissions separately from coverage.
    if(instances!=1){++frame.waterInstanced;return;}
    GLint program=0;glGetIntegerv(GL_CURRENT_PROGRAM,&program);
    std::string error;
    GLuint* sample=frame.sampleWater&&frame.waterQueryCount<frame.waterQueries.size()?
        &frame.waterQueries[frame.waterQueryCount]:nullptr;
    // No per-frame ordinal or index-count limit: a later water batch is
    // not dropped just because the camera changed the submission order.
    if(frame.water.draw(GLuint(program),count,type,offset,frame.waterPhase,error,sample,config.waterStrength())){
        ++frame.waterDraws;
        if(sample&&*sample)++frame.waterQueryCount;
        else if(frame.sampleWater)++frame.waterQueryUnmeasured;
    }else{
        ++frame.waterRejected;
        if(!error.empty())frame.lastWaterReject=error;
    }
}
using DrawFn=void(*)(GLenum,GLsizei,GLenum,const void*);
using InstFn=void(*)(GLenum,GLsizei,GLenum,const void*,GLsizei);
using ClearFn=void(*)(GLbitfield);
using ArraysFn=void(*)(GLenum,GLint,GLsizei);
DrawFn drawOrig[2]{};InstFn instOrig[2]{};ClearFn clearOrig[2]{};ArraysFn arraysOrig[2]{};
template<unsigned I> void draw(GLenum m,GLsizei c,GLenum t,const void* p){
    Scope scope;drawOrig[I](m,c,t,p);if(scope.outer){observeCelestial(m,c,1);observeDraw(m,c,1);observeAbsoluteCamera(m,c,1);observeWater(m,c,t,p,1);}
}
template<unsigned I> void inst(GLenum m,GLsizei c,GLenum t,const void* p,GLsizei n){
    Scope scope;instOrig[I](m,c,t,p,n);if(scope.outer){observeCelestial(m,c,n);observeDraw(m,c,n);observeAbsoluteCamera(m,c,n);observeWater(m,c,t,p,n);}
}
template<unsigned I> void arrays(GLenum m,GLint first,GLsizei n){
    Scope scope;arraysOrig[I](m,first,n);if(scope.outer)observeCelestial(m,n,1);
}
template<unsigned I> void clear(GLbitfield m){
    Scope scope;if(scope.outer)observeClear(m);clearOrig[I](m);
}
struct Hook {void* target;void* detour;};
std::vector<Hook> hooks;
void* library=nullptr;
bool tried=false;
template<class Fn> unsigned pair(char const* name,Fn (&original)[2],Fn a,Fn b){
    void* targets[]={dlsym(library,name),reinterpret_cast<void*>(eglGetProcAddress(name))};
    Fn detours[]={a,b};unsigned count=0;
    for(unsigned i=0;i<2;++i){
        if(!targets[i]||(i==1&&targets[i]==targets[0]))continue;
        void* trampoline=nullptr;
        if(pl::memory::hook(targets[i],reinterpret_cast<void*>(detours[i]),&trampoline)==0&&trampoline){
            original[i]=reinterpret_cast<Fn>(trampoline);
            hooks.push_back({targets[i],reinterpret_cast<void*>(detours[i])});++count;
        }
    }
    return count;
}
void install(){
    std::lock_guard lock(hookMu);
    if(tried)return;
    tried=true;library=dlopen("libGLESv3.so",RTLD_NOW);
    if(!library){report("GLES library unavailable");return;}
    auto a=pair("glDrawElements",drawOrig,draw<0>,draw<1>);
    auto b=pair("glDrawElementsInstanced",instOrig,inst<0>,inst<1>);
    auto c=pair("glClear",clearOrig,clear<0>,clear<1>);
    auto d=pair("glDrawArrays",arraysOrig,arrays<0>,arrays<1>);
    journal::record("Deferred hooks","draw="+std::to_string(a)+" instanced="+std::to_string(b)+" clear="+std::to_string(c)+" arrays="+std::to_string(d));
    if((!a&&!b)||!c)report("Required public GLES entry points unavailable");
}
}
deferred::Settings settings(){return deferred::Settings::decode(selected.load(std::memory_order_relaxed));}
Mode mode(){return settings().mode();}
namespace {
void store(deferred::Settings s){
    if(!s.valid())return;
    selected.store(s.encode(),std::memory_order_relaxed);
    journal::record("Deferred settings",deferred::serialize(s));
}
auto configPath(){return modmenu::paths::selfDir()/"config"/"deferred-v2.txt";}
}
void setMode(Mode m){
    auto s=settings();s.enabled=m!=Mode::Off;if(s.enabled)s.profile=m;store(s);
}
std::shared_ptr<const shaderpack::Pack> activePack(){
    std::lock_guard lock(selectionMu);return externalPack;
}
void applyPack(deferred::Settings s,std::shared_ptr<const shaderpack::Pack> pack){
    if(!s.valid()||(pack&&!pack->executable()))return;
    std::lock_guard lock(selectionMu);
    externalPack=pack;
    if(pack)s.profile=Mode::JavaProbe;
    store(s);
    // Keep external activation session-local. Imported ZIPs survive restart;
    // do not persist an external mode without its validated source.
    if(pack)return;
    if(!modmenu::writeFileAtomic(configPath(),deferred::serialize(s)))
        journal::record("Deferred settings","Could not save settings file");
}
void applySettings(deferred::Settings s){
    if(!s.valid())return;
    applyPack(s,{});
}
void loadSettings(){
    std::string data;deferred::Settings s;
    if(modmenu::readFile(configPath(),data)&&deferred::parse(data,s))store(s);
    else store(deferred::Settings{});
}
std::string status(){std::lock_guard lock(statusMu);return message;}
void gameSwap(EGLDisplay display,EGLSurface surface){
    auto context=eglGetCurrentContext();
    if(context==EGL_NO_CONTEXT||surface==EGL_NO_SURFACE||eglGetCurrentSurface(EGL_DRAW)!=surface)return;
    if(frame.surface!=surface){frame.gate.reset();frame.light.reset();resetAbsolute();frame.lightContinuity.reset();frame.anchoredWorld=0;}
    if(frame.context!=context){
        frame.renderer.abandon();frame.water.abandon();frame.coverage=0;
        frame.lightContinuity.reset();frame.anchoredWorld=0;resetAbsolute();
        frame.waterQueries.fill(0);frame.waterQueryCount=frame.waterQueryReady=frame.waterQueryHits=frame.waterQueryUnmeasured=0;
        frame.sampleWater=false;frame.gate.reset();frame.context=context;
    }
    frame.surface=surface;
    eglQuerySurface(display,surface,EGL_WIDTH,&frame.width);eglQuerySurface(display,surface,EGL_HEIGHT,&frame.height);
    if(frame.coverage){
        GLuint available=0;glGetQueryObjectuiv(frame.coverage,GL_QUERY_RESULT_AVAILABLE,&available);
        if(available){
            GLuint samples=0;glGetQueryObjectuiv(frame.coverage,GL_QUERY_RESULT,&samples);
            glDeleteQueries(1,&frame.coverage);frame.coverage=0;
            report(samples?"Deferred draw covered native depth pixels":"Deferred draw produced zero covered pixels");
        }
    }
    // A sample frame may span multiple swaps while queries finish.
    // Never block the render thread and never interpret one draw as all water.
    for(unsigned i=0;i<frame.waterQueryCount;++i){
        auto& q=frame.waterQueries[i];if(!q)continue;
        GLuint ready=0;glGetQueryObjectuiv(q,GL_QUERY_RESULT_AVAILABLE,&ready);
        if(!ready)continue;
        GLuint hit=0;glGetQueryObjectuiv(q,GL_QUERY_RESULT,&hit);
        glDeleteQueries(1,&q);q=0;++frame.waterQueryReady;frame.waterQueryHits+=bool(hit);
    }
    if(frame.waterQueryCount&&frame.waterQueryReady==frame.waterQueryCount){
        frame.lastSample="Covered draws="+std::to_string(frame.waterQueryHits)+"/"+std::to_string(frame.waterQueryCount)+
            " unmeasured="+std::to_string(frame.waterQueryUnmeasured);
        frame.waterQueryCount=frame.waterQueryReady=frame.waterQueryHits=frame.waterQueryUnmeasured=0;
    }
    if(deferred::waterEnabled(mode())){
        journal::record("Deferred water frame","Candidates="+std::to_string(frame.waterAttempts)+" submitted="+std::to_string(frame.waterDraws)+
            " rejected="+std::to_string(frame.waterRejected)+" unsupported instances="+std::to_string(frame.waterInstanced)+
            "; "+frame.lastSample+(frame.lastWaterReject.empty()?"":"; last rejection="+frame.lastWaterReject),true);
    }else{
        frame.water.release();
        for(auto& q:frame.waterQueries){if(q)glDeleteQueries(1,&q);q=0;}
        frame.waterQueryCount=frame.waterQueryReady=frame.waterQueryHits=frame.waterQueryUnmeasured=0;
    }
    frame.sampleWater=deferred::waterEnabled(mode())&&!frame.waterQueryCount&&(++frame.frameNumber%60==1);
    auto now=std::chrono::steady_clock::now();
    if(frame.lastWaterTime!=std::chrono::steady_clock::time_point{}){
        const float elapsed=std::chrono::duration<float>(now-frame.lastWaterTime).count();
        frame.waterPhase+=std::min(elapsed,0.1f)*settings().waterSpeed();
        frame.frameTime=std::max(0.f,elapsed);
        frame.frameTimeCounter=std::fmod(frame.frameTimeCounter+frame.frameTime,3600.f);
        frame.frameClockValid=true;
    }
    frame.lastWaterTime=now;
    if(!settings().postprocess()){
        frame.renderer.release();
        if(frame.coverage){glDeleteQueries(1,&frame.coverage);frame.coverage=0;}
    }
    nativeworld::enabled.store(mode()!=Mode::Off);
    if(mode()!=Mode::Off){
        nativeworld::install();
        install();
        if(settings().postprocess()&&!frame.gate.attempted)report(frame.gate.terrain?"Terrain observed; no eligible pre-clear boundary":
            frame.gate.cleared?"Waiting for compatible terrain draw":"Waiting for full native color clear");
        else if(mode()==Mode::Water){
            std::lock_guard lock(statusMu);
            message="Water candidates submitted="+std::to_string(frame.waterDraws)+"; "+frame.lastSample;
        }
    }else{
        frame.lightContinuity.reset();frame.anchoredWorld=0;
        std::lock_guard lock(statusMu);message="Deferred disabled";
    }
    frame.gate.reset();frame.light.reset();resetAbsolute();frame.programCount=0;frame.attempts=0;
    frame.waterAttempts=frame.waterDraws=frame.waterRejected=frame.waterInstanced=0;frame.lastWaterReject.clear();
}
void stop(){
    setMode(Mode::Off);
    nativeworld::stop();
    std::lock_guard lock(hookMu);
    // The preloader owns the lifecycle: remove hooks before module unload.
    // Never delete GPU names from a non-owning EGL context.
    for(auto it=hooks.rbegin();it!=hooks.rend();++it)
        pl::memory::unhook(it->target,it->detour);
    hooks.clear();tried=false;
    if(frame.context!=EGL_NO_CONTEXT&&eglGetCurrentContext()==frame.context){
        frame.renderer.release();frame.water.release();
        if(frame.coverage)glDeleteQueries(1,&frame.coverage);
        for(auto& q:frame.waterQueries)if(q)glDeleteQueries(1,&q);
    }else{frame.renderer.abandon();frame.water.abandon();}
    frame.context=EGL_NO_CONTEXT;frame.coverage=0;frame.waterQueries.fill(0);
    frame.waterQueryCount=frame.waterQueryReady=frame.waterQueryHits=frame.waterQueryUnmeasured=0;
}
}
