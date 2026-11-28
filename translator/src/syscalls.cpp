// SPDX-License-Identifier: Apache-2.0
#include "syscalls.h"

#include <dirent.h>
#include <sched.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/resource.h>
#include <sys/syscall.h>

#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <poll.h>
#include <sys/random.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "elf_loader.h"
#include "interpreter.h"

namespace olddog {
namespace {

// ARM EABI syscall numbers (arch/arm/tools/syscall.tbl).
enum : uint32_t {
  NR_exit = 1, NR_read = 3, NR_write = 4, NR_open = 5, NR_close = 6, NR_lseek = 19,
  NR_getpid = 20, NR_brk = 45, NR_ioctl = 54, NR_gettimeofday = 78, NR_munmap = 91,
  NR_uname = 122, NR_mprotect = 125, NR__llseek = 140, NR_writev = 146, NR_nanosleep = 162,
  NR_rt_sigaction = 174, NR_rt_sigprocmask = 175, NR_sigaltstack = 186, NR_mmap2 = 192,
  NR_stat64 = 195, NR_lstat64 = 196, NR_fstat64 = 197, NR_getuid32 = 199, NR_getgid32 = 200,
  NR_geteuid32 = 201, NR_getegid32 = 202, NR_madvise = 220, NR_gettid = 224, NR_futex = 240,
  NR_exit_group = 248, NR_set_tid_address = 256, NR_clock_gettime = 263, NR_tgkill = 268,
  NR_openat = 322, NR_fstatat64 = 327, NR_set_robust_list = 338, NR_prlimit64 = 369,
  NR_getrandom = 384, NR_clock_gettime64 = 403,
  NR_ARM_cacheflush = 0xf0002, NR_ARM_set_tls = 0xf0005,
  NR_chdir = 12, NR_access = 33, NR_kill = 37, NR_dup = 41, NR_umask = 60, NR_getppid = 64,
  NR_sigaction = 67, NR_fsync = 118, NR_personality = 136, NR_getdents64 = 217, NR_fcntl64 = 221,
  NR_sched_yield = 158, NR_prctl = 172, NR_pread64 = 180, NR_pwrite64 = 181, NR_getcwd = 183,
  NR_ugetrlimit = 191, NR_ftruncate64 = 194, NR_tkill = 238, NR_sched_getaffinity = 242,
  NR_socket = 281, NR_connect = 283, NR_mkdirat = 323, NR_unlinkat = 328, NR_renameat = 329,
  NR_readlinkat = 332, NR_faccessat = 334, NR_dup3 = 358, NR_pipe2 = 359,
  NR_sched_getscheduler = 157, NR_getpgid = 132, NR_setpgid = 57, NR_getsid = 147, NR_setsid = 66,
  NR_rt_sigtimedwait = 177, NR_sigprocmask = 126, NR_readlink = 85, NR_wait4 = 114, NR_fchdir = 133,
  NR_flock = 143, NR_mremap = 163, NR_poll = 168, NR_select = 142, NR_utimensat = 348,
  NR_fork = 2, NR_execve = 11, NR_dup2 = 63, NR_vfork = 190, NR_clone = 120, NR_pipe = 42,
  NR_pselect6 = 335, NR_ppoll = 336, NR_clock_nanosleep = 265, NR_clock_getres = 264,
  NR_rt_sigsuspend = 179, NR_rt_sigpending = 176, NR_sigreturn = 119, NR_rt_sigreturn = 173, NR_pause = 29,
};

// ARM open() flag bits that differ from x86-64 (the low bits are shared).
enum : uint32_t {
  ARM_O_DIRECTORY = 040000, ARM_O_NOFOLLOW = 0100000, ARM_O_DIRECT = 0200000,
  ARM_O_LARGEFILE = 0400000,
};

int host_open_flags(uint32_t g) {
  int h = int(g & ~(ARM_O_DIRECTORY | ARM_O_NOFOLLOW | ARM_O_DIRECT | ARM_O_LARGEFILE));
  if (g & ARM_O_DIRECTORY) h |= O_DIRECTORY;
  if (g & ARM_O_NOFOLLOW) h |= O_NOFOLLOW;
  if (g & ARM_O_DIRECT) h |= O_DIRECT;
  return h;
}

int32_t ret(long r) { return r < 0 ? -errno : int32_t(r); }

// struct stat64 as laid out by the ARM EABI (104 bytes).
void write_stat64(GuestMemory& m, uint32_t addr, const struct stat& st) {
  std::memset(m.host(addr), 0, 104);
  m.write<uint64_t>(addr + 0, uint64_t(st.st_dev));
  m.write<uint32_t>(addr + 12, uint32_t(st.st_ino));
  m.write<uint32_t>(addr + 16, uint32_t(st.st_mode));
  m.write<uint32_t>(addr + 20, uint32_t(st.st_nlink));
  m.write<uint32_t>(addr + 24, uint32_t(st.st_uid));
  m.write<uint32_t>(addr + 28, uint32_t(st.st_gid));
  m.write<uint64_t>(addr + 32, uint64_t(st.st_rdev));
  m.write<int64_t>(addr + 48, int64_t(st.st_size));
  m.write<uint32_t>(addr + 56, uint32_t(st.st_blksize));
  m.write<uint64_t>(addr + 64, uint64_t(st.st_blocks));
  m.write<uint32_t>(addr + 72, uint32_t(st.st_atim.tv_sec));
  m.write<uint32_t>(addr + 76, uint32_t(st.st_atim.tv_nsec));
  m.write<uint32_t>(addr + 80, uint32_t(st.st_mtim.tv_sec));
  m.write<uint32_t>(addr + 84, uint32_t(st.st_mtim.tv_nsec));
  m.write<uint32_t>(addr + 88, uint32_t(st.st_ctim.tv_sec));
  m.write<uint32_t>(addr + 92, uint32_t(st.st_ctim.tv_nsec));
  m.write<uint64_t>(addr + 96, uint64_t(st.st_ino));
}

std::string guest_string(GuestMemory& m, uint32_t addr) {
  return std::string(reinterpret_cast<const char*>(m.host(addr)));
}

// Guest paths: /dev, /proc and /sys are the host's; everything else absolute
// lives in the guest root. Relative paths are relative to the host cwd, which
// oldrun keeps inside the guest root.
std::string resolve(const Process& p, const std::string& path) {
  if (path.compare(0, 5, "/dev/") == 0 || path == "/dev" || path.compare(0, 6, "/proc/") == 0 ||
      path.compare(0, 5, "/sys/") == 0)
    return path;
  return guest_to_host_path(p, path);
}
std::string resolve_at(const Process& p, GuestMemory& m, uint32_t addr) { return resolve(p, guest_string(m, addr)); }
int host_dirfd(uint32_t fd) { return int32_t(fd) == -100 ? AT_FDCWD : int(fd); }

// The guest's own name for its executable (what /proc/self/exe should say).
std::string guest_exe_path(const Process& p) {
  if (!p.root.empty() && p.exe_path.compare(0, p.root.size(), p.root) == 0) return p.exe_path.substr(p.root.size());
  return p.exe_path;
}

int32_t copy_out_string(GuestMemory& m, uint32_t buf, uint32_t size, const std::string& v) {
  uint32_t n = uint32_t(v.size()) < size ? uint32_t(v.size()) : size;
  std::memcpy(m.host(buf), v.data(), n);
  return int32_t(n);
}

int32_t do_readlink(Process& p, int dirfd, uint32_t path_addr, uint32_t buf, uint32_t size) {
  GuestMemory& m = p.mem;
  const std::string path = guest_string(m, path_addr);
  if (path == "/proc/self/exe" || path == "/proc/" + std::to_string(getpid()) + "/exe")
    return copy_out_string(m, buf, size, guest_exe_path(p));
  ssize_t n = readlinkat(dirfd, resolve(p, path).c_str(), reinterpret_cast<char*>(m.host(buf)), size);
  return n < 0 ? -errno : int32_t(n);
}

std::vector<std::string> guest_string_array(GuestMemory& m, uint32_t addr) {
  std::vector<std::string> v;
  for (; addr; addr += 4) {
    uint32_t p = m.read<uint32_t>(addr);
    if (!p) break;
    v.push_back(guest_string(m, p));
  }
  return v;
}

// execve: re-run oldrun on the new program in this host process, so the
// guest's PID, open files and parent relationship carry over as on Linux.
int32_t do_execve(Process& p, uint32_t path_addr, uint32_t argv_addr, uint32_t envp_addr) {
  GuestMemory& m = p.mem;
  std::string guest_path = guest_string(m, path_addr);
  std::string host_path = resolve(p, guest_path);
  std::vector<std::string> argv = guest_string_array(m, argv_addr);
  std::vector<std::string> envp = guest_string_array(m, envp_addr);
  if (access(host_path.c_str(), X_OK) != 0) return -errno;
  // "#!interpreter [arg]" scripts
  {
    char head[256] = {};
    int fd = open(host_path.c_str(), O_RDONLY);
    if (fd >= 0) {
      ssize_t n = read(fd, head, sizeof head - 1);
      close(fd);
      if (n > 2 && head[0] == '#' && head[1] == '!') {
        std::string line(head + 2, size_t(n - 2));
        line = line.substr(0, line.find('\n'));
        size_t b = line.find_first_not_of(" \t");
        if (b == std::string::npos) return -ENOEXEC;
        line = line.substr(b);
        size_t sp = line.find_first_of(" \t");
        std::string interp = line.substr(0, sp);
        std::vector<std::string> nargv = {interp};
        if (sp != std::string::npos) {
          std::string arg = line.substr(line.find_first_not_of(" \t", sp));
          if (!arg.empty()) nargv.push_back(arg);
        }
        nargv.push_back(guest_path);
        for (size_t i = 1; i < argv.size(); ++i) nargv.push_back(argv[i]);
        argv = nargv;
        guest_path = interp;
        host_path = resolve(p, interp);
      }
    }
  }
  std::vector<std::string> host_argv = {p.runner, "--guest-env"};
  if (!p.root.empty()) { host_argv.push_back("--root"); host_argv.push_back(p.root); }
  if (p.strace) host_argv.push_back("--strace");
  host_argv.push_back("--argv0");
  host_argv.push_back(argv.empty() ? guest_path : argv[0]);
  host_argv.push_back(host_path);
  for (size_t i = 1; i < argv.size(); ++i) host_argv.push_back(argv[i]);
  std::vector<char*> av, ev;
  for (auto& s : host_argv) av.push_back(const_cast<char*>(s.c_str()));
  av.push_back(nullptr);
  for (auto& s : envp) ev.push_back(const_cast<char*>(s.c_str()));
  ev.push_back(nullptr);
  execve(p.runner.c_str(), av.data(), ev.data());
  return -errno;  // only reached on failure
}

int32_t signal_process(Process& p, int32_t pid, uint32_t sig) {
  if (pid == getpid() || pid == 0 || pid == -getpgrp()) {
    if (pid != getpid() && sig) (void)::kill(pid, int(sig));  // the rest of the process group
    raise_guest_signal(p, int(sig));
    return 0;
  }
  return ::kill(pid, int(sig)) < 0 ? -errno : 0;  // another guest (or host) process
}

int32_t do_mmap2(Process& p, uint32_t addr, uint32_t len, uint32_t prot, uint32_t flags,
                 int32_t fd, uint32_t pgoff) {
  constexpr uint32_t kFixed = 0x10, kAnon = 0x20;
  if (len == 0) return -EINVAL;
  uint32_t a;
  if (flags & kFixed) {
    if (addr % GuestMemory::kPageSize) return -EINVAL;
    if (!p.mem.map_fixed(addr, len, int(prot) | kProtWrite)) return -ENOMEM;
    a = addr;
  } else {
    a = p.mem.map_anywhere(len, int(prot) | kProtWrite, addr);
    if (!a) return -ENOMEM;
  }
  if (!(flags & kAnon)) {
    // File mappings are private copies for now; MAP_SHARED files are rare in
    // game code and will need real host mmap support.
    ssize_t n = pread(fd, p.mem.host(a), len, off_t(pgoff) * 4096);
    if (n < 0) {
      int e = errno;
      p.mem.unmap(a, len);
      return -e;
    }
  }
  if (!(prot & kProtWrite)) p.mem.protect(a, len, int(prot));
  return int32_t(a);
}

constexpr uint32_t kCloneVm = 0x100, kCloneVfork = 0x4000, kCloneSettls = 0x80000,
                   kCloneParentSettid = 0x100000, kCloneChildCleartid = 0x200000,
                   kCloneChildSettid = 0x1000000;

int32_t host_tid() { return int32_t(syscall(SYS_gettid)); }

// Ends a guest thread: CLONE_CHILD_CLEARTID wakes pthread_join, and the last
// thread out ends the process.
void finish_thread(Process& t) {
  if (t.clear_child_tid) {
    t.mem.write<int32_t>(t.clear_child_tid, 0);
    syscall(SYS_futex, t.mem.host(t.clear_child_tid), 1 /* FUTEX_WAKE */, 0x7fffffff, nullptr, nullptr, 0);
  }
  SharedState& sh = *t.shared;
  std::lock_guard<std::mutex> g(sh.threads_lock);
  sh.last_exit_code = t.exit_code;
  if (--sh.live_threads == 0) sh.threads_done.notify_all();
}

// clone(CLONE_VM | CLONE_THREAD | ...): a new guest thread on a new host thread.
int32_t spawn_thread(Process& parent, uint32_t flags, uint32_t stack, uint32_t ptid, uint32_t tls, uint32_t ctid) {
  auto* t = new Process(parent.shared);
  t->cpu = parent.cpu;   // r15 already points past the svc
  t->cpu.r[0] = 0;       // clone returns 0 in the child
  if (stack) t->cpu.r[13] = stack;
  if (flags & kCloneSettls) t->cpu.tpidruro = tls;
  t->cpu.excl_valid = false;
  t->signals.blocked = parent.signals.blocked;
  if (flags & kCloneChildCleartid) t->clear_child_tid = ctid;
  {
    std::lock_guard<std::mutex> g(parent.shared->threads_lock);
    ++parent.shared->live_threads;
  }
  std::mutex m;
  std::condition_variable cv;
  int32_t tid = 0;
  std::thread([t, flags, ptid, ctid, &m, &cv, &tid] {
    t->tid = host_tid();
    // Linux sets both before either side runs on.
    if (flags & kCloneParentSettid) t->mem.write<int32_t>(ptid, t->tid);
    if (flags & kCloneChildSettid) t->mem.write<int32_t>(ctid, t->tid);
    {
      std::lock_guard<std::mutex> g(m);
      tid = t->tid;
    }
    cv.notify_one();
    run(*t);
    if (t->stop != StopReason::kExited) {  // crashed on something we can't run
      std::fprintf(stderr, "oldrun: thread %d: %s\n", t->tid, t->stop_message.c_str());
      std::fflush(nullptr);
      _exit(t->stop == StopReason::kUndefined ? 132 : 134);
    }
    finish_thread(*t);
    // The Process object is intentionally leaked: another thread may still
    // hold pointers into it (signal delivery), and threads are few.
  }).detach();
  std::unique_lock<std::mutex> lk(m);
  cv.wait(lk, [&] { return tid != 0; });
  return tid;
}

int32_t dispatch(Process& p, uint32_t nr, const uint32_t* a) {
  GuestMemory& m = p.mem;
  switch (nr) {
    case NR_exit_group: {
      bool alone;
      {
        std::lock_guard<std::mutex> g(p.shared->threads_lock);
        alone = p.shared->live_threads <= 1;
      }
      if (!alone) _exit(int(a[0] & 0xff));  // takes every guest thread with it
      p.exit_code = int(a[0] & 0xff);
      p.halt(StopReason::kExited, "");
      return 0;
    }
    case NR_exit:  // this thread only
      p.exit_code = int(a[0] & 0xff);
      p.halt(StopReason::kExited, "");
      return 0;

    case NR_read: return ret(read(int(a[0]), m.host(a[1]), a[2]));
    case NR_write: return ret(write(int(a[0]), m.host(a[1]), a[2]));
    case NR_writev: {
      std::vector<iovec> iov(a[2]);
      for (uint32_t i = 0; i < a[2]; ++i) {
        iov[i].iov_base = m.host(m.read<uint32_t>(a[1] + 8 * i));
        iov[i].iov_len = m.read<uint32_t>(a[1] + 8 * i + 4);
      }
      return ret(writev(int(a[0]), iov.data(), int(iov.size())));
    }
    case NR_open: return ret(open(resolve_at(p, m, a[0]).c_str(), host_open_flags(a[1]), a[2]));
    case NR_openat: return ret(openat(host_dirfd(a[0]), resolve_at(p, m, a[1]).c_str(), host_open_flags(a[2]), a[3]));
    case NR_close: return ret(close(int(a[0])));
    case NR_lseek: return ret(lseek(int(a[0]), off_t(int32_t(a[1])), int(a[2])));
    case NR__llseek: {
      off_t off = off_t((uint64_t(a[1]) << 32) | a[2]);
      off_t r = lseek(int(a[0]), off, int(a[4]));
      if (r < 0) return -errno;
      m.write<int64_t>(a[3], int64_t(r));
      return 0;
    }
    case NR_fstat64:
    case NR_stat64:
    case NR_lstat64:
    case NR_fstatat64: {
      struct stat st;
      int r;
      uint32_t out;
      if (nr == NR_fstat64) {
        r = fstat(int(a[0]), &st);
        out = a[1];
      } else if (nr == NR_fstatat64) {
        r = fstatat(host_dirfd(a[0]), resolve_at(p, m, a[1]).c_str(), &st, int(a[3]));
        out = a[2];
      } else {
        auto path = resolve_at(p, m, a[0]);
        r = nr == NR_stat64 ? stat(path.c_str(), &st) : lstat(path.c_str(), &st);
        out = a[1];
      }
      if (r < 0) return -errno;
      write_stat64(m, out, st);
      return 0;
    }
    case NR_ioctl: {
      // Requests whose argument has the same layout for ARM32 and the host.
      switch (a[1]) {
        case 0x5401: case 0x5402: case 0x5403: case 0x5404:  // TCGETS, TCSETS{,W,F}: struct termios
        case 0x540f: case 0x5410:                            // TIOCGPGRP, TIOCSPGRP
        case 0x5413: case 0x5414:                            // TIOCGWINSZ, TIOCSWINSZ
        case 0x541b: case 0x5421:                            // FIONREAD, FIONBIO
        case 0x80045200:                                     // RNDGETENTCNT
          return ret(ioctl(int(a[0]), (unsigned long)a[1], m.host(a[2])));
        case 0x5450: case 0x5451:                            // FIONCLEX, FIOCLEX
          return ret(ioctl(int(a[0]), (unsigned long)a[1]));
        default: return -ENOTTY;
      }
    }

    case NR_brk: {
      std::lock_guard<std::mutex> g(p.shared->mm_lock);
      uint32_t want = a[0];
      if (want <= p.brk_start) return int32_t(p.brk_cur);
      uint32_t old_top = uint32_t(GuestMemory::page_up(p.brk_cur));
      uint32_t new_top = uint32_t(GuestMemory::page_up(want));
      if (new_top > old_top) {
        if (!m.map_fixed(old_top, new_top - old_top, kProtRead | kProtWrite)) return int32_t(p.brk_cur);
      }
      p.brk_cur = want;
      return int32_t(want);
    }
    case NR_mmap2: {
      std::lock_guard<std::mutex> g(p.shared->mm_lock);
      return do_mmap2(p, a[0], a[1], a[2], a[3], int32_t(a[4]), a[5]);
    }
    case NR_munmap: {
      std::lock_guard<std::mutex> g(p.shared->mm_lock);
      return m.unmap(a[0], a[1]) ? 0 : -EINVAL;
    }
    case NR_mprotect: {
      std::lock_guard<std::mutex> g(p.shared->mm_lock);
      return m.protect(a[0], a[1], int(a[2])) ? 0 : -ENOMEM;
    }
    case NR_madvise: return 0;

    case NR_uname: {
      const char* fields[6] = {"Linux", "olddog", "4.14.0-olddog", "#1 SMP PREEMPT", "armv7l", ""};
      std::memset(m.host(a[0]), 0, 6 * 65);
      for (int i = 0; i < 6; ++i) std::strcpy(reinterpret_cast<char*>(m.host(a[0] + 65 * i)), fields[i]);
      return 0;
    }
    case NR_clock_gettime:
    case NR_clock_gettime64: {
      timespec ts;
      if (clock_gettime(clockid_t(a[0]), &ts) < 0) return -errno;
      if (nr == NR_clock_gettime64) {
        m.write<int64_t>(a[1], int64_t(ts.tv_sec));
        m.write<int64_t>(a[1] + 8, int64_t(ts.tv_nsec));
      } else {
        m.write<int32_t>(a[1], int32_t(ts.tv_sec));
        m.write<int32_t>(a[1] + 4, int32_t(ts.tv_nsec));
      }
      return 0;
    }
    case NR_gettimeofday: {
      timespec ts;
      clock_gettime(CLOCK_REALTIME, &ts);
      if (a[0]) {
        m.write<int32_t>(a[0], int32_t(ts.tv_sec));
        m.write<int32_t>(a[0] + 4, int32_t(ts.tv_nsec / 1000));
      }
      return 0;
    }
    case NR_nanosleep: {
      timespec ts{m.read<int32_t>(a[0]), m.read<int32_t>(a[0] + 4)};
      return ret(nanosleep(&ts, nullptr));
    }
    case NR_getrandom: return ret(getrandom(m.host(a[0]), a[1], a[2]));
    case NR_clock_nanosleep: {
      timespec ts{m.read<int32_t>(a[2]), m.read<int32_t>(a[2] + 4)};
      int r = clock_nanosleep(clockid_t(a[0]), int(a[1]), &ts, nullptr);
      return -r;
    }
    case NR_clock_getres: {
      timespec ts;
      if (clock_getres(clockid_t(a[0]), &ts) < 0) return -errno;
      if (a[1]) {
        m.write<int32_t>(a[1], int32_t(ts.tv_sec));
        m.write<int32_t>(a[1] + 4, int32_t(ts.tv_nsec));
      }
      return 0;
    }
    // fd_set (1024 bits) and struct pollfd have the same bytes on ARM32 and the
    // host; only the time structures need converting.
    case NR_select:
    case NR_pselect6: {
      auto set = [&](uint32_t addr) { return addr ? reinterpret_cast<fd_set*>(m.host(addr)) : nullptr; };
      timespec ts, *tsp = nullptr;
      if (a[4]) {
        ts.tv_sec = m.read<int32_t>(a[4]);
        ts.tv_nsec = nr == NR_select ? long(m.read<int32_t>(a[4] + 4)) * 1000 : m.read<int32_t>(a[4] + 4);
        tsp = &ts;
      }
      int r = pselect(int(a[0]), set(a[1]), set(a[2]), set(a[3]), tsp, nullptr);
      return r < 0 ? -errno : r;
    }
    case NR_poll: return ret(poll(reinterpret_cast<pollfd*>(m.host(a[0])), nfds_t(a[1]), int(a[2])));
    case NR_ppoll: {
      timespec ts, *tsp = nullptr;
      if (a[2]) {
        ts = {m.read<int32_t>(a[2]), m.read<int32_t>(a[2] + 4)};
        tsp = &ts;
      }
      return ret(ppoll(reinterpret_cast<pollfd*>(m.host(a[0])), nfds_t(a[1]), tsp, nullptr));
    }

    case NR_getpid: return int32_t(getpid());
    case NR_gettid: return p.tid ? p.tid : int32_t(getpid());
    case NR_getuid32:
    case NR_geteuid32:
    case NR_getgid32:
    case NR_getegid32: return 10000;  // a typical Android app UID

    case NR_rt_sigaction: return sys_rt_sigaction(p, a[0], a[1], a[2], a[3]);
    case NR_rt_sigprocmask: return sys_rt_sigprocmask(p, a[0], a[1], a[2], a[3]);
    case NR_rt_sigsuspend: return sys_rt_sigsuspend(p, a[0], a[1]);
    case NR_rt_sigpending: return sys_rt_sigpending(p, a[0], a[1]);
    case NR_sigaltstack: return sys_sigaltstack(p, a[0], a[1]);
    case NR_sigreturn: return sys_sigreturn(p, false);
    case NR_rt_sigreturn: return sys_sigreturn(p, true);
    case NR_pause: return sys_pause(p);
    case NR_set_robust_list:
    case NR_prlimit64: return 0;
    case NR_set_tid_address:
      p.clear_child_tid = a[0];
      return p.tid ? p.tid : int32_t(getpid());
    case NR_futex: {
      // Guest memory is host memory, so the host kernel can wait on it
      // directly. Only the timeout's struct needs converting.
      const int op = int(a[1]), cmd = op & 0x7f;
      timespec ts, *tsp = nullptr;
      const void* arg4;
      if (cmd == 0 /* WAIT */ || cmd == 9 /* WAIT_BITSET */ || cmd == 6 /* LOCK_PI */ || cmd == 11) {
        if (a[3]) {
          ts = {m.read<int32_t>(a[3]), m.read<int32_t>(a[3] + 4)};
          tsp = &ts;
        }
        arg4 = tsp;
      } else {
        arg4 = reinterpret_cast<const void*>(uintptr_t(a[3]));  // val2 for REQUEUE / WAKE_OP
      }
      long r = syscall(SYS_futex, m.host(a[0]), op, a[2], arg4, m.host(a[4]), a[5]);
      return r < 0 ? -errno : int32_t(r);
    }
    case NR_tgkill:
    case NR_tkill: {
      const int32_t tid = int32_t(nr == NR_tgkill ? a[1] : a[0]);
      const uint32_t sig = nr == NR_tgkill ? a[2] : a[1];
      const int32_t self = p.tid ? p.tid : int32_t(getpid());
      if (tid == self) {
        raise_guest_signal(p, int(sig), true);
        return 0;
      }
      // Another guest thread: the host delivers it to that thread's host thread.
      return syscall(SYS_tgkill, getpid(), tid, int(sig)) < 0 ? -errno : 0;
    }

    // ---- files and directories ----
    case NR_pread64: {  // EABI: 64-bit offset in an aligned register pair (r4:r5)
      off_t off = off_t(uint64_t(a[5]) << 32 | a[4]);
      return ret(pread(int(a[0]), m.host(a[1]), a[2], off));
    }
    case NR_pwrite64: {
      off_t off = off_t(uint64_t(a[5]) << 32 | a[4]);
      return ret(pwrite(int(a[0]), m.host(a[1]), a[2], off));
    }
    case NR_ftruncate64: return ret(ftruncate(int(a[0]), off_t(uint64_t(a[3]) << 32 | a[2])));
    case NR_fsync: return ret(fsync(int(a[0])));
    case NR_readlink: return do_readlink(p, AT_FDCWD, a[0], a[1], a[2]);
    case NR_readlinkat: return do_readlink(p, host_dirfd(a[0]), a[1], a[2], a[3]);
    case NR_access: return ret(access(resolve_at(p, m, a[0]).c_str(), int(a[1])));
    case NR_faccessat: return ret(faccessat(host_dirfd(a[0]), resolve_at(p, m, a[1]).c_str(), int(a[2]), 0));
    case NR_mkdirat: return ret(mkdirat(host_dirfd(a[0]), resolve_at(p, m, a[1]).c_str(), mode_t(a[2])));
    case NR_unlinkat: return ret(unlinkat(host_dirfd(a[0]), resolve_at(p, m, a[1]).c_str(), int(a[2])));
    case NR_renameat:
      return ret(renameat(host_dirfd(a[0]), resolve_at(p, m, a[1]).c_str(), host_dirfd(a[2]), resolve_at(p, m, a[3]).c_str()));
    case NR_chdir: return ret(chdir(resolve_at(p, m, a[0]).c_str()));
    case NR_fchdir: return ret(fchdir(int(a[0])));
    case NR_getcwd: {
      char buf[4096];
      if (!getcwd(buf, sizeof buf)) return -errno;
      std::string cwd = buf;
      if (!p.root.empty() && cwd.compare(0, p.root.size(), p.root) == 0) cwd = cwd.substr(p.root.size());
      if (cwd.empty()) cwd = "/";
      if (cwd.size() + 1 > a[1]) return -ERANGE;
      std::memcpy(m.host(a[0]), cwd.c_str(), cwd.size() + 1);
      return int32_t(cwd.size() + 1);
    }
    case NR_getdents64:  // struct linux_dirent64 has the same layout on every architecture
      return ret(syscall(SYS_getdents64, int(a[0]), m.host(a[1]), a[2]));
    case NR_fcntl64: {
      const int cmd = int(a[1]);
      switch (cmd) {
        case F_DUPFD: case F_GETFD: case F_SETFD: case F_GETFL: case F_DUPFD_CLOEXEC:
          return ret(fcntl(int(a[0]), cmd, int(a[2])));
        case F_SETFL: return ret(fcntl(int(a[0]), cmd, host_open_flags(a[2])));
        default: return -EINVAL;  // record locks use differently laid-out structs
      }
    }
    case NR_dup: return ret(dup(int(a[0])));
    case NR_dup3: return ret(dup3(int(a[0]), int(a[1]), host_open_flags(a[2])));
    case NR_pipe2: {
      int fds[2];
      if (pipe2(fds, host_open_flags(a[1])) < 0) return -errno;
      m.write<int32_t>(a[0], fds[0]);
      m.write<int32_t>(a[0] + 4, fds[1]);
      return 0;
    }
    case NR_flock: return ret(::flock(int(a[0]), int(a[1])));
    case NR_umask: return int32_t(umask(mode_t(a[0])));
    case NR_utimensat: return 0;

    // ---- process ----
    case NR_getppid: return int32_t(getppid());
    case NR_getpgid: return int32_t(getpgid(pid_t(a[0])));
    case NR_getsid: return int32_t(getsid(pid_t(a[0])));
    case NR_setpgid: case NR_setsid: return 0;
    case NR_personality: return 0;  // PER_LINUX
    case NR_prctl: return 0;        // PR_SET_NAME, PR_SET_VMA (anonymous mapping names), ...
    case NR_ugetrlimit: {           // struct rlimit with 32-bit fields
      struct rlimit rl;
      if (getrlimit(int(a[0]), &rl) < 0) return -errno;
      auto clamp = [](rlim_t v) { return v == RLIM_INFINITY || v > 0xffffffffull ? 0xffffffffu : uint32_t(v); };
      m.write<uint32_t>(a[1], clamp(rl.rlim_cur));
      m.write<uint32_t>(a[1] + 4, clamp(rl.rlim_max));
      return 0;
    }
    case NR_sched_yield: return 0;
    case NR_sched_getscheduler: return 0;  // SCHED_OTHER
    case NR_sched_getaffinity: {  // cpu_set_t bits have the same layout everywhere
      if (a[1] < 4) return -EINVAL;
      cpu_set_t set;
      CPU_ZERO(&set);
      if (sched_getaffinity(0, sizeof set, &set) < 0) return -errno;
      const uint32_t n = a[1] < sizeof set ? a[1] : uint32_t(sizeof set);
      std::memset(m.host(a[2]), 0, a[1]);
      std::memcpy(m.host(a[2]), &set, n);
      return int32_t(n);
    }
    case NR_kill: return signal_process(p, int32_t(a[0]), a[1]);

    case NR_sigaction: return sys_sigaction(p, a[0], a[1], a[2]);
    case NR_sigprocmask: return sys_sigprocmask(p, a[0], a[1], a[2]);
    // fork-style clone: a host fork duplicates the whole emulator, including
    // the guest address space (copy-on-write). Threads (CLONE_VM) come later.
    case NR_fork:
    case NR_vfork:
    case NR_clone: {
      uint32_t flags = nr == NR_clone ? a[0] : 0x11 /* SIGCHLD */;
      if ((flags & kCloneVm) && !(flags & kCloneVfork)) return spawn_thread(p, flags, a[1], a[2], a[3], a[4]);
      std::fflush(nullptr);
      pid_t pid = fork();
      if (pid < 0) return -errno;
      if (nr == NR_clone) {
        // ARM clone(flags, stack, parent_tid, tls, child_tid)
        if (pid == 0) {
          if (a[1]) p.cpu.r[13] = a[1];
          if (flags & kCloneSettls) p.cpu.tpidruro = a[3];
          if ((flags & kCloneChildSettid) && a[4]) m.write<int32_t>(a[4], getpid());
        } else if ((flags & kCloneParentSettid) && a[2]) {
          m.write<int32_t>(a[2], pid);
        }
      }
      return pid == 0 ? 0 : int32_t(pid);
    }
    case NR_execve: return do_execve(p, a[0], a[1], a[2]);
    case NR_wait4: {
      int status = 0;
      pid_t r = wait4(pid_t(int32_t(a[0])), &status, int(a[2]), nullptr);
      if (r < 0) return -errno;
      if (a[1]) m.write<int32_t>(a[1], status);
      if (a[3]) std::memset(m.host(a[3]), 0, 72);  // struct rusage (32-bit layout): not tracked
      return int32_t(r);
    }
    case NR_dup2: return ret(dup2(int(a[0]), int(a[1])));
    case NR_pipe: {
      int fds[2];
      if (pipe(fds) < 0) return -errno;
      m.write<int32_t>(a[0], fds[0]);
      m.write<int32_t>(a[0] + 4, fds[1]);
      return 0;
    }

    // ---- no networking yet: liblog falls back to stderr when logd is unreachable ----
    case NR_socket: return -EACCES;
    case NR_connect: return -ECONNREFUSED;

    case NR_ARM_set_tls: p.cpu.tpidruro = a[0]; return 0;
    case NR_ARM_cacheflush: return 0;  // the JIT will invalidate translations here
  }
  return -ENOSYS;
}

}  // namespace

void handle_syscall(Process& p) {
  Cpu& c = p.cpu;
  const uint32_t nr = c.r[7];
  const uint32_t args[7] = {c.r[0], c.r[1], c.r[2], c.r[3], c.r[4], c.r[5], c.r[6]};
  int32_t r = dispatch(p, nr, args);
  if (p.strace) {
    // Show the path for calls that take one.
    int path_arg = -1;
    switch (nr) {
      case NR_open: case NR_stat64: case NR_lstat64: case 33 /* access */: case 12 /* chdir */: path_arg = 0; break;
      case NR_openat: case NR_fstatat64: case 332 /* readlinkat */: case 334 /* faccessat */: path_arg = 1; break;
    }
    if (path_arg >= 0 && args[path_arg])
      std::fprintf(stderr, "[oldrun]   path \"%s\"\n", reinterpret_cast<const char*>(p.mem.host(args[path_arg])));
    std::fprintf(stderr, "[oldrun] syscall %" PRIu32 "(0x%" PRIx32 ", 0x%" PRIx32 ", 0x%" PRIx32 ") = %" PRId32 "  [lr=0x%08" PRIx32 "]%s\n",
                 nr, args[0], args[1], args[2], r, c.r[14], r == -ENOSYS ? "  <-- not implemented" : "");
  }
  if (p.running()) c.r[0] = uint32_t(r);
}

}  // namespace olddog
