#include "/lib/settings.glsl"
// Geometry-only motion: translated by the Java geometry ABI, never fullscreen.
// IDs originate exclusively from verified block.properties metadata.
vec4 nwMotion(vec4 position, float blockId, float seconds){
    vec3 p=position.xyz;
#ifdef FOLIAGE_WIND
    if(abs(blockId-10500.0)<0.5){
        // Different phase per vertex; low amplitude preserves lightmap UVs.
        float sway=sin(p.x*0.71+p.z*0.38+seconds*1.30);
        float flutter=sin(p.z*1.31-p.x*0.53+seconds*2.12);
        p.x+=0.055*sway+0.015*flutter;
        p.z+=0.038*flutter;
    }
#endif
#ifdef WATER_WAVES
    if(abs(blockId-20000.0)<0.5){
        float a=sin(p.x*0.77+seconds*1.35)*cos(p.z*0.61-seconds*0.83);
        float b=sin((p.x+p.z)*0.37+seconds*1.05);
        p.y+=0.065*a+0.024*b;
    }
#endif
    return vec4(p,position.w);
}
