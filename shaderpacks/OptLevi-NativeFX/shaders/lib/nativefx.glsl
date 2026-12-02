// NativeFX 1.1: restrained mobile filmic grade over real frame color.
// No invented world normals, material classification, or shadow map.
#define FX_BLOOM
#define FX_DETAIL
#define FX_EXPOSURE 0.99 // [0.97 0.98 0.99 1.00]
#define FX_SATURATION 1.12 // [1.04 1.12 1.18]
#define FX_CONTRAST 1.11 // [1.04 1.11 1.16]
#define FX_GLOW 0.15 // [0.10 0.15 0.20]
#define FX_VIGNETTE 0.06 // [0.00 0.04 0.08]
#define FX_WARMTH 0.45 // [0.15 0.45 0.75]
vec3 fxGrade(vec3 c){
    float l=dot(c,vec3(0.2126,0.7152,0.0722));
    vec3 adjusted=mix(vec3(l),c,FX_SATURATION);
    adjusted=(adjusted-vec3(0.45))*FX_CONTRAST+vec3(0.45);
    // Light-tint grade: cool low luminance and warm highlights.
    // This modifies existing light; it does not create world-space lights.
    float dark=1.0-smoothstep(0.12,0.60,l);
    float bright=smoothstep(0.65,0.97,l);
    adjusted+=FX_WARMTH*(vec3(-0.013,-0.004,0.016)*dark+
                            vec3(0.010,0.002,-0.005)*bright);
    adjusted=max(adjusted*FX_EXPOSURE,vec3(0.0));
    // Compress highlights instead of boosting white desert/sky pixels.
    return clamp(adjusted/(vec3(1.0)+0.075*adjusted),0.0,1.0);
}
