#include <firmware.hpp>
#include <disk.hpp>
#include <string.hpp>
#include <serial.hpp>
#include <filesystem.hpp>
#include <text.hpp>

bool FirmwareLoader::initialized = false;
bool FirmwareLoader::dirValid = false;
FirmwareDir FirmwareLoader::directory;

static void serialWriteDec(uint32_t v) {
    char num[12];
    for (int i = 0; i < 11; i++) num[i] = '0';
    num[11] = '\0';
    int pos = 10;
    if (v == 0) { num[pos--] = '0'; }
    while (v > 0 && pos >= 0) {
        num[pos--] = '0' + (v % 10);
        v /= 10;
    }
    Serial::writeString(num + pos + 1);
}

bool FirmwareLoader::init() {
    if (initialized) return dirValid;
    initialized = true;
    dirValid = false;

    if (!Disk::init()) {
        Serial::writeString("[firmware] disk not available\n");
        return false;
    }

    uint8_t sectorBuf[FIRMWARE_DIR_SECTORS * 512];
    if (!Disk::readSectors(FIRMWARE_DIR_SECTOR, FIRMWARE_DIR_SECTORS, sectorBuf)) {
        Serial::writeString("[firmware] failed to read directory sector\n");
        return false;
    }

    const char* magic = reinterpret_cast<const char*>(sectorBuf);
    if (magic[0] != 'M' || magic[1] != 'R' || magic[2] != 'H' ||
        magic[3] != 'K' || magic[4] != 'F' || magic[5] != 'W') {
        Serial::writeString("[firmware] no firmware directory found on disk\n");
        return false;
    }

    for (uint32_t i = 0; i < 8; i++) directory.magic[i] = magic[i];
    directory.version = *reinterpret_cast<uint32_t*>(sectorBuf + 8);
    directory.count = *reinterpret_cast<uint32_t*>(sectorBuf + 12);

    if (directory.version != 1) {
        Serial::writeString("[firmware] unsupported directory version\n");
        return false;
    }
    if (directory.count > FIRMWARE_MAX_ENTRIES) {
        Serial::writeString("[firmware] too many entries\n");
        return false;
    }

    uint8_t* entryPtr = sectorBuf + 16;
    for (uint32_t i = 0; i < directory.count; i++) {
        FirmwareEntry& e = directory.entries[i];
        for (uint32_t n = 0; n < FIRMWARE_MAX_NAME_LEN; n++) {
            e.name[n] = static_cast<char>(entryPtr[n]);
        }
        e.name[FIRMWARE_MAX_NAME_LEN - 1] = '\0';
        e.offset = *reinterpret_cast<uint32_t*>(entryPtr + FIRMWARE_MAX_NAME_LEN);
        e.size = *reinterpret_cast<uint32_t*>(entryPtr + FIRMWARE_MAX_NAME_LEN + 4);
        entryPtr += FIRMWARE_MAX_NAME_LEN + 8;
    }

    dirValid = true;
    Serial::writeString("[firmware] directory loaded, ");
    serialWriteDec(directory.count);
    Serial::writeString(" file(s)\n");
    return true;
}

bool FirmwareLoader::available() {
    if (!initialized) init();
    return dirValid;
}

uint32_t FirmwareLoader::getSize(const char* name) {
    if (!available() || !name) return 0;
    for (uint32_t i = 0; i < directory.count; i++) {
        if (strcmp(directory.entries[i].name, name) == 0) {
            return directory.entries[i].size;
        }
    }
    return 0;
}

uint32_t FirmwareLoader::read(const char* name, uint32_t fileOffset,
                              uint8_t* buf, uint32_t bytes) {
    if (!available() || !name || !buf || bytes == 0) return 0;

    const FirmwareEntry* entry = nullptr;
    for (uint32_t i = 0; i < directory.count; i++) {
        if (strcmp(directory.entries[i].name, name) == 0) {
            entry = &directory.entries[i];
            break;
        }
    }

    if (!entry) {
        Serial::writeString("[firmware] not found: ");
        Serial::writeString(name);
        Serial::writeString("\n");
        return 0;
    }
    if (entry->size > FIRMWARE_MAX_SIZE || fileOffset >= entry->size) return 0;
    if (bytes > entry->size - fileOffset) bytes = entry->size - fileOffset;

    uint8_t tempBuf[512];
    uint32_t copied = 0;
    uint32_t startSector = fileOffset / 512;
    uint32_t sectorOffset = fileOffset % 512;
    uint32_t sectors = (sectorOffset + bytes + 511) / 512;

    for (uint32_t s = 0; s < sectors; s++) {
        if (!Disk::readSectors(entry->offset + startSector + s, 1, tempBuf)) {
            Serial::writeString("[firmware] read error at sector ");
            serialWriteDec(entry->offset + startSector + s);
            Serial::writeString("\n");
            return copied;
        }

        uint32_t off = (s == 0) ? sectorOffset : 0;
        uint32_t toCopy = bytes - copied;
        if (toCopy > 512 - off) toCopy = 512 - off;
        for (uint32_t b = 0; b < toCopy; b++) {
            buf[copied + b] = tempBuf[off + b];
        }
        copied += toCopy;
    }
    return copied;
}

uint32_t FirmwareLoader::load(const char* name, uint8_t* buf, uint32_t bufSize) {
    if (!available() || !name || !buf || bufSize == 0) return 0;

    uint32_t size = getSize(name);
    if (size == 0) return 0;
    if (size > bufSize) {
        Serial::writeString("[firmware] buffer too small for ");
        Serial::writeString(name);
        Serial::writeString("\n");
        return 0;
    }

    uint32_t copied = read(name, 0, buf, size);
    Serial::writeString("[firmware] loaded ");
    Serial::writeString(name);
    Serial::writeString(" (");
    serialWriteDec(copied);
    Serial::writeString(" bytes)\n");
    return copied;
}

// The GRUB loader leaves the address of the files it carries here (see
// longmode_boot.asm): a list of { name[48], size, unpacked size or 0, padding to
// 64, data... padded to 16 }, see scripts/build/pack_wifi.py.
static const uint32_t PACK_POINTER = 0x4FFFF0;
extern "C" void unpack(const uint8_t* in, uint8_t* out, uint32_t size, uint16_t* prob); // src/boot/unlzma.cpp

static bool unpackTo(Buffer& out, const char* in, uint32_t size) {
    out.release();
    uint16_t* room = static_cast<uint16_t*>(kmallocAny(16384));
    out.data = static_cast<char*>(kmallocAny(size + 1));
    if (room && out.data) {
        unpack(reinterpret_cast<const uint8_t*>(in), reinterpret_cast<uint8_t*>(out.data), size, room);
        out.data[size] = '\0';
        out.len = size;
        out.cap = size + 1;
    } else out.release();
    kfree(room);
    return out.len != 0;
}

bool FirmwareLoader::loadAll(const char* name, Buffer& out) {
    char path[96];
    formatText(path, sizeof(path), "/lib/firmware/%s/%s", memcmp(name, "iwlwifi", 7) && memcmp(name, "ibt-", 4) ? "mediatek" : "intel", name);
    if (!g_fs.read(path, out) && out.len) return true;
    out.clear();
    const uint32_t* pointer = reinterpret_cast<const uint32_t*>(static_cast<uintptr_t>(PACK_POINTER));
    if (fromGrub && pointer[0] == 0x4B505746) {
        const char* p = reinterpret_cast<const char*>(static_cast<uintptr_t>(pointer[1]));
        while (*p) {
            uint32_t size = *reinterpret_cast<const uint32_t*>(p + 48);
            uint32_t whole = *reinterpret_cast<const uint32_t*>(p + 52);
            if (!strcmp(p, name)) return whole ? unpackTo(out, p + 64, whole) : out.append(p + 64, size);
            p += 64 + ((size + 15) & ~15u);
        }
    }
    uint32_t size = getSize(name);
    if (!size || size > FIRMWARE_MAX_SIZE) return false;
    uint8_t part[4096];
    for (uint32_t at = 0; at < size;) {
        uint32_t n = read(name, at, part, sizeof(part));
        if (!n || !out.append(part, n)) { out.release(); return false; }
        at += n;
    }
    return true;
}
bool FirmwareLoader::fromGrub = false;
