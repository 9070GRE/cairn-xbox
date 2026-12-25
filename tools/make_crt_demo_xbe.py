#!/usr/bin/env python3
"""Builds downloads/CAIRNX-CRT-Demo.xbe — a self-authored 16 KiB compatibility XBE.

This is the phase-11 "CRT / homebrew startup" simulation binary. Its guest
x86 code exercises the instruction and kernel-HLE features that real CRT
startup code and nxdk-style homebrew hit first:

  * CLD, REP STOSD, REP MOVSB, REPE CMPSB, REPE SCASB (string engine)
  * IDIV / DIV, SETcc, CMOVcc, BSF / BSR, BT / BTS / BTR / BTC, SHLD / SHRD,
    XCHG, LOOP, LEA with SIB scale/offset
  * minimal x87 FPU: FNINIT, FLD/FSTP m32 and m64, FILD/FISTP m32,
    FMUL/FADD/FADDP, FCOM/FCOMP/FSTSW AX, FLD1/FLDZ/FSTP ST(0) — a 2D dot
    product u.v = 1.5*4.0 + 2.25*2.0 = 10.5 is computed and converted to int
  * phase-11 xboxkrnl ordinals: MmAllocateContiguousMemory,
    MmGetPhysicalAddress, MmQueryAllocationSize, MmIsAddressValid,
    KeGetCurrentIrql, KfRaiseIrql / KfLowerIrql (fastcall), KeQueryInterruptTime,
    KeStallExecutionProcessor, NtQueryVirtualMemory, RtlCompareMemory,
    RtlInitUnicodeString, RtlUnicodeStringToAnsiString, RtlEqualString and the
    XboxHardwareInfo (ordinal 322) DATA export
  * DbgPrint of every result followed by HalReturnToFirmware(0) -> clean halt

It contains no commercial game, BIOS or firmware data.

Usage: python3 tools/make_crt_demo_xbe.py [output.xbe]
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
HEAP_BASE = 0x00020000  # loader: image end 0x14000 rounded up to the 64 KiB heap alignment

TITLE_ID = 0x43525444  # "CRTD"
TITLE = "CAIRNX CRT Demo"

FMT_VA = 0x13000
STR_VA = 0x13100      # 16 bytes "CAIRNX-CRT-FPU16"
UNI_VA = 0x13120      # UTF-16LE "cairn\0" (12 bytes)
ANSI_LOWER_VA = 0x13140
ANSI_UPPER_VA = 0x13150
FLOAT_VA = 0x13160
DOUBLE_VA = 0x13180
SCRATCH = 0x13200

# Scratch cells.
S_DOT_OUT = SCRATCH + 0x00       # f32
S_DOT_INT = SCRATCH + 0x04       # i32
S_INT_OUT = SCRATCH + 0x08       # i32
S_Q_OUT = SCRATCH + 0x10         # f64
S_UNI = SCRATCH + 0x18           # UNICODE_STRING
S_ANSI = SCRATCH + 0x20          # ANSI_STRING (destination)
S_ANSI_CI = SCRATCH + 0x28       # ANSI_STRING "cairn"
S_ANSI_CS = SCRATCH + 0x30       # ANSI_STRING "CAIRN"
S_FCOM = SCRATCH + 0x38
S_FCOMP = SCRATCH + 0x3C
S_PHYS = SCRATCH + 0x40
S_ALLOC = SCRATCH + 0x44
S_IRQL0 = SCRATCH + 0x48
S_IRQL1 = SCRATCH + 0x4C
S_IRQL2 = SCRATCH + 0x50
S_EQ = SCRATCH + 0x54
S_EQS = SCRATCH + 0x58
S_HW = SCRATCH + 0x5C
S_VALID_HEAP = SCRATCH + 0x60
S_VALID_BAD = SCRATCH + 0x64
S_FPU1 = SCRATCH + 0x70
S_INTT1 = SCRATCH + 0x74
S_INTT2 = SCRATCH + 0x78
S_MBI_SIZE = SCRATCH + 0x7C
S_MBI = SCRATCH + 0x100  # MEMORY_BASIC_INFORMATION (28 bytes), kept clear of the scalars
S_IDIVQ = SCRATCH + 0x90
S_IDIVR = SCRATCH + 0x94
S_DIVQ = SCRATCH + 0x98
S_DIVR = SCRATCH + 0x9C
S_SETCC = SCRATCH + 0xA0
S_CMOV = SCRATCH + 0xA4
S_BSF = SCRATCH + 0xA8
S_BSR = SCRATCH + 0xAC
S_BTS = SCRATCH + 0xB0
S_BTFLAG = SCRATCH + 0xB4
S_BTC = SCRATCH + 0xB8
S_SHLD = SCRATCH + 0xBC
S_SHRD = SCRATCH + 0xC0
S_XCHG = SCRATCH + 0xC4
S_LOOP = SCRATCH + 0xC8
S_CMPS = SCRATCH + 0xCC
S_SCAS = SCRATCH + 0xD0
S_CHK = SCRATCH + 0xD4
S_CMP = SCRATCH + 0xD8
S_HEAP = SCRATCH + 0xDC

THUNK_ORDER = [
    ("DbgPrint", 8),
    ("HalReturnToFirmware", 49),
    ("KeGetCurrentIrql", 103),
    ("KeQueryInterruptTime", 125),
    ("KeStallExecutionProcessor", 151),
    ("KfRaiseIrql", 160),
    ("KfLowerIrql", 161),
    ("MmAllocateContiguousMemory", 165),
    ("MmGetPhysicalAddress", 173),
    ("MmIsAddressValid", 174),
    ("MmQueryAllocationSize", 180),
    ("NtQueryVirtualMemory", 217),
    ("RtlCompareMemory", 268),
    ("RtlEqualString", 279),
    ("RtlInitUnicodeString", 290),
    ("RtlUnicodeStringToAnsiString", 308),
    ("XboxHardwareInfo", 322),
]
THUNK_SLOT = {name: index for index, (name, _ordinal) in enumerate(THUNK_ORDER)}

FMT = (
    "CRT demo: phys=0x%08X alloc=%u valid=%u/%u irql=%u/%u/%u cmp=%u "
    "eq=%u/%u hw=%02X dot=0x%08X fcom=%04X/%04X fpu=%08X qh=%08X "
    "dotint=%d intout=%d intt=%u/%u mbi=%u chk=0x%08X\n"
)

FPU_DOT = 10.5
FPU_DOT_DOUBLE = 0.125
CHK_MUL = 0x9E3779B1


def u32(value):
    return value & 0xFFFFFFFF


def f32_bits(value):
    return struct.unpack("<I", struct.pack("<f", value))[0]


def f64_bits(value):
    return struct.unpack("<Q", struct.pack("<d", value))[0]


def simulate_expected():
    """Python reference of every printed value and the final checksum."""
    dot_bits = f32_bits(FPU_DOT)
    q_bits = f64_bits(FPU_DOT_DOUBLE)
    idiv_dividend = -100
    idiv_divisor = 7
    idiv_q = int(idiv_dividend / idiv_divisor)  # C++ truncates toward zero
    idiv_r = idiv_dividend - idiv_q * idiv_divisor
    shld_src = 0x12345678
    shld_other = 0x9ABCDEF7
    shld = u32((shld_src << 4) | (shld_other >> 28))
    shrd = u32((shld >> 4) | (shld_other << 28))
    values = {
        "phys": HEAP_BASE,
        "alloc": 256,
        "valid_heap": 1,
        "valid_bad": 0,
        "irql0": 0,
        "irql1": 1,
        "irql2": 0,
        "cmp": 16,
        "eq": 1,
        "eqs": 0,
        "hw": 0xA1,
        "dot": dot_bits,
        "fcom": 0x0000,
        "fcomp": 0x0100,
        "fpu": f32_bits(1.0),
        "qh": (q_bits >> 32) & 0xFFFFFFFF,
        "dotint": 10,
        "intout": 6,
        "intt1": 10000,
        "intt2": 30000,
        "mbi": 256,
        "idivq": u32(idiv_q),
        "idivr": u32(idiv_r),
        "divq": 14,
        "divr": 2,
        "setcc": 1,
        "cmov": 20,
        "bsf": 21,
        "bsr": 23,
        "bts": 0x20,
        "btflag": 1,
        "btc": 0x20,
        "shld": shld,
        "shrd": shrd,
        "xchg": 0x13572468,
        "loop": 5,
        "cmps": 0,
        "scas": 14,
        "dotout": dot_bits,
        "dotint_mem": 10,
        "intout_mem": 6,
        "q_low": q_bits & 0xFFFFFFFF,
        "q_high": (q_bits >> 32) & 0xFFFFFFFF,
        "fpu_mem": f32_bits(1.0),
    }
    mix_order = [
        "phys", "alloc", "valid_heap", "valid_bad", "irql0", "irql1", "irql2",
        "cmp", "eq", "eqs", "hw", "fcom", "fcomp", "idivq", "idivr", "divq", "divr",
        "setcc", "cmov", "bsf", "bsr", "bts", "btflag", "btc", "shld", "shrd",
        "xchg", "loop", "cmps", "scas", "dotout", "dotint_mem", "intout_mem",
        "q_high", "fpu_mem", "intt1", "intt2", "mbi",
    ]
    chk = 0
    for key in mix_order:
        chk = u32((chk ^ values[key]) * CHK_MUL)
    values["chk"] = chk
    return values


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

    def mov_r32_imm(self, reg, value):
        self.emit([0xB8 + reg])
        self.emit32(value)

    def mov_r32_m32(self, reg, address):
        # 8B /r with mod=0, rm=5 (absolute disp32)
        self.emit([0x8B, (reg << 3) | 0x05])
        self.emit32(address)

    def mov_m32_r32(self, address, reg):
        # 89 /r with mod=0, rm=5 (absolute disp32)
        self.emit([0x89, (reg << 3) | 0x05])
        self.emit32(address)

    def push_imm32(self, value):
        self.emit([0x68])
        self.emit32(value)

    def push_reg(self, reg):
        self.emit([0x50 + reg])

    def call_thunk(self, name):
        slot = THUNK_SLOT[name]
        self.emit([0xFF, 0x15])
        self.emit32(THUNK_VA + slot * 4)

    def add_esp(self, value):
        if value <= 127:
            self.emit([0x83, 0xC4, value])
        else:
            self.emit([0x81, 0xC4])
            self.emit32(value)

    def xor_ebx_m32(self, address):
        # 33 /r with mod=0, rm=5, reg=ebx(3)
        self.emit([0x33, (3 << 3) | 0x05])
        self.emit32(address)

    def fld_m32(self, address):
        self.emit([0xD9, 0x05])
        self.emit32(address)

    def fstp_m32(self, address):
        self.emit([0xD9, 0x1D])
        self.emit32(address)

    def fld_m64(self, address):
        self.emit([0xDD, 0x05])
        self.emit32(address)

    def fstp_m64(self, address):
        self.emit([0xDD, 0x1D])  # DD /3 -> modrm 0x1D (mod=0, rm=5)
        self.emit32(address)


def build_crt_code():
    a = Asm()
    # Kernel thunk slots are called indirectly through their patched entries.

    # --- 1) Allocate a 256-byte heap buffer, REP STOSD, REP MOVSB ---------
    a.emit([0xFC])  # cld
    a.push_imm32(256)
    a.call_thunk("MmAllocateContiguousMemory")  # stdcall, pops 4
    a.emit([0x89, 0xC3])  # mov ebx, eax  (ebx = heap buffer)
    a.mov_m32_r32(S_HEAP, 0)  # keep the heap pointer in scratch (ebx is reused later)
    a.mov_r32_imm(0, 0x11223344)
    a.emit([0x89, 0xDF])  # mov edi, ebx
    a.mov_r32_imm(1, 16)
    a.emit([0xF3, 0xAB])  # rep stosd (64 bytes)
    a.mov_r32_imm(6, STR_VA)  # mov esi, STR_VA
    a.emit([0x89, 0xDF])  # mov edi, ebx
    a.mov_r32_imm(1, 16)
    a.emit([0xF3, 0xA4])  # rep movsb

    # --- 2) RtlCompareMemory(heap, STR_VA, 16) -> 16 ---------------------
    a.push_imm32(16)
    a.push_imm32(STR_VA)
    a.push_reg(3)  # push ebx
    a.call_thunk("RtlCompareMemory")
    a.mov_m32_r32(S_CMP, 0)  # S_CMP = 16

    # --- 3) MmGetPhysicalAddress / MmQueryAllocationSize / MmIsAddressValid
    a.push_reg(3)
    a.call_thunk("MmGetPhysicalAddress")
    a.mov_m32_r32(S_PHYS, 0)
    a.push_reg(3)
    a.call_thunk("MmQueryAllocationSize")
    a.mov_m32_r32(S_ALLOC, 0)
    a.push_reg(3)
    a.call_thunk("MmIsAddressValid")
    a.mov_m32_r32(S_VALID_HEAP, 0)
    a.push_imm32(0xFFFFFFF0)
    a.call_thunk("MmIsAddressValid")
    a.mov_m32_r32(S_VALID_BAD, 0)

    # --- 4) IRQL: KeGetCurrentIrql -> 0; KfRaiseIrql(1) fastcall; ... ---
    a.call_thunk("KeGetCurrentIrql")
    a.mov_m32_r32(S_IRQL0, 0)
    a.mov_r32_imm(1, 1)  # mov ecx, 1 (fastcall argument)
    a.call_thunk("KfRaiseIrql")
    a.call_thunk("KeGetCurrentIrql")
    a.mov_m32_r32(S_IRQL1, 0)
    a.mov_r32_imm(1, 0)
    a.call_thunk("KfLowerIrql")
    a.call_thunk("KeGetCurrentIrql")
    a.mov_m32_r32(S_IRQL2, 0)

    # --- 5) KeQueryInterruptTime / KeStallExecutionProcessor -------------
    a.call_thunk("KeQueryInterruptTime")  # EDX:EAX 64-bit
    a.mov_m32_r32(S_INTT1, 0)
    a.push_imm32(1000)  # 1000 us
    a.call_thunk("KeStallExecutionProcessor")
    a.call_thunk("KeQueryInterruptTime")
    a.mov_m32_r32(S_INTT2, 0)

    # --- 6) NtQueryVirtualMemory(heap, &mbi) -----------------------------
    a.push_imm32(S_MBI)
    a.push_reg(3)
    a.call_thunk("NtQueryVirtualMemory")
    a.mov_r32_m32(0, S_MBI + 12)  # RegionSize field
    a.mov_m32_r32(S_MBI_SIZE, 0)

    # --- 7) Unicode -> ANSI string and RtlEqualString --------------------
    a.push_imm32(UNI_VA)
    a.push_imm32(S_UNI)
    a.call_thunk("RtlInitUnicodeString")
    a.push_imm32(1)  # AllocateDestinationString = TRUE
    a.push_imm32(S_UNI)
    a.push_imm32(S_ANSI)
    a.call_thunk("RtlUnicodeStringToAnsiString")
    # Case-insensitive equal: "cairn" vs "CAIRN" -> 1
    a.push_imm32(1)
    a.push_imm32(S_ANSI_CS)
    a.push_imm32(S_ANSI)
    a.call_thunk("RtlEqualString")
    a.mov_m32_r32(S_EQ, 0)
    # Case-sensitive equal: "cairn" vs "CAIRN" -> 0
    a.push_imm32(0)
    a.push_imm32(S_ANSI_CS)
    a.push_imm32(S_ANSI)
    a.call_thunk("RtlEqualString")
    a.mov_m32_r32(S_EQS, 0)

    # --- 8) XboxHardwareInfo DATA export (ordinal 322) -------------------
    a.mov_r32_m32(0, THUNK_VA + THUNK_SLOT["XboxHardwareInfo"] * 4)
    a.emit([0x0F, 0xB6, 0x50, 0x04])  # movzx edx, byte [eax+4] (GpuRevision)
    a.mov_m32_r32(S_HW, 2)

    # --- 9) Integer instructions: IDIV, DIV, SETcc, CMOVcc ----------------
    a.mov_r32_imm(0, u32(-100))
    a.emit([0x99])  # cdq
    a.mov_r32_imm(1, 7)
    a.emit([0xF7, 0xF9])  # idiv ecx -> eax=-14, edx=-2
    a.mov_m32_r32(S_IDIVQ, 0)
    a.mov_m32_r32(S_IDIVR, 2)
    a.emit([0x31, 0xD2])  # xor edx, edx
    a.mov_r32_imm(0, 100)
    a.mov_r32_imm(1, 7)
    a.emit([0xF7, 0xF1])  # div ecx -> eax=14, edx=2
    a.mov_m32_r32(S_DIVQ, 0)
    a.mov_m32_r32(S_DIVR, 2)
    # SETcc: idiv quotient is negative -> setl dl = 1
    a.mov_r32_m32(1, S_IDIVQ)
    a.emit([0x85, 0xC9])  # test ecx, ecx
    a.emit([0x0F, 0x9C, 0xC2])  # setl dl
    a.emit([0x0F, 0xB6, 0xD2])  # movzx edx, dl
    a.mov_m32_r32(S_SETCC, 2)
    # CMOVcc: cmovl ecx, edx -> ecx = 20
    a.mov_r32_imm(1, 10)
    a.mov_r32_imm(2, 20)
    a.mov_r32_m32(0, S_IDIVQ)
    a.emit([0x85, 0xC0])  # test eax, eax
    a.emit([0x0F, 0x4C, 0xCA])  # cmovl ecx, edx
    a.mov_m32_r32(S_CMOV, 1)

    # --- 10) BSF/BSR, BT group, SHLD/SHRD, XCHG, LOOP -------------------
    a.mov_r32_imm(0, 0x00A00000)
    a.emit([0x0F, 0xBC, 0xC8])  # bsf ecx, eax -> 21
    a.emit([0x0F, 0xBD, 0xD0])  # bsr edx, eax -> 23
    a.mov_m32_r32(S_BSF, 1)
    a.mov_m32_r32(S_BSR, 2)
    a.emit([0x31, 0xC0])  # xor eax, eax
    a.mov_r32_imm(1, 5)
    a.emit([0x0F, 0xAB, 0xC8])  # bts eax, ecx -> 0x20
    a.mov_m32_r32(S_BTS, 0)
    a.emit([0x0F, 0xBA, 0xE0, 0x05])  # bt eax, 5 -> CF=1
    a.emit([0x0F, 0x92, 0xC3])  # setc bl
    a.emit([0x0F, 0xB6, 0xDB])  # movzx ebx, bl
    a.mov_m32_r32(S_BTFLAG, 3)
    a.emit([0x0F, 0xB3, 0xC8])  # btr eax, ecx -> 0
    a.emit([0x0F, 0xBB, 0xC8])  # btc eax, ecx -> 0x20
    a.mov_m32_r32(S_BTC, 0)
    # SHLD/SHRD
    a.mov_r32_imm(0, 0x12345678)
    a.mov_r32_imm(1, 0x9ABCDEF7)
    a.emit([0x0F, 0xA4, 0xC8, 0x04])  # shld eax, ecx, 4
    a.mov_m32_r32(S_SHLD, 0)
    a.mov_r32_m32(0, S_SHLD)
    a.mov_r32_imm(2, 0x9ABCDEF7)  # mov edx, source
    a.mov_r32_imm(1, 4)           # mov ecx, 4 (count for the CL form)
    a.emit([0x0F, 0xAD, 0xD0])  # shrd eax, edx, cl
    a.mov_m32_r32(S_SHRD, 0)
    # XCHG eax, ebx
    a.mov_r32_imm(0, 0x13572468)
    a.mov_r32_imm(3, 0x24681357)
    a.emit([0x93])  # xchg eax, ebx
    a.mov_m32_r32(S_XCHG, 3)
    # LOOP
    a.emit([0x31, 0xC0])  # xor eax, eax
    a.mov_r32_imm(1, 5)
    loop_start = len(a.code)
    a.emit([0x40])  # inc eax
    a.emit([0xE2, 0x00])  # loop loop_start (rel8 patched below)
    rel = loop_start - (len(a.code))
    if not -128 <= rel <= 127:
        raise ValueError("LOOP body out of rel8 range")
    a.code[-1] = rel & 0xFF
    a.mov_m32_r32(S_LOOP, 0)

    # --- 11) REPE CMPSB / REPE SCASB -------------------------------------
    a.mov_r32_m32(6, S_HEAP)  # mov esi, [S_HEAP]
    a.mov_r32_imm(7, STR_VA)
    a.mov_r32_imm(1, 16)
    a.emit([0xF3, 0xA6])  # repe cmpsb (all 16 equal -> ecx=0)
    a.mov_m32_r32(S_CMPS, 1)
    a.mov_r32_imm(7, STR_VA)
    a.mov_r32_imm(0, 0x43)  # mov al, 'C'
    a.mov_r32_imm(1, 16)
    a.emit([0xF3, 0xAE])  # repe scasb (first 'C' matches, next 'A' stops -> ecx=14)
    a.mov_m32_r32(S_SCAS, 1)

    # --- 12) x87 FPU: dot product, conversions, comparisons --------------
    a.emit([0xDB, 0xE3])  # fninit
    a.fld_m32(FLOAT_VA + 0)      # u0 = 1.5
    a.emit([0xD8, 0x0D])         # fmul dword [FLOAT_VA + 8] (v0 = 4.0)
    a.emit32(FLOAT_VA + 8)
    a.fld_m32(FLOAT_VA + 4)      # u1 = 2.25
    a.emit([0xD8, 0x0D])         # fmul dword [FLOAT_VA + 12] (v1 = 2.0)
    a.emit32(FLOAT_VA + 12)
    a.emit([0xDE, 0xC1])         # faddp st(1), st(0) -> 10.5
    a.fstp_m32(S_DOT_OUT)
    a.emit([0xDB, 0x05])         # fild dword [FLOAT_VA + 20] (6)
    a.emit32(FLOAT_VA + 20)
    a.emit([0xDB, 0x1D])         # fistp dword [S_INT_OUT]  (DB /3 = modrm 0x1D)
    a.emit32(S_INT_OUT)
    a.fld_m32(S_DOT_OUT)
    a.emit([0xDB, 0x1D])         # fistp dword [S_DOT_INT] (10.5 -> 10, nearest even)
    a.emit32(S_DOT_INT)
    # FCOM dot (10.5) vs u0 (1.5) -> greater: C3=C2=C0=0
    a.fld_m32(S_DOT_OUT)
    a.emit([0xD8, 0x15])         # fcom dword [FLOAT_VA + 0]
    a.emit32(FLOAT_VA + 0)
    a.emit([0xDF, 0xE0])         # fstsw ax
    a.emit([0x25, 0x00, 0x45, 0x00, 0x00])  # and eax, 0x4700
    a.mov_m32_r32(S_FCOM, 0)
    # FCOMP u0 (1.5) vs v0 (4.0) -> less: C0=1 (0x0100); pops the compare value
    a.fld_m32(FLOAT_VA + 0)
    a.emit([0xD8, 0x1D])         # fcomp dword [FLOAT_VA + 8]
    a.emit32(FLOAT_VA + 8)
    a.emit([0xDF, 0xE0])         # fstsw ax
    a.emit([0x25, 0x00, 0x45, 0x00, 0x00])
    a.mov_m32_r32(S_FCOMP, 0)
    # double precision: 0.5 * 0.25 = 0.125
    a.fld_m64(DOUBLE_VA + 0)
    a.emit([0xDC, 0x0D])         # fmul qword [DOUBLE_VA + 8]
    a.emit32(DOUBLE_VA + 8)
    a.fstp_m64(S_Q_OUT)
    # FLD1 + FLDZ + FADDP = 1.0
    a.emit([0xD9, 0xE8])         # fld1
    a.emit([0xD9, 0xEE])         # fldz
    a.emit([0xDE, 0xC1])         # faddp st(1), st(0) -> 1.0
    a.fstp_m32(S_FPU1)
    a.emit([0xDD, 0xD8])         # fstp st(0) — discard the leftover FCOM value

    # --- 13) Checksum fold: chk = (chk ^ value) * 0x9E3779B1 ------------
    a.emit([0x31, 0xDB])  # xor ebx, ebx
    mix_addresses = [
        S_PHYS, S_ALLOC, S_VALID_HEAP, S_VALID_BAD,
        S_IRQL0, S_IRQL1, S_IRQL2, S_CMP, S_EQ, S_EQS, S_HW, S_FCOM, S_FCOMP,
        S_IDIVQ, S_IDIVR, S_DIVQ, S_DIVR, S_SETCC, S_CMOV,
        S_BSF, S_BSR, S_BTS, S_BTFLAG, S_BTC, S_SHLD, S_SHRD,
        S_XCHG, S_LOOP, S_CMPS, S_SCAS,
        S_DOT_OUT, S_DOT_INT, S_INT_OUT, S_Q_OUT + 4, S_FPU1,
        S_INTT1, S_INTT2, S_MBI_SIZE,
    ]
    for address in mix_addresses:
        a.xor_ebx_m32(address)          # xor ebx, [address]
        a.emit([0x69, 0xDB])            # imul ebx, ebx, 0x9E3779B1
        a.emit32(CHK_MUL)
    a.mov_m32_r32(S_CHK, 3)  # ebx -> S_CHK

    # --- 14) DbgPrint with 22 arguments (cdecl, caller cleans up) --------
    # Push in reverse order.
    a.mov_r32_m32(0, S_CHK)
    a.push_reg(0)
    a.mov_r32_m32(0, S_MBI_SIZE)
    a.push_reg(0)
    a.mov_r32_m32(0, S_INTT2)
    a.push_reg(0)
    a.mov_r32_m32(0, S_INTT1)
    a.push_reg(0)
    a.mov_r32_m32(0, S_INT_OUT)
    a.push_reg(0)
    a.mov_r32_m32(0, S_DOT_INT)
    a.push_reg(0)
    a.mov_r32_m32(0, S_Q_OUT + 4)
    a.push_reg(0)
    a.mov_r32_m32(0, S_FPU1)
    a.push_reg(0)
    a.mov_r32_m32(0, S_FCOMP)
    a.push_reg(0)
    a.mov_r32_m32(0, S_FCOM)
    a.push_reg(0)
    a.mov_r32_m32(0, S_DOT_OUT)
    a.push_reg(0)
    a.mov_r32_m32(0, S_HW)
    a.push_reg(0)
    a.mov_r32_m32(0, S_EQS)
    a.push_reg(0)
    a.mov_r32_m32(0, S_EQ)
    a.push_reg(0)
    a.mov_r32_m32(0, S_CMP)
    a.push_reg(0)
    a.mov_r32_m32(0, S_IRQL2)
    a.push_reg(0)
    a.mov_r32_m32(0, S_IRQL1)
    a.push_reg(0)
    a.mov_r32_m32(0, S_IRQL0)
    a.push_reg(0)
    a.mov_r32_m32(0, S_VALID_BAD)
    a.push_reg(0)
    a.mov_r32_m32(0, S_VALID_HEAP)
    a.push_reg(0)
    a.mov_r32_m32(0, S_ALLOC)
    a.push_reg(0)
    a.mov_r32_m32(0, S_PHYS)
    a.push_reg(0)
    a.push_imm32(FMT_VA)
    a.call_thunk("DbgPrint")
    a.add_esp(23 * 4)  # format + 22 args

    # --- 15) HalReturnToFirmware(0) -> clean "halted" exit --------------
    a.push_imm32(0)
    a.call_thunk("HalReturnToFirmware")
    a.emit([0xF4])  # hlt (unreachable)
    return bytes(a.code)


def build_xbe():
    data = bytearray(0x4000)
    write_u32(data, 0x000, XBE_MAGIC)
    write_u32(data, 0x104, BASE)
    write_u32(data, 0x108, 0x1000)  # size of headers
    write_u32(data, 0x10C, 0x4000)  # size of image
    write_u32(data, 0x110, 0x178)   # size of image header
    write_u32(data, 0x114, 0x60000000)
    write_u32(data, 0x118, BASE + 0x200)
    write_u32(data, 0x11C, 2)       # number of sections
    write_u32(data, 0x120, BASE + 0x400)
    write_u32(data, 0x124, 0)       # init flags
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

    code = build_crt_code()
    if len(code) > 0x2000 - 0x1200:
        raise ValueError(f"CRT demo code too large: {len(code)} bytes")
    data[0x1200:0x1200 + len(code)] = code

    # Kernel thunk table: 5th column zero-terminated.
    for index, (_name, ordinal) in enumerate(THUNK_ORDER):
        write_u32(data, 0x2000 + index * 4, 0x80000000 | ordinal)
    write_u32(data, 0x2000 + len(THUNK_ORDER) * 4, 0)

    # .data section at file offset 0x3000 == VA 0x13000.
    def data_offset(va):
        return 0x3000 + (va - DATA_VA)

    fmt = FMT.encode("ascii") + b"\x00"
    data[data_offset(FMT_VA):data_offset(FMT_VA) + len(fmt)] = fmt
    src = b"CAIRNX-CRT-FPU16"  # exactly 16 bytes
    if len(src) != 16:
        raise ValueError("source string must be 16 bytes")
    data[data_offset(STR_VA):data_offset(STR_VA) + 16] = src
    uni = "cairn".encode("utf-16le") + b"\x00\x00"  # 12 bytes
    data[data_offset(UNI_VA):data_offset(UNI_VA) + len(uni)] = uni
    data[data_offset(ANSI_LOWER_VA):data_offset(ANSI_LOWER_VA) + 6] = b"cairn\x00"
    data[data_offset(ANSI_UPPER_VA):data_offset(ANSI_UPPER_VA) + 6] = b"CAIRN\x00"

    write_u32(data, data_offset(FLOAT_VA + 0), f32_bits(1.5))
    write_u32(data, data_offset(FLOAT_VA + 4), f32_bits(2.25))
    write_u32(data, data_offset(FLOAT_VA + 8), f32_bits(4.0))
    write_u32(data, data_offset(FLOAT_VA + 12), f32_bits(2.0))
    write_u32(data, data_offset(FLOAT_VA + 16), f32_bits(2.0))
    write_u32(data, data_offset(FLOAT_VA + 20), 6)
    struct.pack_into("<Q", data, data_offset(DOUBLE_VA + 0), f64_bits(0.5))
    struct.pack_into("<Q", data, data_offset(DOUBLE_VA + 8), f64_bits(0.25))

    # Static ANSI_STRING descriptors for RtlEqualString: {u16 len, u16 max, u32 buf}.
    def write_ansi_string(va, text_va, length):
        off = data_offset(va)
        write_u16(data, off + 0, length)
        write_u16(data, off + 2, length + 1)
        write_u32(data, off + 4, text_va)

    write_ansi_string(S_ANSI_CI, ANSI_LOWER_VA, 5)
    write_ansi_string(S_ANSI_CS, ANSI_UPPER_VA, 5)
    return bytes(data)


def expected_line():
    v = simulate_expected()
    return (
        f"CRT demo: phys=0x{v['phys']:08X} alloc={v['alloc']} "
        f"valid={v['valid_heap']}/{v['valid_bad']} "
        f"irql={v['irql0']}/{v['irql1']}/{v['irql2']} cmp={v['cmp']} "
        f"eq={v['eq']}/{v['eqs']} hw={v['hw']:02X} dot=0x{v['dot']:08X} "
        f"fcom={v['fcom']:04X}/{v['fcomp']:04X} fpu={v['fpu']:08X} "
        f"qh={v['qh']:08X} dotint={v['dotint']} intout={v['intout']} "
        f"intt={v['intt1']}/{v['intt2']} mbi={v['mbi']} chk=0x{v['chk']:08X}"
    )


def main():
    out_path = sys.argv[1] if len(sys.argv) > 1 else "CAIRNX-CRT-Demo.xbe"
    xbe = build_xbe()
    with open(out_path, "wb") as handle:
        handle.write(xbe)
    print(f"wrote {out_path} ({len(xbe)} bytes)")
    print(f"expected: {expected_line()}")


if __name__ == "__main__":
    main()
