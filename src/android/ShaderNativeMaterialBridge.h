#pragma once
#include "ShaderNativeCameraBridge.h"
#include "ShaderMeshMapping.h"
#include <atomic>
#include <deque>
#include <cstring>
#include <unordered_map>
#include <unordered_set>
#include <string_view>
#include <tuple>

namespace modmenu::android::shaderbridge::nativematerial {
namespace mesh=shaderworld::mesh;
using Cell=std::array<int,3>;
struct CellHash {
    std::size_t operator()(Cell const& cell) const noexcept{
        std::size_t h=0;for(auto x:cell)h^=std::hash<int>{}(x)+0x9e3779b9u+(h<<6)+(h>>2);return h;
    }
};
struct Vertex {camera::Vec pos{};mesh::V2 uv{};};
using Face=std::array<Vertex,4>;
struct Entry {Cell cell{};std::string name;std::vector<Face> faces;};
inline bool canonical(std::string_view name){
    if(name.size()<11||name.size()>128||name.substr(0,10)!="minecraft:")return false;
    for(char c:name.substr(10))if(!((c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='_'))return false;
    return true;
}
// Only names whose selected Java material is independent of unobserved
// block states. An exact native name with conflicting state selectors is
// not enough to synthesize an mc_Entity value.
inline bool independentMaterial(std::vector<mesh::BlockRule> const& rules,
                                std::string const& name,int& id){
    if(!canonical(name))return false;
    bool generic=false,listed=false;int value=0;
    for(auto const& r:rules)if(r.name==name){
        if(listed&&value!=r.id)return false;
        listed=true;value=r.id;generic|=r.states.empty();
    }
    if(listed){if(!generic)return false;id=value;return true;}
    // Known ordinary cross-edition IDs, never arbitrary unknown blocks.
    for(auto known:{"minecraft:stone","minecraft:cobblestone","minecraft:bedrock",
        "minecraft:dirt","minecraft:grass_block","minecraft:sand","minecraft:gravel",
        "minecraft:obsidian","minecraft:glass","minecraft:bricks","minecraft:deepslate",
        "minecraft:oak_planks","minecraft:spruce_planks","minecraft:netherrack"})
        if(name==known){id=0;return true;}
    return false;
}
inline bool closeVertex(Vertex const& a,Vertex const& b){
    for(unsigned i=0;i<3;++i)if(std::abs(a.pos[i]-b.pos[i])>0.016)return false;
    for(unsigned i=0;i<2;++i)if(std::abs(a.uv[i]-b.uv[i])>0.00016f)return false;
    return true;
}
inline bool sameFace(Face const& a,Face const& b){
    // Bounded bijective match: a native quad may be cyclically reordered
    // or split along the other diagonal by the GPU index builder.
    // Compute candidate edges once, then test a four-vertex bijection.
    // Avoid repeating up to 96 expensive coordinate comparisons per face.
    std::array<unsigned,4> allowed{};
    for(unsigned i=0;i<4;++i){
        for(unsigned j=0;j<4;++j)if(closeVertex(a[i],b[j]))allowed[i]|=1u<<j;
        if(!allowed[i])return false;
    }
    std::sort(allowed.begin(),allowed.end(),[](unsigned x,unsigned y){
        auto count=[](unsigned n){return unsigned(bool(n&1))+unsigned(bool(n&2))+unsigned(bool(n&4))+unsigned(bool(n&8));};
        return count(x)<count(y);
    });
    for(unsigned i=1;i<=8;i<<=1)if(allowed[0]&i)
        for(unsigned j=1;j<=8;j<<=1)if((allowed[1]&j)&&j!=i)
            for(unsigned k=1;k<=8;k<<=1)if((allowed[2]&k)&&!(k&(i|j)))
                if(allowed[3]&(15u^(i|j|k)))return true;
    return false;
}
inline bool validCell(Cell const& c){return std::abs(double(c[0]))<31000000&&
    std::abs(double(c[1]))<100000&&std::abs(double(c[2]))<31000000;}
// The native tessellator may emit world-, subchunk- or block-local vertices.
// Accept a unique coordinate interpretation only if every vertex is within
// the owning block's bounds. The GPU quad must independently match all four
// resulting world positions and decoded atlas UVs before it gets a material.
inline bool normalizeFace(Face const& raw,Cell const& cell,Face& out){
    std::array<camera::Vec,3> offsets{};
    for(unsigned i=0;i<3;++i){
        offsets[1][i]=std::floor(double(cell[i])/16.0)*16.0;
        offsets[2][i]=cell[i];
    }
    bool found=false;Face result{};
    for(auto const& offset:offsets){
        auto candidate=raw;bool valid=true;
        for(auto& vertex:candidate){
            for(unsigned i=0;i<3;++i){
                vertex.pos[i]+=offset[i];
                valid&=std::isfinite(vertex.pos[i])&&vertex.pos[i]>=cell[i]-0.016&&
                    vertex.pos[i]<=cell[i]+1.016;
            }
            for(float uv:vertex.uv)valid&=std::isfinite(uv)&&uv>=-0.001f&&uv<=1.001f;
        }
        if(!valid)continue;
        if(found&&!sameFace(result,candidate))return false;
        found=true;result=candidate;
    }
    if(found)out=result;return found;
}
// Infer a cell only from a complete, outward-facing unit cube face.
// All material names are still obtained from the actual world, not UV guesses.
inline bool fullCubeOwner(std::array<mesh::NativeVertex,4> const& quad,
                          camera::Vec const& origin,bool clockwise,Cell& out){
    if(!nativecamera::validEye(origin))return false;
    std::array<camera::Vec,4> pos{};
    camera::Vec lo{},hi{},mid{};
    for(unsigned k=0;k<3;++k){
        lo[k]=std::numeric_limits<double>::infinity();hi[k]=-lo[k];
        for(unsigned i=0;i<4;++i){
            auto x=origin[k]+double(quad[i].position[k]);
            if(!std::isfinite(x)||std::abs(x-std::round(x))>0.016)return false;
            pos[i][k]=std::round(x);lo[k]=std::min(lo[k],pos[i][k]);hi[k]=std::max(hi[k],pos[i][k]);mid[k]+=pos[i][k]*0.25;
        }
    }
    int plane=-1;
    for(unsigned k=0;k<3;++k){
        if(hi[k]==lo[k]){if(plane>=0)return false;plane=int(k);}
        else if(hi[k]-lo[k]!=1)return false;
    }
    if(plane<0)return false;
    for(unsigned i=0;i<4;++i)for(unsigned j=i+1;j<4;++j)if(pos[i]==pos[j])return false;
    mesh::V3 a{},b{};
    for(unsigned k=0;k<3;++k){a[k]=float(pos[1][k]-pos[0][k]);b[k]=float(pos[2][k]-pos[0][k]);}
    auto n=mesh::cross(a,b);
    if(std::abs(n[unsigned(plane)])!=1)return false;
    mid[unsigned(plane)]-=0.5*(clockwise?-1.0:1.0)*n[unsigned(plane)];
    if(!nativecamera::validEye(mid))return false;
    for(unsigned k=0;k<3;++k)out[k]=int(std::floor(mid[k]));
    return validCell(out);
}
class Registry {
    std::mutex mu;
    std::atomic<std::uint64_t> epoch{0},materialEpoch{0},liveEpoch{0};
    std::uintptr_t world=0,dimension=0;
    std::unordered_map<Cell,std::vector<Entry>,CellHash> blocks;
    std::size_t faces=0;
    struct QueryValue {std::string name;nativecamera::Clock::time_point time;};
    std::unordered_map<Cell,QueryValue,CellHash> queried;
    std::unordered_set<Cell,CellHash> requests;
    std::deque<Cell> requestOrder;
    std::atomic<bool> queryEnabled{false};
    static constexpr std::size_t queryLimit=16384;
    static constexpr auto queryAge=std::chrono::seconds(3);
public:
    void enableQueries(bool on){queryEnabled.store(on,std::memory_order_release);}
    std::vector<Cell> takeQueries(std::uint64_t& version,std::size_t budget){
        std::lock_guard lock(mu);version=meshRevision();
        std::vector<Cell> out;
        if(!world||!queryEnabled.load())return out;
        while(!requestOrder.empty()&&out.size()<budget){
            const auto cell=requestOrder.front();requestOrder.pop_front();
            if(requests.erase(cell))out.push_back(cell);
        }
        return out;
    }
    void submitQueries(std::uint64_t version,std::vector<std::pair<Cell,std::string>> const& values){
        std::lock_guard lock(mu);
        if(!world||version!=meshRevision()||values.empty())return;
        auto now=nativecamera::Clock::now();
        for(auto it=queried.begin();it!=queried.end();) {
            if(now-it->second.time>queryAge)it=queried.erase(it);else ++it;
        }
        for(auto const& [cell,name]:values){
            if(!validCell(cell)||(!name.empty()&&!canonical(name)))continue;
            if(queried.size()>=queryLimit&&!queried.count(cell))continue;
            queried[cell]={name,now};
        }
    }
    std::string queryReport(){
        std::lock_guard lock(mu);
        return "block lookup="+std::string(queryEnabled.load()?"enabled":"unavailable")+
            "; queued="+std::to_string(requests.size())+" cached="+std::to_string(queried.size())+
            "; meshed blocks="+std::to_string(blocks.size());
    }
    std::uint64_t generation()const{return epoch.load(std::memory_order_acquire);}
    std::uint64_t activeGeneration()const{return liveEpoch.load(std::memory_order_acquire);}
    std::uint64_t meshRevision()const{return materialEpoch.load(std::memory_order_acquire);}
    void worldChanged(std::uintptr_t w,std::uintptr_t d){
        std::lock_guard lock(mu);
        if(w==world&&d==dimension)return;
        blocks.clear();queried.clear();requests.clear();requestOrder.clear();faces=0;world=w;dimension=d;
        materialEpoch.fetch_add(1,std::memory_order_release);
        const auto next=epoch.fetch_add(1,std::memory_order_acq_rel)+1;
        liveEpoch.store(w&&d?next:0,std::memory_order_release);
    }
    // Native coordinator brightness notification invalidates nearby material
    // evidence. In-flight mesh builds/queries from before the change cannot
    // repopulate stale entries. The world identity itself does not change.
    bool invalidateNeighborhood(Cell const& cell){
        if(!validCell(cell))return false;
        std::lock_guard lock(mu);
        if(!world)return false;
        materialEpoch.fetch_add(1,std::memory_order_release);
        for(int x=-1;x<=1;++x)for(int y=-1;y<=1;++y)for(int z=-1;z<=1;++z){
            Cell key{cell[0]+x,cell[1]+y,cell[2]+z};
            queried.erase(key);
            auto it=blocks.find(key);
            if(it!=blocks.end()){
                for(auto const& e:it->second)faces-=e.faces.size();
                blocks.erase(it);
            }
        }
        return true;
    }
    void submit(std::uint64_t version,std::vector<Entry> const& data){
        std::lock_guard lock(mu);
        if(!world||version!=meshRevision())return;
        for(auto const& e:data){
            if(!canonical(e.name)||!validCell(e.cell)||e.faces.empty()||e.faces.size()>64)continue;
            auto it=blocks.find(e.cell);
            if(it==blocks.end()){
                if(blocks.size()>=65536||faces+e.faces.size()>262144)continue;
                blocks.emplace(e.cell,std::vector<Entry>{e});faces+=e.faces.size();continue;
            }
            auto& versions=it->second;
            auto same=std::find_if(versions.begin(),versions.end(),[&](auto const& v){return v.name==e.name;});
            if(same!=versions.end()){
                // Keep earlier geometry variants only when they belong to
                // the same known material, bounded per block.
                for(auto const& face:e.faces)if(same->faces.size()<64&&faces<262144&&
                    std::none_of(same->faces.begin(),same->faces.end(),[&](auto const& f){return sameFace(f,face);})){
                    same->faces.push_back(face);++faces;
                }
            }else if(versions.size()<4&&faces+e.faces.size()<=262144){
                versions.push_back(e);faces+=e.faces.size();
            }else{
                // An overfull conflicting history must not become a false
                // match to an older material. Empty history means unknown.
                for(auto const& v:versions)faces-=v.faces.size();
                versions.clear();
            }
        }
    }
    bool map(std::vector<mesh::BlockRule> const& rules,
             std::vector<std::array<mesh::NativeVertex,4>> const& native,
             camera::Vec const& origin,std::vector<std::array<mesh::JavaVertex,4>>& out,
             std::string& error,unsigned* omitted=nullptr,bool cubeLookup=false,bool clockwise=false){
        std::unique_lock lock(mu,std::defer_lock);
        if(omitted){
            if(!lock.try_lock()){error="Native material registry busy; skip partial batch";return false;}
        }else lock.lock();
        if(omitted)*omitted=0;
        if(!world||native.empty()){error="No native mesher material provenance";return false;}
        std::vector<std::array<mesh::JavaVertex,4>> result;result.reserve(native.size());
        // A block identifier can repeat thousands of times in one chunk.
        // Resolve the pack's potentially large block rule table only once
        // per distinct name, while preserving per-face provenance checks.
        std::unordered_map<std::string,std::optional<int>> ids;
        auto resolve=[&](std::string const& name,int& id){
            auto it=ids.find(name);
            if(it==ids.end()){
                int mapped=0;bool ok=independentMaterial(rules,name,mapped);
                it=ids.emplace(name,ok?std::optional<int>(mapped):std::nullopt).first;
            }
            if(!it->second)return false;
            id=*it->second;return true;
        };
        for(auto const& quad:native){
            Face query{};camera::Vec mid{};
            for(unsigned i=0;i<4;++i){
                for(unsigned k=0;k<3;++k){query[i].pos[k]=origin[k]+quad[i].position[k];mid[k]+=query[i].pos[k]*0.25;}
                for(unsigned k=0;k<2;++k){
                    auto uv=quad[i].packedUV[k];if(!std::isfinite(uv)||uv<0||uv>1){error="Invalid packed material UV";return false;}
                    query[i].uv[k]=mesh::atlasUV(uv);
                }
            }
            if(!nativecamera::validEye(mid)){error="Invalid native material position";return false;}
            Cell base{};for(unsigned i=0;i<3;++i)base[i]=int(std::floor(mid[i]));
            Entry const* matched=nullptr;bool ambiguous=false;
            for(int x=-1;x<=1;++x)for(int y=-1;y<=1;++y)for(int z=-1;z<=1;++z){
                auto it=blocks.find({base[0]+x,base[1]+y,base[2]+z});
                if(it==blocks.end())continue;
                for(auto const& e:it->second)
                    if(std::any_of(e.faces.begin(),e.faces.end(),[&](auto const& face){return sameFace(face,query);})){
                        if(matched&&(matched->name!=e.name||matched->cell!=e.cell)){
                            if(!omitted){error="Ambiguous native material provenance";return false;}
                            ambiguous=true;
                        }
                        matched=&e;
                    }
            }
            int id=0;Cell owner{};
            bool materialKnown=false;
            if(!ambiguous&&matched){
                owner=matched->cell;materialKnown=resolve(matched->name,id);
            }else if(!ambiguous&&cubeLookup&&queryEnabled.load()&&fullCubeOwner(quad,origin,clockwise,owner)){
                auto now=nativecamera::Clock::now();
                auto lookup=queried.find(owner);
                if(lookup!=queried.end()&&now-lookup->second.time<=queryAge){
                    materialKnown=resolve(lookup->second.name,id);
                }else if(requests.size()<queryLimit&&requests.insert(owner).second)requestOrder.push_back(owner);
            }
            if(!materialKnown){
                if(omitted){++*omitted;continue;}
                error=ambiguous?"Ambiguous native material provenance":matched?
                    "Unresolved native block state: "+matched->name:"No matching native mesher face";return false;
            }
            mesh::V3 center{};
            for(unsigned i=0;i<3;++i)center[i]=float(double(owner[i])+0.5-origin[i]);
            std::array<mesh::JavaVertex,4> mapped{};
            if(!mesh::translateQuad(quad,center,id,mapped,error)){
                if(omitted){++*omitted;continue;}return false;
            }
            result.push_back(mapped);
        }
        if(result.empty()){error="No proven native block faces in batch";return false;}
        out=std::move(result);error.clear();return true;
    }
};
inline Registry registry;

// Read the bounded libc++ string representation used by the ARM64 native
// game. No C++ object from the game is retained; invalid/ambiguous layouts
// are rejected. Offsets and signatures are based on the BedrockTools SDK.
template<class Valid>
inline std::string readNativeName(std::uintptr_t object,std::size_t offset,Valid valid){
    std::array<unsigned char,24> raw{};
    if(!nativecamera::readSelf(object,offset,raw.data(),raw.size()))return {};
    std::string found;
    auto accept=[&](std::string value){
        if(!valid(value))return true;
        if(!found.empty()&&found!=value){found.clear();return false;}
        found=std::move(value);return true;
    };
    auto longString=[&](unsigned sizeAt,unsigned ptrAt){
        std::uint64_t size=0,ptr=0;
        std::memcpy(&size,raw.data()+sizeAt,8);std::memcpy(&ptr,raw.data()+ptrAt,8);
        if(size==0||size>128)return true;
        std::string value(std::size_t(size),'\0');
        if(!nativecamera::readSelf(std::uintptr_t(ptr),0,value.data(),value.size()))return true;
        return accept(std::move(value));
    };
    if(!(raw[0]&1)){
        auto n=unsigned(raw[0]>>1);if(n<=22&&!accept(std::string(reinterpret_cast<char*>(raw.data()+1),n)))return {};
    }else if(!longString(8,16))return {};
    if(!(raw[23]&0x80)){
        auto n=unsigned(raw[23]);if(n<=22&&!accept(std::string(reinterpret_cast<char*>(raw.data()),n)))return {};
    }else if(!longString(8,0))return {};
    return found;
}
inline std::string blockName(void const* block){
    std::uintptr_t type=0;
    if(!nativecamera::readSelf(reinterpret_cast<std::uintptr_t>(block),0x68,&type,sizeof(type)))return {};
    return readNativeName(type,0xd0,canonical);
}
inline std::string biomeName(void const* biome){
    // BedrockTools DebugMenu reads Biome::mHash (0x190) + HashedString::mString (8).
    return readNativeName(reinterpret_cast<std::uintptr_t>(biome),0x198,
        [](std::string_view name){return !nativecamera::biomeSymbol(name).empty();});
}
}
