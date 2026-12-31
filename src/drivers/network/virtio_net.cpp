#include <cards.hpp>
#include <heap.hpp>
#include <interrupts.hpp>
#include <memory.hpp>
#include <serial.hpp>
#include <string.hpp>

// The network card of virtual machines (QEMU, KVM, and clouds built on them).
// Reference: Virtual I/O Device (VIRTIO) 1.1, chapters 2.6, 4.1 and 5.1.

namespace {
struct Common { volatile uint32_t pick, offered, pickOurs, ours; volatile uint16_t events, queues; volatile uint8_t status, change; volatile uint16_t queue, size, event, on, notify; volatile uint32_t table, tableHigh, avail, availHigh, used, usedHigh; };
struct Buffer2 { volatile uint32_t at, atHigh, len; volatile uint16_t flags, next; };
struct Queue {
    Buffer2* table;
    volatile uint16_t* avail;           // flags, how many so far, then the numbers of the buffers
    volatile uint16_t* used;            // flags, how many so far, then pairs of 32 bits: number and length
    uint8_t* data;
    uintptr_t bell;
    uint16_t size, seen, given;
};
const uint32_t MANY = 128, SIZE = 2048, HEAD = 12; // each frame has a head of 12 bytes
Queue g_q[2];                           // 0 in, 1 out
volatile uint8_t* g_device;
bool g_tellsLink;
WiredCard g_card;
uint32_t low(const volatile void* p) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p)); }

void give(Queue& q, uint16_t index) { // to the machine around us
    q.avail[2 + q.given % q.size] = index;
    asm volatile("" ::: "memory");
    q.avail[1] = ++q.given;
    __sync_synchronize();
}
void ring(Queue& q, uint16_t which) { if (!(q.used[0] & 1)) *reinterpret_cast<volatile uint16_t*>(q.bell) = which; }
bool send(void*, const uint8_t* frame, uint32_t len) {
    Queue& q = g_q[1];
    if (len > SIZE - HEAD) return false;
    for (int spin = 0; static_cast<uint16_t>(q.given - q.used[1]) >= q.size; spin++) if (spin == 3000000) return false; // all are on their way
    const uint16_t i = static_cast<uint16_t>(q.given % q.size); // they come back in order
    uint8_t* p = q.data + i * SIZE;
    memset(p, 0, HEAD);
    memcpy(p + HEAD, frame, len);
    q.table[i].len = HEAD + len;
    give(q, i);
    ring(q, 1);
    return true;
}
uint32_t receive(void*, uint8_t* to, uint32_t cap) {
    Queue& q = g_q[0];
    while (q.seen != q.used[1]) {
        asm volatile("" ::: "memory");
        const volatile uint32_t* e = reinterpret_cast<const volatile uint32_t*>(q.used + 2) + 2 * (q.seen % q.size);
        const uint32_t i = e[0], n = e[1] > HEAD ? e[1] - HEAD : 0;
        q.seen++;
        if (i >= q.size) continue;
        const bool good = n >= 14 && n <= cap && n <= SIZE - HEAD;
        if (good) memcpy(to, q.data + i * SIZE + HEAD, n);
        give(q, static_cast<uint16_t>(i));
        ring(q, 0);
        if (good) return n;
    }
    return 0;
}
bool linked() { return !g_tellsLink || g_device[6] & 1; }
void use(const uint8_t*) {}             // it hands over everything that arrives
}

WiredCard* virtioStart(const PciDeviceInfo& d) {
    Pci::writeConfig16(d.bus, d.device, d.function, 4, static_cast<uint16_t>(Pci::readConfig16(d.bus, d.device, d.function, 4) | 6 | 1 << 10)); // memory, bus master, no INTx
    volatile Common* c = nullptr;
    uintptr_t bells = 0;
    uint32_t step = 0;
    g_device = nullptr;
    auto cfg = [&](uint32_t at) { return Pci::readConfig32(d.bus, d.device, d.function, static_cast<uint8_t>(at)); };
    if (!(cfg(4) >> 20 & 1)) return nullptr;
    int turns = 0;
    for (uint32_t at = cfg(0x34) & 0xFC; at && turns < 48; at = cfg(at) >> 8 & 0xFC, turns++) { // the list says where its parts are
        const uint32_t head = cfg(at), kind = head >> 24, bar = cfg(at + 4) & 0xFF;
        if ((head & 0xFF) != 9 || bar > 5 || kind < 1 || kind > 4 || kind == 3) continue;
        const uint32_t base = cfg(0x10 + bar * 4), len = cfg(at + 12);
        if (base & 1 || len > 1u << 20) continue;
        const uint64_t place = (static_cast<uint64_t>((base & 6) == 4 && bar < 5 ? cfg(0x14 + bar * 4) : 0) << 32 | (base & ~15u)) + cfg(at + 8);
        const uintptr_t p = mapDevice(place, len < 64 ? 64 : len);
        if (kind == 1 && !c) c = reinterpret_cast<volatile Common*>(p);
        if (kind == 2 && !bells) { bells = p; step = cfg(at + 16); }
        if (kind == 4 && !g_device) g_device = reinterpret_cast<volatile uint8_t*>(p);
    }
    if (!c || !bells || !g_device) { Serial::writeString("[net] virtio: only the old way of talking, which is not known here\n"); return nullptr; }
    c->status = 0;
    for (int i = 0; c->status && i < 100; i++) pitSleepMs(1);
    c->status = 1; c->status = 3;
    c->pick = 0; const uint32_t can = c->offered;
    c->pick = 1; const uint32_t more = c->offered;
    if (!(more & 1)) return nullptr;
    g_tellsLink = can >> 16 & 1;
    c->pickOurs = 0; c->ours = can & (1u << 5 | 1u << 16);  // its address, the state of the cable; nothing that joins frames
    c->pickOurs = 1; c->ours = 1;                           // version 1
    c->status = 11;
    if (!(c->status & 8)) return nullptr;
    for (int i = 0; i < 6; i++) g_card.port.mac[i] = can >> 5 & 1 ? g_device[i] : static_cast<uint8_t>(i ? 0x10 + i : 2);
    for (uint16_t i = 0; i < 2; i++) {
        Queue& q = g_q[i];
        c->queue = i;
        if (c->size < 8) return nullptr;
        q.size = c->size < MANY ? c->size : static_cast<uint16_t>(MANY);
        const uint32_t bytes = 3 * 4096 + MANY * SIZE;
        uint8_t* raw = static_cast<uint8_t*>(kmalloc(bytes + 4096));
        if (!raw) return nullptr;
        uint8_t* m = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(raw) + 4095) & ~static_cast<uintptr_t>(4095));
        memset(m, 0, bytes);
        q.table = reinterpret_cast<Buffer2*>(m); q.avail = reinterpret_cast<uint16_t*>(m + 4096); q.used = reinterpret_cast<uint16_t*>(m + 8192); q.data = m + 3 * 4096;
        q.seen = q.given = 0;
        q.avail[0] = 1;                 // no interrupts
        c->size = q.size;
        c->table = low(q.table); c->tableHigh = 0; c->avail = low(q.avail); c->availHigh = 0; c->used = low(q.used); c->usedHigh = 0;
        q.bell = bells + static_cast<uintptr_t>(c->notify) * step;
        for (uint32_t k = 0; k < q.size; k++) { q.table[k].at = low(q.data + k * SIZE); q.table[k].len = SIZE; q.table[k].flags = i ? 0 : 2; }
        c->on = 1;
    }
    c->status = 15;
    for (uint16_t k = 0; k < g_q[0].size; k++) give(g_q[0], k);
    *reinterpret_cast<volatile uint16_t*>(g_q[0].bell) = 0;
    g_card.port.self = nullptr; g_card.port.send = send; g_card.port.receive = receive;
    g_card.port.name = "virtio";
    g_card.linked = linked; g_card.use = use;
    return &g_card;
}
