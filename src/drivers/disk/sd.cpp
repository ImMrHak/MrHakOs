#include <drives.hpp>
#include <heap.hpp>
#include <interrupts.hpp>
#include <memory.hpp>
#include <pci.hpp>
#include <serial.hpp>
#include <string.hpp>
#include <text.hpp>

// SD cards, and the memory chips (eMMC) that small laptops have instead of a disk, on standard
// controllers. Readers made by Realtek and others have a language of their own and are not found.
// References: SD Host Controller Simplified Specification 3.0, SD Physical Layer Simplified
// Specification 6.0, JEDEC eMMC 5.1 (the start and the size).

static uint32_t rd32(uintptr_t a) { return *reinterpret_cast<volatile uint32_t*>(a); }
static uint16_t rd16(uintptr_t a) { return *reinterpret_cast<volatile uint16_t*>(a); }
static uint8_t rd8(uintptr_t a) { return *reinterpret_cast<volatile uint8_t*>(a); }
static void wr32(uintptr_t a, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(a) = v; }
static void wr16(uintptr_t a, uint16_t v) { *reinterpret_cast<volatile uint16_t*>(a) = v; }
static void wr8(uintptr_t a, uint8_t v) { *reinterpret_cast<volatile uint8_t*>(a) = v; }
static void sleepMs(uint32_t ms) { for (uint32_t t = timerMillis(); timerMillis() - t < ms;) cpuRelax(); }

enum { DMA = 0x00, BLOCKS = 0x04, ARGUMENT = 0x08, COMMAND = 0x0C, ANSWER = 0x10, PORT = 0x20, STATE = 0x24, HOST = 0x28, POWER = 0x29, CLOCK = 0x2C, TIMEOUT = 0x2E, RESET = 0x2F, EVENTS = 0x30, CAN = 0x40 };
struct Slot {
    uintptr_t at;                       // null: no controller
    uint32_t number;                    // of the card: another one each time one is put in; 0: none
    uint32_t sectors, own;              // own: how the card wants to be called
    bool there, ready, failed, blocks, chip, locked; // blocks: counts in sectors, not in bytes; chip: eMMC, soldered in
    uint8_t* room;                      // 64 KiB on their own boundary
    char model[24];
};
static const int SLOTS = 2, FIRST = 4;  // units 4 and 5: those of USB come before
static Slot g_slot[SLOTS];

static bool until(uintptr_t a, uint32_t mask, uint32_t want, uint32_t ms) {
    for (uint32_t t = timerMillis(); (rd32(a) & mask) != want;) { if (timerMillis() - t > ms) return false; cpuRelax(); }
    return true;
}
enum { NO_ANSWER = 0, LONG = 1, SHORT = 2, BUSY = 3 };
// One command; its answer in out (4 words for a long one). data: blocks of `size` bytes from or to s.room.
static bool order(Slot& s, uint32_t index, uint32_t argument, int kind, uint32_t* out = nullptr, uint32_t blocks = 0, uint32_t size = 512, bool write = false, bool check = true) {
    const bool waits = blocks || kind == BUSY;
    if (!until(s.at + STATE, waits ? 3 : 1, 0, 1000)) return false;
    wr32(s.at + EVENTS, 0xFFFFFFFF);
    const bool dma = blocks && rd32(s.at + CAN) >> 22 & 1;
    if (blocks) {
        if (dma) wr32(s.at + DMA, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(s.room)));
        wr8(s.at + HOST, static_cast<uint8_t>(rd8(s.at + HOST) & ~0x18));
        wr16(s.at + BLOCKS, static_cast<uint16_t>(size | 4 << 12));      // a break at 64 KiB, which is never reached
        wr16(s.at + BLOCKS + 2, static_cast<uint16_t>(blocks));
    }
    wr32(s.at + ARGUMENT, argument);
    const uint32_t mode = blocks ? (dma ? 1u : 0u) | 2 | (blocks > 1 ? 1u << 5 | 1u << 2 : 0u) | (write ? 0u : 1u << 4) : 0; // it stops by itself after several
    asm volatile("" : : : "memory");
    wr32(s.at + COMMAND, mode | (index << 8 | (blocks ? 1u << 5 : 0u) | (check && kind != NO_ANSWER ? (kind == LONG ? 0x08u : 0x18u) : 0u) | static_cast<uint32_t>(kind)) << 16);
    const uint32_t start = timerMillis(), limit = blocks || kind == BUSY ? 5000 : 500;
    auto wait = [&](uint32_t event) {
        for (;;) {
            const uint32_t e = rd32(s.at + EVENTS);
            if (e & 0x8000) { // an error: both lines start afresh
                wr8(s.at + RESET, 6);
                for (uint32_t t = timerMillis(); rd8(s.at + RESET) & 6 && timerMillis() - t < 200;) cpuRelax();
                wr32(s.at + EVENTS, 0xFFFFFFFF);
                return false;
            }
            if (e & event) { wr32(s.at + EVENTS, event); return true; }
            if (timerMillis() - start > limit) return false;
            cpuRelax();
        }
    };
    if (!wait(1)) return false;
    if (out) for (int i = 0; i < (kind == LONG ? 4 : 1); i++) out[i] = rd32(s.at + ANSWER + static_cast<uintptr_t>(i) * 4);
    if (blocks && !dma) for (uint32_t b = 0; b < blocks; b++) { // word by word
        if (!wait(write ? 1u << 4 : 1u << 5)) return false;
        uint32_t* p = reinterpret_cast<uint32_t*>(s.room + b * size);
        for (uint32_t i = 0; i < size / 4; i++) if (write) wr32(s.at + PORT, p[i]); else p[i] = rd32(s.at + PORT);
    }
    return !waits || wait(2);
}
static bool special(Slot& s, uint32_t index, uint32_t argument, uint32_t* out, bool check = true) { return order(s, 55, s.own << 16, SHORT, out) && order(s, index, argument, SHORT, out, 0, 512, false, check); }
static bool speed(Slot& s, uint32_t khz) {
    wr16(s.at + CLOCK, 0);
    const uint32_t base = (rd32(s.at + CAN) >> 8 & 0xFF) * 1000;
    uint32_t part = 0;
    if (base) while (part < 1023 && (part ? base / (2 * part) : base) > khz) part++;
    else part = 1023;
    if ((rd16(s.at + 0xFE) & 0xFF) < 2) { uint32_t p = 1; while (p < part && p < 128) p *= 2; if (part) part = p; } // older ones: only powers of two
    wr16(s.at + CLOCK, static_cast<uint16_t>((part & 0xFF) << 8 | (part >> 8 & 3) << 6 | 1));
    for (uint32_t t = timerMillis(); !(rd16(s.at + CLOCK) & 2);) { if (timerMillis() - t > 200) return false; cpuRelax(); }
    wr16(s.at + CLOCK, static_cast<uint16_t>(rd16(s.at + CLOCK) | 4));
    return true;
}
static uint32_t bitsOf(const uint32_t* r, int from, int n) { // of a long answer, whose last byte the controller keeps
    uint32_t v = 0;
    for (int i = n - 1; i >= 0; i--) { const int b = from + i - 8; v = v << 1 | (b >= 0 ? r[b / 32] >> (b % 32) & 1 : 0); }
    return v;
}
static bool wakeCard(Slot& s) {
    uint32_t r[4] = {};
    wr8(s.at + RESET, 1);
    for (uint32_t t = timerMillis(); rd8(s.at + RESET) & 1;) { if (timerMillis() - t > 500) return false; cpuRelax(); }
    wr32(s.at + EVENTS + 4, 0x01FF00FF);    // told in the register,
    wr32(s.at + EVENTS + 8, 0);             // but no interrupts
    const uint32_t can = rd32(s.at + CAN);
    wr8(s.at + POWER, static_cast<uint8_t>(can >> 24 & 1 ? 0x0F : can >> 25 & 1 ? 0x0D : 0x0B)); // 3.3, 3.0 or 1.8 volts
    wr8(s.at + TIMEOUT, 0x0E);
    if (!speed(s, 400)) return false;
    sleepMs(10);
    s.own = 0; s.chip = false;
    if (!order(s, 0, 0, NO_ANSWER)) return false;
    sleepMs(2);
    const bool newer = order(s, 8, 0x1AA, SHORT, r) && (r[0] & 0xFFF) == 0x1AA;
    bool up = false;
    if (special(s, 41, 0, r, false)) {      // a card
        for (uint32_t t = timerMillis(); !up && timerMillis() - t < 1500;) { if (!special(s, 41, 0x00FF8000 | (newer ? 1u << 30 : 0), r, false)) return false; up = r[0] >> 31; if (!up) sleepMs(10); }
    } else {                                // or a chip
        order(s, 0, 0, NO_ANSWER);
        sleepMs(2);
        for (uint32_t t = timerMillis(); !up && timerMillis() - t < 1500;) { if (!order(s, 1, 0x40FF8080, SHORT, r, 0, 512, false, false)) return false; up = r[0] >> 31; if (!up) sleepMs(10); }
        s.chip = true;
    }
    if (!up) return false;
    s.blocks = r[0] >> 30 & 1;
    if (!order(s, 2, 0, LONG, r)) return false;
    char name[8] = {};
    for (int i = 0; i < (s.chip ? 6 : 5); i++) { const char c = static_cast<char>(bitsOf(r, 96 - i * 8, 8)); name[i] = c > ' ' && c <= '~' ? c : ' '; }
    formatText(s.model, sizeof(s.model), "%s %s", s.chip ? "eMMC" : "SD card", name);
    if (s.chip) { s.own = 1; if (!order(s, 3, 1u << 16, SHORT, r)) return false; } else { if (!order(s, 3, 0, SHORT, r)) return false; s.own = r[0] >> 16; }
    if (!order(s, 9, s.own << 16, LONG, r)) return false;
    const uint32_t kind = bitsOf(r, 126, 2);
    uint64_t sectors = 0;
    if (!s.chip && kind == 1) sectors = (static_cast<uint64_t>(bitsOf(r, 48, 22)) + 1) * 1024;
    else sectors = (static_cast<uint64_t>(bitsOf(r, 62, 12) + 1) << (bitsOf(r, 47, 3) + 2) << bitsOf(r, 80, 4)) / 512;
    if (!order(s, 7, s.own << 16, BUSY)) return false;
    if (!speed(s, s.chip ? 26000 : 25000)) return false;
    if (s.chip) {
        if (!order(s, 8, 0, SHORT, r, 1)) return false;
        const uint32_t count = static_cast<uint32_t>(s.room[212]) | static_cast<uint32_t>(s.room[213]) << 8 | static_cast<uint32_t>(s.room[214]) << 16 | static_cast<uint32_t>(s.room[215]) << 24;
        if (count) sectors = count;
        if (order(s, 6, 0x03B70100, BUSY)) { sleepMs(1); wr8(s.at + HOST, static_cast<uint8_t>(rd8(s.at + HOST) | 2)); } // four wires
    } else if (special(s, 6, 2, r)) wr8(s.at + HOST, static_cast<uint8_t>(rd8(s.at + HOST) | 2));
    if (!s.blocks && !order(s, 16, 512, SHORT)) return false;
    s.locked = !s.chip && !(rd32(s.at + STATE) >> 19 & 1);      // the small slider at its side
    s.sectors = sectors > 0xFFFFFFFF ? 0xFFFFFFFF : static_cast<uint32_t>(sectors);
    return s.sectors != 0;
}

static void findSlots() { // once
    static bool done = false;
    if (done) return;
    done = true;
    int n = 0;
    for (uint32_t bus = 0; bus < 256 && n < SLOTS; bus++) for (uint8_t dev = 0; dev < 32 && n < SLOTS; dev++) for (uint8_t f = 0; f < 8 && n < SLOTS; f++) {
        const uint8_t b = static_cast<uint8_t>(bus);
        if (Pci::readConfig16(b, dev, f, 0) == 0xFFFF) { if (!f) break; continue; }
        const uint32_t bar = Pci::readConfig32(b, dev, f, 0x10);
        if (Pci::readConfig16(b, dev, f, 0x0A) == 0x0805 && !(bar & 1) && bar & ~15u) {
            Pci::writeConfig16(b, dev, f, 4, static_cast<uint16_t>(Pci::readConfig16(b, dev, f, 4) | 6 | 1 << 10)); // memory, bus master, no INTx
            const uint64_t high = (bar & 6) == 4 ? Pci::readConfig32(b, dev, f, 0x14) : 0;
            const uintptr_t at = mapDevice(high << 32 | (bar & ~15u), 0x100);
            uint8_t* raw = at && rd32(at + CAN) != 0xFFFFFFFF ? static_cast<uint8_t*>(kmalloc(2 * 65536)) : nullptr;
            if (raw) { g_slot[n].at = at; g_slot[n].room = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(raw) + 65535) & ~static_cast<uintptr_t>(65535)); n++; Serial::writeString("[sd] controller found\n"); }
        }
        if (!f && !(Pci::readConfig8(b, dev, 0, 0x0E) & 0x80)) break;
    }
}
uint32_t sdNumber(int unit) {
    findSlots();
    if (unit < FIRST || unit >= FIRST + SLOTS || !g_slot[unit - FIRST].at) return 0;
    Slot& s = g_slot[unit - FIRST];
    static uint32_t count = 0;
    const bool there = rd32(s.at + STATE) >> 16 & 1;
    if (there != s.there) { s.there = there; s.ready = s.failed = false; s.number = there ? ++count : 0; }
    return s.chip ? 0 : s.number;           // what is soldered in is not a stick
}
static bool sdMove(Drive& d, uint64_t lba, uint32_t count, bool write) {
    Slot& s = g_slot[d.unit - FIRST];
    if (!s.ready || s.failed || (write && s.locked) || lba + count > s.sectors) return false;
    const uint32_t at = static_cast<uint32_t>(s.blocks ? lba : lba * 512);
    for (int turn = 0; turn < 2; turn++) {
        if (!order(s, count > 1 ? (write ? 25 : 18) : write ? 24 : 17, at, SHORT, nullptr, count, 512, write)) { order(s, 12, 0, BUSY); continue; }
        if (!write) return true;
        uint32_t r = 0;                     // written once it is ready for more
        for (uint32_t t = timerMillis(); timerMillis() - t < 5000;) { if (!order(s, 13, s.own << 16, SHORT, &r)) break; if ((r >> 9 & 15) == 4 && r >> 8 & 1) return !(r & 0xFDF90008); cpuRelax(); }
    }
    s.failed = true;
    return false;
}
static bool sdFlush(Drive& d) { return !g_slot[d.unit - FIRST].failed; } // each write has waited for its end
int sdDisks(Drive* list, int most, bool chips) {
    int n = 0;
    for (int i = 0; i < SLOTS && n < most; i++) {
        sdNumber(FIRST + i);
        Slot& s = g_slot[i];
        if (!s.at || !s.there || s.failed) continue;
        if (!s.ready && !(s.ready = wakeCard(s))) { s.failed = true; Serial::writeString("[sd] the card does not answer\n"); continue; }
        if (s.chip != chips) continue;
        Drive& d = list[n++];
        memset(&d, 0, sizeof(d));
        formatText(d.name, sizeof(d.name), s.chip ? "emmc%d" : "sd%d", i);
        copyText(d.model, sizeof(d.model), s.model);
        d.sectorSize = 512; d.sectors = s.sectors;
        d.usb = !s.chip; d.unit = FIRST + i; d.move = sdMove; d.flush = sdFlush; d.room = s.room;
    }
    return n;
}
