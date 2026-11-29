#version 120
#include "/lib/nativefx.glsl"
varying vec2 uv;
uniform sampler2D colortex1;
void main(){
    vec2 stepUV=1.0/vec2(textureSize(colortex1,0));
    vec3 sum=texture2D(colortex1,uv).rgb*0.28;
    sum+=texture2D(colortex1,uv+vec2(stepUV.x,0.0)).rgb*0.17;
    sum+=texture2D(colortex1,uv-vec2(stepUV.x,0.0)).rgb*0.17;
    sum+=texture2D(colortex1,uv+vec2(0.0,stepUV.y)).rgb*0.14;
    sum+=texture2D(colortex1,uv-vec2(0.0,stepUV.y)).rgb*0.14;
    sum+=texture2D(colortex1,uv+stepUV).rgb*0.05;
    sum+=texture2D(colortex1,uv-stepUV).rgb*0.05;
    /* DRAWBUFFERS:2 */
    gl_FragData[0]=vec4(sum,1.0);
}
