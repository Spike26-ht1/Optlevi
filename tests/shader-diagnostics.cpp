#include "ShaderDiagnostics.h"
#include "ShaderHookTrace.h"
#include "ShaderGeometrySurvey.h"
#include "ShaderWorldThreadCorrelation.h"
#include "ShaderBedrockBuildProbe.h"
#include "ShaderCameraMath.h"
#include "ShaderNativeMeshSample.h"
#include "ShaderNativeCameraBridge.h"
#include "ShaderNativePlayerBridge.h"
#include "ShaderNativeMaterialBridge.h"
#include "ShaderNativeMaterialContract.h"
#include "ShaderNativeSurface.h"
#include "ShaderLiveMesh.h"
#include "ShaderAsyncCommands.h"
#include "ShaderMeshMapping.h"
#include "ShaderPackUniforms.h"
#include "ShaderReplayBudget.h"
#include "ShaderNativeBufferMirror.h"
#include <cassert>
#include <iostream>
#include <thread>
int main(){
    using namespace modmenu::android::shaderdiagnostics;
    {
        namespace eye=modmenu::android::shaderbridge::eyeinputs;
        auto start=eye::Clock::now();eye::Smoother smooth;
        auto a=smooth.update(1,{0,15},10,start);
        assert(a&&(*a)[0]==0&&(*a)[1]==240);
        auto b=smooth.update(1,{15,0},10,start+std::chrono::seconds(1));
        assert(b&&(*b)[0]==120&&(*b)[1]==120);
        auto c=smooth.update(2,{15,0},10,start+std::chrono::milliseconds(1100));
        assert(c&&(*c)[0]==240&&(*c)[1]==0);
        assert(!smooth.update(2,{16,0},10,start));
        eye::Sample s;s.world=2;s.camera={4,5,6};s.eye=eye::Vec{1,2,3};
        assert(eye::matches(s,2,s.camera)&&!eye::matches(s,3,s.camera));
        auto relative=eye::relative(s,s.camera);assert(relative&&(*relative)[0]==3);
        assert(eye::immersion(1,"minecraft:water","minecraft:air")==1);
        assert(eye::immersion(1,"minecraft:lava","minecraft:lava")==2);
        assert(eye::immersion(0,"minecraft:air","minecraft:air")==0);
        assert(!eye::immersion(0,"minecraft:water","minecraft:water"));
        assert(!eye::immersion(1,"minecraft:air","minecraft:stone"));
        assert(eye::immersionFromLayers(1,"minecraft:water","minecraft:air")==1);
        assert(eye::immersionFromLayers(1,"minecraft:oak_stairs","minecraft:water")==1);
        assert(eye::immersionFromLayers(1,"minecraft:lava","minecraft:air")==2);
        assert(eye::immersionFromLayers(0,"minecraft:air","minecraft:air")==0);
        assert(!eye::immersionFromLayers(1,"minecraft:water","minecraft:lava"));
        assert(!eye::immersionFromLayers(0,"minecraft:air",""));
        namespace player=modmenu::android::shaderbridge::nativeplayer;
        player::Effects e;e.observed=true;
        assert(player::blindnessStrength(e)==0.0f);
        assert(player::classify(15,10,e)&&player::blindnessStrength(e)==0.5f);
        assert(player::classify(15,-1,e)&&player::blindnessStrength(e)==1.0f);
    }
    {
        using namespace modmenu::android::shaderbridge::nativematerial;
        Registry cache;assert(cache.activeGeneration()==0);
        cache.worldChanged(10,20);auto world=cache.activeGeneration();assert(world!=0);
        auto revision=cache.meshRevision();
        assert(cache.invalidateNeighborhood({0,0,0}));
        assert(cache.meshRevision()!=revision&&cache.activeGeneration()==world);
        cache.worldChanged(0,0);assert(cache.activeGeneration()==0);
        assert(!cache.invalidateNeighborhood({0,0,0}));
    }
    {
        namespace ac=modmenu::android::shaderworld::asynccommands;
        ac::Mailbox mailbox;
        {
            ac::Mailbox abandoned;
            auto now=ac::Mailbox::Clock::now();
            std::uint64_t old=0,other=0,fresh=0;
            for(unsigned i=0;i<3;++i)assert(abandoned.begin(7,{0,0,1,0,0},old,now));
            assert(!abandoned.begin(7,{0,0,1,0,0},other,now));
            assert(abandoned.begin(8,{0,0,1,0,0},fresh,now));
            assert(!abandoned.cancel(old));
            assert(abandoned.begin(8,{0,0,1,0,0},other,now+std::chrono::seconds(6)));
            assert(!abandoned.cancel(fresh));
        }
        std::uint64_t ticket=0;
        assert(mailbox.begin(7,{0,0,2,1,0},ticket));
        assert(!mailbox.close(ticket)&&!mailbox.take(ticket,7));
        OptLeviAsyncFrameInputsV1 inputs{};
        inputs.struct_size=sizeof(inputs);inputs.eye[1]=64;
        for(unsigned i=0;i<16;i+=5)inputs.view[i]=1;
        const float proj[]={1,0,0,0,0,1,0,0,0,0,-101.f/99.f,-1,0,0,-200.f/99.f,0};
        std::copy_n(proj,16,inputs.projection);
        char biome[]="minecraft:plains";inputs.native_biome=biome;
        char uniformName[]="rainStrength";
        OptLeviUniformV1 uniform{};uniform.name=uniformName;uniform.gl_type=0x1406;uniform.floats[0]=0.25f;
        inputs.uniform_count=1;inputs.uniforms=&uniform;
        assert(mailbox.setInputs(ticket,inputs));
        assert(!mailbox.setInputs(ticket,inputs));
        biome[0]='X';uniformName[0]='X';uniform.floats[0]=0;
        char name[]="gbuffers_entities";
        OptLeviSurfaceVertexV1 semantic{};semantic.block_light=9;
        OptLeviBoundSurfaceV1 bound{};bound.struct_size=sizeof(bound);
        bound.attributes=OPTLEVI_SURFACE_POSITION|OPTLEVI_SURFACE_LIGHT;
        bound.semantic_vertices=&semantic;bound.semantic_count=1;
        OptLeviAsyncCommandV1 command{sizeof(command),2,OPTLEVI_ASYNC_BOUND_SURFACE,1,101,20,name,&bound};
        std::thread producer([&]{
            assert(mailbox.record(ticket,command));
            assert(!mailbox.record(ticket,command));
            command.sequence=0;command.command_id=102;assert(mailbox.record(ticket,command));
            command.phase=3;command.command_id=103;assert(mailbox.record(ticket,command));
            assert(mailbox.close(ticket));
        });producer.join();
        name[0]='X';semantic.block_light=0;
        auto frame=mailbox.take(ticket,7);assert(frame&&!mailbox.take(ticket,7));
        assert(frame->inputs&&frame->inputs->biome=="minecraft:plains"&&frame->inputs->eye[1]==64);
        assert(frame->inputs->uniforms[0].name=="rainStrength"&&frame->inputs->uniforms[0].value.floats[0]==0.25f);
        auto* c=frame->claim(103,20,OPTLEVI_ASYNC_BOUND_SURFACE);
        assert(c&&c->phase==3&&c->program=="gbuffers_entities"&&c->bound->semantics[0].block_light==9);
        assert(!frame->claim(103,20,OPTLEVI_ASYNC_BOUND_SURFACE));
        assert(!frame->claim(101,21,OPTLEVI_ASYNC_BOUND_SURFACE));
        assert(frame->claim(101,20,OPTLEVI_ASYNC_BOUND_SURFACE));
        assert(!frame->complete());
        assert(frame->claim(102,20,OPTLEVI_ASYNC_BOUND_SURFACE)&&frame->complete());
        assert(mailbox.begin(7,{0,0,1,0,0},ticket));
        command.phase=2;command.sequence=0;assert(mailbox.record(ticket,command)&&mailbox.close(ticket));
        assert(!mailbox.take(ticket,8));
        // Producer's packed block-state data is copied before it goes away.
        assert(mailbox.begin(7,{0,0,1,0,0},ticket));
        char block[]="minecraft:oak_log",key[]="axis",value[]="y";
        OptLeviPropertyV1 property{key,value};
        OptLeviFaceV1 face{block,&property,1,{0.5f,0.5f,0.5f}};
        OptLeviPackedDrawV1 packed{};packed.struct_size=sizeof(packed);packed.batch_key=1;packed.revision=2;
        packed.faces=&face;packed.face_count=1;
        OptLeviAsyncCommandV1 terrain{sizeof(terrain),2,OPTLEVI_ASYNC_BOUND_PACKED,0,104,2,"gbuffers_terrain",nullptr,&packed};
        assert(mailbox.record(ticket,terrain)&&mailbox.close(ticket));
        block[0]='X';value[0]='x';
        auto terrainFrame=mailbox.take(ticket,7);assert(terrainFrame);
        auto* t=terrainFrame->claim(104,2,OPTLEVI_ASYNC_BOUND_PACKED);assert(t&&t->packed);
        assert(t->packed->faces[0].block=="minecraft:oak_log"&&t->packed->faces[0].states[0].second=="y");
    }
    {
        namespace rs=modmenu::android::shaderbridge::renderscope;
        using Family=modmenu::android::shaderbridge::materialcontract::Family;
        assert(rs::correlate(7,Family::Actor)==rs::Role::Unknown);
        {
            rs::Guard first(rs::Role::Hand,2,7);
            assert(rs::correlate(7,Family::HandCandidate)==rs::Role::Hand);
            assert(rs::correlate(8,Family::Actor)==rs::Role::Unknown);
            assert(rs::correlate(7,Family::Terrain)==rs::Role::Unknown);
            {rs::Guard nested(rs::Role::Actor,2,7);assert(rs::correlate(7,Family::Actor)==rs::Role::Hand);}
            {rs::Guard unrelated(rs::Role::Actor,3,7);assert(rs::correlate(7,Family::Actor)==rs::Role::Actor);}
            std::thread worker([]{assert(rs::correlate(7,Family::Actor)==rs::Role::Unknown);});worker.join();
        }
        assert(rs::correlate(7,Family::HandCandidate)==rs::Role::Unknown);
    }
    {
        namespace lm=modmenu::android::shaderbridge::livemesh;
        struct V {float pos[3];unsigned char color[4];};
        V v[3]={{{0,0,0},{255,0,0,255}},{{1,0,0},{0,255,0,255}},{{0,1,0},{0,0,255,255}}};
        std::uint16_t idx[]={1,2,3};
        lm::Draw draw;draw.count=3;draw.indexType=lm::UShort;draw.elementBuffer=2;draw.baseVertex=-1;
        draw.attributes={{"a_position",1,lm::Float,3,0,sizeof(V),false,false},
            {"a_color0",1,lm::UByte,4,12,sizeof(V),true,false}};
        unsigned reads=0;
        auto reader=[&](unsigned buffer,std::size_t offset,std::size_t length,std::vector<unsigned char>& data){
            auto* p=buffer==1?reinterpret_cast<unsigned char*>(v):reinterpret_cast<unsigned char*>(idx);
            auto size=buffer==1?sizeof(v):sizeof(idx);
            if(buffer>2||!buffer||offset>size||length>size-offset)return false;
            data.assign(p+offset,p+offset+length);++reads;return true;
        };
        lm::Mesh mesh;std::string error;
        assert(lm::decode(draw,reader,mesh,error)&&reads==2);
        assert(mesh.vertexCount()==3&&mesh.indices==std::vector<std::uint32_t>({0,1,2}));
        assert(mesh.find("a_position")->values[1][0]==1.0);
        assert(mesh.find("a_color0")->values[1][1]==1.0);
        auto hash=mesh.contentHash;v[1].pos[0]=2;
        assert(lm::decode(draw,reader,mesh,error)&&mesh.contentHash!=hash);
        idx[0]=0;assert(!lm::decode(draw,reader,mesh,error));
        idx[0]=1;draw.indexType=0;draw.baseVertex=0;draw.elementBuffer=0;
        assert(lm::decode(draw,reader,mesh,error));
        // Divisor 2 advances the instance stream only every two draws.
        draw.instances=4;draw.attributes.push_back({"i_data0",1,lm::Float,3,0,sizeof(V),false,false,2});
        assert(lm::decode(draw,reader,mesh,error)&&mesh.instances==4&&mesh.vertexCount()==3);
        auto* instance=mesh.find("i_data0");assert(instance&&instance->values.size()==2);
        assert((*mesh.value(*instance,0,0))[0]==0&&(*mesh.value(*instance,2,1))[0]==0);
        assert((*mesh.value(*instance,0,2))[0]==2&&(*mesh.value(*instance,2,3))[0]==2);
        assert(!mesh.value(*instance,0,4));
        // Feed the recognized native vertex/color data into the surface
        // mapper, preserving instance selection and explicit semantic flags.
        namespace sw=modmenu::android::shaderworld;
        OptLeviBoundSurfaceV1 contract{};
        contract.struct_size=sizeof(contract);contract.attributes=OPTLEVI_SURFACE_POSITION|OPTLEVI_SURFACE_COLOR;
        contract.uv_scale_offset[0]=contract.uv_scale_offset[1]=1;
        std::vector<OptLeviSurfaceVertexV1> surfaceVertices;std::vector<std::uint32_t> surfaceIndices;
        assert(sw::surface::fromLive(mesh,contract,2,surfaceVertices,surfaceIndices,error));
        assert(surfaceVertices.size()==3&&surfaceVertices[1].position[0]==2&&surfaceVertices[1].color[1]==1);
        contract.attributes|=OPTLEVI_SURFACE_LIGHT;
        assert(!sw::surface::fromLive(mesh,contract,2,surfaceVertices,surfaceIndices,error));
        std::vector<OptLeviSurfaceVertexV1> semantics(12);
        semantics[7].block_light=9;semantics[7].sky_light=14;
        contract.semantic_vertices=semantics.data();contract.semantic_count=12;
        assert(sw::surface::fromLive(mesh,contract,2,surfaceVertices,surfaceIndices,error));
        assert(surfaceVertices[1].block_light==9&&surfaceVertices[1].sky_light==14);
        // Compiled vanilla instance rows carry translation in their w fields.
        lm::Mesh rowMesh;rowMesh.vertices=3;rowMesh.instances=2;
        for(unsigned i=0;i<3;++i){
            lm::Stream stream;stream.layout.name="i_data"+std::to_string(i+1);
            stream.layout.components=4;stream.layout.divisor=1;
            std::array<double,4> a{};a[i]=1;auto b=a;b[3]=double(i+4);
            stream.values={a,b};rowMesh.streams.push_back(stream);
        }
        modmenu::android::shaderbridge::camera::Matrix matrix{};
        assert(sw::surface::instanceRows(rowMesh,1,matrix));
        assert(matrix[12]==4&&matrix[13]==5&&matrix[14]==6&&matrix[15]==1);
        rowMesh.streams.pop_back();assert(!sw::surface::instanceRows(rowMesh,1,matrix));
        draw.attributes.pop_back();draw.instances=1025;assert(!lm::decode(draw,reader,mesh,error));
        draw.instances=1;v[1].pos[0]=std::numeric_limits<float>::infinity();
        assert(!lm::decode(draw,reader,mesh,error));
    }
    {
        namespace sw=modmenu::android::shaderworld;
        OptLeviSurfaceVertexV1 vertices[3]{};
        vertices[1].position[0]=1;vertices[2].position[1]=1;
        for(auto& v:vertices){v.normal[2]=1;v.block_light=7;v.sky_light=15;}
        const std::uint32_t indices[]={0,1,2};
        OptLeviSurfaceDrawV1 draw{};
        draw.struct_size=sizeof(draw);draw.attributes=OPTLEVI_SURFACE_POSITION|OPTLEVI_SURFACE_NORMAL|OPTLEVI_SURFACE_LIGHT;
        draw.vertices=vertices;draw.vertex_count=3;draw.indices=indices;draw.index_count=3;
        for(unsigned i:{0u,5u,10u,15u})draw.model[i]=1;
        draw.model[12]=4;
        float bone[16]{};for(unsigned i:{0u,5u,10u,15u})bone[i]=1;bone[13]=2;
        draw.bones=bone;draw.bone_count=1;
        std::vector<sw::mesh::JavaVertex> mapped;std::vector<std::uint32_t> topology;std::string error;
        assert(sw::surface::map(draw,draw.attributes,mapped,topology,error));
        assert((mapped[1].position==sw::mesh::V4{5,2,0,1}));
        assert((mapped[1].normal==sw::mesh::V3{0,0,1}));
        assert(mapped[0].uv1[0]==120.0f/256&&mapped[0].uv1[1]==248.0f/256);
        assert(!sw::surface::map(draw,draw.attributes|OPTLEVI_SURFACE_ENTITY,mapped,topology,error));
        vertices[0].bone_index=1;
        assert(!sw::surface::map(draw,draw.attributes,mapped,topology,error));
    }
    {
        namespace mc=modmenu::android::shaderbridge::materialcontract;
        mc::Reflection terrain{{"u_model[0]","u_view","u_proj","MeshContext","s_MatTexture","s_LightMapTexture"},
            {"a_position","a_color0","a_texcoord0","a_texcoord1"}};
        assert(mc::classify(terrain)==mc::Family::Terrain);
        terrain.attributes.pop_back();assert(mc::classify(terrain)==mc::Family::Unknown);
        mc::Reflection actor{{"Bones[0]","TileLightColor","s_MatTexture"},{"a_position","a_indices","a_normal"}};
        assert(mc::classify(actor)==mc::Family::Actor);
        mc::Reflection hand{{"TileLightColor","OverlayColor","s_MatTexture"},{"a_position","a_normal"}};
        assert(mc::classify(hand)==mc::Family::HandCandidate);
        mc::Reflection sky{{"SkyColor","FogColor","u_viewProj"},{"a_position"}};
        assert(mc::classify(sky)==mc::Family::Sky);
        mc::Reflection weather{{"UVOffsetAndScale","PositionBaseOffset","PositionForwardOffset","Dimensions"},{"a_position"}};
        assert(mc::classify(weather)==mc::Family::Weather);
        assert(mc::modelElement("u_model[0]",4)&&mc::modelElement("u_model",1));
        assert(!mc::modelElement("u_view",4)&&!mc::modelElement("u_model[0]",5));
    }
    {
        namespace player=modmenu::android::shaderbridge::nativeplayer;
        player::Effects e;e.dimension=42;
        assert(player::classify(15,0,e)&&!e.blindness);
        assert(player::classify(15,100,e)&&e.blindness&&e.fullBlindness);
        assert(player::classify(16,-1,e)&&e.nightVision&&e.fullNightVision);
        assert(player::classify(26,30,e)&&e.conduit);
        assert(player::classify(30,10,e)&&e.darkness);
        assert(!player::classify(0,1,e)&&!player::classify(38,1,e)&&!player::classify(16,-2,e));
        player::Mailbox mailbox;mailbox.publish(e);
        assert(!mailbox.latest(43));
        auto copy=mailbox.latest(42);assert(copy&&copy->nightVision&&!copy->observed);
        mailbox.clear();assert(!mailbox.latest(42));
    }
    {
        namespace bm=modmenu::android::shaderbridge::buffermirror;
        bm::Mirror mirror;mirror.configure(true);mirror.beginFrame(1,true);
        {
            bm::Mirror source;source.configure(true);source.beginFrame(1,true);
            const unsigned char bytes[]={1,2,3,4};
            source.allocation(1,1,4,bytes);source.allocation(1,2,4,bytes);
            bm::ReadSet capture(source,1);std::vector<unsigned char> part;
            assert(capture.read(1,0,2,part));
            source.update(1,2,0,1,bytes); // unrelated buffer
            assert(capture.read(1,2,2,part)&&capture.complete());
            source.update(1,1,0,1,bytes); // used buffer
            assert(!capture.complete()&&!capture.read(1,0,1,part));
        }
        unsigned char first[]={1,2,3,4},next[]={9,8};
        std::vector<unsigned char> out;
        mirror.allocation(1,7,4,first);
        assert(mirror.read(1,7,1,2,out)&&out==std::vector<unsigned char>({2,3}));
        auto old=mirror.ticket(1,7);
        mirror.update(1,7,1,2,next);
        assert(!mirror.complete(old,first,4));
        assert(mirror.read(1,7,0,4,out)&&out==std::vector<unsigned char>({1,9,8,4}));
        auto stale=mirror.ticket(1,7);
        mirror.invalidate(7);assert(!mirror.read(1,7,0,1,out)&&!mirror.current(stale));
        auto staged=mirror.ticket(1,7);assert(mirror.complete(staged,first,4));
        mirror.taint(7);assert(!mirror.read(1,7,0,1,out)&&!mirror.ticket(1,7).id);
        mirror.deleted(2,7);assert(!mirror.ticket(1,7).id);
        mirror.deleted(1,7);assert(mirror.ticket(1,7).id);
        mirror.allocation(1,7,4,first);mirror.allocation(2,7,4,next);
        assert(!mirror.read(1,7,0,1,out));
        auto beforeContext=mirror.ticket(1,7);mirror.beginFrame(2,true);
        assert(!mirror.current(beforeContext)&&!mirror.read(2,7,0,1,out));
        mirror.beginFrame(2,false);assert(!mirror.active());
    }
    {
        namespace rb=modmenu::android::shaderbridge::replaybudget;
        rb::FrameBudget budget;
        for(unsigned i=0;i<4;++i)assert(budget.reserve(16384)==512);
        assert(budget.reserve(1)==0&&budget.faces==2048&&budget.limited);
        rb::FrameBudget timed;
        assert(timed.reserve(1)==1);
        timed.add(std::chrono::milliseconds(25));
        assert(timed.reserve(1)==0&&timed.slow());
    }
    {
        namespace nc=modmenu::android::shaderbridge::nativecamera;
        namespace cu=modmenu::android::shaderworld::custom;
        assert(nc::biomeSymbol("minecraft:ice_plains")=="BIOME_SNOWY_PLAINS");
        assert(nc::biomeSymbol("mesa")=="BIOME_BADLANDS");
        assert(nc::biomeSymbol("minecraft:plains")=="BIOME_PLAINS");
        assert(nc::biomeSymbol("addon:desert").empty());
        assert(nc::biomeSymbol("unknown").empty());
        std::vector<cu::Rule> rules;std::string error;
        assert(cu::parse("uniform.float.isHot=if(in(biome, BIOME_DESERT, BIOME_BADLANDS), 1, 0)\n",rules,error));
        cu::Smooth previous;
        auto eval=[&](std::string const& biome){
            cu::Evaluation e{rules,[&](std::string const& key)->cu::Number{
                auto symbol=nc::biomeSymbol(biome);
                if(!symbol.empty()&&key.rfind("biome-match:",0)==0)return key.substr(12)==symbol?1.0:0.0;
                return {};
            },previous,0};
            return e.get("isHot");
        };
        assert(eval("mesa")==1.0);
        assert(eval("plains")==0.0);
        assert(!eval("addon:desert"));
    }
    Journal j;
    j.add("world","candidate A",true);
    j.add("world","candidate B",true);
    j.add("World candidate observation","terrain-layout",true);
    j.add("status","missing provider");
    j.add("status","missing provider");
    auto s=j.snapshot();
    assert(s.find("candidate A")!=std::string::npos);
    assert(s.find("candidate B")==std::string::npos);
    assert(s.find("missing provider")==s.rfind("missing provider"));
    // A maximum-size observation must not evict the last shader failure.
    Journal retained;retained.add("Shader request","BSL diagnostic");
    retained.add("Runtime waiting/error","missing native provider");
    retained.add("World candidate observation",std::string(Journal::maxEntry,'x'),true);
    retained.add("Unclassified draw observation",std::string(Journal::maxEntry,'y'),true);
    auto evidence=retained.snapshot();
    assert(evidence.find("Shader request: BSL diagnostic")!=std::string::npos);
    assert(evidence.find("Runtime waiting/error: missing native provider")!=std::string::npos);
    assert(evidence.find("Shader request:")<evidence.find("World candidate observation:"));
    std::thread a([&]{for(int i=0;i<100;++i)j.add("A",std::to_string(i)+std::string(4000,'a'));});
    std::thread b([&]{for(int i=0;i<100;++i)j.add("B",std::to_string(i)+std::string(4000,'b'));});
    a.join();b.join();
    s=j.snapshot();assert(s.size()<Journal::maxBytes+Journal::maxEntry+256);
    assert(s.find("terrain-layout")!=std::string::npos);
    assert(s.find("A: 99")!=std::string::npos||s.find("B: 99")!=std::string::npos);
    namespace fs=std::filesystem;
    auto dir=fs::temp_directory_path()/("optlevi-log-test-"+std::to_string(
        std::chrono::steady_clock::now().time_since_epoch().count()));
    auto read=[](fs::path const& p){
        std::ifstream in(p,std::ios::binary);
        return std::string(std::istreambuf_iterator<char>(in),{});
    };
    std::string error;
    Journal first;first.add("Lifecycle","first session");
    MediaLogWriter writer;
    assert(writer.save(dir,first,error));
    assert(read(dir/"latest.log").find("first session")!=std::string::npos);
    assert(!fs::exists(dir/"latest.log.tmp"));
    first.add("status","world input missing");
    assert(writer.save(dir,first,error));
    assert(read(dir/"latest.log").find("world input missing")!=std::string::npos);
    assert(!fs::exists(dir/"previous.log"));
    auto before=read(dir/"latest.log");
    Journal second;second.add("Lifecycle","second session");
    MediaLogWriter next;
    assert(next.save(dir,second,error));
    assert(read(dir/"previous.log")==before);
    assert(read(dir/"latest.log").find("second session")!=std::string::npos);
    // A blocked temporary path must not destroy the last good log.
    auto good=read(dir/"latest.log");fs::create_directory(dir/"latest.log.tmp");
    second.add("status","new sample");
    assert(!next.save(dir,second,error));
    assert(read(dir/"latest.log")==good);
    fs::remove_all(dir);
    using namespace modmenu::android::shaderbridge;
    {
        auto pair=eyeinputs::decodePair(0x030f);
        assert(pair&&pair->block==3&&pair->sky==15);
        assert((pair->java()==std::array<int,2>{48,240}));
        assert(!eyeinputs::decodePair(0x100f)&&!eyeinputs::decodePair(0x10000));
        assert(eyeinputs::firstPersonEye(0,{0,65.6,0},{-0.3,64,-0.3},{0.3,65.8,0.3}));
        assert(!eyeinputs::firstPersonEye(1,{0,65.6,0},{-0.3,64,-0.3},{0.3,65.8,0.3}));
        assert(!eyeinputs::firstPersonEye(0,{0,65.6,4},{-0.3,64,-0.3},{0.3,65.8,0.3}));
    }
    camera::Projection projection;
    camera::Matrix nativeP{1,0,0,0,0,1,0,0,0.01f,-0.02f,-1.5f,-1,0,0,-2.5f,0};
    assert(camera::directProjection(nativeP,projection));
    assert(projection.matrix==nativeP);
    assert(std::abs(projection.nearClip-1.0f)<0.0001f&&std::abs(projection.farClip-5.0f)<0.0001f);
    auto identity=camera::multiply(projection.matrix,projection.inverse);
    for(unsigned i=0;i<16;++i)assert(std::abs(identity[i]-(i%5==0?1.0f:0.0f))<0.001f);
    camera::FrameCamera f;
    camera::Matrix view{2,0,0,0,0,1,0,0,0,0,1,0,0.125f,0,0,1};
    assert(camera::frameCamera({30000000.25,64,-30000000.5},view,nativeP,f));
    assert(std::abs(f.normal[0]-0.5f)<1e-6f&&f.mvp==camera::multiply(nativeP,view));
    std::array<float,3> offset{};
    assert(camera::chunkOffset({30000001,64,-30000000},{30000000.25,64,-30000000.5},offset));
    assert((offset==std::array<float,3>{0.75f,0,0.5f}));
    assert(!camera::chunkOffset({30000000,0,0},{0,0,0},offset));
    auto badView=view;badView[15]=0;assert(!camera::frameCamera(f.eye,badView,nativeP,f));
    nativeP[11]=1;assert(!camera::directProjection(nativeP,projection));
    std::uint64_t start=0;
    assert(meshsample::attributeRange(12,20,3,4,100,start)&&start==72);
    assert(!meshsample::attributeRange(12,20,-1,4,100,start));
    assert(!meshsample::attributeRange(12,20,5,4,100,start));
    assert(!meshsample::attributeRange(12,20,4,9,100,start));
    assert(meshsample::half(0x3c00)==1.0f&&meshsample::half(0xc000)==-2.0f);
    assert(meshsample::half(0x0001)==std::ldexp(1.0f,-24));
    assert(std::isinf(meshsample::half(0x7c00)));
    // The geometry-only path never assigns a block identity or center.
    namespace mesh=modmenu::android::shaderworld::mesh;
    std::array<mesh::NativeVertex,4> quad{{
        {{0,0,0},{1,1,1,1},{0.1f,0.1f},0.0f},
        {{1,0,0},{1,1,1,1},{0.2f,0.1f},0.0f},
        {{1,1,0},{1,1,1,1},{0.2f,0.2f},0.0f},
        {{0,1,0},{1,1,1,1},{0.1f,0.2f},0.0f}
    }};
    std::array<mesh::JavaVertex,4> geometry{},complete{};
    assert(mesh::translateQuadGeometry(quad,geometry,error));
    assert(mesh::translateQuad(quad,{0.5f,0.5f,0},42,complete,error));
    for(unsigned i=0;i<4;++i){
        assert(geometry[i].position==complete[i].position);
        assert(geometry[i].normal==complete[i].normal);
        assert(geometry[i].tangent==complete[i].tangent);
        assert(geometry[i].uv0==complete[i].uv0);
        assert(geometry[i].uv1==complete[i].uv1);
        assert(geometry[i].entity==mesh::V4{});
        assert(geometry[i].midBlock==mesh::V3{});
        assert(complete[i].entity[0]==42);
    }
    auto degenerate=quad;degenerate[1]=degenerate[0];
    assert(!mesh::translateQuadGeometry(degenerate,geometry,error));
    // Cross-thread handoff uses copied values only and rejects stale data.
    nativecamera::Mailbox mailbox;
    const auto tick=nativecamera::Clock::now();
    const camera::Vec eye{13.2696,62.622585,47.788391};
    std::thread producer([&]{mailbox.publish(eye,tick);});producer.join();
    auto sample=mailbox.latest(tick);
    assert(sample&&sample->eye==eye);
    assert(!mailbox.latest(tick+std::chrono::milliseconds(151)));
    nativecamera::FrameMatch matcher;
    camera::Matrix m1{1,0,0,0,0,1,0,0,0,0,1,0,34.7304f,-46.622585f,-47.788391f,1};
    auto m2=m1;m2[12]-=48;m2[13]+=16;m2[14]+=32;
    camera::Matrix basis{1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
    camera::Matrix perspective{1,0,0,0,0,1,0,0,0,0,-1.5f,-1,0,0,-2.5f,0};
    camera::FrameCamera cameraFrame;
    assert(!matcher.observe(*sample,m1,basis,perspective,cameraFrame));
    assert(!matcher.observe(*sample,m1,basis,perspective,cameraFrame));
    assert(matcher.observe(*sample,m2,basis,perspective,cameraFrame)&&cameraFrame.eye==eye);
    auto wrong=*sample;wrong.eye[0]+=0.5;
    assert(!matcher.observe(wrong,m2,basis,perspective,cameraFrame));
    mailbox.clear();assert(!mailbox.latest(tick));
    assert(!nativecamera::readRendererEye(nullptr,cameraFrame.eye));
    namespace nm=modmenu::android::shaderbridge::nativematerial;
    nm::Registry provenance;
    provenance.worldChanged(1,2);
    nm::Entry entry;entry.cell={16,32,-16};entry.name="minecraft:stone";
    std::array<modmenu::android::shaderworld::mesh::NativeVertex,4> nativeFace{};
    const float positions[4][3]={{0,0,0},{1,0,0},{1,1,0},{0,1,0}};
    const float texcoords[4][2]={{0.2f,0.2f},{0.4f,0.2f},{0.4f,0.4f},{0.2f,0.4f}};
    nm::Face raw{},normalized{};
    for(unsigned i=0;i<4;++i){
        nativeFace[i].position={positions[i][0],positions[i][1],positions[i][2]};
        nativeFace[i].color={1,1,1,1};nativeFace[i].packedLight=0;
        for(unsigned k=0;k<2;++k)nativeFace[i].packedUV[k]=texcoords[i][k];
        for(unsigned k=0;k<3;++k)raw[i].pos[k]=positions[i][k];
        for(unsigned k=0;k<2;++k)raw[i].uv[k]=modmenu::android::shaderworld::mesh::atlasUV(texcoords[i][k]);
    }
    assert(nm::normalizeFace(raw,entry.cell,normalized));
    entry.faces.push_back(normalized);
    provenance.submit(provenance.meshRevision(),{entry});
    std::vector<modmenu::android::shaderworld::mesh::BlockRule> rules{{"minecraft:stone",{},42}};
    std::vector<std::array<modmenu::android::shaderworld::mesh::JavaVertex,4>> mapped;
    std::string materialError;
    assert(provenance.map(rules,{nativeFace},{16,32,-16},mapped,materialError));
    assert(mapped[0][0].entity[0]==42&&mapped[0][0].midBlock[0]==32);
    rules.push_back({"minecraft:stone",{{"variant","other"}},43});
    assert(!provenance.map(rules,{nativeFace},{16,32,-16},mapped,materialError));
    rules.pop_back();
    nm::Registry queried;
    queried.worldChanged(1,2);queried.enableQueries(true);
    nm::Cell owner{};
    assert(nm::fullCubeOwner(nativeFace,{16,32,-16},false,owner));
    unsigned unknown=0;
    assert(!queried.map(rules,{nativeFace},{16,32,-16},mapped,materialError,&unknown,true));
    assert(unknown==1);
    std::uint64_t qEpoch=0;auto pending=queried.takeQueries(qEpoch,32);
    assert(pending.size()==1&&pending.front()==owner);
    queried.submitQueries(qEpoch,{{owner,"minecraft:stone"}});
    std::vector<modmenu::android::shaderworld::mesh::BlockRule> queryRules;
    assert(queried.map(queryRules,{nativeFace},{16,32,-16},mapped,materialError,&unknown,true));
    assert(unknown==0&&mapped.size()==1);
    auto slab=nativeFace;slab[0].position[0]+=0.5f;
    assert(!nm::fullCubeOwner(slab,{16,32,-16},false,owner));
    queried.worldChanged(1,3);queried.submitQueries(qEpoch,{{pending.front(),"minecraft:stone"}});
    assert(!queried.map(queryRules,{nativeFace},{16,32,-16},mapped,materialError,&unknown,true));
    auto altered=nativeFace;altered[0].packedUV[0]=0.1f;
    assert(!provenance.map(rules,{altered},{16,32,-16},mapped,materialError));
    unsigned omitted=0;
    assert(provenance.map(rules,{nativeFace,altered},{16,32,-16},mapped,materialError,&omitted));
    assert(omitted==1&&mapped.size()==1&&mapped[0][0].entity[0]==42);
    auto conflict=entry;conflict.name="minecraft:glass";
    provenance.submit(provenance.meshRevision(),{conflict});
    assert(!provenance.map(rules,{nativeFace},{16,32,-16},mapped,materialError));
    auto oldEpoch=provenance.meshRevision();provenance.worldChanged(1,3);
    provenance.submit(oldEpoch,{entry});
    assert(!provenance.map(rules,{nativeFace},{16,32,-16},mapped,materialError));
    nativecamera::Environment sky;
    assert(nativecamera::environment(6000,0.0f,0.4f,0.5f,sky));
    assert(std::abs(sky.sunAngle-0.25f)<1e-6f&&sky.ticks==6000&&sky.day==0&&
        std::abs(sky.thunder-0.2f)<1e-6f);
    assert(nativecamera::environment(24000*9+18000,0.5f,0,0,sky));
    assert(std::abs(sky.sunAngle-0.75f)<1e-6f&&sky.day==9&&sky.moon==1);
    assert(!nativecamera::environment(6000,0.5f,0,0,sky));
    HookTrace trace;
    trace.add({TraceKind::Bind,1,2,3,0});
    trace.add({TraceKind::Draw,7,3,4,2});
    trace.add({TraceKind::Draw,7,3,4,2});
    trace.add({TraceKind::Blit,3,0,16384,9728});
    auto order=trace.report();
    assert(order.find("bind target=1")<order.find("draw program=7"));
    assert(order.find("variant=2 x2")!=std::string::npos);
    assert(order.find("draw program=7")<order.find("blit read=3"));
    for(unsigned i=0;i<100;++i)trace.add({TraceKind::Clear,i,256,0,0});
    assert(trace.full()&&trace.report().find("omitted events=")!=std::string::npos);
    trace.omit();
    trace.reset();assert(trace.report().empty());
    GeometrySurvey survey;
    for(unsigned i=0;i<10000;++i){
        if(survey.shouldSample()){
            GpuDrawSample g{};
            g.program=i<1024?11:22;g.framebuffer=i<1024?0:8;
            g.vao=1;g.elementBuffer=5;g.mode=4;
            g.count=i<1024?6:36;g.instances=1;
            g.flags=1u|2u|128u;
            g.indexOffset=std::uint64_t(i)*2;
            survey.observe(g);
        }
    }
    auto census=survey.report();
    assert(survey.drawCount()==10000&&survey.sampleCount()<=96);
    assert(census.find("program=11")!=std::string::npos);
    assert(census.find("program=22")!=std::string::npos);
    assert(census.find("renderLevelScope=outside")!=std::string::npos);
    assert(census.find("renderStageScope=outside")!=std::string::npos);
    assert(census.find("schedule=first24+every256")!=std::string::npos);
    survey.reset(); // Controlled scissor test begins with sampled draws 1 and 2.
    GpuDrawSample clipped{};
    clipped.program=150;clipped.framebuffer=0;clipped.flags=219;
    clipped.viewport={0,0,1155,504};clipped.scissor={0,0,1155,504};
    assert(survey.shouldSample());survey.observe(clipped);
    clipped.scissor={0,0,580,504};
    assert(survey.shouldSample());survey.observe(clipped);
    auto clippedReport=survey.report();
    assert(clippedReport.find("program=150")!=std::string::npos);
    assert(clippedReport.find("scissorChanges=1")!=std::string::npos);
    assert(clippedReport.find("scissorLast=0,0,580,504")!=std::string::npos);
    survey.reset();
    assert(survey.drawCount()==0&&survey.sampleCount()==0);
    GeometrySurvey counts;
    for(int i=0;i<200;++i)
        counts.shouldSample(4,6,2,true,i<125);
    counts.shouldSample(5,5,1,false,true); // strip = 3 triangle instances
    counts.shouldSample(1,2,1,false,false); // lines; not triangles
    auto primitiveReport=counts.report();
    assert(primitiveReport.find("submitted_inside_RenderLevel draws=126 indexedDraws=125 triangleModeDraws=126 triangleInstances=503")!=std::string::npos);
    assert(primitiveReport.find("submitted_outside_RenderLevel draws=76 indexedDraws=75 triangleModeDraws=75 triangleInstances=300")!=std::string::npos);
    assert(primitiveReport.find("otherTopologyDraws=1")!=std::string::npos);
    assert(counts.sampleCount()<=96);
    counts.reset();
    assert(counts.report().find("submitted_inside_RenderLevel draws=0")!=std::string::npos);

    using namespace bedrockbuild;
    std::array<std::uint8_t,36> elfNote{};
    // GNU note: nameSize=4, descSize=20, NT_GNU_BUILD_ID=3.
    elfNote[0]=4;elfNote[4]=20;elfNote[8]=3;
    std::memcpy(elfNote.data()+12,"GNU",4);
    std::memcpy(elfNote.data()+16,researchBuildId.data(),researchBuildId.size());
    assert(hasResearchBuildId(elfNote.data(),elfNote.size()));
    elfNote[19]^=1;
    assert(!hasResearchBuildId(elfNote.data(),elfNote.size()));
    assert(!hasResearchBuildId(elfNote.data(),elfNote.size()-1));
    assert(!hasResearchBuildId(nullptr,0));
    assert(inExecutableSegment(0x108,0x100,16));
    assert(!inExecutableSegment(0x110,0x100,16));
    assert(!inExecutableSegment(0x107,0x100,16));
    assert(Evidence{Status::DifferentBuild}.report().find("DISABLED")!=std::string::npos);
    Evidence executable{};
    executable.loadSegments=4;executable.noteSegments=1;
    executable.executableFileBytes=3000;executable.writableFileBytes=100;
    executable.readOnlyFileBytes=300;executable.imageMemoryBytes=5000;
    executable.status=Status::ExactBuild;
    assert(executable.report().find("executableFileBytes=3000")!=std::string::npos);
    assert(executable.report().find("NOT world geometry")!=std::string::npos);
    assert(Evidence{}.verifiedRenderStageAddress==0);
    assert(Evidence{Status::ExactBuild}.verifiedRenderStageAddress==0);
    assert(Evidence{}.verifiedRenderLevelAddress==0);
    assert(Evidence{Status::ExactBuild}.verifiedRenderLevelAddress==0);
    // Verify bounded thread-correlation telemetry without exposing thread IDs.
    WorldThreadCorrelation threadProbe;
    threadProbe.onAcceptedDrawSample(); // no Level observer yet
    threadProbe.onLevelEntry(false);    // same thread, no EGL context
    threadProbe.onAcceptedDrawSample();
    std::thread separateDraw([&]{threadProbe.onAcceptedDrawSample();});
    separateDraw.join();
    std::thread secondLevel([&]{
        threadProbe.onLevelEntry(true);
        threadProbe.onAcceptedDrawSample();
    });
    secondLevel.join();
    auto crossThread=threadProbe.report();
    assert(crossThread.find("callbackWithEglContext=1 callbackWithoutEglContext=1")!=std::string::npos);
    assert(crossThread.find("acceptedDrawSamplesSameLevelThread=2 differentThread=1 beforeLevelCallback=1")!=std::string::npos);
    assert(crossThread.find("thread IDs")!=std::string::npos);
    // The observer must not mistake executable range membership for a
    // callback signature: only the exact-build probe supplies an address.
    std::cout<<"Bounded concurrent diagnostic journal, log persistence and hook trace: OK\n";
}
