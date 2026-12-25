#!/usr/bin/env python3
"""Builds downloads/CAIRNX-Bench-Demo.xbe — a self-authored 16 KiB benchmark XBE.

The guest x86 program runs a tight integer checksum loop (add / imul / xor /
shl / shr / sub / jnz, 9 instructions per iteration) for BENCH_ITERATIONS
iterations, prints the final 32-bit checksum through DbgPrint and halts
cleanly via HalReturnToFirmware(0). It is the phase-9 measured workload for
comparing the x86 basic-block decode cache OFF vs ON (same binary, same guest
code, identical checksum expected).

It contains no commercial game, BIOS or firmware data.

Usage: python3 tools/make_bench_demo_xbe.py [output.xbe]
"""

import struct
import sys

XBE_MAGIC = 0x48454258  # "XBEH"
ENTRY_KEY_RETAIL = 0xA8FC57AB
THUNK_KEY_RETAIL = 0x5B6D40B6

BASE = 0x00010000
CODE_VA = 0x00011200
THUNK_VA = 0x00012000
DATA_VA = 0x00013000
FMT_VA = DATA_VA

TITLE_ID = 0x42454E43  # "BENC"
TITLE = "CAIRNX Bench Demo"

BENCH_ITERATIONS = 300000
FMT = "CAIRNX bench: checksum=0x%08X iterations=%d\n"


def write_u16(data, offset, value):
    struct.pack_into("<H", data, offset, value & 0xFFFF)


def write_u32(data, offset, value):
    struct.pack_into("<I", data, offset, value & 0xFFFFFFFF)


class Asm:
    def __init__(self):
        self.code = bytearray()

    def emit(self, raw):
        self.code += bytes(raw)

    def emit32(self, value):
        self.code += struct.pack("<I", value & 0xFFFFFFFF)

    def push_imm32(self, value):
        self.emit([0x68])
        self.emit32(value)

    def call_thunk(self, slot):
        # call dword ptr [THUNK_VA + slot * 4]  (FF 15 rel32)
        self.emit([0xFF, 0x15])
        self.emit32(THUNK_VA + slot * 4)


def simulate_checksum(iterations):
    """Python reference of the exact guest loop (32-bit wrap-around)."""
    eax = 0x12345678
    ecx = iterations
    ebx = 0x9E3779B1
    mask = 0xFFFFFFFF
    while True:
        eax = (eax + ecx) & mask
        edx = (eax * 0x045D9F3B) & mask
        eax = (eax ^ edx) & mask
        eax = (eax + ebx) & mask
        eax = (eax << 3) & mask
        edx = (edx >> 5) & mask
        eax = (eax ^ edx) & mask
        ecx = (ecx - 1) & mask
        if ecx == 0:
            break
    return eax


def build_bench_code():
    a = Asm()
    # Kernel thunk slots: 0 = DbgPrint (8), 1 = HalReturnToFirmware (49).

    # mov eax, 0x12345678   (checksum accumulator)
    a.emit([0xB8])
    a.emit32(0x12345678)
    # mov ecx, BENCH_ITERATIONS   (loop counter)
    a.emit([0xB9])
    a.emit32(BENCH_ITERATIONS)
    # mov ebx, 0x9E3779B1   (xor constant)
    a.emit([0xBB])
    a.emit32(0x9E3779B1)

    loop_start = len(a.code)
    a.emit([0x01, 0xC8])              # add eax, ecx
    a.emit([0x69, 0xD0])              # imul edx, eax, 0x045D9F3B
    a.emit32(0x045D9F3B)
    a.emit([0x31, 0xD0])              # xor eax, edx
    a.emit([0x01, 0xD8])              # add eax, ebx
    a.emit([0xC1, 0xE0, 0x03])        # shl eax, 3
    a.emit([0xC1, 0xEA, 0x05])        # shr edx, 5
    a.emit([0x31, 0xD0])              # xor eax, edx
    a.emit([0x83, 0xE9, 0x01])        # sub ecx, 1
    jnz_offset = len(a.code)
    a.emit([0x75, 0x00])              # jnz loop_start (patched below)
    rel = loop_start - (jnz_offset + 2)
    if not -128 <= rel <= 127:
        raise ValueError(f"loop body out of rel8 range: {rel}")
    a.code[jnz_offset + 1] = rel & 0xFF

    # DbgPrint(fmt, checksum, iterations) — variadic cdecl, caller cleans up.
    a.push_imm32(BENCH_ITERATIONS)
    a.emit([0x50])                    # push eax (checksum)
    a.push_imm32(FMT_VA)
    a.call_thunk(0)
    a.emit([0x83, 0xC4, 0x0C])        # add esp, 12

    # HalReturnToFirmware(0) -> clean "halted" exit (stdcall, callee pops).
    a.push_imm32(0)
    a.call_thunk(1)
    a.emit([0xF4])                    # hlt (unreachable)
    return bytes(a.code)


def build_xbe():
    data = bytearray(0x4000)
    write_u32(data, 0x000, XBE_MAGIC)
    write_u32(data, 0x104, BASE)
    write_u32(data, 0x108, 0x1000)   # size of headers
    write_u32(data, 0x10C, 0x4000)   # size of image
    write_u32(data, 0x110, 0x178)    # size of image header
    write_u32(data, 0x114, 0x60000000)
    write_u32(data, 0x118, BASE + 0x200)
    write_u32(data, 0x11C, 2)        # number of sections
    write_u32(data, 0x120, BASE + 0x400)
    write_u32(data, 0x124, 0)        # init flags
    write_u32(data, 0x128, CODE_VA ^ ENTRY_KEY_RETAIL)
    write_u32(data, 0x158, THUNK_VA ^ THUNK_KEY_RETAIL)

    # Certificate at file offset 0x200.
    write_u32(data, 0x200, 0x1D0)
    write_u32(data, 0x204, 0x60000000)
    write_u32(data, 0x208, TITLE_ID)
    for i, ch in enumerate(TITLE[:40]):
        write_u16(data, 0x20C + i * 2, ord(ch))

    # Section names.
    data[0x3E0:0x3E0 + 6] = b".text\x00"
    data[0x3F0:0x3F0 + 6] = b".data\x00"

    # Section table (0x38 bytes per entry).
    def write_section(index, flags, vaddr, vsize, raw, rawsize, name_va):
        off = 0x400 + index * 0x38
        write_u32(data, off + 0x00, flags)
        write_u32(data, off + 0x04, vaddr)
        write_u32(data, off + 0x08, vsize)
        write_u32(data, off + 0x0C, raw)
        write_u32(data, off + 0x10, rawsize)
        write_u32(data, off + 0x14, name_va)

    write_section(0, 0x00000007, 0x00011000, 0x2000, 0x1000, 0x2000, BASE + 0x3E0)
    write_section(1, 0x00000003, 0x00013000, 0x1000, 0x3000, 0x1000, BASE + 0x3F0)

    code = build_bench_code()
    if len(code) > 0x2000 - 0x1200:
        raise ValueError(f"bench code too large: {len(code)} bytes")
    data[0x1200:0x1200 + len(code)] = code

    # Kernel thunk table: DbgPrint (8), HalReturnToFirmware (49).
    write_u32(data, 0x2000, 0x80000000 | 8)
    write_u32(data, 0x2004, 0x80000000 | 49)
    write_u32(data, 0x2008, 0)

    # .data section: format string at +0x000.
    fmt = FMT.encode("ascii") + b"\x00"
    if len(fmt) > 0x1000:
        raise ValueError("format string too long")
    data[0x3000:0x3000 + len(fmt)] = fmt
    return bytes(data)


def main():
    out_path = sys.argv[1] if len(sys.argv) > 1 else "CAIRNX-Bench-Demo.xbe"
    xbe = build_xbe()
    with open(out_path, "wb") as handle:
        handle.write(xbe)
    checksum = simulate_checksum(BENCH_ITERATIONS)
    print(f"wrote {out_path} ({len(xbe)} bytes, {BENCH_ITERATIONS} iterations x 9 instructions, "
          f"expected checksum=0x{checksum:08X})")


if __name__ == "__main__":
    main()
