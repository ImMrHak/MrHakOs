#include <memory.hpp>
#include <serial.hpp>

static KernelMemoryStatus gMemoryStatus = {};

extern "C" {
extern uint8_t __text_start;
extern uint8_t __text_end;
extern uint8_t __rodata_start;
extern uint8_t __rodata_end;
extern uint8_t __data_start;
extern uint8_t __data_end;
extern uint8_t __bss_start;
extern uint8_t __bss_end;
}

#ifdef __x86_64__
// ---------------------------------------------------------------------------
// 64-bit: tighten the kernel's own mapping to W^X in place.
//
// Both 64-bit boot paths identity-map the first 2 MiB that holds the kernel
// (load address 0x10000) with a single 2 MiB huge page: the BIOS floppy loader
// maps exactly the first 2 MiB, and the GRUB long-mode bootstrap maps the first
// 16 GiB with 2 MiB pages. We split ONLY the huge page covering [0, 2 MiB) into
// 4 KiB pages and apply per-page permissions (code read-only+executable, rodata
// read-only+NX, everything else writable+NX). Every other mapping -- including a
// high UEFI GOP framebuffer or NIC MMIO above 2 MiB -- is left byte-for-byte
// unchanged, so this is safe on real hardware we cannot test here.
// ---------------------------------------------------------------------------
static uint64_t kernelPt0[512] __attribute__((aligned(4096)));

static const uint64_t PG_P  = 1ull << 0;
static const uint64_t PG_RW = 1ull << 1;
static const uint64_t PG_PS = 1ull << 7;
static const uint64_t PG_NX = 1ull << 63;
static const uint64_t ADDR_MASK = 0x000FFFFFFFFFF000ull;

static inline uint64_t readCr0() {
    uint64_t value;
    asm volatile("mov %%cr0, %0" : "=r"(value));
    return value;
}
static inline void writeCr0(uint64_t value) {
    asm volatile("mov %0, %%cr0" :: "r"(value) : "memory");
}
static inline uint64_t readCr3() {
    uint64_t value;
    asm volatile("mov %%cr3, %0" : "=r"(value));
    return value;
}
static inline void writeCr3(uint64_t value) {
    asm volatile("mov %0, %%cr3" :: "r"(value) : "memory");
}
static inline uint64_t readMsr(uint32_t msr) {
    uint32_t lo, hi;
    asm volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return (static_cast<uint64_t>(hi) << 32) | lo;
}
static inline void writeMsr(uint32_t msr, uint64_t value) {
    uint32_t lo = static_cast<uint32_t>(value & 0xFFFFFFFFu);
    uint32_t hi = static_cast<uint32_t>(value >> 32);
    asm volatile("wrmsr" :: "c"(msr), "a"(lo), "d"(hi));
}

static bool cpuSupportsNx() {
    uint32_t eax = 0x80000000u, ebx, ecx, edx;
    asm volatile("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    if (eax < 0x80000001u) return false;
    eax = 0x80000001u;
    asm volatile("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    return (edx & (1u << 20)) != 0;   // EDX[20] = NX/XD
}

static void hardenKernel64() {
    bool nx = cpuSupportsNx();
    uint64_t nxBit = nx ? PG_NX : 0ull;

    // NX bits in PTEs are reserved (and fault) unless EFER.NXE is set first.
    if (nx) {
        uint64_t efer = readMsr(0xC0000080u);
        writeMsr(0xC0000080u, efer | (1ull << 11)); // EFER.NXE
    }

    // Walk the live page tables down to the PD entry that maps [0, 2 MiB).
    uint64_t* pml4 = reinterpret_cast<uint64_t*>(readCr3() & ADDR_MASK);
    if (!(pml4[0] & PG_P)) goto unprotected;
    {
        uint64_t* pdpt = reinterpret_cast<uint64_t*>(pml4[0] & ADDR_MASK);
        if (!(pdpt[0] & PG_P) || (pdpt[0] & PG_PS)) goto unprotected; // 1 GiB page: don't split
        uint64_t* pd = reinterpret_cast<uint64_t*>(pdpt[0] & ADDR_MASK);
        if (!(pd[0] & PG_P)) goto unprotected;

        // The linker only 16-byte-aligns sections, so .text/.rodata/.data can
        // share a 4 KiB page. Make a page read-only ONLY when it lies entirely
        // inside .text or .rodata; any page that straddles writable data stays
        // writable (otherwise the first write to a .data global on a shared page
        // faults under CR0.WP). Keep a page executable if it holds any code byte.
        uintptr_t tS = gMemoryStatus.textStart, tE = gMemoryStatus.textEnd;
        uintptr_t rS = gMemoryStatus.rodataStart, rE = gMemoryStatus.rodataEnd;
        for (uint64_t i = 0; i < 512; i++) {
            uint64_t pa = i * 0x1000ull;
            uint64_t pe = pa + 0x1000ull;
            bool overlapsText = (pa < tE) && (pe > tS);
            bool fullyInText  = (pa >= tS) && (pe <= tE);
            bool fullyInRod   = (pa >= rS) && (pe <= rE);
            bool readOnly = fullyInText || fullyInRod;
            uint64_t flags = PG_P;
            if (!readOnly)     flags |= PG_RW;     // writable unless fully code/rodata
            if (!overlapsText) flags |= nxBit;     // no-execute unless it holds code
            kernelPt0[i] = pa | flags;
        }

        // Repoint PD[0] at the fresh 4 KiB table (clears the 2 MiB PS bit).
        pd[0] = (static_cast<uint64_t>(reinterpret_cast<uintptr_t>(kernelPt0)) & ADDR_MASK) | PG_P | PG_RW;

        writeCr0(readCr0() | (1ull << 16)); // CR0.WP: enforce read-only in ring 0
        writeCr3(readCr3());                // flush the TLB

        gMemoryStatus.pagingActive = true;
        gMemoryStatus.nxSupported = nx;
        gMemoryStatus.nxEnabled = nx;
        gMemoryStatus.writeProtectEnabled = true;
        gMemoryStatus.kernelWxProtected = true;
        Serial::writeString("[memory] x86_64 kernel mapped W^X (code RO, data NX), CR0.WP on\n");
        return;
    }
unprotected:
    gMemoryStatus.pagingActive = true;       // GRUB/loader map still active
    gMemoryStatus.nxSupported = nx;
    gMemoryStatus.nxEnabled = false;
    gMemoryStatus.writeProtectEnabled = false;
    gMemoryStatus.kernelWxProtected = false;
    Serial::writeString("[memory] x86_64 kernel page layout unexpected; left identity map intact\n");
}

#else
// ---------------------------------------------------------------------------
// 32-bit: install protected-mode paging with W^X.
//
// The whole 4 GiB space is identity-mapped with 4 MiB PSE pages (one 4 KiB page
// directory, ~negligible RAM) so every framebuffer / NIC MMIO address the
// kernel already used stays reachable. The first 4 MiB -- which holds the kernel
// (0x10000), its stack (0x90000) and the VGA buffer (0xB8000) -- is refined to
// 4 KiB pages so .text and .rodata can be made read-only and enforced with
// CR0.WP. (True no-execute needs PAE, which non-PAE 32-bit paging cannot express.)
// ---------------------------------------------------------------------------
static uint32_t pageDir[1024]  __attribute__((aligned(4096)));
static uint32_t pageTab0[1024] __attribute__((aligned(4096)));

static const uint32_t P32_P  = 1u << 0;
static const uint32_t P32_RW = 1u << 1;
static const uint32_t P32_PS = 1u << 7;

static inline uint32_t readCr0() {
    uint32_t v; asm volatile("mov %%cr0, %0" : "=r"(v)); return v;
}
static inline void writeCr0(uint32_t v) {
    asm volatile("mov %0, %%cr0" :: "r"(v) : "memory");
}
static inline void writeCr3(uint32_t v) {
    asm volatile("mov %0, %%cr3" :: "r"(v) : "memory");
}
static inline uint32_t readCr4() {
    uint32_t v; asm volatile("mov %%cr4, %0" : "=r"(v)); return v;
}
static inline void writeCr4(uint32_t v) {
    asm volatile("mov %0, %%cr4" :: "r"(v) : "memory");
}

static bool cpuSupportsPse() {
    uint32_t eax = 1u, ebx, ecx, edx;
    asm volatile("cpuid" : "+a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx));
    return (edx & (1u << 3)) != 0;   // EDX[3] = PSE (4 MiB pages)
}

static void installPaging32() {
    if (!cpuSupportsPse()) {
        gMemoryStatus.pagingActive = false;
        Serial::writeString("[memory] CPU lacks PSE; 32-bit paging not installed\n");
        return;
    }

    uintptr_t tS = gMemoryStatus.textStart, tE = gMemoryStatus.textEnd;
    uintptr_t rS = gMemoryStatus.rodataStart, rE = gMemoryStatus.rodataEnd;

    // Identity-map all 4 GiB with writable 4 MiB pages.
    for (uint32_t i = 0; i < 1024; i++) {
        pageDir[i] = (i * 0x400000u) | P32_P | P32_RW | P32_PS;
    }
    // Refine the first 4 MiB to 4 KiB pages. Mark a page read-only ONLY when it
    // lies entirely inside .text or .rodata; sections are just 16-byte aligned,
    // so a page shared with writable .data must stay writable or the first write
    // to a .data global faults under CR0.WP. (Non-PAE 32-bit has no NX bit.)
    for (uint32_t i = 0; i < 1024; i++) {
        uint32_t pa = i * 0x1000u;
        uint32_t pe = pa + 0x1000u;
        bool fullyInText = (pa >= tS) && (pe <= tE);
        bool fullyInRod  = (pa >= rS) && (pe <= rE);
        uint32_t flags = P32_P;
        if (!(fullyInText || fullyInRod)) flags |= P32_RW;
        pageTab0[i] = pa | flags;
    }
    pageDir[0] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(pageTab0)) | P32_P | P32_RW;

    writeCr3(static_cast<uint32_t>(reinterpret_cast<uintptr_t>(pageDir)));
    writeCr4(readCr4() | (1u << 4));                  // CR4.PSE before enabling paging
    writeCr0(readCr0() | (1u << 31) | (1u << 16));    // CR0.PG | CR0.WP

    gMemoryStatus.pagingActive = true;
    gMemoryStatus.writeProtectEnabled = true;
    gMemoryStatus.kernelWxProtected = true;   // code/rodata read-only
    gMemoryStatus.nxSupported = false;        // NX is unavailable without PAE
    gMemoryStatus.nxEnabled = false;
    Serial::writeString("[memory] 32-bit PSE paging on; .text/.rodata read-only, CR0.WP on\n");
}
#endif

void initKernelMemoryProtection() {
    gMemoryStatus.textStart = reinterpret_cast<uintptr_t>(&__text_start);
    gMemoryStatus.textEnd = reinterpret_cast<uintptr_t>(&__text_end);
    gMemoryStatus.rodataStart = reinterpret_cast<uintptr_t>(&__rodata_start);
    gMemoryStatus.rodataEnd = reinterpret_cast<uintptr_t>(&__rodata_end);
    gMemoryStatus.dataStart = reinterpret_cast<uintptr_t>(&__data_start);
    gMemoryStatus.dataEnd = reinterpret_cast<uintptr_t>(&__data_end);
    gMemoryStatus.bssStart = reinterpret_cast<uintptr_t>(&__bss_start);
    gMemoryStatus.bssEnd = reinterpret_cast<uintptr_t>(&__bss_end);

#ifdef __x86_64__
    hardenKernel64();
#else
    installPaging32();
#endif
    enableCr4Hardening();
}

// Cross-mode CR4 read/write helpers used below (64-bit only here; 32-bit
// leaves CR4 unchanged to avoid emulator-specific #GPs on synthetic CPUIDs).
#ifdef __x86_64__
static uint64_t readCr4Value() {
    uint64_t v;
    asm volatile("mov %%cr4, %0" : "=r"(v));
    return v;
}
static void writeCr4Value(uint64_t value) {
    asm volatile("mov %0, %%cr4" :: "r"(value) : "memory");
}
#endif
static bool cpuHasLeaf7Bit(bool fromEcx, uint32_t bit) {
    uint32_t eax = 7u, ecx = 0u, ebx = 0u, edx = 0u;
    asm volatile("cpuid" : "+a"(eax), "=b"(ebx), "+c"(ecx), "=d"(edx));
    uint32_t reg = fromEcx ? ecx : ebx;
    return (reg & (1u << bit)) != 0;
}

void enableCr4Hardening() {
    bool smep = cpuHasLeaf7Bit(false, 7);   // EBX[7]
    bool smap = cpuHasLeaf7Bit(false, 20);  // EBX[20]
    bool umip = cpuHasLeaf7Bit(true, 2);    // ECX[2]

    gMemoryStatus.smepSupported = smep;
    gMemoryStatus.smapSupported = smap;
    gMemoryStatus.umipSupported = umip;

#ifdef __x86_64__
    uint64_t cr4 = readCr4Value();
    uint64_t mask = 0;
    if (smep) { mask |= (1ull << 20); gMemoryStatus.smepEnabled = true; }
    if (smap) { mask |= (1ull << 21); gMemoryStatus.smapEnabled = true; }
    if (umip) { mask |= (1ull << 11); gMemoryStatus.umipEnabled = true; }
    if (mask && (cr4 & mask) != mask) {
        writeCr4Value(cr4 | mask);
        Serial::writeString("[memory] CR4 hardening on (SMEP/SMAP/UMIP)\n");
    }
#else
    // 32-bit PSE paging cannot express NX and several emulators report CR4
    // bits in CPUID that still #GP when written; leave CR4 unchanged here.
    (void)smep; (void)smap; (void)umip;
#endif
}

void rearmKernelMemoryProtection() {
#ifdef __x86_64__
    writeCr0(readCr0() | (1ull << 16)); // CR0.WP
#else
    writeCr0(readCr0() | (1u << 16));   // CR0.WP
#endif
    enableCr4Hardening();
}

const KernelMemoryStatus& getKernelMemoryStatus() {
    return gMemoryStatus;
}
