#include <gpu.hpp>
#include <heap.hpp>
#include <interrupts.hpp>
#include <memory.hpp>
#include <pci.hpp>
#include <serial.hpp>
#include <string.hpp>
#include <text.hpp>

// The driver is for the graphics built into Intel processors from 2014 to 2020 (generations
// 8 and 9), after Intel's public manuals ("Programmer's Reference Manual", volumes 2, 5
// and 6). It uses one of their engines, the blitter, which copies rectangles. The engine reads
// commands from a ring in memory; it sees memory through a table of its own, the GTT, in
// which the firmware has entered the screen at the start. No firmware file is needed.
//
// Cards of AMD and NVIDIA need signed programs of their makers for that; for them, and for
// everything unknown, the processor draws (motion.cpp).

static GpuCard g_cards[4];
static int g_count = 0;
static const char* g_state = "not looked at yet";

static const uint32_t RING = 0x22000;   // registers of the blitter
static const uint32_t TAIL = RING + 0x30, HEAD = RING + 0x34, START = RING + 0x38, CTL = RING + 0x3C, MODE = RING + 0x29C, RESET = RING + 0xD0;
static const uint32_t WAKE = 0xA188, AWAKE = 0x130044, ENGINE_RESET = 0x941C;
static const uint32_t RING_BYTES = 16384;
// Where things are put in the address space of the card, behind what the firmware uses.
static const uint32_t AT_RING = 0x1C000000, AT_NOTE = 0x1C010000, AT_PICTURES = 0x20000000, SLOT = 0x04000000;
static const int SLOTS = 4;

static struct {
    volatile uint32_t* regs;
    volatile uint64_t* table;
    uint32_t* ring;
    volatile uint32_t* note;            // the card writes the number of the last finished copy here
    uint32_t tail, asked, screenAt, pitch, width, height, unit; // unit: the length of lines is counted in so many bytes
    bool on, awake, flushes;            // flushes: the card does not see what is still in the caches of the processor
    struct { uintptr_t from, to; } slot[SLOTS]; // memory that is entered in the table
    int next;
} g;

static uint32_t reg(uint32_t at) { return g.regs[at / 4]; }
static void set(uint32_t at, uint32_t v) { g.regs[at / 4] = v; }
static void bitOn(uint32_t at, uint32_t bits) { set(at, bits << 16 | bits); }   // registers whose upper half says what changes
static void bitOff(uint32_t at, uint32_t bits) { set(at, bits << 16); }
static void pushOut(const volatile void* p, size_t n) {
    uintptr_t at = reinterpret_cast<uintptr_t>(p) & ~static_cast<uintptr_t>(63), end = reinterpret_cast<uintptr_t>(p) + n;
    for (; at < end; at += 64) asm volatile("clflush (%0)" :: "r"(at) : "memory");
    asm volatile("mfence" ::: "memory");
}
template <class Ready> static bool within(uint32_t ms, Ready ready) {
    for (uint32_t start = timerMillis(); !ready();) { if (timerMillis() - start > ms) return ready(); asm volatile("pause"); }
    return true;
}
static bool fail(const char* why) {
    g.on = false;
    g_state = why;
    Serial::writeString("[gpu] "); Serial::writeString(why); Serial::writeString("\n");
    return false;
}

static uint64_t entry(uintptr_t at) { return static_cast<uint64_t>(at) | 1; } // present
static void enter(uint32_t cardAt, uintptr_t from, uintptr_t to) { // whole pages
    volatile uint64_t* e = g.table + (cardAt >> 12);
    for (; from < to; from += 4096) *e++ = entry(from);
    static_cast<void>(e[-1]);           // reading waits until they have arrived
    set(0x101008, 1);                   // and the card reads them anew
}
static bool wake() {
    if (g.awake) return true;
    bitOn(WAKE, 1);
    if (!within(20, [] { return (reg(AWAKE) & 1) != 0; })) return fail("the card does not wake up");
    g.awake = true;
    return true;
}
static void rest() { if (g.awake) { bitOff(WAKE, 1); g.awake = false; } }

static bool ringOn() { // from an empty ring
    if ((reg(MODE) & 0x8000) || (reg(CTL) & 1)) { // somebody used it before: only this engine starts anew
        set(CTL, 0);
        bitOn(RESET, 1);
        if (!within(10, [] { return (reg(RESET) & 2) != 0; })) return fail("the copy engine is busy with something else");
        set(ENGINE_RESET, 1u << 3);
        const bool done = within(20, [] { return !(reg(ENGINE_RESET) & 1u << 3); });
        bitOff(RESET, 1);
        if (!done) return fail("the copy engine does not start anew");
        bitOff(MODE, 0x8000);
    }
    set(CTL, 0);
    set(HEAD, 0);
    set(TAIL, 0);
    set(START, AT_RING);
    g.tail = 0;
    set(CTL, (RING_BYTES / 4096 - 1) << 12 | 1);
    return within(10, [] { return (reg(CTL) & 1) && reg(START) == AT_RING && !(reg(HEAD) & 0x1FFFFC); }) || fail("the copy engine does not take commands");
}

void gpuWait() {
    if (!g.awake || !g.on) return;
    const bool done = within(200, [] { if (g.flushes) pushOut(g.note, 4); return *g.note == g.asked; });
    if (!done) { set(CTL, 0); rest(); fail("the card stopped answering; the processor draws again"); return; }
    rest();
}

// Memory as the card sees it; 0: too large.
static uint32_t seen(const uint32_t* p, size_t bytes) {
    const uintptr_t a = reinterpret_cast<uintptr_t>(p), from = a & ~static_cast<uintptr_t>(4095), to = (a + bytes + 4095) & ~static_cast<uintptr_t>(4095);
    if (to - from > SLOT) return 0;
#ifdef __x86_64__
    if (to >> 39) return 0;
#endif
    for (int i = 0; i < SLOTS; i++) if (from >= g.slot[i].from && to <= g.slot[i].to) return AT_PICTURES + static_cast<uint32_t>(i) * SLOT + static_cast<uint32_t>(a - g.slot[i].from);
    const int i = g.next;
    g.next = (i + 1) % SLOTS;
    const uint32_t at = AT_PICTURES + static_cast<uint32_t>(i) * SLOT;
    g.slot[i] = {from, to};
    enter(at, from, to);
    return at + static_cast<uint32_t>(a - from);
}

static bool copy(uint32_t toAt, uint32_t toPitch, const Rect& to, const uint32_t* from, int stride) {
    const size_t span = (static_cast<size_t>(to.h - 1) * static_cast<size_t>(stride) + static_cast<size_t>(to.w)) * 4;
    gpuWait();                          // one at a time: tables and ring are free again
    if (!g.on || !wake()) return false;
    if (!(reg(CTL) & 1) && !ringOn()) { rest(); return false; } // lost while it slept
    const uint32_t at = seen(from, span);
    if (!at) { rest(); return false; }
    if (g.flushes) pushOut(from, span);
    const uint32_t shift = (at & 63) / 4, c[16] = {
        2u << 29 | 0x53u << 22 | 3u << 20 | 8, 3u << 24 | 0xCCu << 16 | toPitch / g.unit,        // XY_SRC_COPY_BLT, 32 bits, as it is
        static_cast<uint32_t>(to.y) << 16 | static_cast<uint32_t>(to.x), static_cast<uint32_t>(to.y + to.h) << 16 | static_cast<uint32_t>(to.x + to.w),
        toAt, 0, shift, static_cast<uint32_t>(stride) * 4 / g.unit, at & ~63u, 0,
        0x26u << 23 | 1u << 18 | 1u << 14 | 2, AT_NOTE | 4, 0, ++g.asked, 0, 0};        // MI_FLUSH_DW: when all is written, leave a note and forget the table
    volatile uint32_t* r = g.ring + g.tail / 4;                                         // 64 bytes: they never cross the end
    for (int i = 0; i < 16; i++) r[i] = c[i];
    pushOut(r, 64);
    g.tail = (g.tail + 64) % RING_BYTES;
    set(TAIL, g.tail);
    return true;
}
bool gpuCopy(const Rect& to, const uint32_t* from, int stride) {
    if (!g.on || to.w <= 0 || to.h <= 0 || to.x < 0 || to.y < 0 || stride < to.w || stride > 8191) return false;
    if (static_cast<uint32_t>(to.x + to.w) > g.width || static_cast<uint32_t>(to.y + to.h) > g.height) return false;
    return copy(g.screenAt, g.pitch, to, from, stride);
}

// Pictures copied within memory, far from the screen, must arrive to the last point and
// touch nothing around them. The room is large enough for a card that counts the length of
// lines differently from what is expected here.
static bool proves() {
    const int w = 256, h = 64;
    const size_t bytes = static_cast<size_t>(w * h) * 4, room = bytes * 5 + 8192;
    uint8_t* raw = static_cast<uint8_t*>(kmalloc(room * 2));
    if (!raw) return fail("no memory to try the card");
    uint32_t* from = reinterpret_cast<uint32_t*>((reinterpret_cast<uintptr_t>(raw) + 4095) & ~static_cast<uintptr_t>(4095));
    uint32_t* to = from + (room - 4096) / 4 / 1024 * 1024;
    const uint32_t toAt = AT_PICTURES + SLOT * (SLOTS - 1);
    enter(toAt, reinterpret_cast<uintptr_t>(to), reinterpret_cast<uintptr_t>(to) + ((bytes * 4 + 4095) & ~static_cast<size_t>(4095)));
    bool good = true;
    for (uint32_t round = 1; good && g.on && round <= 8; round++) {
        for (int i = 0; i < w * h; i++) { from[i] = static_cast<uint32_t>(i) * 2654435761u ^ round * 0x01010101u; to[i] = 0xA5A5A5A5; }
        pushOut(to, bytes);
        const Rect r = {static_cast<int>(round) * 3, 5, 200, 40};
        const uint32_t* piece = from + round;
        good = copy(toAt, static_cast<uint32_t>(w) * 4, r, piece, w);
        gpuWait();
        pushOut(to, bytes);
        for (int y = 0; good && g.on && y < h; y++) for (int x = 0; x < w; x++) {
            const bool in = x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h;
            if (to[y * w + x] != (in ? piece[(y - r.y) * w + x - r.x] : 0xA5A5A5A5)) { good = false; break; }
        }
    }
    const bool alive = g.on;
    for (auto& s : g.slot) s = {0, 0};
    if (alive || !(reg(CTL) & 1)) kfree(raw); // a card that hangs might still write there
    if (!alive) return false;
    return good;
}

static bool startIntel(const PciDeviceInfo& d, uint64_t screenIn, uint32_t pitch, uint32_t width, uint32_t height) {
    const uint32_t family = d.deviceId >> 8;
    const bool small = d.deviceId == 0x0A84 || d.deviceId == 0x1A84 || d.deviceId == 0x1A85 || d.deviceId == 0x5A84 || d.deviceId == 0x5A85 || d.deviceId == 0x3184 || d.deviceId == 0x3185;
    if (!small && family != 0x16 && family != 0x19 && family != 0x59 && family != 0x3E && family != 0x9B && family != 0x87) return fail("no driver for this Intel generation yet; the processor draws");
    const uint64_t at = static_cast<uint64_t>(d.bar1) << 32 | (d.bar0 & ~15u);
    const uint32_t tableMiB = 1u << (Pci::readConfig16(d.bus, d.device, d.function, 0x50) >> 6 & 3); // GGMS
    if (tableMiB < 2 || screenIn + static_cast<uint64_t>(pitch) * height > AT_RING || pitch > 32767 || (screenIn & 63)) return fail("the screen of this card is set up in an unknown way; the processor draws");
    const uintptr_t base = mapDevice(at, 16u << 20);
    if (!base) return fail("the registers of the card are out of reach");
    Pci::writeConfig16(d.bus, d.device, d.function, 4, Pci::readConfig16(d.bus, d.device, d.function, 4) | 6); // it may read and write memory
    uint8_t* raw = static_cast<uint8_t*>(kmalloc(RING_BYTES + 8192));
    if (!raw) return fail("no memory for the card");
    const uintptr_t room = (reinterpret_cast<uintptr_t>(raw) + 4095) & ~static_cast<uintptr_t>(4095);
    memset(reinterpret_cast<void*>(room), 0, RING_BYTES + 4096);
    pushOut(reinterpret_cast<void*>(room), RING_BYTES + 4096);
    g.regs = reinterpret_cast<volatile uint32_t*>(base);
    g.table = reinterpret_cast<volatile uint64_t*>(base + (8u << 20));
    g.ring = reinterpret_cast<uint32_t*>(room);
    g.note = reinterpret_cast<volatile uint32_t*>(room + RING_BYTES);
    g.screenAt = static_cast<uint32_t>(screenIn);
    g.pitch = pitch; g.width = width; g.height = height;
    g.flushes = small;                  // the others share the last cache with the processor
    g.on = true;
    enter(AT_RING, room, room + RING_BYTES);
    enter(AT_NOTE, room + RING_BYTES, room + RING_BYTES + 4096);
    if (!wake()) return false;
    if (!ringOn()) { rest(); return false; }
    // Intel's manual counts the length of lines in units of four bytes, Linux in bytes.
    g.unit = 1;
    bool good = proves();
    if (!good && g.on) { g.unit = 4; good = proves(); }
    if (!good) { if (g.on) fail("the card copied wrongly in a test; the processor draws"); set(CTL, 0); rest(); return false; }
    rest();
    g_state = "the card copies pictures to the screen by itself";
    Serial::writeString("[gpu] Intel: tested, copies to the screen\n");
    return true;
}

const char* gpuMaker(uint16_t v) { return v == 0x8086 ? "Intel" : v == 0x10DE ? "NVIDIA" : v == 0x1002 || v == 0x1022 ? "AMD" : v == 0x1234 || v == 0x1AF4 || v == 0x1B36 || v == 0x15AD || v == 0x80EE ? "virtual machine" : "unknown maker"; }
bool gpuWorks() { return g.on; }
const char* gpuState() { return g_state; }
int gpuCards(const GpuCard** list) { *list = g_cards; return g_count; }

void gpuStart(uintptr_t screen, uint32_t pitch, uint32_t width, uint32_t height) {
    PciDeviceInfo shows = {};
    uint64_t in = 0;
    g_state = screen ? "no driver for this card; the processor draws" : "text mode";
    for (uint32_t bus = 0; bus < 256; bus++) for (uint8_t dev = 0; dev < 32; dev++) {
        const uint8_t b = static_cast<uint8_t>(bus);
        if (Pci::readConfig16(b, dev, 0, 0) == 0xFFFF) continue;
        const int functions = Pci::readConfig8(b, dev, 0, 0x0E) & 0x80 ? 8 : 1;
        for (uint8_t f = 0; f < functions; f++) {
            if (Pci::readConfig16(b, dev, f, 0) == 0xFFFF || Pci::readConfig8(b, dev, f, 11) != 3 || g_count == 4) continue;
            PciDeviceInfo d;
            Pci::fillDeviceInfo(b, dev, f, &d);
            GpuCard& c = g_cards[g_count++];
            c = {d.vendorId, d.deviceId, b, dev, f, false};
            // The one whose window holds the screen. How large windows are nobody has to ask:
            // of those that begin before the screen the nearest is the right one.
            const uint32_t bars[7] = {d.bar0, d.bar1, d.bar2, d.bar3, d.bar4, d.bar5, 0};
            for (int i = 0; i < 6 && screen; i++) {
                if (bars[i] & 1) continue;
                const bool wide = (bars[i] & 6) == 4;
                const uint64_t start = static_cast<uint64_t>(wide ? bars[i + 1] : 0) << 32 | (bars[i] & ~15u);
                if (wide) i++;
                if (!start || start > screen || screen - start >= 1ull << 32) continue;
                if (shows.present && screen - start >= in) continue;
                in = screen - start;
                shows = d;
                for (int k = 0; k < g_count; k++) g_cards[k].shows = k == g_count - 1;
            }
        }
    }
    for (int i = 0; i < g_count; i++) {
        char line[96];
        formatText(line, sizeof(line), "[gpu] %s %04x:%04x%s\n", gpuMaker(g_cards[i].vendor), g_cards[i].vendor, g_cards[i].device, g_cards[i].shows ? ", shows the screen" : "");
        Serial::writeString(line);
    }
    if (!shows.present || !timerInterruptsLive()) return;
    // On Intel the screen lies in the second window, which shows the memory of the card from its start.
    if (shows.vendorId == 0x8086) {
        const uint64_t window = static_cast<uint64_t>(shows.bar3) << 32 | (shows.bar2 & ~15u);
        if (screen < window || screen - window != in) { fail("the screen of this card is set up in an unknown way; the processor draws"); return; }
        startIntel(shows, in, pitch, width, height);
    }
    else if (shows.vendorId == 0x10DE || shows.vendorId == 0x1002) g_state = "this maker's cards need its own signed programs; the processor draws";
}
