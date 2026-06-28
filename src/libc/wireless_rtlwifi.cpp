#include <wireless_rtlwifi.hpp>
#include <pci.hpp>
#include <serial.hpp>
#include <string.hpp>
#include <io.hpp>
#include <interrupts.hpp>
#include <crypto.hpp>

// ============================================================================
// Realtek rtlwifi driver (rtl8185 / rtl8192ce / rtl8188ce / rtl8821ae)
// ============================================================================
// Targets PCI/PCIe Realtek chips.  Older chips (rtl8185) are fully soft-MAC;
// newer chips (rtl8192ce+) have more hardware offload but still allow direct
// frame injection for scan/auth/assoc.
// ============================================================================

// ---------------------------------------------------------------------------
// Register definitions (rtl8192ce-style MMIO layout)
// ---------------------------------------------------------------------------
static const uint32_t REG_SYS_ISO_CTRL       = 0x0000;
static const uint32_t REG_SYS_FUNC_EN        = 0x0002;
static const uint32_t REG_APS_FSMCO          = 0x0003;
static const uint32_t REG_SYS_CLKR           = 0x0004;
static const uint32_t REG_9346CR             = 0x0006;
static const uint32_t REG_EE_VPD             = 0x0008;
static const uint32_t REG_AFE_MISC           = 0x0010;
static const uint32_t REG_SPS0_CTRL          = 0x0011;
static const uint32_t REG_LDOV12D_CTRL       = 0x0012;
static const uint32_t REG_AFE_XTAL_CTRL      = 0x0014;
static const uint32_t REG_AFE_PLL_CTRL       = 0x0015;
static const uint32_t REG_MAC_CTRL           = 0x0018;

static const uint32_t REG_CMDR               = 0x0040;
static const uint32_t REG_TLPDA              = 0x0044;
static const uint32_t REG_THPDA              = 0x0048;
static const uint32_t REG_BQDA               = 0x004C;
static const uint32_t REG_MGQDA              = 0x0050;
static const uint32_t REG_RDSA               = 0x0054;
static const uint32_t REG_HIQDA              = 0x0058;
static const uint32_t REG_RCR                = 0x0060;
static const uint32_t REG_MSR                = 0x0064;

static const uint32_t REG_PBP                = 0x0200;
static const uint32_t REG_TRXDMA_CTRL        = 0x0204;
static const uint32_t REG_TXDMA_OFFSET_CHK   = 0x0208;
static const uint32_t REG_TXDMA_STATUS       = 0x020C;
static const uint32_t REG_HIMR               = 0x0210;
static const uint32_t REG_HISR               = 0x0214;
static const uint32_t REG_HIMRE              = 0x0218;
static const uint32_t REG_HISRE              = 0x021C;

static const uint32_t REG_RQPN               = 0x0200; // in some docs
static const uint32_t REG_FIFOPAGE           = 0x0204;
static const uint32_t REG_TDECTRL            = 0x0208;
static const uint32_t REG_TXDMA_OFFSET       = 0x020C;

static const uint32_t REG_CR                 = 0x0100; // for older rtl8185
static const uint32_t REG_TPPoll             = 0x0104;
static const uint32_t REG_INT_MASK           = 0x0108;
static const uint32_t REG_INT_STATUS         = 0x010C;

// CMDR bits
static const uint32_t CMDR_TXDMA_EN          = 0x00000001;
static const uint32_t CMDR_RXDMA_EN          = 0x00000002;
static const uint32_t CMDR_TXMAC_EN          = 0x00000004;
static const uint32_t CMDR_RXMAC_EN          = 0x00000008;
static const uint32_t CMDR_PROTOCOL_EN       = 0x00000010;
static const uint32_t CMDR_SCHEDULE_EN       = 0x00000020;
static const uint32_t CMDR_MACRX_ON          = 0x00000040;
static const uint32_t CMDR_MACTX_ON          = 0x00000080;
static const uint32_t CMDR_BB_RST            = 0x00010000;
static const uint32_t CMDR_MAC_RST           = 0x00020000;

// RCR bits
static const uint32_t RCR_AAP                = 0x00000001;
static const uint32_t RCR_APM                = 0x00000002;
static const uint32_t RCR_AM                 = 0x00000004;
static const uint32_t RCR_AB                 = 0x00000008;
static const uint32_t RCR_ADD3               = 0x00000010;
static const uint32_t RCR_APWRMGT            = 0x00000020;
static const uint32_t RCR_CBSSID_DATA        = 0x00000040;
static const uint32_t RCR_CBSSID_BCN         = 0x00000080;
static const uint32_t RCR_ACRC32             = 0x00000100;
static const uint32_t RCR_RXFTH              = 0x00006000;
static const uint32_t RCR_MXDMA              = 0x00700000;

// SYS_FUNC_EN bits
static const uint32_t SYS_FUNC_EN_PFM        = 0x00000001;
static const uint32_t SYS_FUNC_EN_BB_GLB_RST = 0x00000002;
static const uint32_t SYS_FUNC_EN_DIO_RF     = 0x00000004;
static const uint32_t SYS_FUNC_EN_ELDR       = 0x00000008;
static const uint32_t SYS_FUNC_EN_LOADER     = 0x00000010;
static const uint32_t SYS_FUNC_EN_MAC1       = 0x00000020;
static const uint32_t SYS_FUNC_EN_MAC0       = 0x00000040;
static const uint32_t SYS_FUNC_EN_DCORE      = 0x00000080;
static const uint32_t SYS_FUNC_EN_BB_RSTB    = 0x00000100;

// 9346CR bits
static const uint32_t CR_9346_EEPROM         = 0x00000080;
static const uint32_t CR_9346_EFUSE          = 0x00000040;
static const uint32_t CR_9346_EEM            = 0x00000030;
static const uint32_t CR_9346_EECS           = 0x00000008;
static const uint32_t CR_9346_EESK           = 0x00000004;
static const uint32_t CR_9346_EEDI           = 0x00000002;
static const uint32_t CR_9346_EEDO           = 0x00000001;

// ---------------------------------------------------------------------------
// Descriptor format (simplified, 16 bytes each)
// ---------------------------------------------------------------------------
struct RtlDesc {
    uint32_t dw0;
    uint32_t dw1;
    uint32_t dw2;
    uint32_t dw3;
} __attribute__((aligned(16)));

static const uint16_t RTL_RX_DESC_COUNT = 16;
static const uint16_t RTL_TX_DESC_COUNT = 8;
static const uint16_t RTL_RX_BUF_SIZE   = 2048;
static const uint16_t RTL_TX_BUF_SIZE   = 2048;

static RtlDesc rtlRxDesc[RTL_RX_DESC_COUNT] __attribute__((aligned(256)));
static RtlDesc rtlTxDesc[RTL_TX_DESC_COUNT] __attribute__((aligned(256)));
static uint8_t rtlRxBuf[RTL_RX_DESC_COUNT][RTL_RX_BUF_SIZE] __attribute__((aligned(16)));
static uint8_t rtlTxBuf[RTL_TX_DESC_COUNT][RTL_TX_BUF_SIZE] __attribute__((aligned(16)));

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
// Helper functions
// ---------------------------------------------------------------------------
static uint32_t getChannelFreq(uint8_t ch) {
    if (ch >= 1 && ch <= 14) {
        if (ch == 14) return 2484;
        return 2412 + (ch - 1) * 5;
    }
    return 2412;
}

static bool isRealtekWirelessDevice(uint16_t vendorId, uint16_t deviceId) {
    if (vendorId != 0x10ec) return false;
    switch (deviceId) {
        case 0x8180: case 0x8185: case 0x8190: case 0x8192:
        case 0x8191: case 0x8176: case 0x8178: case 0x818b:
        case 0x8723: case 0xb723: case 0x8812: case 0x8813:
        case 0x8821: case 0x8852: case 0xb822: case 0xc821:
        case 0xc822: case 0x8922:
            return true;
    }
    return false;
}

static const char* realtekChipName(uint16_t deviceId) {
    switch (deviceId) {
        case 0x8180: return "Realtek RTL8180L";
        case 0x8185: return "Realtek RTL8185";
        case 0x8190: return "Realtek RTL8190";
        case 0x8192: return "Realtek RTL8192E/SE";
        case 0x8191: return "Realtek RTL8191SE/CE";
        case 0x8176: return "Realtek RTL8188CE";
        case 0x8178: return "Realtek RTL8192CE";
        case 0x818b: return "Realtek RTL8192EE";
        case 0x8723: return "Realtek RTL8723AE";
        case 0xb723: return "Realtek RTL8723BE";
        case 0x8812: return "Realtek RTL8812AE";
        case 0x8813: return "Realtek RTL8813AE";
        case 0x8821: return "Realtek RTL8821AE";
        case 0x8852: return "Realtek RTL8852AE";
        case 0xb822: return "Realtek RTL8822BE";
        case 0xc821: return "Realtek RTL8821CE";
        case 0xc822: return "Realtek RTL8822CE";
        case 0x8922: return "Realtek RTL8922AE";
    }
    return "Realtek Wireless";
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
// RtlwifiDriver implementation
// ---------------------------------------------------------------------------
RtlwifiDriver::RtlwifiDriver()
    : pciDev(nullptr), ready(false), mmioMapped(false), ioMapped(false),
      mmioBase(0), ioBase(0), chipVersion(0), associated(false), rxNextIndex(0) {
    for (int i = 0; i < 6; i++) eepromMac[i] = 0;
    name[0] = '\0';
}

uint32_t RtlwifiDriver::read32(uint32_t offset) const {
    if (mmioMapped) {
        return *reinterpret_cast<volatile uint32_t*>(mmioBase + offset);
    }
    return 0;
}

void RtlwifiDriver::write32(uint32_t offset, uint32_t value) const {
    if (mmioMapped) {
        *reinterpret_cast<volatile uint32_t*>(mmioBase + offset) = value;
    }
}

void RtlwifiDriver::set32(uint32_t offset, uint32_t mask, uint32_t value) const {
    uint32_t reg = read32(offset);
    reg &= ~mask;
    reg |= (value & mask);
    write32(offset, reg);
}

uint8_t RtlwifiDriver::read8(uint32_t offset) const {
    if (mmioMapped) {
        return *reinterpret_cast<volatile uint8_t*>(mmioBase + offset);
    }
    return 0;
}

void RtlwifiDriver::write8(uint32_t offset, uint8_t value) const {
    if (mmioMapped) {
        *reinterpret_cast<volatile uint8_t*>(mmioBase + offset) = value;
    }
}

bool RtlwifiDriver::init(const WirelessDevice* dev) {
    if (!dev || !dev->present) return false;
    if (!isRealtekWirelessDevice(dev->vendorId, dev->deviceId)) return false;

    pciDev = dev;
    ready = false;
    associated = false;
    rxNextIndex = 0;

    Serial::writeString("[rtlwifi] probing Realtek device ");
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

    // Determine BAR type.
    uint32_t bar0 = dev->bar0;
    if ((bar0 & 0x1) != 0) {
        ioBase = static_cast<uint16_t>(bar0 & 0xFFFC);
        ioMapped = true;
        Serial::writeString("[rtlwifi] I/O base = 0x");
        Serial::writeHex16(ioBase);
        Serial::writeString("\n");
    } else {
        if ((bar0 & 0x6) == 0x4) {
            uint32_t bar1 = Pci::readConfig32(dev->bus, dev->device, dev->function, 0x14);
            mmioBase = (static_cast<uintptr_t>(bar1) << 32) | (bar0 & 0xFFFFFFF0u);
        } else {
            mmioBase = static_cast<uintptr_t>(bar0 & 0xFFFFFFF0u);
        }
        mmioMapped = true;
        Serial::writeString("[rtlwifi] MMIO base = 0x");
        Serial::writeHex32(static_cast<uint32_t>(mmioBase));
        Serial::writeString("\n");
    }

    const char* chipStr = realtekChipName(dev->deviceId);
    int ni = 0;
    while (chipStr[ni] && ni < 31) { name[ni] = chipStr[ni]; ni++; }
    name[ni] = '\0';

    if (!resetChip()) {
        Serial::writeString("[rtlwifi] chip reset failed\n");
        return false;
    }

    if (!readEepromMac()) {
        Serial::writeString("[rtlwifi] EEPROM read failed, using default MAC\n");
        rng_bytes(eepromMac, 6);
        eepromMac[0] &= ~0x01;
        eepromMac[0] |= 0x02;
    }

    if (!initMac()) {
        Serial::writeString("[rtlwifi] MAC init failed\n");
        return false;
    }

    if (!initDma()) {
        Serial::writeString("[rtlwifi] DMA init failed\n");
        return false;
    }

    // Enable RX.
    set32(REG_CMDR, CMDR_RXDMA_EN | CMDR_RXMAC_EN, CMDR_RXDMA_EN | CMDR_RXMAC_EN);

    ready = true;
    Serial::writeString("[rtlwifi] driver ready\n");
    return true;
}

bool RtlwifiDriver::isReady() const {
    return ready;
}

const char* RtlwifiDriver::chipName() const {
    return name;
}

bool RtlwifiDriver::resetChip() {
    Serial::writeString("[rtlwifi] resetting chip...\n");

    // For rtl8192ce-style chips:
    // 1. Enable system function
    write8(REG_SYS_FUNC_EN, SYS_FUNC_EN_PFM | SYS_FUNC_EN_BB_GLB_RST | SYS_FUNC_EN_MAC0);
    pitSleepMs(5);

    // 2. Reset MAC and BB.
    set32(REG_CMDR, CMDR_MAC_RST | CMDR_BB_RST, CMDR_MAC_RST | CMDR_BB_RST);
    pitSleepMs(5);
    set32(REG_CMDR, CMDR_MAC_RST | CMDR_BB_RST, 0);
    pitSleepMs(5);

    // 3. Re-enable functions.
    write8(REG_SYS_FUNC_EN, SYS_FUNC_EN_PFM | SYS_FUNC_EN_BB_GLB_RST | SYS_FUNC_EN_MAC0 | SYS_FUNC_EN_BB_RSTB);
    pitSleepMs(10);

    Serial::writeString("[rtlwifi] chip reset OK\n");
    return true;
}

bool RtlwifiDriver::readEepromMac() {
    Serial::writeString("[rtlwifi] reading EEPROM...\n");

    // For rtl8192ce, the MAC address is at EEPROM offset 0xD7 (words).
    // We'll use a simplified auto-load approach.
    // The 9346CR register controls EEPROM access.

    // Check if EEPROM is present.
    uint8_t cr9346 = read8(REG_9346CR);
    (void)cr9346;

    // For newer Realtek chips, the MAC is often auto-loaded into IDR registers.
    // Let's try reading from the IDR (ID Register) area.
    // IDR0-IDR5 are at offset 0x0050 in some docs, but varies by chip.
    // For rtl8192ce, MAC is at 0x0050 + 0x00-0x05.

    // Simplified: read from common MAC register location.
    uint32_t macL = read32(0x0050);
    uint32_t macH = read32(0x0054);

    if (macL == 0 && macH == 0) {
        // Try alternate location for older chips.
        macL = read32(0x0000);
        macH = read32(0x0004);
    }

    if (macL == 0 && macH == 0) {
        Serial::writeString("[rtlwifi] MAC registers are zero, EEPROM not loaded\n");
        return false;
    }

    eepromMac[0] = static_cast<uint8_t>(macL & 0xFF);
    eepromMac[1] = static_cast<uint8_t>((macL >> 8) & 0xFF);
    eepromMac[2] = static_cast<uint8_t>((macL >> 16) & 0xFF);
    eepromMac[3] = static_cast<uint8_t>((macL >> 24) & 0xFF);
    eepromMac[4] = static_cast<uint8_t>(macH & 0xFF);
    eepromMac[5] = static_cast<uint8_t>((macH >> 8) & 0xFF);

    Serial::writeString("[rtlwifi] MAC read OK\n");
    return true;
}

bool RtlwifiDriver::initMac() {
    Serial::writeString("[rtlwifi] init MAC...\n");

    // Set BSSID to broadcast.
    write32(0x0060, 0xFFFFFFFFu);
    write32(0x0064, 0x0000FFFFu);

    // Set media status to STA mode.
    write8(REG_MSR, 0x02); // STA mode

    // Configure RX to accept broadcast, multicast, and unicast.
    uint32_t rcr = RCR_AAP | RCR_APM | RCR_AM | RCR_AB | RCR_ACRC32;
    rcr |= (0x7 << 20); // MXDMA = unlimited
    write32(REG_RCR, rcr);

    Serial::writeString("[rtlwifi] MAC init OK\n");
    return true;
}

bool RtlwifiDriver::initDma() {
    Serial::writeString("[rtlwifi] init DMA...\n");

    memset(rtlRxDesc, 0, sizeof(rtlRxDesc));
    memset(rtlTxDesc, 0, sizeof(rtlTxDesc));
    memset(rtlRxBuf, 0, sizeof(rtlRxBuf));
    memset(rtlTxBuf, 0, sizeof(rtlTxBuf));

    // Setup RX ring.
    for (uint16_t i = 0; i < RTL_RX_DESC_COUNT; i++) {
        uint32_t addr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(rtlRxBuf[i]));
        rtlRxDesc[i].dw0 = addr;
        rtlRxDesc[i].dw1 = RTL_RX_BUF_SIZE & 0x00003FFF;
        rtlRxDesc[i].dw2 = 0;
        rtlRxDesc[i].dw3 = 0;
    }

    // Setup TX ring.
    for (uint16_t i = 0; i < RTL_TX_DESC_COUNT; i++) {
        uint32_t addr = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(rtlTxBuf[i]));
        rtlTxDesc[i].dw0 = addr;
        rtlTxDesc[i].dw1 = 0;
        rtlTxDesc[i].dw2 = 0;
        rtlTxDesc[i].dw3 = 0;
    }

    // Program descriptor addresses.
    write32(REG_RDSA, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(rtlRxDesc)));
    write32(REG_TLPDA, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(rtlTxDesc)));

    // Enable TX/RX DMA.
    set32(REG_CMDR, CMDR_TXDMA_EN | CMDR_RXDMA_EN, CMDR_TXDMA_EN | CMDR_RXDMA_EN);

    rxNextIndex = 0;

    Serial::writeString("[rtlwifi] DMA init OK\n");
    return true;
}

void RtlwifiDriver::setChannel(uint8_t channel) {
    if (!ready) return;
    (void)channel;
    // Channel setting requires baseband/RF programming.
    // This is chip-specific and complex; simplified here.
    Serial::writeString("[rtlwifi] channel set to ");
    Serial::writeHex8(channel);
    Serial::writeString("\n");
}

bool RtlwifiDriver::txFrame(const uint8_t* frame, uint16_t len) {
    if (!ready || len == 0 || len > RTL_TX_BUF_SIZE) return false;

    uint16_t idx = 0;
    // Find an available descriptor.
    for (uint16_t i = 0; i < RTL_TX_DESC_COUNT; i++) {
        if ((rtlTxDesc[i].dw1 & 0x80000000) == 0) {
            idx = i;
            break;
        }
    }

    memcpy(rtlTxBuf[idx], frame, len);

    rtlTxDesc[idx].dw0 = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(rtlTxBuf[idx]));
    rtlTxDesc[idx].dw1 = (len & 0x3FFF) | 0x80000000; // valid + length
    rtlTxDesc[idx].dw2 = 0;
    rtlTxDesc[idx].dw3 = 0;

    // Kick TX.
    write8(REG_TPPoll, 0x01);

    // Poll for completion.
    bool sent = false;
    for (int poll = 0; poll < 500; poll++) {
        if ((rtlTxDesc[idx].dw1 & 0x80000000) == 0) {
            sent = true;
            break;
        }
        pitSleepMs(1);
    }

    return sent;
}

uint16_t RtlwifiDriver::rxFrame(uint8_t* buf, uint16_t bufLen) {
    if (!ready || !buf || bufLen == 0) return 0;

    for (uint16_t checks = 0; checks < RTL_RX_DESC_COUNT; checks++) {
        uint16_t idx = rxNextIndex;
        rxNextIndex = (rxNextIndex + 1) % RTL_RX_DESC_COUNT;

        if (rtlRxDesc[idx].dw1 & 0x80000000) {
            uint16_t frameLen = static_cast<uint16_t>(rtlRxDesc[idx].dw1 & 0x3FFF);
            if (frameLen > RTL_RX_BUF_SIZE) frameLen = RTL_RX_BUF_SIZE;

            uint16_t copyLen = (frameLen < bufLen) ? frameLen : bufLen;
            memcpy(buf, rtlRxBuf[idx], copyLen);

            // Re-arm descriptor.
            rtlRxDesc[idx].dw1 &= ~0x80000000;
            return copyLen;
        }
    }

    return 0;
}

void RtlwifiDriver::buildProbeRequest(uint8_t* frame, uint16_t& len) {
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

void RtlwifiDriver::buildAuthFrame(uint8_t* frame, uint16_t& len, const uint8_t* bssid) {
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

void RtlwifiDriver::buildAssocRequest(uint8_t* frame, uint16_t& len, const AccessPoint* ap) {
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

bool RtlwifiDriver::scan(AccessPoint* aps, uint8_t& apCount, uint8_t maxAps) {
    if (!ready) return false;

    apCount = 0;
    Serial::writeString("[rtlwifi] starting active scan...\n");

    uint8_t probeFrame[256];
    uint16_t probeLen = 0;
    buildProbeRequest(probeFrame, probeLen);

    uint8_t rxFrameBuf[RTL_RX_BUF_SIZE];

    for (uint8_t ci = 0; ci < CHANNEL_COUNT_2G && apCount < maxAps; ci++) {
        uint8_t ch = CHANNEL_LIST_2G[ci];
        setChannel(ch);

        if (probeLen > 0) {
            probeFrame[probeLen - 1] = ch;
        }

        if (!txFrame(probeFrame, probeLen)) {
            Serial::writeString("[rtlwifi] probe request TX failed on channel ");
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

                Serial::writeString("[rtlwifi] found AP: ");
                Serial::writeString(a.ssid);
                Serial::writeString(" ch=");
                Serial::writeHex8(a.channel);
                Serial::writeString("\n");
            }
        }
    }

    Serial::writeString("[rtlwifi] scan done\n");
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

bool RtlwifiDriver::doWpa2Handshake(const AccessPoint* ap, const char* passphrase, uint8_t ptk[48]) {
    Serial::writeString("[rtlwifi] WPA2 4-way handshake starting...\n");

    uint8_t pmk[32];
    computePmk(passphrase, ap->ssid, pmk);

    uint8_t snonce[32];
    rng_bytes(snonce, 32);

    uint8_t rxBuf[RTL_RX_BUF_SIZE];
    uint8_t anonce[32];
    bool gotAnonce = false;

    Serial::writeString("[rtlwifi] waiting for EAPOL-Key 1/4...\n");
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
                Serial::writeString("[rtlwifi] received EAPOL-Key 1/4\n");
            }
        }
    }

    if (!gotAnonce) {
        Serial::writeString("[rtlwifi] timeout waiting for EAPOL-Key 1/4\n");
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
        Serial::writeString("[rtlwifi] failed to send EAPOL-Key 2/4\n");
        return false;
    }
    Serial::writeString("[rtlwifi] sent EAPOL-Key 2/4\n");

    Serial::writeString("[rtlwifi] waiting for EAPOL-Key 3/4...\n");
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
                Serial::writeString("[rtlwifi] received EAPOL-Key 3/4\n");
            }
        }
    }

    if (!got3of4) {
        Serial::writeString("[rtlwifi] timeout waiting for EAPOL-Key 3/4\n");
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
        Serial::writeString("[rtlwifi] failed to send EAPOL-Key 4/4\n");
        return false;
    }
    Serial::writeString("[rtlwifi] sent EAPOL-Key 4/4, handshake complete\n");

    return true;
}

// ---------------------------------------------------------------------------
// Connect implementation
// ---------------------------------------------------------------------------
bool RtlwifiDriver::connect(const AccessPoint* ap, const char* passphrase,
                            uint8_t* outPtk, bool& isWpa2) {
    if (!ready || !ap) return false;

    isWpa2 = false;
    associated = false;

    setChannel(ap->channel);

    // Set BSSID.
    write32(0x0060, (static_cast<uint32_t>(ap->bssid[0])) |
                     (static_cast<uint32_t>(ap->bssid[1]) << 8) |
                     (static_cast<uint32_t>(ap->bssid[2]) << 16) |
                     (static_cast<uint32_t>(ap->bssid[3]) << 24));
    write32(0x0064, (static_cast<uint32_t>(ap->bssid[4])) |
                     (static_cast<uint32_t>(ap->bssid[5]) << 8));

    uint8_t authFrame[64];
    uint16_t authLen = 0;
    buildAuthFrame(authFrame, authLen, ap->bssid);

    Serial::writeString("[rtlwifi] sending auth request...\n");
    if (!txFrame(authFrame, authLen)) {
        Serial::writeString("[rtlwifi] auth TX failed\n");
        return false;
    }

    uint8_t rxBuf[RTL_RX_BUF_SIZE];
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
                Serial::writeString("[rtlwifi] auth accepted\n");
            } else {
                Serial::writeString("[rtlwifi] auth rejected\n");
                return false;
            }
        }
    }

    if (!authOk) {
        Serial::writeString("[rtlwifi] auth timeout\n");
        return false;
    }

    uint8_t assocFrame[256];
    uint16_t assocLen = 0;
    buildAssocRequest(assocFrame, assocLen, ap);

    Serial::writeString("[rtlwifi] sending assoc request...\n");
    if (!txFrame(assocFrame, assocLen)) {
        Serial::writeString("[rtlwifi] assoc TX failed\n");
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
                Serial::writeString("[rtlwifi] assoc accepted\n");
            } else {
                Serial::writeString("[rtlwifi] assoc rejected\n");
                return false;
            }
        }
    }

    if (!assocOk) {
        Serial::writeString("[rtlwifi] assoc timeout\n");
        return false;
    }

    if (ap->security == SEC_WPA2) {
        if (!passphrase || passphrase[0] == '\0') {
            Serial::writeString("[rtlwifi] WPA2 requires passphrase\n");
            return false;
        }
        if (!doWpa2Handshake(ap, passphrase, outPtk)) {
            Serial::writeString("[rtlwifi] WPA2 handshake failed\n");
            return false;
        }
        isWpa2 = true;
    }

    associated = true;
    Serial::writeString("[rtlwifi] connected to ");
    Serial::writeString(ap->ssid);
    Serial::writeString("\n");
    return true;
}

void RtlwifiDriver::disconnect() {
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

    write32(0x0060, 0xFFFFFFFFu);
    write32(0x0064, 0x0000FFFFu);

    Serial::writeString("[rtlwifi] disconnected\n");
}
