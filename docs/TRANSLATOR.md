# The ARM32 translator

The goal is to run old 32-bit ARM (`armeabi-v7a`) game code on phones whose CPUs
can no longer execute 32-bit instructions, at playable speed.

Code: [`translator/`](../translator). License: Apache-2.0.

## Why this is tractable

ARM32 to ARM64 is the friendliest translation pair there is:

- **Same flags.** AArch64's NZCV flags behave like ARM32's for add, subtract and
  compare, and condition codes map one to one. The JIT can keep guest flags in
  host flags instead of computing them lazily, which is the main cost in x86
  translators.
- **More registers.** The 16 guest registers fit in host registers, with room
  left for the guest memory base, a dispatcher pointer and scratch.
- **Same memory model and endianness.** Both are little-endian and weakly
  ordered, so loads and stores translate directly. `LDREX`/`STREX` become
  `LDXR`/`STXR`, and `DMB` stays `DMB`.
- **NEON to AdvSIMD.** The 128-bit Q registers map directly onto AArch64 V registers.
- **32-bit address space.** All guest memory lives in one 4 GiB host reservation
  (`GuestMemory`), so a guest address becomes `[xBase, wAddr, uxtw]` with no bounds
  check.

## Layers

```
 game APK ──► Java/dex code   runs on the HOST's ART, unchanged
          └─► lib/armeabi-v7a/*.so
                     │  System.loadLibrary intercepted by OldDog
                     ▼
            ┌───────────────────────────────┐
            │ guest linker + 32-bit bionic  │  AOSP prebuilts, run as guest code
            ├───────────────────────────────┤
            │ trampolines (thunks)          │  JNIEnv, GLES/EGL, libandroid,
            │                               │  OpenSL ES/AAudio, libc → host
            ├───────────────────────────────┤
            │ CPU: interpreter ⇄ ARM64 JIT  │  ← this directory
            ├───────────────────────────────┤
            │ GuestMemory (4 GiB) + syscalls│
            └───────────────────────────────┘
```

This is the same split Android used for ARM-on-x86 (libhoudini, libndk_translation)
and RISC-V (Berberis): translate the app's native code plus a guest copy of the
system libraries it links against. Calls cross to the host only at well-defined
library boundaries, where 32-bit structures are converted to 64-bit ones.

## Milestones

| # | Milestone | Status |
|---|---|---|
| 1 | A32 integer interpreter, ELF loader, Linux syscalls, differential test harness | **done** |
| 2 | Thumb-2 decoder (16- and 32-bit encodings, IT blocks, CBZ, TBB/TBH, ARM⇄Thumb interworking) | **done** |
| 3 | VFPv4 + NEON: scalar float/double, fused multiply-add, conversions, all integer/float/permute/shift NEON groups, structure loads/stores | **done** |
| 4a | Real Android userspace as guest code: Android 7.0's own `linker`, `libc.so`, `toybox` and `mksh` running under `oldrun` (PT_INTERP loading, guest root, ~80 syscalls, fork/exec/wait, pipes, Linux-compatible signal frames, kuser helpers) | **done** |
| 4b | Our own guest programs linked against the real bionic (softfp `armeabi-v7a` ABI, no NDK needed), and `dlopen`/`dlsym` of a JNI-style shared library | **done** |
| 5 | JNI bridge: `GuestRuntime` (host→guest calls, guest→host thunks, guest loader, borrowed bionic threads) and `JniBridge` (all 233 `JNIEnv` slots and the `JavaVM` interface, with about 200 implemented; handle and ID tables, local frames, varargs/`va_list`/`jvalue` decoding, strings and arrays through a guest-visible heap, direct buffers). Tested against a fake host VM | **done** |
| 6 | Graphics/audio/input thunks: EGL, GLES 1/2/3, `ANativeActivity`, OpenSL ES | next |
| 7 | Threads: each guest thread is a host thread over shared guest memory; host futexes on guest memory; `LDREX`/`STREX` as host compare-and-swap; per-thread signals (`tgkill`), `CLONE_CHILD_CLEARTID`, `exit` vs `exit_group` | **done** |
| 8 | ARM64 code generation: ahead-of-time recompilation at install time and/or a JIT, with the interpreter as fallback; block chaining, code-cache invalidation | |
| 9 | Hook into the app: OldDog hosts the game's dex and routes its 32-bit libraries through the translator | |

Milestones 1–3 can be tested entirely with static test programs. Milestone 6 is
where the first real game can boot.

## Testing strategy

Every C file in `translator/tests/guest/` is compiled natively for the host,
and as a freestanding static ARM32 executable in both ARM and Thumb-2 mode at
`-O0`, `-O2` and `-Os` (six guest builds per program).
The test passes only if `oldrun` prints exactly what the native build printed
and exits with the same status. Different modes and optimisation levels make the compiler
emit different instruction mixes (IT blocks, `cbz` and `tbb`/`tbh` in Thumb;
`smmul` for division by constants, `ubfx`, `usat`, `ldrd` and so on) from the same source.

`float.c` puts every pair of special values (zeros, infinities, NaNs,
denormals, extremes) through each VFP operation. NaNs are folded to one value
before comparing, because NaN signs and payloads legitimately differ between
x86 and ARM. `neon.c` calls about 150 NEON intrinsics on random and edge-case
inputs, and the host build runs a plain-C reference for each one. Its first
part is ordinary C loops that the guest compiler auto-vectorises.

`tests/unit_tests.cpp` covers flag and edge-case semantics instruction by
instruction. That includes the ARM-specific floating-point rules the
differential tests can't see: the positive default NaN, signalling-NaN
priority, flush-to-zero, and the exact `vrecpe`/`vrsqrte` values hardware
returns. The encodings come from `llvm-mc -show-encoding`.

When adding an instruction: add a unit test, then make sure some guest program
exercises it at one of the optimisation levels.

## Android userspace

Rather than writing our own dynamic linker and libc, the translator runs
Android's: `tools/fetch-android-sysroot.sh` extracts the 32-bit `linker`,
`libc.so` and friends, plus `toybox` and `sh`, from Google's official
Android 7.0 ARMv7 emulator image into a guest root. Nothing extracted is
committed. Bionic then needs only an emulated Linux kernel, which is what
`syscalls.cpp` and `signals.cpp` provide. Guest `fork` is a host `fork` (the
4 GiB guest address space is copied on write), and guest `execve` re-executes
`oldrun` on the new program.

```sh
tools/fetch-android-sysroot.sh build/sysroot
./build/oldrun --root build/sysroot build/sysroot/system/bin/sh -c 'ls /system/lib | sort -r | head -3'
```

The `android_*` tests run automatically whenever `build/sysroot` exists.

## Host ⇄ guest calls

`GuestRuntime` (`src/runtime.h`) is how host code talks to a guest Android
process. It starts the real linker with `guest/loader.c`, which reports
`dlopen`/`dlsym` and then creates guest threads (real bionic pthreads with
proper TLS) on request. A host thread calling into the guest borrows one of
these and runs the interpreter on it. Guest code calls host services through
`svc #0xd0xxxx` stubs ("thunks"), which the interpreter routes to C++
callbacks.

`JniBridge` (`src/jni_bridge.h`) builds a guest-side `JavaVM` and per-thread
`JNIEnv`s whose 233 function slots are thunks into a `HostJni` interface. The
app will implement that with ART's real `JNIEnv`. `tests/jni` drives a game-style
JNI library against a fake VM written in C++.

## Running it

```sh
cd translator
cmake -S . -B build -G Ninja
ninja -C build
(cd build && ctest --output-on-failure)

./build/oldrun --stats build/tests/guest_control_O2.elf
./build/oldrun --strace some-static-arm-binary   # log syscalls
```

You need clang and lld for the guest test programs. Any clang works, since every
build can target ARM.

## Known gaps

- **Floating-point exception flags** (FPSCR IOC/DZC/OFC/UFC/IXC) are not
  accumulated. FPSCR.QC (NEON saturation), rounding modes, flush-to-zero and
  default-NaN all work.
- **VFP short-vector mode** (FPSCR.LEN/STRIDE, deprecated) is refused. Linux never enables it.
- **Half-precision conversions** always round to nearest.
- **Threads run truly in parallel**, so guest data races are real races, as
  on hardware. Process-directed signals go to whichever thread notices first,
  and a thread blocked in a host syscall may not be woken by one. Thread-directed
  signals (`pthread_kill`) are exact.
- **No networking.** Sockets return `EACCES`, so `liblog` falls back to stderr.
- **Parallel add/subtract** (`UADD8`, `QADD16`, …) and `SMLALD`/`SMLSLD` are not
  implemented yet. These show up in hand-written pixel and audio code.
- **No write protection on guest code pages.** The JIT will need write protection
  to detect self-modifying code. Old games with their own JITs (emulators,
  Lua JIT) depend on `cacheflush` working.
