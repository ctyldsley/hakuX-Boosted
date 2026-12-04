/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/cpu/backend/a64/a64_backend.h"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "xenia/base/assert.h"
#include "xenia/base/atomic.h"
#include "xenia/base/byte_order.h"
#include "xenia/base/clock.h"
#include "xenia/base/exception_handler.h"
#include "xenia/base/logging.h"
#include "xenia/base/memory.h"
#include "xenia/base/platform.h"
#if XE_PLATFORM_WIN32
#include "xenia/base/platform_win.h"
#endif
#if XE_ARCH_ARM64 && XE_COMPILER_MSVC
#include <intrin.h>
#endif
#if XE_PLATFORM_MAC
#include <pthread.h>
#endif
#include "xenia/cpu/backend/a64/a64_assembler.h"
#include "xenia/cpu/backend/a64/a64_code_cache.h"
#include "xenia/cpu/backend/a64/a64_emitter.h"
#include "xenia/cpu/backend/a64/a64_function.h"
#include "xenia/cpu/backend/a64/a64_sequences.h"
#include "xenia/cpu/backend/a64/a64_stack_layout.h"
#include "xenia/cpu/backend/a64/a64_tracers.h"
#include "xenia/cpu/breakpoint.h"
#include "xenia/cpu/compiler/translation_stats.h"
#include "xenia/cpu/ppc/ppc_context.h"
#include "xenia/cpu/processor.h"
#include "xenia/cpu/raw_module.h"
#include "xenia/cpu/stack_walker.h"
#include "xenia/cpu/thread_state.h"
#include "xenia/cpu/xex_module.h"
#include "xenia/memory.h"

// hakuX-Boosted: see FindLiveStackpointDepth.
// hakuX-Boosted: see NoteReturnMiss.
DEFINE_bool(
    log_return_misses, false,
    "Count the returns whose target did not match the frame they returned "
    "from and were resumed on the landing function's frame (the slow path: "
    "a trip through ResolveFunction each), by call site, and log the twelve "
    "most frequent every five seconds with the frames each dropped. For "
    "finding what makes returns miss; costs a lock per miss while on.",
    "a64");

DEFINE_bool(
    a64_longjmp_resume_live_frame, true,
    "A non-local return (longjmp: a return to a call's return site further "
    "up the stack) resumes on the host stack frame of the function it lands "
    "in, when the call records show which that is (a dead frame that was "
    "called from that function). Without this, and where the records do "
    "not show it, the frame of that function's last callee is used, as "
    "before: the function then reads another frame's saved return address "
    "and its own return is resolved as a jump to an unknown place. Turn "
    "off to get the earlier behaviour exactly.",
    "a64");

DEFINE_bool(
    a64_longjmp_unconfirmed_is_mismatch, false,
    "For the tests: a non-local return for which the call records confirm "
    "no landing frame counts as a self-check mismatch. (It is always "
    "counted in the TranslationStats line.)",
    "a64");

// hakuX-Boosted: see A64Emitter::scratch_gpr_pool.
DEFINE_bool(
    a64_scratch_gpr_pool, false,
    "With a64_extended_gpr_pool: eighteen host registers for integer "
    "values and pinned guest registers, not fourteen (x4-x7 join). What "
    "makes room for a64_shared_guest_registers without taking registers "
    "from loops. Read once at start.",
    "a64");

// hakuX-Boosted: see A64Emitter::SetSharedGprs.
DEFINE_int32(
    a64_shared_guest_registers, 0,
    "How many guest general registers every translated function keeps in "
    "the same host register (0 to 6, in the order r1, r3, r31, r30, r29, "
    "r28; they take x22 upward). A call between translated functions then "
    "neither writes them to the context nor reads them back, and a "
    "function reads and writes them as registers whether it has a loop or "
    "not. The context holds them only while host code runs: the thunks "
    "between host and guest code store and load them, which makes a kernel "
    "call that many stores and loads dearer. Each one is a host register "
    "the function's own pins and values cannot have. Needs "
    "a64_extended_gpr_pool; read once at start; not with the debugger.",
    "a64");

// hakuX-Boosted: see A64Emitter::frame_chain.
DEFINE_bool(
    a64_frame_chain, false,
    "Keep the record of each call that a non-local return (longjmp) needs "
    "in the host stack frame itself, linked through x29, instead of in a "
    "per-thread array: entering a function costs three instructions more "
    "than no record at all instead of eleven, leaving it none instead of "
    "three, and the two-instruction check after every call goes "
    "(ResolveFunction's answer puts the stack right before the return site "
    "runs). Needs a64_enable_host_guest_stack_synchronization, and is read "
    "once at start. Off until a title that uses setjmp has been run with "
    "a64_frame_chain_verify.",
    "a64");
DEFINE_bool(
    a64_frame_chain_verify, false,
    "Keep both records (the array decides, so this costs more than either) "
    "and compare what they say at every non-local return; a difference is "
    "logged and counted with the self-check mismatches.",
    "a64");

// hakuX-Boosted: see A64Emitter::SetExtendedGprPool.
// hakuX-Boosted (jit-speed): true by default, was false
// (boosted/notes/jit-speed.md).
DEFINE_bool(
    a64_extended_gpr_pool, true,
    "Fourteen host registers for integer values and pinned guest registers "
    "instead of seven: x9-x15 join x22-x28. Sequences then use only x0-x8, "
    "x16 and x17 as scratch, and the guest-to-host thunk saves x9-x15 round "
    "a host call (they are caller-saved). It is what lets "
    "pin_guest_registers_max_int go above 3. Read once, when the emulator "
    "starts.",
    "a64");

DEFINE_int64(a64_max_stackpoints, 65536,
             "Max number of host->guest stack mappings we can record.", "a64");

DEFINE_bool(a64_enable_host_guest_stack_synchronization, true,
            "Records entries for guest/host stack mappings at function starts "
            "and checks for reentry at return sites. Has slight performance "
            "impact, but fixes crashes in games that use setjmp/longjmp.",
            "a64");

DEFINE_bool(a64_vmx_nan_fixup, true,
            "Emulate PPC NaN propagation on VMX float ops: the first NaN "
            "operand (by position) is returned, quieted; generated NaNs "
            "become the PPC default NaN (0xFFC00000). When disabled, the "
            "IEEE/NEON default NaN behavior is used instead, which matches "
            "the x64 backend and is faster; rare titles that hash or compare "
            "raw float bits may behave differently.",
            "a64");

// hakuX-Boosted: see EmitGuestToHostLeanThunk.
DEFINE_bool(
    a64_lean_extern_thunk, false,
    "Calls from translated code into the kernel's host functions (a guest "
    "import stub's CALL_EXTERN, the last instruction of its block) go through "
    "a thunk that saves and restores only the frame pointer and link register "
    "instead of also 28 vector registers (56 16-byte memory operations a "
    "call). Nothing is held in a vector register across such a call: the "
    "register allocator works one block at a time and the call ends its "
    "block. Other host calls keep the full thunk. Takes effect for functions "
    "translated after it is set.",
    "a64");

// hakuX-Boosted: see EmitGuestFpcrRestore.
DEFINE_bool(
    a64_thunk_fpcr_compare, false,
    "After a host function returns to translated code, the guest-to-host "
    "thunks read FPCR and write the guest's value back only if the host "
    "function left a different one, instead of writing it every time. The "
    "register ends up holding the same value either way. Whether it is "
    "cheaper depends on what a write to FPCR costs on the core (on many it "
    "stalls the pipeline; a read does not), so it is a setting to measure. "
    "Read once, when the thunks are generated at start-up.",
    "a64");

// hakuX-Boosted: see ResolveCache below.
DEFINE_bool(
    a64_resolve_cache, true,
    "ResolveFunction, which a return to somewhere other than the caller goes "
    "through (a longjmp, or a return the translated code cannot match with "
    "its call), keeps per guest thread what it found for each address: "
    "whether it is a return site and which translated function holds it. "
    "Every such return otherwise takes the emulator's global lock three "
    "times, and the GPU command thread holds that lock during draws. The "
    "answers are dropped whenever a module or a translated function comes or "
    "goes. False looks everything up every time, as before.",
    "a64");

// hakuX-Boosted: see NoteResolveCall below.
DEFINE_bool(
    log_resolve_calls, false,
    "Once a second, log how many times translated code went through "
    "ResolveFunction and why (a non-local return resumed in a live frame, an "
    "ordinary lookup, a cache hit), and the return misses seen most often: "
    "which function returned, to where, in which function. Set before "
    "launch: the function that returned is only known for functions "
    "translated with it on.",
    "a64");

namespace xe {
namespace cpu {
namespace backend {
namespace a64 {

// Resolve a guest function at runtime. Called by the resolve thunk when
// a guest address has not yet been compiled.
uint64_t ResolveFunction(void* raw_context, uint64_t target_address);

uint32_t FindStackpointSyncDepth(const A64BackendStackpoint* stackpoints,
                                 uint32_t current_depth, uint32_t guest_sp) {
  if (!stackpoints || current_depth == 0) {
    return 0;
  }

  uint32_t idx = current_depth - 1;
  uint32_t frames_skipped = 0;
  while (idx != 0xFFFFFFFFu && guest_sp > stackpoints[idx].guest_stack_) {
    --idx;
    ++frames_skipped;
  }

  // >1 frames skipped = real longjmp, not an early SP restore.
  if (idx == 0xFFFFFFFFu || frames_skipped <= 1) {
    return 0;
  }
  return idx + 1;
}

// hakuX-Boosted: a64_longjmp_resume_live_frame. The frame a non-local
// return lands in is the newest one that is still live. A record is made on
// entry to a function, after its host frame is allocated, with the guest
// stack pointer and return address it was entered with; so the record of
// the landing function's callee holds a return address inside the landing
// function, and the landing function's own record is the one before it.
// The search above stops at the first record whose guest stack pointer is
// not below the current one, and that is the callee's (it was entered with
// the landing function's frame pointer, which is the current one): its
// host stack pointer was then restored for the landing function's code. On
// x64, where the search came from, a record is made before the frame is
// allocated and that works out; here the landing function ran on its
// callee's host frame, read that frame's saved return address as its own,
// and its return went astray (the first longjmp test, seq_longjmp.s,
// crashed there).
//
// Returns the depth to restore (the landing function's record index + 1),
// or 0 when the records do not confirm one: the caller then does what it
// did before.
uint32_t FindLandingStackpointDepth(const A64BackendStackpoint* stackpoints,
                                    uint32_t current_depth, uint32_t guest_sp,
                                    uint32_t fn_start, uint32_t fn_end) {
  if (!stackpoints || current_depth < 2) {
    return 0;
  }
  // The oldest dead record.
  uint32_t dead = current_depth;
  while (dead > 0 && guest_sp >= stackpoints[dead - 1].guest_stack_) {
    --dead;
  }
  auto called_from_fn = [&](uint32_t idx) {
    const uint32_t ret = stackpoints[idx].guest_return_address_;
    return ret > fn_start && ret <= fn_end + 4;
  };
  // Usually that is the callee's, and the landing function's is the last
  // live one.
  if (dead >= 1 && dead < current_depth && called_from_fn(dead)) {
    return dead;  // record index dead - 1
  }
  // A landing function that made no guest frame was entered with the
  // current stack pointer too: its record is the oldest dead one and its
  // callee's is the next.
  if (dead + 1 < current_depth && called_from_fn(dead + 1) &&
      stackpoints[dead].guest_stack_ == guest_sp) {
    return dead + 1;
  }
  return 0;
}

// hakuX-Boosted: a64_frame_chain. FindLandingStackpointDepth over the host
// frames: |frame| is x29 where the return was made from (the newest frame
// still on the host stack), each frame holds its caller's x29, the guest
// stack pointer it was entered with and its guest return address, and the
// chain ends at the 0 the host-to-guest thunk put in x29. Returns the
// landing function's frame (which is also its stack pointer), or 0.
uint64_t FindLandingFrame(uint64_t frame, uint32_t guest_sp, uint32_t fn_start,
                          uint32_t fn_end) {
  const auto entry_stack = [](uint64_t f) {
    return *reinterpret_cast<const uint32_t*>(
        f + A64Emitter::kFrameGuestStackOffset);
  };
  const auto called_from_fn = [&](uint64_t f) {
    const uint32_t ret = *reinterpret_cast<const uint32_t*>(
        f + StackLayout::GUEST_RET_ADDR);
    return ret > fn_start && ret <= fn_end + 4;
  };
  uint64_t oldest_dead = 0;
  uint64_t dead_before_it = 0;  // the next newer one
  size_t walked = 0;
  while (frame && guest_sp >= entry_stack(frame)) {
    dead_before_it = oldest_dead;
    oldest_dead = frame;
    const uint64_t previous = *reinterpret_cast<const uint64_t*>(
        frame + A64Emitter::kFramePreviousOffset);
    // Frames are on one stack, callers above callees. Anything else is not
    // a chain this code made.
    if (previous && (previous <= frame || (previous & 15) ||
                     previous - frame > (uint64_t(1) << 30))) {
      return 0;
    }
    if (++walked > (size_t(1) << 20)) {
      return 0;
    }
    frame = previous;
  }
  if (!oldest_dead) {
    return 0;
  }
  if (frame && called_from_fn(oldest_dead)) {
    return frame;  // the last live frame
  }
  // A landing function that made no guest frame: see
  // FindLandingStackpointDepth.
  if (dead_before_it && called_from_fn(dead_before_it) &&
      entry_stack(oldest_dead) == guest_sp) {
    return oldest_dead;
  }
  return 0;
}

// hakuX-Boosted: a64_resolve_cache. What ResolveFunction's first part
// (the module lookup, the return-site flag and the walk of the entry table,
// each under the global lock) found for a guest address: the first
// translated function that holds the address as a return site and that
// site's host address, or nothing (not a return site, or none to resume in).
// The rest of ResolveFunction (which frame to land on) depends on the stack
// and is worked out every time, as before. Direct-mapped, one per guest
// thread, so no lock: an entry is good while Processor::code_generation()
// still reads what it read before the lookup.
struct ResolveCacheEntry {
  uint32_t guest_address;  // 0: empty (no guest function is at 0)
  uint32_t generation;
  A64Function* function;  // null: take the general path
  uintptr_t host_address;
};
struct ResolveCache {
  static constexpr uint32_t kEntries = 1024;
  ResolveCacheEntry entries[kEntries];
};

namespace {
// hakuX-Boosted: log_resolve_calls.
struct ResolveCallLog {
  std::mutex mutex;
  uint64_t window_start_ms = 0;
  uint64_t landed = 0;
  uint64_t general = 0;
  uint64_t cache_hits = 0;
  // (returning function << 32 | target) -> count, the landing function,
  // the return address the returning function was given, and how many
  // recorded frames the return skipped (-1: not known).
  struct Miss {
    uint64_t count = 0;
    uint32_t landing = 0;
    uint32_t expected = 0;
    int32_t skipped = -1;
  };
  std::unordered_map<uint64_t, Miss> misses;
};
ResolveCallLog& resolve_call_log() {
  static ResolveCallLog* log = new ResolveCallLog();
  return *log;
}

// landing_function: the function a non-local return resumed in, or 0 for
// the general path. from: the function whose return missed (0 when not
// known: not a return, or translated with the setting off).
void NoteResolveCall(bool cache_hit, uint32_t from, uint32_t target,
                     uint32_t landing_function, uint32_t expected = 0,
                     int32_t skipped = -1) {
  auto& log = resolve_call_log();
  std::lock_guard<std::mutex> lock(log.mutex);
  if (landing_function) {
    ++log.landed;
  } else {
    ++log.general;
  }
  if (cache_hit) {
    ++log.cache_hits;
  }
  if (from || landing_function) {
    auto& slot = log.misses[(uint64_t(from) << 32) | target];
    ++slot.count;
    slot.landing = landing_function;
    slot.expected = expected;
    slot.skipped = skipped;
  }
  const uint64_t now = Clock::QueryHostUptimeMillis();
  if (!log.window_start_ms) {
    log.window_start_ms = now;
    return;
  }
  const uint64_t elapsed = now - log.window_start_ms;
  if (elapsed < 1000) {
    return;
  }
  std::vector<std::pair<uint64_t, ResolveCallLog::Miss>> top(
      log.misses.begin(), log.misses.end());
  const size_t shown = std::min<size_t>(top.size(), 8);
  std::partial_sort(top.begin(), top.begin() + shown, top.end(),
                    [](const auto& a, const auto& b) {
                      return a.second.count > b.second.count;
                    });
  std::string line = fmt::format(
      "ResolveFunction in {} ms: {} non-local returns landed in a live "
      "frame, {} lookups through the general path, {} answered from the "
      "cache; {} distinct (from, to); most often (from, to, landing "
      "function, return address the returning function was given, recorded "
      "frames skipped):",
      elapsed, log.landed, log.general, log.cache_hits, top.size());
  for (size_t i = 0; i < shown; ++i) {
    line += fmt::format(" from {:08X} to {:08X} in {:08X} given {:08X} "
                        "skipped {} x{};",
                        uint32_t(top[i].first >> 32), uint32_t(top[i].first),
                        top[i].second.landing, top[i].second.expected,
                        top[i].second.skipped, top[i].second.count);
  }
  XELOGI("{}", line);
  log.window_start_ms = now;
  log.landed = log.general = log.cache_hits = 0;
  log.misses.clear();
}
}  // namespace

// hakuX-Boosted: a return to a return site inside a function for which the
// call records name no landing frame. In a title that can be a jump that is
// not a longjmp at all; in the longjmp tests it means the records or the
// stack pointer the search was given are wrong, and the test would pass
// all the same, through the general path. So it is counted, and a setting
// for the tests makes it a self-check mismatch.
void NoteUnconfirmedLanding(uint32_t target, uint32_t function) {
  compiler::translation_stats.longjmp_unconfirmed.fetch_add(
      1, std::memory_order_relaxed);
  if (cvars::a64_longjmp_unconfirmed_is_mismatch) {
    compiler::translation_stats.verify_mismatches.fetch_add(
        1, std::memory_order_relaxed);
    XELOGE(
        "a64_longjmp_unconfirmed_is_mismatch: return to {:08X} in {:08X} "
        "with no landing frame confirmed",
        target, function);
  }
}

// hakuX-Boosted: log_return_misses. A return resumed on its landing frame
// was a return the compare in the returning function did not recognise.
// Keyed by the return site and the call before it (a bl's target; 1 for
// bctrl, 2 for blrl, 0 for anything else), with the frames dropped on the
// way (1: the callee's own return missed; more: frames were left on the
// host stack above the callee's).
void NoteReturnMiss(Memory* memory, uint32_t return_site, uint32_t landing,
                    uint64_t dropped) {
  if (!cvars::log_return_misses) {
    return;
  }
  uint32_t callee = 0;
  if (return_site >= 4) {
    const uint32_t call = xe::load_and_swap<uint32_t>(
        memory->TranslateVirtual(return_site - 4));
    if ((call >> 26) == 18 && (call & 1)) {
      const int32_t offset = int32_t(call << 6) >> 6 & ~3;
      callee = ((call & 2) ? 0 : return_site - 4) + uint32_t(offset);
    } else if (call == 0x4E800421) {
      callee = 1;
    } else if (call == 0x4E800021) {
      callee = 2;
    }
  }
  struct Entry {
    uint64_t count = 0;
    uint64_t dropped = 0;
    uint32_t landing = 0;
  };
  static std::mutex mutex;
  static std::unordered_map<uint64_t, Entry> entries;
  static uint64_t total = 0;
  static auto last = std::chrono::steady_clock::now();
  std::lock_guard<std::mutex> lock(mutex);
  auto& e = entries[(uint64_t(callee) << 32) | return_site];
  ++e.count;
  e.dropped += dropped;
  e.landing = landing;
  ++total;
  const auto now = std::chrono::steady_clock::now();
  if (now - last < std::chrono::seconds(5)) {
    return;
  }
  last = now;
  std::vector<std::pair<uint64_t, Entry>> top(entries.begin(), entries.end());
  const size_t n = std::min<size_t>(12, top.size());
  std::partial_sort(top.begin(), top.begin() + n, top.end(),
                    [](const auto& a, const auto& b) {
                      return a.second.count > b.second.count;
                    });
  std::string line = fmt::format(
      "log_return_misses: {} in the last 5 s at {} sites; top:", total,
      entries.size());
  for (size_t k = 0; k < n; ++k) {
    const uint32_t c = uint32_t(top[k].first >> 32);
    const uint32_t site = uint32_t(top[k].first);
    const Entry& v = top[k].second;
    line += fmt::format(" | {} x site {:08X} in {:08X} after {} (frames dropped {:.2f})",
                        v.count, site, v.landing,
                        c == 0   ? std::string("other")
                        : c == 1 ? std::string("bctrl")
                        : c == 2 ? std::string("blrl")
                                 : fmt::format("bl {:08X}", c),
                        double(v.dropped) / double(v.count));
  }
  XELOGI("{}", line);
  entries.clear();
  total = 0;
}

// ==========================================================================
// A64HelperEmitter — generates thunks using xbyak_aarch64.
// ==========================================================================
class A64HelperEmitter : public A64Emitter {
 public:
  A64HelperEmitter(A64Backend* backend, XbyakA64Allocator* allocator);

  // hakuX-Boosted: FPCR <- the guest scalar mode's value, after a host call.
  void EmitGuestFpcrRestore();

  HostToGuestThunk EmitHostToGuestThunk();
  GuestToHostThunk EmitGuestToHostThunk();
  GuestToHostThunk EmitGuestToHostLeanThunk();  // hakuX-Boosted
  void* EmitPreemptYieldThunk(void* guest_to_host_thunk);  // hakuX-Boosted
  ResolveFunctionThunk EmitResolveFunctionThunk();
  void* EmitGuestAndHostSynchronizeStackHelper();
  void* EmitFrameChainResumeHelper();  // hakuX-Boosted
};

A64HelperEmitter::A64HelperEmitter(A64Backend* backend,
                                   XbyakA64Allocator* allocator)
    : A64Emitter(backend, allocator) {}

// hakuX-Boosted: host callbacks may change FPCR, so the guest scalar value is
// put back before translated code resumes. x19 (backend context) is
// callee-saved and survives the host call. With a64_thunk_fpcr_compare the
// write is skipped when FPCR already holds that value: FPCR is a 64-bit
// register whose upper half reads as zero, and w11's load zero-extends, so
// the 64-bit compare is exact. Clobbers x10, x11 and the flags, all free
// here (the host function has just returned).
void A64HelperEmitter::EmitGuestFpcrRestore() {
  ldr(w11,
      ptr(x19, static_cast<uint32_t>(offsetof(A64BackendContext, fpcr_fpu))));
  if (cvars::a64_thunk_fpcr_compare) {
    mrs(x10, 3, 3, 4, 4, 0);  // mrs x10, FPCR
    cmp(x10, x11);
    // Skip the one instruction that follows.
    CodeGenerator::b(Xbyak_aarch64::EQ, 8);
  }
  msr(3, 3, 4, 4, 0, x11);
}

// --------------------------------------------------------------------------
// HostToGuestThunk
// --------------------------------------------------------------------------
// Called from host C++ code to enter JIT'd guest code.
//   x0 = target machine code address
//   x1 = PPCContext* (arg0)
//   x2 = return address value (arg1)
//
// ARM64 AAPCS64 calling convention:
//   Caller-saved: x0-x18, v0-v7, v16-v31
//   Callee-saved: x19-x28, x29(FP), x30(LR), d8-d15
//
// We save all callee-saved regs, set up context (x20) and membase (x21),
// then call the target. On return, restore and return to host.
HostToGuestThunk A64HelperEmitter::EmitHostToGuestThunk() {
  struct {
    size_t prolog;
    size_t prolog_stack_alloc;
    size_t body;
    size_t epilog;
    size_t tail;
  } code_offsets = {};

  code_offsets.prolog = getSize();

  // Allocate thunk stack frame.
  // Save x29(FP) and x30(LR) first, then callee-saved GPRs and NEON regs.
  const size_t thunk_stack = StackLayout::THUNK_STACK_SIZE;

  // sub sp, sp, #thunk_stack
  sub(sp, sp, static_cast<uint32_t>(thunk_stack));
  code_offsets.prolog_stack_alloc = getSize();

  // Save callee-saved GPRs: x19-x28, x29, x30
  stp(x19, x20, ptr(sp, 0x00));
  stp(x21, x22, ptr(sp, 0x10));
  stp(x23, x24, ptr(sp, 0x20));
  stp(x25, x26, ptr(sp, 0x30));
  stp(x27, x28, ptr(sp, 0x40));
  stp(x29, x30, ptr(sp, 0x50));

  // Save callee-saved NEON regs: full q8-q15 (JIT uses all 128 bits).
  stp(Xbyak_aarch64::QReg(8), Xbyak_aarch64::QReg(9), ptr(sp, 0x60));
  stp(Xbyak_aarch64::QReg(10), Xbyak_aarch64::QReg(11), ptr(sp, 0x80));
  stp(Xbyak_aarch64::QReg(12), Xbyak_aarch64::QReg(13), ptr(sp, 0xA0));
  stp(Xbyak_aarch64::QReg(14), Xbyak_aarch64::QReg(15), ptr(sp, 0xC0));

  code_offsets.body = getSize();

  // Set up guest execution state.
  // x20 = context (PPCContext*)
  mov(x20, x1);
  // x19 = backend context (immediately before PPCContext in memory)
  sub(x19, x20, static_cast<uint32_t>(sizeof(A64BackendContext)));
  // x21 = virtual_membase (loaded from context)
  ldr(x21, ptr(x20, static_cast<int32_t>(
                        offsetof(ppc::PPCContext, virtual_membase))));
  // Restore the guest scalar FPCR on every host->guest entry so host-side
  // work done before the call can't leak a stale rounding / non-IEEE mode.
  ldr(w11,
      ptr(x19, static_cast<uint32_t>(offsetof(A64BackendContext, fpcr_fpu))));
  msr(3, 3, 4, 4, 0, x11);
  // x0 still holds target, x2 holds return address.
  // The guest function's prolog stores x0 to GUEST_RET_ADDR on its stack
  // frame. Move the target to a scratch reg and put the guest return
  // address into x0.
  mov(x9, x0);  // x9 = target (scratch reg)
  // Pass guest return address in x0 (convention for guest function entry).
  mov(x0, x2);  // x0 = guest return address
  if (A64Emitter::frame_chain()) {
    // hakuX-Boosted: the frame chain of this entry into guest code starts
    // here (x29 was saved above and comes back in the epilog).
    mov(x29, 0);
  }
  // hakuX-Boosted: a64_shared_guest_registers. Guest code has them in
  // x22 upward (saved above for the host); host code has them in the
  // context.
  EmitSharedGprsFromContext();

  // Call the guest function.
  blr(x9);
  EmitSharedGprsToContext();  // hakuX-Boosted

  code_offsets.epilog = getSize();

  // Restore callee-saved NEON regs (full q8-q15).
  ldp(Xbyak_aarch64::QReg(14), Xbyak_aarch64::QReg(15), ptr(sp, 0xC0));
  ldp(Xbyak_aarch64::QReg(12), Xbyak_aarch64::QReg(13), ptr(sp, 0xA0));
  ldp(Xbyak_aarch64::QReg(10), Xbyak_aarch64::QReg(11), ptr(sp, 0x80));
  ldp(Xbyak_aarch64::QReg(8), Xbyak_aarch64::QReg(9), ptr(sp, 0x60));

  // Restore callee-saved GPRs.
  ldp(x29, x30, ptr(sp, 0x50));
  ldp(x27, x28, ptr(sp, 0x40));
  ldp(x25, x26, ptr(sp, 0x30));
  ldp(x23, x24, ptr(sp, 0x20));
  ldp(x21, x22, ptr(sp, 0x10));
  ldp(x19, x20, ptr(sp, 0x00));

  // Deallocate stack.
  add(sp, sp, static_cast<uint32_t>(thunk_stack));
  ret();

  code_offsets.tail = getSize();

  EmitFunctionInfo func_info = {};
  func_info.code_size.total = getSize();
  func_info.code_size.prolog = code_offsets.body - code_offsets.prolog;
  func_info.code_size.body = code_offsets.epilog - code_offsets.body;
  func_info.code_size.epilog = code_offsets.tail - code_offsets.epilog;
  func_info.code_size.tail = getSize() - code_offsets.tail;
  func_info.prolog_stack_alloc_offset =
      code_offsets.prolog_stack_alloc - code_offsets.prolog;
  func_info.stack_size = thunk_stack;
  func_info.lr_save_offset = 0x058;  // stp x29, x30, [sp, #0x50]

  void* fn = Emplace(func_info);
  return reinterpret_cast<HostToGuestThunk>(fn);
}

// --------------------------------------------------------------------------
// GuestToHostThunk
// --------------------------------------------------------------------------
// Called from guest JIT code to transition into a host (C++) function.
//   x0 = target host function
//   x1 = arg0
//   x2 = arg1
//
// We save volatile guest registers that we need to preserve across the
// host call, then call the host function with context as the first arg.
GuestToHostThunk A64HelperEmitter::EmitGuestToHostThunk() {
  struct {
    size_t prolog;
    size_t prolog_stack_alloc;
    size_t body;
    size_t epilog;
    size_t tail;
  } code_offsets = {};

  code_offsets.prolog = getSize();

  // The guest JIT uses v4-v15, v16-v31 as allocatable VEC regs.
  // v0-v7, v16-v31 are caller-saved in AAPCS64 (fully clobbered by C).
  // v8-v15 lower 64 bits are callee-saved, but upper 64 bits are not.
  // We must save all guest-allocated VEC regs (full 128-bit Q regs).
  // GPRs x19-x28 are callee-saved in AAPCS64, so the C function preserves them.
  //
  // Stack layout:
  //   q4, q5       sp + 0x000  (32 bytes)
  //   q6, q7       sp + 0x020
  //   q8, q9       sp + 0x040
  //   q10, q11     sp + 0x060
  //   q12, q13     sp + 0x080
  //   q14, q15     sp + 0x0A0
  //   q16, q17     sp + 0x0C0
  //   q18, q19     sp + 0x0E0
  //   q20, q21     sp + 0x100
  //   q22, q23     sp + 0x120
  //   q24, q25     sp + 0x140
  //   q26, q27     sp + 0x160
  //   q28, q29     sp + 0x180
  //   q30, q31     sp + 0x1A0
  //   x29, x30     sp + 0x1C0
  //   Total: 0x1D0 = 464 bytes (16-byte aligned)
  // hakuX-Boosted: with a64_extended_gpr_pool, x9-x15 above that (they may
  // hold HIR values or pinned guest registers at a call from inside a
  // sequence, and a C function does not keep them):
  //   x9, x10      sp + 0x1D0
  //   x11, x12     sp + 0x1E0
  //   x13, x14     sp + 0x1F0
  //   x15          sp + 0x200
  //   Total: 0x210 = 528 bytes
  const bool save_extended = A64Emitter::extended_gpr_pool();
  // hakuX-Boosted: a64_scratch_gpr_pool: x4-x7 at sp + 0x208 to 0x220.
  const bool save_scratch = A64Emitter::scratch_gpr_pool();
  const size_t g2h_stack = save_scratch ? 560 : save_extended ? 528 : 464;
  sub(sp, sp, static_cast<uint32_t>(g2h_stack));
  code_offsets.prolog_stack_alloc = getSize();

  // Save guest-allocated VEC regs (full Q = 128-bit).
  stp(Xbyak_aarch64::QReg(4), Xbyak_aarch64::QReg(5), ptr(sp, 0x000));
  stp(Xbyak_aarch64::QReg(6), Xbyak_aarch64::QReg(7), ptr(sp, 0x020));
  stp(Xbyak_aarch64::QReg(8), Xbyak_aarch64::QReg(9), ptr(sp, 0x040));
  stp(Xbyak_aarch64::QReg(10), Xbyak_aarch64::QReg(11), ptr(sp, 0x060));
  stp(Xbyak_aarch64::QReg(12), Xbyak_aarch64::QReg(13), ptr(sp, 0x080));
  stp(Xbyak_aarch64::QReg(14), Xbyak_aarch64::QReg(15), ptr(sp, 0x0A0));
  stp(Xbyak_aarch64::QReg(16), Xbyak_aarch64::QReg(17), ptr(sp, 0x0C0));
  stp(Xbyak_aarch64::QReg(18), Xbyak_aarch64::QReg(19), ptr(sp, 0x0E0));
  stp(Xbyak_aarch64::QReg(20), Xbyak_aarch64::QReg(21), ptr(sp, 0x100));
  stp(Xbyak_aarch64::QReg(22), Xbyak_aarch64::QReg(23), ptr(sp, 0x120));
  stp(Xbyak_aarch64::QReg(24), Xbyak_aarch64::QReg(25), ptr(sp, 0x140));
  stp(Xbyak_aarch64::QReg(26), Xbyak_aarch64::QReg(27), ptr(sp, 0x160));
  stp(Xbyak_aarch64::QReg(28), Xbyak_aarch64::QReg(29), ptr(sp, 0x180));
  stp(Xbyak_aarch64::QReg(30), Xbyak_aarch64::QReg(31), ptr(sp, 0x1A0));
  // Save x29/x30 (FP/LR).
  stp(x29, x30, ptr(sp, 0x1C0));
  if (save_extended) {
    stp(x9, x10, ptr(sp, 0x1D0));
    stp(x11, x12, ptr(sp, 0x1E0));
    stp(x13, x14, ptr(sp, 0x1F0));
    str(x15, ptr(sp, 0x200));
  }
  if (save_scratch) {
    // (Singly: a paired store reaches 504 bytes.)
    str(x4, ptr(sp, 0x208));
    str(x5, ptr(sp, 0x210));
    str(x6, ptr(sp, 0x218));
    str(x7, ptr(sp, 0x220));
  }

  code_offsets.body = getSize();

  // Call host function.
  // AAPCS64: x0=first arg. We set x0=context (from x20).
  // hakuX-Boosted: a64_shared_guest_registers. The host function reads
  // and writes guest registers in the context.
  EmitSharedGprsToContext();
  mov(x9, x0);   // x9 = target function (scratch; saved above if it counts)
  mov(x0, x20);  // x0 = PPCContext* (our context reg)
  // x1, x2, x3 already hold args from the caller.
  blr(x9);
  EmitSharedGprsFromContext();

  // Host callbacks may change FPCR. Restore the guest scalar FPCR before
  // resuming the JIT so later guest ops observe the cached PPC mode.
  // x19 (backend context) is callee-saved, so it survives the host call.
  EmitGuestFpcrRestore();  // hakuX-Boosted: was the ldr and msr, inline

  code_offsets.epilog = getSize();

  // Restore.
  if (save_scratch) {
    ldr(x7, ptr(sp, 0x220));
    ldr(x6, ptr(sp, 0x218));
    ldr(x5, ptr(sp, 0x210));
    ldr(x4, ptr(sp, 0x208));
  }
  if (save_extended) {
    ldr(x15, ptr(sp, 0x200));
    ldp(x13, x14, ptr(sp, 0x1F0));
    ldp(x11, x12, ptr(sp, 0x1E0));
    ldp(x9, x10, ptr(sp, 0x1D0));
  }
  ldp(x29, x30, ptr(sp, 0x1C0));
  ldp(Xbyak_aarch64::QReg(30), Xbyak_aarch64::QReg(31), ptr(sp, 0x1A0));
  ldp(Xbyak_aarch64::QReg(28), Xbyak_aarch64::QReg(29), ptr(sp, 0x180));
  ldp(Xbyak_aarch64::QReg(26), Xbyak_aarch64::QReg(27), ptr(sp, 0x160));
  ldp(Xbyak_aarch64::QReg(24), Xbyak_aarch64::QReg(25), ptr(sp, 0x140));
  ldp(Xbyak_aarch64::QReg(22), Xbyak_aarch64::QReg(23), ptr(sp, 0x120));
  ldp(Xbyak_aarch64::QReg(20), Xbyak_aarch64::QReg(21), ptr(sp, 0x100));
  ldp(Xbyak_aarch64::QReg(18), Xbyak_aarch64::QReg(19), ptr(sp, 0x0E0));
  ldp(Xbyak_aarch64::QReg(16), Xbyak_aarch64::QReg(17), ptr(sp, 0x0C0));
  ldp(Xbyak_aarch64::QReg(14), Xbyak_aarch64::QReg(15), ptr(sp, 0x0A0));
  ldp(Xbyak_aarch64::QReg(12), Xbyak_aarch64::QReg(13), ptr(sp, 0x080));
  ldp(Xbyak_aarch64::QReg(10), Xbyak_aarch64::QReg(11), ptr(sp, 0x060));
  ldp(Xbyak_aarch64::QReg(8), Xbyak_aarch64::QReg(9), ptr(sp, 0x040));
  ldp(Xbyak_aarch64::QReg(6), Xbyak_aarch64::QReg(7), ptr(sp, 0x020));
  ldp(Xbyak_aarch64::QReg(4), Xbyak_aarch64::QReg(5), ptr(sp, 0x000));

  add(sp, sp, static_cast<uint32_t>(g2h_stack));
  ret();

  code_offsets.tail = getSize();

  EmitFunctionInfo func_info = {};
  func_info.code_size.total = getSize();
  func_info.code_size.prolog = code_offsets.body - code_offsets.prolog;
  func_info.code_size.body = code_offsets.epilog - code_offsets.body;
  func_info.code_size.epilog = code_offsets.tail - code_offsets.epilog;
  func_info.code_size.tail = getSize() - code_offsets.tail;
  func_info.prolog_stack_alloc_offset =
      code_offsets.prolog_stack_alloc - code_offsets.prolog;
  func_info.stack_size = g2h_stack;
  func_info.lr_save_offset = 0x1C8;  // stp x29, x30, [sp, #0x1C0]

  void* fn = Emplace(func_info);
  return reinterpret_cast<GuestToHostThunk>(fn);
}

// --------------------------------------------------------------------------
// GuestToHostLeanThunk (hakuX-Boosted)
// --------------------------------------------------------------------------
// The same contract as GuestToHostThunk (x0 = target host function, x1/x2 =
// arguments; the target is called with the PPCContext* first) for call sites
// where no guest value is held in a vector register across the call, so the
// 28 Q registers the full thunk saves and restores need not be touched.
//
// What still has to survive the host function, and why it does:
//   x19, x20, x21 (backend context, context, membase) and the allocatable
//   x22-x28 are callee-saved under AAPCS64, so the host function preserves
//   them; the full thunk does not save them either.
//   x29/x30 are saved here, as there.
//   FPCR is restored to the guest scalar mode, as there.
//   v4-v31: not preserved. Only CallExtern uses this thunk, and only when the
//   CALL_EXTERN is the last instruction of its HIR block (A64Emitter::
//   CallExtern checks). HIR values never outlive their block (the register
//   allocator resets at each block and asserts that every use is in the
//   defining block), so no value is live after the call in this function;
//   and the guest caller of this function reached it through a guest call,
//   across which nothing is live either, since translated functions use
//   v4-v31 and x22-x28 freely without saving them. A host caller came in
//   through HostToGuestThunk, which preserves what AAPCS64 asks of us.
GuestToHostThunk A64HelperEmitter::EmitGuestToHostLeanThunk() {
  struct {
    size_t prolog;
    size_t prolog_stack_alloc;
    size_t body;
    size_t epilog;
    size_t tail;
  } code_offsets = {};

  code_offsets.prolog = getSize();

  // x29, x30 at sp + 0x0; 16 bytes keeps SP 16-byte aligned.
  const size_t lean_stack = 16;
  sub(sp, sp, static_cast<uint32_t>(lean_stack));
  code_offsets.prolog_stack_alloc = getSize();
  stp(x29, x30, ptr(sp, 0x0));

  code_offsets.body = getSize();

  EmitSharedGprsToContext();  // hakuX-Boosted: as in the full thunk
  mov(x9, x0);   // x9 = target function (scratch)
  mov(x0, x20);  // x0 = PPCContext*
  // x1, x2 already hold the arguments.
  blr(x9);
  EmitSharedGprsFromContext();

  // As in the full thunk: the host function may have changed FPCR.
  EmitGuestFpcrRestore();

  code_offsets.epilog = getSize();

  ldp(x29, x30, ptr(sp, 0x0));
  add(sp, sp, static_cast<uint32_t>(lean_stack));
  ret();

  code_offsets.tail = getSize();

  EmitFunctionInfo func_info = {};
  func_info.code_size.total = getSize();
  func_info.code_size.prolog = code_offsets.body - code_offsets.prolog;
  func_info.code_size.body = code_offsets.epilog - code_offsets.body;
  func_info.code_size.epilog = code_offsets.tail - code_offsets.epilog;
  func_info.code_size.tail = getSize() - code_offsets.tail;
  func_info.prolog_stack_alloc_offset =
      code_offsets.prolog_stack_alloc - code_offsets.prolog;
  func_info.stack_size = lean_stack;
  func_info.lr_save_offset = 0x8;  // stp x29, x30, [sp, #0x0]

  void* fn = Emplace(func_info);
  return reinterpret_cast<GuestToHostThunk>(fn);
}

// --------------------------------------------------------------------------
// hakuX-Boosted: PreemptYieldThunk
// --------------------------------------------------------------------------
// What a preemption check does once its flag is found set (A64Emitter::
// EmitPreemptCheck): clear the flag and, if the scheduler has installed its
// handler, call it through the guest-to-host thunk. Every check used to
// carry these instructions itself in the tail of its function, about a
// dozen for each loop head and function entry; they are here once, and a
// check's own tail is the call of this (with the write-back and reload of
// the pinned registers round it, which differ from site to site).
//
// On entry: x20 = context, x30 = the return address in the check's tail.
// x0, x16 and x17 are free there (a check sits at a block's head, where no
// value is live). Everything else is left as the guest-to-host thunk leaves
// it.
void* A64HelperEmitter::EmitPreemptYieldThunk(void* guest_to_host_thunk) {
  struct {
    size_t prolog;
    size_t prolog_stack_alloc;
    size_t body;
    size_t epilog;
    size_t tail;
  } code_offsets = {};
  code_offsets.prolog = getSize();
  const size_t stack = 16;
  sub(sp, sp, static_cast<uint32_t>(stack));
  code_offsets.prolog_stack_alloc = getSize();
  stp(x29, x30, ptr(sp, 0x0));
  code_offsets.body = getSize();

  static_assert(offsetof(ppc::PPCContext, preempt_requested) < 4096);
  strb(wzr, ptr(x20, static_cast<uint32_t>(
                         offsetof(ppc::PPCContext, preempt_requested))));
  // Null until the scheduler starts, and a stale flag can reach here after
  // it shuts down, so check before calling.
  Xbyak_aarch64::Label done;
  mov(x0, reinterpret_cast<uint64_t>(&xe::cpu::backend::preempt_yield_handler));
  ldr(x0, ptr(x0));
  cbz(x0, done);
  mov(x16, reinterpret_cast<uint64_t>(guest_to_host_thunk));
  blr(x16);
  L(done);

  code_offsets.epilog = getSize();
  ldp(x29, x30, ptr(sp, 0x0));
  add(sp, sp, static_cast<uint32_t>(stack));
  ret();
  code_offsets.tail = getSize();

  EmitFunctionInfo func_info = {};
  func_info.code_size.total = getSize();
  func_info.code_size.prolog = code_offsets.body - code_offsets.prolog;
  func_info.code_size.body = code_offsets.epilog - code_offsets.body;
  func_info.code_size.epilog = code_offsets.tail - code_offsets.epilog;
  func_info.code_size.tail = getSize() - code_offsets.tail;
  func_info.prolog_stack_alloc_offset =
      code_offsets.prolog_stack_alloc - code_offsets.prolog;
  func_info.stack_size = stack;
  func_info.lr_save_offset = 0x8;  // stp x29, x30, [sp, #0x0]
  return Emplace(func_info);
}

// --------------------------------------------------------------------------
// ResolveFunctionThunk
// --------------------------------------------------------------------------
// Called when guest code calls an unresolved function address.
// The indirection table initially points all entries here.
// We call ResolveFunction to compile/lookup the target, then jump to it.
//
// On entry from the indirection table:
//   w16 = guest PPC address (loaded by the call sequence)
//   x20 = context
//   x30 = return address (from the BLR that got us here)
ResolveFunctionThunk A64HelperEmitter::EmitResolveFunctionThunk() {
  struct {
    size_t prolog;
    size_t prolog_stack_alloc;
    size_t body;
    size_t epilog;
    size_t tail;
  } code_offsets = {};

  code_offsets.prolog = getSize();

  const size_t thunk_stack = StackLayout::THUNK_STACK_SIZE;
  sub(sp, sp, static_cast<uint32_t>(thunk_stack));
  code_offsets.prolog_stack_alloc = getSize();

  // Save x29/x30 and x0 (guest return address, needed by the resolved
  // function's prolog). x19 is callee-saved so it survives the C call.
  stp(x29, x30, ptr(sp, 0x50));
  stp(x0, x19, ptr(sp, 0x00));  // save x0 (guest ret addr) and x19

  code_offsets.body = getSize();

  if (A64Emitter::frame_chain()) {
    // hakuX-Boosted: where ResolveFunction's walk of the frames starts.
    str(x29, ptr(x19, static_cast<uint32_t>(
                          offsetof(A64BackendContext, resolve_frame))));
  }
  // hakuX-Boosted: a64_shared_guest_registers. ResolveFunction reads the
  // guest stack pointer (and changes no guest register; a host function
  // keeps x22 upward).
  EmitSharedGprsToContext();
  // Call ResolveFunction(context, target_address).
  mov(x0, x20);  // x0 = PPCContext*
  mov(x1, x16);  // x1 = guest address (32-bit in w16)
  // Load address of ResolveFunction.
  mov(x9, reinterpret_cast<uint64_t>(&ResolveFunction));
  blr(x9);
  // x0 now holds the resolved host machine code address.
  mov(x9, x0);

  code_offsets.epilog = getSize();

  // Restore x0 (guest return address) and saved regs.
  ldp(x0, x19, ptr(sp, 0x00));
  ldp(x29, x30, ptr(sp, 0x50));
  add(sp, sp, static_cast<uint32_t>(thunk_stack));

  cbz(x9, 8);   // skip br x9 if null, fall through to brk
  br(x9);       // Jump to the resolved function (tail call — preserves LR).
  brk(0xF000);  // Resolution failed — trap for debugging.

  code_offsets.tail = getSize();

  EmitFunctionInfo func_info = {};
  func_info.code_size.total = getSize();
  func_info.code_size.prolog = code_offsets.body - code_offsets.prolog;
  func_info.code_size.body = code_offsets.epilog - code_offsets.body;
  func_info.code_size.epilog = code_offsets.tail - code_offsets.epilog;
  func_info.code_size.tail = getSize() - code_offsets.tail;
  func_info.prolog_stack_alloc_offset =
      code_offsets.prolog_stack_alloc - code_offsets.prolog;
  func_info.stack_size = thunk_stack;
  func_info.lr_save_offset = 0x058;  // stp x29, x30, [sp, #0x50]

  void* fn = Emplace(func_info);
  return reinterpret_cast<ResolveFunctionThunk>(fn);
}

// --------------------------------------------------------------------------
// GuestAndHostSynchronizeStackHelper
// --------------------------------------------------------------------------
// Called when ResolveFunction detected a longjmp return-site reentry. Restores
// the host SP for the existing frame and jumps back to the caller.
//
// On entry (set by the tail-emitted sync check in the guest function):
//   x8  = return address (where to jump after fixup)
//   x19 = A64BackendContext*
void* A64HelperEmitter::EmitGuestAndHostSynchronizeStackHelper() {
  using namespace Xbyak_aarch64;
  struct {
    size_t prolog;
    size_t prolog_stack_alloc;
    size_t body;
    size_t epilog;
    size_t tail;
  } code_offsets = {};

  code_offsets.prolog = getSize();
  code_offsets.prolog_stack_alloc = getSize();
  code_offsets.body = getSize();

  // x19 = backend context pointer (already set up by HostToGuestThunk)

  // hakuX-Boosted: with a64_extended_gpr_pool the return site this helper
  // goes back to runs with pinned guest registers loaded, possibly in
  // x9-x15, so the helper works in x1-x5 there (free after a guest call).
  // The comments below name the registers of the original form.
  const bool low = A64Emitter::extended_gpr_pool();
  const XReg x10 = XReg(low ? 1 : 10);
  const WReg w11 = WReg(low ? 2 : 11);
  const WReg w13 = WReg(low ? 3 : 13);
  // (x17 and w2, not x4 and w5: a64_scratch_gpr_pool hands x4-x7 out. x17
  // brought the helper's address here and is free; w2's count is dead by
  // the time the zero is needed.)
  const XReg x14 = XReg(low ? 17 : 14);
  const WReg w14 = WReg(low ? 17 : 14);
  const WReg w15 = WReg(low ? 2 : 15);

  // x10 = stackpoints array pointer
  ldr(x10, ptr(x19, static_cast<uint32_t>(
                        offsetof(A64BackendContext, stackpoints))));
  // w11 = current_stackpoint_depth
  ldr(w11, ptr(x19, static_cast<uint32_t>(offsetof(A64BackendContext,
                                                   current_stackpoint_depth))));

  // w13 = target depth computed by ResolveFunction.
  ldr(w13, ptr(x19, static_cast<uint32_t>(offsetof(
                        A64BackendContext, pending_stackpoint_sync_depth))));
  auto& underflow = NewCachedLabel();

  cbz(x10, underflow);
  // A zero target means this helper was called without a pending repair.
  cbz(w13, underflow);
  // The pending target must not be deeper than the current live depth.
  cmp(w13, w11);
  b(HI, underflow);

  // x14 = &stackpoints[target_depth - 1]
  sub(w13, w13, 1);

  mov(w14, static_cast<uint32_t>(sizeof(A64BackendStackpoint)));
  umull(x14, w13, w14);
  add(x14, x10, x14);

  // Restore host SP from stackpoints[index].host_stack_. A64 stackpoints are
  // recorded after the function frame allocation, so this is already the SP
  // expected by the return-site code.
  ldr(x16, ptr(x14, static_cast<uint32_t>(
                        offsetof(A64BackendStackpoint, host_stack_))));
  mov(sp, x16);
  if (A64Emitter::frame_chain()) {
    // hakuX-Boosted: a64_frame_chain_verify. A function's x29 is its stack
    // pointer.
    mov(x29, x16);
  }

  // Update current_stackpoint_depth = index + 1
  // (the entry we restored to has been consumed)
  add(w13, w13, 1);
  str(w13, ptr(x19, static_cast<uint32_t>(offsetof(A64BackendContext,
                                                   current_stackpoint_depth))));
  mov(w15, 0);
  str(w15, ptr(x19, static_cast<uint32_t>(offsetof(
                        A64BackendContext, pending_stackpoint_sync_depth))));

  // Jump back to the caller.
  br(x8);

  L(underflow);
  // Should be impossible — stackpoint array underflowed.
  brk(0xF001);  // assertion failure

  code_offsets.epilog = getSize();
  code_offsets.tail = getSize();

  EmitFunctionInfo func_info = {};
  func_info.code_size.total = getSize();
  func_info.code_size.prolog = code_offsets.body - code_offsets.prolog;
  func_info.code_size.body = code_offsets.epilog - code_offsets.body;
  func_info.code_size.epilog = code_offsets.tail - code_offsets.epilog;
  func_info.code_size.tail = getSize() - code_offsets.tail;
  func_info.prolog_stack_alloc_offset =
      code_offsets.prolog_stack_alloc - code_offsets.prolog;
  func_info.stack_size = 0;

  return Emplace(func_info);
}

// hakuX-Boosted: a64_frame_chain. What ResolveFunction answers with for a
// non-local return: the landing function's frame becomes the stack pointer
// and x29 again, and its return site (or that site's stub, when it keeps
// guest registers in host registers) is jumped to. x16 is free at any
// branch between functions.
void* A64HelperEmitter::EmitFrameChainResumeHelper() {
  ldr(x16, ptr(x19, static_cast<uint32_t>(offsetof(A64BackendContext,
                                                   pending_resume_frame))));
  mov(sp, x16);
  mov(x29, x16);
  ldr(x16, ptr(x19, static_cast<uint32_t>(offsetof(A64BackendContext,
                                                   pending_resume_address))));
  br(x16);

  EmitFunctionInfo func_info = {};
  func_info.code_size.total = getSize();
  func_info.code_size.body = getSize();
  func_info.stack_size = 0;
  return Emplace(func_info);
}

// ==========================================================================
// Reservation helpers. A global per-granule generation counter so
// cross-thread stores invalidate other threads' reservations. A CAS on the
// value alone would be ABA-vulnerable, and so is checking the generation and
// then storing: a thread descheduled in between misses every store made
// meanwhile. The check and the store share one exclusive window instead (see
// the native stwcx. in a64_seq_memory.cc).
// ==========================================================================
namespace {

A64BackendContext* BackendContextFromRawContext(void* raw_context) {
  return reinterpret_cast<A64BackendContext*>(
      reinterpret_cast<uint8_t*>(raw_context) - sizeof(A64BackendContext));
}

std::atomic<uint32_t>& ReserveGranule(ReserveHelper* reserve_helper,
                                      uint32_t guest_address) {
  const uint32_t granule = guest_address >> A64_RESERVE_GRANULE_SHIFT;
  return reserve_helper->generations[granule & A64_RESERVE_ENTRY_MASK];
}

extern "C" uint64_t TryAcquireReservationHelper(void* raw_context,
                                                uint64_t guest_address) {
  auto* bctx = BackendContextFromRawContext(raw_context);
  auto& granule =
      ReserveGranule(bctx->reserve_helper_, uint32_t(guest_address));
  // snapshot the generation first, the acquire pins the value read after
  bctx->reserve_generation = granule.load(std::memory_order_acquire);
  bctx->reserve_address = uint32_t(guest_address);
  // lwarx replaces any reservation this thread already held
  bctx->flags |= 1u << kA64BackendHasReserveBit;
  return 1;
}

template <typename T>
T ReservedLoadImpl(ppc::PPCContext* context, uint32_t address) {
  T* host_address = context->TranslateVirtual<T*>(address);
  TryAcquireReservationHelper(context, address);
  auto* bctx = BackendContextFromRawContext(context);
  const T raw = *host_address;
  bctx->cached_reserve_value_ = static_cast<uint64_t>(raw);
  return xe::byte_swap(raw);
}

// hakuX-Boosted (from Xendroid+ 3a76eef78, AGPL-3.0): see the native stwcx.
// in a64_seq_memory.cc.
// Stores |value| if the generation is still |generation| and the word still
// |expected|, both checked between the ldaxr and the stlxr of the word, so a
// context switch or a store to it before the store fails and checks again.
// After a few failed exclusive stores (a core whose monitor the generation
// load clears) it falls back to checking the generation, then one CAS.
template <typename T>
bool StoreIfUnchanged(std::atomic<uint32_t>* granule, uint32_t generation,
                      volatile T* host, T expected, T value) {
  uint32_t scratch;
  uint32_t status;
  uint32_t tries = 16;
  T current;
  if constexpr (sizeof(T) == sizeof(uint64_t)) {
    __asm__ __volatile__(
        "1: ldaxr %x[cur], [%[host]]\n"
        "   cmp %x[cur], %x[expected]\n"
        "   b.ne 3f\n"
        "   ldr %w[scratch], [%[granule]]\n"
        "   cmp %w[scratch], %w[generation]\n"
        "   b.ne 3f\n"
        "   stlxr %w[status], %x[value], [%[host]]\n"
        "   cbz %w[status], 4f\n"
        "   subs %w[tries], %w[tries], #1\n"
        "   b.ne 1b\n"
        "   mov %w[status], #2\n"
        "   b 5f\n"
        "3: clrex\n"
        "   mov %w[status], #1\n"
        "   b 5f\n"
        "4: mov %w[status], #0\n"
        "5:\n"
        : [cur] "=&r"(current), [scratch] "=&r"(scratch),
          [status] "=&r"(status), [tries] "+r"(tries)
        : [granule] "r"(granule), [generation] "r"(generation),
          [host] "r"(host), [expected] "r"(expected), [value] "r"(value)
        : "cc", "memory");
  } else {
    __asm__ __volatile__(
        "1: ldaxr %w[cur], [%[host]]\n"
        "   cmp %w[cur], %w[expected]\n"
        "   b.ne 3f\n"
        "   ldr %w[scratch], [%[granule]]\n"
        "   cmp %w[scratch], %w[generation]\n"
        "   b.ne 3f\n"
        "   stlxr %w[status], %w[value], [%[host]]\n"
        "   cbz %w[status], 4f\n"
        "   subs %w[tries], %w[tries], #1\n"
        "   b.ne 1b\n"
        "   mov %w[status], #2\n"
        "   b 5f\n"
        "3: clrex\n"
        "   mov %w[status], #1\n"
        "   b 5f\n"
        "4: mov %w[status], #0\n"
        "5:\n"
        : [cur] "=&r"(current), [scratch] "=&r"(scratch),
          [status] "=&r"(status), [tries] "+r"(tries)
        : [granule] "r"(granule), [generation] "r"(generation),
          [host] "r"(host), [expected] "r"(expected), [value] "r"(value)
        : "cc", "memory");
  }
  if (status == 0) {
    return true;
  }
  if (status == 1 ||
      granule->load(std::memory_order_acquire) != generation) {
    return false;
  }
  if constexpr (sizeof(T) == sizeof(uint64_t)) {
    return xe::atomic_cas(uint64_t(expected), uint64_t(value),
                          reinterpret_cast<volatile uint64_t*>(host));
  } else {
    return xe::atomic_cas(uint32_t(expected), uint32_t(value),
                          reinterpret_cast<volatile uint32_t*>(host));
  }
}

template <typename T>
uint64_t ReservedStoreImpl(void* raw_context, uint64_t guest_address,
                           uint64_t host_address, uint64_t value) {
  auto* bctx = BackendContextFromRawContext(raw_context);
  const uint32_t reserve_flag = 1u << kA64BackendHasReserveBit;
  const bool had_reservation = (bctx->flags & reserve_flag) != 0;
  // stwcx. always clears the reservation, stored or not
  bctx->flags &= ~reserve_flag;
  // the reservation must be for the address we're storing to
  if (!had_reservation || bctx->reserve_address != uint32_t(guest_address)) {
    return 0;
  }

  auto& granule =
      ReserveGranule(bctx->reserve_helper_, uint32_t(guest_address));
  // a store to this granule since our lwarx kills the reservation
  const bool stored = StoreIfUnchanged<T>(
      &granule, bctx->reserve_generation,
      reinterpret_cast<volatile T*>(uintptr_t(host_address)),
      T(bctx->cached_reserve_value_), T(value));
  if (stored) {
    // the store landed, so kill other reservations on this granule
    granule.fetch_add(1, std::memory_order_release);
  }
  return stored ? 1 : 0;
}

extern "C" uint64_t ReservedStore32Helper(void* raw_context,
                                          uint64_t guest_address,
                                          uint64_t host_address,
                                          uint64_t value) {
  return ReservedStoreImpl<uint32_t>(raw_context, guest_address, host_address,
                                     value);
}

extern "C" uint64_t ReservedStore64Helper(void* raw_context,
                                          uint64_t guest_address,
                                          uint64_t host_address,
                                          uint64_t value) {
  return ReservedStoreImpl<uint64_t>(raw_context, guest_address, host_address,
                                     value);
}

}  // namespace

uint32_t A64Backend::ReservedLoad32(ppc::PPCContext* context,
                                    uint32_t address) {
  return ReservedLoadImpl<uint32_t>(context, address);
}

uint64_t A64Backend::ReservedLoad64(ppc::PPCContext* context,
                                    uint32_t address) {
  return ReservedLoadImpl<uint64_t>(context, address);
}

bool A64Backend::ReservedStore32(ppc::PPCContext* context, uint32_t address,
                                 uint32_t value) {
  return ReservedStoreImpl<uint32_t>(
             context, address,
             reinterpret_cast<uint64_t>(
                 context->TranslateVirtual<uint32_t*>(address)),
             xe::byte_swap(value)) != 0;
}

bool A64Backend::ReservedStore64(ppc::PPCContext* context, uint32_t address,
                                 uint64_t value) {
  return ReservedStoreImpl<uint64_t>(
             context, address,
             reinterpret_cast<uint64_t>(
                 context->TranslateVirtual<uint64_t*>(address)),
             xe::byte_swap(value)) != 0;
}

// ==========================================================================
// ResolveFunction — runtime function resolution.
// ==========================================================================
uint64_t ResolveFunction(void* raw_context, uint64_t target_address) {
  auto guest_context = reinterpret_cast<ppc::PPCContext*>(raw_context);
  auto thread_state = guest_context->thread_state;
  assert_not_zero(target_address);

  auto* processor = thread_state->processor();
  auto* backend = static_cast<A64Backend*>(processor->backend());
  auto* backend_context = backend->BackendContextForGuestContext(guest_context);
  // hakuX-Boosted: log_resolve_calls.
  const bool log_calls = cvars::log_resolve_calls;
  uint32_t miss_from = 0;
  uint32_t miss_expected = 0;
  if (log_calls) {
    miss_from = backend_context->return_miss_from;
    miss_expected = backend_context->return_miss_expected;
    backend_context->return_miss_from = 0;
  }
  bool cache_hit = false;

  // Longjmp re-entry: resume inside an existing function frame instead of
  // re-running its prolog. Mirrors x64_emitter.cc::ResolveFunction.
  if (cvars::a64_enable_host_guest_stack_synchronization &&
      target_address <= 0xFFFFFFFFu) {
    const uint32_t target = static_cast<uint32_t>(target_address);
    // hakuX-Boosted: a64_resolve_cache. The first translated function that
    // holds the target as a return site, and the site's host address; or
    // none. Looked up under the global lock only when this thread's cache
    // has no current answer.
    A64Function* afunc = nullptr;
    uintptr_t host_address = 0;
    bool known = false;
    ResolveCacheEntry* cached = nullptr;
    uint32_t generation = 0;
    if (cvars::a64_resolve_cache) {
      if (!backend_context->resolve_cache) {
        backend_context->resolve_cache = new ResolveCache();
      }
      // (Read before the lookup: a change made during it bumps the number,
      // and the answer stored below is then never used.)
      generation = processor->code_generation();
      cached = &backend_context->resolve_cache
                    ->entries[(target >> 2) & (ResolveCache::kEntries - 1)];
      if (cached->guest_address == target &&
          cached->generation == generation) {
        afunc = cached->function;
        host_address = cached->host_address;
        known = true;
        cache_hit = true;
      }
    }
    if (!known) {
      auto* module_for_address = processor->LookupModule(target);
      auto* xexmod = dynamic_cast<XexModule*>(module_for_address);
      // hakuX-Boosted: a raw module keeps its return sites too (see
      // RawModule::MarkReturnSite), so that the instruction tests can make
      // a non-local return.
      bool is_return_site = false;
      if (xexmod) {
        InfoCacheFlags* flags = xexmod->GetInstructionAddressFlags(target);
        is_return_site = flags && flags->is_return_site;
      } else if (auto* rawmod = dynamic_cast<RawModule*>(module_for_address)) {
        is_return_site = rawmod->IsReturnSite(target);
      }
      if (is_return_site) {
        for (auto* entry : processor->FindFunctionsWithAddress(target)) {
          auto* candidate = static_cast<A64Function*>(entry);
          const uintptr_t mapped =
              candidate->MapGuestAddressToMachineCode(target);
          if (mapped && candidate->machine_code() !=
                            reinterpret_cast<const uint8_t*>(mapped)) {
            afunc = candidate;
            host_address = mapped;
            break;
          }
        }
      }
      if (cached) {
        cached->guest_address = target;
        cached->generation = generation;
        cached->function = afunc;
        cached->host_address = host_address;
      }
    }
    // (A break leaves for the general path below.)
    while (afunc) {
      // hakuX-Boosted: a function that keeps guest registers in host
      // registers is resumed through the return site's stub, which reads
      // them back from the context (current here: whoever jumped wrote its
      // own back before leaving) and then joins the ordinary return-site
      // code. A return site without a stub is not resumed in place: the
      // general path below translates from that address, as it does when
      // the function is not found.
      if (afunc->has_pinned_guest_registers()) {
        const uintptr_t stub_address = afunc->MapPinnedResumeAddress(target);
        if (!stub_address) {
          XELOGW(
              "A64: return site {:08X} in {:08X} has pinned guest "
              "registers and no resume stub; resolving it as a function",
              target, afunc->address());
          break;
        }
        host_address = stub_address;
      }
      const int chain = A64Emitter::frame_chain();
      uint64_t chain_landing = 0;
      if (chain) {
        // hakuX-Boosted: a64_frame_chain.
        chain_landing = FindLandingFrame(
            backend_context->resolve_frame,
            static_cast<uint32_t>(guest_context->r[1]), afunc->address(),
            afunc->end_address());
      }
      if (chain == 1) {
        if (!chain_landing) {
          NoteUnconfirmedLanding(target, afunc->address());
          break;  // not confirmed: the general path, as with depth 0
        }
        if (cvars::log_return_misses) {  // hakuX-Boosted
          uint64_t dropped = 0;
          for (uint64_t f = backend_context->resolve_frame;
               f && f != chain_landing && dropped < (1u << 20);
               f = *reinterpret_cast<const uint64_t*>(
                   f + A64Emitter::kFramePreviousOffset)) {
            ++dropped;
          }
          NoteReturnMiss(processor->memory(), target, afunc->address(),
                         dropped);
        }
        backend_context->pending_resume_frame = chain_landing;
        backend_context->pending_resume_address = host_address;
        compiler::translation_stats.longjmp_landing_frames.fetch_add(
            1, std::memory_order_relaxed);
        if (afunc->has_pinned_guest_registers()) {
          compiler::translation_stats.pin_resume_entries.fetch_add(
              1, std::memory_order_relaxed);
        }
        if (log_calls) {
          NoteResolveCall(cache_hit, miss_from, target, afunc->address(),
                          miss_expected);
        }
        return reinterpret_cast<uint64_t>(
            backend->frame_chain_resume_helper());
      }
      uint32_t sync_depth = 0;
      if (cvars::a64_longjmp_resume_live_frame) {
        // hakuX-Boosted: see FindLandingStackpointDepth.
        sync_depth = FindLandingStackpointDepth(
            backend_context->stackpoints,
            backend_context->current_stackpoint_depth,
            static_cast<uint32_t>(guest_context->r[1]), afunc->address(),
            afunc->end_address());
        if (sync_depth != 0) {
          compiler::translation_stats.longjmp_landing_frames.fetch_add(
              1, std::memory_order_relaxed);
        } else {
          NoteUnconfirmedLanding(target, afunc->address());
        }
      }
      if (chain == 2) {
        // hakuX-Boosted: a64_frame_chain_verify. The array's confirmed
        // answer and the chain's have to be the same frame (or both none).
        const uint64_t array_landing =
            sync_depth
                ? backend_context->stackpoints[sync_depth - 1].host_stack_
                : 0;
        if (array_landing != chain_landing) {
          compiler::translation_stats.frame_chain_mismatches.fetch_add(
              1, std::memory_order_relaxed);
          XELOGE(
              "a64_frame_chain_verify: return to {:08X} in {:08X}, "
              "r1 {:08X}: the array says frame {:016X}, the chain "
              "{:016X}",
              target, afunc->address(),
              static_cast<uint32_t>(guest_context->r[1]), array_landing,
              chain_landing);
        }
      }
      if (sync_depth == 0) {
        sync_depth = FindStackpointSyncDepth(
            backend_context->stackpoints,
            backend_context->current_stackpoint_depth,
            static_cast<uint32_t>(guest_context->r[1]));
      }
      if (sync_depth != 0) {
        NoteReturnMiss(  // hakuX-Boosted
            processor->memory(), target, afunc->address(),
            backend_context->current_stackpoint_depth - sync_depth);
        backend_context->pending_stackpoint_sync_depth = sync_depth;
        if (afunc->has_pinned_guest_registers()) {  // hakuX-Boosted
          compiler::translation_stats.pin_resume_entries.fetch_add(
              1, std::memory_order_relaxed);
        }
        if (log_calls) {
          NoteResolveCall(
              cache_hit, miss_from, target, afunc->address(), miss_expected,
              int32_t(backend_context->current_stackpoint_depth) -
                  int32_t(sync_depth));
        }
        return host_address;
      }
      break;
    }
  }

  if (log_calls) {
    NoteResolveCall(cache_hit, miss_from,
                    static_cast<uint32_t>(target_address), 0, miss_expected);
  }
  auto fn = thread_state->processor()->ResolveFunction(
      static_cast<uint32_t>(target_address));
  if (!fn) {
    // Unresolvable — return 0 which will fault.
    return 0;
  }

  auto guest_fn = static_cast<GuestFunction*>(fn);
  auto code = guest_fn->machine_code();
  if (!code) {
    return 0;
  }
  return reinterpret_cast<uint64_t>(code);
}

// ==========================================================================
// A64Backend
// ==========================================================================

// ARM64 guest trampoline template.
// Loads proc, userdata1, userdata2 into x0-x2, then jumps to guest_to_host
// thunk via x9.  Each 64-bit immediate uses movz + 3x movk (16 bytes).
// Total: 4 registers × 16 bytes + 4 bytes (br x9) = 68 bytes.
//
// Template layout (offsets where 64-bit immediates are patched):
//   +0x00: movz x0, #imm16; movk x0, ..., lsl 16/32/48  -> proc
//   +0x10: movz x1, #imm16; movk x1, ..., lsl 16/32/48  -> userdata1
//   +0x20: movz x2, #imm16; movk x2, ..., lsl 16/32/48  -> userdata2
//   +0x30: movz x9, #imm16; movk x9, ..., lsl 16/32/48  -> g2h thunk
//   +0x40: br x9
//
// ARM64 encoding helpers:
//   movz xN, #imm16          = 0xD2800000 | (imm16 << 5) | N
//   movk xN, #imm16, lsl #S  = 0xF2800000 | (hw << 21) | (imm16 << 5) | N
//     where hw = S/16 (0,1,2,3)
static void EncodeMovImm64(uint32_t* out, uint32_t reg, uint64_t imm) {
  out[0] = 0xD2800000 | (static_cast<uint32_t>(imm & 0xFFFF) << 5) | reg;
  out[1] =
      0xF2A00000 | (static_cast<uint32_t>((imm >> 16) & 0xFFFF) << 5) | reg;
  out[2] =
      0xF2C00000 | (static_cast<uint32_t>((imm >> 32) & 0xFFFF) << 5) | reg;
  out[3] =
      0xF2E00000 | (static_cast<uint32_t>((imm >> 48) & 0xFFFF) << 5) | reg;
}

static constexpr size_t kGuestTrampolineSize = 68;  // 17 instructions × 4
static constexpr uint32_t kTrampolineOffsetProc = 0x00;
static constexpr uint32_t kTrampolineOffsetArg1 = 0x10;
static constexpr uint32_t kTrampolineOffsetArg2 = 0x20;
static constexpr uint32_t kTrampolineOffsetThunk = 0x30;

static void BuildGuestTrampoline(uint8_t* buf, void* proc, void* userdata1,
                                 void* userdata2, void* g2h_thunk) {
  auto* code = reinterpret_cast<uint32_t*>(buf);
  // x0 = proc (target function for guest-to-host thunk)
  EncodeMovImm64(&code[0], 0, reinterpret_cast<uint64_t>(proc));
  // x1 = userdata1
  EncodeMovImm64(&code[4], 1, reinterpret_cast<uint64_t>(userdata1));
  // x2 = userdata2
  EncodeMovImm64(&code[8], 2, reinterpret_cast<uint64_t>(userdata2));
  // x9 = guest_to_host_thunk
  EncodeMovImm64(&code[12], 9, reinterpret_cast<uint64_t>(g2h_thunk));
  // br x9
  code[16] = 0xD61F0120;  // br x9
}

A64Backend::A64Backend() {
  code_cache_ = A64CodeCache::Create();

  // Prefer a sub-2GB slot so fast indirection (rel32) is usable; fall back
  // to an OS-chosen address if none is available. macOS rejects fixed
  // PROT_EXEC mappings in this range, so skip the scan entirely there.
  void* buf = nullptr;
#if !XE_PLATFORM_MAC
  for (uint32_t base_address = 0x10000; base_address < 0x80000000;
       base_address += 65536) {
    buf = memory::AllocFixed(
        reinterpret_cast<void*>(static_cast<uintptr_t>(base_address)),
        kGuestTrampolineSize * MAX_GUEST_TRAMPOLINES,
        xe::memory::AllocationType::kReserveCommit,
        xe::memory::PageAccess::kExecuteReadWrite);
    if (buf) {
      break;
    }
  }
#endif
  if (!buf) {
    buf = memory::AllocFixed(nullptr,
                             kGuestTrampolineSize * MAX_GUEST_TRAMPOLINES,
                             xe::memory::AllocationType::kReserveCommit,
                             xe::memory::PageAccess::kExecuteReadWrite);
  }
  xenia_assert(buf);
  guest_trampoline_memory_ = reinterpret_cast<uint8_t*>(buf);
  guest_trampolines_sub4gb_ = reinterpret_cast<uintptr_t>(buf) < 0x100000000ull;
  guest_trampoline_address_bitmap_.Resize(MAX_GUEST_TRAMPOLINES);
}

A64Backend::~A64Backend() {
  ExceptionHandler::Uninstall(&ExceptionCallbackThunk, this);
  if (guest_trampoline_memory_) {
    memory::DeallocFixed(guest_trampoline_memory_,
                         kGuestTrampolineSize * MAX_GUEST_TRAMPOLINES,
                         memory::DeallocationType::kRelease);
    guest_trampoline_memory_ = nullptr;
  }
}

bool A64Backend::Initialize(Processor* processor) {
  if (!Backend::Initialize(processor)) {
    return false;
  }

  // Fast indirection is only viable if trampolines made it under 4GB.
  code_cache_->set_allow_fast_indirection(guest_trampolines_sub4gb_);
  if (!code_cache_->Initialize()) {
    XELOGE("A64Backend: Failed to initialize code cache");
    return false;
  }

  // Expose the code cache to the base Backend class.
  Backend::code_cache_ = code_cache_.get();

  // Set up machine info for the register allocator.
  machine_info_.supports_extended_load_store = true;
  // hakuX-Boosted: see VECTOR_DENORMFLUSH in a64_seq_vector.cc.
  machine_info_.denormflush_is_copy =
      (xe::arm64::GetFeatureFlags() & xe::arm64::kA64FZFlushesInputs) != 0;
  // GPR set: x22-x28 (7 registers; x19=backend ctx, x20=context, x21=membase)
  auto& gpr_set = machine_info_.register_sets[0];
  gpr_set.id = 0;
  std::strcpy(gpr_set.name, "gpr");
  gpr_set.types = MachineInfo::RegisterSet::INT_TYPES;
  // hakuX-Boosted: or fourteen, with a64_extended_gpr_pool. Decided here,
  // once, before the thunks below are generated: they and every function's
  // code have to agree on it.
  A64Emitter::SetExtendedGprPool(cvars::a64_extended_gpr_pool,
                                 cvars::a64_scratch_gpr_pool);
  // hakuX-Boosted: likewise where the call records are kept.
  A64Emitter::SetFrameChain(
      !cvars::a64_enable_host_guest_stack_synchronization
          ? 0
          : cvars::a64_frame_chain_verify ? 2 : cvars::a64_frame_chain ? 1 : 0);
  // hakuX-Boosted: and the guest registers all code keeps in registers.
  A64Emitter::SetSharedGprs(
      A64Emitter::extended_gpr_pool() && !cvars::debug
          ? cvars::a64_shared_guest_registers
          : 0);
  machine_info_.shared_gpr_count =
      static_cast<uint8_t>(A64Emitter::shared_gpr_count());
  for (int n = 0; n < A64Emitter::shared_gpr_count(); ++n) {
    machine_info_.shared_gprs[n] =
        static_cast<uint8_t>(A64Emitter::shared_gpr(n));
  }
  gpr_set.count = A64Emitter::gpr_count();
  // VEC set: v4-v15, v16-v31 (28 registers, v0-v3 scratch)
  auto& vec_set = machine_info_.register_sets[1];
  vec_set.id = 1;
  std::strcpy(vec_set.name, "vec");
  vec_set.types = MachineInfo::RegisterSet::FLOAT_TYPES |
                  MachineInfo::RegisterSet::VEC_TYPES;
  vec_set.count = A64Emitter::VEC_COUNT;

  // Generate thunks using ARM64 assembler.
  XbyakA64Allocator allocator;
  A64HelperEmitter thunk_emitter(this, &allocator);

  host_to_guest_thunk_ = thunk_emitter.EmitHostToGuestThunk();
  guest_to_host_thunk_ = thunk_emitter.EmitGuestToHostThunk();
  resolve_function_thunk_ = thunk_emitter.EmitResolveFunctionThunk();
  // hakuX-Boosted: always generated (a few dozen bytes), used only by code
  // translated while a64_lean_extern_thunk is on. If it could not be placed,
  // CallExtern falls back to the full thunk.
  guest_to_host_lean_thunk_ = thunk_emitter.EmitGuestToHostLeanThunk();
  // hakuX-Boosted: if it could not be placed, each preemption check keeps
  // its own copy as before.
  preempt_yield_thunk_ = thunk_emitter.EmitPreemptYieldThunk(
      reinterpret_cast<void*>(guest_to_host_thunk_));

  if (!host_to_guest_thunk_ || !guest_to_host_thunk_ ||
      !resolve_function_thunk_) {
    XELOGE("A64Backend: Failed to generate thunks");
    return false;
  }

  if (cvars::a64_enable_host_guest_stack_synchronization) {
    synchronize_guest_and_host_stack_helper_ =
        thunk_emitter.EmitGuestAndHostSynchronizeStackHelper();
    if (A64Emitter::frame_chain()) {  // hakuX-Boosted
      frame_chain_resume_helper_ = thunk_emitter.EmitFrameChainResumeHelper();
    }
  }

  // Wire up reservation helpers used by RESERVED_LOAD/STORE codegen.
  try_acquire_reservation_helper_ =
      reinterpret_cast<void*>(&TryAcquireReservationHelper);
  reserved_store_32_helper = reinterpret_cast<void*>(&ReservedStore32Helper);
  reserved_store_64_helper = reinterpret_cast<void*>(&ReservedStore64Helper);

  // Set the indirection table default to point at the resolve thunk.
  // Use 64-bit encoding: the resolve thunk address is encoded as a rel32
  // offset if it lands inside the code cache, or as a tagged external-table
  // index otherwise.
  static_cast<A64CodeCache*>(code_cache_.get())
      ->set_indirection_default_64(
          reinterpret_cast<uint64_t>(resolve_function_thunk_));

  // Commit the indirection table range used by guest trampolines so that
  // CreateGuestTrampoline can call AddIndirection without faulting.
  code_cache_->CommitExecutableRange(GUEST_TRAMPOLINE_BASE,
                                     GUEST_TRAMPOLINE_END);

  // Commit special indirection ranges (force return address, etc.).
  code_cache_->CommitExecutableRange(0x9FFF0000, 0x9FFFFFFF);

  // Register exception handler for MMIO access from JIT code.
  ExceptionHandler::Install(ExceptionCallbackThunk, this);

  return true;
}

void A64Backend::CommitExecutableRange(uint32_t guest_low,
                                       uint32_t guest_high) {
  code_cache_->CommitExecutableRange(guest_low, guest_high);
}

std::unique_ptr<Assembler> A64Backend::CreateAssembler() {
  return std::make_unique<A64Assembler>(this);
}

std::unique_ptr<GuestFunction> A64Backend::CreateGuestFunction(
    Module* module, uint32_t address) {
  return std::make_unique<A64Function>(module, address);
}

uint64_t A64Backend::CalculateNextHostInstruction(ThreadDebugInfo* thread_info,
                                                  uint64_t current_pc) {
  // ARM64 instructions are fixed 4 bytes.
  return current_pc + 4;
}

// ARM64 BRK #0 encoding (4 bytes, fixed-width instruction).
static constexpr uint32_t kArm64Brk0 = 0xD4200000;

// hakuX-Boosted: guest code rewritten after it was translated (icbi, see
// Processor::InvalidateGuestCode). The old translation stays in the cache
// (code is never freed, and a thread may still be inside it), but nothing
// may enter it again:
//  - its indirection slot goes back to the resolve thunk;
//  - its linked-call target is forgotten, so callers placed from now on wait
//    for the new translation;
//  - callers that already reach it by its host address (direct calls to
//    code that existed when they were translated, linked-call literals) all
//    enter at its first instruction, which is the frame's `sub sp` and never
//    a branch target. That word is replaced by a branch to a stub that puts
//    the guest address in w16 and jumps to the resolve thunk: exactly what a
//    call to a function with no code yet does, so x0 (the guest return
//    address) and every other register a function is entered with pass
//    through unchanged, and the thunk resolves to a fresh translation.
// The patch is one aligned 4-byte store. The stub must be within a B's reach
// (128 MB); if the cache has grown past that, the entry is left as it is,
// counted and logged: calls through the slot and new callers still
// retranslate, old direct callers keep the old code.
void A64Backend::RetireGuestFunction(GuestFunction* function) {
  if (!function || !code_cache_) {
    return;
  }
  const uint32_t guest_address = function->address();
  code_cache_->ResetIndirection(guest_address);
  code_cache_->ForgetLinkTarget(guest_address);
  uint8_t* entry = function->machine_code();
  if (!entry || !resolve_function_thunk_) {
    return;
  }
  struct alignas(8) Stub {
    uint32_t insn[4];
    uint64_t thunk;
  } stub;
  // movz w16, #lo16
  stub.insn[0] = 0x52800000u | ((guest_address & 0xFFFFu) << 5) | 16u;
  // movk w16, #hi16, lsl #16
  stub.insn[1] = 0x72A00000u | ((guest_address >> 16) << 5) | 16u;
  // ldr x17, #8 (the literal after the next instruction)
  stub.insn[2] = 0x58000000u | (2u << 5) | 17u;
  // br x17
  stub.insn[3] = 0xD61F0000u | (17u << 5);
  stub.thunk = reinterpret_cast<uint64_t>(resolve_function_thunk_);
  uint8_t* stub_address = code_cache_->PlaceRawCode(&stub, sizeof(stub));
  const int64_t distance =
      stub_address ? int64_t(stub_address - entry) : int64_t(1) << 40;
  if (distance < -(int64_t(1) << 27) || distance >= (int64_t(1) << 27) ||
      (distance & 3)) {
    compiler::translation_stats.retired_unpatched.fetch_add(
        1, std::memory_order_relaxed);
    XELOGW(
        "A64: rewritten guest function {:08X}: old translation out of a "
        "branch's reach, its direct callers keep it",
        guest_address);
    return;
  }
  const uint32_t branch =
      0x14000000u | (static_cast<uint32_t>(distance >> 2) & 0x03FFFFFFu);
  code_cache_->WriteCode(entry, &branch, sizeof(branch));
  compiler::translation_stats.retired_functions.fetch_add(
      1, std::memory_order_relaxed);
}

void A64Backend::InstallBreakpoint(Breakpoint* breakpoint) {
  breakpoint->ForEachHostAddress([breakpoint](uint64_t host_address) {
    auto ptr = reinterpret_cast<void*>(host_address);
    auto original_bytes = xe::load<uint32_t>(ptr);
    assert_true(original_bytes != kArm64Brk0);
    xe::store<uint32_t>(ptr, kArm64Brk0);
    breakpoint->backend_data().emplace_back(host_address, original_bytes);
  });
}

void A64Backend::InstallBreakpoint(Breakpoint* breakpoint, Function* fn) {
  assert_true(breakpoint->address_type() == Breakpoint::AddressType::kGuest);
  assert_true(fn->is_guest());
  auto guest_function = reinterpret_cast<cpu::GuestFunction*>(fn);
  auto host_address =
      guest_function->MapGuestAddressToMachineCode(breakpoint->guest_address());
  if (!host_address) {
    assert_always();
    return;
  }

  auto ptr = reinterpret_cast<void*>(host_address);
  auto original_bytes = xe::load<uint32_t>(ptr);
  assert_true(original_bytes != kArm64Brk0);
  xe::store<uint32_t>(ptr, kArm64Brk0);
  breakpoint->backend_data().emplace_back(host_address, original_bytes);
}

void A64Backend::UninstallBreakpoint(Breakpoint* breakpoint) {
  for (auto& pair : breakpoint->backend_data()) {
    auto ptr = reinterpret_cast<uint8_t*>(pair.first);
    auto instruction_bytes = xe::load<uint32_t>(ptr);
    assert_true(instruction_bytes == kArm64Brk0);
    xe::store<uint32_t>(ptr, static_cast<uint32_t>(pair.second));
  }
  breakpoint->backend_data().clear();
}

void A64Backend::InitializeBackendContext(void* ctx) {
  auto* a64_ctx = BackendContextForGuestContext(ctx);
  std::memset(a64_ctx, 0, sizeof(A64BackendContext));
  a64_ctx->reserve_helper_ = &reserve_helper_;
  a64_ctx->Ox1000 = 0x1000;
  a64_ctx->fpcr_fpu = DEFAULT_FPU_FPCR;
  a64_ctx->fpcr_vmx = DEFAULT_VMX_FPCR;
  a64_ctx->flags = (1U << kA64BackendNJMOn);  // NJM on by default
  a64_ctx->guest_tick_count = Clock::GetGuestTickCountPointer();

  // Allocate stackpoints for longjmp detection.
  // hakuX-Boosted: not with a64_frame_chain alone, which keeps no array
  // (a megabyte a thread at the default size).
  if (cvars::a64_enable_host_guest_stack_synchronization &&
      A64Emitter::frame_chain() != 1) {
    uint64_t max_stackpoints = cvars::a64_max_stackpoints;
    if (max_stackpoints > 0) {
      a64_ctx->stackpoints = new A64BackendStackpoint[max_stackpoints]();
    }
  }

  // Reset the live host FPCR for a fresh PPC context so one test's rounding
  // state does not leak into the next on the shared PPC test runner thread.
  SetGuestRoundingMode(ctx, 0);
}

void A64Backend::DeinitializeBackendContext(void* ctx) {
  auto* a64_ctx = BackendContextForGuestContext(ctx);
  if (a64_ctx->stackpoints) {
    delete[] a64_ctx->stackpoints;
    a64_ctx->stackpoints = nullptr;
  }
  delete a64_ctx->resolve_cache;  // hakuX-Boosted: a64_resolve_cache
  a64_ctx->resolve_cache = nullptr;
}

void A64Backend::PrepareForReentry(void* ctx) {
  auto* a64_ctx = BackendContextForGuestContext(ctx);
  a64_ctx->current_stackpoint_depth = 0;
  a64_ctx->pending_stackpoint_sync_depth = 0;
}

// hakuX-Boosted: see Backend::ClearReservation. Both the native path (the
// flag and cached_reserve_value_) and the software path (the flag beside
// reserve_address and reserve_generation) fail a stwcx. without the flag.
void A64Backend::ClearReservation(void* ctx) {
  auto* a64_ctx = BackendContextForGuestContext(ctx);
  a64_ctx->flags &= ~(1u << kA64BackendHasReserveBit);
}

uint32_t A64Backend::CreateGuestTrampoline(GuestTrampolineProc proc,
                                           void* userdata1, void* userdata2,
                                           bool long_term) {
  size_t new_index;
  if (long_term) {
    new_index = guest_trampoline_address_bitmap_.AcquireFromBack();
  } else {
    new_index = guest_trampoline_address_bitmap_.Acquire();
  }
  xenia_assert(new_index != static_cast<size_t>(-1));

  uint8_t* write_pos =
      &guest_trampoline_memory_[kGuestTrampolineSize * new_index];

#if XE_PLATFORM_MAC
  pthread_jit_write_protect_np(0);
#endif
  BuildGuestTrampoline(write_pos, reinterpret_cast<void*>(proc), userdata1,
                       userdata2,
                       reinterpret_cast<void*>(guest_to_host_thunk_));
#if XE_PLATFORM_MAC
  pthread_jit_write_protect_np(1);
#endif

  // Flush instruction cache for the new trampoline code.
#if XE_PLATFORM_WIN32
  FlushInstructionCache(GetCurrentProcess(), write_pos, kGuestTrampolineSize);
#else
  __builtin___clear_cache(
      reinterpret_cast<char*>(write_pos),
      reinterpret_cast<char*>(write_pos + kGuestTrampolineSize));
#endif

  uint32_t indirection_guest_addr =
      GUEST_TRAMPOLINE_BASE +
      (static_cast<uint32_t>(new_index) * GUEST_TRAMPOLINE_MIN_LEN);

  code_cache()->AddIndirection64(indirection_guest_addr,
                                 reinterpret_cast<uint64_t>(write_pos));

  return indirection_guest_addr;
}

void A64Backend::FreeGuestTrampoline(uint32_t trampoline_addr) {
  xenia_assert(trampoline_addr >= GUEST_TRAMPOLINE_BASE &&
               trampoline_addr < GUEST_TRAMPOLINE_END);
  size_t index =
      (trampoline_addr - GUEST_TRAMPOLINE_BASE) / GUEST_TRAMPOLINE_MIN_LEN;
  guest_trampoline_address_bitmap_.Release(index);
}

bool A64Backend::trace_instr_available() const { return IsTracingInstr(); }
bool A64Backend::trace_data_available() const { return IsTracingData(); }
bool A64Backend::trace_func_available() const { return IsTracingFunc(); }
bool A64Backend::trace_instr_enabled() const { return GetTraceInstrEnabled(); }
void A64Backend::set_trace_instr_enabled(bool value) {
  SetTraceInstrEnabled(value);
}
bool A64Backend::trace_data_enabled() const { return GetTraceDataEnabled(); }
void A64Backend::set_trace_data_enabled(bool value) {
  SetTraceDataEnabled(value);
}
bool A64Backend::trace_func_enabled() const { return GetTraceFuncEnabled(); }
void A64Backend::set_trace_func_enabled(bool value) {
  SetTraceFuncEnabled(value);
}

// PPC rounding mode (3-bit) to ARM64 FPCR value.
// Same table as in a64_sequences.cc SET_ROUNDING_MODE.
static constexpr uint32_t fpcr_table[8] = {
    (0b00 << 22),              // PPC 0: nearest, IEEE
    (0b11 << 22),              // PPC 1: toward zero, IEEE
    (0b01 << 22),              // PPC 2: toward +inf, IEEE
    (0b10 << 22),              // PPC 3: toward -inf, IEEE
    (0b00 << 22) | (1 << 24),  // PPC 4: nearest, flush-to-zero
    (0b11 << 22) | (1 << 24),  // PPC 5: toward zero, flush-to-zero
    (0b01 << 22) | (1 << 24),  // PPC 6: toward +inf, flush-to-zero
    (0b10 << 22) | (1 << 24),  // PPC 7: toward -inf, flush-to-zero
};

void A64Backend::SetGuestRoundingMode(void* ctx, unsigned int mode) {
  A64BackendContext* bctx = BackendContextForGuestContext(ctx);
  uint32_t control = mode & 7;
  uint32_t fpcr_val = fpcr_table[control];
#if XE_COMPILER_MSVC
  // MSVC ARM64 intrinsic: ARM64_FPCR = register ID 0x5A20.
  _WriteStatusReg(0x5A20, static_cast<uint64_t>(fpcr_val));
#else
  __asm__ volatile("msr fpcr, %0" : : "r"(static_cast<uint64_t>(fpcr_val)));
#endif
  bctx->fpcr_fpu = fpcr_val;
  if (control & 0b100) {
    bctx->flags |= (1u << kA64BackendNonIEEEMode);
  } else {
    bctx->flags &= ~(1u << kA64BackendNonIEEEMode);
  }
  auto ppc_context = reinterpret_cast<ppc::PPCContext*>(ctx);
  ppc_context->fpscr.bits.rn = control;
  ppc_context->fpscr.bits.ni = control >> 2;
}

bool A64Backend::PopulatePseudoStacktrace(GuestPseudoStackTrace* st) {
  if (!cvars::a64_enable_host_guest_stack_synchronization) {
    return false;
  }

  ThreadState* thrd_state = ThreadState::Get();
  if (!thrd_state) {
    return false;
  }
  ppc::PPCContext* ctx = thrd_state->context();
  A64BackendContext* backend_ctx = BackendContextForGuestContext(ctx);

  if (!backend_ctx->stackpoints || backend_ctx->current_stackpoint_depth < 2) {
    return false;
  }
  uint32_t depth = backend_ctx->current_stackpoint_depth - 1;
  uint32_t num_entries_to_populate =
      std::min(MAX_GUEST_PSEUDO_STACKTRACE_ENTRIES, depth);

  st->count = num_entries_to_populate;
  st->truncated_flag = num_entries_to_populate < depth ? 1 : 0;

  A64BackendStackpoint* current_stackpoint =
      &backend_ctx->stackpoints[backend_ctx->current_stackpoint_depth - 1];

  for (uint32_t stp_index = 0; stp_index < num_entries_to_populate;
       ++stp_index) {
    st->return_addrs[stp_index] = current_stackpoint->guest_return_address_;
    current_stackpoint--;
  }
  return true;
}

void A64Backend::RecordMMIOExceptionForGuestInstruction(void* host_address) {
  uint64_t host_addr_u64 = reinterpret_cast<uint64_t>(host_address);
  auto fnfor = code_cache()->LookupFunction(host_addr_u64);
  if (fnfor) {
    uint32_t guestaddr = fnfor->MapMachineCodeToGuestAddress(host_addr_u64);
    Module* guest_module = fnfor->module();
    if (guest_module) {
      XexModule* xex_guest_module = dynamic_cast<XexModule*>(guest_module);
      if (xex_guest_module) {
        cpu::InfoCacheFlags* icf =
            xex_guest_module->GetInstructionAddressFlags(guestaddr);
        if (icf) {
          cpu::InfoCacheFlags bits{};
          bits.accessed_mmio = true;
          cpu::AtomicSetInfoCacheFlags(icf, bits);
        }
      }
    }
  }
}

bool A64Backend::ExceptionCallbackThunk(Exception* ex, void* data) {
  auto* backend = reinterpret_cast<A64Backend*>(data);
  return backend->ExceptionCallback(ex);
}

bool A64Backend::ExceptionCallback(Exception* ex) {
  if (ex->code() != Exception::Code::kIllegalInstruction) {
    return false;
  }

  // Verify it's our BRK #0 instruction.
  auto instruction_bytes =
      xe::load<uint32_t>(reinterpret_cast<void*>(ex->pc()));
  if (instruction_bytes != kArm64Brk0) {
    return false;
  }

  return processor()->OnThreadBreakpointHit(ex);
}

}  // namespace a64
}  // namespace backend
}  // namespace cpu
}  // namespace xe
