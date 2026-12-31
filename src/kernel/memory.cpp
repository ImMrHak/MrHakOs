#include <memory.hpp>
#include <heap.hpp>
#include <serial.hpp>
#include <string.hpp>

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

// Make page attribute 1 (the write-through bit alone) mean "write combining":
// writes to the screen are gathered into bursts, which makes it many times
// faster than uncached memory.
static bool writeCombining() {
    uint32_t a = 1, b, c, d;
    asm volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
    if (!(d & 1u << 16)) return false;
    asm volatile("wbinvd" ::: "memory");
    asm volatile("rdmsr" : "=a"(a), "=d"(d) : "c"(0x277));
    asm volatile("wrmsr" :: "c"(0x277), "a"((a & ~0xFF00u) | 0x0100u), "d"(d));
    asm volatile("wbinvd" ::: "memory");
    return true;
}

#ifdef __x86_64__
// ---------------------------------------------------------------------------
// 64-bit: tighten the kernel's own mapping to W^X in place.
//
// The boot loaders map memory one to one with 2 MiB pages. The two that hold the
// kernel (1 to 3 MiB) are split into 4 KiB pages with their own permissions: code
// read-only and executable, constants read-only, everything else writable; only
// code can run. Every other mapping keeps its place.
// ---------------------------------------------------------------------------
static uint64_t kernelPt[1536] __attribute__((aligned(4096)));

// The BIOS boot sector builds only a few table entries and
// leaves the rest of those tables uninitialized. PCI devices with memory-mapped
// registers (e1000, Wi-Fi) sit near 4 GiB, so on that path the kernel switches
// to its own clean tables covering the whole 32-bit address space.
static uint64_t kernelPml4[512] __attribute__((aligned(4096)));
static uint64_t kernelPdpt[512] __attribute__((aligned(4096)));
static uint64_t kernelPd[4][512] __attribute__((aligned(4096)));
static const uint64_t BIOS_LOADER_PML4 = 0x90000;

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

    if ((readCr3() & ADDR_MASK) == BIOS_LOADER_PML4) {
        for (uint64_t g = 0; g < 4; g++) {
            for (uint64_t d = 0; d < 512; d++)
                kernelPd[g][d] = (g << 30) | (d << 21) | PG_P | PG_RW | PG_PS;
            kernelPdpt[g] = reinterpret_cast<uintptr_t>(kernelPd[g]) | PG_P | PG_RW;
        }
        kernelPml4[0] = reinterpret_cast<uintptr_t>(kernelPdpt) | PG_P | PG_RW;
        writeCr3(reinterpret_cast<uintptr_t>(kernelPml4));
    }

    // Walk the live page tables down to the PD entries that map the first 6 MiB.
    uint64_t* pml4 = reinterpret_cast<uint64_t*>(readCr3() & ADDR_MASK);
    if (!(pml4[0] & PG_P)) goto unprotected;
    {
        uint64_t* pdpt = reinterpret_cast<uint64_t*>(pml4[0] & ADDR_MASK);
        if (!(pdpt[0] & PG_P) || (pdpt[0] & PG_PS)) goto unprotected; // 1 GiB page: don't split
        uint64_t* pd = reinterpret_cast<uint64_t*>(pdpt[0] & ADDR_MASK);
        if (!(pd[0] & PG_P) || !(pd[1] & PG_P) || !(pd[2] & PG_P)) goto unprotected;

        // The linker only 16-byte-aligns sections, so .text/.rodata/.data can
        // share a 4 KiB page. Make a page read-only ONLY when it lies entirely
        // inside .text or .rodata; any page that straddles writable data stays
        // writable (otherwise the first write to a .data global on a shared page
        // faults under CR0.WP). Keep a page executable if it holds any code byte.
        uintptr_t tS = gMemoryStatus.textStart, tE = gMemoryStatus.textEnd;
        uintptr_t rS = gMemoryStatus.rodataStart, rE = gMemoryStatus.rodataEnd;
        for (uint64_t i = 0; i < 1536; i++) {
            uint64_t pa = i * 0x1000ull;
            uint64_t pe = pa + 0x1000ull;
            bool overlapsText = (pa < tE) && (pe > tS);
            bool fullyInText  = (pa >= tS) && (pe <= tE);
            bool fullyInRod   = (pa >= rS) && (pe <= rE);
            bool readOnly = fullyInText || fullyInRod;
            uint64_t flags = PG_P;
            if (!readOnly)     flags |= PG_RW;     // writable unless fully code/rodata
            if (!overlapsText) flags |= nxBit;     // no-execute unless it holds code
            kernelPt[i] = pa | flags;
        }

        // Point the first three entries at the fresh tables.
        for (int i = 0; i < 3; i++) pd[i] = reinterpret_cast<uintptr_t>(kernelPt + i * 512) | PG_P | PG_RW;

        // The GRUB bootstrap maps 16 GiB with huge pages. The kernel only ever
        // executes from the first 6 MiB, so nothing else needs to be executable.
        for (int g = 0; nx && g < 512; g++) {
            if (!(pdpt[g] & PG_P)) continue;
            if (pdpt[g] & PG_PS) { pdpt[g] |= PG_NX; continue; }
            uint64_t* dir = reinterpret_cast<uint64_t*>(pdpt[g] & ADDR_MASK);
            for (int d = (g == 0) ? 3 : 0; d < 512; d++)
                if (dir[d] & PG_P) dir[d] |= PG_NX;
        }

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

static bool mapPages(uint64_t physical, uint64_t size, uint64_t flags, bool replace) {
    auto table = [](uint64_t& entry) -> uint64_t* { // the next level, made if missing
        if (!(entry & PG_P)) {
            uintptr_t raw = reinterpret_cast<uintptr_t>(kmalloc(8192));
            if (!raw) return nullptr;
            raw = (raw + 4095) & ~static_cast<uintptr_t>(4095);
            memset(reinterpret_cast<void*>(raw), 0, 4096);
            entry = raw | PG_P | PG_RW;
        }
        return entry & PG_PS ? nullptr : reinterpret_cast<uint64_t*>(entry & ADDR_MASK);
    };
    if (physical + size > 1ull << 47) return false;
    for (uint64_t at = physical & ~0x1FFFFFull; at < physical + size; at += 0x200000) {
        uint64_t* pdpt = table(reinterpret_cast<uint64_t*>(readCr3() & ADDR_MASK)[at >> 39 & 511]);
        uint64_t* pd = pdpt ? table(pdpt[at >> 30 & 511]) : nullptr;
        if (!pd) return false;
        uint64_t& entry = pd[at >> 21 & 511];
        if (replace || !(entry & PG_P)) entry = at | PG_P | PG_RW | PG_PS | flags | (gMemoryStatus.nxEnabled ? PG_NX : 0);
    }
    writeCr3(readCr3());
    return true;
}
uintptr_t mapDevice(uint64_t physical, uint32_t size) {
    if (physical + size <= 1ull << 32) return static_cast<uintptr_t>(physical);
    return mapPages(physical, size, 0x18, true) ? physical : 0; // uncached
}
bool mapRam(uint64_t from, uint64_t to) { return mapPages(from, to - from, 0, false); }
uintptr_t mapScreen(uint64_t physical, uint32_t size) {
    return mapPages(physical, size, writeCombining() ? 8 : 0x18, true) ? physical : 0;
}

#else
// ---------------------------------------------------------------------------
// 32-bit: install protected-mode paging with W^X.
//
// The whole 4 GiB space is identity-mapped with 4 MiB PSE pages (one 4 KiB page
// directory, ~negligible RAM) so every framebuffer / NIC MMIO address the
// kernel already used stays reachable. The first 4 MiB -- which holds the kernel
// (1 MiB) and the VGA buffer (0xB8000) -- is refined to
// 4 KiB pages so .text and .rodata can be made read-only and enforced with
// CR0.WP. (True no-execute needs PAE, which non-PAE 32-bit paging cannot express.)
// ---------------------------------------------------------------------------
static uint32_t pageDir[1024]  __attribute__((aligned(4096)));
static uint32_t pageTab0[2048] __attribute__((aligned(4096)));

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
    // Refine the first 8 MiB to 4 KiB pages. Mark a page read-only ONLY when it
    // lies entirely inside .text or .rodata; sections are just 16-byte aligned,
    // so a page shared with writable .data must stay writable or the first write
    // to a .data global faults under CR0.WP. (Non-PAE 32-bit has no NX bit.)
    for (uint32_t i = 0; i < 2048; i++) {
        uint32_t pa = i * 0x1000u;
        uint32_t pe = pa + 0x1000u;
        bool fullyInText = (pa >= tS) && (pe <= tE);
        bool fullyInRod  = (pa >= rS) && (pe <= rE);
        uint32_t flags = P32_P;
        if (!(fullyInText || fullyInRod)) flags |= P32_RW;
        pageTab0[i] = pa | flags;
    }
    for (uint32_t i = 0; i < 2; i++) pageDir[i] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(pageTab0 + i * 1024)) | P32_P | P32_RW;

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

// Look up the live 4 KiB entry for an address in the first 6 MiB,
// starting from CR3 rather than from our own table pointers.
#ifdef __x86_64__
typedef uint64_t PageEntry;
static PageEntry* livePte(uintptr_t addr) {
    if (addr >= 0x600000u) return nullptr;
    uint64_t* t = reinterpret_cast<uint64_t*>(readCr3() & ADDR_MASK);
    for (int level = 0; level < 3; level++) {      // PML4, PDPT, PD
        uint64_t e = t[level == 2 ? addr >> 21 : 0];
        if (!(e & PG_P) || (level > 0 && (e & PG_PS))) return nullptr;
        t = reinterpret_cast<uint64_t*>(e & ADDR_MASK);
    }
    return &t[addr >> 12 & 511];
}
static bool wpActive() { return (readCr0() >> 16) & 1u; }
static bool nxActive() { return cpuSupportsNx() && ((readMsr(0xC0000080u) >> 11) & 1u); }
static bool pteNx(PageEntry e) { return (e >> 63) != 0; }
static void flushTlb() { writeCr3(readCr3()); }
#else
typedef uint32_t PageEntry;
static uint32_t readCr3() {
    uint32_t v; asm volatile("mov %%cr3, %0" : "=r"(v)); return v;
}
static PageEntry* livePte(uintptr_t addr) {
    if (addr >= 0x600000u || !(readCr0() >> 31)) return nullptr;
    uint32_t pde = reinterpret_cast<uint32_t*>(readCr3() & ~0xFFFu)[addr >> 22];
    if (!(pde & P32_P) || (pde & P32_PS)) return nullptr;
    return reinterpret_cast<uint32_t*>(pde & ~0xFFFu) + (addr >> 12 & 1023);
}
static bool wpActive() { return (readCr0() >> 16) & 1u; }
static bool nxActive() { return false; }
static bool pteNx(PageEntry) { return false; }
static void flushTlb() { writeCr3(readCr3()); }
#endif

bool verifyKernelWx() {
    const KernelMemoryStatus& m = gMemoryStatus;
    if (!wpActive()) return false;
    bool nx = nxActive();
    uintptr_t limit = m.bssEnd;
    for (uintptr_t a = 0; a < limit; a += 0x1000u) {
        PageEntry* p = livePte(a);
        if (!p || !(*p & 1u)) return false;
        bool writable = (*p & 2u) != 0;
        bool code = a + 0x1000u > m.textStart && a < m.textEnd;
        bool ro   = a + 0x1000u > m.rodataStart && a < m.rodataEnd;
        if ((code || ro) && writable) return false;
        if (nx && writable && !pteNx(*p)) return false;
        if (nx && !code && !pteNx(*p)) return false;
        if (code && pteNx(*p)) return false;
    }
    return true;
}

bool sealKernelPages(uintptr_t start, uintptr_t end) {
    if ((start | end) & 0xFFFu) return false;
    for (uintptr_t a = start; a < end; a += 0x1000u) {
        PageEntry* p = livePte(a);
        if (!p) return false;
        *p &= ~static_cast<PageEntry>(2u);
    }
    flushTlb();
    return wpActive();
}

void markIdtSealed() { gMemoryStatus.idtSealed = true; }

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
    Serial::writeString(verifyKernelWx()
        ? "[memory] W^X verified against live page tables\n"
        : "[memory] WARNING: W^X verification FAILED\n");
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

#ifndef __x86_64__
uintptr_t mapDevice(uint64_t physical, uint32_t size) { return physical + size <= 1ull << 32 ? static_cast<uintptr_t>(physical) : 0; }
uintptr_t mapScreen(uint64_t physical, uint32_t size) {
    if (physical + size > 1ull << 32) return 0;
    if (gMemoryStatus.pagingActive && writeCombining()) {
        for (uint32_t i = static_cast<uint32_t>(physical >> 22); i <= static_cast<uint32_t>((physical + size - 1) >> 22); i++) if (i) pageDir[i] |= 8;
        flushTlb();
    }
    return static_cast<uintptr_t>(physical);
}
#endif

const KernelMemoryStatus& getKernelMemoryStatus() {
    return gMemoryStatus;
}
