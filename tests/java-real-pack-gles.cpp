// Real, externally supplied Java shaderpack compile/link preflight.
// No third-party shader source is included or emitted by this test.
// It does not claim Minecraft scene execution.
#include <algorithm>
#include <array>
#include <cmath>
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
int main(int argc,char** argv){
    if(argc!=3)return 2;
    EGLDisplay d=eglGetDisplay(EGL_DEFAULT_DISPLAY);
    EGLint major=0,minor=0;
    if(d==EGL_NO_DISPLAY||!eglInitialize(d,&major,&minor)||!eglBindAPI(EGL_OPENGL_ES_API))return 3;
    const EGLint attrs[]={EGL_SURFACE_TYPE,EGL_PBUFFER_BIT,EGL_RENDERABLE_TYPE,0x40,
        EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_ALPHA_SIZE,8,EGL_NONE};
    EGLConfig config{};EGLint found=0;
    if(!eglChooseConfig(d,attrs,&config,1,&found)||!found)return 3;
    const EGLint surfaceAttrs[]={EGL_WIDTH,32,EGL_HEIGHT,32,EGL_NONE};
    const EGLint ctxAttrs[]={EGL_CONTEXT_CLIENT_VERSION,3,EGL_NONE};
    EGLSurface surface=eglCreatePbufferSurface(d,config,surfaceAttrs);
    EGLContext ctx=eglCreateContext(d,config,EGL_NO_CONTEXT,ctxAttrs);
    if(surface==EGL_NO_SURFACE||ctx==EGL_NO_CONTEXT||!eglMakeCurrent(d,surface,surface,ctx))return 3;
    auto pack=optReadPack(argv[1]);std::vector<Pass> passes;std::string error;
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
    auto sources=passes.front().geometryPrograms;
    passes.front().observedWorldTest=true;
    requestPipeline(std::move(passes),"Actual Java pack geometry compile");
    beforeSwap(32,32);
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
    requestDisable();beforeSwap(32,32);
    eglMakeCurrent(d,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);
    eglDestroyContext(d,ctx);eglDestroySurface(d,surface);eglTerminate(d);
    std::cout<<"Real pack linked stages="<<linked<<" failures="<<failures<<" (not a device draw test)\n";
    return failures?1:0;
}
