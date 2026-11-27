// SPDX-License-Identifier: Apache-2.0
//
// A tiny runtime so the same test program builds two ways:
//   * natively on the host, against libc, which produces the expected output
//   * as a freestanding static 32-bit ARM executable (-DOLDDOG_GUEST) that
//     talks to the kernel through raw `svc #0`, which oldrun runs
// The differential test checks that both print exactly the same thing.
#pragma once

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>

#ifdef OLDDOG_GUEST

// Raw syscall: rt_syscall(nr, a..f). Written in assembly because in Thumb code
// r7 is the frame pointer and can't be claimed by an inline-asm constraint.
// The same unified-syntax source assembles as ARM or Thumb-2.
int32_t rt_syscall(int32_t nr, int32_t a, int32_t b, int32_t c, int32_t d, int32_t e, int32_t f);
#ifdef __thumb__
#define RT_FUNC_MODE ".thumb\n.thumb_func\n"
#else
#define RT_FUNC_MODE ".arm\n"
#endif
__asm__(".text\n.syntax unified\n.global rt_syscall\n.type rt_syscall, %function\n" RT_FUNC_MODE
        "rt_syscall:\n"
        "  push {r4, r5, r7, lr}\n"
        "  mov r7, r0\n"
        "  mov r0, r1\n"
        "  mov r1, r2\n"
        "  mov r2, r3\n"
        "  ldr r3, [sp, #16]\n"
        "  ldr r4, [sp, #20]\n"
        "  ldr r5, [sp, #24]\n"
        "  svc #0\n"
        "  pop {r4, r5, r7, pc}\n");
static inline void rt_write(const void* p, size_t n) { rt_syscall(4, 1, (int32_t)(uintptr_t)p, (int32_t)n, 0, 0, 0); }
static inline __attribute__((noreturn)) void rt_exit(int code) {
  rt_syscall(248, code, 0, 0, 0, 0, 0);
  for (;;) {}
}
static inline void* rt_alloc(size_t n) {  // mmap2(NULL, n, RW, PRIVATE|ANON, -1, 0)
  return (void*)(uintptr_t)rt_syscall(192, 0, (int32_t)n, 3, 0x22, -1, 0);
}

// The compiler may emit calls to these even in freestanding code.
void* memcpy(void* d, const void* s, size_t n) {
  unsigned char* dd = (unsigned char*)d;
  const unsigned char* ss = (const unsigned char*)s;
  while (n--) *dd++ = *ss++;
  return d;
}
void* memmove(void* d, const void* s, size_t n) {
  unsigned char* dd = (unsigned char*)d;
  const unsigned char* ss = (const unsigned char*)s;
  if (dd < ss) while (n--) *dd++ = *ss++;
  else while (n--) dd[n] = ss[n];
  return d;
}
void* memset(void* d, int c, size_t n) {
  unsigned char* dd = (unsigned char*)d;
  while (n--) *dd++ = (unsigned char)c;
  return d;
}
int memcmp(const void* a, const void* b, size_t n) {
  const unsigned char *x = (const unsigned char*)a, *y = (const unsigned char*)b;
  for (; n; --n, ++x, ++y) if (*x != *y) return *x - *y;
  return 0;
}
// ARM EABI helpers (note __aeabi_memset's argument order: dest, n, c).
void __aeabi_memcpy(void* d, const void* s, size_t n) { memcpy(d, s, n); }
void __aeabi_memcpy4(void* d, const void* s, size_t n) { memcpy(d, s, n); }
void __aeabi_memcpy8(void* d, const void* s, size_t n) { memcpy(d, s, n); }
void __aeabi_memmove(void* d, const void* s, size_t n) { memmove(d, s, n); }
void __aeabi_memmove4(void* d, const void* s, size_t n) { memmove(d, s, n); }
void __aeabi_memmove8(void* d, const void* s, size_t n) { memmove(d, s, n); }
void __aeabi_memset(void* d, size_t n, int c) { memset(d, c, n); }
void __aeabi_memset4(void* d, size_t n, int c) { memset(d, c, n); }
void __aeabi_memset8(void* d, size_t n, int c) { memset(d, c, n); }
void __aeabi_memclr(void* d, size_t n) { memset(d, 0, n); }
void __aeabi_memclr4(void* d, size_t n) { memset(d, 0, n); }
void __aeabi_memclr8(void* d, size_t n) { memset(d, 0, n); }

int main(int argc, char** argv);
__attribute__((used)) void rt_start(uint32_t* sp) {
  rt_exit(main((int)sp[0], (char**)(sp + 1)));
}
__asm__(".text\n.syntax unified\n.global _start\n.type _start, %function\n" RT_FUNC_MODE
        "_start:\n  mov r0, sp\n  bl rt_start\n");

#else  // host

#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
static inline void rt_write(const void* p, size_t n) { (void)!write(1, p, n); }
static inline void* rt_alloc(size_t n) {
  return mmap(0, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
}

#endif

// ---- formatted output (identical code on both sides) -----------------------

static inline size_t rt_strlen(const char* s) {
  size_t n = 0;
  while (s[n]) ++n;
  return n;
}

// Supports %s %c %d %u %x and %Q (uint64_t as 16 hex digits).
static inline void rt_printf(const char* fmt, ...) {
  char buf[512];
  size_t n = 0;
  va_list ap;
  va_start(ap, fmt);
  for (const char* f = fmt; *f && n < sizeof buf - 40; ++f) {
    if (*f != '%') { buf[n++] = *f; continue; }
    char tmp[24];
    int t = 0;
    switch (*++f) {
      case 's': for (const char* s = va_arg(ap, const char*); *s && n < sizeof buf - 40; ++s) buf[n++] = *s; break;
      case 'c': buf[n++] = (char)va_arg(ap, int); break;
      case 'd': {
        int32_t v = va_arg(ap, int32_t);
        uint32_t u = v < 0 ? 0u - (uint32_t)v : (uint32_t)v;
        if (v < 0) buf[n++] = '-';
        do { tmp[t++] = (char)('0' + u % 10); u /= 10; } while (u);
        while (t) buf[n++] = tmp[--t];
        break;
      }
      case 'u': {
        uint32_t u = va_arg(ap, uint32_t);
        do { tmp[t++] = (char)('0' + u % 10); u /= 10; } while (u);
        while (t) buf[n++] = tmp[--t];
        break;
      }
      case 'x': {
        uint32_t u = va_arg(ap, uint32_t);
        for (int i = 7; i >= 0; --i) buf[n++] = "0123456789abcdef"[(u >> (4 * i)) & 0xf];
        break;
      }
      case 'Q': {
        uint64_t u = va_arg(ap, uint64_t);
        for (int i = 15; i >= 0; --i) buf[n++] = "0123456789abcdef"[(u >> (4 * i)) & 0xf];
        break;
      }
      case '%': buf[n++] = '%'; break;
    }
  }
  va_end(ap);
  rt_write(buf, n);
}

// Order-sensitive hash used by the tests to fold many results into one line.
static inline uint32_t rt_mix(uint32_t h, uint32_t v) {
  h ^= v;
  h *= 0x9e3779b1u;
  return (h << 13) | (h >> 19);
}
