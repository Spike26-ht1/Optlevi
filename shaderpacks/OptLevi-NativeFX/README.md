# OptLevi NativeFX 1.1 — mobile color grading

The shipped first-party shader operates over actual frame color via the
verified GLES3 backbuffer path. It does **not** fabricate shadow maps,
animated vertex geometry, or world-space lighting.

- MOBILE: one fullscreen pass, near-neutral filmic grade, fastest.
- BALANCED: one fullscreen pass, distinct cooler shadows and warmer bright
  areas; no costly multi-pass bloom.
- CINEMATIC: three passes, half-resolution bloom and restrained sharpening.
  Best for higher-performance devices.

Exposure is intentionally lowered compared with NativeFX 1.0 after user
screenshots on the PowerVR Rogue GE8322 showed clipping and FPS reductions.
The postprocess can also affect the game HUD because the swap boundary is
after UI rendering. True world shadows/water waves/foliage motion require a
verified native material or world-phase provider, not RGB-only grading.
