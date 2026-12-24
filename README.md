# CAIRNX

[![Tested on Galaxy A15](https://img.shields.io/badge/tested%20on-Galaxy%20A15%20(SM--A155N)-3DDC84?logo=android&logoColor=white)](#tested-device)
[![Low-End Android](https://img.shields.io/badge/target-low--end%20Android-brightgreen)](#what-works-now)
[![Original Xbox](https://img.shields.io/badge/platform-original%20Xbox-107C10?logo=xbox&logoColor=white)](#what-works-now)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![Languages: EN / KO / ZH / JA](https://img.shields.io/badge/languages-EN%20%7C%20KO%20%7C%20ZH%20%7C%20JA-orange)](#supported-languages)
[![Status: Phase 3 · v0.1.0-dev](https://img.shields.io/badge/status-phase%203%20%C2%B7%20v0.1.0--dev-yellow)](#what-works-now)

CAIRNX (the native core and CLI keep the name `cairn`) is an experimental original Xbox emulator project built exclusively for low-end Android devices — budget phones with limited RAM, modest CPUs, and no dedicated emulation hardware. The app is designed around a lightweight game library and APK installation.

> **Status:** phase 3 implemented (`v0.1.0-dev` pre-release). The Android app has a game library with metadata cards, a SAF file picker, a JNI bridge, and a **▶ Run** button that opens the phase-3 player: a 640×480 `SurfaceView` frame output with a live status/controller diagnostic frame, a three-layer controller stack (virtual touch pad + physical USB/Bluetooth pads + shared native input backend), a translucent CAIRNX quick-menu button with virtual-controller ON/OFF and auto-hide toggles, and a run log viewer. The native core can inspect `.xbe` executables and `.xiso`/XDVDFS disc images, load an XBE into the 64 MiB guest RAM, run it with a 32-bit x86 interpreter, and service Xbox kernel thunk calls through a minimal BIOS-less HLE kernel. Commercial 3D graphics (NV2A) and audio output are not implemented yet; no full game compatibility is claimed.

## Downloads & Install (APK)

Prebuilt debug APKs are published on the [Releases page](https://github.com/9070GRE/cairn-xbox/releases).

**Current pre-release:** [`v0.1.0-dev` — CAIRNX-v0.1.0-dev-debug.apk](https://github.com/9070GRE/cairn-xbox/releases/tag/v0.1.0-dev)

1. On your Android phone, open the release page and download **`CAIRNX-v0.1.0-dev-debug.apk`**.
2. Tap the downloaded file (from the notification shade or your file manager) to start the install.
3. If Android blocks the install, allow **Install unknown apps** for the browser or file manager you are using, then go back and tap the APK again.
4. When updating from an older CAIRNX APK, try installing over it first. Development builds are signed with a throwaway debug key that can differ between CI builds, so if Android reports **"App not installed"**, uninstall the old CAIRNX and install the new APK again.

> [!NOTE]
> Release builds are debug-signed development APKs, not Play Store builds. No Xbox firmware, BIOS, or game files are included — you supply your own `.xbe` / `.xiso` files from the in-app file picker.

## Tested Device

| Item | Details |
|---|---|
| Device | Samsung Galaxy A15 (SM-A155N) |
| SoC | MediaTek Helio G99 (2× Cortex-A76 + 6× Cortex-A55) |
| RAM | 6 GB |
| Storage | 128 GB |
| Android | Android 17 · One UI 9 |
| Verification | Phase 0/1 APK installed and launched on device — app start, dark game-card library UI, SAF file picker, and Korean UI confirmed. Phase 2/3 APKs (`v0.1.0-dev`) are verified by CI builds, static APK checks, and 672 synthetic core test checks; real retail game boot is not supported yet. |

## Supported Languages

English · 한국어 (Korean) · 简体中文 (Simplified Chinese) · 日本語 (Japanese) — the UI follows the device language automatically.

## What Works Now

**Implemented (phases 0–3 foundation):**

- **Android app (`CAIRNX`)** — dark game-card library, Storage Access Framework picker with persistent URI permissions, metadata inspection per file, recent-file list, and a **▶ Run** button that opens the phase-3 player screen.
- **File inspection (`cairn --inspect`)** — `.xbe` files report Title ID, title name, entry point, kernel thunk address, and sections; `.xiso`/XDVDFS images report the partition offset, root directory listing, and the embedded `default.xbe` metadata.
- **XBE loader and 32-bit x86 interpreter** — maps headers and sections into 64 MiB guest RAM, patches the kernel thunk table to HLE trampolines, sets up a 1 MiB stack, and executes 32-bit x86 code with ModR/M + SIB decoding, ALU/flags, branches, stack, shifts, string ops, and safe stops for unimplemented opcodes, memory faults, and step limits.
- **Minimal BIOS-less Xbox kernel HLE** — `DbgPrint` formatting, `HalReturnToFirmware`, contiguous/pool/virtual memory allocation, events, system time/tick count, and `RtlInitAnsiString`.
- **Synthetic boot tests** — a hand-assembled "Hello from CAIRNX!" XBE (standalone and inside an XISO) boots to `halted` with the expected `DbgPrint` output and EAX result.
- **Phase 3 display and input foundation** — `Framebuffer` 640×480 32-bit status renderer and `runFromReader` progress snapshots (`cairn_core`); `SurfaceView` 30 fps player with a live status/controller diagnostic frame (`PlayerActivity`); three-layer controller stack — virtual touch pad with multi-touch pointer tracking (`VirtualControllerView`), physical USB/Bluetooth pad key/axis mapping with a 0.15 deadzone, and a shared mutex-protected `InputState` backend via JNI; translucent CAIRNX logo quick-menu button (Resume, virtual controller ON/OFF, auto-hide on physical pad, view run log, exit to library) with `SharedPreferences` persistence; top-left FPS/steps/EIP/EAX/input HUD; 4-language UI strings.
- **CLI (`cairn`)** — `--help`, `--version`, `--inspect <path>`, and `--run <path> [--max-steps N]`.

**Not implemented yet (no retail game boot):** commercial Xbox 3D graphics pipeline (NV2A/D3D shaders), audio output, full disc/filesystem devices, a translated CPU block path, and a real emulated framebuffer written by guest games (the 640×480 output currently shows a live diagnostic status/controller frame). Real retail Xbox games are not expected to boot in `v0.1.0-dev`.

## Roadmap

- [x] **Phase 0 — project foundation:** portable CMake project, Android NDK target, checked guest RAM, APK packaging, CI pipeline
- [x] **Phase 1 — machine core:** XBE/XISO parsers, SAF file picker, game library UI
- [x] **Phase 2 — execution core:** XBE loader, x86 interpreter, minimal HLE kernel, app run button and log console
- [x] **Phase 3 — display and input foundation:** 640×480 framebuffer rendering loop and SurfaceView output, three-layer controller input (virtual touch Xbox controller with ON/OFF toggle in the menu, physical USB/Bluetooth pads, shared input backend), translucent CAIRNX-logo quick menu, live status HUD
- [ ] **Phase 3b — graphics and audio:** guest-driven NV2A/D3D framebuffer output, audio output
- [ ] **Phase 4 — low-end optimization:** translated x86 blocks, shader cache, and device profiling on low-end hardware

See the [detailed roadmap](docs/roadmap.md) and [architecture notes](docs/architecture.md).

## Build and install the APK (from source)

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

The library screen lets you choose `.iso`, `.xiso`, and `.xbe` files and remembers them with persistent URI permissions. Each selected file is inspected through a file descriptor: `.xbe` files report Title ID, title name, entry point, kernel thunk address, and sections; `.xiso`/XDVDFS images report the partition offset, root directory listing, and the embedded `default.xbe` metadata. Opening a card's detail dialog shows a **▶ Run** button: the native core maps `default.xbe` (or the selected `.xbe`) into 64 MiB guest RAM, patches the kernel thunk table with HLE trampolines, and executes the entry point with the x86 interpreter on a background thread. The phase-3 player screen (`PlayerActivity`) outputs a 640×480 diagnostic frame through a `SurfaceView` render loop (30 fps paced, reused pixel array), shows live engine state/steps/EIP/EAX and controller state, and lets you open the translucent CAIRNX-logo quick menu at the top center for Resume, virtual controller ON/OFF, auto-hide on physical pad, the existing `DbgPrint`/`[HLE]` run log, and exit to the library. The virtual touch Xbox controller and physical USB/Bluetooth pads both feed the shared native input backend. Commercial 3D graphics (NV2A), audio, and full disc/filesystem devices are not implemented yet, so real retail games are not expected to boot. This project contains no game or firmware files. For reference, [xemu documents its system-file requirements](https://xemu.app/docs/required-files/).

## Native core

`cairn_core` is portable C++20. It provides a bounds-checked 64 MiB guest RAM region, a 64-bit-offset `ByteReader` abstraction (memory, file, POSIX `pread` descriptor, and bounded slices), `.xbe` and `.xiso` (XDVDFS) parsers, an XBE section loader with kernel-thunk trampoline patching, a 32-bit x86 interpreter (ModR/M + SIB, ALU/flags, branches, stack, string ops, IMUL/MOVZX/MOVSX), a minimal Xbox kernel HLE (DbgPrint formatting, HalReturnToFirmware, contiguous/pool/virtual memory allocation, events, system time, RtlInitAnsiString), a thread-safe Xbox gamepad input state (`input.hpp`), a clipped 640×480 32-bit framebuffer with a built-in 5×7 font and status/controller renderer (`display.hpp`), and a dependency-free JSON serializer for the JNI bridge. A desktop build needs CMake 3.21 or newer and a C++20 compiler:

```sh
cmake -S . -B build
cmake --build build
./build/cairn --help
./build/cairn --inspect path/to/default.xbe
./build/cairn --inspect path/to/game.iso
./build/cairn --run path/to/default.xbe
./build/cairn --run path/to/game.iso --max-steps 500000
```

The build also produces `cairn_tests`, a self-contained test binary over synthetic XBE/XISO fixtures; it is registered with CTest and runs when built. Its phase-2 cases boot a hand-assembled 32-bit x86 "Hello from CAIRNX!" XBE (both standalone and inside an XISO) and verify DbgPrint formatting, contiguous allocation, a loop sum, HalReturnToFirmware, and safe stops for unimplemented opcodes/ordinals, step limits, out-of-bounds memory, and stack overflow. Phase-3 cases cover input normalization/clamping/summary/thread safety, framebuffer clipping and blitting, status-frame rendering with live controller highlights, and run-progress snapshots (672 checks total). The original Xbox has 64 MiB of unified memory.

## Project shape

- `cairn_core`: portable emulation code (parsers, XBE loader, x86 interpreter, HLE kernel, runtime), independent of Android UI code.
- `cairn_android`: Android NDK/JNI library packaged into the APK for ARM64 and ARMv7 (`nativeInspectFd`, `nativeRunFd`, `nativeSetGamepadState`, `nativeResetInput`, `nativeGetGamepadSummary`, `nativeRenderTestFrame`, `nativeGetRunProgress`).
- `app`: Android library screen, file picker, recent-file list, phase-3 player (`PlayerActivity`), virtual touch controller (`VirtualControllerView`), translucent quick menu, and APK packaging.
- The first CPU engine is an interpreter; translated blocks can follow after correctness and profiling data exist.

See [the architecture notes](docs/architecture.md) and [roadmap](docs/roadmap.md).

## Legal notes

Cairn contains no Xbox firmware, game images, assets, or proprietary SDK files. Use software you are entitled to use. This independent project is not affiliated with Microsoft; Xbox is a Microsoft trademark.

## Contributing

Include the host device and a reproducible workload when proposing performance work. Keep guest-visible behavior deterministic and do not check copyrighted game or firmware data into the repository.
