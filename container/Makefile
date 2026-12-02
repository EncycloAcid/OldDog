# SPDX-License-Identifier: Apache-2.0
# OldDog container binaries and AOSP graphics HALs for host (x86_64) and phones (aarch64).
CC = clang
COMMON_FLAGS = -O2 -ffreestanding -fno-stack-protector -fno-builtin -nostdlib -static -fpie \
               -fuse-ld=lld -Wall -Wextra -Wno-unused-parameter
HAL_FLAGS    = -O2 -ffreestanding -fno-stack-protector -fno-builtin -nostdlib -shared -fPIC \
               -fuse-ld=lld -Wall -Wextra -Wno-unused-parameter
BOX_FLAGS    = $(COMMON_FLAGS) -Wl,--image-base=0x3000000000

HEADERS = src/sys.h src/binder_proto.h src/display_proto.h src/prop_area.h hal/aosp_hal.h

HOST_BINS  = build/olddog-box build/olddog-binderd build/olddog-init build/olddog-display \
             build/gralloc.olddog.so build/hwcomposer.olddog.so build/libGLES_olddog.so
ARM64_BINS = build/olddog-box-arm64 build/olddog-binderd-arm64 build/olddog-init-arm64 build/olddog-display-arm64 \
             build/gralloc.olddog-arm64.so build/hwcomposer.olddog-arm64.so build/libGLES_olddog-arm64.so
JNI_DIR    = ../app/src/main/jniLibs/arm64-v8a

all: $(HOST_BINS) $(ARM64_BINS)

build/olddog-box: src/box.c $(HEADERS)
	@mkdir -p build
	$(CC) $(BOX_FLAGS) -o $@ $<

build/olddog-box-arm64: src/box.c $(HEADERS)
	@mkdir -p build
	$(CC) $(BOX_FLAGS) --target=aarch64-linux-gnu -o $@ $<

build/olddog-binderd: src/olddog-binderd.c $(HEADERS)
	@mkdir -p build
	$(CC) $(COMMON_FLAGS) -o $@ $<

build/olddog-binderd-arm64: src/olddog-binderd.c $(HEADERS)
	@mkdir -p build
	$(CC) $(COMMON_FLAGS) --target=aarch64-linux-gnu -o $@ $<

build/olddog-init: src/olddog-init.c $(HEADERS)
	@mkdir -p build
	$(CC) $(COMMON_FLAGS) -o $@ $<

build/olddog-init-arm64: src/olddog-init.c $(HEADERS)
	@mkdir -p build
	$(CC) $(COMMON_FLAGS) --target=aarch64-linux-gnu -o $@ $<

build/olddog-display: src/olddog-display.c $(HEADERS)
	@mkdir -p build
	$(CC) $(COMMON_FLAGS) -o $@ $<

build/olddog-display-arm64: src/olddog-display.c $(HEADERS)
	@mkdir -p build
	$(CC) $(COMMON_FLAGS) --target=aarch64-linux-gnu -o $@ $<

build/gralloc.olddog.so: hal/gralloc_olddog.c $(HEADERS)
	@mkdir -p build
	$(CC) $(HAL_FLAGS) -o $@ $<

build/gralloc.olddog-arm64.so: hal/gralloc_olddog.c $(HEADERS)
	@mkdir -p build
	$(CC) $(HAL_FLAGS) --target=aarch64-linux-gnu -o $@ $<

build/hwcomposer.olddog.so: hal/hwcomposer_olddog.c $(HEADERS)
	@mkdir -p build
	$(CC) $(HAL_FLAGS) -o $@ $<

build/hwcomposer.olddog-arm64.so: hal/hwcomposer_olddog.c $(HEADERS)
	@mkdir -p build
	$(CC) $(HAL_FLAGS) --target=aarch64-linux-gnu -o $@ $<

build/libGLES_olddog.so: hal/gles_olddog.c $(HEADERS)
	@mkdir -p build
	$(CC) $(HAL_FLAGS) -o $@ $<

build/libGLES_olddog-arm64.so: hal/gles_olddog.c $(HEADERS)
	@mkdir -p build
	$(CC) $(HAL_FLAGS) --target=aarch64-linux-gnu -o $@ $<

install-android: $(ARM64_BINS)
	@mkdir -p $(JNI_DIR)
	cp build/olddog-box-arm64            $(JNI_DIR)/libolddog_box.so
	cp build/olddog-binderd-arm64        $(JNI_DIR)/libolddog_binderd.so
	cp build/olddog-init-arm64           $(JNI_DIR)/libolddog_init.so
	cp build/olddog-display-arm64        $(JNI_DIR)/libolddog_display.so
	cp build/gralloc.olddog-arm64.so     $(JNI_DIR)/libgralloc_olddog.so
	cp build/hwcomposer.olddog-arm64.so  $(JNI_DIR)/libhwcomposer_olddog.so
	cp build/libGLES_olddog-arm64.so     $(JNI_DIR)/libGLES_olddog.so

test-unit: $(HOST_BINS)
	gcc -O2 -static -Isrc -o build/container_test tests/container_test.c
	gcc -O2 -I. -o build/hal_test tests/hal_test.c -ldl
	tests/run_container_tests.sh

test: build/olddog-box
	gcc -O2 -static -o $(ROOTFS)/data/local/tmp/fdtest tests/fdtest.c
	tests/smoke.sh $(ROOTFS)

clean:
	rm -rf build
.PHONY: all install-android test-unit test clean
