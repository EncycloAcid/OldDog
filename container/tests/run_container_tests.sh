#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Runs the self-contained OldDog container & graphics HAL integration suite.
set -euo pipefail
DIR=$(cd "$(dirname "$0")/.." && pwd)
ROOT=$(mktemp -d)
trap 'rm -rf "$ROOT"' EXIT

mkdir -p "$ROOT/system/bin" "$ROOT/data/local/tmp" "$ROOT/vendor/lib64/hw"
cat > "$ROOT/system/build.prop" <<'EOF'
# Test build.prop
ro.build.version.release=10
ro.product.cpu.abi=x86_64
EOF
cp "$DIR/build/container_test" "$ROOT/system/bin/container_test"
cp "$DIR/build/gralloc.olddog.so" "$ROOT/vendor/lib64/hw/gralloc.olddog.so"
cp "$DIR/build/hwcomposer.olddog.so" "$ROOT/vendor/lib64/hw/hwcomposer.olddog.so"
chmod +x "$ROOT/system/bin/container_test"

timeout 15 "$DIR/build/olddog-init" \
  --root "$ROOT" \
  --box "$DIR/build/olddog-box" \
  --binderd "$DIR/build/olddog-binderd" \
  --display "$DIR/build/olddog-display" \
  --exec /system/bin/container_test

# Now test AOSP gralloc.olddog.so + hwcomposer.olddog.so directly against olddog-display
rm -f "$ROOT/dev/socket/olddog_fb.raw"
"$DIR/build/olddog-display" --root "$ROOT" &
DPID=$!
trap 'kill "$DPID" 2>/dev/null || true; rm -rf "$ROOT"' EXIT
sleep 0.1
"$DIR/build/hal_test" "$ROOT"
kill "$DPID" 2>/dev/null || true
