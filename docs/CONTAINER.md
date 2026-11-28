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

## Plan

1. **ROM downloads:** catalog, verified downloads, custom links. **Done (app).**
2. **Rootfs from a GSI:** extract `system.img` (ext4) into the app's data
   directory and add OldDog's overlay (init scripts, HALs, properties).
3. **Starting processes:** a user-space loader for the guest's binaries, plus
   path redirection to the rootfs. Use seccomp `SECCOMP_RET_TRAP` where the
   guest can't be patched.
4. **Binder in user space:** the hardest part, and next to research in
   Twoyi's ROM.
5. **Graphics:** emugl renderer in the app, goldfish guest GLES and gralloc in
   the ROM.
6. **Input, audio, sensors:** socket-backed HALs.
7. **32-bit apps:** the translator as the guest's native bridge.
