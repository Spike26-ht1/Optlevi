# Native engine integration
Source baseline: BedrockTools 1.5.12 (MIT, RadiantByte), SDK World/Render offsets, potion HUD and xmake lock. https://github.com/QYCottage/BedrockTools
The EnTT v3.16.0 SDK is used read-only on the existing exact-build client callback. Its native ABI has not yet been validated on the target phone. The dependency license is included in the packaged mod.
Iris program fallback semantics: https://shaders.properties/current/reference/programs/gbuffers/ and https://shaders.properties/current/reference/programs/shadow/.
This change expands program selection, not native mesh coverage: entities, particles and other non-terrain geometry still require verified native submissions. No guessed block/sky light, immersion or active-effect interpolation is published.
