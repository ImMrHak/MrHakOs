#include <tormode.hpp>
#include <clock.hpp>
#include <crypto.hpp>
#include <interrupts.hpp>
#include <onion.hpp>
#include <serial.hpp>
#include <shell.hpp>
#include <string.hpp>
#include <task.hpp>
#include <text.hpp>

typedef void (*Progress)(const char* text);
static bool g_on = false;
bool g_torOnce = false;             // task-local: Tor for one command while the mode is off
bool g_torQuiet = false;
bool torModeActive() { return g_on || g_torOnce; }

static void log(const char* a, const char* b = "", const char* c = "") {
    Serial::writeString("[tor] "); Serial::writeString(a); Serial::writeString(b); Serial::writeString(c); Serial::writeString("\n");
}
static void tell(Progress p, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
static void tell(Progress p, const char* fmt, ...) {
    if (!p) return;
    char t[160];
    va_list ap;
    va_start(ap, fmt);
    formatTextV(t, sizeof(t), fmt, ap);
    va_end(ap);
    p(t);
}
static void note(const char* text) { if (!g_torQuiet) err("%s", text); }

void torDescribeRelay(const char* role, const TorRelay& r, Progress print) { tell(print, "  %s: %s %s:%u\n", role, r.nickname, ipText(r.ip), r.orPort); }

// ---------------------------------------------------------------------------
// Relay list and guard
// ---------------------------------------------------------------------------
static Mutex g_dirLock;
static TorDirectory g_dir;
static uint32_t g_dirMs = 0;
static int g_exitSlot = 0;          // a different exit for every circuit
static uint32_t g_usedExits[16];    // recent exit addresses, not reused
static int g_usedExitPos = 0;

static Mutex g_linkLock;
static TorLink* g_link = nullptr;
static int g_guardSlot = 0;         // stay on one guard unless it fails
static bool g_guardWorked = false;  // keep it across relay-list refreshes
static uint8_t g_guardId[20];
static uint8_t g_guardKey[32];
static bool g_haveKey = false;      // for g_dir.guard[g_guardSlot]

TorDirectory* torDirectory(Progress progress, bool reload) {
    Locked hold(g_dirLock);
    if (!hold.ok) return nullptr;
    if (!reload && g_dir.ready && timerMillis() - g_dirMs < 3600000u && clockUnixTime() < g_dir.validUntil + 86400) return &g_dir;
    tell(progress, "  Downloading the Tor relay list (about 4 MB)...\n");
    TorDirectory* fresh = static_cast<TorDirectory*>(kmalloc(sizeof(TorDirectory)));
    if (!fresh) return nullptr;
    memset(fresh, 0, sizeof(*fresh));
    bool ok = torFetchDirectory(fresh, progress, g_guardWorked ? g_guardId : nullptr);
    if (ok) {
        g_dir = *fresh;
        g_dirMs = timerMillis();
        g_exitSlot = g_guardSlot = 0;
        g_haveKey = false;
    } else if (!interruptRequested()) tell(progress, "  No directory authority returned a usable relay list\n");
    kfree(fresh);
    return ok ? &g_dir : nullptr;
}

static void nextGuard() { g_guardSlot = (g_guardSlot + 1) % TorDirectory::GUARDS; g_haveKey = false; }
static void dropLink() { if (g_link) g_link->close(); g_link = nullptr; }

// The connection to the guard, opened if there is none. Sets *offline when the
// trouble is our own network.
static TorLink* guardLink(Progress progress, bool* offline) {
    Locked hold(g_linkLock);
    *offline = false;
    if (!hold.ok) return nullptr;
    if (g_link && g_link->alive()) return g_link;
    dropLink();
    TorRelay guard = g_dir.guard[g_guardSlot];
    if (!g_haveKey) {
        if (!torFetchNtorKey(guard, g_guardKey, offline)) {
            if (interruptRequested()) return nullptr;
            if (*offline) { tell(progress, "  Network appears to be down\n"); return nullptr; }
            tell(progress, "  Guard key not available; trying another guard\n");
            nextGuard();
            return nullptr;
        }
        g_haveKey = true;
    }
    const char* stage;
    g_link = TorLink::open(guard, &stage);
    if (g_link) return g_link;
    if (!interruptRequested()) {
        tell(progress, "  Guard failed at %s; trying another guard\n", stage);
        log("guard failed: ", stage);
        nextGuard();
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// Building circuits
// ---------------------------------------------------------------------------
static bool pickPath(TorRelay path[3], Progress progress) {
    Locked hold(g_dirLock);
    if (!hold.ok) return false;
    for (int round = 0; round < 2; round++) {
        // Every sampled exit was used: draw a fresh random set.
        if (!torDirectory(progress, g_dir.ready && g_exitSlot >= TorDirectory::EXITS)) return false;
        path[0] = g_link && g_link->alive() ? g_link->guard : g_dir.guard[g_guardSlot];
        bool haveExit = false;
        while (!haveExit && g_exitSlot < TorDirectory::EXITS) {
            path[2] = g_dir.exit[g_exitSlot++];
            haveExit = !torRelaysConflict(path[0], path[2]);
            for (uint32_t ip : g_usedExits) if (ip == path[2].ip) haveExit = false;
        }
        if (!haveExit) continue;
        uint8_t first;
        rng_bytes(&first, 1);
        for (int i = 0; i < TorDirectory::MIDDLES; i++) {
            path[1] = g_dir.middle[(first + i) % TorDirectory::MIDDLES];
            if (!torRelaysConflict(path[1], path[0]) && !torRelaysConflict(path[1], path[2])) return true;
        }
        dropLink();
        nextGuard();
    }
    return false;
}

static TorCircuit* build(Progress progress) {
    // Relays go away all the time, so try a few different paths. The guard only
    // changes when the guard itself fails; middle and exit change every time.
    static const char* const HOP[3] = {"guard", "middle", "exit"};
    uint32_t start = timerMillis();
    for (int attempt = 0; attempt < 8 && timerMillis() - start < 90000 && !interruptRequested(); attempt++) {
        TorRelay path[3];
        bool offline;
        if (!pickPath(path, progress)) break;
        TorLink* link = guardLink(progress, &offline);
        if (!link) { if (offline) return nullptr; continue; }
        path[0] = link->guard;
        if (torRelaysConflict(path[0], path[1]) || torRelaysConflict(path[0], path[2])) continue;
        tell(progress, "  Building circuit (3 hops, random relays)\n");
        torDescribeRelay("Guard ", path[0], progress);
        torDescribeRelay("Middle", path[1], progress);
        torDescribeRelay("Exit  ", path[2], progress);
        TorCircuit* c = TorCircuit::create(link, g_guardKey, 9000);
        if (!c) {
            if (interruptRequested()) break;
            tell(progress, "  Guard refused the circuit; trying another guard\n");
            log("guard failed: no circuit");
            Locked hold(g_linkLock);
            if (g_link == link) { dropLink(); nextGuard(); }
            continue;
        }
        // Each relay's key is asked of the relay before it, inside the circuit.
        // Only the guard is ever looked up in the clear, so an observer of this
        // connection never learns the middle or exit, nor the guard the exit.
        uint8_t key[32];
        bool family[3][3] = {};
        const char* problem = nullptr;
        int hop = 1;
        for (; hop < 3; hop++) {
            if (!torFetchNtorKeyVia(*c, path[hop], key, path, family[hop])) { problem = "key not available"; break; }
            // Never use two relays that declare each other as one operator's
            // family. The guard's side is only needed when the other one claims it.
            uint8_t unused[32];
            if (family[hop][0] && !torFetchNtorKeyVia(*c, path[0], unused, path, family[0])) family[0][hop] = true;
            for (int i = 0; i < hop; i++) if (family[i][hop] && family[hop][i]) problem = "same operator as another hop";
            if (problem) break;
            if (!c->extend(path[hop], key, 8000)) { problem = "did not answer"; break; }
            log(hop == 1 ? "EXTEND2 middle hop established" : "EXTEND2 exit hop established");
        }
        if (problem) {
            c->close();
            if (interruptRequested()) break;
            tell(progress, "  Trying another path (%s: %s)\n", HOP[hop], problem);
            log("path failed at ", HOP[hop]);
            continue;
        }
        log("3-hop circuit established");
        tell(progress, "  Circuit is up\n");
        g_usedExits[g_usedExitPos] = path[2].ip;
        g_usedExitPos = (g_usedExitPos + 1) % 16;
        memcpy(g_guardId, path[0].id, 20);
        g_guardWorked = true;
        return c;
    }
    if (!interruptRequested()) tell(progress, "  Could not build a circuit\n");
    return nullptr;
}

// ---------------------------------------------------------------------------
// Pool: the circuit in use and a spare built ahead of time. A replaced circuit
// lives on until its last stream ends.
// ---------------------------------------------------------------------------
// The browser has a circuit of its own for every site: see g_torSite.
struct Slot { uint32_t key; TorCircuit* circuit; bool used; uint32_t firstMs, lastMs; };
static Slot g_slots[24];            // the first one is for everything without a key
uint32_t g_torSite = 0;             // task-local
static int g_browsers = 0;
static TorCircuit* g_spare = nullptr;
static bool g_building = false;
static uint32_t g_spareFailMs = 0;
// Tor retires a circuit 10 minutes after first use; `tor rotate` changes that.
static uint32_t g_rotateMs = 600000u; // 0 = new circuit for every request

static void retire(TorCircuit* c) {
    if (!c) return;
    for (Slot& s : g_slots) if (s.circuit == c) s.circuit = nullptr;
    if (c == g_spare) g_spare = nullptr;
    if (!c->streams) c->close();
}
// The place of this task's site. Can move while waiting: always ask again.
static Slot& mine() {
    if (!g_torSite) return g_slots[0];
    Slot* old = &g_slots[1];
    for (Slot& s : g_slots) {
        if (&s == g_slots) continue;
        if (s.key == g_torSite) return s;
        if (!s.circuit ? old->circuit || !s.key : old->circuit && s.lastMs < old->lastMs) old = &s;
    }
    retire(old->circuit);
    *old = {g_torSite, nullptr, false, 0, timerMillis()};
    return *old;
}
static TorCircuit*& current() { return mine().circuit; }
static bool inUse(const TorCircuit* c) { for (const Slot& s : g_slots) if (s.circuit == c) return true; return c == g_spare; }
static void prune() {
    for (Slot& s : g_slots) if (s.circuit && (!s.circuit->alive() || (s.key && !s.circuit->streams && timerMillis() - s.lastMs > 600000))) retire(s.circuit);
    if (g_spare && !g_spare->alive()) retire(g_spare);
}
static void closeAll() {
    onionForget(0, true);
    for (Slot& s : g_slots) retire(s.circuit);
    retire(g_spare);
    dropLink();
}
static void setCurrent(TorCircuit* c) {
    if (c == current()) return;
    retire(current());
    Slot& s = mine();
    s.circuit = c;
    s.used = false;
}

// A circuit nobody uses yet; the caller owns it. Waits for one being built.
static TorCircuit* claim(Progress progress) {
    for (;;) {
        prune();
        if (g_spare) { TorCircuit* c = g_spare; g_spare = nullptr; return c; }
        if (!g_building) break;
        if (interruptRequested()) return nullptr;
        cpuRelax();
    }
    g_building = true;
    TorCircuit* c = build(progress);
    g_building = false;
    if (c && !torModeActive()) { c->close(); c = nullptr; }
    return c;
}
static void unclaim(TorCircuit* c) {
    if (g_spare || !c->alive() || c->streams || !(g_on || g_browsers)) retire(c);
    else g_spare = c;
}
static void spareTask(void*) {
    g_torOnce = false;
    TorCircuit* c = build(nullptr);
    g_building = false;
    if (!c) g_spareFailMs = timerMillis() | 1;
    else unclaim(c);
}
static void wantSpare() {
    prune();
    if (!(g_on || g_browsers) || g_spare || g_building || (g_spareFailMs && timerMillis() - g_spareFailMs < 30000)) return;
    g_building = true;
    if (!taskStart(spareTask, nullptr, "tor-spare")) g_building = false;
}

static const char* reasonText(const TorStream* s) {
    if (!s->circuit->alive()) return "the circuit broke";
    if (s->state != TorStream::ENDED) return "no answer";
    switch (s->reason) {
        case TorStream::RESOLVE_FAILED: return "the exit could not resolve the name";
        case TorStream::REFUSED: return "connection refused";
        case TorStream::EXIT_POLICY: return "the exit does not allow it";
        case TorStream::TIMEOUT: return "the server did not answer";
        case TorStream::NO_ROUTE: return "no route to host";
        default: return "the exit gave up";
    }
}

TorStream* torModeConnect(const char* host, uint16_t port, bool fresh, bool rotate, char* why, uint32_t whyCap) {
    static const uint32_t PATIENCE = 4500, LIMIT = 18000;
    copyText(why, whyCap, "no circuit");
    if (isOnionHost(host)) return onionConnect(host, port, why, whyCap);
    prune();
    if (fresh || (rotate && current() && mine().used && g_rotateMs != TOR_ROTATE_NEVER && timerMillis() - mine().firstMs >= g_rotateMs)) {
        log("rotating circuit");
        retire(current());
    }
    if (!current()) {
        TorCircuit* c = claim(note);
        if (!c) { log("request failed closed"); return nullptr; }
        setCurrent(c);
    }
    // One exit first. While it is slow others are asked at the same time; if it
    // says no, the second one's answer decides.
    TorStream* s[3] = {};
    int refusals = 0, broken = 0, exits = 1;
    TorStream* won = nullptr;
    s[0] = current()->begin(host, port);
    uint32_t start = timerMillis(), asked = start;
    wantSpare(); // most likely ready when it is needed
    while (!won && !interruptRequested() && timerMillis() - start < LIMIT) {
        bool waiting = false, slow = timerMillis() - asked >= PATIENCE;
        for (TorStream*& t : s) {
            if (!t) continue;
            bool alive = t->circuit->alive();
            if (alive && t->state == TorStream::OPEN) { won = t; break; }
            if (alive && t->state == TorStream::OPENING) { waiting = true; continue; }
            copyText(why, whyCap, reasonText(t));
            log("stream open failed: ", why);
            // The server's own answer, or something about this exit only?
            bool server = alive && (t->reason == TorStream::RESOLVE_FAILED || t->reason == TorStream::REFUSED || t->reason == TorStream::TIMEOUT || t->reason == TorStream::NO_ROUTE);
            if (server) refusals++; else broken++;
            TorCircuit* c = t->circuit;
            t->close();
            t = nullptr;
            if (c != current()) unclaim(c);
            else if (!server) retire(c);
        }
        if (won) break;
        if (refusals >= 2 || refusals + broken >= 4) break;
        int slot = !s[0] ? 0 : !s[1] ? 1 : !s[2] ? 2 : -1;
        if (slot >= 0 && refusals && waiting) slot = -1; // the second answer is on its way
        if (slot >= 0 && (!waiting || slow)) {
            // While something is still pending, do not block on building.
            prune();
            if (waiting && !g_spare) { wantSpare(); cpuRelax(); continue; }
            TorCircuit* c = claim(nullptr);
            if (!c) { if (!waiting) break; continue; }
            s[slot] = c->begin(host, port);
            if (!s[slot]) { unclaim(c); break; }
            asked = timerMillis();
            exits++;
            wantSpare();
            continue;
        }
        cpuRelax();
    }
    for (TorStream* t : s) {
        if (!t || t == won) continue;
        if (!won) formatText(why, whyCap, t->circuit->alive() ? "no answer through %d exits; the server is down or blocks Tor" : "the circuit broke", exits);
        TorCircuit* c = t->circuit;
        t->close();
        if (c == current()) continue;
        unclaim(c);
    }
    if (!won) {
        if (!current() && g_spare) { TorCircuit* c = g_spare; g_spare = nullptr; setCurrent(c); }
        log("request failed closed");
        return nullptr;
    }
    setCurrent(won->circuit);
    Slot& slot = mine();
    if (!slot.used) { slot.used = true; slot.firstMs = timerMillis(); }
    slot.lastMs = timerMillis();
    wantSpare();
    return won;
}

static bool torSend(void* s, const uint8_t* d, uint32_t n) { return static_cast<TorStream*>(s)->send(d, n); }
static uint32_t torRecv(void* s, uint8_t* out, uint32_t n, uint32_t ms) { return static_cast<TorStream*>(s)->read(out, n, ms); }
TlsTransport torModeTransport(TorStream* s) { return {s, torSend, torRecv}; }
uint32_t torModeReadSome(TorStream* s, uint8_t* out, uint32_t cap, uint32_t timeoutMs) { return s->readSome(out, cap, timeoutMs); }
bool torModeAlive(const TorStream* s) { return s->state == TorStream::OPEN; }
bool torModeEnded(const TorStream* s) { return s->state == TorStream::ENDED && s->reason == TorStream::DONE; }
void torModeClose(TorStream* s) {
    TorCircuit* c = s->circuit;
    s->close();
    if (!inUse(c) && !onionUses(c) && !c->streams) c->close();
}

// ---------------------------------------------------------------------------
// Control
// ---------------------------------------------------------------------------
bool torModeOn() { return g_on; }
bool torModeReady() { prune(); return torModeActive() && current(); }
void torModeSet(bool on) { g_on = on; if (!on) closeAll(); }
bool torModeBuild(Progress progress) {
    prune();
    if (!current()) if (TorCircuit* c = claim(progress)) setCurrent(c);
    if (current()) wantSpare();
    return current() != nullptr;
}
bool torModeNew(Progress progress) {
    TorCircuit* c = claim(progress);
    if (!c) return false;
    setCurrent(c);
    torDescribeRelay("New exit", c->path[2], progress);
    wantSpare();
    return true;
}
void torModeBrowser(bool on) {
    g_browsers += on ? 1 : -1;
    if (!g_browsers && !g_on) closeAll();
}
void torModeForget(uint8_t owner) {
    onionForget(owner);
    for (Slot& s : g_slots) if (s.key >> 24 == owner) { retire(s.circuit); s.key = 0; }
}
void torModeRotate(uint32_t afterMs) { g_rotateMs = afterMs; }
uint32_t torModeRotation() { return g_rotateMs; }
TorCircuit* torModeTake() {
    TorCircuit* c = claim(note);
    wantSpare();
    return c;
}
TorCircuit* torModeGuard() {
    bool offline;
    if (!torDirectory(note)) return nullptr;
    TorLink* link = guardLink(note, &offline);
    return link ? TorCircuit::create(link, g_guardKey, 9000) : nullptr;
}
bool torModePath(TorRelay path[3]) {
    if (g_torSite) if (TorCircuit* c = onionCircuit(g_torSite)) { for (int i = 0; i < 3; i++) path[i] = c->path[i]; return true; }
    prune();
    if (!current()) return false;
    for (int i = 0; i < 3; i++) path[i] = current()->path[i];
    return true;
}
int torModeSpares() { prune(); return g_spare ? 1 : 0; }
