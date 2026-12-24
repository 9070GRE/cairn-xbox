# Cairn Xbox

Cairn is an experimental original Xbox emulator project built for low-end Android devices. The app is designed around a game library and APK installation.

> **Status:** early scaffold. The Android app has a game file picker and recent-file list, and the native core has checked guest RAM. It does not boot Xbox software or run games yet.

## Build and install the APK

Open the project in Android Studio with JDK 17, Android SDK platform 37, Android NDK 28.2.13676358, and CMake 3.22.1. The project pins Android Gradle Plugin 9.5.0 and Gradle 9.6.0.

In Android Studio, choose **Build > Build Bundle(s) / APK(s) > Build APK(s)**. The development APK is written to:

```text
app/build/outputs/apk/debug/app-debug.apk
```

Install it from a computer with Android Debug Bridge:

```sh
adb install -r app/build/outputs/apk/debug/app-debug.apk
```

Or copy the APK to the Android device and open it from the file manager. Release builds need a signing key kept outside this repository.

## Game library

The library screen lets you choose `.iso`, `.xiso`, and `.xbe` files and remembers recent selections. At this stage, selecting a file adds it to the library; game loading is not implemented yet. Full-system boot requirements, including whether console firmware must be supplied, still need to be resolved. This project contains no game or firmware files. For reference, [xemu documents its system-file requirements](https://xemu.app/docs/required-files/).

## Native core

`cairn_core` is portable C++20. It currently provides a bounds-checked 64 MiB guest RAM region. A desktop build needs CMake 3.21 or newer and a C++20 compiler:

```sh
cmake -S . -B build
cmake --build build
./build/cairn --help
```

The original Xbox has 64 MiB of unified memory.

## Project shape

- `cairn_core`: portable emulation code, independent of Android UI code.
- `cairn_android`: Android NDK/JNI library packaged into the APK for ARM64 and ARMv7.
- `app`: Android library screen, file picker, recent-file list, and APK packaging.
- The first CPU engine is planned as an interpreter. Translated blocks can follow after correctness and profiling data exist.

See [the architecture notes](docs/architecture.md) and [roadmap](docs/roadmap.md).

## Legal notes

Cairn contains no Xbox firmware, game images, assets, or proprietary SDK files. Use software you are entitled to use. This independent project is not affiliated with Microsoft; Xbox is a Microsoft trademark.

## Contributing

Include the host device and a reproducible workload when proposing performance work. Keep guest-visible behavior deterministic and do not check copyrighted game or firmware data into the repository.
