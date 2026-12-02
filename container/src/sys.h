// SPDX-License-Identifier: Apache-2.0
//
// Freestanding Linux syscall & minimal runtime helpers for OldDog container
// binaries (olddog-box, olddog-binderd, olddog-init, olddog-display).
// Compiles for both x86_64 (development host) and aarch64 (Android phones)
// with clang -ffreestanding -nostdlib -static -fuse-ld=lld.

#ifndef OLDDOG_SYS_H
#define OLDDOG_SYS_H

typedef unsigned long u64;
typedef long i64;
typedef unsigned int u32;
typedef int i32;
typedef unsigned short u16;
typedef short i16;
typedef unsigned char u8;
typedef signed char i8;
#define NULL ((void*)0)

#if defined(__x86_64__)
#define AUDIT_ARCH_SELF 0xc000003eu
enum {
  NR_read = 0, NR_write = 1, NR_open = 2, NR_close = 3, NR_stat = 4, NR_fstat = 5, NR_lstat = 6,
  NR_poll = 7, NR_mmap = 9, NR_mprotect = 10, NR_munmap = 11, NR_rt_sigaction = 13,
  NR_rt_sigprocmask = 14, NR_rt_sigreturn = 15, NR_ioctl = 16, NR_pread64 = 17, NR_access = 21,
  NR_dup2 = 33, NR_nanosleep = 35, NR_getpid = 39, NR_socket = 41, NR_connect = 42, NR_accept = 43,
  NR_sendmsg = 46, NR_recvmsg = 47, NR_shutdown = 48, NR_bind = 49, NR_listen = 50,
  NR_getsockname = 51, NR_getpeername = 52, NR_setsockopt = 54, NR_getsockopt = 55, NR_clone = 56, NR_fork = 57, NR_execve = 59, NR_exit = 60, NR_wait4 = 61,
  NR_kill = 62, NR_uname = 63, NR_fcntl = 72, NR_truncate = 76, NR_ftruncate = 77, NR_getcwd = 79,
  NR_chdir = 80, NR_rename = 82, NR_mkdir = 83, NR_rmdir = 84, NR_link = 86, NR_unlink = 87,
  NR_symlink = 88, NR_readlink = 89, NR_chmod = 90, NR_fchmod = 91, NR_chown = 92, NR_fchown = 93, NR_lchown = 94,
  NR_getuid = 102, NR_syslog = 103, NR_getgid = 104, NR_setuid = 105, NR_setgid = 106, NR_geteuid = 107,
  NR_getegid = 108, NR_setreuid = 113, NR_setregid = 114, NR_setgroups = 116, NR_setresuid = 117,
  NR_setresgid = 119, NR_setfsuid = 122, NR_setfsgid = 123, NR_capset = 126, NR_utime = 132,
  NR_mknod = 133, NR_statfs = 137, NR_setpriority = 141, NR_sched_setscheduler = 144,
  NR_pivot_root = 155, NR_prctl = 157, NR_chroot = 161, NR_acct = 163, NR_mount = 165,
  NR_umount2 = 166, NR_swapon = 167, NR_swapoff = 168, NR_reboot = 169, NR_sethostname = 170,
  NR_setdomainname = 171, NR_init_module = 175, NR_delete_module = 176, NR_gettid = 186,
  NR_setxattr = 188, NR_lsetxattr = 189, NR_fsetxattr = 190, NR_getxattr = 191, NR_lgetxattr = 192,
  NR_fgetxattr = 193, NR_listxattr = 194, NR_llistxattr = 195, NR_flistxattr = 196,
  NR_removexattr = 197, NR_fremovexattr = 199, NR_futex = 202, NR_getdents64 = 217, NR_clock_gettime = 228,
  NR_exit_group = 231, NR_ioprio_set = 251, NR_inotify_add_watch = 254, NR_openat = 257,
  NR_mkdirat = 258, NR_mknodat = 259, NR_fchownat = 260, NR_newfstatat = 262, NR_unlinkat = 263,
  NR_renameat = 264, NR_linkat = 265, NR_symlinkat = 266, NR_readlinkat = 267, NR_fchmodat = 268,
  NR_faccessat = 269, NR_ppoll = 271, NR_unshare = 272, NR_utimensat = 280, NR_accept4 = 288,
  NR_dup3 = 292, NR_pipe2 = 293, NR_finit_module = 313, NR_renameat2 = 316, NR_seccomp = 317,
  NR_getrandom = 318, NR_memfd_create = 319, NR_execveat = 322, NR_statx = 332, NR_close_range = 436,
  NR_openat2 = 437, NR_faccessat2 = 439,
};
static inline i64 raw6(i64 n, i64 a, i64 b, i64 c, i64 d, i64 e, i64 f) {
  register i64 r10 __asm__("r10") = d, r8 __asm__("r8") = e, r9 __asm__("r9") = f;
  i64 ret;
  __asm__ volatile("syscall" : "=a"(ret) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8), "r"(r9)
                   : "rcx", "r11", "memory");
  return ret;
}
#define O_NOFOLLOW  0400000
#define O_DIRECTORY 0200000

#elif defined(__aarch64__)
#define AUDIT_ARCH_SELF 0xc00000b7u
enum {
  NR_setxattr = 5, NR_lsetxattr = 6, NR_fsetxattr = 7, NR_getxattr = 8, NR_lgetxattr = 9,
  NR_fgetxattr = 10, NR_listxattr = 11, NR_llistxattr = 12, NR_flistxattr = 13, NR_removexattr = 14,
  NR_fremovexattr = 16, NR_getcwd = 17, NR_dup3 = 24, NR_fcntl = 25, NR_inotify_add_watch = 27,
  NR_ioctl = 29, NR_ioprio_set = 30, NR_mknodat = 33, NR_mkdirat = 34, NR_unlinkat = 35,
  NR_symlinkat = 36, NR_linkat = 37, NR_renameat = 38, NR_umount2 = 39, NR_mount = 40,
  NR_pivot_root = 41, NR_statfs = 43, NR_truncate = 45, NR_ftruncate = 46, NR_faccessat = 48,
  NR_chdir = 49, NR_chroot = 51, NR_fchmod = 52, NR_fchmodat = 53, NR_fchownat = 54, NR_fchown = 55, NR_openat = 56,
  NR_close = 57, NR_pipe2 = 59, NR_getdents64 = 61, NR_read = 63, NR_write = 64, NR_pread64 = 67, NR_ppoll = 73,
  NR_readlinkat = 78, NR_newfstatat = 79, NR_fstat = 80, NR_utimensat = 88, NR_acct = 89,
  NR_capset = 91, NR_exit = 93, NR_exit_group = 94, NR_unshare = 97, NR_futex = 98,
  NR_nanosleep = 101, NR_init_module = 105, NR_delete_module = 106, NR_clock_gettime = 113,
  NR_syslog = 116, NR_sched_setscheduler = 119, NR_kill = 129, NR_rt_sigaction = 134,
  NR_rt_sigprocmask = 135, NR_rt_sigreturn = 139, NR_setpriority = 140, NR_reboot = 142,
  NR_setregid = 143, NR_setgid = 144, NR_setreuid = 145, NR_setuid = 146, NR_setresuid = 147,
  NR_setresgid = 149, NR_setfsuid = 151, NR_setfsgid = 152, NR_setgroups = 159, NR_uname = 160,
  NR_sethostname = 161, NR_setdomainname = 162, NR_prctl = 167, NR_getpid = 172, NR_getuid = 174,
  NR_geteuid = 175, NR_getgid = 176, NR_getegid = 177, NR_gettid = 178, NR_socket = 198,
  NR_bind = 200, NR_listen = 201, NR_accept = 202, NR_connect = 203, NR_getsockname = 204, NR_getpeername = 205,
  NR_setsockopt = 208, NR_getsockopt = 209,
  NR_shutdown = 210, NR_sendmsg = 211, NR_recvmsg = 212, NR_munmap = 215, NR_clone = 220,
  NR_execve = 221, NR_mmap = 222, NR_swapon = 224, NR_swapoff = 225, NR_mprotect = 226,
  NR_accept4 = 242, NR_wait4 = 260, NR_finit_module = 273, NR_renameat2 = 276, NR_seccomp = 277,
  NR_getrandom = 278, NR_memfd_create = 279, NR_execveat = 281, NR_statx = 291,
  NR_close_range = 436, NR_openat2 = 437, NR_faccessat2 = 439,
};
static inline i64 raw6(i64 n, i64 a, i64 b, i64 c, i64 d, i64 e, i64 f) {
  register i64 x8 __asm__("x8") = n, x0 __asm__("x0") = a, x1 __asm__("x1") = b, x2 __asm__("x2") = c,
                                  x3 __asm__("x3") = d, x4 __asm__("x4") = e, x5 __asm__("x5") = f;
  __asm__ volatile("svc #0" : "+r"(x0) : "r"(x8), "r"(x1), "r"(x2), "r"(x3), "r"(x4), "r"(x5) : "memory");
  return x0;
}
#define O_NOFOLLOW  0100000
#define O_DIRECTORY 040000
#else
#error "OldDog container supports x86_64 (development) and aarch64 (phones)"
#endif

// Magic value placed in arg 5 so olddog-box's seccomp filter passes internal calls through.
#define MAGIC 0x01d0d06b0c5ull
static inline i64 sys(i64 n, i64 a, i64 b, i64 c, i64 d, i64 e) { return raw6(n, a, b, c, d, e, (i64)MAGIC); }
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
  AT_EMPTY_PATH = 0x1000,
  O_RDONLY = 0, O_WRONLY = 1, O_RDWR = 2, O_CREAT = 0100, O_EXCL = 0200, O_TRUNC = 01000,
  O_APPEND = 02000, O_NONBLOCK = 04000, O_CLOEXEC = 02000000, O_PATH = 010000000,
  O_TMPFILE_BIT = 020000000,
  EPERM = 1, ENOENT = 2, ESRCH = 3, EINTR = 4, EIO = 5, E2BIG = 7, ENOEXEC = 8, EBADF = 9,
  ECHILD = 10, EAGAIN = 11, ENOMEM = 12, EACCES = 13, EFAULT = 14, EBUSY = 16, EEXIST = 17,
  ENODEV = 19, EINVAL = 22, EMFILE = 24, EPIPE = 32, ERANGE = 34, ENAMETOOLONG = 36, ENOSYS = 38,
  ELOOP = 40, ENODATA = 61, EOPNOTSUPP = 95, ECONNREFUSED = 111,
  PROT_NONE = 0, PROT_READ = 1, PROT_WRITE = 2, PROT_EXEC = 4,
  MAP_SHARED = 1, MAP_PRIVATE = 2, MAP_FIXED = 0x10, MAP_ANONYMOUS = 0x20,
  SIGHUP = 1, SIGINT = 2, SIGKILL = 9, SIGPIPE = 13, SIGTERM = 15, SIGCHLD = 17, SIGSYS = 31,
  SA_SIGINFO = 4, SA_RESTORER = 0x04000000, SA_ONSTACK = 0x08000000, SA_NODEFER = 0x40000000,
  AF_UNIX = 1, SOCK_STREAM = 1, SOCK_SEQPACKET = 5, SOCK_NONBLOCK = 04000, SOCK_CLOEXEC = 02000000,
  SOL_SOCKET = 1, SCM_RIGHTS = 1, SO_PASSCRED = 16, SO_PEERSEC = 31,
  MSG_NOSIGNAL = 0x4000, MSG_CMSG_CLOEXEC = 0x40000000,
  MFD_CLOEXEC = 1,
  POLLIN = 0x001, POLLOUT = 0x004, POLLERR = 0x008, POLLHUP = 0x010, POLLNVAL = 0x020,
  FUTEX_WAKE = 1, FUTEX_WAIT = 0,
  CLOCK_MONOTONIC = 1,
  WNOHANG = 1,
};

struct pollfd { i32 fd; i16 events; i16 revents; };
struct timespec { i64 tv_sec; i64 tv_nsec; };
struct iovec { void* iov_base; u64 iov_len; };
struct msghdr {
  void* msg_name;
  u32 msg_namelen;
  u32 _pad0;
  struct iovec* msg_iov;
  u64 msg_iovlen;
  void* msg_control;
  u64 msg_controllen;
  i32 msg_flags;
  i32 _pad1;
};
struct cmsghdr {
  u64 cmsg_len;
  i32 cmsg_level;
  i32 cmsg_type;
};
struct sockaddr_un {
  u16 sun_family;
  char sun_path[108];
};

#define CMSG_ALIGN(len) (((len) + sizeof(u64) - 1) & ~(sizeof(u64) - 1))
#define CMSG_SPACE(len) (CMSG_ALIGN(sizeof(struct cmsghdr)) + CMSG_ALIGN(len))
#define CMSG_LEN(len)   (CMSG_ALIGN(sizeof(struct cmsghdr)) + (len))
#define CMSG_DATA(cmsg) ((u8*)(cmsg) + CMSG_ALIGN(sizeof(struct cmsghdr)))

static inline u64 slen(const char* s) { u64 n = 0; while (s[n]) ++n; return n; }
static inline int seq(const char* a, const char* b) { while (*a && *a == *b) ++a, ++b; return *a == *b; }
static inline int sprefix(const char* s, const char* p) { while (*p) if (*s++ != *p++) return 0; return 1; }
static inline int scmp(const char* a, const char* b) {
  while (*a && *a == *b) ++a, ++b;
  return (int)(u8)*a - (int)(u8)*b;
}
static inline void* mcpy(void* d, const void* s, u64 n) {
  u8* dd = (u8*)d; const u8* ss = (const u8*)s;
  while (n--) *dd++ = *ss++;
  return d;
}
static inline void* mset(void* d, int c, u64 n) {
  u8* dd = (u8*)d;
  while (n--) *dd++ = (u8)c;
  return d;
}
static inline void puts_fd(i64 fd, const char* s) { S3(NR_write, fd, s, slen(s)); }
static inline void puts2(const char* s) { puts_fd(2, s); }
static inline void putnum_fd(i64 fd, i64 v) {
  char b[24], o[24];
  int k = 0;
  u64 u = v < 0 ? (u64)-v : (u64)v;
  do { b[k++] = (char)('0' + u % 10); u /= 10; } while (u);
  if (v < 0) b[k++] = '-';
  for (int i = 0; i < k; ++i) o[i] = b[k - 1 - i];
  o[k] = 0;
  puts_fd(fd, o);
}
static inline void putnum(i64 v) { putnum_fd(2, v); }

// Reliable write/read loops over a stream socket or fd.
static inline i64 write_all(i64 fd, const void* buf, u64 len) {
  const u8* p = (const u8*)buf;
  u64 done = 0;
  while (done < len) {
    i64 n = S3(NR_write, fd, p + done, len - done);
    if (n == -EINTR) continue;
    if (n <= 0) return n < 0 ? n : -EPIPE;
    done += (u64)n;
  }
  return (i64)done;
}

static inline i64 read_all(i64 fd, void* buf, u64 len) {
  u8* p = (u8*)buf;
  u64 done = 0;
  while (done < len) {
    i64 n = S3(NR_read, fd, p + done, len - done);
    if (n == -EINTR) continue;
    if (n <= 0) return n;
    done += (u64)n;
  }
  return (i64)done;
}

// Send a payload + optional SCM_RIGHTS file descriptors over a Unix socket.
static inline i64 send_with_fds(i64 sock, const void* buf, u64 len, const i32* fds, int nfds) {
  struct iovec iov = { (void*)buf, len };
  u8 cbuf[256];
  struct msghdr msg;
  mset(&msg, 0, sizeof msg);
  msg.msg_iov = &iov;
  msg.msg_iovlen = 1;
  if (nfds > 0) {
    if (nfds > 32) return -EINVAL;
    u64 fds_bytes = (u64)nfds * sizeof(i32);
    mset(cbuf, 0, CMSG_SPACE(fds_bytes));
    msg.msg_control = cbuf;
    msg.msg_controllen = CMSG_SPACE(fds_bytes);
    struct cmsghdr* cm = (struct cmsghdr*)cbuf;
    cm->cmsg_level = SOL_SOCKET;
    cm->cmsg_type = SCM_RIGHTS;
    cm->cmsg_len = CMSG_LEN(fds_bytes);
    mcpy(CMSG_DATA(cm), fds, fds_bytes);
  }
  for (;;) {
    i64 n = S3(NR_sendmsg, sock, &msg, MSG_NOSIGNAL);
    if (n == -EINTR) continue;
    return n;
  }
}

// Receive payload + optional SCM_RIGHTS file descriptors. Returns bytes read.
static inline i64 recv_with_fds(i64 sock, void* buf, u64 len, i32* fds_out, int max_fds, int* nfds_out) {
  struct iovec iov = { buf, len };
  u8 cbuf[256];
  struct msghdr msg;
  mset(&msg, 0, sizeof msg);
  msg.msg_iov = &iov;
  msg.msg_iovlen = 1;
  msg.msg_control = cbuf;
  msg.msg_controllen = sizeof cbuf;
  if (nfds_out) *nfds_out = 0;
  for (;;) {
    i64 n = S3(NR_recvmsg, sock, &msg, MSG_CMSG_CLOEXEC);
    if (n == -EINTR) continue;
    if (n <= 0) return n;
    if (msg.msg_controllen >= sizeof(struct cmsghdr) && fds_out && nfds_out) {
      struct cmsghdr* cm = (struct cmsghdr*)cbuf;
      if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS &&
          cm->cmsg_len > CMSG_ALIGN(sizeof(struct cmsghdr))) {
        u64 data_len = cm->cmsg_len - CMSG_ALIGN(sizeof(struct cmsghdr));
        int count = (int)(data_len / sizeof(i32));
        if (count > max_fds) count = max_fds;
        mcpy(fds_out, CMSG_DATA(cm), (u64)count * sizeof(i32));
        *nfds_out = count;
      }
    }
    return n;
  }
}

static inline i64 unix_listen(const char* path, int type) {
  S3(NR_unlinkat, AT_FDCWD, path, 0);
  i64 fd = S3(NR_socket, AF_UNIX, type | SOCK_CLOEXEC, 0);
  if (fd < 0) return fd;
  struct sockaddr_un sa;
  mset(&sa, 0, sizeof sa);
  sa.sun_family = AF_UNIX;
  u64 l = slen(path);
  if (l >= sizeof sa.sun_path) { S1(NR_close, fd); return -ENAMETOOLONG; }
  mcpy(sa.sun_path, path, l + 1);
  i64 r = S3(NR_bind, fd, &sa, 2 + l + 1);
  if (r < 0) { S1(NR_close, fd); return r; }
  r = S2(NR_listen, fd, 64);
  if (r < 0) { S1(NR_close, fd); return r; }
  return fd;
}

static inline i64 unix_connect(const char* path, int type) {
  i64 fd = S3(NR_socket, AF_UNIX, type | SOCK_CLOEXEC, 0);
  if (fd < 0) return fd;
  struct sockaddr_un sa;
  mset(&sa, 0, sizeof sa);
  sa.sun_family = AF_UNIX;
  u64 l = slen(path);
  if (l >= sizeof sa.sun_path) { S1(NR_close, fd); return -ENAMETOOLONG; }
  mcpy(sa.sun_path, path, l + 1);
  i64 r = S3(NR_connect, fd, &sa, 2 + l + 1);
  if (r < 0) { S1(NR_close, fd); return r; }
  return fd;
}

static inline i64 sys_fork(void) {
  return S5(NR_clone, SIGCHLD, 0, 0, 0, 0);
}

static inline u64 monotonic_ns(void) {
  struct timespec ts = {0, 0};
  S2(NR_clock_gettime, CLOCK_MONOTONIC, &ts);
  return (u64)ts.tv_sec * 1000000000ull + (u64)ts.tv_nsec;
}

#endif  // OLDDOG_SYS_H
