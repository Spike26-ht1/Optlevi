# OptLevi Deferred Probe

Original Java shaderpack for testing OptLevi's captured opaque terrain path.
It uses the actual atlas, lightmap, vertex tint, surface normal and depth.
The geometry pass writes colortex0 (albedo/light) and colortex2 (normal);
the deferred pass shades and visibly tints terrain cyan; final presents it.
No BSL source, fake block IDs, guessed eye inputs or shadow programs.
No full entity, hand, sky, water or HUD renderer is claimed.

Requires the shadowless observed-world graph support added with this pack.
Import the ZIP, select it and Apply. Native depth-match presentation is
partial terrain only; a private inset may appear if the live boundary is
unavailable. Host tests cannot establish Minecraft device behavior.
