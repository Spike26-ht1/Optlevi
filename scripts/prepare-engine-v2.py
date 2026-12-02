#!/usr/bin/env python3
"""Stage the new Deferred module; old Java runtime is intentionally excluded."""
from pathlib import Path
import shutil
ROOT=Path(__file__).resolve().parents[1]
N=ROOT/"build/native-template/android"
def once(path,old,new):
    s=path.read_text(encoding="utf-8")
    if s.count(old)!=1: raise RuntimeError(f"{path}: expected exactly one {old!r}")
    path.write_text(s.replace(old,new),encoding="utf-8")
def main():
    shutil.copytree(ROOT/"src/engine",N/"src/engine",dirs_exist_ok=True)
    for name in ("ShaderDiagnostics.h","ShaderLogExport.h","ShaderLogExport.cpp","ShaderImportBridge.h","ShaderImportBridge.cpp"):
        shutil.copy2(ROOT/"src/android"/name,N/"src"/name)
    once(N/"CMakeLists.txt","    src/EglOverlay.cpp\n",
        "    src/EglOverlay.cpp\n    src/engine/backend/AndroidDeferred.cpp\n    src/engine/modules/deferred/Deferred.cpp\n    src/engine/modules/deferred/Water.cpp\n    src/ShaderLogExport.cpp\n    src/ShaderImportBridge.cpp\n")
    once(N/"CMakeLists.txt","    log android EGL GLESv3\n","    log android EGL GLESv3 z\n")
    once(N/"src/EglOverlay.cpp",'#include "State.h"\n',
        '#include "State.h"\n#include "engine/backend/AndroidDeferred.h"\n#include "ShaderDiagnostics.h"\n#include "ShaderLogExport.h"\n#include "ShaderImportBridge.h"\n')
    once(N/"src/EglOverlay.cpp","    if (game) {\n",
        "    if (game) {\n        if(shaderimport::pickerOpen())return;\n        if(shaderimport::takeReturnRequest()){\n            scrollTarget=nullptr;scrolling=false;gFailed=false;\n            input::onMenuClosed();\n            if(gImGui){ImGui::SetCurrentContext(gImGui);ImGui::GetIO().AddMouseButtonEvent(0,false);ImGui::ClearActiveID();}\n            shaderdiagnostics::record(\"Picker\",\"Returned to shader menu; selection retained\");\n            st.shaderOpenRequested.store(true);\n            if(!st.menuOpen.load())openMenu();\n        }\n        if(gFailed)return;\n        optlevi::engine::android::gameSwap(display,surface);\n        shaderdiagnostics::persistMediaLog();\n")
    once(N/"src/ModMenuMod.cpp",'#include "State.h"\n',
        '#include "State.h"\n#include "engine/backend/AndroidDeferred.h"\n#include "ShaderDiagnostics.h"\n#include "ShaderLogExport.h"\n#include "ShaderImportBridge.h"\n')
    once(N/"src/ModMenuMod.cpp","    jni::init(mSelf.getJavaVM());\n",
        '    jni::init(mSelf.getJavaVM());\n    shaderdiagnostics::record("Lifecycle","OptLevi engine v2; Deferred module; old loader disabled");\n    optlevi::engine::android::loadSettings();\n    shaderimport::install();\n    shaderdiagnostics::persistMediaLog(true);\n')
    once(N/"src/ModMenuMod.cpp","    entry::uninstall();\n",
        "    shaderimport::uninstall();\n    optlevi::engine::android::stop();\n    shaderdiagnostics::persistMediaLog(true);\n    entry::uninstall();\n")
    cmake=(N/"CMakeLists.txt").read_text()
    ui=(N.parent/"src/ui/ModMenuScreen.cpp").read_text()
    assert "ShaderWorldRuntime" not in cmake+ui and "ShaderRenderBridge" not in cmake+ui
    assert not (N/"src/ShaderWorldRuntime.cpp").exists()
    assert "engine/backend/AndroidDeferred.cpp" in cmake
    assert "OptLeviDeferredScreen.inc" in (N.parent/"src/ui/OptLeviFabricScreen.inc").read_text()
    print("Engine v2 staged; legacy runtime absent; Deferred and portable final stages share one execution module")
if __name__=="__main__":main()
