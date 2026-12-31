#include <cards.hpp>
#include <heap.hpp>
#include <interrupts.hpp>
#include <memory.hpp>
#include <serial.hpp>
#include <string.hpp>

// Intel's gigabit cards for servers and boards (82575 to I354, I210, I211) and those with 2.5
// gigabits (I225, I226). One queue each way, without interrupts: the network looks by itself.
// References: Intel 82576, I210 and I350 datasheets. The numbers of the models were collected
// from Intel's documents and the lists of PCI devices.

int intelKind(uint16_t id) {
    static const uint16_t OLD[] = { // 8254x, 8257x, 82583, and those inside chipsets: 82577 to 82579, I217, I218, I219
        0x1000, 0x1001, 0x1004, 0x1008, 0x1009, 0x100C, 0x100D, 0x100E, 0x100F, 0x1010, 0x1011, 0x1012, 0x1013, 0x1014, 0x1015, 0x1016, 0x1017, 0x1018, 0x1019, 0x101A, 0x101D, 0x101E,
        0x1026, 0x1027, 0x1028, 0x1075, 0x1076, 0x1077, 0x1078, 0x1079, 0x107A, 0x107B, 0x107C, 0x108A, 0x1099, 0x10B5,
        0x105E, 0x105F, 0x1060, 0x10A4, 0x10A5, 0x10BC, 0x10D9, 0x10DA, 0x10D5, 0x107D, 0x107E, 0x107F, 0x10B9, 0x108B, 0x108C, 0x109A, 0x10D3, 0x10F6, 0x150C, 0x1096, 0x1098, 0x10BA, 0x10BB,
        0x1049, 0x104A, 0x104B, 0x104C, 0x104D, 0x10C4, 0x10C5, 0x294C, 0x10BD, 0x10BF, 0x10C0, 0x10C2, 0x10C3, 0x10CB, 0x10CC, 0x10CD, 0x10CE, 0x10DE, 0x10DF, 0x10E5, 0x10F5, 0x1501, 0x1525,
        0x10EA, 0x10EB, 0x10EF, 0x10F0, 0x1502, 0x1503, 0x153A, 0x153B, 0x155A, 0x1559, 0x15A0, 0x15A1, 0x15A2, 0x15A3, 0x156F, 0x1570, 0x15B7, 0x15B8, 0x15B9, 0x15D6, 0x15D7, 0x15D8, 0x15E3,
        0x15BB, 0x15BC, 0x15BD, 0x15BE, 0x15DF, 0x15E0, 0x15E1, 0x15E2, 0x0D4C, 0x0D4D, 0x0D4E, 0x0D4F, 0x0D53, 0x0D55, 0x15F4, 0x15F5, 0x15F9, 0x15FA, 0x15FB, 0x15FC, 0x1A1C, 0x1A1D, 0x1A1E, 0x1A1F,
        0x0DC5, 0x0DC6, 0x0DC7, 0x0DC8, 0x550A, 0x550B, 0x550C, 0x550D, 0x550E, 0x550F, 0x5510, 0x5511, 0x57A0, 0x57A1};
    static const uint16_t SERVER[] = {0x10A7, 0x10A9, 0x10D6, 0x10C9, 0x10E6, 0x10E7, 0x10E8, 0x1526, 0x150A, 0x1518, 0x150D, 0x150E, 0x150F, 0x1510, 0x1511, 0x1516, 0x1527, 0x0438, 0x043A, 0x043C, 0x0440,
        0x1521, 0x1522, 0x1523, 0x1524, 0x1546, 0x1533, 0x1536, 0x1537, 0x1538, 0x157B, 0x157C, 0x1539, 0x1F40, 0x1F41, 0x1F45};
    static const uint16_t FASTER[] = {0x15F2, 0x15F3, 0x15F7, 0x0D9F, 0x3100, 0x3101, 0x5502, 0x125B, 0x125C, 0x125D, 0x125E};
    for (uint16_t k : OLD) if (k == id) return 1;
    for (uint16_t k : SERVER) if (k == id) return 2;
    for (uint16_t k : FASTER) if (k == id) return 3;
    return 0;
}

namespace {
enum { CTRL = 0x0000, STATUS = 0x0008, RCTL = 0x0100, TCTL = 0x0400, PHY = 0x0020, IMC = 0x150C, GROUPS = 0x5200, ADDRESS = 0x5400, RX = 0xC000, TX = 0xE000, // of queue 0:
       BASE = 0x00, BASE_HIGH = 0x04, LENGTH = 0x08, SPLIT = 0x0C, HEAD = 0x10, TAIL = 0x18, SWITCH = 0x28 };
const uint32_t MANY = 128, SENDS = 32, SIZE = 2048;
struct Entry { volatile uint32_t a, b, c, d; };
uintptr_t g_at;
Entry *g_rx, *g_tx;
uint8_t *g_in, *g_out;
uint32_t g_rxAt, g_txAt;
WiredCard g_card;

uint32_t rd(uint32_t r) { return *reinterpret_cast<volatile uint32_t*>(g_at + r); }
void wr(uint32_t r, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(g_at + r) = v; }
uint32_t low(const void* p) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p)); }
bool until(uint32_t r, uint32_t mask, uint32_t want, uint32_t ms) { for (uint32_t i = 0; (rd(r) & mask) != want; i++) { if (i == ms) return false; pitSleepMs(1); } return true; }

void offer(uint32_t i) { Entry& e = g_rx[i]; e.a = low(g_in + i * SIZE); e.b = 0; e.d = 0; e.c = 0; }
bool send(void*, const uint8_t* frame, uint32_t len) {
    Entry& e = g_tx[g_txAt];
    if (len > 1518) return false;
    for (int spin = 0; !(e.d & 1); spin++) if (spin == 300000) return false; // still on its way
    uint8_t* p = g_out + g_txAt * SIZE;
    memcpy(p, frame, len);
    if (len < 60) { memset(p + len, 0, 60 - len); len = 60; }
    e.a = low(p); e.b = 0;
    e.d = len << 14;
    asm volatile("" ::: "memory");
    e.c = len | 3u << 20 | 1u << 29 | 1u << 24 | 1u << 25 | 1u << 27; // data, whole frame, with check sum, tell when it is gone
    asm volatile("" ::: "memory");
    g_txAt = (g_txAt + 1) % SENDS;
    wr(TX + TAIL, g_txAt);
    return true;
}
uint32_t receive(void*, uint8_t* to, uint32_t cap) {
    for (uint32_t i = 0; i < MANY; i++) {
        const Entry& e = g_rx[g_rxAt];
        const uint32_t state = e.c;
        if (!(state & 1)) return 0;
        asm volatile("" ::: "memory");
        const uint32_t n = e.d & 0xFFFF, at = g_rxAt;
        const bool good = state & 2 && n >= 14 && n <= cap && n <= SIZE; // in one piece
        if (good) memcpy(to, g_in + at * SIZE, n);
        offer(at);
        asm volatile("" ::: "memory");
        wr(RX + TAIL, at);
        g_rxAt = (g_rxAt + 1) % MANY;
        if (good) return n;
    }
    return 0;
}
bool linked() { return rd(STATUS) & 2; }
void use(const uint8_t m[6]) {
    wr(ADDRESS, static_cast<uint32_t>(m[0]) | static_cast<uint32_t>(m[1]) << 8 | static_cast<uint32_t>(m[2]) << 16 | static_cast<uint32_t>(m[3]) << 24);
    wr(ADDRESS + 4, static_cast<uint32_t>(m[4]) | static_cast<uint32_t>(m[5]) << 8 | 1u << 31);
}
}

WiredCard* intelStart(const PciDeviceInfo& d) {
    Pci::writeConfig16(d.bus, d.device, d.function, 4, static_cast<uint16_t>(Pci::readConfig16(d.bus, d.device, d.function, 4) | 6 | 1 << 10)); // memory, bus master, no INTx
    if (d.bar0 & 1 || !(d.bar0 & ~15u)) return nullptr;
    g_at = mapDevice(static_cast<uint64_t>((d.bar0 & 6) == 4 ? d.bar1 : 0) << 32 | (d.bar0 & ~15u), 0x20000);
    if (!g_at || rd(STATUS) == 0xFFFFFFFF) return nullptr;
    wr(IMC, 0xFFFFFFFF);
    wr(RCTL, 0); wr(TCTL, 1 << 3);
    wr(CTRL, rd(CTRL) | 1 << 2);                // finish what is on the bus
    until(STATUS, 1 << 19, 0, 100);
    wr(CTRL, rd(CTRL) | (intelKind(d.deviceId) == 3 ? 1u << 29 : 1u << 26)); // start afresh; the cable is asked again
    pitSleepMs(20);
    if (!until(STATUS, 1 << 21, 1 << 21, 200)) pitSleepMs(20); // its settings are read
    wr(IMC, 0xFFFFFFFF);
    const uint32_t a = rd(ADDRESS), b = rd(ADDRESS + 4);
    for (int i = 0; i < 6; i++) g_card.port.mac[i] = static_cast<uint8_t>(i < 4 ? a >> (8 * i) : b >> (8 * (i - 4)));

    const uint32_t bytes = 8192 + (MANY + SENDS) * SIZE;
    uint8_t* raw = static_cast<uint8_t*>(kmalloc(bytes + 4096));
    if (!raw) return nullptr;
    uint8_t* m = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(raw) + 4095) & ~static_cast<uintptr_t>(4095));
    memset(m, 0, bytes);
    g_rx = reinterpret_cast<Entry*>(m); g_tx = reinterpret_cast<Entry*>(m + 4096);
    g_in = m + 8192; g_out = g_in + MANY * SIZE;
    for (uint32_t i = 0; i < MANY; i++) offer(i);
    for (uint32_t i = 0; i < SENDS; i++) g_tx[i].d = 1;
    g_rxAt = g_txAt = 0;

    for (uint32_t i = 0; i < 128; i++) wr(GROUPS + i * 4, 0xFFFFFFFF); // every group: IPv6 needs several
    wr(CTRL, (rd(CTRL) & ~(1u << 11 | 1u << 12)) | 1 << 6);             // link up, as fast as both can
    // Most ask the other end of the cable by themselves after the start; some want to be told.
    wr(PHY, 1u << 26 | (intelKind(d.deviceId) == 3 ? 0u : 1u) << 21 | 0x1200); // register 0: agree on the speed, now
    until(PHY, 1u << 28, 1u << 28, 10);
    wr(RX + SWITCH, 0);
    wr(RX + BASE, low(g_rx)); wr(RX + BASE_HIGH, 0); wr(RX + LENGTH, MANY * 16);
    wr(RX + SPLIT, SIZE / 1024 | 1u << 25);                             // the newer kind of entry, one buffer each
    wr(RX + HEAD, 0); wr(RX + TAIL, 0);
    wr(RX + SWITCH, 1u << 25 | 1 << 16 | 8 << 8 | 8);
    bool ok = until(RX + SWITCH, 1u << 25, 1u << 25, 50);
    wr(RCTL, 1 << 1 | 1 << 15 | 1 << 26);                               // on, broadcasts, without the check sum
    wr(RX + TAIL, MANY - 1);
    wr(TX + SWITCH, 0);
    wr(TX + BASE, low(g_tx)); wr(TX + BASE_HIGH, 0); wr(TX + LENGTH, SENDS * 16);
    wr(TX + HEAD, 0); wr(TX + TAIL, 0);
    wr(TX + SWITCH, 1u << 25 | 1 << 16 | 1 << 8 | 8);
    ok = until(TX + SWITCH, 1u << 25, 1u << 25, 50) && ok;
    wr(TCTL, 1 << 1 | 1 << 3 | 15 << 4 | 64 << 12);
    if (!ok) { Serial::writeString("[net] Intel gigabit: the card did not start\n"); return nullptr; }
    g_card.port.self = nullptr; g_card.port.send = send; g_card.port.receive = receive;
    g_card.port.name = intelKind(d.deviceId) == 3 ? "Intel 2.5 gigabit" : "Intel gigabit";
    g_card.linked = linked; g_card.use = use;
    return &g_card;
}
