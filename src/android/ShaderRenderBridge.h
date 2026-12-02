#pragma once
#include <string>
#include <cstdint>

namespace modmenu::android::shaderbridge {
// Install native draw entry hooks, independent of the EGL presentation hook.
// Only the selected game's EGL context is inspected, and only while a pack
// has requested world resources. No unverified render-phase guesses.
bool install();
// Only the 1.26.66.1 exact ELF Build ID is accepted; scoped, observational.
void uninstallRenderLevelObserver();
// Synchronous, outer native draw event on the accepted game EGL context.
// Provider must establish semantic phase and block metadata independently.
// Called before the original draw; never suppresses vanilla. Callback must
// preserve native GL state, must not throw, and have static code lifetime.
struct NativeDrawEvent {
    unsigned program=0,framebuffer=0,mode=0,indexType=0;
    int count=0,instances=1,first=0,baseVertex=0;
    std::uintptr_t indexOffset=0;
    bool indexed=false;
};
using NativeDrawObserver=void(*)(NativeDrawEvent const&) noexcept;
void setNativeDrawObserver(NativeDrawObserver observer);
// Compare-and-exchange ownership; an external adapter cannot replace an
// already registered world provider's callback.
bool compareExchangeNativeDrawObserver(NativeDrawObserver expected,NativeDrawObserver desired);
struct PresentGuard {
    PresentGuard();
    ~PresentGuard();
    PresentGuard(PresentGuard const&)=delete;
    PresentGuard& operator=(PresentGuard const&)=delete;
};
std::string report();
}
