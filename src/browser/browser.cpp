#include <letters.hpp>
#include <cookie_store.hpp>
#include <dom.hpp>
#include <aead.hpp>
#include <clock.hpp>
#include <console.hpp>
#include <crypto.hpp>
#include <desktop.hpp>
#include <interrupts.hpp>
#include <kernel.hpp>
#include <nettools.hpp>
#include <onion.hpp>
#include <pagefile.hpp>
#include <player.hpp>
#include <privacy.hpp>
#include <pubkey.hpp>
#include <serial.hpp>
#include <shell.hpp>
#include <string.hpp>
#include <task.hpp>
#include <text.hpp>
#include <tormode.hpp>
#include <ui.hpp>
#include <web.hpp>
#if defined(CAGE)
bool cageSwitch(int what = 0, const char* url = nullptr);
#endif

// The browser. Loading runs in tasks of its own; the task that owns the window
// only draws and waits for input, so it always answers. Everything a site leaves
// behind lives in a Browser and is overwritten when that ends.
//
// What sites can tell apart is kept as small as possible: the same request headers
// and the same answers to scripts for everybody, no Referer, no cache that could be
// asked about, cookies only for the site in the address line, and with Tor (the
// default) a circuit per site. If Tor does not work, nothing is loaded. Scripts run
// (dom.cpp) unless they are switched off, but only in the task that owns the window,
// and what they ask of the window happens after they have returned.

// Through Tor everybody has to look alike: the description of Tor Browser. Without Tor we say who we are;
// "Gecko" and "Firefox" stay in there as in other browsers, because sites choose by them what they send.
static const char AGENT_TOR[] = "Mozilla/5.0 (Windows NT 10.0; rv:140.0) Gecko/20100101 Firefox/140.0";
static const char AGENT_OWN[] = "Mozilla/5.0 (X11; MrHakOS x86_64; rv:140.0) Gecko/20100101 Firefox/140.0 MrHakOS/" MRHAKOS_VERSION;
const char* browserAgent() { return torModeActive() ? AGENT_TOR : AGENT_OWN; }

enum ResState : uint8_t { R_WAIT, R_BUSY, R_DONE, R_FAILED };
static const int SIZES = 6;
struct Sized { Picture32* pic; bool used; };
struct Res { // a style sheet or picture of a page
    char* url;
    char* from;                 // as written in the page
    bool css, blocked;
    ResState state;
    Buffer text;                // css
    Picture32* pic;
    Sized sizes[SIZES];         // the picture as large as it is shown
    const char* problem;
    Res* next;
};
struct Ask { // a request of a script
    uint32_t id;
    ResState state;
    bool script, cookies, gone; // gone: nobody waits for it any more
    char *url, *method, *head;
    Buffer body, outHead, outBody;
    int status;
    Ask* next;
};
// A line that stays open: a web socket or a stream of events. A task of its own holds the connection;
// what came waits in `in` as pieces of kind, length and bytes until the page's scripts take it.
struct Doc;
struct Sock {
    uint32_t id;
    bool events, begun, closing, gone, over; // gone: nobody wants it any more; over: the task has ended
    bool same, cookies;         // set by fetch()
    char origin[300];
    Doc* d;
    Ask* ask;
    Buffer in, out;             // out: whole frames
    Sock* next;
};
struct Kept { char *origin, *key, *value; bool tab; Kept* next; }; // localStorage and sessionStorage: only here, only as long as the window
struct Said { char kind; char* text; };     // to the console. kind: as in DomHost::log; > typed, < its answer, - another page
struct NetLine { uint32_t id, began, took, bytes; char *url, *head; char method[12], why[128]; int status; uint8_t want; bool busy, ok; NetLine* next; }; // a request, for the developer tools
enum DocState : uint8_t { DOC_LOADING, DOC_READY, DOC_PLAIN, DOC_FAILED };
struct Browser;
struct Doc;
struct Film { // a film on its way to a player
    Player* p;                  // null: nobody wants it any more
    Doc* d;
    Buffer data;
    uint32_t total;
    bool done, failed, good;    // good: it came with a status that says so
    char url[URL_MAX_LEN], why[128];
};
struct Doc { // one page in the history, with all that belongs to it
    int refs;                   // the history and running tasks
    Browser* owner;             // null: closed, only the tasks still hold it
    DocState state;
    bool stop;                  // tasks end as soon as they can
    bool internal, html, kept;  // kept: its data is still here
    bool allowPlain;            // http was allowed for this one
    bool inside;                // it came from the own network, so it may reach that
    bool moved;                 // a script gave it another address
    uint32_t checked[16];       // requests to other sites these allowed
    uint8_t checks;
    int idle;                   // tasks that wait for more to do
    bool live;                  // scripts run in it
    char url[URL_MAX_LEN];
    char site[256];
    char title[128];
    char type[64];              // of the content
    char problem[256];
    char security[96];
    Buffer body;                // UTF-8 text, or the file
    Buffer post;                // form data to send
    const char* postType;
    Res* res;
    Ask* asks;
    Sock* socks;
    int blocked, cleaned, status, tasks;
    char stopped[360];          // whom it wanted to reach, each once
    char name[100];             // the file name the server gives
    bool asFile;                // the link says it is to be kept, not shown
    int scroll, scrollX;
    uint32_t bytes;
    bool frame;                 // it is inside another page:
    char top[256];              // the site in the address line
    char around[300];           // the origin of the page it is in
};
struct Jar { char* top; CookieJar jar; Jar* next; }; // cookies of a site inside another one: apart from its own, and from those inside a third
struct Browser {
    uint8_t id;                 // of its circuits
    uint32_t identity;          // changes with "new identity"
    bool tor, pictures, scripts;
    bool alone;                 // `browser text`: takes no cookies from the tabs and gives them none
    uint32_t cookies;           // the last change in cookie_store.hpp that is known here
    CookieJar jar;
    Jar* parts;
    Kept* kept;
    Doc* history[64];
    int count, at;
    int blocked, cleaned, pages; // since the start
    char plainSite[256];        // http was allowed there
    char open[512];             // " site site ": there the blocker is off, until this ends
    List<Said> said;            // for the developer tools
    NetLine* net; uint32_t netId; int netCount;
};

// ---------------------------------------------------------------------------
// Loading
// ---------------------------------------------------------------------------
static void wipe(Buffer& b) { if (b.data) memset(b.data, 0, b.cap); b.release(); }
static char* copyOf(const char* t) { size_t n = strlen(t) + 1; char* c = static_cast<char*>(kmallocAny(n)); if (c) memcpy(c, t, n); return c; }
static void forgetText(char*& t) { if (t) { memset(t, 0, strlen(t)); kfree(t); } t = nullptr; }
static void drop(Ask* a) { forgetText(a->url); forgetText(a->method); forgetText(a->head); wipe(a->body); wipe(a->outHead); wipe(a->outBody); kfree(a); }
static void drop(Sock* s) { if (s->ask) drop(s->ask); wipe(s->in); wipe(s->out); kfree(s); }
static void dropData(Doc* d) {
    while (Ask* a = d->asks) { d->asks = a->next; drop(a); }
    while (Res* r = d->res) {
        d->res = r->next;
        freeImage(r->pic); for (Sized& s : r->sizes) freeImage(s.pic);
        wipe(r->text);
        kfree(r->url); kfree(r->from); kfree(r);
    }
    wipe(d->body);
    d->kept = false;
}
static void release(Doc* d) {
    if (--d->refs) return;
    while (Sock* s = d->socks) { d->socks = s->next; drop(s); }
    dropData(d);
    wipe(d->post);
    memset(d, 0, sizeof(*d));
    kfree(d);
}
static uint32_t siteKey(const Browser& b, const char* site) {
    uint32_t h = b.identity * 2654435761u;
    for (; *site; site++) h = (h ^ static_cast<uint8_t>(*site)) * 16777619u;
    return static_cast<uint32_t>(b.id) << 24 | (h ^ h >> 24) % 0xFFFFFF;
}

static const char* circuitOf(const Doc* d) { return d->frame && d->top[0] ? d->top : d->site; } // all that a page shows goes the same way
static CookieJar& jarOf(Browser& b, const Doc* d) {
    if (!d->frame || !strcmp(d->site, d->top)) return b.jar;
    for (Jar* p = b.parts; p; p = p->next) if (!strcmp(p->top, d->top)) return p->jar;
    Jar* p = static_cast<Jar*>(kmallocAny(sizeof(Jar)));
    char* top = p ? copyOf(d->top) : nullptr;
    static CookieJar none;
    if (!top) { kfree(p); none.clear(); return none; }
    memset(static_cast<void*>(p), 0, sizeof(*p));
    p->jar = CookieJar();
    p->top = top; p->next = b.parts;
    b.parts = p;
    return p->jar;
}
// Tabs without Tor have their cookies in common (cookie_store.hpp). Each change is told with the
// site whose page it is about: the cookies of a site inside another one stay apart from its own.
static bool shares(const Browser& b) { return !b.tor && !torModeActive() && !b.alone; }
static void takeCookies(Browser& b) {
    if (!shares(b) || b.cookies == cookiesVersion()) return;
    uint8_t* d = static_cast<uint8_t*>(kmallocAny(COOKIE_PIECE + 1));
    while (d && b.cookies != cookiesVersion()) {
        const uint32_t n = cookiesNext(&b.cookies, d, COOKIE_PIECE);
        if (!n) break;
        d[n] = 0;
        if (n == 1) { b.jar.clear(); for (Jar* p = b.parts; p; p = p->next) p->jar.clear(); continue; } // somebody wanted a new identity
        const char* top = reinterpret_cast<const char*>(d);
        const size_t k = strlen(top) + 1;
        if (k >= n) continue;
        CookieJar* jar = &b.jar;
        if (*top) {
            Jar* p = b.parts;
            while (p && strcmp(p->top, top)) p = p->next;
            if (!p) {
                p = static_cast<Jar*>(kmallocAny(sizeof(Jar)));
                char* own = p ? copyOf(top) : nullptr;
                if (!own) { kfree(p); break; }
                memset(static_cast<void*>(p), 0, sizeof(*p));
                p->jar = CookieJar(); p->top = own; p->next = b.parts; b.parts = p;
            }
            jar = &p->jar;
        }
        jar->apply(top + k, n - k);
    }
    if (d) memset(d, 0, COOKIE_PIECE);
    kfree(d);
}
static void storeCookie(Browser& b, const Doc* d, const char* host, const char* path, bool https, const char* line, bool script) {
    takeCookies(b);
    Buffer r;
    const char* top = d->frame && strcmp(d->site, d->top) ? d->top : "";
    r.append(top, strlen(top) + 1);
    const size_t head = r.len;
    jarOf(b, d).store(host, path, https, line, clockUnixTime(), script, &r);
    if (r.len > head && r.len <= COOKIE_PIECE && shares(b)) {
        uint64_t key = 1469598103934665603ull; // of all but the value, which stands last
        const char* t = r.data + head;
        auto count = [&](const char* s) { do key = (key ^ static_cast<uint8_t>(*s)) * 1099511628211ull; while (*s++); };
        count(top);
        t += strlen(t) + 1;
        for (int i = 0; i < 3; i++) { count(t); t += strlen(t) + 1; }
        cookiesPut(key ? key : 1, reinterpret_cast<const uint8_t*>(r.data), static_cast<uint32_t>(r.len));
    }
    wipe(r);
}
static void clearCookies(Browser& b) {
    b.jar.clear();
    while (Jar* p = b.parts) { b.parts = p->next; p->jar.clear(); forgetText(p->top); kfree(p); }
}
static bool mayFrame(const Doc* d, const char* url, const WebResult& r) { // does this page let itself be shown inside that one?
    char* v = static_cast<char*>(kmallocAny(8192));
    if (!v) return false;
    char own[300];
    const char* p = findText(url, "://");
    copyText(own, sizeof(own), url);
    if (p) for (char* q = own + (p - url) + 3; *q; q++) if (*q == '/' || *q == '?' || *q == '#') { *q = '\0'; break; }
    bool good = true;
    const char* list = webHeader(r.head, "Content-Security-Policy", v, 8192) ? findText(v, "frame-ancestors") : nullptr;
    if (list) { // the newer rule counts instead of the older
        char host[256];
        urlHost(d->around, host, sizeof(host));
        good = false;
        for (list += 15; *list && *list != ';' && *list != ',' && !good;) {
            while (*list == ' ') list++;
            size_t n = 0;
            while (list[n] && list[n] != ' ' && list[n] != ';' && list[n] != ',') n++;
            char w[300];
            copyText(w, n + 1 < sizeof(w) ? static_cast<uint32_t>(n + 1) : sizeof(w), list);
            list += n;
            if (!strcmp(w, "*") || !strcmp(w, "https:")) good = true;
            else if (!strcmp(w, "'self'")) good = !strcmp(own, d->around);
            else if (w[0] && w[0] != '\'') {
                const char* h = findText(w, "://");
                h = h ? h + 3 : w;
                char name[256];
                copyText(name, sizeof(name), h);
                for (char* q = name; *q; q++) if (*q == ':' || *q == '/') { *q = '\0'; break; }
                good = startsWith(name, "*.") ? endsWith(host, name + 1) : !strcmp(host, name);
            }
        }
    } else if (webHeader(r.head, "X-Frame-Options", v, 8192)) {
        for (char* q = v; *q; q++) *q = lowerChar(*q);
        good = startsWith(v, "deny") ? false : startsWith(v, "sameorigin") ? !strcmp(own, d->around) : true;
    }
    kfree(v);
    return good;
}

enum Want { WANT_PAGE, WANT_CSS, WANT_PICTURE, WANT_SCRIPT, WANT_DATA, WANT_FILM };
static bool isInside(const char* host) { IpAddr a; return strcmp(host, "localhost") == 0 || (parseIpAddr(host, &a) && ipInside(a)); }
static void originOf(const char* url, char* out, uint32_t cap) { // scheme://host:port
    copyText(out, cap, url);
    const char* p = findText(out, "://");
    if (!p) { out[0] = '\0'; return; }
    for (char* q = const_cast<char*>(p) + 3; *q; q++) if (*q == '/' || *q == '?' || *q == '#') { *q = '\0'; break; }
}
static bool allowed(const WebResult& r, const char* origin, bool cookies) { // may a script of `origin` see this?
    char v[300];
    if (!webHeader(r.head, "Access-Control-Allow-Origin", v, sizeof(v))) return false;
    if (strcmp(v, "*") == 0) return !cookies;
    return strcmp(v, origin) == 0 && (!cookies || (webHeader(r.head, "Access-Control-Allow-Credentials", v, sizeof(v)) && strcmp(v, "true") == 0));
}
static bool listed(const char* list, const char* name, size_t n, bool any) { // name is one of a, b, c
    for (const char* p = list; *p;) {
        while (*p == ' ' || *p == ',') p++;
        size_t k = 0;
        while (p[k] && p[k] != ',' && p[k] != ' ') k++;
        if (any && k == 1 && *p == '*') return true;
        bool same = k == n;
        for (size_t i = 0; i < k && same; i++) same = lowerChar(p[i]) == lowerChar(name[i]);
        if (same) return true;
        p += k;
    }
    return false;
}
// Requests that a form could not have made need the other site's word first.
static bool permitted(Doc* d, const Ask* a, const char* method, const char* url, const char* origin, bool cookies, WebRequest q, WebResult* r) {
    static const char* const FORMS[] = {"application/x-www-form-urlencoded", "multipart/form-data", "text/plain"};
    Buffer names;
    for (const char* l = a->head; *l;) {
        size_t n = 0, end = 0;
        while (l[n] && l[n] != ':' && l[n] != '\n') n++;
        for (end = n; l[end] && l[end] != '\n';) end++;
        bool plain = listed("accept, accept-language, content-language, range", l, n, false);
        if (listed("content-type", l, n, false)) for (const char* t : FORMS) { const char* f = findText(l, t); if (f && f < l + end) plain = true; }
        if (!plain && n) { if (names.len) names.append(","); for (size_t i = 0; i < n; i++) { char c = lowerChar(l[i]); names.append(&c, 1); } }
        l += end + (l[end] ? 1 : 0);
    }
    bool simple = listed("GET, HEAD, POST", method, strlen(method), false);
    if (simple && !names.len) return true;
    uint32_t mark = 2166136261u;
    const char* const parts[] = {names.text(), method, url};
    for (const char* t : parts) for (; *t && (t != url || *t != '?'); t++) mark = (mark ^ static_cast<uint8_t>(*t)) * 16777619u;
    mark |= 1;
    for (uint32_t c : d->checked) if (c == mark) { names.release(); return true; }
    Buffer head;
    appendFormat(head, "Accept: */*\r\nAccept-Language: en-US,en;q=0.5\r\nAccept-Encoding: gzip, deflate\r\nAccess-Control-Request-Method: %s\r\n", method);
    if (names.len) appendFormat(head, "Access-Control-Request-Headers: %s\r\n", names.text());
    appendFormat(head, "Origin: %s\r\nConnection: keep-alive\r\nSec-Fetch-Dest: empty\r\nSec-Fetch-Mode: cors\r\nSec-Fetch-Site: cross-site\r\n", origin);
    q.method = "OPTIONS";
    q.headers = head.text();
    q.body = nullptr;
    q.bodyLen = 0;
    char v[1200];
    bool ok = webFetch(q, r) && r->status >= 200 && r->status < 300 && allowed(*r, origin, cookies);
    if (ok && !simple) ok = webHeader(r->head, "Access-Control-Allow-Methods", v, sizeof(v)) && listed(v, method, strlen(method), !cookies);
    if (ok && names.len) {
        ok = webHeader(r->head, "Access-Control-Allow-Headers", v, sizeof(v));
        for (const char* p = names.text(); *p && ok;) { size_t n = 0; while (p[n] && p[n] != ',') n++; ok = listed(v, p, n, !cookies); p += n + (p[n] ? 1 : 0); }
    }
    if (ok) d->checked[d->checks++ & 15] = mark;
    r->release();
    head.release();
    names.release();
    return ok;
}
// One address with its redirects. Fills r; the final address is in url. False
// with the reason in why, or an empty one if it was blocked.
static void filmArrives(void* o, WebResult* r) { // what has come goes to the player at once
    Film& f = *static_cast<Film*>(o);
    if (!f.p || f.d->stop) { r->body.limit = 0; return; }
    if (r->status != 200 && r->status != 206) return;
    if (!f.good) {
        f.good = true;
        char n[32];
        uint32_t left = 0;
        if (webHeader(r->head, "Content-Length", n, sizeof(n)) && parseNumber(n, &left)) f.total = static_cast<uint32_t>(f.data.len) + left;
        if (f.data.len && r->status != 206) f.data.clear(); // it begins anew
    }
    if (!f.data.append(r->body.data, r->body.len)) { r->body.limit = 0; return; }
    r->body.clear();
    // Nobody may want to see it: the start is enough until then.
    while (f.p && !f.d->stop && f.p->paused && !f.p->touched && f.p->ready >= 2 && f.data.len > 3u << 20 && !taskCurrent()->killed) cpuRelax();
}
static void sockPut(Sock& s, char kind, const void* d, size_t n) { // for the scripts
    const uint32_t size = static_cast<uint32_t>(n);
    s.in.limit = 64u << 20;
    if (s.gone) return;
    if (s.in.len + n + 5 > s.in.limit) { s.gone = true; return; }
    s.in.append(&kind, 1); s.in.append(&size, 4); s.in.append(d, n);
}
static void eventsArrive(void* owner, WebResult* r) {
    Sock& s = *static_cast<Sock*>(owner);
    if (!s.begun) {
        char type[64];
        if (r->status != 200 || !webHeader(r->head, "Content-Type", type, sizeof(type)) || !startsWith(type, "text/event-stream") || (!s.same && !allowed(*r, s.origin, s.cookies))) return;
        s.begun = true;
        sockPut(s, 'o', "", 0);
    }
    sockPut(s, 'b', r->body.data, r->body.len);
    r->body.clear();
    while (s.in.len > 4u << 20 && !s.gone && !s.d->stop && !taskCurrent()->killed) cpuRelax();
    if (s.gone || s.d->stop) r->body.limit = 0; // the next piece ends it
}
// ---- What the developer tools show; kept whether or not they are open, see devtools.inc ----
static void saidDrop(Browser& b) { for (int i = 0; i < b.said.n; i++) forgetText(b.said.at[i].text); b.said.release(); }
static void netDrop(Browser& b) { while (NetLine* n = b.net) { b.net = n->next; forgetText(n->url); forgetText(n->head); memset(static_cast<void*>(n), 0, sizeof(*n)); kfree(n); } b.netCount = 0; }
static void sayTo(Browser& b, char kind, const char* text) {
    if (b.said.n >= 1000) { for (int i = 0; i < 200; i++) forgetText(b.said.at[i].text); b.said.n -= 200; memmove(b.said.at, b.said.at + 200, static_cast<size_t>(b.said.n) * sizeof(Said)); }
    size_t n = strlen(text);
    if (n > 4000) { n = 4000; while (n && (text[n] & 0xC0) == 0x80) n--; }
    char* t = static_cast<char*>(kmallocAny(n + 1));
    if (!t) return;
    memcpy(t, text, n); t[n] = '\0';
    Said* s = b.said.add();
    if (s) *s = {kind, t}; else kfree(t);
}
static uint32_t netBegins(Browser& b, int want, const char* method, const char* url) {
    NetLine* n = static_cast<NetLine*>(kmallocAny(sizeof(NetLine)));
    if (!n) return 0;
    memset(static_cast<void*>(n), 0, sizeof(*n));
    n->id = ++b.netId; n->want = static_cast<uint8_t>(want); n->began = timerMillis(); n->busy = true;
    n->url = copyOf(url);
    copyText(n->method, sizeof(n->method), method);
    NetLine** p = &b.net;
    while (*p) p = &(*p)->next;
    *p = n;
    if (++b.netCount > 400) { NetLine* old = b.net; b.net = old->next; b.netCount--; forgetText(old->url); forgetText(old->head); kfree(old); }
    return b.netId;
}
static void netEnds(Browser& b, uint32_t id, bool ok, const WebResult& r, const char* why, const char* url) {
    for (NetLine* n = b.net; n; n = n->next) if (n->id == id) {
        n->busy = false; n->ok = ok; n->took = timerMillis() - n->began;
        n->status = r.status; n->bytes = static_cast<uint32_t>(r.body.len);
        copyText(n->why, sizeof(n->why), ok ? "" : *why ? why : "Blocked: a tracker");
        if (n->url && strcmp(n->url, url)) { if (char* last = copyOf(url)) { forgetText(n->url); n->url = last; } }
        if (r.head.len && r.head.len < 16384) n->head = copyOf(const_cast<WebResult&>(r).head.text());
        return;
    }
}

// ---- The blocker ----
static bool blockerOff(const Browser& b, const Doc* d) {
    char key[260];
    const char* site = d->frame && d->top[0] ? d->top : d->site;
    if (!*site) return false;
    formatText(key, sizeof(key), " %s ", site);
    return findText(b.open, key) != nullptr;
}
static void blockerSwitch(Browser& b, const char* site) {
    char key[260];
    formatText(key, sizeof(key), " %s ", site);
    if (char* at = const_cast<char*>(findText(b.open, key))) { size_t n = strlen(site) + 1; memmove(at, at + n, strlen(at + n) + 1); if (!b.open[1]) b.open[0] = '\0'; return; }
    const size_t n = strlen(b.open);
    if (n + strlen(key) >= sizeof(b.open)) b.open[0] = '\0';
    if (!b.open[0]) copyText(b.open, sizeof(b.open), key); else copyText(b.open + n, static_cast<uint32_t>(sizeof(b.open) - n), key + 1);
}
static bool stopIt(Browser* b, Doc* d, const char* host, char* why) {
    d->blocked++;
    b->blocked++;
    why[0] = '\0';
    const size_t n = strlen(d->stopped), k = strlen(host);
    for (const char* p = d->stopped; (p = findText(p, host)); p++) if ((p == d->stopped || p[-1] == ' ') && p[k] == ' ') return false;
    if (n + k + 2 < sizeof(d->stopped)) { memcpy(d->stopped + n, host, k); d->stopped[n + k] = ' '; d->stopped[n + k + 1] = '\0'; }
    return false;
}

static bool fetchIt(Doc* d, Want want, char* url, WebSession* session, WebResult* r, char* why, uint32_t whyCap, const Ask* a = nullptr, Film* film = nullptr, Sock* line = nullptr) {
    Browser* b = d->owner;
    const char* method = a ? a->method : want == WANT_PAGE && d->postType ? "POST" : "GET";
    bool withBody = true;
    const bool socket = line && !line->events;
    char origin[300];
    originOf(d->url, origin, sizeof(origin));
    if (isOnion(d->site)) copyText(origin, sizeof(origin), "null"); // the outside need not know that name
    copyText(why, whyCap, "Closed");
    if (!b || d->stop) return false;
    int cleaned = 0;
    for (int hop = 0; hop < 12; hop++) {
        WebUrl* u = static_cast<WebUrl*>(kmallocAny(sizeof(WebUrl)));
        if (!u) { copyText(why, whyCap, "Not enough memory"); return false; }
        struct Free { WebUrl* u; ~Free() { kfree(u); } } hold = {u};
        if (!a) cleaned += cleanUrl(url, URL_MAX_LEN);
        if (!webParseUrl(url, u)) { copyText(why, whyCap, "This address is malformed or uses something other than http and https"); return false; }
        bool onion = isOnion(u->host), upgraded = false;
        char site[256];
        siteOf(u->host, site, sizeof(site));
        if (onion && !torModeActive()) { copyText(why, whyCap, "Onion sites exist only inside Tor. Switch Tor on first."); return false; }
        if (want == WANT_PAGE) copyText(d->site, sizeof(d->site), site);
        if (sameHouse(u->host, d->site) || (d->frame && sameHouse(u->host, d->top)) || blockerOff(*b, d)) {}
        else if (d->frame && want == WANT_PAGE ? strcmp(site, d->top) && (isTracker(u->host) || isAdvert(u->host, u->path)) : want != WANT_PAGE && strcmp(site, d->site) && strcmp(site, d->top) && (isTracker(u->host) || isAdvert(u->host, u->path))) return stopIt(b, d, u->host, why);
        if ((want != WANT_PAGE || d->frame) && !d->inside && isInside(u->host)) return stopIt(b, d, u->host, why);
        if (!u->https && !onion && !(d->allowPlain && strcmp(site, d->site) == 0)) { // never in the clear without being asked to
            char* t = copyOf(url);
            if (!t) return false;
            const char* rest = findText(t, "://");
            formatText(url, URL_MAX_LEN, "https%s", rest ? rest : "");
            kfree(t);
            if (!webParseUrl(url, u)) return false;
            if (u->port == 80) u->port = 443;
            upgraded = true;
        }
        Buffer head;
        bool own = strcmp(site, d->site) == 0; // others neither get cookies nor may set any
        char to[300];
        originOf(url, to, sizeof(to));
        bool same = own && (strcmp(to, origin) == 0 || isOnion(d->site)), cookies = own && (!a || a->script || a->cookies);
        if (want == WANT_DATA) {
            const char* accept = "";
            for (const char* l = a->head; *l;) { if (startsWith(l, "accept:")) accept = l; while (*l && *l != '\n') l++; if (*l) l++; }
            if (*accept) { head.append("Accept:"); for (accept += 7; *accept && *accept != '\n'; accept++) head.append(accept, 1); head.append("\n"); } else head.append("Accept: */*\r\n");
            for (const char* l = a->head; *l;) { size_t n = 0; while (l[n] && l[n] != '\n') n++; n += l[n] ? 1 : 0; if (!startsWith(l, "accept:")) head.append(l, n); l += n; }
        }
        if (film) appendFormat(head, "Range: bytes=%u-\r\n", static_cast<uint32_t>(film->data.len));
        appendFormat(head, "%s%s%sAccept-Language: en-US,en;q=0.5\r\nAccept-Encoding: %s\r\nSec-GPC: 1\r\nConnection: %s\r\n",
            want == WANT_DATA ? "" : "Accept: ", want == WANT_PAGE ? "text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8" : want == WANT_CSS ? "text/css,*/*;q=0.1" : want == WANT_PICTURE ? "image/webp,image/png,image/svg+xml,image/*;q=0.8,*/*;q=0.5" : want == WANT_SCRIPT ? "*/*" : want == WANT_FILM ? "video/mp4,video/*;q=0.9,audio/*;q=0.8,*/*;q=0.5" : "", want == WANT_DATA ? "" : "\r\n", film || line ? "identity" : "gzip, deflate", socket ? "Upgrade" : "keep-alive");
        // Where the request comes from: the whole address only within one origin, to others no
        // more than its beginning. A page that is opened anew is told nothing.
        if (!onion && !isOnion(d->site)) {
            const char* from = want == WANT_PAGE ? d->frame ? d->around : "" : same ? d->url : origin;
            if (*from && (u->https || !startsWith(from, "https"))) {
                size_t n = 0;
                while (from[n] && from[n] != '#') n++;
                head.append("Referer: ");
                head.append(from, n);
                head.append(want != WANT_PAGE && same ? "\r\n" : "/\r\n");
            }
        }
        if (want == WANT_PAGE && d->frame) appendFormat(head, "Upgrade-Insecure-Requests: 1\r\nSec-Fetch-Dest: iframe\r\nSec-Fetch-Mode: navigate\r\nSec-Fetch-Site: %s\r\n", !strcmp(to, d->around) ? "same-origin" : !strcmp(site, d->top) ? "same-site" : "cross-site");
        else if (want == WANT_PAGE) head.append("Upgrade-Insecure-Requests: 1\r\nSec-Fetch-Dest: document\r\nSec-Fetch-Mode: navigate\r\nSec-Fetch-Site: none\r\nSec-Fetch-User: ?1\r\n");
        else appendFormat(head, "Sec-Fetch-Dest: %s\r\nSec-Fetch-Mode: %s\r\nSec-Fetch-Site: %s\r\n", want == WANT_CSS ? "style" : want == WANT_PICTURE ? "image" : want == WANT_SCRIPT ? "script" : want == WANT_FILM ? "video" : "empty", socket ? "websocket" : want == WANT_DATA ? "cors" : "no-cors", !own ? "cross-site" : same ? "same-origin" : "same-site");
        bool post = withBody && strcmp(method, "GET") && strcmp(method, "HEAD");
        if (want == WANT_DATA && (!same || post || socket)) appendFormat(head, "Origin: %s\r\n", origin);
        if (cookies) {
            size_t before = head.len;
            head.append("Cookie: ");
            size_t empty = head.len;
            takeCookies(*b);
            jarOf(*b, d).header(u->host, u->path, u->https, clockUnixTime(), head);
            if (head.len == empty) { head.len = before; head.data[before] = '\0'; } else head.append("\r\n");
        }
        if (post && !a) {
            appendFormat(head, "Content-Type: %s\r\n", d->postType);
            if (!onion) appendFormat(head, "Origin: %s://%s\r\n", u->https ? "https" : "http", u->host);
        }
        g_torSite = siteKey(*b, circuitOf(d));
        WebRequest q;
        q.url = url;
        q.method = method;
        q.headers = head.text();
        q.userAgent = browserAgent();
        const Buffer& form = a ? a->body : d->post;
        if (post) { q.body = reinterpret_cast<const uint8_t*>(form.text()); q.bodyLen = static_cast<uint32_t>(form.len); }
        q.maxBytes = want == WANT_PAGE || a ? 64u << 20 : 24u << 20;
        if (film) { q.maxBytes = bigLimit() / 2 > 1u << 30 ? 1u << 30 : static_cast<uint32_t>(bigLimit() / 2); q.owner = film; q.arriving = filmArrives; }
        if (line) { q.upgrade = socket; line->same = same; line->cookies = cookies; copyText(line->origin, sizeof(line->origin), origin); if (!socket) { q.owner = line; q.arriving = eventsArrive; } }
        q.timeoutMs = a ? 60000 : 25000; // some answer only when there is news
        // Asking an authority whether a certificate still counts tells it, and
        // everybody on the way, which site is visited. Inside Tor nobody learns who asks.
        q.ignoreRevocation = true;
        q.stapleOnly = !torModeActive() || want != WANT_PAGE;
        q.rotate = true;
        q.session = session;
        q.publicOnly = (want != WANT_PAGE || d->frame) && !d->inside;
        bool ok = want != WANT_DATA || same || socket || permitted(d, a, method, url, origin, cookies, q, r);
        if (ok) ok = webFetch(q, r); else copyText(r->error, sizeof(r->error), "The other site does not allow this");
        head.release();
        b = d->owner;
        if (!b || d->stop) { copyText(why, whyCap, "Stopped"); return false; }
        if (!ok) {
            copyText(why, whyCap, r->error);
            if (upgraded && want == WANT_PAGE && r->code != 130) d->state = DOC_PLAIN;
            return false;
        }
        d->bytes += static_cast<uint32_t>(r->head.len + r->body.len);
        if (want == WANT_PAGE && !d->frame) d->inside = r->inside;
        if (want == WANT_PAGE && d->frame && (r->status < 300 || r->status >= 400) && !mayFrame(d, url, *r)) { copyText(why, whyCap, "This site does not want to be shown inside others"); return false; }
        if (want == WANT_DATA && !same && !socket && !allowed(*r, origin, cookies)) { copyText(why, whyCap, "The other site does not allow this"); return false; }
        if (cookies) for (const char* l = r->head.text(); *l;) {
            size_t n = 0;
            while (l[n] && l[n] != '\n') n++;
            char name[12];
            copyText(name, sizeof(name), l);
            if (sameNoCase(name, "set-cookie:")) {
                size_t from = 11, to = n;
                while (from < to && l[from] == ' ') from++;
                while (to > from && (l[to - 1] == '\r' || l[to - 1] == ' ')) to--;
                char* c = static_cast<char*>(kmallocAny(to - from + 1));
                if (c) { memcpy(c, l + from, to - from); c[to - from] = '\0'; storeCookie(*b, d, u->host, u->path, u->https, c, false); kfree(c); }
            }
            l += n + (l[n] ? 1 : 0);
        }
        if (r->status == 301 || r->status == 302 || r->status == 303 || r->status == 307 || r->status == 308) {
            char* to = static_cast<char*>(kmallocAny(URL_MAX_LEN * 2));
            if (!to) return false;
            bool good = webHeader(r->head, "Location", to, URL_MAX_LEN) && urlJoin(url, to, to + URL_MAX_LEN, URL_MAX_LEN) && startsWith(to + URL_MAX_LEN, "http");
            if (good) copyText(url, URL_MAX_LEN, to + URL_MAX_LEN);
            kfree(to);
            if (good) {
                if ((r->status == 303 && strcmp(method, "HEAD")) || (post && r->status < 303)) { method = "GET"; withBody = false; }
                continue;
            }
        }
        char coding[32];
        if (webHeader(r->head, "Content-Encoding", coding, sizeof(coding)) && !sameNoCase(coding, "identity") && r->body.len) {
            Buffer plain;
            if (!(findText(coding, "gzip") || findText(coding, "deflate")) || (!gunzip(reinterpret_cast<const uint8_t*>(r->body.data), r->body.len, plain, 96u << 20) && !plain.len)) {
                plain.release();
                formatText(why, whyCap, "The answer is packed in a way that cannot be read (%s)", coding);
                return false;
            }
            wipe(r->body);
            r->body = plain;
        }
        if (want == WANT_PAGE) { d->cleaned = cleaned; b->cleaned += cleaned; formatText(d->security, sizeof(d->security), "%s", !u->https ? onion ? "Onion site: encrypted by Tor itself" : "NOT encrypted" : "Encrypted and verified (HTTPS)"); }
        return true;
    }
    copyText(why, whyCap, "Too many redirects");
    return false;
}

static bool fetch(Doc* d, Want want, char* url, WebSession* session, WebResult* r, char* why, uint32_t whyCap, const Ask* a = nullptr, Film* film = nullptr, Sock* line = nullptr) {
    const uint32_t id = d->owner && !d->internal ? netBegins(*d->owner, want, a ? a->method : want == WANT_PAGE && d->postType ? "POST" : "GET", url) : 0;
    const bool ok = fetchIt(d, want, url, session, r, why, whyCap, a, film, line);
    if (id && d->owner) netEnds(*d->owner, id, ok, *r, why, url);
    return ok;
}
// A name for a file that a stranger wrote: only plain letters, and never hidden.
static void safeName(const char* t, size_t len, char* out, uint32_t cap) {
    uint32_t n = 0;
    for (size_t i = 0; i < len && n + 1 < cap; i++) {
        char c = t[i];
        if (c == '%' && i + 2 < len) { auto hex = [](char h) { h = lowerChar(h); return h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : -1; }; const int a = hex(t[i + 1]), b = hex(t[i + 2]); if (a >= 0 && b >= 0) { c = static_cast<char>(a << 4 | b); i += 2; } }
        out[n++] = (c >= '0' && c <= '9') || (lowerChar(c) >= 'a' && lowerChar(c) <= 'z') || c == '-' || c == '_' || (c == '.' && n) ? c : '_';
    }
    out[n] = '\0';
}
static void givenName(const char* head, char* out, uint32_t cap) { // of Content-Disposition
    const char* p = findText(head, "filename*=");
    if (p) { p += 10; const char* q = findText(p, "''"); if (q) p = q + 2; } else if ((p = findText(head, "filename="))) p += 9; else return;
    if (*p == '"') p++;
    size_t n = 0;
    while (p[n] && p[n] != '"' && p[n] != ';') n++;
    for (size_t i = 0; i < n; i++) if (p[i] == '/' || p[i] == '\\') { p += i + 1; n -= i + 1; i = static_cast<size_t>(-1); }
    safeName(p, n, out, cap);
}
static void loadDoc(Doc* d) {
    WebResult* r = static_cast<WebResult*>(kmallocAny(sizeof(WebResult)));
    if (!r) { copyText(d->problem, sizeof(d->problem), "Not enough memory"); d->state = DOC_FAILED; return; }
    *r = WebResult();
    if (!fetch(d, WANT_PAGE, d->url, nullptr, r, d->problem, sizeof(d->problem))) { if (d->state != DOC_PLAIN) d->state = DOC_FAILED; }
    else {
        char type[128], disposition[400];
        if (!webHeader(r->head, "Content-Type", type, sizeof(type))) type[0] = '\0';
        for (char* p = type; *p; p++) *p = lowerChar(*p);
        const char* body = r->body.text();
        const char* p = body;
        while (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t') p++;
        d->status = r->status;
        const bool told = webHeader(r->head, "Content-Disposition", disposition, sizeof(disposition)), attachment = d->asFile || (told && startsWith(disposition, "attachment"));
        if (told) givenName(disposition, d->name, sizeof(d->name));
        d->html = !attachment && (startsWith(type, "text/html") || findText(type, "xhtml") || (!type[0] && *p == '<'));
        copyText(d->type, sizeof(d->type), type[0] ? type : d->html ? "text/html" : "application/octet-stream");
        if (char* c = const_cast<char*>(findText(d->type, ";"))) *c = '\0';
        if (attachment && !startsWith(d->type, "application/pdf")) copyText(d->type, sizeof(d->type), "file");
        if (d->html || startsWith(d->type, "text/") || startsWith(d->type, "application/json") || startsWith(d->type, "application/xml")) {
            const char* set = findText(type, "charset=");
            char name[32];
            copyText(name, sizeof(name), set ? set + 8 : "");
            toUtf8(r->body, set ? name : nullptr, d->body);
            wipe(r->body);
        } else d->body = r->body, r->body = Buffer();
        d->kept = true;
        d->state = DOC_READY;
    }
    r->release();
    kfree(r);
}
static void loadRes(Doc* d, Res* s, WebSession* session) {
    WebResult* r = static_cast<WebResult*>(kmallocAny(sizeof(WebResult)));
    char* url = static_cast<char*>(kmallocAny(URL_MAX_LEN));
    char why[128];
    bool ok = false;
    if (r && url) {
        *r = WebResult();
        copyText(url, URL_MAX_LEN, s->url);
        bool data = startsWith(url, "data:");
        if (data) { // the picture is in the address itself: s->url, which can be longer
            const char* t = findText(s->url, ",");
            bool coded = t && findText(s->url, ";base64") && findText(s->url, ";base64") < t;
            uint32_t v = 0;
            int bits = 0;
            r->body.limit = 24u << 20;
            for (t = t ? t + 1 : ""; *t; t++) {
                char c = *t;
                if (coded) {
                    int k = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' || c == '-' ? 62 : c == '/' || c == '_' ? 63 : -1;
                    if (k < 0) continue;
                    v = v << 6 | static_cast<uint32_t>(k); bits += 6;
                    if (bits < 8) continue;
                    bits -= 8;
                    c = static_cast<char>(v >> bits);
                }
                r->body.append(&c, 1);
            }
            ok = r->body.len != 0;
        } else ok = fetch(d, s->css ? WANT_CSS : WANT_PICTURE, url, session, r, why, sizeof(why));
        if (!ok) { s->blocked = !data && !why[0]; s->problem = s->blocked ? "blocked: a tracker" : "did not load"; }
        else if (!data && r->status >= 400) { ok = false; s->problem = "not found"; }
        else if (s->css) {
            char type[64];
            const char* set = !data && webHeader(r->head, "Content-Type", type, sizeof(type)) ? findText(type, "charset=") : nullptr;
            char* longer = copyOf(url); // relative addresses in it start from here
            if (longer) { kfree(s->url); s->url = longer; }
            toUtf8(r->body, set ? set + 8 : "utf-8", s->text);
        } else {
            s->pic = decodeImage(reinterpret_cast<const uint8_t*>(r->body.data), r->body.len, &s->problem);
            if (s->pic && !s->pic->source && (s->pic->w > 2400 || s->pic->h > 6000)) { // more than anybody sees
                int w = s->pic->w > 2400 ? 2400 : s->pic->w, h = static_cast<int>(static_cast<int64_t>(s->pic->h) * w / s->pic->w);
                if (Picture32* small = scaleImage(s->pic, w, h > 0 ? h : 1)) { freeImage(s->pic); s->pic = small; }
            }
            ok = s->pic != nullptr;
        }
        wipe(r->body);
        r->release();
    } else s->problem = "not enough memory";
    kfree(r);
    kfree(url);
    s->state = ok ? R_DONE : R_FAILED;
}
static void loadAsk(Doc* d, Ask* a, WebSession* session) {
    WebResult* r = static_cast<WebResult*>(kmallocAny(sizeof(WebResult)));
    char* url = static_cast<char*>(kmallocAny(URL_MAX_LEN));
    char why[128];
    bool ok = r && url;
    if (ok) {
        *r = WebResult();
        copyText(url, URL_MAX_LEN, a->url);
        ok = fetch(d, a->script ? WANT_SCRIPT : WANT_DATA, url, session, r, why, sizeof(why), a);
        if (ok && !a->gone) {
            a->status = r->status;
            if (char* last = copyOf(url)) { forgetText(a->url); a->url = last; }
            char type[128];
            const char* set = a->script && webHeader(r->head, "Content-Type", type, sizeof(type)) ? findText(type, "charset=") : nullptr;
            if (set && !findText(set, "utf-8") && !findText(set, "UTF-8")) toUtf8(r->body, set + 8, a->outBody);
            else { a->outBody = r->body; r->body = Buffer(); }
            a->outHead = r->head; r->head = Buffer();
        }
        wipe(r->body);
        r->release();
    }
    kfree(r);
    kfree(url);
    a->state = ok ? R_DONE : R_FAILED;
}
static void base64Of(const uint8_t* d, int n, char* to) {
    static const char L[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (int i = 0; i < n; i += 3) {
        const uint32_t v = static_cast<uint32_t>(d[i]) << 16 | (i + 1 < n ? static_cast<uint32_t>(d[i + 1]) << 8 : 0) | (i + 2 < n ? d[i + 2] : 0u);
        *to++ = L[v >> 18]; *to++ = L[v >> 12 & 63]; *to++ = i + 1 < n ? L[v >> 6 & 63] : '='; *to++ = i + 2 < n ? L[v & 63] : '=';
    }
    *to = '\0';
}
static bool sockFrame(Sock& s, int kind, const uint8_t* d, size_t n) { // RFC 6455 5.2; what goes to a server is masked
    uint8_t h[14] = {static_cast<uint8_t>(0x80 | kind)}, *mask;
    int m = 2;
    if (n < 126) h[1] = static_cast<uint8_t>(0x80 | n);
    else if (n < 65536) { h[1] = 0x80 | 126; h[2] = static_cast<uint8_t>(n >> 8); h[3] = static_cast<uint8_t>(n); m = 4; }
    else { h[1] = 0x80 | 127; for (int i = 0; i < 8; i++) h[2 + i] = static_cast<uint8_t>(static_cast<uint64_t>(n) >> (56 - 8 * i)); m = 10; }
    mask = h + m;
    rng_bytes(mask, 4);
    s.out.limit = 64u << 20;
    const size_t at = s.out.len + static_cast<size_t>(m) + 4;
    if (at + n > s.out.limit || !s.out.append(h, static_cast<size_t>(m) + 4)) return false;
    if (n && !s.out.append(d, n)) { s.out.len = at - static_cast<size_t>(m) - 4; return false; }
    for (size_t i = 0; i < n; i++) s.out.data[at + i] = static_cast<char>(s.out.data[at + i] ^ mask[i & 3]);
    return true;
}
static void sockEnd(Sock& s, int code, const char* reason, size_t n) {
    Buffer b;
    appendFormat(b, "%d ", code);
    b.append(reason, n);
    sockPut(s, 'c', b.text(), b.len);
    b.release();
}
// Talks until one side ends it. The code of the end: 1006 when it broke.
static void sockTalk(Sock& s, WebSession* session) {
    static const uint32_t MOST = 32u << 20;
    Doc* d = s.d;
    Buffer raw, message;
    raw.limit = message.limit = MOST + 64;
    int kind = 0, code = 1006;
    const char* reason = "";
    char why[128];
    size_t whyLen = 0;
    uint8_t* piece = static_cast<uint8_t*>(kmallocAny(8192));
    uint32_t left = 0; // when we said goodbye
    bool open = piece != nullptr, dead = false;
    auto refuse = [&](int c) { const uint8_t e[2] = {static_cast<uint8_t>(c >> 8), static_cast<uint8_t>(c)}; sockFrame(s, 8, e, 2); code = 1006; open = false; };
    while (open && !d->stop && d->owner && !taskCurrent()->killed) {
        if (s.gone && !s.closing) { const uint8_t e[2] = {3, 0xE9}; s.closing = true; sockFrame(s, 8, e, 2); }
        if (s.out.len) {
            Buffer now = s.out;
            s.out = Buffer();
            const bool sent = webSessionWrite(session, reinterpret_cast<const uint8_t*>(now.data), static_cast<uint32_t>(now.len));
            wipe(now);
            if (!sent) break;
        }
        if (s.closing && !left) left = timerMillis() | 1;
        if (left && timerMillis() - left > (s.gone ? 300u : 5000u)) break;
        if (s.in.len > 16u << 20) { cpuRelax(); continue; }
        const uint32_t n = webSessionRead(session, piece, 8192, 30);
        if (!n) { if (dead) break; dead = !webSessionAlive(session); continue; } // what came before the end is still there to be read
        if (!raw.append(piece, n)) break;
        size_t at = 0;
        while (open && raw.len - at >= 2) {
            const uint8_t* f = reinterpret_cast<const uint8_t*>(raw.data) + at;
            const int what = f[0] & 15;
            uint64_t size = f[1] & 127;
            size_t head = size == 126 ? 4 : size == 127 ? 10 : 2;
            if (raw.len - at < head) break;
            if (head > 2) { size = 0; for (size_t i = 2; i < head; i++) size = size << 8 | f[i]; }
            const bool last = f[0] & 0x80;
            if (f[0] & 0x70 || f[1] & 0x80 || (what > 2 && what < 8) || what > 10 || (what >= 8 && (size > 125 || !last))) { refuse(1002); break; }
            if (size > MOST || message.len + size > MOST) { refuse(1009); break; }
            if (raw.len - at - head < size) break;
            const uint8_t* body = f + head;
            const size_t len = static_cast<size_t>(size);
            at += head + len;
            if (what == 9) sockFrame(s, 10, body, len);
            else if (what == 8) {
                code = len >= 2 ? body[0] << 8 | body[1] : 1005;
                whyLen = len > 2 ? len - 2 : 0;
                memcpy(why, body + 2, whyLen); reason = why;
                if (!s.closing) sockFrame(s, 8, body, len >= 2 ? 2 : 0);
                open = false;
            } else if (what < 3) {
                if ((what == 0) != (kind != 0)) { refuse(1002); break; }
                if (what) kind = what;
                if (len && !message.append(body, len)) { open = false; break; }
                if (last) { sockPut(s, kind == 1 ? 't' : 'b', message.text(), message.len); message.clear(); kind = 0; }
            }
        }
        if (at) { memmove(raw.data, raw.data + at, raw.len - at); raw.len -= at; }
    }
    if (s.out.len && !d->stop) webSessionWrite(session, reinterpret_cast<const uint8_t*>(s.out.data), static_cast<uint32_t>(s.out.len));
    wipe(raw); wipe(message);
    kfree(piece);
    sockEnd(s, code, reason, whyLen);
}
static void sockTask(void* arg) {
    Sock& s = *static_cast<Sock*>(arg);
    Doc* d = s.d;
    WebSession* session = webSessionCreate();
    WebResult* r = static_cast<WebResult*>(kmallocAny(sizeof(WebResult)));
    char* url = static_cast<char*>(kmallocAny(URL_MAX_LEN));
    char why[128], key[32], text[80], got[80];
    if (r) *r = WebResult();
    if (session && r && url) {
        copyText(url, URL_MAX_LEN, s.ask->url);
        if (!s.events) {
            uint8_t raw[20];
            rng_bytes(raw, 16);
            base64Of(raw, 16, key);
            Buffer h;
            appendFormat(h, "Upgrade: websocket\r\nSec-WebSocket-Version: 13\r\nSec-WebSocket-Key: %s\r\n%s", key, s.ask->head);
            forgetText(s.ask->head);
            s.ask->head = copyOf(h.text());
            h.release();
            formatText(text, sizeof(text), "%s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", key);
            sha1(reinterpret_cast<const uint8_t*>(text), static_cast<uint32_t>(strlen(text)), raw);
            base64Of(raw, 20, key);
        }
        const bool ok = s.ask->head && fetch(d, WANT_DATA, url, session, r, why, sizeof(why), s.ask, nullptr, &s);
        if (s.events) {
            if (ok && !s.begun) eventsArrive(&s, r); // nothing came yet
            sockEnd(s, r->status && !s.begun ? 1 : 0, "", 0); // 1: not to be tried again
        } else if (ok && r->status == 101 && webHeader(r->head, "Sec-WebSocket-Accept", got, sizeof(got)) && !strcmp(got, key)) {
            if (!webHeader(r->head, "Sec-WebSocket-Protocol", got, sizeof(got))) got[0] = '\0';
            sockPut(s, 'o', got, strlen(got));
            s.begun = true;
            sockTalk(s, session);
        } else sockEnd(s, 1006, "", 0);
    } else sockEnd(s, 1006, "", 0);
    if (r) { wipe(r->body); r->release(); }
    kfree(r); kfree(url);
    webSessionFree(session);
    s.over = true;
    release(d);
}
static void filmTask(void* arg) {
    Film* f = static_cast<Film*>(arg);
    Doc* d = f->d;
    for (int tries = 0; tries < 4 && f->p && !d->stop; tries++) { // goes on where it broke off
        WebResult* r = static_cast<WebResult*>(kmallocAny(sizeof(WebResult)));
        if (!r) break;
        *r = WebResult();
        size_t before = f->data.len;
        f->good = false;
        bool ok = fetch(d, WANT_FILM, f->url, nullptr, r, f->why, sizeof(f->why), nullptr, f);
        if (ok && r->status != 200 && r->status != 206 && !(r->status == 416 && before)) { formatText(f->why, sizeof(f->why), "The film was not delivered (%d)", r->status); r->release(); kfree(r); break; }
        r->release();
        kfree(r);
        if (ok) { f->done = true; break; }
        if (f->data.len == before) break;
        if (f->data.len > before + (1u << 20)) tries = 0;
    }
    if (!f->done) f->failed = true;
    while (f->p && !d->stop && d->owner) cpuRelax(); // the bytes stay as long as the player
    if (f->p) { f->p->load = nullptr; f->p->unload = nullptr; f->p->file = nullptr; f->p->fileLen = 0; playerFail(*f->p, 2, "Loading was stopped"); }
    d->tasks--;
    release(d);
    wipe(f->data);
    kfree(f);
}
static void docTask(void* arg) {
    Doc* d = static_cast<Doc*>(arg);
    loadDoc(d);
    d->tasks--;
    release(d);
}
static void resTask(void* arg) {
    Doc* d = static_cast<Doc*>(arg);
    WebSession* session = webSessionCreate();
    uint32_t idle = timerMillis();
    for (;;) {
        Res* next = nullptr;
        for (Res* r = d->res; r && !d->stop; r = r->next) if (r->state == R_WAIT && (!next || (r->css && !next->css))) next = r;
        Ask* ask = nullptr;
        if (!next || !next->css) for (Ask* a = d->asks; a && !d->stop; a = a->next) if (a->state == R_WAIT && !a->gone && (!ask || (a->script && !ask->script))) ask = a;
        if (!d->owner || d->stop) break;
        if (ask) { ask->state = R_BUSY; loadAsk(d, ask, session); idle = timerMillis(); continue; }
        if (next) { next->state = R_BUSY; loadRes(d, next, session); idle = timerMillis(); continue; }
        if (!d->live || timerMillis() - idle > 4000) break; // scripts often want more, and the connection is there
        d->idle++;
        cpuRelax();
        d->idle--;
    }
    webSessionFree(session);
    d->tasks--;
    release(d);
}
static bool startTask(Doc* d, void (*entry)(void*), const char* name) {
    d->refs++;
    d->tasks++;
    if (taskStart(entry, d, name, 192u << 10)) return true;
    d->refs--;
    d->tasks--;
    return false;
}
static void wantHelpers(Doc* d) {
    int waiting = 0;
    for (Res* r = d->res; r; r = r->next) waiting += r->state == R_WAIT;
    for (Ask* a = d->asks; a; a = a->next) waiting += a->state == R_WAIT && !a->gone;
    for (int more = waiting - d->idle; more > 0 && d->tasks < (d->live ? 8 : 5) && startTask(d, resTask, "browser-load"); more--) {}
}
static Res* resource(Doc* d, const char* base, const char* from, bool css) {
    Res** end = &d->res;
    size_t n = strlen(from);
    bool data = startsWith(from, "data:");
    char* url = static_cast<char*>(kmallocAny(data ? n + 1 : URL_MAX_LEN));
    if (!url) return nullptr;
    if (data) memcpy(url, from, n + 1);
    else if (!urlJoin(base, from, url, URL_MAX_LEN) || !startsWith(url, "http")) { kfree(url); return nullptr; }
    int count = 0;
    for (; *end; end = &(*end)->next, count++) if ((*end)->css == css && strcmp((*end)->from, url) == 0) { kfree(url); return *end; }
    Res* r = count < 600 ? static_cast<Res*>(kmallocAny(sizeof(Res))) : nullptr;
    if (!r) { kfree(url); return nullptr; }
    memset(static_cast<void*>(r), 0, sizeof(*r));
    r->text = Buffer();
    r->from = url;
    r->url = copyOf(url);
    r->css = css;
    if (!r->url) { kfree(url); kfree(r); return nullptr; }
    *end = r;
    return r;
}

// ---------------------------------------------------------------------------
// From a document to a laid out page
// ---------------------------------------------------------------------------
static bool isBlank(char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r' || c == '\f'; }
struct Shown { Elem* n; Res* r; bool told; }; // told: scripts know that it is there
struct Behind { Fit* f; Res* r; };
struct Known { const char *url, *base; Res* r; };
struct Drawn { Elem* n; uint32_t stamp; Picture32* pic; };
struct Built { Page page; List<Shown> pictures, sheets; List<Behind> backs; List<Known> known; List<Drawn> drawings; bool styled = false, waiting = false; int css = -1, width = 0, zoom = 0; }; // what the styles were made for

static void addSheet(Doc* d, Page& p, Res* r, int depth, bool* waiting) {
    if (!r || depth > 5) return;
    if (r->state == R_WAIT || r->state == R_BUSY) { *waiting = true; return; }
    if (r->state != R_DONE) return;
    const char *at = r->text.text(), *end = at + r->text.len;
    while (const char* i = cssImport(at, end, p.look)) addSheet(d, p, resource(d, r->url, i, true), depth + 1, waiting);
    p.sheetBase = r->url;
    cssAdd(p, r->text.text(), r->text.len, false, 0);
    p.sheetBase = nullptr;
}
static bool isOn(const Page& p, const Elem* n) { const char* m = attrOf(n, "media"); return !m || mediaMatches(p, m, strlen(m)); }
static const char* baseOf(const Doc* d, const Page& p) { return p.base && startsWith(p.base, "http") ? p.base : d->url; }
// Collect the styles. *waiting: some are still on their way.
static void style(Doc* d, Built& b, int width, int zoom, bool* waiting) {
    Page& p = b.page;
    p.width = width;
    p.zoom = zoom;
    lookFresh(p);
    *waiting = false;
    b.sheets.n = 0;
    auto sheetsIn = [&](Elem* top) {
    for (Elem* n = top; n; n = nextNode(n, top)) {
        if (n->tag == T_STYLE && n->first && isOn(p, n)) {
            Buffer text;
            nodeText(n, text);
            const char *all = p.look.copy(text.text(), text.len), *at = all, *end = at + text.len;
            while (const char* i = all ? cssImport(at, end, p.look) : nullptr) addSheet(d, p, d->internal ? nullptr : resource(d, baseOf(d, p), i, true), 1, waiting);
            if (all) cssAdd(p, all, text.len);
            text.release();
        } else if (n->tag == T_LINK && !d->internal) {
            const char *rel = attrOf(n, "rel"), *href = attrOf(n, "href");
            if (rel && href && findText(rel, "stylesheet") && !findText(rel, "alternate") && !attrOf(n, "disabled")) { // one for another medium comes as well: scripts wait for it and then turn it on
                Res* r = resource(d, baseOf(d, p), href, true);
                if (isOn(p, n)) addSheet(d, p, r, 0, waiting);
                if (!p.scripts || n->loads > 1) continue;
                n->loads = 1;
                if (!r || r->state >= R_DONE) if (Shown* s = b.sheets.add()) *s = {n, r, false}; // scripts hear of it once it counts
            }
        }
    }
    };
    sheetsIn(p.html);
    for (int i = 0; i < p.shadows.n; i++) { // each with styles of its own
        const Elem* top = p.shadows.at[i];
        while (const Elem* k = outer(top)) top = k;
        if (top != p.html) continue;
        p.scope = p.shadows.at[i]->shadow;
        sheetsIn(p.shadows.at[i]->shadow);
        p.scope = nullptr;
    }
    if (!d->internal && d->owner && !blockerOff(*d->owner, d)) cssAdd(p, ADVERT_SHEET, strlen(ADVERT_SHEET));
    clearInterruptRequest();
    cssApply(p);
    b.styled = true;
}
// The best of "a.jpg 400w, b.jpg 800w" or "a.jpg, b.jpg 2x" for a width in pixels.
static bool fromSet(const char* set, int wanted, char* out, uint32_t cap) {
    int best = -1;
    for (const char* p = set; *p;) {
        while (isBlank(*p) || *p == ',') p++;
        size_t n = 0;
        while (p[n] && !isBlank(p[n])) n++;
        size_t url = n;
        while (url && p[url - 1] == ',') url--;
        const char *q = p + n, *name = p;
        bool ended = url != n;
        while (!ended && isBlank(*q)) q++;
        int size = 0;
        while (!ended && *q >= '0' && *q <= '9' && size < 100000) size = size * 10 + *q++ - '0';
        if (!ended && *q == 'x') size *= wanted; else if (!ended && *q != 'w') size = wanted;
        if (ended) size = wanted;
        while (!ended && *q && *q != ',') q++;
        if (url && url < cap && (best < 0 || (best < wanted ? size > best : size >= wanted && size < best))) { memcpy(out, name, url); out[url] = '\0'; best = size; }
        p = q;
    }
    return best >= 0;
}
static const char* sourceOf(const Page& p, const Elem* n, char* room, uint32_t cap) { // room: for what comes from a set
    if (n->tag == T_VIDEO) return attrOf(n, "poster");
    const char *src = attrOf(n, "src"), *set = attrOf(n, "srcset"), *later = attrOf(n, "data-src"), *w = attrOf(n, "width");
    if (later && !p.scripts && (!src || startsWith(src, "data:"))) return later; // for pages that load pictures by script
    uint32_t wide = 0;
    if (set && *set && fromSet(set, w && parseNumber(w, &wide, 4000) ? static_cast<int>(wide) * p.zoom / 100 : p.width < 900 ? p.width : 900, room, cap)) return room;
    return src;
}
static void showPicture(Doc* d, Built& b, Elem* n) {
    char* room = static_cast<char*>(kmallocAny(URL_MAX_LEN));
    const char* src = room ? sourceOf(b.page, n, room, URL_MAX_LEN) : nullptr;
    Res* r = src && *src ? resource(d, baseOf(d, b.page), src, false) : nullptr;
    n->wanted = true;
    kfree(room);
    if (r || b.page.scripts) if (Shown* s = b.pictures.add()) *s = {n, r, false};
}
static void findPictures(Doc* d, Built& b, int upTo) { // upTo: pictures below that may wait
    Page& p = b.page;
    for (Elem* n = p.html; n; n = nextDeep(n, p.html)) {
        if ((n->tag != T_IMG && n->tag != T_VIDEO) || n->wanted || !n->style || n->style->display == D_NONE) continue;
        if (n->tag == T_VIDEO) { if (attrOf(n, "poster")) showPicture(d, b, n); continue; }
        if (!attrOf(n, "src") && !attrOf(n, "srcset") && !attrOf(n, "data-src")) continue;
        const char* when = attrOf(n, "loading");
        if (when && sameNoCase(when, "lazy") && (upTo < 0 || !boxOf(p, n) || n->top > upTo)) continue;
        const char *w = attrOf(n, "width"), *h = attrOf(n, "height");
        if (w && h && strcmp(w, "1") == 0 && strcmp(h, "1") == 0) { d->blocked++; n->style->display = D_NONE; n->wanted = true; continue; } // a counting pixel
        if (p.scripts && !n->loads) n->loads = 1;
        showPicture(d, b, n);
    }
}
static void findBacks(Doc* d, Built& b) { // pictures that the styles ask for; anew after every styling
    b.backs.n = 0;
    b.known.n = 0;
    const char* own = baseOf(d, b.page);
    for (Elem* n = b.page.html; n; n = nextDeep(n, b.page.html)) {
        if (!n->tag || !n->style || n->style->display == D_NONE) continue;
        Fit* const both[2] = {n->style->back, n->style->cut};
        for (Fit* f : both) {
            if (!f || !f->url || *f->url == '#') continue;
            const char* base = f->base ? f->base : own;
            Res* r = nullptr;
            bool seen = false;
            for (int i = 0; i < b.known.n && !seen; i++) if (b.known.at[i].base == base && strcmp(b.known.at[i].url, f->url) == 0) { r = b.known.at[i].r; seen = true; }
            if (!seen) { r = resource(d, base, f->url, false); if (Known* k = b.known.add()) *k = {f->url, base, r}; }
            if (r) if (Behind* k = b.backs.add()) *k = {f, r};
        }
    }
}
static void setPictures(Built& b) {
    for (int i = 0; i < b.pictures.n; i++) { const Shown& s = b.pictures.at[i]; if (s.r) { s.n->image = s.r->pic; if (s.r->blocked && s.n->tag == T_IMG && s.n->style) s.n->style->display = D_NONE; } } // no empty frame for what was not fetched
    for (int i = 0; i < b.backs.n; i++) b.backs.at[i].f->pic = b.backs.at[i].r->pic;
}
static Picture32* sized(Res* r, int w, int h) { // the picture in this size
    if (!r->pic || w <= 0 || h <= 0 || w > 4000 || h > 8000 || (r->pic->w == w && r->pic->h == h)) return r->pic;
    int free = -1;
    for (int i = 0; i < SIZES; i++) {
        Sized& s = r->sizes[i];
        if (s.pic && s.pic->w == w && s.pic->h == h) { s.used = true; return s.pic; }
        if (!s.used) free = i;
    }
    if (free < 0) return r->pic; // drawn from the original
    freeImage(r->sizes[free].pic);
    r->sizes[free] = {scaleImage(r->pic, w, h), true};
    return r->sizes[free].pic ? r->sizes[free].pic : r->pic;
}
static void scalePictures(Doc* d, Built& b) { // to the sizes they are shown in, once
    Page& p = b.page;
    for (Res* r = d->res; r; r = r->next) for (Sized& s : r->sizes) s.used = false;
    for (int i = 0; i < p.items.n; i++) {
        const Item& k = p.items.at[i];
        if (k.kind == I_IMAGE && k.node->tag == T_IMG && k.node->image) {
            for (int j = 0; j < b.pictures.n; j++) if (b.pictures.at[j].n == k.node && b.pictures.at[j].r) { k.node->image = sized(b.pictures.at[j].r, k.w, k.h); break; }
        } else if ((k.kind == I_BACK || k.kind == I_CUT) && k.node->style) {
            Fit* f = k.kind == I_CUT ? k.node->style->cut : k.node->style->back;
            if (!f || !f->pic) continue;
            int w, h;
            fitSize(*f, k.w, k.h, &w, &h);
            for (int j = 0; j < b.backs.n; j++) if (b.backs.at[j].f == f) { f->pic = sized(b.backs.at[j].r, w, h); break; }
        }
    }
    for (Res* r = d->res; r; r = r->next) for (Sized& s : r->sizes) if (!s.used) freeImage(s.pic);
}
static void drawSvgs(Built& b, int from, int to) { // the drawings of the page between these heights
    Page& p = b.page;
    for (int i = 0; i < p.items.n; i++) {
        const Item& k = p.items.at[i];
        if (k.kind != I_IMAGE || k.node->tag != T_SVG || k.w <= 0 || k.h <= 0 || k.y > to || k.y + k.h < from) continue;
        Drawn* at = nullptr;
        for (int j = 0; j < b.drawings.n && !at; j++) if (b.drawings.at[j].n == k.node) at = &b.drawings.at[j];
        uint32_t stamp = svgStamp(k.node) ^ static_cast<uint32_t>(k.w * 40503 + k.h);
        if (at && at->stamp == stamp) { k.node->image = at->pic; continue; }
        if (!at) { if (b.drawings.n > 4000) return; at = b.drawings.add(); if (!at) return; at->n = k.node; }
        freeImage(at->pic);
        at->stamp = stamp;
        k.node->image = at->pic = svgDraw(p, k.node, k.w < 4000 ? k.w : 4000, k.h < 4000 ? k.h : 4000);
    }
}
static void drop(Built*& b) {
    if (!b) return;
    for (int i = 0; i < b->drawings.n; i++) freeImage(b->drawings.at[i].pic);
    b->drawings.release();
    b->backs.release();
    b->known.release();
    b->pictures.release();
    b->sheets.release();
    b->page.release();
    memset(static_cast<void*>(b), 0, sizeof(*b));
    kfree(b);
    b = nullptr;
}
static Built* build(const char* html, size_t n, bool scripts = false) {
    Built* b = static_cast<Built*>(kmallocAny(sizeof(Built)));
    if (!b) return nullptr;
    Built fresh;
    memcpy(static_cast<void*>(b), static_cast<const void*>(&fresh), sizeof(Built));
    b->page.scripts = scripts;
    if (scripts) b->page.arena.limit = 192u << 20;
    htmlParse(b->page, html, n);
    return b;
}

// ---------------------------------------------------------------------------
// Pages the browser writes itself
// ---------------------------------------------------------------------------
static void addText(Buffer& b, const char* t) { // as text inside HTML
    for (; *t; t++) if (*t == '<') b.append("&lt;"); else if (*t == '&') b.append("&amp;"); else if (*t == '"') b.append("&quot;"); else b.append(t, 1);
}
static void look(Buffer& h) { // our own pages have the colours of the desktop
    appendFormat(h, "<!doctype html><html><head><style>:root{--b:#%06x;--f:#%06x;--l:#%06x;--h:#%06x;--t:#%06x;--s:#%06x;--a:#%06x;--p:#%06x}", ui::BODY, ui::FIELD, ui::LINE, ui::STRONG, ui::TEXT, ui::SOFT, ui::ACCENT, ui::PICK);
    h.append("body{margin:0;background:var(--b);color:var(--t);line-height:1.5}main{max-width:720px;margin:0 auto;padding:48px 28px}h1{font-size:28px;margin:0 0 6px;color:var(--h)}h2{font-size:16px;margin:32px 0 6px;color:var(--h)}"
        "a{color:var(--a);text-decoration:none}p{margin:8px 0}.s{color:var(--s)}.c{border-top:1px solid var(--l);padding:6px 0}.c p{padding:5px 0;margin:0}.b{display:inline-block;background:var(--p);color:#fff;border-radius:10px;padding:6px 16px;margin:4px 8px 4px 0}"
        ".g{background:var(--b);color:var(--t);border:1px solid var(--s);padding:5px 15px}table{width:100%;border-spacing:0}td{padding:7px 8px 7px 0;vertical-align:top;border-bottom:1px solid var(--l)}td:first-child{color:var(--s);width:190px}.f{display:flex;gap:8px;margin:18px 0 8px}"
        "input[type=text]{flex:1;font-size:17px;padding:10px 14px;border-radius:10px;background:var(--f);color:var(--h);border:1px solid var(--s)}input[type=submit]{font-size:16px;padding:10px 22px;border-radius:10px;background:var(--p);border:1px solid var(--p);color:#fff}</style></head><body><main>");
}

static void downloads(char (&dir)[280]) { formatText(dir, sizeof(dir), "%s/Downloads", shellGet("HOME")); }
static void downloadsPage(Buffer& h) {
    look(h);
    h.append("<title>Downloads</title><h1>Downloads</h1>");
    char dir[280];
    downloads(dir);
    const int most = 60;
    PageFile* f = static_cast<PageFile*>(kmallocAny(sizeof(PageFile) * most));
    const int n = f ? pageFolder(dir, f, most) : 0;
    h.append(n ? "<p class=s>What is in your Downloads folder, the newest first. Where it came from is not written down.</p><div class=c>" : "<p class=s>Nothing yet. What you save goes to your Downloads folder.</p>");
    for (int i = 0; i < n; i++) {
        char size[16];
        humanSize(size, sizeof(size), f[i].size);
        const DateTime t = splitTime(clockLocal(f[i].time));
        h.append("<p><a href=\"browser:open/"); addText(h, f[i].name); h.append("\">"); addText(h, f[i].name);
        appendFormat(h, "</a> <span class=s>%s%s, %04d-%02d-%02d %02d:%02d</span></p>", size, f[i].size < 1024 ? " bytes" : "", t.year, t.month, t.day, t.hour, t.minute);
    }
    if (n) h.append("</div>");
    h.append("<p><a class='b g' href='browser:folder'>Show in Files</a></p></main>");
    kfree(f);
}
static bool bookmarks(Buffer& b) {
    char path[300];
    formatText(path, sizeof(path), "%s/.bookmarks", shellGet("HOME"));
    return pageRead(path, b);
}
static void homePage(Buffer& h) {
    look(h);
    appendFormat(h, "<title>New page</title><svg width=44 height=44 viewBox='0 0 256 256' style='margin-top:40px'><path d='M22 204L86 66L128 142L170 66L234 204' fill=none stroke='#%06x' stroke-width=34 stroke-linecap=round stroke-linejoin=round /></svg>", ui::ACCENT);
    if (!g_browserWay) h.append("<h2>How do you want to browse?</h2><div class=c><p><a class=b href='browser:way-normal'>Normal</a> <span class=s>Fast, and nearly every site works. Sites see your address, like in other browsers.</span></p>"
        "<p><a class=b href='browser:way-tor'>Private, through Tor</a> <span class=s>No site sees who you are. Slower, and many sites turn Tor visitors away or ask again and again whether they are robots.</span></p>"
        "<p class=s>You can change this in Settings, Privacy, and switch for a while with the button beside the address.</p></div>");
    h.append("<form class=f action='browser:search' method=get><input type=text name=q autofocus placeholder='Search with DuckDuckGo, or type an address'><input type=submit value=Search></form><p class=s>");
    h.append(torModeActive() ? "Through Tor: every site gets its own way, and none sees your address. <a href='browser:direct'>Switch to a direct connection</a>" : "Direct: fast, but sites and your network provider can see your address. <a href='browser:tor'>Switch to Tor</a>");
    h.append("</p>");
    Buffer m;
    if (bookmarks(m) && m.len) {
        h.append("<h2>Bookmarks</h2><div class=c>");
        for (const char* p = m.text(); *p;) {
            char line[URL_MAX_LEN + 200];
            uint32_t n = 0;
            for (; *p && *p != '\n'; p++) if (n + 1 < sizeof(line)) line[n++] = *p;
            line[n] = '\0';
            if (*p) p++;
            char* title = const_cast<char*>(findText(line, " "));
            if (title) *title++ = '\0';
            if (!startsWith(line, "http")) continue;
            h.append("<p><a href=\""); addText(h, line); h.append("\">"); addText(h, title && *title ? title : line); h.append("</a> <a class=s style='float:right' href=\"browser:unmark/"); addText(h, line); h.append("\">Remove</a></p>");
        }
        h.append("</div>");
    }
    m.release();
    h.append("<h2>Good starting points</h2><div class=c><p><a href='https://check.torproject.org/'>Am I using Tor?</a> <span class=s>check.torproject.org</span></p><p><a href='https://en.wikipedia.org/'>Wikipedia</a></p><p><a href='https://lite.cnn.com/'>CNN Lite</a>, <a href='https://text.npr.org/'>NPR Text</a> <span class=s>news without scripts</span></p></div>");
    h.append("<p class=s><a href='browser:downloads'>Downloads</a> &#183; <a href='browser:privacy'>What this browser does for your privacy</a></p></main>");
}
static void privacyPage(Browser& b, const Doc* about, Buffer& h) {
    look(h);
    bool on = torModeActive();
    h.append("<title>Privacy</title><h1>Privacy</h1><p class=s>History, cookies and passwords are overwritten when you close the browser.</p>");
    if (about && about->site[0]) {
        h.append("<h2>This page</h2><div class=c><table><tr><td>Site<td><b>"); addText(h, about->site);
        h.append("</b><tr><td>Connection<td>"); addText(h, about->security);
        uint32_t was = g_torSite;
        g_torSite = siteKey(b, about->site);
        TorRelay path[3];
        if (on) {
            h.append("<tr><td>Way through Tor<td>You");
            if (torModePath(path)) for (int i = 0; i < 3; i++) { appendFormat(h, " &#8594; "); addText(h, path[i].nickname); appendFormat(h, " <span class=s>%s</span>", ipText(path[i].ip)); }
            h.append(isOnion(about->site) ? " &#8594; its own three relays &#8594; the site" : " &#8594; the site");
        }
        g_torSite = was;
        appendFormat(h, "<tr><td>Trackers blocked<td>%d<tr><td>Tracking marks removed<td>%d from addresses<tr><td>Cookies<td>%d, only for this site</table>", about->blocked, about->cleaned, b.jar.forSite(about->site));
        if (about->stopped[0]) { h.append("<p class=s>Not contacted: "); for (const char* q = about->stopped; *q; q++) { if (*q == ' ') { if (q[1]) h.append(", "); } else h.append(q, 1); } h.append("</p>"); }
        h.append(blockerOff(b, about) ? "<p>The blocker is <b>off</b> for this site until you close the browser. <a class=b href='browser:block'>Turn it on again</a></p>" : "<p><a class='b g' href='browser:block'>Turn the blocker off for this site</a> <span class=s>if something on it does not work</span></p>");
        if (on) h.append("<p><a class='b g' href='browser:circuit'>New circuit for this site</a></p>");
        h.append("</div>");
    }
    h.append("<h2>Settings</h2><div class=c><p>");
    h.append(on ? "<b>Tor is on.</b> If it cannot connect, nothing is loaded; there is no way around it by accident." : "<b>Tor is off.</b> Sites see your real address, and your provider sees which sites you open.");
    h.append("</p><p>");
    if (b.tor) h.append("<a class='b g' href='browser:direct'>Turn Tor off</a>"); else if (!on) h.append("<a class=b href='browser:tor'>Turn Tor on</a>");
    h.append(b.pictures ? "<a class='b g' href='browser:nopictures'>Do not load pictures</a>" : "<a class='b g' href='browser:pictures'>Load pictures</a>");
    h.append(b.scripts ? "<a class='b g' href='browser:noscripts'>Turn scripts off</a>" : "<a class='b g' href='browser:scripts'>Turn scripts on</a>");
    h.append("<a class=b href='browser:identity'>New identity</a></p><p class=s>A new identity closes all pages, deletes all cookies and uses new circuits. Without scripts there is less to attack and less to measure; pages have to be loaded again to change it.</p></div>");
    appendFormat(h, "<h2>Always on</h2><div class=c><table>"
        "<tr><td>Scripts<td>%s"
        "<tr><td>Trackers<td>%d known services for advertising and tracking are never contacted, nor others that are plainly made for it, and the gaps they leave are closed. %d requests stopped in this window."
        "<tr><td>Addresses<td>Marks like utm_source and fbclid are removed, and links lead straight to their target. %d so far."
        "<tr><td>Cookies<td>A site can only read its own, and one that is shown inside another gets separate ones there. %d held now, none saved."
        "<tr><td>Sites kept apart<td>Each site has its own Tor circuit, so two sites cannot see that the same person visits them."
        "<tr><td>Encryption<td>HTTPS is always tried first. Unencrypted pages open only if you say so."
        "<tr><td>What sites learn<td>No page tells the next one where you came from. Through Tor every user sends the same description, that of Tor Browser. Without Tor the browser says that it is MrHakOS."
        "<tr><td>Traces<td>No history, cache or cookies on any disk.</table></div>", b.scripts ? "They run in an interpreter of our own that makes no machine code. They all see the same computer: English, UTC, two processors, no graphics card, a clock that counts in steps, and drawings that come back empty. They cannot reach your own network." : "Switched off. Sites cannot measure anything, but many show little without them.", trackerCount(), b.blocked, b.cleaned, b.jar.count);
    h.append("<h2>What it cannot hide</h2><div class=c><p>The way it speaks TLS differs from Tor Browser, so an attentive site can tell that you use MrHakOS. For that crowd to hide in, use Tor Browser. What you type into a site, the site knows.</p></div></main>");
}
static void problemPage(const Doc* d, Buffer& h) {
    look(h);
    char host[256];
    urlHost(d->url, host, sizeof(host));
    if (d->state == DOC_PLAIN) {
        h.append("<title>Not encrypted</title><h1>No encrypted connection</h1><p>"); addText(h, host);
        h.append(" did not answer over HTTPS. Without encryption anybody on the way can read and change what you see and send");
        h.append(torModeActive() ? ", including the last Tor relay" : "");
        h.append(".</p><p><a class='b g' href='browser:plain'>Open it unencrypted</a> <a class=b href='browser:back'>Go back</a></p><p class=s>"); addText(h, d->problem); h.append("</p></main>");
        return;
    }
    h.append("<title>Problem</title><h1>This page did not load</h1><p>"); addText(h, d->problem);
    h.append("</p><p><a class=b href='browser:reload'>Try again</a>");
    if (torModeActive() && !isOnion(host)) h.append("<a class='b g' href='browser:circuit'>Try another Tor circuit</a>");
    h.append("</p><p class=s>"); addText(h, d->url);
    h.append("</p>");
    if (torModeActive()) h.append("<p class=s>Some sites refuse visitors from Tor. Nothing was loaded around Tor.</p>");
    h.append("</main>");
}
static void filePage(const Doc* d, Buffer& h) { // something that is not a page
    if (startsWith(d->type, "image/")) { h.append("<title>Picture</title><body style='margin:0;background:#22262e;text-align:center'><img style='max-width:100%' src=\""); addText(h, d->url); h.append("\">"); return; }
    if (startsWith(d->type, "text/") || startsWith(d->type, "application/json") || startsWith(d->type, "application/xml")) { h.append("<title>Text</title><pre style='margin:14px;white-space:pre-wrap'>"); size_t n = d->body.len < 4000000 ? d->body.len : 4000000; for (size_t i = 0; i < n;) { size_t e = i; while (e < n && d->body.data[e] != '<' && d->body.data[e] != '&') e++; h.append(d->body.data + i, e - i); if (e < n) h.append(d->body.data[e] == '<' ? "&lt;" : "&amp;"); i = e + 1; } return; }
    char size[16];
    humanSize(size, sizeof(size), d->body.len);
    look(h);
    char kind[70];
    if (strcmp(d->type, "file")) formatText(kind, sizeof(kind), ", %s", d->type); else kind[0] = '\0';
    const bool opens = startsWith(d->type, "application/pdf") || startsWith(d->type, "audio/") || startsWith(d->type, "video/");
    h.append("<title>File</title><h1>This is a file</h1><p>"); if (d->name[0]) { h.append("<b>"); addText(h, d->name); h.append("</b><br>"); } addText(h, d->url);
    appendFormat(h, "</p><p>%s%s%s</p><p>%s<a class='b%s' href='browser:save'>Save it</a> <a class='b g' href='browser:back'>Go back</a></p><p class=s>It goes to your Downloads folder. Opening files from strangers can give you away even with Tor.</p></main>", size, d->body.len < 1024 ? " bytes" : "", kind, opens ? "<a class=b href='browser:saveopen'>Save and open</a>" : "", opens ? " g" : "");
}

// ---------------------------------------------------------------------------
// The window
// ---------------------------------------------------------------------------
// The colours of the desktop, solid. INK and SOFT are for letters.
#define BAR (0xFF000000 | ui::TITLE)
#define LIT (0xFF000000 | ui::HOT)
#define FIELD_ (0xFF000000 | ui::FIELD)
#define INK ui::TEXT
#define SOFT ui::SOFT
#define PICKED (0xFF000000 | ui::PICK)
#define MARK (0xFF000000 | ui::ACCENT)
enum Button { B_BACK, B_FORWARD, B_RELOAD, B_HOME, B_FIELD, B_SHIELD, B_IDENTITY, B_MARK, B_TOOLS, BUTTONS };
struct Ui;
struct Mail { int from, to; char *origin, *want, *port; Buffer text; uint32_t ms; Mail* next; };
struct Frame { Elem* n; Ui* ui; const char* from; Frame* next; bool worker; }; // from: what it was loaded for; worker: scripts without a page (4_window.js)
struct Ui {
    Browser b;
    TabView* v;
    Built* built;               // of the page shown
    Dom* dom;                   // its scripts; null: none
    bool marked;                // the page shown is a bookmark
    bool told3, allIn, placed, typed, started; // allIn: pictures and styles are there; placed: laid out, which scripts do not know yet; typed: the field with the focus has changed
    bool moreTo, asked;         // a script wants to leave this page; the user did something here
    uint32_t passMs, askedMs, layMs, hotMs; // layMs: what the last layout took; hotMs: the mouse came to something else
    DomGo how; int by; char to[URL_MAX_LEN];
    int fullBack; bool fullDesk; // where the page was before something filled the window; the desktop did so for it
    Player* sliding; int slide; // the user moves its place or its loudness
    uint32_t filmMs, filmsAt, calmMs;    // calmMs: when the mouse last moved
    bool filmDue;
    int lazyAt;                 // looked for pictures there
    int place, last, jumps, toldScroll, toldW, toldH; // place: in the page's own history
    Elem *over, *pressed;
    Doc* shown;                 // whose it is
    uint32_t letters;           // the version of the fonts in use
    bool dirty, again, relayout, restyle, quit; // again: the document changed
    uint32_t loadedMs, laidMs;
    int zoom, U, barH, w, h;
    Rect at[BUTTONS];
    Field address, find;
    Elem* focus;
    bool inAddress, inFind, all;  // all: typing replaces the address
    Elem* list;                 // an open <select>
    int listPick, listTop;
    Rect listBox;
    char hint[URL_MAX_LEN];     // the target under the pointer
    char note[160];
    uint32_t noteMs;
    int dragging;               // of the scroll bar: where it was taken, or -1
    int seen, cssSeen;          // finished resources that are already on the page
    bool visible;               // the page may be shown: its styles are there
    // Pages in pages: each has all of this for itself, but the window, cookies and address line are those of the outermost.
    Ui* parent;                 // null: that one
    Elem* frameElem;            // its <iframe> there
    struct Frame* frames;       // those inside
    int id, lastId, depth;      // lastId: only in the outermost
    Rect spot;                  // in the page around it, from the corner of that
    Ui *inner, *pressedIn, *hovering; // the one inside that has the keys; that was pressed; that the mouse is in
    Doc* loadTold;              // the page around it knows that this one is there
    struct Mail* mail;          // messages between pages, in the outermost
    TabView own;                // where the mouse is, for one that is inside
    uint32_t parsedMs;
    int lastX, lastY;           // of the mouse
    int refreshes;
    struct Tools* tools;        // of the developer, in the outermost; see devtools.inc
    bool toolHeld;              // the button of the mouse went down for them
};

static Ui& rootOf(Ui& u) { Ui* r = &u; while (r->parent) r = r->parent; return *r; }
static Rect placeOf(const Ui& u) { Rect r = {0, 0, u.w, u.h}; for (const Ui* k = &u; k->parent; k = k->parent) { r.x += k->spot.x; r.y += k->spot.y; } return r; } // on the window
static void dropFrame(Ui& u, Frame* f);
static void dropPage(Ui& u) {
    while (u.frames) dropFrame(u, u.frames);
    u.inner = u.pressedIn = u.hovering = nullptr;
    domDestroy(u.dom);
    if (u.shown) { u.shown->live = false; for (Ask* a = u.shown->asks; a; a = a->next) a->gone = true; for (Sock* s = u.shown->socks; s; s = s->next) s->gone = true; }
    drop(u.built);
    u.focus = u.list = u.over = u.pressed = nullptr;
    if (u.fullDesk) { deskKey(DESK_FULL); u.fullDesk = false; }
    u.sliding = nullptr;
    u.told3 = u.allIn = u.placed = u.typed = u.started = u.moreTo = u.asked = false;
    u.lazyAt = u.place = u.last = u.toldScroll = u.hotMs = 0;
}
static void setShown(Ui& u, Doc* d) { if (d) d->refs++; if (u.shown) release(u.shown); u.shown = d; }
static void forget(Doc*& d);
static void dropFrame(Ui& u, Frame* f) {
    for (Frame** p = &u.frames; *p; p = &(*p)->next) if (*p == f) { *p = f->next; break; }
    Ui* c = f->ui;
    if (u.inner == c) u.inner = nullptr;
    if (u.pressedIn == c) u.pressedIn = nullptr;
    if (u.hovering == c) u.hovering = nullptr;
    dropPage(*c);
    setShown(*c, nullptr);
    for (int i = 0; i < c->b.count; i++) forget(c->b.history[i]);
    memset(static_cast<void*>(c), 0, sizeof(*c));
    kfree(c);
    kfree(f);
    u.dirty = true;
}
static Doc* now(Ui& u) { return u.b.count ? u.b.history[u.b.at] : nullptr; }
static void tell(Ui& u, const char* t) {
    if (u.parent) return;           // the notes are about the page as a whole
    copyText(u.note, sizeof(u.note), t); u.noteMs = timerMillis() | 1; u.dirty = true; }
// Sites that turn away many Tor addresses say so in ways that look like a fault of the page.
static void turnedAway(Ui& u, const char* url, const char* body) {
    if (!(u.b.tor || torModeActive()) || !findText(url, "youtube.com/") || !(findText(url, "/watch") || findText(url, "/v1/player")) || !findText(body, "\"LOGIN_REQUIRED\"")) return;
    tell(u, "YouTube turned this Tor address away. Try New identity, or watch without Tor: Direct");
}
static void stopDoc(Doc* d) { d->stop = true; }
static void setField(Field& f, const char* t) { copyText(f.text, sizeof(f.text), t); f.len = f.cursor = static_cast<uint16_t>(strlen(f.text)); }
static bool isMarked(const char* url) {
    Buffer m;
    bool found = false;
    const size_t n = strlen(url);
    if (bookmarks(m)) for (const char* p = m.text(); *p && !found;) { found = startsWith(p, url) && (p[n] == ' ' || p[n] == '\n' || !p[n]); while (*p && *p != '\n') p++; if (*p) p++; }
    m.release();
    return found;
}
static void showAddress(Ui& u) { if (u.parent) return; Doc* d = now(u); u.marked = d && !d->internal && isMarked(d->url); if (!u.inAddress) setField(u.address, !d || d->internal ? "" : d->url); }

static Doc* newDoc(Ui& u, const char* url) {
    Doc* d = static_cast<Doc*>(kmallocAny(sizeof(Doc)));
    if (!d) return nullptr;
    memset(static_cast<void*>(d), 0, sizeof(*d));
    d->body = Buffer(); d->post = Buffer();
    d->body.limit = 96u << 20;
    d->refs = 1;
    d->owner = &rootOf(u).b;
    if (u.parent && u.parent->shown) {
        const Doc* out = u.parent->shown;
        d->frame = true;
        d->inside = out->inside;
        copyText(d->top, sizeof(d->top), circuitOf(out));
        originOf(out->url, d->around, sizeof(d->around));
    }
    copyText(d->url, sizeof(d->url), url);
    return d;
}
static void forget(Doc*& d) { if (d) { d->stop = true; d->owner = nullptr; release(d); } d = nullptr; }
static void addHistory(Ui& u, Doc* d) {
    Browser& b = u.b;
    if (Doc* old = now(u)) stopDoc(old);
    while (b.count > b.at + 1) forget(b.history[--b.count]);
    if (b.count == 64) { forget(b.history[0]); for (int i = 1; i < 64; i++) b.history[i - 1] = b.history[i]; b.count--; }
    b.history[b.count++] = d;
    b.at = b.count - 1;
    for (int i = 0; i < b.at - 6; i++) if (b.history[i]->kept && !b.history[i]->tasks && !b.history[i]->internal && b.history[i] != u.shown) dropData(b.history[i]); // loaded again when needed
    u.again = u.dirty = true;
}
static const char* pageName(const char* t) { return findText(t, "privacy") ? "privacy" : findText(t, "downloads") ? "downloads" : "home"; }
static void internalPage(Ui& u, const char* name, bool replace = false) {
    if (u.parent) return;
    Doc* about = now(u);
    while (about && about->internal) about = u.b.at > 0 && u.b.history[u.b.at - 1] != about && !u.b.history[u.b.at - 1]->internal ? u.b.history[u.b.at - 1] : nullptr;
    char url[40];
    formatText(url, sizeof(url), "browser:%s", name);
    Doc* d = replace && now(u) ? now(u) : newDoc(u, url);
    if (!d) return;
    d->body.clear();
    d->internal = d->html = d->kept = true;
    d->state = DOC_READY;
    if (strcmp(name, "privacy") == 0) privacyPage(u.b, about, d->body); else if (strcmp(name, "downloads") == 0) downloadsPage(d->body); else homePage(d->body);
    if (d != now(u)) addHistory(u, d); else u.again = u.dirty = true;
    showAddress(u);
}
static void start(Ui& u, Doc* d) {
    d->state = DOC_LOADING;
    d->stop = false;
    d->problem[0] = '\0';
    d->blocked = d->cleaned = 0;
    d->stopped[0] = '\0';
    d->bytes = 0;
    if (strcmp(d->site, u.b.plainSite) == 0 && d->site[0]) d->allowPlain = true;
    if (u.parent && u.parent->shown && startsWith(u.parent->shown->url, "http:") && startsWith(d->url, "http:")) d->allowPlain = true; // the page around it is no safer
    u.loadedMs = timerMillis();
    u.b.pages++;
    if (!startTask(d, docTask, "browser-page")) { d->state = DOC_FAILED; copyText(d->problem, sizeof(d->problem), "Not enough memory"); }
    u.dirty = true;
}
static void go(Ui& u, const char* url, Buffer* post = nullptr, const char* postType = nullptr, bool keep = false) {
    Doc* d = newDoc(u, url);
    if (!d) return;
    d->asFile = keep;
    if (post) { d->post = *post; *post = Buffer(); d->postType = postType; }
    char host[256];
    urlHost(url, host, sizeof(host));
    siteOf(host, d->site, sizeof(d->site));
    addHistory(u, d);
    u.inAddress = u.inFind = false;
    showAddress(u);
    start(u, d);
}
static void goTyped(Ui& u, const char* t) {
    while (*t == ' ') t++;
    char url[URL_MAX_LEN];
    if (!*t) return;
    if (startsWith(t, "browser:") || startsWith(t, "about:")) { internalPage(u, pageName(t)); return; }
    bool scheme = findText(t, "://") != nullptr, blank = findText(t, " ") != nullptr, dot = findText(t, ".") || startsWith(t, "localhost") || t[0] == '[';
    if (scheme || (!blank && dot)) {
        char with[URL_MAX_LEN];
        formatText(with, sizeof(with), "%s%s", scheme ? "" : "http://", t); // tried with https first all the same
        if (urlJoin(nullptr, with, url, sizeof(url)) && startsWith(url, "http")) { go(u, url); return; }
        tell(u, "This address cannot be opened");
        return;
    }
    Buffer q;
    q.append(torModeActive() ? "https://duckduckgogg42xjoc72x3sjasowoarfbgcmvfimaftt6twagswzczad.onion/html/?q=" : "https://html.duckduckgo.com/html/?q=");
    urlEncode(q, t, strlen(t), true);
    if (q.len < URL_MAX_LEN) go(u, q.text()); else tell(u, "Too much text for a search");
    q.release();
}
static void reload(Ui& u, const char* other = nullptr);
static void leave(Ui& u, int by) {
    int to = u.b.at + by;
    if (to < 0 || to >= u.b.count) return;
    stopDoc(now(u));
    u.b.at = to;
    Doc* d = now(u);
    u.inAddress = false;
    showAddress(u);
    if (d->moved) reload(u);
    else if (!d->kept && d->state == DOC_READY) { d->postType = nullptr; start(u, d); }
    else { d->stop = false; for (Res* r = d->res; r; r = r->next) if (r->state == R_FAILED && r->problem && strcmp(r->problem, "did not load") == 0) r->state = R_WAIT; }
    u.again = u.dirty = true;
}
static void reload(Ui& u, const char* other) { // other: in its place
    Doc* d = now(u);
    if (!d) return;
    if (d->internal && !other) { internalPage(u, pageName(d->url), true); return; }
    stopDoc(d);
    Doc* f = newDoc(u, other ? other : d->url); // the old one may still be in use by its tasks
    if (!f) return;
    if (other) { char host[256]; urlHost(other, host, sizeof(host)); siteOf(host, f->site, sizeof(f->site)); }
    else { copyText(f->site, sizeof(f->site), d->site); f->allowPlain = d->allowPlain; f->scroll = d->scroll; }
    f->asFile = d->asFile && !other;
    if (d->postType && !other) { f->postType = d->postType; f->post.append(d->post.text(), d->post.len); }
    if (u.shown == d) { dropPage(u); setShown(u, nullptr); }
    forget(u.b.history[u.b.at]);
    u.b.history[u.b.at] = f;
    showAddress(u);
    start(u, f);
}
static void clearKept(Browser& b, const char* origin = nullptr, bool tab = false) { for (Kept** p = &b.kept; *p;) { Kept* k = *p; if (origin && (k->tab != tab || strcmp(k->origin, origin))) { p = &k->next; continue; } *p = k->next; forgetText(k->origin); forgetText(k->key); forgetText(k->value); kfree(k); } }
static void identity(Ui& u) {
    for (int i = 0; i < u.b.count; i++) forget(u.b.history[i]);
    u.b.count = u.b.at = 0;
    dropPage(u);
    setShown(u, nullptr);
    clearCookies(u.b);
    if (shares(u.b)) { static const uint8_t ALL = 0; cookiesPut(0, &ALL, 1); takeCookies(u.b); } // of all tabs without Tor
    clearKept(u.b);
    torModeForget(u.b.id);
    rng_bytes(reinterpret_cast<uint8_t*>(&u.b.identity), 4);
    u.b.blocked = u.b.cleaned = u.b.pages = 0;
    u.b.plainSite[0] = u.b.open[0] = '\0';
    memset(&u.address, 0, sizeof(u.address));
    memset(&u.find, 0, sizeof(u.find));
    internalPage(u, "home");
}
static void useTor(Ui& u, bool on) {
#if defined(CAGE)
    if (u.b.tor != on) { if (cageSwitch()) u.quit = true; return; } // this one can never leave Tor: a new browser starts beside it
#endif
    if (u.b.tor != on) torModeBrowser(on);
    if (on) onionPrepare();
    u.b.tor = g_torOnce = on;
    identity(u); // pages and cookies of one must not meet the other
    tell(u, on ? "Tor is on. This is a new identity." : torModeActive() ? "The whole system uses Tor (command: tor off)" : "Tor is OFF: sites see your real address");
}
static void chooseWay(Ui& u, bool tor) { // the first time; later in Settings
#if defined(CAGE)
    if (!cageSwitch(tor ? 1 : 2)) return;
    g_browserWay = tor ? 1 : 2;
    if (u.b.tor != tor) { u.quit = true; return; }
#else
    g_browserWay = tor ? 1 : 2;
    if (u.b.tor != tor) { useTor(u, tor); return; }
#endif
    internalPage(u, "home", true);
}
// A site that does not let Tor visitors in: it says "forbidden" or "too many requests", or shows Google's page about unusual traffic.
static bool refusesTor(const Doc* d) {
    return d && torModeActive() && !d->internal && !d->inside && !isOnion(d->site) && d->state == DOC_READY && (d->status == 403 || d->status == 429 || d->status == 503 || findText(d->url, "/sorry/index"));
}
static const char LEAVE[] = "This site turns Tor visitors away.  Open it without Tor?";
static Rect leaveRect(const Ui& u) { const int w = textWidth(LEAVE, strlen(LEAVE), 14 * u.U, 0) + 28 * u.U; return {(u.w - w) / 2, u.h - 46 * u.U, w, 32 * u.U}; }
static void leaveTor(Ui& u) {
    const Doc* d = now(u);
#if defined(CAGE)
    cageSwitch(3, d->url);
#else
    deskLeaveTor(d->url);
#endif
}
static void step(Ui& u, int by) { if (!u.dom || u.shown != now(u) || !domBack(*u.dom, by)) leave(u, by); }
static void addBookmark(Ui& u, const char* url = nullptr) { // or takes it away; url: only that
    Doc* d = now(u);
    if (!d || (d->internal && !url)) { tell(u, "There is nothing to bookmark here"); return; }
    const bool only = url != nullptr;
    if (!url) url = d->url;
    char path[300];
    formatText(path, sizeof(path), "%s/.bookmarks", shellGet("HOME"));
    Buffer old, fresh;
    pageRead(path, old);
    bool had = false;
    size_t n = strlen(url);
    for (const char* p = old.text(); *p;) {
        size_t k = 0;
        while (p[k] && p[k] != '\n') k++;
        if (k >= n && memcmp(p, url, n) == 0 && (p[n] == ' ' || k == n)) had = true; else { fresh.append(p, k); fresh.append("\n"); }
        p += k + (p[k] ? 1 : 0);
    }
    if (!had && !only) appendFormat(fresh, "%s %s\n", d->url, d->title);
    tell(u, pageWrite(path, fresh) ? had ? "Bookmark removed" : "Bookmark added" : "The bookmark could not be saved");
    if (!d->internal) u.marked = isMarked(d->url);
    u.dirty = true;
    old.release();
    fresh.release();
}
static void saveFile(Ui& u, bool open = false) {
    Doc* d = now(u);
    if (!d || !d->kept || d->internal || d->state != DOC_READY) { tell(u, "There is nothing to save here"); return; }
    char dir[280], path[440], name[100];
    downloads(dir);
    if (d->name[0]) copyText(name, sizeof(name), d->name);
    else {
        const char *p = findText(d->url, "://"), *last = p ? p + 3 : d->url;
        for (const char* q = last; *q && *q != '?' && *q != '#'; q++) if (*q == '/' && q[1] && q[1] != '?' && q[1] != '#') last = q + 1;
        size_t n = 0;
        while (last[n] && last[n] != '?' && last[n] != '#' && last[n] != '/') n++;
        safeName(last, n, name, sizeof(name) - 6);
        if (!name[0]) copyText(name, sizeof(name), "page");
        if (d->html && !findText(name, ".htm")) copyText(name + strlen(name), 6, ".html");
    }
    const char* dot = nullptr;
    for (const char* q = name + 1; *q; q++) if (*q == '.') dot = q;
    const int stem = static_cast<int>(dot ? dot - name : static_cast<long>(strlen(name)));
    formatText(path, sizeof(path), "%s/%s", dir, name);
    for (int i = 2; i < 1000 && pageThere(path); i++) formatText(path, sizeof(path), "%s/%.*s-%d%s", dir, stem, name, i, dot ? dot : ""); // never over another one
    char note[200];
    const bool ok = pageSave(dir, path, d->body);
    if (ok) formatText(note, sizeof(note), "Saved: Downloads/%s", path + strlen(dir) + 1); else copyText(note, sizeof(note), "The file could not be saved");
    tell(u, note);
    if (ok && open) deskOpen(path);
}

// ---- Layout of what is shown ----
static void syncFrames(Ui& u);
static void sizeFrames(Ui& u);
static int pageW(const Ui& u) { return u.parent ? u.w : u.built && u.built->page.filling ? u.w : u.w - 12 * u.U; }
static int pageH(const Ui& u) { return u.h - u.barH; }
static int most(const Ui& u) { int m = u.built && !u.built->page.filling ? u.built->page.height - pageH(u) : 0; return m > 0 ? m : 0; }
static void scrollTo(Ui& u, int y) {
    Doc* d = u.shown;
    if (!d) return;
    y = y < 0 ? 0 : y > most(u) ? most(u) : y;
    if (d->scroll != y) { d->scroll = y; u.dirty = true; }
    u.list = nullptr;
}
static void toFragment(Ui& u, const char* url) {
    const char* f = findText(url, "#");
    if (!f || !u.built || !u.built->styled) return;
    char name[200];
    uint32_t n = 0;
    for (f++; *f && n + 1 < sizeof(name); f++) { // percent signs back to letters
        auto hex = [](char c) { c = lowerChar(c); return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; };
        int a = *f == '%' ? hex(f[1]) : -1, b = a >= 0 ? hex(f[2]) : -1;
        name[n++] = b >= 0 ? static_cast<char>(a * 16 + b) : *f;
        if (b >= 0) f += 2;
    }
    name[n] = '\0';
    if (!n) { scrollTo(u, 0); return; }
    for (Elem* e = u.built->page.html; e; e = nextNode(e, u.built->page.html)) {
        const char* a = e->tag == T_A ? attrOf(e, "name") : nullptr;
        if ((e->id && strcmp(e->id, name) == 0) || (a && strcmp(a, name) == 0)) { scrollTo(u, e->top - 8 * u.U); return; }
    }
}
static void startScripts(Ui& u);
static int finished(const Doc* d) { int n = 0; for (Res* r = d->res; r; r = r->next) n += r->state >= R_DONE; return n; }
static bool busy(const Doc* d) {
    if (d->state == DOC_LOADING) return true;
    if (d->stop) return false;
    for (Res* r = d->res; r; r = r->next) if (r->state < R_DONE) return true;
    for (Ask* a = d->asks; a; a = a->next) if (a->script && !a->gone && a->state < R_DONE) return true;
    return false;
}

static void layoutNow(Ui& u) {
    uint32_t began = timerMillis();
    setPictures(*u.built);
    clearInterruptRequest();
    u.built->page.tall = pageH(u);
    layoutPage(u.built->page, pageW(u));
    for (int turn = 0; turn < 3 && roomsChanged(u.built->page) && cssUpdate(u.built->page); turn++) { setPictures(*u.built); layoutPage(u.built->page, pageW(u)); } // sizes that go by a container
    if (u.shown) scalePictures(u.shown, *u.built);
    if (u.shown) drawSvgs(*u.built, u.shown->scroll - 2 * pageH(u), u.shown->scroll + 3 * pageH(u));
    u.laidMs = timerMillis();
    u.layMs = u.laidMs - began;
    u.placed = true;
    if (u.frames) sizeFrames(u);
    u.lazyAt = 0;
    u.relayout = false;
    u.dirty = true;
    if (u.shown) { int y = u.shown->scroll; if (y > most(u) && !busy(u.shown)) u.shown->scroll = most(u); }
}
static Elem* elementOf(Elem* n) { while (n && !isElement(n->tag)) n = n->parent; return n; }
static bool styleNow(Ui& u) { // styles and places of the page as it is now; false: some styles are on their way
    Doc* d = u.shown;
    uint32_t began = timerMillis();
    bool pictures = u.b.pictures || d->internal || !d->html;
    Built& b = *u.built;
    syncFrames(u);
    int css = 0;
    for (Res* r = d->res; r; r = r->next) css += r->css && r->state >= R_DONE;
    if (!b.styled || css != b.css || b.width != pageW(u) || b.zoom != u.zoom || !cssUpdate(b.page)) {
        style(d, b, pageW(u), u.zoom, &b.waiting);
        b.css = css; b.width = pageW(u); b.zoom = u.zoom;
    }
    if (pictures) { findPictures(d, *u.built, -1); findBacks(d, *u.built); }
    layoutNow(u);
    if (pictures) findPictures(d, *u.built, d->scroll + 3 * pageH(u));
    if (u.dom) domShown(*u.dom);
    u.restyle = false;
    u.hotMs = 0;
    u.layMs = timerMillis() - began;
    return !b.waiting;
}
static void paintFrame(void* o, const Item& k, Surface& s, const Clip& c, int x, int y);
static void refresh(Ui& u) { // bring what is shown in line with what has arrived
    Doc* d = now(u);
    if (!d || d->state == DOC_LOADING) return;
    if (u.again || u.shown != d) {
        u.again = false;
        dropPage(u);
        setShown(u, d);
        u.hint[0] = '\0';
        u.seen = u.cssSeen = -1;
        u.visible = false;
        u.parsedMs = timerMillis();
        Buffer page;
        page.limit = 96u << 20;
        if (d->state != DOC_READY && u.parent) { page.append("<!doctype html><body style='margin:12px;font-size:14px;color:#777'>"); addText(page, d->problem); } else if (d->state != DOC_READY) problemPage(d, page); else if (!d->html) filePage(d, page);
        bool made = d->state != DOC_READY || !d->html;
        u.built = made ? build(page.text(), page.len) : build(d->body.text(), d->body.len, u.b.scripts && !d->internal);
        page.release();
        if (!u.built) { tell(u, "Not enough memory for this page"); return; }
        copyText(d->title, sizeof(d->title), u.built->page.title);
        if (!made) turnedAway(u, d->url, d->body.text());
        for (char* t = d->title; *t; t++) if (static_cast<uint8_t>(*t) < ' ') *t = ' ';
        if (!u.parent) copyText(console()->title, sizeof(console()->title), d->title[0] ? d->title : d->site[0] ? d->site : "Browser");
        u.built->page.inFrame = u.parent != nullptr;
        u.built->page.paintFrame = d->internal ? nullptr : paintFrame;
        u.built->page.frameOwner = &u;
        u.restyle = true;
        if (!made && u.b.scripts && !d->internal) startScripts(u);
        showAddress(u);
        for (Elem* n = u.built->page.html; n && d->internal; n = nextNode(n, u.built->page.html)) if (n->tag == T_INPUT && attrOf(n, "autofocus")) { if (!u.inAddress) { u.focus = n; fieldOf(u.built->page, n); } break; }
        const char* to = u.built->page.refresh;
        if (d->state == DOC_READY && to && !d->internal && u.refreshes < 3) {
            char url[URL_MAX_LEN], host[256], site[256];
            if (urlJoin(d->url, to, url, sizeof(url)) && startsWith(url, "http")) {
                urlHost(url, host, sizeof(host));
                siteOf(host, site, sizeof(site));
                if (strcmp(site, d->site) == 0 && strcmp(url, d->url)) { u.refreshes++; go(u, url); return; }
            }
        } else if (!to) u.refreshes = 0;
    }
    if (!u.built) return;
    int done = finished(d), css = 0, pending = 0;
    for (Res* r = d->res; r; r = r->next) if (r->css) { if (r->state >= R_DONE) css++; else pending++; }
    if (u.restyle || done != u.seen) {
        if (u.restyle || css != u.cssSeen) {
            if (!styleNow(u)) pending++;
        }
        wantHelpers(d);
        u.restyle = false;
        u.seen = done;
        u.cssSeen = css;
        u.relayout = true;
    }
    // Pages without their styles look broken: wait a moment for those.
    if (!u.visible && (!pending || d->stop || timerMillis() - u.parsedMs > 4000)) {
        u.visible = u.dirty = true;
        layoutNow(u);
        if (!d->scroll) toFragment(u, d->url);
    }
    u.allIn = u.visible && !pending && done == finished(d) && !busy(d);
    if (u.relayout && timerMillis() - u.laidMs > (busy(d) ? 700u : 0u)) layoutNow(u);
}

// ---- Scripts: what they ask of us ----
static void submit(Ui& u, Elem* form, Elem* by);
static void activate(Ui& u, Elem* n, bool aside);
static void setFocus(Ui& u, Elem* n);
static int toPage(const Ui& u, int v) { return static_cast<int>(static_cast<int64_t>(v) * 100 / u.zoom); }
static int toView(const Ui& u, int v) { return static_cast<int>(static_cast<int64_t>(v) * u.zoom / 100); }
static bool onSend(void* o, const DomAsk& q) {
    Ui& u = *static_cast<Ui*>(o);
    Doc* d = u.shown;
    if (d->stop || !d->owner || !startsWith(q.url, "http") || strlen(q.url) >= URL_MAX_LEN) return false;
    int count = 0;
    Ask** end = &d->asks;
    for (; *end; end = &(*end)->next) count++;
    Ask* a = count < 2000 ? static_cast<Ask*>(kmallocAny(sizeof(Ask))) : nullptr;
    if (!a) return false;
    memset(static_cast<void*>(a), 0, sizeof(*a));
    a->body = Buffer(); a->outHead = Buffer(); a->outBody = Buffer();
    a->id = q.id;
    a->script = q.kind == 's';
    a->cookies = q.cookies;
    a->url = copyOf(q.url); a->method = copyOf(q.method); a->head = copyOf(q.headers);
    if (!a->url || !a->method || !a->head || (q.bodyLen && !a->body.append(q.body, q.bodyLen))) { drop(a); return false; }
    *end = a;
    wantHelpers(d);
    return true;
}
static void onCancel(void* o, uint32_t id) { for (Ask* a = static_cast<Ui*>(o)->shown->asks; a; a = a->next) if (a->id == id) a->gone = true; }
static int onLine(void* o, uint32_t id, char what, const char* text, const uint8_t* data, size_t n, int code) {
    Doc* d = static_cast<Ui*>(o)->shown;
    Sock* s = d->socks;
    if (what == 'w' || what == 'e') {
        int count = 0;
        for (; s; s = s->next) count += !s->over;
        if (d->stop || !d->owner || count >= 24 || !startsWith(text, "http") || strlen(text) >= URL_MAX_LEN) return 0;
        for (size_t i = 0; i < n; i++) if (data[i] < ' ' || data[i] > 126) return 0;
        s = static_cast<Sock*>(kmallocAny(sizeof(Sock)));
        Ask* a = static_cast<Ask*>(kmallocAny(sizeof(Ask)));
        if (!s || !a) { kfree(s); kfree(a); return 0; }
        memset(static_cast<void*>(s), 0, sizeof(*s)); memset(static_cast<void*>(a), 0, sizeof(*a));
        s->in = s->out = Buffer();
        a->body = a->outHead = a->outBody = Buffer();
        s->id = id; s->events = what == 'e'; s->d = d; s->ask = a;
        a->cookies = what == 'w' || code;
        Buffer h;
        if (s->events) h.append("accept:text/event-stream\n"); else if (n) { h.append("Sec-WebSocket-Protocol: "); h.append(data, n); h.append("\r\n"); }
        a->url = copyOf(text); a->method = copyOf("GET"); a->head = copyOf(h.text());
        h.release();
        d->refs++;
        if (!a->url || !a->method || !a->head || !taskStart(sockTask, s, "browser-line", 192u << 10)) { d->refs--; drop(s); return 0; }
        s->next = d->socks;
        d->socks = s;
        return 1;
    }
    while (s && s->id != id) s = s->next;
    if (!s || s->over) return 0;
    if (what == 'g') s->gone = true;
    else if (what == 'n') return static_cast<int>(s->out.len);
    else if (s->closing || !s->begun) return 0;
    else if (what == 'c') {
        uint8_t e[125] = {static_cast<uint8_t>(code >> 8), static_cast<uint8_t>(code)};
        if (n > 123) n = 123;
        memcpy(e + 2, data, n);
        sockFrame(*s, 8, e, code ? n + 2 : 0);
        s->closing = true;
    } else return sockFrame(*s, what == 't' ? 1 : 2, data, n);
    return 1;
}
static void onGo(void* o, DomGo how, const char* url, int by) {
    Ui& u = *static_cast<Ui*>(o);
    if (strlen(url) >= URL_MAX_LEN || u.shown != now(u)) return;
    if (how == GO_ADDRESS) {
        copyText(u.shown->url, sizeof(u.shown->url), url);
        u.shown->moved = true;
        u.place = by & 0xFFFF; u.last = by >> 16;
        showAddress(u);
        u.dirty = true;
        return;
    }
    copyText(u.to, sizeof(u.to), url);
    u.how = how; u.by = by;
    u.moreTo = true;
}
static void onLayout(void* o) { styleNow(*static_cast<Ui*>(o)); }
static void onView(void* o, int* v) {
    const Ui& u = *static_cast<Ui*>(o);
    const Page& p = u.built->page;
    const int all[7] = {u.shown->scrollX, u.shown->scroll, pageW(u), pageH(u), p.wide > pageW(u) ? p.wide : pageW(u), p.height, 0};
    for (int i = 0; i < 6; i++) v[i] = toPage(u, all[i]);
    v[6] = 100;
}
static void onScroll(void* o, int x, int y) {
    Ui& u = *static_cast<Ui*>(o);
    int end = u.built->page.wide - pageW(u);
    x = toView(u, x);
    u.shown->scrollX = x < 0 || end < 0 ? 0 : x > end ? end : x;
    scrollTo(u, toView(u, y));
}
static void onCookie(void* o, const char* set, Buffer* get) {
    Ui& u = *static_cast<Ui*>(o);
    WebUrl* w = static_cast<WebUrl*>(kmallocAny(sizeof(WebUrl)));
    if (w && webParseUrl(u.shown->url, w)) {
        Browser& b = rootOf(u).b;
        if (set) storeCookie(b, u.shown, w->host, w->path, w->https, set, true);
        else { takeCookies(b); jarOf(b, u.shown).header(w->host, w->path, w->https, clockUnixTime(), *get, true); }
    }
    kfree(w);
}
static bool onStore(void* o, int what, const char* key, const char* value, Buffer* out) {
    Ui& u = *static_cast<Ui*>(o);
    Browser& b = rootOf(u).b;
    char origin[600];
    originOf(u.shown->url, origin, 300);
    if (u.shown->frame && strcmp(u.shown->site, u.shown->top)) { size_t n = strlen(origin); formatText(origin + n, static_cast<uint32_t>(sizeof(origin) - n), " in %s", u.shown->top); }
    bool tab = what >= 8;
    what &= 7;
    if (what == 3) { clearKept(b, origin, tab); return true; }
    size_t held = 0;
    uint32_t k = 0;
    if (what == 4 && !parseNumber(value, &k)) return false;
    Kept **at = &b.kept, **found = nullptr;
    for (; *at; at = &(*at)->next) {
        if ((*at)->tab != tab || strcmp((*at)->origin, origin)) continue;
        if (what == 4 && !k--) { out->append((*at)->key); return true; }
        if (what == 1) held += strlen((*at)->key) + strlen((*at)->value);
        if (what != 4 && strcmp((*at)->key, key) == 0) { found = at; if (what != 1) break; }
    }
    if (what == 0) return found && out->append((*found)->value);
    if (what == 2) { if (found) { Kept* old = *found; *found = old->next; forgetText(old->origin); forgetText(old->key); forgetText(old->value); kfree(old); } return true; }
    if (what != 1) return false;
    size_t old = found ? strlen((*found)->value) : 0;
    if (held - old + strlen(value) + strlen(key) > 10u << 20) return false;
    char* copy = copyOf(value);
    if (!copy) return false;
    if (found) { forgetText((*found)->value); (*found)->value = copy; return true; }
    Kept* n = static_cast<Kept*>(kmallocAny(sizeof(Kept)));
    if (!n) { kfree(copy); return false; }
    *n = {copyOf(origin), copyOf(key), copy, tab, nullptr};
    if (!n->origin || !n->key) { forgetText(n->origin); forgetText(n->key); forgetText(n->value); kfree(n); return false; }
    *at = n;
    return true;
}
static void onPicture(void* o, Elem* n) {
    Ui& u = *static_cast<Ui*>(o);
    List<Shown>& all = u.built->pictures;
    int left = 0;
    for (int i = 0; i < all.n; i++) if (all.at[i].n != n) all.at[left++] = all.at[i];
    all.n = left;
    if (u.b.pictures) showPicture(u.shown, *u.built, n);
    else if (Shown* s = all.add()) { *s = {n, nullptr, false}; n->wanted = true; }
    u.relayout = true;
    wantHelpers(u.shown);
}
static void fillWindow(Ui& u, Elem* n) { // null: as before
    Page& p = u.built->page;
    if (u.parent) { // its frame has to grow with it
        p.filling = n;
        p.sheetsStale = u.restyle = true;
        fillWindow(*u.parent, n ? u.frameElem : nullptr);
        return;
    }
    bool was = u.barH == 0;
    p.filling = n;
    if (n && !was) { u.fullBack = u.shown->scroll; if (!deskFull()) { deskKey(DESK_FULL); u.fullDesk = true; } }
    if (!n && u.fullDesk) { if (deskFull()) deskKey(DESK_FULL); u.fullDesk = false; }
    u.barH = n ? 0 : 46 * u.U;
    u.shown->scroll = n ? 0 : u.fullBack;
    p.sheetsStale = true;
    u.restyle = true;
}
static void onLog(void* o, char kind, const char* text) {
    Ui& r = rootOf(*static_cast<Ui*>(o));
    if (kind == 'a') tell(r, text);
    sayTo(r.b, kind, text);
    if (r.tools) r.dirty = true;
}
static void runFilms(Ui& u, bool inside);
static void drawFilms(Ui& u);
static bool onTick(void* o) {
    Ui& u = *static_cast<Ui*>(o);
    interruptRequested(); // the others get their turn
    clearInterruptRequest();
    runFilms(u, true);
    if (taskCurrent()->killed || console()->closing) return true;
    if (timerMillis() - u.passMs < 4000) return false;
    while (keyWaiting()) { uint8_t k = static_cast<uint8_t>(getLastKey()); if (k == 27 || k == KEY_CTRL + 17 || k == KEY_CTRL + 18) return true; } // the page hangs: Esc ends its scripts
    return timerMillis() - u.passMs > 90000;
}
static bool onDigest(const char* name, const uint8_t* d, size_t n, uint8_t* out, int* size) {
    if (findText(name, "256")) *size = static_cast<int>(hash_digest(HASH_SHA256, d, static_cast<uint32_t>(n), out));
    else if (findText(name, "384")) *size = static_cast<int>(hash_digest(HASH_SHA384, d, static_cast<uint32_t>(n), out));
    else if (findText(name, "512")) *size = static_cast<int>(hash_digest(HASH_SHA512, d, static_cast<uint32_t>(n), out));
    else { sha1(d, static_cast<uint32_t>(n), out); *size = 20; }
    return true;
}
// For crypto.subtle; what TLS uses, too.
static uint32_t macOf(const char* hash, const Buffer& key, const uint8_t* d, size_t n, uint8_t out[64]) {
    const uint32_t block = findText(hash, "384") || findText(hash, "512") ? 128 : 64;
    uint8_t pad[128] = {};
    int size = 0;
    if (key.len > block) onDigest(hash, reinterpret_cast<const uint8_t*>(key.data), key.len, pad, &size); else if (key.len) memcpy(pad, key.data, key.len);
    Buffer b;
    b.limit = 65u << 20;
    for (uint8_t& c : pad) c ^= 0x36;
    bool ok = b.append(pad, block) && b.append(d, n);
    if (ok) onDigest(hash, reinterpret_cast<const uint8_t*>(b.data), b.len, out, &size);
    b.clear();
    for (uint8_t& c : pad) c ^= 0x36 ^ 0x5C;
    ok = ok && b.append(pad, block) && b.append(out, static_cast<size_t>(size));
    if (ok) onDigest(hash, reinterpret_cast<const uint8_t*>(b.data), b.len, out, &size);
    wipe(b);
    memset(pad, 0, sizeof(pad));
    return ok ? static_cast<uint32_t>(size) : 0;
}
static bool onSecret(const char* what, const char* hash, bool undo, const Buffer& key, const Buffer& iv, const Buffer& data, const Buffer& extra, uint32_t n, uint32_t size, Buffer* out) {
    const uint8_t *in = reinterpret_cast<const uint8_t*>(data.data), *start = reinterpret_cast<const uint8_t*>(iv.data);
    uint8_t mac[64], plan[240], at[16], made[16];
    if (!strcmp(what, "hmac")) { uint32_t k = macOf(hash, key, in, data.len, mac); return k && out->append(mac, k); }
    if (!strcmp(what, "pbkdf2")) {
        if (!n || n > 20000000 || size > 4096) return false;
        for (uint32_t part = 1; out->len < size; part++) {
            Buffer first;
            uint8_t no[4] = {static_cast<uint8_t>(part >> 24), static_cast<uint8_t>(part >> 16), static_cast<uint8_t>(part >> 8), static_cast<uint8_t>(part)}, sum[64];
            uint32_t k = first.append(iv.data, iv.len) && first.append(no, 4) ? macOf(hash, key, reinterpret_cast<const uint8_t*>(first.data), first.len, mac) : 0;
            first.release();
            if (!k) return false;
            memcpy(sum, mac, k);
            for (uint32_t i = 1; i < n; i++) {
                if (!macOf(hash, key, mac, k, mac) || ((i & 255) == 0 && interruptRequested())) return false;
                for (uint32_t j = 0; j < k; j++) sum[j] ^= mac[j];
            }
            if (!out->append(sum, size - out->len < k ? size - out->len : k)) return false;
        }
        return true;
    }
    if (key.len != 16 && key.len != 24 && key.len != 32) return false;
    if (!strcmp(what, "gcm")) {
        if (iv.len != 12 || key.len == 24 || n != 16 || (undo && data.len < 16)) return false;
        AeadKey k;
        aead_init(&k, key.len == 16 ? AEAD_AES128_GCM : AEAD_AES256_GCM, reinterpret_cast<const uint8_t*>(key.data));
        const uint32_t len = static_cast<uint32_t>(undo ? data.len - 16 : data.len);
        bool ok = !data.len || out->append(in, data.len);
        uint8_t* to = reinterpret_cast<uint8_t*>(out->data);
        const uint8_t* more = reinterpret_cast<const uint8_t*>(extra.data);
        if (ok && undo) { ok = aead_open(&k, start, more, static_cast<uint32_t>(extra.len), in, len, in + len, to); out->len = len; }
        else if (ok) { aead_seal(&k, start, more, static_cast<uint32_t>(extra.len), in, len, to, mac); ok = out->append(mac, 16); }
        memset(static_cast<void*>(&k), 0, sizeof(k));
        return ok;
    }
    if (iv.len != 16) return false;
    const bool ctr = !strcmp(what, "ctr");
    const int rounds = aes_expand_key(reinterpret_cast<const uint8_t*>(key.data), static_cast<uint32_t>(key.len), plan);
    memcpy(at, start, 16);
    bool ok = true;
    if (ctr) {
        if (!n || n > 128) return false;
        for (size_t i = 0; ok && i < data.len; i += 16) {
            const size_t k = data.len - i < 16 ? data.len - i : 16;
            aes_encrypt_block(plan, rounds, at, made);
            for (size_t j = 0; j < k; j++) made[j] ^= in[i + j];
            ok = out->append(made, k);
            for (uint32_t bit = 0; bit < n; bit += 8) { // the last n bits count
                uint8_t& c = at[15 - bit / 8];
                const uint8_t mask = n - bit >= 8 ? 255 : static_cast<uint8_t>((1u << (n - bit)) - 1), next = static_cast<uint8_t>((c + 1) & mask);
                c = static_cast<uint8_t>((c & ~mask) | next);
                if (next) break;
            }
        }
    } else if (undo) {
        if (!data.len || data.len % 16) return false;
        for (size_t i = 0; ok && i < data.len; i += 16) { aes_decrypt_block(plan, rounds, in + i, made); for (int j = 0; j < 16; j++) made[j] ^= at[j]; memcpy(at, in + i, 16); ok = out->append(made, 16); }
        const uint8_t gap = ok ? static_cast<uint8_t>(out->data[out->len - 1]) : 0;
        if (!gap || gap > 16) return false;
        for (uint8_t j = 1; j <= gap; j++) if (static_cast<uint8_t>(out->data[out->len - j]) != gap) return false;
        out->len -= gap;
    } else for (size_t i = 0; ok && i <= data.len; i += 16) {
        for (size_t j = 0; j < 16; j++) at[j] ^= i + j < data.len ? in[i + j] : static_cast<uint8_t>(16 - data.len % 16);
        aes_encrypt_block(plan, rounds, at, made); memcpy(at, made, 16);
        ok = out->append(at, 16);
    }
    memset(plan, 0, sizeof(plan));
    return ok;
}
static void setTitle(Ui& u, const char* t) {
    Doc* d = u.shown;
    copyText(d->title, sizeof(d->title), t);
    for (char* c = d->title; *c; c++) if (static_cast<uint8_t>(*c) < ' ') *c = ' ';
    if (!u.parent) copyText(console()->title, sizeof(console()->title), d->title[0] ? d->title : d->site[0] ? d->site : "Browser");
}
// ---- Pages in pages ----
static const int FRAMES = 24, DEEP = 5; // of one page, all together; inside each other
static bool restIn(Ui& u) {
    bool any = u.dom && domRest(*u.dom);
    for (Frame* f = u.frames; f; f = f->next) any = restIn(*f->ui) || any;
    return any;
}
static void rest(Ui& u) { // a page that does nothing gives back what it does not need
    static uint32_t lookedMs = 0;
    if (timerMillis() - lookedMs < 2500) return;
    lookedMs = timerMillis();
    if (restIn(u)) heapRest();
}
static int countFrames(const Ui& u) { int n = 0; for (Frame* f = u.frames; f; f = f->next) n += 1 + countFrames(*f->ui); return n; }
static Ui* byNumber(Ui& u, int id) { if (u.id == id) return &u; for (Frame* f = u.frames; f; f = f->next) if (Ui* k = byNumber(*f->ui, id)) return k; return nullptr; }
static Frame* frameOf(Ui& u, const Elem* n) { for (Frame* f = u.frames; f; f = f->next) if (f->n == n) return f; return nullptr; }
static int wantFrame(Ui& u, Elem* n, const char* text) { // see DomHost::frame
    if (!u.built || !u.shown || u.shown->internal) return 0;
    n->framed = true;
    Frame* f = frameOf(u, n);
    const bool worker = text && *text == 1;
    if (text && *text == 2) { if (f) dropFrame(u, f); return 0; } // it is to end
    if (worker) text++;
    const char *inside = text ? text : attrOf(n, "srcdoc"), *src = attrOf(n, "src"), *rules = attrOf(n, "sandbox");
    if (!inside && (!src || !*src || startsWith(src, "about:") || startsWith(src, "javascript:"))) return f ? -f->ui->id : 0;
    const char* from = text ? f && f->from ? f->from : "" : inside ? inside : src;
    if (f && !text && f->from == from) return f->ui->id;
    char* url = static_cast<char*>(kmallocAny(URL_MAX_LEN));
    if (!url) return 0;
    if (!inside && (!urlJoin(baseOf(u.shown, u.built->page), src, url, URL_MAX_LEN) || !startsWith(url, "http"))) { kfree(url); return 0; }
    if (!f) {
        Ui& r = rootOf(u);
        f = u.depth < DEEP && countFrames(r) < FRAMES ? static_cast<Frame*>(kmallocAny(sizeof(Frame))) : nullptr;
        Ui* c = f ? static_cast<Ui*>(kmallocAny(sizeof(Ui))) : nullptr;
        if (!c) { kfree(f); kfree(url); return 0; }
        memset(static_cast<void*>(c), 0, sizeof(*c));
        c->parent = &u; c->frameElem = n; c->depth = u.depth + 1; c->id = ++r.lastId;
        c->v = &c->own;
        c->own.scale = u.v->scale; c->own.mouseX = c->own.mouseY = -1;
        c->U = u.U; c->zoom = u.zoom; c->w = 300 * u.zoom / 100; c->h = 150 * u.zoom / 100;
        c->dragging = -1; c->lastX = c->lastY = -1;
        c->b.jar = CookieJar();
        c->b.pictures = r.b.pictures;
        c->b.scripts = u.b.scripts && (!rules || findText(rules, "allow-scripts"));
        *f = {n, c, nullptr, nullptr, worker};
        Frame** end = &u.frames;
        while (*end) end = &(*end)->next;
        *end = f;
    }
    f->from = from;
    Ui& c = *f->ui;
    if (inside) { // the page is here already
        if (Doc* d = newDoc(c, u.shown->url)) {
            d->html = d->kept = true;
            d->allowPlain = u.shown->allowPlain;
            d->state = DOC_READY;
            copyText(d->site, sizeof(d->site), u.shown->site);
            d->body.append(inside);
            addHistory(c, d);
        }
    } else go(c, url);
    kfree(url);
    return text ? -c.id : c.id;
}
static void syncFrames(Ui& u) { // with what the page says now
    if (!u.built || !u.shown || u.shown->internal) return;
    Elem* top = u.built->page.html;
    for (Frame* f = u.frames; f;) {
        Frame* next = f->next;
        const Elem* k = f->n;
        while (k && k != top) k = outer(k);
        if (!k && !f->worker) dropFrame(u, f);
        f = next;
    }
    for (Elem* n = top; n; n = nextDeep(n, top)) if (n->tag == T_IFRAME) wantFrame(u, n, nullptr);
}
static void sizeFrames(Ui& u) {
    const Page& p = u.built->page;
    for (int i = 0; i < p.items.n; i++) if (p.items.at[i].kind == I_IMAGE && p.items.at[i].node->framed) if (Frame* f = frameOf(u, p.items.at[i].node)) {
        Ui& c = *f->ui;
        const Item& k = p.items.at[i];
        if (c.w == k.w && c.h == k.h && c.zoom == u.zoom) continue;
        if (c.w != k.w || c.zoom != u.zoom) c.restyle = true; else c.relayout = true;
        c.w = k.w; c.h = k.h; c.zoom = u.zoom; c.U = u.U;
    }
}
static int onFrame(void* o, Elem* n, const char* text) {
    Ui& u = *static_cast<Ui*>(o);
    return wantFrame(u, n, text);
}
static void drop(Mail* m) { forgetText(m->origin); forgetText(m->want); forgetText(m->port); wipe(m->text); kfree(m); }
static void onPost(void* o, int to, const char* text, size_t n, const char* origin, const char* port) {
    Ui &u = *static_cast<Ui*>(o), &r = rootOf(u);
    int count = 0;
    Mail** end = &r.mail;
    for (; *end; end = &(*end)->next) count++;
    Mail* m = count < 5000 && n < 32u << 20 ? static_cast<Mail*>(kmallocAny(sizeof(Mail))) : nullptr;
    if (!m) return;
    memset(static_cast<void*>(m), 0, sizeof(*m));
    m->text = Buffer();
    m->text.limit = 32u << 20;
    m->from = u.id; m->to = to; m->ms = timerMillis();
    char own[300];
    originOf(u.shown->url, own, sizeof(own));
    m->origin = copyOf(own); m->want = copyOf(strcmp(origin, "/") ? origin : own); m->port = copyOf(port);
    if (!m->origin || !m->want || !m->port || !m->text.append(text, n)) { drop(m); return; }
    *end = m;
}
static void deliver(Ui& r) { // the messages, when no script is running
    Mail* all = r.mail;
    r.mail = nullptr;
    Mail** back = &r.mail;
    uint32_t began = timerMillis();
    while (Mail* m = all) {
        all = m->next;
        m->next = nullptr;
        Ui* to = byNumber(r, m->to);
        bool ready = to && to->dom && to->started && to->shown == now(*to) && !domDead(*to->dom);
        if (to && !ready && timerMillis() - m->ms < 15000) { *back = m; back = &m->next; continue; } // it is still loading
        if (ready && timerMillis() - began > 100) { *back = m; back = &m->next; continue; } // the rest after the next picture
        if (ready) {
            char own[300];
            originOf(to->shown->url, own, sizeof(own));
            if (!strcmp(m->want, "*") || !strcmp(m->want, own)) domMail(*to->dom, m->from, m->origin, m->text.text(), m->text.len, m->port);
        }
        while (*back) back = &(*back)->next; // it may have answered
        drop(m);
    }
}
static bool onKin(void* o, int id, int* parent, int* top, char* name, List<int>& kids) {
    Ui &r = rootOf(*static_cast<Ui*>(o)), *u = byNumber(r, id);
    if (!u) return false;
    *parent = u->parent ? u->parent->id : u->id;
    *top = r.id;
    const char* own = u->frameElem ? attrOf(u->frameElem, "name") : nullptr;
    copyText(name, 128, own ? own : "");
    for (Frame* f = u->frames; f; f = f->next) if (f->worker) {} else if (int* k = kids.add()) *k = f->ui->id;
    return true;
}
static void onGoFar(void* o, int id, const char* url, bool replace) {
    Ui &u = *static_cast<Ui*>(o), *to = byNumber(rootOf(u), id);
    if (!to || !startsWith(url, "http") || strlen(url) >= URL_MAX_LEN) return;
    bool below = false; // its own frames it may move as it likes, what is around it only after a click
    for (Ui* k = to; k; k = k->parent) if (k == &u) below = true;
    if (!below && !(u.askedMs && timerMillis() - u.askedMs < 8000)) return;
    copyText(to->to, sizeof(to->to), url);
    to->how = replace ? GO_REPLACE : GO_NEW;
    to->moreTo = true;
}
static void startScripts(Ui& u) {
    DomHost h = {};
    h.owner = &u;
    char around[304] = "";
    const char* name = u.frameElem ? attrOf(u.frameElem, "name") : nullptr;
    if (u.shown->frame && !isOnion(u.shown->top)) formatText(around, sizeof(around), "%s/", u.shown->around);
    h.id = u.id; h.parent = u.parent ? u.parent->id : u.id; h.top = rootOf(u).id;
    h.name = name; h.referrer = around;
    h.frame = onFrame; h.post = onPost; h.kin = onKin; h.goFar = onGoFar;
    h.send = onSend; h.cancel = onCancel; h.line = onLine; h.go = onGo; h.layout = onLayout; h.view = onView; h.scroll = onScroll;
    h.cookie = onCookie; h.store = onStore; h.picture = onPicture; h.log = onLog; h.tick = onTick; h.digest = onDigest; h.secret = onSecret;
    h.focus = [](void* o, Elem* n) { setFocus(*static_cast<Ui*>(o), n); };
    h.submit = [](void* o, Elem* form, Elem* by) { submit(*static_cast<Ui*>(o), form, by); };
    h.activate = [](void* o, Elem* n) { activate(*static_cast<Ui*>(o), n, false); };
    h.clock = [](void*) { return timerMillis(); };
    h.now = clockUnixMillis;
    h.random = [](uint8_t* p, uint32_t n) { rng_bytes(p, n); };
    h.fill = [](void* o, Elem* n) { fillWindow(*static_cast<Ui*>(o), n); };
    h.title = [](void* o, const char* t) { setTitle(*static_cast<Ui*>(o), t); };
    size_t most = bigLimit() / (u.parent ? 4 : 2);
    if (u.parent && most > 256u << 20) most = 256u << 20;
    u.dom = domCreate(u.built->page, h, u.shown->url, most > 512u << 20 ? 512u << 20 : most);
    u.shown->live = u.dom != nullptr;
    if (!u.dom) tell(u, "Not enough memory for the scripts of this page");
}

// ---- Scripts: what they hear from us ----
static bool fire(Ui& u, Elem* n, const char* type, char kind, bool bubbles = true, bool cancel = false, int x = 0, int y = 0, int button = 0, int detail = 0, Elem* other = nullptr) {
    if (!u.dom || u.shown != now(u)) return true;
    DomEvent e = {};
    e.type = type; e.kind = kind; e.bubbles = bubbles; e.cancel = cancel;
    e.x = toPage(u, x); e.y = toPage(u, y - (kind == 'm' ? u.barH : 0));
    e.button = button; e.detail = detail; e.other = other;
    return domFire(*u.dom, n, e);
}
static bool fireKey(Ui& u, const char* type, char key) { // false: a script took it
    if (!u.dom || u.shown != now(u)) return true;
    static const struct { uint8_t key; uint8_t code; const char* name; } NAMED[] = {{'\n', 13, "Enter"}, {'\b', 8, "Backspace"}, {'\t', 9, "Tab"}, {27, 27, "Escape"}, {KEY_UP, 38, "ArrowUp"}, {KEY_DOWN, 40, "ArrowDown"},
        {KEY_LEFT, 37, "ArrowLeft"}, {KEY_RIGHT, 39, "ArrowRight"}, {KEY_HOME, 36, "Home"}, {KEY_END, 35, "End"}, {KEY_PGUP, 33, "PageUp"}, {KEY_PGDN, 34, "PageDown"}, {KEY_DEL, 46, "Delete"}};
    DomEvent e = {};
    char name[2] = "", code[8] = "";
    uint8_t k = static_cast<uint8_t>(key);
    e.key = name; e.code = code;
    for (const auto& n : NAMED) if (n.key == k) { e.key = e.code = n.name; e.keyCode = n.code; }
    if (k > KEY_CTRL && k <= KEY_CTRL + 26) { e.ctrl = true; k = static_cast<uint8_t>(k - KEY_CTRL + 'a' - 1); }
    if (!e.keyCode) {
        if (k < ' ' || k >= 0x7F) return true;
        name[0] = static_cast<char>(k);
        char low = lowerChar(name[0]);
        e.shift = low != name[0];
        e.keyCode = low >= 'a' && low <= 'z' ? low - 32 : k;
        if (low >= 'a' && low <= 'z') formatText(code, sizeof(code), "Key%c", low - 32); else if (k >= '0' && k <= '9') formatText(code, sizeof(code), "Digit%c", k); else if (k == ' ') copyText(code, sizeof(code), "Space");
        if (strcmp(type, "keypress") == 0) e.keyCode = k;
    }
    e.type = type; e.kind = 'k'; e.bubbles = e.cancel = true;
    Elem* to = elementOf(u.focus);
    return domFire(*u.dom, to ? to : u.built->page.body, e);
}
static void changed(Ui& u, Elem* n) { fire(u, n, "input", 'e'); fire(u, n, "change", 'e'); }
static void setFocus(Ui& u, Elem* n) {
    Elem *old = elementOf(u.focus), *to = elementOf(n);
    u.focus = n;
    u.dirty = true;
    if (old == to || !u.built) return;
    if (old) old->state = static_cast<uint8_t>(old->state & ~E_FOCUS);
    if (to) to->state |= E_FOCUS;
    bool cares = cssState(u.built->page, old, to, E_WITHIN);
    Elem* const both[2] = {old, to};
    for (Elem* k : both) if (k && u.built->page.stateRules & E_FOCUS) { k->stale |= C_TREE; if (k->parent) staleKids(k->parent); cares = true; }
    if (cares) u.hotMs = timerMillis() | 1;
    if (old) { if (u.typed) fire(u, old, "change", 'e'); u.typed = false; fire(u, old, "blur", 'f', false, false, 0, 0, 0, 0, to); fire(u, old, "focusout", 'f', true, false, 0, 0, 0, 0, to); }
    u.typed = false;
    if (to && elementOf(u.focus) == to) { fire(u, to, "focus", 'f', false, false, 0, 0, 0, 0, old); fire(u, to, "focusin", 'f', true, false, 0, 0, 0, 0, old); }
}
static bool within(const Elem* n, const Elem* in) { for (; n; n = outer(n)) if (n == in) return true; return false; }
static const char* const LEAVING[] = {"pointerleave", "mouseleave"};
static const char* const ENTERING[] = {"pointerenter", "mouseenter"};
static void moveOver(Ui& u, Elem* n, int x, int y) { // the mouse is now over n
    Elem* old = u.over;
    if (n != old) {
        u.over = n;
        if (cssState(u.built->page, old, n, E_HOT)) u.hotMs = timerMillis() | 1;
        if (!u.dom) return;
        if (old) { fire(u, old, "pointerout", 'm', true, true, x, y, 0, 0, n); fire(u, old, "mouseout", 'm', true, true, x, y, 0, 0, n); }
        for (const char* type : LEAVING) if (domListens(*u.dom, type)) for (Elem* k = old; k; k = outer(k)) if (!within(n, k)) fire(u, k, type, 'm', false, false, x, y, 0, 0, n);
        if (n) { fire(u, n, "pointerover", 'm', true, true, x, y, 0, 0, old); fire(u, n, "mouseover", 'm', true, true, x, y, 0, 0, old); }
        for (const char* type : ENTERING) if (domListens(*u.dom, type)) for (Elem* k = n; k; k = outer(k)) if (!within(old, k)) fire(u, k, type, 'm', false, false, x, y, 0, 0, old);
    }
    if (n) { fire(u, n, "pointermove", 'm', true, true, x, y); fire(u, n, "mousemove", 'm', true, true, x, y); }
}
static void runScripts(Ui& u) { // once in every round of the window
    Doc* d = u.shown;
    if (!u.dom || !u.built || d != now(u)) return;
    if (domDead(*u.dom)) { if (d->live) { d->live = false; tell(u, "The scripts of this page were stopped"); } return; }
    if (!u.started) { u.started = true; domStart(*u.dom); u.toldW = pageW(u); u.toldH = pageH(u); }
    if (d->stop && !d->tasks && d->state == DOC_READY) { d->stop = false; for (Ask* a = d->asks; a; a = a->next) if (a->state < R_DONE) a->state = R_FAILED; }
    uint32_t began = timerMillis();
    for (Ask** p = &d->asks; *p && timerMillis() - began < 60;) {
        Ask* a = *p;
        if (a->state < R_DONE && !(a->gone && a->state == R_WAIT)) { p = &a->next; continue; }
        *p = a->next;
        if (a->state == R_DONE && !a->gone) turnedAway(u, a->url, a->outBody.text());
        if (!a->gone) domAnswer(*u.dom, a->id, a->state == R_DONE ? a->status : 0, a->url, a->outHead.text(), reinterpret_cast<const uint8_t*>(a->outBody.text()), a->outBody.len);
        drop(a);
        p = &d->asks; // the script may have asked for more
    }
    for (Sock* s = d->socks; s && timerMillis() - began < 60; s = s->next) if (s->in.len) {
        Buffer b = s->in;
        s->in = Buffer();
        for (size_t at = 0; at + 5 <= b.len && !s->gone;) {
            uint32_t n;
            memcpy(&n, b.data + at + 1, 4);
            const char kind = b.data[at], *t = b.data + at + 5;
            at += 5 + static_cast<size_t>(n);
            const bool bytes = kind == 'b' || kind == 't';
            char* words = bytes ? nullptr : static_cast<char*>(kmallocAny(static_cast<size_t>(n) + 1));
            if (words) { memcpy(words, t, n); words[n] = '\0'; }
            domAnswer(*u.dom, s->id, kind == 'o' ? -1 : kind == 't' ? -2 : kind == 'b' ? -3 : -4, words ? words : "", "", reinterpret_cast<const uint8_t*>(t), bytes ? n : 0);
            kfree(words);
        }
        wipe(b);
    }
    for (Sock** p = &d->socks; *p;) { Sock* s = *p; if (s->over && (!s->in.len || s->gone)) { *p = s->next; drop(s); } else p = &s->next; }
    for (int i = 0; i < u.built->pictures.n; i++) {
        Shown s = u.built->pictures.at[i];
        if (s.told || (s.r && s.r->state < R_DONE)) continue;
        if (s.n->tag == T_VIDEO) { u.built->pictures.at[i].told = true; continue; }
        u.built->pictures.at[i].told = true;
        if (s.r && s.r->pic && !s.n->image) s.n->image = s.r->pic; // so that they can ask for its size
        domLoaded(*u.dom, s.n, s.r && s.r->state == R_DONE);
    }
    for (int i = 0; i < u.built->sheets.n; i++) {
        const Shown s = u.built->sheets.at[i];
        if (!s.told && s.n->loads == 1) domLoaded(*u.dom, s.n, s.r && s.r->state == R_DONE);
        if (i < u.built->sheets.n) u.built->sheets.at[i].told = true;
    }
    if (!u.visible) return;
    if (u.toldW != pageW(u) || u.toldH != pageH(u)) { u.toldW = pageW(u); u.toldH = pageH(u); domPlaced(*u.dom, 2); }
    if (u.toldScroll != d->scroll) { u.toldScroll = d->scroll; domPlaced(*u.dom, 1); }
    if (u.placed) { u.placed = false; domPlaced(*u.dom, 0); }
    if (u.allIn) { if (!u.told3) { u.told3 = true; domPlaced(*u.dom, 3); } }
    for (int i = 0; i < 40 && domWait(*u.dom) == 0 && timerMillis() - began < 60; i++) domStep(*u.dom);
    for (Player* f = u.built->page.players; f; f = f->next) if (f->eventCount) domMedia(*u.dom, f->owner);
    if (u.built->page.inked) { u.built->page.inked = false; u.dirty = true; }
    if (domChanged(*u.dom) && timerMillis() - u.laidMs > 30 + 3 * u.layMs) u.restyle = true;
}
static void followScripts(Ui& u) { // where they want to go
    if (!u.moreTo) return;
    u.moreTo = false;
    if (u.shown != now(u)) return;
    if (u.parent && u.how == GO_WINDOW) { if (startsWith(u.to, "http") && u.askedMs && timerMillis() - u.askedMs < 4000) deskBrowser(u.to, !torModeActive()); return; }
    if (++u.jumps > 25) { tell(u, "This page keeps loading others. It was held."); return; }
    bool user = u.askedMs && timerMillis() - u.askedMs < 4000;
    if (u.how == GO_RELOAD) reload(u);
    else if (u.how == GO_HISTORY) leave(u, u.by);
    else if (!startsWith(u.to, "http")) tell(u, "This address cannot be opened");
    else if (u.how == GO_WINDOW) { if (user) deskBrowser(u.to, !torModeActive()); else tell(u, "A window that nobody asked for was not opened"); }
    else if (u.how == GO_REPLACE || !u.asked) reload(u, u.to); // a page that only leads on is no step to go back to
    else go(u, u.to);
}
static void did(Ui& u) { if (u.parent) did(*u.parent); u.asked = true; if (u.built) u.built->page.acted = true; u.askedMs = timerMillis() | 1; u.jumps = 0; } // the user, on this page

// ---- Drawing ----
static void showFilms(Ui& u);
static void ring(Surface& s, const Clip& c, int cx, int cy, int r, int thick, uint32_t rgb, uint32_t inside) { drawBox(s, c, cx - r, cy - r, 2 * r, 2 * r, r, rgb); drawBox(s, c, cx - r + thick, cy - r + thick, 2 * (r - thick), 2 * (r - thick), r - thick, inside); }
static int width(const char* t, int size, int face = 0) { return textWidth(t, strlen(t), size, face); }
static void word(Surface& s, const Clip& c, int x, int y, int h, const char* t, int size, uint32_t rgb, int face = 0) { drawText(s, c, x, y + (h + size * 72 / 100) / 2, t, strlen(t), size, face, rgb); }
static void placeButtons(Ui& u) {
    int U = u.U, h = 34 * U, y = (u.barH - h) / 2, x = 8 * U;
    for (int i = B_BACK; i <= B_HOME; i++) { u.at[i] = {x, y, h, h}; x += h + 2 * U; }
    int right = u.w - 8 * U;
    u.at[B_TOOLS] = {right - h, y, h, h}; right -= h + 2 * U;
    u.at[B_MARK] = {right - h, y, h, h}; right -= h + 6 * U;
    bool small = u.w < 760 * U;
    int wide = small ? 0 : width("New identity", 14 * U) + 22 * U;
    u.at[B_IDENTITY] = {right - wide, y, wide, h}; right -= wide + (wide ? 6 * U : 0);
    wide = width("Tor \xC2\xB7 9999", 14 * U, F_BOLD) + 24 * U;
    u.at[B_SHIELD] = {right - wide, y, wide, h}; right -= wide + 6 * U;
    u.at[B_FIELD] = {x + 4 * U, y, right - x - 4 * U, h};
}
static bool in(const Rect& r, int x, int y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }
static void drawBar(Ui& u, Surface& s) {
    if (!u.barH) return; // a page or film has the whole window
    int U = u.U, size = 15 * U;
    Clip all = {0, 0, u.w, u.barH};
    Doc* d = now(u);
    drawBox(s, all, 0, 0, u.w, u.barH, 0, BAR);
    int over = -1;
    for (int i = 0; i < BUTTONS; i++) if (in(u.at[i], u.v->mouseX, u.v->mouseY)) over = i;
    auto behind = [&](int i) { if (over == i) drawBox(s, all, u.at[i].x, u.at[i].y, u.at[i].w, u.at[i].h, u.at[i].h / 2, LIT); return over == i ? LIT : BAR; };
    auto mid = [&](int i, const char* t, int px, uint32_t rgb) { behind(i); word(s, all, u.at[i].x + (u.at[i].w - width(t, px)) / 2, u.at[i].y, u.at[i].h, t, px, rgb); };
    mid(B_BACK, "\xE2\x86\x90", 21 * U, u.b.at > 0 || u.place > 0 ? INK : ui::FAINT);
    mid(B_FORWARD, "\xE2\x86\x92", 21 * U, u.b.at + 1 < u.b.count || u.place < u.last ? INK : ui::FAINT);
    bool loads = d && busy(d);
    if (loads) mid(B_RELOAD, "\xC3\x97", 26 * U, INK);
    else {
        uint32_t back = behind(B_RELOAD);
        int cx = u.at[B_RELOAD].x + u.at[B_RELOAD].w / 2, cy = u.at[B_RELOAD].y + u.at[B_RELOAD].h / 2, r = 7 * U;
        ring(s, all, cx, cy, r, 2 * U, 0xFF000000 | INK, back);
        drawBox(s, all, cx, cy - r - U, r + 2 * U, r + U, 0, back);
        for (int i = 0; i < 5 * U; i++) drawBox(s, all, cx + i, cy - r + U - (5 * U - i), 1, 2 * (5 * U - i), 0, 0xFF000000 | INK);
    }
    behind(B_HOME);
    {
        int cx = u.at[B_HOME].x + u.at[B_HOME].w / 2, cy = u.at[B_HOME].y + u.at[B_HOME].h / 2;
        for (int i = 0; i < 8 * U; i++) drawBox(s, all, cx - i, cy - 7 * U + i, 2 * i + 1, 1, 0, 0xFF000000 | INK);
        drawBox(s, all, cx - 5 * U, cy + U, 10 * U, 6 * U, U, 0xFF000000 | INK);
    }
    // The address
    const Rect& f = u.at[B_FIELD];
    drawBox(s, all, f.x, f.y, f.w, f.h, f.h / 2, u.inAddress ? MARK : 0xFF000000 | ui::EDGE);
    drawBox(s, all, f.x + U, f.y + U, f.w - 2 * U, f.h - 2 * U, f.h / 2 - U, FIELD_);
    Clip c = {f.x + 12 * U, f.y, f.x + f.w - 10 * U, f.y + f.h};
    int base = f.y + (f.h + size * 72 / 100) / 2;
    if (u.inAddress) {
        const char* t = u.address.text;
        int cx = textWidth(t, u.address.cursor, size, 0, true), shift = cx > c.x1 - c.x0 - 2 ? cx - (c.x1 - c.x0) + 2 : 0;
        if (u.all && u.address.len) drawBox(s, c, c.x0 - shift - U, f.y + 6 * U, textWidth(t, u.address.len, size, 0, true) + 2 * U, f.h - 12 * U, 2 * U, PICKED);
        if (u.address.len) drawText(s, c, c.x0 - shift, base, t, u.address.len, size, 0, u.all ? 0xFFFFFF : ui::STRONG, true); else drawText(s, c, c.x0, base, "Search or type an address", 25, size, 0, SOFT);
        drawBox(s, c, c.x0 - shift + cx, f.y + 7 * U, U, f.h - 14 * U, 0, MARK);
    } else if (!d || d->internal) drawText(s, c, c.x0, base, "Search or type an address", 25, size, 0, SOFT);
    else { // the name of the site stands out, so a false one is seen
        const char *t = d->url, *host = findText(t, "://"), *end = host ? host + 3 : t;
        bool secure = startsWith(t, "https"), good = d->state == DOC_READY; // green only once it is verified
        while (*end && *end != '/' && *end != ':') end++;
        const char* first = host ? host + 3 : t;
        int x = c.x0;
        auto part = [&](const char* q, size_t n, uint32_t rgb, int face = 0) { drawText(s, c, x, base, q, n, size, face, rgb); x += textWidth(q, n, size, face); };
        bool plain = !secure && !isOnion(d->site);
        if (plain) part("Not encrypted  ", 15, ui::RED, F_BOLD); else { drawBox(s, all, x + 2 * U, f.y + f.h / 2 - 5 * U, 6 * U, 7 * U, 3 * U, good ? 0xFF4FA66B : 0xFF8A8E8F); drawBox(s, all, x + 4 * U, f.y + f.h / 2 - 3 * U, 2 * U, 4 * U, 0, FIELD_); drawBox(s, all, x, f.y + f.h / 2 - U, 10 * U, 7 * U, 2 * U, good ? 0xFF4FA66B : 0xFF8A8E8F); x += 17 * U; }
        const char* site = findText(first, d->site);
        if (site && site < end && d->site[0]) { part(first, static_cast<size_t>(site - first), SOFT); part(site, strlen(d->site), ui::STRONG); first = site + strlen(d->site); }
        part(first, strlen(first), SOFT);
    }
    // Tor and what was blocked
    const Rect& t = u.at[B_SHIELD];
    bool tor = torModeActive();
    char label[40];
    int blocked = d ? d->blocked : 0;
    if (blocked) formatText(label, sizeof(label), "%s \xC2\xB7 %d", tor ? "Tor" : "Direct", blocked); else copyText(label, sizeof(label), tor ? "Tor" : "Direct");
    drawBox(s, all, t.x, t.y, t.w, t.h, t.h / 2, tor ? over == B_SHIELD ? 0xFF000000 | ui::PICK_HOT : PICKED : over == B_SHIELD ? 0xFF6A7072 : 0xFF5C6468);
    word(s, all, t.x + (t.w - width(label, 14 * U, F_BOLD)) / 2, t.y, t.h, label, 14 * U, 0xFFFFFF, F_BOLD);
    if (u.at[B_IDENTITY].w) mid(B_IDENTITY, "New identity", 14 * U, INK);
    mid(B_MARK, u.marked ? "\xE2\x98\x85" : "\xE2\x98\x86", 19 * U, u.marked ? ui::ACCENT : INK);
    mid(B_TOOLS, "</>", 13 * U, u.tools ? ui::STRONG : INK);
    if (loads) { // a light runs along the lower edge
        int span = u.w / 5, x = static_cast<int>(timerMillis() / 3 % static_cast<uint32_t>(u.w + span)) - span;
        drawBox(s, all, x, u.barH - 2 * U, span, 2 * U, 0, MARK);
    }
}
static Rect thumb(const Ui& u) {
    int H = pageH(u), all = u.built ? u.built->page.height : 0;
    if (all <= H || u.built->page.filling) return {0, 0, 0, 0};
    int h = static_cast<int>(static_cast<int64_t>(H) * H / all);
    if (h < 30 * u.U) h = 30 * u.U;
    return {u.w - 10 * u.U, u.barH + static_cast<int>(static_cast<int64_t>(H - h) * u.shown->scroll / (all - H)), 8 * u.U, h};
}
static Elem* option(Elem* select, int k) { for (Elem* n = select->first; n; n = nextNode(n, select)) if (n->tag == T_OPTION && k-- == 0) return n; return nullptr; }
// ---- Films ----
static void unloadFilm(Player& p) { if (p.load) static_cast<Film*>(p.load)->p = nullptr; }
static void loadFilm(Ui& u, Player& p) {
    Doc* d = u.shown;
    p.asked = true;
    if (!p.url || !*p.url) return;
    if (!startsWith(p.url, "http")) { playerFail(p, 4, "This address cannot be played"); return; }
    Film* f = static_cast<Film*>(kmallocAny(sizeof(Film)));
    if (!f) return;
    memset(static_cast<void*>(f), 0, sizeof(*f));
    f->data = Buffer();
    f->data.limit = bigLimit() / 2 > 1u << 30 ? 1u << 30 : bigLimit() / 2;
    f->p = &p; f->d = d;
    copyText(f->url, sizeof(f->url), p.url);
    p.load = f; p.unload = unloadFilm;
    d->refs++; d->tasks++;
    if (taskStart(filmTask, f, "browser-film", 192u << 10)) return;
    d->refs--; d->tasks--;
    p.load = nullptr; p.unload = nullptr;
    kfree(f);
    playerFail(p, 2, "Not enough memory");
}
static const char* filmSource(const Elem* n) {
    if (const char* s = attrOf(n, "src")) return s;
    for (Elem* k = n->first; k; k = nextNode(k, n)) if (k->tag == T_SOURCE && attrOf(k, "src") && (!attrOf(k, "type") || playerKnows(attrOf(k, "type")))) return attrOf(k, "src");
    return nullptr;
}
static void findFilms(Ui& u) { // without scripts nobody else asks for them
    Page& p = u.built->page;
    for (Elem* n = p.html; n; n = nextDeep(n, p.html)) {
        if ((n->tag != T_VIDEO && n->tag != T_AUDIO) || n->player || !n->style || n->style->display == D_NONE) continue;
        Player* f = playerOf(p, n);
        const char* src = filmSource(n);
        char* url = f && src ? static_cast<char*>(kmallocAny(URL_MAX_LEN)) : nullptr;
        if (url && urlJoin(baseOf(u.shown, p), src, url, URL_MAX_LEN)) f->url = url; else { kfree(url); if (f) playerFail(*f, 4, "The film is in a format that this browser does not know"); }
        if (f) f->loop = attrOf(n, "loop");
    }
}
static void runFilms(Ui& u, bool inside) { // inside: a script is running
    if (!u.built || !u.built->page.players || u.shown != now(u)) return;
    Page& p = u.built->page;
    for (Player* f = p.players; f; f = f->next) {
        const char* wait = attrOf(f->owner, "preload");
        bool starts = attrOf(f->owner, "autoplay") && (f->muted || p.acted);
        if (f->url && !f->asked && (starts || !f->paused || f->touched || !wait || strcmp(wait, "none"))) loadFilm(u, *f);
        if (Film* l = static_cast<Film*>(f->load)) {
            playerFile(*f, reinterpret_cast<const uint8_t*>(l->data.data), l->data.len, l->done);
            if (l->failed && !f->problem && (f->waiting || f->ready < 2)) playerFail(*f, 2, l->why[0] ? l->why : "The film could not be loaded");
        }
        if (!f->begun && f->ready >= 2) { f->begun = true; if (f->paused && starts) { f->touched = true; playerPlay(*f); } }
        if (!f->paused) f->touched = true;
        uint32_t began = timerMillis();
        while (playerWork(*f, timerMillis()) && timerMillis() - began < 15) {}
        if (!u.dom) f->eventCount = 0;
        if (f->laidW != f->w || f->laidH != f->h) { f->laidW = f->w; f->laidH = f->h; if (f->owner->tag == T_VIDEO) { u.relayout = true; } }
        if (f->fresh) u.filmDue = true;
        bool controls = f->owner->tag == T_AUDIO || !u.dom || attrOf(f->owner, "controls");
        if (controls && (!f->paused || f->waiting) && timerMillis() - u.filmMs > 250) { u.filmMs = timerMillis(); u.filmDue = true; }
    }
    if (inside && u.filmDue && !u.dirty && !u.relayout && !u.restyle && !domChanged(*u.dom)) drawFilms(u);
}
static void showFilms(Ui& u) { // the pictures of this moment into the page
    Page& p = u.built->page;
    for (int i = 0; i < p.items.n; i++) {
        const Item& k = p.items.at[i];
        if (k.kind != I_IMAGE || !k.node->player || k.node->tag != T_VIDEO) continue;
        int y = k.y - u.shown->scroll;
        if (y > pageH(u) || y + k.h < 0) continue;
        if (!k.node->player->left && k.node->image && attrOf(k.node, "poster")) continue;
        if (Picture32* q = playerPicture(*k.node->player, k.w, k.h)) k.node->image = q;
    }
}
struct Controls { Player* f; Rect all, bar, play, track, sound, level, full; bool shown; };
static bool controlsOf(Ui& u, const Item& k, Controls& c) {
    Elem* n = k.node;
    if (k.kind != I_IMAGE || !n->player || k.h < 24 * u.U || k.w < 80 * u.U) return false;
    if (n->tag == T_VIDEO && u.dom && !attrOf(n, "controls")) return false;
    int U = u.U, h = 40 * U, x = k.x - u.shown->scrollX, y = k.y - u.shown->scroll + u.barH;
    if (h > k.h) h = k.h;
    c.f = n->player;
    c.all = {x, y, k.w, k.h};
    c.bar = {x, y + k.h - h, k.w, h};
    c.play = {x, c.bar.y, 40 * U, h};
    int right = x + k.w - 6 * U;
    c.full = n->tag == T_VIDEO ? Rect{right - 34 * U, c.bar.y, 34 * U, h} : Rect{right, 0, 0, 0};
    right = c.full.x;
    c.level = k.w > 420 * U ? Rect{right - 72 * U, c.bar.y, 66 * U, h} : Rect{right, 0, 0, 0};
    right = c.level.x;
    c.sound = {right - 32 * U, c.bar.y, 32 * U, h};
    int times = k.w > 260 * U ? 104 * U : 0;
    c.track = {x + 44 * U + times, c.bar.y, c.sound.x - x - 54 * U - times, h};
    bool over = in(c.all, u.v->mouseX, u.v->mouseY) && timerMillis() - u.calmMs < 3000;
    c.shown = n->tag == T_AUDIO || c.f->paused || over || u.sliding == c.f || in(c.bar, u.v->mouseX, u.v->mouseY);
    return true;
}
static int share(int64_t a, int64_t b, int w) { return b > 0 ? static_cast<int>(a / 1000 * w / (b / 1000 + 1)) : 0; } // a of b, on a line of w
static void timeText(int64_t t, char* out, uint32_t cap) {
    if (t < 0 || t == FOREVER) { copyText(out, cap, "-:--"); return; }
    int s = static_cast<int>(t / 1000000);
    if (s >= 3600) formatText(out, cap, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60); else formatText(out, cap, "%d:%02d", s / 60, s % 60);
}
static void triangle(Surface& s, const Clip& c, int x, int y, int h, uint32_t rgb) { for (int i = 0; i < h * 7 / 8; i++) { int half = h / 2 - i * 4 / 7; if (half < 1) break; drawBox(s, c, x + i, y + h / 2 - half, 1, 2 * half, 0, rgb); } }
static void drawControls(Ui& u, Surface& s, Elem* only) {
    Page& p = u.built->page;
    int U = u.U;
    for (int i = 0; i < p.items.n; i++) {
        const Item& k = p.items.at[i];
        Controls c;
        if (k.kind != I_IMAGE || !k.node->player || (only && k.node != only) || !controlsOf(u, k, c)) continue;
        Clip a = {c.all.x < 0 ? 0 : c.all.x, c.all.y < u.barH ? u.barH : c.all.y, c.all.x + c.all.w > pageW(u) ? pageW(u) : c.all.x + c.all.w, c.all.y + c.all.h > u.h ? u.h : c.all.y + c.all.h};
        if (a.x0 >= a.x1 || a.y0 >= a.y1) continue;
        const Player& f = *c.f;
        bool audio = k.node->tag == T_AUDIO;
        int cx = c.all.x + c.all.w / 2, cy = c.all.y + c.all.h / 2;
        if (!audio && !f.show && !k.node->image) drawBox(s, a, c.all.x, c.all.y, c.all.w, c.all.h, 0, 0xFF141516);
        if (f.problem) {
            drawBox(s, a, c.all.x, c.all.y, c.all.w, c.all.h, audio ? 10 * U : 0, 0xF01D1F20);
            int size = 14 * U, room = a.x1 - a.x0 - 16 * U; // in lines that fit
            const char* t = f.problem;
            char line[128];
            int lines = 0;
            for (int turn = 0; turn < 2; turn++) { // count them, then draw them
                int y = cy - lines * 10 * U;
                for (t = f.problem; *t;) {
                    size_t end = 0, n = 0;
                    for (size_t k = 0; k < sizeof(line) - 1; k++) {
                        if (t[k] == ' ' || !t[k]) { line[k] = '\0'; if (end && width(line, size) > room) break; end = k; }
                        if (!t[k]) break;
                        line[k] = t[k];
                    }
                    if (!end) end = strlen(t) < sizeof(line) - 1 ? strlen(t) : sizeof(line) - 1;
                    for (; n < end; n++) line[n] = t[n];
                    line[n] = '\0';
                    if (turn) { word(s, a, cx - width(line, size) / 2, y, 20 * U, line, size, 0xFFFFFF); y += 20 * U; } else lines++;
                    t += end;
                    while (*t == ' ') t++;
                }
            }
            continue;
        }
        if (!audio && c.all.h > 130 * U && c.all.w > 130 * U) {
            if (f.paused && !f.waiting) { drawBox(s, a, cx - 32 * U, cy - 32 * U, 64 * U, 64 * U, 32 * U, 0xC01D1F20); triangle(s, a, cx - 10 * U, cy - 15 * U, 30 * U, 0xFFFFFFFF); }
            else if (f.waiting || f.ready < 3) { const char* t = "Loading..."; int w = width(t, 14 * U); drawBox(s, a, cx - w / 2 - 12 * U, cy - 14 * U, w + 24 * U, 28 * U, 14 * U, 0xC01D1F20); word(s, a, cx - w / 2, cy - 14 * U, 28 * U, t, 14 * U, 0xFFFFFF); }
        }
        if (!c.shown) continue;
        const Rect& b = c.bar;
        drawBox(s, a, b.x, b.y, b.w, b.h, audio ? 10 * U : 0, audio ? 0xFF1D1F20 : 0xC0141516);
        int my = b.y + b.h / 2;
        if (f.paused) triangle(s, a, c.play.x + 14 * U, my - 8 * U, 16 * U, 0xFFFFFFFF); else for (int q = 0; q < 2; q++) drawBox(s, a, c.play.x + (13 + q * 8) * U, my - 7 * U, 4 * U, 14 * U, U, 0xFFFFFFFF);
        if (c.track.x > b.x + 60 * U) { char t[40], e[16], n[16]; timeText(f.time, n, sizeof(n)); timeText(f.duration, e, sizeof(e)); formatText(t, sizeof(t), "%s / %s", n, e); word(s, a, b.x + 42 * U, b.y, b.h, t, 13 * U, 0xE6EAF0); }
        const Rect& r = c.track;
        if (r.w > 10 * U) {
            drawBox(s, a, r.x, my - 2 * U, r.w, 4 * U, 2 * U, 0xFF5F6365);
            bool known = f.duration > 0 && f.duration != FOREVER;
            if (known) {
                List<int64_t> got;
                playerRanges(f, -1, got);
                for (int q = 0; q + 1 < got.n; q += 2) { int x0 = share(got.at[q], f.duration, r.w), x1 = share(got.at[q + 1], f.duration, r.w); if (x1 > r.w) x1 = r.w; drawBox(s, a, r.x + x0, my - 2 * U, x1 - x0, 4 * U, 2 * U, 0xFF9A9E9F); }
                got.release();
                int at = share(f.time, f.duration, r.w);
                drawBox(s, a, r.x, my - 2 * U, at, 4 * U, 2 * U, MARK);
                drawBox(s, a, r.x + at - 6 * U, my - 6 * U, 12 * U, 12 * U, 6 * U, 0xFFFFFFFF);
            }
        }
        { // how loud
            int x = c.sound.x + 8 * U, loud = f.muted ? 0 : f.volume;
            drawBox(s, a, x, my - 3 * U, 4 * U, 6 * U, 0, 0xFFFFFFFF);
            for (int q = 0; q < 5 * U; q++) drawBox(s, a, x + 3 * U + q, my - 3 * U - q, 1, 6 * U + 2 * q, 0, 0xFFFFFFFF);
            if (!loud) word(s, a, x + 9 * U, b.y, b.h, "\xC3\x97", 14 * U, 0xFFFFFF); else { drawBox(s, a, x + 11 * U, my - 3 * U, 2 * U, 6 * U, U, 0xFFFFFFFF); if (loud > 128) drawBox(s, a, x + 15 * U, my - 6 * U, 2 * U, 12 * U, U, 0xFFFFFFFF); }
            if (c.level.w) { drawBox(s, a, c.level.x, my - 2 * U, c.level.w, 4 * U, 2 * U, 0xFF5F6365); drawBox(s, a, c.level.x, my - 2 * U, c.level.w * loud / 256, 4 * U, 2 * U, 0xFFFFFFFF); drawBox(s, a, c.level.x + c.level.w * loud / 256 - 5 * U, my - 5 * U, 10 * U, 10 * U, 5 * U, 0xFFFFFFFF); }
        }
        if (c.full.w) for (int q = 0; q < 4; q++) { int x = c.full.x + (q & 1 ? 25 : 9) * U, y = my + (q & 2 ? 6 : -8) * U; drawBox(s, a, q & 1 ? x - 6 * U : x, y, 6 * U + (q & 1 ? 2 * U : 0), 2 * U, 0, 0xFFFFFFFF); drawBox(s, a, x, q & 2 ? y - 4 * U : y, 2 * U, 6 * U, 0, 0xFFFFFFFF); }
    }
}
static void slideTo(Ui& u, const Controls& c) {
    Player& f = *c.f;
    int x = u.v->mouseX;
    if (u.slide == 0 && f.duration > 0 && f.duration != FOREVER && c.track.w > 0) { int d = x - c.track.x; d = d < 0 ? 0 : d > c.track.w ? c.track.w : d; playerSeek(f, f.duration / c.track.w * d); }
    else if (u.slide == 1 && c.level.w) { int d = x - c.level.x; d = d < 0 ? 0 : d > c.level.w ? c.level.w : d; f.volume = d * 256 / c.level.w; f.muted = !d; if (f.eventCount < 48) f.events[f.eventCount++] = "volumechange"; }
    u.filmDue = true;
}
static void playOrPause(Player& f) { f.touched = true; if (f.paused) playerPlay(f); else playerPause(f); }
static void hover(Ui& u);
static bool pressFilm(Ui& u, int x, int y, Elem* hit) { // true: it was for the controls of a film
    if (!u.built || !u.built->page.players) return false;
    Page& p = u.built->page;
    for (int i = 0; i < p.items.n; i++) {
        Controls c;
        if (!p.items.at[i].node || p.items.at[i].node != hit || !controlsOf(u, p.items.at[i], c) || !in(c.all, x, y)) continue;
        Player& f = *c.f;
        u.calmMs = timerMillis();
        if (c.shown && in(c.full, x, y)) fillWindow(u, p.filling ? nullptr : hit);
        else if (c.shown && in(c.sound, x, y)) { f.muted = !f.muted; if (!f.muted && !f.volume) f.volume = 128; if (f.eventCount < 48) f.events[f.eventCount++] = "volumechange"; }
        else if (c.shown && (in(c.track, x, y) || in(c.level, x, y))) { u.sliding = &f; u.slide = in(c.level, x, y); slideTo(u, c); }
        else playOrPause(f);
        u.dirty = true;
        return true;
    }
    return false;
}
static void slideFilm(Ui& u) {
    Page& p = u.built->page;
    for (int i = 0; i < p.items.n; i++) { Controls c; if (p.items.at[i].node && p.items.at[i].node->player == u.sliding && controlsOf(u, p.items.at[i], c)) { slideTo(u, c); return; } }
}
static void paintFrame(void* o, const Item& k, Surface& s, const Clip& c, int x, int y) {
    Ui& u = *static_cast<Ui*>(o);
    Frame* f = frameOf(u, k.node);
    if (!f || c.x0 >= c.x1 || c.y0 >= c.y1) return;
    Ui& i = *f->ui;
    i.spot = {x, y, k.w, k.h};
    if (!i.built || i.shown != now(i) || !i.visible) return;
    // Its own corner is 0, 0. Only what lies in the clip is touched, and that is on the surface.
    Surface in = {s.px + static_cast<ptrdiff_t>(y) * s.stride + x, k.w, k.h, s.stride};
    Clip v = {c.x0 - x, c.y0 - y, c.x1 - x, c.y1 - y};
    if (i.built->page.players) showFilms(i);
    paintPage(i.built->page, in, i.shown->scrollX + v.x0, i.shown->scroll + v.y0, v, i.focus);
    if (i.built->page.players) drawControls(i, in, nullptr);
    Rect t = thumb(i);
    const char* bars = attrOf(k.node, "scrolling");
    if (t.w && !(bars && *bars == 'n')) drawBox(in, v, t.x, t.y, t.w, t.h, 4 * i.U, 0xA0808080);
}
static Ui* listOwner(Ui& u) { if (u.list) return &u; for (Frame* f = u.frames; f; f = f->next) if (Ui* k = listOwner(*f->ui)) return k; return nullptr; }
static void drawList(Ui& u, Surface& s, const Clip& area) { // the choices of a list
    Rect b = u.listBox, at = placeOf(u);
    const int U = u.U, line = 26 * U;
    b.x += at.x; b.y += at.y;
    drawBox(s, area, b.x - U, b.y - U, b.w + 2 * U, b.h + 2 * U, 4 * U, 0xFF8A8E8F);
    drawBox(s, area, b.x, b.y, b.w, b.h, 3 * U, 0xFFFFFFFF);
    Clip c = {b.x, b.y < area.y0 ? area.y0 : b.y, b.x + b.w, b.y + b.h};
    for (int i = 0; i * line < b.h; i++) if (Elem* o = option(u.list, u.listTop + i)) {
        Buffer text;
        nodeText(o, text);
        bool on = u.listTop + i == u.listPick;
        if (on) drawBox(s, c, b.x, b.y + i * line, b.w, line, 0, PICKED);
        word(s, c, b.x + 10 * U, b.y + i * line, line, text.text(), 14 * U, on ? 0xFFFFFF : 0x1D1F20);
        text.release();
    }
}
static void drawTools(Ui& r, Surface& s);
static void drawChosen(Ui& r, Surface& s);
static bool toolsOpen(const Ui& r);
static void draw(Ui& u) {
    int w = u.v->wantW, h = u.v->wantH;
    if (!u.v->px || u.v->w != w || u.v->h != h) {
        uint32_t* p = static_cast<uint32_t*>(kmallocAny(static_cast<size_t>(w) * static_cast<size_t>(h) * 4));
        if (!p) return;
        kfree(u.v->px);
        u.v->px = p; u.v->w = w; u.v->h = h;
    }
    Surface s = {u.v->px, w, h, w};
    int U = u.U;
    Clip area = {0, u.barH, w, h};
    Doc* d = now(u);
    if (u.built && u.shown == d && u.visible) {
        Clip page = {0, u.barH, pageW(u), h};
        u.built->page.find = u.inFind && u.find.len ? u.find.text : nullptr;
        if (u.built->page.players) showFilms(u);
        paintPage(u.built->page, s, u.shown->scrollX, u.shown->scroll, page, u.focus);
        if (u.built->page.players) drawControls(u, s, nullptr);
        { uint32_t c = u.built->page.background; bool dark = ((c >> 16 & 255) * 3 + (c >> 8 & 255) * 6 + (c & 255)) / 10 < 110; drawBox(s, area, pageW(u), u.barH, w - pageW(u), pageH(u), 0, dark ? 0xFF25282A : 0xFFECECE8); }
        Rect t = thumb(u);
        if (t.w) drawBox(s, area, t.x, t.y, t.w, t.h, 4 * U, u.dragging >= 0 ? 0xFF7E8283 : 0xFFAEB1AE);
    } else {
        drawBox(s, area, 0, u.barH, w, pageH(u), 0, 0xFF000000 | ui::BODY);
        const char* t = !d || (d->state != DOC_LOADING && u.visible) ? "" : !torModeActive() ? "Loading..." : isOnion(d->site) ? "Meeting the onion site... the first one takes longer" : torModeReady() || d->bytes ? "Loading through Tor..." : "Finding a way through Tor...";
        word(s, area, (w - width(t, 18 * U)) / 2, u.barH + pageH(u) / 3, 30 * U, t, 18 * U, SOFT);
    }
    if (Ui* l = listOwner(u)) drawList(*l, s, area);
    auto strip = [&](int x, int y, const char* t, uint32_t back, uint32_t ink) { int bw = width(t, 13 * U) + 18 * U; if (bw > w - 40 * U) bw = w - 40 * U; if (x < 0) x = w - bw - 20 * U; Clip c = {x, y, x + bw - 6 * U, y + 26 * U}; drawBox(s, area, x, y, bw, 26 * U, 6 * U, back); word(s, c, x + 9 * U, y, 26 * U, t, 13 * U, ink); };
    if (!u.parent && refusesTor(d)) { const Rect k = leaveRect(u); drawBox(s, area, k.x, k.y, k.w, k.h, 6 * U, PICKED); word(s, area, k.x + 14 * U, k.y, k.h, LEAVE, 14 * U, 0xFFFFFF); }
    if (u.hint[0]) strip(6 * U, h - 32 * U, u.hint, 0xF0000000 | ui::PANEL, INK);
    if (u.noteMs) strip(-1, h - 34 * U, u.note, PICKED, 0xFFFFFF);
    if (u.inFind) {
        int bw = 330 * U, x = w - bw - 24 * U, y = u.barH + 8 * U;
        drawBox(s, area, x, y, bw, 38 * U, 5 * U, 0xFF000000 | ui::EDGE); drawBox(s, area, x + U, y + U, bw - 2 * U, 36 * U, 4 * U, BAR);
        char t[1100];
        formatText(t, sizeof(t), "Find: %s", u.find.text);
        Clip c = {x, y, x + bw - 10 * U, y + 38 * U};
        word(s, c, x + 12 * U, y, 38 * U, t, 15 * U, ui::STRONG);
        drawBox(s, c, x + 13 * U + width(t, 15 * U), y + 9 * U, U, 20 * U, 0, MARK);
    }
    if (toolsOpen(u)) { drawChosen(u, s); u.dirty = false; drawTools(u, s); } else u.dirty = false;
    drawBar(u, s);
    u.v->changed = true;
    u.filmDue = false;
}

// Only the films, when nothing else has changed.
static void drawFilms(Ui& u) {
    u.filmDue = false;
    if (!u.built || !u.visible || u.dirty || !u.v->px || u.v->w != u.w || u.v->h != u.h || u.v->wantW != u.w || u.v->wantH != u.h) return;
    if (u.list || u.noteMs || u.hint[0] || u.inFind || toolsOpen(u)) { u.dirty = true; return; }
    showFilms(u);
    Page& p = u.built->page;
    Surface s = {u.v->px, u.v->w, u.v->h, u.v->w};
    for (int i = 0; i < p.items.n; i++) {
        const Item& k = p.items.at[i];
        if (k.kind != I_IMAGE || !k.node->player) continue;
        int x = k.x - u.shown->scrollX, y = k.y - u.shown->scroll + u.barH;
        Clip c = {x < 0 ? 0 : x, y < u.barH ? u.barH : y, x + k.w > pageW(u) ? pageW(u) : x + k.w, y + k.h > u.h ? u.h : y + k.h};
        if (c.x0 >= c.x1 || c.y0 >= c.y1) continue;
        paintPage(p, s, u.shown->scrollX + c.x0, u.shown->scroll + c.y0 - u.barH, c, u.focus);
        drawControls(u, s, k.node);
        u.v->changed = true;
    }
}
static void drawInner(Ui& r, Ui& u) { // the films of the pages inside: that piece of the window anew
    for (Frame* f = u.frames; f; f = f->next) {
        Ui& c = *f->ui;
        drawInner(r, c);
        if (!c.filmDue) continue;
        c.filmDue = false;
        if (!r.built || !r.visible || r.dirty || !r.v->px || r.v->w != r.w || r.v->h != r.h || !c.built || !c.shown) continue;
        if (listOwner(r) || r.noteMs || r.hint[0] || r.inFind || toolsOpen(r)) { r.dirty = true; continue; }
        Surface s = {r.v->px, r.v->w, r.v->h, r.v->w};
        const Rect at = placeOf(c);
        for (int i = 0; i < c.built->page.items.n; i++) {
            const Item& k = c.built->page.items.at[i];
            if (k.kind != I_IMAGE || !k.node->player) continue;
            int x = k.x - c.shown->scrollX, y = k.y - c.shown->scroll;
            auto cut = [](int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; };
            Clip v = {at.x + cut(x, 0, c.w), at.y + cut(y, 0, c.h), at.x + cut(x + k.w, 0, c.w), at.y + cut(y + k.h, 0, c.h)};
            v = {cut(v.x0, 0, pageW(r)), cut(v.y0, r.barH, r.h), cut(v.x1, 0, pageW(r)), cut(v.y1, r.barH, r.h)};
            if (v.x0 >= v.x1 || v.y0 >= v.y1) continue;
            paintPage(r.built->page, s, r.shown->scrollX + v.x0, r.shown->scroll + v.y0 - r.barH, v, r.focus);
            r.v->changed = true;
        }
    }
}

// ---- What a click does ----
static Elem* elementAt(Ui& u, int x, int y) {
    if (!u.built || u.shown != now(u) || y < u.barH || x >= pageW(u)) return nullptr;
    const Page& p = u.built->page;
    x += u.shown->scrollX;
    y += u.shown->scroll - u.barH;
    return itemAt(p, x, y);
}
static bool isType(const Elem* n, const char* type) { const char* t = attrOf(n, "type"); return t && sameNoCase(t, type); }
static bool isText(const Elem* n) { return n->tag == T_TEXTAREA || (n->tag == T_INPUT && !isType(n, "submit") && !isType(n, "button") && !isType(n, "reset") && !isType(n, "image") && !isType(n, "checkbox") && !isType(n, "radio") && !isType(n, "hidden") && !isType(n, "file") && !isType(n, "range") && !isType(n, "color")); }
static Elem* byId(Page& p, const char* id) { for (Elem* n = p.html; n; n = nextNode(n, p.html)) if (n->id && strcmp(n->id, id) == 0) return n; return nullptr; }
// What reacts at this place: a link, a field, a button, a label, a summary.
static Elem* active(Elem* n) { for (; n; n = shownParent(n)) if ((n->tag == T_A && attrOf(n, "href")) || n->tag == T_INPUT || n->tag == T_TEXTAREA || n->tag == T_SELECT || n->tag == T_BUTTON || n->tag == T_LABEL || n->tag == T_SUMMARY) return n; return nullptr; }
static Elem* formOf(Page& p, Elem* n) { if (const char* id = attrOf(n, "form")) return byId(p, id); for (; n; n = outer(n)) if (n->tag == T_FORM) return n; return nullptr; }

static Ui* byName(Ui& u, const char* name) { for (Frame* f = u.frames; f; f = f->next) { const char* n = attrOf(f->n, "name"); if (n && !strcmp(n, name)) return f->ui; if (Ui* k = byName(*f->ui, name)) return k; } return nullptr; }
static Ui* aim(Ui& u, const char* target, bool* aside) { // where a link or form with this target goes
    if (!target || !*target || sameNoCase(target, "_self")) return &u;
    if (sameNoCase(target, "_top")) return &rootOf(u);
    if (sameNoCase(target, "_parent")) return u.parent ? u.parent : &u;
    if (Ui* k = byName(rootOf(u), target)) return k;
    if (u.parent) *aside = true; // a new window: for the page itself this one does
    return &u;
}
static void askSubmit(Ui& u, Elem* form, Elem* by) { if (fire(u, form, "submit", 'e', true, true)) submit(u, form, by); }
static void submit(Ui& u, Elem* form, Elem* by) {
    Page& p = u.built->page;
    if (now(u)->internal) { // the search field of the home page works like the address line
        for (Elem* n = form->first; n; n = nextNode(n, form)) if (n->tag == T_INPUT && isText(n)) { if (Field* f = fieldOf(p, n)) { char t[sizeof(f->text)]; copyText(t, sizeof(t), f->text); goTyped(u, t); } return; }
        return;
    }
    const char *method = attrOf(form, "method"), *action = by && attrOf(by, "formaction") ? attrOf(by, "formaction") : attrOf(form, "action"), *coding = attrOf(form, "enctype");
    bool post = method && sameNoCase(method, "post"), parts = post && coding && sameNoCase(coding, "multipart/form-data");
    static const char EDGE[] = "----geckoformboundary7d1f5b2a90c84e63";
    Buffer q;
    auto add = [&](const char* name, const char* value, size_t n) {
        if (parts) { appendFormat(q, "--%s\r\nContent-Disposition: form-data; name=\"%s\"\r\n\r\n", EDGE, name); q.append(value, n); q.append("\r\n"); return; }
        if (q.len) q.append("&");
        urlEncode(q, name, strlen(name), true); q.append("="); urlEncode(q, value, n, true);
    };
    for (Elem* n = p.html; n; n = nextNode(n, p.html)) {
        if ((n->tag != T_INPUT && n->tag != T_SELECT && n->tag != T_TEXTAREA && n->tag != T_BUTTON) || formOf(p, n) != form) continue;
        const char *name = attrOf(n, "name"), *value = attrOf(n, "value");
        if (!name || !*name || attrOf(n, "disabled")) continue;
        bool button = n->tag == T_BUTTON || isType(n, "submit") || isType(n, "button") || isType(n, "reset") || isType(n, "image");
        if (button) { if (n == by) add(name, value ? value : "", value ? strlen(value) : 0); continue; }
        if (isType(n, "file")) { if (parts) add(name, "", 0); continue; }
        Field* f = fieldOf(p, n);
        if (!f) continue;
        if (n->tag == T_SELECT) {
            Elem* o = option(n, f->chosen);
            if (!o) continue;
            Buffer text;
            const char* v = attrOf(o, "value");
            if (!v) nodeText(o, text);
            add(name, v ? v : text.text(), v ? strlen(v) : text.len);
            text.release();
        } else if (isType(n, "checkbox") || isType(n, "radio")) { if (f->checked) add(name, value ? value : "on", value ? strlen(value) : 2); }
        else if (!f->changed) { const char* v = n->tag == T_TEXTAREA ? n->first ? n->first->text : "" : value ? value : ""; add(name, v, strlen(v)); } // may be longer than a field holds
        else add(name, f->text, f->len);
    }
    if (parts) appendFormat(q, "--%s--\r\n", EDGE);
    char* url = static_cast<char*>(kmallocAny(URL_MAX_LEN));
    Doc* d = now(u);
    bool aside = false;
    Ui& to = *aim(u, by && attrOf(by, "formtarget") ? attrOf(by, "formtarget") : attrOf(form, "target"), &aside);
    if (u.dom && action && startsWith(action, "javascript:")) domJump(*u.dom, action);
    else if (!url || !urlJoin(d->internal ? nullptr : baseOf(d, p), action ? action : d->url, url, URL_MAX_LEN) || !startsWith(url, "http")) tell(u, "This form needs scripts, which are switched off");
    else if (post) go(aside ? rootOf(u) : to, url, &q, parts ? "multipart/form-data; boundary=----geckoformboundary7d1f5b2a90c84e63" : "application/x-www-form-urlencoded");
    else {
        if (char* c = const_cast<char*>(findText(url, "#"))) *c = '\0';
        if (char* c = const_cast<char*>(findText(url, "?"))) *c = '\0';
        size_t n = strlen(url);
        if (n + q.len + 2 > URL_MAX_LEN) tell(u, "Too much text for this form");
        else { url[n] = '?'; memcpy(url + n + 1, q.text(), q.len + 1); if (aside) deskBrowser(url, !torModeActive()); else go(to, url); }
    }
    q.release();
    kfree(url);
}
static void action(Ui& u, const char* a) { // links of our own pages
    Doc* d = now(u);
    if (u.parent) return;
    if (strcmp(a, "privacy") == 0) internalPage(u, "privacy");
    else if (strcmp(a, "home") == 0) internalPage(u, "home");
    else if (strcmp(a, "back") == 0) step(u, -1);
    else if (strcmp(a, "reload") == 0) reload(u);
    else if (strcmp(a, "save") == 0) saveFile(u);
    else if (strcmp(a, "saveopen") == 0) saveFile(u, true);
    else if (strcmp(a, "downloads") == 0) internalPage(u, "downloads");
    else if (startsWith(a, "unmark/")) { addBookmark(u, a + 7); internalPage(u, "home", true); }
    else if (strcmp(a, "folder") == 0 || startsWith(a, "open/")) {
        char dir[280], path[440];
        downloads(dir);
        if (a[0] == 'f') { deskOpen(dir); return; }
        formatText(path, sizeof(path), "%s/%s", dir, a + 5);
        if (!findText(a + 5, "/")) deskOpen(path);
    } else if (strcmp(a, "block") == 0) { // for the site this page is about
        if (d && d->internal && u.b.at > 0) { step(u, -1); d = now(u); }
        if (!d || !d->site[0]) return;
        blockerSwitch(u.b, d->site);
        tell(u, blockerOff(u.b, d) ? "The blocker is off for this site" : "The blocker is on for this site");
        reload(u);
    }
    else if (strcmp(a, "identity") == 0) { identity(u); tell(u, "New identity: nothing from before is left"); }
    else if (strcmp(a, "way-tor") == 0 || strcmp(a, "way-normal") == 0) chooseWay(u, a[4] == 't');
    else if (strcmp(a, "tor") == 0) useTor(u, true);
    else if (strcmp(a, "direct") == 0) useTor(u, false);
    else if (strcmp(a, "scripts") == 0 || strcmp(a, "noscripts") == 0) { u.b.scripts = a[0] == 's'; internalPage(u, "privacy", true); }
    else if (strcmp(a, "pictures") == 0 || strcmp(a, "nopictures") == 0) { u.b.pictures = a[0] == 'p'; internalPage(u, "privacy", true); }
    else if (strcmp(a, "circuit") == 0) {
        if (d && d->internal && u.b.at > 0) { step(u, -1); d = now(u); }
        if (!d || !d->site[0]) return;
        rng_bytes(reinterpret_cast<uint8_t*>(&u.b.identity), 4); // other numbers for all sites; the cookies stay
        torModeForget(u.b.id);
        reload(u);
    } else if (strcmp(a, "plain") == 0 && d) {
        copyText(u.b.plainSite, sizeof(u.b.plainSite), d->site);
        char* t = copyOf(d->url);
        const char* rest = t ? findText(t, "://") : nullptr;
        if (rest) formatText(d->url, sizeof(d->url), "http%s", rest);
        kfree(t);
        d->allowPlain = true;
        reload(u);
    }
}
static void follow(Ui& u, const char* href, bool aside, const char* target = nullptr, bool keep = false) {
    Doc* d = now(u);
    if (!d) return;
    bool own = d->internal || d->state != DOC_READY || !d->html;
    if (startsWith(href, "browser:")) { if (own) action(u, href + 8); return; } // sites have no say in this
    char* url = static_cast<char*>(kmallocAny(URL_MAX_LEN));
    if (!url) return;
    if (!urlJoin(d->internal ? nullptr : baseOf(d, u.built->page), href, url, URL_MAX_LEN)) tell(u, "This address cannot be opened");
    else if (startsWith(url, "javascript:")) { if (u.dom) domJump(*u.dom, href); else tell(u, "This needs scripts, which are switched off"); }
    else if (!startsWith(url, "http")) { char note[160]; formatText(note, sizeof(note), "Not opened: %.120s", url); tell(u, note); }
    else {
        const char *f = findText(url, "#"), *g = findText(d->url, "#");
        size_t n = f ? static_cast<size_t>(f - url) : 0, m = g ? static_cast<size_t>(g - d->url) : strlen(d->url);
        cleanUrl(url, URL_MAX_LEN);
        if (f && n == m && memcmp(url, d->url, n) == 0) { if (u.dom && u.shown == d) domJump(*u.dom, url); else toFragment(u, url); }
        else {
            Ui& to = *aim(u, target, &aside);
            if (aside) deskBrowser(url, !torModeActive()); // the new tab goes the same way
            else go(to, url, nullptr, nullptr, keep);
        }
    }
    kfree(url);
}
static void pickOption(Ui& u, int k) {
    Elem* n = u.list;
    if (!u.list || !option(u.list, k)) return;
    Field* was = fieldOf(u.built->page, n);
    bool other = was && was->chosen != k;
    if (Field* f = fieldOf(u.built->page, u.list)) { f->chosen = static_cast<uint16_t>(k); f->changed = true; }
    u.list = nullptr;
    u.dirty = true;
    if (other) changed(u, n);
}
static void openList(Ui& u, Elem* n) {
    int count = 0;
    while (option(n, count)) count++;
    if (!count) return;
    const Page& p = u.built->page;
    for (int i = 0; i < p.items.n; i++) if (p.items.at[i].node == n && p.items.at[i].kind == I_FIELD) {
        const Item& k = p.items.at[i];
        int line = 26 * u.U, x = k.x - u.shown->scrollX, y = k.y + k.h - u.shown->scroll + u.barH + 4 * u.U, up = placeOf(u).y, room = (rootOf(u).h - up - y - 10 * u.U) / line;
        if (room < 4) { y -= (count < 10 ? count : 10) * line + k.h + 8 * u.U; if (y + up < rootOf(u).barH) y = rootOf(u).barH - up; room = 10; }
        int lines = count < room ? count : room;
        u.list = n;
        u.listPick = fieldOf(u.built->page, n)->chosen;
        u.listTop = u.listPick >= lines ? u.listPick - lines + 1 : 0;
        u.listBox = {x, y, k.w + 30 * u.U, lines * line};
        u.dirty = true;
        return;
    }
}
static bool isBox(const Elem* n) { return n->tag == T_INPUT && (isType(n, "checkbox") || isType(n, "radio")); }
static void toggle(Ui& u, Elem* n) {
    Page& p = u.built->page;
    Field* f = fieldOf(p, n);
    if (!f) return;
    if (isType(n, "radio")) {
        const char* name = attrOf(n, "name");
        for (Elem* k = p.html; k && name; k = nextNode(k, p.html)) if (k->tag == T_INPUT && isType(k, "radio") && attrOf(k, "name") && strcmp(attrOf(k, "name"), name) == 0 && formOf(p, k) == formOf(p, n)) if (Field* o = fieldOf(p, k)) o->checked = false;
        f->checked = true;
    } else f->checked = !f->checked;
    n->stale |= C_TREE;
    if (n->parent) staleKids(n->parent);
    if (isType(n, "radio") && formOf(p, n)) formOf(p, n)->stale |= C_TREE;
    u.restyle = true; // menus without scripts work this way
}
// A click of the user: scripts hear of it first and may keep what it does by itself.
static void clickOn(Ui& u, Elem* target, bool aside, int x, int y, int detail) {
    Elem* n = active(target);
    if (!u.dom) { if (n) activate(u, n, aside); return; }
    if (n && attrOf(n, "disabled")) return;
    if (n && isBox(n)) { // it has changed already when they hear of it
        Page& p = u.built->page;
        Field* f = fieldOf(p, n);
        if (!f) return;
        bool was = f->checked, radio = isType(n, "radio");
        Elem* before = nullptr;
        const char* name = attrOf(n, "name");
        if (radio && name) for (Elem* k = p.html; k; k = nextNode(k, p.html)) if (k->field && k->field->checked && k->tag == T_INPUT && isType(k, "radio") && attrOf(k, "name") && strcmp(attrOf(k, "name"), name) == 0 && formOf(p, k) == formOf(p, n)) before = k;
        toggle(u, n);
        bool is = f->checked;
        if (!fire(u, target, "click", 'm', true, true, x, y, 0, detail)) { f->checked = was; if (before && before != n) before->field->checked = true; }
        else if (was != is) changed(u, n);
        return;
    }
    if (!fire(u, target, aside ? "auxclick" : "click", 'm', true, true, x, y, aside ? 1 : 0, detail)) return;
    n = active(target);
    if (n) activate(u, n, aside);
}
static void activate(Ui& u, Elem* n, bool aside) {
    Page& p = u.built->page;
    if (n->tag == T_LABEL) {
        const char* id = attrOf(n, "for");
        Elem* to = id ? byId(p, id) : nullptr;
        for (Elem* k = n->first; k && !to; k = nextNode(k, n)) if (k->tag == T_INPUT || k->tag == T_SELECT || k->tag == T_TEXTAREA) to = k;
        if (!to || to->tag == T_LABEL) return;
        if (u.dom) { if (isText(to)) setFocus(u, to); clickOn(u, to, false, 0, u.barH, 0); return; }
        n = to;
    }
    u.dirty = true;
    if (n->tag == T_A) { if (!u.dom) setFocus(u, n); follow(u, attrOf(n, "href"), aside, attrOf(n, "target"), attrOf(n, "download") != nullptr); return; }
    if (n->tag == T_SUMMARY) { if (n->parent && n->parent->tag == T_DETAILS) { n->parent->open = !n->parent->open; n->parent->wanted = true; n->parent->stale |= C_TREE; u.restyle = true; } return; }
    if (attrOf(n, "disabled")) return;
    if (n->tag == T_SELECT) { setFocus(u, n); openList(u, n); return; }
    if (isText(n)) { setFocus(u, n); fieldOf(p, n); return; }
    if (isBox(n)) { toggle(u, n); return; }
    if (n->tag == T_BUTTON || n->tag == T_INPUT) {
        if (n->parent) for (Elem* k = shownParent(n); k; k = shownParent(k)) if (k->tag == T_A && attrOf(k, "href")) { follow(u, attrOf(k, "href"), aside); return; }
        Elem* form = formOf(p, n);
        if (form && !isType(n, "button") && !isType(n, "reset")) askSubmit(u, form, n);
        else if (form && isType(n, "reset")) { if (fire(u, form, "reset", 'e', true, true)) { for (Elem* k = form->first; k; k = nextNode(k, form)) if (k->field) k->field = nullptr; u.restyle = true; } }
        else if (!u.dom) tell(u, "This button needs scripts, which are switched off");
    }
}
static bool editKey(Field& f, char key, bool lines) { // true: used
    uint8_t k = static_cast<uint8_t>(key);
    auto back = [&](uint16_t i) { while (i && (f.text[--i] & 0xC0) == 0x80) {} return i; };
    auto on = [&](uint16_t i) { if (i < f.len) i++; while (i < f.len && (f.text[i] & 0xC0) == 0x80) i++; return i; };
    auto cut = [&](uint16_t from, uint16_t to) { memmove(f.text + from, f.text + to, static_cast<size_t>(f.len - to) + 1); f.len = static_cast<uint16_t>(f.len - (to - from)); f.cursor = from; f.changed = true; };
    if (k == KEY_LEFT) f.cursor = back(f.cursor);
    else if (k == KEY_RIGHT) f.cursor = on(f.cursor);
    else if (k == KEY_HOME) f.cursor = 0;
    else if (k == KEY_END) f.cursor = f.len;
    else if (key == '\b') { if (f.cursor) cut(back(f.cursor), f.cursor); }
    else if (k == KEY_DEL) { if (f.cursor < f.len) cut(f.cursor, on(f.cursor)); }
    else if (k == KEY_CTRL + 21) cut(0, f.cursor);
    else if ((k >= ' ' && k < 0x7F) || (lines && key == '\n')) {
        if (f.len + 1u < sizeof(f.text)) { memmove(f.text + f.cursor + 1, f.text + f.cursor, static_cast<size_t>(f.len - f.cursor) + 1); f.text[f.cursor++] = key; f.len++; f.changed = true; }
    } else return false;
    return true;
}
static void nextFocus(Ui& u) {
    if (!u.built) return;
    Page& p = u.built->page;
    Elem *n = u.focus ? nextNode(u.focus, p.html) : p.html, *first = nullptr;
    for (int round = 0; round < 2 && !first; round++, n = p.html) for (; n && !first; n = nextNode(n, p.html)) if (active(n) == n && n->tag != T_LABEL && n->style && n->style->display != D_NONE && !isType(n, "hidden")) first = n;
    setFocus(u, first);
    if (!first) return;
    if (isText(first)) fieldOf(p, first);
    for (int i = 0; i < p.items.n; i++) { // where it is shown
        const Elem* k = p.items.at[i].node;
        while (k && k != first) k = k->parent;
        if (!k) continue;
        int y = p.items.at[i].y;
        if (y < u.shown->scroll || y > u.shown->scroll + pageH(u) - 40 * u.U) scrollTo(u, y - pageH(u) / 3);
        if (elementOf(p.items.at[i].node) == first) u.focus = p.items.at[i].node;
        break;
    }
    u.dirty = true;
}
static void findNext(Ui& u) {
    if (!u.built || !u.find.len) return;
    for (uint16_t i = 0; i < u.find.len; i++) u.find.text[i] = lowerChar(u.find.text[i]);
    const Page& p = u.built->page;
    for (int round = 0; round < 2; round++) for (int i = 0; i < p.items.n; i++) {
        const Item& k = p.items.at[i];
        if (k.kind != I_TEXT || (!round && k.y <= u.shown->scroll + pageH(u) / 3)) continue;
        for (uint32_t q = 0; q + u.find.len <= k.len; q++) {
            uint32_t m = 0;
            while (m < u.find.len && lowerChar(k.text[q + m]) == u.find.text[m]) m++;
            if (m == u.find.len) { scrollTo(u, k.y - pageH(u) / 3); u.dirty = true; return; }
        }
    }
    tell(u, "Not found on this page");
}
static void pageKey(Ui& u, char key);
static void innerKey(Ui& u, char key);
#include "devtools.inc"
static bool toolsOpen(const Ui& r) { return r.tools && r.tools->open; }
static void onKey(Ui& u, char key) {
    uint8_t k = static_cast<uint8_t>(key);
    if (toolKey(u, key)) return;
    if (k == KEY_RESIZED) return;
    if (k == KEY_CTRL + 12) { u.inAddress = u.all = true; u.inFind = false; Doc* d = now(u); setField(u.address, d && !d->internal ? d->url : ""); u.dirty = true; return; }
    if (k == KEY_CTRL + 22) { const Ui* in = &u; while (in->inner) in = in->inner; const char* tag = !u.inAddress && !u.inFind && in->focus ? in->focus->name : ""; deskPaste(!sameNoCase(tag, "input") && tag[0]); return; } // paste
    if (k == KEY_CTRL + 18) { reload(u); return; }
    if (k == KEY_CTRL + 17) { u.quit = true; return; }
    if (k == KEY_CTRL + 6) { setFocus(u, nullptr); u.inFind = true; u.inAddress = false; u.dirty = true; return; }
    if (k == KEY_CTRL + 4) { addBookmark(u); return; }
    if (k == KEY_CTRL + 14) { action(u, "identity"); return; }
    if (k == KEY_CTRL + 10) { internalPage(u, "downloads"); return; }
    if (k == KEY_CTRL + 19) { saveFile(u); return; }
    if (k == KEY_WORD_LEFT && !u.inAddress && !u.focus) { step(u, -1); return; }
    if (k == KEY_WORD_RIGHT && !u.inAddress && !u.focus) { step(u, 1); return; }
    if (k == KEY_BACK || k == KEY_FORWARD) { step(u, k == KEY_BACK ? -1 : 1); return; }
    if (k == KEY_BIGGER || k == KEY_SMALLER || k == KEY_USUAL) {
        int z = k == KEY_USUAL ? 100 * u.U : k == KEY_BIGGER ? u.zoom * 115 / 100 : u.zoom * 100 / 115;
        if (z >= 40 && z <= 500) { u.zoom = z; u.restyle = true; }
        return;
    }
    if (key == 27) {
        Ui* full = &u;                  // the innermost that fills the window
        while (full->built && full->built->page.filling && full->built->page.filling->framed) { Frame* f = frameOf(*full, full->built->page.filling); if (!f || !f->ui->built || !f->ui->built->page.filling) break; full = f->ui; }
        if (Ui* l = listOwner(u)) l->list = nullptr;
        else if (full != &u) { if (full->dom) domMedia(*full->dom, nullptr); if (full->built->page.filling) fillWindow(*full, nullptr); }
        else if (u.built && u.built->page.filling) { if (u.dom) domMedia(*u.dom, nullptr); if (u.built->page.filling) fillWindow(u, nullptr); }
        else if (u.inFind) u.inFind = false;
        else if (u.inAddress) { u.inAddress = false; showAddress(u); }
        else if (u.inner) { Ui* k = u.inner; while (k->inner) k = k->inner; if (fireKey(*k, "keydown", key)) setFocus(*k, nullptr); }
        else if (!fireKey(u, "keydown", key)) {}
        else if (u.focus) setFocus(u, nullptr);
        else if (Doc* d = now(u)) if (busy(d)) { stopDoc(d); if (d->state == DOC_LOADING) { d->state = DOC_FAILED; copyText(d->problem, sizeof(d->problem), "You stopped it"); u.again = true; } }
        u.dirty = true;
        return;
    }
    if (u.inAddress) {
        if (key == '\n') { char t[sizeof(u.address.text)]; copyText(t, sizeof(t), u.address.text); u.inAddress = false; goTyped(u, t); return; }
        if (u.all) { bool types = (k >= ' ' && k < 0x7F) || key == '\b' || k == KEY_DEL; if (types) setField(u.address, ""); u.all = false; if (key == '\b' || k == KEY_DEL) { u.dirty = true; return; } }
        editKey(u.address, key, false);
        u.dirty = true;
        return;
    }
    if (u.inFind) { if (key == '\n') findNext(u); else editKey(u.find, key, false); u.dirty = true; return; }
    innerKey(u, key);
}
static void innerKey(Ui& u, char key) { // for the page, or the one in it that has the focus
    const uint8_t k = static_cast<uint8_t>(key);
    if (u.inner) { innerKey(*u.inner, key); return; }
    if (u.list) {
        if (k == KEY_DOWN && option(u.list, u.listPick + 1)) u.listPick++;
        else if (k == KEY_UP && u.listPick) u.listPick--;
        else if (key == '\n') { pickOption(u, u.listPick); return; }
        int lines = u.listBox.h / (26 * u.U);
        if (u.listPick < u.listTop) u.listTop = u.listPick;
        if (u.listPick >= u.listTop + lines) u.listTop = u.listPick - lines + 1;
        u.dirty = true;
        return;
    }
    did(u);
    bool wanted = fireKey(u, "keydown", key);
    if (wanted && (key == '\n' || (k >= ' ' && k < 0x7F))) wanted = fireKey(u, "keypress", key);
    if (wanted) pageKey(u, key);
    fireKey(u, "keyup", key);
}
static void pageKey(Ui& u, char key) { // what the key does by itself
    uint8_t k = static_cast<uint8_t>(key);
    if (k == ' ' && u.built && u.built->page.filling && u.built->page.filling->player && !u.dom) { playOrPause(*u.built->page.filling->player); return; }
    int page = pageH(u) * 9 / 10;
    if (key == '\t') { nextFocus(u); return; }
    if (u.focus && u.built) {
        Elem* n = active(u.focus);
        if (n && isText(n)) {
            Field* f = fieldOf(u.built->page, n);
            if (key == '\n' && n->tag != T_TEXTAREA) { if (Elem* form = formOf(u.built->page, n)) { Elem* by = nullptr; for (Elem* q = form->first; q && !by; q = nextNode(q, form)) if (isType(q, "submit") || (q->tag == T_BUTTON && !isType(q, "button") && !isType(q, "reset"))) by = q; if (u.typed) { u.typed = false; fire(u, n, "change", 'e'); } if (by && u.dom) clickOn(u, by, false, 0, u.barH, 0); else askSubmit(u, form, by); } return; }
            uint16_t len = f ? f->len : 0;
            if (attrOf(n, "readonly") || attrOf(n, "disabled")) f = nullptr;
            if (f && editKey(*f, key, n->tag == T_TEXTAREA)) { u.dirty = true; if (f->len != len) { u.typed = true; fire(u, n, "input", 'i'); } return; }
        } else if (n && (key == '\n' || (key == ' ' && n->tag != T_A))) { clickOn(u, n, false, 0, u.barH, 0); return; }
    }
    if (!u.shown) return;
    int y = u.shown->scroll;
    if (k == KEY_DOWN) scrollTo(u, y + 60 * u.U);
    else if (k == KEY_UP) scrollTo(u, y - 60 * u.U);
    else if (k == KEY_PGDN || key == ' ') scrollTo(u, y + page);
    else if (k == KEY_PGUP) scrollTo(u, y - page);
    else if (k == KEY_HOME) scrollTo(u, 0);
    else if (k == KEY_END) scrollTo(u, most(u));
    else if (k == KEY_LEFT || k == KEY_RIGHT) { int x = u.shown->scrollX + (k == KEY_LEFT ? -80 : 80) * u.U, end = u.built ? u.built->page.wide - pageW(u) : 0; u.shown->scrollX = x < 0 || end < 0 ? 0 : x > end ? end : x; u.dirty = true; }
    else if (key == '\b') step(u, -1);
}
static void onPress(Ui& u, int button, int x, int y) {
    u.dirty = true;
    if (!u.parent && !button && refusesTor(now(u)) && in(leaveRect(u), x, y)) { leaveTor(u); return; }
    if (!u.parent && toolPress(u, button, x, y)) return;
    if (!u.parent) if (Ui* l = listOwner(u)) if (l != &u) { Rect at = placeOf(*l); onPress(*l, button, x - at.x, y - at.y); return; }
    if (u.list) { if (in(u.listBox, x, y)) pickOption(u, u.listTop + (y - u.listBox.y) / (26 * u.U)); else u.list = nullptr; return; }
    bool wasAddress = u.inAddress;
    u.inAddress = false;
    if (y < u.barH) {
        for (int i = 0; i < BUTTONS; i++) if (in(u.at[i], x, y)) switch (i) {
            case B_BACK: step(u, -1); return;
            case B_FORWARD: step(u, 1); return;
            case B_RELOAD: if (now(u) && busy(now(u))) onKey(u, 27); else reload(u); return;
            case B_HOME: internalPage(u, "home"); return;
            case B_FIELD: if (!wasAddress) onKey(u, static_cast<char>(KEY_CTRL + 12)); else { u.inAddress = true; u.all = false; int at = x - u.at[B_FIELD].x - 12 * u.U; uint16_t n = 0; while (n < u.address.len && textWidth(u.address.text, n + 1u, 15 * u.U, 0, true) <= at) n++; u.address.cursor = n; } return;
            case B_SHIELD: internalPage(u, "privacy"); return;
            case B_IDENTITY: action(u, "identity"); return;
            case B_MARK: addBookmark(u); return;
            case B_TOOLS: toolToggle(u); return;
            default: break;
        }
        return;
    }
    showAddress(u);
    if (x >= pageW(u)) {
        Rect t = thumb(u);
        if (!t.w) return;
        if (y >= t.y && y < t.y + t.h) u.dragging = y - t.y; else scrollTo(u, u.shown->scroll + (y < t.y ? -1 : 1) * pageH(u) * 9 / 10);
        return;
    }
    Elem *hit = elementOf(elementAt(u, x, y)), *n = active(hit);
    did(u);
    if (Frame* f = hit && hit->framed ? frameOf(u, hit) : nullptr) { // it is for the page in there
        Ui* c = f->ui;
        if (u.inner && u.inner != c) setFocus(*u.inner, nullptr);
        setFocus(u, hit);
        u.inner = u.pressedIn = c;
        onPress(*c, button, x - c->spot.x, y - c->spot.y);
        return;
    }
    if (u.inner) { setFocus(*u.inner, nullptr); u.inner = nullptr; }
    if (u.dom && !hit && u.shown == now(u)) hit = u.built->page.body;
    if (button == 0 && pressFilm(u, x, y, hit)) return;
    u.pressed = hit;
    int which = button == 1 ? 2 : button == 2 ? 1 : 0; // scripts count them otherwise
    if (hit) fire(u, hit, "pointerdown", 'm', true, true, x, y, which, 1);
    if (hit && !fire(u, hit, "mousedown", 'm', true, true, x, y, which, 1)) return;
    if (button == 1) { if (hit) fire(u, hit, "contextmenu", 'm', true, true, x, y, 2); return; }
    for (Elem* k = hit; k && !n; k = shownParent(k)) if (attrOf(k, "tabindex")) n = k;
    setFocus(u, n && n->tag != T_LABEL && !attrOf(n, "disabled") ? n : nullptr);
}
static void onRelease(Ui& u, int button, int x, int y) {
    if (!u.parent && toolRelease(u, x, y)) return;
    if (Ui* c = u.pressedIn) { u.pressedIn = nullptr; onRelease(*c, button, x - c->spot.x, y - c->spot.y); return; }
    if (u.dragging >= 0) { u.dragging = -1; u.dirty = true; return; }
    if (u.sliding) { u.sliding = nullptr; u.dirty = true; return; }
    Elem *down = u.pressed, *hit = elementOf(elementAt(u, x, y));
    u.pressed = nullptr;
    if (!down || !u.built || u.shown != now(u)) return;
    if (!hit) hit = u.built->page.body;
    int which = button == 1 ? 2 : button == 2 ? 1 : 0;
    fire(u, hit, "pointerup", 'm', true, true, x, y, which, 1);
    fire(u, hit, "mouseup", 'm', true, true, x, y, which, 1);
    while (down && !within(hit, down)) down = outer(down); // pressed and let go within the same thing
    if (down && button != 1) clickOn(u, down, button == 2, x, y, 1);
}
static void hover(Ui& u) {
    int &lastX = u.lastX, &lastY = u.lastY;
    if (u.v->mouseX == lastX && u.v->mouseY == lastY) return;
    if (!u.parent && toolHover(u)) return;
    bool bar = lastY >= 0 && lastY < u.barH;
    lastX = u.v->mouseX; lastY = u.v->mouseY;
    if (bar || (lastY >= 0 && lastY < u.barH)) u.dirty = true;
    if (u.built && u.built->page.players) { u.calmMs = timerMillis(); u.filmDue = true; if (u.sliding) { slideFilm(u); return; } }
    if (u.dragging >= 0 && u.shown && lastY >= 0) { int H = pageH(u), h = thumb(u).h; if (H > h) scrollTo(u, static_cast<int>(static_cast<int64_t>(lastY - u.barH - u.dragging) * most(u) / (H - h))); return; }
    if (!u.parent) if (Ui* l = listOwner(u)) if (l != &u) { Rect at = placeOf(*l); l->own.mouseX = lastX - at.x; l->own.mouseY = lastY - at.y; hover(*l); return; }
    if (u.list && in(u.listBox, lastX, lastY)) { int k = u.listTop + (lastY - u.listBox.y) / (26 * u.U); if (k != u.listPick && option(u.list, k)) { u.listPick = k; u.dirty = true; } return; }
    Elem* n = lastX < 0 ? nullptr : elementOf(elementAt(u, lastX, lastY));
    if (u.built && u.shown == now(u)) moveOver(u, n, lastX, lastY);
    Frame* f = n && n->framed ? frameOf(u, n) : nullptr;
    if (u.hovering && (!f || u.hovering != f->ui)) { u.hovering->own.mouseX = u.hovering->own.mouseY = -1; hover(*u.hovering); u.hovering = nullptr; }
    if (f) { u.hovering = f->ui; f->ui->own.mouseX = lastX - f->ui->spot.x; f->ui->own.mouseY = lastY - f->ui->spot.y; hover(*f->ui); return; }
    n = active(n);
    char* to = static_cast<char*>(kmallocAny(URL_MAX_LEN));
    if (!to) return;
    to[0] = '\0';
    if (n && n->tag == T_A) { const char* h = attrOf(n, "href"); if (!startsWith(h, "browser:") && urlJoin(u.shown->internal ? nullptr : baseOf(u.shown, u.built->page), h, to, URL_MAX_LEN)) cleanUrl(to, URL_MAX_LEN); else to[0] = '\0'; }
    Ui& r = rootOf(u);
    if (strcmp(to, r.hint)) { copyText(r.hint, sizeof(r.hint), to); r.dirty = true; }
    kfree(to);
}

static void lazyPictures(Ui& u) { // those that are asked for when they come near
    Doc* d = u.shown;
    if (!u.built || !u.visible || !u.b.pictures || d != now(u) || d->internal || u.lazyAt == d->scroll / 200 + 1) return;
    u.lazyAt = d->scroll / 200 + 1;
    findPictures(d, *u.built, d->scroll + 3 * pageH(u));
    drawSvgs(*u.built, d->scroll - 2 * pageH(u), d->scroll + 3 * pageH(u));
    wantHelpers(d);
}
static void wheel(Ui& u, int x, int y, int by) {
    if (!u.parent && toolWheel(u, x, y, by)) return;
    if (u.list) u.list = nullptr;
    Frame* f = u.over && u.over->framed ? frameOf(u, u.over) : nullptr;
    if (f && (most(*f->ui) || f->ui->dom)) { // it moves, unless it is at its end
        int before = f->ui->shown ? f->ui->shown->scroll : 0;
        wheel(*f->ui, x - f->ui->spot.x, y - f->ui->spot.y, by);
        if (most(*f->ui) && f->ui->shown && f->ui->shown->scroll != before) return;
    }
    if (!u.shown) return;
    if (u.over && u.dom && !fire(u, u.over, "wheel", 'm', true, true, x, y, 0, -by * 90)) return;
    scrollTo(u, u.shown->scroll - by * 90 * u.U);
}
static void round(Ui& u) { // what every page does again and again
    u.passMs = timerMillis();
    if (u.hotMs && timerMillis() - u.hotMs > (u.layMs < 40 ? 0 : 90)) { u.hotMs = 0; u.restyle = true; }
    if (u.letters != lettersVersion()) { // more of them have come
        u.letters = lettersVersion();
        for (int i = 0; i < LETTER_FONTS; i++) { const uint8_t* d = nullptr; size_t n = 0; lettersUse(i, lettersData(i, &d, &n) ? d : nullptr, n); }
        paintRelease();
        g_lettersMissed = false;
        u.restyle = u.dirty = true;
    } else if (g_lettersMissed && !u.parent && u.built) { g_lettersMissed = false; lettersAsk(); }
    refresh(u);
    runScripts(u);
    followScripts(u);
    lazyPictures(u);
    if (u.built && !u.dom && u.visible && u.shown && u.shown->html && u.filmsAt != u.laidMs) { u.filmsAt = u.laidMs; findFilms(u); }
    runFilms(u, false);
    for (Frame *f = u.frames, *next; f; f = next) {
        next = f->next;
        Ui& c = *f->ui;
        round(c);
        Doc* d = now(c);
        bool there = d && d->state != DOC_LOADING && c.shown == d && (c.dom && !domDead(*c.dom) ? c.told3 : c.visible);
        if (there && c.loadTold != d) { c.loadTold = d; if (u.dom && !domDead(*u.dom)) domLoaded(*u.dom, f->n, true); }
        if (c.dirty) { c.dirty = false; u.dirty = true; }
    }
}
static void openWindow(Ui& u, const char* first) {
    resizeAgain:
    u.U = u.v->scale; u.w = u.v->wantW; u.h = u.v->wantH;
    u.barH = u.built && u.built->page.filling ? 0 : 46 * u.U;
    if (u.built) u.built->page.tall = pageH(u);
    if (!u.zoom) { u.zoom = 100 * u.U; if (first) goTyped(u, first); else internalPage(u, "home"); }
    uint32_t drawn = 0;
    while (!u.quit && !console()->closing && !taskCurrent()->killed) {
        clearInterruptRequest(); // Ctrl+C has no meaning here
        if (u.v->wantW != u.w || u.v->wantH != u.h) { u.restyle = true; goto resizeAgain; }
        u.passMs = timerMillis();
        placeButtons(u);
        while (keyWaiting()) { char k = getLastKey(); if (!k) break; onKey(u, k); }
        while (u.v->out != u.v->in) {
            ViewEvent e = u.v->events[u.v->out];
            u.v->out = static_cast<uint8_t>((u.v->out + 1) & 31);
            if (e.kind == 0) onPress(u, e.value, e.x, e.y);
            else if (e.kind == 1) onRelease(u, e.value, e.x, e.y);
            else { if (Ui* l = listOwner(u)) l->list = nullptr; wheel(u, e.x, e.y, e.value - 128); }
        }
        hover(u);
        round(u);
        if (u.mail) deliver(u);
        rest(u);
        if (u.noteMs && timerMillis() - u.noteMs > 5000) { u.noteMs = 0; u.dirty = true; }
        Doc* d = now(u);
        if (d && busy(d) && timerMillis() - drawn > 40 && !u.dirty && u.v->px) { Surface s = {u.v->px, u.v->w, u.v->h, u.v->w}; if (u.v->w == u.w) { drawBar(u, s); u.v->changed = true; } drawn = timerMillis(); }
        if (u.dirty) { draw(u); drawn = timerMillis(); } else if (u.filmDue) drawFilms(u);
        if (u.frames) drawInner(u, u);
        cpuRelax();
    }
}
bool jsLowStack() { return taskStackLeft() < 384u << 10; }
static uint8_t g_nextId = 0;
struct Run { char* first; bool tor, text; };
static void browserTask(void* arg) {
    Run* r = static_cast<Run*>(arg);
    Ui* u = static_cast<Ui*>(kmallocAny(sizeof(Ui)));
    TabView* v = deskView();
    if (u && v) {
        memset(static_cast<void*>(u), 0, sizeof(*u));
        u->v = v;
        u->id = u->lastId = 1;
        u->dragging = -1;
        u->lastX = u->lastY = -2;
        u->b.jar = CookieJar();
        do g_nextId++; while (!g_nextId);
        u->b.id = g_nextId;
        rng_bytes(reinterpret_cast<uint8_t*>(&u->b.identity), 4);
        u->b.pictures = u->b.scripts = true;
        u->b.tor = g_torOnce = r->tor;
        g_torQuiet = true; // the window tells
        if (r->tor) { torModeBrowser(true); onionPrepare(); }
        openWindow(*u, r->first);
        dropPage(*u);
        setShown(*u, nullptr);
        toolDrop(*u);
        while (Mail* m = u->mail) { u->mail = m->next; drop(m); }
        for (int i = 0; i < u->b.count; i++) forget(u->b.history[i]);
        clearKept(u->b);
        clearCookies(u->b);
        torModeForget(u->b.id);
        if (u->b.tor) torModeBrowser(false);
        memset(static_cast<void*>(u), 0, sizeof(*u));
        paintRelease();
    }
    deskViewEnd();
    kfree(u);
}

// ---------------------------------------------------------------------------
// As text: `browser text ADDRESS`
// ---------------------------------------------------------------------------
static void textTask(void* arg) {
    Run* r = static_cast<Run*>(arg);
    Ui* u = static_cast<Ui*>(kmallocAny(sizeof(Ui)));
    if (!u) return;
    memset(static_cast<void*>(u), 0, sizeof(*u));
    u->b.jar = CookieJar();
    u->b.alone = true;
    do g_nextId++; while (!g_nextId);
    u->b.id = g_nextId;
    rng_bytes(reinterpret_cast<uint8_t*>(&u->b.identity), 4);
    g_torOnce = r->tor;
    if (r->tor) torModeBrowser(true);
    char* url = static_cast<char*>(kmallocAny(URL_MAX_LEN));
    char with[URL_MAX_LEN];
    formatText(with, sizeof(with), "%s%s", findText(r->first, "://") ? "" : "https://", r->first);
    Doc* d = url && urlJoin(nullptr, with, url, URL_MAX_LEN) ? newDoc(*u, url) : nullptr;
    if (d) {
        d->allowPlain = startsWith(r->first, "http://");
        loadDoc(d);
        if (d->state != DOC_READY) err("browser: %s\n", d->problem);
        else {
            Buffer page;
            if (!d->html) filePage(d, page);
            Built* b = d->html ? build(d->body.text(), d->body.len) : build(page.text(), page.len);
            bool waiting = false;
            const int cell = 9, columns = g_termCols > 40 ? g_termCols : 80;
            if (b) {
                style(d, *b, columns * cell, 100, &waiting);
                for (int round = 0; round < 6 && waiting && !interruptRequested(); round++) {
                    WebSession* s = webSessionCreate();
                    for (Res* q = d->res; q && !interruptRequested(); q = q->next) if (q->state == R_WAIT) loadRes(d, q, s);
                    webSessionFree(s);
                    style(d, *b, columns * cell, 100, &waiting);
                }
                layoutPage(b->page, columns * cell);
                const Page& p = b->page;
                out("%s\n%s\n%s. %d trackers blocked, %d cookies, nothing kept.\n\n", p.title, d->url, d->security, d->blocked, u->b.jar.count);
                int line = -1000, col = 0, ended = 0;
                bool blank = true;
                for (int i = 0; i < p.items.n; i++) {
                    const Item& k = p.items.at[i];
                    if (k.kind != I_TEXT || !k.len) continue;
                    int base = k.y + k.base;
                    if (base > line + 6 || base < line - 6) {
                        if (line != -1000) out(base > line + k.size * 5 / 2 ? "\n\n" : "\n");
                        line = base;
                        col = 0;
                        int indent = k.x / cell < columns / 2 ? k.x / cell : 0;
                        for (; col < indent; col++) out(" ");
                        blank = true;
                    } else if (!blank && k.x > ended + 1) { out(" "); col++; blank = true; }
                    ended = k.x + k.w;
                    for (uint32_t q = 0; q < k.len; q++) { char c = k.text[q]; if (!k.radius && (c == ' ' || c == '\n' || c == '\t' || c == '\r')) { if (!blank) { out(" "); col++; } blank = true; } else { outBytes(&c, 1); blank = false; if ((c & 0xC0) != 0x80) col++; } }
                }
                out("\n");
                drop(b);
            }
            page.release();
        }
        forget(d);
    } else err("browser: this address cannot be opened\n");
    toolDrop(*u);
    kfree(url);
    clearCookies(u->b);
    torModeForget(u->b.id);
    if (r->tor) torModeBrowser(false);
    kfree(u);
}

#if defined(CAGE)
void browserMain(const char* first, bool tor, bool text) { // called by src/cage, on a stack of its own
    Run r = {first ? copyOf(first) : nullptr, tor, text};
    (text ? textTask : browserTask)(&r);
}
#else
int cmdBrowser(int argc, char** argv) {
    Run r = {nullptr, g_browserWay != 2, false};
    int i = 1;
    for (; i < argc; i++) {
        if (strcmp(argv[i], "-d") == 0 || strcmp(argv[i], "--direct") == 0) r.tor = false;
        else if (strcmp(argv[i], "-t") == 0 || strcmp(argv[i], "--tor") == 0) r.tor = true;
        else if (strcmp(argv[i], "text") == 0 && !r.text) r.text = true;
        else break;
    }
    if (argc > i + 1 || (r.text && i == argc)) return usageError("browser");
    if (i < argc) r.first = copyOf(argv[i]);
    else if (g_browserStart) { r.first = g_browserStart; g_browserStart = nullptr; }
    if (!r.text && !deskActive()) { err("browser: this needs the desktop. On a text screen use: browser text ADDRESS\n"); kfree(r.first); return 1; }
    if (!r.text && !deskWebTab()) { deskBrowser(r.first, !r.tor); kfree(r.first); return 0; } // typed in a terminal: it has its own window
    if (!r.text && console()->view) { err("browser: one is open in this tab\n"); kfree(r.first); return 1; }
    int bad = 0;
    if (!netReady("browser") && r.text) bad = 1;
    if (!bad) {
        // Pages can be deeply nested: a stack of its own. The keyboard goes with it.
        Console* c = console();
        Task* me = c->foreground;
        Task* t = taskStart(r.text ? textTask : browserTask, &r, "browser", r.text ? 512u << 10 : 4u << 20);
        if (!t) { err("browser: not enough memory\n"); bad = 1; }
        else {
            t->keep = true;
            t->user = true;
            if (me == taskCurrent()) c->foreground = t;
            while (t->state != TASK_DONE) { if (taskCurrent()->killed) t->killed = true; cpuRelax(); }
            if (t->crashed) { bad = 1; if (!r.text) { deskViewEnd(); deskSay("The browser made a mistake and was closed"); } if (r.tor) torModeBrowser(false); }
            taskReap(t);
            if (me == taskCurrent()) c->foreground = me;
        }
    }
    if (r.first) memset(r.first, 0, strlen(r.first));
    kfree(r.first);
    return bad;
}
#endif
