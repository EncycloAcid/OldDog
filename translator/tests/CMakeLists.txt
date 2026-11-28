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

  # Our own programs built against the sysroot's bionic (Android's softfp
  # armeabi-v7a ABI), installed inside the guest root so the linker finds them.
  find_program(OLDDOG_ANDROID_CLANG NAMES clang clang-18 clang-17 clang-16)
  if(OLDDOG_ANDROID_CLANG)
    set(B ${CMAKE_CURRENT_SOURCE_DIR}/bionic)
    set(G ${PROJECT_SOURCE_DIR}/guest)
    set(OUT ${OLDDOG_SYSROOT}/data/local/tmp/olddog)
    set(ACF --target=armv7a-linux-androideabi24 -mcpu=cortex-a15 -mthumb -O2 -fPIC -ffreestanding -fno-builtin
            -fno-stack-protector -nostdlib -fuse-ld=lld -L${OLDDOG_SYSROOT}/system/lib -I${G}
            -Wl,--dynamic-linker=/system/bin/linker)
    add_custom_command(OUTPUT ${OUT}/hello
      COMMAND ${CMAKE_COMMAND} -E make_directory ${OUT}
      COMMAND ${OLDDOG_ANDROID_CLANG} ${ACF} -fPIE -pie -o ${OUT}/hello ${G}/crt.c ${B}/hello.c -lc -lm
      DEPENDS ${G}/crt.c ${B}/hello.c ${G}/bionic.h)
    add_custom_command(OUTPUT ${OUT}/libplugin.so
      COMMAND ${CMAKE_COMMAND} -E make_directory ${OUT}
      COMMAND ${OLDDOG_ANDROID_CLANG} ${ACF} -shared -o ${OUT}/libplugin.so ${B}/plugin.c -lc -lm
      DEPENDS ${B}/plugin.c ${G}/bionic.h)
    add_custom_command(OUTPUT ${OUT}/dl
      COMMAND ${OLDDOG_ANDROID_CLANG} ${ACF} -fPIE -pie -o ${OUT}/dl ${G}/crt.c ${B}/dl.c -lc -ldl
      DEPENDS ${G}/crt.c ${B}/dl.c ${G}/bionic.h ${OUT}/libplugin.so)
    add_custom_command(OUTPUT ${OUT}/threads
      COMMAND ${OLDDOG_ANDROID_CLANG} ${ACF} -fPIE -pie -o ${OUT}/threads ${G}/crt.c ${B}/threads.c -lc
      DEPENDS ${G}/crt.c ${B}/threads.c ${G}/bionic.h)
    # The guest half of GuestRuntime (ARM state: it uses 24-bit svc immediates).
    string(REPLACE "-mthumb" "-marm" LOADER_FLAGS "${ACF}")
    add_custom_command(OUTPUT ${OUT}/olddog-loader
      COMMAND ${OLDDOG_ANDROID_CLANG} ${LOADER_FLAGS} -fPIE -pie -o ${OUT}/olddog-loader ${G}/crt.c ${G}/loader.c -lc -ldl
      DEPENDS ${G}/crt.c ${G}/loader.c ${G}/bionic.h)
    add_custom_target(bionic_programs ALL DEPENDS ${OUT}/hello ${OUT}/dl ${OUT}/libplugin.so ${OUT}/threads
                      ${OUT}/olddog-loader)

    # A guest JNI library and a host driver with a fake Java VM.
    set(J ${CMAKE_CURRENT_SOURCE_DIR}/jni)
    add_custom_command(OUTPUT ${OUT}/libjnigame.so
      COMMAND ${OLDDOG_ANDROID_CLANG} ${ACF} -shared -o ${OUT}/libjnigame.so ${J}/jnigame.c -lc
      DEPENDS ${J}/jnigame.c ${J}/jni_min.h ${G}/bionic.h)
    add_custom_target(jni_guest_lib ALL DEPENDS ${OUT}/libjnigame.so)
    add_executable(jni_test jni/jni_test.cpp)
    target_link_libraries(jni_test PRIVATE olddog_translator)
    add_test(NAME jni_bridge
      COMMAND ${CMAKE_COMMAND} -DCOMMAND=$<TARGET_FILE:jni_test>
        "-DARGS=${OLDDOG_SYSROOT};/data/local/tmp/olddog/olddog-loader;/data/local/tmp/olddog/libjnigame.so"
        -DEXPECT_FILE=${J}/jni_test.expected -P ${CMAKE_CURRENT_SOURCE_DIR}/run_host.cmake)

    add_executable(runtime_test runtime/runtime_test.cpp)
    target_link_libraries(runtime_test PRIVATE olddog_translator)
    add_test(NAME runtime_host_calls
      COMMAND ${CMAKE_COMMAND} -DCOMMAND=$<TARGET_FILE:runtime_test> "-DARGS=${OLDDOG_SYSROOT};/data/local/tmp/olddog/olddog-loader"
        -DEXPECT_FILE=${CMAKE_CURRENT_SOURCE_DIR}/runtime/runtime_test.expected
        -P ${CMAKE_CURRENT_SOURCE_DIR}/run_host.cmake)
    add_test(NAME android_bionic_threads
      COMMAND ${CMAKE_COMMAND} -DRUNNER=$<TARGET_FILE:oldrun> -DROOT=${OLDDOG_SYSROOT}
        -DPROGRAM=/data/local/tmp/olddog/threads -DEXPECT_FILE=${B}/threads.expected
        -P ${CMAKE_CURRENT_SOURCE_DIR}/run_android.cmake)
    add_test(NAME android_bionic_hello_output
      COMMAND ${CMAKE_COMMAND} -DRUNNER=$<TARGET_FILE:oldrun> -DROOT=${OLDDOG_SYSROOT}
        -DPROGRAM=/data/local/tmp/olddog/hello -DARGS=world -DEXPECT_FILE=${B}/hello.expected -DEXPECT_RC=3
        -P ${CMAKE_CURRENT_SOURCE_DIR}/run_android.cmake)
    add_test(NAME android_bionic_dlopen
      COMMAND ${CMAKE_COMMAND} -DRUNNER=$<TARGET_FILE:oldrun> -DROOT=${OLDDOG_SYSROOT}
        -DPROGRAM=/data/local/tmp/olddog/dl -DARGS=/data/local/tmp/olddog/libplugin.so -DEXPECT_FILE=${B}/dl.expected
        -P ${CMAKE_CURRENT_SOURCE_DIR}/run_android.cmake)
  endif()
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
