#include <power.hpp>
#include <stick.hpp>
#include <acpi.hpp>
#include <aml.hpp>
#include <desktop.hpp>
#include <interrupts.hpp>
#include <io.hpp>
#include <keep.hpp>
#include <kernel.hpp>
#include <memory.hpp>
#include <pci.hpp>
#include <serial.hpp>
#include <shell.hpp>
#include <string.hpp>
#include <task.hpp>
#include <text.hpp>
#include <touch.hpp>

// References: ACPI Specification 6.5, chapters 4 (registers), 5.2.10 (lock), 9 (lid), 10
// (batteries), 12 (embedded controller), appendix B (brightness); Intel's Programmer's
// Reference Manuals for the brightness registers.
//
// Everything is asked for by turns, ten times a second, and no ACPI interrupt is used: a line
// that nobody serves would stop the computer. The lid is asked every half second.

PowerState g_power = {false, false, true, false, -1, -1, -1, false, false};
bool g_powerNever = false;
int g_lidDoes = DOES_SLEEP, g_buttonDoes = DOES_OFF;

static AcpiPorts g_ports;
static AmlName *g_batteries[4], *g_chargers[4], *g_lid, *g_screen_, *g_control; // g_control: the embedded controller
static int g_batteryCount = 0, g_chargerCount = 0;
static const char* g_state = "not looked at yet";
static char g_batteryName[48];
static uint32_t g_wear = 0;             // what the battery still holds of what it held when new, percent
static volatile bool g_resting = false, g_wantSleep = false, g_wake = false;
static volatile bool g_lidShut = false;  // it sleeps because the lid was closed: keys that are pressed by it do not count
static volatile bool g_askBattery = true, g_askLid = true, g_pressed = false;
static volatile int g_wantLight = -1;
static bool g_deep = false;             // the processor knows deeper sleep than HLT
static uint32_t g_hint = 0;

static void logLine(const char* text) { Serial::writeString("[power] "); Serial::writeString(text); Serial::writeString("\n"); }
static void micros(uint32_t us) { // exact and short; the task keeps the processor
    auto now = [] { uint32_t a, d; asm volatile("rdtsc" : "=a"(a), "=d"(d)); return static_cast<uint64_t>(d) << 32 | a; };
    const uint64_t until = static_cast<uint64_t>(taskCyclesPerMs() / 1000 + 1) * us + now();
    while (now() < until) asm volatile("pause");
}
static void rest(uint32_t ms) { for (uint32_t t = timerMillis(); timerMillis() - t < ms;) cpuRelax(); }

// ---------------------------------------------------------------------------
// The embedded controller: a small computer that looks after keys, lid and battery
// ---------------------------------------------------------------------------
static uint16_t g_ecData = 0x62, g_ecOrder = 0x66;
static int g_ecFails = 0;
static const uint8_t EC_FULL = 1, EC_BUSY = 2, EC_EVENT = 0x20;
static bool ecWait(uint8_t mask, uint8_t want) {
    if (g_ecFails > 8) return false;    // it is gone; do not hold up everything each time
    for (int i = 0; i < 40; i++) { if ((inb(g_ecOrder) & mask) == want) { g_ecFails = 0; return true; } micros(20); }
    for (uint32_t t = timerMillis(); timerMillis() - t < 250;) { if ((inb(g_ecOrder) & mask) == want) { g_ecFails = 0; return true; } cpuRelax(); }
    if (++g_ecFails == 9) logLine("the embedded controller does not answer any more");
    return false;
}
static bool ecPut(uint16_t port, uint8_t v) { if (!ecWait(EC_BUSY, 0)) return false; outb(port, v); return true; }
static bool ecGet(uint8_t* v) { if (!ecWait(EC_FULL, EC_FULL)) return false; *v = inb(g_ecData); return true; }
static bool ecByte(uint8_t at, uint8_t* v, bool write) {
    if (!ecPut(g_ecOrder, write ? 0x81 : 0x80) || !ecPut(g_ecData, at)) return false;
    return write ? ecPut(g_ecData, *v) && ecWait(EC_BUSY, 0) : ecGet(v);
}

// ---------------------------------------------------------------------------
// The door between the firmware's programs and the machine
// ---------------------------------------------------------------------------
static bool moveMemory(uint64_t at, int bits, uint64_t* v, bool write) {
    // Never into this system itself, whatever a table says.
    if (at < 0x1000 || (write && at + 8 > 0x100000 && at < 0x800000)) return false;
    const uintptr_t p = at + 8 <= 1ull << 32 ? static_cast<uintptr_t>(at) : mapDevice(at, 8);
    if (!p) return false;
    if (bits == 8) { auto* a = reinterpret_cast<volatile uint8_t*>(p); if (write) *a = static_cast<uint8_t>(*v); else *v = *a; }
    else if (bits == 16) { auto* a = reinterpret_cast<volatile uint16_t*>(p); if (write) *a = static_cast<uint16_t>(*v); else *v = *a; }
    else if (bits == 32) { auto* a = reinterpret_cast<volatile uint32_t*>(p); if (write) *a = static_cast<uint32_t>(*v); else *v = *a; }
    else { auto* a = reinterpret_cast<volatile uint64_t*>(p); if (write) *a = *v; else *v = *a; }
    return true;
}
static bool movePort(uint64_t at, int bits, uint64_t* v, bool write) {
    if (at > 0xFFFF) return false;
    const uint16_t p = static_cast<uint16_t>(at);
    if (bits == 64) { uint64_t lo = *v & 0xFFFFFFFF, hi = *v >> 32; if (!movePort(at, 32, &lo, write) || !movePort(at + 4, 32, &hi, write)) return false; if (!write) *v = hi << 32 | lo; return true; }
    if (bits == 8) { if (write) outb(p, static_cast<uint8_t>(*v)); else *v = inb(p); }
    else if (bits == 16) { if (write) outw(p, static_cast<uint16_t>(*v)); else *v = inw(p); }
    else { if (write) outl(p, static_cast<uint32_t>(*v)); else *v = inl(p); }
    return true;
}
static bool movePci(uint32_t where, uint64_t at, int bits, uint64_t* v, bool write) {
    const uint8_t bus = static_cast<uint8_t>(where >> 8), dev = where >> 3 & 31, fn = where & 7;
    if (at > 0xFF) {                    // the larger space, through memory
        if (!g_ports.pciSpace || at > 0xFFF) return false;
        return moveMemory(g_ports.pciSpace + (static_cast<uint64_t>(where) << 12) + at, bits, v, write);
    }
    const uint8_t a = static_cast<uint8_t>(at);
    if (bits == 64) { uint64_t lo = *v & 0xFFFFFFFF, hi = *v >> 32; if (!movePci(where, at, 32, &lo, write) || !movePci(where, at + 4, 32, &hi, write)) return false; if (!write) *v = hi << 32 | lo; return true; }
    if (!write) { *v = bits == 8 ? Pci::readConfig8(bus, dev, fn, a) : bits == 16 ? Pci::readConfig16(bus, dev, fn, a) : Pci::readConfig32(bus, dev, fn, a); return true; }
    if (bits == 32) Pci::writeConfig32(bus, dev, fn, a, static_cast<uint32_t>(*v));
    else if (bits == 16) Pci::writeConfig16(bus, dev, fn, a, static_cast<uint16_t>(*v));
    else {
        const int shift = static_cast<int>(a & 1) * 8;
        const uint16_t old = Pci::readConfig16(bus, dev, fn, a & 0xFE);
        Pci::writeConfig16(bus, dev, fn, a & 0xFE, static_cast<uint16_t>((old & ~(0xFF << shift)) | (*v & 0xFF) << shift));
    }
    return true;
}
static bool move(uint8_t space, uint64_t at, int bits, uint64_t* v, bool write, uint32_t pci) {
    if (space == 0) return moveMemory(at, bits, v, write);
    if (space == 1) return movePort(at, bits, v, write);
    if (space == 2) return movePci(pci, at, bits, v, write);
    if (space == 3) {
        for (int i = 0; i < bits / 8; i++) {
            uint8_t b = static_cast<uint8_t>(*v >> 8 * i);
            if (at + static_cast<uint64_t>(i) > 255 || !ecByte(static_cast<uint8_t>(at + static_cast<uint64_t>(i)), &b, write)) return false;
            if (!write) *v |= static_cast<uint64_t>(b) << 8 * i;
        }
        return true;
    }
    if (space == 5 && at < 128 && bits == 8) { // the memory of the clock
        outb(0x70, static_cast<uint8_t>(at));
        if (write) outb(0x71, static_cast<uint8_t>(*v)); else *v = inb(0x71);
        return true;
    }
    return false;
}
static void notify(AmlName* who, uint32_t what) {
    if (who == g_lid) g_askLid = true;
    else if (what == 0x86 || what == 0x87 || what == 0x85) { // keys for the brightness
        if (g_power.light < 0) return;
        const int now = g_wantLight >= 0 ? g_wantLight : g_power.light;
        powerLight(what == 0x86 ? now + 10 : what == 0x87 ? now - 10 : now >= 100 ? 0 : now + 10);
    } else if (what == 0x80 && amlHasId(who, "PNP0C0C")) g_pressed = true;
    else g_askBattery = true;
}
static bool firmwareLock(bool take) {
    if (!g_ports.lock) return true;
    volatile uint32_t* l = reinterpret_cast<volatile uint32_t*>(g_ports.lock);
    if (!take) {
        const uint32_t old = __atomic_fetch_and(l, ~3u, __ATOMIC_SEQ_CST);
        if (old & 1 && g_ports.controlA) outw(g_ports.controlA, static_cast<uint16_t>(inw(g_ports.controlA) | 4)); // the firmware waits for it
        return true;
    }
    for (uint32_t t = timerMillis(); timerMillis() - t < 500; cpuRelax()) {
        uint32_t old = *l;
        const uint32_t now = (old & ~3u) | 2 | (old >> 1 & 1);
        if (__atomic_compare_exchange_n(l, &old, now, false, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST) && !(old & 2)) return true;
    }
    return false;
}
static uint32_t clockAndTurn() { taskSlice(); return timerMillis(); } // long programs let the others work, too
static void waitFor(uint32_t us) { if (us < 1000) micros(us); else rest(us / 1000 + 1); }

// ---------------------------------------------------------------------------
// Brightness
// ---------------------------------------------------------------------------
static struct { uintptr_t at; bool split; } g_intel; // registers of the graphics in the processor; split: frequency and duty in one register
static uint32_t gpuRead(uint32_t r) { return *reinterpret_cast<volatile uint32_t*>(g_intel.at + r); }
static void gpuWrite(uint32_t r, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(g_intel.at + r) = v; }
static const uint32_t PWM = 0xC8250, PWM_RATE = 0xC8254, PWM_DUTY = 0xC8258;
static uint32_t rate() { return g_intel.split ? gpuRead(PWM_RATE) >> 16 : gpuRead(PWM_RATE); }
static uint32_t duty() { return g_intel.split ? gpuRead(PWM_RATE) & 0xFFFF : gpuRead(PWM_DUTY); }
static void setDuty(uint32_t v) { if (g_intel.split) gpuWrite(PWM_RATE, rate() << 16 | v); else gpuWrite(PWM_DUTY, v); }
static uint32_t partOf(int percent) { return 20 + 98 * static_cast<uint32_t>(percent * percent) / 1000; } // of a thousand: even steps for the eye, never dark
static bool intelLight() {
    if (Pci::readConfig16(0, 2, 0, 0) != 0x8086 || Pci::readConfig8(0, 2, 0, 11) != 3 || !(Pci::readConfig16(0, 2, 0, 4) & 2)) return false;
    // Which chipset: the older ones keep both numbers in one register.
    const uint16_t bridge = Pci::readConfig16(0, 31, 0, 2);
    const uint8_t family = static_cast<uint8_t>(bridge >> 8);
    if (Pci::readConfig16(0, 31, 0, 0) != 0x8086 || family < 0x31 || family == 0x3B || family == 0x8C || family == 0x9C) { if (family != 0x02 && family != 0x06) return false; }
    g_intel.split = family == 0xA1 || family == 0xA2 || (family == 0x9D && (bridge & 0xFF) < 0x80);
    const uint32_t low = Pci::readConfig32(0, 2, 0, 0x10);
    const uint64_t at = (low & ~15u) | ((low & 6) == 4 ? static_cast<uint64_t>(Pci::readConfig32(0, 2, 0, 0x14)) << 32 : 0);
    g_intel.at = at && !(low & 1) ? mapDevice(at, 0x100000) : 0;
    // Only if the firmware uses it: switched on, and with numbers that make sense.
    if (g_intel.at && gpuRead(PWM) != 0xFFFFFFFF && gpuRead(PWM) >> 31 && rate() >= 100 && rate() < 10000000 && duty() <= rate() && duty()) return true;
    g_intel.at = 0;
    return false;
}
static int g_levels[128], g_levelCount = 0; // what the firmware offers
static void firmwareLight(AmlName* n, void*) {
    AmlObj* o = amlHeld(n);
    if (g_screen_ || !o || o->type != A_DEVICE || !amlFind(n, "_BCL") || !amlFind(n, "_BCM")) return;
    if (n->up && amlFind(n->up, "_ADR") && (Pci::readConfig16(static_cast<uint8_t>(amlPci(n->up) >> 8), amlPci(n->up) >> 3 & 31, amlPci(n->up) & 7, 0) == 0xFFFF)) return; // tables describe cards that are not there
    AmlRef list = amlAsk(n, "_BCL");
    if (!list || list->type != A_PKG || list->len < 4) return;
    g_levelCount = 0;
    for (uint32_t i = 2; i < list->len && g_levelCount < 128; i++) { const uint64_t v = amlNumber(list->item[i], 999); if (v <= 100 && (!g_levelCount || static_cast<int>(v) > g_levels[g_levelCount - 1])) g_levels[g_levelCount++] = static_cast<int>(v); }
    if (g_levelCount < 2) return;
    g_screen_ = n;
    g_power.light = static_cast<int>(amlNumber(amlAsk(n, "_BQC"), 100));
    if (g_power.light > 100) g_power.light = 100;
}
static void lightNow(int percent) {
    if (g_intel.at) setDuty(static_cast<uint32_t>(static_cast<uint64_t>(rate()) * partOf(percent) / 1000));
    else if (g_screen_) {
        int best = g_levels[0];
        for (int i = 0; i < g_levelCount; i++) if (g_levels[i] <= percent || i == 0) best = g_levels[i];
        AmlRef a = amlInt(static_cast<uint64_t>(best));
        amlAsk(g_screen_, "_BCM", &a, 1);
    }
}
void powerLight(int percent) {
    if (g_power.light < 0) return;
    g_power.light = percent < 0 ? 0 : percent > 100 ? 100 : percent;
    g_wantLight = g_power.light;        // the task does it: the firmware's programs run only there
}

// ---------------------------------------------------------------------------
// Battery, charger, lid
// ---------------------------------------------------------------------------
static bool known(uint64_t v) { return v != 0xFFFFFFFF && v < 0x7FFFFFFF; }
static uint64_t part(const AmlRef& p, uint32_t i) { return p && p->type == A_PKG && i < p->len ? amlNumber(p->item[i], 0xFFFFFFFF) : 0xFFFFFFFF; }
static void askBatteries() {
    uint64_t left = 0, full = 0, flow = 0, isNew = 0, wasNew = 0;
    bool any = false, charging = false, draining = false, sure = true;
    for (int i = 0; i < g_batteryCount; i++) {
        AmlName* b = g_batteries[i];
        if (!(amlStatus(b) & 16)) continue; // the bay is empty
        AmlRef now = amlAsk(b, "_BST");
        if (!now || now->type != A_PKG) continue;
        AmlRef about = amlAsk(b, "_BIX");
        uint32_t skip = 1;              // the newer list has its version in front
        if (!about || about->type != A_PKG || about->len < 16) { about = amlAsk(b, "_BIF"); skip = 0; }
        any = true;
        const uint64_t state = part(now, 0), r = part(now, 1), l = part(now, 2), design = part(about, 1 + skip), last = part(about, 2 + skip);
        const uint64_t f = known(last) && last ? last : known(design) ? design : 0;
        if (state & 2) charging = true;
        if (state & 1) draining = true;
        if (known(r)) flow += r;
        if (known(l) && f) { left += l < f ? l : f; full += f; } else sure = false;
        if (known(design) && design && known(last)) { isNew += last; wasNew += design; }
        const uint32_t maker = skip ? 19 : 12, model = skip ? 16 : 9;
        auto text = [&](uint32_t k) { return about && about->type == A_PKG && k < about->len && about->item[k] && (about->item[k]->type == A_STR || about->item[k]->type == A_BUF) ? reinterpret_cast<const char*>(about->item[k]->data) : ""; };
        if (!g_batteryName[0]) { formatText(g_batteryName, sizeof(g_batteryName), "%.20s %.20s", text(maker), text(model)); for (char* c = g_batteryName; *c; c++) if (*c < ' ' || *c > '~') *c = ' '; }
    }
    bool plugged = !draining;
    if (g_chargerCount) { plugged = false; for (int i = 0; i < g_chargerCount; i++) if (amlNumber(amlAsk(g_chargers[i], "_PSR"), 0) == 1) plugged = true; }
    const int percent = any && full && (sure || left) ? static_cast<int>((left * 100 + full / 2) / full) : -1;
    int minutes = -1;
    if (flow && full && (charging || draining)) { const uint64_t m = charging && left >= full ? 6000 : (charging ? full - left : left) * 60 / flow; if (m < 6000) minutes = static_cast<int>(m); }
    if (wasNew) g_wear = static_cast<uint32_t>(isNew * 100 / wasNew);
    g_power.battery = any; g_power.plugged = plugged; g_power.charging = charging; g_power.percent = percent; g_power.minutes = minutes;
}
static void warn() { // once for each step down
    static int told = 100;
    const PowerState& p = g_power;
    if (!p.battery || p.plugged || p.percent < 0) { told = 100; return; }
    const int step = p.percent <= 3 ? 3 : p.percent <= 7 ? 7 : p.percent <= 15 ? 15 : 100;
    if (step >= told) return;
    told = step;
    char t[96];
    formatText(t, sizeof(t), step == 3 ? "The battery is empty: %d%%. The computer goes off any moment" : step == 7 ? "The battery is almost empty: %d%%. Plug in the charger" : "The battery is low: %d%%", p.percent);
    logLine(t);
    deskSay(t);
    if (step <= 7 && g_keep == KEEP_OPEN) keepSave();
}
static bool closedNow() { return g_lid && amlNumber(amlAsk(g_lid, "_LID"), 1) == 0; }

// ---------------------------------------------------------------------------
// Sleeping: the screen dark, the clock slow, the processor in its deepest rest. Memory, the
// devices and the network stay as they are, because nothing here could start the screen anew
// after the deeper sleep the firmware offers.
// ---------------------------------------------------------------------------
bool powerResting() { return g_resting; }
void powerSleep() { g_wantSleep = true; }
void powerWake() { if (!g_lidShut) g_wake = true; }
bool powerDeep(uint32_t* hint) { *hint = g_hint; return g_deep; }
bool powerNap() {
    if (!g_resting || !g_deep) return false;
    static uint32_t line[16] __attribute__((aligned(64)));
    asm volatile("monitor" :: "a"(line), "c"(0), "d"(0));
    asm volatile("sti\n mwait" :: "a"(g_hint), "c"(0)); // an interrupt can only come once it sleeps
    return true;
}
static void deepRest() { // what the processor offers
    uint32_t a = 1, b, c, d;
    asm volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
    if (!(c & 1u << 3)) return;
    a = 0; asm volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
    const uint32_t most = a;
    a = 0x80000000; asm volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
    if (most < 6 || a < 0x80000007) return;
    a = 0x80000007; asm volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
    if (!(d & 1u << 8)) return;         // its cycle counter would stop
    a = 6; c = 0; asm volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    if (!(a & 1u << 2)) return;         // its timer would stop
    a = 5; c = 0; asm volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    if (!(c & 1)) return;
    for (uint32_t k = 1; k < 8; k++) if (const uint32_t n = d >> 4 * k & 15) { g_hint = (k - 1) << 4 | (n - 1); g_deep = true; }
}
static uint16_t takeButton() { // the power and the sleep button, as the chipset reports them
    uint16_t got = 0;
    const uint16_t ports[] = {g_ports.eventA, g_ports.eventB};
    for (uint16_t p : ports) if (p) if (const uint16_t s = inw(p) & 0x300; s && inw(p) != 0xFFFF) { outw(p, s); got |= s; }
    return got;
}
static void events() {
    if (!g_control) return;
    for (int i = 0; i < 16 && (inb(g_ecOrder) & EC_EVENT) && g_ecFails < 9; i++) {
        uint8_t n = 0;
        if (!ecPut(g_ecOrder, 0x84) || !ecGet(&n) || !n) return;
        const char name[5] = {'_', 'Q', "0123456789ABCDEF"[n >> 4], "0123456789ABCDEF"[n & 15], '\0'};
        amlAsk(g_control, name);
    }
}
static void buttonPressed() {
    if (g_buttonDoes == DOES_SLEEP) { g_wantSleep = true; return; }
    if (g_buttonDoes != DOES_OFF) return;
    if (deskActive()) { deskOff(); return; } // saves first, and asks if that does not work
    if (g_keep == KEEP_OPEN && keepSave()) return;
    systemOff();
}
static void sleepNow() {
    logLine("sleeping");
    stickSaveAll();                     // somebody may pull one out meanwhile
    if (g_keep == KEEP_OPEN) keepSave();
    g_wake = false;
    g_resting = true;                   // the desktop locks itself and goes black
    rest(400);
    uint32_t before = 0;
    if (g_intel.at) { before = gpuRead(PWM); setDuty(0); gpuWrite(PWM, before & ~(1u << 31)); }
    else if (g_screen_) lightNow(0);
    timerSlow(true);
    const uint32_t start = timerMillis();
    uint32_t askedLid = start, askedBattery = start;
    bool wasClosed = g_power.closed;
    while (!g_wake) {
        cpuRelax();
        events();
        if (takeButton() || g_pressed) { g_pressed = false; break; }
        if (g_lid && timerMillis() - askedLid >= 500) {
            askedLid = timerMillis();
            g_power.closed = closedNow();
            if (wasClosed && !g_power.closed) break;
            if (!wasClosed && g_power.closed) { g_lidShut = true; g_wake = false; }
            wasClosed = g_power.closed;
        }
        if (timerMillis() - askedBattery > 60000) {
            askedBattery = timerMillis();
            askBatteries();
            if (g_power.battery && !g_power.plugged && g_power.percent >= 0 && g_power.percent <= 4 && (g_keep != KEEP_OPEN || !keepSave())) systemOff(); // before it goes off by itself, with everything still in memory
        }
    }
    timerSlow(false);
    if (g_intel.at) gpuWrite(PWM, before);
    lightNow(g_power.light < 0 ? 100 : g_power.light);
    g_resting = g_wantSleep = g_lidShut = false;
    g_askBattery = true;
    char t[48];
    formatText(t, sizeof(t), "awake after %u s", (timerMillis() - start) / 1000);
    logLine(t);
}

// ---------------------------------------------------------------------------
// The task
// ---------------------------------------------------------------------------
static void readEcPorts() { // the first two ports in its list of resources
    AmlRef r = amlAsk(g_control, "_CRS");
    if (!r || r->type != A_BUF) return;
    uint16_t found[2];
    int n = 0;
    for (uint32_t i = 0; i < r->len && n < 2;) {
        const uint8_t t = r->data[i];
        const uint32_t len = t & 0x80 ? (i + 2 < r->len ? 3u + r->data[i + 1] + r->data[i + 2] * 256u : r->len) : 1u + (t & 7);
        if (i + len > r->len || t == 0x79) break;
        if (t == 0x47 || t == 0x4B) found[n++] = static_cast<uint16_t>(r->data[i + (t == 0x47 ? 2 : 1)] | r->data[i + (t == 0x47 ? 3 : 2)] << 8);
        i += len;
    }
    if (n == 2 && found[0] && found[1]) { g_ecData = found[0]; g_ecOrder = found[1]; }
}
static void findControl(AmlName* n, void*) { AmlObj* o = amlHeld(n); if (!g_control && o && o->type == A_DEVICE && amlHasId(n, "PNP0C09")) g_control = n; }
static void findDevice(AmlName* n, void*) {
    AmlObj* o = amlHeld(n);
    if (!o || o->type != A_DEVICE || n->same) return;
    if (g_batteryCount < 4 && amlHasId(n, "PNP0C0A")) g_batteries[g_batteryCount++] = n;
    else if (g_chargerCount < 4 && amlHasId(n, "ACPI0003") && amlStatus(n) & 1) g_chargers[g_chargerCount++] = n;
    else if (!g_lid && amlHasId(n, "PNP0C0D") && amlFind(n, "_LID")) g_lid = n;
}
static int g_tables = 0, g_broken = 0;
static bool wake() {
    if (!acpiPorts(g_ports)) { g_state = "the firmware has no ACPI tables"; return false; }
    AmlDoor door = {};
    door.move = move; door.notify = notify; door.wait = waitFor; door.clock = clockAndTurn; door.lock = firmwareLock; door.stackLeft = taskStackLeft;
    amlOpen(door, g_ports.wide);
    acpiTables([](const uint8_t* t, uint32_t size) { g_tables++; if (!amlLoad(t, size)) g_broken++; });
    if (!g_tables) { g_state = "the firmware has no programs"; return false; }
    amlEach(amlRoot(), findControl, nullptr);
    if (g_control) readEcPorts();
    if (g_control && inb(g_ecOrder) == 0xFF) g_control = nullptr; // nobody at these ports
    if (!acpiTakeOver()) { g_state = "the firmware does not hand over"; return false; }
    amlInit();
    amlEach(amlRoot(), findDevice, nullptr);
    if (intelLight()) { g_power.light = 100; for (int p = 0; p < 100; p++) if (static_cast<uint64_t>(rate()) * partOf(p) / 1000 >= duty()) { g_power.light = p; break; } }
    else amlEach(amlRoot(), firmwareLight, nullptr);
    g_power.lid = g_lid != nullptr;
    g_state = "works";
    char t[128];
    formatText(t, sizeof(t), "%d tables, %d broken; embedded controller %s, batteries %d, chargers %d, lid %s, brightness %s", g_tables, g_broken, g_control ? "yes" : "no", g_batteryCount, g_chargerCount, g_lid ? "yes" : "no", g_intel.at ? "by the graphics" : g_screen_ ? "by the firmware" : "no");
    logLine(t);
    return true;
}
static void powerTask(void*) {
    rest(1500);                         // the desktop first
    const bool works = wake();
    if (!works) logLine(g_state);
    touchAskFirmware(works && !g_touchOff);
    deepRest();
    takeButton();                       // old presses do not count
    // Some chipsets report the button only when asked to. That also raises the interrupt of ACPI, so only if nobody listens to it.
    const uint8_t line = g_ports.line;
    if (works && g_ports.eventA && line && line < 16 && (inb(line < 8 ? 0x21 : 0xA1) >> (line & 7) & 1)) {
        const uint16_t enable = static_cast<uint16_t>(g_ports.eventA + g_ports.eventSize / 2);
        outw(enable, static_cast<uint16_t>(inw(enable) | 0x100));
    }
    g_pressed = false;
    uint32_t askedBattery = 0, askedLid = 0;
    bool first = true;
    for (;; rest(100)) {
        if (works) {
            events();
            if (takeButton() || g_pressed) { g_pressed = false; buttonPressed(); }
            if (g_batteryCount && (g_askBattery || first || timerMillis() - askedBattery > 20000)) { g_askBattery = false; askedBattery = timerMillis(); askBatteries(); warn(); }
            if (g_lid && (g_askLid || first || timerMillis() - askedLid > 500)) {
                g_askLid = false; askedLid = timerMillis();
                const bool now = closedNow();
                if (now && !g_power.closed && !first) { if (g_lidDoes == DOES_SLEEP) g_wantSleep = g_lidShut = true; else if (g_lidDoes == DOES_OFF) { g_power.closed = now; if (deskActive()) deskOff(); else if (g_keep != KEEP_OPEN || !keepSave()) systemOff(); } }
                g_power.closed = now;
            }
        }
        if (g_wantLight >= 0) { const int l = g_wantLight; g_wantLight = -1; lightNow(l); }
        g_power.ready = true;
        first = false;
        if (g_wantSleep) sleepNow();
    }
}
void powerStart() {
    if (g_powerNever || !timerInterruptsLive()) { g_state = g_powerNever ? "switched off with mrhakos.noacpi" : "the clock does not work"; g_power.ready = true; return; }
    taskStart(powerTask, nullptr, "power", 512u << 10);
}

int cmdPower(int argc, char** argv) {
    const PowerState& p = g_power;
    uint32_t v;
    if (argc == 2 && !strcmp(argv[1], "sleep")) { if (g_powerNever || !p.ready) { err("power: %s\n", g_state); return 1; } powerSleep(); return 0; }
    if (argc == 3 && !strcmp(argv[1], "light")) {
        if (p.light < 0) { err("power: the brightness of this screen cannot be changed\n"); return 1; }
        if (!parseNumber(argv[2], &v, 100)) { err("power: the brightness is a number from 0 to 100\n"); return 2; }
        powerLight(static_cast<int>(v));
        return 0;
    }
    if (argc > 1) return usageError("power");
    if (!p.ready) { out("  Still looking...\n"); return 0; }
    if (p.battery) {
        outLabel("Battery"); if (p.percent >= 0) out("%d%%", p.percent); else out("unknown");
        out(p.charging ? ", charging" : p.plugged ? ", plugged in" : ", in use");
        if (p.minutes >= 0) out(", %d:%02d h until %s", p.minutes / 60, p.minutes % 60, p.charging ? "full" : "empty");
        out("\n");
        if (g_wear) { outLabel("Its health"); out("holds %u%% of what it held when new\n", g_wear); }
        outLabel("Its name"); out("%s\n", g_batteryName);
    } else { outLabel("Battery"); out("none\n"); }
    outLabel("Lid"); out("%s\n", !p.lid ? "none" : p.closed ? "closed" : "open");
    outLabel("Brightness"); if (p.light >= 0) out("%d%%, set by the %s\n", p.light, g_intel.at ? "graphics" : "firmware"); else out("cannot be changed\n");
    outLabel("Firmware"); out("%s; %d tables, %d broken, %d objects\n", g_state, g_tables, g_broken, amlLive());
    outLabel("Deep sleep"); if (g_deep) out("processor state %02x\n", g_hint); else out("the processor only halts\n");
    return 0;
}
