# OptLevi JavaTerrain 0.1

Original Java-style vertex and fragment shaders for the explicit direct terrain
color compatibility mode. Uses actual RenderChunk vertex data, atlas, lightmap,
and face normals; the terrain color is depth-tested on the native game target.
The final shader is passthrough. It is not a BSL port and does not provide water,
shadow maps, sky changes, or deferred/composite support. Device behavior and
performance are not yet verified; unmatched draws remain native.
