# Gears fight on build 191: where the time goes (Y700, 2026-12-01)

Build 191 (`25c98e7`, the paint pipeline fix) on the Legion Y700 (HAE02GC6), Gears of War fight,
180 to 200 s, config `device-logs/y700/cfg/bench-waits.toml` on the owner's PC.
Captured with `OFFCPU=1 CG=dwarf FREQ=500 bash tools/gears-bench.sh y700-191-offcpu2 20`
(simpleperf `cpu-clock --trace-offcpu --call-graph dwarf`, so samples count time asleep as well
as time running). Raw data on the PC: `device-logs/run148/y700-191-offcpu2/profile/perf.data`
(113 MB; push it to `/data/local/tmp/` and run `simpleperf report` on the tablet to query it).
The run made 39.8 fps (dwarf unwinding costs a little); without the profiler build 191 makes
41.9 fps at 3.84 GHz. The goal is a locked 60, ideally at a higher resolution.

## 1. The GPU command thread is blocked in `queueBuffer` about half the time

`GPU Commands` thread, share of its wall time:

- 49.2% `android::Surface::queueBuffer` -> `BufferQueueProducer::queueBuffer`
  -> `android::Fence::waitForever` -> `sync_wait` -> `poll`.

So presenting a frame waits for a fence (most likely the GPU finishing the frame it presents)
on the same thread that turns the guest's command stream into Vulkan work. Nothing else on that
thread comes close. Before the paint fix the same thread slept about 39% in the presenter's
pipeline rebuild; that wait is gone and this one is what is left.

Not known yet: which fence it waits on (the acquire fence handed to `queueBuffer`, or a
fence Turnip's WSI / the Android WSI layer waits on before queueing), and whether it is the
GPU being slow or present being serialised behind the frame. The `log_gpu_waits` cvar does
not see it (it only tags our own `vkWaitForFences` calls).

## 2. The main guest thread waits on the global lock, mostly from function lookup

Main guest thread (tid 12955, comm `Guest CPU 0`): 40.6% of its wall time is in a raw
`syscall` (futex). Of that:

- 34% `xe::xe_global_mutex::lock_slow()`, of which
  - 86% `xe::cpu::Processor::LookupModule(unsigned int)` <- `xe::cpu::backend::a64::ResolveFunction`
  - 8% `xe::cpu::EntryTable::FindWithAddress` <- `ResolveFunction`
  - 4% `xe::kernel::XObject::GetNativeObject` <- `RtlEnterCriticalSection` / `RtlLeaveCriticalSection` exports
- 15% condition waits (guest scheduler, its own event)
- 6% `std::mutex::lock` in the guest scheduler: `EnqueueReady` (from `YieldCurrentThread`
  <- `PreemptCurrentFiber`, and `KeDelayExecutionThread`), `RequeueForPriority`,
  `WakeForSignal` (from `XEvent::Set`)

So roughly 14% of the main thread's wall time goes on waiting for the global lock, and most of
that is `ResolveFunction` looking up a module in the middle of the fight, when every function
should long since have been resolved. `ResolveFunction` is also on Guest CPU 3 and 4.
The GPU command thread takes the same lock: `unique_lock<xe_global_mutex>` is about 5% of
`ExecutePacketType3Draw` on the GPU thread in the on-CPU profile of the same build
(`device-logs/run148/y700-paintfix/profile/report-GPU-children.txt`), so a draw and a resolve
can hold each other up.

Questions the evidence raises: why is `ResolveFunction` called so often in steady state
(an indirect call path that never patches its target? a thunk that resolves on every call?);
does `LookupModule` need the global lock at all; who holds the lock while the main thread waits.

## 3. Smaller, seen on the way

- `steady_clock::now()` / `clock_gettime` is about 16% of `IssueDraw`'s own time on the GPU
  thread (on-CPU profile, build 191).
- The thread named `Guest CPU 0` with tid 12978 is the AAudio recovery thread
  (`AAudioAudioDriver::RecoveryThreadMain`), which inherits the name: filter on tid, not name.
