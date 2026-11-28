#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
#
# Turns a generic system image into a container root filesystem:
#   gsi-to-rootfs.sh system.img OUT_DIR
#
# * copies the ext4 system image out (system-as-root layout: /init, /system, ...)
# * mounts APEXes the way apexd would: /apex/<name> -> the flattened package
#   under /system/apex (an in-rootfs symlink, resolved by the container's path
#   layer, never by the host)
# * creates the writable directories Android expects (/data, /dev, ...)
#
# The app does the same on the phone; this is the development tool. Needs
# debugfs (e2fsprogs).
set -euo pipefail
IMG=$1
OUT=$2
mkdir -p "$OUT"
debugfs -R "rdump / $OUT" "$IMG" >/dev/null 2>&1
rm -rf "$OUT/lost+found"
chmod -R u+rwX "$OUT"

# APEX packages: flattened directories (GSIs) or .apex zip files (newer
# images). Unflattened ones are unpacked from their ext4 payload.
mkdir -p "$OUT/apex"
for pkg in "$OUT"/system/apex/*; do
  base=$(basename "$pkg")
  case "$base" in *.apex)
    work=$(mktemp -d)
    unzip -q -o "$pkg" apex_payload.img apex_manifest.json -d "$work" 2>/dev/null || { rm -rf "$work"; continue; }
    name=$(sed -n 's/.*"name"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' "$work/apex_manifest.json")
    mkdir -p "$OUT/apex/$name"
    debugfs -R "rdump / $OUT/apex/$name" "$work/apex_payload.img" >/dev/null 2>&1
    rm -rf "$work" "$OUT/apex/$name/lost+found"
    continue ;;
  esac
  [ -d "$pkg" ] || continue
  name=$(sed -n 's/.*"name"[[:space:]]*:[[:space:]]*"\([^"]*\)".*/\1/p' "$pkg/apex_manifest.json" 2>/dev/null)
  [ -n "$name" ] || name=${base%.release}
  ln -sfn "/system/apex/$base" "$OUT/apex/$name"
done

# Writable state, created fresh (on a device apexd/init/vold would).
mkdir -p "$OUT"/data/{local/tmp,system,misc,app,data,dalvik-cache} "$OUT"/dev/socket "$OUT"/cache "$OUT"/mnt "$OUT"/tmp
echo "rootfs ready in $OUT:"
ls "$OUT/apex"
