// SPDX-License-Identifier: Apache-2.0
//
// Integration test for OldDog's AOSP gralloc.olddog.so and hwcomposer.olddog.so HALs.
// Opens both HALs via dlopen/dlsym("HMI"), allocates two memfd graphic buffers,
// draws an opaque red background layer + 50% alpha blue foreground layer,
// composites them via hwcomposer->prepare/set into /dev/socket/olddog_fb.raw,
// and verifies the exact blended RGBA8888 output pixels and bumped frame_seq.

#include <dlfcn.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define OLDDOG_SYS_H
typedef uint64_t u64;
typedef int64_t i64;
typedef uint32_t u32;
typedef int32_t i32;
typedef uint16_t u16;
typedef uint8_t u8;

#include "hal/aosp_hal.h"
#include "src/display_proto.h"

int main(int argc, char** argv) {
  const char* root = (argc > 1) ? argv[1] : "";
  char fb_path[512], gralloc_path[512], hwc_path[512];
  snprintf(fb_path, sizeof fb_path, "%s/dev/socket/olddog_fb.raw", root);
  snprintf(gralloc_path, sizeof gralloc_path, "%s/vendor/lib64/hw/gralloc.olddog.so", root);
  snprintf(hwc_path, sizeof hwc_path, "%s/vendor/lib64/hw/hwcomposer.olddog.so", root);

  if (root[0]) {
    char sock_dir[512];
    snprintf(sock_dir, sizeof sock_dir, "%s/dev/socket", root);
    if (chdir(sock_dir) != 0) { fprintf(stderr, "FAIL: chdir %s\n", sock_dir); return 1; }
  }

  // Wait for olddog-display to create olddog_fb.raw
  int fbfd = -1;
  for (int i = 0; i < 40; ++i) {
    fbfd = open(fb_path, O_RDONLY);
    if (fbfd >= 0) break;
    usleep(25000);
  }
  if (fbfd < 0) { fprintf(stderr, "FAIL: no %s\n", fb_path); return 1; }
  struct od_fb_header hdr0;
  if (read(fbfd, &hdr0, sizeof hdr0) != (ssize_t)sizeof hdr0 || hdr0.magic != OD_FB_MAGIC) {
    fprintf(stderr, "FAIL: bad fb header\n"); return 1;
  }
  size_t map_sz = OD_FB_HEADER_SIZE + (size_t)hdr0.stride * hdr0.height * 2;
  u8* fb_map = mmap(NULL, map_sz, PROT_READ, MAP_SHARED, fbfd, 0);
  close(fbfd);
  if (fb_map == MAP_FAILED) { fprintf(stderr, "FAIL: mmap fb\n"); return 1; }
  struct od_fb_header* hdr = (struct od_fb_header*)fb_map;

  void* gso = dlopen(gralloc_path, RTLD_NOW);
  void* hso = dlopen(hwc_path, RTLD_NOW);
  if (!gso || !hso) {
    fprintf(stderr, "FAIL: dlopen HALs: %s\n", dlerror());
    return 1;
  }
  gralloc_module_t* gmod = (gralloc_module_t*)dlsym(gso, "HMI");
  hwc_module_t* hmod = (hwc_module_t*)dlsym(hso, "HMI");
  if (!gmod || !hmod || gmod->common.tag != HARDWARE_MODULE_TAG || hmod->common.tag != HARDWARE_MODULE_TAG) {
    fprintf(stderr, "FAIL: bad HMI symbols\n");
    return 1;
  }

  alloc_device_t* alloc_dev = NULL;
  hwc_composer_device_1_t* hwc_dev = NULL;
  if (gmod->common.methods->open(&gmod->common, GRALLOC_HARDWARE_GPU0, (hw_device_t**)&alloc_dev) != 0) {
    fprintf(stderr, "FAIL: gralloc open\n"); return 1;
  }
  if (hmod->common.methods->open(&hmod->common, HWC_HARDWARE_COMPOSER, (hw_device_t**)&hwc_dev) != 0) {
    fprintf(stderr, "FAIL: hwc open\n"); return 1;
  }
  usleep(40000);  // let olddog-display observe compositor handoff

  // Verify display attributes
  u32 attrs[] = { HWC_DISPLAY_WIDTH, HWC_DISPLAY_HEIGHT, HWC_DISPLAY_NO_ATTRIBUTE };
  i32 vals[2] = {0};
  if (hwc_dev->getDisplayAttributes(hwc_dev, 0, 0, attrs, vals) != 0 ||
      vals[0] != (i32)hdr->width || vals[1] != (i32)hdr->height) {
    fprintf(stderr, "FAIL: hwc getDisplayAttributes\n"); return 1;
  }

  // Allocate two 100x100 RGBA8888 buffers via gralloc
  buffer_handle_t h1 = NULL, h2 = NULL;
  int s1 = 0, s2 = 0;
  if (alloc_dev->alloc(alloc_dev, 100, 100, HAL_PIXEL_FORMAT_RGBA_8888, 0, &h1, &s1) != 0 ||
      alloc_dev->alloc(alloc_dev, 100, 100, HAL_PIXEL_FORMAT_RGBA_8888, 0, &h2, &s2) != 0) {
    fprintf(stderr, "FAIL: gralloc alloc\n"); return 1;
  }

  u32 *p1 = NULL, *p2 = NULL;
  if (gmod->lock(gmod, h1, 0, 0, 0, 100, 100, (void**)&p1) != 0 ||
      gmod->lock(gmod, h2, 0, 0, 0, 100, 100, (void**)&p2) != 0) {
    fprintf(stderr, "FAIL: gralloc lock\n"); return 1;
  }
  // Layer 1: opaque red (R=200, G=0, B=0, A=255)
  for (int i = 0; i < 100 * 100; ++i) p1[i] = 0xff0000c8u;
  // Layer 2: 50% coverage blue (R=0, G=0, B=200, A=128)
  for (int i = 0; i < 100 * 100; ++i) p2[i] = 0x80c80000u;
  gmod->unlock(gmod, h1);
  gmod->unlock(gmod, h2);

  size_t csz = sizeof(hwc_display_contents_1_t) + 2 * sizeof(hwc_layer_1_t);
  hwc_display_contents_1_t* disp = calloc(1, csz);
  disp->numHwLayers = 2;
  disp->hwLayers[0].compositionType = HWC_FRAMEBUFFER;
  disp->hwLayers[0].handle = h1;
  disp->hwLayers[0].blending = HWC_BLENDING_NONE;
  disp->hwLayers[0].planeAlpha = 255;
  disp->hwLayers[0].sourceCrop = (hwc_rect_t){0, 0, 100, 100};
  disp->hwLayers[0].displayFrame = (hwc_rect_t){10, 10, 110, 110};
  disp->hwLayers[0].acquireFenceFd = -1;

  disp->hwLayers[1].compositionType = HWC_FRAMEBUFFER;
  disp->hwLayers[1].handle = h2;
  disp->hwLayers[1].blending = HWC_BLENDING_COVERAGE;
  disp->hwLayers[1].planeAlpha = 255;
  disp->hwLayers[1].sourceCrop = (hwc_rect_t){0, 0, 100, 100};
  disp->hwLayers[1].displayFrame = (hwc_rect_t){10, 10, 110, 110};
  disp->hwLayers[1].acquireFenceFd = -1;

  hwc_display_contents_1_t* list[1] = { disp };
  u64 seq_before = hdr->frame_seq;
  if (hwc_dev->prepare(hwc_dev, 1, list) != 0 ||
      disp->hwLayers[0].compositionType != HWC_OVERLAY ||
      disp->hwLayers[1].compositionType != HWC_OVERLAY) {
    fprintf(stderr, "FAIL: hwc prepare\n"); return 1;
  }
  if (hwc_dev->set(hwc_dev, 1, list) != 0) {
    fprintf(stderr, "FAIL: hwc set\n"); return 1;
  }

  if (hdr->frame_seq <= seq_before) {
    fprintf(stderr, "FAIL: frame_seq did not increment\n"); return 1;
  }
  u32* front = (u32*)(fb_map + OD_FB_HEADER_SIZE + (size_t)hdr->active_buffer * hdr->stride * hdr->height);
  u32 px = front[20 * hdr->width + 20];
  u32 r = px & 0xffu, g = (px >> 8) & 0xffu, b = (px >> 16) & 0xffu, a = (px >> 24) & 0xffu;
  // Expected: R ~= 100 (200 * 127 / 255), G = 0, B ~= 100 (200 * 128 / 255), A = 255
  if (r < 95 || r > 105 || g != 0 || b < 95 || b > 105 || a != 255) {
    fprintf(stderr, "FAIL: unexpected blended pixel rgba=(%u,%u,%u,%u)\n", r, g, b, a);
    return 1;
  }

  u64 seq_after = hdr->frame_seq;
  free(disp);
  alloc_dev->free(alloc_dev, h1);
  alloc_dev->free(alloc_dev, h2);
  hwc_dev->common.close(&hwc_dev->common);
  alloc_dev->common.close(&alloc_dev->common);
  dlclose(hso);
  dlclose(gso);
  munmap(fb_map, map_sz);

  printf("ok   graphics_hals (gralloc + hwcomposer blend rgba=%u,%u,%u,%u seq=%lu)\n",
         r, g, b, a, (unsigned long)seq_after);
  return 0;
}
