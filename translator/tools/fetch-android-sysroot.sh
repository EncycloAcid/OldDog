#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
#
# Builds a guest root filesystem from the official Android 7.0 (API 24)
# ARMv7 emulator system image: the 32-bit bionic linker, libc, libm, libdl,
# libc++, liblog and the command-line tools (toybox, toolbox, sh).
#
#   tools/fetch-android-sysroot.sh [OUT_DIR]     (default: build/sysroot)
#
# Nothing extracted here is committed to the repository. Needs curl, unzip
# and debugfs (e2fsprogs).
set -euo pipefail

OUT=${1:-build/sysroot}
URL=https://dl.google.com/android/repository/sys-img/android/armeabi-v7a-24_r07.zip
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

echo "Downloading $(basename "$URL") ..."
curl -fL --retry 3 -o "$WORK/img.zip" "$URL"
unzip -q -j "$WORK/img.zip" '*/system.img' -d "$WORK"

IMG="$WORK/system.img"
# Newer images wrap the ext4 filesystem in a partition table; this one is raw ext4.
if ! debugfs -R 'ls -l /' "$IMG" >/dev/null 2>&1; then
  echo "system.img is not a plain ext4 image; unsupported layout" >&2
  exit 1
fi

mkdir -p "$OUT/system/lib" "$OUT/system/bin"
extract() {  # extract <path-in-image> <dest>
  debugfs -R "dump -p $1 $2" "$IMG" >/dev/null 2>&1
}
for f in linker toybox toolbox sh; do
  extract "/bin/$f" "$OUT/system/bin/$f"
done
for f in libc.so libm.so libdl.so libc++.so liblog.so libz.so libstdc++.so libutils.so libcutils.so libbase.so \
         libnetd_client.so libcrypto.so libselinux.so libpcre.so libpackagelistparser.so libbacktrace.so \
         libunwind.so liblzma.so; do
  extract "/lib/$f" "$OUT/system/lib/$f" || true
done
# toybox/toolbox applets (ls, cat, printf, ...) are symlinks in /system/bin.
debugfs -R 'ls -l /bin' "$IMG" 2>/dev/null | awk '$2 ~ /^120/ {print $NF}' | while read -r name; do
  target=$(debugfs -R "stat /bin/$name" "$IMG" 2>/dev/null | sed -n 's/^Fast link dest: "\(.*\)"$/\1/p')
  case "$target" in toybox|toolbox) ln -sf "$target" "$OUT/system/bin/$name" ;; esac
done
mkdir -p "$OUT/system/usr/share/zoneinfo" "$OUT/data/local/tmp"
extract /usr/share/zoneinfo/tzdata "$OUT/system/usr/share/zoneinfo/tzdata" || true
# Remove anything debugfs couldn't find (it leaves empty files).
find "$OUT" -type f -empty -delete
chmod -R u+rw "$OUT"
echo "Guest sysroot ready in $OUT:"
ls "$OUT/system/bin" "$OUT/system/lib"
