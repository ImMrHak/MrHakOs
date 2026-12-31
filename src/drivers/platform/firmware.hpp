#ifndef FIRMWARE_HPP
#define FIRMWARE_HPP

#include <stdint.h>
#include <stdbool.h>
#include <heap.hpp>

// Firmware loader for wireless (and other) drivers.
// Firmware files are stored in the disk image after the kernel.
// The firmware directory starts at a fixed sector offset.

// Maximum firmware file name length.
static const uint32_t FIRMWARE_MAX_NAME_LEN = 48;

// Maximum number of firmware files.
static const uint32_t FIRMWARE_MAX_ENTRIES = 48;
static const uint32_t FIRMWARE_DIR_SECTORS = 6;

// Maximum firmware size accepted by the directory loader.  Firmware is normally
// streamed in chunks with read(), so large blobs do not need to live in the
// kernel image or one contiguous RAM buffer.
static const uint32_t FIRMWARE_MAX_SIZE = 4 * 1024 * 1024;

// Sector where the firmware directory is located.  Must stay behind the kernel
// region (KERNEL_SECTORS in the Makefile).  Kept in sync with the same constant
// in scripts/build/embed_firmware.py.
static const uint32_t FIRMWARE_DIR_SECTOR = 4112;

struct FirmwareEntry {
    char name[FIRMWARE_MAX_NAME_LEN];
    uint32_t offset; // sector offset from start of disk
    uint32_t size;   // size in bytes
};

struct FirmwareDir {
    char magic[8];   // "MRHKFW\0\0"
    uint32_t version;
    uint32_t count;
    FirmwareEntry entries[FIRMWARE_MAX_ENTRIES];
};

class FirmwareLoader {
public:
    // Initialize the firmware loader. Reads the directory from disk.
    static bool init();

    // Returns true if the firmware directory was found.
    static bool available();

    // Load a firmware file by name into the provided buffer.
    // Returns the number of bytes loaded, or 0 on failure.
    static uint32_t load(const char* name, uint8_t* buf, uint32_t bufSize);

    // Read a slice of a firmware file.  This is the preferred API for large
    // Wi-Fi blobs such as iwlwifi and brcmfmac because it can stream from the
    // disk image without reserving multi-megabyte static buffers.
    static uint32_t read(const char* name, uint32_t fileOffset,
                         uint8_t* buf, uint32_t bytes);

    // Get info about a firmware file without loading it.
    // Returns the size, or 0 if not found.
    static uint32_t getSize(const char* name);

    // The whole file from the first place that has it: /lib/firmware/mediatek
    // or /lib/firmware/intel in the RAM filesystem, the GRUB loader, or the disk image.
    static bool loadAll(const char* name, Buffer& out);
    static bool fromGrub;   // started by GRUB, so the loader may have left files

private:
    static bool initialized;
    static bool dirValid;
    static FirmwareDir directory;
};

#endif // FIRMWARE_HPP
