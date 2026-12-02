# RenderDragon phase executor audit

Read-only analysis of supplied ARM64 ELF build ID eb291b883dfdfaff70c4999c2eabd61885ae3e15. This differs from the installed target e96ddd68541814923c35460f8b99f27a66c51232. No addresses in this report may be called or installed as hooks on the latter build.

Run the offline inventory with Python 3:

    python scripts/research-renderdragon-phases.py libminecraftpe.so -o renderdragon-phase-evidence.json

The script follows ordinary AArch64 RELATIVE relocations from RTTI name to typeinfo to primary libc++ callable vtable. It validates nine executable slots and reports the slot-six invocation candidate, plus the direct tail-branch target where the observed forwarding pattern matches. It intentionally rejects ELFs without the required ordinary section-backed RELA tables. Classifications derive from the explicit template argument group, not the complete registry component list.

## Results on the supplied ELF

186 candidate names, all with relocation-backed invocation candidates:
- 8 command construction, render-layer, queue, and frame-end candidates
- 84 extraction predicates
- 94 batched-task wrappers

Across these categories: 58 opaque, 43 alpha-test, 68 transparent, 2 stencil-write, 7 special, 8 producer-family candidates. These are name/relocation classifications, not observed draw counts or proof of runtime ordering.

All 94 batched-task wrappers forward their two context arguments to one of two common executors:
- 83 -> 0x1182b26c
- 11 -> 0x11856de4

Example opaque SceneObject predicate 0x118ed0d8 is a Boolean selection function, not a draw executor. The corresponding batched-task wrapper candidate 0x118ed1a4 forwards to 0x1182b26c. The opaque static cascaded shadow predicate 0x118f60e8 and batched-task wrapper candidate 0x118f61b4 provide another example. The first-person hand candidates include 0x11911dcc (predicate) and 0x11911e98 (batched-task wrapper).

The common executor reads a halfword from the nested execution context at +8 after loading its pointer from the first argument at +8. It passes this halfword along with four halfwords from its second argument at +0xf8 through +0xfe to 0x11d9a7d0. That routine uses the halfword as an index into 320-byte records and writes four halfwords at offsets +0x10 through +0x16 in the selected record. The same identifier is passed to 0x11d9aa74 and 0x11d9aa24, which address the same record array. This is consistent with BGFX view state configuration; it is not sufficient to assert the complete native object ABI.

## Integration consequence

A shared executor hook by itself cannot recover the original template phase: the forwarding wrapper discards the callable receiver. Preserve wrapper identity alongside the candidate view identifier, then establish the per-frame view-to-render-item association at the actual GLES submission boundary. Distinct view identifiers, separate frame generations, and actual material/mesh provenance must be verified before creating the existing OptLevi async manifest. Registry predicates must not be mistaken for submission events. Shadow-only variants, hand geometry and UI exclusion require explicit handling. No phase mapping has been enabled and no new build has been generated.

Local audit completed successfully and assertions verified the 186 counts, both shared executors, and the prior chunk construction candidates. The JSON is derived from the supplied ELF, not from gameplay on the installed target.
