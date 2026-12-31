#!/usr/bin/env python3
"""Turn a stick image into an ISO that also starts from a CD, real or virtual.

    make_iso.py USB_IMAGE OUTPUT.iso

Written to a stick byte by byte it is the same as the stick image: same boot sector and
same partition, so the installer finds it. In the free space before the partition lies a
small ISO 9660 file system (ECMA-119) with the El Torito entries a CD starts by. Its one
large file, SYSTEM.IMG, is that partition. Needs grub-mkimage; GRUB_DIR as in make_usb.py.
"""
import os
import pathlib
import struct
import subprocess
import sys
import tempfile
import time

BLOCK = 2048
START = 2048            # first sector (of 512 bytes) of the partition, as in make_usb.py
CORE = 1056             # sector of GRUB for sticks: the second place install.cpp knows (CORE_B)
MODULES = ("iso9660 loopback fat normal configfile multiboot2 video video_fb vbe echo sleep boot ls "
           "reboot halt test font minicmd search search_fs_file cpuid keystatus biosdisk").split()
README = b"""MrHakOS

Write this file to a USB stick byte by byte, for example with
  sudo dd if=mrhakos.iso of=/dev/sdX bs=4M conv=fsync
or with Rufus in "DD image" mode. That erases the stick. Copying the files
is not enough.

With Secure Boot on, the first start shows a blue page: press a key, choose
"Enroll key from disk", MRHAKOS, mrhakos.cer, Continue, Yes, Reboot.
Or switch Secure Boot off.

https://github.com/ImMrHak/MrHakOs
"""


def both(n, size):      # numbers stand there twice, in both byte orders
    return n.to_bytes(size, "little") + n.to_bytes(size, "big")


def record(name, block, length, now, folder=False):
    stamp = bytes((now.tm_year - 1900, now.tm_mon, now.tm_mday, now.tm_hour, now.tm_min, now.tm_sec, 0))
    pad = b"" if len(name) % 2 else b"\0"
    body = b"\0" + both(block, 4) + both(length, 4) + stamp + bytes((2 if folder else 0, 0, 0)) + both(1, 2) + bytes((len(name),)) + name + pad
    return bytes((len(body) + 1,)) + body


def main():
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    image = bytearray(pathlib.Path(sys.argv[1]).read_bytes())
    grub = os.environ.get("GRUB_DIR", "/usr/lib/grub")
    now = time.gmtime()

    # GRUB for sticks moves behind the ISO structures.
    first, = struct.unpack_from("<Q", image, 0x5C)
    sectors = 1 + struct.unpack_from("<H", image, first * 512 + 508)[0]
    core = bytearray(image[first * 512:(first + sectors) * 512])
    if first != 1 or CORE + sectors > START:
        sys.exit("this is not an image made by make_usb.py")
    image[512:START * 512] = bytes((START - 1) * 512)
    struct.pack_into("<Q", core, 500, CORE + 1)
    struct.pack_into("<Q", image, 0x5C, CORE)
    image[CORE * 512:CORE * 512 + len(core)] = core

    with tempfile.TemporaryDirectory() as t:
        open(f"{t}/early", "w").write("loopback sys /system.img\nset root=sys\nset prefix=(sys)/boot/grub\nconfigfile (sys)/boot/grub/grub.cfg\n")
        subprocess.run(["grub-mkimage", "-d", f"{grub}/i386-pc", "-O", "i386-pc-eltorito", "-c", f"{t}/early", "-p", "/boot/grub", "-o", f"{t}/cd", *MODULES], check=True)
        cd = bytearray(open(f"{t}/cd", "rb").read())
    cd += bytes(-len(cd) % BLOCK)

    PVD, BOOT, END, CATALOG, TABLE, TABLE_BIG, ROOT, TEXT, CD = range(16, 25)
    whole = len(image) // BLOCK
    if (CD * BLOCK + len(cd)) > CORE * 512 or len(image) % BLOCK:
        sys.exit("GRUB is too large for the space before the partition")
    # What GRUB's first sector wants to know: where it lies and how long it is.
    struct.pack_into("<III", cd, 8, PVD, CD, len(cd))
    struct.pack_into("<I", cd, 20, sum(struct.unpack(f"<{len(cd) // 4 - 16}I", cd[64:])) & 0xFFFFFFFF)
    struct.pack_into("<Q", cd, 2548, CD * 4 + 5)

    def put(block, data):
        image[block * BLOCK:block * BLOCK + len(data)] = data

    system = START * 512 // BLOCK
    root = record(b"\0", ROOT, BLOCK, now, True) + record(b"\1", ROOT, BLOCK, now, True) + \
        record(b"README.TXT;1", TEXT, len(README), now) + record(b"SYSTEM.IMG;1", system, len(image) - START * 512, now)
    date = time.strftime("%Y%m%d%H%M%S00", now).encode() + b"\0"
    never = b"0" * 16 + b"\0"
    pvd = b"\1CD001\1\0" + b" " * 32 + b"MRHAKOS".ljust(32) + bytes(8) + both(whole, 4) + bytes(32) + both(1, 2) + both(1, 2) + both(BLOCK, 2) + both(10, 4) + \
        struct.pack("<II", TABLE, 0) + struct.pack(">II", TABLE_BIG, 0) + record(b"\0", ROOT, BLOCK, now, True) + \
        b" " * (128 * 4 + 37 * 3) + date + date + never + never + b"\1\0"
    put(PVD, pvd)
    put(BOOT, b"\0CD001\1" + b"EL TORITO SPECIFICATION".ljust(64, b"\0") + struct.pack("<I", CATALOG))
    put(END, b"\xffCD001\1")
    check = bytearray(b"\1\0\0\0" + b"MRHAKOS".ljust(24, b"\0") + b"\0\0\x55\xaa")
    struct.pack_into("<H", check, 28, -sum(struct.unpack("<16H", check)) & 0xFFFF)
    put(CATALOG, bytes(check) +
        struct.pack("<BBHBBHI", 0x88, 0, 0, 0, 0, 4, CD).ljust(32, b"\0") +       # BIOS
        struct.pack("<BBH", 0x91, 0xEF, 1).ljust(32, b"\0") +
        struct.pack("<BBHBBHI", 0x88, 0, 0, 0, 0, 0, system).ljust(32, b"\0"))    # UEFI; 0: up to the end
    put(TABLE, struct.pack("<BBIH", 1, 0, ROOT, 1) + b"\0\0")
    put(TABLE_BIG, struct.pack(">BBIH", 1, 0, ROOT, 1) + b"\0\0")
    put(ROOT, root)
    put(TEXT, README)
    put(CD, cd)
    pathlib.Path(sys.argv[2]).write_bytes(image)
    print(f"=> {sys.argv[2]}")


main()
