#pragma once
#include "ShaderNativeCameraBridge.h"
#include <array>
#include <optional>
#include <cmath>
#include <algorithm>
#include <cstdint>
namespace modmenu::android::shaderbridge::eyeinputs {
using camera::Vec;
using nativecamera::Clock;
struct Light {
    unsigned block=0,sky=0;
    bool valid()const{return block<=15&&sky<=15;}
    std::array<int,2> java()const{return {int(block)*16,int(sky)*16};}
};
// ARM64 BrightnessPair returns sky in the low byte, block in the high
// byte. The alternate ELF's chunk-light decoder expands the two nibbles
// into this exact layout. Reject out-of-range pairs rather than clamping.
inline std::optional<Light> decodePair(unsigned raw){
    if(raw>0xffffu)return {};
    Light v{(raw>>8)&255u,raw&255u};
    if(!v.valid())return {};
    return v;
}
// A first-person eye is the measured camera only when the native
// perspective and local actor bounds agree. Scripted/free cameras and
// unknown/third-person modes are deliberately not treated as player eyes.
inline bool firstPersonEye(int perspective,Vec const& camera,Vec const& low,Vec const& high){
    if(perspective!=0||!nativecamera::validEye(camera)||
       !nativecamera::validEye(low)||!nativecamera::validEye(high))return false;
    for(unsigned i=0;i<3;++i){
        const double span=high[i]-low[i];
        if(span<=0||span>4||camera[i]<low[i]-0.15||camera[i]>high[i]+0.15)return false;
    }
    return true;
}
struct Sample {
    std::uint64_t world=0;
    Vec camera{};
    std::optional<Vec> eye;
    std::optional<Light> light;
    std::optional<int> medium;
};
inline bool matches(Sample const& s,std::uint64_t world,Vec const& camera){
    if(!world||s.world!=world||!nativecamera::validEye(s.camera)||!nativecamera::validEye(camera))return false;
    // Use only measurements tied to the current validated camera sample.
    return std::hypot(s.camera[0]-camera[0],s.camera[1]-camera[1],s.camera[2]-camera[2])<=0.125;
}
inline std::optional<Vec> relative(Sample const& s,Vec const& camera){
    if(!s.eye||!nativecamera::validEye(*s.eye))return {};
    Vec delta{};
    for(unsigned i=0;i<3;++i)delta[i]=camera[i]-(*s.eye)[i];
    if(std::hypot(delta[0],delta[1],delta[2])>128)return {};
    return delta;
}
// Only identify immersion when native liquid and the renderer medium flag
// agree. A generic boolean alone does not distinguish lava from water.
// Air is recognized only with a positive air/empty-liquid observation.
inline std::optional<int> immersion(unsigned rendererMedium,std::string_view liquid,std::string_view block){
    if(rendererMedium>1)return {};
    auto air=[](std::string_view n){return n=="minecraft:air"||n=="minecraft:cave_air"||n=="minecraft:void_air";};
    if(rendererMedium){
        if(liquid=="minecraft:water"||liquid=="minecraft:flowing_water")return 1;
        if(liquid=="minecraft:lava"||liquid=="minecraft:flowing_lava")return 2;
        if(air(liquid)&&block=="minecraft:powder_snow")return 3;
    }else if(air(liquid)&&air(block))return 0;
    return {};
}
// Bedrock can keep liquid in a secondary layer (waterlogged blocks).
// A measured renderer medium flag is required; conflicting observations
// or an unknown layer are never silently converted to air.
inline std::optional<int> immersionFromLayers(unsigned rendererMedium,
        std::string_view primary,std::string_view extra){
    if(primary.empty()||extra.empty()||rendererMedium>1)return {};
    auto kind=[](std::string_view n){
        if(n=="minecraft:water"||n=="minecraft:flowing_water")return 1;
        if(n=="minecraft:lava"||n=="minecraft:flowing_lava")return 2;
        return 0;
    };
    const int a=kind(primary),b=kind(extra);
    if(a&&b&&a!=b)return {};
    if(rendererMedium){
        if(a||b)return a?a:b;
        return immersion(rendererMedium,extra,primary);
    }
    return immersion(rendererMedium,extra,primary);
}
struct Smoother {
    std::uint64_t world=0;
    Clock::time_point time{};
    std::array<double,2> value{};
    std::optional<std::array<int,2>> update(std::uint64_t generation,Light light,float halfLife,Clock::time_point now){
        if(!generation||!light.valid()||!std::isfinite(halfLife)||halfLife<0||halfLife>36000)return {};
        auto raw=light.java();
        double delta=std::chrono::duration<double>(now-time).count();
        if(world!=generation||time==Clock::time_point{}||delta<0||delta>1.0||halfLife==0){
            value={double(raw[0]),double(raw[1])};
        }else{
            // Iris SmoothedFloat uses half-life units of 0.1 second.
            double keep=std::exp2(-delta/(double(halfLife)*0.1));
            for(unsigned i=0;i<2;++i)value[i]=raw[i]+(value[i]-raw[i])*keep;
        }
        world=generation;time=now;
        return std::array<int,2>{int(value[0]),int(value[1])};
    }
    void clear(){*this={};}
};
}
