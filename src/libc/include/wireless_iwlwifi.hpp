#ifndef WIRELESS_IWLWIFI_HPP
#define WIRELESS_IWLWIFI_HPP

#include <stdint.h>
#include <stdbool.h>
#include <wireless.hpp>

// Intel iwlwifi driver for 7000/8000/AX series (7260, 7265, 8260, 8265, AX200, AX210).
// These chips require firmware loaded via PCIe DMA.  This driver implements
// PCI init, reset, EEPROM read, queue setup, and firmware loading infrastructure.

struct WirelessDevice;

class IwlwifiDriver {
public:
    IwlwifiDriver();

    bool init(const WirelessDevice* dev);
    bool isReady() const;

    bool scan(AccessPoint* aps, uint8_t& apCount, uint8_t maxAps);
    bool connect(const AccessPoint* ap, const char* passphrase,
                 uint8_t* outPtk /* 48 bytes for WPA2 */, bool& isWpa2);
    void disconnect();

    bool txFrame(const uint8_t* frame, uint16_t len);
    uint16_t rxFrame(uint8_t* buf, uint16_t bufLen);

    // Copy the station (self) MAC address into out[6], for the WifiLink bridge.
    void stationMac(uint8_t out[6]) const { for (int i = 0; i < 6; i++) out[i] = eepromMac[i]; }

    const char* chipName() const;

private:
    const WirelessDevice* pciDev;
    bool ready;
    bool mmioMapped;
    uintptr_t mmioBase;
    uint32_t hwRev;
    char name[32];
    bool associated;
    bool firmwareLoaded;
    const char* firmwareName;
    uint8_t eepromMac[6];

    // Queue state
    uint16_t txWritePtr;
    uint16_t rxReadPtr;

    bool resetChip();
    bool readEepromMac();
    bool initQueues();
    bool loadFirmware();
    void setChannel(uint8_t channel);

    // --- Firmware command opmode (TLV ucode load + ALIVE handshake) ---------
    // Parse the iwlwifi TLV ucode container streamed from the disk image and
    // DMA each section into NIC SRAM, then start the CPU and wait for ALIVE.
    bool parseUcodeAndLoad();
    // Acquire/release direct access to NIC internal memory (MAC must be awake).
    bool grabNicAccess();
    void releaseNicAccess();
    // Write a block into NIC SRAM at a device-internal address via the HBUS
    // auto-incrementing memory window.  `data` is host memory; len in bytes.
    void writeNicMem(uint32_t addr, const uint8_t* data, uint32_t len);
    // Poll CSR_INT for the ALIVE bit after the ucode is started.
    bool waitForAlive(uint32_t timeoutMs);
    // True once a ucode image has actually been streamed into the device and
    // the CPU acknowledged ALIVE (as opposed to merely present on disk).
    bool ucodeRunning;

    uint32_t readReg(uint32_t offset) const;
    void writeReg(uint32_t offset, uint32_t value) const;
    void setReg(uint32_t offset, uint32_t mask, uint32_t value) const;

    void buildProbeRequest(uint8_t* frame, uint16_t& len);
    void buildAuthFrame(uint8_t* frame, uint16_t& len, const uint8_t* bssid);
    void buildAssocRequest(uint8_t* frame, uint16_t& len, const AccessPoint* ap);

    bool doWpa2Handshake(const AccessPoint* ap, const char* passphrase, uint8_t ptk[48]);
};

#endif // WIRELESS_IWLWIFI_HPP
