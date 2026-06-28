#ifndef WIRELESS_BRCM_HPP
#define WIRELESS_BRCM_HPP

#include <stdint.h>
#include <stdbool.h>
#include <wireless.hpp>

// Broadcom wireless driver (BCM4311, BCM4313, BCM4322, BCM4360).
// Most Broadcom chips require firmware.  This driver implements PCI init,
// core detection, EEPROM read, and firmware loading infrastructure.

struct WirelessDevice;

class BrcmDriver {
public:
    BrcmDriver();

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
    uint16_t chipId;
    char name[32];
    bool associated;
    bool firmwareLoaded;
    const char* firmwareName;
    uint8_t eepromMac[6];

    bool resetChip();
    bool readMac();
    bool initCores();
    bool loadFirmware();

    // --- Firmware download opmode -------------------------------------------
    // Map the bound PCI device to the matching firmware blob on disk, or return
    // nullptr if none of the embedded blobs cover this chip.
    const char* firmwareForDevice() const;
    // Stream the firmware image from the disk into the dongle's code RAM through
    // the backplane MMIO window, then release the ARM core from reset.  Returns
    // true only if the dongle subsequently reports its shared-RAM ready word.
    bool downloadFirmwareToDongle(const char* fwName);
    // True once firmware was actually streamed into the dongle and it answered.
    bool dongleUp;

    uint32_t readReg(uint32_t offset) const;
    void writeReg(uint32_t offset, uint32_t value) const;
    void setReg(uint32_t offset, uint32_t mask, uint32_t value) const;

    void buildProbeRequest(uint8_t* frame, uint16_t& len);
    void buildAuthFrame(uint8_t* frame, uint16_t& len, const uint8_t* bssid);
    void buildAssocRequest(uint8_t* frame, uint16_t& len, const AccessPoint* ap);

    bool doWpa2Handshake(const AccessPoint* ap, const char* passphrase, uint8_t ptk[48]);
};

#endif // WIRELESS_BRCM_HPP
