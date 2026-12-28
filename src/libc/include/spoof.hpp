#ifndef _LIBC_SPOOF_H
#define _LIBC_SPOOF_H

#include <stdint.h>

// Randomized "machine identity" generated fresh on every boot. The goal is
// anti-fingerprinting: nothing about the presented identity is stable across
// reboots. The MAC is the only field that takes effect on the wire (it is
// copied into the NIC's software source address so DHCP/ARP/IP frames carry it);
// the rest are software identifiers the OS reports about itself (vendor/serial/
// UUID/CPU strings), the equivalent of randomizing SMBIOS/DMI data.
struct SystemSpoofProfile {
    uint8_t  mac[6];            // locally-administered, unicast Ethernet address
    char     hostname[24];      // randomized host name

    // System / SMBIOS type 1
    char     manufacturer[24];  // system manufacturer
    char     product[24];       // product / model name
    char     serial[20];        // system serial number
    char     uuid[37];          // system UUID (RFC 4122 v4 textual form)
    char     sku[20];           // SKU number

    // Firmware / SMBIOS type 0
    char     biosVendor[24];    // BIOS vendor
    char     biosVersion[16];   // BIOS version string
    char     biosDate[12];      // BIOS release date MM/DD/YYYY

    // Baseboard / chassis (SMBIOS type 2 / 3)
    char     boardSerial[20];   // motherboard serial number
    char     chassisSerial[20]; // chassis serial number
    char     assetTag[20];      // asset tag

    // Processor (CPUID-reported identity)
    char     cpuVendor[16];     // CPUID vendor string
    char     cpuBrand[48];      // CPUID brand string
    uint32_t cpuFamily;         // family id
    uint32_t cpuModel;          // model id
    uint32_t cpuStepping;       // stepping id
    uint32_t cpuSignature;      // CPUID leaf 1 EAX value (stepping/model/family)
    uint32_t cpuFreqMHz;        // reported CPU frequency
    uint32_t cpuCores;          // physical cores
    uint32_t cpuThreads;        // logical threads

    // Memory module identity
    char     memoryManufacturer[24];
    char     memorySerial[20];
    char     memoryPartNumber[24];

    // Storage / memory
    char     diskModel[28];     // disk model string
    char     diskSerial[24];    // disk serial number
    uint32_t ramMib;            // reported installed RAM in MiB

    // Embedded controller / extra SMBIOS fields
    char     ecFirmwareVersion[16];
    char     systemVersion[24];
    uint8_t  wakeUpType;
    uint8_t  chassisType;

    // Virtual NIC / reported network identity
    char     nicModel[24];

    uint64_t machineId;         // spoofed 64-bit machine id
    uint32_t bootSeed;          // per-boot random seed / session id
    bool     ready;             // true once a profile has been generated
};

// How long the presented identity lasts.
enum SpoofMode {
    SPOOF_MODE_TEMPORARY = 0, // fresh random identity on every boot
    SPOOF_MODE_PERMANENT = 1  // identity is stored on the disk and reused
};

// Raw on-disk layout of a stored identity: two sectors at SPOOF_SECTOR.
struct SpoofSector {
    uint8_t  magic[8];        // "MRHKID\0\0"
    uint32_t version;
    uint32_t mode;            // SpoofMode
    uint32_t size;            // sizeof(SystemSpoofProfile), for forward checks
    uint32_t checksum;        // CRC-32 of the profile bytes that follow
    uint8_t  profile[1000];   // SystemSpoofProfile (568 bytes), padded to fill both sectors
};
static_assert(sizeof(SpoofSector) == 1024 && sizeof(SystemSpoofProfile) <= 1000, "reads and writes are whole sectors");

// Reserved sectors holding the persistent identity. The firmware directory
// starts at FIRMWARE_DIR_SECTOR (1040 in firmware.hpp) and firmware files
// extend beyond it, so SPOOF_SECTOR must sit past all firmware blobs. The
// image is 32 MiB = 65536 sectors; firmware ends around sector 23029, so
// sectors 24000-24001 are safely empty. SPOOF_SECTORS = 2 because the raw
// profile is 568 bytes, too big for a single 512-byte sector.
static const uint32_t SPOOF_SECTOR = 24000;
static const uint8_t  SPOOF_SECTORS = 2;

// Verify the on-disk sector: magic, version, profile size and CRC-32.
bool spoofSectorValid(const SpoofSector& s);

// Read the stored identity from the disk. Returns false when no disk is
// present or the sector holds nothing valid.
bool spoofLoadStored();

// Write the active profile to the disk with the given mode.
bool spoofStore(SpoofMode mode);

// Generate a fresh random identity using the kernel RNG. If a valid permanent
// identity is stored on the disk it is loaded instead, so the same machine
// identity comes back on every boot. Safe to call once, early in boot (after
// Serial::init). Logs a summary to the serial console.
void initSystemSpoofer();

// Access the active profile. Returns a zeroed profile with ready=false if
// initSystemSpoofer() has not run yet.
const SystemSpoofProfile& getSpoofProfile();

// Current identity lifetime: temporary (fresh every boot) or permanent.
SpoofMode getSpoofMode();

// Switch to a fresh temporary identity (the default). Nothing is written.
void spoofSetTemporary();

// Store the active identity on the reserved disk sector and switch to
// permanent mode: every later boot reuses this exact identity. Returns false
// when the disk is missing or the write failed.
bool spoofSetPermanent();

// Drop the stored identity from the disk and switch back to temporary mode.
// Returns false when the disk is missing or the erase failed.
bool spoofClearPermanent();

// Format the spoofed MAC as "AA:BB:CC:DD:EE:FF" into out (needs >= 18 bytes).
void spoofFormatMac(const uint8_t mac[6], char* out, int outLen);

// Return a sanitized CPUID result. Identity leaves return the spoofed profile
// values; everything else returns the real hardware leaves unchanged. This is
// the OS's own abstraction; it cannot trap CPUID executed by attacker code.
void spoofCpuid(uint32_t leaf, uint32_t subleaf,
                uint32_t* eax, uint32_t* ebx, uint32_t* ecx, uint32_t* edx);

// Best-effort block/erase real hardware identifiers that are reachable from
// the OS. Note: values stored in read-only platform firmware cannot be changed,
// but MrHakOS will not expose them through its own interfaces.
void blockRealHardwareReads();

#endif // _LIBC_SPOOF_H
