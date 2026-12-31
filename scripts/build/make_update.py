#!/usr/bin/env python3
"""Pack a stick image as a signed update for `mrhak update` (src/storage/install.cpp).

    make_update.py IMAGE KEY.pem OUTPUT_DIRECTORY

Writes mrhakos.sys (gzip: boot sector, GRUB, used beginning of the partition) and
mrhakos.sig (256 bytes: what it is, its SHA-256, and an Ed25519 signature over that).
The key stays with the author and never belongs in the repository.
"""
import gzip
import hashlib
import pathlib
import struct
import sys

from cryptography.hazmat.primitives.serialization import load_pem_private_key

START = 2048  # first sector of the partition, as in make_usb.py


def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    image = pathlib.Path(sys.argv[1]).read_bytes()
    key = load_pem_private_key(pathlib.Path(sys.argv[2]).read_bytes(), None)
    out = pathlib.Path(sys.argv[3])

    first, = struct.unpack_from("<Q", image, 0x5C)
    core_sectors = 1 + struct.unpack_from("<H", image, first * 512 + 508)[0]
    core = image[first * 512:(first + core_sectors) * 512]

    part = image[START * 512:]
    each = part[13]
    reserved, = struct.unpack_from("<H", part, 14)
    fat, = struct.unpack_from("<I", part, 36)
    serial, = struct.unpack_from("<I", part, 67)
    if part[71:82] != b"MRHAKOS    " or serial >> 16 != 0x4D48:
        sys.exit("this is not an image made by make_usb.py")
    table = struct.unpack_from(f"<{fat * 128}I", part, reserved * 512)
    last = max(i for i, v in enumerate(table) if i < 2 or v & 0x0FFFFFFF)
    sectors = reserved + 2 * fat + (last - 1) * each

    packed = gzip.compress(image[:512] + core + part[:sectors * 512], 9, mtime=0)
    head = struct.pack("<8s6I", b"MRHAKSYS", 1, serial & 0xFFFF, core_sectors, sectors, len(packed), 0)
    head = (head + hashlib.sha256(packed).digest()).ljust(192, b"\0")
    out.mkdir(parents=True, exist_ok=True)
    (out / "mrhakos.sys").write_bytes(packed)
    (out / "mrhakos.sig").write_bytes(head + key.sign(head))
    v = serial & 0xFFFF
    print(f"{out}: version {v // 100}.{v % 100}, {len(packed)} bytes")


main()
