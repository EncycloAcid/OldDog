// SPDX-License-Identifier: Apache-2.0
// NEON. Two halves:
//  1. Plain C loops of the sort image/audio code contains. At -O2 the guest
//     build auto-vectorises them into NEON; the host runs them as scalar code.
//  2. NEON intrinsics. The guest build calls the intrinsic; the host build runs
//     a plain-C reference written from the ARM documentation. Each intrinsic
//     prints its own line, so a mismatch names the instruction.
#include "tinyrt.h"

#ifdef OLDDOG_GUEST
#include <arm_neon.h>
#define NEON(...) __VA_ARGS__
#define REF(...)
#else
#define NEON(...)
#define REF(...) __VA_ARGS__
#endif

static uint32_t seed = 0x9e3779b9;
static uint32_t rnd(void) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }

// ---- result registry ------------------------------------------------------------
#define MAX_SLOTS 256
static uint32_t hashes[MAX_SLOTS];
static const char* names[MAX_SLOTS];
static int slot;
static void record(const char* name, const void* p, size_t n) {
  if (slot >= MAX_SLOTS) {
    rt_printf("too many results\n");
    return;
  }
  const uint8_t* b = (const uint8_t*)p;
  uint32_t h = hashes[slot];
  for (size_t i = 0; i < n; ++i) h = rt_mix(h, b[i]);
  hashes[slot] = h;
  names[slot] = name;
  ++slot;
}
#define R(name, arr) record(name, arr, sizeof(arr))

// ---- inputs -----------------------------------------------------------------------
static uint8_t A8[16], B8[16], C8[16];
static int8_t S8a[16], S8b[16];
static uint16_t A16[8], B16[8], C16[8];
static int16_t S16a[8], S16b[8], S16c[8], SH16[8];
static uint32_t A32[4], B32[4], C32[4];
static int32_t S32a[4], S32b[4];
static uint64_t A64[2], B64[2];
static int64_t SH64[2];
static float F[4], G[4], H[4];
static uint8_t BIG[64];

static uint32_t pick(uint32_t r) {
  static const uint32_t edge[] = {0, 1, 0x7f, 0x80, 0xff, 0x7fff, 0x8000, 0xffff, 0x7fffffff, 0x80000000, 0xffffffff};
  return (r & 3) == 0 ? edge[(r >> 2) % 11] : rnd();
}
static void fill(void) {
  for (int i = 0; i < 16; ++i) { A8[i] = (uint8_t)pick(rnd()); B8[i] = (uint8_t)pick(rnd()); C8[i] = (uint8_t)rnd(); S8a[i] = (int8_t)A8[i]; S8b[i] = (int8_t)B8[i]; }
  for (int i = 0; i < 8; ++i) {
    A16[i] = (uint16_t)pick(rnd()); B16[i] = (uint16_t)pick(rnd()); C16[i] = (uint16_t)rnd();
    S16a[i] = (int16_t)A16[i]; S16b[i] = (int16_t)B16[i]; S16c[i] = (int16_t)C16[i];
    SH16[i] = (int16_t)((int)(rnd() % 41) - 20);  // shift amounts -20..20
  }
  for (int i = 0; i < 4; ++i) { A32[i] = pick(rnd()); B32[i] = pick(rnd()); C32[i] = rnd(); S32a[i] = (int32_t)A32[i]; S32b[i] = (int32_t)B32[i]; }
  for (int i = 0; i < 2; ++i) { A64[i] = (uint64_t)pick(rnd()) << 32 | rnd(); B64[i] = (uint64_t)rnd() << 32 | pick(rnd()); SH64[i] = (int)(rnd() % 141) - 70; }
  for (int i = 0; i < 4; ++i) {
    F[i] = (float)(int32_t)rnd() / 16777216.0f;  // about [-128, 128)
    G[i] = (float)(int32_t)rnd() / 33554432.0f;
    H[i] = (float)(rnd() % 100000) / 64.0f + 1.0f;  // positive, for estimates
  }
  for (int i = 0; i < 64; ++i) BIG[i] = (uint8_t)rnd();
}

// ---- reference helpers ----------------------------------------------------------
static int64_t sat_s(int64_t v, int bits) { int64_t hi = ((int64_t)1 << (bits - 1)) - 1, lo = -hi - 1; return v > hi ? hi : v < lo ? lo : v; }
static uint64_t sat_u(int64_t v, int bits) { int64_t hi = bits == 32 ? 0xffffffffll : ((int64_t)1 << bits) - 1; return v < 0 ? 0 : v > hi ? (uint64_t)hi : (uint64_t)v; }
static int clz_n(uint32_t v, int bits) { int n = 0; for (int i = bits - 1; i >= 0 && !((v >> i) & 1); --i) ++n; return n; }
static int cls_n(uint32_t v, int bits) { int s = (v >> (bits - 1)) & 1, n = 0; for (int i = bits - 2; i >= 0 && (int)((v >> i) & 1) == s; --i) ++n; return n; }
static uint32_t polymul8(uint32_t a, uint32_t b) { uint32_t r = 0; for (int i = 0; i < 8; ++i) if ((b >> i) & 1) r ^= a << i; return r; }
static int16_t vshl16(int16_t v, int sh, int round, int saturate) {
  int64_t x = v;
  if (sh >= 0) {
    if (saturate) return (int16_t)sat_s(sh >= 32 ? (x ? (x < 0 ? -(1ll << 40) : (1ll << 40)) : 0) : x * ((int64_t)1 << sh), 16);
    return sh >= 16 ? 0 : (int16_t)(uint16_t)(x << sh);
  }
  int s = -sh;
  if (round) x += (int64_t)1 << (s - 1);
  return (int16_t)(x >> (s > 40 ? 40 : s));
}
static uint32_t f2u(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float u2f(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static uint64_t d2u(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }
static double u2d(uint64_t u) { double d; memcpy(&d, &u, 8); return d; }
static double ref_recip_est(double a) { int q = (int)(a * 512.0); double r = 1.0 / (((double)q + 0.5) / 512.0); int s = (int)(256.0 * r + 0.5); return (double)s / 256.0; }
static double ref_rsqrt_est(double a) {
  double r;
  if (a < 0.5) { int q = (int)(a * 512.0); r = 1.0 / __builtin_sqrt(((double)q + 0.5) / 512.0); }
  else { int q = (int)(a * 256.0); r = 1.0 / __builtin_sqrt(((double)q + 0.5) / 256.0); }
  int s = (int)(256.0 * r + 0.5);
  return (double)s / 256.0;
}
static float ref_recpe(float f) {  // positive normal inputs only
  uint32_t op = f2u(f), exp = (op >> 23) & 0xff;
  double e = ref_recip_est(u2d(0x3fe0000000000000ull | (uint64_t)(op & 0x7fffff) << 29));
  return u2f((253 - exp) << 23 | (uint32_t)((d2u(e) >> 29) & 0x7fffff));
}
static float ref_rsqrte(float f) {
  uint32_t op = f2u(f), exp = (op >> 23) & 0xff;
  uint64_t de = (exp & 1) ? 0x3fd0000000000000ull : 0x3fe0000000000000ull;
  double e = ref_rsqrt_est(u2d(de | (uint64_t)(op & 0x7fffff) << 29));
  return u2f(((380 - exp) / 2) << 23 | (uint32_t)((d2u(e) >> 29) & 0x7fffff));
}
static int32_t ref_f2s(float f) { return f >= 2147483648.0f ? 0x7fffffff : f < -2147483648.0f ? (int32_t)0x80000000 : (int32_t)f; }
static uint32_t ref_f2u(float f) { return f <= 0.0f ? 0 : f >= 4294967296.0f ? 0xffffffffu : (uint32_t)f; }

// ---- 1. auto-vectorised loops ----------------------------------------------------
static uint8_t img_a[1024], img_b[1024], img_out[1024], rgb[3 * 512], gray[512];
static int16_t pcm_a[512], pcm_b[512];
static int32_t acc32[512];

__attribute__((noinline)) static void loops(void) {
  for (int i = 0; i < 1024; ++i) { img_a[i] = (uint8_t)rnd(); img_b[i] = (uint8_t)rnd(); }
  for (int i = 0; i < 3 * 512; ++i) rgb[i] = (uint8_t)rnd();
  for (int i = 0; i < 512; ++i) { pcm_a[i] = (int16_t)rnd(); pcm_b[i] = (int16_t)rnd(); }

  for (int i = 0; i < 1024; ++i) { unsigned s = img_a[i] + img_b[i]; img_out[i] = s > 255 ? 255 : (uint8_t)s; }
  record("loop saturating add", img_out, sizeof img_out);
  for (int i = 0; i < 1024; ++i) img_out[i] = (uint8_t)((img_a[i] + img_b[i] + 1) >> 1);
  record("loop average", img_out, sizeof img_out);
  for (int i = 0; i < 1024; ++i) img_out[i] = img_a[i] > img_b[i] ? img_a[i] : img_b[i];
  record("loop max", img_out, sizeof img_out);
  for (int i = 0; i < 512; ++i) gray[i] = (uint8_t)((rgb[3 * i] * 77 + rgb[3 * i + 1] * 150 + rgb[3 * i + 2] * 29) >> 8);
  record("loop rgb to gray", gray, sizeof gray);
  for (int i = 0; i < 512; ++i) acc32[i] = (int32_t)pcm_a[i] * pcm_b[i] + (acc32[i] >> 1);
  record("loop widening mac", acc32, sizeof acc32);
  int32_t sum = 0;
  for (int i = 0; i < 512; ++i) sum += pcm_a[i] < 0 ? -pcm_a[i] : pcm_a[i];
  record("loop abs sum", &sum, sizeof sum);
  uint32_t sad = 0;
  for (int i = 0; i < 1024; ++i) sad += (uint32_t)(img_a[i] > img_b[i] ? img_a[i] - img_b[i] : img_b[i] - img_a[i]);
  record("loop sad", &sad, sizeof sad);
  for (int i = 0; i < 512; ++i) pcm_b[i] = (int16_t)(acc32[i] >> 8);
  record("loop narrow", pcm_b, sizeof pcm_b);
  uint32_t matches = 0;
  for (int i = 0; i < 1024; ++i) matches += (img_a[i] & 0xf0) == (img_b[i] & 0xf0);
  record("loop count", &matches, sizeof matches);
  for (int i = 0; i < 512; ++i) acc32[i] = (acc32[i] << 3) ^ (int32_t)((uint32_t)acc32[i] >> 7);
  record("loop shifts", acc32, sizeof acc32);
}

// ---- 2. intrinsics ---------------------------------------------------------------
static void t8(void) {
  uint8_t r[16];
  int8_t s[16];
  int i;
  (void)i;
  NEON(uint8x16_t a = vld1q_u8(A8), b = vld1q_u8(B8), c = vld1q_u8(C8); int8x16_t sa = vld1q_s8(S8a), sb = vld1q_s8(S8b);)
#define U8(name, neon, ref) NEON(vst1q_u8(r, neon);) REF(for (i = 0; i < 16; ++i) r[i] = (uint8_t)(ref);) R(name, r);
#define S8(name, neon, ref) NEON(vst1q_s8(s, neon);) REF(for (i = 0; i < 16; ++i) s[i] = (int8_t)(ref);) R(name, s);
  U8("vaddq_u8", vaddq_u8(a, b), A8[i] + B8[i])
  U8("vsubq_u8", vsubq_u8(a, b), A8[i] - B8[i])
  U8("vqaddq_u8", vqaddq_u8(a, b), sat_u(A8[i] + B8[i], 8))
  U8("vqsubq_u8", vqsubq_u8(a, b), sat_u(A8[i] - B8[i], 8))
  U8("vhaddq_u8", vhaddq_u8(a, b), (A8[i] + B8[i]) >> 1)
  U8("vrhaddq_u8", vrhaddq_u8(a, b), (A8[i] + B8[i] + 1) >> 1)
  U8("vhsubq_u8", vhsubq_u8(a, b), (A8[i] - B8[i]) >> 1)
  U8("vabdq_u8", vabdq_u8(a, b), A8[i] > B8[i] ? A8[i] - B8[i] : B8[i] - A8[i])
  U8("vabaq_u8", vabaq_u8(c, a, b), C8[i] + (A8[i] > B8[i] ? A8[i] - B8[i] : B8[i] - A8[i]))
  U8("vmaxq_u8", vmaxq_u8(a, b), A8[i] > B8[i] ? A8[i] : B8[i])
  U8("vminq_u8", vminq_u8(a, b), A8[i] < B8[i] ? A8[i] : B8[i])
  U8("vmulq_u8", vmulq_u8(a, b), A8[i] * B8[i])
  U8("vmlaq_u8", vmlaq_u8(c, a, b), C8[i] + A8[i] * B8[i])
  U8("vmulq_p8", vreinterpretq_u8_p8(vmulq_p8(vreinterpretq_p8_u8(a), vreinterpretq_p8_u8(b))), polymul8(A8[i], B8[i]))
  U8("vceqq_u8", vceqq_u8(a, b), A8[i] == B8[i] ? 0xff : 0)
  U8("vcgtq_s8", vcgtq_s8(sa, sb), S8a[i] > S8b[i] ? 0xff : 0)
  U8("vcgeq_u8", vcgeq_u8(a, b), A8[i] >= B8[i] ? 0xff : 0)
  U8("vtstq_u8", vtstq_u8(a, b), (A8[i] & B8[i]) ? 0xff : 0)
  U8("vbslq_u8", vbslq_u8(a, b, c), (A8[i] & B8[i]) | (~A8[i] & C8[i]))
  U8("vbicq_u8", vbicq_u8(a, b), A8[i] & ~B8[i])
  U8("vornq_u8", vornq_u8(a, b), A8[i] | ~B8[i])
  U8("vcntq_u8", vcntq_u8(a), __builtin_popcount(A8[i]))
  U8("vclzq_u8", vclzq_u8(a), clz_n(A8[i], 8))
  U8("vmvnq_u8", vmvnq_u8(a), ~A8[i])
  U8("vqshlq_n_u8 #3", vqshlq_n_u8(a, 3), sat_u(A8[i] * 8, 8))
  S8("vqaddq_s8", vqaddq_s8(sa, sb), sat_s(S8a[i] + S8b[i], 8))
  S8("vqsubq_s8", vqsubq_s8(sa, sb), sat_s(S8a[i] - S8b[i], 8))
  S8("vclsq_s8", vclsq_s8(sa), cls_n((uint8_t)S8a[i], 8))
  S8("vqabsq_s8", vqabsq_s8(sa), sat_s(S8a[i] < 0 ? -S8a[i] : S8a[i], 8))
  S8("vqnegq_s8", vqnegq_s8(sa), sat_s(-S8a[i], 8))
  S8("vabsq_s8", vabsq_s8(sa), S8a[i] < 0 ? -S8a[i] : S8a[i])
  S8("vnegq_s8", vnegq_s8(sa), -S8a[i])
  S8("vmaxq_s8", vmaxq_s8(sa, sb), S8a[i] > S8b[i] ? S8a[i] : S8b[i])
  S8("vrev64q_s8", vrev64q_s8(sa), S8a[(i & ~7) + 7 - (i & 7)])
  S8("vrev16q_s8", vrev16q_s8(sa), S8a[i ^ 1])
  S8("vextq_s8 #5", vextq_s8(sa, sb, 5), i + 5 < 16 ? S8a[i + 5] : S8b[i + 5 - 16])
#undef U8
#undef S8
}

static void t16(void) {
  int16_t r[8];
  uint16_t u[8];
  int i;
  (void)i;
  NEON(int16x8_t a = vld1q_s16(S16a), b = vld1q_s16(S16b), c = vld1q_s16(S16c), sh = vld1q_s16(SH16); uint16x8_t ua = vld1q_u16(A16), ub = vld1q_u16(B16);)
#define S16(name, neon, ref) NEON(vst1q_s16(r, neon);) REF(for (i = 0; i < 8; ++i) r[i] = (int16_t)(ref);) R(name, r);
#define U16(name, neon, ref) NEON(vst1q_u16(u, neon);) REF(for (i = 0; i < 8; ++i) u[i] = (uint16_t)(ref);) R(name, u);
  S16("vmulq_s16", vmulq_s16(a, b), S16a[i] * S16b[i])
  S16("vmlsq_s16", vmlsq_s16(c, a, b), S16c[i] - S16a[i] * S16b[i])
  S16("vqdmulhq_s16", vqdmulhq_s16(a, b), sat_s(((int64_t)2 * S16a[i] * S16b[i]) >> 16, 16))
  S16("vqrdmulhq_s16", vqrdmulhq_s16(a, b), sat_s(((int64_t)2 * S16a[i] * S16b[i] + (1 << 15)) >> 16, 16))
  S16("vshlq_s16", vshlq_s16(a, sh), vshl16(S16a[i], SH16[i], 0, 0))
  S16("vrshlq_s16", vrshlq_s16(a, sh), vshl16(S16a[i], SH16[i], 1, 0))
  S16("vqshlq_s16", vqshlq_s16(a, sh), vshl16(S16a[i], SH16[i], 0, 1))
  S16("vshrq_n_s16 #3", vshrq_n_s16(a, 3), S16a[i] >> 3)
  S16("vrshrq_n_s16 #3", vrshrq_n_s16(a, 3), (S16a[i] + 4) >> 3)
  S16("vsraq_n_s16 #5", vsraq_n_s16(c, a, 5), S16c[i] + (S16a[i] >> 5))
  S16("vshlq_n_s16 #4", vshlq_n_s16(a, 4), S16a[i] * 16)
  S16("vqshlq_n_s16 #4", vqshlq_n_s16(a, 4), sat_s((int64_t)S16a[i] * 16, 16))
  S16("vmulq_n_s16", vmulq_n_s16(a, 1234), S16a[i] * 1234)
  S16("vmlaq_lane_s16", vmlaq_lane_s16(c, a, vget_low_s16(b), 3), S16c[i] + S16a[i] * S16b[3])
  S16("vqdmulhq_n_s16", vqdmulhq_n_s16(a, -20000), sat_s(((int64_t)2 * S16a[i] * -20000) >> 16, 16))
  S16("vpaddq-like vpadd_s16", vcombine_s16(vpadd_s16(vget_low_s16(a), vget_high_s16(a)), vpmax_s16(vget_low_s16(b), vget_high_s16(b))),
      i < 4 ? S16a[2 * i] + S16a[2 * i + 1] : (S16b[2 * (i - 4)] > S16b[2 * (i - 4) + 1] ? S16b[2 * (i - 4)] : S16b[2 * (i - 4) + 1]))
  U16("vqshluq_n_s16 #2", vqshluq_n_s16(a, 2), sat_u((int64_t)S16a[i] * 4, 16))
  U16("vsliq_n_u16 #5", vsliq_n_u16(ua, ub, 5), (B16[i] << 5) | (A16[i] & 0x1f))
  U16("vsriq_n_u16 #5", vsriq_n_u16(ua, ub, 5), (B16[i] >> 5) | (A16[i] & 0xf800))
  U16("vrsraq_n_u16 #7", vrsraq_n_u16(ua, ub, 7), A16[i] + ((B16[i] + 64) >> 7))
  U16("vpaddlq_u8", vpaddlq_u8(vld1q_u8(A8)), A8[2 * i] + A8[2 * i + 1])
  U16("vpadalq_u8", vpadalq_u8(ua, vld1q_u8(B8)), A16[i] + B8[2 * i] + B8[2 * i + 1])
  U16("vrev32q_u16", vrev32q_u16(ua), A16[i ^ 1])
  U16("vrev64q_u16", vrev64q_u16(ua), A16[(i & ~3) + 3 - (i & 3)])
  U16("vclzq_u16", vclzq_u16(ua), clz_n(A16[i], 16))
  U16("vmovl_u8", vmovl_u8(vld1_u8(A8)), A8[i])
  U16("vshll_n_u8 #8", vshll_n_u8(vld1_u8(A8), 8), A8[i] << 8)
  U16("vaddl_u8", vaddl_u8(vld1_u8(A8), vld1_u8(B8)), A8[i] + B8[i])
  U16("vsubl_u8", vsubl_u8(vld1_u8(A8), vld1_u8(B8)), A8[i] - B8[i])
  U16("vaddw_u8", vaddw_u8(ua, vld1_u8(B8)), A16[i] + B8[i])
  U16("vabdl_u8", vabdl_u8(vld1_u8(A8), vld1_u8(B8)), A8[i] > B8[i] ? A8[i] - B8[i] : B8[i] - A8[i])
  U16("vabal_u8", vabal_u8(ua, vld1_u8(A8), vld1_u8(B8)), A16[i] + (A8[i] > B8[i] ? A8[i] - B8[i] : B8[i] - A8[i]))
  U16("vmull_u8", vmull_u8(vld1_u8(A8), vld1_u8(B8)), A8[i] * B8[i])
  U16("vmlal_u8", vmlal_u8(ua, vld1_u8(A8), vld1_u8(B8)), A16[i] + A8[i] * B8[i])
  U16("vmull_p8", vreinterpretq_u16_p16(vmull_p8(vld1_p8(A8), vld1_p8(B8))), polymul8(A8[i], B8[i]))
  U16("vzipq_u16 (lo)", vzipq_u16(ua, vld1q_u16(B16)).val[0], (i & 1) ? B16[i >> 1] : A16[i >> 1])
  U16("vuzpq_u16 (odd)", vuzpq_u16(ua, vld1q_u16(B16)).val[1], i < 4 ? A16[2 * i + 1] : B16[2 * (i - 4) + 1])
  U16("vdupq_n_u16", vdupq_n_u16(A16[5]), A16[5])
  U16("vdupq_lane_u16", vdupq_lane_u16(vget_high_u16(ub), 2), B16[6])
#undef S16
#undef U16
}

static void t32(void) {
  uint32_t u[4];
  int32_t s[4];
  uint16_t n16[4];
  int16_t s16[4];
  int i;
  (void)i;
  NEON(uint32x4_t a = vld1q_u32(A32), b = vld1q_u32(B32), c = vld1q_u32(C32); int32x4_t sa = vld1q_s32(S32a), sb = vld1q_s32(S32b);)
#define U32(name, neon, ref) NEON(vst1q_u32(u, neon);) REF(for (i = 0; i < 4; ++i) u[i] = (uint32_t)(ref);) R(name, u);
#define S32(name, neon, ref) NEON(vst1q_s32(s, neon);) REF(for (i = 0; i < 4; ++i) s[i] = (int32_t)(ref);) R(name, s);
#define N16(name, neon, ref) NEON(vst1_u16(n16, neon);) REF(for (i = 0; i < 4; ++i) n16[i] = (uint16_t)(ref);) R(name, n16);
#define SN16(name, neon, ref) NEON(vst1_s16(s16, neon);) REF(for (i = 0; i < 4; ++i) s16[i] = (int16_t)(ref);) R(name, s16);
  U32("vmlaq_u32", vmlaq_u32(c, a, b), C32[i] + A32[i] * B32[i])
  U32("vqaddq_u32", vqaddq_u32(a, b), sat_u((int64_t)A32[i] + B32[i], 32))
  S32("vqsubq_s32", vqsubq_s32(sa, sb), sat_s((int64_t)S32a[i] - S32b[i], 32))
  S32("vqdmulhq_s32", vqdmulhq_s32(sa, sb), (S32a[i] == INT32_MIN && S32b[i] == INT32_MIN) ? INT32_MAX : (int32_t)(((int64_t)S32a[i] * S32b[i] * 2) >> 32))
  U32("vclzq_u32", vclzq_u32(a), clz_n(A32[i], 32))
  S32("vclsq_s32", vclsq_s32(sa), cls_n(A32[i], 32))
  U32("vshrq_n_u32 #31", vshrq_n_u32(a, 31), A32[i] >> 31)
  S32("vrshrq_n_s32 #9", vrshrq_n_s32(sa, 9), (int32_t)(((int64_t)S32a[i] + 256) >> 9))
  U32("vtrnq_u32 (a)", vtrnq_u32(a, b).val[0], (i & 1) ? B32[i - 1] : A32[i])
  U32("vtrnq_u32 (b)", vtrnq_u32(a, b).val[1], (i & 1) ? B32[i] : A32[i + 1])
  U32("vmovl_u16", vmovl_u16(vld1_u16(A16)), A16[i])
  S32("vmull_s16", vmull_s16(vld1_s16(S16a), vld1_s16(S16b)), (int32_t)S16a[i] * S16b[i])
  S32("vmlal_s16", vmlal_s16(sa, vld1_s16(S16a), vld1_s16(S16b)), (int32_t)((uint32_t)S32a[i] + (uint32_t)((int32_t)S16a[i] * S16b[i])))
  S32("vqdmull_s16", vqdmull_s16(vld1_s16(S16a), vld1_s16(S16b)), sat_s((int64_t)2 * S16a[i] * S16b[i], 32))
  S32("vqdmlal_s16", vqdmlal_s16(sa, vld1_s16(S16a), vld1_s16(S16b)), sat_s((int64_t)S32a[i] + sat_s((int64_t)2 * S16a[i] * S16b[i], 32), 32))
  S32("vmull_lane_s16", vmull_lane_s16(vld1_s16(S16a), vld1_s16(S16b), 2), (int32_t)S16a[i] * S16b[2])
  U32("vrecpeq_u32", vrecpeq_u32(a), (A32[i] >> 31) ? 0x80000000u | (uint32_t)((d2u(ref_recip_est(u2d(0x3fe0000000000000ull | (uint64_t)(A32[i] & 0x7fffffff) << 21))) >> 21) & 0x7fffffff) : 0xffffffffu)
  N16("vmovn_u32", vmovn_u32(a), A32[i])
  N16("vshrn_n_u32 #8", vshrn_n_u32(a, 8), A32[i] >> 8)
  N16("vrshrn_n_u32 #8", vrshrn_n_u32(a, 8), ((uint64_t)A32[i] + 128) >> 8)
  N16("vqmovn_u32", vqmovn_u32(a), sat_u(A32[i], 16))
  N16("vqmovun_s32", vqmovun_s32(sa), sat_u(S32a[i], 16))
  N16("vqshrun_n_s32 #4", vqshrun_n_s32(sa, 4), sat_u(S32a[i] >> 4, 16))
  N16("vaddhn_u32", vaddhn_u32(a, b), (A32[i] + B32[i]) >> 16)
  N16("vraddhn_u32", vraddhn_u32(a, b), (A32[i] + B32[i] + 0x8000u) >> 16)
  N16("vsubhn_u32", vsubhn_u32(a, b), (A32[i] - B32[i]) >> 16)
  SN16("vqmovn_s32", vqmovn_s32(sa), sat_s(S32a[i], 16))
  SN16("vqrshrn_n_s32 #3", vqrshrn_n_s32(sa, 3), sat_s(((int64_t)S32a[i] + 4) >> 3, 16))
#undef U32
#undef S32
#undef N16
#undef SN16
}

static void t64(void) {
  uint64_t u[2];
  int64_t s[2];
  int i;
  (void)i;
  NEON(uint64x2_t a = vld1q_u64(A64), b = vld1q_u64(B64);)
#define U64(name, neon, ref) NEON(vst1q_u64(u, neon);) REF(for (i = 0; i < 2; ++i) u[i] = (uint64_t)(ref);) R(name, u);
#define S64(name, neon, ref) NEON(vst1q_s64(s, neon);) REF(for (i = 0; i < 2; ++i) s[i] = (int64_t)(ref);) R(name, s);
  U64("vaddq_u64", vaddq_u64(a, b), A64[i] + B64[i])
  U64("vsubq_u64", vsubq_u64(a, b), A64[i] - B64[i])
  U64("vshrq_n_u64 #33", vshrq_n_u64(a, 33), A64[i] >> 33)
  U64("vshlq_n_u64 #17", vshlq_n_u64(a, 17), A64[i] << 17)
  U64("vshlq_u64", vshlq_u64(a, vld1q_s64(SH64)), SH64[i] >= 64 || SH64[i] <= -64 ? 0 : SH64[i] >= 0 ? A64[i] << SH64[i] : A64[i] >> -SH64[i])
  U64("vqaddq_u64", vqaddq_u64(a, b), A64[i] + B64[i] < A64[i] ? ~0ull : A64[i] + B64[i])
  U64("vmull_u32", vmull_u32(vld1_u32(A32), vld1_u32(B32)), (uint64_t)A32[i] * B32[i])
  S64("vmull_s32", vmull_s32(vld1_s32(S32a), vld1_s32(S32b)), (int64_t)S32a[i] * S32b[i])
  U64("vmlal_u32", vmlal_u32(a, vld1_u32(A32), vld1_u32(B32)), A64[i] + (uint64_t)A32[i] * B32[i])
  U64("vpaddlq_u32", vpaddlq_u32(vld1q_u32(A32)), (uint64_t)A32[2 * i] + A32[2 * i + 1])
  U64("veorq/vbslq_u64", vbslq_u64(a, b, veorq_u64(a, b)), (A64[i] & B64[i]) | (~A64[i] & (A64[i] ^ B64[i])))
#undef U64
#undef S64
}

static void tfloat(void) {
  float r[4];
  uint32_t m[4];
  int32_t s[4];
  int i;
  (void)i;
  NEON(float32x4_t a = vld1q_f32(F), b = vld1q_f32(G), c = vld1q_f32(H);)
#define FL(name, neon, ref) NEON(vst1q_f32(r, neon);) REF(for (i = 0; i < 4; ++i) r[i] = (float)(ref);) R(name, r);
#define MK(name, neon, ref) NEON(vst1q_u32(m, neon);) REF(for (i = 0; i < 4; ++i) m[i] = (ref) ? 0xffffffffu : 0;) R(name, m);
#define SI(name, neon, ref) NEON(vst1q_s32(s, neon);) REF(for (i = 0; i < 4; ++i) s[i] = (int32_t)(ref);) R(name, s);
  FL("vaddq_f32", vaddq_f32(a, b), F[i] + G[i])
  FL("vsubq_f32", vsubq_f32(a, b), F[i] - G[i])
  FL("vmulq_f32", vmulq_f32(a, b), F[i] * G[i])
  FL("vmlaq_f32", vmlaq_f32(c, a, b), H[i] + (float)(F[i] * G[i]))
  FL("vmlsq_f32", vmlsq_f32(c, a, b), H[i] - (float)(F[i] * G[i]))
  FL("vfmaq_f32", vfmaq_f32(c, a, b), __builtin_fmaf(F[i], G[i], H[i]))
  FL("vabdq_f32", vabdq_f32(a, b), __builtin_fabsf(F[i] - G[i]))
  FL("vmaxq_f32", vmaxq_f32(a, b), F[i] > G[i] ? F[i] : G[i])
  FL("vminq_f32", vminq_f32(a, b), F[i] < G[i] ? F[i] : G[i])
  FL("vabsq_f32", vabsq_f32(a), __builtin_fabsf(F[i]))
  FL("vnegq_f32", vnegq_f32(a), -F[i])
  FL("vmulq_n_f32", vmulq_n_f32(a, 0.37f), F[i] * 0.37f)
  FL("vmlaq_lane_f32", vmlaq_lane_f32(c, a, vget_high_f32(b), 1), H[i] + (float)(F[i] * G[3]))
  FL("vpadd/vpmax_f32", vcombine_f32(vpadd_f32(vget_low_f32(a), vget_high_f32(a)), vpmax_f32(vget_low_f32(b), vget_high_f32(b))),
     i == 0 ? F[0] + F[1] : i == 1 ? F[2] + F[3] : i == 2 ? (G[0] > G[1] ? G[0] : G[1]) : (G[2] > G[3] ? G[2] : G[3]))
  FL("vrecpeq_f32", vrecpeq_f32(c), ref_recpe(H[i]))
  FL("vrsqrteq_f32", vrsqrteq_f32(c), ref_rsqrte(H[i]))
  FL("vrecpsq_f32", vrecpsq_f32(a, b), 2.0f - (float)(F[i] * G[i]))
  FL("vrsqrtsq_f32", vrsqrtsq_f32(a, b), (3.0f - (float)(F[i] * G[i])) / 2.0f)
  FL("newton reciprocal", vmulq_f32(vrecpsq_f32(c, vrecpeq_f32(c)), vrecpeq_f32(c)), (2.0f - (float)(H[i] * ref_recpe(H[i]))) * ref_recpe(H[i]))
  FL("vcvtq_f32_s32", vcvtq_f32_s32(vld1q_s32(S32a)), (float)S32a[i])
  FL("vcvtq_f32_u32", vcvtq_f32_u32(vld1q_u32(A32)), (float)A32[i])
  FL("vcvtq_n_f32_s32 #8", vcvtq_n_f32_s32(vld1q_s32(S32a), 8), (float)((double)S32a[i] / 256.0))
  SI("vcvtq_s32_f32", vcvtq_s32_f32(vmulq_n_f32(a, 1e8f)), ref_f2s(F[i] * 1e8f))
  SI("vcvtq_u32_f32", vreinterpretq_s32_u32(vcvtq_u32_f32(vmulq_n_f32(a, 1e8f))), ref_f2u(F[i] * 1e8f))
  SI("vcvtq_n_s32_f32 #8", vcvtq_n_s32_f32(a, 8), ref_f2s(F[i] * 256.0f))
  MK("vcgeq_f32", vcgeq_f32(a, b), F[i] >= G[i])
  MK("vcltq_f32", vcltq_f32(a, b), F[i] < G[i])
  MK("vceqq_f32", vceqq_f32(a, vrev64q_f32(a)), F[i] == F[i ^ 1])
  MK("vcagtq_f32", vcagtq_f32(a, b), __builtin_fabsf(F[i]) > __builtin_fabsf(G[i]))
  MK("vcgtzq-like vcgtq_f32 0", vcgtq_f32(a, vdupq_n_f32(0.0f)), F[i] > 0.0f)
#undef FL
#undef MK
#undef SI
}

static void tmem(void) {
  uint8_t r8[64];
  uint16_t r16[24];
  uint32_t r32[8];
  int i;
  (void)i;
  // vld2/vst2: de-interleave then re-interleave with the halves swapped
  NEON(uint8x16x2_t v2 = vld2q_u8(BIG); uint8x16x2_t w2 = {{v2.val[1], v2.val[0]}}; vst2q_u8(r8, w2);)
  REF(for (i = 0; i < 16; ++i) { r8[2 * i] = BIG[2 * i + 1]; r8[2 * i + 1] = BIG[2 * i]; } for (i = 32; i < 64; ++i) r8[i] = 0;)
  NEON(for (i = 32; i < 64; ++i) r8[i] = 0;)
  R("vld2q_u8/vst2q_u8", r8);
  // vld3: planar sums of RGB triplets
  NEON(uint8x8x3_t v3 = vld3_u8(BIG); vst1_u8(r8, vadd_u8(vadd_u8(v3.val[0], v3.val[1]), v3.val[2]));)
  REF(for (i = 0; i < 8; ++i) r8[i] = (uint8_t)(BIG[3 * i] + BIG[3 * i + 1] + BIG[3 * i + 2]);)
  record("vld3_u8", r8, 8);
  // vld4 / vst4 round trip with a rotation of the planes
  NEON(uint8x8x4_t v4 = vld4_u8(BIG); uint8x8x4_t w4 = {{v4.val[3], v4.val[0], v4.val[1], v4.val[2]}}; vst4_u8(r8, w4);)
  REF(for (i = 0; i < 8; ++i) { r8[4 * i] = BIG[4 * i + 3]; r8[4 * i + 1] = BIG[4 * i]; r8[4 * i + 2] = BIG[4 * i + 1]; r8[4 * i + 3] = BIG[4 * i + 2]; })
  record("vld4_u8/vst4_u8", r8, 32);
  // vld3 of 16-bit lanes
  NEON(uint16x4x3_t h3 = vld3_u16((const uint16_t*)BIG); vst1_u16(r16, h3.val[0]); vst1_u16(r16 + 4, h3.val[1]); vst1_u16(r16 + 8, h3.val[2]);)
  REF(for (i = 0; i < 4; ++i) { uint16_t t[3]; for (int k = 0; k < 3; ++k) memcpy(&t[k], BIG + 6 * i + 2 * k, 2); r16[i] = t[0]; r16[4 + i] = t[1]; r16[8 + i] = t[2]; })
  record("vld3_u16", r16, 24);
  // single lane and all-lanes forms
  NEON(uint16x8_t l = vld1q_lane_u16((const uint16_t*)(BIG + 10), vld1q_u16(A16), 5); vst1q_u16(r16, l);)
  REF(for (i = 0; i < 8; ++i) r16[i] = A16[i]; memcpy(&r16[5], BIG + 10, 2);)
  record("vld1q_lane_u16", r16, 16);
  NEON(vst1q_u32(r32, vld1q_dup_u32((const uint32_t*)(BIG + 20)));)
  REF(for (i = 0; i < 4; ++i) memcpy(&r32[i], BIG + 20, 4);)
  record("vld1q_dup_u32", r32, 16);
  NEON(for (i = 0; i < 4; ++i) r32[i] = 0; vst1q_lane_u32(r32 + 2, vld1q_u32(B32), 3);)
  REF(for (i = 0; i < 4; ++i) r32[i] = 0; r32[2] = B32[3];)
  record("vst1q_lane_u32", r32, 16);
  // table lookups
  NEON(uint8x8x2_t tab = {{vld1_u8(BIG), vld1_u8(BIG + 8)}}; uint8x8_t idx = vand_u8(vld1_u8(A8), vdup_n_u8(0x1f)); vst1_u8(r8, vtbl2_u8(tab, idx)); vst1_u8(r8 + 8, vtbx2_u8(vld1_u8(C8), tab, idx));)
  REF(for (i = 0; i < 8; ++i) { int k = A8[i] & 0x1f; r8[i] = k < 16 ? BIG[k] : 0; r8[8 + i] = k < 16 ? BIG[k] : C8[i]; })
  record("vtbl2_u8/vtbx2_u8", r8, 16);
}

int main(int argc, char** argv) {
  (void)argc;
  (void)argv;
  int nslots = 0;
  loops();
  nslots = slot;
  for (int round = 0; round < 64; ++round) {
    fill();
    slot = nslots;
    t8();
    t16();
    t32();
    t64();
    tfloat();
    tmem();
  }
  for (int i = 0; i < slot; ++i) rt_printf("%x  %s\n", hashes[i], names[i]);
  return 0;
}
