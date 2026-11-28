// SPDX-License-Identifier: Apache-2.0
//
// Guest signals, following arch/arm/kernel/signal.c: the same frame layouts
// (struct sigframe / struct rt_sigframe, ucontext, sigcontext and the VFP
// block in uc_regspace), so handlers that inspect or edit the interrupted
// context (crash reporters, Mono's null-check handler) see what they expect.

#include "signals.h"

#include <signal.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <string>

#include "process.h"

namespace olddog {
namespace {

constexpr uint32_t kSaSiginfo = 0x4, kSaOnstack = 0x08000000, kSaRestart = 0x10000000,
                   kSaNodefer = 0x40000000, kSaResethand = 0x80000000, kSaRestorer = 0x04000000;
constexpr uint32_t kVectors = 0xffff0000;
constexpr uint32_t kSigreturnCode = kVectors + 0x500, kRtSigreturnCode = kVectors + 0x508;

SharedState* g_shared = nullptr;  // the process whose host signals we forward
thread_local Process* t_thread = nullptr;

uint64_t bit_of(int sig) { return 1ull << (sig - 1); }

void host_handler(int sig, siginfo_t* si, void*) {
  SharedState* sh = g_shared;
  if (!sh || sig < 1 || sig > 64) return;
  auto& inf = sh->info[sig];
  inf.code = si->si_code;
  inf.pid = uint32_t(si->si_pid);
  inf.uid = uint32_t(si->si_uid);
  inf.status = si->si_status;
  // tgkill/tkill target one thread: the host delivered it to that thread.
  if (si->si_code == SI_TKILL && t_thread)
    __atomic_or_fetch(&t_thread->signals.pending, bit_of(sig), __ATOMIC_SEQ_CST);
  else
    __atomic_or_fetch(&sh->pending, bit_of(sig), __ATOMIC_SEQ_CST);
}

// Host-side disposition mirrors the guest's, so the host kernel applies the
// same default actions and the guest sees the signals it handles.
void update_host_disposition(Process& p, int sig) {
  if (sig == SIGKILL || sig == SIGSTOP || sig == SIGSEGV || sig == SIGBUS) return;  // faults are oldrun's
  const auto& a = p.signals.actions[sig];
  struct sigaction sa {};
  sigemptyset(&sa.sa_mask);
  if (a.handler == 0) {
    sa.sa_handler = SIG_DFL;
  } else if (a.handler == 1) {
    sa.sa_handler = SIG_IGN;
  } else {
    sa.sa_sigaction = host_handler;
    sa.sa_flags = SA_SIGINFO | ((a.flags & kSaRestart) ? SA_RESTART : 0);
  }
  sigaction(sig, &sa, nullptr);
}

// Default action for a signal the guest doesn't handle.
void default_action(Process& p, int sig) {
  switch (sig) {
    case SIGCHLD: case SIGURG: case SIGWINCH: case SIGCONT: return;  // ignore
    case SIGSTOP: case SIGTSTP: case SIGTTIN: case SIGTTOU: return;  // job control: not emulated
    default:
      p.exit_code = 128 + sig;
      p.halt(StopReason::kExited, "guest terminated by signal " + std::to_string(sig) + " (" + strsignal(sig) + ")");
  }
}

// ---- frame layout (arch/arm/include/asm/ucontext.h, sigcontext.h) --------------
constexpr uint32_t kSiginfoSize = 128;
constexpr uint32_t kUcFlags = 0, kUcLink = 4, kUcStack = 8, kUcMcontext = 20, kUcSigmask = 104, kUcRegspace = 232;
constexpr uint32_t kUcSize = kUcRegspace + 512;
constexpr uint32_t kVfpMagic = 0x56465001, kVfpSize = 0x120;

uint32_t cpsr_of(const Cpu& c) {
  uint32_t v = c.apsr();
  v |= uint32_t(c.itstate & 3) << 25 | uint32_t(c.itstate >> 2) << 10;
  return v;
}
void set_cpsr(Cpu& c, uint32_t v) {
  c.n = v >> 31 & 1;
  c.z = v >> 30 & 1;
  c.c = v >> 29 & 1;
  c.v = v >> 28 & 1;
  c.q = v >> 27 & 1;
  c.ge = v >> 16 & 0xf;
  c.thumb = v >> 5 & 1;
  c.itstate = uint8_t(((v >> 25) & 3) | ((v >> 10) & 0x3f) << 2);
}

void write_ucontext(Process& p, uint32_t uc, uint64_t old_mask, uint32_t fault_addr, int sig) {
  GuestMemory& m = p.mem;
  const Cpu& c = p.cpu;
  std::memset(m.host(uc), 0, kUcSize);
  m.write<uint32_t>(uc + kUcFlags, 0);
  m.write<uint32_t>(uc + kUcLink, 0);
  m.write<uint32_t>(uc + kUcStack, p.signals.altstack_sp);
  m.write<uint32_t>(uc + kUcStack + 4, p.signals.altstack_flags);
  m.write<uint32_t>(uc + kUcStack + 8, p.signals.altstack_size);
  const uint32_t sc = uc + kUcMcontext;
  m.write<uint32_t>(sc + 0, sig == SIGSEGV || sig == SIGBUS ? 14 : 0);  // trap_no
  m.write<uint32_t>(sc + 4, 0);                                      // error_code
  m.write<uint32_t>(sc + 8, uint32_t(old_mask));                     // oldmask
  for (int i = 0; i < 16; ++i) m.write<uint32_t>(sc + 12 + 4 * uint32_t(i), c.r[i]);  // r0..r10, fp, ip, sp, lr, pc
  m.write<uint32_t>(sc + 76, cpsr_of(c));
  m.write<uint32_t>(sc + 80, fault_addr);
  m.write<uint64_t>(uc + kUcSigmask, old_mask);
  // VFP state block, then a zero terminator.
  const uint32_t vfp = uc + kUcRegspace;
  m.write<uint32_t>(vfp, kVfpMagic);
  m.write<uint32_t>(vfp + 4, kVfpSize);
  for (int i = 0; i < 32; ++i) m.write<uint64_t>(vfp + 8 + 8 * uint32_t(i), c.d[i]);
  m.write<uint32_t>(vfp + 8 + 256, c.fpscr);
  m.write<uint32_t>(vfp + 8 + 264, 0x40000000);  // fpexc: EN
}

void read_ucontext(Process& p, uint32_t uc) {
  GuestMemory& m = p.mem;
  Cpu& c = p.cpu;
  const uint32_t sc = uc + kUcMcontext;
  for (int i = 0; i < 16; ++i) c.r[i] = m.read<uint32_t>(sc + 12 + 4 * uint32_t(i));
  set_cpsr(c, m.read<uint32_t>(sc + 76));
  c.r[15] &= c.thumb ? ~1u : ~3u;
  p.signals.blocked = m.read<uint64_t>(uc + kUcSigmask) & ~(bit_of(SIGKILL) | bit_of(SIGSTOP));
  const uint32_t vfp = uc + kUcRegspace;
  if (m.read<uint32_t>(vfp) == kVfpMagic) {
    for (int i = 0; i < 32; ++i) c.d[i] = m.read<uint64_t>(vfp + 8 + 8 * uint32_t(i));
    c.fpscr = m.read<uint32_t>(vfp + 8 + 256);
  }
}

void write_siginfo(Process& p, uint32_t at, int sig) {
  GuestMemory& m = p.mem;
  const auto& inf = p.signals.info[sig];
  std::memset(m.host(at), 0, kSiginfoSize);
  m.write<int32_t>(at + 0, sig);
  m.write<int32_t>(at + 4, 0);
  m.write<int32_t>(at + 8, inf.code);
  if (sig == SIGSEGV || sig == SIGBUS || sig == SIGILL || sig == SIGFPE) {
    m.write<uint32_t>(at + 12, inf.addr);
  } else {
    m.write<uint32_t>(at + 12, inf.pid);
    m.write<uint32_t>(at + 16, inf.uid);
    if (sig == SIGCHLD) m.write<int32_t>(at + 20, inf.status);
  }
}

void setup_frame(Process& p, int sig) {
  GuestSignals& s = p.signals;
  GuestSignals::Action& a = s.actions[sig];
  Cpu& c = p.cpu;
  const bool rt = a.flags & kSaSiginfo;

  uint32_t sp = c.r[13];
  const bool on_altstack = s.altstack_flags == 0 && sp - s.altstack_sp < s.altstack_size;
  if ((a.flags & kSaOnstack) && s.altstack_flags == 0 && !on_altstack) sp = s.altstack_sp + s.altstack_size;
  const uint32_t frame_size = rt ? kSiginfoSize + kUcSize : kUcSize + 8;
  sp = (sp - frame_size) & ~7u;

  const uint64_t old_mask = s.restore_mask_after_delivery ? s.saved_mask : s.blocked;
  s.restore_mask_after_delivery = false;

  s.delivering = true;  // a fault while writing the frame is fatal, as on Linux
  uint32_t uc;
  if (rt) {
    write_siginfo(p, sp, sig);
    uc = sp + kSiginfoSize;
  } else {
    uc = sp;
  }
  write_ucontext(p, uc, old_mask, s.info[sig].addr, sig);
  s.delivering = false;

  s.blocked |= a.mask | ((a.flags & kSaNodefer) ? 0 : bit_of(sig));
  s.blocked &= ~(bit_of(SIGKILL) | bit_of(SIGSTOP));

  const uint32_t handler = a.handler;
  c.r[0] = uint32_t(sig);
  c.r[1] = rt ? sp : 0;
  c.r[2] = rt ? uc : 0;
  c.r[13] = sp;
  c.r[14] = (a.flags & kSaRestorer) ? a.restorer : (rt ? kRtSigreturnCode : kSigreturnCode);
  c.thumb = handler & 1;
  c.itstate = 0;
  c.r[15] = handler & ~1u;
  if (a.flags & kSaResethand) {
    a = GuestSignals::Action{};
    update_host_disposition(p, sig);
  }
}

}  // namespace

void set_signal_thread(Process* p) { t_thread = p; }

namespace {
void on_host_fault(int sig, siginfo_t* info, void*) {
  Process* t = t_thread;
  if (t && t->mem.contains_host(info->si_addr)) {
    auto guest_addr = uint32_t(static_cast<uint8_t*>(info->si_addr) - t->mem.base());
    if (queue_guest_fault(*t, sig, guest_addr)) siglongjmp(t->signals.fault_jmp, 1);
    char buf[160];
    int n = snprintf(buf, sizeof buf, "oldrun: guest memory fault: address 0x%08x at pc=0x%08x\n", guest_addr,
                     t->cpu.r[15]);
    (void)!write(2, buf, size_t(n));
    _exit(128 + sig);
  }
  signal(sig, SIG_DFL);
  raise(sig);
}
}  // namespace

void install_fault_handler() {
  struct sigaction sa {};
  sa.sa_sigaction = on_host_fault;
  sa.sa_flags = SA_SIGINFO | SA_NODEFER;  // we may longjmp out of the handler
  sigaction(SIGSEGV, &sa, nullptr);
  sigaction(SIGBUS, &sa, nullptr);
}

void map_vectors_page(Process& p) {
  g_shared = p.shared.get();
  GuestMemory& m = p.mem;
  m.map_fixed(kVectors, GuestMemory::kPageSize, kProtRead | kProtWrite);
  auto put = [&](uint32_t addr, std::initializer_list<uint32_t> code) {
    for (uint32_t w : code) m.write<uint32_t>(addr, w), addr += 4;
  };
  put(kSigreturnCode, {0xe3a07077, 0xef000000});    // mov r7, #119 (sigreturn); svc #0
  put(kRtSigreturnCode, {0xe3a070ad, 0xef000000});  // mov r7, #173 (rt_sigreturn); svc #0
  put(kVectors + 0xfa0, {0xf57ff05b, 0xe12fff1e});  // __kuser_memory_barrier: dmb ish; bx lr
  // __kuser_cmpxchg(oldval r0, newval r1, ptr r2): r0 = 0 and C set on success
  put(kVectors + 0xfc0, {0xe1923f9f, 0xe0533000, 0x01823f91, 0x03330001, 0x0afffffa, 0xe2730000, 0xe12fff1e});
  put(kVectors + 0xfe0, {0xee1d0f70, 0xe12fff1e});  // __kuser_get_tls: mrc p15,0,r0,c13,c0,3; bx lr
  m.write<uint32_t>(kVectors + 0xffc, 3);            // __kuser_helper_version
  m.protect(kVectors, GuestMemory::kPageSize, kProtRead | kProtExec);
}

void deliver_pending_signal(Process& p) {
  GuestSignals& s = p.signals;
  const uint64_t ready = (s.pending | *s.shared_pending) & ~s.blocked;
  if (!ready) return;
  // Lowest-numbered first, like Linux (synchronous faults are queued alone).
  const int sig = __builtin_ctzll(ready) + 1;
  if (s.pending & bit_of(sig)) {
    __atomic_and_fetch(&s.pending, ~bit_of(sig), __ATOMIC_SEQ_CST);
  } else {
    // Process-directed: claim it, or let the thread that got there first have it.
    uint64_t before = __atomic_fetch_and(s.shared_pending, ~bit_of(sig), __ATOMIC_SEQ_CST);
    if (!(before & bit_of(sig))) return;
  }
  const auto& a = s.actions[sig];
  if (a.handler == 1) return;  // ignored
  if (a.handler == 0) return default_action(p, sig);
  setup_frame(p, sig);
}

void raise_guest_signal(Process& p, int sig, bool thread_directed) {
  if (sig <= 0 || sig > 64) return;
  const auto& a = p.signals.actions[sig];
  if (a.handler == 1 && sig != SIGKILL) return;
  if ((a.handler == 0 || sig == SIGKILL) && !(p.signals.blocked & bit_of(sig))) return default_action(p, sig);
  auto& inf = p.signals.info[sig];
  inf.code = thread_directed ? SI_TKILL : SI_USER;
  inf.pid = uint32_t(getpid());
  inf.uid = 10000;
  __atomic_or_fetch(thread_directed ? &p.signals.pending : p.signals.shared_pending, bit_of(sig), __ATOMIC_SEQ_CST);
}

bool queue_guest_fault(Process& p, int sig, uint32_t fault_addr) {
  GuestSignals& s = p.signals;
  if (!s.fault_jmp_armed || s.delivering) return false;
  const auto& a = s.actions[sig];
  if (a.handler <= 1 || (s.blocked & bit_of(sig))) return false;
  s.info[sig] = GuestSignals::Info{};
  s.info[sig].code = 1;  // SEGV_MAPERR / BUS_ADRALN
  s.info[sig].addr = fault_addr;
  __atomic_or_fetch(&s.pending, bit_of(sig), __ATOMIC_SEQ_CST);
  return true;
}

bool queue_guest_sigill(Process& p) {
  GuestSignals& s = p.signals;
  const auto& a = s.actions[SIGILL];
  if (a.handler <= 1 || (s.blocked & bit_of(SIGILL))) return false;
  s.info[SIGILL] = GuestSignals::Info{};
  s.info[SIGILL].code = 1;  // ILL_ILLOPC
  s.info[SIGILL].addr = p.cpu.r[15];
  p.stop = StopReason::kRunning;
  p.stop_message.clear();
  setup_frame(p, SIGILL);
  return true;
}

int32_t sys_rt_sigaction(Process& p, uint32_t sig, uint32_t act, uint32_t oldact, uint32_t size) {
  if (sig < 1 || sig > 64 || size != 8) return -EINVAL;
  GuestMemory& m = p.mem;
  auto& a = p.signals.actions[sig];
  // struct sigaction (kernel, ARM): handler, flags, restorer, mask (64-bit)
  if (oldact) {
    m.write<uint32_t>(oldact, a.handler);
    m.write<uint32_t>(oldact + 4, a.flags);
    m.write<uint32_t>(oldact + 8, a.restorer);
    m.write<uint64_t>(oldact + 12, a.mask);
  }
  if (act) {
    if (sig == SIGKILL || sig == SIGSTOP) return -EINVAL;
    a.handler = m.read<uint32_t>(act);
    a.flags = m.read<uint32_t>(act + 4);
    a.restorer = m.read<uint32_t>(act + 8);
    a.mask = m.read<uint64_t>(act + 12);
    update_host_disposition(p, int(sig));
    if (a.handler == 1) {
      __atomic_and_fetch(&p.signals.pending, ~bit_of(int(sig)), __ATOMIC_SEQ_CST);
      __atomic_and_fetch(p.signals.shared_pending, ~bit_of(int(sig)), __ATOMIC_SEQ_CST);
    }
  }
  return 0;
}

int32_t sys_sigaction(Process& p, uint32_t sig, uint32_t act, uint32_t oldact) {
  if (sig < 1 || sig > 64) return -EINVAL;
  GuestMemory& m = p.mem;
  auto& a = p.signals.actions[sig];
  // struct old_sigaction (ARM): handler, mask (32-bit), flags, restorer
  if (oldact) {
    m.write<uint32_t>(oldact, a.handler);
    m.write<uint32_t>(oldact + 4, uint32_t(a.mask));
    m.write<uint32_t>(oldact + 8, a.flags);
    m.write<uint32_t>(oldact + 12, a.restorer);
  }
  if (act) {
    if (sig == SIGKILL || sig == SIGSTOP) return -EINVAL;
    a.handler = m.read<uint32_t>(act);
    a.mask = m.read<uint32_t>(act + 4);
    a.flags = m.read<uint32_t>(act + 8);
    a.restorer = m.read<uint32_t>(act + 12);
    update_host_disposition(p, int(sig));
    if (a.handler == 1) {
      __atomic_and_fetch(&p.signals.pending, ~bit_of(int(sig)), __ATOMIC_SEQ_CST);
      __atomic_and_fetch(p.signals.shared_pending, ~bit_of(int(sig)), __ATOMIC_SEQ_CST);
    }
  }
  return 0;
}

int32_t sys_sigprocmask(Process& p, uint32_t how, uint32_t set, uint32_t oldset) {
  GuestMemory& m = p.mem;
  const uint64_t old = p.signals.blocked;
  if (set) {
    const uint64_t v = m.read<uint32_t>(set);
    switch (how) {
      case 0: p.signals.blocked |= v; break;
      case 1: p.signals.blocked &= ~v; break;
      case 2: p.signals.blocked = (p.signals.blocked & ~0xffffffffull) | v; break;
      default: return -EINVAL;
    }
    p.signals.blocked &= ~(bit_of(SIGKILL) | bit_of(SIGSTOP));
  }
  if (oldset) m.write<uint32_t>(oldset, uint32_t(old));
  return 0;
}

int32_t sys_rt_sigprocmask(Process& p, uint32_t how, uint32_t set, uint32_t oldset, uint32_t size) {
  if (size != 8) return -EINVAL;
  GuestMemory& m = p.mem;
  const uint64_t old = p.signals.blocked;
  if (set) {
    const uint64_t v = m.read<uint64_t>(set);
    switch (how) {
      case 0: p.signals.blocked |= v; break;   // SIG_BLOCK
      case 1: p.signals.blocked &= ~v; break;  // SIG_UNBLOCK
      case 2: p.signals.blocked = v; break;    // SIG_SETMASK
      default: return -EINVAL;
    }
    p.signals.blocked &= ~(bit_of(SIGKILL) | bit_of(SIGSTOP));
  }
  if (oldset) m.write<uint64_t>(oldset, old);
  return 0;
}

// Sleeps the host until some signal is pending for the guest.
static void wait_for_signal(Process& p) {
  sigset_t all, old;
  sigfillset(&all);
  sigdelset(&all, SIGSEGV);
  sigdelset(&all, SIGBUS);
  sigprocmask(SIG_BLOCK, &all, &old);
  while (!signal_deliverable(p.signals)) {
    sigset_t none;
    sigemptyset(&none);
    sigsuspend(&none);
  }
  sigprocmask(SIG_SETMASK, &old, nullptr);
}

int32_t sys_rt_sigsuspend(Process& p, uint32_t mask_addr, uint32_t size) {
  if (size != 8) return -EINVAL;
  GuestSignals& s = p.signals;
  s.saved_mask = s.blocked;
  s.restore_mask_after_delivery = true;
  s.blocked = p.mem.read<uint64_t>(mask_addr) & ~(bit_of(SIGKILL) | bit_of(SIGSTOP));
  wait_for_signal(p);
  return -EINTR;  // the handler runs next; its frame restores the old mask
}

int32_t sys_pause(Process& p) {
  wait_for_signal(p);
  return -EINTR;
}

int32_t sys_rt_sigpending(Process& p, uint32_t set, uint32_t size) {
  if (size != 8) return -EINVAL;
  p.mem.write<uint64_t>(set, (p.signals.pending | *p.signals.shared_pending) & p.signals.blocked);
  return 0;
}

int32_t sys_sigaltstack(Process& p, uint32_t ss, uint32_t old_ss) {
  GuestMemory& m = p.mem;
  GuestSignals& s = p.signals;
  if (old_ss) {
    m.write<uint32_t>(old_ss, s.altstack_sp);
    m.write<uint32_t>(old_ss + 4, s.altstack_flags);
    m.write<uint32_t>(old_ss + 8, s.altstack_size);
  }
  if (ss) {
    const uint32_t flags = m.read<uint32_t>(ss + 4);
    if (flags & 2) {  // SS_DISABLE
      s.altstack_flags = 2;
      s.altstack_sp = s.altstack_size = 0;
    } else {
      s.altstack_sp = m.read<uint32_t>(ss);
      s.altstack_size = m.read<uint32_t>(ss + 8);
      s.altstack_flags = 0;
    }
  }
  return 0;
}

int32_t sys_sigreturn(Process& p, bool rt) {
  const uint32_t sp = p.cpu.r[13];
  const uint32_t uc = rt ? sp + kSiginfoSize : sp;
  read_ucontext(p, uc);
  if (rt) {  // restore the alternate stack setting too
    GuestMemory& m = p.mem;
    const uint32_t flags = m.read<uint32_t>(uc + kUcStack + 4);
    if (!(flags & 2)) {
      p.signals.altstack_sp = m.read<uint32_t>(uc + kUcStack);
      p.signals.altstack_size = m.read<uint32_t>(uc + kUcStack + 8);
    }
  }
  return int32_t(p.cpu.r[0]);  // r0 is restored with everything else
}

}  // namespace olddog
