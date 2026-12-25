#!/usr/bin/env python3
"""Builds downloads/CAIRNX-3D-Demo.xbe — a self-authored 16 KiB test XBE.

The guest x86 program copies a real NV2A PFIFO pushbuffer and a 4x4 ARGB8888
texture (both embedded in the .data section) into guest RAM, stages the
pushbuffer address/length in the CAIRNX NV2A registers (0xFD700010 /
0xFD700014), kicks it (0xFD700018) so the phase-7 NV2A PGRAPH executes it at
render time, prints a DbgPrint line and halts via HalReturnToFirmware(0).

The pushbuffer uses the public NV097 Kelvin method numbers:
  * CLEAR_SURFACE (colour 0xFF10203F dark navy + Z=1.0) on a 640x480 surface,
  * two overlapping RGB gradient triangles with a Z-buffer test (the near
    triangle at z=0.25 must cover the far one at z=0.95),
  * a flat-colour QUADS quad (CAIRNX green 0xFF22C55E),
  * a texture-mapped QUADS quad using a 4x4 linear A8R8G8B8 texture
    (rounded to 1.0) sampled with NEAREST, multiplied by white vertex colour.

It contains no commercial game, BIOS or firmware data.

Usage: python3 tools/make_3d_demo_xbe.py [output.xbe]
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

PB_ADDR = 0x00900000      # guest RAM pushbuffer destination
TEX_ADDR = 0x00910000     # guest RAM texture destination
PB_SRC_VA = DATA_VA + 0x100   # pushbuffer words inside .data
TEX_SRC_VA = DATA_VA + 0x800  # texture pixels inside .data
BANNER_VA = DATA_VA

# NV2A CAIRNX pushbuffer submission registers (see include/cairn/nv2a.hpp).
NV2A_PUSH_ADDR = 0xFD700010
NV2A_PUSH_LEN = 0xFD700014
NV2A_PUSH_KICK = 0xFD700018

# NV097 Kelvin method numbers (public NV2A definitions, see nv2a_pgraph.hpp).
M_SET_SURFACE_CLIP_HORIZONTAL = 0x0200
M_SET_SURFACE_CLIP_VERTICAL = 0x0204
M_SET_SURFACE_FORMAT = 0x0208
M_SET_SURFACE_PITCH = 0x020C
M_SET_SURFACE_COLOR_OFFSET = 0x0210
M_SET_SURFACE_ZETA_OFFSET = 0x0214
M_SET_CONTROL0 = 0x0290
M_SET_DEPTH_TEST_ENABLE = 0x030C
M_SET_DEPTH_FUNC = 0x0354
M_SET_COLOR_MASK = 0x0358
M_SET_DEPTH_MASK = 0x035C
M_SET_SHADE_MODE = 0x037C
M_SET_BEGIN_END = 0x17FC
M_SET_VERTEX_DATA4F = 0x1A00
M_SET_TEXTURE_OFFSET = 0x1B00
M_SET_TEXTURE_FORMAT = 0x1B04
M_SET_TEXTURE_ADDRESS = 0x1B08
M_SET_TEXTURE_CONTROL0 = 0x1B0C
M_SET_TEXTURE_CONTROL1 = 0x1B10
M_SET_TEXTURE_FILTER = 0x1B14
M_SET_TEXTURE_IMAGE_RECT = 0x1B1C
M_SET_ZSTENCIL_CLEAR_VALUE = 0x1D8C
M_SET_COLOR_CLEAR_VALUE = 0x1D90
M_CLEAR_SURFACE = 0x1D94
M_SET_CLEAR_RECT_HORIZONTAL = 0x1D98
M_SET_CLEAR_RECT_VERTICAL = 0x1D9C
M_NO_OPERATION = 0x0100
M_WAIT_FOR_IDLE = 0x0110

OP_END = 0x00
OP_TRIANGLES = 0x05
OP_QUADS = 0x08

ATTR_POSITION = 0
ATTR_DIFFUSE = 3
ATTR_TEXTURE0 = 9

TITLE_ID = 0x4E563344  # "NV3D"
TITLE = "CAIRNX NV2A 3D Demo"
BANNER = "CAIRNX 3D demo: NV2A pushbuffer CLEAR_SURFACE + Z-tested triangles + textured quad submitted\n"

TEXTURE_SIZE = 4
TEXTURE_PIXELS = [
    0xFFE03030, 0xFF30C050, 0xFF3050E0, 0xFFE0C040,
    0xFF30C0D0, 0xFFD040C0, 0xFFF0F0F0, 0xFF808080,
    0xFFE08030, 0xFF8040D0, 0xFF40A0A0, 0xFF80E040,
    0xFF203060, 0xFFE070A0, 0xFF806040, 0xFF60A0E0,
]


def write_u16(data, offset, value):
    struct.pack_into("<H", data, offset, value & 0xFFFF)


def write_u32(data, offset, value):
    struct.pack_into("<I", data, offset, value & 0xFFFFFFFF)


def f32(value):
    return struct.unpack("<I", struct.pack("<f", float(value)))[0]


def inc(method, values):
    """Increasing-method packet: count field = words - 1, method += 4 per word."""
    if not 1 <= len(values) <= 0x800:
        raise ValueError("increasing packet length out of range")
    header = ((len(values) - 1) << 18) | (method & 0x1FFC)
    return [header] + [v & 0xFFFFFFFF for v in values]


def noninc(method, values):
    """Non-increasing-method packet: count field = words, every word hits method."""
    if not 1 <= len(values) <= 0x7FF:
        raise ValueError("non-increasing packet length out of range")
    header = 0x40000000 | (len(values) << 18) | (method & 0x1FFC)
    return [header] + [v & 0xFFFFFFFF for v in values]


def set1(method, value):
    return inc(method, [value])


def vertex(x, y, z, rgb, uv=None, w=1.0):
    # The NV2A finishes an inline vertex when position's last component is
    # written, so diffuse colour and texcoords are emitted first.
    words = []
    words += inc(M_SET_VERTEX_DATA4F + ATTR_DIFFUSE * 0x10, [f32(rgb[0]), f32(rgb[1]), f32(rgb[2]), f32(1.0)])
    if uv is not None:
        words += inc(M_SET_VERTEX_DATA4F + ATTR_TEXTURE0 * 0x10, [f32(uv[0]), f32(uv[1]), f32(0.0), f32(1.0)])
    words += inc(M_SET_VERTEX_DATA4F + ATTR_POSITION * 0x10, [f32(x), f32(y), f32(z), f32(w)])
    return words


def build_pushbuffer():
    words = []

    # --- surface: 640x480 A8R8G8B8 colour + Z24S8 depth, linear pitch ---
    # NV097_SET_SURFACE_FORMAT stores log2 width/height (a real 640x480 D3D
    # backbuffer uses a 1024x512 power-of-two surface).
    words += set1(M_SET_SURFACE_FORMAT, 0x08 | (0x02 << 4) | (0x01 << 8) | (10 << 16) | (9 << 24))
    words += set1(M_SET_SURFACE_CLIP_HORIZONTAL, 0 | (640 << 16))
    words += set1(M_SET_SURFACE_CLIP_VERTICAL, 0 | (480 << 16))
    words += set1(M_SET_SURFACE_PITCH, 2560 | (640 << 16))
    words += set1(M_SET_SURFACE_COLOR_OFFSET, 0x00800000)
    words += set1(M_SET_SURFACE_ZETA_OFFSET, 0x01000000)
    words += set1(M_SET_CONTROL0, 0)           # fixed-point 24-bit depth
    words += set1(M_SET_COLOR_MASK, 0x01010101)  # R|G|B|A writes on
    words += set1(M_SET_SHADE_MODE, 0x1D01)    # smooth

    # --- clear: dark navy colour + depth = 1.0 ---
    words += set1(M_SET_COLOR_CLEAR_VALUE, 0x0010203F)
    words += set1(M_SET_ZSTENCIL_CLEAR_VALUE, 0xFFFFFF00)
    words += set1(M_SET_CLEAR_RECT_HORIZONTAL, 0 | (639 << 16))
    words += set1(M_SET_CLEAR_RECT_VERTICAL, 0 | (479 << 16))
    words += set1(M_CLEAR_SURFACE, 0xF1)       # R|G|B|A + Z

    # --- depth test: LEQUAL, depth writes on ---
    words += set1(M_SET_DEPTH_TEST_ENABLE, 1)
    words += set1(M_SET_DEPTH_FUNC, 0x0203)
    words += set1(M_SET_DEPTH_MASK, 1)
    words += set1(M_SET_TEXTURE_CONTROL0, 0)   # texture off for the triangles

    # --- far RGB gradient triangle (z = 0.95): red / green / blue corners ---
    words += set1(M_SET_BEGIN_END, OP_TRIANGLES)
    words += vertex(80, 400, 0.95, (1.0, 0.0, 0.0))
    words += vertex(320, 80, 0.95, (0.0, 1.0, 0.0))
    words += vertex(560, 400, 0.95, (0.0, 0.0, 1.0))
    words += set1(M_SET_BEGIN_END, OP_END)

    # --- near triangle (z = 0.25): yellow / magenta / cyan, overlaps the far one ---
    words += set1(M_SET_BEGIN_END, OP_TRIANGLES)
    words += vertex(240, 400, 0.25, (1.0, 1.0, 0.0))
    words += vertex(400, 120, 0.25, (1.0, 0.0, 1.0))
    words += vertex(400, 400, 0.25, (0.0, 1.0, 1.0))
    words += set1(M_SET_BEGIN_END, OP_END)

    # Non-increasing packet (single no-op data word): exercises the other
    # PFIFO header form in the real demo guest submission.
    words += noninc(M_NO_OPERATION, [0])

    # --- flat colour QUADS quad: CAIRNX green 0x22C55E ---
    green = (0x22 / 255.0, 0xC5 / 255.0, 0x5E / 255.0)
    words += set1(M_SET_BEGIN_END, OP_QUADS)
    words += vertex(40, 420, 0.5, green)
    words += vertex(200, 420, 0.5, green)
    words += vertex(200, 460, 0.5, green)
    words += vertex(40, 460, 0.5, green)
    words += set1(M_SET_BEGIN_END, OP_END)

    # --- texture 0: 4x4 linear A8R8G8B8, NEAREST, enabled ---
    words += set1(M_SET_TEXTURE_OFFSET, TEX_ADDR)
    words += set1(M_SET_TEXTURE_FORMAT, (0x12 << 8) | (2 << 4))  # LU_IMAGE_A8R8G8B8, 2D
    words += set1(M_SET_TEXTURE_ADDRESS, 1)
    words += set1(M_SET_TEXTURE_CONTROL1, 0)
    words += set1(M_SET_TEXTURE_FILTER, 0)  # NEAREST (MIN/MAG nibbles 0)
    words += set1(M_SET_TEXTURE_IMAGE_RECT, (TEXTURE_SIZE << 16) | TEXTURE_SIZE)
    words += set1(M_SET_TEXTURE_CONTROL0, 0x40000000)  # ENABLE

    # --- textured QUADS quad: 440..600 x 40..200, white vertices ---
    words += set1(M_SET_BEGIN_END, OP_QUADS)
    words += vertex(440, 40, 0.5, (1.0, 1.0, 1.0), uv=(0.0, 0.0))
    words += vertex(600, 40, 0.5, (1.0, 1.0, 1.0), uv=(1.0, 0.0))
    words += vertex(600, 200, 0.5, (1.0, 1.0, 1.0), uv=(1.0, 1.0))
    words += vertex(440, 200, 0.5, (1.0, 1.0, 1.0), uv=(0.0, 1.0))
    words += set1(M_SET_BEGIN_END, OP_END)
    words += set1(M_SET_TEXTURE_CONTROL0, 0)
    words += set1(M_WAIT_FOR_IDLE, 0)
    return words


class Asm:
    def __init__(self):
        self.code = bytearray()

    def emit(self, raw):
        self.code += bytes(raw)

    def emit32(self, value):
        self.code += struct.pack("<I", value & 0xFFFFFFFF)


def build_demo_code(pb_words):
    a = Asm()

    def mov_reg_imm32(opcode, value):
        a.emit([opcode])
        a.emit32(value)

    def mov_mem32(address, value):
        a.emit([0xC7, 0x05])
        a.emit32(address)
        a.emit32(value)

    # rep movsd: copy the pushbuffer from .data into guest RAM at PB_ADDR.
    mov_reg_imm32(0xBE, PB_SRC_VA)   # mov esi, PB_SRC_VA
    mov_reg_imm32(0xBF, PB_ADDR)     # mov edi, PB_ADDR
    mov_reg_imm32(0xB9, pb_words)    # mov ecx, pb_words
    a.emit([0xFC])                   # cld
    a.emit([0xF3, 0xA5])             # rep movsd

    # rep movsd: copy the 4x4 texture into guest RAM at TEX_ADDR.
    mov_reg_imm32(0xBE, TEX_SRC_VA)  # mov esi, TEX_SRC_VA
    mov_reg_imm32(0xBF, TEX_ADDR)    # mov edi, TEX_ADDR
    mov_reg_imm32(0xB9, TEXTURE_SIZE * TEXTURE_SIZE)
    a.emit([0xF3, 0xA5])             # rep movsd

    # Stage and kick the NV2A PGRAPH pushbuffer (executed at syncFramebuffer).
    mov_mem32(NV2A_PUSH_ADDR, PB_ADDR)
    mov_mem32(NV2A_PUSH_LEN, pb_words)
    mov_mem32(NV2A_PUSH_KICK, 1)

    # DbgPrint(banner) through kernel thunk slot 0 (ordinal 8).
    a.emit([0x68])
    a.emit32(BANNER_VA)
    a.emit([0xFF, 0x15])
    a.emit32(THUNK_VA)
    a.emit([0x83, 0xC4, 0x04])       # add esp, 4

    # HalReturnToFirmware(0) through kernel thunk slot 1 (ordinal 49).
    a.emit([0x6A, 0x00])
    a.emit([0xFF, 0x15])
    a.emit32(THUNK_VA + 4)
    a.emit([0xF4])                   # hlt (unreachable)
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

    pb_words = build_pushbuffer()
    pb_bytes = len(pb_words) * 4
    if 0x100 + pb_bytes > 0x800:
        raise ValueError(f"pushbuffer too large for .data layout: {pb_bytes} bytes")

    code = build_demo_code(len(pb_words))
    if len(code) > 0x2000 - 0x1200:
        raise ValueError(f"demo code too large: {len(code)} bytes")
    data[0x1200:0x1200 + len(code)] = code

    # Kernel thunk table: ordinal 8 (DbgPrint), ordinal 49 (HalReturnToFirmware).
    write_u32(data, 0x2000, 0x80000000 | 8)
    write_u32(data, 0x2004, 0x80000000 | 49)
    write_u32(data, 0x2008, 0)

    # .data section: banner at +0x000, pushbuffer at +0x100, texture at +0x800.
    banner = BANNER.encode("ascii") + b"\x00"
    if len(banner) > 0x100:
        raise ValueError("banner too long")
    data[0x3000:0x3000 + len(banner)] = banner
    for i, word in enumerate(pb_words):
        write_u32(data, 0x3000 + 0x100 + i * 4, word)
    for i, pixel in enumerate(TEXTURE_PIXELS):
        write_u32(data, 0x3000 + 0x800 + i * 4, pixel)
    return bytes(data)


def main():
    out_path = sys.argv[1] if len(sys.argv) > 1 else "CAIRNX-3D-Demo.xbe"
    xbe = build_xbe()
    pb_words = build_pushbuffer()
    with open(out_path, "wb") as handle:
        handle.write(xbe)
    print(f"wrote {out_path} ({len(xbe)} bytes, pushbuffer {len(pb_words)} words = {len(pb_words) * 4} bytes)")


if __name__ == "__main__":
    main()
