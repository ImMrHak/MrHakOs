#ifndef DRIVES_HPP
#define DRIVES_HPP

#include <stdint.h>

// Hard disks and sticks: NVMe, SATA (AHCI), USB and SD cards. Only the installer and the
// updater (install.cpp), the encrypted storage (keep.cpp) and USB sticks (stick.cpp) use this. A disk is
// started when they ask for it and put to rest when they are done: in between,
// nothing reaches any disk.
struct Drive {
    char name[8];                       // nvme0, sata0, usb0, sd0
    char model[42];
    uint64_t sectors;                   // of 512 bytes
    uint32_t sectorSize;                // what the disk itself counts in; only 512 can be used
    bool usb;                           // or an SD card: something one can take away
    int unit;
    bool (*move)(Drive& d, uint64_t lba, uint32_t count, bool write); // count sectors to or from d.room
    bool (*flush)(Drive& d);
    uint8_t* room;                      // below 4 GiB, on a boundary of its own size
};
static const int MAX_DRIVES = 12;
static const uint32_t DRIVE_PIECE = 128; // sectors moved at once: 64 KiB

// Starts what is there. hidden: a controller was found that keeps its disks to itself (RAID, Intel RST).
enum DriveKinds { DRIVES_ALL, DRIVES_USB, DRIVES_INSIDE };
int drivesFind(Drive* list, int most, bool* hidden, DriveKinds which = DRIVES_ALL);
void drivesRest(Drive* list, int n);
bool driveRead(Drive& d, uint64_t lba, void* to, uint32_t sectors);
bool driveWrite(Drive& d, uint64_t lba, const void* from, uint32_t sectors);

extern struct Mutex g_drivesBusy;          // one of them at a time: held from drivesFind to drivesRest

// USB sticks (usb.cpp). The task of the driver finds them by itself.
int usbDisks(Drive* list, int most);
// SD cards (sd.cpp): units 4 and 5. chips: the memory soldered into small laptops (eMMC) instead.
int sdDisks(Drive* list, int most, bool chips);
uint32_t sdNumber(int unit);
// Both together: what one plugs in.
static const int PLUG_UNITS = 6;
int plugDisks(Drive* list, int most);
uint32_t plugNumber(int unit);
uint32_t usbDiskNumber(int unit);           // another one every time a stick is plugged in; 0: none there

#endif
