#include <firmware.hpp>
#include <disk.hpp>
#include <string.hpp>
#include <serial.hpp>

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

    uint8_t sectorBuf[512];
    if (!Disk::readSectors(FIRMWARE_DIR_SECTOR, 1, sectorBuf)) {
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
