// Native implementation of the Iris shader-pack list and settings navigation.
// Deferred and imported portable final-only ZIPs share the native renderer.
#include "ShaderImportBridge.h"
static bool gOptDeferredVisible=false;
static void drawOptLeviDeferredScreen(ImVec2 display){
    namespace backend=optlevi::engine::android;
    namespace deferred=optlevi::engine::deferred;
    using DeferredSettings=deferred::Settings;
    using Mode=deferred::Mode;
    enum class Page { Packs, Settings, Profile, Water, Shadows, Atmosphere, Advanced };
    static DeferredSettings pending{};
    static Page page=Page::Packs;
    static long long opened=-1;
    static bool initialized=false;
    static std::string feedback;
    static std::shared_ptr<const optlevi::engine::shaderpack::Pack> chosenPack;
    static bool preserveOnReturn=false;
    namespace importer=modmenu::android::shaderimport;
    const auto applied=backend::settings();
    auto epoch=modmenu::android::state().openedAtMs.load();
    if(!initialized||opened!=epoch){
        if(!preserveOnReturn){pending=applied;chosenPack=backend::activePack();feedback.clear();}
        page=Page::Packs;opened=epoch;initialized=true;
    }
    if(preserveOnReturn&&!importer::pickerOpen())preserveOnReturn=false;
    importer::Result imported;
    if(importer::consumeResult(imported))feedback=imported.message;
    const float u=ofu(display),left=24*u,right=display.x-24*u,footer=display.y-48*u;
    auto* dl=ImGui::GetWindowDrawList();
    ofVignette(dl,display);
    dl->AddRectFilled({0,0},display,ofc(0x101014,190));
    auto centered=[&](char const* t,float y){
        ImGui::SetCursorScreenPos({(display.x-ImGui::CalcTextSize(t).x)*0.5f,y});ImGui::TextUnformatted(t);
    };
    auto name=[](Mode m){switch(m){
        case Mode::Proof:return "World proof";case Mode::Contact:return "Directional shadows";
        case Mode::Water:return "Water motion";case Mode::Combined:return "Shadows + water";case Mode::JavaProbe:return "Java final probe";
        default:return "Off";
    }};
    const char* heading=page==Page::Packs?"Shader Packs":page==Page::Settings?"Shader Pack Settings":
        page==Page::Profile?"Profile":page==Page::Water?"Water":page==Page::Shadows?"Shadows":page==Page::Atmosphere?"Atmosphere":"Advanced";
    centered(heading,12*u);
    const float gap=6*u,w=right-left,top=42*u,bodyBottom=footer-10*u;
    const Page currentPage=page;
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding,0.f);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding,0.f);
    ImGui::PushStyleColor(ImGuiCol_ChildBg,ImVec4(0.035f,0.035f,0.045f,0.85f));
    ImGui::PushStyleColor(ImGuiCol_Button,ImVec4(0.29f,0.29f,0.31f,1));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,ImVec4(0.42f,0.42f,0.44f,1));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,ImVec4(0.22f,0.22f,0.24f,1));
    auto btn=[&](const char* label,float x,float y,float bw){
        ImGui::SetCursorScreenPos({x,y});return ImGui::Button(label,{bw,30*u});
    };
    auto choice=[&](char const* label,unsigned& v){
        const char* levels[]={"Low","Medium","High"};
        std::string text=std::string(label)+": "+levels[v];
        if(ImGui::Button(text.c_str(),{-1,34*u}))v=(v+1)%3;
    };
    if(currentPage==Page::Packs){
        if(btn(pending.enabled?"Shaders: Enabled":"Shaders: Disabled",left,top,w))pending.enabled=!pending.enabled;
        ImGui::SetCursorScreenPos({left,top+36*u});
        ImGui::BeginChild("##pack_list",{w,std::max(40.f,bodyBottom-top-108*u)},true);
        if(ImGui::Selectable("Deferred",pending.enabled&&!chosenPack,0,{0,36*u})){pending.enabled=true;chosenPack.reset();}
        ImGui::TextDisabled("Built-in shader");
        ImGui::Text("Active: %s",name(applied.mode()));
        ImGui::Text("Selected profile: %s",name(pending.profile));
        if(pending.encode()!=applied.encode())ImGui::TextDisabled("Unapplied changes");
        for(auto const& pack:importer::packs()){
            ImGui::PushID(pack->name.c_str());
            ImGui::BeginDisabled(!pack->executable());
            if(ImGui::Selectable(pack->name.c_str(),chosenPack==pack,0,{0,32*u})){
                chosenPack=pack;pending.enabled=true;
            }
            ImGui::EndDisabled();
            ImGui::TextWrapped("%s",pack->executable()?"Portable final-only ZIP":pack->reason.c_str());
            ImGui::PopID();
        }
        if(importer::busy())ImGui::TextDisabled("Importing or indexing shader packs...");
        if(!feedback.empty())ImGui::TextWrapped("%s",feedback.c_str());
        auto activePack=backend::activePack();
        if(activePack)ImGui::TextWrapped("Applied: %s",activePack->name.c_str());
        if(chosenPack)ImGui::TextWrapped("Renderer: %s",backend::status().c_str());
        if(!importer::available())ImGui::TextDisabled("Android picker not available on this launcher.");
        ImGui::EndChild();
        ImGui::BeginDisabled(bool(chosenPack));
        if(btn("Shader Pack Settings...",left,bodyBottom-64*u,w))page=Page::Settings;
        ImGui::EndDisabled();
        ImGui::BeginDisabled(importer::busy()||!importer::available());
        if(btn("Import Shader Pack",left,bodyBottom-32*u,w*0.45f)){
            preserveOnReturn=true;
            if(!importer::openPicker()){preserveOnReturn=false;feedback="Document picker unavailable";}
        }
        ImGui::EndDisabled();
    }else{
        if(btn("Back",left,top,100*u))page=page==Page::Settings?Page::Packs:Page::Settings;
        ImGui::SetCursorScreenPos({left,top+36*u});
        ImGui::BeginChild("##pack_options",{w,std::max(40.f,bodyBottom-top-36*u)},true);
        ImGui::TextUnformatted("Deferred");
        ImGui::Separator();
        if(currentPage==Page::Settings){
            std::string p=std::string("Profile: ")+name(pending.profile)+"...";
            if(ImGui::Button(p.c_str(),{-1,34*u}))page=Page::Profile;
            if(ImGui::Button("Shadows...",{-1,34*u}))page=Page::Shadows;
            if(ImGui::Button("Water...",{-1,34*u}))page=Page::Water;
            if(ImGui::Button("Atmosphere...",{-1,34*u}))page=Page::Atmosphere;
            if(ImGui::Button("Advanced...",{-1,34*u}))page=Page::Advanced;
        }else if(currentPage==Page::Profile){
            for(auto m:{Mode::Proof,Mode::Contact,Mode::Water,Mode::Combined,Mode::JavaProbe})
                if(ImGui::Selectable(name(m),pending.profile==m,0,{0,32*u}))pending.profile=m;
        }else if(currentPage==Page::Shadows){
            choice("Shadow strength",pending.shadow);
            const char* quality[]={"Balanced (half)","Performance (quarter)","High (full)"};
            std::string q=std::string("Effects resolution: ")+quality[pending.quality];
            if(ImGui::Button(q.c_str(),{-1,34*u}))pending.quality=(pending.quality+1)%3;
            ImGui::TextWrapped("Directional screen-space shadows follow a detected celestial light. Contact fallback if unavailable. Off-screen casters and point lights are not supported.");
        }else if(currentPage==Page::Water){
            choice("Water intensity",pending.water);choice("Wave speed",pending.speed);
            ImGui::TextWrapped("Animated surface highlights on candidate water geometry.");
        }else if(currentPage==Page::Atmosphere){
            ImGui::Checkbox("Volumetric fog (experimental)",&pending.fog);
            ImGui::Checkbox("Cumulus volume (experimental)",&pending.clouds);
            ImGui::TextWrapped("Requires observed camera and fog color/time. Celestial direction adds forward scattering and cloud lighting; ambient atmosphere remains without it. Clouds use a fixed Y=128–152 slab when absolute camera is verified; otherwise the relative fallback is experimental. Both off by default.");
        }else if(currentPage==Page::Advanced){
            if(ImGui::Button("Reset to defaults",{-1,34*u})){
                auto enabled=pending.enabled;pending=DeferredSettings{};pending.enabled=enabled;feedback="Defaults staged.";
            }
            if(ImGui::Button("Export settings (clipboard)",{-1,34*u})){
                ImGui::SetClipboardText(deferred::serialize(pending).c_str());feedback="Settings copied.";
            }
            if(ImGui::Button("Import settings (clipboard)",{-1,34*u})){
                const char* text=ImGui::GetClipboardText();
                feedback=text&&deferred::parse(text,pending)?"Settings staged.":"Invalid Deferred settings.";
            }
            if(ImGui::Button("Copy renderer log",{-1,34*u}))
                ImGui::SetClipboardText(modmenu::android::shaderdiagnostics::snapshot().c_str());
            ImGui::TextWrapped("%s",backend::status().c_str());
            if(!feedback.empty())ImGui::TextWrapped("%s",feedback.c_str());
        }
        ImGui::EndChild();
    }
    const float bw=(w-2*gap)/3;
    if(btn("Cancel",left,footer,bw)){pending=applied;initialized=false;gOptDeferredVisible=false;}
    if(btn("Apply",left+bw+gap,footer,bw)){backend::applyPack(pending,chosenPack);feedback="Settings applied; see renderer status for validation.";}
    if(btn("Done",left+2*(bw+gap),footer,bw)){backend::applyPack(pending,chosenPack);initialized=false;gOptDeferredVisible=false;}
    ImGui::PopStyleColor(4);ImGui::PopStyleVar(2);
}
