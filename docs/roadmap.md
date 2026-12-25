# Roadmap

## Phase 0 — project foundation

- [x] Portable CMake project and Android NDK shared-library target
- [x] Checked guest RAM abstraction
- [x] Explicit repository policy for game and firmware files
- [x] Minimal Android activity and APK packaging configuration

## Phase 1 — machine core

- [x] Define guest CPU state and a small x86 interpreter
- [x] Add instruction and memory behavior coverage using authored test cases
- [x] Add deterministic machine stepping and execution logs
- [x] Define disc-image and XBE loading behavior
- [ ] Determine system firmware requirements without bundling firmware

## Phase 2 — XBE loader, x86 interpreter, and minimal HLE kernel (implemented)

- [x] Map XBE headers and sections into 64 MiB guest RAM with bounds and zero-fill checks
- [x] Patch kernel thunk entries to virtual HLE trampolines and set the 1 MiB stack / 16-byte-aligned ESP / EIP
- [x] 32-bit x86 interpreter: ModR/M + SIB decoder, ALU/flags, branches, stack, shifts, MOVZX/MOVSX, IMUL, string ops, safe failure reporting
- [x] BIOS-less minimal Xbox kernel HLE: DbgPrint formatting, HalReturnToFirmware, contiguous/pool/virtual memory, events, system time/tick count, RtlInitAnsiString
- [x] `cairn --run <path> [--max-steps N]` CLI and `NativeBridge.nativeRunFd` JNI entry point
- [x] Android detail dialog **▶ Run (Phase 2 HLE)** button and scrollable run log console
- [x] Synthetic "Hello from CAIRNX!" XBE/XISO boot tests and safe-stop tests (unimplemented opcode/ordinal, step limit, memory fault, stack overflow)
- [ ] Phase 3b: guest-driven NV2A/D3D graphics output, audio output

## Phase 2b — Android library and APK

- [x] Minimal Android app lifecycle and JNI bridge
- [x] Debug APK build path and device install instructions
- [x] Game file picker and recent-file library screen
- [x] Add game metadata and cover-art support using user-owned data
- [x] Add controller and touch input abstraction (virtual touch pad + physical USB/Bluetooth pads + shared native backend)
- [x] Add frame pacing (30 fps SurfaceView loop) and the translucent CAIRNX quick menu
- [ ] Add audio output and storage handling
- [ ] Profile at least one low-end and one mid-range Android device

## Phase 3 — display and input foundation (implemented)

- [x] `Framebuffer` 640×480 32-bit software framebuffer with clipping (clear/fillRect/drawRect/drawLine/drawCircle/drawText) and nearest-neighbour blit
- [x] `renderStatusFrame` live diagnostic screen: engine state, steps, EIP/EAX, kernel calls and a schematic Xbox controller highlighting pressed buttons, trigger levels, and stick position
- [x] `XboxGamepadState` / `InputState` thread-safe common input backend (button bitmask, LT/RT 0..255, sticks -32768..32767, clamping, summary)
- [x] `PlayerActivity`: fullscreen `SurfaceView` 30 fps render loop, background `nativeRunFd` execution with live progress, top-left HUD, Physical `KeyEvent` / `MotionEvent` pad mapping with 0.15 deadzone, `InputDeviceListener` auto-hide
- [x] `VirtualControllerView`: multi-touch pointer-ID tracking — D-Pad + left stick + LT/RT + A/B/X/Y (Xbox colors) + Black/White + Start/Back, haptic feedback
- [x] Translucent CAIRNX logo quick-menu button: Continue, virtual controller ON/OFF, auto-hide on physical pad (both persisted in `SharedPreferences`), view run log, exit to library
- [x] JNI additions: `nativeSetGamepadState`, `nativeResetInput`, `nativeGetGamepadSummary`, `nativeRenderTestFrame`, `nativeGetRunProgress`
- [x] 4-language UI strings and phase-3 core tests (672 checks total)
- [ ] Phase 3b: real guest-driven framebuffer (NV2A/D3D), audio output, full disc/filesystem devices

## Phase 4 — live session, XID input HLE, guest framebuffer, video settings (implemented)

- [x] `VideoSettings` (`video_settings.hpp/.cpp`): resolution scale `0.5x 240p` / `1x 480p` / `1.5x 720p` / `2.25x 1080p`, widescreen 16:9 output (426×240 / 854×480 / 1280×720 / 1920×1080), renderer choice (GLES 3.0 / Vulkan / GLES 2.0 fallback), frame skip (OFF/Auto/1/2), frame interpolation (OFF by default), filter (Nearest/Bilinear/Sharpen), clamping/normalization, summary text; internal 4:3 buffer capped at 1440×1080 (5.93 MiB) separately from the 1920×1080 (7.91 MiB) output
- [x] `Framebuffer`: guest-output activation flag, `presentGuestBuffer(w×h → framebuffer)` nearest scaling, previous-frame buffer with carry-free 50:50 integer `blendWithPrevious()`, and `copyScaledToFiltered()` with Nearest / fixed-point Bilinear / 3×3 Sharpen using a preallocated scratch buffer
- [x] `RuntimeSession`: incremental `start()` / `step(maxSteps)` / `stop()` over the 64 MiB guest RAM, x86 CPU, and HLE kernel; thread-safe stop; `progress()` / `result()` / `logs()` / `drainNewLogs()`; `runFromReader` kept fully compatible
- [x] Minimal XID + guest framebuffer HLE hooks for test XBEs (ordinals 400 `CairnXidRead`, 401 `CairnFramePresent`, 402 `CairnFramePattern`); these are CAIRNX hooks, not real xboxkrnl exports — real USB XID and NV2A/D3D are still future work
- [x] JNI additions: `nativeStartSessionFd`, `nativeStepSession`, `nativeStopSession`, `nativeGetSessionLog`, `nativeApplyVideoSettings`, `nativeRenderFrame` (existing 8 symbols preserved)
- [x] `PlayerActivity`: live `RuntimeSession` on a background thread (`nativeStartSessionFd` → `nativeStepSession` loop), frame-skip-aware 30 fps render loop with reallocation only on size change, `⚙ Video / Quality settings` quick-menu dialog persisted in `SharedPreferences`, HUD with FPS / resolution preset / STEPS / input, run log console showing live session logs
- [x] Device crash hotfix and safety net: `configureImmersive()` after `setContentView()` (null `mDecor` NPE in `PhoneWindow.getInsetsController()`), `Throwable` error dialog in every player entry point, circular green-ringed quick-menu logo, `WindowInsets` padding for the library header, and `▶ Player preview` demo mode that opens the player without a game file
- [x] 4-language UI strings (EN/KO/ZH/JA) for all video-setting labels and notices
- [x] Core tests expanded to 1075 checks (video settings, guest framebuffer/filters/interpolation, RuntimeSession stepping/stop, XID input, guest framebuffer HLE, status-frame video summary)
- [ ] Phase 4b: NV2A hardware shader pipeline behind the GLES 3.0 / Vulkan / GLES 2.0 renderer options, translated x86 blocks (JIT), shader cache, audio, save states

## Phase 3b — compatibility and performance

- [ ] Implement devices in dependency order based on boot traces
- [ ] Establish a known-good compatibility workload supplied by each contributor
- [ ] Profile CPU, GPU, memory, and thermal behavior before optimization
- [ ] Consider translated CPU blocks and graphics acceleration behind fallbacks

## Not a current promise

Full original Xbox compatibility is a large research effort. No retail game compatibility, speed, or full boot support is claimed. The current APK can inspect, load, and execute an XBE with the phase-2 x86 interpreter and minimal HLE kernel (synthetic/test XBEs halt cleanly), and the phase-4 player runs a live `RuntimeSession` with a 30 fps SurfaceView output loop, a three-layer controller stack (virtual touch pad, physical USB/Bluetooth pads, shared input backend), a guest framebuffer path driven by CAIRNX HLE hooks, and video/quality settings from 0.5x 240p up to 2.25x 1080p (16:9 wide, frame skip, frame interpolation, Nearest/Bilinear/Sharpen filters). Commercial 3D graphics (NV2A/D3D), audio, and storage devices are still future work; the renderer options (GLES 3.0 / Vulkan / GLES 2.0) select a preference only because output still goes through the 32-bit software framebuffer, and real retail games are not expected to boot.
