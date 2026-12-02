// SPDX-License-Identifier: Apache-2.0
//
// olddog-init: Container boot supervisor and Android System Property Service.
//
// Prepares the rootfs environment expected by Android's init and services:
//   * Creates required runtime directories (/dev/socket, /dev/__properties__,
//     /dev/input, /dev/graphics, /data/*, /tmp, /cache) and /dev/kmsg.
//   * Populates AOSP bionic-compatible /dev/__properties__ prop_area trie
//     from /default.prop, /system/etc/prop.default, /system/build.prop, and
//     OldDog container overlay properties.
//   * Serves /dev/socket/property_service (PROP_MSG_SETPROP & PROP_MSG_SETPROP2).
//   * Launches olddog-binderd for /dev/binder, /dev/hwbinder, /dev/vndbinder
//     and waits until all three sockets are ready.
//   * Optionally launches olddog-display for framebuffer & input bridging.
//   * Launches Android's /init (or a specified --exec command) inside olddog-box
//     and supervises child processes.

#include "sys.h"
#include "prop_area.h"

void* memcpy(void* d, const void* s, u64 n) { return mcpy(d, s, n); }
void* memset(void* d, int c, u64 n) { return mset(d, c, n); }

#define PATH_MAX 4096

static char g_root[PATH_MAX];
static u64 g_root_len;
static struct prop_area_hdr* g_prop_area = NULL;
static volatile int g_stop = 0;

static void join_root(char* out, const char* rel) {
  mcpy(out, g_root, g_root_len);
  u64 rl = slen(rel);
  mcpy(out + g_root_len, rel, rl + 1);
}

static void ensure_dir(const char* rel) {
  char p[PATH_MAX];
  join_root(p, rel);
  S3(NR_mkdirat, AT_FDCWD, p, 0755);
}

static void log_msg(const char* a, const char* b) {
  puts2("[olddog-init] ");
  puts2(a);
  if (b) { puts2(": "); puts2(b); }
  puts2("\n");
}

// ---- property file loader ----------------------------------------------------

static void load_prop_file(const char* rel) {
  char p[PATH_MAX];
  join_root(p, rel);
  i64 fd = S3(NR_openat, AT_FDCWD, p, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return;

  static char fbuf[131072];
  i64 n = S3(NR_read, fd, fbuf, sizeof(fbuf) - 1);
  S1(NR_close, fd);
  if (n <= 0) return;
  fbuf[n] = 0;

  char* cur = fbuf;
  while (*cur) {
    char* line = cur;
    while (*cur && *cur != '\n' && *cur != '\r') ++cur;
    if (*cur) *cur++ = 0;
    while (*cur == '\n' || *cur == '\r') ++cur;

    while (*line == ' ' || *line == '\t') ++line;
    if (!*line || *line == '#') continue;
    char* eq = line;
    while (*eq && *eq != '=') ++eq;
    if (*eq != '=') continue;
    *eq = 0;
    char* key = line;
    char* val = eq + 1;
    // Trim trailing spaces on key
    u64 kl = slen(key);
    while (kl > 0 && (key[kl - 1] == ' ' || key[kl - 1] == '\t')) key[--kl] = 0;
    if (kl > 0 && kl < PROP_NAME_MAX) {
      prop_area_set(g_prop_area, key, val);
    }
  }
}

static int init_properties(void) {
  ensure_dir("/dev");
  ensure_dir("/dev/__properties__");
  ensure_dir("/dev/socket");

  char ppath[PATH_MAX];
  join_root(ppath, "/dev/__properties__/u:object_r:default_prop:s0");
  i64 fd = S4(NR_openat, AT_FDCWD, ppath, O_CREAT | O_RDWR | O_TRUNC | O_CLOEXEC, 0644);
  if (fd < 0) {
    log_msg("failed to create prop_area", ppath);
    return (int)fd;
  }
  if (S2(NR_ftruncate, fd, PROP_AREA_SIZE) < 0) {
    S1(NR_close, fd);
    return -EIO;
  }
  i64 base = xmmap(0, PROP_AREA_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  S1(NR_close, fd);
  if (base < 0) return (int)base;

  g_prop_area = (struct prop_area_hdr*)base;
  prop_area_init(g_prop_area);

  // Also create properties_serial file expected by bionic Android 7+.
  char spath[PATH_MAX];
  join_root(spath, "/dev/__properties__/properties_serial");
  i64 sfd = S4(NR_openat, AT_FDCWD, spath, O_CREAT | O_RDWR | O_TRUNC | O_CLOEXEC, 0644);
  if (sfd >= 0) {
    S2(NR_ftruncate, sfd, PROP_AREA_SIZE);
    i64 sbase = xmmap(0, PROP_AREA_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, sfd, 0);
    S1(NR_close, sfd);
    if (sbase > 0) {
      prop_area_init((struct prop_area_hdr*)sbase);
      S2(NR_munmap, sbase, PROP_AREA_SIZE);
    }
  }

  // Load standard Android property files in boot order.
  load_prop_file("/default.prop");
  load_prop_file("/system/etc/prop.default");
  load_prop_file("/system/build.prop");
  load_prop_file("/vendor/build.prop");

  // OldDog container overlay properties.
  prop_area_set(g_prop_area, "ro.olddog.container", "1");
  prop_area_set(g_prop_area, "ro.boot.selinux", "permissive");
  prop_area_set(g_prop_area, "ro.hardware.gralloc", "olddog");
  prop_area_set(g_prop_area, "ro.hardware.hwcomposer", "olddog");
  prop_area_set(g_prop_area, "ro.dalvik.vm.native.bridge", "libnb_olddog.so");
  prop_area_set(g_prop_area, "ro.enable.native.bridge.exec", "1");
  prop_area_set(g_prop_area, "ro.sf.lcd_density", "320");
  prop_area_set(g_prop_area, "sys.boot_completed", "0");
  return 0;
}

// ---- /dev/socket/property_service handler ------------------------------------

static void handle_prop_client(i32 cfd) {
  u32 cmd = 0;
  if (read_all(cfd, &cmd, 4) != 4) { S1(NR_close, cfd); return; }

  char name[PROP_NAME_MAX];
  char val[PROP_VALUE_MAX];
  mset(name, 0, sizeof name);
  mset(val, 0, sizeof val);

  if (cmd == PROP_MSG_SETPROP) {
    // Legacy protocol: 32-byte name + 92-byte value
    if (read_all(cfd, name, 32) == 32 && read_all(cfd, val, 92) == 92) {
      name[31] = 0;
      val[91] = 0;
      prop_area_set(g_prop_area, name, val);
    }
  } else if (cmd == PROP_MSG_SETPROP2) {
    // Android 8+ protocol: u32 name_len + name + u32 val_len + val -> u32 result
    u32 nlen = 0, vlen = 0;
    u32 status = 0;
    if (read_all(cfd, &nlen, 4) == 4 && nlen > 0 && nlen < PROP_NAME_MAX &&
        read_all(cfd, name, nlen) == (i64)nlen &&
        read_all(cfd, &vlen, 4) == 4 && vlen < PROP_VALUE_MAX &&
        (vlen == 0 || read_all(cfd, val, vlen) == (i64)vlen)) {
      name[nlen] = 0;
      val[vlen] = 0;
      if (prop_area_set(g_prop_area, name, val) < 0) status = 0x0804u;
    } else {
      status = 0x0804u;
    }
    write_all(cfd, &status, 4);
  }
  S1(NR_close, cfd);
}

// ---- process launching helpers -----------------------------------------------

static i64 spawn_binderd(const char* binderd_bin, const char* rel_sock) {
  char spath[PATH_MAX];
  join_root(spath, rel_sock);
  i32 pipefd[2];
  if (S2(NR_pipe2, pipefd, 0) < 0) return -1;

  i64 pid = sys_fork();
  if (pid == 0) {
    S1(NR_close, pipefd[0]);
    char fdstr[16];
    int k = 0, v = pipefd[1];
    char rev[16];
    do { rev[k++] = (char)('0' + v % 10); v /= 10; } while (v);
    for (int i = 0; i < k; ++i) fdstr[i] = rev[k - 1 - i];
    fdstr[k] = 0;
    char* argv[] = { (char*)binderd_bin, "--socket", spath, "--ready-fd", fdstr, NULL };
    char* envp[] = { NULL };
    S3(NR_execve, binderd_bin, argv, envp);
    S1(NR_exit_group, 127);
  }
  S1(NR_close, pipefd[1]);
  if (pid > 0) {
    char ok = 0;
    S3(NR_read, pipefd[0], &ok, 1);  // block until binderd is listening
  }
  S1(NR_close, pipefd[0]);
  return pid;
}

static i64 spawn_display(const char* display_bin, const char* w, const char* h, const char* dpi) {
  i64 pid = sys_fork();
  if (pid == 0) {
    char* argv[12];
    int k = 0;
    argv[k++] = (char*)display_bin;
    argv[k++] = "--root";
    argv[k++] = g_root;
    if (w) { argv[k++] = "--width"; argv[k++] = (char*)w; }
    if (h) { argv[k++] = "--height"; argv[k++] = (char*)h; }
    if (dpi) { argv[k++] = "--dpi"; argv[k++] = (char*)dpi; }
    argv[k] = NULL;
    char* envp[] = { NULL };
    S3(NR_execve, display_bin, argv, envp);
    S1(NR_exit_group, 127);
  }
  return pid;
}

static i64 spawn_in_box(const char* box_bin, char** guest_argv, char** envp) {
  i64 pid = sys_fork();
  if (pid == 0) {
    char* argv[128];
    int k = 0;
    argv[k++] = (char*)box_bin;
    argv[k++] = "--root";
    argv[k++] = g_root;
    for (int i = 0; guest_argv[i] && k < 126; ++i) argv[k++] = guest_argv[i];
    argv[k] = NULL;
    S3(NR_execve, box_bin, argv, envp);
    S1(NR_exit_group, 127);
  }
  return pid;
}

static void prepare_rootfs(void) {
  ensure_dir("/dev");
  ensure_dir("/dev/socket");
  ensure_dir("/dev/__properties__");
  ensure_dir("/dev/input");
  ensure_dir("/dev/graphics");
  ensure_dir("/data");
  ensure_dir("/data/local");
  ensure_dir("/data/local/tmp");
  ensure_dir("/data/system");
  ensure_dir("/data/misc");
  ensure_dir("/data/app");
  ensure_dir("/data/data");
  ensure_dir("/data/dalvik-cache");
  ensure_dir("/cache");
  ensure_dir("/mnt");
  ensure_dir("/tmp");

  // Create /dev/kmsg placeholder inside rootfs so init can write kernel logs.
  char kmsg[PATH_MAX];
  join_root(kmsg, "/dev/kmsg");
  i64 fd = S4(NR_openat, AT_FDCWD, kmsg, O_CREAT | O_WRONLY | O_CLOEXEC, 0666);
  if (fd >= 0) S1(NR_close, fd);
}

static int guest_exists(const char* rel) {
  char p[PATH_MAX];
  u8 st[256];
  join_root(p, rel);
  return S4(NR_newfstatat, AT_FDCWD, p, st, AT_SYMLINK_NOFOLLOW) == 0;
}

__attribute__((used, noreturn)) void init_main(u64* sp) {
  int argc = (int)sp[0];
  char** argv = (char**)(sp + 1);
  char** envp = argv + argc + 1;

  const char* box_bin = NULL;
  const char* binderd_bin = NULL;
  const char* display_bin = NULL;
  const char* disp_w = NULL;
  const char* disp_h = NULL;
  const char* disp_dpi = NULL;
  char** exec_argv = NULL;

  for (int i = 1; i < argc; ++i) {
    if (seq(argv[i], "--root") && i + 1 < argc) {
      const char* r = argv[++i];
      g_root_len = slen(r);
      while (g_root_len > 1 && r[g_root_len - 1] == '/') --g_root_len;
      mcpy(g_root, r, g_root_len);
      g_root[g_root_len] = 0;
    } else if (seq(argv[i], "--box") && i + 1 < argc) {
      box_bin = argv[++i];
    } else if (seq(argv[i], "--binderd") && i + 1 < argc) {
      binderd_bin = argv[++i];
    } else if (seq(argv[i], "--display") && i + 1 < argc) {
      display_bin = argv[++i];
    } else if (seq(argv[i], "--width") && i + 1 < argc) {
      disp_w = argv[++i];
    } else if (seq(argv[i], "--height") && i + 1 < argc) {
      disp_h = argv[++i];
    } else if (seq(argv[i], "--dpi") && i + 1 < argc) {
      disp_dpi = argv[++i];
    } else if (seq(argv[i], "--exec") && i + 1 < argc) {
      exec_argv = &argv[i + 1];
      break;
    }
  }

  if (!g_root_len) {
    puts2("usage: olddog-init --root DIR [--box BIN] [--binderd BIN] [--display BIN] [--width W] [--height H] [--dpi D] [--exec CMD...]\n");
    S1(NR_exit_group, 2);
  }

  log_msg("preparing container rootfs", g_root);
  prepare_rootfs();

  if (init_properties() < 0) {
    log_msg("property area init failed", NULL);
    S1(NR_exit_group, 1);
  }
  if (disp_dpi) prop_area_set(g_prop_area, "ro.sf.lcd_density", disp_dpi);
  log_msg("property area ready", "/dev/__properties__/u:object_r:default_prop:s0");

  char prop_sock[PATH_MAX];
  join_root(prop_sock, "/dev/socket/property_service");
  i64 prop_lfd = unix_listen(prop_sock, SOCK_STREAM);
  if (prop_lfd < 0) {
    log_msg("failed to listen on property_service", prop_sock);
    S1(NR_exit_group, 1);
  }
  log_msg("property service listening", "/dev/socket/property_service");

  struct { i64 pid; const char* name; } children[32];
  int nchildren = 0;

  if (binderd_bin) {
    i64 p1 = spawn_binderd(binderd_bin, "/dev/socket/olddog_binder");
    i64 p2 = spawn_binderd(binderd_bin, "/dev/socket/olddog_hwbinder");
    i64 p3 = spawn_binderd(binderd_bin, "/dev/socket/olddog_vndbinder");
    if (p1 > 0) { children[nchildren].pid = p1; children[nchildren++].name = "binderd(binder)"; }
    if (p2 > 0) { children[nchildren].pid = p2; children[nchildren++].name = "binderd(hwbinder)"; }
    if (p3 > 0) { children[nchildren].pid = p3; children[nchildren++].name = "binderd(vndbinder)"; }
    log_msg("binder daemons ready", "binder, hwbinder, vndbinder");
  }

  if (display_bin) {
    i64 dp = spawn_display(display_bin, disp_w, disp_h, disp_dpi);
    if (dp > 0) { children[nchildren].pid = dp; children[nchildren++].name = "olddog-display"; }
    log_msg("display/input bridge started", NULL);
  }

  // Standard Android guest environment.
  char* guest_env[] = {
      "PATH=/system/bin:/system/xbin:/vendor/bin",
      "ANDROID_ROOT=/system",
      "ANDROID_DATA=/data",
      "ANDROID_RUNTIME_ROOT=/apex/com.android.runtime",
      "ANDROID_TZDATA_ROOT=/apex/com.android.tzdata",
      "ANDROID_BOOTLOGO=1",
      "LD_LIBRARY_PATH=/system/lib64:/vendor/lib64:/apex/com.android.runtime/lib64",
      NULL,
  };
  (void)envp;

  i64 main_pid = -1;
  if (box_bin && exec_argv) {
    log_msg("launching guest command", exec_argv[0]);
    main_pid = spawn_in_box(box_bin, exec_argv, guest_env);
  } else if (box_bin) {
    const char* core_services[] = {
        "/system/bin/logd",
        "/system/bin/servicemanager",
        "/system/bin/hwservicemanager",
        "/system/bin/vndservicemanager",
        "/system/bin/surfaceflinger",
        NULL,
    };
    for (int i = 0; core_services[i]; ++i) {
      if (guest_exists(core_services[i])) {
        char* s_argv[] = { (char*)core_services[i], NULL };
        i64 spid = spawn_in_box(box_bin, s_argv, guest_env);
        if (spid > 0 && nchildren < 32) {
          children[nchildren].pid = spid;
          children[nchildren++].name = core_services[i];
        }
        log_msg("started", core_services[i]);
      }
    }
    // Check /system/bin/init directly first (on system-as-root GSIs, /init is a symlink to /system/bin/init).
    const char* init_path = NULL;
    if (guest_exists("/system/bin/init")) init_path = "/system/bin/init";
    else if (guest_exists("/init")) init_path = "/init";

    if (init_path) {
      char* init_argv[] = { (char*)init_path, "second_stage", NULL };
      log_msg("starting Android init", init_path);
      i64 ipid = spawn_in_box(box_bin, init_argv, guest_env);
      if (ipid > 0 && nchildren < 32) {
        children[nchildren].pid = ipid;
        children[nchildren++].name = init_path;
      }
    } else {
      log_msg("no /system/bin/init or /init in rootfs; running core services", NULL);
    }
  }

  prop_area_set(g_prop_area, "sys.boot_completed", "1");

  int exit_code = 0;
  struct timespec timeout = { 0, 50000000 };  // 50ms poll tick for child reaping
  while (!g_stop) {
    struct pollfd pfd = { (i32)prop_lfd, POLLIN, 0 };
    i64 pr = S5(NR_ppoll, &pfd, 1, &timeout, 0, 8);
    if (pr > 0 && (pfd.revents & POLLIN)) {
      i64 cfd = S4(NR_accept4, prop_lfd, 0, 0, SOCK_CLOEXEC);
      if (cfd >= 0) handle_prop_client((i32)cfd);
    }
    int status = 0;
    i64 w;
    while ((w = S4(NR_wait4, -1, &status, WNOHANG, 0)) > 0) {
      if (w == main_pid) {
        exit_code = (status >> 8) & 0xff;
        g_stop = 1;
        break;
      }
      for (int i = 0; i < nchildren; ++i) {
        if (children[i].pid == w) {
          puts2("[olddog-init] exited: ");
          puts2(children[i].name);
          puts2(" (code=");
          putnum((status >> 8) & 0xff);
          puts2(" sig=");
          putnum(status & 0x7f);
          puts2(")\n");
          children[i].pid = -1;
          break;
        }
      }
    }
  }

  for (int i = 0; i < nchildren; ++i) {
    if (children[i].pid > 0) S2(NR_kill, children[i].pid, SIGTERM);
  }
  S1(NR_close, prop_lfd);
  S1(NR_exit_group, exit_code);
  __builtin_unreachable();
}

__asm__(
#if defined(__x86_64__)
    ".text\n.global _start\n_start:\n  mov %rsp, %rdi\n  and $-16, %rsp\n  call init_main\n"
#else
    ".text\n.global _start\n_start:\n  mov x0, sp\n  bl init_main\n"
#endif
);
