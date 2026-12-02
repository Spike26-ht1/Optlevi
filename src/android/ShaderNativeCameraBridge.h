#pragma once
#include "ShaderCameraMath.h"
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <optional>
#include <limits>
#include <cstdio>
#include <cstring>
#include <vector>
#include <string>
#include <string_view>
#if defined(__ANDROID__)
#include <fcntl.h>
#include <unistd.h>
#endif

namespace modmenu::android::shaderbridge::nativecamera {
using Clock=std::chrono::steady_clock;
struct Sample { camera::Vec eye{};Clock::time_point time{};std::uint64_t generation=0; };
inline bool validEye(camera::Vec const& eye){
    return std::isfinite(eye[0])&&std::isfinite(eye[1])&&std::isfinite(eye[2])&&
        std::abs(eye[0])<31000000&&std::abs(eye[1])<100000&&std::abs(eye[2])<31000000;
}
class Mailbox {
    std::mutex mu;
    Sample value{};
public:
    void publish(camera::Vec const& eye,Clock::time_point now=Clock::now()){
        std::lock_guard lock(mu);
        if(!validEye(eye)){value.time={};return;}
        value.eye=eye;value.time=now;++value.generation;
    }
    void clear(){std::lock_guard lock(mu);value.time={};}
    std::optional<Sample> latest(Clock::time_point now=Clock::now()){
        std::lock_guard lock(mu);
        if(!value.generation||value.time==Clock::time_point{}||now<value.time||
           now-value.time>std::chrono::milliseconds(150))return {};
        return value;
    }
};
// Only exact-build RenderLevel callbacks may call this. The field offsets
// come from the supplied Immersive Storms 1.26.66.1 Native.hpp/Mod.cpp.
// Read only two small fields, never retain native object pointers. A
// failed/blocked self-read leaves the shader camera unavailable.
#if defined(__ANDROID__)
inline bool readableLocalRange(std::uintptr_t start,std::size_t n){
    struct Range{std::uintptr_t begin,end;};
    struct MappingCache{std::vector<Range> ranges;Clock::time_point loaded{};};
    thread_local MappingCache cache;
    auto now=Clock::now();
    auto contains=[&](){
        for(auto const& r:cache.ranges)if(start>=r.begin&&start<r.end&&n<=r.end-start)return true;
        return false;
    };
    if(now-cache.loaded<std::chrono::milliseconds(100))return contains();
    cache.ranges.clear();cache.loaded=now;
    auto* file=std::fopen("/proc/self/maps","r");if(!file)return false;
    char line[1024];
    while(std::fgets(line,sizeof(line),file)){
        unsigned long long begin=0,end=0;char perms[5]{};
        if(std::sscanf(line,"%llx-%llx %4s",&begin,&end,perms)==3&&perms[0]=='r'&&end>begin)
            cache.ranges.push_back({std::uintptr_t(begin),std::uintptr_t(end)});
    }
    std::fclose(file);return contains();
}
#endif
inline bool readSelf(std::uintptr_t base,std::size_t offset,void* dst,std::size_t n){
#if defined(__ANDROID__)
    if(!base||!dst||!n)return false;
    // Prefer a bounded self-read; when unavailable use only ordinary
    // reads of source-backed callback objects in readable mappings.
    // Never change page permissions or read any other process.
    struct SelfMemory {
        int fd=open("/proc/self/mem",O_RDONLY|O_CLOEXEC);
        ~SelfMemory(){if(fd>=0)close(fd);}
    };
    static SelfMemory mem;
    // Android ARM64 heap pointers may carry a top-byte tag. Kernel file
    // offsets and /proc/self/maps contain untagged virtual addresses.
    // Preserve the original tag for an ordinary in-process memory read.
    constexpr auto maxAddress=std::numeric_limits<std::uintptr_t>::max();
#if defined(__aarch64__)
    constexpr std::uintptr_t addressMask=0x00ffffffffffffffULL;
#else
    constexpr std::uintptr_t addressMask=maxAddress;
#endif
    const auto untagged=base&addressMask;
    if(!untagged||offset>addressMask-untagged||
       n-1>addressMask-(untagged+offset)||offset>maxAddress-base)return false;
    const auto address=untagged+offset;
    const auto taggedAddress=base+offset;
    const auto maxOffset=std::uint64_t(std::numeric_limits<off_t>::max());
    if(mem.fd>=0&&address<=maxOffset&&n-1<=maxOffset-address&&
       pread(mem.fd,dst,n,static_cast<off_t>(address))==static_cast<ssize_t>(n))return true;
    if(!readableLocalRange(address,n))return false;
    // These exact-build fields are already readable in this process.
    // The native callback owns the object lifetime; no permissions changed.
    // Keep the pointer tag for hardware memory-tagging checks.
    std::memcpy(dst,reinterpret_cast<void const*>(taggedAddress),n);return true;
#else
    (void)base;(void)offset;(void)dst;(void)n;return false;
#endif
}
inline bool readRendererEye(void* level,camera::Vec& output){
#if defined(__ANDROID__)
    std::uintptr_t renderer=0;
    std::array<float,3> position{};
    if(!readSelf(reinterpret_cast<std::uintptr_t>(level),0x430,&renderer,sizeof(renderer))||
       !readSelf(renderer,0x614,position.data(),sizeof(position)))return false;
    camera::Vec eye{position[0],position[1],position[2]};
    if(!validEye(eye))return false;
    output=eye;return true;
#else
    (void)level;(void)output;return false;
#endif
}
// Bedrock and Java sometimes use different registry names. Compare
// named biomes, not their edition-dependent numeric runtime IDs.
// Only known vanilla names/aliases are accepted; add-on biomes stay unknown.
inline std::string biomeSymbol(std::string_view name){
    if(name.substr(0,10)=="minecraft:")name.remove_prefix(10);
    static constexpr std::pair<std::string_view,std::string_view> aliases[]={
        {"ice_plains","snowy_plains"},{"ice_plains_spikes","ice_spikes"},
        {"cold_beach","snowy_beach"},{"cold_taiga","snowy_taiga"},
        {"cold_taiga_mutated","snowy_taiga"},{"extreme_hills","windswept_hills"},
        {"extreme_hills_plus_trees","windswept_forest"},{"extreme_hills_mutated","windswept_gravelly_hills"},
        {"stone_beach","stony_shore"},{"mega_taiga","old_growth_pine_taiga"},
        {"redwood_taiga_mutated","old_growth_spruce_taiga"},
        {"mesa","badlands"},{"mesa_bryce","eroded_badlands"},{"mesa_plateau_stone","wooded_badlands"},
        {"swampland","swamp"},{"mushroom_island","mushroom_fields"},
        {"savanna_mutated","windswept_savanna"},{"jungle_edge","sparse_jungle"},
        {"roofed_forest","dark_forest"},{"flower_forest","flower_forest"},
        {"hell","nether_wastes"},{"sky","the_end"}
    };
    for(auto const& a:aliases)if(name==a.first){name=a.second;break;}
    static constexpr std::string_view known[]={
        "grove","frozen_ocean","frozen_river","snowy_plains","snowy_beach","snowy_taiga",
        "ice_spikes","frozen_peaks","jagged_peaks","snowy_slopes","windswept_hills","stony_shore",
        "windswept_forest","windswept_gravelly_hills","taiga","old_growth_spruce_taiga",
        "old_growth_pine_taiga","desert","badlands","wooded_badlands","eroded_badlands",
        "swamp","mangrove_swamp","mushroom_fields","savanna","savanna_plateau","windswept_savanna",
        "jungle","sparse_jungle","bamboo_jungle","soul_sand_valley","crimson_forest","warped_forest",
        "basalt_deltas","nether_wastes","plains","sunflower_plains","forest","birch_forest",
        "old_growth_birch_forest","dark_forest","flower_forest","cherry_grove","meadow",
        "river","beach","ocean","deep_ocean","warm_ocean","lukewarm_ocean","cold_ocean",
        "deep_lukewarm_ocean","deep_cold_ocean","deep_frozen_ocean","dripstone_caves","lush_caves",
        "deep_dark","stony_peaks","pale_garden","the_end"
    };
    for(auto n:known)if(name==n){
        std::string result="BIOME_";
        for(char ch:name)result+=char(ch>='a'&&ch<='z'?ch-'a'+'A':ch);
        return result;
    }
    return {};
}
// Java sky-angle convention, computed from the real game day ticks.
// Tick 6000 is noon (sunAngle=.25), 18000 midnight (.75).
inline float javaSunAngle(int ticks){
    constexpr double pi=3.14159265358979323846;
    double fraction=double(ticks%24000)/24000.0-0.25;
    fraction-=std::floor(fraction);
    double angle=(2.0*fraction+(1.0-std::cos(fraction*pi))*0.5)/3.0+0.25;
    return float(angle-std::floor(angle));
}
inline double circularDifference(double a,double b){
    auto d=std::abs(a-b);return std::min(d,1.0-d);
}
struct Environment {
    std::uintptr_t dimension=0;
    int ticks=0,day=0,moon=0;
    float sunAngle=0,rain=0,thunder=0;
    std::string biome;
};
inline bool environment(int ticks,float nativeAngle,float rain,float lightning,Environment& out){
    if(ticks<0||!std::isfinite(nativeAngle)||nativeAngle<0||nativeAngle>1||
       !std::isfinite(rain)||rain<0||rain>1||!std::isfinite(lightning)||lightning<0||lightning>1)
        return false;
    float angle=javaSunAngle(ticks);
    // The supplied native TimeOfDay sample uses cos(angle*2pi) for
    // daylight (zero at noon). Check the actual native value against
    // the Java tick convention before mapping the celestial uniforms.
    double bedrock=std::fmod(double(nativeAngle)+0.25,1.0);
    if(circularDifference(bedrock,angle)>0.08)return false;
    out.ticks=ticks%24000;out.day=ticks/24000;out.moon=out.day%8;
    out.sunAngle=angle;out.rain=rain;out.thunder=rain*lightning;return true;
}
class EnvironmentMailbox {
    std::mutex mu;
    Environment sample{};
    Clock::time_point time{};
public:
    void publish(Environment const& value){std::lock_guard lock(mu);sample=value;time=Clock::now();}
    void clear(){std::lock_guard lock(mu);time={};sample={};}
    std::optional<Environment> latest(std::uintptr_t dimension){
        std::lock_guard lock(mu);
        if(!dimension||sample.dimension!=dimension||time==Clock::time_point{}||
           Clock::now()-time>std::chrono::milliseconds(250))return {};
        return sample;
    }
};
inline bool chunkOrigin(camera::Vec const& eye,camera::Matrix const& model,camera::Vec& origin){
    if(!validEye(eye))return false;
    for(unsigned i=0;i<16;++i)if(!std::isfinite(model[i]))return false;
    for(unsigned i=0;i<12;++i)if(std::abs(model[i]-(i%5==0?1.0f:0.0f))>1e-5f)return false;
    if(std::abs(model[15]-1)>1e-5f)return false;
    // Bedrock subchunks have a 16-block grid. The absolute eye and GPU
    // camera-relative translation must reconstruct that grid. This is a
    // cross-check, not a method to guess an absolute eye from a matrix.
    for(unsigned i=0;i<3;++i){
        double v=eye[i]+double(model[12+i]);
        double grid=std::round(v/16.0)*16.0;
        if(std::abs(v-grid)>0.125)return false;
        origin[i]=grid;
    }
    return true;
}
class FrameMatch {
    std::optional<Sample> first;
    camera::Vec origin{};
    camera::Matrix view{},projection{};
public:
    void reset(){first.reset();}
    bool observe(Sample const& sample,camera::Matrix const& model,
                 camera::Matrix const& v,camera::Matrix const& p,camera::FrameCamera& out){
        camera::Vec next{};
        camera::FrameCamera checked;
        if(!chunkOrigin(sample.eye,model,next)||!camera::frameCamera(sample.eye,v,p,checked)){
            reset();return false;
        }
        // The view must represent the camera-relative basis (not an
        // absolute-eye translation) for the recovered grid to be coherent.
        for(unsigned i=12;i<15;++i)if(std::abs(v[i])>0.001f){reset();return false;}
        if(!first||first->eye!=sample.eye||view!=v||projection!=p){
            first=sample;origin=next;view=v;projection=p;return false;
        }
        if(next==origin)return false;
        out=checked;return true;
    }
};
}
