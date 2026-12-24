# Cairn Xbox

Cairn is an experimental, from-scratch emulator project for the original Xbox, with Android devices as its first host target. The goal is to build a small, measurable core and make performance work on budget hardware part of the design from the start.

> **Status:** early scaffold. It currently provides a checked guest RAM layer and a native Android library entry point. It does not boot Xbox software or run games yet.

## Build the native core

Requirements: CMake 3.21 or newer and a C++20 compiler. On Android, install the Android NDK and configure CMake with its toolchain file:

```sh
cmake -S . -B build-android \
  -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK_HOME/build/cmake/android.toolchain.cmake" \
  -DANDROID_ABI=arm64-v8a \
  -DANDROID_PLATFORM=android-26 \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build-android --config Release
```

The Android build currently produces `libcairn_android.so`. The app shell and rendering/input backends will be added after the core interfaces settle. A desktop build produces a small CLI used to inspect the project state:

```sh
cmake -S . -B build
cmake --build build
./build/cairn --help
```

## Project shape

- `cairn_core`: portable emulation code, with no Android UI dependency.
- `cairn_android`: Android NDK/JNI boundary, enabled when CMake is cross-compiling for Android.
- Guest memory defaults to 64 MiB, matching the original console's main memory capacity.
- The initial CPU implementation will be an interpreter. Optimized translated blocks can follow after correctness and profiling data exist.

See [the architecture notes](docs/architecture.md) and [roadmap](docs/roadmap.md).

## Legal and compatibility notes

Cairn contains no Xbox firmware, game images, game assets, or proprietary SDK files. Do not add those files to this repository. Users must supply any software they are entitled to use themselves; this project does not provide or help source commercial game data.

This is an independent compatibility project and is not affiliated with Microsoft. Xbox is a trademark of Microsoft.

## Contributing

Small, reviewable changes are welcome. Please include the device/host details and a reproducible workload when proposing performance work. Keep guest-visible behavior deterministic and avoid checking copyrighted game or firmware data into the repository.
