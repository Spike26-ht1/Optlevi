#version 120
#include "/lib/settings.glsl"
varying vec2 uv;
varying vec4 tint;
varying vec3 normalView;
varying vec3 worldRelative;
varying vec2 lightUV;
uniform sampler2D texture;
#ifdef SHADOWS
uniform sampler2DShadow shadowtex0;
uniform mat4 shadowModelView;
uniform mat4 shadowProjection;
#endif
void main(){
    vec4 albedo=texture2D(texture,uv)*tint;
    float ambient=clamp(max(lightUV.x,lightUV.y),0.0,1.0);
    float sun=max(0.0,dot(normalize(normalView),normalize(vec3(0.36,0.89,0.22))));
    float light=mix(0.32,0.82,ambient)+0.18*sun;
#ifdef SHADOWS
    vec4 clip=shadowProjection*shadowModelView*vec4(worldRelative,1.0);
    vec3 coord=clip.xyz/max(clip.w,0.001)*0.5+0.5;
    if(all(greaterThanEqual(coord,vec3(0.0)))&&
       all(lessThanEqual(coord,vec3(1.0)))){
        float visibility=0.0;
        vec2 stepUV=1.0/vec2(textureSize(shadowtex0,0));
        visibility+=shadow2D(shadowtex0,vec3(coord.xy+vec2(-0.5,-0.5)*stepUV,coord.z-0.0018)).r;
        visibility+=shadow2D(shadowtex0,vec3(coord.xy+vec2( 0.5,-0.5)*stepUV,coord.z-0.0018)).r;
        visibility+=shadow2D(shadowtex0,vec3(coord.xy+vec2(-0.5, 0.5)*stepUV,coord.z-0.0018)).r;
        visibility+=shadow2D(shadowtex0,vec3(coord.xy+vec2( 0.5, 0.5)*stepUV,coord.z-0.0018)).r;
        light*=mix(0.56,1.0,visibility*0.25);
    }
#endif
    /* DRAWBUFFERS:01 */
    gl_FragData[0]=vec4(clamp(albedo.rgb*light,0.0,1.0),albedo.a);
    gl_FragData[1]=vec4(normalView*0.5+0.5,1.0);
}
