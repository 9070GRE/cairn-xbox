**English** | [한국어](README.ko.md) | [简体中文](README.zh-CN.md) | [日本語](README.ja.md)

# CAIRNX

[![Tested on Galaxy A15](https://img.shields.io/badge/tested%20on-Galaxy%20A15%20(SM--A155N)-3DDC84?logo=android&logoColor=white)](#tested-device)
[![Low-End Android](https://img.shields.io/badge/target-low--end%20Android-brightgreen)](#what-works-now)
[![Original Xbox](https://img.shields.io/badge/platform-original%20Xbox-107C10?logo=xbox&logoColor=white)](#what-works-now)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![Languages: EN / KO / ZH / JA](https://img.shields.io/badge/languages-EN%20%7C%20KO%20%7C%20ZH%20%7C%20JA-orange)](#supported-languages)
[![Status: Phase 15 · v0.5.0-dev](https://img.shields.io/badge/status-phase%2015%20%C2%B7%20v0.5.0--dev-yellow)](#what-works-now)

CAIRNX (the native core and CLI keep the name `cairn`) is an experimental **original Xbox (2001)** emulator built for low-end Android phones — budget devices with limited RAM, a modest CPU and no dedicated emulation hardware. The app is designed around a lightweight game library and a simple APK install, with a PPSSPP-style dark UI, 4 languages (English, 한국어, 简体中文, 日本語) and an `org.cairn.xbox` application ID.

> **Status:** Phase 15 implemented (`v0.5.0-dev` pre-release lineage). Phase 14 is the real external **nxdk** `samples/triangle` 3D breakthrough — the RGB Gouraud triangle renders from the guest's own vertex program, transform constants, vertex arrays and `DRAW_ARRAYS` packets, verified on a Galaxy A15. Phase 15 adds what the real-device log from that run showed was needed: **GPU IRQ/DPC log throttling and bounded logs**, a **rasteriser hot-path speed-up**, and **NV2A register combiner basics** (the state the nxdk pbkit sample itself programs).

## What's new in Phase 15

- **Repeated-log throttling** (`KernelHle::throttleRepeatLog`): the events that flooded the real-device log — `[HLE] GPU IRQ -> ISR`, `[HLE] GPU IRQ -> DPC`, `[HLE] KeInsertQueueDpc`, `[HLE] NtPulseEvent`, `[HLE] NtWaitForSingleObject ... blocked on event (idle)` — are written verbatim only for their first **3** occurrences. After that they are folded into a counter and one summary line is emitted per **100** folded events:
  `[HLE] GPU IRQ/DPC summary: isr=N dpc=N queued=N pulse=N waits=N` (plus a final summary at session stop).
  Real `nxdk` `triangle.xbe` at 80,000,000 steps: the live session log went from **2,048+ lines → 82 lines** (the Galaxy A15 paste of 2,050 lines shrinks to about the same 82 lines, ~96 % fewer) with identical IRQ/DPC counts (896 ISR / 896 DPC).
- **Bounded log ring**: `KernelHle` keeps the newest 400 lines (oldest evicted, `droppedLogs` counts evictions, sequence numbers keep `drainNewLogs()` exact). The Android JNI session log uses the new `SessionLogBuffer` (`include/cairn/session_log.hpp`), capped at 400 lines with a `[SESSION] showing latest 399 log lines (N older lines trimmed)` header — long sessions can no longer grow the log without bound.
- **Rasteriser hot path** (`nv2a_pgraph.cpp`, `guest_memory.cpp`, `nv2a.cpp`): `GuestMemory::ramWritePointer()/ramReadPointer()/notifyRamWrite()`; `drawTriangle` resolves the guest surface once per triangle and inlines the per-pixel depth/colour-mask/write work; `CLEAR_SURFACE` uses row fills; `clearGuestColor` reuses one row buffer; `flushToFramebuffer` copies the scan-out image with one `memcpy` when it lies in plain RAM.
- **Host benchmark** (x86-64 desktop, `triangle.xbe` 80,000,000 steps, block cache ON, 3-run median — not a phone measurement):

  | Build | Wall time | Step time | Speed | Framebuffer FNV | RAM FNV |
  |---|---:|---:|---:|---|---|
  | Phase 14 (`ac29d9b`) | 4,366.1 ms | 4,269.9 ms | 18.59 M steps/s | `0xCD72D7837A8E2902` | `0x5DB455078989F8B9` |
  | Phase 15 | **3,418.3 ms** | **3,313.3 ms** | **24.14 M steps/s** | `0xCD72D7837A8E2902` | `0x5DB455078989F8B9` |

  → **−21.7 % wall time / +29.8 % steps per second** with bit-identical framebuffer, RAM, EIP/registers and PGRAPH statistics. Block cache ON vs OFF stays bit-identical (same hashes, 82 log lines, log hash `0xCD92A07162DC2D04`).
- **NV2A register combiner basics** (`src/nv2a_combiner.cpp`): NV097 `SET_COMBINER_COLOR_ICW` / `ALPHA_ICW` / `COLOR_OCW` / `ALPHA_OCW` (8 stages), `SET_COMBINER_FACTOR0`/`FACTOR1`, `SET_COMBINER_CONTROL`, `SET_COMBINER_SPECULAR_FOG_CW0`/`CW1` (final combiner), `SET_SPECULAR_FOG_FACTOR`, `SET_SHADER_STAGE_PROGRAM`, `SET_SHADER_OTHER_STAGE_INPUT` are decoded and stored. `runRegisterCombiner()` evaluates the NV_register_combiners model (xemu `psh.c` semantics): per general stage A×B (± dot product), C×D, sum or `r0.a` mux, input/output mappings, ±1 clamp, AB/CD/SUM destinations with blue→alpha; final combiner `rgb = D + mix(C, B, A)`, `a = G`, with `V1R0_SUM` and `EF_PROD`. The classic pbkit default state that the real nxdk `triangle.xbe` programs (one zeroed discard stage + final combiner passing V0 through) is recognised as a diffuse passthrough and served by a fast path.
- **Tests**: `cairn_tests` now runs **5,193 checks** (4,671 carried + 522 new for log throttling, log ring, `SessionLogBuffer` and register combiners).

## Verified on device

| Item | Details |
|---|---|
| Device | Samsung Galaxy A15 (SM-A155N) |
| SoC | MediaTek Helio G99 (2× Cortex-A76 + 6× Cortex-A55) |
| RAM | 6 GB |
| Android | Android 17 · One UI 9 |
| Real nxdk `samples/triangle` (`triangle.xbe`) | Renders the RGB Gouraud triangle + dark-blue background + `TRIANGLE DEMO / FRAMES: …` text on the Galaxy A15 (screenshot `downloads/CAIRNX-nxdk-triangle-first-boot.png`, 640×480; pixel probes: bottom-left `(244,5,6)` red, top `(5,244,6)` green, bottom-right `(5,5,245)` blue, background `(16,16,96)`) — no hardcoding: the vertex program, transform constants, vertex arrays and `DRAW_ARRAYS` come from the guest binary |
| Real nxdk `samples/hello` (`hello.xbe`) | CRT + guest thread + `XVideoSetMode` + `debugPrint` render 23 lines of `Hello nxdk!` (screenshot `downloads/CAIRNX-nxdk-hello-first-boot.png`) |
| Self-authored demos | `CAIRNX-Hello-Test`, `CAIRNX-ColorBar-Test`, `CAIRNX-NV2A-Demo`, `CAIRNX-VFS-Demo.xiso`, `CAIRNX-3D-Demo`, `CAIRNX-Audio-Demo`, `CAIRNX-Bench-Demo`, `CAIRNX-CRT-Demo`, `CAIRNX-SEH-TEB-Demo`, `CAIRNX-C-Homebrew-Demo` (10 self-made assets on the release, all synthetic) |
| CI | GitHub Actions `desktop-core` (5,193 checks) + `android-apk` both green on `main` |
| APK checks | zip integrity, `arm64-v8a` + `armeabi-v7a` native libraries with all **22 JNI symbols**, 4 locales (EN/KO/ZH/JA), 13 launcher icons |

> The externally built nxdk binaries are test inputs only and are **not** redistributed in this repository or its releases.

## Downloads & Install

Prebuilt debug APKs are on the [Releases page](https://github.com/9070GRE/cairn-xbox/releases).

**Current pre-release:** [`v0.5.0-dev` — CAIRNX-v0.5.0-dev-debug.apk](https://github.com/9070GRE/cairn-xbox/releases/tag/v0.5.0-dev) (Phase 14 · Real nxdk 3D Triangle Verified Build).

1. On your Android phone, open the release page and download **`CAIRNX-v0.5.0-dev-debug.apk`**.
2. Tap the downloaded file (notification shade or file manager) to start the install.
3. If Android blocks the install, allow **Install unknown apps** for the browser / file manager you used, then tap the APK again.
4. Updating from an older CAIRNX build? Try installing over it first. Development builds use a throwaway debug key that can change between CI builds, so if Android reports **"App not installed"**, uninstall the old CAIRNX and install again.
5. Open CAIRNX, tap **＋ Add game file** and pick one of the bundled test `.xbe` / `.xiso` files (or your own copy of a file you are entitled to use — e.g. an nxdk sample you built yourself), then press **▶ Run**.

> [!NOTE]
> Release builds are debug-signed development APKs (not Play Store builds; `minSdk` 26, `targetSdk` 37). No Xbox firmware, BIOS or game files are included — you supply your own `.xbe` / `.xiso` files from the in-app picker.

## What works now (phases 0–15)

- **Library & inspection** — dark PPSSPP-style game cards, SAF file picker with persistent URI permissions, `.xbe` / `.xiso` metadata inspection, recent files, 4-language UI.
- **XBE loader & 32-bit x86 interpreter** — 64 MiB guest RAM, kernel-thunk patching, ModR/M + SIB, ALU/flags, string ops, x87 FPU subset, SSE (MOVSS/UPS/APS, ADD/SUB/MUL/DIV, SQRT/RSQ/RCP, MIN/MAX, UCOMISS, CVT*, SHUFPS, UNPCK*, LDMXCSR/STMXCSR, fences), x86 basic-block decode cache (4,096 slots, SMC-safe, ON/OFF toggle) and `PerfStats`.
- **BIOS-less xboxkrnl HLE** — memory/pool/contiguous allocation (incl. the `0x80000000` kernel-VA alias), events/mutants/semaphores, timers, cooperative guest threads (`PsCreateSystemThreadEx`, `NtWaitForSingleObject`, `PsTerminateSystemThread`), DPC/interrupt delivery with guest ISR/DPC return trampolines, file I/O + `.xiso` `D:` / memory `T:` / `U:` VFS with host-persisted saves (`HostSaveStore`), CRNS v2/v3 save states, ~100 real xboxkrnl exports.
- **Display & input** — 30 fps `SurfaceView` loop, 3-layer controller stack (virtual touch pad, physical USB/Bluetooth pad, shared native backend), quick menu with run log, video/audio/quality dialogs (0.5x 240p – 2.25x 1080p, 16:9, frame skip/interpolation, Nearest/Bilinear/Sharpen).
- **NV2A graphics** — 2D MMIO framebuffer (`PCRTC_START`), PFIFO DMA pusher (PRAMIN/RAMHT/DMA contexts, jump/call/return), PGRAPH register window + `FIRE_INTERRUPT` trap, NV2A vertex-program (VP) interpreter, NV097 transform/constant/array-draw methods, **register combiner basics**, 640×480 software rasteriser with Z-buffer, texture 0, culling, back-face rejection and guest-surface writeback.
- **Audio** — 48 kHz stereo 16-bit ring buffer, `CairnAudioSubmit`/`CairnAudioTone` HLE hooks, Android `AudioTrack` stream.
- **Android app** — `CAIRNX` name, launcher icon, 4 languages, 22 JNI symbols, persistent saves and per-game profiles.

## Build & test from source

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/cairn_tests          # 5,193 checks
./build/cairn --inspect my.xbe
./build/cairn --run my.xbe --max-steps 20000000
```

The Android debug APK is built by GitHub Actions (`desktop-core` + `android-apk`); the workflow file is maintained by the repository owner.

## Supported languages

The app UI follows the device language: **English · 한국어 (Korean) · 简体中文 (Simplified Chinese) · 日本語 (Japanese)**. The README is available in the same four languages from the links at the top of this page.

## Honest limitations

- **Retail Xbox games do not boot.** No game compatibility, speed or full boot support is claimed.
- The VP interpreter has no branches / macro calls / context writes; vertex arrays support `F` and `S32K` only; no geometric clipping.
- Register combiners are a per-pixel CPU evaluator (no shader compile/cache): only texture slot 0 (`t0`) is sampled, `t1`–`t3` stay `PS_TEXTUREMODES_NONE`, `v1` (specular) is zero, and blending / alpha test / stencil / fog stages are not implemented.
- Depth/stencil are host-surface only (guest zeta memory is not written); GPU state and guest threads are not part of CRNS save states.
- No hardware draw calls or ARM64 JIT — `BasicBlockCache` is a pre-decoded block cache over the interpreter, output goes through the 32-bit software framebuffer.
- Audio is CAIRNX's own pipeline only; the real MCPX APU DSP, AC'97 codec and DirectSound are not emulated. No FATX hard-disk stack.
- The Phase 15 speed-up numbers are **x86-64 desktop host measurements** of `triangle.xbe`, not phone measurements.

## Legal

CAIRNX contains no Xbox firmware, BIOS, game images, assets or proprietary SDK files. The nxdk sample binaries used for verification are third-party open-source builds and are not redistributed here. Use software you are entitled to use. This independent project is not affiliated with Microsoft; Xbox is a Microsoft trademark.

Project source, architecture notes and roadmap: https://github.com/9070GRE/cairn-xbox
