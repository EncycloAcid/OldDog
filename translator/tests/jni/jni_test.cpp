// SPDX-License-Identifier: Apache-2.0
// Drives a guest JNI library through JniBridge against a small fake Java VM.
// References are real 64-bit host pointers, so any truncation to 32 bits in
// the bridge would show up here.
#include <unistd.h>

#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "jni_bridge.h"

using namespace olddog;
using Ref = HostJni::Ref;

namespace {

std::u16string u16(const std::string& s) {  // ASCII + 2-byte UTF-8 is enough here
  std::u16string out;
  for (size_t i = 0; i < s.size();) {
    unsigned char c = (unsigned char)s[i];
    if (c < 0x80) { out.push_back(c); ++i; }
    else { out.push_back(char16_t((c & 0x1f) << 6 | (s[i + 1] & 0x3f))); i += 2; }
  }
  return out;
}
std::string u8(const std::u16string& s) {
  std::string out;
  for (char16_t c : s) {
    if (c < 0x80) out.push_back(char(c));
    else { out.push_back(char(0xc0 | c >> 6)); out.push_back(char(0x80 | (c & 0x3f))); }
  }
  return out;
}

class FakeJvm : public HostJni {
 public:
  struct Obj {
    std::string cls;          // class of this object
    std::string class_name;   // for java/lang/Class objects: the class they represent
    std::u16string str;
    char atype = 0;
    std::vector<uint8_t> prim;
    std::vector<Ref> elems;
    std::map<std::string, JValue> fields;  // instance fields, or static fields of a class
    std::string message;
    void* buf = nullptr;
    int64_t cap = 0;
  };
  struct Method {
    std::string cls, name, sig;
    bool is_static;
    std::function<JValue(Ref self, const std::vector<JValue>&)> impl;
  };
  struct Field {
    std::string name, sig;
    bool is_static;
  };
  struct Native {
    std::string name, sig;
    uint32_t fn;
  };

  JniBridge* bridge = nullptr;
  std::vector<Native> natives;
  Ref pending = 0;
  int attached = 0;

  FakeJvm() {
    methods_.push_back({});
    fields_.push_back({});
    Ref game = find_class("com/olddog/Game");
    obj(game)->fields["NAME"] = {new_string_utf("OldDog")};
    add("com/olddog/Game", "log", "(Ljava/lang/String;)V", true, [this](Ref, const std::vector<JValue>& a) {
      std::printf("  [java] %s\n", get_string_utf(Ref(a[0].raw)).c_str());
      return JValue{};
    });
    add("com/olddog/Game", "mix", "(IJFDZSCB)D", true, [](Ref, const std::vector<JValue>& a) {
      double r = double(int32_t(a[0].raw)) + double(int64_t(a[1].raw)) + a[2].as_float() + a[3].as_double() +
                 double(a[4].raw) + double(int64_t(a[5].raw)) + double(a[6].raw) + double(int64_t(a[7].raw));
      return JValue::d(r);
    });
    add("com/olddog/Game", "fail", "()V", true, [this](Ref, const std::vector<JValue>&) {
      pending = make_throwable("java/lang/IllegalStateException", "boom");
      return JValue{};
    });
    add("com/olddog/Game", "<init>", "(I)V", false, [this](Ref self, const std::vector<JValue>& a) {
      obj(self)->fields["score"] = a[0];
      obj(self)->fields["big"] = {0};
      return JValue{};
    });
    add("com/olddog/Game", "bump", "(I)I", false, [this](Ref self, const std::vector<JValue>& a) {
      auto& s = obj(self)->fields["score"];
      s.raw = uint64_t(int64_t(int32_t(s.raw) + int32_t(a[0].raw)));
      return s;
    });
    fields_.push_back({"score", "I", false});
    fields_.push_back({"big", "J", false});
    fields_.push_back({"NAME", "Ljava/lang/String;", true});
  }

  Obj* obj(Ref r) { return reinterpret_cast<Obj*>(r); }
  Ref make(Obj o) {
    heap_.push_back(std::make_unique<Obj>(std::move(o)));
    return reinterpret_cast<Ref>(heap_.back().get());
  }
  Ref make_throwable(const std::string& cls, const std::string& msg) {
    Obj o;
    o.cls = cls;
    o.message = msg;
    return make(std::move(o));
  }
  void add(const std::string& cls, const std::string& name, const std::string& sig, bool is_static,
           std::function<JValue(Ref, const std::vector<JValue>&)> impl) {
    methods_.push_back({cls, name, sig, is_static, std::move(impl)});
  }

  // ---- HostJni ----
  Ref find_class(const std::string& name) override {
    auto it = classes_.find(name);
    if (it != classes_.end()) return it->second;
    Obj o;
    o.cls = "java/lang/Class";
    o.class_name = name;
    return classes_[name] = make(std::move(o));
  }
  Ref get_object_class(Ref o) override { return find_class(obj(o)->cls); }
  Ref get_superclass(Ref) override { return find_class("java/lang/Object"); }
  bool is_assignable_from(Ref a, Ref b) override { return a == b; }
  bool is_instance_of(Ref o, Ref c) override { return obj(o)->cls == obj(c)->class_name; }
  bool is_same_object(Ref a, Ref b) override { return a == b; }
  uint64_t get_method_id(Ref cls, const std::string& name, const std::string& sig, bool is_static) override {
    for (size_t i = 1; i < methods_.size(); ++i)
      if (methods_[i].cls == obj(cls)->class_name && methods_[i].name == name && methods_[i].sig == sig &&
          methods_[i].is_static == is_static)
        return i;
    pending = make_throwable("java/lang/NoSuchMethodError", name);
    return 0;
  }
  uint64_t get_field_id(Ref, const std::string& name, const std::string& sig, bool is_static) override {
    for (size_t i = 1; i < fields_.size(); ++i)
      if (fields_[i].name == name && fields_[i].sig == sig && fields_[i].is_static == is_static) return i;
    return 0;
  }
  JValue call_method(char, Ref target, Ref, uint64_t mid, const std::vector<JValue>& args) override {
    return methods_[mid].impl(target, args);
  }
  Ref new_object(Ref cls, uint64_t mid, const std::vector<JValue>& args) override {
    Obj o;
    o.cls = obj(cls)->class_name;
    Ref r = make(std::move(o));
    methods_[mid].impl(r, args);
    return r;
  }
  JValue get_field(Ref target, uint64_t fid, bool) override { return obj(target)->fields[fields_[fid].name]; }
  void set_field(Ref target, uint64_t fid, bool, JValue v) override { obj(target)->fields[fields_[fid].name] = v; }
  Ref new_string_utf(const std::string& s) override { return new_string(u16(s)); }
  std::string get_string_utf(Ref s) override { return u8(obj(s)->str); }
  Ref new_string(const std::u16string& chars) override {
    Obj o;
    o.cls = "java/lang/String";
    o.str = chars;
    return make(std::move(o));
  }
  std::u16string get_string_chars(Ref s) override { return obj(s)->str; }
  int32_t get_array_length(Ref a) override {
    Obj* o = obj(a);
    return o->atype == 'L' ? int32_t(o->elems.size()) : int32_t(o->prim.size() / esize(o->atype));
  }
  char array_type(Ref a) override { return obj(a)->atype; }
  static size_t esize(char t) { return t == 'Z' || t == 'B' ? 1 : t == 'C' || t == 'S' ? 2 : t == 'J' || t == 'D' ? 8 : 4; }
  Ref new_primitive_array(char type, int32_t n) override {
    Obj o;
    o.cls = std::string("[") + type;
    o.atype = type;
    o.prim.assign(size_t(n) * esize(type), 0);
    return make(std::move(o));
  }
  void get_array_region(Ref a, int32_t start, int32_t n, void* out) override {
    Obj* o = obj(a);
    std::memcpy(out, o->prim.data() + size_t(start) * esize(o->atype), size_t(n) * esize(o->atype));
  }
  void set_array_region(Ref a, int32_t start, int32_t n, const void* in) override {
    Obj* o = obj(a);
    std::memcpy(o->prim.data() + size_t(start) * esize(o->atype), in, size_t(n) * esize(o->atype));
  }
  Ref new_object_array(int32_t n, Ref cls, Ref init) override {
    Obj o;
    o.cls = "[L" + obj(cls)->class_name + ";";
    o.atype = 'L';
    o.elems.assign(size_t(n), init);
    return make(std::move(o));
  }
  Ref get_object_array_element(Ref a, int32_t i) override { return obj(a)->elems[size_t(i)]; }
  void set_object_array_element(Ref a, int32_t i, Ref v) override { obj(a)->elems[size_t(i)] = v; }
  Ref new_global_ref(Ref r) override { return r; }
  void delete_global_ref(Ref) override {}
  void delete_local_ref(Ref) override {}
  bool exception_check() override { return pending != 0; }
  Ref exception_occurred() override { return pending; }
  void exception_clear() override { pending = 0; }
  void exception_describe() override {}
  int32_t throw_object(Ref t) override {
    pending = t;
    return 0;
  }
  int32_t throw_new(Ref cls, const std::string& msg) override {
    pending = make_throwable(obj(cls)->class_name, msg);
    return 0;
  }
  void fatal_error(const std::string& msg) override { std::printf("FATAL: %s\n", msg.c_str()); }
  bool register_native(Ref, const std::string& name, const std::string& sig, uint32_t fn) override {
    natives.push_back({name, sig, fn});
    return true;
  }
  void unregister_natives(Ref) override { natives.clear(); }
  int32_t monitor_enter(Ref) override { return 0; }
  int32_t monitor_exit(Ref) override { return 0; }
  Ref new_direct_byte_buffer(void* p, int64_t cap) override {
    Obj o;
    o.cls = "java/nio/DirectByteBuffer";
    o.buf = p;
    o.cap = cap;
    return make(std::move(o));
  }
  void* get_direct_buffer_address(Ref b) override { return obj(b)->buf; }
  int64_t get_direct_buffer_capacity(Ref b) override { return obj(b)->cap; }
  void attach_current_thread() override { ++attached; }
  void detach_current_thread() override {}

  const Native* native(const std::string& name) {
    for (auto& n : natives)
      if (n.name == name) return &n;
    return nullptr;
  }

 private:
  std::deque<std::unique_ptr<Obj>> heap_;
  std::map<std::string, Ref> classes_;
  std::vector<Method> methods_;
  std::vector<Field> fields_;
};

}  // namespace

int main(int argc, char** argv) {
  if (argc < 4) {
    std::fprintf(stderr, "usage: jni_test SYSROOT LOADER LIBRARY\n");
    return 2;
  }
  std::string error;
  auto rt = GuestRuntime::create(argv[1], argv[2], &error);
  if (!rt) {
    std::printf("runtime failed: %s\n", error.c_str());
    return 1;
  }
  FakeJvm jvm;
  JniBridge bridge(*rt, jvm);
  const uint32_t lib = rt->dlopen(argv[3], &error);
  if (!lib) {
    std::printf("dlopen failed: %s\n", error.c_str());
    return 1;
  }
  const Ref game = jvm.find_class("com/olddog/Game");

  std::printf("JNI_OnLoad returned 0x%x\n", bridge.call_jni_onload(rt->dlsym(lib, "JNI_OnLoad")));
  std::printf("registered natives:");
  for (auto& n : jvm.natives) std::printf(" %s%s", n.name.c_str(), n.sig.c_str());
  std::printf("\n");

  auto call = [&](const char* name, std::vector<JValue> args) {
    const auto* n = jvm.native(name);
    return bridge.invoke(n->fn, game, n->sig, args);
  };
  std::printf("nativeAdd(40, 2) = %d\n", int32_t(call("nativeAdd", {JValue::i(40), JValue::i(2)}).raw));

  JValue greeting = call("nativeGreet", {{jvm.new_string_utf("w\xc3\xb6rld")}});
  std::printf("nativeGreet(\"w\xc3\xb6rld\") = %s\n", jvm.get_string_utf(Ref(greeting.raw)).c_str());

  Ref arr = jvm.new_primitive_array('I', 5);
  int32_t init[5] = {1, 2, 3, 4, 5};
  jvm.set_array_region(arr, 0, 5, init);
  JValue sum = call("nativeSum", {{arr}});
  int32_t now[5];
  jvm.get_array_region(arr, 0, 5, now);
  std::printf("nativeSum([1,2,3,4,5]) = %lld, array now [%d,%d,%d,%d,%d]\n", (long long)sum.raw, now[0], now[1], now[2],
              now[3], now[4]);

  JValue scaled = call("nativeScale", {JValue::f(1.5f), JValue::d(2.25)});
  std::printf("nativeScale(1.5f, 2.25) = %.3f\n", scaled.as_double());

  call("nativeObjects", {});
  std::printf("nativeObjects left a pending exception: %s: %s\n", jvm.pending ? jvm.obj(jvm.pending)->cls.c_str() : "none",
              jvm.pending ? jvm.obj(jvm.pending)->message.c_str() : "");
  jvm.exception_clear();

  std::printf("nativeThread() = %d\n", int32_t(call("nativeThread", {}).raw));
  std::printf("Java_com_olddog_Game_nativeVersion() = %d\n",
              int32_t(bridge.invoke(rt->dlsym(lib, "Java_com_olddog_Game_nativeVersion"), game, "()I", {}).raw));
  std::printf("threads that attached to the VM: %d\n", jvm.attached);
  std::printf("unimplemented JNI calls: %d\n", bridge.unimplemented_calls());
  std::fflush(stdout);
  _exit(0);
}
