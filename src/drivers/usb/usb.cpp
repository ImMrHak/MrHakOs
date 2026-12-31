#include <bluetooth.hpp>
#include <hid.hpp>
#include <desktop.hpp>
#include <drives.hpp>
#include <usb.hpp>
#include <heap.hpp>
#include <interrupts.hpp>
#include <memory.hpp>
#include <pci.hpp>
#include <serial.hpp>
#include <shell.hpp>
#include <string.hpp>
#include <task.hpp>
#include <network.hpp>
#include <nettools.hpp>
#include <spoof.hpp>
#include <sound.hpp>
#include <text.hpp>
#include <usb_frames.hpp>

// References: xHCI 1.2, USB 2.0 chapters 9 and 11, HID 1.11, CDC 1.2 with its
// ECM and NCM parts, MS-RNDIS.

struct Trb { volatile uint32_t lo, hi, status, control; };
static const uint32_t RING = 64;            // entries, the last one links back
enum { TRB_NORMAL = 1, TRB_SETUP = 2, TRB_DATA = 3, TRB_STATUS = 4, TRB_LINK = 6,
       CMD_ENABLE_SLOT = 9, CMD_DISABLE_SLOT = 10, CMD_ADDRESS = 11, CMD_CONFIGURE = 12, CMD_EVALUATE = 13, CMD_RESET_EP = 14, CMD_SET_DEQUEUE = 16,
       EV_TRANSFER = 32, EV_COMMAND = 33 };
enum { CC_SUCCESS = 1, CC_STALL = 6, CC_SHORT = 13 };
enum { SPEED_FULL = 1, SPEED_LOW = 2, SPEED_HIGH = 3, SPEED_SUPER = 4 };

struct Ring {
    Trb* trb;
    uint32_t at;
    uint32_t cycle;
    void init(Trb* memory) {
        trb = memory; at = 0; cycle = 1;
        for (uint32_t i = 0; i < RING; i++) trb[i].lo = trb[i].hi = trb[i].status = trb[i].control = 0;
        trb[RING - 1].lo = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(trb));
    }
    // Returns the address of the entry, which events refer to.
    uint32_t push(uint32_t lo, uint32_t hi, uint32_t status, uint32_t control) {
        Trb& t = trb[at];
        t.lo = lo; t.hi = hi; t.status = status;
        asm volatile("" ::: "memory");
        t.control = control | cycle;
        if (++at == RING - 1) {
            trb[at].control = TRB_LINK << 10 | 2 | cycle; // toggle cycle
            at = 0;
            cycle ^= 1;
        }
        return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(&t));
    }
};

// One enabled slot. Its memory is three pages: device context, rings; input
// context, buffers; ring and buffer of the mouse.
struct Device {
    uint8_t slot, rootPort, speed, depth;
    uint8_t parent, parentPort;             // hub it hangs on, 0 = the controller
    uint8_t ttSlot, ttPort;                 // for slow devices behind a fast hub
    uint32_t route;
    uint16_t vendor, product, packet0;
    uint8_t entries;                        // the highest pipe in use
    uint8_t cls, ports;                     // ports: only for hubs
    uint32_t hubUp;                         // hub ports that have been dealt with
    bool keyboard, mouse;
    uint8_t keyEp;                          // doorbell target of its interrupt endpoint
    uint8_t last[8];
    uint8_t keyFace, lights;                // the interface of its keys; the lights that are on, 0xFF: not known
    uint8_t* page[2];
    uint8_t mouseEp, extraEp, extraPacket;  // extra: loudness and other keys that the simple reports leave out
    HidKeys extra;
    Ring control, keys, moves, extras;
    uint8_t* buffer() { return page[1] + 2304; }     // 1024 bytes
    uint8_t* report() { return page[1] + 3584; }
    uint8_t* mouseReport() { return page[1] + 5120; }
    uint8_t* extraReport() { return page[1] + 5632; } // 64 bytes; its ring is at 6144
};
static const int MAX_DEVICES = 32;

struct Controller {
    uint8_t bus, device, function;
    uintptr_t op, runtime, doorbells;
    uint32_t contextSize, ports, slots;
    uint32_t* contexts;                     // device context base addresses
    Ring commands;
    Trb* events;
    uint32_t eventAt, eventCycle;
    // The transfer or command being waited for.
    uint32_t waitFor, resultCode, resultSlot, resultLeft;
    uint32_t handled;                       // root ports whose device was dealt with, by bit
    Device* devices[MAX_DEVICES];
};
static const uint32_t EVENTS = 256;
static const int MAX_CONTROLLERS = 8;
static Controller* g_controllers[MAX_CONTROLLERS];
static int g_controllerCount = 0;

// The network device in use. Only one: the network has one connection anyway.
static const uint32_t NET_BUFFERS = 8, NET_SIZE = 16384, NET_SEND = 2048;
struct UsbNet {
    Controller* c;
    Device* d;                              // null: none
    UsbNetKind kind;
    uint8_t in, out;                        // doorbell targets
    uint32_t packet;                        // largest packet sent
    NcmLayout ncm;
    uint32_t sequence;
    Ring receive, send;
    uint8_t* buffers;                       // for receiving, then for sending
    uint32_t size[NET_BUFFERS];             // what arrived
    uint32_t arrived, taken;                // counted in transfers
    uint32_t sent, done;
    uint32_t at, table;                     // place in the transfer being read
    bool broken;
    EthernetPort port;
};
static UsbNet g_usbNet;

// Sticks and other disks ("bulk-only transport"). Only the installer reads or writes them.
struct UsbDisk {
    Controller* c;
    Device* d;                              // null: none
    uint8_t in, out;
    uint8_t* room;                          // 64 KiB for data, then command, answer and rings; kept for the next one
    Ring from, to;
    uint32_t wait, code, tag, blocks, blockSize, number;
    bool broken, asked;
    char model[42];
};
static UsbDisk g_disks[4];
static uint8_t* g_netMemory = nullptr;

// A Bluetooth adapter (Core Specification, volume 4 part B): commands go through the control
// pipe, events come through an interrupt pipe, data through two bulk pipes. bluetooth.cpp makes
// sense of them. Everything is received in pieces of one packet, as nothing marks the end.
static const uint32_t BT_PIECES = 16, BT_SENDS = 8, BT_SEND = 1024;
struct UsbBluetooth {
    Controller* c;
    Device* d;                              // null: none
    uint8_t* room;                          // 3 rings of 1 KiB; events from 4096, data from 8192, to send from 16384; kept for the next one
    struct { uint8_t target; uint16_t packet; Ring ring; uint32_t size[BT_PIECES], arrived, taken; } in[2];
    uint8_t out;
    Ring send;
    uint32_t sent, done;
    bool broken;
    uint8_t box[258];                       // a command for the task of USB, which alone may use control pipes
    volatile uint32_t boxLen;
    volatile bool boxGood;
    BtRadio radio;
};
static UsbBluetooth g_blue;

static uint32_t read32(uintptr_t a) { return *reinterpret_cast<volatile uint32_t*>(a); }
static void write32(uintptr_t a, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(a) = v; }
static void write64(uintptr_t a, uint32_t v) { write32(a, v); write32(a + 4, 0); } // our memory is below 4 GiB
static uint32_t low(const void* p) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p)); }

// A zeroed page for the controller, or several.
static uint8_t* pages(uint32_t n) {
    uint8_t* raw = static_cast<uint8_t*>(kmalloc((n + 1) * 4096));
    if (!raw) return nullptr;
    uint8_t* p = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(raw) + 4095) & ~static_cast<uintptr_t>(4095));
    memset(p, 0, n * 4096);
    return p; // never freed: devices reuse theirs
}
static void sleepMs(uint32_t ms) { for (uint32_t t = timerMillis(); timerMillis() - t < ms;) cpuRelax(); }
static bool waitBits(uintptr_t reg, uint32_t mask, uint32_t want, uint32_t ms) {
    for (uint32_t t = timerMillis(); (read32(reg) & mask) != want;) { if (timerMillis() - t > ms) return false; cpuRelax(); }
    return true;
}
static void ring(Controller* c, uint32_t slot, uint32_t target) { asm volatile("" ::: "memory"); write32(c->doorbells + slot * 4, target); }

// ---------------------------------------------------------------------------
// Keys: HID usage numbers to PC scancodes, which the rest of the kernel knows
// ---------------------------------------------------------------------------
static const uint8_t USAGE[] = { // from usage 4 ("a"); 0x80 = needs the E0 prefix
    0x1E, 0x30, 0x2E, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32, 0x31, 0x18, 0x19, 0x10, 0x13, 0x1F, 0x14, 0x16, 0x2F, 0x11, 0x2D, 0x15, 0x2C, // a-z
    2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 0x1C, 0x01, 0x0E, 0x0F, 0x39, 0x0C, 0x0D, 0x1A, 0x1B, 0x2B, 0x2B, 0x27, 0x28, 0x29, 0x33, 0x34, 0x35, 0x3A,
    0x3B, 0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x44, 0x57, 0x58, 0xB7, 0x46, 0, // F1-F12, PrtSc, ScrollLock, Pause
    0xD2, 0xC7, 0xC9, 0xD3, 0xCF, 0xD1, 0xCD, 0xCB, 0xD0, 0xC8, 0x45, // Ins Home PgUp Del End PgDn Right Left Down Up NumLock
    0xB5, 0x37, 0x4A, 0x4E, 0x9C, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x34, 0x56, 0xDD, // keypad, as with NumLock on; the Menu key
};
static const uint8_t MODIFIERS[8] = {0x1D, 0x2A, 0x38, 0xDB, 0x9D, 0x36, 0xB8, 0xDC}; // Ctrl Shift Alt GUI, left then right
static uint8_t g_repeatKey = 0;             // scancode of the newest key held down
static uint32_t g_repeatAt = 0;

static void sendKey(uint8_t code, bool down) {
    if (!code) return;
    if (code & 0x80) keyboardScancode(0xE0);
    keyboardScancode(static_cast<uint8_t>((code & 0x7F) | (down ? 0 : 0x80)));
}
void usbKeys(uint8_t* last, const uint8_t* r) {
    if (r[2] == 1) return; // too many keys at once for the keyboard to tell
    for (int i = 0; i < 8; i++) if ((r[0] ^ last[0]) >> i & 1) sendKey(MODIFIERS[i], r[0] >> i & 1);
    auto has = [](const uint8_t* rep, uint8_t k) { for (int i = 2; i < 8; i++) if (rep[i] == k) return true; return false; };
    auto code = [](uint8_t k) { return k >= 4 && k - 4u < sizeof(USAGE) ? USAGE[k - 4] : static_cast<uint8_t>(0); };
    for (int i = 2; i < 8; i++) if (last[i] && !has(r, last[i])) { sendKey(code(last[i]), false); if (g_repeatKey == code(last[i])) g_repeatKey = 0; }
    for (int i = 2; i < 8; i++) if (r[i] && !has(last, r[i])) { uint8_t k = code(r[i]); sendKey(k, true); g_repeatKey = k; g_repeatAt = timerMillis() + 400; }
    memcpy(last, r, 8);
}

// ---------------------------------------------------------------------------
// Events
// ---------------------------------------------------------------------------
static void askReport(Controller* c, Device* d) {
    memset(d->report(), 0, 8);
    d->keys.push(low(d->report()), 0, 8, TRB_NORMAL << 10 | 1 << 5 | 1 << 2); // interrupt on completion or short packet
    ring(c, d->slot, d->keyEp);
}
static void askMouse(Controller* c, Device* d) {
    memset(d->mouseReport(), 0, 8);
    d->moves.push(low(d->mouseReport()), 0, 8, TRB_NORMAL << 10 | 1 << 5 | 1 << 2);
    ring(c, d->slot, d->mouseEp);
}
static void askExtra(Controller* c, Device* d) {
    d->extras.push(low(d->extraReport()), 0, d->extraPacket, TRB_NORMAL << 10 | 1 << 5 | 1 << 2);
    ring(c, d->slot, d->extraEp);
}
void usbExtraKeys(HidKeys& k, uint16_t down) {
    for (int i = 0; i < HID_KEY_COUNT; i++) if ((down ^ k.down) >> i & 1) {
        const uint8_t code = static_cast<uint8_t>(HID_KEYS[i].scancode | 0x80); // the prefix E0
        const bool on = down >> i & 1;
        sendKey(code, on);
        if (on && HID_KEYS[i].again) { g_repeatKey = code; g_repeatAt = timerMillis() + 400; } else if (g_repeatKey == code) g_repeatKey = 0;
    }
    k.down = down;
}
static Device* bySlot(Controller* c, uint32_t slot) {
    for (Device* d : c->devices) if (d && d->slot && d->slot == slot) return d;
    return nullptr;
}
static UsbDisk* diskOf(const Device* d, uint32_t target) { for (UsbDisk& k : g_disks) if (k.d == d && (target == k.in || target == k.out)) return &k; return nullptr; }
static void takeEvents(Controller* c) {
    bool any = false;
    while ((c->events[c->eventAt].control & 1) == c->eventCycle) {
        const Trb& e = c->events[c->eventAt];
        asm volatile("" ::: "memory");
        uint32_t type = e.control >> 10 & 63, at = e.lo, code = e.status >> 24, slot = e.control >> 24;
        if (type == EV_COMMAND || type == EV_TRANSFER) {
            Device* d = type == EV_TRANSFER ? bySlot(c, slot) : nullptr;
            uint32_t target = e.control >> 16 & 31;
            UsbNet& n = g_usbNet;
            if (d && d == n.d && (target == n.in || target == n.out)) {
                if (code != CC_SUCCESS && code != CC_SHORT) n.broken = true;
                else if (target == n.out) n.done++;
                else { n.size[n.arrived % NET_BUFFERS] = NET_SIZE - (e.status & 0xFFFFFF); n.arrived++; }
            } else if (d && d == g_blue.d && (target == g_blue.out || target == g_blue.in[0].target || target == g_blue.in[1].target)) {
                UsbBluetooth& b = g_blue;
                if (code != CC_SUCCESS && code != CC_SHORT) b.broken = true;
                else if (target == b.out) b.done++;
                else { auto& p = b.in[target != b.in[0].target]; const uint32_t left = e.status & 0xFFFFFF; p.size[p.arrived++ % BT_PIECES] = left < p.packet ? p.packet - left : 0; }
            } else if (UsbDisk* k = d ? diskOf(d, target) : nullptr) {
                if (at == k->wait || (code != CC_SUCCESS && code != CC_SHORT)) { k->code = code; k->wait = 0; }
            } else if (d && target == d->keyEp && d->keyEp) {
                if (code == CC_SUCCESS || code == CC_SHORT) { usbKeys(d->last, d->report()); askReport(c, d); }
                else d->keyEp = 0; // unplugged, or broken: the task finds out which
            } else if (d && target == d->mouseEp && d->mouseEp) {
                if (code == CC_SUCCESS || code == CC_SHORT) {
                    const uint8_t* r = d->mouseReport(); // buttons, right, down, and mostly the wheel
                    deskMouse(static_cast<int8_t>(r[1]), static_cast<int8_t>(r[2]), r[0] & 7, 8 - (e.status & 0xFFFFFF) >= 4 ? static_cast<int8_t>(r[3]) : 0);
                    askMouse(c, d);
                } else d->mouseEp = 0;
            } else if (d && target == d->extraEp && d->extraEp) {
                const uint32_t left = e.status & 0xFFFFFF;
                if (code == CC_SUCCESS || code == CC_SHORT) { usbExtraKeys(d->extra, hidDown(d->extra, d->extraReport(), left < d->extraPacket ? d->extraPacket - left : 0)); askExtra(c, d); }
                else d->extraEp = 0;
            } else if (at == c->waitFor || (type == EV_TRANSFER && code != CC_SUCCESS && code != CC_SHORT)) {
                c->resultCode = code;
                c->resultSlot = slot;
                c->resultLeft = e.status & 0xFFFFFF;
                c->waitFor = 0;
            }
        }
        if (++c->eventAt == EVENTS) { c->eventAt = 0; c->eventCycle ^= 1; }
        any = true;
    }
    if (any) write64(c->runtime + 0x20 + 0x18, low(&c->events[c->eventAt]) | 8);
}
void usbPoll() {
    static bool busy = false; // keys may lead back here
    if (busy) return;
    busy = true;
    for (int i = 0; i < g_controllerCount; i++) if (g_controllers[i]) takeEvents(g_controllers[i]);
    if (g_repeatKey && static_cast<int32_t>(timerMillis() - g_repeatAt) >= 0) { g_repeatAt = timerMillis() + 33; sendKey(g_repeatKey, true); }
    busy = false;
}

// Wait for the entry just pushed. Returns the completion code, 0 = no answer.
static uint32_t finish(Controller* c, uint32_t entry, uint32_t slot, uint32_t target, uint32_t ms) {
    c->waitFor = entry;
    c->resultCode = 0;
    ring(c, slot, target);
    for (uint32_t t = timerMillis(); c->waitFor && timerMillis() - t < ms;) { usbPoll(); if (c->waitFor) cpuRelax(); }
    c->waitFor = 0;
    return c->resultCode;
}
static uint32_t command(Controller* c, uint32_t type, uint32_t slot, uint32_t parameter = 0, uint32_t more = 0) {
    uint32_t entry = c->commands.push(parameter, 0, 0, type << 10 | slot << 24 | more);
    return finish(c, entry, 0, 0, 1000);
}

// ---------------------------------------------------------------------------
// Control transfers
// ---------------------------------------------------------------------------
// Data goes to or comes from d->buffer(). Returns the bytes moved, -1 = failed.
static int request(Controller* c, Device* d, uint8_t type, uint8_t code, uint16_t value, uint16_t index, uint16_t len) {
    bool in = type & 0x80;
    d->control.push(static_cast<uint32_t>(type) | static_cast<uint32_t>(code) << 8 | static_cast<uint32_t>(value) << 16,
                    static_cast<uint32_t>(index) | static_cast<uint32_t>(len) << 16, 8, TRB_SETUP << 10 | 1 << 6 | (len ? (in ? 3u : 2u) << 16 : 0));
    uint32_t data = 0;
    if (len) data = d->control.push(low(d->buffer()), 0, len, TRB_DATA << 10 | (in ? 1u << 16 : 0) | 1 << 2);
    uint32_t status = d->control.push(0, 0, 0, TRB_STATUS << 10 | 1 << 5 | (len && in ? 0 : 1u << 16));
    (void)data;
    uint32_t r = finish(c, status, d->slot, 1, 1000);
    if (r == CC_SUCCESS || r == CC_SHORT) return len;
    if (r == CC_STALL || r == 4) { // the endpoint stopped: clear it for the next request
        command(c, CMD_RESET_EP, d->slot, 0, 1 << 16);
        command(c, CMD_SET_DEQUEUE, d->slot, low(&d->control.trb[d->control.at]) | d->control.cycle, 1 << 16);
    }
    return -1;
}

// ---------------------------------------------------------------------------
// Devices
// ---------------------------------------------------------------------------
static uint32_t* inputContext(Controller* c, Device* d, uint32_t index) { // 0 = control, 1 = slot, 2 = endpoint 1 (EP0)...
    return reinterpret_cast<uint32_t*>(d->page[1] + index * c->contextSize);
}
static void slotContext(Controller* c, Device* d, uint32_t entries) {
    if (entries < d->entries) entries = d->entries; // the pipes that it has already
    d->entries = static_cast<uint8_t>(entries);
    uint32_t* s = inputContext(c, d, 1);
    s[0] = d->route | static_cast<uint32_t>(d->speed) << 20 | (d->ports ? 1u << 26 : 0) | entries << 27;
    s[1] = static_cast<uint32_t>(d->rootPort) << 16 | static_cast<uint32_t>(d->ports) << 24;
    s[2] = d->ttSlot | static_cast<uint32_t>(d->ttPort) << 8;
    s[3] = 0;
}
static void clearInput(Controller* c, Device* d, uint32_t add) {
    memset(d->page[1], 0, 33 * c->contextSize < 2304 ? 33 * c->contextSize : 2304);
    inputContext(c, d, 0)[1] = add;
}
static void endpointContext(Controller* c, Device* d, uint32_t id, uint32_t type, uint32_t packet, uint32_t interval, const Ring& r) {
    uint32_t* e = inputContext(c, d, id + 1);
    e[0] = interval << 16;
    e[1] = 3u << 1 | type << 3 | packet << 16;
    e[2] = low(r.trb) | 1;
    e[3] = 0;
    e[4] = type == 4 ? 8 : 8 | packet << 16;
}

#include "usb_sound.inc"

static void forget(Controller* c, Device* d) {
    if (d == g_usbSound.d) endSound();
    for (UsbDisk& k : g_disks) if (k.d == d) { k.d = nullptr; k.code = 0; k.wait = 0; Serial::writeString("[usb] disk removed\n"); }
    if (d == g_blue.d) {
        g_blue.d = nullptr;
        g_blue.boxLen = 0;
        btOffer(nullptr);
        Serial::writeString("[usb] Bluetooth adapter removed\n");
    }
    if (d == g_usbNet.d) {
        g_usbNet.d = nullptr;
        g_net->offerPort(nullptr);
        Serial::writeString("[usb] network device removed\n");
    }
    for (Device* k : c->devices) if (k && k->slot && k->parent == d->slot && k != d) forget(c, k);
    if (d->keyboard) {
        uint8_t none[8] = {};
        usbKeys(d->last, none); // let go of everything that was held
        Serial::writeString("[usb] keyboard removed\n");
    }
    if (d->extraEp) usbExtraKeys(d->extra, 0);
    command(c, CMD_DISABLE_SLOT, d->slot);
    c->contexts[2 * d->slot] = 0;
    d->slot = 0;
    d->keyEp = d->mouseEp = d->extraEp = 0;
}

// Keyboard and mouse; the receiver of a wireless set is both.
static void startInput(Controller* c, Device* d, const uint8_t* conf, uint32_t len) {
    uint32_t ids[5] = {}, packet[5] = {}, interval[5] = {}, most = 0; // from 2 on: other input, that may have the keys for loudness
    uint16_t number[5] = {}, about[5] = {}, words = 0;
    int others = 2;
    const uint8_t* face = nullptr;
    for (uint32_t i = 0; i + 2 <= len && conf[i] >= 2 && i + conf[i] <= len; i += conf[i]) {
        const uint8_t* p = conf + i;
        // Interfaces that offer the simple reports of the boot protocol: 1 keyboard, 2 mouse.
        if (p[1] == 4 && p[0] >= 9) { face = p[5] == 3 && p[3] == 0 ? p : nullptr; words = 0; }
        if (p[1] == 0x21 && p[0] >= 9 && p[6] == 0x22) words = usb16(p + 7);
        if (p[1] != 5 || p[0] < 7 || !face || !(p[2] & 0x80) || (p[3] & 3) != 3 || !(p[2] & 15)) continue;
        int k = face[6] == 1 && (face[7] == 1 || face[7] == 2) ? face[7] - 1 : others < 5 ? others++ : 4;
        uint32_t every = p[6] ? p[6] : 1;
        if (!ids[k]) {
            number[k] = face[2]; about[k] = words;
            ids[k] = (p[2] & 15u) * 2 + 1;
            packet[k] = (p[4] | p[5] << 8) & 0x7FF;
            if (d->speed >= SPEED_HIGH) interval[k] = every > 16 ? 15 : every - 1;
            else for (interval[k] = 3; interval[k] < 10 && (2u << (interval[k] - 3)) <= every; interval[k]++) {}
        }
        face = nullptr;
    }
    for (int k = 0; k < 2; k++) if (ids[k]) {
        if (request(c, d, 0x21, 0x0B, 0, number[k], 0) < 0) { ids[k] = 0; continue; } // boot protocol
        if (!k) request(c, d, 0x21, 0x0A, 0, number[k], 0);     // report only changes; optional
        if (ids[k] > most) most = ids[k];
    }
    int extra = 0;
    for (int k = 2; k < 5 && !extra; k++) if (ids[k] && about[k] && about[k] <= 1024 && packet[k]) {
        const int got = request(c, d, 0x81, 6, 0x2200, number[k], about[k]); // what its reports mean
        if (got <= 0 || !hidRead(d->extra, d->buffer(), static_cast<size_t>(got))) continue;
        request(c, d, 0x21, 0x0A, 0, number[k], 0);
        extra = k;
        if (ids[k] > most) most = ids[k];
    }
    if (!most) return;
    for (;; extra = 0) { // without the extra keys if the controller does not want them
        if (!extra) most = ids[0] > ids[1] ? ids[0] : ids[1];
        if (!most) return;
        clearInput(c, d, 1u | (ids[0] ? 1u << ids[0] : 0) | (ids[1] ? 1u << ids[1] : 0) | (extra ? 1u << ids[extra] : 0));
        slotContext(c, d, most);
        if (ids[0]) { d->keys.init(reinterpret_cast<Trb*>(d->page[0] + 3072)); endpointContext(c, d, ids[0], 7, packet[0], interval[0], d->keys); }
        if (ids[1]) { d->moves.init(reinterpret_cast<Trb*>(d->page[1] + 4096)); endpointContext(c, d, ids[1], 7, packet[1], interval[1], d->moves); }
        if (extra) { d->extras.init(reinterpret_cast<Trb*>(d->page[1] + 6144)); endpointContext(c, d, ids[extra], 7, packet[extra], interval[extra], d->extras); }
        if (command(c, CMD_CONFIGURE, d->slot, low(d->page[1])) == CC_SUCCESS) break;
        if (!extra) return;
    }
    memset(d->last, 0, 8);
    if (extra) {
        d->extraEp = static_cast<uint8_t>(ids[extra]);
        d->extraPacket = static_cast<uint8_t>(packet[extra] > 64 ? 64 : packet[extra]);
        askExtra(c, d);
        Serial::writeString("[usb] keys for loudness ready\n");
    }
    if (ids[0]) {
        d->keyboard = true;
        d->keyEp = static_cast<uint8_t>(ids[0]);
        d->keyFace = static_cast<uint8_t>(number[0]);
        d->lights = 0xFF;
        askReport(c, d);
        Serial::writeString("[usb] keyboard ready\n");
        deskSay("Keyboard connected");
    }
    if (ids[1]) {
        d->mouse = true;
        d->mouseEp = static_cast<uint8_t>(ids[1]);
        askMouse(c, d);
        Serial::writeString("[usb] mouse ready\n");
        deskSay("Mouse connected");
    }
}

// ---------------------------------------------------------------------------
// Network devices: phones that share their connection, and Ethernet adapters
// ---------------------------------------------------------------------------
struct NetPlan {
    UsbNetKind kind;
    uint8_t configuration, control, data, alternate, in, out;
    uint32_t inPacket, outPacket;
};
// Looks for a network function in a configuration.
static NetPlan findNet(const uint8_t* conf, uint32_t len) {
    NetPlan p = {};
    const uint8_t* face = nullptr;
    for (uint32_t i = 0; i + 2 <= len && conf[i] >= 2 && i + conf[i] <= len; i += conf[i]) {
        const uint8_t* x = conf + i;
        if (x[1] == 4 && x[0] >= 9) {
            if (p.in && p.out) break;
            uint8_t cls = x[5], sub = x[6], pro = x[7];
            UsbNetKind kind = cls == 2 && sub == 6 ? USBNET_ECM : cls == 2 && sub == 13 ? USBNET_NCM
                : (cls == 0xE0 && sub == 1 && pro == 3) || (cls == 2 && sub == 2 && pro == 0xFF) || (cls == 0xEF && sub == 4 && pro == 1) ? USBNET_RNDIS : USBNET_NONE;
            face = nullptr;
            p.in = p.out = 0;
            if (kind) { p.kind = kind; p.control = x[2]; }
            else if (cls == 10 && p.kind) { face = x; p.data = x[2]; p.alternate = x[3]; }
        } else if (x[1] == 5 && x[0] >= 7 && face && (x[3] & 3) == 2) {
            uint8_t target = static_cast<uint8_t>((x[2] & 15) * 2 + (x[2] >> 7));
            if (x[2] & 0x80) { p.in = target; p.inPacket = usb16(x + 4) & 0x7FF; }
            else { p.out = target; p.outPacket = usb16(x + 4) & 0x7FF; }
        }
    }
    if (!p.in || !p.out || !p.outPacket || !p.inPacket) p.kind = USBNET_NONE;
    p.configuration = conf[5];
    return p;
}

// One question and its answer in RNDIS. The answer is left in d->buffer().
static bool rndisAsk(Controller* c, Device* d, uint8_t face, uint32_t type, uint32_t oid, const uint32_t* value, uint32_t count) {
    static uint32_t number = 0;
    uint8_t* b = d->buffer();
    memset(b, 0, 64);
    uint32_t len = type == 2 ? 24 : 28 + 4 * count;
    put32(b, type); put32(b + 4, len); put32(b + 8, ++number);
    if (type == 2) { put32(b + 12, 1); put32(b + 20, NET_SIZE); }
    else {
        put32(b + 12, oid); put32(b + 16, 4 * count); put32(b + 20, 20);
        for (uint32_t i = 0; i < count; i++) put32(b + 28 + 4 * i, value[i]);
    }
    if (request(c, d, 0x21, 0, 0, face, static_cast<uint16_t>(len)) < 0) return false;
    for (int i = 0; i < 40; i++) {
        sleepMs(10);
        memset(b, 0, 64);
        if (request(c, d, 0xA1, 1, 0, face, 1024) < 0) continue;
        if (usb32(b) == (type | 0x80000000u) && usb32(b + 8) == number) return usb32(b + 12) == 0;
    }
    return false;
}

static void netReceive(UsbNet& n, uint32_t index) {
    n.receive.push(low(n.buffers + index * NET_SIZE), 0, NET_SIZE, TRB_NORMAL << 10 | 1 << 5 | 1 << 2);
    ring(n.c, n.d->slot, n.in);
}
static bool netSend(void*, const uint8_t* frame, uint32_t len) {
    UsbNet& n = g_usbNet;
    if (!n.d || n.broken || len > 1514) return false;
    for (uint32_t t = timerMillis(); n.sent - n.done >= NET_BUFFERS; usbPoll()) if (timerMillis() - t > 5) return false;
    uint8_t* to = n.buffers + NET_BUFFERS * NET_SIZE + (n.sent % NET_BUFFERS) * NET_SEND;
    uint32_t size = usbWrap(n.kind, n.ncm, n.sequence++, n.packet, to, frame, len);
    n.send.push(low(to), 0, size, TRB_NORMAL << 10 | 1 << 5);
    if (size % n.packet == 0) n.send.push(low(to), 0, 0, TRB_NORMAL << 10); // ends the transfer
    n.sent++;
    ring(n.c, n.d->slot, n.out);
    return true;
}
static uint32_t netTake(void*, uint8_t* frame, uint32_t cap) {
    UsbNet& n = g_usbNet;
    usbPoll();
    while (n.d && n.taken != n.arrived) {
        uint32_t i = n.taken % NET_BUFFERS, len = usbUnwrap(n.kind, n.buffers + i * NET_SIZE, n.size[i], &n.at, &n.table, frame, cap);
        if (len) return len;
        n.at = n.table = 0;
        n.taken++;
        netReceive(n, i);
    }
    return 0;
}

static void startNet(Controller* c, Device* d, const NetPlan& p) {
    UsbNet& n = g_usbNet;
    if (n.d) return;
    // A buffer may not cross a 64 KiB boundary, so each lies on its own size.
    if (!g_netMemory) {
        uint8_t* raw = static_cast<uint8_t*>(kmalloc((NET_BUFFERS + 1) * NET_SIZE + NET_BUFFERS * NET_SEND + 4096));
        if (!raw) return;
        g_netMemory = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(raw) + NET_SIZE - 1) & ~static_cast<uintptr_t>(NET_SIZE - 1));
    }
    memset(&n, 0, sizeof(n));
    n.c = c; n.kind = p.kind; n.in = p.in; n.out = p.out; n.packet = p.outPacket;
    n.ncm = {4, 0, 4};
    n.buffers = g_netMemory;
    memcpy(n.port.mac, getSpoofProfile().mac, 6);
    uint8_t* b = d->buffer();
    if (p.kind == USBNET_RNDIS) {
        uint32_t none[5] = {}, filter = 0x2D; // to us, multicast, broadcast, and to the made-up address
        if (!rndisAsk(c, d, p.control, 2, 0, nullptr, 0)) { Serial::writeString("[usb] the phone did not start its network\n"); return; }
        // Its own proposal for our address, which phones make up themselves.
        if (rndisAsk(c, d, p.control, 4, 0x01010101, none, 5) && usb32(b + 16) == 6 && usb32(b + 20) <= 64 && !(b[8 + usb32(b + 20)] & 1)) memcpy(n.port.mac, b + 8 + usb32(b + 20), 6);
        if (!rndisAsk(c, d, p.control, 5, 0x0001010E, &filter, 1)) { Serial::writeString("[usb] the phone refused to pass traffic\n"); return; }
    } else {
        if (p.kind == USBNET_NCM && request(c, d, 0xA1, 0x80, 0, p.control, 28) >= 0) {
            uint32_t divisor = usb16(b + 20), remainder = usb16(b + 22), alignment = usb16(b + 24);
            if (divisor && divisor <= 64) { n.ncm.divisor = divisor; n.ncm.remainder = remainder % divisor; }
            if (alignment >= 4 && alignment <= 64) n.ncm.alignment = alignment;
            put32(b, NET_SIZE);
            request(c, d, 0x21, 0x86, 0, p.control, 4);
        }
        if (p.alternate && request(c, d, 0x01, 0x0B, p.alternate, p.data, 0) < 0) return;
        request(c, d, 0x21, 0x43, 0x1F, p.control, 0); // everything: our address is not the one built in
    }
    n.receive.init(reinterpret_cast<Trb*>(n.buffers + NET_BUFFERS * (NET_SIZE + NET_SEND)));
    n.send.init(n.receive.trb + RING);
    clearInput(c, d, 1u | 1u << p.in | 1u << p.out);
    slotContext(c, d, p.in > p.out ? p.in : p.out);
    endpointContext(c, d, p.in, 6, p.inPacket, 0, n.receive);
    endpointContext(c, d, p.out, 2, p.outPacket, 0, n.send);
    if (command(c, CMD_CONFIGURE, d->slot, low(d->page[1])) != CC_SUCCESS) return;
    n.d = d;
    for (uint32_t i = 0; i < NET_BUFFERS; i++) netReceive(n, i);
    n.port.send = netSend;
    n.port.receive = netTake;
    n.port.name = p.kind == USBNET_RNDIS ? "phone" : p.kind == USBNET_NCM ? "phone or adapter" : "adapter";
    Serial::writeString("[usb] network device ready\n");
    g_net->offerPort(&n.port);
}

static uint8_t* blueRoom(int pipe, uint32_t i) { return g_blue.room + (pipe ? 8192 + i * 512 : 4096 + i * 64); }
static void blueAsk(int pipe, uint32_t i) {
    auto& p = g_blue.in[pipe];
    p.ring.push(low(blueRoom(pipe, i)), 0, p.packet, TRB_NORMAL << 10 | 1 << 5 | 1 << 2);
    ring(g_blue.c, g_blue.d->slot, p.target);
}
static bool blueCommand(const uint8_t* d, uint32_t n) {
    UsbBluetooth& b = g_blue;
    if (!b.d || b.broken || !n || n > sizeof(b.box) || b.boxLen) return false;
    memcpy(b.box, d, n);
    b.boxGood = false;
    b.boxLen = n;
    for (uint32_t t = timerMillis(); b.boxLen && b.d;) { if (timerMillis() - t > 5000) { b.boxLen = 0; return false; } cpuRelax(); }
    return b.boxGood;
}
static bool blueWrite(const uint8_t* d, uint32_t n) {
    UsbBluetooth& b = g_blue;
    if (n > BT_SEND) return false;
    for (uint32_t t = timerMillis(); b.d && !b.broken && b.sent - b.done >= BT_SENDS;) { usbPoll(); if (timerMillis() - t > 2000) return false; cpuRelax(); }
    if (!b.d || b.broken) return false;
    uint8_t* to = b.room + 16384 + b.sent++ % BT_SENDS * BT_SEND;
    memcpy(to, d, n);
    b.send.push(low(to), 0, n, TRB_NORMAL << 10 | 1 << 5);
    ring(b.c, b.d->slot, b.out);
    return true;
}
static int blueRead(int pipe, uint8_t* to, int cap) {
    UsbBluetooth& b = g_blue;
    usbPoll();
    if (!b.d || b.broken) return -1;
    auto& p = b.in[pipe];
    while (p.taken != p.arrived) {
        const uint32_t i = p.taken++ % BT_PIECES, n = p.size[i] < static_cast<uint32_t>(cap) ? p.size[i] : static_cast<uint32_t>(cap);
        memcpy(to, blueRoom(pipe, i), n);
        blueAsk(pipe, i);
        if (n) return static_cast<int>(n);
    }
    return 0;
}
static void blueBox() { // the task of USB passes a command on
    UsbBluetooth& b = g_blue;
    const uint32_t n = b.boxLen;
    if (!n || !b.d) return;
    memcpy(b.d->buffer(), b.box, n);
    const bool good = request(b.c, b.d, 0x20, 0, 0, 0, static_cast<uint16_t>(n)) >= 0;
    b.boxGood = good;
    b.boxLen = 0;
}
static bool startBluetooth(Controller* c, Device* d, const uint8_t* conf, uint32_t len) {
    UsbBluetooth& b = g_blue;
    if (b.d) return false;
    uint32_t ids[3] = {}, packet[3] = {}, every = 1; // events, data from it, data to it
    bool ours = false;
    for (uint32_t i = 0; i + 2 <= len && conf[i] >= 2 && i + conf[i] <= len; i += conf[i]) {
        const uint8_t* p = conf + i;
        if (p[1] == 4 && p[0] >= 9) { if (ids[0] && ids[1] && ids[2]) break; ours = p[5] == 0xE0 && p[6] == 1 && p[7] == 1 && !p[3]; }
        if (!ours || p[1] != 5 || p[0] < 7 || !(p[2] & 15)) continue;
        const bool in = p[2] & 0x80;
        const int k = (p[3] & 3) == 3 && in ? 0 : (p[3] & 3) == 2 ? in ? 1 : 2 : -1;
        if (k < 0 || ids[k]) continue;
        ids[k] = (p[2] & 15u) * 2 + (in ? 1 : 0);
        packet[k] = usb16(p + 4) & 0x7FF;
        if (!k) every = p[6] ? p[6] : 1;
    }
    if (!ids[0] || !ids[1] || !ids[2] || !packet[0] || packet[0] > 64 || !packet[1] || packet[1] > 512 || !packet[2]) return false;
    uint32_t interval = 3;
    if (d->speed >= SPEED_HIGH) interval = every > 16 ? 15 : every - 1; else for (; interval < 10 && (2u << (interval - 3)) <= every; interval++) {}
    uint8_t* room = b.room ? b.room : pages(6);
    if (!room) return false;
    memset(static_cast<void*>(&b), 0, sizeof(b));
    b.c = c; b.room = room;
    uint32_t most = 0;
    for (int k = 0; k < 3; k++) { if (ids[k] > most) most = ids[k]; (k < 2 ? b.in[k].ring : b.send).init(reinterpret_cast<Trb*>(room + k * 1024)); }
    clearInput(c, d, 1u | 1u << ids[0] | 1u << ids[1] | 1u << ids[2]);
    slotContext(c, d, most);
    endpointContext(c, d, ids[0], 7, packet[0], interval, b.in[0].ring);
    endpointContext(c, d, ids[1], 6, packet[1], 0, b.in[1].ring);
    endpointContext(c, d, ids[2], 2, packet[2], 0, b.send);
    if (command(c, CMD_CONFIGURE, d->slot, low(d->page[1])) != CC_SUCCESS) return false;
    b.d = d;
    b.out = static_cast<uint8_t>(ids[2]);
    for (int k = 0; k < 2; k++) { b.in[k].target = static_cast<uint8_t>(ids[k]); b.in[k].packet = static_cast<uint16_t>(packet[k]); for (uint32_t i = 0; i < BT_PIECES; i++) blueAsk(k, i); }
    b.radio = {blueCommand, blueWrite, blueRead, d->vendor, d->product};
    btOffer(&b.radio);
    return true;
}

static void startHub(Controller* c, Device* d) {
    if (request(c, d, 0xA0, 6, 0x2900, 0, 9) < 0) return;
    uint8_t ports = d->buffer()[2], delay = d->buffer()[5];
    uint32_t think = (d->buffer()[3] >> 5) & 3;
    d->ports = ports > 15 ? 15 : ports;
    clearInput(c, d, 1);
    slotContext(c, d, 1);
    if (d->speed == SPEED_HIGH) inputContext(c, d, 1)[2] |= think << 16;
    if (command(c, CMD_CONFIGURE, d->slot, low(d->page[1])) != CC_SUCCESS) { d->ports = 0; return; }
    for (uint16_t p = 1; p <= d->ports; p++) request(c, d, 0x23, 3, 8, p, 0); // power
    sleepMs(delay * 2u + 100);
}

// A device was reset and answers at address 0. Give it a slot and see what it is.
// ---------------------------------------------------------------------------
// Disks
// ---------------------------------------------------------------------------
static bool diskAt(const Device* d) { for (const UsbDisk& k : g_disks) if (k.d == d) return true; return false; }
static bool diskPass(UsbDisk& k, bool in, uint8_t* at, uint32_t len, uint32_t ms) { // one piece of data over the wire
    if (!k.d || k.broken) return false;
    k.code = 0;
    k.wait = (in ? k.from : k.to).push(low(at), 0, len, TRB_NORMAL << 10 | 1 << 5 | (in ? 1 << 2 : 0));
    ring(k.c, k.d->slot, in ? k.in : k.out);
    for (uint32_t t = timerMillis(); k.wait && timerMillis() - t < ms;) { usbPoll(); if (k.wait) cpuRelax(); }
    if (k.code == CC_SUCCESS || k.code == CC_SHORT) return true;
    k.broken = true;                        // the task of the driver starts it afresh
    return false;
}
static bool diskDo(UsbDisk& k, const uint8_t* command, uint8_t size, uint32_t len, bool in, uint32_t ms = 20000) { // a SCSI command; data in k.room
    uint8_t *cbw = k.room + 65536, *csw = cbw + 64;
    memset(cbw, 0, 128);
    put32(cbw, 0x43425355); put32(cbw + 4, ++k.tag); put32(cbw + 8, len);
    cbw[12] = in ? 0x80 : 0; cbw[14] = size;
    memcpy(cbw + 15, command, size);
    if (!diskPass(k, false, cbw, 31, 5000) || (len && !diskPass(k, in, k.room, len, ms)) || !diskPass(k, true, csw, 13, ms)) return false;
    if (usb32(csw) != 0x53425355 || usb32(csw + 4) != k.tag || csw[12] > 1) { k.broken = true; return false; }
    return csw[12] == 0;
}
static bool diskReady(UsbDisk& k) { // asks what it is, the first time somebody wants to know
    if (k.asked) return k.blocks != 0;
    k.asked = true;
    static const uint8_t WHO[6] = {0x12, 0, 0, 0, 36, 0}, WHY[6] = {3, 0, 0, 0, 18, 0}, READY[6] = {}, SIZE[10] = {0x25};
    if (!diskDo(k, WHO, 6, 36, true) || k.room[0] & 31) return false; // only disks
    uint32_t m = 0;
    for (int i = 8; i < 32; i++) { char c = static_cast<char>(k.room[i]); if (c < ' ' || c > '~') c = ' '; if (c == ' ' && (!m || k.model[m - 1] == ' ')) continue; k.model[m++] = c; }
    while (m && k.model[m - 1] == ' ') m--;
    k.model[m] = '\0';
    for (int i = 0; i < 20 && !diskDo(k, READY, 6, 0, true); i++) { if (k.broken) return false; diskDo(k, WHY, 6, 18, true); sleepMs(150); }
    if (!diskDo(k, SIZE, 10, 8, true)) return false;
    auto big = [&](int i) { return static_cast<uint32_t>(k.room[i]) << 24 | static_cast<uint32_t>(k.room[i + 1]) << 16 | static_cast<uint32_t>(k.room[i + 2]) << 8 | k.room[i + 3]; };
    k.blocks = big(0) == 0xFFFFFFFF ? 0 : big(0) + 1; // more than 2 TiB: not for us
    k.blockSize = big(4);
    return k.blocks != 0;
}
static bool diskMove(Drive& d, uint64_t lba, uint32_t count, bool write) {
    const uint8_t c[10] = {static_cast<uint8_t>(write ? 0x2A : 0x28), 0, static_cast<uint8_t>(lba >> 24), static_cast<uint8_t>(lba >> 16), static_cast<uint8_t>(lba >> 8), static_cast<uint8_t>(lba), 0, static_cast<uint8_t>(count >> 8), static_cast<uint8_t>(count), 0};
    return diskDo(g_disks[d.unit], c, 10, count * 512, !write, 60000);
}
static bool diskFlush(Drive& d) { static const uint8_t SYNC[10] = {0x35}; UsbDisk& k = g_disks[d.unit]; diskDo(k, SYNC, 10, 0, true, 60000); return !k.broken && k.d; } // some do not know the command
int usbDisks(Drive* list, int most) {
    int n = 0;
    for (int i = 0; i < 4 && n < most; i++) {
        UsbDisk& k = g_disks[i];
        if (!k.d || k.broken || !diskReady(k)) continue;
        Drive& d = list[n++];
        memset(&d, 0, sizeof(d));
        formatText(d.name, sizeof(d.name), "usb%d", i);
        copyText(d.model, sizeof(d.model), k.model[0] ? k.model : "USB disk");
        d.sectorSize = k.blockSize;
        d.sectors = static_cast<uint64_t>(k.blocks) * (k.blockSize / 512);
        d.usb = true; d.unit = i; d.move = diskMove; d.flush = diskFlush; d.room = k.room;
    }
    return n;
}
uint32_t usbDiskNumber(int unit) { const UsbDisk& k = g_disks[unit]; return k.d && !k.broken ? k.number : 0; }
static bool startDisk(Controller* c, Device* d, const uint8_t* conf, uint32_t len) {
    uint8_t in = 0, out = 0;
    uint32_t inPacket = 0, outPacket = 0;
    bool here = false;
    for (uint32_t i = 0; i + 2 <= len && conf[i] >= 2 && i + conf[i] <= len; i += conf[i]) {
        const uint8_t* x = conf + i;
        if (x[1] == 4 && x[0] >= 9) { if (in && out) break; here = x[5] == 8 && x[6] == 6 && x[7] == 0x50 && !x[3]; in = out = 0; }
        else if (here && x[1] == 5 && x[0] >= 7 && (x[3] & 3) == 2) {
            const uint8_t target = static_cast<uint8_t>((x[2] & 15) * 2 + (x[2] >> 7));
            if (x[2] & 0x80) { in = target; inPacket = usb16(x + 4) & 0x7FF; } else { out = target; outPacket = usb16(x + 4) & 0x7FF; }
        }
    }
    if (!in || !out || !inPacket || !outPacket) return false;
    UsbDisk* k = nullptr;
    for (UsbDisk& q : g_disks) if (!k && !q.d) k = &q;
    if (!k) return false;
    uint8_t* room = k->room;
    if (!room) { // on a 64 KiB boundary: no transfer may cross one
        uint8_t* raw = static_cast<uint8_t*>(kmalloc(3 * 65536));
        if (!raw) return false;
        room = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(raw) + 65535) & ~static_cast<uintptr_t>(65535));
    }
    memset(k, 0, sizeof(*k));
    static uint32_t count = 0;
    k->number = ++count;
    k->room = room; k->c = c; k->in = in; k->out = out;
    k->from.init(reinterpret_cast<Trb*>(room + 65536 + 1024));
    k->to.init(k->from.trb + RING);
    clearInput(c, d, 1u | 1u << in | 1u << out);
    slotContext(c, d, in > out ? in : out);
    endpointContext(c, d, in, 6, inPacket, 0, k->from);
    endpointContext(c, d, out, 2, outPacket, 0, k->to);
    if (command(c, CMD_CONFIGURE, d->slot, low(d->page[1])) != CC_SUCCESS) return false;
    k->d = d;
    Serial::writeString("[usb] disk ready\n");
    return true;
}

static bool attach(Controller* c, uint8_t rootPort, uint8_t speed, Device* hub, uint8_t hubPort) {
    if (command(c, CMD_ENABLE_SLOT, 0) != CC_SUCCESS || !c->resultSlot) return false;
    uint8_t slot = static_cast<uint8_t>(c->resultSlot);
    Device* d = nullptr;
    for (Device*& k : c->devices) if (!d && k && !k->slot) d = k;
    for (Device*& k : c->devices) if (!d && !k) {
        k = static_cast<Device*>(kmalloc(sizeof(Device)));
        if (!k) break;
        memset(k, 0, sizeof(Device));
        k->page[0] = pages(3);
        if (!k->page[0]) { kfree(k); k = nullptr; break; }
        k->page[1] = k->page[0] + 4096;
        d = k;
    }
    if (!d) { command(c, CMD_DISABLE_SLOT, slot); return false; }
    uint8_t* memory = d->page[0];
    memset(d, 0, sizeof(Device));
    memset(memory, 0, 12288);
    d->page[0] = memory;
    d->page[1] = memory + 4096;
    d->slot = slot;
    d->rootPort = rootPort;
    d->speed = speed;
    if (hub) {
        d->depth = static_cast<uint8_t>(hub->depth + 1);
        d->parent = hub->slot;
        d->parentPort = hubPort;
        d->route = hub->route | static_cast<uint32_t>(hubPort) << (4 * hub->depth);
        if (speed < SPEED_HIGH) {
            if (hub->speed == SPEED_HIGH) { d->ttSlot = hub->slot; d->ttPort = hubPort; }
            else { d->ttSlot = hub->ttSlot; d->ttPort = hub->ttPort; }
        }
    }
    d->packet0 = speed == SPEED_HIGH ? 64 : speed >= SPEED_SUPER ? 512 : 8;
    d->control.init(reinterpret_cast<Trb*>(d->page[0] + 2048));
    c->contexts[2 * slot] = low(d->page[0]);
    c->contexts[2 * slot + 1] = 0;
    clearInput(c, d, 3);
    slotContext(c, d, 1);
    endpointContext(c, d, 1, 4, d->packet0, 0, d->control);
    if (command(c, CMD_ADDRESS, slot, low(d->page[1])) != CC_SUCCESS) { forget(c, d); return false; }
    sleepMs(10);
    const uint8_t* b = d->buffer();
    if (request(c, d, 0x80, 6, 0x0100, 0, 8) < 0) { forget(c, d); return false; }
    if (speed == SPEED_FULL && b[7] != d->packet0 && (b[7] == 16 || b[7] == 32 || b[7] == 64)) {
        d->packet0 = b[7];
        clearInput(c, d, 2);
        endpointContext(c, d, 1, 4, d->packet0, 0, d->control);
        command(c, CMD_EVALUATE, slot, low(d->page[1]));
    }
    if (request(c, d, 0x80, 6, 0x0100, 0, 18) < 0) { forget(c, d); return false; }
    d->cls = b[4];
    d->vendor = static_cast<uint16_t>(b[8] | b[9] << 8);
    d->product = static_cast<uint16_t>(b[10] | b[11] << 8);
    uint8_t choices = b[17];
    static uint8_t conf[1024]; // later requests reuse the buffer; only the USB task comes here
    auto readConfiguration = [&](uint8_t index) -> uint32_t {
        if (request(c, d, 0x80, 6, static_cast<uint16_t>(0x0200 | index), 0, 9) < 0) return 0;
        uint32_t size = usb16(b + 2);
        if (size > 1024) size = 1024;
        if (request(c, d, 0x80, 6, static_cast<uint16_t>(0x0200 | index), 0, static_cast<uint16_t>(size)) < 0) return 0;
        memcpy(conf, b, size);
        return size;
    };
    // Adapters often speak the common language only in their second configuration.
    NetPlan net = {};
    if (d->cls != 9 && d->cls != 8) for (uint8_t i = 0; i < choices && i < 4; i++) {
        uint32_t size = readConfiguration(i);
        NetPlan p = size ? findNet(conf, size) : NetPlan{};
        if (p.kind > net.kind) net = p;
    }
    uint32_t total = readConfiguration(0);
    if (!total) return true;
    if (!d->cls) for (uint32_t i = 0; i + 9 <= total && conf[i] >= 2; i += conf[i]) if (conf[i + 1] == 4) { d->cls = conf[i + 5]; break; }
    if (request(c, d, 0x00, 9, net.kind ? net.configuration : conf[5], 0, 0) < 0) return true;
    if (net.kind) { startNet(c, d, net); return true; }
    if (d->cls == 9) { if (d->depth < 5 && speed <= SPEED_HIGH) startHub(c, d); }
    else if (!startBluetooth(c, d, conf, total) && (d->cls != 8 || !startDisk(c, d, conf, total))) { startSound(c, d, conf, total); startInput(c, d, conf, total); } // headsets have keys, too
    return true;
}

static void watchHub(Controller* c, Device* d) {
    for (uint8_t p = 1; p <= d->ports && d->slot; p++) {
        if (request(c, d, 0xA3, 0, 0, p, 4) < 0) continue;
        uint32_t status = d->buffer()[0] | static_cast<uint32_t>(d->buffer()[1]) << 8, changed = d->buffer()[2];
        bool there = status & 1, known = d->hubUp >> p & 1;
        if (changed & 1) request(c, d, 0x23, 1, 16, p, 0);
        if (known && (!there || (changed & 1))) {
            for (Device* k : c->devices) if (k && k->slot && k->parent == d->slot && k->parentPort == p) forget(c, k);
            d->hubUp &= ~(1u << p);
            known = false;
        }
        if (!there || known) continue;
        d->hubUp |= 1u << p;
        sleepMs(100);
        request(c, d, 0x23, 3, 4, p, 0); // reset
        for (int i = 0; i < 20; i++) { sleepMs(20); if (request(c, d, 0xA3, 0, 0, p, 4) < 0) break; if (d->buffer()[2] & 0x10) break; }
        status = d->buffer()[0] | static_cast<uint32_t>(d->buffer()[1]) << 8;
        request(c, d, 0x23, 1, 20, p, 0);
        if (!(status & 2)) continue;
        sleepMs(20);
        attach(c, d->rootPort, status & 0x200 ? SPEED_LOW : status & 0x400 ? SPEED_HIGH : SPEED_FULL, d, p);
    }
}

static const uint32_t PORT_KEEP = 0x0E00C3E0; // bits that keep their value when written back
static void watchPorts(Controller* c) {
    for (uint32_t p = 1; p <= c->ports && p < 32; p++) {
        uintptr_t reg = c->op + 0x400 + 0x10 * (p - 1);
        uint32_t s = read32(reg);
        bool there = s & 1, known = c->handled >> p & 1;
        if (s & 1u << 17) write32(reg, (s & PORT_KEEP) | 1u << 17);
        if (known && (!there || (s & 1u << 17))) {
            for (Device* d : c->devices) if (d && d->slot && d->rootPort == p && !d->parent) forget(c, d);
            c->handled &= ~(1u << p);
            known = false;
        }
        if (!there || known) continue;
        c->handled |= 1u << p;
        sleepMs(100); // let the plug settle
        s = read32(reg);
        if (!(s & 2)) { // USB 2: a reset enables the port
            write32(reg, (s & PORT_KEEP) | 1u << 4);
            if (!waitBits(reg, 1u << 21, 1u << 21, 500)) continue;
            write32(reg, (read32(reg) & PORT_KEEP) | 1u << 21);
            sleepMs(20);
            s = read32(reg);
        }
        if (!(s & 2)) continue;
        uint8_t speed = s >> 10 & 15;
        for (int i = 0; i < 2; i++) if (attach(c, static_cast<uint8_t>(p), speed, nullptr, 0)) break;
    }
}

// ---------------------------------------------------------------------------
// Controllers
// ---------------------------------------------------------------------------
static Controller* open(uint8_t bus, uint8_t dev, uint8_t fn) {
    uint32_t bar = Pci::readConfig32(bus, dev, fn, 0x10), high = (bar & 6) == 4 ? Pci::readConfig32(bus, dev, fn, 0x14) : 0;
    uintptr_t base = mapDevice(static_cast<uint64_t>(high) << 32 | (bar & ~15u), 0x10000);
    if (!base || (bar & 1)) return nullptr;
    Pci::writeConfig16(bus, dev, fn, 4, Pci::readConfig16(bus, dev, fn, 4) | 6 | 1 << 10); // memory, bus master, no INTx
    uint32_t caps = read32(base), params1 = read32(base + 4), params2 = read32(base + 8), hcc = read32(base + 0x10);
    if (caps == 0xFFFFFFFF) return nullptr;
    // Ask the firmware to let go of it.
    for (uintptr_t x = hcc >> 16 ? base + (hcc >> 16) * 4 : 0; x;) {
        uint32_t v = read32(x);
        if ((v & 0xFF) == 1) {
            write32(x, v | 1u << 24);
            waitBits(x, 1u << 16, 0, 1000);
            write32(x + 4, (read32(x + 4) & ~0xE01Fu) | 0xE0000000u); // and to stop its interrupts
            break;
        }
        x = v >> 8 & 0xFF ? x + (v >> 8 & 0xFF) * 4 : 0;
    }
    Controller* c = static_cast<Controller*>(kmalloc(sizeof(Controller)));
    if (!c) return nullptr;
    memset(c, 0, sizeof(Controller));
    c->bus = bus; c->device = dev; c->function = fn;
    c->op = base + (caps & 0xFF);
    c->doorbells = base + (read32(base + 0x14) & ~3u);
    c->runtime = base + (read32(base + 0x18) & ~31u);
    c->contextSize = hcc & 4 ? 64 : 32;
    c->slots = params1 & 0xFF;
    c->ports = params1 >> 24;
    write32(c->op, read32(c->op) & ~1u);
    bool ok = waitBits(c->op + 4, 1, 1, 200);
    write32(c->op, 2); // reset
    sleepMs(2);
    ok = waitBits(c->op, 2, 0, 1000) && waitBits(c->op + 4, 1u << 11, 0, 1000) && ok;
    uint32_t scratch = (params2 >> 21 & 31) << 5 | params2 >> 27;
    uint8_t* m = ok ? pages(3 + scratch) : nullptr; // contexts and command ring, events, scratchpad list, scratchpads
    if (!m) { kfree(c); return nullptr; }
    c->contexts = reinterpret_cast<uint32_t*>(m);
    c->commands.init(reinterpret_cast<Trb*>(m + 2048));
    uint32_t* segment = reinterpret_cast<uint32_t*>(m + 3072);
    c->events = reinterpret_cast<Trb*>(m + 4096);
    c->eventCycle = 1;
    segment[0] = low(c->events);
    segment[2] = EVENTS;
    uint32_t* list = reinterpret_cast<uint32_t*>(m + 8192);
    for (uint32_t i = 0; i < scratch && i < 512; i++) list[2 * i] = low(m + 4096 * (3 + i));
    if (scratch) c->contexts[0] = low(list);
    write32(c->op + 0x38, c->slots);
    write64(c->op + 0x30, low(m));
    write64(c->op + 0x18, low(c->commands.trb) | 1);
    write32(c->runtime + 0x28, 1);
    write64(c->runtime + 0x38, low(c->events) | 8);
    write64(c->runtime + 0x30, low(segment));
    write32(c->op, 1);
    if (!waitBits(c->op + 4, 1, 0, 200)) { kfree(c); return nullptr; }
    if (hcc & 8) for (uint32_t p = 0; p < c->ports; p++) { uintptr_t r = c->op + 0x400 + 0x10 * p; write32(r, (read32(r) & PORT_KEEP) | 1u << 9); } // port power
    return c;
}

static void usbTask(void*) {
    for (uint32_t bus = 0; bus < 256; bus++) {
        for (uint32_t dev = 0; dev < 32; dev++) {
            uint8_t b = static_cast<uint8_t>(bus), d = static_cast<uint8_t>(dev);
            if (Pci::readConfig16(b, d, 0, 0) == 0xFFFF) continue;
            uint8_t functions = Pci::readConfig8(b, d, 0, 0x0E) & 0x80 ? 8 : 1;
            for (uint8_t f = 0; f < functions; f++) {
                if (Pci::readConfig16(b, d, f, 0) == 0xFFFF || Pci::readConfig32(b, d, f, 8) >> 8 != 0x0C0330 || g_controllerCount == MAX_CONTROLLERS) continue;
                Controller* c = open(b, d, f);
                Serial::writeString(c ? "[usb] xHCI controller started\n" : "[usb] an xHCI controller did not start\n");
                if (c) g_controllers[g_controllerCount++] = c;
            }
        }
        taskYield();
    }
    if (!g_controllerCount) return;
    sleepMs(100);
    for (;;) {
        for (int i = 0; i < g_controllerCount; i++) {
            Controller* c = g_controllers[i];
            watchPorts(c);
            for (Device* d : c->devices) if (d && d->slot && d->ports) watchHub(c, d);
        }
        if (g_usbNet.d && g_usbNet.broken) { // start it afresh
            Controller* c = g_usbNet.c;
            Device* d = g_usbNet.d;
            Device* hub = d->parent ? bySlot(c, d->parent) : nullptr;
            if (hub) hub->hubUp &= ~(1u << d->parentPort); else c->handled &= ~(1u << d->rootPort);
            forget(c, d);
            sleepMs(500);
        }
        if (g_blue.d && g_blue.broken) {
            Controller* c = g_blue.c;
            Device* d = g_blue.d;
            Device* hub = d->parent ? bySlot(c, d->parent) : nullptr;
            if (hub) hub->hubUp &= ~(1u << d->parentPort); else c->handled &= ~(1u << d->rootPort);
            forget(c, d);
            sleepMs(500);
        }
        for (UsbDisk& k : g_disks) if (k.d && k.broken) {
            Device* d = k.d;
            Device* hub = d->parent ? bySlot(k.c, d->parent) : nullptr;
            if (hub) hub->hubUp &= ~(1u << d->parentPort); else k.c->handled &= ~(1u << d->rootPort);
            forget(k.c, d);
        }
        for (int turn = 0; turn < 10; turn++) { // the lights follow the lock keys quickly
            for (int i = 0; i < g_controllerCount; i++) for (Device* d : g_controllers[i]->devices) {
                const uint8_t want = keyLights();
                if (!d || !d->slot || !d->keyboard || !d->keyEp || d->lights == want) continue;
                d->lights = want;       // one without lights refuses: asked once
                d->buffer()[0] = want & 2 ? 1 : 0;
                if (want & 4) d->buffer()[0] |= 2;
                request(g_controllers[i], d, 0x21, 0x09, 0x0200, d->keyFace, 1);
            }
            for (uint32_t t = timerMillis(); timerMillis() - t < 30; cpuRelax()) blueBox();
        }
    }
}
void usbStart() { taskStart(usbTask, nullptr, "usb", 32u << 10); }

int usbList() {
    static const char* const SPEEDS[] = {"?", "12M", "1.5M", "480M", "5G", "10G", "20G"};
    for (int i = 0; i < g_controllerCount; i++) {
        const Controller* c = g_controllers[i];
        out("  Controller %02x:%02x.%u with %u ports\n", c->bus, c->device, c->function, c->ports);
        for (const Device* d : c->devices) {
            if (!d || !d->slot) continue;
            const char* what = d == g_usbNet.d ? "network" : d == g_blue.d ? "Bluetooth" : d->keyboard ? d->mouse ? "keyboard and mouse" : "keyboard" : d->mouse ? "mouse" : d->cls == 9 ? "hub" : diskAt(d) ? "disk" : d->cls == 3 ? "input device" : d->cls == 8 ? "storage (no driver)" : d->cls == 0xE0 ? "wireless (no driver)" : "device (no driver)";
            out("    port %-2u %04x:%04x  %s, %sbit/s\n", d->parent ? d->parentPort : d->rootPort, d->vendor, d->product, what, SPEEDS[d->speed < 7 ? d->speed : 0]);
        }
    }
    if (!g_controllerCount) out("  no xHCI (USB 3) controller\n");
    return 0;
}
