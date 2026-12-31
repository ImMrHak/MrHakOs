#include <iwlwifi.hpp>
#include <firmware.hpp>
#include <heap.hpp>
#include <interrupts.hpp>
#include <serial.hpp>
#include <spoof.hpp>
#include <wireless.hpp>
#include <string.hpp>
#include <text.hpp>

// Intel publishes no manual. Registers, message layouts and the order of things
// follow what the OpenBSD drivers iwm(4) and iwx(4) do with these chips.
//
// The chip runs its own firmware. We send it commands and frames through rings
// in memory, and it fills one ring with answers, events and received frames.
// Three kinds of chip differ in how they start:
//   old   (7000, 8000, 9000): we copy the firmware in piece by piece, and the
//         7000/8000/9000 want one round just for calibrating the radio
//   new   (22000 = AX200/AX201): the chip fetches the firmware by itself from a
//         table that we leave in memory
//   AX210 (AX210/AX211): the same with another table and a small start program
namespace {

#ifdef INTEL_MODEL // the host test replaces the chip
}
uint32_t modelRead(uint32_t off);
void modelWrite(uint32_t off, uint32_t v);
namespace {
uintptr_t g_regs;
uint32_t rd(uint32_t o) { return modelRead(o); }
void wr(uint32_t o, uint32_t v) { modelWrite(o, v); }
#else
uintptr_t g_regs;
uint32_t rd(uint32_t o) { return *reinterpret_cast<volatile uint32_t*>(g_regs + o); }
void wr(uint32_t o, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(g_regs + o) = v; }
#endif
void change(uint32_t o, uint32_t clear, uint32_t set) { wr(o, (rd(o) & ~clear) | set); }

template <typename F> bool waitFor(uint32_t ms, F ready) {
    for (int i = 0; i < 50; i++) if (ready()) return true;
    for (uint32_t i = 0; i < ms; i++) { pitSleepMs(1); if (ready()) return true; }
    return false;
}
void put16(uint8_t* p, uint32_t v) { p[0] = static_cast<uint8_t>(v); p[1] = static_cast<uint8_t>(v >> 8); }
void put32(uint8_t* p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }
uint32_t get16(const uint8_t* p) { return p[0] | static_cast<uint32_t>(p[1]) << 8; }
uint32_t get32(const uint8_t* p) { return get16(p) | get16(p + 2) << 16; }
uint32_t dma(const void* p) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p)); } // kmalloc stays below 4 GiB
uint32_t least(uint32_t a, uint32_t b) { return a < b ? a : b; }
void barrier() { asm volatile("" ::: "memory"); }

// ---------------------------------------------------------------------------
// The cards
// ---------------------------------------------------------------------------
enum { NEW = 22, AX210 = 210 };
enum : uint8_t { HOST_INT = 1, SDP = 2, INSIDE = 4, SHARED_CLOCK = 8, QUICK_XTAL = 16 };
struct Card {
    uint16_t id;
    uint8_t family;
    uint8_t flags;      // INSIDE: half of the chip sits in the processor's chipset
    uint16_t latency;   // how long its clock takes to start
    const char* name;
    const char* file;   // null: depends on the revision
};
const Card CARDS[] = {
    {0x08B1, 7, HOST_INT, 0, "Intel Wireless 7260", "7260-17"}, {0x08B2, 7, HOST_INT, 0, "Intel Wireless 7260", "7260-17"},
    {0x08B3, 7, HOST_INT, 0, "Intel Wireless 3160", "3160-17"}, {0x08B4, 7, HOST_INT, 0, "Intel Wireless 3160", "3160-17"},
    {0x3165, 7, 0, 0, "Intel Wireless 3165", "7265D-29"}, {0x3166, 7, 0, 0, "Intel Wireless 3165", "7265D-29"},
    {0x24FB, 7, SDP, 0, "Intel Wireless 3168", "3168-29"},
    {0x095A, 7, 0, 0, "Intel Wireless 7265", nullptr}, {0x095B, 7, 0, 0, "Intel Wireless 7265", nullptr},
    {0x24F3, 8, 0, 0, "Intel Wireless 8260", "8000C-36"}, {0x24F4, 8, 0, 0, "Intel Wireless 8260", "8000C-36"},
    {0x24FD, 8, 0, 0, "Intel Wireless 8265", "8265-36"},
    {0x2526, 9, 0, 0, "Intel Wireless 9260", "9260-th-b0-jf-b0-46"},
    {0x9DF0, 9, INSIDE, 650, "Intel Wireless 9560", "9000-pu-b0-jf-b0-46"}, {0xA370, 9, INSIDE, 650, "Intel Wireless 9560", "9000-pu-b0-jf-b0-46"},
    {0x30DC, 9, INSIDE, 650, "Intel Wireless 9560", "9000-pu-b0-jf-b0-46"},
    {0x31DC, 9, INSIDE | SHARED_CLOCK, 670, "Intel Wireless 9560", "9000-pu-b0-jf-b0-46"},
    {0x2723, NEW, 0, 0, "Intel Wi-Fi 6 AX200", "cc-a0-77"},
    {0x02F0, NEW, INSIDE, 500, "Intel Wi-Fi 6 AX201", nullptr}, {0x06F0, NEW, INSIDE, 500, "Intel Wi-Fi 6 AX201", nullptr},
    {0x34F0, NEW, INSIDE, 1820, "Intel Wi-Fi 6 AX201", nullptr}, {0x3DF0, NEW, INSIDE, 1820, "Intel Wi-Fi 6 AX201", nullptr},
    {0x4DF0, NEW, INSIDE, 1820, "Intel Wi-Fi 6 AX201", nullptr},
    {0x43F0, NEW, INSIDE | QUICK_XTAL, 12000, "Intel Wi-Fi 6 AX201", nullptr}, {0xA0F0, NEW, INSIDE | QUICK_XTAL, 12000, "Intel Wi-Fi 6 AX201", nullptr},
    {0x2725, AX210, 0, 0, "Intel Wi-Fi 6E AX210", "ty-a0-gf-a0-77"},
    {0x51F0, AX210, INSIDE | QUICK_XTAL, 12000, "Intel Wi-Fi 6E AX211", nullptr}, {0x51F1, AX210, INSIDE | QUICK_XTAL, 12000, "Intel Wi-Fi 6E AX211", nullptr},
    {0x54F0, AX210, INSIDE | QUICK_XTAL, 12000, "Intel Wi-Fi 6E AX211", nullptr},
    {0x7A70, AX210, INSIDE | QUICK_XTAL, 12000, "Intel Wi-Fi 6E AX211", nullptr}, {0x7AF0, AX210, INSIDE | QUICK_XTAL, 12000, "Intel Wi-Fi 6E AX211", nullptr},
};
const Card* find(uint16_t id) {
    for (const Card& c : CARDS) if (c.id == id) return &c;
    return nullptr;
}
const Card* g_card;
uint32_t g_revision, g_radio;
bool fresh() { return g_card->family >= NEW; }      // fetches its firmware itself
bool many() { return g_card->family >= 9; }         // the newer way to receive

// ---------------------------------------------------------------------------
// Registers
// ---------------------------------------------------------------------------
enum : uint32_t {
    HW_CONFIG = 0, COALESCE = 4, INT = 8, INT_MASK = 0xC, FH_INT = 0x10, RESET = 0x20, CONTROL = 0x24, REVISION = 0x28, GIO = 0x3C,
    TABLE_AT = 0x40, GP1_CLEAR = 0x5C, MAILBOX = 0x88, RADIO_ID = 0x9C, SHADOW = 0xA8, LTR = 0xD4, CHICKEN = 0x100, TABLE3_AT = 0x118,
    START_AT = 0x120, START_SIZE = 0x128, HPET = 0x240, LINK_POWER = 0x250, MAC_ADDRESS = 0x380,
    MEM_READ = 0x40C, MEM_WRITE = 0x410, MEM_WDATA = 0x418, MEM_RDATA = 0x41C, PRPH_WRITE = 0x444, PRPH_READ = 0x448, PRPH_WDATA = 0x44C, PRPH_RDATA = 0x450,
    WRITE_INDEX = 0x460,
    CLOCK_READY = 1, INIT_DONE = 4, ACCESS = 8, SLEEPING = 0x10, RADIO_ON = 0x08000000,
    INT_FATAL = 1u << 29 | 1u << 25, INT_LOADED = 1u << 27,
    // through the second window
    APMG = 0x3000, CLOCK_CONTROL = 0xA04068, SCD = 0xA02C00, RFH = 0xA08000, RFH_CFG = 0xA09800, UREG = 0xA05C00, HPM = 0xA03400,
};
int g_locks;
bool lock() { // keep the chip awake while we reach into it
    if (g_locks++) return true;
    change(CONTROL, 0, ACCESS);
    if (waitFor(150, [] { return (rd(CONTROL) & (CLOCK_READY | SLEEPING)) == CLOCK_READY; })) return true;
    g_locks--;
    return false;
}
void unlock() { if (g_locks && !--g_locks) change(CONTROL, ACCESS, 0); }

uint32_t prphAt(uint32_t a) { return (a & (g_card->family >= AX210 ? 0xFFFFFF : 0xFFFFF)) | 3u << 24; }
uint32_t prph(uint32_t a) {
    if (!lock()) return 0;
    wr(PRPH_READ, prphAt(a));
    uint32_t v = rd(PRPH_RDATA);
    unlock();
    return v;
}
bool prphSet(uint32_t a, uint32_t v) {
    if (!lock()) return false;
    wr(PRPH_WRITE, prphAt(a));
    wr(PRPH_WDATA, v);
    unlock();
    return true;
}
bool prphChange(uint32_t a, uint32_t clear, uint32_t set) { return lock() && (prphSet(a, (prph(a) & ~clear) | set), unlock(), true); }
void prphSet64(uint32_t a, uint32_t v) { prphSet(a, v); prphSet(a + 4, 0); }
uint32_t upper(uint32_t a) { return a + (g_card->family >= AX210 ? 0x300000 : 0); } // the AX210 moved these
bool memorySet(uint32_t a, uint32_t words, uint32_t v = 0) {
    if (!lock()) return false;
    wr(MEM_WRITE, a);
    while (words--) wr(MEM_WDATA, v);
    unlock();
    return true;
}

// ---------------------------------------------------------------------------
// The firmware file
// ---------------------------------------------------------------------------
struct Section { uint32_t at; const uint8_t* data; uint32_t len; };
struct Image { Section s[80]; uint32_t n, paging; uint8_t calibration[8]; };
enum : uint32_t { SPLIT = 0xFFFFCCCC, PAGING = 0xAAAABBBB };
Image g_first, g_main;
uint8_t* g_file;
uint32_t g_api[4], g_can[4], g_phy, g_fileFlags, g_channelsMax, g_startLen, g_versionCount;
const uint8_t* g_startCode;
uint8_t g_versions[2048];
enum { API_MCC = 9, API_STATION_TYPE = 30, API_DWELL = 32, API_QUOTA = 38, API_DWELL2 = 42, API_NVM4 = 48, API_SCAN_CHANNELS = 58 };
enum { CAN_LAR = 1, CAN_UMAC_SCAN = 2, CAN_DQA = 12, CAN_MULTI_MCC = 29, CAN_LATENCY = 37, CAN_BIND2 = 39, CAN_TWO_RADIOS = 40, CAN_SHARE_TIME = 44, CAN_6GHZ = 48, CAN_PNVM_PARTS = 32, CAN_LAR3 = 73 };
bool has(const uint32_t* bits, uint32_t n) { return n < 128 && (bits[n / 32] >> (n % 32) & 1); }

// Which layout of a message this firmware speaks; 99 = it does not say.
uint32_t version(uint32_t group, uint32_t cmd, bool answer = false) {
    for (uint32_t i = 0; i < g_versionCount; i++) {
        const uint8_t* e = g_versions + i * 4;
        if (e[0] == cmd && e[1] == group) return e[answer ? 3 : 2];
    }
    return 99;
}
void section(Image& m, const uint8_t* p, uint32_t len) {
    if (len < 4 || m.n >= 80) return;
    m.s[m.n++] = Section{get32(p), p + 4, len - 4};
}
bool parse(const uint8_t* p, uint32_t len) {
    memset(&g_first, 0, sizeof(g_first));
    memset(&g_main, 0, sizeof(g_main));
    memset(g_api, 0, sizeof(g_api));
    memset(g_can, 0, sizeof(g_can));
    g_phy = g_fileFlags = g_startLen = g_versionCount = 0;
    g_startCode = nullptr;
    g_channelsMax = 40;
    if (len < 88 || get32(p) || get32(p + 4) != 0x0A4C5749) return false;
    uint32_t at = 88;
    while (at + 8 <= len) {
        uint32_t type = get32(p + at), n = get32(p + at + 4);
        const uint8_t* d = p + at + 8;
        if (n > len - at - 8) return false;
        uint32_t v = n >= 4 ? get32(d) : 0;
        switch (type) {
            case 18: g_fileFlags = v; break;
            case 19: section(g_main, d, n); break;
            case 20: section(g_first, d, n); break;
            case 22: if (n >= 12 && v < 2) memcpy((v ? g_first : g_main).calibration, d + 4, 8); break;
            case 23: g_phy = v; break;
            case 29: if (n >= 8 && v < 4) g_api[v] = get32(d + 4); break;
            case 30: if (n >= 8 && v < 4) g_can[v] = get32(d + 4); break;
            case 31: g_channelsMax = least(v, 67); break;
            case 32: g_main.paging = v; break;
            case 48: g_versionCount = least(n / 4, sizeof(g_versions) / 4); memcpy(g_versions, d, g_versionCount * 4); break;
            case 52: g_startCode = d; g_startLen = n; break;
            default: break;
        }
        uint32_t step = 8 + ((n + 3) & ~3u);
        if (step > len - at) break;
        at += step;
    }
    return g_main.n > 0;
}
bool loadFile(const char* file, const char* ending, uint8_t*& out, uint32_t& len) {
    char name[64];
    formatText(name, sizeof(name), "iwlwifi-%s%s", file, ending);
    Buffer f;
    bool ok = FirmwareLoader::loadAll(name, f) && f.len;
    if (ok) {
        kfree(out);
        out = static_cast<uint8_t*>(kmallocAny(f.len));
        ok = out != nullptr;
        if (ok) memcpy(out, f.data, f.len);
        len = static_cast<uint32_t>(f.len);
    }
    f.release();
    return ok;
}

// ---------------------------------------------------------------------------
// Rings
// ---------------------------------------------------------------------------
enum : uint32_t { PAGE = 4096, ENTRIES = 256, SLOTS = 64, SLOT = 2560, BIG = 4352, QUEUES = 31 };
struct Queue {
    uint8_t* desc;
    uint8_t* sizes;     // new chips: how long each frame is (old ones: g_sizes)
    uint32_t id, next, done, count;
};
Queue g_cmd, g_data, g_aux;
Queue* const ALL[] = {&g_cmd, &g_data, &g_aux};
uint8_t *g_cmdBuf, *g_slots, *g_rxBuf, *g_rxFree, *g_rxUsed, *g_status, *g_sizes, *g_keepWarm, *g_piece, *g_table;
uint32_t g_rxNext, g_rxAt;

uint8_t* area(uint32_t size, uint32_t align) { // never given back; the chip may still write there
    uint8_t* p = static_cast<uint8_t*>(kmalloc(size + align));
    if (!p) return nullptr;
    p += -reinterpret_cast<uintptr_t>(p) & (align - 1);
    memset(p, 0, size);
    return p;
}
uint32_t rxCount() { return many() ? 512 : 256; }
bool allocate() {
    if (g_table) return true;
    for (Queue* q : ALL) {
        if (!q->desc) q->desc = area(ENTRIES * 256, 256);
        if (!q->sizes) q->sizes = area(1024, 1024);
        if (!q->desc || !q->sizes) return false;
    }
    return (g_cmdBuf || (g_cmdBuf = area(BIG, 64))) && (g_slots || (g_slots = area(SLOTS * SLOT, 64))) &&
           (g_rxBuf || (g_rxBuf = area(rxCount() * PAGE, PAGE))) && (g_rxFree || (g_rxFree = area(rxCount() * 16, 256))) &&
           (g_rxUsed || (g_rxUsed = area(rxCount() * 32, 256))) && (g_status || (g_status = area(64, 64))) &&
           (g_sizes || (g_sizes = area(QUEUES * 640, 1024))) && (g_keepWarm || (g_keepWarm = area(PAGE, PAGE))) &&
           (fresh() || g_piece || (g_piece = area(0x20000, PAGE))) && (g_table = area(3 * PAGE, PAGE));
}
void ringsClear() {
    for (Queue* q : ALL) {
        memset(q->desc, 0, ENTRIES * 256);
        memset(q->sizes, 0, 1024);
        q->next = q->done = q->count = 0;
    }
    memset(g_sizes, 0, QUEUES * 640);
    memset(g_status, 0, 64);
    memset(g_rxUsed, 0, rxCount() * 32);
    g_rxNext = g_rxAt = 0;
    for (uint32_t i = 0; i < rxCount(); i++) {
        uint8_t* b = g_rxBuf + i * PAGE;
        put32(b, 0x55550000); // nothing in it
        if (g_card->family >= AX210) { put32(g_rxFree + i * 16, i); put32(g_rxFree + i * 16 + 8, dma(b)); put32(g_rxFree + i * 16 + 12, 0); }
        else if (many()) { put32(g_rxFree + i * 8, dma(b) | (fresh() ? i : 0)); put32(g_rxFree + i * 8 + 4, 0); }
        else put32(g_rxFree + i * 4, dma(b) >> 8);
    }
}
// Describe one of the pieces that the chip joins to a frame.
void piece(uint8_t* desc, uint32_t i, const uint8_t* p, uint32_t len) {
    if (fresh()) { put16(desc, i + 1); put16(desc + 2 + i * 10, len); put32(desc + 4 + i * 10, dma(p)); put32(desc + 8 + i * 10, 0); }
    else { desc[3] = static_cast<uint8_t>(i + 1); put32(desc + 4 + i * 6, dma(p)); put16(desc + 8 + i * 6, len << 4); }
}
void kick(Queue& q, uint32_t station, uint32_t bytes, uint32_t pieces) {
    uint32_t i = q.next;
    if (fresh()) {
        uint32_t chunks = (2 + pieces * 10 + 63) / 64 - 1;
        put16(q.sizes + i * 2, g_card->family >= AX210 ? bytes | chunks << 14 : (bytes + 3) / 4 | chunks << 12);
    } else {
        uint32_t n = bytes + 8;
        if (g_fileFlags & 1u << 4) n = (n + 3) / 4;
        uint8_t* t = g_sizes + q.id * 640;
        put16(t + i * 2, station << 12 | n);
        if (i < 64) put16(t + (256 + i) * 2, station << 12 | n);
    }
    q.next = (i + 1) % ENTRIES;
    q.count++;
    barrier();
    if (fresh()) wr(WRITE_INDEX, q.id << 16 | (g_card->family >= AX210 ? q.count & 0xFFFF : q.next));
    else wr(WRITE_INDEX, q.id << 8 | q.next);
}

// ---------------------------------------------------------------------------
// What the chip tells us
// ---------------------------------------------------------------------------
uint8_t g_mac[6];
bool g_running, g_alive, g_initDone, g_pnvmDone, g_scanDone, g_scanRound, g_session, g_sent;
uint32_t g_schedule, g_errors, g_sku[3];
struct { uint8_t data[2400]; uint32_t len, index; bool waiting, failed; } g_answer;
uint8_t g_phyInfo[68];
struct Calibration { uint16_t type, group, len; uint8_t* data; } g_calibration[32];
uint32_t g_calibrations;
AccessPoint g_peer;
bool g_havePeer;
struct { uint32_t tsfLow, tsfHigh, stamp, dtim; bool known; } g_beacon;
struct { uint8_t data[4][512]; uint16_t len[4]; uint32_t count; } g_kept;
struct { AccessPoint* aps; uint8_t* count; uint8_t max; } g_list;
uint32_t g_top, g_tried, g_bad; // sending rate: 0 = 54 Mbit/s

void calibrationKeep(const uint8_t* p, uint32_t len) {
    if (len < 4) return;
    uint32_t type = get16(p), n = get16(p + 2), group = 0;
    if (n > len - 4 || n > 4000) return;
    if (type >= 4 && n >= 2) group = get16(p + 4);
    Calibration* c = nullptr;
    for (uint32_t i = 0; i < g_calibrations; i++) if (g_calibration[i].type == type && g_calibration[i].group == group) c = &g_calibration[i];
    if (!c) { if (g_calibrations == 32) return; c = &g_calibration[g_calibrations++]; c->data = nullptr; }
    kfree(c->data);
    c->data = static_cast<uint8_t*>(kmallocAny(n + 1));
    c->type = static_cast<uint16_t>(type); c->group = static_cast<uint16_t>(group);
    c->len = c->data ? static_cast<uint16_t>(n) : 0;
    if (c->data) memcpy(c->data, p + 4, n);
}
int8_t strength(uint32_t a, uint32_t b, uint32_t c = 0) {
    uint32_t best = 128;
    const uint32_t all[] = {a, b, c};
    for (uint32_t e : all) if (e && e < best) best = e;
    return static_cast<int8_t>(-static_cast<int32_t>(best));
}
// A received frame: where it is, its channel and strength. 0 = not usable.
uint32_t frameOf(uint8_t* p, uint32_t len, uint8_t*& frame, uint8_t& channel, int8_t& rssi, uint32_t& stamp) {
    if (!many()) {
        if (len < 4) return 0;
        uint32_t n = get16(p);
        if (n < 10 || n + 8 > len || (get32(p + 4 + n) & 3) != 3) return 0;
        frame = p + 4;
        channel = static_cast<uint8_t>(get16(g_phyInfo + 22));
        uint32_t e = get32(g_phyInfo + 28);
        rssi = strength(e & 0xFF, e >> 8 & 0xFF, e >> 16 & 0xFF);
        stamp = get32(g_phyInfo + 4);
        return n;
    }
    bool third = g_card->family >= AX210;
    uint32_t head = third ? 64 : 48, info = third ? 40 : 32; // where strength and channel are
    if (len < head) return 0;
    uint32_t n = get16(p);
    if (n < 10 || n > len - head || (p[12] & 3) != 3 || p[3] & 0x40) return 0;
    frame = p + head;
    rssi = strength(p[info], p[info + 1]);
    channel = p[info + 2];
    stamp = get32(p + info + 4);
    if (p[3] & 0x20) { // two bytes of padding behind the header
        uint32_t type = frame[0] >> 2 & 3, h = type == 1 ? 16 : 24;
        if (type == 2) { if ((frame[1] & 3) == 3) h += 6; if (frame[0] & 0x80) h += 2; }
        if ((get16(p + 12) & 0x700) == 0x200) h += 8;
        if (n < h + 2) return 0;
        memmove(frame + 2, frame, h);
        frame += 2;
        n -= 2;
    }
    return n;
}
void beaconSeen(const uint8_t* f, uint32_t len, uint32_t stamp) {
    g_beacon.tsfLow = get32(f + 24); g_beacon.tsfHigh = get32(f + 28);
    g_beacon.stamp = stamp;
    for (uint32_t at = 36; at + 2 <= len && at + 2 + f[at + 1] <= len; at += 2u + f[at + 1])
        if (f[at] == 5 && f[at + 1] >= 2) { g_beacon.dtim = f[at + 2]; g_beacon.known = true; return; }
}
void sent(const uint8_t* p, uint32_t len, uint32_t index) {
    g_data.done = (index + 1) % ENTRIES;
    if (fresh() || len < 40) return; // the new chips choose the rate themselves
    uint32_t status = p[36], retries = p[3];
    g_tried++;
    if ((status != 1 && status != 2) || retries > 1) g_bad++;
    if (g_tried < 20) return;
    if (g_bad > 7 && g_top < 7) g_top++;
    else if (g_bad < 2 && g_top) g_top--;
    g_tried = g_bad = 0;
}
// One message. The length of a frame that was copied to `out`, else 0.
uint32_t message(uint8_t* p, uint32_t len, uint8_t* out, uint32_t cap) {
    uint32_t code = p[4], group = p[5], index = p[6], queue = p[7];
    uint8_t* d = p + 8;
    uint32_t n = len - 8;
    if (group == 1 && fresh()) group = 0; // plain commands come back with a long header
    if (!(queue & 0x80) && (queue & 0x1F) == g_cmd.id && g_answer.waiting && index == g_answer.index) {
        g_answer.failed = !fresh() && p[5] & 0x40;
        g_answer.len = least(n, sizeof(g_answer.data));
        memcpy(g_answer.data, d, g_answer.len);
        g_answer.waiting = false;
        return 0;
    }
    if (group == 3) { if (code == 0xFB && n >= 12 && get32(d + 8)) g_session = true; return 0; }
    if (group == 0xC) { if (code == 0xFE) g_pnvmDone = true; return 0; }
    if (group > 1) return 0;
    switch (code) {
        case 0x01: // the firmware runs
            if (n >= 44) {
                g_alive = get16(d) == 0xCAFE;
                g_errors = get32(d + 20);
                g_schedule = get32(d + 40);
                if (fresh() && n >= 128) for (int i = 0; i < 3; i++) g_sku[i] = get32(d + 116 + i * 4);
            }
            break;
        case 0x02: {
            char text[80];
            formatText(text, sizeof(text), "[intel] the firmware refuses command %x, reason %x\n", n >= 5 ? d[4] : 0, n >= 4 ? get32(d) : 0);
            Serial::writeString(text);
            break;
        }
        case 0x04: g_initDone = true; break;
        case 0x0F: case 0x6D: g_scanDone = true; break;
        case 0xB5: case 0xE7: g_scanRound = true; break;
        case 0x1C: if ((queue & 0x7F) == g_data.id) sent(d, n, index); break;
        case 0x2A: if (n >= 24 && get32(d + 16) & 1) g_session = true; break;
        case 0x6B: calibrationKeep(d, n); break;
        case 0xC0: if (n >= sizeof(g_phyInfo)) memcpy(g_phyInfo, d, sizeof(g_phyInfo)); break;
        case 0xC1: {
            uint8_t* f; uint8_t channel; int8_t rssi; uint32_t stamp;
            uint32_t size = frameOf(d, n, f, channel, rssi, stamp);
            if (!size) break;
            if (size >= 36 && (f[0] == 0x80 || f[0] == 0x50)) {
                if (g_list.aps) staBeacon(f, static_cast<uint16_t>(size), channel, rssi, g_list.aps, *g_list.count, g_list.max);
                if (g_havePeer && f[0] == 0x80 && !memcmp(f + 16, g_peer.bssid, 6)) beaconSeen(f, size, stamp);
            }
            if (!out || size > cap) break;
            memcpy(out, f, size);
            return size;
        }
        default: break;
    }
    return 0;
}
void crashed() {
    if (!g_running && !g_alive) return;
    char text[120];
    uint32_t e[4] = {};
    if (g_errors && lock()) {
        wr(MEM_READ, g_errors);
        for (uint32_t& v : e) v = rd(MEM_RDATA);
        unlock();
    }
    formatText(text, sizeof(text), "[intel] the firmware crashed: %x %x %x %x\n", e[0], e[1], e[2], e[3]);
    Serial::writeString(text);
    g_running = g_alive = false;
}
uint32_t takeOne(uint8_t* out, uint32_t cap, bool* any) {
    barrier();
    uint32_t reached = get16(g_status) & 0xFFF & (rxCount() - 1);
    if (g_rxNext == reached) {
        uint32_t why = rd(INT);
        if (why == 0xFFFFFFFFu || why & INT_FATAL) crashed();
        if (why & ~INT_LOADED) wr(INT, why & ~INT_LOADED);
        return 0;
    }
    *any = true;
    uint8_t* b = g_rxBuf + g_rxNext * PAGE;
    uint8_t* p = b + g_rxAt;
    uint32_t len = 0;
    if (g_rxAt + 8 <= PAGE && get32(p) != 0x55550000 && (get32(p + 4) & 0x7FFFFFFF)) len = 4 + (get32(p) & 0x3FFF);
    if (len >= 8 && len <= PAGE - g_rxAt) {
        g_rxAt += (len + 63) & ~63u;
        if (g_card->family >= AX210 && p[4] == 0xC1) g_rxAt = PAGE; // nothing behind a frame
        return message(p, len, out, cap);
    }
    // Done with this buffer; the chip may have it again.
    put32(b, 0x55550000);
    g_rxAt = 0;
    g_rxNext = (g_rxNext + 1) % rxCount();
    if ((g_rxNext & 7) < 2) { // told in steps of 8; the first one opens the whole ring
        barrier();
        wr(many() ? 0x1C80 : 0x1BC8, (g_rxNext + rxCount() - 1) % rxCount() & ~7u);
    }
    return 0;
}
// Read everything that is there; frames that somebody will want are kept.
void drain() {
    for (int k = 0; k < 600; k++) {
        bool any = false, keep = g_havePeer && !g_list.aps && g_kept.count < 4;
        uint32_t n = takeOne(keep ? g_kept.data[g_kept.count] : nullptr, 512, &any);
        if (n && g_kept.data[g_kept.count][0] != 0x80) g_kept.len[g_kept.count++] = static_cast<uint16_t>(n);
        if (!any) return;
    }
}

// ---------------------------------------------------------------------------
// Commands. The group is in bits 8-15 of the number, the layout above that.
// ---------------------------------------------------------------------------
uint8_t g_q[4096]; // the message being written
uint8_t* blank() { memset(g_q, 0, sizeof(g_q)); return g_q; }
bool command(uint32_t id, const void* data, uint32_t len) {
    uint32_t group = id >> 8 & 0xFF;
    if (!group && fresh()) group = 1;
    uint32_t head = group ? 8 : 4, i = g_cmd.next;
    if (!g_alive || head + len > 4095) return false;
    uint8_t* p = g_cmdBuf;
    p[0] = static_cast<uint8_t>(id);
    p[1] = static_cast<uint8_t>(group);
    p[2] = static_cast<uint8_t>(i);
    p[3] = static_cast<uint8_t>(g_cmd.id);
    if (group) { put16(p + 4, len); p[6] = 0; p[7] = static_cast<uint8_t>(id >> 16); }
    memcpy(p + head, data, len);
    uint8_t* desc = g_cmd.desc + i * (fresh() ? 256 : 128);
    memset(desc, 0, fresh() ? 256 : 128);
    uint32_t total = head + len, first = fresh() ? least(total, 20) : total;
    piece(desc, 0, p, first);
    if (total > first) piece(desc, 1, p + first, total - first);
    g_answer.index = i;
    g_answer.waiting = true;
    g_answer.failed = false;
    g_answer.len = 0;
    if (!lock()) return false; // the 7000 must stay awake for its commands
    if (fresh()) kick(g_cmd, 0, 0, total > first ? 2 : 1);
    else kick(g_cmd, 0, 0, 1);
    waitFor(2000, [] { drain(); return !g_answer.waiting || !g_alive; });
    unlock();
    if (!g_answer.waiting && !g_answer.failed) return true;
    char text[80];
    formatText(text, sizeof(text), "[intel] command %x %s\n", id, g_answer.waiting ? "got no answer" : "failed");
    Serial::writeString(text);
    if (g_answer.waiting) g_alive = g_running = false; // start over next time
    g_answer.waiting = false;
    return false;
}
// Commands that answer with a number; `good` in its low byte means yes.
bool commandStatus(uint32_t id, const void* data, uint32_t len, uint32_t good) {
    if (!command(id, data, len) || g_answer.len < 4) return false;
    uint32_t v = get32(g_answer.data);
    if ((good ? v & 0xFF : v) == good) return true;
    char text[80];
    formatText(text, sizeof(text), "[intel] command %x answers %x\n", id, v);
    Serial::writeString(text);
    return false;
}
enum : uint32_t {
    PHY_CONTEXT = 0x08, SCAN_CONFIG = 0x10C, SCAN = 0x10D, SCAN_STOP = 0x10E, ADD_STATION = 0x18, REMOVE_STATION = 0x19, QUEUE_CFG = 0x1D, FLUSH = 0x1E,
    MAC_CONTEXT = 0x28, TIME_EVENT = 0x29, BINDING = 0x2B, QUOTA = 0x2C, RATES = 0x4E, PAGES = 0x14F, OLD_SCAN = 0x51, OLD_SCAN_STOP = 0x52, PHY_CONFIG = 0x6A,
    PHY_DB = 0x6C, POWER = 0x77, NVM = 0x88, ANTENNAS = 0x98, BLUETOOTH = 0x9B, MAC_POWER = 0xA9, COUNTRY = 0xC8, MULTICAST = 0xD0, FIFO = 0xD1, BEACON_FILTER = 0xD2,
    LATENCY = 0x201, INIT_CFG = 0x203, SESSION = 0x305, DQA = 0x500, RADIO_CHAINS = 0x20508, RATE_CFG = 0x50F, QUEUE_CFG3 = 0x517, NVM_DONE = 0xC00, NVM_INFO = 0xC02,
};
enum { ADD = 1, MODIFY = 2, REMOVE = 3, STATION = 0, AUX = 1 };

// ---------------------------------------------------------------------------
// Power
// ---------------------------------------------------------------------------
bool ready() {
    auto up = [] {
        change(HW_CONFIG, 0, 0x00400000);
        if (!waitFor(1, [] { return (rd(HW_CONFIG) & 0x00400000) != 0; })) return false;
        change(MAILBOX, 0, 0x20);
        return true;
    };
    if (up()) return true;
    change(LINK_POWER, 0, 0x80000000);
    pitSleepMs(1);
    for (int i = 0; i < 10; i++) {
        change(HW_CONFIG, 0, 0x08000000);
        if (waitFor(150, up)) return true;
        pitSleepMs(25);
    }
    return false;
}
void reset() { change(RESET, 0, 0x80); pitSleepMs(6); }
bool clockUp() {
    change(CONTROL, 0, INIT_DONE);
    return waitFor(30, [] { return (rd(CONTROL) & CLOCK_READY) != 0; });
}
bool powerUp() {
    uint32_t family = g_card->family;
    if (family < 8) change(CHICKEN, 0, 0x20000000);
    change(CHICKEN, 0, 0x00800000);
    change(HPET, 0, 0xFFFF0000);
    change(HW_CONFIG, 0, 0x00080000);
    if (fresh()) change(GIO, 0, 2);
    else change(GIO, 2, 0); // the link does not save power, see wireless.cpp
    if (!clockUp()) return false;
    if (g_card->flags & HOST_INT) { prph(CLOCK_CONTROL); prphChange(CLOCK_CONTROL, 0, 8); prph(CLOCK_CONTROL); }
    if (family == 7) {
        prphSet(APMG + 4, 0x200);
        pitSleepMs(1);
        prphChange(APMG + 0x10, 0, 0x800);
        prphSet(APMG + 0x1C, 0x10000000);
    }
    return true;
}
void quiet() { wr(INT_MASK, 0); wr(INT, 0xFFFFFFFF); wr(FH_INT, 0xFFFFFFFF); }
bool startChip() {
    if (!ready()) return false;
    if (g_card->family == 9 || g_card->family == NEW) { // a sticky bit of an earlier owner
        uint32_t v = prph(0xA03440);
        if (v != 0xA5A5A5A0 && v & 1u << 12 && !(prph(0xA04CE0) & 1u << 12)) prphSet(0xA03440, v & ~(1u << 12));
    }
    reset();
    if (g_card->family == NEW && g_card->flags & INSIDE) {
        if (!clockUp()) return false;
        prphChange(HPM + 0x58, 0, 1u << 10);
        pitSleepMs(1);
        prphChange(HPM + 0x58, 0, 3);
        pitSleepMs(1);
        prphChange(HPM + 0x58, 1u << 10, 0);
        reset();
    }
    if (!powerUp()) return false;
    if (many()) prphSet(upper(UREG), 1u << 24); // plain interrupt registers, not the new kind
    quiet();
    return true;
}
void stopChip() {
    g_running = g_alive = false;
    quiet();
    if (!fresh()) {
        if (lock()) {
            prphSet(SCD + 0x10, 0);
            for (uint32_t c = 0; c < 8; c++) {
                wr(0x1D00 + c * 0x20, 0);
                waitFor(4, [c] { return (rd(0x1EB0) & 0x10000u << c) != 0; });
            }
            if (many()) { prphSet(RFH_CFG + 0x20, 0); waitFor(10, [] { return prph(RFH_CFG + 8) >> 31 != 0; }); }
            else { wr(0x1C00, 0); waitFor(10, [] { return (rd(0x1C44) & 0x01000000) != 0; }); }
            unlock();
        }
        if (g_card->family == 7) { prphSet(APMG + 8, 0x200); pitSleepMs(1); }
    }
    change(CONTROL, ACCESS, 0);
    g_locks = 0;
    change(LINK_POWER, 0, 0x80000000);
    change(HW_CONFIG, 0, 0x18000000);
    pitSleepMs(1);
    change(LINK_POWER, 0x80000000, 0);
    pitSleepMs(5);
    change(RESET, 0, 0x200);
    waitFor(2, [] { return (rd(RESET) & 0x100) != 0; });
    change(CONTROL, INIT_DONE, 0);
    reset();
    quiet();
}

// ---------------------------------------------------------------------------
// Firmware into the old chips
// ---------------------------------------------------------------------------
void coalesce() { wr(COALESCE, (rd(COALESCE) & (g_card->flags & HOST_INT ? 0x7FFFFF00 : 0xFFFFFF00)) | 0x40 | (g_card->flags & HOST_INT ? 0x80000000 : 0)); }
bool prepareOld() {
    if (!powerUp()) return false;
    if (g_card->family == 7) prphChange(APMG + 0xC, 0x03000000, 0);
    uint32_t v = (g_revision & 3) | (g_revision & 0xC) | (g_phy & 3) << 10 | (g_phy >> 2 & 3) << 14 | (g_phy >> 4 & 3) << 12;
    change(HW_CONFIG, 0x0000FF0F, v);
    if (g_card->family == 7) prphChange(APMG + 0xC, 0, 0x00400000);
    if (!lock()) return false;
    ringsClear();
    if (many()) {
        prphSet(RFH_CFG + 0x20, 0);
        prphSet(RFH_CFG + 0xC, 0);
        prphSet64(RFH, dma(g_rxFree));
        prphSet64(RFH + 0x100, dma(g_rxUsed));
        prphSet64(RFH + 0x200, dma(g_status));
        prphSet(RFH + 0x80, 0);
        prphSet(RFH + 0xC0, 0);
        prphSet(RFH + 0x180, 0);
        prphSet(RFH_CFG + 0x20, 1u << 31 | 4u << 16 | 3u << 24 | 0x04000000 | 9u << 20);
        prphSet(RFH_CFG, 3 | (g_card->flags & INSIDE ? 0 : 0x10));
        prphSet(RFH_CFG + 0xC, 1u << 16 | 1);
        coalesce();
        wr(0x1C80, 8);
    } else {
        wr(0x1C00, 0);
        waitFor(10, [] { return (rd(0x1C44) & 0x01000000) != 0; });
        wr(0x1C08, 0);
        wr(0x1C10, 0);
        wr(0x1BCC, 0);
        wr(0x1BC8, 0);
        wr(0x1BC4, dma(g_rxFree) >> 8);
        wr(0x1BC0, dma(g_status) >> 4);
        wr(0x1C00, 0x80000000 | 4 | 0x1000 | 0x11u << 4 | 8u << 20);
        coalesce();
        wr(0x1BC8, 8);
    }
    prphSet(SCD + 0x10, 0);
    wr(0x197C, dma(g_keepWarm) >> 4);
    for (uint32_t q = 0; q < QUEUES; q++) {
        uint8_t* desc = q == g_cmd.id ? g_cmd.desc : q == g_data.id ? g_data.desc : g_aux.desc;
        wr(q < 16 ? 0x19D0 + q * 4 : q < 20 ? 0x1BF0 + (q - 16) * 4 : 0x1B20 + (q - 20) * 4, dma(desc) >> 8);
    }
    prphChange(SCD + 0x1A8, 0, 1u << 18 | 1);
    unlock();
    change(SHADOW, 0, 0x800FFFFF);
    return true;
}
bool copyIn(const Section& s) {
    for (uint32_t at = 0; at < s.len;) {
        uint32_t n = least(s.len - at, 0x20000), to = s.at + at;
        memcpy(g_piece, s.data + at, n);
        bool far = to >= 0x40000 && to <= 0x57FFF;
        if (far) prphChange(0xA01FF8, 0, 1);
        if (!lock()) return false;
        wr(INT, INT_LOADED);
        wr(FH_INT, 3);
        wr(0x1E20, 0);
        wr(0x19C8, to);
        wr(0x1948, dma(g_piece));
        wr(0x194C, n);
        wr(0x1E28, 1u << 20 | 1u << 12 | 3);
        wr(0x1E20, 0x80000000 | 0x00100000);
        unlock();
        bool ok = waitFor(1000, [] { return (rd(INT) & INT_LOADED) || (rd(FH_INT) & 3); });
        wr(FH_INT, 3);
        wr(INT, INT_LOADED);
        if (far) prphChange(0xA01FF8, 1, 0);
        if (!ok) return false;
        at += n;
    }
    return true;
}
bool sendImage(const Image& m) {
    if (g_card->family == 7) {
        for (uint32_t i = 0; i < m.n; i++) if (!copyIn(m.s[i])) return false;
        wr(RESET, 0);
        return true;
    }
    prphSet(0x300C, 0x01000000);
    uint32_t i = 0;
    for (uint32_t cpu = 0; cpu < 2; cpu++) {
        uint32_t mark = 1;
        for (; i < m.n && m.s[i].at != SPLIT && m.s[i].at != PAGING; i++) {
            if (!copyIn(m.s[i]) || !lock()) return false;
            change(0x1AF0, 0, mark << (cpu * 16));
            mark = mark << 1 | 1;
            unlock();
        }
        i++;
        if (!lock()) return false;
        wr(0x1AF0, cpu ? 0xFFFFFFFF : 0xFFFF);
        unlock();
    }
    return true;
}
// Parts of the firmware that stay in our memory; the chip swaps them in.
bool sendPages(const Image& m) {
    static uint8_t* pages;
    static uint32_t room;
    if (!m.paging) return true;
    uint32_t i = 0, count = m.paging / PAGE;
    while (i < m.n && m.s[i].at != PAGING) i++;
    if (i + 2 >= m.n || m.paging % PAGE || count > 256) return false;
    const Section &secret = m.s[i + 1], &rest = m.s[i + 2];
    uint32_t blocks = (count - 1) / 8 + 1, size = PAGE + blocks * 8 * PAGE;
    if (secret.len > PAGE || rest.len > blocks * 8 * PAGE) return false;
    if (room < size) { pages = area(size, PAGE); room = pages ? size : 0; }
    if (!pages) return false;
    memset(pages, 0, size);
    memcpy(pages, secret.data, secret.len);
    memcpy(pages + PAGE, rest.data, rest.len);
    uint8_t* q = blank();
    put32(q, 1u << 9 | 1u << 8 | (count - 8 * (blocks - 1)));
    put32(q + 4, 15);
    put32(q + 8, blocks);
    put32(q + 12, dma(pages) >> 12);
    for (uint32_t b = 0; b < blocks; b++) put32(q + 16 + b * 4, dma(pages + PAGE + b * 8 * PAGE) >> 12);
    return command(PAGES, q, 144);
}
bool openQueue(uint32_t q, uint32_t fifo) { // by hand, before commands work
    if (!lock()) return false;
    uint32_t state = SCD + (q < 20 ? 0x10C : 0x334) + q * 4;
    wr(WRITE_INDEX, q << 8);
    prphSet(state, 1u << 19);
    prphChange(SCD + 0x248, 1u << q, 0);
    prphSet(SCD + (q < 20 ? 0x68 : 0x2B4) + q * 4, 0);
    memorySet(g_schedule + 0x600 + q * 8, 1);
    memorySet(g_schedule + 0x604 + q * 8, 1, 64 | 64u << 16);
    prphSet(state, 1u << 3 | fifo | 1u << 4 | 0x017F0000);
    if (q == g_cmd.id) prphChange(SCD + 0x254, 0, 1u << q);
    unlock();
    return true;
}
bool runImage(const Image& m) {
    g_alive = false;
    g_data.id = has(g_can, CAN_DQA) ? 6 : 1;
    g_aux.id = has(g_can, CAN_DQA) ? 1 : 15;
    g_cmd.id = has(g_can, CAN_DQA) ? 0 : 9;
    wr(INT, 0xFFFFFFFF);
    if (!prepareOld()) return false;
    wr(GP1_CLEAR, 2);
    wr(GP1_CLEAR, 4);
    wr(INT, 0xFFFFFFFF);
    wr(INT_MASK, INT_LOADED);
    wr(GP1_CLEAR, 2);
    if (!sendImage(m)) return false;
    wr(INT_MASK, 0xAA00008B); // the card's line to the processor is off (wireless.cpp)
    if (!waitFor(3000, [] { drain(); return g_alive; })) return false;
    if (!lock()) return false;
    memorySet(g_schedule + 0x600, (0x808 - 0x600) / 4);
    prphSet(SCD + 8, dma(g_sizes) >> 10);
    prphSet(SCD + 0x244, 0);
    openQueue(g_cmd.id, 7);
    prphSet(SCD + 0x10, 0xFF);
    for (uint32_t c = 0; c < 8; c++) wr(0x1D00 + c * 0x20, 0x80000008);
    change(0x1E98, 0, 2);
    unlock();
    if (g_card->family == 7) prphChange(APMG + 0x10, 0x800, 0);
    return sendPages(m);
}

// ---------------------------------------------------------------------------
// Firmware into the new chips: leave a table and let them fetch it
// ---------------------------------------------------------------------------
uint8_t* g_image;
uint32_t g_imageRoom;
bool runNew() {
    const Image& m = g_main;
    bool third = g_card->family >= AX210;
    g_alive = g_initDone = g_pnvmDone = false;
    g_cmd.id = 0;
    g_data.id = 1;
    g_aux.id = 30;
    wr(INT, 0xFFFFFFFF);
    quiet();
    wr(GP1_CLEAR, 2);
    wr(GP1_CLEAR, 4);
    wr(INT, 0xFFFFFFFF);
    if (!powerUp()) return false;
    if (!third) {
        uint32_t v = (g_revision & 0xF) | (g_phy & 3) << 10 | (g_phy >> 2 & 3) << 14 | (g_phy >> 4 & 3) << 12;
        change(HW_CONFIG, 0x0000FF0F, v);
    }
    coalesce();
    change(SHADOW, 0, 0x800FFFFF);
    ringsClear();

    // The pieces, each on its own page.
    uint32_t size = PAGE;
    for (uint32_t i = 0; i < m.n; i++) size += (m.s[i].len + PAGE - 1) & ~(PAGE - 1);
    size += (g_startLen + PAGE - 1) & ~(PAGE - 1);
    if (g_imageRoom < size) { g_image = area(size, PAGE); g_imageRoom = g_image ? size : 0; }
    if (!g_image || (third && !g_startLen)) return false;
    memset(g_table, 0, 3 * PAGE);
    uint8_t* lists = third ? g_table + PAGE + 124 : g_table + 192; // three lists of 64 addresses
    uint8_t* to = g_image;
    uint32_t part = 0, n = 0;
    for (uint32_t i = 0; i < m.n; i++) {
        if (m.s[i].at == SPLIT || m.s[i].at == PAGING) { part++; n = 0; continue; }
        if (part > 2 || n >= 64) return false;
        memcpy(to, m.s[i].data, m.s[i].len);
        put32(lists + (part == 0 ? 512 : part == 1 ? 0 : 1024) + n++ * 8, dma(to));
        to += (m.s[i].len + PAGE - 1) & ~(PAGE - 1);
    }
    uint8_t* t = g_table;
    if (!third) {
        put16(t, rd(REVISION));
        put16(t + 4, 1792 / 4);
        put32(t + 8, 1u << 8 | 9u << 4 | 4u << 9);
        put32(t + 24, dma(g_rxFree));
        put32(t + 32, dma(g_rxUsed));
        put32(t + 40, dma(g_status));
        put32(t + 48, dma(g_cmd.desc));
        t[56] = 5;
    } else {
        uint8_t* s = g_table + PAGE; // "scratch", behind it "info"
        put16(s, rd(REVISION));
        put16(s + 4, 1660 / 4);
        put32(s + 8, 1u << 16 | 1u << 17 | 0xC0000);
        put32(s + 48, dma(g_rxFree));
        put32(t + 8, dma(s + PAGE));
        put32(t + 16, dma(g_status));
        put32(t + 24, dma(s + PAGE + PAGE / 2));
        put32(t + 32, dma(s + PAGE + PAGE / 4 * 3));
        put32(t + 52, dma(g_cmd.desc));
        put32(t + 60, dma(g_rxUsed));
        put16(t + 68, 5);
        put16(t + 70, 9);
        put32(t + 88, dma(s));
        put32(t + 96, 1660);
        memcpy(to, g_startCode, g_startLen);
    }
    barrier();
    wr(third ? TABLE3_AT : TABLE_AT, dma(t));
    wr((third ? TABLE3_AT : TABLE_AT) + 4, 0);
    if (third) {
        wr(START_AT, dma(to));
        wr(START_AT + 4, 0);
        wr(START_SIZE, g_startLen);
        change(HW_CONFIG, 0, 2);
    }
    if (!lock()) return false;
    const uint32_t ltr = 0x80000000 | (2u << 24 & 0x1C000000) | 250u << 16 | 0x8000 | (2u << 8 & 0x1C00) | 250;
    if (!(g_card->flags & INSIDE)) wr(LTR, ltr);
    else if (!third) { prphSet(HPM + 0x8C, 0xF); prphSet(HPM + 0x80, ltr); }
    prphSet(upper(UREG + 0x44), 1);
    unlock();
    if (!waitFor(3000, [] { drain(); return g_alive; })) return false;
    wr(0x1C80, (rxCount() - 1) & ~7u);
    return true;
}
// The AX210 family wants radio tables that match its serial class.
bool tables(const char* file) {
    if (!g_sku[0] && !g_sku[1] && !g_sku[2]) return true;
    uint8_t* f = nullptr;
    uint32_t len = 0;
    char name[40];
    copyText(name, sizeof(name), file);
    size_t cut = strlen(name);
    if (cut > 3) name[cut - 3] = '\0'; // without the "-77"
    if (loadFile(name, ".pnvm", f, len)) {
        // A list of groups, each for one class and then for one kind of chip.
        Section parts[64];
        uint32_t n = 0, total = 0;
        bool mine = false, fits = false;
        for (uint32_t at = 0; at + 8 <= len;) {
            uint32_t type = get32(f + at), size = get32(f + at + 4);
            const uint8_t* d = f + at + 8;
            if (size > len - at - 8) break;
            if (type == 64) {
                if (mine && fits && n) break;
                mine = size >= 12 && get32(d) == g_sku[0] && get32(d + 4) == g_sku[1] && get32(d + 8) == g_sku[2];
                fits = false;
                n = total = 0;
            } else if (mine && type == 58 && size >= 4) {
                if (get16(d) == (g_revision >> 4 & 0xFFF) && get16(d + 2) == (g_radio >> 12 & 0xFFF)) fits = true;
            } else if (mine && type == 19 && size > 4 && get32(d) != 0xDDDDEEEE && n < 64) {
                parts[n++] = Section{0, d + 4, size - 4};
                total += (size - 4 + PAGE - 1) & ~(PAGE - 1);
            }
            uint32_t step = 8 + ((size + 3) & ~3u);
            if (step > len - at) break;
            at += step;
        }
        if (mine && fits && n) {
            // Either one block, or a page with the addresses of the pieces.
            bool split = has(g_can, CAN_PNVM_PARTS);
            uint8_t* page = area(PAGE + total, PAGE);
            uint32_t bytes = 0;
            for (uint32_t i = 0, to = split ? PAGE : 0; page && i < n; i++) {
                memcpy(page + to, parts[i].data, parts[i].len);
                if (split) put32(page + i * 8, dma(page + to));
                to += split ? (parts[i].len + PAGE - 1) & ~(PAGE - 1) : parts[i].len;
                bytes += parts[i].len;
            }
            if (page) { put32(g_table + PAGE + 16, dma(page)); put32(g_table + PAGE + 24, bytes); }
        }
    }
    kfree(f);
    barrier();
    prphSet(upper(UREG + 4), 1u << 20);
    return waitFor(2000, [] { drain(); return g_pnvmDone; });
}

// ---------------------------------------------------------------------------
// What is written in the card: its address, antennas and channels
// ---------------------------------------------------------------------------
uint32_t g_txAntennas, g_rxAntennas; // 0 = not said
uint8_t g_channels[52];
uint32_t g_channelCount;
bool g_country;
uint32_t txAntennas() { uint32_t a = g_phy >> 16 & 15; return g_txAntennas ? a & g_txAntennas : a; }
uint32_t rxAntennas() { uint32_t a = g_phy >> 20 & 15; return g_rxAntennas ? a & g_rxAntennas : a; }
uint32_t rateAntenna() { return g_card->family == 9 && txAntennas() & 2 ? 2u << 14 : 1u << 14; }

bool usable(const uint8_t* mac) {
    static const uint8_t none[6] = {0x02, 0xCC, 0xAA, 0xFF, 0xEE, 0x00};
    uint8_t any = 0;
    for (int i = 0; i < 6; i++) any |= mac[i];
    return any && !(mac[0] & 1) && memcmp(mac, none, 6);
}
void macFrom(uint32_t a, uint32_t b) {
    for (int i = 0; i < 4; i++) g_mac[i] = static_cast<uint8_t>(a >> (24 - i * 8));
    g_mac[4] = static_cast<uint8_t>(b >> 8); g_mac[5] = static_cast<uint8_t>(b);
}
// The address from the factory would tell every network whose laptop this is. The firmware takes any.
void ownAddress() {
    if (!g_wifiReal && getSpoofProfile().ready) memcpy(g_mac, getSpoofProfile().mac, 6);
    Serial::writeString(g_wifiReal ? "[intel] with the address of the factory\n" : "[intel] with a made-up address\n");
}
// The list of channels has one entry for each of these, in this order.
void channelMap(const uint8_t* flags, uint32_t size, uint32_t count, bool five, bool newer) {
    g_channelCount = 0;
    for (uint32_t i = 0; i < count && i < (newer ? 51u : 39u); i++) {
        uint32_t ch = i < 14 ? i + 1 : newer ? (i < 42 ? 36 + (i - 14) * 4 : 149 + (i - 42) * 4)
                                            : i < 22 ? 36 + (i - 14) * 4 : i < 34 ? 100 + (i - 22) * 4 : 149 + (i - 34) * 4;
        if (!(flags[i * size] & 1) || (ch > 14 && !five) || ch > 165) continue;
        if (g_channelCount < sizeof(g_channels) && g_channelCount < g_channelsMax) g_channels[g_channelCount++] = static_cast<uint8_t>(ch);
    }
}
uint32_t readSection(uint32_t type, uint8_t* out, uint32_t room) {
    uint32_t n = 0;
    while (n < room) {
        uint8_t q[8] = {};
        put16(q + 2, type); put16(q + 4, n); put16(q + 6, 2048);
        if (!command(NVM, q, 8) || g_answer.len < 8 || get16(g_answer.data + 6) || get16(g_answer.data) != n) break;
        uint32_t got = least(least(get16(g_answer.data + 2), g_answer.len - 8), room - n);
        memcpy(out + n, g_answer.data + 8, got);
        n += got;
        if (got < 2048) break;
    }
    return n;
}
const char* readCard() {
    static const char bad[] = "the card's own memory could not be read";
    static uint8_t* p;
    const uint32_t ROOM = 32768;
    if (!p && !(p = static_cast<uint8_t*>(kmallocAny(ROOM)))) return "out of memory";
    uint32_t n;
    memset(p, 0, ROOM);
    g_country = false;
    if (g_card->family == 7) {
        if (readSection(0, p, ROOM) < 48) return bad;
        for (int i = 0; i < 6; i++) g_mac[i] = p[42 + (i ^ 1)];
        n = readSection(1, p, ROOM);
        if (n < 72) return bad;
        bool five = p[4] & 2;
        if (g_card->flags & SDP) {
            n = readSection(8, p, ROOM);
            channelMap(p, 2, n / 2, five, false);
        } else channelMap(p + 64, 2, (n - 64) / 2, five, false);
    } else {
        bool found = readSection(11, p, ROOM) >= 8 && usable(p + 2);
        if (found) memcpy(g_mac, p + 2, 6);
        else macFrom(prph(0xA03080), prph(0xA03084));
        n = readSection(12, p, ROOM);
        if (n < 8) return bad;
        g_txAntennas = p[3] & 15; g_rxAntennas = p[3] >> 4;
        bool five = p[4] & 2;
        uint32_t nvm = readSection(1, p, ROOM) >= 2 ? get16(p) : 0;
        n = readSection(3, p, ROOM);
        if (n < 28) return bad;
        channelMap(p, 2, n / 2, five, true);
        uint32_t at = (nvm < 0xE39 ? 0x4C7 : 0x507) * 2;
        g_country = at + 2 <= n && get16(p + at) & 7;
    }
    return usable(g_mac) && g_channelCount ? nullptr : bad;
}
const char* readNew() {
    uint8_t q[4] = {};
    bool four = has(g_api, API_NVM4);
    if (!command(NVM_INFO, q, 4) || g_answer.len < (four ? 468u : 128u)) return "the card's own memory could not be read";
    const uint8_t* a = g_answer.data;
    g_txAntennas = get32(a + 12) & 15; g_rxAntennas = get32(a + 16) & 15;
    g_country = get32(a + 20) && has(g_can, CAN_LAR);
    channelMap(a + (four ? 28 : 24), four ? 4 : 2, 51, a[8] & 2, true);
    macFrom(rd(MAC_ADDRESS + 8), rd(MAC_ADDRESS + 12));
    if (!usable(g_mac)) macFrom(rd(MAC_ADDRESS), rd(MAC_ADDRESS + 4));
    return usable(g_mac) && g_channelCount ? nullptr : "the card's own memory holds no address";
}

// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------
bool fifoTimes(bool joined) { // how long received frames may wait before they are handed over
    uint8_t* q = blank();
    put32(q, joined ? 1 : 3);
    put32(q + 4, 4096);
    put32(q + 8, joined ? 4096 : 8192);
    for (int i = 0; i < 10; i++) put32(q + 12 + i * 4, 1000000);
    static const uint16_t on[] = {2016, 320, 2016, 320, 10016, 2016, 2016, 320, 2016, 320};
    for (int i = 0; i < 10; i++) put32(q + 52 + i * 4, joined ? on[i] : i & 1 ? 160 : 400);
    return command(FIFO, q, 92);
}
bool antennas() { uint8_t q[4]; put32(q, txAntennas()); return command(ANTENNAS, q, 4); }
bool phyConfig(const Image& m) {
    uint8_t q[12];
    put32(q, g_phy | (g_card->flags & SHARED_CLOCK ? 1u << 31 : 0));
    memcpy(q + 4, m.calibration, 8);
    return command(PHY_CONFIG, q, 12);
}
bool bluetooth() { uint8_t q[8]; put32(q, 3); put32(q + 4, 1u << 4); return command(BLUETOOTH, q, 8); }
bool phyContext(uint32_t id, uint32_t action, uint32_t channel) {
    uint8_t* q = blank();
    bool wide = has(g_can, CAN_6GHZ);
    uint32_t band = channel <= 14, n = fresh() ? 8 : 16; // where the channel is described
    put32(q, id);
    put32(q + 4, action);
    if (wide) { put32(q + n, channel); q[n + 4] = static_cast<uint8_t>(band); n += 8; }
    else { q[n] = static_cast<uint8_t>(band); q[n + 1] = static_cast<uint8_t>(channel); n += 4; }
    uint32_t chains = rxAntennas() << 1 | 1u << 10 | 1u << 12;
    if (fresh()) {
        put32(q + n, !band && has(g_can, CAN_TWO_RADIOS));
        if (version(5, 8) != 2) put32(q + n + 4, chains);
        return command(PHY_CONTEXT, q, n + 16);
    }
    put32(q + n, txAntennas());
    put32(q + n + 4, chains);
    return command(PHY_CONTEXT, q, n + 16);
}
bool radioChains() {
    if (version(5, 8) != 2) return true;
    uint8_t* q = blank();
    put32(q + 4, rxAntennas() << 1 | 1u << 10 | 1u << 12);
    return command(RADIO_CHAINS, q, 32);
}
bool oldQueue(const Queue& r, uint32_t station, uint32_t tid, uint32_t fifo) {
    if (!lock()) return false;
    wr(WRITE_INDEX, r.id << 8);
    uint8_t q[12] = {0, static_cast<uint8_t>(station), static_cast<uint8_t>(tid), static_cast<uint8_t>(r.id), 1, 0, static_cast<uint8_t>(fifo), 64};
    bool ok = command(QUEUE_CFG, q, 12);
    unlock();
    return ok;
}
bool newQueue(bool on) {
    uint8_t* q = blank();
    uint32_t v = version(5, 0x17);
    if (!v || v == 99) {
        if (!on) return true; // goes with the station
        q[0] = STATION; q[1] = 15;
        put16(q + 2, 1);
        put32(q + 4, 5);
        put32(q + 8, dma(g_data.sizes));
        put32(q + 16, dma(g_data.desc));
        if (!command(QUEUE_CFG, q, 24)) return false;
    } else {
        put32(q, on ? 0 : 1);
        put32(q + 4, 1u << STATION);
        q[8] = 15;
        if (on) { put32(q + 16, 5); put32(q + 20, dma(g_data.sizes)); put32(q + 28, dma(g_data.desc)); }
        if (!command(QUEUE_CFG3, q, 36)) return false;
        if (!on) return true;
    }
    return g_answer.len >= 8 && get16(g_answer.data) == g_data.id && !get16(g_answer.data + 4);
}
bool worldwide() { // no country known: the rules that hold everywhere
    if (!has(g_can, CAN_LAR) || !g_country) return true;
    uint8_t* q = blank();
    put16(q, 'Z' << 8 | 'Z');
    q[2] = has(g_api, API_MCC) || has(g_can, CAN_MULTI_MCC) ? 0x10 : 0;
    return command(COUNTRY, q, fresh() || has(g_can, CAN_LAR3) ? 28 : 4);
}
bool latency() {
    uint8_t q[8];
    put32(q, !(g_card->flags & INSIDE) ? 1 : g_card->flags & QUICK_XTAL ? 2 : 0);
    put32(q + 4, g_card->latency);
    return command(LATENCY, q, 8);
}
bool commonEnd() {
    uint8_t* q = blank();
    bool ok = command(POWER, q, 4); // no naps
    ok = ok && worldwide();
    if (fresh()) {
        q = blank();
        uint32_t v = version(1, 0xC);
        q[2] = v == 99 || v < 5 ? 0xFF : 0;
        put32(q + 4, txAntennas());
        put32(q + 8, rxAntennas());
        ok = ok && command(SCAN_CONFIG, q, 12);
    } else if (has(g_can, CAN_UMAC_SCAN)) {
        q = blank();
        put32(q, 1u | 1u << 3 | 1u << 8 | 1u << 9 | 1u << 10 | 1u << 11 | 1u << 14 | 1u << 15 | 1u << 13 | 1u << 17 | g_channelCount << 26);
        put32(q + 4, txAntennas());
        put32(q + 8, rxAntennas());
        put32(q + 12, 0xFFF | 0xFFFu << 16);
        q[24] = 10; q[25] = 110; q[26] = 44; q[27] = 90;
        memcpy(q + 28, g_mac, 6);
        q[34] = AUX;
        memcpy(q + 36, g_channels, g_channelCount);
        ok = ok && command(SCAN_CONFIG, q, 36 + g_channelsMax);
    }
    if (!fresh()) ok = ok && oldQueue(g_data, STATION, 0, 1);
    q = blank();
    return ok && command(BEACON_FILTER, q, fresh() ? 60 : 44);
}
const char* bringUp() {
    static const char dead[] = "the chip does not answer", silent[] = "its firmware did not start";
    g_havePeer = false;
    g_kept.count = 0;
    g_locks = 0;
    g_revision = rd(REVISION);
    if (g_revision == 0xFFFFFFFFu || !ready()) return dead;
    // The new chips tell the letter of their revision differently.
    if (g_card->family == 8 || g_card->family == 9) g_revision = (g_revision & 0xFFF0) | (g_revision << 2 & 0xC);
    if (!startChip()) return dead;
    g_radio = rd(RADIO_ID);
    const char* file = g_card->file;
    uint32_t radio = g_radio >> 12 & 0xFFF, mac = g_revision >> 4 & 0xFFF;
    bool small = radio == 0x105 || radio == 0x108; // the 9560's radio
    if (!file && g_card->family == 7) file = (g_revision & 0xFFF0) == 0x210 ? "7265D-29" : "7265-17";
    else if (!file && g_card->family == NEW) {
        if (mac == 0x35) file = small ? "QuZ-a0-jf-b0-77" : "QuZ-a0-hr-b0-77";
        else if ((g_revision & 0xF) == 8) file = small ? "Qu-c0-jf-b0-77" : "Qu-c0-hr-b0-77";
        else file = small ? "Qu-b0-jf-b0-77" : "Qu-b0-hr-b0-77";
    } else if (!file) file = small ? "so-a0-jf-b0-77" : radio == 0x10D ? (g_radio >> 28 & 1 ? "so-a0-gf4-a0-77" : "so-a0-gf-a0-77") : "so-a0-hr-b0-77";
    char text[96];
    formatText(text, sizeof(text), "[intel] %s, revision %x, radio %x, firmware %s\n", g_card->name, g_revision, g_radio, file);
    Serial::writeString(text);

    uint32_t len = 0;
    if (!loadFile(file, ".ucode", g_file, len)) return "its firmware is missing; run `make wifi-firmware` before building";
    if (!parse(g_file, len)) return "its firmware file is damaged";
    if (!allocate()) return "out of memory";
    g_txAntennas = g_rxAntennas = 0;
    if (!(rd(CONTROL) & RADIO_ON)) return "its radio is switched off (airplane mode key or a switch)";

    const char* why;
    if (fresh()) {
        if (!runNew()) return silent;
        if (g_card->family >= AX210 && !tables(file)) return "its radio tables did not load";
        uint8_t q[4];
        put32(q, 1u << 1);
        if (!command(INIT_CFG, q, 4)) return silent;
        put32(q, 0);
        if (!command(NVM_DONE, q, 4) || !waitFor(3000, [] { drain(); return g_initDone; })) return silent;
        if ((why = readNew())) return why;
        ownAddress();
        if (!antennas() || !bluetooth() || !latency()) return silent;
        if (has(g_can, CAN_DQA)) { put32(q, 0); if (!command(DQA, q, 4)) return silent; }
        return commonEnd() ? nullptr : silent;
    }
    // First round: read the card and let it calibrate its radio.
    g_calibrations = 0;
    g_initDone = false;
    if (!g_first.n || !runImage(g_first)) return silent;
    if (g_card->family == 7 && !bluetooth()) return silent;
    if ((why = readCard())) return why;
    ownAddress();
    if (!fifoTimes(false) || !antennas() || !phyConfig(g_first)) return silent;
    if (!waitFor(4000, [] { drain(); return g_initDone && g_calibrations; })) return "it did not calibrate its radio";
    // Second round: the real firmware, with the results of the first.
    stopChip();
    if (!startChip() || !runImage(g_main) || !lock()) return silent;
    bool ok = antennas();
    for (uint32_t type = 1; type < 6; type++) {
        for (uint32_t i = 0; ok && i < g_calibrations; i++) {
            const Calibration& c = g_calibration[i];
            if (c.type != type || !c.len) continue;
            uint8_t* q = blank();
            put16(q, type); put16(q + 2, c.len);
            memcpy(q + 4, c.data, c.len);
            ok = command(PHY_DB, q, 4u + c.len);
        }
    }
    ok = ok && phyConfig(g_main) && bluetooth();
    if (has(g_can, CAN_LATENCY)) ok = ok && latency();
    if (has(g_can, CAN_DQA)) { uint8_t q[4] = {}; ok = ok && command(DQA, q, 4); }
    // A helper station for scans.
    ok = ok && (has(g_can, CAN_DQA) ? oldQueue(g_aux, AUX, 8, 5) : openQueue(g_aux.id, 5));
    uint8_t* q = blank();
    put16(q + 2, 0xFFFF);
    put32(q + 4, 4);
    q[16] = AUX;
    bool typed = has(g_api, API_STATION_TYPE);
    if (typed) q[35] = 4;
    put32(q + 40, 1u << g_aux.id);
    ok = ok && commandStatus(ADD_STATION, q, typed ? 48 : 44, 1);
    for (uint32_t i = 0; i < 3; i++) ok = ok && phyContext(i, ADD, 1);
    ok = ok && commonEnd();
    unlock();
    return ok ? nullptr : silent;
}
} // namespace

const char* intelMatch(uint16_t vendor, uint16_t device) {
    const Card* c = vendor == 0x8086 ? find(device) : nullptr;
    return c ? c->name : nullptr;
}
const char* intelStart(uintptr_t regs, uint16_t device) {
    if (g_running) return nullptr;
    g_regs = regs;
    g_card = find(device);
    if (!g_card) return "there is no driver for it";
    const char* why = bringUp();
    if (why && g_table) stopChip();
    kfree(g_file); // the chip has its own copy now
    g_file = nullptr;
    g_running = !why;
    return why;
}
void intelMac(uint8_t mac[6]) { memcpy(mac, g_mac, 6); }

// ---------------------------------------------------------------------------
// Scan: listen on every channel, send nothing
// ---------------------------------------------------------------------------
static uint32_t scanRates(uint8_t* p, uint32_t room) { // what a question would contain
    uint8_t* f = p + room;
    f[0] = 0x40;
    memset(f + 4, 0xFF, 6);
    memcpy(f + 10, g_mac, 6);
    memset(f + 16, 0xFF, 6);
    uint32_t n = 26;
    put16(p + 2, 26);
    put16(p + 4, n);
    uint32_t len = staRates(f + n, false);
    if (has(g_can, 9)) { f[n + len] = 3; f[n + len + 1] = 1; len += 3; }
    put16(p + 6, len);
    n += len;
    len = staRates(f + n, true);
    put16(p + 8, n); put16(p + 10, len);
    put16(p + room - 4, n + len);
    return n + len;
}
static uint32_t scanNew(uint8_t* q) {
    put32(q + 4, 6);
    uint8_t* g = q + 8;
    put16(g, 1u << 11 | 1u << 1 | 1u << 2 | 1u << 7);
    g[4] = g[5] = 10;
    g[6] = 2; g[7] = 8; g[8] = 10;
    put16(g + 10, 300);
    put32(g + 28, 6);
    g[32] = g[33] = 110;
    uint8_t* c = q + 44;
    c[0] = 1 << 5; c[1] = static_cast<uint8_t>(g_channelCount); c[2] = 10; c[3] = 2;
    bool banded = has(g_api, API_SCAN_CHANNELS);
    for (uint32_t i = 0; i < g_channelCount; i++) {
        uint8_t* e = c + 4 + i * 8;
        e[4] = g_channels[i];
        if (banded) { e[5] = g_channels[i] <= 14; e[6] = 1; }
        else e[5] = 1;
    }
    q[8 + 576 + 2] = 1;
    scanRates(q + 8 + 588, 20);
    return 1940;
}
static uint32_t scanMiddle(uint8_t* q) { // 8000 and 9000
    bool a = has(g_api, API_DWELL), b = has(g_api, API_DWELL2), wide = has(g_api, API_SCAN_CHANNELS);
    put32(q + 8, 2);
    put16(q + 12, 1u << 2 | 1u << 5 | 1u << 3 | (a ? 1u << 13 : 1u << 10) | (has(g_can, 9) && has(g_can, 10) ? 1u << 8 : 0));
    uint32_t at;
    if (a) {
        q[19] = 2; q[20] = 10;
        put16(q + 22, 300);
        put32(q + 40, 2);
        if (b) { q[16] = 10; q[44] = 110; q[21] = 2; at = 48; }
        else { q[16] = 10; q[17] = 110; q[18] = 44; at = 44; }
    } else {
        q[16] = 90; q[17] = 10; q[18] = 110; q[19] = 44;
        put32(q + 28, 2);
        at = 32;
    }
    q[at + 1] = static_cast<uint8_t>(g_channelCount);
    at += 4;
    for (uint32_t i = 0; i < g_channelCount; i++) { q[at + i * 8 + 4] = g_channels[i]; q[at + i * 8 + 5] = 1; }
    at += g_channelsMax * 8;
    q[at + 2] = 1;
    scanRates(q + at + 12, wide ? 20 : 16);
    return at + (wide ? 1224 : 1220);
}
static uint32_t scanOld(uint8_t* q) { // 7000
    q[4] = static_cast<uint8_t>(g_channelCount);
    q[5] = 10; q[6] = 110; q[7] = 44; q[8] = 90;
    uint32_t a = rxAntennas();
    put16(q + 10, a << 1 | a << 7 | a << 4 | 1);
    put32(q + 12, 1u | 1u << 3 | 1u << 7 | 1u << 1 | (has(g_can, 9) && has(g_can, 10) ? 1u << 6 : 0));
    put32(q + 24, 1);
    put32(q + 28, 1u << 2 | 1u << 6);
    for (int i = 0; i < 2; i++) {
        put32(q + 32 + i * 12, 1u << 13 | 1u << 12);
        put32(q + 36 + i * 12, 13 | rateAntenna());
        q[40 + i * 12] = AUX;
    }
    put32(q + 736, 2);
    put32(q + 740, 1);
    q[750] = q[751] = 1;
    put16(q + 758, 1); put16(q + 762, 1);
    for (uint32_t i = 0; i < g_channelCount; i++) {
        uint8_t* e = q + 764 + i * 12;
        put32(e, 1u << 28);
        put16(e + 4, g_channels[i]); put16(e + 6, 1);
    }
    uint32_t at = 764 + g_channelsMax * 12;
    scanRates(q + at, 16);
    return at + 528;
}
const char* intelScan(AccessPoint* aps, uint8_t& count, uint8_t max) {
    drain();
    if (!g_running) return "the card's firmware crashed; try again";
    uint8_t* q = blank();
    bool modern = fresh() || has(g_can, CAN_UMAC_SCAN);
    uint32_t n = fresh() ? scanNew(q) : modern ? scanMiddle(q) : scanOld(q);
    g_scanDone = g_scanRound = false;
    g_list = {aps, &count, max};
    const char* why = nullptr;
    if (!command(modern ? SCAN : OLD_SCAN, q, n)) why = "the card did not accept the scan";
    uint32_t start = timerMillis(), round = 0;
    while (!why && !g_scanDone && !interruptRequested()) {
        drain();
        cpuRelax();
        uint32_t now = timerMillis();
        if (!g_running) why = "the card's firmware crashed; try again";
        else if (now - start > 20000) why = "the card did not finish the scan";
        if (g_scanRound && !round) round = now | 1;
        if (round && now - round > 500) break;
    }
    if (!g_scanDone && g_running && !round) {
        uint8_t stop[8] = {};
        command(modern ? SCAN_STOP : OLD_SCAN_STOP, stop, modern ? 8 : 0);
    }
    g_list.aps = nullptr;
    return why;
}

// ---------------------------------------------------------------------------
// Station
// ---------------------------------------------------------------------------
static bool macContext(uint32_t action, bool joined, uint16_t aid) {
    uint8_t* q = blank();
    bool two = g_peer.channel <= 14;
    put32(q + 4, action);
    put32(q + 8, 5);
    memcpy(q + 16, g_mac, 6);
    memcpy(q + 24, g_peer.bssid, 6);
    put32(q + 32, two ? 15 : 1);    // rates for acknowledgements
    put32(q + 36, 0x15);
    if (!two) put32(q + 48, 1u << 4);
    // Voice, video, normal, background: background and normal as usual.
    static const struct { uint16_t low, high; uint8_t wait; uint16_t time; } access[] = {{15, 1023, 7, 0}, {15, 1023, 3, 0}, {7, 15, 2, 3008}, {3, 7, 2, 1504}};
    for (uint32_t i = 0; i < 4; i++) {
        uint32_t f = fresh() ? i + 1 : i;
        uint8_t* a = q + 60 + f * 8;
        put16(a, access[i].low); put16(a + 2, access[i].high);
        a[4] = access[i].wait; a[5] = static_cast<uint8_t>(1u << f);
        put16(a + 6, access[i].time);
    }
    put32(q + 52, 1u << 2 | (joined ? 0 : 1u << 6));
    if (joined) {
        uint32_t interval = g_peer.beaconInterval ? g_peer.beaconInterval : 100, dtim = interval * (g_peer.dtim ? g_peer.dtim : 1);
        uint32_t off = g_beacon.dtim * interval * 1024;
        uint8_t* s = q + 100;
        put32(s, 1);
        put32(s + 4, g_beacon.stamp + off);
        put32(s + 8, g_beacon.tsfLow + off);
        put32(s + 12, g_beacon.tsfHigh + (g_beacon.tsfLow + off < off));
        put32(s + 16, interval); put32(s + 20, 0xFFFFFFFFu / interval);
        put32(s + 24, dtim); put32(s + 28, 0xFFFFFFFFu / dtim);
        put32(s + 32, 10);
        put32(s + 36, aid);
        put32(s + 40, g_beacon.stamp);
    }
    return command(MAC_CONTEXT, q, 148);
}
static bool binding(uint32_t action) {
    uint8_t* q = blank();
    put32(q + 4, action);
    put32(q + 12, 0xFFFFFFFF); put32(q + 16, 0xFFFFFFFF);
    put32(q + 24, g_peer.channel > 14 && has(g_can, CAN_TWO_RADIOS));
    return commandStatus(BINDING, q, has(g_can, CAN_BIND2) ? 28 : 24, 0);
}
static bool station(bool update) {
    uint8_t* q = blank();
    q[0] = update;
    put16(q + 2, 0xFFFF);
    if (!update) memcpy(q + 8, g_peer.bssid, 6);
    q[16] = STATION;
    put32(q + 24, 3u << 26 | 3u << 28);
    if (!fresh()) {
        if (update) q[17] = 1 << 7 | 1 << 1;
        put32(q + 40, 1u << g_data.id);
    }
    return commandStatus(ADD_STATION, q, fresh() || has(g_api, API_STATION_TYPE) ? 48 : 44, 1);
}
static bool rates() {
    static const uint8_t code[] = {3, 1, 11, 9, 7, 5, 15, 13, 110, 55, 20, 10}; // 54 ... 6, 11 ... 1 Mbit/s
    uint8_t* q = blank();
    bool two = g_peer.channel <= 14;
    if (fresh()) {
        uint32_t v = version(5, 0xF);
        q[6] = 1;
        put16(q + 10, two ? 0xFFF : 0xFF0);
        put16(q + (v == 4 ? 24 : 20), 2304);
        return command(RATE_CFG, q, 28);
    }
    q[6] = rateAntenna() >> 14; q[7] = 3;
    put16(q + 12, 4000);
    q[14] = 3; q[15] = 0x3F;
    for (uint32_t i = 0; i < 16; i++) {
        uint32_t k = least(i, two ? 11 : 7);
        put32(q + 20 + i * 4, code[k] | rateAntenna() | (k > 7 ? 1u << 9 : 0));
    }
    return command(RATES, q, 88);
}
static bool quota(bool on) { // how much radio time we get
    if (has(g_can, CAN_SHARE_TIME)) return true; // the firmware sees to it itself, and crashes when told
    uint8_t* q = blank();
    uint32_t size = has(g_api, API_QUOTA) ? 16 : 12;
    for (uint32_t i = 1; i < 4; i++) put32(q + i * size, 0xFFFFFFFF);
    if (on) put32(q + 4, 128);
    return command(QUOTA, q, size * 4);
}
void intelLeave() {
    if (!g_havePeer) return;
    // Let the last frames (the goodbye) out first.
    if (g_running) waitFor(200, [] { drain(); return g_data.done == g_data.next || !g_running; });
    g_havePeer = false;
    g_kept.count = 0;
    if (!g_running) return;
    uint8_t q[8] = {};
    bool ok = fifoTimes(false) && (fresh() || quota(false));
    if (g_sent) ok = ok && macContext(MODIFY, false, 0);
    if (fresh()) { put16(q + 4, 0xFFFF); ok = ok && command(FLUSH, q, 8) && newQueue(false); }
    else { put32(q, 1u << g_data.id); put16(q + 4, 1); ok = ok && command(FLUSH, q, 8); }
    memset(q, 0, sizeof(q));
    ok = ok && command(REMOVE_STATION, q, 4) && binding(REMOVE) && macContext(REMOVE, false, 0);
    if (fresh()) ok = ok && phyContext(0, REMOVE, g_peer.channel);
    if (!ok) stopChip(); // begin again next time
}
static bool tune(void*, const AccessPoint& ap, bool join) {
    if (!g_running || !join) return false;
    intelLeave();
    if (!g_running && intelStart(g_regs, g_card->id)) return false;
    g_peer = ap;
    g_beacon.known = g_session = g_sent = false;
    g_beacon.dtim = 0;
    g_top = ap.rssi > -65 ? 0 : 3;
    g_tried = g_bad = 0;
    bool ok;
    if (fresh()) {
        memset(g_data.desc, 0, ENTRIES * 256);
        g_data.next = g_data.done = g_data.count = 0;
        ok = phyContext(0, ADD, ap.channel) && radioChains();
    } else {
        static bool wasTwo = true;
        bool two = ap.channel <= 14;
        if (has(g_can, CAN_BIND2) && two != wasTwo) ok = phyContext(0, REMOVE, two ? 36 : 1) && phyContext(0, ADD, ap.channel);
        else ok = phyContext(0, MODIFY, ap.channel);
        wasTwo = two;
    }
    g_havePeer = true;
    ok = ok && macContext(ADD, false, 0) && binding(ADD) && station(false);
    if (fresh()) ok = ok && newQueue(true);
    ok = ok && rates();
    if (ok) {
        // Stay on this channel until we have joined.
        uint8_t* q = blank();
        if (fresh()) { put32(q + 4, ADD); put32(q + 12, 900); ok = command(SESSION, q, 24); }
        else {
            put32(q + 4, ADD);
            put32(q + 16, 500);
            put32(q + 24, 1);
            put32(q + 28, 900);
            q[32] = 1;
            put16(q + 34, 1u | 1u << 1 | 1u << 11);
            ok = command(TIME_EVENT, q, 36);
        }
        if (ok) waitFor(1000, [] { drain(); return g_session || !g_running; });
    }
    if (!ok || !g_running) { g_havePeer = false; stopChip(); return false; }
    return true;
}
static bool associated(void*, const AccessPoint& ap, uint16_t aid) {
    // The firmware wants to know when the access point sends its beacons.
    waitFor(400, [] { drain(); return g_beacon.known || !g_running; });
    g_sent = true;
    bool ok = station(true) && macContext(MODIFY, true, aid) && fifoTimes(true);
    uint8_t* q = blank();
    q[0] = q[3] = 1;
    memcpy(q + 4, ap.bssid, 6);
    ok = ok && command(MULTICAST, q, 12);
    q = blank();
    put16(q + 6, 25); // awake all the time; say hello every 25 seconds
    ok = ok && command(MAC_POWER, q, 40);
    return ok && (fresh() || quota(true));
}

static bool send(void*, const uint8_t* frame, uint16_t len) {
    if (!g_running || !g_havePeer || len < 24 || len > SLOT - 128) return false;
    Queue& r = g_data;
    auto waiting = [] { return (g_data.next + ENTRIES - g_data.done) % ENTRIES; };
    if (waiting() >= SLOTS - 2) {
        uint32_t start = timerMillis();
        while (waiting() >= SLOTS - 2 && g_running && timerMillis() - start < 100) drain();
        if (waiting() >= SLOTS - 2) return false;
    }
    uint32_t type = frame[0] >> 2 & 3, i = r.next;
    bool data = type == 2, group = frame[4] & 1, five = g_peer.channel > 14;
    uint32_t head = data ? (frame[0] & 0x80 ? 26 : 24) : 24, pad = -head & 3;
    if (data && (frame[1] & 3) == 3) return false;
    bool keyMessage = data && len > 32 && frame[30] == 0x88 && frame[31] == 0x8E && !(frame[1] & 0x40);
    bool slow = !data || group || keyMessage;
    uint8_t* p = g_slots + (i % SLOTS) * SLOT;
    memset(p, 0, 128);
    p[0] = 0x1C;
    p[2] = static_cast<uint8_t>(i);
    p[3] = static_cast<uint8_t>(r.id);
    uint8_t* t = p + 4;
    put16(t, len);
    uint32_t size;
    if (fresh()) {
        bool third = g_card->family >= AX210, renumbered = version(1, 0x1C, true) != 99 && version(1, 0x1C, true) > 6;
        uint32_t flags = slow ? 1 | (keyMessage ? 4 : 0) : 0, assist = pad ? 1u << 13 : 0;
        uint32_t rate = !slow ? 0 : 1u << 14 | (renumbered ? (five ? 1u << 8 : 0) : five ? 13 : 10 | 1u << 9);
        if (third) { put16(t + 2, flags); put32(t + 4, assist); }
        else { put16(t + 2, assist); put32(t + 4, flags); }
        put32(t + 16, rate);
        size = third ? 28 : 20;
    } else {
        uint32_t flags = 1u << 12 | (group ? 0 : 1u << 3) | (head == 26 ? 0 : 1u << 13) | (pad ? 1u << 20 : 0) | (slow ? 0 : 1u << 4);
        if (pad) put16(t + 2, 1u << 13);
        put32(t + 4, flags);
        if (slow) put32(t + 12, rateAntenna() | (five ? 13 : 10 | 1u << 9));
        else t[18] = static_cast<uint8_t>(g_top);
        put32(t + 40, 0xFFFFFFFF);
        put32(t + 44, dma(t + 8));
        t[49] = 3; t[50] = slow ? 3 : 7;
        t[51] = data ? 0 : 8;
        put16(t + 52, data ? 0 : (frame[0] & 0xD0) ? 2 : 3);
        size = 56;
    }
    uint8_t* h = t + size;
    memcpy(h, frame, head);
    uint8_t* body = h + head + pad;
    memcpy(body, frame + head, len - head);
    uint8_t* desc = r.desc + i * (fresh() ? 256 : 128);
    memset(desc, 0, fresh() ? 256 : 128);
    uint32_t first = fresh() ? 20 : 16;
    piece(desc, 0, p, first);
    piece(desc, 1, p + first, static_cast<uint32_t>(body - p) - first);
    if (len > head) piece(desc, 2, body, len - head);
    kick(r, STATION, len, len > head ? 3 : 2);
    return true;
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
    for (int k = 0; k < 64; k++) {
        bool any = false;
        uint32_t n = takeOne(out, cap, &any);
        if (n) return static_cast<uint16_t>(n);
        if (!any) break;
    }
    return 0;
}
void intelOps(StaOps& ops) { ops = StaOps{nullptr, send, receive, tune, associated}; }
