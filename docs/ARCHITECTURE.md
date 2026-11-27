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

### Recommendation: phased

1. **Phase 0 (done):** diagnosis. The `compat` package classifies an APK so we know which
   path each app needs. It doubles as the router later.
2. **Phase 1: D, quick wins.** Many "blocked by install floor" apps are pure Java and only need
   a `targetSdk` bump and re-sign (plus permission prompts). Cheap, ships value early. Caveats:
   re-signing breaks signature-checking apps, and updates from the original publisher stop.
3. **Phase 2: C, the universal fallback.** Integrate QEMU (built for Android via the NDK) to boot
   an Android-x86 or ARM 7.1 image. Slow, but it runs *everything*, and the work on display,
   input and audio bridging carries over to later phases.
4. **Phase 3: A, the fast path.** A rootless container guest for 32-bit-capable phones and
   64-bit apps.
5. **Phase 4: B.** Add ARM32 translation to the container so 32-bit games run on 64-bit-only
   phones. This is the hardest and most valuable piece.

## Module plan

```
:app            UI, library, APK import, routing (exists)
:compat         rules + APK parsing (in :app for now; split out when it grows)
:engine-api     GuestEngine contract (in :app for now)
:engine-shim    Phase 1 repackager
:engine-qemu    Phase 2, NDK build of QEMU plus display/input/audio bridge
:engine-box     Phases 3–4, container runtime and translator (C/C++/Rust)
```

## Open questions

- **License:** Apache-2.0 (matches AOSP) vs GPL (QEMU is GPLv2, and linking may force GPL for the engine module).
- **Guest images:** we can't ship Google apps. Build AOSP images ourselves and publish the build scripts.
- **Graphics:** GLES passthrough (virglrenderer/gfxstream-style) vs software rendering for v1.
- **Distribution:** F-Droid compatibility (no prebuilt blobs) vs GitHub releases.
