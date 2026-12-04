/**
 ******************************************************************************
 * hakuX-Boosted: switch statements (jump tables) as branches inside the     *
 * function. See ppc_jump_table.cc.                                           *
 ******************************************************************************
 */

#ifndef XENIA_CPU_PPC_PPC_JUMP_TABLE_H_
#define XENIA_CPU_PPC_PPC_JUMP_TABLE_H_

#include <cstdint>
#include <vector>

#include "xenia/base/cvar.h"

DECLARE_bool(ppc_jump_tables);
DECLARE_bool(ppc_jump_tables_extend_functions);

namespace xe {
class Memory;
namespace cpu {
namespace ppc {

// How far after its bctr a switch's case may lie.
constexpr uint32_t kJumpTableReach = 0x10000;

struct JumpTable {
  // The bytes the targets were read from, when they depend on the index (a
  // table of addresses or of offsets). Both 0 when the targets are computed
  // without a load (a table of branch instructions).
  uint32_t table_address = 0;
  uint32_t table_end = 0;  // one past the last byte read
  // The target of each index, from 0.
  std::vector<uint32_t> targets;
};

// Decodes the switch dispatch that ends in the bctr at |bctr_address|: a
// bounds check (cmplwi or cmpwi, then bgt or bge on that field), then only
// address arithmetic and loads into mtctr. Every target must be
// word-aligned and within [min_target, max_target]. False, with |out|
// unspecified, when the code is not such a dispatch.
bool DecodeJumpTable(Memory* memory, uint32_t bctr_address,
                     uint32_t min_target, uint32_t max_target,
                     JumpTable* out);

// The table is data: when it sits right after its bctr, the address the
// code resumes at (the end of the table rounded up to a whole instruction).
// 0 otherwise.
uint32_t JumpTableSkipTo(uint32_t bctr_address, const JumpTable& table);

}  // namespace ppc
}  // namespace cpu
}  // namespace xe

#endif  // XENIA_CPU_PPC_PPC_JUMP_TABLE_H_
