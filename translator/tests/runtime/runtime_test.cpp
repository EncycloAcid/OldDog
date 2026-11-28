// SPDX-License-Identifier: Apache-2.0
// Host program driving guest code through GuestRuntime.
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <unistd.h>

#include "runtime.h"

using namespace olddog;

int main(int argc, char** argv) {
  if (argc < 3) {
    std::fprintf(stderr, "usage: runtime_test SYSROOT LOADER_GUEST_PATH\n");
    return 2;
  }
  std::string error;
  auto rt = GuestRuntime::create(argv[1], argv[2], &error);
  if (!rt) {
    std::printf("create failed: %s\n", error.c_str());
    return 1;
  }
  std::printf("guest runtime up\n");

  uint32_t h = rt->dlopen("/data/local/tmp/olddog/libplugin.so", &error);
  if (!h) {
    std::printf("dlopen failed: %s\n", error.c_str());
    return 1;
  }
  uint32_t missing = rt->dlopen("/data/local/tmp/olddog/libnope.so", &error);
  std::printf("missing library: %s\n", missing ? "loaded?!" : "not found (ok)");

  uint32_t add = rt->dlsym(h, "plugin_add"), hyp = rt->dlsym(h, "plugin_hypot"), cb = rt->dlsym(h, "plugin_call_back");
  std::printf("plugin_add(40, 2) = %d\n", int32_t(rt->call(add, GuestArgs().u32(40).u32(2))));
  uint64_t bits = rt->call(hyp, GuestArgs().f64(3.0).f64(4.0));
  double d;
  std::memcpy(&d, &bits, 8);
  std::printf("plugin_hypot(3, 4) = %.1f\n", d);

  // A host function the guest calls back.
  std::string got;
  uint32_t thunk = rt->make_thunk([&](Process& t) {
    got = reinterpret_cast<const char*>(t.mem.host(t.cpu.r[0]));
  });
  rt->call(cb, GuestArgs().u32(thunk));
  std::printf("host thunk got: %s\n", got.c_str());

  // Several host threads calling in at once, each on its own guest thread.
  std::vector<std::thread> ts;
  std::vector<int> results(4);
  for (int i = 0; i < 4; ++i)
    ts.emplace_back([&, i] {
      int sum = 0;
      for (int k = 0; k < 200; ++k) sum = int(rt->call(add, GuestArgs().u32(uint32_t(sum)).u32(uint32_t(i + 1))));
      results[size_t(i)] = sum;
    });
  for (auto& t : ts) t.join();
  std::printf("parallel results: %d %d %d %d\n", results[0], results[1], results[2], results[3]);
  std::fflush(stdout);
  _exit(0);  // guest threads are parked forever; don't wait for them
}
