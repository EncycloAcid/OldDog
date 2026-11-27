# OldDog 🐕

**New tricks for old apps.** OldDog is a free, open-source app for running old Android
apps and games on new Android phones. It has a Material 3 Expressive interface, no paywall
and no ads.

> Status: **early.** Today OldDog can *diagnose* why an old APK won't run on your phone.
> The engine that actually runs those apps is the next milestone. See
> [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md).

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
- **Device profile:** shows your phone's API level and CPU ABIs, and whether it still has
  32-bit support.
- Material 3 Expressive UI (dynamic color, expressive motion, flexible app bar, loading indicator).

## Building

Requirements: JDK 17+ and the Android SDK (API 37).

```sh
./gradlew testDebugUnitTest   # JVM unit tests for the compatibility rules
./gradlew assembleDebug       # app/build/outputs/apk/debug/app-debug.apk
```

## Project layout

```
app/src/main/java/dev/olddog/app/
  compat/   APK inspection and pure compatibility rules (unit-tested)
  engine/   Guest engine contract and roadmap (not implemented yet)
  ui/       Compose UI, Material 3 Expressive theme
docs/       Architecture and roadmap
```

## Contributing

This needs many hands, especially people with experience in the Android framework/AOSP,
binary translation, QEMU or graphics (GLES/Vulkan passthrough). Read
[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) and open an issue to discuss before large PRs.

## License

To be decided before the first release. Apache-2.0 is the leading candidate because it
matches AOSP. See the open questions in the architecture doc.
