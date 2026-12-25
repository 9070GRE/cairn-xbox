**English** | [한국어](README.ko.md) | [简体中文](README.zh-CN.md) | [日本語](README.ja.md)

# CAIRNX

[![Tested on Galaxy A15](https://img.shields.io/badge/tested%20on-Galaxy%20A15%20(SM--A155N)-3DDC84?logo=android&logoColor=white)](#tested-device)
[![Low-End Android](https://img.shields.io/badge/target-low--end%20Android-brightgreen)](#what-works-now)
[![Original Xbox](https://img.shields.io/badge/platform-original%20Xbox-107C10?logo=xbox&logoColor=white)](#what-works-now)
[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![Languages: EN / KO / ZH / JA](https://img.shields.io/badge/languages-EN%20%7C%20KO%20%7C%20ZH%20%7C%20JA-orange)](#supported-languages)
[![Status: Phase 18](https://img.shields.io/badge/status-phase%2018-green)](#what-works-now)

CAIRNX (the native core and CLI keep the name `cairn`) is an experimental **original Xbox (2001)** emulator built for low-end Android phones — budget devices with limited RAM, a modest CPU and no dedicated emulation hardware. The app is designed around a lightweight game library and a simple APK install, with a PPSSPP-style dark UI, 4 languages (English, 한국어, 简体中文, 日本語) and an `org.cairn.xbox` application ID.

> **Status:** Phase 18 implemented. Phase 14 was the real external **nxdk** `samples/triangle` 3D breakthrough, verified on a Galaxy A15. Phase 15 added GPU IRQ/DPC log throttling, bounded logs, a rasteriser hot-path speed-up and NV2A register combiner basics. Phase 16 fixed the Phase-15 phone slow-down (Android native code is now built with **`-O2`**) and added **true Early-Z**, a cached combiner classification, present/filter fast paths and a real **OpenGL ES 3.0 GPU presenter**. Phase 17 added **GLES 3.0 GPU 3D draw-call offload (first stage)**: PGRAPH `CLEAR_SURFACE` rectangles and diffuse / textured-0 triangles are recorded into a frame drawlist and rendered on the GPU into an offscreen FBO, with automatic fallback to the CPU rasteriser. Phase 18 fixes the **Phase-17 phone frame-rate drop (`FPS 3.5` on the Galaxy A15)**: the nxdk debug text is drawn by the guest as ~190–640 partial white `CLEAR_SURFACE` rectangles per frame and Phase 17 issued one scissored `glClear` per rectangle; the GPU 3D renderer now **batches** adjacent same-state CLEARs into one quad draw per run (whole-surface clears stay one fast `glClear`), batches adjacent same-state triangles into one draw, and the stepping thread yields the session lock to the render thread.

## What's new in Phase 18 (on top of Phase 17)

- **Root cause of `FPS 3.5` on the Galaxy A15 (verified from the actual drawlist traffic, not guessed)**: a host capture of `triangle.xbe` (80 M steps, 42 GPU frames) shows **25,684 commands = 25,291 CLEAR + 393 TRIANGLE**, i.e. **193–646 commands per frame (avg 611.5)**, and 99.5 % of the clears are *partial sub-rectangles* (the glyph boxes of `TRIANGLE DEMO / FRAMES: …`; only 262 are whole-surface). Phase 17 executed every command as its own GL call sequence — ~7 GL calls per CLEAR (`glEnable(SCISSOR_TEST)` + `glScissor` + `glColorMask` + `glClearColor`/`glClearDepthf` + `glClear`) ≈ **4,800 GL calls per frame**, and every scissored `glClear` on a tile-based GPU (Mali-G57 MC2) is a non-fast clear that forces a tile load/store and a render-pass split. Emulation was not the limiter: the HUD showed the same ~6.4 M steps/s as Phase 16, and the 3.5 FPS frame time (~286 ms) matches ~600 partial clears per frame.
- **Batched GPU 3D execution** (`planGpuDrawBatches()` in `src/nv2a_gpu_drawlist.cpp`, mirrored by `GlesPgraphRenderer.java`):
  - **FullClear** — a CLEAR covering the whole 640×480 surface whose colour result is the full opaque colour (all three RGB channels) or depth only remains **one fast full-surface `glClear`** (no scissor).
  - **ClearQuads** — adjacent CLEARs with identical `(clearFlags, channelMask, colour, depth)` state are merged into **one vertex-buffer draw**: 6 vertices (two triangles -> the exact pixel rectangle `x0..x1` / `y0..y1`) per merged clear, colour mask / depth mask / depth value identical to the original clear (depth-only clears write depth through `GL_ALWAYS` + `glDepthMask(true)` with `glColorMask(false,false,false,false)`), no scissor test and no per-clear state changes.
  - **Triangles** — adjacent TRIANGLEs with identical render state (clip rectangle, depth test/func/mask, colour mask, texture index and filter) are merged into one vertex-buffer draw with 3 vertices per triangle.
  - The batch plan **never reorders** commands and skips no-op clears/triangles without breaking a run, so the result is identical to executing every command in stream order. On the captured `triangle.xbe` run the commands collapse to **548 batches over 42 frames = 13.0 draw calls per frame (max 15)** instead of ~611 commands per frame; a single captured frame of 646 commands becomes 6 full clears + 4 quad batches (640 rectangles) + 3 triangle batches = **13 draw calls**. Planning costs ~1.3 µs per frame (host).
- **Render/emulation decoupling**: `STEP_BATCH` is reduced 20,000 → 5,000 steps (~3 ms → ~0.8 ms native lock hold) and `nativeStepSession()` now yields one call when the render thread is waiting in `nativeRenderGpuDrawList()` (`g_renderFrameWaiting`), so the 30 fps drawlist pull is no longer queued behind a whole emulation batch. `GlesPresenter.consumePgraphStatsSummary()` reports draw calls vs commands per frame, GPU-side ms/frame — one `[GPU3D]` line every **10 s** in logcat **and** the in-app execution log (new JNI `nativeAppendLog`, **26 JNI symbols** total; fallback notices are written there too).
- **Semantics verification**: `cairn_tests` now runs **6,083 checks** (+503: batch-plan unit tests for same-state runs, every state split, full-surface fast path, partial channel masks, depth-only clears, clear/triangle order, no-ops, 40-glyph nxdk-style text run, and a plan verifier that walks the plan against the command list). `tools/verify_gpu_batch.py` simulates batched vs reference (per-command scissored clear) execution in numpy and asserts identical colour + depth for 7 synthetic edge cases and for a real captured `triangle.xbe` CGD1 frame (646 commands -> 13 batches, pixel-identical).
- **Bit-exact CPU path unchanged**: capture OFF / capture-only `triangle.xbe` 80 M steps give framebuffer FNV `0xCD72D7837A8E2902`, RAM FNV `0x5DB455078989F8B9`, 82 logs `0xCD92A07162DC2D04`; `hello.xbe` 20 M `0xB31F5AC0E63223DB`; block cache ON/OFF identical. Host wall time Phase 17 vs Phase 18 (3-run medians, interleaved, x86-64): capture OFF 2,176.8 vs 2,175.4 ms, offload ON 1,641.7 vs 1,577.4 ms (the native runtime is unchanged — the batching lives in the GPU renderer, which a desktop host cannot time).

### Phase 17 (previous)

- **GPU 3D drawlist capture in `Nv2aPgraph`** (`include/cairn/nv2a_pgraph.hpp`, `src/nv2a_gpu_drawlist.cpp`): when GPU offload capture is enabled, every `CLEAR_SURFACE` (full-surface or sub-rectangle — the nxdk debug text is drawn by the guest as white clear rectangles, so recording every clear preserves `TRIANGLE DEMO / FRAMES: …` without any CPU overlay) and every diffuse / legacy textured-0 triangle is recorded with the state the CPU rasteriser uses (screen-space vertices + RGBA + UV, depth test/func/mask, RGB colour mask, clip rect, optional texture-0 snapshot, deduplicated per frame). With capture disabled (the default) nothing is recorded and every pixel/hash is unchanged; with capture on + offload off the CPU rasteriser still runs and the output is bit-identical to capture-off.
- **`RuntimeSession::renderGpuDrawList()`** executes queued PGRAPH pushbuffers without CPU rasterisation while offload is enabled, serialises the frame drawlist as the little-endian `CGD1` stream (header, texture snapshots, CLEAR / TRIANGLE commands) and resets it. List overflow (1,024 commands), unsupported draws (non-passthrough register combiners, points/lines, un-snapshottable textures) or any guest read from the colour surface (readback watch on `GuestMemory`) return `-1`, disable the offload and restore the CPU path.
- **Android GLES 3.0 GPU 3D renderer** (`GlesPgraphRenderer.java`, `GlesPresenter.drawGpuFrame()`, `PlayerActivity`, JNI `nativeSetGpuDrawOffload` / `nativeRenderGpuDrawList` — **25 JNI symbols**): inside the same `cairn-render` EGL/GLES 3.0 context, GLSL ES 3.00 shaders draw the recorded commands into an offscreen 640×480 FBO (RGBA8 colour = the presenter's current frame texture, DEPTH_COMPONENT24 renderbuffer) using `glScissor` + `glClear` / `glClearColor` / `glClearDepthf` for clears and `glEnable(GL_DEPTH_TEST)` / `glDepthFunc` / `glDepthMask` / `glColorMask` + `glBufferSubData` / `glDrawArrays` for triangles (optional texture-0 sampling). The result flows through the existing Phase-16 presenter shader (Nearest/Bilinear/Sharpen, 4:3/16:9, 50:50 frame interpolation). Any shader/FBO/GL error or drawlist failure disables only the 3D offload (`try/catch` around every GL call) and falls back to the CPU rasteriser + Phase-16 software-frame presenter — the app never crashes.
- **Host verification** (x86-64, `triangle.xbe` 80,000,000 steps, sync every 500 k steps, 3 runs): capture OFF 1,723.1 ms median vs capture ON (record only) 1,737.5 ms (+~0.8 %), offload ON **1,177.7 ms** (~−32 % host total with CPU rasterisation skipped); capture-off and capture-only framebuffer FNV `0xCD72D7837A8E2902`, RAM FNV `0x5DB455078989F8B9` identical. Drawlist replay records 25,684 commands (25,291 clears + 393 triangles) across 42 GPU frames with 0 fallbacks; `hello.xbe` 20 M steps unchanged (2D-only → drawlist empty → software path).
- **Tests**: `cairn_tests` now runs **5,580 checks** (5,391 carried + 189 new for drawlist recording/state, sub-rect clears, offload skipping + readback watch, `CGD1` serialisation, texture snapshots, unsupported fallback, overflow cap and the `RuntimeSession` API).

### Phase 16 (previous)



- **Root cause of the Phase-15 slow-down on the phone: the Android debug APK's native code was built without optimisation.** The Phase-15 APK's `arm64-v8a` `libcairn_android.so` has the unoptimised `-O0` call pattern — `rasterizeCombinedTriangle` 1,013 instructions / 43 `BL` calls and `registerCombinerIsDiffusePassthrough` 11 `BL` calls, versus about 610 instructions / 7 `BL` and 71 instructions / 0 `BL` in an optimised ARM64 build — while every host benchmark was compiled with `-O2`. `CMakeLists.txt` now forces **`-O2`** on the Android `cairn_core` / `cairn_android` targets. Host proxy for the same `triangle.xbe` 80,000,000-step run: unoptimised build **58,216 ms → 3,355 ms** optimised (~17×), with bit-identical framebuffer/RAM hashes.
- **True Early-Z** (`src/nv2a_combiner.cpp`, `src/nv2a_pgraph.cpp`): the depth test (and depth write on pass) now runs **before** diffuse interpolation, texture sampling, register-combiner evaluation and `floatToByte`, so occluded pixels skip all shading work. Z is only interpolated when the depth test is enabled. Output stays bit-identical.
- **Cached combiner classification**: `registerCombinerEnabled()` / `registerCombinerIsDiffusePassthrough()` are recomputed only when a combiner register is written in `processMethod()` or `reset()` (dirty flag), instead of re-scanning all 8 stages on every triangle.
- **Hot-loop hardening**: per-row colour/depth/guest pointers, hoisted invariants, no alpha conversion (output alpha is always 0xFF), and an aligned 32-bit store to the guest colour surface instead of a per-pixel `std::memcpy` (unaligned rows keep the memcpy fallback).
- **Streamlined present path**: `Nv2a2D::flushToFramebuffer()` writes the XRGB8888 → opaque ARGB conversion straight into the display framebuffer when the scan-out is 640×480 (one pass, no scratch copy); `Framebuffer::presentGuestBuffer()` / `copyScaledTo()` / `copyScaledToFiltered()` fast-path the 1:1 copy and precompute the column mapping instead of a 64-bit division per pixel (bit-identical output).
- **OpenGL ES 3.0 GPU presenter** (`GlesPresenter.java`, `PlayerActivity`, `NativeBridge.nativeRenderSourceFrame`): when the renderer setting is **OpenGL ES 3.0**, the 640×480 frame is pulled into a direct `ByteBuffer` (JNI), uploaded with `glTexSubImage2D` and drawn by a GLSL ES 3.00 shader that performs **scaling, 4:3 / 16:9 aspect fit, Nearest / Bilinear / Sharpen filtering and 50:50 frame interpolation on the GPU**. EGL + GLES 3.0 context on the existing `SurfaceView`; Vulkan / OpenGL ES 2.0 selection or any EGL/GLES failure falls back to the software `SurfaceView` / `Canvas` presenter (all GL/EGL setup is wrapped so it cannot crash). Honest scope: **presentation only** — the x86 interpreter and the NV2A PGRAPH rasteriser (draw calls, vertex program, combiners) still run on the CPU; guest 3D draw calls are not yet offloaded to GLES.
- **Host benchmark** (x86-64 desktop, `triangle.xbe` 80,000,000 steps, block cache ON, 3-run median — not a phone measurement):

  | Build | Wall time | Step time | Speed | Framebuffer FNV | RAM FNV |
  |---|---:|---:|---:|---|---|
  | Phase 15 (`0d6cb82`) | 3,389.9 ms | 3,389.9 ms | 23.60 M steps/s | `0xCD72D7837A8E2902` | `0x5DB455078989F8B9` |
  | Phase 16 | **3,365.5 ms** | **3,365.5 ms** | **23.77 M steps/s** | `0xCD72D7837A8E2902` | `0x5DB455078989F8B9` |

  At `-O2` the compiler had already hoisted much of the per-pixel work, so the desktop delta is small (another interleaved set: 3,459.1 → 3,355.4 ms, −3.0 %). Block cache ON/OFF remains bit-identical (same hashes, same 82 logs, log hash `0xCD92A07162DC2D04`). The big Phase-16 gain is the `-O2` Android build above, plus the GPU presenter taking the per-frame scale/filter/Bitmap/Canvas work off the phone CPU.
- **Tests**: `cairn_tests` now runs **5,391 checks** (5,193 carried + 198 new for Early-Z, the combiner cache, aligned/unaligned guest stores, the present/filter fast paths and flush interpolation).

## Verified on device

| Item | Details |
|---|---|
| Device | Samsung Galaxy A15 (SM-A155N) |
| SoC | MediaTek Helio G99 (2× Cortex-A76 + 6× Cortex-A55) |
| RAM | 6 GB |
| Android | Android 17 · One UI 9 |
| Real nxdk `samples/triangle` (`triangle.xbe`) | Renders the RGB Gouraud triangle + dark-blue background + `TRIANGLE DEMO / FRAMES: …` text on the Galaxy A15 (screenshot `downloads/CAIRNX-nxdk-triangle-first-boot.png`, 640×480; pixel probes: bottom-left `(244,5,6)` red, top `(5,244,6)` green, bottom-right `(5,5,245)` blue, background `(16,16,96)`) — no hardcoding: the vertex program, transform constants, vertex arrays and `DRAW_ARRAYS` come from the guest binary |
| Phase-17 GPU 3D offload on the Galaxy A15 | Rendered correctly on the real Mali-G57 MC2 with zero GLES fallback warnings, but the HUD showed `FPS 3.5` (Phase 16 software path: ~20–30 FPS) because of the per-rectangle `glClear` storm — fixed in Phase 18 (batching), on-device confirmation pending |
| Real nxdk `samples/hello` (`hello.xbe`) | CRT + guest thread + `XVideoSetMode` + `debugPrint` render 23 lines of `Hello nxdk!` (screenshot `downloads/CAIRNX-nxdk-hello-first-boot.png`) |
| Self-authored demos | `CAIRNX-Hello-Test`, `CAIRNX-ColorBar-Test`, `CAIRNX-NV2A-Demo`, `CAIRNX-VFS-Demo.xiso`, `CAIRNX-3D-Demo`, `CAIRNX-Audio-Demo`, `CAIRNX-Bench-Demo`, `CAIRNX-CRT-Demo`, `CAIRNX-SEH-TEB-Demo`, `CAIRNX-C-Homebrew-Demo` (10 self-made assets on the release, all synthetic) |
| CI | GitHub Actions `desktop-core` (6,083 checks) + `android-apk` both green on `main` |
| APK checks | zip integrity, `arm64-v8a` + `armeabi-v7a` native libraries with all **26 JNI symbols**, 4 locales (EN/KO/ZH/JA), 13 launcher icons |

> The externally built nxdk binaries are test inputs only and are **not** redistributed in this repository or its releases.

## Downloads & Install

Prebuilt debug APKs are on the [Releases page](https://github.com/9070GRE/cairn-xbox/releases).

**Current Dev release (rolling):** [`dev` — CAIRNX Dev Builds (Rolling), latest build v0.7.0-dev](https://github.com/9070GRE/cairn-xbox/releases/tag/dev) — `CAIRNX-v0.7.0-dev-debug.apk` (Phase 18 · batched GLES 3.0 GPU 3D drawlist, `-O2`, Early-Z & GPU presenter). All development builds (v0.1.0-dev → v0.7.0-dev → …) are grouped in this single rolling Dev release; stable builds will be grouped separately.

1. On your Android phone, open the release page and download **`CAIRNX-v0.7.0-dev-debug.apk`**.
2. Tap the downloaded file (notification shade or file manager) to start the install.
3. If Android blocks the install, allow **Install unknown apps** for the browser / file manager you used, then tap the APK again.
4. Updating from an older CAIRNX build? Try installing over it first. Development builds use a throwaway debug key that can change between CI builds, so if Android reports **"App not installed"**, uninstall the old CAIRNX and install again.
5. Open CAIRNX, tap **＋ Add game file** and pick one of the bundled test `.xbe` / `.xiso` files (or your own copy of a file you are entitled to use — e.g. an nxdk sample you built yourself), then press **▶ Run**.

> [!NOTE]
> Release builds are debug-signed development APKs (not Play Store builds; `minSdk` 26, `targetSdk` 37). No Xbox firmware, BIOS or game files are included — you supply your own `.xbe` / `.xiso` files from the in-app picker.

## What works now (phases 0–18)

- **Library & inspection** — dark PPSSPP-style game cards, SAF file picker with persistent URI permissions, `.xbe` / `.xiso` metadata inspection, recent files, 4-language UI.
- **XBE loader & 32-bit x86 interpreter** — 64 MiB guest RAM, kernel-thunk patching, ModR/M + SIB, ALU/flags, string ops, x87 FPU subset, SSE (MOVSS/UPS/APS, ADD/SUB/MUL/DIV, SQRT/RSQ/RCP, MIN/MAX, UCOMISS, CVT*, SHUFPS, UNPCK*, LDMXCSR/STMXCSR, fences), x86 basic-block decode cache (4,096 slots, SMC-safe, ON/OFF toggle) and `PerfStats`.
- **BIOS-less xboxkrnl HLE** — memory/pool/contiguous allocation (incl. the `0x80000000` kernel-VA alias), events/mutants/semaphores, timers, cooperative guest threads (`PsCreateSystemThreadEx`, `NtWaitForSingleObject`, `PsTerminateSystemThread`), DPC/interrupt delivery with guest ISR/DPC return trampolines, file I/O + `.xiso` `D:` / memory `T:` / `U:` VFS with host-persisted saves (`HostSaveStore`), CRNS v2/v3 save states, ~100 real xboxkrnl exports.
- **Display & input** — 30 fps render loop; **OpenGL ES 3.0 GPU presenter** for the 640×480 frame (texture upload, scaling, 4:3/16:9, Nearest/Bilinear/Sharpen, frame interpolation in a GLSL ES 3.00 shader) plus the **Phase-17/18 GPU 3D drawlist renderer** (batched clears — whole-surface `glClear` + merged clear-quad draws — and batched diffuse/textured-0 triangles rendered into an offscreen FBO), with automatic software `SurfaceView`/`Canvas` fallback; 3-layer controller stack (virtual touch pad, physical USB/Bluetooth pad, shared native backend), quick menu with run log (includes the periodic `[GPU3D]` batch summary line), video/audio/quality dialogs (0.5x 240p – 2.25x 1080p, 16:9, frame skip/interpolation, Nearest/Bilinear/Sharpen).
- **NV2A graphics** — 2D MMIO framebuffer (`PCRTC_START`), PFIFO DMA pusher (PRAMIN/RAMHT/DMA contexts, jump/call/return), PGRAPH register window + `FIRE_INTERRUPT` trap, NV2A vertex-program (VP) interpreter, NV097 transform/constant/array-draw methods, **register combiner basics**, 640×480 software rasteriser with Z-buffer, texture 0, culling, back-face rejection and guest-surface writeback.
- **Audio** — 48 kHz stereo 16-bit ring buffer, `CairnAudioSubmit`/`CairnAudioTone` HLE hooks, Android `AudioTrack` stream.
- **Android app** — `CAIRNX` name, launcher icon, 4 languages, 26 JNI symbols, persistent saves and per-game profiles; Android native libraries built with `-O2`.

## Build & test from source

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/cairn_tests          # 6,083 checks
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
- No ARM64 JIT — `BasicBlockCache` is a pre-decoded block cache over the interpreter. GLES 3.0 accelerates presentation and (Phase 17, first stage) NV2A PGRAPH `CLEAR_SURFACE` rectangles plus diffuse / legacy textured-0 triangles into an offscreen 640×480 FBO; the CPU rasteriser remains the authoritative reference path and fallback (non-passthrough register-combiner chains, lines/points, textures > 512 px or unsupported formats, guest framebuffer readback). The guest framebuffer in RAM is not updated while the GPU offload owns a frame, no guest zeta memory is written, no hardware clipping, and GPU state is not part of CRNS save states.
- Audio is CAIRNX's own pipeline only; the real MCPX APU DSP, AC'97 codec and DirectSound are not emulated. No FATX hard-disk stack.
- The Phase 16–18 host benchmark numbers are **x86-64 desktop measurements** of `triangle.xbe`, not phone measurements. Phase 17's GPU 3D drawlist path rendered correctly on the Galaxy A15 at `FPS 3.5`; the Phase-18 batching fix (646 captured commands → 13 draw calls per frame, pixel-identical in the Python/numpy reference-vs-batched simulation and in the `planGpuDrawBatches` tests) was validated on the host and compiled in CI, but the **on-device FPS after batching must still be measured on the Galaxy A15** (look for the `[GPU3D] … drawCalls/frame … cmds/frame` line in the execution log).

## Legal

CAIRNX contains no Xbox firmware, BIOS, game images, assets or proprietary SDK files. The nxdk sample binaries used for verification are third-party open-source builds and are not redistributed here. Use software you are entitled to use. This independent project is not affiliated with Microsoft; Xbox is a Microsoft trademark.

Project source, architecture notes and roadmap: https://github.com/9070GRE/cairn-xbox
