#version 120
#include "/lib/motion.glsl"
attribute vec4 mc_Entity;
uniform float frameTimeCounter;
varying vec2 uv;
varying vec4 tint;
void main(){
    vec4 p=nwMotion(gl_Vertex,mc_Entity.x,frameTimeCounter);
    uv=(gl_TextureMatrix[0]*gl_MultiTexCoord0).xy;
    tint=gl_Color;
    gl_Position=gl_ProjectionMatrix*gl_ModelViewMatrix*p;
}
