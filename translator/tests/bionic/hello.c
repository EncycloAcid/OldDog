// SPDX-License-Identifier: Apache-2.0
// A program built against Android's real bionic: stdio, malloc, qsort,
// floating-point formatting and parsing, libm, environment, atexit.
#include "bionic.h"  // translator/guest/bionic.h

static int cmp(const void* a, const void* b) { return *(const int*)a - *(const int*)b; }
static void bye(void) { printf("atexit handler ran\n"); }
static int constructed;
__attribute__((constructor)) static void ctor(void) { constructed = 42; }

int main(int argc, char** argv, char** envp) {
  (void)envp;
  atexit(bye);
  printf("hello from bionic, argc=%d, argv[1]=%s\n", argc, argc > 1 ? argv[1] : "(none)");
  printf("constructor value %d\n", constructed);
  int* v = malloc(10 * sizeof(int));
  for (int i = 0; i < 10; ++i) v[i] = (i * 7919) % 31;
  qsort(v, 10, sizeof(int), cmp);
  printf("sorted:");
  for (int i = 0; i < 10; ++i) printf(" %d", v[i]);
  printf("\n");
  v = realloc(v, 1000 * sizeof(int));
  free(v);
  char buf[64];
  snprintf(buf, sizeof buf, "%.6f %e %g", 3.14159265358979, 6.02214076e23, 0.1 + 0.2);
  printf("formatted: %s\n", buf);
  printf("parsed: %.3f %ld\n", strtod("2.5e3", 0), strtol("-0x1f", 0, 16));
  printf("libm: sin(1)=%.12f sqrt(2)=%.12f pow(2,0.5)=%.12f sinf(0.5)=%.6f\n", sin(1.0), sqrt(2.0), pow(2.0, 0.5),
         (double)sinf(0.5f));
  printf("ANDROID_ROOT=%s\n", getenv("ANDROID_ROOT"));
  return 3;
}
