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
void acpiPlan(AcpiPlan& plan);
void acpiPowerOff(const AcpiPlan& plan); // returns if the machine did not switch off
void acpiReset(const AcpiPlan& plan);    // returns if there is no reset register

// Newer machines may have no working PIT. Then the timer in the CPU delivers
// the 1000 interrupts a second instead. False if that did not work either.
bool cpuTimerStart();
void cpuTimerDone();            // end of its interrupt; does nothing if it is not in use

#endif
