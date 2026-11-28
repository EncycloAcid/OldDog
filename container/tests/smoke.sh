#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Runs a native Android system's own programs in the container and checks the
# results. Usage: tests/smoke.sh ROOTFS   (an x86_64 GSI rootfs on x86_64 hosts)
set -u
ROOT=$(realpath "$1")
BOX=$(dirname "$0")/../build/olddog-box
ENV=(env -i PATH=/system/bin ANDROID_ROOT=/system ANDROID_DATA=/data
     ANDROID_RUNTIME_ROOT=/apex/com.android.runtime ANDROID_TZDATA_ROOT=/apex/com.android.tzdata)
pass=0 fail=0
check() {  # check NAME EXPECTED COMMAND...
  local name=$1 want=$2; shift 2
  local got
  got=$(timeout 30 "${ENV[@]}" "$BOX" --root "$ROOT" "$@" 2>&1)
  if [ "$got" = "$want" ]; then pass=$((pass+1)); echo "ok   $name";
  else fail=$((fail+1)); echo "FAIL $name"; echo "  want: $want"; echo "  got:  $got"; fi
}
check echo        "hello"                                 /system/bin/toybox echo hello
check apex_link   "/apex/com.android.runtime/bin/linker64" /system/bin/readlink /system/bin/linker64
check apex_walk   "linker64"                              /system/bin/sh -c 'ls /apex/com.android.runtime/bin | grep -x linker64'
check build_prop  "ro.build.version.release=10"            /system/bin/sh -c 'grep ro.build.version.release= /system/build.prop'
check pipeline    "100"                                   /system/bin/sh -c 'seq 1 100 | sort -rn | head -1'
check cwd         "/system/etc"                           /system/bin/sh -c 'cd /system/etc && pwd'
check self_exe    "/system/bin/toybox"                    /system/bin/sh -c 'readlink /proc/self/exe'
check write_data  "70a3702fedb1fc7e59956a48e19173a8  /data/local/tmp/smoke" \
                  /system/bin/sh -c 'echo olddog > /data/local/tmp/smoke && md5sum /data/local/tmp/smoke && rm /data/local/tmp/smoke'
check nested_exec "a b c"                                 /system/bin/sh -c 'echo $(sh -c "echo a") $(sh -c "sh -c \"echo b\"") c'
check tzdata      "Sun Sep  9 01:46:40 UTC 2001"           /system/bin/date -u -d @1000000000
check exit_code   "7"                                     /system/bin/sh -c 'sh -c "exit 7"; echo $?'
# The guest can't take away the container's root directory handle (fd 900):
# closing it is a no-op, overwriting it is refused, and paths keep resolving.
check root_fd_close "ro.build.version.release=10" /system/bin/sh -c 'exec 900>&-; grep ro.build.version.release= /system/build.prop'
check root_fd_dup   "refused ro.build.version.release=10" /system/bin/sh -c '(exec 900</dev/null) 2>/dev/null || printf "refused "; grep ro.build.version.release= /system/build.prop'
echo "$pass passed, $fail failed"
[ "$fail" = 0 ]
