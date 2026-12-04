/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2013 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_CPU_PPC_PPC_HIR_BUILDER_H_
#define XENIA_CPU_PPC_PPC_HIR_BUILDER_H_

#include <utility>
#include <vector>

#include "xenia/base/string_buffer.h"
#include "xenia/cpu/function.h"
#include "xenia/cpu/hir/hir_builder.h"

namespace xe {
namespace cpu {
namespace ppc {

struct PPCBuiltins;
class PPCFrontend;

class PPCHIRBuilder : public hir::HIRBuilder {
  using Instr = xe::cpu::hir::Instr;
  using Label = xe::cpu::hir::Label;
  using Value = xe::cpu::hir::Value;

 public:
  explicit PPCHIRBuilder(PPCFrontend* frontend);
  ~PPCHIRBuilder() override;

  PPCBuiltins* builtins() const;

  void Reset() override;

  enum EmitFlags {
    // Emit comment nodes.
    EMIT_DEBUG_COMMENTS = 1 << 0,
  };
  bool Emit(GuestFunction* function, uint32_t flags);

  GuestFunction* function() const { return function_; }
  Function* LookupFunction(uint32_t address);

  // Expands a call to a small leaf function inline. Returns false (having
  // emitted nothing) when the target does not qualify, in which case the
  // caller emits a normal call.
  bool TryInlineLeafCall(uint32_t target_address, uint64_t cia);
  // hakuX-Boosted: a `bl` to a kernel import stub as the host call itself
  // (inline_extern_calls). Returns false, emitting nothing, when the target
  // is not such a stub.
  bool TryInlineExternCall(uint32_t target_address, uint64_t cia);
  Label* LookupLabel(uint32_t address);
  // hakuX-Boosted: ppc_jump_tables. For the bctr at |bctr_address|, when it
  // is a switch's dispatch, branches to each case inside this function whose
  // address CTR holds, and leaves the builder in a block reached by any
  // other value, where the caller emits the indirect jump. False, having
  // emitted nothing, when it is not a switch or no case is in this function.
  bool EmitJumpTable(uint32_t bctr_address);

  Value* LoadLR();
  void StoreLR(Value* value);
  Value* LoadCTR();
  void StoreCTR(Value* value);
  Value* LoadCR();
  Value* LoadCR(uint32_t n);
  Value* LoadCRField(uint32_t n, uint32_t bit);
  void StoreCR(Value* value);
  void StoreCR(uint32_t n, Value* value);
  void StoreCRField(uint32_t n, uint32_t bit, Value* value);
  void UpdateCR(uint32_t n, Value* lhs, bool is_signed = true);
  void UpdateCR(uint32_t n, Value* lhs, Value* rhs, bool is_signed = true);
  void UpdateCR6(Value* src_value);
  Value* LoadFPSCR();
  void StoreFPSCR(Value* value);
  void UpdateFPSCR(Value* result, bool update_cr1);
  void CopyFPSCRToCR1();
  Value* LoadXER();
  void StoreXER(Value* value);
  // void UpdateXERWithOverflow();
  // void UpdateXERWithOverflowAndCarry();
  // void StoreOV(Value* value);
  Value* LoadCA();
  void StoreCA(Value* value);
  Value* LoadSAT();
  void StoreSAT(Value* value);

  Value* LoadGPR(uint32_t reg);
  void StoreGPR(uint32_t reg, Value* value);
  Value* LoadFPR(uint32_t reg);
  void StoreFPR(uint32_t reg, Value* value);
  Value* LoadVR(uint32_t reg);
  void StoreVR(uint32_t reg, Value* value);

  // calls original impl in hirbuilder, but also records the is_return_site bit
  // into flags in the guestmodule
  void SetReturnAddress(Value* value);

 private:
  void MaybeBreakOnInstruction(uint32_t address);
  void AnnotateLabel(uint32_t address, Label* label);
  // hakuX-Boosted: see EmitJumpTable. |cases| is sorted by address.
  void EmitJumpTableSearch(
      const std::vector<std::pair<uint32_t, Label*>>& cases, size_t lo,
      size_t hi, Label* miss);
  bool InSkippedRange(uint32_t address) const;

  PPCFrontend* frontend_;

  // Reset whenever needed:
  StringBuffer comment_buffer_;

  // Reset each Emit:
  bool with_debug_info_;
  GuestFunction* function_;
  uint64_t start_address_;
  uint64_t instr_count_;
  Instr** instr_offset_list_;
  Label** label_list_;
  // hakuX-Boosted: a switch's table right after its bctr is data, not code:
  // Emit steps over it (the range still to come) and LookupLabel refuses
  // addresses in it (the ranges stepped over).
  uint32_t skip_from_ = 0;
  uint32_t skip_until_ = 0;
  std::vector<std::pair<uint32_t, uint32_t>> skipped_ranges_;

  // Reset each instruction. Sized for what a single PowerPC instruction can
  // write, so anything emitting a longer run of register stores from one
  // instruction (an inlined helper, say) must not be allowed to run the
  // counter past the end - see the guard in the Store*R helpers.
  static constexpr uint32_t kMaxTraceDests = 4;
  struct {
    uint32_t dest_count;
    struct {
      uint8_t reg;
      Value* value;
    } dests[kMaxTraceDests];
  } trace_info_;
};

}  // namespace ppc
}  // namespace cpu
}  // namespace xe

#endif  // XENIA_CPU_PPC_PPC_HIR_BUILDER_H_
