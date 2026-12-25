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

## Phase 5 — NV2A 2D framebuffer MMIO + wide-phone player layout (implemented)

- [x] `Nv2a2D` (`include/cairn/nv2a.hpp`, `src/nv2a.cpp`): minimal original-Xbox NV2A 2D register model inside the 16 MiB physical aperture `0xFD000000..0xFDFFFFFF` — `PCRTC_START` (`0xFD600800`, linear 32-bit XRGB8888/ARGB8888 framebuffer offset in 64 MiB guest RAM, masked with `0x03FFFFFC`, 4-byte aligned, out-of-range offsets rejected), `PCRTC_INTR` (`0xFD600100`) / `PCRTC_INTR_EN` (`0xFD600140`), `PFB_CFG0` (`0xFD100200`), a 256-byte `PRAMDAC` stub window (`0xFD680000..0xFD6800FF`) plus bounded misc stub registers; default 640×480 with optional CAIRNX width/height registers (`0xFD700000` / `0xFD700004`, safe range 16..640 × 16..480)
- [x] `GuestMemory` MMIO bus hook: accesses inside the NV2A aperture are routed to `Nv2a2D` (so `X86Interpreter` and `KernelHle` need no opcode special cases), while the 64 MiB RAM bounds check is unchanged — every other address (including `0x04000000..0xFCFFFFFF` and `0xFE000000..`) still reports `memory_fault`
- [x] `Nv2a2D::flushToFramebuffer(memory, framebuffer)`: render-time (30 fps) copy of the guest framebuffer through `Framebuffer::presentGuestBuffer()` with XRGB8888 → opaque ARGB8888 alpha-`0xFF` correction and nearest scaling; `dirty()` is set by register writes and cleared on flush (no per-step copy)
- [x] `RuntimeSession`: `attachFramebuffer()` wires the NV2A 2D output, `syncFramebuffer()` pulls the latest guest frame at render time, `nv2a()` exposes the device state; the batch `runFromReader` path attaches the same MMIO device (no host framebuffer)
- [x] JNI: `nativeRenderFrame` calls `RuntimeSession::syncFramebuffer()` before picking the guest framebuffer or the status screen, then reuses the existing `VideoSettings` (frame interpolation / Nearest-Bilinear-Sharpen / up to 1080p scaling); all 14 existing JNI symbols preserved
- [x] `VirtualControllerView` + `PlayerActivity` wide-phone layout (20:9 2340×1080 and 16:9 1280×720): LT/RT mid-upper left/right (y 34.5%..43%), L-Stick stacked above D-Pad in the left margin, BLACK/WHITE right-aligned under RT, A/B/X/Y right-bottom diamond, BACK/START bottom-centre capsules (y 90%..96.2%); compact 3-line 10sp HUD capped to the left 21% (top-left 11.2% height), circular green-ring CAIRNX logo capped within the top 12% band; no hitbox overlaps and the central 4:3 key zone (x 22%..78%, y 12%..82%) stays clear (`tools/verify_ui_layout.py`)
- [x] Interactive demo XBE generator `tools/make_nv2a_demo_xbe.py` → self-authored 16 KiB `CAIRNX-NV2A-Demo.xbe`: guest x86 code fills a 640×480 gradient/checkerboard framebuffer at guest RAM `0x00800000` and enables it by writing `PCRTC_START` (plus `PFB_CFG0`, `PCRTC_INTR_EN`, CAIRNX width/height), logs DbgPrint and calls `HalReturnToFirmware(0)`
- [x] Core tests expanded to 1247 checks (NV2A MMIO read/write and partial access, `PCRTC_START` mask/range rejection, alpha correction, custom resolution scaling, interpreter MMIO + memory-fault boundaries, `RuntimeSession` render-time `syncFramebuffer()`)
- [ ] Phase 5b: NV2A 3D PGRAPH shader pipeline, audio, translated x86 blocks, shader cache, save states

## Phase 6 — VFS (`.xiso` `D:\`, `T:\`/`U:\`), kernel file I/O, timers (implemented)

- [x] `VirtualFileSystem` (`include/cairn/vfs.hpp`, `src/vfs.cpp`): Xbox path normalization (`\??\D:\…`, `D:\…`, `d:/…`, `\Device\CdRom0\…` → `D:`, `\??\T:\…`, `\??\U:\…`; case-insensitive; `.`/`..` escapes, invalid characters and unknown drives rejected)
- [x] Read-only `D:\` mounted from the `.xiso` image: `parseXisoTree` walks nested directory tables once into a file index (depth/entry/loop guards, `..` names rejected) with offset/size lookups, and file data is read directly from the image
- [x] In-memory `T:\` (title data) and `U:\` (user saves): read/write/create/truncate/reopen/remove with a 16 MiB per-file cap, implicit directories, case-insensitive keys, and an optional `VfsSaveHook` persistence interface (nothing is written to disk by default)
- [x] Handle table starting at `0x100` (`open`, `read`, `write`, `size`, `position`, `seek`, `close`; 128 handles max)
- [x] Real `xboxkrnl.exe` ordinals (cross-checked against xboxdevwiki and the nxdk `xboxkrnl.exe.def` / `xboxkrnl.h`): `NtCreateFile` (190, 9 args @36), `NtOpenFile` (202, 6 args @24), `NtReadFile` (219, 8 args @32), `NtWriteFile` (236, 8 args @32), `NtQueryInformationFile` (211, 5 args @20 — Basic, Standard, Internal, Ea, Access, Name, Position, Mode, Alignment, EndOfFile, NetworkOpen), `NtClose` (187 @4), `KeQueryPerformanceCounter` (126, 64-bit EDX:EAX), `KeQueryPerformanceFrequency` (127, hardcoded `733333333` Hz stock Xbox value), `KeQuerySystemTime` (128), `KeResetEvent` (138 @4), `KeDelayExecutionThread` (99 @12, non-blocking stub that advances guest time), `RtlMoveMemory` (298 @12), `RtlZeroMemory` (320 @8); `RtlCopyMemory` is only a macro alias for `RtlMoveMemory` in nxdk and is not a separate export
- [x] `RuntimeSession` and `runFromReader` automatically mount the `.xiso` as `D:\` and `T:\`/`U:\` in memory; `RuntimeSession::startOwned()` keeps an owned `ByteReader` alive (Android `FdReader` survives after Java closes the descriptor); `attachVfs()` writes `[VFS]` mount lines and every file call logs a `[FILE]` line into the player log console
- [x] `tools/make_vfs_demo_xiso.py` → self-authored `CAIRNX-VFS-Demo.xiso` (`default.xbe` + `data/hello.txt`): guest x86 code reads `D:\data\hello.txt`, writes/reopens/reads `U:\save.bin`, checks the timer/event/RTL ordinals and halts via `HalReturnToFirmware(0)` — verified with the desktop `cairn --run` CLI and the host `RuntimeSession` harness
- [x] Core tests expanded to 2222 checks (path normalization, nested `.xiso` tree/VFS mount, `T:\`/`U:\` operations and size cap, direct HLE dispatch for every new ordinal, guest x86 integration through `runFromReader` and `RuntimeSession::start()`/`startOwned()`)
- [ ] Phase 6b (next): real multi-threaded pre-emptive scheduler, NV2A 3D PGRAPH shader pipeline, audio output, directory handles / `NtQueryDirectoryFile`, FATX hard-disk partitions and host-synced saves

## Phase 3b — compatibility and performance

- [ ] Implement devices in dependency order based on boot traces
- [ ] Establish a known-good compatibility workload supplied by each contributor
- [ ] Profile CPU, GPU, memory, and thermal behavior before optimization
- [ ] Consider translated CPU blocks and graphics acceleration behind fallbacks

## Not a current promise

Full original Xbox compatibility is a large research effort. No retail game compatibility, speed, or full boot support is claimed. The current APK can inspect, load, and execute an XBE with the phase-2 x86 interpreter and HLE kernel (synthetic/test XBEs halt cleanly), and the phase-5/6 player runs a live `RuntimeSession` with a 30 fps SurfaceView output loop, a three-layer controller stack (virtual touch pad, physical USB/Bluetooth pads, shared input backend), a guest framebuffer path driven by the NV2A 2D `PCRTC_START` MMIO register (plus the CAIRNX XID/frame HLE hooks), video/quality settings from 0.5x 240p up to 2.25x 1080p (16:9 wide, frame skip, frame interpolation, Nearest/Bilinear/Sharpen filters), and a read-only `.xiso` `D:\` plus in-memory `T:\`/`U:\` virtual file system with real `xboxkrnl` file I/O and timer ordinals. Commercial 3D graphics (NV2A PGRAPH/D3D shaders), audio, a real pre-emptive multi-threaded scheduler, and the FATX hard-disk storage stack are still future work; the renderer options (GLES 3.0 / Vulkan / GLES 2.0) select a preference only because output still goes through the 32-bit software framebuffer, and real retail games are not expected to boot.
