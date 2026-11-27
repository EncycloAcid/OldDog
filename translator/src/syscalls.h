// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "process.h"

namespace olddog {

// Services an ARM EABI Linux system call: number in r7, arguments in r0-r6,
// result (or -errno) in r0. Calls that touch memory translate guest pointers
// and 32-bit struct layouts to the host's.
void handle_syscall(Process& p);

}  // namespace olddog
