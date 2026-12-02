#pragma once
// Read-only Android game build gate for private RenderDragon research.
// All RVAs are DISABLED unless the loaded game ELF has the exact build ID
// independently documented in the supplied GodRays and Immersive Storms code.
// No trampolines, memory patching, object casts, pointer logging, or hooks.
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#if defined(__ANDROID__)
#include <link.h>
#include <elf.h>
#endif

namespace modmenu::android::shaderbridge::bedrockbuild {
inline constexpr std::array<std::uint8_t,20> researchBuildId{
    0xe9,0x6d,0xdd,0x68,0x54,0x18,0x14,0x92,0x3c,0x35,
    0x46,0x0f,0x8b,0x99,0xf2,0x7a,0x66,0xc5,0x12,0x32
};
inline constexpr std::uintptr_t renderStageRva=0x0ac18de8u;
inline constexpr std::uintptr_t renderLevelRva=0x0b7a3c80u;
inline constexpr std::uintptr_t renderMeshRva=0x0b76a3ccu;
inline constexpr std::uintptr_t materialNameRva=0x117a9438u;
// Exact-build world getters documented in the supplied Immersive Storms source.
inline constexpr std::uintptr_t clientUpdateRva=0x09b7b418u;
inline constexpr std::uintptr_t localPlayerRva=0x09b7f7b0u;
inline constexpr std::uintptr_t playerTickRva=0x0af5eb10u;
// Gold Mine V2 / Immersive Storms: identical GNU build ID and exact getter ABI.
inline constexpr std::uintptr_t actorRemovedRva=0x0fd9969cu;
inline constexpr std::uintptr_t getBiomeRva=0x1037b980u;
inline constexpr std::uintptr_t dimensionIdRva=0x0fd8344cu;
inline constexpr std::uintptr_t timeOfDayRva=0x10b3f3e8u;
inline constexpr std::uintptr_t rainLevelRva=0x10aa12acu;
inline constexpr std::uintptr_t lightningLevelRva=0x10aa1284u;
inline constexpr std::uintptr_t tessVertexRva=0x0ac2b308u;

inline std::uint32_t readLe32(const std::uint8_t* p){
    return std::uint32_t(p[0])|(std::uint32_t(p[1])<<8)|
           (std::uint32_t(p[2])<<16)|(std::uint32_t(p[3])<<24);
}
// Safe GNU PT_NOTE parser. Reject truncated or malformed notes instead of
// blindly reading the original renderer's private object pointers.
inline bool hasResearchBuildId(const std::uint8_t* data,std::size_t length){
    if(!data||length<12||length>1024*1024)return false;
    std::size_t position=0;
    while(length-position>=12){
        const auto nameSize=readLe32(data+position);
        const auto descSize=readLe32(data+position+4);
        const auto type=readLe32(data+position+8);
        position+=12;
        if(nameSize>length-position)return false;
        const std::size_t alignedName=(std::size_t(nameSize)+3u)&~std::size_t(3u);
        if(alignedName>length-position)return false;
        const auto* name=data+position;
        position+=alignedName;
        if(descSize>length-position)return false;
        const std::size_t alignedDesc=(std::size_t(descSize)+3u)&~std::size_t(3u);
        if(alignedDesc>length-position)return false;
        const auto* descriptor=data+position;
        if(type==3&&nameSize==4&&std::memcmp(name,"GNU",3)==0&&
           name[3]==0&&descSize==researchBuildId.size()&&
           std::memcmp(descriptor,researchBuildId.data(),researchBuildId.size())==0)
            return true;
        position+=alignedDesc;
    }
    return false;
}
inline bool inExecutableSegment(std::uintptr_t rva,std::uint64_t start,
                                 std::uint64_t fileSize){
    // 4-byte AArch64 instruction, backed by the file's executable segment.
    return rva%4==0&&rva>=start&&std::uint64_t(rva)-start<=fileSize&&
           fileSize>=4&&std::uint64_t(rva)-start<=fileSize-4;
}
enum class Status { NotLoaded, DifferentBuild, ExactBuild };
struct Evidence {
    Status status=Status::NotLoaded;
    bool renderStage=false,renderLevel=false,renderMesh=false,materialName=false;
    // Internal only. Never expose ASLR addresses through logs.
    std::uintptr_t verifiedRenderLevelAddress=0;
    // Observational RenderStage callback: executable-range verified only.
    std::uintptr_t verifiedRenderStageAddress=0;
    std::uintptr_t clientUpdateAddress=0,localPlayerAddress=0,dimensionIdAddress=0,playerTickAddress=0;
    std::uintptr_t actorRemovedAddress=0,getBiomeAddress=0;
    std::uintptr_t timeOfDayAddress=0,rainLevelAddress=0,lightningLevelAddress=0,tessVertexAddress=0;
    // ELF file segment sizes, not live terrain buffers or world geometry.
    std::uint64_t executableFileBytes=0,writableFileBytes=0,readOnlyFileBytes=0;
    std::uint64_t imageMemoryBytes=0;
    std::uint32_t loadSegments=0,noteSegments=0;
    std::string report() const {
        if(status==Status::NotLoaded)return "Private renderer build: libminecraftpe.so not loaded";
        if(status==Status::DifferentBuild)return
            "Private renderer build: different ELF build ID; private RVAs DISABLED";
        return "Private renderer build: exact 1.26.66.1 ELF ID matched;"
               " RenderStageRVAinExec="+std::to_string(renderStage)+
               " RenderLevelRVAinExec="+std::to_string(renderLevel)+
               " RenderMeshRVAinExec="+std::to_string(renderMesh)+
               " MaterialNameRVAinExec="+std::to_string(materialName)+
               "; ELF loadSegments="+std::to_string(loadSegments)+
               " PT_NOTE="+std::to_string(noteSegments)+
               " executableFileBytes="+std::to_string(executableFileBytes)+
               " writableFileBytes="+std::to_string(writableFileBytes)+
               " readOnlyFileBytes="+std::to_string(readOnlyFileBytes)+
               " imageMemoryBytes="+std::to_string(imageMemoryBytes)+
               "; these ELF sizes describe code/data, NOT world geometry";
    }
};
#if defined(__ANDROID__)
inline Evidence inspect(){
    Evidence result;
    dl_iterate_phdr([](dl_phdr_info* info,std::size_t,void* context)->int{
        const char* raw=info->dlpi_name?info->dlpi_name:"";
        std::string_view name(raw);
        auto slash=name.find_last_of('/');
        if(name.substr(slash==std::string_view::npos?0:slash+1)!="libminecraftpe.so")return 0;
        auto& evidence=*static_cast<Evidence*>(context);
        evidence.status=Status::DifferentBuild;
        for(std::size_t i=0;i<info->dlpi_phnum;++i){
            auto const& p=info->dlpi_phdr[i];
            if(p.p_type==PT_NOTE)++evidence.noteSegments;
            if(p.p_type!=PT_LOAD)continue;
            ++evidence.loadSegments;
            if(p.p_flags&PF_X)evidence.executableFileBytes+=p.p_filesz;
            else if(p.p_flags&PF_W)evidence.writableFileBytes+=p.p_filesz;
            else evidence.readOnlyFileBytes+=p.p_filesz;
            evidence.imageMemoryBytes+=p.p_memsz;
        }
        bool exact=false;
        for(std::size_t i=0;i<info->dlpi_phnum;++i){
            auto const& p=info->dlpi_phdr[i];
            if(p.p_type!=PT_NOTE||p.p_filesz<12||p.p_filesz>1024*1024)continue;
            const auto* notes=reinterpret_cast<const std::uint8_t*>(
                std::uintptr_t(info->dlpi_addr)+std::uintptr_t(p.p_vaddr));
            if(hasResearchBuildId(notes,std::size_t(p.p_filesz))){exact=true;break;}
        }
        if(!exact)return 1;
        evidence.status=Status::ExactBuild;
        for(std::size_t i=0;i<info->dlpi_phnum;++i){
            auto const& p=info->dlpi_phdr[i];
            if(p.p_type!=PT_LOAD||(p.p_flags&PF_X)==0)continue;
            auto in=[&](std::uintptr_t rva){
                return inExecutableSegment(rva,p.p_vaddr,p.p_filesz);
            };
            evidence.renderStage|=in(renderStageRva);
            if(in(renderStageRva))
                evidence.verifiedRenderStageAddress=
                    std::uintptr_t(info->dlpi_addr)+renderStageRva;
            evidence.renderLevel|=in(renderLevelRva);
            if(in(renderLevelRva))
                evidence.verifiedRenderLevelAddress=
                    std::uintptr_t(info->dlpi_addr)+renderLevelRva;
            auto address=[&](std::uintptr_t rva,std::uintptr_t& dst){
                if(in(rva))dst=std::uintptr_t(info->dlpi_addr)+rva;
            };
            address(clientUpdateRva,evidence.clientUpdateAddress);
            address(localPlayerRva,evidence.localPlayerAddress);
            address(playerTickRva,evidence.playerTickAddress);
            address(actorRemovedRva,evidence.actorRemovedAddress);
            address(getBiomeRva,evidence.getBiomeAddress);
            address(dimensionIdRva,evidence.dimensionIdAddress);
            address(timeOfDayRva,evidence.timeOfDayAddress);
            address(rainLevelRva,evidence.rainLevelAddress);
            address(lightningLevelRva,evidence.lightningLevelAddress);
            address(tessVertexRva,evidence.tessVertexAddress);
            evidence.renderMesh|=in(renderMeshRva);
            evidence.materialName|=in(materialNameRva);
        }
        return 1;
    },&result);
    return result;
}
#else
inline Evidence inspect(){return {};}
#endif
}
