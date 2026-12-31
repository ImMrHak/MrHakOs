#include <drives.hpp>
#include <heap.hpp>
#include <interrupts.hpp>
#include <memory.hpp>
#include <pci.hpp>
#include <serial.hpp>
#include <string.hpp>
#include <task.hpp>
#include <text.hpp>

// Hard disks. One command at a time and no interrupts: this only copies the system
// now and then. References: NVM Express base specification 1.4, Serial ATA AHCI 1.3.1.

static uint32_t rd(uintptr_t a) { return *reinterpret_cast<volatile uint32_t*>(a); }
static void wr(uintptr_t a, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(a) = v; }
static uint32_t low(const volatile void* p) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p)); }
static void settle() { asm volatile("" ::: "memory"); }
static bool until(uintptr_t reg, uint32_t mask, uint32_t want, uint32_t ms) {
    for (uint32_t t = timerMillis(); (rd(reg) & mask) != want;) { if (timerMillis() - t > ms) return false; cpuRelax(); }
    return true;
}
struct Lump { uint8_t *raw, *at; };
static Lump lump(uint32_t size, uint32_t edge) { // zeroed memory for a device
    Lump l = {static_cast<uint8_t*>(kmalloc(size + edge)), nullptr};
    if (!l.raw) return l;
    l.at = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(l.raw) + edge - 1) & ~static_cast<uintptr_t>(edge - 1));
    memset(l.at, 0, size);
    return l;
}
static void tidy(char* to, uint32_t cap, const uint8_t* from, uint32_t n, bool swapped) { // a name as disks keep it
    uint32_t m = 0;
    for (uint32_t i = 0; i < n && m + 1 < cap; i++) { uint8_t c = from[swapped ? i ^ 1 : i]; if (c < ' ' || c > '~') c = ' '; if (c == ' ' && (!m || to[m - 1] == ' ')) continue; to[m++] = static_cast<char>(c); }
    while (m && to[m - 1] == ' ') m--;
    to[m] = '\0';
}
static uintptr_t openPci(uint8_t b, uint8_t d, uint8_t f, uint8_t bar, uint32_t size) {
    uint32_t v = Pci::readConfig32(b, d, f, bar);
    if (v & 1) return 0;
    uint64_t at = v & ~15u;
    if ((v & 6) == 4) at |= static_cast<uint64_t>(Pci::readConfig32(b, d, f, static_cast<uint8_t>(bar + 4))) << 32;
    if (!at) return 0;                  // the lower half alone may well be zero
    Pci::writeConfig16(b, d, f, 4, static_cast<uint16_t>(Pci::readConfig16(b, d, f, 4) | 6 | 1 << 10)); // memory, bus master, no INTx
    return mapDevice(at, size);
}

// ---------------------------------------------------------------------------
// NVMe
// ---------------------------------------------------------------------------
struct Nvme {
    uintptr_t reg;
    uint32_t stride, space, piece;      // piece: sectors in one command
    volatile uint32_t *sq[2], *cq[2];   // 0 for the controller, 1 for reading and writing
    uint32_t tail[2], head[2], phase[2];
    uint8_t* info;
    uint32_t* pages;                    // addresses of the pages of `room`
    uint8_t* raw;
    bool cache, dead;
};
static const uint32_t DEEP = 16;        // entries of a queue
static const int MOST = 6;
static Nvme* g_nvme[MOST];

static bool nvmeDo(Nvme& n, int q, uint32_t opcode, uint32_t space, uint32_t data, uint32_t data2, uint32_t c10, uint32_t c11 = 0, uint32_t c12 = 0, uint32_t ms = 10000) {
    if (n.dead) return false;
    volatile uint32_t* e = n.sq[q] + n.tail[q] * 16;
    for (int i = 0; i < 16; i++) e[i] = 0;
    e[0] = opcode | (n.tail[q] + 1) << 16;
    e[1] = space; e[6] = data; e[8] = data2; e[10] = c10; e[11] = c11; e[12] = c12;
    settle();
    n.tail[q] = (n.tail[q] + 1) % DEEP;
    wr(n.reg + 0x1000 + static_cast<uintptr_t>(2 * q) * n.stride, n.tail[q]);
    volatile uint32_t* a = n.cq[q] + n.head[q] * 4;
    for (uint32_t t = timerMillis(); (a[3] >> 16 & 1) != n.phase[q];) { if (timerMillis() - t > ms) { n.dead = true; return false; } cpuRelax(); }
    settle();
    const bool good = !(a[3] >> 17);
    if (++n.head[q] == DEEP) { n.head[q] = 0; n.phase[q] ^= 1; }
    wr(n.reg + 0x1000 + static_cast<uintptr_t>(2 * q + 1) * n.stride, n.head[q]);
    return good;
}
static bool nvmeMove(Drive& d, uint64_t lba, uint32_t count, bool write) {
    Nvme& n = *g_nvme[d.unit];
    for (uint32_t done = 0; done < count;) {
        const uint32_t now = count - done < n.piece ? count - done : n.piece, at = low(d.room) + done * 512, more = (now + 7) / 8;
        const uint64_t to = lba + done;
        for (uint32_t i = 1; i < more; i++) { n.pages[2 * (i - 1)] = at + i * 4096; n.pages[2 * (i - 1) + 1] = 0; }
        if (!nvmeDo(n, 1, write ? 1 : 2, n.space, at, more < 2 ? 0 : more == 2 ? at + 4096 : low(n.pages), static_cast<uint32_t>(to), static_cast<uint32_t>(to >> 32), now - 1, 30000)) return false;
        done += now;
    }
    return true;
}
static bool nvmeFlush(Drive& d) { Nvme& n = *g_nvme[d.unit]; return !n.cache || nvmeDo(n, 1, 0, n.space, 0, 0, 0, 0, 0, 60000); }
static void nvmeRest(Nvme*& p) {
    Nvme& n = *p;
    if (!n.dead) { wr(n.reg + 0x14, (rd(n.reg + 0x14) & ~0xC000u) | 0x4000); until(n.reg + 0x1C, 0xC, 8, 5000); } // tell it that the end is near
    wr(n.reg + 0x14, rd(n.reg + 0x14) & ~1u);
    if (until(n.reg + 0x1C, 1, 0, 5000)) kfree(n.raw); // else it may still write there
    kfree(p);
    p = nullptr;
}
static bool nvmeOpen(uint8_t b, uint8_t dev, uint8_t f, Drive* list, int most, int& count) {
    int unit = 0;
    while (unit < MOST && g_nvme[unit]) unit++;
    const uintptr_t reg = openPci(b, dev, f, 0x10, 0x4000);
    if (unit == MOST || !reg || rd(reg) == 0xFFFFFFFF || count >= most) return false;
    const uint32_t cap = rd(reg), caps = rd(reg + 4), wait = (cap >> 24) * 500 + 500;
    if ((caps >> 16 & 15) > 0) return false; // wants pages larger than ours
    Nvme* p = static_cast<Nvme*>(kmalloc(sizeof(Nvme)));
    const Lump m = lump(65536 + 6 * 4096, 65536);
    if (!p || !m.at) { kfree(p); kfree(m.raw); return false; }
    memset(p, 0, sizeof(*p));
    Nvme& n = *p;
    n.reg = reg; n.raw = m.raw; n.stride = 4u << (caps & 15);
    uint8_t* q = m.at + 65536;
    for (int i = 0; i < 2; i++) { n.sq[i] = reinterpret_cast<uint32_t*>(q + i * 8192); n.cq[i] = reinterpret_cast<uint32_t*>(q + i * 8192 + 4096); n.phase[i] = 1; }
    n.info = q + 4 * 4096; n.pages = reinterpret_cast<uint32_t*>(q + 5 * 4096);
    g_nvme[unit] = p;
    wr(reg + 0x14, rd(reg + 0x14) & ~1u);
    bool ok = until(reg + 0x1C, 1, 0, wait);
    wr(reg + 0x0C, 0xFFFFFFFF);         // no interrupts
    wr(reg + 0x24, (DEEP - 1) << 16 | (DEEP - 1));
    wr(reg + 0x28, low(n.sq[0])); wr(reg + 0x2C, 0);
    wr(reg + 0x30, low(n.cq[0])); wr(reg + 0x34, 0);
    settle();
    wr(reg + 0x14, 6u << 16 | 4u << 20 | 1); // entries of 64 and 16 bytes
    ok = ok && until(reg + 0x1C, 3, 1, wait) && nvmeDo(n, 0, 6, 0, low(n.info), 0, 1);
    char model[42] = "";
    if (ok) {
        tidy(model, sizeof(model), n.info + 24, 40, false);
        const uint32_t pages = n.info[77] && n.info[77] < 5 ? 1u << n.info[77] : 16;
        n.piece = pages * 8;
        n.cache = n.info[525] & 1;
    }
    ok = ok && nvmeDo(n, 0, 9, 0, 0, 0, 7, 0) && nvmeDo(n, 0, 5, 0, low(n.cq[1]), 0, (DEEP - 1) << 16 | 1, 1) && nvmeDo(n, 0, 1, 0, low(n.sq[1]), 0, (DEEP - 1) << 16 | 1, 1u << 16 | 1);
    bool any = false;
    for (uint32_t space = 1; ok && space <= 8 && !any; space++) {
        memset(n.info, 0, 4096);
        if (!nvmeDo(n, 0, 6, space, low(n.info), 0, 0)) continue;
        uint64_t size;
        memcpy(&size, n.info, 8);
        if (!size) continue;
        const uint8_t* format = n.info + 128 + 4 * (n.info[26] & 15);
        if (format[2] < 9 || format[2] > 16) continue;
        any = true;
        n.space = space;
        Drive& d = list[count++];
        memset(&d, 0, sizeof(d));
        formatText(d.name, sizeof(d.name), "nvme%d", unit);
        copyText(d.model, sizeof(d.model), model[0] ? model : "NVMe disk");
        d.sectorSize = format[0] || format[1] ? 0 : 1u << format[2]; // with extra bytes in each: not for us
        d.sectors = size << (format[2] - 9);
        d.unit = unit; d.move = nvmeMove; d.flush = nvmeFlush; d.room = m.at;
    }
    if (!any) nvmeRest(g_nvme[unit]);
    return any;
}

// ---------------------------------------------------------------------------
// SATA
// ---------------------------------------------------------------------------
struct Sata { uintptr_t port; uint8_t *raw, *list, *table; bool dead; };
static Sata* g_sata[16];

static bool sataDo(Sata& s, uint8_t code, uint64_t lba, uint32_t count, uint32_t data, uint32_t bytes, bool write, uint32_t ms) {
    if (s.dead) return false;
    if (!until(s.port + 0x20, 0x88, 0, 5000)) return false; // busy
    uint32_t* h = reinterpret_cast<uint32_t*>(s.list);
    h[0] = 5 | (write ? 1u << 6 : 0) | (bytes ? 1u << 16 : 0);
    h[1] = 0; h[2] = low(s.table); h[3] = 0;
    memset(s.table, 0, 144);
    const uint8_t fis[16] = {0x27, 0x80, code, 0, static_cast<uint8_t>(lba), static_cast<uint8_t>(lba >> 8), static_cast<uint8_t>(lba >> 16), 0x40,
                             static_cast<uint8_t>(lba >> 24), static_cast<uint8_t>(lba >> 32), static_cast<uint8_t>(lba >> 40), 0, static_cast<uint8_t>(count), static_cast<uint8_t>(count >> 8), 0, 0};
    memcpy(s.table, fis, 16);
    if (bytes) { uint32_t* p = reinterpret_cast<uint32_t*>(s.table + 128); p[0] = data; p[3] = bytes - 1; }
    wr(s.port + 0x10, 0xFFFFFFFF);
    settle();
    wr(s.port + 0x38, 1);
    for (uint32_t t = timerMillis(); rd(s.port + 0x38) & 1;) {
        if (rd(s.port + 0x10) & 0x78000000 || timerMillis() - t > ms) { s.dead = true; return false; }
        cpuRelax();
    }
    settle();
    return !(rd(s.port + 0x20) & 1) && (!bytes || h[1] == bytes);
}
static bool sataMove(Drive& d, uint64_t lba, uint32_t count, bool write) { return sataDo(*g_sata[d.unit], write ? 0x35 : 0x25, lba, count, low(d.room), count * 512, write, 30000); }
static bool sataFlush(Drive& d) { return sataDo(*g_sata[d.unit], 0xEA, 0, 0, 0, 0, false, 60000); }
static bool sataStop(uintptr_t port) {
    wr(port + 0x18, rd(port + 0x18) & ~1u);
    if (!until(port + 0x18, 1u << 15, 0, 1000)) return false;
    wr(port + 0x18, rd(port + 0x18) & ~0x10u);
    return until(port + 0x18, 1u << 14, 0, 1000);
}
static void sataRest(Sata*& s) { if (sataStop(s->port)) kfree(s->raw); kfree(s); s = nullptr; }
static void sataOpen(uint8_t b, uint8_t dev, uint8_t f, Drive* list, int most, int& count) {
    const uintptr_t reg = openPci(b, dev, f, 0x24, 0x1100);
    if (!reg || rd(reg) == 0xFFFFFFFF) return;
    if (rd(reg + 0x24) & 1) { wr(reg + 0x28, rd(reg + 0x28) | 2); until(reg + 0x28, 1, 0, 1000); } // the firmware lets go
    wr(reg + 4, (rd(reg + 4) | 1u << 31) & ~2u); // its own way of working, no interrupts
    const uint32_t ports = rd(reg + 0x0C);
    for (uint32_t i = 0; i < 32 && count < most; i++) {
        if (!(ports >> i & 1)) continue;
        const uintptr_t port = reg + 0x100 + i * 0x80;
        if ((rd(port + 0x28) & 15) != 3) { wr(port + 0x18, rd(port + 0x18) | 6); until(port + 0x28, 15, 3, 30); }
        if ((rd(port + 0x28) & 15) != 3) continue;
        int unit = 0;
        while (unit < 16 && g_sata[unit]) unit++;
        if (unit == 16 || !sataStop(port)) continue;
        Sata* s = static_cast<Sata*>(kmalloc(sizeof(Sata)));
        const Lump m = lump(65536 + 4096, 65536);
        if (!s || !m.at) { kfree(s); kfree(m.raw); continue; }
        *s = {port, m.raw, m.at + 65536, m.at + 65536 + 2048, false}; // list of commands, what it answers (at 1024), the command
        g_sata[unit] = s;
        wr(port, low(s->list)); wr(port + 4, 0);
        wr(port + 8, low(s->list + 1024)); wr(port + 12, 0);
        wr(port + 0x14, 0);             // no interrupts
        wr(port + 0x30, 0xFFFFFFFF);
        wr(port + 0x10, 0xFFFFFFFF);
        wr(port + 0x18, rd(port + 0x18) | 0x10);
        until(port + 0x20, 0x88, 0, 10000); // a disk that sleeps takes a while
        const bool disk = rd(port + 0x24) == 0x101;
        if (disk) wr(port + 0x18, rd(port + 0x18) | 1);
        const uint16_t* w = reinterpret_cast<const uint16_t*>(m.at);
        if (!disk || !sataDo(*s, 0xEC, 0, 0, low(m.at), 512, false, 10000) || !(w[83] & 1 << 10)) { sataRest(g_sata[unit]); continue; }
        Drive& d = list[count++];
        memset(&d, 0, sizeof(d));
        formatText(d.name, sizeof(d.name), "sata%d", unit);
        tidy(d.model, sizeof(d.model), m.at + 54, 40, true);
        const uint64_t size = w[100] | static_cast<uint64_t>(w[101]) << 16 | static_cast<uint64_t>(w[102]) << 32 | static_cast<uint64_t>(w[103]) << 48;
        d.sectorSize = (w[106] & 0xD000) == 0x5000 ? (w[117] | static_cast<uint32_t>(w[118]) << 16) * 2 : 512;
        d.sectors = size * (d.sectorSize / 512);
        d.unit = unit; d.move = sataMove; d.flush = sataFlush; d.room = m.at;
    }
}

// ---------------------------------------------------------------------------
Mutex g_drivesBusy;
int drivesFind(Drive* list, int most, bool* hidden, DriveKinds which) {
    int count = 0;
    *hidden = false;
    for (uint32_t bus = 0; bus < 256 && which != DRIVES_USB; bus++) {
        for (uint8_t dev = 0; dev < 32; dev++) {
            const uint8_t b = static_cast<uint8_t>(bus);
            if (Pci::readConfig16(b, dev, 0, 0) == 0xFFFF) continue;
            const uint8_t functions = Pci::readConfig8(b, dev, 0, 0x0E) & 0x80 ? 8 : 1;
            for (uint8_t f = 0; f < functions; f++) {
                if (Pci::readConfig16(b, dev, f, 0) == 0xFFFF) continue;
                const uint32_t kind = Pci::readConfig32(b, dev, f, 8) >> 8;
                if (kind == 0x010802) nvmeOpen(b, dev, f, list, most, count);
                else if (kind == 0x010601) sataOpen(b, dev, f, list, most, count);
                else if (kind >> 8 == 0x0104) *hidden = true;
            }
        }
        cpuRelax();
    }
    if (which != DRIVES_USB) count += sdDisks(list + count, most - count, true);
    return which == DRIVES_INSIDE ? count : count + plugDisks(list + count, most - count);
}
int plugDisks(Drive* list, int most) { const int n = usbDisks(list, most); return n + sdDisks(list + n, most - n, false); }
uint32_t plugNumber(int unit) { return unit < 4 ? usbDiskNumber(unit) : sdNumber(unit); }
void drivesRest(Drive* list, int n) {
    for (Nvme*& p : g_nvme) if (p) nvmeRest(p);
    for (Sata*& s : g_sata) if (s) sataRest(s);
    memset(list, 0, static_cast<size_t>(n) * sizeof(Drive));
}
static bool moveAll(Drive& d, uint64_t lba, uint8_t* at, uint32_t sectors, bool write) {
    if (d.sectorSize != 512 || lba + sectors > d.sectors || lba + sectors < lba) return false;
    while (sectors) {
        const uint32_t n = sectors < DRIVE_PIECE ? sectors : DRIVE_PIECE;
        if (write) memcpy(d.room, at, n * 512);
        if (!d.move(d, lba, n, write)) { Serial::writeString("[drives] a transfer failed\n"); return false; }
        if (!write) memcpy(at, d.room, n * 512);
        at += n * 512; lba += n; sectors -= n;
        interruptRequested();           // the others get their turn
    }
    return true;
}
bool driveRead(Drive& d, uint64_t lba, void* to, uint32_t sectors) { return moveAll(d, lba, static_cast<uint8_t*>(to), sectors, false); }
bool driveWrite(Drive& d, uint64_t lba, const void* from, uint32_t sectors) { return moveAll(d, lba, static_cast<uint8_t*>(const_cast<void*>(from)), sectors, true); }
