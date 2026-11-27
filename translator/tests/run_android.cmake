# SPDX-License-Identifier: Apache-2.0
# Runs a program under oldrun inside the Android sysroot and checks its stdout
# and exit status. With SCRIPT, runs `sh -s` with the script on stdin.
#   -DRUNNER=oldrun -DROOT=sysroot (-DPROGRAM=/system/bin/x -DARGS=a;b | -DSCRIPT=file.sh)
#   -DEXPECT_FILE=file | -DEXPECT=text   [-DEXPECT_RC=0]
if(SCRIPT)
  execute_process(COMMAND ${RUNNER} --root ${ROOT} ${ROOT}/system/bin/sh -s
                  OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE rc TIMEOUT 60 INPUT_FILE ${SCRIPT})
else()
  execute_process(COMMAND ${RUNNER} --root ${ROOT} ${ROOT}${PROGRAM} ${ARGS}
                  OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE rc TIMEOUT 60 INPUT_FILE /dev/null)
endif()
if(NOT DEFINED EXPECT_RC)
  set(EXPECT_RC 0)
endif()
if(EXPECT_FILE)
  file(READ ${EXPECT_FILE} EXPECT)
else()
  string(REPLACE "\\n" "\n" EXPECT "${EXPECT}")
endif()
if(NOT out STREQUAL EXPECT OR NOT rc STREQUAL EXPECT_RC)
  message(FATAL_ERROR "--- expected (exit ${EXPECT_RC}) ---\n${EXPECT}\n--- got (exit ${rc}) ---\n${out}\n${err}")
endif()
