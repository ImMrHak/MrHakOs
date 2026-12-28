#ifndef DISK_HPP
#define DISK_HPP

#include <stdint.h>
#include <stdbool.h>

// Simple ATA PIO disk for loading firmware from the boot disk and writing a
// few reserved sectors back (the persistent spoof identity lives there).
// Sectors use LBA28 addressing on the primary IDE channel.

class Disk {
public:
    // Initialize the disk subsystem (detect primary master).
    static bool init();

    // Read sectors from disk into buffer.
    // lba: starting sector (0 = boot sector)
    // count: number of sectors to read (max 255)
    // buf: destination buffer (must be at least count * 512 bytes)
    static bool readSectors(uint32_t lba, uint8_t count, uint8_t* buf);

    // Write sectors from buffer to disk. Returns true when every sector was
    // written and the cache has been flushed to the platters.
    static bool writeSectors(uint32_t lba, uint8_t count, const uint8_t* buf);

    // Returns true if a disk was detected.
    static bool present();

private:
    static bool initialized;
    static bool diskPresent;

    static bool waitBusy();
    static bool waitDRQ();
    static void readSectorData(uint8_t* buf);
    static void writeSectorData(const uint8_t* buf);
    static bool waitReadyToWrite();
};

#endif // DISK_HPP
