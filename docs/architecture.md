# Architecture

## Current boundary

`cairn_core` owns guest-machine state and stays independent of Android UI code. The Android APK contains a Java activity, a JNI library, and the portable core. The activity presents a game-library screen, lets the user select `.iso`, `.xiso`, or `.xbe` files, and remembers recent selections. It does not load or run game data yet.

## Planned layers

1. **Machine state:** guest RAM, CPU registers, interrupt state, and cycle scheduling.
2. **CPU:** a correctness-first x86 interpreter, followed by an optional translated-block cache after instruction coverage and profiling are established.
3. **Devices:** chipset, timers, storage, audio, and graphics devices behind explicit bus interfaces.
4. **Host services:** Android lifecycle, controller/input, audio output, display, and storage access.

## Low-end Android constraints

- Keep the correctness path portable C++20 and avoid requiring desktop-only APIs in the core.
- Measure on named devices before setting performance targets; budget Android spans very different CPU and GPU generations.
- Make expensive optimizations optional and retain a slower reference path for comparison.
- Treat thermal throttling and memory pressure as first-class profiling cases.
- Add Vulkan or other graphics backends only after a baseline renderer and a device matrix are defined.

## Current implementation

`GuestMemory` owns a fixed-size byte array and exposes bounds-checked reads and writes. The APK's Android activity calls a JNI status method to verify that the native library loads. Neither piece implements CPU execution or game loading. Before boot support, the project must define and document required console system files without bundling them.
