// Fetching pages and what belongs to them; cookies. Part of browser.cpp, which includes it.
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
