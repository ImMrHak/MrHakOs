#ifndef IWLWIFI_HPP
#define IWLWIFI_HPP

#include <stdint.h>
#include <wifi_sta.hpp>

// Intel Wi-Fi cards from the 7260 (2013) to the AX211 (2021): 3160, 3165, 3168,
// 7260, 7265, 8260, 8265, 9260, 9560, AX200, AX201, AX210, AX211. The chip needs
// a firmware file that is not part of the kernel. This driver uses 20 MHz
// channels and the 802.11a/g rates (up to 54 Mbit/s), and only listens while it
// scans, so looking for networks tells nobody that we are here.

// Null, or the name of the card if this driver knows it.
const char* intelMatch(uint16_t vendor, uint16_t device);
// Start the chip if it is not running yet. Null, or the reason why not.
const char* intelStart(uintptr_t regs, uint16_t device);
const char* intelScan(AccessPoint* aps, uint8_t& count, uint8_t max);
void intelOps(StaOps& ops);
void intelMac(uint8_t mac[6]);
void intelLeave();

#endif
