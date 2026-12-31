#include <wireless_rtlwifi.hpp>
#include <heap.hpp>
#include <pci.hpp>
#include <memory.hpp>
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
static uint8_t (*rtlRxBuf)[RTL_RX_BUF_SIZE] = nullptr; // RTL_RX_DESC_COUNT of them, once there is such a card
static uint8_t (*rtlTxBuf)[RTL_TX_BUF_SIZE] = nullptr; // RTL_TX_DESC_COUNT of them, once there is such a card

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
            mmioBase = mapDevice(static_cast<uint64_t>(bar1) << 32 | (bar0 & 0xFFFFFFF0u), 0x20000);
            if (!mmioBase) return false; // out of reach for a 32-bit kernel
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
    if (!rtlRxBuf) rtlRxBuf = static_cast<uint8_t (*)[RTL_RX_BUF_SIZE]>(kmalloc(RTL_RX_DESC_COUNT * RTL_RX_BUF_SIZE));
    if (!rtlRxBuf) return false;
    memset(rtlRxBuf, 0, RTL_RX_DESC_COUNT * RTL_RX_BUF_SIZE);
    if (!rtlTxBuf) rtlTxBuf = static_cast<uint8_t (*)[RTL_TX_BUF_SIZE]>(kmalloc(RTL_TX_DESC_COUNT * RTL_TX_BUF_SIZE));
    if (!rtlTxBuf) return false;
    memset(rtlTxBuf, 0, RTL_TX_DESC_COUNT * RTL_TX_BUF_SIZE);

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


// ---------------------------------------------------------------------------
// Connect implementation
// ---------------------------------------------------------------------------

bool RtlwifiDriver::tune(const AccessPoint& ap, bool join) {
    if (!ready || ap.channel > 14) return false;
    setChannel(ap.channel);
    if (join) {
        write32(0x0060, static_cast<uint32_t>(ap.bssid[0]) | static_cast<uint32_t>(ap.bssid[1]) << 8 |
                        static_cast<uint32_t>(ap.bssid[2]) << 16 | static_cast<uint32_t>(ap.bssid[3]) << 24);
        write32(0x0064, static_cast<uint32_t>(ap.bssid[4]) | static_cast<uint32_t>(ap.bssid[5]) << 8);
    }
    return true;
}
