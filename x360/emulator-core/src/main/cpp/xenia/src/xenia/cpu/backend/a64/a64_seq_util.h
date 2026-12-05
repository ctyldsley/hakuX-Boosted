/**
 ******************************************************************************
 * Xenia : Xbox 360 Emulator Research Project                                 *
 ******************************************************************************
 * Copyright 2026 Ben Vanik. All rights reserved.                             *
 * Released under the BSD license - see LICENSE in the root for more details. *
 ******************************************************************************
 */

#ifndef XENIA_CPU_BACKEND_A64_A64_SEQ_UTIL_H_
#define XENIA_CPU_BACKEND_A64_A64_SEQ_UTIL_H_

#include "xenia/base/cvar.h"
#include "xenia/cpu/compiler/translation_stats.h"
#include "xenia/base/memory.h"
#include "xenia/base/vec128.h"
#include "xenia/cpu/backend/a64/a64_backend.h"
#include "xenia/cpu/backend/a64/a64_emitter.h"
#include "xenia/cpu/backend/a64/a64_op.h"
#include "xenia/cpu/backend/a64/a64_stack_layout.h"

#include "xbyak_aarch64.h"

DECLARE_bool(a64_vmx_nan_fixup);
// hakuX-Boosted: see ComputeMemoryAddress.
DECLARE_bool(a64_stack_access_no_fixup);
DECLARE_bool(a64_tight_sequences);  // hakuX-Boosted
DECLARE_bool(a64_fuse_compare_branch);
DECLARE_bool(a64_stack_access_verify);
DECLARE_bool(a64_address_fixup_bit_tests);  // hakuX-Boosted
// hakuX-Boosted (translator-lean):
DECLARE_bool(a64_ordered_access_out_of_line);
DECLARE_bool(a64_fold_address_extend);
DECLARE_bool(a64_permute_constant_control);  // hakuX-Boosted
DECLARE_bool(a64_ordered_access_constant_alignment);  // hakuX-Boosted

#if XE_COMPILER_MSVC
#include <intrin.h>
constexpr uint32_t DCZID_EL0 = ARM64_SYSREG(0b11, 0b011, 0b0000, 0b0000, 0b111);
#define xe_cpu_mrs(reg) _ReadStatusReg(reg)
#elif XE_COMPILER_CLANG || XE_COMPILER_GNUC
#include <arm_acle.h>
#define xe_cpu_mrs(reg) __arm_rsr64(#reg)
#else
#error "No MRS wrapper available for current compiler implemented."
#endif

namespace xe {
namespace cpu {
namespace backend {
namespace a64 {

using Xbyak_aarch64::QReg;
using Xbyak_aarch64::VReg;
using Xbyak_aarch64::WReg;
using Xbyak_aarch64::XReg;

// hakuX-Boosted: a64_tight_sequences. True if a 64-bit AND, ORR or EOR can
// take |value| as its immediate: a pattern of 2, 4, 8, 16, 32 or 64 bits,
// repeated to fill the register, that is a rotated run of ones (not all
// zeros, not all ones).
inline bool IsLogicalImmediate64(uint64_t value) {
  if (value == 0 || value == ~uint64_t(0)) {
    return false;
  }
  unsigned size = 64;
  while (size > 2) {
    const unsigned half = size / 2;
    const uint64_t mask = (uint64_t(1) << half) - 1;
    if ((value & mask) != ((value >> half) & mask)) {
      break;
    }
    size = half;
  }
  const uint64_t mask =
      size == 64 ? ~uint64_t(0) : (uint64_t(1) << size) - 1;
  const uint64_t element = value & mask;
  // A run of ones that does not wrap, or the complement of one (a run that
  // wraps round the element).
  const auto is_run = [](uint64_t x) {
    return x != 0 && ((x + (x & (~x + 1))) & x) == 0;
  };
  return is_run(element) || is_run(~element & mask);
}

template <typename Fn>
inline void EmitWithVmxFpcr(A64Emitter& e, Fn&& emit_op) {
  // Enter VMX FPCR mode using tracked lazy switching.  If the emitter
  // is already in VMX mode (e.g. consecutive VMX ops in the same basic
  // block) this is a no-op — no system register access at all.
  // FPU mode is restored at block boundaries and calls via ForgetFpcrMode,
  // or on demand by scalar FP sequences via ChangeFpcrMode(Fpu).
  e.ChangeFpcrMode(FPCRMode::Vmx);
  emit_op();
}

// True iff the 64-bit value is encodable as a MOVI Dn, #imm8 immediate.
// MOVI replicates the 8-bit immediate "a:b:c:d:e:f:g:h" into the bytes
// "aaaaaaaabbbbbbbbccccccccddddddddeeeeeeeeffffffffgggggggghhhhhhhh", so
// every byte of the input must be 0x00 or 0xFF.
inline bool IsMovi64Imm(uint64_t value) {
  if (value == 0 || value == ~uint64_t(0)) {
    return true;
  }
  for (int shift = 0; shift < 8; ++shift) {
    const uint8_t shift_u8 = static_cast<uint8_t>(value >> (shift * 8));
    if (shift_u8 != 0 && shift_u8 != 0xFF) {
      return false;
    }
  }
  return true;
}

// Try to see if the provided double value can be compressed into an 8-bit value
// for the fmov instruction. Returns false if the value cannot be represented
// abcdefgh
//    V
// aBbbbbbc defgh000 00000000 00000000
// B = NOT(b)
constexpr bool IsFmov32Imm(float f32) {
  const uint32_t u32 = std::bit_cast<uint32_t, float>(f32);
  const uint32_t sign = (u32 >> 31) & 1;
  int32_t exp = ((u32 >> 23) & 0xff) - 127;
  int64_t mantissa = u32 & 0x7fffff;

  // Too many mantissa bits
  if (mantissa & 0x7ffff) {
    return false;
  }
  // Too many exp bits
  if (exp < -3 || exp > 4) {
    return false;
  }

  // mantissa = (16 + e:f:g:h) / 16.
  mantissa >>= 19;
  if ((mantissa & 0b1111) != mantissa) {
    return false;
  }

  return true;
}

// Try to see if the provided double value can be compressed into an 8-bit value
// for the fmov instruction. Returns false if the value cannot be represented
// abcdefgh
//    V
// aBbbbbbb bbcdefgh 00000000 00000000 00000000 00000000 00000000 00000000
// B = NOT(b)
constexpr bool IsFmov64Imm(double f64) {
  const uint64_t u64 = std::bit_cast<uint64_t, double>(f64);
  int32_t exp = ((u64 >> 52) & 0x7ff) - 1023;
  int64_t mantissa = u64 & 0xfffffffffffffULL;

  // Too many mantissa bits
  if (mantissa & 0xffffffffffffULL) {
    return false;
  }
  // Too many exp bits
  if (exp < -3 || exp > 4) {
    return false;
  }

  // mantissa = (16 + e:f:g:h) / 16.
  mantissa >>= 48;
  if ((mantissa & 0b1111) != mantissa) {
    return false;
  }
  return true;
}

// Load a compile-time vec128_t constant into a NEON register.
// May clobber the provided GPR scratch-register
inline void LoadV128Const(A64Emitter& e, int vreg_idx, const vec128_t& val,
                          int gpr_scratch_idx = 0) {
  // Fast common cases
  if (!val.low && !val.high) {
    // 0000...
    e.movi(VReg2D(vreg_idx), 0);
    return;
  } else if (val.low == ~uint64_t(0) && val.high == ~uint64_t(0)) {
    // 1111...
    e.movi(VReg2D(vreg_idx), ~0ULL);
    return;
  }

  // Element splats
  bool all_equal_u8 = true;
  const uint8_t splat_u8 = val.u8[0];
  for (unsigned i = 1; i < 16; ++i) {
    if (val.u8[i] != splat_u8) {
      all_equal_u8 = false;
      break;
    }
  }
  if (all_equal_u8) {
    e.movi(VReg(vreg_idx).b16, static_cast<uint8_t>(splat_u8));
    return;
  }

  bool all_equal_u16 = true;
  const uint16_t splat_u16 = val.u16[0];
  for (unsigned i = 1; i < 8; ++i) {
    if (val.u16[i] != splat_u16) {
      all_equal_u16 = false;
      break;
    }
  }
  if (all_equal_u16) {
    if ((splat_u16 & 0xFF'00) == 0) {
      e.movi(VReg(vreg_idx).h8, static_cast<uint8_t>(splat_u16 >> 0), LSL, 0);
    } else if ((splat_u16 & 0x00'FF) == 0) {
      e.movi(VReg(vreg_idx).h8, static_cast<uint8_t>(splat_u16 >> 8), LSL, 8);
    } else if ((splat_u16 & 0xFF'00) == 0xFF'00) {
      e.mvni(VReg(vreg_idx).h8, ~static_cast<uint8_t>(splat_u16 >> 0) & 0xFF,
             LSL, 0);
    } else if ((splat_u16 & 0x00'FF) == 0x00'FF) {
      e.mvni(VReg(vreg_idx).h8, ~static_cast<uint8_t>(splat_u16 >> 8) & 0xFF,
             LSL, 8);
    } else {
      e.movz(WReg(gpr_scratch_idx), splat_u16, 0);
      e.dup(VReg(vreg_idx).h8, WReg(gpr_scratch_idx));
    }
    return;
  }

  bool all_equal_u32 = true;
  const uint32_t splat_u32 = val.u32[0];
  const float splat_f32 = val.f32[0];
  for (unsigned i = 1; i < 4; ++i) {
    if (val.u32[i] != splat_u32) {
      all_equal_u32 = false;
      break;
    }
  }
  if (all_equal_u32) {
    if ((splat_u32 & 0xFF'FF'FF'00) == 0) {
      e.movi(VReg(vreg_idx).s4, static_cast<uint8_t>(splat_u32 >> 0), LSL, 0);
    } else if ((splat_u32 & 0xFF'FF'00'FF) == 0) {
      e.movi(VReg(vreg_idx).s4, static_cast<uint8_t>(splat_u32 >> 8), LSL, 8);
    } else if ((splat_u32 & 0xFF'00'FF'FF) == 0) {
      e.movi(VReg(vreg_idx).s4, static_cast<uint8_t>(splat_u32 >> 16), LSL, 16);
    } else if ((splat_u32 & 0x00'FF'FF'FF) == 0) {
      e.movi(VReg(vreg_idx).s4, static_cast<uint8_t>(splat_u32 >> 24), LSL, 24);
    } else if ((splat_u32 & 0xFF'FF'FF'00) == 0xFF'FF'FF'00) {
      e.mvni(VReg(vreg_idx).s4, ~static_cast<uint8_t>(splat_u32 >> 0) & 0xFF,
             LSL, 0);
    } else if ((splat_u32 & 0xFF'FF'00'FF) == 0xFF'FF'00'FF) {
      e.mvni(VReg(vreg_idx).s4, ~static_cast<uint8_t>(splat_u32 >> 8) & 0xFF,
             LSL, 8);
    } else if ((splat_u32 & 0xFF'00'FF'FF) == 0xFF'00'FF'FF) {
      e.mvni(VReg(vreg_idx).s4, ~static_cast<uint8_t>(splat_u32 >> 16) & 0xFF,
             LSL, 16);
    } else if ((splat_u32 & 0x00'FF'FF'FF) == 0x00'FF'FF'FF) {
      e.mvni(VReg(vreg_idx).s4, ~static_cast<uint8_t>(splat_u32 >> 24) & 0xFF,
             LSL, 24);
    } else if (IsFmov32Imm(splat_f32)) {
      e.fmov(VReg(vreg_idx).s4, splat_f32);
    } else if (e.LoadV128Literal(vreg_idx, val)) {
      // hakuX-Boosted (translator-lean): a64_v128_literal_pool.
    } else {
      e.mov(WReg(gpr_scratch_idx), splat_u32);
      e.dup(VReg(vreg_idx).s4, WReg(gpr_scratch_idx));
    }
    return;
  }

  const bool all_equal_u64 = val.low == val.high;
  const uint64_t splat_u64 = val.u64[0];
  const double splat_f64 = val.f64[0];
  if (all_equal_u64) {
    if (IsMovi64Imm(val.low)) {
      // xbyak's movi(VReg2D, imm) takes the FULL 64-bit per-byte pattern and
      // performs its own compression - passing the pre-compressed imm8 makes
      // it reject the encoding (Xbyak_aarch64::Error on byte-mask constants,
      // e.g. vector select masks).
      e.movi(VReg2D(vreg_idx), val.low);
    } else if (IsFmov64Imm(splat_f64)) {
      e.fmov(VReg(vreg_idx).d2, splat_f64);
    } else if (e.LoadV128Literal(vreg_idx, val)) {
      // hakuX-Boosted (translator-lean): a64_v128_literal_pool.
    } else {
      e.mov(XReg(gpr_scratch_idx), splat_u64);
      e.dup(VReg(vreg_idx).d2, XReg(gpr_scratch_idx));
    }
    return;
  }

  // hakuX-Boosted (translator-lean): a64_v128_literal_pool, one ldr from
  // the function's constants where it is allowed.
  if (e.LoadV128Literal(vreg_idx, val)) {
    return;
  }
  // Fallback
  e.mov(XReg(gpr_scratch_idx), val.low);
  e.fmov(DReg(vreg_idx), XReg(gpr_scratch_idx));
  e.mov(XReg(gpr_scratch_idx), val.high);
  e.ins(VReg(vreg_idx).d2[1], XReg(gpr_scratch_idx));
}

// Resolve a V128 operand to a register index, loading constants into
// scratch_idx if needed.
template <typename T>
inline int SrcVReg(A64Emitter& e, const T& op, int scratch_idx) {
  if (op.is_constant) {
    LoadV128Const(e, scratch_idx, op.constant());
    return scratch_idx;
  }
  return op.reg().getIdx();
}

// hakuX-Boosted: a64_stack_access_no_fixup. True if the value is the guest
// stack pointer or the stack pointer plus or minus constants: a load of r1
// from the context, or an add or subtract of a constant to such a value (the
// frame a function has just set up), or a 32-bit truncation and
// re-extension of one. Looks at most eight definitions deep.
inline bool IsGuestStackPointerValue(const hir::Value* value, int depth = 0) {
  if (!value || value->IsConstant() || !value->def || depth > 8) {
    return false;
  }
  const hir::Instr* def = value->def;
  switch (def->GetOpcodeNum()) {
    case hir::OPCODE_LOAD_CONTEXT:
      return def->src1.offset == offsetof(ppc::PPCContext, r[1]) &&
             value->type == hir::INT64_TYPE;
    case hir::OPCODE_ADD:
    case hir::OPCODE_SUB: {
      // Only constants a stack frame could account for (under 1 MiB each
      // way), so that "near the stack pointer" stays true of the result.
      const auto small = [](const hir::Value* c) {
        if (!c || !c->IsConstant() || c->type != hir::INT64_TYPE) {
          return false;
        }
        const int64_t v = c->constant.i64;
        return v > -0x100000 && v < 0x100000;
      };
      if (small(def->src2.value)) {
        return IsGuestStackPointerValue(def->src1.value, depth + 1);
      }
      if (def->GetOpcodeNum() == hir::OPCODE_ADD && small(def->src1.value)) {
        return IsGuestStackPointerValue(def->src2.value, depth + 1);
      }
      return false;
    }
    case hir::OPCODE_ASSIGN:
    case hir::OPCODE_ZERO_EXTEND:
    case hir::OPCODE_TRUNCATE:
      return IsGuestStackPointerValue(def->src1.value, depth + 1);
    default:
      return false;
  }
}

// Compute a guest memory address, returning the XReg for [x21, xN] addressing.
// For constants, loads the address into x0 (scratch).
inline XReg ComputeMemoryAddress(A64Emitter& e, const I64Op& guest) {
  using namespace Xbyak_aarch64;
  if (guest.is_constant) {
    uint32_t address = static_cast<uint32_t>(guest.constant());
    if (address >= 0xE0000000 &&
        xe::memory::allocation_granularity() > 0x1000) {
      address += 0x1000;
    }
    e.mov(e.x0, static_cast<uint64_t>(address));
    return e.x0;
  } else {
    auto src = guest.reg();
    // Guest addresses are always 32-bit. Clear any stale upper bits before
    // applying the host membase so guest pointers can't escape above 4 GB.
    e.mov(e.w0, WReg(src.getIdx()));
    // hakuX-Boosted: a64_stack_access_no_fixup. An address formed from the
    // guest stack pointer is taken to be below 0xE0000000 (a thread's stack
    // is allocated in the virtual range) and gets no fix-up. In the verify
    // mode the fix-up stays and each address that needed it is counted.
    const bool stack_based = cvars::a64_stack_access_no_fixup &&
                             xe::memory::allocation_granularity() > 0x1000 &&
                             IsGuestStackPointerValue(guest.value);
    if (stack_based) {
      compiler::translation_stats.address_fixups_skipped.fetch_add(
          1, std::memory_order_relaxed);
      if (!cvars::a64_stack_access_verify) {
        return e.x0;
      }
    }
    if (xe::memory::allocation_granularity() > 0x1000) {
      compiler::translation_stats.address_fixups_emitted.fetch_add(
          1, std::memory_order_relaxed);
      // hakuX-Boosted: without a branch. On hosts with pages over 4 KiB
      // (16 KiB Android kernels) this runs at every load and store with a
      // computed address, and the forward branch it used to be was taken at
      // nearly all of them (few addresses are in 0xE0000000+): a taken
      // branch per access for the front end to follow. The same four
      // instructions' worth, flags clobbered as before.
      if (cvars::a64_address_fixup_bit_tests && !stack_based) {
        // hakuX-Boosted: a64_address_fixup_bit_tests. An address is in
        // 0xE0000000+ exactly when its top three bits are all set, so the
        // first clear one among them ends the matter: one instruction for
        // everything below 0x80000000 (stacks, the heaps titles use most),
        // two for 0x80000000-0xBFFFFFFF, three for 0xC0000000-0xDFFFFFFF,
        // and all four only where the page has to be added. No flag is
        // touched and w17 is not used.
        Xbyak_aarch64::Label no_fixup;
        e.CodeGenerator::tbz(e.w0, 31, no_fixup);
        e.CodeGenerator::tbz(e.w0, 30, no_fixup);
        e.CodeGenerator::tbz(e.w0, 29, no_fixup);
        e.add(e.w0, e.w0, 1, 12);  // + 0x1000
        e.L(no_fixup);
        return e.x0;
      }
      e.mov(e.w17, 0xE0000000u);
      e.cmp(e.w0, e.w17);
      e.cset(e.w17, HS);                   // 1 if the address is 0xE0000000+
      e.add(e.w0, e.w0, e.w17, LSL, 12);   // + 0x1000 there, + 0 elsewhere
      if (stack_based) {
        e.EmitStackFixupVerify();  // w17 != 0: the assumption did not hold
      }
    }
    return e.x0;
  }
}

// Emit w0 = zext32(uint32(base) + offset) for a constant guest offset.
// Guest address arithmetic wraps at 32 bits before the host membase is
// applied; the W-register add/sub forms both provide that wrap and clear bits
// 63:32 of x0, so stale high bits in the base register can't escape into the
// final host pointer. Reads base before writing w0, so base == w0 is allowed;
// in that case the caller must already have zero-extended w0 (an offset of 0
// then emits nothing). Clobbers only w0 and, on the fallback path, w17 (base
// is never w17: it is either w0 or an allocatable GPR, w22-w28).
inline void EmitGuestOffsetAdd(A64Emitter& e, const WReg& base,
                               uint32_t offset) {
  if (offset == 0) {
    if (base.getIdx() != 0) {
      e.mov(e.w0, base);  // Zero-extending copy only.
    }
    return;
  }
  // A 'sub #imm' of the magnitude wraps mod 2^32 exactly like an 'add' of the
  // two's-complement offset, so split on sign to use the imm12 forms.
  const bool negative = (offset & 0x80000000u) != 0;
  const uint32_t magnitude = negative ? (0u - offset) : offset;
  if (magnitude < (1u << 24)) {
    const uint32_t lo12 = magnitude & 0xFFFu;
    const uint32_t hi12 = magnitude >> 12;
    // One add/sub #imm12 [LSL #12], or two for offsets like 0x2A39. The
    // two-instruction split matches mov_imm+add in length while leaving w17
    // untouched.
    if (negative) {
      if (hi12 == 0) {
        e.sub(e.w0, base, lo12);
      } else if (lo12 == 0) {
        e.sub(e.w0, base, hi12, 12);
      } else {
        e.sub(e.w0, base, lo12);
        e.sub(e.w0, e.w0, hi12, 12);
      }
    } else {
      if (hi12 == 0) {
        e.add(e.w0, base, lo12);
      } else if (lo12 == 0) {
        e.add(e.w0, base, hi12, 12);
      } else {
        e.add(e.w0, base, lo12);
        e.add(e.w0, e.w0, hi12, 12);
      }
    }
    return;
  }
  // |offset| >= 16 MiB: never produced by the PPC frontend (displacements
  // stay within +-0x10000), but HIR doesn't bound src2, so keep a
  // materializing fallback.
  e.mov(e.w17, static_cast<uint64_t>(offset));
  e.add(e.w0, base, e.w17);
}

// Compute a guest memory address plus a constant-or-register offset,
// returning the XReg for [x21, xN] addressing; the result is always
// x0 = zext32(uint32(guest + offset)).
//
// The 0xE0000000 fixup (only when allocation_granularity() > 0x1000) is
// decided from and applied to the BASE address alone, before the offset is
// added - exactly as the unfused ComputeMemoryAddress + offset-add pair
// behaved. Note: the x64 backend fixes up the base+offset SUM instead
// (x64_seq_memory.cc, ComputeMemoryAddressOffset); that latent divergence
// predates this helper and is intentionally left unchanged here.
inline XReg ComputeMemoryAddressOffset(A64Emitter& e, const I64Op& guest,
                                       const I64Op& offset) {
  using namespace Xbyak_aarch64;
  if (!offset.is_constant) {
    // Register offset (no current PPC producer, but reachable through HIR):
    // zero-extend/fix up the base as usual, then one W-register add wraps the
    // guest arithmetic at 32 bits.
    ComputeMemoryAddress(e, guest);
    e.add(e.w0, e.w0, WReg(offset.reg().getIdx()));
    return e.x0;
  }
  const uint32_t offset_const = static_cast<uint32_t>(offset.constant());
  if (guest.is_constant) {
    uint32_t address = static_cast<uint32_t>(guest.constant());
    if (address >= 0xE0000000 &&
        xe::memory::allocation_granularity() > 0x1000) {
      address += 0x1000;
    }
    // Guest address arithmetic wraps at 32 bits.
    address += offset_const;
    e.mov(e.x0, static_cast<uint64_t>(address));
    return e.x0;
  }
  if (xe::memory::allocation_granularity() > 0x1000) {
    // The runtime fixup must see the zero-extended base before the offset is
    // applied; ComputeMemoryAddress emits exactly that block into w0.
    ComputeMemoryAddress(e, guest);
    EmitGuestOffsetAdd(e, e.w0, offset_const);
  } else {
    // Hot path (4 KiB pages, no fixup instructions): fold the zero-extending
    // base copy into the offset add itself - typically a single
    // 'add/sub w0, wBASE, #imm'.
    EmitGuestOffsetAdd(e, WReg(guest.reg().getIdx()), offset_const);
  }
  return e.x0;
}

// hakuX-Boosted (translator-lean): a guest address as a load or store takes
// it. With |extend| set, |reg| is the register holding the guest's 64-bit
// value, of which the access uses the low 32 bits through the addressing
// mode ([membase, wN, uxtw]); otherwise |reg| holds the zero-extended (and,
// where the page size asks, fixed-up) address, as ComputeMemoryAddress and
// ComputeMemoryAddressOffset return it, and the access is [membase, xN].
// Converts from the latter implicitly, so every helper below takes both.
struct GuestAddress {
  XReg reg;
  bool extend;
  // a64_ordered_access_constant_alignment: the guest address, when it is a
  // constant (|reg| then holds it, or it fixed up, as ComputeMemoryAddress
  // leaves it).
  bool constant = false;
  uint32_t constant_value = 0;
  GuestAddress(const XReg& r) : reg(r), extend(false) {}  // NOLINT
  GuestAddress(const XReg& r, bool ext) : reg(r), extend(ext) {}
  int getIdx() const { return reg.getIdx(); }
};

// hakuX-Boosted (translator-lean): a64_fold_address_extend. As
// ComputeMemoryAddress, but where the address needs no fix-up (4 KiB pages,
// or a stack access a64_stack_access_no_fixup exempts) the zero-extending
// copy into w0 is left to the access's addressing mode: one instruction
// less at every load and store through a register.
inline GuestAddress ComputeGuestAddress(A64Emitter& e, const I64Op& guest) {
  if (cvars::a64_fold_address_extend && !guest.is_constant) {
    const XReg src(guest.reg().getIdx());
    if (xe::memory::allocation_granularity() <= 0x1000) {
      return GuestAddress(src, true);
    }
    if (cvars::a64_stack_access_no_fixup && !cvars::a64_stack_access_verify &&
        IsGuestStackPointerValue(guest.value)) {
      compiler::translation_stats.address_fixups_skipped.fetch_add(
          1, std::memory_order_relaxed);
      return GuestAddress(src, true);
    }
  }
  GuestAddress address(ComputeMemoryAddress(e, guest));
  if (guest.is_constant) {
    address.constant = true;
    address.constant_value = static_cast<uint32_t>(guest.constant());
  }
  return address;
}

// Calls fn with the operand for the plain access at [membase + address].
template <typename Fn>
inline void WithGuestPtr(A64Emitter& e, const GuestAddress& a, Fn&& fn) {
  if (a.extend) {
    fn(Xbyak_aarch64::ptr(e.GetMembaseReg(), WReg(a.reg.getIdx()),
                          Xbyak_aarch64::UXTW));
  } else {
    fn(Xbyak_aarch64::ptr(e.GetMembaseReg(), a.reg));
  }
}

// hakuX-Boosted: a64_guest_memory_order = 2 (see its definition in
// a64_emitter.cc and boosted/notes/tso-order.md). Whether one guest access
// is emitted ordered (LDAPR / STLR, or a barrier for 128-bit and dcbz) or
// left plain: plain for an address that is the guest stack pointer plus a
// constant (IsGuestStackPointerValue) and for a constant address in a page
// the title cannot write. Counted in the TranslationStats line.
inline bool GuestAccessOrderedAt(A64Emitter& e, const I64Op& guest,
                                 bool constant_known, uint32_t constant) {
  if (GuestMemoryOrderLevel() != 2) {
    return false;
  }
  if (constant_known && IsReadOnlyGuestAddress(e, constant)) {
    compiler::translation_stats.memory_order_plain_read_only.fetch_add(
        1, std::memory_order_relaxed);
    return false;
  }
  if (!guest.is_constant && IsGuestStackPointerValue(guest.value)) {
    compiler::translation_stats.memory_order_plain_stack.fetch_add(
        1, std::memory_order_relaxed);
    return false;
  }
  compiler::translation_stats.memory_order_acquire_release.fetch_add(
      1, std::memory_order_relaxed);
  return true;
}
inline bool GuestAccessOrdered(A64Emitter& e, const I64Op& guest) {
  return GuestAccessOrderedAt(
      e, guest, guest.is_constant,
      guest.is_constant ? static_cast<uint32_t>(guest.constant()) : 0);
}
inline bool GuestAccessOrdered(A64Emitter& e, const I64Op& guest,
                               const I64Op& offset) {
  const bool known = guest.is_constant && offset.is_constant;
  return GuestAccessOrderedAt(
      e, guest, known,
      known ? static_cast<uint32_t>(guest.constant()) +
                  static_cast<uint32_t>(offset.constant())
            : 0);
}
// A barrier level 2 puts round a 128-bit access or dcbz.
inline void GuestOrderBarrier(A64Emitter& e,
                              Xbyak_aarch64::BarOpt option) {
  e.dmb(option);
  compiler::translation_stats.memory_order_barriers.fetch_add(
      1, std::memory_order_relaxed);
}

// Guest loads and stores at [membase + addr] (addr a GuestAddress, from
// ComputeGuestAddress, ComputeMemoryAddress or ComputeMemoryAddressOffset):
// plain ldr/str when ordered is false, exactly as before; otherwise x16 =
// membase + addr (the acquire and release forms take a base register only)
// and LDAPR/STLR. Floating-point values go through w17/x17, which no caller
// holds anything in at that point.
//
// LDAPR and STLR fault on an address that is not naturally aligned (FEAT_LSE2
// relaxes that only within a 16-byte granule), and guest code makes such
// accesses: an 8-byte std to a 4-byte aligned address crashed Gears of War
// at its first frame. So a 2, 4 or 8-byte ordered access tests the address
// first; an unaligned one takes the plain instruction with a barrier on the
// side the access needs instead (dmb ish before a store, which orders it
// after every earlier access as STLR would; dmb ishld after a load). The
// flags are free here: no fused compare spans a load or store (see
// FindFusableBranch) and loads and stores drop the flags cache.
//
// hakuX-Boosted (translator-lean): a64_ordered_access_out_of_line. The
// unaligned path goes to the function's tail code, reached from x16 (which
// holds membase + addr on both paths), and comes back: the usual path is
// add, tst, b.ne, ldapr (or stlr), four instructions and no branch taken,
// where it was six with two taken.
inline void GuestOrderedBase(A64Emitter& e, const GuestAddress& addr) {
  if (addr.extend) {
    e.add(e.x16, e.GetMembaseReg(), WReg(addr.reg.getIdx()),
          Xbyak_aarch64::UXTW);
  } else {
    e.add(e.x16, e.GetMembaseReg(), addr.reg);
  }
}
// ordered_op: the acquire or release access through [x16]. plain_op: the
// plain access at [membase + addr], inline. tail_op(t): the plain access
// through [x16], copied into the tail code (so it takes the registers by
// value).
template <typename OrderedOp, typename PlainOp, typename TailOp>
inline void GuestOrderedAccess(A64Emitter& e, const GuestAddress& addr,
                               uint32_t size, bool is_store,
                               OrderedOp ordered_op, PlainOp plain_op,
                               TailOp tail_op) {
  if (size <= 1) {
    GuestOrderedBase(e, addr);
    ordered_op();
    return;
  }
  // hakuX-Boosted (translator-lean): a64_ordered_access_constant_alignment.
  // A constant address (a global's) is aligned or not when it is
  // translated, so only the path it takes is emitted, without the test.
  // (The fix-up of 0xE0000000+ adds 0x1000, which keeps the alignment.)
  if (addr.constant && cvars::a64_ordered_access_constant_alignment) {
    if ((addr.constant_value & (size - 1)) == 0) {
      GuestOrderedBase(e, addr);
      ordered_op();
    } else {
      if (is_store) {
        e.dmb(Xbyak_aarch64::ISH);
      }
      plain_op();
      if (!is_store) {
        e.dmb(Xbyak_aarch64::ISHLD);
      }
    }
    return;
  }
  if (cvars::a64_ordered_access_out_of_line) {
    auto& back = e.NewCachedLabel();
    auto& unaligned = e.AddToTail(
        [&back, is_store, tail_op](A64Emitter& t, Xbyak_aarch64::Label&) {
          if (is_store) {
            t.dmb(Xbyak_aarch64::ISH);
          }
          tail_op(t);
          if (!is_store) {
            t.dmb(Xbyak_aarch64::ISHLD);
          }
          t.CodeGenerator::b(back);
        });
    GuestOrderedBase(e, addr);
    // The low bits of the guest's register are the address's own, extended
    // or not.
    e.tst(addr.reg, uint64_t(size - 1));
    e.b(Xbyak_aarch64::NE, unaligned);
    ordered_op();
    e.L(back);
    return;
  }
  auto& unaligned = e.NewCachedLabel();
  auto& done = e.NewCachedLabel();
  e.tst(addr.reg, uint64_t(size - 1));
  e.b(Xbyak_aarch64::NE, unaligned);
  GuestOrderedBase(e, addr);
  ordered_op();
  e.b(done);
  e.L(unaligned);
  if (is_store) {
    e.dmb(Xbyak_aarch64::ISH);
  }
  plain_op();
  if (!is_store) {
    e.dmb(Xbyak_aarch64::ISHLD);
  }
  e.L(done);
}
// INSN is the plain instruction's name, REG the value register, ORDERED the
// acquire or release form through [x16].
#define XE_GUEST_ORDERED_ACCESS(SIZE, IS_STORE, INSN, REG, ORDERED)         \
  do {                                                                      \
    const auto reg_copy = REG;                                              \
    auto plain_op = [&] {                                                   \
      WithGuestPtr(e, addr, [&](const auto& p) { e.INSN(reg_copy, p); });   \
    };                                                                      \
    if (!ordered) {                                                         \
      plain_op();                                                           \
      return;                                                               \
    }                                                                       \
    GuestOrderedAccess(                                                     \
        e, addr, SIZE, IS_STORE, [&] { ORDERED; }, plain_op,                \
        [reg_copy](A64Emitter& t) {                                         \
          t.INSN(reg_copy, Xbyak_aarch64::ptr(t.x16));                      \
        });                                                                 \
  } while (0)
inline void GuestLdrb(A64Emitter& e, bool ordered, const WReg& dest,
                      const GuestAddress& addr) {
  XE_GUEST_ORDERED_ACCESS(1, false, ldrb, dest,
                          e.ldaprb(dest, Xbyak_aarch64::ptr(e.x16)));
}
inline void GuestLdrh(A64Emitter& e, bool ordered, const WReg& dest,
                      const GuestAddress& addr) {
  XE_GUEST_ORDERED_ACCESS(2, false, ldrh, dest,
                          e.ldaprh(dest, Xbyak_aarch64::ptr(e.x16)));
}
inline void GuestLdr(A64Emitter& e, bool ordered, const WReg& dest,
                     const GuestAddress& addr) {
  XE_GUEST_ORDERED_ACCESS(4, false, ldr, dest,
                          e.ldapr(dest, Xbyak_aarch64::ptr(e.x16)));
}
inline void GuestLdr(A64Emitter& e, bool ordered, const XReg& dest,
                     const GuestAddress& addr) {
  XE_GUEST_ORDERED_ACCESS(8, false, ldr, dest,
                          e.ldapr(dest, Xbyak_aarch64::ptr(e.x16)));
}
inline void GuestLdr(A64Emitter& e, bool ordered, const SReg& dest,
                     const GuestAddress& addr) {
  XE_GUEST_ORDERED_ACCESS(4, false, ldr, dest,
                          e.ldapr(e.w17, Xbyak_aarch64::ptr(e.x16));
                          e.fmov(dest, e.w17));
}
inline void GuestLdr(A64Emitter& e, bool ordered, const DReg& dest,
                     const GuestAddress& addr) {
  XE_GUEST_ORDERED_ACCESS(8, false, ldr, dest,
                          e.ldapr(e.x17, Xbyak_aarch64::ptr(e.x16));
                          e.fmov(dest, e.x17));
}
inline void GuestStrb(A64Emitter& e, bool ordered, const WReg& src,
                      const GuestAddress& addr) {
  XE_GUEST_ORDERED_ACCESS(1, true, strb, src,
                          e.stlrb(src, Xbyak_aarch64::ptr(e.x16)));
}
inline void GuestStrh(A64Emitter& e, bool ordered, const WReg& src,
                      const GuestAddress& addr) {
  XE_GUEST_ORDERED_ACCESS(2, true, strh, src,
                          e.stlrh(src, Xbyak_aarch64::ptr(e.x16)));
}
inline void GuestStr(A64Emitter& e, bool ordered, const WReg& src,
                     const GuestAddress& addr) {
  XE_GUEST_ORDERED_ACCESS(4, true, str, src,
                          e.stlr(src, Xbyak_aarch64::ptr(e.x16)));
}
inline void GuestStr(A64Emitter& e, bool ordered, const XReg& src,
                     const GuestAddress& addr) {
  XE_GUEST_ORDERED_ACCESS(8, true, str, src,
                          e.stlr(src, Xbyak_aarch64::ptr(e.x16)));
}
inline void GuestStr(A64Emitter& e, bool ordered, const SReg& src,
                     const GuestAddress& addr) {
  XE_GUEST_ORDERED_ACCESS(4, true, str, src, e.fmov(e.w17, src);
                          e.stlr(e.w17, Xbyak_aarch64::ptr(e.x16)));
}
inline void GuestStr(A64Emitter& e, bool ordered, const DReg& src,
                     const GuestAddress& addr) {
  XE_GUEST_ORDERED_ACCESS(8, true, str, src, e.fmov(e.x17, src);
                          e.stlr(e.x17, Xbyak_aarch64::ptr(e.x16)));
}
#undef XE_GUEST_ORDERED_ACCESS

// Flush denormal float32 lanes to zero in a NEON register (in-place).
// A float32 is denormal when 0 < abs(val) < 0x00800000.
// vreg must not equal sa or sb.
// This is needed because FPCR.FZ may not flush denormal inputs on all ARM64
// implementations (the ARM spec says input flushing is implementation-defined).
inline void FlushDenormals_V128(A64Emitter& e, int vreg, int sa = 2,
                                int sb = 3) {
  // val<<1 removes the sign bit and doubles the value.
  // Denormals become [0x00000002, 0x00FFFFFE]; zeros become 0x00000000.
  // (val<<1) - 1: wraps 0→0xFFFFFFFF (excluded),
  // denorms→[0x00000001,0x00FFFFFD]. Denormal iff ((val<<1) - 1) < 0x00FFFFFF
  // (unsigned).
  e.shl(VReg(sa).s4, VReg(vreg).s4, 1);
  e.movi(VReg(sb).s4, 1u);
  e.sub(VReg(sa).s4, VReg(sa).s4, VReg(sb).s4);
  e.mvni(VReg(sb).s4, 0xFFu, LSL, 24);  // 0x00FFFFFF
  e.cmhi(VReg(sb).s4, VReg(sb).s4,
         VReg(sa).s4);  // mask: all-1s for denormal lanes
  // Clear only bits 30:0 (preserve sign bit 31) so -denormal → -0, +denormal →
  // +0.
  e.ushr(VReg(sa).s4, VReg(sb).s4, 1);  // sa = mask with bit 31 cleared
  e.bic(VReg(vreg).b16, VReg(vreg).b16, VReg(sa).b16);
}

// Fixup for vmaxfp/vminfp when BOTH inputs are NaN.
// ARM64 fmax/fmin with DN=0 correctly propagates NaN when only one input is
// NaN, but when both are NaN it may quiet an SNaN differently than x64.
// x64 uses maxps(a,b)|maxps(b,a) which effectively gives src1|src2 for NaN
// lanes. We replicate that: use src1|src2 only for lanes where BOTH are NaN.
// Expects: v0=flushed src1, v1=flushed src2, v2=hardware fmax/fmin result.
// Modifies v2 in place. Clobbers v0, v1, v3.
inline void FixupVmxMaxMinNan(A64Emitter& e) {
  // Compute OR fallback first (before clobbering v0/v1).
  e.orr(VReg(3).b16, VReg(0).b16, VReg(1).b16);  // v3 = src1 | src2
  // Build "at least one not NaN" mask.
  e.fcmeq(VReg(0).s4, VReg(0).s4, VReg(0).s4);   // v0 = non-NaN mask for src1
  e.fcmeq(VReg(1).s4, VReg(1).s4, VReg(1).s4);   // v1 = non-NaN mask for src2
  e.orr(VReg(0).b16, VReg(0).b16, VReg(1).b16);  // v0 = 1 where at least one ok
  // BSL: mask=1 → v2 (fmax result), mask=0 → v3 (src1|src2 for both-NaN)
  e.bsl(VReg(0).b16, VReg(2).b16, VReg(3).b16);
  e.mov(VReg(2).b16, VReg(0).b16);
}

// Prepare two V128 operands for a VMX FP operation: copy to scratch v0/v1
// and flush denormals. Returns the flushed register indices (always 0 and 1).
template <typename T1, typename T2>
inline void PrepareVmxFpSources(A64Emitter& e, const T1& op1, const T2& op2,
                                int& out_s1, int& out_s2) {
  int s1 = SrcVReg(e, op1, 0);
  int s2 = SrcVReg(e, op2, 1);
  // Copy to scratch v0/v1 so we don't modify live allocated registers.
  if (s1 != 0) {
    e.mov(VReg(0).b16, VReg(s1).b16);
  }
  if (s2 != 1) {
    e.mov(VReg(1).b16, VReg(s2).b16);
  }
  // Flush denormal inputs in software only if FPCR.FZ doesn't handle it.
  if (!e.IsFeatureEnabled(xe::arm64::kA64FZFlushesInputs)) {
    FlushDenormals_V128(e, 0);
    FlushDenormals_V128(e, 1);
  }
  out_s1 = 0;
  out_s2 = 1;
}

// Fix PPC NaN propagation for V128 float32 lanes after a NEON FP operation.
// Expects: v0=flushed src1, v1=flushed src2, v2=hardware FP result.
// Modifies v2 in place. Clobbers v0, v1, v3, w0, w16, w17.
// PPC rule: first NaN by operand position wins; SNaN is quieted (bit 22 set).
// If neither input was NaN but the op generated NaN (e.g., inf-inf),
// use the PPC default NaN (0xFFC00000).
inline void FixupVmxNan_V128(A64Emitter& e) {
  using namespace Xbyak_aarch64;
  auto& done = e.NewCachedLabel();

  // Fast path: if no result lane is NaN, skip entirely.
  e.fcmeq(VReg(3).s4, VReg(2).s4, VReg(2).s4);  // all-1s for non-NaN
  e.uminv(SReg(3), VReg(3).s4);                 // min across lanes
  e.fmov(e.w0, SReg(3));
  e.cbnz(e.w0, done);  // all non-NaN → skip

  // Save s1/s2 to stack for scalar lane extraction.
  e.str(QReg(0), ptr(e.sp, static_cast<int32_t>(StackLayout::GUEST_SCRATCH)));
  e.str(QReg(1),
        ptr(e.sp, static_cast<int32_t>(StackLayout::GUEST_SCRATCH) + 16));

  // NaN threshold: (val<<1) > 0xFF000000 means val is NaN.
  e.mov(e.w16, 0xFF000000u);

  for (int lane = 0; lane < 4; lane++) {
    auto& lane_ok = e.NewCachedLabel();
    auto& s1_not_nan = e.NewCachedLabel();
    auto& use_default = e.NewCachedLabel();

    // Check if result[lane] is NaN.
    e.umov(e.w0, VReg(2).s4[lane]);
    e.lsl(e.w17, e.w0, 1);
    e.cmp(e.w17, e.w16);
    e.b(LS, lane_ok);

    // Result is NaN. Check s1[lane].
    e.ldr(e.w0, ptr(e.sp, static_cast<int32_t>(StackLayout::GUEST_SCRATCH) +
                              lane * 4));
    e.lsl(e.w17, e.w0, 1);
    e.cmp(e.w17, e.w16);
    e.b(LS, s1_not_nan);

    // s1 is NaN: quiet it and insert.
    e.orr(e.w0, e.w0, static_cast<uint64_t>(1u << 22));
    e.ins(VReg(2).s4[lane], e.w0);
    e.b(lane_ok);

    e.L(s1_not_nan);
    // Check s2[lane].
    e.ldr(e.w0, ptr(e.sp, static_cast<int32_t>(StackLayout::GUEST_SCRATCH) +
                              16 + lane * 4));
    e.lsl(e.w17, e.w0, 1);
    e.cmp(e.w17, e.w16);
    e.b(LS, use_default);

    // s2 is NaN: quiet it and insert.
    e.orr(e.w0, e.w0, static_cast<uint64_t>(1u << 22));
    e.ins(VReg(2).s4[lane], e.w0);
    e.b(lane_ok);

    e.L(use_default);
    // Generated NaN (neither input was NaN): use PPC default NaN.
    e.mov(e.w0, 0xFFC00000u);
    e.ins(VReg(2).s4[lane], e.w0);

    e.L(lane_ok);
  }

  e.L(done);
}

// Fix PPC NaN propagation for V128 FMA result (3 source operands).
// Expects: result in v2, flushed sources saved on stack at:
//   GUEST_SCRATCH + 0  = src1 (16 bytes)
//   GUEST_SCRATCH + 16 = src2 (16 bytes)
//   GUEST_SCRATCH + 32 = src3 (16 bytes)
// PPC rule: first NaN by operand position (src1 > src2 > src3) wins.
// Clobbers v0, v1, v3, w0, w16, w17.
inline void FixupVmxNan_V128_Fma(A64Emitter& e) {
  using namespace Xbyak_aarch64;
  auto& done = e.NewCachedLabel();

  // Fast path: if no result lane is NaN, skip entirely.
  e.fcmeq(VReg(3).s4, VReg(2).s4, VReg(2).s4);
  e.uminv(SReg(3), VReg(3).s4);
  e.fmov(e.w0, SReg(3));
  e.cbnz(e.w0, done);

  // NaN threshold constant.
  e.mov(e.w16, 0xFF000000u);

  for (int lane = 0; lane < 4; lane++) {
    auto& lane_ok = e.NewCachedLabel();
    auto& s1_not_nan = e.NewCachedLabel();
    auto& s2_not_nan = e.NewCachedLabel();
    auto& use_default = e.NewCachedLabel();

    // Check if result[lane] is NaN.
    e.umov(e.w0, VReg(2).s4[lane]);
    e.lsl(e.w17, e.w0, 1);
    e.cmp(e.w17, e.w16);
    e.b(LS, lane_ok);

    // Result is NaN. Check src1[lane].
    e.ldr(e.w0, ptr(e.sp, static_cast<int32_t>(StackLayout::GUEST_SCRATCH) +
                              lane * 4));
    e.lsl(e.w17, e.w0, 1);
    e.cmp(e.w17, e.w16);
    e.b(LS, s1_not_nan);
    e.orr(e.w0, e.w0, static_cast<uint64_t>(1u << 22));
    e.ins(VReg(2).s4[lane], e.w0);
    e.b(lane_ok);

    e.L(s1_not_nan);
    // Check src2[lane].
    e.ldr(e.w0, ptr(e.sp, static_cast<int32_t>(StackLayout::GUEST_SCRATCH) +
                              16 + lane * 4));
    e.lsl(e.w17, e.w0, 1);
    e.cmp(e.w17, e.w16);
    e.b(LS, s2_not_nan);
    e.orr(e.w0, e.w0, static_cast<uint64_t>(1u << 22));
    e.ins(VReg(2).s4[lane], e.w0);
    e.b(lane_ok);

    e.L(s2_not_nan);
    // Check src3[lane].
    e.ldr(e.w0, ptr(e.sp, static_cast<int32_t>(StackLayout::GUEST_SCRATCH) +
                              32 + lane * 4));
    e.lsl(e.w17, e.w0, 1);
    e.cmp(e.w17, e.w16);
    e.b(LS, use_default);
    e.orr(e.w0, e.w0, static_cast<uint64_t>(1u << 22));
    e.ins(VReg(2).s4[lane], e.w0);
    e.b(lane_ok);

    e.L(use_default);
    e.mov(e.w0, 0xFFC00000u);
    e.ins(VReg(2).s4[lane], e.w0);

    e.L(lane_ok);
  }

  e.L(done);
}

// VMX float32x4 binary operations with full PPC semantics.
// hakuX-Boosted: a64_tight_sequences. The NaN fix-up of a VMX float
// operation whose result is in v|result| and whose operands are still in
// the registers |srcs| (none of which is the result): the test in line,
// the lane by lane choice out of line. The choice is FixupVmxNan_V128's:
// for a lane whose result is a NaN, the first operand that is a NaN in that
// lane, quieted, or the default NaN if none is. Returns false, having
// emitted nothing, if the scratch registers v0, v1 and v3 are all operands.
inline bool EmitVmxNanFixupTight(A64Emitter& e, int result, const int* srcs,
                                 int count) {
  using namespace Xbyak_aarch64;
  int scratch = -1;
  for (int candidate : {3, 0, 1}) {
    bool taken = false;
    for (int n = 0; n < count; ++n) {
      taken |= srcs[n] == candidate;
    }
    if (!taken) {
      scratch = candidate;
      break;
    }
  }
  if (scratch < 0) {
    return false;
  }
  int src_idx[3] = {0, 0, 0};
  for (int n = 0; n < count; ++n) {
    src_idx[n] = srcs[n];
  }
  auto& done = e.NewCachedLabel();
  auto& fix = e.AddToTail([=, &done](A64Emitter& e, Xbyak_aarch64::Label&) {
    e.mov(e.w16, 0xFF000000u);
    for (int lane = 0; lane < 4; lane++) {
      Xbyak_aarch64::Label lane_ok;
      e.umov(e.w0, VReg(result).s4[lane]);
      e.lsl(e.w17, e.w0, 1);
      e.cmp(e.w17, e.w16);
      e.CodeGenerator::b(LS, lane_ok);
      for (int n = 0; n < count; ++n) {
        Xbyak_aarch64::Label not_nan;
        e.umov(e.w0, VReg(src_idx[n]).s4[lane]);
        e.lsl(e.w17, e.w0, 1);
        e.cmp(e.w17, e.w16);
        e.CodeGenerator::b(LS, not_nan);
        e.orr(e.w0, e.w0, static_cast<uint64_t>(1u << 22));
        e.ins(VReg(result).s4[lane], e.w0);
        e.CodeGenerator::b(lane_ok);
        e.L(not_nan);
      }
      e.mov(e.w0, 0xFFC00000u);
      e.ins(VReg(result).s4[lane], e.w0);
      e.L(lane_ok);
    }
    e.CodeGenerator::b(done);
  });
  e.fcmeq(VReg(scratch).s4, VReg(result).s4, VReg(result).s4);
  e.uminv(SReg(scratch), VReg(scratch).s4);
  e.fmov(e.w0, SReg(scratch));
  e.cbz(e.w0, fix);
  e.L(done);
  return true;
}

// hakuX-Boosted: a64_tight_sequences. vmaxfp and vminfp without the copies
// and with FixupVmxMaxMinNan's work out of line. That fix-up changes the
// hardware's result only in lanes where both operands are NaNs (to the
// bitwise OR of the two); in such a lane the hardware's result is a NaN
// too, so the usual path is the operation and one test of its result. Not
// used (false is returned, nothing emitted) on a core that needs denormals
// flushed in software or when an operand is a constant sitting in one of
// the scratch registers the out-of-line code needs.
template <typename T1, typename T2>
inline bool EmitVmxMaxMinTight(A64Emitter& e, int dest_idx, const T1& src1,
                               const T2& src2, bool is_max) {
  using namespace Xbyak_aarch64;
  if (!cvars::a64_tight_sequences ||
      !e.IsFeatureEnabled(xe::arm64::kA64FZFlushesInputs) ||
      src1.is_constant || src2.is_constant) {
    return false;
  }
  const int s1 = src1.reg().getIdx();
  const int s2 = src2.reg().getIdx();
  const int result = (dest_idx == s1 || dest_idx == s2) ? 2 : dest_idx;
  if (is_max) {
    e.fmax(VReg(result).s4, VReg(s1).s4, VReg(s2).s4);
  } else {
    e.fmin(VReg(result).s4, VReg(s1).s4, VReg(s2).s4);
  }
  auto& done = e.NewCachedLabel();
  auto& fix = e.AddToTail([=, &done](A64Emitter& e, Xbyak_aarch64::Label&) {
    e.orr(VReg(3).b16, VReg(s1).b16, VReg(s2).b16);
    e.fcmeq(VReg(0).s4, VReg(s1).s4, VReg(s1).s4);
    e.fcmeq(VReg(1).s4, VReg(s2).s4, VReg(s2).s4);
    e.orr(VReg(0).b16, VReg(0).b16, VReg(1).b16);
    e.bsl(VReg(0).b16, VReg(result).b16, VReg(3).b16);
    e.mov(VReg(result).b16, VReg(0).b16);
    e.CodeGenerator::b(done);
  });
  e.fcmeq(VReg(3).s4, VReg(result).s4, VReg(result).s4);
  e.uminv(SReg(3), VReg(3).s4);
  e.fmov(e.w0, SReg(3));
  e.cbz(e.w0, fix);
  e.L(done);
  if (result != dest_idx) {
    e.mov(VReg(dest_idx).b16, VReg(2).b16);
  }
  return true;
}

enum class VmxFpBinOp { Add, Sub, Mul, Div };

// Execute a VMX float32x4 binary operation with denormal flushing and PPC NaN
// propagation.  Result goes into dest_idx.
// Clobbers v0-v3, w0, w16, w17.
template <typename T1, typename T2>
inline void EmitVmxFpBinOp_V128(A64Emitter& e, int dest_idx, const T1& src1,
                                const T2& src2, VmxFpBinOp op) {
  EmitWithVmxFpcr(e, [&] {
    // hakuX-Boosted: a64_tight_sequences, on cores whose flush-to-zero mode
    // covers inputs (no software flushing, so the operands can be used
    // where they are): the operation straight from the operands' registers
    // into the destination, or into v2 when the destination is an operand.
    if (cvars::a64_tight_sequences &&
        e.IsFeatureEnabled(xe::arm64::kA64FZFlushesInputs)) {
      const int t1 = SrcVReg(e, src1, 0);
      const int t2 = SrcVReg(e, src2, 1);
      const int result = (dest_idx == t1 || dest_idx == t2) ? 2 : dest_idx;
      switch (op) {
        case VmxFpBinOp::Add:
          e.fadd(VReg(result).s4, VReg(t1).s4, VReg(t2).s4);
          break;
        case VmxFpBinOp::Sub:
          e.fsub(VReg(result).s4, VReg(t1).s4, VReg(t2).s4);
          break;
        case VmxFpBinOp::Mul:
          e.fmul(VReg(result).s4, VReg(t1).s4, VReg(t2).s4);
          break;
        case VmxFpBinOp::Div:
          e.fdiv(VReg(result).s4, VReg(t1).s4, VReg(t2).s4);
          break;
      }
      if (cvars::a64_vmx_nan_fixup) {
        const int srcs[2] = {t1, t2};
        // Two operands leave a scratch register free: cannot fail.
        EmitVmxNanFixupTight(e, result, srcs, 2);
      }
      if (result != dest_idx) {
        e.mov(VReg(dest_idx).b16, VReg(2).b16);
      }
      return;
    }
    // Flush input denormals → v0=s1, v1=s2.
    int s1, s2;
    PrepareVmxFpSources(e, src1, src2, s1, s2);

    // Hardware FP op → v2.
    switch (op) {
      case VmxFpBinOp::Add:
        e.fadd(VReg(2).s4, VReg(s1).s4, VReg(s2).s4);
        break;
      case VmxFpBinOp::Sub:
        e.fsub(VReg(2).s4, VReg(s1).s4, VReg(s2).s4);
        break;
      case VmxFpBinOp::Mul:
        e.fmul(VReg(2).s4, VReg(s1).s4, VReg(s2).s4);
        break;
      case VmxFpBinOp::Div:
        e.fdiv(VReg(2).s4, VReg(s1).s4, VReg(s2).s4);
        break;
    }

    // PPC NaN propagation fixup (fast-path skip when no NaN).
    // When disabled, NEON's IEEE default NaN propagation is kept as-is,
    // matching the x64 backend (which emits no fixup on these ops).
    if (cvars::a64_vmx_nan_fixup) {
      FixupVmxNan_V128(e);
    }

    // Flush output denormals. FPCR.FZ guarantees output flushing per the
    // ARM spec, so skip when FZ is known to also handle inputs (implying
    // the core fully supports FZ denormal handling).
    if (!e.IsFeatureEnabled(xe::arm64::kA64FZFlushesInputs)) {
      FlushDenormals_V128(e, 2, 0, 1);
    }

    // Move to dest.
    e.mov(VReg(dest_idx).b16, VReg(2).b16);
  });
}

}  // namespace a64
}  // namespace backend
}  // namespace cpu
}  // namespace xe

#endif  // XENIA_CPU_BACKEND_A64_A64_SEQ_UTIL_H_
