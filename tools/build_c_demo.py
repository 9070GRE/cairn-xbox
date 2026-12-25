#!/usr/bin/env python3
"""Builds tools/c_demo/c_demo.c with the clang/lld bundled in zig into
tests/fixtures/CAIRNX-C-Homebrew-Demo.xbe (phase 13).

Usage: python3 tools/build_c_demo.py [--zig /path/to/zig] [--out path.xbe]
Set ZIG env var to point at a zig 0.13+ binary when zig is not on PATH.
SPDX-License-Identifier: MIT
"""
import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import pe_to_xbe  # noqa: E402

TITLE = "CAIRNX C Homebrew Demo"
TITLE_ID = 0x4344454D  # "CDEM"


def run(cmd):
    result = subprocess.run(cmd, capture_output=True, text=True)
    if result.returncode != 0:
        sys.stderr.write(result.stdout)
        sys.stderr.write(result.stderr)
        raise SystemExit(f"command failed ({result.returncode}): {' '.join(cmd)}")
    return result


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--zig", default=os.environ.get("ZIG", "zig"))
    parser.add_argument("--out", default=str(HERE.parent / "tests" / "fixtures" /
                                            "CAIRNX-C-Homebrew-Demo.xbe"))
    parser.add_argument("--keep-pe", default="")
    args = parser.parse_args()

    source = HERE / "c_demo" / "c_demo.c"
    with tempfile.TemporaryDirectory(prefix="cairn_c_demo_") as tmp:
        tmpdir = Path(tmp)
        obj = tmpdir / "c_demo.o"
        exe = tmpdir / "c_demo.exe"
        run([args.zig, "cc", "-target", "x86-windows-gnu", "-mcpu=pentium2", "-nostdlib",
             "-ffreestanding", "-fno-stack-protector", "-fno-asynchronous-unwind-tables",
             "-O2", "-c", str(source), "-o", str(obj)])
        run([args.zig, "lld-link", "/NOLOGO", "/MACHINE:X86", "/BASE:0x10000", "/ENTRY:_start",
             "/SUBSYSTEM:NATIVE", "/NODEFAULTLIB", "/FIXED", f"/OUT:{exe}", str(obj)])
        pe = exe.read_bytes()
        xbe, meta = pe_to_xbe.build_xbe(pe, TITLE, TITLE_ID)
        out = Path(args.out)
        out.write_bytes(xbe)
        if args.keep_pe:
            Path(args.keep_pe).write_bytes(pe)
        print(f"wrote {out} ({len(xbe)} bytes)")
        print(f"entry=0x{meta['entry']:08X} thunk=0x{meta['thunk']:08X} "
              f"({meta['thunk_entries']} entries) sections={','.join(meta['sections'])}")
        print(f"sha256={hashlib.sha256(xbe).hexdigest()}")


if __name__ == "__main__":
    main()
