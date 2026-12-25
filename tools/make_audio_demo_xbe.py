#!/usr/bin/env python3
"""Builds downloads/CAIRNX-Audio-Demo.xbe — a self-authored 16 KiB test XBE.

The guest x86 program plays a short retro melody through the CAIRNX phase-8
audio test hook `CairnAudioTone` (ordinal 404): four notes C5-E5-G5-C6
(523 / 659 / 784 / 1047 Hz, 200 ms each = 38,400 frames at 48 kHz, stereo
16-bit signed PCM — fits in the default 1 second AudioBuffer). It also calls
`CairnFramePattern(0)` (ordinal 402) so the 320x240 colour-bar card is shown
at the same time, prints a DbgPrint banner and halts cleanly via
HalReturnToFirmware(0).

`CairnAudioTone` / `CairnAudioSubmit` (403) / `CairnFramePattern` (402) are
CAIRNX test hooks in an unused ordinal range — NOT real xboxkrnl exports and
not an MCPX APU / AC'97 / DirectSound emulation. The real Xbox audio DSP is
future work.

It contains no commercial game, BIOS or firmware data.

Usage: python3 tools/make_audio_demo_xbe.py [output.xbe]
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
BANNER_VA = DATA_VA

TITLE_ID = 0x41554449  # "AUDI"
TITLE = "CAIRNX Audio Demo"
BANNER = ("CAIRNX audio demo: CairnAudioTone C5-E5-G5-C6 melody (523/659/784/1047 Hz, "
          "200 ms each) + CairnFramePattern colour bars\n")

# Retro 4-note melody: do-mi-sol-high do (C5, E5, G5, C6).
NOTES = [
    (523, 200),
    (659, 200),
    (784, 200),
    (1047, 200),
]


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


def build_demo_code():
    a = Asm()
    # Kernel thunk slots: 0 = DbgPrint (8), 1 = CairnAudioTone (404),
    # 2 = CairnFramePattern (402), 3 = HalReturnToFirmware (49).

    # 4-note melody through CairnAudioTone(freqHz, durationMs). The hook is
    # stdcall, so the callee pops both arguments — no add esp cleanup here.
    for freq, duration_ms in NOTES:
        a.push_imm32(duration_ms)
        a.push_imm32(freq)
        a.call_thunk(1)

    # Show the colour-bar card at the same time: CairnFramePattern(0).
    a.push_imm32(0)
    a.call_thunk(2)

    # DbgPrint(banner) is variadic cdecl: the caller pops the one argument.
    a.push_imm32(BANNER_VA)
    a.call_thunk(0)
    a.emit([0x83, 0xC4, 0x04])  # add esp, 4

    # HalReturnToFirmware(0) -> clean "halted" exit.
    a.push_imm32(0)
    a.call_thunk(3)
    a.emit([0xF4])  # hlt (unreachable)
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

    code = build_demo_code()
    if len(code) > 0x2000 - 0x1200:
        raise ValueError(f"demo code too large: {len(code)} bytes")
    data[0x1200:0x1200 + len(code)] = code

    # Kernel thunk table: DbgPrint (8), CairnAudioTone (404),
    # CairnFramePattern (402), HalReturnToFirmware (49).
    write_u32(data, 0x2000, 0x80000000 | 8)
    write_u32(data, 0x2004, 0x80000000 | 404)
    write_u32(data, 0x2008, 0x80000000 | 402)
    write_u32(data, 0x200C, 0x80000000 | 49)
    write_u32(data, 0x2010, 0)

    # .data section: banner at +0x000.
    banner = BANNER.encode("ascii") + b"\x00"
    if len(banner) > 0x1000:
        raise ValueError("banner too long")
    data[0x3000:0x3000 + len(banner)] = banner
    return bytes(data)


def main():
    out_path = sys.argv[1] if len(sys.argv) > 1 else "CAIRNX-Audio-Demo.xbe"
    xbe = build_xbe()
    with open(out_path, "wb") as handle:
        handle.write(xbe)
    total_ms = sum(ms for _, ms in NOTES)
    print(f"wrote {out_path} ({len(xbe)} bytes, {len(NOTES)} notes, {total_ms} ms = "
          f"{48000 * total_ms // 1000} frames)")


if __name__ == "__main__":
    main()
