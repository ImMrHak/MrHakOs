#include <mt7922.hpp>
#include <crypto.hpp>
#include <firmware.hpp>
#include <heap.hpp>
#include <interrupts.hpp>
#include <serial.hpp>
#include <spoof.hpp>
#include <string.hpp>
#include <text.hpp>

// MediaTek publishes no manual. Registers, message layouts and the order of
// things follow what the Linux mt76 driver does with this chip.
//
// The chip runs its own firmware. We talk to it through rings in memory: one for
// commands, one for firmware pieces, one for frames to send, and three that it
// fills (answers before and after the firmware runs, and received frames).
#ifdef MT7922_MODEL // the host test replaces the chip
uint32_t modelRead(uint32_t off);
void modelWrite(uint32_t off, uint32_t v);
static uint32_t rd(uint32_t o) { return modelRead(o); }
static void wr(uint32_t o, uint32_t v) { modelWrite(o, v); }
static uintptr_t g_regs;
#else
static uintptr_t g_regs;
static uint32_t rd(uint32_t o) { return *reinterpret_cast<volatile uint32_t*>(g_regs + o); }
static void wr(uint32_t o, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(g_regs + o) = v; }
#endif
static void change(uint32_t o, uint32_t clear, uint32_t set) { wr(o, (rd(o) & ~clear) | set); }

// Offsets in the memory window. Parts of the chip without a fixed place there
// are reached through a movable 64 KiB window.
enum : uint32_t {
    WTBL_UPDATE = 0x34230, DMA_DCR0 = 0x21E00, TMAC = 0x21000, ARB_SCR = 0x20C80, MDP_DCR1 = 0xF004,
    PCIE_INT = 0x10188, PCIE_PM = 0x10194, NORMAL_MODE = 0x9F23C, NEED_REINIT = 0x2120,
    OWNER = 0xE0010, FW_STATE = 0xE00F0, SCHEDULER = 0xD6004, WINDOW = 0xFE24C, WINDOW_AT = 0x40000,
    DMA = 0xD4000, DMA_RESET = DMA + 0x100, DMA_INT = DMA + 0x204, DMA_CONFIG = DMA + 0x208, DMA_RESET_TX = DMA + 0x20C,
    DMA_EXT0 = DMA + 0x2B0, DMA_DELAY = DMA + 0x2F0, DMA_TX = DMA + 0x300, DMA_RX = DMA + 0x500, DMA_TX_EXT = DMA + 0x600, DMA_RX_EXT = DMA + 0x680,
};
static uint32_t windowTo(uint32_t address) {
    change(WINDOW, 0xFFFF, address >> 16);
    rd(WINDOW);
    return WINDOW_AT + (address & 0xFFFF);
}
template <typename F> static bool waitFor(uint32_t ms, F ready) {
    for (uint32_t i = 0; i <= ms; i++) { if (ready()) return true; pitSleepMs(1); }
    return false;
}
static void put16(uint8_t* p, uint32_t v) { p[0] = static_cast<uint8_t>(v); p[1] = static_cast<uint8_t>(v >> 8); }
static void put32(uint8_t* p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }
static uint32_t get16(const uint8_t* p) { return p[0] | static_cast<uint32_t>(p[1]) << 8; }
static uint32_t get32(const uint8_t* p) { return get16(p) | get16(p + 2) << 16; }
static uint32_t get32be(const uint8_t* p) { return static_cast<uint32_t>(p[0]) << 24 | static_cast<uint32_t>(p[1]) << 16 | static_cast<uint32_t>(p[2]) << 8 | p[3]; }

// ---------------------------------------------------------------------------
// Rings
// ---------------------------------------------------------------------------
struct Desc { volatile uint32_t buf0, ctrl, buf1, info; };
enum : uint32_t { DONE = 1u << 31, LAST = 1u << 30, BUF = 2048, PIECE = 4096 };
struct Ring {
    uint32_t at;        // its registers: base, size, our index, the chip's index
    uint32_t count, size, next;
    Desc* desc;
    uint8_t* buf;
};
enum { TX_DATA, TX_CMD, TX_FW, RX_EARLY, RX_EVENT, RX_DATA, RINGS };
static Ring g_ring[RINGS];

static bool ringAlloc(int i, uint32_t at, uint32_t count, uint32_t size) {
    Ring& r = g_ring[i];
    if (!r.desc) {
        uint8_t* p = static_cast<uint8_t*>(kmalloc(count * (sizeof(Desc) + size) + 64));
        if (!p) return false;
        p += -reinterpret_cast<uintptr_t>(p) & 63;
        r.desc = reinterpret_cast<Desc*>(p);
        r.buf = p + count * sizeof(Desc);
        r.at = at; r.count = count; r.size = size;
    }
    return true;
}
static uint32_t dma(const void* p) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p)); }
static uint8_t* bufferOf(Ring& r, uint32_t i) { return r.buf + i * r.size; }
static void ringStart(int i) {
    Ring& r = g_ring[i];
    memset(r.desc, 0, r.count * sizeof(Desc));
    if (i >= RX_EARLY) for (uint32_t k = 0; k < r.count; k++) { r.desc[k].buf0 = dma(bufferOf(r, k)); r.desc[k].ctrl = r.size << 16; }
    wr(r.at, dma(r.desc));
    wr(r.at + 4, r.count);
    r.next = rd(r.at + 12);
    if (r.next >= r.count) r.next = 0;
    wr(r.at + 8, i >= RX_EARLY ? (r.next + r.count - 1) % r.count : r.next);
}
// Queue what is in the current buffer of a sending ring.
static bool ringSend(Ring& r, uint32_t len) {
    Desc& d = r.desc[r.next];
    d.buf0 = dma(bufferOf(r, r.next));
    d.buf1 = 0;
    d.info = 0;
    d.ctrl = len << 16 | LAST;
    uint32_t next = (r.next + 1) % r.count;
    r.next = next;
    asm volatile("" ::: "memory");
    wr(r.at + 8, next);
    return true;
}
static bool ringRoom(Ring& r, uint32_t ms) { return waitFor(ms, [&] { return (r.next + 1) % r.count != rd(r.at + 12); }); }

// ---------------------------------------------------------------------------
// What the chip tells us
// ---------------------------------------------------------------------------
enum { EV_HEAD = 36 }; // the header of an answer
static uint8_t g_mac[6];
static bool g_running;
static uint8_t g_seq;
static struct { uint8_t data[BUF]; uint32_t len; uint8_t seq; bool got; } g_answer;
static bool g_scanDone, g_onChannel;
static uint8_t g_scanSeq;
static uint32_t g_txBusy[2];    // frames whose buffers the chip still uses

static AccessPoint g_peer;       // whom we talk to
static bool g_havePeer;
static bool g_holding;           // asked the firmware to stay on a channel
// Frames that arrive while a command waits for its answer.
static struct { uint8_t data[4][512]; uint16_t len[4]; uint32_t count; } g_kept;

static struct { AccessPoint* aps; uint8_t* count; uint8_t max; } g_list; // while scanning

// Find the 802.11 frame behind the receive header. 0 = nothing usable.
static uint32_t findFrame(const uint8_t* p, uint32_t len, const uint8_t** frame, uint8_t* channel, int8_t* rssi) {
    if (len < 24) return 0;
    uint32_t d1 = get32(p + 4), d2 = get32(p + 8), d3 = get32(p + 12);
    // Bad checksum, second band, translated header, broken aggregate, too long.
    if ((d1 & (1u << 27 | 1u << 28)) || (d2 & (1u << 13 | 1u << 23 | 1u << 24))) return 0;
    *channel = static_cast<uint8_t>(d3 >> 8);
    *rssi = -90;
    uint32_t at = 24;
    if (d1 & 1u << 14) at += 16;
    if (d1 & 1u << 11) at += 16;
    if (d1 & 1u << 12) at += 8;
    if (d1 & 1u << 13) {
        uint32_t signal = at + 4;
        at += 8;
        if (d1 & 1u << 15) { signal = at + 24; at += 72; }
        if (at > len) return 0;
        int best = -128;
        for (int i = 0; i < 2; i++) { // the two antennas
            int v = (static_cast<int>(p[signal + static_cast<uint32_t>(i)]) - 220) / 2;
            if (v < 0 && v > best) best = v;
        }
        if (best > -128) *rssi = static_cast<int8_t>(best);
    }
    at += 2 * (d2 >> 14 & 3);
    uint32_t total = get16(p);
    if (total > len) total = len;
    if (at + 24 > total) return 0;
    *frame = p + at;
    return total - at;
}

static void event(const uint8_t* p, uint32_t len) {
    if (len < EV_HEAD) return;
    uint8_t id = p[28], seq = p[29];
    if (p[30] & 4) { // unasked, new style
        if (id == 0x27 && len >= EV_HEAD + 4 + 8) g_onChannel = true;
        return;
    }
    if (id == 0x0D) { if (len > EV_HEAD && (p[EV_HEAD] & 0x7F) == g_scanSeq) g_scanDone = true; return; }
    if (id == 0xF0) { Serial::writeString("[mt7922] the firmware crashed\n"); g_running = false; return; }
    if (!seq || id == 0x23 || id == 0x13 || id == 0x0F || id == 0x27 || id == 0x07 || id == 0x96) return;
    if (len > sizeof(g_answer.data)) len = sizeof(g_answer.data);
    memcpy(g_answer.data, p, len);
    g_answer.len = len;
    g_answer.seq = seq;
    g_answer.got = true;
}
static void sent(const uint8_t* p, uint32_t len) { // these frames are done
    uint32_t count = get16(p + 2) & 0x3FF;
    for (uint32_t i = 0; i < count && 8 + i * 4 + 4 <= len; i++) {
        uint32_t v = get32(p + 8 + i * 4);
        if (v & 1u << 31) { count++; continue; } // names the station
        uint32_t id = v >> 16 & 0x7FFF;
        if (id < 64) g_txBusy[id / 32] &= ~(1u << (id % 32));
    }
}

// Take one buffer from the chip. Frames are copied to out; returns their length.
static uint32_t takeOne(Ring& r, uint8_t* out, uint32_t cap, bool* any) {
    Desc& d = r.desc[r.next];
    uint32_t ctrl = d.ctrl, n = 0;
    if (!(ctrl & DONE)) return 0;
    *any = true;
    const uint8_t* p = bufferOf(r, r.next);
    uint32_t len = ctrl >> 16 & 0x3FFF;
    if (len > r.size) len = r.size;
    if ((ctrl & LAST) && len >= 8) {
        uint32_t type = get32(p) >> 27, flag = get32(p) >> 16 & 0xF;
        const uint8_t* f;
        uint8_t channel;
        int8_t rssi;
        if (type == 6) sent(p, len);
        else if (type == 7 && flag != 1) event(p, len);
        else if (type == 2 || type == 7 || type == 8) {
            n = findFrame(p, len, &f, &channel, &rssi);
            if (n && g_list.aps) staBeacon(f, static_cast<uint16_t>(n), channel, rssi, g_list.aps, *g_list.count, g_list.max);
            if (!out && n && n <= sizeof(g_kept.data[0]) && g_kept.count < 4 && g_havePeer && f[0] != 0x80 && !memcmp(f + 10, g_peer.bssid, 6)) {
                memcpy(g_kept.data[g_kept.count], f, n);
                g_kept.len[g_kept.count++] = static_cast<uint16_t>(n);
            }
            if (n > cap) n = 0;
            if (n) memcpy(out, f, n);
        }
    }
    d.buf0 = dma(p);
    d.info = 0;
    d.ctrl = r.size << 16;
    asm volatile("" ::: "memory");
    wr(r.at + 8, r.next);
    r.next = (r.next + 1) % r.count;
    return n;
}
static void drain() {
    for (int i = RX_EARLY; i < RINGS; i++)
        for (int k = 0; k < 64; k++) { bool any = false; takeOne(g_ring[i], nullptr, 0, &any); if (!any) break; }
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------
enum : uint32_t { PLAIN = 0, CE = 1u << 18, UNI = 1u << 17, EXT = 0xED, WAIT = 1u << 20 };
// Returns false when the firmware does not answer (or, for UNI, says no).
static bool command(uint32_t cmd, uint32_t ext, const void* data, uint32_t len) {
    Ring& r = g_ring[TX_CMD];
    uint32_t head = cmd & UNI ? 48 : 64;
    if (head + len > r.size || !ringRoom(r, 500)) return false;
    if (!(++g_seq & 15)) g_seq++;
    uint8_t seq = g_seq & 15, *p = bufferOf(r, r.next);
    memset(p, 0, head);
    put32(p, (head + len) | 2u << 23 | 0x20u << 25);
    put32(p + 4, 1u << 31 | 1u << 16);
    put16(p + 32, head + len - 32);
    if (cmd & UNI) {
        put16(p + 34, cmd & 0xFF);
        p[37] = 0xA0;
        p[39] = seq;
        p[43] = 7; // set, answer wanted
    } else {
        put16(p + 34, 0x8000);
        p[36] = static_cast<uint8_t>(cmd);
        p[37] = 0xA0;
        p[38] = ext || (cmd & CE) ? 1 : 3;
        p[39] = seq;
        p[41] = static_cast<uint8_t>(ext);
        p[43] = ext != 0;
    }
    if (len) memcpy(p + head, data, len);
    g_answer.got = false;
    ringSend(r, head + len);
    if (!(cmd & WAIT)) return true;
    bool ok = waitFor(3000, [&] { drain(); if (g_answer.got && g_answer.seq != seq) g_answer.got = false; return g_answer.got; });
    if (ok && (cmd & UNI)) ok = g_answer.len >= EV_HEAD + 8 && get32(g_answer.data + EV_HEAD + 4) == 0;
    if (!ok) {
        char text[80];
        formatText(text, sizeof(text), "[mt7922] command %x/%x failed\n", cmd & 0xFF, ext);
        Serial::writeString(text);
    }
    return ok;
}

// ---------------------------------------------------------------------------
// Firmware
// ---------------------------------------------------------------------------
static bool sendPieces(const uint8_t* p, uint32_t len) {
    Ring& r = g_ring[TX_FW];
    while (len) {
        uint32_t n = len < PIECE ? len : PIECE;
        if (!ringRoom(r, 500)) return false;
        memcpy(bufferOf(r, r.next), p, n);
        ringSend(r, n);
        p += n;
        len -= n;
    }
    return waitFor(500, [&] { return rd(r.at + 12) == r.next; });
}
static bool download(uint32_t address, const uint8_t* p, uint32_t len, uint32_t mode) {
    uint8_t q[12];
    put32(q, address);
    put32(q + 4, len);
    put32(q + 8, mode | 1u << 31);
    return command((address == 0x200000 || address == 0x900000 ? 5 : 1) | WAIT, 0, q, sizeof(q)) && sendPieces(p, len);
}
static const char* loadPatch(const Buffer& f) {
    const uint8_t* p = reinterpret_cast<const uint8_t*>(f.data);
    uint8_t q[4] = {1, 0, 0, 0};
    if (!command(0x10 | WAIT, 0, q, 4)) return "the chip does not answer";
    if (g_answer.data[EV_HEAD - 4] == 1) return nullptr; // it is there already
    if (g_answer.data[EV_HEAD - 4] != 2) return "the chip did not allow the patch";
    uint32_t parts = f.len >= 96 ? get32be(p + 44) : 0;
    bool ok = parts && parts < 32 && 96 + parts * 64 <= f.len;
    for (uint32_t i = 0; ok && i < parts; i++) {
        const uint8_t* s = p + 96 + i * 64;
        uint32_t from = get32be(s + 4), len = get32be(s + 16), key = get32be(s + 20), mode = 0;
        ok = (get32be(s) & 0xFFFF) == 2 && from <= f.len && len <= f.len - from;
        if (key != 0xFFFFFFFFu && key >> 24 == 1) mode = 1 | (key & 3) << 1 | 1 << 3;  // AES
        else if (key != 0xFFFFFFFFu && key >> 24 == 2) mode = 1 | 1 << 3 | 1 << 6;     // scrambled
        ok = ok && download(get32be(s + 12), p + from, len, mode);
    }
    memset(q, 0, 4);
    ok = ok && command(7 | WAIT, 0, q, 4);
    return command(0x10 | WAIT, 0, q, 4) && ok ? nullptr : "the first firmware file was not accepted";
}
static const char* loadMain(const Buffer& f) {
    const uint8_t* p = reinterpret_cast<const uint8_t*>(f.data);
    static const char bad[] = "the second firmware file was not accepted";
    if (f.len < 36) return bad;
    uint32_t parts = p[f.len - 36 + 2], start = 0, from = 0;
    if (!parts || 36 + parts * 40 > f.len) return bad;
    const uint8_t* list = p + f.len - 36 - parts * 40;
    for (uint32_t i = 0; i < parts; i++) {
        const uint8_t* s = list + i * 40;
        uint32_t address = get32(s + 16), len = get32(s + 20);
        uint8_t kind = s[24];
        if (len > static_cast<uint32_t>(list - p) - from) return bad;
        if (!(kind & 1 << 6)) {
            if (kind & 1 << 5) start = address;
            uint32_t mode = (kind & 1 ? 1 | 1 << 3 : 0) | (kind & 6) | (kind & 1 << 4 ? 1 << 6 : 0);
            if (!download(address, p + from, len, mode)) return bad;
        }
        from += len;
    }
    uint8_t q[8];
    put32(q, start ? 1 : 0);
    put32(q + 4, start);
    if (!command(2 | WAIT, 0, q, 8)) return bad;
    return waitFor(1500, [] { return (rd(FW_STATE) & 3) == 3; }) ? nullptr : "the firmware did not start";
}

// ---------------------------------------------------------------------------
// Start
// ---------------------------------------------------------------------------
static bool takeOver() {
    for (int i = 0; i < 10; i++) {
        wr(OWNER, 2);
        pitSleepMs(3);
        if (waitFor(50, [] { return !(rd(OWNER) & 4); })) return true;
    }
    return false;
}
static bool stopDma() {
    change(DMA_CONFIG, 1u | 1u << 2 | 1u << 15 | 1u << 28 | 1u << 27 | 1u << 21, 0);
    if (!waitFor(100, [] { return !(rd(DMA_CONFIG) & (1u << 1 | 1u << 3)); })) return false;
    change(DMA_EXT0, 1u << 6, 0);
    change(SCHEDULER, 0, 1u << 28);
    change(DMA_RESET, 3u << 4, 0);
    change(DMA_RESET, 0, 3u << 4);
    return true;
}
static void startDma() {
    // Where each ring keeps its next descriptors inside the chip.
    static const uint8_t rx[] = {0, 2, 3, 4, 5}, tx[] = {0, 1, 2, 3, 4, 5, 6, 16, 17};
    uint32_t at = 0;
    for (uint8_t i : rx) { wr(DMA_RX_EXT + i * 4u, at << 16 | 4); at += 0x40; }
    for (uint8_t i : tx) { if (i == 16) at = 0x340; wr(DMA_TX_EXT + i * 4u, at << 16 | 4); at += 0x40; }
    wr(DMA_RESET_TX, 0xFFFFFFFFu);
    wr(DMA_DELAY, 0);
    change(DMA_CONFIG, 0, 1u << 6 | 1u << 12 | 1u << 30 | 1u << 28 | 3u << 4 | 1u << 11 | 1u << 13 | 1u << 15 | 1u << 21);
    change(DMA_CONFIG, 0, 1u | 1u << 2);
    change(NEED_REINIT, 0, 2);
}
static void clearCounters(uint32_t station) {
    change(WTBL_UPDATE, 0x3FF, station | 1u << 12);
    waitFor(5, [] { return !(rd(WTBL_UPDATE) & 1u << 31); });
}

enum { STATION = 1, SHARED = 19 }; // table entries: the access point, and broadcasts

static uint8_t* tlv(uint8_t* p, uint32_t& n, uint32_t tag, uint32_t len) {
    uint8_t* t = p + n;
    memset(t, 0, len);
    put16(t, tag);
    put16(t + 2, len);
    n += len;
    return t;
}
static uint32_t phyMode(const AccessPoint& ap) { return ap.channel > 14 ? 1 : 2 | 4; }

static bool interfaceUp(bool on) {
    uint8_t dev[16] = {}, bss[36] = {};
    uint32_t n = 4;
    uint8_t* t = tlv(dev, n, 0, 12);
    t[4] = on;
    memcpy(t + 6, g_mac, 6);
    n = 4;
    t = tlv(bss, n, 0, 32);
    t[4] = on;
    put32(t + 8, 1u | 1u << 16); // we are a station
    t[12] = 1;                   // not connected
    put16(t + 20, SHARED);
    put16(t + 26, SHARED);
    return on ? command(1 | UNI | WAIT, 0, dev, sizeof(dev)) && command(2 | UNI | WAIT, 0, bss, sizeof(bss))
              : command(2 | UNI | WAIT, 0, bss, sizeof(bss)) && command(1 | UNI | WAIT, 0, dev, sizeof(dev));
}

static const char* bringUp(uint16_t device) {
    static const char dead[] = "the chip does not answer";
    g_havePeer = g_holding = false;
    g_kept.count = 0;
    // Hand the chip to its firmware and take it back: that wakes it.
    for (int i = 0; i < 10; i++) { wr(OWNER, 1); if (waitFor(50, [] { return (rd(OWNER) & 4) != 0; })) break; }
    if (!takeOver()) return dead;
    uint32_t chip = rd(windowTo(0x70010200));
    char text[96];
    formatText(text, sizeof(text), "[mt7922] chip %x revision %x\n", chip & 0xFFFF, rd(windowTo(0x70010204)) & 0xFF);
    Serial::writeString(text);
    if (chip == 0xFFFFFFFFu || !chip) return dead;

    Buffer patch, code;
    bool seven = device == 0x7961 || device == 0x0608;
    const char* why = nullptr;
    if (!FirmwareLoader::loadAll(seven ? "WIFI_MT7961_patch_mcu_1_2_hdr.bin" : "WIFI_MT7922_patch_mcu_1_1_hdr.bin", patch) ||
        !FirmwareLoader::loadAll(seven ? "WIFI_RAM_CODE_MT7961_1.bin" : "WIFI_RAM_CODE_MT7922_1.bin", code))
        why = "its firmware is missing; run `make wifi-firmware` before building";

    if (!why) {
        change(windowTo(0x18000140), 1, 0); // reset the Wi-Fi half
        pitSleepMs(50);
        change(windowTo(0x18000140), 0, 1);
        if (!waitFor(500, [] { return (rd(windowTo(0x18000140)) & 1u << 4) != 0; })) why = "the chip did not reset";
    }
    if (!why) {
        wr(DMA_INT, 0); // we look for ourselves
        wr(PCIE_INT, 0xFF);
        if (!ringAlloc(TX_DATA, DMA_TX, 64, BUF) || !ringAlloc(TX_CMD, DMA_TX + 17 * 16, 16, BUF) || !ringAlloc(TX_FW, DMA_TX + 16 * 16, 8, PIECE) ||
            !ringAlloc(RX_EARLY, DMA_RX, 8, BUF) || !ringAlloc(RX_EVENT, DMA_RX + 4 * 16, 32, BUF) || !ringAlloc(RX_DATA, DMA_RX + 2 * 16, 128, BUF)) why = "out of memory";
        else if (!stopDma()) why = "the chip did not stop its transfers";
    }
    if (!why) {
        for (int i = 0; i < RINGS; i++) ringStart(i);
        g_txBusy[0] = g_txBusy[1] = 0;
        startDma();
        wr(NORMAL_MODE, 0);
        wr(windowTo(0x18060010), 2);
        if (!waitFor(500, [] { return !(rd(windowTo(0x18060010)) & 1); })) why = dead;
    }
    if (!why) {
        change(PCIE_PM, 0, 1u << 8);
        why = loadPatch(patch);
        if (!why) why = loadMain(code);
    }
    patch.release();
    code.release();
    if (why) return why;

    static const char odd[] = "the firmware gave an unexpected answer";
    if (!command(0x8A | CE | WAIT, 0, nullptr, 0)) return odd; // what it can do
    // As with the wired card, the real address never goes on the air.
    memcpy(g_mac, getSpoofProfile().mac, 6); // the same made-up one that `sys identity` shows

    uint8_t q[328] = {};
    static const char awake[] = "KeepFullPwr 1";
    memcpy(q + 8, awake, sizeof(awake));
    command(0xCA | CE, 0, q, sizeof(q));
    q[0] = 0; q[1] = 1; q[2] = q[3] = 0; // calibration data from the chip itself
    if (!command(EXT | WAIT, 0x21, q, 4)) return odd;
    change(MDP_DCR1, 0xFFF8, 1536 << 3);
    for (uint32_t i = 0; i < 20; i++) clearCounters(i);
    for (uint32_t band = 0; band < 2; band++) change(DMA_DCR0 + band * 0x80000, 0xFFF8 | 1u << 23, 1536 << 3);
    memset(q, 0, 12);
    q[0] = 1; put32(q + 4, 0x92B); put32(q + 8, 2);
    if (!command(EXT | WAIT, 0x3E, q, 12)) return odd;
    memset(q, 0, 4);
    q[0] = 1; // radio on
    if (!command(EXT | WAIT, 0x46, q, 4)) return odd;

    // Channels: "world" rules, so no probing where a country may forbid it.
    static const uint8_t channels[] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 36, 40, 44, 48, 52, 56, 60, 64, 100, 104, 108, 112, 116, 120, 124, 128, 132, 136, 140, 144, 149, 153, 157, 161, 165};
    memset(q, 0, sizeof(q));
    q[0] = q[1] = '0';
    q[5] = q[6] = 3;
    q[8] = 13;
    q[9] = sizeof(channels) - 13;
    for (uint32_t i = 0; i < sizeof(channels); i++) { put16(q + 12 + i * 8, channels[i]); put32(q + 16 + i * 8, i < 11 ? 0 : 2); }
    command(0x0F | CE, 0, q, 12 + sizeof(channels) * 8);
    memset(q, 0, 76);
    q[0] = q[1] = 1; q[3] = 2; q[4] = 3; // channel 1, two antennas
    if (!command(EXT | WAIT, 0x4E, q, 76)) return odd;
    if (!interfaceUp(true)) return odd;
    clearCounters(SHARED);
    memset(q, 0, 68);
    q[4] = 1;
    put32(q + 8, 1u << 31); // everything for us, nothing broken
    command(0x0A | CE, 0, q, 68);
    return nullptr;
}

bool mt7922Match(uint16_t vendor, uint16_t device) {
    return vendor == 0x14C3 && (device == 0x7922 || device == 0x0616 || device == 0x7961 || device == 0x0608);
}
const char* mt7922Start(uintptr_t regs, uint16_t device) {
    if (g_running) return nullptr;
    g_regs = regs;
    const char* why = bringUp(device);
    if (why && g_ring[TX_DATA].desc) stopDma();
    g_running = !why;
    return why;
}
void mt7922Mac(uint8_t mac[6]) { memcpy(mac, g_mac, 6); }

// ---------------------------------------------------------------------------
// Scan
// ---------------------------------------------------------------------------
const char* mt7922Scan(AccessPoint* aps, uint8_t& count, uint8_t max) {
    static uint8_t q[1186];
    // Two rounds: ask on the channels where that is allowed everywhere, then
    // only listen on the others.
    static const uint8_t listen[] = {12, 13, 36, 40, 44, 48, 52, 56, 60, 64, 100, 104, 108, 112, 116, 120, 124, 128, 132, 136, 140, 144, 149, 153, 157, 161, 165};
    g_list.aps = aps; g_list.count = &count; g_list.max = max;
    const char* why = nullptr;
    for (int round = 0; round < 2 && !why && !interruptRequested(); round++) {
        memset(q, 0, sizeof(q));
        g_scanSeq = (g_scanSeq + 1) & 0x7F;
        q[0] = g_scanSeq;
        q[2] = round == 0;      // ask, or only listen
        q[3] = 1;               // for any name
        q[5] = round == 0 ? 2 : 0;
        q[6] = 1 << 5;
        q[7] = 1;
        uint32_t n = round == 0 ? 11 : sizeof(listen);
        q[158] = 4;
        q[159] = static_cast<uint8_t>(n);
        for (uint32_t i = 0; i < n; i++) {
            uint8_t ch = round == 0 ? static_cast<uint8_t>(i + 1) : listen[i];
            q[160 + i * 2] = ch > 14 ? 2 : 1;
            q[161 + i * 2] = ch;
        }
        put16(q + 224, staRates(q + 226, false));
        g_scanDone = false;
        if (!command(3 | CE, 0, q, sizeof(q))) { why = "the card does not take commands any more"; break; }
        uint32_t start = timerMillis();
        while (!g_scanDone && g_running && timerMillis() - start < 12000 && !interruptRequested()) { drain(); cpuRelax(); }
        if (g_scanDone) continue;
        uint8_t stop[4] = {g_scanSeq, 0, 0, 0};
        command(0x1B | CE, 0, stop, 4);
        if (!interruptRequested()) why = g_running ? "the card did not finish the scan" : "the card's firmware crashed; try again";
    }
    g_list.aps = nullptr;
    return why;
}

// ---------------------------------------------------------------------------
// Station
// ---------------------------------------------------------------------------
// The firmware's record of a peer. state: 0 before, 2 after joining.
static bool stationRecord(const AccessPoint& ap, bool shared, uint8_t state, uint16_t aid, bool on) {
    uint8_t q[200];
    uint32_t n = 8, parts = 0;
    memset(q, 0, 8);
    q[1] = shared ? SHARED : STATION;
    q[4] = 1;
    q[5] = shared ? 0x0E : 0;
    if (!shared) {
        uint8_t* t = tlv(q, n, 0, 20);
        put32(t + 4, 2u | 1u << 16); // it is an access point
        t[8] = on ? 2 : 0;
        put16(t + 10, aid);
        memcpy(t + 12, ap.bssid, 6);
        put16(t + 18, on && state == 0 ? 3 : 1);
        parts++;
        if (on) {
            bool five = ap.channel > 14;
            t = tlv(q, n, 0x15, 12);
            put16(t + 4, five ? 0x15 : 0x0F);           // the basic rates of staRates()
            t[6] = five ? 1 << 3 : 1 | 1 << 1;          // OFDM, or DSSS and ERP
            t[9] = static_cast<uint8_t>(2 * ap.rssi + 220);
            t = tlv(q, n, 1, 16);
            put16(t + 4, 0xFFu << 6 | (five ? 0 : 0xF)); // rates to choose from
            t = tlv(q, n, 7, 12);
            t[8] = state;
            parts += 3;
        }
    }
    uint32_t outer = n;
    uint8_t* w = tlv(q, n, 13, 12);
    w[4] = shared ? SHARED : STATION;
    w[5] = 1; // start from scratch
    parts++;
    if (on) {
        uint8_t* t = tlv(q, n, 0, 20);
        memcpy(t + 4, ap.bssid, 6);
        t[10] = shared ? 0x0E : 0;
        put16(t + 16, aid);
        t = tlv(q, n, 1, 12);
        t[5] = t[6] = t[7] = 1;
        t = tlv(q, n, 6, 8);
        t[4] = 1; t[6] = 1; // leave received headers as they are
        if (!shared) tlv(q, n, 13, 8);
        put16(w + 6, shared ? 3 : 4);
    }
    put16(w + 2, n - outer);
    put16(q + 2, parts);
    return command(3 | UNI | WAIT, 0, q, n);
}

static void letGo() {
    if (!g_holding) return;
    g_holding = false;
    uint8_t q[16] = {};
    uint32_t n = 4;
    uint8_t* t = tlv(q, n, 1, 12);
    t[5] = 1; t[6] = 0xFF;
    command(0x27 | UNI, 0, q, n);
}
static bool tune(void*, const AccessPoint& ap, bool join) {
    if (!g_running || !join) return false;
    mt7922Leave();
    bool two = ap.channel <= 14;
    // Timing: short interframe gap and slot of the band.
    change(ARB_SCR, 0, 3u << 8);
    wr(TMAC + 0x90, 231 | 48u << 16);
    wr(TMAC + 0x94, 60 | 28u << 16);
    wr(TMAC + 0xA4, 360 | 2u << 10 | (two ? 10u : 16u) << 16 | 9u << 24);
    change(ARB_SCR, 3u << 8, 0);
    if (!stationRecord(ap, false, 0, 0, true)) return false;
    clearCounters(STATION);
    g_peer = ap;
    g_havePeer = true;
    uint8_t q[28] = {};
    uint32_t n = 4;
    uint8_t* t = tlv(q, n, 0, 24);
    t[5] = 1;
    t[6] = t[10] = t[13] = ap.channel;
    t[8] = two ? 1 : 2;
    put32(t + 16, 8000);
    t[20] = 0xFF;
    g_onChannel = false;
    g_holding = true;
    if (!command(0x27 | UNI, 0, q, n)) return false;
    return waitFor(4000, [] { drain(); return g_onChannel; });
}
static bool associated(void*, const AccessPoint& ap, uint16_t aid) {
    uint8_t q[44] = {};
    uint32_t n = 4;
    uint8_t* t = tlv(q, n, 0, 32);
    t[4] = 1;
    put32(t + 8, 1u | 1u << 16);
    memcpy(t + 14, ap.bssid, 6);
    put16(t + 20, SHARED);
    put16(t + 22, ap.beaconInterval);
    t[24] = ap.dtim ? ap.dtim : 1;
    t[25] = static_cast<uint8_t>(phyMode(ap));
    put16(t + 26, SHARED);
    put16(t + 28, ap.channel > 14 ? 1 << 3 : 1 | 1 << 1);
    tlv(q, n, 15, 8); // no priorities
    if (!command(2 | UNI | WAIT, 0, q, n)) return false;
    memset(q, 0, sizeof(q));
    n = 4;
    t = tlv(q, n, 2, 16);
    t[4] = t[5] = ap.channel;
    t[8] = 2; t[9] = 3; t[10] = 1; // antennas: how many to send with, which to listen with
    t[13] = ap.channel > 14;
    if (!command(2 | UNI | WAIT, 0, q, n)) return false;
    uint8_t access[44] = {};
    for (int i = 0; i < 4; i++) { put16(access + i * 10, 15); put16(access + i * 10 + 2, 1023); put16(access + i * 10 + 6, 2); }
    command(0x1D | CE, 0, access, sizeof(access));
    if (!stationRecord(ap, false, 2, aid, true) || !stationRecord(ap, true, 2, aid, true)) return false;
    uint8_t stay[4] = {};
    command(0x17 | CE, 0, stay, 4); // no power saving
    letGo();
    return true;
}
void mt7922Leave() {
    if (!g_havePeer) return;
    letGo();
    g_havePeer = false;
    g_kept.count = 0;
    if (!g_running) return;
    stationRecord(g_peer, false, 0, 0, false);
    interfaceUp(false);
    interfaceUp(true);
}

static bool send(void*, const uint8_t* frame, uint16_t len) {
    Ring& r = g_ring[TX_DATA];
    if (!g_running || len < 24 || len > BUF - 64) return false;
    uint32_t id = r.next;
    // The chip reads the frame from here later, so wait until it is done.
    if (g_txBusy[id / 32] & 1u << (id % 32)) {
        drain();
        uint32_t start = timerMillis();
        while ((g_txBusy[id / 32] & 1u << (id % 32)) && timerMillis() - start < 100) drain();
    }
    if (!ringRoom(r, 50)) return false;
    uint8_t* p = bufferOf(r, id);
    memset(p, 0, 64);
    memcpy(p + 64, frame, len);
    uint32_t type = frame[0] >> 2 & 3, sub = frame[0] >> 4;
    bool data = type == 2, group = frame[4] & 1;
    uint32_t head = data && (sub & 8) ? 26 : 24;
    bool keyMessage = data && len > 32 && frame[30] == 0x88 && frame[31] == 0x8E && !(frame[1] & 0x40);
    bool slow = !data || group || keyMessage; // at the lowest rate
    put32(p, (32u + len) | (data ? 1u : 0x10u) << 25);
    put32(p + 4, 1u << 31 | STATION | 2u << 16 | (head / 2) << 11);
    put32(p + 8, type << 4 | sub | (group ? 1u << 10 : 0) | (slow ? 1u << 31 | 1u << 13 : 0));
    put32(p + 12, 15u << 11 | (slow ? 1u << 28 : 0));
    if (slow) put32(p + 24, 1u << 2 | (g_peer.channel > 14 ? 0x4Bu : 0u) << 16);
    put32(p + 28, type << 20 | sub << 16);
    put16(p + 32, 0x8000 | id);
    put32(p + 40, dma(p + 64));
    put16(p + 44, 0x8000u | len);
    g_txBusy[id / 32] |= 1u << (id % 32);
    return ringSend(r, 64);
}
static uint16_t receive(void*, uint8_t* out, uint16_t cap) {
    if (!g_running) return 0;
    if (g_kept.count) {
        uint16_t n = g_kept.len[0];
        if (n > cap) n = 0;
        memcpy(out, g_kept.data[0], n);
        g_kept.count--;
        memmove(g_kept.data[0], g_kept.data[1], g_kept.count * sizeof(g_kept.data[0]));
        memmove(&g_kept.len[0], &g_kept.len[1], g_kept.count * sizeof(g_kept.len[0]));
        if (n) return n;
    }
    for (int i = RX_EARLY; i < RINGS; i++) {
        for (int k = 0; k < 64; k++) {
            bool any = false;
            uint32_t n = takeOne(g_ring[i], out, cap, &any);
            if (n) return static_cast<uint16_t>(n);
            if (!any) break;
        }
    }
    return 0;
}
void mt7922Ops(StaOps& ops) { ops = StaOps{nullptr, send, receive, tune, associated}; }
