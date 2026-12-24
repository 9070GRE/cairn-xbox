# Roadmap

## Phase 0 — project foundation

- [x] Portable CMake project and Android NDK shared-library target
- [x] Checked guest RAM abstraction
- [x] Explicit repository policy for game and firmware files
- [x] Minimal Android activity and APK packaging configuration

## Phase 1 — machine core

- [ ] Define guest CPU state and a small x86 interpreter
- [ ] Add instruction and memory behavior coverage using authored test cases
- [ ] Add deterministic machine stepping and trace output
- [ ] Define disc-image and XBE loading behavior
- [ ] Determine system firmware requirements without bundling firmware

## Phase 2 — Android library and APK

- [x] Minimal Android app lifecycle and JNI bridge
- [x] Debug APK build path and device install instructions
- [x] Game file picker and recent-file library screen
- [ ] Add game metadata and cover-art support using user-owned data
- [ ] Add controller and touch input abstraction
- [ ] Add frame pacing, audio output, and storage handling
- [ ] Profile at least one low-end and one mid-range Android device

## Phase 3 — compatibility and performance

- [ ] Implement devices in dependency order based on boot traces
- [ ] Establish a known-good compatibility workload supplied by each contributor
- [ ] Profile CPU, GPU, memory, and thermal behavior before optimization
- [ ] Consider translated CPU blocks and graphics acceleration behind fallbacks

## Not a current promise

Full original Xbox compatibility is a large research effort. No game compatibility, speed, or boot support is claimed by this scaffold. The current APK can select and remember a game file but cannot execute it yet.
