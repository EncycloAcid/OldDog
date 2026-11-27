// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>
#include <vector>

#include "process.h"

namespace olddog {

// Loads a 32-bit ARM ELF executable into p and builds the initial Linux stack
// (argc, argv, envp, auxv). If the executable names an interpreter (PT_INTERP,
// e.g. Android's /system/bin/linker), that is loaded from p.root and started
// instead, exactly as the kernel does. On failure returns false and sets *error.
bool load_elf(Process& p, const std::string& path, const std::vector<std::string>& argv,
              const std::vector<std::string>& envp, std::string* error);

// Maps an absolute guest path into the guest root directory (p.root).
std::string guest_to_host_path(const Process& p, const std::string& guest_path);

}  // namespace olddog
