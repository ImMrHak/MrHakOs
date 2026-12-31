#include <cards.hpp>
#include <heap.hpp>
#include <io.hpp>
#include <memory.hpp>
#include <rtl8125.hpp>
#include <serial.hpp>
#include <string.hpp>

// Realtek's wired cards: RTL8139 (100 megabits, also in QEMU), RTL8111, 8168 and 8169 (1 gigabit,
// on most boards), and RTL8125 (2.5 gigabits), whose start is in rtl8125.cpp. All without
// interrupts: the network looks by itself. References: Realtek's datasheets of the RTL8139C and
// the RTL8169S; for the newer ones nothing is published beyond the driver of Linux.

namespace {
uintptr_t g_at;                         // registers: a port, or memory
bool g_memory = false, g_is8125 = false;
WiredCard g_card;

uint8_t rd8(uint16_t r) { return g_memory ? *reinterpret_cast<volatile uint8_t*>(g_at + r) : inb(static_cast<uint16_t>(g_at + r)); }
uint16_t rd16(uint16_t r) { return g_memory ? *reinterpret_cast<volatile uint16_t*>(g_at + r) : inw(static_cast<uint16_t>(g_at + r)); }
void wr8(uint16_t r, uint8_t v) { if (g_memory) *reinterpret_cast<volatile uint8_t*>(g_at + r) = v; else outb(static_cast<uint16_t>(g_at + r), v); }
void wr16(uint16_t r, uint16_t v) { if (g_memory) *reinterpret_cast<volatile uint16_t*>(g_at + r) = v; else outw(static_cast<uint16_t>(g_at + r), v); }
void wr32(uint16_t r, uint32_t v) { if (g_memory) *reinterpret_cast<volatile uint32_t*>(g_at + r) = v; else outl(static_cast<uint16_t>(g_at + r), v); }
uint32_t low(const void* p) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p)); }
void enable(const PciDeviceInfo& d) { Pci::writeConfig16(d.bus, d.device, d.function, 4, static_cast<uint16_t>(Pci::readConfig16(d.bus, d.device, d.function, 4) | 7)); } // ports, memory, bus master
void use(const uint8_t m[6]) { // both kinds keep it at the same place, behind a lock
    wr8(0x50, 0xC0);
    wr32(0, static_cast<uint32_t>(m[0]) | static_cast<uint32_t>(m[1]) << 8 | static_cast<uint32_t>(m[2]) << 16 | static_cast<uint32_t>(m[3]) << 24);
    wr32(4, static_cast<uint32_t>(m[4]) | static_cast<uint32_t>(m[5]) << 8);
    wr8(0x50, 0);
}
WiredCard* ready(const char* name, bool (*send)(void*, const uint8_t*, uint32_t), uint32_t (*receive)(void*, uint8_t*, uint32_t), bool (*linked)()) {
    g_card.port.self = nullptr; g_card.port.send = send; g_card.port.receive = receive; g_card.port.name = name;
    g_card.linked = linked; g_card.use = use;
    return &g_card;
}

// ---------------------------------------------------------------------------
// RTL8139: what comes in lies in one ring, frame behind frame
// ---------------------------------------------------------------------------
const uint32_t RING = 32768;            // must hold what TCP may send at once
uint8_t *g_ring, *g_out;                // g_out: four places for sending
uint32_t g_ringAt, g_outAt;

bool send8139(void*, const uint8_t* frame, uint32_t len) {
    if (len > 1518) return false;
    const uint16_t state = static_cast<uint16_t>(0x10 + g_outAt * 4);
    uint8_t* p = g_out + g_outAt * 2048;
    memcpy(p, frame, len);
    if (len < 60) { memset(p + len, 0, 60 - len); len = 60; }
    wr32(static_cast<uint16_t>(0x20 + g_outAt * 4), low(p));
    wr32(state, len);
    for (int spin = 0; spin < 100000; spin++) if (inl(static_cast<uint16_t>(g_at + state)) & (1 << 15 | 1 << 14)) break; // gone, or given up
    g_outAt = (g_outAt + 1) & 3;
    return true;
}
uint32_t receive8139(void*, uint8_t* to, uint32_t cap) {
    for (int i = 0; i < 16; i++) {
        if (rd8(0x37) & 1) return 0;    // empty
        const uint16_t state = *reinterpret_cast<volatile uint16_t*>(g_ring + g_ringAt), size = *reinterpret_cast<volatile uint16_t*>(g_ring + g_ringAt + 2);
        if (size < 4 || size > 1600) return 0;
        const uint32_t n = size - 4u;   // without the check sum
        const bool good = state & 1 && n <= cap;
        if (good) memcpy(to, g_ring + g_ringAt + 4, n);
        g_ringAt = ((g_ringAt + size + 4 + 3) & ~3u) % RING;
        wr16(0x38, static_cast<uint16_t>(g_ringAt - 16));
        wr16(0x3E, 1);
        if (good) return n;
    }
    return 0;
}

// ---------------------------------------------------------------------------
// The gigabit cards: lists of buffers
// ---------------------------------------------------------------------------
struct Entry { volatile uint32_t command, vlan, at, high; };
const uint32_t OWN = 1u << 31, LAST = 1u << 30, BEGIN = 1u << 29, END = 1u << 28; // LAST: of the list; BEGIN, END: of a frame
const uint32_t MANY = 128, SENDS = 16, SIZE = 2048; // a burst of a gigabit while the processor is busy
Entry *g_rx, *g_tx;
uint8_t* g_data;
uint32_t g_rxAt, g_txAt;

bool rings() {
    const size_t bytes = 4096 + (MANY + SENDS) * SIZE;
    uintptr_t m = reinterpret_cast<uintptr_t>(kmalloc(bytes + 4096));
    if (!m) { Serial::writeString("[net] no memory for the Realtek rings\n"); return false; }
    m = (m + 4095) & ~static_cast<uintptr_t>(4095);
    memset(reinterpret_cast<void*>(m), 0, bytes);
    g_rx = reinterpret_cast<Entry*>(m); g_tx = reinterpret_cast<Entry*>(m + 3072); g_data = reinterpret_cast<uint8_t*>(m + 4096);
    for (uint32_t i = 0; i < MANY; i++) { g_rx[i].at = low(g_data + i * SIZE); g_rx[i].command = OWN | (i == MANY - 1 ? LAST : 0) | SIZE; }
    for (uint32_t i = 0; i < SENDS; i++) { g_tx[i].at = low(g_data + (MANY + i) * SIZE); g_tx[i].command = i == SENDS - 1 ? LAST : 0; }
    g_rxAt = g_txAt = 0;
    return true;
}
bool sendGigabit(void*, const uint8_t* frame, uint32_t len) {
    Entry& e = g_tx[g_txAt];
    if (len > 1518) return false;
    for (int spin = 0; e.command & OWN; spin++) if (spin == 300000) return false; // still on its way
    uint8_t* p = g_data + (MANY + g_txAt) * SIZE;
    memcpy(p, frame, len);
    if (len < 60) { memset(p + len, 0, 60 - len); len = 60; }
    e.vlan = 0; e.at = low(p); e.high = 0;
    asm volatile("" ::: "memory");
    e.command = OWN | BEGIN | END | (g_txAt == SENDS - 1 ? LAST : 0) | len;
    if (g_is8125) rtl8125Kick(g_at); else wr8(0x38, 0x40);
    g_txAt = (g_txAt + 1) % SENDS;      // it goes on by itself; the next frame has a place of its own
    return true;
}
uint32_t receiveGigabit(void*, uint8_t* to, uint32_t cap) {
    for (uint32_t i = 0; i < MANY; i++) {
        Entry& e = g_rx[g_rxAt];
        const uint32_t c = e.command;
        if (c & OWN) return 0;
        asm volatile("" ::: "memory");
        const uint32_t size = c & 0x3FFF, n = size - 4; // without the check sum
        const bool good = (c & (BEGIN | END)) == (BEGIN | END) && size >= 4 && size <= SIZE && n <= cap;
        if (good) memcpy(to, g_data + g_rxAt * SIZE, n);
        e.vlan = 0; e.at = low(g_data + g_rxAt * SIZE); e.high = 0;
        asm volatile("" ::: "memory");
        e.command = OWN | (g_rxAt == MANY - 1 ? LAST : 0) | SIZE;
        g_rxAt = (g_rxAt + 1) % MANY;
        if (!g_is8125) wr16(0x3E, 1);
        if (good) return n;
    }
    return 0;
}
WiredCard* start8139(const PciDeviceInfo& d) {
    enable(d);
    g_at = d.bar0 & ~3u;
    if (!g_at) return nullptr;
    wr8(0x52, 0);                       // wake it
    wr8(0x37, 0x10);                    // start afresh
    for (int spin = 0; spin < 100000 && rd8(0x37) & 0x10; spin++) {}
    const uintptr_t raw = reinterpret_cast<uintptr_t>(kmalloc(RING + 16 + 1536 + 4 * 2048 + 16));
    if (!raw) return nullptr;
    g_ring = reinterpret_cast<uint8_t*>((raw + 15) & ~static_cast<uintptr_t>(15));
    g_out = g_ring + RING + 16 + 1536;
    memset(g_ring, 0, RING + 16 + 1536);
    g_ringAt = g_outAt = 0;
    wr32(0x30, low(g_ring));
    wr32(0x44, 0x0F | 1 << 7 | 2 << 11); // everything for us, groups, broadcasts; a ring of 32 KiB, a frame may stick out at its end
    wr32(0x08, 0xFFFFFFFF); wr32(0x0C, 0xFFFFFFFF); // every group: IPv6 needs several
    wr32(0x40, 0x03000700);
    wr16(0x3C, 0);                      // no interrupts
    wr16(0x3E, 0xFFFF);
    wr8(0x37, 0x0C);                    // in and out
    for (uint16_t i = 0; i < 6; i++) g_card.port.mac[i] = rd8(i);
    return ready("RTL8139", send8139, receive8139, [] { return !(rd8(0x58) & 4); });
}
WiredCard* start8168(const PciDeviceInfo& d) {
    // Which of the areas works depends on the firmware. Ports first.
    const uint32_t bars[6] = {d.bar0, d.bar1, d.bar2, d.bar3, d.bar4, d.bar5};
    for (int turn = 0; turn < 2 && !g_at; turn++) for (uint32_t b : bars) if (!g_at && b && b != 0xFFFFFFFF && (b & 1) == (turn ? 0u : 1u)) { g_at = b & (turn ? ~15u : ~3u); g_memory = turn; }
    if (!g_at) { Serial::writeString("[net] RTL8168/8169 found, but none of its areas can be used\n"); return nullptr; }
    enable(d);
    wr8(0x50, 0xC0);                    // open the lock
    wr8(0x52, 0x00);                    // some stay asleep after the firmware
    wr8(0x37, 0x10);                    // start afresh
    for (int spin = 0; spin < 1000000 && rd8(0x37) & 0x10; spin++) {}
    for (uint16_t i = 0; i < 6; i++) g_card.port.mac[i] = rd8(i);
    if (!rings()) return nullptr;
    wr8(0x50, 0xC0);
    wr16(0x3C, 0);                      // no interrupts
    wr16(0x3E, 0xFFFF);
    wr32(0x08, 0xFFFFFFFF); wr32(0x0C, 0xFFFFFFFF); // every group: IPv6 needs several
    wr32(0x44, 0x0000E70F);             // broadcasts, groups and what is for us
    wr32(0x40, 0x03000700);
    wr16(0xDA, 0x1FFF);                 // the longest frame to come in,
    wr8(0xEC, 0x3B);                    // and to go out
    wr16(0xE0, static_cast<uint16_t>(rd16(0xE0) & ~0x0010)); // addresses of 32 bits
    wr32(0x20, low(g_tx)); wr32(0x24, 0);
    wr32(0xE4, low(g_rx)); wr32(0xE8, 0);
    wr8(0x37, 0x0C);                    // in and out
    wr16(0x3E, 0xFFFF);
    wr8(0x50, 0x00);
    for (int spin = 0; spin < 2000000 && !(rd8(0x6C) & 2); spin++) {} // the cable needs a moment
    return ready("RTL8168/8169", sendGigabit, receiveGigabit, [] { return (rd8(0x6C) & 2) != 0; });
}
WiredCard* start8125(const PciDeviceInfo& d) { // its further registers can only be reached through memory
    enable(d);
    g_at = mapDevice(static_cast<uint64_t>((d.bar2 & 6) == 4 ? d.bar3 : 0) << 32 | (d.bar2 & ~15u), 0x10000);
    g_memory = g_is8125 = true;
    if (!g_at) { Serial::writeString("[net] RTL8125: registers not reachable\n"); return nullptr; }
    if (!rings()) return nullptr;
    for (uint16_t i = 0; i < 6; i++) g_card.port.mac[i] = rd8(i);
    if (!rtl8125Start(g_at, low(g_tx), low(g_rx))) { Serial::writeString("[net] RTL8125: the chip did not start\n"); return nullptr; }
    return ready("RTL8125 2.5G", sendGigabit, receiveGigabit, [] { uint32_t speed; return rtl8125Link(g_at, &speed); });
}
}
bool realtekKnown(uint16_t id) { return id == 0x8139 || id == 0x8168 || id == 0x8169 || id == 0x8161 || id == 0x8125; }
WiredCard* realtekStart(const PciDeviceInfo& d) { return d.deviceId == 0x8139 ? start8139(d) : d.deviceId == 0x8125 ? start8125(d) : start8168(d); }
