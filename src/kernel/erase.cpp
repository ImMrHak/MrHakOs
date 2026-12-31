#include <erase.hpp>
#include <cores.hpp>
#include <acpi.hpp>
#include <crypto.hpp>
#include <draw.hpp>
#include <interrupts.hpp>
#include <io.hpp>
#include <kernel.hpp>
#include <memory.hpp>
#include <pci.hpp>
#include <string.hpp>
#include <ui.hpp>
#include <vga.hpp>

extern Vga* g_screen;                   // kernel.cpp

// Whoever overwrites all memory must not stand on it. So the last steps run on
// g_room: a stack, page tables and a few numbers, never used for anything else.
// Only that and the kernel's code and constants stay, which are the same at every
// start and hold nothing of the user. From lastSteps() on, no other variable may
// be touched and no interrupt may come.

static const uint64_t GIB = 1ull << 30;
struct Room {
#ifdef __x86_64__
    // Below 4 GiB every address is itself. Everything above is seen through a
    // window of 1 GiB that moves; the screen has two GiB of its own.
    uint64_t pml4[512], pdpt[512], low[4][512], window[512], glass[2][512];
#else
    uint32_t pages[1024];
#endif
    uint8_t stack[16384];
    RamSpan span[SPANS];
    int spans;
    RamSpan keep[2];
    AcpiPlan plan;
    Glass glassAt;                      // address as this room sees it
    int barX, barY, barW, barH, drawn;
    uint64_t total, done;
    uintptr_t seed[4];
    bool off, straight;                 // straight: writes that pass the caches by
};
static union { Room at; uint8_t whole[(sizeof(Room) + 4095) & ~static_cast<size_t>(4095)]; } g_room __attribute__((aligned(4096)));

#ifdef __x86_64__
static const uint64_t WINDOW = 4 * GIB, GLASS = 6 * GIB;
static const uint64_t PAGE_ON = 3, BIG = 0x80, GATHER = 8; // GATHER: as memory.cpp maps the screen
static void look(uint64_t* table, uint64_t from, uint64_t flags) { for (uint64_t i = 0; i < 512; i++) table[i] = (from + (i << 21)) | PAGE_ON | BIG | flags; }
static void useTables(Room& r) { asm volatile("mov %0, %%cr3" :: "r"(reinterpret_cast<uintptr_t>(r.pml4)) : "memory"); }
static void makeTables(Room& r) {
    auto entry = [](uint64_t* t) { return reinterpret_cast<uintptr_t>(t) | PAGE_ON; };
    r.pml4[0] = entry(r.pdpt);
    for (uint64_t g = 0; g < 4; g++) { look(r.low[g], g * GIB, 0); r.pdpt[g] = entry(r.low[g]); }
    look(r.window, 0, 0);
    r.pdpt[WINDOW / GIB] = entry(r.window);
    if (!r.glassAt.base) return;
    uint64_t at = r.glassAt.base, end = at + static_cast<uint64_t>(r.glassAt.pitch) * r.glassAt.height;
    if (end <= 4 * GIB) { for (uint64_t a = at >> 21; a <= (end - 1) >> 21; a++) r.low[a >> 9][a & 511] |= GATHER; return; }
    for (uint64_t g = 0; g < 2; g++) { look(r.glass[g], (at & ~(GIB - 1)) + g * GIB, GATHER); r.pdpt[GLASS / GIB + g] = entry(r.glass[g]); }
    r.glassAt.base = static_cast<uintptr_t>(GLASS + (at & (GIB - 1)));
}
#else
static void useTables(Room& r) {
    uint32_t cr0;
    asm volatile("mov %%cr0, %0" : "=r"(cr0));
    if (cr0 >> 31) asm volatile("mov %0, %%cr3" :: "r"(r.pages) : "memory"); // no paging: every address is itself anyway
}
static void makeTables(Room& r) {
    for (uint32_t i = 0; i < 1024; i++) r.pages[i] = i << 22 | 0x83;
    if (r.glassAt.base) for (uint32_t i = r.glassAt.base >> 22; i <= (r.glassAt.base + r.glassAt.pitch * r.glassAt.height - 1) >> 22; i++) r.pages[i] |= 8;
}
#endif

static void showProgress(Room& r) {
    const Glass& g = r.glassAt;
    if (!g.base) return;
    int full = static_cast<int>((r.done >> 12) * static_cast<uint32_t>(r.barW) / (r.total >> 12));
    for (; r.drawn < full && r.drawn < r.barW; r.drawn++)
        for (int y = 0; y < r.barH; y++) {
            volatile uint8_t* p = reinterpret_cast<volatile uint8_t*>(g.base) + static_cast<uint32_t>(r.barY + y) * g.pitch + static_cast<uint32_t>(r.barX + r.drawn) * g.bytes;
            for (int i = 0; i < g.bytes; i++) p[i] = static_cast<uint8_t>(g.colour >> (i * 8));
        }
}
// xoshiro256+ and xoshiro128+ by Blackman and Vigna, from a random start.
static void scramble(Room& r, uintptr_t from, uintptr_t to) {
    uintptr_t a = r.seed[0], b = r.seed[1], c = r.seed[2], d = r.seed[3];
    static const int SHIFT = sizeof(uintptr_t) == 8 ? 17 : 9, TURN = sizeof(uintptr_t) == 8 ? 45 : 11, BITS = sizeof(uintptr_t) * 8;
    bool straight = r.straight;
    for (uintptr_t* p = reinterpret_cast<uintptr_t*>(from); p != reinterpret_cast<uintptr_t*>(to); p++) {
        uintptr_t value = a + d, t = b << SHIFT;
        c ^= a; d ^= b; b ^= c; a ^= d; c ^= t;
        d = d << TURN | d >> (BITS - TURN);
        if (straight) asm volatile("movnti %1, %0" : "=m"(*p) : "r"(value));
        else *const_cast<volatile uintptr_t*>(p) = value;
    }
    r.seed[0] = a; r.seed[1] = b; r.seed[2] = c; r.seed[3] = d;
}
static void overwrite(Room& r, uint64_t from, uint64_t to) {
    for (const RamSpan& k : r.keep) {
        if (from >= k.to || to <= k.from) continue;
        if (from < k.from) overwrite(r, from, k.from);
        if (to > k.to) overwrite(r, k.to, to);
        return;
    }
    while (from < to) {
        uint64_t end = (from | 0x3FFFFF) + 1; // 4 MiB at a time, never across a GiB
        if (end > to) end = to;
        uint64_t at = from;
#ifdef __x86_64__
        if (from >= 4 * GIB) {
            uint64_t gib = from & ~(GIB - 1);
            if ((r.window[0] & ~0xFFFull) != gib) { look(r.window, gib, 0); useTables(r); }
            at = WINDOW + (from & (GIB - 1));
        }
#endif
        scramble(r, static_cast<uintptr_t>(at), static_cast<uintptr_t>(at + (end - from)));
        r.done += end - from;
        from = end;
        showProgress(r);
    }
}
extern "C" void lastSteps() __attribute__((noreturn, used));
extern "C" void lastSteps() {
    Room& r = g_room.at;
    useTables(r);
    for (int i = 0; i < r.spans; i++) overwrite(r, r.span[i].from, r.span[i].to);
    asm volatile("wbinvd" ::: "memory"); // the caches too
    if (!r.off) resetComputer(r.plan);
    acpiPowerOff(r.plan);
    // Virtual machines without ACPI tables.
    outw(0x604, 0x2000);
    outw(0xB004, 0x2000);
    outw(0x4004, 0x3400);
    for (;;) asm volatile("cli\n hlt" ::: "memory");
}

// Network, USB, sound and disks may still be writing into memory by themselves.
static void stopDevices() {
    for (int bus = 0; bus < 256; bus++) for (uint8_t dev = 0; dev < 32; dev++) for (uint8_t fn = 0; fn < 8; fn++) {
        uint8_t b = static_cast<uint8_t>(bus);
        if (Pci::readConfig16(b, dev, fn, 0) == 0xFFFF) { if (!fn) break; continue; }
        uint8_t kind = Pci::readConfig8(b, dev, fn, 0x0B);
        uint16_t command = Pci::readConfig16(b, dev, fn, 4);
        if (kind != 6 && kind != 3 && command & 4) Pci::writeConfig32(b, dev, fn, 4, static_cast<uint16_t>(command & ~4)); // not bridges, not the screen
        if (!fn && !(Pci::readConfig8(b, dev, 0, 0x0E) & 0x80)) break; // it has only one function
    }
    for (int i = 0; i < 20000; i++) io_wait(); // what was on its way arrives
}
static void lastPicture(Room& r) {
    static const char HINT[] = "Erasing memory. If the computer stays on after this, hold the power button.";
    const char* title = r.off ? "Switching off" : "Restarting";
    Vga* s = g_screen;
    r.glassAt = s->glass(0x63BC93);
    if (!s->graphical()) { // text mode: 80 x 25 letters
        volatile uint16_t* t = reinterpret_cast<volatile uint16_t*>(0xB8000);
        for (int i = 0; i < 16384; i++) t[i] = 0x0720;
        for (int i = 0; HINT[i] && r.off; i++) t[i] = static_cast<uint16_t>(0x0700 | HINT[i]);
        return;
    }
    int w = static_cast<int>(s->pixelWidth()), h = static_cast<int>(s->pixelHeight());
    s->pointerOn = false;
    s->setCanvas(nullptr);
    s->setClip({0, 0, w, h});
    s->fill(0, 0, w, h, C_DARK);
    if (!ui::V) ui::uiStart(s);
    int f = ui::F, middle = h * 42 / 100;
    ui::logo(w / 2, middle, f * 5, 0x63BC93);
    ui::center(title, w / 2, middle + f * 5, 0xDBDCDA);
    ui::center(r.off ? HINT : "Erasing memory", w / 2, middle + f * 9, 0x9A9E9F);
    r.barW = f * 16; r.barH = ui::U * 4;
    r.barX = (w - r.barW) / 2; r.barY = middle + f * 13 / 2;
    s->fill(r.barX, r.barY, r.barW, r.barH, 0x333638);
}
void eraseMemory(bool off) {
    asm volatile("cli" ::: "memory");
    coresStop();
    Room& r = g_room.at;
    r.off = off;
    lastPicture(r);
    acpiPlan(r.plan);
    stopDevices();
    rng_bytes(reinterpret_cast<uint8_t*>(r.seed), sizeof(r.seed));
    r.seed[0] |= 1;
    uint32_t a = 1, b, c, d;
    asm volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
    r.straight = d & 1u << 26;          // SSE2 has movnti
    const KernelMemoryStatus& k = getKernelMemoryStatus();
    r.keep[0] = {k.textStart, k.rodataEnd};
    r.keep[1] = {reinterpret_cast<uintptr_t>(&g_room), reinterpret_cast<uintptr_t>(&g_room) + sizeof(g_room)};
    r.spans = ramSpans(r.span);
    r.total = 4096;
    for (int i = 0; i < r.spans; i++) r.total += r.span[i].to - r.span[i].from;
    makeTables(r);
    // No interrupt table either: a fault now restarts the computer.
    static const struct __attribute__((packed)) { uint16_t size; uintptr_t at; } NONE = {0, 0};
    asm volatile("lidt %0" :: "m"(NONE));
#ifdef __x86_64__
    asm volatile("mov %0, %%rsp\n xor %%ebp, %%ebp\n call lastSteps" :: "r"(r.stack + sizeof(r.stack)) : "memory");
#else
    asm volatile("mov %0, %%esp\n xor %%ebp, %%ebp\n call lastSteps" :: "r"(r.stack + sizeof(r.stack)) : "memory");
#endif
    __builtin_unreachable();
}
