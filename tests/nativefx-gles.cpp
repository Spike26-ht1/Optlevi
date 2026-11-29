// NativeFX pack in real offscreen GLES3, using the production ZIP loader.
using namespace modmenu::android::shaderworld;
static void check(bool ok,std::string const& why){
    if(!ok){std::cerr<<why<<" | "<<status().message<<"\n";std::exit(1);}
}
static void clearFrame(){
    glBindFramebuffer(GL_FRAMEBUFFER,0);glViewport(0,0,32,32);
    glDisable(GL_SCISSOR_TEST);glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
    glClearColor(0.2f,0.4f,0.6f,1);glClear(GL_COLOR_BUFFER_BIT);
}
static std::array<unsigned char,4> pixel(){
    std::array<unsigned char,4> p{};glBindFramebuffer(GL_FRAMEBUFFER,0);
    glReadPixels(16,16,1,1,GL_RGBA,GL_UNSIGNED_BYTE,p.data());
    check(glGetError()==GL_NO_ERROR,"GLES readback failure");return p;
}
int main(int argc,char** argv){
    check(argc==2,"Missing NativeFX folder");
    EGLDisplay display=eglGetDisplay(EGL_DEFAULT_DISPLAY);
    check(eglInitialize(display,nullptr,nullptr)&&eglBindAPI(EGL_OPENGL_ES_API),"EGL init");
    EGLint attrs[]={EGL_SURFACE_TYPE,EGL_PBUFFER_BIT,EGL_RENDERABLE_TYPE,0x40,
        EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_ALPHA_SIZE,8,EGL_NONE};
    EGLConfig config{};EGLint n=0;check(eglChooseConfig(display,attrs,&config,1,&n)&&n==1,"EGL config");
    EGLint surfaceAttrs[]={EGL_WIDTH,32,EGL_HEIGHT,32,EGL_NONE};
    EGLint contextAttrs[]={EGL_CONTEXT_CLIENT_VERSION,3,EGL_NONE};
    EGLSurface surface=eglCreatePbufferSurface(display,config,surfaceAttrs);
    EGLContext ctx=eglCreateContext(display,config,EGL_NO_CONTEXT,contextAttrs);
    check(eglMakeCurrent(display,surface,surface,ctx),"EGL current");
    std::filesystem::path zip=std::filesystem::path(argv[1])/"OptLevi-NativeFX-1.1.zip";
    check(std::filesystem::is_regular_file(zip),"Missing packed NativeFX ZIP");
    std::string error;
    auto run=[&](std::string const& profile){
        OptPackInfo pack;pack.path=zip;
        std::vector<Pass> passes;
        bool loaded=optBuildJavaPipeline(pack,passes,error,profile);
        check(loaded,profile+" import: "+error);
        check(passes.size()==3,profile+" pass graph incomplete");
        check(passes[0].enabledProbe.find("FX_BLOOM")!=std::string::npos,"Missing bloom profile probe");
        check(passes[0].geometryPrograms.empty(),profile+" fabricated world geometry");
        requestPipeline(std::move(passes),"NativeFX "+profile);
        clearFrame();beforeSwap(32,32);
        check(status().active,profile+" renderer not active: "+status().message);
        return pixel();
    };
    auto mobile=run("MOBILE");
    check(std::abs(int(mobile[0])-51)>5||std::abs(int(mobile[1])-102)>5||
          std::abs(int(mobile[2])-153)>5,"Mobile color grade did not affect backbuffer");
    auto balanced=run("BALANCED");
    check(std::abs(int(balanced[0])-int(mobile[0]))+
          std::abs(int(balanced[1])-int(mobile[1]))+
          std::abs(int(balanced[2])-int(mobile[2]))>4,
          "Bloom/detail profile did not alter rendered pixels");
    auto cinematic=run("CINEMATIC");
    check(std::abs(int(cinematic[0])-int(balanced[0]))+
          std::abs(int(cinematic[1])-int(balanced[1]))+
          std::abs(int(cinematic[2])-int(balanced[2]))>4,
          "Cinematic profile did not alter rendered pixels");
    requestDisable();clearFrame();beforeSwap(32,32);
    auto vanilla=pixel();
    check(std::abs(int(vanilla[0])-51)<=2&&std::abs(int(vanilla[1])-102)<=2&&
          std::abs(int(vanilla[2])-153)<=2,"Shader disable did not restore native frame");
    eglMakeCurrent(display,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);
    eglDestroyContext(display,ctx);eglDestroySurface(display,surface);eglTerminate(display);
    std::cout<<"NativeFX MOBILE/BALANCED/CINEMATIC: ZIP loader, GLES pixels and vanilla fallback OK\n";
}
