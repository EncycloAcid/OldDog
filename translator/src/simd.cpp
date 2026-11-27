// SPDX-License-Identifier: Apache-2.0
//
// VFPv4 + Advanced SIMD (NEON) for ARMv7-A, following the ARM Architecture
// Reference Manual (ARMv7-A/R) chapters A7 (Advanced SIMD and VFP encodings)
// and A2.7 (floating-point semantics).
//
// Host float/double arithmetic does the rounding. ARM-specific behaviour is
// applied around it explicitly, so results don't depend on the host CPU:
//   * NaN propagation (FPProcessNaNs): signalling NaNs win over quiet ones,
//     then operand order; invalid operations produce the ARM default NaN
//     (positive 0x7fc00000, where x86 gives a negative one).
//   * FPSCR.FZ / FPSCR.DN, and NEON's "standard FPSCR" which always flushes
//     denormals to zero and returns the default NaN.
//   * Saturating float-to-integer conversion (NaN converts to 0).
//   * NEON's 8-bit reciprocal and reciprocal-square-root estimates.
// Floating-point exception flags (FPSCR bits 4:0, 7) are not tracked yet.

#include "simd.h"

#include <cfenv>
#include <cmath>
#include <cstring>
#include <initializer_list>

namespace olddog {
namespace {

inline uint32_t bits(uint32_t v, int hi, int lo) { return (v >> lo) & ((2u << (hi - lo)) - 1); }
inline bool bit(uint32_t v, int b) { return (v >> b) & 1; }

constexpr SimdResult kOk{SimdStatus::kOk, nullptr};
inline SimdResult undef(const char* what) { return {SimdStatus::kUndefined, what}; }
inline SimdResult unsupp(const char* what) { return {SimdStatus::kUnsupported, what}; }

constexpr uint32_t kFpscrQC = 1u << 27, kFpscrDN = 1u << 25, kFpscrFZ = 1u << 24;

// ---- floating-point primitives ----------------------------------------------

inline uint32_t f2u(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }
inline float u2f(uint32_t u) { float f; std::memcpy(&f, &u, 4); return f; }
inline uint64_t d2u(double d) { uint64_t u; std::memcpy(&u, &d, 8); return u; }
inline double u2d(uint64_t u) { double d; std::memcpy(&d, &u, 8); return d; }

template <typename T> struct FP;
template <> struct FP<float> {
  using U = uint32_t;
  static constexpr U kSign = 0x80000000u, kExp = 0x7f800000u, kFrac = 0x007fffffu, kQuiet = 0x00400000u;
  static constexpr U kDefaultNaN = 0x7fc00000u;
  static U bits(float f) { return f2u(f); }
  static float from(U u) { return u2f(u); }
};
template <> struct FP<double> {
  using U = uint64_t;
  static constexpr U kSign = 1ull << 63, kExp = 0x7ffull << 52, kFrac = (1ull << 52) - 1, kQuiet = 1ull << 51;
  static constexpr U kDefaultNaN = 0x7ff8000000000000ull;
  static U bits(double d) { return d2u(d); }
  static double from(U u) { return u2d(u); }
};

template <typename T> bool is_nan(T v) {
  auto u = FP<T>::bits(v);
  return (u & FP<T>::kExp) == FP<T>::kExp && (u & FP<T>::kFrac);
}
template <typename T> bool is_snan(T v) { return is_nan(v) && !(FP<T>::bits(v) & FP<T>::kQuiet); }
template <typename T> bool is_qnan(T v) { return is_nan(v) && (FP<T>::bits(v) & FP<T>::kQuiet); }
template <typename T> bool is_inf(T v) { return (FP<T>::bits(v) & ~FP<T>::kSign) == FP<T>::kExp; }
template <typename T> bool is_zero(T v) { return (FP<T>::bits(v) & ~FP<T>::kSign) == 0; }
template <typename T> T quiet(T v) { return FP<T>::from(FP<T>::bits(v) | FP<T>::kQuiet); }
template <typename T> T default_nan() { return FP<T>::from(FP<T>::kDefaultNaN); }
template <typename T> T neg(T v) { return FP<T>::from(FP<T>::bits(v) ^ FP<T>::kSign); }
template <typename T> T fabs_(T v) { return FP<T>::from(FP<T>::bits(v) & ~FP<T>::kSign); }
template <typename T> T flush(T v) {  // denormal -> signed zero
  auto u = FP<T>::bits(v);
  if ((u & FP<T>::kExp) == 0 && (u & FP<T>::kFrac)) return FP<T>::from(u & FP<T>::kSign);
  return v;
}

struct FPMode {
  bool fz, dn;
  int rmode;  // 0 nearest, 1 towards +inf, 2 towards -inf, 3 towards zero
};
FPMode vfp_mode(const Cpu& c) { return {bool(c.fpscr & kFpscrFZ), bool(c.fpscr & kFpscrDN), int(bits(c.fpscr, 23, 22))}; }
constexpr FPMode kNeonMode{true, true, 0};  // Advanced SIMD always uses the "standard FPSCR value"

// Switches the host rounding mode for one operation when the guest asks for
// anything other than round-to-nearest. (Built with -frounding-math.)
struct RoundScope {
  int old = 0;
  bool active = false;
  explicit RoundScope(int rmode) {
    if (rmode == 0) return;
    static const int kHost[4] = {FE_TONEAREST, FE_UPWARD, FE_DOWNWARD, FE_TOWARDZERO};
    old = std::fegetround();
    std::fesetround(kHost[rmode]);
    active = true;
  }
  ~RoundScope() {
    if (active) std::fesetround(old);
  }
};

// FPProcessNaNs: true if an operand is a NaN; *out is the ARM-mandated result.
template <typename T> bool process_nans(const FPMode& m, std::initializer_list<T> ops, T* out) {
  bool have_q = false;
  T first_q{};
  for (T v : ops) {
    if (is_snan(v)) {
      *out = m.dn ? default_nan<T>() : quiet(v);
      return true;
    }
    if (!have_q && is_nan(v)) {
      have_q = true;
      first_q = v;
    }
  }
  if (have_q) *out = m.dn ? default_nan<T>() : first_q;
  return have_q;
}

template <typename T> T finish(const FPMode& m, T r) {
  if (is_nan(r)) return default_nan<T>();  // invalid operation: inf-inf, 0*inf, ...
  return m.fz ? flush(r) : r;
}

enum class Op2 { kAdd, kSub, kMul, kDiv };
template <typename T> T fp_arith(const FPMode& m, Op2 op, T a, T b) {
  if (m.fz) { a = flush(a); b = flush(b); }
  T r;
  if (process_nans(m, {a, b}, &r)) return r;
  {
    RoundScope rs(m.rmode);
    volatile T va = a, vb = b;  // keep the operation inside the rounding scope
    switch (op) {
      case Op2::kAdd: r = va + vb; break;
      case Op2::kSub: r = va - vb; break;
      case Op2::kMul: r = va * vb; break;
      default: r = va / vb; break;
    }
  }
  return finish(m, r);
}
template <typename T> T fp_add(const FPMode& m, T a, T b) { return fp_arith(m, Op2::kAdd, a, b); }
template <typename T> T fp_sub(const FPMode& m, T a, T b) { return fp_arith(m, Op2::kSub, a, b); }
template <typename T> T fp_mul(const FPMode& m, T a, T b) { return fp_arith(m, Op2::kMul, a, b); }
template <typename T> T fp_div(const FPMode& m, T a, T b) { return fp_arith(m, Op2::kDiv, a, b); }

// FPMulAdd: addend + x*y with a single rounding.
template <typename T> T fp_muladd(const FPMode& m, T addend, T x, T y) {
  if (m.fz) { addend = flush(addend); x = flush(x); y = flush(y); }
  T r;
  bool nan = process_nans(m, {addend, x, y}, &r);
  if (is_qnan(addend) && ((is_inf(x) && is_zero(y)) || (is_zero(x) && is_inf(y)))) return default_nan<T>();
  if (nan) return r;
  {
    RoundScope rs(m.rmode);
    volatile T va = addend, vx = x, vy = y;
    r = std::fma(vx, vy, va);
  }
  return finish(m, r);
}

template <typename T> T fp_sqrt(const FPMode& m, T a) {
  if (m.fz) a = flush(a);
  T r;
  if (process_nans(m, {a}, &r)) return r;
  if (!is_zero(a) && (FP<T>::bits(a) & FP<T>::kSign)) return default_nan<T>();
  {
    RoundScope rs(m.rmode);
    volatile T va = a;
    r = std::sqrt(va);
  }
  return finish(m, r);
}

// FPMax / FPMin: NaNs propagate; max(+0, -0) = +0, min(+0, -0) = -0.
template <typename T> T fp_maxmin(const FPMode& m, T a, T b, bool is_max) {
  if (m.fz) { a = flush(a); b = flush(b); }
  T r;
  if (process_nans(m, {a, b}, &r)) return r;
  if (is_zero(a) && is_zero(b)) {
    bool a_neg = FP<T>::bits(a) & FP<T>::kSign;
    return (is_max ? !a_neg : a_neg) ? a : b;
  }
  r = is_max ? (a > b ? a : b) : (a < b ? a : b);
  return m.fz ? flush(r) : r;
}

// FPCompare -> NZCV nibble.
template <typename T> uint32_t fp_compare(const FPMode& m, T a, T b) {
  if (m.fz) { a = flush(a); b = flush(b); }
  if (is_nan(a) || is_nan(b)) return 0x3;
  if (a == b) return 0x6;
  if (a < b) return 0x8;
  return 0x2;
}

// FPToFixed: float -> (u)int with `fbits` fraction bits, saturating to `size` bits.
template <typename T>
uint64_t fp_to_fixed(const FPMode& m, T v, int fbits, bool is_unsigned, int size, int rmode, bool* saturated) {
  if (m.fz) v = flush(v);
  if (is_nan(v)) return 0;
  double x = std::ldexp(double(v), fbits);
  switch (rmode) {
    case 0: x = std::nearbyint(x); break;  // host runs round-to-nearest-even here
    case 1: x = std::ceil(x); break;
    case 2: x = std::floor(x); break;
    default: x = std::trunc(x); break;
  }
  const double hi = is_unsigned ? std::ldexp(1.0, size) - 1 : std::ldexp(1.0, size - 1) - 1;
  const double lo = is_unsigned ? 0.0 : -std::ldexp(1.0, size - 1);
  if (x > hi) { *saturated = true; x = hi; }
  if (x < lo) { *saturated = true; x = lo; }
  const uint64_t mask = size == 64 ? ~0ull : (1ull << size) - 1;
  return uint64_t(int64_t(x)) & mask;
}
// FixedToFP: (u)int with `fbits` fraction bits -> float, one rounding.
template <typename T> T fixed_to_fp(const FPMode& m, uint64_t v, int size, int fbits, bool is_unsigned, int rmode) {
  const uint64_t mask = size == 64 ? ~0ull : (1ull << size) - 1;
  v &= mask;
  long double x;
  if (is_unsigned) {
    x = (long double)v;
  } else {
    int64_t s = size == 64 ? int64_t(v) : int64_t(v << (64 - size)) >> (64 - size);
    x = (long double)s;
  }
  x = std::ldexp(x, -fbits);  // exact
  T r;
  {
    RoundScope rs(rmode);
    volatile long double vx = x;
    r = T(vx);
  }
  return m.fz ? flush(r) : r;
}

// Conversions between single and double keep NaN payload bits, like ARM's FPConvert.
float fp_d2s(const FPMode& m, double d) {
  if (m.fz) d = flush(d);
  if (is_nan(d)) {
    if (m.dn) return default_nan<float>();
    uint64_t u = d2u(d);
    return u2f(uint32_t(u >> 63) << 31 | 0x7fc00000u | uint32_t((u >> 29) & 0x3fffff));
  }
  float r;
  {
    RoundScope rs(m.rmode);
    volatile double vd = d;
    r = float(vd);
  }
  return m.fz ? flush(r) : r;
}
double fp_s2d(const FPMode& m, float f) {
  if (m.fz) f = flush(f);
  if (is_nan(f)) {
    if (m.dn) return default_nan<double>();
    uint32_t u = f2u(f);
    return u2d(uint64_t(u >> 31) << 63 | 0x7ff8000000000000ull | (uint64_t(u & 0x3fffff) << 29));
  }
  return double(f);
}

// IEEE half precision (FPSCR.AHP = 0), round to nearest even.
float half_to_float(const FPMode& m, uint32_t h) {
  const uint32_t sign = (h >> 15) & 1, exp = (h >> 10) & 0x1f, frac = h & 0x3ff;
  float r;
  if (exp == 0x1f) {
    if (!frac) return u2f(sign << 31 | 0x7f800000u);
    if (m.dn) return default_nan<float>();
    return u2f(sign << 31 | 0x7fc00000u | frac << 13);
  }
  if (exp == 0)
    r = std::ldexp(float(frac), -24);
  else
    r = u2f((exp + 112) << 23 | frac << 13);
  return sign ? -r : r;
}
uint32_t float_to_half(const FPMode& m, float f) {
  if (m.fz) f = flush(f);
  const uint32_t u = f2u(f), sign = (u >> 31) << 15;
  if (is_nan(f)) return m.dn ? 0x7e00 : sign | 0x7e00 | ((u >> 13) & 0x1ff);
  const float a = std::fabs(f);
  if (a >= 65520.0f) return sign | 0x7c00;  // rounds to infinity
  if (a < std::ldexp(1.0f, -14)) {          // half denormal (or zero)
    uint32_t q = uint32_t(std::nearbyint(double(a) * 16777216.0));  // units of 2^-24
    return sign | q;  // q == 0x400 is exactly the smallest normal: still correct bits
  }
  int e;
  double mant = std::frexp(double(a), &e);  // a = mant * 2^e, mant in [0.5, 1)
  uint32_t q = uint32_t(std::nearbyint(mant * 2048.0));  // 11 significant bits
  if (q == 2048) { q = 1024; ++e; }
  uint32_t he = uint32_t(e + 14);
  if (he >= 31) return sign | 0x7c00;
  return sign | he << 10 | (q & 0x3ff);
}

// ---- NEON estimates (ARMv7 RecipEstimate / RecipSqrtEstimate) ----------------

double recip_estimate(double a) {  // 0.5 <= a < 1.0
  int q = int(a * 512.0);
  double r = 1.0 / ((double(q) + 0.5) / 512.0);
  int s = int(256.0 * r + 0.5);
  return double(s) / 256.0;
}
double recip_sqrt_estimate(double a) {  // 0.25 <= a < 1.0
  double r;
  if (a < 0.5) {
    int q = int(a * 512.0);
    r = 1.0 / std::sqrt((double(q) + 0.5) / 512.0);
  } else {
    int q = int(a * 256.0);
    r = 1.0 / std::sqrt((double(q) + 0.5) / 256.0);
  }
  int s = int(256.0 * r + 0.5);
  return double(s) / 256.0;
}
uint32_t recpe_f32(uint32_t op) {
  float f = flush(u2f(op));
  if (is_nan(f)) return FP<float>::kDefaultNaN;
  const uint32_t sign = op & 0x80000000u;
  if (is_inf(f)) return sign;
  if (is_zero(f)) return sign | 0x7f800000u;
  const uint32_t exp = (op >> 23) & 0xff;
  if (exp >= 253) return sign;  // result would underflow
  double est = recip_estimate(u2d(0x3fe0000000000000ull | uint64_t(op & 0x7fffff) << 29));
  return sign | (253 - exp) << 23 | uint32_t((d2u(est) >> 29) & 0x7fffff);
}
uint32_t rsqrte_f32(uint32_t op) {
  float f = flush(u2f(op));
  if (is_nan(f)) return FP<float>::kDefaultNaN;
  if (is_zero(f)) return (op & 0x80000000u) | 0x7f800000u;
  if (op & 0x80000000u) return FP<float>::kDefaultNaN;
  if (is_inf(f)) return 0;
  const uint32_t exp = (op >> 23) & 0xff;
  const uint64_t dp_exp = (exp & 1) ? 0x3fd0000000000000ull : 0x3fe0000000000000ull;
  double est = recip_sqrt_estimate(u2d(dp_exp | uint64_t(op & 0x7fffff) << 29));
  return ((380 - exp) / 2) << 23 | uint32_t((d2u(est) >> 29) & 0x7fffff);
}
uint32_t recpe_u32(uint32_t op) {
  if (!(op >> 31)) return 0xffffffffu;
  double est = recip_estimate(u2d(0x3fe0000000000000ull | uint64_t(op & 0x7fffffff) << 21));
  return 0x80000000u | uint32_t((d2u(est) >> 21) & 0x7fffffff);
}
uint32_t rsqrte_u32(uint32_t op) {
  if (!(op >> 30)) return 0xffffffffu;
  uint64_t dp = (op >> 31) ? 0x3fe0000000000000ull | uint64_t(op & 0x7fffffff) << 21
                           : 0x3fd0000000000000ull | uint64_t(op & 0x3fffffff) << 22;
  double est = recip_sqrt_estimate(u2d(dp));
  return 0x80000000u | uint32_t((d2u(est) >> 21) & 0x7fffffff);
}
float recip_step(float a, float b) {  // VRECPS: 2 - a*b
  a = flush(a);
  b = flush(b);
  float r;
  if (process_nans(kNeonMode, {a, b}, &r)) return r;
  if ((is_inf(a) && is_zero(b)) || (is_zero(a) && is_inf(b))) return 2.0f;
  return fp_sub(kNeonMode, 2.0f, fp_mul(kNeonMode, a, b));
}
float rsqrt_step(float a, float b) {  // VRSQRTS: (3 - a*b) / 2
  a = flush(a);
  b = flush(b);
  float r;
  if (process_nans(kNeonMode, {a, b}, &r)) return r;
  if ((is_inf(a) && is_zero(b)) || (is_zero(a) && is_inf(b))) return 1.5f;
  float p = fp_mul(kNeonMode, a, b);
  volatile double t = (3.0 - double(p)) / 2.0;
  return finish(kNeonMode, float(t));
}

// ---- register file access ---------------------------------------------------

inline uint32_t get_s(const Cpu& c, uint32_t n) { return uint32_t(c.d[n >> 1] >> (32 * (n & 1))); }
inline void set_s(Cpu& c, uint32_t n, uint32_t v) {
  uint64_t& d = c.d[n >> 1];
  const unsigned sh = 32 * (n & 1);
  d = (d & ~(0xffffffffull << sh)) | uint64_t(v) << sh;
}
template <typename T> T get_f(const Cpu& c, uint32_t n);
template <> float get_f<float>(const Cpu& c, uint32_t n) { return u2f(get_s(c, n)); }
template <> double get_f<double>(const Cpu& c, uint32_t n) { return u2d(c.d[n]); }
inline void set_f(Cpu& c, uint32_t n, float v) { set_s(c, n, f2u(v)); }
inline void set_f(Cpu& c, uint32_t n, double v) { c.d[n] = d2u(v); }

inline uint64_t emask(int esize) { return esize == 64 ? ~0ull : (1ull << esize) - 1; }
inline int64_t sx(uint64_t v, int esize) { return esize == 64 ? int64_t(v) : int64_t(v << (64 - esize)) >> (64 - esize); }
inline uint64_t get_lane(const Cpu& c, uint32_t dreg, uint32_t i, int esize) {
  const uint32_t per = 64 / uint32_t(esize);
  return (c.d[(dreg + i / per) & 31] >> ((i % per) * uint32_t(esize))) & emask(esize);
}
inline void set_lane(Cpu& c, uint32_t dreg, uint32_t i, int esize, uint64_t v) {
  const uint32_t per = 64 / uint32_t(esize);
  uint64_t& w = c.d[(dreg + i / per) & 31];
  const uint32_t sh = (i % per) * uint32_t(esize);
  w = (w & ~(emask(esize) << sh)) | ((v & emask(esize)) << sh);
}

// ==== VFP =========================================================================

template <typename T> T vfp_expand_imm(uint32_t imm8);
template <> float vfp_expand_imm<float>(uint32_t imm8) {
  const uint32_t b6 = (imm8 >> 6) & 1;
  const uint32_t exp = (b6 ^ 1) << 7 | (b6 ? 0x7cu : 0u) | ((imm8 >> 4) & 3);
  return u2f((imm8 >> 7) << 31 | exp << 23 | (imm8 & 0xf) << 19);
}
template <> double vfp_expand_imm<double>(uint32_t imm8) {
  const uint64_t b6 = (imm8 >> 6) & 1;
  const uint64_t exp = (b6 ^ 1) << 10 | (b6 ? 0x3fcull : 0ull) | ((imm8 >> 4) & 3);
  return u2d(uint64_t(imm8 >> 7) << 63 | exp << 52 | uint64_t(imm8 & 0xf) << 48);
}

// Register numbers: single-precision registers are Vx:X, double are X:Vx.
inline uint32_t sreg(uint32_t v4, bool x) { return v4 << 1 | uint32_t(x); }
inline uint32_t dreg(uint32_t v4, bool x) { return uint32_t(x) << 4 | v4; }

template <typename T> SimdResult vfp_dp(Cpu& c, uint32_t ins) {
  constexpr bool dbl = sizeof(T) == 8;
  const FPMode m = vfp_mode(c);
  auto reg = [&](uint32_t v4, bool x) { return dbl ? dreg(v4, x) : sreg(v4, x); };
  const uint32_t d = reg(bits(ins, 15, 12), bit(ins, 22));
  const uint32_t n = reg(bits(ins, 19, 16), bit(ins, 7));
  const uint32_t mm = reg(bits(ins, 3, 0), bit(ins, 5));
  const bool op = bit(ins, 6);
  const uint32_t opc1 = uint32_t(bit(ins, 23)) << 2 | bits(ins, 21, 20);
  auto D = [&] { return get_f<T>(c, d); };
  auto N = [&] { return get_f<T>(c, n); };
  auto M = [&] { return get_f<T>(c, mm); };

  if ((bits(c.fpscr, 18, 16) | bits(c.fpscr, 21, 20)) != 0) return unsupp("VFP short-vector mode (FPSCR.LEN/STRIDE)");

  switch (opc1) {
    case 0: {  // VMLA / VMLS
      T prod = fp_mul(m, N(), M());
      set_f(c, d, fp_add(m, D(), op ? neg(prod) : prod));
      return kOk;
    }
    case 1: {  // VNMLS (op=0) / VNMLA (op=1)
      T prod = fp_mul(m, N(), M());
      set_f(c, d, fp_add(m, neg(D()), op ? neg(prod) : prod));
      return kOk;
    }
    case 2: {  // VMUL / VNMUL
      T prod = fp_mul(m, N(), M());
      set_f(c, d, op ? neg(prod) : prod);
      return kOk;
    }
    case 3: set_f(c, d, op ? fp_sub(m, N(), M()) : fp_add(m, N(), M())); return kOk;  // VADD / VSUB
    case 4:
      if (op) return undef("VFP data-processing");
      set_f(c, d, fp_div(m, N(), M()));
      return kOk;
    case 5:  // VFNMS (op=0): -d + n*m ; VFNMA (op=1): -d - n*m
      set_f(c, d, fp_muladd(m, neg(D()), op ? neg(N()) : N(), M()));
      return kOk;
    case 6:  // VFMA (op=0): d + n*m ; VFMS (op=1): d - n*m
      set_f(c, d, fp_muladd(m, D(), op ? neg(N()) : N(), M()));
      return kOk;
    default: break;
  }

  // opc1 == 0b111: "other" VFP data-processing instructions
  if (!op) {  // VMOV (immediate)
    set_f(c, d, vfp_expand_imm<T>(bits(ins, 19, 16) << 4 | bits(ins, 3, 0)));
    return kOk;
  }
  const uint32_t opc2 = bits(ins, 19, 16);
  const bool b7 = bit(ins, 7);
  const uint32_t sd = sreg(bits(ins, 15, 12), bit(ins, 22)), sm = sreg(bits(ins, 3, 0), bit(ins, 5));
  switch (opc2) {
    case 0x0: set_f(c, d, b7 ? fabs_(M()) : M()); return kOk;   // VABS / VMOV (register)
    case 0x1:
      if (b7) set_f(c, d, fp_sqrt(m, M()));                      // VSQRT
      else set_f(c, d, neg(M()));                                // VNEG
      return kOk;
    case 0x2:
    case 0x3: {  // VCVTB / VCVTT between half and single
      if (dbl) return undef("VCVTB/VCVTT with double precision");
      if (!bit(ins, 16)) {
        uint32_t h = b7 ? get_s(c, sm) >> 16 : get_s(c, sm) & 0xffff;
        set_s(c, sd, f2u(half_to_float(m, h)));
      } else {
        uint32_t h = float_to_half(m, u2f(get_s(c, sm)));
        uint32_t old = get_s(c, sd);
        set_s(c, sd, b7 ? (old & 0xffff) | h << 16 : (old & 0xffff0000u) | h);
      }
      return kOk;
    }
    case 0x4:
    case 0x5: {  // VCMP / VCMPE (bit 16: compare with zero)
      T b = bit(ins, 16) ? T(0) : M();
      c.fpscr = (c.fpscr & 0x0fffffffu) | fp_compare(m, D(), b) << 28;
      return kOk;
    }
    case 0x7: {  // VCVT between double and single
      if (!b7) return undef("VFP data-processing");
      if (dbl)  // VCVT.F32.F64 Sd, Dm
        set_f(c, sd, fp_d2s(m, get_f<double>(c, dreg(bits(ins, 3, 0), bit(ins, 5)))));
      else      // VCVT.F64.F32 Dd, Sm
        set_f(c, dreg(bits(ins, 15, 12), bit(ins, 22)), fp_s2d(m, get_f<float>(c, sm)));
      return kOk;
    }
    case 0x8: {  // VCVT int -> float; source is always a single register
      const bool is_signed = b7;
      set_f(c, d, fixed_to_fp<T>(m, get_s(c, sm), 32, 0, !is_signed, m.rmode));
      return kOk;
    }
    case 0xa: case 0xb: case 0xe: case 0xf: {  // VCVT between floating-point and fixed-point
      const bool to_fixed = bit(ins, 18), is_unsigned = bit(ins, 16);
      const int size = bit(ins, 7) ? 32 : 16;
      const int fbits = size - int(bits(ins, 3, 0) << 1 | uint32_t(bit(ins, 5)));
      if (fbits < 0) return undef("VCVT fixed-point with too many fraction bits");
      if (to_fixed) {
        bool sat = false;
        uint64_t v = fp_to_fixed(m, D(), fbits, is_unsigned, size, 3, &sat);  // always rounds towards zero
        if (!is_unsigned && size == 16) v = uint64_t(sx(v, 16));
        if (dbl) c.d[d] = is_unsigned ? v : uint64_t(sx(v, 32)) ;
        else set_s(c, d, uint32_t(v));
      } else {
        uint64_t raw = dbl ? c.d[d] : get_s(c, d);
        set_f(c, d, fixed_to_fp<T>(m, raw, size, fbits, is_unsigned, m.rmode));
      }
      return kOk;
    }
    case 0xc:
    case 0xd: {  // VCVT / VCVTR float -> int; destination is always a single register
      const bool is_signed = bit(ins, 16);
      bool sat = false;
      uint64_t v = fp_to_fixed(m, M(), 0, !is_signed, 32, b7 ? 3 : m.rmode, &sat);
      set_s(c, sd, uint32_t(v));
      return kOk;
    }
    default: return undef("VFP data-processing");
  }
}

SimdResult vfp_load_store(Process& p, uint32_t ins, uint32_t pcv) {
  Cpu& c = p.cpu;
  GuestMemory& mem = p.mem;
  const bool dbl = bits(ins, 11, 8) == 11;
  if (bits(ins, 24, 21) == 2) {  // VMOV between two core registers and D/S pair
    const uint32_t rt = bits(ins, 15, 12), rt2 = bits(ins, 19, 16);
    const bool to_core = bit(ins, 20);
    if (dbl) {
      const uint32_t dm = dreg(bits(ins, 3, 0), bit(ins, 5));
      if (to_core) {
        c.r[rt] = uint32_t(c.d[dm]);
        c.r[rt2] = uint32_t(c.d[dm] >> 32);
      } else {
        c.d[dm] = uint64_t(c.r[rt2]) << 32 | c.r[rt];
      }
    } else {
      const uint32_t sm = sreg(bits(ins, 3, 0), bit(ins, 5));
      if (sm == 31) return undef("VMOV with S31 pair");
      if (to_core) {
        c.r[rt] = get_s(c, sm);
        c.r[rt2] = get_s(c, sm + 1);
      } else {
        set_s(c, sm, c.r[rt]);
        set_s(c, sm + 1, c.r[rt2]);
      }
    }
    return kOk;
  }
  const bool pre = bit(ins, 24), up = bit(ins, 23), wb = bit(ins, 21), load = bit(ins, 20);
  const uint32_t rn = bits(ins, 19, 16), imm8 = ins & 0xff;
  const uint32_t first = dbl ? dreg(bits(ins, 15, 12), bit(ins, 22)) : sreg(bits(ins, 15, 12), bit(ins, 22));
  if (pre && !wb) {  // VLDR / VSTR
    const uint32_t base = rn == 15 ? (pcv & ~3u) : c.r[rn];
    const uint32_t addr = up ? base + imm8 * 4 : base - imm8 * 4;
    if (dbl) {
      if (load) c.d[first] = mem.read<uint64_t>(addr);
      else mem.write<uint64_t>(addr, c.d[first]);
    } else {
      if (load) set_s(c, first, mem.read<uint32_t>(addr));
      else mem.write<uint32_t>(addr, get_s(c, first));
    }
    return kOk;
  }
  if (pre == up) return undef("VLDM/VSTM addressing mode");  // only IA and DB! exist
  if (rn == 15) return undef("VLDM/VSTM with PC base");
  // VLDM / VSTM / VPUSH / VPOP
  const uint32_t count = dbl ? imm8 / 2 : imm8;  // odd imm8 with doubles is FLDMX/FSTMX
  if (count == 0 || first + count > (dbl ? 32u : 32u)) return undef("VLDM/VSTM register list");
  uint32_t addr = up ? c.r[rn] : c.r[rn] - imm8 * 4;
  for (uint32_t i = 0; i < count; ++i) {
    if (dbl) {
      if (load) c.d[first + i] = mem.read<uint64_t>(addr);
      else mem.write<uint64_t>(addr, c.d[first + i]);
      addr += 8;
    } else {
      if (load) set_s(c, first + i, mem.read<uint32_t>(addr));
      else mem.write<uint32_t>(addr, get_s(c, first + i));
      addr += 4;
    }
  }
  if (wb) c.r[rn] = up ? c.r[rn] + imm8 * 4 : c.r[rn] - imm8 * 4;
  return kOk;
}

// VMOV/VMRS/VMSR/VDUP: 8-, 16- and 32-bit transfers between core and extension registers.
SimdResult vfp_transfer(Cpu& c, uint32_t ins) {
  const bool to_core = bit(ins, 20);
  const uint32_t rt = bits(ins, 15, 12), a = bits(ins, 23, 21);
  if (bits(ins, 11, 8) == 10) {  // C = 0
    if (a == 0) {  // VMOV between core register and single
      const uint32_t sn = sreg(bits(ins, 19, 16), bit(ins, 7));
      if (to_core) c.r[rt] = get_s(c, sn);
      else set_s(c, sn, c.r[rt]);
      return kOk;
    }
    if (a == 7) {  // VMRS / VMSR
      const uint32_t reg = bits(ins, 19, 16);
      if (to_core) {
        uint32_t v;
        switch (reg) {
          case 0x0: v = 0x41023300u; break;  // FPSID: ARM, VFPv3+ subarchitecture
          case 0x1: v = c.fpscr; break;
          case 0x6: v = 0x11111111u; break;  // MVFR1: NEON with half-precision, FMA
          case 0x7: v = 0x10110222u; break;  // MVFR0: 32 D registers, single+double, sqrt, divide
          case 0x8: v = 0x40000000u; break;  // FPEXC: EN
          default: return unsupp("VMRS from this system register");
        }
        if (rt == 15) {  // VMRS APSR_nzcv, FPSCR
          if (reg != 1) return undef("VMRS APSR_nzcv from non-FPSCR");
          c.n = bit(v, 31);
          c.z = bit(v, 30);
          c.c = bit(v, 29);
          c.v = bit(v, 28);
        } else {
          c.r[rt] = v;
        }
      } else {
        if (reg == 1) c.fpscr = c.r[rt] & 0xfff7009fu;  // no trap-enable bits; LEN/STRIDE kept so we can refuse them
        else if (reg != 8) return unsupp("VMSR to this system register");
      }
      return kOk;
    }
    return undef("core/extension register transfer");
  }
  // C = 1
  const uint32_t dd = dreg(bits(ins, 19, 16), bit(ins, 7));
  if (!to_core && bit(ins, 23)) {  // VDUP (core register)
    const uint32_t be = uint32_t(bit(ins, 22)) << 1 | uint32_t(bit(ins, 5));
    const int esize = be == 0 ? 32 : be == 1 ? 16 : be == 2 ? 8 : 0;
    if (!esize) return undef("VDUP size");
    const int regs = bit(ins, 21) ? 2 : 1;
    if (regs == 2 && (dd & 1)) return undef("VDUP to odd Q register");
    for (int i = 0; i < regs * 64 / esize; ++i) set_lane(c, dd, uint32_t(i), esize, c.r[rt]);
    return kOk;
  }
  const uint32_t opc1 = bits(ins, 22, 21), opc2 = bits(ins, 6, 5);
  int esize;
  uint32_t index;
  if (opc1 & 2) { esize = 8; index = (opc1 & 1) << 2 | opc2; }
  else if (opc2 & 1) { esize = 16; index = (opc1 & 1) << 1 | (opc2 >> 1); }
  else if (opc2 == 0) { esize = 32; index = opc1 & 1; }
  else return undef("VMOV scalar size");
  if (to_core) {  // VMOV Rt, Dn[x]
    const uint64_t v = get_lane(c, dd, index, esize);
    const bool is_unsigned = bit(ins, 23);
    if (is_unsigned && esize == 32) return undef("VMOV.U32");
    c.r[rt] = is_unsigned ? uint32_t(v) : uint32_t(sx(v, esize));
  } else {        // VMOV Dd[x], Rt
    set_lane(c, dd, index, esize, c.r[rt]);
  }
  return kOk;
}

}  // namespace

SimdResult exec_vfp(Process& p, uint32_t ins, uint32_t pc_value) {
  const uint32_t cp = bits(ins, 11, 8);
  if ((cp & 0xe) != 0xa) return undef("coprocessor instruction");
  if (bits(ins, 27, 25) == 6) return vfp_load_store(p, ins, pc_value);
  if (bits(ins, 27, 24) != 0xe) return undef("coprocessor instruction");
  if (bit(ins, 4)) return vfp_transfer(p.cpu, ins);
  return cp == 11 ? vfp_dp<double>(p.cpu, ins) : vfp_dp<float>(p.cpu, ins);
}

// ==== Advanced SIMD (NEON) =========================================================

namespace {

using i128 = __int128;
using u128 = unsigned __int128;

struct Neon {
  Cpu& c;
  bool qc = false;  // saturation happened (FPSCR.QC)
  explicit Neon(Cpu& cpu) : c(cpu) {}
  ~Neon() {
    if (qc) c.fpscr |= kFpscrQC;
  }

  // Reads `count` lanes of `esize` bits starting at D register `reg`.
  void read(uint32_t reg, int count, int esize, uint64_t* out) const {
    for (int i = 0; i < count; ++i) out[i] = get_lane(c, reg, uint32_t(i), esize);
  }
  void write(uint32_t reg, int count, int esize, const uint64_t* in) {
    for (int i = 0; i < count; ++i) set_lane(c, reg, uint32_t(i), esize, in[i]);
  }

  uint64_t sat(i128 v, int esize, bool is_unsigned) {
    if (is_unsigned) {
      const i128 hi = i128(emask(esize));
      if (v > hi) { qc = true; return emask(esize); }
      if (v < 0) { qc = true; return 0; }
      return uint64_t(v);
    }
    const i128 hi = (i128(1) << (esize - 1)) - 1, lo = -(i128(1) << (esize - 1));
    if (v > hi) { qc = true; return uint64_t(hi) & emask(esize); }
    if (v < lo) { qc = true; return uint64_t(lo) & emask(esize); }
    return uint64_t(v) & emask(esize);
  }
  static i128 ext(uint64_t v, int esize, bool is_unsigned) {
    return is_unsigned ? i128(v & emask(esize)) : i128(sx(v, esize));
  }
  // VSHL/VRSHL/VQSHL/VQRSHL by a signed per-lane amount.
  uint64_t shift(uint64_t v, int sh, int esize, bool is_unsigned, bool round, bool saturate) {
    i128 x = ext(v, esize, is_unsigned);
    if (sh >= 0) {
      if (sh >= 100) sh = 100;  // anything this large saturates or becomes 0
      i128 r = sh >= 127 ? 0 : x * (i128(1) << sh);
      if (saturate) {
        if (x != 0 && sh >= esize) return sat(x < 0 ? -(i128(1) << 100) : (i128(1) << 100), esize, is_unsigned);
        return sat(r, esize, is_unsigned);
      }
      return sh >= esize ? 0 : uint64_t(r) & emask(esize);
    }
    int rs = -sh;
    if (rs > 100) rs = 100;
    if (round) x += i128(1) << (rs - 1);
    i128 r = x >> rs;
    return saturate ? sat(r, esize, is_unsigned) : uint64_t(r) & emask(esize);
  }
};

uint64_t polymul(uint64_t a, uint64_t b, int esize) {  // carry-less multiply
  uint64_t r = 0;
  for (int i = 0; i < esize; ++i)
    if ((b >> i) & 1) r ^= a << i;
  return r;
}

inline float lf(uint64_t v) { return u2f(uint32_t(v)); }
inline uint64_t fl(float f) { return f2u(f); }

uint32_t vd_of(uint32_t ins) { return dreg(bits(ins, 15, 12), bit(ins, 22)); }
uint32_t vn_of(uint32_t ins) { return dreg(bits(ins, 19, 16), bit(ins, 7)); }
uint32_t vm_of(uint32_t ins) { return dreg(bits(ins, 3, 0), bit(ins, 5)); }

// ---- three registers of the same length (A7.4.1) ---------------------------------
SimdResult neon_3same(Cpu& c, uint32_t ins) {
  Neon nn(c);
  const bool u = bit(ins, 24), q = bit(ins, 6), b = bit(ins, 4);
  const uint32_t a = bits(ins, 11, 8), size = bits(ins, 21, 20);
  const uint32_t d = vd_of(ins), n = vn_of(ins), m = vm_of(ins);
  const int regs = q ? 2 : 1;
  if (q && ((d | n | m) & 1)) return undef("Q register with odd number");

  if (a == 1 && b) {  // bitwise logic, on whole doublewords
    for (int r = 0; r < regs; ++r) {
      const uint64_t x = c.d[n + r], y = c.d[m + r], z = c.d[d + r];
      uint64_t v;
      switch ((u ? 4 : 0) | size) {
        case 0: v = x & y; break;              // VAND
        case 1: v = x & ~y; break;             // VBIC
        case 2: v = x | y; break;              // VORR (VMOV when n == m)
        case 3: v = x | ~y; break;             // VORN
        case 4: v = x ^ y; break;              // VEOR
        case 5: v = (z & x) | (~z & y); break; // VBSL
        case 6: v = (z & ~y) | (x & y); break; // VBIT
        default: v = (z & y) | (x & ~y); break; // VBIF
      }
      c.d[d + r] = v;
    }
    return kOk;
  }

  if (a >= 0xc && !(a == 0xc && !b)) {  // single-precision float operations
    if (bit(ins, 20)) return undef("NEON half-precision arithmetic");
    const bool op = bit(ins, 21);
    const int count = regs * 2;
    uint64_t x[4], y[4], z[4], out[4];
    nn.read(n, count, 32, x);
    nn.read(m, count, 32, y);
    nn.read(d, count, 32, z);
    const FPMode& M = kNeonMode;
    auto pairwise = [&](auto f) {
      if (q) return undef("pairwise operation on Q registers");
      out[0] = fl(f(lf(x[0]), lf(x[1])));
      out[1] = fl(f(lf(y[0]), lf(y[1])));
      nn.write(d, 2, 32, out);
      return kOk;
    };
    auto lanes = [&](auto f) {
      for (int i = 0; i < count; ++i) out[i] = f(lf(x[i]), lf(y[i]), lf(z[i]));
      nn.write(d, count, 32, out);
      return kOk;
    };
    auto cmp = [](bool t) { return t ? 0xffffffffull : 0ull; };
    switch (a) {
      case 0xc:  // VFMA / VFMS
        if (u) break;
        return lanes([&](float xx, float yy, float zz) { return fl(fp_muladd(M, zz, op ? neg(xx) : xx, yy)); });
      case 0xd:
        if (!b) {
          if (!u) return lanes([&](float xx, float yy, float) { return fl(op ? fp_sub(M, xx, yy) : fp_add(M, xx, yy)); });
          if (!op) return pairwise([&](float xx, float yy) { return fp_add(M, xx, yy); });          // VPADD
          return lanes([&](float xx, float yy, float) { return fl(fabs_(fp_sub(M, xx, yy))); });     // VABD
        }
        if (!u)  // VMLA / VMLS (product rounded, then accumulated)
          return lanes([&](float xx, float yy, float zz) {
            float p = fp_mul(M, xx, yy);
            return fl(op ? fp_sub(M, zz, p) : fp_add(M, zz, p));
          });
        if (!op) return lanes([&](float xx, float yy, float) { return fl(fp_mul(M, xx, yy)); });  // VMUL
        break;
      case 0xe:
        if (!b) {
          if (!u && !op) return lanes([&](float xx, float yy, float) { xx = flush(xx); yy = flush(yy); return cmp(xx == yy); });
          if (u && !op) return lanes([&](float xx, float yy, float) { xx = flush(xx); yy = flush(yy); return cmp(xx >= yy); });
          if (u && op) return lanes([&](float xx, float yy, float) { xx = flush(xx); yy = flush(yy); return cmp(xx > yy); });
          break;
        }
        if (u) return lanes([&](float xx, float yy, float) {  // VACGE / VACGT
          float ax = fabs_(flush(xx)), ay = fabs_(flush(yy));
          return cmp(op ? ax > ay : ax >= ay);
        });
        break;
      case 0xf:
        if (!b) {
          auto mm = [&](float xx, float yy) { return fp_maxmin(M, xx, yy, !op); };
          if (!u) return lanes([&](float xx, float yy, float) { return fl(mm(xx, yy)); });
          return pairwise(mm);
        }
        if (!u) return lanes([&](float xx, float yy, float) { return fl(op ? rsqrt_step(xx, yy) : recip_step(xx, yy)); });
        break;
    }
    return undef("NEON float operation");
  }

  const int esize = 8 << size;
  const int count = regs * 64 / esize;
  uint64_t x[16], y[16], z[16], out[16];
  nn.read(n, count, esize, x);
  nn.read(m, count, esize, y);
  nn.read(d, count, esize, z);
  const uint64_t ones = emask(esize);
  auto E = [&](uint64_t v) { return Neon::ext(v, esize, u); };
  auto lanes = [&](auto f) {
    for (int i = 0; i < count; ++i) out[i] = f(x[i], y[i], z[i]) & ones;
    nn.write(d, count, esize, out);
    return kOk;
  };
  auto pairwise = [&](auto f) {
    if (q) return undef("pairwise operation on Q registers");
    const int half = count / 2;
    for (int i = 0; i < half; ++i) {
      out[i] = f(x[2 * i], x[2 * i + 1]) & ones;
      out[half + i] = f(y[2 * i], y[2 * i + 1]) & ones;
    }
    nn.write(d, count, esize, out);
    return kOk;
  };

  switch (a) {
    case 0x0:
      if (!b) return lanes([&](uint64_t p, uint64_t r, uint64_t) { return uint64_t((E(p) + E(r)) >> 1); });   // VHADD
      return lanes([&](uint64_t p, uint64_t r, uint64_t) { return nn.sat(E(p) + E(r), esize, u); });       // VQADD
    case 0x1:  // VRHADD
      return lanes([&](uint64_t p, uint64_t r, uint64_t) { return uint64_t((E(p) + E(r) + 1) >> 1); });
    case 0x2:
      if (!b) return lanes([&](uint64_t p, uint64_t r, uint64_t) { return uint64_t((E(p) - E(r)) >> 1); });   // VHSUB
      return lanes([&](uint64_t p, uint64_t r, uint64_t) { return nn.sat(E(p) - E(r), esize, u); });       // VQSUB
    case 0x3:  // VCGT / VCGE
      return lanes([&](uint64_t p, uint64_t r, uint64_t) { return (b ? E(p) >= E(r) : E(p) > E(r)) ? ones : 0; });
    case 0x4:
    case 0x5: {  // VSHL / VQSHL / VRSHL / VQRSHL (register): value in Vm, shift in Vn
      const bool round = a == 5, saturate = b;
      return lanes([&](uint64_t p, uint64_t r, uint64_t) {
        return nn.shift(r, int(int8_t(p & 0xff)), esize, u, round, saturate);
      });
    }
    case 0x6:  // VMAX / VMIN
      return lanes([&](uint64_t p, uint64_t r, uint64_t) { return (b ? E(p) < E(r) : E(p) > E(r)) ? p : r; });
    case 0x7:  // VABD / VABA
      return lanes([&](uint64_t p, uint64_t r, uint64_t acc) {
        i128 diff = E(p) - E(r);
        uint64_t ad = uint64_t(diff < 0 ? -diff : diff);
        return b ? acc + ad : ad;
      });
    case 0x8:
      if (!b) return lanes([&](uint64_t p, uint64_t r, uint64_t) { return u ? p - r : p + r; });          // VADD / VSUB
      return lanes([&](uint64_t p, uint64_t r, uint64_t) { return (u ? p == r : (p & r) != 0) ? ones : 0; });  // VCEQ / VTST
    case 0x9:
      if (!b) return lanes([&](uint64_t p, uint64_t r, uint64_t acc) { return u ? acc - p * r : acc + p * r; });  // VMLA/VMLS
      if (!u) return lanes([&](uint64_t p, uint64_t r, uint64_t) { return p * r; });                       // VMUL
      if (esize != 8) return undef("VMUL.P with size != 8");
      return lanes([&](uint64_t p, uint64_t r, uint64_t) { return polymul(p, r, 8); });                    // VMUL.P8
    case 0xa:  // VPMAX / VPMIN
      return pairwise([&](uint64_t p, uint64_t r) { return (b ? E(p) < E(r) : E(p) > E(r)) ? p : r; });
    case 0xb:
      if (!b) {  // VQDMULH / VQRDMULH
        if (esize != 16 && esize != 32) return undef("VQDMULH size");
        return lanes([&](uint64_t p, uint64_t r, uint64_t) {
          i128 prod = 2 * i128(sx(p, esize)) * i128(sx(r, esize));
          if (u) prod += i128(1) << (esize - 1);
          return nn.sat(prod >> esize, esize, false);
        });
      }
      if (u) break;
      return pairwise([&](uint64_t p, uint64_t r) { return p + r; });  // VPADD
    case 0xc:
      break;
  }
  return undef("NEON three-register operation");
}

// ---- one register and a modified immediate (A7.4.6) ------------------------------
SimdResult neon_1reg_imm(Cpu& c, uint32_t ins) {
  const uint32_t imm8 = uint32_t(bit(ins, 24)) << 7 | bits(ins, 18, 16) << 4 | bits(ins, 3, 0);
  const uint32_t cmode = bits(ins, 11, 8);
  const bool op = bit(ins, 5), q = bit(ins, 6);
  const uint32_t d = vd_of(ins);
  if (q && (d & 1)) return undef("Q register with odd number");
  uint64_t imm;
  auto rep32 = [](uint64_t v) { return v << 32 | v; };
  auto rep16 = [](uint64_t v) { return v << 48 | v << 32 | v << 16 | v; };
  switch (cmode >> 1) {
    case 0: imm = rep32(imm8); break;
    case 1: imm = rep32(uint64_t(imm8) << 8); break;
    case 2: imm = rep32(uint64_t(imm8) << 16); break;
    case 3: imm = rep32(uint64_t(imm8) << 24); break;
    case 4: imm = rep16(imm8); break;
    case 5: imm = rep16(uint64_t(imm8) << 8); break;
    case 6: imm = rep32((cmode & 1) ? (uint64_t(imm8) << 16 | 0xffff) : (uint64_t(imm8) << 8 | 0xff)); break;
    default:
      if (!(cmode & 1)) {
        if (!op) {
          imm = 0x0101010101010101ull * imm8;
        } else {
          imm = 0;
          for (int i = 0; i < 8; ++i)
            if ((imm8 >> i) & 1) imm |= 0xffull << (8 * i);
        }
      } else {
        if (op) return undef("VMOV immediate");
        imm = rep32(f2u(vfp_expand_imm<float>(imm8)));
      }
      break;
  }
  // VORR/VBIC for cmode 0xx1 and 10x1; VMOV/VMVN otherwise.
  const bool logical = (cmode < 12) && (cmode & 1);
  for (int r = 0; r < (q ? 2 : 1); ++r) {
    uint64_t& reg = c.d[d + r];
    if (logical)
      reg = op ? reg & ~imm : reg | imm;
    else
      reg = (op && cmode != 14) ? ~imm : imm;
  }
  return kOk;
}

// ---- two registers and a shift amount (A7.4.4) -----------------------------------
SimdResult neon_shift(Cpu& c, uint32_t ins) {
  Neon nn(c);
  const bool u = bit(ins, 24), q = bit(ins, 6), l = bit(ins, 7);
  const uint32_t a = bits(ins, 11, 8), imm6 = bits(ins, 21, 16);
  const uint32_t d = vd_of(ins), m = vm_of(ins);
  int esize;
  if (l) esize = 64;
  else if (imm6 & 0x20) esize = 32;
  else if (imm6 & 0x10) esize = 16;
  else if (imm6 & 0x08) esize = 8;
  else return undef("NEON shift encoding");
  const int lim6 = int(l ? 64 + imm6 : imm6);
  const int right = 2 * esize - lim6, left = lim6 - esize;
  const uint64_t ones = emask(esize);

  if (a >= 8 && a <= 0xa) {  // narrowing and lengthening forms work on D <-> Q
    if (l) return undef("NEON shift encoding");
    if (a == 0xa) {  // VSHLL / VMOVL: Dm -> Qd
      if (q || (d & 1)) return undef("VSHLL registers");
      const int count = 64 / esize;
      uint64_t x[8], out[8];
      nn.read(m, count, esize, x);
      for (int i = 0; i < count; ++i) out[i] = uint64_t(Neon::ext(x[i], esize, u) << left) & emask(2 * esize);
      nn.write(d, count, 2 * esize, out);
      return kOk;
    }
    // VSHRN, VRSHRN, VQSHRN, VQRSHRN, VQSHRUN, VQRSHRUN: Qm -> Dd
    if (m & 1) return undef("narrowing shift from odd Q register");
    const bool round = q;  // bit 6 selects the rounding form here
    const int count = 64 / esize, wide = 2 * esize;
    uint64_t x[8], out[8];
    nn.read(m, count, wide, x);
    for (int i = 0; i < count; ++i) {
      bool src_unsigned, dst_unsigned, saturate;
      if (a == 8 && !u) { src_unsigned = true; dst_unsigned = true; saturate = false; }  // VSHRN / VRSHRN
      else if (a == 8) { src_unsigned = false; dst_unsigned = true; saturate = true; }   // VQSHRUN / VQRSHRUN
      else { src_unsigned = u; dst_unsigned = u; saturate = true; }                       // VQSHRN / VQRSHRN
      i128 v = Neon::ext(x[i], wide, src_unsigned);
      if (round) v += i128(1) << (right - 1);
      v >>= right;
      out[i] = saturate ? nn.sat(v, esize, dst_unsigned) : uint64_t(v) & ones;
    }
    nn.write(d, count, esize, out);
    return kOk;
  }

  const int regs = q ? 2 : 1;
  if (q && ((d | m) & 1)) return undef("Q register with odd number");
  const int count = regs * 64 / esize;
  uint64_t x[16], z[16], out[16];
  nn.read(m, count, esize, x);
  nn.read(d, count, esize, z);
  for (int i = 0; i < count; ++i) {
    const i128 v = Neon::ext(x[i], esize, u);
    switch (a) {
      case 0x0: case 0x1: case 0x2: case 0x3: {  // VSHR, VSRA, VRSHR, VRSRA
        i128 t = v;
        if (a & 2) t += i128(1) << (right - 1);
        uint64_t r = uint64_t(t >> right) & ones;
        out[i] = (a & 1) ? (z[i] + r) & ones : r;
        break;
      }
      case 0x4: {  // VSRI
        if (!u) return undef("NEON shift encoding");
        const uint64_t keep = right >= 64 ? ones : ~(ones >> right) & ones;
        const uint64_t ins_bits = right >= 64 ? 0 : (x[i] & ones) >> right;
        out[i] = (z[i] & keep) | ins_bits;
        break;
      }
      case 0x5: {  // VSHL (immediate) / VSLI
        const uint64_t shifted = (x[i] << left) & ones;
        if (!u) out[i] = shifted;
        else out[i] = (z[i] & ~(ones << left) & ones) | shifted;
        break;
      }
      case 0x6:   // VQSHLU (signed in, unsigned out)
        if (!u) return undef("NEON shift encoding");
        out[i] = nn.sat(Neon::ext(x[i], esize, false) * (i128(1) << left), esize, true);
        break;
      case 0x7:   // VQSHL (immediate)
        out[i] = nn.sat(v * (i128(1) << left), esize, u);
        break;
      default: {  // 111x: VCVT between float and fixed-point
        if (esize != 32 || a < 0xe) return undef("NEON shift encoding");
        const int fbits = 64 - int(imm6);
        if (a & 1) {  // float -> fixed, round towards zero
          bool sat = false;
          out[i] = fp_to_fixed(kNeonMode, lf(x[i]), fbits, u, 32, 3, &sat);
        } else {      // fixed -> float, round to nearest
          out[i] = fl(fixed_to_fp<float>(kNeonMode, x[i], 32, fbits, u, 0));
        }
        break;
      }
    }
  }
  nn.write(d, count, esize, out);
  return kOk;
}

// ---- three registers of different lengths (A7.4.2) -------------------------------
SimdResult neon_3diff(Cpu& c, uint32_t ins) {
  Neon nn(c);
  const bool u = bit(ins, 24);
  const uint32_t a = bits(ins, 11, 8), size = bits(ins, 21, 20);
  const uint32_t d = vd_of(ins), n = vn_of(ins), m = vm_of(ins);
  const int esize = 8 << size, wide = 2 * esize, count = 64 / esize;
  uint64_t x[8], y[8], z[8], out[8];

  if (a == 4 || a == 6) {  // VADDHN, VRADDHN, VSUBHN, VRSUBHN: Qn, Qm -> Dd (high halves)
    if ((n | m) & 1) return undef("Q register with odd number");
    nn.read(n, count, wide, x);
    nn.read(m, count, wide, y);
    for (int i = 0; i < count; ++i) {
      uint64_t r = a == 4 ? x[i] + y[i] : x[i] - y[i];
      if (u) r += 1ull << (esize - 1);
      out[i] = (r & emask(wide)) >> esize;
    }
    nn.write(d, count, esize, out);
    return kOk;
  }
  if (d & 1) return undef("Q register with odd number");
  const bool wide_n = a == 1 || a == 3;  // VADDW / VSUBW take Qn
  if (wide_n && (n & 1)) return undef("Q register with odd number");
  if (wide_n) nn.read(n, count, wide, x);
  else nn.read(n, count, esize, x);
  nn.read(m, count, esize, y);
  nn.read(d, count, wide, z);
  for (int i = 0; i < count; ++i) {
    const i128 xn = wide_n ? Neon::ext(x[i], wide, u) : Neon::ext(x[i], esize, u);
    const i128 ym = Neon::ext(y[i], esize, u);
    const i128 acc = Neon::ext(z[i], wide, u);
    i128 r;
    switch (a) {
      case 0x0: case 0x1: r = xn + ym; break;                                   // VADDL / VADDW
      case 0x2: case 0x3: r = xn - ym; break;                                   // VSUBL / VSUBW
      case 0x5: r = acc + (xn > ym ? xn - ym : ym - xn); break;                 // VABAL
      case 0x7: r = xn > ym ? xn - ym : ym - xn; break;                         // VABDL
      case 0x8: r = acc + xn * ym; break;                                       // VMLAL
      case 0xa: r = acc - xn * ym; break;                                       // VMLSL
      case 0xc: r = xn * ym; break;                                             // VMULL
      case 0x9: case 0xb: case 0xd: {                                           // VQDMLAL / VQDMLSL / VQDMULL
        if (u || esize == 8) return undef("VQDMULL encoding");
        uint64_t prod = nn.sat(2 * xn * ym, wide, false);
        if (a == 0xd) { out[i] = prod; continue; }
        const i128 p = sx(prod, wide), dd = sx(z[i], wide);
        out[i] = nn.sat(a == 0x9 ? dd + p : dd - p, wide, false);
        continue;
      }
      case 0xe:                                                                 // VMULL.P8
        if (u || esize != 8) return undef("VMULL.P encoding");
        out[i] = polymul(x[i], y[i], 8);
        continue;
      default: return undef("NEON three-register long operation");
    }
    out[i] = uint64_t(r) & emask(wide);
  }
  nn.write(d, count, wide, out);
  return kOk;
}

// ---- two registers and a scalar (A7.4.3) -----------------------------------------
SimdResult neon_scalar(Cpu& c, uint32_t ins) {
  Neon nn(c);
  const bool q = bit(ins, 24);  // for the non-long forms, bit 24 is Q
  const uint32_t a = bits(ins, 11, 8), size = bits(ins, 21, 20);
  const uint32_t d = vd_of(ins), n = vn_of(ins);
  if (size == 0 || size == 3) return undef("NEON scalar size");
  const int esize = 8 << size;
  uint32_t mreg, index;
  if (esize == 16) { mreg = bits(ins, 2, 0); index = uint32_t(bit(ins, 5)) << 1 | uint32_t(bit(ins, 3)); }
  else { mreg = bits(ins, 3, 0); index = bit(ins, 5); }
  const uint64_t s = get_lane(c, mreg, index, esize);
  const bool is_long = a == 2 || a == 3 || a == 6 || a == 7 || a == 0xa || a == 0xb;
  const bool is_float = !is_long && (a & 1) && a < 0xa;

  if (is_long) {  // VMLAL, VMLSL, VQDMLAL, VQDMLSL, VMULL, VQDMULL (by scalar); bit 24 is U
    const bool u = q;
    if (d & 1) return undef("Q register with odd number");
    const int count = 64 / esize, wide = 2 * esize;
    uint64_t x[4], z[4], out[4];
    nn.read(n, count, esize, x);
    nn.read(d, count, wide, z);
    for (int i = 0; i < count; ++i) {
      const i128 xn = Neon::ext(x[i], esize, u), ys = Neon::ext(s, esize, u);
      if (a == 3 || a == 7 || a == 0xb) {
        if (u) return undef("VQDMULL by scalar encoding");
        uint64_t prod = nn.sat(2 * xn * ys, wide, false);
        if (a == 0xb) { out[i] = prod; continue; }
        const i128 p = sx(prod, wide), dd = sx(z[i], wide);
        out[i] = nn.sat(a == 3 ? dd + p : dd - p, wide, false);
        continue;
      }
      const i128 acc = Neon::ext(z[i], wide, u);
      i128 r = a == 2 ? acc + xn * ys : a == 6 ? acc - xn * ys : xn * ys;
      out[i] = uint64_t(r) & emask(wide);
    }
    nn.write(d, count, wide, out);
    return kOk;
  }

  const int regs = q ? 2 : 1;
  if (q && ((d | n) & 1)) return undef("Q register with odd number");
  const int count = regs * 64 / esize;
  uint64_t x[8], z[8], out[8];
  nn.read(n, count, esize, x);
  nn.read(d, count, esize, z);
  for (int i = 0; i < count; ++i) {
    if (is_float) {
      if (esize != 32) return undef("NEON half-precision scalar");
      const FPMode& M = kNeonMode;
      float p = fp_mul(M, lf(x[i]), lf(s));
      switch (a) {
        case 0x1: out[i] = fl(fp_add(M, lf(z[i]), p)); break;  // VMLA.F32
        case 0x5: out[i] = fl(fp_sub(M, lf(z[i]), p)); break;  // VMLS.F32
        default: out[i] = fl(p); break;                        // VMUL.F32
      }
      continue;
    }
    switch (a) {
      case 0x0: out[i] = (z[i] + x[i] * s) & emask(esize); break;  // VMLA
      case 0x4: out[i] = (z[i] - x[i] * s) & emask(esize); break;  // VMLS
      case 0x8: out[i] = (x[i] * s) & emask(esize); break;         // VMUL
      case 0xc:
      case 0xd: {                                                  // VQDMULH / VQRDMULH
        i128 prod = 2 * i128(sx(x[i], esize)) * i128(sx(s, esize));
        if (a == 0xd) prod += i128(1) << (esize - 1);
        out[i] = nn.sat(prod >> esize, esize, false);
        break;
      }
      default: return undef("NEON scalar operation");
    }
  }
  nn.write(d, count, esize, out);
  return kOk;
}

// ---- two registers, miscellaneous (A7.4.5) ---------------------------------------
SimdResult neon_2misc(Cpu& c, uint32_t ins) {
  Neon nn(c);
  const uint32_t a = bits(ins, 17, 16), b = bits(ins, 10, 6), size = bits(ins, 19, 18);
  const bool q = bit(ins, 6);
  const uint32_t d = vd_of(ins), m = vm_of(ins);
  const int esize = 8 << size, regs = q ? 2 : 1;
  const uint64_t ones = emask(esize);

  // Narrowing and lengthening forms: Qm -> Dd, or Dm -> Qd.
  if (a == 2 && ((b >> 2) == 2 || b == 0x0c)) {
    const uint32_t op = b & 0x3;  // bits 7:6
    if ((b >> 2) == 2) {  // VMOVN, VQMOVUN, VQMOVN (b = 010xx)
      if (m & 1) return undef("narrowing from odd Q register");
      const int count = 64 / esize, wide = 2 * esize;
      uint64_t x[8], out[8];
      nn.read(m, count, wide, x);
      for (int i = 0; i < count; ++i) {
        switch (op) {
          case 0: out[i] = x[i] & ones; break;                                        // VMOVN
          case 1: out[i] = nn.sat(sx(x[i], wide), esize, true); break;                // VQMOVUN
          case 2: out[i] = nn.sat(sx(x[i], wide), esize, false); break;               // VQMOVN.S
          default: out[i] = nn.sat(i128(x[i] & emask(wide)), esize, true); break;     // VQMOVN.U
        }
      }
      nn.write(d, count, esize, out);
      return kOk;
    }
    if (b == 0x0c) {  // VSHLL (shift = element size)
      if (d & 1) return undef("VSHLL to odd Q register");
      const int count = 64 / esize;
      uint64_t x[8], out[8];
      nn.read(m, count, esize, x);
      for (int i = 0; i < count; ++i) out[i] = (x[i] << esize) & emask(2 * esize);
      nn.write(d, count, 2 * esize, out);
      return kOk;
    }
  }
  if (a == 2 && (b == 0x18 || b == 0x1c)) {  // VCVT between half and single
    if (size != 1) return undef("VCVT half-precision size");
    uint64_t x[4], out[4];
    if (b == 0x18) {  // VCVT.F16.F32 Dd, Qm
      if (m & 1) return undef("odd Q register");
      nn.read(m, 4, 32, x);
      for (int i = 0; i < 4; ++i) out[i] = float_to_half(kNeonMode, lf(x[i]));
      nn.write(d, 4, 16, out);
    } else {          // VCVT.F32.F16 Qd, Dm
      if (d & 1) return undef("odd Q register");
      nn.read(m, 4, 16, x);
      for (int i = 0; i < 4; ++i) out[i] = fl(half_to_float(kNeonMode, uint32_t(x[i])));
      nn.write(d, 4, 32, out);
    }
    return kOk;
  }

  if (q && ((d | m) & 1)) return undef("Q register with odd number");
  const int count = regs * 64 / esize;
  uint64_t x[16], z[16], out[16];
  nn.read(m, count, esize, x);
  nn.read(d, count, esize, z);
  auto lanes = [&](auto f) {
    for (int i = 0; i < count; ++i) out[i] = f(x[i]) & ones;
    nn.write(d, count, esize, out);
    return kOk;
  };

  if (a == 0) {
    switch (b >> 1) {
      case 0x0: case 0x1: case 0x2: {  // VREV64, VREV32, VREV16
        const int group = 64 >> (b >> 1);  // bits per reversed group
        if (esize >= group) return undef("VREV size");
        const int per = group / esize;
        for (int i = 0; i < count; ++i) out[i] = x[(i / per) * per + (per - 1 - i % per)];
        nn.write(d, count, esize, out);
        return kOk;
      }
      case 0x4: case 0x5: case 0xc: case 0xd: {  // VPADDL / VPADAL
        if (esize == 64) return undef("VPADDL size");
        const bool u = bit(ins, 7), acc = (b >> 3) == 3;
        const int wide = 2 * esize, wcount = count / 2;
        uint64_t zw[8], ow[8];
        nn.read(d, wcount, wide, zw);
        for (int i = 0; i < wcount; ++i) {
          i128 s = Neon::ext(x[2 * i], esize, u) + Neon::ext(x[2 * i + 1], esize, u);
          if (acc) s += i128(zw[i]);
          ow[i] = uint64_t(s) & emask(wide);
        }
        nn.write(d, wcount, wide, ow);
        return kOk;
      }
      case 0x8:  // VCLS
        return lanes([&](uint64_t v) {
          uint64_t s = (v >> (esize - 1)) & 1, n = 0;
          for (int i = esize - 2; i >= 0 && ((v >> i) & 1) == s; --i) ++n;
          return n;
        });
      case 0x9:  // VCLZ
        return lanes([&](uint64_t v) {
          uint64_t n = 0;
          for (int i = esize - 1; i >= 0 && !((v >> i) & 1); --i) ++n;
          return n;
        });
      case 0xa:  // VCNT
        if (esize != 8) return undef("VCNT size");
        return lanes([](uint64_t v) { return uint64_t(__builtin_popcountll(v)); });
      case 0xb:  // VMVN
        return lanes([](uint64_t v) { return ~v; });
      case 0xe:  // VQABS
        return lanes([&](uint64_t v) { i128 s = sx(v, esize); return nn.sat(s < 0 ? -s : s, esize, false); });
      case 0xf:  // VQNEG
        return lanes([&](uint64_t v) { return nn.sat(-i128(sx(v, esize)), esize, false); });
    }
    return undef("NEON two-register operation");
  }

  if (a == 1) {
    const bool f = bit(ins, 10);
    const uint32_t op = bits(ins, 9, 7);
    if (f) {
      if (esize != 32) return undef("NEON float size");
      return lanes([&](uint64_t v) -> uint64_t {
        float x0 = flush(lf(v));
        const uint64_t t = 0xffffffffull;
        switch (op) {
          case 0: return x0 > 0.0f ? t : 0;   // VCGT #0
          case 1: return x0 >= 0.0f ? t : 0;  // VCGE #0
          case 2: return x0 == 0.0f ? t : 0;  // VCEQ #0
          case 3: return x0 <= 0.0f ? t : 0;  // VCLE #0
          case 4: return x0 < 0.0f ? t : 0;   // VCLT #0
          case 6: return v & 0x7fffffffull;   // VABS.F32
          case 7: return v ^ 0x80000000ull;   // VNEG.F32
          default: return 0;
        }
      });
    }
    if (op == 5) return undef("NEON two-register operation");
    return lanes([&](uint64_t v) -> uint64_t {
      const int64_t s = sx(v, esize);
      switch (op) {
        case 0: return s > 0 ? ones : 0;
        case 1: return s >= 0 ? ones : 0;
        case 2: return s == 0 ? ones : 0;
        case 3: return s <= 0 ? ones : 0;
        case 4: return s < 0 ? ones : 0;
        case 6: return uint64_t(s < 0 ? -s : s);  // VABS (wraps)
        default: return uint64_t(-s);             // VNEG (wraps)
      }
    });
  }

  if (a == 2) {
    switch (b >> 1) {
      case 0x0:  // VSWP
        for (int r = 0; r < regs; ++r) {
          uint64_t t = c.d[d + r];
          c.d[d + r] = c.d[m + r];
          c.d[m + r] = t;
        }
        return kOk;
      case 0x1: {  // VTRN
        for (int i = 0; i + 1 < count; i += 2) {
          uint64_t t = z[i + 1];
          z[i + 1] = x[i];
          x[i] = t;
        }
        nn.write(d, count, esize, z);
        nn.write(m, count, esize, x);
        return kOk;
      }
      case 0x2: {  // VUZP: d gets the even elements of d:m, m the odd ones
        uint64_t all[32], de[16], mo[16];
        for (int i = 0; i < count; ++i) { all[i] = z[i]; all[count + i] = x[i]; }
        for (int i = 0; i < count; ++i) { de[i] = all[2 * i]; mo[i] = all[2 * i + 1]; }
        nn.write(d, count, esize, de);
        nn.write(m, count, esize, mo);
        return kOk;
      }
      case 0x3: {  // VZIP: interleave d and m
        uint64_t all[32];
        for (int i = 0; i < count; ++i) { all[2 * i] = z[i]; all[2 * i + 1] = x[i]; }
        nn.write(d, count, esize, all);
        nn.write(m, count, esize, all + count);
        return kOk;
      }
    }
    return undef("NEON two-register operation");
  }

  // a == 3
  if ((b >> 3) == 2) {  // VRECPE / VRSQRTE (b = 10Fx x)
    if (esize != 32) return undef("VRECPE size");
    const bool f = bit(ins, 8), rsqrt = bit(ins, 7);
    return lanes([&](uint64_t v) -> uint64_t {
      const uint32_t w = uint32_t(v);
      if (f) return rsqrt ? rsqrte_f32(w) : recpe_f32(w);
      return rsqrt ? rsqrte_u32(w) : recpe_u32(w);
    });
  }
  if ((b >> 3) == 3) {  // VCVT between float and integer (bits 8:7 = op)
    if (esize != 32) return undef("VCVT size");
    const uint32_t op = bits(ins, 8, 7);
    return lanes([&](uint64_t v) -> uint64_t {
      bool sat = false;
      switch (op) {
        case 0: return fl(fixed_to_fp<float>(kNeonMode, v, 32, 0, false, 0));  // F32.S32
        case 1: return fl(fixed_to_fp<float>(kNeonMode, v, 32, 0, true, 0));   // F32.U32
        case 2: return fp_to_fixed(kNeonMode, lf(v), 0, false, 32, 3, &sat);   // S32.F32
        default: return fp_to_fixed(kNeonMode, lf(v), 0, true, 32, 3, &sat);   // U32.F32
      }
    });
  }
  return undef("NEON two-register operation");
}

SimdResult neon_vext(Cpu& c, uint32_t ins) {
  const bool q = bit(ins, 6);
  const uint32_t imm4 = bits(ins, 11, 8), d = vd_of(ins), n = vn_of(ins), m = vm_of(ins);
  if (!q && imm4 > 7) return undef("VEXT index");
  if (q && ((d | n | m) & 1)) return undef("Q register with odd number");
  const int bytes = q ? 16 : 8;
  uint8_t cat[32];
  for (int i = 0; i < bytes; ++i) {
    cat[i] = uint8_t(get_lane(c, n, uint32_t(i), 8));
    cat[bytes + i] = uint8_t(get_lane(c, m, uint32_t(i), 8));
  }
  for (int i = 0; i < bytes; ++i) set_lane(c, d, uint32_t(i), 8, cat[imm4 + uint32_t(i)]);
  return kOk;
}

SimdResult neon_vtbl(Cpu& c, uint32_t ins) {
  const uint32_t len = bits(ins, 9, 8) + 1, d = vd_of(ins), n = vn_of(ins), m = vm_of(ins);
  const bool extension = bit(ins, 6);  // VTBX keeps out-of-range lanes
  if (n + len > 32) return undef("VTBL register list");
  uint8_t table[32];
  for (uint32_t r = 0; r < len; ++r)
    for (uint32_t i = 0; i < 8; ++i) table[r * 8 + i] = uint8_t(get_lane(c, n + r, i, 8));
  uint64_t idx = c.d[m], out = c.d[d];
  for (uint32_t i = 0; i < 8; ++i) {
    const uint32_t k = uint32_t((idx >> (8 * i)) & 0xff);
    if (k < len * 8) {
      out = (out & ~(0xffull << (8 * i))) | uint64_t(table[k]) << (8 * i);
    } else if (!extension) {
      out &= ~(0xffull << (8 * i));
    }
  }
  c.d[d] = out;
  return kOk;
}

SimdResult neon_vdup_scalar(Cpu& c, uint32_t ins) {
  const uint32_t imm4 = bits(ins, 19, 16), d = vd_of(ins), m = vm_of(ins);
  const bool q = bit(ins, 6);
  int esize;
  uint32_t index;
  if (imm4 & 1) { esize = 8; index = imm4 >> 1; }
  else if (imm4 & 2) { esize = 16; index = imm4 >> 2; }
  else if (imm4 & 4) { esize = 32; index = imm4 >> 3; }
  else return undef("VDUP scalar size");
  if (q && (d & 1)) return undef("Q register with odd number");
  const uint64_t v = get_lane(c, m, index, esize);
  for (int i = 0; i < (q ? 2 : 1) * 64 / esize; ++i) set_lane(c, d, uint32_t(i), esize, v);
  return kOk;
}

}  // namespace

SimdResult exec_neon_dp(Process& p, uint32_t ins) {
  Cpu& c = p.cpu;
  const bool u = bit(ins, 24);
  const uint32_t a = bits(ins, 23, 19), b = bits(ins, 11, 8), cc = bits(ins, 7, 4);
  if (!(a & 0x10)) return neon_3same(c, ins);
  if ((a & 0x17) == 0x10 && (cc & 0x9) == 0x1) return neon_1reg_imm(c, ins);
  if (cc & 0x1) return neon_shift(c, ins);  // remaining A = 1xxxx with C = xxx1
  if ((a & 0x16) == 0x16) {  // A = 1x11x
    if (!u) return neon_vext(c, ins);
    if (!(b & 0x8)) return neon_2misc(c, ins);
    if ((b & 0xc) == 0x8) return neon_vtbl(c, ins);
    if (b == 0xc && !(cc & 0x9)) return neon_vdup_scalar(c, ins);
    return undef("NEON data-processing");
  }
  if (!(cc & 0x5)) return neon_3diff(c, ins);   // C = x0x0
  if ((cc & 0x5) == 0x4) return neon_scalar(c, ins);  // C = x1x0
  return undef("NEON data-processing");
}

// ---- element and structure loads/stores (A7.7) -------------------------------------
SimdResult exec_neon_load_store(Process& p, uint32_t ins) {
  Cpu& c = p.cpu;
  GuestMemory& mem = p.mem;
  const bool load = bit(ins, 21);
  const uint32_t rn = bits(ins, 19, 16), rm = ins & 0xf, d = vd_of(ins);
  const uint32_t addr0 = c.r[rn];
  uint32_t transferred = 0;
  if (rn == 15) return undef("NEON load/store with PC base");

  auto access = [&](uint32_t reg, uint32_t lane, int esize, uint32_t addr) {
    const int bytes = esize / 8;
    if (load) {
      uint64_t v = 0;
      std::memcpy(&v, mem.host(addr), size_t(bytes));
      set_lane(c, reg & 31, lane, esize, v);
    } else {
      uint64_t v = get_lane(c, reg & 31, lane, esize);
      std::memcpy(mem.host(addr), &v, size_t(bytes));
    }
  };

  if (!bit(ins, 23)) {  // multiple structures
    const uint32_t type = bits(ins, 11, 8);
    const int esize = 8 << bits(ins, 7, 6);
    int n, regs, inc;
    switch (type) {
      case 0x7: n = 1; regs = 1; inc = 1; break;
      case 0xa: n = 1; regs = 2; inc = 1; break;
      case 0x6: n = 1; regs = 3; inc = 1; break;
      case 0x2: n = 1; regs = 4; inc = 1; break;
      case 0x8: n = 2; regs = 1; inc = 1; break;
      case 0x9: n = 2; regs = 1; inc = 2; break;
      case 0x3: n = 2; regs = 2; inc = 2; break;
      case 0x4: n = 3; regs = 1; inc = 1; break;
      case 0x5: n = 3; regs = 1; inc = 2; break;
      case 0x0: n = 4; regs = 1; inc = 1; break;
      case 0x1: n = 4; regs = 1; inc = 2; break;
      default: return undef("NEON load/store type");
    }
    if (n > 1 && esize == 64) return undef("VLDn/VSTn with 64-bit elements");
    const int elements = 64 / esize, ebytes = esize / 8;
    uint32_t addr = addr0;
    if (n == 1) {
      for (int r = 0; r < regs; ++r)
        for (int e = 0; e < elements; ++e, addr += uint32_t(ebytes)) access(d + uint32_t(r), uint32_t(e), esize, addr);
    } else {
      for (int r = 0; r < regs; ++r)
        for (int e = 0; e < elements; ++e)
          for (int k = 0; k < n; ++k, addr += uint32_t(ebytes))
            access(d + uint32_t(r + k * inc), uint32_t(e), esize, addr);
    }
    transferred = addr - addr0;
  } else {
    const uint32_t size = bits(ins, 11, 10);
    const int n = int(bits(ins, 9, 8)) + 1;
    if (size == 3) {  // single structure to all lanes
      if (!load) return undef("VSTn to all lanes");
      const int esize = 8 << bits(ins, 7, 6), ebytes = esize / 8;
      if (esize == 64) return undef("VLDn all lanes size");
      const bool t = bit(ins, 5);
      const int regs = (n == 1) ? (t ? 2 : 1) : 1, inc = (n == 1) ? 1 : (t ? 2 : 1);
      for (int k = 0; k < n; ++k) {
        uint64_t v = 0;
        std::memcpy(&v, mem.host(addr0 + uint32_t(k * ebytes)), size_t(ebytes));
        for (int r = 0; r < regs; ++r)
          for (int e = 0; e < 64 / esize; ++e) set_lane(c, (d + uint32_t(k * inc + r)) & 31, uint32_t(e), esize, v);
      }
      transferred = uint32_t(n * ebytes);
    } else {  // single structure to/from one lane
      const int esize = 8 << size, ebytes = esize / 8;
      const uint32_t ia = bits(ins, 7, 4);
      uint32_t index;
      int inc;
      if (size == 0) { index = ia >> 1; inc = 1; }
      else if (size == 1) { index = ia >> 2; inc = (ia & 2) ? 2 : 1; }
      else { index = ia >> 3; inc = (ia & 4) ? 2 : 1; }
      for (int k = 0; k < n; ++k) access(d + uint32_t(k * inc), index, esize, addr0 + uint32_t(k * ebytes));
      transferred = uint32_t(n * ebytes);
    }
  }
  if (rm == 13) c.r[rn] = addr0 + transferred;
  else if (rm != 15) c.r[rn] = addr0 + c.r[rm];
  return kOk;
}

}  // namespace olddog
