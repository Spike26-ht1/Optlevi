#pragma once
#include <GLES3/gl3.h>
#include <string>
namespace optlevi::engine::deferred {
// Reuse the native VAO and EBO. No CPU mesh copies, no native depth writes.
// This is an opt-in candidate effect, not authoritative liquid identity.
class Water {
    GLuint program_=0;
    GLint position_=-1,color_=-1;
public:
    Water()=default;Water(Water const&)=delete;Water& operator=(Water const&)=delete;
    void abandon(){program_=0;position_=color_=-1;}
    void release(){if(program_)glDeleteProgram(program_);abandon();}
    bool draw(GLuint native,GLsizei count,GLenum indexType,const void* offset,float seconds,std::string& error,GLuint* coverage=nullptr,float strength=1.f);
};
}
