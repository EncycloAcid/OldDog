// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <csetjmp>
#include <cstdint>

namespace olddog {

struct Process;

// Guest signal state for one (single-threaded) guest process.
struct GuestSignals {
  struct Action {
    uint32_t handler = 0;  // 0 = SIG_DFL, 1 = SIG_IGN, else a guest function
    uint32_t flags = 0;
    uint32_t restorer = 0;
    uint64_t mask = 0;
  };
  Action actions[65];
  uint64_t blocked = 0;
  volatile uint64_t pending = 0;  // set from host signal handlers
  struct Info {
    int32_t code = 0;
    uint32_t pid = 0, uid = 0;
    int32_t status = 0;
    uint32_t addr = 0;
  } info[65];

  uint32_t altstack_sp = 0, altstack_size = 0, altstack_flags = 2 /* SS_DISABLE */;

  // rt_sigsuspend: the mask to put back once the handler returns.
  bool restore_mask_after_delivery = false;
  uint64_t saved_mask = 0;

  // Synchronous faults (guest SIGSEGV/SIGBUS) longjmp back to the run loop.
  sigjmp_buf fault_jmp;
  volatile bool fault_jmp_armed = false;
  volatile bool delivering = false;
};

// Maps the kernel "vectors" page at 0xffff0000: the kuser helpers that old
// ARMv5 code (and libgcc's __sync_* fallbacks) call for TLS and atomics, plus
// the sigreturn trampolines used when a handler has no SA_RESTORER.
void map_vectors_page(Process& p);

// True if any unblocked signal is pending (cheap; checked every instruction).
inline bool signal_deliverable(const GuestSignals& s) { return (s.pending & ~s.blocked) != 0; }

// Delivers one pending, unblocked signal: runs its default action or builds a
// Linux-compatible signal frame and redirects the guest to its handler.
void deliver_pending_signal(Process& p);

// Queues a signal the guest sent itself (kill/tgkill/raise). Applies default
// actions for SIG_DFL signals immediately.
void raise_guest_signal(Process& p, int sig, int32_t code = 0 /* SI_USER */);

// Called from the host SIGSEGV/SIGBUS handler for a fault inside guest memory.
// Returns true if the guest has a handler, in which case the fault is queued
// and the caller must siglongjmp(p.signals.fault_jmp, 1).
bool queue_guest_fault(Process& p, int sig, uint32_t fault_addr);

// SIGILL for an instruction the interpreter can't execute, if the guest
// handles it (some code probes for CPU features this way). Returns true if
// the guest will run its handler.
bool queue_guest_sigill(Process& p);

// Syscalls.
int32_t sys_rt_sigaction(Process& p, uint32_t sig, uint32_t act, uint32_t oldact, uint32_t size);
// Pre-RT sigaction (syscall 67), which 32-bit bionic's sigaction() uses.
int32_t sys_sigaction(Process& p, uint32_t sig, uint32_t act, uint32_t oldact);
int32_t sys_sigprocmask(Process& p, uint32_t how, uint32_t set, uint32_t oldset);
int32_t sys_rt_sigprocmask(Process& p, uint32_t how, uint32_t set, uint32_t oldset, uint32_t size);
int32_t sys_rt_sigsuspend(Process& p, uint32_t mask_addr, uint32_t size);
int32_t sys_rt_sigpending(Process& p, uint32_t set, uint32_t size);
int32_t sys_sigaltstack(Process& p, uint32_t ss, uint32_t old_ss);
int32_t sys_sigreturn(Process& p, bool rt);
int32_t sys_pause(Process& p);

}  // namespace olddog
