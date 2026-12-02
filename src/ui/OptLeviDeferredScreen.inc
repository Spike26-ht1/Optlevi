// The built-in Deferred module is the only shader execution path in v2 M1.
static bool gOptDeferredVisible=false;
static void drawOptLeviDeferredScreen(ImVec2 display){
    namespace backend=optlevi::engine::android;
    using optlevi::engine::deferred::Mode;
    const float u=ofu(display);
    auto* dl=ImGui::GetWindowDrawList();
    ofVignette(dl,display);
    dl->AddRectFilled({8*u,8*u},{display.x-8*u,display.y-8*u},ofc(0x16181D,245));
    ImGui::SetCursorScreenPos({24*u,20*u});
    ImGui::TextUnformatted("OptLevi / Shaders / Deferred");
    ImGui::SetCursorScreenPos({24*u,58*u});
    ImGui::TextWrapped("Built-in world probe. No external shaderpacks at this milestone.");
    const auto mode=backend::mode();
    const float x=24*u,y=100*u,w=std::min(display.x-48*u,240*u);
    if(ofButton("##deferred_off",mode==Mode::Off?"Off (selected)":"Off",{x,y},{w,32*u},u))backend::setMode(Mode::Off);
    if(ofButton("##deferred_proof",mode==Mode::Proof?"Proof color (selected)":"Proof color",{x,y+38*u},{w,32*u},u))backend::setMode(Mode::Proof);
    if(ofButton("##deferred_contact",mode==Mode::Contact?"Contact shadows (selected)":"Contact shadows",{x,y+76*u},{w,32*u},u))backend::setMode(Mode::Contact);
    ImGui::SetCursorScreenPos({x,y+118*u});
    ImGui::TextWrapped("%s",backend::status().c_str());
    ImGui::TextWrapped("Depth-based screen-space contact shadow test; not full shadow maps. Return to the world to check effects.");
    if(ofButton("##deferred_copy","Copy renderer log",{x,display.y-88*u},{w,32*u},u))
        ImGui::SetClipboardText(modmenu::android::shaderdiagnostics::snapshot().c_str());
    if(ofButton("##deferred_done","Done",{x,display.y-48*u},{w,32*u},u))gOptDeferredVisible=false;
}
