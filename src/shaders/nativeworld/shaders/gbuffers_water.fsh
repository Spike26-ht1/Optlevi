#version 120
#include "/lib/settings.glsl"
varying vec2 uv;
varying vec4 tint;
varying vec3 normalView;
varying vec3 worldRelative;
varying vec2 lightUV;
uniform sampler2D texture;
uniform float frameTimeCounter;
void main(){
    // Water receives the actual atlas and lightmap; geometry is displaced
    // in the vertex stage only when the verified water block ID is present.
    vec4 water=texture2D(texture,uv)*tint;
    float ripple=0.027*sin(worldRelative.x*1.7+frameTimeCounter*1.8)
                *cos(worldRelative.z*1.4-frameTimeCounter*1.1);
    float light=mix(0.53,1.0,clamp(max(lightUV.x,lightUV.y),0.0,1.0));
    water.rgb=mix(water.rgb,vec3(0.09,0.40,0.56),0.20);
    water.rgb=clamp((water.rgb+vec3(ripple))*light,0.0,1.0);
    /* DRAWBUFFERS:0 */
    gl_FragData[0]=water;
}
