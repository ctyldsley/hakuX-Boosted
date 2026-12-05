# GPU tiled: GMEM for single-sample passes, sysmem for multisampled ones

Branch `claude/gpu-tiled`, from `claude/xplus-batch1` at `8f3e586`. Not run
on a device. Everything here is off by default: a config without the new
lines behaves exactly as before.

## In short

Today every pass renders in sysmem (`turnip_debug = 'sysmem'`), because
multisampled passes in GMEM hang the Adreno 830
(`x360/docs/a830-gmem-msaa-plan.md`). Turnip decides GMEM or sysmem per
render pass instance, and one thing an application can do inside a pass
turns GMEM off for that pass alone: a pipeline barrier whose stages are not
all framebuffer-space stages. With `vulkan_msaa_passes_force_sysmem = true`
and `turnip_debug = ''`, every pass into a multisampled framebuffer records
one such barrier (no access bits, so no flush and no wait: no GPU commands),
and Turnip's autotuner chooses for every other pass.

Turn it on:

```toml
[Vulkan]
turnip_debug = ''
vulkan_msaa_passes_force_sysmem = true
```

Optional, with it (both empty by default, which leaves the driver's own
defaults):

```toml
[Vulkan]
turnip_autotune_algo = 'profiled'      # or 'bandwidth' (driver default), 'profiled_imm', 'prefer_gmem', 'prefer_sysmem'
turnip_autotune_flags = 'tune_small'   # comma-separated: 'big_gmem', 'tune_small', 'preempt_optimize'
```

What to expect in Gears: the 2x MSAA main scene (8.0 of 12.8 ms of
render-pass time in the fight) stays in sysmem by design, so the gain is
bounded by the single-sample passes (about 4.8 ms, of which the 23 passes
into the 1280x2048 target are 3.0 ms). A gain of 1 to 2 ms is the hopeful
case; no gain, or a loss, is possible (see Risks). The device runs below
decide it.

## How Turnip picks GMEM or sysmem (bundled driver)

The bundled driver is Turnip_Gen8_V39 (sha256 `572e415c...0654d`,
`boosted/drivers/turnip.lock.json`); its library reports
`Mesa 27.0.0-devel (git-2648b2059f)`. Read from Mesa at `2648b2059f`,
`src/freedreno/vulkan/`. Line numbers are at that commit.

**When.** At the end of each render pass instance (`vkCmdEndRenderPass` or
`vkCmdEndRendering`) Turnip calls `use_sysmem_rendering()`
(`tu_cmd_buffer.cc:1419`). The draws were recorded into a separate stream,
so the choice is made with the whole pass known, and a barrier anywhere in
the pass counts. The checks, in order, first match wins:

| Line | Check | Result |
|---|---|---|
| 1423 | `TU_DEBUG` has `sysmem` | sysmem, every pass (today's config) |
| 1429 | `!tiling->possible`: the attachments do not fit GMEM | sysmem |
| 1435 to 1447 | render area empty | sysmem |
| 1449 | a tessellation pipeline was bound in the pass (`rp.has_tess`) | sysmem |
| 1454 | `rp.disable_gmem` (below) | sysmem |
| 1462 | transform feedback used and hardware binning not possible | sysmem |
| 1471 | primitives-generated query and binning not possible | sysmem |
| 1479 | `TU_DEBUG` has `gmem` | GMEM, every pass reaching here |
| 1485 | too many tiles and binning not possible | sysmem |
| 1491 | `autotune->get_optimal_mode()` | the autotuner's choice |

**`rp.disable_gmem`** is set for the current render pass instance by:

- binding a pipeline whose `feedback_loop_may_involve_textures` is set
  (`tu_cmd_buffer.cc:5575` to 5596, from `:5659`): an attachment feedback
  loop pipeline;
- `MESA_VK_DYNAMIC_ATTACHMENT_FEEDBACK_LOOP_ENABLE` set at a draw
  (`:8796` to 8804);
- **a pipeline barrier inside the pass whose source or destination stages
  are not all framebuffer-space** (`tu_barrier`, `:10644` to 10678, reason
  "Non-framebuffer-space barrier"). Framebuffer-space means
  `FRAGMENT_SHADER`, `EARLY_FRAGMENT_TESTS`, `LATE_FRAGMENT_TESTS`,
  `COLOR_ATTACHMENT_OUTPUT`. The stages are sanitised first
  (`sanitize_src_stage` `:6158`, `sanitize_dst_stage` `:6176`):
  `TOP_OF_PIPE` is dropped from the source, `BOTTOM_OF_PIPE` from the
  destination, so a `TOP_OF_PIPE` to `BOTTOM_OF_PIPE` barrier is empty and
  does not trip it. Upstream `df878477` (2026-08-13, "Fix gmem not being
  disabled for some non-fb-space stages with sync2") is in this build;
- conditional rendering with the a630 `predicated_binning_quirk`
  (`:10801`), not this GPU.

**Render pass objects** (`tu_pass.cc:23`, `tu_render_pass_add_subpass_dep`):
a dependency from a subpass to itself is ignored at creation (`:36`), and a
non-framebuffer-local dependency between two different subpasses zeroes
`gmem_pixels` (`:93`), which makes tiling impossible for every instance of
that render pass. Xenia's passes have one subpass, so this never applies
today.

**The autotuner** (`tu_autotune.cc:1788`, `get_optimal_mode`), in order:

- a pass using `SINGLE_PRIM_MODE`, a fragment density map or MSRTSS: GMEM;
- the default when it cannot decide is **sysmem** (`:1833`);
- fewer than 5 draws in the pass: sysmem, "Too few draws to tune" (`:1855`
  to 1863), unless `TU_AUTOTUNE_FLAGS=tune_small`;
- `big_gmem` and 10 or more draws: GMEM; `prefer_gmem` / `prefer_sysmem`:
  that mode (`:1873` to 1886);
- `profiled` / `profiled_imm`: measures both modes for each pass (hashed by
  its attachments and draws) and keeps the faster;
- `bandwidth`, the default (`:1025`): render-area pixels times the pass's
  per-pixel load and store bytes, plus an estimate of the draws' bytes from
  samples passed, against the same in GMEM times 1.1; sysmem when not more.

`TU_AUTOTUNE_ALGO` and `TU_AUTOTUNE_FLAGS` are read once per process with
`os_get_option` (`getenv` first, then Android properties;
`tu_autotune.cc:270` to 325), like `TU_DEBUG`, which this app already sets
before loading the driver.

There is no per-pass or per-sample-count switch in the driver: `TU_DEBUG`'s
`sysmem` and `gmem` (`tu_util.cc:25`) and the autotuner settings are global.

## Which condition to trigger, and why the barrier

| Condition | What Xenia would have to do | Cost | Verdict |
|---|---|---|---|
| `TU_DEBUG=sysmem` | already does | every pass sysmem | today's state |
| Tiling impossible | a second subpass with a non-local dependency | all pipelines change (subpass index), passes restructured | no |
| Tessellation in the pass | bind a tessellation pipeline in every MSAA pass | a dummy pipeline bind and draw | no |
| Feedback loop pipeline | build every MSAA pipeline with `VK_EXT_attachment_feedback_loop_layout` | twice the pipelines, layout changes | no |
| Dynamic feedback loop enable | `VK_EXT_attachment_feedback_loop_dynamic_state` plus the layout | extension and layout changes | no |
| XFB / primitives-generated query | a query in every MSAA pass, and only applies without binning | not reliable | no |
| **Non-framebuffer-space barrier** | **one `vkCmdPipelineBarrier` after the pass begins** | **no GPU commands** | **chosen** |

Why it costs nothing: the barrier has `srcStageMask = DRAW_INDIRECT`,
`dstStageMask = BOTTOM_OF_PIPE`, one `VkMemoryBarrier` with no access bits.
`DRAW_INDIRECT` maps to Turnip's earliest stage (`vk2tu_single_stage`,
`TU_STAGE_BV_CP`), `BOTTOM_OF_PIPE` sanitises to no destination stage
(`TU_STAGE_BOTTOM`), so `tu_flush_for_stage` has nothing to wait for, and no
access bits means no cache flush or invalidate. It is not in the
`ubwc_coherency_quirk` stage list. One memory barrier rather than none,
because Mesa's `vk_common_CmdPipelineBarrier` (`vk_synchronization.c`)
carries the stage masks only inside the barriers it converts: with no
barriers, Turnip sees no stages.

Validity:

- **Render pass objects** (`vulkan_dynamic_rendering = false`): a barrier
  inside a pass needs a self-dependency on the subpass whose scopes contain
  it. The render pass gets exactly that dependency (same stages, no access,
  no `BY_REGION`): valid Vulkan, since `DRAW_INDIRECT` is logically earlier
  than `BOTTOM_OF_PIPE` and neither is a framebuffer-space stage. Every key
  with the same sample count gets the same dependencies, so render pass
  compatibility with the pipelines is unchanged.
- **Dynamic rendering** (`vulkan_dynamic_rendering = true`, the bench
  config): a barrier with non-framebuffer-space stages inside
  `vkCmdBeginRendering` is outside the spec
  (`VUID-vkCmdPipelineBarrier-srcStageMask-09556`). Turnip handles it the
  same way as in a render pass object (`cmd->state.pass` points at its
  dynamic pass), which is why the option is gated to Turnip
  (`VkPhysicalDeviceDriverProperties::driverID == VK_DRIVER_ID_MESA_TURNIP`).
  A validation layer would report it (`vulkan_validation = 0` in every
  bench config).

## Cleaner routes, weighed

- **A Turnip that fixes the hang.** Upstream up to `2648b2059f` has no
  commit that names the a8xx multisampled GMEM hang. It does have a8xx GMEM
  work dated after XenDroid's August analysis (which was on `mesa-tu8
  gen8-merge-upstream`, a Blue Dragon capture on an Odin 3): `99200197`,
  `10b1ef46`, `cc1cf17c` (2026-09-14, `SUBPASS(_SLICE)_FENCE` for GMEM
  invalidation and by-region dependencies), `2061a5ee` (2026-08-19, A830v1
  chip id). Every device run in this fork has used `turnip_debug =
  'sysmem'`, so GMEM has never run on V39 here. Whether V39 still hangs is
  one device run (arm A6 below). If it does not hang, the pin is not needed
  and the better change is `turnip_debug = ''` on its own.
- **A per-pass control in the driver.** There is none in this build. A
  patched Turnip could route multisampled passes to sysmem inside the driver
  (XenDroid's diagnostic build had such an arm), but that means building and
  shipping a driver fork. The barrier gets the same per-pass effect from the
  stock driver.
- **No MSAA, everything tiled.** A title's "Disable MSAA" patch, where one
  exists, makes every pass single-sample. It changes image quality and is
  per title; separate from this.

## The change

- `vulkan_msaa_passes_force_sysmem` (bool, `[Vulkan]`, default false,
  `vulkan_render_target_cache.cc`). Decided once in
  `VulkanRenderTargetCache::Initialize`: on only if the cvar is set, the
  driver is Turnip, and `turnip_debug` has no `sysmem` (with `sysmem` every
  pass is sysmem already, and leaving the barrier out keeps that config
  byte-for-byte as before). Each case logs one line.
- A multisampled framebuffer (render pass key's sample count above 1,
  including a multisampled key with no attachments) is created with
  `Framebuffer::keep_in_sysmem`. Every begin of a pass into it, in both
  `SubmitBarriersAndEnterRenderTargetCacheRenderPass` overloads (render pass
  object and dynamic rendering, guest draws and ownership transfers, and the
  re-begins after a mid-frame submission or an occlusion query split),
  records the barrier right after the begin (`PinRenderPassToSysmemIfNeeded`).
- Render pass objects for multisampled keys get the matching
  self-dependency.
- `turnip_autotune_algo`, `turnip_autotune_flags` (strings, `[Vulkan]`,
  default empty, `vulkan_instance.cc`): set `TU_AUTOTUNE_ALGO` and
  `TU_AUTOTUNE_FLAGS` before the driver loads, next to `TU_DEBUG`.
  Android only, like `turnip_debug`.

Log lines (`xe.log`):

- `vulkan_msaa_passes_force_sysmem: on. Multisampled render passes carry a
  pipeline barrier ... (dynamic rendering)`, or `not applied, turnip_debug
  has 'sysmem' ...`, or `not applied, the driver is not Turnip ...`.
- `Set TU_AUTOTUNE_ALGO=... for the Turnip Vulkan driver` (and `_FLAGS`).
- `vulkan_msaa_passes_force_sysmem: first multisampled render pass kept in
  sysmem (WxH host pixels)`, once.
- The once-per-format MSAA line becomes an info line saying the passes are
  kept in sysmem (it was a warning that tiled MSAA hangs).
- `VkFrameSync: ... rp_sysmem_pinned=N` at the end of the existing line:
  pinned pass begins per frame. Added after `draws=`, so
  `tools/gpu-window.py`'s pattern still matches.

## Risks

- **Spec.** In dynamic rendering the barrier is outside the Vulkan spec. It
  works by reading Turnip's source, not by contract; a later Turnip could
  ignore it (then multisampled passes go to the autotuner, and may hang) or
  reject it. Arm A5 runs the spec-valid render pass object path.
- **Mode switches.** Alternating sysmem and GMEM passes makes Turnip switch
  the CCU between its sysmem and GMEM layouts, with a flush and wait at each
  switch. XenDroid measured "MSAA to sysmem" slower than all-sysmem on Blue
  Dragon (`x360/docs/a830-gmem-msaa-plan.md`, opening paragraph). Gears
  interleaves the 2x MSAA scene with single-sample passes, so this can eat
  the gain.
- **Full-height load and store.** Host render targets span the EDRAM range
  for their pitch (1280x2048 in Gears). With `render_area_dirty_extent =
  false`, a pass that goes to GMEM loads and stores its whole render area.
  The `bandwidth` autotuner counts that and will often keep such passes in
  sysmem anyway; arm A2 shrinks the area to what was drawn.
- **Correctness of single-sample GMEM passes** in this emulator is untested
  on V39 (XenDroid saw one 1280x2048 single-sample GMEM pass run fine). No
  pass here uses an attachment feedback loop, so GMEM should be correct; the
  screenshots decide.
- **The trigger is about multisampling only.** If some single-sample pass
  also hangs in GMEM on V39, this does not cover it.
- **The hang itself.** If the barrier were ignored, the result is the known
  hang, not silent corruption: watch for it in every GMEM arm.

## Device test plan

All runs on the Y700 with the build from this branch. Arm configs are made
from `device-logs/y700/cfg/bench-lean-nosched.toml` and differ from it only
in the lines listed (they are in `device-logs/y700/cfg/`, made with `sed`):

| Arm | Config | Lines changed from bench-lean-nosched |
|---|---|---|
| A0 | `bench-lean-nosched.toml` | none: today, all sysmem |
| A1 | `gpu-tiled-a1.toml` | `turnip_debug = ''`, `vulkan_msaa_passes_force_sysmem = true` |
| A2 | `gpu-tiled-a2.toml` | A1 plus `render_area_dirty_extent = true` |
| A3 | `gpu-tiled-a3.toml` | A1 plus `turnip_autotune_algo = 'profiled'` |
| A4 | `gpu-tiled-a4.toml` | A1 plus `turnip_autotune_algo = 'prefer_gmem'`, `turnip_autotune_flags = 'tune_small'` (every single-sample pass tiled: the safety and correctness test) |
| A5 | `gpu-tiled-a5.toml` | A1 plus `vulkan_dynamic_rendering = false` (the spec-valid path) |
| A6 | `gpu-tiled-a6.toml` | `turnip_debug = ''` only, no pin: does V39 still hang on tiled MSAA? Run last |

Order: A0, A1, A4, then A2, A3 and A5 by what A1 shows, A6 last.

**Gears fight** (baseline 16.0 to 17.2 ms GPU per frame in A0):

```bash
CFG=C:/Users/ctyld/Desktop/HakuX/device-logs/y700/cfg/gpu-tiled-a1.toml bash C:/Users/ctyld/Desktop/HakuX/tools/gears-bench.sh gt-a1
python C:/Users/ctyld/Desktop/HakuX/tools/gpu-window.py C:/Users/ctyld/Desktop/HakuX/device-logs/run148/gt-a1/xe-run.log 180 203
```

Same for each arm with its config and label. Run A0 in the same session
for a fresh baseline. Read, from the fight window of `xe-run.log`:

- `gpu-window.py`: GPU ms per frame. The goal is below the A0 figure.
- `perf-fight.txt` and `stutter.txt` (written by `gears-bench.sh`): fps and
  frame spikes.
- `VkFrameSync` lines: `rp_sysmem_pinned` should match the passes a frame
  of the 2x MSAA buckets in `VkPassTime` (guest draws and `xfer` into them;
  about 10 a frame in the fight); 0 in A0 and A6.
- `VkPassTime` lines: the 2x MSAA 1280x1024 bucket should stay near A0's
  8.0 ms in A1 to A5; the single-sample buckets (1280x2048 and smaller) are
  where a gain shows.
- The startup lines listed under "The change" (cvar on, autotune set, first
  pin).
- `end-profile.png` and the run's screenshots against A0: no missing or
  garbled geometry, shadows, post effects or HUD.

**Black Ops menu** (`tools/bo-menu.sh`), A0, A1 and the best arm:

```bash
bash C:/Users/ctyld/Desktop/HakuX/tools/bo-menu.sh bo-gt-a1 C:/Users/ctyld/Desktop/HakuX/device-logs/y700/cfg/gpu-tiled-a1.toml
python C:/Users/ctyld/Desktop/HakuX/tools/gpu-window.py C:/Users/ctyld/Desktop/HakuX/device-logs/run148/bo-gt-a1/xe.log 110 200
```

The script prints intro and menu fps; compare the menu screenshots
(every 10 s) with A0. If Black Ops makes no multisampled targets (no
"multisampled render targets" line), A1 there is plain GMEM with the
autotuner and tests single-sample correctness on its own.

**What a hang looks like.** In `xe.log`:

- `VK_ERROR_DEVICE_LOST - GPU crashed or hung. ...` from a queue submit, or
  `VulkanCommandProcessor: device lost observed in submission-check -
  awaiting submission N, current ..., completed ...` followed by the recent
  submissions list, or `VulkanGPUCompletionTimeline[...]: DEVICE_LOST
  waiting on ...` / `DEVICE_LOST polling fence ...`;
- a `VK_EXT_device_fault: "..."` line if the driver gives a description;
- or no error at all: `VkFrameSync` lines stop, the frame counter freezes
  and the screenshots repeat while the process is alive.

In `logcat`: the kgsl timestamp wait failing with `EPROTO` (71) then
`EDEADLK` (35), the app aborting (`SIGABRT`) on the `GPU Commands` thread,
and HWUI's "Timeout (500ms) exceeded waiting for buffer fence" from the
compositor. `dmesg` (root only) shows `adreno-gen8-gmu: MISC: GPU hang
detected`. XenDroid saw the multisampled GMEM hang within about 400 ms of
the first such pass, every run; in Gears that is the first fight frame,
so A6 either hangs at once or V39 has fixed it.

## Upstream files changed (each change marked `hakuX-Boosted`)

- `xenia/gpu/vulkan/vulkan_render_target_cache.h`: `Framebuffer::keep_in_sysmem`
  and its constructor argument; `kSysmemPinSrcStageMask`,
  `kSysmemPinDstStageMask`, `msaa_passes_force_sysmem()`; the member.
- `xenia/gpu/vulkan/vulkan_render_target_cache.cc`: the cvar; `Initialize`
  (the decision and its log lines); `GetHostRenderTargetsRenderPass` (the
  self-dependency); `CreateRenderTarget` (the MSAA log line);
  `GetHostRenderTargetsFramebuffer` (`keep_in_sysmem`).
- `xenia/gpu/vulkan/vulkan_command_processor.h`: `PinRenderPassToSysmemIfNeeded`,
  `VkFrameSyncStats::render_pass_begins_sysmem_pinned`.
- `xenia/gpu/vulkan/vulkan_command_processor.cc`: both
  `SubmitBarriersAndEnterRenderTargetCacheRenderPass` overloads,
  `PinRenderPassToSysmemIfNeeded`, the `VkFrameSync` line.
- `xenia/ui/vulkan/vulkan_instance.cc`: `turnip_autotune_algo`,
  `turnip_autotune_flags` and their `setenv`.

## For `boosted/HANDOFF.md` (not edited here)

> - **`claude/gpu-tiled`** (from `claude/xplus-batch1` at `8f3e586`, not
>   run): tiled (GMEM) rendering for every pass but the multisampled ones,
>   all off by default. `turnip_debug = ''` with
>   `vulkan_msaa_passes_force_sysmem = true` keeps each multisampled pass in
>   sysmem with an in-pass barrier Turnip reads as "Non-framebuffer-space
>   barrier" and lets its autotuner choose for the rest;
>   `turnip_autotune_algo` / `turnip_autotune_flags` set the autotuner.
>   Arms A0 to A6 in `boosted/notes/gpu-tiled.md` (configs in
>   `device-logs/y700/cfg/gpu-tiled-a*.toml`); A6 is the first GMEM run of
>   the V39 driver with multisampling and may hang.
