#!/usr/bin/env python3
"""Builds downloads/CAIRNX-NV2A-Demo.xbe — a self-authored 16 KiB test XBE.

The guest x86 program fills a 640x480 XRGB8888 framebuffer at guest RAM
0x00800000 (vertical red/green gradient + 64x32 checker tiles + green centre
box), writes the NV2A 2D registers (CAIRNX width/height, PFB_CFG0,
PCRTC_INTR_EN and PCRTC_START = 0x00800000), prints a DbgPrint line and calls
HalReturnToFirmware(0). It contains no commercial game, BIOS or firmware data.

Usage: python3 tools/make_nv2a_demo_xbe.py [output.xbe]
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
FB_OFFSET = 0x00800000

NV2A_PFB_CFG0 = 0xFD100200
NV2A_PCRTC_INTR_EN = 0xFD600140
NV2A_PCRTC_START = 0xFD600800
NV2A_CAIRN_WIDTH = 0xFD700000
NV2A_CAIRN_HEIGHT = 0xFD700004

TITLE_ID = 0x4E563244  # "NV2D"
TITLE = "CAIRNX NV2A 2D Demo"
BANNER = "CAIRNX NV2A 2D demo: PCRTC_START=0x00800000 640x480 XRGB8888\n"


def write_u16(data, offset, value):
    struct.pack_into("<H", data, offset, value & 0xFFFF)


def write_u32(data, offset, value):
    struct.pack_into("<I", data, offset, value & 0xFFFFFFFF)


class Asm:
    def __init__(self):
        self.code = bytearray()
        self.labels = {}
        self.fixups = []  # (pos, label, kind)

    def pos(self):
        return len(self.code)

    def label(self, name):
        self.labels[name] = self.pos()

    def emit(self, raw):
        self.code += bytes(raw)

    def emit32(self, value):
        self.code += struct.pack("<I", value & 0xFFFFFFFF)

    def jcc(self, opcode, label):
        self.emit([opcode, 0])
        self.fixups.append((self.pos() - 1, label, "rel8"))

    def link(self):
        for pos, label, _ in self.fixups:
            target = self.labels[label]
            rel = target - (pos + 1)
            if not -128 <= rel <= 127:
                raise ValueError(f"rel8 out of range for {label}: {rel}")
            self.code[pos] = rel & 0xFF
        return bytes(self.code)


def build_demo_code():
    a = Asm()

    # --- fill 640x480 framebuffer at 0x00800000 ---------------------------
    # for y in 0..479:
    #   r = (y * 255) >> 9        (0..239)
    #   g = 255 - r
    #   colA = (r << 16) | (g << 8) | 0x60   (alpha 0 -> NV2A 2D adds 0xFF)
    #   colB = 0x00101A2A
    #   for sx in 0..9: color = ((sx + (y >> 5)) & 1) ? colB : colA
    #                   store 64 pixels with rep stosd
    a.emit([0xBF])
    a.emit32(FB_OFFSET)          # mov edi, 0x00800000
    a.emit([0x31, 0xDB])         # xor ebx, ebx            ; y = 0
    a.label("row_loop")
    a.emit([0x89, 0xD8])         # mov eax, ebx
    a.emit([0x69, 0xC0])
    a.emit32(255)                # imul eax, eax, 255
    a.emit([0xC1, 0xE8, 0x09])   # shr eax, 9              ; r
    a.emit([0x89, 0xC2])         # mov edx, eax
    a.emit([0xC1, 0xE2, 0x10])   # shl edx, 16
    a.emit([0xBE])
    a.emit32(255)                # mov esi, 255
    a.emit([0x29, 0xC6])         # sub esi, eax            ; g = 255 - r
    a.emit([0xC1, 0xE6, 0x08])   # shl esi, 8
    a.emit([0x09, 0xF2])         # or edx, esi
    a.emit([0x81, 0xCA])
    a.emit32(0x60)               # or edx, 0x60            ; colA = 0x00RRGG60
    a.emit([0xBE])
    a.emit32(0x00101A2A)         # mov esi, colB
    a.emit([0x31, 0xED])         # xor ebp, ebp            ; sx = 0
    a.label("seg_loop")
    a.emit([0x89, 0xD0])         # mov eax, edx            ; colA
    a.emit([0x89, 0xD9])         # mov ecx, ebx
    a.emit([0xC1, 0xE9, 0x05])   # shr ecx, 5              ; y >> 5 (32-row blocks)
    a.emit([0x01, 0xE9])         # add ecx, ebp
    a.emit([0x83, 0xE1, 0x01])   # and ecx, 1
    a.jcc(0x74, "use_a")         # jz use_a
    a.emit([0x89, 0xF0])         # mov eax, esi            ; colB
    a.label("use_a")
    a.emit([0xB9])
    a.emit32(64)                 # mov ecx, 64
    a.emit([0xF3, 0xAB])         # rep stosd
    a.emit([0x45])               # inc ebp
    a.emit([0x83, 0xFD, 0x0A])   # cmp ebp, 10
    a.jcc(0x7C, "seg_loop")      # jl seg_loop
    a.emit([0x43])               # inc ebx
    a.emit([0x81, 0xFB])
    a.emit32(480)                # cmp ebx, 480
    a.jcc(0x7C, "row_loop")      # jl row_loop

    # --- green centre box (160x80 at 240,200) + dark inner box -------------
    def box(x, y, w, h, color):
        offset = FB_OFFSET + (y * 640 + x) * 4
        a.emit([0xBF])
        a.emit32(offset)         # mov edi, offset
        a.emit([0xBB])
        a.emit32(h)              # mov ebx, h
        label = f"box_{y}_{x}"
        a.label(label)
        a.emit([0xB8])
        a.emit32(color)          # mov eax, color
        a.emit([0xB9])
        a.emit32(w)              # mov ecx, w
        a.emit([0xF3, 0xAB])     # rep stosd
        a.emit([0x81, 0xC7])
        a.emit32((640 - w) * 4)  # add edi, (640 - w) * 4
        a.emit([0x4B])           # dec ebx
        a.jcc(0x75, label)       # jnz label

    box(240, 200, 160, 80, 0x0022C55E)   # CAIRNX green
    box(272, 224, 96, 32, 0x000B0F1A)    # dark navy core

    # --- NV2A 2D register programming -------------------------------------
    def mov_mem32(address, value):
        a.emit([0xC7, 0x05])
        a.emit32(address)
        a.emit32(value)

    mov_mem32(NV2A_CAIRN_WIDTH, 640)
    mov_mem32(NV2A_CAIRN_HEIGHT, 480)
    mov_mem32(NV2A_PFB_CFG0, 1)
    mov_mem32(NV2A_PCRTC_INTR_EN, 1)
    mov_mem32(NV2A_PCRTC_START, FB_OFFSET)

    # DbgPrint(banner) through kernel thunk slot 0 (ordinal 8).
    a.emit([0x68])
    a.emit32(DATA_VA)
    a.emit([0xFF, 0x15])
    a.emit32(THUNK_VA)
    a.emit([0x83, 0xC4, 0x04])   # add esp, 4

    # HalReturnToFirmware(0) through kernel thunk slot 1 (ordinal 49).
    a.emit([0x6A, 0x00])
    a.emit([0xFF, 0x15])
    a.emit32(THUNK_VA + 4)
    a.emit([0xF4])               # hlt (unreachable)
    return a.link()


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

    # Kernel thunk table: ordinal 8 (DbgPrint), ordinal 49 (HalReturnToFirmware).
    write_u32(data, 0x2000, 0x80000000 | 8)
    write_u32(data, 0x2004, 0x80000000 | 49)
    write_u32(data, 0x2008, 0)

    banner = BANNER.encode("ascii") + b"\x00"
    data[0x3000:0x3000 + len(banner)] = banner
    return bytes(data)


def main():
    out_path = sys.argv[1] if len(sys.argv) > 1 else "CAIRNX-NV2A-Demo.xbe"
    xbe = build_xbe()
    with open(out_path, "wb") as handle:
        handle.write(xbe)
    print(f"wrote {out_path} ({len(xbe)} bytes)")


if __name__ == "__main__":
    main()
