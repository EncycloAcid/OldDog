# SPDX-License-Identifier: Apache-2.0
# Runs a host test program and compares its stdout with an expected file.
execute_process(COMMAND ${COMMAND} ${ARGS} OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE rc TIMEOUT 120)
file(READ ${EXPECT_FILE} expect)
if(NOT out STREQUAL expect OR NOT rc STREQUAL "0")
  message(FATAL_ERROR "--- expected ---\n${expect}\n--- got (exit ${rc}) ---\n${out}\n${err}")
endif()
