#pragma once
#include "ShaderNativeCameraBridge.h"
#include "ShaderEyeInputs.h"
#include "ShaderNativeMaterialBridge.h"
#if defined(__ANDROID__)
#include <dlfcn.h>
#endif
#include <array>
#include <optional>
#include <cstdint>
#include <mutex>

#if defined(__ANDROID__)
// BedrockTools 1.5.12 (RadiantByte, MIT), pinned EnTT v3.16.0.
// Global component type names and page sizes must match the SDK ABI.
// This is only called by the exact-build local client callback.
#include <entt/entt.hpp>
enum class EntityId : std::uint32_t {};
struct OptLeviEntityTraits {
    using value_type=EntityId;
    using entity_type=std::uint32_t;
    using version_type=std::uint16_t;
    static constexpr std::uint32_t entity_mask=0x3ffff,version_mask=0x3fff;
};
template<> struct entt::entt_traits<EntityId>:entt::basic_entt_traits<OptLeviEntityTraits>{
    static constexpr std::size_t page_size=ENTT_SPARSE_PAGE;
};
// Only the component's vector header and the documented effect record stride
// are needed. No native component pointer escapes the client thread.
struct MobEffectsComponent { std::uintptr_t begin,end,capacity; };
static_assert(sizeof(MobEffectsComponent)==24);
struct ActorEquipmentComponent { std::uintptr_t hand,armor; };
static_assert(sizeof(ActorEquipmentComponent)==16);
#endif

namespace modmenu::android::shaderbridge::nativeplayer {
using nativecamera::Clock;
struct Effects {
    std::uintptr_t dimension=0;
    bool observed=false,blindness=false,nightVision=false,darkness=false,conduit=false;
    std::optional<int> hurtTicks,heldBlockLight,offhandBlockLight;
    bool fullNightVision=false,fullBlindness=false;
    std::optional<int> blindnessTicks;
    eyeinputs::Sample eye;
};
// Known absent effects may provide zero. Active effects require the Java
// transition/pulse functions, which are not represented by native durations alone.
inline bool classify(std::uint32_t id,int duration,Effects& e){
    if(id==0||id>37||duration < -1)return false;
    if(!duration)return true;
    switch(id){
        case 15:e.blindness=true;e.fullBlindness|=duration==-1||duration>=20;
            if(!e.blindnessTicks||duration==-1||(*e.blindnessTicks!=-1&&duration>*e.blindnessTicks))e.blindnessTicks=duration;break;
        case 16:e.nightVision=true;e.fullNightVision|=duration==-1||duration>200;break;
        case 26:e.conduit=true;break;
        case 30:e.darkness=true;break;
        default:break;
    }
    return true;
}
inline std::optional<float> blindnessStrength(Effects const& e){
    if(!e.observed)return {};
    if(!e.blindness)return 0.0f;
    if(!e.blindnessTicks)return {};
    return *e.blindnessTicks==-1?1.0f:std::clamp(float(*e.blindnessTicks)/20.0f,0.0f,1.0f);
}
#if defined(__ANDROID__)
inline std::optional<int> stackEmission(std::uintptr_t stack){
    // BedrockTools Inventory: count=0x22, valid=0x23, item counter=8.
    // NMDK ItemStackBase exposes the block pointer between user data and
    // aux/count. Only accept a nonempty stack's block if its native name
    // and emission both validate; never infer an unknown item's light.
    unsigned char count=0,valid=0;
    std::uintptr_t counter=0,block=0;
    if(!nativecamera::readSelf(stack,0x22,&count,1)||count>127||
       !nativecamera::readSelf(stack,0x23,&valid,1)||valid>1||
       !nativecamera::readSelf(stack,8,&counter,sizeof(counter)))return {};
    if(!count&&!counter)return 0;
    if(!count||!valid||!counter||
       !nativecamera::readSelf(stack,0x18,&block,sizeof(block))||!block||
       nativematerial::blockName(reinterpret_cast<void*>(block)).empty())return {};
    unsigned char emission=0;
    if(!nativecamera::readSelf(block,0xa4,&emission,1)||emission>15)return {};
    return int(emission);
}
inline std::optional<int> carriedEmission(void* player){
    std::uintptr_t table=0,fn=0;
    if(!nativecamera::readSelf(reinterpret_cast<std::uintptr_t>(player),0,&table,sizeof(table))||
       !nativecamera::readSelf(table,78*sizeof(void*),&fn,sizeof(fn))||!fn)return {};
    Dl_info info{};
    if(!dladdr(reinterpret_cast<void*>(fn),&info)||!info.dli_fname||
       std::string_view(info.dli_fname).find("libminecraftpe.so")==std::string_view::npos)return {};
    using GetCarried=void*(*)(void*);
    return stackEmission(reinterpret_cast<std::uintptr_t>(reinterpret_cast<GetCarried>(fn)(player)));
}
inline std::optional<int> offhandEmission(entt::basic_registry<EntityId> const& ecs,EntityId entity){
    auto* equipment=ecs.try_get<ActorEquipmentComponent>(entity);
    if(!equipment)return {};
    std::uintptr_t hand=0,begin=0,end=0;
    if(!nativecamera::readSelf(reinterpret_cast<std::uintptr_t>(equipment),0,&hand,sizeof(hand))||
       !nativecamera::readSelf(hand,0x140,&begin,sizeof(begin))||
       !nativecamera::readSelf(hand,0x148,&end,sizeof(end))||
       !begin||end<begin||(end-begin)%0x98||(end-begin)/0x98<2||(end-begin)/0x98>64)return {};
    return stackEmission(begin+0x98);
}
#endif
inline Effects sample(void* player,std::uintptr_t dimension){
    Effects e;e.dimension=dimension;
#if defined(__ANDROID__)
    if(!player||!dimension)return e;
    const auto base=reinterpret_cast<std::uintptr_t>(player);
    int hurt=0;
    if(nativecamera::readSelf(base,0x1b4,&hurt,sizeof(hurt))&&hurt>=0&&hurt<=100)e.hurtTicks=hurt;
    // Actor::mEntityContext=8; references are native pointer-sized fields.
    std::uintptr_t registry=0;
    EntityId entity{};
    if(!nativecamera::readSelf(base,0x10,&registry,sizeof(registry))||
       !nativecamera::readSelf(base,0x18,&entity,sizeof(entity))||!registry)return e;
    std::uintptr_t probe=0;
    if(!nativecamera::readSelf(registry,0,&probe,sizeof(probe)))return e;
    const auto& ecs=*reinterpret_cast<entt::basic_registry<EntityId> const*>(registry);
    if(!ecs.valid(entity))return e;
    e.heldBlockLight=carriedEmission(player);e.offhandBlockLight=offhandEmission(ecs,entity);
    auto* component=ecs.try_get<MobEffectsComponent>(entity);
    if(!component)return e;
    MobEffectsComponent range{};
    if(!nativecamera::readSelf(reinterpret_cast<std::uintptr_t>(component),0,&range,sizeof(range)))return e;
    if(!range.begin&&!range.end&&!range.capacity){e.observed=true;return e;}
    constexpr std::size_t stride=0xa0;
    if(!range.begin||range.end<range.begin||range.capacity<range.end||
       (range.end-range.begin)%stride||(range.capacity-range.begin)%stride||
       (range.end-range.begin)/stride>64||(range.capacity-range.begin)/stride>256)return e;
    for(auto ptr=range.begin;ptr<range.end;ptr+=stride){
        struct Raw {std::uint32_t id;std::int32_t duration;} raw{};
        if(!nativecamera::readSelf(ptr,0,&raw,sizeof(raw))||!classify(raw.id,raw.duration,e))return e;
    }
    e.observed=true;
#else
    (void)player;
#endif
    return e;
}
class Mailbox {
    std::mutex mu;
    Effects value{};
    Clock::time_point updated{};
public:
    void publish(Effects const& e){std::lock_guard lock(mu);value=e;updated=Clock::now();}
    void clear(){std::lock_guard lock(mu);value={};updated={};}
    std::optional<Effects> latest(std::uintptr_t dimension){
        std::unique_lock lock(mu,std::try_to_lock);
        if(!lock.owns_lock()||!dimension||dimension!=value.dimension||updated==Clock::time_point{}||
           Clock::now()-updated>std::chrono::milliseconds(250))return {};
        return value;
    }
};
}
