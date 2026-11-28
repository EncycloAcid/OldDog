// SPDX-License-Identifier: Apache-2.0
#include "runtime.h"

#include <sys/syscall.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

#include "elf_loader.h"
#include "interpreter.h"
#include "signals.h"

namespace olddog {
namespace {

// Host service numbers shared with guest/loader.c.
enum : uint32_t { kReturn = 0, kReady = 1, kWaitCommand = 2, kPark = 3, kFirstUserThunk = 16 };
enum : uint32_t { kCmdSpawnThread = 1, kCmdQuit = 2 };
constexpr uint32_t kThunkPageSize = 64 * 1024;  // 8 bytes per thunk: 8192 thunks
constexpr uint32_t kHeapSize = 32u << 20;

thread_local std::map<const GuestRuntime*, Process*> t_contexts;

uint32_t f2u(float f) { uint32_t u; std::memcpy(&u, &f, 4); return u; }
uint64_t d2u(double d) { uint64_t u; std::memcpy(&u, &d, 8); return u; }

}  // namespace

GuestArgs& GuestArgs::f32(float f) { return u32(f2u(f)); }
GuestArgs& GuestArgs::f64(double d) { return u64(d2u(d)); }

std::unique_ptr<GuestRuntime> GuestRuntime::create(const std::string& root_in, const std::string& loader,
                                                   std::string* error) {
  std::unique_ptr<GuestRuntime> rt(new GuestRuntime);
  rt->main_ = new Process();  // owned for the life of the host process (threads may outlive us)
  Process& p = *rt->main_;
  char buf[4096];
  p.root = realpath(root_in.c_str(), buf) ? buf : root_in;
  install_fault_handler();

  std::vector<std::string> env = {"PATH=/system/bin", "ANDROID_ROOT=/system", "ANDROID_DATA=/data", "LANG=C"};
  if (!load_elf(p, p.root + loader, {loader}, env, error)) return nullptr;

  // One page of thunks: svc #(0xd00000 | id); bx lr
  rt->thunk_page_ = p.mem.map_anywhere(kThunkPageSize, kProtRead | kProtWrite | kProtExec);
  rt->heap_size_ = kHeapSize;
  rt->heap_base_ = p.mem.map_anywhere(kHeapSize, kProtRead | kProtWrite);
  if (!rt->thunk_page_ || !rt->heap_base_) {
    *error = "no room for the host bridge in the guest address space";
    return nullptr;
  }
  rt->heap_free_[rt->heap_base_] = kHeapSize;
  rt->thunks_.resize(kFirstUserThunk);
  for (uint32_t id = 0; id < kThunkPageSize / 8; ++id) {
    p.mem.write<uint32_t>(rt->thunk_page_ + id * 8, 0xef000000u | 0x00d00000u | id);  // svc
    p.mem.write<uint32_t>(rt->thunk_page_ + id * 8 + 4, 0xe12fff1eu);                // bx lr
  }
  rt->return_thunk_ = rt->thunk_page_ + kReturn * 8;
  GuestRuntime* self = rt.get();
  p.shared->thunk_handler = [self](Process& t, uint32_t id) { self->dispatch(t, id); };

  // The loader's main thread runs on its own host thread for good.
  std::thread([self] {
    Process& m = *self->main_;
    m.tid = int32_t(syscall(SYS_gettid));
    run(m);
    std::lock_guard<std::mutex> g(self->lock_);
    self->dead_ = true;
    if (!m.stop_message.empty()) self->error_ = m.stop_message;
    self->cv_.notify_all();
  }).detach();

  std::unique_lock<std::mutex> lk(rt->lock_);
  if (!rt->cv_.wait_for(lk, std::chrono::seconds(30), [&] { return rt->ready_ || rt->dead_; }) || !rt->ready_) {
    *error = "guest loader didn't start: " + (rt->error_.empty() ? std::string("timed out") : rt->error_);
    return nullptr;
  }
  return rt;
}

GuestRuntime::~GuestRuntime() {
  std::lock_guard<std::mutex> g(lock_);
  commands_.push_back(kCmdQuit);
  cv_.notify_all();
}

void GuestRuntime::fail(Process& t, const std::string& why) {
  t.halt(StopReason::kUnsupported, why);
}

void GuestRuntime::dispatch(Process& t, uint32_t id) {
  switch (id) {
    case kReturn:
      t.returning = true;
      return;
    case kReady: {
      const uint32_t s = t.cpu.r[0];
      fn_dlopen_ = t.mem.read<uint32_t>(s);
      fn_dlsym_ = t.mem.read<uint32_t>(s + 4);
      fn_dlerror_ = t.mem.read<uint32_t>(s + 8);
      std::lock_guard<std::mutex> g(lock_);
      ready_ = true;
      cv_.notify_all();
      return;
    }
    case kWaitCommand: {
      std::unique_lock<std::mutex> lk(lock_);
      cv_.wait(lk, [&] { return !commands_.empty(); });
      t.cpu.r[0] = commands_.front();
      commands_.erase(commands_.begin());
      return;
    }
    case kPark: {
      // Hand this guest thread (a real bionic pthread) to whichever host
      // thread asked for one, and keep its own host thread out of the way.
      std::unique_lock<std::mutex> lk(lock_);
      parked_.push_back(&t);
      cv_.notify_all();
      cv_.wait(lk, [] { return false; });
      return;
    }
  }
  std::function<void(Process&)> fn;
  {
    std::lock_guard<std::mutex> g(thunks_lock_);
    if (id < thunks_.size()) fn = thunks_[id];
  }
  if (!fn) return fail(t, "call to unknown host service " + std::to_string(id));
  fn(t);
}

uint32_t GuestRuntime::make_thunk(std::function<void(Process&)> fn) {
  std::lock_guard<std::mutex> g(thunks_lock_);
  const uint32_t id = uint32_t(thunks_.size());
  if (id >= kThunkPageSize / 8) return 0;
  thunks_.push_back(std::move(fn));
  return thunk_page_ + id * 8;
}

Process& GuestRuntime::context() {
  auto it = t_contexts.find(this);
  if (it != t_contexts.end()) return *it->second;
  // Each request makes the loader park exactly one new thread, so taking
  // any parked thread keeps requests and threads balanced.
  std::unique_lock<std::mutex> lk(lock_);
  commands_.push_back(kCmdSpawnThread);
  cv_.notify_all();
  cv_.wait(lk, [&] { return !parked_.empty() || dead_; });
  if (parked_.empty()) {
    std::fprintf(stderr, "olddog: guest loader is gone: %s\n", error_.c_str());
    std::abort();
  }
  Process* t = parked_.back();
  parked_.pop_back();
  t_contexts[this] = t;
  return *t;
}

uint64_t GuestRuntime::call(uint32_t fn, const GuestArgs& args) { return call_on(context(), fn, args); }

uint64_t GuestRuntime::call_on(Process& t, uint32_t fn, const GuestArgs& args) {
  Process* prev = set_current_thread(&t);
  const Cpu saved = t.cpu;
  const bool saved_returning = t.returning;
  const auto& w = args.words();
  // Stay well below whatever the interrupted guest code has on its stack.
  uint32_t sp = (t.cpu.r[13] - 256) & ~7u;
  const size_t nstack = w.size() > 4 ? w.size() - 4 : 0;
  sp = (sp - uint32_t(nstack * 4)) & ~7u;
  for (size_t i = 0; i < nstack; ++i) t.mem.write<uint32_t>(sp + uint32_t(i * 4), w[4 + i]);
  for (int i = 0; i < 4; ++i) t.cpu.r[i] = size_t(i) < w.size() ? w[size_t(i)] : 0;
  t.cpu.r[13] = sp;
  t.cpu.r[14] = return_thunk_;
  t.cpu.thumb = fn & 1;
  t.cpu.itstate = 0;
  t.cpu.r[15] = fn & ~1u;
  t.returning = false;
  run_until_return(t);
  const uint64_t result = uint64_t(t.cpu.r[1]) << 32 | t.cpu.r[0];
  if (!t.running()) {
    error_ = t.stop_message.empty() ? "guest exited during a host call" : t.stop_message;
    std::fprintf(stderr, "olddog: guest call to 0x%08x failed: %s\n", fn, error_.c_str());
  }
  t.cpu = saved;
  t.returning = saved_returning;
  set_current_thread(prev);
  return result;
}

uint32_t GuestRuntime::dlopen(const std::string& guest_path, std::string* error) {
  const uint32_t path = heap_strdup(guest_path);
  const uint32_t h = uint32_t(call(fn_dlopen_, GuestArgs().u32(path).u32(0 /* RTLD_NOW */)));
  heap_free(path);
  if (!h && error) {
    const uint32_t msg = uint32_t(call(fn_dlerror_));
    *error = msg ? std::string(reinterpret_cast<const char*>(mem().host(msg))) : "dlopen failed";
  }
  return h;
}

uint32_t GuestRuntime::dlsym(uint32_t handle, const std::string& symbol) {
  const uint32_t name = heap_strdup(symbol);
  const uint32_t r = uint32_t(call(fn_dlsym_, GuestArgs().u32(handle).u32(name)));
  heap_free(name);
  return r;
}

uint32_t GuestRuntime::heap_alloc(uint32_t size) {
  size = (size + 15) & ~15u;
  if (!size) size = 16;
  std::lock_guard<std::mutex> g(heap_lock_);
  for (auto it = heap_free_.begin(); it != heap_free_.end(); ++it) {
    if (it->second < size) continue;
    const uint32_t addr = it->first, left = it->second - size;
    heap_free_.erase(it);
    if (left) heap_free_[addr + size] = left;
    heap_used_[addr] = size;
    return addr;
  }
  return 0;
}

void GuestRuntime::heap_free(uint32_t addr) {
  if (!addr) return;
  std::lock_guard<std::mutex> g(heap_lock_);
  auto u = heap_used_.find(addr);
  if (u == heap_used_.end()) return;
  uint32_t size = u->second;
  heap_used_.erase(u);
  // Coalesce with neighbours.
  auto next = heap_free_.find(addr + size);
  if (next != heap_free_.end()) {
    size += next->second;
    heap_free_.erase(next);
  }
  auto prev = heap_free_.lower_bound(addr);
  if (prev != heap_free_.begin()) {
    --prev;
    if (prev->first + prev->second == addr) {
      prev->second += size;
      return;
    }
  }
  heap_free_[addr] = size;
}

uint32_t GuestRuntime::heap_strdup(const std::string& s) {
  const uint32_t a = heap_alloc(uint32_t(s.size() + 1));
  if (a) std::memcpy(mem().host(a), s.c_str(), s.size() + 1);
  return a;
}

}  // namespace olddog
