# Native engine integration
Source baseline: BedrockTools 1.5.12 (MIT, RadiantByte), SDK World/Render offsets, potion HUD and xmake lock. https://github.com/QYCottage/BedrockTools
The EnTT v3.16.0 SDK is used read-only on the existing exact-build client callback. Its native ABI has not yet been validated on the target phone. The dependency license is included in the packaged mod.
Iris program fallback semantics: https://shaders.properties/current/reference/programs/gbuffers/ and https://shaders.properties/current/reference/programs/shadow/.
This change expands program selection, not native mesh coverage: entities, particles and other non-terrain geometry still require verified native submissions. No guessed block/sky light, immersion or active-effect interpolation is published.

## Gold Mine V2 evidence
The supplied archive contains compiled ESSL_310 shader variants for RenderChunk, Actor, ItemInHand, Sky, SunMoon, Stars, Clouds, Weather, EndPortal and Cubemap. Reflection confirms model arrays, packed terrain UV/lightmap semantics, sky/fog color, separate actor bone transforms and weather-specific inputs. Material families are conservative candidates, not phase proof. Immersive Storms has the same GNU build ID as the OptLevi gate and provides the live client/player renderer/region chain and exact GetBiome ABI. Do-A-Barrel-Roll and libDiagonalConnections have other layout/build evidence; their offsets must not be substituted indiscriminately. No original compiled materials are redistributed or modified.

Modern desktop GLSL scalar vec4 fragment outputs are lowered into conditional, named color-slot globals before routing. Array, integer and interface outputs remain explicitly unsupported. The real host GLES fixture verifies output reflection; this is not a full semantic SPIR-V backend.

Non-terrain CPU mesh conversion is available through the separate optlevi_submit_surface_v1 extension of the native provider ABI. It maps real rigid or eight-bone single-index vertices into the Java ABI, uses explicit texture/lighting/entity semantics, and owns uploads until the native frame is finished or aborted. The automatic internal actor/hand/sky/particle acquisition and verified phase adapter are still required; the extension does not guess those inputs.

## Live mesh recognition
Gold Mine's Newb Actor declares single bone indices and eight bone matrices; weather and chunk variants also declare instance streams. LeviLamina's client Mesh/Tessellator declarations are useful references, not an Android ABI. OptLevi now decodes real GL_TRIANGLES array/indexed draw streams from the revision-checked CPU buffer mirror, merging interleaved ranges and preserving typed vertex values. Invalid topology, instancing, packed component formats and missing streams are rejected. The render bridge recognizes bounded live meshes per material family. This is not yet a phase-aware actor submission or complete gameplay renderer.

Instanced live input streams now preserve their native GLES attribute divisors separately from per-vertex streams. Capture budgets bound decoded memory as well as raw buffer reads. This does not automatically establish the shader-specific meaning of each instance column.
