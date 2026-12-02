#version 120
uniform sampler2D texture;
uniform sampler2D lightmap;
varying vec4 terrainTint;
varying vec2 atlasUV, lightUV;
varying vec3 surfaceNormal;
/* DRAWBUFFERS:02 */
void main() {
    vec4 base = texture2D(texture, atlasUV) * terrainTint;
    if (base.a < 0.1) discard;
    vec3 illumination = texture2D(lightmap, lightUV).rgb;
    gl_FragData[0] = vec4(base.rgb * illumination, base.a);
    gl_FragData[1] = vec4(normalize(surfaceNormal) * 0.5 + 0.5, 1.0);
}
