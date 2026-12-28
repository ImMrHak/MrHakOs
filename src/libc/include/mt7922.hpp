#ifndef MT7922_HPP
#define MT7922_HPP

#include <stdint.h>
#include <wifi_sta.hpp>

// MediaTek MT7922 / MT7921 (Wi-Fi 6E cards). The chip does nothing until two
// firmware files are loaded into it; they are not part of the kernel. This
// driver uses 20 MHz channels and the 802.11a/g rates (up to 54 Mbit/s).

bool mt7922Match(uint16_t vendor, uint16_t device);
// Start the chip if it is not running yet. Null, or the reason why not.
// regs: its mapped memory window (1 MiB).
const char* mt7922Start(uintptr_t regs, uint16_t device);
const char* mt7922Scan(AccessPoint* aps, uint8_t& count, uint8_t max);
void mt7922Ops(StaOps& ops);
void mt7922Mac(uint8_t mac[6]);
void mt7922Leave();

#endif
