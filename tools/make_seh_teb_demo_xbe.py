#!/usr/bin/env python3
"""Builds downloads/CAIRNX-SEH-TEB-Demo.xbe — a self-authored 16 KiB XBE.

This is the phase-12 compatibility binary. Its guest x86 code exercises the
features nxdk/LLVM-style Xbox binaries touch right at CRT startup:

  * FS:[0x00] SEH chain head read/write (moffs 0x64 A1 / 0x64 A3)
  * FS:[0x18] self pointer and FS:[0x04] TLS pointer array (Xbox FS_STRUCTURE;
 * phase 13 corrected this from the phase-12 Windows NT_TIB FS:[0x28] layout)
  * FS:[reg] addressing (0x64 8B 01)
  * CPUID (Pentium III Coppermine style vendor/signature/feature flags)
  * RDTSC (deterministic monotonic EDX:EAX counter)
  * PUSHAD / POPAD
  * minimal SSE: XORPS, MOVSS load/store, ADDSS, MULSS, LDMXCSR, STMXCSR,
    and a 16-byte MOVUPS store of the zeroed XMM0
  * phase-12 xboxkrnl ordinals: KeInitializeDpc, KeInitializeTimerEx,
    KeSetTimer, ObReferenceObjectByHandle, ObfDereferenceObject (fastcall),
    PsCreateSystemThreadEx, RtlAnsiStringToUnicodeString,
    RtlAppendStringToString, RtlFreeAnsiString, RtlSnprintf, plus the existing
    RtlUnicodeStringToAnsiString used to allocate a string for RtlFreeAnsiString
  * DbgPrint of the full result line followed by HalReturnToFirmware(0)
    -> clean "halted" exit

It contains no commercial game, BIOS or firmware data.

Usage: python3 tools/make_seh_teb_demo_xbe.py [output.xbe]
"""

import struct
import sys

XBE_MAGIC = 0x48454258  # "XBEH"
ENTRY_KEY_RETAIL = 0xA8FC57AB
THUNK_KEY_RETAIL = 0x5B6D40B6

BASE = 0x00010000
CODE_VA = 0x00011200
THUNK_VA = 0x00012F00  # tail of .text (after the code, before .data)
DATA_VA = 0x00013000
HEAP_BASE = 0x00020000  # loader: image end 0x14000 rounded up to 64 KiB

TITLE_ID = 0x53454854  # "SEHT"
TITLE = "CAIRNX SEH/TEB Demo"

# .data section layout (VA 0x13000).
FMT_VA = 0x13000
STR_CAIRNX = 0x13100       # ANSI bytes "CAIRNX\0"
STR_CAI = 0x13120          # "CAI\0"
STR_RNX = 0x13140          # "RNX\0"
STR_UNI_SRC = 0x13160      # UTF-16LE "cairn\0" (12 bytes)
FLOAT_A = 0x13180          # 1.5f
FLOAT_B = 0x13184          # 2.5f
FLOAT_C = 0x13188          # 1.25f
MXCSR_IN = 0x13190         # 0x00001F80
FMT_SNPRINTF = 0x131A0     # "CAIRNX %02X\0"
SCRATCH = 0x13200
DPC_OBJ = 0x13400          # KDPC (28 bytes, write-only)
TIMER_OBJ = 0x13440        # KTIMER (40 bytes, write-only)

# SCRATCH scalars (4 bytes each unless noted).
S_SEH = SCRATCH + 0x00
S_SEH2 = SCRATCH + 0x04
S_SELF = SCRATCH + 0x08
S_TLS = SCRATCH + 0x0C
S_TLSX = SCRATCH + 0x10
S_CPUV0 = SCRATCH + 0x14
S_CPUV1 = SCRATCH + 0x18
S_CPUV2 = SCRATCH + 0x1C
S_SIG = SCRATCH + 0x20
S_FEAT = SCRATCH + 0x24
S_TSC1 = SCRATCH + 0x28
S_TSC2 = SCRATCH + 0x2C
S_PUSHAD = SCRATCH + 0x30
S_PUSHAD2 = SCRATCH + 0x34
S_SSE = SCRATCH + 0x38
S_XOR0 = SCRATCH + 0xE0    # 16-byte slot (MOVUPS store)
S_MXOUT = SCRATCH + 0x40
S_TH_HANDLE = SCRATCH + 0x44
S_TH_ID = SCRATCH + 0x48
S_TH_STATUS = SCRATCH + 0x4C
S_UNI_LEN = SCRATCH + 0x50
S_UNI_U0 = SCRATCH + 0x54
S_UNI_U5 = SCRATCH + 0x58
S_APP_FIRST = SCRATCH + 0x5C
S_APP_LAST = SCRATCH + 0x60
S_FREE_FLAG = SCRATCH + 0x64
S_SETTIMER = SCRATCH + 0x68
S_OB_STAT = SCRATCH + 0x6C
S_UNI_DESC = SCRATCH + 0x70      # UNICODE_STRING (8 bytes)
S_ANSI_DESC = SCRATCH + 0x78     # ANSI_STRING destination for append
S_RNX_DESC = SCRATCH + 0x80      # ANSI_STRING source "RNX"
S_FREE_DESC = SCRATCH + 0x88     # ANSI_STRING allocated then freed
SRC_ANSI_DESC = SCRATCH + 0x90   # ANSI_STRING "CAIRNX" (static)
UNI_SRC_DESC = SCRATCH + 0x98    # UNICODE_STRING "cairn" (static)
S_UNIBUF = SCRATCH + 0xA0        # 32-byte caller buffer for UTF-16
S_SNAPBUF = SCRATCH + 0xC0       # 32-byte RtlSnprintf buffer
S_ANSIBUF = SCRATCH + 0x100      # 32-byte buffer for "CAI" + "RNX"

THUNK_ORDER = [
    ("DbgPrint", 8),
    ("HalReturnToFirmware", 49),
    ("KeInitializeDpc", 107),
    ("KeInitializeTimerEx", 113),
    ("KeSetTimer", 149),
    ("ObReferenceObjectByHandle", 246),
    ("ObfDereferenceObject", 250),
    ("PsCreateSystemThreadEx", 255),
    ("RtlAnsiStringToUnicodeString", 260),
    ("RtlAppendStringToString", 261),
    ("RtlFreeAnsiString", 286),
    ("RtlUnicodeStringToAnsiString", 308),
    ("RtlSnprintf", 361),
]
THUNK_SLOT = {name: index for index, (name, _ordinal) in enumerate(THUNK_ORDER)}

FMT = (
    "SEH/TEB demo: seh=%08X->%08X self=%08X tls=%08X tlsx=%08X "
    "cpuid=%08X/%08X/%08X sig=%08X feat=%08X tsc=%08X/%08X "
    "pushad=%08X/%08X sse=%08X xor=%08X mxcsr=%08X th=%X/%08X/%X "
    "unt=%u/%u/%u app=%08X/%X free=%u set=%u ob=%08X snap=%s\n"
)

CPU_VENDOR_EBX = 0x756E6547  # "Genu"
CPU_VENDOR_EDX = 0x49656E69  # "ineI"
CPU_VENDOR_ECX = 0x6C65746E  # "ntel"
CPU_SIGNATURE = 0x00000686   # Pentium III Coppermine (family 6, model 8, stepping 6)
CPU_FEATURES = 0x03008011    # FPU | TSC | CMOV | FXSR | SSE


def u32(value):
    return value & 0xFFFFFFFF


def f32_bits(value):
    return struct.unpack("<I", struct.pack("<f", value))[0]


def simulate_expected():
    """Python reference for every printed value (must match the guest run)."""
    a = f32_bits(1.5)
    b = f32_bits(2.5)
    c = f32_bits(1.25)
    fa = struct.unpack("<f", struct.pack("<I", a))[0]
    fb = struct.unpack("<f", struct.pack("<I", b))[0]
    fc = struct.unpack("<f", struct.pack("<I", c))[0]
    sse = f32_bits(struct.unpack("<f", struct.pack("<f", (fa + fb) * fc))[0])
    return {
        "seh": 0xFFFFFFFF,
        "seh2": 0x0BADF00D,
        "self": 0x03E20000,
        "tls": 0x03E20100,
        "tlsx": 0x0000005A,
        "v0": CPU_VENDOR_EBX,
        "v1": CPU_VENDOR_EDX,
        "v2": CPU_VENDOR_ECX,
        "sig": CPU_SIGNATURE,
        "feat": CPU_FEATURES,
        "tsc1": 0x10000000,
        "tsc2": 0x10001000,
        "pushad": 0x12345678,
        "pushad2": 0xA1B2C3D4,
        "sse": sse,
        "xor0": 0,
        "mxcsr": 0x00001F80,
        "th_status": 0,
        # Phase 13: real cooperative thread object. Heap base 0x20000:
        # stack 0x20000..0x24000, KTHREAD 0x24000, TLS block 0x24180, TLS
        # pointer array 0x241B0, TEB at 0x25000 (4 KiB aligned). The 8-byte
        # handle object reuses the alignment gap at 0x241C0.
        "th_handle": 0x000241C0,
        "th_id": 0x108,
        "uni_len": 12,
        "uni_u0": 0x43,
        "uni_u5": 0x58,
        "app_first": 0x52494143,  # "CAIR"
        "app_last": 0x584E,       # "NX"
        "free": 0,
        "set": 0,
        "ob": 0xC0000005,         # STATUS_ACCESS_VIOLATION (thread handle, NULL out ptr)
        "snap": "CAIRNX 5A",
    }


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

    def movzx_r32_m16(self, reg, address):
        self.emit([0x0F, 0xB7, (reg << 3) | 0x05])
        self.emit32(address)

    def movzx_r32_m8(self, reg, address):
        self.emit([0x0F, 0xB6, (reg << 3) | 0x05])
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

    def fs_load_moffs32(self, offset, reg=0):
        # 64 A1 disp32 = mov eAX, fs:[disp32]
        self.emit([0x64, 0xA1])
        self.emit32(offset)

    def fs_store_moffs32(self, offset, reg=0):
        # 64 A3 disp32 = mov fs:[disp32], eAX
        self.emit([0x64, 0xA3])
        self.emit32(offset)

    def fs_load_modrm32(self, offset, reg):
        # 64 8B /r with mod=0, rm=5 (absolute disp32)
        self.emit([0x64, 0x8B, (reg << 3) | 0x05])
        self.emit32(offset)


def build_demo_code():
    a = Asm()

    # --- 1) FS: TEB/SEH/TLS access ---------------------------------------
    a.fs_load_moffs32(0x00)                 # mov eax, fs:[0] (SEH head, moffs)
    a.mov_m32_r32(S_SEH, 0)
    a.fs_load_modrm32(0x18, 0)              # mov eax, fs:[0x18] (self)
    a.mov_m32_r32(S_SELF, 0)
    # Phase 13 (Xbox FS_STRUCTURE): fs:[0x04] is the TLS pointer array
    # (TlsDataTop); [fs:[0x04]] is this thread's TLS block (03E20100).
    a.fs_load_modrm32(0x04, 1)              # mov ecx, fs:[0x04] (TLS pointer array)
    a.emit([0x8B, 0x09])                    # mov ecx, [ecx]  (TLS block pointer)
    a.mov_m32_r32(S_TLS, 1)
    a.mov_r32_imm(2, 0x5A)
    a.emit([0x89, 0x11])                    # mov [ecx], edx  (write TLS block)
    a.fs_load_modrm32(0x04, 2)              # mov edx, fs:[0x04]
    a.emit([0x8B, 0x12])                    # mov edx, [edx]
    a.emit([0x8B, 0x02])                    # mov eax, [edx]
    a.mov_m32_r32(S_TLSX, 0)
    # Write then read the SEH chain head through FS:[0].
    a.mov_r32_imm(0, 0x0BADF00D)
    a.fs_store_moffs32(0x00)                # mov fs:[0], eax
    a.fs_load_moffs32(0x00)                 # mov eax, fs:[0]
    a.mov_m32_r32(S_SEH2, 0)
    a.mov_r32_imm(0, 0xFFFFFFFF)            # restore end-of-chain marker
    a.fs_store_moffs32(0x00)
    # FS:[reg] addressing: ecx = 0x18 -> eax = fs:[ecx] (self pointer).
    a.mov_r32_imm(1, 0x18)
    a.emit([0x64, 0x8B, 0x01])              # mov eax, fs:[ecx]
    # Segment register moves (safe stubs): mov ax, 0x38; mov fs, ax; mov eax, fs.
    a.emit([0x66, 0xB8, 0x38, 0x00])        # mov ax, 0x38
    a.emit([0x8E, 0xE0])                    # mov fs, ax
    a.emit([0x8C, 0xE0])                    # mov eax, fs (reads selector 0x38)

    # --- 2) CPUID: leaf 0 vendor, leaf 1 signature/features --------------
    a.emit([0x31, 0xC0])                    # xor eax, eax
    a.emit([0x0F, 0xA2])                    # cpuid
    a.mov_m32_r32(S_CPUV0, 3)               # EBX = "Genu"
    a.mov_m32_r32(S_CPUV1, 2)               # EDX = "ineI"
    a.mov_m32_r32(S_CPUV2, 1)               # ECX = "ntel"
    a.mov_r32_imm(0, 1)
    a.emit([0x0F, 0xA2])                    # cpuid
    a.mov_m32_r32(S_SIG, 0)
    a.mov_m32_r32(S_FEAT, 2)

    # --- 3) RDTSC (deterministic synthetic counter) ----------------------
    a.emit([0x0F, 0x31])                    # rdtsc
    a.mov_m32_r32(S_TSC1, 0)
    a.emit([0x0F, 0x31])                    # rdtsc
    a.mov_m32_r32(S_TSC2, 0)

    # --- 4) PUSHAD / POPAD ------------------------------------------------
    a.mov_r32_imm(0, 0x12345678)
    a.mov_r32_imm(3, 0xA1B2C3D4)
    a.mov_r32_imm(1, 0x0F0E0D0C)
    a.mov_r32_imm(2, 0x11223344)
    a.emit([0x60])                          # pushad
    a.emit([0x31, 0xC0])                    # xor eax, eax
    a.emit([0x31, 0xDB])                    # xor ebx, ebx
    a.emit([0x31, 0xC9])                    # xor ecx, ecx
    a.emit([0x31, 0xD2])                    # xor edx, edx
    a.emit([0x61])                          # popad
    a.mov_m32_r32(S_PUSHAD, 0)
    a.mov_m32_r32(S_PUSHAD2, 3)

    # --- 5) SSE: XORPS / MOVSS / ADDSS / MULSS / LDMXCSR / STMXCSR -------
    a.emit([0x0F, 0x57, 0xC0])              # xorps xmm0, xmm0
    a.emit([0xF3, 0x0F, 0x10, 0x0D])        # movss xmm1, [FLOAT_A] (1.5)
    a.emit32(FLOAT_A)
    a.emit([0xF3, 0x0F, 0x10, 0x15])        # movss xmm2, [FLOAT_B] (2.5)
    a.emit32(FLOAT_B)
    a.emit([0xF3, 0x0F, 0x58, 0xCA])        # addss xmm1, xmm2 -> 4.0
    a.emit([0xF3, 0x0F, 0x10, 0x1D])        # movss xmm3, [FLOAT_C] (1.25)
    a.emit32(FLOAT_C)
    a.emit([0xF3, 0x0F, 0x59, 0xCB])        # mulss xmm1, xmm3 -> 5.0
    a.emit([0xF3, 0x0F, 0x11, 0x0D])        # movss [S_SSE], xmm1
    a.emit32(S_SSE)
    a.emit([0x0F, 0x11, 0x05])              # movups [S_XOR0], xmm0 (16 bytes)
    a.emit32(S_XOR0)
    a.emit([0x0F, 0xAE, 0x15])              # ldmxcsr [MXCSR_IN]
    a.emit32(MXCSR_IN)
    a.emit([0x0F, 0xAE, 0x1D])              # stmxcsr [S_MXOUT]
    a.emit32(S_MXOUT)

    # --- 6) New xboxkrnl ordinals ---------------------------------------
    # KeInitializeTimerEx(TIMER_OBJ, 0)
    a.push_imm32(0)
    a.push_imm32(TIMER_OBJ)
    a.call_thunk("KeInitializeTimerEx")
    # KeSetTimer(TIMER_OBJ, 500, 0, 0) -> BOOLEAN 0 (not scheduled)
    a.push_imm32(0)                         # DPC pointer
    a.push_imm32(0)                         # DueTime high
    a.push_imm32(500)                       # DueTime low
    a.push_imm32(TIMER_OBJ)
    a.call_thunk("KeSetTimer")
    a.mov_m32_r32(S_SETTIMER, 0)
    # KeInitializeDpc(DPC_OBJ, 0x00401234, 0xCAFEBABE)
    a.push_imm32(0xCAFEBABE)
    a.push_imm32(0x00401234)
    a.push_imm32(DPC_OBJ)
    a.call_thunk("KeInitializeDpc")
    # PsCreateSystemThreadEx(10 stdcall args, pushed right to left)
    thread_args = [
        S_TH_HANDLE,   # ThreadHandle out
        0,             # ThreadExtensionSize
        0x4000,        # KernelStackSize
        0,             # TlsDataSize
        S_TH_ID,       # ThreadId out (OPTIONAL)
        0x00401234,    # StartRoutine
        0x1234,        # StartContext
        1,             # CreateSuspended
        0,             # DebuggerThread
        0,             # SystemRoutine
    ]
    for value in reversed(thread_args):
        a.push_imm32(value)
    a.call_thunk("PsCreateSystemThreadEx")
    a.mov_m32_r32(S_TH_STATUS, 0)
    # ObfDereferenceObject(handle) FASTCALL: ECX = handle, 0 stack bytes.
    a.mov_r32_m32(1, S_TH_HANDLE)
    a.call_thunk("ObfDereferenceObject")
    # ObReferenceObjectByHandle(handle, 0, NULL) -> STATUS_NOT_SUPPORTED
    a.push_imm32(0)                         # ReturnedObject (OPTIONAL, NULL)
    a.push_imm32(0)                         # ObjectType (OPTIONAL, NULL)
    a.mov_r32_m32(1, S_TH_HANDLE)           # mov ecx, [S_TH_HANDLE]
    a.emit([0x51])                          # push ecx (HANDLE)
    a.call_thunk("ObReferenceObjectByHandle")
    a.mov_m32_r32(S_OB_STAT, 0)

    # RtlAnsiStringToUnicodeString(S_UNI_DESC, SRC_ANSI_DESC, allocate=FALSE)
    a.push_imm32(0)
    a.push_imm32(SRC_ANSI_DESC)
    a.push_imm32(S_UNI_DESC)
    a.call_thunk("RtlAnsiStringToUnicodeString")
    a.movzx_r32_m16(0, S_UNI_DESC)
    a.mov_m32_r32(S_UNI_LEN, 0)
    a.movzx_r32_m8(0, S_UNIBUF)
    a.mov_m32_r32(S_UNI_U0, 0)
    a.movzx_r32_m8(0, S_UNIBUF + 10)
    a.mov_m32_r32(S_UNI_U5, 0)

    # RtlAppendStringToString(S_ANSI_DESC, S_RNX_DESC)
    a.push_imm32(S_RNX_DESC)
    a.push_imm32(S_ANSI_DESC)
    a.call_thunk("RtlAppendStringToString")
    a.mov_r32_m32(0, S_ANSIBUF)
    a.mov_m32_r32(S_APP_FIRST, 0)
    a.movzx_r32_m16(0, S_ANSIBUF + 4)
    a.mov_m32_r32(S_APP_LAST, 0)

    # RtlUnicodeStringToAnsiString(alloc=TRUE) then RtlFreeAnsiString
    a.push_imm32(1)
    a.push_imm32(UNI_SRC_DESC)
    a.push_imm32(S_FREE_DESC)
    a.call_thunk("RtlUnicodeStringToAnsiString")
    a.push_imm32(S_FREE_DESC)
    a.call_thunk("RtlFreeAnsiString")
    a.mov_r32_m32(0, S_FREE_DESC + 4)
    a.mov_m32_r32(S_FREE_FLAG, 0)

    # RtlSnprintf(S_SNAPBUF, 32, "CAIRNX %02X", 0x5A) — cdecl
    a.push_imm32(0x5A)
    a.push_imm32(FMT_SNPRINTF)
    a.push_imm32(32)
    a.push_imm32(S_SNAPBUF)
    a.call_thunk("RtlSnprintf")
    a.add_esp(16)

    # --- 7) DbgPrint with 29 arguments (cdecl, caller cleans up) ---------
    # The %s argument is a pointer (S_SNAPBUF); the rest are loaded values.
    a.push_imm32(S_SNAPBUF)                 # arg 29: snap string pointer
    arg_addresses = [
        S_SEH, S_SEH2, S_SELF, S_TLS, S_TLSX,
        S_CPUV0, S_CPUV1, S_CPUV2, S_SIG, S_FEAT,
        S_TSC1, S_TSC2, S_PUSHAD, S_PUSHAD2, S_SSE, S_XOR0, S_MXOUT,
        S_TH_STATUS, S_TH_HANDLE, S_TH_ID,
        S_UNI_LEN, S_UNI_U0, S_UNI_U5,
        S_APP_FIRST, S_APP_LAST, S_FREE_FLAG, S_SETTIMER, S_OB_STAT,
    ]
    for address in reversed(arg_addresses):
        a.mov_r32_m32(0, address)
        a.push_reg(0)
    a.push_imm32(FMT_VA)
    a.call_thunk("DbgPrint")
    a.add_esp((1 + 1 + len(arg_addresses)) * 4)

    # --- 8) HalReturnToFirmware(0) -> clean "halted" exit ----------------
    a.push_imm32(0)
    a.call_thunk("HalReturnToFirmware")
    a.emit([0xF4])                          # hlt (unreachable)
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

    code = build_demo_code()
    thunk_file_offset = 0x2000 + (THUNK_VA - 0x12000)  # 0x2F00
    code_end = 0x1200 + len(code)
    if code_end > thunk_file_offset:
        raise ValueError(f"SEH/TEB demo code too large: {len(code)} bytes")
    data[0x1200:0x1200 + len(code)] = code

    # Kernel thunk table: zero-terminated.
    for index, (_name, ordinal) in enumerate(THUNK_ORDER):
        write_u32(data, thunk_file_offset + index * 4, 0x80000000 | ordinal)
    write_u32(data, thunk_file_offset + len(THUNK_ORDER) * 4, 0)

    def data_offset(va):
        return 0x3000 + (va - DATA_VA)

    fmt = FMT.encode("ascii") + b"\x00"
    data[data_offset(FMT_VA):data_offset(FMT_VA) + len(fmt)] = fmt
    data[data_offset(STR_CAIRNX):data_offset(STR_CAIRNX) + 7] = b"CAIRNX\x00"
    data[data_offset(STR_CAI):data_offset(STR_CAI) + 4] = b"CAI\x00"
    data[data_offset(STR_RNX):data_offset(STR_RNX) + 4] = b"RNX\x00"
    uni = "cairn".encode("utf-16le") + b"\x00\x00"
    data[data_offset(STR_UNI_SRC):data_offset(STR_UNI_SRC) + len(uni)] = uni
    fmt_sn = b"CAIRNX %02X\x00"
    data[data_offset(FMT_SNPRINTF):data_offset(FMT_SNPRINTF) + len(fmt_sn)] = fmt_sn

    write_u32(data, data_offset(FLOAT_A), f32_bits(1.5))
    write_u32(data, data_offset(FLOAT_B), f32_bits(2.5))
    write_u32(data, data_offset(FLOAT_C), f32_bits(1.25))
    write_u32(data, data_offset(MXCSR_IN), 0x00001F80)

    def write_ansi_string(va, text_va, length, maximum=None):
        off = data_offset(va)
        write_u16(data, off + 0, length)
        write_u16(data, off + 2, length + 1 if maximum is None else maximum)
        write_u32(data, off + 4, text_va)

    def write_unicode_string(va, text_va, byte_length):
        off = data_offset(va)
        write_u16(data, off + 0, byte_length)
        write_u16(data, off + 2, byte_length + 2)
        write_u32(data, off + 4, text_va)

    # S_ANSI_DESC: destination "CAI" in S_ANSIBUF (capacity 32).
    write_ansi_string(S_ANSI_DESC, S_ANSIBUF, 3, 32)
    data[data_offset(S_ANSIBUF):data_offset(S_ANSIBUF) + 4] = b"CAI\x00"
    write_ansi_string(S_RNX_DESC, STR_RNX, 3)
    write_ansi_string(SRC_ANSI_DESC, STR_CAIRNX, 6)     # source ANSI_STRING
    write_unicode_string(UNI_SRC_DESC, STR_UNI_SRC, 10)  # "cairn" UTF-16
    # S_UNI_DESC: caller buffer for the UTF-16 conversion.
    write_unicode_string(S_UNI_DESC, S_UNIBUF, 0)
    write_u16(data, data_offset(S_UNI_DESC + 2), 32)
    return bytes(data)


def expected_line():
    v = simulate_expected()
    return (
        f"SEH/TEB demo: seh={v['seh']:08X}->{v['seh2']:08X} "
        f"self={v['self']:08X} tls={v['tls']:08X} tlsx={v['tlsx']:08X} "
        f"cpuid={v['v0']:08X}/{v['v1']:08X}/{v['v2']:08X} "
        f"sig={v['sig']:08X} feat={v['feat']:08X} "
        f"tsc={v['tsc1']:08X}/{v['tsc2']:08X} "
        f"pushad={v['pushad']:08X}/{v['pushad2']:08X} "
        f"sse={v['sse']:08X} xor={v['xor0']:08X} mxcsr={v['mxcsr']:08X} "
        f"th={v['th_status']:X}/{v['th_handle']:08X}/{v['th_id']:X} "
        f"unt={v['uni_len']}/{v['uni_u0']}/{v['uni_u5']} "
        f"app={v['app_first']:08X}/{v['app_last']:X} "
        f"free={v['free']} set={v['set']} ob={v['ob']:08X} snap={v['snap']}"
    )


def main():
    out_path = sys.argv[1] if len(sys.argv) > 1 else "CAIRNX-SEH-TEB-Demo.xbe"
    xbe = build_xbe()
    with open(out_path, "wb") as handle:
        handle.write(xbe)
    print(f"wrote {out_path} ({len(xbe)} bytes)")
    print(f"expected: {expected_line()}")


if __name__ == "__main__":
    main()
