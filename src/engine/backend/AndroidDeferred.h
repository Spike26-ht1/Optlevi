#pragma once
#include <EGL/egl.h>
#include "../modules/deferred/Deferred.h"
namespace optlevi::engine::android {
void setMode(deferred::Mode mode);
deferred::Settings settings();
void applySettings(deferred::Settings value);
void loadSettings();
std::shared_ptr<const shaderpack::Pack> activePack();
void applyPack(deferred::Settings value,std::shared_ptr<const shaderpack::Pack> pack);
deferred::Mode mode();
std::string status();
void gameSwap(EGLDisplay display,EGLSurface surface);
void stop();
}
