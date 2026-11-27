# OldDog architecture

## Goal

Run unmodified legacy Android apps (roughly Android 4.x to 7.x era) on current, unrooted,
often 64-bit-only Android phones, at playable speed for games.

## Engine options

| Approach | How | Speed | Root? | Fixes 32-bit-only? | Effort |
|---|---|---|---|---|---|
| **A. Container guest** | Boot a trimmed older Android userspace (e.g. 7.1) inside the host app's process sandbox. Binder, surfaces and input are bridged to the host. Prior art: Twoyi, VMOS (closed), VirtualApp. | Near native | No | Only if the CPU still runs AArch32 | High |
| **B. A + ARM32 translator** | Same guest, plus user-mode ARMv7→ARM64 binary translation for guest processes. Prior art: QEMU user mode, Box64 (x86), FEX (x86). | ~2–5× slower than native for native code. Dalvik/ART bytecode is unaffected | No | **Yes** | Very high |
| **C. Full-system VM** | QEMU TCG runs a complete old Android image. Prior art: Limbo, Vectras VM. | Slow (no KVM on most phones) | No | Yes | Medium (mostly integration) |
| **D. Compat shim / repackager** | Rewrite the APK: bump `targetSdk`, patch removed APIs, re-sign. | Native | No | No | Low to medium |

### Decision: translation first

We start with **B, user-mode ARM32→ARM64 translation**, because the main target is
old games and most of them are 32-bit only. Design and milestones are in
[TRANSLATOR.md](TRANSLATOR.md).

1. **Translator (in progress):** interpreter, then Thumb-2, VFP/NEON, guest linker,
   JNI/GLES bridges, then the ARM64 JIT.
2. **Shim (D):** cheap `targetSdk` bump and re-sign for apps blocked only by the
   install floor. It can ship whenever someone picks it up.
3. **Container (A):** for apps that need old *framework* behaviour, not just an old CPU.
4. **Full VM (C):** last-resort fallback.

The `compat` package classifies each APK, so the app knows which path it needs.

## Module plan

```
:app            UI, library, APK import, routing (exists)
:compat         rules + APK parsing (in :app for now; split out when it grows)
:engine-api     GuestEngine contract (in :app for now)
:engine-shim    Phase 1 repackager
:engine-qemu    Phase 2, NDK build of QEMU plus display/input/audio bridge
:translator     ARM32 → ARM64 translator, C++17 (exists, standalone CMake for now)
:engine-box     container runtime
```

## Open questions

- **License:** decided: Apache-2.0. Copying or linking GPL code (QEMU, Box86, FEX) into the app is not allowed. Reading their docs for ideas is fine.
- **Guest images:** we can't ship Google apps. Build AOSP images ourselves and publish the build scripts.
- **Graphics:** GLES passthrough (virglrenderer/gfxstream-style) vs software rendering for v1.
- **Distribution:** F-Droid compatibility (no prebuilt blobs) vs GitHub releases.
