#pragma once
#include <array>
namespace optlevi::engine::world {
using Mat4=std::array<float,16>;
using Vec3=std::array<float,3>;
// Observed render-space inputs. Neither absolute camera position nor
// sun/moon identity is established by the current native adapter.
struct FrameResources {
    Mat4 projection{},inverseProjection{};
    Vec3 towardView{};
    bool valid=false;
    Mat4 modelView{},inverseModelView{};
    Vec3 towardWorld{},fogColor{};
    float nativeTime=0;
    bool cameraValid=false,fogValid=false,timeValid=false;
};
}
