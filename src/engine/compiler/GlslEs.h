#pragma once
#include <string>
#include <string_view>
namespace optlevi::engine::compiler {
struct Result {
    std::string source, error;
    explicit operator bool() const { return error.empty() && !source.empty(); }
};
// Deliberately limited: portable modern 330 core vertex/fragment sources.
// Legacy fixed-function, compute, geometry, tessellation, SSBO, desktop
// extensions and full Java pack preprocessing are not implemented here.
inline Result translate(std::string_view desktop) {
    constexpr std::string_view version="#version 330 core";
    if(desktop.empty() || desktop.size()>256*1024)
        return {{}, "Empty or oversized GLSL source"};
    auto end=desktop.find('\n');
    if(end==std::string_view::npos) return {{}, "Missing shader body"};
    auto first=desktop.substr(0,end);
    if(!first.empty()&&first.back()=='\r')first.remove_suffix(1);
    const bool native=first=="#version 300 es";
    const bool portableLegacy=first=="#version 130"||first=="#version 140"||first=="#version 150"||first=="#version 150 core";
    if(first!=version&&!native&&!portableLegacy) return {{}, "Expected portable GLSL 130-150, 330 core or GLSL ES 300"};
    // Existing ESSL is accepted directly, not converted twice.
    auto body=desktop.substr(end+1);
    // Reject additional preprocessor version/extension directives. This
    // stage only accepts our controlled portable shaders; driver performs
    // type checking and rejects unsupported syntax.
    bool block=false;
    for(size_t p=0;p<body.size();) {
        size_t e=body.find('\n',p);
        if(e==std::string_view::npos)e=body.size();
        std::string visible;
        for(size_t k=p;k<e;++k){
            if(block){if(k+1<e&&body[k]=='*'&&body[k+1]=='/'){block=false;++k;}continue;}
            if(k+1<e&&body[k]=='/'&&body[k+1]=='*'){block=true;++k;visible+=' ';continue;}
            if(k+1<e&&body[k]=='/'&&body[k+1]=='/')break;
            visible+=body[k];
        }
        auto n=visible.find_first_not_of(" \t\r");
        if(n!=std::string::npos&&visible[n]=='#'){
            auto directive=visible.find_first_not_of(" \t",n+1);
            if(directive!=std::string::npos&&(visible.compare(directive,7,"version")==0||
                visible.compare(directive,9,"extension")==0))
                return {{}, "Unsupported desktop directive"};
        }
        p=e+1;
    }
    if(block)return {{}, "Unterminated GLSL block comment"};
    if(native)return {std::string(desktop),{}};
    std::string out="#version 300 es\nprecision highp float;\nprecision highp int;\n#line 2\n";
    out.append(body.data(),body.size());
    return {std::move(out),{}};
}
}
