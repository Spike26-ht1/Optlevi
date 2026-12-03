#pragma once
#include <GLES3/gl3.h>
#include <string>
#include "Settings.h"
#include "DirectionalLight.h"
#include "../../shaderpack/FinalPass.h"
#include "../../shaderpack/ZipPack.h"
namespace optlevi::engine::deferred {

// Owns GPU resources in one current GLES context. Caller must abandon
// names on context loss and release only with their original context.
class Renderer {
    GLuint program_=0, vao_=0, fbo_=0, color_=0, depth_=0;
    shaderpack::FinalPass javaFinal_;
    std::vector<std::unique_ptr<shaderpack::FinalPass>> composites_;
    GLuint pingFbo_[2]{},pingColor_[2]{};
    GLuint mirrorProgram_=0,mirrorFbo_=0,mirrorNormal_=0;
    int mirrorW_=0,mirrorH_=0;
    bool prepareMirror(int w,int h,std::string& error);
    int pingW_=0,pingH_=0;
    bool preparePing(int w,int h,std::string& error);
    std::shared_ptr<const shaderpack::Pack> finalSource_;
    std::string finalFailure_;
    bool finalAttempted_=false;
    GLuint effectsProgram_=0,effectsFbo_=0,effects_=0;
    int effectsW_=0,effectsH_=0;
    int width_=0,height_=0,stencil_=0;
    bool prepareEffects(int w,int h,std::string& error);
    bool prepare(int width,int height,int stencil,std::string& error);
public:
    Renderer()=default;
    Renderer(Renderer const&)=delete;
    Renderer& operator=(Renderer const&)=delete;
    void release();
    void abandon();
    // Explicit native default framebuffer boundary, single-sample D24.
    // Color and depth are copied into owned textures; only occupied depth
    // pixels are written back, and native depth is never modified.
    bool apply(int width,int height,Mode mode,std::string& error,GLuint* coverage=nullptr,float strength=0.16f,DirectionalLight const* light=nullptr,unsigned quality=0,bool fog=false,bool clouds=false,std::shared_ptr<const shaderpack::Pack> pack={});
};
struct FrameGate {
    bool cleared=false,terrain=false,attempted=false,waterClosed=false,atmosphere=false;
    void reset(){*this={};}
    void colorClear(){cleared=true;terrain=false;atmosphere=false;}
    bool waterOpen()const{return cleared&&!waterClosed&&!attempted;}
    void closeWater(){waterClosed=true;}
    void terrainDraw(){if(cleared&&!attempted)terrain=true;}
    void atmosphereDraw(){if(cleared&&!attempted)atmosphere=true;}
    bool takeDepthClear(bool allowAtmosphere=false){
        if(!cleared||(!terrain&&!(allowAtmosphere&&atmosphere))||attempted)return false;
        attempted=true;return true;
    }
};
}
