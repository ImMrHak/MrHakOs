#!/usr/bin/env python3
"""
Embed wireless firmware files into a MrHakOS disk image.

Usage:
    embed_firmware.py <disk_image> [firmware_dir]

The firmware directory is placed at FIRMWARE_DIR_SECTOR (behind the kernel
region). Each firmware file is placed sequentially after the directory. The
directory contains metadata (name, offset, size) for each file.
"""

import os
import sys
import struct

# Must match FIRMWARE_DIR_SECTOR in src/libc/include/firmware.hpp and stay
# behind the kernel region (KERNEL_SECTORS in the Makefile).
FIRMWARE_DIR_SECTOR = 720
SECTOR_SIZE = 512
MAX_NAME_LEN = 48
MAX_ENTRIES = 8


def embed_firmware(disk_image_path, firmware_dir="firmware"):
    if not os.path.exists(disk_image_path):
        print(f"Error: disk image not found: {disk_image_path}")
        return 1

    if not os.path.isdir(firmware_dir):
        print(f"Error: firmware directory not found: {firmware_dir}")
        return 1

    # Collect firmware files
    files = []
    for name in sorted(os.listdir(firmware_dir)):
        path = os.path.join(firmware_dir, name)
        if os.path.isfile(path):
            size = os.path.getsize(path)
            if size > 0:
                files.append((name, path, size))

    if len(files) > MAX_ENTRIES:
        print(f"Warning: too many firmware files ({len(files)}), keeping first {MAX_ENTRIES}")
        files = files[:MAX_ENTRIES]

    # Calculate offsets
    # Directory takes 1 sector
    # Files start at sector 431
    current_sector = FIRMWARE_DIR_SECTOR + 1
    entries = []
    for name, path, size in files:
        sectors = (size + SECTOR_SIZE - 1) // SECTOR_SIZE
        entries.append((name, current_sector, size, path))
        current_sector += sectors

    # Build directory sector
    dir_data = bytearray(SECTOR_SIZE)
    # Magic: "MRHKFW\0\0"
    dir_data[0:8] = b"MRHKFW\x00\x00"
    # Version
    struct.pack_into("<I", dir_data, 8, 1)
    # Count
    struct.pack_into("<I", dir_data, 12, len(entries))

    offset = 16
    for name, sector, size, _ in entries:
        name_bytes = name.encode("utf-8")[:MAX_NAME_LEN - 1]
        dir_data[offset:offset + len(name_bytes)] = name_bytes
        struct.pack_into("<I", dir_data, offset + MAX_NAME_LEN, sector)
        struct.pack_into("<I", dir_data, offset + MAX_NAME_LEN + 4, size)
        offset += MAX_NAME_LEN + 8

    # Read existing disk image
    with open(disk_image_path, "rb") as f:
        image = bytearray(f.read())

    # Ensure image is large enough
    total_needed = (current_sector) * SECTOR_SIZE
    if len(image) < total_needed:
        image.extend(b"\x00" * (total_needed - len(image)))

    # Write directory sector
    image[FIRMWARE_DIR_SECTOR * SECTOR_SIZE:(FIRMWARE_DIR_SECTOR + 1) * SECTOR_SIZE] = dir_data

    # Write firmware files
    for name, sector, size, path in entries:
        with open(path, "rb") as f:
            data = f.read()
        start = sector * SECTOR_SIZE
        end = start + len(data)
        image[start:end] = data
        print(f"  Embedded {name}: {size} bytes at sector {sector}")

    # Write updated image
    with open(disk_image_path, "wb") as f:
        f.write(image)

    print(f"Firmware embedded successfully. {len(entries)} file(s).")
    print(f"Disk image size: {len(image)} bytes")
    return 0


if __name__ == "__main__":
    if len(sys.argv) < 2:
        print(f"Usage: {sys.argv[0]} <disk_image> [firmware_dir]")
        sys.exit(1)

    disk_image = sys.argv[1]
    fw_dir = sys.argv[2] if len(sys.argv) > 2 else "firmware"
    sys.exit(embed_firmware(disk_image, fw_dir))
