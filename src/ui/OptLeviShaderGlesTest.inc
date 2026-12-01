// OptLevi Java shader GPU test bench, GLES3 (Android).
//
// This deliberately tests *one* Iris/OptiFine final or composite fragment
// pass in an offscreen 320x180 preview. It DOES NOT hook RenderDragon's
// scene, replace material.bin, or execute a full Java framebuffer pipeline.
// GLSL compile is only triggered by an explicit user interaction.
#include <zlib.h>
#include <EGL/egl.h>
#include <GLES3/gl3.h>

static EGLContext gOptPreviewContext=EGL_NO_CONTEXT;
static GLuint gOptPreviewTexture=0;
static std::string gOptPreviewReport;
static std::string gOptPreviewFile;
static bool gOptPreviewSuccess=false;

static constexpr int kPreviewW=320;
static constexpr int kPreviewH=180;
static constexpr size_t kMaxShaderBytes=256*1024;
static constexpr size_t kMaxZipBytes=64*1024*1024;

static void optPreviewCheckContext() {
    EGLContext ctx=eglGetCurrentContext();
    if(ctx!=gOptPreviewContext) {
        // Old texture belongs to old context: don't delete its name on a
        // newly created context (could belong to the game).
        gOptPreviewContext=ctx;
        gOptPreviewTexture=0;
        gOptPreviewSuccess=false;
        gOptPreviewReport.clear();
    }
}

static bool optReadBounded(std::filesystem::path const& path,
                           std::string& out,size_t limit) {
    std::error_code ec;
    auto size=std::filesystem::file_size(path,ec);
    if(ec||size==0||size>limit)return false;
    std::ifstream in(path,std::ios::binary);
    if(!in)return false;
    out.resize(static_cast<size_t>(size));
    in.read(out.data(),static_cast<std::streamsize>(out.size()));
    return static_cast<size_t>(in.gcount())==out.size();
}

// Read only a single .fsh entry by ZIP central-directory lookup. Nothing is
// extracted to filesystem, and output is bounded (zip-bomb protection).
static bool optReadZipShader(std::filesystem::path const& file,
                            std::string& source,std::string& origin) {
    std::string zip;
    if(!optReadBounded(file,zip,kMaxZipBytes)||zip.size()<22)return false;
    auto* p=reinterpret_cast<unsigned char const*>(zip.data());
    size_t size=zip.size(),eocd=size;
    for(size_t i=size-22;;--i) {
        if(optLE32(p+i)==0x06054b50){eocd=i;break;}
        if(i==0||size-i>65557)break;
    }
    if(eocd==size)return false;
    size_t cd=optLE32(p+eocd+16);
    size_t count=optLE16(p+eocd+10);
    if(cd>size||count>4096)return false;
    size_t best=0,bestPos=0;
    std::string bestName;
    for(size_t n=0;n<count;n++) {
        if(cd+46>size||optLE32(p+cd)!=0x02014b50)return false;
        size_t len=optLE16(p+cd+28),extra=optLE16(p+cd+30),
               comment=optLE16(p+cd+32);
        if(len>512||cd+46+len+extra+comment>size)return false;
        std::string name(zip.data()+cd+46,len);
        std::string lower=optLower(name);
        for(char& c:lower)if(c=='\\')c='/';
        bool shaderDir=lower.rfind("shaders/",0)==0 ||
                         lower.find("/shaders/")!=std::string::npos;
        int rank=0;
        if(shaderDir && optEnds(lower,"/final.fsh"))rank=4;
        else if(shaderDir && optEnds(lower,"/composite.fsh"))rank=3;
        else if(shaderDir && optEnds(lower,"/composite1.fsh"))rank=2;
        else if(shaderDir && optEnds(lower,".fsh"))rank=1;
        if(rank>int(best) && optLE32(p+cd+24)>0 &&
           optLE32(p+cd+24)<=kMaxShaderBytes &&
           (optLE16(p+cd+10)==0||optLE16(p+cd+10)==8) &&
           (optLE16(p+cd+8)&1)==0){
            best=size_t(rank);bestPos=cd;bestName=name;
        }
        cd+=46+len+extra+comment;
    }
    if(best==0)return false;
    size_t unpacked=optLE32(p+bestPos+24);
    size_t packed=optLE32(p+bestPos+20);
    size_t local=optLE32(p+bestPos+42);
    auto method=optLE16(p+bestPos+10);
    if(local>size||local+30>size||optLE32(p+local)!=0x04034b50)return false;
    size_t data=local+30+optLE16(p+local+26)+optLE16(p+local+28);
    if(data>size||packed>size-data||packed>kMaxShaderBytes)return false;
    if(method==0) {
        if(packed!=unpacked)return false;
        source.assign(zip.data()+data,packed);
    }else{
        source.resize(unpacked);
        z_stream zs{};
        if(inflateInit2(&zs,-MAX_WBITS)!=Z_OK)return false;
        zs.next_in=(Bytef*)(p+data);
        zs.avail_in=static_cast<uInt>(packed);
        zs.next_out=(Bytef*)source.data();
        zs.avail_out=static_cast<uInt>(unpacked);
        int status=inflate(&zs,Z_FINISH);
        bool ok=status==Z_STREAM_END&&zs.total_out==unpacked;
        inflateEnd(&zs);
        if(!ok){source.clear();return false;}
    }
    origin=bestName;
    return true;
}

#include "OptLeviJavaPack.inc"

static bool optReadJavaShader(OptPackInfo const& pack,
                              std::string& source,std::string& origin) {
    return optReadJavaFinalPass(pack,source,origin);
}

#include "OptLeviShaderCompiler.inc"

// Decode only explicit pack-owned PNG resources. ZIP member reads are
// separately bounded from shader source reads; decoded dimensions are
// checked before allocation. No placeholder noise/geometry image is made.
static bool optLoadCompositeTextures(
    OptPackInfo const& pack,std::string const& properties,
    std::vector<modmenu::android::shaderworld::PackTexture>& images,
    std::string& error){
    std::istringstream input(properties);
    std::string line;
    std::set<std::string> used;
    size_t total=0;
    auto trim=[](std::string const& s){
        auto first=s.find_first_not_of(" \t\r");
        if(first==std::string::npos)return std::string{};
        return s.substr(first,s.find_last_not_of(" \t\r")-first+1);
    };
    while(std::getline(input,line)){
        auto eq=line.find('=');
        if(eq==std::string::npos)continue;
        auto key=trim(line.substr(0,eq));
        std::string sampler;
        bool noise=key=="texture.noise";
        if(noise)sampler="noisetex";
        else if(key.rfind("texture.composite.",0)==0)
            sampler=key.substr(std::string("texture.composite.").size());
        else continue;
        auto path=trim(line.substr(eq+1));
        bool valid=!sampler.empty()&&sampler.size()<64;
        for(char c:sampler)if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||
                                  (c>='0'&&c<='9')||c=='_'))valid=false;
        if(!valid||!used.insert(sampler).second||images.size()>=8||
           path.empty()||path[0]=='/'||!optEnds(optLower(path),".png")){
            error="Unsupported composite texture property: "+key;return false;
        }
        std::string bytes;
        if(!optReadJavaMember(pack,"shaders/"+path,bytes,4*1024*1024)){
            error="Cannot read pack texture: "+path;return false;
        }
        auto* raw=reinterpret_cast<unsigned char const*>(bytes.data());
        int width=0,height=0,channels=0;
        if(!stbi_info_from_memory(raw,int(bytes.size()),&width,&height,&channels)||
           width<=0||height<=0||width>2048||height>2048||
           std::uint64_t(width)*height*4+total>16ull*1024*1024){
            error="Invalid or oversized pack PNG: "+path;return false;
        }
        auto* pixels=stbi_load_from_memory(raw,int(bytes.size()),&width,&height,&channels,4);
        if(!pixels){error="Cannot decode pack PNG: "+path;return false;}
        size_t size=size_t(width)*height*4;
        modmenu::android::shaderworld::PackTexture image;
        image.sampler=std::move(sampler);image.width=width;image.height=height;
        image.nearest=noise;
        image.rgba.assign(pixels,pixels+size);
        stbi_image_free(pixels);
        total+=size;images.push_back(std::move(image));
    }
    return true;
}

// Read the explicit literal orthographic shadow directives used by BSL.
// Unknown expressions/conflicting declarations leave automatic camera off.
static bool optReadShadowSettings(std::string const& source,
                                  modmenu::android::shaderbridge::camera::ShadowSettings& settings){
    std::istringstream input(source);std::string line;
    std::map<std::string,double> seen;
    bool block=false;
    while(std::getline(input,line)){
        std::string code;
        for(size_t i=0;i<line.size();++i){
            if(block){if(i+1<line.size()&&line.compare(i,2,"*/")==0){block=false;++i;}continue;}
            if(i+1<line.size()&&line.compare(i,2,"//")==0)break;
            if(i+1<line.size()&&line.compare(i,2,"/*")==0){block=true;++i;continue;}
            code+=line[i];
        }
        auto at=code.find_first_not_of(" \t\r");
        if(at==std::string::npos||code.compare(at,6,"const ")!=0)continue;
        auto eq=code.find('=',at),end=code.find(';',at);
        if(eq==std::string::npos||end==std::string::npos||end<eq)continue;
        std::istringstream decl(code.substr(at,eq-at));std::string qualifier,type,key,extra;
        if(!(decl>>qualifier>>type>>key)||decl>>extra)continue;
        if(key=="shadowMapFov")return false;
        if(key!="shadowMapResolution"&&key!="shadowDistance"&&key!="shadowNearPlane"&&
           key!="shadowFarPlane"&&key!="shadowIntervalSize"&&key!="sunPathRotation")continue;
        std::istringstream value(code.substr(eq+1,end-eq-1));double n=0;
        if(!(value>>n)||value>>extra||!std::isfinite(n))return false;
        auto old=seen.find(key);if(old!=seen.end()&&old->second!=n)return false;
        seen[key]=n;
        if(key=="shadowMapResolution"){
            if(type!="int"||n<16||n>8192||std::floor(n)!=n)return false;
            settings.resolution=int(n);
        }else{
            if(type!="float")return false;
            if(key=="shadowDistance")settings.distance=float(n);
            else if(key=="shadowNearPlane")settings.nearPlane=float(n);
            else if(key=="shadowFarPlane")settings.farPlane=float(n);
            else if(key=="shadowIntervalSize")settings.interval=float(n);
            else if(key=="sunPathRotation")settings.rotation=float(n);
        }
    }
    return modmenu::android::shaderbridge::camera::validShadowSettings(settings);
}

static bool optReadJavaProfiles(OptPackInfo const& pack,std::vector<std::string>& names,std::string& error){
    using namespace modmenu::android::shaderworld;
    std::string properties;profiles::Definitions definitions;
    names.clear();
    if(!optReadJavaMember(pack,"shaders/shaders.properties",properties))return true;
    if(!profiles::read(properties,definitions,error))return false;
    for(auto const& entry:definitions)names.push_back(entry.first);
    return true;
}
static bool optBuildJavaPipeline(
    OptPackInfo const& pack,
    std::vector<modmenu::android::shaderworld::Pass>& passes,
    std::string& error,std::string const& profile={}) {
    using modmenu::android::shaderworld::Pass;
    OptJavaArchiveScope archiveScope;
    passes.clear();
    gOptJavaSourceError.clear();
    // An Iris shader can include arbitrary geometry stages. We implement
    // the post-render composite subset only. Do not claim a G-buffer
    // pipeline merely because some post passes happen to compile.
    // Prefer dimension-specific programs, then the root program.
    // Do not select Nether or End while using the Overworld adapter.
    auto resolve=[&](std::string const& name,std::string& member,std::string& raw){
        for(auto const& prefix:{std::string("shaders/world0/"),std::string("shaders/")}){
            auto candidate=prefix+name+".fsh";
            if(optReadJavaMember(pack,candidate,raw)){
                member=std::move(candidate);return true;
            }
        }
        return false;
    };
    // Buffer flip overrides, program scales and per-buffer dimensions require
    // distinct semantics. Reject those rather than presenting an invalid graph.
    std::string properties;
    std::vector<std::pair<std::string,std::string>> enabledRules,alphaRules;
    std::vector<modmenu::android::shaderworld::BufferScale> scales;
    bool nativeTerrainPhase=false,directTerrainColor=false;
    if(optReadJavaMember(pack,"shaders/shaders.properties",properties)){
        std::istringstream input(properties);std::string line;
        while(std::getline(input,line)){
            auto at=line.find_first_not_of(" \t\r");
            if(at==std::string::npos||line[at]=='#')continue;
            auto eq=line.find('=',at);
            if(eq!=std::string::npos){
                auto last=line.find_last_not_of(" \t\r",eq-1);
                auto key=line.substr(at,last-at+1);
                if(key=="optlevi.directTerrainColor"){
                    std::istringstream value(line.substr(eq+1));std::string mode,extra;
                    if(!(value>>mode)||mode!="true"||value>>extra){error="Invalid direct terrain color property";return false;}
                    directTerrainColor=true;continue;
                }
                if(key=="optlevi.nativeTerrainPhase"){
                    std::istringstream value(line.substr(eq+1));std::string mode,extra;
                    if(!(value>>mode)||mode!="true"||value>>extra){error="Invalid native terrain phase property";return false;}
                    nativeTerrainPhase=true;continue;
                }
                if(key.rfind("size.buffer.colortex",0)==0){
                    auto suffix=key.substr(std::string("size.buffer.colortex").size());
                    unsigned index=0;bool valid=!suffix.empty();
                    for(char c:suffix)if(c>='0'&&c<='9')index=index*10+unsigned(c-'0');
                    else valid=false;
                    if(!valid||index==0||index>=16){error="Invalid Java buffer size target: "+key;return false;}
                    std::istringstream value(line.substr(eq+1));float w=0,h=0;std::string extra;
                    if(!(value>>w>>h)||value>>extra||!std::isfinite(w)||!std::isfinite(h)||
                       w<0.125f||w>1.0f||h<0.125f||h>1.0f){
                        error="Unsupported Java buffer scale: "+key;return false;
                    }
                    if(std::any_of(scales.begin(),scales.end(),[&](auto const& s){return s.index==index;})){
                        error="Duplicate Java buffer scale: "+key;return false;
                    }
                    scales.push_back({index,w,h});continue;
                }
                if(key.rfind("alphaTest.",0)==0){
                    alphaRules.emplace_back(key.substr(10),line.substr(eq+1));continue;
                }
                if(key.rfind("program.",0)==0&&optEnds(key,".enabled")){
                    enabledRules.emplace_back(key,line.substr(eq+1));
                    continue;
                }
            }
            for(auto const* prefix:{"flip.","scale.composite",
                                    "blend.composite","program.composite","program.world0.composite",
                                    "scale.deferred","blend.deferred","program.deferred","program.world0/deferred"}){
                if(line.compare(at,std::strlen(prefix),prefix)==0){
                    error="Unsupported Java pipeline property: "+line.substr(at,120);
                    return false;
                }
            }
        }
    }
    modmenu::android::shaderworld::profiles::Definitions definitions;
    modmenu::android::shaderworld::profiles::Settings settings;
    std::set<std::string> applied;
    if(!profile.empty()&&(!modmenu::android::shaderworld::profiles::read(properties,definitions,error)||
        !modmenu::android::shaderworld::profiles::resolve(definitions,profile,settings,error)))return false;
    auto applyProfile=[&](std::string& source){
        return modmenu::android::shaderworld::profiles::apply(source,settings,applied,error);
    };
    std::vector<modmenu::android::shaderworld::custom::Rule> calculated;
    if(!modmenu::android::shaderworld::custom::parse(properties,calculated,error))return false;
    std::optional<float> eyeHalfLife;
    auto readEyeHalfLife=[&](std::string const& source){
        auto tokens=optShaderTokens(source);
        auto at=[&](size_t i){return i<tokens.size()?source.substr(tokens[i].begin,tokens[i].end-tokens[i].begin):std::string{};};
        for(size_t i=0;i+5<tokens.size();++i){
            if(at(i)!="const"||at(i+1)!="float"||at(i+2)!="eyeBrightnessHalflife"||at(i+3)!="=")continue;
            auto number=at(i+4);
            if(!number.empty()&&(number.back()=='f'||number.back()=='F'))number.pop_back();
            std::istringstream value(number);float n=0;std::string extra;
            if(at(i+5)!=";"||!(value>>n)||value>>extra||!std::isfinite(n)||n<0||n>36000||
               (eyeHalfLife&&*eyeHalfLife!=n)){
                error="Unsupported or conflicting eyeBrightnessHalflife directive";return false;
            }
            eyeHalfLife=n;
        }
        return true;
    };
    size_t total=0;
    std::vector<std::pair<unsigned,std::string>> colorFormats;
    auto append=[&](std::string const& name,bool finalPass)->bool {
        std::string member,raw;
        if(!resolve(name,member,raw)){
            if(finalPass){error="Missing Overworld final.fsh";return false;}
            return true;
        }
        std::string expanded;std::set<std::string> stack;size_t bytes=0;
        if(!optExpandJavaMember(pack,member,expanded,stack,bytes,0)){
            error=gOptJavaSourceError;return false;
        }
        if(!applyProfile(expanded)||!readEyeHalfLife(expanded)){error=member+": "+error;return false;}
        if(!optReadColorFormats(expanded,colorFormats,error)){error=member+": "+error;return false;}
        std::string expression,probe;
        bool hasRule=false;
        // Dimension-specific properties override root defaults.
        for(auto const& rule:enabledRules)
            if(rule.first=="program."+name+".enabled"){expression=rule.second;hasRule=true;}
        for(auto const& rule:enabledRules)
            if(rule.first=="program.world0/"+name+".enabled"){expression=rule.second;hasRule=true;}
        if(hasRule&&finalPass){error="Conditional final pass is not supported";return false;}
        if(hasRule&&expression.find_first_not_of(" \t\r")==std::string::npos){
            error=member+": empty program.enabled expression";return false;
        }
        if(!optBuildEnabledProbe(expanded,expression,probe,error)){
            error=member+": "+error;return false;
        }
        // Static fallback target for final/diagnostic passes. Composite
        // targets are reflected after the driver evaluates conditional GLSL.
        std::vector<unsigned> targets{0};
        // Resolve the vertex companion from the SAME dimension/program as
        // the fragment. Its include tree is independent, as in Java.
        std::string vertexMember=member.substr(0,member.size()-4)+".vsh";
        std::string vertexRaw,vertex;
        if(optReadJavaMember(pack,vertexMember,vertexRaw)){
            std::string vertexExpanded;
            std::set<std::string> vertexStack;size_t vertexBytes=0;
            if(!optExpandJavaMember(pack,vertexMember,vertexExpanded,vertexStack,vertexBytes,0)){
                error=gOptJavaSourceError;return false;
            }
            if(!applyProfile(vertexExpanded)||!readEyeHalfLife(vertexExpanded)){error=vertexMember+": "+error;return false;}
            if(!optReadColorFormats(vertexExpanded,colorFormats,error)){error=vertexMember+": "+error;return false;}
            vertex=optTranslateFullscreenVertex(std::move(vertexExpanded));
        }
        std::string translated;
        if(!optTranslateRoutedComposite(std::move(expanded),!vertex.empty(),translated,error,{},finalPass)){
            error=member+": "+error;return false;
        }
        total+=translated.size()+vertex.size()+probe.size();
        if(total>4*1024*1024 || passes.size()>=24){
            error="Java composite graph exceeds source/pass budget";return false;
        }
        passes.push_back(Pass{member,std::move(translated),std::move(targets),finalPass,std::move(vertex),!finalPass});
        passes.back().enabledProbe=std::move(probe);
        passes.back().deferred=name.rfind("deferred",0)==0;
        return true;
    };
    // Deferred passes run at an explicit opaque-stage marker. The remaining
    // composite passes run after translucent rendering.
    if(!append("deferred",false))return false;
    for(unsigned i=1;i<=15;++i)
        if(!append("deferred"+std::to_string(i),false))return false;
    if(!append("composite",false))return false;
    for(unsigned i=1;i<=22;++i)
        if(!append("composite"+std::to_string(i),false))return false;
    if(!append("final",true))return false;
    // Geometry and shadow are separate linked programs, not fullscreen
    // passes. Load actual original vertex/fragment pairs for the adapter.
    // Their active attributes and uniform resources will be reflected on
    // the render thread. The existing combined source budget also covers them.
    for(auto const* name:{"gbuffers_basic","gbuffers_line","gbuffers_textured","gbuffers_textured_lit",
        "gbuffers_terrain","gbuffers_terrain_solid","gbuffers_terrain_cutout",
        "gbuffers_water","gbuffers_entities","gbuffers_entities_translucent","gbuffers_lightning",
        "gbuffers_block","gbuffers_block_translucent","gbuffers_particles","gbuffers_particles_translucent",
        "gbuffers_hand","gbuffers_hand_water","gbuffers_skybasic",
        "gbuffers_skytextured","gbuffers_clouds","gbuffers_weather",
        "gbuffers_armor_glint","gbuffers_beaconbeam","gbuffers_damagedblock",
        "gbuffers_entities_glowing","gbuffers_spidereyes","shadow","shadow_solid",
        "shadow_cutout","shadow_water","shadow_entities","shadow_block"}){
        std::string member,raw;
        if(!resolve(name,member,raw))continue;
        std::string fragmentSource,vertexSource;
        std::set<std::string> stack;size_t bytes=0;
        if(!optExpandJavaMember(pack,member,fragmentSource,stack,bytes,0)){
            error=gOptJavaSourceError;return false;
        }
        auto vertexMember=member.substr(0,member.size()-4)+".vsh";
        stack.clear();bytes=0;
        if(!optExpandJavaMember(pack,vertexMember,vertexSource,stack,bytes,0)){
            error=vertexMember+": "+gOptJavaSourceError;return false;
        }
        if(!applyProfile(vertexSource)||!applyProfile(fragmentSource)||!readEyeHalfLife(vertexSource)||!readEyeHalfLife(fragmentSource)){error=member+": "+error;return false;}
        modmenu::android::shaderworld::GeometryProgram program;
        program.name=name;program.shadow=program.name.rfind("shadow",0)==0;
        if(program.name=="shadow"){
            modmenu::android::shaderbridge::camera::ShadowSettings config;
            if(optReadShadowSettings(vertexSource,config))passes.front().shadowSettings=config;
        }
        std::string expression,alpha,condition;
        bool hasRule=false,hasAlpha=false;
        for(auto const& rule:enabledRules)if(rule.first=="program."+program.name+".enabled"){expression=rule.second;hasRule=true;}
        for(auto const& rule:enabledRules)if(rule.first=="program.world0/"+program.name+".enabled"){expression=rule.second;hasRule=true;}
        if(hasRule){
            if(expression.find_first_not_of(" \t\r")==std::string::npos){
                error=member+": empty program.enabled expression";return false;
            }
            if(!optBuildEnabledProbe(fragmentSource,expression,program.enabledProbe,error)){
                error=member+": "+error;return false;
            }
        }
        for(auto const& rule:alphaRules)if(rule.first==program.name){alpha=rule.second;hasAlpha=true;}
        for(auto const& rule:alphaRules)if(rule.first=="world0/"+program.name){alpha=rule.second;hasAlpha=true;}
        if(hasAlpha&&!optAlphaCondition(alpha,condition,error)){error=member+": "+error;return false;}
        program.vertex=optTranslateGeometryVertex(std::move(vertexSource));
        if(!optTranslateGeometryFragment(std::move(fragmentSource),program.fragment,error,condition)){
            error=member+": "+error;return false;
        }
        total+=program.vertex.size()+program.fragment.size()+program.enabledProbe.size();
        if(total>12*1024*1024){error="Java geometry source budget exceeded";return false;}
        passes.front().geometryPrograms.push_back(std::move(program));
    }
    for(auto const& entry:settings)if(!applied.count(entry.first)){
        error="Profile option not found in selected programs: "+entry.first;return false;
    }
    std::string blockProperties;
    if(optReadJavaMember(pack,"shaders/block.properties",blockProperties)){
        if(!modmenu::android::shaderworld::mesh::parseBlockRules(blockProperties,passes.front().blockRules,error)){
            error="block.properties: "+error;return false;
        }
    }
    // Default clear colors are standardized by Iris. Do not opt into
    // clearing missing geometry attachments for packs with custom clear
    // colors, or geometry-local persistence directives not yet supported.
    bool defaultClears=!nativeTerrainPhase&&!directTerrainColor&&!colorFormats.empty();
    auto customColor=[](std::string const& source){
        for(unsigned n=0;n<16;++n)
            if(source.find("colortex"+std::to_string(n)+"ClearColor")!=std::string::npos)return true;
        for(auto name:{"gcolor","gdepth","gnormal","composite","gaux1","gaux2","gaux3","gaux4"})
            if(source.find(std::string(name)+"ClearColor")!=std::string::npos)return true;
        return false; // shadowcolor clear metadata is independent
    };
    for(auto const& p:passes)
        defaultClears=defaultClears&&!customColor(p.vertex)&&!customColor(p.fragment);
    for(auto const& g:passes.front().geometryPrograms){
        defaultClears=defaultClears&&!customColor(g.vertex)&&!customColor(g.fragment);
        for(auto const* source:{&g.vertex,&g.fragment}){
            std::string compact;
            for(char ch:*source)if(ch!=' '&&ch!='\t'&&ch!='\r')compact+=ch;
            if(compact.find("Clear=false")!=std::string::npos)defaultClears=false;
        }
    }
    passes.front().declaredBufferClears=defaultClears;
    if(eyeHalfLife)passes.front().eyeBrightnessHalfLife=*eyeHalfLife;
    passes.front().colorFormats=std::move(colorFormats);
    passes.front().bufferScales=std::move(scales);
    passes.front().nativeTerrainPhase=nativeTerrainPhase;
    passes.front().directTerrainColor=directTerrainColor;
    if(directTerrainColor&&(nativeTerrainPhase||passes.size()!=1||!passes.front().finalPass||
       passes.front().geometryPrograms.size()!=1||
       passes.front().geometryPrograms.front().name!="gbuffers_terrain"||
       passes.front().geometryPrograms.front().shadow||passes.front().shadowSettings||
       !passes.front().blockRules.empty()||!passes.front().bufferScales.empty())){
        error="Direct terrain color supports only a display-ready gbuffers_terrain and passthrough final";return false;
    }
    if(nativeTerrainPhase&&(!passes.front().geometryPrograms.empty()||std::any_of(passes.begin(),passes.end(),[](auto const& p){return p.deferred;}))){
        error="Native terrain phase is only available to explicit fullscreen terrain effects";return false;
    }
    passes.front().customUniforms=std::move(calculated);
    if(!optLoadCompositeTextures(pack,properties,passes.front().packTextures,error)){
        passes.clear();return false;
    }
    return !passes.empty();
}

static GLuint optCompile(GLenum kind,std::string const& code,std::string& report) {
    GLuint shader=glCreateShader(kind);
    if(!shader){report+="glCreateShader failed\n";return 0;}
    const char* p=code.c_str();
    glShaderSource(shader,1,&p,nullptr);
    glCompileShader(shader);
    GLint ok=GL_FALSE;
    glGetShaderiv(shader,GL_COMPILE_STATUS,&ok);
    GLint n=0;
    glGetShaderiv(shader,GL_INFO_LOG_LENGTH,&n);
    if(n>1) {
        std::string log(static_cast<size_t>(std::min(n,8192)),'\0');
        GLsizei got=0;
        glGetShaderInfoLog(shader,GLsizei(log.size()),&got,log.data());
        log.resize(std::max(0,int(got)));
        report+=log+"\n";
    }
    if(ok!=GL_TRUE){glDeleteShader(shader);return 0;}
    return shader;
}

static bool optRenderFragment(std::string const& source,
                              std::string& diagnostics) {
    if(eglGetCurrentContext()==EGL_NO_CONTEXT) {
        diagnostics="No OpenGL ES context is available";
        return false;
    }
    optPreviewCheckContext();
    static const char* vertex=R"(#version 300 es
precision highp float;
out vec2 texcoord;
out vec2 texCoord;
out vec2 vTexCoord;
void main(){
    vec2 pos=vec2(float((gl_VertexID<<1)&2),float(gl_VertexID&2));
    texcoord=pos;
    texCoord=pos;
    vTexCoord=pos;
    gl_Position=vec4(pos*2.0-1.0,0.0,1.0);
}
)";
    GLuint vs=optCompile(GL_VERTEX_SHADER,vertex,diagnostics);
    if(!vs)return false;
    GLuint fs=optCompile(GL_FRAGMENT_SHADER,optTranslateFinal(source),diagnostics);
    if(!fs){glDeleteShader(vs);return false;}
    GLuint program=glCreateProgram();
    glAttachShader(program,vs);
    glAttachShader(program,fs);
    glLinkProgram(program);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint linked=GL_FALSE;
    glGetProgramiv(program,GL_LINK_STATUS,&linked);
    if(linked!=GL_TRUE){
        diagnostics+="GLSL link error (unsupported Iris pass interface)\n";
        GLint n=0;glGetProgramiv(program,GL_INFO_LOG_LENGTH,&n);
        if(n>1){
            std::string log(static_cast<size_t>(std::min(n,8192)),'\0');
            GLsizei got=0;glGetProgramInfoLog(program,GLsizei(log.size()),&got,log.data());
            log.resize(std::max(0,int(got)));diagnostics+=log;
        }
        glDeleteProgram(program);
        return false;
    }

    GLint savedFbo=0,savedProgram=0,savedVao=0,savedActive=0,
          savedTexture=0,savedViewport[4]{},savedPack=4;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING,&savedFbo);
    glGetIntegerv(GL_CURRENT_PROGRAM,&savedProgram);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING,&savedVao);
    glGetIntegerv(GL_VIEWPORT,savedViewport);
    glGetIntegerv(GL_ACTIVE_TEXTURE,&savedActive);
    glActiveTexture(GL_TEXTURE0);
    glGetIntegerv(GL_TEXTURE_BINDING_2D,&savedTexture);
    glGetIntegerv(GL_UNPACK_ALIGNMENT,&savedPack);
    GLboolean blend=glIsEnabled(GL_BLEND),depth=glIsEnabled(GL_DEPTH_TEST),
              scissor=glIsEnabled(GL_SCISSOR_TEST);

    GLuint scene=0,fbo=0,vao=0,result=0;
    std::vector<unsigned char> gradient(kPreviewW*kPreviewH*4);
    for(int y=0;y<kPreviewH;y++)for(int x=0;x<kPreviewW;x++) {
        size_t at=4*size_t(y*kPreviewW+x);
        gradient[at+0]=static_cast<unsigned char>(x*255/(kPreviewW-1));
        gradient[at+1]=static_cast<unsigned char>(y*255/(kPreviewH-1));
        gradient[at+2]=150;gradient[at+3]=255;
    }
    glPixelStorei(GL_UNPACK_ALIGNMENT,1);
    glGenTextures(1,&scene);
    glBindTexture(GL_TEXTURE_2D,scene);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,kPreviewW,kPreviewH,0,GL_RGBA,
                 GL_UNSIGNED_BYTE,gradient.data());
    glGenTextures(1,&result);
    glBindTexture(GL_TEXTURE_2D,result);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,kPreviewW,kPreviewH,0,GL_RGBA,
                 GL_UNSIGNED_BYTE,nullptr);
    glGenFramebuffers(1,&fbo);
    glBindFramebuffer(GL_FRAMEBUFFER,fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,
                            GL_TEXTURE_2D,result,0);
    bool ok=glCheckFramebufferStatus(GL_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE;
    if(ok) {
        glDisable(GL_BLEND);glDisable(GL_DEPTH_TEST);glDisable(GL_SCISSOR_TEST);
        glViewport(0,0,kPreviewW,kPreviewH);
        glUseProgram(program);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D,scene);
        for(char const* name:{"colortex0","gcolor","texture","tex","colortex1"}) {
            GLint loc=glGetUniformLocation(program,name);
            if(loc>=0)glUniform1i(loc,0);
        }
        for(char const* name:{"viewWidth"}) {
            GLint loc=glGetUniformLocation(program,name);
            if(loc>=0)glUniform1f(loc,float(kPreviewW));
        }
        GLint height=glGetUniformLocation(program,"viewHeight");
        if(height>=0)glUniform1f(height,float(kPreviewH));
        GLint aspect=glGetUniformLocation(program,"aspectRatio");
        if(aspect>=0)glUniform1f(aspect,float(kPreviewW)/float(kPreviewH));
        GLint time=glGetUniformLocation(program,"frameTimeCounter");
        if(time>=0)glUniform1f(time,0.0f);
        glGenVertexArrays(1,&vao);
        glBindVertexArray(vao);
        glDrawArrays(GL_TRIANGLES,0,3);
        ok=glGetError()==GL_NO_ERROR;
        if(!ok)diagnostics+="GLES preview draw failed\n";
    }else diagnostics+="GLES offscreen framebuffer incomplete\n";
    glBindFramebuffer(GL_FRAMEBUFFER,GLuint(savedFbo));
    glUseProgram(GLuint(savedProgram));
    glBindVertexArray(GLuint(savedVao));
    glViewport(savedViewport[0],savedViewport[1],savedViewport[2],savedViewport[3]);
    if(blend)glEnable(GL_BLEND);else glDisable(GL_BLEND);
    if(depth)glEnable(GL_DEPTH_TEST);else glDisable(GL_DEPTH_TEST);
    if(scissor)glEnable(GL_SCISSOR_TEST);else glDisable(GL_SCISSOR_TEST);
    glBindTexture(GL_TEXTURE_2D,GLuint(savedTexture));
    glActiveTexture(GLenum(savedActive));
    glPixelStorei(GL_UNPACK_ALIGNMENT,savedPack);
    if(vao)glDeleteVertexArrays(1,&vao);
    if(fbo)glDeleteFramebuffers(1,&fbo);
    if(scene)glDeleteTextures(1,&scene);
    glDeleteProgram(program);
    if(ok){
        if(gOptPreviewTexture)glDeleteTextures(1,&gOptPreviewTexture);
        gOptPreviewTexture=result;
        diagnostics+="GLES3 compiled and drew 1 final/composite pass to an offscreen texture.";
        return true;
    }
    if(result)glDeleteTextures(1,&result);
    return false;
}

static void optTestSelectedShader(OptPackInfo const* pack) {
    std::string src,origin;
    if(!pack) {
        origin="Built-in GLES3 diagnostic shader";
        src=R"(#version 300 es
precision highp float;
in vec2 texcoord;
uniform sampler2D colortex0;
out vec4 unusedOutput;
void main(){unusedOutput=vec4(1.0)-texture(colortex0,texcoord);unusedOutput.a=1.0;}
)";
        // A test shader must use optFragColor for the real transform pipeline.
        optReplaceAll(src,"out vec4 unusedOutput;","");
        optReplaceAll(src,"unusedOutput","optFragColor");
    }else if(!optReadJavaShader(*pack,src,origin)) {
        gOptPreviewSuccess=false;
        gOptPreviewReport=gOptJavaSourceError.empty()?
            "No directly testable final/composite shader found":gOptJavaSourceError;
        gOptPreviewFile.clear();
        return;
    }
    gOptPreviewFile=origin;
    gOptPreviewReport.clear();
    gOptPreviewSuccess=optRenderFragment(src,gOptPreviewReport);
}
