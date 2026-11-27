# SPDX-License-Identifier: Apache-2.0

add_executable(unit_tests unit_tests.cpp)
target_link_libraries(unit_tests PRIVATE olddog_translator)
add_test(NAME unit_tests COMMAND unit_tests)

# Real Android 7.0 userspace (bionic linker, libc, toybox, mksh) running as
# guest code. Needs a sysroot from tools/fetch-android-sysroot.sh.
set(OLDDOG_SYSROOT "${CMAKE_BINARY_DIR}/sysroot" CACHE PATH "Android guest root for the android_* tests")
if(EXISTS "${OLDDOG_SYSROOT}/system/bin/linker")
  function(android_test name program args expect)
    set(rc 0)
    if(ARGC GREATER 4)
      set(rc ${ARGV4})
    endif()
    add_test(NAME android_${name}
      COMMAND ${CMAKE_COMMAND} -DRUNNER=$<TARGET_FILE:oldrun> -DROOT=${OLDDOG_SYSROOT}
        -DPROGRAM=${program} "-DARGS=${args}" "-DEXPECT=${expect}" -DEXPECT_RC=${rc}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/run_android.cmake)
  endfunction()
  android_test(toybox_echo /system/bin/toybox "echo;hello from android" "hello from android\\n")
  android_test(uname /system/bin/uname "-m" "armv7l\\n")
  android_test(date_tzdata /system/bin/date "-u;-d;@0;+%Y-%m-%d %H:%M" "1970-01-01 00:00\\n")
  android_test(sh_exit_code /system/bin/sh "-c;exit 7" "" 7)
  file(GLOB android_scripts ${CMAKE_CURRENT_SOURCE_DIR}/android/*.sh)
  foreach(script ${android_scripts})
    get_filename_component(name ${script} NAME_WE)
    add_test(NAME android_sh_${name}
      COMMAND ${CMAKE_COMMAND} -DRUNNER=$<TARGET_FILE:oldrun> -DROOT=${OLDDOG_SYSROOT} -DSCRIPT=${script}
        -DEXPECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/android/${name}.expected
        -P ${CMAKE_CURRENT_SOURCE_DIR}/run_android.cmake)
  endforeach()
else()
  message(STATUS "No Android sysroot at ${OLDDOG_SYSROOT}: skipping android_* tests (see tools/fetch-android-sysroot.sh)")
endif()

# Differential tests need clang (any build of it can target ARM) and lld.
find_program(OLDDOG_CLANG NAMES clang clang-18 clang-17 clang-16)
find_program(OLDDOG_LLD NAMES ld.lld ld.lld-18 ld.lld-17 ld.lld-16)
if(NOT OLDDOG_CLANG OR NOT OLDDOG_LLD)
  message(WARNING "clang/ld.lld not found: skipping differential guest tests")
  return()
endif()

set(GUEST_PROGRAMS hello arith memory control interwork float neon)
# Each program is built in ARM and Thumb-2 mode at several optimisation levels.
set(GUEST_MODES arm thumb)
set(GUEST_OPT_LEVELS O0 O2 Os)
# Hard-float ABI with NEON/VFPv4, as Android armeabi-v7a code is built today.
# FP contraction is off on both sides so neither compiler fuses on its own.
set(FP_FLAGS -ffp-contract=off -fno-math-errno)
set(GUEST_FLAGS
  --target=armv7a-linux-gnueabihf -mcpu=cortex-a15 -mfpu=neon-vfpv4 -mfloat-abi=hard ${FP_FLAGS}
  -ffreestanding -fno-builtin -fno-stack-protector -fno-pic
  -nostdlib -static -fuse-ld=lld -Wno-unused-function
  -DOLDDOG_GUEST)

set(guest_elfs)
foreach(prog ${GUEST_PROGRAMS})
  set(src ${CMAKE_CURRENT_SOURCE_DIR}/guest/${prog}.c)

  add_executable(native_${prog} ${src})
  target_compile_options(native_${prog} PRIVATE -O1 -Wno-unused-function ${FP_FLAGS})
  target_link_libraries(native_${prog} PRIVATE m)

  foreach(mode ${GUEST_MODES})
    foreach(opt ${GUEST_OPT_LEVELS})
      set(elf ${CMAKE_CURRENT_BINARY_DIR}/guest_${prog}_${mode}_${opt}.elf)
      add_custom_command(
        OUTPUT ${elf}
        COMMAND ${OLDDOG_CLANG} ${GUEST_FLAGS} -m${mode} -${opt} -o ${elf} ${src}
        DEPENDS ${src} ${CMAKE_CURRENT_SOURCE_DIR}/guest/tinyrt.h
        COMMENT "Building 32-bit ARM guest ${prog} (${mode}, -${opt})")
      list(APPEND guest_elfs ${elf})
      add_test(NAME diff_${prog}_${mode}_${opt}
        COMMAND ${CMAKE_COMMAND}
          -DHOST=$<TARGET_FILE:native_${prog}>
          -DRUNNER=$<TARGET_FILE:oldrun>
          -DGUEST=${elf}
          -P ${CMAKE_CURRENT_SOURCE_DIR}/run_diff.cmake)
    endforeach()
  endforeach()
endforeach()
add_custom_target(guest_programs ALL DEPENDS ${guest_elfs})
