// SPDX-License-Identifier: Apache-2.0
// VFP: single/double arithmetic, special values, denormals, conversions,
// comparisons, fused multiply-add and the kind of math games do.
// Both builds use -ffp-contract=off so neither side fuses on its own.
#include "tinyrt.h"

static uint32_t fb(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static uint64_t db(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }
// NaN payloads and signs legitimately differ between x86 and ARM, so fold
// every NaN to one value. Everything else must match bit for bit.
static uint32_t cf(float f) { return f != f ? 0x7fc00000u : fb(f); }
static uint32_t cd(double d) { uint64_t u = d != d ? 0x7ff8000000000000ull : db(d); return (uint32_t)u ^ (uint32_t)(u >> 32); }

static float fsel(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

static const uint32_t kSpecialF[] = {
    0x00000000, 0x80000000, 0x3f800000, 0xbf800000, 0x7f800000, 0xff800000, 0x7fc00000,
    0x00000001, 0x80000001, 0x007fffff, 0x00800000, 0x7f7fffff, 0x3eaaaaab, 0x40490fdb,
    0x4b000000, 0x4b800001, 0x3f000000, 0xc2f6e979, 0x33800000, 0x5f000000,
};
#define NSPECIAL (sizeof kSpecialF / sizeof kSpecialF[0])

static uint32_t seed = 0x1234567;
static uint32_t rnd(void) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }
static float rndf(void) { return (float)(int32_t)rnd() / 65536.0f; }  // about [-32768, 32768)

int main(int argc, char** argv) {
  (void)argc;
  (void)argv;
  // Every pair of special single-precision values through every operation.
  uint32_t h_add = 0, h_mul = 0, h_div = 0, h_cmp = 0, h_fma = 0, h_sqrt = 0, h_conv = 0;
  for (unsigned i = 0; i < NSPECIAL; ++i) {
    float a = fsel(kSpecialF[i]);
    h_sqrt = rt_mix(h_sqrt, cf(__builtin_sqrtf(a)));
    h_sqrt = rt_mix(h_sqrt, cf(-a));
    h_sqrt = rt_mix(h_sqrt, cf(__builtin_fabsf(a)));
    h_conv = rt_mix(h_conv, cd((double)a));
    for (unsigned j = 0; j < NSPECIAL; ++j) {
      float b = fsel(kSpecialF[j]);
      h_add = rt_mix(h_add, cf(a + b));
      h_add = rt_mix(h_add, cf(a - b));
      h_mul = rt_mix(h_mul, cf(a * b));
      h_div = rt_mix(h_div, cf(a / b));
      h_cmp = rt_mix(h_cmp, (uint32_t)(a < b) | (uint32_t)(a <= b) << 1 | (uint32_t)(a == b) << 2 |
                                (uint32_t)(a != a || b != b) << 3 | (uint32_t)(a > b) << 4);
      for (unsigned k = 0; k < NSPECIAL; k += 3) h_fma = rt_mix(h_fma, cf(__builtin_fmaf(a, b, fsel(kSpecialF[k]))));
    }
  }
  rt_printf("special add   %x\n", h_add);
  rt_printf("special mul   %x\n", h_mul);
  rt_printf("special div   %x\n", h_div);
  rt_printf("special cmp   %x\n", h_cmp);
  rt_printf("special fma   %x\n", h_fma);
  rt_printf("special unary %x\n", h_sqrt);
  rt_printf("special f2d   %x\n", h_conv);

  // Random arithmetic in single and double precision.
  uint32_t hf = 0, hd = 0, hi = 0;
  for (int i = 0; i < 3000; ++i) {
    float a = rndf(), b = rndf(), c = rndf() * 0.001f;
    hf = rt_mix(hf, fb(a * b + c));
    hf = rt_mix(hf, fb((a - b) / (c + 1.5f)));
    hf = rt_mix(hf, fb(__builtin_fmaf(a, b, c)));
    hf = rt_mix(hf, fb(__builtin_sqrtf(__builtin_fabsf(a))));
    double x = (double)a * 1e-3, y = (double)b * 3.0 + 0.125;
    hd = rt_mix(hd, cd(x * y - x / (y + 1e300 * 0.0 + 7.0)));
    hd = rt_mix(hd, cd(__builtin_fma(x, y, -x)));
    hd = rt_mix(hd, cd(__builtin_sqrt(x * x + y * y)));
    hd = rt_mix(hd, fb((float)(x * y)));  // double -> single rounding
    // Conversions in range for every type.
    int32_t ia = (int32_t)a;
    uint32_t ub = (uint32_t)__builtin_fabsf(b);
    hi = rt_mix(hi, (uint32_t)ia);
    hi = rt_mix(hi, ub);
    hi = rt_mix(hi, (uint32_t)(int32_t)y);
    hi = rt_mix(hi, fb((float)(int32_t)rnd()));
    hi = rt_mix(hi, fb((float)rnd()));
    hi = rt_mix(hi, cd((double)(int32_t)rnd()));
    hi = rt_mix(hi, cd((double)rnd()));
    hi = rt_mix(hi, (uint32_t)(int32_t)(a * 256.0f));  // fixed-point style
  }
  rt_printf("random f32    %x\n", hf);
  rt_printf("random f64    %x\n", hd);
  rt_printf("conversions   %x\n", hi);

  // Denormals: VFP is IEEE by default on Linux (no flush-to-zero).
  float tiny = fsel(0x00000400);
  uint32_t hden = 0;
  for (int i = 0; i < 40; ++i) {
    hden = rt_mix(hden, fb(tiny));
    hden = rt_mix(hden, fb(tiny * 0.75f));
    hden = rt_mix(hden, fb(tiny + fsel(0x00000003)));
    tiny = tiny * 1.37f;
  }
  rt_printf("denormals     %x\n", hden);

  // Game-style math: 4x4 matrix multiply, vector normalisation, Newton iteration.
  float m[16], n[16], r[16];
  for (int i = 0; i < 16; ++i) { m[i] = rndf() * 0.01f; n[i] = rndf() * 1e-6f; }  // stays finite
  for (int it = 0; it < 50; ++it) {
    for (int row = 0; row < 4; ++row)
      for (int col = 0; col < 4; ++col) {
        float s = 0;
        for (int k = 0; k < 4; ++k) s += m[row * 4 + k] * n[k * 4 + col];
        r[row * 4 + col] = s;
      }
    for (int i = 0; i < 16; ++i) m[i] = r[i] * 0.01f + m[i];
  }
  uint32_t hm = 0;
  for (int i = 0; i < 16; ++i) hm = rt_mix(hm, cf(m[i]));
  rt_printf("matrix        %x\n", hm);

  uint32_t hv = 0;
  for (int i = 0; i < 500; ++i) {
    float x = rndf(), y = rndf(), z = rndf();
    float len = __builtin_sqrtf(x * x + y * y + z * z);
    float inv = len > 0.0f ? 1.0f / len : 0.0f;
    hv = rt_mix(hv, fb(x * inv) ^ fb(y * inv) ^ fb(z * inv));
    double g = (double)__builtin_fabsf(x) + 1.0, s = g;
    for (int k = 0; k < 6; ++k) s = 0.5 * (s + g / s);  // sqrt by Newton
    hv = rt_mix(hv, cd(s));
    float mn = x < y ? x : y, mx = x > y ? x : y;
    hv = rt_mix(hv, fb(mn) ^ fb(mx));
  }
  rt_printf("vectors       %x\n", hv);
  return 0;
}
