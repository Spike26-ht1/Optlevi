#include "AndroidDeferred.h"
#include "ShaderDiagnostics.h"
#include "../modules/deferred/Water.h"
#include <chrono>
#include <pl/memory/Hook.hpp>
#include <dlfcn.h>
#include <array>
#include <atomic>
#include <mutex>
#include <string>
#include <vector>

namespace optlevi::engine::android {
namespace {
using deferred::Mode;
namespace journal=modmenu::android::shaderdiagnostics;
std::atomic<Mode> selected{Mode::Off};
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
    deferred::Renderer renderer;
    deferred::Water water;
    GLuint coverage=0,waterCoverage=0;
    unsigned waterAttempts=0,waterDraws=0;
    unsigned attempts=0,programCount=0;
    std::array<GLuint,48> programs{};
};
thread_local Frame frame;
thread_local unsigned nesting=0;
struct Scope {bool outer;Scope():outer(++nesting==1){}~Scope(){--nesting;}};
bool current(){
    return selected.load(std::memory_order_relaxed)!=Mode::Off&&frame.context!=EGL_NO_CONTEXT&&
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
void observeDraw(GLenum mode,GLsizei count,GLsizei instances){
    if(!current()||!frame.gate.cleared||frame.gate.terrain||frame.gate.attempted||
       mode!=GL_TRIANGLES||count<6||instances<1||frame.attempts>=512)return;
    ++frame.attempts;
    GLint p=0;glGetIntegerv(GL_CURRENT_PROGRAM,&p);
    if(p<=0||frame.programCount>=frame.programs.size())return;
    for(unsigned i=0;i<frame.programCount;++i)if(frame.programs[i]==GLuint(p))return;
    // Only classify at a compatible target, so a program used earlier on
    // a different target does not prevent its later world observation.
    GLboolean depth=GL_FALSE;glGetBooleanv(GL_DEPTH_WRITEMASK,&depth);
    if(!depth||!glIsEnabled(GL_DEPTH_TEST)||glIsEnabled(GL_BLEND)||!fullTarget())return;
    frame.programs[frame.programCount++]=GLuint(p);
    // These public shader reflection names were observed in the prior
    // device logs. This is a terrain candidate, not a native semantic phase.
    for(auto n:{"s_MatTexture","s_LightMapTexture","MeshContext","u_view","u_proj"})
        if(glGetUniformLocation(GLuint(p),n)<0)return;
    if(glGetUniformLocation(GLuint(p),"u_model[0]")<0&&glGetUniformLocation(GLuint(p),"u_model")<0)return;
    for(auto n:{"a_position","a_color0","a_texcoord0","a_texcoord1"})
        if(glGetAttribLocation(GLuint(p),n)<0)return;
    frame.gate.terrainDraw();
}
void observeClear(GLbitfield mask){
    if(!current()||!fullClear())return;
    if(mask&GL_COLOR_BUFFER_BIT){
        frame.gate.colorClear();frame.programCount=0;frame.attempts=0;return;
    }
    if(!(mask&GL_DEPTH_BUFFER_BIT)||!deferred::shadowEnabled(selected.load()))return;
    GLboolean write=GL_FALSE;glGetBooleanv(GL_DEPTH_WRITEMASK,&write);
    if(!write||!frame.gate.takeDepthClear())return;
    std::string error;
    if(frame.renderer.apply(frame.width,frame.height,selected.load(),error,&frame.coverage))
        report("Candidate pre-clear Deferred draw submitted; awaiting sample coverage (not verified semantic phase)");
    else report("Candidate pre-clear rejected: "+error);
}
void observeWater(GLenum primitive,GLsizei count,GLenum type,const void* offset,GLsizei instances){
    if(!deferred::waterEnabled(selected.load())||!current()||!frame.gate.cleared||
       frame.gate.attempted||!frame.gate.terrain||instances!=1||primitive!=GL_TRIANGLES||
       count<3||frame.waterAttempts>=32||frame.waterDraws>=16)return;
    if(!glIsEnabled(GL_BLEND)||!fullTarget())return;
    ++frame.waterAttempts;
    GLint program=0;glGetIntegerv(GL_CURRENT_PROGRAM,&program);
    static const auto start=std::chrono::steady_clock::now();
    const float t=std::chrono::duration<float>(std::chrono::steady_clock::now()-start).count();
    std::string error;
    if(frame.water.draw(GLuint(program),count,type,offset,t,error,&frame.waterCoverage))++frame.waterDraws;
    else if(!error.empty())journal::record("Deferred water",error,true);
}
using DrawFn=void(*)(GLenum,GLsizei,GLenum,const void*);
using InstFn=void(*)(GLenum,GLsizei,GLenum,const void*,GLsizei);
using ClearFn=void(*)(GLbitfield);
DrawFn drawOrig[2]{};InstFn instOrig[2]{};ClearFn clearOrig[2]{};
template<unsigned I> void draw(GLenum m,GLsizei c,GLenum t,const void* p){
    Scope scope;drawOrig[I](m,c,t,p);if(scope.outer){observeDraw(m,c,1);observeWater(m,c,t,p,1);}
}
template<unsigned I> void inst(GLenum m,GLsizei c,GLenum t,const void* p,GLsizei n){
    Scope scope;instOrig[I](m,c,t,p,n);if(scope.outer){observeDraw(m,c,n);observeWater(m,c,t,p,n);}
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
    journal::record("Deferred hooks","draw="+std::to_string(a)+" instanced="+std::to_string(b)+" clear="+std::to_string(c));
    if((!a&&!b)||!c)report("Required public GLES entry points unavailable");
}
}
void setMode(Mode m){
    selected.store(m,std::memory_order_relaxed);
    journal::record("Deferred mode",m==Mode::Off?"Off":m==Mode::Proof?"World proof":m==Mode::Contact?"Contact shadows":m==Mode::Water?"Water motion candidate":"Contact shadows + water candidate");
}
Mode mode(){return selected.load(std::memory_order_relaxed);}
std::string status(){std::lock_guard lock(statusMu);return message;}
void gameSwap(EGLDisplay display,EGLSurface surface){
    auto context=eglGetCurrentContext();
    if(context==EGL_NO_CONTEXT||surface==EGL_NO_SURFACE||eglGetCurrentSurface(EGL_DRAW)!=surface)return;
    if(frame.context!=context){
        frame.renderer.abandon();frame.water.abandon();frame.coverage=frame.waterCoverage=0;frame.gate.reset();frame.context=context;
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
    if(frame.waterCoverage){
        GLuint ready=0;glGetQueryObjectuiv(frame.waterCoverage,GL_QUERY_RESULT_AVAILABLE,&ready);
        if(ready){
            GLuint samples=0;glGetQueryObjectuiv(frame.waterCoverage,GL_QUERY_RESULT,&samples);
            glDeleteQueries(1,&frame.waterCoverage);frame.waterCoverage=0;
            journal::record("Deferred water coverage",samples?"Candidate geometry produced covered pixels":"Candidate geometry had zero covered pixels");
        }
    }
    if(deferred::waterEnabled(mode())){
        journal::record("Deferred water frame","Eligible attempts="+std::to_string(frame.waterAttempts)+" submitted="+std::to_string(frame.waterDraws),true);
    }else{
        frame.water.release();if(frame.waterCoverage){glDeleteQueries(1,&frame.waterCoverage);frame.waterCoverage=0;}
    }
    if(mode()==Mode::Off){
        frame.renderer.release();
        if(frame.coverage){glDeleteQueries(1,&frame.coverage);frame.coverage=0;}
    }else{
        install();
        if(!frame.gate.attempted)report(frame.gate.terrain?"Terrain observed; no eligible pre-clear boundary":
            frame.gate.cleared?"Waiting for compatible terrain draw":"Waiting for full native color clear");
    }
    frame.gate.reset();frame.programCount=0;frame.attempts=0;frame.waterAttempts=frame.waterDraws=0;
}
void stop(){
    setMode(Mode::Off);
    std::lock_guard lock(hookMu);
    // The preloader owns the lifecycle: remove hooks before module unload.
    // Never delete GPU names from a non-owning EGL context.
    for(auto it=hooks.rbegin();it!=hooks.rend();++it)
        pl::memory::unhook(it->target,it->detour);
    hooks.clear();tried=false;
    if(frame.context!=EGL_NO_CONTEXT&&eglGetCurrentContext()==frame.context){
        frame.renderer.release();frame.water.release();
        if(frame.coverage)glDeleteQueries(1,&frame.coverage);
        if(frame.waterCoverage)glDeleteQueries(1,&frame.waterCoverage);
    }else{frame.renderer.abandon();frame.water.abandon();}
    frame.context=EGL_NO_CONTEXT;frame.coverage=frame.waterCoverage=0;
}
}
