#!/usr/bin/env python3
"""Join the Wi-Fi firmware files for the GRUB and UEFI loaders.

pack_wifi.py OUTPUT FILE...   each entry: name[48], size, unpacked size, padding
                              to 64, data padded to 16. An entry of zeros ends
                              the list.

The data is packed like the kernel (LZMA, see src/boot/unlzma.cpp). That takes a
while, so the results are kept in a folder beside OUTPUT.
"""
import os
import struct
import sys
from concurrent.futures import ProcessPoolExecutor

from pack_kernel import calls, pack


def packed(job):
    path, kept = job
    if not os.path.exists(kept) or os.path.getmtime(kept) < os.path.getmtime(path):
        data = pack(calls(open(path, "rb").read()))
        with open(kept + ".new", "wb") as f:
            f.write(data)
        os.replace(kept + ".new", kept)
    return open(kept, "rb").read()


def main():
    files, folder = sys.argv[2:], sys.argv[1] + ".d"
    os.makedirs(folder, exist_ok=True)
    with ProcessPoolExecutor() as pool, open(sys.argv[1], "wb") as out:
        jobs = [(path, os.path.join(folder, os.path.basename(path))) for path in files]
        for path, data in zip(files, pool.map(packed, jobs)):
            name = os.path.basename(path).encode()
            if len(name) > 47:
                sys.exit(f"{path}: name too long")
            out.write(name.ljust(48, b"\0") + struct.pack("<II", len(data), os.path.getsize(path)) + bytes(8))
            out.write(data + bytes(-len(data) % 16))
        out.write(bytes(64))


if __name__ == "__main__":
    main()
