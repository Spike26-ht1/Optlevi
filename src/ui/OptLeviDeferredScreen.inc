// Built-in module selection: changing the selection never changes rendering.
// Only Apply commits the pending mode. Leaving the page discards unapplied choices.
static bool gOptDeferredVisible=false;
static void drawOptLeviDeferredScreen(ImVec2 display){
    namespace backend=optlevi::engine::android;
    using optlevi::engine::deferred::Mode;
    static Mode pending=Mode::Off,previous=Mode::Off;
    static bool initialized=false;
    const Mode applied=backend::mode();
    if(!initialized||applied!=previous){pending=applied;previous=applied;initialized=true;}
    const float u=ofu(display);
    auto* dl=ImGui::GetWindowDrawList();
    ofVignette(dl,display);
    dl->AddRectFilled({8*u,8*u},{display.x-8*u,display.y-8*u},ofc(0x16181D,245));
    ImGui::SetCursorScreenPos({24*u,18*u});
    ImGui::TextUnformatted("Shaders");
    ImGui::SetCursorScreenPos({24*u,52*u});
    ImGui::TextUnformatted("Deferred");
    struct Item {Mode value;const char* label;};
    constexpr Item items[]={{Mode::Off,"Off"},{Mode::Proof,"World proof"},{Mode::Contact,"Contact shadows"},{Mode::Water,"Water motion (experimental)"},{Mode::Combined,"Shadows + water (experimental)"}};
    const float left=24*u,right=display.x-24*u,top=86*u,bottom=display.y-56*u;
    ImGui::SetCursorScreenPos({left,top});
    ImGui::BeginChild("##deferred_modes",{right-left,std::max(24.0f,bottom-top)},true);
    for(auto const& item:items){
        if(ImGui::Selectable(item.label,pending==item.value,0,{0,28*u}))pending=item.value;
    }
    ImGui::EndChild();
    const float bw=std::min(145*u,(right-left-12*u)*0.5f);
    if(ofButton("##deferred_apply","Apply",{right-2*bw-12*u,bottom+9*u},{bw,34*u},u)){
        backend::setMode(pending);previous=pending;
    }
    if(ofButton("##deferred_done","Done",{right-bw,bottom+9*u},{bw,34*u},u)){
        pending=backend::mode();initialized=false;gOptDeferredVisible=false;
    }
}
