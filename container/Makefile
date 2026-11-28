# SPDX-License-Identifier: Apache-2.0
# olddog-box for the development host (x86_64) and for phones (aarch64).
CC = clang
FLAGS = -O2 -ffreestanding -fno-stack-protector -fno-builtin -nostdlib -static -fpie \
        -fuse-ld=lld -Wl,--image-base=0x3000000000 -Wall -Wextra -Wno-unused-parameter

all: build/olddog-box build/olddog-box-arm64

build/olddog-box: src/box.c
	@mkdir -p build
	$(CC) $(FLAGS) -o $@ $<

build/olddog-box-arm64: src/box.c
	@mkdir -p build
	$(CC) $(FLAGS) --target=aarch64-linux-gnu -o $@ $<

# Needs a rootfs made by tools/gsi-to-rootfs.sh from an x86_64 GSI.
test: build/olddog-box
	gcc -O2 -static -o $(ROOTFS)/data/local/tmp/fdtest tests/fdtest.c
	tests/smoke.sh $(ROOTFS)

clean:
	rm -rf build
.PHONY: all test clean
