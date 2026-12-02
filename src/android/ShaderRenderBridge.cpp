#include "ShaderRenderBridge.h"
#include "OptLeviWorldProvider.h"
#include "ShaderWorldRuntime.h"
#include "ShaderCameraMath.h"
#include "ShaderDiagnostics.h"
#include "ShaderHookTrace.h"
#include "ShaderGeometrySurvey.h"
#include "ShaderWorldThreadCorrelation.h"
#include "ShaderBedrockBuildProbe.h"
#include "ShaderNativeMeshSample.h"
#include "ShaderNativeCameraBridge.h"
#include "ShaderNativePlayerBridge.h"
#include "ShaderEyeInputs.h"
#include "ShaderNativeMaterialBridge.h"
#include "ShaderNativeBufferMirror.h"
#include "ShaderNativeMaterialContract.h"
#include "ShaderNativeRenderScope.h"

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <pl/memory/Hook.hpp>
#include <dlfcn.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace modmenu::android::shaderbridge {
namespace {
using namespace shaderworld;
std::mutex reportMu;
std::string lastReport="Native draw bridge not initialized";
std::atomic<unsigned> hookCount{0};
std::atomic<NativeDrawObserver> nativeDrawObserver{nullptr};
std::atomic<OptLeviNativeDrawCallbackV1> externalCallback{nullptr};
std::atomic<void*> externalUser{nullptr};
void externalDrawObserver(NativeDrawEvent const& event) noexcept {
    auto cb=externalCallback.load(std::memory_order_acquire);
    if(!cb)return;
    OptLeviNativeDrawV1 out{};
    out.struct_size=sizeof(out);
    out.program=event.program;out.framebuffer=event.framebuffer;
    out.mode=event.mode;out.index_type=event.indexType;
    out.count=event.count;out.instances=event.instances;
    out.first=event.first;out.base_vertex=event.baseVertex;
    out.index_offset=event.indexOffset;out.indexed=event.indexed?1u:0u;
    try {cb(&out,externalUser.load(std::memory_order_acquire));}
    catch(...){shaderdiagnostics::record("Native provider error","Observer threw; original draw preserved");}
}
std::atomic<unsigned> providerDraws{0};
// Exact-build world render scope. Camera fields are copied by a bounded
// self-read after the original call; this is not an opaque phase marker.
nativecamera::Mailbox cameraMailbox;
// Independent client-thread camera route derived from BedrockTools 1.5.12 SDK.
nativecamera::Mailbox clientCameraMailbox;
std::atomic<unsigned> clientCameraSamples{0},clientCameraFailures{0};
nativecamera::EnvironmentMailbox environmentMailbox;
nativecamera::EnvironmentMailbox biomeMailbox;
nativeplayer::Mailbox playerMailbox;
std::atomic<std::uintptr_t> currentDimension{0},currentRegion{0};
// The verified ClientInstance callback owns world identity once observed.
std::atomic<bool> clientWorldAuthority{false};
std::mutex worldIdentityMu;
std::atomic<unsigned> clientWorldSamples{0},materialQueriesServiced{0},nativeBiomeSamples{0};
std::atomic<unsigned> rendererCameraMatches{0},clientCameraMatches{0},cameraConflicts{0};
using GetBlockFn=const void*(*)(void*,const nativematerial::Cell*,std::int32_t);
using GetPlainBlockFn=const void*(*)(void*,const nativematerial::Cell&);
using GetBiomeFn=void*(*)(void*,const nativematerial::Cell&);
std::atomic<GetBlockFn> getBlockForLookup{nullptr};
std::atomic<GetPlainBlockFn> plainBlockForLookup{nullptr};
std::atomic<GetBlockFn> layeredEyeLookup{nullptr};
std::atomic<GetBiomeFn> getBiomeForLookup{nullptr};
std::atomic<unsigned> cameraSamples{0},environmentSamples{0};
std::atomic<std::uint64_t> liveMeshRecognitions{0},liveMeshVertices{0},liveMeshTriangles{0};
std::atomic<unsigned> cameraAttempts{0},cameraNoScreen{0},cameraReadFailures{0};
std::atomic<unsigned> environmentCalls{0},environmentNoCapture{0},environmentNoPlayer{0},
    environmentWrongDimension{0},environmentReadFailures{0},environmentInvalid{0};
std::atomic<unsigned> meshBuildCalls{0},tessBlockCalls{0},tessVertexCalls{0},
    tessCellFailures{0},tessNameFailures{0},tessAcceptedBlocks{0};
// Only query live world objects on their callback thread. Validate the
// region before draining the queue; a failed read must not discard requests.
void serviceMaterialQueries(std::uintptr_t region){
    auto getBlock=getBlockForLookup.load(std::memory_order_acquire);
    auto plain=plainBlockForLookup.load(std::memory_order_acquire);
    if((!getBlock&&!plain)||!captureRequested())return;
    std::uintptr_t vtable=0,chunkAddress=0;
    std::int16_t low=0,high=0;
    if(!nativecamera::readSelf(region,0,&vtable,sizeof(vtable))||
       !nativecamera::readSelf(vtable,0x138,&chunkAddress,sizeof(chunkAddress))||
       !nativecamera::readSelf(region,0x42,&low,sizeof(low))||
       !nativecamera::readSelf(region,0x40,&high,sizeof(high))||low>=high||!chunkAddress)return;
    Dl_info info{};
    if(!dladdr(reinterpret_cast<void*>(chunkAddress),&info)||!info.dli_fname||
       std::string_view(info.dli_fname).find("libminecraftpe.so")==std::string_view::npos)return;
    // Bound lookups per callback. Never force a terrain rebuild or wait
    // for the GPU in order to obtain a missing block name.
    std::uint64_t epoch=0;
    auto cells=nativematerial::registry.takeQueries(epoch,96);
    if(cells.empty())return;
    using GetChunkFn=void*(*)(void*,const nativematerial::Cell&);
    auto getChunk=reinterpret_cast<GetChunkFn>(chunkAddress);
    std::vector<std::pair<nativematerial::Cell,std::string>> results;results.reserve(cells.size());
    auto* source=reinterpret_cast<void*>(region);
    for(auto const& cell:cells){
        std::string name;
        if(cell[1]>=low&&cell[1]<high&&getChunk(source,cell)){
            auto block=getBlock?getBlock(source,&cell,0):plain(source,cell);
            if(block)name=nativematerial::blockName(block);
        }
        results.emplace_back(cell,std::move(name));
    }
    nativematerial::registry.submitQueries(epoch,results);
    materialQueriesServiced.fetch_add(unsigned(results.size()),std::memory_order_relaxed);
}
// Read the biome of the local player (not the third-person camera)
// on the same client callback that owns the world data. This follows
// BedrockTools DebugMenu with the loaded-chunk and height checks from
// Immersive Storms. No native object is retained across threads.
std::string samplePlayerBiome(void* player,std::uintptr_t region){
    auto getBiome=getBiomeForLookup.load(std::memory_order_acquire);
    if(!getBiome||!player||!region)return {};
    std::uintptr_t state=0,vtable=0,chunkFn=0;
    std::array<float,3> position{};
    std::int16_t low=0,high=0;
    if(!nativecamera::readSelf(reinterpret_cast<std::uintptr_t>(player),0x228,&state,sizeof(state))||
       !nativecamera::readSelf(state,0,position.data(),sizeof(position))||
       !nativecamera::validEye({position[0],position[1],position[2]})||
       !nativecamera::readSelf(region,0x42,&low,sizeof(low))||
       !nativecamera::readSelf(region,0x40,&high,sizeof(high))||low>=high||
       !nativecamera::readSelf(region,0,&vtable,sizeof(vtable))||
       !nativecamera::readSelf(vtable,0x138,&chunkFn,sizeof(chunkFn))||!chunkFn)return {};
    nativematerial::Cell cell{int(std::floor(position[0])),int(std::floor(position[1])),int(std::floor(position[2]))};
    if(cell[1]<low||cell[1]>=high)return {};
    Dl_info info{};
    if(!dladdr(reinterpret_cast<void*>(chunkFn),&info)||!info.dli_fname||
       std::string_view(info.dli_fname).find("libminecraftpe.so")==std::string_view::npos)return {};
    using GetChunk=void*(*)(void*,const nativematerial::Cell&);
    auto* source=reinterpret_cast<void*>(region);
    if(!reinterpret_cast<GetChunk>(chunkFn)(source,cell))return {};
    return nativematerial::biomeName(getBiome(source,cell));
}
using ClientUpdateFn=bool(*)(void*,bool,bool);
std::atomic<ClientUpdateFn> clientUpdateOriginal{nullptr};
void* clientUpdateTarget=nullptr;
using PlayerTickFn=void(*)(void*);
std::atomic<PlayerTickFn> playerTickOriginal{nullptr};
void* playerTickTarget=nullptr;
std::mutex worldSampleMu;
std::atomic<unsigned> playerTickCalls{0},playerTickSamples{0};
bool environmentHookAttempted=false;
static std::uintptr_t uniqueGameSignature(std::string_view pattern);
// BedrockTools GetPerspective; DynamicThirdPerson CameraApi::client at +8.
// Never call an invented camera API object. Observe only original returns.
using PerspectiveFn=int(*)(void const*);
std::atomic<PerspectiveFn> perspectiveOriginal{nullptr};
void* perspectiveTarget=nullptr;
std::mutex perspectiveMu;
std::uintptr_t perspectiveClient=0;
int perspectiveMode=-1;
nativecamera::Clock::time_point perspectiveTime{};
void clearPerspective(){
    std::lock_guard lock(perspectiveMu);
    perspectiveClient=0;perspectiveMode=-1;perspectiveTime={};
}
int perspectiveObserver(void const* api){
    auto original=perspectiveOriginal.load(std::memory_order_acquire);
    if(!original)return -1;
    const int mode=original(api);
    if(!captureRequested()||!api)return mode;
    std::uintptr_t client=0;
    if(!nativecamera::readSelf(reinterpret_cast<std::uintptr_t>(api),8,&client,sizeof(client))||!client)return mode;
    std::lock_guard lock(perspectiveMu);
    perspectiveClient=client;perspectiveMode=mode>=0&&mode<=2?mode:-1;
    perspectiveTime=nativecamera::Clock::now();
    return mode;
}
bool measuredFirstPerson(void* client,void* player,camera::Vec const& camera){
    int mode=-1;
    {
        std::unique_lock lock(perspectiveMu,std::try_to_lock);
        if(!lock.owns_lock()||perspectiveClient!=reinterpret_cast<std::uintptr_t>(client)||
           perspectiveTime==nativecamera::Clock::time_point{}||
           nativecamera::Clock::now()-perspectiveTime>std::chrono::milliseconds(150))return false;
        mode=perspectiveMode;
    }
    // BedrockTools Actor::bounds(): AABB component pointer at 0x228+8.
    std::uintptr_t bounds=0;
    std::array<float,6> aabb{};
    if(!nativecamera::readSelf(reinterpret_cast<std::uintptr_t>(player),0x230,&bounds,sizeof(bounds))||
       !nativecamera::readSelf(bounds,0,aabb.data(),sizeof(aabb)))return false;
    return eyeinputs::firstPersonEye(mode,camera,{aabb[0],aabb[1],aabb[2]},{aabb[3],aabb[4],aabb[5]});
}
std::atomic<unsigned> perspectiveEyeSamples{0},nativeLightSamples{0};
// Public LeviLamina declarations provide names and signatures, not Android
// offsets. Resolve only an actual symbol exported by the exact loaded game.
// Do not apply a Windows vtable index to an ARM64 object.
struct NativeEyeGetters {
    struct Vec3 {float x,y,z;};
    struct BrightnessPair {std::uint8_t sky,block;};
    Vec3(*eye)(void const*)=nullptr;
    BrightnessPair(*light)(void const*,nativematerial::Cell const&)=nullptr;
    std::uint8_t(*sky)(void const*,nativematerial::Cell const&)=nullptr;
    const void*(*block)(void const*,nativematerial::Cell const&)=nullptr;
    const void*(*liquid)(void const*,nativematerial::Cell const&)=nullptr;
} eyeGetters;
// Static evidence from supplied alternate ELF eb291b88...:
// BlockSource candidate 0x10372d1c calls chunk-pair candidate
// 0x10bacf88 at +0x64. The latter expands the two light nibbles.
// Both signatures are independently unique in that ELF. In the actual
// 1.26.66.1 game, require both to match uniquely AND verify the BL link.
// No RVA from the alternate image is ever called.
static std::uintptr_t resolveBrightnessPair(){
    const auto pair=uniqueGameSignature(
        "FF 03 01 D1 FD 7B 01 A9 F6 57 02 A9 F4 4F 03 A9 FD 43 00 91 56 D0 3B D5 F4 03 00 AA E0 03 00 91 C8 16 40 F9 F3 03 01 AA E8 07 00 F9 ? ? ? ? 88 02 40 F9 E1 03 00 91 E0 03 14 AA ? ? ? F9 00 01 3F D6 ? ? ? ? 82 86 40 79 F5 03 00 AA E0 03 00 91 E1 03 13 AA ? ? ? ? E1 03 00 91 E0 03 15 AA ? ? ? ? C8 16 40 F9 E9 07 40 F9 1F 01 09 EB");
    if(!pair)return 0;
    const auto chunk=uniqueGameSignature(
        "08 24 58 A9 AA D8 89 D2 8A 9D B8 F2 CA 89 DD F2 29 01 08 CB 8A D8 E9 F2 2B FD 43 93 29 04 40 79 6B 7D 0A 9B 2A 3D 00 13 4A 7D 44 93 7F 01 0A EB ? ? ? ? FD 7B BF A9 FD 03 00 91 2B 00 40 39 29 0D 00 12 0C 0D 80 52 2D 04 40 39 1F 20 03 D5 40 21 2C 9B 29 21 0B 2A 21 11 0D 0B ? ? ? ? E8 03 00 2A 00 1C 04 53 00 0D 18 33 FD 7B C1 A8 C0 03 5F D6");
    std::uint32_t branch=0;
    if(!chunk||!nativecamera::readSelf(pair,0x64,&branch,sizeof(branch))||(branch&0xfc000000u)!=0x94000000u)return 0;
    auto imm=std::int64_t(branch&0x03ffffffu);
    if(imm&0x02000000)imm-=0x04000000;
    const auto target=std::int64_t(pair)+0x64+imm*4;
    return target>0&&std::uintptr_t(target)==chunk?pair:0;
}
void resolveEyeGetters(){
    void* handle=dlopen("libminecraftpe.so",RTLD_NOW|RTLD_NOLOAD);
    if(!handle){
        shaderdiagnostics::record("Native eye inputs","Loaded game handle unavailable; named getter path disabled");return;
    }
    auto resolve=[&](char const* name,auto& fn){
        auto address=dlsym(handle,name);
        Dl_info info{};
        if(!address||!dladdr(address,&info)||!info.dli_fname||
           std::string_view(info.dli_fname).find("libminecraftpe.so")==std::string_view::npos)return;
        // Executable PT_LOAD membership for this exact image; data symbols
        // and another DSO's exported methods are not valid getter targets.
        struct Check {std::uintptr_t address,base;bool valid=false;};
        Check check{reinterpret_cast<std::uintptr_t>(address),reinterpret_cast<std::uintptr_t>(info.dli_fbase)};
        dl_iterate_phdr([](dl_phdr_info* module,std::size_t,void* raw){
            auto& c=*static_cast<Check*>(raw);
            if(std::uintptr_t(module->dlpi_addr)!=c.base)return 0;
            for(std::size_t i=0;i<module->dlpi_phnum;++i){
                auto const& p=module->dlpi_phdr[i];
                if(p.p_type==PT_LOAD&&(p.p_flags&PF_X)&&c.address>=c.base+p.p_vaddr&&
                   c.address-(c.base+p.p_vaddr)<p.p_filesz){c.valid=true;break;}
            }
            return 1;
        },&check);
        if(check.valid)fn=reinterpret_cast<std::remove_reference_t<decltype(fn)>>(address);
    };
    resolve("_ZNK5Actor9getEyePosEv",eyeGetters.eye);
    resolve("_ZNK11BlockSource17getBrightnessPairERK8BlockPos",eyeGetters.light);
    resolve("_ZNK11BlockSource21getSkylightBrightnessERK8BlockPos",eyeGetters.sky);
    resolve("_ZNK11BlockSource8getBlockERK8BlockPos",eyeGetters.block);
    resolve("_ZNK11BlockSource14getLiquidBlockERK8BlockPos",eyeGetters.liquid);
    dlclose(handle);
    const bool namedPair=bool(eyeGetters.light);
    if(!eyeGetters.light)eyeGetters.light=reinterpret_cast<decltype(eyeGetters.light)>(resolveBrightnessPair());
    shaderdiagnostics::record("Native eye inputs","Named eye="+std::to_string(bool(eyeGetters.eye))+
        " namedLightPair="+std::to_string(namedPair)+" signatureLightPair="+std::to_string(!namedPair&&bool(eyeGetters.light))+
        " sky="+std::to_string(bool(eyeGetters.sky))+
        " block="+std::to_string(bool(eyeGetters.block))+" liquid="+std::to_string(bool(eyeGetters.liquid)));
}
eyeinputs::Sample sampleEye(void* client,void* player,std::uintptr_t renderer,std::uintptr_t region,camera::Vec const& camera){
    eyeinputs::Sample out;
    out.world=nativematerial::registry.activeGeneration();out.camera=camera;
    if(!out.world||!client||!player||!renderer||!nativecamera::validEye(camera))return out;
    // Eye position must not depend on a successful chunk/light lookup.
    if(eyeGetters.eye){
        auto e=eyeGetters.eye(player);camera::Vec eye{e.x,e.y,e.z};
        if(nativecamera::validEye(eye)&&std::hypot(eye[0]-camera[0],eye[1]-camera[1],eye[2]-camera[2])<=128)out.eye=eye;
    }
    if(!out.eye&&measuredFirstPerson(client,player,camera)){
        out.eye=camera;++perspectiveEyeSamples;
    }
    if(!region)return out;
    std::uintptr_t table=0,chunk=0;
    std::int16_t low=0,high=0;
    if(!nativecamera::readSelf(region,0,&table,sizeof(table))||
       !nativecamera::readSelf(table,0x138,&chunk,sizeof(chunk))||
       !nativecamera::readSelf(region,0x42,&low,sizeof(low))||
       !nativecamera::readSelf(region,0x40,&high,sizeof(high))||low>=high||!chunk)return out;
    Dl_info info{};
    if(!dladdr(reinterpret_cast<void*>(chunk),&info)||!info.dli_fname||
       std::string_view(info.dli_fname).find("libminecraftpe.so")==std::string_view::npos)return out;
    auto source=reinterpret_cast<void*>(region);
    auto loaded=[&](camera::Vec const& p,nativematerial::Cell& cell){
        if(!nativecamera::validEye(p))return false;
        for(unsigned i=0;i<3;++i)cell[i]=int(std::floor(p[i]));
        if(cell[1]<low||cell[1]>=high)return false;
        using Chunk=void*(*)(void*,nativematerial::Cell const&);
        return reinterpret_cast<Chunk>(chunk)(source,cell)!=nullptr;
    };
    if(out.eye&&eyeGetters.light){
        nativematerial::Cell cell{};
        if(loaded(*out.eye,cell)){
            const auto pair=eyeGetters.light(source,cell);
            auto light=eyeinputs::decodePair(unsigned(pair.sky)|(unsigned(pair.block)<<8));
            if(light&&(!eyeGetters.sky||eyeGetters.sky(source,cell)==light->sky)){
                out.light=*light;++nativeLightSamples;
            }
        }
    }
    nativematerial::Cell cameraCell{};
    unsigned char medium=255;
    if(loaded(camera,cameraCell)&&nativecamera::readSelf(renderer,0x949,&medium,1)){
        if(eyeGetters.block&&eyeGetters.liquid){
            auto block=nativematerial::blockName(eyeGetters.block(source,cameraCell));
            auto liquid=nativematerial::blockName(eyeGetters.liquid(source,cameraCell));
            out.medium=eyeinputs::immersion(medium,liquid,block);
        }
        if(!out.medium){
            // The existing material lookup only proves layer 0. Layer 1
            // is enabled by a separate match of the full two-way dispatch.
            if(auto layered=layeredEyeLookup.load(std::memory_order_acquire)){
                auto primary=nativematerial::blockName(layered(source,&cameraCell,0));
                auto extra=nativematerial::blockName(layered(source,&cameraCell,1));
                out.medium=eyeinputs::immersionFromLayers(medium,primary,extra);
            }
        }
    }
    return out;
}
struct WorldGetters {
    void*(*player)(void*)=nullptr;
    bool(*actorRemoved)(void*)=nullptr;
    int(*dimensionId)(void*)=nullptr;
    int(*ticks)(void*)=nullptr;
    float(*timeOfDay)(void*,float)=nullptr;
    float(*rain)(void*,float)=nullptr;
    float(*lightning)(void*,float)=nullptr;
} worldGetters;
void clearClientWorld(){
    clearPerspective();
    clientCameraMailbox.clear();environmentMailbox.clear();biomeMailbox.clear();playerMailbox.clear();
    std::lock_guard lock(worldIdentityMu);
    if(clientWorldAuthority.load(std::memory_order_relaxed)){
        currentDimension.store(0,std::memory_order_release);currentRegion.store(0,std::memory_order_release);
        nativematerial::registry.worldChanged(0,0);
    }
}
void sampleClientWorld(void* client,void* player){
    if(!player||(worldGetters.actorRemoved&&worldGetters.actorRemoved(player))){++environmentNoPlayer;clearClientWorld();return;}
    if(worldGetters.dimensionId(player)!=0){++environmentWrongDimension;clearClientWorld();return;}
    // BedrockTools SDK ClientInstance::mLevelRenderer (0x1b8),
    // LevelRenderer::mLevelRendererPlayer (0x430), mCamPos (0x614).
    // Copy on the native callback thread; the GLES consumer must still
    // validate the sample against two independent subchunk matrices.
    std::uintptr_t renderer=0,playerRenderer=0,rendererDimension=0;
    std::uintptr_t level=0,dimension=0,weather=0,region=0;
    if(!nativecamera::readSelf(reinterpret_cast<std::uintptr_t>(player),0x1f0,&level,sizeof(level))||
       !nativecamera::readSelf(reinterpret_cast<std::uintptr_t>(player),0x1e0,&dimension,sizeof(dimension))||
       !level||!dimension){
        ++environmentReadFailures;clearClientWorld();return;
    }
    {
        std::lock_guard lock(worldIdentityMu);
        clientWorldAuthority.store(true,std::memory_order_release);
        if(currentDimension.exchange(dimension,std::memory_order_acq_rel)!=dimension)currentRegion.store(0,std::memory_order_release);
        const auto previous=nativematerial::registry.activeGeneration();
        nativematerial::registry.worldChanged(level,dimension);
        if(previous!=nativematerial::registry.activeGeneration()){
            clearPerspective();
            cameraMailbox.clear();clientCameraMailbox.clear();environmentMailbox.clear();
            biomeMailbox.clear();playerMailbox.clear();
        }
    }
    clientWorldSamples.fetch_add(1,std::memory_order_relaxed);
    // Exact Gold Mine V2 Immersive Storms world() route: ClientRenderer,
    // PlayerRenderer, RendererDimension, RendererRegion. The player and
    // renderer must refer to the same live dimension. Do not assume a
    // Dimension+0xd0 pointer has the BlockSource ABI on this build.
    camera::Vec eye{};
    std::uintptr_t state=0;
    std::array<float,3> playerPos{};
    const bool linkedRenderer=nativecamera::readSelf(reinterpret_cast<std::uintptr_t>(client),0x1b8,&renderer,sizeof(renderer))&&
        nativecamera::readSelf(renderer,0x430,&playerRenderer,sizeof(playerRenderer))&&
        nativecamera::readSelf(playerRenderer,0x968,&rendererDimension,sizeof(rendererDimension))&&rendererDimension==dimension;
    const bool validCamera=linkedRenderer&&nativecamera::readRendererEye(reinterpret_cast<void*>(renderer),eye)&&
       nativecamera::readSelf(reinterpret_cast<std::uintptr_t>(player),0x228,&state,sizeof(state))&&
       nativecamera::readSelf(state,0,playerPos.data(),sizeof(playerPos))&&
       nativecamera::validEye({playerPos[0],playerPos[1],playerPos[2]})&&
       std::hypot(eye[0]-playerPos[0],eye[1]-playerPos[1],eye[2]-playerPos[2])<=128.0;
    if(validCamera){
        clientCameraMailbox.publish(eye);++clientCameraSamples;
    }else{++clientCameraFailures;} // A same-world tick sample expires naturally.
    auto playerData=nativeplayer::sample(player,dimension);
    // The client callback can service queries even if RenderLevel and GLES
    // are on different threads. Use the source-verified region pointer.
    if(linkedRenderer&&nativecamera::readSelf(playerRenderer,0x958,&region,sizeof(region))&&region){
        currentRegion.store(region,std::memory_order_release);
        serviceMaterialQueries(region);
        if(validCamera)playerData.eye=sampleEye(client,player,playerRenderer,region,eye);
        // Biome does not depend on the celestial clock conversion. Keep
        // independent evidence so invalid weather cannot hide a real biome.
        nativecamera::Environment biome;
        biome.dimension=dimension;biome.biome=samplePlayerBiome(player,region);
        if(!biome.biome.empty()){biomeMailbox.publish(biome);++nativeBiomeSamples;}
        else biomeMailbox.clear();
    }else{
        biomeMailbox.clear();currentRegion.store(0,std::memory_order_release);
        if(validCamera)playerData.eye=sampleEye(client,player,playerRenderer,0,eye);
    }
    playerMailbox.publish(playerData);
    if(!worldGetters.ticks||!worldGetters.timeOfDay||
       !nativecamera::readSelf(dimension,0x1b8,&weather,sizeof(weather))||!weather){
        ++environmentReadFailures;environmentMailbox.clear();return;
    }
    auto* d=reinterpret_cast<void*>(dimension);
    auto* w=reinterpret_cast<void*>(weather);
    // BedrockTools SDK Weather current rain/lightning fields (0x38/0x44).
    // If native getters are unavailable, read current values at tick delta 1.
    float rain=0,lightning=0;
    const bool rainOk=worldGetters.rain?(rain=worldGetters.rain(w,1.0f),true):
        nativecamera::readSelf(weather,0x38,&rain,sizeof(rain));
    const bool lightningOk=worldGetters.lightning?(lightning=worldGetters.lightning(w,1.0f),true):
        nativecamera::readSelf(weather,0x44,&lightning,sizeof(lightning));
    nativecamera::Environment env;
    if(rainOk&&lightningOk&&nativecamera::environment(worldGetters.ticks(reinterpret_cast<void*>(level)),
        worldGetters.timeOfDay(d,1.0f),rain,lightning,env)){
        env.dimension=dimension;
        environmentMailbox.publish(env);++environmentSamples;
    }else{++environmentInvalid;environmentMailbox.clear();}
    return;
}
bool clientUpdateObserver(void* client,bool a,bool b){
    auto original=clientUpdateOriginal.load(std::memory_order_acquire);if(!original)return false;
    environmentCalls.fetch_add(1,std::memory_order_relaxed);
    bool result=original(client,a,b);
    std::unique_lock lock(worldSampleMu,std::try_to_lock);
    if(!lock.owns_lock())return result;
    if(!captureRequested()||!client){++environmentNoCapture;clearClientWorld();return result;}
    sampleClientWorld(client,worldGetters.player(client));
    return result;
}
// Gold Mine / Immersive Storms 1.26.66.1 PlayerTick ABI and PlayerClient field.
// Only local-player callbacks may publish a world snapshot; no native object
// survives the call. The client update route remains authoritative for unload.
void playerTickObserver(void* player){
    auto original=playerTickOriginal.load(std::memory_order_acquire);if(!original)return;
    original(player);++playerTickCalls;
    if(!captureRequested()||!player||!worldGetters.player||!worldGetters.actorRemoved||
       worldGetters.actorRemoved(player))return;
    std::unique_lock lock(worldSampleMu,std::try_to_lock);
    if(!lock.owns_lock())return;
    std::uintptr_t client=0;
    if(!nativecamera::readSelf(reinterpret_cast<std::uintptr_t>(player),0xca8,&client,sizeof(client))||
       !client||worldGetters.player(reinterpret_cast<void*>(client))!=player)return;
    if(worldGetters.dimensionId(player)!=0)return;
    // Avoid duplicate expensive lookups when the regular client update
    // already produced a fresh, dimension-correlated snapshot.
    if(clientCameraMailbox.latest()&&
       environmentMailbox.latest(currentDimension.load(std::memory_order_acquire)))return;
    ++playerTickSamples;
    sampleClientWorld(reinterpret_cast<void*>(client),player);
}
using MeshBuildFn=void(*)(void*,void*,bool,std::int32_t,bool,const void*);
using TessBlockFn=bool(*)(void*,void*,const void*,const nativematerial::Cell*,std::uint64_t,const void*);
using TessVertexFn=void(*)(void*,float,float,float);
std::atomic<MeshBuildFn> meshBuildOriginal{nullptr};
std::atomic<TessBlockFn> tessBlockOriginal{nullptr};
std::atomic<TessVertexFn> tessVertexOriginal{nullptr};
void* meshBuildTarget=nullptr,*tessBlockTarget=nullptr,*tessVertexTarget=nullptr;
bool materialHookAttempted=false;
using BrightnessFn=void(*)(void*,void*,const nativematerial::Cell*);
std::atomic<BrightnessFn> brightnessOriginal{nullptr};
void* brightnessTarget=nullptr;
std::atomic<std::uint64_t> materialInvalidations{0};
void brightnessObserver(void* coordinator,void* source,const nativematerial::Cell* cell){
    auto original=brightnessOriginal.load(std::memory_order_acquire);if(!original)return;
    nativematerial::Cell position{};
    const bool known=captureRequested()&&source&&reinterpret_cast<std::uintptr_t>(source)==currentRegion.load(std::memory_order_acquire)&&
        nativecamera::readSelf(reinterpret_cast<std::uintptr_t>(cell),0,&position,sizeof(position))&&nativematerial::validCell(position);
    if(known&&nativematerial::registry.invalidateNeighborhood(position))++materialInvalidations;
    original(coordinator,source,cell);
    if(known&&reinterpret_cast<std::uintptr_t>(source)==currentRegion.load(std::memory_order_acquire))
        nativematerial::registry.invalidateNeighborhood(position);
}
thread_local unsigned meshBuildDepth=0;
thread_local std::uint64_t meshGeneration=0;
thread_local std::vector<nativematerial::Entry> meshEntries;
struct CapturedBlock {
    void* tess=nullptr;nativematerial::Entry entry;
    std::array<nativematerial::Vertex,256> vertices{};
    unsigned count=0;bool failed=false;
};
thread_local CapturedBlock* capturedBlock=nullptr;
void meshBuildObserver(void* builder,void* result,bool a,std::int32_t b,bool c,const void* d){
    auto original=meshBuildOriginal.load(std::memory_order_acquire);if(!original)return;
    meshBuildCalls.fetch_add(1,std::memory_order_relaxed);
    bool outer=meshBuildDepth++==0;
    if(outer){meshEntries.clear();meshGeneration=nativematerial::registry.meshRevision();}
    original(builder,result,a,b,c,d);
    --meshBuildDepth;
    if(outer){
        if(!meshEntries.empty())nativematerial::registry.submit(meshGeneration,meshEntries);
        meshEntries.clear();
    }
}
bool tessBlockObserver(void* tess,void* meshTess,const void* block,const nativematerial::Cell* pos,
                       std::uint64_t faces,const void* extra){
    auto original=tessBlockOriginal.load(std::memory_order_acquire);if(!original)return false;
    tessBlockCalls.fetch_add(1,std::memory_order_relaxed);
    if(!captureRequested()||capturedBlock||!meshTess||!pos||!block||
       meshEntries.size()>=8192)
        return original(tess,meshTess,block,pos,faces,extra);
    CapturedBlock observed;
    observed.tess=meshTess;
    if(!nativecamera::readSelf(reinterpret_cast<std::uintptr_t>(pos),0,&observed.entry.cell,sizeof(observed.entry.cell))||
       !nativematerial::validCell(observed.entry.cell)){
        tessCellFailures.fetch_add(1,std::memory_order_relaxed);return original(tess,meshTess,block,pos,faces,extra);
    }
    observed.entry.name=nativematerial::blockName(block);
    if(observed.entry.name.empty()){tessNameFailures.fetch_add(1,std::memory_order_relaxed);return original(tess,meshTess,block,pos,faces,extra);}
    auto generation=nativematerial::registry.meshRevision();
    capturedBlock=&observed;
    bool ok=original(tess,meshTess,block,pos,faces,extra);
    capturedBlock=nullptr;
    if(ok&&!observed.failed&&observed.count&&observed.count%4==0){
        for(unsigned i=0;i<observed.count;i+=4){
            nativematerial::Face raw{},face{};
            std::copy_n(observed.vertices.begin()+i,4,raw.begin());
            if(nativematerial::normalizeFace(raw,observed.entry.cell,face))observed.entry.faces.push_back(face);
        }
        if(!observed.entry.faces.empty()){
            tessAcceptedBlocks.fetch_add(1,std::memory_order_relaxed);
            if(meshBuildDepth)meshEntries.push_back(std::move(observed.entry));
            else nativematerial::registry.submit(generation,{observed.entry});
        }
    }
    return ok;
}
void tessVertexObserver(void* tess,float x,float y,float z){
    auto original=tessVertexOriginal.load(std::memory_order_acquire);if(!original)return;
    if(capturedBlock&&capturedBlock->tess==tess&&!capturedBlock->failed){
        tessVertexCalls.fetch_add(1,std::memory_order_relaxed);
        auto& block=*capturedBlock;
        nativematerial::Vertex vertex;vertex.pos={x,y,z};
        if(block.count>=block.vertices.size()||
           !nativecamera::readSelf(reinterpret_cast<std::uintptr_t>(tess),0x18c,vertex.uv.data(),sizeof(vertex.uv)))
            block.failed=true;
        else block.vertices[block.count++]=vertex;
    }
    original(tess,x,y,z);
}

// Prototypes and unique byte signatures from BedrockTools 1.5.12
// ViewModel. Exact-build gate remains mandatory; originals forward once.
using FirstPersonFn=void(*)(void*,void*,void*,int);
using HandFn=void(*)(void*,void*,void*,int,float);
using ActorRenderFn=void(*)(void*,void*,void*,void*,void*,int);
std::atomic<FirstPersonFn> firstPersonOriginal{nullptr};
std::atomic<HandFn> handOriginal{nullptr};
std::atomic<ActorRenderFn> actorRenderOriginal{nullptr};
void* firstPersonTarget=nullptr,*handTarget=nullptr,*actorRenderTarget=nullptr;
bool scopeHooksAttempted=false;
std::atomic<std::uint64_t> actorScopeCalls{0},handScopeCalls{0},scopedMeshes{0};
void firstPersonObserver(void* self,void* render,void* projection,int flags){
    auto original=firstPersonOriginal.load(std::memory_order_acquire);if(!original)return;
    if(!captureRequested()){original(self,render,projection,flags);return;}
    renderscope::Guard scope(renderscope::Role::Hand,reinterpret_cast<std::uintptr_t>(render),
        reinterpret_cast<std::uintptr_t>(eglGetCurrentContext()));
    ++handScopeCalls;original(self,render,projection,flags);
}
void handObserver(void* self,void* render,void* player,int mainHand,float alpha){
    auto original=handOriginal.load(std::memory_order_acquire);if(!original)return;
    if(!captureRequested()){original(self,render,player,mainHand,alpha);return;}
    renderscope::Guard scope(renderscope::Role::Hand,reinterpret_cast<std::uintptr_t>(render),
        reinterpret_cast<std::uintptr_t>(eglGetCurrentContext()));
    ++handScopeCalls;original(self,render,player,mainHand,alpha);
}
void actorRenderObserver(void* self,void* render,void* actor,void* position,void* rotation,int ignoreLight){
    auto original=actorRenderOriginal.load(std::memory_order_acquire);if(!original)return;
    if(!captureRequested()){original(self,render,actor,position,rotation,ignoreLight);return;}
    renderscope::Guard scope(renderscope::Role::Actor,reinterpret_cast<std::uintptr_t>(render),
        reinterpret_cast<std::uintptr_t>(eglGetCurrentContext()));
    ++actorScopeCalls;original(self,render,actor,position,rotation,ignoreLight);
}
std::mutex installMu;
using RenderLevelFn=void (*)(void*,void*,void*);
std::atomic<RenderLevelFn> renderLevelOriginal{nullptr};
void* renderLevelTarget=nullptr;
std::atomic<unsigned> renderLevelCalls{0},renderLevelDraws{0};
// The graphics RenderStage is different from the world-update RenderLevel.
// Never map it to an Iris deferred phase without a verified phase adapter.
using RenderStageFn=void (*)(void*,void*,const void*);
std::atomic<RenderStageFn> renderStageOriginal{nullptr};
void* renderStageTarget=nullptr;
std::atomic<std::uint64_t> renderStageCalls{0},renderStageWithEgl{0},renderStageDraws{0};
thread_local unsigned renderStageDepth=0;
enum class StageHookState { Pending, Installed, Failed, Unsupported };
StageHookState stageHookState=StageHookState::Pending;
void renderStageObserver(void* stage,void* screen,const void* frameInfo){
    ++renderStageDepth;
    struct Guard{~Guard(){--renderStageDepth;}} guard;
    renderStageCalls.fetch_add(1,std::memory_order_relaxed);
    if(eglGetCurrentContext()!=EGL_NO_CONTEXT)
        renderStageWithEgl.fetch_add(1,std::memory_order_relaxed);
    // Return the unmodified call and arguments to vanilla.
    if(auto original=renderStageOriginal.load(std::memory_order_acquire))
        original(stage,screen,frameInfo);
}
std::string renderStageReport(){
    std::lock_guard lock(installMu);
    const char* state=stageHookState==StageHookState::Installed?"installed":
        stageHookState==StageHookState::Failed?"failed":
        stageHookState==StageHookState::Unsupported?"unsupported":"pending";
    return std::string("Verified-build RenderStage observer: ")+state+
        "; entries="+std::to_string(renderStageCalls.load(std::memory_order_relaxed))+
        "; callbacksWithEgl="+std::to_string(renderStageWithEgl.load(std::memory_order_relaxed))+
        "; GLES draws inside="+std::to_string(renderStageDraws.load(std::memory_order_relaxed))+
        "; phase semantics NOT verified";
}

WorldThreadCorrelation worldThreadCorrelation;
thread_local unsigned renderLevelDepth=0;
enum class LevelHookState { Pending, Installed, Failed, Unsupported };
LevelHookState levelHookState=LevelHookState::Pending;
void renderLevelObserver(void* renderer,void* screen,void* frameInfo){
    ++renderLevelDepth;
    struct Guard{~Guard(){--renderLevelDepth;}} guard;
    renderLevelCalls.fetch_add(1,std::memory_order_relaxed);
    worldThreadCorrelation.onLevelEntry(eglGetCurrentContext()!=EGL_NO_CONTEXT);
    // Exact 1.26.66.1 prototype derived from the supplied Immersive Storms
    // source. Forward once, preserving vanilla and its original arguments.
    if(auto original=renderLevelOriginal.load(std::memory_order_acquire)){
        original(renderer,screen,frameInfo);
        if(captureRequested()&&renderLevelDepth==1&&!clientWorldAuthority.load(std::memory_order_acquire)){
            std::uintptr_t playerRenderer=0,dimension=0,region=0;
            if(screen&&nativecamera::readSelf(reinterpret_cast<std::uintptr_t>(renderer),0x430,&playerRenderer,sizeof(playerRenderer))&&
               nativecamera::readSelf(playerRenderer,0x968,&dimension,sizeof(dimension))&&dimension){
                std::lock_guard lock(worldIdentityMu);
                if(!clientWorldAuthority.load(std::memory_order_relaxed)){
                    currentDimension.store(dimension,std::memory_order_release);
                    nativematerial::registry.worldChanged(reinterpret_cast<std::uintptr_t>(renderer),dimension);
                    if(nativecamera::readSelf(playerRenderer,0x958,&region,sizeof(region))&&region){
                        currentRegion.store(region,std::memory_order_release);serviceMaterialQueries(region);
                    }else currentRegion.store(0,std::memory_order_release);
                }
            }
            // A transient invalid RenderLevel argument is not proof of a
            // world transition. The client callback owns unload/reset.
        }
        if(captureRequested()&&renderLevelDepth==1){
            camera::Vec eye{};
            ++cameraAttempts;
            if(!screen){++cameraNoScreen;cameraMailbox.clear();}
            else if(nativecamera::readRendererEye(renderer,eye)){cameraMailbox.publish(eye);++cameraSamples;}
            else{++cameraReadFailures;cameraMailbox.clear();}
        }else if(renderLevelDepth==1)cameraMailbox.clear();
    }
}
std::string renderLevelReport(){
    std::lock_guard lock(installMu);
    const char* label=levelHookState==LevelHookState::Installed?"installed":
        levelHookState==LevelHookState::Failed?"failed":
        levelHookState==LevelHookState::Unsupported?"unsupported":"pending";
    return std::string("Verified-build RenderLevel observer: ")+label+
        "; entries="+std::to_string(renderLevelCalls.load(std::memory_order_relaxed))+
        "; GLES draws inside="+std::to_string(renderLevelDraws.load(std::memory_order_relaxed))+
        "; NO opaque/deferred phase verified";
}

std::atomic<unsigned> foreignDraws{0},outerDraws{0};
struct HookTarget { void* address; std::string owner; };
std::vector<HookTarget> installedTargets;
struct EntryCoverage {
    char const* name;
    std::string state[2]{"not attempted","not attempted"};
    std::atomic<unsigned> calls[2]{};
    std::atomic<unsigned> accepted[2]{};
    bool available[2]{},covered[2]{};
};
// Single inventory for the hook slots and diagnostic report.
// Installation takes the actual slot by reference: a missing entry is a
// compile-time error, never a fatal name lookup at mod enable.
#define OPTLEVI_GLES_COVERAGE(X) \
    X(DrawElements, "glDrawElements") \
    X(DrawArrays, "glDrawArrays") \
    X(DrawElementsInstanced, "glDrawElementsInstanced") \
    X(DrawArraysInstanced, "glDrawArraysInstanced") \
    X(BindFramebuffer, "glBindFramebuffer") \
    X(DrawRangeElements, "glDrawRangeElements") \
    X(Clear, "glClear") \
    X(ClearBufferFv, "glClearBufferfv") \
    X(ClearBufferFi, "glClearBufferfi") \
    X(Blit, "glBlitFramebuffer") \
    X(DrawElementsBaseVertex, "glDrawElementsBaseVertex") \
    X(DrawElementsInstancedBaseVertex, "glDrawElementsInstancedBaseVertex") \
    X(DrawElementsBaseVertexOES, "glDrawElementsBaseVertexOES") \
    X(DrawElementsInstancedBaseVertexOES, "glDrawElementsInstancedBaseVertexOES") \
    X(DrawElementsBaseVertexEXT, "glDrawElementsBaseVertexEXT") \
    X(DrawElementsInstancedBaseVertexEXT, "glDrawElementsInstancedBaseVertexEXT") \
    X(BufferData, "glBufferData") \
    X(BufferSubData, "glBufferSubData") \
    X(DeleteBuffers, "glDeleteBuffers") \
    X(CopyBufferSubData, "glCopyBufferSubData") \
    X(MapBufferRange, "glMapBufferRange") \
    X(BindBuffer, "glBindBuffer") \
    X(BindBufferBase, "glBindBufferBase") \
    X(BindBufferRange, "glBindBufferRange") \
    X(MapBufferOES, "glMapBufferOES") \
    X(BufferStorageEXT, "glBufferStorageEXT")
#define OPTLEVI_DEFINE_COVERAGE(name, api) EntryCoverage coverage##name{api};
OPTLEVI_GLES_COVERAGE(OPTLEVI_DEFINE_COVERAGE)
#undef OPTLEVI_DEFINE_COVERAGE
#define OPTLEVI_COVERAGE_SLOT(name, api) &coverage##name,
EntryCoverage* const coverageEntries[]={OPTLEVI_GLES_COVERAGE(OPTLEVI_COVERAGE_SLOT)};
#undef OPTLEVI_COVERAGE_SLOT
#undef OPTLEVI_GLES_COVERAGE
std::string coverageReport(){
    std::lock_guard lock(installMu);
    std::string out="\nGLES entry coverage (capture-active outer calls; accepted context, not verified world phase):";
    for(auto const* e:coverageEntries){
        out+="\n "+std::string(e->name);
        for(unsigned i=0;i<2;++i){
            out+=std::string(i?" EGL=":" export=")+e->state[i]+
                " hits="+std::to_string(e->calls[i].load(std::memory_order_relaxed))+
                " accepted="+std::to_string(e->accepted[i].load(std::memory_order_relaxed));
        }
    }
    return out;
}
void* glesLibrary=nullptr;
struct DeferredSampler { GLuint program; GLint location; unsigned index; };
struct Frame {
    EGLContext context=EGL_NO_CONTEXT;
    EGLSurface surface=EGL_NO_SURFACE;
    bool inPresent=false;
    bool diagnosticCapture=true; // Detailed mesh diagnostics only on report frames.
    bool terrainCandidate=false;
    nativecamera::FrameMatch cameraMatch,clientCameraMatch;
    bool cameraPublished=false;
    unsigned cameraAttempts=0;
    bool worldClearSeen=false,depthBoundaryAttempted=false;
    GLuint worldClearFbo=0,worldClearProgram=0;
    GLuint terrainFramebuffer=0;
    int terrainWidth=0,terrainHeight=0;
    std::vector<GLuint> terrainPrograms;
    std::vector<std::pair<GLuint,materialcontract::Family>> nativeMeshPrograms;
    unsigned meshRecognitionAttempts=0;
    std::array<unsigned,static_cast<unsigned>(materialcontract::Family::Count)> meshAttemptsByFamily{};
    std::chrono::steady_clock::duration meshRecognitionWork{};
    std::array<bool,static_cast<unsigned>(materialcontract::Family::Count)> meshRecognized{};
    std::array<unsigned,static_cast<unsigned>(materialcontract::Family::Count)> materialFamilies{};
    std::string terrainEffectReport,programSignatures,drawEvidence;
    std::array<GLuint,128> seen{};
    unsigned seenCount=0,markerCount=0,captureCount=0,terrainCount=0;
    std::string details;
    HookTrace trace;
    GeometrySurvey geometrySurvey;
    // Saved across frames until EGL context/surface replacement.
    std::string firstTerrainLayout;
    std::string firstMeshSample;
    std::string transformEvidence;
    unsigned transformSamples=0;
    bool meshSampleAttempted=false;
    std::vector<DeferredSampler> deferredSamplers;
};
thread_local Frame frame;
thread_local unsigned drawNesting=0;
thread_local unsigned buildProbeFrames=0;
thread_local std::string latestBuildEvidence;
thread_local bool exactBedrockBuild=false;
thread_local std::chrono::steady_clock::time_point nextFullObservation{};

void note(std::string const& message){
    if(frame.details.size()+message.size()<3500){
        frame.details+=message;
        frame.details+='\n';
    }
}
int indexOf(std::string_view name,std::string_view prefix,unsigned max){
    if(!name.starts_with(prefix))return -1;
    auto suffix=name.substr(prefix.size());
    unsigned index=0;
    auto parsed=std::from_chars(suffix.data(),suffix.data()+suffix.size(),index);
    if(parsed.ec!=std::errc{}||parsed.ptr!=suffix.data()+suffix.size()||index>=max)return -1;
    return int(index);
}
char const* formatName(GLint format){
    switch(format){
    case GL_RGBA8:return "RGBA8";
    case GL_RGB8:return "RGB8";
    case GL_R8:return "R8";
    case GL_RG8:return "RG8";
    case GL_RGB10_A2:return "RGB10_A2";
    case GL_R11F_G11F_B10F:return "R11F_G11F_B10F";
    case 0x805B:return "RGBA16";
    case GL_RGB16F:return "RGB16F";
    case GL_RGBA16F:return "RGBA16F";
    case GL_R16F:return "R16F";
    case GL_RG16F:return "RG16F";
    case GL_RGBA32F:return "RGBA32F";
    default:return nullptr;
    }
}
struct Resource {
    enum class Kind { SceneDepth,SceneColor,ShadowDepth,ShadowColor };
    Kind kind;
    unsigned index;
    GLint location;
    std::string name;
};
struct ObservedDraw {
    GLenum mode=0;
    GLsizei count=0,instances=1;
    bool indexed=false;
    GLenum indexType=0;
    std::uintptr_t indexOffset=0;
    GLint first=0;
    GLint baseVertex=0;
    unsigned variant=0; // 0 ordinary, 1 range, 2 base vertex, 3 instanced base vertex
};
// Describe the first observed draw for a linked program. This is not a
// semantic classification: it records only actual GLES state, with bounded
// logging and no mapping, replay or framebuffer writes.
void describeDraw(GLuint program,ObservedDraw const& call,bool terrainCandidate){
    if(frame.drawEvidence.size()>6500)return;
    GLint vao=0,ebo=0,fbo=0,samples=0,viewport[4]{},draw0=0;
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING,&vao);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING,&ebo);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&fbo);
    glGetIntegerv(GL_SAMPLES,&samples);
    glGetIntegerv(GL_VIEWPORT,viewport);
    glGetIntegerv(GL_DRAW_BUFFER0,&draw0);
    GLboolean depthWrite=GL_FALSE;glGetBooleanv(GL_DEPTH_WRITEMASK,&depthWrite);
    std::string out="\nDraw program="+std::to_string(program)+
        (terrainCandidate?" terrain-candidate":" unclassified")+
        " mode="+std::to_string(call.mode)+" count="+std::to_string(call.count)+
        " instances="+std::to_string(call.instances)+
        " VAO="+std::to_string(vao)+" EBO="+std::to_string(ebo);
    if(call.indexed){
        out+=" indexType="+std::to_string(call.indexType);
        out+=ebo?" indexOffset="+std::to_string(call.indexOffset):" client-indices/unbound";
    }else out+=" first="+std::to_string(call.first);
    if(call.variant>=2)out+=" baseVertex="+std::to_string(call.baseVertex);
    out+=" variant="+std::to_string(call.variant);
    out+=" FBO="+std::to_string(fbo)+" viewport="+std::to_string(viewport[0])+","+
        std::to_string(viewport[1])+","+std::to_string(viewport[2])+","+std::to_string(viewport[3])+
        " samples="+std::to_string(samples)+" draw0="+std::to_string(draw0)+
        " depthTest="+std::to_string(glIsEnabled(GL_DEPTH_TEST))+
        " depthWrite="+std::to_string(depthWrite)+
        " blend="+std::to_string(glIsEnabled(GL_BLEND));
    // GLES 3.0 exposes attachment types, component bits and texture level.
    // A viewport is not an attachment extent. Do not invent dimensions or
    // use GLES 3.1 glGetTexLevelParameteriv on a GLES 3.0 driver.
    if(glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER)==GL_FRAMEBUFFER_COMPLETE){
        auto attachment=[&](char const* label,GLenum slot,GLenum bits){
            GLint type=0;
            glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,slot,
                GL_FRAMEBUFFER_ATTACHMENT_OBJECT_TYPE,&type);
            out+=" "+std::string(label)+"Type="+std::to_string(type);
            if(type==GL_NONE)return;
            GLint size=0,component=0;
            glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,slot,bits,&size);
            out+=" bits="+std::to_string(size);
            if(slot!=GL_STENCIL_ATTACHMENT&&slot!=GL_STENCIL){
                glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,slot,
                    GL_FRAMEBUFFER_ATTACHMENT_COMPONENT_TYPE,&component);
                out+=" component="+std::to_string(component);
            }
            if(fbo){
                GLint object=0;
                glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,slot,
                    GL_FRAMEBUFFER_ATTACHMENT_OBJECT_NAME,&object);
                out+=" object="+std::to_string(object);
                if(type==GL_TEXTURE){
                    GLint level=0;
                    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER,slot,
                        GL_FRAMEBUFFER_ATTACHMENT_TEXTURE_LEVEL,&level);
                    out+=" level="+std::to_string(level);
                }
            }
        };
        if(draw0!=GL_NONE)attachment("color",GLenum(draw0),GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE);
        attachment("depth",fbo?GL_DEPTH_ATTACHMENT:GL_DEPTH,GL_FRAMEBUFFER_ATTACHMENT_DEPTH_SIZE);
        attachment("stencil",fbo?GL_STENCIL_ATTACHMENT:GL_STENCIL,GL_FRAMEBUFFER_ATTACHMENT_STENCIL_SIZE);
    }else out+=" incomplete-FBO";
    GLint count=0;glGetProgramiv(program,GL_ACTIVE_ATTRIBUTES,&count);
    for(GLint i=0;i<count&&i<16&&out.size()<3000;++i){
        GLchar name[128]{};GLsizei len=0;GLint arraySize=0;GLenum shaderType=0;
        glGetActiveAttrib(program,GLuint(i),sizeof(name),&len,&arraySize,&shaderType,name);
        if(len<=0)continue;
        GLint location=glGetAttribLocation(program,name);if(location<0)continue;
        GLint enabled=0,size=0,type=0,normalized=0,stride=0,vbo=0,divisor=0,integer=0;
        void* offset=nullptr;
        glGetVertexAttribiv(GLuint(location),GL_VERTEX_ATTRIB_ARRAY_ENABLED,&enabled);
        glGetVertexAttribiv(GLuint(location),GL_VERTEX_ATTRIB_ARRAY_SIZE,&size);
        glGetVertexAttribiv(GLuint(location),GL_VERTEX_ATTRIB_ARRAY_TYPE,&type);
        glGetVertexAttribiv(GLuint(location),GL_VERTEX_ATTRIB_ARRAY_NORMALIZED,&normalized);
        glGetVertexAttribiv(GLuint(location),GL_VERTEX_ATTRIB_ARRAY_STRIDE,&stride);
        glGetVertexAttribiv(GLuint(location),GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING,&vbo);
        glGetVertexAttribiv(GLuint(location),GL_VERTEX_ATTRIB_ARRAY_DIVISOR,&divisor);
        glGetVertexAttribiv(GLuint(location),GL_VERTEX_ATTRIB_ARRAY_INTEGER,&integer);
        glGetVertexAttribPointerv(GLuint(location),GL_VERTEX_ATTRIB_ARRAY_POINTER,&offset);
        out+="\n  "+std::string(name,size_t(len))+" loc="+std::to_string(location)+
            " shaderType="+std::to_string(shaderType)+" array="+std::to_string(arraySize)+
            " enabled="+std::to_string(enabled)+" components="+std::to_string(size)+
            " storageType="+std::to_string(type)+" normalized="+std::to_string(normalized)+
            " integer="+std::to_string(integer)+" stride="+std::to_string(stride)+
            " VBO="+std::to_string(vbo)+" divisor="+std::to_string(divisor);
        if(vbo)out+=" offset="+std::to_string(reinterpret_cast<std::uintptr_t>(offset));
    }
    if(frame.drawEvidence.size()+out.size()<=9000)frame.drawEvidence+=out;
}
// Read a small, bounded buffer-object range through a temporary staging
// buffer. Never map the game's live VBO/EBO, dereference client addresses,
// or retain a buffer name for replay. Called once per accepted EGL context.
bool sampleBuffer(GLuint source,std::uint64_t offset,std::size_t length,unsigned char* output){
    // A diagnostic triangle must never force a GPU pipeline flush. Use
    // the same bounded CPU upload mirror as the production terrain path.
    if(!source||!length||length>64||offset>std::numeric_limits<std::size_t>::max())return false;
    std::vector<unsigned char> bytes;
    if(!buffermirror::mirror.read(reinterpret_cast<std::uintptr_t>(eglGetCurrentContext()),
        source,static_cast<std::size_t>(offset),length,bytes))return false;
    std::copy_n(bytes.data(),length,output);return true;
}
void sampleNativeTerrain(GLuint program,ObservedDraw const& call){
    if(frame.meshSampleAttempted||!call.indexed||call.mode!=GL_TRIANGLES||
       call.count<3||call.instances!=1)return;
    GLint ebo=0;glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING,&ebo);
    unsigned indexBytes=call.indexType==GL_UNSIGNED_BYTE?1:call.indexType==GL_UNSIGNED_SHORT?2:
        call.indexType==GL_UNSIGNED_INT?4:0;
    if(!ebo||!indexBytes)return;
    struct Attr { char const* name; GLint location,buffer,size,type,stride,normalized,divisor,integer;std::uintptr_t offset; };
    std::array<Attr,4> attrs{{{"a_position"},{"a_color0"},{"a_texcoord0"},{"a_texcoord1"}}};
    for(auto& a:attrs){
        a.location=glGetAttribLocation(program,a.name);if(a.location<0)return;
        auto i=GLuint(a.location);GLint enabled=0;void* pointer=nullptr;
        glGetVertexAttribiv(i,GL_VERTEX_ATTRIB_ARRAY_ENABLED,&enabled);
        glGetVertexAttribiv(i,GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING,&a.buffer);
        glGetVertexAttribiv(i,GL_VERTEX_ATTRIB_ARRAY_SIZE,&a.size);
        glGetVertexAttribiv(i,GL_VERTEX_ATTRIB_ARRAY_TYPE,&a.type);
        glGetVertexAttribiv(i,GL_VERTEX_ATTRIB_ARRAY_STRIDE,&a.stride);
        glGetVertexAttribiv(i,GL_VERTEX_ATTRIB_ARRAY_NORMALIZED,&a.normalized);
        glGetVertexAttribiv(i,GL_VERTEX_ATTRIB_ARRAY_DIVISOR,&a.divisor);
        glGetVertexAttribiv(i,GL_VERTEX_ATTRIB_ARRAY_INTEGER,&a.integer);
        glGetVertexAttribPointerv(i,GL_VERTEX_ATTRIB_ARRAY_POINTER,&pointer);
        a.offset=reinterpret_cast<std::uintptr_t>(pointer);
        if(!enabled||!a.buffer||a.divisor||a.integer||a.stride<=0)return;
    }
    // Only the exact reflected storage types reported by the device.
    // No fixed offsets, stride, VAO number or VBO identity.
    if(attrs[0].type!=GL_HALF_FLOAT||attrs[0].size!=4||attrs[0].normalized||
       attrs[1].type!=GL_UNSIGNED_BYTE||attrs[1].size!=4||!attrs[1].normalized)return;
    for(unsigned i=2;i<4;++i)if(attrs[i].type!=GL_UNSIGNED_SHORT||attrs[i].size!=2||!attrs[i].normalized)return;
    frame.meshSampleAttempted=true;
    unsigned char indices[12]{};
    if(!sampleBuffer(GLuint(ebo),call.indexOffset,3*indexBytes,indices)){
        frame.firstMeshSample="Native mesh sample: CPU mirror unavailable; no GPU wait";return;
    }
    std::string info="Native mesh sample: first indexed triangle (raw attribute semantics, not mapped Java geometry)";
    for(unsigned i=0;i<3;++i){
        auto p=indices+i*indexBytes;
        std::uint32_t index=indexBytes==1?*p:indexBytes==2?meshsample::u16(p):meshsample::u32(p);
        auto vertex=std::int64_t(index)+call.baseVertex;
        info+="\n index="+std::to_string(index)+" effective="+std::to_string(vertex);
        for(unsigned j=0;j<attrs.size();++j){
            auto const& a=attrs[j];
            std::uint64_t start=0,bytes=j==0?8:4;
            unsigned char data[8]{};
            if(!meshsample::attributeRange(a.offset,a.stride,vertex,bytes,
                   std::uint64_t(std::numeric_limits<GLintptr>::max()),start)||
               !sampleBuffer(GLuint(a.buffer),start,bytes,data)){
                frame.firstMeshSample=info+"\n Attribute CPU mirror unavailable: "+a.name;return;
            }
            info+=" "+std::string(a.name)+"=(";
            for(unsigned k=0;k<unsigned(a.size);++k){
                if(k)info+=",";
                float v=j==0?meshsample::half(meshsample::u16(data+k*2)):
                    j==1?float(data[k])/255.0f:float(meshsample::u16(data+k*2))/65535.0f;
                info+=std::to_string(v);
            }
            info+=")";
        }
    }
    frame.firstMeshSample=std::move(info);
}
// Bounded typed samples of actual native transforms. These are evidence,
// not published Java world state. Multiple draws can reveal chunk origins.
void sampleTerrainTransforms(GLuint program){
    if(frame.transformSamples>=3)return;
    GLint model=glGetUniformLocation(program,"u_model[0]");
    if(model<0)model=glGetUniformLocation(program,"u_model");
    GLint view=glGetUniformLocation(program,"u_view");
    GLint proj=glGetUniformLocation(program,"u_proj");
    if(view<0||proj<0)return;
    GLint count=0;glGetProgramiv(program,GL_ACTIVE_UNIFORMS,&count);
    if(count<0||count>512)return;
    std::string info="\nNative terrain transform sample "+std::to_string(frame.transformSamples+1)+
        " program="+std::to_string(program)+" (native coordinates, unverified Java semantics)";
    for(GLint i=0;i<count;++i){
        GLchar raw[128]{};GLsizei len=0;GLint size=0;GLenum type=0;
        glGetActiveUniform(program,GLuint(i),sizeof(raw),&len,&size,&type,raw);
        if(len<=0||size<1)continue;
        std::string_view name(raw,size_t(len));
        bool modelElement=name=="u_model"||name=="u_model[0]";
        if(size!=1&&!modelElement)continue;
        unsigned n=0;
        // GLES reports the first array element as u_model[0]. Read that
        // element only, with its actual reflected matrix shape.
        if(modelElement){
            if(type==GL_FLOAT_MAT4)n=16;
            else if(type==GL_FLOAT_MAT4x3||type==GL_FLOAT_MAT3x4)n=12;
            else if(type==GL_FLOAT_MAT3)n=9;
        }
        else if((name=="u_view"||name=="u_proj"||name=="u_viewProj")&&type==GL_FLOAT_MAT4)n=16;
        else if((name=="MeshContext"||name=="ViewPositionAndTime"||name=="LightWorldSpaceDirection"||
            name=="GameTimeOfDay")&&type==GL_FLOAT_VEC4)n=4;
        else if(name=="LightWorldSpaceDirection"&&type==GL_FLOAT_VEC3)n=3;
        else if(name=="GameTimeOfDay"&&type==GL_FLOAT)n=1;
        if(!n)continue;
        GLint loc=glGetUniformLocation(program,raw);if(loc<0)continue;
        std::array<float,16> val{};glGetUniformfv(program,loc,val.data());
        info+="\n  "+std::string(name);
        if(modelElement)info+=" (type="+std::to_string(type)+", arraySize="+std::to_string(size)+")";
        info+=":";
        for(unsigned k=0;k<n;++k)info+=" "+std::to_string(val[k]);
    }
    if(model<0)info+="\n  u_model unavailable";
    if(frame.transformEvidence.size()+info.size()<=3400)frame.transformEvidence+=info;
    ++frame.transformSamples;
}
// Reflect the native model/view/projection, then correlate them with
// camera data copied on the RenderLevel thread. Only a coherent sample
// confirmed by two distinct subchunks is published to the Java runtime.
void captureNativeJavaCamera(GLuint program){
    if(frame.cameraPublished||frame.cameraAttempts>=32||
       nativeDrawObserver.load(std::memory_order_acquire))return;
    ++frame.cameraAttempts;
    auto sample=cameraMailbox.latest();
    auto clientSample=clientCameraMailbox.latest();
    if(!sample&&!clientSample)return;
    camera::Matrix model{},view{},projection{};
    bool hasModel=false,hasView=false,hasProjection=false;
    GLint count=0;glGetProgramiv(program,GL_ACTIVE_UNIFORMS,&count);
    if(count<0||count>512)return;
    for(GLint i=0;i<count;++i){
        GLchar name[128]{};GLsizei len=0;GLint size=0;GLenum type=0;
        glGetActiveUniform(program,GLuint(i),sizeof(name),&len,&size,&type,name);
        std::string_view n(name);
        if(type!=GL_FLOAT_MAT4||(size!=1&&!materialcontract::modelElement(n,size)))continue;
        camera::Matrix* target=nullptr;bool* flag=nullptr;
        if(n=="u_model[0]"||n=="u_model"){target=&model;flag=&hasModel;}
        else if(n=="u_view"){target=&view;flag=&hasView;}
        else if(n=="u_proj"){target=&projection;flag=&hasProjection;}
        if(!target)continue;
        auto loc=glGetUniformLocation(program,name);
        if(loc>=0){glGetUniformfv(program,loc,target->data());*flag=true;}
    }
    if(!hasModel||!hasView||!hasProjection)return;
    camera::FrameCamera rendererVerified{},clientVerified{},verified{};
    // Independently correlate both native sources. A fresh-but-incorrect
    // RenderLevel sample must not mask a valid ClientInstance camera.
    const bool rendererMatch=sample&&frame.cameraMatch.observe(*sample,model,view,projection,rendererVerified);
    const bool clientMatch=clientSample&&frame.clientCameraMatch.observe(*clientSample,model,view,projection,clientVerified);
    if(!rendererMatch&&!clientMatch)return;
    if(rendererMatch&&clientMatch){
        for(unsigned i=0;i<3;++i)if(std::abs(rendererVerified.eye[i]-clientVerified.eye[i])>0.125){
            ++cameraConflicts;frame.cameraMatch.reset();frame.clientCameraMatch.reset();return;
        }
    }
    const bool useClient=clientMatch&&(!rendererMatch||clientSample->time>sample->time);
    verified=useClient?clientVerified:rendererVerified;
    if(useClient)++clientCameraMatches;else ++rendererCameraMatches;
    std::string error;
    if(publishJavaCamera(verified.eye,verified.view,verified.projection,error)){
        frame.cameraPublished=true;frame.captureCount+=7;
        note("Native absolute camera linked to current GLES terrain matrices (two subchunk origins)");
        const auto dimension=currentDimension.load(std::memory_order_acquire);
        auto env=environmentMailbox.latest(dimension);
        if(env){
            std::vector<WorldUniform> values;
            auto real=[&](char const* name,float value){
                WorldUniform u;u.name=name;u.glType=GL_FLOAT;u.floats[0]=value;values.push_back(u);
            };
            auto integer=[&](char const* name,int value){
                WorldUniform u;u.name=name;u.glType=GL_INT;u.ints[0]=value;values.push_back(u);
            };
            real("sunAngle",env->sunAngle);real("rainStrength",env->rain);real("thunderStrength",env->thunder);
            integer("worldTime",env->ticks);integer("worldDay",env->day);integer("moonPhase",env->moon);
            if(publishWorldUniforms(values,error))frame.captureCount+=unsigned(values.size());
            else note("Native time/weather handoff: "+error);
        }
        if(auto player=playerMailbox.latest(dimension)){
            std::vector<WorldUniform> values;
            auto absent=[&](char const* name){
                WorldUniform u;u.name=name;u.glType=GL_FLOAT;u.floats[0]=0;values.push_back(u);
            };
            if(player->observed){
                if(auto strength=nativeplayer::blindnessStrength(*player)){absent("blindness");values.back().floats[0]=*strength;}
                if(!player->nightVision&&!player->conduit)absent("nightVision");
                else if(player->fullNightVision){absent("nightVision");values.back().floats[0]=1.0f;}
                if(!player->darkness){absent("darknessFactor");absent("darknessLightFactor");}
            }
            auto held=[&](char const* name,std::optional<int> light){
                if(!light)return;
                WorldUniform u;u.name=name;u.glType=GL_INT;u.ints[0]=*light;
                values.push_back(u);
            };
            held("heldBlockLightValue",player->heldBlockLight);
            held("heldBlockLightValue2",player->offhandBlockLight);
            if(player->hurtTicks){
                WorldUniform u;u.name="is_hurt";u.glType=GL_BOOL;u.ints[0]=*player->hurtTicks>0;
                values.push_back(u);
            }
            if(!values.empty()&&publishWorldUniforms(values,error))frame.captureCount+=unsigned(values.size());
            if(eyeinputs::matches(player->eye,nativematerial::registry.activeGeneration(),verified.eye)&&
               publishNativeEyeInputs(player->eye,verified.eye,error))++frame.captureCount;
        }
        auto biome=biomeMailbox.latest(dimension);
        if(biome&&!biome->biome.empty()&&publishNativeBiome(biome->biome,error)){
            ++frame.captureCount;note("Native biome: "+biome->biome);
        }
    }else note("Native camera handoff: "+error);
}
void captureBeforeDraw(ObservedDraw const& call,GLint program){
    if(frame.inPresent||frame.context==EGL_NO_CONTEXT||!captureRequested())return;
    if(program<=0||frame.seenCount>=frame.seen.size())return;
    auto end=frame.seen.begin()+frame.seenCount;
    if(std::find(frame.seen.begin(),end,GLuint(program))!=end){
        if(frame.diagnosticCapture&&frame.transformSamples<3&&
           std::find(frame.terrainPrograms.begin(),frame.terrainPrograms.end(),GLuint(program))!=frame.terrainPrograms.end())
            sampleTerrainTransforms(GLuint(program));
        return;
    }
    frame.seen[frame.seenCount++]=GLuint(program);

    GLint count=0;
    glGetProgramiv(GLuint(program),GL_ACTIVE_UNIFORMS,&count);
    if(count<0||count>512)return;
    std::vector<Resource> resources;
    std::vector<UniformMapping> uniforms;
    materialcontract::Reflection nativeReflection;
    GLint nativeSkyColor=-1,nativeFogColor=-1;
    GLint viewProjection=-1,viewPosition=-1,view=-1,projection=-1,atlas=-1,lightmap=-1,mesh=-1;
    bool terrainAtlas=false;
    std::string signature;
    GLint deferredMarker=-1;
    for(GLint i=0;i<count;++i){
        GLchar raw[256]{};
        GLsizei length=0;GLint size=0;GLenum type=0;
        glGetActiveUniform(GLuint(program),GLuint(i),sizeof(raw),&length,&size,&type,raw);
        if(length<=0||size<=0)continue;
        std::string name(raw,size_t(length));
        nativeReflection.uniforms.push_back(name);
        if(size!=1)continue;
        if(signature.size()<280){if(!signature.empty())signature+=", ";signature+=name;}
        if(name=="u_viewProj"&&type==GL_FLOAT_MAT4)viewProjection=glGetUniformLocation(GLuint(program),raw);
        if(name=="ViewPositionAndTime"&&type==GL_FLOAT_VEC4)viewPosition=glGetUniformLocation(GLuint(program),raw);
        if(name=="u_view"&&type==GL_FLOAT_MAT4)view=glGetUniformLocation(GLuint(program),raw);
        if(name=="u_proj"&&type==GL_FLOAT_MAT4)projection=glGetUniformLocation(GLuint(program),raw);
        if(name=="s_MatTexture"&&type==GL_SAMPLER_2D)atlas=glGetUniformLocation(GLuint(program),raw);
        if(name=="s_LightMapTexture"&&type==GL_SAMPLER_2D)lightmap=glGetUniformLocation(GLuint(program),raw);
        if(name=="MeshContext")mesh=glGetUniformLocation(GLuint(program),raw);
        if(name=="SkyColor"&&type==GL_FLOAT_VEC4)nativeSkyColor=glGetUniformLocation(GLuint(program),raw);
        if(name=="FogColor"&&type==GL_FLOAT_VEC4)nativeFogColor=glGetUniformLocation(GLuint(program),raw);
        terrainAtlas=atlas>=0;
        if(name=="OptLeviDeferred"&&type==GL_INT_VEC2){deferredMarker=glGetUniformLocation(GLuint(program),raw);continue;}
        int deferredIndex=indexOf(name,"s_OptLeviDeferred",16);
        if(deferredIndex>=0&&type==GL_SAMPLER_2D){
            auto loc=glGetUniformLocation(GLuint(program),raw);
            if(loc>=0&&frame.deferredSamplers.size()<256)
                frame.deferredSamplers.push_back({GLuint(program),loc,unsigned(deferredIndex)});
            continue;
        }
        constexpr std::string_view prefix="OptLeviWorld_";
        if(name.starts_with(prefix)&&name.size()>prefix.size()){
            uniforms.push_back({name,name.substr(prefix.size()),type});continue;
        }
        auto add=[&](std::string_view key,unsigned max,Resource::Kind kind,GLenum wanted){
            int index=indexOf(name,key,max);
            if(index<0)return false;
            GLint location=glGetUniformLocation(GLuint(program),name.c_str());
            if(location>=0&&type==wanted)
                resources.push_back({kind,unsigned(index),location,name});
            else note("Wrong marker type: "+name);
            return true;
        };
        if(add("OptLeviDepth",3,Resource::Kind::SceneDepth,GL_INT_VEC3))continue;
        if(add("OptLeviColor",16,Resource::Kind::SceneColor,GL_INT_VEC4))continue;
        if(add("OptLeviShadowDepth",2,Resource::Kind::ShadowDepth,GL_INT_VEC3))continue;
        add("OptLeviShadowColor",2,Resource::Kind::ShadowColor,GL_INT_VEC4);
    }
    // Actual user-device signature: separate u_view/u_proj, atlas,
    // lightmap, MeshContext and both UV attributes. Do not match actors
    // or UI merely because they use s_MatTexture.
    GLint attributeCount=0;
    glGetProgramiv(GLuint(program),GL_ACTIVE_ATTRIBUTES,&attributeCount);
    if(attributeCount>=0&&attributeCount<=64){
        for(GLint i=0;i<attributeCount;++i){
            GLchar raw[128]{};GLsizei len=0;GLint size=0;GLenum type=0;
            glGetActiveAttrib(GLuint(program),GLuint(i),sizeof(raw),&len,&size,&type,raw);
            if(len>0&&size==1)nativeReflection.attributes.emplace_back(raw,size_t(len));
        }
    }
    const auto family=materialcontract::classify(nativeReflection);
    ++frame.materialFamilies[static_cast<unsigned>(family)];
    if(family!=materialcontract::Family::Unknown)frame.nativeMeshPrograms.emplace_back(GLuint(program),family);
    const bool terrainCandidate=family==materialcontract::Family::Terrain;
    const bool splitTerrain=terrainCandidate&&terrainAtlas&&lightmap>=0&&mesh>=0&&view>=0&&projection>=0;
    // Directly observed sky/fog colors are valid RGB world inputs, not
    // synthetic texture values. Publish only from matching native families.
    auto publishColor=[&](GLint location,char const* javaName){
        if(location<0)return;
        WorldUniform u;u.name=javaName;u.glType=GL_FLOAT_VEC3;
        glGetUniformfv(GLuint(program),location,u.floats.data());
        if(std::all_of(u.floats.begin(),u.floats.begin()+3,[](float x){return std::isfinite(x)&&x>=0&&x<=1.0f;})){
            std::string error;if(publishWorldUniforms({u},error))++frame.captureCount;
        }
    };
    if(family==materialcontract::Family::Sky)publishColor(nativeSkyColor,"skyColor");
    if(terrainCandidate)publishColor(nativeFogColor,"fogColor");
    if(frame.diagnosticCapture)describeDraw(GLuint(program),call,terrainCandidate);
    if(splitTerrain&&frame.diagnosticCapture){
        sampleTerrainTransforms(GLuint(program));
        sampleNativeTerrain(GLuint(program),call);
        // Resolve sampler units from the linked program, never assume
        // texture unit numbers. Restore the native active texture.
        GLint active=GL_TEXTURE0,maxUnits=0;
        glGetIntegerv(GL_ACTIVE_TEXTURE,&active);
        glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS,&maxUnits);
        auto sampler=[&](char const* name,GLint location){
            GLint unit=-1,texture=0;
            glGetUniformiv(GLuint(program),location,&unit);
            if(unit>=0&&unit<maxUnits){
                glActiveTexture(GL_TEXTURE0+unit);
                glGetIntegerv(GL_TEXTURE_BINDING_2D,&texture);
                note(std::string("Native terrain ")+name+" unit="+std::to_string(unit)+
                    " texture="+std::to_string(texture));
            }
        };
        sampler("atlas",atlas);sampler("lightmap",lightmap);
        glActiveTexture(GLenum(active));
    }
    if(frame.diagnosticCapture&&frame.programSignatures.size()<1500){
        frame.programSignatures+="\nProgram "+std::to_string(program)+": "+signature;
    }
    // Record the real VAO layout of the first recognized terrain draw.
    // This is needed to build the future native mesh adapter without
    // hardcoding offsets for a different Minecraft build. It makes no draw.
    if(terrainCandidate&&frame.terrainPrograms.size()<128)
        frame.terrainPrograms.push_back(GLuint(program));
    if(frame.diagnosticCapture&&terrainCandidate&&frame.firstTerrainLayout.empty()){
        GLint count=0,vao=0,elementBuffer=0;
        glGetProgramiv(GLuint(program),GL_ACTIVE_ATTRIBUTES,&count);
        glGetIntegerv(GL_VERTEX_ARRAY_BINDING,&vao);
        glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING,&elementBuffer);
        std::string info="Unverified terrain candidate VAO="+std::to_string(vao)+
            " elementBuffer="+std::to_string(elementBuffer);
        for(GLint i=0;i<count&&i<12&&info.size()<1800;++i){
            GLchar raw[128]{};GLsizei size=0;GLint elements=0;GLenum type=0;
            glGetActiveAttrib(GLuint(program),GLuint(i),sizeof(raw),&size,&elements,&type,raw);
            if(size<=0)continue;
            GLint location=glGetAttribLocation(GLuint(program),raw);
            if(location<0)continue;
            GLint enabled=0,components=0,componentType=0,normalized=0,stride=0,
                  buffer=0,divisor=0,integer=0;
            void* pointer=nullptr;
            glGetVertexAttribiv(GLuint(location),GL_VERTEX_ATTRIB_ARRAY_ENABLED,&enabled);
            glGetVertexAttribiv(GLuint(location),GL_VERTEX_ATTRIB_ARRAY_SIZE,&components);
            glGetVertexAttribiv(GLuint(location),GL_VERTEX_ATTRIB_ARRAY_TYPE,&componentType);
            glGetVertexAttribiv(GLuint(location),GL_VERTEX_ATTRIB_ARRAY_NORMALIZED,&normalized);
            glGetVertexAttribiv(GLuint(location),GL_VERTEX_ATTRIB_ARRAY_STRIDE,&stride);
            glGetVertexAttribiv(GLuint(location),GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING,&buffer);
            glGetVertexAttribiv(GLuint(location),GL_VERTEX_ATTRIB_ARRAY_DIVISOR,&divisor);
            glGetVertexAttribiv(GLuint(location),GL_VERTEX_ATTRIB_ARRAY_INTEGER,&integer);
            glGetVertexAttribPointerv(GLuint(location),GL_VERTEX_ATTRIB_ARRAY_POINTER,&pointer);
            info+="\n  "+std::string(raw,size_t(size))+" at "+std::to_string(location)+
                  " enabled="+std::to_string(enabled)+
                  " comps="+std::to_string(components)+
                  " type="+std::to_string(componentType)+
                  " normalized="+std::to_string(normalized)+
                  " stride="+std::to_string(stride)+
                  " VBO="+std::to_string(buffer)+
                  " divisor="+std::to_string(divisor)+
                  " integer="+std::to_string(integer)+
                  // In a VBO this is an offset, never dereference a client pointer.
                  (buffer?" offset="+std::to_string(reinterpret_cast<std::uintptr_t>(pointer)):" client-array/unbound");
        }
        if(glGetError()==GL_NO_ERROR)frame.firstTerrainLayout=std::move(info);
    }
    // Recover only the projection component of the observed terrain draw.
    // A terrain draw is not a phase barrier, and native world coordinates
    // must not be passed off as Java cameraPosition or model-view values.
    if(terrainCandidate){
        if(frame.terrainCount==0){
            camera::Projection p;
            bool valid=false;
            if(splitTerrain){
                camera::Matrix direct{};
                glGetUniformfv(GLuint(program),projection,direct.data());
                valid=camera::directProjection(direct,p);
                note("Native split view/projection signature observed; projection validation="+std::to_string(valid));
                if(!valid){
                    std::string values="Native u_proj:";
                    for(float v:direct)values+=" "+std::to_string(v);
                    note(values);
                }
            }else{
                camera::Matrix vp{};
                std::array<float,4> eye{};
                glGetUniformfv(GLuint(program),viewProjection,vp.data());
                glGetUniformfv(GLuint(program),viewPosition,eye.data());
                valid=camera::recoverProjection(vp,eye,p);
            }
            if(valid){
                std::vector<WorldUniform> values(2);
                values[0].name="gbufferProjection";values[0].glType=GL_FLOAT_MAT4;values[0].floats=p.matrix;
                values[1].name="gbufferProjectionInverse";values[1].glType=GL_FLOAT_MAT4;values[1].floats=p.inverse;
                std::string error;
                if(publishWorldUniforms(values,error)){
                    frame.captureCount+=2;
                    ++frame.terrainCount;
                    note("Native terrain perspective captured (projection and inverse), near="+
                        std::to_string(p.nearClip)+" far="+std::to_string(p.farClip));
                }else note("Native camera capture: "+error);
            }else note("Native terrain signature observed; projection validation failed");
        }
    }
    if(resources.empty()&&uniforms.empty()&&deferredMarker<0)return;
    ++frame.markerCount;
    GLint framebuffer=0;glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&framebuffer);
    std::string error;
    if(!uniforms.empty()){
        if(captureProgramUniforms(GLuint(program),uniforms,error))frame.captureCount+=unsigned(uniforms.size());
        else note("World uniform capture: "+error);
    }
    for(auto const& resource:resources){
        GLint v[4]{};
        glGetUniformiv(GLuint(program),resource.location,v);
        bool ok=false;error.clear();
        // Depth: (width,height,actual GL internal format).
        // Color: (attachment index,width,height,actual GL internal format).
        // All metadata is supplied by the explicit native material contract.
        switch(resource.kind){
        case Resource::Kind::SceneDepth:
            ok=captureSceneDepth(DepthPhase(resource.index),unsigned(framebuffer),unsigned(v[2]),v[0],v[1],error);break;
        case Resource::Kind::ShadowDepth:
            ok=captureShadowDepth(resource.index,unsigned(framebuffer),unsigned(v[2]),v[0],v[1],error);break;
        case Resource::Kind::SceneColor:
        case Resource::Kind::ShadowColor:{
            auto* format=formatName(v[3]);
            if(!format||v[0]<0){error="Invalid marker color format/attachment";break;}
            if(resource.kind==Resource::Kind::SceneColor)
                ok=captureSceneColor(resource.index,unsigned(framebuffer),unsigned(v[0]),format,v[1],v[2],error);
            else ok=captureShadowColor(resource.index,unsigned(framebuffer),unsigned(v[0]),format,v[1],v[2],error);
            break;
        }
        }
        if(ok)++frame.captureCount;
        else note(resource.name+": "+error);
    }
    if(deferredMarker>=0){
        GLint dimensions[2]{};glGetUniformiv(GLuint(program),deferredMarker,dimensions);
        if(renderDeferred(dimensions[0],dimensions[1],error))note("Opaque deferred stage executed");
        else note("Opaque deferred stage: "+error);
    }
}

// Explicit native material samplers may borrow the deferred outputs during
// every translucent draw. Restore the game's texture and sampler bindings
// immediately afterward; a missing output never substitutes a fake image.
struct DeferredInputs {
    struct Saved { unsigned unit; GLint texture,sampler; };
    std::vector<Saved> saved;
    GLint active=GL_TEXTURE0;
    DeferredInputs(){
        if(drawNesting!=1||frame.inPresent||frame.deferredSamplers.empty()||
            !captureRequested()||frame.context!=eglGetCurrentContext()||
            frame.surface!=eglGetCurrentSurface(EGL_DRAW))return;
        GLint program=0,maxUnits=0;
        glGetIntegerv(GL_CURRENT_PROGRAM,&program);
        glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS,&maxUnits);
        struct Input { unsigned unit; GLuint texture; };
        std::vector<Input> inputs;
        for(auto const& binding:frame.deferredSamplers)if(binding.program==GLuint(program)){
            GLuint texture=deferredTexture(binding.index);
            GLint unit=-1;glGetUniformiv(GLuint(program),binding.location,&unit);
            if(!texture||unit<0||unit>=maxUnits){
                note("Deferred material input unavailable: "+std::to_string(binding.index));return;
            }
            if(std::any_of(inputs.begin(),inputs.end(),[&](auto const& i){return i.unit==unsigned(unit);})){
                note("Conflicting deferred sampler units");return;
            }
            inputs.push_back({unsigned(unit),texture});
        }
        if(inputs.empty())return;
        glGetIntegerv(GL_ACTIVE_TEXTURE,&active);
        for(auto const& input:inputs){
            glActiveTexture(GL_TEXTURE0+input.unit);
            Saved old{input.unit,0,0};
            glGetIntegerv(GL_TEXTURE_BINDING_2D,&old.texture);
            glGetIntegerv(GL_SAMPLER_BINDING,&old.sampler);
            saved.push_back(old);
            glBindSampler(input.unit,0);glBindTexture(GL_TEXTURE_2D,input.texture);
        }
        glActiveTexture(GLenum(active));
    }
    ~DeferredInputs(){
        for(auto const& old:saved){
            glActiveTexture(GL_TEXTURE0+old.unit);
            glBindTexture(GL_TEXTURE_2D,GLuint(old.texture));glBindSampler(old.unit,GLuint(old.sampler));
        }
        if(!saved.empty())glActiveTexture(GLenum(active));
    }
};
void noteTerrainDraw(GLuint program){
    if(!program||!captureRequested()||frame.inPresent)return;
    if(std::find(frame.terrainPrograms.begin(),frame.terrainPrograms.end(),program)==frame.terrainPrograms.end())return;
    GLboolean write=GL_FALSE;glGetBooleanv(GL_DEPTH_WRITEMASK,&write);
    if(!write||!glIsEnabled(GL_DEPTH_TEST)||glIsEnabled(GL_BLEND))return;
    GLint viewport[4]{},fbo=0;glGetIntegerv(GL_VIEWPORT,viewport);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&fbo);
    if(viewport[0]||viewport[1]||viewport[2]<=0||viewport[3]<=0)return;
    frame.terrainCandidate=true;frame.terrainFramebuffer=GLuint(fbo);
    frame.terrainWidth=viewport[2];frame.terrainHeight=viewport[3];
}
// A uniform-name match plus an FBO switch cannot establish phase ownership
// or prove that HUD/postprocessing has not already drawn. Observe only;
// a verified world adapter must explicitly call renderNativeTerrainPhase
// or renderJavaWorldScene. Never write to a guessed native framebuffer.
void describeTerrainCandidate(){
    if(!frame.terrainCandidate)return;
    GLint samples=0,draw=0;glGetIntegerv(GL_SAMPLES,&samples);
    glGetIntegerv(GL_DRAW_BUFFER0,&draw);
    frame.terrainEffectReport="Candidate FBO="+std::to_string(frame.terrainFramebuffer)+
        " viewport="+std::to_string(frame.terrainWidth)+"x"+std::to_string(frame.terrainHeight)+
        " samples="+std::to_string(samples)+" draw0="+std::to_string(draw)+
        " (observation only; no verified world phase)";
    frame.terrainCandidate=false;
}
template<class Fn,class... Args>
void draw(EntryCoverage& coverage,unsigned slot,ObservedDraw const& evidence,Fn original,Args... args){
    if(ownedGpuWork()){original(args...);return;}
    GLuint directReplayProgram=0,acceptedProgram=0;
    struct Guard { Guard(){++drawNesting;} ~Guard(){--drawNesting;} } guard;
    if(drawNesting==1&&!frame.inPresent&&captureRequested()){
        outerDraws.fetch_add(1,std::memory_order_relaxed);
        coverage.calls[slot].fetch_add(1,std::memory_order_relaxed);
        if(frame.context!=EGL_NO_CONTEXT&&frame.context==eglGetCurrentContext()&&
           frame.surface==eglGetCurrentSurface(EGL_DRAW)){
            coverage.accepted[slot].fetch_add(1,std::memory_order_relaxed);
            GLint p=0;glGetIntegerv(GL_CURRENT_PROGRAM,&p);
            if(p>0)acceptedProgram=GLuint(p);
            if(frame.diagnosticCapture&&!frame.trace.full()){
                GLint fbo=0;
                glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&fbo);
                frame.trace.add({TraceKind::Draw,unsigned(p),unsigned(fbo),evidence.mode,evidence.variant});
            }else if(frame.diagnosticCapture)frame.trace.omit();
            const bool providerFrame=nativeProviderOwnsFrame();
            if(!providerFrame)captureBeforeDraw(evidence,p);
            // The native executor supplies a verified manifest identity;
            // the actual hooked GLES call supplies the bound draw arguments.
            // A mismatch aborts only OptLevi's transaction, never vanilla.
            consumeArmedNativeDraw(GLuint(std::max(0,p)),evidence.mode,evidence.count,evidence.first,
                evidence.instances,evidence.indexed?evidence.indexType:0,evidence.indexOffset,evidence.baseVertex);
            if(renderLevelDepth>0)
                renderLevelDraws.fetch_add(1,std::memory_order_relaxed);
            if(renderStageDepth>0)
                renderStageDraws.fetch_add(1,std::memory_order_relaxed);
            // Read GL state only on an explicitly bounded subset of draws.
            // This census provides evidence for provider development, NEVER
            // block identities or a guessed opaque/HUD boundary.
            if(frame.diagnosticCapture&&frame.geometrySurvey.shouldSample(
                evidence.mode,evidence.count,evidence.instances,
                evidence.indexed,renderLevelDepth>0)){
                worldThreadCorrelation.onAcceptedDrawSample();
                GLint fbo=0,vao=0,ebo=0;
                GLboolean depthWrite=GL_FALSE;
                glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&fbo);
                glGetIntegerv(GL_VERTEX_ARRAY_BINDING,&vao);
                glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING,&ebo);
                glGetBooleanv(GL_DEPTH_WRITEMASK,&depthWrite);
                GpuDrawSample sample;
                sample.program=unsigned(std::max(0,p));
                sample.framebuffer=unsigned(std::max(0,fbo));
                sample.vao=unsigned(std::max(0,vao));
                sample.elementBuffer=unsigned(std::max(0,ebo));
                sample.mode=evidence.mode;
                sample.count=evidence.count;
                sample.instances=evidence.instances;
                sample.indexOffset=evidence.indexOffset;
                glGetIntegerv(GL_VIEWPORT,sample.viewport.data());
                bool scissorEnabled=glIsEnabled(GL_SCISSOR_TEST);
                if(scissorEnabled)glGetIntegerv(GL_SCISSOR_BOX,sample.scissor.data());
                sample.flags=(glIsEnabled(GL_DEPTH_TEST)?1u:0u)|
                    (depthWrite?2u:0u)|(glIsEnabled(GL_BLEND)?4u:0u)|
                    (glIsEnabled(GL_CULL_FACE)?8u:0u)|
                    (scissorEnabled?16u:0u)|
                    (glIsEnabled(GL_STENCIL_TEST)?32u:0u)|
                    (std::find(frame.terrainPrograms.begin(),frame.terrainPrograms.end(),
                        sample.program)!=frame.terrainPrograms.end()?64u:0u)|
                    (evidence.indexed?128u:0u)|
                    (renderLevelDepth>0?256u:0u)|
                    (renderStageDepth>0?512u:0u);
                frame.geometrySurvey.observe(sample);
            }
            // Execute actual translated geometry synchronously, while native
            // buffers and sampler bindings still belong to this draw.
            // An explicit provider takes precedence over the candidate path.
            if(!providerFrame&&!nativeDrawObserver.load(std::memory_order_acquire)&&
               exactBedrockBuild&&
               !frame.terrainPrograms.empty()&&evidence.indexed){
                const GLint program=p;
                if(std::find(frame.terrainPrograms.begin(),frame.terrainPrograms.end(),
                             GLuint(program))!=frame.terrainPrograms.end()){
                    std::string error;
                    captureNativeJavaCamera(GLuint(program));
                    if(directTerrainRequested())directReplayProgram=GLuint(program);
                    else if(!replayObservedTerrainDraw(GLuint(program),evidence.count,evidence.instances,
                            evidence.mode,evidence.indexType,evidence.indexOffset,evidence.baseVertex,error)&&!error.empty())
                        note("Java terrain replay: "+error);
                }
            }
            // Capture real native triangles for each known material family.
            // Strictly bounded: no waiting on a GPU fence, no read of client
            // pointers, no claim that a mesh family establishes a render phase.
            if(!providerFrame&&frame.diagnosticCapture&&exactBedrockBuild&&frame.meshRecognitionAttempts<6&&frame.meshRecognitionWork<std::chrono::milliseconds(2)&&evidence.mode==GL_TRIANGLES&&
               evidence.instances>=1&&evidence.instances<=1024&&evidence.count>=3&&evidence.count<=98304&&evidence.count%3==0){
                auto it=std::find_if(frame.nativeMeshPrograms.begin(),frame.nativeMeshPrograms.end(),
                    [&](auto const& x){return x.first==GLuint(p);});
                if(it!=frame.nativeMeshPrograms.end()){
                    unsigned family=static_cast<unsigned>(it->second);
                    if(!frame.meshRecognized[family]&&frame.meshAttemptsByFamily[family]<2){
                        ++frame.meshRecognitionAttempts;++frame.meshAttemptsByFamily[family];
                        const auto captureStart=std::chrono::steady_clock::now();
                        livemesh::Mesh mesh;std::string error;
                        if(recognizeNativeMesh(GLuint(p),it->second,evidence.mode,evidence.count,evidence.first,
                            evidence.instances,evidence.indexed?evidence.indexType:0,evidence.indexOffset,
                            evidence.baseVertex,mesh,error)){
                            mesh.role=renderscope::correlate(reinterpret_cast<std::uintptr_t>(eglGetCurrentContext()),mesh.family);
                            if(mesh.role!=renderscope::Role::Unknown)++scopedMeshes;
                            frame.meshRecognized[family]=true;++liveMeshRecognitions;
                            liveMeshVertices.fetch_add(mesh.vertexCount(),std::memory_order_relaxed);
                            liveMeshTriangles.fetch_add(std::uint64_t(mesh.indices.size()/3)*mesh.instances,std::memory_order_relaxed);
                            note("Recognized live "+std::string(materialcontract::name(mesh.family))+
                                " mesh: vertices="+std::to_string(mesh.vertexCount())+
                                " triangles="+std::to_string(mesh.indices.size()/3)+
                                " streams="+std::to_string(mesh.streams.size())+" instances="+std::to_string(mesh.instances)+" scope="+renderscope::name(mesh.role));
                        }
                        frame.meshRecognitionWork+=std::chrono::steady_clock::now()-captureStart;
                    }
                }
            }
            if(auto observer=nativeDrawObserver.load(std::memory_order_acquire)){
                GLint fbo=0;
                glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&fbo);
                if(p>0){
                    NativeDrawEvent event;
                    event.program=unsigned(p);event.framebuffer=unsigned(fbo);
                    event.mode=evidence.mode;event.indexType=evidence.indexType;
                    event.count=evidence.count;event.instances=evidence.instances;
                    event.first=evidence.first;event.baseVertex=evidence.baseVertex;
                    event.indexOffset=evidence.indexOffset;event.indexed=evidence.indexed;
                    OwnedGpuScope owned;
                    observer(event);
                    providerDraws.fetch_add(1,std::memory_order_relaxed);
                }
            }
        }else foreignDraws.fetch_add(1,std::memory_order_relaxed);
    }
    DeferredInputs inputs;
    original(args...);
    if(directReplayProgram){
        std::string error;
        if(!replayObservedTerrainDraw(directReplayProgram,evidence.count,evidence.instances,
                evidence.mode,evidence.indexType,evidence.indexOffset,evidence.baseVertex,error)&&!error.empty())
            note("Direct Java terrain: "+error);
    }
    if(drawNesting==1&&acceptedProgram)noteTerrainDraw(acceptedProgram);
}

using BindFramebufferFn=void(*)(GLenum,GLuint);
BindFramebufferFn BindFramebufferOriginal[2]{};
void bindFramebuffer(unsigned slot,BindFramebufferFn original,GLenum target,GLuint id){
    if(ownedGpuWork()){original(target,id);return;}
    if(!drawNesting&&!frame.inPresent&&captureRequested())coverageBindFramebuffer.calls[slot].fetch_add(1,std::memory_order_relaxed);
    if(!drawNesting&&!frame.inPresent&&frame.terrainCandidate&&
       frame.context==eglGetCurrentContext()&&frame.surface==eglGetCurrentSurface(EGL_DRAW)&&
       (target==GL_FRAMEBUFFER||target==GL_DRAW_FRAMEBUFFER)&&id!=frame.terrainFramebuffer){
        GLint current=0;glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&current);
        if(GLuint(current)==frame.terrainFramebuffer)describeTerrainCandidate();
    }
    if(!drawNesting&&!frame.inPresent&&captureRequested()&&frame.context!=EGL_NO_CONTEXT&&
       frame.context==eglGetCurrentContext()&&frame.surface==eglGetCurrentSurface(EGL_DRAW)&&
       (target==GL_FRAMEBUFFER||target==GL_DRAW_FRAMEBUFFER||target==GL_READ_FRAMEBUFFER)){
        coverageBindFramebuffer.accepted[slot].fetch_add(1,std::memory_order_relaxed);
        GLint current=0;glGetIntegerv(target==GL_READ_FRAMEBUFFER?GL_READ_FRAMEBUFFER_BINDING:
            GL_DRAW_FRAMEBUFFER_BINDING,&current);
        if(GLuint(current)!=id)frame.trace.add({TraceKind::Bind,target,unsigned(current),id,0});
    }
    original(target,id);
}
void BindFramebufferDirect(GLenum target,GLuint id){bindFramebuffer(0,BindFramebufferOriginal[0],target,id);}
void BindFramebufferResolved(GLenum target,GLuint id){bindFramebuffer(1,BindFramebufferOriginal[1],target,id);}

// These hooks observe real clear/copy operations before forwarding them.
// They do not infer opaque/HUD phase ownership or alter native attachments.
bool traceAllowed(){
    return !drawNesting&&!frame.inPresent&&captureRequested()&&frame.context!=EGL_NO_CONTEXT&&
        frame.context==eglGetCurrentContext()&&frame.surface==eglGetCurrentSurface(EGL_DRAW);
}
thread_local unsigned phaseNesting=0;
struct PhaseGuard { PhaseGuard(){++phaseNesting;} ~PhaseGuard(){--phaseNesting;} };
// BedrockTools 1.5.12 motionblur.cpp identifies a full-size color clear
// followed by a depth-only clear on the same world framebuffer. Here it
// is only a candidate for depth-tested terrain output, never proof that
// the complete Java world or HUD boundary has been supplied.
void observeWorldClear(GLbitfield mask){
    if(!traceAllowed()||!exactBedrockBuild||nativeProviderOwnsFrame()||
       nativeDrawObserver.load(std::memory_order_acquire))return;
    GLint fbo=0,program=0,vp[4]{},box[4]{};
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&fbo);
    glGetIntegerv(GL_CURRENT_PROGRAM,&program);
    glGetIntegerv(GL_VIEWPORT,vp);
    EGLint w=0,h=0;auto display=eglGetCurrentDisplay();
    if(display==EGL_NO_DISPLAY||!eglQuerySurface(display,frame.surface,EGL_WIDTH,&w)||
       !eglQuerySurface(display,frame.surface,EGL_HEIGHT,&h)||w<64||h<64||
       vp[0]||vp[1]||vp[2]!=w||vp[3]!=h)return;
    if(glIsEnabled(GL_SCISSOR_TEST)){
        glGetIntegerv(GL_SCISSOR_BOX,box);
        if(box[0]>0||box[1]>0||box[0]+box[2]<w||box[1]+box[3]<h)return;
    }
    if(mask&GL_COLOR_BUFFER_BIT){
        if(!frame.depthBoundaryAttempted){
            frame.worldClearSeen=true;frame.worldClearFbo=GLuint(fbo);frame.worldClearProgram=GLuint(program);
        }
        return;
    }
    if(!(mask&GL_DEPTH_BUFFER_BIT)||frame.depthBoundaryAttempted||!frame.worldClearSeen||
       !frame.terrainCandidate||!frame.cameraPublished||frame.worldClearFbo!=GLuint(fbo)||
       frame.terrainFramebuffer!=GLuint(fbo)||frame.terrainWidth!=w||frame.terrainHeight!=h||
       !program||GLuint(program)==frame.worldClearProgram)return;
    GLboolean depthWrite=GL_FALSE;glGetBooleanv(GL_DEPTH_WRITEMASK,&depthWrite);
    if(!depthWrite)return;
    frame.depthBoundaryAttempted=true;
    std::string error;
    if(!presentObservedTerrainDepthMatched(GLuint(fbo),w,h,error))
        note("Candidate depth boundary: "+error);
    else note("Candidate depth boundary: partial Java terrain depth matched");
}
using ClearFn=void(*)(GLbitfield);
ClearFn ClearOriginal[2]{};
void clear(unsigned slot,ClearFn original,GLbitfield mask){
    if(ownedGpuWork()){original(mask);return;}
    PhaseGuard guard;
    if(phaseNesting==1&&!drawNesting&&!frame.inPresent&&captureRequested())coverageClear.calls[slot].fetch_add(1,std::memory_order_relaxed);
    if(phaseNesting==1&&traceAllowed()){
        coverageClear.accepted[slot].fetch_add(1,std::memory_order_relaxed);
        GLint fbo=0;glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&fbo);
        frame.trace.add({TraceKind::Clear,unsigned(fbo),mask,0,0});
        observeWorldClear(mask);
    }
    original(mask);
}
void ClearDirect(GLbitfield m){clear(0,ClearOriginal[0],m);}
void ClearResolved(GLbitfield m){clear(1,ClearOriginal[1],m);}
using ClearBufferFvFn=void(*)(GLenum,GLint,const GLfloat*);
using ClearBufferFiFn=void(*)(GLenum,GLint,GLfloat,GLint);
ClearBufferFvFn ClearBufferFvOriginal[2]{};
ClearBufferFiFn ClearBufferFiOriginal[2]{};
void clearBufferFv(unsigned slot,ClearBufferFvFn original,GLenum buffer,GLint draw,const GLfloat* value){
    if(ownedGpuWork()){original(buffer,draw,value);return;}
    PhaseGuard guard;
    if(phaseNesting==1&&!drawNesting&&!frame.inPresent&&captureRequested())coverageClearBufferFv.calls[slot].fetch_add(1,std::memory_order_relaxed);
    if(phaseNesting==1&&draw==0&&traceAllowed()){
        coverageClearBufferFv.accepted[slot].fetch_add(1,std::memory_order_relaxed);
        GLbitfield mask=buffer==GL_DEPTH?GL_DEPTH_BUFFER_BIT:buffer==GL_COLOR?GL_COLOR_BUFFER_BIT:0;
        if(mask)observeWorldClear(mask);
    }
    original(buffer,draw,value);
}
void clearBufferFi(unsigned slot,ClearBufferFiFn original,GLenum buffer,GLint draw,GLfloat depth,GLint stencil){
    if(ownedGpuWork()){original(buffer,draw,depth,stencil);return;}
    PhaseGuard guard;
    if(phaseNesting==1&&!drawNesting&&!frame.inPresent&&captureRequested())coverageClearBufferFi.calls[slot].fetch_add(1,std::memory_order_relaxed);
    if(phaseNesting==1&&draw==0&&buffer==GL_DEPTH_STENCIL&&traceAllowed()){
        coverageClearBufferFi.accepted[slot].fetch_add(1,std::memory_order_relaxed);
        observeWorldClear(GL_DEPTH_BUFFER_BIT|GL_STENCIL_BUFFER_BIT);
    }
    original(buffer,draw,depth,stencil);
}
void ClearBufferFvDirect(GLenum b,GLint i,const GLfloat* v){clearBufferFv(0,ClearBufferFvOriginal[0],b,i,v);}
void ClearBufferFvResolved(GLenum b,GLint i,const GLfloat* v){clearBufferFv(1,ClearBufferFvOriginal[1],b,i,v);}
void ClearBufferFiDirect(GLenum b,GLint i,GLfloat v,GLint s){clearBufferFi(0,ClearBufferFiOriginal[0],b,i,v,s);}
void ClearBufferFiResolved(GLenum b,GLint i,GLfloat v,GLint s){clearBufferFi(1,ClearBufferFiOriginal[1],b,i,v,s);}
using BlitFn=void(*)(GLint,GLint,GLint,GLint,GLint,GLint,GLint,GLint,GLbitfield,GLenum);
BlitFn BlitOriginal[2]{};
void blit(unsigned slot,BlitFn original,GLint a,GLint b,GLint c,GLint d,GLint e,GLint f,GLint g,GLint h,GLbitfield mask,GLenum filter){
    if(ownedGpuWork()){original(a,b,c,d,e,f,g,h,mask,filter);return;}
    PhaseGuard guard;
    if(phaseNesting==1&&!drawNesting&&!frame.inPresent&&captureRequested())coverageBlit.calls[slot].fetch_add(1,std::memory_order_relaxed);
    if(phaseNesting==1&&traceAllowed()){
        coverageBlit.accepted[slot].fetch_add(1,std::memory_order_relaxed);
        GLint read=0,write=0;glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING,&read);
        glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&write);
        frame.trace.add({TraceKind::Blit,unsigned(read),unsigned(write),mask,filter});
    }
    original(a,b,c,d,e,f,g,h,mask,filter);
}
void BlitDirect(GLint a,GLint b,GLint c,GLint d,GLint e,GLint f,GLint g,GLint h,GLbitfield m,GLenum n){blit(0,BlitOriginal[0],a,b,c,d,e,f,g,h,m,n);}
void BlitResolved(GLint a,GLint b,GLint c,GLint d,GLint e,GLint f,GLint g,GLint h,GLbitfield m,GLenum n){blit(1,BlitOriginal[1],a,b,c,d,e,f,g,h,m,n);}

// Both the public GLES export and the resolved EGL dispatch address may
// be used by a native renderer. Hook each distinct address once.
// Use the comma-containing signatures through parenthesized argument tuples.
#define OPTLEVI_UNWRAP(...) __VA_ARGS__
#define OPTLEVI_DRAW_ENTRY(NAME,PARAMS,ARGS,EVIDENCE) \
    using NAME##Fn=void (*) PARAMS; \
    NAME##Fn NAME##Original[2]{}; \
    void NAME##Direct PARAMS { draw(coverage##NAME,0,ObservedDraw{OPTLEVI_UNWRAP EVIDENCE},NAME##Original[0],OPTLEVI_UNWRAP ARGS); } \
    void NAME##Resolved PARAMS { draw(coverage##NAME,1,ObservedDraw{OPTLEVI_UNWRAP EVIDENCE},NAME##Original[1],OPTLEVI_UNWRAP ARGS); }
OPTLEVI_DRAW_ENTRY(DrawElements,(GLenum m,GLsizei n,GLenum t,void const* p),(m,n,t,p),(m,n,1,true,t,reinterpret_cast<std::uintptr_t>(p),0))
OPTLEVI_DRAW_ENTRY(DrawArrays,(GLenum m,GLint f,GLsizei n),(m,f,n),(m,n,1,false,0,0,f))
OPTLEVI_DRAW_ENTRY(DrawElementsInstanced,(GLenum m,GLsizei n,GLenum t,void const* p,GLsizei c),(m,n,t,p,c),(m,n,c,true,t,reinterpret_cast<std::uintptr_t>(p),0))
OPTLEVI_DRAW_ENTRY(DrawArraysInstanced,(GLenum m,GLint f,GLsizei n,GLsizei c),(m,f,n,c),(m,n,c,false,0,0,f))
OPTLEVI_DRAW_ENTRY(DrawRangeElements,(GLenum m,GLuint a,GLuint b,GLsizei n,GLenum t,void const* p),(m,a,b,n,t,p),(m,n,1,true,t,reinterpret_cast<std::uintptr_t>(p),0,0,1))
OPTLEVI_DRAW_ENTRY(DrawElementsBaseVertex,(GLenum m,GLsizei n,GLenum t,void const* p,GLint v),(m,n,t,p,v),(m,n,1,true,t,reinterpret_cast<std::uintptr_t>(p),0,v,2))
OPTLEVI_DRAW_ENTRY(DrawElementsBaseVertexOES,(GLenum m,GLsizei n,GLenum t,void const* p,GLint v),(m,n,t,p,v),(m,n,1,true,t,reinterpret_cast<std::uintptr_t>(p),0,v,2))
OPTLEVI_DRAW_ENTRY(DrawElementsBaseVertexEXT,(GLenum m,GLsizei n,GLenum t,void const* p,GLint v),(m,n,t,p,v),(m,n,1,true,t,reinterpret_cast<std::uintptr_t>(p),0,v,2))
OPTLEVI_DRAW_ENTRY(DrawElementsInstancedBaseVertex,(GLenum m,GLsizei n,GLenum t,void const* p,GLsizei c,GLint v),(m,n,t,p,c,v),(m,n,c,true,t,reinterpret_cast<std::uintptr_t>(p),0,v,3))
OPTLEVI_DRAW_ENTRY(DrawElementsInstancedBaseVertexOES,(GLenum m,GLsizei n,GLenum t,void const* p,GLsizei c,GLint v),(m,n,t,p,c,v),(m,n,c,true,t,reinterpret_cast<std::uintptr_t>(p),0,v,3))
OPTLEVI_DRAW_ENTRY(DrawElementsInstancedBaseVertexEXT,(GLenum m,GLsizei n,GLenum t,void const* p,GLsizei c,GLint v),(m,n,t,p,c,v),(m,n,c,true,t,reinterpret_cast<std::uintptr_t>(p),0,v,3))
#undef OPTLEVI_DRAW_ENTRY
// Observe valid CPU upload calls; do not map a live native GPU object.
// These hooks are installed only after shader capture is requested on the
// exact game build and current context. Internal GPU work bypasses them.
namespace bm=buffermirror;
thread_local unsigned bufferMutationDepth=0;
struct BufferMutationGuard {
    BufferMutationGuard(){++bufferMutationDepth;}
    ~BufferMutationGuard(){--bufferMutationDepth;}
};
std::uintptr_t bufferContext(){return reinterpret_cast<std::uintptr_t>(eglGetCurrentContext());}
bool writableGpuTarget(GLenum target){
    return target==GL_PIXEL_PACK_BUFFER||target==GL_TRANSFORM_FEEDBACK_BUFFER||
        target==0x90D2u||target==0x92C0u; // SSBO, atomic counter
}
GLuint boundBuffer(GLenum target){
    GLenum binding=0;
    switch(target){
        case GL_ARRAY_BUFFER:binding=GL_ARRAY_BUFFER_BINDING;break;
        case GL_ELEMENT_ARRAY_BUFFER:binding=GL_ELEMENT_ARRAY_BUFFER_BINDING;break;
        case GL_COPY_READ_BUFFER:binding=GL_COPY_READ_BUFFER_BINDING;break;
        case GL_COPY_WRITE_BUFFER:binding=GL_COPY_WRITE_BUFFER_BINDING;break;
        case GL_PIXEL_PACK_BUFFER:binding=GL_PIXEL_PACK_BUFFER_BINDING;break;
        case GL_PIXEL_UNPACK_BUFFER:binding=GL_PIXEL_UNPACK_BUFFER_BINDING;break;
        case GL_TRANSFORM_FEEDBACK_BUFFER:binding=GL_TRANSFORM_FEEDBACK_BUFFER_BINDING;break;
        case GL_UNIFORM_BUFFER:binding=GL_UNIFORM_BUFFER_BINDING;break;
        case 0x90D2u:binding=0x90D3u;break;
        case 0x92C0u:binding=0x92C1u;break;
        case 0x8F3Fu:binding=0x8F43u;break;
        case 0x90EEu:binding=0x90EFu;break;
        default:bm::mirror.invalidateAll();return 0;
    }
    GLint id=0;glGetIntegerv(binding,&id);return GLuint(id);
}
bool nativeUploadTarget(GLenum target){return target==GL_ARRAY_BUFFER||target==GL_ELEMENT_ARRAY_BUFFER;}
bool validDrawUsage(GLenum usage){return usage==GL_STATIC_DRAW||usage==GL_DYNAMIC_DRAW||usage==GL_STREAM_DRAW;}
void observeAllocation(GLenum target,GLsizeiptr size,void const* data,GLenum usage){
    if(!bm::mirror.active()||bufferMutationDepth!=1)return;
    auto object=boundBuffer(target);if(!object)return;
    if(!nativeUploadTarget(target)||size<=0||!validDrawUsage(usage)){
        bm::mirror.invalidate(object);return;
    }
    GLint64 actual=0;glGetBufferParameteri64v(target,GL_BUFFER_SIZE,&actual);
    if(actual!=size){bm::mirror.invalidate(object);return;}
    bm::mirror.allocation(bufferContext(),object,std::size_t(size),data);
}
void observeSubData(GLenum target,GLintptr offset,GLsizeiptr size,void const* data){
    if(!bm::mirror.active()||bufferMutationDepth!=1)return;
    auto object=boundBuffer(target);if(!object)return;
    if(!nativeUploadTarget(target)||offset<0||size<0){bm::mirror.invalidate(object);return;}
    bm::mirror.update(bufferContext(),object,std::size_t(offset),std::size_t(size),data);
}
#define OPTLEVI_BUFFER_ENTRY(NAME,RESULT,PARAMS,ARGS,BODY) \
    using NAME##Fn=RESULT (*) PARAMS; \
    NAME##Fn NAME##Original[2]{}; \
    RESULT NAME##Call(unsigned slot, OPTLEVI_UNWRAP PARAMS){ \
        auto original=NAME##Original[slot]; \
        if(ownedGpuWork())return original ARGS; \
        BufferMutationGuard guard; BODY \
    } \
    RESULT NAME##Direct PARAMS{return NAME##Call(0,OPTLEVI_UNWRAP ARGS);} \
    RESULT NAME##Resolved PARAMS{return NAME##Call(1,OPTLEVI_UNWRAP ARGS);}
OPTLEVI_BUFFER_ENTRY(BufferData,void,(GLenum target,GLsizeiptr size,void const* data,GLenum usage),(target,size,data,usage),
    original(target,size,data,usage);observeAllocation(target,size,data,usage);)
OPTLEVI_BUFFER_ENTRY(BufferSubData,void,(GLenum target,GLintptr offset,GLsizeiptr size,void const* data),(target,offset,size,data),
    original(target,offset,size,data);observeSubData(target,offset,size,data);)
OPTLEVI_BUFFER_ENTRY(DeleteBuffers,void,(GLsizei count,GLuint const* buffers),(count,buffers),
    if(bm::mirror.ready()&&bufferMutationDepth==1&&buffers&&count>0){
        if(count>16384)bm::mirror.invalidateAll();
        else for(GLsizei i=0;i<count;++i)bm::mirror.deleted(bufferContext(),buffers[i]);
    }
    original(count,buffers);)
OPTLEVI_BUFFER_ENTRY(CopyBufferSubData,void,(GLenum read,GLenum write,GLintptr ro,GLintptr wo,GLsizeiptr size),(read,write,ro,wo,size),
    if(bm::mirror.active()&&bufferMutationDepth==1)bm::mirror.invalidate(boundBuffer(write));
    original(read,write,ro,wo,size);)
OPTLEVI_BUFFER_ENTRY(MapBufferRange,void*, (GLenum target,GLintptr offset,GLsizeiptr size,GLbitfield access),(target,offset,size,access),
    if(bm::mirror.ready()&&bufferMutationDepth==1&&(access&GL_MAP_WRITE_BIT))bm::mirror.taint(boundBuffer(target));
    return original(target,offset,size,access);)
OPTLEVI_BUFFER_ENTRY(BindBuffer,void,(GLenum target,GLuint id),(target,id),
    if(bm::mirror.ready()&&bufferMutationDepth==1&&writableGpuTarget(target))bm::mirror.taint(id);
    original(target,id);)
OPTLEVI_BUFFER_ENTRY(BindBufferBase,void,(GLenum target,GLuint index,GLuint id),(target,index,id),
    if(bm::mirror.ready()&&bufferMutationDepth==1&&writableGpuTarget(target))bm::mirror.taint(id);
    original(target,index,id);)
OPTLEVI_BUFFER_ENTRY(BindBufferRange,void,(GLenum target,GLuint index,GLuint id,GLintptr offset,GLsizeiptr size),(target,index,id,offset,size),
    if(bm::mirror.ready()&&bufferMutationDepth==1&&writableGpuTarget(target))bm::mirror.taint(id);
    original(target,index,id,offset,size);)
OPTLEVI_BUFFER_ENTRY(MapBufferOES,void*,(GLenum target,GLenum access),(target,access),
    if(bm::mirror.ready()&&bufferMutationDepth==1)bm::mirror.taint(boundBuffer(target));
    return original(target,access);)
OPTLEVI_BUFFER_ENTRY(BufferStorageEXT,void,(GLenum target,GLsizeiptr size,void const* data,GLbitfield flags),(target,size,data,flags),
    if(bm::mirror.ready()&&bufferMutationDepth==1)bm::mirror.taint(boundBuffer(target));
    original(target,size,data,flags);)
#undef OPTLEVI_BUFFER_ENTRY
#undef OPTLEVI_UNWRAP

template<class Fn>
unsigned hookEntry(void* library,EntryCoverage& coverage,Fn direct,Fn resolved,Fn (&original)[2]){
    const char* name=coverage.name;
    void* targets[2]={dlsym(library,name),reinterpret_cast<void*>(eglGetProcAddress(name))};
    Fn detours[2]={direct,resolved};
    unsigned count=0;
    for(unsigned i=0;i<2;++i){
        std::string label=std::string(name)+(i?" [EGL resolved]":" [GLES export]");
        auto setState=[&](std::string state){
            coverage.state[i]=std::move(state);
            shaderdiagnostics::record("Hook entry",label+": "+coverage.state[i]);
        };
        coverage.available[i]=targets[i]!=nullptr;coverage.covered[i]=false;
        if(!targets[i]){setState(original[i]?"installed; latest lookup unavailable":"unavailable");continue;}
        auto existing=std::find_if(installedTargets.begin(),installedTargets.end(),
            [&](HookTarget const& t){return t.address==targets[i];});
        if(existing!=installedTargets.end()){
            coverage.covered[i]=existing->owner==label||
                existing->owner==std::string(name)+(i?" [GLES export]":" [EGL resolved]");
            setState(existing->owner==label?"installed":"alias of "+existing->owner);continue;
        }
        // Each detour owns one immutable original slot. A different late
        // EGL address must not overwrite a live trampoline.
        if(original[i]){
            setState("address changed; existing trampoline retained");continue;
        }
        void* trampoline=nullptr;
        int result=pl::memory::hook(targets[i],reinterpret_cast<void*>(detours[i]),&trampoline);
        if(result==0&&trampoline){
            original[i]=reinterpret_cast<Fn>(trampoline);++count;
            coverage.covered[i]=true;
            installedTargets.push_back({targets[i],label});
            setState("installed");
        }else{
            if(result==0&&!trampoline)pl::memory::unhook(targets[i],reinterpret_cast<void*>(detours[i]));
            setState("failed ("+std::to_string(result)+")");
        }
    }
    return count;
}
// Optional GLES 3.2 / OES / EXT calls are installed only after observing
// actual support from the current accepted game context. No private symbols.
void installContextHooks(){
    static bool attempted=false;
    std::lock_guard lock(installMu);
    if(attempted||!glesLibrary||eglGetCurrentContext()==EGL_NO_CONTEXT)return;
    attempted=true;
    GLint major=0,minor=0,n=0;
    glGetIntegerv(GL_MAJOR_VERSION,&major);glGetIntegerv(GL_MINOR_VERSION,&minor);
    glGetIntegerv(GL_NUM_EXTENSIONS,&n);
    bool oes=false,ext=false;
    for(GLint i=0;i<n&&i<4096;++i){
        auto p=reinterpret_cast<char const*>(glGetStringi(GL_EXTENSIONS,GLuint(i)));
        if(!p)continue;
        oes|=std::string_view(p)=="GL_OES_draw_elements_base_vertex";
        ext|=std::string_view(p)=="GL_EXT_draw_elements_base_vertex";
    }
    unsigned count=0;
    // Retry unresolved core entrypoints after EGL initialization without
    // replacing already-installed trampolines.
    count+=hookEntry(glesLibrary,coverageDrawElements,DrawElementsDirect,DrawElementsResolved,DrawElementsOriginal);
    count+=hookEntry(glesLibrary,coverageDrawArrays,DrawArraysDirect,DrawArraysResolved,DrawArraysOriginal);
    count+=hookEntry(glesLibrary,coverageDrawElementsInstanced,DrawElementsInstancedDirect,DrawElementsInstancedResolved,DrawElementsInstancedOriginal);
    count+=hookEntry(glesLibrary,coverageDrawArraysInstanced,DrawArraysInstancedDirect,DrawArraysInstancedResolved,DrawArraysInstancedOriginal);
    count+=hookEntry(glesLibrary,coverageBindFramebuffer,BindFramebufferDirect,BindFramebufferResolved,BindFramebufferOriginal);
    count+=hookEntry(glesLibrary,coverageDrawRangeElements,DrawRangeElementsDirect,DrawRangeElementsResolved,DrawRangeElementsOriginal);
    count+=hookEntry(glesLibrary,coverageClear,ClearDirect,ClearResolved,ClearOriginal);
    count+=hookEntry(glesLibrary,coverageClearBufferFv,ClearBufferFvDirect,ClearBufferFvResolved,ClearBufferFvOriginal);
    count+=hookEntry(glesLibrary,coverageClearBufferFi,ClearBufferFiDirect,ClearBufferFiResolved,ClearBufferFiOriginal);
    count+=hookEntry(glesLibrary,coverageBlit,BlitDirect,BlitResolved,BlitOriginal);
    if(major>3||(major==3&&minor>=2)){
        count+=hookEntry(glesLibrary,coverageDrawElementsBaseVertex,DrawElementsBaseVertexDirect,DrawElementsBaseVertexResolved,DrawElementsBaseVertexOriginal);
        count+=hookEntry(glesLibrary,coverageDrawElementsInstancedBaseVertex,DrawElementsInstancedBaseVertexDirect,DrawElementsInstancedBaseVertexResolved,DrawElementsInstancedBaseVertexOriginal);
    }
    if(oes){
        count+=hookEntry(glesLibrary,coverageDrawElementsBaseVertexOES,DrawElementsBaseVertexOESDirect,DrawElementsBaseVertexOESResolved,DrawElementsBaseVertexOESOriginal);
        count+=hookEntry(glesLibrary,coverageDrawElementsInstancedBaseVertexOES,DrawElementsInstancedBaseVertexOESDirect,DrawElementsInstancedBaseVertexOESResolved,DrawElementsInstancedBaseVertexOESOriginal);
    }
    if(ext){
        count+=hookEntry(glesLibrary,coverageDrawElementsBaseVertexEXT,DrawElementsBaseVertexEXTDirect,DrawElementsBaseVertexEXTResolved,DrawElementsBaseVertexEXTOriginal);
        count+=hookEntry(glesLibrary,coverageDrawElementsInstancedBaseVertexEXT,DrawElementsInstancedBaseVertexEXTDirect,DrawElementsInstancedBaseVertexEXTResolved,DrawElementsInstancedBaseVertexEXTOriginal);
    }
    hookCount.fetch_add(count);
    shaderdiagnostics::record("Hooks","Context GLES "+std::to_string(major)+"."+std::to_string(minor)+
        "; OES base vertex="+std::to_string(oes)+" EXT base vertex="+std::to_string(ext)+
        "; additional hooks="+std::to_string(count));
}
// Capture-only buffer mutation hooks. If even one available mutation
// entrypoint is not covered, leave the mirror disabled rather than reuse
// potentially stale bytes. Only core GLES and advertised extensions.
void installBufferHooks(){
    static bool attempted=false;
    std::lock_guard lock(installMu);
    if(attempted||!glesLibrary||eglGetCurrentContext()==EGL_NO_CONTEXT||
       !captureRequested()||!exactBedrockBuild)return;
    attempted=true;
    GLint n=0;glGetIntegerv(GL_NUM_EXTENSIONS,&n);
    bool mapOes=false,storageExt=false,unknownDsa=false;
    for(GLint i=0;i<n&&i<4096;++i){
        auto raw=reinterpret_cast<char const*>(glGetStringi(GL_EXTENSIONS,GLuint(i)));
        if(!raw)continue;
        std::string_view name(raw);
        mapOes|=name=="GL_OES_mapbuffer";
        storageExt|=name=="GL_EXT_buffer_storage";
        unknownDsa|=name=="GL_EXT_direct_state_access";
    }
    unsigned count=0;
    count+=hookEntry(glesLibrary,coverageBufferData,BufferDataDirect,BufferDataResolved,BufferDataOriginal);
    count+=hookEntry(glesLibrary,coverageBufferSubData,BufferSubDataDirect,BufferSubDataResolved,BufferSubDataOriginal);
    count+=hookEntry(glesLibrary,coverageDeleteBuffers,DeleteBuffersDirect,DeleteBuffersResolved,DeleteBuffersOriginal);
    count+=hookEntry(glesLibrary,coverageCopyBufferSubData,CopyBufferSubDataDirect,CopyBufferSubDataResolved,CopyBufferSubDataOriginal);
    count+=hookEntry(glesLibrary,coverageMapBufferRange,MapBufferRangeDirect,MapBufferRangeResolved,MapBufferRangeOriginal);
    count+=hookEntry(glesLibrary,coverageBindBuffer,BindBufferDirect,BindBufferResolved,BindBufferOriginal);
    count+=hookEntry(glesLibrary,coverageBindBufferBase,BindBufferBaseDirect,BindBufferBaseResolved,BindBufferBaseOriginal);
    count+=hookEntry(glesLibrary,coverageBindBufferRange,BindBufferRangeDirect,BindBufferRangeResolved,BindBufferRangeOriginal);
    if(mapOes)count+=hookEntry(glesLibrary,coverageMapBufferOES,MapBufferOESDirect,MapBufferOESResolved,MapBufferOESOriginal);
    if(storageExt)count+=hookEntry(glesLibrary,coverageBufferStorageEXT,BufferStorageEXTDirect,BufferStorageEXTResolved,BufferStorageEXTOriginal);
    auto complete=[](EntryCoverage const& e){
        return (e.available[0]||e.available[1])&&
            (!e.available[0]||e.covered[0])&&(!e.available[1]||e.covered[1]);
    };
    bool ready=!unknownDsa;
    for(auto const* entry:{&coverageBufferData,&coverageBufferSubData,&coverageDeleteBuffers,&coverageCopyBufferSubData,
        &coverageMapBufferRange,&coverageBindBuffer,&coverageBindBufferBase,&coverageBindBufferRange})ready&=complete(*entry);
    if(mapOes)ready&=complete(coverageMapBufferOES);
    if(storageExt)ready&=complete(coverageBufferStorageEXT);
    bm::mirror.configure(ready);
    hookCount.fetch_add(count);
    shaderdiagnostics::record("Native buffer mirror",ready?
        "Complete mutation hook coverage; CPU uploads and asynchronous snapshots enabled":
        "Mutation hook coverage incomplete; synchronous fallback prohibited");
}
}

bool installRenderLevelObserver(bedrockbuild::Evidence const& evidence){
    // The previous user log confirms this exact build, but continue to
    // revalidate locally. Never patch a different executable or address.
    if(evidence.status!=bedrockbuild::Status::ExactBuild||
       !evidence.renderLevel||!evidence.verifiedRenderLevelAddress){
        std::lock_guard lock(installMu);
        // On early EGL callbacks the game module may not yet be loaded.
        // Only a *known different* binary permanently disables private hooks.
        if(evidence.status==bedrockbuild::Status::DifferentBuild&&
           levelHookState==LevelHookState::Pending)
            levelHookState=LevelHookState::Unsupported;
        return false;
    }
    std::lock_guard lock(installMu);
    if(levelHookState!=LevelHookState::Pending)return levelHookState==LevelHookState::Installed;
    void* target=reinterpret_cast<void*>(evidence.verifiedRenderLevelAddress);
    void* trampoline=nullptr;
    const int rc=pl::memory::hook(target,reinterpret_cast<void*>(renderLevelObserver),&trampoline);
    if(rc==0&&trampoline){
        renderLevelOriginal.store(reinterpret_cast<RenderLevelFn>(trampoline),std::memory_order_release);
        renderLevelTarget=target;
        levelHookState=LevelHookState::Installed;
        shaderdiagnostics::record("World hook","RenderLevel entry observed on exact 1.26.66.1; no phase inference");
        return true;
    }
    if(rc==0)pl::memory::unhook(target,reinterpret_cast<void*>(renderLevelObserver));
    levelHookState=LevelHookState::Failed;
    shaderdiagnostics::record("World hook","RenderLevel hook rejected; vanilla renderer left unchanged");
    return false;
}

bool installRenderStageObserver(bedrockbuild::Evidence const& evidence){
    // Never hook an RVA in the wrong game binary. Executable range alone
    // does NOT validate the meaning of a render phase.
    if(evidence.status!=bedrockbuild::Status::ExactBuild||
       !evidence.renderStage||!evidence.verifiedRenderStageAddress){
        std::lock_guard lock(installMu);
        if(evidence.status==bedrockbuild::Status::DifferentBuild&&
           stageHookState==StageHookState::Pending)
            stageHookState=StageHookState::Unsupported;
        return false;
    }
    std::lock_guard lock(installMu);
    if(stageHookState!=StageHookState::Pending)
        return stageHookState==StageHookState::Installed;
    void* target=reinterpret_cast<void*>(evidence.verifiedRenderStageAddress);
    void* trampoline=nullptr;
    const int rc=pl::memory::hook(target,reinterpret_cast<void*>(renderStageObserver),&trampoline);
    if(rc==0&&trampoline){
        renderStageOriginal.store(reinterpret_cast<RenderStageFn>(trampoline),
                                  std::memory_order_release);
        renderStageTarget=target;
        stageHookState=StageHookState::Installed;
        shaderdiagnostics::record("World hook",
            "RenderStage graphics observer installed on exact 1.26.66.1; no phase inference");
        return true;
    }
    if(rc==0)pl::memory::unhook(target,reinterpret_cast<void*>(renderStageObserver));
    stageHookState=StageHookState::Failed;
    shaderdiagnostics::record("World hook",
        "RenderStage observer rejected; vanilla renderer preserved");
    return false;
}

// Only exact game ELF plus a unique executable signature qualifies.
// These three ABI signatures originate from the MIT BedrockTools SDK;
// independent read-only scanning and capture code are used here.
static std::uintptr_t uniqueGameSignature(std::string_view pattern){
    struct Search {std::vector<int> bytes;std::uintptr_t match=0;unsigned hits=0;};
    Search search;
    for(std::size_t i=0;i<pattern.size();){
        if(pattern[i]==' '){++i;continue;}
        if(pattern[i]=='?'){search.bytes.push_back(-1);++i;continue;}
        unsigned v=0;auto r=std::from_chars(pattern.data()+i,pattern.data()+std::min(i+2,pattern.size()),v,16);
        if(r.ec!=std::errc{}||r.ptr!=pattern.data()+i+2)return 0;
        search.bytes.push_back(int(v));i+=2;
    }
    if(search.bytes.empty())return 0;
    // Anchor a fixed byte before checking the longer pattern.
    std::size_t anchor=0;
    while(anchor<search.bytes.size()&&search.bytes[anchor]<0)++anchor;
    if(anchor==search.bytes.size())return 0;
    dl_iterate_phdr([](dl_phdr_info* info,std::size_t,void* user)->int{
        auto& s=*static_cast<Search*>(user);
        std::string_view name(info->dlpi_name?info->dlpi_name:"");
        auto slash=name.find_last_of('/');
        if(name.substr(slash==std::string_view::npos?0:slash+1)!="libminecraftpe.so")return 0;
        std::size_t anchor=0;while(s.bytes[anchor]<0)++anchor;
        for(unsigned j=0;j<info->dlpi_phnum;++j){
            auto const& seg=info->dlpi_phdr[j];
            if(seg.p_type!=PT_LOAD||!(seg.p_flags&PF_X)||!(seg.p_flags&PF_R)||seg.p_filesz<s.bytes.size())continue;
            auto* data=reinterpret_cast<unsigned char const*>(std::uintptr_t(info->dlpi_addr)+seg.p_vaddr);
            auto limit=std::size_t(seg.p_filesz)-s.bytes.size();
            for(std::size_t offset=0;offset<=limit;offset+=4){
                if(data[offset+anchor]!=s.bytes[anchor])continue;
                bool matches=true;
                for(unsigned i=0;i<s.bytes.size();++i)if(s.bytes[i]>=0&&data[offset+i]!=s.bytes[i]){matches=false;break;}
                if(matches){s.match=reinterpret_cast<std::uintptr_t>(data+offset);if(++s.hits>1)return 1;}
            }
        }
        return 1;
    },&search);
    return search.hits==1?search.match:0;
}
static void installEnvironmentHook(bedrockbuild::Evidence const& e){
    if(e.status!=bedrockbuild::Status::ExactBuild)return;
    std::lock_guard lock(installMu);
    if(environmentHookAttempted)return;environmentHookAttempted=true;
    resolveEyeGetters();
    // Exact-build Immersive Storms GetBiome, verified against PT_LOAD.
    // Avoid a broad signature matching a different getter.
    const auto biome=e.getBiomeAddress;
    getBiomeForLookup.store(reinterpret_cast<GetBiomeFn>(biome),std::memory_order_release);
    shaderdiagnostics::record("Native biome",biome?"Unique biome getter resolved":"Biome getter unavailable");
    auto ticks=uniqueGameSignature("? ? ? D1 ? ? ? A9 ? ? ? F9 ? ? ? A9 ? ? ? 91 55 D0 3B D5 ? ? ? F9 ? ? ? F8 ? ? ? F9 ? ? ? F9 00 01 3F D6 ? ? ? F9");
    if(!e.localPlayerAddress||!e.dimensionIdAddress){
        shaderdiagnostics::record("Native world inputs","Exact-build client/player getter unavailable");return;
    }
    if(!ticks||!e.timeOfDayAddress||!e.rainLevelAddress||!e.lightningLevelAddress)
        shaderdiagnostics::record("Native celestial inputs","Incomplete optional time/weather getters; client world and camera still enabled");
    worldGetters={reinterpret_cast<decltype(worldGetters.player)>(e.localPlayerAddress),
        reinterpret_cast<decltype(worldGetters.actorRemoved)>(e.actorRemovedAddress),
        reinterpret_cast<decltype(worldGetters.dimensionId)>(e.dimensionIdAddress),
        reinterpret_cast<decltype(worldGetters.ticks)>(ticks),
        reinterpret_cast<decltype(worldGetters.timeOfDay)>(e.timeOfDayAddress),
        reinterpret_cast<decltype(worldGetters.rain)>(e.rainLevelAddress),
        reinterpret_cast<decltype(worldGetters.lightning)>(e.lightningLevelAddress)};
    auto install=[&](std::uintptr_t address,auto detour,auto& original,void*& target){
        if(!address)return false;
        auto* p=reinterpret_cast<void*>(address);
        void* trampoline=nullptr;
        if(pl::memory::hook(p,reinterpret_cast<void*>(detour),&trampoline)!=0)return false;
        if(!trampoline){pl::memory::unhook(p,reinterpret_cast<void*>(detour));return false;}
        using Fn=decltype(original.load());
        original.store(reinterpret_cast<Fn>(trampoline),std::memory_order_release);
        target=p;return true;
    };
    const bool update=install(e.clientUpdateAddress,clientUpdateObserver,clientUpdateOriginal,clientUpdateTarget);
    // Without the verified ActorRemoved getter, do not read a tick object.
    const bool tick=e.actorRemovedAddress&&install(e.playerTickAddress,playerTickObserver,playerTickOriginal,playerTickTarget);
    const auto perspective=uniqueGameSignature("? ? ? A9 FD 03 00 91 ? ? ? F9 ? ? ? F9 ? ? ? F9 00 01 3F D6 ? ? ? F9 ? ? ? F9 ? ? ? A8 20 00 1F D6 ? ? ? A9 FD 03 00 91");
    const bool view=install(perspective,perspectiveObserver,perspectiveOriginal,perspectiveTarget);
    shaderdiagnostics::record("Native world inputs","Exact-build source hooks: clientUpdate="+
        std::to_string(update)+"; localPlayerTick="+std::to_string(tick)+"; perspective="+std::to_string(view));
}
static void installRenderScopeHooks(bedrockbuild::Evidence const& e){
    if(e.status!=bedrockbuild::Status::ExactBuild)return;
    std::lock_guard lock(installMu);
    if(scopeHooksAttempted)return;scopeHooksAttempted=true;
    auto hook=[&](std::string_view signature,auto detour,auto& original,void*& target){
        auto address=uniqueGameSignature(signature);if(!address)return false;
        void* p=reinterpret_cast<void*>(address),*trampoline=nullptr;
        if(pl::memory::hook(p,reinterpret_cast<void*>(detour),&trampoline)!=0)return false;
        if(!trampoline){pl::memory::unhook(p,reinterpret_cast<void*>(detour));return false;}
        using Fn=decltype(original.load());original.store(reinterpret_cast<Fn>(trampoline),std::memory_order_release);
        target=p;return true;
    };
    const bool first=hook("? ? ? D1 ? ? ? 6D ? ? ? 6D ? ? ? 6D ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? 91 5C D0 3B D5 F4 03 00 AA",
        firstPersonObserver,firstPersonOriginal,firstPersonTarget);
    const bool hand=hook("? ? ? D1 ? ? ? FD ? ? ? 6D ? ? ? 6D ? ? ? 6D ? ? ? A9 ? ? ? F9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? 91 59 D0 3B D5",
        handObserver,handOriginal,handTarget);
    const bool actor=hook("E6 03 05 2A E5 03 04 AA E4 03 03 AA ? ? ? ? ? ? 91 ? ? ? ? ? ? ? D1 ? ? ? FD",
        actorRenderObserver,actorRenderOriginal,actorRenderTarget);
    shaderdiagnostics::record("Native render scopes","FirstPerson="+std::to_string(first)+
        " hand="+std::to_string(hand)+" actor="+std::to_string(actor)+"; same-context correlation only");
}
static void installMaterialHooks(bedrockbuild::Evidence const& evidence){
    if(evidence.status!=bedrockbuild::Status::ExactBuild)return;
    std::lock_guard lock(installMu);
    if(materialHookAttempted)return;materialHookAttempted=true;
    auto build=uniqueGameSignature("? ? ? FC ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? 91 ? ? ? D1 ? ? ? B9 48 D0 3B D5 F3 03 05 AA");
    auto block=uniqueGameSignature("? ? ? D1 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? 91 53 D0 3B D5 F9 03 05 AA");
    auto vertex=evidence.tessVertexAddress;
    // Source-backed ABI of BedrockTools GetBlockForTessellation. Do
    // not call a nonunique or unavailable native function.
    auto lookup=uniqueGameSignature("? ? ? 71 ? ? ? 54 ? ? ? 35 ? ? ? F9 ? ? ? F9 40 00 1F D6 ? ? ? F9 ? ? ? F9");
    // The alternate ELF has a unique complete two-layer dispatcher
    // at 0x10371348: layer 0 dispatches vtable +0x10, layer 1 +0x28.
    // Require the whole instruction sequence on the exact supported build
    // before allowing the secondary lookup. No alternate RVA is called.
    const auto layered=uniqueGameSignature("5F 04 00 71 A0 00 00 54 E2 00 00 35 08 00 40 F9 02 09 40 F9 40 00 1F D6 08 00 40 F9 02 15 40 F9 40 00 1F D6");
    if(layered&&layered==lookup)layeredEyeLookup.store(reinterpret_cast<GetBlockFn>(layered),std::memory_order_release);
    shaderdiagnostics::record("Native immersion",layered&&layered==lookup?
        "Verified two-layer dispatch candidate available":"Two-layer dispatch unavailable; named liquid getter only");
    std::uintptr_t plain=0;
    if(!lookup)plain=uniqueGameSignature("? ? ? D1 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? 91 56 D0 3B D5 ? ? ? F9 ? ? ? F9 ? ? ? B9 ? ? ? 79 1F 01 09 6B ? ? ? 54 ? ? ? 79 F3 03 00 AA 1F 01 09 6B ? ? ? 54 E0 03 00 91");
    if(lookup||plain){
        getBlockForLookup.store(reinterpret_cast<GetBlockFn>(lookup),std::memory_order_release);
        plainBlockForLookup.store(reinterpret_cast<GetPlainBlockFn>(plain),std::memory_order_release);
        nativematerial::registry.enableQueries(true);
    }
    shaderdiagnostics::record("Native materials","Exact-build candidates: builder="+std::to_string(bool(build))+
        "; block="+std::to_string(bool(block))+"; vertex RVA="+std::to_string(bool(vertex))+
        "; world block lookup="+std::to_string(bool(lookup||plain)));
    auto hook=[&](std::uintptr_t address,auto detour,auto& original,void*& target){
        void* trampoline=nullptr;void* p=reinterpret_cast<void*>(address);
        if(pl::memory::hook(p,reinterpret_cast<void*>(detour),&trampoline)!=0)return false;
        if(!trampoline){pl::memory::unhook(p,reinterpret_cast<void*>(detour));return false;}
        using Fn=decltype(original.load());original.store(reinterpret_cast<Fn>(trampoline),std::memory_order_release);
        target=p;return true;
    };
    const auto brightness=uniqueGameSignature("? ? ? D1 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? A9 ? ? ? 91 48 D0 3B D5 F3 03 00 AA E0 03 01 AA ? ? ? F9 F4 03 02 AA");
    const bool invalidation=brightness&&hook(brightness,brightnessObserver,brightnessOriginal,brightnessTarget);
    shaderdiagnostics::record("Native material invalidation",invalidation?"Brightness coordinator notification installed":"Brightness notification unavailable");
    if(!block||!vertex)return;
    bool ok=hook(vertex,tessVertexObserver,tessVertexOriginal,tessVertexTarget)&&
        hook(block,tessBlockObserver,tessBlockOriginal,tessBlockTarget);
    bool batch=ok&&build&&hook(build,meshBuildObserver,meshBuildOriginal,meshBuildTarget);
    shaderdiagnostics::record("Native materials",ok?(batch?"Mesher face provenance capture installed":
        "Per-block face provenance installed without builder dependency"):
        "Mesher hook unavailable; independent world lookup remains separate");
}
void setNativeDrawObserver(NativeDrawObserver observer){
    nativeDrawObserver.store(observer,std::memory_order_release);
}
bool compareExchangeNativeDrawObserver(NativeDrawObserver expected,NativeDrawObserver desired){
    return nativeDrawObserver.compare_exchange_strong(expected,desired,std::memory_order_acq_rel);
}
bool registerExternalDrawObserver(OptLeviNativeDrawCallbackV1 cb,void* user){
    if(!cb){
        if(externalCallback.load(std::memory_order_acquire)==nullptr)return true;
        if(!compareExchangeNativeDrawObserver(externalDrawObserver,nullptr))return false;
        externalCallback.store(nullptr,std::memory_order_release);
        externalUser.store(nullptr,std::memory_order_release);
        shaderdiagnostics::record("Native provider","External draw callback unregistered");
        return true;
    }
    if(externalCallback.load(std::memory_order_acquire))return false;
    if(!compareExchangeNativeDrawObserver(nullptr,externalDrawObserver))return false;
    externalUser.store(user,std::memory_order_release);
    externalCallback.store(cb,std::memory_order_release);
    shaderdiagnostics::record("Native provider","External draw callback registered (observation only)");
    return true;
}
bool install(){
    static bool attempted=false;
    std::lock_guard installLock(installMu);
    if(attempted)return hookCount.load()!=0;
    attempted=true;
    void* library=dlopen("libGLESv3.so",RTLD_NOW);
    if(!library){std::lock_guard lock(reportMu);lastReport="Native draw bridge: GLES library unavailable";shaderdiagnostics::record("Hooks",lastReport);return false;}
    glesLibrary=library;
    unsigned count=0;
    count+=hookEntry(library,coverageDrawElements,DrawElementsDirect,DrawElementsResolved,DrawElementsOriginal);
    count+=hookEntry(library,coverageDrawArrays,DrawArraysDirect,DrawArraysResolved,DrawArraysOriginal);
    count+=hookEntry(library,coverageDrawElementsInstanced,DrawElementsInstancedDirect,DrawElementsInstancedResolved,DrawElementsInstancedOriginal);
    count+=hookEntry(library,coverageDrawArraysInstanced,DrawArraysInstancedDirect,DrawArraysInstancedResolved,DrawArraysInstancedOriginal);
    count+=hookEntry(library,coverageBindFramebuffer,BindFramebufferDirect,BindFramebufferResolved,BindFramebufferOriginal);
    count+=hookEntry(library,coverageDrawRangeElements,DrawRangeElementsDirect,DrawRangeElementsResolved,DrawRangeElementsOriginal);
    count+=hookEntry(library,coverageClear,ClearDirect,ClearResolved,ClearOriginal);
    // Optional clear-buffer hooks wait for a real current GLES context.
    count+=hookEntry(library,coverageBlit,BlitDirect,BlitResolved,BlitOriginal);
    hookCount.store(count);
    std::lock_guard lock(reportMu);
    lastReport="Native GLES draw hook entrypoints: "+std::to_string(count);
    shaderdiagnostics::record("Hooks",lastReport);
    return count!=0;
}

void uninstallRenderLevelObserver(){
    cameraMailbox.clear();clientCameraMailbox.clear();
    {std::lock_guard worldLock(worldIdentityMu);
     clientWorldAuthority.store(false,std::memory_order_release);
     nativematerial::registry.worldChanged(0,0);}
    std::lock_guard lock(installMu);
    auto remove=[&](void*& target,auto detour,auto& original){
        if(target&&pl::memory::unhook(target,reinterpret_cast<void*>(detour))){
            target=nullptr;original.store(nullptr,std::memory_order_release);
        }
    };
    environmentMailbox.clear();biomeMailbox.clear();playerMailbox.clear();currentDimension.store(0,std::memory_order_release);currentRegion.store(0,std::memory_order_release);
    getBiomeForLookup.store(nullptr,std::memory_order_release);
    getBlockForLookup.store(nullptr,std::memory_order_release);
    plainBlockForLookup.store(nullptr,std::memory_order_release);
    layeredEyeLookup.store(nullptr,std::memory_order_release);
    nativematerial::registry.enableQueries(false);
    clearPerspective();
    remove(perspectiveTarget,perspectiveObserver,perspectiveOriginal);
    remove(playerTickTarget,playerTickObserver,playerTickOriginal);
    remove(clientUpdateTarget,clientUpdateObserver,clientUpdateOriginal);
    remove(firstPersonTarget,firstPersonObserver,firstPersonOriginal);
    remove(handTarget,handObserver,handOriginal);
    remove(actorRenderTarget,actorRenderObserver,actorRenderOriginal);
    remove(brightnessTarget,brightnessObserver,brightnessOriginal);
    remove(meshBuildTarget,meshBuildObserver,meshBuildOriginal);
    remove(tessBlockTarget,tessBlockObserver,tessBlockOriginal);
    remove(tessVertexTarget,tessVertexObserver,tessVertexOriginal);
    if(renderStageTarget){
        if(pl::memory::unhook(renderStageTarget,reinterpret_cast<void*>(renderStageObserver))){
            renderStageTarget=nullptr;
            renderStageOriginal.store(nullptr,std::memory_order_release);
            stageHookState=StageHookState::Pending;
            shaderdiagnostics::record("World hook","RenderStage observer uninstalled");
        }else{
            shaderdiagnostics::record("World hook","RenderStage unhook failed; keep library loaded");
        }
    }
    if(!renderLevelTarget)return;
    if(pl::memory::unhook(renderLevelTarget,reinterpret_cast<void*>(renderLevelObserver))){
        renderLevelTarget=nullptr;
        renderLevelOriginal.store(nullptr,std::memory_order_release);
        levelHookState=LevelHookState::Pending;
        shaderdiagnostics::record("World hook","RenderLevel observer uninstalled");
    }else{
        shaderdiagnostics::record("World hook","RenderLevel unhook failed; keep library loaded");
    }
}

PresentGuard::PresentGuard(){
    frame.inPresent=true;
    installContextHooks();
    // A bounded, read-only ELF inspection before considering private stages.
    // Never consult a naked RVA without matching the exact executable build.
    if(buildProbeFrames==0){
        auto evidence=bedrockbuild::inspect();
        exactBedrockBuild=evidence.status==bedrockbuild::Status::ExactBuild;
        auto report=evidence.report();
        if(report!=latestBuildEvidence){
            latestBuildEvidence=std::move(report);
            shaderdiagnostics::record("Bedrock build probe",latestBuildEvidence);
        }
        installRenderLevelObserver(evidence);
        installRenderStageObserver(evidence);
        if(captureRequested()){
            installEnvironmentHook(evidence);
            installMaterialHooks(evidence);
            installRenderScopeHooks(evidence);
        }
    }
    if(++buildProbeFrames>=180)buildProbeFrames=0;
    installBufferHooks();
    auto ctx=eglGetCurrentContext();auto surface=eglGetCurrentSurface(EGL_DRAW);
    // Record a remaining candidate for diagnostics, not as a phase barrier.
    // The default framebuffer can already contain HUD or postprocessing.
    if(frame.context==ctx&&frame.surface==surface&&frame.terrainCandidate){
        GLint current=0;glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING,&current);
        if(GLuint(current)==frame.terrainFramebuffer)describeTerrainCandidate();
    }
    const auto observationNow=std::chrono::steady_clock::now();
    if(captureRequested()&&frame.context==ctx&&frame.surface==surface&&
       frame.diagnosticCapture&&observationNow>=nextFullObservation){
        nextFullObservation=observationNow+std::chrono::seconds(2);
        std::string current="Native GLES hook entrypoints: "+std::to_string(hookCount.load())+
            "\nOuter hooked draws (all contexts, cumulative): "+std::to_string(outerDraws.load())+
            "\nDraws outside accepted context (cumulative): "+std::to_string(foreignDraws.load())+
            "\nNative draw provider: "+std::string(nativeDrawObserver.load()?"registered":"not registered")+
            "; callbacks="+std::to_string(providerDraws.load())+
            "\nPrograms observed: "+std::to_string(frame.seenCount)+
            "\nExplicit phase marker programs: "+std::to_string(frame.markerCount)+
            "\nWorld resources captured: "+std::to_string(frame.captureCount)+
            "\nTerrain candidate programs (unverified): "+std::to_string(frame.terrainPrograms.size());
        current+="\nGold Mine V2 material families (candidates):";
        for(unsigned i=0;i<frame.materialFamilies.size();++i)if(frame.materialFamilies[i])
            current+=" "+std::string(materialcontract::name(static_cast<materialcontract::Family>(i)))+"="+std::to_string(frame.materialFamilies[i]);
        current+="\nRecognized live geometry: meshes="+std::to_string(liveMeshRecognitions.load())+
            " vertex spans="+std::to_string(liveMeshVertices.load())+" triangles="+std::to_string(liveMeshTriangles.load());
        current+="\nNative actor/hand scopes: actor="+std::to_string(actorScopeCalls.load())+
            " hand="+std::to_string(handScopeCalls.load())+" matched meshes="+std::to_string(scopedMeshes.load());
        current+="\nNative material change notifications="+std::to_string(materialInvalidations.load());
        current+=coverageReport();
        current+="\n"+latestBuildEvidence;
        current+="\n"+renderLevelReport();
        current+="\n"+renderStageReport();
        current+="\nNative camera samples="+std::to_string(cameraSamples.load())+
            "; celestial samples="+std::to_string(environmentSamples.load())+
            "\nNative materials: "+nativematerial::registry.queryReport()+
            "\nNative geometry source: "+bm::mirror.report();
        current+="\nNative camera source: attempts="+std::to_string(cameraAttempts.load())+
            " noScreen="+std::to_string(cameraNoScreen.load())+" readFailed="+std::to_string(cameraReadFailures.load())+
            " clientSamples="+std::to_string(clientCameraSamples.load())+" clientReadFailed="+std::to_string(clientCameraFailures.load());
        current+="\nNative celestial source: callbacks="+std::to_string(environmentCalls.load())+
            " noCapture="+std::to_string(environmentNoCapture.load())+" noPlayer="+std::to_string(environmentNoPlayer.load())+
            " wrongDimension="+std::to_string(environmentWrongDimension.load())+
            " readFailed="+std::to_string(environmentReadFailures.load())+" invalid="+std::to_string(environmentInvalid.load());
        current+="\nNative world source: clientAuthority="+std::to_string(clientWorldAuthority.load())+
            " clientWorldSamples="+std::to_string(clientWorldSamples.load())+
            " playerTickCalls="+std::to_string(playerTickCalls.load())+" playerTickAttempts="+std::to_string(playerTickSamples.load())+
            " materialQueriesServiced="+std::to_string(materialQueriesServiced.load());
        current+="\nNative eye source: firstPersonEyes="+std::to_string(perspectiveEyeSamples.load())+
            " lightPairs="+std::to_string(nativeLightSamples.load());
        current+="\nNative source correlation: rendererMatches="+std::to_string(rendererCameraMatches.load())+
            " clientMatches="+std::to_string(clientCameraMatches.load())+
            " conflicts="+std::to_string(cameraConflicts.load())+" biomeSamples="+std::to_string(nativeBiomeSamples.load());
        current+="\nNative mesher source: builders="+std::to_string(meshBuildCalls.load())+
            " blocks="+std::to_string(tessBlockCalls.load())+" capturedVertices="+std::to_string(tessVertexCalls.load())+
            " invalidCell="+std::to_string(tessCellFailures.load())+" missingName="+std::to_string(tessNameFailures.load())+
            " acceptedBlocks="+std::to_string(tessAcceptedBlocks.load());
        current+="\n"+worldThreadCorrelation.report();
        current+="\n"+frame.geometrySurvey.report();
        if(!frame.markerCount)current+="\nNo verified OptLevi phase-marker material was observed.";
        if(!frame.firstTerrainLayout.empty())current+="\n"+frame.firstTerrainLayout;
        if(!frame.transformEvidence.empty())current+="\n"+frame.transformEvidence;
        if(!frame.firstMeshSample.empty())current+="\n"+frame.firstMeshSample;
        if(!frame.terrainEffectReport.empty())current+="\n"+frame.terrainEffectReport;
        if(!frame.programSignatures.empty())
            current+="\nObserved native shader uniforms (unclassified):"+frame.programSignatures;
        if(!frame.details.empty())current+="\n"+frame.details;
        if(!frame.drawEvidence.empty())current+="\nDraw layout evidence:"+frame.drawEvidence.substr(0,4500);
        auto order=frame.trace.report();
        if(!order.empty())current+="\nNative GL event order (not classified phases):"+order;
        { // Include zero-draw reports; missing hook coverage is evidence too.
            auto vendor=reinterpret_cast<char const*>(glGetString(GL_VENDOR));
            auto renderer=reinterpret_cast<char const*>(glGetString(GL_RENDERER));
            auto version=reinterpret_cast<char const*>(glGetString(GL_VERSION));
            current+="\nGLES vendor: "+std::string(vendor?vendor:"unknown")+
                "\nGLES renderer: "+std::string(renderer?renderer:"unknown")+
                "\nGLES version: "+std::string(version?version:"unknown");
            shaderdiagnostics::record((!frame.terrainPrograms.empty()||frame.markerCount)?
                "World candidate observation":"Unclassified draw observation",current,true);
        }
        std::lock_guard lock(reportMu);lastReport=std::move(current);
    }
    if(frame.context!=ctx||frame.surface!=surface){
        frame.firstTerrainLayout.clear();frame.firstMeshSample.clear();frame.meshSampleAttempted=false;
    }
    frame.context=ctx;frame.surface=surface;
    frame.diagnosticCapture=observationNow>=nextFullObservation;
    frame.seenCount=frame.markerCount=frame.captureCount=frame.terrainCount=0;
    frame.details.clear();frame.deferredSamplers.clear();frame.terrainPrograms.clear();frame.materialFamilies={};
    frame.nativeMeshPrograms.clear();frame.meshRecognitionAttempts=0;frame.meshRecognized={};
    frame.meshAttemptsByFamily={};frame.meshRecognitionWork={};
    frame.terrainCandidate=false;frame.terrainEffectReport.clear();
    frame.programSignatures.clear();frame.drawEvidence.clear();frame.trace.reset();
    frame.geometrySurvey.reset();
    frame.cameraMatch.reset();frame.clientCameraMatch.reset();frame.cameraPublished=false;frame.cameraAttempts=0;
    frame.worldClearSeen=false;frame.depthBoundaryAttempted=false;frame.worldClearFbo=0;frame.worldClearProgram=0;
    frame.transformEvidence.clear();frame.transformSamples=0;
}
PresentGuard::~PresentGuard(){frame.inPresent=false;}
std::string report(){std::lock_guard lock(reportMu);return lastReport;}
}

extern "C" int optlevi_set_native_draw_callback_v1(OptLeviNativeDrawCallbackV1 cb,void* user){
    return modmenu::android::shaderbridge::registerExternalDrawObserver(cb,user)?1:0;
}
