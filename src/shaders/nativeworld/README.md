# OptLevi NativeWorld development shaders

These original Java-style shaders target the **existing owned-world geometry
pipeline**: atlas/lightmap lighting, real shadow-map comparison, vertex-stage
water displacement and animated leaf vertices.

**Not included in the installed .levipack.** The current Bedrock 26.66
device logs contain no registered provider or block metadata. Loading this
pack on the phone now would not activate real world effects. It is compiled
against controlled, real GLES geometry in CI to prepare for native integration.

The materials depend on actual verified mc_Entity block IDs (from
block.properties), true mapped geometry/UV/light, camera matrices and a
pre-HUD phase. Shadow sampling only works when the engine has rendered the
shadow caster atlas. MOBILE removes shadows; WORLD/QUALITY enable them.

Reference for a separate published LeviLauncher shadow-map architecture:
https://github.com/fairytail-s/custombuffer (documented for Bedrock 26.52,
not verified on 26.66).
