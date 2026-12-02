// NativeWorld output grade, matched to explicit development profiles.
#define SATURATION 1.08 // [1.03 1.08 1.12]
#define EXPOSURE 1.00 // [0.99 1.00 1.02]
vec3 labGrade(vec3 color) {
    float luminance = dot(color, vec3(0.2126, 0.7152, 0.0722));
    color = mix(vec3(luminance), color, SATURATION);
    return clamp(color * EXPOSURE, 0.0, 1.0);
}
