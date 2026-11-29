# Xendroid+: what is worth taking, and the first batch

2026-11-29, cloud session. Branch `ccr-f46b1c77-bod18b`, cut from
`claude/merge-1124` (`57c7e2c`).

## What Xendroid+ is

[Xendroid+](https://github.com/phforner0/Xendroid-Plus) (phforner0) is a
separate fork of XenDroid, released as v0.4.0 on 2026-11-28 (`37d0c53f1`).
Upstream XenDroid (`rfandango/XenDroid`) has not moved since 2026-08-20, and
our `x360/` subtree is already at its head (`779680a`). Xendroid+ started
from the same `779680a`, so the two forks compare file by file, but it
shares no git history with it (a fresh import), so there is nothing to merge
as such: about 1,060 commits, 535 core files changed, 101 of them files we
changed too. Changes are taken one at a time.

**Licence.** Xendroid+ is AGPL-3.0. GPL-3.0 allows combining with it, but
what we copy keeps the AGPL's terms, including its network clause (section
13). Prefer the same fix from `has207/xenia-edge` (BSD, the Xenia branch for
ARM that both forks track) where one exists. Commits here say which source
each change came from; `boosted/docs/STATUS.md` has the licence note.

**Evidence.** Every number below is Xendroid+'s, on a POCO F7 (Snapdragon 8s
Gen 4, Adreno 825, Turnip V36 to V38, sysmem). None is measured on our
devices. Their November defaults ("Wave 6/7": the async submit worker,
present timing, W^X dual mapping, the indirect-call cache, code alignment,
HLE memcpy) were promoted with no numbers in the repository and several
needed fixes within days: not taken.

## Batch 1 (this branch): bugs in code we share

| Commit | Fix | Source |
|---|---|---|
| `72644a9` | MMIO loads byte-reversed: the LDR/LDAPR + REV special case, and `MMIOAwareLoad` without a swap | xenia-edge `2cdfb45`, `d739588` |
| `51a8529` | Manual-reset event set keeps waiters a reset would strand; a pulse no longer sleeps 10 us under the caller's locks | xenia-edge `921c5d3`, `803823b` (Herman S.'s adaptation, Xendroid+ `4e400e373`) |
| `96c5646` | `stwcx.` ABA (NFS Most Wanted: crash in ~40% of launches, then 0 of 14); the native path needs LSE | Xendroid+ `3a76eef78`, `bfecd7ce2` (adapted: x8 and x17, not x4 and x5; LDAPR kept) |
| `f8eb62f` | Shader translations published before their bindings were complete (null pipelines, stale layouts) | Xendroid+ `01d57d4ed` |
| `d9682d7` | In-pass resolve destination aged out of the LRU while in use | Xendroid+ `31cab647c` |
| `b22c6ab` | Empty texture fetch lost its swizzle's constant 1s (Halo 4's videos invisible) | Xendroid+ `4bc9274d0` |
| `8c48d85` | Two threads alerted at once raced on one global slot | Xendroid+ `a13ad8e12` |
| `eb92972` | `vexptefp`/`vlogefp` did not flush denormals | Xendroid+ `2c304e1fb` |

Checked and left: their HWCAP_LRCPC bit fix (we already read bit 15), their
LDAPR SIGBUS (our level 2 tests alignment), their LDAPR/STLR MMIO decode (we
have it).

**What to watch on the phone.** The `stwcx.` change is the riskiest: a
livelock would show as a guest thread at 100% in a lwarx/stwcx. loop (the
sixteen-try fallback is meant to rule it out). The event pulse change alters
how every host event pulse wakes waiters. Fable II's stall work should be
re-checked on this build before reading anything into its numbers.

## Batch 2 (next): performance, measured on their device

| Change | Their result | Commits | Effort |
|---|---|---|---|
| Submissions every 100 draws for 16 submissions after the GPU is drained | NFS 12.5 to 18.9 fps; no cost where not drained | `562405fec` | S |
| No "0 x anything = 0" in vertex shaders (`spirv_vs_relaxed_math` bit 1) | Gears 3 -4.1 ms, Reach -1.4 ms | `f46cea46b` | S |
| Implicit LOD in shaders (`spirv_texture_implicit_lod`) | Forza -1.6 ms (-7%), Gears 3 -1.4 ms | `e45ce06ba`, `d85b93ef3` | S |
| Texture loads by cache line, straight into the image | +3.7% then +4.5% fps | `d5d830945`, `3d52e1a3e`, `222ef6270`, `17abb793f`, `fc5283400` | M |
| Skip EDRAM transfers a clear overwrites | Forza -1.1 to -1.4 ms | `17b844b93`, `0080f3942`, `6ab5830f2` | M |
| 4x MSAA depth (and simple passes) drawn into the 1x surface | Reach -2.9 ms; Gears 3 25 to 30 fps | `44b2f6fef`, `0080f3942` | M-L |
| Resolve copy-back only when the CPU reads it | NFS 18.6 to 21.2 fps; complements our `readback_resolve_defer` | `bd12294c0`, `0e5828df3` | M |
| Descriptor set reuse, last texture/view lookup | RDR 3,530 to 951 sets a frame; `GetView` 2.5% to 0.5% | `e445ee4d9`, `877396275` | S each |

## Settings we already have, to A/B on the phone (no code)

- `guest_scheduler_lean_yield`, `guest_scheduler_park_yield_spinners` (off):
  their equivalent took Crysis 3's guest threads from ~480% to ~270% of a
  core and 10.7 W to 9.8 W at the same frame rate.
- `vulkan_allow_present_mode_mailbox = false`: with mailbox the picture froze
  112 s after minutes of play on HyperOS; FIFO ran 33 min without.
- Fable II: `depth_float24_convert_in_pixel_shader = true` (step 3 of
  `boosted/docs/FABLE2.md`).

## Their method, worth copying

Discard the first launch after a long idle (1.7x slower). Order A/B arms
mirrored (ABCDDCBA) so heat drift weighs equally. At a frame cap, judge by
GPU ms per frame, not fps. Forced GPU clocks were lost after a pause and
later recorded as no effect.
