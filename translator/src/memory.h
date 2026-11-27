// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace olddog {

// Guest page protection bits (same values as Linux PROT_*).
enum : int { kProtRead = 1, kProtWrite = 2, kProtExec = 4 };

// The guest's 32-bit address space, backed by one 4 GiB host reservation.
//
// Guest address A lives at host address base() + A. Because every 32-bit value
// is a valid offset into the reservation, translating an address costs one add
// and needs no bounds check. Touching an unmapped page faults on the host and
// is reported as a guest fault. The future ARM64 JIT relies on the same layout:
// it keeps base() in a fixed register and emits `ldr w0, [xBase, w1, uxtw]`.
class GuestMemory {
 public:
  static constexpr uint64_t kSize = 1ull << 32;
  static constexpr uint32_t kPageSize = 4096;

  GuestMemory();
  ~GuestMemory();
  GuestMemory(const GuestMemory&) = delete;
  GuestMemory& operator=(const GuestMemory&) = delete;

  uint8_t* base() const { return base_; }
  uint8_t* host(uint32_t addr) const { return base_ + addr; }
  bool contains_host(const void* p) const {
    auto h = static_cast<const uint8_t*>(p);
    return h >= base_ && h < base_ + kSize;
  }

  template <typename T>
  T read(uint32_t addr) const {
    T v;
    std::memcpy(&v, base_ + addr, sizeof(T));
    return v;
  }
  template <typename T>
  void write(uint32_t addr, T v) {
    std::memcpy(base_ + addr, &v, sizeof(T));
  }

  // Maps zero-filled pages at a fixed, page-aligned address. Replaces any
  // existing mapping in that range.
  bool map_fixed(uint32_t addr, uint32_t len, int prot);
  // Finds a free range of at least len bytes at or above hint. Returns 0 on failure.
  uint32_t map_anywhere(uint32_t len, int prot, uint32_t hint = kMmapBase);
  bool unmap(uint32_t addr, uint32_t len);
  bool protect(uint32_t addr, uint32_t len, int prot);
  bool is_mapped(uint32_t addr, uint32_t len) const;

  static constexpr uint32_t kMmapBase = 0x40000000;

  static uint32_t page_down(uint32_t a) { return a & ~(kPageSize - 1); }
  static uint64_t page_up(uint64_t a) { return (a + kPageSize - 1) & ~uint64_t(kPageSize - 1); }

 private:
  uint8_t* base_ = nullptr;
  // One byte per guest page: 0 = unmapped, otherwise 0x80 | prot.
  std::vector<uint8_t> pages_;
};

}  // namespace olddog
