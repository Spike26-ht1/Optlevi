#pragma once
#include <array>
#include <cstdint>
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
    std::array<double,3> cameraPosition{};
    std::uint64_t worldGeneration=0;
    int dimension=-1;
    bool absoluteCameraValid=false;
    float lightWeight=1.f;
    bool lightHeld=false;
    // JSE clock: measured monotonic rendered-frame time, not Minecraft day ticks.
    float frameTime=0.f,frameTimeCounter=0.f;
    bool frameClockValid=false;
};
}
