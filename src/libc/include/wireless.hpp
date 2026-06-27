#ifndef WIRELESS_HPP
#define WIRELESS_HPP

#include <stdint.h>
#include <stddef.h>
#include <pci.hpp>

// Maximum number of wireless controllers the scanner will report in one pass.
static const uint8_t WIRELESS_MAX_DEVICES = 4;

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
    // performed when a driver for the detected chip is available.
    bool configure(const char* ssid, const char* passphrase);

    // Attempt scan/association.  Returns true only if a driver handled it.
    bool scan();
    bool connect();

    // Dump the built-in table of known vendor/device IDs.
    void listKnown(char* outBuffer, size_t outLen) const;

    // Power-off / reset helper (stub until a driver is wired in).
    void reset();

private:
    WirelessDevice devices[WIRELESS_MAX_DEVICES];
    uint8_t deviceCount;
    WirelessProfile profile;
    bool initialized;

    void clear();
    bool isWirelessClass(uint8_t classCode, uint8_t subclass) const;
    void nameDevice(WirelessDevice& dev) const;
    void hex16(uint16_t value, char* out) const;
    void copyString(const char* src, char* dst, size_t cap) const;
};

#endif // WIRELESS_HPP
