#pragma once
#include <array>
#include <algorithm>
#include <cmath>
#include <chrono>
#include "../../world/FrameResources.h"
namespace optlevi::engine::deferred {
using world::Mat4;
using world::Vec3;
inline bool finite(Mat4 const& m){for(float x:m)if(!std::isfinite(x))return false;return true;}
inline bool normalize(Vec3& v){
    double length=std::sqrt(double(v[0])*v[0]+double(v[1])*v[1]+double(v[2])*v[2]);
    if(!std::isfinite(length)||length<1e-5)return false;
    for(float& x:v)x=float(x/length);
    return true;
}
inline bool inverse(Mat4 const& m,Mat4& output){
    if(!finite(m))return false;
    double a[4][8]{};
    for(int r=0;r<4;++r)for(int c=0;c<4;++c){a[r][c]=m[c*4+r];a[r][c+4]=r==c?1:0;}
    for(int c=0;c<4;++c){
        int p=c;for(int r=c+1;r<4;++r)if(std::abs(a[r][c])>std::abs(a[p][c]))p=r;
        if(std::abs(a[p][c])<1e-10)return false;
        for(int k=0;k<8;++k)std::swap(a[p][k],a[c][k]);
        double d=a[c][c];for(double& x:a[c])x/=d;
        for(int r=0;r<4;++r)if(r!=c){double f=a[r][c];for(int k=0;k<8;++k)a[r][k]-=f*a[c][k];}
    }
    for(int r=0;r<4;++r)for(int c=0;c<4;++c)output[c*4+r]=float(a[r][c+4]);
    return finite(output);
}
inline Vec3 direction(Mat4 const& m,Vec3 const& v){
    return {m[0]*v[0]+m[4]*v[1]+m[8]*v[2],
            m[1]*v[0]+m[5]*v[1]+m[9]*v[2],
            m[2]*v[0]+m[6]*v[1]+m[10]*v[2]};
}
inline Mat4 multiply(Mat4 const& a,Mat4 const& b){
    Mat4 c{};for(int i=0;i<4;++i)for(int j=0;j<4;++j)
        for(int k=0;k<4;++k)c[4*i+j]+=a[4*k+j]*b[4*i+k];
    return c;
}
using DirectionalLight=world::FrameResources;
struct LightFrame {
    Mat4 view{},projection{},inverseProjection{},skyVP{};
    Vec3 towardWorld{};
    bool camera=false,celestial=false,ambiguous=false;
    Vec3 fogColor{};float nativeTime=0;bool fogValid=false,timeValid=false;
    void reset(){*this={};}
    bool setCamera(Mat4 v,Mat4 p,float jitterX,float jitterY){
        camera=false;
        if(!finite(v)||!finite(p)||!std::isfinite(jitterX)||!std::isfinite(jitterY))return false;
        // Source-backed OpenGL perspective convention from RenderChunk.
        if(std::abs(p[11]+1.f)>0.001f||std::abs(p[15])>0.001f||
           p[0]<=0||p[5]<=0||p[14]>=0)return false;
        // Rigid camera rotation, no guessed transform.
        for(int i=0;i<3;++i)for(int j=i;j<3;++j){
            float d=0;for(int k=0;k<3;++k)d+=v[i*4+k]*v[j*4+k];
            if(std::abs(d-(i==j?1.f:0.f))>0.02f)return false;
        }
        p[8]+=jitterX;p[9]-=jitterY;
        Mat4 inv{};if(!inverse(p,inv))return false;
        view=v;projection=p;inverseProjection=inv;camera=true;return true;
    }
    // SunMoon vertex source places the celestial quad in sky space using
    // its model transform. Its center is a candidate direction, NOT proof
    // of sun texture identity. Never invent a direction when unavailable.
    bool observeCelestial(Mat4 const& model,Mat4 const& vp){
        if(!finite(model)||!finite(vp)||std::abs(model[15]-1)>0.001f)return false;
        Vec3 p{model[12],model[13],model[14]};
        float radius=std::sqrt(p[0]*p[0]+p[1]*p[1]+p[2]*p[2]);
        if(!std::isfinite(radius)||radius<10.f||radius>10000.f||!normalize(p)||p[1]<=0.02f)return false;
        if(celestial){
            float dot=p[0]*towardWorld[0]+p[1]*towardWorld[1]+p[2]*towardWorld[2];
            if(dot<0.999f)ambiguous=true;
        }else{towardWorld=p;skyVP=vp;celestial=true;}
        return true;
    }
    DirectionalLight light()const{
        DirectionalLight out;
        if(!camera)return out;
        out.projection=projection;out.inverseProjection=inverseProjection;
        out.modelView=view;out.cameraValid=inverse(view,out.inverseModelView);
        out.fogColor=fogColor;out.fogValid=fogValid;
        out.nativeTime=nativeTime;out.timeValid=timeValid;
        if(!out.cameraValid||!celestial||ambiguous)return out;
        // Sky may remove view translation and use a different far plane.
        // Compare normalized X/Y projection rows (orientation and FOV).
        auto pv=multiply(projection,view);
        for(int row=0;row<2;++row){
            Vec3 a{pv[row],pv[4+row],pv[8+row]},b{skyVP[row],skyVP[4+row],skyVP[8+row]};
            if(!normalize(a)||!normalize(b))return out;
            if(a[0]*b[0]+a[1]*b[1]+a[2]*b[2]<0.995f)return out;
        }
        auto dir=direction(view,towardWorld);if(!normalize(dir))return out;
        out.towardView=dir;out.towardWorld=towardWorld;out.valid=true;return out;
    }
};
// Short-lived continuity for a measured direction only. No extrapolation,
// no caching across unknown worlds, ambiguous observations or clock resets.
class LightContinuity {
    using Clock=std::chrono::steady_clock;
    Vec3 direction_{};
    Clock::time_point last_{};
    std::uint64_t world_=0;
    float nativeTime_=0;
public:
    void reset(){*this={};}
    void resolve(DirectionalLight& frame,std::uint64_t world,bool ambiguous,
                 Clock::time_point now=Clock::now()){
        if(!world||!frame.cameraValid||ambiguous||!frame.timeValid){reset();return;}
        if(world_!=world||now<last_||(last_!=Clock::time_point{}&&
           (frame.nativeTime<nativeTime_||frame.nativeTime-nativeTime_>1.f)))reset();
        if(frame.valid){
            direction_=frame.towardWorld;last_=now;world_=world;nativeTime_=frame.nativeTime;
            return;
        }
        if(!world_||last_==Clock::time_point{})return;
        float age=std::chrono::duration<float>(now-last_).count();
        if(age>=0.30f){reset();return;}
        auto v=direction(frame.modelView,direction_);if(!normalize(v)){reset();return;}
        frame.towardWorld=direction_;frame.towardView=v;
        frame.valid=true;frame.lightHeld=true;
        frame.lightWeight=std::clamp((0.30f-age)/0.20f,0.f,1.f);
    }
};

}
