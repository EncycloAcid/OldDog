// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "process.h"

namespace olddog {

// Argument words for a call into guest code, laid out by the AAPCS rules
// Android's softfp armeabi-v7a ABI uses: 32-bit values take one word,
// 64-bit values take an even-aligned pair, the first four words go in r0-r3
// and the rest on the stack.
class GuestArgs {
 public:
  GuestArgs& u32(uint32_t v) { words_.push_back(v); return *this; }
  GuestArgs& f32(float f);
  GuestArgs& u64(uint64_t v) {
    if (words_.size() & 1) words_.push_back(0);
    words_.push_back(uint32_t(v));
    words_.push_back(uint32_t(v >> 32));
    return *this;
  }
  GuestArgs& f64(double d);
  const std::vector<uint32_t>& words() const { return words_; }

 private:
  std::vector<uint32_t> words_;
};

// A guest Android process that host code can call into: the real bionic
// linker and libc plus olddog-loader (guest/loader.c), with
//   * dlopen/dlsym of guest libraries,
//   * calls from host to guest functions (call), on a guest thread borrowed
//     for the calling host thread, and
//   * host services ("thunks") that guest code can call like functions.
// This is what the JNI bridge and, later, the graphics/audio bridges sit on.
class GuestRuntime {
 public:
  // root: Android system tree. loader: guest path of olddog-loader.
  static std::unique_ptr<GuestRuntime> create(const std::string& root, const std::string& loader, std::string* error);
  ~GuestRuntime();

  // Calls a guest function (bit 0 set = Thumb) and returns r0 | r1 << 32.
  // Runs on the calling host thread, using a guest thread borrowed for it.
  uint64_t call(uint32_t fn, const GuestArgs& args = GuestArgs());
  // Same, on a specific guest thread (used from inside host services).
  uint64_t call_on(Process& t, uint32_t fn, const GuestArgs& args);

  uint32_t dlopen(const std::string& guest_path, std::string* error);
  uint32_t dlsym(uint32_t handle, const std::string& symbol);

  // A host service guest code can call: returns the guest address of a
  // function that, when called, runs `fn` on the calling guest thread with
  // its arguments in t.cpu.r[0..3] (and on its stack); whatever fn leaves in
  // r0/r1 is the return value.
  uint32_t make_thunk(std::function<void(Process& t)> fn);

  // Guest-visible memory owned by the host (strings and arrays the bridge
  // hands to guest code).
  uint32_t heap_alloc(uint32_t size);
  void heap_free(uint32_t addr);
  uint32_t heap_strdup(const std::string& s);

  GuestMemory& mem() { return main_->mem; }
  Process& main_thread() { return *main_; }
  // The guest thread this host thread uses for calls (created on first use).
  Process& context();
  const std::string& last_error() const { return error_; }

 private:
  GuestRuntime() = default;
  void dispatch(Process& t, uint32_t id);
  void fail(Process& t, const std::string& why);

  Process* main_ = nullptr;
  std::vector<std::function<void(Process&)>> thunks_;
  uint32_t thunk_page_ = 0;
  uint32_t return_thunk_ = 0;
  std::mutex thunks_lock_;

  // Values the loader reports.
  uint32_t fn_dlopen_ = 0, fn_dlsym_ = 0, fn_dlerror_ = 0;

  // Loader command channel and parked guest threads.
  std::mutex lock_;
  std::condition_variable cv_;
  bool ready_ = false, dead_ = false;
  std::vector<uint32_t> commands_;
  std::vector<Process*> parked_;

  // Bridge heap: first-fit over one guest mapping.
  std::mutex heap_lock_;
  uint32_t heap_base_ = 0, heap_size_ = 0;
  std::map<uint32_t, uint32_t> heap_free_;  // addr -> size
  std::map<uint32_t, uint32_t> heap_used_;  // addr -> size

  std::string error_;
};

}  // namespace olddog
