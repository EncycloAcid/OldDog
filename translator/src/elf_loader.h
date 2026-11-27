// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <string>
#include <vector>

#include "process.h"

namespace olddog {

// Loads a statically linked 32-bit ARM ELF executable into p and builds the
// initial Linux stack (argc, argv, envp, auxv). On failure returns false and
// sets *error.
bool load_elf(Process& p, const std::string& path, const std::vector<std::string>& argv,
              const std::vector<std::string>& envp, std::string* error);

}  // namespace olddog
