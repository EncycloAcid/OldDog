// SPDX-License-Identifier: Apache-2.0
//
// olddog-display: Container-side graphics framebuffer & input bridge.
//
// * Creates and double-buffers <root>/dev/socket/olddog_fb.raw (RGBA8888)
//   using the OdFbHeader shared-memory protocol.
// * Listens on <root>/dev/socket/olddog_input for OldDogInputEvent packets
//   from the host Android app, converts them to Linux struct input_event
//   records on <root>/dev/input/event0, and reflects live touch state on
//   the boot compositor framebuffer until a guest compositor takes over.
//
// Usage: olddog-display --root DIR [--width W] [--height H]

#include "sys.h"
#include "display_proto.h"

void* memcpy(void* d, const void* s, u64 n) { return mcpy(d, s, n); }
void* memset(void* d, int c, u64 n) { return mset(d, c, n); }

#define PATH_MAX 4096

static char g_root[PATH_MAX];
static u64 g_root_len;

static void join_root(char* out, const char* rel) {
  mcpy(out, g_root, g_root_len);
  u64 rl = slen(rel);
  mcpy(out + g_root_len, rel, rl + 1);
}

static u32 parse_u32(const char* s) {
  u32 v = 0;
  while (*s >= '0' && *s <= '9') v = v * 10 + (u32)(*s++ - '0');
  return v;
}

static void fill_rect(u32* fb, u32 w, u32 h, i32 x0, i32 y0, i32 rw, i32 rh, u32 rgba) {
  i32 x1 = x0 + rw, y1 = y0 + rh;
  if (x0 < 0) x0 = 0;
  if (y0 < 0) y0 = 0;
  if (x1 > (i32)w) x1 = (i32)w;
  if (y1 > (i32)h) y1 = (i32)h;
  for (i32 y = y0; y < y1; ++y) {
    u32* row = fb + (u64)y * w;
    for (i32 x = x0; x < x1; ++x) row[x] = rgba;
  }
}

static int render_boot_frame(struct od_fb_header* hdr, u8* base, u32 tick,
                             i32 touch_x, i32 touch_y, int touch_down, u64 expected_seq) {
  u32 w = hdr->width, h = hdr->height;
  u32 back = hdr->active_buffer ^ 1u;
  u64 fb_bytes = (u64)hdr->stride * h;
  u32* px = (u32*)(base + OD_FB_HEADER_SIZE + (u64)back * fb_bytes);

  // Dark slate background (RGBA little-endian: 0xAABBGGRR)
  u32 bg = 0xff1c1614u;
  for (u64 i = 0; i < (u64)w * h; ++i) px[i] = bg;

  // Center progress track & animated bar
  i32 bw = (i32)(w * 60 / 100);
  i32 bh = 10;
  i32 bx = ((i32)w - bw) / 2;
  i32 by = (i32)h / 2;
  fill_rect(px, w, h, bx, by, bw, bh, 0xff3b322eu);

  i32 seg = bw / 3;
  i32 pos = (i32)((tick * 12u) % (u32)(bw + seg)) - seg;
  i32 ax = bx + pos;
  if (ax < bx) ax = bx;
  i32 aw = (bx + pos + seg) - ax;
  if (ax + aw > bx + bw) aw = (bx + bw) - ax;
  if (aw > 0) fill_rect(px, w, h, ax, by, aw, bh, 0xfff5b46eu);

  // Live touch indicator ring/square when user touches the display
  if (touch_down && touch_x >= 0 && touch_y >= 0) {
    fill_rect(px, w, h, touch_x - 24, touch_y - 24, 48, 48, 0xff7ae6a0u);
    fill_rect(px, w, h, touch_x - 12, touch_y - 12, 24, 24, 0xffffffffu);
  }

  __sync_synchronize();
  if (hdr->frame_seq != expected_seq) return 0;  // external compositor took ownership
  hdr->active_buffer = back;
  hdr->dirty_x = 0;
  hdr->dirty_y = 0;
  hdr->dirty_w = w;
  hdr->dirty_h = h;
  hdr->vsync_ns = monotonic_ns();
  hdr->frame_seq++;
  return 1;
}

__attribute__((used, noreturn)) void display_main(u64* sp) {
  int argc = (int)sp[0];
  char** argv = (char**)(sp + 1);
  u32 width = 540, height = 960, dpi = 320;

  for (int i = 1; i < argc; ++i) {
    if (seq(argv[i], "--root") && i + 1 < argc) {
      const char* r = argv[++i];
      g_root_len = slen(r);
      while (g_root_len > 1 && r[g_root_len - 1] == '/') --g_root_len;
      mcpy(g_root, r, g_root_len);
      g_root[g_root_len] = 0;
    } else if (seq(argv[i], "--width") && i + 1 < argc) {
      width = parse_u32(argv[++i]);
    } else if (seq(argv[i], "--height") && i + 1 < argc) {
      height = parse_u32(argv[++i]);
    } else if (seq(argv[i], "--dpi") && i + 1 < argc) {
      dpi = parse_u32(argv[++i]);
    }
  }
  if (!g_root_len || width == 0 || height == 0) {
    puts2("usage: olddog-display --root DIR [--width W] [--height H] [--dpi D]\n");
    S1(NR_exit_group, 2);
  }
  if (dpi == 0) dpi = 320;

  u32 stride = width * 4u;
  u64 total_size = OD_FB_HEADER_SIZE + (u64)stride * height * 2u;

  char fb_path[PATH_MAX], in_sock_path[PATH_MAX], ev_path[PATH_MAX];
  join_root(fb_path, "/dev/socket/olddog_fb.raw");
  join_root(in_sock_path, "/dev/socket/olddog_input");
  join_root(ev_path, "/dev/input/event0");

  i64 fb_fd = S4(NR_openat, AT_FDCWD, fb_path, O_CREAT | O_RDWR | O_CLOEXEC, 0666);
  if (fb_fd < 0 || S2(NR_ftruncate, fb_fd, total_size) < 0) {
    puts2("olddog-display: failed to create framebuffer\n");
    S1(NR_exit_group, 1);
  }
  i64 map = xmmap(0, total_size, PROT_READ | PROT_WRITE, MAP_SHARED, fb_fd, 0);
  S1(NR_close, fb_fd);
  if (map < 0) S1(NR_exit_group, 1);

  u8* base = (u8*)map;
  struct od_fb_header* hdr = (struct od_fb_header*)base;
  mset(hdr, 0, sizeof *hdr);
  hdr->magic = OD_FB_MAGIC;
  hdr->version = OD_FB_VERSION;
  hdr->width = width;
  hdr->height = height;
  hdr->stride = stride;
  hdr->format = OD_FB_FMT_RGBA8888;
  hdr->dpi = dpi;
  hdr->active_buffer = 0;
  hdr->frame_seq = 0;

  i64 in_lfd = unix_listen(in_sock_path, SOCK_STREAM);
  i64 ev_fd = S4(NR_openat, AT_FDCWD, ev_path, O_CREAT | O_WRONLY | O_APPEND | O_CLOEXEC, 0666);

  i32 in_cfd = -1;
  i32 touch_x = -1, touch_y = -1;
  int touch_down = 0;
  u32 tick = 0;
  u64 last_seq = 0;
  int external_owner = 0;

  render_boot_frame(hdr, base, tick++, touch_x, touch_y, touch_down, last_seq);
  last_seq = hdr->frame_seq;

  struct timespec timeout = { 0, 33000000 };  // ~30fps boot animation / input poll
  for (;;) {
    struct pollfd pfds[2];
    int nfds = 0;
    if (in_lfd >= 0) {
      pfds[nfds].fd = (i32)in_lfd;
      pfds[nfds].events = POLLIN;
      pfds[nfds].revents = 0;
      nfds++;
    }
    if (in_cfd >= 0) {
      pfds[nfds].fd = in_cfd;
      pfds[nfds].events = POLLIN;
      pfds[nfds].revents = 0;
      nfds++;
    }
    i64 pr = S5(NR_ppoll, pfds, nfds, &timeout, 0, 8);
    if (pr > 0) {
      int idx = 0;
      if (in_lfd >= 0) {
        if (pfds[idx].revents & POLLIN) {
          i64 cfd = S4(NR_accept4, in_lfd, 0, 0, SOCK_CLOEXEC);
          if (cfd >= 0) {
            if (in_cfd >= 0) S1(NR_close, in_cfd);
            in_cfd = (i32)cfd;
          }
        }
        idx++;
      }
      if (in_cfd >= 0 && idx < nfds && (pfds[idx].revents & (POLLIN | POLLHUP | POLLERR))) {
        struct od_input_event ev;
        i64 rn = read_all(in_cfd, &ev, sizeof ev);
        if (rn != (i64)sizeof ev) {
          S1(NR_close, in_cfd);
          in_cfd = -1;
        } else {
          if (ev.type == OD_EV_ABS) {
            if (ev.code == OD_ABS_MT_POSITION_X || ev.code == OD_ABS_X) touch_x = ev.value;
            else if (ev.code == OD_ABS_MT_POSITION_Y || ev.code == OD_ABS_Y) touch_y = ev.value;
            else if (ev.code == OD_ABS_MT_TRACKING_ID) touch_down = (ev.value >= 0);
          } else if (ev.type == OD_EV_KEY && ev.code == OD_BTN_TOUCH) {
            touch_down = (ev.value != 0);
          }
          // Forward to /dev/input/event0 as standard Linux 64-bit struct input_event.
          if (ev_fd >= 0) {
            struct linux_input_event lev;
            lev.tv_sec = (i64)(ev.timestamp_ns / 1000000000ull);
            lev.tv_usec = (i64)((ev.timestamp_ns % 1000000000ull) / 1000ull);
            lev.type = ev.type;
            lev.code = ev.code;
            lev.value = ev.value;
            S3(NR_write, ev_fd, &lev, sizeof lev);
          }
        }
      }
    }

    // If a guest compositor bumped frame_seq directly, stop drawing the boot splash.
    if (hdr->frame_seq != last_seq) {
      external_owner = 1;
      last_seq = hdr->frame_seq;
    }
    if (!external_owner) {
      if (!render_boot_frame(hdr, base, tick++, touch_x, touch_y, touch_down, last_seq)) {
        external_owner = 1;
      }
      last_seq = hdr->frame_seq;
    }
  }
}

__asm__(
#if defined(__x86_64__)
    ".text\n.global _start\n_start:\n  mov %rsp, %rdi\n  and $-16, %rsp\n  call display_main\n"
#else
    ".text\n.global _start\n_start:\n  mov x0, sp\n  bl display_main\n"
#endif
);
