// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <condition_variable>
#include <functional>
#include <cstdint>
#include <memory>
#include <mutex>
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

  // Exclusive monitor for LDREX/STREX. STREX is emulated as a host
  // compare-and-swap against the value LDREX saw, so it is atomic between
  // guest threads.
  bool excl_valid = false;
  uint32_t excl_addr = 0;
  uint64_t excl_value = 0;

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

// State shared by every thread of one guest process.
struct SharedState {
  GuestMemory mem;

  uint32_t brk_start = 0;
  uint32_t brk_cur = 0;
  std::mutex mm_lock;  // serialises mmap/munmap/mprotect/brk

  // Host directory that guest absolute paths resolve into (an Android
  // system tree, e.g. one made by tools/fetch-android-sysroot.sh).
  std::string root;
  std::string exe_path;  // host path of the main executable
  std::string runner;    // host path of oldrun itself, for guest execve
  bool strace = false;

  // Signal dispositions and process-directed pending signals.
  GuestSignals::Action actions[65];
  GuestSignals::Info info[65];
  volatile uint64_t pending = 0;

  // Host services: `svc #0xd0xxxx` in ARM code calls thunk_handler(thread, xxxx)
  // instead of the kernel (see runtime.h). Unset for plain programs.
  std::function<void(Process&, uint32_t)> thunk_handler;

  // Threads. The process ends when the last one exits.
  std::mutex threads_lock;
  std::condition_variable threads_done;
  int live_threads = 1;
  int last_exit_code = 0;
};

// One guest thread: its registers and signal mask, plus references to the
// process-wide state so code can say p.mem, p.root and so on.
struct Process {
  Process() : Process(std::make_shared<SharedState>()) {}
  explicit Process(std::shared_ptr<SharedState> s)
      : shared(std::move(s)),
        mem(shared->mem),
        brk_start(shared->brk_start),
        brk_cur(shared->brk_cur),
        root(shared->root),
        exe_path(shared->exe_path),
        runner(shared->runner),
        strace(shared->strace) {
    signals.actions = shared->actions;
    signals.info = shared->info;
    signals.shared_pending = &shared->pending;
  }
  Process(const Process&) = delete;
  Process& operator=(const Process&) = delete;

  std::shared_ptr<SharedState> shared;
  GuestMemory& mem;
  uint32_t& brk_start;
  uint32_t& brk_cur;
  std::string& root;
  std::string& exe_path;
  std::string& runner;
  bool& strace;

  Cpu cpu;
  GuestSignals signals;
  int32_t tid = 0;               // guest thread id (the host thread's tid)
  uint32_t clear_child_tid = 0;  // CLONE_CHILD_CLEARTID / set_tid_address

  StopReason stop = StopReason::kRunning;
  int exit_code = 0;
  std::string stop_message;
  uint64_t instructions = 0;
  bool returning = false;  // a host->guest call reached its return thunk

  bool running() const { return stop == StopReason::kRunning; }
  void halt(StopReason why, std::string msg) {
    stop = why;
    stop_message = std::move(msg);
  }
};

}  // namespace olddog
