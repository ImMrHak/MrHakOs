#include <wireless_iwlwifi.hpp>
#include <pci.hpp>
#include <serial.hpp>
#include <string.hpp>
#include <io.hpp>
#include <interrupts.hpp>
#include <crypto.hpp>
#include <filesystem.hpp>
#include <firmware.hpp>

// ============================================================================
// Intel iwlwifi driver (7000 / 8000 / AX series)
// ============================================================================
// Supports: 7260, 7265, 8260, 8265, AX200, AX210, AX211, AX411, BE200
// These chips offload the 802.11 MAC to firmware.  The driver loads firmware
// via PCIe DMA and then issues host commands.  Without firmware the chip
// cannot TX/RX frames.
// ============================================================================

// ---------------------------------------------------------------------------
// CSR register offsets
// ---------------------------------------------------------------------------
static const uint32_t CSR_HW_IF_CONFIG_REG    = 0x000;
static const uint32_t CSR_INT                 = 0x004;
static const uint32_t CSR_INT_MASK            = 0x008;
static const uint32_t CSR_FH_INT_STATUS       = 0x00c;
static const uint32_t CSR_GPIO_IN             = 0x010;
static const uint32_t CSR_RESET               = 0x020;
static const uint32_t CSR_GP_CNTRL            = 0x024;
static const uint32_t CSR_HW_REV              = 0x028;
static const uint32_t CSR_EEPROM_REG          = 0x02c;
static const uint32_t CSR_EEPROM_GP           = 0x030;
static const uint32_t CSR_OTP_GP_REG          = 0x034;
static const uint32_t CSR_GIO_REG             = 0x038;
static const uint32_t CSR_INT_COALESCING      = 0x040;
static const uint32_t CSR_GIO_CHICKEN_BITS    = 0x100;
static const uint32_t CSR_GIO_CHICKEN_BITS_EXT= 0x104;
static const uint32_t CSR_ANA_PLL_CFG         = 0x180;
static const uint32_t CSR_HW_REV_WA_REG       = 0x188;
static const uint32_t CSR_DBG_RFID            = 0x194;

// CSR bits
static const uint32_t CSR_HW_IF_CONFIG_REG_BIT_MAC_SI      = 0x00000001;
static const uint32_t CSR_HW_IF_CONFIG_REG_BIT_MAC_CLK_GATING = 0x00000002;
static const uint32_t CSR_HW_IF_CONFIG_REG_MSK_MAC_DASH    = 0x000000C0;
static const uint32_t CSR_HW_IF_CONFIG_REG_MSK_MAC_STEP    = 0x00003000;

static const uint32_t CSR_GP_CNTRL_MAC_CLOCK_READY         = 0x00000001;
static const uint32_t CSR_GP_CNTRL_MAC_ACCESS_EN           = 0x00001000;
static const uint32_t CSR_GP_CNTRL_REG_FLAG_GOING_TO_SLEEP = 0x00000010;
static const uint32_t CSR_GP_CNTRL_REG_FLAG_MAC_ACCESS_REQ = 0x00000100;

static const uint32_t CSR_RESET_REG_FLAG_SW_RESET          = 0x00000080;
static const uint32_t CSR_RESET_REG_FLAG_MASTER_DISABLED   = 0x00000100;
static const uint32_t CSR_RESET_REG_FLAG_STOP_MASTER       = 0x00000001;
static const uint32_t CSR_RESET_REG_FLAG_MSTR_REQUIRES     = 0x00001000;

static const uint32_t CSR_EEPROM_REG_READ_VALID_MSK        = 0x00000001;
static const uint32_t CSR_EEPROM_REG_BIT_CMD               = 0x00000002;
static const uint32_t CSR_EEPROM_REG_MSK_ADDR              = 0x0000FFFC;
static const uint32_t CSR_EEPROM_REG_MSK_DATA              = 0xFFFF0000;
static const uint32_t CSR_EEPROM_REG_READ_VALID_TIMEOUT    = 10000;

static const uint32_t CSR_OTP_GP_REG_ECC_CORR_STATUS_MSK   = 0x00100000;
static const uint32_t CSR_OTP_GP_REG_ECC_UNCORR_STATUS_MSK = 0x00200000;
static const uint32_t CSR_OTP_GP_REG_DEV_SEL_BIT           = 0x00400000;
static const uint32_t CSR_OTP_GP_REG_WORK_CYCLE_NUM        = 0x00800000;

static const uint32_t CSR_UCODE_DRV_GP1                    = 0x0A0;
static const uint32_t CSR_UCODE_DRV_GP2                    = 0x0AC;

static const uint32_t CSR_INT_BIT_ALIVE                    = 0x00004000;
static const uint32_t CSR_INT_BIT_SW_ERR                   = 0x00008000;
static const uint32_t CSR_INT_BIT_HW_ERR                   = 0x00000002;
static const uint32_t CSR_INT_BIT_FH_TX                    = 0x00000080;
static const uint32_t CSR_INT_BIT_RX_PERIODIC              = 0x00000100;
static const uint32_t CSR_INT_BIT_RF_KILL                  = 0x00000008;
static const uint32_t CSR_INT_BIT_CT_KILL                  = 0x00000200;
static const uint32_t CSR_INT_BIT_SW_RX                    = 0x00000400;
static const uint32_t CSR_INT_BIT_WAKEUP                   = 0x00000800;
static const uint32_t CSR_INT_BIT_BEMIS                    = 0x00001000;

// ---------------------------------------------------------------------------
// PRPH (Peripheral) register offsets (in BAR0)
// ---------------------------------------------------------------------------
static const uint32_t HBUS_TARG_PRPH_WADDR                 = 0xA04C8;
static const uint32_t HBUS_TARG_PRPH_RADDR                 = 0xA04CC;
static const uint32_t HBUS_TARG_PRPH_WDAT                  = 0xA04D0;
static const uint32_t HBUS_TARG_PRPH_RDAT                  = 0xA04D4;

// HBUS direct NIC-memory window (auto-incrementing).  Used to stream firmware
// sections into the device SRAM while MAC access is held.
static const uint32_t HBUS_TARG_MEM_WADDR_REG            = 0x0410;
static const uint32_t HBUS_TARG_MEM_WDAT_REG             = 0x0418;
static const uint32_t HBUS_TARG_MEM_RADDR_REG            = 0x040C;
static const uint32_t HBUS_TARG_MEM_RDAT_REG             = 0x041C;

// Runtime SRAM base addresses for legacy INST/DATA sections (7000 series).
static const uint32_t IWL_RTC_INST_LOWER_BOUND            = 0x000000;
static const uint32_t IWL_RTC_DATA_LOWER_BOUND            = 0x800000;

// ---------------------------------------------------------------------------
// iwlwifi TLV ucode container format (drivers/net/wireless/intel/iwlwifi).
// File: __le32 zero, __le32 magic("IWL\n"), u8 human[64], __le32 ver,
//       __le32 build, __le64 ignore, then a stream of {type,len,data} TLVs.
// ---------------------------------------------------------------------------
static const uint32_t IWL_TLV_HEADER_SIZE = 4 + 4 + 64 + 4 + 4 + 8; // 88
static const uint32_t IWL_UCODE_TLV_INST       = 1;
static const uint32_t IWL_UCODE_TLV_DATA       = 2;
static const uint32_t IWL_UCODE_TLV_INIT       = 3;
static const uint32_t IWL_UCODE_TLV_INIT_DATA  = 4;
static const uint32_t IWL_UCODE_TLV_SEC_RT     = 19; // [dest_addr(4)] + data
static const uint32_t IWL_UCODE_TLV_SEC_INIT   = 20;

// CSR_GP_CNTRL request flag already defined above as MAC_ACCESS_REQ.

// ---------------------------------------------------------------------------
// FH (Firmware Handler) register offsets
// ---------------------------------------------------------------------------
static const uint32_t FH_MEM_LOWER_BOUND                   = 0x0800;
static const uint32_t FH_MEM_UPPER_BOUND                   = 0x1000;

static const uint32_t FH_CBBC_QUEUE_BASE_ADDR              = 0x0800;
static const uint32_t FH_CBBC_QUEUE_CONFIG                 = 0x0808;
static const uint32_t FH_CBBC_QUEUE_WPTR                   = 0x080c;
static const uint32_t FH_CBBC_QUEUE_RPTR                   = 0x0810;

static const uint32_t FH_RSCSR_CHNL0_STTS_WPTR_REG         = 0x0900;
static const uint32_t FH_RSCSR_CHNL0_RBDCB_BASE_REG        = 0x0904;
static const uint32_t FH_RSCSR_CHNL0_WPTR                  = 0x0908;

static const uint32_t FH_RCSR_CHNL0_CONFIG_REG             = 0x0c00;
static const uint32_t FH_RCSR_CHNL0_RBDCB_WPTR_REG         = 0x0c04;
static const uint32_t FH_RCSR_CHNL0_LL_IS_ERR_REG          = 0x0c08;

static const uint32_t FH_TCSR_CHNL_NUM                     = 8;
static const uint32_t FH_TCSR_CHNL_TX_CONFIG_REG           = 0x0d00;
static const uint32_t FH_TCSR_CHNL_TX_CREDIT_REG           = 0x0d04;
static const uint32_t FH_TCSR_CHNL_TX_BUF_STS_REG          = 0x0d08;

// ---------------------------------------------------------------------------
// Queue descriptor format (simplified for 7000 series)
// ---------------------------------------------------------------------------
struct IwlTxDesc {
    uint8_t  frame[2048];
    uint16_t len;
    uint16_t flags;
    uint32_t status;
} __attribute__((aligned(16)));

struct IwlRxDesc {
    uint8_t  frame[2048];
    uint16_t len;
    uint16_t flags;
    uint32_t status;
} __attribute__((aligned(16)));

static const uint16_t IWL_TX_QUEUE_SIZE = 8;
static const uint16_t IWL_RX_QUEUE_SIZE = 16;

static IwlTxDesc iwlTxQueue[IWL_TX_QUEUE_SIZE] __attribute__((aligned(256)));
static IwlRxDesc iwlRxQueue[IWL_RX_QUEUE_SIZE] __attribute__((aligned(256)));

// ---------------------------------------------------------------------------
// 802.11 frame type constants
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
// Helper functions
// ---------------------------------------------------------------------------
static uint32_t getChannelFreq(uint8_t ch) {
    if (ch >= 1 && ch <= 14) {
        if (ch == 14) return 2484;
        return 2412 + (ch - 1) * 5;
    }
    return 2412;
}

static bool isIntelWirelessDevice(uint16_t vendorId, uint16_t deviceId) {
    if (vendorId != 0x8086) return false;
    switch (deviceId) {
        case 0x4227: case 0x4228: case 0x4232: case 0x4235:
        case 0x4236: case 0x4237: case 0x4238: case 0x4239:
        case 0x08b1: case 0x08b2: case 0x24f3: case 0x24fd:
        case 0x2723: case 0x2725: case 0x7af0: case 0x7e40:
        case 0xa840:
            return true;
    }
    return false;
}

static const char* intelChipName(uint16_t deviceId) {
    switch (deviceId) {
        case 0x4227: case 0x4228: return "Intel PRO/Wireless 3945ABG";
        case 0x4232: return "Intel Wi-Fi Link 5100";
        case 0x4235: case 0x4236: return "Intel Centrino Ultimate-N 6300";
        case 0x4237: case 0x4238: case 0x4239: return "Intel Centrino Advanced-N 6200";
        case 0x08b1: case 0x08b2: return "Intel Wireless 7260";
        case 0x24f3: return "Intel Wireless 3160/3165";
        case 0x24fd: return "Intel Wireless 8260/8265";
        case 0x2723: return "Intel Wi-Fi 6 AX200";
        case 0x2725: return "Intel Wi-Fi 6 AX210";
        case 0x7af0: return "Intel Wi-Fi 6E AX411";
        case 0x7e40: return "Intel Wi-Fi 6E AX211";
        case 0xa840: return "Intel Wi-Fi 7 BE200";
    }
    return "Intel Wireless";
}

static const char* intelFirmwareName(uint16_t deviceId) {
    switch (deviceId) {
        case 0x4227: case 0x4228: return "iwlwifi-3945-2.ucode";
        case 0x4232: return "iwlwifi-5000-5.ucode";
        case 0x4235: case 0x4236: return "iwlwifi-6000-4.ucode";
        case 0x4237: case 0x4238: case 0x4239: return "iwlwifi-1000-5.ucode";
        case 0x08b1: case 0x08b2: return "iwlwifi-7260-17.ucode";
        case 0x24f3: return "iwlwifi-7265-17.ucode";
        case 0x24fd: return "iwlwifi-8000C-36.ucode";
        case 0x2723: case 0x7e40: return "iwlwifi-QuZ-a0-hr-b0-77.ucode";
        case 0x2725: case 0x7af0: case 0xa840: return "iwlwifi-cc-a0-77.ucode";
    }
    return "iwlwifi-7260-17.ucode";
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
// IwlwifiDriver implementation
// ---------------------------------------------------------------------------
IwlwifiDriver::IwlwifiDriver()
    : pciDev(nullptr), ready(false), mmioMapped(false), mmioBase(0),
      hwRev(0), associated(false), firmwareLoaded(false), firmwareName(nullptr),
      txWritePtr(0), rxReadPtr(0), ucodeRunning(false) {
    for (int i = 0; i < 6; i++) eepromMac[i] = 0;
    name[0] = '\0';
}

uint32_t IwlwifiDriver::readReg(uint32_t offset) const {
    if (!mmioMapped) return 0;
    return *reinterpret_cast<volatile uint32_t*>(mmioBase + offset);
}

void IwlwifiDriver::writeReg(uint32_t offset, uint32_t value) const {
    if (!mmioMapped) return;
    *reinterpret_cast<volatile uint32_t*>(mmioBase + offset) = value;
}

void IwlwifiDriver::setReg(uint32_t offset, uint32_t mask, uint32_t value) const {
    uint32_t reg = readReg(offset);
    reg &= ~mask;
    reg |= (value & mask);
    writeReg(offset, reg);
}

bool IwlwifiDriver::init(const WirelessDevice* dev) {
    if (!dev || !dev->present) return false;
    if (!isIntelWirelessDevice(dev->vendorId, dev->deviceId)) return false;

    pciDev = dev;
    ready = false;
    associated = false;
    txWritePtr = 0;
    rxReadPtr = 0;

    Serial::writeString("[iwlwifi] probing Intel device ");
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
        Serial::writeString("[iwlwifi] ERROR: BAR0 is I/O space, expected MMIO\n");
        return false;
    }
    if ((bar0 & 0x6) == 0x4) {
        uint32_t bar1 = Pci::readConfig32(dev->bus, dev->device, dev->function, 0x14);
        mmioBase = (static_cast<uintptr_t>(bar1) << 32) | (bar0 & 0xFFFFFFF0u);
    } else {
        mmioBase = static_cast<uintptr_t>(bar0 & 0xFFFFFFF0u);
    }
    mmioMapped = true;

    Serial::writeString("[iwlwifi] MMIO base = 0x");
    Serial::writeHex32(static_cast<uint32_t>(mmioBase));
    Serial::writeString("\n");

    // Reset the device.
    if (!resetChip()) {
        Serial::writeString("[iwlwifi] chip reset failed\n");
        return false;
    }

    // Read hardware revision.
    hwRev = readReg(CSR_HW_REV);
    Serial::writeString("[iwlwifi] HW rev = 0x");
    Serial::writeHex32(hwRev);
    Serial::writeString("\n");

    // Build chip name.
    const char* chipStr = intelChipName(dev->deviceId);
    int ni = 0;
    while (chipStr[ni] && ni < 31) { name[ni] = chipStr[ni]; ni++; }
    name[ni] = '\0';

    // Read MAC address from EEPROM/OTP.
    if (!readEepromMac()) {
        Serial::writeString("[iwlwifi] EEPROM read failed, using default MAC\n");
        rng_bytes(eepromMac, 6);
        eepromMac[0] &= ~0x01;
        eepromMac[0] |= 0x02;
    }

    // Initialize TX/RX queues.
    if (!initQueues()) {
        Serial::writeString("[iwlwifi] queue init failed\n");
        return false;
    }

    // Disable interrupts for now.
    writeReg(CSR_INT_MASK, 0);
    writeReg(CSR_INT, 0xFFFFFFFFu);

    loadFirmware();

    ready = true;
    if (firmwareLoaded) {
        Serial::writeString("[iwlwifi] driver ready with firmware blob available\n");
    } else {
        Serial::writeString("[iwlwifi] driver ready (firmware missing for 802.11 ops)\n");
    }
    return true;
}

bool IwlwifiDriver::isReady() const {
    return ready;
}

const char* IwlwifiDriver::chipName() const {
    return name;
}

bool IwlwifiDriver::resetChip() {
    Serial::writeString("[iwlwifi] resetting chip...\n");

    // Assert SW reset.
    writeReg(CSR_RESET, CSR_RESET_REG_FLAG_SW_RESET);
    pitSleepMs(10);

    // Clear SW reset.
    writeReg(CSR_RESET, 0);
    pitSleepMs(10);

    // Wait for MAC clock to be ready.
    for (int i = 0; i < 1000; i++) {
        uint32_t gp = readReg(CSR_GP_CNTRL);
        if (gp & CSR_GP_CNTRL_MAC_CLOCK_READY) break;
        pitSleepMs(1);
    }

    uint32_t gpFinal = readReg(CSR_GP_CNTRL);
    if (!(gpFinal & CSR_GP_CNTRL_MAC_CLOCK_READY)) {
        Serial::writeString("[iwlwifi] MAC clock did not come ready\n");
        return false;
    }

    // Enable MAC access.
    writeReg(CSR_GP_CNTRL, gpFinal | CSR_GP_CNTRL_MAC_ACCESS_EN);

    Serial::writeString("[iwlwifi] chip reset OK\n");
    return true;
}

bool IwlwifiDriver::readEepromMac() {
    Serial::writeString("[iwlwifi] reading EEPROM...\n");

    // For Intel chips, the MAC is at EEPROM offset 0x14 (words).
    // Each EEPROM read requires writing the address to CSR_EEPROM_REG
    // and polling for the read-valid bit.

    auto eepromRead = [&](uint16_t addr) -> uint16_t {
        uint32_t reg = (addr << 2) & CSR_EEPROM_REG_MSK_ADDR;
        writeReg(CSR_EEPROM_REG, reg | CSR_EEPROM_REG_BIT_CMD);

        for (int poll = 0; poll < CSR_EEPROM_REG_READ_VALID_TIMEOUT; poll++) {
            uint32_t val = readReg(CSR_EEPROM_REG);
            if (val & CSR_EEPROM_REG_READ_VALID_MSK) {
                return static_cast<uint16_t>((val & CSR_EEPROM_REG_MSK_DATA) >> 16);
            }
            pitSleepMs(1);
        }
        return 0xFFFF;
    };

    // Read MAC address words from EEPROM.
    // Word 0x14: MAC[0] | MAC[1]
    // Word 0x15: MAC[2] | MAC[3]
    // Word 0x16: MAC[4] | MAC[5]
    uint16_t w0 = eepromRead(0x14);
    uint16_t w1 = eepromRead(0x15);
    uint16_t w2 = eepromRead(0x16);

    if (w0 == 0xFFFF && w1 == 0xFFFF && w2 == 0xFFFF) {
        Serial::writeString("[iwlwifi] EEPROM read returned invalid data\n");
        return false;
    }

    eepromMac[0] = static_cast<uint8_t>(w0 & 0xFF);
    eepromMac[1] = static_cast<uint8_t>(w0 >> 8);
    eepromMac[2] = static_cast<uint8_t>(w1 & 0xFF);
    eepromMac[3] = static_cast<uint8_t>(w1 >> 8);
    eepromMac[4] = static_cast<uint8_t>(w2 & 0xFF);
    eepromMac[5] = static_cast<uint8_t>(w2 >> 8);

    Serial::writeString("[iwlwifi] EEPROM MAC read OK\n");
    return true;
}

bool IwlwifiDriver::initQueues() {
    Serial::writeString("[iwlwifi] init queues...\n");

    memset(iwlTxQueue, 0, sizeof(iwlTxQueue));
    memset(iwlRxQueue, 0, sizeof(iwlRxQueue));

    // Setup RX queue (FH_RSCSR).
    writeReg(FH_RSCSR_CHNL0_RBDCB_BASE_REG,
             static_cast<uint32_t>(reinterpret_cast<uintptr_t>(iwlRxQueue)));
    writeReg(FH_RSCSR_CHNL0_WPTR, IWL_RX_QUEUE_SIZE - 1);

    // Setup RX config.
    writeReg(FH_RCSR_CHNL0_CONFIG_REG, 0x00000001); // enable

    // Setup TX queue (FH_CBBC).
    writeReg(FH_CBBC_QUEUE_BASE_ADDR,
             static_cast<uint32_t>(reinterpret_cast<uintptr_t>(iwlTxQueue)));
    writeReg(FH_CBBC_QUEUE_WPTR, 0);
    writeReg(FH_CBBC_QUEUE_RPTR, 0);

    // Setup TX config for queue 0.
    writeReg(FH_TCSR_CHNL_TX_CONFIG_REG, 0x00000001);

    txWritePtr = 0;
    rxReadPtr = 0;

    Serial::writeString("[iwlwifi] queues init OK\n");
    return true;
}

bool IwlwifiDriver::loadFirmware() {
    firmwareLoaded = false;
    firmwareName = intelFirmwareName(pciDev ? pciDev->deviceId : 0);

    uint32_t size = FirmwareLoader::getSize(firmwareName);
    if (size == 0) {
        Serial::writeString("[iwlwifi] missing firmware: ");
        Serial::writeString(firmwareName);
        Serial::writeString("\n");
        return false;
    }

    uint8_t hdr[8];
    uint32_t got = FirmwareLoader::read(firmwareName, 0, hdr, sizeof(hdr));
    // TLV container magic: __le32 zero, then __le32 magic = 'I','W','L','\n'.
    if (got != sizeof(hdr) || hdr[4] != 'I' || hdr[5] != 'W' || hdr[6] != 'L') {
        Serial::writeString("[iwlwifi] invalid firmware header: ");
        Serial::writeString(firmwareName);
        Serial::writeString("\n");
        return false;
    }

    firmwareLoaded = true;
    Serial::writeString("[iwlwifi] firmware container valid: ");
    Serial::writeString(firmwareName);
    Serial::writeString("\n");

    // Attempt the real opmode: parse the TLV sections, stream them into NIC
    // SRAM, start the CPU and wait for the ALIVE notification.  On QEMU (which
    // does not emulate this device) the device never answers, so this fails
    // safely and the driver does not pretend to be associated.
    ucodeRunning = parseUcodeAndLoad();
    if (ucodeRunning) {
        Serial::writeString("[iwlwifi] ucode ALIVE: firmware CPU is running\n");
    } else {
        Serial::writeString("[iwlwifi] ucode did not reach ALIVE (no response from device)\n");
    }
    return true;
}

// ---------------------------------------------------------------------------
// Firmware command opmode
// ---------------------------------------------------------------------------
bool IwlwifiDriver::grabNicAccess() {
    // Request that the MAC stay awake so the HBUS memory window is valid.
    setReg(CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_MAC_ACCESS_REQ,
           CSR_GP_CNTRL_REG_FLAG_MAC_ACCESS_REQ);
    for (int i = 0; i < 1000; i++) {
        uint32_t gp = readReg(CSR_GP_CNTRL);
        if ((gp & (CSR_GP_CNTRL_MAC_CLOCK_READY | CSR_GP_CNTRL_MAC_ACCESS_EN)) ==
            (CSR_GP_CNTRL_MAC_CLOCK_READY | CSR_GP_CNTRL_MAC_ACCESS_EN)) {
            return true;
        }
        if (gp & CSR_GP_CNTRL_REG_FLAG_GOING_TO_SLEEP) break;
        pitSleepMs(1);
    }
    return false;
}

void IwlwifiDriver::releaseNicAccess() {
    setReg(CSR_GP_CNTRL, CSR_GP_CNTRL_REG_FLAG_MAC_ACCESS_REQ, 0);
}

void IwlwifiDriver::writeNicMem(uint32_t addr, const uint8_t* data, uint32_t len) {
    // Round length up to a dword; the HBUS data port auto-increments WADDR.
    writeReg(HBUS_TARG_MEM_WADDR_REG, addr);
    uint32_t words = (len + 3) / 4;
    for (uint32_t w = 0; w < words; w++) {
        uint32_t v = 0;
        for (uint32_t b = 0; b < 4; b++) {
            uint32_t idx = w * 4 + b;
            if (idx < len) v |= static_cast<uint32_t>(data[idx]) << (b * 8);
        }
        writeReg(HBUS_TARG_MEM_WDAT_REG, v);
    }
}

bool IwlwifiDriver::waitForAlive(uint32_t timeoutMs) {
    uint32_t start = timerMillis();
    while ((timerMillis() - start) < timeoutMs) {
        uint32_t ints = readReg(CSR_INT);
        if (ints & CSR_INT_BIT_ALIVE) {
            writeReg(CSR_INT, CSR_INT_BIT_ALIVE); // ack
            return true;
        }
        if (ints & (CSR_INT_BIT_SW_ERR | CSR_INT_BIT_HW_ERR)) {
            Serial::writeString("[iwlwifi] firmware load error interrupt\n");
            return false;
        }
        pitSleepMs(2);
    }
    return false;
}

bool IwlwifiDriver::parseUcodeAndLoad() {
    if (!firmwareName) return false;
    uint32_t fwSize = FirmwareLoader::getSize(firmwareName);
    if (fwSize <= IWL_TLV_HEADER_SIZE) return false;

    if (!grabNicAccess()) {
        Serial::writeString("[iwlwifi] could not acquire NIC memory access\n");
        return false;
    }

    // Walk the TLV stream, streaming each runtime section from disk straight
    // into NIC SRAM.  We deliberately load only the regular runtime image
    // (INST/DATA or SEC_RT); INIT-only images are used by the calibration phase.
    uint32_t off = IWL_TLV_HEADER_SIZE;
    uint8_t tlv[8];
    uint8_t chunk[512];
    uint32_t sectionsLoaded = 0;

    while (off + 8 <= fwSize) {
        if (FirmwareLoader::read(firmwareName, off, tlv, 8) != 8) break;
        uint32_t type = static_cast<uint32_t>(tlv[0]) | (static_cast<uint32_t>(tlv[1]) << 8) |
                        (static_cast<uint32_t>(tlv[2]) << 16) | (static_cast<uint32_t>(tlv[3]) << 24);
        uint32_t len  = static_cast<uint32_t>(tlv[4]) | (static_cast<uint32_t>(tlv[5]) << 8) |
                        (static_cast<uint32_t>(tlv[6]) << 16) | (static_cast<uint32_t>(tlv[7]) << 24);
        uint32_t dataOff = off + 8;
        if (dataOff + len > fwSize) break;

        uint32_t dest = 0;
        uint32_t payloadOff = dataOff;
        uint32_t payloadLen = len;
        bool load = false;

        if (type == IWL_UCODE_TLV_INST) { dest = IWL_RTC_INST_LOWER_BOUND; load = true; }
        else if (type == IWL_UCODE_TLV_DATA) { dest = IWL_RTC_DATA_LOWER_BOUND; load = true; }
        else if (type == IWL_UCODE_TLV_SEC_RT && len >= 4) {
            uint8_t da[4];
            FirmwareLoader::read(firmwareName, dataOff, da, 4);
            dest = static_cast<uint32_t>(da[0]) | (static_cast<uint32_t>(da[1]) << 8) |
                   (static_cast<uint32_t>(da[2]) << 16) | (static_cast<uint32_t>(da[3]) << 24);
            payloadOff = dataOff + 4;
            payloadLen = len - 4;
            load = true;
        }

        if (load && payloadLen > 0) {
            // Stream the section in 512-byte chunks so no large RAM buffer is
            // needed for multi-hundred-KB firmware images.
            uint32_t written = 0;
            while (written < payloadLen) {
                uint32_t n = payloadLen - written;
                if (n > sizeof(chunk)) n = sizeof(chunk);
                if (FirmwareLoader::read(firmwareName, payloadOff + written, chunk, n) != n) break;
                writeNicMem(dest + written, chunk, n);
                written += n;
            }
            sectionsLoaded++;
        }

        // TLVs are dword-aligned.
        off = dataOff + ((len + 3) & ~3u);
    }

    releaseNicAccess();

    if (sectionsLoaded == 0) {
        Serial::writeString("[iwlwifi] no runtime ucode sections found\n");
        return false;
    }

    // Release the CPU reset so the firmware starts executing, then wait for the
    // ALIVE notification interrupt.
    writeReg(CSR_RESET, 0);
    return waitForAlive(2000);
}

void IwlwifiDriver::setChannel(uint8_t channel) {
    if (!ready) return;
    (void)channel;
    // Channel setting on Intel is done via firmware commands.
    // Without firmware, we cannot change channels.
    Serial::writeString("[iwlwifi] setChannel: requires firmware\n");
}

bool IwlwifiDriver::txFrame(const uint8_t* frame, uint16_t len) {
    if (!ready || len == 0 || len > 2048) return false;

    // On Intel, TX requires firmware to be loaded.
    // For now, we copy the frame to the next TX descriptor slot
    // and update the write pointer.  If firmware is running,
    // it will pick up the frame.
    uint16_t idx = txWritePtr;
    txWritePtr = (txWritePtr + 1) % IWL_TX_QUEUE_SIZE;

    memcpy(iwlTxQueue[idx].frame, frame, len);
    iwlTxQueue[idx].len = len;
    iwlTxQueue[idx].flags = 0x0001; // valid
    iwlTxQueue[idx].status = 0;

    // Update hardware write pointer.
    writeReg(FH_CBBC_QUEUE_WPTR, txWritePtr);

    // Poll for completion (if firmware is running).
    for (int poll = 0; poll < 500; poll++) {
        if (iwlTxQueue[idx].status & 0x00000001) return true;
        pitSleepMs(1);
    }

    // Timeout - firmware likely not loaded.
    return false;
}

uint16_t IwlwifiDriver::rxFrame(uint8_t* buf, uint16_t bufLen) {
    if (!ready || !buf || bufLen == 0) return 0;

    // Check RX queue for new frames.
    uint32_t hwRptr = readReg(FH_CBBC_QUEUE_RPTR);
    (void)hwRptr;

    for (uint16_t checks = 0; checks < IWL_RX_QUEUE_SIZE; checks++) {
        uint16_t idx = rxReadPtr;
        rxReadPtr = (rxReadPtr + 1) % IWL_RX_QUEUE_SIZE;

        if (iwlRxQueue[idx].flags & 0x0001) {
            uint16_t frameLen = iwlRxQueue[idx].len;
            if (frameLen > 2048) frameLen = 2048;
            uint16_t copyLen = (frameLen < bufLen) ? frameLen : bufLen;
            memcpy(buf, iwlRxQueue[idx].frame, copyLen);
            iwlRxQueue[idx].flags = 0; // clear
            iwlRxQueue[idx].len = 0;
            return copyLen;
        }
    }

    return 0;
}

void IwlwifiDriver::buildProbeRequest(uint8_t* frame, uint16_t& len) {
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

void IwlwifiDriver::buildAuthFrame(uint8_t* frame, uint16_t& len, const uint8_t* bssid) {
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

void IwlwifiDriver::buildAssocRequest(uint8_t* frame, uint16_t& len, const AccessPoint* ap) {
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
// Scan implementation (requires firmware)
// ---------------------------------------------------------------------------
bool IwlwifiDriver::scan(AccessPoint* aps, uint8_t& apCount, uint8_t maxAps) {
    if (!ready) return false;

    apCount = 0;
    Serial::writeString("[iwlwifi] scan: firmware blob is present, but Intel scan command opmode is not implemented yet\n");
    Serial::writeString("[iwlwifi] refusing to return fake AP data for Intel hardware\n");

    // Without firmware, we cannot perform active scanning.
    // Return false so the upper layer can fall back to demo APs.
    (void)aps; (void)maxAps;
    return false;
}

// ---------------------------------------------------------------------------
// WPA2 helpers (shared logic)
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

bool IwlwifiDriver::doWpa2Handshake(const AccessPoint* ap, const char* passphrase, uint8_t ptk[48]) {
    (void)ap; (void)passphrase; (void)ptk;
    Serial::writeString("[iwlwifi] WPA2 handshake requires firmware\n");
    return false;
}

// ---------------------------------------------------------------------------
// Connect implementation (requires firmware)
// ---------------------------------------------------------------------------
bool IwlwifiDriver::connect(const AccessPoint* ap, const char* passphrase,
                            uint8_t* outPtk, bool& isWpa2) {
    if (!ready || !ap) return false;
    (void)passphrase; (void)outPtk;
    isWpa2 = false;
    Serial::writeString("[iwlwifi] connect: firmware blob is present, but Intel association opmode is not implemented yet\n");
    return false;
}

void IwlwifiDriver::disconnect() {
    if (!ready) return;
    associated = false;
    Serial::writeString("[iwlwifi] disconnected\n");
}
