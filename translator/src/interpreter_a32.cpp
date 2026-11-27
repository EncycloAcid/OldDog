// SPDX-License-Identifier: Apache-2.0
//
// ARMv7-A A32 ("ARM state") interpreter. Encodings follow the ARM Architecture
// Reference Manual (ARMv7-A/R), section A5. Thumb, VFP and Advanced SIMD (NEON)
// are recognised and reported as not yet implemented.

#include <cinttypes>
#include <cstdio>
#include <string>

#include "interpreter.h"
#include "syscalls.h"

namespace olddog {
namespace {

inline uint32_t bits(uint32_t v, int hi, int lo) { return (v >> lo) & ((2u << (hi - lo)) - 1); }
inline bool bit(uint32_t v, int b) { return (v >> b) & 1; }
inline uint32_t ror32(uint32_t v, uint32_t r) {
  r &= 31;
  return r ? (v >> r) | (v << (32 - r)) : v;
}
inline int32_t sext(uint32_t v, int width) {
  uint32_t m = 1u << (width - 1);
  v &= (width == 32) ? ~0u : ((1u << width) - 1);
  return int32_t((v ^ m) - m);
}

struct AddResult {
  uint32_t r;
  bool c, v;
};
inline AddResult add_with_carry(uint32_t x, uint32_t y, bool carry_in) {
  uint64_t u = uint64_t(x) + y + carry_in;
  int64_t s = int64_t(int32_t(x)) + int32_t(y) + carry_in;
  uint32_t r = uint32_t(u);
  return {r, (u >> 32) != 0, int64_t(int32_t(r)) != s};
}

enum ShiftType { LSL = 0, LSR = 1, ASR = 2, ROR = 3, RRX = 4 };

struct Shifted {
  uint32_t v;
  bool c;
};
// Shift by an arbitrary amount (register-specified shifts use amount 0..255).
inline Shifted shift_c(uint32_t val, int type, uint32_t amt, bool carry_in) {
  if (type == RRX) return {(uint32_t(carry_in) << 31) | (val >> 1), bool(val & 1)};
  if (amt == 0) return {val, carry_in};
  switch (type) {
    case LSL:
      if (amt < 32) return {val << amt, bool((val >> (32 - amt)) & 1)};
      return {0, amt == 32 ? bool(val & 1) : false};
    case LSR:
      if (amt < 32) return {val >> amt, bool((val >> (amt - 1)) & 1)};
      return {0, amt == 32 ? bool(val >> 31) : false};
    case ASR:
      if (amt < 32) return {uint32_t(int32_t(val) >> amt), bool((val >> (amt - 1)) & 1)};
      return {(val >> 31) ? ~0u : 0u, bool(val >> 31)};
    default: {  // ROR
      uint32_t a = amt & 31;
      if (a == 0) return {val, bool(val >> 31)};
      return {ror32(val, a), bool((val >> (a - 1)) & 1)};
    }
  }
}
// Shift encoded as type + imm5 (DecodeImmShift).
inline Shifted shift_imm(uint32_t val, uint32_t type, uint32_t imm5, bool carry_in) {
  if (type == LSL) return shift_c(val, LSL, imm5, carry_in);
  if (type == ROR) return imm5 ? shift_c(val, ROR, imm5, carry_in) : shift_c(val, RRX, 1, carry_in);
  return shift_c(val, int(type), imm5 ? imm5 : 32, carry_in);  // LSR/ASR #0 mean #32
}

int32_t signed_sat(int64_t v, int n, bool* sat) {
  int64_t hi = (int64_t(1) << (n - 1)) - 1, lo = -(int64_t(1) << (n - 1));
  if (v > hi) { *sat = true; return int32_t(hi); }
  if (v < lo) { *sat = true; return int32_t(lo); }
  return int32_t(v);
}
uint32_t unsigned_sat(int64_t v, int n, bool* sat) {
  int64_t hi = (int64_t(1) << n) - 1;
  if (v > hi) { *sat = true; return uint32_t(hi); }
  if (v < 0) { *sat = true; return 0; }
  return uint32_t(v);
}

class A32 {
 public:
  explicit A32(Process& p) : p_(p), cpu_(p.cpu), mem_(p.mem) {}

  void execute() {
    pc_ = cpu_.r[15];
    if (cpu_.thumb) {
      return undefined(0, "Thumb code (Thumb-2 decoder is the next milestone)");
    }
    if (pc_ & 3) return unsupported("misaligned ARM-state PC");
    const uint32_t ins = mem_.read<uint32_t>(pc_);
    branched_ = false;

    const uint32_t cond = ins >> 28;
    if (cond == 0xf) {
      unconditional(ins);
    } else if (condition_passed(cond)) {
      dispatch(ins);
    }
    if (!branched_ && p_.running()) cpu_.r[15] = pc_ + 4;
    ++p_.instructions;
  }

 private:
  Process& p_;
  Cpu& cpu_;
  GuestMemory& mem_;
  uint32_t pc_ = 0;
  bool branched_ = false;

  // ---- register access ---------------------------------------------------
  uint32_t R(uint32_t i) const { return i == 15 ? pc_ + 8 : cpu_.r[i]; }
  void branch(uint32_t target) {  // B/BL: stay in ARM state
    cpu_.r[15] = target & ~3u;
    branched_ = true;
  }
  void branch_interworking(uint32_t target) {  // BX semantics
    cpu_.thumb = target & 1;
    cpu_.r[15] = cpu_.thumb ? target & ~1u : target & ~3u;
    branched_ = true;
  }
  // ARMv7 ARM-state writes to PC from ALU ops and loads both interwork.
  void W(uint32_t i, uint32_t v) {
    if (i == 15)
      branch_interworking(v);
    else
      cpu_.r[i] = v;
  }
  void set_nz(uint32_t r) {
    cpu_.n = r >> 31;
    cpu_.z = r == 0;
  }

  bool condition_passed(uint32_t cond) const {
    const Cpu& c = cpu_;
    switch (cond) {
      case 0x0: return c.z;
      case 0x1: return !c.z;
      case 0x2: return c.c;
      case 0x3: return !c.c;
      case 0x4: return c.n;
      case 0x5: return !c.n;
      case 0x6: return c.v;
      case 0x7: return !c.v;
      case 0x8: return c.c && !c.z;
      case 0x9: return !c.c || c.z;
      case 0xa: return c.n == c.v;
      case 0xb: return c.n != c.v;
      case 0xc: return !c.z && c.n == c.v;
      case 0xd: return c.z || c.n != c.v;
      default: return true;
    }
  }

  // ---- stop helpers --------------------------------------------------------
  std::string where(uint32_t ins) const {
    char buf[64];
    std::snprintf(buf, sizeof buf, " at pc=0x%08" PRIx32 " (encoding 0x%08" PRIx32 ")", pc_, ins);
    return buf;
  }
  void undefined(uint32_t ins, const char* what = "unknown instruction") {
    p_.halt(StopReason::kUndefined, std::string("undefined: ") + what + where(ins));
  }
  void unsupported(const char* what, uint32_t ins = 0) {
    p_.halt(StopReason::kUnsupported, std::string("unsupported: ") + what + where(ins));
  }

  // ---- top-level decode (ARM ARM A5.1) -------------------------------------
  void dispatch(uint32_t ins) {
    switch (bits(ins, 27, 25)) {
      case 0: return group_000(ins);
      case 1: return group_001(ins);
      case 2: return load_store(ins, ins & 0xfff);
      case 3:
        if (bit(ins, 4)) return media(ins);
        return load_store(ins, shift_imm(R(ins & 0xf), bits(ins, 6, 5), bits(ins, 11, 7), cpu_.c).v);
      case 4: return load_store_multiple(ins);
      case 5: {
        if (bit(ins, 24)) cpu_.r[14] = pc_ + 4;
        return branch(pc_ + 8 + (uint32_t(sext(ins & 0xffffff, 24)) << 2));
      }
      case 6: return undefined(ins, "VFP/NEON load/store (VFP is planned)");
      default:
        if (bit(ins, 24)) return supervisor_call(ins);
        return coprocessor(ins);
    }
  }

  void group_000(uint32_t ins) {
    if ((ins & 0x90) == 0x90) {  // bits 7 and 4 set
      if (bits(ins, 6, 5) == 0) return bit(ins, 24) ? synchronization(ins) : multiply(ins);
      return extra_load_store(ins);
    }
    if ((ins & 0x01900000) == 0x01000000) {  // op1 = 10xx0
      if (bit(ins, 7)) return halfword_multiply(ins);
      return miscellaneous(ins);
    }
    const uint32_t rm = R(ins & 0xf);
    Shifted s = bit(ins, 4) ? shift_c(rm, bits(ins, 6, 5), R(bits(ins, 11, 8)) & 0xff, cpu_.c)
                            : shift_imm(rm, bits(ins, 6, 5), bits(ins, 11, 7), cpu_.c);
    data_processing(ins, s.v, s.c);
  }

  void group_001(uint32_t ins) {
    if ((ins & 0x01900000) == 0x01000000) {  // op1 = 10xx0
      const uint32_t rd = bits(ins, 15, 12);
      const uint32_t imm16 = bits(ins, 19, 16) << 12 | (ins & 0xfff);
      switch (bits(ins, 22, 21)) {
        case 0: cpu_.r[rd] = imm16; return;                                     // MOVW
        case 2: cpu_.r[rd] = (cpu_.r[rd] & 0xffff) | imm16 << 16; return;       // MOVT
        default: {
          if (bit(ins, 22)) return unsupported("MSR SPSR", ins);
          const uint32_t mask = bits(ins, 19, 16);
          if (mask == 0) return;  // hints: NOP, YIELD, WFE, WFI, SEV, DBG
          return write_apsr(ror32(ins & 0xff, bits(ins, 11, 8) * 2), mask);
        }
      }
    }
    const uint32_t rot = bits(ins, 11, 8) * 2;
    const uint32_t imm = ror32(ins & 0xff, rot);
    data_processing(ins, imm, rot ? bool(imm >> 31) : cpu_.c);
  }

  void write_apsr(uint32_t v, uint32_t mask) {
    if (mask & 8) {
      cpu_.n = bit(v, 31);
      cpu_.z = bit(v, 30);
      cpu_.c = bit(v, 29);
      cpu_.v = bit(v, 28);
      cpu_.q = bit(v, 27);
    }
    if (mask & 4) cpu_.ge = bits(v, 19, 16);
    // Control/extension fields are privileged; user-mode writes are ignored.
  }

  void data_processing(uint32_t ins, uint32_t op2, bool shifter_carry) {
    const uint32_t opc = bits(ins, 24, 21);
    const bool s = bit(ins, 20);
    const uint32_t rd = bits(ins, 15, 12);
    const uint32_t a = R(bits(ins, 19, 16));
    uint32_t res = 0;
    bool c = cpu_.c, v = cpu_.v, write = true;
    auto arith = [&](AddResult r) {
      res = r.r;
      c = r.c;
      v = r.v;
    };
    switch (opc) {
      case 0x0: res = a & op2; c = shifter_carry; break;               // AND
      case 0x1: res = a ^ op2; c = shifter_carry; break;               // EOR
      case 0x2: arith(add_with_carry(a, ~op2, true)); break;           // SUB
      case 0x3: arith(add_with_carry(op2, ~a, true)); break;           // RSB
      case 0x4: arith(add_with_carry(a, op2, false)); break;           // ADD
      case 0x5: arith(add_with_carry(a, op2, cpu_.c)); break;          // ADC
      case 0x6: arith(add_with_carry(a, ~op2, cpu_.c)); break;         // SBC
      case 0x7: arith(add_with_carry(op2, ~a, cpu_.c)); break;         // RSC
      case 0x8: res = a & op2; c = shifter_carry; write = false; break;  // TST
      case 0x9: res = a ^ op2; c = shifter_carry; write = false; break;  // TEQ
      case 0xa: arith(add_with_carry(a, ~op2, true)); write = false; break;   // CMP
      case 0xb: arith(add_with_carry(a, op2, false)); write = false; break;   // CMN
      case 0xc: res = a | op2; c = shifter_carry; break;               // ORR
      case 0xd: res = op2; c = shifter_carry; break;                   // MOV (and shifts)
      case 0xe: res = a & ~op2; c = shifter_carry; break;              // BIC
      default: res = ~op2; c = shifter_carry; break;                   // MVN
    }
    if (write && rd == 15 && s) return unsupported("exception return (SUBS PC, LR)", ins);
    if (write) W(rd, res);
    if (s) {
      set_nz(res);
      cpu_.c = c;
      cpu_.v = v;
    }
  }

  void miscellaneous(uint32_t ins) {
    const uint32_t op = bits(ins, 22, 21), op2 = bits(ins, 6, 4);
    const uint32_t rd = bits(ins, 15, 12), rm = ins & 0xf;
    switch (op2) {
      case 0:
        if (op == 0) { cpu_.r[rd] = cpu_.apsr(); return; }                     // MRS APSR
        if (op == 1) return write_apsr(R(rm), bits(ins, 19, 16));              // MSR APSR
        return unsupported("MRS/MSR SPSR", ins);
      case 1:
        if (op == 1) return branch_interworking(R(rm));                       // BX
        if (op == 3) {                                                        // CLZ
          uint32_t v = R(rm);
          cpu_.r[rd] = v ? uint32_t(__builtin_clz(v)) : 32;
          return;
        }
        break;
      case 2:
        if (op == 1) return branch_interworking(R(rm));                       // BXJ acts as BX
        break;
      case 3:
        if (op == 1) {                                                        // BLX (register)
          uint32_t target = R(rm);
          cpu_.r[14] = pc_ + 4;
          return branch_interworking(target);
        }
        break;
      case 5: return saturating_add_sub(ins);
      case 7:
        if (op == 1) return p_.halt(StopReason::kUnsupported, "guest hit BKPT" + where(ins));
        break;
    }
    undefined(ins);
  }

  void saturating_add_sub(uint32_t ins) {  // QADD, QSUB, QDADD, QDSUB
    const uint32_t op = bits(ins, 22, 21);
    int64_t n = int32_t(R(bits(ins, 19, 16))), m = int32_t(R(ins & 0xf));
    bool sat = false;
    if (op & 2) n = signed_sat(2 * n, 32, &sat);
    int64_t r = (op & 1) ? m - n : m + n;
    cpu_.r[bits(ins, 15, 12)] = uint32_t(signed_sat(r, 32, &sat));
    if (sat) cpu_.q = true;
  }

  void multiply(uint32_t ins) {
    const bool s = bit(ins, 20);
    const uint32_t hi = bits(ins, 19, 16), lo = bits(ins, 15, 12);
    const uint32_t m = R(bits(ins, 11, 8)), n = R(ins & 0xf);
    switch (bits(ins, 23, 21)) {
      case 0: {  // MUL
        uint32_t r = n * m;
        cpu_.r[hi] = r;
        if (s) set_nz(r);
        return;
      }
      case 1: {  // MLA
        uint32_t r = n * m + R(lo);
        cpu_.r[hi] = r;
        if (s) set_nz(r);
        return;
      }
      case 2: {  // UMAAL
        uint64_t r = uint64_t(n) * m + R(hi) + R(lo);
        cpu_.r[lo] = uint32_t(r);
        cpu_.r[hi] = uint32_t(r >> 32);
        return;
      }
      case 3:  // MLS
        cpu_.r[hi] = R(lo) - n * m;
        return;
      default: {  // UMULL, UMLAL, SMULL, SMLAL
        const uint32_t op = bits(ins, 23, 21);
        uint64_t r = (op & 2) ? uint64_t(int64_t(int32_t(n)) * int32_t(m)) : uint64_t(n) * m;
        if (op & 1) r += uint64_t(R(hi)) << 32 | R(lo);
        cpu_.r[lo] = uint32_t(r);
        cpu_.r[hi] = uint32_t(r >> 32);
        if (s) {
          cpu_.n = r >> 63;
          cpu_.z = r == 0;
        }
        return;
      }
    }
  }

  void halfword_multiply(uint32_t ins) {  // SMLAxy, SMLAWy, SMULWy, SMLALxy, SMULxy
    const uint32_t rd = bits(ins, 19, 16), ra = bits(ins, 15, 12);
    const uint32_t m = R(bits(ins, 11, 8)), n = R(ins & 0xf);
    const bool x = bit(ins, 5), y = bit(ins, 6);
    const int64_t n16 = int16_t(x ? n >> 16 : n);
    const int64_t m16 = int16_t(y ? m >> 16 : m);
    bool sat = false;
    switch (bits(ins, 22, 21)) {
      case 0: {  // SMLAxy
        int64_t r = n16 * m16 + int32_t(R(ra));
        cpu_.r[rd] = uint32_t(r);
        if (r != int32_t(r)) cpu_.q = true;
        return;
      }
      case 1: {
        int64_t wy = int16_t(y ? m >> 16 : m);
        int64_t prod = (int64_t(int32_t(n)) * wy) >> 16;
        if (!x) {  // SMLAWy
          int64_t r = prod + int32_t(R(ra));
          cpu_.r[rd] = uint32_t(r);
          if (r != int32_t(r)) cpu_.q = true;
        } else {   // SMULWy
          cpu_.r[rd] = uint32_t(prod);
        }
        return;
      }
      case 2: {  // SMLALxy
        uint64_t acc = uint64_t(R(rd)) << 32 | R(ra);
        acc += uint64_t(n16 * m16);
        cpu_.r[ra] = uint32_t(acc);
        cpu_.r[rd] = uint32_t(acc >> 32);
        return;
      }
      default:  // SMULxy
        cpu_.r[rd] = uint32_t(n16 * m16);
        (void)sat;
        return;
    }
  }

  void synchronization(uint32_t ins) {
    const uint32_t rn = bits(ins, 19, 16), rt = bits(ins, 15, 12), rt2 = ins & 0xf;
    const uint32_t addr = R(rn);
    if (!bit(ins, 23)) {  // SWP / SWPB (deprecated but still in old binaries)
      if (bit(ins, 22)) {
        uint8_t old = mem_.read<uint8_t>(addr);
        mem_.write<uint8_t>(addr, uint8_t(R(rt2)));
        cpu_.r[rt] = old;
      } else {
        uint32_t old = mem_.read<uint32_t>(addr);
        mem_.write<uint32_t>(addr, R(rt2));
        cpu_.r[rt] = old;
      }
      return;
    }
    // LDREX/STREX family. Single guest thread for now, so a local monitor is
    // exact. Multi-threaded guests will map these onto host LDXR/STXR or CAS.
    const bool load = bit(ins, 20);
    const uint32_t size_op = bits(ins, 22, 21);  // 0 word, 1 doubleword, 2 byte, 3 halfword
    if (load) {
      switch (size_op) {
        case 0: cpu_.r[rt] = mem_.read<uint32_t>(addr); break;
        case 1:
          cpu_.r[rt] = mem_.read<uint32_t>(addr);
          cpu_.r[rt + 1] = mem_.read<uint32_t>(addr + 4);
          break;
        case 2: cpu_.r[rt] = mem_.read<uint8_t>(addr); break;
        default: cpu_.r[rt] = mem_.read<uint16_t>(addr); break;
      }
      cpu_.excl_valid = true;
      cpu_.excl_addr = addr;
      return;
    }
    const uint32_t rd = rt;  // status register for STREX
    if (!cpu_.excl_valid || cpu_.excl_addr != addr) {
      cpu_.excl_valid = false;
      cpu_.r[rd] = 1;
      return;
    }
    switch (size_op) {
      case 0: mem_.write<uint32_t>(addr, R(rt2)); break;
      case 1:
        mem_.write<uint32_t>(addr, R(rt2));
        mem_.write<uint32_t>(addr + 4, R(rt2 + 1));
        break;
      case 2: mem_.write<uint8_t>(addr, uint8_t(R(rt2))); break;
      default: mem_.write<uint16_t>(addr, uint16_t(R(rt2))); break;
    }
    cpu_.excl_valid = false;
    cpu_.r[rd] = 0;
  }

  void extra_load_store(uint32_t ins) {  // LDRH/STRH/LDRSB/LDRSH/LDRD/STRD
    const bool p = bit(ins, 24), u = bit(ins, 23), imm = bit(ins, 22), w = bit(ins, 21), l = bit(ins, 20);
    const uint32_t rn = bits(ins, 19, 16), rt = bits(ins, 15, 12), op2 = bits(ins, 6, 5);
    const uint32_t off = imm ? (bits(ins, 11, 8) << 4 | (ins & 0xf)) : R(ins & 0xf);
    const uint32_t base = R(rn);
    const uint32_t offset_addr = u ? base + off : base - off;
    const uint32_t addr = p ? offset_addr : base;
    const bool wb = !p || w;

    uint32_t v0 = 0, v1 = 0;
    bool is_load = false, pair = false;
    if (op2 == 1) {
      if (l) { v0 = mem_.read<uint16_t>(addr); is_load = true; }
      else mem_.write<uint16_t>(addr, uint16_t(R(rt)));
    } else if (op2 == 2) {
      if (l) { v0 = uint32_t(int32_t(int8_t(mem_.read<uint8_t>(addr)))); is_load = true; }
      else { v0 = mem_.read<uint32_t>(addr); v1 = mem_.read<uint32_t>(addr + 4); is_load = pair = true; }  // LDRD
    } else {
      if (l) { v0 = uint32_t(int32_t(int16_t(mem_.read<uint16_t>(addr)))); is_load = true; }
      else { mem_.write<uint32_t>(addr, R(rt)); mem_.write<uint32_t>(addr + 4, R(rt + 1)); }  // STRD
    }
    if (wb && rn != 15) cpu_.r[rn] = offset_addr;
    if (is_load) {
      W(rt, v0);
      if (pair) W(rt + 1, v1);
    }
  }

  void load_store(uint32_t ins, uint32_t off) {  // LDR/STR/LDRB/STRB (+T variants)
    const bool p = bit(ins, 24), u = bit(ins, 23), byte = bit(ins, 22), w = bit(ins, 21), l = bit(ins, 20);
    const uint32_t rn = bits(ins, 19, 16), rt = bits(ins, 15, 12);
    const uint32_t base = R(rn);
    const uint32_t offset_addr = u ? base + off : base - off;
    const uint32_t addr = p ? offset_addr : base;
    const bool wb = !p || w;
    if (l) {
      uint32_t v = byte ? mem_.read<uint8_t>(addr) : mem_.read<uint32_t>(addr);
      if (wb && rn != 15) cpu_.r[rn] = offset_addr;
      W(rt, v);
    } else {
      uint32_t v = R(rt);
      if (byte)
        mem_.write<uint8_t>(addr, uint8_t(v));
      else
        mem_.write<uint32_t>(addr, v);
      if (wb && rn != 15) cpu_.r[rn] = offset_addr;
    }
  }

  void load_store_multiple(uint32_t ins) {  // LDM/STM, PUSH/POP
    const bool p = bit(ins, 24), u = bit(ins, 23), w = bit(ins, 21), l = bit(ins, 20);
    if (bit(ins, 22)) return unsupported("LDM/STM with user-bank/exception-return (S bit)", ins);
    const uint32_t rn = bits(ins, 19, 16), list = ins & 0xffff;
    const uint32_t count = uint32_t(__builtin_popcount(list));
    const uint32_t base = R(rn);
    uint32_t addr = u ? (p ? base + 4 : base) : (p ? base - 4 * count : base - 4 * count + 4);
    const uint32_t new_base = u ? base + 4 * count : base - 4 * count;
    if (l) {
      uint32_t vals[16];
      for (uint32_t i = 0, a = addr; i < 16; ++i)
        if (list & (1u << i)) { vals[i] = mem_.read<uint32_t>(a); a += 4; }
      if (w) cpu_.r[rn] = new_base;
      for (uint32_t i = 0; i < 16; ++i)
        if (list & (1u << i)) W(i, vals[i]);  // a loaded base overrides writeback
    } else {
      for (uint32_t i = 0; i < 16; ++i)
        if (list & (1u << i)) { mem_.write<uint32_t>(addr, R(i)); addr += 4; }
      if (w) cpu_.r[rn] = new_base;
    }
  }

  void media(uint32_t ins) {
    const uint32_t op1 = bits(ins, 24, 20), op2 = bits(ins, 7, 5);
    const uint32_t rd = bits(ins, 15, 12), rn_f = bits(ins, 19, 16), rm_f = ins & 0xf;

    if (op1 == 0x1f && op2 == 7) return undefined(ins, "UDF (permanently undefined)");

    // Packing, unpacking, saturation and reversal (A5.4.3)
    if ((op1 & 0x18) == 0x08) {
      if (op1 == 0x08 && (op2 & 1) == 0) {  // PKHBT / PKHTB
        const bool tb = bit(ins, 6);
        uint32_t m = shift_imm(R(rm_f), tb ? ASR : LSL, bits(ins, 11, 7), cpu_.c).v;
        uint32_t n = R(rn_f);
        cpu_.r[rd] = tb ? (n & 0xffff0000) | (m & 0xffff) : (m & 0xffff0000) | (n & 0xffff);
        return;
      }
      if (op1 == 0x08 && op2 == 5) {  // SEL
        uint32_t n = R(rn_f), m = R(rm_f), r = 0;
        for (int i = 0; i < 4; ++i) r |= ((cpu_.ge >> i) & 1 ? n : m) & (0xffu << (8 * i));
        cpu_.r[rd] = r;
        return;
      }
      if ((op2 & 1) == 0 && ((op1 & 0x1e) == 0x0a || (op1 & 0x1e) == 0x0e)) {  // SSAT / USAT
        const bool unsigned_ = (op1 & 0x1e) == 0x0e;
        const uint32_t sat_imm = bits(ins, 20, 16);
        const bool asr = bit(ins, 6);
        uint32_t v = shift_imm(R(rm_f), asr ? ASR : LSL, bits(ins, 11, 7), cpu_.c).v;
        bool sat = false;
        cpu_.r[rd] = unsigned_ ? unsigned_sat(int32_t(v), int(sat_imm), &sat)
                               : uint32_t(signed_sat(int32_t(v), int(sat_imm) + 1, &sat));
        if (sat) cpu_.q = true;
        return;
      }
      if (op2 == 3) {  // extend (optionally add): SXTAB16 SXTAB SXTAH UXTAB16 UXTAB UXTAH
        uint32_t m = ror32(R(rm_f), bits(ins, 11, 10) * 8);
        uint32_t add = rn_f == 15 ? 0 : R(rn_f);
        switch (op1) {
          case 0x08: {  // SXTB16 / SXTAB16
            uint32_t lo = (add + uint32_t(int32_t(int8_t(m)))) & 0xffff;
            uint32_t hi = ((add >> 16) + uint32_t(int32_t(int8_t(m >> 16)))) & 0xffff;
            cpu_.r[rd] = hi << 16 | lo;
            return;
          }
          case 0x0a: cpu_.r[rd] = add + uint32_t(int32_t(int8_t(m))); return;
          case 0x0b: cpu_.r[rd] = add + uint32_t(int32_t(int16_t(m))); return;
          case 0x0c: {  // UXTB16 / UXTAB16
            uint32_t lo = (add + (m & 0xff)) & 0xffff;
            uint32_t hi = ((add >> 16) + ((m >> 16) & 0xff)) & 0xffff;
            cpu_.r[rd] = hi << 16 | lo;
            return;
          }
          case 0x0e: cpu_.r[rd] = add + (m & 0xff); return;
          case 0x0f: cpu_.r[rd] = add + (m & 0xffff); return;
        }
      }
      const uint32_t m = R(rm_f);
      if (op1 == 0x0b && op2 == 1) { cpu_.r[rd] = __builtin_bswap32(m); return; }              // REV
      if (op1 == 0x0b && op2 == 5) {                                                          // REV16
        cpu_.r[rd] = ((m & 0x00ff00ff) << 8) | ((m & 0xff00ff00) >> 8);
        return;
      }
      if (op1 == 0x0f && op2 == 1) {                                                          // RBIT
        uint32_t r = 0;
        for (int i = 0; i < 32; ++i) r |= ((m >> i) & 1) << (31 - i);
        cpu_.r[rd] = r;
        return;
      }
      if (op1 == 0x0f && op2 == 5) {                                                          // REVSH
        cpu_.r[rd] = uint32_t(int32_t(int16_t(((m & 0xff) << 8) | ((m >> 8) & 0xff))));
        return;
      }
      return undefined(ins, "packing/saturation variant");
    }

    // Signed multiplies and divide (A5.4.4). Here Rd is bits 19:16.
    if ((op1 & 0x18) == 0x10) {
      const uint32_t d = rn_f, a = rd;
      const uint32_t n = R(rm_f), m = R(bits(ins, 11, 8));
      if (op1 == 0x11 && op2 == 0) {  // SDIV
        int32_t sn = int32_t(n), sm = int32_t(m);
        cpu_.r[d] = sm == 0 ? 0 : (sn == INT32_MIN && sm == -1) ? uint32_t(INT32_MIN) : uint32_t(sn / sm);
        return;
      }
      if (op1 == 0x13 && op2 == 0) {  // UDIV
        cpu_.r[d] = m == 0 ? 0 : n / m;
        return;
      }
      if (op1 == 0x15 && (op2 & 6) != 2 && (op2 & 6) != 4) {  // SMMUL/SMMLA/SMMLS
        const bool round = bit(ins, 5);
        int64_t prod = int64_t(int32_t(n)) * int32_t(m);
        int64_t acc = (a == 15) ? 0 : int64_t(uint64_t(R(a)) << 32);
        int64_t r = (op2 & 6) == 6 ? acc - prod : acc + prod;
        if (round) r += 0x80000000;
        cpu_.r[d] = uint32_t(uint64_t(r) >> 32);
        return;
      }
      if (op1 == 0x10 && (op2 & 4) == 0) {  // SMLAD/SMUAD/SMLSD/SMUSD
        uint32_t mm = bit(ins, 5) ? ror32(m, 16) : m;
        int64_t p1 = int64_t(int16_t(n)) * int16_t(mm);
        int64_t p2 = int64_t(int16_t(n >> 16)) * int16_t(mm >> 16);
        int64_t r = (op2 & 2) ? p1 - p2 : p1 + p2;
        if (a != 15) r += int32_t(R(a));
        cpu_.r[d] = uint32_t(r);
        if (r != int32_t(r)) cpu_.q = true;
        return;
      }
      return undefined(ins, "signed multiply variant");
    }

    if (op1 == 0x18 && op2 == 0) {  // USAD8 / USADA8 (Rd = 19:16, Ra = 15:12)
      uint32_t n = R(rm_f), m = R(bits(ins, 11, 8)), sum = 0;
      for (int i = 0; i < 4; ++i) {
        int x = int((n >> (8 * i)) & 0xff), y = int((m >> (8 * i)) & 0xff);
        sum += uint32_t(x > y ? x - y : y - x);
      }
      cpu_.r[rn_f] = sum + (rd == 15 ? 0 : R(rd));
      return;
    }
    if ((op1 & 0x1e) == 0x1a && (op2 & 3) == 2) {  // SBFX
      uint32_t lsb = bits(ins, 11, 7), width = bits(ins, 20, 16) + 1;
      cpu_.r[rd] = uint32_t(sext(R(rm_f) >> lsb, int(width)));
      return;
    }
    if ((op1 & 0x1e) == 0x1e && (op2 & 3) == 2) {  // UBFX
      uint32_t lsb = bits(ins, 11, 7), width = bits(ins, 20, 16) + 1;
      uint32_t v = R(rm_f) >> lsb;
      cpu_.r[rd] = width == 32 ? v : v & ((1u << width) - 1);
      return;
    }
    if ((op1 & 0x1e) == 0x1c && (op2 & 3) == 0) {  // BFI / BFC
      uint32_t lsb = bits(ins, 11, 7), msb = bits(ins, 20, 16);
      if (msb < lsb) return undefined(ins, "BFI/BFC with msb < lsb");
      uint32_t width = msb - lsb + 1;
      uint32_t mask = (width == 32 ? ~0u : ((1u << width) - 1)) << lsb;
      uint32_t src = rm_f == 15 ? 0 : R(rm_f) << lsb;
      cpu_.r[rd] = (cpu_.r[rd] & ~mask) | (src & mask);
      return;
    }
    if ((op1 & 0x18) == 0x00) return undefined(ins, "parallel add/subtract (UADD8 etc.)");
    undefined(ins);
  }

  void coprocessor(uint32_t ins) {
    const uint32_t cp = bits(ins, 11, 8);
    if ((cp & 0xe) == 0xa) return undefined(ins, "VFP instruction (VFP is planned)");
    if (cp == 15 && bit(ins, 4)) {  // MRC/MCR p15: only the user thread-ID registers
      const uint32_t opc1 = bits(ins, 23, 21), crn = bits(ins, 19, 16), crm = ins & 0xf, opc2 = bits(ins, 7, 5);
      const uint32_t rt = bits(ins, 15, 12);
      if (opc1 == 0 && crn == 13 && crm == 0 && (opc2 == 2 || opc2 == 3) && rt != 15) {
        uint32_t& reg = opc2 == 3 ? cpu_.tpidruro : cpu_.tpidrurw;
        if (bit(ins, 20))
          cpu_.r[rt] = reg;
        else if (opc2 == 2)
          reg = R(rt);  // TPIDRURO is read-only from user mode
        return;
      }
      return unsupported("system register access via p15", ins);
    }
    undefined(ins, "coprocessor instruction");
  }

  void supervisor_call(uint32_t ins) {
    (void)ins;
    // The syscall sees the post-instruction PC, as on real hardware.
    cpu_.r[15] = pc_ + 4;
    branched_ = true;
    handle_syscall(p_);
  }

  void unconditional(uint32_t ins) {
    if ((ins & 0x0e000000) == 0x0a000000) {  // BLX (immediate): always switches to Thumb
      uint32_t target = pc_ + 8 + (uint32_t(sext(ins & 0xffffff, 24)) << 2) + (bit(ins, 24) << 1);
      cpu_.r[14] = pc_ + 4;
      return branch_interworking(target | 1);
    }
    if ((ins & 0xffffff00) == 0xf57ff000) {  // CLREX, DSB, DMB, ISB
      if (bits(ins, 7, 4) == 1) cpu_.excl_valid = false;
      return;
    }
    if (bits(ins, 27, 26) == 1 && bits(ins, 21, 20) == 1 && bits(ins, 15, 12) == 0xf) return;  // PLD/PLDW/PLI
    if (bits(ins, 27, 25) == 1) return undefined(ins, "NEON data-processing (NEON is planned)");
    if (bits(ins, 27, 24) == 4 && !bit(ins, 20)) return undefined(ins, "NEON element/structure load/store (NEON is planned)");
    undefined(ins, "unconditional-space instruction");
  }
};

}  // namespace

bool step(Process& p) {
  if (!p.running()) return false;
  A32(p).execute();
  return p.running();
}

void run(Process& p) {
  A32 cpu(p);
  while (p.running()) cpu.execute();
}

}  // namespace olddog
