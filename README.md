# OldDog 🐕

**New tricks for old apps.** OldDog is a free, open-source app for running old Android
apps and games on new Android phones. It has a Material 3 Expressive interface, no paywall
and no ads.

> Status: **early.** The app can *diagnose* why an old APK won't run on your phone.
> The engine, starting with a 32-bit ARM → 64-bit translator for old games, is being built
> in [`translator/`](translator). See [docs/TRANSLATOR.md](docs/TRANSLATOR.md).

## Why old apps break

Most "this app doesn't work anymore" cases come down to a few causes:

| Cause | What happened | Who's hit |
|---|---|---|
| **32-bit only native code** | Recent flagship chips and Android builds dropped 32-bit (ARMv7) support. Apps whose `lib/` holds only `armeabi-v7a` won't install. | Most pre-2019 games (Unity, Cocos2d-x, Unreal, emulators) |
| **Install floor on `targetSdk`** | Android 14 blocks installing apps that target below API 23. Android 15 and later raise that to 24. | Abandoned apps never updated after ~2016 |
| **Behavior changes** | Runtime permissions, scoped storage, background limits, removed APIs. | Apps that install but crash or misbehave |
| **Dead services** | License servers, logins and Play Services versions that are gone. | Harder. Partly fixable with stubs |

OldDog's answer: run the app inside a **guest**, an older Android userspace hosted by the
OldDog app, so the app sees the world it was built for.

## What works today

- **Compatibility check:** pick any `.apk` and OldDog reads its manifest and native libraries,
  then tells you whether it runs as-is, needs the engine, or can't run. It explains why in
  plain language.
- **ROM downloader:** a catalog of Google's official arm64 AOSP generic system images
  (Android 10–17), verified against their published SHA-256, plus any ROM you add by link.
  Booting them is the container engine's job, which is in development: see
  [docs/CONTAINER.md](docs/CONTAINER.md).
- **Device profile:** shows your phone's API level and CPU ABIs, and whether it still has
  32-bit support.
- **Translator, milestone 1:** `translator/` runs static 32-bit ARM Linux programs on a 64-bit
  host. It interprets the ARMv7 integer, VFPv4 floating-point and NEON instruction sets in both ARM and Thumb-2 modes. Differential tests check it against
  native builds of the same C code. It runs Android 7.0's own 32-bit dynamic linker, C library,
  `toybox` and shell (pipes, scripts, signals) from Google's official system image.
- Material 3 Expressive UI (dynamic color, expressive motion, flexible app bar, loading indicator).

## Building

App: JDK 17+ and the Android SDK (API 37.1).

```sh
./gradlew testDebugUnitTest   # JVM unit tests for the compatibility rules
./gradlew assembleDebug       # app/build/outputs/apk/debug/app-debug.apk
```

Translator: CMake, Ninja, clang and lld.

```sh
cd translator && cmake -S . -B build -G Ninja && ninja -C build && (cd build && ctest)
```

## Project layout

```
app/src/main/java/dev/olddog/app/
  compat/   APK inspection and pure compatibility rules (unit-tested)
  engine/   Guest engine contract and roadmap
  ui/       Compose UI, Material 3 Expressive theme
translator/ ARM32 → ARM64 translator (C++17): interpreter, ELF loader, syscalls, tests
docs/       Architecture, translator design, roadmap
```

## Contributing

This needs many hands, especially people with experience in the Android framework/AOSP,
binary translation, QEMU or graphics (GLES/Vulkan passthrough). Read
[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and open an issue to discuss before large PRs.

## License

[Apache-2.0](LICENSE). Please don't copy code from GPL projects (QEMU, Box86, FEX) into
this repository.
