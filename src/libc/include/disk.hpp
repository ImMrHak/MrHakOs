#ifndef DISK_HPP
#define DISK_HPP

#include <stdint.h>
#include <stdbool.h>

// Simple ATA PIO disk reader for loading firmware from the boot disk.
// Reads sectors using LBA28 addressing on the primary IDE channel.

class Disk {
public:
    // Initialize the disk subsystem (detect primary master).
    static bool init();

    // Read sectors from disk into buffer.
    // lba: starting sector (0 = boot sector)
    // count: number of sectors to read (max 255)
    // buf: destination buffer (must be at least count * 512 bytes)
    static bool readSectors(uint32_t lba, uint8_t count, uint8_t* buf);

    // Returns true if a disk was detected.
    static bool present();

private:
    static bool initialized;
    static bool diskPresent;

    static bool waitBusy();
    static bool waitDRQ();
    static void readSectorData(uint8_t* buf);
};

#endif // DISK_HPP
