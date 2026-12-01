#!/usr/bin/env python3
"""Compile the original NativeWorld vertex/fragment shaderpack in real host GLES3."""
import ast,os,subprocess
from pathlib import Path
from tempfile import TemporaryDirectory
root=Path(__file__).resolve().parents[1]
subprocess.run(["python3",str(root/"scripts/build-nativeworld-dev.py")],check=True)
tree=ast.parse((root/"scripts/test-java-bsl.py").read_text())
harness=next(ast.literal_eval(n.value) for n in tree.body if isinstance(n,ast.Assign)
             and any(isinstance(t,ast.Name) and t.id=="HARNESS" for t in n.targets))
prefix=harness.split("int main(int argc",1)[0]
source=(root/"src/ui/OptLeviShaderGlesTest.inc").read_text()
loader=source[source.index('#include "OptLeviShaderCompiler.inc"'):source.index("static GLuint optCompile(")]
loader=loader.replace('#include "OptLeviShaderCompiler.inc"', '#include "src/ui/OptLeviShaderCompiler.inc"',1)
with TemporaryDirectory() as folder:
    tmp=Path(folder)
    header="""
#include "ShaderWorldRuntime.h"
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <cmath>
#include <map>
#include <vector>
static int stbi_info_from_memory(unsigned char const*,int,int*,int*,int*){return 0;}
static unsigned char* stbi_load_from_memory(unsigned char const*,int,int*,int*,int*,int){return nullptr;}
static void stbi_image_free(void*){}
"""
    cpp=tmp/"nativeworld.cpp"
    cpp.write_text(header+prefix+loader+(root/"tests/nativeworld-gles.cpp").read_text())
    exe=tmp/"nativeworld"
    subprocess.run(["c++","-std=c++17","-O2","-pthread","-I",str(root),"-I",str(root/"src/android"),
                    str(cpp),str(root/"src/android/ShaderWorldRuntime.cpp"),
                    "-lEGL","-lGLESv2","-lz","-o",str(exe)],check=True)
    env=dict(os.environ,EGL_PLATFORM="surfaceless",LIBGL_ALWAYS_SOFTWARE="1")
    subprocess.run([str(exe),str(root/"build/nativeworld")],env=env,check=True)
