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
- [x] Core tests expanded to 2223 checks (path normalization, nested `.xiso` tree/VFS mount, `T:\`/`U:\` operations and size cap, direct HLE dispatch for every new ordinal, guest x86 integration through `runFromReader` and `RuntimeSession::start()`/`startOwned()`)
- [ ] Phase 6b: real multi-threaded pre-emptive scheduler, directory handles / `NtQueryDirectoryFile`, FATX hard-disk partitions and host-synced saves

## Phase 7 — NV2A 3D first step: PFIFO pushbuffer, PGRAPH/NV097 state and software rasteriser (implemented)

- [x] `Nv2aPgraph` (`include/cairn/nv2a_pgraph.hpp`, `src/nv2a_pgraph.cpp`): PFIFO pushbuffer decoder for NV2A method-0 headers — `method = cmd & 0x1FFC`, `subchannel = (cmd >> 13) & 7`, `count = (cmd >> 18) & 0x7FF`, bit 30 `0x40000000` non-increasing flag (increasing: `count + 1` data words with `method + 4*i`; non-increasing: `count` data words on the same method); malformed lengths (non-increasing count 0, truncated data, 2048-word runaway packet), PFIFO jump/call/return/reserved header forms and out-of-RAM/misaligned/oversized submissions are rejected and counted; safety caps 16384 words (64 KiB) per submission, 8 pending buffers and 65536 decoded commands per buffer
- [x] Basic NV097 (Kelvin) state using the public NV097 method numbers (cross-checked against xemu's `hw/xbox/nv2a/nv2a_regs.h`): `SET_SURFACE_FORMAT` (`0x0208`, colour/zeta/type/log2 W/H recorded), `SET_SURFACE_PITCH` (`0x020C`), `SET_SURFACE_COLOR_OFFSET`/`ZETA_OFFSET` (`0x0210`/`0x0214`, recorded), `SET_SURFACE_CLIP_HORIZONTAL`/`VERTICAL` (`0x0200`/`0x0204`, effective clip), `SET_CONTROL0` (`0x0290`, bit 12 float-Z), `SET_COLOR_MASK` (`0x0358`), `SET_DEPTH_TEST_ENABLE` (`0x030C`), `SET_DEPTH_FUNC` (`0x0354`, GL-style `0x200..0x207`), `SET_DEPTH_MASK` (`0x035C`), `SET_SHADE_MODE` (`0x037C`), `SET_COLOR_CLEAR_VALUE` (`0x1D90`), `SET_ZSTENCIL_CLEAR_VALUE` (`0x1D8C`), `SET_CLEAR_RECT_HORIZONTAL`/`VERTICAL` (`0x1D98`/`0x1D9C`, XMIN/XMAX), `CLEAR_SURFACE` (`0x1D94` — R/G/B/A channel bits + Z bit), `SET_BEGIN_END` (`0x17FC` — POINTS/LINES/LINE_STRIP/TRIANGLES/TRIANGLE_STRIP/TRIANGLE_FAN/QUADS/QUAD_STRIP/POLYGON), inline vertices via `SET_VERTEX_DATA4F_M` (`0x1A00` + attr×0x10, position completes the vertex on w) and `SET_VERTEX_DATA2F_M` (`0x1880`), `SET_TEXCOORD0_2F`/`4F` (`0x1590`/`0x15A0`), texture slot 0 (`SET_TEXTURE_OFFSET`/`FORMAT`/`ADDRESS`/`CONTROL0`/`CONTROL1`/`FILTER`/`IMAGE_RECT` at `0x1B00..0x1B1C`), `SET_OBJECT`/`NO_OPERATION`/`WAIT_FOR_IDLE` and all other methods accepted and ignored
- [x] Lightweight software rasteriser: `clear()` (colour channel mask + Z inside the clear rect, alpha promoted to opaque `0xFF`), `drawTriangle()` (edge functions, both windings, linear or perspective-correct (w≠1) colour/texture interpolation, screen-space linear Z, Z-test with `NEVER`/`LESS`/`EQUAL`/`LEQUAL`/`GREATER`/`NOTEQUAL`/`GEQUAL`/`ALWAYS`, optional depth write, Z16 / Z24S8 / 32-bit float depth quantisation, optional texture-0 multiply), `drawLine()`/`drawPoint()`, effective clip rectangle, 640×480 ARGB surface + float depth array; `presentToFramebuffer()` hands the surface to `Framebuffer::presentGuestBuffer()` so `guestActive` becomes true and the existing `VideoSettings` scale/filter/interpolation chain (0.5x–1080p, 16:9, Nearest/Bilinear/Sharpen) applies automatically
- [x] 2D texture sampling from guest RAM: linear `LU_IMAGE_A8R8G8B8` / `LU_IMAGE_R5G6B5` and Z-order (Morton) swizzled `SZ_A8R8G8B8` / `SZ_R5G6B5`; `mortonIndex2D(x, y, width, height)` implements the NV2A Z-order bit interleave for square and non-square power-of-two textures; Nearest and 4-tap Bilinear sampling (clamped addressing), RGB565 → RGB888 expansion, white-vertex multiply; unsupported formats (DXT, paletted, …), non-power-of-two swizzled sizes, out-of-range offsets and disabled textures fall back to the vertex colour
- [x] NV2A MMIO connection (`include/cairn/nv2a.hpp`, `src/nv2a.cpp`, `runtime.hpp/.cpp`): CAIRNX pushbuffer submission registers `0xFD700010` (guest RAM address, 4-byte aligned), `0xFD700014` (length in 32-bit words) and `0xFD700018` (kick — submits the staged pair to `Nv2aPgraph`); real PFIFO `DMA_PUT`/`DMA_GET` (`0xFD003240`/`0xFD003244`) are stored stubs only (RAMHT channel objects/context switching are not modelled); `RuntimeSession::syncFramebuffer()` decodes and rasterises queued pushbuffers at render time (never per guest step) and presents the 3D surface, falling back to the phase-5 2D `PCRTC_START` flush when no 3D frame exists; `RuntimeSession::pgraph()` exposes state/stats; batch `runFromReader` attaches a local PGRAPH so submissions are accepted without a host framebuffer
- [x] `tools/make_3d_demo_xbe.py` → self-authored 16 KiB `CAIRNX-3D-Demo.xbe`: guest x86 code copies a 232-word pushbuffer and a 4×4 ARGB8888 texture from `.data` into guest RAM (`0x00900000`/`0x00910000`), stages/kicks the NV2A registers (`0xFD700010`/`14`/`18`), prints a DbgPrint line and halts via `HalReturnToFirmware(0)`. The pushbuffer runs `CLEAR_SURFACE` (dark navy `0xFF10203F` + Z=1.0), two overlapping RGB gradient triangles (far z=0.95, near z=0.25 — the near one must hide the far one), a flat CAIRNX-green QUADS quad and a 4×4 NEAREST textured QUADS quad; verified pixel-by-pixel (background, interpolated triangle colour, Z-test occluded pixel and depth values, quad and texel colours) and by full-frame hash (`frameFNV1a=0x35DA22F9`, 131,360 shaded pixels) with the desktop `cairn --run` CLI and a host `RuntimeSession` harness
- [x] Android: `PlayerActivity` video-settings renderer entry now shows device support — `(supported)` / `(not supported)` from `ActivityManager.getDeviceConfigurationInfo().reqGlEsVersion` (GLES 3.0+ ≥ `0x00030000`, GLES 2.0 ≥ `0x00020000`) and `PackageManager.FEATURE_VULKAN_HARDWARE_LEVEL` for Vulkan — while the notice honestly says output still uses the 640×480 software framebuffer; JNI `nativeStatus` updated to phase 7 (all 14 existing JNI symbols preserved); 4-language strings for the new status/notice text (137 keys each, placeholders matched, BMP only)
- [x] Core tests expanded to 2653 checks (PFIFO header decoding incl. malformed lengths and jump/call/return rejection, `CLEAR_SURFACE` colour/depth/per-channel/Z16/Z24S8/Z32F, RGB triangle + NV097 packet QUADS/TRIANGLES/TRIANGLE_STRIP/LINES/POINTS rasterisation, perspective-correct interpolation, clip rects, Z-buffer occlusion + depth functions/mask, Morton 2×2/4×4/8×2 unswizzle, linear/swizzled ARGB8888 and RGB565 texture sampling (Nearest/Bilinear/multiply/fallback), MMIO staging/kick/queue limits, guest x86 `RuntimeSession` pushbuffer submission + render-time `syncFramebuffer()`)
- [ ] Phase 7b: NV2A vertex shader (VP) program execution and register combiner (RC) compiler, guest-RAM surface swizzle/pitch rendering, blending/stencil, texture slots 1–3, DXT/paletted textures, hardware draw calls behind the renderer options, audio output, real multi-threaded pre-emptive scheduler, FATX hard-disk partitions and host-synced saves

## Phase 3b — compatibility and performance

- [ ] Implement devices in dependency order based on boot traces
- [ ] Establish a known-good compatibility workload supplied by each contributor
- [ ] Profile CPU, GPU, memory, and thermal behavior before optimization
- [ ] Consider translated CPU blocks and graphics acceleration behind fallbacks

## Not a current promise

Full original Xbox compatibility is a large research effort. No retail game compatibility, speed, or full boot support is claimed. The current APK can inspect, load, and execute an XBE with the phase-2 x86 interpreter and HLE kernel (synthetic/test XBEs halt cleanly), and the phase-5/6/7 player runs a live `RuntimeSession` with a 30 fps SurfaceView output loop, a three-layer controller stack (virtual touch pad, physical USB/Bluetooth pads, shared input backend), a guest framebuffer path driven by the NV2A 2D `PCRTC_START` MMIO register (plus the CAIRNX XID/frame HLE hooks), the first NV2A 3D path (PFIFO pushbuffer decoder + basic NV097 state + 640×480 software rasteriser with Z-buffer and texture 0, submitted through the CAIRNX MMIO pushbuffer registers and executed at render time), video/quality settings from 0.5x 240p up to 2.25x 1080p (16:9 wide, frame skip, frame interpolation, Nearest/Bilinear/Sharpen filters), and a read-only `.xiso` `D:\` plus in-memory `T:\`/`U:\` virtual file system with real `xboxkrnl` file I/O and timer ordinals. Full NV2A vertex shaders (VP) and register combiners (RC), hardware draw calls, audio, a real pre-emptive multi-threaded scheduler, and the FATX hard-disk storage stack are still future work; the renderer options (GLES 3.0 / Vulkan / GLES 2.0) only show device support and select a preference because output still goes through the 32-bit software framebuffer, and real retail games are not expected to boot.
