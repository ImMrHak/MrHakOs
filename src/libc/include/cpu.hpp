#ifndef CPU_HPP
#define CPU_HPP

#include <stdint.h>

// The real processor. (What the system tells programs about itself is in spoof.hpp.)
const char* cpuName();          // "AMD Ryzen 5 7600X 6-Core Processor"
uint32_t cpuThreads();          // logical processors; this system runs on one
bool cpuIsVirtual();
void cpuFullSpeed();            // ask for the highest speed; firmware often leaves a low one
const char* cpuSpeedControl();  // how that was done
uint32_t cpuSpeedMhz();         // now, while it works; measured since the last call
void* faultEntry(int n);        // fault.cpp: what an exception of the processor jumps to, or null
bool faultStack();              // 64-bit: a stack of its own for them

#endif
