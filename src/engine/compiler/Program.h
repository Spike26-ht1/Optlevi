#pragma once
#include "GlslEs.h"
#include <GLES3/gl3.h>
#include <initializer_list>
#include <utility>
namespace optlevi::engine::compiler {
// All built-in stages use this single automatic compile/link route.
inline GLuint stage(GLenum type,std::string_view desktop,std::string& error){
    auto result=translate(desktop);
    if(!result){error=result.error;return 0;}
    GLuint shader=glCreateShader(type);
    if(!shader){error="glCreateShader failed";return 0;}
    const char* source=result.source.c_str();
    glShaderSource(shader,1,&source,nullptr);glCompileShader(shader);
    GLint ok=0;glGetShaderiv(shader,GL_COMPILE_STATUS,&ok);
    if(!ok){char log[2048]{};glGetShaderInfoLog(shader,sizeof(log),nullptr,log);error=log;glDeleteShader(shader);return 0;}
    return shader;
}
inline GLuint link(std::string_view vertex,std::string_view fragment,std::string& error,
                   std::initializer_list<std::pair<GLuint,const char*>> attributes={}){
    auto v=stage(GL_VERTEX_SHADER,vertex,error);if(!v)return 0;
    auto f=stage(GL_FRAGMENT_SHADER,fragment,error);if(!f){glDeleteShader(v);return 0;}
    GLuint p=glCreateProgram();
    if(!p){glDeleteShader(v);glDeleteShader(f);error="glCreateProgram failed";return 0;}
    glAttachShader(p,v);glAttachShader(p,f);
    for(auto a:attributes)glBindAttribLocation(p,a.first,a.second);
    glLinkProgram(p);glDeleteShader(v);glDeleteShader(f);
    GLint ok=0;glGetProgramiv(p,GL_LINK_STATUS,&ok);
    if(!ok){char log[2048]{};glGetProgramInfoLog(p,sizeof(log),nullptr,log);error=log;glDeleteProgram(p);return 0;}
    return p;
}
}
