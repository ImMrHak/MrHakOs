#ifndef WIRELESS_HPP
#define WIRELESS_HPP

#include <stdint.h>
#include <stddef.h>
#include <pci.hpp>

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
    bool hasDriver;   // set for chips with an in-tree driver (currently none)
};

struct WirelessProfile {
    char ssid[33];
    char passphrase[64];
    bool configured;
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
};

class Ath9kDriver;    // forward declaration for the Atheros driver
class IwlwifiDriver;  // forward declaration for the Intel driver
class RtlwifiDriver;  // forward declaration for the Realtek driver
class BrcmDriver;     // forward declaration for the Broadcom driver
class RalinkDriver;   // forward declaration for the Ralink/MediaTek driver

class Wireless {
public:
    Wireless();

    // Probe PCI for 802.11 / wireless network controllers.
    void init();

    bool detected() const;
    uint8_t count() const;
    const WirelessDevice* device(uint8_t index) const;

    // Fill outBuffer with a human-readable status report.
    void status(char* outBuffer, size_t outLen) const;

    // Format the SSID/profile as text.
    void profileStatus(char* outBuffer, size_t outLen) const;

    // Attempt to record a connection profile.  The actual association is only
    // performed when a driver for the detected chip is available or when the
    // software Ethernet bridge is enabled.
    bool configure(const char* ssid, const char* passphrase);

    // Scan for access points.  With no real 802.11 driver this populates a set
    // of locally-stored / demo APs so the user-facing commands work.  A real
    // driver would override this and build the list from probe responses.
    bool scan();

    // Number of APs discovered in the last scan.
    uint8_t apCount() const;
    const AccessPoint* ap(uint8_t index) const;

    // Try to join an AP from the last scan.  Returns true if the profile is
    // stored and (bridge or driver) association succeeds.
    bool connect();

    // Try to join a specific SSID directly.  If the SSID appears in the last
    // scan it is selected; otherwise the profile is still stored and the
    // bridge may accept it.
    bool connect(const char* ssid, const char* passphrase);

    // Leave the current AP.
    void disconnect();

    // True after a successful connect() until disconnect() or init().
    bool isConnected() const;

    // SSID of the currently connected AP, or empty string.
    const char* connectedSsid() const;

    // Format the last scan results into outBuffer.
    void listAps(char* outBuffer, size_t outLen) const;

    // Dump the built-in table of known vendor/device IDs.
    void listKnown(char* outBuffer, size_t outLen) const;

    // Power-off / reset helper (stub until a driver is wired in).
    void reset();

private:
    WirelessDevice devices[WIRELESS_MAX_DEVICES];
    uint8_t deviceCount;
    WirelessProfile profile;
    bool initialized;

    AccessPoint aps[WIRELESS_MAX_APS];
    uint8_t apResultCount;
    bool connected;
    int8_t connectedApIndex;   // -1 when not connected or AP unknown

    Ath9kDriver* ath9k;      // Atheros driver instance when a compatible chip is found
    IwlwifiDriver* iwlwifi;  // Intel driver instance
    RtlwifiDriver* rtlwifi;  // Realtek driver instance
    BrcmDriver* brcm;        // Broadcom driver instance
    RalinkDriver* ralink;    // Ralink/MediaTek driver instance

    void clear();
    void clearAps();
    bool isWirelessClass(uint8_t classCode, uint8_t subclass) const;
    void nameDevice(WirelessDevice& dev) const;
    void hex16(uint16_t value, char* out) const;
    void copyString(const char* src, char* dst, size_t cap) const;
    int findApBySsid(const char* ssid) const;
    void addDemoAps();
    bool associateBridge();
    const char* securityName(WirelessSecurity sec) const;
};

#endif // WIRELESS_HPP
