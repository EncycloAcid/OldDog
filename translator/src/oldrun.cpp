// SPDX-License-Identifier: Apache-2.0
//
// oldrun: run a 32-bit ARM Linux executable on a 64-bit host.
//
//   oldrun [--strace] [--stats] program [args...]

#include <signal.h>
#include <unistd.h>

#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "elf_loader.h"
#include "interpreter.h"

extern char** environ;

namespace {

olddog::Process* g_process = nullptr;

// Turns host segfaults inside the guest address space into a readable report.
void on_fault(int sig, siginfo_t* info, void*) {
  if (g_process && g_process->mem.contains_host(info->si_addr)) {
    auto guest_addr = uint32_t(static_cast<uint8_t*>(info->si_addr) - g_process->mem.base());
    char buf[160];
    int n = std::snprintf(buf, sizeof buf,
                          "oldrun: guest memory fault: address 0x%08" PRIx32 " at pc=0x%08" PRIx32 "\n",
                          guest_addr, g_process->cpu.r[15]);
    (void)!write(2, buf, size_t(n));
    _exit(128 + sig);
  }
  signal(sig, SIG_DFL);
  raise(sig);
}

}  // namespace

int main(int argc, char** argv) {
  bool strace = false, stats = false;
  int i = 1;
  for (; i < argc && argv[i][0] == '-'; ++i) {
    if (!std::strcmp(argv[i], "--strace")) strace = true;
    else if (!std::strcmp(argv[i], "--stats")) stats = true;
    else {
      std::fprintf(stderr, "oldrun: unknown option %s\n", argv[i]);
      return 2;
    }
  }
  if (i >= argc) {
    std::fprintf(stderr, "usage: oldrun [--strace] [--stats] program [args...]\n");
    return 2;
  }

  auto* p = new olddog::Process();
  p->strace = strace;
  g_process = p;

  struct sigaction sa {};
  sa.sa_sigaction = on_fault;
  sa.sa_flags = SA_SIGINFO;
  sigaction(SIGSEGV, &sa, nullptr);
  sigaction(SIGBUS, &sa, nullptr);

  std::vector<std::string> guest_argv(argv + i, argv + argc);
  std::vector<std::string> guest_env;
  for (char** e = environ; *e; ++e) guest_env.emplace_back(*e);

  std::string error;
  if (!olddog::load_elf(*p, argv[i], guest_argv, guest_env, &error)) {
    std::fprintf(stderr, "oldrun: %s: %s\n", argv[i], error.c_str());
    return 126;
  }

  auto t0 = std::chrono::steady_clock::now();
  olddog::run(*p);
  double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

  if (stats) {
    std::fprintf(stderr, "[oldrun] %" PRIu64 " instructions in %.3fs (%.1f MIPS)\n", p->instructions, secs,
                 secs > 0 ? double(p->instructions) / secs / 1e6 : 0.0);
  }
  if (p->stop == olddog::StopReason::kExited) return p->exit_code;
  std::fprintf(stderr, "oldrun: %s\n", p->stop_message.c_str());
  return p->stop == olddog::StopReason::kUndefined ? 132 : 134;
}
