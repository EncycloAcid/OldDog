// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "runtime.h"

namespace olddog {

// A JNI value crossing the bridge: an int/long/float/double (raw bits; floats
// in the low 32 bits) or an object reference (HostJni::Ref).
struct JValue {
  uint64_t raw = 0;
  static JValue i(int64_t v) { return {uint64_t(v)}; }
  static JValue f(float v);
  static JValue d(double v);
  float as_float() const;
  double as_double() const;
};

// The host's Java VM as the bridge sees it. In the app this is backed by the
// real JNIEnv of the 64-bit ART runtime; tests use a small fake VM.
// Type characters are JNI signature letters: Z B C S I J F D V, and L for
// any reference (including arrays).
class HostJni {
 public:
  using Ref = uint64_t;  // opaque host reference; 0 is null
  virtual ~HostJni() = default;

  virtual Ref find_class(const std::string& name) = 0;
  virtual Ref get_object_class(Ref obj) = 0;
  virtual Ref get_superclass(Ref cls) = 0;
  virtual bool is_assignable_from(Ref from, Ref to) = 0;
  virtual bool is_instance_of(Ref obj, Ref cls) = 0;
  virtual bool is_same_object(Ref a, Ref b) = 0;

  // IDs are opaque; 0 means not found (and a pending NoSuchMethodError etc.).
  virtual uint64_t get_method_id(Ref cls, const std::string& name, const std::string& sig, bool is_static) = 0;
  virtual uint64_t get_field_id(Ref cls, const std::string& name, const std::string& sig, bool is_static) = 0;
  // mode: 'v' virtual, 'n' nonvirtual (cls given), 's' static (target is the class)
  virtual JValue call_method(char mode, Ref target, Ref cls, uint64_t mid, const std::vector<JValue>& args) = 0;
  virtual Ref new_object(Ref cls, uint64_t mid, const std::vector<JValue>& args) = 0;
  virtual JValue get_field(Ref target, uint64_t fid, bool is_static) = 0;
  virtual void set_field(Ref target, uint64_t fid, bool is_static, JValue v) = 0;

  virtual Ref new_string_utf(const std::string& modified_utf8) = 0;
  virtual std::string get_string_utf(Ref s) = 0;
  virtual Ref new_string(const std::u16string& chars) = 0;
  virtual std::u16string get_string_chars(Ref s) = 0;

  virtual int32_t get_array_length(Ref a) = 0;
  virtual char array_type(Ref a) = 0;  // element type letter, 'L' for object arrays
  virtual Ref new_primitive_array(char type, int32_t n) = 0;
  virtual void get_array_region(Ref a, int32_t start, int32_t n, void* out) = 0;  // primitive arrays
  virtual void set_array_region(Ref a, int32_t start, int32_t n, const void* in) = 0;
  virtual Ref new_object_array(int32_t n, Ref cls, Ref init) = 0;
  virtual Ref get_object_array_element(Ref a, int32_t i) = 0;
  virtual void set_object_array_element(Ref a, int32_t i, Ref v) = 0;

  virtual Ref new_global_ref(Ref r) = 0;
  virtual void delete_global_ref(Ref r) = 0;
  virtual void delete_local_ref(Ref r) = 0;

  virtual bool exception_check() = 0;
  virtual Ref exception_occurred() = 0;
  virtual void exception_clear() = 0;
  virtual void exception_describe() = 0;
  virtual int32_t throw_object(Ref throwable) = 0;
  virtual int32_t throw_new(Ref cls, const std::string& msg) = 0;
  virtual void fatal_error(const std::string& msg) = 0;

  // A guest native method (RegisterNatives). The host makes `name sig` on
  // `cls` call back into JniBridge::invoke with guest_fn.
  virtual bool register_native(Ref cls, const std::string& name, const std::string& sig, uint32_t guest_fn) = 0;
  virtual void unregister_natives(Ref cls) = 0;

  virtual int32_t monitor_enter(Ref obj) = 0;
  virtual int32_t monitor_exit(Ref obj) = 0;

  // Direct ByteBuffers. Guest memory is host memory, so the host can wrap
  // a guest buffer directly.
  virtual Ref new_direct_byte_buffer(void* host_addr, int64_t capacity) = 0;
  virtual void* get_direct_buffer_address(Ref buf) = 0;
  virtual int64_t get_direct_buffer_capacity(Ref buf) = 0;

  // A guest thread called AttachCurrentThread/DetachCurrentThread.
  virtual void attach_current_thread() = 0;
  virtual void detach_current_thread() = 0;
};

// Presents the host VM to 32-bit guest code as a JavaVM and per-thread
// JNIEnvs whose function tables point at host services, and lets the host
// call guest native methods.
//
// References: guest code sees 32-bit handles (low two bits: 1 local,
// 2 global, 3 weak global) mapped to host Refs. Locals made during a native
// call are released when it returns. Strings and arrays handed to guest code
// are copied into the runtime's bridge heap.
class JniBridge {
 public:
  JniBridge(GuestRuntime& rt, HostJni& jni);

  uint32_t guest_vm() const { return vm_; }

  // Calls JNI_OnLoad(vm, NULL) at guest address fn. Returns the JNI version.
  int32_t call_jni_onload(uint32_t fn);

  // Calls a guest native method. `self` is the jobject (instance methods) or
  // jclass (static methods); sig is the JNI method signature; args follow it.
  // Object results come back as host Refs.
  JValue invoke(uint32_t guest_fn, HostJni::Ref self, const std::string& sig, const std::vector<JValue>& args);

  // Number of JNI functions guest code called that the bridge doesn't
  // implement (each is reported once on stderr).
  int unimplemented_calls() const { return unimplemented_; }

 private:
  struct ThreadState {
    uint32_t env = 0;  // guest JNIEnv*
    std::vector<std::vector<uint32_t>> frames;  // local handles per frame
  };
  struct MemberId {
    uint64_t host = 0;
    std::string sig;
    bool is_static = false;
  };
  struct PinnedArray {
    HostJni::Ref array;
    int32_t length;
    int esize;
  };

  ThreadState& thread(Process& t);
  uint32_t env_for(Process& t);
  void push_frame(Process& t);
  void pop_frame(Process& t);

  uint32_t add_ref(Process& t, HostJni::Ref r, int kind);  // -> guest handle
  uint32_t local(Process& t, HostJni::Ref r) { return add_ref(t, r, 1); }
  HostJni::Ref ref(uint32_t handle);
  void drop_ref(uint32_t handle, bool tell_host);

  uint32_t add_id(uint64_t host, const std::string& sig, bool is_static, std::vector<MemberId>& table);

  void build_tables();
  void def(int index, std::function<void(Process&)> fn);

  GuestRuntime& rt_;
  HostJni& jni_;
  std::mutex lock_;
  uint32_t vm_ = 0, vm_table_ = 0, env_table_ = 0;
  std::map<Process*, ThreadState> threads_;
  std::vector<HostJni::Ref> refs_ = {0};
  std::vector<int> ref_kinds_ = {0};
  std::vector<uint32_t> free_refs_;
  std::vector<MemberId> methods_ = {{}}, fields_ = {{}};
  std::map<uint32_t, PinnedArray> pinned_;
  int unimplemented_ = 0;
};

}  // namespace olddog
