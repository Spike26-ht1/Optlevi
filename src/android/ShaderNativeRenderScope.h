#pragma once
#include <cstdint>
#include "ShaderNativeMaterialContract.h"
namespace modmenu::android::shaderbridge::renderscope {
// Scope evidence is local to the producer thread and its actual EGL
// context. Never use a global 'last actor/hand' on an asynchronous draw.
enum class Role { Unknown, Actor, Hand };
struct Evidence {
    Role role=Role::Unknown;
    std::uintptr_t renderContext=0,eglContext=0;
};
inline thread_local Evidence current;
class Guard {
    Evidence previous;
public:
    Guard(Role role,std::uintptr_t render,std::uintptr_t egl):previous(current){
        // An actor rendered by the first-person hand callback belongs to
        // that hand only if both native render contexts actually agree.
        if(role==Role::Actor&&previous.role==Role::Hand&&render&&
           render==previous.renderContext&&egl==previous.eglContext)role=Role::Hand;
        current={role,render,egl};
    }
    ~Guard(){current=previous;}
    Guard(Guard const&)=delete;Guard& operator=(Guard const&)=delete;
};
inline Role correlate(std::uintptr_t egl,materialcontract::Family family){
    using Family=materialcontract::Family;
    if(!egl||!current.renderContext||egl!=current.eglContext||
       (family!=Family::Actor&&family!=Family::HandCandidate))return Role::Unknown;
    return current.role;
}
inline char const* name(Role role){
    return role==Role::Hand?"hand":role==Role::Actor?"actor":"unassociated";
}
}
