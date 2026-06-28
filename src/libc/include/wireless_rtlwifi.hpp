#ifndef WIRELESS_RTLWIFI_HPP
#define WIRELESS_RTLWIFI_HPP

#include <stdint.h>
#include <stdbool.h>
#include <wireless.hpp>

// Realtek rtlwifi driver for PCI/PCIe chips (rtl8185, rtl8192ce, rtl8188ce, rtl8821ae).
// Older chips (rtl8185) are fully programmable without firmware.
// Newer chips (rtl8192ce+) can perform basic TX/RX without firmware.

struct WirelessDevice;

class RtlwifiDriver {
public:
    RtlwifiDriver();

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
    bool ioMapped;
    uintptr_t mmioBase;
    uint16_t ioBase;
    uint8_t  chipVersion;
    char     name[32];
    bool     associated;
    uint8_t  eepromMac[6];
    uint16_t rxNextIndex;

    bool resetChip();
    bool readEepromMac();
    bool initMac();
    bool initDma();
    void setChannel(uint8_t channel);

    uint32_t read32(uint32_t offset) const;
    void write32(uint32_t offset, uint32_t value) const;
    void set32(uint32_t offset, uint32_t mask, uint32_t value) const;
    uint8_t read8(uint32_t offset) const;
    void write8(uint32_t offset, uint8_t value) const;

    void buildProbeRequest(uint8_t* frame, uint16_t& len);
    void buildAuthFrame(uint8_t* frame, uint16_t& len, const uint8_t* bssid);
    void buildAssocRequest(uint8_t* frame, uint16_t& len, const AccessPoint* ap);

    bool doWpa2Handshake(const AccessPoint* ap, const char* passphrase, uint8_t ptk[48]);
};

#endif // WIRELESS_RTLWIFI_HPP
