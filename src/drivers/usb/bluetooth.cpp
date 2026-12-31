#include <bluetooth.hpp>
#include <crypto.hpp>
#include <desktop.hpp>
#include <filesystem.hpp>
#include <firmware.hpp>
#include <heap.hpp>
#include <hid.hpp>
#include <interrupts.hpp>
#include <pubkey.hpp>
#include <serial.hpp>
#include <shell.hpp>
#include <string.hpp>
#include <task.hpp>
#include <text.hpp>
#include <usb.hpp>
#include <users.hpp>

// Written from the Bluetooth Core Specification 5.4: volume 4 part E (commands to the adapter),
// volume 3 parts A (L2CAP), F and G (attributes) and H (pairing); HID over GATT Profile 1.0.
// The start of Intel's adapters follows what the Linux driver btintel documents.
//
// One task does everything in sequence. pump() takes in what has arrived; a function that waits
// for an answer calls it, so a mouse goes on working while a keyboard is being paired.
// Everything from the air is from strangers: lengths are checked before anything is read.

BtView g_bt = {BtView::NONE, "", "", 0xFFFFFFFF, false, false, {}, 0, {}, 0};
bool g_btOn = false;

static const BtRadio* volatile g_radio = nullptr;
static bool g_lost = false;             // the adapter does not answer any more
static uint8_t g_own[6];                // a made-up address: the real one would tell who we are
static uint32_t g_searchUntil = 0;

static void logText(const char* t) { Serial::writeString("[bluetooth] "); Serial::writeString(t); Serial::writeString("\n"); }
static uint16_t le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }
static uint32_t le32(const uint8_t* p) { return p[0] | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 | static_cast<uint32_t>(p[3]) << 24; }
static void put16(uint8_t* p, uint32_t v) { p[0] = static_cast<uint8_t>(v); p[1] = static_cast<uint8_t>(v >> 8); }

// ---------------------------------------------------------------------------
// Keys (volume 3 part H, 2.2). Numbers are kept as they travel, lowest byte first;
// the functions are defined on them with the highest byte first.
// ---------------------------------------------------------------------------
static void turned(uint8_t* to, const uint8_t* from, int n) { for (int i = 0; i < n; i++) to[i] = from[n - 1 - i]; }
static void aes(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]) {
    uint8_t k[16], a[16], b[16];
    Aes128 c;
    turned(k, key, 16); turned(a, in, 16);
    aes128_init(&c, k);
    aes128_encrypt_block(&c, a, b);
    turned(out, b, 16);
    memset(k, 0, 16); memset(&c, 0, sizeof(c));
}
static void cmac(const uint8_t key[16], const uint8_t* m, uint32_t n, uint8_t out[16]) { // RFC 4493; highest byte first
    Aes128 c;
    uint8_t k[16] = {}, x[16] = {};
    aes128_init(&c, key);
    aes128_encrypt_block(&c, k, k);
    auto twice = [&] { const uint8_t top = k[0] >> 7; for (int i = 0; i < 16; i++) k[i] = static_cast<uint8_t>(k[i] << 1 | (i < 15 ? k[i + 1] >> 7 : 0)); if (top) k[15] ^= 0x87; };
    twice();
    const uint32_t blocks = n ? (n + 15) / 16 : 1;
    if (!n || n % 16) twice();
    for (uint32_t b = 0; b < blocks; b++) {
        for (uint32_t i = 0; i < 16; i++) { const uint32_t at = b * 16 + i; x[i] ^= at < n ? m[at] : at == n ? 0x80 : 0; if (b == blocks - 1) x[i] ^= k[i]; }
        aes128_encrypt_block(&c, x, x);
    }
    memcpy(out, x, 16);
}
struct Mix { uint8_t b[100]; uint32_t n; void add(const uint8_t* p, int k) { turned(b + n, p, k); n += static_cast<uint32_t>(k); } void one(uint8_t v) { b[n++] = v; } };
static void mixed(const uint8_t key[16], const Mix& m, uint8_t out[16]) { uint8_t k[16], t[16]; turned(k, key, 16); cmac(k, m.b, m.n, t); turned(out, t, 16); }
struct Who { uint8_t address[6], kind; };
static void addWho(Mix& m, const Who& w) { m.one(w.kind); m.add(w.address, 6); }
void btC1(const uint8_t k[16], const uint8_t r[16], const uint8_t preq[7], const uint8_t pres[7], const Who& first, const Who& second, uint8_t out[16]) {
    uint8_t p[16], q[16] = {};
    p[0] = first.kind; p[1] = second.kind; memcpy(p + 2, preq, 7); memcpy(p + 9, pres, 7);
    memcpy(q, second.address, 6); memcpy(q + 6, first.address, 6);
    for (int i = 0; i < 16; i++) p[i] ^= r[i];
    aes(k, p, p);
    for (int i = 0; i < 16; i++) p[i] ^= q[i];
    aes(k, p, out);
}
void btS1(const uint8_t k[16], const uint8_t r1[16], const uint8_t r2[16], uint8_t out[16]) { uint8_t p[16]; memcpy(p, r2, 8); memcpy(p + 8, r1, 8); aes(k, p, out); }
void btAh(const uint8_t k[16], const uint8_t r[3], uint8_t out[3]) { uint8_t p[16] = {}; memcpy(p, r, 3); aes(k, p, p); memcpy(out, p, 3); }
void btF4(const uint8_t u[32], const uint8_t v[32], const uint8_t x[16], uint8_t z, uint8_t out[16]) { Mix m; m.n = 0; m.add(u, 32); m.add(v, 32); m.one(z); mixed(x, m, out); }
void btF5(const uint8_t w[32], const uint8_t n1[16], const uint8_t n2[16], const Who& a1, const Who& a2, uint8_t mac[16], uint8_t ltk[16]) {
    static const uint8_t SALT[16] = {0x6C, 0x88, 0x83, 0x91, 0xAA, 0xF5, 0xA5, 0x38, 0x60, 0x37, 0x0B, 0xDB, 0x5A, 0x60, 0x83, 0xBE};
    uint8_t s[32], t[16], r[16];
    turned(s, w, 32);
    cmac(SALT, s, 32, t);
    for (uint8_t i = 0; i < 2; i++) {
        Mix m; m.n = 0;
        m.one(i); m.one('b'); m.one('t'); m.one('l'); m.one('e');
        m.add(n1, 16); m.add(n2, 16); addWho(m, a1); addWho(m, a2);
        m.one(1); m.one(0);
        cmac(t, m.b, m.n, r);
        turned(i ? ltk : mac, r, 16);
    }
    memset(s, 0, 32); memset(t, 0, 16); memset(r, 0, 16);
}
void btF6(const uint8_t w[16], const uint8_t n1[16], const uint8_t n2[16], const uint8_t r[16], const uint8_t io[3], const Who& a1, const Who& a2, uint8_t out[16]) {
    Mix m; m.n = 0;
    m.add(n1, 16); m.add(n2, 16); m.add(r, 16); m.add(io, 3); addWho(m, a1); addWho(m, a2);
    mixed(w, m, out);
}

// ---------------------------------------------------------------------------
// What is known of keyboards and mice
// ---------------------------------------------------------------------------
enum Part : uint8_t { IS_X, IS_Y, IS_WHEEL, IS_BUTTON, IS_SHIFT, IS_KEYS, IS_KEYBITS }; // button and shift: which one; keys: numbers of keys; keybits: one bit each
struct Field { uint8_t report; Part part; uint8_t size, first; uint16_t bit, count; };
struct Layout {                         // what a device offers; kept while we run, so it is quick after a rest
    Field field[40]; int fields;
    HidKeys extra; bool hasExtra;
    struct { uint16_t handle; uint8_t id; } report[12]; int reports;
};
void btLayout(Layout& l, const uint8_t* d, size_t n) { // HID 1.11, 6.2.2
    struct State { uint32_t page, size, count, id; } s = {}, kept[4];
    struct { uint32_t id, bits; } length[16] = {};
    uint32_t use[16], from = 0, to = 0;
    int depth = 0, uses = 0, lengths = 0;
    bool range = false;
    l.fields = 0;
    l.hasExtra = hidRead(l.extra, d, n);
    for (size_t at = 0; at < n;) {
        const uint8_t head = d[at++];
        if (head == 0xFE) { if (at >= n) break; at += 2u + d[at]; continue; }
        const size_t size = (head & 3) == 3 ? 4 : head & 3;
        if (size > n - at) break;
        uint32_t v = 0;
        for (size_t i = 0; i < size; i++) v |= static_cast<uint32_t>(d[at + i]) << (8 * i);
        at += size;
        const uint32_t full = size == 4 ? v : (s.page & 0xFFFF) << 16 | v;
        switch (head & 0xFC) {
            case 0x04: s.page = v; break;
            case 0x74: s.size = v; break;
            case 0x94: s.count = v; break;
            case 0x84: s.id = v & 255; break;
            case 0xA4: if (depth < 4) kept[depth++] = s; break;
            case 0xB4: if (depth) s = kept[--depth]; break;
            case 0x08: if (uses < 16) use[uses++] = full; break;
            case 0x18: from = full; range = true; break;
            case 0x28: to = full; break;
            case 0x90: case 0xB0: case 0xA0: case 0xC0: uses = 0; range = false; break;
            case 0x80: {
                int q = 0;
                while (q < lengths && length[q].id != s.id) q++;
                if (q == lengths) { if (lengths == 16) return; length[lengths++] = {s.id, 0}; }
                const uint32_t bit = length[q].bits;
                if (s.size > 32 || s.count > 1024 || bit > 8192) return;
                length[q].bits += s.size * s.count;
                auto add = [&](Part p, uint32_t where, uint32_t first, uint32_t count) { if (l.fields < 40 && s.size) l.field[l.fields++] = {static_cast<uint8_t>(s.id), p, static_cast<uint8_t>(s.size), static_cast<uint8_t>(first), static_cast<uint16_t>(where), static_cast<uint16_t>(count)}; };
                if (v & 1) ;                                                    // only filling
                else if (!(v & 2)) { if (range && from >> 16 == 7 && s.size <= 16) add(IS_KEYS, bit, 0, s.count); }
                else if (range && from >> 16 == 7 && s.size == 1 && (from & 0xFFFF) < 0xE0) add(IS_KEYBITS, bit, from & 255, s.count);
                else for (uint32_t i = 0; i < s.count; i++) {
                    const uint32_t u = range ? from + i : uses ? use[i < static_cast<uint32_t>(uses) ? i : static_cast<uint32_t>(uses) - 1] : 0;
                    if (range && u > to) break;
                    const uint32_t w = bit + i * s.size;
                    if (u >= 0x0700E0 && u <= 0x0700E7) add(IS_SHIFT, w, u & 7, 1);
                    else if (u >= 0x090001 && u <= 0x090003) add(IS_BUTTON, w, (u & 3) - 1, 1);
                    else if (v & 4 && (u == 0x010030 || u == 0x010031 || u == 0x010038)) add(u == 0x010030 ? IS_X : u == 0x010031 ? IS_Y : IS_WHEEL, w, 0, 1);
                }
                uses = 0; range = false;
                break;
            }
            default: break;
        }
    }
}
struct Moves { bool mouse, keys; int x, y, wheel, buttons; uint8_t boot[8]; };
void btReport(const Layout& l, uint8_t id, const uint8_t* d, size_t n, Moves& m) { // m.buttons goes in as it was
    memset(m.boot, 0, 8);
    m.mouse = m.keys = false;
    m.x = m.y = m.wheel = 0;
    int down = 2;
    auto press = [&](uint32_t k) { if (k < 4 || k > 0xDF) return; if (down < 8) m.boot[down++] = static_cast<uint8_t>(k); };
    for (int i = 0; i < l.fields; i++) {
        const Field& f = l.field[i];
        if (f.report != id) continue;
        const uint32_t v = hidBits(d, n, f.bit, f.size);
        const int s = f.size < 32 && v >> (f.size - 1) ? static_cast<int>(v) - static_cast<int>(1u << f.size) : static_cast<int>(v);
        switch (f.part) {
            case IS_X: m.x = s; m.mouse = true; break;
            case IS_Y: m.y = s; m.mouse = true; break;
            case IS_WHEEL: m.wheel = s; m.mouse = true; break;
            case IS_BUTTON: m.buttons = v ? m.buttons | 1 << f.first : m.buttons & ~(1 << f.first); m.mouse = true; break;
            case IS_SHIFT: if (v) m.boot[0] = static_cast<uint8_t>(m.boot[0] | 1 << f.first); m.keys = true; break;
            case IS_KEYS: for (uint32_t k = 0; k < f.count; k++) press(hidBits(d, n, f.bit + k * f.size, f.size)); m.keys = true; break;
            case IS_KEYBITS: for (uint32_t k = 0; k < f.count; k++) if (hidBits(d, n, f.bit + k, 1)) press(f.first + k); m.keys = true; break;
        }
    }
    if (m.x > 2000 || m.x < -2000) m.x = 0;
    if (m.y > 2000 || m.y < -2000) m.y = 0;
}

// ---------------------------------------------------------------------------
// The adapter
// ---------------------------------------------------------------------------
struct Bond { bool used; Who who; char name[32]; bool keyboard, mouse; uint8_t ltk[16], irk[16], rand[8]; uint16_t ediv; bool hasIrk; Layout* layout; uint32_t restUntil; }; // restUntil: it did not know us; 0: it does
static const int BONDS = 8, LINKS = 4;
static Bond g_bond[BONDS];
struct Message { uint8_t n, d[66]; };
struct Link {
    bool used; uint16_t handle; Who who; int bond;
    uint8_t in[516]; uint32_t have, want;                       // a message that comes in pieces
    int encrypted;                                              // -1: failed
    uint8_t encryptWhy;
    Message pairing[8]; uint32_t pairIn, pairOut;               // what came for the pairing
    uint8_t answer[260]; int answerLen; uint8_t asked;          // attributes: the question that waits, 0 none
    Layout* layout; bool ready;
    uint8_t last[8]; int buttons;
};
static Link g_link[LINKS];
static struct { uint16_t op; bool done; uint8_t status, d[255]; int n; } g_reply;
static struct { bool came; uint8_t kind, d[16]; } g_vendor;     // Intel's own events
static struct { bool wait, done; uint8_t status; uint16_t handle; } g_new;
static struct { uint8_t d[1100]; uint32_t n; } g_in[2];
static bool g_loading = false;                                  // Intel's adapter before its program runs: events may come through both pipes
static uint32_t g_most = 27, g_room = 0;
static bool g_pumping = false;                                  // what answers from inside pump() may not wait
static struct { bool set; Who who; int bond; } g_call;          // somebody we know is there

static bool gone() { return g_lost || !g_radio || !g_btOn; }
static bool sameWho(const Who& a, const uint8_t* address, uint8_t kind) { return (a.kind & 1) == (kind & 1) && !memcmp(a.address, address, 6); }
static Link* linkOf(uint16_t handle) { for (Link& l : g_link) if (l.used && l.handle == handle) return &l; return nullptr; }

static bool acl(Link& l, uint16_t channel, const uint8_t* d, uint32_t n);
static void fromAir(Link& l);
static int bondFor(const uint8_t* address, uint8_t kind) {
    for (int i = 0; i < BONDS; i++) {
        const Bond& b = g_bond[i];
        if (!b.used) continue;
        if (sameWho(b.who, address, kind)) return i;
        if (b.hasIrk && kind & 1 && (address[5] & 0xC0) == 0x40) { uint8_t h[3]; btAh(b.irk, address + 3, h); if (!memcmp(h, address, 3)) return i; } // an address that changes
    }
    return -1;
}
static void drop(Link& l) {
    uint8_t none[8] = {};
    usbKeys(l.last, none);              // let go of what was held
    if (l.layout && l.layout->hasExtra) usbExtraKeys(l.layout->extra, 0);
    if (l.buttons) deskMouse(0, 0, 0, 0);
    l.used = false;
}
static void advertised(const uint8_t* d, uint32_t n) { // one report: kind of event, kind of address, address, length, data
    if (n < 9 || d[8] > n - 9) return;
    const uint8_t event = d[0], kind = d[1];
    const uint8_t* address = d + 2;
    const int bond = bondFor(address, kind);
    if (bond >= 0) {
        for (const Link& l : g_link) if (l.used && l.bond == bond) return;
        if (g_bond[bond].restUntil && static_cast<int32_t>(timerMillis() - g_bond[bond].restUntil) < 0) return;
        if ((event == 0 || event == 1) && !g_call.set) { g_call.set = true; memcpy(g_call.who.address, address, 6); g_call.who.kind = kind & 1; g_call.bond = bond; }
        return;
    }
    if (!g_bt.searching) return;
    char name[32] = "";
    bool input = false, keyboard = false, mouse = false;
    for (uint32_t i = 9, end = 9u + d[8]; i + 1 < end;) {
        const uint32_t len = d[i];
        if (!len || i + 1 + len > end) break;
        const uint8_t what = d[i + 1], *p = d + i + 2;
        const uint32_t k = len - 1;
        if ((what == 8 || what == 9) && k) { uint32_t c = 0; for (; c < k && c < 31; c++) name[c] = p[c] < ' ' || p[c] == 127 ? ' ' : static_cast<char>(p[c]); name[c] = '\0'; }
        else if (what == 0x19 && k >= 2) { const uint16_t a = le16(p); if (a >> 6 == 15) input = true; keyboard = a == 0x3C1; mouse = a == 0x3C2; }
        else if (what == 2 || what == 3) for (uint32_t c = 0; c + 1 < k; c += 2) if (le16(p + c) == 0x1812) input = true;
        i += 1 + len;
    }
    BtDevice* s = nullptr;
    for (int i = 0; i < g_bt.seenCount; i++) if (!memcmp(g_bt.seen[i].address, address, 6)) s = &g_bt.seen[i];
    if (!s) {
        if (!input || g_bt.seenCount >= 12) return;
        s = &g_bt.seen[g_bt.seenCount];
        memset(s, 0, sizeof(*s));
        memcpy(s->address, address, 6); s->kind = kind & 1;
        g_bt.seenCount++;
    }
    if (name[0]) copyText(s->name, sizeof(s->name), name);      // it may come in a second report
    s->keyboard = s->keyboard || keyboard; s->mouse = s->mouse || mouse;
}
static void event(const uint8_t* d, uint32_t n) { // d: number, length, contents
    const uint8_t what = d[0], *p = d + 2;
    n -= 2;
    if (what == 0x0E && n >= 3) {
        if (le16(p + 1) != g_reply.op) return;
        g_reply.n = static_cast<int>(n - 3); memcpy(g_reply.d, p + 3, n - 3);
        g_reply.status = g_reply.n ? g_reply.d[0] : 0; g_reply.done = true;
    } else if (what == 0x0F && n >= 4) {
        if (le16(p + 2) == g_reply.op) { g_reply.status = p[0]; g_reply.n = 0; g_reply.done = true; }
    } else if (what == 0x05 && n >= 4) { if (Link* l = linkOf(le16(p + 1) & 0xFFF)) { logText("a device left"); drop(*l); } }
    else if (what == 0x08 && n >= 4) { if (Link* l = linkOf(le16(p + 1) & 0xFFF)) { l->encryptWhy = p[0]; l->encrypted = !p[0] && p[3] ? 1 : -1; } }
    else if (what == 0x30 && n >= 3) { if (Link* l = linkOf(le16(p + 1) & 0xFFF)) { l->encryptWhy = p[0]; l->encrypted = p[0] ? -1 : 1; } }
    else if (what == 0x13 && n >= 1) { for (uint32_t i = 0; i < p[0] && 1 + i * 4 + 4 <= n; i++) g_room += le16(p + 3 + i * 4); }
    else if (what == 0xFF && n >= 1) { if (!g_vendor.came) { g_vendor.came = true; g_vendor.kind = p[0]; memset(g_vendor.d, 0, 16); memcpy(g_vendor.d, p + 1, n - 1 < 16 ? n - 1 : 16); } }
    else if (what == 0x3E && n >= 1) {
        if (p[0] == 1 && n >= 19) {
            if (g_new.wait) { g_new.status = p[1]; g_new.handle = le16(p + 2) & 0xFFF; g_new.done = true; }
        } else if (p[0] == 2 && n >= 2) for (uint32_t at = 2, i = 0; i < p[1] && at + 9 <= n; i++) { advertised(p + at, n - at); at += 10u + p[at + 8]; }
    }
}
static void data(const uint8_t* d, uint32_t n) { // d: link and flags, length, contents
    Link* l = linkOf(le16(d) & 0xFFF);
    if (!l) return;
    d += 4; n -= 4;
    if ((d[-3] >> 4 & 3) != 1) {        // the beginning of a message
        l->have = 0;
        if (n < 4) return;
        l->want = le16(d) + 4u;
        if (l->want > sizeof(l->in)) { l->want = 0; return; }
    } else if (!l->want) return;
    if (n > l->want - l->have) { l->want = 0; return; }
    memcpy(l->in + l->have, d, n);
    l->have += n;
    if (l->have == l->want) { fromAir(*l); l->want = 0; }
}
static void pump() {
    if (g_pumping) return;
    g_pumping = true;
    struct Over { ~Over() { g_pumping = false; } } over;
    for (int pipe = 0; pipe < 2; pipe++) for (int turn = 0; turn < 32; turn++) {
        const BtRadio* r = g_radio;
        if (!r) return;
        auto& q = g_in[pipe];
        if (q.n > 540) q.n = 0;         // cannot be: nothing is that long
        const int k = r->read(pipe, q.d + q.n, 512);
        if (k < 0) { g_lost = true; return; }
        if (!k) break;
        q.n += static_cast<uint32_t>(k);
        const bool events = !pipe || g_loading;
        uint32_t at = 0;
        for (;;) {
            const uint32_t left = q.n - at, head = events ? 2 : 4;
            if (left < head) break;
            const uint32_t whole = head + (events ? q.d[at + 1] : le16(q.d + at + 2));
            if (whole > 540) { at = q.n; break; }
            if (left < whole) break;
            if (events) event(q.d + at, whole); else data(q.d + at, whole);
            at += whole;
        }
        memmove(q.d, q.d + at, q.n - at);
        q.n -= at;
    }
}
template <class F> static bool until(uint32_t ms, F ready) { // true: it has happened
    for (const uint32_t t = timerMillis(); !gone();) {
        pump();
        if (ready()) return true;
        if (timerMillis() - t >= ms) return false;
        cpuRelax();
    }
    return false;
}
static bool order(uint16_t op, const uint8_t* d, uint32_t n, uint32_t ms = 2000) { // true: done without a mistake. The answer is in g_reply
    uint8_t c[258];
    const BtRadio* r = g_radio;
    if (!r || n > 255) return false;
    put16(c, op); c[2] = static_cast<uint8_t>(n);
    if (n) memcpy(c + 3, d, n);
    g_reply.op = op; g_reply.done = false; g_reply.status = 0xFF;
    const bool sent = g_loading && op == 0xFC09 ? r->write(c, n + 3) : r->command(c, n + 3);
    const bool ok = sent && until(ms, [] { return g_reply.done; });
    g_reply.op = 0;
    return ok && !g_reply.status;
}
static bool acl(Link& l, uint16_t channel, const uint8_t* d, uint32_t n) {
    uint8_t p[4 + 256], whole[260];
    if (n > 256) return false;
    put16(whole, n); put16(whole + 2, channel); memcpy(whole + 4, d, n);
    n += 4;
    const uint32_t most = g_most < 256 ? g_most : 256;
    for (uint32_t at = 0; at < n;) {
        const uint32_t k = n - at < most ? n - at : most;
        const uint16_t handle = l.handle;
        if (!g_room && (g_pumping || !until(3000, [&] { return g_room || !l.used; }))) return false;
        const BtRadio* r = g_radio;
        if (!l.used || l.handle != handle || !g_room || !r) return false;
        put16(p, handle | (at ? 0x1000u : 0)); put16(p + 2, k); memcpy(p + 4, whole + at, k);
        g_room--;
        if (!r->write(p, k + 4)) return false;
        at += k;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Messages from a device
// ---------------------------------------------------------------------------
static void moved(Link& l, uint16_t handle, const uint8_t* d, uint32_t n) {
    if (!l.ready || !l.layout || l.encrypted != 1 || n > 64) return;
    Layout& y = *l.layout;
    for (int i = 0; i < y.reports; i++) {
        if (y.report[i].handle != handle) continue;
        Moves m;
        m.buttons = l.buttons;
        btReport(y, y.report[i].id, d, n, m);
        if (m.keys) usbKeys(l.last, m.boot);
        if (m.mouse) { l.buttons = m.buttons; deskMouse(m.x, m.y, m.buttons, m.wheel); }
        if (y.hasExtra) {
            uint8_t r[65];
            const int more = y.extra.ids ? 1 : 0;
            r[0] = y.report[i].id; memcpy(r + more, d, n);
            usbExtraKeys(y.extra, hidDown(y.extra, r, n + static_cast<uint32_t>(more)));
        }
        return;
    }
}
static void fromAir(Link& l) {
    const uint16_t channel = le16(l.in + 2);
    const uint8_t* d = l.in + 4;
    const uint32_t n = l.want - 4;
    if (!n) return;
    if (channel == 4) {                 // attributes
        const uint8_t op = d[0];
        if (op == 0x1B || op == 0x1D) {
            if (n >= 3) moved(l, le16(d + 1), d + 3, n - 3);
            if (op == 0x1D) { const uint8_t yes = 0x1E; acl(l, 4, &yes, 1); }
        } else if (op & 1) {            // an answer
            if (l.asked && (op == l.asked + 1 || (op == 1 && n >= 5 && d[1] == l.asked)) && n <= sizeof(l.answer)) { memcpy(l.answer, d, n); l.answerLen = static_cast<int>(n); l.asked = 0; }
        } else if (op == 2) { const uint8_t a[3] = {3, 23, 0}; acl(l, 4, a, 3); }
        else if (!(op & 0x40)) { const uint8_t a[5] = {1, op, n > 1 ? d[1] : static_cast<uint8_t>(0), n > 2 ? d[2] : static_cast<uint8_t>(0), 0x0A}; acl(l, 4, a, 5); } // we offer nothing
    } else if (channel == 5 && n >= 4) { // about the link
        if (d[0] == 0x12 && n >= 12) {
            const uint32_t low = le16(d + 4), high = le16(d + 6), rests = le16(d + 8), limit = le16(d + 10);
            const bool good = low >= 6 && low <= high && high <= 3200 && rests < 500 && limit >= 10 && limit <= 3200 && limit * 8 > (1 + rests) * high * 2;
            const uint8_t a[6] = {0x13, d[1], 2, 0, static_cast<uint8_t>(good ? 0 : 1), 0};
            acl(l, 5, a, 6);
            const BtRadio* r = g_radio;
            if (good && r) {            // the answer to this does not matter
                uint8_t c[17] = {0x13, 0x20, 14};
                put16(c + 3, l.handle); memcpy(c + 5, d + 4, 8);
                r->command(c, 17);
            }
        } else if (d[0] != 1 && d[0] != 0x13) { const uint8_t a[6] = {1, d[1], 2, 0, 0, 0}; acl(l, 5, a, 6); }
    } else if (channel == 6 && n <= 65 && d[0] != 0x0B && d[0] != 0x0E) { // pairing; without "please make it safe" and "a key was pressed"
        if (l.pairIn - l.pairOut < 8) { Message& m = l.pairing[l.pairIn++ % 8]; m.n = static_cast<uint8_t>(n); memcpy(m.d, d, n); }
    }
}

// ---------------------------------------------------------------------------
// Pairing
// ---------------------------------------------------------------------------
enum { SMP_REQUEST = 1, SMP_RESPONSE, SMP_CONFIRM, SMP_RANDOM, SMP_FAILED, SMP_KEY, SMP_KEY_NAME, SMP_IRK, SMP_ADDRESS, SMP_SIGNING, SMP_PUBLIC = 12, SMP_CHECK };
static const char* g_why = "";          // of the last failure
static bool fail(const char* why) { g_why = why; return false; }
static bool tell(Link& l, uint8_t what, const uint8_t* d, uint32_t n) { uint8_t m[66]; m[0] = what; memcpy(m + 1, d, n); return acl(l, 6, m, n + 1); }
static const uint8_t* hear(Link& l, uint8_t what, uint32_t n, uint32_t ms = 30000) { // null: something else came
    if (!until(ms, [&] { return l.pairIn != l.pairOut || !l.used; }) || !l.used || l.pairIn == l.pairOut) { g_why = l.used ? "The device did not answer" : "The device went away"; return nullptr; }
    const Message& m = l.pairing[l.pairOut++ % 8];
    if (m.d[0] == SMP_FAILED) { g_why = m.n > 1 && m.d[1] == 4 ? "The number was not right" : m.n > 1 && m.d[1] == 5 ? "The device does not accept new partners now. Switch its pairing mode on" : "The device refused"; return nullptr; }
    if (m.d[0] != what || m.n != n + 1) { g_why = "The device did not keep to the rules of pairing"; return nullptr; }
    return m.d + 1;
}
static bool refuse(Link& l, uint8_t code, const char* why) { tell(l, SMP_FAILED, &code, 1); return fail(why); }
static bool encrypt(Link& l, const uint8_t* rand, uint16_t ediv, const uint8_t* key) {
    uint8_t c[28];
    put16(c, l.handle); memcpy(c + 2, rand, 8); put16(c + 10, ediv); memcpy(c + 12, key, 16);
    l.encrypted = 0;
    const bool ok = order(0x2019, c, 28) && until(10000, [&] { return l.encrypted || !l.used; }) && l.used && l.encrypted == 1;
    memset(c, 0, sizeof(c));
    return ok;
}
static bool pairWith(Link& l, Bond& b) {
    const Who us = {{g_own[0], g_own[1], g_own[2], g_own[3], g_own[4], g_own[5]}, 1};
    static const uint8_t ZERO[16] = {};
    // We can show a number, want bonding, protection from people in between, and the newer kind; the device gives its key and its address.
    uint8_t ask[7] = {SMP_REQUEST, 0, 0, 1 | 4 | 8, 16, 0, 3}, said[7];
    l.pairOut = l.pairIn;
    if (!tell(l, SMP_REQUEST, ask + 1, 6)) return fail("The device went away");
    const uint8_t* r = hear(l, SMP_RESPONSE, 6);
    if (!r) return false;
    said[0] = SMP_RESPONSE; memcpy(said + 1, r, 6);
    if (said[4] != 16) return refuse(l, 6, "The device only knows weak keys");
    if (said[5] || said[6] & ~3) return refuse(l, 10, "The device did not keep to the rules of pairing");
    const bool newer = said[3] & 8, number = said[1] == 2 || said[1] == 4; // it has keys to type a number
    uint32_t pass = 0;
    if (number) {
        do rng_bytes(reinterpret_cast<uint8_t*>(&pass), 4); while (pass >= 4294000000u);
        pass %= 1000000;
        g_bt.passkey = pass;
        formatText(g_bt.doing, sizeof(g_bt.doing), "Type %06u on the keyboard and press Enter there", pass);
        deskSay(g_bt.doing);
    }
    uint8_t secret[16] = {}, key[16], mine[16], other[16], check[16];
    put16(secret, pass & 0xFFFF); put16(secret + 2, pass >> 16);
    if (!newer) {
        rng_bytes(mine, 16);
        btC1(secret, mine, ask, said, us, l.who, check);
        if (!tell(l, SMP_CONFIRM, check, 16) || !(r = hear(l, SMP_CONFIRM, 16, number ? 60000 : 30000))) return false;
        uint8_t promised[16];
        memcpy(promised, r, 16);
        if (!memcmp(promised, check, 16)) return refuse(l, 4, "Somebody sends back what we say");
        if (!tell(l, SMP_RANDOM, mine, 16) || !(r = hear(l, SMP_RANDOM, 16))) return false;
        memcpy(other, r, 16);
        btC1(secret, other, ask, said, us, l.who, check);
        if (!crypto_equal(check, promised, 16)) return refuse(l, 4, "The number was not right");
        btS1(secret, other, mine, key);
        if (!encrypt(l, ZERO, 0, key)) return fail("The link could not be encrypted");
        if (!(said[6] & 1)) return fail("The device keeps no key");
        if (!(r = hear(l, SMP_KEY, 16))) return false;
        memcpy(b.ltk, r, 16);
        if (!(r = hear(l, SMP_KEY_NAME, 10))) return false;
        b.ediv = le16(r); memcpy(b.rand, r + 2, 8);
    } else {
        uint8_t scalar[32], point[64], ours[64], theirs[64], shared[32], w[32], mac[16];
        do rng_bytes(scalar, 32); while (!ecdh_public(KEY_P256, scalar, point));
        turned(ours, point, 32); turned(ours + 32, point + 32, 32);
        if (!tell(l, SMP_PUBLIC, ours, 64) || !(r = hear(l, SMP_PUBLIC, 64))) return false;
        memcpy(theirs, r, 64);
        if (!memcmp(theirs, ours, 32)) return refuse(l, 4, "Somebody sends back what we say"); // the same X is enough for that
        turned(point, theirs, 32); turned(point + 32, theirs + 32, 32);
        if (!ecdh_shared(KEY_P256, scalar, point, shared)) return refuse(l, 11, "The device sent a wrong key");
        turned(w, shared, 32);
        for (int i = 0; i < (number ? 20 : 1); i++) {
            const uint8_t bit = number ? static_cast<uint8_t>(0x80 | (pass >> i & 1)) : 0;
            uint8_t promised[16];
            rng_bytes(mine, 16);
            if (number) { btF4(ours, theirs, mine, bit, check); if (!tell(l, SMP_CONFIRM, check, 16)) return false; }
            if (!(r = hear(l, SMP_CONFIRM, 16, i ? 30000 : 60000))) return false;
            memcpy(promised, r, 16);
            if (!tell(l, SMP_RANDOM, mine, 16) || !(r = hear(l, SMP_RANDOM, 16))) return false;
            memcpy(other, r, 16);
            btF4(theirs, ours, other, bit, check);
            if (!crypto_equal(check, promised, 16)) return refuse(l, 4, "The number was not right");
        }
        btF5(w, mine, other, us, l.who, mac, b.ltk);
        const uint8_t ioUs[3] = {ask[1], ask[2], ask[3]}, ioThem[3] = {said[1], said[2], said[3]};
        btF6(mac, mine, other, secret, ioUs, us, l.who, check);
        if (!tell(l, SMP_CHECK, check, 16) || !(r = hear(l, SMP_CHECK, 16))) return false;
        btF6(mac, other, mine, secret, ioThem, l.who, us, check);
        if (!crypto_equal(check, r, 16)) return refuse(l, 11, "The keys do not agree");
        memset(scalar, 0, 32); memset(shared, 0, 32); memset(w, 0, 32); memset(mac, 0, 16);
        b.ediv = 0; memset(b.rand, 0, 8);
        if (!encrypt(l, ZERO, 0, b.ltk)) return fail("The link could not be encrypted");
    }
    b.who = l.who;
    b.hasIrk = false;
    if (said[6] & 2) {                  // how to know it again when its address changes
        if (!(r = hear(l, SMP_IRK, 16, 5000))) return false;
        memcpy(b.irk, r, 16);
        b.hasIrk = memcmp(b.irk, ZERO, 16);
        if (!(r = hear(l, SMP_ADDRESS, 7, 5000))) return false;
        b.who.kind = r[0] & 1; memcpy(b.who.address, r + 1, 6);
    }
    memset(key, 0, 16);
    return true;
}

// ---------------------------------------------------------------------------
// What the device offers
// ---------------------------------------------------------------------------
static int question(Link& l, const uint8_t* d, uint32_t n) { // length of the answer in l.answer; 0: refused, -1: none
    l.answerLen = 0;
    l.asked = d[0];
    if (!acl(l, 4, d, n) || !until(10000, [&] { return !l.asked || !l.used; }) || !l.used || l.asked) { l.asked = 0; return -1; }
    return l.answer[0] == 1 ? 0 : l.answerLen;
}
static bool explore(Link& l, Layout& y) {
    struct Char { uint16_t at, value, uuid; uint8_t can; } c[32];
    int chars = 0, k;
    uint16_t first = 0, last = 0;
    memset(static_cast<void*>(&y), 0, sizeof(y));
    const uint8_t size[3] = {2, 247, 0};
    if (question(l, size, 3) < 0) return fail("The device did not answer");
    for (uint32_t from = 1; from < 0xFFFF && !first;) {         // its services: the one for input
        uint8_t q[7] = {0x10, 0, 0, 0xFF, 0xFF, 0, 0x28};
        put16(q + 1, from);
        if ((k = question(l, q, 7)) < 0) return fail("The device did not answer");
        const int each = k > 2 ? l.answer[1] : 0;
        if (each < 6) break;
        uint32_t next = 0x10000;
        for (int i = 2; i + each <= k; i += each) { if (each == 6 && le16(l.answer + i + 4) == 0x1812 && !first) { first = le16(l.answer + i); last = le16(l.answer + i + 2); } next = le16(l.answer + i + 2) + 1u; }
        if (next <= from) break;
        from = next;
    }
    if (!first || last < first) return fail("This device is no keyboard and no mouse");
    for (uint32_t from = first; from <= last && chars < 32;) {  // what belongs to it
        uint8_t q[7] = {8, 0, 0, 0, 0, 3, 0x28};
        put16(q + 1, from); put16(q + 3, last);
        if ((k = question(l, q, 7)) < 0) return fail("The device did not answer");
        const int each = k > 2 ? l.answer[1] : 0;
        if (each < 7) break;
        uint32_t next = 0;
        for (int i = 2; i + each <= k && chars < 32; i += each) { const uint8_t* p = l.answer + i; next = le16(p) + 1u; c[chars++] = {le16(p), le16(p + 3), each == 7 ? le16(p + 5) : static_cast<uint16_t>(0), p[2]}; }
        if (next <= from) break;
        from = next;
    }
    static uint8_t map[1024];           // how to read its reports
    uint32_t mapLen = 0;
    for (int i = 0; i < chars && !mapLen; i++) if (c[i].uuid == 0x2A4B) for (;;) {
        uint8_t q[5] = {static_cast<uint8_t>(mapLen ? 12 : 10)};
        put16(q + 1, c[i].value); put16(q + 3, mapLen);
        if ((k = question(l, q, mapLen ? 5 : 3)) < 0) return fail("The device did not answer");
        if (k <= 1) break;
        const uint32_t got = static_cast<uint32_t>(k) - 1 < sizeof(map) - mapLen ? static_cast<uint32_t>(k) - 1 : static_cast<uint32_t>(sizeof(map)) - mapLen;
        memcpy(map + mapLen, l.answer + 1, got);
        mapLen += got;
        if (got < 22 || mapLen == sizeof(map)) break;
    }
    btLayout(y, map, mapLen);
    if (!y.fields && !y.hasExtra) return fail("Its keys and movements are of an unknown kind");
    uint16_t tellMe[12];                // where to ask for the reports
    for (int i = 0; i < chars && y.reports < 12; i++) if (c[i].uuid == 0x2A4D && c[i].can & 0x10) {
        const uint32_t end = i + 1 < chars ? c[i + 1].at - 1u : last;
        uint16_t about = 0, sw = 0;
        for (uint32_t from = c[i].value + 1u; from <= end;) {
            uint8_t q[5] = {4};
            put16(q + 1, from); put16(q + 3, end);
            if ((k = question(l, q, 5)) < 0) return fail("The device did not answer");
            if (k < 6 || l.answer[1] != 1) break;
            uint32_t next = 0;
            for (int p = 2; p + 4 <= k; p += 4) { const uint16_t h = le16(l.answer + p), u = le16(l.answer + p + 2); if (u == 0x2902) sw = h; else if (u == 0x2908) about = h; next = h + 1u; }
            if (next <= from) break;
            from = next;
        }
        if (!sw) continue;
        uint8_t id = 0, q[3] = {10};
        if (about) { put16(q + 1, about); k = question(l, q, 3); if (k < 0) return fail("The device did not answer"); if (k >= 3) { if (l.answer[2] != 1) continue; id = l.answer[1]; } }
        tellMe[y.reports] = sw;
        y.report[y.reports++] = {c[i].value, id};
    }
    if (!y.reports) return fail("The device offers no reports");
    for (int i = 0; i < y.reports; i++) { uint8_t q[5] = {18, 0, 0, 1, 0}; put16(q + 1, tellMe[i]); if (question(l, q, 5) < 0) return fail("The device did not answer"); }
    return true;
}

// ---------------------------------------------------------------------------
// Links
// ---------------------------------------------------------------------------
static bool scan(bool on) {
    static int now = -1;                // -1: off
    const int want = on ? g_bt.searching : -1;
    if (want == now && g_bt.state == BtView::ON) return true;
    const uint8_t off[2] = {0, 0}, yes[2] = {1, 0};
    if (now >= 0) order(0x200C, off, 2);
    now = -1;
    if (!on) return true;
    const uint8_t how[7] = {static_cast<uint8_t>(want), 0x60, 0, static_cast<uint8_t>(want ? 0x50 : 0x30), 0, 1, 0}; // asks for names only when the user searches
    if (!order(0x200B, how, 7) || !order(0x200C, yes, 2)) return false;
    now = want;
    return true;
}
static void hangUp(Link& l) {
    uint8_t c[3];
    if (!l.used) return;
    put16(c, l.handle); c[2] = 0x13;
    order(0x0406, c, 3);
    until(1500, [&] { return !l.used; });
    if (l.used) drop(l);
}
static Link* callUp(const Who& who, int bond) {
    Link* l = nullptr;
    for (Link& k : g_link) if (!k.used) l = &k;
    if (!l) { g_why = "Too many devices are connected"; return nullptr; }
    scan(false);
    uint8_t c[25] = {0x60, 0, 0x60, 0, 0, who.kind};
    memcpy(c + 6, who.address, 6);
    c[12] = 1;                          // with our made-up address
    put16(c + 13, 12); put16(c + 15, 24); put16(c + 17, 0); put16(c + 19, 400); // every 15 to 30 ms; lost after 4 s
    g_new.wait = true; g_new.done = false;
    if (!order(0x200D, c, 25)) { g_new.wait = false; g_why = "The adapter did not start the call"; return nullptr; }
    if (!until(6000, [] { return g_new.done; })) { order(0x200E, nullptr, 0); until(1000, [] { return g_new.done; }); }
    g_new.wait = false;
    if (!g_new.done || g_new.status || gone()) { g_why = "The device did not answer"; return nullptr; }
    memset(static_cast<void*>(l), 0, sizeof(*l));
    l->handle = g_new.handle; l->who = who; l->bond = bond; l->used = true;
    return l;
}
static void showBonds() {
    int n = 0;
    for (int i = 0; i < BONDS; i++) if (g_bond[i].used) {
        BtDevice& d = g_bt.mine[n++];
        memcpy(d.address, g_bond[i].who.address, 6); d.kind = g_bond[i].who.kind;
        copyText(d.name, sizeof(d.name), g_bond[i].name);
        d.keyboard = g_bond[i].keyboard; d.mouse = g_bond[i].mouse; d.linked = false;
        for (const Link& l : g_link) if (l.used && l.ready && l.bond == i) d.linked = true;
    }
    g_bt.mineCount = n;
}

// ---- What is paired, as a file that the encrypted storage keeps; only root can read it ----
static const char FILE_NAME[] = "/etc/mrhakos/bluetooth";
static void hex(Buffer& b, const uint8_t* d, int n) { for (int i = 0; i < n; i++) appendFormat(b, "%02x", d[i]); b.append(" "); }
static void save() {
    AsRoot root;
    Buffer b;
    hex(b, g_own, 6);
    b.append("\n");
    for (const Bond& k : g_bond) if (k.used) {
        const uint8_t flags = static_cast<uint8_t>((k.who.kind & 1) | k.hasIrk << 1 | k.keyboard << 2 | k.mouse << 3);
        hex(b, k.who.address, 6); hex(b, &flags, 1); hex(b, k.ltk, 16); hex(b, k.irk, 16); hex(b, k.rand, 8);
        const uint8_t e[2] = {static_cast<uint8_t>(k.ediv), static_cast<uint8_t>(k.ediv >> 8)};
        hex(b, e, 2);
        appendFormat(b, "%s\n", k.name);
    }
    g_fs.mkdir("/etc/mrhakos", true);
    if (!g_fs.write(FILE_NAME, b.text(), b.len)) g_fs.chmod(g_fs.find(FILE_NAME), 0600);
    memset(b.data, 0, b.len);
    b.release();
}
static bool unhex(const char*& p, uint8_t* to, int n) {
    auto digit = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
    for (int i = 0; i < n; i++) { const int a = digit(p[0]), b = a < 0 ? -1 : digit(p[1]); if (b < 0) return false; to[i] = static_cast<uint8_t>(a << 4 | b); p += 2; }
    if (*p != ' ') return false;
    p++;
    return true;
}
static volatile bool g_reload = true;
void btLoad() { g_reload = true; }
static void load() {
    g_reload = false;
    AsRoot root;
    Buffer b;
    if (!g_fs.read(FILE_NAME, b)) {
        const char* p = b.text();
        uint8_t own[6];
        int n = 0;
        if (unhex(p, own, 6)) {
            memcpy(g_own, own, 6);
            for (Bond& k : g_bond) { kfree(k.layout); memset(static_cast<void*>(&k), 0, sizeof(k)); }
            while (*p && n < BONDS) {
                if (*p == '\n') { p++; continue; }
                Bond& k = g_bond[n];
                uint8_t flags, e[2];
                if (!unhex(p, k.who.address, 6) || !unhex(p, &flags, 1) || !unhex(p, k.ltk, 16) || !unhex(p, k.irk, 16) || !unhex(p, k.rand, 8) || !unhex(p, e, 2)) break;
                k.who.kind = flags & 1; k.hasIrk = flags >> 1 & 1; k.keyboard = flags >> 2 & 1; k.mouse = flags >> 3 & 1; k.ediv = le16(e);
                size_t c = 0;
                for (; *p && *p != '\n'; p++) if (c + 1 < sizeof(k.name)) k.name[c++] = *p;
                k.name[c] = '\0';
                k.used = true;
                n++;
            }
        }
        if (b.data) memset(b.data, 0, b.len);
    }
    b.release();
    if ((g_own[5] & 0xC0) != 0xC0) { rng_bytes(g_own, 6); g_own[5] |= 0xC0; } // new at every start until something is paired
    showBonds();
}

// ---- One device from the call to its first report ----
static void begin(const BtDevice& d) {
    formatText(g_bt.doing, sizeof(g_bt.doing), "Pairing with %s", d.name[0] ? d.name : "the device");
    int slot = 0;
    while (slot < BONDS && g_bond[slot].used) slot++;
    Who who;
    memcpy(who.address, d.address, 6); who.kind = d.kind;
    Bond b;
    memset(static_cast<void*>(&b), 0, sizeof(b));
    copyText(b.name, sizeof(b.name), d.name[0] ? d.name : d.keyboard ? "Keyboard" : d.mouse ? "Mouse" : "Bluetooth device");
    Layout* y = static_cast<Layout*>(kmallocAny(sizeof(Layout)));
    Link* l = nullptr;
    g_why = "Not enough memory";
    bool ok = false;
    if (slot == BONDS) g_why = "Eight devices are paired already. Forget one first";
    else if (y && (l = callUp(who, slot))) {
        ok = pairWith(*l, b) && explore(*l, *y);
        g_bt.passkey = 0xFFFFFFFF;
        if (ok) {
            b.keyboard = b.mouse = false;
            for (int i = 0; i < y->fields; i++) { if (y->field[i].part == IS_KEYS || y->field[i].part == IS_KEYBITS) b.keyboard = true; if (y->field[i].part == IS_X) b.mouse = true; }
            b.used = true; b.layout = y;
            g_bond[slot] = b;
            l->layout = y; l->ready = l->used;
            for (int i = 0; i < g_bt.seenCount; i++) if (!memcmp(g_bt.seen[i].address, d.address, 6)) { for (int k = i + 1; k < g_bt.seenCount; k++) g_bt.seen[k - 1] = g_bt.seen[k]; g_bt.seenCount--; break; }
            save();
        } else hangUp(*l);
    }
    memset(static_cast<void*>(b.ltk), 0, 16);
    if (!ok) kfree(y);
    formatText(g_bt.doing, sizeof(g_bt.doing), ok ? "%s is connected" : "%s", ok ? g_bond[slot].name : g_why);
    logText(g_bt.doing);
    deskSay(g_bt.doing);
    showBonds();
}
static void again(const Who& who, int slot) { // somebody we know has woken up
    Bond& b = g_bond[slot];
    Link* l = b.used ? callUp(who, slot) : nullptr;
    if (!l) return;
    if (!encrypt(*l, b.rand, b.ediv, b.ltk)) {
        const bool first = !b.restUntil;
        b.restUntil = (timerMillis() + (l->encryptWhy == 6 ? 60000 : 5000)) | 1; // no hurry to try that again
        if (first && l->encryptWhy == 6) { formatText(g_bt.doing, sizeof(g_bt.doing), "%s has forgotten this computer. Forget it here and pair it again", b.name); logText(g_bt.doing); deskSay(g_bt.doing); }
        hangUp(*l);
        return;
    }
    b.restUntil = 0;
    if (!b.layout) {
        Layout* y = static_cast<Layout*>(kmallocAny(sizeof(Layout)));
        if (!y || !explore(*l, *y)) { kfree(y); hangUp(*l); return; }
        b.layout = y;
    }
    l->layout = b.layout; l->ready = l->used;
    if (l->ready) { char t[64]; formatText(t, sizeof(t), "%s is connected", b.name); logText(t); deskSay(t); }
    showBonds();
}

// ---------------------------------------------------------------------------
// Starting the adapter
// ---------------------------------------------------------------------------
static bool pieces(uint8_t kind, const uint8_t* d, uint32_t n) { // of Intel's program
    uint8_t c[253];
    c[0] = kind;
    for (uint32_t at = 0; at < n;) {
        const uint32_t k = n - at < 252 ? n - at : 252;
        memcpy(c + 1, d + at, k);
        if (!order(0xFC09, c, k + 1, 3000)) return false;
        at += k;
    }
    return true;
}
static bool intelStart() {
    if (!order(0xFC05, nullptr, 0) || g_reply.n < 10 || g_reply.d[1] != 0x37) { logText("Intel's adapter does not tell its version; it may be too new"); return true; } // it may work as it is
    const uint8_t variant = g_reply.d[2], revision = g_reply.d[3], program = g_reply.d[4], number = g_reply.d[5];
    char t[96];
    formatText(t, sizeof(t), "Intel adapter %u-%u-%u, program %02x", variant, revision, number, program);
    logText(t);
    if (program == 0x06) {
        if (!order(0xFC0D, nullptr, 0) || g_reply.n < 6) return fail("Intel's adapter did not answer");
        char name[40];
        if (variant <= 0x0C) formatText(name, sizeof(name), "ibt-%u-%u.sfi", variant, le16(g_reply.d + 4)); else formatText(name, sizeof(name), "ibt-%u-%u-%u.sfi", variant, revision, number);
        // The same file under several names is packed only once.
        if (variant == 18) formatText(name, sizeof(name), "ibt-17-%u-%u.sfi", revision, number);
        else if (variant == 19) copyText(name, sizeof(name), "ibt-19-0-4.sfi");
        else if (variant == 20 && number == 3) copyText(name, sizeof(name), "ibt-20-0-3.sfi");
        Buffer f;
        static char why[96];
        if (!FirmwareLoader::loadAll(name, f) || f.len < 1024) { f.release(); formatText(why, sizeof(why), "Intel's file %s is missing. Run make wifi-firmware before building", name); return fail(why); }
        const uint8_t* d = reinterpret_cast<const uint8_t*>(f.data);
        const uint32_t n = static_cast<uint32_t>(f.len);
        uint32_t start = 0;
        g_vendor.came = false;
        bool ok = pieces(0, d, 128) && pieces(3, d + 128, 256) && pieces(2, d + 388, 256); // head, key, signature; the adapter checks it
        for (uint32_t at = 644, k = 0; ok && at + k + 3 <= n;) {    // made of commands; a piece ends where both a command ends and the length is a multiple of 4
            const uint8_t* c = d + at + k;
            const uint32_t whole = 3u + c[2];
            if (whole > n - at - k) { ok = false; break; }
            if (le16(c) == 0xFC0E && c[2] >= 4) start = le32(c + 3);
            k += whole;
            if (!(k & 3)) { ok = pieces(1, d + at, k); at += k; k = 0; }
        }
        f.release();
        ok = ok && until(5000, [] { return g_vendor.came; }) && g_vendor.kind == 6 && !g_vendor.d[0];
        if (!ok) return fail("Intel's adapter did not accept its program");
        uint8_t reset[11] = {0x01, 0xFC, 8, 0, 1, 0, 1};
        for (int i = 0; i < 4; i++) reset[7 + i] = static_cast<uint8_t>(start >> 8 * i);
        g_vendor.came = false;
        const BtRadio* r = g_radio;
        ok = r && r->command(reset, 11) && until(3000, [] { if (g_vendor.came && g_vendor.kind != 2) g_vendor.came = false; return g_vendor.came; });
        if (!ok) return fail("Intel's adapter did not start its program");
        logText("Intel's program runs");
    }
    const uint8_t mask[8] = {0x87, 0x0C};
    order(0xFC52, mask, 8);
    return true;
}
static bool intel() { g_loading = true; const bool ok = intelStart(); g_loading = false; return ok; }
static bool start() {
    const BtRadio* r = g_radio;
    memset(g_in, 0, sizeof(g_in));
    g_loading = false;
    g_why = "The adapter does not answer";
    if (r->vendor == 0x8087 && !intel()) return false;
    if (!order(0x0C03, nullptr, 0, 5000)) return fail(r->vendor == 0x8087 ? "Intel's adapter does not answer" : "The adapter does not answer. It may need a file of its maker, which MrHakOS does not have");
    const uint8_t mask[8] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x9F, 0, 0x20}, few[8] = {3}, both[2] = {1, 0};
    order(0x0C01, mask, 8);
    order(0x0C6D, both, 2);
    if (!order(0x2001, few, 8) || !order(0x2002, nullptr, 0) || g_reply.n < 4) return fail("This adapter does not know Bluetooth Low Energy");
    g_most = le16(g_reply.d + 1); g_room = g_reply.d[3];
    if ((!g_most || !g_room) && order(0x1005, nullptr, 0) && g_reply.n >= 8) { g_most = le16(g_reply.d + 1); g_room = le16(g_reply.d + 4); }
    if (g_most < 27 || !g_room) return fail("The adapter does not say how much it can hold");
    return order(0x2005, g_own, 6) || fail("The adapter did not take its address");
}

// ---------------------------------------------------------------------------
// The task
// ---------------------------------------------------------------------------
static struct { volatile bool search, pair, forget; uint8_t address[6]; } g_wish;
void btSearch() { g_wish.search = true; }
void btPair(const uint8_t* a) { if (g_wish.pair || g_wish.forget) return; memcpy(g_wish.address, a, 6); g_wish.pair = true; }
void btForget(const uint8_t* a) { if (g_wish.pair || g_wish.forget) return; memcpy(g_wish.address, a, 6); g_wish.forget = true; }

static void forgetIt() {
    for (int i = 0; i < BONDS; i++) if (g_bond[i].used && !memcmp(g_bond[i].who.address, g_wish.address, 6)) {
        for (Link& l : g_link) if (l.used && l.bond == i) hangUp(l);
        kfree(g_bond[i].layout);
        memset(static_cast<void*>(&g_bond[i]), 0, sizeof(Bond));
        save();
        bool any = false;
        for (const Bond& b : g_bond) any = any || b.used;
        if (!any) { AsRoot root; g_fs.remove(FILE_NAME, false); g_own[5] = 0; g_reload = true; } // nobody needs to know us any more: a new address
    }
    g_wish.forget = false;
    showBonds();
}
static void run() {                     // while the adapter is there and wanted
    while (!gone()) {
        pump();
        if (g_reload) { for (Link& l : g_link) hangUp(l); load(); scan(false); if (!order(0x2005, g_own, 6)) return; }
        if (g_wish.search) { g_wish.search = false; g_bt.seenCount = 0; g_bt.searching = true; g_searchUntil = timerMillis() + 20000; g_bt.doing[0] = '\0'; }
        if (g_bt.searching && static_cast<int32_t>(timerMillis() - g_searchUntil) >= 0) { g_bt.searching = false; if (!g_bt.seenCount) copyText(g_bt.doing, sizeof(g_bt.doing), "Nothing was found. Is the device in its pairing mode?"); }
        if (g_wish.forget) forgetIt();
        if (g_wish.pair) {
            for (int i = 0; i < g_bt.seenCount; i++) if (!memcmp(g_bt.seen[i].address, g_wish.address, 6)) {
                const BtDevice d = g_bt.seen[i];
                g_bt.busy = true; g_bt.searching = false;
                begin(d);
                g_bt.passkey = 0xFFFFFFFF; g_bt.busy = false;
                break;
            }
            g_wish.pair = false;
        }
        if (g_call.set) { again(g_call.who, g_call.bond); g_call.set = false; }
        int linked = 0, known = 0;
        for (const Link& l : g_link) linked += l.used;
        for (const Bond& b : g_bond) known += b.used;
        static int shown = 0;
        if (linked != shown) { shown = linked; showBonds(); }
        if (!scan(g_bt.searching || (known > linked && linked < LINKS))) return;
        cpuRelax();
    }
}
static void btTask(void*) {
    for (;;) {
        for (const uint32_t t = timerMillis(); timerMillis() - t < 100;) cpuRelax();
        if (g_reload) load();
        if (g_wish.forget) forgetIt();
        g_wish.pair = g_wish.search = false;
        if (!g_radio) { g_bt.state = BtView::NONE; g_lost = false; continue; }
        if (!g_btOn) { g_bt.state = BtView::OFF; continue; }
        if (g_bt.state == BtView::BROKEN) continue;     // until it is switched off and on again
        g_bt.state = BtView::STARTING;
        g_lost = false;
        g_call.set = false;
        if (start()) {
            logText("ready");
            g_bt.state = BtView::ON;
            run();
        } else if (g_btOn && g_radio) { copyText(g_bt.problem, sizeof(g_bt.problem), g_why); logText(g_why); }
        const bool wanted = g_btOn && g_radio && !g_lost;
        for (Link& l : g_link) if (l.used) drop(l);
        g_bt.searching = g_bt.busy = false;
        if (g_radio) { const uint8_t reset[3] = {0x03, 0x0C, 0}; g_radio->command(reset, 3); } // silence
        showBonds();
        if (wanted) { g_bt.state = BtView::BROKEN; if (!g_bt.problem[0]) copyText(g_bt.problem, sizeof(g_bt.problem), "The adapter stopped answering"); }
        else { g_bt.state = g_radio ? BtView::OFF : BtView::NONE; g_bt.problem[0] = '\0'; }
    }
}
void btOffer(const BtRadio* r) {
    static bool started = false;
    g_radio = r;
    if (!r) return;
    char t[64];
    formatText(t, sizeof(t), "adapter %04x:%04x", r->vendor, r->product);
    logText(t);
    if (!started) { started = true; taskStart(btTask, nullptr, "bluetooth", 64u << 10); }
}

// ---------------------------------------------------------------------------
// The command
// ---------------------------------------------------------------------------
static void list(const BtDevice* d, int n, int from) {
    for (int i = 0; i < n; i++) out("  %d  %02x:%02x:%02x:%02x:%02x:%02x  %s%s\n", from + i, d[i].address[5], d[i].address[4], d[i].address[3], d[i].address[2], d[i].address[1], d[i].address[0], d[i].name[0] ? d[i].name : d[i].keyboard ? "Keyboard" : d[i].mouse ? "Mouse" : "no name", d[i].linked ? ", connected" : "");
}
static bool ready() { // switched on and started
    if (g_bt.state == BtView::NONE) { err("bluetooth: there is no adapter\n"); return false; }
    if (!g_btOn) { err("bluetooth: it is off. Switch it on with bluetooth on\n"); return false; }
    for (const uint32_t t = timerMillis(); g_bt.state != BtView::ON && g_bt.state != BtView::BROKEN && timerMillis() - t < 20000;) if (interruptRequested()) return false; else cpuRelax();
    if (g_bt.state == BtView::ON) return true;
    err("bluetooth: %s\n", g_bt.state == BtView::BROKEN ? g_bt.problem : "the adapter does not start");
    return false;
}
int cmdBluetooth(int argc, char** argv) {
    const char* what = argc > 1 ? argv[1] : "";
    uint32_t n = 0;
    if (argc == 1) {
        static const char* const STATE[] = {"no adapter", "off", "starting", "on", "does not work"};
        outLabel("Bluetooth"); out("%s%s%s\n", STATE[g_bt.state], g_bt.state == BtView::BROKEN ? ": " : "", g_bt.state == BtView::BROKEN ? g_bt.problem : "");
        if (g_bt.mineCount) { out("Paired:\n"); list(g_bt.mine, g_bt.mineCount, 1); }
        if (g_bt.seenCount) { out("Found:\n"); list(g_bt.seen, g_bt.seenCount, 1); }
        return 0;
    }
    if (argc == 2 && !strcmp(what, "on")) { if (g_bt.state == BtView::BROKEN) { g_btOn = false; for (const uint32_t t = timerMillis(); g_bt.state == BtView::BROKEN && timerMillis() - t < 1000;) { g_bt.state = BtView::OFF; cpuRelax(); } } g_btOn = true; return ready() ? 0 : 1; }
    if (argc == 2 && !strcmp(what, "off")) { g_btOn = false; return 0; }
    if (argc == 2 && !strcmp(what, "search")) {
        if (!ready()) return 1;
        out("Searching for 20 seconds. Switch the pairing mode of the device on.\n");
        btSearch();
        for (const uint32_t t = timerMillis(); (g_wish.search || g_bt.searching) && timerMillis() - t < 25000; cpuRelax()) if (interruptRequested()) return 130;
        if (g_bt.seenCount) { list(g_bt.seen, g_bt.seenCount, 1); out("Pair one with bluetooth pair NUMBER\n"); } else out("%s\n", g_bt.doing);
        return 0;
    }
    if (argc == 3 && !strcmp(what, "pair") && parseNumber(argv[2], &n, 12)) {
        if (!ready()) return 1;
        if (!n || static_cast<int>(n) > g_bt.seenCount) { err("bluetooth: there is no number %u. Search first\n", n); return 1; }
        g_bt.doing[0] = '\0';
        const int before = g_bt.mineCount;
        btPair(g_bt.seen[n - 1].address);
        char said[96] = "";
        while (g_wish.pair && !interruptRequested()) { if (strcmp(said, g_bt.doing)) { copyText(said, sizeof(said), g_bt.doing); out("%s\n", said); } cpuRelax(); }
        if (strcmp(said, g_bt.doing)) out("%s\n", g_bt.doing);
        return g_bt.mineCount > before ? 0 : 1;
    }
    if (argc == 3 && !strcmp(what, "forget") && parseNumber(argv[2], &n, 8)) {
        if (!n || static_cast<int>(n) > g_bt.mineCount) { err("bluetooth: there is no number %u\n", n); return 1; }
        btForget(g_bt.mine[n - 1].address);
        for (const uint32_t t = timerMillis(); g_wish.forget && timerMillis() - t < 5000;) cpuRelax();
        return 0;
    }
    return usageError("bluetooth");
}
