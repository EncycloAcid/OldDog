// SPDX-License-Identifier: Apache-2.0
// Runs inside the container: tries to take away the box's root fd (900)
// the ways real programs do, then checks that paths still resolve.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/syscall.h>
#include <unistd.h>

static int can_open(void) {
  int fd = open("/system/build.prop", O_RDONLY);
  if (fd < 0) return 0;
  close(fd);
  return 1;
}

int main(void) {
  int ok = can_open();
  int c = close(900);
  ok &= can_open();
  int d = dup2(1, 900);
  int d_err = errno;
  ok &= can_open();
  long cr = syscall(SYS_close_range, 3, ~0u, 0);  // daemons close everything above stderr
  ok &= can_open();
  printf("close=%d dup2=%d(%s) close_range=%ld paths_ok=%d\n", c, d, d_err == EBUSY ? "EBUSY" : "?", cr, ok);
  return ok ? 0 : 1;
}
