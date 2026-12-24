# Architecture

## Current boundary

`cairn_core` owns guest-machine state and stays independent of Android UI code. The Android APK contains a Java activity, a JNI library, and the portable core. The activity presents a dark, PPSSPP-style game library, lets the user select `.iso`, `.xiso`, or `.xbe` files through the Storage Access Framework, and inspects each document through its file descriptor. The detail dialog also offers a **▶ Run (Phase 2 HLE)** action that calls `NativeBridge.nativeRunFd` on a background thread and renders the JSON run result (exit reason, steps, EIP/EAX, `DbgPrint`/`[HLE]` logs, error) in a scrollable console dialog. Graphics, controller input, audio, and full disc/filesystem devices are still phase 3 work.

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

`GuestMemory` owns a fixed-size byte array and exposes bounds-checked reads and writes. `ByteReader` provides random access with 64-bit offsets; `FdReader` duplicates a caller-owned descriptor and reads with `pread()` so large files never need to be loaded into memory. `parseXbe` validates the `XBEH` header, certificate (Title ID and UTF-16LE title name), section table, and XOR-decoded entry point and kernel thunk addresses. `parseXiso` locates the XDVDFS volume descriptor at known partition offsets, walks the root directory binary-search tree with visited-node and depth/node limits, and parses the embedded `default.xbe`. The APK calls `nativeInspectFd` from a background thread and renders the JSON result as library cards; the desktop CLI exposes the same inspection through `--inspect`.

Phase 2 adds the execution path. `loadXbeImage` maps headers and sections (rawAddr/rawSize to virtualAddr/virtualSize with zero-filled tails) into guest RAM, validates every range, reads the zero-terminated kernel thunk table (`0x80000000 | ordinal`), patches each slot to a per-ordinal virtual trampoline in `0x03E00000..0x03E10000`, and prepares a 1 MiB stack (`0x03F00000..0x04000000`) with initial ESP `0x03FFFFF0` (16-byte aligned, holding the host return sentinel `0x03EFF000`). The HLE heap uses the space between the loaded image and the trampoline region. `X86Interpreter` executes one 32-bit instruction per step with ModR/M + SIB decoding and reports unimplemented opcodes, memory faults, and stack overflow as data rather than crashing. `KernelHle` dispatches trampoline calls with real stdcall/cdecl stack cleanup, implements the minimal ordinal set (DbgPrint, HalReturnToFirmware, MmAllocateContiguousMemory[Ex], MmFreeContiguousMemory, ExAllocatePool[WithTag], ExFreePool, NtAllocateVirtualMemory, NtFreeVirtualMemory, KeInitializeEvent, KeSetEvent, KeWaitForSingleObject, KeQuerySystemTime, KeTickCount, RtlInitAnsiString), caps collected log lines, and logs `[HLE] unimplemented ordinal <N>` before stopping safely. `runFromReader` wires loader, CPU, HLE, step budget, and JSON/text output; the CLI exposes it as `--run <path> [--max-steps N]` and the APK as `nativeRunFd` plus the run console dialog. Phase 3 still needs display, controller, audio, and storage/devices before retail game boot can be attempted; no console firmware is bundled or required for phase-2 execution.
