#include <disk.hpp>
#include <io.hpp>
#include <serial.hpp>

// Primary IDE channel ports
static const uint16_t ATA_DATA       = 0x1F0;
static const uint16_t ATA_FEATURES   = 0x1F1;
static const uint16_t ATA_SECT_COUNT = 0x1F2;
static const uint16_t ATA_LBA_LO     = 0x1F3;
static const uint16_t ATA_LBA_MID    = 0x1F4;
static const uint16_t ATA_LBA_HI     = 0x1F5;
static const uint16_t ATA_DRIVE      = 0x1F6;
static const uint16_t ATA_COMMAND    = 0x1F7;
static const uint16_t ATA_STATUS     = 0x1F7;
static const uint16_t ATA_ALT_STATUS = 0x3F6;

// Status bits
static const uint8_t ATA_SR_BSY  = 0x80;
static const uint8_t ATA_SR_DRDY = 0x40;
static const uint8_t ATA_SR_DF   = 0x20;
static const uint8_t ATA_SR_DSC  = 0x10;
static const uint8_t ATA_SR_DRQ  = 0x08;
static const uint8_t ATA_SR_CORR = 0x04;
static const uint8_t ATA_SR_IDX  = 0x02;
static const uint8_t ATA_SR_ERR  = 0x01;

// Commands
static const uint8_t ATA_CMD_READ_SECTORS  = 0x20;
static const uint8_t ATA_CMD_WRITE_SECTORS = 0x30;
static const uint8_t ATA_CMD_IDENTIFY      = 0xEC;
static const uint8_t ATA_CMD_CACHE_FLUSH   = 0xE7;

bool Disk::initialized = false;
bool Disk::diskPresent = false;

bool Disk::init() {
    if (initialized) return diskPresent;
    initialized = true;

    // Wait for any pending operation to finish.
    waitBusy();

    // Select master drive (LBA mode).
    outb(ATA_DRIVE, 0xE0);
    io_wait();

    // Send IDENTIFY command to check if a drive is present.
    outb(ATA_FEATURES, 0);
    outb(ATA_SECT_COUNT, 0);
    outb(ATA_LBA_LO, 0);
    outb(ATA_LBA_MID, 0);
    outb(ATA_LBA_HI, 0);
    outb(ATA_COMMAND, ATA_CMD_IDENTIFY);
    io_wait();

    // Check if drive exists by reading status.
    uint8_t status = inb(ATA_STATUS);
    if (status == 0) {
        Serial::writeString("[disk] no primary master drive detected\n");
        diskPresent = false;
        return false;
    }

    // Wait for BSY to clear or ERR to set.
    for (int timeout = 0; timeout < 10000; timeout++) {
        status = inb(ATA_STATUS);
        if (status & ATA_SR_ERR) {
            Serial::writeString("[disk] IDENTIFY error\n");
            diskPresent = false;
            return false;
        }
        if (!(status & ATA_SR_BSY)) {
            break;
        }
        io_wait();
    }

    // Check LBA mid/hi for non-zero (would indicate ATAPI).
    uint8_t mid = inb(ATA_LBA_MID);
    uint8_t hi  = inb(ATA_LBA_HI);
    if (mid != 0 || hi != 0) {
        Serial::writeString("[disk] ATAPI drive not supported\n");
        diskPresent = false;
        return false;
    }

    // Wait for DRDY.
    for (int timeout = 0; timeout < 10000; timeout++) {
        status = inb(ATA_STATUS);
        if (status & ATA_SR_DRDY) {
            diskPresent = true;
            break;
        }
        if (status & ATA_SR_ERR) {
            diskPresent = false;
            break;
        }
        io_wait();
    }

    if (diskPresent) {
        // Read the 256 words of IDENTIFY data (and discard).
        for (int i = 0; i < 256; i++) {
            inw(ATA_DATA);
        }
        Serial::writeString("[disk] primary master ATA drive ready\n");
    }

    return diskPresent;
}

bool Disk::present() {
    if (!initialized) init();
    return diskPresent;
}

bool Disk::waitBusy() {
    for (int timeout = 0; timeout < 30000; timeout++) {
        uint8_t status = inb(ATA_STATUS);
        if (!(status & ATA_SR_BSY)) return true;
        io_wait();
    }
    return false;
}

bool Disk::waitDRQ() {
    for (int timeout = 0; timeout < 30000; timeout++) {
        uint8_t status = inb(ATA_STATUS);
        if (status & ATA_SR_ERR) return false;
        if (status & ATA_SR_DRQ) return true;
        io_wait();
    }
    return false;
}

void Disk::readSectorData(uint8_t* buf) {
    uint16_t* wbuf = reinterpret_cast<uint16_t*>(buf);
    for (int i = 0; i < 256; i++) {
        wbuf[i] = inw(ATA_DATA);
    }
}

void Disk::writeSectorData(const uint8_t* buf) {
    const uint16_t* wbuf = reinterpret_cast<const uint16_t*>(buf);
    for (int i = 0; i < 256; i++) {
        outw(ATA_DATA, wbuf[i]);
    }
}

// After issuing a WRITE command the drive raises DRQ when it can accept data.
// Some drives also raise DRDY between sectors; wait for the data window only.
bool Disk::waitReadyToWrite() {
    for (int timeout = 0; timeout < 30000; timeout++) {
        uint8_t status = inb(ATA_STATUS);
        if (status & ATA_SR_ERR) return false;
        if (status & ATA_SR_DRQ) return true;
        io_wait();
    }
    return false;
}

bool Disk::readSectors(uint32_t lba, uint8_t count, uint8_t* buf) {
    if (!diskPresent || count == 0 || count > 255 || !buf) return false;

    for (uint8_t s = 0; s < count; s++) {
        uint32_t sector = lba + s;

        // Wait for drive to be ready.
        if (!waitBusy()) return false;

        // Select master drive, LBA28.
        outb(ATA_DRIVE, 0xE0 | static_cast<uint8_t>((sector >> 24) & 0x0F));
        io_wait();

        // Send parameters.
        outb(ATA_FEATURES, 0);
        outb(ATA_SECT_COUNT, 1);
        outb(ATA_LBA_LO, static_cast<uint8_t>(sector & 0xFF));
        outb(ATA_LBA_MID, static_cast<uint8_t>((sector >> 8) & 0xFF));
        outb(ATA_LBA_HI, static_cast<uint8_t>((sector >> 16) & 0xFF));

        // Issue read command.
        outb(ATA_COMMAND, ATA_CMD_READ_SECTORS);
        io_wait();

        // Wait for data ready.
        if (!waitDRQ()) return false;

        // Read 512 bytes.
        readSectorData(buf + (s * 512));

        // Wait for command completion.
        if (!waitBusy()) return false;
    }

    return true;
}

bool Disk::writeSectors(uint32_t lba, uint8_t count, const uint8_t* buf) {
    if (!diskPresent || count == 0 || count > 255 || !buf) return false;

    for (uint8_t s = 0; s < count; s++) {
        uint32_t sector = lba + s;

        // Wait for drive to be ready.
        if (!waitBusy()) return false;

        // Select master drive, LBA28.
        outb(ATA_DRIVE, 0xE0 | static_cast<uint8_t>((sector >> 24) & 0x0F));
        io_wait();

        // Send parameters.
        outb(ATA_FEATURES, 0);
        outb(ATA_SECT_COUNT, 1);
        outb(ATA_LBA_LO, static_cast<uint8_t>(sector & 0xFF));
        outb(ATA_LBA_MID, static_cast<uint8_t>((sector >> 8) & 0xFF));
        outb(ATA_LBA_HI, static_cast<uint8_t>((sector >> 16) & 0xFF));

        // Issue write command.
        outb(ATA_COMMAND, ATA_CMD_WRITE_SECTORS);
        io_wait();

        // Wait for the drive to accept data.
        if (!waitReadyToWrite()) return false;

        // Write 512 bytes.
        writeSectorData(buf + (s * 512));

        // Wait for the write to finish before the next sector.
        if (!waitBusy()) return false;
    }

    // Flush the drive cache so the data survives a power loss.
    if (!waitBusy()) return false;
    outb(ATA_DRIVE, 0xE0);
    io_wait();
    outb(ATA_COMMAND, ATA_CMD_CACHE_FLUSH);
    io_wait();
    return waitBusy();
}
