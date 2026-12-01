#pragma once
#include "ShaderNativeMeshSample.h"
#include "ShaderNativeMaterialContract.h"
#include "ShaderNativeRenderScope.h"
#include <algorithm>
#include <array>
#include <cstring>
#include <string>
#include <vector>
#include <limits>
namespace modmenu::android::shaderbridge::livemesh {
// GLES storage enums, kept independent of platform headers for host tests.
enum : unsigned { Byte=0x1400,UByte=0x1401,Short=0x1402,UShort=0x1403,
    Int=0x1404,UInt=0x1405,Float=0x1406,Half=0x140B,Triangles=4 };
struct Attribute {
    std::string name;
    unsigned buffer=0,type=0,components=0;
    std::uint64_t offset=0,stride=0;
    bool normalized=false,integer=false;
    unsigned divisor=0;
};
struct Draw {
    unsigned mode=Triangles,indexType=0,elementBuffer=0;
    std::uint64_t indexOffset=0;
    int first=0,count=0,baseVertex=0,instances=1;
    std::vector<Attribute> attributes;
};
struct Stream {
    Attribute layout;
    // Native shader inputs, before model/bone/instance transformation.
    std::vector<std::array<double,4>> values;
};
struct Mesh {
    materialcontract::Family family=materialcontract::Family::Unknown;
    renderscope::Role role=renderscope::Role::Unknown;
    std::vector<std::uint32_t> indices;
    std::vector<Stream> streams;
    std::uint32_t sourceFirst=0;
    unsigned instances=1;
    std::size_t vertices=0;
    std::uint64_t contentHash=0;
    std::size_t vertexCount()const{return vertices;}
    std::array<double,4> const* value(Stream const& s,std::size_t vertex,unsigned instance)const{
        if(vertex>=vertices||instance>=instances)return nullptr;
        auto index=s.layout.divisor?std::size_t(instance/s.layout.divisor):vertex;
        return index<s.values.size()?&s.values[index]:nullptr;
    }
    Stream const* find(std::string_view name)const{
        auto it=std::find_if(streams.begin(),streams.end(),[&](auto const& s){return s.layout.name==name;});
        return it==streams.end()?nullptr:&*it;
    }
};
inline unsigned scalarBytes(unsigned type){
    switch(type){case Byte:case UByte:return 1;case Short:case UShort:case Half:return 2;
        case Int:case UInt:case Float:return 4;default:return 0;}
}
inline bool scalar(unsigned char const* p,unsigned type,bool normalized,bool integer,double& out){
    using namespace meshsample;
    if(normalized&&integer)return false;
    switch(type){
        case Byte:{std::int8_t x;std::memcpy(&x,p,1);out=normalized?std::max(-1.0,double(x)/127):double(x);break;}
        case UByte:out=normalized?double(*p)/255:*p;break;
        case Short:{std::int16_t x;std::memcpy(&x,p,2);out=normalized?std::max(-1.0,double(x)/32767):double(x);break;}
        case UShort:out=normalized?double(u16(p))/65535:u16(p);break;
        case Int:{std::int32_t x;std::memcpy(&x,p,4);out=normalized?std::max(-1.0,double(x)/2147483647):double(x);break;}
        case UInt:out=normalized?double(u32(p))/4294967295.0:u32(p);break;
        case Half:if(integer||normalized)return false;out=half(u16(p));break;
        case Float:{if(integer||normalized)return false;float x;std::memcpy(&x,p,4);out=x;break;}
        default:return false;
    }
    return std::isfinite(out);
}
// Reader must return a revision-consistent copy, never a live GPU pointer.
// A draw is recognized only after decoding its actual topology and attributes.
// Instanced input streams preserve GLES divisor semantics; packed 2_10_10_10,
// primitive restart and non-triangle formats still require dedicated adapters.
template<class Read>
bool decode(Draw const& draw,Read&& read,Mesh& output,std::string& error){
    auto fail=[&](char const* msg){error=msg;return false;};
    constexpr std::size_t maxVertices=32768,maxIndices=98304,maxBytes=8*1024*1024;
    if(draw.mode!=Triangles||draw.instances<1||draw.instances>1024||draw.count<=0||draw.count%3||
       std::size_t(draw.count)>maxIndices||draw.first<0||draw.attributes.empty()||draw.attributes.size()>16)
        return fail("Unsupported native triangle draw");
    Mesh result;
    result.indices.resize(std::size_t(draw.count));
    std::uint32_t low=UINT32_MAX,high=0;
    std::size_t used=0;
    auto copy=[&](unsigned buffer,std::uint64_t start,std::uint64_t bytes,std::vector<unsigned char>& out){
        if(!buffer||!bytes||bytes>maxBytes-used||start>SIZE_MAX||bytes>SIZE_MAX-start)return false;
        if(!read(buffer,std::size_t(start),std::size_t(bytes),out)||out.size()!=bytes)return false;
        used+=std::size_t(bytes);return true;
    };
    if(draw.indexType){
        unsigned width=draw.indexType==UByte?1:draw.indexType==UShort?2:draw.indexType==UInt?4:0;
        if(!width||draw.indexOffset%width)return fail("Unsupported native index format");
        std::vector<unsigned char> data;
        if(!copy(draw.elementBuffer,draw.indexOffset,std::uint64_t(draw.count)*width,data))
            return fail("Native index buffer not available");
        for(std::size_t i=0;i<result.indices.size();++i){
            auto* p=data.data()+i*width;
            std::uint32_t raw=width==1?*p:width==2?meshsample::u16(p):meshsample::u32(p);
            if(raw==(width==1?255u:width==2?65535u:UINT32_MAX))return fail("Primitive restart or reserved index");
            auto index=std::int64_t(raw)+draw.baseVertex;
            if(index<0||index>UINT32_MAX)return fail("Native base vertex out of range");
            auto v=std::uint32_t(index);result.indices[i]=v;low=std::min(low,v);high=std::max(high,v);
        }
    }else{
        if(draw.baseVertex||std::uint64_t(draw.first)+draw.count-1>UINT32_MAX)return fail("Invalid array range");
        low=std::uint32_t(draw.first);high=low+std::uint32_t(draw.count)-1;
        for(std::size_t i=0;i<result.indices.size();++i)result.indices[i]=low+std::uint32_t(i);
    }
    auto span=std::uint64_t(high)-low+1;
    if(span>maxVertices)return fail("Native mesh vertex span exceeds budget");
    result.sourceFirst=low;result.vertices=std::size_t(span);result.instances=unsigned(draw.instances);
    for(auto& i:result.indices)i-=low;
    std::vector<bool> referenced(std::size_t(span),false);
    for(auto i:result.indices)referenced[i]=true;
    std::uint64_t hash=14695981039346656037ull;
    auto mix=[&](const void* raw,std::size_t n){
        auto p=static_cast<unsigned char const*>(raw);
        for(std::size_t i=0;i<n;++i){hash^=p[i];hash*=1099511628211ull;}
    };
    mix(result.indices.data(),result.indices.size()*sizeof(std::uint32_t));
    mix(&result.instances,sizeof(result.instances));
    // Merge interleaved ranges to avoid repeated copies of the same VBO.
    struct Range {unsigned buffer;std::uint64_t start,end;std::size_t attribute;};
    std::vector<Range> ranges;
    std::vector<Attribute> layouts=draw.attributes;
    std::vector<std::size_t> streamCounts(layouts.size());
    std::size_t decodedBytes=0;
    for(std::size_t k=0;k<layouts.size();++k){
        auto& a=layouts[k];unsigned width=scalarBytes(a.type);
        if(a.name.empty()||!a.buffer||!width||a.components<1||a.components>4||
           std::any_of(layouts.begin(),layouts.begin()+k,[&](auto const& b){return a.name==b.name;}))
            return fail("Invalid or duplicate native attribute");
        auto bytes=std::uint64_t(width)*a.components;if(!a.stride)a.stride=bytes;
        const auto first=a.divisor?0u:low;
        const auto last=a.divisor?unsigned(draw.instances-1)/a.divisor:high;
        streamCounts[k]=std::size_t(std::uint64_t(last)-first+1);
        if(streamCounts[k]>(maxBytes-decodedBytes)/sizeof(std::array<double,4>))return fail("Decoded native streams exceed budget");
        decodedBytes+=streamCounts[k]*sizeof(std::array<double,4>);
        std::uint64_t start=0,end=0;
        if(!meshsample::attributeRange(a.offset,a.stride,first,bytes,UINT64_MAX,start)||
           !meshsample::attributeRange(a.offset,a.stride,last,bytes,UINT64_MAX,end))
            return fail("Native attribute range overflow");
        ranges.push_back({a.buffer,start,end+bytes,k});
    }
    std::sort(ranges.begin(),ranges.end(),[](auto const& a,auto const& b){
        return a.buffer!=b.buffer?a.buffer<b.buffer:a.start<b.start;
    });
    struct Region {unsigned buffer;std::uint64_t start,end;std::vector<unsigned char> bytes;};
    std::vector<Region> regions;
    std::vector<std::size_t> regionFor(layouts.size());
    std::vector<std::uint64_t> offsetFor(layouts.size());
    for(auto const& range:ranges){
        if(regions.empty()||regions.back().buffer!=range.buffer||range.start>regions.back().end)
            regions.push_back({range.buffer,range.start,range.end,{}});
        else regions.back().end=std::max(regions.back().end,range.end);
        regionFor[range.attribute]=regions.size()-1;
        offsetFor[range.attribute]=range.start-regions.back().start;
    }
    for(auto& r:regions)if(!copy(r.buffer,r.start,r.end-r.start,r.bytes))
        return fail("Native vertex buffer not available");
    for(std::size_t k=0;k<layouts.size();++k){
        auto const& a=layouts[k];auto width=scalarBytes(a.type);
        Stream stream;stream.layout=a;stream.values.resize(streamCounts[k]);
        mix(a.name.data(),a.name.size());mix(&a.type,sizeof(a.type));mix(&a.components,sizeof(a.components));
        mix(&a.normalized,sizeof(a.normalized));mix(&a.integer,sizeof(a.integer));mix(&a.divisor,sizeof(a.divisor));
        for(std::size_t i=0;i<streamCounts[k];++i){
            if(!a.divisor&&!referenced[i])continue;
            auto p=regions[regionFor[k]].bytes.data()+offsetFor[k]+i*a.stride;
            auto& v=stream.values[i];v={0,0,0,1};
            for(unsigned c=0;c<a.components;++c)if(!scalar(p+c*width,a.type,a.normalized,a.integer,v[c]))
                return fail("Unsupported or nonfinite native vertex component");
            mix(v.data(),sizeof(v));
        }
        result.streams.push_back(std::move(stream));
    }
    auto* position=result.find("a_position");
    if(!position||position->layout.components<3||position->layout.integer||position->layout.divisor)return fail("Native position attribute missing");
    result.contentHash=hash;output=std::move(result);error.clear();return true;
}
}
