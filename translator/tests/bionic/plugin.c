// SPDX-License-Identifier: Apache-2.0
// A shared library loaded with dlopen, the way Java's System.loadLibrary
// loads a game's native code. It has a constructor, uses libm and calls back
// into its host.
#include "bionic.h"  // translator/guest/bionic.h

static int loaded;
__attribute__((constructor)) static void on_load(void) { loaded = 1; }

int plugin_loaded(void) { return loaded; }
int plugin_add(int a, int b) { return a + b; }
double plugin_hypot(double x, double y) { return sqrt(x * x + y * y); }
void plugin_call_back(void (*cb)(const char*)) { cb("called back from the plugin"); }

// What a JNI library exports; the real one takes a JavaVM*.
int JNI_OnLoad(void* vm, void* reserved) {
  (void)vm;
  (void)reserved;
  return 0x00010006;  // JNI_VERSION_1_6
}
