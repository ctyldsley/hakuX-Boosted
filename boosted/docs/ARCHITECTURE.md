# Architecture: two cores, one app, two upstreams

## The rule

hakuX and XenDroid each keep moving upstream. This fork has to take both
in, repeatedly, so:

1. hakuX's tree stays where upstream has it, and this fork changes as few of
   its lines as it can. Each changed place is listed below.
2. XenDroid is a git subtree under `x360/`. This fork's changes to it are
   ordinary commits on top, each small and marked `hakuX-Boosted:` in a
   comment at the place it touches.
3. What belongs to neither upstream lives in `boosted/` (and
   `.github/workflows/boosted.yml`).

## How the app is put together

```
android/                      hakuX's Gradle project (upstream)
  app/                        the hakuX app: library, settings, NativeCoreActivity (:native process)
    .../boosted/X360.kt       the bridge to the 360 side: library, launch, the settings' 360 rows (this fork)
    .../boosted/SettingsTabs.kt  the settings' three tabs (this fork)
    .../boosted/Look.kt       the app's one look, handed to hakuX's theme (this fork)
    .../boosted/SafeArea.kt   the screen's safe area, for hakuX's frame rate counter (this fork)
x360/app/.../core/HostApp.kt  what the 360 side offers the app it is embedded in (this fork)
boosted/android/
  x360-core/build.gradle.kts  library module over x360/emulator-core (CMake -> libe.so, JNI classes)
  x360-ui/build.gradle.kts    library module over x360/app (the 360 side's screens, EmulatorHostActivity)
  x360-ui/src/main/           its manifest: no launcher entry, no Application class
x360/                         XenDroid, also still buildable on its own (x360/settings.gradle)
```

The two modules hold no sources of their own apart from a manifest and one
string: their source sets point into `x360/`. XenDroid's own Gradle files
(`x360/build.gradle`, `x360/app/build.gradle`,
`x360/emulator-core/build.gradle`) are not used by the combined build and are
left as upstream has them, so XenDroid can still be built standalone from
`x360/` to tell a regression of this fork's from one of upstream's.

At run time:

| | hakuX (Xbox) | 360 side |
|---|---|---|
| Process | `:native` | `:emu` |
| Activity | `NativeCoreActivity` (SDL3) | `xendroid.compose.EmulatorHostActivity` |
| Native library | `libhakuxcore.so` (prebuilt into `jniLibs`) | `libe.so` (built by Gradle) |
| Settings, saves | hakuX's preferences and hard disk image | `Android/data/<package>/files/compose/` |
| Vulkan driver loader | adrenotools | adrenotools (the same revision and patch) |

Nothing is shared between the cores at run time. What they share is build
inputs: one copy of adrenotools' hook libraries is packed (both cores build
them from the same patched revision, `app/build.gradle.kts` picks the first).

hakuX's library is the app's only library. hakuX's code reaches the 360 side
through `android/app/src/main/java/com/rfandango/haku_x/boosted/X360.kt`, and
that file reaches it through one object of the 360 side's,
`xendroid.compose.core.HostApp`. The one other place hakuX's package names
the 360 side is the look: `boosted/Look.kt` and `boosted/SettingsTabs.kt`
take the theme and the focus ring from `xendroid.compose.ui.theme`
(below, "One settings screen, one look").

- `LibraryViewModel.refresh` calls `X360.scanLibrary` after its own scan.
  The 360 titles in hakuX's games folders are found by the 360 side's own
  scanner (`GameLibraryRepository.scanRoots`: ISO, ZArchive, XEX folders,
  GOD and STFS packages), which also reads their names, icons and title
  IDs. An image hakuX's scan listed too is the same card with the 360's name
  and icon; the others are added as cards with `file://` URIs. The cards are
  marked (`X360Badge`) and their long-press menu is the 360 side's
  (`X360GameMenu`: per-game settings, patches, add-ons and updates, each one
  of the 360 side's screens shown on its own by `HostApp.show` in
  `xendroid.compose.MainActivity`).
- The 360 side reads real paths, hakuX's folders are SAF trees. A tree of
  the external storage provider maps to a path (`X360.realPath`), and
  reading it needs "All files access": the library asks for it when there
  is a 360 title to show (`X360AccessBanner`), and lists again when it is
  given. Without it only the images hakuX's scan listed can be told apart,
  and they show under their file names. Android 11 and later.
- The 360 core's library is loaded into the app's main process only when
  the folders hold a 360 title (a walk by names first, `X360.hasTitles`).
- The 360 side's own library screen (`ui/library/GameLibraryScreen.kt`) and
  its games folder setting are no longer reachable. Its files are left as
  upstream has them.
- `LauncherActivity.startCore` asks `X360.launchIfXbox360` first. A file is
  an Xbox 360 title if it is an XEX, a ZArchive, an STFS package, or a disc
  image whose root directory holds `default.xex` and no `default.xbe`. Those
  go to `EmulatorHostActivity`; everything else goes to hakuX's core as
  before. This also covers frontends (ES-DE, Daijisho) that launch hakuX with
  a 360 image.

The 360 side is offered on Android 10 and later (its library uses ELF TLS).
hakuX itself still installs on Android 9.

## Every place this fork changes an upstream file

hakuX (`git diff upstream/master -- . ':!x360' ':!boosted' ':!.github'`
shows exactly these):

| File | Change |
|---|---|
| `.gitmodules` | The 360 side's 42 submodules appended (generated: `boosted/tools/sync-x360-gitmodules.py`) |
| `android/settings.gradle.kts` | `:x360-core` and `:x360-ui` included |
| `android/build.gradle.kts` | Their two plugins declared |
| `android/app/build.gradle.kts` | The dependency on `:x360-ui`; `pickFirsts` for the hook libraries |
| `android/app/src/main/AndroidManifest.xml` | `tools:overrideLibrary` for the 360 modules' minSdk |
| `android/app/.../LauncherActivity.kt` | One call to `X360.launchIfXbox360` in `startCore` |
| `android/app/.../ui/library/LibraryScreen.kt` | Three places: `X360AccessBanner()` above the list, `X360Badge` in a card, `X360GameMenu` for a 360 title's long press |
| `android/app/.../ui/library/LibraryViewModel.kt` | `refresh` merges `X360.scanLibrary`'s titles, names and icons into its list; `onResume` also lists again when `X360.accessChanged()` |
| `android/app/.../ui/settings/SettingsScreen.kt` | The three tabs: inserted lines marked `tab:` group upstream's sections by tab (`SettingsTabsFrame`). Global holds only what both consoles share (games folders, theme, updates, logs); Xbox holds this core's sections with its controls and GPU driver; Xbox 360 is `X360SettingsTab` alone. No row is on two tabs. |
| `android/app/.../ui/HakuXApp.kt` | `nav.popBackStack()` replaced by `nav.backOnce()` (at the end of the file): a second back tap during the screen's exit emptied the stack and left a black window. |
| `android/app/.../ui/theme/Theme.kt` | `HakuXTheme`'s body is one call to `BoostedTheme` (the shared look); upstream's colours are left in place, unused |
| `android/app/.../data/AppPrefs.kt` | `theme` is dark until one is chosen (upstream: the phone's) |
| `android/app/.../NativeCoreActivity.kt` | Two calls to `keepInSafeArea`: the frame rate counter and the hitch monitor clear of the cutout and rounded corner |
| `android/app/src/main/res/values/themes.xml`, `colors.xml` | `Theme.HakuX`'s window background dark (upstream: white); the two greens of the framework's widgets are the shared look's accent |
| `android/app/.../NativeCoreActivity.kt` | Three more marked lines, one after each readout is made (`wearReadoutLook`): the frame rate counter, the stutter monitor and the "building shaders" line wear the shared in-game look (`claude/defaults-config`, merged 2026-11-14) |

XenDroid (`x360/`): search for `hakuX-Boosted:`. At the time of writing:

| File | Change |
|---|---|
| `emulator-core/.../third_party/libadrenotools/*` | hakuX's KGSL context priority patch |
| `emulator-core/.../xenia/ui/vulkan/vulkan_instance.cc` | The `kgsl_context_priority` cvar |
| `emulator-core/.../xenia/gpu/vulkan/vulkan_pipeline_cache.cc`, `.h` | Tessellated triangle and quad lists (control-point-indexed, discrete or continuous) get 3 / 4 control points per patch and the 3cp / 4cp control shader, as on D3D12; they had 1. Also `tessellation_debug`'s no-culling bit |
| `emulator-core/src/main/cpp/CMakeLists.txt` | Hook libraries as dependencies of `emu` |
| `emulator-core/.../Application.java`, `DocumentsProvider.java` | `ensure_init` / `attach`, so the class need not be the process's Application |
| `app/.../MainActivity.kt`, `EmulatorHostActivity.kt` | Call `ensure_init`; seed the per-title defaults; install the bundled Turnip driver. `MainActivity` shows one screen on its own when asked (`HostApp.show`) and shares its once-a-process flag with `HostApp.startSession` |
| `app/.../data/GameLibraryRepository.kt` | `scanRoots`: several folders, and a test for which disc images are the 360's |
| `app/.../updater/updater.kt`, `ui/library/GameLibraryScreen.kt` | XenDroid's updater off when embedded |
| `xenia/kernel/xthread.cc`, `guest_scheduler.cc`, `cpu/thread.cc`, `thread_state.cc`, `base/threading*.cc` | The readers of per-thread variables are never inlined: a fiber resumes on another host thread, and an inlined reader keeps the old thread's TLS base (the optimised build's crash in `XObject::Wait`) |
| `xenia/gpu/vulkan/vulkan_pipeline_cache.cc`, `.h`, `vulkan_command_processor.cc` | `vulkan_async_wait_fullscreen_draws`: with draws of unready pipelines dropped, the pipelines of full-screen passes (rectangle lists, unindexed draws of at most four vertices) are still waited for at the submission boundary, up to `vulkan_async_wait_fullscreen_draws_ms` |
| `xenia/gpu/gpu_flags.cc`, `gpu/vulkan/vulkan_command_processor.cc` | `async_shader_translate_on_draw`: a draw's untranslated shaders are translated on the draw thread so the draw is not dropped |
| `xenia/memory.cc` | Physical memory that is committed invalidates the GPU caches' copy of it (pages a draw saw decommitted were left marked valid for ever) |
| `xenia/kernel/guest_scheduler.cc`, `.h`, `xobject.cc`, `.h`, `xthread.h`, `xboxkrnl/xboxkrnl_rtl.cc` | Measurement: every satisfied cooperative wait is counted by the delay from its signal to the waiter running, every contended critical section by the time waited; 16 ms and over is logged by thread; totals in the once-a-second counters and in every thread dump |
| `xenia/kernel/guest_scheduler.cc`, `gpu/command_processor.cc`, `gpu/vulkan/vulkan_pipeline_cache.cc` | `guest_threads_above_helpers`: the guest CPU dispatch threads and the GPU command thread run above normal priority, the pipeline compile threads below |
| `xenia/kernel/xboxkrnl/xboxkrnl_rtl.cc` | A critical section's owner comes from the caller's control region; a contender is queued on the section's event before it increments `lock_count`, so the owner's set cannot be taken back by the owner |
| `app/.../settings/TouchOverlayDefault.kt` | hakuX's test of a real controller, so a phone's built-in pseudo-gamepad doesn't hide the touch controls |
| `emulator-core/.../cpp/emulator_xendroid.cpp`, `xendroid_emu.cpp`, `emulator.h`, `java/xendroid/compose/Emulator.java` | Three JNI calls for the in-game menu: `live_setting`, `set_live_setting` (the cvars the core rereads every frame, a fixed list) and `current_title_id` |
| `app/.../core/EmulatorSession.kt` | Their Kotlin wrappers |
| `app/.../ui/pause/PauseMenuPanel.kt`, `EmulatorHostActivity.kt` | The in-game menu gains "Edit controls" and "Settings": pages of the menu (`MenuPage`), each with its own `PanelNav` |
| `app/.../gamepad/GamepadEditorScreen.kt` | An `inGame` mode: leaves the game window's orientation and system bars alone, shows the game behind |
| `app/.../core/Embedded.kt`, `core/TitleDefaults.kt`, `core/BundledDriver.kt`, `core/HostApp.kt`, `ui/pause/InGameSettings.kt`, `ui/theme/HostTheme.kt`, `ui/settings/HostSettingsPane.kt`, `ui/SafeArea.kt` | New files |
| `app/.../ui/theme/Theme.kt` | `xendroidTheme` hands over to `HostTheme` when embedded: the app's one look (`SharedLook`, defined in `HostTheme.kt` and worn by hakuX's screens too) and hakuX's light or dark setting |
| `app/.../FpsOverlay.kt` | The frame rate counter's area is the window less the display cutout, the rounded corners and the system bars (`ui/SafeArea.kt`); a stored place outside it is brought back in |
| `emulator-core/src/main/java/xendroid/emulator/Emulator.java` | `Config.close_config_file` writes through `ConfigFiles` (whole file, with a backup) (`claude/defaults-config`, merged 2026-11-14, as are the rows down to the default literal) |
| `emulator-core/src/main/java/xendroid/compose/Application.java` | The cached copy of the bundled defaults is written whole |
| `app/.../settings/ConfigStore.kt` | Opens go through `ConfigGuard`; the two silent fallbacks to the bundled defaults are gone |
| `app/.../settings/GameSettingsRepository.kt` | The rebuild of a per-game config is built in memory and written whole |
| `app/.../settings/SettingsSchema.kt`, `SettingDescriptions.kt`, `TouchOverlayDefault.kt` | Two fallbacks show what the core runs (`vulkan_in_pass_resolve`, `framerate_limit`), one row removed ("Readback memexport"), one renamed, one accessor |
| `app/.../core/ProfileBootstrap.kt`, `TitleDefaults.kt`, `HostApp.kt` | The profile check, whole-file writes, the GPU driver row once on its tab |
| `app/.../ui/profile/ProfileManagerViewModel.kt` | Tells the guard the player's choice of profile |
| `app/.../EmulatorHostActivity.kt` | The guard before the core starts, and its toast |
| `app/.../data/GameMetadataCache.kt` | Names by title ID (for the shader cache rows) |
| `app/.../FpsOverlay.kt`, `ui/pause/PauseMenuPanel.kt`, `ui/disc/DiscSwapPanel.kt`, `ui/messagebox/GuestMessageBoxPanel.kt`, `ui/keyboard/GuestKeyboardPanel.kt`, `ui/panel/GuestPanelOption.kt` | The shared in-game look (`GameOverlayLook`): one dimming, one counter, a ring for the highlighted option |
| `app/.../ui/keymap/KeymapScreen.kt`, `ui/profile/ProfilesScreen.kt`, `ui/content/ContentManagerScreen.kt`, `ui/settings/PerGameSettingsScreen.kt`, `ui/settings/SettingsScreen.kt` | Divider lines under rows removed |
| `emulator-core/.../compose/ConfigFiles.java`, `app/.../settings/ConfigGuard.kt`, `app/.../core/ShaderCaches.kt`, `app/src/test/.../ConfigFilesTest.kt` | New files |
| `xenia/gpu/vulkan/vulkan_pipeline_cache.cc` | The default literal of `vulkan_async_skip_draws` is `true`, as the bundled config ships it |
| `xenia/base/host_thread_state.h` | `scheduler_cpu` in use; `HostThreadStateInUse()` (`claude/guest-waits`, merged 2026-11-14, as are the rows down to `a64_seq_memory.cc`) |
| `xenia/base/host_perf.cc` | The GPU command thread is matched by the start of its name (the kernel keeps 15 characters) |
| `xenia/cpu/thread_state.h` | `owner` |
| `xenia/kernel/xthread.h`, `.cc` | `XThread::FromContext`; the owner set where a `ThreadState` is made; the new `SchedulerLinks` fields |
| `xenia/kernel/guest_scheduler.h`, `.cc` | The lookups without the TLS resolver, `TryEmptyYield`, `guest_scheduler_park_waits` and its two times, `PollSiteVisit`, `guest_scheduler_skew_host_progress` |
| `xenia/kernel/xboxkrnl/xboxkrnl_threading.cc` | `NtYieldExecution` takes its context |
| `xenia/kernel/xboxkrnl/xboxkrnl_rtl.cc` | `RtlLeaveCriticalSection` reports a release with nobody queued |
| `xenia/kernel/kernel_state.cc` | `EmulateCPInterruptDPC` reports the interrupt routine having run |
| `xenia/cpu/compiler/passes/memory_poll_park_pass.h`, `.cc` | `park_pause_poll_loops`, `MarkPausePollLoops`, the site's flag |
| `xenia/cpu/backend/a64/a64_seq_memory.cc` | The `SPIN_BACKOFF` sequence: the poll site's call and thunk, the handler pointer; the backoff thunk passes its context. `src1.offset` carries the loop's guest address in its upper half for flagged sites; the x64 backend (not built for the phone) reads the whole value and must not have `park_pause_poll_loops` on without the same mask |
| `xenia/cpu/ppc/ppc_context.h`, `xenia/kernel/xthread.h` | park-hot-loops: `PPCContext::poll_site_skip` (read and written inline by poll and delay sites), `SchedulerLinks::poll_refusals`, `poll_backoff_level` |
| `xenia/cpu/compiler/passes/memory_poll_park_pass.h`, `.cc`, `xenia/cpu/backend/a64/a64_seq_memory.cc` | park-hot-loops: `park_poll_site_backoff`, `park_poll_loops_fixed_addresses`, `park_delay_sleds`, `park_one_block_poll_loops`; delay sites (`kSpinBackoffDelaySite`) and the inline skip counter |
| `xenia/gpu/texture_util.h` | `GetTiledAddressLowerBound3D`: the depth mask is `~(kTextureTileDepth - 1)` (was `~kTextureTileDepth`); found by comparing with rexglue-sdk |
| `xenia/gpu/vulkan/vulkan_pipeline_cache.h`, `.cc`, `vulkan_command_processor.h`, `.cc` | standin-device-lost: `vulkan_dynamic_state_check`, `vulkan_standin_dynamic_state_mask`, `vulkan_standin_shared_forms`, `vulkan_dynamic_color_state_fix` (all off by default) |
| `xenia/gpu/spirv_shader_translator_alu.cc` | `cube` written to `.x` or `.w` without `.y` produced a module with a missing id (`claude/shader-first-run`, merged 2026-11-14, as are the next four rows) |
| `xenia/gpu/vulkan/vulkan_shader.h`, `.cc` | `GetUcodeProgram`: the prepared microcode of a shader for the guest shader interpreter, version 2 |
| `xenia/gpu/vulkan/vulkan_pipeline_cache.h`, `.cc` | `vulkan_placeholder_interpreter` and `vulkan_placeholder_interpreter_tessellation`, their modules, the choice of module and of the stand-in's locations, the new skip reason; in `EnsurePipelineCreated` the tessellation evaluation stage takes the placeholder's module when there is one |
| `xenia/gpu/vulkan/vulkan_command_processor.h`, `.cc` | Which draws the interpreter may stand in for (tessellated ones with the setting), the program and its per-draw word in the bool and loop buffer, the second `UpdateBindings` |
| `xenia/gpu/shaders/ucode_program*.glsl*`, `gpu/ucode_program.h`, `.cc`, `gpu/first_run_rig/*` | New files: the interpreter's shaders, its program builder, and the rig that checks it against the translator off the device |
| `xenia/memory.cc`, `memory.h` | The `memory_watch_*` settings; the log line (`LogWatchStatsIfDue`); registration of the views with userfaultfd; arming ahead and bridging in `PhysicalHeap::EnableAccessCallbacks` and `EnableAccessCallbacksInner`; `WatchHostProtect` and `WatchHostKernelUnprotect`; `TriggerCallbacks` (`from_fault`, counters, lifting by ioctl); `QueryRangeAccess` stops at the first unreadable page; `armed_ahead` and `ahead_spurious` in `SystemPageFlagsBlock` (`claude/memory-watches`, merged 2026-11-14, as are the next three rows) |
| `xenia/base/memory.h`, `memory.cc`, `memory_posix.cc`, `memory_win.cc` | `WatchCounters` and its switch; the three `WriteWatch*` functions (the userfaultfd wrapper on POSIX, stubs on Windows); counting in `Protect` |
| `xenia/base/exception_handler.h`, `_posix.cc`, `_win.cc` | `SetNoStackOverflowRange`; the timing wrapper around the signal handler (`ExceptionHandlerCallbackTimed`), which is what is now installed |
| `xenia/base/memory_watch_test.cc` | New file, the test of the watches. The build skips `*_test.cc` and the file is empty without `XE_MEMORY_WATCH_HARNESS` |
| `xenia/gpu/spirv_shader_translator_fetch.cc`, `spirv_shader_translator.cc`, `gpu_flags.h`, `.cc` | `spirv_tfetch_vector_signs` (the vector form of a fetch's sign step, beside the switch); the assertion in `PWLGammaToLinear` (`claude/shader-first-run` at `b718ad5`, merged 2026-11-14 into `claude/integration-1115`, as are the next two rows) |
| `xenia/gpu/command_processor.h` | `GetShaderPreparationProgress` |
| `xenia/gpu/vulkan/vulkan_pipeline_cache.h`, `.cc`, `vulkan_command_processor.h`, `.cc` (further) | The pixel interpreter (`vulkan_placeholder_ps_mode = 3`), its textures, samplers and float constants; `vulkan_placeholder_depth_only_async`; the vertex texture switch and the vertex budget; the `first run split:` line; the creation threads' adaptive policy; the driver cache check, the progress counters, import and export of the shader record |
| `.github/workflows/boosted.yml` | The job "Translator tests" (`claude/translator-wide` at `0665311`, merged 2026-11-14 into `claude/integration-1115`, as are the rows down to `entry_table.cc`; the full table is in `boosted/notes/translator-wide.md`) |
| `xenia/cpu/ppc/testing/ppc_testing_main.cc`, `testing/ci/**`, `testing/seq_*.s` | The test runner's state dump, self-check counters and `seq_*.s` files; new: the small ARM64 build, its scripts and matrix, seven test files |
| `xenia/cpu/ppc/ppc_emit_control.cc` | `ppc_mcrf_copies_field` (default on since `claude/jit-difftest`); `ppc_bl_inside_function_is_call` (default on: a bl into the function's own range is a call, not a jump to the label) |
| `xenia/cpu/ppc/ppc_emit_control.cc`, `ppc_hir_builder.h`, `.cc`, `ppc_scanner.cc`, `cpu/compiler/translation_stats.h`, `compiler.cc` | `ppc_jump_tables` and `ppc_jump_tables_extend_functions` (default on, `claude/xplus-batch1`): a switch's `bctr` branches to its cases as labels for the targets read from the title's table, any other CTR value takes the indirect jump as before (`PPCHIRBuilder::EmitJumpTable`); the scanner keeps the cases in the function and steps over a table right after the `bctr`; the builder does not translate that table; counters in the stats line. The decoder is the new file `cpu/ppc/ppc_jump_table.cc` |
| `xenia/cpu/hir/opcodes.h`, `hir_builder.h`, `.cc`, `cpu/ppc/ppc_hir_builder.cc` | `CONTEXT_BARRIER_FOR_BRANCH`; `ContextBarrier` takes flags; the per-instruction sync masks; the barriers of branch instructions marked |
| `xenia/cpu/compiler/passes/guest_register_pinning_pass.h`, `.cc` | `RunWide` and `pin_guest_registers_wide`, `_flags`, `_max_int`, `_max_vec` |
| `xenia/cpu/compiler/passes/dead_context_store_pass.*`, `context_constant_pass.*` | New files: `eliminate_dead_context_stores`, `propagate_context_constants` |
| `xenia/cpu/compiler/translation_stats.h`, `compiler.cc`, `compiler_passes.h`, `cpu/ppc/ppc_translator.cc` | The new counters and `SelfCheckMismatches`; the new passes in the pipeline; the translate-ahead queueing |
| `xenia/cpu/backend/a64/a64_emitter.h`, `.cc`, `a64_sequences.cc`, `a64_seq_control.cc`, `a64_seq_util.h` | Masked write-back and reload, 8-bit pins, block counters; fused compare and branch; short branches and the two-attempt loop in `Emit`; linked call literals; the stack fix-up left out or counted; the verify modes |
| `xenia/cpu/backend/a64/a64_code_cache.h`, `.cc`, `a64_function.h` | `LinkCallSites` and the literal list a function carries to it |
| `xenia/cpu/processor.h`, `.cc`, `cpu/entry_table.cc` | The translate-ahead helper, its stop in `~Processor`, the priority boost from the entry table's wait |
| `xenia/config.cc` | `SaveConfig` and `SaveGameConfig` write a `.tmp`, flush (and `fsync` in `SaveConfig`) and rename over the file (asked for by `claude/defaults-config`; applied on `claude/integration-1115`, as are the next two rows) |
| `xenia/gpu/command_processor.cc` | `NoteWaitEvent()` after the read pointer write-back, so a parked busy wait ends with the GPU's progress (asked for by `claude/guest-waits`) |
| `xenia/cpu/backend/a64/a64_emitter.cc` | `a64_guest_memory_order` (default 0): `dmb ishst` before every guest store sequence and `dmb ishld` after every guest load sequence, in `Emit`'s instruction loop (level 1 only since `claude/tso-order`) |
| `xenia/cpu/backend/a64/a64_emitter.cc`, `.h`, `a64_seq_util.h`, `a64_seq_memory.cc`, `a64_seq_vector.cc`, `cpu/compiler/translation_stats.h`, `compiler.cc` | `a64_guest_memory_order = 2` (`claude/tso-order`, default stays 0): guest loads as `LDAPR`, stores as `STLR` through `GuestLdr`/`GuestStr`; a 2, 4 or 8-byte ordered access tests its address and takes the plain instruction with a `dmb` when it is not naturally aligned (LDAPR/STLR fault there); stack-relative and read-only constant accesses plain; 128-bit accesses, `lvlx`/`stvlx` and friends and dcbz with `dmb ishld` after or `dmb ishst` before; level 1 where the host lacks FEAT_LRCPC (`GuestMemoryOrderLevel`); four counters in the TranslationStats line. `boosted/notes/tso-order.md` |
| `xenia/cpu/mmio_handler.cc` | `TryDecodeLoadStore` (AArch64) decodes `LDAPR Wt, [Xn]` and `STLR Wt, [Xn]` like `LDR`/`STR Wt, [Xn]`, so a level 2 guest access to an MMIO range (GPU registers) is emulated (`claude/tso-order`) |
| `xenia/base/exception_handler.cc` | `IsArm64LoadPrefetchStore` reads LDAPR as a load (it sits in the atomic-operation space, which was read as a store); used only where the signal carries no ESR, and on Mac (`claude/tso-order`) |
| `xenia/cpu/backend/backend.h`, `a64/a64_backend.h`, `.cc`, `kernel/guest_scheduler.cc` | `Backend::ClearReservation`, called by `GuestScheduler::SwitchTo` for the thread it dispatches: a `lwarx` reservation does not survive a context switch, as on the console (not behind a setting) |
| `xenia/cpu/aot_translate_measure.cc`, `.h` (new), `cpu/processor.h`, `.cc`, `cpu/cpu_flags.h`, `.cc` | `aot_translate_measure` (default off): after the executable loads, one nice-19 thread translates every .pdata and load-declared function start through `ResolveFunction` and logs progress and a timing and memory summary ("AOT measure:"); stopped on executable unload and in `~Processor` |
| `xenia/cpu/xex_module.cc` | Collects the function starts for `aot_translate_measure` at the end of `Precompile`; stops it at the top of `Unload` |
| `xenia/cpu/backend/code_cache.h`, `code_cache_base.h` | `used_size()`: bytes of the code region handed out so far |
| `xenia/kernel/stall_watchdog.cc`, `.h` (new), `kernel/kernel_state.cc` | `stall_watchdog` (default on, observes only) and `stall_watchdog_seconds` (10): a 1 s host thread writes one `STALL REPORT` when frames present but no guest thread other than the swap thread has made a kernel call for that long; started in `KernelState`'s constructor, stopped first in its destructor |
| `xenia/kernel/util/shim_utils.h`, `kernel/xthread.h` | `X::Trampoline` records every kernel call in the calling thread's 16-entry ring; `XThread::kernel_call_trace_` holds it |
| `xenia/base/mutex.cc` | On Android `gettid()` is bionic's, which does not go through the TLS resolver (asked for by `claude/guest-waits`) |
| `xenia/cpu/xex_module.cc`, `.h` | `xex_code_writable` (default on): a title's code sections are mapped read-write, as on the console; read-only data stays read-only unless `writable_code_segments`. `IsCodeAddress` and the code ranges it reads (`claude/code-writes`; notes in `boosted/notes/code-writes.md`, as are the next rows down to `xboxkrnl_memory.cc`) |
| `xenia/cpu/ppc/ppc_emit_memory.cc`, `ppc_frontend.h`, `.cc` | `icbi` stores its address in `scratch` and calls the `InvalidateCode` builtin (was a no-op) while `icbi_invalidates_code` (default on, defined in `processor.cc`) is set |
| `xenia/cpu/processor.h`, `.cc`, `entry_table.h`, `.cc`, `module.h`, `.cc` | `InvalidateGuestCode`: the page bitmap set in `ResolveFunction`, `EntryTable::TakeOverlapping`, `Module::ForgetFunction` |
| `xenia/cpu/backend/backend.h`, `a64/a64_backend.h`, `.cc`, `a64/a64_code_cache.h`, `code_cache_base.h` | `RetireGuestFunction` (a no-op but on A64): the indirection slot reset (`ResetIndirection`), the linked-call target forgotten (`ForgetLinkTarget`), the old entry patched with a branch to a stub that re-enters the resolve thunk (`PlaceRawCode`, `WriteCode`) |
| `xenia/cpu/compiler/translation_stats.h`, `compiler.cc` | The rewritten-code counters in the translation stats line |
| `xenia/kernel/xboxkrnl/xboxkrnl_memory.cc` | `MmQueryAddressProtect` reports a title's code sections as `PAGE_EXECUTE_READ` (0x20), as the console does |
| `xenia/kernel/xobject.cc`, `.h`, `xevent.cc`, `xsemaphore.cc`, `xmutant.cc`, `xthread.cc` | `signal_stamp()`: a global order of signals, stamped before the host primitive is signalled (event set from unsignalled, pulse, semaphore release, mutant free and abandon, thread end); a wait-all that had to block returns `STATUS_WAIT_0` plus the index of the object signalled last, as the console does (`claude/kernel-faults`, as are the next four rows) |
| `xenia/kernel/xboxkrnl/xboxkrnl_memory.cc` | `MmQueryAddressProtect` reports `PAGE_NOACCESS` for a committed no-access page (was 0); `MmQueryStatistics` counts the virtual heaps' committed pages as used and their reservations as reserved virtual memory |
| `xenia/memory.cc`, `memory.h` | `BaseHeap::committed_page_count()`, kept at every change of a page's commit bit (`AllocFixed`, `Alloc`, `Decommit`, `Release`, `Reset`, `Restore`) |
| `xenia/kernel/xboxkrnl/xboxkrnl_misc.cc`, `kernel/xthread.h` | `KeSaveFloatingPointState`, `KeRestoreFloatingPointState`, `KeSaveVectorUnitState`, `KeRestoreVectorUnitState` (were not implemented): FPRs and FPSCR, v0 to v127 and VSCR into a per-thread area made on first use (`XThread::fpu_vmx_save_area`), after rexglue |
| `xenia/gpu/vulkan/vulkan_command_processor.cc` (`IssueCopy`) | `readback_resolve = uma`: a later resolve of a destination the CPU reads is drained and read at once (its own pixels, not the previous resolve's), as upstream's fast mode with `readback_resolve_sync`; destinations the CPU never reads are not copied; `readback_resolve_sync = false` keeps the old one-behind read (`boosted/notes/gpu-correct.md`) |
| `xenia/gpu/shaders/ucode_program.glsli`, `ucode_program_vertex.glsli`, `ucode_interpreter.vs.glsl`, `ucode_interpreter_stand_in.vs.glsl` | The placeholder vertex interpreters' position `invariant` and their arithmetic `precise`, as the translator's Invariant and NoContraction, so placeholder and real draws of one mesh give the same depth (`boosted/notes/gpu-correct.md`) |
| `xenia/cpu/hir/opcodes.h`, `xenia/cpu/ppc/ppc_emit_memory.cc`, `xenia/cpu/backend/a64/a64_sequences.cc`, `xenia/cpu/compiler/passes/constant_propagation_pass.cc` | `CONVERT_KEEP_NAN`: `lfs`/`stfs` as one flagged conversion on ARM64, the NaN case out of line; not folded as a constant |
| `xenia/cpu/ppc/ppc_emit_fpu.cc`, `xenia/cpu/backend/a64/a64_emitter.cc`, `.h` | `fcmpu`/`fcmpo` store the three ordered compares unmasked on ARM64; the flags cache knows float compares (`MakeFlagsKey`, `A64Emitter::fcmp`) |
| `xenia/cpu/compiler/passes/memory_poll_park_pass.cc` | `TryInstrumentLoop` leaves a loop whose load address moves on every pass (a scan) without a backoff site |
| `xenia/cpu/compiler/passes/preempt_check_injection_pass.cc` | no check at the entry of a function without a call |
| `xenia/cpu/backend/a64/a64_backend.cc`, `.h`, `a64_emitter.cc` | `EmitPreemptYieldThunk`: the slow path of every preemption check in one thunk |
| `xenia/cpu/backend/a64/a64_backend.cc` | `log_return_misses` (default off): `ResolveFunction` counts returns resumed on their landing frame by call site and logs the most frequent every five seconds (`NoteReturnMiss`) |
| `xenia/cpu/backend/a64/a64_emitter.cc`, `.h` | `CallIndirect`: one copy a function of a return that misses the caller's address (`return_miss_label_`) |
| `xenia/cpu/backend/a64/a64_emitter.cc`, `a64_backend.cc`, `a64_code_cache.cc`, `xenia/cpu/ppc/ppc_emit_alu.cc`, `xenia/cpu/compiler/passes/register_allocation_pass.cc`, `guest_register_pinning_pass.cc`, `dead_context_store_pass.cc` | `claude/jit-speed`: eighteen existing translator settings on by default (`boosted/notes/jit-speed.md` section 3) |
| `xenia/cpu/ppc/testing/seq_float_nan_moves.s`, `xenia/cpu/ppc/testing/ci/matrix.txt` | tests for the NaN moves; the "before jit-speed's defaults" line |
| `xenia/cpu/compiler/passes/dead_code_elimination_pass.cc` | `MakeNopRecursive` does not delete an instruction with an effect of its own (`OPCODE_FLAG_VOLATILE`) when its last reader dies: a `lwarx`/`ldarx` whose value is never read kept no reservation, and the `stwcx.` after it always failed (`claude/jit-difftest`, found by the differential test, `boosted/notes/jit-difftest.md`; as are the rows below) |
| `xenia/cpu/ppc/ppc_emit_fpu.cc` | `mtfsfi` takes its immediate from the right four bits (it wrote twice the value); `mtfsf` applies its field mask the right way round (it was mirrored: FM 0x01 wrote the top four bits, not the rounding mode) |
| `xenia/cpu/ppc/ppc_emit_fpu.cc` | `fnmadd`/`fnmadds`/`fnmsub`/`fnmsubs` leave a NaN result un-negated, as PowerPC does (the negation flipped the NaN sign, 439 translator-test failures after the merge) |
| `xenia/cpu/entry_table.h`, `.cc` | `containing_cache_`: `FindWithAddress` keeps its non-empty results by address and clears them on any new, deleted or taken entry (the search walks every entry, and a return-site resume runs it each time: about a quarter of one Gears guest thread) |
| `xenia/cpu/ppc/ppc_emit_alu.cc`, `ppc_hir_builder.cc` | The OE forms write `XER[OV]` and `XER[SO]` (`StoreOverflow`; they wrote neither), and `LoadXER`/`StoreXER` carry SO and OV as well as CA. The OE forms that carry (`addco`, `addmeo`, `addzeo`, `subfco`, `subfeo`, `subfmeo`, `subfzeo`) write `XER[CA]` (they took the "not implemented" path and left it); `sraw` by 32 or more and `srad` by 64 or more set the carry for every negative value (not for the most negative one before) |
| `xenia/cpu/ppc/ppc_emit_altivec.cc` | `vcmpbfp` and `vcmpbfp128`: a NaN operand sets both out-of-bounds bits (only the lower was set); the record form no longer sets `CR6[0]` when every element is out of bounds |
| `xenia/cpu/backend/a64/a64_seq_vector.cc` | `VECTOR_ROTATE_LEFT` uses v2 and v3 only as temporaries: it overwrote v0, where a constant first operand is put, before reading it again (`vrlb`/`vrlh`/`vrlw` of a folded constant were wrong); `VECTOR_DENORMFLUSH` likewise loads a constant operand into v3 |
| `xenia/cpu/ppc/ppc_emit_altivec.cc` | `vmuleub`, `vmuleuh`, `vmulesb`, `vmulesh`, `vmuloub`, `vmulouh`, `vmulosb`, `vmulosh`, `vmhaddshs`, `vmhraddshs`, `vmladduhm`, `vupkhpx`, `vupklpx` implemented, element by element with scalar operations (they were `XEINSTRNOTIMPLEMENTED` and trapped) |
| `xenia/cpu/backend/a64/a64_sequences.cc` | `SHL_V128` and `SHR_V128` load a constant first operand into v3, not v0, which they overwrite before reading the operand again (`vsl`/`vsr` of a folded constant were wrong); the default NaN of the scalar float helpers is positive (`kDefaultNaN64`, `kDefaultNaN32`; it was the x86 pattern with the sign set) |
| `xenia/cpu/compiler/passes/constant_propagation_pass.cc`, `cpu/hir/value.cc` | Folding of vector constants: an insert takes its element size from the part (it was always one byte); an extract takes the element the back ends take (bytes and halfwords are swapped within a word of `vec128_t`; it also read past the vector); a float vector equality compares floats, not bit patterns |
| `xenia/cpu/ppc/testing/ci/CMakeLists.txt` (the fork's), `.github/workflows/jit-difftest.yml` (new), `boosted/difftest/**` (new) | The differential test: the CPU sources are an object library shared by the instruction tests' runner and `xenia-jit-difftest` (built with `-DDT_GEN`); the workflow runs it for 30 minutes on every push to `claude/**` |
| `xenia/cpu/compiler/passes/simplification_pass.cc` | `TransformANDROLORSHLSeq` writes both operands of the AND it rewrites: with the mask in src1 it replaced the mask and kept the rotate (`and` of a constant register with a `rlwinm` result was wrong) |
| `xenia/gpu/vulkan/vulkan_command_processor.cc`, `.h` (`SubmissionSummary`) | The device-loss submission history also gives each submission's placeholder load: placeholder draws, interpreter vertex shader draws and vertices, pixel interpreter draws, those with loops, the largest program and a cost bound (`boosted/notes/gpu-correct.md`, Banjo) |
| `xenia/gpu/vulkan/vulkan_command_processor.cc` (`IssueDraw`), `vulkan_pipeline_cache.cc`, `.h` (`vulkan_placeholder_program_ps_budget`, `kSkipProgramPixelBudget`) | A pixel interpreter placeholder draw that would take its submission past the budget of pixel interpreter work is dropped; Banjo lost the device in a submission of 1040 such draws (`boosted/notes/gpu-correct.md`, Banjo) |
| `xenia/gpu/command_processor.cc`, `.h`, `pm4_command_processor_implement.h`, `gpu_flags.cc`, `.h`, `vulkan/vulkan_command_processor.cc`, `.h` (`FlushDeferredResolveReadbacks`) | `readback_resolve_defer` (default on): with `readback_resolve = uma` and `readback_resolve_sync`, a resolve's wait for the GPU and its copy into guest RAM happen at the next point the guest can see GPU progress (fence, interrupt, memory write, swap, wait on memory, scratch register write-back, end of a command batch), all owed resolves under one wait; the first run split line counts resolve readback waits (`boosted/notes/gpu-correct.md`, Gears fight-start stall) |
| `xenia/ui/vulkan/vulkan_gpu_completion_timeline.cc`, `.h`, `vulkan_presenter.cc`, `xenia/gpu/vulkan/vulkan_command_processor.cc` (`ScopedGpuWaitSite`) | `log_gpu_waits` (default off): each code path that can wait on a host GPU fence is named, and every thread that waited logs once a second which path waited, how often and for how long (`GpuWaits over ...`). Diagnostic only; nothing changes with it off |
| `xenia/ui/vulkan/vulkan_presenter.cc` (final paint pipeline) | Records the swapchain format the final guest output paint pipeline was made for. Upstream left it `UNDEFINED`, so every paint waited for the previous paint on the GPU, destroyed the pipeline and compiled it again; in the Gears fight that cost the GPU command thread 380 to 480 ms of every second (`log_gpu_waits`, "paint pipeline") |
| `xenia/cpu/mmio_handler.cc`, `xenia/cpu/backend/a64/a64_seq_memory.cc` (`MMIOAwareLoad`) | No LDR/LDAPR + REV special case in the MMIO decoder, and `MMIOAwareLoad` swaps a load without a byte swap: both made 32-bit GPU register loads byte-reversed (xenia-edge `2cdfb45`, `d739588`; `boosted/notes/xendroid-plus.md`, as are the rows below) |
| `xenia/kernel/xevent.cc`, `xenia/base/threading_posix.cc` (`PosixCondition<Event>::Pulse`) | A manual-reset set advances the pulse epoch; a host event's pulse bumps a count instead of signal, sleep 10 us, reset (xenia-edge `921c5d3`, `803823b`) |
| `xenia/cpu/backend/a64/a64_seq_memory.cc` (`EmitNativeStoreConditional`), `a64_backend.cc` (`StoreIfUnchanged`) | `lwarx` records its granule's generation; `stwcx.` checks word and generation inside one ldaxr/stlxr window (ABA); the native path only with FEAT_LSE (Xendroid+ `3a76eef78`, `bfecd7ce2`, AGPL-3.0) |
| `xenia/gpu/shader.h`, `shader_translator.cc`, `spirv_shader_translator.cc` | `is_translated_` and `is_valid_` atomic, published last with release (Xendroid+ `01d57d4ed`, AGPL-3.0) |
| `xenia/gpu/vulkan/vulkan_texture_cache.cc` (`MarkResolveDestWritten`) | An in-pass resolve destination is marked used (Xendroid+ `31cab647c`, AGPL-3.0) |
| `xenia/gpu/texture_cache.cc`, `.h`, `vulkan/vulkan_texture_cache.cc`, `.h` (`GetNullImageView`) | An invalid fetch keeps its swizzle's constant components; null views with constant 1s (Xendroid+ `4bc9274d0`, AGPL-3.0) |
| `xenia/base/threading_posix.cc` (`QueueUserCallback`, `signal_handler`) | No global slot for an alert's target: the handler uses `current_thread_` (Xendroid+ `a13ad8e12`, AGPL-3.0) |
| `xenia/cpu/backend/a64/a64_sequences.cc` (`EmulatePow2`, `EmulateLog2`) | Denormals flushed as VMX does (Xendroid+ `2c304e1fb`, AGPL-3.0) |
| `xenia/cpu/processor.cc`, `.h`, `backend/a64/a64_backend.cc`, `.h` (`ResolveFunction`, `A64BackendContext::resolve_cache`) | `a64_resolve_cache` (default on): each guest thread keeps the answers to `ResolveFunction`'s non-local return lookups (which translated function holds a return site, and the site's host address) in a 1024-entry cache, valid while `Processor::code_generation()` is unchanged; the processor bumps it whenever a module, function or entry is added, removed or retired. A hit takes no global lock: in the Gears fight about 18,000 non-local returns a second each took it twice (`LookupModule`, `FindWithAddress`), a third of the main guest thread's off-CPU time |
| `xenia/cpu/backend/a64/a64_backend.cc`, `.h`, `a64_emitter.cc` (`log_resolve_calls`) | `log_resolve_calls` (default off): once a second, how many `ResolveFunction` calls landed in a live frame, went the general way or were answered from the cache, and the eight most frequent (function whose return missed, target, landing function). Functions translated with it on store their address in `A64BackendContext::return_miss_from` before a return miss |
| `xenia/base/clock.cc`, `.h`, `clock_posix.cc`, `xenia/gpu/vulkan/vulkan_command_processor.cc` (`FirstRunNowNs`) (`clock_lockfree_counter`) | `clock_lockfree_counter` (default on, ARM64): the guest clock (`mftb`, `KeQueryPerformanceCounter`, system time) is computed from `CNTVCT_EL0` against an anchor published by a sequence number, with no lock and no system call (upstream: `clock_gettime` and one mutex for every thread); `QueryHostTickCount`/`QueryHostTickFrequency` and `QueryHostUptimeMillis` read the counter too, and so does the GPU thread's per-draw first-run timer (two `steady_clock` reads a draw with `shader_profiling` on) |
| `xenia/gpu/vulkan/vulkan_command_processor.cc` (`IssueDraw`) | No global lock held around the vertex buffer `RequestRange` loop: `RequestRange` already checks the valid bits without the lock and locks only to upload. The hoisted lock made the GPU command thread wait for guest CPU threads on every draw (about 10% of its time in the Gears fight, `boosted/notes/present-thread.md`) |
| `xenia/gpu/command_processor.cc`, `.h` (`zpd_slot_report_handles_`) | `GetPendingZPDSlot` looks only at the reports made for that slot (an index by slot base, pruned as it is read) instead of scanning every live occlusion report on each BEGIN |
| `xenia/ui/vulkan/vulkan_presenter.cc`, `.h` (`PresentThread`, `vulkan_present_thread`, default on) | `vkQueuePresentKHR` runs on a thread of its own, one present at a time; the painting thread waits for it before the next acquire or any swapchain retirement and handles its result one frame late. On Android the present's `queueBuffer` (a binder call to SurfaceFlinger and the EGL throttle) cost the GPU command thread about 4% in the Gears fight (`boosted/notes/present-thread.md`) |
| `xenia/gpu/command_processor.cc` (`LookAheadRange`) | The look-ahead walk of the primary ring wraps its index with a mask (the ring is a power of two in size) instead of a division per word read; the walk is 2.2% of the GPU command thread in the Gears fight |
| `xenia/ui/vulkan/vulkan_presenter.cc`, `.h` (`PresentThread::Wait`) | `Wait` reports whether a present happened since the last wait; a paint with no present behind it returns `kPresentedSuboptimal`, not `kPresented`. Before, the first paint after a reconnect counted as optimal and Android's always-suboptimal rotated swapchain was then recreated every frame (6,000 to 13,000 times a session on builds 204 to 216; 2 on build 218) |
| `xenia/kernel/kernel_flags.cc`, `xenia/base/cvar.h` (`kLastCommittedUpdateDate`), `assets/config/default_config.toml`, `app/.../settings/SettingsSchema.kt` | `guest_scheduler` off by default (2026-12-04): one host thread per guest thread, as upstream. A config update (`UPDATE_from_bool`, 2026-12-04 21:00) turns it off in saved configs that still hold the old default `true` |
| `xenia/cpu/ppc/ppc_hir_builder.cc` | `ppc_msr_no_barrier` (default on, `claude/translator-lean`): no context barrier before `mfmsr`, `mtmsr`, `mtmsrd` (`NeedsContextBarrier`); `sc` and the branches keep theirs. `boosted/notes/translator-lean.md`, as are the rows below |
| `xenia/cpu/backend/a64/a64_emitter.cc`, `.h` | `a64_short_local_branches`: any label of the function may take the short branch, not only blocks; `Emit`'s retry loop has three attempts (the middle one with the bit tests long; `a64_short_branches_test_bit_test_retry` forces it); a refused short branch is retried without an error in the log; `a64_short_branches_stop_early` ends an attempt as soon as its code passes what a short branch it used is certain to reach (`AttemptCannotBePlaced`; `a64_short_branches_test_stop_early` makes it stop at 64 bytes for the tests) |
| `xenia/cpu/backend/a64/a64_emitter.cc`, `.h` | `a64_fpcr_planned_loop_entry`: `PredictBlockFpcrMode`, the planned loop heads in `Emit`, `EmitFpcrSwitch`, `PrepareFpcrForBranch` in every branch shadow (an unconditional `b` shadow added); `a64_fpcr_known_block_entry` on by default; `EmitPreemptCheck` puts the VMX mode back after a yield |
| `xenia/cpu/backend/a64/a64_emitter.cc`, `.h`, `a64_seq_util.h` | `a64_v128_literal_pool`: `LoadV128Literal`, the function's 128-bit constants after its call literals; `LoadV128Const` takes them before building a constant in a general register |
| `xenia/cpu/backend/a64/a64_seq_util.h`, `a64_seq_memory.cc`, `a64_emitter.cc` | `GuestAddress`, `ComputeGuestAddress`, `WithGuestPtr`: `[membase, wN, uxtw]` instead of `mov w0, wN` (`a64_fold_address_extend`); `GuestOrderedAccess`: the unaligned path in the tail code (`a64_ordered_access_out_of_line`) and a constant address's alignment known (`a64_ordered_access_constant_alignment`) |
| `xenia/cpu/backend/a64/a64_seq_vector.cc` | `PERMUTE_V128`: a constant control's TBL indices worked out when translated (`a64_permute_constant_control`) |
| `xenia/ui/vulkan/vulkan_device.cc`, `.h`, `xenia/gpu/vulkan/vulkan_render_target_cache.cc`, `.h`, `vulkan_command_processor.cc`, `.h`, `xenia/ui/vulkan/vulkan_instance.cc` (`turnip_msaa_passes`, `turnip_autotune_algo`, `turnip_autotune_flags`, `Properties::adrenoGeneration`) | Tiled (GMEM) rendering for every Adreno on Turnip, opt-in with `turnip_debug = ''`: the Adreno generation is read once from Vulkan's `deviceID` (the chip id, one table line per family, `kAdrenoChipFamilies`), and `turnip_msaa_passes = 'auto'` keeps multisampled passes in sysmem on a8xx and unknown generations (`kTurnipMsaaGenerationPolicies`) with one execution-only pipeline barrier right after each such pass begins (`DRAW_INDIRECT` to `BOTTOM_OF_PIPE`, no access bits), which Turnip reads as "Non-framebuffer-space barrier"; render pass objects get the matching self-dependency. Nothing is recorded on other drivers or with `sysmem` in `TU_DEBUG`. The two autotune strings set `TU_AUTOTUNE_ALGO` and `TU_AUTOTUNE_FLAGS` next to `TU_DEBUG`. `VkFrameSync` gains `rp_sysmem_pinned` (`boosted/notes/gpu-tiled.md`) |
| `xenia/base/memory.h`, `memory.cc`, `memory_posix.cc`, `xenia/memory.cc`, `cpu/backend/code_cache_base.h`, `cpu/ppc/testing/ppc_testing_main.cc` | `UniqueFileMappingName` (the prefix, the process ID and a count) names the files behind guest memory and the code cache, which were named after the host tick count and shared by processes that read the same count; on POSIX `CreateFileMappingHandle` creates with `O_EXCL` (a name left by a dead process is replaced); the test runner checks at start that two mappings under one name do not share pages (`CheckFileMappingsArePrivate`) |

## Taking a newer hakuX

```
git remote add hakux https://github.com/rfandango/hakuX.git   # once
git fetch hakux master
git merge hakux/master
```

Conflicts can only come from the hakuX files above (fourteen with the
settings' tabs and the look). If hakuX's native
dependencies changed (`android/README.md`'s table), update
`boosted/tools/fetch-native-deps.sh` to match.

## Taking a newer XenDroid

```
git subtree pull --prefix=x360 https://github.com/rfandango/XenDroid main --squash
python3 boosted/tools/sync-x360-gitmodules.py     # if x360/.gitmodules changed
git submodule update --init --recursive --depth 1 -- x360
```

Then compare XenDroid's own Gradle files with the two modules in
`boosted/android/`: a dependency, an asset directory or a native build flag
that upstream added to `x360/app/build.gradle` or
`x360/emulator-core/build.gradle` has to be added there too, and an activity
or permission added to `x360/app/src/main/AndroidManifest.xml` has to be
added to `boosted/android/x360-ui/src/main/AndroidManifest.xml`.

If upstream adopts hakuX's adrenotools patch itself, the subtree pull will
conflict in `third_party/libadrenotools`: take upstream's.

## One settings screen, one look

hakuX's settings screen has three tabs (`boosted/SettingsTabs.kt`):

- **Global**: what both consoles share or both have one of. Games folders
  and "All files access", each console's controls, the app's theme, each
  console's GPU driver, updates, logs.
- **Xbox**: hakuX's emulation settings.
- **Xbox 360**: every setting of the 360 core's schema, drawn in hakuX's
  rows by `x360/app/.../ui/settings/HostSettingsPane.kt` through
  `HostApp.Settings`. The rows read and write through XenDroid's own
  `SettingsViewModel` and `SettingsRepository`: the same config file, the
  same flush on pause. XenDroid's `SettingsScreen.kt`, `SettingRows.kt` and
  `SettingsSchema.kt` are as upstream has them; the per-game editor and
  the other screens of the 360 side (patches, content, profiles, key map,
  touch controls, about) are still XenDroid's files, shown one at a time
  (`HostApp.show`).

The look is defined once, in `x360/app/.../ui/theme/HostTheme.kt`
(`SharedLook`: colours, shapes, type, the focus ring). It lives on the 360
side because the 360's screens and its in-game menu run without hakuX's
classes (the game is in its own process); hakuX's `HakuXTheme` calls it
through `boosted/Look.kt`. Change the look there and both sides change.

## What is still two

The library is one and the settings screen is one (above). Each core keeps
its own settings store, per-game settings format, data directory, controls
and driver choice: the two cores share no code, and a setting of one means
nothing to the other. The settings' Global tab therefore shows two rows
where each console has its own of a thing (controls, GPU driver), under the
console's name.
