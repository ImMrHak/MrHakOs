#pragma once
#include <stdint.h>

// The other cores of the processor (64-bit). The kernel itself runs on one core only, and so
// keeps its simple rules. The others do one thing: they run a program that computes, until it
// needs the kernel, makes a mistake or is called back. See cores.cpp.
struct Regs;
#if defined(__x86_64__)
struct Core;
static const uint64_t CALLED_BACK = 0xF1, WAKE_VECTOR = 0xF2;       // Regs::kind when nothing happened but coreRecall
void coresStart();                              // wakes them, as a task
void coresStop();                               // for good: memory is about to be erased
int coresReady();                               // how many there are besides the first
Core* coreRun(const Regs* r, uint8_t* fp, uint64_t fs, uint64_t gs, uint64_t tables); // null: none is free. fp has to stay
bool coreDone(Core* c);                         // the program needs the kernel
uint64_t coresWorked();                         // cycles of all of them together
uint64_t coreEnd(Core* c, Regs* r);             // takes the registers and frees the core; returns the address of a page fault
void coreRecall(Core* c);
void coreCount(Core* c);                        // its work since the last call belongs to this task
void coresTurn();                               // there are more programs than cores
void coresLeave(uint64_t tables);               // returns when no core runs with these page tables any more
#else
inline void coresStart() {}
inline void coresStop() {}
inline int coresReady() { return 0; }
inline uint64_t coresWorked() { return 0; }
#endif
extern bool g_coresNever;                       // boot option: use one core only
