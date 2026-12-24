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
- [ ] Specify the firmware loading interface without bundling firmware

## Phase 2 — Android shell and APK

- [x] Minimal Android app lifecycle and JNI bridge
- [x] Debug APK build path and device install instructions
- [ ] Controller and touch input abstraction
- [ ] Frame pacing, audio output, and storage picker integration
- [ ] Device profiling on at least one low-end and one mid-range device

## Phase 3 — compatibility and performance

- [ ] Implement devices in dependency order based on boot traces
- [ ] Establish a known-good compatibility workload supplied by each contributor
- [ ] Profile CPU, GPU, memory, and thermal behavior before optimization
- [ ] Consider translated CPU blocks and graphics acceleration behind fallbacks

## Not a current promise

Full original Xbox compatibility is a large research effort. No game compatibility, speed, or boot support is claimed by this scaffold.
