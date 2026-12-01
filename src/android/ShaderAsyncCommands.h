#pragma once
#include "OptLeviWorldProvider.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>
namespace modmenu::android::shaderworld::asynccommands {
inline constexpr std::size_t maxCommands=4096,maxPayload=16*1024*1024,maxFrames=3;
inline bool copyString(const char* src,std::size_t max,std::string& dst){
    if(!src)return false;
    std::size_t size=0;while(size<=max&&src[size])++size;
    if(!size||size>max)return false;
    dst.assign(src,size);return true;
}
struct OwnedBound {
    OptLeviBoundSurfaceV1 value{};
    std::vector<OptLeviSurfaceVertexV1> semantics;
    struct Sampler {std::string nativeName,javaName;};
    struct Uniform {std::string name;OptLeviUniformV1 value;};
    std::vector<Sampler> samplers;
    std::vector<Uniform> uniforms;
    bool copy(OptLeviBoundSurfaceV1 const& in,std::size_t& bytes){
        if(in.struct_size!=sizeof(in)||in.attributes==0||(in.attributes&~0x1ffu)||
           in.transform>OPTLEVI_BOUND_INSTANCE_ROWS_BONES||in.packed_uv>1||in.use_frame_camera>1||
           in.semantic_count>65536||(in.semantic_count&&!in.semantic_vertices)||
           in.sampler_count>16||(in.sampler_count&&!in.samplers)||
           in.uniform_count>128||(in.uniform_count&&!in.uniforms))return false;
        bytes=sizeof(in)+std::size_t(in.semantic_count)*sizeof(OptLeviSurfaceVertexV1);
        if(bytes>maxPayload)return false;
        value=in;
        // Never keep producer pointer fields or producer GL state.
        value.java_program=nullptr;value.semantic_vertices=nullptr;value.samplers=nullptr;value.uniforms=nullptr;
        value.native_program=value.index_type=0;value.count=value.first=value.instances=value.base_vertex=0;value.index_offset=0;
        if(in.semantic_count)semantics.assign(in.semantic_vertices,in.semantic_vertices+in.semantic_count);
        for(unsigned i=0;i<in.sampler_count;++i){
            Sampler s;
            if(!copyString(in.samplers[i].native_name,127,s.nativeName)||!copyString(in.samplers[i].java_name,127,s.javaName))return false;
            bytes+=sizeof(s)+s.nativeName.size()+s.javaName.size();samplers.push_back(std::move(s));
        }
        for(unsigned i=0;i<in.uniform_count;++i){
            Uniform u;u.value=in.uniforms[i];u.value.name=nullptr;
            if(!copyString(in.uniforms[i].name,127,u.name))return false;
            bytes+=sizeof(u)+u.name.size();uniforms.push_back(std::move(u));
        }
        return bytes<=maxPayload;
    }
    OptLeviBoundSurfaceV1 bind(std::string const& program,OptLeviAsyncDrawV1 const& draw,
        std::vector<OptLeviSamplerV1>& s,std::vector<OptLeviUniformV1>& u)const{
        auto out=value;
        out.java_program=program.c_str();out.semantic_vertices=semantics.data();
        for(auto const& x:samplers)s.push_back({x.nativeName.c_str(),x.javaName.c_str()});
        for(auto const& x:uniforms){auto v=x.value;v.name=x.name.c_str();u.push_back(v);}
        out.samplers=s.data();out.uniforms=u.data();
        out.native_program=draw.native_program;out.index_type=draw.index_type;out.count=draw.count;
        out.first=draw.first;out.instances=draw.instances;out.base_vertex=draw.base_vertex;out.index_offset=draw.index_offset;
        return out;
    }
};
struct Command {
    std::uint64_t id=0,revision=0;
    unsigned phase=0,kind=0,sequence=0;
    std::string program;
    std::optional<OwnedBound> bound;
    bool consumed=false;
};
struct Frame {
    std::uint64_t ticket=0,world=0;
    std::array<unsigned,5> expected{},recorded{};
    std::array<std::vector<bool>,5> sequenceUsed;
    std::unordered_map<std::uint64_t,Command> commands;
    std::size_t payload=0,consumed=0;
    bool closed=false;
    Command* claim(std::uint64_t id,std::uint64_t revision,unsigned kind,std::string const* program=nullptr){
        auto it=commands.find(id);
        if(!closed||it==commands.end())return nullptr;
        auto& c=it->second;
        if(c.consumed||c.revision!=revision||c.kind!=kind||(program&&c.program!=*program))return nullptr;
        c.consumed=true;++consumed;return &c;
    }
    bool complete()const{return closed&&consumed==commands.size()&&recorded==expected;}
};
// Producer may be on any thread; consumer never waits for a producer lock.
// Frames are detached by move before GLES execution. No pointers to native
// commands, scene objects or caller-owned metadata survive the handoff.
class Mailbox {
    std::mutex mu;
    std::unordered_map<std::uint64_t,Frame> frames;
    std::uint64_t next=1;
public:
    bool begin(std::uint64_t world,std::array<unsigned,5> const& counts,std::uint64_t& ticket){
        std::lock_guard lock(mu);
        std::size_t total=0;
        for(auto c:counts){if(c>maxCommands-total)return false;total+=c;}
        if(!total||!counts[2]||!world||!next||frames.size()>=maxFrames)return false;
        Frame f;f.ticket=next++;f.world=world;f.expected=counts;
        for(unsigned i=0;i<5;++i)f.sequenceUsed[i].resize(counts[i],false);
        f.commands.reserve(total);ticket=f.ticket;frames.emplace(ticket,std::move(f));return true;
    }
    bool record(std::uint64_t ticket,OptLeviAsyncCommandV1 const& in){
        if(in.struct_size!=sizeof(in)||!in.command_id||!in.material_revision||in.phase>=5||
           in.kind>OPTLEVI_ASYNC_BOUND_SURFACE||
           bool(in.bound_surface)!=(in.kind==OPTLEVI_ASYNC_BOUND_SURFACE))return false;
        Command c;c.id=in.command_id;c.revision=in.material_revision;c.phase=in.phase;c.kind=in.kind;c.sequence=in.sequence;
        if(!copyString(in.java_program,64,c.program))return false;
        std::size_t bytes=sizeof(c)+c.program.size();
        if(in.bound_surface){
            std::size_t extra=0;c.bound.emplace();
            if(!c.bound->copy(*in.bound_surface,extra)||extra>maxPayload-bytes)return false;
            bytes+=extra;
        }
        std::lock_guard lock(mu);
        auto it=frames.find(ticket);if(it==frames.end())return false;
        auto& f=it->second;
        if(f.closed||c.sequence>=f.expected[c.phase]||f.sequenceUsed[c.phase][c.sequence]||
           f.commands.count(c.id)||bytes>maxPayload-f.payload)return false;
        auto phase=c.phase,seq=c.sequence;
        f.commands.emplace(c.id,std::move(c));f.sequenceUsed[phase][seq]=true;
        ++f.recorded[phase];f.payload+=bytes;return true;
    }
    bool close(std::uint64_t ticket){
        std::lock_guard lock(mu);auto it=frames.find(ticket);
        if(it==frames.end()||it->second.closed||it->second.recorded!=it->second.expected)return false;
        it->second.closed=true;return true;
    }
    bool cancel(std::uint64_t ticket){std::lock_guard lock(mu);return frames.erase(ticket)!=0;}
    std::optional<Frame> take(std::uint64_t ticket,std::uint64_t world){
        std::unique_lock lock(mu,std::try_to_lock);
        if(!lock.owns_lock())return {};
        auto it=frames.find(ticket);
        if(it==frames.end()||!it->second.closed)return {};
        if(it->second.world!=world){frames.erase(it);return {};}
        Frame f=std::move(it->second);frames.erase(it);return f;
    }
    void clear(){std::lock_guard lock(mu);frames.clear();}
};
inline Mailbox mailbox;
}
