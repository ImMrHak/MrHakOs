#ifndef WIRELESS_HPP
#define WIRELESS_HPP

#include <stdint.h>
#include <stddef.h>
#include <pci.hpp>

extern bool g_wifiReal;                 // a setting: Intel cards use the address of the factory, for networks that only let known ones in

// Maximum number of wireless controllers the scanner will report in one pass.
static const uint8_t WIRELESS_MAX_DEVICES = 4;

// Maximum number of APs kept from the most recent scan.
static const uint8_t WIRELESS_MAX_APS = 16;

struct WirelessDevice {
    bool present;
    uint8_t bus;
    uint8_t device;
    uint8_t function;
    uint16_t vendorId;
    uint16_t deviceId;
    uint8_t classCode;
    uint8_t subclass;
    uint8_t progIf;
    uint8_t revisionId;
    uint8_t irqLine;
    uint32_t bar0;
    char name[48];
    bool hasDriver;         // it can scan and join
    const char* problem;    // why not, or null
};

enum WirelessSecurity {
    SEC_OPEN = 0,
    SEC_WEP,
    SEC_WPA,
    SEC_WPA2,
    SEC_WPA3
};

struct AccessPoint {
    char ssid[33];
    uint8_t bssid[6];
    uint8_t channel;
    int8_t rssi;
    WirelessSecurity security;
    bool connected;
    const char* refuse;     // why this system cannot join it, or null
    uint16_t beaconInterval;
    uint8_t dtim;
    uint8_t rsn[64];        // its security element, compared again while joining
};

// What a driver offers to the shared station code (wifi_sta.hpp).
struct StaOps {
    void* self;
    bool (*tx)(void* self, const uint8_t* frame, uint16_t len);     // whole 802.11 frames
    uint16_t (*rx)(void* self, uint8_t* buf, uint16_t cap);         // 0 = nothing there
    bool (*tune)(void* self, const AccessPoint& ap, bool join);     // channel; join: also the BSSID
    bool (*associated)(void* self, const AccessPoint& ap, uint16_t aid); // may be null
};

class Wireless {
public:
    Wireless();

    // Probe PCI for 802.11 / wireless network controllers.
    void init();

    bool detected();
    uint8_t count() const;
    const WirelessDevice* device(uint8_t index) const;

    // Look for access points. Null, or why that did not work.
    const char* scan();
    uint8_t apCount() const;
    const AccessPoint* ap(uint8_t index) const;
    const AccessPoint* find(const char* ssid) const;

    // Join a network from the last scan and move the network stack to it.
    // Null once joined, else the reason why not.
    const char* connect(const char* ssid, const char* passphrase);
    void disconnect();
    bool isConnected() const; // false too when the access point dropped us


private:
    WirelessDevice devices[WIRELESS_MAX_DEVICES];
    uint8_t deviceCount;
    bool initialized;

    AccessPoint aps[WIRELESS_MAX_APS];
    uint8_t apResultCount;

    bool cardReady;
    StaOps card;            // the card in use
    uint8_t mac[6];
    uint16_t mediatek;      // its device ID if it is an MT7921/MT7922, else 0
    uint16_t intel;         // the same for the Intel cards of iwlwifi.cpp
    uintptr_t window;       // and its registers
    bool joined;
    AccessPoint current;    // whom we joined

    const char* start();
    void clear();
    void clearAps();
    bool isWirelessClass(uint8_t classCode, uint8_t subclass) const;
    void nameDevice(WirelessDevice& dev) const;
    void copyString(const char* src, char* dst, size_t cap) const;
};

#endif // WIRELESS_HPP
