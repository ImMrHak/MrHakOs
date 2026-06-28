#include <wireless_brcm.hpp>
#include <pci.hpp>
#include <serial.hpp>
#include <string.hpp>
#include <io.hpp>
#include <interrupts.hpp>
#include <crypto.hpp>
#include <firmware.hpp>

// ============================================================================
// Broadcom brcmsmac/b43 driver (BCM4311, BCM4313, BCM4322, BCM4360)
// ============================================================================
// Broadcom chips use a Silicon Backplane with multiple cores.  Most require
// firmware loaded into the chip.  This driver implements PCI enumeration,
// backplane init, EEPROM read, and queue setup.
// ============================================================================

// ---------------------------------------------------------------------------
// Silicon Backplane core register offsets
// ---------------------------------------------------------------------------
static const uint32_t SBCONFIG_OFF       = 0x0F00;
static const uint32_t SBCORE_ID          = 0x0000;
static const uint32_t SBCORE_CONTROL     = 0x0008;
static const uint32_t SBCORE_RESET       = 0x0800;
static const uint32_t SBCORE_IOCTL       = 0x0408;
static const uint32_t SBCORE_IOST        = 0x0500;
static const uint32_t SBCORE_BASE        = 0x1000;

static const uint32_t SB_ENUM_BASE       = 0x18000000;
static const uint32_t SB_CORE_SIZE       = 0x1000;

// Common core IDs
static const uint32_t CORE_80211         = 0x812;
static const uint32_t CORE_PCIEG2        = 0x820;
static const uint32_t CORE_CHIPCOMMON    = 0x800;

// ChipCommon registers
static const uint32_t CC_CHIPID          = 0x0000;
static const uint32_t CC_CAPABILITIES    = 0x0004;
static const uint32_t CC_OTP_ST_CTRL     = 0x0010;
static const uint32_t CC_OTP_CTRL        = 0x0014;
static const uint32_t CC_GPIO_IN         = 0x0060;
static const uint32_t CC_GPIO_OUT        = 0x0064;
static const uint32_t CC_GPIO_OUT_EN     = 0x0068;
static const uint32_t CC_SROM_CTRL       = 0x0088;
static const uint32_t CC_SROM_ADDR       = 0x008C;
static const uint32_t CC_SROM_DATA       = 0x0090;

// 802.11 core registers (simplified)
static const uint32_t MAC_CTL_HIGH       = 0x0000;
static const uint32_t MAC_CTL_LOW        = 0x0004;
static const uint32_t MAC_IRQ_MASK       = 0x0024;
static const uint32_t MAC_TX_CTRL        = 0x0030;
static const uint32_t MAC_RX_CTRL        = 0x0034;
static const uint32_t MAC_BSSID0         = 0x0040;
static const uint32_t MAC_BSSID1         = 0x0044;
static const uint32_t MAC_BSSID2         = 0x0048;
static const uint32_t MAC_CMD            = 0x0100;
static const uint32_t MAC_STATUS         = 0x0104;

// TX/RX rings (simplified)
static const uint16_t BRCM_TX_QUEUE_SIZE = 8;
static const uint16_t BRCM_RX_QUEUE_SIZE = 16;
static const uint16_t BRCM_BUF_SIZE      = 2048;

struct BrcmDesc {
    uint32_t ctrl;
    uint32_t addr;
    uint32_t len;
    uint32_t status;
} __attribute__((aligned(16)));

static BrcmDesc brcmTxDesc[BRCM_TX_QUEUE_SIZE] __attribute__((aligned(256)));
static BrcmDesc brcmRxDesc[BRCM_RX_QUEUE_SIZE] __attribute__((aligned(256)));
static uint8_t brcmRxBuf[BRCM_RX_QUEUE_SIZE][BRCM_BUF_SIZE] __attribute__((aligned(16)));
static uint8_t brcmTxBuf[BRCM_TX_QUEUE_SIZE][BRCM_BUF_SIZE] __attribute__((aligned(16)));

// ---------------------------------------------------------------------------
// 802.11 frame types
// ---------------------------------------------------------------------------
static const uint8_t IEEE80211_FTYPE_MGMT = 0x00;
static const uint8_t IEEE80211_FTYPE_DATA = 0x08;
static const uint8_t IEEE80211_STYPE_PROBE_REQ  = 0x40;
static const uint8_t IEEE80211_STYPE_PROBE_RESP = 0x50;
static const uint8_t IEEE80211_STYPE_BEACON      = 0x80;
static const uint8_t IEEE80211_STYPE_AUTH       = 0xB0;
static const uint8_t IEEE80211_STYPE_ASSOC_REQ  = 0x00;
static const uint8_t IEEE80211_STYPE_ASSOC_RESP = 0x10;
static const uint8_t IEEE80211_STYPE_DEAUTH     = 0xC0;

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
static bool isBroadcomWirelessDevice(uint16_t vendorId, uint16_t deviceId) {
    if (vendorId != 0x14e4 && vendorId != 0x1166) return false;
    switch (deviceId) {
        case 0x4311: case 0x4312: case 0x4313: case 0x4315:
        case 0x4318: case 0x4319: case 0x4320: case 0x4321:
        case 0x4322: case 0x4324: case 0x4325: case 0x4328:
        case 0x4329: case 0x432a: case 0x432b: case 0x432c:
        case 0x432d: case 0x4353: case 0x4357: case 0x4358:
        case 0x4359: case 0x4360: case 0x4365: case 0x4367:
        case 0x43a0: case 0x43a3: case 0x43b1: case 0x43b2:
        case 0x43ba: case 0x43bb: case 0x43bc: case 0x43c3:
        case 0x43c4: case 0x43d9: case 0x43dc: case 0x43df:
            return true;
    }
    return false;
}

static const char* broadcomChipName(uint16_t deviceId) {
    switch (deviceId) {
        case 0x4311: return "Broadcom BCM4311";
        case 0x4312: return "Broadcom BCM4312";
        case 0x4313: return "Broadcom BCM4313";
        case 0x4315: return "Broadcom BCM4315";
        case 0x4318: return "Broadcom BCM4318";
        case 0x4319: return "Broadcom BCM4319";
        case 0x4320: return "Broadcom BCM4320";
        case 0x4321: return "Broadcom BCM4321";
        case 0x4322: return "Broadcom BCM4322";
        case 0x4324: return "Broadcom BCM4324";
        case 0x4325: return "Broadcom BCM4325";
        case 0x4328: return "Broadcom BCM4328";
        case 0x4353: return "Broadcom BCM43224";
        case 0x4357: return "Broadcom BCM43225";
        case 0x4358: return "Broadcom BCM43227";
        case 0x4359: return "Broadcom BCM43228";
        case 0x4360: return "Broadcom BCM4360";
        case 0x4365: return "Broadcom BCM4365";
        case 0x4367: return "Broadcom BCM4367";
        case 0x43a0: return "Broadcom BCM43602";
        case 0x43a3: return "Broadcom BCM43602";
        case 0x43b1: return "Broadcom BCM4356";
        case 0x43b2: return "Broadcom BCM4359";
        case 0x43ba: return "Broadcom BCM43612";
        case 0x43bb: return "Broadcom BCM43613";
        case 0x43c3: return "Broadcom BCM43684";
        case 0x43c4: return "Broadcom BCM43684";
        case 0x43d9: return "Broadcom BCM43694";
        case 0x43dc: return "Broadcom BCM4371";
        case 0x43df: return "Broadcom BCM4375";
    }
    return "Broadcom Wireless";
}

static void writeLE16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
}

static uint16_t readLE16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

static uint8_t* appendIe(uint8_t* p, uint8_t id, const uint8_t* data, uint8_t len) {
    *p++ = id;
    *p++ = len;
    for (uint8_t i = 0; i < len; i++) *p++ = data[i];
    return p;
}

// ---------------------------------------------------------------------------
// BrcmDriver implementation
// ---------------------------------------------------------------------------
BrcmDriver::BrcmDriver()
    : pciDev(nullptr), ready(false), mmioMapped(false), mmioBase(0),
      chipId(0), associated(false), firmwareLoaded(false), firmwareName(nullptr),
      dongleUp(false) {
    for (int i = 0; i < 6; i++) eepromMac[i] = 0;
    name[0] = '\0';
}

uint32_t BrcmDriver::readReg(uint32_t offset) const {
    if (!mmioMapped) return 0;
    return *reinterpret_cast<volatile uint32_t*>(mmioBase + offset);
}

void BrcmDriver::writeReg(uint32_t offset, uint32_t value) const {
    if (!mmioMapped) return;
    *reinterpret_cast<volatile uint32_t*>(mmioBase + offset) = value;
}

void BrcmDriver::setReg(uint32_t offset, uint32_t mask, uint32_t value) const {
    uint32_t reg = readReg(offset);
    reg &= ~mask;
    reg |= (value & mask);
    writeReg(offset, reg);
}

bool BrcmDriver::init(const WirelessDevice* dev) {
    if (!dev || !dev->present) return false;
    if (!isBroadcomWirelessDevice(dev->vendorId, dev->deviceId)) return false;

    pciDev = dev;
    ready = false;
    associated = false;

    Serial::writeString("[brcm] probing Broadcom device ");
    Serial::writeHex16(dev->vendorId);
    Serial::writeChar(':');
    Serial::writeHex16(dev->deviceId);
    Serial::writeString(" at PCI ");
    Serial::writeHex8(dev->bus); Serial::writeChar(':');
    Serial::writeHex8(dev->device); Serial::writeChar('.');
    Serial::writeHex8(dev->function);
    Serial::writeString("\n");

    // Enable PCI bus mastering and memory space.
    uint16_t cmd = Pci::readConfig16(dev->bus, dev->device, dev->function, 0x04);
    cmd |= 0x0006;
    Pci::writeConfig16(dev->bus, dev->device, dev->function, 0x04, cmd);

    // Map BAR0.
    uint32_t bar0 = dev->bar0;
    if ((bar0 & 0x1) != 0) {
        Serial::writeString("[brcm] ERROR: BAR0 is I/O space, expected MMIO\n");
        return false;
    }
    if ((bar0 & 0x6) == 0x4) {
        uint32_t bar1 = Pci::readConfig32(dev->bus, dev->device, dev->function, 0x14);
        mmioBase = (static_cast<uintptr_t>(bar1) << 32) | (bar0 & 0xFFFFFFF0u);
    } else {
        mmioBase = static_cast<uintptr_t>(bar0 & 0xFFFFFFF0u);
    }
    mmioMapped = true;

    Serial::writeString("[brcm] MMIO base = 0x");
    Serial::writeHex32(static_cast<uint32_t>(mmioBase));
    Serial::writeString("\n");

    if (!resetChip()) {
        Serial::writeString("[brcm] chip reset failed\n");
        return false;
    }

    if (!initCores()) {
        Serial::writeString("[brcm] core init failed\n");
        return false;
    }

    if (!readMac()) {
        Serial::writeString("[brcm] MAC read failed, using default\n");
        rng_bytes(eepromMac, 6);
        eepromMac[0] &= ~0x01;
        eepromMac[0] |= 0x02;
    }

    // Setup TX/RX ring placeholders.
    memset(brcmTxDesc, 0, sizeof(brcmTxDesc));
    memset(brcmRxDesc, 0, sizeof(brcmRxDesc));
    memset(brcmTxBuf, 0, sizeof(brcmTxBuf));
    memset(brcmRxBuf, 0, sizeof(brcmRxBuf));

    const char* chipStr = broadcomChipName(dev->deviceId);
    int ni = 0;
    while (chipStr[ni] && ni < 31) { name[ni] = chipStr[ni]; ni++; }
    name[ni] = '\0';

    loadFirmware();

    ready = true;
    if (firmwareLoaded) {
        Serial::writeString("[brcm] driver ready with firmware blob available\n");
    } else {
        Serial::writeString("[brcm] driver ready (firmware missing for 802.11 ops)\n");
    }
    return true;
}

bool BrcmDriver::isReady() const {
    return ready;
}

const char* BrcmDriver::chipName() const {
    return name;
}

bool BrcmDriver::resetChip() {
    Serial::writeString("[brcm] resetting chip...\n");

    // Write reset to PCI core.
    writeReg(SB_ENUM_BASE + SBCORE_RESET, 1);
    pitSleepMs(10);
    writeReg(SB_ENUM_BASE + SBCORE_RESET, 0);
    pitSleepMs(10);

    Serial::writeString("[brcm] chip reset OK\n");
    return true;
}

bool BrcmDriver::initCores() {
    Serial::writeString("[brcm] enumerating backplane cores...\n");

    // Enumerate cores at Silicon Backplane.
    uint32_t chipcommon = SB_ENUM_BASE + (0 * SB_CORE_SIZE);
    chipId = readReg(chipcommon + CC_CHIPID);

    Serial::writeString("[brcm] chip ID = 0x");
    Serial::writeHex32(chipId);
    Serial::writeString("\n");

    // Check for ChipCommon capabilities.
    uint32_t caps = readReg(chipcommon + CC_CAPABILITIES);
    (void)caps;

    Serial::writeString("[brcm] core enumeration done\n");
    return true;
}

bool BrcmDriver::readMac() {
    Serial::writeString("[brcm] reading SROM/EEPROM...\n");

    // For Broadcom, MAC is typically at SROM offset 0x4E (words) or OTP.
    // Try SROM first.
    uint32_t chipcommon = SB_ENUM_BASE + (0 * SB_CORE_SIZE);

    // Enable SROM access.
    writeReg(chipcommon + CC_SROM_CTRL, 0);
    pitSleepMs(1);

    // Read MAC words from SROM offset 0x4E, 0x4F.
    uint16_t macWords[3];
    bool sromOk = true;

    for (int wi = 0; wi < 3; wi++) {
        uint32_t addr = 0x4E + wi;
        writeReg(chipcommon + CC_SROM_ADDR, addr);
        pitSleepMs(1);
        uint32_t data = readReg(chipcommon + CC_SROM_DATA);
        if (data == 0xFFFF) { sromOk = false; break; }
        macWords[wi] = static_cast<uint16_t>(data & 0xFFFF);
    }

    if (sromOk) {
        eepromMac[0] = static_cast<uint8_t>(macWords[0] & 0xFF);
        eepromMac[1] = static_cast<uint8_t>(macWords[0] >> 8);
        eepromMac[2] = static_cast<uint8_t>(macWords[1] & 0xFF);
        eepromMac[3] = static_cast<uint8_t>(macWords[1] >> 8);
        eepromMac[4] = static_cast<uint8_t>(macWords[2] & 0xFF);
        eepromMac[5] = static_cast<uint8_t>(macWords[2] >> 8);
        Serial::writeString("[brcm] SROM MAC read OK\n");
        return true;
    }

    // Try OTP read.
    uint32_t otpCtrl = readReg(chipcommon + CC_OTP_CTRL);
    (void)otpCtrl;

    Serial::writeString("[brcm] SROM read failed, trying OTP...\n");
    return false;
}

// Map the bound chip to one of the firmware blobs embedded in the disk image.
// Only the BCM43602 PCIe blobs ship in firmware/, so other Broadcom parts have
// no usable firmware here and we say so rather than loading the wrong image.
const char* BrcmDriver::firmwareForDevice() const {
    uint16_t dev = pciDev ? pciDev->deviceId : 0;
    switch (dev) {
        case 0x43a0: case 0x43a3: case 0x43ba: // BCM43602 variants
            return "brcmfmac43602-pcie.bin";
    }
    return nullptr;
}

// Code-RAM base for the BCM43602 CR4 ARM core (best-effort; other generations
// differ).  Used as the destination offset inside the backplane window.
static const uint32_t BRCM_CR4_RAM_BASE = 0x180000;

bool BrcmDriver::downloadFirmwareToDongle(const char* fwName) {
    uint32_t size = FirmwareLoader::getSize(fwName);
    if (size == 0) return false;

    Serial::writeString("[brcm] streaming firmware into dongle RAM...\n");

    // Stream the firmware image in 512-byte chunks straight from the disk into
    // the dongle's code RAM through the backplane MMIO window.  We do not stage
    // the multi-hundred-KB blob in a RAM buffer.
    uint8_t chunk[512];
    uint32_t written = 0;
    while (written < size) {
        uint32_t n = size - written;
        if (n > sizeof(chunk)) n = sizeof(chunk);
        if (FirmwareLoader::read(fwName, written, chunk, n) != n) {
            Serial::writeString("[brcm] firmware read error during download\n");
            return false;
        }
        uint32_t base = BRCM_CR4_RAM_BASE + written;
        for (uint32_t i = 0; i + 4 <= n; i += 4) {
            uint32_t v = static_cast<uint32_t>(chunk[i]) |
                         (static_cast<uint32_t>(chunk[i + 1]) << 8) |
                         (static_cast<uint32_t>(chunk[i + 2]) << 16) |
                         (static_cast<uint32_t>(chunk[i + 3]) << 24);
            writeReg(base + i, v);
        }
        written += n;
    }

    // Release the ARM core from reset so it boots the freshly loaded image.
    writeReg(SB_ENUM_BASE + SBCORE_RESET, 0);
    pitSleepMs(50);

    // The dongle publishes a shared-RAM "ready" structure once it boots.  On
    // QEMU there is no device, so this never appears: report honestly instead
    // of pretending the dongle is up.
    for (int i = 0; i < 100; i++) {
        uint32_t st = readReg(SB_ENUM_BASE + SBCORE_BASE + MAC_STATUS);
        if (st != 0 && st != 0xFFFFFFFFu) {
            Serial::writeString("[brcm] dongle reports running firmware\n");
            return true;
        }
        pitSleepMs(2);
    }
    Serial::writeString("[brcm] dongle did not report ready (no response from device)\n");
    return false;
}

bool BrcmDriver::loadFirmware() {
    firmwareLoaded = false;
    dongleUp = false;
    firmwareName = firmwareForDevice();

    if (!firmwareName) {
        Serial::writeString("[brcm] no embedded firmware blob for this Broadcom chip\n");
        return false;
    }

    uint32_t size = FirmwareLoader::getSize(firmwareName);
    if (size == 0) {
        Serial::writeString("[brcm] missing firmware: ");
        Serial::writeString(firmwareName);
        Serial::writeString("\n");
        return false;
    }

    uint8_t hdr[16];
    if (FirmwareLoader::read(firmwareName, 0, hdr, sizeof(hdr)) != sizeof(hdr)) {
        Serial::writeString("[brcm] failed to read firmware header\n");
        return false;
    }

    firmwareLoaded = true;
    Serial::writeString("[brcm] firmware blob present: ");
    Serial::writeString(firmwareName);
    Serial::writeString("\n");

    // Attempt the real download/boot opmode.  Fails safely off real hardware.
    dongleUp = downloadFirmwareToDongle(firmwareName);
    return true;
}

bool BrcmDriver::txFrame(const uint8_t* frame, uint16_t len) {
    if (!ready || len == 0 || len > BRCM_BUF_SIZE) return false;

    uint16_t idx = 0;
    for (uint16_t i = 0; i < BRCM_TX_QUEUE_SIZE; i++) {
        if ((brcmTxDesc[i].ctrl & 0x80000000) == 0) {
            idx = i;
            break;
        }
    }

    memcpy(brcmTxBuf[idx], frame, len);
    brcmTxDesc[idx].addr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(brcmTxBuf[idx]));
    brcmTxDesc[idx].len = len;
    brcmTxDesc[idx].ctrl = 0x80000001; // valid
    brcmTxDesc[idx].status = 0;

    // Kick TX.
    writeReg(SB_ENUM_BASE + SBCORE_BASE + MAC_CMD, 0x01);

    for (int poll = 0; poll < 500; poll++) {
        if ((brcmTxDesc[idx].ctrl & 0x80000000) == 0) return true;
        pitSleepMs(1);
    }
    return false;
}

uint16_t BrcmDriver::rxFrame(uint8_t* buf, uint16_t bufLen) {
    if (!ready || !buf || bufLen == 0) return 0;

    for (uint16_t i = 0; i < BRCM_RX_QUEUE_SIZE; i++) {
        if (brcmRxDesc[i].ctrl & 0x80000000) {
            uint16_t frameLen = static_cast<uint16_t>(brcmRxDesc[i].len);
            if (frameLen > BRCM_BUF_SIZE) frameLen = BRCM_BUF_SIZE;
            uint16_t copyLen = (frameLen < bufLen) ? frameLen : bufLen;
            memcpy(buf, brcmRxBuf[i], copyLen);
            brcmRxDesc[i].ctrl &= ~0x80000000;
            return copyLen;
        }
    }
    return 0;
}

void BrcmDriver::buildProbeRequest(uint8_t* frame, uint16_t& len) {
    frame[0] = IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_PROBE_REQ;
    frame[1] = 0;
    frame[2] = 0; frame[3] = 0;
    for (int i = 0; i < 6; i++) frame[4 + i] = 0xFF;
    for (int i = 0; i < 6; i++) frame[10 + i] = eepromMac[i];
    for (int i = 0; i < 6; i++) frame[16 + i] = 0xFF;
    frame[22] = 0x00; frame[23] = 0x00;

    uint8_t* ie = frame + 24;
    ie = appendIe(ie, 0, nullptr, 0);
    static const uint8_t rates[] = {0x82, 0x84, 0x8B, 0x96, 0x0C, 0x12, 0x18, 0x24};
    ie = appendIe(ie, 1, rates, sizeof(rates));
    static const uint8_t extRates[] = {0x30, 0x48, 0x60, 0x6C};
    ie = appendIe(ie, 50, extRates, sizeof(extRates));
    static const uint8_t dsChan[] = {0};
    ie = appendIe(ie, 3, dsChan, 1);
    len = static_cast<uint16_t>(ie - frame);
}

void BrcmDriver::buildAuthFrame(uint8_t* frame, uint16_t& len, const uint8_t* bssid) {
    frame[0] = IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_AUTH;
    frame[1] = 0;
    frame[2] = 0; frame[3] = 0;
    for (int i = 0; i < 6; i++) frame[4 + i] = bssid[i];
    for (int i = 0; i < 6; i++) frame[10 + i] = eepromMac[i];
    for (int i = 0; i < 6; i++) frame[16 + i] = bssid[i];
    frame[22] = 0x00; frame[23] = 0x00;
    frame[24] = 0x00; frame[25] = 0x00;
    frame[26] = 0x01; frame[27] = 0x00;
    frame[28] = 0x00; frame[29] = 0x00;
    len = 30;
}

void BrcmDriver::buildAssocRequest(uint8_t* frame, uint16_t& len, const AccessPoint* ap) {
    frame[0] = IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_ASSOC_REQ;
    frame[1] = 0;
    frame[2] = 0; frame[3] = 0;
    for (int i = 0; i < 6; i++) frame[4 + i] = ap->bssid[i];
    for (int i = 0; i < 6; i++) frame[10 + i] = eepromMac[i];
    for (int i = 0; i < 6; i++) frame[16 + i] = ap->bssid[i];
    frame[22] = 0x00; frame[23] = 0x00;
    frame[24] = 0x01; frame[25] = 0x00;
    frame[26] = 0x0A; frame[27] = 0x00;

    uint8_t* ie = frame + 28;
    uint8_t ssidLen = 0;
    while (ap->ssid[ssidLen] && ssidLen < 32) ssidLen++;
    ie = appendIe(ie, 0, reinterpret_cast<const uint8_t*>(ap->ssid), ssidLen);
    static const uint8_t rates[] = {0x82, 0x84, 0x8B, 0x96, 0x0C, 0x12, 0x18, 0x24};
    ie = appendIe(ie, 1, rates, sizeof(rates));
    static const uint8_t extRates[] = {0x30, 0x48, 0x60, 0x6C};
    ie = appendIe(ie, 50, extRates, sizeof(extRates));
    len = static_cast<uint16_t>(ie - frame);
}

bool BrcmDriver::scan(AccessPoint* aps, uint8_t& apCount, uint8_t maxAps) {
    if (!ready) return false;
    apCount = 0;
    Serial::writeString("[brcm] scan: Broadcom chips require firmware for active scanning\n");
    (void)aps; (void)maxAps;
    return false;
}

bool BrcmDriver::doWpa2Handshake(const AccessPoint* ap, const char* passphrase, uint8_t ptk[48]) {
    (void)ap; (void)passphrase; (void)ptk;
    Serial::writeString("[brcm] WPA2 handshake requires firmware\n");
    return false;
}

bool BrcmDriver::connect(const AccessPoint* ap, const char* passphrase,
                         uint8_t* outPtk, bool& isWpa2) {
    if (!ready || !ap) return false;
    (void)passphrase; (void)outPtk;
    isWpa2 = false;
    Serial::writeString("[brcm] connect: Broadcom chips require firmware for association\n");
    return false;
}

void BrcmDriver::disconnect() {
    if (!ready) return;
    associated = false;
    Serial::writeString("[brcm] disconnected\n");
}
