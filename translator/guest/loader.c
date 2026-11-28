// SPDX-License-Identifier: Apache-2.0
//
// olddog-loader: the guest-side half of GuestRuntime (src/runtime.h).
//
// It runs as an ordinary Android program under the real bionic linker, so
// everything it hands the host is set up exactly as on a device: dlopen and
// dlsym from the real linker, and guest threads made by the real
// pthread_create, with proper TLS. Build it in ARM state: the host service
// calls are `svc #0xd0xxxx`, which needs the 24-bit ARM immediate.
#include "bionic.h"

#if defined(__thumb__)
#error "olddog-loader must be built with -marm"
#endif

struct services {
  void* dlopen;
  void* dlsym;
  void* dlerror;
  void* dlclose;
  void* malloc;
  void* free;
};

// Host service numbers; keep in sync with runtime.cpp.
#define OLDDOG_READY 1         // r0 = struct services*
#define OLDDOG_WAIT_COMMAND 2  // returns a command
#define OLDDOG_PARK 3          // this thread becomes a context for host calls

#define HOST_CALL(n, arg)                                                   \
  ({                                                                        \
    register unsigned r0 __asm__("r0") = (unsigned)(arg);                   \
    __asm__ volatile("svc #(0xd00000 + " #n ")" : "+r"(r0) : : "memory", "lr"); \
    r0;                                                                     \
  })

static void* park(void* arg) {
  (void)arg;
  HOST_CALL(3, 0);  // never returns: the host borrows this thread from now on
  return 0;
}

int main(int argc, char** argv, char** envp) {
  (void)argc;
  (void)argv;
  (void)envp;
  static struct services s;
  s.dlopen = (void*)dlopen;
  s.dlsym = (void*)dlsym;
  s.dlerror = (void*)dlerror;
  s.dlclose = (void*)dlclose;
  s.malloc = (void*)malloc;
  s.free = (void*)free;
  HOST_CALL(1, &s);
  for (;;) {
    unsigned cmd = HOST_CALL(2, 0);
    if (cmd == 1) {  // make another thread the host can borrow
      pthread_t t;
      pthread_create(&t, 0, park, 0);
      pthread_detach(t);
    } else if (cmd == 2) {
      return 0;
    }
  }
}
