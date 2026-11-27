// SPDX-License-Identifier: Apache-2.0
// Loads/stores of every width, struct copies, unaligned access, heap, sorting.
#include "tinyrt.h"

struct Rec {
  uint8_t u8;
  int8_t s8;
  uint16_t u16;
  int16_t s16;
  uint32_t u32;
  uint64_t u64;
};

struct __attribute__((packed)) Packed {
  uint8_t tag;
  uint32_t value;  // misaligned on purpose
  uint16_t half;
};

static uint32_t seed = 12345;
static uint32_t rnd(void) { return seed = seed * 1103515245u + 12345u; }

static void sort(int32_t* v, int n) {  // quicksort: recursion + lots of loads/stores
  if (n < 2) return;
  int32_t p = v[n / 2];
  int i = 0, j = n - 1;
  while (i <= j) {
    while (v[i] < p) ++i;
    while (v[j] > p) --j;
    if (i <= j) {
      int32_t t = v[i];
      v[i] = v[j];
      v[j] = t;
      ++i;
      --j;
    }
  }
  sort(v, j + 1);
  sort(v + i, n - i);
}

struct Node {
  struct Node* next;
  uint32_t value;
};

int main(int argc, char** argv) {
  (void)argc;
  (void)argv;
  // Records: every load/store width and signedness.
  static struct Rec recs[64];
  for (int i = 0; i < 64; ++i) {
    uint32_t r = rnd();
    recs[i].u8 = (uint8_t)r;
    recs[i].s8 = (int8_t)(r >> 8);
    recs[i].u16 = (uint16_t)(r >> 3);
    recs[i].s16 = (int16_t)(r >> 11);
    recs[i].u32 = r;
    recs[i].u64 = ((uint64_t)r << 29) ^ rnd();
  }
  uint32_t h = 0;
  for (int i = 0; i < 64; ++i) {
    struct Rec c = recs[63 - i];  // struct copy (LDM/STM or memcpy)
    h = rt_mix(h, c.u8);
    h = rt_mix(h, (uint32_t)(int32_t)c.s8);
    h = rt_mix(h, c.u16);
    h = rt_mix(h, (uint32_t)(int32_t)c.s16);
    h = rt_mix(h, c.u32);
    h = rt_mix(h, (uint32_t)c.u64 ^ (uint32_t)(c.u64 >> 32));
  }
  rt_printf("records %x\n", h);

  // Unaligned access through a packed struct.
  static struct Packed pk[17];
  for (int i = 0; i < 17; ++i) {
    pk[i].tag = (uint8_t)i;
    pk[i].value = rnd();
    pk[i].half = (uint16_t)rnd();
  }
  h = 0;
  for (int i = 0; i < 17; ++i) h = rt_mix(rt_mix(rt_mix(h, pk[i].tag), pk[i].value), pk[i].half);
  rt_printf("packed  %x\n", h);

  // Heap via mmap, a linked list, and a big memset/memcpy.
  struct Node* nodes = (struct Node*)rt_alloc(1000 * sizeof(struct Node));
  struct Node* head = 0;
  for (int i = 0; i < 1000; ++i) {
    nodes[i].value = rnd() % 1000;
    nodes[i].next = head;
    head = &nodes[i];
  }
  uint32_t sum = 0, count = 0;
  for (struct Node* n = head; n; n = n->next) sum += n->value, ++count;
  rt_printf("list    %u %u\n", count, sum);

  uint8_t* buf = (uint8_t*)rt_alloc(1 << 16);
  memset(buf, 0x5a, 1 << 16);
  for (int i = 0; i < 300; ++i) buf[rnd() & 0xffff] = (uint8_t)i;
  memcpy(buf + 1, buf + 4096, 9000);  // overlapping-free, odd alignment
  h = 0;
  for (int i = 0; i < (1 << 16); i += 7) h = rt_mix(h, buf[i]);
  rt_printf("buffer  %x\n", h);

  // Sorting.
  static int32_t v[2000];
  for (int i = 0; i < 2000; ++i) v[i] = (int32_t)rnd();
  sort(v, 2000);
  int ok = 1;
  for (int i = 1; i < 2000; ++i) ok &= v[i - 1] <= v[i];
  h = 0;
  for (int i = 0; i < 2000; i += 13) h = rt_mix(h, (uint32_t)v[i]);
  rt_printf("sort    %d %x\n", ok, h);

  // Strings.
  const char* words[] = {"old", "dog", "new", "tricks", "", "arm32"};
  h = 0;
  for (unsigned i = 0; i < sizeof words / sizeof words[0]; ++i) {
    h = rt_mix(h, (uint32_t)rt_strlen(words[i]));
    for (const char* c = words[i]; *c; ++c) h = rt_mix(h, (uint8_t)*c);
  }
  rt_printf("strings %x\n", h);
  return 0;
}
