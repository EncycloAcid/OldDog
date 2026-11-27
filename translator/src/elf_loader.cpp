// SPDX-License-Identifier: Apache-2.0
#include "elf_loader.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>
#include <random>

namespace olddog {
namespace {

constexpr uint32_t kStackTop = 0xfe000000;
constexpr uint32_t kStackSize = 8u << 20;
// Where position-independent executables and the dynamic linker go, roughly
// where a 32-bit Android kernel would put them.
constexpr uint32_t kExecutableBase = 0x00400000;
constexpr uint32_t kInterpreterBase = 0xf0000000;

// ELF32 structures, defined here so the loader builds on any host.
struct Ehdr {
  uint8_t ident[16];
  uint16_t type, machine;
  uint32_t version, entry, phoff, shoff, flags;
  uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
};
struct Phdr {
  uint32_t type, offset, vaddr, paddr, filesz, memsz, flags, align;
};
static_assert(sizeof(Ehdr) == 52 && sizeof(Phdr) == 32, "ELF32 layout");

enum : uint32_t { PT_LOAD = 1, PT_INTERP = 3, PT_PHDR = 6 };
enum : uint16_t { ET_EXEC = 2, ET_DYN = 3, EM_ARM = 40 };
enum : uint32_t {
  AT_NULL = 0, AT_PHDR = 3, AT_PHENT = 4, AT_PHNUM = 5, AT_PAGESZ = 6, AT_BASE = 7,
  AT_FLAGS = 8, AT_ENTRY = 9, AT_UID = 11, AT_EUID = 12, AT_GID = 13, AT_EGID = 14,
  AT_PLATFORM = 15, AT_HWCAP = 16, AT_CLKTCK = 17, AT_SECURE = 23, AT_RANDOM = 25,
  AT_HWCAP2 = 26, AT_EXECFN = 31,
};
// What we advertise to the guest (a Cortex-A15-class CPU). Keep in sync with
// what the interpreter implements.
constexpr uint32_t kHwcap = (1 << 1) /* HALF */ | (1 << 2) /* THUMB */ |
                            (1 << 4) /* FAST_MULT */ | (1 << 6) /* VFP */ |
                            (1 << 7) /* EDSP */ | (1 << 12) /* NEON */ |
                            (1 << 13) /* VFPv3 */ | (1 << 15) /* TLS */ |
                            (1 << 16) /* VFPv4 */ | (1 << 17) /* IDIVA */ |
                            (1 << 18) /* IDIVT */ | (1 << 19) /* VFPD32 */;

}  // namespace

namespace {

struct Image {
  uint32_t bias = 0;
  uint32_t entry = 0;
  uint32_t phdr = 0;
  uint32_t phnum = 0;
  uint32_t end = 0;      // first page after the highest segment
  std::string interp;    // PT_INTERP, if any
};

bool read_file(const std::string& path, std::vector<uint8_t>* out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return false;
  out->assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return true;
}

// Maps one ELF image. ET_DYN images go at `dyn_base` (0 = anywhere free).
bool load_image(Process& p, const std::string& host_path, uint32_t dyn_base, Image* img, std::string* error) {
  std::vector<uint8_t> file;
  if (!read_file(host_path, &file)) {
    *error = "can't open " + host_path;
    return false;
  }
  Ehdr eh;
  if (file.size() < sizeof eh) {
    *error = "file too small to be an ELF executable";
    return false;
  }
  std::memcpy(&eh, file.data(), sizeof eh);
  if (std::memcmp(eh.ident, "\x7f" "ELF", 4) != 0) {
    *error = "not an ELF file";
    return false;
  }
  if (eh.ident[4] != 1 || eh.ident[5] != 1 || eh.machine != EM_ARM) {
    *error = "not a 32-bit little-endian ARM executable";
    return false;
  }
  if (eh.type != ET_EXEC && eh.type != ET_DYN) {
    *error = "not an executable";
    return false;
  }
  if (eh.phentsize != sizeof(Phdr) || uint64_t(eh.phoff) + uint64_t(eh.phnum) * sizeof(Phdr) > file.size()) {
    *error = "corrupt program headers";
    return false;
  }
  std::vector<Phdr> ph(eh.phnum);
  std::memcpy(ph.data(), file.data() + eh.phoff, eh.phnum * sizeof(Phdr));

  // Extent of all PT_LOAD segments, so ET_DYN images get one contiguous range.
  uint64_t lo = ~0ull, hi = 0;
  for (auto& h : ph) {
    if (h.type != PT_LOAD || h.memsz == 0) continue;
    lo = std::min<uint64_t>(lo, GuestMemory::page_down(h.vaddr));
    hi = std::max<uint64_t>(hi, GuestMemory::page_up(uint64_t(h.vaddr) + h.memsz));
  }
  if (hi == 0) {
    *error = "no loadable segments";
    return false;
  }
  uint32_t bias = 0;
  if (eh.type == ET_DYN) {
    uint32_t base = dyn_base ? dyn_base : p.mem.map_anywhere(uint32_t(hi - lo), kProtRead);
    if (!base) {
      *error = "no room in the guest address space";
      return false;
    }
    if (!dyn_base) p.mem.unmap(base, uint32_t(hi - lo));  // just reserving a hole; mapped below
    bias = base - uint32_t(lo);
  }

  img->bias = bias;
  img->entry = eh.entry + bias;
  img->phnum = eh.phnum;
  img->phdr = 0;
  img->end = uint32_t(hi) + bias;
  img->interp.clear();
  for (auto& h : ph) {
    if (h.type == PT_PHDR) img->phdr = h.vaddr + bias;
    if (h.type == PT_INTERP && h.filesz > 1 && uint64_t(h.offset) + h.filesz <= file.size())
      img->interp.assign(reinterpret_cast<const char*>(file.data() + h.offset), h.filesz - 1);
    if (h.type != PT_LOAD || h.memsz == 0) continue;
    if (h.filesz > h.memsz || uint64_t(h.offset) + h.filesz > file.size()) {
      *error = "corrupt PT_LOAD segment";
      return false;
    }
    const uint32_t vaddr = h.vaddr + bias;
    const uint32_t start = GuestMemory::page_down(vaddr);
    const uint64_t end = GuestMemory::page_up(uint64_t(vaddr) + h.memsz);
    // Segments may share a page at their edges; only map pages not yet mapped.
    for (uint64_t pg = start; pg < end; pg += GuestMemory::kPageSize) {
      if (!p.mem.is_mapped(uint32_t(pg), 1) &&
          !p.mem.map_fixed(uint32_t(pg), GuestMemory::kPageSize, kProtRead | kProtWrite | kProtExec)) {
        *error = "can't map segment";
        return false;
      }
    }
    std::memcpy(p.mem.host(vaddr), file.data() + h.offset, h.filesz);
    if (h.offset == 0 && !img->phdr) img->phdr = vaddr + eh.phoff;
  }
  // Note: pages stay host-writable regardless of p_flags. Write-protecting
  // code matters once the JIT needs to notice self-modifying code.
  return true;
}

}  // namespace

std::string guest_to_host_path(const Process& p, const std::string& guest_path) {
  if (p.root.empty() || guest_path.empty() || guest_path[0] != '/') return guest_path;
  return p.root + guest_path;
}

bool load_elf(Process& p, const std::string& path, const std::vector<std::string>& argv,
              const std::vector<std::string>& envp, std::string* error) {
  Image exe;
  if (!load_image(p, path, kExecutableBase, &exe, error)) return false;
  p.exe_path = path;

  Image interp;
  bool has_interp = !exe.interp.empty();
  if (has_interp) {
    const std::string host = guest_to_host_path(p, exe.interp);
    if (p.root.empty()) {
      *error = "dynamically linked (needs " + exe.interp + "); pass --root with an Android system tree";
      return false;
    }
    if (!load_image(p, host, kInterpreterBase, &interp, error)) {
      *error = exe.interp + ": " + *error;
      return false;
    }
  }

  p.brk_start = p.brk_cur = exe.end;
  map_vectors_page(p);

  // --- Stack -------------------------------------------------------------
  const uint32_t stack_lo = kStackTop - kStackSize;
  if (!p.mem.map_fixed(stack_lo, kStackSize, kProtRead | kProtWrite)) {
    *error = "can't map stack";
    return false;
  }
  uint32_t sp = kStackTop;
  auto push_bytes = [&](const void* data, uint32_t n) {
    sp -= n;
    std::memcpy(p.mem.host(sp), data, n);
    return sp;
  };
  auto push_str = [&](const std::string& s) { return push_bytes(s.c_str(), uint32_t(s.size() + 1)); };

  std::vector<uint32_t> argv_ptrs, envp_ptrs;
  uint32_t execfn = push_str(argv.empty() ? path : argv[0]);
  for (auto& s : envp) envp_ptrs.push_back(push_str(s));
  for (auto& s : argv) argv_ptrs.push_back(push_str(s));
  uint32_t platform = push_str("v7l");
  uint8_t rnd[16];
  std::random_device rd;
  for (auto& b : rnd) b = uint8_t(rd());
  uint32_t random = push_bytes(rnd, sizeof rnd);

  std::vector<uint32_t> aux = {
      AT_PHDR, exe.phdr, AT_PHENT, sizeof(Phdr), AT_PHNUM, exe.phnum,
      AT_PAGESZ, GuestMemory::kPageSize, AT_BASE, has_interp ? interp.bias : 0, AT_FLAGS, 0,
      AT_ENTRY, exe.entry, AT_UID, 10000, AT_EUID, 10000, AT_GID, 10000,
      AT_EGID, 10000, AT_PLATFORM, platform, AT_HWCAP, kHwcap, AT_CLKTCK, 100,
      AT_SECURE, 0, AT_RANDOM, random, AT_HWCAP2, 0, AT_EXECFN, execfn,
      AT_NULL, 0,
  };
  std::vector<uint32_t> words;
  words.push_back(uint32_t(argv_ptrs.size()));
  words.insert(words.end(), argv_ptrs.begin(), argv_ptrs.end());
  words.push_back(0);
  words.insert(words.end(), envp_ptrs.begin(), envp_ptrs.end());
  words.push_back(0);
  words.insert(words.end(), aux.begin(), aux.end());

  sp = (sp - uint32_t(words.size() * 4)) & ~15u;  // AAPCS wants 8; Linux gives 16.
  std::memcpy(p.mem.host(sp), words.data(), words.size() * 4);

  p.cpu = Cpu{};
  p.cpu.r[13] = sp;
  const uint32_t entry = has_interp ? interp.entry : exe.entry;
  p.cpu.thumb = entry & 1;
  p.cpu.r[15] = entry & ~1u;
  return true;
}

}  // namespace olddog
