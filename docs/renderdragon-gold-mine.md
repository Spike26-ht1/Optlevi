# User-supplied RenderDragon resources — verified investigation

Based on a read-only examination of the uploaded gold_mine.zip. Do not commit
the raw supplied materials, user logs, proprietary game shaders or wheel.
Reproduce the metadata audit with:
    python3 scripts/research-gold-mine.py /path/to/gold_mine.zip --output /tmp/optlevi-resource-audit.json

### Contents
- 289 archive entries; unpacked RenderChunk material.json format version 26.
- RenderChunk: Opaque, AlphaTest, Transparent, DepthOnlyOpaque,
  DepthOnlyAlphaTest; each has 12 flag combinations for Instancing, Seasons,
  RenderAsBillboards and Dithering (60 variants).
- 13 other .material.bin binaries (Actor, cloud, sky, hands etc.).
  The raw RenderChunk.material.bin is **not** included, only unpacked files;
  material schema version 26 is not proof of Bedrock 26.66 provenance.
- Partial Newb X project: material RenderChunk vertex/fragment.sc, actor,
  weather, sky and BUILTIN_* uniform overrides. Its vertex.sc consumes the
  same u_model[0], u_view/u_proj and four terrain attributes found on device.
  Plant motion uses nlWave, water uses nlWater; tree detection is heuristic
  (color and local position), not a verified Java block identifier.
  **newb/main.sh** and **bgfx_shader.sh** are missing from the upload. The
  upstream MIT-licensed source tree at https://github.com/devendrn/newb-x-mcbe
  includes them; do not copy compiled releases without checking their license.
- GodRays 1.0.4 source: native RenderStage observer with strict binary
  signature check, EGL presentation and depth-assisted screen-space rays.
  Its stage signature has NOT been validated for Minecraft 26.66. No license
  file was present in the supplied GodRays source ZIP.
- Immersive Storms source: hooks weather, particles and RenderLevel using
  hardcoded native RVAs and field offsets (unsafe to transfer to 26.66).
  Its supplied license is LGPL-3.0.

### Verified 20-byte RenderChunk attribute layout from game log
| Attribute | GLES storage | Stride | Byte offset |
| --- | --- | --- | --- |
| a_position | 4 x GL_HALF_FLOAT (shader may consume vec3) | 20 | 0 |
| a_color0 | 4 x normalized GL_UNSIGNED_BYTE | 20 | 8 |
| a_texcoord0 | 2 x normalized GL_UNSIGNED_SHORT | 20 | 12 |
| a_texcoord1 | 2 x normalized GL_UNSIGNED_SHORT | 20 | 16 |

The original ESSL 3.10 shader reconstructs atlas UVs and lightmap coordinates
from *bit-packed normalized* ushort values; simple floating UV passthrough
is not equivalent. u_model[0] contains different translations across
chunk draws; do not assume a static model transform.

### NEW: uploaded latest.log includes actual geometry survey
Some frames describe UI-only programs, while a scene sample includes:
    program=150, FBO=0, flags=219, countRange=114-4182, samples=24
Flags=219 means indexed(128)+terrain-signature(64)+scissor(16)+cull(8)
+depth-write(2)+depth-test(1). This is a candidate terrain draw, not a
verified Bedrock render phase. The scissor bit is an important discovery:
OptLevi deliberately rejects replay of unverified scissor state. Collecting
the actual scissor and viewport extents in the next diagnostic build will
support safe viewport mapping rather than disabling the safeguard.
Both logs still report: Native draw provider: not registered; callbacks=0.

### Proposed implementation paths
1. Native material route: compile an original RenderChunk shader with verified
   packed UV/light behavior, then test through a version-compatible material
   loader. This can animate water/leaves without recreating full Java BSL.
2. Java pack route: provide block identity, camera, frame phases, chunk
   geometry revisions and shadow caster data to the exported OptLevi World
   Provider API before applying Java shadow/deferred passes.
3. Do not reuse unverified GodRays signatures or Immersive Storms RVAs;
   require exactly the right Minecraft binary and a safe fallback.

### CPU geometry mapping correction

The unpacked Opaque/0 ESSL_310 vertex source defines an exact bitwise
reconstruction for normalized ushort atlas and lightmap values:
`raw=round(a_texcoord0*65535)` and the 15-bit sign/mask split;
lightmap levels are `((raw.y>>4)&15,raw.y&15)`. OptLevi now
uses this exact integer decomposition rather than the old `fract(2*uv)`
approximation, which visibly wrapped the maximum 0xFFFF input to 0.
The converted Java light coordinates are mapped to 16-level texel centers
after unpacking, not guessed by fractional float scaling. The known
ESSL_310 shader uses light component 1 (Y); this default is documented,
but a provider for another layout must still verify its own channel.
CI tests cover 0xFFFF, 0x8000 and 0x1234 boundary/nibble cases.


### Expanded compiled-material and Levi source inventory

The audit now reads the binary wrapper of all 13 user-supplied .material.bin
files without executing bundled Python wheels or redistributing shaders. It
validates the RenderDragon.CompiledMaterialDefinition wrapper, records the
embedded material name, schema version and ESSL_310 / SPIRV / DXIL marker
counts. Marker occurrence counts are **not** variant counts and cannot prove
that a shader is bound in the running game. The uploaded ZIP has no compiled
RenderChunk.material.bin, but it does contain the unpacked RenderChunk source
and all 13 other compiled materials.

The audit also opens both nested source ZIPs read-only and reports hooks and
licensing indicators. The GodRays 1.0.4 documentation claims signature/RVA
verification against Minecraft 1.26.66.1 ELF build-id
`e96ddd68541814923c35460f8b99f27a66c51232`; Immersive Storms likewise
checks that exact ELF build-id before using private RVAs. These are claims
**supported by supplied source**, not direct verification of the user's
currently running game or safe permission to copy undocumented offsets into
OptLevi. The GodRays ZIP has no LICENSE; the Immersive Storms ZIP includes an
LGPL license. No third-party code has been copied into OptLevi.

### Exact-build native RenderStage/RenderLevel probe (observation only)

The GodRays 1.0.4 source README and Immersive Storms native source both
identify the same **1.26.66.1 ARM64 ELF Build ID**
`e96ddd68541814923c35460f8b99f27a66c51232`. GodRays documents a
compositor RenderStage render RVA of `0x0AC18DE8`; Immersive Storms uses
RenderLevel `0x0B7A3C80`, RenderMesh `0x0B76A3CC` and a material-name
function `0x117A9438` on **that exact game build only**.

The OptLevi `ShaderBedrockBuildProbe.h` now inspects the loaded Minecraft
GNU ELF Build ID and whether these RVAs fall inside executable PT_LOAD segments.
It logs one concise result, throttled to at most once per 180 presentations.
If the loaded game is absent or has another Build ID, **all private RVA
assumptions are rejected**. Executable-range checks do not confirm the
functions' calling conventions or semantic phases: this build deliberately
performs no private function hooking, dereferencing game objects, or
shadow-map replay. Device logs must confirm a matching Build ID before
considering a separately gated, observation-only RenderLevel hook.

### Newb material-side uniforms vs. native geometry

The uploaded `Materials/Newb/common/material.json` explicitly overrides
17 named uniforms to `BUILTIN_Minecraft*` values, including
`CameraPosition`, `LastCameraPosition`, `CameraFacingDirection`,
`SunDirection`, `TimeOfDay`, `ElapsedFrameTime`, `WeatherID` and
`BiomeID`. These are evidence of a **custom RenderDragon material route**
for environment/camera data, **not** proof that stock compiled RenderChunk
programs expose those uniforms. Material-ID availability is not established
by that override list.

The Newb `RenderChunk/vertex.sc` consumes
`a_position/a_color0/a_texcoord0/a_texcoord1`, matching the observed
20-byte chunk layout. Its `Actor/vertex.sc` also consumes `a_normal`
and `a_indices`: entity geometry cannot be passed through the chunk
converter without an explicit, separately verified attribute mapping.
Newb water/plant classification is based partly on the packed vertex
color and local geometry, not on stable Bedrock block IDs, so it cannot
substitute for the block-property mapping required by a general Java
shader loader.
