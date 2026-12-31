#ifndef CPU_HPP
#define CPU_HPP

#include <stdint.h>

// The processor. Its name and size are the made-up ones of this start (spoof.hpp): the real ones are shown nowhere.
const char* cpuName();          // "AMD Ryzen 7 3700X 8-Core"
uint32_t cpuThreads();          // logical processors
bool cpuIsVirtual();
void cpuFullSpeed();            // ask for the highest speed; firmware often leaves a low one
void cpuSameSpeed(bool first);  // the same for the other cores: first(true) on the first one, then (false) on each
const char* cpuSpeedControl();  // how that was done
uint32_t cpuSpeedMhz();         // now, while it works; measured since the last call
void guardStacks();              // fault.cpp: a new random number behind the buffers of what reads foreign data
void* faultEntry(int n);        // fault.cpp: what an exception of the processor jumps to, or null
void faultHang(uintptr_t* ip);  // closes the task that the timer interrupted there
bool faultStack();              // 64-bit: a stack of its own for them

#endif
