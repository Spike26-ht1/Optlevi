// Native implementation of the Iris shader-pack list and settings navigation.
// Deferred and imported portable final-only ZIPs share the native renderer.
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
    static bool importing=false;
    static bool showError=false;
    static std::shared_ptr<const optlevi::engine::shaderpack::Pack> deleteTarget;
    namespace importer=modmenu::android::shaderimport;
    const auto applied=backend::settings();
    auto epoch=modmenu::android::state().openedAtMs.load();
    if(!initialized||opened!=epoch){
        pending=applied;chosenPack=backend::activePack();feedback.clear();importing=false;
        page=Page::Packs;opened=epoch;initialized=true;deleteTarget.reset();
        if(!chosenPack&&pending.profile==Mode::JavaProbe)pending.profile=Mode::Combined;
    }
    importer::Result imported;
    if(importer::consumeResult(imported)){feedback=imported.message;if(!imported.success)showError=true;}
    const float u=std::min(ofu(display),display.y/300.f);
    const float panelW=std::min(display.x-32*u,640*u),left=(display.x-panelW)*.5f,right=left+panelW,footer=display.y-48*u;
    auto* dl=ImGui::GetWindowDrawList();
    ofVignette(dl,display);
    dl->AddRectFilled({0,0},display,ofc(0x101014,190));
    auto centered=[&](char const* t,float y){
        ImGui::SetCursorScreenPos({(display.x-ImGui::CalcTextSize(t).x)*0.5f,y});ImGui::TextUnformatted(t);
    };
    auto name=[](Mode m){switch(m){
        case Mode::Proof:return "World proof";case Mode::Contact:return "Directional shadows";
        case Mode::Water:return "Water motion";case Mode::Combined:return "Shadows + water";case Mode::JavaProbe:return "JSE experimental";
        default:return "Off";
    }};
    const char* heading=page==Page::Packs?"Shader Packs — JSE":page==Page::Settings?"Shader Pack Settings":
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
        const float deleteW=std::min(116*u,w*.30f);
        if(btn(pending.enabled?"Shaders: Enabled":"Shaders: Disabled",left,top,w-deleteW-gap))pending.enabled=!pending.enabled;
        ImGui::BeginDisabled(importing||!chosenPack||importer::busy());
        if(btn("Delete ZIP",right-deleteW,top,deleteW)){deleteTarget=chosenPack;ImGui::OpenPopup("Delete imported shader?");}
        ImGui::EndDisabled();
        if(ImGui::BeginPopupModal("Delete imported shader?",nullptr,ImGuiWindowFlags_AlwaysAutoResize)){
            if(deleteTarget)ImGui::TextWrapped("Delete %s from OptLevi? The original file in Downloads is kept.",deleteTarget->name.c_str());
            ImGui::BeginDisabled(!deleteTarget||importer::busy());
            if(ImGui::Button("Delete")){
                std::string error;
                if(importer::deletePack(deleteTarget,error)){
                    if(backend::activePack()==deleteTarget){
                        auto fallback=backend::settings();fallback.profile=Mode::Combined;
                        backend::applyPack(fallback,{});
                    }
                    if(chosenPack==deleteTarget){chosenPack.reset();pending.profile=Mode::Combined;}
                    feedback.clear();
                }else{feedback=error;showError=true;}
                deleteTarget.reset();ImGui::CloseCurrentPopup();
            }
            ImGui::EndDisabled();ImGui::SameLine();
            if(ImGui::Button("Cancel")){deleteTarget.reset();ImGui::CloseCurrentPopup();}
            ImGui::EndPopup();
        }
        ImGui::SetCursorScreenPos({left,top+36*u});
        ImGui::BeginChild("##pack_list",{w,std::max(40.f,bodyBottom-top-76*u)},true);
        if(importing){
            ImGui::TextWrapped("Select a ZIP from Downloads or the OptLevi imports folder.");
            ImGui::TextWrapped("%s",importer::localDirectory().c_str());
            if(importer::busy())ImGui::TextDisabled("Reading files...");
            for(auto const& path:importer::localFiles()){
                auto label=path.filename().string();
                ImGui::PushID(path.string().c_str());
                if(ImGui::Selectable(label.c_str(),false,0,{0,30*u})&&!importer::busy()){
                    if(importer::importLocal(path)){importing=false;feedback.clear();}
                    else{feedback="Unable to import selected file";showError=true;}
                }
                ImGui::PopID();
            }
        }else{
            auto packRow=[&](std::string label,bool selected){
                ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign,ImVec2(.5f,.5f));
                bool clicked=ImGui::Selectable(label.c_str(),selected,0,{0,32*u});
                ImGui::PopStyleVar();return clicked;
            };
            if(packRow("Deferred",!chosenPack)){pending.enabled=true;chosenPack.reset();if(pending.profile==Mode::JavaProbe)pending.profile=Mode::Combined;}
            for(auto const& pack:importer::packs()){
                ImGui::PushID(pack->name.c_str());
                auto label=pack->name;
                if(label.size()>4&&label.substr(label.size()-4)==".zip")label.resize(label.size()-4);
                if(packRow(label,chosenPack==pack)){chosenPack=pack;pending.enabled=true;}
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
        float half=(w-gap)*.5f;
        if(importing){
            if(btn("Back",left,bodyBottom-32*u,half))importing=false;
            ImGui::BeginDisabled(importer::busy());
            if(btn("Refresh",left+half+gap,bodyBottom-32*u,half))importer::scanLocal();
            ImGui::EndDisabled();
        }else{
            ImGui::BeginDisabled(importer::busy()||!importer::available());
            if(btn("Import Shader Pack",left,bodyBottom-32*u,half)){importing=true;importer::scanLocal();}
            ImGui::EndDisabled();
            ImGui::BeginDisabled(bool(chosenPack));
            if(btn("Shader Pack Settings...",left+half+gap,bodyBottom-32*u,half))page=Page::Settings;
            ImGui::EndDisabled();
        }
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
            ImGui::TextWrapped("Requires observed camera and fog color/time. Celestial direction adds forward scattering and cloud lighting; ambient atmosphere remains without it. Clouds use a fixed Y=128–152 world slab. If the verified camera source is unavailable, clouds are skipped rather than moved. Both off by default.");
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
    auto applyChoice=[&](){
        if(pending.enabled&&chosenPack&&!chosenPack->executable()){
            feedback=chosenPack->reason+"\n"+chosenPack->inventory;showError=true;return false;
        }
        backend::applyPack(pending,pending.enabled?chosenPack:std::shared_ptr<const optlevi::engine::shaderpack::Pack>{});return true;
    };
    if(btn("Cancel",left,footer,bw)){if(importing)importing=false;else{pending=applied;initialized=false;gOptDeferredVisible=false;}}
    if(btn("Apply",left+bw+gap,footer,bw)&&!importing)applyChoice();
    if(btn("Done",left+2*(bw+gap),footer,bw)&&!importing&&applyChoice()){initialized=false;gOptDeferredVisible=false;}
    if(showError){ImGui::OpenPopup("Shader pack");showError=false;}
    if(ImGui::BeginPopupModal("Shader pack",nullptr,ImGuiWindowFlags_AlwaysAutoResize)){
        ImGui::TextWrapped("%s",feedback.c_str());
        if(ImGui::Button("OK"))ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor(4);ImGui::PopStyleVar(2);
}
