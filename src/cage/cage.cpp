#include <letters.hpp>
#include <cookie_store.hpp>
#include <privacy.hpp>
#include <cage.hpp>

#if defined(__x86_64__)
#include "linux_mem.hpp"
#include <clock.hpp>
#include <console.hpp>
#include <crypto.hpp>
#include <desktop.hpp>
#include <helper.hpp>
#include <dns.hpp>
#include <interrupts.hpp>
#include <nettools.hpp>
#include <network.hpp>
#include <ntp.hpp>
#include <onion.hpp>
#include <pagefile.hpp>
#include <serial.hpp>
#include <shell.hpp>
#include <sound.hpp>
#include <string.hpp>
#include <text.hpp>
#include <tormode.hpp>
#include <ui.hpp>
#include <x509.hpp>

// The kernel's side of the wall around the browser (cage.hpp). The program behind it
// is ours, but it reads what strangers send, so nothing that it says is believed:
// it may be under somebody's control. What it can reach at all is in this file:
// its window and keys, sound, the network, the list of bookmarks, and new files in Downloads.
// With Tor it has no way around it, and cannot learn the address of this computer.

static const uint32_t MOVES = 16384;        // bytes at once between the two
static const int LINES = 64, VOICES = 16, THREADS = 96;
struct Line { bool used, doomed; int busy; TcpConn* tcp; TorStream* tor; }; // doomed: closed as soon as nobody waits for it
struct Cage {
    uint64_t letters[2];        // where the fonts lie in the program; 0: not shown yet
    Task* holder;                           // whose turn it is
    Task* waiting[THREADS];                 // for their turn
    CageNow* now;
    bool tor, text;
    Helper* helper;                         // a decoder; null: the browser
    uint8_t id;                             // for ways through Tor of its own
    uint32_t touchedMs, keyMs;              // when the user last did something in it; 0: that has had its effect
    uint32_t saidMs;
    char home[128];
    uint64_t heap, heapEnd;
    Line lines[LINES];
    Voice* voices[VOICES];
    struct { Task* task; uint64_t from, to; } stacks[THREADS];
};
CageClock* volatile g_cageClock = nullptr;

// ---------------------------------------------------------------------------
// Whose turn it is
// ---------------------------------------------------------------------------
void cageTake(Cage* c) {
    Task* me = taskCurrent();
    if (c->holder && c->holder != me) {
        int k = 0;
        while (k < THREADS - 1 && c->waiting[k]) k++;
        c->waiting[k] = me;
        while (c->holder && !cageEnding()) cpuRelax();
        if (c->waiting[k] == me) c->waiting[k] = nullptr;
        if (c->holder) return;
    }
    c->holder = me;
}
void cageGive(Cage* c) {
    if (c->holder != taskCurrent()) return;
    c->holder = nullptr;
    for (Task* t : c->waiting) if (t) t->idle = false; // only them: the others may sleep on
}

static void refresh(Cage* c) { // what the program can see
    CageNow& n = *c->now;
    const HeapStats h = heapStats();
    const uint64_t spare = h.total / 16 < 64u << 20 ? h.total / 16 : 64u << 20, left = h.total - h.used;
    n.room = left > spare ? left - spare : 0;
    n.way = static_cast<uint8_t>(g_browserWay);
    n.search = static_cast<uint8_t>(g_searchWith);
    if (c->helper) { n.sound = c->helper->kind == CAGE_PLAYER && soundHere(); n.closing = c->helper->closing || taskCurrent()->killed; return; }
    const Console* k = console();
    const TabView* v = c->text ? nullptr : k->view;
    n.unixMs = clockUnixMillis(); n.at = timerMillis();
    n.zone = g_clockZone;
    n.closing = k->closing || taskCurrent()->killed;
    n.interrupted = k->interrupted;
    n.keys = keyWaiting();
    n.events = v && v->in != v->out;
    n.tor = c->tor || torModeActive(); n.torReady = torModeReady();
    n.online = g_net->getInfo().ipAddress || haveIp6();
    n.full = deskFull(); n.sound = soundHere();
    n.columns = g_termCols;
    n.letters = lettersVersion();
    n.cookies = cookiesVersion();
    if (v) { n.wantW = v->wantW; n.wantH = v->wantH; n.scale = v->scale; n.mouseX = v->mouseX; n.mouseY = v->mouseY; }
    const uint32_t colours[CAGE_COLOURS] = {ui::BAR, ui::TITLE, ui::BODY, ui::SIDE, ui::FIELD, ui::HOT, ui::PANEL, ui::LINE, ui::EDGE, ui::KNOB, ui::STRONG, ui::TEXT, ui::SOFT, ui::FAINT, ui::ACCENT, ui::PICK, ui::PICK_HOT};
    for (int i = 0; i < CAGE_COLOURS; i++) n.colour[i] = colours[i];
}

// ---------------------------------------------------------------------------
// The calls
// ---------------------------------------------------------------------------
static bool recent(uint32_t ms, uint32_t span) { return ms && static_cast<int32_t>(timerMillis() - ms) < static_cast<int32_t>(span); } // times end in | 1, so one may lie a millisecond ahead
static bool spend(uint32_t& ms, uint32_t span) { const bool ok = recent(ms, span); if (ok) ms = 0; return ok; } // one effect for each click or key
static bool plainText(char* t) { for (; *t; t++) if (static_cast<uint8_t>(*t) < ' ' || *t == 127) return false; return true; }
static void calm(char* t) { for (; *t; t++) if ((static_cast<uint8_t>(*t) < ' ' && *t != '\n' && *t != '\t') || *t == 127) *t = '?'; }

// A name in Downloads: never a way to somewhere else.
static bool placeOf(Cage* c, Space* s, uint64_t at, char (&path)[512], bool empty = false) {
    char name[256];
    if (!textIn(s, name, at, sizeof(name)) || !plainText(name)) return false;
    if (!name[0]) { if (!empty) return false; formatText(path, sizeof(path), "%s/Downloads", c->home); return true; }
    if (name[0] == '.' || findText(name, "/")) return false;
    formatText(path, sizeof(path), "%s/Downloads/%s", c->home, name);
    return true;
}
static Line* lineOf(Cage* c, uint64_t i) { return i < LINES && c->lines[i].used && !c->lines[i].doomed ? &c->lines[i] : nullptr; }
static int freeLine(Cage* c) { for (int i = 0; i < LINES; i++) if (!c->lines[i].used) { memset(&c->lines[i], 0, sizeof(Line)); c->lines[i].used = true; return i; } return -1; }
static void endLine(Line& l) {
    if (l.busy) { l.doomed = true; return; }
    if (l.tcp) closeTcp(l.tcp);
    if (l.tor) torModeClose(l.tor);
    memset(&l, 0, sizeof(l));
}
struct Using { // others may run while this waits, but the connection stays
    Line& l;
    explicit Using(Line& line) : l(line) { l.busy++; }
    ~Using() { if (!--l.busy && l.doomed) endLine(l); }
};
static uint32_t siteOf(const Cage* c, uint64_t site) { return static_cast<uint32_t>(c->id) << 24 | (static_cast<uint32_t>(site) & 0xFFFFFF); }
struct Site { // for as long as this lives
    uint32_t was = g_torSite;
    Site(const Cage* c, uint64_t site) { g_torSite = siteOf(c, site); }
    ~Site() { g_torSite = was; }
};
static int64_t receive(Cage* c, Space* s, uint64_t line, uint64_t to, uint64_t room, uint32_t ms, bool all) {
    Line* l = lineOf(c, line);
    if (!l) return 0;
    Using hold(*l);
    uint8_t b[MOVES];
    const uint32_t cap = room < MOVES ? static_cast<uint32_t>(room) : MOVES;
    uint32_t n;
    if (all) n = l->tcp ? l->tcp->read(b, cap, ms) : 0;
    else n = l->tcp ? l->tcp->readSome(b, cap, ms) : torModeReadSome(l->tor, b, cap, ms);
    return n && copyOut(s, to, b, n) ? n : 0;
}
static bool sendOut(Cage* c, Space* s, uint64_t line, uint64_t from, uint64_t count) {
    Line* l = lineOf(c, line);
    if (!l) return false;
    Using hold(*l);
    uint8_t b[MOVES];
    while (count) {
        const uint32_t n = count < MOVES ? static_cast<uint32_t>(count) : MOVES;
        if (!copyIn(s, b, from, n)) return false;
        if (l->tcp) { if (!l->tcp->send(b, n)) return false; }
        else { TlsTransport t = torModeTransport(l->tor); if (!t.send(t.ctx, b, n)) return false; }
        from += n; count -= n;
    }
    return true;
}
static bool copyAll(Space* s, Buffer& out, uint64_t from, uint64_t count) {
    if (count > bigLimit()) return false;
    out.data = static_cast<char*>(kmallocAny(count + 1));
    if (!out.data || !copyIn(s, out.data, from, count)) { out.release(); return false; }
    out.data[count] = '\0';
    out.len = count; out.cap = count + 1; out.limit = bigLimit();
    return true;
}
static bool stackFor(Cage* c, Space* s, uint64_t size, Task* task, uint64_t* low, uint64_t* top) {
    int k = 0;
    while (k < THREADS && c->stacks[k].from) k++;
    if (k == THREADS || size < 16384 || size > 64u << 20) return false;
    size = (size + PAGE - 1) & ~(PAGE - 1);
    uint64_t place;
    rng_bytes(reinterpret_cast<uint8_t*>(&place), 8);
    const int64_t at = spaceMap(s, 0x400000000000ull + ((place & 0xFFFFFFF) << 12), size + PAGE, PROT_READ | PROT_WRITE, false, false, nullptr, 0);
    if (at < 0) return false;
    spaceProtect(s, static_cast<uint64_t>(at), static_cast<uint64_t>(at) + PAGE, 0); // whoever goes too deep ends here
    c->stacks[k] = {task, static_cast<uint64_t>(at), static_cast<uint64_t>(at) + size + PAGE};
    *low = static_cast<uint64_t>(at) + PAGE; *top = c->stacks[k].to;
    return true;
}
static bool show(Space* s, uint64_t from, uint64_t w, uint64_t h, uint64_t y0, uint64_t y1) {
    TabView* v = console()->view;
    if (!v || w != static_cast<uint64_t>(v->wantW) || h != static_cast<uint64_t>(v->wantH) || !w || !h || w > 16384 || h > 16384) return false; // it will see the new size
    if (!v->px || v->w != v->wantW || v->h != v->wantH) {
        uint32_t* p = static_cast<uint32_t*>(kmallocAny(w * h * 4));
        if (!p) return false;
        kfree(v->px);
        v->px = p; v->w = v->wantW; v->h = v->wantH;
        y0 = 0; y1 = h;
    }
    if (y0 >= h || y1 > h || y0 >= y1) { y0 = 0; y1 = h; }
    if (!copyIn(s, v->px + y0 * w, from + y0 * w * 4, (y1 - y0) * w * 4)) return false;
    v->changed = true;
    return true;
}

// ---- The decoders ----
bool cageAlone(const Cage* c) { return c->helper; }
static bool forHelpers(const Cage* c, uint64_t k) {
    switch (k) {
        case CAGE_RELAX: case CAGE_YIELD: case CAGE_SELF: case CAGE_END: case CAGE_EXIT: case CAGE_GIVE: case CAGE_RANDOM: case CAGE_LOG:
        case CAGE_WORK: case CAGE_PART: case CAGE_DONE: return true;
        case CAGE_FILM: case CAGE_FRAME: case CAGE_VOICE: case CAGE_HUSH: case CAGE_SOUND: case CAGE_TUNE: return c->helper->kind == CAGE_PLAYER;
        default: return false;
    }
}
static bool bring(Space* s, void* to, uint64_t from, uint64_t n) { // much of it, while others run
    for (uint64_t at = 0; at < n; at += 4u << 20) { if (!copyIn(s, static_cast<uint8_t*>(to) + at, from + at, n - at < 4u << 20 ? n - at : 4u << 20)) return false; taskSlice(); }
    return true;
}
static int64_t answerHelper(Cage* c, Space* s, const Regs* r) {
    Helper& h = *c->helper;
    const uint64_t a = r->di, b = r->si, d = r->dx;
    switch (r->ax) {
        case CAGE_WORK:
            while (!h.posted && !h.closing && !cageEnding()) cpuRelax();
            if (!h.posted || h.closing || cageEnding()) return 0;
            h.posted = false;
            return copyOut(s, a, &h.work, sizeof(h.work));
        case CAGE_PART: {
            if (h.done || h.posted || a >= PARTS || !d || d > bigLimit() || h.part[a].data) return 0; // each one once
            if (a == PART_PIXELS && h.pixels) return h.painted = d == h.pixelBytes && bring(s, h.pixels, b, d);
            Buffer& t = h.part[a];
            uint8_t* p = static_cast<uint8_t*>(kmallocAny(d + 1));
            if (!p) return 0;
            if (!bring(s, p, b, d)) { kfree(p); return 0; }
            p[d] = 0;
            t.data = reinterpret_cast<char*>(p); t.len = d; t.cap = d + 1;
            return 1;
        }
        case CAGE_DONE: if (!h.done) { h.value = static_cast<int64_t>(a); h.done = true; if (h.waiter) h.waiter->idle = false; } return 0;
        case CAGE_FILM: return copyIn(s, &h.film, a, sizeof(h.film));
        case CAGE_FRAME: {
            const int w = c->now->filmW, high = c->now->filmH;
            if (b != static_cast<uint64_t>(w) || d != static_cast<uint64_t>(high) || w <= 0 || high <= 0 || w > 4096 || high > 4096) return 0;
            const uint64_t bytes = b * d * 4;
            if (h.frameW != w || h.frameH != high || !h.frame) {
                uint32_t* p = static_cast<uint32_t*>(kmallocAny(bytes));
                if (!p) return 0;
                kfree(h.frame);
                h.frame = p; h.frameW = w; h.frameH = high;
                memset(p, 0, bytes);
            }
            h.newFrame = copyIn(s, h.frame, a, bytes);
            if (h.newFrame && h.player) h.player->fresh = true;
            return h.newFrame;
        }
        default: return -1;
    }
}

static int64_t answer(Cage* c, Space* s, const Regs* r) {
    if (c->helper && !forHelpers(c, r->ax)) return -1;
    if (r->ax >= CAGE_WORK) return c->helper ? answerHelper(c, s, r) : -1;
    const uint64_t a = r->di, b = r->si, d = r->dx, e = r->r10, f = r->r8;
    char path[512], text[1024];
    switch (r->ax) {
        case CAGE_RELAX: cpuRelax(); return 0;
        case CAGE_YIELD: taskYield(); return 0;
        case CAGE_SELF: if (a >= USER_TOP) return 0; cageSelf(a); return 1;
        case CAGE_THREAD: {
            uint64_t low, top;
            int k = 0;
            if (a >= USER_TOP || e >= USER_TOP || !stackFor(c, s, d, nullptr, &low, &top)) return -1;
            while (c->stacks[k].from != low - PAGE) k++;
            Task* last = taskFirst();
            while (last->next) last = last->next;
            if (!cageThread(a, top, b, low, e)) { spaceUnmap(s, c->stacks[k].from, c->stacks[k].to); c->stacks[k] = {nullptr, 0, 0}; return -1; }
            c->stacks[k].task = last->next;
            return 0;
        }
        case CAGE_END: return 0;    // see cageCall
        case CAGE_EXIT: cageExit(static_cast<int>(a & 255)); return 0;
        case CAGE_GIVE: if (a & (PAGE - 1) || b & (PAGE - 1) || a < c->heap || b > c->heapEnd || a >= b) return 0; spaceEmpty(s, a, b); return 1;
        case CAGE_RANDOM: {
            uint8_t t[256];
            for (uint64_t at = 0; at < b && at < 1u << 20; at += sizeof(t)) { const size_t n = b - at < sizeof(t) ? b - at : sizeof(t); rng_bytes(t, static_cast<uint32_t>(n)); if (!copyOut(s, a + at, t, n)) return 0; }
            return 1;
        }
        case CAGE_LOG: { const size_t n = b < 300 ? b : 300; if (!copyIn(s, text, a, n)) return 0; text[n] = '\0'; calm(text); Serial::writeString(text); return 1; }
        case CAGE_PRINT:
            if (!c->text) return 0;
            for (uint64_t at = 0; at < b;) { const size_t n = b - at < 1000 ? b - at : 1000; if (!copyIn(s, text, a + at, n)) return 0; text[n] = '\0'; calm(text); if (d) err("%s", text); else outBytes(text, n); at += n; }
            return 1;
        case CAGE_KEY: { const char k = keyWaiting() ? getLastKey() : '\0'; if (k) c->touchedMs = c->keyMs = timerMillis() | 1; return static_cast<uint8_t>(k); }
        case CAGE_EVENT: {
            TabView* v = c->text ? nullptr : console()->view;
            if (!v || v->in == v->out) return 0;
            const ViewEvent k = v->events[v->out & 31];
            v->out = static_cast<uint8_t>((v->out + 1) & 31);
            if (k.kind < 2) c->touchedMs = timerMillis() | 1;
            return copyOut(s, a, &k, sizeof(k));
        }
        case CAGE_CLEAR: clearInterruptRequest(); return 1;
        case CAGE_SHOW: return !c->text && show(s, a, b, d, e, f);
        case CAGE_TITLE: {
            char t[256];
            if (c->text || !textIn(s, t, a, sizeof(t))) return 0;
            calm(t);
            copyText(console()->title, sizeof(console()->title), t);
            return 1;
        }
        case CAGE_FULL: if (c->text || (!deskFull() && !spend(c->touchedMs, 10000))) return 0; deskKey(DESK_FULL); return 1; // a page may not take the screen by itself
        case CAGE_PASTE: if (c->text || !spend(c->keyMs, 1500)) return 0; deskPaste(a != 0); return 1;
        case CAGE_SAY: if (c->text || recent(c->saidMs, 3000) || !textIn(s, text, a, 128)) return 0; c->saidMs = timerMillis() | 1; calm(text); deskSay(text); return 1;
        case CAGE_TAB: {
            if (c->text || !spend(c->touchedMs, 10000)) return 0;
            char* t = a ? static_cast<char*>(kmallocAny(MOVES)) : nullptr;
            const bool ok = !a || (t && textIn(s, t, a, MOVES) && plainText(t));
            if (ok) deskBrowser(t, !c->tor && !torModeActive());
            kfree(t);
            return ok;
        }
        case CAGE_SWITCH: // only just after the user did something, and never with an address: that could tell who asks
            if (c->text || a > 3 || !spend(c->touchedMs, 10000)) return 0;
            if (a == 1 || a == 2) { // the first choice; later ones are made in Settings
                if (g_browserWay) return 0;
                g_browserWay = static_cast<int>(a);
                if (c->tor == (a == 1)) return 1;
            }
            if (a == 3) { // the user sees the site and decides; the question is drawn by the desktop
                char* t = c->tor ? static_cast<char*>(kmallocAny(URL_MAX_LEN)) : nullptr;
                const bool ok = t && textIn(s, t, b, URL_MAX_LEN);
                if (ok) { for (const char* p = t; *p; p++) if (*p <= ' ' || *p == 127) { kfree(t); return 0; } deskLeaveTor(t); }
                kfree(t);
                return ok;
            }
            deskBrowser(nullptr, c->tor);
            return 1;
        case CAGE_OPEN: if (c->text || !placeOf(c, s, a, path, true) || !spend(c->touchedMs, 30000)) return 0; deskOpen(path); return 1;
        case CAGE_LIST: {
            const int most = b < 500 ? static_cast<int>(b) : 500;
            PageFile* t = most ? static_cast<PageFile*>(kmallocAny(sizeof(PageFile) * static_cast<size_t>(most))) : nullptr;
            if (!t) return 0;
            formatText(path, sizeof(path), "%s/Downloads", c->home);
            memset(t, 0, sizeof(PageFile) * static_cast<size_t>(most));
            int n = pageFolder(path, t, most);
            if (n > most) n = most;
            if (!copyOut(s, a, t, sizeof(PageFile) * static_cast<size_t>(n))) n = 0;
            kfree(t);
            return n;
        }
        case CAGE_THERE: return placeOf(c, s, a, path) && pageThere(path);
        case CAGE_SAVE: {
            if (c->text || !placeOf(c, s, a, path) || pageThere(path)) return 0; // never over another one
            char dir[256];
            formatText(dir, sizeof(dir), "%s/Downloads", c->home);
            Buffer t;
            const bool ok = copyAll(s, t, b, d) && pageSave(dir, path, t);
            t.release();
            return ok;
        }
        case CAGE_MARKS: case CAGE_SETMARKS: {
            if (c->text) return 0;
            formatText(path, sizeof(path), "%s/.bookmarks", c->home);
            Buffer t;
            int64_t n = 0;
            if (r->ax == CAGE_SETMARKS) n = b <= 1u << 20 && copyAll(s, t, a, b) && pageWrite(path, t);
            else if (pageRead(path, t)) { n = static_cast<int64_t>(t.len); if (n && b >= t.len && !copyOut(s, a, t.data, t.len)) n = 0; }
            t.release();
            return n;
        }
        case CAGE_LOOKUP: {
            IpAddr ips[6];
            const char* why = "through Tor only the last relay looks up names";
            char host[256], said[96] = "";
            if (!textIn(s, host, a, sizeof(host)) || !plainText(host)) return 0;
            const int n = c->tor || torModeActive() ? 0 : dnsLookup(host, ips, 6, &why, d == 4 || d == 6 ? static_cast<int>(d) : 0);
            if (!n && why) copyText(said, sizeof(said), why);
            return (!n || copyOut(s, b, ips, sizeof(IpAddr) * static_cast<size_t>(n))) && copyOut(s, e, said, sizeof(said)) ? n : 0;
        }
        case CAGE_CONNECT: {
            IpAddr to;
            bool refused = false;
            if (c->tor || torModeActive() || !copyIn(s, &to, a, sizeof(to)) || !b || b > 65535) return -1; // no way around Tor
            const int at = freeLine(c);
            if (at < 0) return -1;
            Line& l = c->lines[at];
            { Using hold(l); l.tcp = TcpConn::open(to, static_cast<uint16_t>(b), &refused, d < 60000 ? static_cast<uint32_t>(d) : 60000); }
            const uint8_t told = refused;
            copyOut(s, e, &told, 1);
            if (l.used && !l.tcp) memset(&l, 0, sizeof(l));
            return l.used && l.tcp ? at : -1;
        }
        case CAGE_TOR: {
            char host[256], why[96] = "";
            if (!textIn(s, host, a, sizeof(host)) || !plainText(host) || !b || b > 65535) return -1;
            const int at = freeLine(c);
            if (at < 0) return -1;
            Line& l = c->lines[at];
            { Using hold(l); Site site(c, e); l.tor = torModeConnect(host, static_cast<uint16_t>(b), d & 1, d & 2, why, sizeof(why)); }
            copyOut(s, f, why, sizeof(why));
            if (l.used && !l.tor) memset(&l, 0, sizeof(l));
            return l.used && l.tor ? at : -1;
        }
        case CAGE_SEND: return sendOut(c, s, a, b, d);
        case CAGE_RECV: return receive(c, s, a, b, d, e < 600000 ? static_cast<uint32_t>(e) : 600000, f & 1);
        case CAGE_STATE: {
            const Line* l = lineOf(c, a);
            if (!l) return 0;
            const bool alive = l->tcp ? l->tcp->alive() : l->tor && torModeAlive(l->tor), ended = l->tcp ? l->tcp->ended() : l->tor && torModeEnded(l->tor);
            return (alive ? 1 : 0) | (ended ? 2 : 0);
        }
        case CAGE_CLOSE: if (Line* l = lineOf(c, a)) endLine(*l); return 0;
        case CAGE_CLOCK: if (!c->tor && !torModeActive()) timeEnsure(); return 0;
        case CAGE_ROOTS: {
            const TrustStore& t = x509Roots();
            uint32_t keys = 0;
            for (uint32_t i = 0; i < t.count; i++) if (t.roots[i].offset + t.roots[i].len > keys) keys = t.roots[i].offset + t.roots[i].len;
            if (b >= t.count && e >= keys && !(copyOut(s, a, t.roots, sizeof(CaRoot) * t.count) && copyOut(s, d, t.keys, keys))) return 0;
            return static_cast<int64_t>(t.count | static_cast<uint64_t>(keys) << 32);
        }
        case CAGE_PATH: { TorRelay t[3]; Site site(c, a); memset(static_cast<void*>(t), 0, sizeof(t)); return torModePath(t) && copyOut(s, b, t, sizeof(t)); }
        case CAGE_COOKIE: { // only tabs that go without Tor
            if (c->tor || c->text || torModeActive()) return 0;
            uint8_t* t = static_cast<uint8_t*>(kmallocAny(COOKIE_PIECE));
            int64_t got = 0;
            if (t && d >> 32) {
                uint32_t since;
                if (copyIn(s, &since, a, 4)) { const uint32_t n = cookiesNext(&since, t, COOKIE_PIECE); if (n && copyOut(s, b, t, n)) got = n; copyOut(s, a, &since, 4); }
            } else if (t && d <= COOKIE_PIECE && copyIn(s, t, b, d)) { cookiesPut(a, t, static_cast<uint32_t>(d)); got = 1; }
            if (t) memset(t, 0, COOKIE_PIECE);
            kfree(t);
            return got;
        }
        case CAGE_LETTERS: { // each one is shown to a program once and then stays
            const uint8_t* q;
            size_t n;
            if (a == ~0ull) { if (!c->text) lettersAskFor(c->tor); return 1; }
            if (a >= LETTER_FONTS || !lettersData(static_cast<int>(a), &q, &n)) return 0;
            if (!c->letters[a]) c->letters[a] = spaceLend(s, 0x700000000000ull + (a << 32), q, n);
            const uint64_t len = n;
            return c->letters[a] && copyOut(s, b, &len, 8) ? static_cast<int64_t>(c->letters[a]) : 0;
        }
        case CAGE_FORGET: torModeForget(c->id); return 0;
        case CAGE_VOICE: {
            int k = 0;
            while (k < VOICES && c->voices[k]) k++;
            if (k == VOICES || a < 4000 || a > 384000) return -1;
            c->voices[k] = soundOpen(static_cast<int>(a));
            return c->voices[k] ? k : -1;
        }
        case CAGE_HUSH: if (a < VOICES && c->voices[a]) { soundClose(c->voices[a]); c->voices[a] = nullptr; } return 0;
        case CAGE_SOUND: {
            Voice* v = a < VOICES ? c->voices[a] : nullptr;
            int16_t t[2048];
            uint64_t left = v ? d : 0, at = b;
            if (left > static_cast<uint64_t>(v ? soundRoom(v) : 0)) left = static_cast<uint64_t>(soundRoom(v));
            while (left) { const int n = left < 1024 ? static_cast<int>(left) : 1024; if (b && !copyIn(s, t, at, static_cast<size_t>(n) * 4)) return 0; soundWrite(v, b ? t : nullptr, n); left -= static_cast<uint64_t>(n); at += static_cast<uint64_t>(n) * 4; }
            return 1;
        }
        case CAGE_TUNE: {
            Voice* v = a < VOICES ? c->voices[a] : nullptr;
            if (!v) return 0;
            switch (b) {
                case TUNE_RATE: if (d >= 4000 && d <= 384000) soundRate(v, static_cast<int>(d)); return 0;
                case TUNE_ROOM: return soundRoom(v);
                case TUNE_QUEUED: return soundQueued(v);
                case TUNE_RUN: soundRun(v, d != 0); return 0;
                case TUNE_CLEAR: soundClear(v); return 0;
                case TUNE_LOUD: soundLoud(v, d > 256 ? 256 : static_cast<int>(d)); return 0;
                default: return 0;
            }
        }
        default: return -1;
    }
}
int64_t cageCall(Cage* c, Space* s, Regs* r) {
    if (r->ax == CAGE_END) { cageGive(c); return -1; }
    // Only what waits gives up the turn; all else is one step for the program.
    const uint64_t k = r->ax;
    const bool waits = k == CAGE_RELAX || k == CAGE_YIELD || k == CAGE_LOOKUP || k == CAGE_CONNECT || k == CAGE_TOR || k == CAGE_SEND || k == CAGE_RECV || k == CAGE_CLOCK || k == CAGE_TAB || k == CAGE_SWITCH || k == CAGE_SAVE || k == CAGE_PRINT || k == CAGE_CLOSE || k == CAGE_WORK || k == CAGE_PART;
    if (waits) cageGive(c);
    const int64_t v = answer(c, s, r);
    if (waits) cageTake(c);
    refresh(c);
    return v;
}
void cageThreadGone(Cage* c, Space* s) {
    cageGive(c);
    for (auto& k : c->stacks) if (k.from && k.task == taskCurrent()) { spaceUnmap(s, k.from, k.to); k = {nullptr, 0, 0}; }
}
void cageGone(Cage* c) {
    for (Line& l : c->lines) if (l.used) { l.busy = 0; endLine(l); }
    for (Voice*& v : c->voices) if (v) { soundClose(v); v = nullptr; }
}

// ---------------------------------------------------------------------------
// Starting it
// ---------------------------------------------------------------------------
extern "C" const uint8_t cageFile[], cageFileEnd[];
asm(".section .rodata\n.balign 16\n.globl cageFile\ncageFile:\n.incbin \"" CAGE_FILE "\"\n.globl cageFileEnd\ncageFileEnd:\n.text\n");
extern "C" void unpack(const uint8_t* in, uint8_t* out, uint32_t size, uint16_t* prob); // src/boot/unlzma.cpp
struct Image { uint32_t magic, size, file, entry, codeEnd, constEnd, moves; }; // as scripts/build/pack_cage.py writes it; then the bytes, then the places of addresses

static const Image* image() { // unpacked once
    static Image* done = nullptr;
    if (done) return done;
    uint32_t size;
    memcpy(&size, cageFile, 4);
    uint16_t* room = static_cast<uint16_t*>(kmallocAny(16384));
    uint8_t* out = static_cast<uint8_t*>(kmallocAny(size));
    if (room && out) unpack(cageFile + 4, out, size, room);
    kfree(room);
    if (!room || !out) { kfree(out); return nullptr; }
    return done = reinterpret_cast<Image*>(out);
}
static bool load(Space* s, uint64_t base, uint64_t* entry) {
    const Image* m = image();
    if (!m || m->magic != 0x45474143) return false;
    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(m + 1);
    if (spaceMap(s, base, m->size, PROT_READ | PROT_WRITE, true, false, nullptr, 0) < 0 || !copyOut(s, base, bytes, m->file)) return false;
    const uint32_t* at = reinterpret_cast<const uint32_t*>(bytes + m->file);
    for (uint32_t i = 0; i < m->moves; i++) {
        uint64_t v;
        memcpy(&v, bytes + at[i], 8);
        v += base;
        if (!copyOut(s, base + at[i], &v, 8)) return false;
    }
    *entry = base + m->entry;
    return !spaceProtect(s, base, base + m->codeEnd, PROT_READ | PROT_EXEC) && !spaceProtect(s, base + m->codeEnd, base + m->constEnd, PROT_READ);
}

static uint8_t g_nextId = 0;
// The status as wait() has it, or -1: not enough memory.
static int run(const char* first, bool tor, bool text, Helper* h = nullptr) {
    if (!g_cageClock) g_cageClock = reinterpret_cast<CageClock*>(pageNew(true));
    Cage* c = static_cast<Cage*>(kmalloc(sizeof(Cage)));
    CageNow* now = reinterpret_cast<CageNow*>(pageNew(true));
    Space* s = spaceNew();
    int status = -1;
    if (c && now && s && g_cageClock) {
        memset(static_cast<void*>(c), 0, sizeof(*c));
        s->secret = true;
        c->now = now; c->tor = tor; c->text = text;
        do g_nextId++; while (!g_nextId);
        c->id = g_nextId;
        c->helper = h;
        if (!h) { copyText(c->home, sizeof(c->home), shellGet("HOME")); copyText(now->home, sizeof(now->home), c->home); }
        g_cageClock->ms = timerMillis();
        uint64_t place[4], entry = 0, low = 0, top = 0;
        rng_bytes(reinterpret_cast<uint8_t*>(place), sizeof(place));
        auto spread = [&](int i) { return static_cast<uint64_t>(i + 1) * 0x100000000000ull + ((place[i] & 0xFFFFFFF) << 12); };
        uint64_t heap = heapStats().total / 4 * 3 & ~(PAGE - 1);
        if (heap > 16ull << 30) heap = 16ull << 30;
        c->heap = now->heap = spread(1); c->heapEnd = now->heapEnd = c->heap + heap;
        now->version = CAGE_VERSION;
        now->text = text; now->direct = !tor;
        const uint64_t page = spread(2);
        const size_t n = first ? strlen(first) + 1 : 0;
        bool ok = load(s, spread(0), &entry) && spaceMap(s, c->heap, heap, PROT_READ | PROT_WRITE, true, false, nullptr, 0) > 0;
        ok = ok && spaceShow(s, page, reinterpret_cast<uint8_t*>(now)) && spaceShow(s, page + PAGE, reinterpret_cast<uint8_t*>(g_cageClock));
        ok = ok && stackFor(c, s, text ? 1u << 20 : 8u << 20, nullptr, &low, &top) && (!n || copyOut(s, top - n - 16, first, n));
        now->stackLow = low;
        if (h) {
            now->kind = h->kind; now->fileLen = h->fileLen;
            now->paused = h->player && h->player->paused; now->filmW = h->wantW; now->filmH = h->wantH;
            if (h->fileLen) ok = ok && (now->file = spaceLend(s, spread(3) + 0x100000000000ull, h->file, h->fileLen)) != 0; // behind the stacks
            if (ok) { h->now = now; refresh(c); status = cageRun(c, s, entry, top, page, 0, h->name); h->now = nullptr; if (status != -1) s = nullptr; }
            ok = false;
        }
        if (ok) {
            const uint64_t at = n ? top - n - 16 : 0;
            const bool once = g_torOnce, quiet = g_torQuiet;
            g_torOnce = tor; g_torQuiet = !text;
            refresh(c);
            if (tor) { torModeBrowser(true); if (!text) onionPrepare(); }
            status = cageRun(c, s, entry, n ? at : top, page, at, "browser");
            torModeForget(c->id);
            if (tor) torModeBrowser(false);
            g_torOnce = once; g_torQuiet = quiet;
            if (status != -1) s = nullptr; // it went with the program
        }
    }
    if (s) spaceDrop(s);
    if (now) { memset(static_cast<void*>(now), 0, PAGE); pageDrop(reinterpret_cast<uint8_t*>(now)); }
    kfree(c);
    return status;
}

void helperTask(void* arg) { // helper.cpp starts it
    Helper* h = static_cast<Helper*>(arg);
    if (!h->closing) h->status = run(nullptr, false, false, h);
    h->gone = true;
    if (h->waiter) h->waiter->idle = false;
}

int cmdBrowser(int argc, char** argv) {
    bool tor = g_browserWay != 2, text = false;
    int i = 1;
    for (; i < argc; i++) {
        if (strcmp(argv[i], "-d") == 0 || strcmp(argv[i], "--direct") == 0) tor = false;
        else if (strcmp(argv[i], "-t") == 0 || strcmp(argv[i], "--tor") == 0) tor = true;
        else if (strcmp(argv[i], "text") == 0 && !text) text = true;
        else break;
    }
    if (argc > i + 1 || (text && i == argc)) return usageError("browser");
    char* own = nullptr;
    const char* first = i < argc ? argv[i] : nullptr;
    if (!first && g_browserStart) { first = own = g_browserStart; g_browserStart = nullptr; }
    int bad = 0;
    if (!text && !deskActive()) { err("browser: this needs the desktop. On a text screen use: browser text ADDRESS\n"); bad = 1; }
    else if (!text && !deskWebTab()) deskBrowser(first, !tor); // typed in a terminal: it has its own window
    else if (!text && console()->view) { err("browser: one is open in this tab\n"); bad = 1; }
    else if (!netReady("browser") && text) bad = 1;
    else if (!text && !deskView()) bad = 1;
    else {
        const int status = run(first, tor, text);
        if (!text) deskViewEnd();
        if (status == -1) { err("browser: not enough memory\n"); bad = 1; }
        else if (status & 127) { bad = 1; if ((status & 127) != 9) { if (text) err("browser: it made a mistake and was closed\n"); else deskSay("The browser made a mistake and was closed"); } }
        else bad = status >> 8 & 255;
    }
    if (own) memset(own, 0, strlen(own));
    kfree(own);
    return bad;
}
#endif
