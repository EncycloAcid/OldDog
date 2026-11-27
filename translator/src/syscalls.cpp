// SPDX-License-Identifier: Apache-2.0
#include "syscalls.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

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

int32_t dispatch(Process& p, uint32_t nr, const uint32_t* a) {
  GuestMemory& m = p.mem;
  switch (nr) {
    case NR_exit:
    case NR_exit_group:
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
    case NR_open: return ret(open(guest_string(m, a[0]).c_str(), host_open_flags(a[1]), a[2]));
    case NR_openat: {
      int dirfd = int32_t(a[0]) == -100 ? AT_FDCWD : int(a[0]);
      return ret(openat(dirfd, guest_string(m, a[1]).c_str(), host_open_flags(a[2]), a[3]));
    }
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
        int dirfd = int32_t(a[0]) == -100 ? AT_FDCWD : int(a[0]);
        r = fstatat(dirfd, guest_string(m, a[1]).c_str(), &st, int(a[3]));
        out = a[2];
      } else {
        auto path = guest_string(m, a[0]);
        r = nr == NR_stat64 ? stat(path.c_str(), &st) : lstat(path.c_str(), &st);
        out = a[1];
      }
      if (r < 0) return -errno;
      write_stat64(m, out, st);
      return 0;
    }
    case NR_ioctl: return -ENOTTY;  // no terminals/devices yet

    case NR_brk: {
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
    case NR_mmap2: return do_mmap2(p, a[0], a[1], a[2], a[3], int32_t(a[4]), a[5]);
    case NR_munmap: return m.unmap(a[0], a[1]) ? 0 : -EINVAL;
    case NR_mprotect: return m.protect(a[0], a[1], int(a[2])) ? 0 : -ENOMEM;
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

    case NR_getpid: return int32_t(getpid());
    case NR_gettid: return int32_t(getpid());  // single guest thread for now
    case NR_getuid32:
    case NR_geteuid32:
    case NR_getgid32:
    case NR_getegid32: return 10000;  // a typical Android app UID

    // Signals and threads are not emulated yet; accept the setup calls that
    // every libc makes during startup so programs can get going.
    case NR_rt_sigaction:
    case NR_rt_sigprocmask:
    case NR_sigaltstack:
    case NR_set_robust_list:
    case NR_prlimit64: return 0;
    case NR_set_tid_address: return int32_t(getpid());
    case NR_futex: {
      uint32_t op = a[1] & 0x7f;
      if (op == 1 /* WAKE */) return 0;
      return -EAGAIN;  // nobody else can change the futex word
    }
    case NR_tgkill: return -ENOSYS;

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
    std::fprintf(stderr, "[oldrun] syscall %" PRIu32 "(0x%" PRIx32 ", 0x%" PRIx32 ", 0x%" PRIx32 ") = %" PRId32 "%s\n",
                 nr, args[0], args[1], args[2], r, r == -ENOSYS ? "  <-- not implemented" : "");
  }
  if (p.running()) c.r[0] = uint32_t(r);
}

}  // namespace olddog
