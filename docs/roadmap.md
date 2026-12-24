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
- [ ] Phase 3: graphics/SurfaceView frame output, virtual Xbox controller, audio output

## Phase 2b — Android library and APK

- [x] Minimal Android app lifecycle and JNI bridge
- [x] Debug APK build path and device install instructions
- [x] Game file picker and recent-file library screen
- [x] Add game metadata and cover-art support using user-owned data
- [ ] Add controller and touch input abstraction
- [ ] Add frame pacing, audio output, and storage handling
- [ ] Profile at least one low-end and one mid-range Android device

## Phase 3 — compatibility and performance

- [ ] Implement devices in dependency order based on boot traces
- [ ] Establish a known-good compatibility workload supplied by each contributor
- [ ] Profile CPU, GPU, memory, and thermal behavior before optimization
- [ ] Consider translated CPU blocks and graphics acceleration behind fallbacks

## Not a current promise

Full original Xbox compatibility is a large research effort. No retail game compatibility, speed, or full boot support is claimed. The current APK can inspect, load, and execute an XBE with the phase-2 x86 interpreter and minimal HLE kernel (synthetic/test XBEs halt cleanly), but it has no graphics, controller, or audio devices yet.
