/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include <atomic>
#include <chrono>
#include <cstdio>
#include <type_traits>

#include "xenia/cpu/backend/a64/a64_sequences.h"

#include "xenia/base/clock.h"
#include "xenia/base/cvar.h"
#include "xenia/base/logging.h"
#include "xenia/base/memory.h"
#include "xenia/base/threading.h"
#include "xenia/cpu/backend/a64/a64_backend.h"
#include "xenia/cpu/backend/a64/a64_emitter.h"
#include "xenia/cpu/backend/a64/a64_op.h"
#include "xenia/cpu/backend/a64/a64_seq_util.h"
#include "xenia/cpu/backend/a64/a64_stack_layout.h"
#include "xenia/cpu/backend/a64/a64_tracers.h"
#include "xenia/cpu/compiler/passes/memory_poll_park_pass.h"
#include "xenia/cpu/hir/instr.h"
#include "xenia/cpu/ppc/ppc_context.h"
#include "xenia/cpu/processor.h"
#include "xenia/cpu/xex_module.h"

DECLARE_bool(emit_mmio_aware_stores_for_recorded_exception_addresses);
DECLARE_bool(emit_inline_mmio_checks);

DEFINE_bool(a64_native_reserved_ops, true,
            "Compile guest lwarx/stwcx. to inline native atomics (LSE CASAL) "
            "instead of the software-reservation thunk: lwarx captures the word "
            "and its granule's generation and arms a per-thread flag; stwcx. "
            "checks both inside one short ldaxr/stlxr window and stores. No "
            "exclusive monitor spans the guest's own lwarx..stwcx. (that "
            "livelocked Forza Horizon). Needs FEAT_LSE: without it the "
            "software-reservation thunks are used.",
            "CPU");

DECLARE_bool(guest_scheduler);
// hakuX-Boosted: defined in cpu/compiler/passes/memory_poll_park_pass.cc.
DECLARE_bool(park_pause_poll_loops);
// hakuX-Boosted (park-hot-loops): the same file.
DECLARE_bool(park_poll_site_backoff);

// hakuX-Boosted: the scheduler's handler for a visit to a pause-and-poll
// loop's site (kernel/guest_scheduler.cc sets it when it starts; null until
// then). Defined here, beside its one caller, like the two handlers in
// backend.cc.
namespace xe {
namespace cpu {
namespace backend {
void (*spin_poll_site_handler)(void* raw_context, uint64_t site) = nullptr;
}  // namespace backend
}  // namespace cpu
}  // namespace xe

DEFINE_bool(a64_park_spin_backoff, true,
            "For collapsed guest spin-backoff loops, spin cheaply for the first "
            "few iterations then park the thread with a short real sleep "
            "(adaptive) instead of the fixed isb sled - reclaims CPU on long "
            "guest spin-waits while short waits (resolved during the cheap "
            "spin) stay latency-unaffected. Falls back to a cheap spin under "
            "the cooperative guest scheduler, where host-blocking a fiber could "
            "stall its producer.",
            "CPU");

DEFINE_bool(
    log_spin_wait_histogram, false,
    "Bucket the wall-clock length of every collapsed guest spin-wait episode "
    "and dump the distribution once per second. Requires a64_park_spin_backoff.",
    "CPU");

namespace xe {
namespace cpu {
namespace backend {
namespace a64 {

volatile int anchor_memory = 0;

static bool IsPossibleMMIOInstruction(A64Emitter& e, const hir::Instr* i) {
  if (!cvars::emit_mmio_aware_stores_for_recorded_exception_addresses) {
    return false;
  }
  uint32_t guest_address = i->GuestAddressFor();
  if (!guest_address) {
    return false;
  }

  auto* guest_module = e.GuestModule();
  if (!guest_module) {
    return false;
  }
  auto* flags = guest_module->GetInstructionAddressFlags(guest_address);
  return flags && flags->accessed_mmio;
}

// ============================================================================
// OPCODE_DELAY_EXECUTION
// ============================================================================
struct DELAY_EXECUTION
    : Sequence<DELAY_EXECUTION, I<OPCODE_DELAY_EXECUTION, VoidOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    // db16cyc throttles a guest spin loop. yield is the literal translation
    // but NOPs on Cortex-X/A7xx, so the sled cost nothing; isb is the usual
    // stand-in - a pipeline flush with no guest-observable effect. Coalesce
    // consecutive barriers so a long sled stays one instruction.
    constexpr uint32_t kIsbSy = 0xD5033FDFu;
    if (e.getSize() >= sizeof(uint32_t) &&
        *reinterpret_cast<const uint32_t*>(e.getCurr() - sizeof(uint32_t)) ==
            kIsbSy) {
      return;
    }
    e.isb(Xbyak_aarch64::SY);
  }
};
EMITTER_OPCODE_TABLE(OPCODE_DELAY_EXECUTION, DELAY_EXECUTION);

// Spin-wait-length histogram (log_spin_wait_histogram): eight wall-clock
// duration buckets, dumping both the ~1s interval delta and cumulative totals.
namespace {
constexpr size_t kSpinHistBuckets = 8;
// Upper edges (ns) for buckets 0..6; bucket 7 (>10ms) is everything larger.
constexpr int64_t kSpinHistEdgesNs[kSpinHistBuckets - 1] = {
    1000, 3000, 10000, 30000, 100000, 1000000, 10000000};
const char* const kSpinHistLabels[kSpinHistBuckets] = {
    "<1us",     "1-3us", "3-10us", "10-30us",
    "30-100us", "100us-1ms",  "1-10ms",  ">10ms"};
std::atomic<uint64_t> g_spin_hist_count[kSpinHistBuckets];
std::atomic<uint64_t> g_spin_hist_time_ns[kSpinHistBuckets];
// Snapshot at the previous dump; written only by the dump-winning thread.
uint64_t g_spin_hist_prev_count[kSpinHistBuckets];
uint64_t g_spin_hist_prev_time_ns[kSpinHistBuckets];
std::atomic<int64_t> g_spin_hist_last_dump_ns{0};

void FormatSpinHistLine(const char* tag, const uint64_t* cc, const uint64_t* tt,
                        uint64_t ctot, uint64_t ttot) {
  const double td = ttot ? static_cast<double>(ttot) : 1.0;
  char line[512];
  int off = 0;
  for (size_t i = 0; i < kSpinHistBuckets; ++i) {
    off += std::snprintf(line + off, sizeof(line) - off, "%s:%llu(%.0f%%t) ",
                         kSpinHistLabels[i],
                         static_cast<unsigned long long>(cc[i]),
                         100.0 * static_cast<double>(tt[i]) / td);
    if (off < 0 || off >= static_cast<int>(sizeof(line))) {
      break;
    }
  }
  XELOGI("SpinWaitHist[{}]: episodes={} spin={:.1f}ms | {}", tag, ctot,
         static_cast<double>(ttot) / 1.0e6, line);
}

void RecordSpinEpisode(int64_t dur_ns, int64_t now_ns) {
  if (dur_ns < 0) {
    dur_ns = 0;
  }
  size_t b = kSpinHistBuckets - 1;
  for (size_t i = 0; i < kSpinHistBuckets - 1; ++i) {
    if (dur_ns < kSpinHistEdgesNs[i]) {
      b = i;
      break;
    }
  }
  g_spin_hist_count[b].fetch_add(1, std::memory_order_relaxed);
  g_spin_hist_time_ns[b].fetch_add(static_cast<uint64_t>(dur_ns),
                                   std::memory_order_relaxed);

  int64_t last = g_spin_hist_last_dump_ns.load(std::memory_order_relaxed);
  if (now_ns - last <= 1000000000LL) {
    return;  // <1s since last dump
  }
  if (!g_spin_hist_last_dump_ns.compare_exchange_strong(
          last, now_ns, std::memory_order_relaxed)) {
    return;  // another thread is dumping this second
  }
  uint64_t c[kSpinHistBuckets], t[kSpinHistBuckets], ctot = 0, ttot = 0;
  uint64_t ic[kSpinHistBuckets], it[kSpinHistBuckets], ictot = 0, ittot = 0;
  for (size_t i = 0; i < kSpinHistBuckets; ++i) {
    c[i] = g_spin_hist_count[i].load(std::memory_order_relaxed);
    t[i] = g_spin_hist_time_ns[i].load(std::memory_order_relaxed);
    ic[i] = c[i] - g_spin_hist_prev_count[i];
    it[i] = t[i] - g_spin_hist_prev_time_ns[i];
    g_spin_hist_prev_count[i] = c[i];
    g_spin_hist_prev_time_ns[i] = t[i];
    ctot += c[i];
    ttot += t[i];
    ictot += ic[i];
    ittot += it[i];
  }
  FormatSpinHistLine("interval~1s", ic, it, ictot, ittot);
  FormatSpinHistLine("cumulative", c, t, ctot, ttot);
}
}  // namespace

// Adaptive park helper for OPCODE_SPIN_BACKOFF (a64_park_spin_backoff), called
// once per outer poll iteration of a collapsed guest spin-wait. A young wait
// spins cheap (a few isb); once it proves long it sleeps briefly so the core
// stops burning cycles. A gap since the previous call starts a fresh episode so
// an unrelated later wait spins cheap again. Never host-blocks under the
// cooperative scheduler - blocking a dispatch thread there can stall the
// sibling fiber that releases the polled word (raw-jit-spin-path.md Blocker 2).
// The sleep timeout guarantees forward progress, so no wake plumbing is needed.
static void SpinBackoffParkThunk(void* ppc_context) {
  static constexpr uint32_t kSpinIters = 24;
  static constexpr int64_t kParkNs = 30000;  // 30us bounded park
  static constexpr int64_t kGapNs = 200000;  // >200us idle -> new episode
  thread_local uint32_t consec = 0;
  thread_local int64_t last_ns = 0;
  thread_local int64_t ep_start_ns = 0;
  if (cvars::guest_scheduler) {
    // Cooperative path: host-parking would stall co-resident fibers (the NFS
    // Most Wanted deadlock class) and host-spinning never runs the producer,
    // which may be a fiber queued behind this one. Yield instead - ready-tail
    // requeue guarantees co-resident progress.
    if (auto* yield_handler = xe::cpu::backend::spin_backoff_yield_handler) {
      // hakuX-Boosted: with the context, so the scheduler finds the guest
      // thread from it instead of through a thread-local lookup.
      yield_handler(ppc_context);
      return;
    }
    // Scheduler enabled but not started yet (early init), or a non-fiber
    // caller: fall back to the cheap spin.
    for (uint32_t n = 0; n < 8; ++n) {
      __asm__ __volatile__("isb sy" ::: "memory");
    }
    return;
  }
  const int64_t now_ns =
      std::chrono::duration_cast<std::chrono::nanoseconds>(
          std::chrono::steady_clock::now().time_since_epoch())
          .count();
  if (now_ns - last_ns > kGapNs) {
    // A gap since the last poll ends the previous episode; record its duration.
    if (cvars::log_spin_wait_histogram && last_ns != 0) {
      RecordSpinEpisode(last_ns - ep_start_ns, now_ns);
    }
    consec = 0;
    ep_start_ns = now_ns;
  }
  last_ns = now_ns;
  if (++consec < kSpinIters) {
    for (uint32_t n = 0; n < 8; ++n) {
      __asm__ __volatile__("isb sy" ::: "memory");
    }
    return;
  }
  xe::threading::NanoSleep(kParkNs);
}

// hakuX-Boosted: a pause-and-poll loop's site (park_pause_poll_loops). Called
// on every pass of the loop, not only with the preempt flag up: the
// scheduler has to see the passes to tell a thread that is stuck in the loop
// from one that goes through it once. The loop pauses on every pass by its
// own choice, so the call is small beside what it already spends.
static void SpinPollSiteThunk(void* ppc_context, uint64_t site) {
  if (auto* handler = xe::cpu::backend::spin_poll_site_handler) {
    handler(ppc_context, site);
    return;
  }
  // No scheduler yet: what an ordinary backoff site does.
  if (static_cast<ppc::PPCContext*>(ppc_context)->preempt_requested) {
    SpinBackoffParkThunk(ppc_context);
  }
}

// ============================================================================
// OPCODE_SPIN_BACKOFF
// ============================================================================
// Bounded host-side wait: a counted loop of `isb sy` (~tens of cycles each on
// modern cores), emitted in place of proven constant-trip-count guest
// spin-backoff loops. src1.offset is the iteration count, already clamped by
// the pass that emits this op. The loop is held entirely in w16, an
// emitter-scratch register (the register allocator only hands out x22-x28;
// w16/w17 are already used as per-sequence scratch elsewhere). It uses
// sub+cbnz rather than subs+b.ne so NZCV is never written - no host state
// that surrounding sequences could observe is disturbed, and there is no
// guest context or memory traffic at all.
struct SPIN_BACKOFF
    : Sequence<SPIN_BACKOFF, I<OPCODE_SPIN_BACKOFF, VoidOp, OffsetOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    const uint32_t count = static_cast<uint32_t>(i.src1.value);
    if (!count) {
      return;
    }
    if (cvars::a64_park_spin_backoff) {
      // Adaptive spin-then-park (see SpinBackoffParkThunk): cheap for short
      // waits, a real short sleep for long ones. CallNativeSafe preserves guest
      // context across the (possibly sleeping) helper.
      //
      // The helper only yields the fiber, a no-op unless something else is
      // runnable, but the call is a full guest->host thunk (28 Q-regs, 464 B
      // frame) plus a thread_local lookup. Gate it on the scheduler's own
      // give-way flag so the common case is two instructions.
      // hakuX-Boosted: a site MemoryPollParkPass placed in a loop it has
      // shown to be nothing but pause and poll calls in on every pass, with
      // the loop's guest address (SpinPollSiteThunk).
      // hakuX-Boosted (park-hot-loops): the flags are only ever set by
      // MemoryPollParkPass under its settings (park_pause_poll_loops,
      // park_one_block_poll_loops, park_delay_sleds), so the flag alone
      // decides here. A delay site passes kSpinSiteDelayKind beside the
      // address.
      const uint16_t site_flags =
          i.instr->flags & (compiler::passes::kSpinBackoffPollSite |
                            compiler::passes::kSpinBackoffDelaySite);
      if (cvars::guest_scheduler && site_flags) {
        uint64_t site = static_cast<uint64_t>(i.src1.value) >> 32;
        if (site_flags & compiler::passes::kSpinBackoffDelaySite) {
          site |= compiler::passes::kSpinSiteDelayKind;
        }
        if (cvars::park_poll_site_backoff) {
          // hakuX-Boosted (park-hot-loops): the cheap part inline. The
          // scheduler leaves in poll_site_skip how many of the next passes
          // need not call it; each of those costs a load, a store and the
          // preemption flag's test, which still calls in at once when a
          // give-way is asked for (the site's other job). The counter is the
          // thread's own and lies outside the registers the scheduler
          // hashes.
          static_assert(offsetof(ppc::PPCContext, poll_site_skip) % 4 == 0);
          static_assert(offsetof(ppc::PPCContext, poll_site_skip) < 16384);
          static_assert(offsetof(ppc::PPCContext, preempt_requested) < 4096);
          auto& call = e.NewCachedLabel();
          auto& done = e.NewCachedLabel();
          constexpr uint32_t kSkipOffset =
              static_cast<uint32_t>(offsetof(ppc::PPCContext, poll_site_skip));
          e.ldr(e.w16, Xbyak_aarch64::ptr(e.GetContextReg(), kSkipOffset));
          e.cbz(e.w16, call);
          e.sub(e.w16, e.w16, 1);
          e.str(e.w16, Xbyak_aarch64::ptr(e.GetContextReg(), kSkipOffset));
          e.ldrb(e.w16, Xbyak_aarch64::ptr(
                            e.GetContextReg(),
                            static_cast<uint32_t>(offsetof(
                                ppc::PPCContext, preempt_requested))));
          e.cbz(e.w16, done);
          e.L(call);
          e.mov(e.x1, site);
          e.CallNativeSafe(reinterpret_cast<void*>(&SpinPollSiteThunk));
          e.L(done);
          return;
        }
        e.mov(e.x1, site);
        e.CallNativeSafe(reinterpret_cast<void*>(&SpinPollSiteThunk));
        return;
      }
      if (cvars::guest_scheduler) {
        static_assert(offsetof(ppc::PPCContext, preempt_requested) < 4096);
        auto& skip = e.NewCachedLabel();
        e.ldrb(e.w16, Xbyak_aarch64::ptr(
                          e.GetContextReg(),
                          static_cast<uint32_t>(offsetof(
                              ppc::PPCContext, preempt_requested))));
        e.cbz(e.w16, skip);
        e.CallNativeSafe(reinterpret_cast<void*>(&SpinBackoffParkThunk));
        e.L(skip);
        return;
      }
      e.CallNativeSafe(reinterpret_cast<void*>(&SpinBackoffParkThunk));
      return;
    }
    auto& loop = e.NewCachedLabel();
    e.mov(e.w16, count);
    e.L(loop);
    e.isb(Xbyak_aarch64::SY);
    e.sub(e.w16, e.w16, 1);
    e.cbnz(e.w16, loop);
  }
};
EMITTER_OPCODE_TABLE(OPCODE_SPIN_BACKOFF, SPIN_BACKOFF);

// ============================================================================
// OPCODE_MEMORY_BARRIER
// ============================================================================
struct MEMORY_BARRIER
    : Sequence<MEMORY_BARRIER, I<OPCODE_MEMORY_BARRIER, VoidOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    e.dmb(Xbyak_aarch64::ISH);
  }
};
EMITTER_OPCODE_TABLE(OPCODE_MEMORY_BARRIER, MEMORY_BARRIER);

// ============================================================================
// OPCODE_LOAD_BARRIER
// ============================================================================
struct LOAD_BARRIER : Sequence<LOAD_BARRIER, I<OPCODE_LOAD_BARRIER, VoidOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    e.dmb(Xbyak_aarch64::ISHLD);
  }
};
EMITTER_OPCODE_TABLE(OPCODE_LOAD_BARRIER, LOAD_BARRIER);

// ============================================================================
// OPCODE_CACHE_CONTROL
// ============================================================================
struct CACHE_CONTROL
    : Sequence<CACHE_CONTROL,
               I<OPCODE_CACHE_CONTROL, VoidOp, I64Op, OffsetOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    bool is_clflush = false, is_prefetch = false, is_prefetchw = false;
    switch (CacheControlType(i.instr->flags)) {
      case CacheControlType::CACHE_CONTROL_TYPE_DATA_TOUCH:
        is_prefetch = true;
        break;
      case CacheControlType::CACHE_CONTROL_TYPE_DATA_TOUCH_FOR_STORE:
        is_prefetchw = true;
        break;
      case CacheControlType::CACHE_CONTROL_TYPE_DATA_STORE:
      case CacheControlType::CACHE_CONTROL_TYPE_DATA_STORE_AND_FLUSH:
        is_clflush = true;
        break;
      default:
        return;
    }
    auto addr = ComputeMemoryAddress(e, i.src1);
    e.add(e.x0, e.GetMembaseReg(), addr);
    size_t cache_line_size = i.src2.value;
    if (is_clflush) {
      // dc civac, x0
      e.sys(0b011, 0b0111, 0b1110, 0b001, e.x0);
    }
    if (is_prefetch) {
      e.prfm(Xbyak_aarch64::PLDL1KEEP, ptr(e.x0));
    } else if (is_prefetchw) {
      e.prfm(Xbyak_aarch64::PSTL1KEEP, ptr(e.x0));
    }
    if (cache_line_size >= 128) {
      e.eor(e.x0, e.x0, 64);
      if (is_clflush) {
        // dc civac, x0
        e.sys(0b011, 0b0111, 0b1110, 0b001, e.x0);
      }
      if (is_prefetch) {
        e.prfm(Xbyak_aarch64::PLDL1KEEP, ptr(e.x0));
      } else if (is_prefetchw) {
        e.prfm(Xbyak_aarch64::PSTL1KEEP, ptr(e.x0));
      }
    }
  }
};
EMITTER_OPCODE_TABLE(OPCODE_CACHE_CONTROL, CACHE_CONTROL);

template <typename T, bool swap>
static void MMIOAwareStore(void* _ctx, unsigned int guestaddr, T value) {
  if (swap) {
    value = xe::byte_swap(value);
  }
  if (guestaddr >= 0xE0000000) {
    guestaddr += 0x1000;
  }
  auto ctx = reinterpret_cast<ppc::PPCContext*>(_ctx);
  auto gaddr = ctx->processor->memory()->LookupVirtualMappedRange(guestaddr);
  if (!gaddr) {
    *reinterpret_cast<T*>(ctx->virtual_membase + guestaddr) = value;
  } else {
    value = xe::byte_swap(value);
    gaddr->write(nullptr, gaddr->callback_context, guestaddr, value);
  }
}

template <typename T, bool swap>
static T MMIOAwareLoad(void* _ctx, unsigned int guestaddr) {
  T value;
  if (guestaddr >= 0xE0000000) {
    guestaddr += 0x1000;
  }
  auto ctx = reinterpret_cast<ppc::PPCContext*>(_ctx);
  auto gaddr = ctx->processor->memory()->LookupVirtualMappedRange(guestaddr);
  if (!gaddr) {
    value = *reinterpret_cast<T*>(ctx->virtual_membase + guestaddr);
    if (swap) {
      value = xe::byte_swap(value);
    }
  } else {
    // hakuX-Boosted (xenia-edge d739588): handlers return what a byte-swapping
    // load reads, so a load without the swap reverses it, matching the
    // exception path.
    value = gaddr->read(nullptr, gaddr->callback_context, guestaddr);
    if (!swap) {
      value = xe::byte_swap(value);
    }
  }
  return value;
}

// ============================================================================
// OPCODE_LOAD
// ============================================================================
struct LOAD_I8 : Sequence<LOAD_I8, I<OPCODE_LOAD, I8Op, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    // hakuX-Boosted: a64_guest_memory_order = 2.
    const bool ordered = GuestAccessOrdered(e, i.src1);
    auto addr = ComputeGuestAddress(e, i.src1);
    GuestLdrb(e, ordered, i.dest, addr);
    if (IsTracingData()) {
      addr = ComputeMemoryAddress(e, i.src1);
      e.mov(e.w2, i.dest);
      e.mov(e.w1, WReg(addr.getIdx()));
      e.CallNative(reinterpret_cast<void*>(TraceMemoryLoadI8));
    }
  }
};
struct LOAD_I16 : Sequence<LOAD_I16, I<OPCODE_LOAD, I16Op, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    // hakuX-Boosted: a64_guest_memory_order = 2.
    const bool ordered = GuestAccessOrdered(e, i.src1);
    auto addr = ComputeGuestAddress(e, i.src1);
    GuestLdrh(e, ordered, i.dest, addr);
    if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
      e.rev16(i.dest, i.dest);
    }
    if (IsTracingData()) {
      addr = ComputeMemoryAddress(e, i.src1);
      e.mov(e.w2, i.dest);
      e.mov(e.w1, WReg(addr.getIdx()));
      e.CallNative(reinterpret_cast<void*>(TraceMemoryLoadI16));
    }
  }
};
struct LOAD_I32 : Sequence<LOAD_I32, I<OPCODE_LOAD, I32Op, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    // hakuX-Boosted: a64_guest_memory_order = 2.
    const bool ordered = GuestAccessOrdered(e, i.src1);
    if (IsPossibleMMIOInstruction(e, i.instr)) {
      void* mmio_fn = (void*)&MMIOAwareLoad<uint32_t, false>;
      if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
        mmio_fn = (void*)&MMIOAwareLoad<uint32_t, true>;
      }
      if (i.src1.is_constant) {
        e.mov(e.w1,
              static_cast<uint64_t>(static_cast<uint32_t>(i.src1.constant())));
      } else {
        e.mov(e.w1, WReg(i.src1.reg().getIdx()));
      }
      e.CallNativeSafe(mmio_fn);
      e.mov(i.dest, e.w0);
      return;
    }
    if (cvars::emit_inline_mmio_checks && !IsTracingData()) {
      if (i.src1.is_constant) {
        e.mov(e.w17,
              static_cast<uint64_t>(static_cast<uint32_t>(i.src1.constant())));
      } else {
        e.mov(e.w17, WReg(i.src1.reg().getIdx()));
      }
      auto& normal_access = e.NewCachedLabel();
      auto& done = e.NewCachedLabel();
      e.mov(e.w0, 0x7FC00000u);
      e.cmp(e.w17, e.w0);
      e.b(LO, normal_access);
      e.mov(e.w0, 0x7FFFFFFFu);
      e.cmp(e.w17, e.w0);
      e.b(HI, normal_access);
      // MMIO path
      void* mmio_fn = (void*)&MMIOAwareLoad<uint32_t, false>;
      if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
        mmio_fn = (void*)&MMIOAwareLoad<uint32_t, true>;
      }
      e.mov(e.w1, e.w17);
      e.CallNativeSafe(mmio_fn);
      e.mov(i.dest, e.w0);
      e.b(done);
      e.L(normal_access);
      {
        auto addr = ComputeGuestAddress(e, i.src1);
        GuestLdr(e, ordered, i.dest, addr);
        if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
          e.rev(i.dest, i.dest);
        }
      }
      e.L(done);
    } else {
      auto addr = ComputeGuestAddress(e, i.src1);
      GuestLdr(e, ordered, i.dest, addr);
      if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
        e.rev(i.dest, i.dest);
      }
      if (IsTracingData()) {
        addr = ComputeMemoryAddress(e, i.src1);
        e.mov(e.w2, i.dest);
        e.mov(e.w1, WReg(addr.getIdx()));
        e.CallNative(reinterpret_cast<void*>(TraceMemoryLoadI32));
      }
    }
  }
};
struct LOAD_I64 : Sequence<LOAD_I64, I<OPCODE_LOAD, I64Op, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    // hakuX-Boosted: a64_guest_memory_order = 2.
    const bool ordered = GuestAccessOrdered(e, i.src1);
    auto addr = ComputeGuestAddress(e, i.src1);
    GuestLdr(e, ordered, i.dest, addr);
    if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
      e.rev(i.dest, i.dest);
    }
    if (IsTracingData()) {
      addr = ComputeMemoryAddress(e, i.src1);
      e.mov(e.x2, i.dest);
      e.mov(e.w1, WReg(addr.getIdx()));
      e.CallNative(reinterpret_cast<void*>(TraceMemoryLoadI64));
    }
  }
};
struct LOAD_F32 : Sequence<LOAD_F32, I<OPCODE_LOAD, F32Op, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    // hakuX-Boosted: a64_guest_memory_order = 2.
    const bool ordered = GuestAccessOrdered(e, i.src1);
    auto addr = ComputeGuestAddress(e, i.src1);
    if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
      GuestLdr(e, ordered, e.w0, addr);
      e.rev(e.w0, e.w0);
      e.fmov(i.dest, e.w0);
    } else {
      GuestLdr(e, ordered, i.dest, addr);
    }
    if (IsTracingData()) {
      addr = ComputeMemoryAddress(e, i.src1);
      e.mov(VReg(0).b16, VReg(i.dest.reg().getIdx()).b16);
      e.mov(e.w1, WReg(addr.getIdx()));
      e.CallNative(reinterpret_cast<void*>(TraceMemoryLoadF32));
    }
  }
};
struct LOAD_F64 : Sequence<LOAD_F64, I<OPCODE_LOAD, F64Op, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    // hakuX-Boosted: a64_guest_memory_order = 2.
    const bool ordered = GuestAccessOrdered(e, i.src1);
    auto addr = ComputeGuestAddress(e, i.src1);
    if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
      GuestLdr(e, ordered, e.x0, addr);
      e.rev(e.x0, e.x0);
      e.fmov(i.dest, e.x0);
    } else {
      GuestLdr(e, ordered, i.dest, addr);
    }
    if (IsTracingData()) {
      addr = ComputeMemoryAddress(e, i.src1);
      e.mov(VReg(0).b16, VReg(i.dest.reg().getIdx()).b16);
      e.mov(e.w1, WReg(addr.getIdx()));
      e.CallNative(reinterpret_cast<void*>(TraceMemoryLoadF64));
    }
  }
};
struct LOAD_V128 : Sequence<LOAD_V128, I<OPCODE_LOAD, V128Op, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    // hakuX-Boosted: a64_guest_memory_order = 2. No acquire form loads a
    // q register, so a plain ldr then dmb ishld: no later load or store is
    // performed before it, which is what LDAPR gives the other widths.
    const bool ordered = GuestAccessOrdered(e, i.src1);
    // hakuX-Boosted (translator-lean): a64_fold_address_extend.
    auto addr = ComputeGuestAddress(e, i.src1);
    const QReg dest(i.dest.reg().getIdx());
    WithGuestPtr(e, addr, [&](const auto& p) { e.ldr(dest, p); });
    if (ordered) {
      GuestOrderBarrier(e, Xbyak_aarch64::ISHLD);
    }
    if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
      // Reverse bytes within each 32-bit word (PPC BE -> ARM64 LE).
      auto idx = i.dest.reg().getIdx();
      e.rev32(VReg16B(idx), VReg16B(idx));
    }
    if (IsTracingData()) {
      auto trace_addr = ComputeMemoryAddress(e, i.src1);
      e.add(e.x2, e.GetMembaseReg(), trace_addr);
      e.mov(e.w1, WReg(trace_addr.getIdx()));
      e.CallNative(reinterpret_cast<void*>(TraceMemoryLoadV128));
    }
  }
};
EMITTER_OPCODE_TABLE(OPCODE_LOAD, LOAD_I8, LOAD_I16, LOAD_I32, LOAD_I64,
                     LOAD_F32, LOAD_F64, LOAD_V128);

// ============================================================================
// OPCODE_STORE
// ============================================================================
struct STORE_I8 : Sequence<STORE_I8, I<OPCODE_STORE, VoidOp, I64Op, I8Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    // hakuX-Boosted: a64_guest_memory_order = 2.
    const bool ordered = GuestAccessOrdered(e, i.src1);
    auto addr = ComputeGuestAddress(e, i.src1);
    if (i.src2.is_constant) {
      e.mov(e.w17, static_cast<uint64_t>(i.src2.constant() & 0xFF));
      GuestStrb(e, ordered, e.w17, addr);
    } else {
      GuestStrb(e, ordered, i.src2, addr);
    }
    if (IsTracingData()) {
      addr = ComputeMemoryAddress(e, i.src1);
      GuestLdrb(e, ordered, e.w2, addr);
      e.mov(e.w1, WReg(addr.getIdx()));
      e.CallNative(reinterpret_cast<void*>(TraceMemoryStoreI8));
    }
  }
};
struct STORE_I16 : Sequence<STORE_I16, I<OPCODE_STORE, VoidOp, I64Op, I16Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    // hakuX-Boosted: a64_guest_memory_order = 2.
    const bool ordered = GuestAccessOrdered(e, i.src1);
    auto addr = ComputeGuestAddress(e, i.src1);
    if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
      if (i.src2.is_constant) {
        uint16_t val = xe::byte_swap(static_cast<uint16_t>(i.src2.constant()));
        e.mov(e.w17, static_cast<uint64_t>(val));
      } else {
        e.rev16(e.w17, i.src2);
      }
      GuestStrh(e, ordered, e.w17, addr);
    } else {
      if (i.src2.is_constant) {
        e.mov(e.w17, static_cast<uint64_t>(i.src2.constant() & 0xFFFF));
        GuestStrh(e, ordered, e.w17, addr);
      } else {
        GuestStrh(e, ordered, i.src2, addr);
      }
    }
    if (IsTracingData()) {
      addr = ComputeMemoryAddress(e, i.src1);
      GuestLdrh(e, ordered, e.w2, addr);
      e.mov(e.w1, WReg(addr.getIdx()));
      e.CallNative(reinterpret_cast<void*>(TraceMemoryStoreI16));
    }
  }
};
struct STORE_I32 : Sequence<STORE_I32, I<OPCODE_STORE, VoidOp, I64Op, I32Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    // hakuX-Boosted: a64_guest_memory_order = 2.
    const bool ordered = GuestAccessOrdered(e, i.src1);
    if (IsPossibleMMIOInstruction(e, i.instr)) {
      void* mmio_fn = (void*)&MMIOAwareStore<uint32_t, false>;
      if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
        mmio_fn = (void*)&MMIOAwareStore<uint32_t, true>;
      }
      if (i.src1.is_constant) {
        e.mov(e.w1,
              static_cast<uint64_t>(static_cast<uint32_t>(i.src1.constant())));
      } else {
        e.mov(e.w1, WReg(i.src1.reg().getIdx()));
      }
      if (i.src2.is_constant) {
        e.mov(e.w2,
              static_cast<uint64_t>(static_cast<uint32_t>(i.src2.constant())));
      } else {
        e.mov(e.w2, i.src2);
      }
      e.CallNativeSafe(mmio_fn);
      return;
    }
    if (cvars::emit_inline_mmio_checks && !IsTracingData()) {
      if (i.src1.is_constant) {
        e.mov(e.w17,
              static_cast<uint64_t>(static_cast<uint32_t>(i.src1.constant())));
      } else {
        e.mov(e.w17, WReg(i.src1.reg().getIdx()));
      }
      auto& normal_access = e.NewCachedLabel();
      auto& done = e.NewCachedLabel();
      e.mov(e.w0, 0x7FC00000u);
      e.cmp(e.w17, e.w0);
      e.b(LO, normal_access);
      e.mov(e.w0, 0x7FFFFFFFu);
      e.cmp(e.w17, e.w0);
      e.b(HI, normal_access);
      // MMIO path — copy value to w2 before w1 in case src2 is in w1
      void* mmio_fn = (void*)&MMIOAwareStore<uint32_t, false>;
      if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
        mmio_fn = (void*)&MMIOAwareStore<uint32_t, true>;
      }
      if (i.src2.is_constant) {
        e.mov(e.w2,
              static_cast<uint64_t>(static_cast<uint32_t>(i.src2.constant())));
      } else {
        e.mov(e.w2, i.src2);
      }
      e.mov(e.w1, e.w17);
      e.CallNativeSafe(mmio_fn);
      e.b(done);
      e.L(normal_access);
      {
        auto addr = ComputeGuestAddress(e, i.src1);
        if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
          if (i.src2.is_constant) {
            uint32_t val =
                xe::byte_swap(static_cast<uint32_t>(i.src2.constant()));
            e.mov(e.w17, static_cast<uint64_t>(val));
          } else {
            e.rev(e.w17, i.src2);
          }
          GuestStr(e, ordered, e.w17, addr);
        } else {
          if (i.src2.is_constant) {
            e.mov(e.w17, static_cast<uint64_t>(
                             static_cast<uint32_t>(i.src2.constant())));
            GuestStr(e, ordered, e.w17, addr);
          } else {
            GuestStr(e, ordered, i.src2, addr);
          }
        }
      }
      e.L(done);
    } else {
      auto addr = ComputeGuestAddress(e, i.src1);
      if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
        if (i.src2.is_constant) {
          uint32_t val =
              xe::byte_swap(static_cast<uint32_t>(i.src2.constant()));
          e.mov(e.w17, static_cast<uint64_t>(val));
        } else {
          e.rev(e.w17, i.src2);
        }
        GuestStr(e, ordered, e.w17, addr);
      } else {
        if (i.src2.is_constant) {
          e.mov(e.w17, static_cast<uint64_t>(
                           static_cast<uint32_t>(i.src2.constant())));
          GuestStr(e, ordered, e.w17, addr);
        } else {
          GuestStr(e, ordered, i.src2, addr);
        }
      }
      if (IsTracingData()) {
        addr = ComputeMemoryAddress(e, i.src1);
        GuestLdr(e, ordered, e.w2, addr);
        e.mov(e.w1, WReg(addr.getIdx()));
        e.CallNative(reinterpret_cast<void*>(TraceMemoryStoreI32));
      }
    }
  }
};
struct STORE_I64 : Sequence<STORE_I64, I<OPCODE_STORE, VoidOp, I64Op, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    // hakuX-Boosted: a64_guest_memory_order = 2.
    const bool ordered = GuestAccessOrdered(e, i.src1);
    auto addr = ComputeGuestAddress(e, i.src1);
    if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
      if (i.src2.is_constant) {
        uint64_t val = xe::byte_swap(static_cast<uint64_t>(i.src2.constant()));
        e.mov(e.x17, val);
      } else {
        e.rev(e.x17, i.src2);
      }
      GuestStr(e, ordered, e.x17, addr);
    } else {
      if (i.src2.is_constant) {
        e.mov(e.x17, static_cast<uint64_t>(i.src2.constant()));
        GuestStr(e, ordered, e.x17, addr);
      } else {
        GuestStr(e, ordered, i.src2, addr);
      }
    }
    if (IsTracingData()) {
      addr = ComputeMemoryAddress(e, i.src1);
      GuestLdr(e, ordered, e.x2, addr);
      e.mov(e.w1, WReg(addr.getIdx()));
      e.CallNative(reinterpret_cast<void*>(TraceMemoryStoreI64));
    }
  }
};
struct STORE_F32 : Sequence<STORE_F32, I<OPCODE_STORE, VoidOp, I64Op, F32Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    // hakuX-Boosted: a64_guest_memory_order = 2.
    const bool ordered = GuestAccessOrdered(e, i.src1);
    auto addr = ComputeGuestAddress(e, i.src1);
    if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
      if (i.src2.is_constant) {
        uint32_t val =
            xe::byte_swap(static_cast<uint32_t>(i.src2.value->constant.i32));
        e.mov(e.w17, static_cast<uint64_t>(val));
      } else {
        e.fmov(e.w17, i.src2);
        e.rev(e.w17, e.w17);
      }
      GuestStr(e, ordered, e.w17, addr);
    } else {
      if (i.src2.is_constant) {
        e.mov(e.w17, static_cast<uint64_t>(i.src2.value->constant.i32));
        GuestStr(e, ordered, e.w17, addr);
      } else {
        GuestStr(e, ordered, i.src2, addr);
      }
    }
    if (IsTracingData()) {
      addr = ComputeMemoryAddress(e, i.src1);
      GuestLdr(e, ordered, e.s0, addr);
      e.mov(e.w1, WReg(addr.getIdx()));
      e.CallNative(reinterpret_cast<void*>(TraceMemoryStoreF32));
    }
  }
};
struct STORE_F64 : Sequence<STORE_F64, I<OPCODE_STORE, VoidOp, I64Op, F64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    // hakuX-Boosted: a64_guest_memory_order = 2.
    const bool ordered = GuestAccessOrdered(e, i.src1);
    auto addr = ComputeGuestAddress(e, i.src1);
    if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
      if (i.src2.is_constant) {
        uint64_t val =
            xe::byte_swap(static_cast<uint64_t>(i.src2.value->constant.i64));
        e.mov(e.x17, val);
      } else {
        e.fmov(e.x17, i.src2);
        e.rev(e.x17, e.x17);
      }
      GuestStr(e, ordered, e.x17, addr);
    } else {
      if (i.src2.is_constant) {
        e.mov(e.x17, static_cast<uint64_t>(i.src2.value->constant.i64));
        GuestStr(e, ordered, e.x17, addr);
      } else {
        GuestStr(e, ordered, i.src2, addr);
      }
    }
    if (IsTracingData()) {
      addr = ComputeMemoryAddress(e, i.src1);
      GuestLdr(e, ordered, e.d0, addr);
      e.mov(e.w1, WReg(addr.getIdx()));
      e.CallNative(reinterpret_cast<void*>(TraceMemoryStoreF64));
    }
  }
};
struct STORE_V128
    : Sequence<STORE_V128, I<OPCODE_STORE, VoidOp, I64Op, V128Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    // ComputeMemoryAddress may return x0, and LoadV128Const/SrcVReg clobber
    // x0, so save the address to x17 when we need to load a constant source.
    bool need_src_load =
        i.src2.is_constant ||
        (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP);
    // hakuX-Boosted: a64_guest_memory_order = 2. No release form stores a
    // q register, so dmb ishst then a plain str: every earlier store is
    // performed first, and every earlier guest load already is (LDAPR orders
    // what follows it).
    if (GuestAccessOrdered(e, i.src1)) {
      GuestOrderBarrier(e, Xbyak_aarch64::ISHST);
    }
    // hakuX-Boosted (translator-lean): a64_fold_address_extend. In the
    // extended form the address stays in the guest's own register, which
    // nothing below writes, so it needs no copy.
    auto addr = ComputeGuestAddress(e, i.src1);
    if (need_src_load && !addr.extend) {
      e.mov(e.x17, addr.reg);
      addr = GuestAddress(e.x17);
    }
    if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
      // Reverse bytes within each 32-bit word, store via scratch v0.
      int idx = SrcVReg(e, i.src2, 0);
      e.rev32(VReg16B(0), VReg16B(idx));
      WithGuestPtr(e, addr, [&](const auto& p) { e.str(QReg(0), p); });
    } else {
      if (i.src2.is_constant) {
        LoadV128Const(e, 0, i.src2.constant());
        WithGuestPtr(e, addr, [&](const auto& p) { e.str(QReg(0), p); });
      } else {
        const QReg src(i.src2.reg().getIdx());
        WithGuestPtr(e, addr, [&](const auto& p) { e.str(src, p); });
      }
    }
    if (IsTracingData()) {
      auto trace_addr = ComputeMemoryAddress(e, i.src1);
      e.add(e.x2, e.GetMembaseReg(), trace_addr);
      e.mov(e.w1, WReg(trace_addr.getIdx()));
      e.CallNative(reinterpret_cast<void*>(TraceMemoryStoreV128));
    }
  }
};
EMITTER_OPCODE_TABLE(OPCODE_STORE, STORE_I8, STORE_I16, STORE_I32, STORE_I64,
                     STORE_F32, STORE_F64, STORE_V128);

// ============================================================================
// OPCODE_LOAD_CLOCK
// ============================================================================
struct LOAD_CLOCK : Sequence<LOAD_CLOCK, I<OPCODE_LOAD_CLOCK, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    // Call QueryGuestTickCount which updates the clock from host ticks.
    // Reading the cached pointer directly would return stale values for
    // consecutive mftb instructions.
    e.CallNative(reinterpret_cast<void*>(LoadClock));
    e.mov(i.dest, e.x0);
  }
  static uint64_t LoadClock(void* raw_context) {
    return Clock::QueryGuestTickCount();
  }
};
EMITTER_OPCODE_TABLE(OPCODE_LOAD_CLOCK, LOAD_CLOCK);

// ============================================================================
// OPCODE_LOAD_OFFSET / OPCODE_STORE_OFFSET
// ============================================================================
struct LOAD_OFFSET_I8
    : Sequence<LOAD_OFFSET_I8, I<OPCODE_LOAD_OFFSET, I8Op, I64Op, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    // hakuX-Boosted: a64_guest_memory_order = 2.
    const bool ordered = GuestAccessOrdered(e, i.src1, i.src2);
    ComputeMemoryAddressOffset(e, i.src1, i.src2);
    GuestLdrb(e, ordered, i.dest, e.x0);
    if (IsTracingData()) {
      ComputeMemoryAddressOffset(e, i.src1, i.src2);
      e.mov(e.w2, i.dest);
      e.mov(e.w1, e.w0);
      e.CallNative(reinterpret_cast<void*>(TraceMemoryLoadI8));
    }
  }
};
struct LOAD_OFFSET_I16
    : Sequence<LOAD_OFFSET_I16, I<OPCODE_LOAD_OFFSET, I16Op, I64Op, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    // hakuX-Boosted: a64_guest_memory_order = 2.
    const bool ordered = GuestAccessOrdered(e, i.src1, i.src2);
    ComputeMemoryAddressOffset(e, i.src1, i.src2);
    GuestLdrh(e, ordered, i.dest, e.x0);
    if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
      e.rev16(i.dest, i.dest);
    }
    if (IsTracingData()) {
      ComputeMemoryAddressOffset(e, i.src1, i.src2);
      e.mov(e.w2, i.dest);
      e.mov(e.w1, e.w0);
      e.CallNative(reinterpret_cast<void*>(TraceMemoryLoadI16));
    }
  }
};
struct LOAD_OFFSET_I32
    : Sequence<LOAD_OFFSET_I32, I<OPCODE_LOAD_OFFSET, I32Op, I64Op, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    // hakuX-Boosted: a64_guest_memory_order = 2.
    const bool ordered = GuestAccessOrdered(e, i.src1, i.src2);
    if (IsPossibleMMIOInstruction(e, i.instr)) {
      void* mmio_fn = (void*)&MMIOAwareLoad<uint32_t, false>;
      if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
        mmio_fn = (void*)&MMIOAwareLoad<uint32_t, true>;
      }
      if (i.src1.is_constant) {
        e.mov(e.w1,
              static_cast<uint64_t>(static_cast<uint32_t>(i.src1.constant())));
      } else {
        e.mov(e.w1, WReg(i.src1.reg().getIdx()));
      }
      if (i.src2.is_constant) {
        e.mov(e.w17,
              static_cast<uint64_t>(static_cast<uint32_t>(i.src2.constant())));
      } else {
        e.mov(e.w17, WReg(i.src2.reg().getIdx()));
      }
      e.add(e.w1, e.w1, e.w17);
      e.CallNativeSafe(mmio_fn);
      e.mov(i.dest, e.w0);
      return;
    }
    if (cvars::emit_inline_mmio_checks && !IsTracingData()) {
      // Compute raw guest address (src1 + src2) in w17 for range check.
      if (i.src1.is_constant) {
        e.mov(e.w17,
              static_cast<uint64_t>(static_cast<uint32_t>(i.src1.constant())));
      } else {
        e.mov(e.w17, WReg(i.src1.reg().getIdx()));
      }
      if (i.src2.is_constant) {
        uint32_t offset = static_cast<uint32_t>(i.src2.constant());
        if (offset != 0) {
          e.mov(e.w0, static_cast<uint64_t>(offset));
          e.add(e.w17, e.w17, e.w0);
        }
      } else {
        e.add(e.w17, e.w17, WReg(i.src2.reg().getIdx()));
      }
      auto& normal_access = e.NewCachedLabel();
      auto& done = e.NewCachedLabel();
      e.mov(e.w0, 0x7FC00000u);
      e.cmp(e.w17, e.w0);
      e.b(LO, normal_access);
      e.mov(e.w0, 0x7FFFFFFFu);
      e.cmp(e.w17, e.w0);
      e.b(HI, normal_access);
      // MMIO path
      void* mmio_fn = (void*)&MMIOAwareLoad<uint32_t, false>;
      if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
        mmio_fn = (void*)&MMIOAwareLoad<uint32_t, true>;
      }
      e.mov(e.w1, e.w17);
      e.CallNativeSafe(mmio_fn);
      e.mov(i.dest, e.w0);
      e.b(done);
      e.L(normal_access);
      {
        ComputeMemoryAddressOffset(e, i.src1, i.src2);
        GuestLdr(e, ordered, i.dest, e.x0);
        if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
          e.rev(i.dest, i.dest);
        }
      }
      e.L(done);
    } else {
      ComputeMemoryAddressOffset(e, i.src1, i.src2);
      GuestLdr(e, ordered, i.dest, e.x0);
      if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
        e.rev(i.dest, i.dest);
      }
      if (IsTracingData()) {
        ComputeMemoryAddressOffset(e, i.src1, i.src2);
        e.mov(e.w2, i.dest);
        e.mov(e.w1, e.w0);
        e.CallNative(reinterpret_cast<void*>(TraceMemoryLoadI32));
      }
    }
  }
};
struct LOAD_OFFSET_I64
    : Sequence<LOAD_OFFSET_I64, I<OPCODE_LOAD_OFFSET, I64Op, I64Op, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    // hakuX-Boosted: a64_guest_memory_order = 2.
    const bool ordered = GuestAccessOrdered(e, i.src1, i.src2);
    ComputeMemoryAddressOffset(e, i.src1, i.src2);
    GuestLdr(e, ordered, i.dest, e.x0);
    if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
      e.rev(i.dest, i.dest);
    }
    if (IsTracingData()) {
      ComputeMemoryAddressOffset(e, i.src1, i.src2);
      e.mov(e.x2, i.dest);
      e.mov(e.w1, e.w0);
      e.CallNative(reinterpret_cast<void*>(TraceMemoryLoadI64));
    }
  }
};
EMITTER_OPCODE_TABLE(OPCODE_LOAD_OFFSET, LOAD_OFFSET_I8, LOAD_OFFSET_I16,
                     LOAD_OFFSET_I32, LOAD_OFFSET_I64);

struct STORE_OFFSET_I8
    : Sequence<STORE_OFFSET_I8,
               I<OPCODE_STORE_OFFSET, VoidOp, I64Op, I64Op, I8Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    // hakuX-Boosted: a64_guest_memory_order = 2.
    const bool ordered = GuestAccessOrdered(e, i.src1, i.src2);
    ComputeMemoryAddressOffset(e, i.src1, i.src2);
    if (i.src3.is_constant) {
      e.mov(e.w17, static_cast<uint64_t>(i.src3.constant() & 0xFF));
      GuestStrb(e, ordered, e.w17, e.x0);
    } else {
      GuestStrb(e, ordered, i.src3, e.x0);
    }
    if (IsTracingData()) {
      ComputeMemoryAddressOffset(e, i.src1, i.src2);
      GuestLdrb(e, ordered, e.w2, e.x0);
      e.mov(e.w1, e.w0);
      e.CallNative(reinterpret_cast<void*>(TraceMemoryStoreI8));
    }
  }
};
struct STORE_OFFSET_I16
    : Sequence<STORE_OFFSET_I16,
               I<OPCODE_STORE_OFFSET, VoidOp, I64Op, I64Op, I16Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    // hakuX-Boosted: a64_guest_memory_order = 2.
    const bool ordered = GuestAccessOrdered(e, i.src1, i.src2);
    ComputeMemoryAddressOffset(e, i.src1, i.src2);
    if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
      if (i.src3.is_constant) {
        uint16_t val = xe::byte_swap(static_cast<uint16_t>(i.src3.constant()));
        e.mov(e.w17, static_cast<uint64_t>(val));
      } else {
        e.rev16(e.w17, i.src3);
      }
      GuestStrh(e, ordered, e.w17, e.x0);
    } else {
      if (i.src3.is_constant) {
        e.mov(e.w17, static_cast<uint64_t>(i.src3.constant() & 0xFFFF));
        GuestStrh(e, ordered, e.w17, e.x0);
      } else {
        GuestStrh(e, ordered, i.src3, e.x0);
      }
    }
    if (IsTracingData()) {
      ComputeMemoryAddressOffset(e, i.src1, i.src2);
      GuestLdrh(e, ordered, e.w2, e.x0);
      e.mov(e.w1, e.w0);
      e.CallNative(reinterpret_cast<void*>(TraceMemoryStoreI16));
    }
  }
};
struct STORE_OFFSET_I32
    : Sequence<STORE_OFFSET_I32,
               I<OPCODE_STORE_OFFSET, VoidOp, I64Op, I64Op, I32Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    // hakuX-Boosted: a64_guest_memory_order = 2.
    const bool ordered = GuestAccessOrdered(e, i.src1, i.src2);
    if (IsPossibleMMIOInstruction(e, i.instr)) {
      void* mmio_fn = (void*)&MMIOAwareStore<uint32_t, false>;
      if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
        mmio_fn = (void*)&MMIOAwareStore<uint32_t, true>;
      }
      if (i.src1.is_constant) {
        e.mov(e.w1,
              static_cast<uint64_t>(static_cast<uint32_t>(i.src1.constant())));
      } else {
        e.mov(e.w1, WReg(i.src1.reg().getIdx()));
      }
      if (i.src2.is_constant) {
        e.mov(e.w17,
              static_cast<uint64_t>(static_cast<uint32_t>(i.src2.constant())));
      } else {
        e.mov(e.w17, WReg(i.src2.reg().getIdx()));
      }
      e.add(e.w1, e.w1, e.w17);
      if (i.src3.is_constant) {
        e.mov(e.w2,
              static_cast<uint64_t>(static_cast<uint32_t>(i.src3.constant())));
      } else {
        e.mov(e.w2, i.src3);
      }
      e.CallNativeSafe(mmio_fn);
      return;
    }
    if (cvars::emit_inline_mmio_checks && !IsTracingData()) {
      // Compute raw guest address (src1 + src2) in w17 for range check.
      if (i.src1.is_constant) {
        e.mov(e.w17,
              static_cast<uint64_t>(static_cast<uint32_t>(i.src1.constant())));
      } else {
        e.mov(e.w17, WReg(i.src1.reg().getIdx()));
      }
      if (i.src2.is_constant) {
        uint32_t offset = static_cast<uint32_t>(i.src2.constant());
        if (offset != 0) {
          e.mov(e.w0, static_cast<uint64_t>(offset));
          e.add(e.w17, e.w17, e.w0);
        }
      } else {
        e.add(e.w17, e.w17, WReg(i.src2.reg().getIdx()));
      }
      auto& normal_access = e.NewCachedLabel();
      auto& done = e.NewCachedLabel();
      e.mov(e.w0, 0x7FC00000u);
      e.cmp(e.w17, e.w0);
      e.b(LO, normal_access);
      e.mov(e.w0, 0x7FFFFFFFu);
      e.cmp(e.w17, e.w0);
      e.b(HI, normal_access);
      // MMIO path — copy value to w2 before w1 in case src3 is in w1
      void* mmio_fn = (void*)&MMIOAwareStore<uint32_t, false>;
      if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
        mmio_fn = (void*)&MMIOAwareStore<uint32_t, true>;
      }
      if (i.src3.is_constant) {
        e.mov(e.w2,
              static_cast<uint64_t>(static_cast<uint32_t>(i.src3.constant())));
      } else {
        e.mov(e.w2, i.src3);
      }
      e.mov(e.w1, e.w17);
      e.CallNativeSafe(mmio_fn);
      e.b(done);
      e.L(normal_access);
      {
        ComputeMemoryAddressOffset(e, i.src1, i.src2);
        if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
          if (i.src3.is_constant) {
            uint32_t val =
                xe::byte_swap(static_cast<uint32_t>(i.src3.constant()));
            e.mov(e.w17, static_cast<uint64_t>(val));
          } else {
            e.rev(e.w17, i.src3);
          }
          GuestStr(e, ordered, e.w17, e.x0);
        } else {
          if (i.src3.is_constant) {
            e.mov(e.w17, static_cast<uint64_t>(
                             static_cast<uint32_t>(i.src3.constant())));
            GuestStr(e, ordered, e.w17, e.x0);
          } else {
            GuestStr(e, ordered, i.src3, e.x0);
          }
        }
      }
      e.L(done);
    } else {
      ComputeMemoryAddressOffset(e, i.src1, i.src2);
      if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
        if (i.src3.is_constant) {
          uint32_t val =
              xe::byte_swap(static_cast<uint32_t>(i.src3.constant()));
          e.mov(e.w17, static_cast<uint64_t>(val));
        } else {
          e.rev(e.w17, i.src3);
        }
        GuestStr(e, ordered, e.w17, e.x0);
      } else {
        if (i.src3.is_constant) {
          e.mov(e.w17, static_cast<uint64_t>(
                           static_cast<uint32_t>(i.src3.constant())));
          GuestStr(e, ordered, e.w17, e.x0);
        } else {
          GuestStr(e, ordered, i.src3, e.x0);
        }
      }
      if (IsTracingData()) {
        ComputeMemoryAddressOffset(e, i.src1, i.src2);
        GuestLdr(e, ordered, e.w2, e.x0);
        e.mov(e.w1, e.w0);
        e.CallNative(reinterpret_cast<void*>(TraceMemoryStoreI32));
      }
    }
  }
};
struct STORE_OFFSET_I64
    : Sequence<STORE_OFFSET_I64,
               I<OPCODE_STORE_OFFSET, VoidOp, I64Op, I64Op, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    // hakuX-Boosted: a64_guest_memory_order = 2.
    const bool ordered = GuestAccessOrdered(e, i.src1, i.src2);
    ComputeMemoryAddressOffset(e, i.src1, i.src2);
    if (i.instr->flags & LoadStoreFlags::LOAD_STORE_BYTE_SWAP) {
      if (i.src3.is_constant) {
        uint64_t val = xe::byte_swap(static_cast<uint64_t>(i.src3.constant()));
        e.mov(e.x17, val);
      } else {
        e.rev(e.x17, i.src3);
      }
      GuestStr(e, ordered, e.x17, e.x0);
    } else {
      if (i.src3.is_constant) {
        e.mov(e.x17, static_cast<uint64_t>(i.src3.constant()));
        GuestStr(e, ordered, e.x17, e.x0);
      } else {
        GuestStr(e, ordered, i.src3, e.x0);
      }
    }
    if (IsTracingData()) {
      ComputeMemoryAddressOffset(e, i.src1, i.src2);
      GuestLdr(e, ordered, e.x2, e.x0);
      e.mov(e.w1, e.w0);
      e.CallNative(reinterpret_cast<void*>(TraceMemoryStoreI64));
    }
  }
};
EMITTER_OPCODE_TABLE(OPCODE_STORE_OFFSET, STORE_OFFSET_I8, STORE_OFFSET_I16,
                     STORE_OFFSET_I32, STORE_OFFSET_I64);

// ============================================================================
// OPCODE_MEMSET
// ============================================================================
static const bool zva_enable = (xe_cpu_mrs(DCZID_EL0) & 0b1'0000) == 0;
static const uint64_t zva_length = (4ULL << (xe_cpu_mrs(DCZID_EL0) & 0b0'1111));

struct MEMSET_I64
    : Sequence<MEMSET_I64, I<OPCODE_MEMSET, VoidOp, I64Op, I8Op, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    assert_true(i.src2.is_constant);
    assert_true(i.src3.is_constant);
    assert_true(i.src2.constant() == 0);
    // memset(membase + guest_addr, 0, length)
    // Only used by dcbz/dcbz128: constant zero value, constant aligned size.
    // hakuX-Boosted: a64_guest_memory_order = 2, as for a 128-bit store.
    if (GuestAccessOrdered(e, i.src1)) {
      GuestOrderBarrier(e, Xbyak_aarch64::ISHST);
    }
    auto addr = ComputeMemoryAddress(e, i.src1);
    e.add(e.x0, e.GetMembaseReg(), addr);
    const uint64_t len = i.src3.constant();
    uint64_t off = 0;

    // Use `dc zva` if it writes more bytes at a time than STP
    if (zva_enable && len >= zva_length && zva_length > 16) {
      for (; off + zva_length <= len; off += zva_length) {
        // dc zva, x0
        e.sys(0b011, 0b0111, 0b0100, 0b001, e.x0);
        if (off + zva_length < len) {
          e.add(e.x0, e.x0, zva_length);
        }
      }
    }

    // Inline with STP xzr, xzr pairs (16 bytes each)
    for (; off + 16 <= len; off += 16) {
      e.stp(e.xzr, e.xzr, AdrPostImm(e.x0, 16));
    }
    // Handle remaining bytes (0-15)
    if (off + 8 <= len) {
      e.str(e.xzr, AdrPostImm(e.x0, 8));
      off += 8;
    }
    if (off + 4 <= len) {
      e.str(e.wzr, AdrPostImm(e.x0, 4));
      off += 4;
    }
    // Byte loop for any remaining 0-3 bytes
    for (; off + 1 <= len; off += 1) {
      e.strb(e.wzr, AdrPostImm(e.x0, 1));
    }

    if (IsTracingData()) {
      auto trace_addr = ComputeMemoryAddress(e, i.src1);
      e.mov(e.w3, static_cast<uint64_t>(i.src3.constant()));
      e.mov(e.w2, static_cast<uint64_t>(i.src2.constant()));
      e.mov(e.w1, WReg(trace_addr.getIdx()));
      e.CallNative(reinterpret_cast<void*>(TraceMemset));
    }
  }
};
EMITTER_OPCODE_TABLE(OPCODE_MEMSET, MEMSET_I64);

// ============================================================================
// ============================================================================
// OPCODE_ATOMIC_COMPARE_EXCHANGE
// ============================================================================
struct ATOMIC_COMPARE_EXCHANGE_I32
    : Sequence<ATOMIC_COMPARE_EXCHANGE_I32,
               I<OPCODE_ATOMIC_COMPARE_EXCHANGE, I8Op, I64Op, I32Op, I32Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    // Compute full host address (ldxr/stxr need base-only [Xn] addressing).
    auto addr = ComputeMemoryAddress(e, i.src1);
    e.add(e.x16, e.GetMembaseReg(), addr);
    // src2 = expected, src3 = desired. hakuX-Boosted: in x16, x17 and x8
    // (were x4, x5, x6, which a64_scratch_gpr_pool hands out).
    if (i.src2.is_constant) {
      e.mov(e.w17,
            static_cast<uint64_t>(static_cast<uint32_t>(i.src2.constant())));
    } else {
      e.mov(e.w17, i.src2);
    }
    if (i.src3.is_constant) {
      e.mov(e.w8,
            static_cast<uint64_t>(static_cast<uint32_t>(i.src3.constant())));
    } else {
      e.mov(e.w8, i.src3);
    }

    if (e.IsFeatureEnabled(kA64EmitLSE)) {
      e.mov(e.w0, e.w17);
      e.casal(e.w17, e.w8, ptr(e.x16));
      e.cmp(e.w17, e.w0);
      e.cset(i.dest, Xbyak_aarch64::EQ);
      return;
    }

    auto& retry = e.NewCachedLabel();
    auto& fail = e.NewCachedLabel();
    auto& done = e.NewCachedLabel();
    e.L(retry);
    e.ldaxr(e.w2, ptr(e.x16));
    e.cmp(e.w2, e.w17);
    e.b(Xbyak_aarch64::NE, fail);
    e.stlxr(e.w3, e.w8, ptr(e.x16));
    e.cbnz(e.w3, retry);
    e.mov(i.dest, 1);
    e.b(done);
    e.L(fail);
    e.clrex(15);
    e.mov(i.dest, 0);
    e.L(done);
  }
};
struct ATOMIC_COMPARE_EXCHANGE_I64
    : Sequence<ATOMIC_COMPARE_EXCHANGE_I64,
               I<OPCODE_ATOMIC_COMPARE_EXCHANGE, I8Op, I64Op, I64Op, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    auto addr = ComputeMemoryAddress(e, i.src1);
    e.add(e.x16, e.GetMembaseReg(), addr);
    if (i.src2.is_constant) {
      e.mov(e.x17, static_cast<uint64_t>(i.src2.constant()));
    } else {
      e.mov(e.x17, i.src2);
    }
    if (i.src3.is_constant) {
      e.mov(e.x8, static_cast<uint64_t>(i.src3.constant()));
    } else {
      e.mov(e.x8, i.src3);
    }

    if (e.IsFeatureEnabled(kA64EmitLSE)) {
      e.mov(e.x0, e.x17);
      e.casal(e.x17, e.x8, ptr(e.x16));
      e.cmp(e.x17, e.x0);
      e.cset(i.dest, Xbyak_aarch64::EQ);
      return;
    }

    auto& retry = e.NewCachedLabel();
    auto& fail = e.NewCachedLabel();
    auto& done = e.NewCachedLabel();
    e.L(retry);
    e.ldaxr(e.x2, ptr(e.x16));
    e.cmp(e.x2, e.x17);
    e.b(Xbyak_aarch64::NE, fail);
    e.stlxr(e.w3, e.x8, ptr(e.x16));
    e.cbnz(e.w3, retry);
    e.mov(i.dest, 1);
    e.b(done);
    e.L(fail);
    e.clrex(15);
    e.mov(i.dest, 0);
    e.L(done);
  }
};
EMITTER_OPCODE_TABLE(OPCODE_ATOMIC_COMPARE_EXCHANGE,
                     ATOMIC_COMPARE_EXCHANGE_I32, ATOMIC_COMPARE_EXCHANGE_I64);

// ============================================================================
// OPCODE_LOAD_MMIO / OPCODE_STORE_MMIO
// ============================================================================
struct LOAD_MMIO_I32
    : Sequence<LOAD_MMIO_I32, I<OPCODE_LOAD_MMIO, I32Op, OffsetOp, OffsetOp>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    auto mmio_range = reinterpret_cast<MMIORange*>(i.src1.value);
    auto read_address = uint32_t(i.src2.value);
    // CallNativeSafe: thunk sets x0=PPCContext*, x1/x2/x3 pass through.
    // MMIOReadCallback(void* ppc_ctx, void* callback_ctx, uint32_t addr).
    e.mov(e.x1, uint64_t(mmio_range->callback_context));
    e.mov(e.w2, static_cast<uint64_t>(read_address));
    e.CallNativeSafe(reinterpret_cast<void*>(mmio_range->read));
    e.rev(e.w0, e.w0);
    e.mov(i.dest, e.w0);
  }
};
EMITTER_OPCODE_TABLE(OPCODE_LOAD_MMIO, LOAD_MMIO_I32);

struct STORE_MMIO_I32
    : Sequence<STORE_MMIO_I32,
               I<OPCODE_STORE_MMIO, VoidOp, OffsetOp, OffsetOp, I32Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    auto mmio_range = reinterpret_cast<MMIORange*>(i.src1.value);
    auto write_address = uint32_t(i.src2.value);
    // CallNativeSafe: thunk sets x0=PPCContext*, x1/x2/x3 pass through.
    // MMIOWriteCallback(void* ppc_ctx, void* callback_ctx, uint32_t addr,
    //                   uint32_t value).
    e.mov(e.x1, uint64_t(mmio_range->callback_context));
    e.mov(e.w2, static_cast<uint64_t>(write_address));
    if (i.src3.is_constant) {
      e.mov(e.w3, static_cast<uint64_t>(
                      xe::byte_swap(static_cast<uint32_t>(i.src3.constant()))));
    } else {
      e.mov(e.w3, i.src3);
      e.rev(e.w3, e.w3);
    }
    e.CallNativeSafe(reinterpret_cast<void*>(mmio_range->write));
  }
};
EMITTER_OPCODE_TABLE(OPCODE_STORE_MMIO, STORE_MMIO_I32);

// ============================================================================
// OPCODE_RESERVED_LOAD / OPCODE_RESERVED_STORE
// ============================================================================
// Helper: get pointer to A64BackendContext.
// x19 is the dedicated backend context register, so this is a no-op
// accessor for readability. The returned register is x19.
static const Xbyak_aarch64::XReg& LoadBackendCtxPtr(A64Emitter& e) {
  return e.GetBackendCtxReg();
}

// Two paths, selected by a64_native_reserved_ops, keeping the same
// reservation (address, granule generation, word, flag) against the same
// generation counters (one per 128-byte granule, hashed), so they mix:
//  - Software (cvar off, an instruction that may touch MMIO, or a host without
//    FEAT_LSE): RESERVED_LOAD/STORE call host helpers.
//  - Native (cvar on, default): inline, no thunk. lwarx reads the granule's
//    generation (acquire), then the word, and arms a per-thread reserve flag.
//    stwcx. checks the word and the generation inside one exclusive window
//    (between the ldaxr and the stlxr of the word), stores, then moves the
//    generation on.
// hakuX-Boosted (from Xendroid+ 3a76eef78, AGPL-3.0, adapted): the native
// stwcx. used to be one CAS on the word alone, which cannot see another thread
// change the word and change it back between the guest's lwarx and stwcx.
// (ABA), and the software path checked the generation and then CASed, which
// leaves a window a thread descheduled in between cannot see through. On the
// console any store kills the reservation, and titles rely on it: Need for
// Speed Most Wanted's job pool (a Treiber stack with no tag) handed one job to
// two threads when a pop was preempted between lwarx and stwcx., and crashed
// in about 40% of launches (0 of 14 with this, on Xendroid+'s device). Every
// successful stwcx. moves the generation, and a context switch or a store to
// the word ends the exclusive window, so the check and the store are one step.
// Plain stores don't move it, on either path, so a plain store putting the
// same word back still goes unseen.
// An EARLIER native design armed the hardware exclusive monitor at lwarx and
// consumed it with a bare stlxr at stwcx., but that monitor only survives a
// window with no intervening memory access: a register spill or a context or
// guest access between the (far apart) guest lwarx and stwcx. cleared it every
// iteration, and the guest retry loop livelocked (hung Forza Horizon). The
// window here holds one load of the generation and nothing else, and falls
// back to the old check-then-CAS after a few failed exclusive stores. The
// guest byte-swap is a separate HIR op on both paths, so the captured and
// compared value is the raw word.

// The width of a generation counter's index, the granule number's low bits.
constexpr uint32_t kReserveEntryBits = 20;
static_assert((1u << kReserveEntryBits) == A64_RESERVE_NUM_ENTRIES);
static_assert(offsetof(ReserveHelper, generations) == 0);

// Whether a reserved access takes the native path. It uses CASAL and STADDL,
// so a host without FEAT_LSE takes the software thunks (it raised SIGILL at
// the first stwcx. on ARMv8.0 cores; Xendroid+ bfecd7ce2 found it).
static bool UseNativeReservedOps(A64Emitter& e, const hir::Instr* instr) {
  return cvars::a64_native_reserved_ops && e.IsFeatureEnabled(kA64EmitLSE) &&
         !IsPossibleMMIOInstruction(e, instr);
}

// w1 = the guest address of a reserved access as the software helpers key
// reservations, before ComputeMemoryAddress offsets it.
static void LoadReserveAddress(A64Emitter& e, const I64Op& guest) {
  if (guest.is_constant) {
    e.mov(e.w1,
          static_cast<uint64_t>(static_cast<uint32_t>(guest.constant())));
  } else {
    e.mov(e.w1, WReg(guest.reg().getIdx()));
  }
}

// x2 = the generation counter of the granule of the guest address in w1 (the
// software helpers' ReserveGranule). Clobbers |scratch|.
static void LoadReserveGranule(A64Emitter& e, const XReg& scratch) {
  e.ldr(e.x2, ptr(LoadBackendCtxPtr(e),
                  static_cast<uint32_t>(
                      offsetof(A64BackendContext, reserve_helper_))));
  e.ubfx(WReg(scratch.getIdx()), e.w1, A64_RESERVE_GRANULE_SHIFT,
         kReserveEntryBits);
  e.add(e.x2, e.x2, scratch, Xbyak_aarch64::LSL, 2);
}

// Native lwarx before the word: records the guest address and the generation
// of its granule. The acquire keeps the word, read next, from being older
// than the generation: a store landing in between moved it on, so stwcx.
// fails. Clobbers x1-x3.
static void EmitNativeReserve(A64Emitter& e, const I64Op& guest) {
  auto bctx = LoadBackendCtxPtr(e);
  LoadReserveAddress(e, guest);
  LoadReserveGranule(e, e.x3);
  e.ldar(e.w3, ptr(e.x2));
  e.str(e.w3, ptr(bctx, static_cast<uint32_t>(offsetof(
                            A64BackendContext, reserve_generation))));
  e.str(e.w1, ptr(bctx, static_cast<uint32_t>(
                            offsetof(A64BackendContext, reserve_address))));
}

// Exclusive stores a stwcx. retries before falling back (see below).
constexpr uint32_t kStoreConditionalExclusiveTries = 16;

// Native stwcx.: the value to store in x3 (w3 for a word). Consumes the
// reservation (stwcx. always does, stored or not); fails without one (no
// matching lwarx, exactly like PPC), with one on another address (like the
// software helpers), or when the granule's generation or the word moved since
// the lwarx. Otherwise stores and moves the generation on, failing every other
// reservation on the granule. |dest| (CR0.eq) = stored. Clobbers x0-x2, x8,
// x16 and x17 (not x4-x7, which a64_scratch_gpr_pool hands out; Xendroid+
// uses x4 and x5 here).
//
// Both checks sit between the ldaxr and the stlxr, so a context switch or a
// store to the word anywhere before the store fails it and the loop checks
// again; checking the generation before the ldaxr would leave a window for a
// thread descheduled there. The generation load inside the exclusive pair is
// outside the architecture's forward-progress guarantee, so after a few failed
// exclusive stores (on a core whose monitor that load clears) it falls back to
// checking the generation, then one CAS on the word: never a livelock, at
// worst the old window.
template <typename Reg>
static void EmitNativeStoreConditional(A64Emitter& e, const I64Op& guest,
                                       const Reg& value,
                                       const Xbyak_aarch64::WReg& dest) {
  static_assert(std::is_same_v<Reg, XReg> || std::is_same_v<Reg, WReg>);
  auto bctx = LoadBackendCtxPtr(e);
  LoadReserveAddress(e, guest);
  // Writes x0 (and w17 on one fix-up path), not w1.
  auto addr = ComputeMemoryAddress(e, guest);
  e.add(e.x16, e.GetMembaseReg(), addr);
  auto& sc_retry = e.NewCachedLabel();
  auto& sc_stored = e.NewCachedLabel();
  auto& sc_fail_exclusive = e.NewCachedLabel();
  auto& sc_fail = e.NewCachedLabel();
  auto& sc_done = e.NewCachedLabel();
  const uint32_t kFlagsOff =
      static_cast<uint32_t>(offsetof(A64BackendContext, flags));
  e.ldr(e.w0, ptr(bctx, kFlagsOff));
  e.and_(e.w2, e.w0, uint64_t(1) << kA64BackendHasReserveBit);
  e.eor(e.w0, e.w0, e.w2);  // clear reserve flag (w2 = mask if set, else 0)
  e.str(e.w0, ptr(bctx, kFlagsOff));
  e.cbz(e.w2, sc_fail);
  e.ldr(e.w2, ptr(bctx, static_cast<uint32_t>(
                            offsetof(A64BackendContext, reserve_address))));
  e.cmp(e.w2, e.w1);
  e.bne(sc_fail);
  LoadReserveGranule(e, e.x0);
  // w17 = the generation at the lwarx, x1/w1 = the word then.
  e.ldr(e.w17, ptr(bctx, static_cast<uint32_t>(offsetof(
                             A64BackendContext, reserve_generation))));
  const Reg expected(1);
  const Reg current(0);
  e.ldr(expected, ptr(bctx, static_cast<uint32_t>(offsetof(
                                A64BackendContext, cached_reserve_value_))));
  e.mov(e.w8, kStoreConditionalExclusiveTries);
  e.L(sc_retry);
  e.ldaxr(current, ptr(e.x16));
  e.cmp(current, expected);
  e.bne(sc_fail_exclusive);
  // The acquire of the ldaxr keeps this from being older than the word.
  e.ldr(e.w0, ptr(e.x2));
  e.cmp(e.w0, e.w17);
  e.bne(sc_fail_exclusive);
  e.stlxr(e.w0, value, ptr(e.x16));
  e.cbz(e.w0, sc_stored);
  e.subs(e.w8, e.w8, 1);
  e.bne(sc_retry);
  // Fallback: the generation, then one CAS on the word.
  e.ldar(e.w0, ptr(e.x2));
  e.cmp(e.w0, e.w17);
  e.bne(sc_fail);
  e.mov(current, expected);
  e.casal(current, value, ptr(e.x16));
  e.cmp(current, expected);
  e.bne(sc_fail);
  e.L(sc_stored);
  e.mov(e.w0, 1);
  e.staddl(e.w0, ptr(e.x2));
  e.mov(dest, 1);
  e.b(sc_done);
  e.L(sc_fail_exclusive);
  e.clrex(15);
  e.L(sc_fail);
  e.mov(dest, 0);
  e.L(sc_done);
}

struct RESERVED_LOAD_I32
    : Sequence<RESERVED_LOAD_I32, I<OPCODE_RESERVED_LOAD, I32Op, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    if (UseNativeReservedOps(e, i.instr)) {
      // The generation, then plain load + capture (value, reserve flag); the
      // matching stwcx. validates both in one exclusive window.
      EmitNativeReserve(e, i.src1);
      auto addr = ComputeMemoryAddress(e, i.src1);
      e.add(e.x16, e.GetMembaseReg(), addr);
      // hakuX-Boosted: a64_guest_memory_order = 2, an acquire load.
      if (GuestMemoryOrderLevel() == 2) {
        e.ldapr(i.dest, ptr(e.x16));
      } else {
        e.ldr(i.dest, ptr(e.x16));
      }
      auto bctx = LoadBackendCtxPtr(e);
      e.str(i.dest, ptr(bctx, static_cast<uint32_t>(offsetof(
                                A64BackendContext, cached_reserve_value_))));
      const uint32_t kFlagsOff =
          static_cast<uint32_t>(offsetof(A64BackendContext, flags));
      e.ldr(e.w0, ptr(bctx, kFlagsOff));
      e.orr(e.w0, e.w0, uint64_t(1) << kA64BackendHasReserveBit);
      e.str(e.w0, ptr(bctx, kFlagsOff));
      return;
    }
    if (i.src1.is_constant) {
      e.mov(e.w1, static_cast<uint32_t>(i.src1.constant()));
    } else {
      e.mov(e.w1, WReg(i.src1.reg().getIdx()));
    }
    e.CallNativeSafe(e.backend()->try_acquire_reservation_helper_);
    auto addr = ComputeMemoryAddress(e, i.src1);
    // hakuX-Boosted: a64_guest_memory_order = 2, an acquire load.
    GuestLdr(e, GuestMemoryOrderLevel() == 2, i.dest.reg(), addr);
    auto bctx = LoadBackendCtxPtr(e);
    e.mov(e.w0, i.dest);
    e.str(e.x0, ptr(bctx, static_cast<uint32_t>(offsetof(
                              A64BackendContext, cached_reserve_value_))));
  }
};
struct RESERVED_LOAD_I64
    : Sequence<RESERVED_LOAD_I64, I<OPCODE_RESERVED_LOAD, I64Op, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    if (UseNativeReservedOps(e, i.instr)) {
      // The generation, then plain load + capture (value, reserve flag); the
      // matching stwcx. validates both in one exclusive window.
      EmitNativeReserve(e, i.src1);
      auto addr = ComputeMemoryAddress(e, i.src1);
      e.add(e.x16, e.GetMembaseReg(), addr);
      // hakuX-Boosted: a64_guest_memory_order = 2, an acquire load.
      if (GuestMemoryOrderLevel() == 2) {
        e.ldapr(i.dest, ptr(e.x16));
      } else {
        e.ldr(i.dest, ptr(e.x16));
      }
      auto bctx = LoadBackendCtxPtr(e);
      e.str(i.dest, ptr(bctx, static_cast<uint32_t>(offsetof(
                                A64BackendContext, cached_reserve_value_))));
      const uint32_t kFlagsOff =
          static_cast<uint32_t>(offsetof(A64BackendContext, flags));
      e.ldr(e.w0, ptr(bctx, kFlagsOff));
      e.orr(e.w0, e.w0, uint64_t(1) << kA64BackendHasReserveBit);
      e.str(e.w0, ptr(bctx, kFlagsOff));
      return;
    }
    if (i.src1.is_constant) {
      e.mov(e.w1, static_cast<uint32_t>(i.src1.constant()));
    } else {
      e.mov(e.w1, WReg(i.src1.reg().getIdx()));
    }
    e.CallNativeSafe(e.backend()->try_acquire_reservation_helper_);
    auto addr = ComputeMemoryAddress(e, i.src1);
    // hakuX-Boosted: a64_guest_memory_order = 2, an acquire load.
    GuestLdr(e, GuestMemoryOrderLevel() == 2, i.dest.reg(), addr);
    auto bctx = LoadBackendCtxPtr(e);
    e.str(i.dest, ptr(bctx, static_cast<uint32_t>(offsetof(
                                A64BackendContext, cached_reserve_value_))));
  }
};
EMITTER_OPCODE_TABLE(OPCODE_RESERVED_LOAD, RESERVED_LOAD_I32,
                     RESERVED_LOAD_I64);

// Native SC: EmitNativeStoreConditional. The value is HIR-byte-swapped
// already. No spanning monitor, so no window for a spill or context access to
// clear and no livelock.
struct RESERVED_STORE_I32
    : Sequence<RESERVED_STORE_I32,
               I<OPCODE_RESERVED_STORE, I8Op, I64Op, I32Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    if (UseNativeReservedOps(e, i.instr)) {
      // Stage the value before clobbering w0 via ComputeMemoryAddress.
      if (i.src2.is_constant) {
        e.mov(e.w3, static_cast<uint32_t>(i.src2.constant()));
      } else {
        e.mov(e.w3, WReg(i.src2.reg().getIdx()));
      }
      EmitNativeStoreConditional(e, i.src1, e.w3, i.dest);
      return;
    }
    // Compute host address into x2 first; ComputeMemoryAddress writes w0
    // and CallNativeSafe will clobber x0-x18 anyway, so x2 must be set up
    // before populating other arg regs (and before the call).
    auto addr = ComputeMemoryAddress(e, i.src1);
    e.add(e.x2, e.GetMembaseReg(), addr);
    if (i.src2.is_constant) {
      e.mov(e.w3, static_cast<uint32_t>(i.src2.constant()));
    } else {
      e.mov(e.w3, WReg(i.src2.reg().getIdx()));
    }
    if (i.src1.is_constant) {
      e.mov(e.w1, static_cast<uint32_t>(i.src1.constant()));
    } else {
      e.mov(e.w1, WReg(i.src1.reg().getIdx()));
    }
    e.CallNativeSafe(e.backend()->reserved_store_32_helper);
    e.mov(i.dest, e.w0);
  }
};
struct RESERVED_STORE_I64
    : Sequence<RESERVED_STORE_I64,
               I<OPCODE_RESERVED_STORE, I8Op, I64Op, I64Op>> {
  static void Emit(A64Emitter& e, const EmitArgType& i) {
    if (UseNativeReservedOps(e, i.instr)) {
      if (i.src2.is_constant) {
        e.mov(e.x3, static_cast<uint64_t>(i.src2.constant()));
      } else {
        e.mov(e.x3, XReg(i.src2.reg().getIdx()));
      }
      EmitNativeStoreConditional(e, i.src1, e.x3, i.dest);
      return;
    }
    auto addr = ComputeMemoryAddress(e, i.src1);
    e.add(e.x2, e.GetMembaseReg(), addr);
    if (i.src2.is_constant) {
      e.mov(e.x3, static_cast<uint64_t>(i.src2.constant()));
    } else {
      e.mov(e.x3, XReg(i.src2.reg().getIdx()));
    }
    if (i.src1.is_constant) {
      e.mov(e.w1, static_cast<uint32_t>(i.src1.constant()));
    } else {
      e.mov(e.w1, WReg(i.src1.reg().getIdx()));
    }
    e.CallNativeSafe(e.backend()->reserved_store_64_helper);
    e.mov(i.dest, e.w0);
  }
};
EMITTER_OPCODE_TABLE(OPCODE_RESERVED_STORE, RESERVED_STORE_I32,
                     RESERVED_STORE_I64);

}  // namespace a64
}  // namespace backend
}  // namespace cpu
}  // namespace xe
