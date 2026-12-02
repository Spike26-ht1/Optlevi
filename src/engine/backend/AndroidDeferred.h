#pragma once
#include <EGL/egl.h>
#include "../modules/deferred/Deferred.h"
namespace optlevi::engine::android {
void setMode(deferred::Mode mode);
deferred::Mode mode();
std::string status();
void gameSwap(EGLDisplay display,EGLSurface surface);
void stop();
}
