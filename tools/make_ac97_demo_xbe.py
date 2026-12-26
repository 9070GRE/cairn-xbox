#!/usr/bin/env python3
"""Builds CAIRNX-AC97-Demo.xbe — a self-authored test XBE (Phase 22).

The guest x86 program uses the REAL AC'97 (MCPX ACI) hardware path only — it
never calls the CAIRNX audio cheat hooks (CairnAudioSubmit 403 / CairnAudioTone
404) and the XBE imports only DbgPrint (ordinal 8) and HalReturnToFirmware (49):

  1. Synthesises 8 real 16-bit stereo PCM buffers (1024 frames each, 4 KiB per
     buffer, 32 KiB total) into guest RAM at 0x00A00000 with an integer
     fixed-point triangle oscillator: left = melody note, right = melody note
     x 3/2 (harmony fifth), 48 kHz. Note table (Hz):
       262 330 392 523 659 523 392 330  (C4 E4 G4 C5 E5 C5 G4 E4)
  2. Builds a real 32-entry AC'97 Buffer Descriptor List in guest RAM at
     0x00A08000: entry i = { physAddr = buffer[i % 8], controlLen =
     2048 samples (1024 stereo frames) | IOC (bit 31) | BUP (bit 30) }.
  3. Writes the AC'97 NAM mixer (0xFEC00000): codec reset (0x00), Master
     Volume 0x02 = 0x0000 (unmute, 0 dB), PCM Out Volume 0x18 = 0x0000
     (unmute, 0 dB), PCM Front DAC Rate 0x2C = 0xBB80 (48000 Hz).
  4. Programs the NABM PCM Out bus-master block (0xFEC00110): BDBAR =
     0x00A08000, LVI = 1, CR = RPBM | LVBIE | IOCE (0x15).
  5. Endless 60 Hz ring loop: reads CIV (0xFEC00114) and PICB (0xFEC00118),
     keeps LVI = (CIV + 1) & 31 so the DMA ring never runs dry, patches a
     640x480 NV2A pushbuffer (8 static bars + a bright active-bar variant for
     CIV & 7 + a pulse-progress bar variant for (2048 - PICB) >> 8), kicks it
     through the CAIRNX NV2A submission registers and writes PCRTC_START
     (flip) so every frame is a completed frame for the Phase-20 frame gate.

Usage: python3 tools/make_ac97_demo_xbe.py [output.xbe]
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
TEXT_SIZE = 0x2000
DATA_RAW_OFF = 0x3000

# Guest RAM layout (all inside the 64 MiB Xbox RAM, clear of the 1 MiB stack).
SCANOUT_ADDR = 0x00800000     # 640x480 XRGB8888 scan-out surface (PCRTC_START)
PB_ADDR = 0x00980000          # NV2A pushbuffer destination (after the scanout)
PCM_BUF_BASE = 0x00A00000     # 8 PCM buffers x 4096 bytes = 32 KiB
BDL_ADDR = 0x00A08000         # 32-entry BDL (32 * 8 = 256 bytes)
PCM_BUFFERS = 8
PCM_FRAMES = 1024             # stereo frames per buffer
PCM_SAMPLES = PCM_FRAMES * 2  # 16-bit samples = 2048 (BDL length field)
PCM_BUFFER_BYTES = PCM_FRAMES * 4
BDL_ENTRIES = 32

# .data section offsets (DATA_VA + offset).
PB_SRC_OFF = 0x0100
VAR_OFF = 0x0C00
INC_TABLE_OFF = 0x1800
BDL_TEMPLATE_OFF = 0x1900
PHASE_SCRATCH_OFF = 0x1A00
BLOCK_WORDS = 44              # one QUADS block: begin/end + 4 vertices

# AC'97 (ACI) MMIO registers (xboxdevwiki ACI / xemu hw/audio/ac97.c).
ACI_NAM = 0xFEC00000
NAM_RESET = ACI_NAM + 0x00
NAM_MASTER_VOLUME = ACI_NAM + 0x02
NAM_PCM_OUT_VOLUME = ACI_NAM + 0x18
NAM_PCM_FRONT_DAC_RATE = ACI_NAM + 0x2C
ACI_NABM = 0xFEC00100
PO_BDBAR = ACI_NABM + 0x10   # PCM Out block at NABM 0x10
PO_CIV = ACI_NABM + 0x14
PO_LVI = ACI_NABM + 0x15
PO_SR = ACI_NABM + 0x16
PO_PICB = ACI_NABM + 0x18
PO_CR = ACI_NABM + 0x1B
AC97_RATE_48000 = 0xBB80
BD_IOC = 1 << 31
BD_BUP = 1 << 30
CR_RPBM = 1 << 0
CR_LVBIE = 1 << 2
CR_IOCE = 1 << 4

# NV2A CAIRNX pushbuffer submission registers (see include/cairn/nv2a.hpp).
NV2A_PUSH_ADDR = 0xFD700010
NV2A_PUSH_LEN = 0xFD700014
NV2A_PUSH_KICK = 0xFD700018
NV2A_PCRTC_START = 0xFD600800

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

BLEND_SRC_ALPHA = 0x0302
BLEND_ONE_MINUS_SRC_ALPHA = 0x0303

TITLE_ID = 0x37394341  # "AC97"
TITLE = "CAIRNX AC97 Demo"
BANNER = ("CAIRNX AC97 Demo: real AC'97 PCM Out bus-master DMA (BDL 32x8, "
          "8-note stereo 48 kHz triangle melody, CIV/PICB NV2A bars)\n")

# Melody (left channel Hz) and harmony (right channel = x3/2, a perfect fifth).
MELODY_HZ = [261.63, 329.63, 392.00, 523.25, 659.25, 523.25, 392.00, 329.63]
HARMONY_RATIO = 1.5
TRIANGLE_AMPLITUDE = 13107  # 0.40 full scale

# Bars: 8 vertical bars, 44 px wide, 24 px apart, centred on 640 px.
BAR_X0 = 60
BAR_STRIDE = 68
BAR_WIDTH = 44
DIM_Y0, DIM_Y1 = 280, 400
ACTIVE_Y0, ACTIVE_Y1 = 140, 400
PULSE_Y0, PULSE_Y1 = 424, 452
PULSE_X0 = 60
PULSE_STEP = 65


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


def bar_x(index):
    x0 = BAR_X0 + index * BAR_STRIDE
    return x0, x0 + BAR_WIDTH


def build_variant_table():
    """16 blocks of 44 words: 8 active-bar variants + 8 pulse-width variants."""
    blocks = []
    for i in range(PCM_BUFFERS):
        x0, x1 = bar_x(i)
        blocks.append(quad_block(x0, ACTIVE_Y0, x1, ACTIVE_Y1, 0.4,
                                 (0.20, 0.95, 0.60), 0.95))
    for level in range(8):
        x1 = PULSE_X0 + (level + 1) * PULSE_STEP
        blocks.append(quad_block(PULSE_X0, PULSE_Y0, x1, PULSE_Y1, 0.4,
                                 (1.00, 0.62, 0.18), 0.95))
    assert len(blocks) == 16
    return blocks


def build_pushbuffer():
    """Returns (template_words, slot_word_offsets)."""
    words = []

    # --- surface: 640x480 A8R8G8B8 colour + Z24S8 depth, linear pitch ---
    words += set1(M_SET_SURFACE_FORMAT, 0x08 | (0x02 << 4) | (0x01 << 8) | (10 << 16) | (9 << 24))
    words += set1(M_SET_SURFACE_CLIP_HORIZONTAL, 0 | (640 << 16))
    words += set1(M_SET_SURFACE_CLIP_VERTICAL, 0 | (480 << 16))
    words += set1(M_SET_SURFACE_PITCH, 2560 | (640 << 16))
    words += set1(M_SET_SURFACE_COLOR_OFFSET, SCANOUT_ADDR)
    words += set1(M_SET_SURFACE_ZETA_OFFSET, 0x01000000)
    words += set1(M_SET_CONTROL0, 0)
    words += set1(M_SET_COLOR_MASK, 0x01010101)
    words += set1(M_SET_SHADE_MODE, 0x1D01)
    words += set1(M_SET_DEPTH_TEST_ENABLE, 0)
    words += set1(M_SET_DEPTH_MASK, 0)
    words += set1(M_SET_BLEND_ENABLE, 0)

    # --- full clear: deep navy ---
    words += set1(M_SET_COLOR_CLEAR_VALUE, 0x00101828)
    words += set1(M_SET_ZSTENCIL_CLEAR_VALUE, 0xFFFFFF00)
    words += set1(M_SET_CLEAR_RECT_HORIZONTAL, 0 | (639 << 16))
    words += set1(M_SET_CLEAR_RECT_VERTICAL, 0 | (479 << 16))
    words += set1(M_CLEAR_SURFACE, 0xF1)  # R|G|B|A + Z

    # --- full-screen gradient background (two triangles, unblended) ---
    words += set1(M_SET_BEGIN_END, OP_TRIANGLES)
    words += vertex(0, 480, 0.0, (0.08, 0.10, 0.42, 1.0))
    words += vertex(0, 0, 0.0, (0.01, 0.01, 0.03, 1.0))
    words += vertex(640, 0, 0.0, (0.01, 0.01, 0.03, 1.0))
    words += set1(M_SET_BEGIN_END, OP_END)
    words += set1(M_SET_BEGIN_END, OP_TRIANGLES)
    words += vertex(0, 480, 0.0, (0.08, 0.10, 0.42, 1.0))
    words += vertex(640, 0, 0.0, (0.01, 0.01, 0.03, 1.0))
    words += vertex(640, 480, 0.0, (0.08, 0.10, 0.42, 1.0))
    words += set1(M_SET_BEGIN_END, OP_END)

    # --- alpha blending on: SRC_ALPHA / ONE_MINUS_SRC_ALPHA ---
    words += set1(M_SET_BLEND_ENABLE, 1)
    words += set1(M_SET_BLEND_FUNC_SFACTOR, BLEND_SRC_ALPHA)
    words += set1(M_SET_BLEND_FUNC_DFACTOR, BLEND_ONE_MINUS_SRC_ALPHA)

    # --- translucent panels: bar field + pulse strip ---
    words += quad_block(28, 92, 612, 412, 0.5, (0.03, 0.05, 0.09), 0.40)
    words += quad_block(48, 416, 592, 460, 0.5, (0.05, 0.07, 0.12), 0.55)

    # --- 8 static dim bars (one per melody note) ---
    for i in range(PCM_BUFFERS):
        x0, x1 = bar_x(i)
        words += quad_block(x0, DIM_Y0, x1, DIM_Y1, 0.6, (0.16, 0.30, 0.62), 0.85)

    # --- 2 dynamic slots: active bar (CIV & 7) + pulse width (PICB level) ---
    slot_offsets = []
    for _ in range(2):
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

    def emit16(self, value):
        self.code += struct.pack("<H", value & 0xFFFF)

    def emit32(self, value):
        self.code += struct.pack("<I", value & 0xFFFFFFFF)

    def label(self, name):
        self.labels[name] = self.pos()

    def jmp(self, name):
        self.emit([0xE9])
        self.fixups.append((self.pos(), name))
        self.emit32(0)

    def jcc(self, cc, name):
        # 0F 8x rel32: 0x82 JB, 0x85 JNZ, 0x86 JBE
        self.emit([0x0F, cc])
        self.fixups.append((self.pos(), name))
        self.emit32(0)

    def finish(self):
        for (at, name) in self.fixups:
            target = self.labels[name]
            rel = target - (at + 4)
            self.code[at:at + 4] = struct.pack("<i", rel)
        return bytes(self.code)


def build_demo_code(pb_words, slot_offsets, var_va, inc_table_va, bdl_template_va,
                    phase_l_va, phase_r_va):
    a = Asm()

    def mov_r32_imm32(opcode, value):
        a.emit([opcode])
        a.emit32(value)

    def mov_eax_m32(address):          # mov eax, [abs]
        a.emit([0xA1])
        a.emit32(address)

    def mov_m32_eax(address):          # mov [abs], eax
        a.emit([0xA3])
        a.emit32(address)

    def mov_m32_imm32(address, value):  # mov dword [abs], imm32
        a.emit([0xC7, 0x05])
        a.emit32(address)
        a.emit32(value)

    def mov_m16_imm16(address, value):  # mov word [abs], imm16
        a.emit([0x66, 0xC7, 0x05])
        a.emit32(address)
        a.emit16(value)

    def mov_m8_imm8(address, value):    # mov byte [abs], imm8
        a.emit([0xC6, 0x05])
        a.emit32(address)
        a.emit([value & 0xFF])

    # --- 1) one-time startup banner: DbgPrint(banner) [ordinal 8, thunk slot 0] ---
    a.emit([0x68])
    a.emit32(DATA_VA)  # banner at .data offset 0
    a.emit([0xFF, 0x15])
    a.emit32(THUNK_VA)
    a.emit([0x83, 0xC4, 0x04])  # add esp, 4

    # --- 2) synthesise 8 PCM buffers (1024 stereo frames each) ---
    # phaseL/phaseR are 32-bit accumulators: top 16 bits = triangle phase.
    mov_m32_imm32(phase_l_va, 0)
    mov_m32_imm32(phase_r_va, 0)
    mov_r32_imm32(0xBE, inc_table_va)   # mov esi, inc table
    mov_r32_imm32(0xBF, PCM_BUF_BASE)   # mov edi, PCM buffer base
    mov_r32_imm32(0xBB, PCM_BUFFERS)    # mov ebx, 8 buffers
    a.emit([0xFC])                      # cld
    a.label("buf_loop")
    mov_r32_imm32(0xB9, PCM_FRAMES)     # mov ecx, 1024 frames
    a.label("frame_loop")

    def triangle_channel(prefix, phase_va, inc_off, store_bytes):
        mov_eax_m32(phase_va)
        if inc_off == 0:
            a.emit([0x03, 0x06])        # add eax, [esi]
        else:
            a.emit([0x03, 0x46, inc_off])  # add eax, [esi + inc_off]
        mov_m32_eax(phase_va)
        a.emit([0xC1, 0xE8, 0x10])      # shr eax, 16  (u = 0..65535)
        a.emit([0x3D])
        a.emit32(32768)                 # cmp eax, 32768
        a.jcc(0x82, prefix + "_low")    # jb low half
        a.emit([0xC1, 0xE0, 0x02])      # shl eax, 2
        mov_r32_imm32(0xBA, 196608)     # mov edx, 196608
        a.emit([0x29, 0xC2])            # sub edx, eax -> 196608 - 4u
        a.emit([0x89, 0xD0])            # mov eax, edx
        a.jmp(prefix + "_scale")
        a.label(prefix + "_low")
        a.emit([0xC1, 0xE0, 0x02])      # shl eax, 2
        a.emit([0x2D])
        a.emit32(65536)                 # sub eax, 65536 -> 4u - 65536
        a.label(prefix + "_scale")
        a.emit([0x69, 0xC0])
        a.emit32(TRIANGLE_AMPLITUDE)    # imul eax, eax, 13107
        a.emit([0xC1, 0xF8, 0x10])      # sar eax, 16
        a.emit(store_bytes)

    triangle_channel("left", phase_l_va, 0, [0x66, 0x89, 0x07])          # mov [edi], ax
    triangle_channel("right", phase_r_va, 4, [0x66, 0x89, 0x47, 0x02])   # mov [edi+2], ax

    a.emit([0x83, 0xC7, 0x04])          # add edi, 4
    a.emit([0x49])                      # dec ecx
    a.jcc(0x85, "frame_loop")           # jnz frame_loop
    a.emit([0x83, 0xC6, 0x08])          # add esi, 8 (next note increment pair)
    a.emit([0x4B])                      # dec ebx
    a.jcc(0x85, "buf_loop")             # jnz buf_loop

    # --- 3) copy the 32-entry BDL template (64 dwords) into guest RAM ---
    mov_r32_imm32(0xBE, bdl_template_va)
    mov_r32_imm32(0xBF, BDL_ADDR)
    mov_r32_imm32(0xB9, BDL_ENTRIES * 2)
    a.emit([0xFC])                      # cld
    a.emit([0xF3, 0xA5])                # rep movsd

    # --- 4) AC'97 NAM mixer: reset, unmute master + PCM Out, 48 kHz ---
    mov_m16_imm16(NAM_RESET, 0x0000)
    mov_m16_imm16(NAM_MASTER_VOLUME, 0x0000)
    mov_m16_imm16(NAM_PCM_OUT_VOLUME, 0x0000)
    mov_m16_imm16(NAM_PCM_FRONT_DAC_RATE, AC97_RATE_48000)

    # --- 5) NABM PCM Out bus master: BDBAR, LVI = 1, CR = RPBM|LVBIE|IOCE ---
    mov_m32_imm32(PO_BDBAR, BDL_ADDR)
    mov_m8_imm8(PO_LVI, 1)
    mov_m8_imm8(PO_CR, CR_RPBM | CR_LVBIE | CR_IOCE)

    # --- 6) endless frame loop: CIV/PICB -> pushbuffer -> kick -> PCRTC flip ---
    a.label("loop")

    # CIV = byte [0xFEC00114] -> eax ; LVI = (CIV + 1) & 31 (keep the ring fed)
    a.emit([0x0F, 0xB6, 0x05])
    a.emit32(PO_CIV)                    # movzx eax, byte [PO_CIV]
    a.emit([0x8D, 0x48, 0x01])          # lea ecx, [eax + 1]
    a.emit([0x83, 0xE1, 0x1F])          # and ecx, 31
    a.emit([0x88, 0x0D])
    a.emit32(PO_LVI)                    # mov [PO_LVI], cl
    # Save CIV in ebp for the variant lookup (rep movsd clobbers eax? no, but keep it clean).
    a.emit([0x89, 0xC5])                # mov ebp, eax

    # copy the pushbuffer template -> PB_ADDR
    mov_r32_imm32(0xBE, DATA_VA + PB_SRC_OFF)
    mov_r32_imm32(0xBF, PB_ADDR)
    mov_r32_imm32(0xB9, pb_words)
    a.emit([0xFC])                      # cld
    a.emit([0xF3, 0xA5])                # rep movsd

    # active bar variant index = CIV & 7
    a.emit([0x89, 0xEA])                # mov edx, ebp
    a.emit([0x83, 0xE2, 0x07])          # and edx, 7
    a.emit([0x69, 0xD2])
    a.emit32(BLOCK_WORDS * 4)           # imul edx, edx, 176
    mov_r32_imm32(0xBE, var_va)         # mov esi, variant table
    a.emit([0x01, 0xD6])                # add esi, edx
    mov_r32_imm32(0xBF, PB_ADDR + slot_offsets[0] * 4)
    mov_r32_imm32(0xB9, BLOCK_WORDS)
    a.emit([0xF3, 0xA5])                # rep movsd

    # pulse level = clamp((2048 - PICB) >> 8, 0, 7)
    a.emit([0x0F, 0xB7, 0x15])
    a.emit32(PO_PICB)                   # movzx edx, word [PO_PICB]
    mov_r32_imm32(0xB9, PCM_SAMPLES)    # mov ecx, 2048
    a.emit([0x29, 0xD1])                # sub ecx, edx
    a.emit([0xC1, 0xE9, 0x08])          # shr ecx, 8
    a.emit([0x83, 0xF9, 0x07])          # cmp ecx, 7
    a.jcc(0x86, "pulse_ok")             # jbe pulse_ok
    mov_r32_imm32(0xB9, 7)              # mov ecx, 7
    a.label("pulse_ok")
    a.emit([0x83, 0xC1, 0x08])          # add ecx, 8 (pulse blocks start at 8)
    a.emit([0x69, 0xC9])
    a.emit32(BLOCK_WORDS * 4)           # imul ecx, ecx, 176
    mov_r32_imm32(0xBE, var_va)
    a.emit([0x01, 0xCE])                # add esi, ecx
    mov_r32_imm32(0xBF, PB_ADDR + slot_offsets[1] * 4)
    mov_r32_imm32(0xB9, BLOCK_WORDS)
    a.emit([0xF3, 0xA5])                # rep movsd

    # kick the pushbuffer and flip PCRTC_START (completed frame boundary)
    mov_m32_imm32(NV2A_PUSH_ADDR, PB_ADDR)
    mov_m32_imm32(NV2A_PUSH_LEN, pb_words)
    mov_m32_imm32(NV2A_PUSH_KICK, 1)
    mov_m32_imm32(NV2A_PCRTC_START, SCANOUT_ADDR)
    a.jmp("loop")
    return a.finish()


def build_bdl_template():
    """32 BDL entries cycling through the 8 PCM buffers (IOC | BUP set)."""
    ctl = (PCM_SAMPLES & 0xFFFF) | BD_IOC | BD_BUP
    words = []
    for i in range(BDL_ENTRIES):
        addr = PCM_BUF_BASE + (i % PCM_BUFFERS) * PCM_BUFFER_BYTES
        words.append(addr)
        words.append(ctl)
    assert len(words) == BDL_ENTRIES * 2
    return words


def build_inc_table():
    """Per-buffer 32-bit phase increments: left = note, right = note x 3/2."""
    scale = (1 << 32) / 48000.0
    words = []
    for hz in MELODY_HZ:
        words.append(int(round(hz * scale)) & 0xFFFFFFFF)
        words.append(int(round(hz * HARMONY_RATIO * scale)) & 0xFFFFFFFF)
    return words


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
    if VAR_OFF + var_bytes > INC_TABLE_OFF:
        raise ValueError("variant table overlaps the increment table")
    if BDL_TEMPLATE_OFF + BDL_ENTRIES * 8 > PHASE_SCRATCH_OFF:
        raise ValueError("BDL template overlaps the phase scratch")

    inc_words = build_inc_table()
    bdl_words = build_bdl_template()

    code = build_demo_code(
        pb_words,
        slot_offsets,
        var_va,
        DATA_VA + INC_TABLE_OFF,
        DATA_VA + BDL_TEMPLATE_OFF,
        DATA_VA + PHASE_SCRATCH_OFF,
        DATA_VA + PHASE_SCRATCH_OFF + 4,
    )
    if len(code) > TEXT_SIZE - (CODE_VA - 0x11000):
        raise ValueError("demo code too large: %d bytes" % len(code))
    data[0x1200:0x1200 + len(code)] = code

    # Kernel thunk table: ordinal 8 (DbgPrint), 49 (HalReturnToFirmware).
    # NO CairnAudioSubmit (403) / CairnAudioTone (404) — zero audio cheat hooks.
    write_u32(data, 0x2000, 0x80000000 | 8)
    write_u32(data, 0x2004, 0x80000000 | 49)
    write_u32(data, 0x2008, 0)

    banner = BANNER.encode("ascii") + b"\x00"
    if len(banner) > PB_SRC_OFF:
        raise ValueError("banner too long: %d" % len(banner))
    base = DATA_RAW_OFF
    data[base:base + len(banner)] = banner
    for i, word in enumerate(pb_word_list):
        write_u32(data, base + PB_SRC_OFF + i * 4, word)
    for i, word in enumerate(var_words):
        write_u32(data, base + VAR_OFF + i * 4, word)
    for i, word in enumerate(inc_words):
        write_u32(data, base + INC_TABLE_OFF + i * 4, word)
    for i, word in enumerate(bdl_words):
        write_u32(data, base + BDL_TEMPLATE_OFF + i * 4, word)
    return bytes(data), pb_words, len(code), slot_offsets


def main():
    out_path = sys.argv[1] if len(sys.argv) > 1 else "CAIRNX-AC97-Demo.xbe"
    xbe, pb_words, code_len, slot_offsets = build_xbe()
    with open(out_path, "wb") as handle:
        handle.write(xbe)
    print("wrote %s (%d bytes, pushbuffer %d words = %d bytes, slots %s, code %d bytes)" % (
        out_path, len(xbe), pb_words, pb_words * 4, slot_offsets, code_len))


if __name__ == "__main__":
    main()
