// SPDX-License-Identifier: Apache-2.0
//
// ARM32 -> ARM64 basic-block JIT compiler & AArch64 machine-code emitter.
//
// Calling convention for compiled blocks:
//   void block_fn(Cpu* cpu, uint8_t* guest_mem_base)
//   x0 = Cpu* (guest r[0..15] at offset 0..60)
//   x1 = guest_mem_base (direct pointer to 32-bit guest virtual address 0)
//   w2..w15 / x19..x28 scratch & cached guest registers
//
// Translates hot straight-line ARM32 data-processing, immediate, multiply,
// load/store, and direct branch instructions into native AArch64 instructions,
// updating cpu->r[15] (PC) before returning cleanly to the dispatcher.

#pragma once

#include <cstddef>
#include <cstdint>
#include <unordered_map>
#include <vector>

#include "process.h"

namespace olddog {

class Arm64Emitter {
 public:
  void emit(uint32_t insn) { code_.push_back(insn); }
  const std::vector<uint32_t>& code() const { return code_; }
  void clear() { code_.clear(); }

  // 32-bit ALU (register & immediate)
  void add_w(int rd, int rn, int rm) { emit(0x0b000000u | (rm << 16) | (rn << 5) | rd); }
  void sub_w(int rd, int rn, int rm) { emit(0x4b000000u | (rm << 16) | (rn << 5) | rd); }
  void and_w(int rd, int rn, int rm) { emit(0x0a000000u | (rm << 16) | (rn << 5) | rd); }
  void orr_w(int rd, int rn, int rm) { emit(0x2a000000u | (rm << 16) | (rn << 5) | rd); }
  void eor_w(int rd, int rn, int rm) { emit(0x4a000000u | (rm << 16) | (rn << 5) | rd); }
  void bic_w(int rd, int rn, int rm) { emit(0x0a200000u | (rm << 16) | (rn << 5) | rd); }
  void mul_w(int rd, int rn, int rm) { emit(0x1b007c00u | (rm << 16) | (rn << 5) | rd); }
  void mov_w(int rd, int rm) { orr_w(rd, 31, rm); }
  void mvn_w(int rd, int rm) { emit(0x2a2003e0u | (rm << 16) | rd); }

  void add_wi(int rd, int rn, uint32_t imm12) { emit(0x11000000u | ((imm12 & 0xfffu) << 10) | (rn << 5) | rd); }
  void sub_wi(int rd, int rn, uint32_t imm12) { emit(0x51000000u | ((imm12 & 0xfffu) << 10) | (rn << 5) | rd); }

  void movz_w(int rd, uint16_t imm16, int shift = 0) {
    emit(0x52800000u | (((shift / 16) & 3u) << 21) | (uint32_t(imm16) << 5) | rd);
  }
  void movk_w(int rd, uint16_t imm16, int shift = 16) {
    emit(0x72800000u | (((shift / 16) & 3u) << 21) | (uint32_t(imm16) << 5) | rd);
  }
  void mov_imm32(int rd, uint32_t v) {
    movz_w(rd, uint16_t(v & 0xffffu), 0);
    if (v >> 16) movk_w(rd, uint16_t(v >> 16), 16);
  }

  // 32-bit loads/stores (unsigned 12-bit scaled offset, byte offset must be 4-byte aligned)
  void ldr_w(int rt, int rn, uint32_t byte_off) {
    emit(0xb9400000u | (((byte_off >> 2) & 0xfffu) << 10) | (rn << 5) | rt);
  }
  void str_w(int rt, int rn, uint32_t byte_off) {
    emit(0xb9000000u | (((byte_off >> 2) & 0xfffu) << 10) | (rn << 5) | rt);
  }
  // 32-bit load/store via [x_base, w_index, uxtw]
  void ldr_w_uxtw(int rt, int xbase, int widx) {
    emit(0xb8604800u | (widx << 16) | (xbase << 5) | rt);
  }
  void str_w_uxtw(int rt, int xbase, int widx) {
    emit(0xb8204800u | (widx << 16) | (xbase << 5) | rt);
  }

  void ret() { emit(0xd65f03c0u); }

 private:
  std::vector<uint32_t> code_;
};

struct JitBlock {
  uint32_t guest_pc = 0;
  uint32_t insn_count = 0;
  void* native_code = nullptr;
  std::vector<uint32_t> aarch64_words;
};

class Arm64Jit {
 public:
  Arm64Jit();
  ~Arm64Jit();

  // Compiles an unconditional ARM32 basic block starting at guest_pc.
  // Returns nullptr if the first instruction cannot be JIT-compiled (caller falls back to interpreter).
  const JitBlock* compile_arm32_block(const GuestMemory& mem, uint32_t guest_pc);

  // Executes a compiled block on AArch64 hosts; returns false on non-AArch64 hosts.
  bool execute(const JitBlock& block, Cpu& cpu, uint8_t* guest_mem_base) const;

  void invalidate_all();
  size_t compiled_block_count() const { return cache_.size(); }

 private:
  uint8_t* code_pool_ = nullptr;
  size_t pool_size_ = 0;
  size_t pool_used_ = 0;
  std::unordered_map<uint32_t, JitBlock> cache_;
};

}  // namespace olddog
