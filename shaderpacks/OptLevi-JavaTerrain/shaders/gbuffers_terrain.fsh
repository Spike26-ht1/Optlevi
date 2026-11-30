#version 120
uniform sampler2D texture;
uniform sampler2D lightmap;
varying vec4 terrainTint;
varying vec2 atlasUV, lightUV;
varying vec3 surfaceNormal;
/* DRAWBUFFERS:0 */
void main() {
    vec4 base = texture2D(texture, atlasUV) * terrainTint;
    vec3 illumination = texture2D(lightmap, lightUV).rgb;
    vec3 n = normalize(surfaceNormal);
    float directional = 0.55 + 0.45 * max(dot(n,normalize(vec3(0.6,1.0,0.25))),0.0);
    vec3 linearColor = max(base.rgb * illumination * directional,vec3(0.0));
    // Deliberately visible warm terrain lighting, computed per real fragment.
    // Not a screen-space overlay; sky, entities and native HUD stay native.
    vec3 color = pow(linearColor,vec3(0.85)) * vec3(1.20,1.04,0.78);
    gl_FragData[0] = vec4(clamp(color,0.0,1.0),base.a);
}
