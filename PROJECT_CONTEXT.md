# OptLevi — project source of truth
## Direction (2026-12-02)
OptLevi is an extensible native C++ mod for Minecraft Bedrock on Android, inspired by OptiFine/Forge. Its eventual shader goal is importing and running original Java shaderpacks, with future additional mod features. LeviLauncher/Levi API and existing ModMenu UI are retained. Work proceeds one verified milestone at a time, with user-supplied on-device logs and C++ rendering/reverse-engineering evidence.
## Branch and retirement
Active development: feature/native-shader-engine-v2. Previous feature/java-composite-pipeline-v13 is archived as reference, not a runtime dependency for the new engine. Its last verified host baseline is c4758f0d0483b8745c712d649262d5ba2677f4ac. No merge into main without request. Do not activate the old loader, its terrain replay, guessed native phases, or BSL-specific compatibility assumptions in the new module. Preserve reusable UI, importer and independent logging; importer execution is deferred until the new backend is proven. MaterialBinLoader is out of scope.
## Ordered milestones
1. A small desktop GLSL to GLES compiler with explicit supported subset and driver validation; API differences are handled by a GLES backend, not by changing a version string alone.
2. Built-in Deferred module, independent of external packs: actual native color/depth resources, unmistakable world effect and contact-shadow test. Device logs plus user-observed before/after world change are the acceptance criteria. Host fixtures are necessary but not sufficient.
3. Real semantic phase ownership and shadow-caster geometry; dynamic light-space shadows, sky, water, translucency; verify each in the actual world.
4. Java shaderpack importer/program semantics, BSL and further packs; performance, resource lifetime and release.
## Rules
Keep native interfaces separate from shader compiler and module effects. Prefer native GPU resources, avoid synchronous mesh readback and per-draw diagnostics. Never silently substitute guessed world data. No private offsets without matching binary evidence. No success claims based on compilation or inset previews. Document actual results, unverified items, and next action here after changes. New builds should have a concrete on-device verification target.
## Evidence from old branch
Latest provided device logs: native geometry recognized but strict BSL waited for relativeEyePosition, zero Java terrain batches; asynchronous producer not connected. Host BSL 60/60 and Deferred Probe depth-match test passed, not Minecraft gameplay. Uploaded ELF build ID eb291b883dfdfaff70c4999c2eabd61885ae3e15 differs from device e96ddd68541814923c35460f8b99f27a66c51232. Exact matching library is valuable for later native phase work. Do not reuse alternate addresses on device.
## Current checkpoint
Branch created; milestone 1 is a restricted GLSL 330 core -> GLES 300 ES front end for our own portable shader stages. Driver compilation and real-world module acceptance remain required.

## M1 implementation checkpoint
- Standalone compiler: src/engine/compiler/GlslEs.h; only controlled modern desktop vertex/fragment subset, not full arbitrary Java GLSL.
- Built-in module: src/engine/modules/deferred/Deferred.{h,cpp}; reads actual default-framebuffer color/depth via GLES3 blit, applies proof tint or four-neighbor depth contact shadows, matches occupied native depth, restores state. No mesh reconstruction or old shader runtime.
- Backend: src/engine/backend/AndroidDeferred.cpp; only public GLES entry points, reflected terrain candidate, full color clear -> terrain draw -> candidate depth-only clear. It is NOT a verified semantic pre-HUD boundary. Asynchronous coverage query reports zero/nonzero. No swap fallback. Unsupported target formats or unavailable boundary preserve native output.
- UI: Shaders / Deferred -> Off, Proof color, Contact shadows; copy renderer log; automatic logs remain in Android media OptLevi/logs/latest.log. The old loader is excluded from staged compilation; old importer source preserved but not active. No bundled external shaderpacks.
- CI: dedicated v2 workflow validates the host compiler/renderer and staged integration; ARM64 device-test packaging is manually gated. The first test package version will be 0.14.0, chosen to distinguish from 0.13.0. Actual Minecraft execution remains the milestone acceptance criterion. No actual light-space shadow maps or Java shaderpack execution are claimed yet.
