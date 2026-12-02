#pragma once
#include <algorithm>
#include <string>
#include <string_view>
#include <vector>
namespace modmenu::android::shaderbridge::materialcontract {
enum class Family { Unknown, Terrain, Actor, HandCandidate, Sky, SunMoon, Stars, Clouds, Weather, EndPortal, Cubemap, Count };
struct Reflection {
    std::vector<std::string> uniforms,attributes;
    bool u(std::string_view n)const{return std::find(uniforms.begin(),uniforms.end(),n)!=uniforms.end();}
    bool a(std::string_view n)const{return std::find(attributes.begin(),attributes.end(),n)!=attributes.end();}
};
// Gold Mine V2 compiled ESSL_310 material variants. Positive markers only:
// optimized-out uniforms may leave a variant unclassified. A family is not
// a verified render stage, block/actor identity, or permission to present.
inline Family classify(Reflection const& r){
    if(!r.a("a_position"))return Family::Unknown;
    if(r.u("UVOffsetAndScale")&&r.u("PositionBaseOffset")&&r.u("PositionForwardOffset")&&r.u("Dimensions"))
        return Family::Weather;
    if(r.u("SkyColor")&&r.u("FogColor")&&r.u("u_viewProj"))return Family::Sky;
    if(r.u("CloudColor")&&r.u("DistanceControl"))return Family::Clouds;
    if(r.u("SunMoonColor")||r.u("s_SunMoonTexture"))return Family::SunMoon;
    if(r.u("StarsColor"))return Family::Stars;
    if(r.u("s_ColorTexture")&&r.u("s_ParallaxTexture"))return Family::EndPortal;
    if(r.u("CubemapRotation"))return Family::Cubemap;
    if(r.u("Bones[0]")&&r.a("a_indices")&&r.u("TileLightColor"))return Family::Actor;
    if(r.u("TileLightColor")&&r.u("OverlayColor")&&r.a("a_normal")&&!r.a("a_indices")&&!r.u("Bones[0]"))
        return Family::HandCandidate; // some actor variants optimize out skinning
    if(r.a("a_color0")&&r.a("a_texcoord0")&&r.a("a_texcoord1")&&
       r.u("s_MatTexture")&&r.u("s_LightMapTexture")&&
       ((r.u("MeshContext")&&r.u("u_view")&&r.u("u_proj"))||
        (r.u("u_viewProj")&&r.u("ViewPositionAndTime"))))
        return Family::Terrain;
    return Family::Unknown;
}
inline std::string_view name(Family f){
    switch(f){
        case Family::Terrain:return "RenderChunk";
        case Family::Actor:return "Actor";
        case Family::HandCandidate:return "Hand/rigid actor candidate";
        case Family::Sky:return "Sky";
        case Family::SunMoon:return "SunMoon";
        case Family::Stars:return "Stars";
        case Family::Clouds:return "Clouds";
        case Family::Weather:return "Weather";
        case Family::EndPortal:return "EndPortal";
        case Family::Cubemap:return "Cubemap";
        default:return "Unknown";
    }
}
inline bool modelElement(std::string_view n,int arraySize){
    return arraySize>=1&&arraySize<=4&&(n=="u_model[0]"||n=="u_model");
}
}
