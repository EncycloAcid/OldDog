// SPDX-License-Identifier: Apache-2.0
//
// olddog-box: runs a native Android system's programs inside a directory
// (the container root) on an unrooted host, at full native speed.
//
//   olddog-box --root DIR /guest/path/to/program [args...]
//
// How:
//  * A seccomp filter traps every path-taking syscall to SIGSYS (allowed for
//    any unprivileged process once no_new_privs is set). The handler resolves
//    the path inside the root, following symlinks itself so absolute targets
//    (/system/bin/linker64 -> /apex/...) stay inside, then makes the call.
//    The handler's own calls carry a magic value in the otherwise-unused
//    sixth argument register, which the filter lets through.
//  * The guest's program and its dynamic linker (Android's linker64) are
//    loaded by us, not the kernel (the kernel would look for /system on the
//    host). Guest execve re-runs olddog-box on the new program.
//  * Everything else (memory, threads, signals, futexes, ...) is the host
//    kernel's: the guest runs natively.
//
// This file uses no libc: the guest's bionic takes over the thread pointer
// (TLS) register, so the SIGSYS handler must not depend on it. See the
// Makefile for flags. The box is linked at 0x3000000000, out of the way of
// guest programs (non-PIE ones load at 0x400000), and still inside the
// 39-bit address space many Android kernels give processes.

typedef unsigned long u64;
typedef long i64;
typedef unsigned int u32;
typedef int i32;
typedef unsigned short u16;
typedef unsigned char u8;
#define NULL ((void*)0)

// ---- architecture ---------------------------------------------------------------

#if defined(__x86_64__)
#define AUDIT_ARCH_SELF 0xc000003eu
enum {
  NR_read = 0, NR_write = 1, NR_open = 2, NR_close = 3, NR_stat = 4, NR_lstat = 6, NR_mmap = 9,
  NR_mprotect = 10, NR_munmap = 11, NR_rt_sigaction = 13, NR_rt_sigprocmask = 14, NR_rt_sigreturn = 15,
  NR_pread64 = 17, NR_access = 21, NR_connect = 42, NR_bind = 49, NR_execve = 59, NR_exit = 60,
  NR_truncate = 76, NR_getcwd = 79, NR_chdir = 80, NR_rename = 82, NR_mkdir = 83, NR_rmdir = 84,
  NR_link = 86, NR_unlink = 87, NR_symlink = 88, NR_readlink = 89, NR_chmod = 90, NR_chown = 92,
  NR_lchown = 94, NR_utime = 132, NR_mknod = 133, NR_statfs = 137, NR_prctl = 157, NR_chroot = 161,
  NR_mount = 165, NR_umount2 = 166, NR_setxattr = 188, NR_lsetxattr = 189, NR_getxattr = 191,
  NR_lgetxattr = 192, NR_listxattr = 194, NR_llistxattr = 195, NR_removexattr = 197,
  NR_inotify_add_watch = 254, NR_openat = 257, NR_mkdirat = 258, NR_mknodat = 259, NR_fchownat = 260,
  NR_newfstatat = 262, NR_unlinkat = 263, NR_renameat = 264, NR_linkat = 265, NR_symlinkat = 266,
  NR_readlinkat = 267, NR_fchmodat = 268, NR_faccessat = 269, NR_utimensat = 280, NR_renameat2 = 316,
  NR_seccomp = 317, NR_getrandom = 318, NR_execveat = 322, NR_statx = 332, NR_faccessat2 = 439,
  NR_exit_group = 231, NR_fcntl = 72, NR_openat2 = 437, NR_dup2 = 33, NR_dup3 = 292, NR_close_range = 436,
};
static inline i64 raw6(i64 n, i64 a, i64 b, i64 c, i64 d, i64 e, i64 f) {
  register i64 r10 __asm__("r10") = d, r8 __asm__("r8") = e, r9 __asm__("r9") = f;
  i64 ret;
  __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                   : "rcx", "r11", "memory");
  return ret;
}
// ucontext_t: uc_flags, uc_link, uc_stack (24 bytes), then mcontext gregs[]
#define UC_GREGS(uc) ((i64*)((u8*)(uc) + 40))
enum { G_R8 = 0, G_R9 = 1, G_R10 = 2, G_RDI = 8, G_RSI = 9, G_RDX = 12, G_RAX = 13 };
static inline i64* uc_arg(void* uc, int i) {
  static const int map[6] = {G_RDI, G_RSI, G_RDX, G_R10, G_R8, G_R9};
  return &UC_GREGS(uc)[map[i]];
}
static inline i64* uc_ret(void* uc) { return &UC_GREGS(uc)[G_RAX]; }
__attribute__((naked)) static void sig_restorer(void) {
  __asm__ volatile("mov $15, %eax\n syscall\n");
}
#define HAVE_RESTORER 1
__attribute__((noreturn)) static void jump_to(u64 entry, u64 sp) {
  __asm__ volatile("mov %0, %%rsp\n xor %%edx, %%edx\n jmp *%1\n" : : "r"(sp), "r"(entry) : "memory");
  __builtin_unreachable();
}

#elif defined(__aarch64__)
#define AUDIT_ARCH_SELF 0xc00000b7u
enum {
  NR_setxattr = 5, NR_lsetxattr = 6, NR_getxattr = 8, NR_lgetxattr = 9, NR_listxattr = 11,
  NR_llistxattr = 12, NR_removexattr = 14, NR_getcwd = 17, NR_inotify_add_watch = 27, NR_mknodat = 33,
  NR_mkdirat = 34, NR_unlinkat = 35, NR_symlinkat = 36, NR_linkat = 37, NR_renameat = 38, NR_umount2 = 39,
  NR_mount = 40, NR_statfs = 43, NR_truncate = 45, NR_faccessat = 48, NR_chdir = 49, NR_chroot = 51,
  NR_fchmodat = 53, NR_fchownat = 54, NR_openat = 56, NR_close = 57, NR_read = 63, NR_write = 64,
  NR_pread64 = 67, NR_readlinkat = 78, NR_newfstatat = 79, NR_utimensat = 88, NR_exit = 93,
  NR_exit_group = 94, NR_rt_sigaction = 134, NR_rt_sigprocmask = 135, NR_rt_sigreturn = 139,
  NR_prctl = 167, NR_bind = 200, NR_connect = 203, NR_munmap = 215, NR_execve = 221, NR_mmap = 222,
  NR_mprotect = 226, NR_renameat2 = 276, NR_seccomp = 277, NR_getrandom = 278, NR_execveat = 281,
  NR_statx = 291, NR_faccessat2 = 439, NR_fcntl = 25, NR_openat2 = 437, NR_dup3 = 24, NR_close_range = 436,
};
static inline i64 raw6(i64 n, i64 a, i64 b, i64 c, i64 d, i64 e, i64 f) {
  register i64 x8 __asm__("x8") = n, x0 __asm__("x0") = a, x1 __asm__("x1") = b, x2 __asm__("x2") = c,
                                  x3 __asm__("x3") = d, x4 __asm__("x4") = e, x5 __asm__("x5") = f;
  __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5) : "memory");
  return x0;
}
// ucontext_t: uc_flags, uc_link, uc_stack (24), uc_sigmask (128), pad to 16,
// then struct sigcontext { fault_address; regs[31]; sp; pc; pstate; ... }
#define UC_REGS(uc) ((i64*)((u8*)(uc) + 176 + 8))
static inline i64* uc_arg(void* uc, int i) { return &UC_REGS(uc)[i]; }
static inline i64* uc_ret(void* uc) { return &UC_REGS(uc)[0]; }
#define HAVE_RESTORER 0  // the kernel returns through the vDSO
__attribute__((noreturn)) static void jump_to(u64 entry, u64 sp) {
  __asm__ volatile("mov sp, %0\n mov x0, xzr\n br %1\n" : : "r"(sp), "r"(entry) : "memory");
  __builtin_unreachable();
}
#else
#error "olddog-box supports x86_64 (development) and aarch64 (phones)"
#endif

// Every syscall the box makes on the guest's behalf carries this in the sixth
// argument register; the seccomp filter lets such calls through.
#define MAGIC 0x01d0d06b0c5ull
static inline i64 sys(i64 n, i64 a, i64 b, i64 c, i64 d, i64 e) { return raw6(n, a, b, c, d, e, (i64)MAGIC); }
// mmap uses all six argument registers (the sixth is the file offset) and
// isn't trapped, so it goes straight to the kernel.
static inline i64 xmmap(u64 addr, u64 len, int prot, int flags, i64 fd, u64 off) {
  return raw6(NR_mmap, (i64)addr, (i64)len, prot, flags, fd, (i64)off);
}
#define S0(n) sys(n, 0, 0, 0, 0, 0)
#define S1(n, a) sys(n, (i64)(a), 0, 0, 0, 0)
#define S2(n, a, b) sys(n, (i64)(a), (i64)(b), 0, 0, 0)
#define S3(n, a, b, c) sys(n, (i64)(a), (i64)(b), (i64)(c), 0, 0)
#define S4(n, a, b, c, d) sys(n, (i64)(a), (i64)(b), (i64)(c), (i64)(d), 0)
#define S5(n, a, b, c, d, e) sys(n, (i64)(a), (i64)(b), (i64)(c), (i64)(d), (i64)(e))

enum {
  AT_FDCWD = -100, AT_SYMLINK_NOFOLLOW = 0x100, AT_REMOVEDIR = 0x200, AT_SYMLINK_FOLLOW = 0x400,
  AT_EMPTY_PATH = 0x1000, O_RDONLY = 0, O_NOFOLLOW_X = 0, O_CLOEXEC = 02000000,
  ENOENT = 2, E2BIG = 7, ENOEXEC = 8, ENOMEM = 12, EINVAL = 22, ENAMETOOLONG = 36, ELOOP = 40,
  PROT_READ = 1, PROT_WRITE = 2, PROT_EXEC = 4, MAP_PRIVATE = 2, MAP_FIXED = 0x10, MAP_ANONYMOUS = 0x20,
  SIGSYS = 31, SA_SIGINFO = 4, SA_RESTORER = 0x04000000, SA_ONSTACK = 0x08000000, SA_NODEFER = 0x40000000,
  PR_SET_NO_NEW_PRIVS = 38, SECCOMP_SET_MODE_FILTER = 1, SECCOMP_FILTER_FLAG_TSYNC = 1,
  AF_UNIX = 1,
};
#if defined(__x86_64__)
enum { O_NOFOLLOW = 0400000, O_DIRECTORY = 0200000 };
#else
enum { O_NOFOLLOW = 0100000, O_DIRECTORY = 040000 };
#endif

// ---- tiny libc ----------------------------------------------------------------------

static u64 slen(const char* s) { u64 n = 0; while (s[n]) ++n; return n; }
static int seq(const char* a, const char* b) { while (*a && *a == *b) ++a, ++b; return *a == *b; }
static int sprefix(const char* s, const char* p) { while (*p) if (*s++ != *p++) return 0; return 1; }
static void* mcpy(void* d, const void* s, u64 n) { u8* dd = d; const u8* ss = s; while (n--) *dd++ = *ss++; return d; }
void* memcpy(void* d, const void* s, u64 n) { return mcpy(d, s, n); }
void* memset(void* d, int c, u64 n) { u8* dd = d; while (n--) *dd++ = (u8)c; return d; }
static void puts2(const char* s) { S3(NR_write, 2, s, slen(s)); }
static void putnum(i64 v) {
  char b[24];
  int k = 0;
  u64 u = v < 0 ? (u64)-v : (u64)v;
  do { b[k++] = (char)('0' + u % 10); u /= 10; } while (u);
  if (v < 0) b[k++] = '-';
  char o[24];
  for (int i = 0; i < k; ++i) o[i] = b[k - 1 - i];
  o[k] = 0;
  puts2(o);
}
static void die(const char* a, const char* b) {
  puts2("olddog-box: "); puts2(a); if (b) { puts2(": "); puts2(b); } puts2("\n");
  S1(NR_exit_group, 127);
  __builtin_unreachable();
}

// ---- state ----------------------------------------------------------------------------

#define PATH_MAX 4096
static char g_root[PATH_MAX];       // host path of the container root, no trailing '/'
static u64 g_root_len;
static char g_self[PATH_MAX];       // host path of olddog-box (for guest execve)
static char g_exe[PATH_MAX];        // guest path of the running program (for /proc/self/exe)
static u64 g_guest_sigsys[4];       // the guest's own SIGSYS disposition (struct kernel_sigaction)

// ---- fast path: let the kernel resolve inside the root -----------------------------------
//
// openat2(rootfd, path, RESOLVE_IN_ROOT) (Linux 5.6+) treats rootfd as "/":
// absolute symlinks and ".." stay inside it, resolved by the kernel in one
// call and without races. The slow resolver below is the fallback for older
// kernels and for calls that need a path string.

struct open_how { u64 flags, mode, resolve; };
enum { RESOLVE_NO_MAGICLINKS = 0x02, RESOLVE_IN_ROOT = 0x10, O_PATH = 010000000, F_DUPFD_CLOEXEC = 1030,
       O_CREAT = 0100, O_TMPFILE_BIT = 020000000, ELOOP_ = 40, EBADF = 9 };
static int g_fast = 1;          // cleared if the kernel has no openat2
static i64 g_rootfd = -1;

// The root directory stays open at this fd number. The seccomp filter traps
// close/dup2/dup3/close_range aimed at it, so the guest can't take it away
// (and no per-call check is needed).
#define ROOT_FD 900

static i64 rootfd(void) {
  if (g_rootfd >= 0) return g_rootfd;
  i64 fd = S3(NR_openat, AT_FDCWD, g_root, O_PATH | O_DIRECTORY | O_CLOEXEC);
  if (fd < 0) return fd;
  if (fd != ROOT_FD) {
    i64 r = S3(NR_dup3, fd, ROOT_FD, O_CLOEXEC);
    S1(NR_close, fd);
    if (r < 0) return r;
  }
  g_rootfd = ROOT_FD;
  return g_rootfd;
}

// Opens an absolute guest path inside the root. Returns -ENOSYS when the
// fast path can't be used (the caller falls back).
static i64 fast_open(const char* path, i64 flags, i64 mode) {
  if (!g_fast) return -38;
  i64 rfd = rootfd();
  if (rfd < 0) return -38;
  struct open_how how;
  how.flags = (u64)flags;
  how.mode = (flags & (O_CREAT | O_TMPFILE_BIT)) ? (u64)mode : 0;  // openat2 rejects a stray mode
  how.resolve = RESOLVE_IN_ROOT | RESOLVE_NO_MAGICLINKS;
  i64 fd = S4(NR_openat2, rfd, path, &how, sizeof how);
  if (fd == -38) g_fast = 0;
  return fd;
}

// Can this (dirfd, path) take the fast path? Absolute, inside the root.
static int fast_ok(i64 dirfd, const char* path);

// ---- paths ------------------------------------------------------------------------------

// Guest paths under these prefixes are the host's own, untranslated.
static int host_passthrough(const char* g) {
  if (sprefix(g, "/proc/") || seq(g, "/proc") || sprefix(g, "/sys/") || seq(g, "/sys")) return 1;
  if (sprefix(g, "/dev/") || seq(g, "/dev")) {
    // The container's own sockets and property area live in its root.
    return !(sprefix(g, "/dev/socket") || sprefix(g, "/dev/__properties__") || sprefix(g, "/dev/binder") ||
             sprefix(g, "/dev/hwbinder") || sprefix(g, "/dev/vndbinder"));
  }
  return 0;
}

static int fast_ok(i64 dirfd, const char* path) {
  (void)dirfd;
  return g_fast && path && path[0] == '/' && !host_passthrough(path);
}

// Appends component c (length n) to the guest path p (an absolute path).
static int push(char* p, u64* len, const char* c, u64 n) {
  if (*len + 1 + n + 1 >= PATH_MAX) return -ENAMETOOLONG;
  if (*len > 1 || p[0] != '/') p[(*len)++] = '/';
  else if (*len == 0) p[(*len)++] = '/';
  mcpy(p + *len, c, n);
  *len += n;
  p[*len] = 0;
  return 0;
}
static void pop(char* p, u64* len) {
  while (*len > 1 && p[*len - 1] != '/') --*len;
  if (*len > 1) --*len;
  p[*len] = 0;
}

// Resolves guest path `in` (absolute, or relative to guest directory `base`)
// to a canonical guest path, following symlinks inside the root (all of
// them, or all but the last when !follow_last). Writes the host path to out.
static int resolve(const char* base, const char* in, int follow_last, char* out) {
  char work[PATH_MAX], guest[PATH_MAX], link[PATH_MAX], host[PATH_MAX];
  u64 glen = 0;
  int loops = 0;
  // work = remaining path to walk
  u64 wl = slen(in);
  if (wl >= PATH_MAX) return -ENAMETOOLONG;
  if (in[0] == '/') {
    mcpy(work, in, wl + 1);
  } else {
    u64 bl = slen(base);
    if (bl + 1 + wl + 1 >= PATH_MAX) return -ENAMETOOLONG;
    mcpy(work, base, bl);
    work[bl] = '/';
    mcpy(work + bl + 1, in, wl + 1);
  }
  guest[0] = '/';
  guest[1] = 0;
  glen = 1;
  const char* w = work;
  for (;;) {
    while (*w == '/') ++w;
    if (!*w) break;
    const char* e = w;
    while (*e && *e != '/') ++e;
    u64 n = (u64)(e - w);
    const char* rest = e;
    while (*rest == '/') ++rest;
    const int last = *rest == 0;
    if (n == 1 && w[0] == '.') { w = e; continue; }
    if (n == 2 && w[0] == '.' && w[1] == '.') { pop(guest, &glen); w = e; continue; }
    int r = push(guest, &glen, w, n);
    if (r) return r;
    w = e;
    if (host_passthrough(guest)) {
      // Hand the remainder to the host unchanged.
      u64 rl = slen(w);
      if (glen + rl + 1 >= PATH_MAX) return -ENAMETOOLONG;
      mcpy(out, guest, glen);
      mcpy(out + glen, w, rl + 1);
      return 0;
    }
    if (last && !follow_last) break;
    // Is this component a symlink inside the root?
    if (g_root_len + glen + 1 >= PATH_MAX) return -ENAMETOOLONG;
    mcpy(host, g_root, g_root_len);
    mcpy(host + g_root_len, guest, glen + 1);
    i64 ll = S4(NR_readlinkat, AT_FDCWD, host, link, PATH_MAX - 1);
    if (ll < 0) continue;  // not a link (or doesn't exist yet): keep walking
    if (++loops > 40) return -ELOOP;
    link[ll] = 0;
    // New work = link target + remaining path.
    u64 rl = slen(w);
    if ((u64)ll + rl + 2 >= PATH_MAX) return -ENAMETOOLONG;
    char tmp[PATH_MAX];
    mcpy(tmp, link, (u64)ll);
    mcpy(tmp + ll, w, rl + 1);
    mcpy(work, tmp, (u64)ll + rl + 1);
    w = work;
    if (link[0] == '/') {
      guest[0] = '/';
      guest[1] = 0;
      glen = 1;
    } else {
      pop(guest, &glen);  // relative to the link's directory
    }
  }
  if (g_root_len + glen + 1 >= PATH_MAX) return -ENAMETOOLONG;
  mcpy(out, g_root, g_root_len);
  mcpy(out + g_root_len, guest, glen + 1);
  return 0;
}

// Host path -> guest path (strip the root). Returns 0 if `h` is outside it.
static int to_guest(const char* h, char* out) {
  if (!sprefix(h, g_root) || (h[g_root_len] != '/' && h[g_root_len] != 0)) return 0;
  const char* g = h + g_root_len;
  if (!*g) g = "/";
  mcpy(out, g, slen(g) + 1);
  return 1;
}

// The guest directory a relative path in an *at() call is relative to.
static int guest_dir_of(i64 dirfd, char* out) {
  char host[PATH_MAX];
  i64 n;
  if (dirfd == AT_FDCWD) {
    n = S2(NR_getcwd, host, PATH_MAX);
    if (n < 0) return (int)n;
  } else {
    char proc[64] = "/proc/self/fd/";
    u64 l = slen(proc);
    char digits[24];
    int k = 0;
    u64 v = (u64)dirfd;
    do { digits[k++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (k) proc[l++] = digits[--k];
    proc[l] = 0;
    n = S4(NR_readlinkat, AT_FDCWD, proc, host, PATH_MAX - 1);
    if (n < 0) return (int)n;
    host[n] = 0;
  }
  if (!to_guest(host, out)) {  // a host directory (e.g. under /proc): use as is
    mcpy(out, host, slen(host) + 1);
  }
  return 0;
}

// Translates (dirfd, path) for an *at() syscall into an AT_FDCWD-relative
// absolute host path in `out`. Empty paths (AT_EMPTY_PATH) are left alone.
static int xlat_at(i64 dirfd, const char* path, int follow_last, char* out) {
  if (!path) return -14;  // EFAULT
  if (!path[0]) { out[0] = 0; return 1; }  // caller keeps dirfd
  char base[PATH_MAX];
  if (path[0] != '/') {
    // Relative to a directory: its guest path (host passthrough paths such
    // as /proc/... come back unchanged and stay the host's).
    int r = guest_dir_of(dirfd, base);
    if (r) return r;
  } else {
    base[0] = '/';
    base[1] = 0;
  }
  return resolve(base, path, follow_last, out);
}

// ---- ELF loading -----------------------------------------------------------------------------

typedef struct { u8 ident[16]; u16 type, machine; u32 version; u64 entry, phoff, shoff; u32 flags;
                 u16 ehsize, phentsize, phnum, shentsize, shnum, shstrndx; } Ehdr;
typedef struct { u32 type, flags; u64 offset, vaddr, paddr, filesz, memsz, align; } Phdr;
enum { PT_LOAD = 1, PT_INTERP = 3, PT_PHDR = 6, ET_EXEC = 2, ET_DYN = 3 };
enum { AT_NULL = 0, AT_PHDR = 3, AT_PHENT = 4, AT_PHNUM = 5, AT_PAGESZ = 6, AT_BASE = 7, AT_FLAGS = 8,
       AT_ENTRY = 9, AT_UID = 11, AT_EUID = 12, AT_GID = 13, AT_EGID = 14, AT_PLATFORM = 15, AT_HWCAP = 16,
       AT_CLKTCK = 17, AT_SECURE = 23, AT_RANDOM = 25, AT_HWCAP2 = 26, AT_EXECFN = 31, AT_SYSINFO_EHDR = 33,
       AT_MINSIGSTKSZ = 51 };

typedef struct { u64 base, entry, phdr, phnum; char interp[PATH_MAX]; } Image;

static u64 g_auxv_host[64];  // host auxv values by type (those we forward)

static int load_elf(const char* host_path, Image* img) {
  i64 fd = S3(NR_openat, AT_FDCWD, host_path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return (int)fd;
  Ehdr eh;
  if (S4(NR_pread64, fd, &eh, sizeof eh, 0) != (i64)sizeof eh || eh.ident[0] != 0x7f || eh.ident[1] != 'E' ||
      eh.ident[4] != 2 || (eh.type != ET_DYN && eh.type != ET_EXEC) || eh.phentsize != sizeof(Phdr) || eh.phnum > 64) {
    S1(NR_close, fd);
    return -ENOEXEC;
  }
  Phdr ph[64];
  if (S4(NR_pread64, fd, ph, sizeof(Phdr) * eh.phnum, eh.phoff) != (i64)(sizeof(Phdr) * eh.phnum)) {
    S1(NR_close, fd);
    return -ENOEXEC;
  }
  const u64 page = 4096;
  u64 lo = ~0ul, hi = 0;
  for (int i = 0; i < eh.phnum; ++i) {
    if (ph[i].type != PT_LOAD) continue;
    u64 a = ph[i].vaddr & ~(page - 1), b = (ph[i].vaddr + ph[i].memsz + page - 1) & ~(page - 1);
    if (a < lo) lo = a;
    if (b > hi) hi = b;
  }
  u64 bias = 0;
  if (eh.type == ET_DYN) {
    i64 m = xmmap(0, hi - lo, 0 /* PROT_NONE */, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m < 0) { S1(NR_close, fd); return (int)m; }
    bias = (u64)m - lo;
  }
  img->interp[0] = 0;
  img->phdr = 0;
  for (int i = 0; i < eh.phnum; ++i) {
    Phdr* p = &ph[i];
    if (p->type == PT_INTERP && p->filesz < PATH_MAX) {
      S4(NR_pread64, fd, img->interp, p->filesz, p->offset);
      img->interp[p->filesz] = 0;
    }
    if (p->type == PT_PHDR) img->phdr = bias + p->vaddr;
    if (p->type != PT_LOAD) continue;
    int prot = (p->flags & 4 ? PROT_READ : 0) | (p->flags & 2 ? PROT_WRITE : 0) | (p->flags & 1 ? PROT_EXEC : 0);
    u64 start = (bias + p->vaddr) & ~(page - 1);
    u64 off = p->offset & ~(page - 1);
    u64 file_end = bias + p->vaddr + p->filesz;
    u64 map_len = file_end - start;
    if (p->filesz) {
      i64 m = xmmap(start, map_len, prot | PROT_WRITE, MAP_PRIVATE | MAP_FIXED, fd, off);
      if (m < 0) { S1(NR_close, fd); return (int)m; }
    }
    u64 mem_end = bias + p->vaddr + p->memsz;
    if (p->memsz > p->filesz) {
      u64 zero_from = file_end, page_end = (file_end + page - 1) & ~(page - 1);
      if (p->filesz && page_end > zero_from) memset((void*)zero_from, 0, page_end - zero_from);
      if (mem_end > page_end) {
        i64 m = xmmap(page_end, mem_end - page_end, prot, MAP_PRIVATE | MAP_FIXED | MAP_ANONYMOUS, -1, 0);
        if (m < 0) { S1(NR_close, fd); return (int)m; }
      }
    }
    if (p->filesz) S3(NR_mprotect, start, map_len, prot);
    if (p->offset == 0 && !img->phdr) img->phdr = bias + p->vaddr + eh.phoff;
  }
  S1(NR_close, fd);
  img->base = bias;
  img->entry = bias + eh.entry;
  img->phnum = eh.phnum;
  return 0;
}

// Loads guest program `guest_path` (+ its interpreter) and jumps to it.
__attribute__((noreturn)) static void exec_guest(const char* guest_path, char** argv, char** envp) {
  char host[PATH_MAX];
  if (resolve("/", guest_path, 1, host)) die("can't resolve", guest_path);
  static Image exe, interp;
  int r = load_elf(host, &exe);
  if (r) {
    puts2("olddog-box: error "); putnum(r); puts2(" loading "); puts2(host); puts2("\n");
    die("can't load program", guest_path);
  }
  u64 entry = exe.entry, interp_base = 0;
  if (exe.interp[0]) {
    char ihost[PATH_MAX];
    if (resolve("/", exe.interp, 1, ihost) || load_elf(ihost, &interp)) die("can't load interpreter", exe.interp);
    entry = interp.entry;
    interp_base = interp.base;
  }
  mcpy(g_exe, guest_path, slen(guest_path) + 1);

  // Fresh 8 MiB stack with the Linux initial process layout.
  const u64 stack_size = 8ul << 20;
  i64 sm = xmmap(0, stack_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (sm < 0) die("no memory for the stack", NULL);
  u64 sp = (u64)sm + stack_size;
  int argc = 0, envc = 0;
  while (argv[argc]) ++argc;
  while (envp[envc]) ++envc;
  if (argc > 4096 || envc > 4096) die("too many arguments", NULL);
  static u64 aptr[4097], eptr[4097];
  #define PUSHSTR(s) ({ u64 _n = slen(s) + 1; sp -= _n; mcpy((void*)sp, (s), _n); sp; })
  u64 execfn = PUSHSTR(guest_path);
  for (int i = envc - 1; i >= 0; --i) eptr[i] = PUSHSTR(envp[i]);
  for (int i = argc - 1; i >= 0; --i) aptr[i] = PUSHSTR(argv[i]);
#if defined(__x86_64__)
  u64 platform = PUSHSTR("x86_64");
#else
  u64 platform = PUSHSTR("aarch64");
#endif
  sp -= 16;
  u64 random = sp;
  S3(NR_getrandom, random, 16, 0);
  u64 aux[] = {
      AT_PHDR, exe.phdr, AT_PHENT, sizeof(Phdr), AT_PHNUM, exe.phnum, AT_PAGESZ, 4096,
      AT_BASE, interp_base, AT_FLAGS, 0, AT_ENTRY, exe.entry,
      AT_UID, g_auxv_host[AT_UID], AT_EUID, g_auxv_host[AT_EUID], AT_GID, g_auxv_host[AT_GID],
      AT_EGID, g_auxv_host[AT_EGID], AT_PLATFORM, platform, AT_HWCAP, g_auxv_host[AT_HWCAP],
      AT_HWCAP2, g_auxv_host[AT_HWCAP2], AT_CLKTCK, g_auxv_host[AT_CLKTCK] ? g_auxv_host[AT_CLKTCK] : 100,
      AT_SECURE, 0, AT_RANDOM, random, AT_EXECFN, execfn,
      AT_SYSINFO_EHDR, g_auxv_host[AT_SYSINFO_EHDR], AT_MINSIGSTKSZ, g_auxv_host[AT_MINSIGSTKSZ],
      AT_NULL, 0,
  };
  const u64 words = 1 + (u64)argc + 1 + (u64)envc + 1 + sizeof aux / 8;
  sp = (sp - words * 8) & ~15ul;
  u64* w = (u64*)sp;
  *w++ = (u64)argc;
  for (int i = 0; i < argc; ++i) *w++ = aptr[i];
  *w++ = 0;
  for (int i = 0; i < envc; ++i) *w++ = eptr[i];
  *w++ = 0;
  mcpy(w, aux, sizeof aux);
  jump_to(entry, sp);
}

// ---- the SIGSYS handler ----------------------------------------------------------------------

static i64 do_execve(const char* path, char** argv, char** envp) {
  // Re-run olddog-box on the new program; the seccomp filter survives exec,
  // and the box re-arms its handler before doing anything else.
  char host[PATH_MAX];
  int r = resolve("/", path[0] == '/' ? path : path, 1, host);
  if (path[0] != '/') {
    char base[PATH_MAX];
    if (guest_dir_of(AT_FDCWD, base) == 0) r = resolve(base, path, 1, host);
  }
  if (r) return r;
  i64 acc = S4(NR_faccessat, AT_FDCWD, host, 1 /* X_OK */, 0);
  if (acc < 0) return acc;
  int argc = 0;
  while (argv && argv[argc]) ++argc;
  char* nargv[4100];
  if (argc + 8 > 4100) return -E2BIG;
  int k = 0;
  nargv[k++] = g_self;
  nargv[k++] = "--in-box";
  nargv[k++] = "--root";
  nargv[k++] = g_root;
  nargv[k++] = "--argv0";
  nargv[k++] = argc ? argv[0] : (char*)path;
  char gpath[PATH_MAX];
  if (!to_guest(host, gpath)) mcpy(gpath, path, slen(path) + 1);
  nargv[k++] = gpath;
  for (int i = 1; i < argc; ++i) nargv[k++] = argv[i];
  nargv[k] = NULL;
  return S3(NR_execve, g_self, nargv, envp);
}

static void on_sigsys(int sig, void* info, void* uc) {
  (void)sig;
  const int nr = *(int*)((u8*)info + 24);  // siginfo._sigsys._syscall
  i64 a[6];
  for (int i = 0; i < 6; ++i) a[i] = *uc_arg(uc, i);
  char p1[PATH_MAX], p2[PATH_MAX];
  i64 r = -38;  // ENOSYS
  int x;
#define AT1(dfd, path, follow, out) ((x = xlat_at((dfd), (const char*)(path), (follow), (out))) < 0 ? x : x)
#define FAILED(v) ((v) < 0)
  switch (nr) {
    case NR_openat2: {
      // The guest's own openat2: honour its flags, but resolve inside the root.
      const struct open_how* h = (const struct open_how*)a[2];
      if (!h || (u64)a[3] < sizeof(struct open_how)) { r = -EINVAL; break; }
      if (fast_ok(a[0], (const char*)a[1])) {
        i64 rfd = rootfd();
        struct open_how how = *h;
        how.resolve |= RESOLVE_IN_ROOT;
        r = S4(NR_openat2, rfd, a[1], &how, sizeof how);
        break;
      }
      if (FAILED(x = AT1(a[0], a[1], 1, p1))) { r = x; break; }
      r = S4(NR_openat2, AT_FDCWD, p1, a[2], a[3]);
      break;
    }
    case NR_openat:
      if (fast_ok(a[0], (const char*)a[1]) && (r = fast_open((const char*)a[1], a[2], a[3])) != -38) break;
      if (FAILED(x = AT1(a[0], a[1], !(a[2] & O_NOFOLLOW), p1))) { r = x; break; }
      r = x == 1 ? S4(NR_openat, a[0], a[1], a[2], a[3]) : S4(NR_openat, AT_FDCWD, p1, a[2], a[3]);
      break;
    case NR_newfstatat:
      if (fast_ok(a[0], (const char*)a[1])) {
        i64 fd = fast_open((const char*)a[1], O_PATH | ((a[3] & AT_SYMLINK_NOFOLLOW) ? O_NOFOLLOW : 0), 0);
        if (fd != -38) {
          r = fd < 0 ? fd : S4(NR_newfstatat, fd, "", a[2], AT_EMPTY_PATH);
          if (fd >= 0) S1(NR_close, fd);
          break;
        }
      }
      if (FAILED(x = AT1(a[0], a[1], !(a[3] & AT_SYMLINK_NOFOLLOW), p1))) { r = x; break; }
      r = x == 1 ? S4(NR_newfstatat, a[0], a[1], a[2], a[3]) : S4(NR_newfstatat, AT_FDCWD, p1, a[2], a[3]);
      break;
    case NR_statx:
      if (fast_ok(a[0], (const char*)a[1])) {
        i64 fd = fast_open((const char*)a[1], O_PATH | ((a[2] & AT_SYMLINK_NOFOLLOW) ? O_NOFOLLOW : 0), 0);
        if (fd != -38) {
          r = fd < 0 ? fd : S5(NR_statx, fd, "", (a[2] & ~AT_SYMLINK_NOFOLLOW) | AT_EMPTY_PATH, a[3], a[4]);
          if (fd >= 0) S1(NR_close, fd);
          break;
        }
      }
      if (FAILED(x = AT1(a[0], a[1], !(a[2] & AT_SYMLINK_NOFOLLOW), p1))) { r = x; break; }
      r = x == 1 ? S5(NR_statx, a[0], a[1], a[2], a[3], a[4]) : S5(NR_statx, AT_FDCWD, p1, a[2], a[3], a[4]);
      break;
    case NR_faccessat:
    case NR_faccessat2:
      if (FAILED(x = AT1(a[0], a[1], 1, p1))) { r = x; break; }
      r = S4(nr, AT_FDCWD, p1, a[2], nr == NR_faccessat2 ? a[3] : 0);
      break;
    case NR_readlinkat: {
      const char* path = (const char*)a[1];
      if (seq(path, "/proc/self/exe")) {
        u64 n = slen(g_exe);
        if (n > (u64)a[3]) n = (u64)a[3];
        mcpy((void*)a[2], g_exe, n);
        r = (i64)n;
        break;
      }
      char buf[PATH_MAX];
      i64 n = -38;
      if (fast_ok(a[0], path)) {
        i64 fd = fast_open(path, O_PATH | O_NOFOLLOW, 0);
        if (fd != -38) {
          n = fd < 0 ? fd : S4(NR_readlinkat, fd, "", buf, PATH_MAX - 1);
          if (fd >= 0) S1(NR_close, fd);
        }
      }
      if (n == -38) {
        if (FAILED(x = AT1(a[0], a[1], 0, p1))) { r = x; break; }
        n = S4(NR_readlinkat, AT_FDCWD, p1, buf, PATH_MAX - 1);
      }
      if (n < 0) { r = n; break; }
      buf[n] = 0;
      // /proc/self/fd/N and friends point at host paths: show guest ones.
      char g[PATH_MAX];
      const char* out = sprefix(path, "/proc/") && to_guest(buf, g) ? g : buf;
      u64 l = slen(out);
      if (l > (u64)a[3]) l = (u64)a[3];
      mcpy((void*)a[2], out, l);
      r = (i64)l;
      break;
    }
    case NR_mkdirat:
      if (FAILED(x = AT1(a[0], a[1], 0, p1))) { r = x; break; }
      r = S3(NR_mkdirat, AT_FDCWD, p1, a[2]);
      break;
    case NR_mknodat:
      if (FAILED(x = AT1(a[0], a[1], 0, p1))) { r = x; break; }
      r = S4(NR_mknodat, AT_FDCWD, p1, a[2], a[3]);
      break;
    case NR_unlinkat:
      if (FAILED(x = AT1(a[0], a[1], 0, p1))) { r = x; break; }
      r = S3(NR_unlinkat, AT_FDCWD, p1, a[2]);
      break;
    case NR_symlinkat:  // the target is stored as written; only the new link's path is ours
      if (FAILED(x = AT1(a[1], a[2], 0, p1))) { r = x; break; }
      r = S3(NR_symlinkat, a[0], AT_FDCWD, p1);
      break;
    case NR_linkat:
      if (FAILED(x = AT1(a[0], a[1], (a[4] & AT_SYMLINK_FOLLOW) != 0, p1))) { r = x; break; }
      if (FAILED(x = AT1(a[2], a[3], 0, p2))) { r = x; break; }
      r = S5(NR_linkat, AT_FDCWD, p1, AT_FDCWD, p2, a[4]);
      break;
    case NR_renameat:
    case NR_renameat2:
      if (FAILED(x = AT1(a[0], a[1], 0, p1))) { r = x; break; }
      if (FAILED(x = AT1(a[2], a[3], 0, p2))) { r = x; break; }
      r = nr == NR_renameat ? S4(NR_renameat, AT_FDCWD, p1, AT_FDCWD, p2) : S5(NR_renameat2, AT_FDCWD, p1, AT_FDCWD, p2, a[4]);
      break;
    case NR_fchmodat:
      if (FAILED(x = AT1(a[0], a[1], 1, p1))) { r = x; break; }
      r = S3(NR_fchmodat, AT_FDCWD, p1, a[2]);
      break;
    case NR_fchownat:
      if (FAILED(x = AT1(a[0], a[1], !(a[4] & AT_SYMLINK_NOFOLLOW), p1))) { r = x; break; }
      r = x == 1 ? S5(NR_fchownat, a[0], a[1], a[2], a[3], a[4]) : S5(NR_fchownat, AT_FDCWD, p1, a[2], a[3], a[4]);
      break;
    case NR_utimensat:
      if (!a[1]) { r = S4(NR_utimensat, a[0], 0, a[2], a[3]); break; }  // futimens
      if (FAILED(x = AT1(a[0], a[1], !(a[3] & AT_SYMLINK_NOFOLLOW), p1))) { r = x; break; }
      r = S4(NR_utimensat, AT_FDCWD, p1, a[2], a[3]);
      break;
    case NR_execve:
      r = do_execve((const char*)a[0], (char**)a[1], (char**)a[2]);
      break;
    case NR_execveat:
      if (a[1] && ((const char*)a[1])[0] == '/') r = do_execve((const char*)a[1], (char**)a[2], (char**)a[3]);
      else r = -EINVAL;  // fd-relative exec: not yet
      break;
    case NR_chdir:
      if (FAILED(x = AT1(AT_FDCWD, a[0], 1, p1))) { r = x; break; }
      r = S1(NR_chdir, p1);
      break;
    case NR_chroot: case NR_mount: case NR_umount2:
      r = 0;  // the container is already the guest's whole world
      break;
    case NR_getcwd: {
      char h[PATH_MAX], g[PATH_MAX];
      i64 n = S2(NR_getcwd, h, PATH_MAX);
      if (n < 0) { r = n; break; }
      const char* out = to_guest(h, g) ? g : h;
      u64 l = slen(out) + 1;
      if (l > (u64)a[1]) { r = -34; break; }  // ERANGE
      mcpy((void*)a[0], out, l);
      r = (i64)l;
      break;
    }
    case NR_statfs: case NR_truncate:
      if (FAILED(x = AT1(AT_FDCWD, a[0], 1, p1))) { r = x; break; }
      r = S2(nr, p1, a[1]);
      break;
    case NR_inotify_add_watch:
      if (FAILED(x = AT1(AT_FDCWD, a[1], 1, p1))) { r = x; break; }
      r = S3(nr, a[0], p1, a[2]);
      break;
    case NR_getxattr: case NR_lgetxattr: case NR_setxattr: case NR_lsetxattr:
    case NR_listxattr: case NR_llistxattr: case NR_removexattr:
      if (FAILED(x = AT1(AT_FDCWD, a[0], nr != NR_lgetxattr && nr != NR_lsetxattr && nr != NR_llistxattr, p1))) { r = x; break; }
      r = S5(nr, p1, a[1], a[2], a[3], a[4]);
      break;
    case NR_connect:
    case NR_bind: {
      // Unix sockets with a filesystem path (e.g. /dev/socket/logdw).
      const u16* fam = (const u16*)a[1];
      if (a[1] && a[2] > 2 && *fam == AF_UNIX && ((const char*)a[1])[2] != 0) {
        char name[110] = {0};
        u64 n = (u64)a[2] - 2;
        if (n > 107) n = 107;
        mcpy(name, (const char*)a[1] + 2, n);
        if (FAILED(x = AT1(AT_FDCWD, name, 1, p1))) { r = x; break; }
        u8 sa[2 + PATH_MAX];
        sa[0] = AF_UNIX; sa[1] = 0;
        u64 l = slen(p1);
        if (l >= 108) { r = -ENAMETOOLONG; break; }
        mcpy(sa + 2, p1, l + 1);
        r = S3(nr, a[0], sa, 2 + l + 1);
      } else {
        r = S3(nr, a[0], a[1], a[2]);
      }
      break;
    }
    // The filter only sends these here when they'd touch ROOT_FD.
    case NR_close_range:  // close everything asked for except our root fd
      r = 0;
      if ((u64)a[0] < ROOT_FD) r = S3(NR_close_range, a[0], ROOT_FD - 1, a[2]);
      if (r == 0 && (u32)a[1] > ROOT_FD) r = S3(NR_close_range, ROOT_FD + 1, a[1], a[2]);
      break;
#if defined(__x86_64__)
    case NR_dup2:
#endif
    case NR_dup3:
      r = -16;  // EBUSY: fd 900 is the container's
      break;
#if defined(__x86_64__)
    case 3:  // close(ROOT_FD)
#else
    case NR_close:
#endif
      r = 0;  // pretend; the number stays taken, so the guest never gets it back
      break;
    case NR_rt_sigaction:
      // Keep our SIGSYS handler; remember the guest's wish instead.
      if (a[0] == SIGSYS) {
        if (a[2]) mcpy((void*)a[2], g_guest_sigsys, sizeof g_guest_sigsys);
        if (a[1]) mcpy(g_guest_sigsys, (void*)a[1], sizeof g_guest_sigsys);
        r = 0;
      } else {
        r = S4(NR_rt_sigaction, a[0], a[1], a[2], a[3]);
      }
      break;
    case NR_rt_sigprocmask: {
      // SIGSYS must stay deliverable, or the next trap would kill the guest.
      u64 set;
      if (a[1] && (a[0] == 0 /* SIG_BLOCK */ || a[0] == 2 /* SIG_SETMASK */)) {
        set = *(u64*)a[1] & ~(1ul << (SIGSYS - 1));
        r = S4(NR_rt_sigprocmask, a[0], &set, a[2], a[3]);
      } else {
        r = S4(NR_rt_sigprocmask, a[0], a[1], a[2], a[3]);
      }
      break;
    }
#if defined(__x86_64__)
    // Legacy path calls: forward to the *at() forms.
    case NR_open:
      if (FAILED(x = AT1(AT_FDCWD, a[0], !(a[1] & O_NOFOLLOW), p1))) { r = x; break; }
      r = S4(NR_openat, AT_FDCWD, p1, a[1], a[2]);
      break;
    case NR_stat: case NR_lstat:
      if (FAILED(x = AT1(AT_FDCWD, a[0], nr == NR_stat, p1))) { r = x; break; }
      r = S4(NR_newfstatat, AT_FDCWD, p1, a[1], nr == NR_lstat ? AT_SYMLINK_NOFOLLOW : 0);
      break;
    case NR_access:
      if (FAILED(x = AT1(AT_FDCWD, a[0], 1, p1))) { r = x; break; }
      r = S4(NR_faccessat, AT_FDCWD, p1, a[1], 0);
      break;
    case NR_readlink: {
      i64 sv[6] = {AT_FDCWD, a[0], a[1], a[2], 0, 0};
      for (int i = 0; i < 6; ++i) *uc_arg(uc, i) = sv[i];
      *(int*)((u8*)info + 24) = NR_readlinkat;
      on_sigsys(sig, info, uc);
      return;
    }
    case NR_mkdir: case NR_rmdir: case NR_unlink: case NR_chmod: case NR_chown: case NR_lchown:
    case NR_mknod: case NR_utime:
      if (FAILED(x = AT1(AT_FDCWD, a[0], nr == NR_chmod || nr == NR_chown || nr == NR_utime, p1))) { r = x; break; }
      switch (nr) {
        case NR_mkdir: r = S3(NR_mkdirat, AT_FDCWD, p1, a[1]); break;
        case NR_rmdir: r = S3(NR_unlinkat, AT_FDCWD, p1, AT_REMOVEDIR); break;
        case NR_unlink: r = S3(NR_unlinkat, AT_FDCWD, p1, 0); break;
        case NR_chmod: r = S3(NR_fchmodat, AT_FDCWD, p1, a[1]); break;
        case NR_chown: r = S5(NR_fchownat, AT_FDCWD, p1, a[1], a[2], 0); break;
        case NR_lchown: r = S5(NR_fchownat, AT_FDCWD, p1, a[1], a[2], AT_SYMLINK_NOFOLLOW); break;
        case NR_mknod: r = S4(NR_mknodat, AT_FDCWD, p1, a[1], a[2]); break;
        default: r = S2(NR_utime, p1, a[1]); break;
      }
      break;
    case NR_rename: case NR_link: case NR_symlink:
      if (nr == NR_symlink) {
        if (FAILED(x = AT1(AT_FDCWD, a[1], 0, p1))) { r = x; break; }
        r = S3(NR_symlinkat, a[0], AT_FDCWD, p1);
        break;
      }
      if (FAILED(x = AT1(AT_FDCWD, a[0], 0, p1)) || FAILED(x = AT1(AT_FDCWD, a[1], 0, p2))) { r = x; break; }
      r = nr == NR_rename ? S4(NR_renameat, AT_FDCWD, p1, AT_FDCWD, p2) : S5(NR_linkat, AT_FDCWD, p1, AT_FDCWD, p2, 0);
      break;
#endif
  }
  *uc_ret(uc) = r;
}

// ---- seccomp ----------------------------------------------------------------------------------

typedef struct { u16 code; u8 jt, jf; u32 k; } Filter;
enum { LD_W_ABS = 0x20, JEQ_K = 0x15, JGT_K = 0x25, JGE_K = 0x35, JA = 0x05, RET_K = 0x06 };
#define RET_ALLOW 0x7fff0000u
#define RET_TRAP 0x00030000u
#define RET_KILL 0x80000000u
// struct seccomp_data: nr @0, arch @4, ip @8, args[6] @16
#define ARG_LO(i) (16 + 8 * (i))
#define ARG_HI(i) (16 + 8 * (i) + 4)

static const int kTrapped[] = {
    NR_openat, NR_newfstatat, NR_statx, NR_faccessat, NR_faccessat2, NR_readlinkat, NR_mkdirat, NR_mknodat,
    NR_unlinkat, NR_symlinkat, NR_linkat, NR_renameat, NR_renameat2, NR_fchmodat, NR_fchownat, NR_utimensat,
    NR_execve, NR_execveat, NR_chdir, NR_chroot, NR_mount, NR_umount2, NR_getcwd, NR_statfs, NR_truncate,
    NR_inotify_add_watch, NR_getxattr, NR_lgetxattr, NR_setxattr, NR_lsetxattr, NR_listxattr, NR_llistxattr,
    NR_removexattr, NR_connect, NR_bind, NR_rt_sigaction, NR_rt_sigprocmask, NR_openat2,
#if defined(__x86_64__)
    NR_open, NR_stat, NR_lstat, NR_access, NR_readlink, NR_mkdir, NR_rmdir, NR_unlink, NR_chmod, NR_chown,
    NR_lchown, NR_mknod, NR_utime, NR_rename, NR_link, NR_symlink,
#endif
};
#define NTRAPPED (int)(sizeof kTrapped / sizeof kTrapped[0])

// A tiny BPF assembler with forward labels.
enum { L_ALLOW, L_TRAP, L_CLOSE, L_DUP, L_CLOSE_RANGE, L_COUNT };
typedef struct {
  Filter insn[256];
  int n;
  int label[L_COUNT];
  struct { int at, label, which; } fix[128];  // which: 0 = jt, 1 = jf, 2 = JA k
  int nfix;
} Asm;
static void emit(Asm* a, u16 code, u32 k) { a->insn[a->n++] = (Filter){code, 0, 0, k}; }
// Conditional jump: to `t` if true, else fall through (or to `f` >= 0).
static void jcond(Asm* a, u16 code, u32 k, int t, int f) {
  a->fix[a->nfix++] = (typeof(a->fix[0])){a->n, t, 0};
  if (f >= 0) a->fix[a->nfix++] = (typeof(a->fix[0])){a->n, f, 1};
  emit(a, code, k);
}
static void jump(Asm* a, int l) {
  a->fix[a->nfix++] = (typeof(a->fix[0])){a->n, l, 2};
  emit(a, JA, 0);
}
static void place(Asm* a, int l) { a->label[l] = a->n; }
static void link_asm(Asm* a) {
  for (int i = 0; i < a->nfix; ++i) {
    const int d = a->label[a->fix[i].label] - a->fix[i].at - 1;
    if (d < 0) die("seccomp filter: backward jump", NULL);
    if (a->fix[i].which == 2) { a->insn[a->fix[i].at].k = (u32)d; continue; }  // JA has a 32-bit offset
    if (d > 255) die("seccomp filter too large", NULL);
    if (a->fix[i].which == 0) a->insn[a->fix[i].at].jt = (u8)d;
    else a->insn[a->fix[i].at].jf = (u8)d;
  }
}

static void install_filter(void) {
  static Asm A;
  Asm* a = &A;
  emit(a, LD_W_ABS, 4);  // arch
  jcond(a, JEQ_K, AUDIT_ARCH_SELF, L_COUNT + 0, -1);
  // (patched below: on match skip the KILL)
  a->nfix--;
  a->insn[a->n - 1].jt = 1;
  emit(a, RET_K, RET_KILL);
  emit(a, LD_W_ABS, ARG_LO(5));  // the box's own calls carry MAGIC in arg 5
  a->insn[a->n] = (Filter){JEQ_K, 0, 3, (u32)MAGIC};
  a->n++;
  emit(a, LD_W_ABS, ARG_HI(5));
  a->insn[a->n] = (Filter){JEQ_K, 0, 1, (u32)(MAGIC >> 32)};
  a->n++;
  emit(a, RET_K, RET_ALLOW);
  emit(a, LD_W_ABS, 0);  // nr
#if defined(__x86_64__)
  jcond(a, JEQ_K, 3 /* close */, L_CLOSE, -1);
  jcond(a, JEQ_K, NR_dup2, L_DUP, -1);
#else
  jcond(a, JEQ_K, NR_close, L_CLOSE, -1);
#endif
  jcond(a, JEQ_K, NR_dup3, L_DUP, -1);
  jcond(a, JEQ_K, NR_close_range, L_CLOSE_RANGE, -1);
  for (int i = 0; i < NTRAPPED; ++i) jcond(a, JEQ_K, (u32)kTrapped[i], L_TRAP, -1);
  jump(a, L_ALLOW);  // everything else runs untouched
  place(a, L_CLOSE);  // close(ROOT_FD) only
  emit(a, LD_W_ABS, ARG_LO(0));
  jcond(a, JEQ_K, ROOT_FD, L_TRAP, L_ALLOW);
  place(a, L_DUP);  // dup2/dup3 onto ROOT_FD only
  emit(a, LD_W_ABS, ARG_LO(1));
  jcond(a, JEQ_K, ROOT_FD, L_TRAP, L_ALLOW);
  place(a, L_CLOSE_RANGE);  // first <= ROOT_FD <= last
  emit(a, LD_W_ABS, ARG_LO(0));
  jcond(a, JGT_K, ROOT_FD, L_ALLOW, -1);
  emit(a, LD_W_ABS, ARG_LO(1));
  jcond(a, JGE_K, ROOT_FD, L_TRAP, L_ALLOW);
  // BPF only jumps forward, so the two exits come last.
  place(a, L_ALLOW);
  emit(a, RET_K, RET_ALLOW);
  place(a, L_TRAP);
  emit(a, RET_K, RET_TRAP);
  link_asm(a);

  struct { u16 len; Filter* filter; } fprog = {(u16)a->n, a->insn};
  if (S5(NR_prctl, PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) < 0) die("prctl(NO_NEW_PRIVS) failed", NULL);
  if (S3(NR_seccomp, SECCOMP_SET_MODE_FILTER, SECCOMP_FILTER_FLAG_TSYNC, &fprog) != 0) die("seccomp failed", NULL);
}

static void install_handler(void) {
  // struct kernel_sigaction: handler, flags, restorer, mask
  u64 act[4] = {(u64)on_sigsys, SA_SIGINFO | SA_NODEFER, 0, 0};
#if HAVE_RESTORER
  act[1] |= SA_RESTORER;
  act[2] = (u64)sig_restorer;
#endif
  if (S4(NR_rt_sigaction, SIGSYS, act, NULL, 8) != 0) die("can't install the SIGSYS handler", NULL);
}

// ---- main ------------------------------------------------------------------------------------

__attribute__((used, noreturn)) void box_main(u64* sp) {
  int argc = (int)sp[0];
  char** argv = (char**)(sp + 1);
  char** envp = argv + argc + 1;
  char** e = envp;
  while (*e) ++e;
  for (u64* av = (u64*)(e + 1); av[0] != AT_NULL; av += 2)
    if (av[0] < 64) g_auxv_host[av[0]] = av[1];

  int i = 1, in_box = 0;
  const char* argv0 = NULL;
  for (; i < argc && argv[i][0] == '-' && argv[i][1] == '-'; ++i) {
    if (seq(argv[i], "--root") && i + 1 < argc) {
      const char* r = argv[++i];
      g_root_len = slen(r);
      while (g_root_len > 1 && r[g_root_len - 1] == '/') --g_root_len;
      if (g_root_len >= PATH_MAX || r[0] != '/') die("--root must be an absolute path", r);
      mcpy(g_root, r, g_root_len);
      g_root[g_root_len] = 0;
    } else if (seq(argv[i], "--argv0") && i + 1 < argc) {
      argv0 = argv[++i];
    } else if (seq(argv[i], "--in-box")) {
      in_box = 1;  // started by a guest execve: the filter is already in place
    } else {
      die("unknown option", argv[i]);
    }
  }
  if (!g_root_len || i >= argc) {
    puts2("usage: olddog-box --root DIR /guest/program [args...]\n");
    S1(NR_exit_group, 2);
  }
  // Our own path, for guest execve (readlink of /proc/self/exe is the host's view).
  i64 n = S4(NR_readlinkat, AT_FDCWD, "/proc/self/exe", g_self, PATH_MAX - 1);
  if (n < 0) die("can't find myself", NULL);
  g_self[n] = 0;

  install_handler();
  rootfd();
  if (!in_box) {
    install_filter();
    // A fresh guest starts in its root directory.
    char cwd[PATH_MAX], g[PATH_MAX];
    if (S2(NR_getcwd, cwd, PATH_MAX) < 0 || !to_guest(cwd, g)) S1(NR_chdir, g_root);
  }
  // The program path and argv[0] share a slot: read the path first.
  const char* program = argv[i];
  char** gargv = argv + i;
  if (argv0) gargv[0] = (char*)argv0;
  exec_guest(program, gargv, envp);
}

__asm__(
#if defined(__x86_64__)
    ".text\n.global _start\n_start:\n  mov %rsp, %rdi\n  and $-16, %rsp\n  call box_main\n"
#else
    ".text\n.global _start\n_start:\n  mov x0, sp\n  bl box_main\n"
#endif
);
