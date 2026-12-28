#ifndef WIFI_STA_HPP
#define WIFI_STA_HPP

#include <stdint.h>
#include <wireless.hpp>

// The parts of an 802.11 station that do not depend on the chip: reading
// beacons, joining an open or WPA2-PSK (CCMP) network, and the key handshakes.

struct StaKeys {
    bool secured;
    uint8_t kck[16], kek[16], tk[16];
    uint8_t gtk[16], gtkId;
    uint64_t gtkPn;             // last packet number seen with the group key
    uint8_t replay[8];          // last counter accepted from the access point
};

// Add what a beacon or probe response says to the list (or update the entry).
void staBeacon(const uint8_t* frame, uint16_t len, uint8_t channel, int8_t rssi,
               AccessPoint* aps, uint8_t& count, uint8_t max);
// Listen on the 2.4 GHz channels, for chips without a scan of their own.
void staScan(const StaOps& ops, const uint8_t mac[6], AccessPoint* aps, uint8_t& count, uint8_t max);
// Null once joined, else the reason why not.
const char* staJoin(const StaOps& ops, const uint8_t mac[6], const AccessPoint& ap, const char* passphrase, StaKeys& keys);
// Tell the access point that we leave.
void staLeave(const StaOps& ops, const uint8_t mac[6], const uint8_t bssid[6]);

// Handle a key message that arrives after joining (new group key, or message 3
// again). Returns the length of the answer to send, 0 = none.
uint16_t staKeyMessage(StaKeys& keys, const uint8_t* eapol, uint16_t len, uint8_t* answer);

// IEs of our own that a chip needs for its probe requests.
uint8_t staRates(uint8_t* out, bool fiveGhz);

#endif
