// SPDX-License-Identifier: Apache-2.0
#include "jni_bridge.h"

#include <cstdio>
#include <cstring>

namespace olddog {
namespace {

// Generated: JNINativeInterface slot names, in jni.h order.
const char* const kJniNames[233] = {
    "reserved0",
    "reserved1",
    "reserved2",
    "reserved3",
    "GetVersion",
    "DefineClass",
    "FindClass",
    "FromReflectedMethod",
    "FromReflectedField",
    "ToReflectedMethod",
    "GetSuperclass",
    "IsAssignableFrom",
    "ToReflectedField",
    "Throw",
    "ThrowNew",
    "ExceptionOccurred",
    "ExceptionDescribe",
    "ExceptionClear",
    "FatalError",
    "PushLocalFrame",
    "PopLocalFrame",
    "NewGlobalRef",
    "DeleteGlobalRef",
    "DeleteLocalRef",
    "IsSameObject",
    "NewLocalRef",
    "EnsureLocalCapacity",
    "AllocObject",
    "NewObject",
    "NewObjectV",
    "NewObjectA",
    "GetObjectClass",
    "IsInstanceOf",
    "GetMethodID",
    "CallObjectMethod",
    "CallObjectMethodV",
    "CallObjectMethodA",
    "CallBooleanMethod",
    "CallBooleanMethodV",
    "CallBooleanMethodA",
    "CallByteMethod",
    "CallByteMethodV",
    "CallByteMethodA",
    "CallCharMethod",
    "CallCharMethodV",
    "CallCharMethodA",
    "CallShortMethod",
    "CallShortMethodV",
    "CallShortMethodA",
    "CallIntMethod",
    "CallIntMethodV",
    "CallIntMethodA",
    "CallLongMethod",
    "CallLongMethodV",
    "CallLongMethodA",
    "CallFloatMethod",
    "CallFloatMethodV",
    "CallFloatMethodA",
    "CallDoubleMethod",
    "CallDoubleMethodV",
    "CallDoubleMethodA",
    "CallVoidMethod",
    "CallVoidMethodV",
    "CallVoidMethodA",
    "CallNonvirtualObjectMethod",
    "CallNonvirtualObjectMethodV",
    "CallNonvirtualObjectMethodA",
    "CallNonvirtualBooleanMethod",
    "CallNonvirtualBooleanMethodV",
    "CallNonvirtualBooleanMethodA",
    "CallNonvirtualByteMethod",
    "CallNonvirtualByteMethodV",
    "CallNonvirtualByteMethodA",
    "CallNonvirtualCharMethod",
    "CallNonvirtualCharMethodV",
    "CallNonvirtualCharMethodA",
    "CallNonvirtualShortMethod",
    "CallNonvirtualShortMethodV",
    "CallNonvirtualShortMethodA",
    "CallNonvirtualIntMethod",
    "CallNonvirtualIntMethodV",
    "CallNonvirtualIntMethodA",
    "CallNonvirtualLongMethod",
    "CallNonvirtualLongMethodV",
    "CallNonvirtualLongMethodA",
    "CallNonvirtualFloatMethod",
    "CallNonvirtualFloatMethodV",
    "CallNonvirtualFloatMethodA",
    "CallNonvirtualDoubleMethod",
    "CallNonvirtualDoubleMethodV",
    "CallNonvirtualDoubleMethodA",
    "CallNonvirtualVoidMethod",
    "CallNonvirtualVoidMethodV",
    "CallNonvirtualVoidMethodA",
    "GetFieldID",
    "GetObjectField",
    "GetBooleanField",
    "GetByteField",
    "GetCharField",
    "GetShortField",
    "GetIntField",
    "GetLongField",
    "GetFloatField",
    "GetDoubleField",
    "SetObjectField",
    "SetBooleanField",
    "SetByteField",
    "SetCharField",
    "SetShortField",
    "SetIntField",
    "SetLongField",
    "SetFloatField",
    "SetDoubleField",
    "GetStaticMethodID",
    "CallStaticObjectMethod",
    "CallStaticObjectMethodV",
    "CallStaticObjectMethodA",
    "CallStaticBooleanMethod",
    "CallStaticBooleanMethodV",
    "CallStaticBooleanMethodA",
    "CallStaticByteMethod",
    "CallStaticByteMethodV",
    "CallStaticByteMethodA",
    "CallStaticCharMethod",
    "CallStaticCharMethodV",
    "CallStaticCharMethodA",
    "CallStaticShortMethod",
    "CallStaticShortMethodV",
    "CallStaticShortMethodA",
    "CallStaticIntMethod",
    "CallStaticIntMethodV",
    "CallStaticIntMethodA",
    "CallStaticLongMethod",
    "CallStaticLongMethodV",
    "CallStaticLongMethodA",
    "CallStaticFloatMethod",
    "CallStaticFloatMethodV",
    "CallStaticFloatMethodA",
    "CallStaticDoubleMethod",
    "CallStaticDoubleMethodV",
    "CallStaticDoubleMethodA",
    "CallStaticVoidMethod",
    "CallStaticVoidMethodV",
    "CallStaticVoidMethodA",
    "GetStaticFieldID",
    "GetStaticObjectField",
    "GetStaticBooleanField",
    "GetStaticByteField",
    "GetStaticCharField",
    "GetStaticShortField",
    "GetStaticIntField",
    "GetStaticLongField",
    "GetStaticFloatField",
    "GetStaticDoubleField",
    "SetStaticObjectField",
    "SetStaticBooleanField",
    "SetStaticByteField",
    "SetStaticCharField",
    "SetStaticShortField",
    "SetStaticIntField",
    "SetStaticLongField",
    "SetStaticFloatField",
    "SetStaticDoubleField",
    "NewString",
    "GetStringLength",
    "GetStringChars",
    "ReleaseStringChars",
    "NewStringUTF",
    "GetStringUTFLength",
    "GetStringUTFChars",
    "ReleaseStringUTFChars",
    "GetArrayLength",
    "NewObjectArray",
    "GetObjectArrayElement",
    "SetObjectArrayElement",
    "NewBooleanArray",
    "NewByteArray",
    "NewCharArray",
    "NewShortArray",
    "NewIntArray",
    "NewLongArray",
    "NewFloatArray",
    "NewDoubleArray",
    "GetBooleanArrayElements",
    "GetByteArrayElements",
    "GetCharArrayElements",
    "GetShortArrayElements",
    "GetIntArrayElements",
    "GetLongArrayElements",
    "GetFloatArrayElements",
    "GetDoubleArrayElements",
    "ReleaseBooleanArrayElements",
    "ReleaseByteArrayElements",
    "ReleaseCharArrayElements",
    "ReleaseShortArrayElements",
    "ReleaseIntArrayElements",
    "ReleaseLongArrayElements",
    "ReleaseFloatArrayElements",
    "ReleaseDoubleArrayElements",
    "GetBooleanArrayRegion",
    "GetByteArrayRegion",
    "GetCharArrayRegion",
    "GetShortArrayRegion",
    "GetIntArrayRegion",
    "GetLongArrayRegion",
    "GetFloatArrayRegion",
    "GetDoubleArrayRegion",
    "SetBooleanArrayRegion",
    "SetByteArrayRegion",
    "SetCharArrayRegion",
    "SetShortArrayRegion",
    "SetIntArrayRegion",
    "SetLongArrayRegion",
    "SetFloatArrayRegion",
    "SetDoubleArrayRegion",
    "RegisterNatives",
    "UnregisterNatives",
    "MonitorEnter",
    "MonitorExit",
    "GetJavaVM",
    "GetStringRegion",
    "GetStringUTFRegion",
    "GetPrimitiveArrayCritical",
    "ReleasePrimitiveArrayCritical",
    "GetStringCritical",
    "ReleaseStringCritical",
    "NewWeakGlobalRef",
    "DeleteWeakGlobalRef",
    "ExceptionCheck",
    "NewDirectByteBuffer",
    "GetDirectBufferAddress",
    "GetDirectBufferCapacity",
    "GetObjectRefType",
};

constexpr int32_t kJniVersion = 0x00010006;  // JNI_VERSION_1_6
constexpr int32_t kJniOk = 0, kJniEdetached = -2;

// Slot numbers (see kJniNames).
enum : int {
  kCallMethod = 34, kCallNonvirtualMethod = 64, kGetField = 95, kSetField = 104, kCallStaticMethod = 114,
  kGetStaticField = 145, kSetStaticField = 154, kNewArray = 175, kGetArrayElements = 183,
  kReleaseArrayElements = 191, kGetArrayRegion = 199, kSetArrayRegion = 207,
};
const char kType10[] = "LZBCSIJFDV";  // Call*Method order
const char kPrim8[] = "ZBCSIJFD";     // primitive array order

int esize_of(char t) {
  switch (t) {
    case 'Z': case 'B': return 1;
    case 'C': case 'S': return 2;
    case 'J': case 'D': return 8;
    default: return 4;
  }
}

// "(ILjava/lang/String;[J)V" -> {"I", "L", "L"} and 'V'
bool parse_sig(const std::string& sig, std::vector<char>* args, char* ret) {
  size_t i = 0;
  if (sig.empty() || sig[i++] != '(') return false;
  auto one = [&](char* out) {
    if (i >= sig.size()) return false;
    char c = sig[i];
    if (c == '[') {
      while (i < sig.size() && sig[i] == '[') ++i;
      if (i < sig.size() && sig[i] == 'L') i = sig.find(';', i);
      if (i == std::string::npos) return false;
      ++i;
      *out = 'L';
      return true;
    }
    if (c == 'L') {
      i = sig.find(';', i);
      if (i == std::string::npos) return false;
      ++i;
      *out = 'L';
      return true;
    }
    ++i;
    *out = c;
    return true;
  };
  while (i < sig.size() && sig[i] != ')') {
    char c;
    if (!one(&c)) return false;
    args->push_back(c);
  }
  if (i >= sig.size()) return false;
  ++i;
  return one(ret);
}

// Reads a guest function's arguments: r0-r3, then the stack, by AAPCS rules.
class ArgReader {
 public:
  ArgReader(Process& t, int first_reg, bool variadic) : t_(t), reg_(first_reg), variadic_(variadic) {}
  uint32_t u32() {
    if (reg_ < 4) return t_.cpu.r[reg_++];
    uint32_t v = t_.mem.read<uint32_t>(t_.cpu.r[13] + off_);
    off_ += 4;
    return v;
  }
  uint64_t u64() {
    if (reg_ < 4 && (reg_ & 1)) ++reg_;
    if (reg_ <= 2) {
      uint64_t v = uint64_t(t_.cpu.r[reg_ + 1]) << 32 | t_.cpu.r[reg_];
      reg_ += 2;
      return v;
    }
    reg_ = 4;
    off_ = (off_ + 7) & ~7u;
    uint64_t v = t_.mem.read<uint64_t>(t_.cpu.r[13] + off_);
    off_ += 8;
    return v;
  }
  // One argument of JNI type `c`; references are returned as guest handles.
  uint64_t of(char c) {
    switch (c) {
      case 'J': case 'D': return u64();
      case 'F':
        if (variadic_) {  // C promotes float to double in variadic calls
          uint64_t bits = u64();
          double d;
          std::memcpy(&d, &bits, 8);
          return JValue::f(float(d)).raw;
        }
        return u32();
      default: return u32();
    }
  }

 private:
  Process& t_;
  int reg_;
  uint32_t off_ = 0;
  bool variadic_;
};

// Reads arguments from an AAPCS va_list (a pointer into the argument area).
uint64_t va_arg_of(GuestMemory& m, uint32_t* ap, char c) {
  if (c == 'J' || c == 'D' || c == 'F') {
    *ap = (*ap + 7) & ~7u;
    uint64_t v = m.read<uint64_t>(*ap);
    *ap += 8;
    if (c == 'F') {
      double d;
      std::memcpy(&d, &v, 8);
      return JValue::f(float(d)).raw;
    }
    return v;
  }
  uint32_t v = m.read<uint32_t>(*ap);
  *ap += 4;
  return v;
}

// Reads element i of a jvalue[] (8 bytes each).
uint64_t jvalue_of(GuestMemory& m, uint32_t base, int i, char c) {
  const uint32_t a = base + uint32_t(i) * 8;
  switch (c) {
    case 'Z': return m.read<uint8_t>(a);
    case 'B': return uint64_t(int64_t(m.read<int8_t>(a)));
    case 'C': return m.read<uint16_t>(a);
    case 'S': return uint64_t(int64_t(m.read<int16_t>(a)));
    case 'J': case 'D': return m.read<uint64_t>(a);
    default: return m.read<uint32_t>(a);  // I, F (bits), L (handle)
  }
}

// Normalises a 32-bit-or-less integer argument to its JNI type.
uint64_t narrow(char c, uint64_t v) {
  switch (c) {
    case 'Z': return v & 0xff;
    case 'B': return uint64_t(int64_t(int8_t(v)));
    case 'C': return v & 0xffff;
    case 'S': return uint64_t(int64_t(int16_t(v)));
    case 'I': return uint64_t(int64_t(int32_t(v)));
    default: return v;
  }
}

std::u16string utf8_to_utf16(const std::string& s) {  // (modified) UTF-8
  std::u16string out;
  for (size_t i = 0; i < s.size();) {
    unsigned char c = (unsigned char)s[i];
    if (c < 0x80) { out.push_back(c); ++i; }
    else if ((c & 0xe0) == 0xc0 && i + 1 < s.size()) { out.push_back(char16_t((c & 0x1f) << 6 | (s[i + 1] & 0x3f))); i += 2; }
    else if (i + 2 < s.size()) { out.push_back(char16_t((c & 0x0f) << 12 | (s[i + 1] & 0x3f) << 6 | (s[i + 2] & 0x3f))); i += 3; }
    else break;
  }
  return out;
}
std::string utf16_to_utf8(const std::u16string& s) {  // modified UTF-8 (surrogates encoded separately)
  std::string out;
  for (char16_t ch : s) {
    if (ch != 0 && ch < 0x80) out.push_back(char(ch));
    else if (ch < 0x800) { out.push_back(char(0xc0 | ch >> 6)); out.push_back(char(0x80 | (ch & 0x3f))); }
    else { out.push_back(char(0xe0 | ch >> 12)); out.push_back(char(0x80 | ((ch >> 6) & 0x3f))); out.push_back(char(0x80 | (ch & 0x3f))); }
  }
  return out;
}

}  // namespace

JValue JValue::f(float v) { uint32_t u; std::memcpy(&u, &v, 4); return {u}; }
JValue JValue::d(double v) { uint64_t u; std::memcpy(&u, &v, 8); return {u}; }
float JValue::as_float() const { uint32_t u = uint32_t(raw); float f; std::memcpy(&f, &u, 4); return f; }
double JValue::as_double() const { double d; std::memcpy(&d, &raw, 8); return d; }

JniBridge::JniBridge(GuestRuntime& rt, HostJni& jni) : rt_(rt), jni_(jni) { build_tables(); }

// ---- references, IDs, threads ------------------------------------------------------

uint32_t JniBridge::add_ref(Process& t, HostJni::Ref r, int kind) {
  if (!r) return 0;
  std::lock_guard<std::mutex> g(lock_);
  uint32_t idx;
  if (!free_refs_.empty()) {
    idx = free_refs_.back();
    free_refs_.pop_back();
    refs_[idx] = r;
    ref_kinds_[idx] = kind;
  } else {
    idx = uint32_t(refs_.size());
    refs_.push_back(r);
    ref_kinds_.push_back(kind);
  }
  const uint32_t h = idx << 2 | uint32_t(kind);
  if (kind == 1) {
    auto& ts = threads_[&t];
    if (ts.frames.empty()) ts.frames.emplace_back();
    ts.frames.back().push_back(h);
  }
  return h;
}

HostJni::Ref JniBridge::ref(uint32_t handle) {
  std::lock_guard<std::mutex> g(lock_);
  const uint32_t idx = handle >> 2;
  return idx && idx < refs_.size() ? refs_[idx] : 0;
}

void JniBridge::drop_ref(uint32_t handle, bool tell_host) {
  HostJni::Ref r;
  int kind;
  {
    std::lock_guard<std::mutex> g(lock_);
    const uint32_t idx = handle >> 2;
    if (!idx || idx >= refs_.size() || !refs_[idx]) return;
    r = refs_[idx];
    kind = ref_kinds_[idx];
    refs_[idx] = 0;
    free_refs_.push_back(idx);
  }
  if (!tell_host) return;
  if (kind == 1) jni_.delete_local_ref(r);
  else jni_.delete_global_ref(r);
}

uint32_t JniBridge::add_id(uint64_t host, const std::string& sig, bool is_static, std::vector<MemberId>& table) {
  if (!host) return 0;
  std::lock_guard<std::mutex> g(lock_);
  for (size_t i = 1; i < table.size(); ++i)
    if (table[i].host == host && table[i].is_static == is_static) return uint32_t(i);
  table.push_back({host, sig, is_static});
  return uint32_t(table.size() - 1);
}

JniBridge::ThreadState& JniBridge::thread(Process& t) {
  std::lock_guard<std::mutex> g(lock_);
  return threads_[&t];
}

uint32_t JniBridge::env_for(Process& t) {
  ThreadState& ts = thread(t);
  if (!ts.env) {
    ts.env = rt_.heap_alloc(4);
    rt_.mem().write<uint32_t>(ts.env, env_table_);
  }
  return ts.env;
}

void JniBridge::push_frame(Process& t) {
  std::lock_guard<std::mutex> g(lock_);
  threads_[&t].frames.emplace_back();
}

void JniBridge::pop_frame(Process& t) {
  std::vector<uint32_t> handles;
  {
    std::lock_guard<std::mutex> g(lock_);
    auto& ts = threads_[&t];
    if (ts.frames.empty()) return;
    handles = std::move(ts.frames.back());
    ts.frames.pop_back();
  }
  for (uint32_t h : handles) drop_ref(h, false);  // host locals die with the host frame
}

// ---- host -> guest ---------------------------------------------------------------

int32_t JniBridge::call_jni_onload(uint32_t fn) {
  Process& t = rt_.context();
  env_for(t);
  push_frame(t);
  int32_t v = int32_t(rt_.call_on(t, fn, GuestArgs().u32(vm_).u32(0)));
  pop_frame(t);
  return v;
}

JValue JniBridge::invoke(uint32_t guest_fn, HostJni::Ref self, const std::string& sig, const std::vector<JValue>& args) {
  std::vector<char> types;
  char ret;
  if (!parse_sig(sig, &types, &ret) || types.size() != args.size()) {
    std::fprintf(stderr, "olddog: bad native call signature %s\n", sig.c_str());
    return {};
  }
  Process& t = rt_.context();
  const uint32_t env = env_for(t);
  push_frame(t);
  GuestArgs ga;
  ga.u32(env).u32(local(t, self));
  for (size_t i = 0; i < types.size(); ++i) {
    switch (types[i]) {
      case 'J': case 'D': ga.u64(args[i].raw); break;
      case 'L': ga.u32(local(t, HostJni::Ref(args[i].raw))); break;
      default: ga.u32(uint32_t(args[i].raw)); break;
    }
  }
  const uint64_t r = rt_.call_on(t, guest_fn, ga);
  JValue out;
  switch (ret) {
    case 'V': break;
    case 'J': case 'D': out.raw = r; break;
    case 'L': out.raw = ref(uint32_t(r)); break;
    case 'F': out.raw = uint32_t(r); break;
    default: out.raw = narrow(ret, uint32_t(r)); break;
  }
  pop_frame(t);
  return out;
}

// ---- guest -> host: the JNIEnv and JavaVM function tables ----------------------

void JniBridge::def(int index, std::function<void(Process&)> fn) {
  rt_.mem().write<uint32_t>(env_table_ + uint32_t(index) * 4, rt_.make_thunk(std::move(fn)));
}

void JniBridge::build_tables() {
  GuestMemory* const M = &rt_.mem();  // lambdas capture this pointer, never a reference
  env_table_ = rt_.heap_alloc(233 * 4);
  vm_table_ = rt_.heap_alloc(8 * 4);
  vm_ = rt_.heap_alloc(4);
  M->write<uint32_t>(vm_, vm_table_);

  // Every slot starts as "not implemented" so a game using something we
  // lack gets a clear message instead of jumping to garbage.
  for (int i = 0; i < 233; ++i) {
    if (i < 4) {
      M->write<uint32_t>(env_table_ + uint32_t(i) * 4, 0);
      continue;
    }
    def(i, [this, i](Process& t) {
      std::fprintf(stderr, "olddog: JNI function %s is not implemented yet\n", kJniNames[i]);
      ++unimplemented_;
      t.cpu.r[0] = t.cpu.r[1] = 0;
    });
  }

  auto set_ret = [](Process& t, char c, JValue v) {
    t.cpu.r[0] = uint32_t(v.raw);
    if (c == 'J' || c == 'D') t.cpu.r[1] = uint32_t(v.raw >> 32);
  };
  auto ret_ref = [this](Process& t, HostJni::Ref r) { t.cpu.r[0] = local(t, r); };
  auto str = [M](uint32_t addr) { return std::string(reinterpret_cast<const char*>(M->host(addr))); };
  auto R = [this](uint32_t h) { return ref(h); };

  // -- JavaVM: DestroyJavaVM, AttachCurrentThread, DetachCurrentThread, GetEnv, AttachCurrentThreadAsDaemon
  auto vm_slot = [this, M](int i, std::function<void(Process&)> fn) {
    M->write<uint32_t>(vm_table_ + uint32_t(i) * 4, rt_.make_thunk(std::move(fn)));
  };
  for (int i = 0; i < 3; ++i) M->write<uint32_t>(vm_table_ + uint32_t(i) * 4, 0);
  vm_slot(3, [](Process& t) { t.cpu.r[0] = uint32_t(-1); });  // DestroyJavaVM: not ours to destroy
  auto attach = [this, M](Process& t) {
    jni_.attach_current_thread();
    const uint32_t env = env_for(t);
    if (t.cpu.r[1]) M->write<uint32_t>(t.cpu.r[1], env);
    std::lock_guard<std::mutex> g(lock_);
    threads_[&t].frames.emplace_back();
    t.cpu.r[0] = kJniOk;
  };
  vm_slot(4, attach);
  vm_slot(7, attach);
  vm_slot(5, [this](Process& t) {
    pop_frame(t);
    jni_.detach_current_thread();
    t.cpu.r[0] = kJniOk;
  });
  vm_slot(6, [this, M](Process& t) {  // GetEnv(vm, void** env, version)
    bool attached;
    uint32_t env;
    {
      std::lock_guard<std::mutex> g(lock_);
      auto it = threads_.find(&t);
      attached = it != threads_.end() && it->second.env && !it->second.frames.empty();
      env = attached ? it->second.env : 0;
    }
    M->write<uint32_t>(t.cpu.r[1], env);
    t.cpu.r[0] = uint32_t(attached ? kJniOk : kJniEdetached);
  });

  // -- version, classes
  def(4, [](Process& t) { t.cpu.r[0] = kJniVersion; });
  def(6, [=](Process& t) { ret_ref(t, jni_.find_class(str(t.cpu.r[1]))); });
  def(10, [=](Process& t) { ret_ref(t, jni_.get_superclass(R(t.cpu.r[1]))); });
  def(11, [=](Process& t) { t.cpu.r[0] = jni_.is_assignable_from(R(t.cpu.r[1]), R(t.cpu.r[2])); });
  def(31, [=](Process& t) { ret_ref(t, jni_.get_object_class(R(t.cpu.r[1]))); });
  def(32, [=](Process& t) { t.cpu.r[0] = jni_.is_instance_of(R(t.cpu.r[1]), R(t.cpu.r[2])); });

  // -- exceptions
  def(13, [=](Process& t) { t.cpu.r[0] = uint32_t(jni_.throw_object(R(t.cpu.r[1]))); });
  def(14, [=](Process& t) { t.cpu.r[0] = uint32_t(jni_.throw_new(R(t.cpu.r[1]), t.cpu.r[2] ? str(t.cpu.r[2]) : "")); });
  def(15, [=](Process& t) { ret_ref(t, jni_.exception_occurred()); });
  def(16, [this](Process&) { jni_.exception_describe(); });
  def(17, [this](Process&) { jni_.exception_clear(); });
  def(18, [=](Process& t) {
    std::string msg = str(t.cpu.r[1]);
    jni_.fatal_error(msg);
    t.halt(StopReason::kUnsupported, "JNI FatalError: " + msg);
  });
  def(228, [this](Process& t) { t.cpu.r[0] = jni_.exception_check(); });

  // -- references
  def(19, [this](Process& t) {  // PushLocalFrame
    push_frame(t);
    t.cpu.r[0] = 0;
  });
  def(20, [this](Process& t) {  // PopLocalFrame(result)
    HostJni::Ref keep = ref(t.cpu.r[1]);
    pop_frame(t);
    t.cpu.r[0] = local(t, keep);
  });
  def(21, [this](Process& t) { t.cpu.r[0] = add_ref(t, jni_.new_global_ref(ref(t.cpu.r[1])), 2); });
  def(22, [this](Process& t) { drop_ref(t.cpu.r[1], true); });
  def(23, [this](Process& t) { drop_ref(t.cpu.r[1], false); });
  def(24, [=](Process& t) { t.cpu.r[0] = jni_.is_same_object(R(t.cpu.r[1]), R(t.cpu.r[2])); });
  def(25, [=](Process& t) { t.cpu.r[0] = local(t, R(t.cpu.r[1])); });
  def(26, [](Process& t) { t.cpu.r[0] = 0; });  // EnsureLocalCapacity
  def(226, [this](Process& t) { t.cpu.r[0] = add_ref(t, jni_.new_global_ref(ref(t.cpu.r[1])), 3); });
  def(227, [this](Process& t) { drop_ref(t.cpu.r[1], true); });
  def(232, [](Process& t) { t.cpu.r[0] = t.cpu.r[1] ? (t.cpu.r[1] & 3) : 0; });  // local=1 global=2 weak=3

  // -- methods
  auto get_id = [=](Process& t, bool is_static, bool field) {
    const std::string name = str(t.cpu.r[2]), sig = str(t.cpu.r[3]);
    HostJni::Ref cls = R(t.cpu.r[1]);
    uint64_t id = field ? jni_.get_field_id(cls, name, sig, is_static) : jni_.get_method_id(cls, name, sig, is_static);
    t.cpu.r[0] = add_id(id, sig, is_static, field ? fields_ : methods_);
  };
  def(33, [=](Process& t) { get_id(t, false, false); });
  def(113, [=](Process& t) { get_id(t, true, false); });
  def(94, [=](Process& t) { get_id(t, false, true); });
  def(144, [=](Process& t) { get_id(t, true, true); });

  // Call<T>Method{,V,A}, CallNonvirtual..., CallStatic..., NewObject{,V,A}.
  // variant: 0 = varargs, 1 = va_list, 2 = jvalue[]
  auto gather = [this, M](Process& t, uint32_t mid, int variant, int first_arg_reg, std::vector<JValue>* args) {
    MemberId id;
    {
      std::lock_guard<std::mutex> g(lock_);
      if (mid >= methods_.size()) return false;
      id = methods_[mid];
    }
    std::vector<char> types;
    char ret;
    if (!parse_sig(id.sig, &types, &ret)) return false;
    ArgReader fixed(t, first_arg_reg, true);
    uint32_t ap = variant ? fixed.u32() : 0;
    for (size_t i = 0; i < types.size(); ++i) {
      uint64_t v = variant == 0 ? fixed.of(types[i])
                 : variant == 1 ? va_arg_of(*M, &ap, types[i])
                                : jvalue_of(*M, ap, int(i), types[i]);
      if (types[i] == 'L') v = ref(uint32_t(v));
      else v = narrow(types[i], v);
      args->push_back({v});
    }
    return true;
  };
  auto host_mid = [this](uint32_t mid) {
    std::lock_guard<std::mutex> g(lock_);
    return mid < methods_.size() ? methods_[mid].host : 0;
  };
  for (int ty = 0; ty < 10; ++ty) {
    const char rc = kType10[ty];
    for (int variant = 0; variant < 3; ++variant) {
      // virtual: (env, obj, mid, ...)  nonvirtual: (env, obj, cls, mid, ...)  static: (env, cls, mid, ...)
      def(kCallMethod + ty * 3 + variant, [=](Process& t) {
        std::vector<JValue> args;
        if (!gather(t, t.cpu.r[2], variant, 3, &args)) return;
        JValue v = jni_.call_method('v', R(t.cpu.r[1]), 0, host_mid(t.cpu.r[2]), args);
        if (rc == 'L') ret_ref(t, HostJni::Ref(v.raw));
        else if (rc != 'V') set_ret(t, rc, v);
      });
      def(kCallNonvirtualMethod + ty * 3 + variant, [=](Process& t) {
        std::vector<JValue> args;
        if (!gather(t, t.cpu.r[3], variant, 4, &args)) return;
        JValue v = jni_.call_method('n', R(t.cpu.r[1]), R(t.cpu.r[2]), host_mid(t.cpu.r[3]), args);
        if (rc == 'L') ret_ref(t, HostJni::Ref(v.raw));
        else if (rc != 'V') set_ret(t, rc, v);
      });
      def(kCallStaticMethod + ty * 3 + variant, [=](Process& t) {
        std::vector<JValue> args;
        if (!gather(t, t.cpu.r[2], variant, 3, &args)) return;
        JValue v = jni_.call_method('s', R(t.cpu.r[1]), R(t.cpu.r[1]), host_mid(t.cpu.r[2]), args);
        if (rc == 'L') ret_ref(t, HostJni::Ref(v.raw));
        else if (rc != 'V') set_ret(t, rc, v);
      });
    }
  }
  for (int variant = 0; variant < 3; ++variant)
    def(28 + variant, [=](Process& t) {
      std::vector<JValue> args;
      if (!gather(t, t.cpu.r[2], variant, 3, &args)) return;
      ret_ref(t, jni_.new_object(R(t.cpu.r[1]), host_mid(t.cpu.r[2]), args));
    });

  // -- fields
  auto field = [this](uint32_t fid, MemberId* out) {
    std::lock_guard<std::mutex> g(lock_);
    if (!fid || fid >= fields_.size()) return false;
    *out = fields_[fid];
    return true;
  };
  for (int ty = 0; ty < 9; ++ty) {
    const char c = kType10[ty];
    for (int is_static = 0; is_static < 2; ++is_static) {
      def((is_static ? kGetStaticField : kGetField) + ty, [=](Process& t) {
        MemberId f;
        if (!field(t.cpu.r[2], &f)) return;
        JValue v = jni_.get_field(R(t.cpu.r[1]), f.host, is_static);
        if (c == 'L') ret_ref(t, HostJni::Ref(v.raw));
        else set_ret(t, c, v);
      });
      def((is_static ? kSetStaticField : kSetField) + ty, [=](Process& t) {
        MemberId f;
        if (!field(t.cpu.r[2], &f)) return;
        ArgReader rd(t, 3, false);
        uint64_t v = rd.of(c);
        v = c == 'L' ? R(uint32_t(v)) : narrow(c, v);
        jni_.set_field(R(t.cpu.r[1]), f.host, is_static, {v});
      });
    }
  }

  // -- strings
  def(163, [=](Process& t) {  // NewString(env, const jchar*, len)
    std::u16string s(reinterpret_cast<const char16_t*>(M->host(t.cpu.r[1])), t.cpu.r[2]);
    ret_ref(t, jni_.new_string(s));
  });
  def(164, [=](Process& t) { t.cpu.r[0] = uint32_t(jni_.get_string_chars(R(t.cpu.r[1])).size()); });
  auto get_chars = [=](Process& t) {
    std::u16string s = jni_.get_string_chars(R(t.cpu.r[1]));
    uint32_t a = rt_.heap_alloc(uint32_t(s.size() * 2 + 2));
    std::memcpy(M->host(a), s.data(), s.size() * 2);
    M->write<uint16_t>(a + uint32_t(s.size() * 2), 0);
    if (t.cpu.r[2]) M->write<uint8_t>(t.cpu.r[2], 1);
    t.cpu.r[0] = a;
  };
  def(165, get_chars);
  def(224, get_chars);
  def(166, [this](Process& t) { rt_.heap_free(t.cpu.r[2]); });
  def(225, [this](Process& t) { rt_.heap_free(t.cpu.r[2]); });
  def(167, [=](Process& t) { ret_ref(t, t.cpu.r[1] ? jni_.new_string_utf(str(t.cpu.r[1])) : 0); });
  def(168, [=](Process& t) { t.cpu.r[0] = uint32_t(jni_.get_string_utf(R(t.cpu.r[1])).size()); });
  def(169, [=](Process& t) {
    std::string s = jni_.get_string_utf(R(t.cpu.r[1]));
    if (t.cpu.r[2]) M->write<uint8_t>(t.cpu.r[2], 1);
    t.cpu.r[0] = rt_.heap_strdup(s);
  });
  def(170, [this](Process& t) { rt_.heap_free(t.cpu.r[2]); });
  def(220, [=](Process& t) {  // GetStringRegion(env, str, start, len, jchar* buf)
    std::u16string s = jni_.get_string_chars(R(t.cpu.r[1]));
    const uint32_t start = t.cpu.r[2], len = t.cpu.r[3], buf = M->read<uint32_t>(t.cpu.r[13]);
    if (start + len <= s.size()) std::memcpy(M->host(buf), s.data() + start, len * 2);
  });
  def(221, [=](Process& t) {  // GetStringUTFRegion(env, str, start, len, char* buf)
    std::u16string s = jni_.get_string_chars(R(t.cpu.r[1]));
    const uint32_t start = t.cpu.r[2], len = t.cpu.r[3], buf = M->read<uint32_t>(t.cpu.r[13]);
    if (start + len > s.size()) return;
    std::string u = utf16_to_utf8(s.substr(start, len));
    std::memcpy(M->host(buf), u.c_str(), u.size() + 1);
  });

  // -- arrays
  def(171, [=](Process& t) { t.cpu.r[0] = uint32_t(jni_.get_array_length(R(t.cpu.r[1]))); });
  def(172, [=](Process& t) {  // NewObjectArray(env, len, cls, init)
    ret_ref(t, jni_.new_object_array(int32_t(t.cpu.r[1]), R(t.cpu.r[2]), R(t.cpu.r[3])));
  });
  def(173, [=](Process& t) { ret_ref(t, jni_.get_object_array_element(R(t.cpu.r[1]), int32_t(t.cpu.r[2]))); });
  def(174, [=](Process& t) { jni_.set_object_array_element(R(t.cpu.r[1]), int32_t(t.cpu.r[2]), R(t.cpu.r[3])); });
  auto pin = [=](Process& t, HostJni::Ref arr, uint32_t is_copy) {
    const int32_t n = jni_.get_array_length(arr);
    const int es = esize_of(jni_.array_type(arr));
    const uint32_t a = rt_.heap_alloc(uint32_t(n * es));
    if (!a) return 0u;
    jni_.get_array_region(arr, 0, n, M->host(a));
    if (is_copy) M->write<uint8_t>(is_copy, 1);
    std::lock_guard<std::mutex> g(lock_);
    pinned_[a] = {arr, n, es};
    return a;
  };
  auto unpin = [=](uint32_t elems, uint32_t mode) {  // 0: copy back + free, 1 JNI_COMMIT, 2 JNI_ABORT
    PinnedArray pa;
    {
      std::lock_guard<std::mutex> g(lock_);
      auto it = pinned_.find(elems);
      if (it == pinned_.end()) return;
      pa = it->second;
      if (mode != 1) pinned_.erase(it);
    }
    if (mode != 2) jni_.set_array_region(pa.array, 0, pa.length, M->host(elems));
    if (mode != 1) rt_.heap_free(elems);
  };
  for (int p = 0; p < 8; ++p) {
    const char c = kPrim8[p];
    def(kNewArray + p, [=](Process& t) { ret_ref(t, jni_.new_primitive_array(c, int32_t(t.cpu.r[1]))); });
    def(kGetArrayElements + p, [=](Process& t) { t.cpu.r[0] = pin(t, R(t.cpu.r[1]), t.cpu.r[2]); });
    def(kReleaseArrayElements + p, [=](Process& t) { unpin(t.cpu.r[2], t.cpu.r[3]); });
    // Get/Set<T>ArrayRegion(env, arr, start, len, buf): buf is on the stack
    def(kGetArrayRegion + p, [=](Process& t) {
      jni_.get_array_region(R(t.cpu.r[1]), int32_t(t.cpu.r[2]), int32_t(t.cpu.r[3]), M->host(M->read<uint32_t>(t.cpu.r[13])));
    });
    def(kSetArrayRegion + p, [=](Process& t) {
      jni_.set_array_region(R(t.cpu.r[1]), int32_t(t.cpu.r[2]), int32_t(t.cpu.r[3]), M->host(M->read<uint32_t>(t.cpu.r[13])));
    });
  }
  def(222, [=](Process& t) { t.cpu.r[0] = pin(t, R(t.cpu.r[1]), t.cpu.r[2]); });  // GetPrimitiveArrayCritical
  def(223, [=](Process& t) { unpin(t.cpu.r[2], t.cpu.r[3]); });

  // -- natives, monitors, VM
  def(215, [=](Process& t) {  // RegisterNatives(env, cls, const JNINativeMethod*, n)
    HostJni::Ref cls = R(t.cpu.r[1]);
    bool ok = true;
    for (uint32_t i = 0; i < t.cpu.r[3]; ++i) {
      const uint32_t e = t.cpu.r[2] + i * 12;
      ok &= jni_.register_native(cls, str(M->read<uint32_t>(e)), str(M->read<uint32_t>(e + 4)), M->read<uint32_t>(e + 8));
    }
    t.cpu.r[0] = ok ? 0 : uint32_t(-1);
  });
  def(216, [=](Process& t) {
    jni_.unregister_natives(R(t.cpu.r[1]));
    t.cpu.r[0] = 0;
  });
  def(217, [=](Process& t) { t.cpu.r[0] = uint32_t(jni_.monitor_enter(R(t.cpu.r[1]))); });
  def(218, [=](Process& t) { t.cpu.r[0] = uint32_t(jni_.monitor_exit(R(t.cpu.r[1]))); });
  def(219, [this, M](Process& t) {  // GetJavaVM(env, JavaVM**)
    M->write<uint32_t>(t.cpu.r[1], vm_);
    t.cpu.r[0] = 0;
  });

  // -- direct buffers: guest memory is host memory, so they map both ways
  def(229, [=](Process& t) {  // NewDirectByteBuffer(env, void* addr, jlong capacity)
    ArgReader rd(t, 1, false);  // r1 = addr, then the jlong in r2:r3
    const uint32_t addr = rd.u32();
    const int64_t cap = int64_t(rd.u64());
    ret_ref(t, jni_.new_direct_byte_buffer(M->host(addr), cap));
  });
  def(230, [=](Process& t) {
    void* p = jni_.get_direct_buffer_address(R(t.cpu.r[1]));
    // Buffers the host allocated outside guest memory aren't visible yet.
    t.cpu.r[0] = p && M->contains_host(p) ? uint32_t(static_cast<uint8_t*>(p) - M->base()) : 0;
    if (p && !M->contains_host(p)) {
      std::fprintf(stderr, "olddog: GetDirectBufferAddress on a host-allocated buffer is not supported yet\n");
      ++unimplemented_;
    }
  });
  def(231, [=](Process& t) { set_ret(t, 'J', JValue::i(jni_.get_direct_buffer_capacity(R(t.cpu.r[1])))); });
}

}  // namespace olddog
