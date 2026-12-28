#ifndef ERASE_HPP
#define ERASE_HPP

#include <stdint.h>

// The end of the system: every byte of memory it could have used is overwritten
// with random data, then the computer is switched off or restarted.
void eraseMemory(bool off) __attribute__((noreturn));

// Memory the firmware lets us use, for eraseMemory. From heapSetup.
struct RamSpan { uint64_t from, to; };
static const int SPANS = 256;
int ramSpans(RamSpan* out);

#endif
