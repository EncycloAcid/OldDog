// SPDX-License-Identifier: Apache-2.0
// Integer arithmetic, flags, shifts, multiplies, division and bit tricks.
#include "tinyrt.h"

static uint32_t state = 2463534242u;
static uint32_t rnd(void) {
  uint32_t x = state;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  return state = x;
}
// Mixes in edge values so overflow and sign cases show up often.
static uint32_t pick(void) {
  static const uint32_t edge[] = {0, 1, 2, 0x7fffffff, 0x80000000, 0x80000001, 0xffffffff, 0xfffffffe, 31, 32, 33, 255, 256, 65535, 65536};
  uint32_t r = rnd();
  return (r & 7) == 0 ? edge[(r >> 3) % (sizeof edge / sizeof edge[0])] : rnd();
}
static uint32_t rotl(uint32_t x, unsigned r) {
  r &= 31;
  return r ? (x << r) | (x >> (32 - r)) : x;
}
static int32_t clamp(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : v > hi ? hi : v; }

int main(int argc, char** argv) {
  (void)argc;
  (void)argv;
  uint32_t h_basic = 0, h_shift = 0, h_div = 0, h_cmp = 0, h_mul64 = 0, h_u64 = 0, h_bits = 0, h_ext = 0, h_const = 0;
  for (int i = 0; i < 4000; ++i) {
    uint32_t a = pick(), b = pick();
    int32_t sa = (int32_t)a, sb = (int32_t)b;
    unsigned sh = b & 31;

    h_basic = rt_mix(h_basic, a + b);
    h_basic = rt_mix(h_basic, a - b);
    h_basic = rt_mix(h_basic, a * b);
    h_basic = rt_mix(h_basic, (a & b) ^ (a | ~b));
    h_basic = rt_mix(h_basic, a * 3 + b * 5 - (a >> 2));

    h_shift = rt_mix(h_shift, a << sh);
    h_shift = rt_mix(h_shift, a >> sh);
    h_shift = rt_mix(h_shift, (uint32_t)(sa >> sh));
    h_shift = rt_mix(h_shift, rotl(a, sh));
    h_shift = rt_mix(h_shift, (a << 7) | (b >> 25));

    if (b) {
      h_div = rt_mix(h_div, a / b);
      h_div = rt_mix(h_div, a % b);
    }
    if (sb && !(sa == INT32_MIN && sb == -1)) {
      h_div = rt_mix(h_div, (uint32_t)(sa / sb));
      h_div = rt_mix(h_div, (uint32_t)(sa % sb));
    }

    h_cmp = rt_mix(h_cmp, (uint32_t)(sa < sb) | (uint32_t)(a < b) << 1 | (uint32_t)(sa <= sb) << 2 |
                              (uint32_t)(a >= b) << 3 | (uint32_t)(a == b) << 4);
    h_cmp = rt_mix(h_cmp, (uint32_t)(sa < sb ? sa : sb));
    h_cmp = rt_mix(h_cmp, a > b ? a : b);
    h_cmp = rt_mix(h_cmp, (uint32_t)(sa < 0 ? -sa : sa));

    uint64_t um = (uint64_t)a * b;
    int64_t smul = (int64_t)sa * sb;
    h_mul64 = rt_mix(h_mul64, (uint32_t)um);
    h_mul64 = rt_mix(h_mul64, (uint32_t)(um >> 32));
    h_mul64 = rt_mix(h_mul64, (uint32_t)((uint64_t)smul >> 32));
    h_mul64 = rt_mix(h_mul64, (uint32_t)(((int64_t)sa * sb + (int64_t)sb) >> 32));

    uint64_t x = ((uint64_t)a << 32) | b, y = ((uint64_t)b << 32) | rnd();
    unsigned sh64 = (a ^ b) & 63;
    h_u64 = rt_mix(h_u64, (uint32_t)((x + y) >> 32) ^ (uint32_t)(x + y));
    h_u64 = rt_mix(h_u64, (uint32_t)((x - y) >> 32) ^ (uint32_t)(x - y));
    h_u64 = rt_mix(h_u64, (uint32_t)((x << sh64) >> 32) ^ (uint32_t)(x >> sh64));
    h_u64 = rt_mix(h_u64, (uint32_t)((uint64_t)((int64_t)x >> sh64) >> 32));
    h_u64 = rt_mix(h_u64, (uint32_t)((x * y) >> 32) ^ (uint32_t)(x * y));
    h_u64 = rt_mix(h_u64, (uint32_t)(x < y) | (uint32_t)((int64_t)x < (int64_t)y) << 1);

    h_bits = rt_mix(h_bits, a ? (uint32_t)__builtin_clz(a) : 32);
    h_bits = rt_mix(h_bits, a ? (uint32_t)__builtin_ctz(a) : 32);
    h_bits = rt_mix(h_bits, (uint32_t)__builtin_popcount(a));
    h_bits = rt_mix(h_bits, __builtin_bswap32(a));
    h_bits = rt_mix(h_bits, __builtin_bswap16((uint16_t)b));
    h_bits = rt_mix(h_bits, (a >> 7) & 0x3ff);
    h_bits = rt_mix(h_bits, (a & ~(0xffu << 8)) | ((b & 0xff) << 8));

    h_ext = rt_mix(h_ext, (uint32_t)(int32_t)(int8_t)a);
    h_ext = rt_mix(h_ext, (uint32_t)(int32_t)(int16_t)a);
    h_ext = rt_mix(h_ext, (uint8_t)a + (uint16_t)b);
    h_ext = rt_mix(h_ext, (uint32_t)clamp(sa >> 20, -128, 127));
    h_ext = rt_mix(h_ext, (uint32_t)clamp(sb >> 22, 0, 255));

    h_const = rt_mix(h_const, a / 10 + a % 10);
    h_const = rt_mix(h_const, a / 7);
    h_const = rt_mix(h_const, (uint32_t)(sa / 3));
    h_const = rt_mix(h_const, (uint32_t)(sa / 1000));
    h_const = rt_mix(h_const, a % 60);
    h_const = rt_mix(h_const, (uint32_t)(sa % 16));
  }
  rt_printf("basic  %x\n", h_basic);
  rt_printf("shift  %x\n", h_shift);
  rt_printf("div    %x\n", h_div);
  rt_printf("cmp    %x\n", h_cmp);
  rt_printf("mul64  %x\n", h_mul64);
  rt_printf("u64    %x\n", h_u64);
  rt_printf("bits   %x\n", h_bits);
  rt_printf("ext    %x\n", h_ext);
  rt_printf("const  %x\n", h_const);
  return 0;
}
