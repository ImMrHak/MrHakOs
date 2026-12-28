#ifndef RTL8125_HPP
#define RTL8125_HPP

#include <stdint.h>

// Realtek RTL8125 (2.5 Gbit/s). It uses the descriptors of the RTL8169, so only
// the start-up and a few registers differ.
// regs: its mapped memory window. The rings must be ready. False = no such chip.
bool rtl8125Start(uintptr_t regs, uint32_t txRing, uint32_t rxRing);
bool rtl8125Link(uintptr_t regs, uint32_t* mbit);
inline void rtl8125Kick(uintptr_t regs) { *reinterpret_cast<volatile uint16_t*>(regs + 0x90) = 1; } // frames to send

#endif
