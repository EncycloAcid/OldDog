# SPDX-License-Identifier: Apache-2.0
# Runs the host build and the guest build of one test program and requires
# identical stdout and exit status.
foreach(f HOST RUNNER GUEST)
  if(NOT EXISTS "${${f}}")
    message(FATAL_ERROR "missing ${f}: ${${f}}")
  endif()
endforeach()
execute_process(COMMAND ${HOST} OUTPUT_VARIABLE host_out RESULT_VARIABLE host_rc)
execute_process(COMMAND ${RUNNER} ${GUEST} OUTPUT_VARIABLE guest_out ERROR_VARIABLE guest_err RESULT_VARIABLE guest_rc)
if(NOT host_rc MATCHES "^[0-9]+$" OR NOT guest_rc MATCHES "^[0-9]+$")
  message(FATAL_ERROR "a run crashed or didn't start: native=${host_rc} oldrun=${guest_rc}\n${guest_err}")
endif()
if(NOT host_out STREQUAL guest_out OR NOT host_rc STREQUAL guest_rc)
  message(FATAL_ERROR
    "Guest output differs from native.\n"
    "--- native (exit ${host_rc}) ---\n${host_out}\n"
    "--- oldrun (exit ${guest_rc}) ---\n${guest_out}\n${guest_err}")
endif()
