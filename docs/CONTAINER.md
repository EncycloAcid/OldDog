# The ROM container

Goal: boot a whole older Android system (a "ROM") inside the OldDog app on an
unrooted phone, at close to native speed, without touching the phone's own
system. Users can download and try different ROMs instead of flashing them.

## Why a container

* **No virtual machine.** Android's Virtualization Framework requires
  `MANAGE_VIRTUAL_MACHINE`, a privileged permission third-party apps can't
  hold. Full-system CPU emulation without it is far too slow.
* **A 64-bit ROM runs natively.** Its processes are ordinary Linux processes
  of the OldDog app on the phone's own kernel and CPU. Java/dex code runs on
  the guest's own ART, so old apps get an old, lenient framework (no
  `targetSdk` install floor, old permission model).
* **32-bit code goes through OldDog's translator.** On 64-bit-only phones, a
  ROM's 32-bit pieces (`/system/lib`, apps with only `armeabi-v7a` libraries)
  run under `translator/`. Because we control the guest ROM, it can be
  registered as the ROM's own native bridge (`ro.dalvik.vm.native.bridge`),
  the hook Android provides for exactly this.

## What a ROM has to be

Only the *system* half of a ROM can run in a container. The kernel is the
phone's, and drivers ("vendor") are replaced by OldDog's own HALs for display,
input and audio. That is what **generic system images (GSIs)** are: Treble
system images built to run on any hardware.

* Google publishes official AOSP GSIs for arm64 from Android 10 up
  (developer.android.com/topic/generic-system-image/releases). The app ships a
  catalog of them with SHA-256 checksums (`app/src/main/assets/rom_catalog.json`).
* Checked by download: the Android 10 image matches its published size and
  SHA-256. Its `system.img` is a raw ext4 "system-as-root" image (`/init`,
  `/system/...`), and it still includes 32-bit support
  (`ro.product.cpu.abilist32=armeabi-v7a,armeabi`, `/system/lib`).
* Custom ROMs (LineageOS and others) often release GSI builds too; users can
  add any by link. ROMs built for one specific phone won't run.

## Prior art

Closed and discontinued projects (VMOS, Twoyi) show that rootless Android
containers are possible. OldDog's container is its own design, built from
public kernel and AOSP interfaces.

## olddog-box: the first piece, working

`container/src/box.c` runs a native Android system's programs from a rootfs
directory, unprivileged:

* **Seccomp path redirection.** A seccomp filter traps every path-taking syscall
  (open, stat, exec, readlink, connect to Unix sockets, ...) to `SIGSYS`. The
  handler resolves the path inside the root, following symlinks itself, so
  `/system/bin/linker64 → /apex/...` stays inside, and then makes the call.
  `/proc`, `/sys` and most of `/dev` stay the host's. The box's own calls carry a
  magic value in the unused sixth argument register, which the filter allows.
* **User-space exec.** It loads the guest program and Android's own `linker64`
  and builds the initial stack (forwarding the host's vDSO and HWCAPs). Guest
  `execve` re-runs the box, whose filter is inherited. It has no libc, because
  the guest's bionic owns the TLS register.
* **Its own SIGSYS stays installed.** Android installs crash handlers for
  `SIGSYS`; the box remembers the guest's handler instead, and keeps `SIGSYS`
  unblockable.

Tested on the development machine with Google's **x86_64** Android 10 GSI
(`container/tests/smoke.sh`: 12/12). The same source builds for aarch64.

| Same static binary | host | container |
|---|---|---|
| 400 M iterations of pure computation | 0.51 s | 0.50 s (native) |
| 200,000 `stat()` calls (trapped) | 0.31 µs each | 1.80 µs each |
| process start (guest `exec`) | ~1.1 ms | ~4 ms |

Computation runs at native speed; only path syscalls pay the trap. On Linux
5.6 and later, path resolution inside the root is done by the kernel itself
(`openat2` with `RESOLVE_IN_ROOT`): one call, no races, with the box's own
resolver as the fallback on older kernels. Most of the remaining cost is
delivering the `SIGSYS` itself.

Reliability: the container keeps its root directory open at fd 900, and the
filter traps `close`/`dup2`/`dup3`/`close_range` only when they target that fd,
so a guest that closes all its descriptors can't break path resolution.

## Plan

1. **ROM downloads:** catalog, verified downloads, custom links. **Done (app).**
2. **Rootfs from a GSI:** extract `system.img` (raw or Android sparse ext4) and
   its APEXes. **Done** both as a dev tool (`container/tools/gsi-to-rootfs.sh`)
   and inside the Android app (`SparseImage.kt`, `Ext4Extractor.kt`,
   `RomUnpacker.kt`).
3. **Starting processes & Android `init`:** user-space loader + seccomp path
   redirection (`olddog-box`), privileged syscall emulation (`setuid`/`setgid`/
   `setgroups`/`chown`/`mknod`/`setxattr`/SELinux hiding), and container boot
   supervisor + AOSP bionic-compatible System Property Service (`olddog-init`,
   `/dev/__properties__` trie + `/dev/socket/property_service`). **Implemented
   & tested (`make -C container test-unit`).**
4. **Binder in user space:** `olddog-binderd` + transparent `openat`/`mmap`/
   `ioctl` interception in `olddog-box` for `/dev/binder`, `/dev/hwbinder`, and
   `/dev/vndbinder` (context manager, handle/node translation, `BINDER_TYPE_FD`
   over `SCM_RIGHTS`, `BC_FREE_BUFFER`, death notifications). **Implemented &
   tested (`make -C container test-unit`).**
5. **Graphics & input:** shared-memory double-buffered RGBA8888 framebuffer
   (`olddog-display` ↔ `DisplayBridge.kt` `SurfaceView`), Unix-socket
   multi-touch/key bridge (`InputBridge.kt` ↔ `/dev/input/event0`), and
   freestanding AOSP `gralloc.olddog.so` + `hwcomposer.olddog.so` HALs
   (`container/hal/`). **Implemented & tested (`make -C container test-unit`).**
6. **Running on the phone:** ARM64 static binaries + AOSP HALs packaged in
   `app/src/main/jniLibs/arm64-v8a/lib*.so`, in-app ROM unpacker, **"Boot"**
   button in the ROMs tab, full-screen `RomBootActivity` with live boot
   console and virtual navigation bar, and on-device APK manifest patcher +
   APK Signature Scheme v2 signer (`AxmlPatcher.kt`, `ApkSigner.kt`,
   `ApkRepackager.kt`). **Implemented.**
7. **32-bit apps:** `libnb_olddog.so` (`translator/src/native_bridge.cpp`)
   exposes AOSP `NativeBridgeCallbacks` v3 (`NativeBridgeItf`) backed by
   `GuestRuntime`, wired via `ro.dalvik.vm.native.bridge=libnb_olddog.so` in
   `olddog-init.c`. **Implemented & tested.**


