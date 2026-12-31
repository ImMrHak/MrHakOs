// Sound: Intel HD Audio (nearly every PC since 2004) and AC'97 before it. The
// clock interrupt mixes all voices into a ring that the chip plays round and round,
// so sound goes on while programs are busy.
#include <heap.hpp>
#include <interrupts.hpp>
#include <io.hpp>
#include <memory.hpp>
#include <pci.hpp>
#include <desktop.hpp>
#include <task.hpp>
#include <sound.hpp>
#include <chime.hpp>
#include <string.hpp>
#include <text.hpp>

static void sleepMs(uint32_t ms) { for (uint32_t t = timerMillis(); timerMillis() - t < ms;) cpuRelax(); }
static const uint32_t RING = 8192, HOLD = 1u << 15; // moments of two times 16 bits: played by the chip; kept by a voice
struct Voice {
    int16_t* d;
    volatile uint32_t in, out;          // counted on and on
    uint32_t part;                      // between two moments, of 65536
    int rate, loud;
    volatile bool on;
};
int g_volume = 70;
bool g_mute = false;

static Voice* g_voices[16];
static int16_t* g_ring = nullptr;
static volatile uint32_t g_mixed = 0, g_played = 0; // moments since the start
static uint32_t g_lastAt = 0;
static uintptr_t g_stream = 0;          // HD Audio
static uint16_t g_port = 0;                         // AC'97
static char g_name[96] = "";

static uint32_t rd32(uintptr_t a) { return *reinterpret_cast<volatile uint32_t*>(a); }
static uint16_t rd16(uintptr_t a) { return *reinterpret_cast<volatile uint16_t*>(a); }
static uint8_t rd8(uintptr_t a) { return *reinterpret_cast<volatile uint8_t*>(a); }
static void wr32(uintptr_t a, uint32_t v) { *reinterpret_cast<volatile uint32_t*>(a) = v; }
static void wr16(uintptr_t a, uint16_t v) { *reinterpret_cast<volatile uint16_t*>(a) = v; }
static void wr8(uintptr_t a, uint8_t v) { *reinterpret_cast<volatile uint8_t*>(a) = v; }
static bool until(bool (*ok)(uintptr_t), uintptr_t a, uint32_t ms) { for (uint32_t t = timerMillis(); timerMillis() - t < ms;) { if (ok(a)) return true; asm volatile("pause"); } return ok(a); }

// Interrupts off for a moment, as the mixer runs in one.
struct Quiet {
    uintptr_t flags;
    Quiet() { asm volatile("pushf; pop %0; cli" : "=r"(flags) : : "memory"); }
    ~Quiet() { if (flags & 0x200) asm volatile("sti" : : : "memory"); }
};

// ---------------------------------------------------------------------------
// The mixer
// ---------------------------------------------------------------------------
static void mix(uint32_t n) {
    int all = g_mute ? 0 : g_volume * g_volume; // 0..10000: ears count in ratios
    for (uint32_t i = 0; i < n; i++) { int16_t* o = g_ring + (g_mixed + i) % RING * 2; o[0] = o[1] = 0; }
    for (Voice* v : g_voices) {
        if (!v || !v->on) continue;
        uint32_t step = (static_cast<uint32_t>(v->rate) << 13) / 6000; // of 65536, at 48000 moments a second
        int loud = v->loud * all / 10000;
        for (uint32_t i = 0; i < n; i++) {
            if (v->in - v->out < 2) break;
            const int16_t *a = v->d + v->out % HOLD * 2, *b = v->d + (v->out + 1) % HOLD * 2;
            int16_t* o = g_ring + (g_mixed + i) % RING * 2;
            int f = static_cast<int>(v->part >> 8);
            for (int k = 0; k < 2; k++) {
                int s = o[k] + ((a[k] * (256 - f) + b[k] * f) >> 8) * loud / 256;
                o[k] = static_cast<int16_t>(s > 32767 ? 32767 : s < -32768 ? -32768 : s);
            }
            v->part += step;
            uint32_t by = v->part >> 16, have = v->in - v->out - 1;
            v->part &= 0xFFFF;
            v->out = v->out + (by < have ? by : have);
        }
    }
    g_mixed = g_mixed + n;
}
static uint32_t (*g_elsewhere)() = nullptr; // another device plays
static int16_t* g_chipRing = nullptr;    // the one of the chip, also while another device plays
static void chipPlays(int16_t* ring) { Quiet q; g_chipRing = ring; if (!g_elsewhere) { g_lastAt = 0; g_mixed = g_played = 0; g_ring = ring; } }
static uint32_t chipAt() { // where in the ring it reads
    if (g_elsewhere) return g_elsewhere() % RING;
    if (g_stream) return rd32(g_stream + 4) / 4 % RING;
    for (int i = 0; i < 4; i++) { // the piece and what is left of it, read so that they belong together
        uint8_t piece = inb(static_cast<uint16_t>(g_port + 0x14));
        uint16_t left = inw(static_cast<uint16_t>(g_port + 0x18));
        if (piece == inb(static_cast<uint16_t>(g_port + 0x14))) return ((piece % 8u + 1) * (RING / 8) - left / 2) % RING;
    }
    return g_lastAt;
}
void soundTimer() { // from the clock interrupt, or from waiting where there is none
    static uint32_t turn = 0;
    if (!g_ring || (timerInterruptsLive() && ++turn & 3)) return; // every 4 ms is enough
    uint32_t at = chipAt();
    g_played = g_played + (at + RING - g_lastAt) % RING;
    g_lastAt = at;
    if (static_cast<int32_t>(g_mixed - g_played) < 0) g_mixed = g_played + 64; // it overtook us
    uint32_t want = timerInterruptsLive() ? 1920 : 6000, have = g_mixed - g_played; // 40 or 125 ms
    if (have + 48 <= want) mix(want - have);
    if (g_port) outb(static_cast<uint16_t>(g_port + 0x15), static_cast<uint8_t>((inb(static_cast<uint16_t>(g_port + 0x14)) + 31) & 31)); // never the last piece
}

bool soundHere() { return g_ring; }
Voice* soundOpen(int rate) {
    if (!g_ring) return nullptr;
    int at = 0;
    while (at < 16 && g_voices[at]) at++;
    Voice* v = at < 16 ? static_cast<Voice*>(kmallocAny(sizeof(Voice))) : nullptr;
    if (!v) return nullptr;
    memset(static_cast<void*>(v), 0, sizeof(*v));
    v->d = static_cast<int16_t*>(kmallocAny(HOLD * 4));
    if (!v->d) { kfree(v); return nullptr; }
    v->rate = rate; v->loud = 256;
    g_voices[at] = v;
    return v;
}
void soundClose(Voice* v) {
    if (!v) return;
    { Quiet q; for (Voice*& k : g_voices) if (k == v) k = nullptr; }
    kfree(v->d);
    kfree(v);
}
void soundRate(Voice* v, int rate) { v->rate = rate < 1000 ? 1000 : rate > 384000 ? 384000 : rate; }
int soundRoom(const Voice* v) { return static_cast<int>(HOLD - (v->in - v->out)); }
void soundWrite(Voice* v, const int16_t* d, int n) {
    int room = soundRoom(v);
    if (n > room) n = room;
    uint32_t in = v->in;
    for (int i = 0; i < n; i++, in++) { int16_t* o = v->d + in % HOLD * 2; o[0] = d ? d[2 * i] : static_cast<int16_t>(0); o[1] = d ? d[2 * i + 1] : static_cast<int16_t>(0); }
    asm volatile("" : : : "memory");
    v->in = in;
}
int soundQueued(const Voice* v) { int n = static_cast<int>(v->in - v->out); return n < 2 ? 0 : n + (v->on ? static_cast<int>((g_mixed - g_played) * static_cast<uint32_t>(v->rate / 100) / 480) : 0); }
void soundRun(Voice* v, bool on) { v->on = on; }
void soundClear(Voice* v) { Quiet q; v->out = v->in; v->part = 0; }
void soundLoud(Voice* v, int part) { v->loud = part < 0 ? 0 : part > 256 ? 256 : part; }

// ---------------------------------------------------------------------------
// Intel HD Audio
// ---------------------------------------------------------------------------
struct Hda {
    uintptr_t regs;
    uint32_t *corb;                     // commands, 256
    uint32_t *rirb;                     // answers, 256 pairs
    uint32_t corbN, rirbN;              // entries
    uint16_t readAt;
    uint8_t outputs, first;             // streams of the chip; first: the first for output
};
static Hda g_hda;
static bool ask(Hda& h, uint8_t codec, uint8_t node, uint32_t verb, uint32_t* out = nullptr) {
    uint16_t at = static_cast<uint16_t>((rd16(h.regs + 0x48) + 1) % h.corbN);
    h.corb[at] = static_cast<uint32_t>(codec) << 28 | static_cast<uint32_t>(node) << 20 | (verb & 0xFFFFF);
    asm volatile("" : : : "memory");
    wr16(h.regs + 0x48, at);
    for (uint32_t t = timerMillis(); timerMillis() - t < 60;) {
        while (h.readAt != rd16(h.regs + 0x58) % h.rirbN) {
            h.readAt = static_cast<uint16_t>((h.readAt + 1) % h.rirbN);
            uint32_t v = const_cast<volatile uint32_t*>(h.rirb)[h.readAt * 2], who = const_cast<volatile uint32_t*>(h.rirb)[h.readAt * 2 + 1];
            wr8(h.regs + 0x5D, 5);
            if (who & 16) continue; // it speaks unasked
            if (out) *out = v;
            return true;
        }
        asm volatile("pause");
    }
    return false;
}
static uint32_t param(Hda& h, uint8_t c, uint8_t node, uint8_t what) { uint32_t v = 0; return ask(h, c, node, 0xF0000u | what, &v) ? v : 0; }
static uint32_t get(Hda& h, uint8_t c, uint8_t node, uint32_t verb) { uint32_t v = 0; return ask(h, c, node, verb, &v) ? v : 0; }

struct Codec {
    uint8_t c, group, from, count;      // its nodes
    uint32_t caps[256];
    uint8_t dacs[8];                    // in use
    int dacCount;
};
static int links(Hda& h, const Codec& k, uint8_t node, uint8_t* out, int most) { // what feeds it
    uint32_t len = param(h, k.c, node, 0x0E);
    bool wide = len & 0x80;
    int n = static_cast<int>(len & 0x7F), got = 0;
    uint32_t last = 0;
    for (int i = 0; i < n && got < most; i += wide ? 2 : 4) {
        uint32_t v = get(h, k.c, node, 0xF0200u | static_cast<uint32_t>(i));
        for (int q = 0; q < (wide ? 2 : 4) && i + q < n && got < most; q++) {
            uint32_t e = wide ? v >> (16 * q) & 0xFFFF : v >> (8 * q) & 0xFF, id = e & (wide ? 0x7FFFu : 0x7Fu);
            if ((e & (wide ? 0x8000u : 0x80u)) && got) { for (uint32_t x = last + 1; x <= id && got < most; x++) out[got++] = static_cast<uint8_t>(x); } else out[got++] = static_cast<uint8_t>(id);
            last = id;
        }
    }
    return got;
}
static void amp(Hda& h, const Codec& k, uint8_t node, bool output, int index) { // open, at its natural loudness
    uint32_t caps = k.caps[node];
    if (!(caps & (output ? 4u : 2u))) return;
    uint32_t c = param(h, k.c, caps & 8 ? node : k.group, output ? 0x12 : 0x0D), gain = c & 0x7F;
    if (!gain) gain = c >> 8 & 0x7F;
    ask(h, k.c, node, 0x30000u | (output ? 0x8000u : 0x4000u) | 0x3000u | static_cast<uint32_t>(index & 15) << 8 | gain);
}
static bool route(Hda& h, Codec& k, uint8_t node, int depth) { // from here back to something that makes sound
    uint32_t kind = k.caps[node] >> 20 & 15;
    ask(h, k.c, node, 0x70500);
    if (kind == 0) {
        bool mine = false;
        for (int i = 0; i < k.dacCount; i++) mine |= k.dacs[i] == node;
        if (!mine) { if (k.dacCount == 8) return false; k.dacs[k.dacCount++] = node; }
        amp(h, k, node, true, 0);
        return true;
    }
    if (depth > 5 || (kind != 2 && kind != 3 && kind != 4)) return false;
    uint8_t in[32];
    int n = links(h, k, node, in, 32);
    for (int turn = 0; turn < 2; turn++) for (int i = 0; i < n; i++) { // at best straight from a converter
        if (((k.caps[in[i]] >> 20 & 15) == 0) != (turn == 0) || (depth && (k.caps[in[i]] >> 20 & 15) == 4)) continue;
        if (!route(h, k, in[i], depth + 1)) continue;
        if (kind != 2 && n > 1) ask(h, k.c, node, 0x70100u | static_cast<uint32_t>(i));
        amp(h, k, node, false, i);
        amp(h, k, node, true, 0);
        return true;
    }
    return false;
}
struct Jack { uint8_t node; bool speaker, phones; };
static Jack g_jacks[12];
static int g_jackCount = 0;
static uint8_t g_codec = 0;
static int openCodec(Hda& h, uint8_t c, bool digital) { // how good it is: 0 no use, 1 a screen, 2 loudspeakers or sockets
    static Codec k;
    memset(&k, 0, sizeof(k));
    k.c = c;
    uint32_t v = param(h, c, 0, 4);
    if (!v) return 0;
    uint8_t from = v >> 16 & 0xFF, n = v & 0xFF;
    for (uint8_t i = 0; i < n && !k.group; i++) if ((param(h, c, static_cast<uint8_t>(from + i), 5) & 0xFF) == 1) k.group = static_cast<uint8_t>(from + i);

    if (!k.group) return 0;
    ask(h, c, k.group, 0x70500);
    v = param(h, c, k.group, 4);
    k.from = v >> 16 & 0xFF; k.count = v & 0xFF;
    for (int i = 0; i < k.count && k.from + i < 256; i++) k.caps[k.from + i] = param(h, c, static_cast<uint8_t>(k.from + i), 9);
    int found = 0;
    g_jackCount = 0;
    for (int i = 0; i < k.count && k.from + i < 256 && g_jackCount < 12; i++) {
        uint8_t node = static_cast<uint8_t>(k.from + i);
        if ((k.caps[node] >> 20 & 15) != 4) continue;
        uint32_t can = param(h, c, node, 0x0C), set = get(h, c, node, 0xF1C00), what = set >> 20 & 15;

        if (!(can & 16) || set >> 30 == 1) continue;                // no output, or nothing is wired to it
        bool screen = what == 5 || (k.caps[node] & 0x200 && what != 4);
        if (what == 4 || (what > 2 && !screen) || screen != digital) continue;
        if (!route(h, k, node, 0)) continue;
        ask(h, c, node, 0x70700u | 0x40 | (what == 2 && can & 8 ? 0x80 : 0));
        if (can & 1u << 16) ask(h, c, node, 0x70C02);                   // its amplifier
        g_jacks[g_jackCount++] = {node, what == 1, what == 2 && (can & 4)};
        found = screen ? 1 : 2;
    }
    if (!found) return 0;
    for (int i = 0; i < k.dacCount; i++) {
        ask(h, c, k.dacs[i], 0x20011);                              // 48000, 16 bits, two channels
        ask(h, c, k.dacs[i], 0x70610);                              // stream 1
        if (digital) ask(h, c, k.dacs[i], 0x70D01);
    }
    g_codec = c;
    uint32_t id = param(h, c, 0, 0);
    const char* maker = id >> 16 == 0x10EC ? "Realtek" : id >> 16 == 0x8086 ? "Intel" : id >> 16 == 0x10DE ? "NVIDIA" : id >> 16 == 0x1002 ? "AMD" : id >> 16 == 0x14F1 ? "Conexant" : id >> 16 == 0x1013 ? "Cirrus Logic" : id >> 16 == 0x1AF4 ? "QEMU" : id >> 16 == 0x111D ? "IDT" : id >> 16 == 0x1106 ? "VIA" : "HD Audio";
    formatText(g_name, sizeof(g_name), "%s [%04x:%04x]%s", maker, id >> 16, id & 0xFFFF, digital ? ", through the screen" : "");
    return found;
}
static void* pages(size_t n) { // from kmalloc, at a boundary of 128
    uint8_t* p = static_cast<uint8_t*>(kmalloc(n + 128));
    if (!p) return nullptr;
    memset(p, 0, n + 128);
    return p + (128 - (reinterpret_cast<uintptr_t>(p) & 127)) % 128;
}
static bool openHda(uint8_t bus, uint8_t dev, uint8_t fn, bool digital) {
    uint32_t bar = Pci::readConfig32(bus, dev, fn, 0x10), high = (bar & 6) == 4 ? Pci::readConfig32(bus, dev, fn, 0x14) : 0;
    if (bar & 1) return false;
    Hda& h = g_hda;
    h.regs = mapDevice(static_cast<uint64_t>(high) << 32 | (bar & ~15u), 0x4000);

    if (!h.regs) return false;
    Pci::writeConfig16(bus, dev, fn, 4, static_cast<uint16_t>(Pci::readConfig16(bus, dev, fn, 4) | 6 | 1 << 10)); // memory, bus master, no INTx
    uint16_t maker = Pci::readConfig16(bus, dev, fn, 0);
    if (maker == 0x8086) Pci::writeConfig32(bus, dev, fn, 0x44, Pci::readConfig32(bus, dev, fn, 0x44) & ~7u);
    if (maker == 0x1002 || maker == 0x1022) Pci::writeConfig16(bus, dev, fn, 0x42, static_cast<uint16_t>((Pci::readConfig16(bus, dev, fn, 0x42) & ~7) | 2)); // keep the caches in step
    if (maker == 0x10DE) Pci::writeConfig16(bus, dev, fn, 0x4E, static_cast<uint16_t>(Pci::readConfig16(bus, dev, fn, 0x4E) | 0x0F));
    uintptr_t r = h.regs;
    if (rd32(r) == 0xFFFFFFFF) return false;
    wr32(r + 8, rd32(r + 8) & ~1u);
    if (!until([](uintptr_t a) { return !(rd32(a + 8) & 1); }, r, 100)) return false;
    sleepMs(1);
    wr32(r + 8, rd32(r + 8) | 1u);
    if (!until([](uintptr_t a) { return (rd32(a + 8) & 1) != 0; }, r, 100)) return false;
    sleepMs(2);
    uint16_t there = rd16(r + 0x0E);

    if (!there) return false;
    wr32(r + 0x20, 0); // no interrupts
    uint16_t gcap = rd16(r);
    h.outputs = gcap >> 12; h.first = gcap >> 8 & 15;
    if (!h.outputs) return false;
    // Commands and answers.
    wr8(r + 0x4C, 0); wr8(r + 0x5C, 0);
    until([](uintptr_t a) { return !(rd8(a + 0x4C) & 2) && !(rd8(a + 0x5C) & 2); }, r, 50);
    static uint8_t* room = nullptr;
    if (!room) room = static_cast<uint8_t*>(pages(1024 + 2048));
    if (!room) return false;
    h.rirb = reinterpret_cast<uint32_t*>(room); h.corb = reinterpret_cast<uint32_t*>(room + 2048);
    auto size = [&](uintptr_t reg) { uint8_t can = rd8(reg) >> 4; uint8_t s = can & 4 ? 2 : can & 2 ? 1 : can & 1 ? 0 : 2; wr8(reg, static_cast<uint8_t>((rd8(reg) & ~3) | s)); return s == 2 ? 256u : s == 1 ? 16u : 2u; };
    h.corbN = size(r + 0x4E); h.rirbN = size(r + 0x5E);
    wr32(r + 0x40, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(h.corb))); wr32(r + 0x44, 0);
    wr32(r + 0x50, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(h.rirb))); wr32(r + 0x54, 0);
    wr16(r + 0x4A, 0x8000);
    until([](uintptr_t a) { return (rd16(a + 0x4A) & 0x8000) != 0; }, r, 20);
    wr16(r + 0x4A, 0);
    until([](uintptr_t a) { return !(rd16(a + 0x4A) & 0x8000); }, r, 20);
    wr16(r + 0x48, 0);
    wr16(r + 0x58, 0x8000);
    wr16(r + 0x5A, 1);
    h.readAt = 0;
    wr8(r + 0x4C, 2); wr8(r + 0x5C, 3); // some wait for the answer to be acknowledged, which needs its interrupt bit; the chip as a whole stays silent
    sleepMs(1);
    int good = 0;
    for (uint8_t c = 0; c < 15 && !good; c++) if (there >> c & 1) good = openCodec(h, c, digital);
    if (!good) { wr8(r + 0x4C, 0); wr8(r + 0x5C, 0); return false; }
    // The stream.
    uintptr_t s = r + 0x80 + h.first * 0x20u;
    wr8(s, 0);
    until([](uintptr_t a) { return !(rd8(a) & 2); }, s, 50);
    wr8(s, 1);
    until([](uintptr_t a) { return (rd8(a) & 1) != 0; }, s, 20);
    wr8(s, 0);
    until([](uintptr_t a) { return !(rd8(a) & 1); }, s, 20);
    int16_t* ring = static_cast<int16_t*>(pages(RING * 4));
    uint32_t* list = static_cast<uint32_t*>(pages(8 * 16));
    if (!ring || !list) return false;
    for (uint32_t i = 0; i < 8; i++) { list[i * 4] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(ring)) + i * RING / 2; list[i * 4 + 1] = 0; list[i * 4 + 2] = RING / 2; list[i * 4 + 3] = 0; }
    wr32(s + 0x18, static_cast<uint32_t>(reinterpret_cast<uintptr_t>(list))); wr32(s + 0x1C, 0);
    wr32(s + 8, RING * 4);
    wr16(s + 0x0C, 7);
    wr16(s + 0x12, 0x0011);
    wr8(s + 2, 0x10);       // stream 1
    wr8(s + 3, 0x1C);
    wr8(s, 2);
    g_stream = s;
    chipPlays(ring);
    return true;
}
// Loudspeakers are silent while headphones are plugged in.
static void soundWatch() {
    static uint32_t last = 0;
    static int before = -1;
    if (!g_stream || timerMillis() - last < 700) return;
    last = timerMillis();
    bool any = false, speakers = false;
    for (int i = 0; i < g_jackCount; i++) { speakers |= g_jacks[i].speaker; if (g_jacks[i].phones) any |= get(g_hda, g_codec, g_jacks[i].node, 0xF0900) >> 31; }
    if (!speakers || before == any) return;
    before = any;
    for (int i = 0; i < g_jackCount; i++) if (g_jacks[i].speaker) ask(g_hda, g_codec, g_jacks[i].node, 0x70700u | (any ? 0u : 0x40u));
}

// ---------------------------------------------------------------------------
// AC'97
// ---------------------------------------------------------------------------
static bool openAc97(uint8_t bus, uint8_t dev, uint8_t fn) {
    uint16_t mixer = static_cast<uint16_t>(Pci::readConfig32(bus, dev, fn, 0x10) & 0xFFFC), port = static_cast<uint16_t>(Pci::readConfig32(bus, dev, fn, 0x14) & 0xFFFC);
    if (!mixer || !port) return false;
    Pci::writeConfig16(bus, dev, fn, 4, static_cast<uint16_t>(Pci::readConfig16(bus, dev, fn, 4) | 5));
    outl(static_cast<uint16_t>(port + 0x2C), 2);
    for (uint32_t t = timerMillis(); timerMillis() - t < 600 && !(inl(static_cast<uint16_t>(port + 0x30)) & 0x100);) sleepMs(5);
    if (!(inl(static_cast<uint16_t>(port + 0x30)) & 0x100)) return false;
    outw(mixer, 0);
    sleepMs(5);
    outw(static_cast<uint16_t>(mixer + 2), 0); outw(static_cast<uint16_t>(mixer + 4), 0); outw(static_cast<uint16_t>(mixer + 0x18), 0x0808);
    if (inw(static_cast<uint16_t>(mixer + 0x28)) & 1) { outw(static_cast<uint16_t>(mixer + 0x2A), static_cast<uint16_t>(inw(static_cast<uint16_t>(mixer + 0x2A)) | 1)); outw(static_cast<uint16_t>(mixer + 0x2C), 48000); }
    outb(static_cast<uint16_t>(port + 0x1B), 2);
    for (int i = 0; i < 50 && inb(static_cast<uint16_t>(port + 0x1B)) & 2; i++) sleepMs(1);
    int16_t* ring = static_cast<int16_t*>(pages(RING * 4));
    uint32_t* list = static_cast<uint32_t*>(pages(32 * 8));
    if (!ring || !list) return false;
    for (uint32_t i = 0; i < 32; i++) { list[i * 2] = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(ring)) + i % 8 * RING / 2; list[i * 2 + 1] = RING / 4; }
    outl(static_cast<uint16_t>(port + 0x10), static_cast<uint32_t>(reinterpret_cast<uintptr_t>(list)));
    outb(static_cast<uint16_t>(port + 0x15), 31);
    outb(static_cast<uint16_t>(port + 0x1B), 1);
    copyText(g_name, sizeof(g_name), "AC'97");
    g_port = port;
    chipPlays(ring);
    return true;
}

static void soundInit() {
    // Loudspeakers first, whatever chip they hang on; a screen only when there is nothing else.
    for (int round = 0; round < 3 && !g_chipRing; round++)
        for (int bus = 0; bus < 256 && !g_chipRing; bus++) for (uint8_t dev = 0; dev < 32 && !g_chipRing; dev++) for (uint8_t fn = 0; fn < 8 && !g_chipRing; fn++) {
            uint8_t b = static_cast<uint8_t>(bus);
            if (Pci::readConfig16(b, dev, fn, 0) == 0xFFFF) { if (!fn) break; continue; }
            uint16_t kind = Pci::readConfig16(b, dev, fn, 0x0A);
            if (kind == 0x0403 && round != 1) openHda(b, dev, fn, round == 2);
            else if (kind == 0x0401 && round == 1) openAc97(b, dev, fn);
            if (!fn && !(Pci::readConfig8(b, dev, fn, 0x0E) & 0x80)) break;
        }
}
const int16_t* soundAt(uint32_t moment) { return g_ring + moment % RING * 2; }
static int16_t* g_otherRing = nullptr;
static char g_otherName[48];
void soundElsewhere(uint32_t (*at)(), const char* name) {
    if (at && !g_otherRing) g_otherRing = static_cast<int16_t*>(kmallocAny(RING * 4));
    if (at && !g_otherRing) return;
    Quiet q;
    if (at && g_chipRing) memset(g_chipRing, 0, RING * 4); // it goes on, silent
    if (at) { memset(g_otherRing, 0, RING * 4); copyText(g_otherName, sizeof(g_otherName), name); }
    if (!at && !g_elsewhere) return;
    g_elsewhere = at;
    g_ring = at ? g_otherRing : g_chipRing;
    g_mixed = g_played = 0;
    g_lastAt = 0;
    if (!at && g_ring) { g_lastAt = chipAt(); g_mixed = g_played = g_lastAt; } // from where the chip is now
}
const char* soundName() { return g_elsewhere ? g_otherName : g_name; }
void soundVolume(int percent, bool mute) { g_volume = percent < 0 ? 0 : percent > 100 ? 100 : percent; g_mute = mute; }
static void chimeTask(void*) { chimePlay(); }
static void soundTask(void*) {
    soundInit();
    if (g_ring) taskStart(chimeTask, nullptr, "chime", 32u << 10);
    while (g_stream && !taskCurrent()->killed) { soundWatch(); cpuRelax(); }
}
void soundStart() { taskStart(soundTask, nullptr, "sound", 32u << 10); }
