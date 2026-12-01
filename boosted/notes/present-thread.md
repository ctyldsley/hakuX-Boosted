# The GPU command thread in the Gears fight: queueBuffer, the global lock, ZPD

Branch `claude/present-thread`, from `claude/merge-1124` at `0a55db7` (build 191).

## 1. The queueBuffer wait is not the fight's problem

`boosted/notes/y700-191-profile.md` section 1 says the GPU command thread spends 49% of its
time in `queueBuffer`. That profile was taken in the death menu, not the fight:

- run-one's xe.log, pulled just before simpleperf started, ends at xe t = 209.4 s. Marcus dies at
  about 203 s and the menu then runs at about 93 fps. The 20 s profile covers about t 210 to 230.
- Cause: run-one's 10 s loop undercounts wall time (each tap does a screencap), so
  `tools/gears-bench.sh`'s "profile after 180 s" starts about 30 s late. Every profile taken with
  `OFFCPU=1` in gears-bench has this problem. Sections 1 and 2 of that note describe the menu.

What the wait is: Android's libvulkan connects the window as `NATIVE_WINDOW_API_EGL`, so
`BufferQueueProducer::queueBuffer` waits for the previous queued buffer's fence ("Throttling EGL
Production"). It is platform behaviour, and it only costs much when the frame rate is high (the
menu). `vkQueuePresentKHR` holds the present queue's lock for its whole length.

In the fight (xe.log's own swap timer, which wraps `RefreshGuestOutput` and the present), swaps
cost 15 to 35 ms of each second of the GPU command thread. A present thread would win at most a
few per cent there, so none was written.

## 2. A profile taken inside the fight

Label `y700-191-fightprof` (`device-logs/run148/`): the gears-bench taps, with simpleperf
(`-f 500 --trace-offcpu --call-graph dwarf`, 20 s) started 178 s after the emulator process
appears, so it covers xe t 178.2 to 204.2 (checked against xe.log pulled at both ends).
Build 191, bench-waits config: 40.0 fps at 3.66 GHz, 10.93 fps per GHz, longest frame 155 ms.

The GPU Commands thread:

| Where | Share |
|---|---|
| Waiting on an Event (no guest commands to run) | 29.6% |
| `xe_global_mutex::lock_slow` | 10.9% (90% of it from the lock `IssueDraw` held around its vertex fetch `RequestRange` loop) |
| `IssueDraw` and below, on core | 34% |
| `UpdateBindings` | 6.8% |
| `MaybeYield` (stall spin, WFE) | 4.8% |
| `__ioctl` | 4.0% |
| `GetPendingZPDSlot` self, plus `BeginZPDReport` | 3.4% + 3.7% |
| `queueBuffer` (mostly the binder call to SurfaceFlinger) | 3.9% |
| `LookAheadRange` | 2.2% |

## 3. Changes

- `IssueDraw` no longer holds the global lock around the vertex fetch `RequestRange` loop.
  `RequestRange` already reads the valid bits without the lock and returns when the pages are
  resident, and takes the lock itself when it must upload. Holding it around the loop made the
  GPU thread wait for guest threads on every draw, and made guest threads wait for the GPU thread.
- `GetPendingZPDSlot` looks only at the reports made for that slot (`zpd_slot_report_handles_`,
  pruned as it is read) instead of every live report.

- `vkQueuePresentKHR` runs on a thread of its own (`vulkan_present_thread`, default on), so the
  GPU command thread no longer sits in `queueBuffer`'s binder call (about 0.9 ms a present).
  The previous present's result is read one frame late, before the next acquire.
- `LookAheadRange` wraps its ring index with a mask instead of a division per word read.

Measured results are in section 5.

## 4. The GPU itself in the fight

From the baseline run (`y700-191-gpubusy`, build 191, bench-waits):

- `gpubusy` 71 to 90% every second of the fight (100% in the death menu).
- `VkFrameSync`: 9.4 submissions a frame, 1.9 ms of GPU execution each, 0.6 ms gaps between
  them: about 18 ms of GPU work in a 22 ms frame. 19 resolves a frame, 1.7 ms of them.
- `VkPassTime` (`log_gpu_frame_time_breakdown`), averaged over the fight (xe t 180 to 203):
  render passes are 12.8 ms a frame. The main scene target (1280x1024, 2x MSAA) is 8.0 ms
  for about 5,900 draws in 10 passes (split by `vulkan_mid_frame_submission_draws = 1300`):
  about 1.3 µs of GPU time a draw, which looks like per-draw cost (state and descriptors)
  more than pixels. The 1280x2048 target is 3.0 ms for 300 draws in 23 passes.

So both sides are close to full: the GPU command thread is on a core 820 to 930 ms of each
second in the heavy seconds, and the GPU is busy for most of each frame. Lowering the CPU
cost per draw only pays in full while the GPU has room; the per-draw GPU cost is the next
lever.

Not tried: tiled (GMEM) rendering (`turnip_debug = ''`). HANDOFF records that it hangs the
Adreno 830 on multisampled passes, and Gears draws into 2x and 4x multisampled targets in
play (`Draws in frames 0-600: 5347, of them 783 into multisampled targets`), not only at boot.

## 5. Measurements

(Filled in after the device runs.)

Config tests on build 191 (bench-waits with one line changed; config only, no build). The
tablet was hot for both (big cores 2.86 to 2.88 GHz against 3.72 GHz in the baseline), so their
fps cannot be compared with the baseline. They are compared on the GPU command thread's own
cost per draw from xe.log (`first run split`: time on a core and "constants and descriptors",
divided by draws), against each other at the same clock:

| Run | fps | GPU thread on a core | per draw | constants and descriptors per draw |
|---|---|---|---|---|
| baseline `y700-191-gpubusy` (3.17 GHz on the GPU thread's core) | 41.2 | 744 ms/s | 2.88 µs | 0.43 µs |
| `vulkan_texture_descriptor_reuse_edge = true` (2.33 GHz) | 38.0 | 769 ms/s | 3.16 µs | 0.44 µs |
| `vulkan_dynamic_constant_buffers = true` (2.38 GHz) | 37.7 | 779 ms/s | 3.20 µs | 0.35 µs |

- The reuse-edge gate: no measurable change.
- Dynamic constant buffers: constants and descriptors 20% cheaper per draw (0.44 to 0.35 µs),
  about 3% of the thread's cost per draw. Renders correctly on the bundled Turnip (checked on
  the screenshots). GAME_COMPAT.md says it must stay off on Qualcomm's own driver, which reads
  zeros through dynamic-offset uniform descriptors; this fork loads Turnip. Every config on the
  device lists the option, so turning it on is a config change for the owner.
