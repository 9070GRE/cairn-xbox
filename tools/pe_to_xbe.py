#!/usr/bin/env python3
"""Minimal PE32 -> XBE (original Xbox executable) packer (phase 13).

Used by tools/build_c_demo.py to turn a real clang/lld-link i386 PE built by
zig cc into a legal XBE that the CAIRNX loader can map. It is intentionally
small and self-contained:

  * accepts a PE32 x86 image linked at 0x00010000 (no base relocation needed);
  * copies .text/.rdata/.data (and any other raw section except .reloc) into
    XBE sections at the same virtual addresses;
  * locates the CAIRNX kernel thunk table inside the image by its
    "0x80000000 | ordinal" entry pattern and writes the XBE kernel thunk
    pointer (XOR-obfuscated with the retail key);
  * writes a retail XBE certificate with the given title / title id.

SPDX-License-Identifier: MIT
"""
import argparse
import hashlib
import struct
import sys

BASE = 0x00010000
XBE_MAGIC = b"XBEH"
ENTRY_KEY_RETAIL = 0xA8FC57AB
THUNK_KEY_RETAIL = 0x5B6D40B6
CERT_SIZE = 0x1D0
HEADER_SIZE = 0x1000
SECTION_HEADER_ADDRESS = 0x400
SECTION_HEADER_SIZE = 0x38
CERT_ADDRESS = 0x200
MAX_SECTIONS = 24
NAME_AREA = SECTION_HEADER_ADDRESS + MAX_SECTIONS * SECTION_HEADER_SIZE  # after section headers


def align_up(value, alignment):
    return (value + alignment - 1) & ~(alignment - 1)


def parse_pe(data):
    if data[:2] != b"MZ":
        raise ValueError("not an MZ image")
    e = struct.unpack_from("<I", data, 0x3C)[0]
    if data[e:e + 4] != b"PE\0\0":
        raise ValueError("missing PE signature")
    machine, nsec = struct.unpack_from("<HH", data, e + 4)
    opt_size = struct.unpack_from("<H", data, e + 20)[0]
    if machine != 0x14C:
        raise ValueError(f"expected i386 PE (0x14C), got 0x{machine:x}")
    opt = e + 24
    if struct.unpack_from("<H", data, opt)[0] != 0x10B:
        raise ValueError("expected PE32 optional header magic 0x10B")
    entry_rva = struct.unpack_from("<I", data, opt + 16)[0]
    image_base = struct.unpack_from("<I", data, opt + 28)[0]
    if image_base != BASE:
        raise ValueError(f"PE image base must be 0x{BASE:08X} (got 0x{image_base:08X})")
    hdr_size = struct.unpack_from("<I", data, opt + 60)[0]
    sh = e + 24 + opt_size
    sections = []
    for i in range(nsec):
        o = sh + i * 40
        raw_name = data[o:o + 8].split(b"\0")[0]
        virtual_size, virtual_address, raw_size, raw_offset = struct.unpack_from("<IIII", data, o + 8)
        characteristics = struct.unpack_from("<I", data, o + 36)[0]
        sections.append({
            "name": raw_name.decode("ascii", errors="replace"),
            "vsize": virtual_size,
            "vaddr": BASE + virtual_address,
            "rsize": raw_size,
            "raw": raw_offset,
            "chars": characteristics,
        })
    return e, entry_rva, hdr_size, sections


def find_thunk_table(data, sections):
    """Finds the zero-terminated kernel thunk table (0x80000000 | ordinal)
    inside the raw section data. Returns its guest VA."""
    for sec in sections:
        if sec["rsize"] == 0:
            continue
        raw = data[sec["raw"]:sec["raw"] + sec["rsize"]]
        for off in range(0, max(0, len(raw) - 16), 4):
            entry = struct.unpack_from("<I", raw, off)[0]
            if (entry & 0x80000000) == 0:
                continue
            ordinal = entry & 0x7FFFFFFF
            if not (1 <= ordinal <= 4095):
                continue
            # Require at least 2 valid consecutive entries terminated by 0.
            count = 0
            pos = off
            while pos + 4 <= len(raw):
                value = struct.unpack_from("<I", raw, pos)[0]
                if value == 0:
                    break
                if (value & 0x80000000) == 0 or not (1 <= (value & 0x7FFFFFFF) <= 4095):
                    count = -1
                    break
                count += 1
                pos += 4
            if count >= 2 and pos + 4 <= len(raw) and struct.unpack_from("<I", raw, pos)[0] == 0:
                return sec["vaddr"] + off, count
    raise ValueError("kernel thunk table not found (expected 0x80000000 | ordinal entries)")


def build_xbe(pe_data, title, title_id, timestamp=0x60000000):
    e, entry_rva, hdr_size, sections = parse_pe(pe_data)
    # Deterministic output: zero the COFF timestamp (lld-link puts build time).
    pe = bytearray(pe_data)
    struct.pack_into("<I", pe, e + 8, 0)
    pe_data = bytes(pe)

    kept = [s for s in sections if (s["rsize"] > 0 or s["vsize"] > 0) and s["name"] != ".reloc"]
    if not kept:
        raise ValueError("PE has no loadable sections")
    if len(kept) > MAX_SECTIONS:
        raise ValueError("too many sections")

    thunk_va, thunk_entries = find_thunk_table(pe_data, kept)
    entry_va = BASE + entry_rva

    image_end = max(s["vaddr"] + align_up(max(s["vsize"], s["rsize"]), 0x1000) for s in kept)
    size_of_image = align_up(image_end - BASE, 0x1000)

    out = bytearray(HEADER_SIZE)
    out[0:4] = XBE_MAGIC
    struct.pack_into("<I", out, 0x104, BASE)
    struct.pack_into("<I", out, 0x108, HEADER_SIZE)
    struct.pack_into("<I", out, 0x10C, size_of_image)
    struct.pack_into("<I", out, 0x110, 0x178)
    struct.pack_into("<I", out, 0x114, timestamp)
    struct.pack_into("<I", out, 0x118, BASE + CERT_ADDRESS)
    struct.pack_into("<I", out, 0x11C, len(kept))
    struct.pack_into("<I", out, 0x120, BASE + SECTION_HEADER_ADDRESS)
    struct.pack_into("<I", out, 0x124, 0)
    struct.pack_into("<I", out, 0x128, entry_va ^ ENTRY_KEY_RETAIL)
    struct.pack_into("<I", out, 0x158, thunk_va ^ THUNK_KEY_RETAIL)

    # Retail XBE certificate.
    struct.pack_into("<I", out, CERT_ADDRESS + 0x00, CERT_SIZE)
    struct.pack_into("<I", out, CERT_ADDRESS + 0x04, timestamp)
    struct.pack_into("<I", out, CERT_ADDRESS + 0x08, title_id)
    title_utf16 = title.encode("utf-16le")[:80]
    out[CERT_ADDRESS + 0x0C:CERT_ADDRESS + 0x0C + len(title_utf16)] = title_utf16

    raw_cursor = HEADER_SIZE
    for index, sec in enumerate(kept):
        name = sec["name"].encode("ascii", errors="replace")[:7]
        name_va = BASE + NAME_AREA + index * 0x10
        name_off = NAME_AREA + index * 0x10
        out[name_off:name_off + len(name)] = name
        size_virtual = align_up(max(sec["vsize"], sec["rsize"]), 0x1000)
        writable = (sec["chars"] & 0x80000000) != 0  # IMAGE_SCN_MEM_WRITE
        executable = (sec["chars"] & 0x20000000) != 0  # IMAGE_SCN_MEM_EXECUTE
        flags = 0x00000002  # preloaded
        if executable:
            flags |= 0x00000004  # executable
        if writable or executable:
            flags |= 0x00000001  # writable
        header_off = SECTION_HEADER_ADDRESS + index * SECTION_HEADER_SIZE
        struct.pack_into("<IIIIII", out, header_off, flags, sec["vaddr"], size_virtual,
                         raw_cursor, sec["rsize"], name_va)
        out.extend(b"\0" * (raw_cursor - len(out)))
        if sec["rsize"] > 0:
            out[raw_cursor:raw_cursor + sec["rsize"]] = pe_data[sec["raw"]:sec["raw"] + sec["rsize"]]
            raw_cursor += align_up(sec["rsize"], 0x200)
        out.extend(b"\0" * (raw_cursor - len(out)))

    meta = {
        "entry": entry_va,
        "thunk": thunk_va,
        "thunk_entries": thunk_entries,
        "sections": [s["name"] for s in kept],
        "size_of_image": size_of_image,
        "sha256": hashlib.sha256(out).hexdigest(),
    }
    return bytes(out), meta


def main():
    parser = argparse.ArgumentParser(description="Pack an i386 PE32 into an Xbox XBE")
    parser.add_argument("pe", help="input PE32 image linked at 0x10000")
    parser.add_argument("out", help="output .xbe")
    parser.add_argument("--title", default="CAIRNX C Homebrew Demo")
    parser.add_argument("--title-id", default="0x4344454D")
    args = parser.parse_args()
    data = open(args.pe, "rb").read()
    xbe, meta = build_xbe(data, args.title, int(args.title_id, 0))
    open(args.out, "wb").write(xbe)
    print(f"wrote {args.out}: {len(xbe)} bytes, entry=0x{meta['entry']:08X}, "
          f"thunk=0x{meta['thunk']:08X} ({meta['thunk_entries']} entries), "
          f"sections={','.join(meta['sections'])}, sha256={meta['sha256']}")


if __name__ == "__main__":
    try:
        main()
    except (ValueError, OSError) as exc:
        print(f"pe_to_xbe: {exc}", file=sys.stderr)
        sys.exit(1)
