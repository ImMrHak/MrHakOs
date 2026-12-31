#include <firmware.hpp>
#include <spoof.hpp>
#include <crypto.hpp>
#include <serial.hpp>
#include <disk.hpp>
#include <string.hpp>

static SystemSpoofProfile gProfile = {};
static SpoofMode gMode = SPOOF_MODE_TEMPORARY;
static bool gStoredPresent = false; // a valid identity was found on the disk

// --- small local helpers (freestanding, no libc) ---------------------------
static const char HEXL[] = "0123456789abcdef";

// CRC-32 (IEEE 802.3 polynomial, same as zlib/zip). Used to detect a damaged
// or half-written identity sector.
static uint32_t crc32(const uint8_t* data, uint32_t len) {
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++)
            crc = (crc >> 1) ^ (0xEDB88320u & static_cast<uint32_t>(-(crc & 1u)));
    }
    return crc ^ 0xFFFFFFFFu;
}

static void copyStr(char* dst, int cap, const char* src) {
    int i = 0;
    for (; src[i] && i < cap - 1; i++) dst[i] = src[i];
    dst[i] = '\0';
}

// Draw one unbiased-enough byte from the kernel RNG.
static uint8_t randByte() {
    uint8_t b;
    rng_bytes(&b, 1);
    return b;
}

// Pick a random entry from a string table.
static const char* pick(const char* const* table, int count) {
    return table[randByte() % count];
}

// Fill dst with n random characters drawn from charset (plus terminator).
static void randChars(char* dst, int n, const char* charset, int setLen) {
    uint8_t buf[32];
    if (n > 32) n = 32;
    rng_bytes(buf, static_cast<uint32_t>(n));
    for (int i = 0; i < n; i++) dst[i] = charset[buf[i] % setLen];
    dst[n] = '\0';
}

void spoofFormatMac(const uint8_t mac[6], char* out, int outLen) {
    if (outLen < 18) { if (outLen > 0) out[0] = '\0'; return; }
    int p = 0;
    for (int i = 0; i < 6; i++) {
        out[p++] = HEXL[(mac[i] >> 4) & 0xF];
        out[p++] = HEXL[mac[i] & 0xF];
        if (i != 5) out[p++] = ':';
    }
    out[p] = '\0';
}

static void makeUuidV4(char* out) {
    uint8_t b[16];
    rng_bytes(b, 16);
    b[6] = static_cast<uint8_t>(0x40 | (b[6] & 0x0F));  // version 4
    b[8] = static_cast<uint8_t>(0x80 | (b[8] & 0x3F));  // RFC 4122 variant
    static const int dashAfter[] = {3, 5, 7, 9}; // byte indices followed by '-'
    int p = 0;
    for (int i = 0; i < 16; i++) {
        out[p++] = HEXL[(b[i] >> 4) & 0xF];
        out[p++] = HEXL[b[i] & 0xF];
        for (int d = 0; d < 4; d++) if (dashAfter[d] == i) out[p++] = '-';
    }
    out[p] = '\0';
}

// Fill in the mode-dependent part of the boot log. Called at the end of
// initSystemSpoofer() after gProfile and gMode are settled.
static void logIdentity(const char* origin) {
    char macText[18];
    spoofFormatMac(gProfile.mac, macText, sizeof(macText));
    Serial::writeString(origin);
    Serial::writeString("\n[spoof]   mode=");
    Serial::writeString(gMode == SPOOF_MODE_PERMANENT ? "permanent (stored on disk)\n" : "new at every start\n");
    Serial::writeString("[spoof]   mac=");      Serial::writeString(macText);
    Serial::writeString("\n[spoof]   host=");   Serial::writeString(gProfile.hostname);
    Serial::writeString("\n[spoof]   vendor="); Serial::writeString(gProfile.manufacturer);
    Serial::writeString(" product=");           Serial::writeString(gProfile.product);
    Serial::writeString("\n[spoof]   serial="); Serial::writeString(gProfile.serial);
    Serial::writeString("\n[spoof]   uuid=");   Serial::writeString(gProfile.uuid);
    Serial::writeString("\n[spoof]   cpu=");    Serial::writeString(gProfile.cpuVendor);
    Serial::writeString(" ");                   Serial::writeString(gProfile.cpuBrand);
    Serial::writeString("\n[spoof]   bios=");   Serial::writeString(gProfile.biosVendor);
    Serial::writeString(" ");                   Serial::writeString(gProfile.biosVersion);
    Serial::writeString("\n[spoof]   board=");  Serial::writeString(gProfile.boardSerial);
    Serial::writeString(" disk=");              Serial::writeString(gProfile.diskModel);
    Serial::writeString(" sn=");                Serial::writeString(gProfile.diskSerial);
    Serial::writeString("\n");
}

// --- persistent identity ----------------------------------------------------
//
// The identity lives on a reserved raw sector of the boot disk (SPOOF_SECTOR),
// between the kernel and the firmware. The filesystem itself is RAM-only,
// so this raw sector is the only place an identity can survive a reboot.
// ----------------------------------------------------------------------------
static_assert(SPOOF_SECTOR > 4096 && SPOOF_SECTOR + SPOOF_SECTORS <= FIRMWARE_DIR_SECTOR, "it would lie on the kernel or on firmware");
bool spoofSectorValid(const SpoofSector& s) {
    static const uint8_t kMagic[8] = {'M','R','H','K','I','D','\0','\0'};
    for (int i = 0; i < 8; i++) if (s.magic[i] != kMagic[i]) return false;
    if (s.version != 1) return false;
    if (s.size != sizeof(SystemSpoofProfile)) return false;
    if (s.mode != SPOOF_MODE_TEMPORARY && s.mode != SPOOF_MODE_PERMANENT) return false;
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(&s.profile);
    return crc32(bytes, s.size) == s.checksum;
}

// Only a disk that holds this very kernel may be used. After a start from USB
// the first disk is the computer's own, with somebody's files at that place.
static bool ownDisk() {
    if (!Disk::init() || !Disk::present()) return false;
    uint8_t first[512];
    return Disk::readSectors(1, 1, first) && memcmp(first, reinterpret_cast<const void*>(0x10000), sizeof(first)) == 0;
}

bool spoofLoadStored() {
    if (!ownDisk()) return false;
    SpoofSector sector = {};
    if (!Disk::readSectors(SPOOF_SECTOR, SPOOF_SECTORS, reinterpret_cast<uint8_t*>(&sector))) return false;
    if (!spoofSectorValid(sector)) return false;
    memcpy(&gProfile, &sector.profile, sizeof(gProfile));
    gProfile.ready = true;
    gMode = static_cast<SpoofMode>(sector.mode);
    gStoredPresent = true;
    return true;
}

bool spoofStore(SpoofMode mode) {
    if (!gProfile.ready) return false;
    if (!ownDisk()) return false;
    SpoofSector sector = {};
    static const uint8_t kMagic[8] = {'M','R','H','K','I','D','\0','\0'};
    memcpy(sector.magic, kMagic, 8);
    sector.version = 1;
    sector.mode = static_cast<uint32_t>(mode);
    sector.size = sizeof(SystemSpoofProfile);
    memcpy(&sector.profile, &gProfile, sizeof(gProfile));
    sector.checksum = crc32(reinterpret_cast<const uint8_t*>(&sector.profile), sector.size);
    if (!Disk::writeSectors(SPOOF_SECTOR, SPOOF_SECTORS, reinterpret_cast<const uint8_t*>(&sector))) return false;
    gMode = mode;
    return true;
}

void initSystemSpoofer() {
    static const char* const kManufacturers[] = {
        "LENOVO", "LENOVO", "ASUSTeK", "Hewlett-Packard",
        "Acer", "Gigabyte Technology", "Micro-Star Intl", "Acer"
    };
    static const char* const kProducts[] = {
        "ThinkPad T490", "ThinkStation P330", "ROG STRIX", // one for each maker above
        "EliteBook 840", "Aspire A515-54", "AORUS 15",
        "GF63 Thin", "Predator PH315"
    };
    static const char* const kCpuVendors[] = { "GenuineIntel", "AuthenticAMD" };
    static const char* const kCpuBrands[] = {
        "Intel(R) Core(TM) i7-9750H CPU",
        "AMD Ryzen 7 3700X 8-Core",
        "Intel(R) Core(TM) i5-8265U CPU",
        "AMD Ryzen 5 5600X 6-Core",
        "Intel(R) Xeon(R) E-2286M CPU"
    };
    static const char* const kCpuVendorForBrand[] = {
        "GenuineIntel", "AuthenticAMD", "GenuineIntel", "AuthenticAMD", "GenuineIntel"
    };
    static const char kHostSet[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    static const char kSerialSet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";

    // Locally-administered, unicast MAC: set bit 1 (LAA), clear bit 0 (unicast).
    rng_bytes(gProfile.mac, 6);
    gProfile.mac[0] = static_cast<uint8_t>((gProfile.mac[0] & 0xFC) | 0x02);

    // Hostname: MHK-XXXXXX
    char suffix[8];
    randChars(suffix, 6, kHostSet, static_cast<int>(sizeof(kHostSet) - 1));
    copyStr(gProfile.hostname, sizeof(gProfile.hostname), "MHK-");
    {
        int i = 0; while (gProfile.hostname[i]) i++;
        for (int j = 0; suffix[j] && i < static_cast<int>(sizeof(gProfile.hostname)) - 1; j++)
            gProfile.hostname[i++] = suffix[j];
        gProfile.hostname[i] = '\0';
    }

    int machine = randByte() % 8;
    copyStr(gProfile.manufacturer, sizeof(gProfile.manufacturer),
            kManufacturers[machine]);
    copyStr(gProfile.product, sizeof(gProfile.product), kProducts[machine]);

    // Pair a plausible CPU vendor with the chosen brand string.
    int brandIdx = randByte() % 5;
    copyStr(gProfile.cpuBrand, sizeof(gProfile.cpuBrand), kCpuBrands[brandIdx]);
    copyStr(gProfile.cpuVendor, sizeof(gProfile.cpuVendor), kCpuVendorForBrand[brandIdx]);
    (void)kCpuVendors;

    randChars(gProfile.serial, 10, kSerialSet, static_cast<int>(sizeof(kSerialSet) - 1));
    makeUuidV4(gProfile.uuid);
    randChars(gProfile.sku, 8, kSerialSet, static_cast<int>(sizeof(kSerialSet) - 1));

    // Firmware / SMBIOS type 0
    static const char* const kBiosVendors[] = {
        "American Megatrends", "Phoenix Technologies", "Insyde Corp."
    };
    static const char* const kBiosVersions[] = {
        "1.2.0", "2.4.1", "F.40", "P11AAB", "A15", "3.7", "R1.22.0", "N2HET28W"
    };
    static const char* const kBiosDates[] = {
        "03/14/2021", "07/22/2019", "11/05/2022",
        "01/30/2020", "09/12/2023", "05/18/2018"
    };
    copyStr(gProfile.biosVendor, sizeof(gProfile.biosVendor), pick(kBiosVendors, 3));
    copyStr(gProfile.biosVersion, sizeof(gProfile.biosVersion), pick(kBiosVersions, 8));
    copyStr(gProfile.biosDate, sizeof(gProfile.biosDate), pick(kBiosDates, 6));

    // Baseboard / chassis serials
    randChars(gProfile.boardSerial, 12, kSerialSet, static_cast<int>(sizeof(kSerialSet) - 1));
    randChars(gProfile.chassisSerial, 12, kSerialSet, static_cast<int>(sizeof(kSerialSet) - 1));
    randChars(gProfile.assetTag, 8, kSerialSet, static_cast<int>(sizeof(kSerialSet) - 1));

    // Processor identity numbers (the brand/vendor strings are picked above).
    gProfile.cpuFamily = brandIdx == 1 ? 23 : brandIdx == 3 ? 25 : 6; // AMD's are others
    gProfile.cpuModel = 0x40u + (randByte() % 0x60u);   // 64..223
    gProfile.cpuStepping = randByte() % 16u;
    gProfile.cpuSignature =
        (gProfile.cpuStepping & 0x0Fu) |
        ((gProfile.cpuModel & 0x0Fu) << 4) |
        ((gProfile.cpuFamily & 0x0Fu) << 8) |
        ((gProfile.cpuModel & 0xF0u) << 12) |
        ((gProfile.cpuFamily & 0xFFu) << 20);
    gProfile.cpuFreqMHz = 1800u + (randByte() * 15u);   // ~1.8..5.6 GHz

    static const uint32_t kCoreCounts[] = { 6, 8, 4, 6, 8 }; // of the brands above
    gProfile.cpuCores = kCoreCounts[brandIdx];
    gProfile.cpuThreads = gProfile.cpuCores * 2;

    // Memory module identity
    static const char* const kMemoryMfg[] = {
        "Samsung", "Micron", "SK Hynix", "Crucial", "Kingston", "ADATA"
    };
    copyStr(gProfile.memoryManufacturer, sizeof(gProfile.memoryManufacturer),
            pick(kMemoryMfg, 6));
    randChars(gProfile.memorySerial, 12, kSerialSet, static_cast<int>(sizeof(kSerialSet) - 1));
    randChars(gProfile.memoryPartNumber, 16, kSerialSet, static_cast<int>(sizeof(kSerialSet) - 1));

    // Extra SMBIOS / EC fields
    static const char* const kEcVersions[] = {
        "1.00", "1.07", "2.11", "3.05"
    };
    static const char* const kSystemVersions[] = {
        "1.0", "A08", "F.12", "10.2.1"
    };
    copyStr(gProfile.ecFirmwareVersion, sizeof(gProfile.ecFirmwareVersion),
            pick(kEcVersions, 4));
    copyStr(gProfile.systemVersion, sizeof(gProfile.systemVersion),
            pick(kSystemVersions, 4));
    gProfile.wakeUpType = 6;        // power switch
    gProfile.chassisType = 10;      // notebook

    // Virtual NIC identity reported by the OS (the wire MAC is set separately).
    static const char* const kNicModels[] = {
        "Intel I219-V", "Realtek PCIe GbE", "Qualcomm Atheros AR8151"
    };
    copyStr(gProfile.nicModel, sizeof(gProfile.nicModel), pick(kNicModels, 3));

    // Storage identity
    static const char* const kDiskModels[] = {
        "Samsung SSD 970 EVO", "WDC WD10EZEX-08W", "Crucial CT500MX500",
        "Seagate ST1000DM010", "Kingston SA2000M8", "Intel SSDPEKNW010T8"
    };
    copyStr(gProfile.diskModel, sizeof(gProfile.diskModel), pick(kDiskModels, 6));
    randChars(gProfile.diskSerial, 14, kSerialSet, static_cast<int>(sizeof(kSerialSet) - 1));

    static const uint32_t kRamSizes[] = { 4096, 8192, 16384, 32768 };
    gProfile.ramMib = kRamSizes[randByte() % 4];

    rng_bytes(reinterpret_cast<uint8_t*>(&gProfile.machineId), 8);
    rng_bytes(reinterpret_cast<uint8_t*>(&gProfile.bootSeed), 4);
    gProfile.ready = true;

    // Permanent mode: reuse the identity stored on the disk when it is there.
    if (spoofLoadStored()) {
        logIdentity("[spoof] stored identity loaded from disk");
        return;
    }
    logIdentity("[spoof] new boot identity generated");
}

SpoofMode getSpoofMode() {
    return gMode;
}

void spoofSetTemporary() {
    if (gStoredPresent) {
        // Erase the stored sector so the next boot generates a fresh identity.
        SpoofSector empty = {};
        empty.version = 1;
        empty.mode = SPOOF_MODE_TEMPORARY;
        empty.size = sizeof(SystemSpoofProfile);
        empty.checksum = crc32(reinterpret_cast<const uint8_t*>(&empty.profile), empty.size);
        if (ownDisk() &&
            Disk::writeSectors(SPOOF_SECTOR, SPOOF_SECTORS, reinterpret_cast<const uint8_t*>(&empty))) {
            gStoredPresent = false;
        }
    }
    gMode = SPOOF_MODE_TEMPORARY;
    Serial::writeString("[spoof] a new identity at every start\n");
}

bool spoofSetPermanent() {
    if (!spoofStore(SPOOF_MODE_PERMANENT)) return false;
    gStoredPresent = true;
    char num[12];
    uint32_t v = SPOOF_SECTOR;
    int n = 0;
    do { num[n++] = static_cast<char>('0' + (v % 10)); v /= 10; } while (v);
    while (n < 11) num[n++] = '0';
    num[n] = '\0';
    // Reverse into num so the most significant digit is first.
    for (int i = 0, j = n - 1; i < j; i++, j--) { char t = num[i]; num[i] = num[j]; num[j] = t; }
    Serial::writeString("[spoof] identity stored on disk sector ");
    Serial::writeString(num);
    Serial::writeString("\n[spoof] this exact identity will be reused on every boot\n");
    return true;
}

bool spoofClearPermanent() {
    if (!ownDisk()) return false;
    SpoofSector empty = {};
    empty.version = 1;
    empty.mode = SPOOF_MODE_TEMPORARY;
    empty.size = sizeof(SystemSpoofProfile);
    empty.checksum = crc32(reinterpret_cast<const uint8_t*>(&empty.profile), empty.size);
    if (!Disk::writeSectors(SPOOF_SECTOR, SPOOF_SECTORS, reinterpret_cast<const uint8_t*>(&empty))) return false;
    gStoredPresent = false;
    gMode = SPOOF_MODE_TEMPORARY;
    Serial::writeString("[spoof] stored identity erased from disk\n");
    return true;
}

const SystemSpoofProfile& getSpoofProfile() {
    return gProfile;
}

// --- sanitized CPUID abstraction --------------------------------------------
//
// This is *not* a hardware trap. It is an OS-internal wrapper: any code that
// asks MrHakOS for CPU identity gets the spoofed profile. Attacker code that
// executes CPUID directly still sees real silicon, because x86 provides no
// non-virtualized way to intercept the instruction.
// ----------------------------------------------------------------------------
static void rawCpuid(uint32_t leaf, uint32_t subleaf,
                     uint32_t* eax, uint32_t* ebx, uint32_t* ecx, uint32_t* edx) {
    uint32_t a = leaf, c = subleaf;
    asm volatile("cpuid"
                 : "=a"(a), "=b"(*ebx), "=c"(*ecx), "=d"(*edx)
                 : "a"(a), "c"(c));
    *eax = a;
}

static void packVendor(const char* src, uint32_t* ebx, uint32_t* ecx, uint32_t* edx) {
    // CPUID leaf 0 ordering is EBX, EDX, ECX.
    const uint8_t* s = reinterpret_cast<const uint8_t*>(src);
    *ebx = (static_cast<uint32_t>(s[0]))       | (static_cast<uint32_t>(s[1]) << 8) |
           (static_cast<uint32_t>(s[2]) << 16) | (static_cast<uint32_t>(s[3]) << 24);
    *edx = (static_cast<uint32_t>(s[4]))       | (static_cast<uint32_t>(s[5]) << 8) |
           (static_cast<uint32_t>(s[6]) << 16) | (static_cast<uint32_t>(s[7]) << 24);
    *ecx = (static_cast<uint32_t>(s[8]))       | (static_cast<uint32_t>(s[9]) << 8) |
           (static_cast<uint32_t>(s[10]) << 16) | (static_cast<uint32_t>(s[11]) << 24);
}

void spoofCpuid(uint32_t leaf, uint32_t subleaf,
                uint32_t* eax, uint32_t* ebx, uint32_t* ecx, uint32_t* edx) {
    if (!eax || !ebx || !ecx || !edx) return;

    const SystemSpoofProfile& sp = gProfile;

    if (leaf == 0u) {
        // Max standard leaf and spoofed vendor string.
        *eax = 1u;
        packVendor(sp.cpuVendor, ebx, ecx, edx);
        return;
    }

    if (leaf == 1u) {
        // Spoofed CPU signature, but keep real feature bits.
        rawCpuid(leaf, subleaf, eax, ebx, ecx, edx);
        *eax = sp.cpuSignature;
        return;
    }

    if (leaf >= 0x80000002u && leaf <= 0x80000004u) {
        // Spoofed brand string across the three extended leaves.
        const uint8_t* b = reinterpret_cast<const uint8_t*>(sp.cpuBrand);
        int offset = static_cast<int>(leaf - 0x80000002u) * 16;
        *eax = (static_cast<uint32_t>(b[offset]))       | (static_cast<uint32_t>(b[offset+1]) << 8) |
               (static_cast<uint32_t>(b[offset+2]) << 16) | (static_cast<uint32_t>(b[offset+3]) << 24);
        *ebx = (static_cast<uint32_t>(b[offset+4]))     | (static_cast<uint32_t>(b[offset+5]) << 8) |
               (static_cast<uint32_t>(b[offset+6]) << 16) | (static_cast<uint32_t>(b[offset+7]) << 24);
        *ecx = (static_cast<uint32_t>(b[offset+8]))     | (static_cast<uint32_t>(b[offset+9]) << 8) |
               (static_cast<uint32_t>(b[offset+10]) << 16) | (static_cast<uint32_t>(b[offset+11]) << 24);
        *edx = (static_cast<uint32_t>(b[offset+12]))    | (static_cast<uint32_t>(b[offset+13]) << 8) |
               (static_cast<uint32_t>(b[offset+14]) << 16) | (static_cast<uint32_t>(b[offset+15]) << 24);
        return;
    }

    // All other leaves return real hardware capabilities.
    rawCpuid(leaf, subleaf, eax, ebx, ecx, edx);
}

// --- best-effort real-hardware identifier blocking -------------------------
//
// Some identifiers live in read-only firmware and cannot be erased. What we
// can do is erase any SMBIOS entry-point copy that the BIOS left in writable
// RAM/ROM-shadow, so real-mode or early-boot probes cannot find the tables.
// MrHakOS never builds its own SMBIOS/DMI interface; callers only see the
// spoof profile from getSpoofProfile().
// ----------------------------------------------------------------------------
static bool signatureMatch(volatile const uint8_t* p, const char* sig, int len) {
    for (int i = 0; i < len; i++) {
        if (p[i] != static_cast<uint8_t>(sig[i])) return false;
    }
    return true;
}

static void eraseSignatureRegion(uintptr_t start, uintptr_t end,
                                 const char* sig, int len) {
    volatile uint8_t* base = reinterpret_cast<volatile uint8_t*>(start);
    for (uintptr_t i = 0; i + len < (end - start); i++) {
        if (signatureMatch(base + i, sig, len)) {
            for (int j = 0; j < len; j++) base[i + j] = 0;
            // The BIOS area is usually write-protected ROM shadow, where the
            // write is silently dropped. Read back and report what happened.
            Serial::writeString(signatureMatch(base + i, sig, len)
                ? "[spoof] hardware signature is read-only, still present at 0x"
                : "[spoof] erased real-hardware signature at 0x");
            Serial::writeHex32(static_cast<uint32_t>(start + i));
            Serial::writeString("\n");
        }
    }
}

void blockRealHardwareReads() {
    // SMBIOS entry points: _SM_ (32-bit) and _SM3_ (64-bit).
    // They are normally in 0xF0000-0xFFFFF, sometimes in the EBDA.
    // Skip the legacy VGA framebuffer (0xA0000-0xBFFFF).
    eraseSignatureRegion(0x00080000, 0x0009FFFF, "_SM_", 4);
    eraseSignatureRegion(0x000F0000, 0x000FFFFF, "_SM_", 4);
    eraseSignatureRegion(0x000F0000, 0x000FFFFF, "_SM3_", 5);
    Serial::writeString("[spoof] SMBIOS signature scan done\n");
}
