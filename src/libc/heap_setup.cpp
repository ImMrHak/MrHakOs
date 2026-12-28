#include <heap.hpp>
#include <erase.hpp>
#include <io.hpp>
#include <memory.hpp>
#include <serial.hpp>

// The heap starts at 16 MiB: above the kernel, the GRUB loader, the Multiboot
// info copy, the old ISA hole and the areas UEFI firmware keeps below 16 MiB.
static const uint64_t HEAP_BASE = 16u << 20;
static const uint64_t HEAP_TOP = 0xF0000000u; // devices live above this

static uint8_t cmos(uint8_t reg) {
    outb(0x70, reg);
    return inb(0x71);
}

// True if the megabyte at `at` is working RAM. Contents are restored.
static bool isRam(uintptr_t at) {
    volatile uint32_t* p = reinterpret_cast<volatile uint32_t*>(at + 0xFFFF0);
    uint32_t old = p[0], next = p[1];
    p[0] = 0x5AA55AA5u; p[1] = 0xA55AA55Au;
    asm volatile("wbinvd" ::: "memory");
    bool ok = p[0] == 0x5AA55AA5u && p[1] == 0xA55AA55Au;
    p[0] = ~0x5AA55AA5u; p[1] = 0;
    asm volatile("wbinvd" ::: "memory");
    ok = ok && p[0] == ~0x5AA55AA5u && p[1] == 0;
    p[0] = old; p[1] = next;
    return ok;
}

struct Piece { uint64_t from, to; };
static const int PIECES = 128;
static Piece g_pieces[PIECES];

// All of the usable memory, for eraseMemory: kept in order, pieces that touch are one.
static RamSpan g_spans[SPANS];
static int g_spanCount = 0;
static void addSpan(uint64_t from, uint64_t to) {
    from = (from + 4095) & ~4095ull;
    to &= ~4095ull;
    if (from < 4096) from = 4096;       // the BIOS keeps its own notes there
    if (sizeof(void*) == 4 && to > 0xFFFFF000u) to = 0xFFFFF000u;
    if (from >= to) return;
    int at = 0;
    while (at < g_spanCount && g_spans[at].to < from) at++;
    int end = at;
    for (; end < g_spanCount && g_spans[end].from <= to; end++) {
        if (g_spans[end].from < from) from = g_spans[end].from;
        if (g_spans[end].to > to) to = g_spans[end].to;
    }
    if (end == at) {
        if (g_spanCount == SPANS) return;
        for (int i = g_spanCount++; i > at; i--) g_spans[i] = g_spans[i - 1];
    } else {
        for (int i = end; i < g_spanCount; i++) g_spans[at + 1 + i - end] = g_spans[i];
        g_spanCount -= end - at - 1;
    }
    g_spans[at] = {from, to};
}
int ramSpans(RamSpan* out) {
    for (int i = 0; i < g_spanCount; i++) out[i] = g_spans[i];
    return g_spanCount;
}

uint32_t heapSetup(uintptr_t mbi) {
    // The kernel's own variables, in case the list below leaves them out.
    addSpan(getKernelMemoryStatus().rodataEnd, getKernelMemoryStatus().bssEnd + 4095);
    uint64_t start = 0, end = 0, totalKiB = 0, base = HEAP_BASE;
#ifdef __x86_64__
    // The GRUB loader holds the page tables and the Wi-Fi firmware, and can reach higher.
    const uint32_t* loader = reinterpret_cast<const uint32_t*>(static_cast<uintptr_t>(0x4FFFF0));
    if (mbi && loader[0] == 0x4B505746 && loader[2] > base && loader[2] < 256u << 20) base = (loader[2] + 0xFFFFu) & ~0xFFFFu;
#endif
    int count = 0;
    if (mbi) {
        uint8_t* p = reinterpret_cast<uint8_t*>(mbi);
        uint8_t* stop = p + *reinterpret_cast<uint32_t*>(p);
        for (p += 8; p + 8 <= stop;) {
            uint32_t type = *reinterpret_cast<uint32_t*>(p), size = *reinterpret_cast<uint32_t*>(p + 4);
            if (type == 0 || size < 8) break;
            if (type == 6) { // memory map
                uint32_t step = *reinterpret_cast<uint32_t*>(p + 8);
                for (uint8_t* e = p + 16; step >= 20 && e + step <= p + size; e += step) {
                    uint64_t a = *reinterpret_cast<uint64_t*>(e), n = *reinterpret_cast<uint64_t*>(e + 8);
                    if (*reinterpret_cast<uint32_t*>(e + 16) != 1) continue; // not usable RAM
                    totalKiB += n >> 10;
                    uint64_t b = a + n;
                    addSpan(a, b);
                    if (a < base) a = base;
                    if (a < 1ull << 32 && b > HEAP_TOP) b = HEAP_TOP;
                    if (b <= a) continue;
                    // Kept in order; pieces that touch become one.
                    int at = count;
                    while (at && g_pieces[at - 1].from > a) at--;
                    if (at && g_pieces[at - 1].to >= a) { if (b > g_pieces[at - 1].to) g_pieces[at - 1].to = b; at--; }
                    else {
                        if (count == PIECES) continue;
                        for (int i = count++; i > at; i--) g_pieces[i] = g_pieces[i - 1];
                        g_pieces[at] = {a, b};
                    }
                    while (at + 1 < count && g_pieces[at].to >= g_pieces[at + 1].from) {
                        if (g_pieces[at + 1].to > g_pieces[at].to) g_pieces[at].to = g_pieces[at + 1].to;
                        count--;
                        for (int i = at + 1; i < count; i++) g_pieces[i] = g_pieces[i + 1];
                    }
                }
            }
            p += (size + 7) & ~7u;
        }
    } else {
        // CMOS 0x34/0x35: memory above 16 MiB in 64 KiB units.
        uint64_t above = (static_cast<uint64_t>(cmos(0x35)) << 8 | cmos(0x34)) << 16;
        start = HEAP_BASE;
        end = HEAP_BASE + above;
        if (above == 0) end = 64u << 20;
        totalKiB = end >> 10;
        end -= 2u << 20; // firmware tables usually sit at the very top
    }
    if (mbi) { // the firmware's own list is exact
        // Below 4 GiB first, as the page tables for the rest come from there. The
        // largest first: big buffers find room there at once.
        for (int high = 0; high < 2;) {
            Piece* best = nullptr;
            for (int i = 0; i < count; i++) if ((g_pieces[i].from >> 32 != 0) == (high != 0)) if (!best || g_pieces[i].to - g_pieces[i].from > best->to - best->from) best = &g_pieces[i];
            if (!best || best->to - best->from < 1u << 20) { high++; continue; }
            if (!start) start = best->from;
#ifdef __x86_64__
            if (!high || mapRam(best->from, best->to))
#else
            if (!high)
#endif
                heapInit(high, static_cast<uintptr_t>(best->from), static_cast<uintptr_t>(best->to));
            best->to = best->from;
        }
    } else {
        // The CMOS size is a claim: stop at the first piece that holds no data.
        if (end > HEAP_TOP) end = HEAP_TOP;
        uint64_t good = start;
        while (good + 0x800000 <= end && isRam(static_cast<uintptr_t>(good)) && isRam(static_cast<uintptr_t>(good + 0x700000))) good += 0x800000;
        while (good + 0x100000 <= end && isRam(static_cast<uintptr_t>(good))) good += 0x100000;
        heapInit(false, static_cast<uintptr_t>(start), static_cast<uintptr_t>(good));
        uint32_t low = static_cast<uint32_t>(*reinterpret_cast<volatile uint16_t*>(static_cast<uintptr_t>(0x413))) << 10; // the BIOS counts what is free below 640 KiB
        if (low >= 0x80000 && low <= 0xA0000) addSpan(0x1000, low);
        addSpan(0x100000, good);
    }
    Serial::writeString(heapStats().total ? "[memory] kernel heap ready at 0x" : "[memory] WARNING: no RAM found for the heap at 0x");
    Serial::writeHex32(static_cast<uint32_t>(start));
    Serial::writeString(", KiB: 0x");
    Serial::writeHex32(static_cast<uint32_t>(heapStats().total >> 10));
    Serial::writeString("\n");
    return static_cast<uint32_t>(totalKiB);
}
