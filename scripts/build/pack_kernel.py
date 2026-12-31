#!/usr/bin/env python3
"""Compress a flat kernel for the disk images (LZMA, see src/boot/unlzma.cpp).

    pack_kernel.py KERNEL.elf KERNEL.bin OUTPUT MODE

Builds the unpacker with clang++ or g++ and puts it in front with NASM. Checks
the result by running the same unpacker here.
"""
import ctypes
import lzma
import mmap
import os
import shutil
import struct
import subprocess
import sys

BOOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../src/boot")


def calls(d):
    """Call and jump targets from relative to absolute, in a way that can be undone."""
    d, i, n = bytearray(d), 0, len(d)
    while i + 5 < n:
        if d[i] & 0xFE == 0xE8:
            v = struct.unpack_from("<i", d, i + 1)[0]
            if -i <= v < n - i:
                struct.pack_into("<I", d, i + 1, v + i)
            elif n - i <= v < n:            # what the unpacker would mistake for one
                struct.pack_into("<I", d, i + 1, (v - n) & 0xFFFFFFFF)
            i += 4                          # also when unchanged: or two could overlap
        i += 1
    return bytes(d)


def pack(data):
    return lzma.compress(data, lzma.FORMAT_RAW, filters=[
        {"id": lzma.FILTER_LZMA1, "preset": 9 | lzma.PRESET_EXTREME, "lc": 3, "lp": 0, "pb": 0, "dict_size": 1 << 22}])


def main():
    elf, flat, output, mode = sys.argv[1:5]
    head = open(elf, "rb").read(64)
    entry = struct.unpack_from("<Q" if mode == "64" else "<I", head, 24)[0]
    data = open(flat, "rb").read()
    packed = pack(calls(data))
    part, code, lib = output + ".lzma", output + ".unlzma", output + ".check.so"
    open(part, "wb").write(packed)
    cxx = shutil.which("clang++") or "g++"
    source = os.path.join(BOOT, "unlzma.cpp")
    flags = ["-std=c++17", "-Os", "-ffreestanding", "-fno-exceptions", "-fno-rtti", "-fno-stack-protector", "-fno-asynchronous-unwind-tables", "-mno-sse", "-mno-mmx", "-fno-jump-tables", "-fcf-protection=none"]
    subprocess.run([cxx, *flags, "-m" + mode, "-fno-pic", "-mno-red-zone", "-c", source, "-o", code + ".o"], check=True)
    # Everything it needs has to be in the one piece that is copied, and that may lie anywhere.
    open(code + ".ld", "w").write("SECTIONS { . = 0; .text : { *(.text.unpack) *(.text .text.*) } .rest : { *(.rodata* .data* .bss* .got*) } /DISCARD/ : { *(.comment .note* .eh_frame* .llvm*) } ASSERT(SIZEOF(.rest) == 0, \"the unpacker may not have data\") }")
    linker = shutil.which("ld.lld") or "ld"
    subprocess.run([linker, "-m", "elf_x86_64" if mode == "64" else "elf_i386", "-nostdlib", "-T", code + ".ld", "-e", "unpack", code + ".o", "-o", code + ".elf"], check=True)
    subprocess.run([shutil.which("llvm-objcopy") or "objcopy", "-O", "binary", "-j", ".text", code + ".elf", code], check=True)
    if mode == "64" and os.uname().machine == "x86_64":   # run exactly these bytes
        room = mmap.mmap(-1, 65536, prot=mmap.PROT_READ | mmap.PROT_WRITE | mmap.PROT_EXEC)
        room.write(open(code, "rb").read())
        unpack = ctypes.CFUNCTYPE(None, ctypes.c_char_p, ctypes.c_void_p, ctypes.c_uint32, ctypes.c_void_p)(ctypes.addressof(ctypes.c_char.from_buffer(room)))
    else:
        subprocess.run([cxx, "-std=c++17", "-Os", "-shared", "-fPIC", "-nostdlib", source, "-o", lib], check=True)
        unpack = ctypes.CDLL(os.path.abspath(lib)).unpack
    out = ctypes.create_string_buffer(len(data) + 1)
    unpack(packed + bytes(8), out, ctypes.c_uint32(len(data)), ctypes.create_string_buffer(16384))
    if out.raw[:len(data)] != data:
        sys.exit("pack_kernel.py: the packed kernel does not unpack to the same bytes")
    subprocess.run(["nasm", "-f", "bin", f"-DMODE={mode}", f"-DENTRY={entry}", f"-DSIZE={len(data)}", f'-DPACKED="{part}"', f'-DUNPACKER="{code}"',
                    os.path.join(BOOT, "unpack.asm"), "-o", output], check=True)
    for f in (part, code, code + ".o", code + ".ld", code + ".elf", lib):
        if os.path.exists(f):
            os.unlink(f)


if __name__ == "__main__":
    main()
