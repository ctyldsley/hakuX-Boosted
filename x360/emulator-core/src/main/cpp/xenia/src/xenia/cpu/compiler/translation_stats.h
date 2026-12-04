/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * hakuX-Boosted: counters behind log_translation_stats that code outside     *
 * compiler.cc adds to. Released under the BSD license.                       *
 ******************************************************************************
 */

#ifndef XENIA_CPU_COMPILER_TRANSLATION_STATS_H_
#define XENIA_CPU_COMPILER_TRANSLATION_STATS_H_

#include <atomic>
#include <string>
#include <cstdint>

namespace xe {
namespace cpu {
namespace compiler {

// Totals since launch, over every translator. All are counts of things in
// translated code or of translation work; none is a measurement of speed.
// Updated with relaxed atomics whether or not log_translation_stats is on
// (a handful of increments per translated function); printed only when it is.
struct TranslationStats {
  // pin_guest_registers.
  std::atomic<uint64_t> pin_functions_considered{0};
  std::atomic<uint64_t> pin_functions_with_loops{0};
  std::atomic<uint64_t> pin_functions_pinned{0};
  std::atomic<uint64_t> pin_gpr_slots{0};
  std::atomic<uint64_t> pin_fpr_slots{0};
  std::atomic<uint64_t> pin_vr_slots{0};
  // Context loads and stores of pinned slots, i.e. emitted as register moves.
  std::atomic<uint64_t> pin_loads{0};
  std::atomic<uint64_t> pin_stores{0};
  // Places in emitted code where the pinned registers are written back to
  // the context and (usually) read back after.
  std::atomic<uint64_t> pin_sync_sites{0};
  std::atomic<uint64_t> pin_resume_stubs{0};
  // Run time: a longjmp-style return into the middle of a function with
  // pinned registers went through its resume stub.
  std::atomic<uint64_t> pin_resume_entries{0};
  // hakuX-Boosted: run time: non-local returns that resumed on the landing
  // function's own host frame (a64_longjmp_resume_live_frame).
  std::atomic<uint64_t> longjmp_landing_frames{0};
  // hakuX-Boosted: ppc_jump_tables (static). Switches translated as
  // branches inside their function, and the cases they branch to.
  std::atomic<uint64_t> jump_tables{0};
  std::atomic<uint64_t> jump_table_cases{0};
  // hakuX-Boosted: a64_shared_guest_registers (static): context accesses
  // of a shared register that are not the whole register.
  std::atomic<uint64_t> shared_gpr_odd_accesses{0};
  // hakuX-Boosted: a64_fpcr_known_block_entry. Loads and writes of FPCR
  // emitted (static, with or without the setting); blocks that started in
  // a known mode (static); what the verify mode found (run time; a plain
  // counter the emitted code adds to).
  std::atomic<uint64_t> fpcr_sets_emitted{0};
  std::atomic<uint64_t> fpcr_known_entries{0};
  uint64_t fpcr_entry_mismatches = 0;
  // hakuX-Boosted: dead_context_stores_abi_guard (static). Functions whose
  // flags are kept at their returns because a caller reads them; call
  // sites whose flags are kept because the callee reads them at entry;
  // callees found to return a flag after they were translated without
  // (the guard came too late for them: use level 2 for the title); callers
  // reading a flag after a call through a pointer (which keeps every
  // function's flags from then on); functions that read a flag at entry.
  std::atomic<uint64_t> abi_guard_returns_kept{0};
  std::atomic<uint64_t> abi_guard_calls_kept{0};
  std::atomic<uint64_t> abi_guard_late{0};
  std::atomic<uint64_t> abi_guard_indirect{0};
  std::atomic<uint64_t> abi_guard_entry_readers{0};
  // hakuX-Boosted: run time: returns to a return site with no landing
  // frame confirmed (taken through the general path).
  std::atomic<uint64_t> longjmp_unconfirmed{0};
  // hakuX-Boosted: run time: a64_frame_chain_verify found the array and
  // the chain naming different frames.
  std::atomic<uint64_t> frame_chain_mismatches{0};
  // Run time: mismatches reported by a64_pin_verify.
  std::atomic<uint64_t> pin_verify_mismatches{0};
  // Which guest register each pinned integer slot was (r0..r31, 32 = ctr,
  // 33 = lr).
  std::atomic<uint64_t> pin_by_gpr[34];
  // Mismatches reported by the self-check modes of the settings added
  // after pinning (each logs a line starting "TranslatorVerify:").
  std::atomic<uint64_t> verify_mismatches{0};
  // eliminate_dead_context_stores: candidate stores looked at in functions
  // of more than one block, and how many were removed (or, under
  // dead_context_store_verify, replaced by the marker).
  std::atomic<uint64_t> dead_context_stores_seen{0};
  std::atomic<uint64_t> dead_context_stores_removed{0};
  // propagate_context_constants: context loads replaced by a constant
  // known from another block (or, in its verify mode, checked against it).
  std::atomic<uint64_t> context_constants_propagated{0};
  // a64_fuse_compare_branch: compares emitted as cmp + b.cond.
  std::atomic<uint64_t> compares_fused{0};
  // a64_short_forward_branches: functions emitted a second time because
  // they were too large for it.
  std::atomic<uint64_t> short_forward_retries{0};
  // Static, hosts with pages over 4 KiB only: memory accesses emitted with
  // the 0xE0000000 address fix-up, and without it by
  // a64_stack_access_no_fixup.
  std::atomic<uint64_t> address_fixups_emitted{0};
  std::atomic<uint64_t> address_fixups_skipped{0};
  // hakuX-Boosted: a64_guest_memory_order = 2. Guest accesses emitted as
  // LDAPR or STLR; left plain as stack-pointer relative or read-only; and
  // dmb barriers emitted for 128-bit accesses and dcbz.
  std::atomic<uint64_t> memory_order_acquire_release{0};
  std::atomic<uint64_t> memory_order_plain_stack{0};
  std::atomic<uint64_t> memory_order_plain_read_only{0};
  std::atomic<uint64_t> memory_order_barriers{0};
  // translate_ahead: functions queued for the helper thread; dropped
  // because the queue was full; found already translated when their turn
  // came; not attempted (no function known at the address yet); translated
  // by the helper; and times a waiting guest thread raised the helper's
  // priority. translated_on_demand counts every function translated on a
  // thread that needed it, with the setting on or off, to set beside them.
  std::atomic<uint64_t> ahead_queued{0};
  std::atomic<uint64_t> ahead_dropped{0};
  std::atomic<uint64_t> ahead_already_done{0};
  std::atomic<uint64_t> ahead_skipped{0};
  std::atomic<uint64_t> ahead_translated{0};
  std::atomic<uint64_t> ahead_boosts{0};
  std::atomic<uint64_t> translated_on_demand{0};
  // a64_linked_calls: call sites emitted with a literal.
  std::atomic<uint64_t> linked_call_sites{0};
  // ... and how many of those literals have been pointed at their callee
  // (the rest still go through the resolve thunk: callee not translated).
  std::atomic<uint64_t> linked_call_sites_resolved{0};
  // hakuX-Boosted: icbi_invalidates_code. icbi lines handled; lines that
  // covered translated code; translations retired; of those, ones whose old
  // entry could not be patched (out of a branch's reach).
  std::atomic<uint64_t> icbi_lines{0};
  std::atomic<uint64_t> icbi_lines_with_code{0};
  std::atomic<uint64_t> retired_functions{0};
  std::atomic<uint64_t> retired_unpatched{0};
  // pin_guest_registers_wide.
  std::atomic<uint64_t> pin_functions_pinned_no_loop{0};
  std::atomic<uint64_t> pin_flag_slots{0};
  // Static: the loads and stores emitted to keep pinned registers and the
  // context in step (at entry, round calls, at exits), to set against
  // pin_loads and pin_stores.
  std::atomic<uint64_t> pin_sync_loads{0};
  std::atomic<uint64_t> pin_sync_stores{0};
  // pin_guest_registers_coalesce (static): loads of a pinned register that
  // became no instruction at all, and values computed straight into one.
  // a64_fuse_compare_branch (static): compares that reused the flags of
  // the compare before them, and branches taken on the flags of a compare
  // whose result has other uses.
  std::atomic<uint64_t> compares_reused_flags{0};
  std::atomic<uint64_t> branches_on_flags{0};
  // register_allocation_elide_copies (static): copies that took their
  // operand's register (those of values living in a pin are counted with
  // the pin's loads).
  std::atomic<uint64_t> copies_elided{0};
  std::atomic<uint64_t> pin_coalesced_loads{0};
  std::atomic<uint64_t> pin_coalesced_defs{0};
  // Static: blocks translated in functions with and without pinned
  // registers.
  std::atomic<uint64_t> blocks_pinned{0};
  std::atomic<uint64_t> blocks_unpinned{0};
  // Run time, only counted in code translated with log_translation_stats
  // on: blocks executed in functions with and without pinned registers.
  // Plain memory the translated code increments without a lock.
  // a64_stack_access_verify, run time, plain memory as the two below:
  // stack-pointer-based addresses that were at or above 0xE0000000.
  uint64_t stack_fixup_verify_hits = 0;
  uint64_t blocks_run_pinned = 0;
  uint64_t blocks_run_unpinned = 0;

  // simplification_skip_unchanged_blocks.
  std::atomic<uint64_t> simplify_block_walks{0};
  std::atomic<uint64_t> simplify_block_skips{0};
  // simplification_skip_verify: a walk changed a block the skip would have
  // passed over. Any value but zero means the skip is not exact.
  std::atomic<uint64_t> simplify_skip_mismatches{0};
};

extern TranslationStats translation_stats;

// What the translator's self-check modes (a64_pin_verify,
// simplification_skip_verify and the like) have found since launch: the sum
// of their mismatch counters. Anything but zero is a wrong translation
// caught in the act.
uint64_t SelfCheckMismatches();

// The TranslationStats lines as text, now (log_translation_stats logs them
// every 2048 functions; a short run, a test run among them, ends before
// that).
std::string FormatTranslationStats();

}  // namespace compiler
}  // namespace cpu
}  // namespace xe

#endif  // XENIA_CPU_COMPILER_TRANSLATION_STATS_H_
