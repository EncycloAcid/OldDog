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
  src/interpreter.cpp
  src/syscalls.cpp
  src/simd.cpp
  src/signals.cpp
  src/runtime.cpp
  src/jni_bridge.cpp
  src/jit_arm64.cpp
)
set_target_properties(olddog_translator PROPERTIES POSITION_INDEPENDENT_CODE ON)
# Guest rounding modes are applied with fesetround around single operations.
set_source_files_properties(src/simd.cpp PROPERTIES COMPILE_OPTIONS "-frounding-math")
target_include_directories(olddog_translator PUBLIC src)
target_compile_options(olddog_translator PRIVATE -Wall -Wextra)

add_library(nb_olddog SHARED src/native_bridge.cpp)
target_link_libraries(nb_olddog PRIVATE olddog_translator)
target_compile_options(nb_olddog PRIVATE -Wall -Wextra)

add_executable(oldrun src/oldrun.cpp)
target_link_libraries(oldrun PRIVATE olddog_translator)

option(OLDDOG_BUILD_TESTS "Build unit and differential tests" ON)
if(OLDDOG_BUILD_TESTS AND NOT ANDROID)
  enable_testing()
  add_subdirectory(tests)
endif()
