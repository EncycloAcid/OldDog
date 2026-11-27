// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "process.h"

namespace olddog {

// Reference interpreter for ARMv7-A user-mode code (ARM and Thumb-2).
//
// This is the correctness baseline for the translator: every instruction is
// implemented here first and checked by the differential tests. The ARM64 JIT
// (docs/TRANSLATOR.md) will translate hot blocks and fall back to this
// interpreter for anything it doesn't handle.

// Executes exactly one instruction. Returns false once the process stopped.
bool step(Process& p);

// Runs until the guest exits or stops on something unsupported.
void run(Process& p);

}  // namespace olddog
