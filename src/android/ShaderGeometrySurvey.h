#pragma once
// Bounded, sampling-only evidence about *actual* GLES draws. It never infers
// block identities or Minecraft phases, replays geometry, or mutates GL state.
// An extra 24 initial and <=72 periodic GL samples per frame bound overhead.
#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <string>
namespace modmenu::android::shaderbridge {
struct GpuDrawSample {
    std::uint32_t program=0,framebuffer=0,vao=0,elementBuffer=0,mode=0;
    // depthTest, depthWrite, blend, cull, scissor, stencil, terrainSignature,
    // indexed, exact-build RenderLevel scope (bit 8), RenderStage scope
    // (bit 9). Both are observations, NEVER opaque/deferred phase ownership.
    std::uint32_t flags=0;
    std::int32_t count=0,instances=1;
    std::uint64_t indexOffset=0;
    // Full viewport and scissor extents must be observed separately:
    // the bit indicating GL_SCISSOR_TEST doesn't identify its rectangle.
    std::array<std::int32_t,4> viewport{},scissor{};
};
class GeometrySurvey {
    static constexpr unsigned maxGroups_=24,maxSamples_=96;
    struct Group {
        GpuDrawSample sample{};
        std::uint64_t firstDraw=0,lastDraw=0;
        unsigned samples=0;
        int minCount=0,maxCount=0,maxInstances=0;
        std::uint32_t lastElementBuffer=0;
        std::uint64_t lastIndexOffset=0;
        std::array<std::int32_t,4> lastViewport{},lastScissor{};
        unsigned viewportChanges=0,scissorChanges=0;
    };
    std::array<Group,maxGroups_> groups_{};
    std::uint64_t draws_=0;
    // Submitted primitives are NOT unique/visible triangles or world blocks.
    struct Totals {
        std::uint64_t calls=0,indexed=0,triangleCalls=0,triangles=0,
            verticesOrIndices=0,unsupportedTopology=0;
    };
    std::array<Totals,2> totals_{}; // [0] outside, [1] inside RenderLevel
    unsigned sampled_=0,groupsUsed_=0,omitted_=0;
    static void add(std::uint64_t& value,std::uint64_t next){
        constexpr auto max=std::numeric_limits<std::uint64_t>::max();
        value=next>max-value?max:value+next;
    }
    static std::uint64_t multiply(std::uint64_t a,std::uint64_t b){
        constexpr auto max=std::numeric_limits<std::uint64_t>::max();
        return b&&a>max/b?max:a*b;
    }
public:
    // Called on every accepted native draw, without GL calls or allocations.
    bool shouldSample(std::uint32_t mode=0,std::int32_t count=0,
                      std::int32_t instances=1,bool indexed=false,bool inRenderLevel=false){
        // Count each accepted outer GLES draw without GL calls or allocations.
        if(draws_<UINT64_MAX)++draws_;
        auto& v=totals_[inRenderLevel?1:0];
        add(v.calls,1);
        if(indexed)add(v.indexed,1);
        if(count>0&&instances>0){
            auto submitted=multiply(std::uint64_t(count),std::uint64_t(instances));
            add(v.verticesOrIndices,submitted);
            std::uint64_t tris=0;
            if(mode==4u)tris=std::uint64_t(count)/3u; // GL_TRIANGLES
            else if(mode==5u||mode==6u) // GL_TRIANGLE_STRIP/FAN
                tris=count>=3?std::uint64_t(count)-2u:0;
            else add(v.unsupportedTopology,1);
            if(mode>=4u&&mode<=6u){
                add(v.triangleCalls,1);
                add(v.triangles,multiply(tris,std::uint64_t(instances)));
            }
        }
        if(sampled_>=maxSamples_)return false;
        return draws_<=24||(draws_%256==0);
    }
    void observe(GpuDrawSample const& sample){
        if(sampled_>=maxSamples_)return;
        ++sampled_;
        for(unsigned i=0;i<groupsUsed_;++i){
            auto& g=groups_[i];
            if(g.sample.program==sample.program&&
               g.sample.framebuffer==sample.framebuffer&&
               g.sample.mode==sample.mode&&g.sample.flags==sample.flags){
                ++g.samples;g.lastDraw=draws_;
                g.minCount=std::min(g.minCount,sample.count);
                g.maxCount=std::max(g.maxCount,sample.count);
                g.maxInstances=std::max(g.maxInstances,sample.instances);
                g.lastElementBuffer=sample.elementBuffer;
                g.lastIndexOffset=sample.indexOffset;
                if(g.lastViewport!=sample.viewport)++g.viewportChanges;
                if(g.lastScissor!=sample.scissor)++g.scissorChanges;
                g.lastViewport=sample.viewport;
                g.lastScissor=sample.scissor;
                return;
            }
        }
        if(groupsUsed_>=maxGroups_){++omitted_;return;}
        auto& g=groups_[groupsUsed_++];
        g.sample=sample;g.samples=1;
        g.firstDraw=g.lastDraw=draws_;
        g.minCount=g.maxCount=sample.count;
        g.maxInstances=sample.instances;
        g.lastElementBuffer=sample.elementBuffer;
        g.lastIndexOffset=sample.indexOffset;
        g.lastViewport=sample.viewport;
        g.lastScissor=sample.scissor;
    }
    std::uint64_t drawCount() const{return draws_;}
    unsigned sampleCount() const{return sampled_;}
    void reset(){draws_=0;sampled_=groupsUsed_=omitted_=0;groups_={};totals_={};}
    std::string report() const {
        auto rect=[](std::array<std::int32_t,4> const& value){
            return std::to_string(value[0])+","+std::to_string(value[1])+","+
                std::to_string(value[2])+","+std::to_string(value[3]);
        };
        std::string out="Native GPU geometry census (sampled, unclassified; no block or phase guarantee):";
        out+="\n  outerDraws="+std::to_string(draws_)+
             " samples="+std::to_string(sampled_)+
             " groups="+std::to_string(groupsUsed_)+
             " droppedGroups="+std::to_string(omitted_)+
             " schedule=first24+every256 cap96";
        for(unsigned scope=0;scope<2;++scope){
            auto const& v=totals_[scope];
            out+="\n  submitted_"+std::string(scope?"inside_RenderLevel":"outside_RenderLevel")+
                 " draws="+std::to_string(v.calls)+
                 " indexedDraws="+std::to_string(v.indexed)+
                 " triangleModeDraws="+std::to_string(v.triangleCalls)+
                 " triangleInstances="+std::to_string(v.triangles)+
                 " submittedVerticesOrIndices="+std::to_string(v.verticesOrIndices)+
                 " otherTopologyDraws="+std::to_string(v.unsupportedTopology);
        }
        out+="\n  NOTE: submitted triangles are not unique or visible geometry;"
              " no block IDs or hidden-world vertices inferred";
        std::array<unsigned,maxGroups_> order{};
        for(unsigned i=0;i<groupsUsed_;++i)order[i]=i;
        std::sort(order.begin(),order.begin()+groupsUsed_,[&](unsigned a,unsigned b){
            if(groups_[a].samples!=groups_[b].samples)return groups_[a].samples>groups_[b].samples;
            return groups_[a].firstDraw<groups_[b].firstDraw;
        });
        for(unsigned rank=0;rank<std::min(groupsUsed_,12u);++rank){
            auto const& g=groups_[order[rank]];
            auto const& x=g.sample;
            out+="\n  group="+std::to_string(rank+1)+
                 " program="+std::to_string(x.program)+
                 " FBO="+std::to_string(x.framebuffer)+
                 " VAO="+std::to_string(x.vao)+
                 " EBO="+std::to_string(x.elementBuffer)+
                 " mode="+std::to_string(x.mode)+
                 " flags="+std::to_string(x.flags)+
                 " renderLevelScope="+std::string((x.flags&256u)?"inside":"outside")+
                 " renderStageScope="+std::string((x.flags&512u)?"inside":"outside")+
                 " samples="+std::to_string(g.samples)+
                 " drawRange="+std::to_string(g.firstDraw)+"-"+std::to_string(g.lastDraw)+
                 " countRange="+std::to_string(g.minCount)+"-"+std::to_string(g.maxCount)+
                 " maxInstances="+std::to_string(g.maxInstances)+
                 " indexOffset="+std::to_string(x.indexOffset)+"-"+std::to_string(g.lastIndexOffset)+
                 " EBOlast="+std::to_string(g.lastElementBuffer)+
                 " viewport="+rect(x.viewport)+
                 " viewportLast="+rect(g.lastViewport)+
                 " viewportChanges="+std::to_string(g.viewportChanges)+
                 " scissor="+rect(x.scissor)+
                 " scissorLast="+rect(g.lastScissor)+
                 " scissorChanges="+std::to_string(g.scissorChanges);
        }
        return out;
    }
};
}
