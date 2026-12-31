#ifndef HEAP_HPP
#define HEAP_HPP

#include <stddef.h>
#include <stdint.h>

// Kernel heap: free lists by size with coalescing, 16-byte aligned blocks.
// Every caller must handle null. Not usable from interrupt handlers.
void heapInit(bool high, uintptr_t start, uintptr_t end); // adds memory; high: above 4 GiB
void* kmalloc(size_t size);     // always below 4 GiB, so devices can use it
void* kmallocAny(size_t size);  // for data only the CPU touches: files, text
void* krealloc(void* p, size_t size); // on failure p stays valid
void* kmallocAligned(size_t size, size_t align); // align: a power of 2, from 256 on
void kfree(void* p);

struct HeapStats { size_t total, used, peak; uint32_t blocks; };
HeapStats heapStats();
void heapRest();
size_t bigLimit();              // the most one file or pipe may hold

// Find RAM for the heap: all of it (Multiboot2 memory map, or the CMOS size and a probe on
// BIOS boots) and initialize it. Returns the detected RAM size in KiB.
uint32_t heapSetup(uintptr_t multibootInfo);

// A growable byte buffer, not for devices. Appending returns false when over `limit` or out of
// memory. Always NUL-terminated once anything was appended.
struct Buffer {
    char* data = nullptr;
    size_t len = 0, cap = 0, limit = 16u << 20;
    bool append(const void* bytes, size_t n);
    bool append(const char* text);
    void clear() { len = 0; if (data) data[0] = '\0'; }
    void release() { kfree(data); data = nullptr; len = cap = 0; }
    const char* text() const { return data ? data : ""; }
};

#endif
