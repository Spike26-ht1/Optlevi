#pragma once
namespace optlevi::engine::deferred {
inline constexpr auto effectsFragment=R"GLSL(#version 330 core
uniform highp sampler2D sceneDepth;
uniform vec2 targetSize;
uniform mat4 projection,inverseProjection;
uniform vec3 towardLight,towardWorld;
uniform mat4 inverseModelView;
uniform int directional,fogEnabled,cloudsEnabled,celestialValid;
uniform float nativeTime,lightWeight;
uniform int absoluteCameraValid;
uniform vec3 cameraPosition;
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

float hash3(vec3 p){
    p=fract(p*0.1031);p+=dot(p,p.yzx+33.33);
    return fract((p.x+p.y)*p.z);
}
float noise3(vec3 p){
    vec3 i=floor(p),f=fract(p);f=f*f*(3.0-2.0*f);
    float a=mix(hash3(i),hash3(i+vec3(1,0,0)),f.x);
    float b=mix(hash3(i+vec3(0,1,0)),hash3(i+vec3(1,1,0)),f.x);
    float c=mix(hash3(i+vec3(0,0,1)),hash3(i+vec3(1,0,1)),f.x);
    float d=mix(hash3(i+vec3(0,1,1)),hash3(i+vec3(1,1,1)),f.x);
    return mix(mix(a,b,f.y),mix(c,d,f.y),f.z);
}
// Camera-relative, world-oriented cloud slab. Absolute world height
// and camera origin are not currently available from native resources.
float density(vec3 p){
    float base=absoluteCameraValid!=0?128.0:26.0;
    float h=clamp((p.y-base)/24.0,0.0,1.0);
    float envelope=smoothstep(0.0,0.24,h)*(1.0-smoothstep(0.55,1.0,h));
    vec3 q=p*vec3(0.048,0.080,0.048)+vec3(mod(nativeTime,4096.0)*0.018,0,0);
    float n=0.74*noise3(q)+0.26*noise3(q*2.07);
    return max(0.0,(n-0.40)*2.8)*envelope;
}
vec2 cloudVolume(vec3 ray,float rayLimit){
    vec3 origin=absoluteCameraValid!=0?cameraPosition:vec3(0.0);
    float bottom=absoluteCameraValid!=0?128.0:26.0;
    float top=bottom+24.0;
    float begin=0.0,end=min(240.0,rayLimit);
    if(abs(ray.y)<0.0001){
        if(origin.y<bottom||origin.y>top)return vec2(0.0);
    }else{
        float a=(bottom-origin.y)/ray.y,b=(top-origin.y)/ray.y;
        begin=max(0.0,min(a,b));end=min(end,max(a,b));
    }
    if(end<=begin)return vec2(0.0);
    float stepLength=(end-begin)/10.0,trans=1.0,luminance=0.0;
    for(int i=0;i<10;++i){
        vec3 p=origin+ray*(begin+(float(i)+0.5)*stepLength);
        float d=density(p);
        float a=1.0-exp(-d*stepLength*0.22);
        float ambient=0.72;
        float directionalLit=0.38+0.62*exp(-density(p+towardWorld*5.0)*2.8);
        float confidence=celestialValid!=0?smoothstep(0.02,0.15,towardWorld.y)*lightWeight:0.0;
        float lit=mix(ambient,directionalLit,confidence);
        luminance+=trans*a*lit;trans*=1.0-a;
        if(trans<0.03)break;
    }
    return vec2(luminance,1.0-trans)*(absoluteCameraValid!=0?1.0:smoothstep(0.06,0.18,ray.y));
}
void main(){
    vec2 uv=gl_FragCoord.xy/targetSize;
    float d=texture(sceneDepth,uv).r;
    bool occupied=d<1.0;
    float shadow=directional!=0&&occupied?traceLight(uv,d):0.0;
    float fog=0.0,scattering=0.0;vec2 cloud=vec2(0.0);
    if(fogEnabled!=0||cloudsEnabled!=0){
        vec3 viewRay=normalize(restoreView(uv,0.98));
        vec3 ray=normalize(mat3(inverseModelView)*viewRay);
        if(fogEnabled!=0&&(occupied||celestialValid!=0)){
            // Sky scattering integrates a bounded path in the atmosphere.
            // The far depth is not a physical sky distance.
            float distance=occupied?min(length(restoreView(uv,d)),120.0):60.0;
            float stepLength=distance/8.0,optical=0.0;
            for(int i=0;i<8;++i){
                vec3 p=ray*(float(i)+0.5)*stepLength;
                float rho=0.014*exp(-max(p.y,0.0)*0.055);
                optical+=rho*stepLength;
            }
            fog=min(0.72,1.0-exp(-optical));
            // Forward scattering: a bounded Henyey-Greenstein phase
            // function, integrated with the same optical depth. Ambient
            // fog survives missing celestial observations. No assumed
            // point light or hidden-caster shadow map.
            if(celestialValid!=0){
                float mu=clamp(dot(viewRay,towardLight),-1.0,1.0);
                const float g=0.55;
                float phase=(1.0-g*g)/pow(max(1.0+g*g-2.0*g*mu,0.001),1.5);
                float confidence=smoothstep(0.02,0.15,towardWorld.y)*lightWeight;
                scattering=fog*clamp(phase/7.7,0.0,1.0)*confidence*smoothstep(0.35,0.95,mu);
            }
        }
        if(cloudsEnabled!=0&&(!occupied||absoluteCameraValid!=0)){
            float rayLimit=occupied?length(restoreView(uv,d)):240.0;
            cloud=cloudVolume(ray,rayLimit);
        }
    }
    // B/A always carry cloud light/opacity, including clouds in front of
    // terrain. G carries terrain fog opacity or directional sky haze.
    effect=vec4(shadow,occupied?fog:scattering,cloud);
}
)GLSL";
}
