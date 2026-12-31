#include <acpi.hpp>
#include <io.hpp>
#include <interrupts.hpp>
#include <serial.hpp>
#include <string.hpp>

// References: ACPI 6.5 chapters 4, 5 and 16; Intel SDM volume 3 chapter 11.

static const uint8_t* g_fadt = nullptr;
static const uint8_t* g_list = nullptr; // of all tables
static bool g_listWide = false;

static uint32_t get32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t get64(const uint8_t* p) { uint64_t v; memcpy(&v, p, 8); return v; }
// Tables lie below 4 GiB in practice, which every boot path maps.
static const uint8_t* at(uint64_t address) { return address && address < 0xFFFFF000u ? reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(address)) : nullptr; }

static const uint8_t* findRoot(uintptr_t mbi) {
    if (mbi) { // GRUB and the UEFI loader hand over a copy
        const uint8_t* best = nullptr;
        const uint8_t* p = reinterpret_cast<const uint8_t*>(mbi);
        const uint8_t* end = p + get32(p);
        for (p += 8; p + 8 <= end && get32(p) && get32(p + 4) >= 8; p += (get32(p + 4) + 7) & ~7u)
            if (get32(p) == 15 || (get32(p) == 14 && !best)) best = p + 8;
        if (best) return best;
    }
    for (uintptr_t a = 0xE0000; a < 0x100000; a += 16) {
        const uint8_t* p = reinterpret_cast<const uint8_t*>(a);
        uint8_t sum = 0;
        if (memcmp(p, "RSD PTR ", 8)) continue;
        for (int i = 0; i < 20; i++) sum = static_cast<uint8_t>(sum + p[i]);
        if (!sum) return p;
    }
    return nullptr;
}
void acpiInit(uintptr_t mbi) {
    const uint8_t* root = findRoot(mbi);
    if (!root || memcmp(root, "RSD PTR ", 8)) { Serial::writeString("[acpi] no tables\n"); return; }
    bool wide = root[15] >= 2 && get64(root + 24);
    const uint8_t* list = at(wide ? get64(root + 24) : get32(root + 16));
    if (!list || get32(list + 4) > 4096) return;
    g_list = list;
    g_listWide = wide;
    for (uint32_t i = 36, step = wide ? 8 : 4; i + step <= get32(list + 4); i += step) {
        const uint8_t* t = at(wide ? get64(list + i) : get32(list + i));
        if (t && !memcmp(t, "FACP", 4)) g_fadt = t;
    }
    Serial::writeString(g_fadt ? "[acpi] tables found\n" : "[acpi] no fixed table\n");
}

static const uint8_t* programs();
bool acpiPorts(AcpiPorts& p) {
    p = {};
    const uint8_t* dsdt = programs();
    if (!g_fadt || !dsdt) return false;
    const uint32_t len = get32(g_fadt + 4);
    p.wide = dsdt[8] >= 2;
    if (!(len >= 116 && get32(g_fadt + 112) & 1u << 20)) { // not the kind without these registers
        p.eventA = static_cast<uint16_t>(get32(g_fadt + 56));
        p.eventB = static_cast<uint16_t>(get32(g_fadt + 60));
        p.eventSize = g_fadt[88];
        p.line = g_fadt[46];
        p.controlA = static_cast<uint16_t>(get32(g_fadt + 64));
    }
    const uint8_t* facs = at(get32(g_fadt + 36));
    if (!facs && len >= 140) facs = at(get64(g_fadt + 132));
    if (facs && !memcmp(facs, "FACS", 4)) p.lock = reinterpret_cast<uintptr_t>(facs + 16);
    if (g_list) for (uint32_t i = 36, step = g_listWide ? 8 : 4; i + step <= get32(g_list + 4); i += step) {
        const uint8_t* t = at(g_listWide ? get64(g_list + i) : get32(g_list + i));
        if (t && !memcmp(t, "MCFG", 4) && get32(t + 4) >= 60 && !t[52] && !t[53] && !t[54]) p.pciSpace = get64(t + 44); // segment 0, from bus 0
    }
    return true;
}
bool acpiTakeOver() {
    AcpiPorts p;
    if (!acpiPorts(p) || !p.controlA || inw(p.controlA) & 1) return true; // nothing to take, or done already
    const uint16_t smi = static_cast<uint16_t>(get32(g_fadt + 48));
    if (!smi || !g_fadt[52]) return true;
    outb(smi, g_fadt[52]);
    for (uint32_t t = timerMillis(); !(inw(p.controlA) & 1);) { if (timerMillis() - t > 3000) return false; cpuRelax(); }
    Serial::writeString("[acpi] taken over from the firmware\n");
    return true;
}

static const uint8_t* programs() { // the DSDT
    if (!g_fadt) return nullptr;
    return get32(g_fadt + 4) >= 148 && get64(g_fadt + 140) ? at(get64(g_fadt + 140)) : at(get32(g_fadt + 40));
}
void acpiTables(void (*look)(const uint8_t* table, uint32_t size)) {
    auto show = [&](const uint8_t* t) { if (t && get32(t + 4) > 36 && get32(t + 4) < 4u << 20) look(t, get32(t + 4)); };
    show(programs());
    if (g_list) for (uint32_t i = 36, step = g_listWide ? 8 : 4; i + step <= get32(g_list + 4); i += step) {
        const uint8_t* t = at(g_listWide ? get64(g_list + i) : get32(g_list + i));
        if (t && !memcmp(t, "SSDT", 4)) show(t);
    }
}

// A register described by a "generic address": in I/O space or in memory.
static bool writeRegister(const uint8_t* gas, uint8_t value) {
    uint64_t address = get64(gas + 4);
    if (!address) return false;
    if (gas[0] == 1) outb(static_cast<uint16_t>(address), value);
    else if (gas[0] == 0 && address < 0xFFFFFFFFu) *reinterpret_cast<volatile uint8_t*>(static_cast<uintptr_t>(address)) = value;
    else return false;
    return true;
}
static void settle() { for (volatile int i = 0; i < 30000000; i = i + 1) {} }

void acpiPlan(AcpiPlan& plan) {
    memset(&plan, 0, sizeof(plan));
    if (!g_fadt) return;
    uint32_t len = get32(g_fadt + 4), flags = len >= 116 ? get32(g_fadt + 112) : 0;
    if (len >= 129 && flags & 1u << 10) {
        memcpy(plan.reset, g_fadt + 116, 12);
        plan.resetValue = g_fadt[128];
        plan.canReset = true;
    }
    const uint8_t* dsdt = programs();
    if (!dsdt) return;
    // Name(_S5_, Package { typeA, typeB, ... }) says what to write.
    uint32_t size = get32(dsdt + 4);
    for (uint32_t i = 36; i + 16 < size && !plan.canOff; i++) {
        if (memcmp(dsdt + i, "_S5_\x12", 5)) continue;
        const uint8_t* p = dsdt + i + 5;
        p += (*p >> 6) + 2;         // length, number of elements
        for (uint8_t& v : plan.value) {
            if (*p == 0x0A) { v = p[1]; p += 2; }
            else v = *p++ & 1;      // the constants 0 and 1
        }
        plan.canOff = true;
    }
    if (len >= 256 && flags & 1u << 20) { // "hardware-reduced": one sleep register
        memcpy(plan.sleep, g_fadt + 244, 12);
        plan.sleepRegister = true;
    }
    plan.portA = static_cast<uint16_t>(get32(g_fadt + 64));
    plan.portB = static_cast<uint16_t>(get32(g_fadt + 68));
    plan.smi = static_cast<uint16_t>(get32(g_fadt + 48));
    plan.enable = g_fadt[52];
}
void acpiPowerOff(const AcpiPlan& plan) {
    if (!plan.canOff) return;
    if (plan.sleepRegister) {
        writeRegister(plan.sleep, static_cast<uint8_t>(plan.value[0] << 2 | 0x20));
        settle();
        return;
    }
    uint16_t a = plan.portA, b = plan.portB;
    if (!a) return;
    asm volatile("cli"); // from here on ACPI events could interrupt without end
    if (!(inw(a) & 1) && plan.smi && plan.enable) { // still in the firmware's own mode
        outb(plan.smi, plan.enable);
        for (int i = 0; i < 1000000 && !(inw(a) & 1); i++) io_wait(); // about a second
    }
    outw(a, static_cast<uint16_t>((inw(a) & 0xC3FF) | plan.value[0] << 10 | 1u << 13));
    if (b) outw(b, static_cast<uint16_t>((inw(b) & 0xC3FF) | plan.value[1] << 10 | 1u << 13));
    settle();
}
void acpiReset(const AcpiPlan& plan) {
    if (plan.canReset && writeRegister(plan.reset, plan.resetValue)) settle();
}

// ---------------------------------------------------------------------------
// The timer in the CPU (local APIC)
// ---------------------------------------------------------------------------
static bool g_apic = false, g_x2 = false;
static uint32_t g_perMs = 0;
static uintptr_t g_apicBase = 0;
static uint32_t readApic(uint32_t reg) {
    if (!g_x2) return *reinterpret_cast<volatile uint32_t*>(g_apicBase + reg);
    uint32_t lo, hi;
    asm volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0x800 + reg / 16));
    return lo;
}
static void writeApic(uint32_t reg, uint32_t v) {
    if (g_x2) asm volatile("wrmsr" :: "c"(0x800 + reg / 16), "a"(v), "d"(0));
    else *reinterpret_cast<volatile uint32_t*>(g_apicBase + reg) = v;
}
bool cpuTimerSlow(uint32_t ms) { if (g_apic) writeApic(0x380, g_perMs * ms); return g_apic; }
void cpuTimerDone() { if (g_apic) writeApic(0xB0, 0); }

static uint32_t g_first = 0;
static bool apicOn() {
    uint32_t a = 1, b, c, d, lo, hi;
    asm volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
    if (!(d & 1u << 9)) return false;
    asm volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0x1B));
    if (hi || !(lo & 1u << 11)) return false;
    g_x2 = lo & 1u << 10;
    g_apicBase = lo & 0xFFFFF000u;
    return true;
}
bool apicReady() {
    if (!g_apic) {
        if (!apicOn()) return false;
        if (!(readApic(0xF0) & 1u << 8)) {      // off: the old interrupt controller passes through it from now on
            writeApic(0xF0, 0x1FF);
            writeApic(0x350, 0x700);
            writeApic(0x360, 0x400);
        }
    }
    g_first = g_x2 ? readApic(0x20) : readApic(0x20) >> 24;
    return true;
}
void apicForCore() {
    uint32_t lo, hi;
    asm volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0x1B));
    if (g_x2 && !(lo & 1u << 10)) asm volatile("wrmsr" : : "c"(0x1B), "a"(lo | 3u << 10), "d"(hi));
    writeApic(0x80, 0);
    writeApic(0x350, 1u << 16);                 // the old controller belongs to the first core
    writeApic(0x360, 1u << 16);
    writeApic(0xF0, 0x1FF);
}
uint32_t apicFirst() { return g_first; }
void apicServed() { writeApic(0xB0, 0); }
void apicSend(uint32_t id, uint32_t command) {
    uintptr_t flags;
    asm volatile("pushf\n pop %0\n cli" : "=r"(flags) : : "memory");
    if (g_x2) asm volatile("mfence\n wrmsr" : : "c"(0x830), "a"(command | 0x4000), "d"(id) : "memory");
    else {
        for (int i = 0; i < 1000000 && readApic(0x300) & 1u << 12; i++) asm volatile("pause"); // the one before is still on its way
        writeApic(0x310, id << 24);
        writeApic(0x300, command | 0x4000);
    }
    if (flags & 0x200) asm volatile("sti");
}
int acpiCores(uint32_t* ids, int most) {
    int n = 0;
    if (g_list) for (uint32_t i = 36, step = g_listWide ? 8 : 4; i + step <= get32(g_list + 4); i += step) {
        const uint8_t* t = at(g_listWide ? get64(g_list + i) : get32(g_list + i));
        if (!t || memcmp(t, "APIC", 4)) continue;
        const uint32_t size = get32(t + 4);
        for (uint32_t k = 44; k + 2 <= size && t[k + 1] >= 2 && k + t[k + 1] <= size && n < most; k += t[k + 1]) {
            uint32_t id;
            if (t[k] == 0 && t[k + 1] >= 8 && t[k + 4] & 1) id = t[k + 3];
            else if (t[k] == 9 && t[k + 1] >= 16 && t[k + 8] & 1) id = get32(t + k + 4);
            else continue;
            if (id >= 255 && !g_x2) continue;
            bool known = false;
            for (int j = 0; j < n; j++) known = known || ids[j] == id;
            if (!known) ids[n++] = id;
        }
        break;
    }
    return n;
}

// Wait about 20 ms by a clock that needs no interrupts.
static bool wait20ms() {
    uint16_t port = g_fadt ? static_cast<uint16_t>(get32(g_fadt + 76)) : 0;
    if (port) { // the ACPI timer: 3.579545 MHz, at least 24 bits
        uint32_t start = inl(port), spins = 0;
        while (((inl(port) - start) & 0xFFFFFF) < 71591) if (++spins > 50000000) return false;
        return spins > 10;
    }
    // Else the CPU must know its own speed.
    uint32_t a = 0, b, c, d, lo, hi;
    asm volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
    if (a < 0x16) return false;
    a = 0x16; c = 0;
    asm volatile("cpuid" : "+a"(a), "=b"(b), "+c"(c), "=d"(d));
    uint32_t cycles = (a & 0xFFFF) * 20000u;
    if (!cycles) return false;
    asm volatile("rdtsc" : "=a"(lo), "=d"(hi));
    for (uint32_t start = lo; lo - start < cycles;) asm volatile("rdtsc" : "=a"(lo), "=d"(hi));
    return true;
}
bool cpuTimerStart() {
    uint32_t a = 1, b, c, d, lo, hi;
    asm volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
    if (!(d & 1u << 9)) return false;
    asm volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(0x1B));
    if (hi || !(lo & 1u << 11)) return false; // moved out of reach, or off
    g_x2 = lo & 1u << 10;
    g_apicBase = lo & 0xFFFFF000u;
    writeApic(0xF0, 0x1FF);         // on; stray interrupts go to 0xFF
    writeApic(0x3E0, 3);            // count at 1/16 of the bus speed
    writeApic(0x320, 1u << 16 | 0x20);
    writeApic(0x380, 0xFFFFFFFF);
    if (!wait20ms()) return false;
    uint32_t perMs = (0xFFFFFFFF - readApic(0x390)) / 20;
    if (perMs < 10) return false;
    g_perMs = perMs;
    g_apic = true;
    writeApic(0x320, 1u << 17 | 0x20); // periodic, the PIT's interrupt number
    writeApic(0x380, perMs);
    uint32_t before = timerTicks();
    wait20ms();
    bool ok = timerTicks() - before > 5;
    Serial::writeString(ok ? "[timer] no PIT; using the timer of the CPU\n" : "[timer] neither the PIT nor the CPU timer works\n");
    return ok;
}
