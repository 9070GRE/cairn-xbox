# CAIRNX

[![Tested on Galaxy A15](https://img.shields.io/badge/tested%20on-Galaxy%20A15%20(SM--A155N)-3DDC84?logo=android&logoColor=white)](#tested-device)
[![Low-End Android](https://img.shields.io/badge/target-low--end%20Android-brightgreen)](#what-works-now)
[![Original Xbox](https://img.shields.io/badge/platform-original%20Xbox-107C10?logo=xbox&logoColor=white)](#what-works-now)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![Languages: EN / KO / ZH / JA](https://img.shields.io/badge/languages-EN%20%7C%20KO%20%7C%20ZH%20%7C%20JA-orange)](#supported-languages)
[![Status: Phase 6 · v0.1.0-dev](https://img.shields.io/badge/status-phase%206%20%C2%B7%20v0.1.0--dev-yellow)](#what-works-now)

CAIRNX (the native core and CLI keep the name `cairn`) is an experimental original Xbox emulator project built exclusively for low-end Android devices — budget phones with limited RAM, modest CPUs, and no dedicated emulation hardware. The app is designed around a lightweight game library and APK installation.

> **Status:** phase 6 implemented (`v0.1.0-dev` pre-release). The native core now also carries a virtual file system (read-only `D:\` mounted from the `.xiso` image with nested directories, plus in-memory `T:\` title and `U:\` save stores capped at 16 MiB per file) and real `xboxkrnl` file/timer HLE ordinals — `NtCreateFile`, `NtOpenFile`, `NtReadFile`, `NtWriteFile`, `NtQueryInformationFile`, `NtClose`, `KeQueryPerformanceCounter`/`Frequency`, `KeResetEvent`, `KeDelayExecutionThread`, `RtlMoveMemory`, `RtlZeroMemory` — so `.xiso` guest code can read files from `D:\` and round-trip saves on `U:\`, with `[VFS]` / `[FILE]` lines shown in the player log console. The Android app has a game library with metadata cards, a SAF file picker, a JNI bridge, and a **▶ Run** button that opens the player: a live `RuntimeSession` (incremental stepping, thread-safe stop) behind a `SurfaceView` frame output, a three-layer controller stack (virtual touch pad + physical USB/Bluetooth pads + shared native input backend), a guest framebuffer path driven by the NV2A 2D display registers (`PCRTC_START` MMIO) and CAIRNX XID/frame HLE hooks, and **⚙ Video / Quality settings** — resolution scale `0.5x (240p)` to `2.25x (1080p)`, widescreen 16:9 output (up to 1920×1080), renderer choice (GLES 3.0 / Vulkan / GLES 2.0 fallback), frame skip (OFF/Auto/1/2), frame interpolation (OFF by default), and Nearest/Bilinear/Sharpen filters. The phase-5 player screen also uses a wide-phone controller layout that keeps the central 4:3 picture zone clear, with a compact 3-line HUD and the circular green-ring CAIRNX quick-menu logo. The native core can inspect `.xbe` executables and `.xiso`/XDVDFS disc images, load an XBE into the 64 MiB guest RAM, run it with a 32-bit x86 interpreter, and service Xbox kernel thunk calls through a minimal BIOS-less HLE kernel. Commercial 3D graphics (NV2A PGRAPH shader pipeline), audio output, a real multi-threaded pre-emptive scheduler, and the FATX hard-disk storage stack are not implemented yet: the renderer choice is stored as a preference while output still goes through the 32-bit software framebuffer, and no full game compatibility is claimed.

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
| Verification | Phase 0/1 APK installed and launched on device — app start, dark game-card library UI, SAF file picker, and Korean UI confirmed. Phase 2/3 APKs (`v0.1.0-dev`) are verified by CI builds, static APK checks, and 672 synthetic core test checks; the phase-4 APK is verified by CI builds, static APK checks, and 1075 synthetic core test checks; the phase-5 APK is verified by CI builds, static APK checks, 1247 synthetic core test checks, and the `CAIRNX-NV2A-Demo.xbe` NV2A 2D framebuffer demo; the phase-6 APK is verified by CI builds, static APK checks, 2222 synthetic core test checks, and the self-authored `CAIRNX-VFS-Demo.xiso` (`D:\data\hello.txt` read + `U:\save.bin` save round-trip). Real retail game boot is not supported yet. |

## Supported Languages

English · 한국어 (Korean) · 简体中文 (Simplified Chinese) · 日本語 (Japanese) — the UI follows the device language automatically.

## What Works Now

**Implemented (phases 0–6 foundation):**

- **Android app (`CAIRNX`)** — dark game-card library, Storage Access Framework picker with persistent URI permissions, metadata inspection per file, recent-file list, and a **▶ Run** button that opens the phase-4 live player screen.
- **File inspection (`cairn --inspect`)** — `.xbe` files report Title ID, title name, entry point, kernel thunk address, and sections; `.xiso`/XDVDFS images report the partition offset, root directory listing, and the embedded `default.xbe` metadata.
- **XBE loader and 32-bit x86 interpreter** — maps headers and sections into 64 MiB guest RAM, patches the kernel thunk table to HLE trampolines, sets up a 1 MiB stack, and executes 32-bit x86 code with ModR/M + SIB decoding, ALU/flags, branches, stack, shifts, string ops, and safe stops for unimplemented opcodes, memory faults, and step limits.
- **Minimal BIOS-less Xbox kernel HLE** — `DbgPrint` formatting, `HalReturnToFirmware`, contiguous/pool/virtual memory allocation, events (`KeInitializeEvent` / `KeSetEvent` / `KeResetEvent`), system time/tick count, `KeQueryPerformanceCounter` (733.33 MHz) / `KeQueryPerformanceFrequency`, cooperative `KeDelayExecutionThread`, `RtlInitAnsiString`, `RtlMoveMemory` / `RtlZeroMemory`, and the Xbox file I/O calls listed under phase 6.
- **Synthetic boot tests** — a hand-assembled "Hello from CAIRNX!" XBE (standalone and inside an XISO) boots to `halted` with the expected `DbgPrint` output and EAX result.
- **Phase 4 live session and video settings** — `RuntimeSession` (incremental `step(maxSteps)`, thread-safe `stop()`, live progress/log drain) and a minimal XID input HLE (`CairnXidRead`) + guest framebuffer HLE (`CairnFramePresent`, `CairnFramePattern`) for test XBEs; `VideoSettings` (0.5x 240p / 1x 480p / 1.5x 720p / 2.25x 1080p, 16:9 wide up to 1920×1080, GLES 3.0/Vulkan/GLES 2.0 renderer preference, frame skip OFF/Auto/1/2, frame interpolation, Nearest/Bilinear/Sharpen); `Framebuffer` guest output, 50:50 blend interpolation, filtered scaling; `PlayerActivity` live session thread, frame-skip-aware 30 fps loop, `⚙ Video / Quality settings` quick-menu dialog persisted in `SharedPreferences`, resolution/quality HUD line, and live session log console; 4-language strings. The library screen also has a **▶ Player preview** button that opens `PlayerActivity` in demo mode without any game file (so the quick-menu logo, controllers and video settings can be tested directly), the translucent CAIRNX quick-menu logo is a circular-clipped disc with a green `#22C55E` ring, and every player entry point has a crash safety net that shows an on-screen error report (exception class, message, stack) instead of closing the app. A launch crash hotfix moved `configureImmersive()` after `setContentView()` (PhoneWindow.getInsetsController() dereferences the decor view, which is null before the content view is installed) and added `WindowInsets` padding for the library header.
- **Phase 5 NV2A 2D framebuffer MMIO and wide-phone layout** — `Nv2a2D` (`include/cairn/nv2a.hpp`, `src/nv2a.cpp`) models the original-Xbox NV2A 2D registers inside `0xFD000000..0xFDFFFFFF`: `PCRTC_START` (`0xFD600800`) selects a linear 32-bit XRGB8888/ARGB8888 framebuffer in 64 MiB guest RAM (upper bits masked with `0x03FFFFFC`, 4-byte aligned, out-of-range offsets rejected), `PCRTC_INTR` / `PCRTC_INTR_EN`, `PFB_CFG0`, a PRAMDAC stub window, and optional CAIRNX width/height registers (default 640×480, safe range 16..640 × 16..480). `GuestMemory` routes the NV2A aperture to the device (used by `X86Interpreter` and `KernelHle` alike) while every address outside RAM and the aperture still faults as `memory_fault`. `RuntimeSession::syncFramebuffer()` copies the guest frame only at render time (30 fps, never per step) through `Framebuffer::presentGuestBuffer()` with alpha-`0xFF` correction, and `nativeRenderFrame` reuses the existing `VideoSettings` pipeline (interpolation, Nearest/Bilinear/Sharpen, up to 1080p). The player layout was rebuilt for 20:9 (2340×1080) and 16:9 (1280×720): LT/RT mid-upper left/right, L-Stick stacked above the D-Pad in the left margin, BLACK/WHITE right-aligned under RT, A/B/X/Y bottom-right, BACK/START bottom-centre capsules, a compact 3-line 10sp HUD capped to the left 21%, and the circular green-ring logo capped within the top 12% — all 14 hitboxes stay disjoint and outside the central 4:3 key zone (x 22%..78%, y 12%..82%), verified by `tools/verify_ui_layout.py`. The self-authored 16 KiB `CAIRNX-NV2A-Demo.xbe` (`tools/make_nv2a_demo_xbe.py`) boots guest x86 code that fills a gradient/checkerboard framebuffer and enables it via `PCRTC_START`.
- **Phase 6 virtual file system and kernel file I/O / timers** — `VirtualFileSystem` (`include/cairn/vfs.hpp`, `src/vfs.cpp`): Xbox path normalization (`\??\D:\…`, `D:\…`, `d:/…`, `\Device\CdRom0\…` → `D:`, `\??\T:\…`, `\??\U:\…`, case-insensitive, `..` path escapes rejected), read-only `D:\` mounted from the `.xiso` image (full nested directory index built once via `parseXisoTree`, file data read directly from the image by offset/size) and in-memory `T:\` (title data) / `U:\` (user saves) maps with read/write/create/truncate, a 16 MiB per-file cap and an optional host persistence hook (`VfsSaveHook`, unused by default — nothing is written to disk). Handle table starts at `0x100` (`open`/`read`/`write`/`size`/`position`/`seek`/`close`). `RuntimeSession` (and the batch `runFromReader`) automatically mounts the `.xiso` as `D:\` and `T:\`/`U:\` in memory; `RuntimeSession::startOwned()` keeps an owned `ByteReader` alive so Android's `FdReader` survives after Java closes the descriptor. Real `xboxkrnl.exe` ordinal HLE (cross-checked against xboxdevwiki and the nxdk `xboxkrnl.exe.def` / `xboxkrnl.h`): `NtCreateFile` (190), `NtOpenFile` (202), `NtReadFile` (219), `NtWriteFile` (236), `NtQueryInformationFile` (211 — `FileBasicInformation`, `FileStandardInformation`, `FileInternalInformation`, `FileEaInformation`, `FileAccessInformation`, `FileNameInformation`, `FilePositionInformation`, `FileModeInformation`, `FileAlignmentInformation`, `FileEndOfFileInformation`, `FileNetworkOpenInformation`), `NtClose` (187), `KeQueryPerformanceCounter` (126), `KeQueryPerformanceFrequency` (127, hardcoded stock Xbox `733333333` Hz), `KeQuerySystemTime` (128), `KeResetEvent` (138), `KeDelayExecutionThread` (99, non-blocking stub that advances guest time), `RtlMoveMemory` (298) and `RtlZeroMemory` (320) (`RtlCopyMemory` is a macro alias for `RtlMoveMemory` in nxdk, not a separate export — verified). Not implemented yet: directory handles (`FILE_DIRECTORY_FILE` returns `STATUS_NOT_SUPPORTED`), `NtQueryDirectoryFile`, `NtSetInformationFile`, and a blocking scheduler (guests see non-blocking delays). The player log console shows `[VFS]` mount lines and `[FILE]` lines for every file call. `tools/make_vfs_demo_xiso.py` generates the self-authored `downloads/CAIRNX-VFS-Demo.xiso` (`default.xbe` + `data/hello.txt`): the guest reads `D:\data\hello.txt`, prints it, writes/reopens/reads `U:\save.bin`, checks the timer/event/RTL ordinals and halts via `HalReturnToFirmware(0)`.
- **CLI (`cairn`)** — `--help`, `--version`, `--inspect <path>`, and `--run <path> [--max-steps N]`.

**Not implemented yet (no retail game boot):** commercial Xbox 3D graphics pipeline (NV2A PGRAPH/D3D shaders), audio output, a real multi-threaded pre-emptive scheduler, a full storage stack (FATX hard-disk partitions, directory enumeration via `NtQueryDirectoryFile`, host-synced saves), a translated CPU block path, and a real hardware-accelerated renderer (the GLES 3.0 / Vulkan / GLES 2.0 choice is a stored preference; output still runs through the 32-bit software framebuffer). Real retail Xbox games are not expected to boot in `v0.1.0-dev`.

## Roadmap

- [x] **Phase 0 — project foundation:** portable CMake project, Android NDK target, checked guest RAM, APK packaging, CI pipeline
- [x] **Phase 1 — machine core:** XBE/XISO parsers, SAF file picker, game library UI
- [x] **Phase 2 — execution core:** XBE loader, x86 interpreter, minimal HLE kernel, app run button and log console
- [x] **Phase 3 — display and input foundation:** 640×480 framebuffer rendering loop and SurfaceView output, three-layer controller input (virtual touch Xbox controller with ON/OFF toggle in the menu, physical USB/Bluetooth pads, shared input backend), translucent CAIRNX-logo quick menu, live status HUD
- [x] **Phase 4 — live session and video settings:** `RuntimeSession` incremental stepping, XID input HLE + guest framebuffer HLE hooks, resolution scale 0.5x–1080p with 16:9 wide output, renderer preference (GLES 3.0 / Vulkan / GLES 2.0 fallback), frame skip, lightweight frame interpolation, Nearest/Bilinear/Sharpen filters
- [x] **Phase 5 — NV2A 2D framebuffer MMIO + wide-phone UI layout:** `Nv2a2D` MMIO device (`PCRTC_START`, `PCRTC_INTR`, `PCRTC_INTR_EN`, `PFB_CFG0`, PRAMDAC stubs, optional resolution regs), render-time `syncFramebuffer()` with alpha correction, 3-line compact HUD and non-overlapping controller layout, `CAIRNX-NV2A-Demo.xbe` generator, 1247 core checks
- [x] **Phase 6 — VFS (`.xiso` `D:\`, `T:\`/`U:\`) + kernel file I/O and timers:** `VirtualFileSystem` with nested `.xiso` index and in-memory title/save stores (16 MiB cap), `NtCreateFile`/`NtOpenFile`/`NtReadFile`/`NtWriteFile`/`NtQueryInformationFile`/`NtClose`, `KeQueryPerformanceCounter`/`Frequency`, `KeResetEvent`, `KeDelayExecutionThread`, `RtlMoveMemory`/`RtlZeroMemory`, automatic VFS mount in `RuntimeSession` + `[VFS]`/`[FILE]` logs, `CAIRNX-VFS-Demo.xiso` generator, 2222 core checks
- [ ] **Phase 7 — graphics and audio:** NV2A PGRAPH/D3D hardware shader pipeline behind the renderer options, audio output, real pre-emptive threading
- [ ] **Phase 8 — low-end optimization:** translated x86 blocks, shader cache, and device profiling on low-end hardware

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

The library screen lets you choose `.iso`, `.xiso`, and `.xbe` files and remembers them with persistent URI permissions. Each selected file is inspected through a file descriptor: `.xbe` files report Title ID, title name, entry point, kernel thunk address, and sections; `.xiso`/XDVDFS images report the partition offset, root directory listing, and the embedded `default.xbe` metadata. Opening a card's detail dialog shows a **▶ Run** button: the native core maps `default.xbe` (or the selected `.xbe`) into 64 MiB guest RAM, patches the kernel thunk table with HLE trampolines, and executes the entry point with the x86 interpreter on a background thread. The phase-3 player screen (`PlayerActivity`) outputs a frame through a `SurfaceView` render loop (30 fps paced, reused pixel array), shows live engine state/steps/EIP/EAX and controller state, and lets you open the translucent CAIRNX-logo quick menu at the top center for Resume, **⚙ Video / Quality settings**, virtual controller ON/OFF, auto-hide on physical pad, the `DbgPrint`/`[HLE]` session log, and exit to the library. Phase 4 runs the game through a live `RuntimeSession` (`nativeStartSessionFd` → `nativeStepSession` loop) instead of the batch call and renders either the guest framebuffer (test XBEs can use the NV2A 2D `PCRTC_START` register or the CAIRNX XID/frame HLE hooks) or the live status screen at `0.5x (240p)` / `1x (480p)` / `1.5x (720p)` / `2.25x (1080p)`, 16:9 wide up to 1920×1080, with frame skip (OFF/Auto/1/2), optional 50:50 frame interpolation, and Nearest/Bilinear/Sharpen filters, all persisted in `SharedPreferences`. The phase-5 wide-phone layout keeps all virtual controls/HUD/logo hitboxes disjoint and out of the central 4:3 key zone on 20:9 and 16:9 screens. The renderer option (GLES 3.0 / Vulkan / GLES 2.0 fallback) is stored as a preference; output still uses the 32-bit software framebuffer. The virtual touch Xbox controller and physical USB/Bluetooth pads both feed the shared native input backend. Phase 6 mounts a `.xiso` file as a read-only `D:\` drive at session start (nested directories, case-insensitive lookups) alongside in-memory `T:\` and `U:\` stores (16 MiB per file), so guest code using the real `xboxkrnl` file ordinals can read files from the disc image and write/read saves on `U:\`; those calls appear in the quick-menu session log as `[VFS]` mount lines and `[FILE]` lines (`NtCreateFile`, `NtReadFile`, `NtWriteFile`, `NtQueryInformationFile`, `NtClose`, …). Saves stay in memory for the session (nothing is written to storage yet). Commercial 3D graphics (NV2A), audio, real pre-emptive threading, and the FATX hard-disk storage stack are not implemented yet, so real retail games are not expected to boot. This project contains no game or firmware files. For reference, [xemu documents its system-file requirements](https://xemu.app/docs/required-files/).

## Native core

`cairn_core` is portable C++20. It provides a bounds-checked 64 MiB guest RAM region with an NV2A MMIO aperture hook (`0xFD000000..0xFDFFFFFF`), a 64-bit-offset `ByteReader` abstraction (memory, file, POSIX `pread` descriptor, and bounded slices), `.xbe` and `.xiso` (XDVDFS) parsers plus a recursive `parseXisoTree` directory index, a virtual file system (`vfs.hpp/.cpp`: `D:\` read-only `.xiso`, in-memory `T:\`/`U:\` with a 16 MiB cap and optional `VfsSaveHook`), an XBE section loader with kernel-thunk trampoline patching, a 32-bit x86 interpreter (ModR/M + SIB, ALU/flags, branches, stack, string ops, IMUL/MOVZX/MOVSX), an Xbox kernel HLE (DbgPrint formatting, HalReturnToFirmware, contiguous/pool/virtual memory allocation, events, system time, RtlInitAnsiString, `KeQueryPerformanceCounter`/`Frequency`, `KeResetEvent`, `KeDelayExecutionThread`, `NtCreateFile`/`NtOpenFile`/`NtReadFile`/`NtWriteFile`/`NtQueryInformationFile`/`NtClose`, `RtlMoveMemory`/`RtlZeroMemory`, plus the CAIRNX XID/frame hooks), the `Nv2a2D` NV2A 2D display device (`nv2a.hpp/.cpp`), a thread-safe Xbox gamepad input state (`input.hpp`), a live `RuntimeSession` with render-time `syncFramebuffer()` and automatic VFS mounting, video/quality settings (`video_settings.hpp/.cpp`), a clipped 640×480 32-bit framebuffer with a built-in 5×7 font, guest buffer output, 50:50 frame interpolation, Nearest/Bilinear/Sharpen filtered blits and the status/controller renderer (`display.hpp`), and a dependency-free JSON serializer for the JNI bridge. A desktop build needs CMake 3.21 or newer and a C++20 compiler:

```sh
cmake -S . -B build
cmake --build build
./build/cairn --help
./build/cairn --inspect path/to/default.xbe
./build/cairn --inspect path/to/game.iso
./build/cairn --run path/to/default.xbe
./build/cairn --run path/to/game.iso --max-steps 500000
```

The build also produces `cairn_tests`, a self-contained test binary over synthetic XBE/XISO fixtures; it is registered with CTest and runs when built. Its phase-2 cases boot a hand-assembled 32-bit x86 "Hello from CAIRNX!" XBE (both standalone and inside an XISO) and verify DbgPrint formatting, contiguous allocation, a loop sum, HalReturnToFirmware, and safe stops for unimplemented opcodes/ordinals, step limits, out-of-bounds memory, and stack overflow. Phase-3 cases cover input normalization/clamping/summary/thread safety, framebuffer clipping and blitting, status-frame rendering with live controller highlights, and run-progress snapshots. Phase-4 cases cover `VideoSettings` size/normalization/summary, guest framebuffer present and 50:50 interpolation blending, Nearest/Bilinear/Sharpen edge checks, `RuntimeSession` stepping/stop/threaded stop, XID input reads, guest framebuffer HLE hooks, and the status-frame video summary. Phase-5 cases cover `Nv2a2D` MMIO register read/write (including 8/16-bit partial access), `PCRTC_START` masking/range rejection, alpha-`0xFF` correction, custom-resolution scaling, interpreter MMIO + `memory_fault` boundaries, and `RuntimeSession::syncFramebuffer()`. Phase-6 cases cover Xbox path normalization and `..` escape rejection, the recursive `.xiso` directory index and `D:\` mount (nested file reads, case-insensitive paths, read-only enforcement), `T:\`/`U:\` create/write/truncate/reopen/read/size/close with the 16 MiB cap and save hook, direct HLE dispatches for every new ordinal (status codes, `IoStatusBlock`, all supported `FileInformationClass` values, invalid handles, bad guest buffers, 64-bit timer returns, event reset, memmove overlap, non-blocking delay), plus guest x86 integration programs that call `NtCreateFile` → `NtQueryInformationFile` → `NtReadFile` → `NtWriteFile` → `NtClose` on `D:\data\hello.txt` and `U:\save.bin` inside a synthetic `.xiso` through both `runFromReader` and `RuntimeSession` (`start()` and `startOwned()`) — 2222 checks total. `tools/make_nv2a_demo_xbe.py` generates the self-authored 16 KiB `CAIRNX-NV2A-Demo.xbe` NV2A 2D demo, `tools/make_vfs_demo_xiso.py` generates the self-authored `CAIRNX-VFS-Demo.xiso` (`default.xbe` + `data/hello.txt`), and `tools/verify_ui_layout.py` validates the controller/HUD/logo hitboxes on 2340×1080 and 1280×720. The original Xbox has 64 MiB of unified memory.

## Project shape

- `cairn_core`: portable emulation code (parsers, XBE loader, x86 interpreter, HLE kernel, virtual file system, runtime session, NV2A 2D device, video settings), independent of Android UI code.
- `cairn_android`: Android NDK/JNI library packaged into the APK for ARM64 and ARMv7 (`nativeStatus`, `nativeInspectFd`, `nativeRunFd`, `nativeSetGamepadState`, `nativeResetInput`, `nativeGetGamepadSummary`, `nativeRenderTestFrame`, `nativeGetRunProgress`, `nativeStartSessionFd`, `nativeStepSession`, `nativeStopSession`, `nativeGetSessionLog`, `nativeApplyVideoSettings`, `nativeRenderFrame` — all 14 existing symbols preserved).
- `app`: Android library screen, file picker, recent-file list, phase-4 live player (`PlayerActivity`), video/quality settings dialog, virtual touch controller (`VirtualControllerView`), translucent quick menu, and APK packaging.
- The first CPU engine is an interpreter; translated blocks can follow after correctness and profiling data exist.

See [the architecture notes](docs/architecture.md) and [roadmap](docs/roadmap.md).

## Legal notes

Cairn contains no Xbox firmware, game images, assets, or proprietary SDK files. Use software you are entitled to use. This independent project is not affiliated with Microsoft; Xbox is a Microsoft trademark.

## Contributing

Include the host device and a reproducible workload when proposing performance work. Keep guest-visible behavior deterministic and do not check copyrighted game or firmware data into the repository.
