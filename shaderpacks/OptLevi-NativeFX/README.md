# OptLevi NativeFX 1.0 — mobile visual shader

Single bundled experimental shader designed for the currently working Android GLES3 composite runtime.

- MOBILE: one pass, noticeable cool shadow/warm highlight grade, contrast, color and vignette.
- BALANCED: half-resolution 7-tap bloom plus local 5-tap detail and color grade.
- CINEMATIC: stronger but bounded color, bloom and contrast.

Uses the actual frame rendered by Bedrock, captured at the EGL swap. The capture may contain the HUD, so the effect is not separated by world geometry. There is no synthetic depth, shadows, block identity, normal maps or BSL compatibility claim. The pre-HUD native provider remains under development.

This is the only first-party shader bundled with OptLevi; user-imported shader ZIPs are not deleted.
