#version 120
const int colortex0Format = RGBA8;
const int colortex2Format = RGBA8;
uniform sampler2D colortex0;
uniform sampler2D colortex2;
uniform sampler2D depthtex0;
varying vec2 texcoord;
/* DRAWBUFFERS:0 */
void main() {
    vec4 base = texture2D(colortex0, texcoord);
    float d = texture2D(depthtex0, texcoord).r;
    if (d >= 0.999999) {
        gl_FragData[0] = base;
        return;
    }
    vec3 normal = normalize(texture2D(colortex2, texcoord).xyz * 2.0 - 1.0);
    float shade = 0.30 + 0.70 * max(dot(normal, vec3(0.0, 0.0, 1.0)), 0.0);
    vec3 lit = base.rgb * shade;
    // A distinct cyan tint makes successful deferred execution obvious.
    vec3 result = mix(lit.bgr, vec3(0.06, 0.80, 1.00), 0.55);
    gl_FragData[0] = vec4(result, base.a);
}
