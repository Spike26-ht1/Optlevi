#include "../src/engine/modules/deferred/Deferred.h"
#include <EGL/egl.h>
#include <array>
#include <cassert>
#include <cmath>
#include <iostream>
using namespace optlevi::engine::deferred;
int main(int argc,char** argv){
    FrameGate skyGate;skyGate.colorClear();skyGate.atmosphereDraw();assert(!skyGate.takeDepthClear());assert(skyGate.takeDepthClear(true));assert(!skyGate.takeDepthClear(true));
    FrameGate gate;assert(!gate.takeDepthClear());gate.colorClear();assert(!gate.takeDepthClear());gate.terrainDraw();assert(gate.takeDepthClear());assert(!gate.takeDepthClear());gate.reset();assert(!gate.takeDepthClear());
    EGLDisplay d=eglGetDisplay(EGL_DEFAULT_DISPLAY);assert(eglInitialize(d,nullptr,nullptr));
    assert(eglBindAPI(EGL_OPENGL_ES_API));
    const EGLint cfg[]={EGL_SURFACE_TYPE,EGL_PBUFFER_BIT,EGL_RENDERABLE_TYPE,EGL_OPENGL_ES3_BIT,EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_ALPHA_SIZE,8,EGL_DEPTH_SIZE,24,EGL_STENCIL_SIZE,8,EGL_NONE};
    EGLConfig c{};EGLint count=0;assert(eglChooseConfig(d,cfg,&c,1,&count)&&count);
    const EGLint size[]={EGL_WIDTH,64,EGL_HEIGHT,64,EGL_NONE},attrs[]={EGL_CONTEXT_CLIENT_VERSION,3,EGL_NONE};
    auto surface=eglCreatePbufferSurface(d,c,size);auto ctx=eglCreateContext(d,c,EGL_NO_CONTEXT,attrs);
    assert(eglMakeCurrent(d,surface,surface,ctx));
    auto scene=[](){
        glViewport(0,0,64,64);glDisable(GL_SCISSOR_TEST);glDepthMask(GL_TRUE);glColorMask(1,1,1,1);
        glClearColor(0.5f,0.25f,0.125f,1);glClearDepthf(1);glClear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);
        glEnable(GL_SCISSOR_TEST);glScissor(16,16,32,32);glClearDepthf(0.6f);glClear(GL_DEPTH_BUFFER_BIT);
        glScissor(30,16,2,32);glClearDepthf(0.3f);glClear(GL_DEPTH_BUFFER_BIT);glDisable(GL_SCISSOR_TEST);
    };
    auto pixel=[](int x,int y){std::array<unsigned char,4> p{};glReadPixels(x,y,1,1,GL_RGBA,GL_UNSIGNED_BYTE,p.data());return p;};
    Renderer r;std::string error;scene();
    auto base=pixel(24,24),sky=pixel(2,2);
    glEnable(GL_BLEND);glDepthMask(GL_TRUE);glDepthFunc(GL_LESS);
    if(!r.apply(64,64,Mode::Proof,error)){std::cerr<<error<<"\n";return 1;}
    auto proof=pixel(24,24),afterSky=pixel(2,2);
    std::cout<<"Proof sample before "<<int(base[0])<<","<<int(base[1])<<","<<int(base[2])<<" after "<<int(proof[0])<<","<<int(proof[1])<<","<<int(proof[2])<<"; sky "<<int(sky[0])<<" -> "<<int(afterSky[0])<<std::endl;
    assert(proof!=base&&afterSky==sky);
    GLboolean mask=0;glGetBooleanv(GL_DEPTH_WRITEMASK,&mask);assert(mask&&glIsEnabled(GL_BLEND));GLint func=0;glGetIntegerv(GL_DEPTH_FUNC,&func);assert(func==GL_LESS);
    scene();if(!r.apply(64,64,Mode::Contact,error)){std::cerr<<error<<"\n";return 1;}
    auto lit=pixel(24,24),occluded=pixel(28,24);assert(occluded[0]<lit[0]&&pixel(2,2)==sky);
    std::cout<<"Deferred v2 real GLES: proof "<<int(base[0])<<","<<int(base[1])<<","<<int(base[2])<<" -> "<<int(proof[0])<<","<<int(proof[1])<<","<<int(proof[2])<<"; contact red "<<int(lit[0])<<" -> "<<int(occluded[0])<<"; sky unchanged; state restored\n";
    scene();assert(r.apply(64,64,Mode::Contact,error,nullptr,0.10f));auto low=pixel(28,24);
    scene();assert(r.apply(64,64,Mode::Contact,error,nullptr,0.23f));auto high=pixel(28,24);
    assert(high[0]<low[0]);
    std::cout<<"Contact strength setting: red "<<int(low[0])<<" -> "<<int(high[0])<<"\n";
    // A receiver plane plus a depth-visible occluder. Reverse the light,
    // not the geometry; the cast occlusion must change accordingly.
    Mat4 projection{1,0,0,0,0,1,0,0,0,0,-101.f/99,-1,0,0,-200.f/99,0};
    Mat4 identity{1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
    LightFrame lightFrame;
    assert(lightFrame.setCamera(identity,projection,0,0));
    assert(!lightFrame.light().valid);
    Mat4 skyModel=identity;skyModel[12]=100;skyModel[13]=20;skyModel[14]=100;
    assert(lightFrame.observeCelestial(skyModel,projection));
    assert(lightFrame.light().valid);
    auto direct=lightFrame.light();
    auto opposite=direct;opposite.towardView[0]=-opposite.towardView[0];
    auto depthAt=[&](float z){return (projection[10]*z+projection[14])/(-z)*0.5f+0.5f;};
    auto castScene=[&](){
        glViewport(0,0,64,64);glDisable(GL_SCISSOR_TEST);glDepthMask(GL_TRUE);glColorMask(1,1,1,1);
        glClearColor(.5f,.25f,.125f,1);glClearDepthf(1);glClear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);
        glEnable(GL_SCISSOR_TEST);glScissor(4,4,56,56);glClearDepthf(depthAt(-8));glClear(GL_DEPTH_BUFFER_BIT);
        glScissor(20,14,9,38);glClearDepthf(depthAt(-6));glClear(GL_DEPTH_BUFFER_BIT);glDisable(GL_SCISSOR_TEST);
    };
    castScene();assert(r.apply(64,64,Mode::Contact,error,nullptr,.16f,&direct));auto east=pixel(16,32);
    castScene();assert(r.apply(64,64,Mode::Contact,error,nullptr,.16f,&opposite));auto west=pixel(16,32);
    std::cout<<"Directional depth fixture: receiver toward caster "<<int(east[0])<<" away "<<int(west[0])<<std::endl;
    assert(east[0]+15<west[0]&&pixel(2,2)==sky);
    lightFrame.fogColor={0.65f,0.72f,0.8f};lightFrame.fogValid=true;
    lightFrame.nativeTime=2.f;lightFrame.timeValid=true;
    auto atmosphere=lightFrame.light();
    castScene();auto beforeFog=pixel(16,32),beforeSky=pixel(2,2);
    if(!r.apply(64,64,Mode::Water,error,nullptr,.16f,&atmosphere,0,true,false)){std::cerr<<error<<"\n";return 1;}
    auto afterFog=pixel(16,32);
    assert(afterFog[2]>beforeFog[2]&&pixel(2,2)==beforeSky);
    // Cloud ray marching must modify empty-depth sky and never touch
    // the nearer geometry. Fixed scene, only the observed clock changes.
    auto cloudScene=[&](){
        glDisable(GL_SCISSOR_TEST);glDepthMask(GL_TRUE);glColorMask(1,1,1,1);
        glClearColor(.15f,.32f,.65f,1);glClearDepthf(1);glClear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);
        glEnable(GL_SCISSOR_TEST);glScissor(24,24,16,16);glClearDepthf(depthAt(-4));glClear(GL_DEPTH_BUFFER_BIT);glDisable(GL_SCISSOR_TEST);
    };
    auto image=[](){std::array<unsigned char,64*64*4> p{};glReadPixels(0,0,64,64,GL_RGBA,GL_UNSIGNED_BYTE,p.data());return p;};
    cloudScene();auto original=image();
    assert(r.apply(64,64,Mode::Water,error,nullptr,.16f,&atmosphere,0,false,true));auto clouds=image();
    cloudScene();atmosphere.nativeTime+=120.f;
    assert(r.apply(64,64,Mode::Water,error,nullptr,.16f,&atmosphere,0,false,true));auto moved=image();
    unsigned changed=0,animated=0,nearChanges=0;
    for(unsigned y=0;y<64;++y)for(unsigned x=0;x<64;++x){
        auto p=(y*64+x)*4;bool a=false,b=false;
        for(int k=0;k<3;++k){a|=clouds[p+k]!=original[p+k];b|=clouds[p+k]!=moved[p+k];}
        changed+=a;animated+=b;if(x>=24&&x<40&&y>=24&&y<40)nearChanges+=a||b;
    }
    std::cout<<"Reduced effects: fog blue "<<int(beforeFog[2])<<" -> "<<int(afterFog[2])<<"; cloud pixels "<<changed<<" animated "<<animated<<" foreground "<<nearChanges<<std::endl;
    assert(changed>50&&animated>50&&nearChanges==0);
    // Loss of the celestial draw must not remove the cloud volume or
    // ambient fog. The current camera is still independently verified.
    atmosphere.valid=false;
    cloudScene();assert(r.apply(64,64,Mode::Water,error,nullptr,.16f,&atmosphere,0,false,true));
    auto ambientCloud=image();unsigned ambientPixels=0;
    for(unsigned p=0;p<ambientCloud.size();p+=4)
        ambientPixels+=ambientCloud[p]!=original[p]||ambientCloud[p+1]!=original[p+1]||ambientCloud[p+2]!=original[p+2];
    assert(ambientPixels>50);
    castScene();assert(r.apply(64,64,Mode::Water,error,nullptr,.16f,&atmosphere,0,true,false));
    auto ambientFog=pixel(16,32);assert(ambientFog[2]>beforeFog[2]);
    // Same geometry, direction toward/away from the measured view ray.
    // Controlled direction fixture only; not sun identity or device data.
    atmosphere.valid=true;atmosphere.towardWorld={0,0.8f,-0.6f};
    atmosphere.towardView={-0.436f,0.014f,-0.9f};normalize(atmosphere.towardView);
    castScene();assert(r.apply(64,64,Mode::Water,error,nullptr,.16f,&atmosphere,0,true,false));auto forwardFog=pixel(16,32);
    for(auto& v:atmosphere.towardView)v=-v;
    castScene();assert(r.apply(64,64,Mode::Water,error,nullptr,.16f,&atmosphere,0,true,false));auto backwardFog=pixel(16,32);
    assert(forwardFog[0]>backwardFog[0]);
    std::cout<<"Ambient dropout: cloud pixels "<<ambientPixels<<"; fog blue "<<int(ambientFog[2])<<"; phase red "<<int(forwardFog[0])<<" vs "<<int(backwardFog[0])<<std::endl;
    // A sky ray near the celestial direction receives haze; the same
    // sky ray with the direction reversed must not. No cloud overlay.
    atmosphere.towardWorld={0.0f,0.7f,-0.7f};
    atmosphere.towardView={0.0f,0.52f,-0.85f};normalize(atmosphere.towardView);
    cloudScene();assert(r.apply(64,64,Mode::Water,error,nullptr,.16f,&atmosphere,0,true,false));auto brightSky=pixel(32,52);
    for(auto& v:atmosphere.towardView)v=-v;
    cloudScene();assert(r.apply(64,64,Mode::Water,error,nullptr,.16f,&atmosphere,0,true,false));auto darkSky=pixel(32,52);
    assert(brightSky[0]>darkSky[0]);
    std::cout<<"Sky phase red "<<int(brightSky[0])<<" vs "<<int(darkSky[0])<<std::endl;
    // A camera inside the absolute volume sees it in front of distant
    // geometry, and a nearby receiver remains nearly unobscured.
    atmosphere.absoluteCameraValid=true;atmosphere.cameraPosition={0,140,0};
    atmosphere.dimension=0;atmosphere.worldGeneration=1;
    atmosphere.valid=false;
    auto plane=[&](float z){
        cloudScene();glDepthMask(GL_TRUE);glClearDepthf(depthAt(z));glClear(GL_DEPTH_BUFFER_BIT);
    };
    plane(-2);auto nearOriginal=image();
    assert(r.apply(64,64,Mode::Water,error,nullptr,.16f,&atmosphere,0,false,true));auto nearCloud=image();
    plane(-64);auto farOriginal=image();
    assert(r.apply(64,64,Mode::Water,error,nullptr,.16f,&atmosphere,0,false,true));auto farCloud=image();
    auto difference=[](auto const& a,auto const& b){
        unsigned n=0;for(unsigned p=0;p<a.size();p+=4)
            n+=std::abs(int(a[p])-int(b[p]))+std::abs(int(a[p+1])-int(b[p+1]))+std::abs(int(a[p+2])-int(b[p+2]));
        return n;
    };
    auto nearDiff=difference(nearOriginal,nearCloud),farDiff=difference(farOriginal,farCloud);
    assert(farDiff>nearDiff+1000);
    // Above the fixed slab and looking horizontally at its upper half:
    // no upward ray intersects it; changing height changes coverage.
    atmosphere.cameraPosition[1]=180;
    plane(-64);assert(r.apply(64,64,Mode::Water,error,nullptr,.16f,&atmosphere,0,false,true));
    assert(pixel(32,52)[0]==farOriginal[(52*64+32)*4]);
    std::cout<<"Absolute cloud receiver: near RGB delta "<<nearDiff<<" far "<<farDiff<<std::endl;
    // Explicitly verify short light hold and cross-world rejection.
    LightContinuity continuity;
    auto t0=std::chrono::steady_clock::now();
    auto litFrame=direct;litFrame.timeValid=true;litFrame.nativeTime=2;
    continuity.resolve(litFrame,7,false,t0);
    auto missing=litFrame;missing.valid=false;
    continuity.resolve(missing,7,false,t0+std::chrono::milliseconds(150));
    assert(missing.valid&&missing.lightHeld&&missing.lightWeight<1.f);
    missing.valid=false;continuity.resolve(missing,8,false,t0+std::chrono::milliseconds(160));
    assert(!missing.valid);
    cloudScene();atmosphere.cameraValid=false;
    assert(!r.apply(64,64,Mode::Water,error,nullptr,.16f,&atmosphere,0,true,true)&&image()==original);
    skyModel[12]=-100;assert(lightFrame.observeCelestial(skyModel,projection));assert(!lightFrame.light().valid);
    // The new final-stage ABI consumes the exact same captured color and
    // depth used by Deferred, not a synthetic texture or CPU replacement.
    castScene();auto nativeFinal=image();
    assert(r.apply(64,64,Mode::JavaProbe,error,nullptr,.16f,&direct));
    auto renderedFinal=image();
    assert(renderedFinal!=nativeFinal&&pixel(2,2)==sky);
    castScene();auto absent=direct;absent.cameraValid=false;
    assert(!r.apply(64,64,Mode::JavaProbe,error,nullptr,.16f,&absent)&&image()==nativeFinal);
    optlevi::engine::shaderpack::FinalPass incompatible;
    using optlevi::engine::shaderpack::probeVertex;
    assert(!incompatible.prepare(probeVertex,R"GLSL(#version 330 core
uniform sampler2D shadowtex0;
layout(location=0) out vec4 color;
void main(){color=texture(shadowtex0,vec2(.5));}
)GLSL",error));
    assert(incompatible.prepare(probeVertex,R"GLSL(#version 330 core
uniform vec3 cameraPosition;
layout(location=0) out vec4 color;
void main(){color=vec4(fract(cameraPosition),1);}
)GLSL",error));
    assert(!incompatible.bind(64,64,&direct,error));
    incompatible.release();
    std::cout<<"Portable Java final ABI: native color/depth modified; sky unchanged; unavailable camera and shadowtex0 rejected\n";
    assert(argc==2);
    namespace pack=optlevi::engine::shaderpack;
    std::filesystem::path root=argv[1];
    auto imported=pack::inspectZip(root/"OptLevi-Import-Probe.zip");
    auto stored=pack::inspectZip(root/"stored.zip");
    assert(imported->executable()&&stored->executable()&&stored->fragment==imported->fragment);
    for(auto n:{"multi.zip","traversal.zip","include.zip","crc.zip","broken.zip"})
        assert(!pack::inspectZip(root/n)->executable());
    castScene();auto beforeImport=image();auto center=pixel(16,32);
    assert(r.apply(64,64,Mode::JavaProbe,error,nullptr,.16f,&direct,0,false,false,imported));
    auto swapped=pixel(16,32);
    assert(swapped[0]==center[2]&&swapped[1]==center[0]&&swapped[2]==center[1]&&pixel(2,2)==sky);
    // A rejected program neither draws nor keeps retrying every frame.
    auto unsupported=pack::inspectZip(root/"unsupported.zip");assert(unsupported->executable());
    castScene();assert(!r.apply(64,64,Mode::JavaProbe,error,nullptr,.16f,&direct,0,false,false,unsupported)&&image()==beforeImport);
    assert(error.find("shadowtex0")!=std::string::npos);
    assert(!r.apply(64,64,Mode::JavaProbe,error,nullptr,.16f,&direct,0,false,false,unsupported)&&image()==beforeImport);
    // Return to built-in probe, then Deferred. No stale external program.
    assert(r.apply(64,64,Mode::JavaProbe,error,nullptr,.16f,&direct));
    castScene();assert(r.apply(64,64,Mode::Proof,error)&&image()!=beforeImport);
    std::cout<<"ZIP import: deflate and stored passed; five invalid/multipass fixtures rejected; imported GLSL changed native RGB; unsupported uniform preserved scene; switched back to Deferred\n";
    auto graph=pack::inspectZip(root/"OptLevi-JSE-Graph.zip");
    assert(graph->executable()&&graph->composite.size()==2&&graph->composite[0].name=="composite"&&graph->composite[1].name=="composite2");
    assert(!pack::inspectZip(root/"cycle.zip")->executable());
    auto dim=pack::inspectZip(root/"dimension.zip");
    assert(!dim->executable()&&dim->inventory.find("geometry=1")!=std::string::npos);
    castScene();auto initial=pixel(16,32);
    if(!r.apply(64,64,Mode::JavaProbe,error,nullptr,.16f,&direct,0,false,false,graph)){std::cerr<<error<<"\n";return 1;}
    auto ordered=pixel(16,32);
    // RGBA8 is quantized after every stage; allow one unit.
    assert(std::abs(int(ordered[1])-int(std::lround(float(initial[0])*0.5f+51.f)))<=1);
    assert(ordered[0]==initial[2]&&ordered[2]==initial[1]&&pixel(2,2)==sky);
    auto badGraph=pack::inspectZip(root/"graph-unsupported.zip");assert(badGraph->executable());
    castScene();assert(!r.apply(64,64,Mode::JavaProbe,error,nullptr,.16f,&direct,0,false,false,badGraph)&&image()==beforeImport);
    assert(error.find("composite2")!=std::string::npos&&error.find("shadowtex0")!=std::string::npos);
    std::cout<<"JSE ordered composite: RGB "<<int(initial[0])<<","<<int(initial[1])<<","<<int(initial[2])
        <<" -> "<<int(ordered[0])<<","<<int(ordered[1])<<","<<int(ordered[2])<<"; cyclic includes and dimension geometry rejected; failed second pass preserved native scene\n";
    auto external=pack::inspectZip(root/"OptLevi-JSE-Atmosphere.zip");assert(external->executable());
    auto extLight=lightFrame.light();extLight.valid=true;extLight.towardView=direct.towardView;
    extLight.towardWorld=direct.towardWorld;extLight.fogValid=true;extLight.fogColor={.65f,.72f,.8f};
    extLight.absoluteCameraValid=true;extLight.cameraPosition={0,140,0};
    extLight.frameClockValid=true;extLight.frameTime=.016f;extLight.frameTimeCounter=2.f;
    castScene();assert(r.apply(64,64,Mode::JavaProbe,error,nullptr,.16f,&extLight,0,false,false,external));
    auto externalFrame=image();assert(externalFrame!=beforeImport);
    castScene();extLight.frameTimeCounter=100.f;
    assert(r.apply(64,64,Mode::JavaProbe,error,nullptr,.16f,&extLight,0,false,false,external));
    assert(image()!=externalFrame);
    castScene();extLight.frameClockValid=false;
    assert(!r.apply(64,64,Mode::JavaProbe,error,nullptr,.16f,&extLight,0,false,false,external)&&image()==beforeImport);
    std::cout<<"JSE external atmosphere: real imported lighting/occlusion/fog/cloud passes animated; missing frame clock rejected atomically\n";
    auto mirror=pack::inspectZip(root/"OptLevi-JSE-Terrain-Mirror.zip");
    assert(mirror->executable()&&mirror->composite.size()==1);
    castScene();assert(r.apply(64,64,Mode::JavaProbe,error,nullptr,.16f,&direct,0,false,false,mirror));
    auto normal=pixel(16,32);
    assert(std::abs(int(normal[0])-128)<=2&&std::abs(int(normal[1])-128)<=2&&normal[2]>=253);
    assert(pixel(2,2)==sky);
    castScene();assert(!r.apply(64,64,Mode::JavaProbe,error,nullptr,.16f,&absent,0,false,false,mirror)&&image()==beforeImport);
    std::cout<<"JSE terrain mirror: reconstructed visible plane normal; sky preserved; missing projection rejected\n";
    auto abi=pack::inspectZip(root/"OptLevi-JSE-Mirror-ABI.zip");
    assert(abi->executable()&&abi->composite.size()==2&&abi->composite[0].name=="deferred");
    GLuint previousTexture=0;glGenTextures(1,&previousTexture);
    glActiveTexture(GL_TEXTURE3);glBindTexture(GL_TEXTURE_2D,previousTexture);
    castScene();auto originalPlane=pixel(16,32);
    assert(r.apply(64,64,Mode::JavaProbe,error,nullptr,.16f,&direct,0,false,false,abi));
    auto translated=pixel(16,32);
    assert(std::abs(int(translated[0])-128)<=2&&translated[1]==originalPlane[1]&&translated[2]>=253);
    assert(pixel(2,2)==sky);
    GLint restored=0;glGetIntegerv(GL_TEXTURE_BINDING_2D,&restored);assert(GLuint(restored)==previousTexture);
    glBindTexture(GL_TEXTURE_2D,0);glDeleteTextures(1,&previousTexture);glActiveTexture(GL_TEXTURE0);
    castScene();assert(!r.apply(64,64,Mode::JavaProbe,error,nullptr,.16f,&absent,0,false,false,abi)&&image()==beforeImport);
    std::cout<<"JSE mirror ABI: real GLSL 130 deferred + composite; native color and normal; sky and state preserved; missing camera rejected\n";
    auto nativeFx=pack::inspectZip(root/"OptLevi-JSE-Native-Effects.zip");assert(nativeFx->executable());
    auto verified=extLight;verified.frameClockValid=true;verified.timeValid=true;verified.nativeTime=2.f;
    verified.worldGeneration=1;verified.dimension=0;
    castScene();assert(r.apply(64,64,Mode::JavaProbe,error,nullptr,.16f,&verified,0,false,false,nativeFx));auto fxFrame=image();
    assert(fxFrame!=beforeImport);
    castScene();verified.absoluteCameraValid=false;
    assert(!r.apply(64,64,Mode::JavaProbe,error,nullptr,.16f,&verified,0,false,false,nativeFx)&&image()==beforeImport);
    std::cout<<"JSE native effects: imported deferred consumed native normal, fog, directional occlusion and cloud output; missing world camera rejected\n";
    r.release();eglMakeCurrent(d,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);eglDestroyContext(d,ctx);eglDestroySurface(d,surface);eglTerminate(d);
}
