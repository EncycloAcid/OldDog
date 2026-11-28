// SPDX-License-Identifier: Apache-2.0
//
// ARMv7-A user-mode interpreter: A32 ("ARM state") and T32 ("Thumb-2").
//
// Encodings follow the ARM Architecture Reference Manual (ARMv7-A/R): A32 in
// chapter A5, T32 in chapter A6. Both decoders feed the same semantic helpers
// (alu, loads/stores, multiplies, media ops), so an instruction behaves
// identically whichever encoding reached it. VFP and Advanced SIMD (NEON) live
// in simd.cpp; the Thumb decoder rewrites their encodings into A32 form first.

#include <cinttypes>
#include <csetjmp>
#include <cstring>
#include <cstdio>
#include <string>

#include "interpreter.h"
#include "simd.h"
#include "syscalls.h"

namespace olddog {
namespace {

// ---- bit utilities ---------------------------------------------------------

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

// ThumbExpandImm_C: the T32 "modified immediate" constant.
inline Shifted thumb_expand_imm(uint32_t imm12, bool carry_in) {
  if ((imm12 >> 10) == 0) {
    uint32_t i8 = imm12 & 0xff;
    switch ((imm12 >> 8) & 3) {
      case 0: return {i8, carry_in};
      case 1: return {i8 << 16 | i8, carry_in};
      case 2: return {i8 << 24 | i8 << 8, carry_in};
      default: return {i8 * 0x01010101u, carry_in};
    }
  }
  uint32_t v = ror32(0x80 | (imm12 & 0x7f), imm12 >> 7);
  return {v, bool(v >> 31)};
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

// ---- pure data operations shared by both instruction sets -------------------

uint32_t rbit32(uint32_t m) {
  uint32_t r = 0;
  for (int i = 0; i < 32; ++i) r |= ((m >> i) & 1) << (31 - i);
  return r;
}
uint32_t rev16(uint32_t m) { return ((m & 0x00ff00ff) << 8) | ((m & 0xff00ff00) >> 8); }
uint32_t revsh(uint32_t m) { return uint32_t(int32_t(int16_t(((m & 0xff) << 8) | ((m >> 8) & 0xff)))); }
uint32_t clz32(uint32_t v) { return v ? uint32_t(__builtin_clz(v)) : 32; }

enum class Extend { SXTB, SXTH, UXTB, UXTH, SXTB16, UXTB16 };
uint32_t extend_add(Extend kind, uint32_t add, uint32_t m) {
  switch (kind) {
    case Extend::SXTB: return add + uint32_t(int32_t(int8_t(m)));
    case Extend::SXTH: return add + uint32_t(int32_t(int16_t(m)));
    case Extend::UXTB: return add + (m & 0xff);
    case Extend::UXTH: return add + (m & 0xffff);
    case Extend::SXTB16: {
      uint32_t lo = (add + uint32_t(int32_t(int8_t(m)))) & 0xffff;
      uint32_t hi = ((add >> 16) + uint32_t(int32_t(int8_t(m >> 16)))) & 0xffff;
      return hi << 16 | lo;
    }
    default: {
      uint32_t lo = (add + (m & 0xff)) & 0xffff;
      uint32_t hi = ((add >> 16) + ((m >> 16) & 0xff)) & 0xffff;
      return hi << 16 | lo;
    }
  }
}
uint32_t sdiv32(uint32_t n, uint32_t m) {
  int32_t sn = int32_t(n), sm = int32_t(m);
  if (sm == 0) return 0;  // ARM defines division by zero as 0
  if (sn == INT32_MIN && sm == -1) return uint32_t(INT32_MIN);
  return uint32_t(sn / sm);
}
uint32_t udiv32(uint32_t n, uint32_t m) { return m ? n / m : 0; }
uint32_t ubfx(uint32_t v, uint32_t lsb, uint32_t width) {
  v >>= lsb;
  return width >= 32 ? v : v & ((1u << width) - 1);
}
uint32_t sbfx(uint32_t v, uint32_t lsb, uint32_t width) { return uint32_t(sext(v >> lsb, int(width))); }
uint32_t usad8(uint32_t n, uint32_t m) {
  uint32_t sum = 0;
  for (int i = 0; i < 4; ++i) {
    int x = int((n >> (8 * i)) & 0xff), y = int((m >> (8 * i)) & 0xff);
    sum += uint32_t(x > y ? x - y : y - x);
  }
  return sum;
}

// ---- the executor -------------------------------------------------------------

class Exec {
 public:
  explicit Exec(Process& p) : p_(p), cpu_(p.cpu), mem_(p.mem) {}

  void execute() {
    pc_ = cpu_.r[15];
    branched_ = false;
    if (cpu_.thumb)
      thumb();
    else
      arm();
    ++p_.instructions;
  }

 private:
  Process& p_;
  Cpu& cpu_;
  GuestMemory& mem_;
  uint32_t pc_ = 0;    // address of the current instruction
  uint32_t pcv_ = 0;   // value read from r15: pc+8 (ARM) or pc+4 (Thumb)
  uint32_t next_ = 0;  // address of the following instruction
  uint32_t ins_ = 0;   // current encoding, for error messages
  bool branched_ = false;
  bool in_it_ = false;

  // ---- registers and PC writes -------------------------------------------
  uint32_t R(uint32_t i) const { return i == 15 ? pcv_ : cpu_.r[i]; }
  uint32_t pc_aligned() const { return pcv_ & ~3u; }  // Align(PC, 4)
  void branch(uint32_t target) {  // BranchWritePC: stays in the current state
    cpu_.r[15] = cpu_.thumb ? target & ~1u : target & ~3u;
    branched_ = true;
  }
  void branch_interworking(uint32_t target) {  // BXWritePC
    cpu_.thumb = target & 1;
    cpu_.r[15] = cpu_.thumb ? target & ~1u : target & ~3u;
    branched_ = true;
  }
  // ALUWritePC interworks in ARM state but not in Thumb state (ARMv7).
  void write_alu(uint32_t rd, uint32_t v) {
    if (rd != 15)
      cpu_.r[rd] = v;
    else if (cpu_.thumb)
      branch(v);
    else
      branch_interworking(v);
  }
  // LoadWritePC always interworks.
  void write_load(uint32_t rt, uint32_t v) {
    if (rt == 15)
      branch_interworking(v);
    else
      cpu_.r[rt] = v;
  }
  void set_nz(uint32_t r) {
    cpu_.n = r >> 31;
    cpu_.z = r == 0;
  }
  void set_nzcv(AddResult r) {
    set_nz(r.r);
    cpu_.c = r.c;
    cpu_.v = r.v;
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
  std::string where() const {
    char buf[96];
    std::snprintf(buf, sizeof buf, " at pc=0x%08" PRIx32 " (%s encoding 0x%08" PRIx32 ")", pc_,
                  cpu_.thumb ? "Thumb" : "ARM", ins_);
    return buf;
  }
  void undefined(const char* what = "unknown instruction") {
    p_.halt(StopReason::kUndefined, std::string("undefined: ") + what + where());
  }
  void unsupported(const char* what) {
    p_.halt(StopReason::kUnsupported, std::string("unsupported: ") + what + where());
  }

  // ==== shared semantics ======================================================

  // Data-processing operation, using the A32 opcode numbering.
  void alu(uint32_t opc, bool s, uint32_t rd, uint32_t a, uint32_t op2, bool shifter_carry) {
    uint32_t res = 0;
    bool c = cpu_.c, v = cpu_.v, write = true;
    auto arith = [&](AddResult r) {
      res = r.r;
      c = r.c;
      v = r.v;
    };
    switch (opc) {
      case 0x0: res = a & op2; c = shifter_carry; break;                         // AND
      case 0x1: res = a ^ op2; c = shifter_carry; break;                         // EOR
      case 0x2: arith(add_with_carry(a, ~op2, true)); break;                     // SUB
      case 0x3: arith(add_with_carry(op2, ~a, true)); break;                     // RSB
      case 0x4: arith(add_with_carry(a, op2, false)); break;                     // ADD
      case 0x5: arith(add_with_carry(a, op2, cpu_.c)); break;                    // ADC
      case 0x6: arith(add_with_carry(a, ~op2, cpu_.c)); break;                   // SBC
      case 0x7: arith(add_with_carry(op2, ~a, cpu_.c)); break;                   // RSC
      case 0x8: res = a & op2; c = shifter_carry; write = false; break;          // TST
      case 0x9: res = a ^ op2; c = shifter_carry; write = false; break;          // TEQ
      case 0xa: arith(add_with_carry(a, ~op2, true)); write = false; break;      // CMP
      case 0xb: arith(add_with_carry(a, op2, false)); write = false; break;      // CMN
      case 0xc: res = a | op2; c = shifter_carry; break;                         // ORR
      case 0xd: res = op2; c = shifter_carry; break;                             // MOV
      case 0xe: res = a & ~op2; c = shifter_carry; break;                        // BIC
      default: res = ~op2; c = shifter_carry; break;                             // MVN
    }
    if (write && rd == 15 && s) return unsupported("exception return (SUBS PC, LR)");
    if (write) write_alu(rd, res);
    if (s) {
      set_nz(res);
      cpu_.c = c;
      cpu_.v = v;
    }
  }

  // Shift instructions (LSL/LSR/ASR/ROR) as standalone operations.
  void shift_op(uint32_t rd, uint32_t value, int type, uint32_t amount, bool s) {
    Shifted r = shift_c(value, type, amount, cpu_.c);
    cpu_.r[rd] = r.v;
    if (s) {
      set_nz(r.v);
      cpu_.c = r.c;
    }
  }

  uint32_t load(uint32_t addr, int size, bool sign) {
    switch (size) {
      case 1: return sign ? uint32_t(int32_t(int8_t(mem_.read<uint8_t>(addr)))) : mem_.read<uint8_t>(addr);
      case 2: return sign ? uint32_t(int32_t(int16_t(mem_.read<uint16_t>(addr)))) : mem_.read<uint16_t>(addr);
      default: return mem_.read<uint32_t>(addr);
    }
  }
  void store(uint32_t addr, int size, uint32_t v) {
    switch (size) {
      case 1: mem_.write<uint8_t>(addr, uint8_t(v)); break;
      case 2: mem_.write<uint16_t>(addr, uint16_t(v)); break;
      default: mem_.write<uint32_t>(addr, v); break;
    }
  }

  void ldm_stm(uint32_t rn, uint32_t list, bool increment, bool before, bool wb, bool is_load) {
    const uint32_t count = uint32_t(__builtin_popcount(list));
    const uint32_t base = R(rn);
    uint32_t addr = increment ? (before ? base + 4 : base) : (before ? base - 4 * count : base - 4 * count + 4);
    const uint32_t new_base = increment ? base + 4 * count : base - 4 * count;
    if (is_load) {
      uint32_t vals[16];
      for (uint32_t i = 0, a = addr; i < 16; ++i)
        if (list & (1u << i)) { vals[i] = mem_.read<uint32_t>(a); a += 4; }
      if (wb) cpu_.r[rn] = new_base;
      for (uint32_t i = 0; i < 16; ++i)
        if (list & (1u << i)) write_load(i, vals[i]);  // a loaded base overrides writeback
    } else {
      for (uint32_t i = 0; i < 16; ++i)
        if (list & (1u << i)) { mem_.write<uint32_t>(addr, R(i)); addr += 4; }
      if (wb) cpu_.r[rn] = new_base;
    }
  }

  // Exclusive monitor. STREX is a host compare-and-swap against the value
  // LDREX observed, so it stays atomic when guest threads run in parallel
  // (the usual emulator approach; the ABA case is harmless for lock code).
  void load_exclusive(uint32_t addr, int size, uint32_t rt, uint32_t rt2) {
    uint8_t* h = mem_.host(addr);
    uint64_t v;
    switch (size) {
      case 1: v = __atomic_load_n(h, __ATOMIC_SEQ_CST); break;
      case 2: v = __atomic_load_n(reinterpret_cast<uint16_t*>(h), __ATOMIC_SEQ_CST); break;
      case 4: v = __atomic_load_n(reinterpret_cast<uint32_t*>(h), __ATOMIC_SEQ_CST); break;
      default: v = __atomic_load_n(reinterpret_cast<uint64_t*>(h), __ATOMIC_SEQ_CST); break;
    }
    if (size == 8) {
      cpu_.r[rt] = uint32_t(v);
      cpu_.r[rt2] = uint32_t(v >> 32);
    } else {
      cpu_.r[rt] = uint32_t(v);
    }
    cpu_.excl_valid = true;
    cpu_.excl_addr = addr;
    cpu_.excl_value = v;
  }
  void store_exclusive(uint32_t addr, int size, uint32_t rd, uint32_t v0, uint32_t v1) {
    if (!cpu_.excl_valid || cpu_.excl_addr != addr) {
      cpu_.excl_valid = false;
      cpu_.r[rd] = 1;
      return;
    }
    uint8_t* h = mem_.host(addr);
    bool ok;
    switch (size) {
      case 1: {
        uint8_t e = uint8_t(cpu_.excl_value);
        ok = __atomic_compare_exchange_n(h, &e, uint8_t(v0), false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        break;
      }
      case 2: {
        uint16_t e = uint16_t(cpu_.excl_value);
        ok = __atomic_compare_exchange_n(reinterpret_cast<uint16_t*>(h), &e, uint16_t(v0), false, __ATOMIC_SEQ_CST,
                                         __ATOMIC_SEQ_CST);
        break;
      }
      case 4: {
        uint32_t e = uint32_t(cpu_.excl_value);
        ok = __atomic_compare_exchange_n(reinterpret_cast<uint32_t*>(h), &e, v0, false, __ATOMIC_SEQ_CST,
                                         __ATOMIC_SEQ_CST);
        break;
      }
      default: {
        uint64_t e = cpu_.excl_value;
        ok = __atomic_compare_exchange_n(reinterpret_cast<uint64_t*>(h), &e, uint64_t(v1) << 32 | v0, false,
                                         __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
        break;
      }
    }
    cpu_.excl_valid = false;
    cpu_.r[rd] = ok ? 0 : 1;
  }

  void write_apsr(uint32_t v, uint32_t mask) {  // mask bit 3: NZCVQ, bit 2: GE
    if (mask & 8) {
      cpu_.n = bit(v, 31);
      cpu_.z = bit(v, 30);
      cpu_.c = bit(v, 29);
      cpu_.v = bit(v, 28);
      cpu_.q = bit(v, 27);
    }
    if (mask & 4) cpu_.ge = bits(v, 19, 16);
  }

  void long_multiply(bool is_signed, bool accumulate, uint32_t rdlo, uint32_t rdhi, uint32_t n, uint32_t m,
                     bool s) {
    uint64_t r = is_signed ? uint64_t(int64_t(int32_t(n)) * int32_t(m)) : uint64_t(n) * m;
    if (accumulate) r += uint64_t(R(rdhi)) << 32 | R(rdlo);
    cpu_.r[rdlo] = uint32_t(r);
    cpu_.r[rdhi] = uint32_t(r >> 32);
    if (s) {
      cpu_.n = r >> 63;
      cpu_.z = r == 0;
    }
  }
  void umaal(uint32_t rdlo, uint32_t rdhi, uint32_t n, uint32_t m) {
    uint64_t r = uint64_t(n) * m + R(rdhi) + R(rdlo);
    cpu_.r[rdlo] = uint32_t(r);
    cpu_.r[rdhi] = uint32_t(r >> 32);
  }
  uint32_t ssat(uint32_t v, int n) {
    bool sat = false;
    uint32_t r = uint32_t(signed_sat(int32_t(v), n, &sat));
    if (sat) cpu_.q = true;
    return r;
  }
  uint32_t usat(uint32_t v, int n) {
    bool sat = false;
    uint32_t r = unsigned_sat(int32_t(v), n, &sat);
    if (sat) cpu_.q = true;
    return r;
  }
  // QADD/QSUB/QDADD/QDSUB: result = m (+|-) (doubled ? sat(2n) : n), saturated.
  uint32_t qaddsub(uint32_t m, uint32_t n, bool doubled, bool subtract) {
    bool sat = false;
    int64_t nn = int32_t(n);
    if (doubled) nn = signed_sat(2 * nn, 32, &sat);
    int64_t r = subtract ? int64_t(int32_t(m)) - nn : int64_t(int32_t(m)) + nn;
    uint32_t out = uint32_t(signed_sat(r, 32, &sat));
    if (sat) cpu_.q = true;
    return out;
  }
  uint32_t sel(uint32_t n, uint32_t m) const {
    uint32_t r = 0;
    for (int i = 0; i < 4; ++i) r |= ((cpu_.ge >> i) & 1 ? n : m) & (0xffu << (8 * i));
    return r;
  }
  // SMLAxy/SMULxy: 16x16 (+32).
  uint32_t smla_xy(uint32_t n, uint32_t m, bool n_top, bool m_top, bool acc, uint32_t a) {
    int64_t r = int64_t(int16_t(n_top ? n >> 16 : n)) * int16_t(m_top ? m >> 16 : m);
    if (acc) {
      r += int32_t(a);
      if (r != int32_t(r)) cpu_.q = true;
    }
    return uint32_t(r);
  }
  // SMLAWy/SMULWy: (32x16) >> 16 (+32).
  uint32_t smlaw_y(uint32_t n, uint32_t m, bool m_top, bool acc, uint32_t a) {
    int64_t r = (int64_t(int32_t(n)) * int16_t(m_top ? m >> 16 : m)) >> 16;
    if (acc) {
      r += int32_t(a);
      if (r != int32_t(r)) cpu_.q = true;
    }
    return uint32_t(r);
  }
  void smlal_xy(uint32_t rdlo, uint32_t rdhi, uint32_t n, uint32_t m, bool n_top, bool m_top) {
    uint64_t acc = uint64_t(R(rdhi)) << 32 | R(rdlo);
    acc += uint64_t(int64_t(int16_t(n_top ? n >> 16 : n)) * int16_t(m_top ? m >> 16 : m));
    cpu_.r[rdlo] = uint32_t(acc);
    cpu_.r[rdhi] = uint32_t(acc >> 32);
  }
  // SMLAD/SMUAD/SMLSD/SMUSD: dual 16x16, sum or difference (+32).
  uint32_t dual16(uint32_t n, uint32_t m, bool swap, bool subtract, bool acc, uint32_t a) {
    uint32_t mm = swap ? ror32(m, 16) : m;
    int64_t p1 = int64_t(int16_t(n)) * int16_t(mm);
    int64_t p2 = int64_t(int16_t(n >> 16)) * int16_t(mm >> 16);
    int64_t r = subtract ? p1 - p2 : p1 + p2;
    if (acc) r += int32_t(a);
    if (r != int32_t(r)) cpu_.q = true;
    return uint32_t(r);
  }
  // SMMUL/SMMLA/SMMLS: most significant word of a 32x32 product.
  uint32_t smmul(uint32_t n, uint32_t m, bool acc, uint32_t a, bool subtract, bool round) {
    int64_t prod = int64_t(int32_t(n)) * int32_t(m);
    int64_t base = acc ? int64_t(uint64_t(a) << 32) : 0;
    int64_t r = subtract ? base - prod : base + prod;
    if (round) r += 0x80000000;
    return uint32_t(uint64_t(r) >> 32);
  }
  uint32_t bfi(uint32_t dst, uint32_t src, uint32_t lsb, uint32_t msb) {
    uint32_t width = msb - lsb + 1;
    uint32_t mask = (width >= 32 ? ~0u : ((1u << width) - 1)) << lsb;
    return (dst & ~mask) | ((src << lsb) & mask);
  }

  void simd(SimdResult r) {
    if (r.status == SimdStatus::kUndefined) undefined(r.what);
    else if (r.status == SimdStatus::kUnsupported) unsupported(r.what);
  }

  void supervisor_call() {
    // The syscall sees the post-instruction PC, as on real hardware.
    cpu_.r[15] = next_;
    branched_ = true;
    // `svc #0xd0xxxx` (ARM state) is a call to a host service, not the kernel.
    if (!cpu_.thumb && (ins_ & 0x00ff0000) == 0x00d00000 && p_.shared->thunk_handler) {
      p_.shared->thunk_handler(p_, ins_ & 0xffff);
      return;
    }
    handle_syscall(p_);
  }

  // ==== A32 ===================================================================

  void arm() {
    if (pc_ & 3) return unsupported("misaligned ARM-state PC");
    const uint32_t ins = mem_.read<uint32_t>(pc_);
    ins_ = ins;
    pcv_ = pc_ + 8;
    next_ = pc_ + 4;
    const uint32_t cond = ins >> 28;
    if (cond == 0xf)
      arm_unconditional(ins);
    else if (condition_passed(cond))
      arm_dispatch(ins);
    if (!branched_ && p_.running()) cpu_.r[15] = next_;
  }

  void arm_dispatch(uint32_t ins) {
    switch (bits(ins, 27, 25)) {
      case 0: return arm_group_000(ins);
      case 1: return arm_group_001(ins);
      case 2: return arm_load_store(ins, ins & 0xfff);
      case 3:
        if (bit(ins, 4)) return arm_media(ins);
        return arm_load_store(ins, shift_imm(R(ins & 0xf), bits(ins, 6, 5), bits(ins, 11, 7), cpu_.c).v);
      case 4:
        if (bit(ins, 22)) return unsupported("LDM/STM with user-bank/exception-return (S bit)");
        return ldm_stm(bits(ins, 19, 16), ins & 0xffff, bit(ins, 23), bit(ins, 24), bit(ins, 21), bit(ins, 20));
      case 5:
        if (bit(ins, 24)) cpu_.r[14] = next_;
        return branch(pcv_ + (uint32_t(sext(ins & 0xffffff, 24)) << 2));
      case 6: return simd(exec_vfp(p_, ins, pcv_));  // VLDR/VSTR/VLDM/VSTM, 64-bit VMOV
      default:
        if (bit(ins, 24)) return supervisor_call();
        return arm_coprocessor(ins);
    }
  }

  void arm_group_000(uint32_t ins) {
    if ((ins & 0x90) == 0x90) {  // bits 7 and 4 set
      if (bits(ins, 6, 5) == 0) return bit(ins, 24) ? arm_synchronization(ins) : arm_multiply(ins);
      return arm_extra_load_store(ins);
    }
    if ((ins & 0x01900000) == 0x01000000) {  // op1 = 10xx0
      if (bit(ins, 7)) return arm_halfword_multiply(ins);
      return arm_miscellaneous(ins);
    }
    const uint32_t rm = R(ins & 0xf);
    Shifted s = bit(ins, 4) ? shift_c(rm, int(bits(ins, 6, 5)), R(bits(ins, 11, 8)) & 0xff, cpu_.c)
                            : shift_imm(rm, bits(ins, 6, 5), bits(ins, 11, 7), cpu_.c);
    alu(bits(ins, 24, 21), bit(ins, 20), bits(ins, 15, 12), R(bits(ins, 19, 16)), s.v, s.c);
  }

  void arm_group_001(uint32_t ins) {
    if ((ins & 0x01900000) == 0x01000000) {  // op1 = 10xx0
      const uint32_t rd = bits(ins, 15, 12);
      const uint32_t imm16 = bits(ins, 19, 16) << 12 | (ins & 0xfff);
      switch (bits(ins, 22, 21)) {
        case 0: cpu_.r[rd] = imm16; return;                                // MOVW
        case 2: cpu_.r[rd] = (cpu_.r[rd] & 0xffff) | imm16 << 16; return;  // MOVT
        default: {
          if (bit(ins, 22)) return unsupported("MSR SPSR");
          const uint32_t mask = bits(ins, 19, 16);
          if (mask == 0) return;  // hints: NOP, YIELD, WFE, WFI, SEV, DBG
          return write_apsr(ror32(ins & 0xff, bits(ins, 11, 8) * 2), mask);
        }
      }
    }
    const uint32_t rot = bits(ins, 11, 8) * 2;
    const uint32_t imm = ror32(ins & 0xff, rot);
    alu(bits(ins, 24, 21), bit(ins, 20), bits(ins, 15, 12), R(bits(ins, 19, 16)), imm, rot ? bool(imm >> 31) : cpu_.c);
  }

  void arm_miscellaneous(uint32_t ins) {
    const uint32_t op = bits(ins, 22, 21), op2 = bits(ins, 6, 4);
    const uint32_t rd = bits(ins, 15, 12), rm = ins & 0xf;
    switch (op2) {
      case 0:
        if (op == 0) { cpu_.r[rd] = cpu_.apsr(); return; }         // MRS APSR
        if (op == 1) return write_apsr(R(rm), bits(ins, 19, 16));  // MSR APSR
        return unsupported("MRS/MSR SPSR");
      case 1:
        if (op == 1) return branch_interworking(R(rm));  // BX
        if (op == 3) { cpu_.r[rd] = clz32(R(rm)); return; }  // CLZ
        break;
      case 2:
        if (op == 1) return branch_interworking(R(rm));  // BXJ acts as BX
        break;
      case 3:
        if (op == 1) {  // BLX (register)
          uint32_t target = R(rm);
          cpu_.r[14] = next_;
          return branch_interworking(target);
        }
        break;
      case 5:  // QADD 00, QSUB 01, QDADD 10, QDSUB 11
        cpu_.r[rd] = qaddsub(R(rm), R(bits(ins, 19, 16)), op & 2, op & 1);
        return;
      case 7:
        if (op == 1) return p_.halt(StopReason::kUnsupported, "guest hit BKPT" + where());
        break;
    }
    undefined();
  }

  void arm_multiply(uint32_t ins) {
    const bool s = bit(ins, 20);
    const uint32_t hi = bits(ins, 19, 16), lo = bits(ins, 15, 12);
    const uint32_t m = R(bits(ins, 11, 8)), n = R(ins & 0xf);
    switch (bits(ins, 23, 21)) {
      case 0: case 1: {  // MUL, MLA
        uint32_t r = n * m + (bit(ins, 21) ? R(lo) : 0);
        cpu_.r[hi] = r;
        if (s) set_nz(r);
        return;
      }
      case 2: return umaal(lo, hi, n, m);
      case 3: cpu_.r[hi] = R(lo) - n * m; return;  // MLS
      default: return long_multiply(bit(ins, 22), bit(ins, 21), lo, hi, n, m, s);  // [US]MULL, [US]MLAL
    }
  }

  void arm_halfword_multiply(uint32_t ins) {
    const uint32_t rd = bits(ins, 19, 16), ra = bits(ins, 15, 12);
    const uint32_t m = R(bits(ins, 11, 8)), n = R(ins & 0xf);
    const bool x = bit(ins, 5), y = bit(ins, 6);
    switch (bits(ins, 22, 21)) {
      case 0: cpu_.r[rd] = smla_xy(n, m, x, y, true, R(ra)); return;   // SMLAxy
      case 1: cpu_.r[rd] = smlaw_y(n, m, y, !x, R(ra)); return;        // SMLAWy (x=0) / SMULWy (x=1)
      case 2: return smlal_xy(ra, rd, n, m, x, y);                     // SMLALxy
      default: cpu_.r[rd] = smla_xy(n, m, x, y, false, 0); return;     // SMULxy
    }
  }

  void arm_synchronization(uint32_t ins) {
    const uint32_t rn = bits(ins, 19, 16), rt = bits(ins, 15, 12), rt2 = ins & 0xf;
    const uint32_t addr = R(rn);
    if (!bit(ins, 23)) {  // SWP / SWPB (deprecated, but present in old binaries): atomic
      uint8_t* h = mem_.host(addr);
      if (bit(ins, 22))
        cpu_.r[rt] = __atomic_exchange_n(h, uint8_t(R(rt2)), __ATOMIC_SEQ_CST);
      else
        cpu_.r[rt] = __atomic_exchange_n(reinterpret_cast<uint32_t*>(h), R(rt2), __ATOMIC_SEQ_CST);
      return;
    }
    static const int kSize[4] = {4, 8, 1, 2};  // word, doubleword, byte, halfword
    const int size = kSize[bits(ins, 22, 21)];
    if (bit(ins, 20))
      load_exclusive(addr, size, rt, rt + 1);
    else
      store_exclusive(addr, size, rt, R(rt2), size == 8 ? R(rt2 + 1) : 0);
  }

  void arm_extra_load_store(uint32_t ins) {  // LDRH/STRH/LDRSB/LDRSH/LDRD/STRD
    const bool p = bit(ins, 24), u = bit(ins, 23), imm = bit(ins, 22), w = bit(ins, 21), l = bit(ins, 20);
    const uint32_t rn = bits(ins, 19, 16), rt = bits(ins, 15, 12), op2 = bits(ins, 6, 5);
    const uint32_t off = imm ? (bits(ins, 11, 8) << 4 | (ins & 0xf)) : R(ins & 0xf);
    const uint32_t base = R(rn);
    const uint32_t offset_addr = u ? base + off : base - off;
    const uint32_t addr = p ? offset_addr : base;
    const bool wb = (!p || w) && rn != 15;

    if (op2 == 1 && !l) {  // STRH
      store(addr, 2, R(rt));
      if (wb) cpu_.r[rn] = offset_addr;
      return;
    }
    if (!l) {  // op2 2: LDRD, op2 3: STRD
      if (op2 == 2) {
        uint32_t v0 = mem_.read<uint32_t>(addr), v1 = mem_.read<uint32_t>(addr + 4);
        if (wb) cpu_.r[rn] = offset_addr;
        cpu_.r[rt] = v0;
        cpu_.r[rt + 1] = v1;
      } else {
        mem_.write<uint32_t>(addr, R(rt));
        mem_.write<uint32_t>(addr + 4, R(rt + 1));
        if (wb) cpu_.r[rn] = offset_addr;
      }
      return;
    }
    // LDRH (1), LDRSB (2), LDRSH (3)
    uint32_t v = load(addr, op2 == 2 ? 1 : 2, op2 != 1);
    if (wb) cpu_.r[rn] = offset_addr;
    write_load(rt, v);
  }

  void arm_load_store(uint32_t ins, uint32_t off) {  // LDR/STR/LDRB/STRB (+T variants)
    const bool p = bit(ins, 24), u = bit(ins, 23), byte = bit(ins, 22), w = bit(ins, 21), l = bit(ins, 20);
    const uint32_t rn = bits(ins, 19, 16), rt = bits(ins, 15, 12);
    const uint32_t base = R(rn);
    const uint32_t offset_addr = u ? base + off : base - off;
    const uint32_t addr = p ? offset_addr : base;
    const bool wb = (!p || w) && rn != 15;
    const int size = byte ? 1 : 4;
    if (l) {
      uint32_t v = load(addr, size, false);
      if (wb) cpu_.r[rn] = offset_addr;
      write_load(rt, v);
    } else {
      store(addr, size, R(rt));
      if (wb) cpu_.r[rn] = offset_addr;
    }
  }

  void arm_media(uint32_t ins) {
    const uint32_t op1 = bits(ins, 24, 20), op2 = bits(ins, 7, 5);
    const uint32_t rd = bits(ins, 15, 12), rn_f = bits(ins, 19, 16), rm_f = ins & 0xf;

    if (op1 == 0x1f && op2 == 7) return undefined("UDF (permanently undefined)");

    // Packing, unpacking, saturation and reversal (A5.4.3)
    if ((op1 & 0x18) == 0x08) {
      if (op1 == 0x08 && (op2 & 1) == 0) {  // PKHBT / PKHTB
        const bool tb = bit(ins, 6);
        uint32_t m = shift_imm(R(rm_f), tb ? ASR : LSL, bits(ins, 11, 7), cpu_.c).v;
        uint32_t n = R(rn_f);
        cpu_.r[rd] = tb ? (n & 0xffff0000) | (m & 0xffff) : (m & 0xffff0000) | (n & 0xffff);
        return;
      }
      if (op1 == 0x08 && op2 == 5) { cpu_.r[rd] = sel(R(rn_f), R(rm_f)); return; }
      if ((op2 & 1) == 0 && ((op1 & 0x1e) == 0x0a || (op1 & 0x1e) == 0x0e)) {  // SSAT / USAT
        uint32_t v = shift_imm(R(rm_f), bit(ins, 6) ? ASR : LSL, bits(ins, 11, 7), cpu_.c).v;
        const int sat_imm = int(bits(ins, 20, 16));
        cpu_.r[rd] = (op1 & 0x1e) == 0x0e ? usat(v, sat_imm) : ssat(v, sat_imm + 1);
        return;
      }
      if (op2 == 3) {  // extend (optionally add)
        static const struct { uint32_t op1; Extend kind; } kExt[] = {
            {0x08, Extend::SXTB16}, {0x0a, Extend::SXTB}, {0x0b, Extend::SXTH},
            {0x0c, Extend::UXTB16}, {0x0e, Extend::UXTB}, {0x0f, Extend::UXTH}};
        for (auto& e : kExt) {
          if (e.op1 != op1) continue;
          uint32_t m = ror32(R(rm_f), bits(ins, 11, 10) * 8);
          cpu_.r[rd] = extend_add(e.kind, rn_f == 15 ? 0 : R(rn_f), m);
          return;
        }
      }
      const uint32_t m = R(rm_f);
      if (op1 == 0x0b && op2 == 1) { cpu_.r[rd] = __builtin_bswap32(m); return; }  // REV
      if (op1 == 0x0b && op2 == 5) { cpu_.r[rd] = rev16(m); return; }
      if (op1 == 0x0f && op2 == 1) { cpu_.r[rd] = rbit32(m); return; }
      if (op1 == 0x0f && op2 == 5) { cpu_.r[rd] = revsh(m); return; }
      return undefined("packing/saturation variant");
    }

    // Signed multiplies and divide (A5.4.4). Here Rd is bits 19:16, Ra 15:12.
    if ((op1 & 0x18) == 0x10) {
      const uint32_t d = rn_f, a = rd;
      const uint32_t n = R(rm_f), m = R(bits(ins, 11, 8));
      if (op1 == 0x11 && op2 == 0) { cpu_.r[d] = sdiv32(n, m); return; }
      if (op1 == 0x13 && op2 == 0) { cpu_.r[d] = udiv32(n, m); return; }
      if (op1 == 0x15 && ((op2 & 6) == 0 || (op2 & 6) == 6)) {  // SMMUL/SMMLA/SMMLS
        cpu_.r[d] = smmul(n, m, a != 15, a == 15 ? 0 : R(a), (op2 & 6) == 6, bit(ins, 5));
        return;
      }
      if (op1 == 0x10 && (op2 & 4) == 0) {  // SMLAD/SMUAD/SMLSD/SMUSD
        cpu_.r[d] = dual16(n, m, bit(ins, 5), op2 & 2, a != 15, a == 15 ? 0 : R(a));
        return;
      }
      return undefined("signed multiply variant");
    }

    if (op1 == 0x18 && op2 == 0) {  // USAD8 / USADA8 (Rd = 19:16, Ra = 15:12)
      cpu_.r[rn_f] = usad8(R(rm_f), R(bits(ins, 11, 8))) + (rd == 15 ? 0 : R(rd));
      return;
    }
    if ((op1 & 0x1e) == 0x1a && (op2 & 3) == 2) {  // SBFX
      cpu_.r[rd] = sbfx(R(rm_f), bits(ins, 11, 7), bits(ins, 20, 16) + 1);
      return;
    }
    if ((op1 & 0x1e) == 0x1e && (op2 & 3) == 2) {  // UBFX
      cpu_.r[rd] = ubfx(R(rm_f), bits(ins, 11, 7), bits(ins, 20, 16) + 1);
      return;
    }
    if ((op1 & 0x1e) == 0x1c && (op2 & 3) == 0) {  // BFI / BFC
      uint32_t lsb = bits(ins, 11, 7), msb = bits(ins, 20, 16);
      if (msb < lsb) return undefined("BFI/BFC with msb < lsb");
      cpu_.r[rd] = bfi(cpu_.r[rd], rm_f == 15 ? 0 : R(rm_f), lsb, msb);
      return;
    }
    if ((op1 & 0x18) == 0x00) return undefined("parallel add/subtract (UADD8 etc.)");
    undefined();
  }

  void arm_coprocessor(uint32_t ins) {
    const uint32_t cp = bits(ins, 11, 8);
    if ((cp & 0xe) == 0xa) return simd(exec_vfp(p_, ins, pcv_));
    if (cp == 15 && bit(ins, 4))
      return thread_register(bits(ins, 23, 21), bits(ins, 19, 16), ins & 0xf, bits(ins, 7, 5), bits(ins, 15, 12),
                             bit(ins, 20));
    undefined("coprocessor instruction");
  }

  // MRC/MCR p15: only the user thread-ID registers exist in user mode.
  void thread_register(uint32_t opc1, uint32_t crn, uint32_t crm, uint32_t opc2, uint32_t rt, bool read) {
    if (opc1 == 0 && crn == 13 && crm == 0 && (opc2 == 2 || opc2 == 3) && rt != 15) {
      uint32_t& reg = opc2 == 3 ? cpu_.tpidruro : cpu_.tpidrurw;
      if (read)
        cpu_.r[rt] = reg;
      else if (opc2 == 2)
        reg = R(rt);  // TPIDRURO is read-only from user mode
      return;
    }
    unsupported("system register access via p15");
  }

  void arm_unconditional(uint32_t ins) {
    if ((ins & 0x0e000000) == 0x0a000000) {  // BLX (immediate): always switches to Thumb
      uint32_t target = pcv_ + (uint32_t(sext(ins & 0xffffff, 24)) << 2) + (uint32_t(bit(ins, 24)) << 1);
      cpu_.r[14] = next_;
      return branch_interworking(target | 1);
    }
    if ((ins & 0xffffff00) == 0xf57ff000) {  // CLREX, DSB, DMB, ISB
      if (bits(ins, 7, 4) == 1) cpu_.excl_valid = false;
      else __atomic_thread_fence(__ATOMIC_SEQ_CST);  // matters on weakly ordered hosts (ARM64)
      return;
    }
    if (bits(ins, 27, 26) == 1 && bits(ins, 21, 20) == 1 && bits(ins, 15, 12) == 0xf) return;  // PLD/PLDW/PLI
    if (bits(ins, 27, 25) == 1) return simd(exec_neon_dp(p_, ins));
    if (bits(ins, 27, 24) == 4 && !bit(ins, 20)) return simd(exec_neon_load_store(p_, ins));
    undefined("unconditional-space instruction");
  }

  // ==== T32 ===================================================================

  void thumb() {
    if (pc_ & 1) return unsupported("misaligned Thumb PC");
    const uint32_t hw1 = mem_.read<uint16_t>(pc_);
    const bool wide = (hw1 >> 11) >= 0x1d;  // 0b11101, 0b11110, 0b11111
    const uint32_t ins = wide ? (hw1 << 16 | mem_.read<uint16_t>(pc_ + 2)) : hw1;
    ins_ = ins;
    pcv_ = pc_ + 4;
    next_ = pc_ + (wide ? 4 : 2);

    if (!wide && (hw1 & 0xff00) == 0xbf00 && (hw1 & 0xf)) {  // IT
      cpu_.itstate = uint8_t(hw1 & 0xff);
      cpu_.r[15] = next_;
      return;
    }
    in_it_ = (cpu_.itstate & 0xf) != 0;
    if (!in_it_ || condition_passed(cpu_.itstate >> 4)) {
      if (wide)
        thumb32(ins);
      else
        thumb16(hw1);
    }
    if (in_it_) {  // ITAdvance
      if ((cpu_.itstate & 7) == 0)
        cpu_.itstate = 0;
      else
        cpu_.itstate = uint8_t((cpu_.itstate & 0xe0) | ((cpu_.itstate << 1) & 0x1f));
    }
    if (!branched_ && p_.running()) cpu_.r[15] = next_;
  }

  // ---- 16-bit encodings (A6.2) ---------------------------------------------
  void thumb16(uint32_t h) {
    const bool s = !in_it_;  // most 16-bit ALU ops set flags only outside IT blocks
    switch (h >> 12) {
      case 0x0:
      case 0x1: {
        const uint32_t op = bits(h, 12, 11), rd = h & 7, rm = bits(h, 5, 3);
        if (op < 3) {  // LSL/LSR/ASR #imm5 (LSL #0 is MOVS)
          Shifted r = shift_imm(R(rm), op, bits(h, 10, 6), cpu_.c);
          cpu_.r[rd] = r.v;
          if (s) { set_nz(r.v); cpu_.c = r.c; }
          return;
        }
        uint32_t v = bit(h, 10) ? bits(h, 8, 6) : R(bits(h, 8, 6));  // imm3 or Rm
        AddResult r = bit(h, 9) ? add_with_carry(R(rm), ~v, true) : add_with_carry(R(rm), v, false);
        cpu_.r[rd] = r.r;
        if (s) set_nzcv(r);
        return;
      }
      case 0x2:
      case 0x3: {  // MOV/CMP/ADD/SUB Rd, #imm8
        const uint32_t rd = bits(h, 10, 8), imm = h & 0xff;
        switch (bits(h, 12, 11)) {
          case 0: cpu_.r[rd] = imm; if (s) set_nz(imm); return;
          case 1: set_nzcv(add_with_carry(R(rd), ~imm, true)); return;
          case 2: { AddResult r = add_with_carry(R(rd), imm, false); cpu_.r[rd] = r.r; if (s) set_nzcv(r); return; }
          default: { AddResult r = add_with_carry(R(rd), ~imm, true); cpu_.r[rd] = r.r; if (s) set_nzcv(r); return; }
        }
      }
      case 0x4:
        if (bit(h, 11)) {  // LDR Rt, [PC, #imm8*4]
          cpu_.r[bits(h, 10, 8)] = mem_.read<uint32_t>(pc_aligned() + (h & 0xff) * 4);
          return;
        }
        if (bit(h, 10)) return thumb16_special(h);
        return thumb16_dp(h, s);
      case 0x5: {  // load/store, register offset
        const uint32_t addr = R(bits(h, 5, 3)) + R(bits(h, 8, 6)), rt = h & 7;
        switch (bits(h, 11, 9)) {
          case 0: store(addr, 4, R(rt)); return;
          case 1: store(addr, 2, R(rt)); return;
          case 2: store(addr, 1, R(rt)); return;
          case 3: cpu_.r[rt] = load(addr, 1, true); return;
          case 4: cpu_.r[rt] = load(addr, 4, false); return;
          case 5: cpu_.r[rt] = load(addr, 2, false); return;
          case 6: cpu_.r[rt] = load(addr, 1, false); return;
          default: cpu_.r[rt] = load(addr, 2, true); return;
        }
      }
      case 0x6:
      case 0x7:
      case 0x8: {  // load/store, immediate offset: word, byte, halfword
        const int size = (h >> 12) == 6 ? 4 : (h >> 12) == 7 ? 1 : 2;
        const uint32_t rt = h & 7, addr = R(bits(h, 5, 3)) + bits(h, 10, 6) * uint32_t(size);
        if (bit(h, 11))
          cpu_.r[rt] = load(addr, size, false);
        else
          store(addr, size, R(rt));
        return;
      }
      case 0x9: {  // SP-relative load/store
        const uint32_t rt = bits(h, 10, 8), addr = R(13) + (h & 0xff) * 4;
        if (bit(h, 11))
          cpu_.r[rt] = mem_.read<uint32_t>(addr);
        else
          mem_.write<uint32_t>(addr, R(rt));
        return;
      }
      case 0xa:  // ADR / ADD Rd, SP, #imm8*4
        cpu_.r[bits(h, 10, 8)] = (bit(h, 11) ? R(13) : pc_aligned()) + (h & 0xff) * 4;
        return;
      case 0xb: return thumb16_misc(h);
      case 0xc: {  // STMIA / LDMIA Rn!
        const uint32_t rn = bits(h, 10, 8), list = h & 0xff;
        const bool is_load = bit(h, 11);
        return ldm_stm(rn, list, true, false, !(is_load && (list & (1u << rn))), is_load);
      }
      case 0xd: {
        const uint32_t cond = bits(h, 11, 8);
        if (cond == 0xe) return undefined("UDF (permanently undefined)");
        if (cond == 0xf) return supervisor_call();
        if (condition_passed(cond)) branch(pcv_ + (uint32_t(sext(h & 0xff, 8)) << 1));
        return;
      }
      default:  // 0xe: B (unconditional), 11-bit offset
        return branch(pcv_ + (uint32_t(sext(h & 0x7ff, 11)) << 1));
    }
  }

  void thumb16_dp(uint32_t h, bool s) {  // A6.2.2
    const uint32_t rdn = h & 7, rm = bits(h, 5, 3);
    const uint32_t a = R(rdn), m = R(rm);
    switch (bits(h, 9, 6)) {
      case 0x0: return alu(0x0, s, rdn, a, m, cpu_.c);           // AND
      case 0x1: return alu(0x1, s, rdn, a, m, cpu_.c);           // EOR
      case 0x2: return shift_op(rdn, a, LSL, m & 0xff, s);
      case 0x3: return shift_op(rdn, a, LSR, m & 0xff, s);
      case 0x4: return shift_op(rdn, a, ASR, m & 0xff, s);
      case 0x5: return alu(0x5, s, rdn, a, m, cpu_.c);           // ADC
      case 0x6: return alu(0x6, s, rdn, a, m, cpu_.c);           // SBC
      case 0x7: return shift_op(rdn, a, ROR, m & 0xff, s);
      case 0x8: return alu(0x8, true, rdn, a, m, cpu_.c);        // TST
      case 0x9: return alu(0x3, s, rdn, m, 0, cpu_.c);           // RSB Rd, Rn, #0 (NEG)
      case 0xa: return alu(0xa, true, rdn, a, m, cpu_.c);        // CMP
      case 0xb: return alu(0xb, true, rdn, a, m, cpu_.c);        // CMN
      case 0xc: return alu(0xc, s, rdn, a, m, cpu_.c);           // ORR
      case 0xd: {                                               // MUL
        uint32_t r = a * m;
        cpu_.r[rdn] = r;
        if (s) set_nz(r);
        return;
      }
      case 0xe: return alu(0xe, s, rdn, a, m, cpu_.c);           // BIC
      default: return alu(0xf, s, rdn, 0, m, cpu_.c);            // MVN
    }
  }

  void thumb16_special(uint32_t h) {  // high-register ADD/CMP/MOV, BX/BLX (A6.2.3)
    const uint32_t rd = uint32_t(bit(h, 7)) << 3 | (h & 7), rm = bits(h, 6, 3);
    switch (bits(h, 9, 8)) {
      case 0: return write_alu(rd, R(rd) + R(rm));                       // ADD
      case 1: return set_nzcv(add_with_carry(R(rd), ~R(rm), true));      // CMP
      case 2: return write_alu(rd, R(rm));                               // MOV
      default: {                                                         // BX / BLX
        uint32_t target = R(rm);
        if (bit(h, 7)) cpu_.r[14] = next_ | 1;
        return branch_interworking(target);
      }
    }
  }

  void thumb16_misc(uint32_t h) {  // A6.2.5
    if ((h & 0xff00) == 0xb000) {  // ADD/SUB SP, SP, #imm7*4
      uint32_t imm = (h & 0x7f) * 4;
      cpu_.r[13] = bit(h, 7) ? cpu_.r[13] - imm : cpu_.r[13] + imm;
      return;
    }
    if ((h & 0xf500) == 0xb100) {  // CBZ / CBNZ
      const uint32_t off = uint32_t(bit(h, 9)) << 6 | bits(h, 7, 3) << 1;
      if ((R(h & 7) == 0) != bit(h, 11)) branch(pcv_ + off);
      return;
    }
    if ((h & 0xff00) == 0xb200) {  // SXTH, SXTB, UXTH, UXTB
      static const Extend kKind[4] = {Extend::SXTH, Extend::SXTB, Extend::UXTH, Extend::UXTB};
      cpu_.r[h & 7] = extend_add(kKind[bits(h, 7, 6)], 0, R(bits(h, 5, 3)));
      return;
    }
    if ((h & 0xfe00) == 0xb400)  // PUSH
      return ldm_stm(13, (h & 0xff) | uint32_t(bit(h, 8)) << 14, false, true, true, false);
    if ((h & 0xfe00) == 0xbc00)  // POP
      return ldm_stm(13, (h & 0xff) | uint32_t(bit(h, 8)) << 15, true, false, true, true);
    if ((h & 0xff00) == 0xba00) {  // REV, REV16, REVSH
      const uint32_t m = R(bits(h, 5, 3)), rd = h & 7;
      switch (bits(h, 7, 6)) {
        case 0: cpu_.r[rd] = __builtin_bswap32(m); return;
        case 1: cpu_.r[rd] = rev16(m); return;
        case 3: cpu_.r[rd] = revsh(m); return;
        default: return undefined("HLT");
      }
    }
    if ((h & 0xff00) == 0xbe00) return p_.halt(StopReason::kUnsupported, "guest hit BKPT" + where());
    if ((h & 0xff00) == 0xbf00) return;  // NOP, YIELD, WFE, WFI, SEV (IT handled earlier)
    if ((h & 0xffe8) == 0xb660) return unsupported("CPS");
    if ((h & 0xfff7) == 0xb650) return unsupported("SETEND (big-endian data)");
    undefined();
  }

  // ---- 32-bit encodings (A6.3) ---------------------------------------------
  void thumb32(uint32_t ins) {
    const uint32_t op1 = bits(ins, 28, 27), op2 = bits(ins, 26, 20);
    if (op1 == 1) {
      if ((op2 & 0x64) == 0x00) return t32_load_store_multiple(ins);
      if ((op2 & 0x64) == 0x04) return t32_dual_exclusive_table(ins);
      if ((op2 & 0x60) == 0x20) return t32_dp_shifted_register(ins);
      return t32_coprocessor(ins);
    }
    if (op1 == 2) {
      if (bit(ins, 15)) return t32_branch_misc(ins);
      return (op2 & 0x20) ? t32_plain_immediate(ins) : t32_modified_immediate(ins);
    }
    if ((op2 & 0x71) == 0x00) return t32_store_single(ins);
    if ((op2 & 0x67) == 0x01 || (op2 & 0x67) == 0x03 || (op2 & 0x67) == 0x05) return t32_load_single(ins);
    if ((op2 & 0x71) == 0x10)  // NEON loads/stores: 1111 1001 xxx0 -> A32 1111 0100 xxx0
      return simd(exec_neon_load_store(p_, 0xf4000000u | (ins & 0x00ffffffu)));
    if ((op2 & 0x70) == 0x20) return t32_dp_register(ins);
    if ((op2 & 0x78) == 0x30) return t32_multiply(ins);
    if ((op2 & 0x78) == 0x38) return t32_long_multiply_divide(ins);
    if (op2 & 0x40) return t32_coprocessor(ins);
    undefined();
  }

  // Coprocessor space and NEON data processing. T32 puts NEON's U bit at 28
  // (111U 1111) where A32 has it at 24 (1111 001U); VFP encodings match A32
  // once the top nibble is treated as an "always" condition.
  void t32_coprocessor(uint32_t ins) {
    if (bits(ins, 27, 24) == 0xf)
      return simd(exec_neon_dp(p_, 0xf2000000u | uint32_t(bit(ins, 28)) << 24 | (ins & 0x00ffffffu)));
    if (!bit(ins, 28) && bits(ins, 11, 8) == 15 && bits(ins, 27, 24) == 0xe && bit(ins, 4))  // MRC/MCR p15
      return thread_register(bits(ins, 23, 21), bits(ins, 19, 16), ins & 0xf, bits(ins, 7, 5), bits(ins, 15, 12),
                             bit(ins, 20));
    if (!bit(ins, 28)) return simd(exec_vfp(p_, 0xe0000000u | (ins & 0x0fffffffu), pcv_));
    undefined("coprocessor instruction");
  }

  void t32_load_store_multiple(uint32_t ins) {
    const uint32_t op = bits(ins, 24, 23);
    if (op == 0 || op == 3) return unsupported("SRS/RFE");
    const bool ia = op == 1;
    ldm_stm(bits(ins, 19, 16), ins & 0xffff, ia, !ia, bit(ins, 21), bit(ins, 20));
  }

  void t32_dual_exclusive_table(uint32_t ins) {
    const uint32_t op1 = bits(ins, 24, 23), op2 = bits(ins, 21, 20), op3 = bits(ins, 7, 4);
    const uint32_t rn = bits(ins, 19, 16), rt = bits(ins, 15, 12), rt2 = bits(ins, 11, 8);
    if (op1 == 0 && op2 == 0)  // STREX Rd, Rt, [Rn, #imm8*4]
      return store_exclusive(R(rn) + (ins & 0xff) * 4, 4, rt2, R(rt), 0);
    if (op1 == 0 && op2 == 1)  // LDREX
      return load_exclusive(R(rn) + (ins & 0xff) * 4, 4, rt, 0);
    if (op1 == 1 && op2 == 0) {  // STREXB/H/D
      const int size = op3 == 4 ? 1 : op3 == 5 ? 2 : op3 == 7 ? 8 : 0;
      if (!size) return undefined();
      return store_exclusive(R(rn), size, ins & 0xf, R(rt), size == 8 ? R(rt2) : 0);
    }
    if (op1 == 1 && op2 == 1) {
      if (op3 == 0 || op3 == 1) {  // TBB / TBH
        const uint32_t base = R(rn), idx = R(ins & 0xf);
        const uint32_t halfwords = op3 ? mem_.read<uint16_t>(base + 2 * idx) : mem_.read<uint8_t>(base + idx);
        return branch(pcv_ + 2 * halfwords);
      }
      const int size = op3 == 4 ? 1 : op3 == 5 ? 2 : op3 == 7 ? 8 : 0;
      if (!size) return undefined();
      return load_exclusive(R(rn), size, rt, rt2);
    }
    // LDRD / STRD (immediate; Rn = PC is the literal form)
    const bool p = bit(ins, 24), u = bit(ins, 23), w = bit(ins, 21), l = bit(ins, 20);
    const uint32_t imm = (ins & 0xff) * 4;
    const uint32_t base = rn == 15 ? pc_aligned() : R(rn);
    const uint32_t offset_addr = u ? base + imm : base - imm;
    const uint32_t addr = p ? offset_addr : base;
    if (l) {
      uint32_t v0 = mem_.read<uint32_t>(addr), v1 = mem_.read<uint32_t>(addr + 4);
      if (w) cpu_.r[rn] = offset_addr;
      cpu_.r[rt] = v0;
      cpu_.r[rt2] = v1;
    } else {
      mem_.write<uint32_t>(addr, R(rt));
      mem_.write<uint32_t>(addr + 4, R(rt2));
      if (w) cpu_.r[rn] = offset_addr;
    }
  }

  // T32 data-processing opcodes mapped onto the shared A32 ALU.
  void t32_dp(uint32_t op, bool s, uint32_t rn, uint32_t rd, uint32_t op2, bool carry) {
    const uint32_t a = R(rn);
    const bool to_flags = rd == 15 && s;  // TST/TEQ/CMN/CMP forms
    switch (op) {
      case 0x0: return alu(to_flags ? 0x8 : 0x0, s, rd, a, op2, carry);              // AND / TST
      case 0x1: return alu(0xe, s, rd, a, op2, carry);                               // BIC
      case 0x2: return rn == 15 ? alu(0xd, s, rd, 0, op2, carry)                     // MOV
                                : alu(0xc, s, rd, a, op2, carry);                    // ORR
      case 0x3: return rn == 15 ? alu(0xf, s, rd, 0, op2, carry)                     // MVN
                                : alu(0xc, s, rd, a, ~op2, carry);                   // ORN
      case 0x4: return alu(to_flags ? 0x9 : 0x1, s, rd, a, op2, carry);              // EOR / TEQ
      case 0x8: return alu(to_flags ? 0xb : 0x4, s, rd, a, op2, carry);              // ADD / CMN
      case 0xa: return alu(0x5, s, rd, a, op2, carry);                               // ADC
      case 0xb: return alu(0x6, s, rd, a, op2, carry);                               // SBC
      case 0xd: return alu(to_flags ? 0xa : 0x2, s, rd, a, op2, carry);              // SUB / CMP
      case 0xe: return alu(0x3, s, rd, a, op2, carry);                               // RSB
      default: return undefined("data-processing opcode");
    }
  }

  void t32_dp_shifted_register(uint32_t ins) {
    const uint32_t op = bits(ins, 24, 21), rn = bits(ins, 19, 16), rd = bits(ins, 11, 8), rm = ins & 0xf;
    const uint32_t imm5 = bits(ins, 14, 12) << 2 | bits(ins, 7, 6), type = bits(ins, 5, 4);
    if (op == 6) {  // PKHBT / PKHTB
      const bool tb = bit(ins, 5);
      uint32_t m = shift_imm(R(rm), tb ? ASR : LSL, imm5, cpu_.c).v, n = R(rn);
      cpu_.r[rd] = tb ? (n & 0xffff0000) | (m & 0xffff) : (m & 0xffff0000) | (n & 0xffff);
      return;
    }
    Shifted sh = shift_imm(R(rm), type, imm5, cpu_.c);
    t32_dp(op, bit(ins, 20), rn, rd, sh.v, sh.c);
  }

  void t32_modified_immediate(uint32_t ins) {
    const uint32_t imm12 = uint32_t(bit(ins, 26)) << 11 | bits(ins, 14, 12) << 8 | (ins & 0xff);
    Shifted imm = thumb_expand_imm(imm12, cpu_.c);
    t32_dp(bits(ins, 24, 21), bit(ins, 20), bits(ins, 19, 16), bits(ins, 11, 8), imm.v, imm.c);
  }

  void t32_plain_immediate(uint32_t ins) {
    const uint32_t op = bits(ins, 24, 20), rn = bits(ins, 19, 16), rd = bits(ins, 11, 8);
    const uint32_t imm12 = uint32_t(bit(ins, 26)) << 11 | bits(ins, 14, 12) << 8 | (ins & 0xff);
    const uint32_t imm5 = bits(ins, 14, 12) << 2 | bits(ins, 7, 6), low5 = ins & 0x1f;
    switch (op) {
      case 0x00: cpu_.r[rd] = (rn == 15 ? pc_aligned() : R(rn)) + imm12; return;  // ADDW / ADR
      case 0x0a: cpu_.r[rd] = (rn == 15 ? pc_aligned() : R(rn)) - imm12; return;  // SUBW / ADR
      case 0x04: cpu_.r[rd] = bits(ins, 19, 16) << 12 | imm12; return;            // MOVW
      case 0x0c: cpu_.r[rd] = (cpu_.r[rd] & 0xffff) | (bits(ins, 19, 16) << 12 | imm12) << 16; return;  // MOVT
      case 0x10:
      case 0x12:  // SSAT (sh = bit 21)
        if (op == 0x12 && imm5 == 0) return undefined("SSAT16");
        cpu_.r[rd] = ssat(shift_imm(R(rn), bit(ins, 21) ? ASR : LSL, imm5, cpu_.c).v, int(low5) + 1);
        return;
      case 0x18:
      case 0x1a:  // USAT
        if (op == 0x1a && imm5 == 0) return undefined("USAT16");
        cpu_.r[rd] = usat(shift_imm(R(rn), bit(ins, 21) ? ASR : LSL, imm5, cpu_.c).v, int(low5));
        return;
      case 0x14: cpu_.r[rd] = sbfx(R(rn), imm5, low5 + 1); return;
      case 0x1c: cpu_.r[rd] = ubfx(R(rn), imm5, low5 + 1); return;
      case 0x16:  // BFI / BFC (msb = low5, lsb = imm5)
        if (low5 < imm5) return undefined("BFI/BFC with msb < lsb");
        cpu_.r[rd] = bfi(cpu_.r[rd], rn == 15 ? 0 : R(rn), imm5, low5);
        return;
      default: return undefined("plain binary immediate");
    }
  }

  void t32_branch_misc(uint32_t ins) {
    const uint32_t op1 = bits(ins, 14, 12), op = bits(ins, 26, 20);
    const uint32_t s = bit(ins, 26), j1 = bit(ins, 13), j2 = bit(ins, 11);
    if (op1 == 2 && op == 0x7f) return undefined("UDF (permanently undefined)");
    if ((op1 & 5) == 0) {
      if ((op & 0x38) != 0x38) {  // B<c>.W
        uint32_t off = s << 20 | j2 << 19 | j1 << 18 | bits(ins, 21, 16) << 12 | (ins & 0x7ff) << 1;
        if (condition_passed(bits(ins, 25, 22))) branch(pcv_ + uint32_t(sext(off, 21)));
        return;
      }
      if ((op & 0x7e) == 0x38) return write_apsr(R(bits(ins, 19, 16)), bits(ins, 11, 10) << 2);  // MSR
      if (op == 0x3a) {
        if (bits(ins, 10, 8) == 0) return;  // hints
        return unsupported("CPS");
      }
      if (op == 0x3b) {  // CLREX, DSB, DMB, ISB
        uint32_t o = bits(ins, 7, 4);
        if (o == 2) { cpu_.excl_valid = false; return; }
        if (o >= 4 && o <= 6) { __atomic_thread_fence(__ATOMIC_SEQ_CST); return; }
        return undefined("misc control");
      }
      if (op == 0x3c) return branch_interworking(R(bits(ins, 19, 16)));  // BXJ
      if (op == 0x3d) return unsupported("exception return (SUBS PC, LR)");
      if ((op & 0x7e) == 0x3e) { cpu_.r[bits(ins, 11, 8)] = cpu_.apsr(); return; }  // MRS
      return undefined("branch/misc control");
    }
    // B.W, BL, BLX (immediate): I1 = NOT(J1 EOR S), I2 = NOT(J2 EOR S)
    const uint32_t i1 = !(j1 ^ s), i2 = !(j2 ^ s);
    const uint32_t off = uint32_t(sext(s << 24 | i1 << 23 | i2 << 22 | bits(ins, 25, 16) << 12 | (ins & 0x7ff) << 1, 25));
    if ((op1 & 5) == 1) return branch(pcv_ + off);  // B.W
    cpu_.r[14] = next_ | 1;
    if ((op1 & 5) == 5) return branch(pcv_ + off);                 // BL
    return branch_interworking((pc_aligned() + off) & ~3u);        // BLX: to ARM state
  }

  // Address for LDR/STR (immediate or register), shared by loads and stores.
  // Returns false for encodings that aren't valid addressing forms.
  bool t32_address(uint32_t ins, uint32_t* addr, bool* wb, uint32_t* wb_addr) {
    const uint32_t rn = bits(ins, 19, 16);
    *wb = false;
    if (rn == 15) {  // literal
      const uint32_t imm12 = ins & 0xfff;
      *addr = bit(ins, 23) ? pc_aligned() + imm12 : pc_aligned() - imm12;
      return true;
    }
    if (bit(ins, 23)) {  // [Rn, #imm12]
      *addr = R(rn) + (ins & 0xfff);
      return true;
    }
    if (bit(ins, 11)) {  // [Rn, #+/-imm8]{!} or [Rn], #+/-imm8
      const bool p = bit(ins, 10), u = bit(ins, 9), w = bit(ins, 8);
      const uint32_t imm8 = ins & 0xff;
      const uint32_t offset_addr = u ? R(rn) + imm8 : R(rn) - imm8;
      if (!p && !w) return false;
      *addr = p ? offset_addr : R(rn);
      *wb = w;
      *wb_addr = offset_addr;
      return true;
    }
    if (bits(ins, 11, 6) == 0) {  // [Rn, Rm, LSL #imm2]
      *addr = R(rn) + (R(ins & 0xf) << bits(ins, 5, 4));
      return true;
    }
    return false;
  }

  void t32_store_single(uint32_t ins) {
    const uint32_t size_code = bits(ins, 22, 21), rn = bits(ins, 19, 16);
    if (size_code == 3 || rn == 15) return undefined("store encoding");
    uint32_t addr, wb_addr = 0;
    bool wb;
    if (!t32_address(ins, &addr, &wb, &wb_addr)) return undefined("store addressing mode");
    store(addr, 1 << size_code, R(bits(ins, 15, 12)));
    if (wb) cpu_.r[rn] = wb_addr;
  }

  void t32_load_single(uint32_t ins) {
    const uint32_t size_code = bits(ins, 22, 21), rn = bits(ins, 19, 16), rt = bits(ins, 15, 12);
    uint32_t addr, wb_addr = 0;
    bool wb;
    if (!t32_address(ins, &addr, &wb, &wb_addr)) return undefined("load addressing mode");
    if (rt == 15 && size_code != 2) return;  // PLD/PLI preload hints
    uint32_t v = load(addr, 1 << size_code, bit(ins, 24));
    if (wb) cpu_.r[rn] = wb_addr;
    write_load(rt, v);
  }

  void t32_dp_register(uint32_t ins) {
    const uint32_t op1 = bits(ins, 23, 20), op2 = bits(ins, 7, 4);
    const uint32_t rn = bits(ins, 19, 16), rd = bits(ins, 11, 8), rm = ins & 0xf;
    if ((op1 & 8) == 0 && op2 == 0)  // LSL/LSR/ASR/ROR (register)
      return shift_op(rd, R(rn), int(bits(ins, 22, 21)), R(rm) & 0xff, bit(ins, 20));
    if ((op1 & 8) == 0 && (op2 & 8)) {  // extend (and add)
      static const Extend kKind[6] = {Extend::SXTH, Extend::UXTH, Extend::SXTB16,
                                      Extend::UXTB16, Extend::SXTB, Extend::UXTB};
      if (op1 > 5) return undefined("extend variant");
      cpu_.r[rd] = extend_add(kKind[op1], rn == 15 ? 0 : R(rn), ror32(R(rm), bits(ins, 5, 4) * 8));
      return;
    }
    if ((op1 & 0xc) == 8 && (op2 & 0xc) == 8) {  // miscellaneous operations
      const uint32_t o1 = op1 & 3, o2 = op2 & 3, m = R(rm);
      switch (o1) {
        case 0: cpu_.r[rd] = qaddsub(m, R(rn), o2 & 1, o2 & 2); return;  // QADD QDADD QSUB QDSUB
        case 1:
          cpu_.r[rd] = o2 == 0 ? __builtin_bswap32(m) : o2 == 1 ? rev16(m) : o2 == 2 ? rbit32(m) : revsh(m);
          return;
        case 2: if (o2 == 0) { cpu_.r[rd] = sel(R(rn), m); return; } break;
        default: if (o2 == 0) { cpu_.r[rd] = clz32(m); return; } break;
      }
      return undefined("miscellaneous operation");
    }
    if ((op1 & 8) && (op2 & 0xc) == 0) return undefined("parallel add/subtract (UADD8 etc.)");
    undefined("data-processing (register)");
  }

  void t32_multiply(uint32_t ins) {
    const uint32_t op1 = bits(ins, 22, 20), op2 = bits(ins, 5, 4);
    const uint32_t rn = bits(ins, 19, 16), ra = bits(ins, 15, 12), rd = bits(ins, 11, 8), rm = ins & 0xf;
    const uint32_t n = R(rn), m = R(rm);
    const bool acc = ra != 15;
    const uint32_t a = acc ? R(ra) : 0;
    switch (op1) {
      case 0:
        if (op2 == 0) { cpu_.r[rd] = n * m + a; return; }       // MLA / MUL
        if (op2 == 1) { cpu_.r[rd] = R(ra) - n * m; return; }   // MLS
        break;
      case 1: cpu_.r[rd] = smla_xy(n, m, bit(ins, 5), bit(ins, 4), acc, a); return;  // SMLAxy / SMULxy
      case 2: if (!(op2 & 2)) { cpu_.r[rd] = dual16(n, m, bit(ins, 4), false, acc, a); return; } break;
      case 3: if (!(op2 & 2)) { cpu_.r[rd] = smlaw_y(n, m, bit(ins, 4), acc, a); return; } break;
      case 4: if (!(op2 & 2)) { cpu_.r[rd] = dual16(n, m, bit(ins, 4), true, acc, a); return; } break;
      case 5: if (!(op2 & 2)) { cpu_.r[rd] = smmul(n, m, acc, a, false, bit(ins, 4)); return; } break;
      case 6: if (!(op2 & 2)) { cpu_.r[rd] = smmul(n, m, true, R(ra), true, bit(ins, 4)); return; } break;
      default: if (op2 == 0) { cpu_.r[rd] = usad8(n, m) + a; return; } break;
    }
    undefined("multiply variant");
  }

  void t32_long_multiply_divide(uint32_t ins) {
    const uint32_t op1 = bits(ins, 22, 20), op2 = bits(ins, 7, 4);
    const uint32_t rn = bits(ins, 19, 16), rdlo = bits(ins, 15, 12), rdhi = bits(ins, 11, 8), rm = ins & 0xf;
    const uint32_t n = R(rn), m = R(rm);
    if (op1 == 0 && op2 == 0) return long_multiply(true, false, rdlo, rdhi, n, m, false);   // SMULL
    if (op1 == 1 && op2 == 0xf) { cpu_.r[rdhi] = sdiv32(n, m); return; }                  // SDIV
    if (op1 == 2 && op2 == 0) return long_multiply(false, false, rdlo, rdhi, n, m, false);  // UMULL
    if (op1 == 3 && op2 == 0xf) { cpu_.r[rdhi] = udiv32(n, m); return; }                  // UDIV
    if (op1 == 4 && op2 == 0) return long_multiply(true, true, rdlo, rdhi, n, m, false);    // SMLAL
    if (op1 == 4 && (op2 & 0xc) == 8) return smlal_xy(rdlo, rdhi, n, m, bit(ins, 5), bit(ins, 4));
    if (op1 == 6 && op2 == 0) return long_multiply(false, true, rdlo, rdhi, n, m, false);   // UMLAL
    if (op1 == 6 && op2 == 6) return umaal(rdlo, rdhi, n, m);
    undefined("long multiply variant (SMLALD/SMLSLD)");
  }
};

}  // namespace

bool step(Process& p) {
  if (!p.running()) return false;
  Exec(p).execute();
  return p.running();
}

namespace {
thread_local Process* t_current = nullptr;
}

Process* current_thread() { return t_current; }

Process* set_current_thread(Process* p) {
  Process* prev = t_current;
  t_current = p;
  set_signal_thread(p);
  return prev;
}

namespace {

// The interpreter loop, shared by run() and run_until_return().
void loop(Process& p, bool until_return) {
  Exec cpu(p);
  GuestSignals& s = p.signals;
  // Nested loops (host->guest calls made from inside a host service) keep
  // the outer loop's fault landing pad intact.
  sigjmp_buf outer;
  const bool outer_armed = s.fault_jmp_armed;
  std::memcpy(&outer, &s.fault_jmp, sizeof outer);
  // A guest memory fault the guest handles (SIGSEGV/SIGBUS) longjmps back
  // here from the host signal handler. The faulting instruction didn't
  // complete: r15 still points at it, as the handler expects.
  sigsetjmp(s.fault_jmp, 1);
  s.fault_jmp_armed = true;
  for (;;) {
    while (p.running() && !(until_return && p.returning)) {
      if (signal_deliverable(s)) {
        deliver_pending_signal(p);
        if (!p.running()) break;
      }
      cpu.execute();
    }
    if (p.stop == StopReason::kUndefined && queue_guest_sigill(p)) continue;
    break;
  }
  std::memcpy(&s.fault_jmp, &outer, sizeof outer);
  s.fault_jmp_armed = outer_armed;
}

}  // namespace

void run(Process& p) {
  set_current_thread(&p);
  loop(p, false);
}

void run_until_return(Process& p) { loop(p, true); }

}  // namespace olddog
