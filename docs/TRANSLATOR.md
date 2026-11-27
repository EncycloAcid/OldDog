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
| 3 | VFPv3 + NEON (nearly every game uses floating point) | next |
| 4 | Guest dynamic linker: load `.so` files, relocations, run AOSP's 32-bit bionic as guest code | |
| 5 | JNI bridge: host ART calls `JNI_OnLoad` and native methods in guest code; guest calls `JNIEnv` functions on the host | |
| 6 | Graphics/audio/input thunks: EGL, GLES 1/2/3, `ANativeActivity`, OpenSL ES | |
| 7 | Threads (`clone`), signals, futexes for real | |
| 8 | ARM64 JIT: basic-block translation, block chaining, code-cache invalidation | |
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

`tests/unit_tests.cpp` covers flag and edge-case semantics instruction by
instruction. The encodings come from `llvm-mc -show-encoding`.

When adding an instruction: add a unit test, then make sure some guest program
exercises it at one of the optimisation levels.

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

- **No VFP or NEON yet.** The interpreter stops with a clear "undefined:
  … (planned)" message naming the instruction class, PC and encoding.
- **Single-threaded only.** `futex` waits return `EAGAIN`, and signals are accepted
  but never delivered.
- **Static executables only** (milestone 4).
- **Parallel add/subtract** (`UADD8`, `QADD16`, …) and `SMLALD`/`SMLSLD` are not
  implemented yet. These show up in hand-written pixel and audio code.
- **No write protection on guest code pages.** The JIT will need write protection
  to detect self-modifying code. Old games with their own JITs (emulators,
  Lua JIT) depend on `cacheflush` working.
