// SPDX-License-Identifier: Apache-2.0
#include "tinyrt.h"

int main(int argc, char** argv) {
  (void)argv;
  rt_printf("Hello from 32-bit ARM! argc=%d\n", argc);
  return 7;  // exit codes must match too
}
