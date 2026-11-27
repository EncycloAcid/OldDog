// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string>

#include "memory.h"
#include "signals.h"

namespace olddog {

// Architectural state of one guest ARMv7 thread (user mode only).
struct Cpu {
  uint32_t r[16] = {};  // r13 = sp, r14 = lr, r15 = address of current instruction
  bool n = false, z = false, c = false, v = false, q = false;
  uint32_t ge = 0;      // APSR.GE[3:0], used by SIMD-in-GPR instructions
  bool thumb = false;   // CPSR.T
  uint8_t itstate = 0;  // CPSR.IT: Thumb IT-block state (firstcond:mask)
  uint32_t tpidruro = 0;  // TLS pointer read via `mrc p15, 0, rX, c13, c0, 3`
  uint32_t tpidrurw = 0;  // user read/write thread register (c13, c0, 2)

  // VFP/NEON: 32 doubleword registers. S[2n], S[2n+1] are the low and high
  // halves of D[n]; Q[n] is D[2n] (low) and D[2n+1] (high).
  uint64_t d[32] = {};
  uint32_t fpscr = 0;  // Linux starts processes with all-zero FPSCR (round to nearest, no flush)

  // Exclusive monitor for LDREX/STREX.
  bool excl_valid = false;
  uint32_t excl_addr = 0;

  uint32_t apsr() const {
    return uint32_t(n) << 31 | uint32_t(z) << 30 | uint32_t(c) << 29 | uint32_t(v) << 28 |
           uint32_t(q) << 27 | (ge & 0xf) << 16 | uint32_t(thumb) << 5 | 0x10 /* USR mode */;
  }
};

enum class StopReason {
  kRunning,
  kExited,          // guest called exit/exit_group
  kUndefined,       // instruction we don't implement (yet)
  kUnsupported,     // something we know about but deliberately don't do
};

// One guest program: address space, a single thread, and kernel-side state.
struct Process {
  GuestMemory mem;
  Cpu cpu;

  uint32_t brk_start = 0;
  uint32_t brk_cur = 0;

  StopReason stop = StopReason::kRunning;
  int exit_code = 0;
  std::string stop_message;

  // Host directory that guest absolute paths resolve into (an Android
  // system tree, e.g. one made by tools/fetch-android-sysroot.sh).
  std::string root;
  std::string exe_path;  // host path of the main executable
  std::string runner;    // host path of oldrun itself, for guest execve

  GuestSignals signals;

  bool strace = false;
  uint64_t instructions = 0;

  bool running() const { return stop == StopReason::kRunning; }
  void halt(StopReason why, std::string msg) {
    stop = why;
    stop_message = std::move(msg);
  }
};

}  // namespace olddog
