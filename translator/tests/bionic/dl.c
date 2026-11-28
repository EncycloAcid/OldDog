// SPDX-License-Identifier: Apache-2.0
// Loads plugin.so with dlopen/dlsym, as the game loader will load a game's .so.
#include "bionic.h"  // translator/guest/bionic.h

static void cb(const char* msg) { printf("host got: %s\n", msg); }

int main(int argc, char** argv, char** envp) {
  (void)argc;
  (void)envp;
  void* missing = dlopen("libdoes-not-exist.so", RTLD_NOW);
  printf("missing library: %s\n", missing ? "loaded?!" : "not found (ok)");

  char path[256];
  snprintf(path, sizeof path, "%s", argv[1]);
  void* h = dlopen(path, RTLD_NOW);
  if (!h) {
    printf("dlopen failed: %s\n", dlerror());
    return 1;
  }
  int (*loaded)(void) = (int (*)(void))dlsym(h, "plugin_loaded");
  int (*add)(int, int) = (int (*)(int, int))dlsym(h, "plugin_add");
  double (*hyp)(double, double) = (double (*)(double, double))dlsym(h, "plugin_hypot");
  void (*call_back)(void (*)(const char*)) = (void (*)(void (*)(const char*)))dlsym(h, "plugin_call_back");
  int (*onload)(void*, void*) = (int (*)(void*, void*))dlsym(h, "JNI_OnLoad");
  printf("constructor ran: %d\n", loaded());
  printf("plugin_add(40, 2) = %d\n", add(40, 2));
  printf("plugin_hypot(3, 4) = %.1f\n", hyp(3.0, 4.0));
  call_back(cb);
  printf("JNI_OnLoad returned 0x%x\n", onload(0, 0));
  printf("missing symbol: %s\n", dlsym(h, "no_such_symbol") ? "found?!" : "not found (ok)");
  printf("dlclose: %d\n", dlclose(h));
  return 0;
}
