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
#include "../compiler/GlslEs.h"
namespace optlevi::engine::shaderpack {
struct Pack {
    std::string name,vertex,fragment,reason;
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
    std::string root;bool found=false;
    for(auto const& [name,item]:entries){
        (void)item;
        if(name=="shaders/final.vsh"||suffix(name,"/shaders/final.vsh")){
            auto candidate=name.substr(0,name.size()-9);
            if(found)return fail("Multiple shader roots");
            root=std::move(candidate);found=true;
        }
    }
    if(!found||!entries.count(root+"final.fsh")){
        // Iris packs can use dimension-specific entrypoints or different
        // passes. Recognize them without claiming execution compatibility.
        for(auto const& [name,item]:entries){
            (void)item;
            if(name.find("shaders/")!=name.npos&&
               (suffix(name,".vsh")||suffix(name,".fsh")||suffix(name,"shaders.properties")))
                return fail("Java shader pack detected; its stage layout is not supported yet");
        }
        return fail("No supported Java shader stages found");
    }
    for(auto const& [name,item]:entries){
        (void)item;
        // Reject additional stage programs, including dimension overrides.
        if((suffix(name,".vsh")||suffix(name,".fsh")||suffix(name,".gsh")||suffix(name,".csh")||suffix(name,".tcs")||suffix(name,".tes"))&&
            name!=root+"final.vsh"&&name!=root+"final.fsh")return fail("Multi-pass shader pack: geometry/composite support required");
        if(suffix(name,"shaders.properties"))return fail("Shader pack properties not supported yet");
    }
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
    if(!extract(entries.at(root+"final.vsh"),p->vertex)||!extract(entries.at(root+"final.fsh"),p->fragment))
        return fail("Final source ZIP extraction or CRC failed");
    if(!compiler::translate(p->vertex)||!compiler::translate(p->fragment)||
       p->vertex.find("#include")!=p->vertex.npos||p->fragment.find("#include")!=p->fragment.npos)
        return fail("Requires portable GLSL 330 core / ES 300 without includes");
    return p;
}
}
