// SPDX-License-Identifier: Apache-2.0
//
// Minimal AOSP HAL ABI definitions (<hardware/hardware.h>, <hardware/gralloc.h>,
// <hardware/hwcomposer.h>) for OldDog's freestanding gralloc and hwcomposer HALs.

#ifndef OLDDOG_AOSP_HAL_H
#define OLDDOG_AOSP_HAL_H

#include "../src/sys.h"

#define MAKE_TAG_CONSTANT(A, B, C, D) \
  ((((u32)(A)) << 24) | (((u32)(B)) << 16) | (((u32)(C)) << 8) | ((u32)(D)))

#define HARDWARE_MODULE_TAG MAKE_TAG_CONSTANT('H', 'W', 'M', 'T')
#define HARDWARE_DEVICE_TAG MAKE_TAG_CONSTANT('H', 'W', 'D', 'T')
#define HARDWARE_HAL_API_VERSION 0x0100u

#define HAL_MODULE_INFO_SYM HMI

#define GRALLOC_HARDWARE_MODULE_ID "gralloc"
#define GRALLOC_HARDWARE_GPU0      "gpu0"
#define HWC_HARDWARE_MODULE_ID     "hwcomposer"
#define HWC_HARDWARE_COMPOSER      "composer"
#define HWC_DEVICE_API_VERSION_1_1 0x01010001u

#define HAL_PIXEL_FORMAT_RGBA_8888 1
#define HAL_PIXEL_FORMAT_RGBX_8888 2
#define HAL_PIXEL_FORMAT_BGRA_8888 5

typedef struct hw_module_t hw_module_t;
typedef struct hw_device_t hw_device_t;

typedef struct hw_module_methods_t {
  int (*open)(const hw_module_t* module, const char* id, hw_device_t** device);
} hw_module_methods_t;

struct hw_module_t {
  u32 tag;
  u16 module_api_version;
  u16 hal_api_version;
  const char* id;
  const char* name;
  const char* author;
  hw_module_methods_t* methods;
  void* dso;
  u64 reserved[4];
};

struct hw_device_t {
  u32 tag;
  u32 version;
  hw_module_t* module;
  u64 reserved[12];
  int (*close)(hw_device_t* device);
};

typedef struct native_handle {
  int version;  // sizeof(native_handle_t)
  int numFds;
  int numInts;
  int data[0];
} native_handle_t;

typedef const native_handle_t* buffer_handle_t;

#define OD_GRALLOC_MAGIC 0x4F444742u  // "ODGB"

typedef struct olddog_buffer_handle {
  native_handle_t base;
  int fd;       // memfd backing this graphic buffer
  int magic;    // OD_GRALLOC_MAGIC
  int width;
  int height;
  int stride;   // pixels per row
  int format;   // HAL_PIXEL_FORMAT_*
  int size;     // total byte size
} olddog_buffer_handle_t;

typedef struct gralloc_module_t {
  hw_module_t common;
  int (*registerBuffer)(const struct gralloc_module_t* module, buffer_handle_t handle);
  int (*unregisterBuffer)(const struct gralloc_module_t* module, buffer_handle_t handle);
  int (*lock)(const struct gralloc_module_t* module, buffer_handle_t handle, int usage,
              int l, int t, int w, int h, void** vaddr);
  int (*unlock)(const struct gralloc_module_t* module, buffer_handle_t handle);
  int (*perform)(const struct gralloc_module_t* module, int operation, ...);
  void* reserved_proc[6];
} gralloc_module_t;

typedef struct alloc_device_t {
  hw_device_t common;
  int (*alloc)(struct alloc_device_t* dev, int w, int h, int format, int usage,
               buffer_handle_t* handle, int* stride);
  int (*free)(struct alloc_device_t* dev, buffer_handle_t handle);
  void (*dump)(struct alloc_device_t* dev, char* buff, int buff_len);
  void* reserved_proc[7];
} alloc_device_t;

// ---- HWComposer 1.1 ABI ------------------------------------------------------

enum {
  HWC_FRAMEBUFFER = 0,
  HWC_OVERLAY = 1,
  HWC_BACKGROUND = 2,
  HWC_FRAMEBUFFER_TARGET = 3,
};

enum {
  HWC_BLENDING_NONE = 0x0100,
  HWC_BLENDING_PREMULT = 0x0105,
  HWC_BLENDING_COVERAGE = 0x0405,
};

enum {
  HWC_DISPLAY_VSYNC_PERIOD = 1,
  HWC_DISPLAY_WIDTH = 2,
  HWC_DISPLAY_HEIGHT = 3,
  HWC_DISPLAY_DPI_X = 4,
  HWC_DISPLAY_DPI_Y = 5,
  HWC_DISPLAY_NO_ATTRIBUTE = 0,
};

typedef struct hwc_rect {
  i32 left, top, right, bottom;
} hwc_rect_t;

typedef struct hwc_region {
  u64 numRects;
  const hwc_rect_t* rects;
} hwc_region_t;

typedef struct hwc_layer_1 {
  i32 compositionType;
  u32 hints;
  u32 flags;
  buffer_handle_t handle;
  u32 transform;
  i32 blending;
  hwc_rect_t sourceCrop;
  hwc_rect_t displayFrame;
  hwc_region_t visibleRegionScreen;
  i32 acquireFenceFd;
  i32 releaseFenceFd;
  u8 planeAlpha;
  u8 _pad[3];
} hwc_layer_1_t;

typedef struct hwc_display_contents_1 {
  i32 retireFenceFd;
  buffer_handle_t outbuf;
  i32 outbufAcquireFenceFd;
  u32 flags;
  u64 numHwLayers;
  hwc_layer_1_t hwLayers[0];
} hwc_display_contents_1_t;

typedef struct hwc_procs {
  void (*invalidate)(const struct hwc_procs* procs);
  void (*vsync)(const struct hwc_procs* procs, int disp, i64 timestamp);
  void (*hotplug)(const struct hwc_procs* procs, int disp, int connected);
} hwc_procs_t;

typedef struct hwc_module {
  hw_module_t common;
} hwc_module_t;

typedef struct hwc_composer_device_1 {
  hw_device_t common;
  int (*prepare)(struct hwc_composer_device_1* dev, u64 numDisplays,
                 hwc_display_contents_1_t** displays);
  int (*set)(struct hwc_composer_device_1* dev, u64 numDisplays,
             hwc_display_contents_1_t** displays);
  int (*eventControl)(struct hwc_composer_device_1* dev, int disp, int event, int enabled);
  int (*blank)(struct hwc_composer_device_1* dev, int disp, int blank);
  int (*query)(struct hwc_composer_device_1* dev, int what, int* value);
  void (*registerProcs)(struct hwc_composer_device_1* dev, const hwc_procs_t* procs);
  void (*dump)(struct hwc_composer_device_1* dev, char* buff, int buff_len);
  int (*getDisplayConfigs)(struct hwc_composer_device_1* dev, int disp, u32* configs, u64* numConfigs);
  int (*getDisplayAttributes)(struct hwc_composer_device_1* dev, int disp, u32 config,
                              const u32* attributes, i32* values);
} hwc_composer_device_1_t;

#endif  // OLDDOG_AOSP_HAL_H
