// SPDX-License-Identifier: Apache-2.0
#include "memory.h"

#include <sys/mman.h>

#include <cstdio>
#include <cstdlib>

namespace olddog {
namespace {

// Extra inaccessible bytes past 4 GiB, so an 8-byte access at 0xfffffffc
// faults inside our reservation instead of touching unrelated host memory.
constexpr uint64_t kGuard = 1 << 16;

int host_prot(int prot) {
  int p = 0;
  // The interpreter fetches code as data, so executable implies readable.
  if (prot & (kProtRead | kProtExec)) p |= PROT_READ;
  if (prot & kProtWrite) p |= PROT_WRITE;
  return p;
}

}  // namespace

GuestMemory::GuestMemory() : pages_(kSize / kPageSize, 0) {
  void* p = mmap(nullptr, kSize + kGuard, PROT_NONE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  if (p == MAP_FAILED) {
    std::perror("olddog: reserving 4 GiB guest address space");
    std::abort();
  }
  base_ = static_cast<uint8_t*>(p);
}

GuestMemory::~GuestMemory() { munmap(base_, kSize + kGuard); }

bool GuestMemory::map_fixed(uint32_t addr, uint32_t len, int prot) {
  if (addr % kPageSize || len == 0) return false;
  uint64_t size = page_up(len);
  if (addr + size > kSize) return false;
  void* p = mmap(base_ + addr, size, host_prot(prot),
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
  if (p == MAP_FAILED) return false;
  for (uint64_t pg = addr / kPageSize; pg < (addr + size) / kPageSize; ++pg)
    pages_[pg] = uint8_t(0x80 | prot);
  return true;
}

uint32_t GuestMemory::map_anywhere(uint32_t len, int prot, uint32_t hint) {
  uint64_t need = page_up(len) / kPageSize;
  if (need == 0) return 0;
  uint64_t start = page_down(hint < 0x10000 ? kMmapBase : hint) / kPageSize;
  uint64_t run = 0;
  for (uint64_t pg = start; pg < pages_.size(); ++pg) {
    run = pages_[pg] ? 0 : run + 1;
    if (run == need) {
      auto addr = uint32_t((pg - need + 1) * kPageSize);
      return map_fixed(addr, uint32_t(need * kPageSize), prot) ? addr : 0;
    }
  }
  return 0;
}

bool GuestMemory::unmap(uint32_t addr, uint32_t len) {
  if (addr % kPageSize) return false;
  uint64_t size = page_up(len);
  if (addr + size > kSize) return false;
  // Re-reserve rather than munmap, so the host never reuses the hole.
  void* p = mmap(base_ + addr, size, PROT_NONE,
                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0);
  if (p == MAP_FAILED) return false;
  for (uint64_t pg = addr / kPageSize; pg < (addr + size) / kPageSize; ++pg) pages_[pg] = 0;
  return true;
}

bool GuestMemory::protect(uint32_t addr, uint32_t len, int prot) {
  if (addr % kPageSize) return false;
  uint64_t size = page_up(len);
  if (addr + size > kSize || !is_mapped(addr, uint32_t(size))) return false;
  if (mprotect(base_ + addr, size, host_prot(prot)) != 0) return false;
  for (uint64_t pg = addr / kPageSize; pg < (addr + size) / kPageSize; ++pg)
    pages_[pg] = uint8_t(0x80 | prot);
  return true;
}

bool GuestMemory::is_mapped(uint32_t addr, uint32_t len) const {
  uint64_t end = uint64_t(addr) + len;
  if (end > kSize) return false;
  for (uint64_t pg = addr / kPageSize; pg < page_up(end) / kPageSize; ++pg)
    if (!pages_[pg]) return false;
  return true;
}

}  // namespace olddog
