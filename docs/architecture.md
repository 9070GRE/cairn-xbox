# Architecture

## Current boundary

`cairn_core` owns guest-machine state and stays independent of Android UI code. The Android APK contains a Java activity, a JNI library, and the portable core. The activity presents a dark, PPSSPP-style game library, lets the user select `.iso`, `.xiso`, or `.xbe` files through the Storage Access Framework, and inspects each document through its file descriptor. It does not load or execute game data yet.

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

`GuestMemory` owns a fixed-size byte array and exposes bounds-checked reads and writes. `ByteReader` provides random access with 64-bit offsets; `FdReader` duplicates a caller-owned descriptor and reads with `pread()` so large files never need to be loaded into memory. `parseXbe` validates the `XBEH` header, certificate (Title ID and UTF-16LE title name), section table, and XOR-decoded entry point and kernel thunk addresses. `parseXiso` locates the XDVDFS volume descriptor at known partition offsets, walks the root directory binary-search tree with visited-node and depth/node limits, and parses the embedded `default.xbe`. The APK calls `nativeInspectFd` from a background thread and renders the JSON result as library cards; the desktop CLI exposes the same inspection through `--inspect`. Neither piece implements CPU execution or game booting yet. Before boot support, the project must define and document required console system files without bundling them.
