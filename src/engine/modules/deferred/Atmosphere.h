#pragma once
namespace optlevi::engine::deferred {
inline constexpr auto effectsFragment=R"GLSL(#version 330 core
uniform highp sampler2D sceneDepth;
uniform vec2 targetSize;
uniform mat4 projection,inverseProjection;
uniform vec3 towardLight;
layout(location=0) out vec4 effect;
vec3 restoreView(vec2 uv,float depth){
    vec4 q=inverseProjection*vec4(uv*2.0-1.0,depth*2.0-1.0,1.0);
    return q.xyz/q.w;
}
float traceLight(vec2 uv,float depth){
    vec3 receiver=restoreView(uv,depth);
    if(receiver.z>=-0.05||receiver.z < -72.0)return 0.0;
    // Trace toward the observed celestial light in view space. A hit is
    // accepted only near the visible depth surface, not arbitrarily behind it.
    // This is screen-space directional occlusion, not a light-space map.
    for(int i=1;i<=20;++i){
        float f=float(i)/20.0;
        float distance=0.18+12.0*f*f;
        vec3 ray=receiver+towardLight*distance;
        if(ray.z>=-0.05)break;
        vec4 clip=projection*vec4(ray,1.0);
        vec2 q=clip.xy/clip.w*0.5+0.5;
        if(any(lessThanEqual(q,vec2(0.0)))||any(greaterThanEqual(q,vec2(1.0))))break;
        float d=texture(sceneDepth,q).r;
        if(d>=1.0)continue;
        vec3 scene=restoreView(q,d);
        float gap=scene.z-ray.z;
        float thickness=0.12+0.65*f+0.004*abs(ray.z);
        if(gap>0.035&&gap<thickness&&length(scene-receiver)>0.28)return 1.0;
    }
    return 0.0;
}

void main(){
    vec2 uv=gl_FragCoord.xy/targetSize;
    float d=texture(sceneDepth,uv).r;
    effect=vec4(d<1.0?traceLight(uv,d):0.0,0.0,0.0,0.0);
}
)GLSL";
}
