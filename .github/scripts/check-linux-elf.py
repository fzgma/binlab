#!/usr/bin/env python3
"""Validate executable ABI requirements against the actual glibc 2.28 baseline."""
import os
import re
import subprocess
import sys

ALLOWED = {"libc.so.6", "libm.so.6", "libpthread.so.0", "libdl.so.2", "librt.so.1", "ld-linux-x86-64.so.2"}


def readelf(option, path):
    return subprocess.check_output(["readelf", option, "--wide", path], text=True,
                                   env={**os.environ, "LC_ALL": "C"})


def check(path):
    header = readelf("--file-header", path)
    if "ELF64" not in header or "Advanced Micro Devices X86-64" not in header:
        raise ValueError(f"{path}: expected x86-64 ELF64")
    program = readelf("--program-headers", path)
    if "Requesting program interpreter: /lib64/ld-linux-x86-64.so.2" not in program:
        raise ValueError(f"{path}: unexpected interpreter")
    needed = set(re.findall(r"\(NEEDED\).*?\[(.*?)\]", readelf("--dynamic", path)))
    if "libc.so.6" not in needed or needed - ALLOWED:
        raise ValueError(f"{path}: unexpected dynamic libraries: {sorted(needed)}")
    versions = set(re.findall(r"Name: GLIBC_([^\s]+)", readelf("--version-info", path)))
    if not versions:
        raise ValueError(f"{path}: no GLIBC version requirements found")
    for version in versions:
        if not re.fullmatch(r"\d+(?:\.\d+)+", version) or tuple(map(int, version.split('.'))) > (2, 28):
            raise ValueError(f"{path}: exceeds glibc 2.28: GLIBC_{version}")
    notes = readelf("--notes", path)
    if re.search(r"x86 ISA needed:.*x86-64-v[234]", notes):
        raise ValueError(f"{path}: CPU requirement exceeds generic x86-64")
    print(f"{path}: glibc <= 2.28, dependencies={','.join(sorted(needed))}")


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit("usage: check-linux-elf.py EXECUTABLE...")
    for executable in sys.argv[1:]:
        check(executable)
