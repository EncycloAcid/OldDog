// SPDX-License-Identifier: Apache-2.0
//
// hwcomposer.olddog.so: Freestanding AOSP HWComposer 1.1 HAL.
// Composites Android SurfaceFlinger layers directly into the container's
// double-buffered RGBA8888 shared-memory framebuffer (/dev/socket/olddog_fb.raw),
// bumping frame_seq so DisplayBridge renders them in the OldDog app window.

#include "aosp_hal.h"
#include "../src/display_proto.h"

typedef struct {
  hwc_composer_device_1_t base;
  struct od_fb_header* hdr;
  u8* fb_map;
  u64 fb_map_size;
  const hwc_procs_t* procs;
} OdHwcDevice;

static inline u32 blend_pixel(u32 dst, u32 src, int blending, u8 plane_alpha) {
  u32 sr = src & 0xffu;
  u32 sg = (src >> 8) & 0xffu;
  u32 sb = (src >> 16) & 0xffu;
  u32 sa = (src >> 24) & 0xffu;

  if (blending == HWC_BLENDING_NONE && plane_alpha == 255) {
    return src | 0xff000000u;
  }
  if (plane_alpha < 255) {
    sa = (sa * plane_alpha + 127u) / 255u;
    if (blending == HWC_BLENDING_PREMULT) {
      sr = (sr * plane_alpha + 127u) / 255u;
      sg = (sg * plane_alpha + 127u) / 255u;
      sb = (sb * plane_alpha + 127u) / 255u;
    }
  }
  if (sa == 0) return dst;
  if (sa == 255 && blending != HWC_BLENDING_PREMULT) return src;

  u32 dr = dst & 0xffu;
  u32 dg = (dst >> 8) & 0xffu;
  u32 db = (dst >> 16) & 0xffu;
  u32 inv = 255u - sa;

  u32 rr, rg, rb;
  if (blending == HWC_BLENDING_PREMULT) {
    rr = sr + (dr * inv + 127u) / 255u;
    rg = sg + (dg * inv + 127u) / 255u;
    rb = sb + (db * inv + 127u) / 255u;
  } else {
    rr = (sr * sa + dr * inv + 127u) / 255u;
    rg = (sg * sa + dg * inv + 127u) / 255u;
    rb = (sb * sa + db * inv + 127u) / 255u;
  }
  if (rr > 255u) rr = 255u;
  if (rg > 255u) rg = 255u;
  if (rb > 255u) rb = 255u;
  return rr | (rg << 8) | (rb << 16) | 0xff000000u;
}

static void composite_layer(u32* dst_fb, u32 fb_w, u32 fb_h, const hwc_layer_1_t* layer) {
  const olddog_buffer_handle_t* h = (const olddog_buffer_handle_t*)layer->handle;
  if (!h || h->magic != (int)OD_GRALLOC_MAGIC || h->fd < 0 || h->size <= 0) return;

  i64 m = xmmap(0, (u64)h->size, PROT_READ, MAP_SHARED, h->fd, 0);
  if (m < 0) return;
  const u32* src_px = (const u32*)m;

  i32 sl = layer->sourceCrop.left, st = layer->sourceCrop.top;
  i32 sr = layer->sourceCrop.right, sb = layer->sourceCrop.bottom;
  if (sr <= sl) { sl = 0; sr = h->width; }
  if (sb <= st) { st = 0; sb = h->height; }
  i32 sw = sr - sl, sh = sb - st;

  i32 dl = layer->displayFrame.left, dt = layer->displayFrame.top;
  i32 dr = layer->displayFrame.right, db = layer->displayFrame.bottom;
  i32 dw = dr - dl, dh = db - dt;
  if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) {
    S2(NR_munmap, (void*)m, (u64)h->size);
    return;
  }

  i32 y0 = dt < 0 ? 0 : dt;
  i32 y1 = db > (i32)fb_h ? (i32)fb_h : db;
  i32 x0 = dl < 0 ? 0 : dl;
  i32 x1 = dr > (i32)fb_w ? (i32)fb_w : dr;

  u8 alpha = layer->planeAlpha ? layer->planeAlpha : 255u;
  for (i32 y = y0; y < y1; ++y) {
    i32 sy = st + (i32)(((i64)(y - dt) * sh) / dh);
    if (sy < 0 || sy >= h->height) continue;
    const u32* srow = src_px + (u64)sy * (u64)h->stride;
    u32* drow = dst_fb + (u64)y * fb_w;
    for (i32 x = x0; x < x1; ++x) {
      i32 sx = sl + (i32)(((i64)(x - dl) * sw) / dw);
      if (sx < 0 || sx >= h->width) continue;
      u32 px = srow[sx];
      if (h->format == HAL_PIXEL_FORMAT_BGRA_8888) {
        px = ((px & 0xffu) << 16) | ((px >> 16) & 0xffu) | (px & 0xff00ff00u);
      } else if (h->format == HAL_PIXEL_FORMAT_RGBX_8888) {
        px |= 0xff000000u;
      }
      drow[x] = blend_pixel(drow[x], px, layer->blending, alpha);
    }
  }
  S2(NR_munmap, (void*)m, (u64)h->size);
}

static int od_hwc_prepare(hwc_composer_device_1_t* dev, u64 numDisplays,
                          hwc_display_contents_1_t** displays) {
  (void)dev;
  if (!displays || numDisplays == 0 || !displays[0]) return 0;
  hwc_display_contents_1_t* d = displays[0];
  for (u64 i = 0; i < d->numHwLayers; ++i) {
    if (d->hwLayers[i].compositionType == HWC_FRAMEBUFFER) {
      d->hwLayers[i].compositionType = HWC_OVERLAY;
    }
  }
  return 0;
}

static int od_hwc_set(hwc_composer_device_1_t* dev, u64 numDisplays,
                      hwc_display_contents_1_t** displays) {
  OdHwcDevice* od = (OdHwcDevice*)dev;
  if (!od || !od->hdr || !displays || numDisplays == 0 || !displays[0]) return 0;
  hwc_display_contents_1_t* d = displays[0];
  struct od_fb_header* hdr = od->hdr;
  u32 w = hdr->width, h = hdr->height;
  if (w == 0 || h == 0) return -EINVAL;

  u32 back = hdr->active_buffer ^ 1u;
  u64 fb_bytes = (u64)hdr->stride * h;
  u32* dst = (u32*)(od->fb_map + OD_FB_HEADER_SIZE + (u64)back * fb_bytes);
  for (u64 i = 0; i < (u64)w * h; ++i) dst[i] = 0xff000000u;

  int has_overlays = 0;
  for (u64 i = 0; i < d->numHwLayers; ++i) {
    if (d->hwLayers[i].compositionType == HWC_OVERLAY && d->hwLayers[i].handle) {
      has_overlays = 1;
      break;
    }
  }

  for (u64 i = 0; i < d->numHwLayers; ++i) {
    hwc_layer_1_t* l = &d->hwLayers[i];
    if (l->acquireFenceFd >= 0) { S1(NR_close, l->acquireFenceFd); l->acquireFenceFd = -1; }
    l->releaseFenceFd = -1;
    if (!l->handle) continue;
    if (has_overlays && l->compositionType == HWC_FRAMEBUFFER_TARGET) continue;
    composite_layer(dst, w, h, l);
  }
  d->retireFenceFd = -1;

  __sync_synchronize();
  hdr->active_buffer = back;
  hdr->dirty_x = 0;
  hdr->dirty_y = 0;
  hdr->dirty_w = w;
  hdr->dirty_h = h;
  hdr->vsync_ns = monotonic_ns();
  hdr->compositor_active = 1;
  hdr->frame_seq++;
  return 0;
}

static int od_hwc_event_control(hwc_composer_device_1_t* dev, int disp, int event, int enabled) {
  (void)dev; (void)disp; (void)event; (void)enabled;
  return 0;
}

static int od_hwc_blank(hwc_composer_device_1_t* dev, int disp, int blank) {
  (void)dev; (void)disp; (void)blank;
  return 0;
}

static int od_hwc_query(hwc_composer_device_1_t* dev, int what, int* value) {
  (void)dev; (void)what;
  if (value) *value = 0;
  return 0;
}

static void od_hwc_register_procs(hwc_composer_device_1_t* dev, const hwc_procs_t* procs) {
  ((OdHwcDevice*)dev)->procs = procs;
}

static void od_hwc_dump(hwc_composer_device_1_t* dev, char* buff, int buff_len) {
  (void)dev;
  if (buff && buff_len > 0) buff[0] = 0;
}

static int od_hwc_get_configs(hwc_composer_device_1_t* dev, int disp, u32* configs, u64* numConfigs) {
  (void)dev;
  if (disp != 0 || !numConfigs) return -EINVAL;
  if (configs && *numConfigs > 0) configs[0] = 0;
  *numConfigs = 1;
  return 0;
}

static int od_hwc_get_attrs(hwc_composer_device_1_t* dev, int disp, u32 config,
                            const u32* attributes, i32* values) {
  OdHwcDevice* od = (OdHwcDevice*)dev;
  if (disp != 0 || config != 0 || !attributes || !values || !od->hdr) return -EINVAL;
  for (int i = 0; attributes[i] != HWC_DISPLAY_NO_ATTRIBUTE; ++i) {
    switch (attributes[i]) {
      case HWC_DISPLAY_VSYNC_PERIOD: values[i] = 16666666; break;
      case HWC_DISPLAY_WIDTH:        values[i] = (i32)od->hdr->width; break;
      case HWC_DISPLAY_HEIGHT:       values[i] = (i32)od->hdr->height; break;
      case HWC_DISPLAY_DPI_X:        values[i] = (i32)(od->hdr->dpi * 1000u); break;
      case HWC_DISPLAY_DPI_Y:        values[i] = (i32)(od->hdr->dpi * 1000u); break;
      default:                       values[i] = 0; break;
    }
  }
  return 0;
}

static int od_hwc_close(hw_device_t* device) {
  OdHwcDevice* od = (OdHwcDevice*)device;
  if (od) {
    if (od->fb_map) S2(NR_munmap, od->fb_map, od->fb_map_size);
    S2(NR_munmap, od, 4096);
  }
  return 0;
}

static int od_hwc_open(const hw_module_t* module, const char* name, hw_device_t** device) {
  if (!name || !device || !seq(name, HWC_HARDWARE_COMPOSER)) return -EINVAL;

  i64 fd = S3(NR_openat, AT_FDCWD, "/dev/socket/olddog_fb.raw", O_RDWR | O_CLOEXEC);
  if (fd < 0) fd = S3(NR_openat, AT_FDCWD, "olddog_fb.raw", O_RDWR | O_CLOEXEC);
  if (fd < 0) return (int)fd;

  struct od_fb_header tmp_hdr;
  if (S3(NR_read, fd, &tmp_hdr, sizeof tmp_hdr) != (i64)sizeof tmp_hdr || tmp_hdr.magic != OD_FB_MAGIC) {
    S1(NR_close, fd);
    return -ENODEV;
  }
  u64 map_sz = OD_FB_HEADER_SIZE + (u64)tmp_hdr.stride * tmp_hdr.height * 2u;
  i64 map = xmmap(0, map_sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  S1(NR_close, fd);
  if (map < 0) return (int)map;

  i64 mem = xmmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (mem < 0) { S2(NR_munmap, (void*)map, map_sz); return -ENOMEM; }

  OdHwcDevice* od = (OdHwcDevice*)mem;
  mset(od, 0, sizeof *od);
  od->base.common.tag = HARDWARE_DEVICE_TAG;
  od->base.common.version = HWC_DEVICE_API_VERSION_1_1;
  od->base.common.module = (hw_module_t*)module;
  od->base.common.close = od_hwc_close;
  od->base.prepare = od_hwc_prepare;
  od->base.set = od_hwc_set;
  od->base.eventControl = od_hwc_event_control;
  od->base.blank = od_hwc_blank;
  od->base.query = od_hwc_query;
  od->base.registerProcs = od_hwc_register_procs;
  od->base.dump = od_hwc_dump;
  od->base.getDisplayConfigs = od_hwc_get_configs;
  od->base.getDisplayAttributes = od_hwc_get_attrs;
  od->fb_map = (u8*)map;
  od->hdr = (struct od_fb_header*)map;
  od->fb_map_size = map_sz;
  // Claim framebuffer ownership so olddog-display stops drawing the boot splash.
  od->hdr->frame_seq++;
  __sync_synchronize();

  *device = &od->base.common;
  return 0;
}

static hw_module_methods_t g_hwc_methods = {
  .open = od_hwc_open,
};

__attribute__((visibility("default")))
hwc_module_t HAL_MODULE_INFO_SYM = {
  .common = {
    .tag = HARDWARE_MODULE_TAG,
    .module_api_version = 1,
    .hal_api_version = HARDWARE_HAL_API_VERSION,
    .id = HWC_HARDWARE_MODULE_ID,
    .name = "OldDog Container HWComposer HAL",
    .author = "OldDog",
    .methods = &g_hwc_methods,
  },
};
