#version 120
#include "/lib/motion.glsl"
attribute vec4 mc_Entity;
uniform float frameTimeCounter;
varying vec2 uv;
varying vec4 tint;
varying vec3 normalView;
varying vec3 worldRelative;
varying vec2 lightUV;
void main(){
    vec4 p=nwMotion(gl_Vertex,mc_Entity.x,frameTimeCounter);
    uv=(gl_TextureMatrix[0]*gl_MultiTexCoord0).xy;
    tint=gl_Color;
    normalView=normalize(gl_NormalMatrix*gl_Normal);
    lightUV=(gl_TextureMatrix[1]*gl_MultiTexCoord1).xy;
    worldRelative=p.xyz;
    gl_Position=gl_ProjectionMatrix*gl_ModelViewMatrix*p;
}
