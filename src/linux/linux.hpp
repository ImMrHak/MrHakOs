#ifndef LINUX_HPP
#define LINUX_HPP

#include <stddef.h>
#include <stdint.h>
#include <task.hpp>

// Runs programs made for Linux on x86-64, unchanged: each in memory of its own,
// in the unprivileged mode of the processor, with the system calls of Linux.
// Only the 64-bit kernel can do this.

struct Regs { // as pushed by the entries in fault.cpp, isr64.asm and linux.cpp
#if defined(__x86_64__)
    uint64_t r15, r14, r13, r12, r11, r10, r9, r8, bp, di, si, dx, cx, bx, ax, kind, error, ip, cs, flags, sp, ss;
#else
    uint32_t di, si, bp, unused, bx, dx, cx, ax, kind, error, ip, cs, flags; // sp follows only after a change of rings
#endif
};

struct Buffer;
struct Node;
bool linuxProgram(const Node* n);       // an ELF file
// Run one and wait for its end; the exit status, or -1 and *why. env: NAME=value, null at the end.
// as: what the user started, if path is only its interpreter; its rules count.
int linuxRun(const char* path, int argc, char** argv, char** env, const char* as, const char** why);
struct Task;
// False for all threads of a program but one, which stands for it: memory and share of the processor are those of the whole program.
bool linuxTask(const Task* t, uint32_t* kb, uint32_t* share);
bool linuxSignal(int id, int signal); // false: no such program
const char* linuxEnd(Task* t);
bool linuxFind(const char* name, char* out, uint32_t cap); // look for a program in the usual directories

#if defined(__x86_64__)
void linuxSwitched(Task* t);            // t has the processor now
void linuxPrepare();                    // the way into programs and back
void faultStackFor(uint64_t top);       // fault.cpp
extern uint16_t linuxKernelCode;
extern "C" uint64_t linuxStack;
extern "C" void linuxFault(Regs* r);
extern "C" void linuxTick(Regs* r);
#else
inline void linuxSwitched(Task*) {}
#endif

// ---- Packages (pkg.cpp) ----
int cmdPkg(int argc, char** argv);
const char* pkgHint(const char* command); // the package that has this command, or null

#endif
