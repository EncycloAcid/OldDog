// SPDX-License-Identifier: Apache-2.0
//
// Instruction-level tests. Encodings come from `llvm-mc -triple=armv7a -show-encoding`.

#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <string>
#include <vector>

#include "interpreter.h"

using namespace olddog;

namespace {

constexpr uint32_t kCode = 0x10000, kData = 0x20000, kStackTop = 0x40000;
int g_failures = 0, g_checks = 0;

#define CHECK_EQ(actual, expected)                                                                       \
  do {                                                                                                   \
    ++g_checks;                                                                                          \
    uint64_t a_ = uint64_t(actual), e_ = uint64_t(expected);                                             \
    if (a_ != e_) {                                                                                      \
      ++g_failures;                                                                                      \
      std::fprintf(stderr, "  FAIL %s:%d: %s = 0x%" PRIx64 ", expected 0x%" PRIx64 "\n", __FILE__, __LINE__, \
                   #actual, a_, e_);                                                                     \
    }                                                                                                    \
  } while (0)

// Runs `code` until the PC leaves it (or the process stops).
struct Snippet {
  Process p;
  Snippet(std::initializer_list<uint32_t> code, const std::function<void(Cpu&)>& setup = {}, int max_steps = 1000) {
    p.mem.map_fixed(kCode, 0x1000, kProtRead | kProtWrite | kProtExec);
    p.mem.map_fixed(kData, 0x1000, kProtRead | kProtWrite);
    p.mem.map_fixed(kStackTop - 0x1000, 0x1000, kProtRead | kProtWrite);
    uint32_t a = kCode;
    for (uint32_t ins : code) p.mem.write<uint32_t>(a, ins), a += 4;
    p.cpu.r[13] = kStackTop;
    p.cpu.r[15] = kCode;
    if (setup) setup(p.cpu);
    const uint32_t end = a;
    for (int guard = 0; guard < max_steps && p.cpu.r[15] >= kCode && p.cpu.r[15] < end; ++guard)
      if (!step(p)) break;
  }
  Cpu& cpu() { return p.cpu; }
};

// Same, for Thumb code given as halfwords (32-bit encodings as hw1, hw2).
struct ThumbSnippet {
  Process p;
  ThumbSnippet(std::initializer_list<uint16_t> code, const std::function<void(Cpu&)>& setup = {},
               int max_steps = 1000) {
    p.mem.map_fixed(kCode, 0x1000, kProtRead | kProtWrite | kProtExec);
    p.mem.map_fixed(kData, 0x1000, kProtRead | kProtWrite);
    p.mem.map_fixed(kStackTop - 0x1000, 0x1000, kProtRead | kProtWrite);
    uint32_t a = kCode;
    for (uint16_t hw : code) p.mem.write<uint16_t>(a, hw), a += 2;
    p.cpu.r[13] = kStackTop;
    p.cpu.r[15] = kCode;
    p.cpu.thumb = true;
    if (setup) setup(p.cpu);
    const uint32_t end = a;
    for (int i = 0; i < max_steps && p.cpu.r[15] >= kCode && p.cpu.r[15] < end; ++i)
      if (!step(p)) break;
  }
  Cpu& cpu() { return p.cpu; }
};

std::vector<std::pair<const char*, std::function<void()>>> g_tests;
struct Register {
  Register(const char* n, std::function<void()> f) { g_tests.emplace_back(n, std::move(f)); }
};
#define TEST(name) \
  void name();     \
  Register reg_##name(#name, name); \
  void name()

TEST(adds_sets_overflow) {
  Snippet s({0xe0900001}, [](Cpu& c) { c.r[0] = 0x7fffffff; c.r[1] = 1; });
  CHECK_EQ(s.cpu().r[0], 0x80000000u);
  CHECK_EQ(s.cpu().n, 1); CHECK_EQ(s.cpu().z, 0); CHECK_EQ(s.cpu().c, 0); CHECK_EQ(s.cpu().v, 1);
}

TEST(subs_borrow_and_zero) {
  Snippet a({0xe0500001}, [](Cpu& c) { c.r[0] = 0; c.r[1] = 1; });
  CHECK_EQ(a.cpu().r[0], 0xffffffffu);
  CHECK_EQ(a.cpu().c, 0);  // borrow
  CHECK_EQ(a.cpu().v, 0);
  Snippet b({0xe0500001}, [](Cpu& c) { c.r[0] = 5; c.r[1] = 5; });
  CHECK_EQ(b.cpu().z, 1); CHECK_EQ(b.cpu().c, 1);
}

TEST(shifter_carry_out) {
  Snippet lsl({0xe1b00081}, [](Cpu& c) { c.r[1] = 0x80000001; });  // lsls r0, r1, #1
  CHECK_EQ(lsl.cpu().r[0], 2u); CHECK_EQ(lsl.cpu().c, 1);
  Snippet rrx({0xe1b00061}, [](Cpu& c) { c.r[1] = 2; c.c = true; });  // rrxs r0, r1
  CHECK_EQ(rrx.cpu().r[0], 0x80000001u); CHECK_EQ(rrx.cpu().c, 0);
  Snippet lsr32({0xe1b00231}, [](Cpu& c) { c.r[1] = 0x80000000; c.r[2] = 32; });  // lsrs r0, r1, r2
  CHECK_EQ(lsr32.cpu().r[0], 0u); CHECK_EQ(lsr32.cpu().c, 1); CHECK_EQ(lsr32.cpu().z, 1);
  Snippet asr32({0xe1b00041}, [](Cpu& c) { c.r[1] = 0x80000000; });  // asrs r0, r1, #32
  CHECK_EQ(asr32.cpu().r[0], 0xffffffffu); CHECK_EQ(asr32.cpu().c, 1);
}

TEST(adc_uses_carry) {
  Snippet s({0xe0a00001}, [](Cpu& c) { c.r[0] = 1; c.r[1] = 2; c.c = true; });
  CHECK_EQ(s.cpu().r[0], 4u);
}

TEST(conditional_execution) {
  // cmp r0, #3; moveq r1, #1; movne r1, #2
  Snippet eq({0xe3500003, 0x03a01001, 0x13a01002}, [](Cpu& c) { c.r[0] = 3; });
  CHECK_EQ(eq.cpu().r[1], 1u);
  Snippet ne({0xe3500003, 0x03a01001, 0x13a01002}, [](Cpu& c) { c.r[0] = 4; });
  CHECK_EQ(ne.cpu().r[1], 2u);
}

TEST(movw_movt) {
  Snippet s({0xe3010234, 0xe34a0bcd});
  CHECK_EQ(s.cpu().r[0], 0xabcd1234u);
}

TEST(long_multiplies) {
  Snippet u({0xe0810392}, [](Cpu& c) { c.r[2] = 0xffffffff; c.r[3] = 0xffffffff; });
  CHECK_EQ(u.cpu().r[0], 1u); CHECK_EQ(u.cpu().r[1], 0xfffffffeu);
  Snippet sm({0xe0c10392}, [](Cpu& c) { c.r[2] = uint32_t(-2); c.r[3] = 3; });
  CHECK_EQ(sm.cpu().r[0], 0xfffffffau); CHECK_EQ(sm.cpu().r[1], 0xffffffffu);
  Snippet mla({0xe0203291}, [](Cpu& c) { c.r[1] = 6; c.r[2] = 7; c.r[3] = 100; });
  CHECK_EQ(mla.cpu().r[0], 142u);
  Snippet smmul({0xe750f211}, [](Cpu& c) { c.r[1] = 0x40000000; c.r[2] = 8; });
  CHECK_EQ(smmul.cpu().r[0], 2u);
}

TEST(clz_rev_bitfields) {
  Snippet clz({0xe16f0f11}, [](Cpu& c) { c.r[1] = 0x00010000; });
  CHECK_EQ(clz.cpu().r[0], 15u);
  Snippet clz0({0xe16f0f11}, [](Cpu& c) { c.r[1] = 0; });
  CHECK_EQ(clz0.cpu().r[0], 32u);
  Snippet rev({0xe6bf0f31}, [](Cpu& c) { c.r[1] = 0x11223344; });
  CHECK_EQ(rev.cpu().r[0], 0x44332211u);
  Snippet ubfx({0xe7e70251}, [](Cpu& c) { c.r[1] = 0x00000ab0; });
  CHECK_EQ(ubfx.cpu().r[0], 0xabu);
  Snippet sbfx({0xe7a70251}, [](Cpu& c) { c.r[1] = 0x00000ab0; });
  CHECK_EQ(sbfx.cpu().r[0], 0xffffffabu);
  Snippet bfi({0xe7cb0411}, [](Cpu& c) { c.r[0] = 0xffffffff; c.r[1] = 0x5; });
  CHECK_EQ(bfi.cpu().r[0], 0xfffff5ffu);
  Snippet uxtab({0xe6e10472}, [](Cpu& c) { c.r[1] = 1000; c.r[2] = 0x0000ff00; });
  CHECK_EQ(uxtab.cpu().r[0], 1255u);
}

TEST(saturation) {
  Snippet ssat({0xe6a70011}, [](Cpu& c) { c.r[1] = 300; });
  CHECK_EQ(ssat.cpu().r[0], 127u); CHECK_EQ(ssat.cpu().q, 1);
  Snippet ssat_neg({0xe6a70011}, [](Cpu& c) { c.r[1] = uint32_t(-300); });
  CHECK_EQ(ssat_neg.cpu().r[0], uint32_t(-128));
  Snippet usat({0xe6e80011}, [](Cpu& c) { c.r[1] = uint32_t(-5); });
  CHECK_EQ(usat.cpu().r[0], 0u);
}

TEST(division) {
  Snippet sdiv({0xe710f211}, [](Cpu& c) { c.r[1] = uint32_t(-7); c.r[2] = 2; });
  CHECK_EQ(sdiv.cpu().r[0], uint32_t(-3));  // rounds toward zero
  Snippet udiv0({0xe730f211}, [](Cpu& c) { c.r[1] = 7; c.r[2] = 0; });
  CHECK_EQ(udiv0.cpu().r[0], 0u);  // ARM defines x/0 = 0
}

TEST(halfword_and_byte_memory) {
  // strh r1,[r2,#2]; ldrsh r0,[r2,#2]; ldrh r3,[r2,#2]
  Snippet h({0xe1c210b2, 0xe1d200f2, 0xe1d230b2}, [](Cpu& c) { c.r[1] = 0xbeef8001; c.r[2] = kData; });
  CHECK_EQ(h.cpu().r[0], 0xffff8001u);
  CHECK_EQ(h.cpu().r[3], 0x8001u);
  // strb r1,[r2],#1 (post-index); ldrsb r0,[r2,#-1]! (pre-index, writeback)
  Snippet b({0xe4c21001, 0xe17200d1}, [](Cpu& c) { c.r[1] = 0x80; c.r[2] = kData; });
  CHECK_EQ(b.cpu().r[0], 0xffffff80u);
  CHECK_EQ(b.cpu().r[2], kData);
}

TEST(push_pop_and_calls) {
  // push {r4, lr}; pop {r4, pc}  -> returns to lr
  Snippet s({0xe92d4010, 0xe8bd8010}, [](Cpu& c) { c.r[4] = 42; c.r[14] = 0x12344; });
  CHECK_EQ(s.cpu().r[15], 0x12344u);
  CHECK_EQ(s.cpu().r[4], 42u);
  CHECK_EQ(s.cpu().r[13], kStackTop);
  // bl .+16 lands on the 5th word; bx lr returns
  Snippet call({0xeb000002, 0xe3a00001, 0xe3a00001, 0xe3a00001, 0xe12fff1e});
  CHECK_EQ(call.cpu().r[0], 1u);  // ran the instruction after the BL once, on return
  CHECK_EQ(call.cpu().r[14], kCode + 4);
}

TEST(ldm_stm_writeback) {
  // stmdb r2!, {r0, r1}; ldm r2!, {r0, r1, r3}
  Snippet s({0xe9220003, 0xe8b2000b}, [](Cpu& c) { c.r[0] = 11; c.r[1] = 22; c.r[2] = kData + 0x100; });
  CHECK_EQ(s.cpu().r[0], 11u);
  CHECK_EQ(s.cpu().r[1], 22u);
  CHECK_EQ(s.cpu().r[2], kData + 0x100 + 4);  // -8 then +12
}

TEST(pc_relative) {
  Snippet adr({0xe28f0004});  // adr r0, #4  => pc + 8 + 4
  CHECK_EQ(adr.cpu().r[0], kCode + 12);
  Snippet ldr({0xe51f0008});  // ldr r0, [pc, #-8] reads its own encoding
  CHECK_EQ(ldr.cpu().r[0], 0xe51f0008u);
}

TEST(exclusives) {
  // ldrex r0,[r2]; strex r3,r1,[r2]
  Snippet s({0xe1920f9f, 0xe1823f91}, [](Cpu& c) { c.r[1] = 99; c.r[2] = kData; });
  CHECK_EQ(s.cpu().r[3], 0u);
  CHECK_EQ(s.p.mem.read<uint32_t>(kData), 99u);
  Snippet fail({0xe1823f91}, [](Cpu& c) { c.r[1] = 99; c.r[2] = kData; });  // no ldrex first
  CHECK_EQ(fail.cpu().r[3], 1u);
}

TEST(tls_register) {
  Snippet s({0xee1d0f70}, [](Cpu& c) { c.tpidruro = 0xcafe0000; });
  CHECK_EQ(s.cpu().r[0], 0xcafe0000u);
}

TEST(load_pc_interworks_to_thumb) {
  Snippet t({0xe592f000}, [](Cpu& c) { c.r[2] = kData; });  // ldr pc, [r2]
  Process& p = t.p;
  p.mem.write<uint32_t>(kData, 0x30001);
  p.cpu = Cpu{};
  p.cpu.r[2] = kData;
  p.cpu.r[15] = kCode;
  step(p);
  CHECK_EQ(p.cpu.thumb, 1);
  CHECK_EQ(p.cpu.r[15], 0x30000u);
}

TEST(unknown_instruction_stops_cleanly) {
  Snippet s({0xe7f000f0});  // udf #0
  CHECK_EQ(int(s.p.stop), int(StopReason::kUndefined));
}

// ---- Thumb-2 ------------------------------------------------------------------

TEST(thumb_adds_sets_flags_outside_it) {
  ThumbSnippet s({0x1888}, [](Cpu& c) { c.r[1] = 0xffffffff; c.r[2] = 1; });  // adds r0, r1, r2
  CHECK_EQ(s.cpu().r[0], 0u); CHECK_EQ(s.cpu().z, 1); CHECK_EQ(s.cpu().c, 1);
}

TEST(thumb_it_block_suppresses_flags) {
  // cmp r0, r0; ite eq; addeq r1, r1, r2; subne r1, r1, r2
  ThumbSnippet s({0x4280, 0xbf0c, 0x1889, 0x1a89}, [](Cpu& c) { c.r[0] = 5; c.r[1] = 10; c.r[2] = 3; });
  CHECK_EQ(s.cpu().r[1], 13u);
  CHECK_EQ(s.cpu().z, 1);  // the 16-bit ADD inside IT must not write flags
  CHECK_EQ(s.cpu().itstate, 0u);
}

TEST(thumb_it_then_else_pattern) {
  // ittet gt; movgt r0,#1; movgt r1,#2; movle r2,#3; movgt r3,#4
  ThumbSnippet s({0xbfc5, 0x2001, 0x2102, 0x2203, 0x2304}, [](Cpu& c) {
    c.r[0] = c.r[1] = c.r[2] = c.r[3] = 0xff;
    c.z = false; c.n = c.v = false;  // GT holds
  });
  CHECK_EQ(s.cpu().r[0], 1u); CHECK_EQ(s.cpu().r[1], 2u);
  CHECK_EQ(s.cpu().r[2], 0xffu); CHECK_EQ(s.cpu().r[3], 4u);
  CHECK_EQ(s.cpu().itstate, 0u);
}

TEST(thumb_modified_immediates) {
  ThumbSnippet s({0xf04f, 0x10ab, 0xf04f, 0x21ab, 0xf04f, 0x32ab, 0xf04f, 0x532b});
  CHECK_EQ(s.cpu().r[0], 0x00ab00abu);
  CHECK_EQ(s.cpu().r[1], 0xab00ab00u);
  CHECK_EQ(s.cpu().r[2], 0xababababu);
  CHECK_EQ(s.cpu().r[3], 0x2ac00000u);
}

TEST(thumb_cbz_cbnz) {
  // cbz r0, +4; movs r1,#1; movs r2,#2; movs r3,#3; movs r4,#4
  ThumbSnippet taken({0xb110, 0x2101, 0x2202, 0x2303, 0x2404}, [](Cpu& c) { c.r[0] = 0; });
  CHECK_EQ(taken.cpu().r[1], 0u); CHECK_EQ(taken.cpu().r[3], 0u); CHECK_EQ(taken.cpu().r[4], 4u);
  ThumbSnippet not_taken({0xb110, 0x2101, 0x2202, 0x2303, 0x2404}, [](Cpu& c) { c.r[0] = 5; });
  CHECK_EQ(not_taken.cpu().r[1], 1u); CHECK_EQ(not_taken.cpu().r[4], 4u);
  ThumbSnippet cbnz({0xb910, 0x2101, 0x2202, 0x2303, 0x2404}, [](Cpu& c) { c.r[0] = 5; });
  CHECK_EQ(cbnz.cpu().r[1], 0u); CHECK_EQ(cbnz.cpu().r[4], 4u);
}

TEST(thumb_literal_load_aligns_pc) {
  // nop; ldr r0, [pc, #4]  -> Align(pc+4, 4) + 4 = kCode + 8
  ThumbSnippet s({0xbf00, 0x4801, 0xbf00, 0xbf00, 0x5678, 0x1234}, {}, 2);
  CHECK_EQ(s.cpu().r[0], 0x12345678u);
}

TEST(thumb_push_pop_interworking) {
  ThumbSnippet stay({0xb510, 0xbd10}, [](Cpu& c) { c.r[4] = 9; c.r[14] = 0x12345; });  // push {r4,lr}; pop {r4,pc}
  CHECK_EQ(stay.cpu().r[15], 0x12344u); CHECK_EQ(stay.cpu().thumb, 1); CHECK_EQ(stay.cpu().r[4], 9u);
  ThumbSnippet to_arm({0xb510, 0xbd10}, [](Cpu& c) { c.r[14] = 0x12344; });
  CHECK_EQ(to_arm.cpu().thumb, 0);
}

TEST(thumb32_multiply_divide_bitfield) {
  ThumbSnippet umull({0xfba2, 0x0103}, [](Cpu& c) { c.r[2] = 0xffffffff; c.r[3] = 2; });
  CHECK_EQ(umull.cpu().r[0], 0xfffffffeu); CHECK_EQ(umull.cpu().r[1], 1u);
  ThumbSnippet sdiv({0xfb91, 0xf0f2}, [](Cpu& c) { c.r[1] = uint32_t(-9); c.r[2] = 2; });
  CHECK_EQ(sdiv.cpu().r[0], uint32_t(-4));
  ThumbSnippet ubfx({0xf3c1, 0x1007}, [](Cpu& c) { c.r[1] = 0x00000ab0; });
  CHECK_EQ(ubfx.cpu().r[0], 0xabu);
  ThumbSnippet bfi({0xf361, 0x200b}, [](Cpu& c) { c.r[0] = 0xffffffff; c.r[1] = 0x5; });
  CHECK_EQ(bfi.cpu().r[0], 0xfffff5ffu);
  ThumbSnippet movwt({0xf241, 0x2034, 0xf6ca, 0x30cd});
  CHECK_EQ(movwt.cpu().r[0], 0xabcd1234u);
  ThumbSnippet orn({0xf061, 0x00ff}, [](Cpu& c) { c.r[1] = 0x100; });
  CHECK_EQ(orn.cpu().r[0], 0xffffff00u);
  ThumbSnippet neg({0x4248}, [](Cpu& c) { c.r[1] = 5; });  // rsbs r0, r1, #0
  CHECK_EQ(neg.cpu().r[0], uint32_t(-5)); CHECK_EQ(neg.cpu().n, 1); CHECK_EQ(neg.cpu().c, 0);
}

TEST(thumb32_load_store_addressing) {
  // ldrd r0, r1, [r2, #8]!
  ThumbSnippet dd({0xe9f2, 0x0102}, [](Cpu& c) { c.r[2] = kData; }, 0);
  dd.p.mem.write<uint32_t>(kData + 8, 11);
  dd.p.mem.write<uint32_t>(kData + 12, 22);
  step(dd.p);
  CHECK_EQ(dd.cpu().r[0], 11u); CHECK_EQ(dd.cpu().r[1], 22u); CHECK_EQ(dd.cpu().r[2], kData + 8);

  // ldr.w r0, [r2, #-4]!; ldr r0, [r2], #4
  ThumbSnippet w({0xf852, 0x0d04, 0xf852, 0x0b04}, [](Cpu& c) { c.r[2] = kData + 8; }, 0);
  w.p.mem.write<uint32_t>(kData + 4, 77);
  step(w.p);
  CHECK_EQ(w.cpu().r[0], 77u); CHECK_EQ(w.cpu().r[2], kData + 4);
  step(w.p);
  CHECK_EQ(w.cpu().r[0], 77u); CHECK_EQ(w.cpu().r[2], kData + 8);
}

TEST(thumb_table_branch) {
  // tbb [pc, r0]; .byte 1, 2; movs r1, #1; movs r2, #2
  ThumbSnippet first({0xe8df, 0xf000, 0x0201, 0x2101, 0x2202}, [](Cpu& c) { c.r[0] = 0; });
  CHECK_EQ(first.cpu().r[1], 1u); CHECK_EQ(first.cpu().r[2], 2u);
  ThumbSnippet second({0xe8df, 0xf000, 0x0201, 0x2101, 0x2202}, [](Cpu& c) { c.r[0] = 1; });
  CHECK_EQ(second.cpu().r[1], 0u); CHECK_EQ(second.cpu().r[2], 2u);
}

// ---- VFP --------------------------------------------------------------------

uint32_t fbits(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }
uint64_t dbits(double d) { uint64_t u; std::memcpy(&u, &d, 8); return u; }
uint32_t S(const Cpu& c, int n) { return uint32_t(c.d[n / 2] >> (32 * (n % 2))); }
void setS(Cpu& c, int n, uint32_t v) {
  uint64_t& d = c.d[n / 2];
  int sh = 32 * (n % 2);
  d = (d & ~(0xffffffffull << sh)) | uint64_t(v) << sh;
}

TEST(vfp_basic_arith) {
  Snippet mul({0xee200a81}, [](Cpu& c) { setS(c, 1, fbits(1.5f)); setS(c, 2, fbits(-4.0f)); });  // vmul.f32 s0,s1,s2
  CHECK_EQ(S(mul.cpu(), 0), fbits(-6.0f));
  Snippet add({0xee300a81}, [](Cpu& c) { setS(c, 1, fbits(0.1f)); setS(c, 2, fbits(0.2f)); });   // vadd.f32
  CHECK_EQ(S(add.cpu(), 0), fbits(0.1f + 0.2f));
  Snippet div({0xee810b02}, [](Cpu& c) { c.d[1] = dbits(1.0); c.d[2] = dbits(3.0); });            // vdiv.f64 d0,d1,d2
  CHECK_EQ(div.cpu().d[0], dbits(1.0 / 3.0));
  Snippet sq({0xeeb10bc1}, [](Cpu& c) { c.d[1] = dbits(2.0); });                                  // vsqrt.f64 d0,d1
  CHECK_EQ(sq.cpu().d[0], 0x3ff6a09e667f3bcdull);
  // vnmla.f32 s0,s1,s2: s0 = -s0 - s1*s2
  Snippet nmla({0xee100ac1}, [](Cpu& c) { setS(c, 0, fbits(1.0f)); setS(c, 1, fbits(2.0f)); setS(c, 2, fbits(3.0f)); });
  CHECK_EQ(S(nmla.cpu(), 0), fbits(-7.0f));
}

TEST(vfp_arm_nan_rules) {
  // 0 * inf gives the ARM default NaN, which is positive (x86 would give 0xffc00000)
  Snippet dn({0xee200a81}, [](Cpu& c) { setS(c, 1, 0); setS(c, 2, 0x7f800000); });
  CHECK_EQ(S(dn.cpu(), 0), 0x7fc00000u);
  // A signalling NaN wins over an earlier quiet NaN, and comes out quietened
  Snippet sn({0xee300a81}, [](Cpu& c) { setS(c, 1, 0x7fc00001); setS(c, 2, 0x7f800002); });
  CHECK_EQ(S(sn.cpu(), 0), 0x7fc00002u);
  // FPSCR.DN replaces every NaN result with the default NaN: vmsr fpscr, r0; vadd
  Snippet dnmode({0xeee10a10, 0xee300a81}, [](Cpu& c) { c.r[0] = 1u << 25; setS(c, 1, 0x7fc12345); setS(c, 2, 0); });
  CHECK_EQ(S(dnmode.cpu(), 0), 0x7fc00000u);
}

TEST(vfp_flush_to_zero) {
  Snippet ieee({0xee300a81}, [](Cpu& c) { setS(c, 1, 1); setS(c, 2, 0); });  // denormal + 0
  CHECK_EQ(S(ieee.cpu(), 0), 1u);
  Snippet fz({0xeee10a10, 0xee300a81}, [](Cpu& c) { c.r[0] = 1u << 24; setS(c, 1, 1); setS(c, 2, 0); });
  CHECK_EQ(S(fz.cpu(), 0), 0u);
}

TEST(vfp_conversions_saturate_and_round) {
  auto cvt = [](uint32_t enc, float in, uint32_t fpscr = 0) {
    Snippet s({0xeee10a10, enc}, [&](Cpu& c) { c.r[0] = fpscr; setS(c, 1, fbits(in)); });
    return S(s.cpu(), 0);
  };
  CHECK_EQ(cvt(0xeebd0ae0, 3e9f), 0x7fffffffu);               // vcvt.s32.f32 saturates
  CHECK_EQ(cvt(0xeebd0ae0, -3e9f), 0x80000000u);
  CHECK_EQ(cvt(0xeebd0ae0, NAN), 0u);                         // NaN -> 0
  CHECK_EQ(cvt(0xeebd0ae0, -2.7f), uint32_t(-2));             // truncates
  CHECK_EQ(cvt(0xeebc0ae0, -1.5f), 0u);                       // vcvt.u32.f32 of negative
  CHECK_EQ(cvt(0xeebd0a60, 2.5f), 2u);                        // vcvtr: round to nearest even
  CHECK_EQ(cvt(0xeebd0a60, -2.2f, 2u << 22), uint32_t(-3));   // vcvtr with FPSCR.RMode = towards -inf
  Snippet i2f({0xeeb80ae0}, [](Cpu& c) { setS(c, 1, uint32_t(-7)); });  // vcvt.f32.s32
  CHECK_EQ(S(i2f.cpu(), 0), fbits(-7.0f));
  Snippet fix({0xeebe0acc}, [](Cpu& c) { setS(c, 0, fbits(1.75f)); });  // vcvt.s32.f32 s0, s0, #8
  CHECK_EQ(S(fix.cpu(), 0), 448u);
  Snippet s2d({0xeeb70ac1}, [](Cpu& c) { setS(c, 2, fbits(0.1f)); });   // vcvt.f64.f32 d0, s2
  CHECK_EQ(s2d.cpu().d[0], dbits(double(0.1f)));
  Snippet d2s({0xeeb70bc1}, [](Cpu& c) { c.d[1] = dbits(0.1); });        // vcvt.f32.f64 s0, d1
  CHECK_EQ(S(d2s.cpu(), 0), fbits(0.1f));
}

TEST(vfp_compare_and_vmrs) {
  // vcmp.f32 s0, s1; vmrs APSR_nzcv, fpscr
  Snippet lt({0xeeb40a60, 0xeef1fa10}, [](Cpu& c) { setS(c, 0, fbits(1.0f)); setS(c, 1, fbits(2.0f)); });
  CHECK_EQ(lt.cpu().n, 1); CHECK_EQ(lt.cpu().z, 0); CHECK_EQ(lt.cpu().c, 0); CHECK_EQ(lt.cpu().v, 0);
  Snippet un({0xeeb40a60, 0xeef1fa10}, [](Cpu& c) { setS(c, 0, 0x7fc00000); setS(c, 1, fbits(2.0f)); });
  CHECK_EQ(un.cpu().n, 0); CHECK_EQ(un.cpu().z, 0); CHECK_EQ(un.cpu().c, 1); CHECK_EQ(un.cpu().v, 1);
  Snippet eq({0xeeb40a60, 0xeef1fa10}, [](Cpu& c) { setS(c, 0, 0x80000000); setS(c, 1, 0); });  // -0 == +0
  CHECK_EQ(eq.cpu().z, 1); CHECK_EQ(eq.cpu().c, 1);
}

TEST(vfp_immediates_fma_half) {
  Snippet imm({0xeeb70a08, 0xeeb80b00});  // vmov.f32 s0,#1.5 ; vmov.f64 d0,#-2.0 (overwrites s0/s1)
  CHECK_EQ(imm.cpu().d[0], 0xc000000000000000ull);
  Snippet imm1({0xeeb70a08});
  CHECK_EQ(S(imm1.cpu(), 0), 0x3fc00000u);
  // Fused multiply-add rounds once: (1+2^-12)^2 - (1+2^-11) = 2^-24 exactly; unfused gives 0.
  Snippet fma({0xeea00a81}, [](Cpu& c) { setS(c, 0, 0xbf801000); setS(c, 1, 0x3f800800); setS(c, 2, 0x3f800800); });
  CHECK_EQ(S(fma.cpu(), 0), 0x33800000u);
  Snippet to_half({0xeeb30a60}, [](Cpu& c) { setS(c, 0, 0xdead0000); setS(c, 1, fbits(1.0f)); });  // vcvtb.f16.f32
  CHECK_EQ(S(to_half.cpu(), 0), 0xdead3c00u);  // only the bottom half changes
  Snippet big({0xeeb30a60}, [](Cpu& c) { setS(c, 1, fbits(65504.0f)); });
  CHECK_EQ(S(big.cpu(), 0) & 0xffff, 0x7bffu);
  Snippet tiny({0xeeb30a60}, [](Cpu& c) { setS(c, 1, fbits(1e-7f)); });  // half denormal
  CHECK_EQ(S(tiny.cpu(), 0) & 0xffff, 0x0002u);
  Snippet from_half({0xeeb20a60}, [](Cpu& c) { setS(c, 1, 0xc000); });  // vcvtb.f32.f16
  CHECK_EQ(S(from_half.cpu(), 0), fbits(-2.0f));
}

TEST(vfp_register_transfers) {
  Snippet a({0xec410b10}, [](Cpu& c) { c.r[0] = 0x11111111; c.r[1] = 0x22222222; });
  CHECK_EQ(a.cpu().d[0], 0x2222222211111111ull);
  Snippet b({0xec510b10}, [](Cpu& c) { c.d[0] = 0x4444444433333333ull; });  // vmov r0, r1, d0
  CHECK_EQ(b.cpu().r[0], 0x33333333u); CHECK_EQ(b.cpu().r[1], 0x44444444u);
  Snippet s0({0xee000a10, 0xee100a10}, [](Cpu& c) { c.r[0] = 0xabcdef01; });  // vmov s0,r0; vmov r0,s0
  CHECK_EQ(S(s0.cpu(), 0), 0xabcdef01u);
  Snippet ld({0xed920b02}, [](Cpu& c) { c.r[2] = kData; }, 0);  // vldr d0, [r2, #8]
  ld.p.mem.write<uint64_t>(kData + 8, 0x0123456789abcdefull);
  step(ld.p);
  CHECK_EQ(ld.cpu().d[0], 0x0123456789abcdefull);
  // vpush {d8,d9}; vpop {d8,d9}
  Snippet pp({0xed2d8b04, 0xecbd8b04}, [](Cpu& c) { c.d[8] = 8; c.d[9] = 9; });
  CHECK_EQ(pp.cpu().r[13], kStackTop);
  CHECK_EQ(pp.p.mem.read<uint64_t>(kStackTop - 16), 8u);
  CHECK_EQ(pp.p.mem.read<uint64_t>(kStackTop - 8), 9u);
}

// ---- NEON -------------------------------------------------------------------

TEST(neon_integer_and_saturation) {
  Snippet add({0xf2020844}, [](Cpu& c) {  // vadd.i8 q0, q1, q2
    c.d[2] = 0x0102030405060708ull; c.d[3] = 0xff00ff00ff00ff00ull;
    c.d[4] = 0x1010101010101010ull; c.d[5] = 0x0101010101010101ull;
  });
  CHECK_EQ(add.cpu().d[0], 0x1112131415161718ull);
  CHECK_EQ(add.cpu().d[1], 0x0001000100010001ull);
  Snippet qadd({0xf3010012}, [](Cpu& c) { c.d[1] = 0xf0f0f0f0f0f0f0f0ull; c.d[2] = 0x2020202020202020ull; });
  CHECK_EQ(qadd.cpu().d[0], 0xffffffffffffffffull);  // vqadd.u8 saturates...
  CHECK_EQ(qadd.cpu().fpscr >> 27 & 1, 1u);          // ...and sets FPSCR.QC
  Snippet imm({0xf387025f});  // vmov.i32 q0, #0xff00
  CHECK_EQ(imm.cpu().d[0], 0x0000ff000000ff00ull); CHECK_EQ(imm.cpu().d[1], 0x0000ff000000ff00ull);
  Snippet lane({0xeed00b70}, [](Cpu& c) { c.d[0] = 0x00000000f1000000ull; });  // vmov.u8 r0, d0[3]
  CHECK_EQ(lane.cpu().r[0], 0xf1u);
  Snippet dup({0xeea00b30}, [](Cpu& c) { c.r[0] = 0x1234abcd; });  // vdup.16 q0, r0
  CHECK_EQ(dup.cpu().d[0], 0xabcdabcdabcdabcdull); CHECK_EQ(dup.cpu().d[1], 0xabcdabcdabcdabcdull);
  Snippet shrn({0xf28c0812}, [](Cpu& c) { c.d[2] = 0x0ff0123400100abcull; c.d[3] = 0; });  // vshrn.i16 d0,q1,#4
  CHECK_EQ(shrn.cpu().d[0], 0x00000000ff2301abull);
  Snippet mull({0xf3820c03}, [](Cpu& c) { c.d[2] = 0xff02; c.d[3] = 0xff03; });  // vmull.u8 q0, d2, d3
  CHECK_EQ(mull.cpu().d[0], 0x00000000fe010006ull);
}

TEST(neon_float_estimates) {
  Snippet r({0xf3bb0501}, [](Cpu& c) { c.d[1] = uint64_t(fbits(1.0f)) | uint64_t(fbits(4.0f)) << 32; });  // vrecpe.f32
  CHECK_EQ(uint32_t(r.cpu().d[0]), 0x3f7f8000u);          // 0.998046875, as on hardware
  CHECK_EQ(uint32_t(r.cpu().d[0] >> 32), 0x3e7f8000u);    // ~0.25
  Snippet q({0xf3bb0581}, [](Cpu& c) { c.d[1] = uint64_t(fbits(1.0f)) | uint64_t(fbits(4.0f)) << 32; });  // vrsqrte.f32
  CHECK_EQ(uint32_t(q.cpu().d[0]), 0x3f7f8000u);
  CHECK_EQ(uint32_t(q.cpu().d[0] >> 32), 0x3eff8000u);    // ~0.5
}

TEST(neon_loads_and_permutes) {
  Snippet ld({0xf4220a0d}, [](Cpu& c) { c.r[2] = kData; }, 0);  // vld1.8 {d0,d1}, [r2]!
  for (int i = 0; i < 16; ++i) ld.p.mem.write<uint8_t>(kData + uint32_t(i), uint8_t(i));
  step(ld.p);
  CHECK_EQ(ld.cpu().d[0], 0x0706050403020100ull); CHECK_EQ(ld.cpu().d[1], 0x0f0e0d0c0b0a0908ull);
  CHECK_EQ(ld.cpu().r[2], kData + 16);
  Snippet ld3({0xf422040f}, [](Cpu& c) { c.r[2] = kData; }, 0);  // vld3.8 {d0,d1,d2}, [r2]
  for (int i = 0; i < 24; ++i) ld3.p.mem.write<uint8_t>(kData + uint32_t(i), uint8_t(i));
  step(ld3.p);
  CHECK_EQ(ld3.cpu().d[0], 0x15120f0c09060300ull);  // elements 0, 3, 6, ...
  CHECK_EQ(ld3.cpu().d[1], 0x1613100d0a070401ull);
  CHECK_EQ(ld3.cpu().d[2], 0x1714110e0b080502ull);
  Snippet ext({0xf2b20344}, [](Cpu& c) {  // vext.8 q0, q1, q2, #3
    c.d[2] = 0x0706050403020100ull; c.d[3] = 0x0f0e0d0c0b0a0908ull;
    c.d[4] = 0x1716151413121110ull; c.d[5] = 0x1f1e1d1c1b1a1918ull;
  });
  CHECK_EQ(ext.cpu().d[0], 0x0a09080706050403ull); CHECK_EQ(ext.cpu().d[1], 0x1211100f0e0d0c0bull);
  Snippet tbl({0xf3b20904}, [](Cpu& c) {  // vtbl.8 d0, {d2,d3}, d4
    c.d[2] = 0x0706050403020100ull; c.d[3] = 0x0f0e0d0c0b0a0908ull;
    c.d[4] = 0x00ff100f0e010203ull;  // 0x10 and 0xff are out of range -> 0
  });
  CHECK_EQ(tbl.cpu().d[0], 0x0000000f0e010203ull);
  Snippet zip({0xf3b20181}, [](Cpu& c) { c.d[0] = 0x0706050403020100ull; c.d[1] = 0x1716151413121110ull; });
  CHECK_EQ(zip.cpu().d[0], 0x1303120211011000ull); CHECK_EQ(zip.cpu().d[1], 0x1707160615051404ull);
}

}  // namespace

int main() {
  for (auto& [name, fn] : g_tests) {
    int before = g_failures;
    fn();
    std::printf("%s %s\n", g_failures == before ? "ok  " : "FAIL", name);
  }
  std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
  return g_failures ? 1 : 0;
}
