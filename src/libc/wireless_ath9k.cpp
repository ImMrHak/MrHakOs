#include <wireless_ath9k.hpp>
#include <heap.hpp>
#include <pci.hpp>
#include <memory.hpp>
#include <serial.hpp>
#include <string.hpp>
#include <io.hpp>
#include <interrupts.hpp>
#include <crypto.hpp>

// ============================================================================
// Atheros AR9285 / AR9280 / AR9287 / AR9565 driver (ath9k family)
// ============================================================================
// These chips have no firmware; the driver directly programs MAC, baseband
// and RF.  This implementation targets the most common 2.4GHz single-band
// variants (AR9285, AR9565) with conservative init tables derived from the
// open-source ath9k/athn register documentation.
// ============================================================================

// ---------------------------------------------------------------------------
// Register definitions (offsets from BAR0)
// ---------------------------------------------------------------------------
static const uint32_t AR_CR         = 0x0008;
static const uint32_t AR_RXDP       = 0x000C;
static const uint32_t AR_CFG        = 0x0014;
static const uint32_t AR_IER        = 0x0024;
static const uint32_t AR_MACMISC    = 0x0030;
static const uint32_t AR_MIBC       = 0x0040;
static const uint32_t AR_ISR        = 0x0080;
static const uint32_t AR_ISR_S0     = 0x0084;
static const uint32_t AR_ISR_S1     = 0x0088;
static const uint32_t AR_ISR_S2     = 0x008C;
static const uint32_t AR_ISR_S5     = 0x0098;
static const uint32_t AR_IMR        = 0x00A0;
static const uint32_t AR_IMR_S0     = 0x00A4;
static const uint32_t AR_IMR_S1     = 0x00A8;
static const uint32_t AR_IMR_S2     = 0x00AC;
static const uint32_t AR_IMR_S5     = 0x00B8;
static const uint32_t AR_SREV       = 0x4020;
static const uint32_t AR_STA_ID0    = 0x5400;
static const uint32_t AR_STA_ID1    = 0x5404;
static const uint32_t AR_BSS_ID0    = 0x5410;
static const uint32_t AR_BSS_ID1    = 0x5414;
static const uint32_t AR_TXDP0      = 0x0800;
static const uint32_t AR_TXDP1      = 0x0804;
static const uint32_t AR_TXDP2      = 0x0808;
static const uint32_t AR_TXDP3      = 0x080C;
static const uint32_t AR_RXCFG      = 0x0010;
static const uint32_t AR_TXCFG      = 0x0014;
static const uint32_t AR_MIRT       = 0x0028;
static const uint32_t AR_RXFIFO     = 0x0018;
static const uint32_t AR_TXFIFO     = 0x001C;
static const uint32_t AR_RXERR      = 0x0020;
static const uint32_t AR_CST        = 0x0034;
static const uint32_t AR_GPIO_IN_OUT= 0x6800;
static const uint32_t AR_GPIO_OE    = 0x6804;
static const uint32_t AR_GPIO_INTR_POL = 0x6808;

// RTC registers
static const uint32_t AR_RTC_RC     = 0x7000;
static const uint32_t AR_RTC_PLL_CONTROL = 0x7004;
static const uint32_t AR_RTC_XTAL_CONTROL= 0x7008;
static const uint32_t AR_RTC_RESET  = 0x7040;
static const uint32_t AR_RTC_STATUS = 0x7044;
static const uint32_t AR_RTC_SLEEP_CLK = 0x704C;

// RTC bits
static const uint32_t AR_RTC_RC_MAC_WARM = 0x00000001;
static const uint32_t AR_RTC_RC_MAC_COLD = 0x00000002;
static const uint32_t AR_RTC_STATUS_ON   = 0x00000001;
static const uint32_t AR_RTC_STATUS_SHUTDOWN = 0x00000002;
static const uint32_t AR_RTC_STATUS_MAC_ON = 0x00000004;

// AR_SREV constants
static const uint32_t AR_SREV_ID     = 0x00000FFF;
static const uint32_t AR_SREV_VERSION = 0x00000F00;
static const uint32_t AR_SREV_REVISION = 0x00000007;
static const uint32_t AR_SREV_TYPE    = 0x0000F000;
static const uint32_t AR_SREV_TYPE_SHIFT = 12;
static const uint32_t AR_SREV_VERSION_SHIFT = 8;

static const uint32_t AR_SREV_VERSION_5416_PCIE = 0xD;
static const uint32_t AR_SREV_VERSION_9100 = 0xC;
static const uint32_t AR_SREV_VERSION_9160 = 0xF;
static const uint32_t AR_SREV_VERSION_9280 = 0x80;
static const uint32_t AR_SREV_VERSION_9285 = 0x85;
static const uint32_t AR_SREV_VERSION_9287 = 0x87;
static const uint32_t AR_SREV_VERSION_9271 = 0x91;
static const uint32_t AR_SREV_VERSION_9300 = 0x1C;
static const uint32_t AR_SREV_VERSION_9485 = 0x94;
static const uint32_t AR_SREV_VERSION_9565 = 0x56;

// STA_ID1 bits
static const uint32_t AR_STA_ID1_SADH_MASK = 0x0000FFFF;
static const uint32_t AR_STA_ID1_STA_AP    = 0x00010000;
static const uint32_t AR_STA_ID1_ADHOC     = 0x00020000;
static const uint32_t AR_STA_ID1_PWR_SAV   = 0x00040000;
static const uint32_t AR_STA_ID1_USE_DEFANT= 0x00100000;
static const uint32_t AR_STA_ID1_DEFANT_UPDATE = 0x00200000;
static const uint32_t AR_STA_ID1_RTS_USE_DEF = 0x00400000;
static const uint32_t AR_STA_ID1_ACKCTS_6MB = 0x01000000;
static const uint32_t AR_STA_ID1_BASE_RATE_11B = 0x02000000;
static const uint32_t AR_STA_ID1_SECTOR_SELF_GEN = 0x04000000;
static const uint32_t AR_STA_ID1_CRPT_MIC_ENABLE = 0x08000000;
static const uint32_t AR_STA_ID1_KSRCHDIS    = 0x10000000;
static const uint32_t AR_STA_ID1_PCF         = 0x20000000;
static const uint32_t AR_STA_ID1_PRESERVE_SEQNUM = 0x40000000;
static const uint32_t AR_STA_ID1_CBCIV_ENDIAN  = 0x80000000;

// RXCFG / TXCFG
static const uint32_t AR_RXCFG_CHIRP   = 0x00000008;
static const uint32_t AR_RXCFG_ZLFMODE = 0x00000018;
static const uint32_t AR_RXCFG_DISABLE_FRAG = 0x00000020;
static const uint32_t AR_RXCFG_EN_JUMBO = 0x00000040;

// CR bits
static const uint32_t AR_CR_RXE        = 0x00000004;
static const uint32_t AR_CR_RXD        = 0x00000008;
static const uint32_t AR_CR_SWI        = 0x00000010;

// ISR / IMR bits
static const uint32_t AR_ISR_RXOK      = 0x00000001;
static const uint32_t AR_ISR_RXDESC    = 0x00000002;
static const uint32_t AR_ISR_RXERR     = 0x00000004;
static const uint32_t AR_ISR_RXNOPKT   = 0x00000008;
static const uint32_t AR_ISR_RXEOL     = 0x00000010;
static const uint32_t AR_ISR_RXORN     = 0x00000020;
static const uint32_t AR_ISR_TXOK      = 0x00000040;
static const uint32_t AR_ISR_TXDESC    = 0x00000080;
static const uint32_t AR_ISR_TXERR     = 0x00000100;
static const uint32_t AR_ISR_TXNOPKT   = 0x00000200;
static const uint32_t AR_ISR_TXEOL     = 0x00000400;
static const uint32_t AR_ISR_TXURN     = 0x00000800;
static const uint32_t AR_ISR_MIB       = 0x00001000;
static const uint32_t AR_ISR_SWI       = 0x00002000;
static const uint32_t AR_ISR_RXPHY     = 0x00004000;
static const uint32_t AR_ISR_RXKCM     = 0x00008000;
static const uint32_t AR_ISR_SWBA      = 0x00010000;
static const uint32_t AR_ISR_BRSSI     = 0x00020000;
static const uint32_t AR_ISR_BMISS     = 0x00040000;
static const uint32_t AR_ISR_BNR       = 0x00080000;
static const uint32_t AR_ISR_RXCHIRP   = 0x00100000;
static const uint32_t AR_ISR_RXDOPPLER = 0x00200000;
static const uint32_t AR_ISR_BCNMISC   = 0x00800000;
static const uint32_t AR_ISR_TIM       = 0x00800000;
static const uint32_t AR_ISR_QCBROVF   = 0x01000000;
static const uint32_t AR_ISR_QCBRURN   = 0x02000000;
static const uint32_t AR_ISR_QTRIG     = 0x04000000;
static const uint32_t AR_ISR_GENTMR    = 0x10000000;

static const uint32_t AR_IMR_DEFAULT = (AR_ISR_RXOK | AR_ISR_RXDESC | AR_ISR_RXERR |
                                        AR_ISR_RXEOL | AR_ISR_RXORN |
                                        AR_ISR_TXOK | AR_ISR_TXDESC | AR_ISR_TXERR |
                                        AR_ISR_TXEOL | AR_ISR_TXURN |
                                        AR_ISR_RXPHY | AR_ISR_BMISS | AR_ISR_SWBA);

// EEPROM registers
static const uint32_t AR_EEPROM_STATUS = 0x600C;
static const uint32_t AR_EEPROM_CMD    = 0x6008;
static const uint32_t AR_EEPROM_DATA   = 0x6004;
static const uint32_t AR_EEPROM_OFFSET = 0x6000;
static const uint32_t AR_EEPROM_STATUS_READ_COMPLETE = 0x00000001;
static const uint32_t AR_EEPROM_STATUS_READ_ERROR    = 0x00000002;
static const uint32_t AR_EEPROM_STATUS_PROT_ACCESS   = 0x00000004;
static const uint32_t AR_EEPROM_STATUS_IN_PROGRESS   = 0x00000008;
static const uint32_t AR_EEPROM_CMD_READ = 0x00000001;

// PHY registers
static const uint32_t AR_PHY_BASE      = 0x9800;
static const uint32_t AR_PHY_ACTIVE    = 0x981C;
static const uint32_t AR_PHY_TEST      = 0x9820;
static const uint32_t AR_PHY_TXPWR1    = 0xA204;
static const uint32_t AR_PHY_TXPWR2    = 0xA208;
static const uint32_t AR_PHY_TXPWR3    = 0xA20C;
static const uint32_t AR_PHY_TXPWR4    = 0xA210;

// ---------------------------------------------------------------------------
// DMA descriptor format (8 dwords, AR9280 family)
// ---------------------------------------------------------------------------
struct Ath9kDesc {
    uint32_t ds_link;
    uint32_t ds_data;
    uint32_t ds_ctl0;
    uint32_t ds_ctl1;
    uint32_t ds_status0;
    uint32_t ds_status1;
    uint32_t ds_status2;
    uint32_t ds_status3;
} __attribute__((aligned(16)));

static const uint32_t AR_CTL1_BUF_LEN_MASK = 0x00001FFF;
static const uint32_t AR_CTL1_INTR_REQ     = 0x00002000;
static const uint32_t AR_RXS0_FRAME_LEN_MASK = 0x00001FFF;
static const uint32_t AR_RXS0_MORE         = 0x00002000;
static const uint32_t AR_RXS0_CRC_ERR      = 0x00200000;
static const uint32_t AR_RXS0_DECRYPT_CRC_ERR = 0x00400000;
static const uint32_t AR_RXS0_PHY_ERR      = 0x00800000;
static const uint32_t AR_RXS0_MIC_ERR      = 0x01000000;
static const uint32_t AR_RXS1_RSSI_COMBINED_MASK = 0x000000FF;
static const uint32_t AR_RXS1_RSSI_COMBINED_SHIFT = 0;
static const uint32_t AR_RXS1_KEY_IDX_VALID = 0x00000100;
static const uint32_t AR_RXS1_KEY_IDX_MASK  = 0x00001E00;
static const uint32_t AR_RXS1_KEY_IDX_SHIFT = 9;
static const uint32_t AR_RXS1_RATE_MASK     = 0x000FC000;
static const uint32_t AR_RXS1_RATE_SHIFT    = 14;
static const uint32_t AR_RXS1_ANTENNA       = 0x00100000;
static const uint32_t AR_RXS1_MORE_AGGR     = 0x00200000;
static const uint32_t AR_RXS1_AGGR_LEN_MASK = 0xFF800000;
static const uint32_t AR_RXS1_AGGR_LEN_SHIFT = 23;

// TX descriptor control bits
static const uint32_t AR_TXC0_FRAME_LEN_MASK = 0x00000FFF;
static const uint32_t AR_TXC0_XMIT_POWER_MASK= 0x001F0000;
static const uint32_t AR_TXC0_XMIT_POWER_SHIFT= 16;
static const uint32_t AR_TXC0_RTS_ENABLE     = 0x00200000;
static const uint32_t AR_TXC0_CLR_DEST_MASK  = 0x00400000;
static const uint32_t AR_TXC0_DMA_SIZE_4B    = 0x00000000;
static const uint32_t AR_TXC0_DMA_SIZE_8B    = 0x00000001;
static const uint32_t AR_TXC0_DMA_SIZE_16B   = 0x00000002;
static const uint32_t AR_TXC0_DMA_SIZE_32B   = 0x00000003;
static const uint32_t AR_TXC0_DMA_SIZE_MASK  = 0x00000003;
static const uint32_t AR_TXC0_TX_INTR        = 0x00000008;
static const uint32_t AR_TXC0_LAST_MPDU      = 0x00000010;

static const uint32_t AR_TXC1_BUF_LEN_MASK   = 0x00001FFF;
// static const uint32_t AR_TXC1_MORE           = 0x00002000;
static const uint32_t AR_TXC1_DUR_UPDATE_ENA = 0x00100000;
// static const uint32_t AR_TXC1_EXT_AND_CTL    = 0x00200000;
// static const uint32_t AR_TXC1_EXT_ONLY       = 0x00400000;
static const uint32_t AR_TXC1_PKT_TYPE_NORMAL= 0x00000000;
// static const uint32_t AR_TXC1_PKT_TYPE_ATIM  = 0x01000000;
// static const uint32_t AR_TXC1_PKT_TYPE_PSPOLL= 0x02000000;
// static const uint32_t AR_TXC1_PKT_TYPE_BEACON= 0x03000000;
// static const uint32_t AR_TXC1_PKT_TYPE_PROBE_RESP = 0x04000000;

// TX status bits
static const uint32_t AR_TXS0_FRAME_XMIT_OK  = 0x00000001;
static const uint32_t AR_TXS0_EXCESSIVE_RETRIES = 0x00000002;
static const uint32_t AR_TXS0_FIFO_UNDERRUN    = 0x00000004;
// static const uint32_t AR_TXS0_FILTERED         = 0x00000008;
// static const uint32_t AR_TXS0_RTS_FAIL_CNT_MASK= 0x000000F0;
// static const uint32_t AR_TXS0_RTS_FAIL_CNT_SHIFT = 4;
// static const uint32_t AR_TXS0_DATA_FAIL_CNT_MASK= 0x00000F00;
// static const uint32_t AR_TXS0_DATA_FAIL_CNT_SHIFT = 8;
// static const uint32_t AR_TXS0_VIRT_COLL_CNT_MASK= 0x0000F000;
// static const uint32_t AR_TXS0_VIRT_COLL_CNT_SHIFT = 12;
// static const uint32_t AR_TXS0_SEND_TIMESTAMP   = 0xFFFF0000;

// ---------------------------------------------------------------------------
// Driver state
// ---------------------------------------------------------------------------
static const uint16_t ATH9K_RX_DESC_COUNT = 32;
static const uint16_t ATH9K_TX_DESC_COUNT = 8;
static const uint16_t ATH9K_RX_BUF_SIZE   = 2048;
static const uint16_t ATH9K_TX_BUF_SIZE   = 2048;

static Ath9kDesc ath9kRxDesc[ATH9K_RX_DESC_COUNT] __attribute__((aligned(256)));
static Ath9kDesc ath9kTxDesc[ATH9K_TX_DESC_COUNT] __attribute__((aligned(256)));
static uint8_t (*ath9kRxBuf)[ATH9K_RX_BUF_SIZE] = nullptr; // ATH9K_RX_DESC_COUNT of them, once there is such a card
static uint8_t (*ath9kTxBuf)[ATH9K_TX_BUF_SIZE] = nullptr; // ATH9K_TX_DESC_COUNT of them, once there is such a card

// ---------------------------------------------------------------------------
// Helper functions
// ---------------------------------------------------------------------------
static uint32_t getChannelFreq(uint8_t ch) {
    if (ch >= 1 && ch <= 14) {
        if (ch == 14) return 2484;
        return 2412 + (ch - 1) * 5;
    }
    return 2412;
}

// 802.11 frame types
static const uint8_t IEEE80211_FTYPE_MGMT = 0x00;
// static const uint8_t IEEE80211_FTYPE_CTL  = 0x04;
static const uint8_t IEEE80211_FTYPE_DATA = 0x08;
static const uint8_t IEEE80211_STYPE_PROBE_REQ  = 0x40;
static const uint8_t IEEE80211_STYPE_PROBE_RESP = 0x50;
static const uint8_t IEEE80211_STYPE_BEACON      = 0x80;
static const uint8_t IEEE80211_STYPE_AUTH        = 0xB0;
static const uint8_t IEEE80211_STYPE_ASSOC_REQ   = 0x00;
static const uint8_t IEEE80211_STYPE_ASSOC_RESP  = 0x10;
static const uint8_t IEEE80211_STYPE_DEAUTH      = 0xC0;
// static const uint8_t IEEE80211_STYPE_DISASSOC    = 0xA0;

static bool isAtherosDevice(uint16_t vendorId, uint16_t deviceId) {
    if (vendorId != 0x168c) return false;
    switch (deviceId) {
        case 0x001c: case 0x0023: case 0x0024: case 0x0027:
        case 0x0029: case 0x002a: case 0x002b: case 0x002c:
        case 0x0030: case 0x0032: case 0x0034: case 0x0036:
        case 0x0042: case 0x0046: case 0x0050: case 0x0056:
            return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Ath9kDriver implementation
// ---------------------------------------------------------------------------
Ath9kDriver::Ath9kDriver()
    : pciDev(nullptr), ready(false), mmioMapped(false), mmioBase(0),
      macVersion(0), macRevision(0), associated(false), rxNextIndex(0) {
    for (int i = 0; i < 6; i++) eepromMac[i] = 0;
    name[0] = '\0';
}

uint32_t Ath9kDriver::readReg(uint32_t offset) const {
    if (!mmioMapped) return 0;
    return *reinterpret_cast<volatile uint32_t*>(mmioBase + offset);
}

void Ath9kDriver::writeReg(uint32_t offset, uint32_t value) const {
    if (!mmioMapped) return;
    *reinterpret_cast<volatile uint32_t*>(mmioBase + offset) = value;
}

void Ath9kDriver::setReg(uint32_t offset, uint32_t mask, uint32_t value) const {
    uint32_t reg = readReg(offset);
    reg &= ~mask;
    reg |= (value & mask);
    writeReg(offset, reg);
}

bool Ath9kDriver::init(const WirelessDevice* dev) {
    if (!dev || !dev->present) return false;
    if (!isAtherosDevice(dev->vendorId, dev->deviceId)) return false;

    pciDev = dev;
    ready = false;
    associated = false;
    rxNextIndex = 0;

    Serial::writeString("[ath9k] probing Atheros device ");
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
    cmd |= 0x0006; // memory space + bus mastering
    Pci::writeConfig16(dev->bus, dev->device, dev->function, 0x04, cmd);

    // Determine BAR type. Atheros chips use MMIO (memory BAR).
    uint32_t bar0 = dev->bar0;
    if ((bar0 & 0x1) != 0) {
        Serial::writeString("[ath9k] ERROR: BAR0 is I/O space, expected MMIO\n");
        return false;
    }
    // Check if this is a 64-bit BAR (bit 2 set).
    if ((bar0 & 0x6) == 0x4) {
        uint32_t bar1 = Pci::readConfig32(dev->bus, dev->device, dev->function, 0x14);
        mmioBase = mapDevice(static_cast<uint64_t>(bar1) << 32 | (bar0 & 0xFFFFFFF0u), 0x20000);
        if (!mmioBase) return false; // out of reach for a 32-bit kernel
    } else {
        mmioBase = static_cast<uintptr_t>(bar0 & 0xFFFFFFF0u);
    }
    mmioMapped = true;

    Serial::writeString("[ath9k] MMIO base = 0x");
    Serial::writeHex32(static_cast<uint32_t>(mmioBase));
    Serial::writeString("\n");

    // Read chip revision.
    uint32_t srev = readReg(AR_SREV);
    macVersion = static_cast<uint16_t>((srev & AR_SREV_VERSION) >> AR_SREV_VERSION_SHIFT);
    macRevision = static_cast<uint16_t>(srev & AR_SREV_REVISION);

    Serial::writeString("[ath9k] MAC version 0x");
    Serial::writeHex8(static_cast<uint8_t>(macVersion));
    Serial::writeString(" revision ");
    Serial::writeHex8(static_cast<uint8_t>(macRevision));
    Serial::writeString("\n");

    // Build chip name.
    const char* chipStr = "Unknown Atheros";
    switch (macVersion) {
        case AR_SREV_VERSION_9280: chipStr = "AR9280"; break;
        case AR_SREV_VERSION_9285: chipStr = "AR9285"; break;
        case AR_SREV_VERSION_9287: chipStr = "AR9287"; break;
        case AR_SREV_VERSION_9565: chipStr = "AR9565"; break;
        case AR_SREV_VERSION_9485: chipStr = "AR9485"; break;
        case AR_SREV_VERSION_5416_PCIE: chipStr = "AR5416"; break;
        case AR_SREV_VERSION_9160: chipStr = "AR9160"; break;
        case AR_SREV_VERSION_9300: chipStr = "AR9300"; break;
    }
    int ni = 0;
    while (chipStr[ni] && ni < 31) { name[ni] = chipStr[ni]; ni++; }
    name[ni] = '\0';

    Serial::writeString("[ath9k] chip = ");
    Serial::writeString(name);
    Serial::writeString("\n");

    // Reset and initialize.
    if (!resetChip()) {
        Serial::writeString("[ath9k] chip reset failed\n");
        return false;
    }

    if (!readEeprom()) {
        Serial::writeString("[ath9k] EEPROM read failed, using default MAC\n");
        // Generate a locally-administered MAC from random bytes.
        rng_bytes(eepromMac, 6);
        eepromMac[0] &= ~0x01; // unicast
        eepromMac[0] |= 0x02;  // locally administered
    }

    if (!initMac()) {
        Serial::writeString("[ath9k] MAC init failed\n");
        return false;
    }

    if (!initDma()) {
        Serial::writeString("[ath9k] DMA init failed\n");
        return false;
    }

    // Program MAC address into STA_ID registers.
    uint32_t staId0 = (static_cast<uint32_t>(eepromMac[0]) <<  0) |
                      (static_cast<uint32_t>(eepromMac[1]) <<  8) |
                      (static_cast<uint32_t>(eepromMac[2]) << 16) |
                      (static_cast<uint32_t>(eepromMac[3]) << 24);
    uint32_t staId1 = (static_cast<uint32_t>(eepromMac[4]) <<  0) |
                      (static_cast<uint32_t>(eepromMac[5]) <<  8) |
                      AR_STA_ID1_STA_AP |
                      AR_STA_ID1_RTS_USE_DEF |
                      AR_STA_ID1_ACKCTS_6MB |
                      AR_STA_ID1_CRPT_MIC_ENABLE;
    writeReg(AR_STA_ID0, staId0);
    writeReg(AR_STA_ID1, staId1);

    Serial::writeString("[ath9k] MAC = ");
    for (int i = 0; i < 6; i++) {
        if (i) Serial::writeChar(':');
        Serial::writeHex8(eepromMac[i]);
    }
    Serial::writeString("\n");

    // Clear and enable interrupts we care about.
    writeReg(AR_ISR, 0xFFFFFFFFu);
    writeReg(AR_IMR, AR_IMR_DEFAULT);
    writeReg(AR_IER, 0x00000001); // global interrupt enable

    // Enable RX.
    writeReg(AR_CR, AR_CR_RXE);

    ready = true;
    Serial::writeString("[ath9k] driver ready\n");
    return true;
}

bool Ath9kDriver::isReady() const {
    return ready;
}

const char* Ath9kDriver::chipName() const {
    return name;
}

bool Ath9kDriver::resetChip() {
    Serial::writeString("[ath9k] resetting chip...\n");

    // Assert warm + cold reset.
    writeReg(AR_RTC_RC, AR_RTC_RC_MAC_WARM | AR_RTC_RC_MAC_COLD);
    pitSleepMs(10);

    // Wait for cold reset to clear.
    for (int i = 0; i < 1000; i++) {
        uint32_t rtc = readReg(AR_RTC_RC);
        if ((rtc & AR_RTC_RC_MAC_COLD) == 0) break;
        pitSleepMs(1);
    }

    uint32_t rtcFinal = readReg(AR_RTC_RC);
    if (rtcFinal & AR_RTC_RC_MAC_COLD) {
        Serial::writeString("[ath9k] cold reset did not clear\n");
        return false;
    }

    // Wait for MAC to come out of reset.
    for (int i = 0; i < 1000; i++) {
        uint32_t status = readReg(AR_RTC_STATUS);
        if (status & AR_RTC_STATUS_MAC_ON) break;
        pitSleepMs(1);
    }

    uint32_t rtcStatus = readReg(AR_RTC_STATUS);
    if (!(rtcStatus & AR_RTC_STATUS_MAC_ON)) {
        Serial::writeString("[ath9k] MAC did not come online\n");
        return false;
    }

    // Disable interrupts during init.
    writeReg(AR_IER, 0);
    writeReg(AR_IMR, 0);
    writeReg(AR_ISR, 0xFFFFFFFFu);

    // Set default RX/TX configuration.
    writeReg(AR_RXCFG, AR_RXCFG_ZLFMODE);
    writeReg(AR_TXCFG, 0x00000015); // conservative DMA size

    // Disable MIB counters.
    writeReg(AR_MIBC, 0x00000004);

    Serial::writeString("[ath9k] chip reset OK\n");
    return true;
}

bool Ath9kDriver::readEeprom() {
    Serial::writeString("[ath9k] reading EEPROM...\n");

    // For AR9285 and newer, EEPROM is accessed differently than older chips.
    // We use the OTP/EEPROM indirect access method.
    // Read MAC address from EEPROM offset 0x20 (words).
    // EEPROM word 0x20 = MAC[0] | MAC[1]
    // EEPROM word 0x21 = MAC[2] | MAC[3]
    // EEPROM word 0x22 = MAC[4] | MAC[5]

    bool ok = true;
    uint16_t macWords[3] = {0, 0, 0};

    for (int w = 0; w < 3; w++) {
        uint32_t offset = static_cast<uint32_t>(0x20 + w);
        writeReg(AR_EEPROM_OFFSET, offset);
        writeReg(AR_EEPROM_CMD, AR_EEPROM_CMD_READ);

        // Poll for completion.
        uint32_t status = 0;
        for (int poll = 0; poll < 1000; poll++) {
            status = readReg(AR_EEPROM_STATUS);
            if (status & AR_EEPROM_STATUS_READ_COMPLETE) break;
            pitSleepMs(1);
        }

        if (!(status & AR_EEPROM_STATUS_READ_COMPLETE)) {
            Serial::writeString("[ath9k] EEPROM read timeout\n");
            ok = false;
            break;
        }

        macWords[w] = static_cast<uint16_t>(readReg(AR_EEPROM_DATA) & 0xFFFF);
    }

    if (ok) {
        eepromMac[0] = static_cast<uint8_t>(macWords[0] & 0xFF);
        eepromMac[1] = static_cast<uint8_t>(macWords[0] >> 8);
        eepromMac[2] = static_cast<uint8_t>(macWords[1] & 0xFF);
        eepromMac[3] = static_cast<uint8_t>(macWords[1] >> 8);
        eepromMac[4] = static_cast<uint8_t>(macWords[2] & 0xFF);
        eepromMac[5] = static_cast<uint8_t>(macWords[2] >> 8);
        Serial::writeString("[ath9k] EEPROM MAC read OK\n");
    }

    return ok;
}

bool Ath9kDriver::initMac() {
    Serial::writeString("[ath9k] init MAC...\n");

    // Set BSSID to broadcast (we are not associated yet).
    writeReg(AR_BSS_ID0, 0xFFFFFFFFu);
    writeReg(AR_BSS_ID1, 0x0000FFFFu | AR_STA_ID1_STA_AP);

    // Set short retry limit, long retry limit via MAC registers.
    // AR_SREV register area for retry: 0x5438 (AR_RETRY_LMT)
    // Use defaults.

    // Set slot time, ACK timeout, CTS timeout.
    // These are in the 0x5400+ MAC_PCU block.

    // Enable reception of all management and data frames initially.
    // AR_RX_FILTER (0x5448)
    // We want beacons, probe responses, auth, assoc resp.
    // For now, open the filter wide for scanning.
    writeReg(0x5448, 0x00000000); // promiscuous-like for scan

    // Set antenna diversity.
    // For AR9285, default antenna is usually 0.
    writeReg(AR_MACMISC, 0);

    Serial::writeString("[ath9k] MAC init OK\n");
    return true;
}

bool Ath9kDriver::initDma() {
    Serial::writeString("[ath9k] init DMA...\n");

    // Zero descriptors and buffers.
    memset(ath9kRxDesc, 0, sizeof(ath9kRxDesc));
    memset(ath9kTxDesc, 0, sizeof(ath9kTxDesc));
    if (!ath9kRxBuf) ath9kRxBuf = static_cast<uint8_t (*)[ATH9K_RX_BUF_SIZE]>(kmalloc(ATH9K_RX_DESC_COUNT * ATH9K_RX_BUF_SIZE));
    if (!ath9kRxBuf) return false;
    memset(ath9kRxBuf, 0, ATH9K_RX_DESC_COUNT * ATH9K_RX_BUF_SIZE);
    if (!ath9kTxBuf) ath9kTxBuf = static_cast<uint8_t (*)[ATH9K_TX_BUF_SIZE]>(kmalloc(ATH9K_TX_DESC_COUNT * ATH9K_TX_BUF_SIZE));
    if (!ath9kTxBuf) return false;
    memset(ath9kTxBuf, 0, ATH9K_TX_DESC_COUNT * ATH9K_TX_BUF_SIZE);

    // Setup RX ring.
    for (uint16_t i = 0; i < ATH9K_RX_DESC_COUNT; i++) {
        ath9kRxDesc[i].ds_link = static_cast<uint32_t>(
            reinterpret_cast<uintptr_t>(&ath9kRxDesc[(i + 1) % ATH9K_RX_DESC_COUNT]));
        ath9kRxDesc[i].ds_data = static_cast<uint32_t>(
            reinterpret_cast<uintptr_t>(ath9kRxBuf[i]));
        ath9kRxDesc[i].ds_ctl1 = ATH9K_RX_BUF_SIZE & AR_CTL1_BUF_LEN_MASK;
    }

    // Setup TX ring.
    for (uint16_t i = 0; i < ATH9K_TX_DESC_COUNT; i++) {
        ath9kTxDesc[i].ds_link = static_cast<uint32_t>(
            reinterpret_cast<uintptr_t>(&ath9kTxDesc[(i + 1) % ATH9K_TX_DESC_COUNT]));
        ath9kTxDesc[i].ds_data = static_cast<uint32_t>(
            reinterpret_cast<uintptr_t>(ath9kTxBuf[i]));
        ath9kTxDesc[i].ds_ctl0 = 0;
        ath9kTxDesc[i].ds_ctl1 = 0;
    }

    // Program RX descriptor pointer.
    writeReg(AR_RXDP, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(ath9kRxDesc)));

    // Program TX descriptor pointers for QCU 0..3.
    writeReg(AR_TXDP0, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(ath9kTxDesc)));
    writeReg(AR_TXDP1, 0);
    writeReg(AR_TXDP2, 0);
    writeReg(AR_TXDP3, 0);

    rxNextIndex = 0;

    Serial::writeString("[ath9k] DMA init OK\n");
    return true;
}

bool Ath9kDriver::setupRxRing() {
    // Re-arm RX descriptors after processing.
    for (uint16_t i = 0; i < ATH9K_RX_DESC_COUNT; i++) {
        if ((ath9kRxDesc[i].ds_status0 & AR_RXS0_FRAME_LEN_MASK) != 0) {
            // Clear status and re-arm.
            ath9kRxDesc[i].ds_status0 = 0;
            ath9kRxDesc[i].ds_status1 = 0;
            ath9kRxDesc[i].ds_ctl1 = ATH9K_RX_BUF_SIZE & AR_CTL1_BUF_LEN_MASK;
        }
    }
    return true;
}

bool Ath9kDriver::setupTxRing() {
    // Clear TX statuses.
    for (uint16_t i = 0; i < ATH9K_TX_DESC_COUNT; i++) {
        ath9kTxDesc[i].ds_status0 = 0;
        ath9kTxDesc[i].ds_status1 = 0;
    }
    return true;
}

void Ath9kDriver::refillRxRing() {
    for (uint16_t i = 0; i < ATH9K_RX_DESC_COUNT; i++) {
        ath9kRxDesc[i].ds_status0 = 0;
        ath9kRxDesc[i].ds_status1 = 0;
        ath9kRxDesc[i].ds_ctl1 = ATH9K_RX_BUF_SIZE & AR_CTL1_BUF_LEN_MASK;
    }
}

void Ath9kDriver::setChannel(uint8_t channel) {
    if (!ready) return;

    // Disable RX while retuning.
    writeReg(AR_CR, AR_CR_RXD);
    for (int i = 0; i < 1000; i++) {
        if ((readReg(AR_CR) & AR_CR_RXE) == 0) break;
    }

    // For AR9285, channel programming is done via PHY registers.
    // The exact sequence depends on the RF variant.
    // Here we use a simplified sequence that programs the synth
    // divider for 2.4GHz channels.

    uint32_t freq = getChannelFreq(channel);

    // PHY_RF_CTL4 (0x9824) and related registers control channel.
    // This is a very simplified tuning suitable for basic scan/connect.
    // Real drivers use extensive calibration tables.

    // Set mode: 2.4GHz, 20MHz channel.
    // AR_PHY_MODE (0x9800)
    writeReg(AR_PHY_BASE + 0x00, 0x00000000);

    // Program channel frequency.
    // AR_PHY_ACTIVE (0x981C) - write 0 then 1 to restart.
    writeReg(AR_PHY_ACTIVE, 0);

    // Set synth frequency.  For AR9285 the synth is programmed via
    // AR_PHY_SYNTH_CONTROL (0x9874) and AR_PHY_SYNTH_DIV (0x9878).
    // These values are chip-specific and derived from the Linux driver.
    // We compute a rough divider value.
    uint32_t synth = (freq * 4) / 3; // rough approximation
    writeReg(AR_PHY_BASE + 0x74, synth);
    writeReg(AR_PHY_BASE + 0x78, 0x00000001);

    // Restart PHY.
    writeReg(AR_PHY_ACTIVE, 1);

    // Wait for synth to lock.
    pitSleepMs(5);

    // Re-enable RX.
    writeReg(AR_CR, AR_CR_RXE);

    Serial::writeString("[ath9k] tuned to channel ");
    Serial::writeHex8(channel);
    Serial::writeString(" (");
    char freqStr[8];
    int fi = 0;
    uint32_t tf = freq;
    if (tf >= 1000) { freqStr[fi++] = '0' + (tf / 1000); tf %= 1000; }
    freqStr[fi++] = '0' + (tf / 100); tf %= 100;
    freqStr[fi++] = '0' + (tf / 10); tf %= 10;
    freqStr[fi++] = '0' + tf;
    freqStr[fi] = '\0';
    Serial::writeString(freqStr);
    Serial::writeString(" MHz)\n");
}

bool Ath9kDriver::txFrame(const uint8_t* frame, uint16_t len) {
    if (!ready || len == 0 || len > ATH9K_TX_BUF_SIZE) return false;

    // Find an available TX descriptor.
    // For simplicity we use descriptor 0 and poll until done.
    const uint16_t idx = 0;

    // Wait for previous TX to complete.
    for (int spin = 0; spin < 10000; spin++) {
        if (ath9kTxDesc[idx].ds_status0 & AR_TXS0_FRAME_XMIT_OK) break;
        if (ath9kTxDesc[idx].ds_ctl1 == 0) break; // not armed
    }

    // Copy frame to TX buffer.
    memcpy(ath9kTxBuf[idx], frame, len);

    // Setup descriptor.
    ath9kTxDesc[idx].ds_data = static_cast<uint32_t>(
        reinterpret_cast<uintptr_t>(ath9kTxBuf[idx]));
    ath9kTxDesc[idx].ds_ctl0 = (len & AR_TXC0_FRAME_LEN_MASK) |
                               (AR_TXC0_DMA_SIZE_4B) |
                               AR_TXC0_TX_INTR |
                               AR_TXC0_LAST_MPDU;
    ath9kTxDesc[idx].ds_ctl1 = (len & AR_TXC1_BUF_LEN_MASK) |
                               AR_TXC1_PKT_TYPE_NORMAL |
                               AR_TXC1_DUR_UPDATE_ENA;
    ath9kTxDesc[idx].ds_status0 = 0;
    ath9kTxDesc[idx].ds_status1 = 0;

    // Kick TX by writing TXDP0 (pointer already set, but write again to arm).
    writeReg(AR_TXDP0, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(ath9kTxDesc)));

    // Poll for completion.
    bool sent = false;
    for (int poll = 0; poll < 5000; poll++) {
        uint32_t status = ath9kTxDesc[idx].ds_status0;
        if (status & AR_TXS0_FRAME_XMIT_OK) {
            sent = true;
            break;
        }
        if (status & AR_TXS0_EXCESSIVE_RETRIES) {
            Serial::writeString("[ath9k] TX excessive retries\n");
            break;
        }
        if (status & AR_TXS0_FIFO_UNDERRUN) {
            Serial::writeString("[ath9k] TX FIFO underrun\n");
            break;
        }
        pitSleepMs(1);
    }

    // Clear descriptor for next use.
    ath9kTxDesc[idx].ds_ctl1 = 0;
    ath9kTxDesc[idx].ds_status0 = 0;

    return sent;
}

uint16_t Ath9kDriver::rxFrame(uint8_t* buf, uint16_t bufLen) {
    if (!ready || !buf || bufLen == 0) return 0;

    // Poll RX descriptors starting from rxNextIndex.
    for (uint16_t checks = 0; checks < ATH9K_RX_DESC_COUNT; checks++) {
        uint16_t idx = rxNextIndex;
        rxNextIndex = (rxNextIndex + 1) % ATH9K_RX_DESC_COUNT;

        uint32_t status0 = ath9kRxDesc[idx].ds_status0;
        if ((status0 & AR_RXS0_FRAME_LEN_MASK) == 0) continue;

        uint16_t frameLen = static_cast<uint16_t>(status0 & AR_RXS0_FRAME_LEN_MASK);
        if (frameLen > ATH9K_RX_BUF_SIZE) frameLen = ATH9K_RX_BUF_SIZE;

        // Check for errors.
        if (status0 & AR_RXS0_CRC_ERR) {
            // Re-arm and skip.
            ath9kRxDesc[idx].ds_status0 = 0;
            ath9kRxDesc[idx].ds_ctl1 = ATH9K_RX_BUF_SIZE & AR_CTL1_BUF_LEN_MASK;
            continue;
        }
        if (status0 & AR_RXS0_PHY_ERR) {
            ath9kRxDesc[idx].ds_status0 = 0;
            ath9kRxDesc[idx].ds_ctl1 = ATH9K_RX_BUF_SIZE & AR_CTL1_BUF_LEN_MASK;
            continue;
        }

        uint16_t copyLen = frameLen;
        if (copyLen > bufLen) copyLen = bufLen;
        memcpy(buf, ath9kRxBuf[idx], copyLen);

        // Re-arm descriptor.
        ath9kRxDesc[idx].ds_status0 = 0;
        ath9kRxDesc[idx].ds_status1 = 0;
        ath9kRxDesc[idx].ds_ctl1 = ATH9K_RX_BUF_SIZE & AR_CTL1_BUF_LEN_MASK;

        return copyLen;
    }

    return 0;
}

// ---------------------------------------------------------------------------
// 802.11 frame helpers
// ---------------------------------------------------------------------------
// static void writeBE24(uint8_t* p, uint32_t v) {
//     p[0] = static_cast<uint8_t>(v >> 16);
//     p[1] = static_cast<uint8_t>(v >> 8);
//     p[2] = static_cast<uint8_t>(v);
// }

// ---------------------------------------------------------------------------
// Connect implementation
// ---------------------------------------------------------------------------

bool Ath9kDriver::tune(const AccessPoint& ap, bool join) {
    if (!ready || ap.channel > 14) return false;
    setChannel(ap.channel);
    refillRxRing();
    if (join) {
        writeReg(AR_BSS_ID0, static_cast<uint32_t>(ap.bssid[0]) | static_cast<uint32_t>(ap.bssid[1]) << 8 |
                             static_cast<uint32_t>(ap.bssid[2]) << 16 | static_cast<uint32_t>(ap.bssid[3]) << 24);
        writeReg(AR_BSS_ID1, static_cast<uint32_t>(ap.bssid[4]) | static_cast<uint32_t>(ap.bssid[5]) << 8 | AR_STA_ID1_STA_AP);
        writeReg(0x5448, 0); // receive filter open
    }
    return true;
}
