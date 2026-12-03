#include "../src/engine/compiler/GlslEs.h"
#include <cassert>
#include <iostream>
using optlevi::engine::compiler::translate;
int main(){
    auto r=translate("#version 330 core\nvoid main(){gl_Position=vec4(0.0);}\n");
    assert(r&&r.source.find("#version 300 es")==0&&r.source.find("#line 2")!=std::string::npos);
    assert(!translate("#version 120\nvoid main(){}"));
    assert(translate("#version 130\nvoid main(){gl_Position=vec4(0.0);}"));
    auto native=translate("#version 300 es\nprecision highp float;\nvoid main(){}");
    assert(native&&native.source=="#version 300 es\nprecision highp float;\nvoid main(){}");
    assert(!translate("#version 330 core\n# extension GL_ARB_compute_shader : enable\n"));
    assert(!translate("#version 330 core\n#version 450\n"));
    assert(translate("#version 330 core\n// #extension fake\nvoid main(){}"));
    assert(!translate("#version 330 core\n/* unterminated"));
    std::cout<<"Engine v2 compiler subset checks OK\n";
}
