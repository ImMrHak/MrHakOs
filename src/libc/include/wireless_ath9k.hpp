#ifndef WIRELESS_ATH9K_HPP
#define WIRELESS_ATH9K_HPP

#include <stdint.h>
#include <stdbool.h>
#include <wireless.hpp>

// Atheros AR9285 / AR9280 / AR9287 / AR9565 driver (ath9k family).
// These chips require no external firmware; the driver directly controls
// MAC, baseband and RF via PCIe MMIO.

struct WirelessDevice;

class Ath9kDriver {
public:
    Ath9kDriver();

    // Bind to a detected PCI wireless device and initialize the chip.
    bool init(const WirelessDevice* dev);

    // Returns true if the chip was successfully initialized.
    bool isReady() const;

    // Active scan: tune to each channel, send probe requests, listen for
    // beacons/probe-responses, and fill aps[] / apCount.
    bool scan(AccessPoint* aps, uint8_t& apCount, uint8_t maxAps);

    // Associate with an AP.  Supports OPEN, WEP and WPA2-PSK.
    // For WPA2, passphrase must be provided; the 4-way handshake is performed.
    bool connect(const AccessPoint* ap, const char* passphrase,
                 uint8_t* outPtk /* 48 bytes for WPA2 */, bool& isWpa2);

    // Disassociate and reset station state.
    void disconnect();

    // Raw 802.11 frame TX for use by the upper stack.
    bool txFrame(const uint8_t* frame, uint16_t len);

    // Poll RX DMA and return one frame at a time (caller must copy).
    // Returns number of bytes copied, or 0 if no frame ready.
    uint16_t rxFrame(uint8_t* buf, uint16_t bufLen);

    // Copy the station (self) MAC address into out[6], for the WifiLink bridge.
    void stationMac(uint8_t out[6]) const { for (int i = 0; i < 6; i++) out[i] = eepromMac[i]; }

    // Chip identification string.
    const char* chipName() const;

private:
    const WirelessDevice* pciDev;
    bool ready;
    bool mmioMapped;
    uintptr_t mmioBase;
    uint16_t macVersion;
    uint16_t macRevision;
    uint8_t  eepromMac[6];
    char     name[32];
    bool     associated;

    // Internal RX polling state
    uint16_t rxNextIndex;

    bool resetChip();
    bool readEeprom();
    bool initMac();
    bool initDma();
    void setChannel(uint8_t channel);
    bool sendProbeRequest(uint8_t channel);
    bool waitForBeacon(uint32_t timeoutMs, uint8_t* frame, uint16_t& len, int8_t& rssi);

    // Register access
    uint32_t readReg(uint32_t offset) const;
    void writeReg(uint32_t offset, uint32_t value) const;
    void setReg(uint32_t offset, uint32_t mask, uint32_t value) const;

    // DMA descriptor helpers
    bool setupRxRing();
    bool setupTxRing();
    void refillRxRing();

    // 802.11 frame building
    void buildProbeRequest(uint8_t* frame, uint16_t& len);
    void buildAuthFrame(uint8_t* frame, uint16_t& len, const uint8_t* bssid);
    void buildAssocRequest(uint8_t* frame, uint16_t& len, const AccessPoint* ap);

    // WPA2-PSK helpers
    bool doWpa2Handshake(const AccessPoint* ap, const char* passphrase, uint8_t ptk[48]);
};

#endif // WIRELESS_ATH9K_HPP
