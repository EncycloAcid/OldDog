// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>

#include "process.h"

namespace olddog {

// VFPv4 and Advanced SIMD (NEON) execution, shared by the ARM and Thumb decoders.
//
// Each entry point takes the instruction in its A32 form. The Thumb decoder
// rewrites the few top bits that differ (see interpreter.cpp) before calling
// in. `pc_value` is what a read of r15 returns for this instruction.

enum class SimdStatus { kOk, kUndefined, kUnsupported };
struct SimdResult {
  SimdStatus status;
  const char* what;  // set when status != kOk
};

// Coprocessor space for cp10/cp11: VFP data processing, VLDR/VSTR/VLDM/VSTM,
// and transfers between core and extension registers (VMOV, VMRS, VDUP).
SimdResult exec_vfp(Process& p, uint32_t ins, uint32_t pc_value);
// Advanced SIMD data processing: 1111 001U xxxx...
SimdResult exec_neon_dp(Process& p, uint32_t ins);
// Advanced SIMD element/structure loads and stores: 1111 0100 xxx0...
SimdResult exec_neon_load_store(Process& p, uint32_t ins);

}  // namespace olddog
