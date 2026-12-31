// The browser as a program of its own: what browser.cpp and the page engine expect
// of the kernel, made of the calls in cage.hpp. This runs in the unprivileged mode.
#include <letters.hpp>
#include <cookie_store.hpp>
#include <cage.hpp>
#include <clock.hpp>
#include <console.hpp>
#include <crypto.hpp>
#include <desktop.hpp>
#include <dns.hpp>
#include <interrupts.hpp>
#include <kernel.hpp>
#include <nettools.hpp>
#include <network.hpp>
#include <ntp.hpp>
#include <onion.hpp>
#include <pagefile.hpp>
#include <serial.hpp>
#include <shell.hpp>
#include <sound.hpp>
#include <string.hpp>
#include <task.hpp>
#include <text.hpp>
#include <tormode.hpp>
#include <ui.hpp>
#include <x509.hpp>

static const uint64_t PAGE = 4096;
static const CageNow* g_now;
static const CageClock* g_clock;

int64_t cageAsk(uint64_t n, uint64_t a, uint64_t b, uint64_t c);   // for decoders.cpp
static inline int64_t ask(uint64_t n, uint64_t a = 0, uint64_t b = 0, uint64_t c = 0, uint64_t d = 0, uint64_t e = 0) {
    register uint64_t r10 asm("r10") = d;
    register uint64_t r8 asm("r8") = e;
    int64_t v;
    asm volatile("syscall" : "=a"(v) : "a"(n), "D"(a), "S"(b), "d"(c), "r"(r10), "r"(r8) : "rcx", "r11", "memory");
    return v;
}
int64_t cageAsk(uint64_t n, uint64_t a, uint64_t b, uint64_t c) { return ask(n, a, b, c); }
static uint64_t at(const void* p) { return reinterpret_cast<uint64_t>(p); }

// ---- Its end, and stacks that were written past ----
extern "C" {
uintptr_t __stack_chk_guard = 0;
void __stack_chk_fail() __attribute__((noreturn, used));
void __stack_chk_fail() { Serial::writeString("[browser] written past a buffer\n"); for (;;) asm volatile("ud2"); }
}

// ---------------------------------------------------------------------------
// Tasks: threads of this program. The kernel lets only one of them run at a time and
// changes only where they wait, so they can share everything like tasks of the kernel.
// ---------------------------------------------------------------------------
struct Own { Own* self; Task t; };  // the fs register points to it
static Own g_first;
static Own* g_ended = nullptr;      // to be freed by the next one that runs
int g_noSwitch = 0;
bool g_torOnce = false, g_torQuiet = true;
uint32_t g_torSite = 0;

static Own* own() { Own* o; asm volatile("mov %%fs:0, %0" : "=r"(o)); return o; }
Task* taskCurrent() { return &own()->t; }
size_t taskStackLeft() { uint8_t here; return static_cast<size_t>(&here - own()->t.stack); }
static void threadStart(Own* o, uint64_t low) {
    o->t.stack = reinterpret_cast<uint8_t*>(low);
    g_torSite = o->t.share;
    o->t.entry(o->t.arg);
    o->t.state = TASK_DONE;
    if (!o->t.keep) { o->self = g_ended; g_ended = o; }
    ask(CAGE_END);
}
Task* taskStart(void (*entry)(void*), void* arg, const char* name, size_t stack) {
    while (Own* o = g_ended) { g_ended = o->self; kfree(o); }
    Own* o = static_cast<Own*>(kmallocAny(sizeof(Own)));
    if (!o) return nullptr;
    memset(static_cast<void*>(o), 0, sizeof(*o));
    o->self = o;
    o->t.entry = entry; o->t.arg = arg; o->t.name = name; o->t.state = TASK_READY; o->t.console = g_first.t.console;
    if (stack < 256u << 10) stack = 256u << 10; // only what is touched counts
    if (ask(CAGE_THREAD, at(reinterpret_cast<void*>(threadStart)), at(o), stack, at(o))) { kfree(o); return nullptr; }
    return &o->t;
}
void taskReap(Task* t) { if (t && t->state == TASK_DONE) kfree(reinterpret_cast<uint8_t*>(t) - __builtin_offsetof(Own, t)); }

// ---------------------------------------------------------------------------
// Time, keys and the window
// ---------------------------------------------------------------------------
static TabView g_view;
static char g_told[64];
Console g_consoles[CONSOLES];
Console* volatile g_front = g_consoles;
int g_termCols = 80, g_termRows = 25, g_clockZone = 0;
char* g_browserStart = nullptr;
namespace ui { uint32_t BAR, TITLE, BODY, SIDE, FIELD, HOT, PANEL, LINE, EDGE, KNOB, STRONG, TEXT, SOFT, FAINT, ACCENT, PICK, PICK_HOT; }

extern "C" uint32_t timerMillis() { return g_clock->ms; }
int64_t clockUnixMillis() { const int64_t t = g_now->unixMs; return t ? t + static_cast<int32_t>(timerMillis() - g_now->at) : 0; }
int64_t clockUnixTime() { return clockUnixMillis() / 1000; }

static bool isFirst() { return own() == &g_first; }
static void look() { // what has changed outside
    static uint32_t* const TO[CAGE_COLOURS] = {&ui::BAR, &ui::TITLE, &ui::BODY, &ui::SIDE, &ui::FIELD, &ui::HOT, &ui::PANEL, &ui::LINE, &ui::EDGE, &ui::KNOB, &ui::STRONG, &ui::TEXT, &ui::SOFT, &ui::FAINT, &ui::ACCENT, &ui::PICK, &ui::PICK_HOT};
    for (int i = 0; i < CAGE_COLOURS; i++) *TO[i] = g_now->colour[i];
    g_view.wantW = g_now->wantW; g_view.wantH = g_now->wantH; g_view.scale = g_now->scale;
    g_view.mouseX = g_now->mouseX; g_view.mouseY = g_now->mouseY;
    g_clockZone = g_now->zone;
    g_termCols = g_now->columns;
    g_searchWith = g_now->search;
    g_consoles[0].closing = g_now->closing;
}
static void tellOutside() { // only the thread with the window
    if (g_view.changed && g_view.px) {
        g_view.changed = false;
        ask(CAGE_SHOW, at(g_view.px), static_cast<uint64_t>(g_view.w), static_cast<uint64_t>(g_view.h), 0, static_cast<uint64_t>(g_view.h));
    }
    if (strcmp(g_told, g_consoles[0].title)) { memcpy(g_told, g_consoles[0].title, sizeof(g_told)); ask(CAGE_TITLE, at(g_told)); }
}
static void takeEvents() {
    while (g_now->events) {
        const uint8_t next = static_cast<uint8_t>((g_view.in + 1) & 31);
        ViewEvent e;
        if (next == g_view.out || !ask(CAGE_EVENT, at(&e))) return;
        g_view.events[g_view.in] = e;
        g_view.in = next;
    }
}
extern "C" void cpuRelax() {
    const uint32_t site = g_torSite;
    if (isFirst()) tellOutside();
    ask(CAGE_RELAX);
    g_torSite = site;
    if (isFirst()) { look(); takeEvents(); }
}
extern "C" bool interruptRequested() {
    static uint32_t since = 0;      // when somebody else could run last
    if (timerMillis() - since >= 15) {
        const uint32_t site = g_torSite;
        if (isFirst()) tellOutside();
        ask(CAGE_YIELD);
        g_torSite = site;
        since = timerMillis();
        if (isFirst()) look();
    }
    return g_now->closing || (g_now->interrupted && isFirst());
}
extern "C" void clearInterruptRequest() { if (g_now->interrupted) ask(CAGE_CLEAR); }
extern "C" bool keyWaiting() { return g_now->keys; }
extern "C" char getLastKey() { return static_cast<char>(ask(CAGE_KEY)); }

bool deskActive() { return !g_now->text; }
bool deskWebTab() { return true; }
bool deskFull() { return g_now->full; }
bool deskKey(int key) { return key == DESK_FULL && ask(CAGE_FULL); }
void deskPaste(bool lines) { ask(CAGE_PASTE, lines); }
void deskSay(const char* text) { ask(CAGE_SAY, at(text)); }
void deskBrowser(const char* url, bool) { ask(CAGE_TAB, at(url)); }
uint32_t cookiesVersion() { return g_now->cookies; }
void cookiesPut(uint64_t key, const uint8_t* d, uint32_t n) { ask(CAGE_COOKIE, key, at(d), n); }
uint32_t cookiesNext(uint32_t* since, uint8_t* to, uint32_t) { return static_cast<uint32_t>(ask(CAGE_COOKIE, at(since), at(to), 1ull << 32)); } // room is COOKIE_PIECE
uint32_t lettersVersion() { return g_now->letters; }
bool lettersData(int font, const uint8_t** d, size_t* n) {
    uint64_t len = 0;
    const int64_t p = ask(CAGE_LETTERS, static_cast<uint64_t>(font), at(&len));
    *d = reinterpret_cast<const uint8_t*>(p); *n = len;
    return p > 0;
}
void lettersAsk() { ask(CAGE_LETTERS, ~0ull); }
bool cageSwitch(int what, const char* url) { return ask(CAGE_SWITCH, static_cast<uint64_t>(what), at(url)) != 0; }
int g_browserWay = 0, g_searchWith = 0;
TabView* deskView() { look(); return &g_view; }
void deskViewEnd() { kfree(g_view.px); g_view.px = nullptr; }

// ---------------------------------------------------------------------------
// Memory, random numbers, the log, text
// ---------------------------------------------------------------------------
bool cageRoom(size_t size) { return size < 65536 ? g_now->room > 1u << 20 : size < g_now->room; }
void cageGiveBack(uintptr_t from, uintptr_t to) {
    from = (from + PAGE - 1) & ~(PAGE - 1); to &= ~(PAGE - 1);
    if (from < to) ask(CAGE_GIVE, from, to);
}
void rng_bytes(uint8_t* out, uint32_t len) { if (!ask(CAGE_RANDOM, at(out), len)) asm volatile("ud2"); }
void Serial::writeString(const char* t) { ask(CAGE_LOG, at(t), strlen(t)); }
void outBytes(const void* d, size_t n) { ask(CAGE_PRINT, at(d), n); }
static void say(bool bad, const char* fmt, va_list args) { Buffer b; appendFormatV(b, fmt, args); ask(CAGE_PRINT, at(b.text()), b.len, bad); b.release(); }
void out(const char* fmt, ...) { va_list a; va_start(a, fmt); say(false, fmt, a); va_end(a); }
void err(const char* fmt, ...) { va_list a; va_start(a, fmt); say(true, fmt, a); va_end(a); }
const char* shellGet(const char* name) { return strcmp(name, "HOME") ? "" : g_now->home; }

// ---------------------------------------------------------------------------
// Files: names in Downloads, and the bookmarks. The kernel knows no other places.
// ---------------------------------------------------------------------------
static const char* nameIn(const char* path) { // "": the folder itself; null: somewhere else
    const size_t n = strlen(g_now->home);
    if (memcmp(path, g_now->home, n) || memcmp(path + n, "/Downloads", 10)) return nullptr;
    path += n + 10;
    return *path == '/' ? path + 1 : *path ? nullptr : path;
}
bool pageRead(const char*, Buffer& b) {
    char none = 0;
    const int64_t n = ask(CAGE_MARKS, at(&none), 0);
    if (n <= 0) return false;
    b.release();
    b.data = static_cast<char*>(kmallocAny(static_cast<size_t>(n) + 1));
    if (!b.data) return false;
    b.cap = static_cast<size_t>(n) + 1;
    if (ask(CAGE_MARKS, at(b.data), static_cast<uint64_t>(n)) != n) { b.release(); return false; }
    b.data[n] = '\0';
    b.len = static_cast<size_t>(n);
    return true;
}
bool pageWrite(const char*, const Buffer& b) { return ask(CAGE_SETMARKS, at(b.text()), b.len); }
int pageFolder(const char*, PageFile* f, int most) { return most > 0 ? static_cast<int>(ask(CAGE_LIST, at(f), static_cast<uint64_t>(most))) : 0; }
bool pageThere(const char* path) { const char* n = nameIn(path); return n && ask(CAGE_THERE, at(n)); }
bool pageSave(const char*, const char* path, const Buffer& b) { const char* n = nameIn(path); return n && ask(CAGE_SAVE, at(n), at(b.text()), b.len); }
void deskOpen(const char* path) { if (const char* n = nameIn(path)) ask(CAGE_OPEN, at(n)); }

// ---------------------------------------------------------------------------
// The network. TLS happens in here; the kernel carries bytes.
// ---------------------------------------------------------------------------
struct Way { int line; };           // what a TorStream* points to in here
struct Waiting { uint32_t site = g_torSite; ~Waiting() { g_torSite = site; } }; // others may run meanwhile
bool netOnline() { return g_now->online; }
void timeEnsure() { Waiting w; ask(CAGE_CLOCK); }
int dnsLookup(const char* host, IpAddr* ips, int most, const char** why, int family) {
    static char said[96];
    IpAddr found[6];
    Waiting w;
    int n = static_cast<int>(ask(CAGE_LOOKUP, at(host), at(found), static_cast<uint64_t>(family), at(said)));
    if (n > most) n = most;
    for (int i = 0; i < n; i++) ips[i] = found[i];
    if (why) *why = said;
    return n;
}
TcpConn* TcpConn::open(const IpAddr& to, uint16_t port, bool* refused, uint32_t timeoutMs) {
    Waiting w;
    uint8_t no = 0;
    const int64_t line = ask(CAGE_CONNECT, at(&to), port, timeoutMs, at(&no));
    if (refused) *refused = no;
    TcpConn* c = line < 0 ? nullptr : static_cast<TcpConn*>(kmallocAny(sizeof(TcpConn)));
    if (!c) { if (line >= 0) ask(CAGE_CLOSE, static_cast<uint64_t>(line)); return nullptr; }
    memset(static_cast<void*>(c), 0, sizeof(*c));
    c->remote = to; c->remotePort = port; c->established = true;
    c->sendNext = static_cast<uint32_t>(line);
    return c;
}
static uint32_t receive(uint64_t line, uint8_t* out, uint32_t cap, uint32_t ms, bool all) {
    Waiting w;
    const int64_t n = ask(CAGE_RECV, line, at(out), cap, ms, all);
    return n > 0 && n <= cap ? static_cast<uint32_t>(n) : 0;
}
bool TcpConn::send(const uint8_t* d, uint32_t n) { Waiting w; return ask(CAGE_SEND, sendNext, at(d), n); }
uint32_t TcpConn::readSome(uint8_t* out, uint32_t cap, uint32_t ms) {
    const uint32_t n = receive(sendNext, out, cap, ms, false);
    if (!n) finished = ask(CAGE_STATE, sendNext) & 2;
    return n;
}
uint32_t TcpConn::read(uint8_t* out, uint32_t needed, uint32_t ms) {
    uint32_t got = 0;
    while (got < needed) {
        const uint32_t want = needed - got < 16384 ? needed - got : 16384, n = receive(sendNext, out + got, want, ms, true);
        got += n;
        if (n < want) { finished = ask(CAGE_STATE, sendNext) & 2; break; }
    }
    return got;
}
bool TcpConn::alive() const { return ask(CAGE_STATE, sendNext) & 1; }
void TcpConn::close() { Waiting w; ask(CAGE_CLOSE, sendNext); kfree(this); }

bool torModeActive() { return g_now->tor; }
bool torModeReady() { return g_now->torReady; }
void torModeBrowser(bool) {}
void onionPrepare() {}
void torModeForget(uint8_t) { ask(CAGE_FORGET); }
bool torModePath(TorRelay path[3]) { return ask(CAGE_PATH, g_torSite, at(path)); }
TorStream* torModeConnect(const char* host, uint16_t port, bool fresh, bool rotate, char* why, uint32_t whyCap) {
    Waiting w;
    char said[96] = "";
    const int64_t line = ask(CAGE_TOR, at(host), port, (fresh ? 1u : 0u) | (rotate ? 2u : 0u), g_torSite, at(said));
    copyText(why, whyCap, said);
    Way* s = line < 0 ? nullptr : static_cast<Way*>(kmallocAny(sizeof(Way)));
    if (s) s->line = static_cast<int>(line); else if (line >= 0) ask(CAGE_CLOSE, static_cast<uint64_t>(line));
    return reinterpret_cast<TorStream*>(s);
}
static uint64_t lineOf(const TorStream* s) { return static_cast<uint64_t>(reinterpret_cast<const Way*>(s)->line); }
uint32_t torModeReadSome(TorStream* s, uint8_t* out, uint32_t cap, uint32_t ms) { return receive(lineOf(s), out, cap, ms, false); }
bool torModeEnded(const TorStream* s) { return ask(CAGE_STATE, lineOf(s)) & 2; }
bool torModeAlive(const TorStream* s) { return ask(CAGE_STATE, lineOf(s)) & 1; }
void torModeClose(TorStream* s) { Waiting w; ask(CAGE_CLOSE, lineOf(s)); kfree(s); }
TlsTransport torModeTransport(TorStream* s) {
    return {s, [](void* c, const uint8_t* d, uint32_t n) -> bool { Waiting w; return ask(CAGE_SEND, lineOf(static_cast<TorStream*>(c)), at(d), n); },
        [](void* c, uint8_t* out, uint32_t needed, uint32_t ms) {
            uint32_t got = 0;
            const uint32_t start = timerMillis();
            while (got < needed) {
                const uint32_t gone = timerMillis() - start, n = gone < ms ? torModeReadSome(static_cast<TorStream*>(c), out + got, needed - got, ms - gone) : 0;
                if (!n) break;
                got += n;
            }
            return got;
        }};
}
static void useRoots() { // the authorities as the system has them now
    const uint64_t both = static_cast<uint64_t>(ask(CAGE_ROOTS)), count = both & 0xFFFFFFFF, bytes = both >> 32;
    if (!count || count > 4096 || bytes > 8u << 20) return;
    CaRoot* roots = static_cast<CaRoot*>(kmallocAny(count * sizeof(CaRoot)));
    uint8_t* keys = static_cast<uint8_t*>(kmallocAny(bytes));
    if (roots && keys && static_cast<uint64_t>(ask(CAGE_ROOTS, at(roots), count, at(keys), bytes)) == both) x509UseRoots({roots, keys, static_cast<uint32_t>(count)});
}

// ---------------------------------------------------------------------------
// Locks, for what waits while it holds something
// ---------------------------------------------------------------------------
bool Mutex::lock(bool patient) {
    while (depth && owner != taskCurrent()) { if (!patient && interruptRequested()) return false; cpuRelax(); }
    owner = taskCurrent();
    depth++;
    return true;
}
void Mutex::unlock() { if (--depth == 0) owner = nullptr; }

// ---------------------------------------------------------------------------
// Sound
// ---------------------------------------------------------------------------
struct Voice { uint64_t n; };
bool soundHere() { return g_now->sound; }
Voice* soundOpen(int rate) {
    const int64_t n = ask(CAGE_VOICE, static_cast<uint64_t>(rate));
    Voice* v = n < 0 ? nullptr : static_cast<Voice*>(kmallocAny(sizeof(Voice)));
    if (v) v->n = static_cast<uint64_t>(n);
    return v;
}
void soundClose(Voice* v) { if (v) ask(CAGE_HUSH, v->n); kfree(v); }
void soundRate(Voice* v, int rate) { ask(CAGE_TUNE, v->n, TUNE_RATE, static_cast<uint64_t>(rate)); }
int soundRoom(const Voice* v) { return static_cast<int>(ask(CAGE_TUNE, v->n, TUNE_ROOM)); }
int soundQueued(const Voice* v) { return static_cast<int>(ask(CAGE_TUNE, v->n, TUNE_QUEUED)); }
void soundRun(Voice* v, bool on) { ask(CAGE_TUNE, v->n, TUNE_RUN, on); }
void soundClear(Voice* v) { ask(CAGE_TUNE, v->n, TUNE_CLEAR); }
void soundLoud(Voice* v, int part) { ask(CAGE_TUNE, v->n, TUNE_LOUD, static_cast<uint64_t>(part < 0 ? 0 : part)); }
void soundWrite(Voice* v, const int16_t* d, int n) { if (n > 0) ask(CAGE_SOUND, v->n, at(d), static_cast<uint64_t>(n)); }

// ---------------------------------------------------------------------------
// The start
// ---------------------------------------------------------------------------
void browserMain(const char* first, bool tor, bool text);
void decoderMain(const CageNow* now);
extern "C" __attribute__((noreturn, used)) void cageStart(const CageNow* now, const char* first) {
    g_now = now;
    g_clock = reinterpret_cast<const CageClock*>(reinterpret_cast<const uint8_t*>(now) + PAGE);
    g_first.self = &g_first;
    g_first.t.stack = reinterpret_cast<uint8_t*>(now->stackLow);
    g_first.t.console = g_consoles;
    g_consoles[0].foreground = &g_first.t;
    ask(CAGE_SELF, at(&g_first));
    if (now->version != CAGE_VERSION) ask(CAGE_EXIT, 99);
    uintptr_t guard;
    rng_bytes(reinterpret_cast<uint8_t*>(&guard), sizeof(guard));
    __stack_chk_guard = guard & ~static_cast<uintptr_t>(255);
    heapInit(false, now->heap, now->heapEnd);
    if (now->kind != CAGE_BROWSER) { decoderMain(now); ask(CAGE_EXIT, 0); }
    g_torOnce = !now->direct;
    g_browserWay = now->way;
    look();
    useRoots();
    browserMain(first, !now->direct, now->text);
    ask(CAGE_EXIT, 0);
    for (;;) asm volatile("ud2");
}
