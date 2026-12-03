#pragma once
#include <zlib.h>
#include <filesystem>
#include <fstream>
#include <vector>
#include <map>
#include <memory>
#include <cstdint>
#include <algorithm>
#include <string>
#include <set>
#include <sstream>
#include <functional>
#include "../compiler/GlslEs.h"
namespace optlevi::engine::shaderpack {
struct Stage {std::string name,vertex,fragment;};
struct Pack {
    std::string name,vertex,fragment,reason,inventory;
    std::vector<Stage> composite;
    bool executable()const{return reason.empty()&&!vertex.empty()&&!fragment.empty();}
};
inline uint32_t le16(unsigned char const* p){return uint32_t(p[0])|(uint32_t(p[1])<<8);}
inline uint32_t le32(unsigned char const* p){return le16(p)|(le16(p+2)<<16);}
inline bool suffix(std::string const& s,std::string const& t){return s.size()>=t.size()&&s.compare(s.size()-t.size(),t.size(),t)==0;}
inline bool safePath(std::string const& p){
    if(p.empty()||p.size()>1024||p.front()=='/'||p.find('\\')!=p.npos||p.find(':')!=p.npos||p.find('\0')!=p.npos)return false;
    for(size_t i=0;i<p.size();){
        size_t e=p.find('/',i);if(e==p.npos)e=p.size();
        auto s=p.substr(i,e-i);if(s.empty()||s=="."||s=="..")return false;i=e+1;
    }
    return true;
}
// Bounded ZIP32 reader. No archive entry is written to disk. Only the
// final shader pair is decompressed; other stages remain catalogued.
inline std::shared_ptr<const Pack> inspectZip(std::filesystem::path const& path){
    auto p=std::make_shared<Pack>();p->name=path.filename().string();
    auto fail=[&](const char* s)->std::shared_ptr<const Pack>{p->reason=s;return p;};
    std::ifstream f(path,std::ios::binary|std::ios::ate);
    auto size=f.tellg();
    if(!f||size<22||size>64*1024*1024)return fail("Unreadable or oversized ZIP");
    std::vector<unsigned char> data(static_cast<size_t>(size));
    f.seekg(0);if(!f.read(reinterpret_cast<char*>(data.data()),static_cast<std::streamsize>(size)))return fail("ZIP read failed");
    size_t end=data.size()-22,lower=data.size()>65557?data.size()-65557:0;
    for(;;--end){
        if(le32(data.data()+end)==0x06054b50&&end+22+le16(data.data()+end+20)==data.size())break;
        if(end==lower)return fail("Invalid ZIP directory");
    }
    auto e=data.data()+end;
    auto count=le16(e+10),bytes=le32(e+12),off=le32(e+16);
    if(le16(e+4)||le16(e+6)||le16(e+8)!=count||!count||count>8192||
       bytes>8*1024*1024||uint64_t(off)+bytes!=end)return fail("Unsupported ZIP directory");
    struct Entry{uint32_t offset,packed,plain,crc,method,flags;std::string name;};
    std::map<std::string,Entry> entries;
    size_t cursor=off;
    for(unsigned i=0;i<count;++i){
        if(cursor+46>end||le32(data.data()+cursor)!=0x02014b50)return fail("Truncated ZIP directory");
        auto h=data.data()+cursor;
        auto n=le16(h+28),x=le16(h+30),c=le16(h+32);
        if(!n||cursor+46+n+x+c>end||le16(h+34))return fail("Invalid ZIP entry");
        std::string name(reinterpret_cast<char const*>(h+46),n);
        if(!safePath(name))return fail("Unsafe ZIP path");
        Entry item{le32(h+42),le32(h+20),le32(h+24),le32(h+16),le16(h+10),le16(h+8),name};
        if(!entries.emplace(name,std::move(item)).second)return fail("Duplicate ZIP entry");
        cursor+=46+n+x+c;
    }
    if(cursor!=end)return fail("Invalid directory size");
    // Inventory recognizes dimension wrappers and source libraries independently
    // of whether their native resource contract is supported.
    std::set<std::string> roots;
    unsigned geometry=0,shadow=0,composites=0,finals=0,includes=0;
    bool properties=false;
    for(auto const& [name,item]:entries){
        (void)item;
        auto at=name.find("shaders/");
        if(at==name.npos||(at&&name[at-1]!='/'))continue;
        roots.insert(name.substr(0,at+8));
        auto leaf=name.substr(name.find_last_of('/')+1);
        if(suffix(leaf,".vsh")||suffix(leaf,".fsh")){
            if(leaf.rfind("gbuffers",0)==0)++geometry;
            if(leaf.rfind("shadow",0)==0)++shadow;
            if(leaf.rfind("composite",0)==0)++composites;
            if(leaf=="final.vsh"||leaf=="final.fsh")++finals;
        }
        if(suffix(leaf,".glsl"))++includes;
        if(leaf=="shaders.properties")properties=true;
    }
    p->inventory="geometry="+std::to_string(geometry)+" shadow="+std::to_string(shadow)+
        " composite="+std::to_string(composites)+" final="+std::to_string(finals)+
        " libraries="+std::to_string(includes)+" properties="+std::to_string(properties);
    if(roots.size()!=1)return fail("Requires one shader root");
    std::string root=*roots.begin();
    // Dimension-specific programs are inventoried, never silently substituted.
    std::string stageRoot=root;
    if(!entries.count(root+"final.vsh")&&entries.count(root+"world0/final.vsh"))stageRoot=root+"world0/";
    if(!entries.count(stageRoot+"final.vsh")||!entries.count(stageRoot+"final.fsh"))
        return fail("Java shader pack detected; final stage missing");
    if(geometry||shadow||properties)return fail("JSE requires geometry/shadow/properties adapters for this pack");
    if(stageRoot!=root)return fail("Dimension overrides require dimension-aware execution");
    std::vector<std::string> stages;
    for(auto const& [name,item]:entries){
        (void)item;
        if(name.compare(0,root.size(),root)!=0)continue;
        auto leaf=name.substr(root.size());
        if(suffix(leaf,".gsh")||suffix(leaf,".csh")||suffix(leaf,".tcs")||suffix(leaf,".tes"))
            return fail("Unsupported shader stage");
        if(!suffix(leaf,".vsh")&&!suffix(leaf,".fsh"))continue;
        auto base=leaf.substr(0,leaf.size()-4);
        if(base=="final")continue;
        const bool deferred=base.rfind("deferred",0)==0;
        if(!deferred&&base.rfind("composite",0)!=0)return fail("Unsupported geometry or deferred stage");
        auto number=base.substr(deferred?8:9);
        if(!number.empty()&&(number.size()>2||number[0]=='0'||number.find_first_not_of("0123456789")!=number.npos))
            return fail("Unsupported composite name");
        if(!entries.count(root+base+".vsh")||!entries.count(root+base+".fsh"))
            return fail("Unpaired composite program");
        if(suffix(leaf,".vsh"))stages.push_back(base);
    }
    if(stages.size()>8)return fail("JSE supports at most eight deferred/composite passes");
    auto ordinal=[](std::string const& s){bool d=s.rfind("deferred",0)==0;auto n=s.substr(d?8:9);return (d?0:100)+(n.empty()?0:std::stoi(n));};
    std::sort(stages.begin(),stages.end(),[&](auto const& a,auto const& b){return ordinal(a)<ordinal(b);});
    auto extract=[&](Entry const& a,std::string& output){
        if(!a.plain||a.plain>256*1024||a.packed>1024*1024||(a.flags&1)||
           (a.method!=0&&a.method!=8)||uint64_t(a.offset)+30>off)return false;
        auto h=data.data()+a.offset;
        if(le32(h)!=0x04034b50||le16(h+8)!=a.method||le16(h+6)!=a.flags)return false;
        auto n=le16(h+26),x=le16(h+28);
        uint64_t begin=uint64_t(a.offset)+30+n+x;
        if(begin+a.packed>off||n!=a.name.size()||
           std::string(reinterpret_cast<char const*>(h+30),n)!=a.name)return false;
        output.resize(a.plain);
        if(a.method==0){
            if(a.packed!=a.plain)return false;
            std::copy_n(data.data()+begin,a.plain,output.data());
        }else{
            z_stream s{};s.next_in=data.data()+begin;s.avail_in=a.packed;
            s.next_out=reinterpret_cast<Bytef*>(output.data());s.avail_out=a.plain;
            if(inflateInit2(&s,-MAX_WBITS)!=Z_OK)return false;
            int rc=inflate(&s,Z_FINISH);bool ok=rc==Z_STREAM_END&&s.total_out==a.plain&&s.total_in==a.packed;
            inflateEnd(&s);if(!ok)return false;
        }
        return crc32(0,reinterpret_cast<Bytef const*>(output.data()),a.plain)==a.crc&&output.find('\0')==output.npos;
    };
    // Bounded in-archive includes: absolute Iris paths are relative to
    // shaders/, relative paths to the including file. No filesystem reads.
    size_t total=0;
    std::set<std::string> stack;
    std::function<bool(std::string const&,std::string&,unsigned)> expand;
    expand=[&](std::string const& path,std::string& out,unsigned depth){
        if(depth>16||!stack.insert(path).second)return false;
        auto it=entries.find(path);
        std::string source;
        if(it==entries.end()||!extract(it->second,source)){stack.erase(path);return false;}
        std::istringstream lines(source);std::string line;
        while(std::getline(lines,line)){
            auto pos=line.find_first_not_of(" \t\r");
            if(pos!=line.npos&&line.compare(pos,8,"#include")==0){
                auto a=line.find('"',pos+8),b=a==line.npos?a:line.find('"',a+1);
                if(a==line.npos||b==line.npos){stack.erase(path);return false;}
                auto include=line.substr(a+1,b-a-1);
                auto next=include.empty()?std::string{}:(include[0]=='/'?root+include.substr(1):path.substr(0,path.find_last_of('/')+1)+include);
                if(!safePath(next)||next.compare(0,root.size(),root)!=0||!expand(next,out,depth+1)){
                    stack.erase(path);return false;
                }
            }else{
                total+=line.size()+1;
                if(total>2*1024*1024||out.size()+line.size()+1>256*1024){stack.erase(path);return false;}
                out+=line;out+='\n';
            }
        }
        stack.erase(path);return true;
    };
    auto load=[&](std::string const& stage,std::string& v,std::string& f){
        return expand(root+stage+".vsh",v,0)&&expand(root+stage+".fsh",f,0)&&
            compiler::translate(v)&&compiler::translate(f);
    };
    for(auto const& name:stages){
        Stage s{name,{},{}};
        if(!load(name,s.vertex,s.fragment))return fail("Composite include or GLSL translation failed");
        // Only attachment zero is implemented. Reject explicit MRT routing.
        if(s.fragment.find("DRAWBUFFERS")!=s.fragment.npos||s.fragment.find("RENDERTARGETS")!=s.fragment.npos)
            return fail("JSE multi-target routing not supported");
        p->composite.push_back(std::move(s));
    }
    if(!load("final",p->vertex,p->fragment))return fail("Final include or GLSL translation failed");
    return p;
}
}
