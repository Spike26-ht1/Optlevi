#pragma once
#include "ShaderNativeCameraBridge.h"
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
#endif

namespace modmenu::android::shaderbridge::nativeplayer {
using nativecamera::Clock;
struct Effects {
    std::uintptr_t dimension=0;
    bool observed=false,blindness=false,nightVision=false,darkness=false,conduit=false;
    std::optional<int> hurtTicks;
};
// Known absent effects may provide zero. Active effects require the Java
// transition/pulse functions, which are not represented by native durations alone.
inline bool classify(std::uint32_t id,int duration,Effects& e){
    if(id==0||id>37||duration < -1)return false;
    if(!duration)return true;
    switch(id){
        case 15:e.blindness=true;break;
        case 16:e.nightVision=true;break;
        case 26:e.conduit=true;break;
        case 30:e.darkness=true;break;
        default:break;
    }
    return true;
}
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
