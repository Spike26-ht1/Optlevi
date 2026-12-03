#pragma once
namespace optlevi::engine::deferred {
// RGB encodes visible view-space normal; alpha is validity, not material ID.
inline constexpr auto mirrorFragment=R"GLSL(#version 330 core
uniform highp sampler2D sceneDepth;
uniform mat4 inverseProjection;
layout(location=0) out vec4 normalOut;
vec3 pos(ivec2 p,float d){
 vec2 uv=(vec2(p)+0.5)/vec2(textureSize(sceneDepth,0));
 vec4 q=inverseProjection*vec4(uv*2.0-1.0,d*2.0-1.0,1.0);return q.xyz/q.w;
}
vec3 neighbor(ivec2 p,vec3 center){
 ivec2 size=textureSize(sceneDepth,0);
 if(any(lessThan(p,ivec2(0)))||any(greaterThanEqual(p,size)))return vec3(0);
 float d=texelFetch(sceneDepth,p,0).r;if(d>=1.0)return vec3(0);
 vec3 delta=pos(p,d)-center;
 return abs(delta.z)>max(0.12,abs(center.z)*0.025)?vec3(0):delta;
}
void main(){
 ivec2 p=ivec2(gl_FragCoord.xy);float d=texelFetch(sceneDepth,p,0).r;
 normalOut=vec4(0.5,0.5,0.5,0);if(d>=1.0)return;
 vec3 center=pos(p,d);
 vec3 a=neighbor(p+ivec2(1,0),center),b=neighbor(p-ivec2(1,0),center);
 vec3 c=neighbor(p+ivec2(0,1),center),e=neighbor(p-ivec2(0,1),center);
 if(dot(a,a)<1e-10||(dot(b,b)>1e-10&&abs(b.z)<abs(a.z)))a=-b;
 if(dot(c,c)<1e-10||(dot(e,e)>1e-10&&abs(e.z)<abs(c.z)))c=-e;
 vec3 n=cross(a,c);if(dot(n,n)<1e-12)return;
 normalOut=vec4(normalize(n)*0.5+0.5,1);
}
)GLSL";
}
