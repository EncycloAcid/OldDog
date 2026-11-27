// SPDX-License-Identifier: Apache-2.0
// Calls, recursion, jump tables, function pointers, varargs, state machines.
#include "tinyrt.h"

static uint32_t fib(uint32_t n) { return n < 2 ? n : fib(n - 1) + fib(n - 2); }

static uint32_t ackermann(uint32_t m, uint32_t n) {
  if (m == 0) return n + 1;
  if (n == 0) return ackermann(m - 1, 1);
  return ackermann(m - 1, ackermann(m, n - 1));
}

static int is_even(uint32_t n);
static int is_odd(uint32_t n) { return n == 0 ? 0 : is_even(n - 1); }
static int is_even(uint32_t n) { return n == 0 ? 1 : is_odd(n - 1); }

__attribute__((noinline)) static uint32_t dense_switch(uint32_t x) {
  switch (x % 12) {  // big enough to become a jump table
    case 0: return x * 3;
    case 1: return x + 17;
    case 2: return x ^ 0xdeadbeef;
    case 3: return x >> 3;
    case 4: return x << 5;
    case 5: return ~x;
    case 6: return x * x;
    case 7: return x - 1000;
    case 8: return x | 0xf0f0;
    case 9: return x & 0x0ff0;
    case 10: return x / 3;
    default: return 42;
  }
}

typedef uint32_t (*op_fn)(uint32_t, uint32_t);
static uint32_t op_add(uint32_t a, uint32_t b) { return a + b; }
static uint32_t op_sub(uint32_t a, uint32_t b) { return a - b; }
static uint32_t op_mul(uint32_t a, uint32_t b) { return a * b; }
static uint32_t op_xor(uint32_t a, uint32_t b) { return a ^ b; }
static op_fn volatile ops[] = {op_add, op_sub, op_mul, op_xor};

static int32_t sum_varargs(int count, ...) {
  va_list ap;
  va_start(ap, count);
  int32_t s = 0;
  for (int i = 0; i < count; ++i) s += va_arg(ap, int32_t) * (i + 1);
  va_end(ap);
  return s;
}

static uint64_t sum64_varargs(int count, ...) {  // 64-bit args are 8-byte aligned on the stack
  va_list ap;
  va_start(ap, count);
  uint64_t s = 0;
  for (int i = 0; i < count; ++i) s = s * 31 + va_arg(ap, uint64_t);
  va_end(ap);
  return s;
}

// Many arguments: forces stack-passed parameters.
__attribute__((noinline)) static uint32_t many_args(uint32_t a, uint32_t b, uint32_t c, uint32_t d, uint32_t e,
                                                    uint32_t f, uint32_t g, uint64_t h, uint32_t i) {
  return a + 2 * b + 3 * c + 4 * d + 5 * e + 6 * f + 7 * g + (uint32_t)(h >> 7) + 9 * i;
}

static int count_words(const char* s) {  // tiny state machine
  enum { OUT, IN } st = OUT;
  int n = 0;
  for (; *s; ++s) {
    int space = *s == ' ' || *s == '\n' || *s == '\t';
    if (st == OUT && !space) { st = IN; ++n; }
    else if (st == IN && space) st = OUT;
  }
  return n;
}

int main(int argc, char** argv) {
  (void)argc;
  (void)argv;
  rt_printf("fib(24)       %u\n", fib(24));
  rt_printf("ackermann     %u\n", ackermann(2, 300));
  rt_printf("even/odd      %d %d\n", is_even(1001), is_odd(777));

  uint32_t h = 0;
  for (uint32_t i = 0; i < 5000; ++i) h = rt_mix(h, dense_switch(i * 2654435761u));
  rt_printf("switch        %x\n", h);

  uint32_t acc = 1;
  for (uint32_t i = 0; i < 1000; ++i) acc = ops[i & 3](acc, i * 7 + 1);
  rt_printf("fnptr         %x\n", acc);

  rt_printf("varargs       %d\n", sum_varargs(6, 1, -2, 3, -4, 5, 100000));
  rt_printf("varargs64     %Q\n", sum64_varargs(4, 0x1122334455667788ull, 3ull, 0xffffffffffffffffull, 77ull));
  rt_printf("many_args     %u\n", many_args(1, 2, 3, 4, 5, 6, 7, 0x123456789abull, 9));
  rt_printf("words         %d\n", count_words("  new tricks\tfor an\nold   dog "));

  // Nested loops with early exits (predication and branches at -O2).
  uint32_t primes = 0;
  for (uint32_t n = 2; n < 3000; ++n) {
    int prime = 1;
    for (uint32_t d = 2; d * d <= n; ++d)
      if (n % d == 0) { prime = 0; break; }
    primes += (uint32_t)prime;
  }
  rt_printf("primes<3000   %u\n", primes);
  return 3;
}
