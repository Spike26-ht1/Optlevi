#pragma once
#include <string>
#include <cstdint>
#include <vector>
#include <utility>
#include <array>
#include "ShaderMeshMapping.h"
#include "ShaderEyeInputs.h"
#include "ShaderLiveMesh.h"
#include "ShaderPackUniforms.h"
#include "ShaderPackProfiles.h"
#include "ShaderCameraMath.h"

namespace modmenu::android::shaderworld {
// Native hook detours must forward, not observe, OptLevi-owned GPU work.
// Nestable and thread-local: the game render thread is never globally muted.
inline thread_local unsigned ownedGpuDepth=0;
struct OwnedGpuScope {
    OwnedGpuScope(){++ownedGpuDepth;}
    ~OwnedGpuScope(){--ownedGpuDepth;}
    OwnedGpuScope(OwnedGpuScope const&)=delete;
    OwnedGpuScope& operator=(OwnedGpuScope const&)=delete;
};
inline bool ownedGpuWork(){return ownedGpuDepth!=0;}
// Ordered fullscreen pass graph. Only buffers actually produced by a pass
// can be read; the initial real frame provides colortex0, not a fake G-buffer.
struct PackTexture {
    std::string sampler;
    int width=0,height=0;
    bool nearest=false;
    std::vector<std::uint8_t> rgba;
};
struct GeometryProgram {
    std::string name,vertex,fragment;
    bool shadow=false;
    std::string enabledProbe;
};
struct BufferScale { unsigned index=0;float width=1,height=1; };
struct Pass {
    std::string name;
    std::string fragment;
    std::vector<unsigned> targets;
    bool finalPass=false;
    // Translated original fullscreen vertex stage; empty for diagnostic passes.
    std::string vertex;
    // Resolve the active conditional DRAWBUFFERS mapping from linked outputs.
    bool routedOutputs=false;
    // Shared pack-level composite textures are attached to the first pass only.
    std::vector<PackTexture> packTextures;
    // Optional GLSL preprocessor-only program.enabled probe. Disabled passes
    // must not compile, allocate targets, or satisfy later dependencies.
    std::string enabledProbe;
    // Pack-wide attachment formats, present only on the first graph pass.
    std::vector<std::pair<unsigned,std::string>> colorFormats;
    // Iris size.buffer.colortexN, sampled with normalized UV coordinates.
    std::vector<BufferScale> bufferScales;
    // Deferred programs run at the opaque/translucent boundary, not at swap.
    bool deferred=false;
    // Selected pack geometry/shadow source pairs, shared on first pass.
    std::vector<GeometryProgram> geometryPrograms;
    std::vector<mesh::BlockRule> blockRules;
    std::vector<custom::Rule> customUniforms;
    std::optional<shaderbridge::camera::ShadowSettings> shadowSettings;
    // Explicit first-party/native terrain framebuffer effect; not Iris G-buffer semantics.
    bool nativeTerrainPhase=false;
    // Explicit pack contract: terrain colortex0 is display-ready color.
    // No deferred/composite graph or shadow/material emulation in this mode.
    bool directTerrainColor=false;
    // UI-only opt-in for a partial real-world preview. Never imported
    // from shader properties and never presented as a complete world.
    bool observedWorldTest=false;
    // Labeled LOW-profile outdoor compatibility mode, selected by the UI.
    // Never inferred from shader properties. Missing player values are
    // approximate; measured camera, environment and geometry remain required.
    bool controlledWorldTest=false;
    // Imported Java pack with default Iris clear semantics on explicitly
    // declared color attachments. Never set by external native providers.
    bool declaredBufferClears=false;
    float eyeBrightnessHalfLife=10.0f;
    // Clear=false history is reflected via enabledProbe; no history buffer
    // is usable without an actual writer in the graph.
};
struct Status {
    bool active=false;
    bool failed=false;
    std::string message;
};
struct RenderMetrics {
    std::uint64_t presentedFrames=0,failedFrames=0,waitingFrames=0;
    // CPU-side GLES submission time, not GPU elapsed time or total FPS.
    float lastCpuMs=0,averageCpuMs=0;
    int width=0,height=0;
};
RenderMetrics metrics();
void requestPipeline(std::vector<Pass> passes,std::string label);
void requestEnable(std::string translatedFragment,std::string sourceLabel);
void requestDisable();
Status status();
// Remains true for a selected pack awaiting native resources, even if its
// first compilation was rejected. False when Off or Disable is selected.
bool captureRequested();
bool nativeTerrainRequested();
// Render-thread-only; true for explicitly opted-in color-only terrain packs.
bool directTerrainRequested();
// Called before leaving a recognized native terrain framebuffer. Requires
// the actual single-sample color/depth attachment, never a fabricated depth.
bool renderNativeTerrainPhase(unsigned framebuffer,int width,int height,std::string& error);
// Called on the game render thread by a phase-aware renderer adapter, with
// a completed, single-sample depth attachment. Never infer phases at swap.
enum class DepthPhase : unsigned { Complete=0, BeforeTranslucent=1, BeforeHand=2 };
bool captureSceneDepth(DepthPhase phase,unsigned framebuffer,unsigned internalFormat,
                       int width,int height,std::string& error);
// Capture a native geometry color attachment with explicitly verified Java
// semantics. The adapter must select the correct phase and attachment;
// an arbitrary native color attachment is not automatically a G-buffer.
bool captureSceneColor(unsigned colortex,unsigned framebuffer,unsigned attachment,
                       std::string const& format,int width,int height,std::string& error);
// Independent light-space resources; the adapter must render actual shadows.
// Obtain the engine-computed camera and selected pack shadow resolution.
// The renderer supplies actual Java sunAngle and cameraPosition first.
bool getShadowCamera(shaderbridge::camera::ShadowCamera& camera,int& resolution,std::string& error);
bool captureShadowDepth(unsigned index,unsigned framebuffer,unsigned internalFormat,
                        int width,int height,std::string& error);
bool captureShadowColor(unsigned index,unsigned framebuffer,unsigned attachment,
                        std::string const& format,int width,int height,std::string& error);
// Typed data from a verified world-rendering phase. Matrices are column
// major and must already use the Java shader's coordinate convention.
struct WorldUniform {
    std::string name;
    unsigned glType=0;
    std::array<float,16> floats{};
    std::array<int,4> ints{};
};
struct UniformMapping {
    std::string nativeName;
    std::string javaName;
    unsigned glType=0;
};
// Either submit native world-state values, or read a verified linked native
// GLES program's actual uniform values using explicit semantic mappings.
// All values expire at the next swap; missing data is never defaulted.
bool publishWorldUniforms(std::vector<WorldUniform> const& values,std::string& error);
bool publishNativeEyeInputs(shaderbridge::eyeinputs::Sample const& sample,shaderbridge::camera::Vec const& camera,std::string& error);
// The adapter supplies verified Java-coordinate absolute eye and actual
// camera-relative model-view/projection, together, on the render thread.
// Publishes coherent geometry and composite matrices for this frame only.
// Named native biome for custom symbolic comparisons; no guessed registry ID.
bool publishNativeBiome(std::string const& name,std::string& error);
bool publishJavaCamera(shaderbridge::camera::Vec const& eye,
    shaderbridge::camera::Matrix const& view,shaderbridge::camera::Matrix const& projection,
    std::string& error);
bool captureProgramUniforms(unsigned program,std::vector<UniformMapping> const& mappings,
                            std::string& error);
// Called after all opaque snapshots and uniforms have been captured, before
// translucent draws. Outputs are borrowed until the next swap; the native
// adapter must consume them using the pack's actual G-buffer semantics.
bool renderDeferred(int width,int height,std::string& error);
unsigned deferredTexture(unsigned colortex);
// A geometry program is not a fullscreen pass. Its attribute ABI and
// output locations are reflected for a native adapter with real meshes.
struct GeometryHandle {
    unsigned program=0;
    std::vector<unsigned> targets; // colortex indices, or shadowcolor indices
    std::vector<std::pair<std::string,unsigned>> attributes;
    bool shadow=false;
};
// Pack textures remain available even while the composite graph waits for world data.
bool acquireGeometryProgram(std::string const& name,GeometryHandle& result,std::string& error);
// Explicit, mapped native mesh and dedicated G-buffer/light-space FBO.
// Attachment slots must match the reflected GeometryHandle target list.
struct GeometryDraw {
    std::string program;
    unsigned vao=0,framebuffer=0;
    int width=0,height=0,first=0,count=0,instances=1;
    unsigned indexType=0; // 0 for arrays; otherwise GL_UNSIGNED_SHORT/INT
    std::uintptr_t indexOffset=0;
    std::vector<WorldUniform> uniforms;
    std::vector<std::pair<std::string,unsigned>> textures2D;
    // Runtime-owned mapped terrain token; mutually exclusive with native VAO.
    std::uint64_t terrainMesh=0;
    // Verified local-to-camera-relative translation, in Java block units.
    // Zero for meshes already in camera-relative space. Per-draw, not cached.
    mesh::V3 terrainOffset{};
    // Optional absolute chunk origin: runtime subtracts the verified
    // double-precision eye on every draw (mutually exclusive with offset).
    std::optional<shaderbridge::camera::Vec> chunkWorldOrigin;
    // Main geometry may use the verified frame camera instead of repeating
    // legacy matrix bindings per draw. Shadow geometry keeps light matrices.
    bool useFrameCamera=false;
    // Native sampler objects are borrowed alongside textures, for this draw.
    std::vector<std::pair<std::string,unsigned>> samplers2D;
};
// Explicit semantic mapping, verified by the native adapter. Never infer
// normals/specular or lightmap meaning from a texture object or unit number.
struct NativeSamplerMapping {std::string nativeName,javaName;};
bool captureGeometryTextures(unsigned nativeProgram,
    std::vector<NativeSamplerMapping> const& mappings,GeometryDraw& draw,std::string& error);
// Actual world viewport (not shadow-map dimensions). Call before shadow
// draws if their programs need viewport built-ins.
bool beginJavaFrame(int width,int height,std::string& error);
bool drawGeometry(GeometryDraw const& draw,std::string& error);
// Inputs are mapped Java camera-relative world meshes, not screen quads.
// Owns light-space attachments and performs the opaque/translucent split.
// Per-draw material uniforms and textures must describe the supplied mesh.
bool renderShadowScene(std::vector<GeometryDraw> const& opaque,
                       std::vector<GeometryDraw> const& translucent,std::string& error);
// Actual block state must already be normalized to Java names/properties.
bool translateTerrainQuad(std::string const& canonicalName,mesh::State const& states,
    std::array<mesh::NativeVertex,4> const& vertices,mesh::V3 center,
    std::array<mesh::JavaVertex,4>& output,std::string& error);
struct TerrainQuad {
    std::string canonicalName;
    mesh::State states;
    std::array<mesh::NativeVertex,4> vertices;
    mesh::V3 center;
};
// Metadata must come from the native chunk builder, in the same order as
// the index groups. Neither texture coordinates nor positions identify blocks.
struct TerrainFaceMetadata {
    std::string canonicalName;
    mesh::State states;
    mesh::V3 center;
};
// Vertices are decoded, verified native attributes in a single coordinate frame.
// Local meshes use GeometryDraw::terrainOffset at draw time. Indices
// are six per face in draw order; baseVertex follows GLES signed semantics.
bool assembleIndexedTerrainQuads(std::vector<mesh::NativeVertex> const& vertices,
    std::vector<std::uint32_t> const& indices,int baseVertex,
    std::vector<TerrainFaceMetadata> const& metadata,
    std::vector<TerrainQuad>& output,std::string& error);
// A verified packed RenderChunk draw, not an arbitrary native VAO.
// Attribute locations refer to the currently bound native VAO. The adapter
// supplies the verified packed-light component and affine coordinate mapping.
struct PackedTerrainSource {
    unsigned position=0,color=0,uv=0,light=0;
    // Observed RenderChunk ESSL_310 reads a_texcoord1.y for light levels.
    // External providers MUST explicitly verify the component on their build.
    unsigned lightComponent=1;
    unsigned indexType=0;
    std::uintptr_t indexOffset=0;
    int baseVertex=0;
    mesh::V3 scale{},translation{};
};
bool capturePackedTerrainQuads(PackedTerrainSource const& source,
    std::vector<TerrainFaceMetadata> const& metadata,
    std::vector<TerrainQuad>& output,std::string& error,bool uploadOnly=false);
// The native adapter supplies verified faces and per-draw inputs. Uses
// the selected geometry/shadow program with a generated mapped VAO.
bool drawTerrainQuads(GeometryDraw const& draw,std::vector<TerrainQuad> const& faces,std::string& error);
// Execute the selected translated terrain program immediately while the real
// native packed buffers and samplers are still bound. Only geometry-derived
// inputs are available; material IDs, absolute camera, and phase semantics
// are never invented. Results stay in a private framebuffer.
// Capture actual indexed/array vertex streams using the native upload mirror.
// This is source geometry, not an inferred phase or a finished Java VAO.
bool recognizeNativeMesh(unsigned nativeProgram,shaderbridge::materialcontract::Family family,
    unsigned mode,int count,int first,int instances,unsigned indexType,std::uintptr_t indexOffset,
    int baseVertex,shaderbridge::livemesh::Mesh& output,std::string& error);
bool replayObservedTerrainDraw(unsigned nativeProgram,int count,int instances,
    unsigned mode,unsigned indexType,std::uintptr_t indexOffset,int baseVertex,
    std::string& error);
struct ObservedTerrainBuffers {
    unsigned framebuffer=0;
    int width=0,height=0;
    std::vector<unsigned> targets; // attachment slot -> Java colortex index
    unsigned batches=0,faces=0;
};
// Borrowed only on the owning EGL context and until swap. NOT a verified
// complete world G-buffer. No deferred phase or shadow resource is implied.
bool observedTerrainBuffers(ObservedTerrainBuffers& out);
// Private output only, valid on the render thread until the next swap.
bool executeObservedTerrainGraph(unsigned& framebuffer,std::string& error);
// Only the explicit World Test mode can copy its successful private output
// to an inset of the native framebuffer; the rest of the frame is unchanged.
bool presentObservedWorldTest(int width,int height,std::string& error);
bool presentObservedTerrainDepthMatched(unsigned framebuffer,int width,int height,std::string& error);
// The adapter owns stable chunk/batch identity and revision. Revision MUST
// change if any mapped input changes (including local positions, block state,
// light, UV, topology). Per-draw terrainOffset does not invalidate local meshes.
// Empty faces are permitted on a cache hit.
// No GL names escape the cache; tokens expire on release/pack/context change.
bool prepareTerrainMesh(std::uint64_t batchKey,std::uint64_t revision,
    std::vector<TerrainQuad> const& faces,std::uint64_t& token,std::string& error);
bool releaseTerrainMesh(std::uint64_t token);
// One native draw submission: capture current materials, reuse a revision
// matched mesh or decode the bound buffers on a miss. The adapter supplies
// verified block metadata, coordinate mapping, and phase/program selection.
// On success, output is ready for WorldBatch or shadow draws in this frame.
bool preparePackedTerrainDraw(unsigned nativeProgram, PackedTerrainSource const& source,
    std::uint64_t batchKey,std::uint64_t revision,
    std::vector<TerrainFaceMetadata> const& metadata,
    std::vector<NativeSamplerMapping> const& mappings,
    GeometryDraw const& prototype,GeometryDraw& output,std::string& error);
// All batches must use real, mapped Java-convention vertices and actual
// per-draw uniforms/textures. The engine owns the world FBOs and phase order.
// The provider supplies draw state (including whether a batch is translucent).
// Optional GLES state captured from a semantically verified native draw.
// Applies to main world batches only; light-space state remains independent.
struct NativeRasterState {
    unsigned depthFunc=0,srcRgb=0,dstRgb=0,srcAlpha=0,dstAlpha=0;
    unsigned equationRgb=0,equationAlpha=0,cullMode=0,frontFace=0;
    std::array<float,4> blendColor{};
    std::optional<std::array<int,4>> scissor;
};
struct WorldBatch {
    GeometryDraw geometry;
    bool blend=false,depthWrite=true,depthTest=true,cull=false;
    // Optional verified CPU faces instead of a pre-mapped VAO.
    std::vector<TerrainQuad> terrainFaces;
    std::optional<NativeRasterState> raster;
};
bool captureNativeRasterState(WorldBatch& batch,std::string& error,bool allowScissor=false);
struct WorldScene {
    int width=0,height=0;
    std::array<float,4> fogClear{};
    std::vector<WorldBatch> opaque,hand,translucent;
    std::vector<GeometryDraw> shadowOpaque,shadowTranslucent;
};
// Prepares the current world frame, without presenting or replacing the HUD.
// Composite/final are executed by beforeSwap after this succeeds.
bool renderJavaWorldScene(WorldScene const& scene,std::string& error);
// Complete the mapped world at a VERIFIED pre-HUD boundary. Destination is
// the actual world color framebuffer selected by the native adapter (0 is
// allowed only when the adapter has verified it is the pre-HUD backbuffer).
// A successful call prevents beforeSwap from drawing over the native HUD.
bool presentJavaWorldScene(unsigned framebuffer,int width,int height,std::string& error);
// Phase-aware provider transaction. The caller explicitly seals every phase
// (including empty phases) and guarantees borrowed GL object lifetime until
// finish. Tokens expire at swap/context change. No inferred phase boundaries.
enum class NativeWorldPhase : unsigned { ShadowOpaque,ShadowTranslucent,Opaque,Hand,Translucent };
bool beginNativeWorldFrame(int width,int height,std::array<float,4> const& fog,
    std::uint64_t& token,std::string& error);
bool submitNativeWorldBatch(std::uint64_t token,NativeWorldPhase phase,
    WorldBatch const& batch,std::string& error);
// Called while a verified indexed terrain draw is bound. Draw count must
// agree with six indices per metadata face on a cache miss.
bool submitBoundPackedTerrainBatch(std::uint64_t token,NativeWorldPhase phase,
    unsigned nativeProgram,int indexCount,PackedTerrainSource const& source,
    std::uint64_t batchKey,std::uint64_t revision,
    std::vector<TerrainFaceMetadata> const& metadata,
    std::vector<NativeSamplerMapping> const& mappings,
    GeometryDraw const& prototype,std::string& error);
bool sealNativeWorldPhase(std::uint64_t token,NativeWorldPhase phase,std::string& error);
bool finishNativeWorldFrame(std::uint64_t token,unsigned verifiedPreHudFramebuffer,std::string& error);
bool abortNativeWorldFrame(std::uint64_t token);
// On the selected render thread, a provider owns the frame even after
// rejection/finish until swap. Observed fallback must not overwrite it.
bool nativeProviderOwnsFrame();
// Actual GLES hook dispatch; returns true when an armed command was consumed
// or rejected. A missing arm is ordinary vanilla drawing.
bool consumeArmedNativeDraw(unsigned program,unsigned mode,int count,int first,int instances,
    unsigned indexType,std::uintptr_t offset,int baseVertex);
void beforeSwap(int width,int height);
void stop();
} // namespace modmenu::android::shaderworld
