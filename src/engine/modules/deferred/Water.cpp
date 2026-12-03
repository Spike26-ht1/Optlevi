#include "Water.h"
#include "../../compiler/Program.h"
#include <array>
#include <cmath>
#include <algorithm>
namespace optlevi::engine::deferred {
namespace {
constexpr auto vertex=R"GLSL(#version 330 core
in vec3 position;
in vec4 tint;
uniform mat4 model,view,projection;
uniform vec2 jitter;
out vec3 surfacePosition;
out vec3 viewPosition;
out vec4 vertexTint;
void main(){
    vec4 p=model*vec4(position,1.0);
    mat4 proj=projection;
    proj[2].xy+=vec2(jitter.x,-jitter.y);
    surfacePosition=position;
    vertexTint=tint;
    vec4 vp=view*vec4(p.xyz,1.0);
    viewPosition=vp.xyz;
    gl_Position=proj*vp;
}
)GLSL";
constexpr auto fragment=R"GLSL(#version 330 core
in vec3 surfacePosition;
in vec3 viewPosition;
in vec4 vertexTint;
uniform mat4 view;
uniform float seconds,waterStrength;
layout(location=0) out vec4 outputColor;
void main(){
    // Newb RenderChunk source uses translucent blue/alpha vertex tint
    // as a water heuristic. It may match other translucent materials.
    if(vertexTint.b<=0.3||vertexTint.a>=0.95)discard;
    vec3 p=surfacePosition;
    // Chunk-local coordinates with 16-block periodic components, avoiding
    // camera-relative phase and discontinuities at ordinary chunk edges.
    const float k=0.3926990817;
    vec2 q=p.xz*k;
    float phaseA=dot(q,vec2(5.0,3.0))+seconds*1.6;
    float phaseB=dot(q,vec2(-3.0,7.0))-seconds*1.1;
    float phaseC=dot(q,vec2(2.0,-1.0))+seconds*0.7;
    float a=sin(phaseA),b=cos(phaseB),c=sin(phaseC);
    // Analytic gradient of the periodic wave field. Unlike a scrolling
    // color pattern it supplies a changing surface normal and view response.
    vec2 grad=k*(0.045*cos(phaseA)*vec2(5.0,3.0)
                -0.035*sin(phaseB)*vec2(-3.0,7.0)
                +0.020*cos(phaseC)*vec2(2.0,-1.0));
    vec3 N=normalize(mat3(view)*vec3(-grad.x,1.0,-grad.y));
    vec3 V=normalize(-viewPosition+vec3(0.0,0.0,0.0001));
    float fresnel=0.02+0.98*pow(1.0-clamp(abs(dot(N,V)),0.0,1.0),5.0);
    float highlight=pow(clamp(0.5+0.25*a+0.17*b+0.08*c,0.0,1.0),3.0);
    // Keep native water visible; the overlay contributes reflection-like
    // highlights, not fabricated scene reflections or a displaced mesh.
    vec3 deep=mix(vec3(0.025,0.18,0.25),vertexTint.rgb,0.35);
    vec3 sheen=mix(vec3(0.19,0.39,0.53),vec3(0.62,0.78,0.88),highlight);
    vec3 water=mix(deep,sheen,clamp(0.18+0.55*fresnel+0.27*highlight,0.0,1.0));
    outputColor=vec4(water,clamp((0.09+0.16*fresnel+0.22*highlight)*waterStrength,0.0,0.63));
}
)GLSL";
bool attribute(GLint loc,bool color){
    if(loc<0)return false;
    GLint enabled=0,buffer=0,size=0,type=0,divisor=0,normalized=0,integer=0;
    glGetVertexAttribiv(loc,GL_VERTEX_ATTRIB_ARRAY_ENABLED,&enabled);
    glGetVertexAttribiv(loc,GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING,&buffer);
    glGetVertexAttribiv(loc,GL_VERTEX_ATTRIB_ARRAY_SIZE,&size);
    glGetVertexAttribiv(loc,GL_VERTEX_ATTRIB_ARRAY_TYPE,&type);
    glGetVertexAttribiv(loc,GL_VERTEX_ATTRIB_ARRAY_DIVISOR,&divisor);
    glGetVertexAttribiv(loc,GL_VERTEX_ATTRIB_ARRAY_NORMALIZED,&normalized);
    glGetVertexAttribiv(loc,GL_VERTEX_ATTRIB_ARRAY_INTEGER,&integer);
    if(!enabled||!buffer||divisor||integer)return false;
    return color?size==4&&type==GL_UNSIGNED_BYTE&&normalized:
        (size==3||size==4)&&(type==GL_FLOAT||type==GL_HALF_FLOAT)&&!normalized;
}
bool uniform(GLuint p,const char* name,GLenum expected,float* data,unsigned n){
    const GLchar* names[]={name};GLuint index=GL_INVALID_INDEX;
    glGetUniformIndices(p,1,names,&index);
    if(index==GL_INVALID_INDEX)return false;
    GLint type=0;glGetActiveUniformsiv(p,1,&index,GL_UNIFORM_TYPE,&type);
    if(GLenum(type)!=expected)return false;
    GLint loc=glGetUniformLocation(p,name);if(loc<0)return false;
    glGetUniformfv(p,loc,data);
    for(unsigned i=0;i<n;++i)if(!std::isfinite(data[i]))return false;
    return true;
}
}
bool Water::draw(GLuint native,GLsizei count,GLenum type,const void* offset,float seconds,std::string& error,GLuint* coverage,float strength){
    error.clear();
    if(!native||count<3||count%3||
       (type!=GL_UNSIGNED_BYTE&&type!=GL_UNSIGNED_SHORT&&type!=GL_UNSIGNED_INT)||!std::isfinite(seconds)){
        error="unsupported index arguments";return false;
    }
    GLint current=0,vao=0,ebo=0,fbo=0,route=0,depthQuery=0,conservative=0;
    GLboolean write=GL_TRUE,feedback=GL_FALSE,paused=GL_FALSE,mask[4]{};
    glGetIntegerv(GL_CURRENT_PROGRAM,&current);glGetIntegerv(GL_VERTEX_ARRAY_BINDING,&vao);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING,&ebo);glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&fbo);
    glGetIntegerv(GL_DRAW_BUFFER0,&route);glGetBooleanv(GL_DEPTH_WRITEMASK,&write);
    glGetBooleanv(GL_COLOR_WRITEMASK,mask);
    if(GLuint(current)!=native||!vao||!ebo||fbo||route!=GL_BACK||write||
       !glIsEnabled(GL_DEPTH_TEST)||!glIsEnabled(GL_BLEND)||
       glIsEnabled(GL_RASTERIZER_DISCARD)||!mask[0]||!mask[1]||!mask[2]){
        error="incompatible translucent draw state";return false;
    }
    glGetQueryiv(GL_ANY_SAMPLES_PASSED,GL_CURRENT_QUERY,&depthQuery);
    glGetQueryiv(GL_ANY_SAMPLES_PASSED_CONSERVATIVE,GL_CURRENT_QUERY,&conservative);
    glGetBooleanv(GL_TRANSFORM_FEEDBACK_ACTIVE,&feedback);glGetBooleanv(GL_TRANSFORM_FEEDBACK_PAUSED,&paused);
    if(depthQuery||conservative||(feedback&&!paused)){error="native query or transform feedback active";return false;}
    for(auto name:{"s_MatTexture","s_LightMapTexture","MeshContext","ViewPositionAndTime"})
        if(glGetUniformLocation(native,name)<0){error=std::string("material missing ")+name;return false;}
    for(auto name:{"a_texcoord0","a_texcoord1"})if(glGetAttribLocation(native,name)<0){
        error=std::string("vertex stream missing ")+name;return false;
    }
    const GLint pos=glGetAttribLocation(native,"a_position"),col=glGetAttribLocation(native,"a_color0");
    if(!attribute(pos,false)||!attribute(col,true)){error="incompatible packed vertex attributes";return false;}
    std::array<float,16> model{},view{},projection{};
    std::array<float,4> jitter{};
    if(!uniform(native,"u_model[0]",GL_FLOAT_MAT4,model.data(),16)||
       !uniform(native,"u_view",GL_FLOAT_MAT4,view.data(),16)||
       !uniform(native,"u_proj",GL_FLOAT_MAT4,projection.data(),16)||
       !uniform(native,"SubPixelOffset",GL_FLOAT_VEC4,jitter.data(),4)){
        error="native transform layout unavailable";return false;
    }
    if(glGetError()!=GL_NO_ERROR){error="Pre-existing GLES error at water candidate";return false;}
    if(!program_||pos!=position_||col!=color_){
        release();program_=compiler::link(vertex,fragment,error,{{GLuint(pos),"position"},{GLuint(col),"tint"}});
        if(!program_)return false;
        position_=pos;color_=col;
    }
    GLint blend[6]{};
    glGetIntegerv(GL_BLEND_SRC_RGB,&blend[0]);glGetIntegerv(GL_BLEND_DST_RGB,&blend[1]);
    glGetIntegerv(GL_BLEND_SRC_ALPHA,&blend[2]);glGetIntegerv(GL_BLEND_DST_ALPHA,&blend[3]);
    glGetIntegerv(GL_BLEND_EQUATION_RGB,&blend[4]);glGetIntegerv(GL_BLEND_EQUATION_ALPHA,&blend[5]);
    // Preserve native culling, stencil, scissor, depth function and VAO;
    // avoid modifying stencil through a second draw.
    if(glIsEnabled(GL_STENCIL_TEST)||glIsEnabled(GL_SAMPLE_ALPHA_TO_COVERAGE)){
        error="native stencil or alpha-to-coverage active";return false;
    }
    glUseProgram(program_);
    glUniformMatrix4fv(glGetUniformLocation(program_,"model"),1,GL_FALSE,model.data());
    glUniformMatrix4fv(glGetUniformLocation(program_,"view"),1,GL_FALSE,view.data());
    glUniformMatrix4fv(glGetUniformLocation(program_,"projection"),1,GL_FALSE,projection.data());
    glUniform2f(glGetUniformLocation(program_,"jitter"),jitter[0],jitter[1]);
    glUniform1f(glGetUniformLocation(program_,"seconds"),seconds);
    glUniform1f(glGetUniformLocation(program_,"waterStrength"),std::clamp(strength,0.f,1.5f));
    glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_FALSE);
    glBlendEquationSeparate(GL_FUNC_ADD,GL_FUNC_ADD);
    glBlendFuncSeparate(GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA,GL_ONE,GL_ONE_MINUS_SRC_ALPHA);
    GLuint query=0;
    bool ok=glGetError()==GL_NO_ERROR;
    if(ok&&coverage&&!*coverage){
        glGenQueries(1,&query);if(query)glBeginQuery(GL_ANY_SAMPLES_PASSED,query);
        ok=glGetError()==GL_NO_ERROR;
    }
    if(ok){
        glDrawElements(GL_TRIANGLES,count,type,offset);
        if(query)glEndQuery(GL_ANY_SAMPLES_PASSED);
        ok=glGetError()==GL_NO_ERROR;
    }
    glUseProgram(native);glColorMask(mask[0],mask[1],mask[2],mask[3]);
    glBlendEquationSeparate(blend[4],blend[5]);glBlendFuncSeparate(blend[0],blend[1],blend[2],blend[3]);
    if(!ok){if(query)glDeleteQueries(1,&query);error="Water candidate GLES draw rejected";return false;}
    if(query)*coverage=query;
    return true;
}
}
