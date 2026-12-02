// SPDX-License-Identifier: Apache-2.0
//
// AOSP bionic-compatible Android system property area (prop_area) trie writer
// and reader. Matches bionic's system_property_api / prop_area binary layout
// so unmodified Android programs (getprop, init, servicemanager, ART) can
// read system properties directly from /dev/__properties__ at native speed.

#ifndef OLDDOG_PROP_AREA_H
#define OLDDOG_PROP_AREA_H

#include "sys.h"

#define PROP_AREA_MAGIC   0x504f5250u
#define PROP_AREA_VERSION 0xfc6ed0abu
#define PROP_AREA_SIZE    (128 * 1024)
#define PROP_VALUE_MAX    92
#define PROP_NAME_MAX     128

// Socket protocol for /dev/socket/property_service
#define PROP_MSG_SETPROP  1u
#define PROP_MSG_SETPROP2 0x00020001u

struct prop_area_hdr {
  u32 bytes_used;
  volatile u32 serial;
  u32 magic;
  u32 version;
  u32 reserved[28];
  // data[] begins immediately at offset 128
};

struct prop_bt {
  u32 namelen;
  volatile u32 prop;      // offset in data[] to struct prop_info (0 if none)
  volatile u32 left;      // offset in data[] to left sibling
  volatile u32 right;     // offset in data[] to right sibling
  volatile u32 children;  // offset in data[] to first child
  char name[0];           // null-terminated segment name
};

struct prop_info {
  volatile u32 serial;
  char value[PROP_VALUE_MAX];
  char name[0];           // null-terminated full property name
};

static inline u32 prop_align4(u32 n) { return (n + 3u) & ~3u; }

static inline u8* prop_data(struct prop_area_hdr* pa) {
  return (u8*)pa + sizeof(struct prop_area_hdr);
}

static inline u32 prop_alloc(struct prop_area_hdr* pa, u32 size) {
  u32 aligned = prop_align4(size);
  u32 cap = PROP_AREA_SIZE - (u32)sizeof(struct prop_area_hdr);
  if (pa->bytes_used + aligned > cap) return 0;
  u32 off = pa->bytes_used;
  pa->bytes_used += aligned;
  mset(prop_data(pa) + off, 0, aligned);
  return off;
}

static inline void prop_area_init(struct prop_area_hdr* pa) {
  mset(pa, 0, PROP_AREA_SIZE);
  pa->magic = PROP_AREA_MAGIC;
  pa->version = PROP_AREA_VERSION;
  // Reserve root prop_bt at data offset 0 (namelen = 0, name = "").
  pa->bytes_used = prop_align4((u32)sizeof(struct prop_bt) + 1);
}

static inline int prop_cmp_name(const char* a, u32 alen, const char* b, u32 blen) {
  if (alen < blen) return -1;
  if (alen > blen) return 1;
  for (u32 i = 0; i < alen; ++i) {
    if ((u8)a[i] != (u8)b[i]) return (int)(u8)a[i] - (int)(u8)b[i];
  }
  return 0;
}

static inline struct prop_bt* prop_find_bt(struct prop_area_hdr* pa, struct prop_bt* root,
                                           const char* name, u32 namelen, int create) {
  u8* base = prop_data(pa);
  u32 cur_off = root->children;
  if (cur_off == 0) {
    if (!create) return NULL;
    u32 off = prop_alloc(pa, (u32)sizeof(struct prop_bt) + namelen + 1);
    if (!off) return NULL;
    struct prop_bt* n = (struct prop_bt*)(base + off);
    n->namelen = namelen;
    mcpy(n->name, name, namelen);
    n->name[namelen] = 0;
    root->children = off;
    return n;
  }
  for (;;) {
    struct prop_bt* cur = (struct prop_bt*)(base + cur_off);
    int cmp = prop_cmp_name(name, namelen, cur->name, cur->namelen);
    if (cmp == 0) return cur;
    if (cmp < 0) {
      if (cur->left == 0) {
        if (!create) return NULL;
        u32 off = prop_alloc(pa, (u32)sizeof(struct prop_bt) + namelen + 1);
        if (!off) return NULL;
        struct prop_bt* n = (struct prop_bt*)(base + off);
        n->namelen = namelen;
        mcpy(n->name, name, namelen);
        n->name[namelen] = 0;
        cur->left = off;
        return n;
      }
      cur_off = cur->left;
    } else {
      if (cur->right == 0) {
        if (!create) return NULL;
        u32 off = prop_alloc(pa, (u32)sizeof(struct prop_bt) + namelen + 1);
        if (!off) return NULL;
        struct prop_bt* n = (struct prop_bt*)(base + off);
        n->namelen = namelen;
        mcpy(n->name, name, namelen);
        n->name[namelen] = 0;
        cur->right = off;
        return n;
      }
      cur_off = cur->right;
    }
  }
}

static inline struct prop_info* prop_area_find(struct prop_area_hdr* pa, const char* name, int create) {
  if (!pa || pa->magic != PROP_AREA_MAGIC || !name || !name[0]) return NULL;
  u8* base = prop_data(pa);
  struct prop_bt* cur = (struct prop_bt*)base;  // root node at offset 0
  const char* p = name;
  while (*p) {
    const char* dot = p;
    while (*dot && *dot != '.') ++dot;
    u32 seglen = (u32)(dot - p);
    if (seglen == 0) return NULL;
    cur = prop_find_bt(pa, cur, p, seglen, create);
    if (!cur) return NULL;
    p = *dot ? dot + 1 : dot;
  }
  if (cur->prop != 0) return (struct prop_info*)(base + cur->prop);
  if (!create) return NULL;
  u32 nlen = (u32)slen(name);
  u32 off = prop_alloc(pa, (u32)sizeof(struct prop_info) + nlen + 1);
  if (!off) return NULL;
  struct prop_info* pi = (struct prop_info*)(base + off);
  mcpy(pi->name, name, nlen + 1);
  cur->prop = off;
  return pi;
}

// Sets or updates a property in prop_area and bumps serials (with futex wake).
static inline int prop_area_set(struct prop_area_hdr* pa, const char* name, const char* value) {
  if (!name || !value) return -EINVAL;
  u64 vlen = slen(value);
  if (vlen >= PROP_VALUE_MAX) vlen = PROP_VALUE_MAX - 1;
  struct prop_info* pi = prop_area_find(pa, name, 1);
  if (!pi) return -ENOMEM;
  // Bionic serial format: bits [31:24] = value length, bit 0 = dirty flag.
  u32 s = pi->serial;
  pi->serial = s | 1u;  // mark dirty
  __sync_synchronize();
  mset(pi->value, 0, PROP_VALUE_MAX);
  mcpy(pi->value, value, vlen);
  pi->value[vlen] = 0;
  __sync_synchronize();
  u32 next_counter = ((s & 0x00ffffffu) + 2u) & 0x00fffffeu;
  pi->serial = ((u32)vlen << 24) | next_counter;
  pa->serial++;
  S4(NR_futex, (i64)&pi->serial, FUTEX_WAKE, 0x7fffffff, 0);
  S4(NR_futex, (i64)&pa->serial, FUTEX_WAKE, 0x7fffffff, 0);
  return 0;
}

static inline int prop_area_get(struct prop_area_hdr* pa, const char* name, char* out, u64 out_size) {
  struct prop_info* pi = prop_area_find(pa, name, 0);
  if (!pi) return -ENOENT;
  u64 l = slen(pi->value);
  if (l >= out_size) l = out_size - 1;
  mcpy(out, pi->value, l);
  out[l] = 0;
  return (int)l;
}

#endif  // OLDDOG_PROP_AREA_H
