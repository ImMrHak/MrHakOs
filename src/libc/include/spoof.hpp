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

// Generate a fresh random identity using the kernel RNG. Safe to call once,
// early in boot (after Serial::init). Logs a summary to the serial console.
void initSystemSpoofer();

// Access the active profile. Returns a zeroed profile with ready=false if
// initSystemSpoofer() has not run yet.
const SystemSpoofProfile& getSpoofProfile();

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
