// SPDX-License-Identifier: Apache-2.0
//
// oldrun: run a 32-bit ARM Linux executable on a 64-bit host.
//
//   oldrun [--root DIR] [--strace] [--stats] program [args...]

#include <signal.h>
#include <unistd.h>

#include <chrono>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "elf_loader.h"
#include "interpreter.h"

extern char** environ;

namespace {

// Turns host segfaults inside the guest address space into a guest signal
// (if the guest handles it) or a readable report.
void on_fault(int sig, siginfo_t* info, void*) {
  olddog::Process* t = olddog::current_thread();
  if (t && t->mem.contains_host(info->si_addr)) {
    auto guest_addr = uint32_t(static_cast<uint8_t*>(info->si_addr) - t->mem.base());
    if (olddog::queue_guest_fault(*t, sig, guest_addr)) siglongjmp(t->signals.fault_jmp, 1);
    char buf[160];
    int n = std::snprintf(buf, sizeof buf,
                          "oldrun: guest memory fault: address 0x%08" PRIx32 " at pc=0x%08" PRIx32 "\n",
                          guest_addr, t->cpu.r[15]);
    (void)!write(2, buf, size_t(n));
    _exit(128 + sig);
  }
  signal(sig, SIG_DFL);
  raise(sig);
}

}  // namespace

int main(int argc, char** argv) {
  bool strace = false, stats = false, guest_env_from_host = false;
  std::string root, argv0;
  int i = 1;
  for (; i < argc && argv[i][0] == '-'; ++i) {
    if (!std::strcmp(argv[i], "--strace")) strace = true;
    else if (!std::strcmp(argv[i], "--root") && i + 1 < argc) root = argv[++i];
    else if (!std::strcmp(argv[i], "--argv0") && i + 1 < argc) argv0 = argv[++i];  // used by guest execve
    else if (!std::strcmp(argv[i], "--guest-env")) guest_env_from_host = true;     // used by guest execve
    else if (!std::strcmp(argv[i], "--stats")) stats = true;
    else {
      std::fprintf(stderr, "oldrun: unknown option %s\n", argv[i]);
      return 2;
    }
  }
  if (i >= argc) {
    std::fprintf(stderr, "usage: oldrun [--root DIR] [--strace] [--stats] program [args...]\n");
    return 2;
  }

  auto* p = new olddog::Process();
  p->strace = strace;
  p->tid = getpid();
  // Absolute paths keep working after we chdir into the root below.
  auto absolute = [](const std::string& path) {
    char buf[4096];
    return realpath(path.c_str(), buf) ? std::string(buf) : path;
  };
  if (!root.empty()) root = absolute(root);
  p->root = root;
  p->runner = absolute("/proc/self/exe");

  struct sigaction sa {};
  sa.sa_sigaction = on_fault;
  sa.sa_flags = SA_SIGINFO | SA_NODEFER;  // we may longjmp out of the handler
  sigaction(SIGSEGV, &sa, nullptr);
  sigaction(SIGBUS, &sa, nullptr);

  std::vector<std::string> guest_argv(argv + i, argv + argc);
  // Absolute but with symlinks kept: multi-call binaries like toybox pick
  // their applet from argv[0] (/system/bin/ls -> toybox).
  std::string program = argv[i];
  if (!program.empty() && program[0] != '/') {
    char cwd[4096];
    if (getcwd(cwd, sizeof cwd)) program = std::string(cwd) + "/" + program;
  }
  if (!argv0.empty()) guest_argv[0] = argv0;
  else if (!root.empty() && program.compare(0, root.size(), root) == 0) guest_argv[0] = program.substr(root.size());
  // A minimal Android-like environment rather than the host's.
  std::vector<std::string> guest_env = {"PATH=/system/bin", "ANDROID_ROOT=/system", "ANDROID_DATA=/data",
                                        "HOME=/data", "TMPDIR=/data/local/tmp", "LANG=C"};
  for (char** e = environ; *e; ++e)
    if (!std::strncmp(*e, "OLDDOG_", 7)) guest_env.emplace_back(*e + 7);  // OLDDOG_FOO=x -> FOO=x
  if (guest_env_from_host) {
    guest_env.clear();
    for (char** e = environ; *e; ++e) guest_env.emplace_back(*e);
  }
  // A guest started from outside its root begins at "/"; one started by a
  // guest execve keeps the cwd it inherited.
  if (!root.empty() && !guest_env_from_host) {
    char cwd[4096];
    if (!getcwd(cwd, sizeof cwd) || std::string(cwd).compare(0, root.size(), root) != 0) (void)!chdir(root.c_str());
  }

  std::string error;
  if (!olddog::load_elf(*p, program, guest_argv, guest_env, &error)) {
    std::fprintf(stderr, "oldrun: %s: %s\n", argv[i], error.c_str());
    return 126;
  }

  auto t0 = std::chrono::steady_clock::now();
  olddog::run(*p);
  // If the main thread left with exit() while others still run, the process
  // lives on until the last thread exits (as on Linux).
  if (p->stop == olddog::StopReason::kExited) {
    auto& sh = *p->shared;
    std::unique_lock<std::mutex> lk(sh.threads_lock);
    sh.last_exit_code = p->exit_code;
    if (--sh.live_threads > 0) {
      sh.threads_done.wait(lk, [&] { return sh.live_threads == 0; });
      p->exit_code = sh.last_exit_code;
    }
  }
  double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

  if (stats) {
    std::fprintf(stderr, "[oldrun] %" PRIu64 " instructions in %.3fs (%.1f MIPS)\n", p->instructions, secs,
                 secs > 0 ? double(p->instructions) / secs / 1e6 : 0.0);
  }
  if (p->stop == olddog::StopReason::kExited) return p->exit_code;
  std::fprintf(stderr, "oldrun: %s\n", p->stop_message.c_str());
  return p->stop == olddog::StopReason::kUndefined ? 132 : 134;
}
