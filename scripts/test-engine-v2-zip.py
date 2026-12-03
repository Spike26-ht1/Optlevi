#!/usr/bin/env python3
from pathlib import Path
import sys, zipfile
out=Path(sys.argv[1])
out.mkdir(parents=True,exist_ok=True)
v="""#version 330 core
void main(){
    vec2 p=vec2(float((gl_VertexID<<1)&2),float(gl_VertexID&2));
    gl_Position=vec4(p*2.0-1.0,0.0,1.0);
}
"""
f="""#version 330 core
uniform sampler2D colortex0;
uniform highp sampler2D depthtex0;
uniform float viewWidth,viewHeight;
layout(location=0) out vec4 color;
void main(){
    vec2 uv=gl_FragCoord.xy/vec2(viewWidth,viewHeight);
    if(texture(depthtex0,uv).r>=1.0)discard;
    vec3 c=texture(colortex0,uv).rgb;
    color=vec4(c.b,c.r,c.g,1.0);
}
"""
def make(name,entries,compression=zipfile.ZIP_DEFLATED):
    with zipfile.ZipFile(out/name,"w",compression=compression) as z:
        for n,data in entries:z.writestr(n,data)
pair=[("shaders/final.vsh",v),("shaders/final.fsh",f)]
make("OptLevi-Import-Probe.zip",pair)
make("stored.zip",[("wrapper/"+n,d) for n,d in pair],zipfile.ZIP_STORED)
make("multi.zip",pair+[("shaders/gbuffers_terrain.vsh",v)])
make("traversal.zip",pair+[("../outside",b"x")])
make("include.zip",[(pair[0][0],v),(pair[1][0],f.replace("void main()", '#include "/lib/x.glsl"\nvoid main()'))])
make("unsupported.zip",[(pair[0][0],v),(pair[1][0],f.replace("colortex0","shadowtex0"))])
b=bytearray((out/"stored.zip").read_bytes())
i=b.index(b"#version");b[i]=ord("!")
(out/"crc.zip").write_bytes(b)
(out/"broken.zip").write_bytes(b"PK\x03\x04broken")

# Deliberately non-commutative passes: 0.5 * red, then add 0.2, then
# rotate RGB in final. Tests compare actual GPU output against this order.
lib="""vec3 shade(vec3 c){return vec3(c.r*0.5,c.g,c.b);}
"""
composite="""#version 330 core
uniform sampler2D colortex0;
uniform float viewWidth,viewHeight;
layout(location=0) out vec4 color;
#include "/lib/light.glsl"
void main(){vec3 c=texture(colortex0,gl_FragCoord.xy/vec2(viewWidth,viewHeight)).rgb; color=vec4(shade(c),1.0);}
"""
composite2="""#version 330 core
uniform sampler2D colortex0;
uniform float viewWidth,viewHeight;
layout(location=0) out vec4 color;
void main(){vec3 c=texture(colortex0,gl_FragCoord.xy/vec2(viewWidth,viewHeight)).rgb; color=vec4(c+vec3(0.2,0.0,0.0),1.0);}
"""
graph=pair+[("shaders/composite.vsh",v),("shaders/composite.fsh",composite),
            ("shaders/composite2.vsh",v),("shaders/composite2.fsh",composite2),("shaders/lib/light.glsl",lib)]
make("OptLevi-JSE-Graph.zip",graph)
make("cycle.zip",[(n,'#include "/lib/light.glsl"\n'+d if n.endswith("light.glsl") else d) for n,d in graph])
make("graph-unsupported.zip",[(n,d.replace("colortex0","shadowtex0") if n.endswith("composite2.fsh") else d) for n,d in graph])
make("dimension.zip",[("shaders/world0/"+n.split("/")[-1],d) for n,d in pair]+[("shaders/world0/gbuffers_terrain.vsh",v)])
# Original experimental external lighting + depth shadow and cloud code.
# It is not a BSL port; no material ID or shadow map is manufactured.
light="""#version 330 core
uniform sampler2D colortex0;
uniform highp sampler2D depthtex0;
uniform mat4 gbufferProjectionInverse,gbufferProjection;
uniform vec3 optleviLightDirection,fogColor;
uniform float viewWidth,viewHeight;
layout(location=0) out vec4 color;
vec3 view(vec2 uv,float z){
 vec4 p=gbufferProjectionInverse*vec4(uv*2.0-1.0,z*2.0-1.0,1.0);return p.xyz/p.w;
}
void main(){
 vec2 uv=gl_FragCoord.xy/vec2(viewWidth,viewHeight);
 vec3 base=texture(colortex0,uv).rgb;
 float depth=texture(depthtex0,uv).r;
 if(depth>=1.0){color=vec4(base,1);return;}
 vec3 p=view(uv,depth), L=normalize(optleviLightDirection);
 float occlusion=0.0;
 for(int i=1;i<=8;++i){
   vec3 q=p+L*(0.2+float(i)*0.42);
   if(q.z>=-0.05)break;
   vec4 clip=gbufferProjection*vec4(q,1);
   vec2 st=clip.xy/clip.w*0.5+0.5;
   if(any(lessThan(st,vec2(0)))||any(greaterThan(st,vec2(1))))break;
   float d=texture(depthtex0,st).r;
   if(d<1.0){float delta=view(st,d).z-q.z;if(delta>0.05&&delta<0.65){occlusion=1.0;break;}}
 }
 vec3 shaded=base*(1.0-occlusion*0.28);
 float fog=1.0-exp(-length(p)*0.011);
 color=vec4(mix(shaded,fogColor,min(fog,0.55)),1);
}
"""
cloud="""#version 330 core
uniform sampler2D colortex0;
uniform highp sampler2D depthtex0;
uniform mat4 gbufferProjectionInverse,gbufferModelViewInverse;
uniform vec3 cameraPosition;
uniform float frameTimeCounter,viewWidth,viewHeight;
layout(location=0) out vec4 color;
float density(vec3 p){
 vec2 q=p.xz*0.045+vec2(frameTimeCounter*0.07,0.0);
 float pattern=sin(q.x)*sin(q.y)+0.36*sin(q.x*2.13+q.y*1.77);
 return smoothstep(0.10,0.72,pattern)*smoothstep(128.0,134.0,p.y)*(1.0-smoothstep(146.0,152.0,p.y));
}
void main(){
 vec2 uv=gl_FragCoord.xy/vec2(viewWidth,viewHeight);
 vec3 base=texture(colortex0,uv).rgb;
 float d=texture(depthtex0,uv).r;
 vec4 p=gbufferProjectionInverse*vec4(uv*2.0-1.0,(d<1.0?d:0.98)*2.0-1.0,1);
 vec3 pos=p.xyz/p.w, ray=normalize(mat3(gbufferModelViewInverse)*normalize(pos));
 float lo=0.0,hi=d<1.0?min(length(pos),220.0):220.0;
 if(abs(ray.y)>0.0001){float a=(128.0-cameraPosition.y)/ray.y,b=(152.0-cameraPosition.y)/ray.y;lo=max(lo,min(a,b));hi=min(hi,max(a,b));}
 else if(cameraPosition.y<128.0||cameraPosition.y>152.0)hi=0.0;
 float trans=1.0;
 if(hi>lo){float stepLen=(hi-lo)/8.0;for(int i=0;i<8;++i)trans*=exp(-density(cameraPosition+ray*(lo+(float(i)+0.5)*stepLen))*stepLen*0.07);}
 color=vec4(mix(vec3(0.84,0.89,0.97),base,trans),1);
}
"""
present="""#version 330 core
uniform sampler2D colortex0;
uniform float viewWidth,viewHeight;
layout(location=0) out vec4 color;
void main(){color=texture(colortex0,gl_FragCoord.xy/vec2(viewWidth,viewHeight));}
"""
make("OptLevi-JSE-Atmosphere.zip",[("shaders/final.vsh",v),("shaders/final.fsh",present),
    ("shaders/composite.vsh",v),("shaders/composite.fsh",light),
    ("shaders/composite1.vsh",v),("shaders/composite1.fsh",cloud)])

# Mirror prototype: the native depth buffer and inverse projection supply
# view-space positions. Estimate normals using same-surface neighbors.
# The result is a diagnostic, not a material-ID/normal buffer from Iris.
mirror="""#version 330 core
uniform sampler2D colortex0;
uniform highp sampler2D depthtex0;
uniform mat4 gbufferProjectionInverse;
uniform float viewWidth,viewHeight;
layout(location=0) out vec4 color;
vec3 viewPos(vec2 uv,float d){
 vec4 p=gbufferProjectionInverse*vec4(uv*2.0-1.0,d*2.0-1.0,1.0);
 return p.xyz/p.w;
}
vec3 neighbor(vec2 uv,vec3 p){
 float d=texture(depthtex0,uv).r;
 if(d>=1.0)return vec3(0);
 vec3 delta=viewPos(uv,d)-p;
 if(abs(delta.z)>max(0.12,abs(p.z)*0.025))return vec3(0);
 return delta;
}
void main(){
 vec2 size=vec2(viewWidth,viewHeight),uv=gl_FragCoord.xy/size;
 vec4 base=texture(colortex0,uv);
 float d=texture(depthtex0,uv).r;
 if(d>=1.0){color=base;return;}
 vec3 p=viewPos(uv,d);
 vec2 dx=vec2(1.0/viewWidth,0),dy=vec2(0,1.0/viewHeight);
 vec3 a=neighbor(uv+dx,p),b=neighbor(uv-dx,p);
 vec3 c=neighbor(uv+dy,p),e=neighbor(uv-dy,p);
 if(dot(a,a)<1e-10||(dot(b,b)>1e-10&&abs(b.z)<abs(a.z)))a=-b;
 if(dot(c,c)<1e-10||(dot(e,e)>1e-10&&abs(e.z)<abs(c.z)))c=-e;
 vec3 n=cross(a,c);
 if(dot(n,n)<1e-12){color=base;return;}
 n=normalize(n);
 color=vec4(n*0.5+0.5,1.0);
}
"""
make("OptLevi-JSE-Terrain-Mirror.zip",[
 ("shaders/final.vsh",v),("shaders/final.fsh",present),
 ("shaders/composite.vsh",v),("shaders/composite.fsh",mirror)])

mirrorAbi="""#version 130
uniform sampler2D optleviViewNormal,optleviNativeColor;
uniform float viewWidth,viewHeight;
out vec4 color;
void main(){
 vec2 uv=gl_FragCoord.xy/vec2(viewWidth,viewHeight);
 vec4 n=texture(optleviViewNormal,uv),base=texture(optleviNativeColor,uv);
 color=n.a>0.5?vec4(n.rgb,1.0):base;
}
"""
mirrorCombine="""#version 330 core
uniform sampler2D colortex0,optleviNativeColor,optleviViewNormal;
uniform float viewWidth,viewHeight;
layout(location=0) out vec4 color;
void main(){
 vec2 uv=gl_FragCoord.xy/vec2(viewWidth,viewHeight);
 vec4 n=texture(optleviViewNormal,uv),base=texture(optleviNativeColor,uv),prev=texture(colortex0,uv);
 color=n.a>0.5?vec4(prev.r,base.g,prev.b,1.0):base;
}
"""
make("OptLevi-JSE-Mirror-ABI.zip",[
 ("shaders/final.vsh",v),("shaders/final.fsh",present),
 ("shaders/deferred.vsh",v.replace("#version 330 core","#version 130")),("shaders/deferred.fsh",mirrorAbi),
 ("shaders/composite.vsh",v),("shaders/composite.fsh",mirrorCombine)])

# Uses the native effect shader outputs without replacing them with a fake shadow map.
nativeFx="""#version 330 core
uniform sampler2D optleviNativeColor,optleviViewNormal,optleviNativeEffects;
uniform vec3 fogColor;
uniform float viewWidth,viewHeight;
layout(location=0) out vec4 color;
void main(){
 vec2 uv=gl_FragCoord.xy/vec2(viewWidth,viewHeight);
 vec4 fx=texture(optleviNativeEffects,uv),n=texture(optleviViewNormal,uv);
 vec3 base=texture(optleviNativeColor,uv).rgb;
 if(n.a>0.5){
    base*=1.0-0.4*fx.r;
    base=mix(base,fogColor,fx.g);
 }
 color=vec4(base*(1.0-fx.a)+vec3(0.90,0.92,0.96)*fx.b,1.0);
}
"""
make("OptLevi-JSE-Native-Effects.zip",[
 ("shaders/final.vsh",v),("shaders/final.fsh",present),
 ("shaders/deferred.vsh",v),("shaders/deferred.fsh",nativeFx)])
