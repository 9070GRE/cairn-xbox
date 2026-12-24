# CAIRNX

CAIRNX (the native core and CLI keep the name `cairn`) is an experimental original Xbox emulator project built exclusively for low-end Android devices — budget phones with limited RAM, modest CPUs, and no dedicated emulation hardware. The app is designed around a lightweight game library and APK installation.

> **Status:** phase 2 implemented. The Android app has a game library with metadata cards, a SAF file picker, a JNI bridge, and a **▶ Run (Phase 2 HLE)** button with a log console. The native core can inspect `.xbe` executables and `.xiso`/XDVDFS disc images, load an XBE into the 64 MiB guest RAM, run it with a 32-bit x86 interpreter, and service Xbox kernel thunk calls through a minimal BIOS-less HLE kernel. Display, controller input, and audio are not implemented yet; no full game compatibility is claimed.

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

The library screen lets you choose `.iso`, `.xiso`, and `.xbe` files and remembers them with persistent URI permissions. Each selected file is inspected through a file descriptor: `.xbe` files report Title ID, title name, entry point, kernel thunk address, and sections; `.xiso`/XDVDFS images report the partition offset, root directory listing, and the embedded `default.xbe` metadata. Opening a card's detail dialog shows a **▶ Run (Phase 2 HLE)** button: the native core maps `default.xbe` (or the selected `.xbe`) into 64 MiB guest RAM, patches the kernel thunk table with HLE trampolines, executes the entry point with the x86 interpreter, and shows the exit reason, step count, EIP/EAX, `DbgPrint`/`[HLE]` logs, and error message in a console dialog. Graphics, controller input, audio, and full disc/filesystem devices are phase 3 work, so real retail games are not expected to boot yet. This project contains no game or firmware files. For reference, [xemu documents its system-file requirements](https://xemu.app/docs/required-files/).

## Native core

`cairn_core` is portable C++20. It provides a bounds-checked 64 MiB guest RAM region, a 64-bit-offset `ByteReader` abstraction (memory, file, POSIX `pread` descriptor, and bounded slices), `.xbe` and `.xiso` (XDVDFS) parsers, an XBE section loader with kernel-thunk trampoline patching, a 32-bit x86 interpreter (ModR/M + SIB, ALU/flags, branches, stack, string ops, IMUL/MOVZX/MOVSX), a minimal Xbox kernel HLE (DbgPrint formatting, HalReturnToFirmware, contiguous/pool/virtual memory allocation, events, system time, RtlInitAnsiString), and a dependency-free JSON serializer for the JNI bridge. A desktop build needs CMake 3.21 or newer and a C++20 compiler:

```sh
cmake -S . -B build
cmake --build build
./build/cairn --help
./build/cairn --inspect path/to/default.xbe
./build/cairn --inspect path/to/game.iso
./build/cairn --run path/to/default.xbe
./build/cairn --run path/to/game.iso --max-steps 500000
```

The build also produces `cairn_tests`, a self-contained test binary over synthetic XBE/XISO fixtures; it is registered with CTest and runs when built. Its phase-2 cases boot a hand-assembled 32-bit x86 "Hello from CAIRNX!" XBE (both standalone and inside an XISO) and verify DbgPrint formatting, contiguous allocation, a loop sum, HalReturnToFirmware, and safe stops for unimplemented opcodes/ordinals, step limits, out-of-bounds memory, and stack overflow. The original Xbox has 64 MiB of unified memory.

## Project shape

- `cairn_core`: portable emulation code (parsers, XBE loader, x86 interpreter, HLE kernel, runtime), independent of Android UI code.
- `cairn_android`: Android NDK/JNI library packaged into the APK for ARM64 and ARMv7 (`nativeInspectFd`, `nativeRunFd`).
- `app`: Android library screen, file picker, recent-file list, run button/log console, and APK packaging.
- The first CPU engine is an interpreter; translated blocks can follow after correctness and profiling data exist.

See [the architecture notes](docs/architecture.md) and [roadmap](docs/roadmap.md).

## Legal notes

Cairn contains no Xbox firmware, game images, assets, or proprietary SDK files. Use software you are entitled to use. This independent project is not affiliated with Microsoft; Xbox is a Microsoft trademark.

## Contributing

Include the host device and a reproducible workload when proposing performance work. Keep guest-visible behavior deterministic and do not check copyrighted game or firmware data into the repository.
