#include <wireless_ath9k.hpp>
#include <pci.hpp>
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
static uint8_t ath9kRxBuf[ATH9K_RX_DESC_COUNT][ATH9K_RX_BUF_SIZE] __attribute__((aligned(16)));
static uint8_t ath9kTxBuf[ATH9K_TX_DESC_COUNT][ATH9K_TX_BUF_SIZE] __attribute__((aligned(16)));

// 2.4GHz channel -> frequency mapping
static const uint8_t CHANNEL_LIST_2G[] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14};
static const uint8_t CHANNEL_COUNT_2G = sizeof(CHANNEL_LIST_2G);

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
        mmioBase = (static_cast<uintptr_t>(bar1) << 32) | (bar0 & 0xFFFFFFF0u);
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
    memset(ath9kRxBuf, 0, sizeof(ath9kRxBuf));
    memset(ath9kTxBuf, 0, sizeof(ath9kTxBuf));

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
static void writeLE16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
}

// static void writeBE24(uint8_t* p, uint32_t v) {
//     p[0] = static_cast<uint8_t>(v >> 16);
//     p[1] = static_cast<uint8_t>(v >> 8);
//     p[2] = static_cast<uint8_t>(v);
// }

static uint16_t readLE16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

static uint8_t* appendIe(uint8_t* p, uint8_t id, const uint8_t* data, uint8_t len) {
    *p++ = id;
    *p++ = len;
    for (uint8_t i = 0; i < len; i++) *p++ = data[i];
    return p;
}

void Ath9kDriver::buildProbeRequest(uint8_t* frame, uint16_t& len) {
    // Frame control: Management, Probe Request
    frame[0] = IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_PROBE_REQ;
    frame[1] = 0;
    // Duration
    frame[2] = 0; frame[3] = 0;
    // DA = broadcast
    for (int i = 0; i < 6; i++) frame[4 + i] = 0xFF;
    // SA = our MAC
    for (int i = 0; i < 6; i++) frame[10 + i] = eepromMac[i];
    // BSSID = broadcast
    for (int i = 0; i < 6; i++) frame[16 + i] = 0xFF;
    // Sequence number (fixed for simplicity)
    frame[22] = 0x00; frame[23] = 0x00;

    uint8_t* ie = frame + 24;

    // SSID: empty (wildcard)
    ie = appendIe(ie, 0, nullptr, 0);

    // Supported rates: 1, 2, 5.5, 11, 6, 9, 12, 18 Mbps
    static const uint8_t rates[] = {0x82, 0x84, 0x8B, 0x96, 0x0C, 0x12, 0x18, 0x24};
    ie = appendIe(ie, 1, rates, sizeof(rates));

    // Extended supported rates: 24, 36, 48, 54 Mbps
    static const uint8_t extRates[] = {0x30, 0x48, 0x60, 0x6C};
    ie = appendIe(ie, 50, extRates, sizeof(extRates));

    // DS parameter set: channel (set later, placeholder 0)
    static const uint8_t dsChan[] = {0};
    ie = appendIe(ie, 3, dsChan, 1);

    len = static_cast<uint16_t>(ie - frame);
}

void Ath9kDriver::buildAuthFrame(uint8_t* frame, uint16_t& len, const uint8_t* bssid) {
    frame[0] = IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_AUTH;
    frame[1] = 0;
    frame[2] = 0; frame[3] = 0; // duration
    for (int i = 0; i < 6; i++) frame[4 + i] = bssid[i];  // DA
    for (int i = 0; i < 6; i++) frame[10 + i] = eepromMac[i]; // SA
    for (int i = 0; i < 6; i++) frame[16 + i] = bssid[i]; // BSSID
    frame[22] = 0x00; frame[23] = 0x00; // seq

    // Auth algorithm: Open System (0)
    frame[24] = 0x00; frame[25] = 0x00;
    // Auth transaction: 1
    frame[26] = 0x01; frame[27] = 0x00;
    // Status: 0
    frame[28] = 0x00; frame[29] = 0x00;

    len = 30;
}

void Ath9kDriver::buildAssocRequest(uint8_t* frame, uint16_t& len, const AccessPoint* ap) {
    frame[0] = IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_ASSOC_REQ;
    frame[1] = 0;
    frame[2] = 0; frame[3] = 0;
    for (int i = 0; i < 6; i++) frame[4 + i] = ap->bssid[i];
    for (int i = 0; i < 6; i++) frame[10 + i] = eepromMac[i];
    for (int i = 0; i < 6; i++) frame[16 + i] = ap->bssid[i];
    frame[22] = 0x00; frame[23] = 0x00;

    // Capability info: ESS, short preamble
    frame[24] = 0x01; frame[25] = 0x00;
    // Listen interval
    frame[26] = 0x0A; frame[27] = 0x00;

    uint8_t* ie = frame + 28;

    // SSID
    uint8_t ssidLen = 0;
    while (ap->ssid[ssidLen] && ssidLen < 32) ssidLen++;
    ie = appendIe(ie, 0, reinterpret_cast<const uint8_t*>(ap->ssid), ssidLen);

    // Supported rates
    static const uint8_t rates[] = {0x82, 0x84, 0x8B, 0x96, 0x0C, 0x12, 0x18, 0x24};
    ie = appendIe(ie, 1, rates, sizeof(rates));

    static const uint8_t extRates[] = {0x30, 0x48, 0x60, 0x6C};
    ie = appendIe(ie, 50, extRates, sizeof(extRates));

    len = static_cast<uint16_t>(ie - frame);
}

// ---------------------------------------------------------------------------
// Scan implementation
// ---------------------------------------------------------------------------
bool Ath9kDriver::scan(AccessPoint* aps, uint8_t& apCount, uint8_t maxAps) {
    if (!ready) {
        Serial::writeString("[ath9k] scan: driver not ready\n");
        return false;
    }

    apCount = 0;
    Serial::writeString("[ath9k] starting active scan...\n");

    uint8_t probeFrame[256];
    uint16_t probeLen = 0;
    buildProbeRequest(probeFrame, probeLen);

    uint8_t rxFrameBuf[ATH9K_RX_BUF_SIZE];

    // Scan each 2.4GHz channel.
    for (uint8_t ci = 0; ci < CHANNEL_COUNT_2G && apCount < maxAps; ci++) {
        uint8_t ch = CHANNEL_LIST_2G[ci];
        setChannel(ch);
        refillRxRing();

        // Update DS parameter set IE in probe request.
        // The DS IE is the last one we appended; find it by scanning backward.
        // For simplicity we rebuild the probe request each time.
        buildProbeRequest(probeFrame, probeLen);
        // Insert channel into DS parameter set (last IE, offset depends on lengths).
        // Simpler: just set the channel byte near the end.
        if (probeLen > 0) {
            // The DS parameter set IE is at probeFrame[probeLen - 3] = 3,
            // probeFrame[probeLen - 2] = 1,
            // probeFrame[probeLen - 1] = channel
            probeFrame[probeLen - 1] = ch;
        }

        // Send probe request.
        if (!txFrame(probeFrame, probeLen)) {
            Serial::writeString("[ath9k] probe request TX failed on channel ");
            Serial::writeHex8(ch);
            Serial::writeString("\n");
        }

        // Listen for responses (beacons / probe responses) for ~120ms per channel.
        uint32_t startMs = timerMillis();
        while ((timerMillis() - startMs) < 120 && apCount < maxAps) {
            uint16_t rxLen = rxFrame(rxFrameBuf, sizeof(rxFrameBuf));
            if (rxLen == 0) continue;
            if (rxLen < 24) continue;

            uint8_t ftype = rxFrameBuf[0] & 0xFC;
            if (ftype == (IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_BEACON) ||
                ftype == (IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_PROBE_RESP)) {

                // Parse beacon / probe response to extract SSID, BSSID, channel, security.
                const uint8_t* bssid = rxFrameBuf + 4;  // actually DA, but in mgmt: DA=4, SA=10, BSSID=16
                bssid = rxFrameBuf + 16;

                // Parse IEs starting at offset 36 for beacon (24 hdr + 12 fixed).
                uint16_t ieOff = 36;
                if (ftype == (IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_PROBE_RESP)) {
                    // Probe response has same fixed fields as beacon.
                    ieOff = 36;
                }

                char ssid[33];
                ssid[0] = '\0';
                uint8_t foundChannel = ch;
                WirelessSecurity sec = SEC_OPEN;
                bool rsnFound = false;
                bool wpaFound = false;
                bool privacy = false;

                if (rxLen > 36) {
                    // Check capability info for privacy bit.
                    uint16_t capInfo = readLE16(rxFrameBuf + 34);
                    if (capInfo & 0x0010) privacy = true;
                }

                while (ieOff + 2 <= rxLen) {
                    uint8_t ieId = rxFrameBuf[ieOff];
                    uint8_t ieLen = rxFrameBuf[ieOff + 1];
                    if (ieOff + 2 + ieLen > rxLen) break;
                    const uint8_t* ieData = rxFrameBuf + ieOff + 2;

                    if (ieId == 0 && ieLen <= 32) {
                        // SSID
                        for (uint8_t i = 0; i < ieLen; i++) ssid[i] = static_cast<char>(ieData[i]);
                        ssid[ieLen] = '\0';
                    } else if (ieId == 3 && ieLen == 1) {
                        foundChannel = ieData[0];
                    } else if (ieId == 48) {
                        // RSN IE
                        rsnFound = true;
                    } else if (ieId == 221 && ieLen >= 4 &&
                               ieData[0] == 0x00 && ieData[1] == 0x50 && ieData[2] == 0xF2 &&
                               ieData[3] == 0x01) {
                        // WPA IE (OUI 00:50:F2, type 1)
                        wpaFound = true;
                    }

                    ieOff += 2 + ieLen;
                }

                if (ssid[0] == '\0') continue; // skip hidden with no SSID in this frame

                // Determine security.
                if (rsnFound) {
                    sec = SEC_WPA2;
                } else if (wpaFound) {
                    sec = SEC_WPA;
                } else if (privacy) {
                    sec = SEC_WEP;
                } else {
                    sec = SEC_OPEN;
                }

                // Check if we already have this BSSID.
                bool dup = false;
                for (uint8_t d = 0; d < apCount; d++) {
                    bool same = true;
                    for (int m = 0; m < 6; m++) {
                        if (aps[d].bssid[m] != bssid[m]) { same = false; break; }
                    }
                    if (same) { dup = true; break; }
                }
                if (dup) continue;

                // Add to list.
                AccessPoint& a = aps[apCount++];
                int si = 0;
                while (ssid[si] && si < 32) { a.ssid[si] = ssid[si]; si++; }
                a.ssid[si] = '\0';
                for (int m = 0; m < 6; m++) a.bssid[m] = bssid[m];
                a.channel = foundChannel;
                // RSSI is in ds_status1 of the descriptor, but we don't have it here easily.
                // Use a placeholder based on frame length (larger = closer, crude heuristic).
                a.rssi = static_cast<int8_t>(-40 - (2000 / (rxLen + 1)));
                if (a.rssi < -90) a.rssi = -90;
                a.security = sec;
                a.connected = false;

                Serial::writeString("[ath9k] found AP: ");
                Serial::writeString(a.ssid);
                Serial::writeString(" ch=");
                Serial::writeHex8(a.channel);
                Serial::writeString("\n");
            }
        }
    }

    Serial::writeString("[ath9k] scan done, ");
    char num[8];
    int ni = 0;
    uint8_t tc = apCount;
    if (tc == 0) num[ni++] = '0';
    else {
        if (tc >= 10) num[ni++] = '0' + (tc / 10);
        num[ni++] = '0' + (tc % 10);
    }
    num[ni] = '\0';
    Serial::writeString(num);
    Serial::writeString(" AP(s)\n");

    return true;
}

// ---------------------------------------------------------------------------
// WPA2-PSK 4-way handshake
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
    // min(AA,SPA) || max(AA,SPA) || min(ANonce,SNonce) || max(ANonce,SNonce)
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

bool Ath9kDriver::doWpa2Handshake(const AccessPoint* ap, const char* passphrase, uint8_t ptk[48]) {
    Serial::writeString("[ath9k] WPA2 4-way handshake starting...\n");

    // Derive PMK.
    uint8_t pmk[32];
    computePmk(passphrase, ap->ssid, pmk);

    // Generate SNonce.
    uint8_t snonce[32];
    rng_bytes(snonce, 32);

    // Build and send EAPOL-Key frame 1/4 (we are supplicant).
    // Wait for frame 1/4 from AP (contains ANonce).
    uint8_t rxBuf[ATH9K_RX_BUF_SIZE];
    uint8_t anonce[32];
    bool gotAnonce = false;

    Serial::writeString("[ath9k] waiting for EAPOL-Key 1/4...\n");
    uint32_t startMs = timerMillis();
    while ((timerMillis() - startMs) < 3000 && !gotAnonce) {
        uint16_t rxLen = rxFrame(rxBuf, sizeof(rxBuf));
        if (rxLen == 0) continue;
        if (rxLen < 24) continue;

        // Check for EAPOL frame: type 0x88 0x8E (802.1X authentication)
        // In 802.11, EAPOL is carried as data frames with LLC/SNAP header.
        // LLC header: AA AA 03 00 00 00 88 8E
        uint16_t dataOff = 24; // 802.11 header
        uint8_t* fc = rxBuf;
        uint8_t toDS = (fc[1] >> 0) & 1;
        uint8_t fromDS = (fc[1] >> 1) & 1;
        if (toDS && fromDS) dataOff += 6; // 4-address
        else if (toDS || fromDS) dataOff += 6; // 3-address with extra

        // Check for QoS Control.
        if ((fc[0] & 0x8C) == 0x88) dataOff += 2;

        if (dataOff + 8 > rxLen) continue;
        if (rxBuf[dataOff] == 0xAA && rxBuf[dataOff + 1] == 0xAA && rxBuf[dataOff + 2] == 0x03 &&
            rxBuf[dataOff + 3] == 0x00 && rxBuf[dataOff + 4] == 0x00 && rxBuf[dataOff + 5] == 0x00 &&
            rxBuf[dataOff + 6] == 0x88 && rxBuf[dataOff + 7] == 0x8E) {
            // EAPOL frame.
            uint16_t eapolOff = dataOff + 8;
            if (eapolOff + 99 > rxLen) continue; // minimum EAPOL-Key size

            // Parse EAPOL-Key.
            uint8_t keyInfo[2];
            keyInfo[0] = rxBuf[eapolOff + 5];
            keyInfo[1] = rxBuf[eapolOff + 6];
            uint16_t keyInfoVal = readLE16(keyInfo);

            // Check if it's from AP (Key Ack bit set).
            if ((keyInfoVal & 0x0080) && !(keyInfoVal & 0x0100)) {
                // Frame 1/4 from AP.
                memcpy(anonce, rxBuf + eapolOff + 17, 32);
                gotAnonce = true;
                Serial::writeString("[ath9k] received EAPOL-Key 1/4\n");
            }
        }
    }

    if (!gotAnonce) {
        Serial::writeString("[ath9k] timeout waiting for EAPOL-Key 1/4\n");
        return false;
    }

    // Compute PTK.
    computePtk(pmk, ap->bssid, eepromMac, anonce, snonce, ptk);
    uint8_t kck[16];
    uint8_t kek[16];
    uint8_t tk[16];
    memcpy(kck, ptk + 0, 16);
    memcpy(kek, ptk + 16, 16);
    memcpy(tk, ptk + 32, 16);

    // Build EAPOL-Key 2/4 response.
    uint8_t eapol[256];
    memset(eapol, 0, sizeof(eapol));
    uint16_t eapolLen = 0;

    // 802.11 data header.
    eapol[eapolLen++] = IEEE80211_FTYPE_DATA; // ToDS
    eapol[eapolLen++] = 0x01; // ToDS
    writeLE16(eapol + eapolLen, 0); eapolLen += 2; // duration
    for (int i = 0; i < 6; i++) eapol[eapolLen++] = ap->bssid[i]; // BSSID (RA in ToDS)
    for (int i = 0; i < 6; i++) eapol[eapolLen++] = eepromMac[i]; // TA
    for (int i = 0; i < 6; i++) eapol[eapolLen++] = ap->bssid[i]; // DA
    // seq control
    eapol[eapolLen++] = 0x00; eapol[eapolLen++] = 0x00;

    // LLC/SNAP for EAPOL.
    eapol[eapolLen++] = 0xAA; eapol[eapolLen++] = 0xAA; eapol[eapolLen++] = 0x03;
    eapol[eapolLen++] = 0x00; eapol[eapolLen++] = 0x00; eapol[eapolLen++] = 0x00;
    eapol[eapolLen++] = 0x88; eapol[eapolLen++] = 0x8E;

    uint16_t eapolBodyOff = eapolLen;

    // EAPOL version 1, type Key (3).
    eapol[eapolLen++] = 1;
    eapol[eapolLen++] = 3;
    // Body length = 95 (EAPOL-Key body).
    eapol[eapolLen++] = 0x00; eapol[eapolLen++] = 95;

    // EAPOL-Key body.
    uint8_t keyDescType = 2; // RSN Key Descriptor Type 2 (WPA2).
    eapol[eapolLen++] = keyDescType;

    // Key Info: Key MIC=1, Secure=0, Key Ack=0, Key Type=1 (Pairwise), Install=0
    uint16_t keyInfo = 0x010A; // MIC(1) | KeyType(1) | Version(2)
    writeLE16(eapol + eapolLen, keyInfo); eapolLen += 2;

    // Key Length: 16 for CCMP.
    eapol[eapolLen++] = 16; eapol[eapolLen++] = 0;

    // Replay counter: 1.
    for (int i = 0; i < 8; i++) eapol[eapolLen++] = 0;
    eapol[eapolLen - 1] = 1;

    // Key Nonce: SNonce.
    for (int i = 0; i < 32; i++) eapol[eapolLen++] = snonce[i];

    // Key IV: zeros.
    for (int i = 0; i < 16; i++) eapol[eapolLen++] = 0;

    // Key RSC: zeros.
    for (int i = 0; i < 8; i++) eapol[eapolLen++] = 0;

    // Key ID: zeros.
    for (int i = 0; i < 8; i++) eapol[eapolLen++] = 0;

    // Key Data Length: 0.
    eapol[eapolLen++] = 0; eapol[eapolLen++] = 0;

    // MIC offset = 77 bytes into EAPOL-Key body (after descriptor type).
    // Compute MIC over EAPOL body (from descriptor type to end).
    uint8_t mic[16];
    hmac_sha1_mic(kck, eapol + eapolBodyOff + 1, eapolLen - (eapolBodyOff + 1), mic);

    // Write MIC at offset 77 in EAPOL-Key body.
    memcpy(eapol + eapolBodyOff + 1 + 77, mic, 16);

    // Send frame 2/4.
    if (!txFrame(eapol, eapolLen)) {
        Serial::writeString("[ath9k] failed to send EAPOL-Key 2/4\n");
        return false;
    }
    Serial::writeString("[ath9k] sent EAPOL-Key 2/4\n");

    // Wait for frame 3/4.
    Serial::writeString("[ath9k] waiting for EAPOL-Key 3/4...\n");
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
            if ((ki & 0x00C0) == 0x00C0) { // MIC + Secure both set -> 3/4
                got3of4 = true;
                Serial::writeString("[ath9k] received EAPOL-Key 3/4\n");
            }
        }
    }

    if (!got3of4) {
        Serial::writeString("[ath9k] timeout waiting for EAPOL-Key 3/4\n");
        return false;
    }

    // Send frame 4/4 (ack).
    memset(eapol + eapolBodyOff + 1 + 77, 0, 16); // clear MIC placeholder
    // Update key info: MIC=1, Secure=1, KeyAck=0, KeyType=1, Install=0
    keyInfo = 0x030A;
    writeLE16(eapol + eapolBodyOff + 3, keyInfo);
    // Increment replay counter.
    eapol[eapolBodyOff + 9] = 0;
    eapol[eapolBodyOff + 10] = 0;
    eapol[eapolBodyOff + 11] = 0;
    eapol[eapolBodyOff + 12] = 0;
    eapol[eapolBodyOff + 13] = 0;
    eapol[eapolBodyOff + 14] = 0;
    eapol[eapolBodyOff + 15] = 0;
    eapol[eapolBodyOff + 16] = 2; // replay counter = 2

    hmac_sha1_mic(kck, eapol + eapolBodyOff + 1, eapolLen - (eapolBodyOff + 1), mic);
    memcpy(eapol + eapolBodyOff + 1 + 77, mic, 16);

    if (!txFrame(eapol, eapolLen)) {
        Serial::writeString("[ath9k] failed to send EAPOL-Key 4/4\n");
        return false;
    }
    Serial::writeString("[ath9k] sent EAPOL-Key 4/4, handshake complete\n");

    return true;
}

// ---------------------------------------------------------------------------
// Connect implementation
// ---------------------------------------------------------------------------
bool Ath9kDriver::connect(const AccessPoint* ap, const char* passphrase,
                          uint8_t* outPtk, bool& isWpa2) {
    if (!ready || !ap) return false;

    isWpa2 = false;
    associated = false;

    // Tune to AP channel.
    setChannel(ap->channel);
    refillRxRing();

    // Set BSSID filter.
    uint32_t bss0 = (static_cast<uint32_t>(ap->bssid[0])) |
                    (static_cast<uint32_t>(ap->bssid[1]) << 8) |
                    (static_cast<uint32_t>(ap->bssid[2]) << 16) |
                    (static_cast<uint32_t>(ap->bssid[3]) << 24);
    uint32_t bss1 = (static_cast<uint32_t>(ap->bssid[4])) |
                    (static_cast<uint32_t>(ap->bssid[5]) << 8);
    writeReg(AR_BSS_ID0, bss0);
    writeReg(AR_BSS_ID1, bss1 | AR_STA_ID1_STA_AP);

    // Update RX filter to accept directed frames to our BSSID.
    writeReg(0x5448, 0x00000000); // open for now

    // Send authentication.
    uint8_t authFrame[64];
    uint16_t authLen = 0;
    buildAuthFrame(authFrame, authLen, ap->bssid);

    Serial::writeString("[ath9k] sending auth request...\n");
    if (!txFrame(authFrame, authLen)) {
        Serial::writeString("[ath9k] auth TX failed\n");
        return false;
    }

    // Wait for auth response.
    uint8_t rxBuf[ATH9K_RX_BUF_SIZE];
    bool authOk = false;
    uint32_t startMs = timerMillis();
    while ((timerMillis() - startMs) < 2000 && !authOk) {
        uint16_t rxLen = rxFrame(rxBuf, sizeof(rxBuf));
        if (rxLen == 0) continue;
        if (rxLen < 30) continue;
        uint8_t ftype = rxBuf[0] & 0xFC;
        if (ftype == (IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_AUTH)) {
            // Check BSSID matches.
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
                Serial::writeString("[ath9k] auth accepted\n");
            } else {
                Serial::writeString("[ath9k] auth rejected, status=");
                Serial::writeHex16(status);
                Serial::writeString("\n");
                return false;
            }
        }
    }

    if (!authOk) {
        Serial::writeString("[ath9k] auth timeout\n");
        return false;
    }

    // Send association request.
    uint8_t assocFrame[256];
    uint16_t assocLen = 0;
    buildAssocRequest(assocFrame, assocLen, ap);

    Serial::writeString("[ath9k] sending assoc request...\n");
    if (!txFrame(assocFrame, assocLen)) {
        Serial::writeString("[ath9k] assoc TX failed\n");
        return false;
    }

    // Wait for assoc response.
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

            uint16_t capInfo = readLE16(rxBuf + 24);
            uint16_t status  = readLE16(rxBuf + 26);
            uint16_t aid     = readLE16(rxBuf + 28);
            (void)capInfo; (void)aid;

            if (status == 0) {
                assocOk = true;
                Serial::writeString("[ath9k] assoc accepted, AID=");
                Serial::writeHex16(aid);
                Serial::writeString("\n");
            } else {
                Serial::writeString("[ath9k] assoc rejected, status=");
                Serial::writeHex16(status);
                Serial::writeString("\n");
                return false;
            }
        }
    }

    if (!assocOk) {
        Serial::writeString("[ath9k] assoc timeout\n");
        return false;
    }

    // If WPA2, perform 4-way handshake.
    if (ap->security == SEC_WPA2) {
        if (!passphrase || passphrase[0] == '\0') {
            Serial::writeString("[ath9k] WPA2 requires passphrase\n");
            return false;
        }
        if (!doWpa2Handshake(ap, passphrase, outPtk)) {
            Serial::writeString("[ath9k] WPA2 handshake failed\n");
            return false;
        }
        isWpa2 = true;

        // Install pairwise key into hardware key cache (slot 0).
        // For AR9285, key cache starts at 0x8800.
        // Each key entry is 8 dwords (32 bytes).
        // Key type 1 = AES-CCM.
        uint32_t keyBase = 0x8800;
        uint8_t tk[16];
        memcpy(tk, outPtk + 32, 16);
        for (int i = 0; i < 4; i++) {
            uint32_t kw = (static_cast<uint32_t>(tk[i * 4 + 0])) |
                          (static_cast<uint32_t>(tk[i * 4 + 1]) << 8) |
                          (static_cast<uint32_t>(tk[i * 4 + 2]) << 16) |
                          (static_cast<uint32_t>(tk[i * 4 + 3]) << 24);
            writeReg(keyBase + i * 4, kw);
        }
        // Key type and MAC.
        writeReg(keyBase + 16, 0x00000001); // AES-CCM
        uint32_t macL = (static_cast<uint32_t>(eepromMac[0])) |
                        (static_cast<uint32_t>(eepromMac[1]) << 8) |
                        (static_cast<uint32_t>(eepromMac[2]) << 16) |
                        (static_cast<uint32_t>(eepromMac[3]) << 24);
        uint32_t macH = (static_cast<uint32_t>(eepromMac[4])) |
                        (static_cast<uint32_t>(eepromMac[5]) << 8);
        writeReg(keyBase + 20, macL);
        writeReg(keyBase + 24, macH);
        writeReg(keyBase + 28, 0x00000000); // valid

        Serial::writeString("[ath9k] TK installed in key cache\n");
    } else if (ap->security == SEC_WEP) {
        // WEP key installation (simplified: assume passphrase is the key).
        if (!passphrase || passphrase[0] == '\0') {
            Serial::writeString("[ath9k] WEP requires key\n");
            return false;
        }
        // Derive 40-bit or 104-bit WEP key from passphrase (very crude).
        uint8_t wepKey[16];
        memset(wepKey, 0, 16);
        uint8_t pwi = 0;
        while (passphrase[pwi] && pwi < 16) {
            wepKey[pwi] = static_cast<uint8_t>(passphrase[pwi]);
            pwi++;
        }
        uint32_t keyBase = 0x8800;
        for (int i = 0; i < 4; i++) {
            uint32_t kw = (static_cast<uint32_t>(wepKey[i * 4 + 0])) |
                          (static_cast<uint32_t>(wepKey[i * 4 + 1]) << 8) |
                          (static_cast<uint32_t>(wepKey[i * 4 + 2]) << 16) |
                          (static_cast<uint32_t>(wepKey[i * 4 + 3]) << 24);
            writeReg(keyBase + i * 4, kw);
        }
        writeReg(keyBase + 16, 0x00000000); // WEP-40
        uint32_t macL = (static_cast<uint32_t>(eepromMac[0])) |
                        (static_cast<uint32_t>(eepromMac[1]) << 8) |
                        (static_cast<uint32_t>(eepromMac[2]) << 16) |
                        (static_cast<uint32_t>(eepromMac[3]) << 24);
        uint32_t macH = (static_cast<uint32_t>(eepromMac[4])) |
                        (static_cast<uint32_t>(eepromMac[5]) << 8);
        writeReg(keyBase + 20, macL);
        writeReg(keyBase + 24, macH);
        writeReg(keyBase + 28, 0x00000000);
        Serial::writeString("[ath9k] WEP key installed\n");
    }

    associated = true;
    Serial::writeString("[ath9k] connected to ");
    Serial::writeString(ap->ssid);
    Serial::writeString("\n");
    return true;
}

void Ath9kDriver::disconnect() {
    if (!ready) return;
    associated = false;

    // Send deauth frame.
    uint8_t deauth[26];
    deauth[0] = IEEE80211_FTYPE_MGMT | IEEE80211_STYPE_DEAUTH;
    deauth[1] = 0;
    deauth[2] = 0; deauth[3] = 0;
    // We don't know BSSID here; just clear state.
    // Broadcast deauth.
    for (int i = 0; i < 6; i++) deauth[4 + i] = 0xFF;
    for (int i = 0; i < 6; i++) deauth[10 + i] = eepromMac[i];
    for (int i = 0; i < 6; i++) deauth[16 + i] = 0xFF;
    deauth[22] = 0; deauth[23] = 0;
    // Reason code 3 (leaving).
    deauth[24] = 3; deauth[25] = 0;
    txFrame(deauth, 26);

    // Clear BSSID.
    writeReg(AR_BSS_ID0, 0xFFFFFFFFu);
    writeReg(AR_BSS_ID1, 0x0000FFFFu | AR_STA_ID1_STA_AP);

    Serial::writeString("[ath9k] disconnected\n");
}
