# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20)
project(olddog_translator LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

add_library(olddog_translator STATIC
  src/memory.cpp
  src/elf_loader.cpp
  src/interpreter_a32.cpp
  src/syscalls.cpp
)
target_include_directories(olddog_translator PUBLIC src)
target_compile_options(olddog_translator PRIVATE -Wall -Wextra)

add_executable(oldrun src/oldrun.cpp)
target_link_libraries(oldrun PRIVATE olddog_translator)

option(OLDDOG_BUILD_TESTS "Build unit and differential tests" ON)
if(OLDDOG_BUILD_TESTS AND NOT ANDROID)
  enable_testing()
  add_subdirectory(tests)
endif()
