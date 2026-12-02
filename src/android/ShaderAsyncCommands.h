#pragma once
#include "OptLeviWorldProvider.h"
#include "ShaderNativeCameraBridge.h"
#include <algorithm>
#include <array>
#include <chrono>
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
struct OwnedPacked {
    OptLeviPackedDrawV1 value{};
    struct Face {std::string block;std::vector<std::pair<std::string,std::string>> states;std::array<float,3> center{};};
    std::vector<Face> faces;
    OwnedBound bindings;
    bool copy(OptLeviPackedDrawV1 const& in,std::size_t& bytes){
        if(in.struct_size!=sizeof(in)||!in.batch_key||!in.revision||
           in.face_count>16384||(in.face_count&&!in.faces)||in.light_component>1||in.has_chunk_origin>1)return false;
        value=in;
        value.java_program=nullptr;value.faces=nullptr;value.samplers=nullptr;value.uniforms=nullptr;
        value.native_program=value.index_type=0;value.index_count=value.base_vertex=0;value.index_offset=0;
        // Attribute locations belong to the consumer's reflected GL program.
        value.position=value.color=value.uv=value.light=0;
        OptLeviBoundSurfaceV1 common{};
        common.struct_size=sizeof(common);common.attributes=OPTLEVI_SURFACE_POSITION;
        common.samplers=in.samplers;common.sampler_count=in.sampler_count;
        common.uniforms=in.uniforms;common.uniform_count=in.uniform_count;
        if(!bindings.copy(common,bytes))return false;
        bytes+=sizeof(in);faces.reserve(in.face_count);
        for(unsigned i=0;i<in.face_count;++i){
            auto const& f=in.faces[i];Face face;
            if(!copyString(f.block,256,face.block)||f.property_count>32||(f.property_count&&!f.properties))return false;
            bytes+=sizeof(face)+face.block.size();
            std::copy_n(f.center,3,face.center.begin());
            for(unsigned j=0;j<f.property_count;++j){
                std::string key,value;
                if(!copyString(f.properties[j].name,127,key)||!copyString(f.properties[j].value,127,value)||
                   std::any_of(face.states.begin(),face.states.end(),[&](auto const& s){return s.first==key;}))return false;
                bytes+=sizeof(std::pair<std::string,std::string>)+key.size()+value.size();
                if(bytes>maxPayload)return false;
                face.states.emplace_back(std::move(key),std::move(value));
            }
            if(bytes>maxPayload)return false;
            faces.push_back(std::move(face));
        }
        return true;
    }
    OptLeviPackedDrawV1 bind(std::string const& program,OptLeviAsyncDrawV1 const& draw,
        std::vector<OptLeviFaceV1>& f,std::vector<std::vector<OptLeviPropertyV1>>& states,
        std::vector<OptLeviSamplerV1>& s,std::vector<OptLeviUniformV1>& u)const{
        auto out=value;
        states.resize(faces.size());f.reserve(faces.size());
        for(std::size_t i=0;i<faces.size();++i){
            auto const& x=faces[i];auto& st=states[i];
            for(auto const& [k,v]:x.states)st.push_back({k.c_str(),v.c_str()});
            OptLeviFaceV1 face{};face.block=x.block.c_str();face.properties=st.data();face.property_count=std::uint32_t(st.size());
            std::copy(x.center.begin(),x.center.end(),face.center);f.push_back(face);
        }
        auto common=bindings.bind(program,draw,s,u);
        out.java_program=program.c_str();out.faces=f.data();out.samplers=common.samplers;out.uniforms=common.uniforms;
        out.native_program=draw.native_program;out.index_type=draw.index_type;out.index_count=draw.count;
        out.base_vertex=draw.base_vertex;out.index_offset=draw.index_offset;
        return out;
    }
};
struct Command {
    std::uint64_t id=0,revision=0;
    unsigned phase=0,kind=0,sequence=0;
    std::string program;
    std::optional<OwnedBound> bound;
    std::optional<OwnedPacked> packed;
    bool consumed=false;
};
struct OwnedFrameInputs {
    shaderbridge::camera::Vec eye{};
    shaderbridge::camera::Matrix view{},projection{};
    std::string biome;
    std::vector<OwnedBound::Uniform> uniforms;
    bool copy(OptLeviAsyncFrameInputsV1 const& in,std::size_t& bytes){
        if(in.struct_size!=sizeof(in)||in.uniform_count>118||
           (in.uniform_count&&!in.uniforms)||!copyString(in.native_biome,127,biome)||
           shaderbridge::nativecamera::biomeSymbol(biome).empty())return false;
        std::copy_n(in.eye,3,eye.begin());
        std::copy_n(in.view,16,view.begin());
        std::copy_n(in.projection,16,projection.begin());
        shaderbridge::camera::FrameCamera camera;
        if(!shaderbridge::camera::frameCamera(eye,view,projection,camera))return false;
        bytes=sizeof(*this)+biome.size();
        for(unsigned i=0;i<in.uniform_count;++i){
            OwnedBound::Uniform u;u.value=in.uniforms[i];u.value.name=nullptr;
            if(!copyString(in.uniforms[i].name,127,u.name)||
               std::any_of(uniforms.begin(),uniforms.end(),[&](auto const& old){return old.name==u.name;}))return false;
            // Camera state is published atomically from the matrices above.
            for(auto reserved:{"cameraPosition","cameraPositionInt","cameraPositionFract",
                    "gbufferModelView","gbufferModelViewInverse","gbufferProjection",
                    "gbufferProjectionInverse","eyeAltitude","near","far"})
                if(u.name==reserved)return false;
            bytes+=sizeof(u)+u.name.size();uniforms.push_back(std::move(u));
        }
        return bytes<=maxPayload;
    }
};
struct Frame {
    std::uint64_t ticket=0,world=0;
    std::chrono::steady_clock::time_point created{};
    std::array<unsigned,5> expected{},recorded{};
    std::optional<OwnedFrameInputs> inputs;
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
    using Clock=std::chrono::steady_clock;
    static constexpr auto maxAge=std::chrono::seconds(5);
    bool begin(std::uint64_t world,std::array<unsigned,5> const& counts,std::uint64_t& ticket,Clock::time_point now=Clock::now()){
        std::lock_guard lock(mu);
        if(!world)return false;
        // A manifest is a frame, not a persistent job. A missed producer
        // cancel must not leave all slots occupied after a world switch or
        // abandoned frame. Never evict a recent same-world manifest.
        for(auto it=frames.begin();it!=frames.end();){
            if(it->second.world!=world||now-it->second.created>maxAge)it=frames.erase(it);
            else ++it;
        }
        std::size_t total=0;
        for(auto c:counts){if(c>maxCommands-total)return false;total+=c;}
        if(!total||!counts[2]||!world||!next||frames.size()>=maxFrames)return false;
        Frame f;f.ticket=next++;f.world=world;f.created=now;f.expected=counts;
        for(unsigned i=0;i<5;++i)f.sequenceUsed[i].resize(counts[i],false);
        f.commands.reserve(total);ticket=f.ticket;frames.emplace(ticket,std::move(f));return true;
    }
    bool record(std::uint64_t ticket,OptLeviAsyncCommandV1 const& in){
        if(in.struct_size!=sizeof(in)||!in.command_id||!in.material_revision||in.phase>=5||
           in.kind>OPTLEVI_ASYNC_BOUND_PACKED||
           bool(in.bound_surface)!=(in.kind==OPTLEVI_ASYNC_BOUND_SURFACE)||
           bool(in.bound_packed)!=(in.kind==OPTLEVI_ASYNC_BOUND_PACKED))return false;
        Command c;c.id=in.command_id;c.revision=in.material_revision;c.phase=in.phase;c.kind=in.kind;c.sequence=in.sequence;
        if(!copyString(in.java_program,64,c.program))return false;
        std::size_t bytes=sizeof(c)+c.program.size();
        if(in.bound_surface){
            std::size_t extra=0;c.bound.emplace();
            if(!c.bound->copy(*in.bound_surface,extra)||extra>maxPayload-bytes)return false;
            bytes+=extra;
        }
        if(in.bound_packed){
            std::size_t extra=0;c.packed.emplace();
            if(!c.packed->copy(*in.bound_packed,extra)||extra>maxPayload-bytes||
               in.bound_packed->revision!=in.material_revision)return false;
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
    bool setInputs(std::uint64_t ticket,OptLeviAsyncFrameInputsV1 const& in){
        OwnedFrameInputs copied;std::size_t bytes=0;
        if(!copied.copy(in,bytes))return false;
        std::lock_guard lock(mu);
        auto it=frames.find(ticket);
        if(it==frames.end()||it->second.closed||it->second.inputs||
           bytes>maxPayload-it->second.payload)return false;
        it->second.payload+=bytes;it->second.inputs=std::move(copied);return true;
    }
    bool close(std::uint64_t ticket){
        std::lock_guard lock(mu);auto it=frames.find(ticket);
        if(it==frames.end()||it->second.closed||it->second.recorded!=it->second.expected)return false;
        it->second.closed=true;return true;
    }
    bool cancel(std::uint64_t ticket){std::lock_guard lock(mu);return frames.erase(ticket)!=0;}
    std::optional<Frame> take(std::uint64_t ticket,std::uint64_t world,Clock::time_point now=Clock::now()){
        std::unique_lock lock(mu,std::try_to_lock);
        if(!lock.owns_lock())return {};
        auto it=frames.find(ticket);
        if(it==frames.end())return {};
        if(it->second.world!=world||now-it->second.created>maxAge){frames.erase(it);return {};}
        if(!it->second.closed)return {};
        Frame f=std::move(it->second);frames.erase(it);return f;
    }
    void clear(){std::lock_guard lock(mu);frames.clear();}
};
inline Mailbox mailbox;
}
