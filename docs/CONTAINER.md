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

## What we learned from Twoyi

Twoyi (github.com/twoyi/twoyi, MPL-2.0, discontinued) runs Android 8.1–12
without root. Its app is open source and its ROM is prebuilt. From the source
and its prebuilt libraries:

* **Booting is a plain process launch.** The app runs the ROM's own `./init`
  as a child process, with its working directory set to the extracted rootfs
  in the app's data directory and `TYLOADER` set to `libloader.so`. It also
  makes a symlink `/data/data/io.twoyi/loader64 → libloader.so`.
* **`libloader.so` is a user-space ELF loader.** It's a 51 KB arm64 executable
  run by the host's own linker, with obfuscated strings. It imports only file
  I/O, `mmap`/`mprotect` and `dlopen`/`dlsym`: no `ptrace`, no `seccomp`, no
  `fork`/`exec`. So it maps and starts the ROM's binaries itself and does
  **not** intercept system calls. Path redirection and binder handling must
  therefore live inside Twoyi's modified ROM, which is the next thing to study.
* **Graphics reuse the Android Emulator's renderer.** `libOpenglRender.so` is
  the emulator's "emugl" host renderer (`renderControl` / GLES1/2/3
  decoders) talking over Unix sockets. The ROM side uses the emulator's
  matching guest GLES libraries. Both halves are open-source AOSP code
  (Apache 2.0), so OldDog can use them directly.
* **Input travels as evdev events over Unix sockets.** Touch and key events
  from the app go to sockets in the ROM's `/dev/input/`.
* `libadb.so` is a statically linked adb, for debugging the guest.

We only read Twoyi's code and binaries to learn how it works. OldDog's
implementation is our own; no Twoyi code is copied.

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
(`container/tests/smoke.sh`: 11/11). The same source builds for aarch64.

| Same static binary | host | container |
|---|---|---|
| 400 M iterations of pure computation | 0.51 s | 0.50 s (native) |
| 200,000 `stat()` calls (trapped) | 0.31 µs each | 2.40 µs each |
| process start (guest `exec`) | ~1.1 ms | ~4 ms |

Computation runs at native speed; only path syscalls pay the trap. On kernels
5.6 and later (most current phones), `openat2(RESOLVE_IN_ROOT)` can do the
in-root resolution in the kernel, which should remove most of that cost.

## Plan

1. **ROM downloads:** catalog, verified downloads, custom links. **Done (app).**
2. **Rootfs from a GSI:** extract `system.img` (ext4) and its APEXes. **Done
   as a dev tool** (`container/tools/gsi-to-rootfs.sh`); the app needs its own
   ext4 reader. Then add OldDog's overlay (init scripts, HALs, properties).
3. **Starting processes:** user-space loader plus seccomp path redirection.
   **Working** (olddog-box). Next: `openat2` fast path, `/proc/self/*`
   views, and running Android's `init`.
4. **Binder in user space:** the hardest part, and next to research in
   Twoyi's ROM.
5. **Graphics:** emugl renderer in the app, goldfish guest GLES and gralloc in
   the ROM.
6. **Input, audio, sensors:** socket-backed HALs.
7. **32-bit apps:** the translator as the guest's native bridge.
