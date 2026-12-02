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
//  * Privileged init syscalls (setuid, setgid, setgroups, capset, chown,
//    selinux xattrs, mknod) are emulated so Android's init and services run
//    without root.
//  * /dev/binder, /dev/hwbinder, and /dev/vndbinder are transparently bridged
//    to olddog-binderd over Unix domain sockets + shared memory (memfd).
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

#include "sys.h"
#include "binder_proto.h"

// ---- architecture ucontext helpers -------------------------------------------

#if defined(__x86_64__)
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
#endif

enum {
  PR_SET_NO_NEW_PRIVS = 38,
  SECCOMP_SET_MODE_FILTER = 1,
  SECCOMP_FILTER_FLAG_TSYNC = 1,
};

void* memcpy(void* d, const void* s, u64 n) { return mcpy(d, s, n); }
void* memset(void* d, int c, u64 n) { return mset(d, c, n); }

static void die(const char* a, const char* b) {
  puts2("olddog-box: "); puts2(a); if (b) { puts2(": "); puts2(b); } puts2("\n");
  S1(NR_exit_group, 127);
  __builtin_unreachable();
}

// ---- state -------------------------------------------------------------------

#define PATH_MAX 4096
static char g_root[PATH_MAX];       // host path of the container root, no trailing '/'
static u64 g_root_len;
static char g_self[PATH_MAX];       // host path of olddog-box (for guest execve)
static char g_exe[PATH_MAX];        // guest path of the running program (for /proc/self/exe)
static u64 g_guest_sigsys[4];       // the guest's own SIGSYS disposition (struct kernel_sigaction)

// ---- user-space binder client state ------------------------------------------

#define MAX_BINDER_FDS     16
#define MAX_BINDER_WAITERS 16

typedef struct {
  int active;
  volatile int done;
  u32 tid;
  struct od_binder_resp resp;
  u8* rx_dst;
  u64 rx_cap;
  u64 rx_got;
  i32 in_fds[OD_BINDER_MAX_FDS];
  int in_nfds;
  i64 io_err;
} BinderWaiter;

typedef struct {
  int active;
  i32 fd;           // socket fd returned to guest as /dev/binder
  i32 shm_fd;       // memfd from olddog-binderd
  u64 mmap_base;    // guest's virtual address of the binder mmap region
  u64 mmap_size;
  volatile u32 tx_lock;
  volatile u32 rx_lock;
  volatile u32 rx_wait_seq;
  BinderWaiter* waiters[MAX_BINDER_WAITERS];
} BinderFd;

static BinderFd g_binder_fds[MAX_BINDER_FDS];
static u8 g_binder_tx_buf[OD_BINDER_MAX_MSG];
static u8 g_binder_rx_scratch[65536];

static void spin_lock(volatile u32* lk) {
  while (__sync_val_compare_and_swap(lk, 0, 1) != 0) {
    S4(NR_futex, lk, FUTEX_WAIT, 1, 0);
  }
}

static void spin_unlock(volatile u32* lk) {
  __sync_lock_release(lk);
  S3(NR_futex, lk, FUTEX_WAKE, 1);
}

static BinderFd* binder_find(i32 fd) {
  for (int i = 0; i < MAX_BINDER_FDS; ++i) {
    if (g_binder_fds[i].active && g_binder_fds[i].fd == fd) return &g_binder_fds[i];
  }
  return NULL;
}

static const char* binder_socket_suffix(const char* path) {
  if (seq(path, "/dev/binder"))    return "/dev/socket/olddog_binder";
  if (seq(path, "/dev/hwbinder"))  return "/dev/socket/olddog_hwbinder";
  if (seq(path, "/dev/vndbinder")) return "/dev/socket/olddog_vndbinder";
  return NULL;
}

static i64 binder_open(const char* guest_path) {
  const char* suffix = binder_socket_suffix(guest_path);
  if (!suffix) return -ENOENT;
  char host_sock[PATH_MAX];
  u64 sl = slen(suffix);
  if (g_root_len + sl + 1 >= PATH_MAX) return -ENAMETOOLONG;
  mcpy(host_sock, g_root, g_root_len);
  mcpy(host_sock + g_root_len, suffix, sl + 1);

  i64 sfd = unix_connect(host_sock, SOCK_STREAM);
  if (sfd < 0) return -ENOENT;

  struct od_binder_hello hello;
  i32 shm_fd = -1;
  int nfds = 0;
  i64 n = recv_with_fds(sfd, &hello, sizeof hello, &shm_fd, 1, &nfds);
  if (n != (i64)sizeof hello || hello.magic != OD_BINDER_HELLO_MAGIC || nfds != 1 || shm_fd < 0) {
    if (shm_fd >= 0) S1(NR_close, shm_fd);
    S1(NR_close, sfd);
    return -EIO;
  }

  // Reuse slot if this fd number was previously tracked and closed by guest.
  BinderFd* slot = binder_find((i32)sfd);
  if (slot) {
    if (slot->shm_fd >= 0) S1(NR_close, slot->shm_fd);
  } else {
    for (int i = 0; i < MAX_BINDER_FDS; ++i) {
      if (!g_binder_fds[i].active) { slot = &g_binder_fds[i]; break; }
    }
  }
  if (!slot) {
    S1(NR_close, shm_fd);
    S1(NR_close, sfd);
    return -EMFILE;
  }
  mset(slot, 0, sizeof *slot);
  slot->active = 1;
  slot->fd = (i32)sfd;
  slot->shm_fd = shm_fd;
  slot->mmap_base = 0;
  slot->mmap_size = hello.shm_size;
  return sfd;
}

static i64 binder_recv_resp(i32 fd, struct od_binder_resp* resp,
                            i32* in_fds, int max_fds, int* in_nfds) {
  for (;;) {
    int nf = 0;
    i64 rn = recv_with_fds(fd, resp, sizeof *resp, in_fds, max_fds, &nf);
    if (rn != (i64)sizeof *resp) {
      for (int i = 0; i < nf; ++i) S1(NR_close, in_fds[i]);
      if (in_nfds) *in_nfds = 0;
      return rn;
    }
    if (resp->status == (i32)OD_BINDER_WAKE_MAGIC) {
      for (int i = 0; i < nf; ++i) S1(NR_close, in_fds[i]);
      continue;
    }
    if (in_nfds) *in_nfds = nf;
    return rn;
  }
}

static int binder_register_waiter(BinderFd* bf, BinderWaiter* w) {
  for (int i = 0; i < MAX_BINDER_WAITERS; ++i) {
    if (!bf->waiters[i]) {
      bf->waiters[i] = w;
      return i;
    }
  }
  return -1;
}

static void binder_unregister_waiter(BinderFd* bf, int idx) {
  if (idx >= 0 && idx < MAX_BINDER_WAITERS) {
    spin_lock(&bf->tx_lock);
    bf->waiters[idx] = NULL;
    spin_unlock(&bf->tx_lock);
  }
}

// Called with bf->rx_lock held: reads one complete response from bf->fd and delivers it
// to the waiting thread matching resp.tid (or all waiters on fatal socket error).
static void binder_rx_pump_one(BinderFd* bf) {
  struct od_binder_resp resp;
  i32 in_fds[OD_BINDER_MAX_FDS];
  int in_nfds = 0;
  i64 rn = binder_recv_resp(bf->fd, &resp, in_fds, OD_BINDER_MAX_FDS, &in_nfds);
  if (rn != (i64)sizeof resp || resp.read_consumed > sizeof g_binder_rx_scratch) {
    for (int i = 0; i < in_nfds; ++i) S1(NR_close, in_fds[i]);
    // Wake all waiters with -EIO.
    for (int i = 0; i < MAX_BINDER_WAITERS; ++i) {
      BinderWaiter* w = bf->waiters[i];
      if (w && !w->done) {
        w->io_err = -EIO;
        __sync_synchronize();
        w->done = 1;
      }
    }
    return;
  }
  if (resp.read_consumed > 0) {
    if (read_all(bf->fd, g_binder_rx_scratch, resp.read_consumed) != (i64)resp.read_consumed) {
      for (int i = 0; i < in_nfds; ++i) S1(NR_close, in_fds[i]);
      for (int i = 0; i < MAX_BINDER_WAITERS; ++i) {
        BinderWaiter* w = bf->waiters[i];
        if (w && !w->done) {
          w->io_err = -EIO;
          __sync_synchronize();
          w->done = 1;
        }
      }
      return;
    }
  }

  BinderWaiter* target = NULL;
  BinderWaiter* fallback = NULL;
  for (int i = 0; i < MAX_BINDER_WAITERS; ++i) {
    BinderWaiter* w = bf->waiters[i];
    if (!w || w->done) continue;
    if (!fallback) fallback = w;
    if (resp.tid != 0 && w->tid == resp.tid) { target = w; break; }
  }
  if (!target) target = fallback;
  if (!target) {
    for (int i = 0; i < in_nfds; ++i) S1(NR_close, in_fds[i]);
    return;
  }

  target->resp = resp;
  target->in_nfds = in_nfds;
  for (int i = 0; i < in_nfds; ++i) target->in_fds[i] = in_fds[i];
  if (resp.read_consumed > 0 && target->rx_dst && target->rx_cap > 0) {
    u64 copy_n = resp.read_consumed < target->rx_cap ? resp.read_consumed : target->rx_cap;
    mcpy(target->rx_dst, g_binder_rx_scratch, copy_n);
    target->rx_got = copy_n;
  } else {
    target->rx_got = 0;
  }
  target->io_err = 0;
  __sync_synchronize();
  target->done = 1;
}

static void binder_wait_for_slot(BinderFd* bf, BinderWaiter* w) {
  while (!w->done) {
    u32 seq = bf->rx_wait_seq;
    if (__sync_val_compare_and_swap(&bf->rx_lock, 0, 1) == 0) {
      if (!w->done) binder_rx_pump_one(bf);
      __sync_lock_release(&bf->rx_lock);
      __sync_fetch_and_add(&bf->rx_wait_seq, 1);
      S3(NR_futex, &bf->rx_wait_seq, FUTEX_WAKE, 1000);
    } else {
      if (!w->done) S4(NR_futex, &bf->rx_wait_seq, FUTEX_WAIT, seq, 0);
    }
  }
}

static i64 binder_simple_rpc(BinderFd* bf, struct od_binder_req* req) {
  BinderWaiter w;
  mset(&w, 0, sizeof w);
  w.active = 1;
  w.tid = req->tid;

  spin_lock(&bf->tx_lock);
  int widx = binder_register_waiter(bf, &w);
  i64 wr = (widx >= 0) ? write_all(bf->fd, req, sizeof *req) : -EAGAIN;
  spin_unlock(&bf->tx_lock);
  if (widx < 0) return -EAGAIN;
  if (wr != (i64)sizeof *req) {
    binder_unregister_waiter(bf, widx);
    return -EIO;
  }

  binder_wait_for_slot(bf, &w);
  binder_unregister_waiter(bf, widx);
  for (int i = 0; i < w.in_nfds; ++i) S1(NR_close, w.in_fds[i]);
  if (w.io_err < 0) return w.io_err;
  return w.resp.status;
}

static i64 binder_mmap(BinderFd* bf, u64 addr, u64 len, int prot, int flags, u64 off) {
  (void)flags;
  u64 map_len = len > bf->mmap_size ? bf->mmap_size : len;
  if (map_len == 0) map_len = bf->mmap_size;
  // Map shared read/write so daemon writes are visible and box.c can patch BINDER_TYPE_FD handles.
  i64 base = xmmap(addr, map_len, prot | PROT_READ | PROT_WRITE, MAP_SHARED, bf->shm_fd, off);
  if (base < 0) return base;
  bf->mmap_base = (u64)base;

  struct od_binder_req req;
  mset(&req, 0, sizeof req);
  req.op = OD_BOP_SET_MMAP_BASE;
  req.pid = (u32)S0(NR_getpid);
  req.tid = (u32)S0(NR_gettid);
  req.uid = 0;  // emulated container root
  req.arg = bf->mmap_base;
  if (binder_simple_rpc(bf, &req) < 0) return -EIO;
  return base;
}

static i64 binder_write_read(BinderFd* bf, struct binder_write_read* bwr) {
  if (!bwr) return -EFAULT;
  u32 tid = (u32)S0(NR_gettid);
  u64 avail = bwr->read_size > bwr->read_consumed ? (bwr->read_size - bwr->read_consumed) : 0;

  BinderWaiter w;
  mset(&w, 0, sizeof w);
  w.active = 1;
  w.tid = tid;
  w.rx_dst = avail > 0 ? ((u8*)bwr->read_buffer + bwr->read_consumed) : NULL;
  w.rx_cap = avail;

  spin_lock(&bf->tx_lock);

  u32 tx_len = 0;
  i32 out_fds[OD_BINDER_MAX_FDS];
  int out_nfds = 0;

  // Serialize BC_* stream, inlining transaction data & offsets and gathering BINDER_TYPE_FD fds.
  const u8* wbuf = (const u8*)bwr->write_buffer;
  u64 wpos = bwr->write_consumed;
  u64 wend = bwr->write_size;
  while (wpos + 4 <= wend) {
    u32 cmd;
    mcpy(&cmd, wbuf + wpos, 4);
    wpos += 4;
    if (tx_len + 4 > OD_BINDER_MAX_MSG) { spin_unlock(&bf->tx_lock); return -ENOMEM; }
    mcpy(g_binder_tx_buf + tx_len, &cmd, 4);
    tx_len += 4;

    switch (cmd) {
      case BC_TRANSACTION:
      case BC_REPLY:
      case BC_TRANSACTION_SG:
      case BC_REPLY_SG: {
        int is_sg = (cmd == BC_TRANSACTION_SG || cmd == BC_REPLY_SG);
        u32 hdr_sz = is_sg ? (u32)sizeof(struct binder_transaction_data_sg)
                           : (u32)sizeof(struct binder_transaction_data);
        if (wpos + hdr_sz > wend) { wpos = wend; break; }
        struct binder_transaction_data tr;
        mcpy(&tr, wbuf + wpos, sizeof tr);
        if (tx_len + hdr_sz + tr.data_size + tr.offsets_size > OD_BINDER_MAX_MSG) {
          spin_unlock(&bf->tx_lock);
          return -ENOMEM;
        }
        mcpy(g_binder_tx_buf + tx_len, wbuf + wpos, hdr_sz);
        tx_len += hdr_sz;
        wpos += hdr_sz;

        u8* dst_data = g_binder_tx_buf + tx_len;
        if (tr.data_size > 0) {
          mcpy(dst_data, (const void*)tr.data.ptr.buffer, tr.data_size);
          tx_len += (u32)tr.data_size;
        }
        u8* dst_offs = g_binder_tx_buf + tx_len;
        if (tr.offsets_size > 0) {
          mcpy(dst_offs, (const void*)tr.data.ptr.offsets, tr.offsets_size);
          tx_len += (u32)tr.offsets_size;
          const u8* sg_ptrs[64];
          u64 sg_lens[64];
          mset(sg_ptrs, 0, sizeof sg_ptrs);
          mset(sg_lens, 0, sizeof sg_lens);
          u64 noffs = tr.offsets_size / sizeof(u64);
          for (u64 i = 0; i < noffs; ++i) {
            u64 off;
            mcpy(&off, dst_offs + i * sizeof(u64), sizeof(u64));
            if (off + sizeof(struct binder_object_header) > tr.data_size) continue;
            struct binder_object_header* hdr = (struct binder_object_header*)(dst_data + off);
            if (hdr->type == BINDER_TYPE_FD && off + sizeof(struct flat_binder_object) <= tr.data_size) {
              struct flat_binder_object* fp = (struct flat_binder_object*)(dst_data + off);
              if (out_nfds < OD_BINDER_MAX_FDS) out_fds[out_nfds++] = (i32)fp->handle;
            } else if (hdr->type == BINDER_TYPE_PTR && off + sizeof(struct binder_buffer_object) <= tr.data_size) {
              struct binder_buffer_object* bo = (struct binder_buffer_object*)(dst_data + off);
              u32 blen = (u32)bo->length;
              u32 bal = (blen + 7u) & ~7u;
              if (tx_len + bal > OD_BINDER_MAX_MSG) { spin_unlock(&bf->tx_lock); return -ENOMEM; }
              if (blen > 0 && bo->buffer) mcpy(g_binder_tx_buf + tx_len, (const void*)bo->buffer, blen);
              if (bal > blen) mset(g_binder_tx_buf + tx_len + blen, 0, bal - blen);
              if (i < 64) {
                sg_ptrs[i] = g_binder_tx_buf + tx_len;
                sg_lens[i] = blen;
              }
              tx_len += bal;
            } else if (hdr->type == BINDER_TYPE_FDA && off + sizeof(struct binder_fd_array_object) <= tr.data_size) {
              struct binder_fd_array_object* fda = (struct binder_fd_array_object*)(dst_data + off);
              if (fda->parent < i && fda->parent < 64 && sg_ptrs[fda->parent] &&
                  fda->parent_offset + fda->num_fds * sizeof(u32) <= sg_lens[fda->parent]) {
                const u32* fd_arr = (const u32*)(sg_ptrs[fda->parent] + fda->parent_offset);
                for (u64 k = 0; k < fda->num_fds; ++k) {
                  if (out_nfds < OD_BINDER_MAX_FDS) out_fds[out_nfds++] = (i32)fd_arr[k];
                }
              }
            }
          }
        }
        break;
      }
      case BC_FREE_BUFFER:
      case BC_DEAD_BINDER_DONE:
        if (wpos + 8 > wend || tx_len + 8 > OD_BINDER_MAX_MSG) { wpos = wend; break; }
        mcpy(g_binder_tx_buf + tx_len, wbuf + wpos, 8);
        tx_len += 8; wpos += 8;
        break;
      case BC_INCREFS:
      case BC_ACQUIRE:
      case BC_RELEASE:
      case BC_DECREFS:
        if (wpos + 4 > wend || tx_len + 4 > OD_BINDER_MAX_MSG) { wpos = wend; break; }
        mcpy(g_binder_tx_buf + tx_len, wbuf + wpos, 4);
        tx_len += 4; wpos += 4;
        break;
      case BC_INCREFS_DONE:
      case BC_ACQUIRE_DONE: {
        u32 sz = (u32)sizeof(struct binder_ptr_cookie);
        if (wpos + sz > wend || tx_len + sz > OD_BINDER_MAX_MSG) { wpos = wend; break; }
        mcpy(g_binder_tx_buf + tx_len, wbuf + wpos, sz);
        tx_len += sz; wpos += sz;
        break;
      }
      case BC_REQUEST_DEATH_NOTIFICATION:
      case BC_CLEAR_DEATH_NOTIFICATION: {
        u32 sz = (u32)sizeof(struct binder_handle_cookie);
        if (wpos + sz > wend || tx_len + sz > OD_BINDER_MAX_MSG) { wpos = wend; break; }
        mcpy(g_binder_tx_buf + tx_len, wbuf + wpos, sz);
        tx_len += sz; wpos += sz;
        break;
      }
      case BC_ENTER_LOOPER:
      case BC_REGISTER_LOOPER:
      case BC_EXIT_LOOPER:
        break;
      default:
        wpos = wend;
        break;
    }
  }

  struct od_binder_req req;
  mset(&req, 0, sizeof req);
  req.op = OD_BOP_WRITE_READ;
  req.pid = (u32)S0(NR_getpid);
  req.tid = tid;
  req.uid = 0;  // emulated container root
  req.payload_len = tx_len;
  req.read_size = avail;
  req.arg = bwr->write_size;

  int widx = binder_register_waiter(bf, &w);
  i64 send_ok = -EAGAIN;
  if (widx >= 0) {
    if (send_with_fds(bf->fd, &req, sizeof req, out_fds, out_nfds) == (i64)sizeof req &&
        (tx_len == 0 || write_all(bf->fd, g_binder_tx_buf, tx_len) == (i64)tx_len)) {
      send_ok = 0;
    } else {
      send_ok = -EIO;
    }
  }
  spin_unlock(&bf->tx_lock);

  if (widx < 0) return -EAGAIN;
  if (send_ok < 0) {
    binder_unregister_waiter(bf, widx);
    return send_ok;
  }

  binder_wait_for_slot(bf, &w);
  binder_unregister_waiter(bf, widx);

  if (w.io_err < 0) {
    for (int i = 0; i < w.in_nfds; ++i) S1(NR_close, w.in_fds[i]);
    return w.io_err;
  }

  if (w.rx_got > 0) {
    // Patch BINDER_TYPE_FD and BINDER_TYPE_FDA handles in received transactions with real SCM_RIGHTS fds.
    if (w.in_nfds > 0 && w.rx_dst) {
      u32 rpos = 0;
      while (rpos + 4 <= w.rx_got) {
        u32 rcmd;
        mcpy(&rcmd, w.rx_dst + rpos, 4);
        rpos += 4;
        if ((rcmd == BR_TRANSACTION || rcmd == BR_REPLY || rcmd == BR_TRANSACTION_SEC_CTX)) {
          u32 tsz = (rcmd == BR_TRANSACTION_SEC_CTX) ? (u32)sizeof(struct binder_transaction_data_secctx)
                                                     : (u32)sizeof(struct binder_transaction_data);
          if (rpos + tsz > w.rx_got) break;
          struct binder_transaction_data rtr;
          mcpy(&rtr, w.rx_dst + rpos, sizeof rtr);
          rpos += tsz;
          if (rtr.offsets_size > 0 && rtr.data.ptr.buffer && rtr.data.ptr.offsets) {
            u8* dbuf = (u8*)rtr.data.ptr.buffer;
            u64* offs = (u64*)rtr.data.ptr.offsets;
            u64 noffs = rtr.offsets_size / sizeof(u64);
            for (u64 i = 0; i < noffs; ++i) {
              u64 off = offs[i];
              if (off + sizeof(struct binder_object_header) > rtr.data_size) continue;
              struct binder_object_header* hdr = (struct binder_object_header*)(dbuf + off);
              if (hdr->type == BINDER_TYPE_FD && off + sizeof(struct flat_binder_object) <= rtr.data_size) {
                struct flat_binder_object* fp = (struct flat_binder_object*)(dbuf + off);
                if ((int)fp->handle < w.in_nfds) fp->handle = (u32)w.in_fds[fp->handle];
              } else if (hdr->type == BINDER_TYPE_FDA &&
                         off + sizeof(struct binder_fd_array_object) <= rtr.data_size) {
                struct binder_fd_array_object* fda = (struct binder_fd_array_object*)(dbuf + off);
                if (fda->parent < i && offs[fda->parent] + sizeof(struct binder_buffer_object) <= rtr.data_size) {
                  struct binder_buffer_object* pbo = (struct binder_buffer_object*)(dbuf + offs[fda->parent]);
                  if (pbo->hdr.type == BINDER_TYPE_PTR && pbo->buffer &&
                      fda->parent_offset + fda->num_fds * sizeof(u32) <= pbo->length) {
                    u32* fd_arr = (u32*)((u8*)pbo->buffer + fda->parent_offset);
                    for (u64 k = 0; k < fda->num_fds; ++k) {
                      if ((int)fd_arr[k] < w.in_nfds) fd_arr[k] = (u32)w.in_fds[fd_arr[k]];
                    }
                  }
                }
              }
            }
          }
        } else if (rcmd == BR_INCREFS || rcmd == BR_ACQUIRE || rcmd == BR_RELEASE || rcmd == BR_DECREFS) {
          rpos += (u32)sizeof(struct binder_ptr_cookie);
        } else if (rcmd == BR_DEAD_BINDER || rcmd == BR_CLEAR_DEATH_NOTIFICATION_DONE) {
          rpos += 8;
        } else if (rcmd == BR_ERROR) {
          rpos += 4;
        }
      }
    }
    bwr->read_consumed += w.rx_got;
  } else {
    for (int i = 0; i < w.in_nfds; ++i) S1(NR_close, w.in_fds[i]);
  }
  bwr->write_consumed = w.resp.write_consumed;
  return w.resp.status;
}

static i64 binder_ioctl(BinderFd* bf, u64 cmd, u64 arg) {
  switch ((u32)cmd) {
    case BINDER_VERSION:
      if (!arg) return -EFAULT;
      ((struct binder_version*)arg)->protocol_version = BINDER_CURRENT_PROTOCOL_VERSION;
      return 0;
    case BINDER_SET_IDLE_TIMEOUT:
    case BINDER_SET_IDLE_PRIORITY:
      return 0;
    case BINDER_SET_MAX_THREADS:
    case BINDER_SET_CONTEXT_MGR:
    case BINDER_SET_CONTEXT_MGR_EXT:
    case BINDER_THREAD_EXIT: {
      struct od_binder_req req;
      mset(&req, 0, sizeof req);
      if ((u32)cmd == BINDER_SET_MAX_THREADS) req.op = OD_BOP_SET_MAX_THREADS;
      else if ((u32)cmd == BINDER_THREAD_EXIT) req.op = OD_BOP_THREAD_EXIT;
      else {
        req.op = OD_BOP_SET_CONTEXT_MGR;
        if ((u32)cmd == BINDER_SET_CONTEXT_MGR_EXT && arg) {
          req.arg = ((const struct flat_binder_object*)arg)->flags;
        }
      }
      req.pid = (u32)S0(NR_getpid);
      req.tid = (u32)S0(NR_gettid);
      req.uid = 0;  // emulated container root
      return binder_simple_rpc(bf, &req);
    }
    case BINDER_WRITE_READ:
      return binder_write_read(bf, (struct binder_write_read*)arg);
    default:
      return -EINVAL;
  }
}

// ---- fast path: let the kernel resolve inside the root -----------------------
//
// openat2(rootfd, path, RESOLVE_IN_ROOT) (Linux 5.6+) treats rootfd as "/":
// absolute symlinks and ".." stay inside it, resolved by the kernel in one
// call and without races. The slow resolver below is the fallback for older
// kernels and for calls that need a path string.

struct open_how { u64 flags, mode, resolve; };
enum { RESOLVE_NO_MAGICLINKS = 0x02, RESOLVE_IN_ROOT = 0x10, F_DUPFD_CLOEXEC = 1030 };
#if defined(__aarch64__)
// Android's app seccomp policy does not allow openat2; use the seccomp-safe openat resolver.
static int g_fast = 0;
#else
static int g_fast = 1;          // cleared if the kernel has no openat2
#endif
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
  if (!g_fast) return -ENOSYS;
  i64 rfd = rootfd();
  if (rfd < 0) return -ENOSYS;
  struct open_how how;
  how.flags = (u64)flags;
  how.mode = (flags & (O_CREAT | O_TMPFILE_BIT)) ? (u64)mode : 0;  // openat2 rejects a stray mode
  how.resolve = RESOLVE_IN_ROOT | RESOLVE_NO_MAGICLINKS;
  i64 fd = S4(NR_openat2, rfd, path, &how, sizeof how);
  if (fd == -ENOSYS) g_fast = 0;
  return fd;
}

// ---- paths -------------------------------------------------------------------

// Recognizes /proc/{self,thread-self,<pid>,<pid>/task/<tid>}/attr/<leaf> and returns pointer to <leaf>.
static const char* proc_attr_leaf(const char* g) {
  if (!sprefix(g, "/proc/")) return NULL;
  const char* p = g + 6;
  if (sprefix(p, "self/attr/")) return p + 10;
  if (sprefix(p, "thread-self/attr/")) return p + 17;
  if (*p < '0' || *p > '9') return NULL;
  while (*p >= '0' && *p <= '9') ++p;
  if (sprefix(p, "/task/")) {
    p += 6;
    if (*p < '0' || *p > '9') return NULL;
    while (*p >= '0' && *p <= '9') ++p;
  }
  if (sprefix(p, "/attr/")) return p + 6;
  return NULL;
}

// Guest paths under these prefixes are the host's own, untranslated.
static int host_passthrough(const char* g) {
  if (sprefix(g, "/proc/") || seq(g, "/proc")) {
    // Emulate SELinux /proc/*/attr/* and /proc/sys/* sysctls inside the container so
    // libselinux and Android init (SetMmapRndBits, SetKptrRestrict, sysctl writes) succeed without root.
    if (proc_attr_leaf(g) != NULL || sprefix(g, "/proc/sys/") || seq(g, "/proc/sys")) return 0;
    return 1;
  }
  if (sprefix(g, "/sys/") || seq(g, "/sys")) {
    return !sprefix(g, "/sys/fs/selinux");
  }
  if (sprefix(g, "/dev/") || seq(g, "/dev")) {
    // Only pass through real kernel pseudo-devices; everything else under /dev
    // (sockets, properties, binder, kmsg, .booting, input, graphics, cgroups) lives in rootfs.
    return seq(g, "/dev/null") || seq(g, "/dev/zero") || seq(g, "/dev/full") ||
           seq(g, "/dev/random") || seq(g, "/dev/urandom") || seq(g, "/dev/tty") ||
           seq(g, "/dev/ptmx") || sprefix(g, "/dev/pts") || seq(g, "/dev/ashmem") ||
           seq(g, "/dev/stdin") || seq(g, "/dev/stdout") || seq(g, "/dev/stderr") ||
           sprefix(g, "/dev/fd") || sprefix(g, "/dev/shm");
  }
  return 0;
}

static int fast_ok(i64 dirfd, const char* path) {
  (void)dirfd;
  if (!g_fast || !path || path[0] != '/') return 0;
  if (proc_attr_leaf(path) != NULL) return 0;  // normalize all /proc/*/attr/* via resolve()
  return !host_passthrough(path);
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

// 128-entry negative-symlink cache: caches guest paths confirmed to exist and
// NOT be symlinks (readlinkat == -EINVAL), cutting per-path syscalls 3-4x on
// Android ARM64 where app seccomp blocks openat2.
#define NOSYM_SLOTS 128
static u64 g_nosym_hash[NOSYM_SLOTS];
static u32 g_nosym_gen = 1;
static u32 g_nosym_slot_gen[NOSYM_SLOTS];

static u64 fnv1a(const char* s, u64 len) {
  u64 h = 14695981039346656037ull;
  for (u64 i = 0; i < len; ++i) {
    h ^= (u8)s[i];
    h *= 1099511628211ull;
  }
  return h ? h : 1;
}

static inline int nosym_hit(const char* guest, u64 glen) {
  u64 h = fnv1a(guest, glen);
  u32 idx = (u32)(h & (NOSYM_SLOTS - 1));
  return g_nosym_slot_gen[idx] == g_nosym_gen && g_nosym_hash[idx] == h;
}

static inline void nosym_add(const char* guest, u64 glen) {
  u64 h = fnv1a(guest, glen);
  u32 idx = (u32)(h & (NOSYM_SLOTS - 1));
  g_nosym_hash[idx] = h;
  g_nosym_slot_gen[idx] = g_nosym_gen;
}

static inline void nosym_invalidate(void) {
  if (++g_nosym_gen == 0) g_nosym_gen = 1;
}

// Resolves guest path `in` (absolute, or relative to guest directory `base`)
// to a canonical guest path, following symlinks inside the root (all of
// them, or all but the last when !follow_last). Writes the host path to out.
static int resolve(const char* base, const char* in, int follow_last, char* out) {
  char work[PATH_MAX], guest[PATH_MAX], link[PATH_MAX], host[PATH_MAX];
  u64 glen = 0;
  int loops = 0;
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
  // Redirect all /proc/*/attr/<leaf> to rootfs /proc/self/attr/<leaf> directly.
  const char* attr_leaf = proc_attr_leaf(work);
  if (attr_leaf && *attr_leaf && !sprefix(attr_leaf, "..")) {
    const char* pfx = "/proc/self/attr/";
    u64 pl = slen(pfx), ll = slen(attr_leaf);
    if (g_root_len + pl + ll + 1 < PATH_MAX) {
      mcpy(out, g_root, g_root_len);
      mcpy(out + g_root_len, pfx, pl);
      mcpy(out + g_root_len + pl, attr_leaf, ll + 1);
      return 0;
    }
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
    if (host_passthrough(guest) &&
        !((seq(guest, "/dev") || seq(guest, "/sys") || seq(guest, "/sys/fs") ||
           seq(guest, "/proc") || seq(guest, "/proc/sys")) && *w != 0)) {
      u64 rl = slen(w);
      if (glen + rl + 1 >= PATH_MAX) return -ENAMETOOLONG;
      mcpy(out, guest, glen);
      mcpy(out + glen, w, rl + 1);
      return 0;
    }
    if (last && !follow_last) break;
    if (nosym_hit(guest, glen)) continue;
    if (g_root_len + glen + 1 >= PATH_MAX) return -ENAMETOOLONG;
    mcpy(host, g_root, g_root_len);
    mcpy(host + g_root_len, guest, glen + 1);
    i64 ll = S4(NR_readlinkat, AT_FDCWD, host, link, PATH_MAX - 1);
    if (ll < 0) {
      if (ll == -EINVAL) nosym_add(guest, glen);  // confirmed non-symlink
      continue;
    }
    if (++loops > 40) return -ELOOP;
    link[ll] = 0;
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
      pop(guest, &glen);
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
  if (!to_guest(host, out)) {
    mcpy(out, host, slen(host) + 1);
  }
  return 0;
}

// Translates (dirfd, path) for an *at() syscall into an AT_FDCWD-relative
// absolute host path in `out`. Empty paths (AT_EMPTY_PATH) are left alone.
static int xlat_at(i64 dirfd, const char* path, int follow_last, char* out) {
  if (!path) return -EFAULT;
  if (!path[0]) { out[0] = 0; return 1; }
  char base[PATH_MAX];
  if (path[0] != '/') {
    int r = guest_dir_of(dirfd, base);
    if (r) return r;
  } else {
    base[0] = '/';
    base[1] = 0;
  }
  return resolve(base, path, follow_last, out);
}

// ---- ELF loading -------------------------------------------------------------

typedef struct { u8 ident[16]; u16 type, machine; u32 version; u64 entry, phoff, shoff; u32 flags;
                 u16 ehsize, phentsize, phnum, shentsize, shnum, shstrndx; } Ehdr;
typedef struct { u32 type, flags; u64 offset, vaddr, paddr, filesz, memsz, align; } Phdr;
enum { PT_LOAD = 1, PT_INTERP = 3, PT_PHDR = 6, ET_EXEC = 2, ET_DYN = 3 };
enum { AT_NULL = 0, AT_PHDR = 3, AT_PHENT = 4, AT_PHNUM = 5, AT_PAGESZ = 6, AT_BASE = 7, AT_FLAGS = 8,
       AT_ENTRY = 9, AT_UID = 11, AT_EUID = 12, AT_GID = 13, AT_EGID = 14, AT_PLATFORM = 15, AT_HWCAP = 16,
       AT_CLKTCK = 17, AT_SECURE = 23, AT_RANDOM = 25, AT_HWCAP2 = 26, AT_EXECFN = 31, AT_SYSINFO_EHDR = 33,
       AT_MINSIGSTKSZ = 51 };

typedef struct { u64 base, entry, phdr, phnum; char interp[PATH_MAX]; } Image;

static u64 g_auxv_host[64];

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
    i64 m = xmmap(0, hi - lo, 0, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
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
      if (p->filesz && page_end > zero_from) mset((void*)zero_from, 0, page_end - zero_from);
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
    int rr = resolve("/", exe.interp, 1, ihost);
    int lr = rr ? rr : load_elf(ihost, &interp);
    if (lr) {
      puts2("olddog-box: error "); putnum(lr); puts2(" loading interp "); puts2(exe.interp);
      if (!rr) { puts2(" -> "); puts2(ihost); }
      puts2("\n");
      die("can't load interpreter", exe.interp);
    }
    entry = interp.entry;
    interp_base = interp.base;
  }
  mcpy(g_exe, guest_path, slen(guest_path) + 1);

  // Place the guest's initial stack directly inside the real kernel [stack] VMA
  // (below our current stack frame so PUSHSTR grows away from argv/envp and locals).
  // Android bionic pthread_getattr_np() and ART's implicit stack overflow guard
  // require sp to live inside the kernel [stack] VMA.
  volatile u64 frame_anchor = 0;
  u64 sp = ((u64)&frame_anchor - 8192) & ~15ul;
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
      AT_UID, 0, AT_EUID, 0, AT_GID, 0, AT_EGID, 0,
      AT_PLATFORM, platform, AT_HWCAP, g_auxv_host[AT_HWCAP],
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

// ---- the SIGSYS handler ------------------------------------------------------

static i64 do_execve(const char* path, char** argv, char** envp) {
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

static inline void fix_stat(void* buf) {
  if (!buf) return;
#if defined(__x86_64__)
  *(u32*)((u8*)buf + 28) = 0;  // st_uid
  *(u32*)((u8*)buf + 32) = 0;  // st_gid
#else
  *(u32*)((u8*)buf + 24) = 0;  // st_uid (asm-generic)
  *(u32*)((u8*)buf + 28) = 0;  // st_gid
#endif
}

static inline void fix_statx(void* buf) {
  if (!buf) return;
  *(u32*)((u8*)buf + 20) = 0;  // stx_uid
  *(u32*)((u8*)buf + 24) = 0;  // stx_gid
}

// Emulates /sys/fs/selinux/{create,access,class/*} for libselinux permissive virtual SELinux.
// Returns >= 0 fd or negative errno if handled, or -ENOSYS if not a virtual selinux path.
static i64 selinux_virtual_open(const char* path, i64 flags) {
  if (!path || !sprefix(path, "/sys/fs/selinux/")) return -ENOSYS;
  const char* sub = path + 16;
  const char* sock_suffix = NULL;
  if (seq(sub, "create")) sock_suffix = "/dev/socket/olddog_secreate";
  else if (seq(sub, "access")) sock_suffix = "/dev/socket/olddog_seaccess";
  if (sock_suffix) {
    u64 sl = slen(sock_suffix);
    if (g_root_len + sl + 1 >= 108) return -ENAMETOOLONG;
    i64 sfd = S3(NR_socket, AF_UNIX, SOCK_STREAM | ((flags & O_CLOEXEC) ? SOCK_CLOEXEC : 0), 0);
    if (sfd < 0) return sfd;
    struct sockaddr_un sa;
    mset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    mcpy(sa.sun_path, g_root, g_root_len);
    mcpy(sa.sun_path + g_root_len, sock_suffix, sl + 1);
    i64 cr = S3(NR_connect, sfd, &sa, 2 + g_root_len + sl + 1);
    if (cr < 0) { S1(NR_close, sfd); return cr; }
    return sfd;
  }
  if (sprefix(sub, "class/")) {
    // Check for "class/<classname>/perms" or "class/<classname>/perms/<permname>".
    const char* p = sub + 6;
    while (*p && *p != '/') ++p;
    char one[PATH_MAX];
    const char* s = (flags & O_DIRECTORY) ? "/sys/fs/selinux/empty_dir" : "/sys/fs/selinux/one";
    if (seq(p, "/perms") || seq(p, "/perms/")) {
      s = "/sys/fs/selinux/perms_dir";
    } else if (sprefix(p, "/perms/") && p[7] != 0 && !sprefix(p + 7, "..")) {
      const char* perm = p + 7;
      const char* pfx = "/sys/fs/selinux/perms_dir/";
      u64 pl = slen(pfx), nl = slen(perm);
      if (g_root_len + pl + nl + 1 < PATH_MAX) {
        mcpy(one, g_root, g_root_len);
        mcpy(one + g_root_len, pfx, pl);
        mcpy(one + g_root_len + pl, perm, nl + 1);
        i64 pfd = S4(NR_openat, AT_FDCWD, one, O_RDONLY | (flags & O_CLOEXEC), 0);
        if (pfd >= 0) return pfd;
      }
    }
    u64 sl = slen(s);
    if (g_root_len + sl + 1 >= PATH_MAX) return -ENAMETOOLONG;
    mcpy(one, g_root, g_root_len);
    mcpy(one + g_root_len, s, sl + 1);
    return S4(NR_openat, AT_FDCWD, one, O_RDONLY | (flags & (O_CLOEXEC | O_DIRECTORY)), 0);
  }
  return -ENOSYS;
}

static void on_sigsys(int sig, void* info, void* uc) {
  (void)sig;
  const int nr = *(int*)((u8*)info + 24);  // siginfo._sigsys._syscall
  i64 a[6];
  for (int i = 0; i < 6; ++i) a[i] = *uc_arg(uc, i);
  char p1[PATH_MAX], p2[PATH_MAX];
  i64 r = -ENOSYS;
  int x;
#define AT1(dfd, path, follow, out) ((x = xlat_at((dfd), (const char*)(path), (follow), (out))) < 0 ? x : x)
#define FAILED(v) ((v) < 0)
  switch (nr) {
    case NR_openat2: {
      const char* path = (const char*)a[1];
      if (path && binder_socket_suffix(path)) { r = binder_open(path); break; }
      const struct open_how* h = (const struct open_how*)a[2];
      if (!h || (u64)a[3] < sizeof(struct open_how)) { r = -EINVAL; break; }
      if ((r = selinux_virtual_open(path, (i64)h->flags)) != -ENOSYS) break;
      i64 mode = (h->flags & O_CREAT) ? ((i64)h->mode | 0600) : (i64)h->mode;
      if (fast_ok(a[0], path)) {
        i64 rfd = rootfd();
        struct open_how how = *h;
        if (how.flags & O_CREAT) how.mode |= 0600;
        how.resolve |= RESOLVE_IN_ROOT;
        r = S4(NR_openat2, rfd, a[1], &how, sizeof how);
        break;
      }
      if (FAILED(x = AT1(a[0], a[1], !(h->flags & O_NOFOLLOW), p1))) { r = x; break; }
      r = S4(NR_openat, AT_FDCWD, p1, (i64)h->flags, mode);
      break;
    }
    case NR_openat: {
      const char* path = (const char*)a[1];
      if (path && binder_socket_suffix(path)) { r = binder_open(path); break; }
      if ((r = selinux_virtual_open(path, a[2])) != -ENOSYS) break;
      i64 mode = (a[2] & O_CREAT) ? (a[3] | 0600) : a[3];
      if (fast_ok(a[0], path) && (r = fast_open(path, a[2], mode)) != -ENOSYS) break;
      if (FAILED(x = AT1(a[0], a[1], !(a[2] & O_NOFOLLOW), p1))) { r = x; break; }
      r = x == 1 ? S4(NR_openat, a[0], a[1], a[2], mode) : S4(NR_openat, AT_FDCWD, p1, a[2], mode);
      break;
    }
    case NR_mmap: {
      BinderFd* bf = binder_find((i32)a[4]);
      if (bf) {
        r = binder_mmap(bf, (u64)a[0], (u64)a[1], (int)a[2], (int)a[3], (u64)a[5]);
      } else {
        // Non-binder file mmap: pass through directly.
        r = xmmap((u64)a[0], (u64)a[1], (int)a[2], (int)a[3], a[4], (u64)a[5]);
      }
      break;
    }
    case NR_ioctl: {
      BinderFd* bf = binder_find((i32)a[0]);
      if (bf) r = binder_ioctl(bf, (u64)a[1], (u64)a[2]);
      else r = S3(NR_ioctl, a[0], a[1], a[2]);
      break;
    }
    case NR_fstat:
      if (a[0] == ROOT_FD) {
        r = S4(NR_newfstatat, AT_FDCWD, "/dev/null", a[1], 0);
      } else {
        r = S2(NR_fstat, a[0], a[1]);
      }
      if (r == 0) fix_stat((void*)a[1]);
      break;
    case NR_newfstatat:
      if (fast_ok(a[0], (const char*)a[1])) {
        i64 fd = fast_open((const char*)a[1], O_PATH | ((a[3] & AT_SYMLINK_NOFOLLOW) ? O_NOFOLLOW : 0), 0);
        if (fd != -ENOSYS) {
          r = fd < 0 ? fd : S4(NR_newfstatat, fd, "", a[2], AT_EMPTY_PATH);
          if (fd >= 0) S1(NR_close, fd);
          if (r == 0) fix_stat((void*)a[2]);
          break;
        }
      }
      if (FAILED(x = AT1(a[0], a[1], !(a[3] & AT_SYMLINK_NOFOLLOW), p1))) { r = x; break; }
      r = x == 1 ? S4(NR_newfstatat, a[0], a[1], a[2], a[3]) : S4(NR_newfstatat, AT_FDCWD, p1, a[2], a[3]);
      if (r == 0) fix_stat((void*)a[2]);
      break;
    case NR_statx:
      if (fast_ok(a[0], (const char*)a[1])) {
        i64 fd = fast_open((const char*)a[1], O_PATH | ((a[2] & AT_SYMLINK_NOFOLLOW) ? O_NOFOLLOW : 0), 0);
        if (fd != -ENOSYS) {
          r = fd < 0 ? fd : S5(NR_statx, fd, "", (a[2] & ~AT_SYMLINK_NOFOLLOW) | AT_EMPTY_PATH, a[3], a[4]);
          if (fd >= 0) S1(NR_close, fd);
          if (r == 0) fix_statx((void*)a[4]);
          break;
        }
      }
      if (FAILED(x = AT1(a[0], a[1], !(a[2] & AT_SYMLINK_NOFOLLOW), p1))) { r = x; break; }
      r = x == 1 ? S5(NR_statx, a[0], a[1], a[2], a[3], a[4]) : S5(NR_statx, AT_FDCWD, p1, a[2], a[3], a[4]);
      if (r == 0) fix_statx((void*)a[4]);
      break;
    case NR_faccessat:
    case NR_faccessat2:
      if (FAILED(x = AT1(a[0], a[1], 1, p1))) { r = x; break; }
#if defined(__aarch64__)
      r = S4(NR_faccessat, AT_FDCWD, p1, a[2], 0);
#else
      r = S4(nr, AT_FDCWD, p1, a[2], nr == NR_faccessat2 ? a[3] : 0);
#endif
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
      if (seq(path, "/proc/self/root")) {
        if ((u64)a[3] > 0) ((char*)a[2])[0] = '/';
        r = (u64)a[3] > 0 ? 1 : 0;
        break;
      }
      if (seq(path, "/proc/self/fd/900")) {
        static const char kNull[] = "/dev/null";
        u64 n = sizeof(kNull) - 1;
        if (n > (u64)a[3]) n = (u64)a[3];
        mcpy((void*)a[2], kNull, n);
        r = (i64)n;
        break;
      }
      char buf[PATH_MAX];
      i64 n = -ENOSYS;
      if (fast_ok(a[0], path)) {
        i64 fd = fast_open(path, O_PATH | O_NOFOLLOW, 0);
        if (fd != -ENOSYS) {
          n = fd < 0 ? fd : S4(NR_readlinkat, fd, "", buf, PATH_MAX - 1);
          if (fd >= 0) S1(NR_close, fd);
        }
      }
      if (n == -ENOSYS) {
        if (FAILED(x = AT1(a[0], a[1], 0, p1))) { r = x; break; }
        n = S4(NR_readlinkat, AT_FDCWD, p1, buf, PATH_MAX - 1);
      }
      if (n < 0) { r = n; break; }
      buf[n] = 0;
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
    case NR_mknodat: {
      if (FAILED(x = AT1(a[0], a[1], 0, p1))) { r = x; break; }
      // Android app seccomp blocks mknodat; create a placeholder node via openat.
      i64 fd = S4(NR_openat, AT_FDCWD, p1, O_CREAT | O_WRONLY | O_CLOEXEC, 0666);
      if (fd >= 0) S1(NR_close, fd);
      r = 0;
      break;
    }
    case NR_unlinkat:
      if (FAILED(x = AT1(a[0], a[1], 0, p1))) { r = x; break; }
      r = S3(NR_unlinkat, AT_FDCWD, p1, a[2]);
      if (r == 0) nosym_invalidate();
      break;
    case NR_symlinkat:
      if (FAILED(x = AT1(a[1], a[2], 0, p1))) { r = x; break; }
      r = S3(NR_symlinkat, a[0], AT_FDCWD, p1);
      if (r == 0) nosym_invalidate();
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
      r = (nr == NR_renameat || a[4] == 0)
              ? S4(NR_renameat, AT_FDCWD, p1, AT_FDCWD, p2)
              : S5(NR_renameat2, AT_FDCWD, p1, AT_FDCWD, p2, a[4]);
      if (r == 0) nosym_invalidate();
      break;
    case NR_fchmod:
      r = S2(NR_fchmod, a[0], a[1] | 0600);
      if (r == -EPERM || r == -EACCES) r = 0;
      break;
    case NR_fchmodat:
      if (FAILED(x = AT1(a[0], a[1], 1, p1))) { r = x; break; }
      r = S3(NR_fchmodat, AT_FDCWD, p1, a[2] | 0600);
      if (r == -EPERM || r == -EACCES) r = 0;
      break;
    case NR_fchownat:
    case NR_fchown:
      r = 0;  // never call host chown (blocked by Android app seccomp)
      break;
    case NR_utimensat:
      if (!a[1]) { r = S4(NR_utimensat, a[0], 0, a[2], a[3]); break; }
      if (FAILED(x = AT1(a[0], a[1], !(a[3] & AT_SYMLINK_NOFOLLOW), p1))) { r = x; break; }
      r = S4(NR_utimensat, AT_FDCWD, p1, a[2], a[3]);
      break;
    case NR_execve:
      r = do_execve((const char*)a[0], (char**)a[1], (char**)a[2]);
      break;
    case NR_execveat:
      if (a[1] && ((const char*)a[1])[0] == '/') r = do_execve((const char*)a[1], (char**)a[2], (char**)a[3]);
      else r = -EINVAL;
      break;
    case NR_chdir:
      if (FAILED(x = AT1(AT_FDCWD, a[0], 1, p1))) { r = x; break; }
      r = S1(NR_chdir, p1);
      break;
    case NR_getuid: case NR_geteuid: case NR_getgid: case NR_getegid:
    case NR_chroot: case NR_mount: case NR_umount2: case NR_pivot_root:
    case NR_setuid: case NR_setgid: case NR_setresuid: case NR_setresgid:
    case NR_setreuid: case NR_setregid: case NR_setfsuid: case NR_setfsgid:
    case NR_setgroups: case NR_capset: case NR_prctl: case NR_sethostname: case NR_setdomainname:
    case NR_setpriority: case NR_ioprio_set: case NR_sched_setscheduler:
    case NR_syslog: case NR_unshare: case NR_swapon: case NR_swapoff:
    case NR_init_module: case NR_finit_module: case NR_delete_module: case NR_acct:
    case NR_reboot:
      r = 0;  // emulated root & privileged ops (also avoids Android app seccomp kills)
      break;
    case NR_getcwd: {
      char h[PATH_MAX], g[PATH_MAX];
      i64 n = S2(NR_getcwd, h, PATH_MAX);
      if (n < 0) { r = n; break; }
      const char* out = to_guest(h, g) ? g : h;
      u64 l = slen(out) + 1;
      if (l > (u64)a[1]) { r = -ERANGE; break; }
      mcpy((void*)a[0], out, l);
      r = (i64)l;
      break;
    }
    case NR_statfs:
      if (FAILED(x = AT1(AT_FDCWD, a[0], 1, p1))) { r = x; break; }
      r = S2(NR_statfs, p1, a[1]);
      if (r == 0 && a[0] && sprefix((const char*)a[0], "/sys/fs/selinux") && a[1]) {
        *(u64*)a[1] = 0xf97cff8cul;  // SELINUX_MAGIC so libselinux uses virtual /sys/fs/selinux
      }
      break;
    case NR_truncate:
      if (FAILED(x = AT1(AT_FDCWD, a[0], 1, p1))) { r = x; break; }
      r = S2(nr, p1, a[1]);
      break;
    case NR_inotify_add_watch:
      if (FAILED(x = AT1(AT_FDCWD, a[1], 1, p1))) { r = x; break; }
      r = S3(nr, a[0], p1, a[2]);
      break;
    case NR_setxattr: case NR_lsetxattr: case NR_fsetxattr:
    case NR_removexattr: case NR_fremovexattr:
      r = 0;  // ignore SELinux restorecon xattr writes without calling host kernel
      break;
    case NR_getxattr: case NR_lgetxattr: case NR_fgetxattr: {
      const char* attr = (const char*)a[1];
      if (attr && seq(attr, "security.selinux")) {
        static const char kCtx[] = "u:object_r:system_file:s0";
        u64 sz = sizeof(kCtx);
        if (a[3] == 0) {
          r = (i64)sz;
        } else if ((u64)a[3] < sz) {
          r = -ERANGE;
        } else {
          mcpy((void*)a[2], kCtx, sz);
          r = (i64)sz;
        }
      } else {
        r = -ENODATA;
      }
      break;
    }
    case NR_listxattr: case NR_llistxattr: case NR_flistxattr:
      r = -ENODATA;  // Android app seccomp blocks xattr syscalls
      break;
    case NR_getsockopt:
      if (a[1] == SOL_SOCKET && a[2] == SO_PEERSEC && a[3] && a[4]) {
        static const char kPeer[] = "u:r:init:s0";
        u32 want = *(u32*)a[4];
        u32 n = (u32)sizeof(kPeer);
        if (want < n) {
          *(u32*)a[4] = n;
          r = -ERANGE;
        } else {
          mcpy((void*)a[3], kPeer, n);
          *(u32*)a[4] = n;
          r = 0;
        }
      } else {
        r = S5(NR_getsockopt, a[0], a[1], a[2], a[3], a[4]);
      }
      break;
    case NR_getsockname:
    case NR_getpeername: {
      r = S3(nr, a[0], a[1], a[2]);
      if (r == 0 && a[1] && a[2]) {
        u32 len = *(u32*)a[2];
        const u16* fam = (const u16*)a[1];
        if (len > 2 && *fam == AF_UNIX && ((const char*)a[1])[2] != 0) {
          char hpath[110] = {0}, gpath[PATH_MAX];
          u64 n = len - 2;
          if (n > 107) n = 107;
          mcpy(hpath, (const char*)a[1] + 2, n);
          if (to_guest(hpath, gpath)) {
            u64 gl = slen(gpath);
            if (gl < 108) {
              mcpy((char*)a[1] + 2, gpath, gl + 1);
              *(u32*)a[2] = (u32)(2 + gl + 1);
            }
          }
        }
      }
      break;
    }
    case NR_connect:
    case NR_bind: {
      const u16* fam = (const u16*)a[1];
      if (a[1] && a[2] > 2 && *fam == AF_UNIX && ((const char*)a[1])[2] != 0) {
        char name[110] = {0};
        u64 n = (u64)a[2] - 2;
        if (n > 107) n = 107;
        mcpy(name, (const char*)a[1] + 2, n);
        if (FAILED(x = AT1(AT_FDCWD, name, 1, p1))) { r = x; break; }
        u8 sa[2 + 108];
        sa[0] = AF_UNIX; sa[1] = 0;
        u64 l = slen(p1);
        i64 tmp_dfd = -1;
        if (l >= 108) {
          // Shorten via /proc/self/fd/<dfd>/<basename> so long app data dirs never hit sun_path[108].
          u64 slash = l;
          while (slash > 0 && p1[slash - 1] != '/') --slash;
          if (slash == 0 || l - slash >= 80) { r = -ENAMETOOLONG; break; }
          char dirp[PATH_MAX];
          mcpy(dirp, p1, slash);
          dirp[slash] = 0;
          tmp_dfd = S3(NR_openat, AT_FDCWD, dirp, O_PATH | O_DIRECTORY | O_CLOEXEC);
          if (tmp_dfd < 0) { r = tmp_dfd; break; }
          char shortp[108];
          const char* pfx = "/proc/self/fd/";
          u64 k = slen(pfx);
          mcpy(shortp, pfx, k);
          char digits[24];
          int d = 0;
          u64 v = (u64)tmp_dfd;
          do { digits[d++] = (char)('0' + v % 10); v /= 10; } while (v);
          while (d) shortp[k++] = digits[--d];
          shortp[k++] = '/';
          u64 bl = l - slash;
          mcpy(shortp + k, p1 + slash, bl + 1);
          l = k + bl;
          mcpy(sa + 2, shortp, l + 1);
        } else {
          mcpy(sa + 2, p1, l + 1);
        }
        r = S3(nr, a[0], sa, 2 + l + 1);
        if (tmp_dfd >= 0) S1(NR_close, tmp_dfd);
      } else {
        r = S3(nr, a[0], a[1], a[2]);
      }
      break;
    }
    case NR_close_range: {
      r = 0;
#if defined(__aarch64__)
      u64 first = (u64)a[0], last = (u32)a[1];
      if (last > 1024) last = 1024;
      for (u64 fd = first; fd <= last; ++fd) {
        if (fd != ROOT_FD) S1(NR_close, (i64)fd);
      }
#else
      if ((u64)a[0] < ROOT_FD) r = S3(NR_close_range, a[0], ROOT_FD - 1, a[2]);
      if (r == 0 && (u32)a[1] > ROOT_FD) r = S3(NR_close_range, ROOT_FD + 1, a[1], a[2]);
#endif
      break;
    }
#if defined(__x86_64__)
    case NR_dup2:
      r = -EBUSY;
      break;
#endif
    case NR_dup3:
      r = a[1];  // keep ROOT_FD intact while allowing Zygote ReopenOrDetach(/dev/null, ROOT_FD)
      break;
    case NR_close:
      r = 0;
      break;
    case NR_rt_sigaction:
      if (a[0] == SIGSYS) {
        if (a[2]) mcpy((void*)a[2], g_guest_sigsys, sizeof g_guest_sigsys);
        if (a[1]) mcpy(g_guest_sigsys, (void*)a[1], sizeof g_guest_sigsys);
        r = 0;
      } else if (a[1]) {
        // Never allow any guest signal handler (e.g. debuggerd SIGABRT) to mask SIGSYS.
        u64 act_copy[4];
        mcpy(act_copy, (const void*)a[1], sizeof act_copy);
        act_copy[3] &= ~(1ul << (SIGSYS - 1));
        r = S4(NR_rt_sigaction, a[0], act_copy, a[2], a[3]);
      } else {
        r = S4(NR_rt_sigaction, a[0], a[1], a[2], a[3]);
      }
      break;
    case NR_rt_sigprocmask: {
      // rt_sigreturn restores ucontext->uc_sigmask when leaving on_sigsys, so we
      // must update uc_sigmask directly and keep SIGSYS unmasked.
#if defined(__x86_64__)
      u64* uc_mask = (u64*)((u8*)uc + 296);
#else
      u64* uc_mask = (u64*)((u8*)uc + 40);
#endif
      if (a[2]) *(u64*)a[2] = *uc_mask;
      if (a[1]) {
        u64 in = *(const u64*)a[1];
        if (a[0] == 0) *uc_mask |= in;        // SIG_BLOCK
        else if (a[0] == 1) *uc_mask &= ~in;  // SIG_UNBLOCK
        else if (a[0] == 2) *uc_mask = in;    // SIG_SETMASK
        *uc_mask &= ~(1ul << (SIGSYS - 1));
      }
      r = 0;
      break;
    }
#if defined(__x86_64__)
    case NR_open: {
      const char* path = (const char*)a[0];
      if (path && binder_socket_suffix(path)) { r = binder_open(path); break; }
      if ((r = selinux_virtual_open(path, a[1])) != -ENOSYS) break;
      i64 mode = (a[1] & O_CREAT) ? (a[2] | 0600) : a[2];
      if (FAILED(x = AT1(AT_FDCWD, a[0], !(a[1] & O_NOFOLLOW), p1))) { r = x; break; }
      r = S4(NR_openat, AT_FDCWD, p1, a[1], mode);
      break;
    }
    case NR_stat: case NR_lstat:
      if (FAILED(x = AT1(AT_FDCWD, a[0], nr == NR_stat, p1))) { r = x; break; }
      r = S4(NR_newfstatat, AT_FDCWD, p1, a[1], nr == NR_lstat ? AT_SYMLINK_NOFOLLOW : 0);
      if (r == 0) fix_stat((void*)a[1]);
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
        case NR_chmod: r = S3(NR_fchmodat, AT_FDCWD, p1, a[1] | 0600); if (r == -EPERM || r == -EACCES) r = 0; break;
        case NR_chown: case NR_lchown: r = 0; break;
        case NR_mknod: {
          i64 fd = S4(NR_openat, AT_FDCWD, p1, O_CREAT | O_WRONLY | O_CLOEXEC, 0666);
          if (fd >= 0) S1(NR_close, fd);
          r = 0;
          break;
        }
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
    default:
      puts2("[olddog-box] unhandled sigsys nr=");
      putnum(nr);
      puts2("\n");
      r = -ENOSYS;
      break;
  }
  *uc_ret(uc) = r;
}

// ---- seccomp -----------------------------------------------------------------

typedef struct { u16 code; u8 jt, jf; u32 k; } Filter;
enum {
  LD_W_ABS = 0x20,
  ALU_AND_K = 0x54,
  JEQ_K = 0x15, JGT_K = 0x25, JGE_K = 0x35,
  JA = 0x05, RET_K = 0x06,
};
#define RET_ALLOW 0x7fff0000u
#define RET_TRAP  0x00030000u
#define RET_KILL  0x80000000u
#define ARG_LO(i) (16 + 8 * (i))
#define ARG_HI(i) (16 + 8 * (i) + 4)

static const int kTrapped[] = {
    NR_openat, NR_fstat, NR_newfstatat, NR_statx, NR_faccessat, NR_faccessat2, NR_readlinkat, NR_mkdirat,
    NR_mknodat, NR_unlinkat, NR_symlinkat, NR_linkat, NR_renameat, NR_renameat2, NR_fchmod, NR_fchmodat,
    NR_fchownat, NR_fchown, NR_utimensat, NR_execve, NR_execveat, NR_chdir, NR_chroot, NR_mount, NR_umount2,
    NR_pivot_root, NR_getcwd, NR_statfs, NR_truncate, NR_inotify_add_watch, NR_getxattr, NR_lgetxattr,
    NR_fgetxattr, NR_setxattr, NR_lsetxattr, NR_fsetxattr, NR_listxattr, NR_llistxattr, NR_flistxattr,
    NR_removexattr, NR_fremovexattr, NR_connect, NR_bind, NR_getsockname, NR_getpeername,
    NR_rt_sigaction, NR_rt_sigprocmask, NR_openat2,
    NR_getuid, NR_geteuid, NR_getgid, NR_getegid,
    NR_setuid, NR_setgid, NR_setresuid, NR_setresgid, NR_setreuid, NR_setregid, NR_setfsuid, NR_setfsgid,
    NR_setgroups, NR_capset, NR_sethostname, NR_setdomainname, NR_setpriority, NR_ioprio_set,
    NR_sched_setscheduler, NR_syslog, NR_unshare, NR_swapon, NR_swapoff, NR_init_module, NR_finit_module,
    NR_delete_module, NR_acct, NR_reboot,
#if defined(__x86_64__)
    NR_open, NR_stat, NR_lstat, NR_access, NR_readlink, NR_mkdir, NR_rmdir, NR_unlink, NR_chmod, NR_chown,
    NR_lchown, NR_mknod, NR_utime, NR_rename, NR_link, NR_symlink,
#endif
};
#define NTRAPPED (int)(sizeof kTrapped / sizeof kTrapped[0])

enum { L_ALLOW, L_TRAP, L_CLOSE, L_DUP, L_CLOSE_RANGE, L_IOCTL, L_MMAP, L_GETSOCKOPT, L_PRCTL, L_COUNT };
typedef struct {
  Filter insn[512];
  int n;
  int label[L_COUNT];
  struct { int at, label, which; } fix[256];
  int nfix;
} Asm;
static void emit(Asm* a, u16 code, u32 k) { a->insn[a->n++] = (Filter){code, 0, 0, k}; }
static void jcond(Asm* a, u16 code, u32 k, int t, int f) {
  if (t >= 0) a->fix[a->nfix++] = (typeof(a->fix[0])){a->n, t, 0};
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
    if (a->fix[i].which == 2) { a->insn[a->fix[i].at].k = (u32)d; continue; }
    if (d > 255) die("seccomp filter too large", NULL);
    if (a->fix[i].which == 0) a->insn[a->fix[i].at].jt = (u8)d;
    else a->insn[a->fix[i].at].jf = (u8)d;
  }
}

static void install_filter(void) {
  static Asm A;
  Asm* a = &A;
  emit(a, LD_W_ABS, 4);  // arch
  a->insn[a->n++] = (Filter){JEQ_K, 1, 0, AUDIT_ARCH_SELF};
  emit(a, RET_K, RET_KILL);
  // The box's own calls carry MAGIC in arg 5 (note: mmap uses arg 5 as file offset,
  // and we never trap anonymous mmap; non-binder file mmap from inside box_main
  // happens before install_filter or uses xmmap which we allow when from box).
  emit(a, LD_W_ABS, ARG_LO(5));
  a->insn[a->n++] = (Filter){JEQ_K, 0, 3, (u32)MAGIC};
  emit(a, LD_W_ABS, ARG_HI(5));
  a->insn[a->n++] = (Filter){JEQ_K, 0, 1, (u32)(MAGIC >> 32)};
  emit(a, RET_K, RET_ALLOW);
  emit(a, LD_W_ABS, 0);  // nr
  jcond(a, JEQ_K, NR_close, L_CLOSE, -1);
#if defined(__x86_64__)
  jcond(a, JEQ_K, NR_dup2, L_DUP, -1);
#endif
  jcond(a, JEQ_K, NR_dup3, L_DUP, -1);
  jcond(a, JEQ_K, NR_close_range, L_CLOSE_RANGE, -1);
  jcond(a, JEQ_K, NR_ioctl, L_IOCTL, -1);
  jcond(a, JEQ_K, NR_mmap, L_MMAP, -1);
  jcond(a, JEQ_K, NR_getsockopt, L_GETSOCKOPT, -1);
  jcond(a, JEQ_K, NR_prctl, L_PRCTL, -1);
  for (int i = 0; i < NTRAPPED; ++i) jcond(a, JEQ_K, (u32)kTrapped[i], L_TRAP, -1);
  jump(a, L_ALLOW);

  place(a, L_CLOSE);
  emit(a, LD_W_ABS, ARG_LO(0));
  jcond(a, JEQ_K, ROOT_FD, L_TRAP, L_ALLOW);

  place(a, L_DUP);
  emit(a, LD_W_ABS, ARG_LO(1));
  jcond(a, JEQ_K, ROOT_FD, L_TRAP, L_ALLOW);

  place(a, L_CLOSE_RANGE);
  emit(a, LD_W_ABS, ARG_LO(0));
  jcond(a, JGT_K, ROOT_FD, L_ALLOW, -1);
  emit(a, LD_W_ABS, ARG_LO(1));
  jcond(a, JGE_K, ROOT_FD, L_TRAP, L_ALLOW);

  // Only trap Binder ioctls (type byte 'b' = 0x62 in bits [15:8]).
  place(a, L_IOCTL);
  emit(a, LD_W_ABS, ARG_LO(1));
  emit(a, ALU_AND_K, 0xff00u);
  jcond(a, JEQ_K, (u32)('b' << 8), L_TRAP, L_ALLOW);

  // Only trap file-backed mmap with offset == 0 (Binder always maps at offset 0).
  // Anonymous mmap (fd == -1) and nonzero offsets run natively with zero overhead.
  place(a, L_MMAP);
  emit(a, LD_W_ABS, ARG_LO(4));  // fd
  jcond(a, JEQ_K, 0xffffffffu, L_ALLOW, -1);
  emit(a, LD_W_ABS, ARG_LO(5));  // offset low
  jcond(a, JEQ_K, 0, -1, L_ALLOW);
  // Check if called from inside box itself (IP >= 0x3000000000): allow!
  emit(a, LD_W_ABS, 12);  // ip high 32 bits
  jcond(a, JEQ_K, 0x30u, L_ALLOW, L_TRAP);

  // Only trap getsockopt(SOL_SOCKET, SO_PEERSEC) for libselinux getpeercon().
  place(a, L_GETSOCKOPT);
  emit(a, LD_W_ABS, ARG_LO(1));  // level
  jcond(a, JEQ_K, SOL_SOCKET, -1, L_ALLOW);
  emit(a, LD_W_ABS, ARG_LO(2));  // optname
  jcond(a, JEQ_K, SO_PEERSEC, L_TRAP, L_ALLOW);

  // Only trap privileged capability/securebits prctl ops that fail without CAP_SETPCAP.
  place(a, L_PRCTL);
  emit(a, LD_W_ABS, ARG_LO(0));
  jcond(a, JEQ_K, 8u, L_TRAP, -1);   // PR_SET_KEEPCAPS
  jcond(a, JEQ_K, 24u, L_TRAP, -1);  // PR_CAPBSET_DROP
  jcond(a, JEQ_K, 28u, L_TRAP, -1);  // PR_SET_SECUREBITS
  jcond(a, JEQ_K, 47u, L_TRAP, L_ALLOW);  // PR_CAP_AMBIENT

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
  u64 act[4] = {(u64)on_sigsys, SA_SIGINFO | SA_NODEFER, 0, 0};
#if HAVE_RESTORER
  act[1] |= SA_RESTORER;
  act[2] = (u64)sig_restorer;
#endif
  if (S4(NR_rt_sigaction, SIGSYS, act, NULL, 8) != 0) die("can't install the SIGSYS handler", NULL);
}

// ---- main --------------------------------------------------------------------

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
      in_box = 1;
    } else {
      die("unknown option", argv[i]);
    }
  }
  if (!g_root_len || i >= argc) {
    puts2("usage: olddog-box --root DIR /guest/program [args...]\n");
    S1(NR_exit_group, 2);
  }
  i64 n = S4(NR_readlinkat, AT_FDCWD, "/proc/self/exe", g_self, PATH_MAX - 1);
  if (n < 0) die("can't find myself", NULL);
  g_self[n] = 0;

  install_handler();
  if (g_fast) rootfd();
  if (!in_box) {
    install_filter();
    char cwd[PATH_MAX], g[PATH_MAX];
    if (S2(NR_getcwd, cwd, PATH_MAX) < 0 || !to_guest(cwd, g)) S1(NR_chdir, g_root);
  }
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
