// SPDX-License-Identifier: Apache-2.0
//
// Shared-memory framebuffer & input event protocol between the OldDog Android
// app (host window) and the container (guest display/input bridge).

#ifndef OLDDOG_DISPLAY_PROTO_H
#define OLDDOG_DISPLAY_PROTO_H

#include "sys.h"

#define OD_FB_MAGIC   0x4F444642u  // "ODFB"
#define OD_FB_VERSION 1u
#define OD_FB_FMT_RGBA8888 1u

// Header at offset 0 of <rootfs>/dev/socket/olddog_fb.raw (4096-byte page aligned).
// Followed by double-buffered RGBA8888 pixels:
//   buffer 0 at offset 4096
//   buffer 1 at offset 4096 + stride * height
struct od_fb_header {
  u32 magic;
  u32 version;
  u32 width;
  u32 height;
  u32 stride;         // bytes per row (width * 4)
  u32 format;         // OD_FB_FMT_RGBA8888
  u32 dpi;
  volatile u32 active_buffer;  // 0 or 1 (front buffer ready for app to draw)
  volatile u64 frame_seq;      // monotonically incremented on every present
  u32 dirty_x;
  u32 dirty_y;
  u32 dirty_w;
  u32 dirty_h;
  u64 vsync_ns;
  volatile u32 compositor_active;  // 0 = boot splash, 1 = SurfaceFlinger / HWC active
};

#define OD_FB_HEADER_SIZE 4096u

enum {
  DISP_MSG_CONFIG  = 1,
  DISP_MSG_PRESENT = 2,
  DISP_MSG_VSYNC   = 3,
};

struct od_disp_msg {
  u32 type;
  u32 arg0;  // width or buffer_index
  u32 arg1;  // height or dirty_x
  u32 arg2;  // dpi or dirty_y
  u64 seq;   // frame_seq or timestamp_ns
};

// Input events sent from the Android app over <rootfs>/dev/socket/olddog_input.
// Matches Linux <linux/input-event-codes.h> so guest evdev readers work natively.
enum {
  OD_EV_SYN = 0x00,
  OD_EV_KEY = 0x01,
  OD_EV_ABS = 0x03,

  OD_SYN_REPORT = 0,

  OD_BTN_TOUCH = 0x14a,
  OD_KEY_POWER = 116,
  OD_KEY_VOLUMEDOWN = 114,
  OD_KEY_VOLUMEUP = 115,
  OD_KEY_HOME = 102,
  OD_KEY_BACK = 158,
  OD_KEY_APPSELECT = 580,

  OD_ABS_X = 0x00,
  OD_ABS_Y = 0x01,
  OD_ABS_MT_SLOT = 0x2f,
  OD_ABS_MT_POSITION_X = 0x35,
  OD_ABS_MT_POSITION_Y = 0x36,
  OD_ABS_MT_TRACKING_ID = 0x39,
};

struct od_input_event {
  u64 timestamp_ns;
  u16 type;
  u16 code;
  i32 value;
};

// Linux 64-bit struct input_event (24 bytes) for /dev/input/event0
struct linux_input_event {
  i64 tv_sec;
  i64 tv_usec;
  u16 type;
  u16 code;
  i32 value;
};

#endif  // OLDDOG_DISPLAY_PROTO_H
