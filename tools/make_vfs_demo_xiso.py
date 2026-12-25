#!/usr/bin/env python3
"""Builds downloads/CAIRNX-VFS-Demo.xiso — a self-authored synthetic demo disc.

The image contains no commercial game, BIOS, or firmware data. It is a small
XDVDFS (.xiso) disc image with two files:

    default.xbe       synthetic 16 KiB guest XBE (see below)
    data/hello.txt    "HELLO FROM XISO VFS!\\n\\0" (22 bytes)

The guest x86 program automates the phase-6 kernel HLE: it opens
D:\\data\\hello.txt through NtCreateFile, queries FileStandardInformation with
NtQueryInformationFile, reads the text with NtReadFile (sequential and with an
explicit ByteOffset), prints it with DbgPrint, then writes U:\\save.bin with
NtWriteFile, reopens it read-only, reads the bytes back and prints them. It
also exercises KeQueryPerformanceFrequency/Counter, KeQuerySystemTime,
KeInitializeEvent/KeSetEvent/KeResetEvent, KeDelayExecutionThread,
RtlMoveMemory and RtlZeroMemory, and finally calls HalReturnToFirmware(0).

Usage: python3 tools/make_vfs_demo_xiso.py [output.xiso]
"""

import os
import struct
import sys

XBE_MAGIC = 0x48454258  # "XBEH"
ENTRY_KEY_RETAIL = 0xA8FC57AB
THUNK_KEY_RETAIL = 0x5B6D40B6
BASE = 0x00010000
CODE_VA = 0x00011200
THUNK_VA = 0x00012000
DATA_VA = 0x00013000
TITLE_ID = 0x4E465336  # "VFS6"
TITLE = "CAIRNX VFS Demo"
SECTOR = 2048

HELLO = b"HELLO FROM XISO VFS!\n\x00"
PAYLOAD = b"CAIRNX-SAVE-0001"

# Kernel thunk slot order (slot address = 0x12000 + index * 4).
(DBGPRINT, HALRETURN, NTCREATEFILE, NTREADFILE, NTWRITEFILE,
 NTQUERYINFORMATIONFILE, NTCLOSE, KEQUERYPERFORMANCECOUNTER,
 KEQUERYPERFORMANCEFREQUENCY, KEQUERYSYSTEMTIME, KEINITIALIZEEVENT,
 KESETEVENT, KERESETEVENT, KEDELAYEXECUTIONTHREAD, RTLMOVEMEMORY,
 RTLZEROMEMORY) = range(16)

ORDINALS = [
    8,    # DbgPrint
    49,   # HalReturnToFirmware
    190,  # NtCreateFile
    219,  # NtReadFile
    236,  # NtWriteFile
    211,  # NtQueryInformationFile
    187,  # NtClose
    126,  # KeQueryPerformanceCounter
    127,  # KeQueryPerformanceFrequency
    128,  # KeQuerySystemTime
    108,  # KeInitializeEvent
    145,  # KeSetEvent
    138,  # KeResetEvent
    99,   # KeDelayExecutionThread
    298,  # RtlMoveMemory
    320,  # RtlZeroMemory
]

# Guest data layout (.data section starts at VA 0x13000).
STR_BANNER = 0x132C0
STR_PATH_D = 0x13040
STR_PATH_U = 0x13080
STR_PAYLOAD = 0x130C0
STR_FMT_READ = 0x13100
STR_FMT_SIZE = 0x13140
STR_FMT_QPF = 0x13180
STR_FMT_SLICE = 0x131C0
STR_FMT_READBACK = 0x13200
STR_FMT_FAIL = 0x13240
STR_FMT_OK = 0x13280
STR_FMT_EVENT = 0x13300
STR_FMT_COPY = 0x13340

STRINGS = {
    STR_PATH_D: b"D:\\data\\hello.txt",
    STR_PATH_U: b"U:\\save.bin",
    STR_PAYLOAD: PAYLOAD,
    STR_FMT_READ: b"read: %s\n",
    STR_FMT_SIZE: b"size=%d\n",
    STR_FMT_QPF: b"qpf=%u\n",
    STR_FMT_SLICE: b"slice: %s\n",
    STR_FMT_READBACK: b"readback: %s\n",
    STR_FMT_FAIL: b"VFS demo FAIL eax=0x%X\n",
    STR_FMT_OK: b"VFS demo OK\n",
    STR_BANNER: b"CAIRNX VFS demo guest\n",
    STR_FMT_EVENT: b"event ok\n",
    STR_FMT_COPY: b"copy: %s\n",
}

ANSI_D, ANSI_U, OA_D, OA_U = 0x13400, 0x13410, 0x13420, 0x13430
IOSB, HANDLE, STDINFO = 0x13440, 0x13450, 0x13460
READBUF, READBACK, INTERVAL = 0x13480, 0x134C0, 0x13500
EVENT, SYSTIME, SLICE_OFFSET = 0x13510, 0x13520, 0x13530


def write_u16(data, offset, value):
    struct.pack_into("<H", data, offset, value & 0xFFFF)


def write_u32(data, offset, value):
    struct.pack_into("<I", data, offset, value & 0xFFFFFFFF)


class Asm:
    def __init__(self):
        self.code = bytearray()
        self.labels = {}
        self.fixups = []

    def pos(self):
        return len(self.code)

    def label(self, name):
        self.labels[name] = self.pos()

    def emit(self, *values):
        for value in values:
            self.code.append(value & 0xFF)

    def emit16(self, value):
        self.code += struct.pack("<H", value & 0xFFFF)

    def emit32(self, value):
        self.code += struct.pack("<I", value & 0xFFFFFFFF)

    def mov_mem32(self, addr, value):
        self.emit(0xC7, 0x05)
        self.emit32(addr)
        self.emit32(value)

    def mov_mem16(self, addr, value):
        self.emit(0x66, 0xC7, 0x05)
        self.emit32(addr)
        self.emit16(value)

    def mov_mem8(self, addr, value):
        self.emit(0xC6, 0x05)
        self.emit32(addr)
        self.emit(value)

    def mov_reg_mem(self, reg, addr):
        self.emit(0x8B, 0x05 | ((reg & 7) << 3))
        self.emit32(addr)

    def push_imm(self, value):
        self.emit(0x68)
        self.emit32(value)

    def push_mem(self, addr):
        self.emit(0xFF, 0x35)
        self.emit32(addr)

    def push_reg(self, opcode):
        self.emit(opcode)

    def push_eax(self):
        self.emit(0x50)

    def call_thunk(self, slot):
        self.emit(0xFF, 0x15)
        self.emit32(slot)

    def add_esp(self, count):
        if count:
            self.emit(0x81, 0xC4)
            self.emit32(count)

    def cmp_eax_imm32(self, value):
        self.emit(0x3D)
        self.emit32(value)

    def cmp_eax_imm8(self, value):
        self.emit(0x83, 0xF8, value)

    def cmp_mem32_imm32(self, addr, value):
        self.emit(0x81, 0x3D)
        self.emit32(addr)
        self.emit32(value)

    def test_eax(self):
        self.emit(0x85, 0xC0)

    def jcc32(self, condition, label):
        self.emit(0x0F, 0x80 | condition)
        self.fixups.append((len(self.code), label))
        self.emit32(0)

    def jne(self, label):
        self.jcc32(0x5, label)

    def jz(self, label):
        self.jcc32(0x4, label)

    def jbe(self, label):
        self.jcc32(0x6, label)

    def link(self):
        for pos, label in self.fixups:
            rel = self.labels[label] - (pos + 4)
            struct.pack_into("<I", self.code, pos, rel & 0xFFFFFFFF)
        return bytes(self.code)


def slot(index):
    return THUNK_VA + index * 4


def build_demo_code():
    a = Asm()
    hello_size = len(HELLO)
    payload_size = len(PAYLOAD)

    def call(index):
        a.call_thunk(slot(index))

    def expect_ok():
        # HLE calls return in EAX only (flags are untouched); test EAX explicitly.
        a.test_eax()
        a.jne("fail")

    def dbg(fmt, args=()):
        for arg in reversed(args):
            a.push_imm(arg)
        a.push_imm(fmt)
        call(DBGPRINT)
        a.add_esp(4 + 4 * len(args))

    def setup_object(ansi_va, oa_va, path_va, length):
        a.mov_mem16(ansi_va, length)
        a.mov_mem16(ansi_va + 2, length + 1)
        a.mov_mem32(ansi_va + 4, path_va)
        a.mov_mem32(oa_va, 0)
        a.mov_mem32(oa_va + 4, ansi_va)
        a.mov_mem32(oa_va + 8, 0x40)  # OBJ_CASE_INSENSITIVE

    def nt_create_file(oa_va, access, disposition):
        a.push_imm(0x60)  # FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT
        a.push_imm(disposition)
        a.push_imm(1)     # ShareAccess = FILE_SHARE_READ
        a.push_imm(0x80)  # FileAttributes = FILE_ATTRIBUTE_NORMAL
        a.push_imm(0)     # AllocationSize = NULL
        a.push_imm(IOSB)
        a.push_imm(oa_va)
        a.push_imm(access)
        a.push_imm(HANDLE)
        call(NTCREATEFILE)
        expect_ok()

    def nt_read_file(length, buffer, byte_offset):
        a.push_imm(byte_offset)
        a.push_imm(length)
        a.push_imm(buffer)
        a.push_imm(IOSB)
        a.push_imm(0)
        a.push_imm(0)
        a.push_imm(0)
        a.push_mem(HANDLE)
        call(NTREADFILE)
        expect_ok()

    dbg(STR_BANNER)

    # ---- D:\data\hello.txt: open, query size, read, slice, close ----
    setup_object(ANSI_D, OA_D, STR_PATH_D, len(STRINGS[STR_PATH_D]))
    nt_create_file(OA_D, 0x80000000, 1)  # GENERIC_READ, FILE_OPEN
    a.push_imm(5)  # FileStandardInformation
    a.push_imm(24)
    a.push_imm(STDINFO)
    a.push_imm(IOSB)
    a.push_mem(HANDLE)
    call(NTQUERYINFORMATIONFILE)
    expect_ok()
    a.cmp_mem32_imm32(STDINFO + 8, hello_size)
    a.jne("fail")
    a.push_mem(STDINFO + 8)
    a.push_imm(STR_FMT_SIZE)
    call(DBGPRINT)
    a.add_esp(12)

    nt_read_file(64, READBUF, 0)
    a.cmp_mem32_imm32(IOSB + 4, hello_size)
    a.jne("fail")
    dbg(STR_FMT_READ, (READBUF,))

    a.mov_mem32(SLICE_OFFSET, 7)
    a.mov_mem32(SLICE_OFFSET + 4, 0)
    nt_read_file(5, READBUF, SLICE_OFFSET)
    a.cmp_mem32_imm32(IOSB + 4, 5)
    a.jne("fail")
    a.mov_mem8(READBUF + 5, 0)
    dbg(STR_FMT_SLICE, (READBUF,))

    a.push_mem(HANDLE)
    call(NTCLOSE)
    expect_ok()

    # ---- U:\save.bin: create, write, reopen, read back, copy ----
    setup_object(ANSI_U, OA_U, STR_PATH_U, len(STRINGS[STR_PATH_U]))
    nt_create_file(OA_U, 0xC0000000, 5)  # GENERIC_READ|WRITE, FILE_OVERWRITE_IF
    a.push_imm(0)
    a.push_imm(payload_size)
    a.push_imm(STR_PAYLOAD)
    a.push_imm(IOSB)
    a.push_imm(0)
    a.push_imm(0)
    a.push_imm(0)
    a.push_mem(HANDLE)
    call(NTWRITEFILE)
    expect_ok()
    a.cmp_mem32_imm32(IOSB + 4, payload_size)
    a.jne("fail")
    a.push_mem(HANDLE)
    call(NTCLOSE)
    expect_ok()

    nt_create_file(OA_U, 0x80000000, 1)  # reopen read-only
    nt_read_file(32, READBACK, 0)
    a.cmp_mem32_imm32(IOSB + 4, payload_size)
    a.jne("fail")
    a.mov_mem8(READBACK + payload_size, 0)
    dbg(STR_FMT_READBACK, (READBACK,))
    a.push_imm(payload_size)
    a.push_imm(READBACK)
    a.push_imm(READBACK + 32)
    call(RTLMOVEMEMORY)
    a.mov_mem8(READBACK + 32 + payload_size, 0)
    dbg(STR_FMT_COPY, (READBACK + 32,))
    a.push_mem(HANDLE)
    call(NTCLOSE)
    expect_ok()

    # ---- timers, events, delay ----
    call(KEQUERYPERFORMANCEFREQUENCY)
    a.cmp_eax_imm32(733333333)
    a.jne("fail")
    a.emit(0x85, 0xD2)  # test edx, edx (high dword must be zero)
    a.jne("fail")
    a.push_eax()
    a.push_imm(STR_FMT_QPF)
    call(DBGPRINT)
    a.add_esp(8)

    call(KEQUERYPERFORMANCECOUNTER)
    a.emit(0x89, 0xC3)  # mov ebx, eax
    call(KEQUERYPERFORMANCECOUNTER)
    a.emit(0x39, 0xD8)  # cmp eax, ebx
    a.jbe("fail")

    a.push_imm(SYSTIME)
    call(KEQUERYSYSTEMTIME)
    a.mov_reg_mem(0, SYSTIME)  # mov eax, [SYSTIME]
    a.emit(0x0B, 0x05)          # or eax, [SYSTIME + 4]
    a.emit32(SYSTIME + 4)
    a.jz("fail")

    a.mov_mem32(EVENT, 0)
    a.push_imm(0)
    a.push_imm(0)
    a.push_imm(EVENT)
    call(KEINITIALIZEEVENT)
    a.push_imm(0)
    a.push_imm(0)
    a.push_imm(EVENT)
    call(KESETEVENT)
    a.cmp_eax_imm8(0)  # previously non-signaled
    a.jne("fail")
    a.push_imm(EVENT)
    call(KERESETEVENT)
    a.cmp_eax_imm8(1)  # was signaled
    a.jne("fail")
    a.push_imm(EVENT)
    call(KERESETEVENT)
    a.cmp_eax_imm8(0)
    a.jne("fail")
    dbg(STR_FMT_EVENT)

    a.mov_mem32(INTERVAL, 0xFFFFD8F0)  # -10000 (1 ms relative)
    a.mov_mem32(INTERVAL + 4, 0xFFFFFFFF)
    a.push_imm(INTERVAL)
    a.push_imm(0)
    a.push_imm(0)
    call(KEDELAYEXECUTIONTHREAD)
    a.cmp_eax_imm8(0)
    a.jne("fail")

    a.push_imm(16)
    a.push_imm(READBACK)
    call(RTLZEROMEMORY)
    a.cmp_mem32_imm32(READBACK, 0)
    a.jne("fail")

    dbg(STR_FMT_OK)
    a.push_imm(0)
    call(HALRETURN)
    a.emit(0xF4)  # hlt (unreachable)

    a.label("fail")
    a.push_eax()
    a.push_imm(STR_FMT_FAIL)
    call(DBGPRINT)
    a.add_esp(8)
    a.push_imm(0)
    call(HALRETURN)
    a.emit(0xF4)
    return a.link()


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
    if len(code) > 0x2000 - 0x1200:
        raise ValueError(f"demo code too large: {len(code)} bytes")
    data[0x1200:0x1200 + len(code)] = code

    for i, ordinal in enumerate(ORDINALS):
        write_u32(data, 0x2000 + i * 4, 0x80000000 | ordinal)
    write_u32(data, 0x2000 + len(ORDINALS) * 4, 0)

    for va, text in STRINGS.items():
        offset = 0x3000 + (va - DATA_VA)
        if not (0x3000 <= offset < 0x4000) or offset + len(text) + 1 > 0x4000:
            raise ValueError(f"string VA out of range: 0x{va:X}")
        data[offset:offset + len(text)] = text
        data[offset + len(text)] = 0
    return bytes(data)


def build_xiso(files):
    """files: list of (relative path with '/', bytes). Returns XDVDFS image."""
    first_table_sector = 40
    dirs = [""]
    for path, _ in files:
        slash = path.rfind("/")
        if slash >= 0:
            parts = path[:slash].split("/")
            for i in range(1, len(parts) + 1):
                prefix = "/".join(parts[:i])
                if prefix not in dirs:
                    dirs.append(prefix)

    file_sectors = []
    next_sector = first_table_sector + len(dirs)
    for _, payload in files:
        file_sectors.append(next_sector)
        next_sector += max(1, (len(payload) + SECTOR - 1) // SECTOR)
    image = bytearray(next_sector * SECTOR)

    magic = b"MICROSOFT*XBOX*MEDIA"
    image[0x10000:0x10000 + 20] = magic
    image[0x10000 + 0x7EC:0x10000 + 0x7EC + 20] = magic
    write_u32(image, 0x10000 + 0x14, first_table_sector)  # root table sector
    write_u32(image, 0x10000 + 0x18, SECTOR)              # root table size

    for d, dir_path in enumerate(dirs):
        entries = []
        for i, (path, payload) in enumerate(files):
            slash = path.rfind("/")
            parent = "" if slash < 0 else path[:slash]
            name = path if slash < 0 else path[slash + 1:]
            if parent == dir_path:
                entries.append((name, False, file_sectors[i], len(payload)))
        for o in range(1, len(dirs)):
            other = dirs[o]
            slash = other.rfind("/")
            parent = "" if slash < 0 else other[:slash]
            name = other if slash < 0 else other[slash + 1:]
            if parent == dir_path:
                entries.append((name, True, first_table_sector + o, SECTOR))
        entries.sort(key=lambda e: e[0].lower())

        table_offset = (first_table_sector + d) * SECTOR
        used = [0]

        def write_node(lo, hi):
            if lo >= hi:
                return 0
            mid = lo + (hi - lo) // 2
            name, is_dir, sector, size = entries[mid]
            node_offset = used[0]
            used[0] += 14 + len(name)
            used[0] = (used[0] + 3) & ~3
            left = write_node(lo, mid)
            right = write_node(mid + 1, hi)
            if used[0] > SECTOR:
                raise ValueError(f"directory table overflow for '{dir_path}'")
            off = table_offset + node_offset
            write_u16(image, off + 0x00, left // 4)
            write_u16(image, off + 0x02, right // 4)
            write_u32(image, off + 0x04, sector)
            write_u32(image, off + 0x08, size)
            image[off + 0x0C] = 0x10 if is_dir else 0x20
            image[off + 0x0D] = len(name)
            image[off + 0x0E:off + 0x0E + len(name)] = name.encode("ascii")
            return node_offset

        write_node(0, len(entries))

    for i, (_, payload) in enumerate(files):
        start = file_sectors[i] * SECTOR
        image[start:start + len(payload)] = payload
    return bytes(image)


def main():
    out_path = sys.argv[1] if len(sys.argv) > 1 else "downloads/CAIRNX-VFS-Demo.xiso"
    xbe = build_xbe()
    image = build_xiso([
        ("default.xbe", xbe),
        ("data/hello.txt", HELLO),
    ])
    out_dir = os.path.dirname(out_path)
    if out_dir:
        os.makedirs(out_dir, exist_ok=True)
    with open(out_path, "wb") as handle:
        handle.write(image)
    print(f"wrote {out_path} ({len(image)} bytes; default.xbe {len(xbe)} bytes; "
          f"hello.txt {len(HELLO)} bytes)")


if __name__ == "__main__":
    main()
