// SPDX-License-Identifier: Apache-2.0
// Mixed ARM and Thumb functions calling each other directly, through function
// pointers, and via returns. Old games often link ARM-mode assembly (codecs,
// blitters) into Thumb-mode C code.
#include "tinyrt.h"

#ifdef OLDDOG_GUEST
#define ARM_CODE __attribute__((target("arm"), noinline))
#define THUMB_CODE __attribute__((target("thumb"), noinline))
#else
#define ARM_CODE __attribute__((noinline))
#define THUMB_CODE __attribute__((noinline))
#endif

THUMB_CODE static uint32_t thumb_leaf(uint32_t x) { return x * 2654435761u + 7; }
ARM_CODE static uint32_t arm_leaf(uint32_t x) { return (x ^ (x >> 15)) * 0x85ebca6bu; }

ARM_CODE static uint32_t arm_calls_thumb(uint32_t x) { return thumb_leaf(x) + thumb_leaf(x + 1); }
THUMB_CODE static uint32_t thumb_calls_arm(uint32_t x) { return arm_leaf(x) ^ arm_leaf(~x); }

typedef uint32_t (*fn)(uint32_t);
static fn volatile table[] = {thumb_leaf, arm_leaf, arm_calls_thumb, thumb_calls_arm};

ARM_CODE static uint32_t arm_recursive(uint32_t n);
THUMB_CODE static uint32_t thumb_recursive(uint32_t n) { return n == 0 ? 1 : n + arm_recursive(n - 1); }
ARM_CODE static uint32_t arm_recursive(uint32_t n) { return n == 0 ? 2 : n * 3 + thumb_recursive(n - 1); }

int main(int argc, char** argv) {
  (void)argc;
  (void)argv;
  uint32_t h = 0;
  for (uint32_t i = 0; i < 2000; ++i) h = rt_mix(h, table[i & 3](i * 31 + h));
  rt_printf("table      %x\n", h);
  rt_printf("direct     %x %x\n", arm_calls_thumb(12345), thumb_calls_arm(54321));
  rt_printf("recursive  %u\n", thumb_recursive(200));
  return 0;
}
