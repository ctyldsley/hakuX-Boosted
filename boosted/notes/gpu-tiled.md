# GPU tiled: GMEM on every Adreno, multisampled passes in sysmem where they hang

Branch `claude/gpu-tiled`, from `claude/xplus-batch1` at `8f3e586`. Not run
on a device. The shipped default (`turnip_debug = 'sysmem'`) is unchanged,
and so is every config that keeps it: tiled rendering stays opt-in.

## In short

Today the shipped default forces every pass into sysmem on every Adreno
(`turnip_debug = "sysmem"`: `x360/emulator-core/src/main/assets/config/default_config.toml`
line 327, `x360/app/src/main/java/xendroid/compose/settings/SettingsSchema.kt`
line 39), because multisampled passes in GMEM hang the Adreno 830
(`x360/docs/a830-gmem-msaa-plan.md`). So every a6xx, a7xx and a8xx user on
the bundled Turnip pays the untiled cost.

Turnip decides GMEM or sysmem per render pass instance, and one thing an
application can do inside a pass turns GMEM off for that pass alone: a
pipeline barrier whose stages are not all framebuffer-space stages. This
branch decides per pass from what the pass is (multisampled or not) and per
Adreno generation from evidence:

- the GPU's generation is read once, at device creation, from Vulkan's
  `deviceID` (Turnip reports the chip id there), with one table entry per
  chip family (`VulkanDevice::AdrenoGenerationFromDeviceId`);
- `turnip_msaa_passes = 'auto'` (the default) keeps multisampled passes in
  sysmem on a8xx and on any Adreno whose generation the table does not know,
  and leaves them to Turnip on a6xx and a7xx. Single-sample passes are
  Turnip's choice everywhere;
- a pass kept in sysmem records one barrier right after it begins (no access
  bits, so no flush and no wait: no GPU commands);
- nothing new happens unless the driver is Turnip and `TU_DEBUG` has no
  `sysmem`. Qualcomm's own driver and every other GPU record nothing new.

Turn it on (any Adreno, bundled Turnip):

```toml
[Vulkan]
turnip_debug = ''
```

`turnip_msaa_passes = 'auto'` is the default and need not be written. The
other values are for testing: `'sysmem'` keeps multisampled passes in
sysmem on every Adreno, `'autotune'` leaves them to Turnip on every Adreno
(hangs the Adreno 830).

Optional, Turnip's autotuner (both empty by default, which leaves the
driver's own defaults):

```toml
[Vulkan]
turnip_autotune_algo = 'profiled'      # or 'bandwidth' (driver default), 'profiled_imm', 'prefer_gmem', 'prefer_sysmem'
turnip_autotune_flags = 'tune_small'   # comma-separated: 'big_gmem', 'tune_small', 'preempt_optimize'
```

What to expect in Gears on the Y700 (a8xx): the 2x MSAA main scene (8.0 of
12.8 ms of render-pass time in the fight) stays in sysmem, so the gain is
bounded by the single-sample passes (about 4.8 ms, of which the 23 passes
into the 1280x2048 target are 3.0 ms). A gain of 1 to 2 ms is the hopeful
case; no gain, or a loss, is possible (see Risks). On a6xx and a7xx the
multisampled passes may tile too, so the possible gain there is larger, and
untested.

## Is the multisampled GMEM hang a8xx only?

What the evidence says, generation by generation. "Safe" here means no
known hang with tiled multisampled passes; it is not a device test.

**a8xx: hangs (measured on the Adreno 830).**

- XenDroid measured it on an AYN Odin 3 (A830, `mesa-tu8
  gen8-merge-upstream`, Blue Dragon, 2026-08-13): the 2x MSAA colour and
  depth pass faults within about 400 ms every run; single-sample GMEM passes
  and multisampled sysmem passes run (`x360/docs/a830-gmem-msaa-plan.md`).
- XenDroid's own issue tracker: the only GMEM failure reports are on the
  A830 (rfandango/XenDroid#52, "GMEM Turnip debug flags cause instability
  and crashes", Need for Speed: Most Wanted; the device is in #51: Galaxy
  S25+, Adreno 830). XenDroid switched its default to `sysmem` on 2026-07-24
  (`d099aa3c2`, no reason given in the message).
- Mesa: no issue or merge request names a multisampled GMEM hang on a8xx.
  But Mesa CI has no a8xx device (its Turnip jobs run on a618, a660, a702
  and a750: `src/freedreno/ci/`), and a8xx GMEM and CCU sizing fixes, some
  of them for hangs, were still landing in November 2026: !46240 (2026-11-19,
  gen8 VPC GMEM cache rework), !46551 (2026-11-20, its size typo "caused
  every app to cause GPU hang on my Adreno 840"), !46016 (open, X2-90 sysmem
  depth CCU deadlock), mesa#17095 (2026-12-02, A825 CCU depth too large for
  its GMEM), mesa#16482 (X2-85 GMEM draws lost). XenDroid traced the A830
  hang to the RB/CCU writing multisampled pixels into GMEM, the same area.
  The bundled V39 is `2648b2059f`, about 2026-11-06, before !46240 and
  !46551. Whether those fix the A830 hang is unknown.

**a7xx: no known hang.** Mesa CI runs the whole Vulkan CTS (`vk-main`,
sampled) with `TU_DEBUG=gmem,forcebin` on the A702 and the A750, and
`dEQP-VK.renderpass2.*` with `TU_DEBUG=gmem` on the A750
(`deqp-freedreno-a702-vk.toml`, `deqp-freedreno-a750-vk.toml` at
`2648b2059f`). Their skip lists name no multisample test for a hang; their
expected failures with samples are correctness (`sample_count_early_fragment_tests_*`),
not hangs. No Mesa or XenDroid issue reports a multisampled GMEM hang on
a7xx.

**a6xx: no known hang.** The same CI with forced GMEM on the A618 and the
A660 (`deqp-freedreno-a618-vk.toml`, `deqp-freedreno-a660-vk.toml`); only
flakes in `suballocation.multisample_resolve.layers_*`. XenDroid ran
Geometry Wars in GMEM mode on an A650 (Retroid Pocket 5, 2026-08-08,
`x360/docs/gw-gpu-bottleneck-investigation.md`) with 4x MSAA depth passes
and reported no hang, though whether Turnip tiled those passes is not shown.

Turnip itself treats multisampled GMEM the same on every generation
(`tu_pass.cc` has no generation check around samples), so there is no
driver-side switch to lean on.

Conclusion, as the table encodes it: a6xx and a7xx tile multisampled passes
as Turnip chooses; a8xx keeps them in sysmem; a generation not in the table
keeps them in sysmem until a device shows otherwise.

## The GPU identity, read once

`VulkanDevice::CreateIfSupported` sets `Properties::adrenoGeneration` from
`AdrenoGenerationFromDeviceId(vendorID, deviceID)` and logs it:
`Adreno generation 8 (chip id 0x44050001)`, or a warning for a Qualcomm chip
id the table does not know. Turnip sets `deviceID` to the KGSL chip id
(`tu_device.cc:1327`, `props->deviceID = pdevice->dev_id.chip_id`), and the
top byte of the chip id names the family (`freedreno_devices.py`):

| Top byte | Generation | Chips (from Mesa's device list) |
|---|---|---|
| `0x06` | 6 | A610 to A690 |
| `0x07` | 7 | A702, A710, A725, A730 (older numbering) |
| `0x43` | 7 | A720, A722, A735, A740, A750, X1-45, X1-85 |
| `0x44` | 8 | A810, A825, A829, A830, A840, X2-85, X2-90 |

A new family is one line in `kAdrenoChipFamilies` (`vulkan_device.cc`).
The policy per generation is one line in `kTurnipMsaaGenerationPolicies`
(`vulkan_render_target_cache.cc`); a generation without a line keeps
multisampled passes in sysmem. Anything else can read
`properties().adrenoGeneration` instead of guessing.

The instance-level `AdrenoGeneration()` in `vulkan_instance.cc` (from
`/sys/class/kgsl/kgsl-3d0/gpu_model`, for `push_consts_per_stage` on a6xx)
stays: it runs before Vulkan exists, when `TU_DEBUG` must already be set.

## How Turnip picks GMEM or sysmem (bundled driver)

The bundled driver is Turnip_Gen8_V39 (sha256 `572e415c...0654d`,
`boosted/drivers/turnip.lock.json`); its library reports
`Mesa 27.0.0-devel (git-2648b2059f)`. One build for a6xx to a8xx. Read from
Mesa at `2648b2059f`, `src/freedreno/vulkan/`. Line numbers are at that
commit.

**When.** At the end of each render pass instance (`vkCmdEndRenderPass` or
`vkCmdEndRendering`) Turnip calls `use_sysmem_rendering()`
(`tu_cmd_buffer.cc:1419`). The draws were recorded into a separate stream,
so the choice is made with the whole pass known, and a barrier anywhere in
the pass counts. The checks, in order, first match wins:

| Line | Check | Result |
|---|---|---|
| 1423 | `TU_DEBUG` has `sysmem` | sysmem, every pass (today's default) |
| 1429 | `!tiling->possible`: the attachments do not fit GMEM | sysmem |
| 1435 to 1447 | render area empty | sysmem |
| 1449 | a tessellation pipeline was bound in the pass (`rp.has_tess`) | sysmem |
| 1454 | `rp.disable_gmem` (below) | sysmem |
| 1462 | transform feedback used and hardware binning not possible | sysmem |
| 1471 | primitives-generated query and binning not possible | sysmem |
| 1479 | `TU_DEBUG` has `gmem` | GMEM, every pass reaching here |
| 1485 | too many tiles and binning not possible | sysmem |
| 1491 | `autotune->get_optimal_mode()` | the autotuner's choice |

`disable_gmem` comes before `TU_DEBUG=gmem`, so the barrier keeps a pass in
sysmem even with `gmem` in `turnip_debug`.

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
  (`:10801`).

**Render pass objects** (`tu_pass.cc:23`, `tu_render_pass_add_subpass_dep`):
a dependency from a subpass to itself is ignored at creation (`:36`), and a
non-framebuffer-local dependency between two different subpasses zeroes
`gmem_pixels` (`:93`), which makes tiling impossible for every instance of
that render pass. Xenia's passes have one subpass, so this never applies.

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

There is no per-pass, per-sample-count or per-generation switch in the
driver: `TU_DEBUG`'s `sysmem` and `gmem` (`tu_util.cc:25`) and the
autotuner settings are global.

## Which condition to trigger, and why the barrier

| Condition | What Xenia would have to do | Cost | Verdict |
|---|---|---|---|
| `TU_DEBUG=sysmem` | already does | every pass sysmem | today's default |
| Tiling impossible | a second subpass with a non-local dependency | all pipelines change (subpass index), passes restructured | no |
| Tessellation in the pass | bind a tessellation pipeline in every MSAA pass | a dummy pipeline bind and draw | no |
| Feedback loop pipeline | build every MSAA pipeline with `VK_EXT_attachment_feedback_loop_layout` | twice the pipelines, layout changes, and a cost on every driver | no |
| Dynamic feedback loop enable | `VK_EXT_attachment_feedback_loop_dynamic_state` plus the layout | extension and layout changes | no |
| XFB / primitives-generated query | a query in every MSAA pass, and only applies without binning | not reliable, and a cost on every driver | no |
| **Non-framebuffer-space barrier** | **one `vkCmdPipelineBarrier` after the pass begins, Turnip only** | **no GPU commands** | **chosen** |

Why it costs nothing: the barrier has `srcStageMask = DRAW_INDIRECT`,
`dstStageMask = BOTTOM_OF_PIPE`, one `VkMemoryBarrier` with no access bits.
`DRAW_INDIRECT` maps to Turnip's earliest stage (`vk2tu_single_stage`,
`TU_STAGE_BV_CP`), `BOTTOM_OF_PIPE` sanitises to no destination stage
(`TU_STAGE_BOTTOM`), so `tu_flush_for_stage` has nothing to wait for, and no
access bits means no cache flush or invalidate. It is not in the
`ubwc_coherency_quirk` stage list. One memory barrier rather than none,
because Mesa's `vk_common_CmdPipelineBarrier` (`vk_synchronization.c`)
carries the stage masks only inside the barriers it converts: with no
barriers, Turnip sees no stages. On any other driver it is not recorded at
all, and render pass objects get no extra dependency.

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
  dynamic pass), which is why it is gated to Turnip
  (`VkPhysicalDeviceDriverProperties::driverID == VK_DRIVER_ID_MESA_TURNIP`).
  A validation layer would report it (`vulkan_validation = 0` in every
  bench config). On a6xx and a7xx with `'auto'` no barrier is recorded, so
  this only concerns a8xx and unknown generations.

## Cleaner routes, weighed

- **A Turnip that fixes the hang.** No upstream commit names it up to
  `2648b2059f`. a8xx GMEM layout and CCU fixes landed after (above), and
  `boosted/HANDOFF.md` lists a newer candidate driver for a later A/B
  (StevenMXZ v40, Turnip v27.0.0-R3, 2026-11-23). Every device run in this fork has used
  `turnip_debug = 'sysmem'`, so GMEM with multisampling has never run on V39
  here. Arm A6 below is that run. If V39 (or a later driver) no longer
  hangs, the fix is one table line: `{8, false}`.
- **A per-pass control in the driver.** There is none. A patched Turnip
  could route multisampled passes to sysmem inside the driver (XenDroid's
  diagnostic build had such an arm), but that means building and shipping a
  driver fork. The barrier gets the same per-pass effect from the stock
  driver.
- **No MSAA, everything tiled.** A title's "Disable MSAA" patch, where one
  exists, makes every pass single-sample. It changes image quality and is
  per title; separate from this.

## The change

- `VulkanDevice` (`ui/vulkan/vulkan_device.h`, `.cc`):
  `Properties::adrenoGeneration`, `kVendorIdQualcomm`,
  `AdrenoGenerationFromDeviceId` and `kAdrenoChipFamilies`; set and logged
  in `CreateIfSupported`.
- `turnip_msaa_passes` (string, `[Vulkan]`, default `'auto'`,
  `vulkan_render_target_cache.cc`) and `kTurnipMsaaGenerationPolicies`.
  Decided once in `VulkanRenderTargetCache::Initialize`: only with Turnip;
  `TU_DEBUG` is read from the environment (on Android the app sets it from
  `turnip_debug` before the driver loads, on other platforms the user's own
  environment), and with `sysmem` in it nothing is recorded. One log line
  either way.
- A multisampled framebuffer (render pass key's sample count above 1,
  including a multisampled key with no attachments) is created with
  `Framebuffer::keep_in_sysmem` when the policy says so. Every begin of a
  pass into it, in both `SubmitBarriersAndEnterRenderTargetCacheRenderPass`
  overloads (render pass object and dynamic rendering, guest draws and
  ownership transfers, and the re-begins after a mid-frame submission or an
  occlusion query split), records the barrier right after the begin
  (`PinRenderPassToSysmemIfNeeded`).
- Render pass objects for multisampled keys get the matching
  self-dependency, under the same condition.
- `turnip_autotune_algo`, `turnip_autotune_flags` (strings, `[Vulkan]`,
  default empty, `vulkan_instance.cc`): set `TU_AUTOTUNE_ALGO` and
  `TU_AUTOTUNE_FLAGS` before the driver loads, next to `TU_DEBUG`. Android
  only, like `turnip_debug`.

Log lines (`xe.log`):

- `Adreno generation 8 (chip id 0x...)` with the device's properties.
- `Turnip tiled rendering on (Adreno generation 8, turnip_msaa_passes =
  'auto'): multisampled render passes kept in sysmem by a pipeline barrier,
  the others tiled or sysmem as Turnip chooses (dynamic rendering)`, or
  `Turnip renders every pass in sysmem (TU_DEBUG has 'sysmem');
  turnip_msaa_passes has nothing to do`. Nothing on other drivers.
- `Set TU_AUTOTUNE_ALGO=... for the Turnip Vulkan driver` (and `_FLAGS`).
- `turnip_msaa_passes: first multisampled render pass kept in sysmem (WxH
  host pixels)`, once.
- The once-per-format MSAA line says whether the passes are kept in sysmem,
  may tile (a6xx, a7xx), or warns (tiling on, `'autotune'`, on a generation
  not cleared).
- `VkFrameSync: ... rp_sysmem_pinned=N` at the end of the existing line:
  pinned pass begins per frame. Added after `draws=`, so
  `tools/gpu-window.py`'s pattern still matches.

## The default change, once the Y700 proves it

When A1 (below) beats A0 in the Gears fight and the Black Ops menu with no
hang and no visible difference, the shipped default for all Adrenos becomes
tiled. Exactly:

1. `x360/emulator-core/src/main/cpp/xenia/src/xenia/ui/vulkan/vulkan_instance.cc`:
   `DEFINE_string(turnip_debug, "sysmem", ...)` becomes `""`, and below the
   existing `UPDATE_from_string(turnip_debug, 2026, 7, 24, 12, "");` add
   `UPDATE_from_string(turnip_debug, <year>, <month>, <day>, <UTC hour>,
   "sysmem");` (configs still holding the old default move to `""`; a value
   the user changed, such as `'sysmem,nolrz'`, stays). Update the
   description.
2. `x360/emulator-core/src/main/cpp/xenia/src/xenia/base/cvar.h`:
   `kLastCommittedUpdateDate` to the same date (its comment says why).
3. `x360/emulator-core/src/main/assets/config/default_config.toml` line 327:
   `turnip_debug = ""` and its comment.
4. `x360/app/src/main/java/xendroid/compose/settings/SettingsSchema.kt`
   line 39: the default `""`, and the comment above it.
5. `turnip_msaa_passes` stays `'auto'`; nothing else changes. Qualcomm's own
   driver ignores `TU_DEBUG`, and other GPUs never see Turnip, so they are
   unaffected.

`guest_scheduler`'s default change (`bb69c16`) is the same shape and can be
copied.

## What the Y700 can and cannot verify

Only the Y700 (Adreno 830, a8xx) is available.

Can verify:

- The generation read: the log line says `Adreno generation 8` with the
  A830's chip id.
- The a8xx policy end to end: multisampled passes pinned
  (`rp_sysmem_pinned`), no hang, speed against A0 (arms A1 to A5).
- Single-sample tiled passes are correct and do not hang on a8xx, including
  every one forced to GMEM (A4).
- Whether V39 still hangs with tiled multisampled passes (A6,
  `'autotune'`): if it does not, the a8xx line can become `{8, false}`.
- The code path a6xx and a7xx take: with `'autotune'` the Y700 runs exactly
  what `'auto'` runs there (no barrier, Turnip chooses every pass), so A6
  exercises that path, on a8xx hardware.
- That nothing changes with the default config (A0 against the last build:
  same speed, no barrier, `rp_sysmem_pinned` 0).

Cannot verify without an a6xx or a7xx device:

- That tiled multisampled passes do not hang on a6xx or a7xx with Xenia's
  content. The evidence is Mesa's conformance runs in forced GMEM and the
  absence of reports, not a device run. A user hang on a6xx or a7xx would be
  fixed by one table line (`{6, true}` or `{7, true}`), or by
  `turnip_msaa_passes = 'sysmem'` in that user's config.
- That tiling is faster there. a6xx and a7xx have far less GMEM than the
  A830 (12 MB): more tiles per pass, and Xenia's full-EDRAM-height targets
  (1280x2048 in Gears) are large. The autotuner should keep the passes that
  do not pay in sysmem, but it may misjudge.
- The chip id table for `0x06`, `0x07` and `0x43`: it is copied from Mesa's
  device list, not read on a device. A wrong or missing entry reads as
  generation 0 and keeps multisampled passes in sysmem (the safe side).
- Qualcomm's own driver: the code is gated on Turnip's driver ID, so it
  should be untouched, but no Qualcomm-driver run is planned here.

Before the default change, it would be worth asking a user with an a6xx and
one with an a7xx to run a multisampled title (Gears) with `turnip_debug = ''`
and send `xe.log`.

## Risks

- **Spec.** In dynamic rendering the barrier is outside the Vulkan spec. It
  works by reading Turnip's source, not by contract; a later Turnip could
  ignore it (then multisampled passes go to the autotuner and may hang on
  a8xx) or reject it. Arm A5 runs the spec-valid render pass object path.
- **Mode switches.** Alternating sysmem and GMEM passes makes Turnip switch
  the CCU between its sysmem and GMEM layouts, with a flush and wait at each
  switch. XenDroid measured "MSAA to sysmem" slower than all-sysmem on Blue
  Dragon (`x360/docs/a830-gmem-msaa-plan.md`, opening paragraph). Gears
  interleaves the 2x MSAA scene with single-sample passes, so this can eat
  the gain on a8xx. On a6xx and a7xx there is no such split.
- **Full-height load and store.** Host render targets span the EDRAM range
  for their pitch. With `render_area_dirty_extent = false`, a pass that goes
  to GMEM loads and stores its whole render area. The `bandwidth` autotuner
  counts that and will often keep such passes in sysmem anyway; arm A2
  shrinks the area to what was drawn.
- **Correctness of tiled passes** in this emulator is untested on V39
  (XenDroid saw one 1280x2048 single-sample GMEM pass run fine on the A830,
  and Geometry Wars in GMEM on an A650). No pass here uses an attachment
  feedback loop, so GMEM should be correct; the screenshots decide.
- **Other a8xx GMEM bugs.** Upstream a8xx GMEM fixes after V39 (above) mean
  some single-sample tiled pass may still misbehave on an a8xx chip other
  than the A830 (smaller GMEM: A810, A825). This does not cover that.
- **The hang itself.** If the barrier were ignored, the result is the known
  hang, not silent corruption: watch for it in every GMEM arm.

## Device test plan (Y700)

All runs with the build from this branch. Arm configs are made from
`device-logs/y700/cfg/bench-lean-nosched.toml` and differ from it only in
the lines listed (they are in `device-logs/y700/cfg/`, made with `sed`):

| Arm | Config | Lines changed from bench-lean-nosched |
|---|---|---|
| A0 | `bench-lean-nosched.toml` | none: today's default, all sysmem |
| A1 | `gpu-tiled-a1.toml` | `turnip_debug = ''`, `turnip_msaa_passes = 'auto'` (the proposed default) |
| A2 | `gpu-tiled-a2.toml` | A1 plus `render_area_dirty_extent = true` |
| A3 | `gpu-tiled-a3.toml` | A1 plus `turnip_autotune_algo = 'profiled'` |
| A4 | `gpu-tiled-a4.toml` | A1 plus `turnip_autotune_algo = 'prefer_gmem'`, `turnip_autotune_flags = 'tune_small'` (every single-sample pass tiled: the safety and correctness test) |
| A5 | `gpu-tiled-a5.toml` | A1 plus `vulkan_dynamic_rendering = false` (the spec-valid path) |
| A6 | `gpu-tiled-a6.toml` | `turnip_debug = ''`, `turnip_msaa_passes = 'autotune'`: the a6xx/a7xx code path, and does V39 still hang on tiled MSAA? Run last |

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
- The startup lines listed under "The change" (generation 8, tiling on,
  first pin).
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

- `xenia/ui/vulkan/vulkan_device.h`: `Properties::adrenoGeneration`,
  `kVendorIdQualcomm`, `AdrenoGenerationFromDeviceId`.
- `xenia/ui/vulkan/vulkan_device.cc`: `kAdrenoChipFamilies`,
  `AdrenoGenerationFromDeviceId`; `CreateIfSupported` (sets and logs it).
- `xenia/gpu/vulkan/vulkan_render_target_cache.h`: `Framebuffer::keep_in_sysmem`
  and its constructor argument; `kSysmemPinSrcStageMask`,
  `kSysmemPinDstStageMask`, `msaa_passes_force_sysmem()`; the two members.
- `xenia/gpu/vulkan/vulkan_render_target_cache.cc`: `turnip_msaa_passes`,
  `kTurnipMsaaGenerationPolicies`; `Initialize` (the decision and its log
  line); `GetHostRenderTargetsRenderPass` (the self-dependency);
  `CreateRenderTarget` (the MSAA log line, now from the decision rather than
  `turnip_debug`); `GetHostRenderTargetsFramebuffer` (`keep_in_sysmem`).
- `xenia/gpu/vulkan/vulkan_command_processor.h`: `PinRenderPassToSysmemIfNeeded`,
  `VkFrameSyncStats::render_pass_begins_sysmem_pinned`.
- `xenia/gpu/vulkan/vulkan_command_processor.cc`: both
  `SubmitBarriersAndEnterRenderTargetCacheRenderPass` overloads,
  `PinRenderPassToSysmemIfNeeded`, the `VkFrameSync` line.
- `xenia/ui/vulkan/vulkan_instance.cc`: `turnip_autotune_algo`,
  `turnip_autotune_flags` and their `setenv`.

## For `boosted/HANDOFF.md` (not edited here)

> - **`claude/gpu-tiled`** (from `claude/xplus-batch1` at `8f3e586`, not
>   run): tiled (GMEM) rendering for every Adreno on the bundled Turnip,
>   opt-in with `turnip_debug = ''`. `turnip_msaa_passes = 'auto'` (default)
>   keeps multisampled passes in sysmem on a8xx and unknown generations
>   (with an in-pass barrier Turnip reads as "Non-framebuffer-space
>   barrier") and leaves them to Turnip on a6xx and a7xx; the generation is
>   read once from Vulkan's `deviceID`. Other drivers and GPUs are untouched.
>   Arms A0 to A6 in `boosted/notes/gpu-tiled.md` (configs in
>   `device-logs/y700/cfg/gpu-tiled-a*.toml`); A6 is the first GMEM run of
>   the V39 driver with multisampling and may hang. The notes list the
>   default change (turnip_debug to `""`) for when the Y700 proves it.
