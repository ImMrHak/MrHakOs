#include <cards.hpp>
#include <heap.hpp>
#include <interrupts.hpp>
#include <memory.hpp>
#include <serial.hpp>
#include <string.hpp>

// Intel's E1000 family: single cards since 2001, and the ones inside the chipsets of laptops and
// boards (82566 to I219). The firmware has already prepared the part that drives the cable, so
// this leaves it alone. Reference: Intel 8254x and 82574 software developer's manuals.

namespace {
struct Received { volatile uint64_t at; volatile uint16_t length, sum; volatile uint8_t state, errors; volatile uint16_t more; };
struct Sent { volatile uint64_t at; volatile uint16_t length; volatile uint8_t sum, command, state, start; volatile uint16_t more; };
const uint32_t MANY = 128, SENDS = 32, SIZE = 2048;
enum { CTRL = 0x0000, STATUS = 0x0008, IMC = 0x00D8, RCTL = 0x0100, TCTL = 0x0400, GAP = 0x0410, RX = 0x2800, TX = 0x3800, FILTER = 0x5008, GROUPS = 0x5200, ADDRESS = 0x5400 };
uintptr_t g_at;
Received* g_rx;
Sent* g_tx;
uint8_t *g_in, *g_out;
uint32_t g_rxAt, g_txAt;
WiredCard g_card;

uint32_t rd(uint32_t r) { return *reinterpret_cast<volatile uint32_t*>(g_at + r); }
void wr(uint32_t r, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(g_at + r) = v; }
uint32_t low(const void* p) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p)); }

bool send(void*, const uint8_t* frame, uint32_t len) {
    Sent& e = g_tx[g_txAt];
    if (len > 1518) return false;
    for (int spin = 0; !(e.state & 1); spin++) if (spin == 300000) return false; // still on its way
    uint8_t* p = g_out + g_txAt * SIZE;
    memcpy(p, frame, len);
    if (len < 60) { memset(p + len, 0, 60 - len); len = 60; }
    e.at = low(p); e.length = static_cast<uint16_t>(len);
    e.sum = e.start = e.state = 0; e.more = 0;
    e.command = 0x0B;                   // the whole frame, add the check sum, tell when it is gone
    asm volatile("" ::: "memory");
    g_txAt = (g_txAt + 1) % SENDS;
    wr(TX + 0x18, g_txAt);
    return true;
}
uint32_t receive(void*, uint8_t* to, uint32_t cap) {
    for (uint32_t i = 0; i < MANY; i++) {
        Received& e = g_rx[g_rxAt];
        if (!(e.state & 1)) return 0;
        asm volatile("" ::: "memory");
        const uint32_t n = e.length, at = g_rxAt;
        const bool good = e.state & 2 && n >= 14 && n <= SIZE && n <= cap; // in one piece
        if (good) memcpy(to, g_in + at * SIZE, n);
        e.state = 0; e.errors = 0; e.length = 0;
        asm volatile("" ::: "memory");
        wr(RX + 0x18, at);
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

WiredCard* e1000Start(const PciDeviceInfo& d) {
    Pci::writeConfig16(d.bus, d.device, d.function, 4, static_cast<uint16_t>(Pci::readConfig16(d.bus, d.device, d.function, 4) | 6 | 1 << 10)); // memory, bus master, no INTx
    if (d.bar0 & 1 || !(d.bar0 & ~15u)) return nullptr;
    g_at = mapDevice(static_cast<uint64_t>((d.bar0 & 6) == 4 ? d.bar1 : 0) << 32 | (d.bar0 & ~15u), 0x20000);
    if (!g_at || rd(STATUS) == 0xFFFFFFFF) return nullptr;
    wr(IMC, 0xFFFFFFFF);                // no interrupts
    wr(RCTL, 0); wr(TCTL, 0);           // what the firmware left running
    pitSleepMs(10);
    wr(CTRL, rd(CTRL) | 1 << 6);        // link up
    const uint32_t a = rd(ADDRESS), b = rd(ADDRESS + 4);
    for (int i = 0; i < 6; i++) g_card.port.mac[i] = static_cast<uint8_t>(i < 4 ? a >> (8 * i) : b >> (8 * (i - 4)));
    const uint32_t bytes = 4096 + (MANY + SENDS) * SIZE;
    uint8_t* raw = static_cast<uint8_t*>(kmalloc(bytes + 4096));
    if (!raw) return nullptr;
    uint8_t* m = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(raw) + 4095) & ~static_cast<uintptr_t>(4095));
    memset(m, 0, bytes);
    g_rx = reinterpret_cast<Received*>(m); g_tx = reinterpret_cast<Sent*>(m + 2048);
    g_in = m + 4096; g_out = g_in + MANY * SIZE;
    for (uint32_t i = 0; i < MANY; i++) g_rx[i].at = low(g_in + i * SIZE);
    for (uint32_t i = 0; i < SENDS; i++) g_tx[i].state = 1;
    g_rxAt = g_txAt = 0;
    for (uint32_t i = 0; i < 32; i++) wr(GROUPS + i * 4, 0xFFFFFFFF); // every group: IPv6 needs several
    wr(RX, low(g_rx)); wr(RX + 4, 0); wr(RX + 8, MANY * 16); wr(RX + 0x10, 0); wr(RX + 0x18, MANY - 1);
    wr(TX, low(g_tx)); wr(TX + 4, 0); wr(TX + 8, SENDS * 16); wr(TX + 0x10, 0); wr(TX + 0x18, 0);
    wr(FILTER, rd(FILTER) & ~0x8000u);  // the simple kind of entries
    wr(GAP, 0x0060200A);
    wr(TCTL, 0x010400FA);               // out: on, short ones are filled up
    wr(RCTL, 0x04008012);               // in: on, broadcasts and all groups, without the check sum
    g_card.port.self = nullptr; g_card.port.send = send; g_card.port.receive = receive;
    g_card.port.name = "Intel E1000";
    g_card.linked = linked; g_card.use = use;
    return &g_card;
}
