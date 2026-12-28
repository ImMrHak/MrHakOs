#ifndef _LIBC_MEMORY_H
#define _LIBC_MEMORY_H

#include <stddef.h>
#include <stdint.h>

struct KernelMemoryStatus {
    bool pagingActive;
    bool nxSupported;
    bool nxEnabled;
    bool writeProtectEnabled;
    bool kernelWxProtected;
    bool idtSealed;
    bool smepSupported;
    bool smepEnabled;
    bool smapSupported;
    bool smapEnabled;
    bool umipSupported;
    bool umipEnabled;
    uintptr_t textStart;
    uintptr_t textEnd;
    uintptr_t rodataStart;
    uintptr_t rodataEnd;
    uintptr_t dataStart;
    uintptr_t dataEnd;
    uintptr_t bssStart;
    uintptr_t bssEnd;
};

// Install the first kernel-owned memory protection policy.
// 64-bit: replaces the bootloader's single RWX 2 MiB page with 4 KiB PTEs,
//         enables CR0.WP, and enables NX when the CPU supports it.
// 32-bit: records that protected-mode paging permissions are not installed yet.
void initKernelMemoryProtection();

// Re-read the live page tables and CPU control registers and check that they
// really enforce the policy: code read-only, rodata read-only, nothing both
// writable and executable. Unlike the status flags this proves current state.
bool verifyKernelWx();

// Make whole pages of kernel data read-only (used to seal the IDT and the IRQ
// handler table once boot is finished). Both addresses must be page-aligned.
bool sealKernelPages(uintptr_t start, uintptr_t end);
void markIdtSealed();

// Enable additional CR4 hardening bits (SMEP, SMAP, UMIP) when supported.
void enableCr4Hardening();

// Re-arm CR0.WP and the CR4 hardening bits. Safe to call repeatedly.
void rearmKernelMemoryProtection();

const KernelMemoryStatus& getKernelMemoryStatus();

// Address for the registers of a device. Below 4 GiB everything is mapped
// already; above, the 64-bit kernel adds uncached pages. 0 = out of reach.
uintptr_t mapDevice(uint64_t physical, uint32_t size);
uintptr_t mapScreen(uint64_t physical, uint32_t size);  // the same for a framebuffer, fast to write
#ifdef __x86_64__
bool mapRam(uint64_t from, uint64_t to);                // memory the loader did not map
#endif

#endif // _LIBC_MEMORY_H
