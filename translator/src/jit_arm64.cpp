// SPDX-License-Identifier: Apache-2.0
#include "jit_arm64.h"

#include <cstring>
#include <sys/mman.h>

namespace olddog {

namespace {
constexpr size_t kCodePoolSize = 4 * 1024 * 1024;  // 4 MiB JIT code cache
constexpr uint32_t kMaxBlockInsns = 64;

inline uint32_t ror32(uint32_t v, unsigned r) {
  r &= 31u;
  return r ? ((v >> r) | (v << (32u - r))) : v;
}

inline uint32_t decode_arm_imm(uint32_t insn) {
  uint32_t imm8 = insn & 0xffu;
  unsigned rot = ((insn >> 8) & 0xfu) * 2u;
  return ror32(imm8, rot);
}

// Guest register byte offset inside struct Cpu (r[0..15] is at offset 0).
inline uint32_t reg_off(int r) { return static_cast<uint32_t>(r) * 4u; }

}  // namespace

Arm64Jit::Arm64Jit() {
#if defined(__aarch64__)
  void* m = mmap(nullptr, kCodePoolSize, PROT_READ | PROT_WRITE | PROT_EXEC,
                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (m != MAP_FAILED) {
    code_pool_ = static_cast<uint8_t*>(m);
    pool_size_ = kCodePoolSize;
  }
#endif
}

Arm64Jit::~Arm64Jit() {
  if (code_pool_) munmap(code_pool_, pool_size_);
}

void Arm64Jit::invalidate_all() {
  cache_.clear();
  pool_used_ = 0;
}

const JitBlock* Arm64Jit::compile_arm32_block(const GuestMemory& mem, uint32_t guest_pc) {
  auto it = cache_.find(guest_pc);
  if (it != cache_.end()) return &it->second;

  Arm64Emitter em;
  uint32_t pc = guest_pc;
  uint32_t compiled = 0;

  // Scratch AArch64 registers: w9 (rn), w10 (rm/imm), w11 (rd/addr).
  // x0 = Cpu*, x1 = guest_mem_base.
  while (compiled < kMaxBlockInsns) {
    if (!mem.is_mapped(pc, 4)) break;
    uint32_t insn = mem.read<uint32_t>(pc);

    uint32_t cond = insn >> 28;
    if (cond != 0xeu) break;  // only unconditional (AL) instructions in v1 JIT

    uint32_t op_class = (insn >> 25) & 0x7u;
    bool handled = false;
    bool ends_block = false;
    uint32_t next_pc = pc + 4;

    if (op_class == 0 || op_class == 1) {
      // Data processing (immediate or register without shift)
      bool is_imm = (op_class == 1);
      bool set_flags = ((insn >> 20) & 1u) != 0;
      uint32_t opcode = (insn >> 21) & 0xfu;
      int rn = int((insn >> 16) & 0xfu);
      int rd = int((insn >> 12) & 0xfu);
      bool simple_reg = !is_imm && ((insn >> 4) & 0xffu) == 0;

      // Multiply: MUL Rd, Rn, Rm (cond 00000000 Rd 0000 Rm 1001 Rn)
      if (!is_imm && ((insn >> 21) & 0x7fu) == 0 && ((insn >> 4) & 0xfu) == 9u && !set_flags) {
        int m_rd = int((insn >> 16) & 0xfu);
        int m_rm = int((insn >> 8) & 0xfu);
        int m_rn = int(insn & 0xfu);
        if (m_rd != 15 && m_rn != 15 && m_rm != 15) {
          em.ldr_w(9, 0, reg_off(m_rn));
          em.ldr_w(10, 0, reg_off(m_rm));
          em.mul_w(11, 9, 10);
          em.str_w(11, 0, reg_off(m_rd));
          handled = true;
        }
      } else if (!set_flags && rd != 15 && rn != 15 && (is_imm || simple_reg)) {
        int rm = int(insn & 0xfu);
        if (!is_imm && rm == 15) break;
        if (opcode != 0xd && opcode != 0xf) em.ldr_w(9, 0, reg_off(rn));
        if (is_imm) em.mov_imm32(10, decode_arm_imm(insn));
        else em.ldr_w(10, 0, reg_off(rm));

        switch (opcode) {
          case 0x0: em.and_w(11, 9, 10); handled = true; break;  // AND
          case 0x1: em.eor_w(11, 9, 10); handled = true; break;  // EOR
          case 0x2: em.sub_w(11, 9, 10); handled = true; break;  // SUB
          case 0x3: em.sub_w(11, 10, 9); handled = true; break;  // RSB
          case 0x4: em.add_w(11, 9, 10); handled = true; break;  // ADD
          case 0xc: em.orr_w(11, 9, 10); handled = true; break;  // ORR
          case 0xd: em.mov_w(11, 10); handled = true; break;     // MOV
          case 0xe: em.bic_w(11, 9, 10); handled = true; break;  // BIC
          case 0xf: em.mvn_w(11, 10); handled = true; break;     // MVN
          default: break;
        }
        if (handled) em.str_w(11, 0, reg_off(rd));
      }
    } else if (op_class == 2) {
      // Single word LDR/STR with immediate unsigned offset (P=1, B=0, W=0)
      bool p_bit = ((insn >> 24) & 1u) != 0;
      bool u_bit = ((insn >> 23) & 1u) != 0;
      bool b_bit = ((insn >> 22) & 1u) != 0;
      bool w_bit = ((insn >> 21) & 1u) != 0;
      bool l_bit = ((insn >> 20) & 1u) != 0;
      int rn = int((insn >> 16) & 0xfu);
      int rt = int((insn >> 12) & 0xfu);
      uint32_t imm12 = insn & 0xfffu;
      if (p_bit && !b_bit && !w_bit && rn != 15 && rt != 15) {
        em.ldr_w(9, 0, reg_off(rn));
        if (imm12 != 0) {
          if (u_bit) em.add_wi(9, 9, imm12);
          else em.sub_wi(9, 9, imm12);
        }
        if (l_bit) {
          em.ldr_w_uxtw(11, 1, 9);
          em.str_w(11, 0, reg_off(rt));
        } else {
          em.ldr_w(11, 0, reg_off(rt));
          em.str_w_uxtw(11, 1, 9);
        }
        handled = true;
      }
    } else if (op_class == 5) {
      // Unconditional B / BL
      bool link = ((insn >> 24) & 1u) != 0;
      int32_t imm24 = static_cast<int32_t>(insn << 8) >> 6;
      if (link) {
        em.mov_imm32(11, pc + 4);
        em.str_w(11, 0, reg_off(14));
      }
      next_pc = static_cast<uint32_t>(static_cast<int64_t>(pc) + 8 + imm24);
      handled = true;
      ends_block = true;
    }

    if (!handled) break;
    compiled++;
    pc = next_pc;
    if (ends_block) break;
  }

  if (compiled == 0) return nullptr;

  // Store final guest PC into cpu->r[15] and return.
  em.mov_imm32(11, pc);
  em.str_w(11, 0, reg_off(15));
  em.ret();

  JitBlock blk;
  blk.guest_pc = guest_pc;
  blk.insn_count = compiled;
  blk.aarch64_words = em.code();

#if defined(__aarch64__)
  size_t bytes = blk.aarch64_words.size() * sizeof(uint32_t);
  if (code_pool_ && pool_used_ + bytes <= pool_size_) {
    uint8_t* dst = code_pool_ + pool_used_;
    std::memcpy(dst, blk.aarch64_words.data(), bytes);
    __builtin___clear_cache(reinterpret_cast<char*>(dst), reinterpret_cast<char*>(dst + bytes));
    blk.native_code = dst;
    pool_used_ += bytes;
  }
#endif

  auto [ins_it, _] = cache_.emplace(guest_pc, std::move(blk));
  return &ins_it->second;
}

bool Arm64Jit::execute(const JitBlock& block, Cpu& cpu, uint8_t* guest_mem_base) const {
#if defined(__aarch64__)
  if (!block.native_code) return false;
  using Fn = void (*)(Cpu*, uint8_t*);
  reinterpret_cast<Fn>(block.native_code)(&cpu, guest_mem_base);
  return true;
#else
  (void)block;
  (void)cpu;
  (void)guest_mem_base;
  return false;
#endif
}

}  // namespace olddog
