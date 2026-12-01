# First BSL world test (ARM64 / Bedrock 1.26.66.1)

Use the complete OptLevi build from this branch, with an original BSL Java ZIP imported through the shader menu. This is an explicit, partial live-world test, not a full Java-compatible renderer. No MaterialBinLoader changes are required.

1. Back up your worlds and keep the previously working OptLevi package. Import the new .levipack via LeviLauncher and enable it.
2. Open an Overworld test world. Use a low render distance and a simple terrain area. Open Shaders, import BSL, select it and choose a low profile if offered by the actual pack.
3. Press **World Test (BSL)** (not the synthetic Test GLES Shader button and not Apply). The menu closes. Load newly meshed terrain by walking into fresh chunks; pre-existing meshes may lack provenance.
4. If the actual translated graph succeeds, the center half-size inset shows the current captured terrain after Java shadow, G-buffer, deferred and final stages. The rest of the native frame remains visible. Unproven faces are omitted, not assigned invented material IDs. The inset may cover part of the HUD; no pre-HUD boundary is asserted.
5. To stop, reopen Shaders, switch Shaders to Disabled and press Apply. If the game becomes unstable, disable OptLevi in LeviLauncher.
6. Save the renderer log through Shaders > Log > Save log to Downloads. Record the selected BSL version/profile, whether the inset appeared, missing geometry or wrong colors, and stability. If the renderer reports a missing input, the native game remains visible; do not interpret that as successful BSL.

The CI fixtures check GPU readback and preview isolation, not actual Minecraft or proprietary BSL execution. State-specific block mapping, sky, hand, entities, off-camera casters, complete scene coverage and pre-HUD integration remain incomplete.

## Test 02 changes from device logs

Apply also routes recognized shadow+terrain geometry graphs to the explicit live terrain test. The private Java raster path uses its own RGBA/depth semantics, and counts rejections instead of silently skipping draws. The exact TessVertex RVA comes from the provided Immersive Storms source. When available, an independent, bounded native block lookup resolves only full opaque cube faces from the actual loaded world on its callback thread, so those faces no longer require new chunk meshing. More complex geometry and unresolved state rules remain excluded. The inset remains intentionally partial; full-screen scene integration is not yet verified.

### BedrockTools 1.5.12 source cross-check

The provided MIT source confirms the chunk-builder signature, block name and texture coordinate layouts. Corrected a missing AArch64 instruction group in the BlockTessellatorTessellateBlockInWorld pattern. The exact game ELF check and unique executable match remain mandatory. BSL LOW-profile GLES errors were mapped back to their original shader expressions in the supplied ZIP (shadow arithmetic, frame jitter, cloud thickness and water/fog expressions); the adapter applies explicit numeric conversions without replacing the shader algorithms.

The provided BedrockTools 1.5.12 Motion Blur source (`src/modules/visual/motionblur.cpp`) informed a new experimental native clear-boundary path. It only presents the private Java final color at pixels passing GL_EQUAL against the actual 24-bit native depth, before a full-surface depth-only clear. The original depth is not modified. A real GLES fixture covers matched geometry, a nearer occluder, and untouched background. This remains partial terrain presentation, not a verified complete world/hand/HUD phase provider.

### Native biome inputs

BedrockTools 1.5.12 (MIT, Copyright (c) 2026 RadiantByte), DebugMenu, `Signatures.cpp`, `World.hpp` and `Render.hpp` establish the biome getter and name field layout. The client callback reads the actual player's biome in a loaded chunk; only recognized vanilla cross-edition names resolve symbolic `in(biome, BIOME_...)` expressions. No numeric Java registry ID is guessed. Missing or add-on biome names remain unavailable. The ordinary BlockSourceGetBlock and GetBlockForTessellation fallback calls use their separate signatures. Eye light, held light, player effects and camera-head offset still require independent producers.

The independent BSL preflight now additionally exercises the original LOW-profile shadow, opaque and translucent programs, deferred passes and final output with a controlled mapped stone/water scene. All fixture values live only in the host test. This tests real shader execution and readback, but does not stand in for native Android inputs or prove device compatibility.

The real BSL draw fixture exposed a missing `colortex3` on the LOW profile. Iris initializes declared nonpersistent color buffers even when a geometry writer is disabled (https://shaders.properties/current/reference/constants/buffer_clear_color/). Imported packs using the standard default clear colors now allocate and clear declared full-size nonhistory attachments; `colortex0` still requires an actual scene producer. Custom clear colors, scaled postprocess targets, and geometry-local persistent directives are not synthesized.

### First controlled Android gameplay test (LOW only)

The World Test button offers two distinct choices: Native inputs only, and Confirm outdoor LOW test. The latter requires user-confirmed first-person, empty hands, no active effects, air, open daylight with full skylight and no nearby block light. Missing player-specific uniforms are explicitly assumed for that controlled setup only and are listed in the diagnostic journal and runtime status. Native values always take priority. Actual current-frame terrain, camera, biome, time/weather, shadow and pack textures are still mandatory; the test cannot execute without them. Normal Apply never opts into these assumptions. This is a real BSL geometry test, not full Java compatibility or a simulation of the shader algorithm.

### Repeated-frame and mobile attachment validation

The full original BSL controlled draw must execute twice even when no native preview was presented between frames. The second frame uses a different mapped atlas and must visibly change the opaque output. Deferred graph readiness is independent of display status. Staged graph reflection is also used to allocate only required declared clear attachments, avoiding unused desktop formats in mobile LOW.

### Continuous host regression

The original BSL LOW fixture now renders 60 consecutive 160x90 frames with alternating terrain atlas colors, checks every transition using synchronized pixel readback, and reports measured host throughput excluding the first frame. It also exercises the actual controlled outdoor helper, checks rejection of missing mandatory camera/biome data, and verifies that a supplied nightVision value takes priority over assumed values. This is a controlled offscreen scene and is not a Minecraft Android performance benchmark.

### Test 02 startup crash fix

The Android tombstone Build ID `708a2c35c359a47c95171d07ec2ccc9e10af0340` and MD5 matched the shipped Test 02 native binary. Its abort stack resolved to the GLES hook inventory lookup while registering `glClearBufferfv`. The clear-buffer entrypoints were absent from the fixed inventory. Use one macro inventory for typed coverage references and diagnostics, remove the fatal lookup, and register the two optional clear-buffer functions only once a GLES context is current. The source regression checks every registration site, including the new clear-buffer hooks. Host shader rendering tests do not exercise LeviLauncher's native enable lifecycle; the startup fix must still be checked on Android.

### Test 03 performance guard

The device screenshot showed 0 FPS with no visible shader change, including LOW. The experimental observed geometry path previously scheduled up to 1024 batches and 262144 faces per frame, each requiring staging readback and material mapping. Limit it to 8 attempts and 2048 faces (512 per batch), with a 5 ms CPU scheduling threshold and 30 vanilla-frame cooldown after work exceeds 24 ms. Gate geometry capture on real camera and environment before expensive work; cache per-name material rule resolution within each batch; use the typed ELF status instead of matching a diagnostic string. The guard cannot preempt a single blocking driver call. This partial-world limit is not a final renderer, and should not be interpreted as a guaranteed FPS target.

### Live geometry source: no synchronous readback

The Android observed Java graph now obtains the original packed index/vertex bytes from a bounded CPU-upload mirror (4 MiB per object, 48 MiB total, 8 MiB copied per frame). Previously existing buffers can be copied asynchronously into private staging buffers; their fences are polled with timeout zero at swap, and staging is mapped only after completion. Mutation tickets invalidate stale copies on native writes/deletes and shared-context changes. GPU-writable buffer bindings and writable mappings are excluded. Missing or unsupported coverage fails closed; there is no synchronous fallback in the Android graph. Explicit portable providers and host fixtures retain the original synchronous API. Material lookup for partial batches uses a nonblocking mutex attempt. Hook coverage and cache hits/misses are recorded. This is a bounded experimental implementation, not a promise of a specific Android FPS; the new hooks and actual device capture must be validated.

The host regression also uses actual packed GLES EBO/VBO data: verifies deferred snapshots over two fixture frame boundaries, reconstructs the quad, rejects a copy invalidated while in flight, and reads a CPU upload without staging. Only the host fixture calls glFinish to establish deterministic test completion; the production path does not.

The depth-equality presentation query now uses GL_QUERY_RESULT_AVAILABLE before reading its result. Native draw submission is not reported as confirmed pixel coverage until the query actually returns; no same-frame blocking query wait remains. Full diagnostics report construction runs at most once every two seconds. Strict native mode rejects missing active player uniforms before buffer staging. The asynchronous query is additional coverage telemetry, not a change to BSL source or quality settings.
