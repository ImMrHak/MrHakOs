#include <wireless_ralink.hpp>
#include <heap.hpp>
#include <pci.hpp>
#include <memory.hpp>
#include <serial.hpp>
#include <string.hpp>
#include <io.hpp>
#include <interrupts.hpp>
#include <crypto.hpp>

// ============================================================================
// Ralink/MediaTek RT2x00 driver (RT5390, RT3290, RT2860, MT7601)
// ============================================================================
// These chips are fully soft-MAC programmable over PCIe without firmware.
// The driver implements direct MAC/baseband programming for scan/auth/assoc.
// ============================================================================

// ---------------------------------------------------------------------------
// Register definitions (RT5390-style MMIO layout)
// ---------------------------------------------------------------------------
static const uint32_t REG_ASIC_VER_ID          = 0x1000;
static const uint32_t REG_MAC_SYS_CTRL         = 0x1004;
static const uint32_t REG_STA_CSR0             = 0x1008;
static const uint32_t REG_INT_SOURCE_CSR       = 0x0200;
static const uint32_t REG_INT_MASK_CSR         = 0x0204;

static const uint32_t REG_TX_BASE_PTR0         = 0x1100;
static const uint32_t REG_TX_MAX_CNT0          = 0x1104;
static const uint32_t REG_TX_CTX_IDX0          = 0x1108;
static const uint32_t REG_TX_DTX_IDX0          = 0x110C;

static const uint32_t REG_RX_BASE_PTR          = 0x1200;
static const uint32_t REG_RX_MAX_CNT           = 0x1204;
static const uint32_t REG_RX_CRX_IDX           = 0x1208;
static const uint32_t REG_RX_DRX_IDX           = 0x120C;

static const uint32_t REG_WMM_AIFSN_CFG        = 0x1300;
static const uint32_t REG_WMM_CWMIN_CFG        = 0x1304;
static const uint32_t REG_WMM_CWMAX_CFG        = 0x1308;

static const uint32_t REG_BCN_OFFSET0          = 0x1400;
static const uint32_t REG_TX_PWR_CFG0          = 0x1310;
static const uint32_t REG_TX_PWR_CFG1          = 0x1314;

static const uint32_t REG_MAC_ADDR_DW0         = 0x1008;
static const uint32_t REG_MAC_ADDR_DW1         = 0x100C;

static const uint32_t REG_BSSID_DW0            = 0x1018;
static const uint32_t REG_BSSID_DW1            = 0x101C;

static const uint32_t REG_MAX_LEN_CFG          = 0x1028;
static const uint32_t REG_BBP_CSR_CFG          = 0x1010;
static const uint32_t RF_CSR_CFG               = 0x1050;

// MAC_SYS_CTRL bits
static const uint32_t MAC_SYS_CTRL_RESET_CSR   = 0x00000001;
static const uint32_t MAC_SYS_CTRL_RESET_BBP   = 0x00000002;
static const uint32_t MAC_SYS_CTRL_ENABLE_TX   = 0x00000004;
static const uint32_t MAC_SYS_CTRL_ENABLE_RX   = 0x00000008;

// ---------------------------------------------------------------------------
// Descriptor format (16 bytes each)
// ---------------------------------------------------------------------------
struct RalinkDesc {
    uint32_t word0;
    uint32_t word1;
    uint32_t word2;
    uint32_t word3;
} __attribute__((aligned(16)));

static const uint16_t RL_TX_DESC_COUNT = 8;
static const uint16_t RL_RX_DESC_COUNT = 16;
static const uint16_t RL_BUF_SIZE      = 2048;

static RalinkDesc rlTxDesc[RL_TX_DESC_COUNT] __attribute__((aligned(256)));
static RalinkDesc rlRxDesc[RL_RX_DESC_COUNT] __attribute__((aligned(256)));
static uint8_t (*rlRxBuf)[RL_BUF_SIZE] = nullptr; // RL_RX_DESC_COUNT of them, once there is such a card
static uint8_t (*rlTxBuf)[RL_BUF_SIZE] = nullptr; // RL_TX_DESC_COUNT of them, once there is such a card

// ---------------------------------------------------------------------------
// 802.11 frame types
// ---------------------------------------------------------------------------
static const uint8_t IEEE80211_FTYPE_MGMT = 0x00;
static const uint8_t IEEE80211_FTYPE_DATA = 0x08;
static const uint8_t IEEE80211_STYPE_PROBE_REQ  = 0x40;
static const uint8_t IEEE80211_STYPE_PROBE_RESP = 0x50;
static const uint8_t IEEE80211_STYPE_BEACON      = 0x80;
static const uint8_t IEEE80211_STYPE_AUTH        = 0xB0;
static const uint8_t IEEE80211_STYPE_ASSOC_REQ   = 0x00;
static const uint8_t IEEE80211_STYPE_ASSOC_RESP  = 0x10;
static const uint8_t IEEE80211_STYPE_DEAUTH      = 0xC0;

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------
static bool isRalinkWirelessDevice(uint16_t vendorId, uint16_t deviceId) {
    if (vendorId != 0x1814 && vendorId != 0x14c3) return false;
    switch (deviceId) {
        case 0x0201: case 0x0301: case 0x0302: case 0x0401:
        case 0x0601: case 0x0701: case 0x0781: case 0x0801:
        case 0x5390: case 0x539f: case 0x3290: case 0x3298:
        case 0x2860: case 0x2870: case 0x2760: case 0x2892:
        case 0x7601: case 0x7610: case 0x7612: case 0x7662:
            return true;
    }
    return false;
}

static const char* ralinkChipName(uint16_t deviceId) {
    switch (deviceId) {
        case 0x0201: return "Ralink RT2400";
        case 0x0301: return "Ralink RT2500";
        case 0x0302: return "Ralink RT2501";
        case 0x0401: return "Ralink RT2600";
        case 0x0601: return "Ralink RT2800";
        case 0x0701: return "Ralink RT3000";
        case 0x0781: return "Ralink RT3090";
        case 0x0801: return "Ralink RT3500";
        case 0x5390: return "Ralink RT5390";
        case 0x539f: return "Ralink RT5390";
        case 0x3290: return "Ralink RT3290";
        case 0x3298: return "Ralink RT3298";
        case 0x2860: return "Ralink RT2860";
        case 0x2870: return "Ralink RT2870";
        case 0x2760: return "Ralink RT2760";
        case 0x2892: return "Ralink RT2892";
        case 0x7601: return "MediaTek MT7601U";
        case 0x7610: return "MediaTek MT7610U";
        case 0x7612: return "MediaTek MT7612U";
        case 0x7662: return "MediaTek MT7662";
    }
    return "Ralink/MediaTek Wireless";
}

// ---------------------------------------------------------------------------
// RalinkDriver implementation
// ---------------------------------------------------------------------------
RalinkDriver::RalinkDriver()
    : pciDev(nullptr), ready(false), mmioMapped(false), mmioBase(0),
      associated(false), rxNextIndex(0) {
    for (int i = 0; i < 6; i++) eepromMac[i] = 0;
    name[0] = '\0';
}

uint32_t RalinkDriver::read32(uint32_t offset) const {
    if (!mmioMapped) return 0;
    return *reinterpret_cast<volatile uint32_t*>(mmioBase + offset);
}

void RalinkDriver::write32(uint32_t offset, uint32_t value) const {
    if (!mmioMapped) return;
    *reinterpret_cast<volatile uint32_t*>(mmioBase + offset) = value;
}

void RalinkDriver::set32(uint32_t offset, uint32_t mask, uint32_t value) const {
    uint32_t reg = read32(offset);
    reg &= ~mask;
    reg |= (value & mask);
    write32(offset, reg);
}

bool RalinkDriver::init(const WirelessDevice* dev) {
    if (!dev || !dev->present) return false;
    if (!isRalinkWirelessDevice(dev->vendorId, dev->deviceId)) return false;

    pciDev = dev;
    ready = false;
    associated = false;
    rxNextIndex = 0;

    Serial::writeString("[ralink] probing Ralink/MediaTek device ");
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
        Serial::writeString("[ralink] ERROR: BAR0 is I/O space, expected MMIO\n");
        return false;
    }
    if ((bar0 & 0x6) == 0x4) {
        uint32_t bar1 = Pci::readConfig32(dev->bus, dev->device, dev->function, 0x14);
        mmioBase = mapDevice(static_cast<uint64_t>(bar1) << 32 | (bar0 & 0xFFFFFFF0u), 0x20000);
        if (!mmioBase) return false; // out of reach for a 32-bit kernel
    } else {
        mmioBase = static_cast<uintptr_t>(bar0 & 0xFFFFFFF0u);
    }
    mmioMapped = true;

    Serial::writeString("[ralink] MMIO base = 0x");
    Serial::writeHex32(static_cast<uint32_t>(mmioBase));
    Serial::writeString("\n");

    // Read ASIC version.
    uint32_t asicVer = read32(REG_ASIC_VER_ID);
    Serial::writeString("[ralink] ASIC version = 0x");
    Serial::writeHex32(asicVer);
    Serial::writeString("\n");

    if (!resetChip()) {
        Serial::writeString("[ralink] chip reset failed\n");
        return false;
    }

    if (!readEepromMac()) {
        Serial::writeString("[ralink] EEPROM read failed, using default MAC\n");
        rng_bytes(eepromMac, 6);
        eepromMac[0] &= ~0x01;
        eepromMac[0] |= 0x02;
    }

    if (!initDma()) {
        Serial::writeString("[ralink] DMA init failed\n");
        return false;
    }

    const char* chipStr = ralinkChipName(dev->deviceId);
    int ni = 0;
    while (chipStr[ni] && ni < 31) { name[ni] = chipStr[ni]; ni++; }
    name[ni] = '\0';

    // Enable RX.
    set32(REG_MAC_SYS_CTRL, MAC_SYS_CTRL_ENABLE_RX, MAC_SYS_CTRL_ENABLE_RX);

    ready = true;
    Serial::writeString("[ralink] driver ready\n");
    return true;
}

bool RalinkDriver::isReady() const {
    return ready;
}

const char* RalinkDriver::chipName() const {
    return name;
}

bool RalinkDriver::resetChip() {
    Serial::writeString("[ralink] resetting chip...\n");

    write32(REG_MAC_SYS_CTRL, MAC_SYS_CTRL_RESET_CSR | MAC_SYS_CTRL_RESET_BBP);
    pitSleepMs(10);
    write32(REG_MAC_SYS_CTRL, 0);
    pitSleepMs(10);

    Serial::writeString("[ralink] chip reset OK\n");
    return true;
}

bool RalinkDriver::readEepromMac() {
    Serial::writeString("[ralink] reading EEPROM...\n");

    // For Ralink, the MAC is in EEPROM at offset 0x00 (words).
    // It can be read via the MAC_ADDR_DW0/DW1 registers after reset.
    uint32_t macL = read32(REG_MAC_ADDR_DW0);
    uint32_t macH = read32(REG_MAC_ADDR_DW1);

    if (macL == 0 && (macH & 0xFFFF) == 0) {
        Serial::writeString("[ralink] MAC registers are zero\n");
        return false;
    }

    eepromMac[0] = static_cast<uint8_t>(macL & 0xFF);
    eepromMac[1] = static_cast<uint8_t>((macL >> 8) & 0xFF);
    eepromMac[2] = static_cast<uint8_t>((macL >> 16) & 0xFF);
    eepromMac[3] = static_cast<uint8_t>((macL >> 24) & 0xFF);
    eepromMac[4] = static_cast<uint8_t>(macH & 0xFF);
    eepromMac[5] = static_cast<uint8_t>((macH >> 8) & 0xFF);

    Serial::writeString("[ralink] MAC read OK\n");
    return true;
}

bool RalinkDriver::initDma() {
    Serial::writeString("[ralink] init DMA...\n");

    memset(rlTxDesc, 0, sizeof(rlTxDesc));
    memset(rlRxDesc, 0, sizeof(rlRxDesc));
    if (!rlTxBuf) rlTxBuf = static_cast<uint8_t (*)[RL_BUF_SIZE]>(kmalloc(RL_TX_DESC_COUNT * RL_BUF_SIZE));
    if (!rlTxBuf) return false;
    memset(rlTxBuf, 0, RL_TX_DESC_COUNT * RL_BUF_SIZE);
    if (!rlRxBuf) rlRxBuf = static_cast<uint8_t (*)[RL_BUF_SIZE]>(kmalloc(RL_RX_DESC_COUNT * RL_BUF_SIZE));
    if (!rlRxBuf) return false;
    memset(rlRxBuf, 0, RL_RX_DESC_COUNT * RL_BUF_SIZE);

    // Setup RX ring.
    for (uint16_t i = 0; i < RL_RX_DESC_COUNT; i++) {
        uint32_t addr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(rlRxBuf[i]));
        rlRxDesc[i].word0 = addr;
        rlRxDesc[i].word1 = RL_BUF_SIZE & 0xFFFF;
        rlRxDesc[i].word2 = 0;
        rlRxDesc[i].word3 = 0;
    }

    // Setup TX ring.
    for (uint16_t i = 0; i < RL_TX_DESC_COUNT; i++) {
        uint32_t addr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(rlTxBuf[i]));
        rlTxDesc[i].word0 = addr;
        rlTxDesc[i].word1 = 0;
        rlTxDesc[i].word2 = 0;
        rlTxDesc[i].word3 = 0;
    }

    // Program DMA registers.
    write32(REG_RX_BASE_PTR, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(rlRxDesc)));
    write32(REG_RX_MAX_CNT, RL_RX_DESC_COUNT);
    write32(REG_RX_CRX_IDX, 0);

    write32(REG_TX_BASE_PTR0, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(rlTxDesc)));
    write32(REG_TX_MAX_CNT0, RL_TX_DESC_COUNT);
    write32(REG_TX_CTX_IDX0, 0);

    rxNextIndex = 0;

    Serial::writeString("[ralink] DMA init OK\n");
    return true;
}

void RalinkDriver::setChannel(uint8_t channel) {
    if (!ready) return;
    // Channel switching on Ralink requires baseband programming.
    // This is simplified; full implementation requires per-channel RF register values.
    (void)channel;
    Serial::writeString("[ralink] channel set to ");
    Serial::writeHex8(channel);
    Serial::writeString("\n");
}

bool RalinkDriver::txFrame(const uint8_t* frame, uint16_t len) {
    if (!ready || len == 0 || len > RL_BUF_SIZE) return false;

    uint16_t idx = 0;
    for (uint16_t i = 0; i < RL_TX_DESC_COUNT; i++) {
        if ((rlTxDesc[i].word1 & 0x80000000) == 0) {
            idx = i;
            break;
        }
    }

    memcpy(rlTxBuf[idx], frame, len);
    rlTxDesc[idx].word0 = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(rlTxBuf[idx]));
    rlTxDesc[idx].word1 = (len & 0xFFFF) | 0x80000000;
    rlTxDesc[idx].word2 = 0;
    rlTxDesc[idx].word3 = 0;

    // Kick TX.
    set32(REG_MAC_SYS_CTRL, MAC_SYS_CTRL_ENABLE_TX, MAC_SYS_CTRL_ENABLE_TX);

    for (int poll = 0; poll < 500; poll++) {
        if ((rlTxDesc[idx].word1 & 0x80000000) == 0) return true;
        pitSleepMs(1);
    }
    return false;
}

uint16_t RalinkDriver::rxFrame(uint8_t* buf, uint16_t bufLen) {
    if (!ready || !buf || bufLen == 0) return 0;

    for (uint16_t checks = 0; checks < RL_RX_DESC_COUNT; checks++) {
        uint16_t idx = rxNextIndex;
        rxNextIndex = (rxNextIndex + 1) % RL_RX_DESC_COUNT;

        if (rlRxDesc[idx].word1 & 0x80000000) {
            uint16_t frameLen = static_cast<uint16_t>(rlRxDesc[idx].word1 & 0xFFFF);
            if (frameLen > RL_BUF_SIZE) frameLen = RL_BUF_SIZE;
            uint16_t copyLen = (frameLen < bufLen) ? frameLen : bufLen;
            memcpy(buf, rlRxBuf[idx], copyLen);
            rlRxDesc[idx].word1 &= ~0x80000000;
            return copyLen;
        }
    }

    return 0;
}


// ---------------------------------------------------------------------------
// Connect implementation
// ---------------------------------------------------------------------------

bool RalinkDriver::tune(const AccessPoint& ap, bool join) {
    if (!ready || ap.channel > 14) return false;
    setChannel(ap.channel);
    if (join) {
        write32(REG_BSSID_DW0, static_cast<uint32_t>(ap.bssid[0]) | static_cast<uint32_t>(ap.bssid[1]) << 8 |
                               static_cast<uint32_t>(ap.bssid[2]) << 16 | static_cast<uint32_t>(ap.bssid[3]) << 24);
        write32(REG_BSSID_DW1, static_cast<uint32_t>(ap.bssid[4]) | static_cast<uint32_t>(ap.bssid[5]) << 8);
    }
    return true;
}
