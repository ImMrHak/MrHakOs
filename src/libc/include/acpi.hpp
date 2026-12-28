#ifndef ACPI_HPP
#define ACPI_HPP

#include <stdint.h>

// The few parts of ACPI this kernel needs: switching off, restarting, and a
// clock to measure the CPU's own timer with.
void acpiInit(uintptr_t multibootInfo); // finds the tables; 0 = search memory
void acpiPowerOff();            // returns if the machine did not switch off
void acpiReset();               // returns if there is no reset register

// Newer machines may have no working PIT. Then the timer in the CPU delivers
// the 1000 interrupts a second instead. False if that did not work either.
bool cpuTimerStart();
void cpuTimerDone();            // end of its interrupt; does nothing if it is not in use

#endif
