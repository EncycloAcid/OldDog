// SPDX-License-Identifier: Apache-2.0
//
// gralloc.olddog.so: Freestanding AOSP Gralloc HAL backed by memfd shared memory.
// Allocates RGBA8888/RGBX8888/BGRA8888 graphic buffers that can be shared across
// Android processes via OldDog's user-space Binder (BINDER_TYPE_FD / SCM_RIGHTS)
// and composited by hwcomposer.olddog.so into /dev/socket/olddog_fb.raw.

#include "aosp_hal.h"

#define MAX_MAPPED 128

typedef struct {
  int used;
  int fd;
  void* addr;
  u64 size;
} MapEntry;

static MapEntry g_maps[MAX_MAPPED];

static MapEntry* find_map(int fd) {
  for (int i = 0; i < MAX_MAPPED; ++i) {
    if (g_maps[i].used && g_maps[i].fd == fd) return &g_maps[i];
  }
  return NULL;
}

static int od_gralloc_register(const gralloc_module_t* module, buffer_handle_t handle) {
  (void)module;
  const olddog_buffer_handle_t* h = (const olddog_buffer_handle_t*)handle;
  if (!h || h->magic != (int)OD_GRALLOC_MAGIC || h->fd < 0 || h->size <= 0) return -EINVAL;
  if (find_map(h->fd)) return 0;
  for (int i = 0; i < MAX_MAPPED; ++i) {
    if (!g_maps[i].used) {
      i64 m = xmmap(0, (u64)h->size, PROT_READ | PROT_WRITE, MAP_SHARED, h->fd, 0);
      if (m < 0) return (int)m;
      g_maps[i].used = 1;
      g_maps[i].fd = h->fd;
      g_maps[i].addr = (void*)m;
      g_maps[i].size = (u64)h->size;
      return 0;
    }
  }
  return -ENOMEM;
}

static int od_gralloc_unregister(const gralloc_module_t* module, buffer_handle_t handle) {
  (void)module;
  const olddog_buffer_handle_t* h = (const olddog_buffer_handle_t*)handle;
  if (!h || h->magic != (int)OD_GRALLOC_MAGIC) return -EINVAL;
  MapEntry* e = find_map(h->fd);
  if (e) {
    S2(NR_munmap, e->addr, e->size);
    e->used = 0;
  }
  return 0;
}

static int od_gralloc_lock(const gralloc_module_t* module, buffer_handle_t handle, int usage,
                           int l, int t, int w, int h, void** vaddr) {
  (void)usage; (void)l; (void)t; (void)w; (void)h;
  const olddog_buffer_handle_t* oh = (const olddog_buffer_handle_t*)handle;
  if (!oh || oh->magic != (int)OD_GRALLOC_MAGIC || !vaddr) return -EINVAL;
  MapEntry* e = find_map(oh->fd);
  if (!e) {
    int r = od_gralloc_register(module, handle);
    if (r < 0) return r;
    e = find_map(oh->fd);
  }
  if (!e) return -ENOMEM;
  *vaddr = e->addr;
  return 0;
}

static int od_gralloc_unlock(const gralloc_module_t* module, buffer_handle_t handle) {
  (void)module; (void)handle;
  __sync_synchronize();
  return 0;
}

static int od_gralloc_alloc(alloc_device_t* dev, int w, int h, int format, int usage,
                            buffer_handle_t* handle, int* stride) {
  (void)dev; (void)usage;
  if (w <= 0 || h <= 0 || !handle || !stride) return -EINVAL;
  int bpp = 4;  // 32-bit RGBA/RGBX/BGRA
  int sz = w * h * bpp;
  i64 fd = S2(NR_memfd_create, "olddog-gralloc", MFD_CLOEXEC);
  if (fd < 0) return (int)fd;
  if (S2(NR_ftruncate, fd, sz) < 0) {
    S1(NR_close, fd);
    return -ENOMEM;
  }
  i64 hmem = xmmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (hmem < 0) {
    S1(NR_close, fd);
    return -ENOMEM;
  }
  olddog_buffer_handle_t* oh = (olddog_buffer_handle_t*)hmem;
  mset(oh, 0, sizeof *oh);
  oh->base.version = (int)sizeof(native_handle_t);
  oh->base.numFds = 1;
  oh->base.numInts = 6;
  oh->fd = (int)fd;
  oh->magic = (int)OD_GRALLOC_MAGIC;
  oh->width = w;
  oh->height = h;
  oh->stride = w;
  oh->format = format ? format : HAL_PIXEL_FORMAT_RGBA_8888;
  oh->size = sz;

  *handle = &oh->base;
  *stride = w;
  return 0;
}

static int od_gralloc_free(alloc_device_t* dev, buffer_handle_t handle) {
  (void)dev;
  olddog_buffer_handle_t* oh = (olddog_buffer_handle_t*)handle;
  if (!oh || oh->magic != (int)OD_GRALLOC_MAGIC) return -EINVAL;
  od_gralloc_unregister(NULL, handle);
  if (oh->fd >= 0) S1(NR_close, oh->fd);
  S2(NR_munmap, oh, 4096);
  return 0;
}

static int od_alloc_close(hw_device_t* device) {
  if (device) S2(NR_munmap, device, 4096);
  return 0;
}

static int od_gralloc_open(const hw_module_t* module, const char* name, hw_device_t** device) {
  if (!name || !device || !seq(name, GRALLOC_HARDWARE_GPU0)) return -EINVAL;
  i64 mem = xmmap(0, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (mem < 0) return -ENOMEM;
  alloc_device_t* dev = (alloc_device_t*)mem;
  mset(dev, 0, sizeof *dev);
  dev->common.tag = HARDWARE_DEVICE_TAG;
  dev->common.version = 0;
  dev->common.module = (hw_module_t*)module;
  dev->common.close = od_alloc_close;
  dev->alloc = od_gralloc_alloc;
  dev->free = od_gralloc_free;
  *device = &dev->common;
  return 0;
}

static hw_module_methods_t g_gralloc_methods = {
  .open = od_gralloc_open,
};

__attribute__((visibility("default")))
gralloc_module_t HAL_MODULE_INFO_SYM = {
  .common = {
    .tag = HARDWARE_MODULE_TAG,
    .module_api_version = 1,
    .hal_api_version = HARDWARE_HAL_API_VERSION,
    .id = GRALLOC_HARDWARE_MODULE_ID,
    .name = "OldDog Container Gralloc HAL",
    .author = "OldDog",
    .methods = &g_gralloc_methods,
  },
  .registerBuffer = od_gralloc_register,
  .unregisterBuffer = od_gralloc_unregister,
  .lock = od_gralloc_lock,
  .unlock = od_gralloc_unlock,
};
