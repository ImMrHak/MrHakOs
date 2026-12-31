#include <touch.hpp>
#include <acpi.hpp>
#include <desktop.hpp>
#include <interrupts.hpp>
#include <memory.hpp>
#include <pci.hpp>
#include <serial.hpp>
#include <string.hpp>
#include <task.hpp>
#include <text.hpp>
#include <heap.hpp>

// Touchpads on an I2C bus, as in most laptops of the last years. Written from
// "HID over I2C protocol specification" 1.0, the HID 1.11 report descriptors, Microsoft's
// description of precision touchpads, and the register list of the Synopsys I2C block that
// the chipsets of Intel and AMD have.

// ---------------------------------------------------------------------------
// The controller
// ---------------------------------------------------------------------------
enum { CON = 0x00, TARGET = 0x04, DATA = 0x10, SLOW_HIGH = 0x14, SLOW_LOW = 0x18, FAST_HIGH = 0x1C, FAST_LOW = 0x20, MASK = 0x30, RAW = 0x34, CLEAR = 0x40, CLEAR_ABORT = 0x54,
    ENABLE = 0x6C, STATUS = 0x70, WAITING_IN = 0x78, HOLD = 0x7C, ABORT = 0x80, ENABLED = 0x9C, SIZES = 0xF4, TYPE = 0xFC, RESET = 0x204 };
static const uint32_t IS_I2C = 0x44570140, READ = 1 << 8, STOP = 1 << 9, AGAIN = 1 << 10;
static uintptr_t g_bus = 0;
static int g_deep = 16;                 // bytes that wait in the controller
static uint32_t reg(int r) { return *reinterpret_cast<volatile uint32_t*>(g_bus + static_cast<uintptr_t>(r)); }
static void set(int r, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(g_bus + static_cast<uintptr_t>(r)) = v; }
static void rest(uint32_t ms) { for (uint32_t t = timerMillis(); timerMillis() - t < ms;) cpuRelax(); }

static bool enable(bool on) {
    set(ENABLE, on);
    for (uint32_t t = timerMillis(); timerMillis() - t < 30; cpuRelax()) if ((reg(ENABLED) & 1) == static_cast<uint32_t>(on)) return true;
    return false;
}
static bool aim(int address) {
    if (!enable(false)) return false;
    set(CON, 0x65);                     // master, 400 kHz, may start again, no slave
    set(TARGET, static_cast<uint32_t>(address));
    // Counted for the fastest clock these have, 216 MHz: slower ones only make a slower bus.
    set(FAST_HIGH, 130); set(FAST_LOW, 285);
    set(SLOW_HIGH, 870); set(SLOW_LOW, 1020);
    set(HOLD, 42);
    set(MASK, 0);
    return enable(true);
}
// Writes, then reads without letting go of the bus. False: nobody there, or it takes too long.
static bool transfer(const uint8_t* out, int outs, uint8_t* in, int ins) {
    int sent = 0, asked = 0, got = 0;
    const int all = outs + ins;
    (void)reg(CLEAR);
    uint32_t since = timerMillis();
    while (sent < all || got < ins || (reg(STATUS) & 0x20)) {
        bool moved = false;
        while (sent < all && (reg(STATUS) & 2) && asked - got < g_deep - 1) {
            uint32_t v = sent < outs ? out[sent] : READ;
            if (sent == outs && outs) v |= AGAIN;
            if (sent == all - 1) v |= STOP;
            if (sent >= outs) asked++;
            set(DATA, v);
            sent++;
            moved = true;
        }
        while (got < ins && reg(WAITING_IN)) { in[got++] = static_cast<uint8_t>(reg(DATA)); moved = true; }
        if (reg(RAW) & 0x40) {          // refused
            (void)reg(CLEAR_ABORT);
            for (int i = 0; i < 300 && reg(WAITING_IN); i++) (void)reg(DATA);
            return false;
        }
        if (moved) since = timerMillis();
        else if (timerMillis() - since > 60) { enable(false); enable(true); return false; }
        cpuRelax();
    }
    return true;
}
static bool readAt(int where, uint8_t* in, int n) {
    const uint8_t w[2] = {static_cast<uint8_t>(where), static_cast<uint8_t>(where >> 8)};
    return transfer(w, 2, in, n);
}

// ---------------------------------------------------------------------------
// What the pad says about its reports
// ---------------------------------------------------------------------------
enum What : uint8_t { F_TIP, F_SURE, F_ID, F_X, F_Y, F_COUNT, F_LEFT, F_RIGHT, F_MIDDLE, F_MOVEX, F_MOVEY, F_WHEEL, F_MODE, F_ON, F_KIND };
struct Field { What what; uint8_t report, finger, bits; uint16_t at; };
struct Pad {
    Field field[64];
    int fields;
    int minX, maxX, minY, maxY, wide, high;         // points; hundredths of a millimetre
    uint16_t featureBits[256];                      // length of each feature report
    bool numbered, pad, mouse;
    int fingers;                                    // in one report
    int inputAt, inputMost, commandAt, dataAt;
};
static Pad* g_pad = nullptr;

static int lengthOf(int64_t span, int exponent, uint32_t unit) { // in hundredths of a millimetre, 0: not told
    int64_t v = span * (unit == 0x11 ? 1000 : unit == 0x13 ? 2540 : 0);
    if (exponent > 7) exponent -= 16;
    for (; exponent < 0; exponent++) v /= 10;
    for (; exponent > 0 && v < 100000000; exponent--) v *= 10;
    return v > 1000 && v < 60000 ? static_cast<int>(v) : 0;
}
static bool understand(const uint8_t* d, int n, Pad& p) {
    struct Global { uint32_t page, size, count, id, unit; int low, high, physLow, physHigh, exponent; } g = {}, kept[4];
    uint32_t usage[32], first = 0, last = 0, app = 0;
    int usages = 0, level = 0, stack = 0, fingerLevel = 0, finger = -1;
    uint16_t* inBits = static_cast<uint16_t*>(kmallocAny(256 * sizeof(uint16_t)));
    if (!inBits) return false;
    memset(inBits, 0, 256 * sizeof(uint16_t));
    for (int i = 0; i < n;) {
        const uint8_t tag = d[i++];
        if (tag == 0xFE) { if (i >= n) break; i += 2 + d[i]; continue; }
        const int size = (tag & 3) == 3 ? 4 : tag & 3;
        if (i + size > n) break;
        uint32_t v = 0;
        for (int k = 0; k < size; k++) v |= static_cast<uint32_t>(d[i + k]) << (8 * k);
        const int s = size == 1 ? static_cast<int8_t>(v) : size == 2 ? static_cast<int16_t>(v) : static_cast<int>(v);
        i += size;
        switch (tag & 0xFC) {
            case 0x04: g.page = v; break;
            case 0x14: g.low = s; break;
            case 0x24: g.high = s < g.low ? static_cast<int>(v) : s; break;
            case 0x34: g.physLow = s; break;
            case 0x44: g.physHigh = s < g.physLow ? static_cast<int>(v) : s; break;
            case 0x54: g.exponent = static_cast<int>(v & 15); break;
            case 0x64: g.unit = v; break;
            case 0x74: g.size = v; break;
            case 0x84: g.id = v & 255; p.numbered = true; break;
            case 0x94: g.count = v; break;
            case 0xA4: if (stack < 4) kept[stack++] = g; break;
            case 0xB4: if (stack) g = kept[--stack]; break;
            case 0x08: if (usages < 32) usage[usages++] = size == 4 ? v : g.page << 16 | v; break;
            case 0x18: first = size == 4 ? v : g.page << 16 | v; break;
            case 0x28: last = size == 4 ? v : g.page << 16 | v; for (uint32_t u = first; u <= last && usages < 32; u++) usage[usages++] = u; break;
            case 0xA0: {
                const uint32_t u = usages ? usage[0] : 0;
                if (!level++) { app = u; finger = -1; }
                if (app == 0x0D0005 && u == 0x0D0022) { finger++; fingerLevel = level; }
                usages = 0;
                break;
            }
            case 0xC0: if (level == fingerLevel) fingerLevel = 0; if (level) level--; usages = 0; break;
            case 0x80: case 0xB0: case 0x90: {
                const bool in = (tag & 0xFC) == 0x80, feature = (tag & 0xFC) == 0xB0;
                if (g.size > 32 * 256 || g.count > 4096) { kfree(inBits); return false; }
                uint16_t* bits = in ? inBits : p.featureBits;
                if (in || feature) for (uint32_t k = 0; k < g.count; k++) {
                    const uint16_t at = bits[g.id];
                    if (at + g.size > 8 * 1024) break;
                    bits[g.id] = static_cast<uint16_t>(at + g.size);
                    if (v & 1 || !usages || !g.size || g.size > 32) continue; // only filling
                    const uint32_t u = usage[k < static_cast<uint32_t>(usages) ? k : static_cast<uint32_t>(usages - 1)];
                    int what = -1;
                    if (feature) what = u == 0x0D0052 ? F_MODE : u == 0x0D0057 || u == 0x0D0058 ? F_ON : u == 0x0D0059 ? F_KIND : -1;
                    else if (app == 0x0D0005) {
                        if (fingerLevel) what = u == 0x0D0042 ? F_TIP : u == 0x0D0047 ? F_SURE : u == 0x0D0051 ? F_ID : u == 0x010030 ? F_X : u == 0x010031 ? F_Y : -1;
                        else what = u == 0x0D0054 ? F_COUNT : u == 0x090001 || u == 0x090002 ? F_LEFT : u == 0x090003 ? F_RIGHT : -1;
                    } else if (app == 0x010002) what = u == 0x090001 ? F_LEFT : u == 0x090002 ? F_RIGHT : u == 0x090003 ? F_MIDDLE : u == 0x010030 ? F_MOVEX : u == 0x010031 ? F_MOVEY : u == 0x010038 ? F_WHEEL : -1;
                    if (what < 0 || p.fields >= 64) continue;
                    if (app == 0x0D0005 && !feature) p.pad = true;
                    if (app == 0x010002) p.mouse = true;
                    // The mouse of a pad and the pad itself have different reports: the number of the finger tells them apart.
                    p.field[p.fields++] = {static_cast<What>(what), static_cast<uint8_t>(g.id), static_cast<uint8_t>(app == 0x010002 ? 255 : fingerLevel ? finger : 254), static_cast<uint8_t>(g.size), at};
                    if (what == F_X && finger == 0 && g.low >= 0) { p.minX = g.low; p.maxX = g.high; p.wide = lengthOf(static_cast<int64_t>(g.physHigh) - g.physLow, g.exponent, g.unit); }
                    if (what == F_Y && finger == 0 && g.low >= 0) { p.minY = g.low; p.maxY = g.high; p.high = lengthOf(static_cast<int64_t>(g.physHigh) - g.physLow, g.exponent, g.unit); }
                    if (what == F_X && finger + 1 > p.fingers) p.fingers = finger + 1;
                }
                usages = 0; first = last = 0;
                break;
            }
            default: break;
        }
    }
    kfree(inBits);
    p.pad = p.pad && p.fingers && p.maxX > p.minX && p.maxY > p.minY;
    if (!p.wide) p.wide = 10500;                    // as most are
    if (!p.high && p.pad) p.high = static_cast<int>(static_cast<int64_t>(p.wide) * (p.maxY - p.minY) / (p.maxX - p.minX));
    return p.pad || p.mouse;
}
static uint32_t pick(const uint8_t* r, int bits, const Field& f) { // r: behind the number of the report
    uint32_t v = 0;
    if (f.at + f.bits > bits) return 0;
    for (int i = 0; i < f.bits; i++) v |= static_cast<uint32_t>(r[(f.at + i) / 8] >> ((f.at + i) & 7) & 1) << i;
    return v;
}
static int signedPick(const uint8_t* r, int bits, const Field& f) {
    const uint32_t v = pick(r, bits, f);
    return f.bits < 32 && v >> (f.bits - 1) ? static_cast<int>(v - (1u << f.bits)) : static_cast<int>(v);
}

// ---------------------------------------------------------------------------
// Its reports
// ---------------------------------------------------------------------------
static uint32_t g_reportMs = 0;
static bool g_fingersOn = false, g_pressable = true;
static void report(const Pad& p, const uint8_t* r, int n) { // starts with its number if they are numbered
    static Fingers whole;               // a frame can come in several reports: only the first tells how many
    static int wanted = 0, parts = 0;
    uint8_t id = 0;
    if (p.numbered) { if (n < 1) return; id = *r++; n--; }
    const int bits = n * 8;
    int count = -1, dx = 0, dy = 0, wheel = 0, held = 0;
    bool pad = false, mouse = false, left = false, right = false;
    struct { bool tip, sure; int id, x, y; } f[8] = {};
    for (auto& one : f) one.sure = true;
    for (int i = 0; i < p.fields; i++) {
        const Field& q = p.field[i];
        if (q.report != id || q.what >= F_MODE) continue;
        const uint32_t v = pick(r, bits, q);
        if (q.finger == 255) {
            mouse = true;
            if (q.what == F_MOVEX) dx = signedPick(r, bits, q);
            else if (q.what == F_MOVEY) dy = signedPick(r, bits, q);
            else if (q.what == F_WHEEL) wheel = signedPick(r, bits, q);
            else if (v) held |= q.what == F_LEFT ? 1 : q.what == F_RIGHT ? 2 : 4;
            continue;
        }
        pad = true;
        if (q.what == F_COUNT) count = static_cast<int>(v);
        else if (q.what == F_LEFT) left = left || v;
        else if (q.what == F_RIGHT) right = v;
        else if (q.finger < 8) {
            auto& one = f[q.finger];
            if (q.what == F_TIP) one.tip = v; else if (q.what == F_SURE) one.sure = v; else if (q.what == F_ID) one.id = static_cast<int>(v);
            else if (q.what == F_X) one.x = static_cast<int>(v); else if (q.what == F_Y) one.y = static_cast<int>(v);
        }
    }
    if (mouse && !p.pad) { deskMouse(dx, dy, held, wheel); return; }
    if (!pad || !p.pad) return;
    if (count > 0 || wanted <= 0) { memset(&whole, 0, sizeof(whole)); wanted = count < 0 ? p.fingers : count; parts = 0; }
    whole.left = whole.left || left;
    whole.right = whole.right || right;
    for (int i = 0; i < p.fingers && i < 8 && parts < wanted; i++, parts++) {
        if (!f[i].tip || !f[i].sure) continue;      // gone, or a hand
        if (whole.count < 5) whole.at[whole.count] = {f[i].id, static_cast<int>((static_cast<int64_t>(f[i].x) - p.minX) * p.wide / (p.maxX - p.minX)), static_cast<int>((static_cast<int64_t>(f[i].y) - p.minY) * p.high / (p.maxY - p.minY))};
        whole.count++;
    }
    if (parts < wanted) return;
    wanted = 0;
    whole.w = p.wide; whole.h = p.high;
    whole.corner = g_pressable;
    g_fingersOn = whole.count > 0 || whole.left;
    touchMoved(whole);
}

// ---------------------------------------------------------------------------
// Finding it
// ---------------------------------------------------------------------------
static bool command(const Pad& p, uint8_t low, uint8_t high) {
    const uint8_t c[4] = {static_cast<uint8_t>(p.commandAt), static_cast<uint8_t>(p.commandAt >> 8), low, high};
    return transfer(c, 4, nullptr, 0);
}
static int startOf(const Pad& p, uint8_t* c, uint8_t id, uint8_t what) { // a command about a feature report
    int n = 0;
    c[n++] = static_cast<uint8_t>(p.commandAt); c[n++] = static_cast<uint8_t>(p.commandAt >> 8);
    c[n++] = static_cast<uint8_t>(0x30 | (id < 15 ? id : 15));
    c[n++] = what;
    if (id >= 15) c[n++] = id;
    c[n++] = static_cast<uint8_t>(p.dataAt); c[n++] = static_cast<uint8_t>(p.dataAt >> 8);
    return n;
}
// "Tell me the fingers", instead of being a mouse.
static void fingersPlease(const Pad& p) {
    for (int i = 0; i < p.fields; i++) {
        const uint8_t id = p.field[i].report;
        const int bytes = (p.featureBits[id] + 7) / 8;
        bool done = p.field[i].what != F_MODE && p.field[i].what != F_ON;
        for (int k = 0; k < i; k++) if (p.field[k].report == id && (p.field[k].what == F_MODE || p.field[k].what == F_ON)) done = true;
        if (done || bytes > 48) continue;
        uint8_t c[64];
        int n = startOf(p, c, id, 0x03);
        const int size = 2 + (p.numbered ? 1 : 0) + bytes;
        c[n++] = static_cast<uint8_t>(size); c[n++] = static_cast<uint8_t>(size >> 8);
        if (p.numbered) c[n++] = id;
        memset(c + n, 0, static_cast<size_t>(bytes));
        for (int k = i; k < p.fields; k++) {
            const Field& f = p.field[k];
            if (f.report != id || (f.what != F_MODE && f.what != F_ON)) continue;
            const int v = f.what == F_MODE ? 3 : 1;
            for (int b = 0; b < f.bits && b < 2; b++) if (v >> b & 1) c[n + (f.at + b) / 8] = static_cast<uint8_t>(c[n + (f.at + b) / 8] | 1 << ((f.at + b) & 7));
        }
        if (!transfer(c, n + bytes, nullptr, 0)) Serial::writeString("[touch] the pad did not take the finger mode\n");
        rest(5);
    }
    for (int i = 0; i < p.fields; i++) if (p.field[i].what == F_KIND) { // does the pad itself go down?
        uint8_t c[16], r[52];
        const uint8_t id = p.field[i].report;
        const int bytes = (p.featureBits[id] + 7) / 8, head = 2 + (p.numbered ? 1 : 0);
        if (bytes > 48 || !transfer(c, startOf(p, c, id, 0x02), r, head + bytes)) continue;
        g_pressable = pick(r + head, bytes * 8, p.field[i]) != 2;
    }
}
static bool tryPad(int address, int where) {
    uint8_t d[30];
    if (!aim(address) || !readAt(where, d, 30)) return false;
    auto word = [&](int i) { return d[i] | d[i + 1] << 8; };
    if (word(0) != 30 || word(2) != 0x0100 || !word(4) || word(4) > 4096 || word(10) < 4 || word(10) > 256) return false;
    Pad& p = *g_pad;
    memset(&p, 0, sizeof(p));
    p.inputAt = word(8); p.inputMost = word(10); p.commandAt = word(16); p.dataAt = word(18);
    Serial::writeString("[touch] a device at address "); Serial::writeHex8(static_cast<uint8_t>(address));
    Serial::writeString(", maker "); Serial::writeHex16(static_cast<uint16_t>(word(20))); Serial::writeString(" "); Serial::writeHex16(static_cast<uint16_t>(word(22))); Serial::writeString("\n");
    const int n = word(4);
    uint8_t* text = static_cast<uint8_t*>(kmallocAny(static_cast<size_t>(n)));
    const bool ok = text && readAt(word(6), text, n) && understand(text, n, p);
    kfree(text);
    if (!ok) { Serial::writeString("[touch] it is not a touchpad\n"); return false; }
    command(p, 0, 0x08);                // wake up
    rest(10);
    command(p, 0, 0x01);                // start anew; it says 00 00 when it is ready
    for (int i = 0; i < 50; i++) { rest(20); uint8_t r[2]; if (transfer(nullptr, 0, r, 2) && !r[0] && !r[1]) break; }
    command(p, 0, 0x08);
    rest(10);
    if (p.pad) fingersPlease(p);
    return true;
}

// What the firmware's tables say: addresses of HID devices, and those it would fill in later.
static int g_address[16], g_addresses = 0, g_where[8], g_wheres = 0;
static void note(int* list, int& n, int most, int v) {
    for (int i = 0; i < n; i++) if (list[i] == v) return;
    if (n < most) list[n++] = v;
}
static void lookInTable(const uint8_t* t, uint32_t size) {
    for (uint32_t i = 36; i + 20 < size; i++) {
        if (t[i] == 0x8E && t[i + 5] == 1 && t[i + 2] == 0 && (t[i + 3] == 1 || t[i + 3] == 2)) { // a place on an I2C bus
            const int a = t[i + 16] | t[i + 17] << 8;
            if (a < 8 || a > 0x77) continue;
            bool hid = false;           // is that a HID device? Its name must be near.
            for (uint32_t k = i > 3000 ? i - 3000 : 36; k + 8 < size && k < i + 3000 && !hid; k++) hid = !memcmp(t + k, "PNP0C50", 7) || !memcmp(t + k, "\x41\xD0\x0C\x50", 4);
            if (hid) note(g_address, g_addresses, 16, a);
        } else if (t[i] == 0x70 && t[i + 1] == 0x0A && !memcmp(t + i + 3, "BADR", 4)) { if (t[i + 2] >= 8 && t[i + 2] < 0x78) note(g_address, g_addresses, 16, t[i + 2]); }
        else if (t[i] == 0x70 && t[i + 1] == 0x0A && !memcmp(t + i + 3, "HID2", 4)) note(g_where, g_wheres, 8, t[i + 2]);
        else if (t[i] == 0x70 && t[i + 1] <= 1 && !memcmp(t + i + 2, "HID2", 4)) note(g_where, g_wheres, 8, t[i + 1]);
    }
}
static bool known() { // is there such a controller at g_bus?
    if (reg(TYPE) != IS_I2C) return false;
    g_deep = static_cast<int>((reg(SIZES) >> 8 & 255) + 1);
    if (g_deep < 2 || g_deep > 256) g_deep = 16;
    return true;
}
static bool openBus(int device, int function) { // of Intel's chipsets: 15.x, 19.x and, in small ones, 16.x and 17.x
    PciDeviceInfo c;
    memset(&c, 0, sizeof(c));
    const uint8_t dev = static_cast<uint8_t>(device), fn = static_cast<uint8_t>(function);
    if (Pci::readConfig16(0, dev, fn, 0) != 0x8086) return false;
    Pci::fillDeviceInfo(0, dev, fn, &c);
    if (!(c.classCode == 0x0C && c.subclass == 0x80) && !(c.classCode == 0x11 && c.subclass == 0x80)) return false;
    if (c.bar0 & 1) return false;
    uint64_t at = c.bar0 & ~15u;
    if ((c.bar0 & 6) == 4) at |= static_cast<uint64_t>(c.bar1) << 32;
    if (!at) { Serial::writeString("[touch] an I2C controller has no place in memory\n"); return false; }
    // Full power, and let it answer.
    if (Pci::readConfig16(0, dev, fn, 6) & 0x10) for (uint8_t k = Pci::readConfig8(0, dev, fn, 0x34) & 0xFC, turns = 0; k && turns < 32; k = Pci::readConfig8(0, dev, fn, static_cast<uint8_t>(k + 1)) & 0xFC, turns++)
        if (Pci::readConfig8(0, dev, fn, k) == 1) { const uint16_t now = Pci::readConfig16(0, dev, fn, static_cast<uint8_t>(k + 4)); if (now & 3) { Pci::writeConfig16(0, dev, fn, static_cast<uint8_t>(k + 4), static_cast<uint16_t>(now & ~3)); rest(12); } }
    Pci::writeConfig16(0, dev, fn, 4, static_cast<uint16_t>(Pci::readConfig16(0, dev, fn, 4) | 2));
    g_bus = mapDevice(at, 4096);
    if (!g_bus) return false;
    if (reg(TYPE) != IS_I2C) { set(RESET, 0); rest(1); set(RESET, 7); rest(2); } // it was held still
    if (!known()) return false;
    Serial::writeString("[touch] I2C controller "); Serial::writeHex16(c.deviceId); Serial::writeString("\n");
    return true;
}
// The controllers of AMD: the task "power" asks the firmware for them and switches them on.
static bool findAmd() {
    for (uint32_t t = timerMillis(); g_padPlaces < 0 && timerMillis() - t < 30000;) rest(100);
    for (int i = 0; i < g_padPlaces; i++) {
        const PadPlace& p = g_padPlace[i];
        g_bus = mapDevice(p.bus, 4096);
        if (!g_bus) continue;
        bool there = false;
        for (int k = 0; k < 10 && !(there = known()); k++) rest(5);
        if (!there) { Serial::writeString("[touch] the I2C controller of AMD does not answer\n"); continue; }
        Serial::writeString("[touch] I2C controller of AMD\n");
        for (int k = 0; k < 5; k++) {   // it may still be starting
            if (p.where >= 0 ? tryPad(p.address, p.where) : tryPad(p.address, 0x01) || tryPad(p.address, 0x20)) return true;
            rest(50);
        }
        enable(false);
    }
    return false;
}
static bool find() {
    static const uint8_t SLOT[] = {0x15, 0x19, 0x16, 0x17};
    int buses = 0;
    for (uint8_t s : SLOT) for (int f = 0; f < 4; f++) {
        if (!openBus(s, f)) continue;
        buses++;
        for (int a = 0; a < g_addresses; a++) for (int w = 0; w < g_wheres; w++) if (tryPad(g_address[a], g_where[w])) return true;
        enable(false);
    }
    if (buses) Serial::writeString("[touch] no touchpad on the I2C buses\n");
    return false;
}
static void touchTask(void*) {
    acpiTables(lookInTable);
    // The usual ones, when the tables do not say it plainly.
    static const int USUAL[] = {0x15, 0x2C, 0x2A}, PLACES[] = {0x01, 0x20};
    for (int a : USUAL) note(g_address, g_addresses, 16, a);
    for (int w : PLACES) note(g_where, g_wheres, 8, w);
    g_pad = static_cast<Pad*>(kmallocAny(sizeof(Pad)));
    uint8_t* r = static_cast<uint8_t*>(kmallocAny(256));
    if (!g_pad || !r || (!find() && !findAmd())) { kfree(g_pad); kfree(r); g_pad = nullptr; return; }
    const Pad& p = *g_pad;
    g_touchName = p.pad ? "Precision touchpad on an I2C bus" : "Touchpad on an I2C bus, as a mouse";
    Serial::writeString("[touch] "); Serial::writeString(g_touchName); Serial::writeString("\n");
    int bad = 0;
    uint32_t last = 0;                  // of the report before
    for (;;) {
        // The line with which it would call us depends on the maker of the laptop: we ask instead.
        const bool ok = transfer(nullptr, 0, r, p.inputMost);
        const int n = r[0] | r[1] << 8;
        if (!ok) {
            if (++bad == 200) { Serial::writeString("[touch] the pad is silent; starting it anew\n"); bad = 0; command(p, 0, 0x08); if (p.pad) fingersPlease(p); }
        } else if (n > 2 && n <= p.inputMost) {
            uint32_t sum = 5381;
            for (int i = 0; i < n; i++) sum = sum * 33 + r[i];
            const bool fresh = sum != last;
            bad = 0;
            last = sum;
            g_reportMs = timerMillis();
            report(p, r + 2, n - 2);
            if (fresh) { cpuRelax(); continue; }    // there may be more: some send every finger by itself
        } else bad = 0;
        if (g_fingersOn && timerMillis() - g_reportMs > 1000) { g_fingersOn = false; Fingers none = {}; touchMoved(none); }
        rest(timerMillis() - g_reportMs < 3000 ? 7 : 20);
    }
}
void touchI2cStart() { if (timerInterruptsLive()) taskStart(touchTask, nullptr, "touchpad", 32u << 10); }
