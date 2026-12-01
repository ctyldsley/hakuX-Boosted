# What the Xbox 360 recompilations do that hakuX could use

Research done 2026-12-01 from source and docs; nothing downloaded. [src] means read in source or docs. [inf] means inferred.

## Context

- Recompa (https://recompa.app/index.json) lists about 70 Android 360 recompilations. Nearly all are built on ReXGlue (https://github.com/rexglue/rexglue-sdk): XenonRecomp-style code generation plus Xenia's runtime and GPU code. So the GPU lessons come from the same Xenia Vulkan code as ours and should port closely.
- FableDroid (https://github.com/hardsilinder/FableDroid), the Fable II Android port, is rated 1.4/5. Recompiling doesn't make Fable work by itself. 99% of its functions have been hand-decompiled.

## Ranked techniques

1. **Treat call/return as a guess. On a miss, reset the stack; never try to resync.** This is the class fix for the Fable stackpoint overflow (see HANDOFF, 2026-12-01).
   - Dolphin's JitArm64 does this (`WriteBLRExit`, `ResetStack`, `FakeLKExit`, `HandleStackFault`) [src]:
     - A guest `bl` pushes {host return address, guest return PC} and makes a host `bl`.
     - A guest `blr` compares the guest PC. If it matches, `ret`. If not, SP goes back to a stored base and control jumps to the dispatcher.
     - A guard page catches a runaway stack.
   - Recompilations make guest calls into host calls and cross-function branches into must-tail calls. Guest setjmp/longjmp become host setjmp/longjmp keyed by the guest buffer. Each guest fiber gets its own host fiber [src].
   - For hakuX:
     - Keep an "innermost host-to-guest entry SP" that each entry thunk saves and restores, with a sentinel frame that always mismatches.
     - On an unconfirmed landing, return to that base, not into the dead frames.
     - Keep the stackpoint search only for a longjmp across a host C++ callback, and bound it.
   - About 1 to 2 weeks [inf]. Risk: no live guest state may sit in host frames across calls.
2. **Explicit ARM memory ordering.**
   - `sync` and `eieio` become a seq_cst fence; `lwsync` becomes an acq_rel fence.
   - `lwarx`/`stwcx.` become a value-based CAS (ReXGlue `codegen/builder/system.cpp` and `memory.cpp`) [src].
   - The FH2 port lists real barriers on ARM as a fix. Low effort. Check what a64 emits today.
3. **Seed function discovery from the binary:** `.pdata`, millicode patterns, RTTI vtables, `mtctr`/`bctr` jump tables (ReXGlue codegen-pipeline.md) [src]. These give whole-function compiles and real switches. Use them as hints, keeping the dynamic fallback.
4. **Keep registers in host registers per function**, with liveness analysis rather than trusting the ABI (ReXGlue "Non Volatile Live Ins") [src]. High effort.
5. **Shader translator flags from FableDroid, measured on an Adreno 740 with Turnip** (`thirdparty/rexglue-sdk-android.patch`, `docs/ANDROID_PERFORMANCE.md`) [src]:
   - Relaxed SM3 zero-multiply: 14.6 to 17.1 fps.
   - Implicit-LOD sampling: 17.1 to 18.1 fps.
   - Unsigned-texture and gamma-only paths: 18.1 to 21.7 fps.
   - Also in the patch: structured forward jumps instead of a PC switch loop.
6. **Less render-target and EDRAM traffic** [src]:
   - Upload shared memory at the start of a submission instead of splitting the render pass: 26.9 to 29.6 fps.
   - Skip RT copies before full-screen clears: 23.7 to 29.6 fps.
   - Skip float24 to unorm24 to float24 depth-to-depth transfers.
   - They counted about 140 render-pass breaks a frame.
7. **Pipeline storage.**
   - The "a+" read-at-EOF bug is already fixed in hakuX (`gpu/shader_storage.h`, Seek to 0 after open).
   - Still worth taking:
     - Make draws wait for their pipeline instead of dropping them (dropped draws corrupt the image) [src].
     - Replay the stored pipeline list at boot [inf].
8. **CPU-side pacing** [src]:
   - Precise sleeps and shorter idle waits.
   - A bulk PM4 type-0 register writer halved the GPU command thread's CPU time.
   - Two frames in flight was as fast as three.

## Other findings

- **24-bit float depth ties.** Fable's fur fails depth tests against 32-bit host depth. The general exact-24-bit mode broke other things, so they fixed it per shader.
- **Pages above 4 KiB.** Guest addresses from 0xE0000000 need a +0x1000 offset on hosts with larger pages (ReXGlue `runtime/memory.md`).
- **No transfer:**
  - Per-game files: jump tables, setjmp addresses, hooks, MMIO sites.
  - XenosRecomp and UnleashedRecomp's renderer, which hook the game's D3D and are game-specific.
  - Per-game patches, such as FableDroid's MSAA off (21.7 to 26.9 fps).
