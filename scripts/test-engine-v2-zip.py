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
make("include.zip",[(pair[0][0],v),(pair[1][0],f.replace("void main()", '#include "/lib/x.glsl"\\nvoid main()'))])
make("unsupported.zip",[(pair[0][0],v),(pair[1][0],f.replace("colortex0","shadowtex0"))])
b=bytearray((out/"stored.zip").read_bytes())
i=b.index(b"#version");b[i]=ord("!")
(out/"crc.zip").write_bytes(b)
(out/"broken.zip").write_bytes(b"PK\\x03\\x04broken")
