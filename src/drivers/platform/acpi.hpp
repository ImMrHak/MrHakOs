#ifndef ACPI_HPP
#define ACPI_HPP

#include <stdint.h>

// The few parts of ACPI this kernel needs: switching off, restarting, and a
// clock to measure the CPU's own timer with.
void acpiInit(uintptr_t multibootInfo); // finds the tables; 0 = search memory
// What to write where to switch off or restart, copied from the tables: the last
// steps cannot read them any more.
struct AcpiPlan {
    bool canOff, sleepRegister, canReset;
    uint8_t value[2], enable, resetValue;
    uint16_t portA, portB, smi;
    uint8_t sleep[12], reset[12];   // registers as the tables describe them
};
// Shows the tables with the firmware's programs (DSDT and SSDTs).
void acpiTables(void (*look)(const uint8_t* table, uint32_t size));
struct AcpiPorts { bool wide; uint8_t eventSize, line; uint16_t eventA, eventB, controlA; uintptr_t lock; uint64_t pciSpace; }; // wide: numbers of 64 bits; pciSpace: 0 if unknown
bool acpiPorts(AcpiPorts& ports);
bool acpiTakeOver();                    // from now on we look after buttons, lid and battery; false: it stays with the firmware
void acpiPlan(AcpiPlan& plan);
void acpiPowerOff(const AcpiPlan& plan); // returns if the machine did not switch off
void acpiReset(const AcpiPlan& plan);    // returns if there is no reset register

// Newer machines may have no working PIT. Then the timer in the CPU delivers
// the 1000 interrupts a second instead. False if that did not work either.
bool cpuTimerStart();
bool cpuTimerSlow(uint32_t ms);  // an interrupt every so many milliseconds; false: this timer is not in use
// The local APIC of each core: how they wake each other (cores.cpp).
int acpiCores(uint32_t* ids, int most); // the processors that may be used, by the number of their APIC
bool apicReady();                       // the first core can send and receive; false: do without
void apicForCore();                     // the same for the core that calls this
uint32_t apicFirst();
void apicSend(uint32_t id, uint32_t command); // the low half of the interrupt command register
void apicServed();                      // end of such an interrupt
void cpuTimerDone();            // end of its interrupt; does nothing if it is not in use

#endif
