#!/usr/bin/env python3
"""Write a bootable image to a whole USB stick and read it back.

    sudo python3 scripts/write_usb.py /dev/sdX bin/mrhakos-usb.img

Everything on the stick is lost. Refuses anything that is not a USB disk or
that is in use. With --desktop it asks the desktop (udisks) for access instead
of needing sudo.
"""
import os
import subprocess
import sys


def main():
    args = [a for a in sys.argv[1:] if a != "--desktop"]
    if len(args) != 2:
        sys.exit(__doc__)
    dev, image = os.path.realpath(args[0]), args[1]
    name = os.path.basename(dev)
    if not os.path.exists(f"/sys/block/{name}"):
        sys.exit(f"{dev} is not a whole disk")
    if "/usb" not in os.path.realpath(f"/sys/block/{name}"):
        sys.exit(f"{dev} is not a USB disk")
    parts = [dev] + [f"/dev/{p}" for p in os.listdir(f"/sys/block/{name}") if p.startswith(name)]
    with open("/proc/mounts") as f:
        used = [line.split()[1] for line in f if line.split()[0] in parts]
    if used:
        sys.exit(f"{dev} is mounted at {', '.join(used)}; unmount it first")
    size = int(open(f"/sys/block/{name}/size").read()) * 512
    data = open(image, "rb").read()
    if len(data) + (1 << 20) > size:
        sys.exit("the image does not fit")

    if "--desktop" in sys.argv:
        import dbus
        block = dbus.SystemBus().get_object("org.freedesktop.UDisks2", f"/org/freedesktop/UDisks2/block_devices/{name}")
        fd = block.OpenDevice("rw", {"flags": dbus.Int32(os.O_EXCL)}, dbus_interface="org.freedesktop.UDisks2.Block", timeout=900).take()
    else:
        fd = os.open(dev, os.O_RDWR | os.O_EXCL)
    with os.fdopen(fd, "r+b", buffering=0) as disk:
        disk.seek(size - 34 * 512)
        disk.write(bytes(34 * 512))  # the spare copy of an old partition table
        disk.seek(0)
        for at in range(0, len(data), 1 << 20):
            disk.write(data[at:at + (1 << 20)])
        os.fsync(disk.fileno())
        os.posix_fadvise(disk.fileno(), 0, 0, os.POSIX_FADV_DONTNEED)
        disk.seek(0)
        for at in range(0, len(data), 1 << 20):
            if disk.read(min(1 << 20, len(data) - at)) != data[at:at + (1 << 20)]:
                sys.exit(f"the stick returned different data near byte {at}; it may be broken")
    subprocess.run(["udevadm", "settle"], check=False)
    print(f"{image} written to {dev} and verified")


main()
