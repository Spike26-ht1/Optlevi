// Shared source normalization, legacy lowering and pass metadata.
// Included into the existing implementation namespace; no GLES dependency.
// OptLevi GLSL-to-ESSL compiler front end, independent of UI and GLES state.
// Pack include expansion happens before this stage; the GPU compiler validates
// the emitted vertex/fragment stages. Unsupported semantic constructs are
// not silently replaced with invented world data.
static void optReplaceAll(std::string& s,std::string const& a,
                          std::string const& b) {
    size_t at=0;
    while((at=s.find(a,at))!=std::string::npos) {
        s.replace(at,a.size(),b);at+=b.size();
    }
}
// Shared, stage-independent lexical front end. Do not rewrite shader comments,
 // quoted preprocessor operands, numeric literals or parts of identifiers.
 // Keep whitespace and line breaks so the driver's diagnostics remain useful.
struct OptShaderToken { size_t begin,end; bool identifier; };
static std::vector<OptShaderToken> optShaderTokens(std::string const& s){
    std::vector<OptShaderToken> tokens;
    auto alpha=[](char c){return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||c=='_';};
    auto digit=[](char c){return c>='0'&&c<='9';};
    for(size_t i=0;i<s.size();){
        char c=s[i];
        if(c==' '||c=='\t'||c=='\r'||c=='\n'||c=='\f'){++i;continue;}
        if(s.compare(i,2,"//")==0){auto end=s.find('\n',i+2);i=end==std::string::npos?s.size():end;continue;}
        if(s.compare(i,2,"/*")==0){auto end=s.find("*/",i+2);i=end==std::string::npos?s.size():end+2;continue;}
        size_t start=i++;
        if(c=='"'||c=='\''){
            while(i<s.size()){
                if(s[i]=='\\'&&i+1<s.size()){i+=2;continue;}
                if(s[i++]==c)break;
            }
            tokens.push_back({start,i,false});continue;
        }
        if(alpha(c)){
            while(i<s.size()&&(alpha(s[i])||digit(s[i])))++i;
            tokens.push_back({start,i,true});continue;
        }
        if(digit(c)||(c=='.'&&i<s.size()&&digit(s[i]))){
            while(i<s.size()){
                char ch=s[i];
                if(alpha(ch)||digit(ch)||ch=='.'){++i;continue;}
                if((ch=='+'||ch=='-')&&i>start&&(s[i-1]=='e'||s[i-1]=='E')){++i;continue;}
                break;
            }
        }
        tokens.push_back({start,i,false});
    }
    return tokens;
}
enum class OptRewriteKind { Identifier, Call, NonCall, Indexed };
static void optRewriteToken(std::string& source,std::string const& from,
                           std::string const& to,OptRewriteKind kind=OptRewriteKind::Identifier,
                           std::string const& index={}){
    auto tokens=optShaderTokens(source);
    std::string out;out.reserve(source.size());size_t cursor=0;
    auto eq=[&](size_t i,std::string const& value){
        return i<tokens.size()&&source.compare(tokens[i].begin,tokens[i].end-tokens[i].begin,value)==0;
    };
    for(size_t i=0;i<tokens.size();++i){
        auto const& t=tokens[i];
        if(!t.identifier||!eq(i,from))continue;
        bool call=eq(i+1,"(");
        if((kind==OptRewriteKind::Call&&!call)||(kind==OptRewriteKind::NonCall&&call))continue;
        size_t last=i;
        if(kind==OptRewriteKind::Indexed){
            if(!eq(i+1,"[")||!eq(i+2,index)||!eq(i+3,"]"))continue;
            last=i+3;
        }
        out.append(source,cursor,t.begin-cursor);out+=to;
        // Retain comments/whitespace between bracket tokens, even when the
        // whole fixed-function reference is lowered to a single expression.
        for(size_t j=i;j<last;++j)
            out.append(source,tokens[j].end,tokens[j+1].begin-tokens[j].end);
        cursor=tokens[last].end;i=last;
    }
    out.append(source,cursor,std::string::npos);source.swap(out);
}
static void optReplaceIdentifier(std::string& source,std::string const& from,
                                 std::string const& to){
    optRewriteToken(source,from,to);
}
static void optReplaceIndexed(std::string& source,std::string const& from,
                              unsigned index,std::string const& to){
    optRewriteToken(source,from,to,OptRewriteKind::Indexed,std::to_string(index));
}
// This is the legacy compatibility lowering shared by every shader stage.
// The final GLSL compiler still performs type checking and feature validation.
static void optLowerLegacyCalls(std::string& source){
    static const std::pair<char const*,char const*> rules[]={
        {"texture2D","texture"},{"textureCube","texture"},
        {"texture2DProj","textureProj"},{"texture2DGradARB","textureGrad"},
        {"texture2DGrad","textureGrad"},{"textureCubeGradARB","textureGrad"},
        {"texture2DProjGradARB","textureProjGrad"},{"texture2DProjGrad","textureProjGrad"},
        {"texture2DLod","optTexture2DLod"},{"texture2DLodARB","optTexture2DLod"},
        {"textureCubeLod","optTexture2DLod"},{"textureCubeLodARB","optTexture2DLod"},
        {"texture2DProjLod","optTextureProjLod"},{"texture2DProjLodARB","optTextureProjLod"},
        {"shadow2D","optShadow2D"},{"shadow2DProj","optShadow2DProj"}
    };
    for(auto const& rule:rules)optRewriteToken(source,rule.first,rule.second,OptRewriteKind::Call);
}
// Strip only directives that are truly directives (not comment contents).
// GLSL ES does not accept a desktop version or these desktop extensions.
// Iris provides named GL attachment format constants. The runtime already
// records the original symbolic metadata before translation; lower only the
// exact format initializer, not arbitrary identifiers or shader macros.
// Numeric values are the GL internal-format enums, not invented resources.
static void optLowerAttachmentFormatConstants(std::string& source){
    static constexpr std::pair<std::string_view,unsigned> formats[]={
        {"RGBA",0x1908},{"RGB",0x1907},{"RGBA8",0x8058},{"RGB8",0x8051},
        {"R8",0x8229},{"RG8",0x822B},{"RGB10_A2",0x8059},{"R11F_G11F_B10F",0x8C3A},
        {"RGBA16",0x805B},{"RGB16F",0x881B},{"RGBA16F",0x881A},
        {"R16F",0x822D},{"RG16F",0x822F},{"RGBA32F",0x8814},
        {"RGB32F",0x8815},{"R32F",0x822E},{"RG32F",0x8230}
    };
    auto tokens=optShaderTokens(source);
    auto word=[&](size_t i){return std::string_view(source).substr(tokens[i].begin,tokens[i].end-tokens[i].begin);};
    struct Edit{size_t begin,end;unsigned value;};
    std::vector<Edit> edits;
    for(size_t i=0;i+5<tokens.size();++i){
        if(word(i)!="const"||word(i+1)!="int"||word(i+3)!="="||word(i+5)!=";")continue;
        auto name=word(i+2);
        if(name.size()<=6||name.substr(name.size()-6)!="Format")continue;
        name.remove_suffix(6);
        bool attachment=false;
        if(name.size()>8&&name.size()<=10&&name.substr(0,8)=="colortex"){
            unsigned index=0;attachment=true;
            for(char c:name.substr(8)){
                if(c<'0'||c>'9'){attachment=false;break;}
                index=index*10+unsigned(c-'0');
            }
            attachment=attachment&&index<16;
        }
        for(auto alias:{"gcolor","gdepth","gnormal","composite","gaux1","gaux2","gaux3","gaux4"})
            attachment|=name==alias;
        if(!attachment)continue;
        for(auto const& f:formats)if(word(i+4)==f.first){
            edits.push_back({tokens[i+4].begin,tokens[i+4].end,f.second});break;
        }
    }
    for(auto it=edits.rbegin();it!=edits.rend();++it)
        source.replace(it->begin,it->end-it->begin,std::to_string(it->value));
}

static std::string optStripDesktopDirectives(std::string source){
    optLowerAttachmentFormatConstants(source);
    auto tokens=optShaderTokens(source);
    for(size_t i=0;i+1<tokens.size();++i){
        auto const& t=tokens[i];
        if(source.compare(t.begin,t.end-t.begin,"#")!=0)continue;
        auto start=source.rfind('\n',t.begin);
        start=start==std::string::npos?0:start+1;
        if(source.find_first_not_of(" \t\r",start)!=t.begin)continue;
        auto const& next=tokens[i+1];
        auto end=source.find('\n',t.begin);if(end==std::string::npos)end=source.size();
        if(next.begin>=end)continue;
        std::string name=source.substr(next.begin,next.end-next.begin);
        bool remove=name=="version";
        if(name=="extension"&&i+2<tokens.size()&&tokens[i+2].begin<end){
            auto const& ext=tokens[i+2];
            auto value=source.substr(ext.begin,ext.end-ext.begin);
            remove=value=="GL_ARB_shader_texture_lod"||value=="GL_ARB_shader_image_load_store";
        }
        if(remove)std::fill(source.begin()+t.begin,source.begin()+end,' ');
    }
    return source;
}

// An explicit Java 1.21.0 compatibility profile, not the Bedrock version
// number and not a claim that Iris's native resource providers exist.
static std::string optGlesCompatibilityHeader(){
    return R"GLSL(#version 300 es
#ifdef GL_EXT_shader_implicit_conversions
#extension GL_EXT_shader_implicit_conversions : enable
#endif
precision highp float;
precision highp int;
precision highp sampler2DShadow;
#ifndef MC_VERSION
#define MC_VERSION 12100
#endif
#define optTexture2DLod(s,u,l) textureLod(s,u,float(l))
#define optTextureProjLod(s,u,l) textureProjLod(s,u,float(l))
#define optShadow2D(s,c) vec4(vec3(texture(s,c)),1.0)
#define optShadow2DProj(s,c) vec4(vec3(textureProj(s,c)),1.0)
)GLSL";
}

// Desktop GLSL 120 allows global variables initialized from uniforms and
// varyings. ES 300 requires constant global initializers. Preserve the
// declaration scope and preprocessor conditions, but execute simple
// non-const scalar/vector/matrix initializers in source order before main.
// Complex declarations are deliberately left to the compiler.
static std::string optTranslateGlobalInitializers(std::string const& source){
    std::vector<std::string> lines,masked;
    std::istringstream input(source);
    std::string line;
    bool comment=false;
    while(std::getline(input,line)){
        lines.push_back(line);
        std::string mask=line;
        for(size_t i=0;i<mask.size();++i){
            if(comment){
                if(i+1<mask.size()&&line[i]=='*'&&line[i+1]=='/'){
                    mask[i]=mask[i+1]=' ';++i;comment=false;
                }else mask[i]=' ';
            }else if(i+1<mask.size()&&line[i]=='/'&&line[i+1]=='*'){
                mask[i]=mask[i+1]=' ';++i;comment=true;
            }else if(i+1<mask.size()&&line[i]=='/'&&line[i+1]=='/'){
                mask.replace(i,mask.size()-i,mask.size()-i,' ');break;
            }
        }
        masked.push_back(std::move(mask));
    }
    auto isAlpha=[](char c){return (c>='A'&&c<='Z')||(c>='a'&&c<='z')||c=='_';};
    auto ident=[&](char c){return isAlpha(c)||(c>='0'&&c<='9');};
    auto skip=[](std::string const& s,size_t& p){
        while(p<s.size()&&(s[p]==' '||s[p]=='\t'||s[p]=='\r'))++p;
    };
    auto word=[&](std::string const& s,size_t& p){
        skip(s,p);size_t a=p;
        if(p<s.size()&&isAlpha(s[p])){
            ++p;while(p<s.size()&&ident(s[p]))++p;
        }
        return s.substr(a,p-a);
    };
    static const std::set<std::string> types{
        "float","int","uint","bool","vec2","vec3","vec4",
        "ivec2","ivec3","ivec4","uvec2","uvec3","uvec4",
        "bvec2","bvec3","bvec4","mat2","mat3","mat4",
        "mat2x2","mat2x3","mat2x4","mat3x2","mat3x3","mat3x4",
        "mat4x2","mat4x3","mat4x4"};
    std::string body,calls;
    unsigned count=0;
    int depth=0;
    std::vector<int> branchDepth;
    bool continuation=false;
    for(size_t i=0;i<lines.size();++i){
        auto const& mask=masked[i];
        size_t at=0;skip(mask,at);
        if(continuation||(at<mask.size()&&mask[at]=='#')){
            if(!continuation){
                ++at;auto directive=word(mask,at);
                if(directive=="if"||directive=="ifdef"||directive=="ifndef")
                    branchDepth.push_back(depth);
                else if((directive=="else"||directive=="elif")&&!branchDepth.empty())
                    depth=branchDepth.back();
                else if(directive=="endif"&&!branchDepth.empty())branchDepth.pop_back();
            }
            auto end=mask.find_last_not_of(" \t\r");
            continuation=end!=std::string::npos&&mask[end]=='\\';
            body+=lines[i]+"\n";continue;
        }
        if(depth==0&&count<512){
            at=0;auto type=word(mask,at);
            auto name=word(mask,at);skip(mask,at);
            if(types.count(type)&&!name.empty()&&at<mask.size()&&mask[at]=='='&&
               (at+1==mask.size()||mask[at+1]!='=')){
                size_t start=at+1,j=i,end=std::string::npos;
                int parentheses=0;
                bool bad=false;
                // The original shader contains multi-line expressions. Only
                // consume a single complete declaration, never a later one.
                for(;j<lines.size()&&j-i<128&&!bad;++j){
                    auto const& part=masked[j];
                    size_t q=j==i?start:0;
                    size_t first=q;skip(part,first);
                    if(first<part.size()&&part[first]=='#')continue;
                    for(;q<part.size();++q){
                        char c=part[q];
                        if(c=='('||c=='[')++parentheses;
                        else if(c==')'||c==']')--parentheses;
                        else if(c=='{'||c=='}'||(c==','&&parentheses==0)){bad=true;break;}
                        else if(c==';'&&parentheses==0){end=q;break;}
                        if(parentheses<0){bad=true;break;}
                    }
                    if(end!=std::string::npos)break;
                }
                if(!bad&&j<lines.size()&&end!=std::string::npos&&
                   masked[j].find_first_not_of(" \t\r",end+1)==std::string::npos){
                    std::string expr;
                    for(size_t k=i;k<=j;++k){
                        size_t a=k==i?start:0;
                        size_t b=k==j?end:lines[k].size();
                        expr+=lines[k].substr(a,b-a);
                        if(k!=j)expr+='\n';
                    }
                    auto id=std::to_string(count++);
                    body+=type+" "+name+";\nvoid optGlobalInit"+id+"(){\n"+
                          name+"="+expr+";\n}\n#define OPTLEVI_INIT_"+id+" 1\n";
                    // Preserve trailing comments, including a multi-line
                    // block comment that begins after the semicolon.
                    body+=lines[j].substr(end+1)+"\n";
                    calls+="#ifdef OPTLEVI_INIT_"+id+"\noptGlobalInit"+id+
                           "();\n#endif\n";
                    i=j;continue;
                }
            }
        }
        for(char c:mask){if(c=='{')++depth;else if(c=='}')--depth;}
        body+=lines[i]+"\n";
    }
    if(!count)return source;
    optReplaceIdentifier(body,"main","optLeviGlobalMain");
    return body+"\nvoid main(){\n"+calls+"optLeviGlobalMain();\n}\n";
}

// Narrow compatibility profile for BSL's v10 desktop GLSL. GLES requires
// explicit int-to-float conversion where desktop GLSL allows it. These
// rules preserve the integer uniforms, loop counters and preprocessor
// settings; they only change the known mixed-type arithmetic sites.
// Unknown packs and unmatched expressions are left to the compiler.
static std::string optTranslateBslNumeric(std::string source){
    if(source.find("BSL Shaders v10 Series")==std::string::npos)return source;
    static const std::pair<char const*,char const*> rules[]={
        {"eyeBrightnessSmooth.y / 240.0","float(eyeBrightnessSmooth.y) / 240.0"},
        {"frameCounter * 1.618","float(frameCounter) * 1.618"},
        {"frameCounter * 0.5","float(frameCounter) * 0.5"},
        {"/ shadowMapResolution","/ float(shadowMapResolution)"},
        {"2048.0 / shadowMapResolution","2048.0 / float(shadowMapResolution)"},
        {"(i + gradNoise)","(float(i) + gradNoise)"},
        {"CLOUD_THICKNESS * CLOUD_SCALE","float(CLOUD_THICKNESS) * CLOUD_SCALE"},
        {"float(i + dither)","(float(i) + dither)"},
        {"/ sampleCount * parallaxDepth","/ float(sampleCount) * parallaxDepth"},
        {"cloudBlendOpacity == 0","cloudBlendOpacity == 0.0"},
        {"0.25 * isEyeInWater","0.25 * float(isEyeInWater)"},
        {"isEyeInWater == 0.0","isEyeInWater == 0"},
        {"2 * pi","2.0 * pi"},
        {"mc_Entity.x / 100","mc_Entity.x / 100.0"},
        {"abs(texMinMidCoord) * 2","abs(texMinMidCoord) * 2.0"},
        {"mat = 0;","mat = 0.0;"},
        {"mat = 1;","mat = 1.0;"},
        {"mat = 2;","mat = 2.0;"},
        {"mat = 3;","mat = 3.0;"},
        {"0.0625 * SHARPEN","0.0625 * float(SHARPEN)"},
        {"* REFLECTION_SKY_FALLOFF","* float(REFLECTION_SKY_FALLOFF)"},
        {"2 * n * f","2.0 * n * f"},
        {"n * f + 1","n * f + 1.0"},
        {"RETRO_FILTER_SIZE * 0.5","float(RETRO_FILTER_SIZE) * 0.5"},
        {"0.002 * CHROMATIC_ABERRATION","0.002 * float(CHROMATIC_ABERRATION)"},
        {"isEyeInWater == 1.0","float(isEyeInWater) == 1.0"},
        {"frameCounter * 0.618","float(frameCounter) * 0.618"},
        {"exp2(i + dither)","exp2(float(i) + dither)"},
        {"0.0512 / shadowMapResolution","0.0512 / float(shadowMapResolution)"},
        {"noVignetteColor * RETRO_FILTER_DEPTH","noVignetteColor * float(RETRO_FILTER_DEPTH)"},
        {"/ RETRO_FILTER_DEPTH","/ float(RETRO_FILTER_DEPTH)"},
        {"testCoord.x > -2","testCoord.x > -2.0"},
        {"testCoord.x < 3","testCoord.x < 3.0"},
        {"testCoord.y > 0","testCoord.y > 0.0"},
        {"testCoord.y < 1","testCoord.y < 1.0"},
        {"1.0 - isEyeInWater","1.0 - float(isEyeInWater)"},
        {"worldPos.y + cameraPosition.y - FOG_HEIGHT_Y","worldPos.y + cameraPosition.y - float(FOG_HEIGHT_Y)"},
        {"CLOUD_DENSITY * 0.125","float(CLOUD_DENSITY) * 0.125"},
        {"1.0 / samples","1.0 / float(samples)"},
        {"* CLOUD_DENSITY * 0.5","* float(CLOUD_DENSITY) * 0.5"},
        {"currentStep * CLOUD_THICKNESS","currentStep * float(CLOUD_THICKNESS)"},
        {"float cloudThickness = CLOUD_THICKNESS","float cloudThickness = float(CLOUD_THICKNESS)"},
        {"furthestPlane < 0","furthestPlane < 0.0"},
        {"min(planeDifference / sampleLength, maxSamples) + 1","min(planeDifference / sampleLength, float(maxSamples)) + 1.0"},
        {"(moonNormalX * moonNormalX + moonNormalY * moonNormalY) > 1","(moonNormalX * moonNormalX + moonNormalY * moonNormalY) > 1.0"},
    };
    auto token=[](char c){return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||
        (c>='0'&&c<='9')||c=='_'||c=='.';};
    for(auto const& rule:rules){
        std::string from=rule.first,to=rule.second;
        size_t at=0;
        while((at=source.find(from,at))!=std::string::npos){
            size_t end=at+from.size();
            // Do not turn an already-correct 0.0 into 0.0.0, or match
            // an identifier prefix, a longer numeric literal, or a swizzle.
            if((token(from.front())&&at&&token(source[at-1]))||
               (token(from.back())&&end<source.size()&&token(source[end]))){
                at=end;continue;
            }
            source.replace(at,from.size(),to);at+=to.size();
        }
    }
    return source;
}

static std::string optTranslateLegacyFragment(std::string source,bool originalVertex=false) {
    source=optStripDesktopDirectives(std::move(source));
    optLowerLegacyCalls(source);
    optReplaceIdentifier(source,"gl_FragColor","optFragColor");
    optReplaceIndexed(source,"gl_FragData",0,"optFragColor");
    optReplaceIndexed(source,"gl_TexCoord",0,originalVertex?"optLegacyTexCoord":"vec4(vTexCoord,0.0,1.0)");
    optReplaceIdentifier(source,"varying","in");
    return optGlesCompatibilityHeader()+
        "layout(location=0) out vec4 optFragColor;\n"+
        (originalVertex?"in vec4 optLegacyTexCoord;\n":"")+
        optTranslateGlobalInitializers(optTranslateBslNumeric(std::move(source)));
}

// RenderDragonShaderLoader's input mapping catalog distinguishes pipeline
// roles (colortexN) from actual native attachments. A Java pass is not
// permitted to invent scene attachments; the runtime checks reflected samplers
// against the buffers produced by earlier passes.
// Source order and target location follow Iris composite/DRAWBUFFERS rules.
static bool optParseCompositeTargets(std::string const& source,
                                     std::vector<unsigned>& targets,
                                     std::string& error) {
    // Only recognized comment directives are used. GLSL preprocessor-dependent
    // directives are not silently guessed.
    auto rt=source.find("RENDERTARGETS:");
    auto db=source.find("DRAWBUFFERS:");
    if(rt!=std::string::npos && db!=std::string::npos){
        error="Both RENDERTARGETS and DRAWBUFFERS are present";return false;
    }
    size_t pos=rt!=std::string::npos?rt:db;
    targets.clear();
    if(pos==std::string::npos){targets.push_back(0);return true;}
    bool modern=rt!=std::string::npos;
    pos+=modern?14:12;
    auto end=source.find_first_of("\r\n*",pos);
    if(end==std::string::npos)end=source.size();
    auto token=source.substr(pos,end-pos);
    std::set<unsigned> used;
    if(modern){
        std::istringstream in(token);std::string item;
        while(std::getline(in,item,',')){
            auto first=item.find_first_not_of(" \t");
            auto last=item.find_last_not_of(" \t");
            if(first==std::string::npos || last-first>1){
                error="Only explicit colortex0..15 render targets are supported";return false;
            }
            unsigned target=0;
            for(size_t i=first;i<=last;++i){
                if(item[i]<'0'||item[i]>'9'){error="Invalid render target";return false;}
                target=target*10+unsigned(item[i]-'0');
            }
            if(target>=16){error="Only colortex0..15 render targets are supported";return false;}
            if(!used.insert(target).second){error="Repeated render target";return false;}
            targets.push_back(target);
        }
    } else {
        for(char ch:token){
            if(ch==' '||ch=='\t')continue;
            if(ch<'0'||ch>'9'){error="Unsupported DRAWBUFFERS target";return false;}
            auto target=unsigned(ch-'0');
            if(!used.insert(target).second){error="Repeated render target";return false;}
            targets.push_back(target);
        }
    }
    if(targets.empty()){error="Empty render target directive";return false;}
    return true;
}

static std::string optTranslateComposite(std::string source,size_t outputs,bool originalVertex=false) {
    // optTranslateFinal handles legacy desktop syntax and removes #version.
    // Introduce separate fragment outputs for locations 1..N, not aliases.
    source=optTranslateLegacyFragment(std::move(source),originalVertex);
    std::string extra;
    for(size_t i=1;i<outputs;++i){
        auto name="optFragColor"+std::to_string(i);
        optReplaceIndexed(source,"gl_FragData",unsigned(i),name);
        extra+="layout(location="+std::to_string(i)+") out vec4 "+name+";\n";
    }
    auto at=source.find("layout(location=0)");
    if(at!=std::string::npos)source.insert(at,extra);
    return source;
}

// Legacy fixed-function inputs for a Java fullscreen quad only. These are
// screen-space coordinates, NOT fabricated Minecraft camera/geometry matrices.
static std::string optTranslateFullscreenVertex(std::string source) {
    auto clean=optStripDesktopDirectives(std::move(source));
    optReplaceIdentifier(clean,"varying","out");
    optReplaceIdentifier(clean,"attribute","in");
    optReplaceIndexed(clean,"gl_TexCoord",0,"optLegacyTexCoord");
    optReplaceIndexed(clean,"gl_TextureMatrix",0,"mat4(1.0)");
    optReplaceIdentifier(clean,"gl_Vertex","optFullscreenPosition()");
    optReplaceIdentifier(clean,"gl_MultiTexCoord0","optFullscreenPosition()");
    optReplaceIdentifier(clean,"gl_ModelViewProjectionMatrix","optScreenProjection");
    optReplaceIdentifier(clean,"gl_ProjectionMatrix","optScreenProjection");
    optReplaceIdentifier(clean,"gl_ModelViewMatrix","mat4(1.0)");
    optRewriteToken(clean,"ftransform","optFullscreenTransform",OptRewriteKind::Call);
    optLowerLegacyCalls(clean);
    return optGlesCompatibilityHeader()+std::string(R"GLSL(out vec4 optLegacyTexCoord;
const mat4 optScreenProjection=mat4(
    2.0,0.0,0.0,0.0, 0.0,2.0,0.0,0.0,
    0.0,0.0,1.0,0.0, -1.0,-1.0,0.0,1.0);
vec4 optFullscreenPosition(){
    const vec2 corners[6]=vec2[6](
        vec2(0.0,0.0),vec2(1.0,0.0),vec2(1.0,1.0),
        vec2(0.0,0.0),vec2(1.0,1.0),vec2(0.0,1.0));
    return vec4(corners[gl_VertexID],0.0,1.0);
}
vec4 optFullscreenTransform(){return optScreenProjection*optFullscreenPosition();}
)GLSL")+optTranslateGlobalInitializers(optTranslateBslNumeric(std::move(clean)));
}

// Lower modern desktop fragment outputs without renaming their user-defined
// variables. They become ordinary globals, and the route wrapper copies the
// selected output into its hardware attachment. Conditional declarations keep
// their original preprocessor scope. Array/interface/integer outputs are not
// equivalent to vec4 color attachments and are rejected rather than guessed.
static bool optLowerModernFragmentOutputs(std::string& source,size_t outputs,
                                           bool& modern,std::string& error){
    modern=false;
    auto tokens=optShaderTokens(source);
    auto eq=[&](size_t i,std::string_view value){
        return i<tokens.size()&&source.compare(tokens[i].begin,tokens[i].end-tokens[i].begin,value)==0;
    };
    auto token=[&](size_t i){
        return i<tokens.size()?source.substr(tokens[i].begin,tokens[i].end-tokens[i].begin):std::string{};
    };
    std::string result;result.reserve(source.size());
    size_t cursor=0;
    int braces=0,parens=0;
    std::vector<std::pair<int,int>> branches;
    for(size_t i=0;i<tokens.size();++i){
        // Preprocessor macro bodies are not ordinary declarations. Reset
        // nesting at alternate branches so conditional functions don't
        // hide later top-level outputs.
        if(eq(i,"#")){
            auto begin=source.rfind('\n',tokens[i].begin);
            begin=begin==std::string::npos?0:begin+1;
            if(source.find_first_not_of(" \t\r",begin)==tokens[i].begin){
                auto directive=token(i+1);
                if(directive=="if"||directive=="ifdef"||directive=="ifndef")branches.emplace_back(braces,parens);
                else if((directive=="else"||directive=="elif")&&!branches.empty()){
                    braces=branches.back().first;parens=branches.back().second;
                }else if(directive=="endif"&&!branches.empty())branches.pop_back();
                size_t end=source.find('\n',tokens[i].begin);
                while(end!=std::string::npos){
                    auto last=source.find_last_not_of(" \t\r",end-1);
                    if(last==std::string::npos||source[last]!='\\')break;
                    end=source.find('\n',end+1);
                }
                if(end==std::string::npos)break;
                while(i+1<tokens.size()&&tokens[i+1].begin<end)++i;
                continue;
            }
        }
        if(braces||parens||(!eq(i,"layout")&&!eq(i,"out"))){
            if(eq(i,"{"))++braces;
            if(eq(i,"}"))braces=std::max(0,braces-1);
            if(eq(i,"("))++parens;
            if(eq(i,")"))parens=std::max(0,parens-1);
            continue;
        }
        size_t out=i;
        unsigned slot=0;
        if(eq(i,"layout")){
            if(!eq(i+1,"("))continue;
            size_t close=i+2;
            while(close<tokens.size()&&!eq(close,")")&&close-i<64)++close;
            if(!eq(close,")")||!eq(close+1,"out"))continue;
            if(close!=i+5||!eq(i+2,"location")||!eq(i+3,"=")){
                error="Unsupported modern fragment output layout";return false;
            }
            auto number=token(i+4);
            if(number.empty()||number.size()>2||number.find_first_not_of("0123456789")!=std::string::npos){
                error="Fragment output location must be a literal 0..15";return false;
            }
            for(char c:number)slot=slot*10+unsigned(c-'0');
            out=close+1;
        }
        size_t type=out+1;
        std::string precision;
        if(eq(type,"highp")||eq(type,"mediump")||eq(type,"lowp"))precision=token(type++)+" ";
        if(!eq(type,"vec4")||type+2>=tokens.size()||
           !tokens[type+1].identifier||!eq(type+2,";")){
            error="Unsupported modern fragment output (requires one vec4 color)";return false;
        }
        if(slot>=outputs||slot>=16){
            error="Fragment output location exceeds active DRAWBUFFERS/RENDERTARGETS slots";return false;
        }
        auto name=token(type+1);
        if(name.rfind("opt",0)==0||name.rfind("OPTLEVI_",0)==0){
            error="Modern fragment output uses a reserved OptLevi identifier";return false;
        }
        auto marker="OPTLEVI_COLOR_SLOT_"+std::to_string(slot);
        result.append(source,cursor,tokens[i].begin-cursor);
        result+="\n"+precision+"vec4 "+name+";\n#ifdef "+marker+
                "\n#error Multiple active fragment outputs at one location\n#endif\n#define "+marker+" "+name+"\n";
        cursor=tokens[type+2].end;i=type+2;modern=true;
    }
    if(modern){result.append(source,cursor,std::string::npos);source.swap(result);}
    return true;
}

// Preserve the original conditional branches around routing comments. Turn
// each route into a macro assignment and emit only the selected output
// declaration after the pack's source has been preprocessed by the GLES driver.
static bool optTranslateRoutedComposite(std::string source,bool originalVertex,
                                        std::string& translated,std::string& error,
                                        std::string const& alphaCondition={},bool singleOutput=false){
    std::vector<std::vector<unsigned>> routes{{0}};
    std::istringstream lines(source);
    std::string line,body="#define OPTLEVI_DRAW_ROUTE 0\n";
    size_t outputs=1;
    while(std::getline(lines,line)){
        auto first=line.find_first_not_of(" \t\r");
        auto last=line.find_last_not_of(" \t\r");
        bool route=false;
        if(first!=std::string::npos&&line.compare(first,2,"/*")==0&&last>first+2&&
           line.compare(last-1,2,"*/")==0){
            auto start=line.find_first_not_of(" \t",first+2);
            route=start!=std::string::npos&&
                  (line.compare(start,12,"DRAWBUFFERS:")==0||
                   line.compare(start,14,"RENDERTARGETS:")==0);
        }
        if(route){
            std::vector<unsigned> targets;
            if(!optParseCompositeTargets(line,targets,error))return false;
            if(singleOutput&&targets!=std::vector<unsigned>{0}){error="Final pass must write display output 0";return false;}
            if(routes.size()>=64){error="Too many conditional render-target mappings";return false;}
            outputs=std::max(outputs,targets.size());
            body+="#undef OPTLEVI_DRAW_ROUTE\n#define OPTLEVI_DRAW_ROUTE "+
                  std::to_string(routes.size())+"\n";
            routes.push_back(std::move(targets));
        }else{
            body+=line;body+='\n';
        }
    }
    // The pack writes temporary globals, not fixed hardware outputs. The
    // wrapper copies them into the active, explicitly named output locations.
    bool modern=false;
    if(!optLowerModernFragmentOutputs(body,outputs,modern,error))return false;
    translated=optTranslateComposite(std::move(body),outputs,originalVertex);
    optReplaceIdentifier(translated,"main","optLeviShaderMain");
    auto temp=[](size_t i){return std::string("optFragColor")+(i?std::to_string(i):"");};
    for(size_t i=0;i<outputs;++i){
        auto name=temp(i);
        optReplaceAll(translated,"layout(location="+std::to_string(i)+") out vec4 "+name+";",
                      "vec4 "+name+";");
    }
    translated+='\n';
    auto alpha=alphaCondition;
    if(modern){
        for(size_t slot=0;slot<outputs;++slot){
            auto marker="OPTLEVI_COLOR_SLOT_"+std::to_string(slot);
            translated+="#ifndef "+marker+"\n#define "+marker+" "+temp(slot)+"\n#endif\n";
        }
        optReplaceIdentifier(alpha,"optFragColor","OPTLEVI_COLOR_SLOT_0");
    }
    for(size_t i=0;i<routes.size();++i){
        translated+=(i?"#elif ":"#if ");
        translated+="OPTLEVI_DRAW_ROUTE == "+std::to_string(i)+"\n";
        for(size_t slot=0;slot<routes[i].size();++slot)
            translated+="layout(location="+std::to_string(slot)+") out vec4 optRouteTarget"+
                        std::to_string(routes[i][slot])+";\n";
        translated+="void main(){optLeviShaderMain();\n";
        if(!alpha.empty())translated+="if (!("+alpha+")) discard;\n";
        for(size_t slot=0;slot<routes[i].size();++slot)
            translated+="optRouteTarget"+std::to_string(routes[i][slot])+"="+
                        (modern?"OPTLEVI_COLOR_SLOT_"+std::to_string(slot):temp(slot))+";\n";
        translated+="}\n";
    }
    translated+="#endif\n";
    return true;
}


// Single-stage preview and imported final use the same output lowering.
static std::string optTranslateFinal(std::string source,bool originalVertex=false){
    std::string translated,error;
    if(optTranslateRoutedComposite(std::move(source),originalVertex,translated,error,{},true))return translated;
    return optGlesCompatibilityHeader()+"#error OptLevi final translation failed: "+error+"\n";
}

// Unlike fullscreen translation, geometry uses actual mapped VAO attributes,
// native per-draw transforms and texture transforms. No screen-space vertex
// synthesis or identity camera is permitted.
static std::string optGeometryLegacyNames(std::string source){
    // A legacy sampler called texture must not collide with the modern
    // texture() built-in. Preserve call tokens and comments.
    optRewriteToken(source,"texture","optGeometryAtlas",OptRewriteKind::NonCall);
    optLowerLegacyCalls(source);
    return source;
}
static std::string optTranslateGeometryVertex(std::string source){
    auto clean=optStripDesktopDirectives(std::move(source));
    clean=optGeometryLegacyNames(std::move(clean));
    optReplaceIdentifier(clean,"varying","out");
    optReplaceIdentifier(clean,"attribute","in");
    optReplaceIdentifier(clean,"gl_Vertex","optGeometryPosition()");
    optReplaceIdentifier(clean,"gl_Color","optColor");
    optReplaceIdentifier(clean,"gl_Normal","optNormal");
    optReplaceIdentifier(clean,"gl_MultiTexCoord0","optUV0");
    optReplaceIdentifier(clean,"gl_MultiTexCoord1","optGeometryLightCoord()");
    optReplaceIdentifier(clean,"gl_ModelViewMatrix","optModelView");
    optReplaceIdentifier(clean,"gl_ProjectionMatrix","optProjection");
    optReplaceIdentifier(clean,"gl_ModelViewProjectionMatrix","optModelViewProjection");
    optReplaceIdentifier(clean,"gl_NormalMatrix","optNormalMatrix");
    optReplaceIndexed(clean,"gl_TextureMatrix",0,"optTextureMatrix0");
    optReplaceIndexed(clean,"gl_TextureMatrix",1,"optTextureMatrix1");
    optRewriteToken(clean,"ftransform","optGeometryTransform",OptRewriteKind::Call);
    optLowerLegacyCalls(clean);
    return optGlesCompatibilityHeader()+std::string(R"GLSL(
in vec4 optPosition;
in vec4 optColor;
in vec3 optNormal;
in vec4 optUV0;
in vec4 optUV1;
uniform mat4 optModelView;
uniform mat4 optProjection;
uniform mat4 optModelViewProjection;
uniform mat3 optNormalMatrix;
uniform mat4 optTextureMatrix0;
uniform mat4 optTextureMatrix1;
// For cached chunk-local meshes, restore camera-relative Java coordinates
// before any pack vertex expression, not only the final MVP transform.
uniform vec3 optTerrainOffset;
vec4 optGeometryPosition(){return vec4(optPosition.xyz+optTerrainOffset,optPosition.w);}
// The mapped terrain ABI carries normalized texel centers. Legacy Java
// gl_MultiTexCoord1 instead carries light levels in 0,16,...,240 units.
vec4 optGeometryLightCoord(){return vec4(optUV1.xy*256.0-vec2(8.0),optUV1.zw);}
vec4 optGeometryTransform(){return optProjection*(optModelView*optGeometryPosition());}
)GLSL")+optTranslateGlobalInitializers(optTranslateBslNumeric(std::move(clean)));
}
// Iris/OptiFine alphaTest.<program> compares the first fragment
// output's alpha before writing color OR depth. GLES has no fixed alpha test.
static bool optAlphaCondition(std::string const& setting,std::string& condition,std::string& error){
    condition.clear();
    std::istringstream input(setting);std::string func,threshold,extra;
    if(!(input>>func)){error="Empty alphaTest setting";return false;}
    if(func=="off"||func=="OFF"){
        if(input>>extra){error="Unexpected alphaTest off argument";return false;}
        return true;
    }
    if(!(input>>threshold)||input>>extra){error="Expected alphaTest function and reference";return false;}
    if(threshold.size()>32||threshold.empty()||
       threshold.find_first_not_of("0123456789.+-eE")!=std::string::npos){
        error="Invalid alphaTest reference";return false;
    }
    std::istringstream number(threshold);double ref=0;
    if(!(number>>ref)||number>>extra||!(ref>=0&&ref<=1)){
        error="Invalid alphaTest reference";return false;
    }
    if(threshold.find_first_of(".eE")==std::string::npos)threshold+=".0";
    std::string op;
    if(func=="NEVER"){condition="false";return true;}
    if(func=="ALWAYS")return true;
    if(func=="LESS")op="<";else if(func=="LEQUAL")op="<=";
    else if(func=="EQUAL")op="==";else if(func=="NOTEQUAL")op="!=";
    else if(func=="GEQUAL")op=">=";else if(func=="GREATER")op=">";
    else{error="Unsupported alphaTest function: "+func;return false;}
    condition="optFragColor.a "+op+" ("+threshold+")";return true;
}
static bool optTranslateGeometryFragment(std::string source,std::string& translated,std::string& error,
                                        std::string const& alphaCondition={}){
    source=optGeometryLegacyNames(std::move(source));
    return optTranslateRoutedComposite(std::move(source),false,translated,error,alphaCondition);
}

// Use the driver preprocessor to resolve shader option flags in the same
// expanded fragment source and Java profile. Only boolean option expressions
// are supported; fail closed on other property expression syntax.
static bool optBuildEnabledProbe(std::string const& source,std::string const& expression,
                                 std::string& probe,std::string& error){
    std::string condition;
    // An absent property enables the pass; mipmap directives may still
    // require metadata reflection even without a program.enabled rule.
    if(expression.empty())condition="1";
    auto alpha=[](char c){return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||c=='_';};
    auto digit=[](char c){return c>='0'&&c<='9';};
    for(size_t i=0;i<expression.size();){
        char c=expression[i];
        if(c==' '||c=='\t'||c=='\r'){++i;continue;}
        if(alpha(c)){
            size_t begin=i++;
            while(i<expression.size()&&(alpha(expression[i])||digit(expression[i])))++i;
            auto name=expression.substr(begin,i-begin);
            if(name=="true")condition+=" 1 ";
            else if(name=="false")condition+=" 0 ";
            else condition+=" defined("+name+") ";
        }else if(c=='!'||c=='('||c==')'||c=='0'||c=='1'){
            condition+=' ';condition+=c;condition+=' ';++i;
        }else if((c=='&'||c=='|')&&i+1<expression.size()&&expression[i+1]==c){
            condition+=' ';condition+=expression.substr(i,2);condition+=' ';i+=2;
        }else{error="Unsupported program.enabled expression: "+expression;return false;}
    }
    if(condition.empty()||condition.size()>4096){error="Empty or oversized program.enabled expression";return false;}
    // Strip comments before collecting directives, including continuation
    // lines. No executable GLSL from a disabled program is compiled.
    std::istringstream input(source);std::string line,body;
    bool block=false,continuation=false,hasMipmap=false,hasHistory=false;
    while(std::getline(input,line)){
        for(size_t i=0;i<line.size();++i){
            if(block){
                if(i+1<line.size()&&line[i]=='*'&&line[i+1]=='/'){
                    line[i]=line[i+1]=' ';++i;block=false;
                }else line[i]=' ';
            }else if(i+1<line.size()&&line[i]=='/'&&line[i+1]=='*'){
                line[i]=line[i+1]=' ';++i;block=true;
            }else if(i+1<line.size()&&line[i]=='/'&&line[i+1]=='/'){
                line.resize(i);break;
            }
        }
        auto first=line.find_first_not_of(" \t\r");
        bool include=continuation;
        if(!continuation&&first!=std::string::npos&&line[first]=='#'){
            auto start=line.find_first_not_of(" \t",first+1);
            if(start!=std::string::npos){
                size_t end=start;
                while(end<line.size()&&alpha(line[end]))++end;
                auto word=line.substr(start,end-start);
                include=word=="define"||word=="undef"||word=="if"||word=="ifdef"||
                    word=="ifndef"||word=="elif"||word=="else"||word=="endif"||word=="error";
            }
        }
        if(!include){
            continuation=false;
            // Iris/OptiFine pass-local constants control mip generation.
            // Turn declarations into metadata macros in the same conditional
            // branches; never activate constants hidden in comments.
            std::string compact;
            for(char c:line)if(c!=' '&&c!='\t'&&c!='\r')compact+=c;
            for(unsigned n=0;n<16;++n){
                std::string canonical="constboolcolortex"+std::to_string(n)+"MipmapEnabled=";
                std::string legacy;
                if(n<4){
                    static const char* names[]={"gcolor","gdepth","gnormal","composite"};
                    legacy=std::string("constbool")+names[n]+"MipmapEnabled=";
                }else if(n<8)legacy="constboolgaux"+std::to_string(n-3)+"MipmapEnabled=";
                std::string clearCanonical="constboolcolortex"+std::to_string(n)+"Clear=";
                std::string clearLegacy=legacy;
                if(!clearLegacy.empty())clearLegacy.replace(clearLegacy.size()-14,14,"Clear=");
                bool keep=compact==clearCanonical+"false;"||(!clearLegacy.empty()&&compact==clearLegacy+"false;");
                bool clear=compact==clearCanonical+"true;"||(!clearLegacy.empty()&&compact==clearLegacy+"true;");
                if(keep||clear){
                    hasHistory=true;
                    std::string marker="OPTLEVI_HISTORY_"+std::to_string(n);
                    body+="#undef "+marker+"\n";
                    if(keep)body+="#define "+marker+" 1\n";
                    break;
                }
                bool yes=compact==canonical+"true;"||(!legacy.empty()&&compact==legacy+"true;");
                bool no=compact==canonical+"false;"||(!legacy.empty()&&compact==legacy+"false;");
                if(yes||no){
                    hasMipmap=true;
                    std::string marker="OPTLEVI_MIP_INPUT_"+std::to_string(n);
                    body+="#undef "+marker+"\n";
                    if(yes)body+="#define "+marker+" 1\n";
                    break;
                }
            }
            continue;
        }
        auto last=line.find_last_not_of(" \t\r");
        continuation=last!=std::string::npos&&line[last]=='\\';
        body+=line+'\n';
    }
    if(block||continuation){error="Unterminated directive in program.enabled probe";return false;}
    if(expression.empty()&&!hasMipmap&&!hasHistory){probe.clear();return true;}
    std::string declarations,additions;
    for(unsigned n=0;n<16;++n){
        auto index=std::to_string(n);
        auto guard="#ifdef OPTLEVI_MIP_INPUT_"+index+"\n";
        declarations+=guard+"uniform float optMipInput"+index+";\n#endif\n";
        additions+=guard+"value+=optMipInput"+index+";\n#endif\n";
        guard="#ifdef OPTLEVI_HISTORY_"+index+"\n";
        declarations+=guard+"uniform float optHistory"+index+";\n#endif\n";
        additions+=guard+"value+=optHistory"+index+";\n#endif\n";
    }
    probe=optGlesCompatibilityHeader()+body+"\n#if "+condition+"\n"+declarations+
        "layout(location=0) out vec4 optEnabledOutput;\nvoid main(){float value=1.0;\n"+
        additions+"optEnabledOutput=vec4(value);}\n"
        "#else\nlayout(location=0) out vec4 optDisabledOutput;\nvoid main(){optDisabledOutput=vec4(0.0);}\n#endif\n";
    return true;
}

// Attachment format directives are metadata, including the conventional
// block-comment form used by BSL. Preserve the declared precision rather
// than silently reducing all intermediate images to RGBA8.
static bool optReadColorFormats(std::string const& source,
                                std::vector<std::pair<unsigned,std::string>>& formats,
                                std::string& error){
    std::istringstream input(source);
    std::string line;
    while(std::getline(input,line)){
        auto comment=line.find("//");
        if(comment!=std::string::npos)line.resize(comment);
        std::string compact;
        for(char c:line)if(c!=' '&&c!='\t'&&c!='\r')compact+=c;
        if(compact.rfind("constint",0)!=0)continue;
        auto eq=compact.find("Format=",8);
        if(eq==std::string::npos||compact.empty()||compact.back()!=';')continue;
        auto name=compact.substr(8,eq-8);
        auto format=compact.substr(eq+7,compact.size()-eq-8);
        int index=-1;
        if(name.rfind("colortex",0)==0&&name.size()>8&&name.size()<=10){
            unsigned n=0;bool valid=true;
            for(size_t i=8;i<name.size();++i){
                if(name[i]<'0'||name[i]>'9'){valid=false;break;}
                n=n*10+unsigned(name[i]-'0');
            }
            if(valid&&n<16)index=int(n);
        }else{
            static char const* aliases[]={"gcolor","gdepth","gnormal","composite",
                "gaux1","gaux2","gaux3","gaux4"};
            for(unsigned i=0;i<8;++i)if(name==aliases[i])index=int(i);
        }
        // A declaration of an unused extra attachment is harmless. Actual
        // references beyond the backend limit still reject at reflection.
        if(index<0)continue;
        bool valid=!format.empty()&&format.size()<=32;
        for(char c:format)if(!((c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_'))valid=false;
        if(!valid){error="Malformed attachment format: "+name;return false;}
        bool duplicate=false;
        for(auto const& old:formats)if(old.first==unsigned(index)){
            if(old.second!=format){
                error="Conflicting attachment formats for colortex"+std::to_string(index);return false;
            }
            duplicate=true;break;
        }
        if(!duplicate)formats.emplace_back(unsigned(index),std::move(format));
    }
    return true;
}

