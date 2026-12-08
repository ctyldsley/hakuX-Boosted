# Handover: hakuX-Boosted

The one file to read first in any new session, cloud or desktop. It says
where the work stands, what is waiting on whom, and how to work in this
repository. **Update it before a session ends** (the "Right now" section
and a line in the log at the bottom), and commit it with the work.

Last updated: 2026-11-29 (`ccr-f46b1c77-bod18b`: eight fixes from Xendroid+ and xenia-edge in shared code; see Right now). Before that, last updated: 2026-11-24 (`claude/merge-1124`: `claude/jit-speed` and `claude/jit-difftest` together for the phone; each branch's own line follows).
Before that, last updated: 2026-11-24 (`claude/jit-difftest`: the translator's differential test and thirteen fixes; see Right now). Before that: 2026-11-18 (run 149, `16c3ab1`). Previously: 2026-11-14 (`claude/integration-1115` made: everything in one build, not yet on the phone; the build on the phone is run 90 of `claude/integration-1113`, `91b7a7a`).

## The backlog: promised to the owner, not yet in a build

The owner asked (2026-11-12) that nothing discussed gets lost while the
core problems are chased. Keep this list honest: strike an item only when
a build with it has been on the phone. Order within a group is the order
to do it in.

Stability (first):
- The guest stall: Fable II joins its worker while holding a lock the
  worker needs (see Right now). Run 39 still stalls. Measure wake
  latency and lock hand-off cost next; nothing fixed yet.
  Measurement written (`NoteWakeLatency`, `NoteCriticalSectionWait`):
  in the build after run 39. Read "late wake" and "waited ... for critical
  section" lines, and the totals line in a thread dump.
- The glitches that survive waiting for pipelines: cause not seen, needs
  a capture (`device-watch.py`), ideally in an area already visited.
- Scrambled frames at scene cuts: may be the same thing, unconfirmed.

First-run shader hitches and glitches (every title):
- Wait only for full-screen passes, let object draws pop in. Written
  (`vulkan_async_wait_fullscreen_draws`), committed, not built or run.
  To check on a cold cache with `shader_profiling = true`: the log's
  "submission waited ... for N full-screen pass pipeline(s)" lines say
  how many waits and how long; the owner says whether the whole-screen
  flashes are gone. If object pop-in is what still offends, the heuristic
  is not the answer and the stand-in is.
- The compile threads above the guest's spinning threads. Not written.
- Try `vulkan_placeholder_pipelines = true` on the phone (config only) to
  see the vertex interpreter stand-in; then the pixel stand-in (cheap
  approximation first, interpreter after). Largest item; a cloud session
  once the phone has shown what it must fix.
- Slimmer SPIR-V from the translator (registers in memory, two samples
  and run-time switches per texture fetch, debug names).
- Keep a title's stored shader list across reinstalls.
- Driver A/B, only after the stand-in device losses (Banjo cold, `vulkan_standin_precompile`) are settled and the jit-speed lookup cache is measured, so a driver change does not muddy either: Turnip v27.0.0-R3 (StevenMXZ release v40, 2026-11-23: one driver for a6xx to a8xx with "all patches" built in, where we pin v39's plain upstream Gen8 build) and Qualcomm's own v891.17 for A8xx (2026-11-24), each as a user-installed driver against the bundled v39, through the Gears benchmark and the cold-cache stutter test (fps, per-pipeline compile ms, device losses). Change `turnip.lock.json` only if one wins with no new fault (owner, 2026-11-25).

Performance (after stability; nothing here is started):
- Step 0, `HostThreadState` in bionic's `TLS_SLOT_APP` (the TLS resolver
  is about 9% of the busiest thread).
- The yield and wait path (`NtYieldExecution` about 13% of that thread).
- Host thunks (about 20%): inline fast paths for the hottest exports,
  critical sections first.
- The JIT's hot functions; then weigh a JIT redesign.
- The game's audio mixing thread (about 28% of a core): HLE candidate.
- Re-test the 60 FPS patch as the yardstick after each of these.

UI (independent of the core work). All three are written and built on the
branch `claude/ui-settings-tabs` (run 41), not merged and not on the phone:
see "The UI refinement" below.
- Settings as tabs: Global / Xbox / Xbox 360.
- The frame rate counter inside the display's safe inset.
- Xbox-inspired look with the polish of the Cocoon launcher, no branded
  assets.

## Cloud sessions started 2026-11-12 23:30, to merge after review

Each is on its own branch cut from this branch at `7648e9c` (or `04cbb62`
if that build failed), adds settings that default to today's behaviour,
and leaves its notes in `boosted/notes/<name>.md` instead of editing this
file or `ARCHITECTURE.md`. None can run anything on a device. Merge one
at a time, each followed by a device run with its setting on, and copy
its list of changed upstream files into `ARCHITECTURE.md` at the merge.

- `claude/pixel-stand-in`: a pixel-shader stand-in for the placeholder
  pipeline model (`gpu/vulkan/vulkan_pipeline_cache.*`,
  `vulkan_command_processor.*`, `vulkan_shader.*`, `gpu/shaders/**`).
- `claude/spirv-slimming`: no debug names, an optional SPIRV-Tools pass,
  and a written analysis of the translator's bulk
  (`gpu/spirv_shader_translator*`, `gpu/spirv_builder.*`).
- `claude/thread-placement`: a sourced survey of how other emulators
  and Android handle priority, core placement and pacing; ADPF hint
  session, core placement policy and a per-second core and run-queue
  log, in new files under `xenia/base`.
- `claude/ui-settings-tabs` (started earlier): settings tabs, the frame
  rate counter's inset, the look.

Kept on this branch, because they are in files this session is still
changing: the guest scheduler (yield storm, timed sleeps), the missed
pokes, `TLS_SLOT_APP`, and the test of `guest_threads_above_helpers`.
Until those branches are merged, this session keeps out of the files
they own.

## Right now

**2026-12-08, late: the owner played Black Ops on the combined build with `play-best.toml` (play-lean + `a64_frame_chain`, `translate_ahead`, `vulkan_dynamic_constant_buffers`, none run in a game before). Gunfights dropped badly, some textures flashed blue/green, then it crashed.** Logs in `device-logs/run148/owner-best-play` (`xe.log`, `logcat-crash.txt`).
  - **Crash:** SIGSEGV in `xe::cpu::backend::a64::ResolveFunction` (+1228) on the Server thread, called from the code cache, reading through a wild pointer (x0 = x9 = 0x006b73f0b8d44628). `a64_frame_chain` changes the frame records ResolveFunction walks, so it is the first suspect; not proven.
  - **Blue/green textures:** first suspect `vulkan_dynamic_constant_buffers` (wrong constants read by shaders); not proven. It rendered the Black Ops menu correctly in the hands-off check.
  - **Gunfight drops:** 789 real pipeline creations in the session, the slowest 946, 914 and 735 ms; first-run shader compiles in new areas are a likely part. `translate_ahead` not ruled out.
  - The hands-off Black Ops check (`boC1-best`) only covered the intro and menu, so it could not catch any of this. Lesson: settings never run in a game go through a hands-off gameplay stretch (Gears fight) one at a time before the owner plays.
  - play-lean.toml restored (223f8d4a read back), app closed. The owner is considering pausing the project.

**2026-12-08, evening: the combined build (`claude/combined-1`, `9b2c827`, APK sha256 4a8a4f54) on the Y700. Translator changes +9 to 12% at the same clock; tiling hangs the Adreno 830.** Logs in `device-logs/run148/boC1-*` and `gC1-*`.
  - **Black Ops menu (41560855), cap off, 2.88 GHz: 57.5 fps against 51.3 on build 218 (19.95 against 17.82 fps per GHz, +12%).** With the cap on it held 60.0 (3.32 GHz). Every run reached the menu; 2 swapchains.
  - **Gears fight (bench save), tiling off, 2.88 GHz: 59.7 fps against 54.9 on build 218 (+9%), GPU 14.7 ms a frame, longest frame 41 ms, no frame over 100 ms.** It now sits at the fight's 60 fps ceiling, so the gain may be larger than this shows. Draws a frame differ between the two runs (2,352 against 4,760), so the GPU figures are not like for like.
  - **Tiling on (`turnip_debug = ''`, `turnip_msaa_passes = 'auto'`): VK_ERROR_DEVICE_LOST at frame 1,095, about 30 s in, before the fight**, with the multisampled passes kept in sysmem as designed. So on the Adreno 830 the hang is not only in multisampled passes. Tiling stays off; the Black Ops tiled run was skipped.
  - The owner's Gears save was moved aside with the owner's agreement (folder renamed to `4D5307D5.owner-20261208`), put back (header md5 5928c71e read back); the bench copy is in `4D5307D5.bench-20261208`. Not launch-checked. play-lean.toml pushed back (223f8d4a read back, xuid present), app closed, device lock removed.

**2026-12-08: `claude/combined-1` (`9b2c827`), the combined build, green in CI; not on the tablet yet (unplugged).** It is `claude/xplus-batch1` plus `claude/ci-fast`, `claude/translator-lean` (to `0acc9aa`) and `claude/gpu-tiled`. Translator tests run 48030601770 passed (the new 16-minute native ARM64 layout); APK run 48030601639 passed (artifact `hakuX-Boosted-debug-apk`). `claude/xplus-batch1` itself is unchanged at `59611cd`.
  - **The translator tests' shard crashes and random wrong results were the test harness, not the translator.** Guest memory and code cache shared-memory files were named only after the clock tick and opened non-exclusively, so parallel shard processes sometimes opened the same file and wrote into each other's code and memory (`0762a50`, build fix `0acc9aa`). The lock-free clock made ticks coarse under qemu, which is why the crashes began at `3fba0d9`. Android maps these through ashmem, where the name is only a label, so the device was never exposed.
  - **translator-lean's nine settings are on by default** (`a64_short_local_branches`, `a64_ordered_access_out_of_line`, `a64_ordered_access_constant_alignment`, `a64_fold_address_extend`, `a64_v128_literal_pool`, `a64_permute_constant_control`, `a64_fpcr_planned_loop_entry`, `ppc_msr_no_barrier`, `a64_short_branches_stop_early`). No device numbers yet.
  - **gpu-tiled is opt-in**: `turnip_msaa_passes = 'auto'` keeps multisampled passes in sysmem on Adreno 8xx and unknown Adrenos; tiling starts only when `turnip_debug` has no `sysmem`. Arm configs A1 to A6 and the test steps are in `boosted/notes/gpu-tiled.md`.
  - **Next (tablet):** install the combined APK (check its sha256). (1) Gears fight (`gears-bench.sh`, bench-lean-nosched; moving the owner's Gears save needs their consent again) and the Black Ops menu (`bo-menu.sh`) against build 218: Gears 54.9 to 58.8 fps, GPU 16.0 to 17.2 ms a frame; BO menu 51.3 fps at 2.88 GHz. (2) The same two with tiling on, per `gpu-tiled.md`. (3) Then the all-games pass, Fable by the owner (`fable-srgb-resolve.toml`), Halo 4 when it is on the tablet. If both pass, fast-forward `claude/xplus-batch1` to `claude/combined-1` (asks the owner first: it also brings `claude/ci-fast`).

**2026-12-04, night: build 218 (`336be4e`, the swapchain fix) on the Y700, a lean everyday config, and the scheduler off by default (`bb69c16`, pushed, build pending). Logs in `device-logs/run148/bo218-*`, `g218-lean-*`, `save-check-218` on the owner's PC; tools `HakuX/tools/bo-menu.sh` (new) and `gears-bench.sh`.**
  - **Swapchain rebuilt every frame, fixed and seen on the device.** `PresentThread::Wait` returned success when no present was pending, so the first paint after a reconnect counted as optimal and Android's always-suboptimal rotated swapchain was recreated every frame (6,000 to 13,000 a session on builds 204 to 216). Build 218: 2 a session.
  - **`log_translation_stats = true` was in the owner's play.toml and every bench config.** It adds an unlocked increment of one global counter at every block head; with six guest threads the cache line bounces between cores. Off, the Black Ops menu at the same 2.88 GHz went from 44.7 to 51.3 fps (+15%). Diagnostics that cost speed stay out of the everyday config from now on.
  - **Gears fight (bench save, counter off): 58.8 fps with the scheduler on (3.37 GHz), 54.9 off (2.87 GHz, hotter), both GPU-bound (GPU 16.0 and 17.2 ms a frame); build 216 was 38.8 to 41.1 at 2.88 GHz and CPU-bound.** No CPU thread is saturated in the fight (main thread 0.89 of a core, GPU command thread 0.72). Longest frame 121 ms with the scheduler, 50 ms without. So the next Gears lever is the GPU: Turnip runs `sysmem` because tiled (GMEM) mode hangs the Adreno 830 on multisampled passes.
  - **Black Ops (41560855), hands-off to the menu, every run reached it; the intro freeze the owner saw did not recur in five launches.** Menu 51 to 53 fps at 2.88 GHz, no frame over 100 ms. With the scheduler on, a wake came 1.6 s late (`occlusion` 195 ms in the menu) and the menu ran no faster per GHz: the likely cause of the intro freeze. Every guest thread uses a full core (JQ workers, Server, Sound Mix, Main XThread): the job queue's lock-free pops (`ldarx`/`stdcx.` with `mtmsrd`, `sync` twice a retry) and real audio mixing (`vmulfp128`/`vaddfp128` loops), not kernel waits (about 600 a second).
  - **Measured and kept, because they are small:** `a64_guest_memory_order = 0` +3% in the Black Ops menu (2 stays: Gears crashed without it); `a64_vmx_nan_fixup = false` +1.7% (stays on). The hot Black Ops code runs about 9.8 host instructions per guest instruction (up to 24 in vector code: a NaN check after every vector float op, an FPCR write per block, every vector register stored back to the context, `vperm` masks rebuilt at each use, a 12-instruction stackpoint push per call).
  - **`guest_scheduler` is off by default** (source, bundled config, settings default), with a config update that moves saved configs still on the old default. The owner's config on the tablet is `play-lean.toml` (play.toml with the scheduler and the counter off; md5 223f8d4a read back, xuid present).
  - The owner's Gears save was moved aside for the two bench runs with the owner's agreement, put back (header md5 5928c71e), and a launch resumed at the cell (`save-check-218`).
  - Fable II with the scheduler off is untested: the scheduler's skew bound was what carried Fable past a starved-worker deadlock on run 90. The owner-played Fable session uses `fable-srgb-resolve.toml` (play-lean plus sRGB gamma plus `log_resolve_calls` and `log_return_misses`).
  - **Next:** (1) Fable II on the lean config (owner, with the sRGB and return logging); (2) GPU: tiled rendering for the passes that are not multisampled; (3) CPU: the translator's per-instruction overhead in vector code and calls, by the numbers above; (4) Halo 4 when the owner has it on the tablet.

**2026-12-04, later: build 215 (`b84caec`, jump tables + `log_return_misses`) on the Y700. No problems seen; returns taking the slow path are unchanged.** Log in `device-logs/y700-215-fable/xe.log` on the owner's PC, config `returns.toml` (play.toml plus `log_return_misses = true`).
  - Fable II played 14,091 frames; the owner saw nothing wrong and no change in feel. 348 switches were translated as branches, with 2,671 cases.
  - `log_return_misses` counted 53,046,353 returns that went through `ResolveFunction` instead of the fast return check: about 3,800 a frame, about 100k a second. Each one is a C++ round trip. Their CPU cost is not measured.
  - About half come from two callees, 821F57A8 and 8220CF88, with one frame dropped: the callee's own return check failed and the caller's frame was confirmed. 8220D058 (the function the analyser merged) shows up as a callee at several sites, dropping 2 to 3 frames. Cause not found yet; next is `dump_functions_at = "821F57A8,8220CF88,8220D058,821F56A0"` in a copy of play.toml, without per-miss logging.
  - Whether the 82DA01E0 unconfirmed misses are gone is not shown: the stats line was last printed at frame 2,082, so its totals cannot be compared with build 212. An earlier claim in chat of a 70-fold drop was wrong for that reason and was withdrawn.
  - Translator tests for `62e5ec6` + `b84caec` (run 47377866823) were cancelled by the merge push below; the merged build's run covers the same tests.
  - **Merged into this line the same day: `claude/global-lock` (lock-free guest clock, +7% fps per GHz in the Gears fight; per-thread resolve cache; `log_resolve_calls`) and `claude/present-thread` (`vulkan_present_thread`, the vertex fetch lock, ZPD slots).** Both were measured on the Y700 on 2026-12-01 but never merged here, so builds 195 to 215 lacked them. One code conflict: `ResolveFunction`, where the resolve cache's lookup was taken and `log_return_misses` put back in its landing loop. The next Gears benchmark is the first of all of them together.
  - **Build 216 (run 47383488487, `708db43`, the two merges) installed on the Y700. Gears cell intro A/B, hands-off** (`HakuX/tools/gears-light.sh`, outside the repository: resumes the owner's own checkpoint, the prologue cell saved 2026-12-02 03:16, with gears-bench's menu taps and screenshots every 10 s; from 210 s the camera is still on the cell door, so frames compare exactly). Shots in `device-logs/run148/lt216-*` on the owner's PC; side by side in `lt216-compare.jpg` and `lt216-190-base-gamma.jpg`.
    - `vulkan_placeholder_pipelines = false`: identical to play.toml. Placeholders are not the cause.
    - `gamma_render_target_as_unorm16 = false` with `value_convert_7e3_8888_reuse = false`: identical. Not the cause.
    - `kernel_display_gamma_type = 1` (sRGB; play.toml has 2): the only change. Shadows and dark tones lifted, armour, face and wall detail back; this is the "too dark, hard dark shadows" the owner reported. Whether it is right for other titles is not checked. No triangle-by-triangle artefact (the 2026-11-14 screenshot) was seen in these frames.
    - **Gears fight benchmark, build 216 against batch 2 (`claude/xplus-batch2` at `d9ca8ff`, build 217), A B A, config `bench-waits.toml`, all at 2.88 GHz (the tablet held that clock from heat).** Counted over the seconds actually in the fight (6,000 or more draws a frame, 176 to 205 s); `HakuX/tools/gpu-window.py` gives GPU ms a frame as submissions times VkFrameSync's `gpu exec avg`, which is per submission.
      - 216: 38.8 fps, GPU 18.8 ms a frame, longest frame 67 ms. 217: 38.0 fps, GPU 18.8 ms, longest 94 ms. 216 again: 41.1 fps, GPU 18.1 ms, longest 61 ms (Marcus died at 182 s, so 20 fight seconds). No frame over 100 ms in any.
      - Against the branches before they were merged, at the same 2.88 GHz: build 200 (global-lock) about 33 fps, build 204 (present-thread) 33.6. So the merged line is about +15 to 20%. One session, not repeated on another day.
      - Batch 2 (relaxed vertex maths, implicit LOD, drained submissions) makes no measurable difference to Gears 1, and the fight frames look identical. Its gains were measured on Gears 3, Reach, Forza and NFS on Xendroid+'s device; not checked here.
      - At 2.88 GHz the GPU is busy about 75% of a frame (18.8 of 25.8 ms), so the CPU side limits there; the GPU alone would allow about 53 fps. Locked 60 needs both under 16.7 ms.
    - **The owner's Gears save, moved aside for the benchmark with the owner's agreement and put back.** adb now creates folders as 770 shell:shell, which the app cannot open: the game saw no checkpoint and removed the save header (`y700-216-bench`, a run on the menu, not counted). The benchmark save's folder needs `chmod 777` after the push. Afterwards the owner's folder was renamed back, the header restored from `device-logs/y700/gears-save-backup-20261204` (md5 5928c71e read back), and a launch confirmed it resumes at the cell (`save-check-216`).
    - Another program on the PC restarts the adb server now and then; `run-one.sh` called two runs dead when one check came back empty. It now looks again before stopping.
    - The app rewrites its config on launch with every setting the build knows (values kept), so its md5 differs from play.toml after any run. play.toml pushed back and read back after the runs (5a0a21d4, xuid present), app closed.
  - play.toml restored (md5 5a0a21d4 read back, xuid present), app closed.
  - **Still open:** Gears lighting (A/Bs below, one at a time at the cell intro), Gears fps per GHz on this build against build 195 (10.23), Xendroid+ batch 2 (batch 1, `ccr-f46b1c77-bod18b`, is fully merged here), the Fable motion blur patch (deferred: no patch exists for hash 4145F96D2DEE2AB5).

**2026-12-04, build 212 (`3fba0d9`) on the Y700: the bl fix works; one leak source is left.** Log in `device-logs/y700-212-fable/xe.log` on the owner's PC.
  - Fable II played past the old crash point to frame 12,885 (about 7 minutes) with no crash and no slowdown the owner noticed, with `fable-landing.toml` (miss logging on).
  - Missed returns fell from 12.3 a frame (build 195: 70,051 by frame 5,692) to 2.6 a frame (33,348 by frame 12,885). 829C47A0, 8222D600, 82208178 and 822DD9E4 are gone.
  - **Left: 33,070 misses, "return to 82DA04F0 in 82DA01E0", the same 2.6 a frame as build 195, so this source is untouched by the fix.** 82DA01E0 calls `bl 0x82DA1F20` at 82DA04EC. 82DA1F20 is a switch: `lwzx` from a table at 82DA2020, `mtctr`, `bcctr` at 82DA201C (HIR `call_indirect.2`, a tail call). Each case target (82DA2048, 82DA2170, 82DA2328) is inside 82DA1F20, so the JIT jumps to a fake function per case, and the final `b __restgprlr` return then misses.
  - If each miss still costs one stackpoint, Fable overflows at about frame 25,000 (about 14 minutes). Not tested.
  - **Next, chosen as class fixes rather than a Fable fix:** (1) jump tables: recognise the MSVC switch (`lis/addi` table, `rlwinm`, `lwzx`, `mtctr`, `bctr`), read the table at translation time and branch to labels inside the function, keeping `call_indirect` for anything not in the table (recomp lessons item 3); (2) a miss returns to a known base and never leaks (item 1).
  - **Owner request, 2026-12-04: a toggleable "Disable motion blur" patch for Fable II** (and other Fables with the same blur). None exists in the five bundled Fable II patch files. The owner's disc is GOTY/Platinum, module hash 4145F96D2DEE2AB5 (`4D5307F1 - Fable II (GOTY_Platinum Edition).patch.toml`). Patches appear as toggles in the app (`GamePatchesScreen`, bundled from `assets/game-patches`). Needs the code that drives the blur pass found, off by default.
  - play.toml restored after the run (md5 5a0a21d4 read back), app closed.

**2026-12-01, later: the Fable II stackpoint crash found and fixed in code (`ppc_bl_inside_function_is_call`, default on), not yet built or checked on the device.**
  - **Cause.** The dumps are in `device-logs/y700-195-fable3` and `y700-195-fable4` on the owner's PC.
    - The analyser merges several functions into one: 8220D058's range runs to 8220DDA8.
    - So `bl 0x8220D208` at 8220D118 targets an address inside the function, and upstream turns it into a jump to the label.
    - The callee's `blr` at 8220D2EC then has a constant LR (8220D11C). Constant propagation folds that into `call.6 sub_8220D11C`, a tail call to a fake function at the return site.
    - Every return out of that fake function, and out of its callers, misses its frame: 'return to 829C4E20 in 829C47A0 with no landing frame confirmed', 70,051 times, until the 65,536 stackpoints overflow.
    - The same thing is likely behind Gears' 11k to 40k caller-missed returns a second (global-lock HANDOFF line 100). Not measured.
  - **Fix.** In `ppc_emit_control.cc` `InstrEmit_branch`, a `bl` into the function's own range (not its start, not `bl $+4`) becomes a call to a function at that address, as PowerPC defines `bl`. Recompilers treat `bl` the same way (see `boosted/notes/recomp-lessons.md`).
  - **To check on the device:**
    - Fable past the crash point with `fable-landing.toml`: misses should be near zero.
    - Gears fps per GHz against build 195.
    - The next class fix from the notes: a miss returns to a known base and never leaks.
  - **Gears shadows, checked 2026-12-01 on build 195: still wrong.** The cell intro is very dark, with hard dark shadows. Screenshots are in `device-logs/y700-195-gears-shadows`. The placeholder invariance fix is not enough. Next, the A/Bs below, plus `vulkan_placeholder_interpreter = 0` to rule placeholders in or out.
  - **The Fable dump config logs every miss**, which made the game run in slow motion while the frame counter read normally. Don't benchmark with it.

**Open, carried so it is not lost: Gears of War shadows (whole triangles fully lit or fully dark).** Screenshot `device-logs/gpu-lighting/Screenshot_2026-11-14-23-37-20-595.jpg` on the owner's PC. `claude/gpu-correct` (notes `boosted/notes/gpu-correct.md`, section "Gears of War: triangles fully lit or fully dark") made the placeholder vertex interpreters depth-invariant with the real pipelines (`invariant gl_Position`, `precise`), its most likely cause. That is merged into merge-1124, present-thread, global-lock and xplus-batch1, so builds 191 to 207 all have it, but it has never been checked on a device. To do: the owner looks at the same Gears spot; if still wrong, the A/Bs the notes list (`gamma_render_target_as_unorm16 = false`, `kernel_display_gamma_type = 1`, `value_convert_7e3_8888_reuse = false`).


**2026-12-01, build 195 (`claude/xplus-batch1`, Xendroid+ batch 1 on the paint fix) on the Y700.** Gears loads and plays through the benchmark fight with no freeze or crash. Fight window (180 s on): 40.2 fps at 3.93 GHz, 10.23 fps per GHz, longest frame 135 ms, one second with a frame over 100 ms; build 191 made 10.90 fps per GHz. One run only, so no speed-up or slow-down is claimed. The wider window (150 s on) read 46.2 fps, 11.32 fps per GHz. Fable II then crashed after about 3 minutes of play with "Overflowed stackpoints" (a64 backend FatalError, Guest CPU 0); the same crash is in an earlier Fable run on the Y700 at frame 4269, so it predates batch 1. Neither Fable stall point was reached. Fable also takes 42 s to its first frame because its busy guest thread runs on cores 0 to 5 at 384 MHz while the big cores idle. Build 195 is installed with play.toml restored.


- **2026-12-01, desktop: `claude/global-lock` (cut from `claude/merge-1124` at `0a55db7`, not merged). The guest clock no longer takes a lock or makes a system call: Gears fight +7% fps per GHz, measured against the same build with the setting off. Non-local returns no longer take the global lock: the main guest thread's global lock wait in the fight went from 7.3% to under 1%, fps unchanged within noise.**
  - **The build 191 profile was taken in the death menu, not the fight** (found by the present-thread session): `tools/gears-bench.sh` starts simpleperf about 30 s late. Its 34% global-lock share was the menu. A fight-timed profile starts simpleperf 178 s after the emulator pid appears (`device-logs/run148/*-fightprof/fightprofile`, `HakuX/tools/gears-fightprof.sh` beside `gears-bench.sh`, outside the repository).
  - **`a64_resolve_cache` (default on, `dfac036`):** each guest thread keeps `ResolveFunction`'s answers for non-local returns (which function holds a return site, its host address) in a 1024-entry cache, valid while `Processor::code_generation()` is unchanged; the processor bumps it whenever a module, function or entry is added, removed or retired. Measured on build 200 with fight-timed off-CPU profiles, same config with the setting off and on: main guest thread `lock_slow` 7.30% to under 1%, `ResolveFunction` 6.51% to under 1%, `LookupModule` 5.16% to under 1%. Fps per GHz 11.35 off, 11.20 to 11.53 on: no measurable fps change (the main thread idles 31 to 37% of the fight waiting for work; the GPU command thread is the limit).
  - **`clock_lockfree_counter` (default on, `302de0d`, `9c42aa4`, `f775af2`):** the guest clock (`mftb`, `KeQueryPerformanceCounter`, system time), `QueryHostTickCount`, `QueryHostUptimeMillis` and the GPU thread's per-draw first-run timer read `CNTVCT_EL0` (the guest clock against an anchor published with a sequence number). Upstream: `clock_gettime` for each, and one mutex every thread shares for each guest clock read. Measured on build 200, Gears fight 180 to 203 s, all at 2.86 to 2.88 GHz (the tablet was thermally capped): on 11.35, 11.46, 11.50, 11.53 fps per GHz; off 10.83, 10.49, 10.84. About +7%.
  - **Kernel call ring (`036f5e4`, no setting):** `KernelCallTraceEnter` read the clock on entry and return of every kernel call (3.8% of the main guest thread in the fight); it now stores the watchdog's once-a-second tick.
  - **`log_resolve_calls` (default off, `dfac036`, `869855a`):** once a second, how `ResolveFunction` calls ended and the eight most frequent (function whose return missed, target, landing function, the return address it was given, recorded frames skipped). In the fight 11,000 to 40,000 returns a second miss their caller, every one landing in a live frame, almost all from a few pairs: `823FF330` into `823FDEE8` (up to 34,000 a second), `825F2BA4` into `825F4A88` (8,400). On build 203 every logged miss reports the return address it was given as `00000000`: the missing function's frame never had `GUEST_RET_ADDR` set (entered by a branch, not a call, or my capture reads the wrong slot). Not yet settled; worth under 1% either way now the cache answers them.
  - **Measured on build 200 against build 191 (10.90 fps per GHz at 3.84 GHz):** 43.7 fps at 3.90 GHz, 11.20 fps per GHz, longest frame 141 ms; Gears loads and plays the fight to Objective Failed. Different clocks: the like-for-like comparisons are the ones above.
  - **Next, by the fight profiles:** the GPU command thread (present-thread's `IssueDraw` vertex fetch lock); the guest scheduler's `std::mutex` (about 3% of the main thread, `EnqueueReady` from `KeDelayExecutionThread`; one lock for all CPUs, a rework); the remaining global lock holders (`GetNativeObject` from `RtlEnter`/`LeaveCriticalSection`, about 1%); why those returns miss (the build 203 log above).
  - **Build 203 (`869855a`, adds `f775af2`, `036f5e4` and the logging), one run, config `bench-waits-resolvelog.toml`:** 47.5 fps at 2.88 GHz, 16.48 fps per GHz, longest frame 53 ms, in the fight (screenshots checked). Against build 200's 11.35 to 11.53 at the same clock that is far more than the kernel ring and timer changes explain; a single run, NOT confirmed. Repeat it with the same config, and with `bench-waits.toml`, before believing it.
  - The tablet is back on `play.toml` (md5 `5a0a21d4...`, xuid present), app closed, build 203 installed, `device.lock` released to the present-thread session.
- **2026-12-01, desktop: `claude/present-thread` at `5936a8b`, build 204 (run id 46694245203), not merged. Four changes to the GPU command thread (`boosted/notes/present-thread.md`); no frame rate gain measured, because the Gears fight is now held by the GPU itself.**
  - **The 49% `queueBuffer` figure was the death menu, not the fight:** `tools/gears-bench.sh`'s `OFFCPU=1` profile starts about 30 s late (run-one's 10 s loop undercounts wall time). In-fight profiles need a timer from the emulator pid instead (the method in the note, section 2).
  - **Changes:** no global lock hoisted around `IssueDraw`'s vertex fetch `RequestRange` loop (`f06eae1`); a per-slot index for `GetPendingZPDSlot` (`f06eae1`); `vkQueuePresentKHR` on a thread of its own, `vulkan_present_thread` default on (`1f7f4c5`); the look-ahead's ring wrap as a mask (`2a0bbf4`, no measurable effect). All listed in `ARCHITECTURE.md`.
  - **Measured, in-fight profile of the GPU command thread, build 191 to 204:** global lock wait 10.9% to 1.6%, `GetPendingZPDSlot` 3.4% to 0.2%, `queueBuffer` 3.9% to none. Cost per draw 2.88 µs (191, 3.72 GHz) to 2.69 µs (204, 3.85 GHz). Frame rate: 191 41.2 fps at 3.72 GHz; 204 39.3 fps at 3.85 GHz. Present thread on against off at a matched 2.88 GHz: 33.6 against 31.6 fps (one pair).
  - **Why no fps:** about 19 ms of GPU work a frame (`VkFrameSync`), gpubusy 80 to 90%; the main scene pass is about 1.3 µs of GPU time a draw at about 6,400 draws a frame. The next lever is the GPU's cost per draw, which needs Turnip's counters (an instrumented Turnip for the Adreno 830). Tiled (GMEM) mode stays off: Gears draws into 2x and 4x multisampled targets in play.
  - **Config, owner's call:** `vulkan_dynamic_constant_buffers = true` measured 20% cheaper constants and descriptors per draw on Turnip (renders correctly); `vulkan_texture_descriptor_reuse_edge = true` no measurable change. `shader_profiling = true` costs about 1.3% of the GPU thread.
  - **The tablet heats over back-to-back runs** (big cores 3.85 to 2.85 GHz, GPU 19 to 21 ms a frame); the battery cooling to 32 °C does not undo it. Compare runs at matched clocks.
  - The tablet is back on `play.toml` (md5 `5a0a21d4...`, xuid present), app closed, build 204 installed.
- **2026-12-01, desktop: `claude/merge-1124` at `25c98e7`, build 191 (run id 46639039087) installed on the Legion Y700 (HAE02GC6). The presenter no longer rebuilds its final paint pipeline every frame; Gears fight +14% fps per GHz, measured.**
  - **Found with `log_gpu_waits` (`57c7e2c`, default off):** each host fence wait is tagged with a site and logged once a second per thread. On build 189 the GPU command thread slept about 39% of the Gears fight, almost all in the presenter's "paint pipeline" wait: upstream never sets `swapchain_effect_pipeline.swapchain_format`, so every frame it waited for the previous paint, destroyed the pipeline and compiled it again.
  - **Fix (`25c98e7`, `vulkan_presenter.cc`, no setting):** record the format the pipeline was made for. Listed in `ARCHITECTURE.md`.
  - **Measured, Gears fight 180 to 203 s, config `device-logs/y700/cfg/bench-waits.toml`:** build 189 `y700-waits` 40.0 fps at 4.19 GHz (9.54 fps per GHz), longest frame 82 ms; build 191 `y700-paintfix` 41.9 fps at 3.84 GHz (10.90 fps per GHz), longest frame 123 ms (one frame over 100 ms). Paint pipeline waits: 198 log lines before, none after; what is left is non-blocking status polls. The clock fell between runs, so raw fps understates it; the one long frame was not looked into.
  - **Next leaps, by the same logs:** present and `queueBuffer` on the GPU command thread (about 17%), contention on the global memory lock, parking the delay sled `sub_8222F460`.
  - The tablet is back on `play.toml` (md5 `5a0a21d4...`, xuid present), app closed.

- **2026-11-29, cloud session: `ccr-f46b1c77-bod18b`, cut from `claude/merge-1124` (`57c7e2c`), not merged anywhere. Eight bug fixes in code shared with Xendroid+ (`phforner0/Xendroid-Plus`, v0.4.0, AGPL-3.0), a separate XenDroid fork from the same `779680a`; upstream XenDroid has not moved since August. Nothing built or run.** Notes: `boosted/notes/xendroid-plus.md` (the triage of Xendroid+, this batch, the next batch of measured performance changes, settings to A/B).
  - MMIO loads were byte-reversed on ARM64 (inherited, and copied by tso-order's LDAPR decode); events; `stwcx.` ABA and the missing LSE check; shader publish order; in-pass LRU; Halo 4's empty fetch swizzle; the alert slot; VMX denormals. One commit each, sources in the messages.
  - This branch does not match `claude/**`, so `boosted.yml` does not build it on push: run the workflow by hand (workflow_dispatch) or push it as a `claude/` branch.
  - **Built (2026-11-29, at `d2905a2`):** `boosted.yml` run 190 (id 46245512695): Xbox core and APK (both cores) green, the APK is the run's artifact; its Translator tests job green too (every translator setting, 09:09 to 12:02). `jit-difftest.yml` run 18 (id 46245515217, attempt 2; attempt 1 died on unreachable Ubuntu mirrors): 2,320,000 cases, 0 new difference groups, 151 known, 0 failed regressions.
  - Next, if the owner agrees: batch 2 (the notes' table: drained submissions, VS relaxed math, implicit LOD first), and the yield and FIFO settings on the phone.
- **2026-11-24, cloud session: `claude/jit-speed`, cut from `claude/merge-1123` (`bd5d108`), not merged anywhere. The translator's code on a GitHub ARM64 runner: 27% smaller on real compiled programs, 37.5% fewer host instructions and 26.8% less time on twelve workloads; translation itself 32% slower. Nothing run on a phone.** Notes: `boosted/notes/jit-speed.md` (read its "What to measure on the phone" and "The phone's config file" before installing the build).
  - **New workflow `jit-bench.yml`** (`boosted/bench/jit`, `boosted/bench/core/bench_jit.cc`): every push to `claude/jit-**` is built headless beside the branch's base and both translate and run the same PowerPC images: twelve C workloads compiled for `-mcpu=cell` and checked against the host compiler's results, and the eight xsdk titles from the `xsdk-probes` artifact (translated whole, not run). Table of host bytes per PowerPC instruction (4 and 16 KiB pages), translation time, run time and host instructions. Run 2 (id 45297587708) green at `c34e02f`.
  - **Code generation, no setting (same values computed):** `lfs`/`stfs` as one conversion with the NaN case out of line (was 22 and 18 host instructions, now 7); `fcmpu`/`fcmpo` with one `fcmp`; the slow path of every preemption check in one thunk; one copy a function of a return that misses its caller. **Scheduler checks, no setting:** no backoff site in a loop that walks memory (strlen and the like were taken for waits); no preemption check at the entry of a function that calls nothing.
  - **Defaults changed (each still a setting; false or the old number puts it back):** `a64_tight_sequences`, `a64_fuse_compare_branch`, `a64_short_backward_branches`, `a64_short_forward_branches`, `ppc_rlw_narrow_rotate`, `register_allocation_elide_copies`, `a64_lean_calls`, `a64_linked_calls`, `a64_compact_stackpoint_push`, `a64_extended_gpr_pool`, `pin_guest_registers` with `_wide`, `_flags`, `_coalesce`, `_max_int = 10`, `_max_vec = 16`, `eliminate_dead_context_stores = 2`, `dead_context_stores_over_preempt_checks`. Criterion used: the benchmark and the whole translator test corpus pass (141,978 tests, each ending in the state the old defaults leave it in). **This sets aside PLAN.md rule 1's "measured on the phone first" for these settings, on the task's own instruction; the phone run is what is owed.** The phone's config file names these settings with their old values and a stored value wins: the notes have the lines to set.
  - **If Gears of War's load crash comes back with this build:** `pin_guest_registers = false` first (the 2026-11-14 suspicion, later shown to depend on timing), then the order in the notes.
  - **Builds at the branch's head:** all green at `eb4014a` (the last commit that changes code; the one after it changes these lines and a test label). jit-bench run 6 (id 45298413350): code 26.6% smaller at 4 KiB pages and 22.9% at 16 KiB, translation 33.0% slower, run time 26.5% lower, host instructions 37.5% fewer. `boosted.yml` run 172 (id 45298413158): Xbox core, APK and "Translator tests" green. APK `app-debug.apk` 46,372,424 bytes, signed with the fork's key; artifact `hakuX-Boosted-debug-apk`, 36,194,278 bytes. Translator tests: 84 configurations, every one passed (the reference 141,978 of 141,978; the new line with the old defaults 141,978 passed and 141,957 states compared with the reference, 0 differ), 2 h 59 min against 2 h 56 min on `claude/merge-1123`. `boosted-bench.yml` run 51 shows cancelled though each step it ran passed; not looked into. Not installed or run on a device.
- **2026-11-24, cloud session: a differential test of the translator and thirteen translator fixes, branch `claude/jit-difftest` (cut from `claude/merge-1123` at `bd5d108`, build 159's code; not merged anywhere, nothing on the phone).** Notes: `boosted/notes/jit-difftest.md`. Read that first; this is the short form.
  - **What it is.** `boosted/difftest/` generates short PowerPC programs from fixed seeds (single instructions, and sequences of two to six with forward branches and constants), runs each through our front end, passes and ARM64 back end (built headless as the instruction tests are) and through a reference (qemu-system-ppc64, PowerPC 970, in the 32-bit mode the console runs titles in; a bare-metal harness of ours), and compares every register, CR, XER, CTR, FPSCR's control bits, VSCR and the memory touched. 419 of the core's 455 instructions. Workflow `.github/workflows/jit-difftest.yml`: 25 minutes on every push to `claude/**` on GitHub's ARM64 runner, report in the run's summary and in the artifact `jit-difftest-report`. Green means nothing differs that `boosted/difftest/known-issues.txt` does not list and every case of `regressions.txt` (54) passes.
  - **Found and fixed, one commit each (table with commits in the notes, section 3):** a `lwarx`/`ldarx` whose loaded value is never read was deleted by the dead code pass, so its `stwcx.` could never succeed (a retry loop that cannot end: the one finding that looks like a freeze; whether Gears has such a loop is not known, the notes say how to find out); `mtfsfi` wrote twice its immediate; `mtfsf` applied its mask mirrored; the OE forms of the carrying adds and subtracts did not write the carry; `vcmpbfp` with a NaN; `sraw`/`srad` carry for the most negative value shifted by the full width or more; thirteen AltiVec instructions that were not implemented and trapped (`vmule*`, `vmulo*`, `vmhaddshs`, `vmhraddshs`, `vmladduhm`, `vupkhpx`, `vupklpx`); `vrlb`/`vrlh`/`vrlw` and `vsl`/`vsr` of a constant in the ARM64 back end (a scratch register reused while it held the constant); three wrong folds of vector constants in the constant pass; the NaN of an invalid scalar float operation had x86's sign. Nine of the thirteen are in code shared with upstream's x64 back end.
  - **Found and not fixed (notes, section 4):** CR's summary overflow bits, XER[SO]/[OV] and VSCR[SAT] are not kept (upstream's design; a fix costs instructions in every compare); `mcrf` (the fork's `ppc_mcrf_copies_field`, default off, is right: 47 cases differ with it off and none with it on, which is the measurement PLAN's audit asked for, short of the phone); `stfs` of a double that is not a single; `fmadds`/`fmsubs` rounded twice; NaN payloads.
  - **Second pass, same day (seventeen commits, 65 fixed cases now):** the dropped AND that run 6 found is fixed (`1a93742`: the simplification pass replaced the constant instead of the rotate in `and` of a constant register with a `rlwinm` result; plain integer code, shared with upstream); XER[OV]/[SO] are kept by the OE forms and `mfxer`/`mtxer` (`9f44a12`); **`ppc_mcrf_copies_field` is on by default** (`71bda2f`; the instruction tests' `known-failures.txt` follows); `VECTOR_DENORMFLUSH` no longer overwrites a constant operand (`d36de13`, found by reading every vector sequence for the scratch-register pattern). Left, each because it adds instructions to a common path and wants a phone measurement first: CR's SO bits, VSCR[SAT], `stfs` truncation, `fmadds` double rounding, NaN payloads.
  - **To do on the phone:** a build of this branch (the app workflow runs on every push here too). The fixes change translated code for every title; nothing was measured for speed (the thirteen instructions are written for correctness, element by element).
  - **Not verified:** anything on a device. The "Translator tests" job of the app workflow takes about 100 minutes and was running when this was written: read it before trusting a build of this branch (the changes that could move it are the vector rotate and shift sequences, the constant folds, `vcmpbfp`, and the default NaN, which upstream's own skipped tests expect as it now is).

- **2026-11-18, overnight scheduled session: three diagnostics on `claude/integration-1116`, commit `16c3ab1` (on top of `59538db`, the 3D tiled lower bound fix). Run 149 (id 44271865057): Xbox core and APK jobs green on the first push; bench run 28 green; "Translator tests" still running when written. APK artifact `hakuX-Boosted-debug-apk`, 34.5 MB, sha256 `ce97d7da2c721a20f99b465d863e69d89e9abc2531b96a3f1820ff02df1760c5`. Nothing compiled locally (no toolchain on the PC), nothing run on a device, nothing measured.**
  - `stall_watchdog` (Kernel, **default true**, only observes) and `stall_watchdog_seconds` (Kernel, 10). Every guest thread keeps a ring of its last 16 kernel calls (export, lr, r3..r8, result, frame), written by `X::Trampoline`. A host thread looks once a second: frames still presenting (VdSwap counter moved in the last 2 s) and no guest thread except the swap thread made or returned from a kernel call for N s gives one `STALL REPORT` in xe.log (state, decoded in-flight wait with object type/signalled/timeout, last signaller where known, last safepoint PC, LR, back-chain stack 16 deep, the call ring). Re-arms when a watched thread calls again. Known false positive: a title whose workers all idle in waits for N s at a menu gets one report. Not tracked: last signaller of semaphores and mutants (only XEvent's own fields and the cooperative signal ring).
  - `aot_translate_measure` (CPU, false): after the executable loads, one nice-19 thread translates every .pdata and load-declared function start through `Processor::ResolveFunction` (the guest's own first-call path and locks; dispatch unchanged) and logs `AOT measure:` progress every 5 s and a summary (counts, wall and thread CPU, mean/median/p99/max, 10 slowest, failures, VmHWM, code cache bytes). It changes translation order, which order-dependent passes may see.
  - `a64_guest_memory_order` (a64, 0): 1 = `dmb ishst` before every guest store sequence and `dmb ishld` after every guest load sequence (STORE, STORE_OFFSET, MEMSET, RESERVED_STORE; LOAD, LOAD_OFFSET, RESERVED_LOAD), which is TSO. Not covered: MMIO loads/stores, `ATOMIC_COMPARE_EXCHANGE` (already ordered), memory host code touches for the guest. Slow; a test, not a fix. Takes effect for functions translated after it is set: put it in the config before launch.
  - Next on the phone: `NEXT-SESSION.md` section 00c on the owner's PC.
  - Not done: the xsdk probe workflow another session asked for (it would have been extra pushes beyond this task's budget, on a peer's relayed approval); plan and launch answer in `NEXT-SESSION.md` 00d.

- **`claude/integration-1116`, made 2026-11-17 by the desktop session from `claude/integration-1115` (`b21c96e`). Nothing in it has run on a device; run 134 (`a958e84`) is still what is on the owner's phone.**
  - **Merged with `--no-ff`:** `claude/translator-overhaul` at `ba419cc` (three rounds; its own run 145 green with the whole test matrix; notes `boosted/notes/translator-overhaul.md`, sections 2, 4 and 5), `claude/emu-lifecycle` at `5a62e99` (`boosted/notes/emu-lifecycle.md`), `claude/standin-precompile` at `5142bf4` (`boosted/notes/standin-precompile.md`; its app jobs were green on run 141, its "Translator tests" job failed with the qemu abort the overhaul's section 0 explains and fixes), `claude/park-rework` at `ee24a9b` (`boosted/notes/park-rework.md`, run 139 green). One conflict, a comment in `boosted/bench/CMakeLists.txt`; this side's kept.
  - **Added here, both from the Gears of War runs of 2026-11-14:** `guest_scheduler_yield_spin_gap_us` (Kernel, 20, which is the constant it replaces; Gears' menu yields 9 to 18 us apart, at the edge of it) and `a64_indirect_call_range_check` (a64, false: an indirect call to a target outside 0x80000000..0x9FFFFFFF traps at the call site with `brk 0xF0C1` instead of reading past the indirection table). Upstream files: `kernel/guest_scheduler.cc`, `cpu/backend/a64/a64_emitter.cc`; for `ARCHITECTURE.md` with the rows each merged branch's notes list (not yet copied in).
  - **What changes with nothing new set:** three corrections of the overhaul that are on by default (`inline_leaf_keeps_lr_writers_out`, a mistranslation in the leaf inliner, which the phone's config has on; `a64_longjmp_resume_live_frame`; `dead_context_stores_abi_guard`, which only acts at level 3), and the app ends the emulator's process on quit and 60 s after the activity is left.
  - **Never run together anywhere:** the park rework's poll sites and the overhaul's pinned and shared registers. A poll site hashes guest registers to tell a wait from work; the overhaul's notes say the context copy of shared registers is current during host calls. To watch on the first run that has both on: `poll site looks` against `registers changed`.
  - **Known gaps carried in:** the park rework did not have the Gears and Banjo evidence (`briefs/park-rework-followup.md` on the owner's PC: one-block loops marked by `park_memory_poll_loops` are not poll sites; `IS_TRUE`/`IS_FALSE`); the Gears load crash is in one of `pin_guest_registers`, `park_memory_poll_loops`, `collapse_memory_delay_spins`, `collapse_ctr_spin_loops` and the overhaul builds on the first: narrow it before pinning becomes a default.
  - **Order on the phone** (a handful of sessions; the verify passes can be run by `tools/smoke_all.py` over the three titles without the owner playing): 1, nothing new set (the process gone after quit and after 60 s in the background; baseline numbers; two Gears starts to narrow its load crash). 2, `vulkan_standin_precompile` and `guest_scheduler_park_waits` with `park_pause_poll_loops` and `log_memory_poll_park` (the two `placeholder cover:` lines, the `busy waits:` line, `host perf`). 3, the translator's verify modes (`a64_pin_verify`, `pin_guest_registers_coalesce_verify`, `dead_context_store_verify`, `a64_frame_chain_verify`, `a64_fpcr_known_block_entry_verify`): no verify line in any title. 4, the overhaul's steps 1 to 3 in one run, then 4 to 6. 5, a profile (`tools/profile-all.sh`) with `log_translation_stats`: it is what the overhaul's section 5 asks for before its next pieces (which registers to share, FPCR writes, loads into pins).
  - **Builds:** run 146 (id 44054341411) at `22d0213`, all three jobs green including "Translator tests". APK artifact `hakuX-Boosted-debug-apk`, 36,106,424 bytes, sha256 `871ffbfab878d4b0d37cde82c71931ab0c9d48751d7fa88c241a6ba1b36dcf31`. Not yet installed or run on a device (2026-11-17).
  - **Merged on 2026-11-17 after the run 146 device runs, not yet run on a phone (run 148, id 44182616078, at `50065fc`: core and APK jobs green; APK artifact 36,115,994 bytes, sha256 `ae935c143fcf2924ae1225e4b34d825a303429f933fb85c1ed511ccafd0c83a6`):** `claude/park-hot-loops` (notes `boosted/notes/park-hot-loops.md`) and `claude/standin-device-lost` (notes `boosted/notes/standin-device-lost.md`), both written by workers from the run 146 logs, with no guest image on the PC. Every claim in those notes about what the changes will do is a prediction until measured.
    - Parking: `park_poll_site_backoff` and `park_poll_loops_fixed_addresses` (default on, act only with the parking settings on), `park_delay_sleds` and `park_one_block_poll_loops` (default off). New field `PPCContext::poll_site_skip`. Phone test: config D plus `park_delay_sleds = true`, `park_one_block_poll_loops = true`, `log_memory_poll_park = true`, `dump_functions_at = "82B9BF90"`, at the Fable II combat tutorial with a 180 s profile; compare `sub_82B9BF90` (12.3% of samples on run 146) and `PollSiteVisitFiber` (4.5%).
    - Stand-ins: the device loss cause was not found by reading. Settings to bisect it on the phone, all off by default: `vulkan_dynamic_state_check`, `vulkan_standin_dynamic_state_mask`, `vulkan_standin_shared_forms`, `vulkan_dynamic_color_state_fix`. Run order is in the notes; `vulkan_standin_precompile` stays off until then.
    - Gears of War: second analysis in `device-logs/gears-freeze/ANALYSIS-2.md` on the PC. The load freeze is a knock-on of the load crash (render thread stopped by `KeBugCheck`, main thread waits for it). The object it calls through lies in memory the title never freed. Leading theory, unproven: ARM64 memory ordering (guest loads and stores are plain `ldr`/`str`). The door freeze is probably a separate, deterministic fault. `log_high_frequency_kernel_calls` belongs under `[Logging]`, not `[Kernel]`: the run 146 kernel log did not have it. The 2026-11-14 conclusion that one of four translator settings causes the load crash is not established.
  - **Device runs on run 146, 2026-11-17 (Xiaomi, logs in `device-logs/run146/` on the PC):**
    - Baseline, nothing new set, Fable II warm cache: same as run 134 (39 s to the menu, 29 fps). The emulator process ended about 60 s after the activity stopped: the lifecycle fix works.
    - Gears of War with kernel-call logging (`log_level = 3`, `log_mask = 14`): the render thread (F8000060) calls `KeBugCheck` after the C runtime's "R6025 pure virtual function call"; the main thread then spins with no kernel calls. Same fault as the load crash of 2026-11-14 (a call through a dead object). It loaded once with `pin_guest_registers` and `park_memory_poll_loops` on and failed with logging on, so it depends on timing: the earlier conclusion that one of four translator settings causes it is NOT established. The cell-door freeze has the main thread at the same lr (82613800); a link is not confirmed.
    - `vulkan_standin_precompile = true`, Fable II cold: `VK_ERROR_DEVICE_LOST` at frame 480, seven frames after the first draws with shared stand-ins (32 made, none failed). Switched off again. Cause not found; suspect one of the dynamic states on the bundled Turnip.
    - `guest_scheduler_park_waits` + `park_pause_poll_loops`: yield spinners park (about 700 to 900 a second, 0.5 to 0.7 s of core a second in menus), poll loops never (`poll site looks 118484, registers changed 115594` a second in play).
    - Those two plus overhaul steps 1 to 3 (`a64_tight_sequences`, `a64_fuse_compare_branch`, short branches, `ppc_rlw_narrow_rotate`, `register_allocation_elide_copies`), Fable II cold, 9 minutes: no crash, no visual fault. At the combat tutorial, with the phone capped at 1670/1497 MHz, the GPU command thread was on a core 97% of the time (about 6,600 draws a frame) and the rate fell to 26.
    - Profile at that spot (`profile-D-combat/`, 180 s, 3.66 cores busy): translated code 66%, libe.so 17%, libc 10%, Turnip 4%. `sub_82B9BF90` on the 3D Engine thread (Guest CPU 3) is 12.3% of all samples, about 0.45 of a core in one wait loop that nothing parks. `xe::kernel::PollSiteVisitFiber` on Guest CPU 0 is 4.5%, about 0.16 of a core: the cost of poll sites that never park. `sub_82C62548` on Guest CPU 5 is 5.6%.
    - Phone left with config D (`run146/config-D.toml`: parking on, stand-ins off, overhaul steps 1 to 3 on) and the Gears per-title config `bisect1`.
  - **Pipeline libraries:** local branch `claude/pipeline-libraries` (three commits on top of `22d0213`, head `8c5a685`, not pushed, never built by Actions, never run). Notes in `boosted/notes/pipeline-libraries.md` on that branch. Setting `vulkan_pipeline_libraries`, default off.

- **Parked 2026-11-15 about 00:15 at the owner's request (usage limit). Start from `NEXT-SESSION.md` in the folder above the repository on the owner's PC; it is the current handover.** What the evening of 2026-11-14 added, beyond the entry below this one:
  - **Three titles, cold caches, run 134's build** (logs in `device-logs/smoke-20261114-22*/` and `device-logs/gears-freeze/`). The same two faults in each: stand-in pipelines compiled one by one on the GPU command thread (Fable II 194, slowest 420 ms; Banjo-Kazooie's title screen 720, slowest 452 ms, 17 seconds with a frame over 100 ms; Gears of War's menu 43, slowest 376 ms), and guest threads pinning cores on waits (Gears' menu: G0 and G3 at 96% each with the GPU thread at 5%, 6.4 million empty yields in under a minute; Banjo's title screen G0 98%). The pixel interpreter refused 362 of 667 placeholders on Banjo (too many textures 350) and 73 of 150 on Fable II (1D or 3D texture 68, too many textures 51).
  - **Gears of War (4D5307D5).** (1) With the phone's config it crashes about 64 s in, at campaign load: the render thread (tid 0xD) `bctrl` at 0x82444F78 with CTR 0x40360000, a heap address (`device-logs/gears-freeze/ANALYSIS.md`). With a per-title config that sets `pin_guest_registers`, `park_memory_poll_loops`, `collapse_memory_delay_spins` and `collapse_ctr_spin_loops` to false it loads, with `guest_scheduler` on or off: **the load crash is in one of those four fork settings, not the scheduler.** Not yet narrowed to one. That per-title config is what is on the phone now (`gears-freeze/4D5307D5.config.exp2.toml`). (2) It then freezes at the first cell door, after "Objectives updated", every time, with the scheduler off and on and with `xma_decoder` "new" and "old". The thread dump (`xe-gears-stall2.log`, `xe-gears-stall3-xma-old.log`) shows no deadlock: main and render threads running, 30 frames a second, events every frame, the streaming thread idle. The title is waiting for something; a public xenia report names an audio freeze at this door, the decoder switch did not help. Next: kernel-call and audio logging at that point. (3) Black patches on characters: canary has an optional "Black Shading Fix" patch for the title; not tried.
  - **The emulator outliving the app:** `claude/emu-lifecycle` (`5a62e99`, app build green, run https://github.com/ctyldsley/hakuX-Boosted/actions/runs/43646812825): the home path only soft-pauses the core and busy-waiting guest threads spin for ever; the branch ends the session 60 s after the activity stops and ends the process at once on quit, with a watchdog. Notes in `boosted/notes/emu-lifecycle.md` on that branch. Not merged, not on the phone.
  - **Branches in progress, none merged, none on the phone:** `claude/park-rework` (a cloud session; adaptive park gate, its notes say done; a second reader's three gaps are in `briefs/park-rework-followup.md` on the owner's PC), `claude/standin-precompile` (shared stand-in pipelines made on creation threads behind `vulkan_standin_precompile`, twelve 2D texture slots; see its notes for its build state), `claude/translator-overhaul` (a cloud session; its first job is why the "Translator tests" job failed on `claude/integration-1115`, run 135).
  - **The smoke test:** `tools/smoke_all.py` on the owner's PC starts each installed title by intent, samples it, pulls and parses its log, writes `summary.md`. Its `input keyevent` presses got Gears past its title screen but did not select menu entries: it cannot reach gameplay yet. An adb drop mid-run leaves the title running.
  - **Not confirmed, despite what the entry below first suggested:** any gain from `guest_scheduler_lean_yield` and `host_thread_state_slot` on the phone (G0 was 60 to 70% in run A and 94 to 97% in run B).
  - **The owner's question, to answer with evidence before more tuning:** whether to keep building on the XenDroid/xenia core or to rebuild parts for Android. Tonight's faults sort into the fork's own additions (the load crash, parking that never parks, stand-ins compiled on the GPU thread, the process outliving the app) and inherited behaviour (the cell-door wait, the shading patch). A per-title list of which is which, across more titles, is what decides it.

- **First device runs of `claude/integration-1115`, 2026-11-14 about 21:00 to 21:40 (run 134's APK, sha256 checked, installed with `adb install -r`; Fable II; logs in `device-logs/run134-A/` on the owner's PC; backup of config, saves, per-game configs and patches from before the install in `device-logs/pre-1115-backup/`).** One session each, so these are single measurements.
  - **Launch 1** (the working config plus `host_thread_state_slot`, `host_thread_state_verify`, `guest_scheduler_lean_yield`; warm cache, plugged in): profile and saves there; **no `HostThreadState mismatch` line**; 29 to 30 frames a second; G0 97% and G3 88% of a core (verify on). The app's new config store rewrote `xenia-canary.config.toml` at launch (117 KB to 12 KB: comments gone, every value kept, ten of the app's own keys added), left a `.bak` and no `.tmp`.
  - **Run A** (verify off, `guest_scheduler_park_waits` and `park_pause_poll_loops` on; cold cache, unplugged, about 340 s of play): **G0 60 to 70% of a core** (95% on run 90), 30 frames a second held from 80 s on. **Nothing was parked:** `busy waits: parked yield spinners 0, poll loops 0`, `looks that did not park: an event since the last look 131782`, `events counted 4223165`, `poll site looks 0`. G3 stayed at 99%. So the park's rule "no event since the last look" never holds on a title that sets events all the time, and the translator marked no pause-and-poll loop: the gate needs another design, not other numbers. First two minutes: 6 seconds with a frame over 100 ms (worst 812 ms), 639 draws skipped (604 on run 90); the owner saw a black flicker at the start and a texture glitch on the floor, "improved, not resolved". Frequency limit 3628 to 1670 MHz in five minutes; GPU command thread 70 to 80% of a core at the end. 11 late wakes, longest 36.5 ms in play; no device loss.
  - **Found: the emulator process keeps running after the owner closes the app.** Twice (after launch 1 and after run A) `com.rfandango.haku_x.debug:emu` was still alive with the launcher in front, `Guest CPU 0` and `Guest CPU 3` at 96% of a core each, no frames. That heats the phone for as long as it is left, for any title. To fix in the app (stop or suspend the core when the activity is left).
  - **Run B** (run A's config with the two park settings off and `vulkan_placeholder_interpreter = 2`, `vulkan_placeholder_depth_only_async`, `vulkan_placeholder_ps_mode = 3`, `vulkan_pipeline_creation_adaptive`, `spirv_tfetch_vector_signs`; cold cache, unplugged, about 290 s of play; `device-logs/run134-B/`): no device loss; the owner saw the same black flicker, the same textures glitching and about the same stutter, "similar to last run". `placeholder cover`: draws skipped 448 (639 in run A); **placeholders made on the GPU command thread 194, slowest 420.3 ms**, handed to creation threads 0, with the interpreter's version 2 177; pixels drawn by the interpreter for 77 placeholders, refused for 73 (1D or 3D texture 68, too many textures 51, fetch query 28). First two minutes: 5 seconds with a frame over 100 ms, worst 873 ms (run A: 6, 812 ms). So the stand-ins themselves are compiled on the GPU thread one by one and that is now the hitch. G0 was 94 to 97% of a core in this run against 60 to 70% in run A at a higher clock (2112 MHz by 135 s here, 2745 there): **run A's G0 figure is not confirmed as a gain**, the two runs differ in clock and in the park settings. The emulator was again alive after the app was closed (39.8 C).
  - **The owner's direction, 2026-11-14:** leaps for every title, not Fable II tweaks: full compatibility, smoothness, no shader compile stutter, headroom for resolution and 60 frames a second; rewrites where they pay, cloud sessions for the long pieces, and a test that starts every installed title without the owner playing each.

- **One build with everything, 2026-11-14 evening: branch `claude/integration-1115`, made by the desktop session from `claude/integration-1114` (`1ba8d00`). Nothing in it has run on a device.** `claude/integration-1113` (run 90) is still what is on the owner's phone and still the known-good build.
  - **Merged with `--no-ff`, no conflict in any:** `claude/guest-waits` at `5e67bde` (notes only over what 1114 had), `claude/shader-first-run` at `b718ad5` (12 commits: the pixel interpreter, depth-only async, the adaptive creation threads, the fetch's vector sign step, the record's import and export), `claude/translator-wide` at `0665311` (15 commits, all new: the translator tests in CI, wide pinning, the cheaper-code settings, translate ahead). `claude/defaults-config`, `claude/bench-harness` and `claude/memory-watches` were already in 1114.
  - **Applied from the notes' "files I do not own" lists** (each marked `hakuX-Boosted:` and in `ARCHITECTURE.md`): `config.cc`, `SaveConfig` and `SaveGameConfig` write a `.tmp` and rename it over the file (defaults-config); `gpu/command_processor.cc` calls `NoteWaitEvent()` after the read pointer write-back (guest-waits; does nothing unless `guest_scheduler_park_waits` has parked a thread); `base/mutex.cc` uses bionic's `gettid()` on Android (guest-waits). The first and third change what a build with nothing set does: to check on the first run (settings still save; no `.tmp` left beside the config; no hang at start, since the global lock's owner id now comes from bionic).
  - **Not applied, on purpose:** the defaults `guest_scheduler_skew_bound_us = 2000` and `guest_scheduler_skew_cap_multiple = 100` (guest-waits asks for a cold start with the first frame back near 8 s first); `defaults_date = 2026080113` (unproven on the phone); the other pause idioms in `ppc_emit_alu.cc` (changes translation for every title, and its notes say it is not needed); memory-watches' vertex-buffer tail page and `MakeRangeValid` lock in `gpu/shared_memory.cc` and the lock-free fibre stack registry in `base/threading_fiber.cc` (real changes that want their own branch and the phone's `memory watch:` line first); the app's "preparing shaders" screen and the two export and import settings rows (shader-first-run; Kotlin work, the core side is in). These stay on the backlog.
  - **New settings since 1114's list, all defaulting to today's behaviour.** shader-first-run: `vulkan_placeholder_depth_only_async`, `vulkan_placeholder_ps_mode = 3`, `vulkan_pipeline_creation_adaptive` (and `_frame_ms`), `spirv_tfetch_vector_signs`, `vulkan_placeholder_interpreter_vertex_textures`, `vulkan_placeholder_interpreter_vertex_budget`, `shader_record_export_path`, `shader_record_import_path`. translator-wide: `pin_guest_registers_wide`, `pin_guest_registers_flags`, `pin_guest_registers_max_int`, `_max_vec`, `eliminate_dead_context_stores` (0 to 3), `a64_fuse_compare_branch`, `a64_short_forward_branches`, `a64_linked_calls`, `a64_stack_access_no_fixup`, `propagate_context_constants`, `translate_ahead`, `ppc_mcrf_copies_field`, and the verify modes `a64_pin_verify`, `dead_context_store_verify`, `a64_stack_access_verify`, `context_constant_verify`.
  - **Order on the phone** (the owner plays; a handful of runs; config built whole on the PC, pushed, read back; back up the config and `content/` before the first install, the config store is new code): run A, the working config plus `host_thread_state_slot`, `guest_scheduler_lean_yield` (one launch with `host_thread_state_verify` first), cold, for the time to the first frame with `guest_scheduler_skew_host_progress`; run B, shader-first-run's table rows 1 to 6 (`shader-first-run.md`, "Settings, in the order to try them"); run C, the translator's table (`translator-wide.md`, section 5), verify modes first, saves backed up. `guest_scheduler_park_waits`, `park_pause_poll_loops` and the memory watch settings after those, in 1114's order below.
  - **Builds, commit `a958e84` (the merge plus the three changes):** app run 134, https://github.com/ctyldsley/hakuX-Boosted/actions/runs/43636621833: "Xbox core" and "APK (both cores)" green, so the APK to test is this run's artifact `hakuX-Boosted-debug-apk` (check its sha256 against the run's digest before installing). The "Translator tests" job of the same run takes about 100 minutes and was still running when this was written: read its result on that page before run C on the phone. Bench run 12, green, https://github.com/ctyldsley/hakuX-Boosted/actions/runs/43636621822. The plain merge `caf0f80` (runs 133 and 11) was cancelled by the next push and never finished.
  - **What bench run 12 says** (a GitHub ARM64 runner against `claude/integration-1113` in the same job; not phone numbers). The scheduler section repeats what the rig measured for guest-waits alone, so the merge lost none of it: the empty `NtYieldExecution` with lean yield 42.1 ns against 58.3 (-27.8%), with lean yield and the slot 40.1 against 51.7 (-22.4%), with the slot alone 237 against 259 (-8.3%); zero delay with lean yield 54.7 against 64.2 (-14.8%); `Fiber::SwitchTo` with the slot 10.4 against 11.8 (-11.5%). With nothing set, every row is inside the noise except `zero_delay_nothing_ready`, about 3.6 ns dearer (+5.7%), the same step `bench-harness.md` saw on branches that do not touch the scheduler and put down to where a rebuild's code lands. **The translator section measures nothing of `claude/translator-wide`:** host instructions run and emitted per guest instruction are identical to 1113 on all six loops, which confirms the defaults translate the same code, but the rig only switches the four older settings (`pin_guest_registers` still pins 0 of 108 functions, as it must without `pin_guest_registers_wide`). The commit after `a958e84` adds rows for the translator's settings and for `guest_scheduler_park_waits` to `boosted/bench/core/run-core.sh`; that push starts new runs of the same core code (it also restarts the 100-minute translator tests), and their numbers are in the line below once read.
  - **Bench run 13, commit `2883653`, green, https://github.com/ctyldsley/hakuX-Boosted/actions/runs/43639104867: the first numbers for the translator's settings** (six synthetic loops on the runner, each against this branch's own defaults row; no row reported a wrong result or failed to run; not phone numbers). Host instructions run per guest instruction, defaults then everything together (wide pinning with flags, short branches, linked calls, dead stores 2, fused compare and branch, constants): integer 5.523 to 5.285 (-4.3%), float 7.778 to 7.556 (-2.9%), vector 10.22 to 10.00 (-2.2%), calls 3.963 to 3.926 (-0.9%), copy 6.271 to 5.738 (-8.5%), host calls 19.33 to 19.17 (-0.8%). Time per guest instruction together: integer 0.560 to 0.535 ns, vector 0.904 to 0.889, float and host calls within 1%; `calls` and `copy` are the rig's two-speed loops and their times are not to be read. By setting: short branches and the fused compare each take 2 to 4% of the instructions run on the integer and copy loops; `pin_guest_registers_wide` now pins a register in 48 of 108 functions (0 before) and leaves the instructions run the same, as its notes say it would (moves in place of memory operations), with the vector loop 0.904 to 0.852 ns and integer 0.560 to 0.547; `a64_linked_calls`, dead stores at level 2 and the constant pass change nothing on these loops (none has a call to a later-translated function, a dead store across blocks or a constant register). So on the rig the translator's settings are worth a few per cent, not a leap; the titles' code may differ and only the phone says. `guest_scheduler_park_waits`: a thread that only yields leaves 0.008 of a core busy, against 0.042 with the older `park_yield_spinners` and 1.0 unparked; with another fibre ready and for the wait and wake round trips its times are the defaults'. App run 135 of the same commit (same app code as 134) carries the translator tests; read its result before run C.

- **The overnight merge, 2026-11-14 07:00 UTC: branch `claude/integration-1114`, made by the scheduled routine (Section B of `boosted/notes/OVERNIGHT-2-ROUTINES.md`). Nothing in this build has run on a device.** Every statement below about behaviour is what the branches' notes say the code is meant to do; the only checks are the GitHub Actions builds. `claude/integration-1113` was not pushed to and is still the known-good build on the owner's phone. The merge added what the branches hold and nothing else: no default and no code was changed by the routine, and the changes the notes ask the desktop session to make in files their sessions did not own are listed below, not applied.
  - **Merged, in this order, all without a conflict** (each cut from `claude/integration-1113`; head commit; its own app build):
    1. `claude/defaults-config` at `88087cb`, run 103 (https://github.com/ctyldsley/hakuX-Boosted/actions/runs/43527716879). Notes: `boosted/notes/defaults-config.md`.
    2. `claude/guest-waits` at `fc5767e`, run 102 (https://github.com/ctyldsley/hakuX-Boosted/actions/runs/43526024888). Notes: `boosted/notes/guest-waits.md`. Its notes' "Build" section names runs 98 and 100, which were cancelled by later pushes; 102 is the one that finished.
    3. `claude/shader-first-run` at `083363d`, run 118 (https://github.com/ctyldsley/hakuX-Boosted/actions/runs/43558940168; the last code commit `cbe3740` is run 117). Notes: `boosted/notes/shader-first-run.md`. Two of its three steps were written by the 02:30 and 04:30 resume checks.
    4. `claude/memory-watches` at `efd9e23`, run 112 (https://github.com/ctyldsley/hakuX-Boosted/actions/runs/43551720820; the last code commit `31ec107` is run 108). Notes: `boosted/notes/memory-watches.md`.
    5. `claude/bench-harness` at `f48c5f6`, run 116 (https://github.com/ctyldsley/hakuX-Boosted/actions/runs/43554304934; its own bench workflow, run 8, was green too). Notes: `boosted/notes/bench-harness.md`. It adds `boosted/bench/**` and `.github/workflows/boosted-bench.yml` and changes nothing in the app. With it merged, a push to this branch also runs the bench workflow, which is judged separately from the app build.
  - **Skipped:** `claude/translator-wide`. The branch does not exist: no session started the translator's task overnight (the 04:30 resume check found the same). So nothing of "pinned registers on thousands of functions, cheaper translated code, instruction tests in CI" is in this build. `boosted/notes/bench-harness.md` ("Findings for the other sessions", 2 and 3) holds two findings for whoever takes it up: why `pin_guest_registers` pins nothing in a tight loop, and that `a64_lean_extern_thunk` does not change a call through an import thunk.
  - **New settings, by branch** (from the notes files, defaults checked against the merged code):
    - `claude/guest-waits`: `guest_scheduler_park_waits` (Kernel, false; implies lean yield; replaces `guest_scheduler_park_yield_spinners` and `guest_scheduler_park_poll_loops`, which stay off with it), `park_pause_poll_loops` (CPU, false; read when a function is translated; parks nothing without `guest_scheduler_park_waits`), `guest_scheduler_park_wait_after_us` (Kernel, 200), `guest_scheduler_park_wait_max_us` (Kernel, 1000, clamped to 100..4000), `guest_scheduler_skew_host_progress` (Kernel, **true**; read only with `guest_scheduler_skew_bound_us` set, which is 0 by default). Existing settings that now do more: `host_thread_state_slot` and `host_thread_state_verify` (also the scheduler's CPU index and the guest thread of a JIT hook or of `NtYieldExecution`), `guest_scheduler_lean_yield` (its path is now `TryEmptyYield`), `log_memory_poll_park` (also says why a loop was not taken).
    - `claude/shader-first-run`: `vulkan_placeholder_interpreter` (Vulkan, 1; 2 is the new guest shader interpreter for a placeholder's vertices; read once at start-up; does nothing without `vulkan_placeholder_pipelines` and `async_shader_vs_interpreter`), `vulkan_placeholder_interpreter_tessellation` (Vulkan, false; only with the former at 2; read once at start-up).
    - `claude/memory-watches`, all in `[Memory]`: `memory_watch_log` (false), `memory_watch_lean_fault_handler` (false), `memory_watch_bridge_runs` (false), `memory_watch_arm_ahead_kb` (0), `memory_watch_arm_ahead_spurious_limit` (4, only read with the former), `memory_watch_uffd` (false).
    - `claude/defaults-config`: no new setting. `claude/bench-harness`: none.
  - **What this build does differently with a config that sets nothing new** (so the first run is not quite "run 90 again"):
    - The phone's working config has `guest_scheduler_skew_bound_us = 2000`, so `guest_scheduler_skew_host_progress = true` changes what that config does at once: the bound no longer holds for a host thread that is busy in host code. That is the intended fix for the 27 s to the first frame; `false` is run 90's behaviour exactly.
    - The default literal of `vulkan_async_skip_draws` is now `true` (was `false`), to agree with the bundled config, which has always shipped `true`. A config that lists the key is unaffected.
    - Two settings rows show what the core runs when the key is absent: `vulkan_in_pass_resolve` Off (was shown On), `framerate_limit` 0 (was 60). The core's behaviour is unchanged. The row "Readback memexport" is gone (the core has no such setting).
    - Every write of the 360 config from the app goes through one guarded path (`ConfigGuard`, `ConfigFiles.writeAtomic`, a `.bak` beside the file); a missing or unreadable config is restored from its backup, or rebuilt with the profile, the bundled Turnip path and the touch choice put back, with a notice. This runs at the first launch whatever is set.
    - `host perf` finds the GPU command thread by the start of its name; `BaseHeap::QueryRangeAccess` stops at the first unreadable page (same answer); the `cube` fix in the shader translator; one extra load in the scheduler's wake hooks; the installed signal handler is the timing wrapper (`ExceptionHandlerCallbackTimed`).
    - The look: one dimming behind in-game panels, one frame rate counter on both consoles, a ring for the highlighted option, no divider lines on the 360 side's lists, an amber "changed" label.
  - **To check on the device first, as the notes ask:**
    - Before anything (the routine's own caution, not from a notes file): copy the saves and the phone's config to the PC. The config store is new code that touches the file at launch.
    - defaults-config, the config (its "What the build cannot verify"): delete `xenia-canary.config.toml` and open the settings (card says "restored", tuned values, profile signed in); delete it and its `.bak` (card says "reset", profile signed in again, driver row "Turnip, bundled with the app", Fable II shows its saves); a line of rubbish in the file (restored, the rubbish kept in `.unreadable`); `logcat -s ConfigGuard ConfigFiles`; change a setting and see the `.bak` hold the old value with no `.tmp` left. On the PC: `device-logs/run90-all-on/xe.log` should say `driverID: QualcommProprietary` with an empty `vulkan_lib_path`; if it says `MesaTurnip` the notes' reading of why the defaults run was so bad is wrong. Also diff `device-logs/restore-config.toml` against the bundled `default_config.toml` (the script is in the notes): the session found no tuned values in the repository to make into defaults.
    - defaults-config, the screens and the look (its "To see on a device"), by screenshot, not the text tree: the counter in an Xbox and an Xbox 360 game; the pause menu's ring with a controller and the dimming not looking green; the Xbox 360 tab's notice card, sign-in row and shader cache rows with real sizes, and clearing one; the lists without divider lines; the light theme. The earlier `key(shown)` tab fix is still unconfirmed on screen.
    - guest-waits: run 1 of its "Order on the phone" with nothing set is the merge check (no `busy waits are parked` line, `GPU Commands tid ...` instead of `GPU missing`, the rest as run 90). Then `host_thread_state_slot` with `host_thread_state_verify` once: no `HostThreadState mismatch` line of any kind, before the slot is trusted.
    - shader-first-run: with `vulkan_placeholder_interpreter` at 1 or unset nothing changes (the merge check). Version 2 has never drawn anything anywhere: first with `vulkan_placeholder_ps_mode = 0` (missing or misplaced occluders, a device loss or a validation error at the first placeholder draw), then with the stand-in on (the right textures, not swimming). The tessellation setting only after that, in a place with tessellated geometry; at start-up `N of 8 tessellation evaluation modules made` should say 8.
    - memory-watches: `memory_watch_log = true` alone first; its `memory watch:` line decides which of the others is worth trying. `memory_watch_uffd` last and alone: the start-up line says whether the phone grants userfaultfd at all, `failed` must be 0, watch for corrupted textures and a freeze.
  - **Asked of the desktop session by the notes, in files their sessions did not own. Not applied by this merge** (the routine may not change code):
    - `config.cc`, `SaveConfig` and `SaveGameConfig`: write to a `.tmp`, flush, `fsync`, rename (defaults-config, "For the desktop session to apply at merge"). Until then a process killed inside either write leaves a truncated file, which the guard restores from a backup at most one change behind.
    - `gpu/command_processor.cc`: `kernel_state_->guest_scheduler()->NoteWaitEvent();` after the read pointer write-back, so a parked wait on the GPU ends with the GPU's progress instead of at its deadline; `base/mutex.cc`: `gettid()`; `cpu/ppc/ppc_emit_alu.cc`, the other pause idioms (guest-waits, "For the merge").
    - `gpu/shared_memory.cc` and `gpu/vulkan/vulkan_shared_memory.cc`: do not watch the page a vertex buffer request ends in the middle of, behind a setting (the only fix for a fault per draw); hold the global lock once across `MakeRangeValid` and the arming; `base/threading_fiber.cc` `Fiber::IsStackOverflowFault` locks a `std::mutex` inside a signal handler (memory-watches, "Changes I recommend in files I do not own").
    - Defaults recommended and not applied: `guest_scheduler_skew_bound_us = 2000` and `guest_scheduler_skew_cap_multiple = 100`, once a cold start shows the first frame back near 8 s (guest-waits, "Defaults: recommended, not applied"); `defaults_date = 2026080113` in the bundled config (defaults-config, "Flagged, not changed").
  - **Not run by the app build:** `ConfigFilesTest` and `SettingsSchemaTest` (unit tests), `base/memory_watch_test.cc` (run by its session on an x86-64 container only), the shader rig under `gpu/first_run_rig/` (run on lavapipe for the plain vertex form only; it does not draw the code in the draw path or the tessellation forms).
  - The upstream files each branch changed are now in `boosted/docs/ARCHITECTURE.md`.
  - **The green build: run 119, commit `cd2092d`, https://github.com/ctyldsley/hakuX-Boosted/actions/runs/43569293659** (all five merges together, first attempt; nothing was dropped). It proves the code compiles together and the APK packs, nothing about behaviour. The bench workflow on the same commit was green too (run 9, https://github.com/ctyldsley/hakuX-Boosted/actions/runs/43569293644). The commit that adds these last lines changes this file only and starts one more build of the same code.
  - **The order to switch the new settings on, safest first** (the routine's ordering of what the notes say; each group on top of the ones before it once it has been seen to work, the config built whole on the PC, pushed and read back):
    1. Nothing new set, the phone's working config as it is, with the diagnostics `host_perf_log`, `guest_scheduler_stats` and `memory_watch_log = true` (log lines only). This is the merge check for every branch and the config store's first launch; on a cold start it also shows the time to the first frame with `guest_scheduler_skew_host_progress` at its default of true (set it to false to get run 90's behaviour back).
    2. `memory_watch_lean_fault_handler = true` and `memory_watch_bridge_runs = true`: the two its notes call safe; nothing drawn can change.
    3. `host_thread_state_slot = true` with `host_thread_state_verify = true` for one run (no `HostThreadState mismatch` line), then verify off.
    4. `guest_scheduler_lean_yield = true`.
    5. `guest_scheduler_park_waits = true` (leave `guest_scheduler_park_yield_spinners` and `guest_scheduler_park_poll_loops` off). If it is worse: `guest_scheduler_park_wait_max_us = 300`, then `guest_scheduler_park_wait_after_us = 500`.
    6. `park_pause_poll_loops = true` on top of 5.
    7. `memory_watch_arm_ahead_kb = 64`, then `256`: can be slower, not wrong; off again if `ahead` faults are a large share or the frame rate falls.
    8. `vulkan_placeholder_interpreter = 2` (a restart each time): first with `vulkan_placeholder_ps_mode = 0`, then with the stand-in. It has never drawn anything, so a device loss or wrong geometry is possible.
    9. `vulkan_placeholder_interpreter_tessellation = true` on top of 8.
    10. `memory_watch_uffd = true`, last and alone at first: the one its notes say could be wrong on the phone in ways no test here can see.

- **Scheduled for the night of 2026-11-13 to 14 (UK time, cloud routines in the HakuX environment, no connectors attached; instructions in `boosted/notes/OVERNIGHT-2-ROUTINES.md`).** 02:15 `claude/bench-harness` (a benchmark rig in GitHub Actions on ARM64 for the yield path, thread look-ups and translated code) and `claude/memory-watches` (the cost of page protection: `memory.*`, `base/memory*`, the fault handler). 02:30 and 04:30 a resume check: any of the six branches with unfinished notes and no commit for 90 minutes is carried on, one branch per check. 07:00 the merge: every branch whose own build is green goes into a NEW branch `claude/integration-1114`, which is pushed and built; `claude/integration-1113` stays as the known-good build on the owner's phone. The merge writes its own section here. In the morning: read that section, check each merged branch's notes before trusting the merge, install the `claude/integration-1114` build, and test with the owner, safest settings first. Remember the config rule: build the whole file on the PC, check it, push it, read it back.

- **Overnight 2026-11-13 to 14: four cloud sessions briefed by `boosted/notes/OVERNIGHT-2.md`, which also holds the day's measurements in one place, including the 180 s all-thread profile of run 90 (`device-logs/run90-profile`).** Branches: `claude/shader-first-run` (`gpu/**`), `claude/guest-waits` (`kernel/**` and the thread plumbing), `claude/translator-wide` (the rest of `cpu/**`), `claude/defaults-config` (the apps, the bundled default config, default values). All based on `claude/integration-1113`; none may push to it. The profile's headline: GameThread's dispatch thread is only 52% translated code (the dynamic TLS resolver alone is 8.2% of it, the scheduler's yield and dispatch path most of the rest), and the 3D Engine thread is 61.6% in one busy wait (`sub_82B9BF90`); the GPU command thread uses 0.46 of a core. So the two full cores are mostly waiting, which is heat and throttling, and there is headroom the title is not using. In the morning: fetch the four branches, read their notes, merge into `claude/integration-1113`, build, and test with the owner. On the phone the config is the restored working one (profile signed in, the run 90 settings); Fable II's and Banjo's shader caches are warm.

- **Run 90 with the restored config, Fable II, cold cache, 2026-11-13 22:00 to 22:15 (`device-logs/run90-full`, 24,270 frames, 13.5 minutes, battery 44 C at the end, no freeze).** Settings: skew bound 2000 us (cap multiple 100), the placeholder model with the shader notes' steps 0 to 2 but `vulkan_placeholder_async = false`, `shader_ahead`, `shader_ahead_speculate`, `pin_guest_registers`, `simplification_skip_unchanged_blocks`, `a64_thunk_fpcr_compare`. **The freeze condition happened and the title carried on.** At frame 23,665 the phone was at its floor (1440/1267 MHz) and squeezed the threads (in that second G0 waited 660 ms, G1 506 ms, G3 600 ms for a core; 7 frames, the longest 259 ms) and the worker `XThread001B` ran 116.6 ms after its start signal. On earlier builds 64 ms was enough to deadlock. It played on for another 600 frames until the owner stopped. One instance, so strong evidence for the skew bound, not proof. Skew cost: loading 62 s with 1,221 holds and 35.3 s held (27 s to the first frame against 8 s without the bound); play 2,694 holds, 6.7 s held in 792 s (0.8%). Shaders: draws skipped 604 (8,281 with async placeholders, 2,953 in run 73): 357 `vertex shader not translated`, 247 `no placeholder`; the reasons, by shader pair: not translated yet 30, vertex shader fetches textures 20, loaded inline (`IM_LOAD_IMMEDIATE`) 11, tessellated 10, loops 4, primitive expanded in the vertex shader 3. 176 placeholders, 2.4 s in all on the GPU command thread (worst 257 ms, 9 over 100 ms). 267 real pipelines, 34.7 s of compile, 104 over 100 ms, worst 824 ms. Look ahead: 237 pairs seen ahead, 96 translations queued ahead, first pipeline asked for 833 ms after the look ahead on average (mean includes a 94 s outlier). Speculation is poor as built: 74 made, 14 hits (only 2 ready in time), 193 misses, 60 written off, 125 refused by the caps, 10.2 s of compile spent on them. The first two minutes still hitch as the baseline (15 seconds with a frame over 100 ms, 12 in the baseline): stand-ins fixed what is drawn, not when the real pipelines arrive. After that 29.7 to 29.8 with 0 to 2 seconds a two-minute block over 100 ms. Translator: 17 functions pinned of 24,576 considered (9,085 with loops); 0 mismatches; the simplification skip avoided 44% of block walks (4.58 of 10.29 million). GameThread's dispatch thread still 93 to 96% of a core, the spinner (G3) 98%.

- **A wasted run and its cause, 2026-11-13 21:45: the desktop session destroyed the phone's config with `sed -i`.** After the Banjo run the config file belonged to the app; the session's `sed -i` (to add `spirv_optimize = 1`) left no file behind, the check printed nothing and that was not noticed. At the next launch the 360 side found no config and copied `default_config.toml` over (`ConfigStore.ensureLiveFileExists`). So the owner's Fable II run at 21:45 was on factory defaults: no profile signed in (hence 'saves lost' and 'cannot save'; the saves were on the phone untouched), none of the tuned settings, and it looked and ran much worse (`device-logs/run90-all-on`, which is therefore a defaults run, not an all-on run). Restored from the config dump at the top of the Banjo run's log (`device-logs/restore-config.toml`), parsed and pushed whole. **Rules from this: never edit the phone's config in place. Build the whole file on the PC, check it parses, push it, read it back, and confirm the profile line and the changed keys before handing the phone over. Read every command's output.** Two product points it exposed: the defaults are far worse than the tuned config, so the shipped default config needs the proven settings; and a missing or unreadable config should not silently sign the player out.

- **A second title on run 90: Banjo-Kazooie: Nuts & Bolts (`4D5307ED`), 2026-11-13 20:55, cold cache, with the skew bound, the shader set (async placeholders off) and the translator's settings all on (`device-logs/run90-banjo`, 10,411 frames).** The owner: the first 20 to 30 seconds terrible (menu background white, frame times wild), then stable, good looking and fast in game. The log: seconds 9 to 55 are the bad stretch: 8 s with no frame at all, then about 5 frames a second with frames near 200 ms easing down to 50 ms over half a minute, then 30. In that stretch 355 real pipelines took 105.8 s of compile time between them (the four compile threads full for 47 s of the run), 519 placeholders took 0.8 s in all, and 424 draws were skipped. Over the run: 819 real pipelines, 206.6 s of Turnip compile; 499 took over 100 ms and 136 over 500 ms (worst 1,287 ms). So the stand-ins did their job here (few draws lost) and the cost moved to slow frames while they are in use and the compiles queue: every placeholder is the 51 KB interpreter vertex shader. Whether those 200 ms frames are the interpreter on the GPU or the GPU command thread is not known: `host perf` still reports `GPU missing` for that thread. Translator: no crash and nothing wrong seen in play, but `pin_guest_registers` pinned 10 functions of 12,288 considered (4,841 had loops), so it has barely been exercised; 0 verify or skip mismatches; the simplification skip avoided 36% of block walks. The pinning pass's eligibility is the thing to widen. The driver's compile time is the wall for first-run smoothness on every title. Next Fable II run adds `spirv_optimize = 1`, the one existing switch aimed at it.

- **Run 90 (all three rewrites merged), first device run, 2026-11-13 20:40: skew bound 2000 us (cap multiple 100) with the shader notes' steps 0 to 2 and `shader_ahead` + `shader_ahead_speculate` (`device-logs/run90-skew-shader`, cold cache, 17,741 frames, no freeze).** The owner: early glitches worse (the opening bird sequence badly broken), then stable, frame pacing felt steadier. Shaders: draws skipped rose to 8,281 (2,953 in run 73's stand-in run). 7,298 of them are `placeholder compiling`: `vulkan_placeholder_async = true` hands the placeholder to a creation thread and the draw is dropped until it is done (waits for one totalled 273 ms over 83 waits). So async placeholders made it worse; switched off for the next run. Another 845 `vertex shader not translated`, 134 `no placeholder`. Look ahead: 204 pairs seen ahead, 84 translations queued ahead, the first pipeline of a pair asked for about 700 ms after it was seen on average (one outlier of 73 s in that mean), 57 speculative pipelines; hits and waste still to read. Real pipelines 265 (199 before; the difference is speculation). Skew bound: 4,114 holds, 37.6 s held in all, but 31.7 s of that in loading (frames under 1,000): the progress gate holds the other CPUs while GameThread is in host code, as its notes predicted, and the time to the first frame went from 8 s to 22 s. In play: 2,752 holds, 5.9 s over 569 s (about 1%), 34 by the start gate. 641 holds ended at the cap, nearly all in loading. Late wakes 16; the two over 100 ms were at frame 1 behind a hold. Frame rate as before (29.6 to 29.8 after two minutes); seconds with a frame over 50 ms in minutes 4 to 6: 0 (baseline 12). One hot run without a freeze is not proof. To do for the bound: do not judge progress while a thread is in the translator or a kernel call (the notes' 'What is next'), or hold only once the title has presented a frame. Next run set up: the same with `vulkan_placeholder_async = false`, plus the translator's `pin_guest_registers`, `simplification_skip_unchanged_blocks`, `a64_thunk_fpcr_compare`, `log_translation_stats`. The saves were copied to the PC first (`Desktop/HakuX/save-backup-1113`, outside the repository) in case a wrong translation writes a bad one.

- **`claude/cpu-translator` merged into `claude/integration-1113` too (2026-11-13 20:10; alone it built green as runs 84 and 89). Not built together or run.** Settings, all off: `pin_guest_registers` (with `a64_pin_verify` as its self-check), `simplification_skip_unchanged_blocks` (`simplification_skip_verify`), `a64_thunk_fpcr_compare`; notes in `boosted/notes/cpu-translator.md`. Device order: run 1 on run 87 (scheduler bound and shader changes), then this build with the translator's settings added one group at a time, `a64_pin_verify` first.

- **Merged into `claude/integration-1113`, 2026-11-13 19:25, not yet built together or run: `claude/guest-skew-bound` (built green alone as run 80) and `claude/shader-ahead` (run 83).** Both leave today's behaviour unless switched on; their notes are `boosted/notes/guest-skew-bound.md` and `boosted/notes/shader-ahead.md`, with the settings, the log lines to compare and the upstream files changed (still to be copied into `docs/ARCHITECTURE.md`). `claude/cpu-translator` (pinned guest registers) was still building as run 84 and is not merged; it goes in for a second run, on its own, because a wrong translation is the hardest fault to tell apart. First device run planned: `guest_scheduler_skew_bound_us = 2000` with `guest_scheduler_skew_cap_multiple = 100`, the placeholder model with the shader notes' steps 0 to 2, `shader_ahead` and `shader_ahead_speculate`. A correction from the shader session's reading of the code: a title's shader is first visible to the emulator in its `IM_LOAD` packet, at most about a frame before its first draw, not at a loading screen (Direct3D is linked into the title). So looking ahead buys a frame at best; the rest must come from speculation and from stand-ins.

- **Run 78 on the phone, 2026-11-13 evening. Two results and one lesson.** (1) Settings tabs: the owner was right and the adb check was wrong. Switching between Global and Xbox changes the tab row and the accessibility tree but leaves the previous tab's rows drawn (`device-logs/run78-settings/strip.png`); via Xbox 360 it redraws. The check read `uiautomator` text, never the pixels. **Check UI with screenshots, not the text tree.** Suspected cause: Global and Xbox are the same `Column` under `SaveableStateProvider`, whose nodes are reused; fix pushed (`key(shown)` around it in `SettingsTabs.kt`), not built or seen. (2) `guest_scheduler_park_yield_spinners` with the run-survives-dispatch change (`device-logs/run78-yield`, cool start at 27 C, unplugged): still about 9 parks a second, guest CPU 3 at 98 to 99%. The new counters disprove the suspicion: `dispatches during a run 0`; instead `another yielder` and `work between yields` 300 to 700 a second each and `run under 2 ms` 30,000 to 80,000 looks a second. The spinner's runs are ended by its own waits (`BlockCurrentThread` clears the run) every 1.5 to 3 ms, so few reach 2 ms: it spins in bursts between short waits. Pushed, not built: `guest_scheduler_yield_park_after_us` (default 2000) to try 200 to 500 on the phone. Frame rate as the baseline (29.1 to 29.7 after the first two minutes); the frequency cap fell more slowly (2745, 2745, 2356, 2034, 1866 MHz per 120 s against 2745, 2544, 1936), which the cooler start may explain. Late wakes 21, worst 65.8 ms; no freeze in 16,703 frames. (3) The owner has had enough of five-minute runs per switch. From here: bundle the small switches, tune by config without builds where possible, and try driving runs over adb without the owner.

- **Run 73 with the pixel stand-in (`vulkan_placeholder_pipelines = true`, `vulkan_placeholder_ps_mode = 2`) froze in the usual way after about six minutes; the stand-in covered part of the draws only (`device-logs/run73-standin-stuck`, thread dump in the log).** The freeze is the known Fable II deadlock, not the stand-in: GameThread waits on the done event `F8000118` holding the lock, worker `XThread001B` waits on that lock's event. What set it off is new: in the two seconds before, every emulator thread queued for a core at once (per second: G0 199 ms, G1 196 ms, G4 201 ms waiting; G0, G1, G2 and G4 all on core 7; compile threads idle), with the frequency cap at its floor (1670/1497 MHz). The worker then ran 64.0 ms after its signal. So nice -8 lowers the odds but the phone can still squeeze the threads onto fewer cores when hot; the scheduler must not let a host stall reorder guest threads. Design to build (all titles): bound the skew between guest CPUs, so a thread that readied another does not run on while the readied one has not started or its dispatch thread is not progressing. Stand-in numbers: 133 placeholder pipelines at 8.7 ms each on average (real: 199 at 116 ms, worst 713 ms), but 2,956 draws were still skipped, most logged `no interpreter placeholder, real pipeline not ready` for a dozen shader pairs. The owner saw the glitches slightly less pronounced at most. The phone's config is back to the baseline (all switches off, `host_perf_log` on).

- **`guest_scheduler_park_yield_spinners = true` made the yields cheap but parked almost nothing (run 73, `device-logs/run73-yield`, unplugged, cold cache).** Fiber switches fell from about 966,000 to 8,700 a second and `NtYieldExecution` round trips from 575,000 to about 600; empty yields rose to 2 to 3.5 million a second; `parked: yield spinners` was 4 or 5 a second and guest CPU 3's dispatch thread stayed at 98% of a core. Frame rate, late wakes (19, worst 35.7 ms) and the frequency cap as the baseline. Suspected cause, not proven: `NoteEmptyYield` restarted the spinner's run whenever anything else was dispatched on its CPU, which happens more often than every 2 ms. Pushed, not built or run: the run survives a short visit by another thread, and a per-second line counts why each look did not park (`yield spinner looks that did not park: ...`). If parks rise and CPU 3 falls, check frame time: a parked spinner sees its flag up to 2 ms late.

- **`guest_scheduler_park_poll_loops = true` parked nothing in Fable II (run 73, `device-logs/run73-park`, unplugged, cold cache).** `parked: poll loops 0` every second; guest CPU 3's dispatch thread still 98% of a core, frame rate and frequency cap as the baseline. The spin is not a marked poll loop: the per-second line shows about 575,000 `NtYieldExecution` calls a second, so the 3D Engine thread's wait (`sub_82B9BF90`) is a yield loop. The switch for it is `guest_scheduler_park_yield_spinners`, set for the next run, alone.

- **`host_perf_hint = true` did not lift the phone's frequency cap (run 73, `device-logs/run73-hint`, 582 s, cold cache).** The cap follows heat, not the hint: per 100 s the performance cores' limit went 2745, 2402, 1862, 1670, 1546 MHz (baseline: 2745, 2739, 2099, 1764), thermal headroom 0.41 rising to 0.57, battery 42.5 C at the end. Even cold the limit is 2745 of 3628 MHz. Frame rate no better: median 30, tenth percentile 26 (baseline 28), 21 seconds with a frame over 100 ms (16 in 423 s). Late wakes 17, worst 68.5 ms. The owner felt it slightly better; the numbers do not show it. Defect in the hint session: it covers the six dispatch threads but `GPU Commands` is reported missing (the log's `GPU missing`), to fix in `base/host_perf.cc`. GameThread's dispatch thread (G0) and the spinning 3D Engine thread (G3) each fill a core, so wasted heat is the lever: next run is `guest_scheduler_park_poll_loops = true` alone, hint off.

- **Run 73 baseline, measured 2026-11-13 (cold cache, every new switch off; `device-logs/run73-baseline`).** No freeze in 12,063 frames. Dispatch threads and `GPU Commands` confirmed at nice -8, compile threads at nice 8. Late wakes 19 (worst 37.6 ms) against 43 in 6,490 frames (worst 179.1 ms) in run 43; critical-section waits 13 against 28. Missed wakes 0. Frame rate from `host perf`: median 30 a second, tenth percentile 28, worst frame 826 ms. The owner saw no difference: glitches and stutter in the first minutes, as before (199 pipelines compiled, same as run 43). **New fact: the phone caps its cores well under their maximum while the game runs.** `scaling_max_freq` moved between 1.67 and 2.75 GHz on the performance cores (maximum 3.63) and 1.50 and 2.88 GHz on the prime cores (maximum 4.61), thermal status `none`, battery 38 C, charging. Two guest threads (CPU 0 and CPU 3) each fill a core. Next run: `host_perf_hint = true` to see whether a performance hint session lifts the cap.

- **Run 73 (combined build, `claude/integration-1113` at `5fceb59`) is on the phone; the settings tabs failed the owner's first look, fixed in the next push, not yet built.** Two things, 2026-11-13: (1) Global carried each console's rows (controls, GPU drivers, file access), so tabs read as duplicates. The owner's rule: Global is only what applies to both (games folders, theme, updates, logs), Xbox only the Xbox core's, Xbox 360 only the 360's, no row twice. Done in `SettingsScreen.kt` and `boosted/X360.kt`. (2) A black, empty window after back: reproduced over adb, two taps on the back arrow 120 ms apart pop the library as well (`nav.popBackStack()` unguarded, upstream's). Fixed with `backOnce()` in `HakuXApp.kt`. The tabs themselves switched correctly when driven over adb, slowly and quickly; the owner's "would not accept input" was not reproduced apart from that. The baseline game run of run 73 (every new switch off, `host_perf_log = true`) is still to do.

- **Why Fable II's worker is late: its host thread queues for a core.
  Measured, fix pushed, not built or run.** A second start of run 43 on a
  cold cache, profiled (`device-logs/run43-profile`: log, `perf-guest.data`
  with the six dispatch threads at 1 kHz for 200 s, `stat-all.txt`). It
  did not stall this time; the owner saw glitches, stutter and warped
  sound early on.
  - `/proc/<pid>/task/<tid>/schedstat` (on a core, waiting for a core,
    timeslices): Guest CPU 0 219 s / 11 s; CPU 3 190 s / 4 s; CPU 5 119 s
    / 9 s; CPU 4 19 s / 13 s; **CPU 1 6.3 s / 15.1 s** in 249,000 slices.
    The worker lives on guest CPU 1. Its dispatch thread sleeps most of
    the time and, each time it wakes, waits for a core longer than it
    then runs.
  - The new timing in the same run: `XThread001B` (the worker) ran 16 ms
    or more after its signal 11 times, longest 137 ms, frames 2849 to
    3165, the first gameplay scene while pipelines compiled; it waited
    up to 45 ms for section `83499138` nine times and GameThread up to
    48 ms twice. No "missed wake made good" line: the poke arrived, the
    host thread was not run. Also late: the audio thread `XThread0009`
    18 times up to 51 ms (the warped sound), the VFS threads up to
    179 ms.
  - Not first-time translation: the profile of the worker's dispatch
    thread has no translator in it (44% title code, 25% in the timed
    sleep's syscall, which is the price of the 1 ms and 2 ms looks).
  - Why: every thread in the process, the six dispatch threads, the GPU
    command thread and the four pipeline compile threads alike, was at
    nice 0 (the audio threads alone at -12). Eleven or more runnable
    threads on eight cores, and a thread that has slept gets no
    preference over ones that spin.
  - The fix: `guest_threads_above_helpers` (Kernel, default true). The
    dispatch threads and the GPU command thread at nice -8, the pipeline
    compile threads at nice 8. **To verify:** `cat /proc/<pid>/task/*/stat`
    for the nice values; the worker's "late wake" lines and CPU 1's
    schedstat wait should all but go; then long play for the stall. If
    queueing remains, the next step is one core per dispatch thread
    (affinity), as the console has.
- **Run 43 (the 2 ms gate recheck plus the timing) stalled within
  seconds of the first gameplay scene (2026-11-12 22:45), and the timing
  says the worker was NOT woken late.** Evidence in
  `device-logs/run43-stuck`. Whole run: 40,544 satisfied waits, 38,968
  within 0.25 ms, 3 over 16 ms (all an audio thread, `XThread0009`),
  longest 32 ms; no "missed wake made good" line and no backstop rescue
  at all; 150 contended critical sections, 4.75 ms each on average, 13 of
  16 ms or more, all GameThread or 3D Engine before frame 1341 (the menus
  and loading: `8349F4FC` and `4C11F140`, mostly one frame long, worth a
  look of their own). So the 18 rescues a quarter of an hour on run 39
  were real but are not this stall.
  - What the dump adds: the section's event was last set by the WORKER
    (its leave, `lr 8263DD58`) 61.012 s before the dump, and "done" by
    the worker 75 ms after that. So in the frame before the fatal one
    GameThread first waited for the worker to leave the section, took
    it, then waited 75 ms more on "done": the job was already taking
    more than two frames, and only did not need the section again by
    luck. Next frame it did.
  - When: the worker thread (`8262DDD0`) is created at frame 1523; the
    first gameplay scene starts at frame 1656 with a storm of shader
    translation and pipeline compiles on a cold cache (1, 11, 16, 13, 21
    frames in the next five seconds, 85 contended sections in one of
    them); the stall is at about frame 1700 to 1720. Every stall so far
    was at a moment when something new began (a cutscene pan, the
    trader's speech, a first sword swing, this scene).
  - Suspects now: (1) the worker running code for the first time, each
    function translated on the thread that calls it (the JIT code cache
    was at 128 MiB by frame 1401); (2) the worker's host thread losing
    its core to the four pipeline compile threads. A profile of the six
    guest CPU threads through the same start is being taken to split the
    worker's time between translating, running and not running. If (1):
    translate ahead of use on other threads, and keep the translated
    code between runs. If (2): the compile threads below the guest's.
- **Run 39 stalled the same way (2026-11-12 22:04, frame 5518), so the
  hand-off reading below was WRONG, and the game's own code now says what
  the stall is.** Evidence in `device-logs/run39-stuck`: the log, the
  title's code (`text_82000000.bin`, 16 MB from the stalled process) and
  its globals; `ppcdis.py`, `frames.py` and `xrefs.py` in the session's
  scratchpad did the disassembly (capstone, PPC big-endian).
  - What Fable II does, from the disassembly. Frame update `82275F00`
    takes a scoped lock on the global section `83499138` (`8227611C`) and,
    still holding it, calls `822BA4F0`, which (1) waits for ever on the
    global "done" event (handle at `83496AF0`) if there is one, (2) runs
    the world update `822CE280`, (3) sets the global "start" event
    (handle at `83496AEC`). The worker thread (`8262DDD0`) loops: wait
    "start", enter a second section `83499154`, run the task list
    (`83496AF8`, 13 tasks at the stall, virtual `+0x94` on each), set
    "done", leave. Its tasks take `83499138` in small getters
    (`8263B960`).
  - So the main thread JOINS the last frame's job while HOLDING a lock
    that job needs. It only works if the job, started at the end of one
    frame's locked update, has always finished before the next frame's
    locked update begins. On the console it has a whole frame for a job
    of a few milliseconds. Here it sometimes has not finished: the worker
    is found parked on `83499138`, GameThread on "done", every time
    (runs 26, 32, 37, 39). Not a lock bug: a race the console's timing
    always wins.
  - Why the job is late here is NOT known yet. Suspects, in order: (1) a
    late wake of the worker on "start": the scheduler's backstop re-poll
    is 64 ms (`kRepollBackstopMs`), two frames, and it only warns at 50
    rescues in 5 s, so one missed wake is silent and is enough; (2) slow
    hand-offs of `83499138` between the two threads (spin count 0, every
    contention is a park and a wake); (3) the worker's host thread
    descheduled under load (it stalled with the recorder, the KGSL hook,
    pipelines compiling); (4) frames shorter than the console's when the
    title catches up after a hitch.
  - **Measured on run 39 with `guest_scheduler_stats = true` (2026-11-12
    22:10, four minutes of play):** "backstop rescues" 6, one each in six
    different seconds (frames 289, 978, 2150, 2983, 3758, 5566). So wakes
    ARE missed, about one every 40 seconds, and each waited for the 64 ms
    backstop. Also in those lines: 370,000 fiber switches a second at the
    median, 1.4 million at the peak (a cost of its own: threads that
    yield in a loop), and a steady 30 frames a second.
  - **Pushed, not built or run: `kGateRecheckMs = 2`.** A parked waiter
    gated on an object or a set has its gate's epoch looked at again
    within 2 ms without a poke (a compare under the lock; nothing is
    re-polled unless the epoch moved). Each catch is logged: "missed
    wake made good by the timed look: tid ... handle ... signalled N ms
    earlier". If Fable II's worker (the thread with entry `8262DDD0`)
    shows there on its "start" handle and the stall stops, that was it.
    Why the poke is missed in the first place is still not found:
    `WakeForSignal`, the park in `BlockCurrentThread` and the CPU's
    park-and-recheck were read and look right.
  - Next, in this order. No build: `guest_scheduler_stats = true` is set
    on the phone, the log then has "backstop rescues N" each second.
    Next build: a wake-latency histogram (signal or wait start, whichever
    is later, to the waiter running) in the scheduler's counters and the
    thread dump, with each wake over 16 ms logged by thread and handle,
    and contended critical section counts and wait time per thread. Then
    fix what the numbers name. The contender-queued-first change stays:
    it closes a real gap, it was not this.
  - Run 39's full-screen waits (`vulkan_async_wait_fullscreen_draws`, cold
    cache, about 5 minutes): 37 waits, 3.0 s in all, three long ones (539,
    853, 890 ms), the rest 141 ms or less, none gave up; 184 pipelines,
    20.1 s. The owner: glitches "a bit less but still there", worst at
    the first corner towards the town square. So object pop-in, or the
    second cause, is what still offends: the stand-in is the answer, the
    heuristic only removed part.
- **The guest deadlock came back on run 37 (2026-11-12 20:06, 34 minutes
  in, a different place from before) and its cause is now read: a
  critical section's hand-off. Fix pushed, not built or run.** Evidence in
  `device-logs/run37b-stuck` (the log with two thread dumps, the section's
  page and its event object read from the stalled process). So the KGSL
  hook being off did not cure it, and the owner identity was never wrong.
  - The state, identical to run 32: section `83499138` owned by
    GameThread (`owning_thread 30029020`, `recursion_count 1`,
    `lock_count 1`, which is host-endian: one waiter). The worker
    `XThread001D` is the one queued waiter on the section's event
    `F8000240`. That event was last set by GameThread itself (`lr
    822A8778`, its leave) and is unsignalled, yet the worker never got it.
    GameThread waits on `F80001E4`, the worker's "done" event, last set
    by the worker in the same millisecond. Frames still present.
  - The reading: the worker incremented `lock_count` (so GameThread's
    leave set the event) but was not in the event's waiter queue yet,
    because `RtlEnterCriticalSection` only queued it inside
    `XObject::Wait`, after the kernel APC pass and the object lookup.
    GameThread left and re-entered in that gap, found the queue empty and
    its own wait consumed the set meant for the worker. The console's
    kernel hands a set to the parked waiter; here the gap is host code a
    busy phone can deschedule (it showed with the recorder, the KGSL hook
    and now with four threads compiling pipelines). Not proven by a trace:
    it is the only order found that leaves this state.
  - The fix (`xboxkrnl_rtl.cc`): a free section is taken by
    compare-and-swap; a contender is put in the event's waiter queue
    BEFORE it increments `lock_count`, so `CooperativeMayAcquire` refuses
    a returning owner. The identity comparison from run 33 is removed
    (never fired; it cost a thread-local read on the hottest exports).
    **To verify:** long play with the phone loaded (a cold shader cache
    is a good load); the same stall would say the reading is wrong.
- **Run 37 on a cold shader cache (`42f03a8`, 2026-11-12 19:25): the
  attract video is fixed, the first-run glitches are not, and the reason
  is the driver's compile time.** Evidence in `device-logs/run37/xe.log`.
  - The video: no green bar or flicker on the first play after boot (the
    owner's eyes). The physical-commit invalidation in `memory.cc` did it.
  - The glitches are still there, in the same places. `skipping the draw`,
    `Draw skipped` and `do not match` are all 0, so
    `async_shader_translate_on_draw` closed that path. What is left logs
    nothing: **the app ships `vulkan_async_skip_draws = true`**
    (`SettingsSchema.kt`, `default_config.toml`; the cvar's own default is
    false, and the bullet below wrongly assumed false). With it,
    `VulkanPipelineCache::EndSubmission` does not wait, and a deferred bind
    that is still null when the command buffer replays drops its draw.
    Not proven on device yet: the next run sets it false on a cold cache,
    the glitches should turn into waits.
  - **How long a pipeline takes on Turnip v39 (Adreno 840)**, from
    `shader_profiling = true`: 198 pipelines in the first ten minutes,
    24.8 s in all, median 56 ms, p90 408 ms, max 754 ms, 75 over 100 ms.
    Alone in their frame (no other compile running): median 194 ms. It is
    CPU work, not starvation: the four `Vulkan Pipelines` threads had
    22.3 s of CPU against 8.6 s waiting to run. So a new material is
    missing for 2 to 20 frames (skip on), or the frame stalls that long
    (skip off). Neither is acceptable.
  - **It follows the size of the SPIR-V the translator emits.** Quartiles
    of VS+PS bytes against the median compile: 8-30 KB 5 ms, 30-76 KB
    39 ms, 78-152 KB 100 ms, 152-353 KB 371 ms. One shader is 282 KB of
    SPIR-V, the median 39 KB, for guest shaders of a few hundred
    instructions at most. The translation itself is cheap (174 shaders,
    562 ms in all, median 1.6 ms). No optimiser runs on the output
    (SPIRV-Tools is in `third_party`, not hooked up).
  - **So the lever for every title is the shader translator's output**,
    in this order: (1) profile the compile threads on a cold run to see
    which driver passes the time goes to (`simpleperf --app -t <tids>
    --call-graph fp` works, tested); (2) make the SPIR-V small: emit only
    what a shader uses (texture fetch variants, swizzle and write-mask
    code, the pixel shader's tail), or run SPIRV-Tools' dead-code and
    CFG passes on the translation thread, whichever measures better;
    (3) for what still costs more than a frame, a stand-in that draws
    at once (an interpreter shader, as Dolphin and RPCS3 have) and
    compiling a title's stored list at boot, including a list brought
    from another install (`shareable/*.xsh` and `.xpso` are GPU
    independent). Totals so far for Fable II's first 90 minutes: 190
    shaders, 222 pipelines; all 189 stored shaders translate in 122 ms
    at a warm boot.
  - **Second cold run, `vulkan_async_skip_draws = false`**
    (`device-logs/run37b`: log, `perf.data`, `shader-dump/`). 194
    pipelines, 29.5 s, median 74 ms, max 976 ms; 56 frames waited, 35 of
    them over 100 ms, 26 over 250 ms. What the owner saw is not recorded
    yet: ask (glitches gone and hitches instead would prove the cause).
    The compile threads' profile is 84% inside `libvulkan_freedreno.so`
    and 16% in the allocator; the bundled driver has no symbols, so the
    passes cannot be named from the phone.
  - **What the SPIR-V is made of** (169 dumped modules, 9.6 MB; set
    `dump_shaders` to a folder under `compose/` to repeat). By words:
    AccessChain 9.7%, ExtInst 9.7%, Load 7.7%, Decorate 7.0% (a
    NoContraction on each arithmetic result), VectorShuffle 6.7%, Select
    6.5%, names 4.8%. Guest registers live in memory, so every operand is
    an AccessChain and a Load and the driver has to rebuild SSA. The
    largest pixel shader (44 `tfetch`, 636 lines of ucode) has 88 sample
    instructions, 60 switches and 813 selects: each texture fetch samples
    twice and switches on state at run time
    (`spirv_shader_translator_fetch.cc` spends 1,860 lines on one fetch).
    The largest vertex shader has no fetch at all and is still 281 KB
    for 822 lines: about 340 words an instruction.
  - **A stand-in already exists for vertex shaders and is unused here.**
    `vulkan_placeholder_pipelines` (off on the phone and by default)
    selects upstream's hot-swap model: a placeholder pipeline is made at
    once from the ucode interpreter vertex shader
    (`shaders/ucode_interpreter.vs.glsl`, `async_shader_vs_interpreter`)
    and a no-op pixel shader, and swapped for the real one when it is
    ready. The fork's author preferred dropping draws to that
    placeholder's artefacts. A pixel-shader stand-in is the missing half.
  - **Plan agreed in outline with the owner's standing instruction
    (every title, no hitch and no glitch on a first run):** (a) soon: do
    not treat every draw alike while its pipeline compiles: wait for
    full-screen passes (their absence is the whole-screen flash), let
    object draws pop in, and give the compile threads priority over the
    guest's spinning threads (they waited 28% of the time); keep a
    title's stored shader list across reinstalls; (b) then: a stand-in
    pixel shader so the placeholder model draws something sensible at
    once, first a cheap one (first bound texture by the first
    interpolator), then an interpreter like the vertex one; (c) in
    parallel: slim the translator's output, measured by the same
    `shader_profiling` numbers.
  - The warm cache from before this run is kept in
    `device-logs/warm-shader-cache` on the desktop.
- **The dropped draws at `UpdateBindings`: fixed in run 37 (0 logged on a
  cold cache), see above for what remains.** With placeholder pipelines off (the default, the "deferred-bind"
  model) the draw thread does not translate shaders: the background thread
  does. A draw whose pixel shader is not translated yet has no pixel
  bindings, so `GetGuestGraphicsPipelineLayout` cannot complete the layout
  (`counts_complete` false), `RefreshPipelineLayoutIfStale` leaves the
  slot's minimal layout, and `UpdateBindings` refuses the draw because the
  vertex stage wants textures the layout has no room for. That is the
  logged state exactly: `layout stale flag true, pipeline handle null,
  translated true`, `PS 0t/0s`. So `vulkan_async_skip_draws = false` ("no
  draw is ever lost") only held once both shaders were translated. New
  setting `async_shader_translate_on_draw` (GPU, default true): such a
  draw's shaders are translated on the draw thread, the draw is recorded
  and the submission waits for the pipeline as designed. Cost: the SPIR-V
  translation once per new shader on the draw thread. **Check on a cold
  cache** (delete `compose/cache/shaders` and the pipeline cache over adb):
  `skipping the draw` should stay at 0, and say how the hitching feels.
- **For the owner, standing instruction (2026-11-12):** changes should
  raise every game, not polish one. Fable II is the test title. Look for
  the architectural step the way hakuX's own was (QEMU replaced by a FEX
  based translator and a native kernel): weigh the JIT, the guest
  scheduler and the memory model as candidates for a rewrite whenever the
  profiles point at them, and say so when one is found.

- **The merged build on the phone (run 35, `daee679`, 2026-11-12 16:21).**
  The owner's first look at the UI work: the library "looks right" (Fable
  II in hakuX's list), the in-game menu's five options, Settings with the
  frame rate counter appearing at once, and Edit controls all work. The
  in-game settings write to the title's config without losing the bundled
  defaults (`mount_cache`, `vulkan_depth_unorm24` still there).
  - **UI to refine (the owner's notes, for one pass after stability):**
    hakuX's settings should be tabbed Global / Xbox / Xbox 360 rather than
    an Xbox 360 section of links; the frame rate counter's left edge is
    cut off at the top left of this phone (rounded corner or cutout: it
    needs the display's safe inset); the look overall is to move towards
    the Xbox-inspired, Cocoon-launcher polish noted below.
  - **The attract video: cause found in a capture, fix pushed, not built
    or run** (`device-logs/attract/sheet_video.jpg`). Every other frame of
    the video is right; the one between has a green cast, a green line at
    about 72% of the height and a solid green block below it, and the
    owner's stills show the Lionhead logo ghosted over it. That is a YUV
    frame whose chroma is partly stale and partly empty. `xe.log` has, at
    frame 476 while the logo video played, `Vulkan shared memory: skipped
    upload of 68 decommitted page(s)` twice, at `1F32E000` and `1F372000`
    (two adjacent 272 KB buffers). The shared memory marks such pages
    valid without copying, and nothing invalidated them again when the
    guest allocated the same physical pages for the next video's buffers:
    no watch, so its writes were never seen. `PhysicalHeap::Alloc`,
    `AllocFixed` and `AllocRange` now invalidate what they commit
    (`memory.cc`). If the video is still wrong on the next build, check
    whether its buffers are at those addresses at all.
    The owner adds: the video is clean the second time it plays in the
    same boot. That fits: the pages are left wrongly valid only when a
    draw touches them in the moment they are freed (the log has the skip
    exactly twice a boot, at the first hand-over between videos); at the
    end of the first play Release invalidates them and nothing re-marks
    them.
  - **Next, agreed with the owner (stability before performance):**
    1. Run 36 (the video fix) on the phone: the first play of the attract
       video after a boot, and the scene-cut flash, which may be the same
       stale-page fault.
    2. Draws dropped while their pipeline compiles: stop dropping them,
       then compile the stored pipeline list ahead at start. Test on a
       cold cache by deleting `compose/cache/shaders` over adb, not by
       reinstalling.
    3. Performance: the game thread's thunk, TLS resolver and scheduler
       costs; then the JIT's hot functions.
    4. The UI pass (tabs Global / Xbox / Xbox 360, the counter's inset,
       the look), in a cloud session on a branch cut from this one.
  - **The 60 FPS patch off, same build: 27 minutes, frame 31,330, no
    stall** (2026-11-12 16:35 to 17:02). No identity mismatch, skipped
    draw, host-side crash or fiber warning, and a steady 30.1 frames a
    second where runs 26 and 32 gave 21 to 27. So the patch was not what
    kept the deadlock away. What remains different from the runs that
    stalled: the caller's identity from the control region (which logged
    nothing) and the KGSL hook off. The hook is now the suspect for the
    stall as well as the ANRs: at priority 7 the emulator's GPU work and
    the compositor's shared a ringbuffer, and every stalled run had it on.
    One run with `kgsl_context_priority = 7` and nothing else changed
    would settle it; not asked of the owner yet.

- **`claude/xbox-ui` is merged in (2026-11-12).** The next APK from this
  branch has both: the core as tested on run 33 (the hook off by default)
  and the UI work, which has built but never run. What to look at on the
  phone is in "The UI work" below. If the merged build's UI gets in the way
  of testing the core, run 34's APK (`130291b`, the last build without the
  UI) installs over it. The UI branch is finished with unless the cloud
  session is given more to do; further UI work goes on this branch or a new
  one cut from it.

- **Longest clean run so far: 48 minutes, frame 36,890 (run 33, the 60 FPS
  patch on, `kgsl_context_priority = 0`, a warm shader cache; 2026-11-12
  14:30 to 15:18).** No not-responding report, no guest stall, no skipped
  draw, no `thread identity mismatch` line, no host-side crash. 28 to 30
  frames a second in this later area (34 to 43 in the opening scenes). The
  owner: playable, graphical faults "very minimal" this time, performance
  uneven, touch input laggy at this frame rate.
  - The hook is now off by default in the code (see the log's newest line
    for the build).
  - **What stopped the guest deadlock is not known.** Three things changed
    at once against the runs that stalled: the caller's identity from the
    control region (run 33), the hook off, the 60 FPS patch. The identity
    change logged no mismatch at all, so on its own evidence it changed
    nothing. Take them apart one at a time when the stall has to be
    understood rather than avoided: first the same build with the patch
    off.
  - **No skipped draws with a warm cache** (414 to 1,601 on cold ones):
    the dropped draws and much of the flicker belong to shaders compiling
    during play. Fixing the draw that arrives before its pipeline, and
    compiling ahead, is the stability item for a first run.
  - **Order agreed with the owner:** stability first, then performance.

- **Run 33 with the 60 FPS patch: the app's own UI thread starves and
  Android reports it not responding (2026-11-12 13:57;
  `device-logs/run33`).** Not the guest deadlock, and no `thread identity
  mismatch` line in 3,870 frames. The app's main thread sat in
  `HardwareRenderer.nSyncAndDrawFrame` for 12.3 s (`Davey!`, `Skipped 1410
  frames`): it waits for the app's render thread, which draws the touch
  overlay on the same GPU the emulator is flooding. The touch controls are
  that overlay, so input stops, and the 5 s input timeout raises the ANR.
  The emulator's Turnip contexts are at KGSL priority 7 (this fork's hook,
  `kgsl_context_priority`, the compositor's ringbuffer) and with the title
  uncapped they never leave the GPU idle. The table at the top of this
  file already names the suspect ("GPU hangs with the compositor active").
  - **Being tried:** `kgsl_context_priority = 0` in the phone's config
    (the hook off). If the ANRs stop, 7 is wrong as a default once a title
    is uncapped: make it yield to the app's own UI (a lower priority, or a
    host frame limiter that leaves the GPU a gap each refresh).
  - The earlier "System isn't responding" on run 32 was the same flood
    with the recorder and a memory shortage on top.


- **The 60 FPS patch, measured (run 32, 2026-11-12 13:36).** With Canary's
  "60 FPS" patch on, the same early scenes run at 34, 42 and 43 frames a
  second (emulator frame counter over 10 s windows) against 21 to 27
  without it. So the title was waiting on its presentation interval, not
  out of CPU: at 30 it just misses 33 ms and falls to every third refresh.
  Uncapped, the profile changes: `GameThread`'s host thread is the busiest
  (24% of samples, about a core), the 3D Engine thread spins in one small
  guest function waiting for it (`sub_82B9BF90`, 10% of all CPU: a poll
  loop, `lr=82B9BF98` in earlier dumps), the GPU command thread 18%,
  Turnip 8%, and pipeline compilation threads 5% (stutter while new
  shaders compile). Guest code 60%, `libe.so` 17%, libc 11%. For 60: the
  game thread needs about a third more throughput, and its share of
  thunk, TLS resolver and scheduler calls is where to take it first.
  Whether the game plays at the right speed with the patch is the
  owner's to say.


- **The stall, read out of the stalled process (run 32, 2026-11-12 12:34;
  `device-logs/watch/20261112-123444`).** The new dump: the worker
  `XThread001B` is parked in `RtlEnterCriticalSection` (guest `lr=822006CC`,
  called from `8263B988 82EA9C78 82EAB0A8 8262D96C 8262DED0 8262DE18`) on
  the section's event `F800023C`, auto-reset, not signalled, the worker
  first in its queue, last set by GameThread's `RtlLeaveCriticalSection`
  (`lr=82195B10`) 112 s earlier. GameThread waits for the worker's "job
  done" event (`F8000234`, last set by the worker 111.9 s earlier; called
  from `822BA584 8229E400 8227613C 821D478C 82176298 821C9088 82277134
  822F48CC`). Then, with `run-as` and `/proc/<pid>/mem` on the frozen
  process (guest memory is the `xenia_memory` mapping at `0x800000000`):
  the section is at guest `83499138`, `lock_count` 1 (held, one waiter),
  `recursion_count` 1, `owning_thread` `30029020`, and that KTHREAD's
  thread id is 7: **GameThread**. So by the section's own record
  GameThread holds it while it waits for the worker, and the worker waits
  for the section.
  - **Reading of it (not proven): the owner field is wrong.** If the
    worker took the section while the emulator took it for GameThread,
    its next (nested) enter does not see itself as the owner and waits for
    itself. The owner came from `XThread::GetCurrentThread()`, a host
    thread-local; the fiber's own identity is in its control region
    (`r13`, `prcb_data.current_thread`).
  - **Change pushed to test it** (see the log's newest line for the
    build): the three critical section exports take the caller from the
    control region, and log `thread identity mismatch on critical section`
    (64 times at most) when the thread-local disagrees. If the stall is
    gone and the line appears, find who leaves the thread-local stale (a
    fiber resumed outside `GuestScheduler::SwitchTo`?) since every other
    `GetCurrentThread()` caller is exposed too. If the line never appears
    and it still stalls, the game really does hold the section across the
    wait and the question becomes why the worker needs it here and not on
    a console (the worker's wake latency under the cooperative scheduler).
- **The flash at scene cuts** (`device-logs/watch/full-1113/flick_a.jpg`):
  about five frames where the game's picture is sheared into horizontal
  bands with a green strip at the bottom, the touch overlay intact over
  it, then one half-wrong frame. At the cut from the intro flight to the
  first ground scene, every run. Looks like the front buffer shown with
  the previous one's layout (size, pitch or tiling) for a few frames after
  the title changes it: look at the swap path's front buffer texture.
- **Run 32 measured:** 21 frames a second ten minutes in. The busiest host
  thread (`Guest CPU 3`) is not doing a frame's work: 12.7% of it is
  `NtYieldExecution` (export 257) and 20% the guest/host thunk
  (`a64_host_code`), 9% `tlsdesc_resolver_dynamic`: a fiber spinning on
  the title's lock routine while it waits. 21 is also what a title locked
  to vertical sync gives when a frame just misses 33 ms (60/3). The
  bundled "60 FPS" patch (`be8 0x82B9C8EB = 1`, the presentation interval)
  is the cheap experiment that tells waiting from working: try it once the
  stall is out of the way.


- **The stall is a guest deadlock, caught in the act (fifth run, run 26,
  2026-11-12; `device-logs/watch/20261112-104003` on the desktop).** Four
  thread dumps on request, frames 2,384 to 3,169, all the same:
  `GameThread` blocked in `WaitForMultipleObjects` (`lr=822D75AC`,
  wait-all on one handle, `F80001DC`, epoch 14, no deadline), and
  `XThread001B` (created by GameThread at frame 1,283, entry `8262DDD0`)
  blocked on an event (`F8000240`, epoch 40) at `lr=822006CC`, which is
  inside the title's own lock routine `sub_82200688` (the one run 24's
  spinning thread was in: `RtlEnterCriticalSection`/`Leave` and a yield).
  Neither epoch moves, so neither object is ever signalled again; the
  64 ms backstop re-polls both and finds nothing. Everything else runs:
  27 frames a second of a still camera. Run 13's last dump shows the same
  pair in the same shape. So it is one intermittent fault, anywhere in the
  game: the worker waits for a lock that is never handed over, or a wake
  that is never sent. Read and found sound: the gate and its backstop
  (`RereadyBlocked`), `lwarx`/`stwcx.` (one CASAL against the captured
  value), `GetNativeObject` (under the global lock). Not found.
  - **Next on this:** in the dump, for each blocked thread, the waited
    object's type and whether it is signalled now, and the guest call
    chain (walk the PPC back chain from `r1`): that names the lock and its
    holder. `RtlEnterCriticalSection` is the first place to look
    (`xboxkrnl_rtl.cc`: it spins on the host without yielding, then waits
    on the section's own event).
  - **`guest_scheduler = false` cannot be tried from the config as it
    stands.** `kernel_flags.cc` has `UPDATE_from_bool(guest_scheduler,
    2026, 8, 1, 13, false)`: a config whose `defaults_date` is older
    (the phone's is `2026072714`) has `false` turned back into `true` at
    load. The "scheduler off" run of 2026-11-12 was therefore a normal
    run, and its getting past the intro was chance. To test it for real,
    set `defaults_date = 2026080114` in `[Config]` as well.
- **Run 26 measured:** 26.6 and 22.4 frames a second in the intro (the
  emulator's frame counter between two dumps; SurfaceFlinger's `--latency`
  returns no rows on this phone, so no percentiles yet). Profile:
  `getpagesize` and `clock_getres` are gone from it. The largest single
  cost outside guest code is now `tlsdesc_resolver_dynamic`, 3.6% of all
  CPU time (it rose with the never-inlined readers): the per-thread state
  wants one cheap home, the PPC context the shims already receive being
  the obvious one. Guest code 49%, `libe.so` 20%, libc 15%, Turnip 3.4%.


- **Fourth device run (23:00, run 24: the optimised core with the
  per-thread reader fix, Turnip).** Loads and plays: the `XObject::Wait`
  crash is gone. Then the scene at the trader (Murgo) never moved on: the
  picture stays live (20 to 36 frames a second, 4,500 draws a frame), no
  watchdog report, no host crash; holding LT (the prompt on screen) through
  adb changed nothing. Run 18 passed this scene, run 13 froze a little later
  with every game thread waiting. Not explained: the log has nothing,
  because the report of thread states only comes when no frame is presented.
  **Now it can be asked for:** `adb shell touch
  /sdcard/Android/data/<package>/files/compose/dump_threads` and within a
  second `xe.log` has every guest thread, what it runs or waits on. Do this
  first at the next stall, twice a few seconds apart.
- **Where the time goes (simpleperf, 12 s at that scene; kept on the
  desktop, `device-logs/run4/prof_*.txt`). The game is CPU-bound, not
  GPU-bound:**
  - JIT'd guest code 52%, `libe.so` 24%, libc 15%, Turnip 4.7%, the dynamic
    linker 2.7%.
  - By thread: one game thread 38% (a full core), the game's audio thread
    28% (all of it guest code: the title mixes its audio itself, hottest
    function `sub_82C62548` at 8% of everything), the GPU command thread
    22% (half a core), the rest small.
  - The busy game thread is a polling loop: `NtYieldExecution` (export 257)
    between `RtlEnterCriticalSection`/`Leave`. A fifth of its time is the
    yield itself: `YieldCurrentThread`, three `std::mutex` round trips, the
    fiber switch, `clock_gettime`, and until now `getpagesize` (3.8% of the
    thread) and `clock_getres` on every pass (both cached now).
  - `tlsdesc_resolver_dynamic` is 6.8% of that thread: every `thread_local`
    read in `libe.so` goes through the linker's slow resolver (a dlopen'ed
    library). Worth fixing for every title: one TLS block or a register
    for the scheduler's per-thread state. Not done.
  - `PpcVrsqrtefpLane` (a VMX instruction done in a C helper) shows on a
    third guest thread.
  - **So for 60 fps the lever is guest CPU cost (the JIT, the scheduler's
    yield path, the audio thread), not tiled rendering.** Frame time is
    not measured exactly yet: the frame counter gave 600 frames in 16.5 s
    and in 28.8 s at this scene.
- **Skipped draws, now named** (run 24's new log line): vertex shaders
  `C30A97D946FA2BE4` and `FB68A7F2301210E1`, host vertex shader type 6,
  six textures and three samplers against a slot layout of none; `layout
  stale flag true, pipeline handle null, translated true`, async shader
  compilation on. The draw arrives while the slot's pipeline is still being
  made (handle null) and the layout was never refreshed: wait for, or
  refresh, the layout before the bind instead of dropping the draw.

- **STOP: run 22's APK cannot load Fable II past character selection.**
  Second device run (2026-11-11 22:18, run 22, commit `60a088e`, the
  bundled Turnip in use: `driverID: MesaTurnip`, Mesa 27.0.0-devel). At
  frame 556 `xe.log` says `Host-side crash on fiber thread (handle
  0xF80000F4, guest tid 0x1A) ... guest lr 0x822D74D8. Halting fiber`. The
  thread is the one that opens `\dataudio`; with it halted the load
  screen runs for ever (tooltips cycle, 248,000 draws every 600 frames,
  nothing else). The host PC is in `libe.so` at offset `0x153BA84`:
  `xe::kernel::XObject::Wait(uint, uint, uint, ulong*)` + `0x75C` (from the
  APK's own symbol table and the process's maps). Run 13 (the core built
  Debug, -O2) passed this point with the same ISO.
  - **Cause found by disassembling run 22's `libe.so`, fix pushed (see the
    log's newest line for whether it is built).** `XObject::Wait` reads
    the thread's TLS base once on entry (`mrs x28, tpidr_el0` at
    `+0x1C`), calls `GuestScheduler::BlockCurrentThread`, then reads the
    current `XThread` through that same base (`ldr x29, [x28, x22]` at
    `+0x758`) and dereferences it. Guest threads are fibers the scheduler
    moves between host threads: after the switch the fiber was on another
    host thread, the base was the previous one's, the pointer there was
    null. ThinLTO inlined `XThread::GetCurrentThread` into the wait loop;
    the Debug build called it, so it worked. The optimised build stays:
    the readers of per-thread variables that fiber code uses are now
    `XE_NOINLINE` (`XThread::GetCurrentThread`, `GetCurrentFiberThread`,
    `IsInThread`, `cpu::Thread`'s, `ThreadState::Get`, `Fiber::
    GetCurrentFiber`, `current_thread_id`, the host `Thread::
    GetCurrentThread`, and the scheduler's CPU index through
    `CurrentCpu()`). **The same fault can be anywhere a `thread_local` is
    read directly on both sides of a fiber switch**: a new `Host-side crash
    on fiber thread` line is the sign, and the offset in it plus the APK's
    symbol table names the function (`device-logs` method above).
  - Run 18's APK (Turnip, the core as before) is on the phone meanwhile.
  - Good news in the same log: on Turnip none of the 2,253 skipped draws
    (`UpdateBindings`) appeared in 4,200 frames, and the KGSL priority hook
    is active.
  - The 4x target the MSAA patch leaves is one 640x1024 colour and depth
    pair: 18,600 of about 248,000 draws per 600 frames go to it.
  - The phone's pages are 4 KiB (`getconf PAGE_SIZE`): the 16 KiB fix-up
    does not apply to it.

- **Branch:** `claude/xbox360-emulator-architecture-eac8l7`. All work is on
  it. `master` is still upstream hakuX 1.2.0; nothing has been merged to it
  and there is no pull request.
- **First device run done** (2026-11-11, run 13's APK, Fable II GOTY, a
  Snapdragon 8 Elite Gen 5 phone: SM8850, Adreno 840, 16 GB, Android 17).
  The app, the 360 library and the game start; the game reached play, drew
  with flicker and glitches, then froze. What the logs say is under
  "First device run" below.
- **The bundled Turnip driver is the change waiting to be tried.** That run
  was on Qualcomm's stock driver: no Turnip package had been installed, so
  none of the Turnip-side work was in effect. The app now ships StevenMXZ's
  Turnip (v39) and uses it for the 360 core by default. Built on Actions:
  run 18, commit `8a8618a`
  (https://github.com/ctyldsley/hakuX-Boosted/actions/runs/43050816108),
  the APK is its artifact `hakuX-Boosted-debug-apk`, now signed with one
  fixed debug key so later builds install over it. Not run on a device yet.
- **The APK to install: run 22, commit `60a088e`**
  (https://github.com/ctyldsley/hakuX-Boosted/actions/runs/43099465293),
  artifact `hakuX-Boosted-debug-apk`. It holds everything below and
  installs over run 18's (same debug key). Its check that the 360 core is
  compiled -O3 with ThinLTO passed. Not run on a device.
- **Changed since run 18 (review pass; none run on a device).** Runs 19 to
  21 gave no APK: GitHub Actions trouble that evening (an upload that
  failed, runs queued without runners), not the build.
  The changes:
  - The 360 core is compiled in xenia's Release configuration (-O3,
    ThinLTO) in the debug APK too. Until now Gradle's debug variant built
    it as Debug: -O2, no link-time optimization. Every APK tested so far had
    the slower core. The Actions step "How the 360 core was compiled"
    prints the flags.
  - On hosts with pages over 4 KB the JIT's address fix-up for 0xE0000000+
    no longer branches (`a64_seq_util.h`). Check the phone:
    `adb shell getconf PAGE_SIZE`. If it says 16384, every guest load and
    store with a computed address carries that fix-up (four instructions),
    and the E0 view's 4 KB offset is worth a proper look (ROADMAP phase 4).
  - The game's surface asks for a 60 Hz (or 50) display mode
    (`EmulatorHostActivity.hintFrameRate`), for even pacing on 120, 144 and
    165 Hz panels.
  - Diagnostics only: `Pipeline layout behind its shaders` in `xe.log`
    names, once per vertex shader, the pipeline slot behind the skipped
    draws (stale flag, handle, modification, host vertex shader type); the
    MSAA line now says color or depth and the target's size.
- **The skipped draws were read for, not found.** Ruled out by reading:
  the layout key, the bindings publish (guarded, first translation only),
  the claim wait, the bind's reread of the slot's layout. Still open:
  the slot keeping a minimal layout with its stale flag clear. The new log
  line's flags decide between the storage-load path
  (`InitializeShaderStorage`, which never sets the flag) and the live one.
- **The "Disable MSAA" patch applied on run 13, and the title still made 4x
  targets.** Answered from that run's `xe.log` (kept on the desktop):
  module hash `4145F96D2DEE2AB5` (the GOTY file's), `Patcher: Applying
  patch for: Fable II(4D5307F1) - Disable MSAA` and the streaming fix, both
  sessions; all five patch files were seeded with the patch enabled. Then,
  at frame 1, `This title creates multisampled render targets (4x MSAA)`.
  So Canary's patch does not cover every target the game makes (or one made
  before the patched code runs). The patch is one byte (0x8238DF3F = 1, in
  the function that also holds the 1120 of the resolution patch). Two log
  lines on the next run settle it: the creation line's new detail (color or
  depth, size), and `Draws in frames A-B: N, of them M into multisampled
  targets` every 600 frames (first 40 windows). M at 0 once in play means
  the 4x targets are boot or loading screens only and tiled mode can be
  tried; M above 0 means the scene is still multisampled and tiled mode
  is not safe for the title.
- **Third device run (22:25, run 18's APK: Turnip, the core built Debug).**
  Fable II loads into play: no host-side crash, which confirms the Release
  configuration as what exposed the `XObject::Wait` fault. The skipped
  draws are back on Turnip (390 by frame 2,475, the same `VS 6t/3s` against
  an empty layout, `PM4_DRAW_INDX(1, 18, 2)`), so they are the emulator's,
  not the driver's. Slow: about 2,500 frames in 10 minutes including the
  loads. **The frame 9210 stall did not happen on Turnip:** the owner
  played on to frame 11,388 (18 minutes) and was still progressing; the XMA
  thread's warning pair appeared once (frame 3,162) and cleared; 392 draws
  skipped in all. The owner's eyes: playable, some stutter, an occasional
  texture glitch.
- **The UI work is on its own branch, `claude/xbox-ui`,** in a cloud
  session started from the desktop. It merges this branch in before each
  push; this branch takes it back once a build has been checked on the
  phone. Core work stays here.
- **The look the owner wants for the UI** (told to the desktop session; pass
  it to the UI branch): Xbox-inspired without any branded assets, and as
  polished as the open-source Cocoon launcher feels.
- **Wanted by the owner after the game runs smoothly: Fable II at 60 fps.**
  Canary's "60 FPS" patch is in the bundled catalog (off). It needs the
  frame time first: measure on the optimised core before turning it on.
- **Next for the owner's phone:** the APK of the first green run at or
  after `2c2c6ec` (the never-inlined per-thread readers on the optimised
  core). It is signed with the fork's key and installs over run 18.

## Watching a test run (`boosted/tools/device-watch.py`)

Written after the fourth run; **not yet run against the phone** (it was
unplugged). `start` records the phone's screen in rolling 60 s pieces;
`grab [secs]` takes the last seconds as still frames (ffmpeg), a
screenshot, `xe.log` with a summary, a thread dump on request, and frame
pacing from SurfaceFlinger (average, median, 95th and 99th percentile frame
time: the stutter the owner feels, as numbers); `fps` and `dump` do the last
two alone. The owner says "now" when a glitch shows, the session runs
`grab` and reads the frames. Check the first use: the layer name
`pacing()` picks, and that a piece closed by `pkill -2` plays.

## The performance work: what the owner wants and what the profile says

The owner's aim: the emulator's own overhead cut down so far that a
Snapdragon 8 Gen 2 reaches 60 fps in games and lesser chips hold a game's
native 30, for every title, with Fable II only the test. Nothing here is a
promise: each step is measured on the phone (`device-watch.py fps`,
simpleperf as in run 4) and kept only if the number moves.

Order, by what the run 4 profile showed (CPU-bound: guest code 52%, the
emulator 24%, libc 15%, the driver under 5%):

0. **How to take the thread-local cost out (worked out 2026-11-12, not
   written).** `libe.so` is dlopen'ed, so each `thread_local` read is a
   call to the linker's `tlsdesc_resolver_dynamic` (3 to 9% of the busy
   threads), and bionic refuses the initial-exec model in a dlopen'ed
   library. Bionic keeps one thread-pointer slot free for applications from
   API 29: `TLS_SLOT_APP`, slot 2, at `tpidr_el0 + 16` on arm64 (bionic's
   `tls_defines.h`; the app's minimum is 29). Plan: one small
   `HostThreadState` per host thread (current XThread, cpu::Thread,
   ThreadState, fiber, scheduler CPU, logging thread id), its pointer in
   that slot, read through an always-inline accessor whose `mrs` is a
   volatile inline asm so that it is re-read after a fiber switch (the
   hoisting that made run 22 crash cannot happen again). Then the
   XE_NOINLINE readers of 9e2d69d and f7ee729 become two instructions.
   Keep the plain `thread_local` path for other platforms.
1. **The scheduler's yield and wait path** (a fifth of the busiest game
   thread). Done so far: `page_size()` and the clock resolution cached.
   Next: the `thread_local` reads through `tlsdesc_resolver_dynamic` (6.8%
   of that thread: `libe.so` is dlopen'ed, so every read is a call into the
   linker; keep the scheduler's per-thread state behind one pointer, or in
   the PPC context the JIT already holds in a register); `std::mutex`
   three times per yield (`lock_` is one lock for all six CPUs); a yield
   that finds nothing else ready should return without the two fiber
   switches.
2. **Draws dropped while their pipeline compiles** (`Pipeline layout
   behind its shaders`: stale layout flag, null handle, async compilation):
   refresh the layout or wait instead of failing the draw. Missing
   geometry and flicker in any title that compiles shaders during play.
3. **The JIT.** Take the hottest guest functions from a profile
   (`perf-<pid>.map` names them: `sub_82C62548` is 8% of everything, the
   title's own audio mixer) and read what the A64 backend emitted for
   them: loads and stores through `ComputeMemoryAddress`, VMX operations
   that leave for C helpers (`PpcVrsqrtefpLane` showed), flag and
   condition register traffic. This is where a title-independent gain of
   the size the owner wants would have to come from; measure before
   believing any of it.
4. **eDRAM and resolves.** Not the limit in this scene (the GPU thread is
   half a core, Turnip 5%), so after the above; it becomes the limit when
   the CPU side stops being one. Tiled rendering needs the remaining 4x
   target (640x1024, colour and depth) gone first.
5. **The 60 fps patch** for Fable II (bundled, off) only once the frame
   time at 30 has headroom.

The stall at the trader (frames presented, script waiting, music only, no
speech starting) is separate: next occurrence, `device-watch.py dump`.

## The UI work (branch `claude/xbox-ui`): built, not run on a device

The owner's words: the Xbox 360 being a separate section with separate
ROMs is wrong; one "Xbox" emulator for both consoles, polished, with
on-screen controls and in-emulation settings (graphics, emulation,
controls). All three steps below are written and built on Actions.
**None of it has been seen running**: a cloud session cannot run the app.
Every "should" below is what the code is meant to do, to be checked on the
phone.

- **The APK to install: run 29, commit `351ccc9`**
  (https://github.com/ctyldsley/hakuX-Boosted/actions/runs/43121829736), artifact `hakuX-Boosted-debug-apk`.
  Same debug key as before, so it installs over the last build
  (`adb install -r`).
- **Branch:** `claude/xbox-ui`, cut from
  `claude/xbox360-emulator-architecture-eac8l7` and merged with it before
  each push (last merged: `47d02b7`). Nothing was pushed to the core
  branch. To take the UI work in once the phone agrees: on the core branch,
  `git merge origin/claude/xbox-ui`.
- **Builds, one per step:** step 1 run 25 (`8fb071a`), step 2 run 28
  (`3869b98`), step 3 run 29 (`351ccc9`). All green, including the check
  that the 360 core is -O3 with ThinLTO and the check of what the APK
  holds. Run 29's APK has all three steps and the core up to `f7ee729`
  (the thread dump and the last never-inlined readers).

### Step 1: the in-game menu of Xbox 360 games

Back (or a swipe back) pauses the game and opens the menu. It now has:
Show or hide controls, **Edit controls**, **Settings**, Resume, Quit.

- Edit controls: the touch controls editor over the paused game (dimmed).
  Landscape layout only in this mode; "Save" or "Cancel" returns to the
  menu.
- Settings: three sections, Graphics, Emulation, Controls. One row per
  setting; a tap (or A on a controller) moves the row to its next value.
  Under each row: "Applies now" or "Applies on the next start".
- Applies now (the core rereads these every frame; checked in the core's
  source, list in `emulator_xendroid.cpp` and `ui/pause/InGameSettings.kt`):
  show frame rate, frame rate limit, the VSync cap, keep aspect ratio
  (letterbox or stretch), skip draws while shaders compile, on-screen
  controls shown, and the touch controls' opacity, auto-hide and vibration.
- Applies on the next start: resolution scale, antialiasing, scaling,
  Turnip mode, render target path, occlusion query mode, readback resolve,
  guest scheduler, delay collapsing, game patches, title update.
- Every change is saved to the running game's own config
  (`config/<TITLE ID>.config.toml`), the file the per-game settings screen
  edits. The touch controls' three are saved with the controls' layout
  (all games).
- With a controller: D-pad or left stick moves, A chooses, B goes back.

What to check on the phone:

1. In Fable II press back: the menu shows the five options.
2. Settings opens, lists the three sections, scrolls; the highlighted row
   follows the D-pad if a controller is attached.
3. "Show frame rate" On: the FPS overlay appears behind the menu at once.
   "Frame rate limit" to 30: after Resume the game is capped at 30.
   "Keep aspect ratio" Off: the picture stretches to the screen's edges.
4. Change "Resolution scale, width" and "height" to 2x, quit, start the
   game again: it renders at the higher resolution (and slower). Then the
   game's long-press menu in the library, "Game settings": the same values
   show as overrides.
5. Edit controls: drag a button, Save, Resume: the button is where it was
   put.
6. If the settings page says "Settings are available once the game has
   started" on a game that is running, that is a bug: the title ID did not
   come through (`current_title_id`).

### Step 2: one library

hakuX's library lists both consoles' games from hakuX's games folders. The
"Xbox 360" button is gone, and with it XenDroid's own library and its
games folder setting (its content installer now uses hakuX's first
folder).

- An Xbox 360 game's card has an "XBOX 360" mark and its title ID, its
  real name and its icon. Found: disc images (`.iso`), ZArchives (`.zar`),
  folders with `default.xex`, GOD and XBLA packages.
- Long press (or Y on a controller) on a 360 game: Game settings, Patches,
  Add-ons and updates. These are the 360 side's screens; back returns to
  the library.
- **"All files access" is needed for 360 games** (the 360 core reads files
  by path; hakuX's folders are picked through Android's folder picker).
  When a folder holds a 360 game and the access is missing, the library
  shows a line with an "Allow" button; after allowing, coming back to the
  app lists again. The phone already gave this access for the old 360
  library, so the line should not appear there.
- A games folder on a provider other than the phone's own storage or an SD
  card (a cloud provider, say) cannot be mapped to a path: its 360 images
  are still marked and start, but without names, icons or the menu.

What to check on the phone:

1. The library shows Fable II with its name, icon and the "XBOX 360" mark,
   once, in the same list as any Xbox games. No "Xbox 360" button at the
   top.
2. Tap it: the game starts (as before, in the 360 core).
3. Long press it: the three entries open the right screens for Fable II
   (the Disable MSAA patch is listed under Patches), back returns.
4. If Fable II is missing: is its folder one of hakuX's games folders
   (Settings, Games)? The old 360 library had its own folder setting,
   which is no longer read. Add that folder in hakuX's settings.
5. The first listing after the update takes longer (each 360 image is
   opened once for its name and icon); later ones are quick.
6. Original Xbox games list, start and show their menus exactly as before.

### Step 3: one settings screen, one look

(Superseded on the branch `claude/ui-settings-tabs`: the Xbox 360 section is
a tab there, and the palette is no longer a copy. See "The UI refinement".)

- hakuX's Settings has an **Xbox 360** section, after Games: the 360
  core's settings (graphics, emulation, audio), touch controls, controller
  buttons, profiles, install content, the "All files access" state, about.
  Each opens the 360 side's screen; back returns to the settings.
- The 360 side's screens, and the in-game menu and prompts of 360 games,
  use hakuX's colours and follow hakuX's theme setting (Settings, Display,
  Theme: the phone's, light or dark). The palette is a copy
  (`x360/app/.../ui/theme/HostTheme.kt`): if hakuX's changes, change it
  there.

What to check on the phone:

1. Settings shows the Xbox 360 section; each row opens a screen and back
   returns to the settings.
2. Those screens are white with hakuX's green in the light theme and
   near-black in the dark theme, like hakuX's own. Switch hakuX's theme
   and open one again.
3. A 360 game's in-game menu follows the same theme.

### Known gaps, deliberately left

- The two cores keep separate settings, per-game settings and controller
  mapping: they share no code. The Xbox 360 section links to the 360's.
- The 360 side's screens keep their own layout (XenDroid's files), only the
  colours are hakuX's.
- XenDroid's library screen (`ui/library/GameLibraryScreen.kt`) is still in
  the tree, unreachable. Its extras are not in hakuX's library yet: ISO to
  ZArchive compression, the launcher shortcut, "install from disc" for
  discs that carry content (GTA V). The last one is reachable by hand:
  Settings, Xbox 360, Install content.
- The in-game settings rows only step forward through their values.
- Strings added by this work are English only (hakuX's own are in its
  resources).

## The UI refinement (branch `claude/ui-settings-tabs`): built, not run on a device

A cloud session's work on 2026-11-12, on its own branch cut from
`claude/xbox360-emulator-architecture-eac8l7` at `6c4d710`. Nothing was
pushed to the core branch and no file under `x360/emulator-core` is
changed. To take it in when the owner is ready to test both together: on
the core branch, `git merge origin/claude/ui-settings-tabs`.

- **The APK: run 41, commit `07a48c9`**
  (https://github.com/ctyldsley/hakuX-Boosted/actions/runs/43308622305),
  artifact `hakuX-Boosted-debug-apk`. It has the core as of `6c4d710`.
  (Run 40 was replaced by the next push before it compiled anything.)

**What changed**

1. **Settings are three tabs.** Global: games folders and "All files
   access", the controls of each console, the app's theme, the GPU driver
   of each console, updates, logs. Xbox: hakuX's emulation settings. Xbox
   360: the 360 core's 139 settings as rows in hakuX's style, in 16
   sections that open in place (the first, Display, starts open), with
   Profiles and Install content above
   and About below (those three still open a screen, as hakuX's hard disk
   row does). Storage is unchanged: hakuX's rows write the same
   preferences, the 360's rows go through XenDroid's own view model and
   repository to the same config file.
2. **The frame rate counter** of both consoles sits inside the display
   cutout, the rounded corners and the system bars, whichever way round
   the phone is held in landscape. The 360's can still be dragged.
3. **One look**, defined once (`x360/app/.../ui/theme/HostTheme.kt`,
   `SharedLook`) and worn by both sides: near-black surfaces in steps, one
   green accent, rounder shapes, heavier titles, and a green ring around
   whatever a controller has focused (rows, cards, tabs). The app is now
   dark until a theme is chosen. No image, icon, font or logo was added;
   the only console names on screen are the plain words "Xbox" and
   "Xbox 360".

**What was verified**

- Built: run 41 is green on the first compile, including its checks that
  the 360 core is -O3 with ThinLTO and of what the APK holds.
- Unit tests: `SettingsSchemaTest` (12), `SettingsModifiedTest` (4) and
  `ConfigValueShapeTest` (5) pass, run on a plain JVM in the cloud session
  (Actions does not run them). Two of `SettingsSchemaTest`'s were already
  failing on the core branch: its counts still said 136 settings after
  three were added (`38a60ed`, `9916218`). The counts are corrected in
  `b43c503`; the schema is untouched.
- **Not verified: anything on a device.** A cloud session cannot run the
  app. How the tabs, the rows, the counter and the colours look and behave
  is what the code is meant to do, nothing more.

**What to look at on the phone**

1. Settings shows three tabs. Every row that was there before is in one of
   them and does what it did. L1 and R1 on a controller step through the
   tabs.
2. Xbox 360 tab: "Reading the Xbox 360 core's settings" for a moment, then
   16 sections, "Display" open. Turn "Show debug overlay" on, leave the
   settings, start Fable II: the counter shows. Then the game's long-press
   menu, Game settings: still XenDroid's own screen, and it shows the same
   global values.
3. Global tab, GPU drivers, Xbox 360 games: says "Turnip, bundled with the
   app". Leave it as it is unless testing drivers.
4. The counter in Fable II: whole, top left, clear of the corner. Turn
   the phone the other way up: still whole. If it had been dragged
   somewhere before, it stays there unless that place is now cut off.
5. The look: dark with a brighter green. With a controller, the focused
   row has a green ring. If the phone was in light mode and the app is now
   dark, that is the new default (Settings, Global, App theme).

**Choices made that are the owner's to reverse**

- Dark as the default theme: one line in hakuX's `data/AppPrefs.kt` and
  one in `HostTheme.kt` (`HostLook.isDark`).
- The 360's sections start closed but for the first, in an order meant
  for a player (Display first, Logging last), under plainer names ("Audio"
  for APU).
  Order and names are in `HostSettingsPane.kt`; the schema is as it was.
- Rows show the ring and a wash instead of a ripple when pressed.

**Known gaps**

- Opening the settings now loads the 360 core's library into the app's
  main process (Android 10 and later), for the 360's GPU driver row.
- "Large tiles" was not done: it means restructuring the library screen,
  which this pass was told not to do.
- The 360 side's other screens (per-game settings, patches, content,
  profiles, key map, about) keep XenDroid's layout; they get the colours
  and the focus ring only.
- New strings are English only, as before.

## First device run (2026-11-11): what the logs say

The logs are the 360 side's session ZIP
(`Android/data/<package>/files/compose/logs/`) and logcat.

- **Driver: Qualcomm's, not Turnip.** `xe.log`: `driverID:
  QualcommProprietary`, `vulkan_lib_path` empty. `TU_DEBUG=sysmem` and the
  KGSL priority hook do nothing on it. Judge rendering only on Turnip.
- **The freeze is the guest stalling, not a crash.** At frame 9210, about
  525 s in, `GuestScheduler: no guest frame presented in 2000 watchdog
  ticks`: '3D Engine' running at `lr=82B9BF98`, 'Texture Streamer' at
  `82CC207C`, 'XThread000F' (the XMA thread, `F8000070`) not switching
  fibers at `82C45A48` with `XmaContext: kick still unserviced` before it.
  The same pair of warnings appeared and cleared at frame 4154. Not
  explained yet; see whether it survives the driver change first.
- **2,253 draws were skipped**, all one kind: `UpdateBindings: pipeline
  layout counts (VS 0t/0s, PS 0t/0s) do not match the draw's binding counts
  (VS 6t/3s, PS 0t/0s)`. A vertex shader with six textures drawn with a
  pipeline whose layout has none ("the minimal layout from untranslated
  shaders", `vulkan_command_processor.cc`). Missing geometry for certain;
  a candidate for Fable II's ground (vertex texture fetch is how a
  heightfield is displaced). Independent of the driver.
- **The "reboot" was Android killing the app.** The phone did not restart
  (kernel uptime unbroken). When the frozen game was left, both processes
  were killed (`critical_mem_pressure`) and the system restarted the
  emulator activity, which booted the game again. The phone was short of
  memory for the whole session (65 background apps killed in 8 minutes);
  what the emulator process itself held was not captured.
- **No touch controls at first: fixed.** The phone's built-in
  `uinput-xiaomi` device reports gamepad keys, so the 360 side took it for a
  controller and started with the touch controls hidden. It now uses hakuX's
  test of a real controller (`settings/TouchOverlayDefault.kt`).
- **The title is 4x MSAA** (the log line this fork added), so tiled mode
  needs the MSAA patch first, as expected.

## What to do next, by what the device test says

| Result | Next |
|---|---|
| (now) Fable II on the bundled Turnip | Check `xe.log` says `driverID: MesaTurnip` (not `QualcommProprietary`); then whether the flicker, the skipped draws and the frame 9210 stall are still there |
| The skipped draws remain | Find why the pipeline layout is the minimal one for a vertex shader with textures (`UpdateBindings`, `vulkan_command_processor.cc`); suspect the tessellated-draw path |
| The stall remains | The XMA thread that stops yielding (`lr=82C45A48`) and the 3D Engine's wait (`lr=82B9BF98`): disassemble both guest addresses |
| The app or the 360 library does not open | Logcat first. Suspects: `Application.ensure_init` (the 360 side's start-up inside hakuX's app), R8 on the 360 Kotlin, the manifest merge (`boosted/android/x360-ui`) |
| Fable II boots, ground drawn | Go to performance: tiled mode (step 1 of `FABLE2.md`), then the frame rate patches |
| Ground missing | `tessellation_debug` 1, 2, 3 and the logged vertex shader decide it (table in `FABLE2.md`) |
| Tiled mode holds with MSAA off | Ship it as the title's default (`boosted/x360-titles/config`), then repeat the recipe on the next titles |
| Tiled mode hangs | Read `xe.log` for the multisample line (a pass still multisampled); stay on sysmem; look at pass count and the JIT instead (`docs/ROADMAP.md` phase 4) |
| GPU hangs with the compositor active | Check the `kgsl draw contexts at priority 7` log line; `kgsl_context_priority = 0` rules the hook out |

## What this fork is, in five lines

- hakuX (original Xbox, upstream `rfandango/hakuX`) with XenDroid (Xbox
  360, upstream `rfandango/XenDroid`, a Xenia Edge fork) under `x360/` as a
  git subtree. One Android app, two cores, each in its own process.
- The goal is not the merge itself: it is to make Xbox 360 on Snapdragon
  as good as hakuX made the original Xbox. Fable II is the first target.
- hakuX's side is left alone so upstream merges stay trivial (the 1.3.0
  merge had no conflicts).
- Everything of this fork's own is in `boosted/`, `.github/workflows/` and
  the `hakuX-Boosted:` comments in the two upstream trees.
- Read `docs/STATUS.md` for what is verified, `docs/ARCHITECTURE.md` for
  the layout and merge procedures, `docs/CROSSOVER.md` for what does and
  does not carry over from hakuX, `docs/ROADMAP.md` for the plan.

## Findings that should not be rediscovered

- **There is no hakuX-style leap to copy.** hakuX's jump was low-level to
  high-level emulation; Xenia has been high-level from the start, and both
  projects share an author, so most small tricks are already in XenDroid.
  Gains have to be measured on a device, one at a time.
- **Tiled rendering is the first lever.** XenDroid defaults Turnip to
  `sysmem` (untiled, slower) because tiled mode hangs the Adreno 830, and
  its own notes show the hang is on multisampled passes only. A title with
  MSAA patched off may run tiled.
- **Fable II's ground is tessellated** (continuous quad patches), not a
  depth problem per se, and may already be fixed: XenDroid's fix to the
  patch index of auto-indexed tessellated draws (2fb3c036, 5 July) is newer
  than its notes on the missing ground.
- **Zero-copy guest memory is not a quick win.** It needs hakuX's
  first-write barrier to be correct (the GPU reads at submit time), and its
  gain is unproven on GPU-bound titles. `docs/ROADMAP.md` phase 3.
- **Xenia Canary's patch set is already bundled** (501 files, the
  `x360/patches/xenia-canary` submodule). `python3
  boosted/tools/title-info.py <title>` pools what is known about a title.
- **An outside roadmap was checked against the code (2026-11-11): do not
  redo it.** A Gemini-written "XenoDroid" plan and two "patches" (a
  zero-times-infinity multiply guard for the SPIR-V translator, a byte-swap
  elimination pass and a VMX dot product for the ARM64 backend). Both
  patches are pseudocode against APIs this tree does not have, and what
  they aim at is already here: the Shader Model 3 "0 * anything = 0" rule
  (`gpu/spirv_shader_translator_alu.cc`), float controls where the driver
  has them, CTX1 decoding (`texture_load_ctx1`), the float24 depth and PWL
  gamma paths, byte swaps cancelled and folded into loads and stores
  (`SimplificationPass::CheckByteSwap`,
  `memory_sequence_combination_pass.cc`), VMX dot products inline in NEON
  with the console's double-precision and overflow rules
  (`a64_sequences.cc`), FFmpeg's XMA decoder built with NEON, and
  `dynamic_rendering_local_read` for in-pass resolves. Wrong for this tree:
  the assembler is xbyak_aarch64 (not oaknut), fragment shader interlock is
  absent on Turnip (not slow), `VK_QCOM_tile_memory_heap` is the stock
  driver's only, and the page problem is 16 KB host pages against the 4 KB
  offset of the 0xE0000000 view (not 64 KB against 4 KB). Its numbers have
  no source. Worth keeping from it: an automated benchmark run for the
  adb loop, per-title "GPU saver" and aspect ratio patches, and its
  structure (one frontend, two separate cores), which is what this fork
  already is. All three are in `docs/ROADMAP.md`.
- **XDK documentation is not used.** The copies in circulation are leaks;
  Xenia's source, Canary's data and Mesa's freedreno cover the same ground.
- **XenDroid's Kotlin frontend has no stated licence** (`docs/STATUS.md`).
  Settle it with upstream before distributing builds.

## How to work here

**Building.** Only GitHub Actions builds the app (`.github/workflows/
boosted.yml`): every push to a `claude/**` or `boosted/**` branch builds
hakuX's core, then the APK with both cores, and checks what the APK holds.
A warm run takes about 12 minutes. By hand on a desktop:
`boosted/README.md`.

**Installing a build:** debug APKs are signed with the fork's own debug key
(`boosted/android/signing`) from the build after run 13, so each installs
over the last (`adb install -r`). Run 13's APK was signed with a runner's
throwaway key and has to be uninstalled once.

**In a cloud session:**
- The container cannot reach Google's Android SDK host, so there is no
  local NDK or Gradle build. Push and read the Actions run.
- It cannot download Actions artifacts either. The job's "What the APK
  holds" step is the evidence of what was built.
- `gh` is for search only (`gh api -X GET search/commits`, `search/issues`).
  Searching `repo:rfandango/XenDroid` commits is how the Fable II patch was
  found; `git fetch <sha>` from a public repository works.
- A newer push cancels the run before it.

**On a desktop:** the same branch. With the Android SDK installed you can
build locally and use adb; the device etiquette in upstream's own
`HANDOFF.md` (repository root, hakuX's) applies to hakuX's devices.

**Rules of this fork:**
- Never claim a speed-up that was not measured on a device. `STATUS.md`
  separates built from run; keep it true.
- Changes to upstream files are small, marked `hakuX-Boosted:`, and listed
  in `docs/ARCHITECTURE.md`. hakuX's core is not modified.
- What a title is known to need goes in `boosted/x360-titles` so it applies
  without the user doing anything: `config/` (per-game settings), `patches/`
  (our own patches, shipped enabled), `enable/` (names of bundled Canary
  patches on by default). Anything that can hang or that changes how a game
  plays stays a choice.
- Commit messages follow upstream's style: `area: what changed and why`,
  with the reasoning in the body and "Not built or run yet" where true.
- UK English, no em dashes.

**Taking upstream in:**
- hakuX: `git fetch https://github.com/rfandango/hakuX.git master && git
  merge FETCH_HEAD`; if `android/README.md`'s dependency table changed,
  update `boosted/tools/fetch-native-deps.sh` (it checks commits).
- XenDroid: `git subtree pull --prefix=x360
  https://github.com/rfandango/XenDroid main --squash`, then
  `python3 boosted/tools/sync-x360-gitmodules.py`, then compare XenDroid's
  Gradle files and manifest with `boosted/android/` (`docs/ARCHITECTURE.md`).
  Currently at hakuX `a7cdb5a` (v1.3.0 + 14) and XenDroid `779680a`.

## Settings this fork added (360 side)

| Setting | Section | Default | What |
|---|---|---|---|
| `kgsl_context_priority` | Vulkan | 0 (was 7) | Turnip's KGSL contexts on the compositor's ringbuffer (hakuX's hook) when 1 to 15; off by default since it starved the app's own UI with a title uncapped |
| `guest_threads_above_helpers` | Kernel | true | Dispatch threads and the GPU command thread at nice -8, pipeline compile threads at nice 8 (written 2026-11-12, not built or run) |
| `async_shader_translate_on_draw` | GPU | true | A draw's untranslated shaders are translated on the draw thread, so the draw is recorded instead of refused |
| `vulkan_async_wait_fullscreen_draws` | Vulkan | true | With `vulkan_async_skip_draws`: full-screen passes still wait for their pipeline (written 2026-11-12, not built or run) |
| `vulkan_async_wait_fullscreen_draws_ms` | Vulkan | 1500 | The longest one submission waits for those |
| `tessellation_debug` | GPU | 0 | Logs tessellated draws and their vertex shader; 1 no culling, 2 no depth test, 3 both |
| `stall_watchdog` / `stall_watchdog_seconds` | Kernel | true / 10 | One `STALL REPORT` when frames present but guest threads make no kernel calls (2026-11-18, not run) |
| `aot_translate_measure` | CPU | false | Times translating every function of the executable on a background thread (2026-11-18, not run) |
| `a64_guest_memory_order` | a64 | 0 | 1: barriers around every guest load and store, total store order (2026-11-18). 2: the same order from `LDAPR`/`STLR`, stack and read-only accesses plain (`claude/tso-order`, 2026-11-23, not run; `boosted/notes/tso-order.md`) |
| (log line) | | | "This title creates multisampled render targets", a warning when tiled mode is on |

## The bundled Turnip driver

- `boosted/drivers/turnip.lock.json` pins a release of
  `StevenMXZ/Adreno-Tools-Drivers` and each package's SHA-256: the plain
  upstream-Mesa builds, one for Adreno 8xx and one for 7xx (not the
  "Patched" builds, not the One UI ones).
- `boosted/tools/fetch-turnip.py` downloads them for the build (checked
  against the lock); Gradle packs them as `assets/gpu-drivers`.
- `x360/app/.../core/BundledDriver.kt` unpacks the one for the phone's GPU
  and sets `vulkan_lib_path` to it, once. A driver the user installed, or
  the system driver once they chose it, is left alone. hakuX's core keeps
  its own choice of driver; the package is only added to its driver list.
- `.github/workflows/turnip-sync.yml` moves the lock to the newest release,
  commits it and starts a build. Its daily schedule only runs once the file
  is on the repository's default branch; until then run it by hand
  (Actions, "Turnip sync"). Every build also notes when a newer release is
  out.
- The packages are a third party's prebuilt binaries. Run a new one on a
  device before passing a build on.

## Session log

- 2026-12-01: build 195 (Xendroid+ batch 1) benched on the Y700, Gears fight 10.23 fps per GHz against 10.90 on 191 (one run); Fable played on 195: crashed at frame 5692 (about 3 min of play) with the a64 FatalError "Overflowed stackpoints" on Guest CPU 0 (SIGABRT; a64_max_stackpoints 65536, so a push without a pop, not depth). Not new to batch 1: an earlier Fable run on the Y700 (log history copied into run148/*/profile/xe.log, line 32836) died the same way at frame 4269. Also: 42 s from launch to Fable's first frame, the busy guest thread G0 sat on cores 0 to 5 at 384 MHz while cores 6 and 7 idled (logs in device-logs/y700-195-fable/).

Newest first. One or two lines each: what changed, what was verified.

- **2026-12-01 (desktop).** `claude/global-lock`: `a64_resolve_cache` (`dfac036`), `clock_lockfree_counter` (`302de0d`, `9c42aa4`, `f775af2`), kernel call ring tick (`036f5e4`), `log_resolve_calls` (`869855a`).
  Verified on the Y700, build 200: main-thread global lock 7.3% to under 1% (fight-timed profiles), clock change about +7% fps per GHz at a matched clock; Gears loads and plays. Not verified: build 203's single 16.48 fps per GHz run, other titles.
- **2026-12-01 (desktop).** `claude/merge-1124`: `log_gpu_waits` (`57c7e2c`) and the paint pipeline fix (`25c98e7`).
  Verified on the Y700, build 191: Gears fight 9.54 to 10.90 fps per GHz, paint pipeline waits gone. Not verified: other titles.

- **2026-11-23 (desktop).** `claude/kernel-faults`: the xsdk kernel faults (`boosted/notes/kernel-faults.md`):
  wait-all returns the completing object's index, `PAGE_NOACCESS` reads back, virtual commits and frees move
  `MmQueryStatistics`, the four `KeSave`/`KeRestore` FPU and VMX exports. Ordinal `0x36D` left as its own task.
  Verified: CI build only. Not verified: any xsdk rerun on the phone.

- **2026-11-14 (desktop, evening).** `claude/integration-1115`: 1114 plus
  the heads of `claude/guest-waits`, `claude/shader-first-run` and
  `claude/translator-wide`, and three small changes their notes asked for
  (`config.cc` atomic writes, `NoteWaitEvent` in the GPU worker, bionic's
  `gettid()`). Verified: the builds named in "Right now" once they finish.
  Not verified: anything on a device.

- **2026-11-12 (desktop, 22:30).** Runs 38 and 39 built; run 39 (hand-off
  change plus full-screen waits) on the phone stalled after 5518 frames.
  The title's code read from the stalled process: the main thread joins
  its worker's per-frame job while holding a lock the job needs, so the
  stall is the worker being late, not a lock fault. Cause of the lateness
  not measured yet. Full-screen waits: 37, 3.0 s, glitches reduced, not
  gone.

- **2026-11-12 (desktop, late).** Second cold run with the setting false:
  the owner saw fewer glitches and 1 to 2 second freezes on entering new
  areas, which is the dropped draws turned into waits; some glitches
  remain (cause not seen yet). The game then stalled in the guest
  deadlock; read from the process, it is a critical section's set taken
  back by the thread that made it. Fix pushed (contender queued before
  its increment), not built or run.

- **2026-11-12 (cloud, UI branch `claude/ui-settings-tabs`).** Settings as
  three tabs with the 360's settings as rows, the frame rate counter inside
  the screen's safe area on both consoles, one look for both sides. Built
  green (run 41, `07a48c9`); the settings unit tests run and pass on a
  plain JVM after their stale counts were corrected. Not merged, not run
  on a device.

- **2026-11-12 (desktop, night).** Run 37 on a cold shader cache: the
  attract video is fixed (verified by eye), the `UpdateBindings` drops are
  gone (0 logged), the first-run glitches remain. Traced to the app's
  `vulkan_async_skip_draws = true` dropping draws at replay while Turnip
  takes a median 56 ms and up to 754 ms per pipeline, in step with the
  size of the SPIR-V the translator emits (up to 282 KB a shader). Not
  verified: the A/B with the setting false, and where the driver spends
  the time (both set up for the next run).

- **2026-11-12 (desktop, evening).** Run 35 (core and UI merged) on the
  phone: the UI's first look, 27 minutes without a stall with the 60 FPS
  patch off at a steady 30, the attract video fault captured and traced to
  stale pages after a decommit (physical allocations now invalidate; not
  built). The KGSL hook is off by default.

- **2026-11-12 (desktop, afternoon).** Merged `claude/xbox-ui` into this
  branch at the owner's request, so one APK carries the core work and the
  UI work. Only this file conflicted. Not built or run when written: the
  UI has never been seen running.

- **2026-11-12 (desktop, midday).** Run 32 on the phone: the dump's new
  detail and the frozen process's memory give the stall's mechanism (top
  of "Right now"). The critical section exports now take the caller from
  the control region and report a mismatch. Not built or run yet.

- **2026-11-12 (desktop, morning).** Run 26 on the phone with
  `device-watch.py` (works: frames, dumps; not SurfaceFlinger's pacing).
  The stall caught as a deadlock of GameThread and a worker (top of "Right
  now"). The build's signing key was never used: now injected and checked
  (`28b9806`, not built when written). No core change.

- **2026-11-12 (cloud, UI).** The UI work on `claude/xbox-ui`: the
  in-game menu's controls editor and settings, one library for both
  consoles, an Xbox 360 section in hakuX's settings and hakuX's colours on
  the 360 screens (section above). Verified: runs 25, 28 and 29 green, the
  APK artifact of run 29 exists. Not verified: anything on a device; no
  screen of this work has been seen.

- **2026-11-11 (desktop, 23:40).** `device-watch.py` (rolling screen
  capture, grab, frame pacing, thread dump) and the performance order
  above. The tool compiles; not run against the phone. No core change.

- **2026-11-11 (desktop, 23:15).** Fourth device run profiled on the phone
  (top of "Right now"). Added the thread dump on request, cached
  `page_size()` and the clock resolution, made the last per-thread readers
  never inline (the global lock's cached thread id, the shim string buffer,
  `SetCurrentThread`, `ThreadState::Bind`). Not built or run yet.

- **2026-11-11 (desktop, end).** Third device run read (run 18 loads into
  play, skipped draws are the emulator's). The package step skips mirrors
  that do not answer. Wrote the UI work up for a cloud session. Not
  verified: the build of `2c2c6ec`, the fix on a device.

- **2026-11-11 (desktop, late).** Found run 22's crash (a TLS base kept
  over a fiber switch, top of "Right now") and made the per-thread readers
  never inline, keeping -O3 and ThinLTO. Not built or run yet.

- **2026-11-11 (desktop, night).** Second device run, run 22 on the
  bundled Turnip: the driver and the touch controls work as built; a
  host-side crash in `XObject::Wait` halts a loading thread (top of "Right
  now"). Logs kept on the desktop (`device-logs/run2`). No code changed.

- **2026-11-11 (cloud, late).** Added the multisampled-draws line (above)
  after the desktop's MSAA finding. Run 19 confirmed the review-pass
  commit compiles and packages; no APK from it (upload failed at GitHub),
  later runs queued without runners. The workflow's concurrency group was
  renamed on a wrong guess that run 19 was holding it; harmless. Verified:
  run 22 green at `60a088e`, including the -O3 and ThinLTO check and the
  APK upload.

- **2026-11-11 (desktop, later).** Answered the MSAA patch question from
  run 13's log (above): applied, 4x targets regardless. The phone's adb
  authorisation lapsed, so run 18 or later is not installed yet and the
  page size is unchecked. No code changed.

- **2026-11-11 (cloud, night).** Review pass for performance and misses:
  the 360 core to Release configuration, the branchless 16 KB page fix-up,
  the frame rate hint, the two diagnostics above. Verified: see whether the
  Actions run for this commit passed and what its compile-flags step shows.
  Not verified: anything on a device.

- **2026-11-11 (cloud, evening).** Evaluated the owner's Gemini roadmap
  and two patch sketches against the tree (finding above); nothing in them
  to apply. ROADMAP.md gained the benchmark run, per-title GPU savers and
  two JIT measurements. No code changed.

- **2026-11-11 (cloud, later).** Checked what the desktop session pushed:
  all five commits are on the main branch, none on a side branch, and run
  18 built them (after three runs lost to the runner's package mirror).
  Noted the MSAA patch question above. No code changed.

- **2026-11-11 (desktop, phone on adb).** Read the first device run's logs
  (section above). Bundled StevenMXZ's Turnip v39 as the 360 core's default
  driver on Adreno 7xx and 8xx, with the lock file, the fetch script and the
  sync workflow. Verified: the lock's hashes against the downloads. Not
  verified: the build, and anything on the device.

- **2026-11-11 (cloud).** Created the fork's structure: XenDroid imported
  as the `x360/` subtree, the two Gradle modules and the bridge that put
  both cores in one app, Actions build. Ported hakuX's KGSL priority hook.
  Merged hakuX 1.3.0+14. Recovered Fable II's streaming crash patch from
  XenDroid's history; per-title defaults (config, patches, enabled Canary
  patches) with Fable II's. Added the MSAA log line and
  `tessellation_debug`. Merged the control point tessellation fix from a
  second session. Verified: builds on Actions (run 13, `8345f8d`). Not
  verified: anything on a device.
- 2026-11-18 (overnight scheduled session): `stall_watchdog`, `aot_translate_measure`, `a64_guest_memory_order` in `16c3ab1` on `claude/integration-1116` (watchdog and AOT written by two subagents, reviewed here; ordering written here). Verified: builds on Actions (run 149, core and APK green first push). Not verified: anything on a device.
- 2026-11-24 (cloud session): `claude/jit-speed`: the translator benchmark in Actions (`jit-bench.yml`), six code generation and scheduler-check changes and eighteen translator settings on by default. Verified: jit-bench run 2 green (code 27% smaller on the xsdk titles, 37.5% fewer host instructions on the workloads, translation 32% slower), the translator test corpus locally under qemu. Not verified: anything on a device.
- 2026-11-24 (cloud session): `claude/jit-difftest`. A differential test of the PowerPC to ARM64 translator against QEMU's PowerPC 970 in 32-bit mode (`boosted/difftest/`, `.github/workflows/jit-difftest.yml`), thirteen translator fixes found by it (one commit each, 54 fixed cases), notes in `boosted/notes/jit-difftest.md`. Verified: every fixed case fails before its commit and passes after; in the session's container (the runner under qemu-aarch64) seeds 1 to 9, 20 to 28 and 40 to 48, 1,080,000 cases, nothing differs that `known-issues.txt` does not list and no sequence differs at all; the workflow's result on GitHub's ARM64 runner is on the Actions page for the branch's head. Not verified: anything on a device; the 100-minute "Translator tests" job for this branch (running when written).
- 2026-11-29 (cloud session): `ccr-f46b1c77-bod18b`. Compared Xendroid+ v0.4.0 with this fork (three subagent reviews: GPU, CPU and kernel, per-title settings), notes in `boosted/notes/xendroid-plus.md`; ported eight bug fixes (two from xenia-edge, six from Xendroid+, the `stwcx.` one adapted to our registers). Verified: each change read against our tree; the MMIO fault confirmed from the handler's resume length. Verified after: the APK builds (run 190), the differential test is clean (run 18, 2.32 million cases). the translator test corpus passes under every setting (run 190). Not verified: anything on a device.
- 2026-12-04 (local session, Y700): build 212 (`3fba0d9`, the bl fix) installed; Fable II ran past its old crash point with misses down from 12.3 to 2.6 a frame. The remaining source is a jump-table switch (82DA1F20). Owner asked for a toggleable Fable motion blur patch. Results in Right now.
- 2026-12-04 (local session, Y700, later): build 215 (`b84caec`, jump tables + `log_return_misses`) on the Y700; Fable II 14k frames, no problems, 348 switches as branches. Slow-path returns unchanged at about 100k a second; top callees 821F57A8 and 8220CF88. Found that `claude/global-lock` and `claude/present-thread` (measured Gears gains) were never merged into this line. Results in Right now.
- 2026-12-04 (local session, Y700, evening): merged global-lock and present-thread (build 216). Gears cell A/B: only `kernel_display_gamma_type = 1` changes the picture (the darkness). Gears fight at 2.88 GHz 38.8 to 41.1 fps, about +15 to 20% on the separate branches. Batch 2 (`claude/xplus-batch2`, a background agent) built; no change in Gears 1. Results in Right now.
- 2026-12-04 (local session, Y700, night): swapchain fix (build 218) seen on the device; `log_translation_stats` found on in the everyday config (+15% off); Gears fight 55 to 59 fps and GPU-bound; Black Ops menu 51 to 53 fps; scheduler off by default (`bb69c16`); owner config now `play-lean.toml`.
- 2026-12-01 (desktop session): `claude/present-thread`, the GPU command thread: global lock hoist removed, ZPD slot index, present thread, look-ahead mask. Verified: builds on Actions (run 204, `5936a8b`); on the Y700 the in-fight profile shows the lock wait, the ZPD scan and `queueBuffer` gone from the thread; no fps gain (the fight is GPU-bound). Not merged.
- 2026-12-08 (local session): `claude/combined-1` (xplus-batch1 + ci-fast + translator-lean + gpu-tiled) green in CI (tests 48030601770, APK 48030601639); the shard crashes were tick-named shared-memory files colliding between test processes (`0762a50`, `0acc9aa`). Not on the tablet yet.
- 2026-12-08 (local session, Y700): combined build on the device. BO menu +12% and Gears fight +9% at 2.88 GHz from the translator changes; tiled rendering hangs the Adreno 830 even with multisampled passes in sysmem.
- 2026-12-08 (local session, Y700, late): owner played Black Ops with three untested settings on; slow gunfights, blue/green flashes, crash in ResolveFunction. play-lean restored.
