// NativeFX 1.0: screen-space mobile color pipeline (original).
// All effects use actual frame color; no synthetic depth or world normals.
#define FX_BLOOM
#define FX_DETAIL
#define FX_EXPOSURE 1.07 // [1.04 1.07 1.10]
#define FX_SATURATION 1.21 // [1.15 1.21 1.32]
#define FX_CONTRAST 1.15 // [1.10 1.15 1.21]
#define FX_GLOW 0.22 // [0.15 0.22 0.31]
#define FX_VIGNETTE 0.10 // [0.06 0.10 0.15]
vec3 fxGrade(vec3 c){
    float l=dot(c,vec3(0.2126,0.7152,0.0722));
    c=mix(vec3(l),c,FX_SATURATION);
    c=(c-vec3(0.5))*FX_CONTRAST+vec3(0.5);
    float shade=1.0-smoothstep(0.15,0.85,l);
    float sun=smoothstep(0.35,0.93,l);
    c+=vec3(0.012,0.025,0.068)*shade;
    c+=vec3(0.063,0.030,0.002)*sun;
    c=max(c*FX_EXPOSURE,vec3(0.0));
    return clamp(c/(vec3(1.0)+0.08*c),0.0,1.0);
}
