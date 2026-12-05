/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2021 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#include "xenia/cpu/ppc/ppc_hir_builder.h"

#include <stddef.h>
#include <algorithm>
#include <cstring>

#include "third_party/fmt/include/fmt/format.h"

#include "xenia/base/byte_order.h"
#include "xenia/base/cvar.h"
#include "xenia/base/logging.h"
#include "xenia/base/memory.h"
#include "xenia/base/profiling.h"
#include "xenia/base/string.h"
#include "xenia/cpu/compiler/translation_stats.h"
#include "xenia/cpu/cpu_flags.h"
#include "xenia/cpu/hir/label.h"
#include "xenia/cpu/ppc/ppc_context.h"
#include "xenia/cpu/ppc/ppc_decode_data.h"
#include "xenia/cpu/ppc/ppc_frontend.h"
#include "xenia/cpu/ppc/ppc_jump_table.h"
#include "xenia/cpu/ppc/ppc_opcode_info.h"
#include "xenia/cpu/processor.h"
#include "xenia/cpu/raw_module.h"
#include "xenia/cpu/xex_module.h"
DEFINE_bool(
    break_on_unimplemented_instructions, true,
    "Break to the host debugger (or crash if no debugger attached) if an "
    "unimplemented PowerPC instruction is encountered.",
    "CPU");

DEFINE_bool(
    inline_leaf_calls, true,
    "Expand calls to small leaf guest functions inline instead of emitting a "
    "real call. A leaf here is a run of straight-line instructions ending in "
    "blr with no branches, traps or calls of its own, so inlining cannot "
    "recurse and the function cannot longjmp through the skipped frame. Saves "
    "the call indirection, the guest prologue and its stackpoint push, and "
    "the return protocol - which together dwarf the two or three instructions "
    "some of these leaves actually contain.",
    "CPU");

DEFINE_uint32(
    inline_leaf_max_instructions, 16,
    "Largest leaf, in guest instructions, that inline_leaf_calls will expand. "
    "Raising it trades code cache size and translation time for fewer calls.",
    "CPU");

// hakuX-Boosted: see PPCHIRBuilder::TryInlineExternCall.
DEFINE_bool(
    inline_extern_calls, false,
    "A linking call (bl) to a kernel import stub is translated as the call to "
    "the host function itself, in the caller, instead of a guest call to the "
    "stub: no call-site lookup, no stub prologue with its stackpoint push, no "
    "return check. Only when the stub still holds exactly what the loader "
    "wrote there (sc 2; blr) and the function is marked as an import, so a "
    "title that patched its own import table before the caller was "
    "translated keeps its patch. Takes effect for functions translated after "
    "it is set.",
    "CPU");

// hakuX-Boosted: see PPCHIRBuilder::TryInlineLeafCall.
DEFINE_bool(
    inline_leaf_keeps_lr_writers_out, true,
    "A small function that writes the link register (mtlr) before its blr "
    "is not folded into its callers by inline_leaf_calls: its blr is a jump "
    "to wherever it put there, not a return to the call site, and inlining "
    "it dropped the jump. On by default because the old behaviour is a "
    "mistranslation; false gives it back, for comparison only.",
    "CPU");

// hakuX-Boosted (translator-lean): see NeedsContextBarrier.
DEFINE_bool(
    ppc_msr_no_barrier, true,
    "mfmsr, mtmsr and mtmsrd no longer make every guest register current in "
    "the context first. They read and write the machine state register's "
    "field there and call nothing, and no other code reads the registers at "
    "that point; but the barrier was a sync point for pinned registers and "
    "for the dead store pass, and every lock-free primitive of the system "
    "libraries brackets its lwarx/stwcx. loop with them, so those functions "
    "kept their registers in memory. sc keeps its barrier. Takes effect for "
    "functions translated after it is set.",
    "CPU");

namespace xe {
namespace cpu {
namespace ppc {

// TODO(benvanik): remove when enums redefined.
using namespace xe::cpu::hir;

using xe::cpu::hir::Label;
using xe::cpu::hir::TypeName;
using xe::cpu::hir::Value;

// hakuX-Boosted (translator-lean): ppc_msr_no_barrier. Whether an
// instruction of type kSync needs the context barrier in front of it: the
// branches (for which the barrier carries CONTEXT_BARRIER_FOR_BRANCH) and sc
// do; mfmsr, mtmsr and mtmsrd need none with the setting, being a load and a
// store of the msr field (ppc_emit_control.cc) and nothing else.
static bool NeedsContextBarrier(PPCOpcode opcode) {
  if (cvars::ppc_msr_no_barrier &&
      (opcode == PPCOpcode::mfmsr || opcode == PPCOpcode::mtmsr ||
       opcode == PPCOpcode::mtmsrd)) {
    return false;
  }
  return true;
}

// The number of times each opcode has been translated.
// Accumulated across the entire run.
uint32_t opcode_translation_counts[static_cast<int>(PPCOpcode::kInvalid)] = {0};

void DumpAllOpcodeCounts() {
  StringBuffer sb;
  sb.Append("Instruction translation counts:\n");
  for (size_t i = 0; i < xe::countof(opcode_translation_counts); ++i) {
    auto opcode = static_cast<PPCOpcode>(i);
    auto& opcode_info = GetOpcodeInfo(opcode);
    auto& disasm_info = GetOpcodeDisasmInfo(opcode);
    auto translation_count = opcode_translation_counts[i];
    if (translation_count) {
      sb.AppendFormat("{:8d} : {}\n", translation_count, disasm_info.name);
    }
  }
  fprintf(stdout, "%s", sb.to_string().c_str());
  fflush(stdout);
}

PPCHIRBuilder::PPCHIRBuilder(PPCFrontend* frontend)
    : HIRBuilder(), frontend_(frontend), comment_buffer_(4096) {}

PPCHIRBuilder::~PPCHIRBuilder() = default;

PPCBuiltins* PPCHIRBuilder::builtins() const { return frontend_->builtins(); }

void PPCHIRBuilder::Reset() {
  function_ = nullptr;
  start_address_ = 0;
  instr_count_ = 0;
  instr_offset_list_ = NULL;
  label_list_ = NULL;
  with_debug_info_ = false;
  skip_from_ = 0;
  skip_until_ = 0;
  skipped_ranges_.clear();
  HIRBuilder::Reset();
}

bool PPCHIRBuilder::Emit(GuestFunction* function, uint32_t flags) {
  SCOPE_profile_cpu_f("cpu");

  Memory* memory = frontend_->memory();

  function_ = function;
  start_address_ = function_->address();
  set_guest_function_address(function_->address());  // hakuX-Boosted
  // chrispy: i've seen this one happen, not sure why but i think from trying to
  // precompile twice i've also seen ones with a start and end address that are
  // the same...
  assert_true(function_->address() <= function_->end_address());
  instr_count_ = (function_->end_address() - function_->address()) / 4 + 1;

  with_debug_info_ = (flags & EMIT_DEBUG_COMMENTS) == EMIT_DEBUG_COMMENTS;
  if (with_debug_info_) {
    CommentFormat("{} fn {:08X}-{:08X} {}", function_->module()->name().c_str(),
                  function_->address(), function_->end_address(),
                  function_->name().c_str());
  }

  // Allocate offset list.
  // This is used to quickly map labels to instructions.
  // The list is built as the instructions are traversed, with the values
  // being the previous HIR Instr before the given instruction. An
  // instruction may have a label assigned to it if it hasn't been hit
  // yet.
  size_t list_size = instr_count_ * sizeof(void*);
  instr_offset_list_ = (Instr**)arena_->Alloc(list_size, alignof(void*));
  label_list_ = (Label**)arena_->Alloc(list_size, alignof(void*));
  std::memset(instr_offset_list_, 0, list_size);
  std::memset(label_list_, 0, list_size);

  // Always mark entry with label.
  label_list_[0] = NewLabel();
  skip_from_ = 0;
  skip_until_ = 0;
  skipped_ranges_.clear();

  uint32_t start_address = function_->address();
  uint32_t end_address = function_->end_address();
  for (uint32_t address = start_address, offset = 0; address <= end_address;
       address += 4, offset++) {
    trace_info_.dest_count = 0;
    uint32_t code =
        xe::load_and_swap<uint32_t>(memory->TranslateVirtual(address));
    // hakuX-Boosted: ppc_jump_tables. A switch's table right after its bctr
    // (see EmitJumpTable): data, and nothing branches into it.
    if (address >= skip_from_ && address < skip_until_) {
      continue;
    }

    auto opcode = LookupOpcode(code);
    auto& opcode_info = GetOpcodeInfo(opcode);

    // Mark label, if we were assigned one earlier on in the walk.
    // We may still get a label, but it'll be inserted by LookupLabel
    // as needed.
    Label* label = label_list_[offset];
    if (label) {
      MarkLabel(label);
    }

    Instr* first_instr = 0;
    if (with_debug_info_) {
      if (label) {
        AnnotateLabel(address, label);
      }
      comment_buffer_.Reset();
      comment_buffer_.AppendHexUInt32(address);
      comment_buffer_.Append(' ');
      comment_buffer_.AppendHexUInt32(code);
      comment_buffer_.Append(' ');
      DisasmPPC(address, code, &comment_buffer_);
      Comment(comment_buffer_);
      first_instr = last_instr();
    }

    // Mark source offset for debugging.
    // We could omit this if we never wanted to debug.
    SourceOffset(address);
    if (!first_instr) {
      first_instr = last_instr();
    }

    // Stash instruction offset. It's either the SOURCE_OFFSET or the COMMENT.
    instr_offset_list_[offset] = first_instr;

    if (opcode == PPCOpcode::kInvalid) {
      XELOGE("Invalid instruction {:08X} {:08X}", address, code);
      Comment("INVALID!");
      // TraceInvalidInstruction(i);
      continue;
    }
    ++opcode_translation_counts[static_cast<int>(opcode)];

    // Synchronize the PPC context as required.
    // This will ensure all registers are saved to the PPC context before this
    // instruction executes.
    if (opcode_info.type == PPCOpcodeType::kSync &&
        NeedsContextBarrier(opcode)) {
      // hakuX-Boosted: say which barriers are only there for a branch (see
      // ContextBarrierFlags). sc is in the branch group and is not one.
      const bool for_branch = opcode == PPCOpcode::bx ||
                              opcode == PPCOpcode::bcx ||
                              opcode == PPCOpcode::bclrx ||
                              opcode == PPCOpcode::bcctrx;
      ContextBarrier(for_branch ? CONTEXT_BARRIER_FOR_BRANCH : 0);
    }

    MaybeBreakOnInstruction(address);

    InstrData i;
    i.address = address;
    i.code = code;
    i.opcode = opcode;
    i.opcode_info = &opcode_info;
    if (!opcode_info.emit || opcode_info.emit(*this, i)) {
      auto& disasm_info = GetOpcodeDisasmInfo(opcode);
      XELOGE(
          "Unimplemented instr {:08X} {:08X} {} - report the game to Xenia "
          "developers; to skip, disable break_on_unimplemented_instructions",
          address, code, disasm_info.name);
      Comment("UNIMPLEMENTED!");
      if (cvars::break_on_unimplemented_instructions) {
        DebugBreak();
      }
    }
  }

  if (false) {
    DumpAllOpcodeCounts();
  }

  return Finalize();
}

bool PPCHIRBuilder::TryInlineLeafCall(uint32_t target_address,
                                      uint64_t cia) {
  if (!cvars::inline_leaf_calls || !cvars::inline_leaf_max_instructions) {
    return false;
  }
  // Never fold a function into itself, and never inline something that is
  // really an import thunk or a builtin - those exist precisely to be called.
  if (target_address == start_address_) {
    return false;
  }
  if (Function* target = LookupFunction(target_address)) {
    if (target->behavior() == Function::Behavior::kExtern ||
        target->behavior() == Function::Behavior::kBuiltin ||
        target->IsSaverest()) {
      return false;
    }
  }

  Memory* memory = frontend_->memory();
  // A plain `blr`. Recognised by encoding before decoding, so the scan below
  // can reject the whole branch/trap/syscall group without special cases.
  constexpr uint32_t kBlr = 0x4E800020;

  // Scan first, emit second: a rejection partway through emission could not be
  // undone.
  uint32_t body_count = 0;
  {
    uint32_t address = target_address;
    for (;; address += 4) {
      if (body_count > cvars::inline_leaf_max_instructions) {
        return false;
      }
      uint8_t* ptr = memory->TranslateVirtual(address);
      if (!ptr) {
        return false;
      }
      uint32_t code = xe::load_and_swap<uint32_t>(ptr);
      if (code == kBlr) {
        break;  // terminal return, and the end of the body
      }
      // hakuX-Boosted: a body that writes the link register (mtlr) does not
      // end in a plain return: its blr goes wherever it put there (a
      // longjmp is the textbook case, a computed tail jump another).
      // Inlined, that jump became a fall-through into the caller. Found by
      // the first longjmp test (seq_longjmp.s), whose nine-instruction
      // longjmp was inlined and never jumped.
      if (cvars::inline_leaf_keeps_lr_writers_out &&
          (code & 0xFC1FFFFF) == 0x7C0803A6) {
        return false;
      }
      auto opcode = LookupOpcode(code);
      if (opcode == PPCOpcode::kInvalid) {
        return false;
      }
      const auto& opcode_info = GetOpcodeInfo(opcode);
      if (!opcode_info.emit) {
        return false;
      }
      // Group B is branches, traps and sc. Rejecting it wholesale is what
      // makes this safe: no labels are needed (this builder's label and
      // offset tables are sized for the enclosing function only), no call can
      // recurse, and no control leaves the run except through the blr above.
      if (opcode_info.group == PPCOpcodeGroup::kB) {
        return false;
      }
      ++body_count;
    }
  }
  if (!body_count) {
    return false;  // a bare `blr`; the call is already about to be elided
  }

  // The architectural effect of the bl itself. The inlined body may read LR,
  // and the caller certainly may after we return.
  Value* return_address = LoadConstantUint64(cia + 4);
  StoreLR(return_address);

  if (with_debug_info_) {
    CommentFormat("inlined leaf {:08X} ({} instrs)", target_address,
                  body_count);
  }

  // Emit the body. Deliberately no SourceOffset: the source map is keyed to
  // the enclosing function's range, so a fault inside the inlined run is
  // better attributed to this call site than to an address the map does not
  // own.
  uint32_t address = target_address;
  for (uint32_t n = 0; n < body_count; ++n, address += 4) {
    trace_info_.dest_count = 0;
    uint32_t code = xe::load_and_swap<uint32_t>(memory->TranslateVirtual(address));
    auto opcode = LookupOpcode(code);
    const auto& opcode_info = GetOpcodeInfo(opcode);
    if (opcode_info.type == PPCOpcodeType::kSync &&
        NeedsContextBarrier(opcode)) {  // hakuX-Boosted (translator-lean)
      ContextBarrier();
    }
    InstrData i;
    i.address = address;
    i.code = code;
    i.opcode = opcode;
    i.opcode_info = &opcode_info;
    if (opcode_info.emit(*this, i)) {
      // Unimplemented instruction. The normal path logs and carries on, so do
      // the same rather than leaving a half-emitted body behind.
      XELOGE("Unimplemented instr {:08X} {:08X} while inlining leaf {:08X}",
             address, code, target_address);
    }
  }
  return true;
}

bool PPCHIRBuilder::TryInlineExternCall(uint32_t target_address,
                                        uint64_t cia) {
  if (!cvars::inline_extern_calls) {
    return false;
  }
  if (target_address == start_address_) {
    return false;
  }
  Function* target = LookupFunction(target_address);
  if (!target || target->behavior() != Function::Behavior::kExtern ||
      target->address() != target_address) {
    return false;
  }
  // The stub must still be what XexModule::SetupLibraryImports wrote:
  //     sc 2
  //     blr
  // If the title has overwritten it, what is there now is what must run.
  Memory* memory = frontend_->memory();
  uint8_t* ptr = memory->TranslateVirtual(target_address);
  if (!ptr) {
    return false;
  }
  constexpr uint32_t kSc2 = 0x44000042;
  constexpr uint32_t kBlr = 0x4E800020;
  if (xe::load_and_swap<uint32_t>(ptr) != kSc2 ||
      xe::load_and_swap<uint32_t>(ptr + 4) != kBlr) {
    return false;
  }

  // What the bl does architecturally; the host function may read LR.
  StoreLR(LoadConstantUint64(cia + 4));
  if (with_debug_info_) {
    CommentFormat("inlined import stub {:08X}", target_address);
  }
  // What the stub's `sc 2` would have emitted, with the stub as the function.
  // The stub's `blr` returns to cia + 4, which is where this falls through
  // to. The return site is deliberately not recorded with SetReturnAddress:
  // no guest frame is entered, so there is none to resynchronise to.
  CallExtern(target);
  return true;
}

void PPCHIRBuilder::MaybeBreakOnInstruction(uint32_t address) {
  if (address != cvars::break_on_instruction) {
    return;
  }

  Comment("--break-on-instruction target");

  if (cvars::break_condition_gpr < 0) {
    DebugBreak();
    return;
  }

  auto left = LoadGPR(cvars::break_condition_gpr);
  auto right = LoadConstantUint64(cvars::break_condition_value);
  if (cvars::break_condition_truncate) {
    left = Truncate(left, INT32_TYPE);
    right = Truncate(right, INT32_TYPE);
  }

  auto op = cvars::break_condition_op.c_str();
  // TODO(rick): table?
  if (xe_strcasecmp(op, "eq") == 0) {
    TrapTrue(CompareEQ(left, right));
  } else if (xe_strcasecmp(op, "ne") == 0) {
    TrapTrue(CompareNE(left, right));
  } else if (xe_strcasecmp(op, "slt") == 0) {
    TrapTrue(CompareSLT(left, right));
  } else if (xe_strcasecmp(op, "sle") == 0) {
    TrapTrue(CompareSLE(left, right));
  } else if (xe_strcasecmp(op, "sgt") == 0) {
    TrapTrue(CompareSGT(left, right));
  } else if (xe_strcasecmp(op, "sge") == 0) {
    TrapTrue(CompareSGE(left, right));
  } else if (xe_strcasecmp(op, "ult") == 0) {
    TrapTrue(CompareULT(left, right));
  } else if (xe_strcasecmp(op, "ule") == 0) {
    TrapTrue(CompareULE(left, right));
  } else if (xe_strcasecmp(op, "ugt") == 0) {
    TrapTrue(CompareUGT(left, right));
  } else if (xe_strcasecmp(op, "uge") == 0) {
    TrapTrue(CompareUGE(left, right));
  } else {
    assert_always();
  }
}

void PPCHIRBuilder::AnnotateLabel(uint32_t address, Label* label) {
  // chrispy: label->name is unused, it would be nice to be able to remove the
  // field and this code
  char name_buffer[13];
  auto format_result = fmt::format_to_n(name_buffer, 12, "loc_{:08X}", address);
  name_buffer[format_result.size] = '\0';
  label->name = (char*)arena_->Alloc(sizeof(name_buffer), 1);
  memcpy(label->name, name_buffer, sizeof(name_buffer));
}

Function* PPCHIRBuilder::LookupFunction(uint32_t address) {
  return frontend_->processor()->LookupFunction(address);
}

Label* PPCHIRBuilder::LookupLabel(uint32_t address) {
  if (address < start_address_) {
    return nullptr;
  }
  size_t offset = (address - start_address_) / 4;
  if (offset >= instr_count_) {
    return nullptr;
  }
  // hakuX-Boosted: not into a switch's table, which is not translated.
  if (InSkippedRange(address)) {
    return nullptr;
  }
  Label* label = label_list_[offset];
  if (label) {
    return label;
  }
  // No label. If we haven't yet hit the instruction in the walk
  // then create a label. Otherwise, we must go back and insert
  // the label.
  label = NewLabel();
  label_list_[offset] = label;
  Instr* instr = instr_offset_list_[offset];
  if (instr) {
    if (instr->prev) {
      // Insert label, breaking up existing instructions.
      InsertLabel(label, instr->prev);
    } else {
      // Instruction is at the head of a block, so just add the label.
      MarkLabel(label, instr->block);
    }

    // Annotate the label, as we won't do it later.
    if (with_debug_info_) {
      AnnotateLabel(address, label);
    }
  }
  return label;
}

// hakuX-Boosted: ppc_jump_tables. See ppc_jump_table.cc for why.
bool PPCHIRBuilder::EmitJumpTable(uint32_t bctr_address) {
  const uint32_t start = uint32_t(start_address_);
  const uint32_t end = function_->end_address();
  if (bctr_address < start || bctr_address > end) {
    return false;  // not this function's own code (an inlined callee's)
  }
  JumpTable table;
  if (!DecodeJumpTable(frontend_->memory(), bctr_address, start,
                       bctr_address + kJumpTableReach, &table)) {
    return false;
  }
  // The table, when it follows the bctr, is not translated: unless a
  // branch already made earlier in the function goes into it (then it is
  // not only data, whatever it looked like).
  const uint32_t skip_to = JumpTableSkipTo(bctr_address, table);
  if (skip_to && cvars::ppc_jump_tables_extend_functions) {
    bool labelled = false;
    for (uint32_t a = bctr_address + 4; a < skip_to && a <= end; a += 4) {
      if (label_list_[(a - start) / 4]) {
        labelled = true;
        break;
      }
    }
    if (!labelled) {
      skip_from_ = bctr_address + 4;
      skip_until_ = skip_to;
      skipped_ranges_.emplace_back(skip_from_, skip_until_);
    }
  }
  std::vector<uint32_t> targets = table.targets;
  std::sort(targets.begin(), targets.end());
  targets.erase(std::unique(targets.begin(), targets.end()), targets.end());
  std::vector<std::pair<uint32_t, Label*>> cases;
  for (uint32_t target : targets) {
    if (target > end) {
      continue;  // outside the function: the indirect jump goes there
    }
    if (Label* label = LookupLabel(target)) {
      cases.emplace_back(target, label);
    }
  }
  if (cases.empty()) {
    return false;
  }
  Label* miss = NewLabel();
  EmitJumpTableSearch(cases, 0, cases.size(), miss);
  MarkLabel(miss);
  compiler::translation_stats.jump_tables.fetch_add(
      1, std::memory_order_relaxed);
  compiler::translation_stats.jump_table_cases.fetch_add(
      cases.size(), std::memory_order_relaxed);
  return true;
}

// Compares CTR with the cases' addresses: a binary search down to runs of
// four, compared one by one. A value that is none of them reaches |miss|.
// CTR is read again in every block (no value outlives its block).
void PPCHIRBuilder::EmitJumpTableSearch(
    const std::vector<std::pair<uint32_t, Label*>>& cases, size_t lo,
    size_t hi, Label* miss) {
  if (hi - lo <= 4) {
    for (size_t k = lo; k < hi; ++k) {
      Value* ctr = Truncate(LoadCTR(), INT32_TYPE);
      BranchTrue(CompareEQ(ctr, LoadConstantUint32(cases[k].first)),
                 cases[k].second);
    }
    return;  // falls through to |miss|, marked by the caller
  }
  const size_t mid = lo + (hi - lo) / 2;
  Label* upper = NewLabel();
  Value* ctr = Truncate(LoadCTR(), INT32_TYPE);
  BranchTrue(CompareUGE(ctr, LoadConstantUint32(cases[mid].first)), upper);
  EmitJumpTableSearch(cases, lo, mid, miss);
  Branch(miss);
  MarkLabel(upper);
  EmitJumpTableSearch(cases, mid, hi, miss);
}

bool PPCHIRBuilder::InSkippedRange(uint32_t address) const {
  for (const auto& range : skipped_ranges_) {
    if (address >= range.first && address < range.second) {
      return true;
    }
  }
  return false;
}

// Value* PPCHIRBuilder::LoadXER() {
//}
//
// void PPCHIRBuilder::StoreXER(Value* value) {
//}

Value* PPCHIRBuilder::LoadLR() {
  return LoadContext(offsetof(PPCContext, lr), INT64_TYPE);
}

void PPCHIRBuilder::StoreLR(Value* value) {
  assert_true(value->type == INT64_TYPE);
  StoreContext(offsetof(PPCContext, lr), value);

  if (trace_info_.dest_count >= kMaxTraceDests) {
    return;  // trace slots are per-instruction; extra stores are untraced
  }
  auto& trace_reg = trace_info_.dests[trace_info_.dest_count++];
  trace_reg.reg = 64;
  trace_reg.value = value;
}

Value* PPCHIRBuilder::LoadCTR() {
  return LoadContext(offsetof(PPCContext, ctr), INT64_TYPE);
}

void PPCHIRBuilder::StoreCTR(Value* value) {
  assert_true(value->type == INT64_TYPE);
  StoreContext(offsetof(PPCContext, ctr), value);

  if (trace_info_.dest_count >= kMaxTraceDests) {
    return;  // trace slots are per-instruction; extra stores are untraced
  }
  auto& trace_reg = trace_info_.dests[trace_info_.dest_count++];
  trace_reg.reg = 65;
  trace_reg.value = value;
}

Value* PPCHIRBuilder::LoadCR() {
  // All bits. This is expensive, but seems to be less used than the
  // field-specific LoadCR.
  Value* v = LoadCR(0);
  for (int i = 1; i <= 7; ++i) {
    v = Or(v, LoadCR(i));
  }
  return v;
}

Value* PPCHIRBuilder::LoadCR(uint32_t n) {
  // Construct the entire word of just the bits we care about.
  // This makes it easier for the optimizer to exclude things, though
  // we could be even more clever and watch sequences.
  Value* v = Shl(ZeroExtend(LoadContext(offsetof(PPCContext, cr0) + (4 * n) + 0,
                                        INT8_TYPE),
                            INT64_TYPE),
                 4 * (7 - n) + 3);
  v = Or(v, Shl(ZeroExtend(LoadContext(offsetof(PPCContext, cr0) + (4 * n) + 1,
                                       INT8_TYPE),
                           INT64_TYPE),
                4 * (7 - n) + 2));
  v = Or(v, Shl(ZeroExtend(LoadContext(offsetof(PPCContext, cr0) + (4 * n) + 2,
                                       INT8_TYPE),
                           INT64_TYPE),
                4 * (7 - n) + 1));
  v = Or(v, Shl(ZeroExtend(LoadContext(offsetof(PPCContext, cr0) + (4 * n) + 3,
                                       INT8_TYPE),
                           INT64_TYPE),
                4 * (7 - n) + 0));
  return v;
}

Value* PPCHIRBuilder::LoadCRField(uint32_t n, uint32_t bit) {
  return LoadContext(offsetof(PPCContext, cr0) + (4 * n) + bit, INT8_TYPE);
}

void PPCHIRBuilder::StoreCR(Value* value) {
  // All bits. This is expensive, but seems to be less used than the
  // field-specific StoreCR.
  for (int i = 0; i <= 7; ++i) {
    StoreCR(i, value);
  }
}

void PPCHIRBuilder::StoreCR(uint32_t n, Value* value) {
  // Pull out the bits we are interested in.
  // Optimization passes will kill any unneeded stores (mostly).
  StoreContext(offsetof(PPCContext, cr0) + (4 * n) + 0,
               And(Truncate(Shr(value, 4 * (7 - n) + 3), INT8_TYPE),
                   LoadConstantUint8(1)));
  StoreContext(offsetof(PPCContext, cr0) + (4 * n) + 1,
               And(Truncate(Shr(value, 4 * (7 - n) + 2), INT8_TYPE),
                   LoadConstantUint8(1)));
  StoreContext(offsetof(PPCContext, cr0) + (4 * n) + 2,
               And(Truncate(Shr(value, 4 * (7 - n) + 1), INT8_TYPE),
                   LoadConstantUint8(1)));
  StoreContext(offsetof(PPCContext, cr0) + (4 * n) + 3,
               And(Truncate(Shr(value, 4 * (7 - n) + 0), INT8_TYPE),
                   LoadConstantUint8(1)));
}

void PPCHIRBuilder::StoreCRField(uint32_t n, uint32_t bit, Value* value) {
  StoreContext(offsetof(PPCContext, cr0) + (4 * n) + bit, value);

  // TODO(benvanik): trace CR.
}

void PPCHIRBuilder::UpdateCR(uint32_t n, Value* lhs, bool is_signed) {
  UpdateCR(n, Truncate(lhs, INT32_TYPE), LoadZeroInt32(), is_signed);
}

void PPCHIRBuilder::UpdateCR(uint32_t n, Value* lhs, Value* rhs,
                             bool is_signed) {
  if (is_signed) {
    Value* lt = CompareSLT(lhs, rhs);
    StoreContext(offsetof(PPCContext, cr0) + (4 * n) + 0, lt);
    Value* gt = CompareSGT(lhs, rhs);
    StoreContext(offsetof(PPCContext, cr0) + (4 * n) + 1, gt);
  } else {
    Value* lt = CompareULT(lhs, rhs);
    StoreContext(offsetof(PPCContext, cr0) + (4 * n) + 0, lt);
    Value* gt = CompareUGT(lhs, rhs);
    StoreContext(offsetof(PPCContext, cr0) + (4 * n) + 1, gt);
  }
  Value* eq = CompareEQ(lhs, rhs);
  StoreContext(offsetof(PPCContext, cr0) + (4 * n) + 2, eq);

  // Value* so = AllocValue(UINT8_TYPE);
  // StoreContext(offsetof(PPCContext, cr) + (4 * n) + 3, so);

  // TOOD(benvanik): trace CR.
}

void PPCHIRBuilder::UpdateCR6(Value* src_value) {
  // Testing for all 1's and all 0's.
  // if (Rc) CR6 = all_equal | 0 | none_equal | 0
  // TODO(benvanik): efficient instruction?

  // chrispy: nothing seems to write cr6_1, figure out if no documented
  // instructions write anything other than 0 to it and remove these stores if
  // so
  StoreContext(offsetof(PPCContext, cr6.cr6_1), LoadZeroInt8());
  StoreContext(offsetof(PPCContext, cr6.cr6_3), LoadZeroInt8());
  StoreContext(offsetof(PPCContext, cr6.cr6_all_equal),
               IsFalse(Not(src_value)));
  StoreContext(offsetof(PPCContext, cr6.cr6_none_equal), IsFalse(src_value));

  // TOOD(benvanik): trace CR.
}

Value* PPCHIRBuilder::LoadFPSCR() {
  return LoadContext(offsetof(PPCContext, fpscr), INT32_TYPE);
}

void PPCHIRBuilder::StoreFPSCR(Value* value) {
  assert_true(value->type == INT32_TYPE);
  StoreContext(offsetof(PPCContext, fpscr), value);

  if (trace_info_.dest_count >= kMaxTraceDests) {
    return;  // trace slots are per-instruction; extra stores are untraced
  }
  auto& trace_reg = trace_info_.dests[trace_info_.dest_count++];
  trace_reg.reg = 67;
  trace_reg.value = value;
}

void PPCHIRBuilder::UpdateFPSCR(Value* result, bool update_cr1) {
  // TODO(benvanik): detect overflow and nan cases.
  // fx and vx are the most important.
  /*
    chrispy: i stubbed this out at one point because all it does is waste
     memory and CPU time, however, this introduced issues with raiden
    (substitute w/ titleid later) which probably means they stash stuff in the
    fpscr?

  */

  Value* fx = LoadConstantInt8(0);
  Value* fex = LoadConstantInt8(0);
  Value* vx = LoadConstantInt8(0);
  Value* ox = LoadConstantInt8(0);

  if (update_cr1) {
    // Store into the CR1 field.
    // We do this instead of just calling CopyFPSCRToCR1 so that we don't
    // have to read back the bits and do shifting work.
    StoreContext(offsetof(PPCContext, cr1.cr1_fx), fx);
    StoreContext(offsetof(PPCContext, cr1.cr1_fex), fex);
    StoreContext(offsetof(PPCContext, cr1.cr1_vx), vx);
    StoreContext(offsetof(PPCContext, cr1.cr1_ox), ox);
  }

  // Generate our new bits.
  Value* new_bits = Shl(ZeroExtend(fx, INT32_TYPE), 31);
  new_bits = Or(new_bits, Shl(ZeroExtend(fex, INT32_TYPE), 30));
  new_bits = Or(new_bits, Shl(ZeroExtend(vx, INT32_TYPE), 29));
  new_bits = Or(new_bits, Shl(ZeroExtend(ox, INT32_TYPE), 28));

  // Mix into fpscr while preserving sticky bits (FX and OX).
  Value* bits = LoadFPSCR();
  bits = Or(And(bits, LoadConstantUint32(0x9FFFFFFF)), new_bits);
  StoreFPSCR(bits);
}

void PPCHIRBuilder::CopyFPSCRToCR1() {
  // Pull out of FPSCR.
  Value* fpscr = LoadFPSCR();
  StoreContext(offsetof(PPCContext, cr1.cr1_fx),
               And(Truncate(Shr(fpscr, 31), INT8_TYPE), LoadConstantInt8(1)));
  StoreContext(offsetof(PPCContext, cr1.cr1_fex),
               And(Truncate(Shr(fpscr, 30), INT8_TYPE), LoadConstantInt8(1)));
  StoreContext(offsetof(PPCContext, cr1.cr1_vx),
               And(Truncate(Shr(fpscr, 29), INT8_TYPE), LoadConstantInt8(1)));
  StoreContext(offsetof(PPCContext, cr1.cr1_ox),
               And(Truncate(Shr(fpscr, 28), INT8_TYPE), LoadConstantInt8(1)));
}

// hakuX-Boosted: SO and OV as well as CA (upstream moved the carry only, so
// mfxer never showed an overflow and mtxer could not set or clear one). The
// OE forms in ppc_emit_alu.cc write the two bits.
Value* PPCHIRBuilder::LoadXER() {
  Value* v = Shl(ZeroExtend(LoadCA(), INT64_TYPE), 29);
  v = Or(v, Shl(ZeroExtend(LoadContext(offsetof(PPCContext, xer_ov), INT8_TYPE),
                           INT64_TYPE),
                30));
  v = Or(v, Shl(ZeroExtend(LoadContext(offsetof(PPCContext, xer_so), INT8_TYPE),
                           INT64_TYPE),
                31));
  return v;
}

void PPCHIRBuilder::StoreXER(Value* value) {
  StoreCA(Truncate(And(Shr(value, 29), LoadConstantInt64(1)), INT8_TYPE));
  StoreContext(offsetof(PPCContext, xer_ov),
               Truncate(And(Shr(value, 30), LoadConstantInt64(1)), INT8_TYPE));
  StoreContext(offsetof(PPCContext, xer_so),
               Truncate(And(Shr(value, 31), LoadConstantInt64(1)), INT8_TYPE));
}
Value* PPCHIRBuilder::LoadCA() {
  return LoadContext(offsetof(PPCContext, xer_ca), INT8_TYPE);
}

void PPCHIRBuilder::StoreCA(Value* value) {
  assert_true(value->type == INT8_TYPE);
  StoreContext(offsetof(PPCContext, xer_ca), value);

  if (trace_info_.dest_count >= kMaxTraceDests) {
    return;  // trace slots are per-instruction; extra stores are untraced
  }
  auto& trace_reg = trace_info_.dests[trace_info_.dest_count++];
  trace_reg.reg = 66;
  trace_reg.value = value;
}

Value* PPCHIRBuilder::LoadSAT() {
  return LoadContext(offsetof(PPCContext, vscr_sat), INT8_TYPE);
}

void PPCHIRBuilder::StoreSAT(Value* value) {
  value = Truncate(value, INT8_TYPE);
  StoreContext(offsetof(PPCContext, vscr_sat), value);

  if (trace_info_.dest_count >= kMaxTraceDests) {
    return;  // trace slots are per-instruction; extra stores are untraced
  }
  auto& trace_reg = trace_info_.dests[trace_info_.dest_count++];
  trace_reg.reg = 44;
  trace_reg.value = value;
}

Value* PPCHIRBuilder::LoadGPR(uint32_t reg) {
  return LoadContext(offsetof(PPCContext, r) + reg * 8, INT64_TYPE);
}

void PPCHIRBuilder::StoreGPR(uint32_t reg, Value* value) {
  assert_true(value->type == INT64_TYPE);
  StoreContext(offsetof(PPCContext, r) + reg * 8, value);

  if (trace_info_.dest_count >= kMaxTraceDests) {
    return;  // trace slots are per-instruction; extra stores are untraced
  }
  auto& trace_reg = trace_info_.dests[trace_info_.dest_count++];
  trace_reg.reg = reg;
  trace_reg.value = value;
}

Value* PPCHIRBuilder::LoadFPR(uint32_t reg) {
  return LoadContext(offsetof(PPCContext, f) + reg * 8, FLOAT64_TYPE);
}

void PPCHIRBuilder::StoreFPR(uint32_t reg, Value* value) {
  assert_true(value->type == FLOAT64_TYPE);
  StoreContext(offsetof(PPCContext, f) + reg * 8, value);

  if (trace_info_.dest_count >= kMaxTraceDests) {
    return;  // trace slots are per-instruction; extra stores are untraced
  }
  auto& trace_reg = trace_info_.dests[trace_info_.dest_count++];
  trace_reg.reg = reg + 32;
  trace_reg.value = value;
}

Value* PPCHIRBuilder::LoadVR(uint32_t reg) {
  return LoadContext(offsetof(PPCContext, v) + reg * 16, VEC128_TYPE);
}

void PPCHIRBuilder::StoreVR(uint32_t reg, Value* value) {
  assert_true(value->type == VEC128_TYPE);
  StoreContext(offsetof(PPCContext, v) + reg * 16, value);

  if (trace_info_.dest_count >= kMaxTraceDests) {
    return;  // trace slots are per-instruction; extra stores are untraced
  }
  auto& trace_reg = trace_info_.dests[trace_info_.dest_count++];
  trace_reg.reg = 128 + reg;
  trace_reg.value = value;
}

void PPCHIRBuilder::SetReturnAddress(Value* value) {
  /*
     Record the address as being a possible target of a return. This is
     needed for longjmp emulation. See x64_emitter.cc's ResolveFunction
  */
  Module* mod = this->function_->module();
  if (value && value->IsConstant()) {
    if (mod) {
      XexModule* xexmod = dynamic_cast<XexModule*>(mod);
      if (xexmod) {
        auto flags = xexmod->GetInstructionAddressFlags(value->AsUint32());
        if (flags) {
          InfoCacheFlags bits{};
          bits.is_return_site = true;
          AtomicSetInfoCacheFlags(flags, bits);
        }
      } else if (auto* rawmod = dynamic_cast<RawModule*>(mod)) {
        // hakuX-Boosted: see RawModule::MarkReturnSite.
        rawmod->MarkReturnSite(value->AsUint32());
      }
    }
  }

  HIRBuilder::SetReturnAddress(value);
}
}  // namespace ppc
}  // namespace cpu
}  // namespace xe
