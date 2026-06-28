#ifndef WIRELESS_RALINK_HPP
#define WIRELESS_RALINK_HPP

#include <stdint.h>
#include <stdbool.h>
#include <wireless.hpp>

// Ralink/MediaTek RT2x00 driver (RT5390, RT3290, RT2860, MT7601).
// These chips are fully soft-MAC programmable over PCIe without firmware.

struct WirelessDevice;

class RalinkDriver {
public:
    RalinkDriver();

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
    char name[32];
    bool associated;
    uint8_t eepromMac[6];
    uint16_t rxNextIndex;

    bool resetChip();
    bool readEepromMac();
    bool initDma();
    void setChannel(uint8_t channel);

    uint32_t read32(uint32_t offset) const;
    void write32(uint32_t offset, uint32_t value) const;
    void set32(uint32_t offset, uint32_t mask, uint32_t value) const;

    void buildProbeRequest(uint8_t* frame, uint16_t& len);
    void buildAuthFrame(uint8_t* frame, uint16_t& len, const uint8_t* bssid);
    void buildAssocRequest(uint8_t* frame, uint16_t& len, const AccessPoint* ap);

    bool doWpa2Handshake(const AccessPoint* ap, const char* passphrase, uint8_t ptk[48]);
};

#endif // WIRELESS_RALINK_HPP
