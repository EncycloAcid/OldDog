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
    S5(NR_prctl, 1, SIGKILL, 0, 0, 0);  // PR_SET_PDEATHSIG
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
    S5(NR_prctl, 1, SIGKILL, 0, 0, 0);  // PR_SET_PDEATHSIG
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
    S5(NR_prctl, 1, SIGKILL, 0, 0, 0);  // PR_SET_PDEATHSIG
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

static void write_guest_file(const char* rel, const void* data, u64 len) {
  char p[PATH_MAX];
  join_root(p, rel);
  i64 fd = S4(NR_openat, AT_FDCWD, p, O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0644);
  if (fd >= 0) {
    if (len > 0) S3(NR_write, fd, data, len);
    S1(NR_close, fd);
  }
}

static int guest_exists(const char* rel) {
  char p[PATH_MAX];
  u8 st[256];
  join_root(p, rel);
  return S4(NR_newfstatat, AT_FDCWD, p, st, AT_SYMLINK_NOFOLLOW) == 0;
}

static void clean_dir(const char* rel) {
  char dp[PATH_MAX];
  join_root(dp, rel);
  i64 dfd = S3(NR_openat, AT_FDCWD, dp, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (dfd < 0) return;
  u8 buf[4096];
  for (;;) {
    i64 n = S3(NR_getdents64, dfd, buf, sizeof buf);
    if (n <= 0) break;
    i64 off = 0;
    while (off < n) {
      u16 reclen = *(u16*)(buf + off + 16);
      const char* name = (const char*)(buf + off + 19);
      if (name[0] != '.' || (name[1] != 0 && !(name[1] == '.' && name[2] == 0))) {
        S3(NR_unlinkat, dfd, name, 0);
      }
      if (reclen == 0) break;
      off += reclen;
    }
  }
  S1(NR_close, dfd);
}

// Auto-detects the highest <NN>.0.cil mapping version under /system/etc/selinux/mapping.
static void detect_sepolicy_vers(char* out) {
  int best = 29;
  char dp[PATH_MAX];
  join_root(dp, "/system/etc/selinux/mapping");
  i64 dfd = S3(NR_openat, AT_FDCWD, dp, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (dfd >= 0) {
    u8 buf[4096];
    for (;;) {
      i64 n = S3(NR_getdents64, dfd, buf, sizeof buf);
      if (n <= 0) break;
      i64 off = 0;
      while (off < n) {
        u16 reclen = *(u16*)(buf + off + 16);
        const char* name = (const char*)(buf + off + 19);
        if (name[0] >= '1' && name[0] <= '9') {
          int v = 0;
          const char* s = name;
          while (*s >= '0' && *s <= '9') { v = v * 10 + (*s - '0'); ++s; }
          if (seq(s, ".0.cil") && v > best && v < 99) best = v;
        }
        if (reclen == 0) break;
        off += reclen;
      }
    }
    S1(NR_close, dfd);
  }
  out[0] = (char)('0' + (best / 10));
  out[1] = (char)('0' + (best % 10));
  out[2] = '.';
  out[3] = '0';
  out[4] = '\n';
  out[5] = 0;
}

static void prepare_rootfs(const char* disp_dpi, int use_android_init) {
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
  ensure_dir("/data/dalvik-cache/arm64");
  ensure_dir("/data/dalvik-cache/x86_64");
  ensure_dir("/cache");
  ensure_dir("/mnt");
  ensure_dir("/tmp");
  ensure_dir("/proc");
  ensure_dir("/proc/self");
  ensure_dir("/proc/self/attr");
  ensure_dir("/proc/sys");
  ensure_dir("/proc/sys/vm");
  ensure_dir("/proc/sys/kernel");
  ensure_dir("/proc/sys/net");
  ensure_dir("/proc/sys/net/ipv4");
  ensure_dir("/sys");
  ensure_dir("/sys/fs");
  ensure_dir("/sys/fs/selinux");
  ensure_dir("/sys/fs/selinux/empty_dir");
  ensure_dir("/sys/fs/selinux/perms_dir");
  ensure_dir("/vendor");
  ensure_dir("/vendor/etc");
  ensure_dir("/vendor/etc/selinux");

  // Virtual permissive SELinux filesystem inside rootfs.
  write_guest_file("/sys/fs/selinux/enforce", "0\n", 2);
  write_guest_file("/sys/fs/selinux/deny_unknown", "0\n", 2);
  write_guest_file("/sys/fs/selinux/policyvers", "30\n", 3);
  write_guest_file("/sys/fs/selinux/one", "1\n", 2);
  write_guest_file("/sys/fs/selinux/context", "", 0);
  {
    static const char* const kPerms[] = {
        "set", "add", "find", "list", "call", "transfer", "impersonate",
        "set_context_mgr", "read", "write", "open", "getattr", "setattr",
        "execute", "search", "create", "unlink", "connectto", "sendto",
        "recvfrom", "setcurrent", "dyntransition", NULL,
    };
    for (int i = 0; kPerms[i]; ++i) {
      char rel[128] = "/sys/fs/selinux/perms_dir/";
      u64 rl = slen(rel);
      u64 pl = slen(kPerms[i]);
      mcpy(rel + rl, kPerms[i], pl + 1);
      char num[8];
      int v = i + 1, k = 0;
      if (v >= 10) num[k++] = (char)('0' + (v / 10));
      num[k++] = (char)('0' + (v % 10));
      num[k++] = '\n';
      write_guest_file(rel, num, (u64)k);
    }
  }

  // SELinux /proc/self/attr/* files (box.c redirects all /proc/*/attr/* here).
  const char* selinux_ctx = "u:r:init:s0";
  write_guest_file("/proc/self/attr/current", selinux_ctx, slen(selinux_ctx) + 1);
  write_guest_file("/proc/self/attr/exec", "", 0);
  write_guest_file("/proc/self/attr/fscreate", "", 0);
  write_guest_file("/proc/self/attr/sockcreate", "", 0);
  write_guest_file("/proc/self/attr/keycreate", "", 0);

  // Virtual sysctl knobs required by Android init (SetMmapRndBits, SetKptrRestrict, early-init).
  write_guest_file("/proc/sys/vm/mmap_rnd_bits", "32\n", 3);
  write_guest_file("/proc/sys/vm/mmap_rnd_compat_bits", "16\n", 3);
  const char* ksysctls[] = {
      "/proc/sys/kernel/kptr_restrict",
      "/proc/sys/kernel/dmesg_restrict",
      "/proc/sys/kernel/sysrq",
      "/proc/sys/kernel/perf_event_paranoid",
      "/proc/sys/kernel/sched_child_runs_first",
      "/proc/sys/kernel/panic_on_oops",
      "/proc/sys/kernel/hung_task_timeout_secs",
      "/proc/sys/kernel/core_pattern",
      NULL,
  };
  for (int i = 0; ksysctls[i]; ++i) write_guest_file(ksysctls[i], "0\n", 2);

  // Signal ueventd coldboot completion so init never stalls for 60s.
  write_guest_file("/dev/.coldboot_done", "", 0);
  // Create binder device placeholders so access("/dev/hwbinder", F_OK) succeeds in libhidlbase.
  write_guest_file("/dev/binder", "", 0);
  write_guest_file("/dev/hwbinder", "", 0);
  write_guest_file("/dev/vndbinder", "", 0);

  // Provide GSI vendor SELinux version & default.prop overlay if missing.
  if (!guest_exists("/vendor/etc/selinux/plat_sepolicy_vers.txt")) {
    char vers[8];
    detect_sepolicy_vers(vers);
    write_guest_file("/vendor/etc/selinux/plat_sepolicy_vers.txt", vers, slen(vers));
  }
  // Ensure a clean 64-bit init.zygote64.rc exists so 64-bit-only phones never crash-loop on zygote_secondary.
  if (!guest_exists("/init.zygote64.rc") && !guest_exists("/system/etc/init/hw/init.zygote64.rc")) {
    static const char kZygote64Rc[] =
        "service zygote /system/bin/app_process64 -Xzygote /system/bin --zygote --start-system-server --socket-name=zygote\n"
        "    class main\n"
        "    priority -20\n"
        "    user root\n"
        "    group root readproc reserved_disk\n"
        "    socket zygote stream 660 root system\n"
        "    socket usap_pool_primary stream 660 root system\n"
        "    writepid /dev/cpuset/foreground/tasks\n";
    if (guest_exists("/system/etc/init/hw/init.zygote64_32.rc")) {
      write_guest_file("/system/etc/init/hw/init.zygote64.rc", kZygote64Rc, sizeof(kZygote64Rc) - 1);
    } else {
      write_guest_file("/init.zygote64.rc", kZygote64Rc, sizeof(kZygote64Rc) - 1);
    }
  }
  char vprop[512];
  u64 vp = 0;
  const char* lines[] = {
      "ro.zygote=zygote64\n",
      "ro.hardware=olddog\n",
      "ro.hardware.egl=olddog\n",
      "ro.hardware.gralloc=olddog\n",
      "ro.hardware.hwcomposer=olddog\n",
      "ro.crypto.state=unsupported\n",
      "ro.olddog.container=1\n",
      "sys.use_memfd=true\n",
      "ro.sf.lcd_density=", disp_dpi ? disp_dpi : "320", "\n",
      NULL,
  };
  for (int i = 0; lines[i]; ++i) {
    u64 l = slen(lines[i]);
    if (vp + l < sizeof vprop) { mcpy(vprop + vp, lines[i], l); vp += l; }
  }
  write_guest_file("/vendor/default.prop", vprop, vp);

  if (use_android_init) {
    // Clear previous boot's property areas so real Android init creates all SELinux property tries cleanly.
    clean_dir("/dev/__properties__");
    char ps[PATH_MAX];
    join_root(ps, "/dev/socket/property_service");
    S3(NR_unlinkat, AT_FDCWD, ps, 0);
  }

  // Create fresh /dev/kmsg inside rootfs so Android init's logs can be tailed to the console.
  write_guest_file("/dev/kmsg", "", 0);
}

static void handle_selinux_req(i32 cfd, const char* reply, u64 reply_len) {
  char req[512];
  struct pollfd p = { cfd, POLLIN, 0 };
  struct timespec ts = { 0, 20000000 };  // 20ms max wait for guest write()
  if (S5(NR_ppoll, &p, 1, &ts, 0, 8) > 0 && (p.revents & POLLIN)) {
    (void)S3(NR_read, cfd, req, sizeof req);
  }
  (void)S3(NR_write, cfd, reply, reply_len);
  S1(NR_close, cfd);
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

  // Detect whether real Android /system/bin/init will own properties & services.
  const char* init_path = NULL;
  if (box_bin && !exec_argv) {
    if (guest_exists("/system/bin/init")) init_path = "/system/bin/init";
    else if (guest_exists("/init")) init_path = "/init";
  }
  const int use_android_init = (init_path != NULL);

  log_msg("preparing container rootfs", g_root);
  prepare_rootfs(disp_dpi, use_android_init);

  i64 prop_lfd = -1;
  if (!use_android_init) {
    if (init_properties() < 0) {
      log_msg("property area init failed", NULL);
      S1(NR_exit_group, 1);
    }
    if (disp_dpi) prop_area_set(g_prop_area, "ro.sf.lcd_density", disp_dpi);
    log_msg("property area ready", "/dev/__properties__/u:object_r:default_prop:s0");

    char prop_sock[PATH_MAX];
    join_root(prop_sock, "/dev/socket/property_service");
    prop_lfd = unix_listen(prop_sock, SOCK_STREAM);
    if (prop_lfd < 0) {
      log_msg("failed to listen on property_service", prop_sock);
      S1(NR_exit_group, 1);
    }
    log_msg("property service listening", "/dev/socket/property_service");
  }

  char secreate_sock[PATH_MAX], seaccess_sock[PATH_MAX];
  join_root(secreate_sock, "/dev/socket/olddog_secreate");
  join_root(seaccess_sock, "/dev/socket/olddog_seaccess");
  i64 secreate_lfd = unix_listen(secreate_sock, SOCK_STREAM);
  i64 seaccess_lfd = unix_listen(seaccess_sock, SOCK_STREAM);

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

  // Standard Android guest environment (including INIT_* vars expected by Android init second_stage).
  char* guest_env[] = {
      "PATH=/system/bin:/system/xbin:/vendor/bin",
      "ANDROID_ROOT=/system",
      "ANDROID_DATA=/data",
      "ANDROID_RUNTIME_ROOT=/apex/com.android.runtime",
      "ANDROID_TZDATA_ROOT=/apex/com.android.tzdata",
      "ANDROID_BOOTLOGO=1",
      "LD_LIBRARY_PATH=/system/lib64:/vendor/lib64:/apex/com.android.runtime/lib64",
      "INIT_STARTED_AT=1000",
      "INIT_SELINUX_TOOK=0",
      "INIT_FORCE_DEBUGGABLE=1",
      "INIT_AVB_VERSION=1.1",
      NULL,
  };
  (void)envp;

  i64 main_pid = -1;
  if (box_bin && exec_argv) {
    log_msg("launching guest command", exec_argv[0]);
    main_pid = spawn_in_box(box_bin, exec_argv, guest_env);
  } else if (box_bin && use_android_init) {
    char* init_argv[] = { (char*)init_path, "second_stage", NULL };
    log_msg("starting Android init", init_path);
    i64 ipid = spawn_in_box(box_bin, init_argv, guest_env);
    if (ipid > 0 && nchildren < 32) {
      children[nchildren].pid = ipid;
      children[nchildren++].name = init_path;
    }
  } else if (box_bin) {
    log_msg("no /system/bin/init in rootfs; starting core services", NULL);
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
  }

  if (g_prop_area) prop_area_set(g_prop_area, "sys.boot_completed", "1");

  char kmsg_path[PATH_MAX];
  join_root(kmsg_path, "/dev/kmsg");
  i64 kmsg_rfd = S3(NR_openat, AT_FDCWD, kmsg_path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);

  int exit_code = 0;
  struct timespec timeout = { 0, 50000000 };  // 50ms poll tick for child reaping & kmsg tail
  while (!g_stop) {
    struct pollfd pfds[3];
    int npfds = 0;
    int idx_prop = -1, idx_sec = -1, idx_sea = -1;
    if (prop_lfd >= 0) { idx_prop = npfds; pfds[npfds++] = (struct pollfd){ (i32)prop_lfd, POLLIN, 0 }; }
    if (secreate_lfd >= 0) { idx_sec = npfds; pfds[npfds++] = (struct pollfd){ (i32)secreate_lfd, POLLIN, 0 }; }
    if (seaccess_lfd >= 0) { idx_sea = npfds; pfds[npfds++] = (struct pollfd){ (i32)seaccess_lfd, POLLIN, 0 }; }

    i64 pr = npfds > 0 ? S5(NR_ppoll, pfds, (u64)npfds, &timeout, 0, 8) : S2(NR_nanosleep, &timeout, 0);
    if (pr > 0) {
      if (idx_prop >= 0 && (pfds[idx_prop].revents & POLLIN)) {
        i64 cfd = S4(NR_accept4, prop_lfd, 0, 0, SOCK_CLOEXEC);
        if (cfd >= 0) handle_prop_client((i32)cfd);
      }
      if (idx_sec >= 0 && (pfds[idx_sec].revents & POLLIN)) {
        i64 cfd = S4(NR_accept4, secreate_lfd, 0, 0, SOCK_CLOEXEC);
        if (cfd >= 0) handle_selinux_req((i32)cfd, "u:r:su:s0", 10);
      }
      if (idx_sea >= 0 && (pfds[idx_sea].revents & POLLIN)) {
        i64 cfd = S4(NR_accept4, seaccess_lfd, 0, 0, SOCK_CLOEXEC);
        if (cfd >= 0) handle_selinux_req((i32)cfd, "ffffffff ffffffff ffffffff ffffffff 0 1", 40);
      }
    }
    if (kmsg_rfd >= 0) {
      char kbuf[4096];
      for (int it = 0; it < 8; ++it) {
        i64 kn = S3(NR_read, kmsg_rfd, kbuf, sizeof kbuf);
        if (kn <= 0) break;
        S3(NR_write, 2, kbuf, (u64)kn);
        if ((u64)kn < sizeof kbuf) break;
      }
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
  if (prop_lfd >= 0) S1(NR_close, prop_lfd);
  if (secreate_lfd >= 0) S1(NR_close, secreate_lfd);
  if (seaccess_lfd >= 0) S1(NR_close, seaccess_lfd);
  if (kmsg_rfd >= 0) S1(NR_close, kmsg_rfd);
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
