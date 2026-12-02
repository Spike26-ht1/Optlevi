#version 120
#include "/lib/nativefx.glsl"
varying vec2 uv;
uniform sampler2D colortex0;
void main(){
    vec3 src=texture2D(colortex0,uv).rgb;
    float lum=max(max(src.r,src.g),src.b);
    vec3 glow=max(src-vec3(0.44),vec3(0.0))*smoothstep(0.39,0.95,lum);
    /* DRAWBUFFERS:1 */
    gl_FragData[0]=vec4(glow,1.0);
}
