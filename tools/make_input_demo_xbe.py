#!/usr/bin/env python3
"""Builds CAIRNX-Input-Demo.xbe — a self-authored test XBE (Phase 20).

The guest x86 program is an endless 60 Hz-style frame loop:

  1. CairnXidRead(&state)            (CAIRNX kernel extension ordinal 400)
     reads the live shared Xbox gamepad state written by the Android virtual
     touch pad and the physical USB/Bluetooth pad mapper:
       state[0] buttons bitmask (PadUp..RightStick), state[1] LT, state[2] RT,
       state[3] LX, state[4] LY, state[5] RX, state[6] RY, state[7] connected.
  2. The pushbuffer template is copied from .data into guest RAM and the ten
     dynamic NV2A PGRAPH slots are patched from a pre-built variant table:
       * 8 alpha-blended button indicators (A, B, X, Y, START, BACK, LT, RT):
         dim (alpha 0.15) or lit (alpha 0.95);
       * 9-variant left stuck marker (3x3 stick positions) and 9-variant right
         stick marker, drawn alpha-blended over the gradient.
  3. The pushbuffer is kicked (CAIRNX NV2A submission registers) and
     PCRTC_START is rewritten once per frame — the scanout flip that completes
     the frame for CAIRNX's Phase-20 completed-frame gate.

The pushbuffer uses public NV097 Kelvin methods: CLEAR_SURFACE, two gradient
background TRIANGLES, SET_BLEND_ENABLE / SET_BLEND_FUNC_SFACTOR / DFACTOR
(SRC_ALPHA / ONE_MINUS_SRC_ALPHA) and blended QUADS for the panel and the
dynamic indicators/markers. Everything is self-synthesized: no commercial
game, BIOS or firmware data.

Usage: python3 tools/make_input_demo_xbe.py [output.xbe]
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
DATA_SIZE = 0x3000

PB_ADDR = 0x00900000          # guest RAM pushbuffer destination
STATE_VA = DATA_VA + 0x2800   # 8-word CairnXidRead output buffer
BANNER_VA = DATA_VA
PB_SRC_OFF = 0x0100
VAR_OFF = 0x0B00              # variant table offset inside .data
BLOCK_WORDS = 44              # one QUADS block: begin/end + 4 vertices
TEXT_SIZE = 0x2000
DATA_RAW_OFF = 0x3000

# NV2A CAIRNX pushbuffer submission registers (see include/cairn/nv2a.hpp).
NV2A_PUSH_ADDR = 0xFD700010
NV2A_PUSH_LEN = 0xFD700014
NV2A_PUSH_KICK = 0xFD700018
NV2A_PCRTC_START = 0xFD600800
SCANOUT_ADDR = 0x00800000     # 640x480 XRGB8888 scanout surface (unused pixel-wise by the GPU path)

# NV097 Kelvin method numbers (public NV2A definitions, see nv2a_pgraph.hpp).
M_SET_SURFACE_CLIP_HORIZONTAL = 0x0200
M_SET_SURFACE_CLIP_VERTICAL = 0x0204
M_SET_SURFACE_FORMAT = 0x0208
M_SET_SURFACE_PITCH = 0x020C
M_SET_SURFACE_COLOR_OFFSET = 0x0210
M_SET_SURFACE_ZETA_OFFSET = 0x0214
M_SET_CONTROL0 = 0x0290
M_SET_BLEND_ENABLE = 0x0304
M_SET_DEPTH_TEST_ENABLE = 0x030C
M_SET_BLEND_FUNC_SFACTOR = 0x0344
M_SET_BLEND_FUNC_DFACTOR = 0x0348
M_SET_COLOR_MASK = 0x0358
M_SET_DEPTH_MASK = 0x035C
M_SET_SHADE_MODE = 0x037C
M_SET_BEGIN_END = 0x17FC
M_SET_VERTEX_DATA4F = 0x1A00
M_SET_ZSTENCIL_CLEAR_VALUE = 0x1D8C
M_SET_COLOR_CLEAR_VALUE = 0x1D90
M_CLEAR_SURFACE = 0x1D94
M_SET_CLEAR_RECT_HORIZONTAL = 0x1D98
M_SET_CLEAR_RECT_VERTICAL = 0x1D9C

OP_END = 0x00
OP_TRIANGLES = 0x05
OP_QUADS = 0x08

ATTR_POSITION = 0
ATTR_DIFFUSE = 3

# NV097 blend factor values (GL-style, see nv2a_pgraph.hpp).
BLEND_SRC_ALPHA = 0x0302
BLEND_ONE_MINUS_SRC_ALPHA = 0x0303

# Xbox controller button bits (include/cairn/input.hpp).
PAD_A = 1 << 4
PAD_B = 1 << 5
PAD_X = 1 << 6
PAD_Y = 1 << 7
PAD_START = 1 << 8
PAD_BACK = 1 << 9

TITLE_ID = 0x4E504D49  # "INPM"
TITLE = "CAIRNX Input Demo"
BANNER = ("CAIRNX Input Demo: XID buttons/sticks -> alpha-blended NV2A GPU 3D "
          "frames (CairnXidRead ordinal 400)\n")

# Indicator quads: (label, rgb, x0, x1) in the bottom row (y 420..462).
INDICATORS = [
    ("A", (0.20, 0.90, 0.35), 24, 84),
    ("B", (0.95, 0.25, 0.25), 98, 158),
    ("X", (0.25, 0.50, 0.95), 172, 232),
    ("Y", (0.95, 0.85, 0.20), 246, 306),
    ("START", (0.90, 0.90, 0.90), 320, 380),
    ("BACK", (0.68, 0.68, 0.72), 394, 454),
    ("LT", (0.95, 0.55, 0.20), 468, 528),
    ("RT", (0.20, 0.85, 0.90), 542, 602),
]
IND_Y0, IND_Y1 = 420, 462
IND_DIM_ALPHA = 0.15
IND_LIT_ALPHA = 0.95

# 3x3 stick marker grids: centers [dirX 0..2] x [dirY 0..2].
LEFT_CENTERS_X = (130, 220, 310)
LEFT_CENTERS_Y = (120, 205, 290)
LEFT_HALF = 22
LEFT_RGB = (0.55, 0.95, 1.0)
RIGHT_CENTERS_X = (450, 520, 590)
RIGHT_CENTERS_Y = (120, 205, 290)
RIGHT_HALF = 18
RIGHT_RGB = (1.0, 0.55, 0.85)
MARKER_ALPHA = 0.85


def write_u16(data, offset, value):
    struct.pack_into("<H", data, offset, value & 0xFFFF)


def write_u32(data, offset, value):
    struct.pack_into("<I", data, offset, value & 0xFFFFFFFF)


def f32(value):
    return struct.unpack("<I", struct.pack("<f", float(value)))[0]


def inc(method, values):
    if not 1 <= len(values) <= 0x800:
        raise ValueError("increasing packet length out of range")
    header = ((len(values) - 1) << 18) | (method & 0x1FFC)
    return [header] + [v & 0xFFFFFFFF for v in values]


def set1(method, value):
    return inc(method, [value])


def vertex(x, y, z, rgba):
    words = []
    words += inc(M_SET_VERTEX_DATA4F + ATTR_DIFFUSE * 0x10,
                 [f32(rgba[0]), f32(rgba[1]), f32(rgba[2]), f32(rgba[3])])
    words += inc(M_SET_VERTEX_DATA4F + ATTR_POSITION * 0x10,
                 [f32(x), f32(y), f32(z), f32(1.0)])
    return words


def quad_block(x0, y0, x1, y1, z, rgb, alpha):
    """One self-contained blended QUADS block: 44 words (begin/end included)."""
    words = set1(M_SET_BEGIN_END, OP_QUADS)
    for (x, y) in ((x0, y0), (x1, y0), (x1, y1), (x0, y1)):
        words += vertex(x, y, z, (rgb[0], rgb[1], rgb[2], alpha))
    words += set1(M_SET_BEGIN_END, OP_END)
    assert len(words) == BLOCK_WORDS, (len(words), BLOCK_WORDS)
    return words


def marker_blocks(centers_x, centers_y, half, rgb):
    blocks = []
    for dir_y in range(3):
        for dir_x in range(3):
            cx = centers_x[dir_x]
            cy = centers_y[dir_y]
            blocks.append(quad_block(cx - half, cy - half, cx + half, cy + half,
                                     0.5, rgb, MARKER_ALPHA))
    return blocks


def build_variant_table():
    """34 blocks of 44 words: 16 indicator states + 9 left + 9 right markers."""
    blocks = []
    for (_label, rgb, x0, x1) in INDICATORS:
        blocks.append(quad_block(x0, IND_Y0, x1, IND_Y1, 0.25, rgb, IND_DIM_ALPHA))
        blocks.append(quad_block(x0, IND_Y0, x1, IND_Y1, 0.25, rgb, IND_LIT_ALPHA))
    blocks += marker_blocks(LEFT_CENTERS_X, LEFT_CENTERS_Y, LEFT_HALF, LEFT_RGB)
    blocks += marker_blocks(RIGHT_CENTERS_X, RIGHT_CENTERS_Y, RIGHT_HALF, RIGHT_RGB)
    assert len(blocks) == 34
    return blocks


def build_pushbuffer():
    """Returns (template_words, slot_word_offsets, pb_words_total)."""
    words = []

    # --- surface: 640x480 A8R8G8B8 colour + Z24S8 depth, linear pitch ---
    words += set1(M_SET_SURFACE_FORMAT, 0x08 | (0x02 << 4) | (0x01 << 8) | (10 << 16) | (9 << 24))
    words += set1(M_SET_SURFACE_CLIP_HORIZONTAL, 0 | (640 << 16))
    words += set1(M_SET_SURFACE_CLIP_VERTICAL, 0 | (480 << 16))
    words += set1(M_SET_SURFACE_PITCH, 2560 | (640 << 16))
    words += set1(M_SET_SURFACE_COLOR_OFFSET, 0x00800000)
    words += set1(M_SET_SURFACE_ZETA_OFFSET, 0x01000000)
    words += set1(M_SET_CONTROL0, 0)
    words += set1(M_SET_COLOR_MASK, 0x01010101)
    words += set1(M_SET_SHADE_MODE, 0x1D01)
    words += set1(M_SET_DEPTH_TEST_ENABLE, 0)
    words += set1(M_SET_DEPTH_MASK, 0)
    words += set1(M_SET_BLEND_ENABLE, 0)

    # --- full clear: dark navy ---
    words += set1(M_SET_COLOR_CLEAR_VALUE, 0x00142030)
    words += set1(M_SET_ZSTENCIL_CLEAR_VALUE, 0xFFFFFF00)
    words += set1(M_SET_CLEAR_RECT_HORIZONTAL, 0 | (639 << 16))
    words += set1(M_SET_CLEAR_RECT_VERTICAL, 0 | (479 << 16))
    words += set1(M_CLEAR_SURFACE, 0xF1)  # R|G|B|A + Z

    # --- full-screen gradient background (two triangles, unblended) ---
    words += set1(M_SET_BEGIN_END, OP_TRIANGLES)
    words += vertex(0, 480, 0.0, (0.10, 0.10, 0.60, 1.0))
    words += vertex(0, 0, 0.0, (0.0, 0.0, 0.0, 1.0))
    words += vertex(640, 0, 0.0, (0.0, 0.0, 0.0, 1.0))
    words += set1(M_SET_BEGIN_END, OP_END)
    words += set1(M_SET_BEGIN_END, OP_TRIANGLES)
    words += vertex(0, 480, 0.0, (0.10, 0.10, 0.60, 1.0))
    words += vertex(640, 0, 0.0, (0.0, 0.0, 0.0, 1.0))
    words += vertex(640, 480, 0.0, (0.10, 0.10, 0.60, 1.0))
    words += set1(M_SET_BEGIN_END, OP_END)

    # --- alpha blending on: SRC_ALPHA / ONE_MINUS_SRC_ALPHA ---
    words += set1(M_SET_BLEND_ENABLE, 1)
    words += set1(M_SET_BLEND_FUNC_SFACTOR, BLEND_SRC_ALPHA)
    words += set1(M_SET_BLEND_FUNC_DFACTOR, BLEND_ONE_MINUS_SRC_ALPHA)

    # --- translucent playfield panel over the gradient ---
    words += quad_block(20, 20, 620, 390, 0.5, (0.04, 0.06, 0.10), 0.35)

    # --- 10 dynamic slots: 8 indicators + left marker + right marker ---
    slot_offsets = []
    for _ in range(10):
        slot_offsets.append(len(words))
        words += [0] * BLOCK_WORDS

    return words, slot_offsets


class Asm:
    def __init__(self):
        self.code = bytearray()
        self.labels = {}
        self.fixups = []

    def pos(self):
        return len(self.code)

    def emit(self, raw):
        self.code += bytes(raw)

    def emit32(self, value):
        self.code += struct.pack("<I", value & 0xFFFFFFFF)

    def label(self, name):
        self.labels[name] = self.pos()

    def jmp(self, name):
        self.emit([0xE9])
        self.fixups.append((self.pos(), name))
        self.emit32(0)

    def jcc(self, cc, name):
        # 0F 8x rel32: 0x84 JZ, 0x85 JNZ, 0x8C JL, 0x8D JGE, 0x8E JLE, 0x8F JG
        self.emit([0x0F, cc])
        self.fixups.append((self.pos(), name))
        self.emit32(0)

    def finish(self):
        for (at, name) in self.fixups:
            target = self.labels[name]
            rel = target - (at + 4)
            self.code[at:at + 4] = struct.pack("<i", rel)
        return bytes(self.code)


def block_va(var_va, block_index):
    return var_va + block_index * BLOCK_WORDS * 4


def build_demo_code(pb_words, slot_offsets, var_va):
    a = Asm()
    PB_BYTES = pb_words * 4

    def mov_reg_imm32(opcode, value):
        a.emit([opcode])
        a.emit32(value)

    def mov_mem32(address, value):
        a.emit([0xC7, 0x05])
        a.emit32(address)
        a.emit32(value)

    def copy_block(src_va, dst_va):
        mov_reg_imm32(0xBE, src_va)      # mov esi, src
        mov_reg_imm32(0xBF, dst_va)      # mov edi, dst
        mov_reg_imm32(0xB9, BLOCK_WORDS)  # mov ecx, 44
        a.emit([0xF3, 0xA5])             # rep movsd

    # --- one-time startup banner: DbgPrint(banner) [ordinal 8, thunk slot 0] ---
    a.emit([0x68])
    a.emit32(BANNER_VA)
    a.emit([0xFF, 0x15])
    a.emit32(THUNK_VA)
    a.emit([0x83, 0xC4, 0x04])           # add esp, 4

    a.label("loop")

    # --- 1) CairnXidRead(&state) [ordinal 400, thunk slot 1] (stdcall, 1 arg) ---
    a.emit([0x68])
    a.emit32(STATE_VA)
    a.emit([0xFF, 0x15])
    a.emit32(THUNK_VA + 4)

    # --- 2) copy the pushbuffer template into guest RAM ---
    mov_reg_imm32(0xBE, DATA_VA + PB_SRC_OFF)  # mov esi, template
    mov_reg_imm32(0xBF, PB_ADDR)               # mov edi, PB_ADDR
    mov_reg_imm32(0xB9, pb_words)              # mov ecx, words
    a.emit([0xFC])                             # cld
    a.emit([0xF3, 0xA5])                       # rep movsd

    # --- 3) 8 indicator slots: dim (even block) or lit (odd block) ---
    # mov eax, [STATE_VA] (buttons); LT at +4, RT at +8.
    a.emit([0xA1])
    a.emit32(STATE_VA)
    button_masks = [PAD_A, PAD_B, PAD_X, PAD_Y, PAD_START, PAD_BACK]
    for index, mask in enumerate(button_masks):
        dim_va = block_va(var_va, index * 2)
        lit_va = block_va(var_va, index * 2 + 1)
        dst_va = PB_ADDR + slot_offsets[index] * 4
        a.emit([0xA9])                    # test eax, imm32
        a.emit32(mask)
        a.jcc(0x84, "ind%d_dim" % index)  # jz dim
        mov_reg_imm32(0xBE, lit_va)
        a.jmp("ind%d_copy" % index)
        a.label("ind%d_dim" % index)
        mov_reg_imm32(0xBE, dim_va)
        a.label("ind%d_copy" % index)
        mov_reg_imm32(0xBF, dst_va)
        mov_reg_imm32(0xB9, BLOCK_WORDS)
        a.emit([0xF3, 0xA5])
    # LT (slot 6) and RT (slot 7): lit when the trigger value >= 32.
    for t_index, state_off in ((6, 4), (7, 8)):
        dim_va = block_va(var_va, t_index * 2)
        lit_va = block_va(var_va, t_index * 2 + 1)
        dst_va = PB_ADDR + slot_offsets[t_index] * 4
        a.emit([0x8B, 0x0D])              # mov ecx, [STATE_VA + off]
        a.emit32(STATE_VA + state_off)
        a.emit([0x83, 0xF9, 32])          # cmp ecx, 32
        a.jcc(0x8C, "trig%d_dim" % t_index)  # jl dim
        mov_reg_imm32(0xBE, lit_va)
        a.jmp("trig%d_copy" % t_index)
        a.label("trig%d_dim" % t_index)
        mov_reg_imm32(0xBE, dim_va)
        a.label("trig%d_copy" % t_index)
        mov_reg_imm32(0xBF, dst_va)
        mov_reg_imm32(0xB9, BLOCK_WORDS)
        a.emit([0xF3, 0xA5])

    # --- 4) stick markers: 3x3 variant index = dirY*3 + dirX ---
    # dirX from LX (-x..+x): 0 = left (lx < -9000), 1 = center, 2 = right.
    def emit_stick(prefix, slot_index, lx_off, ly_off, base_block):
        dst_va = PB_ADDR + slot_offsets[slot_index] * 4
        # dirX -> edx
        a.emit([0x8B, 0x0D])
        a.emit32(STATE_VA + lx_off)       # mov ecx, [lx]
        mov_reg_imm32(0xBA, 1)            # mov edx, 1 (center)
        a.emit([0x81, 0xF9])
        a.emit32(9000)                    # cmp ecx, 9000
        a.jcc(0x8C, prefix + "_x_not_right")  # jl
        mov_reg_imm32(0xBA, 2)            # right
        a.jmp(prefix + "_x_done")
        a.label(prefix + "_x_not_right")
        a.emit([0x81, 0xF9])
        a.emit32(0xFFFFDCD8)              # cmp ecx, -9000 (0xFFFFDCD8 = -9000)
        a.jcc(0x8F, prefix + "_x_done")   # jg center
        a.emit([0x31, 0xD2])              # xor edx, edx (left)
        a.label(prefix + "_x_done")
        # dirY -> ebx (ly: up = positive -> 0 = up/top)
        a.emit([0x8B, 0x0D])
        a.emit32(STATE_VA + ly_off)       # mov ecx, [ly]
        mov_reg_imm32(0xBB, 1)            # mov ebx, 1 (center)
        a.emit([0x81, 0xF9])
        a.emit32(9000)                    # cmp ecx, 9000
        a.jcc(0x8C, prefix + "_y_not_up")  # jl
        a.emit([0x31, 0xDB])              # xor ebx, ebx (up)
        a.jmp(prefix + "_y_done")
        a.label(prefix + "_y_not_up")
        a.emit([0x81, 0xF9])
        a.emit32(0xFFFFDCD8)              # cmp ecx, -9000
        a.jcc(0x8F, prefix + "_y_done")   # jg center
        mov_reg_imm32(0xBB, 2)            # down
        a.label(prefix + "_y_done")
        a.emit([0x6B, 0xDB, 3])           # imul ebx, ebx, 3
        a.emit([0x01, 0xD3])              # add ebx, edx (index 0..8)
        a.emit([0x6B, 0xDB, BLOCK_WORDS])  # imul ebx, ebx, 44
        a.emit([0xC1, 0xE3, 2])           # shl ebx, 2 (bytes)
        mov_reg_imm32(0xBE, block_va(var_va, base_block))
        a.emit([0x01, 0xDE])              # add esi, ebx
        mov_reg_imm32(0xBF, dst_va)
        mov_reg_imm32(0xB9, BLOCK_WORDS)
        a.emit([0xF3, 0xA5])

    emit_stick("left", 8, 12, 16, 16)   # LX, LY, blocks 16..24
    emit_stick("right", 9, 20, 24, 25)  # RX, RY, blocks 25..33

    # --- 5) kick the pushbuffer and flip PCRTC_START (completed frame) ---
    mov_mem32(NV2A_PUSH_ADDR, PB_ADDR)
    mov_mem32(NV2A_PUSH_LEN, pb_words)
    mov_mem32(NV2A_PUSH_KICK, 1)
    mov_mem32(NV2A_PCRTC_START, SCANOUT_ADDR)
    a.jmp("loop")
    return a.finish()


def build_xbe():
    data = bytearray(DATA_RAW_OFF + DATA_SIZE)  # headers + .text + .data
    write_u32(data, 0x000, XBE_MAGIC)
    write_u32(data, 0x104, BASE)
    write_u32(data, 0x108, 0x1000)   # size of headers
    write_u32(data, 0x10C, len(data))  # size of image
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

    data[0x3E0:0x3E0 + 6] = b".text\x00"
    data[0x3F0:0x3F0 + 6] = b".data\x00"

    def write_section(index, flags, vaddr, vsize, raw, rawsize, name_va):
        off = 0x400 + index * 0x38
        write_u32(data, off + 0x00, flags)
        write_u32(data, off + 0x04, vaddr)
        write_u32(data, off + 0x08, vsize)
        write_u32(data, off + 0x0C, raw)
        write_u32(data, off + 0x10, rawsize)
        write_u32(data, off + 0x14, name_va)

    write_section(0, 0x00000007, 0x00011000, TEXT_SIZE, 0x1000, TEXT_SIZE, BASE + 0x3E0)
    write_section(1, 0x00000003, DATA_VA, DATA_SIZE, DATA_RAW_OFF, DATA_SIZE, BASE + 0x3F0)

    pb_word_list, slot_offsets = build_pushbuffer()
    pb_words = len(pb_word_list)
    variants = build_variant_table()
    var_va = DATA_VA + VAR_OFF
    var_words = []
    for block in variants:
        var_words += block
    var_bytes = len(var_words) * 4
    if PB_SRC_OFF + pb_words * 4 > VAR_OFF:
        raise ValueError("pushbuffer template overlaps the variant table")
    if VAR_OFF + var_bytes > STATE_VA - DATA_VA:
        raise ValueError("variant table overlaps the state buffer")

    code = build_demo_code(pb_words, slot_offsets, var_va)
    if len(code) > TEXT_SIZE - (CODE_VA - 0x11000):
        raise ValueError("demo code too large: %d bytes" % len(code))
    data[0x1200:0x1200 + len(code)] = code

    # Kernel thunk table: ordinal 8 (DbgPrint), 400 (CairnXidRead), 49 (halt).
    write_u32(data, 0x2000, 0x80000000 | 8)
    write_u32(data, 0x2004, 0x80000000 | 400)
    write_u32(data, 0x2008, 0x80000000 | 49)
    write_u32(data, 0x200C, 0)

    banner = BANNER.encode("ascii") + b"\x00"
    if len(banner) > PB_SRC_OFF:
        raise ValueError("banner too long")
    base = DATA_RAW_OFF
    data[base:base + len(banner)] = banner
    for i, word in enumerate(pb_word_list):
        write_u32(data, base + PB_SRC_OFF + i * 4, word)
    for i, word in enumerate(var_words):
        write_u32(data, base + VAR_OFF + i * 4, word)
    return bytes(data), pb_words, len(code)


def main():
    out_path = sys.argv[1] if len(sys.argv) > 1 else "CAIRNX-Input-Demo.xbe"
    xbe, pb_words, code_len = build_xbe()
    with open(out_path, "wb") as handle:
        handle.write(xbe)
    print("wrote %s (%d bytes, pushbuffer %d words = %d bytes, code %d bytes)" % (
        out_path, len(xbe), pb_words, pb_words * 4, code_len))


if __name__ == "__main__":
    main()
