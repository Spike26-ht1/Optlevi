#pragma once
#include "../world/native/BuildProbe.h"
#include "../world/native/CameraProbe.h"
#include "ShaderDiagnostics.h"
#include <pl/memory/Hook.hpp>
#include <atomic>
namespace optlevi::engine::android::nativeworld {
namespace source=modmenu::android::shaderbridge::nativecamera;
namespace build=modmenu::android::shaderbridge::bedrockbuild;
namespace camera=modmenu::android::shaderbridge::camera;
namespace journal=modmenu::android::shaderdiagnostics;
struct Observation {
    source::Sample sample{};
    std::uint64_t world=0;
    int dimension=-1;
};
inline std::mutex mu;
inline Observation current{};
inline std::uintptr_t levelIdentity=0,dimensionIdentity=0;
inline std::uint64_t generation=0;
inline std::atomic<bool> enabled{false};
using Update=bool(*)(void*,bool,bool);
inline std::atomic<Update> original{nullptr};
inline void* target=nullptr;
inline void*(*localPlayer)(void*)=nullptr;
inline bool(*removed)(void*)=nullptr;
inline int(*dimensionId)(void*)=nullptr;
inline bool attempted=false;
inline void invalidate(){
    std::lock_guard lock(mu);
    if(levelIdentity||dimensionIdentity)++generation;
    levelIdentity=dimensionIdentity=0;current={};
}
inline bool update(void* client,bool a,bool b){
    auto call=original.load(std::memory_order_acquire);
    if(!call)return false;
    bool result=call(client,a,b);
    if(!enabled.load()||!client){invalidate();return result;}
    void* player=localPlayer(client);
    if(!player||removed(player)){invalidate();return result;}
    int dim=dimensionId(player);
    std::uintptr_t level=0,dimension=0,renderer=0,playerRenderer=0,rendererDimension=0,state=0;
    std::array<float,3> pos{};
    auto read=source::readSelf;
    camera::Vec eye{};
    if(!read(reinterpret_cast<std::uintptr_t>(player),0x1f0,&level,sizeof(level))||
       !read(reinterpret_cast<std::uintptr_t>(player),0x1e0,&dimension,sizeof(dimension))||
       !level||!dimension||
       !read(reinterpret_cast<std::uintptr_t>(client),0x1b8,&renderer,sizeof(renderer))||
       !read(renderer,0x430,&playerRenderer,sizeof(playerRenderer))||
       !read(playerRenderer,0x968,&rendererDimension,sizeof(rendererDimension))||rendererDimension!=dimension||
       !source::readRendererEye(reinterpret_cast<void*>(renderer),eye)||
       !read(reinterpret_cast<std::uintptr_t>(player),0x228,&state,sizeof(state))||
       !read(state,0,pos.data(),sizeof(pos))||
       !source::validEye({pos[0],pos[1],pos[2]})||
       std::hypot(eye[0]-pos[0],eye[1]-pos[1],eye[2]-pos[2])>128.0){
        // Failed transient reads are not proof of a dimension transition.
        // Invalidate a known identity change; otherwise let the sample expire.
        std::lock_guard lock(mu);
        if((level&&level!=levelIdentity)||(dimension&&dimension!=dimensionIdentity)){
            ++generation;levelIdentity=dimensionIdentity=0;current={};
        }
        return result;
    }
    std::lock_guard lock(mu);
    if(level!=levelIdentity||dimension!=dimensionIdentity){
        ++generation;levelIdentity=level;dimensionIdentity=dimension;
    }
    current={{eye,source::Clock::now(),generation},generation,dim};
    return result;
}
inline std::optional<Observation> latest(){
    std::lock_guard lock(mu);
    auto now=source::Clock::now();
    if(!current.world||now<current.sample.time||now-current.sample.time>std::chrono::milliseconds(250))return {};
    return current;
}
inline void install(){
    if(attempted)return;
    auto e=build::inspect();
    if(e.status==build::Status::NotLoaded)return;
    attempted=true;
    if(e.status!=build::Status::ExactBuild||!e.clientUpdateAddress||!e.localPlayerAddress||
       !e.actorRemovedAddress||!e.dimensionIdAddress){
        journal::record("World resources","Exact native camera ABI unavailable; relative-only fallback");return;
    }
    localPlayer=reinterpret_cast<decltype(localPlayer)>(e.localPlayerAddress);
    removed=reinterpret_cast<decltype(removed)>(e.actorRemovedAddress);
    dimensionId=reinterpret_cast<decltype(dimensionId)>(e.dimensionIdAddress);
    void* p=reinterpret_cast<void*>(e.clientUpdateAddress),*trampoline=nullptr;
    int rc=pl::memory::hook(p,reinterpret_cast<void*>(update),&trampoline);
    if(rc==0&&trampoline){
        original.store(reinterpret_cast<Update>(trampoline),std::memory_order_release);target=p;
        journal::record("World resources","Exact-build ClientUpdate camera/dimension observer installed");
    }else{
        if(rc==0)pl::memory::unhook(p,reinterpret_cast<void*>(update));
        journal::record("World resources","Native camera observer unavailable");
    }
}
inline void stop(){
    enabled.store(false);invalidate();
    if(target)pl::memory::unhook(target,reinterpret_cast<void*>(update));
    target=nullptr;attempted=false;
}
}
