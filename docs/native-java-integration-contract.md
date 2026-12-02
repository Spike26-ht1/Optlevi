# Native Java shader integration contract

Target: Bedrock Android ARM64, RenderDragon GLES, LeviLauncher. The renderer adapter must supply actual per-frame resources, not inferred phases from draw counts.

| Requirement | Runtime entry point | Remaining device integration |
|---|---|---|
| Actual camera/world state in Java coordinate conventions | publishWorldUniforms / captureProgramUniforms | Verify native camera origin, matrices, previous frame, time, weather and biome values |
| Block identity and geometry | translateTerrainQuad / drawTerrainQuads / drawGeometry | Obtain verified chunk mesh, material IDs, UV/lightmap, normals and tangents; map block.properties |
| World batches | renderJavaWorldScene | Supply opaque, hand and translucent geometry, including entities, sky, particles and water as needed |
| Light-space geometry | getShadowCamera / renderShadowScene | Provide real shadow caster batches, including off-camera casters |
| Depth and MRT | captureSceneDepth / captureSceneColor or owned world targets | Verify attachments, formats, dimensions and semantic producer |
| Deferred | renderDeferred | Invoke at verified opaque-to-translucent boundary if using native phase adapter |
| Final | presentJavaWorldScene | Call after mapped world is complete, before native HUD; verify destination and viewport |
| Lifetime | beforeSwap | Expire current-frame inputs; never present the mapped scene twice |

Do not treat GLES symbol resolution, a program name or an FBO bind as proof of a Minecraft phase. Use version-specific, source-backed adapter evidence. A missing mandatory input must preserve native rendering rather than fabricate a G-buffer. GPU work submitted by OptLevi itself is excluded from native observation via OwnedGpuScope.

References:
- https://shaders.properties/current/reference/programs/overview/
- https://shaders.properties/current/reference/programs/deferred/
- https://shaders.properties/current/reference/buffers/depthtex/
- https://shaders.properties/current/reference/shadersproperties/rendering/

Acceptance: actual BSL archive imports and links; all mandatory inputs produced for the current world frame; mapped terrain, entities, shadows and water visible during camera movement; native HUD survives final composition; frame failures restore native rendering; test on physical device. Host GLES fixtures are not proof of Bedrock compatibility.

## Packed RenderChunk capture

The adapter may call `capturePackedTerrainQuads` on the verified native draw VAO before it changes. It validates reflected half-float positions, normalized byte colors and normalized ushort UV/light, stages only bounded VBO/EBO ranges, decodes signed base-vertex indices, and produces CPU faces for `WorldBatch::terrainFaces`. It requires actual per-face block metadata, verified light component and positive affine position mapping into camera-relative coordinates. It is not connected to a guessed draw hook and is not suitable for every draw every frame without caching and profiling. Unsupported topology/layout or over-budget reads are rejected without changing the previous output.

## Persistent mapped GPU geometry

`prepareTerrainMesh(batchKey, revision, faces, token, error)` uploads a mapped VAO/VBO/EBO once. A hit takes empty faces and returns the existing token; pass it as `GeometryDraw::terrainMesh` with `vao=0` for world or shadow geometry. The adapter must update revisions for any change to geometry, light, block identity, UV, or position convention; in particular, camera-relative CPU vertices must not be reused after camera movement unless their actual coordinates are unchanged. No automatic eviction can invalidate a queued draw; the adapter releases unloaded batches using `releaseTerrainMesh`. Cache storage is capped at 24 MiB and 2048 batches within the shared 128 MiB budget. Pack/surface/context changes invalidate all tokens. This is an opt-in runtime cache, not yet a native chunk lifecycle hook.

## Local chunk coordinates

The translated geometry vertex ABI now adds the verified per-draw `GeometryDraw::terrainOffset` to the position before all legacy `gl_Vertex` expressions and `ftransform()`. Keep cached vertices and block centers in the same local coordinate frame, and pass the native adapter's verified local-to-camera-relative translation each draw. Shadow and main stages share this ABI. The preloader at the pinned revision exposes generic signature/hook APIs, but its shipped rules are UI lifecycle hooks, not renderer phase or chunk metadata hooks. Custom Buffers documents `u_model` translation as camera-relative for its 26.52 materials; this is evidence for inspection, not proof for other builds. The bridge exports up to three typed native transform samples per observed frame to validate the actual device values.

## Coherent camera and chunk origin

`publishJavaCamera` accepts a verified Java-coordinate double-precision absolute eye, affine camera-relative view and actual GLES perspective projection. It publishes the current model-view/projection, inverses, near/far and camera position together. `GeometryDraw::useFrameCamera` supplies legacy vertex matrices for main geometry; shadows retain light-space matrices. `chunkWorldOrigin` subtracts the current eye in double precision before the float GPU offset, avoiding chunk mesh rebuilds during camera movement and precision loss near the world border. Manual offsets and absolute origins cannot be mixed. An independent camera uniform update invalidates the coherent snapshot; swap expires it. The native provider still has to verify the coordinate convention and supply the actual values.

## Native material textures

`captureGeometryTextures` resolves explicitly verified sampler-name mappings on the currently linked native program and reads its actual texture units and sampler objects. It restores the active unit and commits the draw bindings only after all mappings succeed. Borrowed texture and sampler names are valid only while the native provider guarantees their lifetime; do not store them in the persistent mesh cache. Java geometry preserves the borrowed sampler object for ordinary 2D sampling. Normal/specular maps and texture-coordinate semantics still require actual provider data; no fallback textures are fabricated.

## Combined native batch submission

`preparePackedTerrainDraw` combines current-program material capture, revision-safe mesh lookup, packed buffer decoding on a cache miss, and construction of a `GeometryDraw` for world or shadow batches. Cache hits require no CPU face metadata or buffer read; the adapter must supply a stable batch identity and revision that reflects all geometry/metadata changes. A failed revised submission invalidates the obsolete mesh. The provider still owns phase selection, actual native block metadata and texture lifetimes. This API is not automatically invoked by unverified GLES observations.

## Native frame transaction

A phase-aware provider can begin a frame, submit owned mesh tokens or lifetime-guaranteed VAOs, explicitly seal shadow opaque, shadow translucent, opaque, hand and translucent phases (including empty phases), then finish at the verified pre-HUD framebuffer. Tokens are per-frame and context/surface-bound; ordering errors abort the transaction. Incomplete transactions cannot fall through to swap composition. The runtime also links the graph at the first complete opaque stage if necessary, rather than skipping deferred because no prior graph was linked. The real Minecraft phase and block-metadata provider remains required; these APIs do not infer native boundaries.

## Hook-to-provider connection and raster state

`setNativeDrawObserver` connects an explicitly registered provider to actual outer GLES draws on the accepted game context, before the native draw executes. The event carries program, FBO, topology, index offset/count, instances and base vertex. The callback is synchronous, never suppresses native drawing, and must preserve GL state and establish phase/metadata independently. `submitBoundPackedTerrainBatch` validates the index count against verified face metadata or the cached mesh revision, captures main draw raster state and materials, prepares the mesh and queues it in the open transaction. Main geometry replays captured depth comparison, blend factors/equations/constant and winding/culling, restoring the original state after rendering. Unsupported raster states are rejected. No observer is registered by default: the version-specific producer is still needed.

The integration fixture now submits actual packed GLES terrain through the bound-draw submission path, deletes the original native buffers, and checks the final world/depth pixels from the cached mesh. Scissored main draws are rejected until a verified viewport/scissor mapping exists.

## External provider ABI v1

`src/android/OptLeviWorldProvider.h` defines an exported C ABI discovered via `optlevi_get_world_api_v1`. The immutable versioned function table accepts camera data, world uniforms, packed draw descriptors with block metadata and sampler mappings, explicit phase seals, pre-HUD finish/abort and mesh release by key/revision. It bounds aggregate metadata, checks struct size and array counts, rejects duplicate properties, and aborts invalid submissions. This makes an independently compiled provider possible despite hidden C++ symbols. It is a trusted in-process interface, not a sandbox; pointers must be valid during the call. The provider must still be implemented for the actual Bedrock version and supply verified phase/mesh semantics.

The same exported ABI also accepts provider-owned, already mapped Java VAOs for non-packed world geometry (entities, sky, hand, and other geometry as applicable). The GLES fixture drives begin, camera, packed terrain, mapped hand/translucent batches, phase seals, final presentation and release through the C function table. CI also compiles the header as C11. This does not supply native Bedrock entity mapping.

## Device evidence: Bedrock 26.66 / PowerVR GE8322

The supplied device logs show indexed instanced GLES draws (one instance for sampled terrain), 20-byte terrain vertex strides, half4 positions, normalized ubyte4 colors and normalized ushort2 UV/light attributes. Attribute locations differ between terrain variants. Native terrain draws use default framebuffer 0 with depth/stencil and a 1155x504 viewport; a depth/stencil clear precedes later actor/UI draws. This is observed ordering, not a verified semantic phase. Split view/projection and actual atlas/lightmap are observed, but ViewPositionAndTime.xyz is zero in sampled frames and cannot establish absolute camera position. The active native model uniform is reflected as u_model[0]; diagnostics now sample its first matrix element and report the type and array length. Separate journal budgets preserve shader request/error events alongside periodic GLES observations. No native block identities or phase markers were present in the submitted logs.

## C ABI GLES draw callback (26.66 provider integration)

An external in-process adapter can now call the exported function
`optlevi_set_native_draw_callback_v1` with a C callback and user context.
Events are emitted synchronously **before** the original native draw and
include the real linked program, framebuffer, mode, count, base vertex and
index offset. The callback cannot suppress vanilla drawing and returns no
replacement geometry. Registration uses compare-and-exchange to reject
clobbering an existing provider; it must be removed before the provider's
code is unloaded, after the render thread has been quiesced. A callback
does not prove block identity, a valid shadow phase or a pre-HUD boundary.
Future Bedrock-version-specific adapters must verify those semantics before
calling `optlevi_get_world_api_v1` for world geometry.

## 26.66 geometry-census diagnostic build

The actual device evidence has GLS3 instanced indexed terrain draws using
half4 positions, normalized ubyte4 color and ushort2 UV/light, with per-program
attribute locations. The GDC 2026 RenderDragon presentation confirms that
each 16×16×16 subchunk may own one vertex-buffer range and multiple index
ranges for separate terrain layers; this makes a draw-call-to-block-ID guess
unsafe. Evidence must be collected per program/buffer/material/frame phase.

`ShaderGeometrySurvey.h` is a fixed-storage, read-only native GLES draw
census. It counts accepted draws and samples the first 24 plus each 256th,
up to 96 samples per frame. Samples include real program, FBO, VAO, EBO,
index offsets, count/instances and depth/blend/cull/scissor/stencil flags.
The renderer log reports a bounded histogram by state signature; flag bit
6 is merely a terrain-uniform signature, not semantic proof. Draws are not
replayed and no glReadPixels or framebuffer mutation is performed. Survey
resets per frame/context; automatic MediaStore export exposes the evidence
alongside the existing geometry attribute and transform diagnostics.

A useful device report must show a normal world frame, water, foliage and
day-night illumination, preferably in a single session, to compare actual
program, FBO and index-buffer transitions. The census is a discovery tool,
not automatic 26.66 hook registration or geometry mapping.

## 1.26.66.1 RenderLevel observation probe

The supplied `latest.log` proves the game ELF Build ID matches the exact
Immersive Storms 1.26.66.1 source baseline. Its `RenderLevel` native
callback has prototype `void(void*,void*,void*)`. OptLevi therefore adds
an exact-Build-ID-only passive `RenderLevel` detour with original-call
forwarding and counter instrumentation. The observer never dereferences
the game arguments, infers block identity or calls `renderDeferred`.
All unexpected binaries reject this hook; a failure leaves vanilla intact.

Logs now include `Verified-build RenderLevel observer: installed/failed`,
`entries`, and `GLES draws inside`. This lets a device test correlate
actual world scope with GLES activity and distinguish it from menu/swap
compositing. A successful entry count is **not a verified opaque phase**
and does not prove BSL compatibility. The experimental hook is uninstalled
on the module shutdown path. Test only on 1.26.66.1 with a backed-up world.

### Exact-build RenderLevel marker in GLES census

The sampled draw state bit 8 (`flags & 256`) is **only** set while an
actual callback is executing inside the exact-build RenderLevel detour.
The report also prints `renderLevelScope=inside/outside` for each sampled
draw group. This provides hard evidence linking observed RenderChunk program
and buffer use to the real RenderLevel call, but no automatic mapping to
Iris opaque, translucent, shadow, or HUD phases. It does not alter any
vanilla state or imply the BSL pack is working.

## Combined ELF and GPU world geometry measurements

The log now distinguishes two kinds of evidence.

* ELF structure for the exact libminecraftpe.so build: PT_LOAD/PT_NOTE counts,
  executable/writable/read-only file bytes and virtual image size. Those are
  code/data measurements, not world vertex counts. No memory dumps or addresses.
* Runtime outer accepted GLES draw submissions counted on every draw, separately
  inside and outside the exact-build RenderLevel observer. It counts indexed
  calls, primitive submissions (GL_TRIANGLES, STRIP and FAN), and submitted
  vertex/index instances. This is not a count of unique or visible triangles.
  The 96-sample limit continues to apply to costly GL state queries, while the
  cheap draw counters update for every accepted hook call in that frame.

Neither source by itself supplies block IDs, verified mesher material layers,
shadow phases, or world-save geometry. No geometry is exported or replayed.

## RenderLevel / GLES thread correlation (2026-11-29)

The user-provided latest(1).log confirms the exact Minecraft 1.26.66.1 ELF
Build ID, 4,799 RenderLevel hook entries and 0 accepted GLES draws during
those synchronous callback scopes. A retained world frame still captured
3 candidate terrain programs, two GL texture resources and 205 indexed
triangle draws (132,884 submitted triangle instances), all outside the
RenderLevel callback. That is GPU submission evidence, not unique blocks.

The new WorldThreadCorrelation diagnostic counts whether the *native*
RenderLevel callback has an EGL context current and whether sampled GLES draws
run on either of the first two observed RenderLevel threads. If
callbackWithoutEglContext is high and acceptedDrawSamplesDifferentThread is
high, deferred/cross-thread command submission is a likely explanation for the
zero scoped draws. If the threads match but the synchronous scope is zero,
command execution may happen after RenderLevel returns. Neither hypothesis is
proven until device data is collected. No native IDs, pointers or scene
contents are logged and sampling is bounded to the existing GLES census.

## 1.26.66.1 graphics RenderStage observation (2026-11-29)

The attached `latest(2).log` establishes that the existing RenderLevel
callback runs on a non-EGL thread: 4,526 entries, 0 with an EGL context,
and sampled GLES draws all on a different thread. Do **not** infer that
RenderLevel itself issues GLES draws. The next probe targets the graphics
RenderStage using the exact ELF Build ID, a verified executable segment,
and the three-argument callback shape demonstrated in the user's GodRays
source. This implementation is independent of third-party patch-loader
libraries and does not inspect `libmtbinloader2.so`.

The new hook is observational: forward the original three arguments
unchanged, maintain a thread-local RenderStage depth, and count successful
GLES draw calls inside that callback. Report `Verified-build RenderStage
observer`, `callbacksWithEgl`, `GLES draws inside`, and
`renderStageScope=inside/outside` in bounded per-frame census samples.
Neither the hook nor the flag is a valid Iris phase marker; no framebuffer,
mesh, material, texture, or native world object is modified.

A successful device run with entries and GLES draws inside the RenderStage
scope gives a stronger candidate for the *graphics execution* boundary
than the non-EGL RenderLevel scope. Distinguishing opaque from translucent,
capturing the true pre-HUD FBO and registering the real geometry provider
remain separate, required milestones. A hook may still be rejected by
another mod or the game; users should test only with backed-up worlds.


## Live translated terrain replay (implementation, not phase certification)

On the exact 1.26.66.1 build, the GLES bridge now invokes a candidate terrain replay while the native draw's buffers and sampler state are bound. This path compiles the selected pack's actual `gbuffers_terrain` shader, decodes its indexed packed quads, derives geometric vertex attributes, and submits Java geometry to an owned multi-attachment framebuffer with real depth. It does not require a CPU model of the whole world. It does not supply fake IDs or centers: programs with active `mc_Entity` or `at_midBlock` are rejected until a native metadata provider exists. It uses observed native matrices for this isolated replay only, not published Java camera coordinates. The explicit provider retains priority. The native framebuffer and original draw are preserved.

The output is accessible on the same EGL thread through `observedTerrainBuffers` until swap, and is not marked as a verified complete Java world. This is a functional geometry submission path, not complete BSL compatibility. A verified semantic provider still has to supply block metadata, phase boundaries, absolute camera and complete world/hand/translucent/shadow batches before the BSL deferred/final graph can be presented. The initial implementation stages packed geometry synchronously with bounded memory and draw budgets; chunk revision caching and mobile performance validation remain necessary.

## Direct Java terrain color execution

A separate, explicit `optlevi.directTerrainColor=true` contract supports packs with one display-ready `gbuffers_terrain` output (colortex0) and a passthrough final. The bridge replays the selected translated vertex/fragment programs after the original native terrain draw using GL_EQUAL, with depth writes disabled. It preserves native draw-buffer routing and all restored raster/binding state, rejects multisampling/multiple targets/missing inputs and never overwrites the HUD at swap. It is a terrain-only compatibility mode: no final pass, shadows, translucent materials or deferred passes are executed. BSL does not opt in; its full graph must use the semantic provider. A successful submission is not a GPU visibility counter; exact depth matching and device performance still require validation.

## Exact-build absolute camera handoff

The supplied Immersive Storms source identifies the RenderLevel first argument as the level renderer, its player renderer field at 0x430, and the renderer camera Vec3 at 0x614 (Native.hpp / Mod.cpp). On the already gated exact ELF ID only, the existing RenderLevel callback copies this data after forwarding the original call using bounded read-only /proc/self/mem pread calls; no game object pointer is retained or passed to the GLES thread. A denied or failed read or invalid position clears the mailbox; no permission bypass is attempted. On the accepted GLES thread, two different 16-block subchunk origins must reconstruct the grid from the same fresh absolute eye and native model translations with matching camera-relative view/projection. Only then are the coherent camera matrices, near/far and cameraPosition published through the existing runtime. Samples expire after 150 ms; the matcher resets at swap. An explicit provider takes priority. This is a source-backed camera adapter, not a claim of device validation, phase mapping or canonical block metadata. The LGPL source was consulted for ABI facts; no third-party source implementation was copied.

The geometry sampler capture additionally supplies the actual `atlasSize` ivec2 required by BSL when GLES 3.1+ exposes the bound atlas mip dimensions. It checks existing supplied values for conflicts and commits textures and uniforms atomically. On GLES 3.0 or missing dimensions the uniform remains absent, so a shader requiring it cannot silently use invented dimensions. Camera reflection is bounded to 32 attempts per frame.

## Native tessellator material provenance

The independent adapter uses ABI facts and executable signatures documented by the MIT-licensed QYCottage/BedrockTools SDK (Block, BlockTessellator, Tessellator and RenderChunkBuilderBuild; see https://github.com/QYCottage/BedrockTools). Hooks are gated by the exact 1.26.66.1 ELF ID and unique aligned executable matches, and forward all arguments to vanilla. During a real chunk build, emitted vertices and atlas UVs are associated with the native block position and canonical name. The GLES replay matches all four world-space vertices and decoded UVs against these records, then derives mc_Entity and at_midBlock only for state-independent mappings. World changes invalidate the bounded registry; conflicting revisions/materials are rejected rather than picked arbitrarily. Missing new-tessellation path, blocked self-memory reads, mismatched position/UV, state-dependent IDs and previously built chunks remain unsupported. No assertion of full native material compatibility is made.

## Native time and celestial inputs

The exact-build ClientUpdate/LocalPlayer/DimensionId/TimeOfDay/RainLevel/LightningLevel ABI is supplied by Immersive Storms. Level day ticks use the unique aligned executable signature documented by BedrockTools. The client-update hook forwards vanilla first, samples the Overworld player's actual level and weather on its native thread, and publishes only a dimension-correlated, time-limited copy. Java sun angle is calculated from the native tick count and cross-checked against the observed Bedrock angle. The runtime uses that same camera and sun angle for the real light-space matrices, view-space celestial vectors, and fractional/integer camera position. Other dimensions and unverified player-head/biome/light/held-item inputs remain unsupported. No time or weather settings are changed.

## Local-player tick world source

The supplied Immersive Storms 1.26.66.1 Native.hpp and Mod.cpp independently document PlayerTick at RVA 0x0AF5EB10 (void(void*)) and PlayerClient at 0xCA8. The exact-build-only hook forwards the native call once, checks ActorRemoved and local-player identity, and reuses the client world snapshot path when camera/environment data are unavailable. A non-blocking sampling mutex prevents concurrent native world query routes; same-world camera snapshots expire after the existing 150 ms, and world transitions clear them. The GLES consumer still requires the two-chunk camera correlation. This does not infer asynchronous draw phase semantics or enable unverified binaries.

## Device regression: latest(8).log, LOW BSL

The device reached 9,105 cumulative live mesh recognitions, 2,708 client-world samples and zero camera correlation conflicts. The 39 strict-mode relativeEyePosition waiting entries prove the first blocked shader input, not an absence of native geometry. The captured native library is stripped; the named eye getter is not proven callable on the live build. The explicit LOW outdoor mode remains an approximation and does not replace strict input verification. Applying a previously confirmed pack/profile now preserves its mode, and first-time LOW Apply opens the mode chooser instead of silently selecting strict. The controlled input set is published before geometry capture so geometry, shadow and deferred stages share the same frame inputs. Detailed per-frame mesh diagnostics and GL census sampling now run only on report frames, preserving the actual terrain replay and resource/phase processing in intervening frames. This reduces repeated diagnostic work but does not establish device FPS or full semantic phase coverage.

## Device regression latest(9).log

The exact-build eye resolver reports zero for all five named getters. Both BSL requests chose strict native mode, so no terrain batches reached the Java graph. Normal BSL LOW Apply now selects the clearly labeled outdoor compatibility path, and the explicit LOW test can be selected regardless of the prior profile. Strict native mode remains available separately. Rejected frames bypass repeated driver state reads. The GLES regression fixture now includes an active relativeEyePosition in the shadow stage without publishing a native eye getter; it verifies that the controlled path reaches real depth-matched color readback. This is still a partial world renderer and not a full Android gameplay validation.

## Native eye and light discovery (source-only, no new Android release)

`latest(9).log` confirms all five named getters unresolved and no asynchronous provider. Static analysis of uploaded alternate ELF `eb291b883dfdfaff70c4999c2eabd61885ae3e15` found the BedrockTools GetPerspective signature uniquely at 0x8a3e93c, scalar BlockSourceGetBrightness at 0x10372e98, and a separate two-channel BlockSource brightness candidate at 0x10372d1c. The latter calls a chunk decoder at +0x64 -> 0x10bacf88; the chunk decoder expands packed nibbles into low-byte sky and high-byte block. Both new signatures matched uniquely offline, with the decoded BL matching the chunk candidate. The runtime does not use these alternate RVAs: exact supported build and both unique signatures plus BL target agreement are required. Perspective is observed, not changed, using BedrockTools GetPerspective and DynamicThirdPerson's CameraApi client field. First-person eye uses a recent same-client native perspective return plus measured camera inside BedrockTools Actor bounds, following Iris first-person eyePosition semantics. Eye publication is independent of region lookup. Third-person and script-camera head positions, liquid query, exact device signature applicability, full asynchronous material/phase provider and gameplay are not established. No complete shader support claimed.

## Integrated foundation audit (source-only)

The uploaded alternate ELF has a unique 36-byte layer dispatcher at 0x10371348, with distinct virtual calls for layer 0 and layer 1. AllayMC documents layer 1 as the secondary liquid layer. On the exact supported build, a full dispatcher signature must equal the existing independently resolved BedrockTools lookup before the secondary layer is used for measured camera immersion. Conflicting or unknown layers remain unresolved. The GPU mirror now tracks only the actual EBO/VBO revisions read by each mesh, rejecting source mutations but not unrelated uploads. Native provider transactions and observed terrain replay capture world generation and reject stale presentation; pending async manifest slots are retired on world change or after five seconds. Added regression coverage for these mechanisms. The five-phase consumer is still not a native command producer: LeviLamina declarations identify the FrameBuilder and CommandListTaskContext interfaces but are not proof of Android ABI. Exact target ELF or independently verified native producer layout is still needed for a complete world frame; no package/release requested or produced here.

## Full-frame producer inputs and world-owned cache

The original provider ABI offered a GLES-thread camera and uniform call but did not carry native biome or coherent world inputs across the CPU command handoff. The new optlevi_async_set_frame_inputs_v1 extension copies a validated camera, native biome and uniform batch into the still-open manifest, rejects duplicate submission and camera overrides, and publishes them on the selected render thread before accepting draw commands. No ABI v1 function-table layout changed; legacy clients may still publish individually. The explicit provider's translated mesh cache now includes world generation and prunes stale-world GPU objects, preventing reused batch keys/revisions from drawing geometry belonging to a different level. Regression assertions verify producer-owned string and uniform lifetime. The actual Minecraft command producer remains unconnected.

Offline verification on eb291b883dfdfaff70c4999c2eabd61885ae3e15: terrain callback RTTI 0x13a56550, vtable address point 0x13a56508, invocation candidate 0xb7e7534; chunk-layer callback RTTI 0x13ea63d0, address point 0x13ea6388, invocation candidate 0x1186c46c. The latter reads its context argument and captured object fields, then calls other native functions; it is not a GLES draw or a complete-frame provider. All values above are from the alternate library, not the device's e96ddd68541814923c35460f8b99f27a66c51232. No private RVA is installed from these findings.

## Integrated BSL provider validation

The original BSL continuous host fixture now submits reflected packed GLES vertex/index buffers, material face metadata, samplers, camera, biome and world uniforms through the public asynchronous provider. It deliberately executes commands outside Java phase order, destroys the original VAOs before presentation, and reads the presented final pixels; the hand phase is explicitly empty for this terrain fixture. The existing synthetic bound-surface/hand fixtures remain separate coverage for their own contracts. The provider now owns its frame until swap, including rejected frames: observational draw capture cannot overwrite the sealed camera or start candidate replay. A world-generation check also occurs after scene rendering and before presentation. Host-only CI is available via [host-only] in the commit message, with no Android package. These host fixtures are not the Android command producer, or verification of live gameplay.
