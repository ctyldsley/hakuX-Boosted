/**
 ******************************************************************************
 * hakuX-Boosted: switch statements (jump tables) as branches inside the     *
 * function.                                                                  *
 ******************************************************************************
 *
 * A switch compiles to a bounds check, a table read and `mtctr; bctr`. Upstream
 * translates every bctr as an indirect jump out of the function: the case it
 * lands on is looked up in the indirection table and, the first time, made
 * into a function of its own at that address. That costs a trip through the
 * dispatcher on every switch, and the made-up function's returns do not
 * match its frame (Fable II, 2026-12-04: 33,070 missed returns from one
 * switch in seven minutes, each one a stackpoint that is never given back).
 *
 * This file reads the targets the dispatch can produce, straight from the
 * title's own table, so the builder can branch to the cases as labels and
 * the scanner can keep the cases inside the function. The decoding does not
 * have to be right for the code to be: the builder only branches to a case
 * when CTR holds exactly that case's address, and anything else takes the
 * indirect jump as before (see PPCHIRBuilder::EmitJumpTable).
 *
 * Rather than matching the compiler's patterns one by one, the few
 * instructions between the bounds check and the bctr are run symbolically,
 * with the index as the only unknown, and the result is evaluated for each
 * index the bounds check lets through. That covers tables of addresses,
 * tables of byte or halfword offsets added to a base, and computed jumps
 * into a run of branch instructions, in any register allocation.
 */

#include "xenia/cpu/ppc/ppc_jump_table.h"

#include <algorithm>

#include "xenia/base/memory.h"
#include "xenia/memory.h"

DEFINE_bool(ppc_jump_tables, true,
            "Translate a switch statement's dispatch (a bounds check, a table "
            "read and bctr) as branches to the cases inside the function, for "
            "the targets read from the title's table; any other value of CTR "
            "takes the indirect jump as before. Off, every bctr is an indirect "
            "jump out of the function, as upstream does, and each case becomes "
            "a function of its own whose returns miss their frame (Fable II, "
            "2026-12-04). Takes effect for functions translated after it is "
            "set.",
            "CPU");
DEFINE_bool(ppc_jump_tables_extend_functions, true,
            "With ppc_jump_tables, the function scanner keeps a switch's cases "
            "inside the function instead of ending the function at the bctr, "
            "and steps over a table that sits right after the bctr instead of "
            "reading it as code. Off, a function ends at a bctr unless another "
            "branch reaches past it, as upstream does.",
            "CPU");

namespace xe {
namespace cpu {
namespace ppc {

namespace {

constexpr int kMaxWindow = 24;  // instructions from the bctr back to the compare
constexpr uint32_t kMaxEntries = 4096;
constexpr size_t kMaxNodes = 96;
constexpr uint32_t kBctr = 0x4E800420;

struct Node {
  enum Kind : uint8_t { kConst, kIndex, kAdd, kOr, kRotMask, kLoad, kSext };
  Kind kind = kConst;
  uint8_t size = 0;  // kLoad: bytes read; kSext: bytes extended from
  bool sign = false;  // kLoad: sign-extending (lha, lhax)
  uint8_t shift = 0;  // kRotMask: rotate left
  bool on_index = false;
  uint32_t imm = 0;  // kConst: the value; kRotMask: the mask
  int a = -1;
  int b = -1;
};

// The value of each register as an expression of the index, or -1 when it
// is unknown. Constant operands fold as the nodes are made.
class Graph {
 public:
  std::vector<Node> nodes;

  bool full() const { return nodes.size() >= kMaxNodes; }

  int Const(uint32_t value) {
    Node n;
    n.kind = Node::kConst;
    n.imm = value;
    return Push(n);
  }
  int Index() {
    Node n;
    n.kind = Node::kIndex;
    n.on_index = true;
    return Push(n);
  }
  int Add(int a, int b) {
    if (a < 0 || b < 0) return -1;
    if (IsConst(a) && IsConst(b)) return Const(nodes[a].imm + nodes[b].imm);
    return Binary(Node::kAdd, a, b);
  }
  int Or(int a, int b) {
    if (a < 0 || b < 0) return -1;
    if (IsConst(a) && IsConst(b)) return Const(nodes[a].imm | nodes[b].imm);
    return Binary(Node::kOr, a, b);
  }
  int RotMask(int a, uint32_t shift, uint32_t mask) {
    if (a < 0) return -1;
    if (IsConst(a)) return Const(Rotl(nodes[a].imm, shift) & mask);
    Node n;
    n.kind = Node::kRotMask;
    n.a = a;
    n.shift = uint8_t(shift);
    n.imm = mask;
    n.on_index = nodes[a].on_index;
    return Push(n);
  }
  int Sext(int a, uint8_t from_bytes) {
    if (a < 0) return -1;
    if (IsConst(a)) return Const(Extend(nodes[a].imm, from_bytes));
    Node n;
    n.kind = Node::kSext;
    n.a = a;
    n.size = from_bytes;
    n.on_index = nodes[a].on_index;
    return Push(n);
  }
  int Load(int address, uint8_t size, bool sign) {
    if (address < 0) return -1;
    Node n;
    n.kind = Node::kLoad;
    n.a = address;
    n.size = size;
    n.sign = sign;
    n.on_index = nodes[address].on_index;
    return Push(n);
  }

  static uint32_t Rotl(uint32_t v, uint32_t s) {
    s &= 31;
    return s ? (v << s) | (v >> (32 - s)) : v;
  }
  static uint32_t Extend(uint32_t v, uint8_t from_bytes) {
    return from_bytes == 1 ? uint32_t(int32_t(int8_t(v)))
                           : uint32_t(int32_t(int16_t(v)));
  }

 private:
  bool IsConst(int n) const { return nodes[n].kind == Node::kConst; }
  int Binary(Node::Kind kind, int a, int b) {
    Node n;
    n.kind = kind;
    n.a = a;
    n.b = b;
    n.on_index = nodes[a].on_index || nodes[b].on_index;
    return Push(n);
  }
  int Push(const Node& n) {
    if (full()) return -1;
    nodes.push_back(n);
    return int(nodes.size() - 1);
  }
};

class GuestReader {
 public:
  explicit GuestReader(Memory* memory) : memory_(memory) {}

  bool Readable(uint32_t address, uint32_t size) {
    const uint32_t last = address + size - 1;
    if (last < address) return false;  // wraps
    for (uint32_t page = address & ~0xFFFu;; page += 0x1000) {
      if (page != readable_page_) {
        auto heap = memory_->LookupHeap(page);
        uint32_t protect = 0;
        if (!heap || !heap->QueryProtect(page, &protect) ||
            !(protect & kMemoryProtectRead)) {
          return false;
        }
        readable_page_ = page;
      }
      if (page >= (last & ~0xFFFu)) break;
    }
    return true;
  }
  bool Read(uint32_t address, uint8_t size, uint32_t* out) {
    if (!Readable(address, size)) return false;
    const uint8_t* p = memory_->TranslateVirtual<const uint8_t*>(address);
    uint32_t v = 0;
    for (uint8_t k = 0; k < size; ++k) {
      v = (v << 8) | p[k];  // big-endian
    }
    *out = v;
    return true;
  }

 private:
  Memory* memory_;
  uint32_t readable_page_ = ~0u;
};

struct Evaluator {
  const std::vector<Node>& nodes;
  GuestReader& reader;
  uint32_t index = 0;
  bool ok = true;
  uint32_t table_lo = ~0u;
  uint32_t table_hi = 0;

  uint32_t Eval(int i) {
    const Node& n = nodes[i];
    switch (n.kind) {
      case Node::kConst:
        return n.imm;
      case Node::kIndex:
        return index;
      case Node::kAdd:
        return Eval(n.a) + Eval(n.b);
      case Node::kOr:
        return Eval(n.a) | Eval(n.b);
      case Node::kRotMask:
        return Graph::Rotl(Eval(n.a), n.shift) & n.imm;
      case Node::kSext:
        return Graph::Extend(Eval(n.a), n.size);
      case Node::kLoad: {
        const uint32_t address = Eval(n.a);
        uint32_t v = 0;
        if (!ok || !reader.Read(address, n.size, &v)) {
          ok = false;
          return 0;
        }
        if (nodes[n.a].on_index) {
          table_lo = std::min(table_lo, address);
          table_hi = std::max(table_hi, address + n.size);
        }
        return n.sign ? Graph::Extend(v, n.size) : v;
      }
    }
    ok = false;
    return 0;
  }
};

uint32_t RlwMask(uint32_t mb, uint32_t me) {
  const uint32_t from_mb = 0xFFFFFFFFu >> mb;
  const uint32_t to_me = 0xFFFFFFFFu << (31 - me);
  return mb <= me ? (from_mb & to_me) : (from_mb | to_me);
}

// Runs one instruction of the dispatch. False for any instruction a
// dispatch does not use: the sequence is then not one this file knows.
bool Step(uint32_t code, Graph& g, int (&reg)[32], int* ctr) {
  const uint32_t op = code >> 26;
  const uint32_t rd = (code >> 21) & 31;  // also rS
  const uint32_t ra = (code >> 16) & 31;
  const uint32_t rb = (code >> 11) & 31;
  const uint32_t simm = uint32_t(int32_t(int16_t(code & 0xFFFF)));
  auto base = [&](uint32_t r) { return r ? reg[r] : g.Const(0); };
  switch (op) {
    case 14:  // addi
      reg[rd] = g.Add(base(ra), g.Const(simm));
      return true;
    case 15:  // addis
      reg[rd] = g.Add(base(ra), g.Const(simm << 16));
      return true;
    case 24:  // ori rA, rS, UIMM
      reg[ra] = g.Or(reg[rd], g.Const(code & 0xFFFF));
      return true;
    case 21:  // rlwinm rA, rS, SH, MB, ME
      reg[ra] = g.RotMask(reg[rd], rb, RlwMask((code >> 6) & 31,
                                                (code >> 1) & 31));
      return true;
    case 32:  // lwz
    case 34:  // lbz
    case 40:  // lhz
    case 42:  // lha
      reg[rd] = g.Load(g.Add(base(ra), g.Const(simm)),
                       op == 32 ? 4 : op == 34 ? 1 : 2, op == 42);
      return true;
    case 31: {
      const uint32_t xo = (code >> 1) & 0x3FF;
      switch (xo) {
        case 266:  // add (not addo: its OE bit makes the field 778)
          reg[rd] = g.Add(reg[ra], reg[rb]);
          return true;
        case 23:   // lwzx
        case 87:   // lbzx
        case 279:  // lhzx
        case 343:  // lhax
          reg[rd] = g.Load(g.Add(base(ra), reg[rb]),
                           xo == 23 ? 4 : xo == 87 ? 1 : 2, xo == 343);
          return true;
        case 444:  // or rA, rS, rB (mr when rS == rB)
          reg[ra] = rd == rb ? reg[rd] : g.Or(reg[rd], reg[rb]);
          return true;
        case 954:  // extsb
          reg[ra] = g.Sext(reg[rd], 1);
          return true;
        case 922:  // extsh
          reg[ra] = g.Sext(reg[rd], 2);
          return true;
        case 467: {  // mtspr
          const uint32_t spr = ((code >> 16) & 31) | (((code >> 11) & 31) << 5);
          if (spr != 9) return false;  // only CTR
          *ctr = reg[rd];
          return true;
        }
        default:
          return false;
      }
    }
    default:
      return false;
  }
}

}  // namespace

bool DecodeJumpTable(Memory* memory, uint32_t bctr_address,
                     uint32_t min_target, uint32_t max_target,
                     JumpTable* out) {
  if (!memory || bctr_address < 4 * (kMaxWindow + 1)) return false;
  GuestReader reader(memory);
  uint32_t code = 0;
  if (!reader.Read(bctr_address, 4, &code) || code != kBctr) return false;

  // Back from the bctr: dispatch instructions, the bounds check's branch,
  // then its compare. Only dispatch instructions may come between.
  bool have_branch = false;
  uint32_t bo = 0, bi = 0;
  int index_reg = -1;
  uint32_t count = 0;
  uint32_t window_start = 0;
  for (int n = 1; n <= kMaxWindow; ++n) {
    const uint32_t address = bctr_address - 4 * n;
    if (!reader.Read(address, 4, &code)) return false;
    const uint32_t op = code >> 26;
    if (op == 16) {  // bc
      if (have_branch || (code & 3)) return false;  // a second one, AA or LK
      have_branch = true;
      bo = (code >> 21) & 31;
      bi = (code >> 16) & 31;
      continue;
    }
    if (have_branch && (op == 10 || op == 11)) {  // cmpli, cmpi
      if (((code >> 23) & 7) != (bi >> 2)) return false;  // another field
      if (code & (1u << 21)) return false;  // L=1: a 64-bit compare
      const int32_t imm = op == 10 ? int32_t(code & 0xFFFF)
                                   : int32_t(int16_t(code & 0xFFFF));
      const bool if_true = (bo & 0x1C) == 0x0C;
      const bool if_false = (bo & 0x1C) == 0x04;
      if (if_true && (bi & 3) == 1) {  // bgt: indices up to imm go on
        if (imm < 0) return false;
        count = uint32_t(imm) + 1;
      } else if (if_false && (bi & 3) == 0) {  // bge: indices below imm
        if (imm <= 0) return false;
        count = uint32_t(imm);
      } else {
        return false;
      }
      index_reg = int((code >> 16) & 31);
      window_start = address + 4;
      break;
    }
    // A dispatch instruction, or not a dispatch: checked when run below.
  }
  if (index_reg < 0 || count == 0 || count > kMaxEntries) return false;

  Graph g;
  int reg[32];
  std::fill(std::begin(reg), std::end(reg), -1);
  reg[index_reg] = g.Index();
  int ctr = -1;
  for (uint32_t address = window_start; address < bctr_address;
       address += 4) {
    reader.Read(address, 4, &code);  // read above already
    if ((code >> 26) == 16) continue;  // the bounds check
    if (!Step(code, g, reg, &ctr)) return false;
  }
  if (ctr < 0 || !g.nodes[ctr].on_index) return false;

  Evaluator e{g.nodes, reader};
  out->targets.clear();
  out->targets.reserve(count);
  for (uint32_t index = 0; index < count; ++index) {
    e.index = index;
    const uint32_t target = e.Eval(ctr);
    if (!e.ok || (target & 3) || target < min_target || target > max_target) {
      return false;
    }
    out->targets.push_back(target);
  }
  if (e.table_lo < e.table_hi) {
    out->table_address = e.table_lo;
    out->table_end = e.table_hi;
  } else {
    out->table_address = 0;
    out->table_end = 0;
  }
  return true;
}

uint32_t JumpTableSkipTo(uint32_t bctr_address, const JumpTable& table) {
  if (table.table_address != bctr_address + 4 ||
      table.table_end <= table.table_address) {
    return 0;
  }
  return (table.table_end + 3) & ~3u;
}

}  // namespace ppc
}  // namespace cpu
}  // namespace xe
