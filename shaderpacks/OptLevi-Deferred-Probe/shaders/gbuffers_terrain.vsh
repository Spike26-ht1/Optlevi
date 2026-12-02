#version 120
varying vec4 terrainTint;
varying vec2 atlasUV, lightUV;
varying vec3 surfaceNormal;
void main() {
    terrainTint = gl_Color;
    atlasUV = (gl_TextureMatrix[0] * gl_MultiTexCoord0).xy;
    lightUV = (gl_TextureMatrix[1] * gl_MultiTexCoord1).xy;
    surfaceNormal = gl_Normal;
    gl_Position = ftransform();
}
