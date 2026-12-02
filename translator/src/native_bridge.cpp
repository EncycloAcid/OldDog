// SPDX-License-Identifier: Apache-2.0
//
// libnb_olddog.so: AOSP NativeBridge implementation (version 3) backed by
// OldDog's ARM32 -> ARM64 translator (GuestRuntime).
//
// When registered via ro.dalvik.vm.native.bridge=libnb_olddog.so inside the
// container (or loaded by a standalone repackaged APK), ART calls through
// NativeBridgeItf to detect, load, and invoke 32-bit armeabi-v7a shared
// libraries on 64-bit-only phones.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

#include "runtime.h"

namespace {

// AOSP <nativebridge/native_bridge.h> ABI structs (version 3).
struct NativeBridgeRuntimeCallbacks {
  const char* (*getMethodShorty)(void* env, void* mid);
  uint32_t (*getNativeMethodCount)(void* env, void* clazz);
  uint32_t (*getNativeMethods)(void* env, void* clazz, void* methods, uint32_t method_count);
};

struct NativeBridgeRuntimeValues {
  const char* os_arch;
  const char* cpu_abi;
  const char* cpu_abi2;
  const char** supported_abis;
  int32_t abi_count;
};

struct native_bridge_namespace_t {
  uint32_t id;
  std::string name;
  std::string search_path;
};

struct NativeBridgeCallbacks {
  uint32_t version;
  bool (*initialize)(const NativeBridgeRuntimeCallbacks* runtime_cbs,
                     const char* private_dir, const char* instruction_set);
  void* (*loadLibrary)(const char* libpath, int flag);
  void* (*getTrampoline)(void* handle, const char* name, const char* shorty, uint32_t len);
  bool (*isSupported)(const char* libpath);
  const NativeBridgeRuntimeValues* (*getAppEnv)(const char* instruction_set);
  bool (*isCompatibleWith)(uint32_t bridge_version);
  void* (*getSignalHandler)(int signal);
  int (*unloadLibrary)(void* handle);
  const char* (*getError)();
  bool (*isPathSupported)(const char* library_path);
  bool (*initAnonymousNamespace)(const char* public_ns_sonames, const char* anon_ns_library_path);
  native_bridge_namespace_t* (*createNamespace)(const char* name, const char* ld_library_path,
                                                const char* default_library_path, uint64_t type,
                                                const char* permitted_when_isolated_path,
                                                native_bridge_namespace_t* parent_ns);
  bool (*linkNamespaces)(native_bridge_namespace_t* from, native_bridge_namespace_t* to,
                         const char* shared_libs_sonames);
  void* (*loadLibraryExt)(const char* libpath, int flag, native_bridge_namespace_t* ns);
  native_bridge_namespace_t* (*getVendorNamespace)();
};

std::mutex g_lock;
std::unique_ptr<olddog::GuestRuntime> g_rt;
std::string g_last_error;
std::unordered_map<uint32_t, std::unique_ptr<native_bridge_namespace_t>> g_namespaces;
uint32_t g_next_ns_id = 1;
native_bridge_namespace_t g_vendor_ns{0, "vendor", "/vendor/lib"};

const char* kArmAbis[] = {"armeabi-v7a", "armeabi", nullptr};
const NativeBridgeRuntimeValues kArmEnv = {
    "arm",
    "armeabi-v7a",
    "armeabi",
    kArmAbis,
    2,
};

bool nb_initialize(const NativeBridgeRuntimeCallbacks* /*runtime_cbs*/,
                   const char* /*private_dir*/, const char* instruction_set) {
  std::lock_guard<std::mutex> lk(g_lock);
  if (instruction_set &&
      std::strcmp(instruction_set, "arm") != 0 &&
      std::strcmp(instruction_set, "armeabi-v7a") != 0 &&
      std::strcmp(instruction_set, "armeabi") != 0) {
    g_last_error = std::string("unsupported instruction set: ") + instruction_set;
    return false;
  }
  if (g_rt) return true;
  const char* root = std::getenv("OLDDOG_SYSROOT");
  const char* loader = std::getenv("OLDDOG_LOADER");
  std::string err;
  g_rt = olddog::GuestRuntime::create(root ? root : "/", loader ? loader : "/system/bin/olddog-loader", &err);
  if (!g_rt) {
    g_last_error = err.empty() ? "failed to initialize OldDog GuestRuntime" : err;
    return false;
  }
  return true;
}

void* nb_load_library(const char* libpath, int /*flag*/) {
  std::lock_guard<std::mutex> lk(g_lock);
  if (!g_rt || !libpath) {
    g_last_error = "OldDog NativeBridge not initialized";
    return nullptr;
  }
  std::string err;
  uint32_t h = g_rt->dlopen(libpath, &err);
  if (!h) {
    g_last_error = err.empty() ? ("dlopen failed: " + std::string(libpath)) : err;
    return nullptr;
  }
  return reinterpret_cast<void*>(static_cast<uintptr_t>(h));
}

void* nb_get_trampoline(void* handle, const char* name, const char* /*shorty*/, uint32_t /*len*/) {
  std::lock_guard<std::mutex> lk(g_lock);
  if (!g_rt || !handle || !name) return nullptr;
  uint32_t fn = g_rt->dlsym(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(handle)), name);
  if (!fn) {
    g_last_error = std::string("symbol not found: ") + name;
    return nullptr;
  }
  return reinterpret_cast<void*>(static_cast<uintptr_t>(fn));
}

bool nb_is_supported(const char* libpath) {
  if (!libpath) return false;
  std::ifstream f(libpath, std::ios::binary);
  if (!f) return false;
  uint8_t eh[20] = {};
  f.read(reinterpret_cast<char*>(eh), sizeof(eh));
  if (f.gcount() < 20) return false;
  // ELF magic + ELFCLASS32 (1) + ELFDATA2LSB (1) + EM_ARM (40)
  uint16_t e_machine = static_cast<uint16_t>(eh[18] | (eh[19] << 8));
  return eh[0] == 0x7f && eh[1] == 'E' && eh[2] == 'L' && eh[3] == 'F' &&
         eh[4] == 1 && eh[5] == 1 && e_machine == 40;
}

const NativeBridgeRuntimeValues* nb_get_app_env(const char* instruction_set) {
  if (!instruction_set) return nullptr;
  if (std::strcmp(instruction_set, "arm") == 0 ||
      std::strcmp(instruction_set, "armeabi-v7a") == 0 ||
      std::strcmp(instruction_set, "armeabi") == 0) {
    return &kArmEnv;
  }
  return nullptr;
}

bool nb_is_compatible_with(uint32_t bridge_version) {
  return bridge_version >= 1 && bridge_version <= 3;
}

void* nb_get_signal_handler(int /*signal*/) { return nullptr; }

int nb_unload_library(void* /*handle*/) { return 0; }

const char* nb_get_error() {
  std::lock_guard<std::mutex> lk(g_lock);
  return g_last_error.c_str();
}

bool nb_is_path_supported(const char* library_path) {
  return library_path != nullptr && library_path[0] == '/';
}

bool nb_init_anonymous_namespace(const char* /*public_ns*/, const char* /*anon_path*/) {
  return true;
}

native_bridge_namespace_t* nb_create_namespace(const char* name, const char* ld_library_path,
                                               const char* /*default_path*/, uint64_t /*type*/,
                                               const char* /*permitted*/,
                                               native_bridge_namespace_t* /*parent*/) {
  std::lock_guard<std::mutex> lk(g_lock);
  auto ns = std::make_unique<native_bridge_namespace_t>();
  ns->id = g_next_ns_id++;
  ns->name = name ? name : "";
  ns->search_path = ld_library_path ? ld_library_path : "";
  auto* ptr = ns.get();
  g_namespaces[ns->id] = std::move(ns);
  return ptr;
}

bool nb_link_namespaces(native_bridge_namespace_t* /*from*/, native_bridge_namespace_t* /*to*/,
                        const char* /*shared_libs*/) {
  return true;
}

void* nb_load_library_ext(const char* libpath, int flag, native_bridge_namespace_t* /*ns*/) {
  return nb_load_library(libpath, flag);
}

native_bridge_namespace_t* nb_get_vendor_namespace() { return &g_vendor_ns; }

}  // namespace

extern "C" __attribute__((visibility("default")))
NativeBridgeCallbacks NativeBridgeItf = {
    3,
    nb_initialize,
    nb_load_library,
    nb_get_trampoline,
    nb_is_supported,
    nb_get_app_env,
    nb_is_compatible_with,
    nb_get_signal_handler,
    nb_unload_library,
    nb_get_error,
    nb_is_path_supported,
    nb_init_anonymous_namespace,
    nb_create_namespace,
    nb_link_namespaces,
    nb_load_library_ext,
    nb_get_vendor_namespace,
};
