// SPDX-License-Identifier: Apache-2.0
//
// End-to-end integration test running INSIDE olddog-box + olddog-init +
// olddog-binderd + olddog-display. Tests:
//   1. Init syscall emulation (setuid/setgid/chown/mknod/setxattr/selinux/root)
//   2. Android System Property Service (prop_area mmap + PROP_MSG_SETPROP2)
//   3. Multi-process User-Space Binder IPC:
//      - Context manager (handle 0)
//      - BINDER_TYPE_BINDER <-> BINDER_TYPE_HANDLE translation across 3 processes
//      - BINDER_TYPE_FD file descriptor passing over SCM_RIGHTS
//      - BC_FREE_BUFFER + BC_REQUEST_DEATH_NOTIFICATION -> BR_DEAD_BINDER
//   4. Display framebuffer header & Input bridge (/dev/socket/olddog_input -> /dev/input/event0)

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <unistd.h>

// Pull protocol constants & structs (avoiding sys.h syscall macro collisions).
#define OLDDOG_SYS_H
typedef uint64_t u64;
typedef int64_t i64;
typedef uint32_t u32;
typedef int32_t i32;
typedef uint16_t u16;
typedef uint8_t u8;

#include "binder_proto.h"
#include "display_proto.h"

// Minimal prop_area reader matching prop_area.h
#define PROP_AREA_MAGIC   0x504f5250u
#define PROP_AREA_SIZE    (128 * 1024)
#define PROP_VALUE_MAX    92
#define PROP_MSG_SETPROP2 0x00020001u

struct prop_area_hdr {
  u32 bytes_used;
  volatile u32 serial;
  u32 magic;
  u32 version;
  u32 reserved[28];
};
struct prop_bt {
  u32 namelen;
  volatile u32 prop;
  volatile u32 left;
  volatile u32 right;
  volatile u32 children;
  char name[0];
};
struct prop_info {
  volatile u32 serial;
  char value[PROP_VALUE_MAX];
  char name[0];
};

static int read_prop(struct prop_area_hdr* pa, const char* name, char* out, size_t out_sz) {
  if (pa->magic != PROP_AREA_MAGIC) return -1;
  u8* base = (u8*)pa + sizeof(*pa);
  struct prop_bt* cur = (struct prop_bt*)base;
  const char* p = name;
  while (*p) {
    const char* dot = strchr(p, '.');
    u32 sl = dot ? (u32)(dot - p) : (u32)strlen(p);
    u32 off = cur->children;
    struct prop_bt* found = NULL;
    while (off) {
      struct prop_bt* n = (struct prop_bt*)(base + off);
      int cmp = (sl < n->namelen) ? -1 : (sl > n->namelen ? 1 : memcmp(p, n->name, sl));
      if (cmp == 0) { found = n; break; }
      off = (cmp < 0) ? n->left : n->right;
    }
    if (!found) return -1;
    cur = found;
    p = dot ? dot + 1 : p + sl;
  }
  if (!cur->prop) return -1;
  struct prop_info* pi = (struct prop_info*)(base + cur->prop);
  strncpy(out, pi->value, out_sz - 1);
  out[out_sz - 1] = 0;
  return 0;
}

static int check_fail(const char* msg) {
  fprintf(stderr, "FAIL: %s (errno=%d: %s)\n", msg, errno, strerror(errno));
  return 1;
}

// ---- Test 1: Init syscall emulation ------------------------------------------

static int test_init_syscalls(void) {
  if (setuid(1000) != 0) return check_fail("setuid(1000)");
  if (setgid(1000) != 0) return check_fail("setgid(1000)");
  gid_t gs[2] = { 1000, 3003 };
  if (setgroups(2, gs) != 0) return check_fail("setgroups");
  if (sethostname("olddog", 6) != 0) return check_fail("sethostname");
  if (mount("tmpfs", "/tmp", "tmpfs", 0, NULL) != 0) return check_fail("mount");

  int fd = open("/data/local/tmp/init_test_file", O_CREAT | O_WRONLY | O_TRUNC, 0644);
  if (fd < 0) return check_fail("open /data/local/tmp/init_test_file");
  close(fd);
  if (chown("/data/local/tmp/init_test_file", 1000, 1000) != 0) return check_fail("chown");
  if (setxattr("/data/local/tmp/init_test_file", "security.selinux", "u:object_r:system_file:s0", 25, 0) != 0)
    return check_fail("setxattr selinux");
  if (mknod("/dev/olddog_test_chr", S_IFCHR | 0666, 0) != 0) return check_fail("mknod");

  // Virtual permissive /sys/fs/selinux must report enforce=0 (not host enforcing SELinux)
  int efd = open("/sys/fs/selinux/enforce", O_RDONLY);
  if (efd < 0) return check_fail("open /sys/fs/selinux/enforce");
  char enf[8] = {0};
  ssize_t en = read(efd, enf, sizeof(enf) - 1);
  close(efd);
  if (en < 1 || enf[0] != '0') return check_fail("/sys/fs/selinux/enforce should be 0");

  if (getuid() != 0 || geteuid() != 0) return check_fail("emulated getuid/geteuid == 0");

  char rlink[64] = {0};
  ssize_t rl = readlink("/proc/self/root", rlink, sizeof(rlink) - 1);
  if (rl != 1 || rlink[0] != '/') return check_fail("/proc/self/root");

  printf("ok   init_syscalls\n");
  return 0;
}

// ---- Test 2: System Property Service -----------------------------------------

static int test_properties(void) {
  int fd = open("/dev/__properties__/u:object_r:default_prop:s0", O_RDONLY);
  if (fd < 0) return check_fail("open prop_area");
  struct prop_area_hdr* pa = mmap(NULL, PROP_AREA_SIZE, PROT_READ, MAP_SHARED, fd, 0);
  close(fd);
  if (pa == MAP_FAILED) return check_fail("mmap prop_area");

  char val[PROP_VALUE_MAX];
  if (read_prop(pa, "ro.olddog.container", val, sizeof val) != 0 || strcmp(val, "1") != 0)
    return check_fail("read ro.olddog.container");
  if (read_prop(pa, "ro.build.version.release", val, sizeof val) != 0 || strcmp(val, "10") != 0)
    return check_fail("read ro.build.version.release");

  // Set a property via /dev/socket/property_service (PROP_MSG_SETPROP2)
  int sfd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (sfd < 0) return check_fail("socket property_service");
  struct sockaddr_un sa = {0};
  sa.sun_family = AF_UNIX;
  strcpy(sa.sun_path, "/dev/socket/property_service");
  if (connect(sfd, (struct sockaddr*)&sa, sizeof sa) != 0) return check_fail("connect property_service");

  const char* k = "persist.olddog.test";
  const char* v = "works42";
  u32 cmd = PROP_MSG_SETPROP2, kl = (u32)strlen(k), vl = (u32)strlen(v), status = 99;
  if (write(sfd, &cmd, 4) != 4 || write(sfd, &kl, 4) != 4 || write(sfd, k, kl) != (ssize_t)kl ||
      write(sfd, &vl, 4) != 4 || write(sfd, v, vl) != (ssize_t)vl)
    return check_fail("write PROP_MSG_SETPROP2");
  if (read(sfd, &status, 4) != 4 || status != 0) return check_fail("PROP_MSG_SETPROP2 status");
  close(sfd);

  if (read_prop(pa, "persist.olddog.test", val, sizeof val) != 0 || strcmp(val, "works42") != 0)
    return check_fail("read back persist.olddog.test");

  munmap(pa, PROP_AREA_SIZE);
  printf("ok   property_service\n");
  return 0;
}

// ---- Test 3: Multi-process User-Space Binder IPC -----------------------------

static int binder_open_and_map(void** map_out) {
  int fd = open("/dev/binder", O_RDWR | O_CLOEXEC);
  if (fd < 0) return -1;
  struct binder_version ver = {0};
  if (ioctl(fd, BINDER_VERSION, &ver) != 0 || ver.protocol_version != BINDER_CURRENT_PROTOCOL_VERSION) {
    close(fd); return -1;
  }
  u32 max_t = 4;
  if (ioctl(fd, BINDER_SET_MAX_THREADS, &max_t) != 0) { close(fd); return -1; }
  void* m = mmap(NULL, OD_BINDER_SHM_SIZE, PROT_READ, MAP_PRIVATE, fd, 0);
  if (m == MAP_FAILED) { close(fd); return -1; }
  *map_out = m;
  return fd;
}

static int binder_wr(int fd, const void* wbuf, size_t wlen, void* rbuf, size_t rlen, size_t* rgot) {
  struct binder_write_read bwr = {0};
  bwr.write_buffer = (u64)(uintptr_t)wbuf;
  bwr.write_size = wlen;
  bwr.read_buffer = (u64)(uintptr_t)rbuf;
  bwr.read_size = rlen;
  if (ioctl(fd, BINDER_WRITE_READ, &bwr) != 0) return -1;
  if (rgot) *rgot = (size_t)bwr.read_consumed;
  return 0;
}

enum { CODE_ADD_SERVICE = 1, CODE_GET_SERVICE = 2, CODE_PING_WITH_FD = 3 };

static int run_servicemanager(int ready_wr) {
  void* map = NULL;
  int fd = binder_open_and_map(&map);
  if (fd < 0) _exit(10);
  if (ioctl(fd, BINDER_SET_CONTEXT_MGR, 0) != 0) _exit(11);
  u32 enter = BC_ENTER_LOOPER;
  if (binder_wr(fd, &enter, sizeof enter, NULL, 0, NULL) != 0) _exit(12);
  char ok = '1';
  if (write(ready_wr, &ok, 1) != 1) _exit(13);
  close(ready_wr);

  u32 registered_handle = 0;
  u8 rbuf[4096];
  for (int iter = 0; iter < 2; ++iter) {
    size_t rgot = 0;
    if (binder_wr(fd, NULL, 0, rbuf, sizeof rbuf, &rgot) != 0) _exit(14);
    u32 cmd = 0;
    memcpy(&cmd, rbuf, 4);
    if (cmd != BR_TRANSACTION) _exit(15);
    struct binder_transaction_data tr;
    memcpy(&tr, rbuf + 4, sizeof tr);

    if (tr.code == CODE_ADD_SERVICE) {
      struct flat_binder_object* fp = (struct flat_binder_object*)(uintptr_t)tr.data.ptr.buffer;
      if (fp->hdr.type != BINDER_TYPE_HANDLE || fp->handle == 0) _exit(16);
      registered_handle = fp->handle;
      // Send empty OK reply
      struct { u32 cmd; struct binder_transaction_data tr; u32 free_cmd; u64 free_ptr; } __attribute__((packed)) w = {0};
      w.cmd = BC_REPLY;
      w.free_cmd = BC_FREE_BUFFER;
      w.free_ptr = tr.data.ptr.buffer;
      size_t rg2 = 0;
      if (binder_wr(fd, &w, sizeof w, rbuf, sizeof rbuf, &rg2) != 0) _exit(17);
    } else if (tr.code == CODE_GET_SERVICE) {
      // Reply with registered_handle as BINDER_TYPE_HANDLE
      struct flat_binder_object out_obj = {0};
      out_obj.hdr.type = BINDER_TYPE_HANDLE;
      out_obj.handle = registered_handle;
      u64 off = 0;
      struct { u32 cmd; struct binder_transaction_data tr; u32 free_cmd; u64 free_ptr; } __attribute__((packed)) w = {0};
      w.cmd = BC_REPLY;
      w.tr.data_size = sizeof out_obj;
      w.tr.offsets_size = sizeof off;
      w.tr.data.ptr.buffer = (u64)(uintptr_t)&out_obj;
      w.tr.data.ptr.offsets = (u64)(uintptr_t)&off;
      w.free_cmd = BC_FREE_BUFFER;
      w.free_ptr = tr.data.ptr.buffer;
      size_t rg2 = 0;
      if (binder_wr(fd, &w, sizeof w, rbuf, sizeof rbuf, &rg2) != 0) _exit(18);
    }
  }
  _exit(0);
}

static int run_echo_service(int ready_wr) {
  void* map = NULL;
  int fd = binder_open_and_map(&map);
  if (fd < 0) _exit(20);

  // Register our local binder object with servicemanager (handle 0)
  struct flat_binder_object my_obj = {0};
  my_obj.hdr.type = BINDER_TYPE_BINDER;
  my_obj.binder = 0x11223344ull;
  my_obj.cookie = 0x55667788ull;
  u64 off = 0;
  struct { u32 cmd; struct binder_transaction_data tr; } __attribute__((packed)) w = {0};
  w.cmd = BC_TRANSACTION;
  w.tr.target.handle = 0;
  w.tr.code = CODE_ADD_SERVICE;
  w.tr.data_size = sizeof my_obj;
  w.tr.offsets_size = sizeof off;
  w.tr.data.ptr.buffer = (u64)(uintptr_t)&my_obj;
  w.tr.data.ptr.offsets = (u64)(uintptr_t)&off;

  u8 rbuf[4096];
  size_t rgot = 0;
  if (binder_wr(fd, &w, sizeof w, rbuf, sizeof rbuf, &rgot) != 0) _exit(21);
  // Wait for BR_REPLY from servicemanager
  if (binder_wr(fd, NULL, 0, rbuf, sizeof rbuf, &rgot) != 0) _exit(22);

  char ok = '1';
  if (write(ready_wr, &ok, 1) != 1) _exit(23);
  close(ready_wr);

  // Wait for CODE_PING_WITH_FD from client
  if (binder_wr(fd, NULL, 0, rbuf, sizeof rbuf, &rgot) != 0) _exit(24);
  u32 cmd = 0;
  memcpy(&cmd, rbuf, 4);
  if (cmd != BR_TRANSACTION) _exit(25);
  struct binder_transaction_data tr;
  memcpy(&tr, rbuf + 4, sizeof tr);
  if (tr.code != CODE_PING_WITH_FD || tr.target.ptr != 0x11223344ull || tr.cookie != 0x55667788ull) _exit(26);

  struct flat_binder_object* fdo = (struct flat_binder_object*)(uintptr_t)tr.data.ptr.buffer;
  if (fdo->hdr.type != BINDER_TYPE_FD) _exit(27);
  char fd_text[64] = {0};
  lseek((int)fdo->handle, 0, SEEK_SET);
  ssize_t n = read((int)fdo->handle, fd_text, sizeof(fd_text) - 1);
  close((int)fdo->handle);
  if (n <= 0) _exit(28);

  char reply_str[128];
  snprintf(reply_str, sizeof reply_str, "pong:%s", fd_text);
  struct { u32 cmd; struct binder_transaction_data tr; u32 free_cmd; u64 free_ptr; } __attribute__((packed)) rw = {0};
  rw.cmd = BC_REPLY;
  rw.tr.data_size = strlen(reply_str) + 1;
  rw.tr.data.ptr.buffer = (u64)(uintptr_t)reply_str;
  rw.free_cmd = BC_FREE_BUFFER;
  rw.free_ptr = tr.data.ptr.buffer;
  if (binder_wr(fd, &rw, sizeof rw, rbuf, sizeof rbuf, &rgot) != 0) _exit(29);
  // Exit now so client receives BR_DEAD_BINDER!
  _exit(0);
}

static int test_binder_ipc(void) {
  int sm_pipe[2], svc_pipe[2];
  if (pipe(sm_pipe) != 0 || pipe(svc_pipe) != 0) return check_fail("pipe");

  pid_t sm_pid = fork();
  if (sm_pid == 0) { close(sm_pipe[0]); run_servicemanager(sm_pipe[1]); }
  close(sm_pipe[1]);
  char c = 0;
  if (read(sm_pipe[0], &c, 1) != 1) return check_fail("wait servicemanager");
  close(sm_pipe[0]);

  pid_t svc_pid = fork();
  if (svc_pid == 0) { close(svc_pipe[0]); run_echo_service(svc_pipe[1]); }
  close(svc_pipe[1]);
  if (read(svc_pipe[0], &c, 1) != 1) return check_fail("wait echo service");
  close(svc_pipe[0]);

  // Client process: lookup service from servicemanager (handle 0)
  void* map = NULL;
  int fd = binder_open_and_map(&map);
  if (fd < 0) return check_fail("client binder_open");

  struct { u32 cmd; struct binder_transaction_data tr; } __attribute__((packed)) w = {0};
  w.cmd = BC_TRANSACTION;
  w.tr.target.handle = 0;
  w.tr.code = CODE_GET_SERVICE;
  u8 rbuf[4096];
  size_t rgot = 0;
  if (binder_wr(fd, &w, sizeof w, rbuf, sizeof rbuf, &rgot) != 0) return check_fail("GET_SERVICE send");
  if (binder_wr(fd, NULL, 0, rbuf, sizeof rbuf, &rgot) != 0) return check_fail("GET_SERVICE reply");

  u32 cmd = 0;
  memcpy(&cmd, rbuf, 4);
  if (cmd != BR_REPLY) return check_fail("expected BR_REPLY from servicemanager");
  struct binder_transaction_data tr;
  memcpy(&tr, rbuf + 4, sizeof tr);
  struct flat_binder_object* fp = (struct flat_binder_object*)(uintptr_t)tr.data.ptr.buffer;
  if (fp->hdr.type != BINDER_TYPE_HANDLE || fp->handle == 0) return check_fail("invalid service handle");
  u32 svc_handle = fp->handle;

  // Request death notification on svc_handle
  struct { u32 cmd; struct binder_handle_cookie hc; u32 fcmd; u64 fptr; } __attribute__((packed)) dn = {0};
  dn.cmd = BC_REQUEST_DEATH_NOTIFICATION;
  dn.hc.handle = svc_handle;
  dn.hc.cookie = 0xdeadbeef1234ull;
  dn.fcmd = BC_FREE_BUFFER;
  dn.fptr = tr.data.ptr.buffer;
  if (binder_wr(fd, &dn, sizeof dn, NULL, 0, NULL) != 0) return check_fail("request death notification");

  // Create a real file descriptor to pass via BINDER_TYPE_FD
  int pfd = open("/data/local/tmp/binder_fd_payload", O_CREAT | O_RDWR | O_TRUNC, 0644);
  if (pfd < 0) return check_fail("open fd payload");
  if (write(pfd, "secret-fd-data", 14) != 14) return check_fail("write fd payload");

  struct flat_binder_object fdo = {0};
  fdo.hdr.type = BINDER_TYPE_FD;
  fdo.handle = (u32)pfd;
  u64 off = 0;
  memset(&w, 0, sizeof w);
  w.cmd = BC_TRANSACTION;
  w.tr.target.handle = svc_handle;
  w.tr.code = CODE_PING_WITH_FD;
  w.tr.data_size = sizeof fdo;
  w.tr.offsets_size = sizeof off;
  w.tr.data.ptr.buffer = (u64)(uintptr_t)&fdo;
  w.tr.data.ptr.offsets = (u64)(uintptr_t)&off;

  if (binder_wr(fd, &w, sizeof w, rbuf, sizeof rbuf, &rgot) != 0) return check_fail("PING_WITH_FD send");
  close(pfd);
  if (binder_wr(fd, NULL, 0, rbuf, sizeof rbuf, &rgot) != 0) return check_fail("PING_WITH_FD reply");
  memcpy(&cmd, rbuf, 4);
  if (cmd != BR_REPLY) return check_fail("expected BR_REPLY from echo service");
  memcpy(&tr, rbuf + 4, sizeof tr);
  const char* reply = (const char*)(uintptr_t)tr.data.ptr.buffer;
  if (strcmp(reply, "pong:secret-fd-data") != 0) {
    fprintf(stderr, "FAIL: unexpected binder reply: '%s'\n", reply);
    return 1;
  }

  // Wait for echo service to exit -> must receive BR_DEAD_BINDER with our cookie!
  int st_svc = 0, st_sm = 0;
  waitpid(svc_pid, &st_svc, 0);
  waitpid(sm_pid, &st_sm, 0);
  if (!WIFEXITED(st_svc) || WEXITSTATUS(st_svc) != 0) return check_fail("echo service exit");
  if (!WIFEXITED(st_sm) || WEXITSTATUS(st_sm) != 0) return check_fail("servicemanager exit");

  u64 dead_cookie = 0;
  int got_dead = 0;
  // BR_DEAD_BINDER may already have been coalesced into rbuf right after BR_REPLY.
  size_t off_after_reply = 4 + sizeof tr;
  if (rgot >= off_after_reply + 12) {
    memcpy(&cmd, rbuf + off_after_reply, 4);
    if (cmd == BR_DEAD_BINDER) {
      memcpy(&dead_cookie, rbuf + off_after_reply + 4, 8);
      got_dead = 1;
    }
  }
  if (!got_dead) {
    if (binder_wr(fd, NULL, 0, rbuf, sizeof rbuf, &rgot) != 0) return check_fail("wait BR_DEAD_BINDER");
    memcpy(&cmd, rbuf, 4);
    memcpy(&dead_cookie, rbuf + 4, 8);
  }
  if (cmd != BR_DEAD_BINDER || dead_cookie != 0xdeadbeef1234ull) return check_fail("BR_DEAD_BINDER mismatch");

  munmap(map, OD_BINDER_SHM_SIZE);
  close(fd);
  printf("ok   binder_ipc (ctx_mgr + handle_xlat + fd_passing + death_notify)\n");
  return 0;
}

// ---- Test 4: Display framebuffer & Input bridge ------------------------------

static int test_display_and_input(void) {
  // Wait briefly for olddog-display to initialize framebuffer
  int fb_fd = -1;
  for (int i = 0; i < 40; ++i) {
    fb_fd = open("/dev/socket/olddog_fb.raw", O_RDONLY);
    if (fb_fd >= 0) break;
    usleep(25000);
  }
  if (fb_fd < 0) return check_fail("open olddog_fb.raw");
  struct od_fb_header hdr = {0};
  if (read(fb_fd, &hdr, sizeof hdr) != (ssize_t)sizeof hdr) return check_fail("read fb header");
  close(fb_fd);
  if (hdr.magic != OD_FB_MAGIC || hdr.width == 0 || hdr.height == 0 || hdr.frame_seq == 0)
    return check_fail("invalid fb header");

  // Send a touch event over /dev/socket/olddog_input and verify /dev/input/event0
  int sfd = socket(AF_UNIX, SOCK_STREAM, 0);
  if (sfd < 0) return check_fail("socket olddog_input");
  struct sockaddr_un sa = {0};
  sa.sun_family = AF_UNIX;
  strcpy(sa.sun_path, "/dev/socket/olddog_input");
  if (connect(sfd, (struct sockaddr*)&sa, sizeof sa) != 0) return check_fail("connect olddog_input");

  struct od_input_event ev = { 123456789000ull, OD_EV_ABS, OD_ABS_MT_POSITION_X, 321 };
  if (write(sfd, &ev, sizeof ev) != (ssize_t)sizeof ev) return check_fail("write input event");
  close(sfd);

  // Give display daemon a moment to flush to /dev/input/event0
  usleep(50000);
  int ev_fd = open("/dev/input/event0", O_RDONLY);
  if (ev_fd < 0) return check_fail("open /dev/input/event0");
  struct linux_input_event lev = {0};
  ssize_t n = read(ev_fd, &lev, sizeof lev);
  close(ev_fd);
  if (n != (ssize_t)sizeof lev || lev.type != OD_EV_ABS || lev.code != OD_ABS_MT_POSITION_X || lev.value != 321)
    return check_fail("verify /dev/input/event0");

  printf("ok   display_and_input (fb=%ux%u seq=%lu evdev=ok)\n", hdr.width, hdr.height, (unsigned long)hdr.frame_seq);
  return 0;
}

int main(void) {
  int fails = 0;
  fails += test_init_syscalls();
  fails += test_properties();
  fails += test_binder_ipc();
  fails += test_display_and_input();
  if (fails == 0) printf("ALL CONTAINER TESTS PASSED\n");
  return fails ? 1 : 0;
}
