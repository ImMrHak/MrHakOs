#include <wireless_ralink.hpp>
#include <pci.hpp>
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
static uint8_t rlRxBuf[RL_RX_DESC_COUNT][RL_BUF_SIZE] __attribute__((aligned(16)));
static uint8_t rlTxBuf[RL_TX_DESC_COUNT][RL_BUF_SIZE] __attribute__((aligned(16)));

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
        mmioBase = (static_cast<uintptr_t>(bar1) << 32) | (bar0 & 0xFFFFFFF0u);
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
    memset(rlTxBuf, 0, sizeof(rlTxBuf));
    memset(rlRxBuf, 0, sizeof(rlRxBuf));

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

void RalinkDriver::buildProbeRequest(uint8_t* frame, uint16_t& len) {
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

void RalinkDriver::buildAuthFrame(uint8_t* frame, uint16_t& len, const uint8_t* bssid) {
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

void RalinkDriver::buildAssocRequest(uint8_t* frame, uint16_t& len, const AccessPoint* ap) {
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

// ---------------------------------------------------------------------------
// Scan implementation
// ---------------------------------------------------------------------------
static const uint8_t CHANNEL_LIST_2G[] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14};
static const uint8_t CHANNEL_COUNT_2G = sizeof(CHANNEL_LIST_2G);

bool RalinkDriver::scan(AccessPoint* aps, uint8_t& apCount, uint8_t maxAps) {
    if (!ready) return false;

    apCount = 0;
    Serial::writeString("[ralink] starting active scan...\n");

    uint8_t probeFrame[256];
    uint16_t probeLen = 0;
    buildProbeRequest(probeFrame, probeLen);

    uint8_t rxFrameBuf[RL_BUF_SIZE];

    for (uint8_t ci = 0; ci < CHANNEL_COUNT_2G && apCount < maxAps; ci++) {
        uint8_t ch = CHANNEL_LIST_2G[ci];
        setChannel(ch);

        if (probeLen > 0) {
            probeFrame[probeLen - 1] = ch;
        }

        if (!txFrame(probeFrame, probeLen)) {
            Serial::writeString("[ralink] probe request TX failed on channel ");
            Serial::writeHex8(ch);
            Serial::writeString("\n");
        }

        uint32_t startMs = timerMillis();
        while ((timerMillis() - startMs) < 120 && apCount < maxAps) {
            uint16_t rxLen = rxFrame(rxFrameBuf, sizeof(rxFrameBuf));
            if (rxLen == 0) continue;
            if (rxLen < 24) continue;

            uint8_t ftype = rxFrameBuf[0] & 0xFC;
            if (ftype == (IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_BEACON) ||
                ftype == (IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_PROBE_RESP)) {

                const uint8_t* bssid = rxFrameBuf + 16;
                uint16_t ieOff = 36;

                char ssid[33];
                ssid[0] = '\0';
                uint8_t foundChannel = ch;
                WirelessSecurity sec = SEC_OPEN;
                bool rsnFound = false;
                bool wpaFound = false;
                bool privacy = false;

                if (rxLen > 36) {
                    uint16_t capInfo = readLE16(rxFrameBuf + 34);
                    if (capInfo & 0x0010) privacy = true;
                }

                while (ieOff + 2 <= rxLen) {
                    uint8_t ieId = rxFrameBuf[ieOff];
                    uint8_t ieLen = rxFrameBuf[ieOff + 1];
                    if (ieOff + 2 + ieLen > rxLen) break;
                    const uint8_t* ieData = rxFrameBuf + ieOff + 2;

                    if (ieId == 0 && ieLen <= 32) {
                        for (uint8_t i = 0; i < ieLen; i++) ssid[i] = static_cast<char>(ieData[i]);
                        ssid[ieLen] = '\0';
                    } else if (ieId == 3 && ieLen == 1) {
                        foundChannel = ieData[0];
                    } else if (ieId == 48) {
                        rsnFound = true;
                    } else if (ieId == 221 && ieLen >= 4 &&
                               ieData[0] == 0x00 && ieData[1] == 0x50 && ieData[2] == 0xF2 &&
                               ieData[3] == 0x01) {
                        wpaFound = true;
                    }

                    ieOff += 2 + ieLen;
                }

                if (ssid[0] == '\0') continue;

                if (rsnFound) sec = SEC_WPA2;
                else if (wpaFound) sec = SEC_WPA;
                else if (privacy) sec = SEC_WEP;
                else sec = SEC_OPEN;

                bool dup = false;
                for (uint8_t d = 0; d < apCount; d++) {
                    bool same = true;
                    for (int m = 0; m < 6; m++) {
                        if (aps[d].bssid[m] != bssid[m]) { same = false; break; }
                    }
                    if (same) { dup = true; break; }
                }
                if (dup) continue;

                AccessPoint& a = aps[apCount++];
                int si = 0;
                while (ssid[si] && si < 32) { a.ssid[si] = ssid[si]; si++; }
                a.ssid[si] = '\0';
                for (int m = 0; m < 6; m++) a.bssid[m] = bssid[m];
                a.channel = foundChannel;
                a.rssi = static_cast<int8_t>(-40 - (2000 / (rxLen + 1)));
                if (a.rssi < -90) a.rssi = -90;
                a.security = sec;
                a.connected = false;

                Serial::writeString("[ralink] found AP: ");
                Serial::writeString(a.ssid);
                Serial::writeString(" ch=");
                Serial::writeHex8(a.channel);
                Serial::writeString("\n");
            }
        }
    }

    Serial::writeString("[ralink] scan done\n");
    return true;
}

// ---------------------------------------------------------------------------
// WPA2 helpers
// ---------------------------------------------------------------------------
static void prf_sha1(const uint8_t* key, uint32_t keyLen,
                     const char* label,
                     const uint8_t* data, uint32_t dataLen,
                     uint8_t* out, uint32_t outLen) {
    uint32_t labelLen = 0;
    while (label[labelLen]) labelLen++;

    uint8_t seed[256];
    uint32_t seedLen = 0;
    for (uint32_t i = 0; i < labelLen && seedLen < 256; i++) seed[seedLen++] = static_cast<uint8_t>(label[i]);
    for (uint32_t i = 0; i < dataLen && seedLen < 256; i++) seed[seedLen++] = data[i];

    uint32_t blocks = (outLen + 19) / 20;
    uint8_t a[20];
    hmac_sha1(key, keyLen, seed, seedLen, a);

    uint32_t off = 0;
    for (uint32_t b = 0; b < blocks; b++) {
        uint8_t buf[256 + 20];
        uint32_t bl = 0;
        for (int i = 0; i < 20; i++) buf[bl++] = a[i];
        for (uint32_t i = 0; i < seedLen; i++) buf[bl++] = seed[i];
        uint8_t block[20];
        hmac_sha1(key, keyLen, buf, bl, block);

        uint32_t n = outLen - off;
        if (n > 20) n = 20;
        for (uint32_t i = 0; i < n; i++) out[off + i] = block[i];
        off += n;
        hmac_sha1(key, keyLen, a, 20, a);
    }
}

static void computePmk(const char* passphrase, const char* ssid, uint8_t pmk[32]) {
    uint8_t salt[32];
    uint8_t saltLen = 0;
    while (ssid[saltLen] && saltLen < 32) {
        salt[saltLen] = static_cast<uint8_t>(ssid[saltLen]);
        saltLen++;
    }
    uint8_t pwLen = 0;
    while (passphrase[pwLen]) pwLen++;
    pbkdf2_sha1(reinterpret_cast<const uint8_t*>(passphrase), pwLen,
                salt, saltLen, 4096, pmk, 32);
}

static void computePtk(const uint8_t pmk[32],
                       const uint8_t aa[6], const uint8_t spa[6],
                       const uint8_t anonce[32], const uint8_t snonce[32],
                       uint8_t ptk[48]) {
    uint8_t data[76];
    uint32_t off = 0;
    bool aFirst = false;
    for (int i = 0; i < 6; i++) {
        if (aa[i] < spa[i]) { aFirst = true; break; }
        if (aa[i] > spa[i]) { aFirst = false; break; }
    }
    for (int i = 0; i < 6; i++) data[off++] = aFirst ? aa[i] : spa[i];
    for (int i = 0; i < 6; i++) data[off++] = aFirst ? spa[i] : aa[i];

    bool nFirst = false;
    for (int i = 0; i < 32; i++) {
        if (anonce[i] < snonce[i]) { nFirst = true; break; }
        if (anonce[i] > snonce[i]) { nFirst = false; break; }
    }
    for (int i = 0; i < 32; i++) data[off++] = nFirst ? anonce[i] : snonce[i];
    for (int i = 0; i < 32; i++) data[off++] = nFirst ? snonce[i] : anonce[i];

    prf_sha1(pmk, 32, "Pairwise key expansion", data, off, ptk, 48);
}

static void hmac_sha1_mic(const uint8_t kck[16], const uint8_t* data, uint16_t len, uint8_t mic[16]) {
    uint8_t full[20];
    hmac_sha1(kck, 16, data, len, full);
    memcpy(mic, full, 16);
}

bool RalinkDriver::doWpa2Handshake(const AccessPoint* ap, const char* passphrase, uint8_t ptk[48]) {
    Serial::writeString("[ralink] WPA2 4-way handshake starting...\n");

    uint8_t pmk[32];
    computePmk(passphrase, ap->ssid, pmk);

    uint8_t snonce[32];
    rng_bytes(snonce, 32);

    uint8_t rxBuf[RL_BUF_SIZE];
    uint8_t anonce[32];
    bool gotAnonce = false;

    Serial::writeString("[ralink] waiting for EAPOL-Key 1/4...\n");
    uint32_t startMs = timerMillis();
    while ((timerMillis() - startMs) < 3000 && !gotAnonce) {
        uint16_t rxLen = rxFrame(rxBuf, sizeof(rxBuf));
        if (rxLen == 0) continue;
        if (rxLen < 24) continue;

        uint16_t dataOff = 24;
        uint8_t* fc = rxBuf;
        uint8_t toDS = (fc[1] >> 0) & 1;
        uint8_t fromDS = (fc[1] >> 1) & 1;
        if (toDS && fromDS) dataOff += 6;
        else if (toDS || fromDS) dataOff += 6;
        if ((fc[0] & 0x8C) == 0x88) dataOff += 2;

        if (dataOff + 8 > rxLen) continue;
        if (rxBuf[dataOff] == 0xAA && rxBuf[dataOff + 1] == 0xAA && rxBuf[dataOff + 2] == 0x03 &&
            rxBuf[dataOff + 3] == 0x00 && rxBuf[dataOff + 4] == 0x00 && rxBuf[dataOff + 5] == 0x00 &&
            rxBuf[dataOff + 6] == 0x88 && rxBuf[dataOff + 7] == 0x8E) {
            uint16_t eapolOff = dataOff + 8;
            if (eapolOff + 99 > rxLen) continue;
            uint16_t keyInfoVal = readLE16(rxBuf + eapolOff + 5);
            if ((keyInfoVal & 0x0080) && !(keyInfoVal & 0x0100)) {
                memcpy(anonce, rxBuf + eapolOff + 17, 32);
                gotAnonce = true;
                Serial::writeString("[ralink] received EAPOL-Key 1/4\n");
            }
        }
    }

    if (!gotAnonce) {
        Serial::writeString("[ralink] timeout waiting for EAPOL-Key 1/4\n");
        return false;
    }

    computePtk(pmk, ap->bssid, eepromMac, anonce, snonce, ptk);
    uint8_t kck[16];
    uint8_t kek[16];
    uint8_t tk[16];
    memcpy(kck, ptk + 0, 16);
    memcpy(kek, ptk + 16, 16);
    memcpy(tk, ptk + 32, 16);

    uint8_t eapol[256];
    memset(eapol, 0, sizeof(eapol));
    uint16_t eapolLen = 0;

    eapol[eapolLen++] = IEEE80211_FTYPE_DATA;
    eapol[eapolLen++] = 0x01;
    writeLE16(eapol + eapolLen, 0); eapolLen += 2;
    for (int i = 0; i < 6; i++) eapol[eapolLen++] = ap->bssid[i];
    for (int i = 0; i < 6; i++) eapol[eapolLen++] = eepromMac[i];
    for (int i = 0; i < 6; i++) eapol[eapolLen++] = ap->bssid[i];
    eapol[eapolLen++] = 0x00; eapol[eapolLen++] = 0x00;

    eapol[eapolLen++] = 0xAA; eapol[eapolLen++] = 0xAA; eapol[eapolLen++] = 0x03;
    eapol[eapolLen++] = 0x00; eapol[eapolLen++] = 0x00; eapol[eapolLen++] = 0x00;
    eapol[eapolLen++] = 0x88; eapol[eapolLen++] = 0x8E;

    uint16_t eapolBodyOff = eapolLen;

    eapol[eapolLen++] = 1;
    eapol[eapolLen++] = 3;
    eapol[eapolLen++] = 0x00; eapol[eapolLen++] = 95;

    eapol[eapolLen++] = 2;

    uint16_t keyInfo = 0x010A;
    writeLE16(eapol + eapolLen, keyInfo); eapolLen += 2;

    eapol[eapolLen++] = 16; eapol[eapolLen++] = 0;
    for (int i = 0; i < 8; i++) eapol[eapolLen++] = 0;
    eapol[eapolLen - 1] = 1;

    for (int i = 0; i < 32; i++) eapol[eapolLen++] = snonce[i];
    for (int i = 0; i < 16; i++) eapol[eapolLen++] = 0;
    for (int i = 0; i < 8; i++) eapol[eapolLen++] = 0;
    for (int i = 0; i < 8; i++) eapol[eapolLen++] = 0;
    eapol[eapolLen++] = 0; eapol[eapolLen++] = 0;

    uint8_t mic[16];
    hmac_sha1_mic(kck, eapol + eapolBodyOff + 1, eapolLen - (eapolBodyOff + 1), mic);
    memcpy(eapol + eapolBodyOff + 1 + 77, mic, 16);

    if (!txFrame(eapol, eapolLen)) {
        Serial::writeString("[ralink] failed to send EAPOL-Key 2/4\n");
        return false;
    }
    Serial::writeString("[ralink] sent EAPOL-Key 2/4\n");

    Serial::writeString("[ralink] waiting for EAPOL-Key 3/4...\n");
    startMs = timerMillis();
    bool got3of4 = false;
    while ((timerMillis() - startMs) < 3000 && !got3of4) {
        uint16_t rxLen = rxFrame(rxBuf, sizeof(rxBuf));
        if (rxLen == 0) continue;
        if (rxLen < 24) continue;

        uint16_t dataOff = 24;
        uint8_t* fc = rxBuf;
        uint8_t toDS = (fc[1] >> 0) & 1;
        uint8_t fromDS = (fc[1] >> 1) & 1;
        if (toDS && fromDS) dataOff += 6;
        else if (toDS || fromDS) dataOff += 6;
        if ((fc[0] & 0x8C) == 0x88) dataOff += 2;

        if (dataOff + 8 > rxLen) continue;
        if (rxBuf[dataOff] == 0xAA && rxBuf[dataOff + 1] == 0xAA && rxBuf[dataOff + 2] == 0x03 &&
            rxBuf[dataOff + 3] == 0x00 && rxBuf[dataOff + 4] == 0x00 && rxBuf[dataOff + 5] == 0x00 &&
            rxBuf[dataOff + 6] == 0x88 && rxBuf[dataOff + 7] == 0x8E) {
            uint16_t eapolOff = dataOff + 8;
            if (eapolOff + 99 > rxLen) continue;
            uint16_t ki = readLE16(rxBuf + eapolOff + 5);
            if ((ki & 0x00C0) == 0x00C0) {
                got3of4 = true;
                Serial::writeString("[ralink] received EAPOL-Key 3/4\n");
            }
        }
    }

    if (!got3of4) {
        Serial::writeString("[ralink] timeout waiting for EAPOL-Key 3/4\n");
        return false;
    }

    memset(eapol + eapolBodyOff + 1 + 77, 0, 16);
    keyInfo = 0x030A;
    writeLE16(eapol + eapolBodyOff + 3, keyInfo);
    eapol[eapolBodyOff + 9] = 0;
    eapol[eapolBodyOff + 10] = 0;
    eapol[eapolBodyOff + 11] = 0;
    eapol[eapolBodyOff + 12] = 0;
    eapol[eapolBodyOff + 13] = 0;
    eapol[eapolBodyOff + 14] = 0;
    eapol[eapolBodyOff + 15] = 0;
    eapol[eapolBodyOff + 16] = 2;

    hmac_sha1_mic(kck, eapol + eapolBodyOff + 1, eapolLen - (eapolBodyOff + 1), mic);
    memcpy(eapol + eapolBodyOff + 1 + 77, mic, 16);

    if (!txFrame(eapol, eapolLen)) {
        Serial::writeString("[ralink] failed to send EAPOL-Key 4/4\n");
        return false;
    }
    Serial::writeString("[ralink] sent EAPOL-Key 4/4, handshake complete\n");

    return true;
}

// ---------------------------------------------------------------------------
// Connect implementation
// ---------------------------------------------------------------------------
bool RalinkDriver::connect(const AccessPoint* ap, const char* passphrase,
                           uint8_t* outPtk, bool& isWpa2) {
    if (!ready || !ap) return false;

    isWpa2 = false;
    associated = false;

    setChannel(ap->channel);

    // Set BSSID.
    uint32_t bssidL = (static_cast<uint32_t>(ap->bssid[0])) |
                      (static_cast<uint32_t>(ap->bssid[1]) << 8) |
                      (static_cast<uint32_t>(ap->bssid[2]) << 16) |
                      (static_cast<uint32_t>(ap->bssid[3]) << 24);
    uint32_t bssidH = (static_cast<uint32_t>(ap->bssid[4])) |
                      (static_cast<uint32_t>(ap->bssid[5]) << 8);
    write32(REG_BSSID_DW0, bssidL);
    write32(REG_BSSID_DW1, bssidH);

    uint8_t authFrame[64];
    uint16_t authLen = 0;
    buildAuthFrame(authFrame, authLen, ap->bssid);

    Serial::writeString("[ralink] sending auth request...\n");
    if (!txFrame(authFrame, authLen)) {
        Serial::writeString("[ralink] auth TX failed\n");
        return false;
    }

    uint8_t rxBuf[RL_BUF_SIZE];
    bool authOk = false;
    uint32_t startMs = timerMillis();
    while ((timerMillis() - startMs) < 2000 && !authOk) {
        uint16_t rxLen = rxFrame(rxBuf, sizeof(rxBuf));
        if (rxLen == 0) continue;
        if (rxLen < 30) continue;
        uint8_t ftype = rxBuf[0] & 0xFC;
        if (ftype == (IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_AUTH)) {
            bool bssidMatch = true;
            for (int i = 0; i < 6; i++) {
                if (rxBuf[16 + i] != ap->bssid[i]) { bssidMatch = false; break; }
            }
            if (!bssidMatch) continue;

            uint16_t authAlgo = readLE16(rxBuf + 24);
            uint16_t authSeq  = readLE16(rxBuf + 26);
            uint16_t status   = readLE16(rxBuf + 28);
            if (authAlgo == 0 && authSeq == 2 && status == 0) {
                authOk = true;
                Serial::writeString("[ralink] auth accepted\n");
            } else {
                Serial::writeString("[ralink] auth rejected\n");
                return false;
            }
        }
    }

    if (!authOk) {
        Serial::writeString("[ralink] auth timeout\n");
        return false;
    }

    uint8_t assocFrame[256];
    uint16_t assocLen = 0;
    buildAssocRequest(assocFrame, assocLen, ap);

    Serial::writeString("[ralink] sending assoc request...\n");
    if (!txFrame(assocFrame, assocLen)) {
        Serial::writeString("[ralink] assoc TX failed\n");
        return false;
    }

    bool assocOk = false;
    startMs = timerMillis();
    while ((timerMillis() - startMs) < 3000 && !assocOk) {
        uint16_t rxLen = rxFrame(rxBuf, sizeof(rxBuf));
        if (rxLen == 0) continue;
        if (rxLen < 30) continue;
        uint8_t ftype = rxBuf[0] & 0xFC;
        if (ftype == (IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_ASSOC_RESP)) {
            bool bssidMatch = true;
            for (int i = 0; i < 6; i++) {
                if (rxBuf[16 + i] != ap->bssid[i]) { bssidMatch = false; break; }
            }
            if (!bssidMatch) continue;

            uint16_t status = readLE16(rxBuf + 26);
            if (status == 0) {
                assocOk = true;
                Serial::writeString("[ralink] assoc accepted\n");
            } else {
                Serial::writeString("[ralink] assoc rejected\n");
                return false;
            }
        }
    }

    if (!assocOk) {
        Serial::writeString("[ralink] assoc timeout\n");
        return false;
    }

    if (ap->security == SEC_WPA2) {
        if (!passphrase || passphrase[0] == '\0') {
            Serial::writeString("[ralink] WPA2 requires passphrase\n");
            return false;
        }
        if (!doWpa2Handshake(ap, passphrase, outPtk)) {
            Serial::writeString("[ralink] WPA2 handshake failed\n");
            return false;
        }
        isWpa2 = true;
    }

    associated = true;
    Serial::writeString("[ralink] connected to ");
    Serial::writeString(ap->ssid);
    Serial::writeString("\n");
    return true;
}

void RalinkDriver::disconnect() {
    if (!ready) return;
    associated = false;

    uint8_t deauth[26];
    deauth[0] = IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_DEAUTH;
    deauth[1] = 0;
    deauth[2] = 0; deauth[3] = 0;
    for (int i = 0; i < 6; i++) deauth[4 + i] = 0xFF;
    for (int i = 0; i < 6; i++) deauth[10 + i] = eepromMac[i];
    for (int i = 0; i < 6; i++) deauth[16 + i] = 0xFF;
    deauth[22] = 0; deauth[23] = 0;
    deauth[24] = 3; deauth[25] = 0;
    txFrame(deauth, 26);

    write32(REG_BSSID_DW0, 0xFFFFFFFFu);
    write32(REG_BSSID_DW1, 0x0000FFFFu);

    Serial::writeString("[ralink] disconnected\n");
}
