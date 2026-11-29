#version 120
#include "/lib/nativefx.glsl"
varying vec2 uv;
uniform sampler2D colortex0;
#ifdef FX_BLOOM
uniform sampler2D colortex2;
#endif
#ifdef FX_DETAIL
uniform float viewWidth;
uniform float viewHeight;
#endif
void main(){
    vec3 c=texture2D(colortex0,uv).rgb;
#ifdef FX_DETAIL
    vec2 pixel=1.0/vec2(viewWidth,viewHeight);
    vec3 nearby=(texture2D(colortex0,uv+vec2(pixel.x,0.0)).rgb+
                 texture2D(colortex0,uv-vec2(pixel.x,0.0)).rgb+
                 texture2D(colortex0,uv+vec2(0.0,pixel.y)).rgb+
                 texture2D(colortex0,uv-vec2(0.0,pixel.y)).rgb)*0.25;
    c=clamp(c+0.12*(c-nearby),0.0,1.0);
#endif
    c=fxGrade(c);
#ifdef FX_BLOOM
    c+=FX_GLOW*texture2D(colortex2,uv).rgb;
#endif
    vec2 v=uv*2.0-1.0;
    c*=1.0-FX_VIGNETTE*clamp(dot(v,v)*0.52,0.0,1.0);
    gl_FragColor=vec4(clamp(c,0.0,1.0),1.0);
}
