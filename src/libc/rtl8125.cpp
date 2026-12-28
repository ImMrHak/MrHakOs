#include <rtl8125.hpp>

// The start-up order and the undocumented "OCP" values follow what the Linux
// r8169 driver does for these chips; Realtek publishes no manual.
#ifdef RTL8125_MODEL // the host test replaces the chip
uint32_t modelRead(uint32_t off, int size);
void modelWrite(uint32_t off, uint32_t v, int size);
void pitSleepMs(uint32_t ms);
static uint8_t r8(uintptr_t, uint32_t o) { return static_cast<uint8_t>(modelRead(o, 1)); }
static uint16_t r16(uintptr_t, uint32_t o) { return static_cast<uint16_t>(modelRead(o, 2)); }
static uint32_t r32(uintptr_t, uint32_t o) { return modelRead(o, 4); }
static void w8(uintptr_t, uint32_t o, uint8_t v) { modelWrite(o, v, 1); }
static void w16(uintptr_t, uint32_t o, uint16_t v) { modelWrite(o, v, 2); }
static void w32(uintptr_t, uint32_t o, uint32_t v) { modelWrite(o, v, 4); }
#else
#include <interrupts.hpp>
static uint8_t r8(uintptr_t b, uint32_t o) { return *reinterpret_cast<volatile uint8_t*>(b + o); }
static uint16_t r16(uintptr_t b, uint32_t o) { return *reinterpret_cast<volatile uint16_t*>(b + o); }
static uint32_t r32(uintptr_t b, uint32_t o) { return *reinterpret_cast<volatile uint32_t*>(b + o); }
static void w8(uintptr_t b, uint32_t o, uint8_t v) { *reinterpret_cast<volatile uint8_t*>(b + o) = v; }
static void w16(uintptr_t b, uint32_t o, uint16_t v) { *reinterpret_cast<volatile uint16_t*>(b + o) = v; }
static void w32(uintptr_t b, uint32_t o, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(b + o) = v; }
#endif

enum { CHIP_CMD = 0x37, INT_MASK = 0x38, INT_STATUS = 0x3C, TX_CONFIG = 0x40, RX_CONFIG = 0x44, LOCK = 0x50, CONFIG1 = 0x52, CONFIG5 = 0x56,
       PHY_STATUS = 0x6C, EPHY = 0x80, MAC_OCP = 0xB0, PHY_OCP = 0xB8, MCU = 0xD3, RX_MAX = 0xDA, CPLUS = 0xE0, IDLE2 = 0xE2, MISC = 0xF0 };

static uint32_t macRead(uintptr_t b, uint32_t reg) { w32(b, MAC_OCP, reg << 15); return r32(b, MAC_OCP) & 0xFFFF; }
static void macWrite(uintptr_t b, uint32_t reg, uint32_t v) { w32(b, MAC_OCP, 0x80000000u | reg << 15 | v); }
static void macChange(uintptr_t b, uint32_t reg, uint32_t clear, uint32_t set) { macWrite(b, reg, (macRead(b, reg) & ~clear) | set); }

template <typename F> static bool waitFor(F ready) {
    for (int i = 0; i < 50; i++) { if (ready()) return true; pitSleepMs(1); }
    return false;
}
static void phyWrite(uintptr_t b, uint32_t reg, uint32_t v) {
    w32(b, PHY_OCP, 0x80000000u | reg << 15 | v);
    waitFor([&] { return !(r32(b, PHY_OCP) & 0x80000000u); });
}
static uint32_t phyRead(uintptr_t b, uint32_t reg) {
    w32(b, PHY_OCP, reg << 15);
    return waitFor([&] { return (r32(b, PHY_OCP) & 0x80000000u) != 0; }) ? r32(b, PHY_OCP) & 0xFFFF : 0;
}
static void lanesChange(uintptr_t b, uint32_t reg, uint32_t clear, uint32_t set) { // the PCIe side
    reg &= 0x1F;
    w32(b, EPHY, reg << 16);
    if (!waitFor([&] { return (r32(b, EPHY) & 0x80000000u) != 0; })) return;
    w32(b, EPHY, 0x80000000u | reg << 16 | (((r32(b, EPHY) & 0xFFFF) & ~clear) | set));
    waitFor([&] { return !(r32(b, EPHY) & 0x80000000u); });
}

bool rtl8125Start(uintptr_t b, uint32_t txRing, uint32_t rxRing) {
    uint32_t id = r32(b, TX_CONFIG) >> 20 & 0x7CF;
    if (id == 0x7CF) return false; // nothing answers
    bool first = id == 0x609;       // RTL8125A; the others are treated as RTL8125B

    w32(b, INT_MASK, 0);
    // Stop what the firmware may have left running.
    w32(b, MISC, r32(b, MISC) | 1u << 19);
    pitSleepMs(2);
    if (!first) w8(b, CHIP_CMD, r8(b, CHIP_CMD) | 0x80);
    waitFor([&] { return (r8(b, MCU) & 0x30) == 0x30; });
    if (!first) waitFor([&] { return (r16(b, IDLE2) & 0x0103) == 0x0103; });
    w8(b, CHIP_CMD, r8(b, CHIP_CMD) & ~0x0C);
    pitSleepMs(1);
    w8(b, MCU, r8(b, MCU) & 0x7F);
    macChange(b, 0xE8DE, 1u << 14, 0);
    waitFor([&] { return (r8(b, MCU) & 2) != 0; });
    macWrite(b, 0xC0AA, 0x07D0);
    macWrite(b, 0xC0A6, 0x0150);
    macWrite(b, 0xC01E, 0x5555);
    waitFor([&] { return (r8(b, MCU) & 2) != 0; });
    w8(b, CHIP_CMD, 0x10); // reset
    if (!waitFor([&] { return !(r8(b, CHIP_CMD) & 0x10); })) return false;

    w8(b, LOCK, 0xC0);
    w8(b, CONFIG5, r8(b, CONFIG5) & ~1);    // no power saving on the PCIe link
    w8(b, 0x53, r8(b, 0x53) & 0x7F);
    macChange(b, 0xE092, 0x00FF, 0);
    w16(b, CPLUS, 0);
    w8(b, 0x34, 0);
    for (uint32_t i = 0xA00; i < (first ? 0xB00u : 0xA80u); i += 4) w32(b, i, 0); // no interrupt delays
    if (!first) w16(b, 0x7A, 0);
    if (!first) {
        static const uint16_t LANES[][3] = {{0x0B, 0xFFFF, 0xA908}, {0x1E, 0xFFFF, 0x20EB}, {0x4B, 0xFFFF, 0xA908}, {0x5E, 0xFFFF, 0x20EB}, {0x22, 0x30, 0x20}, {0x62, 0x30, 0x20}};
        for (auto& l : LANES) lanesChange(b, l[0], l[1], l[2]);
    }
    w16(b, 0x382, 0x221B);
    w8(b, 0x4500, 0);
    w16(b, 0x4800, 0);
    macChange(b, 0xD40A, 0x0010, 0);
    w8(b, CONFIG1, r8(b, CONFIG1) & ~0x10);
    macWrite(b, 0xC140, 0xFFFF);
    macWrite(b, 0xC142, 0xFFFF);
    const uint16_t VALUES[][3] = {
        {0xD3E2, 0x0FFF, 0x03A9}, {0xD3E4, 0x00FF, 0}, {0xE860, 0, 0x0080},
        {0xEB58, 0x0001, 0},                            // the old descriptor format
        {0xE614, 0x0700, static_cast<uint16_t>(first ? 0x0300 : 0x0200)}, {0xE63E, 0x0C30, static_cast<uint16_t>(first ? 0x0020 : 0)},
        {0xC0B4, 0, 0x000C}, {0xEB6A, 0x00FF, 0x0033}, {0xEB50, 0x03E0, 0x0040}, {0xE056, 0x00F0, 0x0030}, {0xE040, 0x1000, 0},
        {0xEA1C, 0x0003, 0x0001}, {0xEA1C, 0x0004, 0}, {0xE0C0, 0x4F0F, 0x4403}, {0xE052, 0x0080, 0x0068}, {0xD430, 0x0FFF, 0x047F},
        {0xEA1C, 0x0004, 0}, {0xEB54, 0, 0x0001}, {0xEB54, 0x0001, 0}};
    for (auto& v : VALUES) macChange(b, v[0], v[1], v[2]);
    w16(b, 0x1880, r16(b, 0x1880) & ~0x0030);
    macWrite(b, 0xE098, 0xC302);
    waitFor([&] { return !(macRead(b, 0xE00E) & 1u << 13); });
    w32(b, MISC, r32(b, MISC) & ~(1u << 19));

    w16(b, RX_MAX, 2048);
    w32(b, 0x24, 0); w32(b, 0x20, txRing);
    w32(b, 0xE8, 0); w32(b, 0xE4, rxRing);
    w8(b, LOCK, 0);
    w8(b, CHIP_CMD, 0x0C);
    w32(b, TX_CONFIG, 7u << 8 | 3u << 24);
    w32(b, 0x08, 0xFFFFFFFF); w32(b, 0x0C, 0xFFFFFFFF);         // every multicast group
    w32(b, RX_CONFIG, 8u << 27 | 7u << 8 | (first ? 0 : 1u << 11) | 0x0E); // broadcast, multicast, ours
    w32(b, INT_STATUS, 0xFFFFFFFF);

    // The PHY: wake it, offer everything up to 2.5 Gbit/s, negotiate.
    uint32_t mode = phyRead(b, 0xA400);
    if ((mode & 0x0800) || !(mode & 0x1000) || !(r8(b, PHY_STATUS) & 2)) {
        phyWrite(b, 0xA408, 0x0DE1);                            // 10 and 100, pause
        phyWrite(b, 0xA412, phyRead(b, 0xA412) | 0x0200);       // 1000 full duplex
        phyWrite(b, 0xA5D4, phyRead(b, 0xA5D4) | 0x0080);       // 2500
        phyWrite(b, 0xA400, 0x1200);
    }
    return true;
}

bool rtl8125Link(uintptr_t b, uint32_t* mbit) {
    uint16_t s = r16(b, PHY_STATUS);
    *mbit = s & 0x400 ? 2500 : s & 0x10 ? 1000 : s & 8 ? 100 : 10;
    return s & 2;
}
