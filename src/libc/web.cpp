#include <web.hpp>
#include <clock.hpp>
#include <dns.hpp>
#include <interrupts.hpp>
#include <kernel.hpp>
#include <ntp.hpp>
#include <revocation.hpp>
#include <serial.hpp>
#include <string.hpp>
#include <text.hpp>
#include <task.hpp>
#include <tls.hpp>
#include <tormode.hpp>

bool webParseUrl(const char* url, WebUrl* u) {
    for (const char* c = url; *c; c++) if (*c <= ' ' || *c == 127) return false; // no header injection
    u->https = false;
    if (const char* scheme = findText(url, "://")) {
        char name[8];
        if (scheme - url >= 8) return false;
        copyText(name, static_cast<uint32_t>(scheme - url) + 1, url);
        if (sameNoCase(name, "https")) u->https = true;
        else if (!sameNoCase(name, "http")) return false;
        url = scheme + 3;
    }
    uint32_t n = 0;
    if (*url == '[') { // IPv6 address
        for (url++; *url && *url != ']' && n < 45; url++) u->host[n++] = *url;
        u->host[n] = '\0';
        IpAddr check;
        if (*url++ != ']' || !parseIpv6(u->host, &check)) return false;
    } else while (*url && *url != '/' && *url != ':' && *url != '?' && *url != '#') {
        char c = lowerChar(*url++);
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '.' || c == '-' || c == '_') || n >= 253) return false;
        u->host[n++] = c;
    }
    u->host[n] = '\0';
    if (!n) return false;
    uint32_t port = u->https ? 443 : 80;
    if (*url == ':') {
        port = 0;
        for (url++; *url >= '0' && *url <= '9'; url++) { port = port * 10 + static_cast<uint32_t>(*url - '0'); if (port > 65535) return false; }
        if (!port) return false;
    }
    u->port = static_cast<uint16_t>(port);
    n = 0;
    if (*url != '/') { if (*url && *url != '?' && *url != '#') return false; u->path[n++] = '/'; }
    while (*url && *url != '#') { if (n + 1 >= sizeof(u->path)) return false; u->path[n++] = *url++; }
    u->path[n] = '\0';
    return true;
}

bool webHeader(const Buffer& head, const char* name, char* out, uint32_t cap) {
    for (const char* l = head.text(); *l;) {
        const char* p = l;
        const char* q = name;
        while (*q && lowerChar(*p) == lowerChar(*q)) { p++; q++; }
        if (!*q && *p == ':') {
            uint32_t n = 0;
            for (p++; *p == ' ' || *p == '\t'; p++) {}
            while (*p && *p != '\r' && *p != '\n') { if (n + 1 < cap) out[n++] = *p; p++; }
            while (n && (out[n - 1] == ' ' || out[n - 1] == '\t')) n--;
            out[n] = '\0';
            return true;
        }
        while (*l && *l != '\n') l++;
        if (*l) l++;
    }
    return false;
}

// ---------------------------------------------------------------------------
// One connection: direct, through a SOCKS5 proxy, or a Tor stream
// ---------------------------------------------------------------------------
struct Link {
    bool tor;
    TcpConn* tcp;           // direct
    TorStream* stream;      // through Tor
    TlsClient* tls;         // null for http
    TlsTransport raw;
    bool open() const { return tcp || stream; }
};
struct WebSession {
    Link link;
    char host[256];
    uint16_t port;
    bool https;
    uint8_t* early;         // came together with the answer to `upgrade`
    uint32_t earlyLen, earlyAt;
};

static bool fail(WebResult* r, int code, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
static bool fail(WebResult* r, int code, const char* fmt, ...) {
    Buffer b;
    va_list args;
    va_start(args, fmt);
    appendFormatV(b, fmt, args);
    va_end(args);
    r->code = interruptRequested() ? 130 : code;
    copyText(r->error, sizeof(r->error), interruptRequested() ? "Interrupted" : b.text());
    b.release();
    return false;
}

static void say(const WebRequest& q, char kind, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
static void say(const WebRequest& q, char kind, const char* fmt, ...) {
    if (!q.trace) return;
    Buffer b;
    va_list args;
    va_start(args, fmt);
    appendFormatV(b, fmt, args);
    va_end(args);
    q.trace(kind, b.text());
    b.release();
}

static void closeLink(Link& l) {
    TlsClient::destroy(l.tls);
    closeTcp(l.tcp);
    if (l.stream) torModeClose(l.stream);
    l.stream = nullptr;
}

WebSession* webSessionCreate() {
    WebSession* s = static_cast<WebSession*>(kmalloc(sizeof(WebSession)));
    if (s) memset(s, 0, sizeof(*s));
    return s;
}
void webSessionFree(WebSession*& s) {
    if (s) { closeLink(s->link); kfree(s->early); }
    kfree(s);
    s = nullptr;
}

bool ipInside(const IpAddr& a) {
    if (a.none()) return true;
    if (a.v4()) return !(a.b[12] && a.b[12] != 10 && a.b[12] != 127 && !(a.b[12] == 192 && a.b[13] == 168) && !(a.b[12] == 172 && (a.b[13] & 0xF0) == 16) && !(a.b[12] == 169 && a.b[13] == 254) && !(a.b[12] == 100 && (a.b[13] & 0xC0) == 64) && a.b[12] < 224);
    return !a.global6();
}
static bool socksHandshake(TcpConn* c, const char* host, uint16_t port) { // no authentication
    static const uint8_t HELLO[3] = {5, 1, 0};
    uint8_t b[262];
    uint32_t n = static_cast<uint32_t>(strlen(host));
    if (!c->send(HELLO, 3) || c->read(b, 2, 10000) != 2 || b[0] != 5 || b[1] != 0) return false;
    b[0] = 5; b[1] = 1; b[2] = 0; b[3] = 3; b[4] = static_cast<uint8_t>(n);
    memcpy(b + 5, host, n);
    b[5 + n] = static_cast<uint8_t>(port >> 8); b[6 + n] = static_cast<uint8_t>(port);
    if (!c->send(b, 7 + n) || c->read(b, 5, 20000) != 5 || b[1] != 0) return false;
    uint32_t rest = b[3] == 1 ? 5 : (b[3] == 4 ? 17 : (b[3] == 3 ? b[4] + 2u : 0)); // bound address, port
    return rest && c->read(b, rest, 10000) == rest;
}

static bool connectLink(const WebRequest& q, const WebUrl& u, bool fresh, Link* l, WebResult* r) {
    memset(l, 0, sizeof(*l));
    l->tor = torModeActive();
    if (l->tor) {
        if (q.socksHost) return fail(r, 7, "Tor mode is on: a proxy would use your real IP");
        char why[96];
        l->stream = torModeConnect(u.host, u.port, fresh, q.rotate, why, sizeof(why));
        if (!l->stream) return fail(r, 7, "Failed to connect to %s port %u through Tor: %s", u.host, u.port, why);
        say(q, '*', "Connected to %s port %u through Tor", u.host, u.port);
        l->raw = torModeTransport(l->stream);
        return true;
    }
    if (u.https && !q.clockUnknown) timeEnsure(); // certificates need a trustworthy date
    const char* target = q.socksHost ? q.socksHost : u.host;
    uint16_t port = q.socksHost ? q.socksPort : u.port;
    IpAddr ips[6];
    const char* why;
    if (!g_net->getInfo().ipAddress && !haveIp6()) return fail(r, 7, "Network is unreachable");
    int n = dnsLookup(target, ips, 6, &why, q.family);
    if (!n) return fail(r, q.socksHost ? 5 : 6, "Could not resolve %s: %s (%s)", q.socksHost ? "proxy" : "host", target, why);
    if (q.publicOnly) {
        int left = 0;
        for (int i = 0; i < n; i++) if (!ipInside(ips[i])) ips[left++] = ips[i];
        if (!(n = left)) return fail(r, 7, "A public page may not reach %s in your own network", target);
    }
    bool refused = false;
    for (int i = 0; i < n && !l->tcp; i++) {
        say(q, '*', ips[i].v4() ? "  Trying %s:%u..." : "  Trying [%s]:%u...", ipText(ips[i]), port);
        // Do not let one dead address use up the time when there are others.
        l->tcp = TcpConn::open(ips[i], port, &refused, i + 1 < n && q.connectMs > 2500 ? 2500 : q.connectMs);
        if (l->tcp) r->inside = ipInside(ips[i]);
        if (l->tcp) say(q, '*', "Connected to %s (%s) port %u", target, ipText(ips[i]), port);
        if (interruptRequested()) break;
    }
    if (!l->tcp || interruptRequested()) { closeLink(*l); return fail(r, 7, "Failed to connect to %s port %u: %s", target, port, refused ? "Connection refused" : "Connection timed out"); }
    l->raw = tcpTransport(l->tcp);
    if (q.socksHost) {
        if (!socksHandshake(l->tcp, u.host, u.port)) { closeLink(*l); return fail(r, 97, "SOCKS5 proxy could not connect to %s:%u", u.host, u.port); }
        say(q, '*', "SOCKS5 connection to %s:%u opened", u.host, u.port);
    }
    return true;
}

static bool sendAll(Link& l, const uint8_t* d, uint32_t n) { return l.tls ? l.tls->write(d, n) : l.raw.send(l.raw.ctx, d, n); }
static uint32_t recvSome(Link& l, uint8_t* out, uint32_t cap, uint32_t timeoutMs) {
    if (l.tls) return l.tls->readSome(out, cap, timeoutMs);
    return l.stream ? torModeReadSome(l.stream, out, cap, timeoutMs) : l.tcp->readSome(out, cap, timeoutMs);
}
// Did the sender finish, as opposed to the connection breaking or going silent?
static bool endedCleanly(const Link& l) {
    if (l.tls) return l.tls->closedCleanly();
    return l.stream ? torModeEnded(l.stream) : l.tcp->ended();
}

uint32_t webSessionRead(WebSession* s, uint8_t* out, uint32_t cap, uint32_t timeoutMs) {
    if (s->earlyAt < s->earlyLen) {
        const uint32_t n = s->earlyLen - s->earlyAt < cap ? s->earlyLen - s->earlyAt : cap;
        memcpy(out, s->early + s->earlyAt, n);
        s->earlyAt += n;
        return n;
    }
    return s->link.open() ? recvSome(s->link, out, cap, timeoutMs) : 0;
}
bool webSessionWrite(WebSession* s, const uint8_t* d, uint32_t n) { return s->link.open() && sendAll(s->link, d, n); }
bool webSessionAlive(const WebSession* s) {
    const Link& l = s->link;
    if (s->earlyAt < s->earlyLen) return true;
    if (!l.open() || (l.tls && (l.tls->broken() || l.tls->alertLevel()))) return false;
    return l.stream ? torModeAlive(l.stream) : l.tcp->alive();
}

// Download what revocationCheck asked for. The HTTP answer is signed, so plain
// http:// is fine (and avoids checking the checker). Each source gets one try.
static Mutex g_checks; // the cache of revocation answers
static bool fetchStatus(const WebRequest& q, const RevTarget& t, char* why, uint32_t whyCap) {
    const char* problem;
    copyText(why, whyCap, "no address to ask");
    for (int crl = 0; crl < 2; crl++) {
        const char* url = crl ? t.crlUrl : t.ocspUrl;
        if (!url[0]) continue;
        say(q, '*', "Checking revocation: %s", url);
        WebRequest w;
        uint8_t body[256];
        w.url = url;
        w.timeoutMs = 8000;
        w.statusCheck = true;
        w.follow = true;
        if (!crl) {
            w.method = "POST";
            w.headers = "Content-Type: application/ocsp-request\r\n";
            w.body = body;
            w.bodyLen = revocationOcspRequest(t, body, sizeof(body));
            if (!w.bodyLen) continue;
        }
        WebResult r;
        problem = nullptr;
        if (!webFetch(w, &r)) formatText(why, whyCap, "%.90s", r.error);
        else if (r.status != 200) formatText(why, whyCap, "HTTP status %d", r.status);
        else {
            const uint8_t* d = reinterpret_cast<const uint8_t*>(r.body.data);
            uint32_t n = static_cast<uint32_t>(r.body.len);
            Locked hold(g_checks);
            problem = crl ? revocationApplyCrl(t, d, n, clockUnixTime()) : revocationApplyOcsp(t, d, n, clockUnixTime());
            if (!problem) { r.release(); return true; }
            copyText(why, whyCap, problem);
        }
        r.release();
        say(q, '*', "Revocation: %s", why);
        if (interruptRequested()) break;
    }
    return false;
}

// Connect, and for https verify the server completely, revocation included.
static bool checkRevocation(const WebRequest& q, const WebUrl& u, Link* l, WebResult* r) {
    RevTarget* target = static_cast<RevTarget*>(kmalloc(sizeof(RevTarget)));
    if (!target) return fail(r, 27, "Out of memory");
    const char* who = "certificate";
    char why[128] = "it names no source to ask";
    RevStatus s = REV_NEED;
    for (int round = 0; round < 4; round++) { // the certificate, then its issuer
        uint32_t stapleLen;
        const uint8_t* staple = l->tls->ocspStaple(&stapleLen);
        { Locked hold(g_checks); s = revocationCheck(*l->tls->peerChain(), staple, stapleLen, clockUnixTime(), target, &who); }
        if (s == REV_GOOD) say(q, '*', "Not revoked%s", staple ? " (status supplied by the server)" : "");
        if (s != REV_NEED || q.stapleOnly || !fetchStatus(q, *target, why, sizeof(why))) break;
    }
    kfree(target);
    if (s == REV_GOOD || (q.stapleOnly && s != REV_REVOKED)) return true;
    if (s == REV_REVOKED) {
        Serial::writeString("[tls] certificate REVOKED\n");
        return fail(r, 60, "SSL certificate problem: the %s for %s was REVOKED by its authority. Nothing was sent.", who, u.host);
    }
    if (interruptRequested()) return fail(r, 130, "Interrupted");
    if (!q.ignoreRevocation) return fail(r, 91, "Could not check whether the %s for %s was revoked: %s. Nothing was sent. Use --ssl-revoke-best-effort to accept that risk.", who, u.host, why);
    say(q, '*', "Revocation status unknown (%s), continuing as asked", why);
    return true;
}

static bool openLink(const WebRequest& q, const WebUrl& u, Link* l, WebResult* r) {
    if (u.https && q.statusCheck) return fail(r, 1, "certificate status must not need HTTPS");
    uint32_t start = timerMillis();
    for (int tries = 1; ; tries++) {
        if (!connectLink(q, u, tries > 1, l, r)) return false;
        if (!u.https) return true;
        l->tls = TlsClient::create(l->raw, q.insecure ? TlsClient::WEB_INSECURE : TlsClient::WEB);
        if (!l->tls) { closeLink(*l); return fail(r, 27, "Out of memory"); }
        if (!l->tls->setServerName(u.host)) { closeLink(*l); return fail(r, 3, "Host name is not usable"); }
        if (q.oldTls) l->tls->allowOld();
        if (q.clockUnknown) l->tls->ignoreClock();
        if (l->tls->handshake(l->tor ? 10000 : 12000)) break;
        const char* problem = l->tls->certificateProblem();
        const char* stage = l->tls->stageName();
        uint8_t alert = l->tls->alertDescription();
        closeLink(*l);
        // Through Tor the exit may be at fault, so a second one is asked. Two
        // exits showing the same failure settle it.
        if (l->tor && tries < 2 && timerMillis() - start < 20000 && !interruptRequested()) {
            say(q, '*', "TLS failed through this exit (%s); trying another", problem ? problem : stage);
            continue;
        }
        if (problem) return fail(r, 60, "SSL certificate problem: the certificate shown for %s %s. Nothing was sent.", u.host, problem);
        bool old = alert == 70 || findText(stage, "1.0_or_1.1");
        if (old && !q.oldTls) return fail(r, 35, "%s only offers TLS 1.0 or 1.1, which is broken. Use --tlsv1.0 to connect anyway.", u.host);
        if (alert) return fail(r, 35, "TLS handshake with %s failed: the server sent alert %u (%s)", u.host, alert, alert == 40 ? "no common TLS options" : stage);
        return fail(r, 35, "TLS handshake with %s failed (%s)", u.host, stage);
    }
    l->tls->validity(&r->validFrom, &r->validTo);
    say(q, '*', "SSL connection using %s / %s / %s", l->tls->versionName(), l->tls->cipherName(), l->tls->groupName());
    if (q.insecure) { say(q, '*', "Certificate NOT verified (insecure mode)"); return true; }
    say(q, '*', "Certificate verified: issued for %s by a trusted authority", u.host);
    if (!q.clockUnknown && !checkRevocation(q, u, l, r)) { closeLink(*l); return false; }
    return true;
}

// ---------------------------------------------------------------------------
// HTTP/1.1
// ---------------------------------------------------------------------------
struct Reader { // buffered input for one response
    Link* link;
    uint32_t timeoutMs, pos, len;
    uint8_t data[4096];
    bool fill() { pos = 0; len = recvSome(*link, data, sizeof(data), timeoutMs); return len != 0; }
    int byte() { return pos < len || fill() ? data[pos++] : -1; }
    bool line(char* out, uint32_t cap) {
        uint32_t n = 0;
        for (;;) {
            int c = byte();
            if (c < 0) return false;
            if (c == '\n') break;
            if (n + 1 < cap) out[n++] = static_cast<char>(c); else return false;
        }
        if (n && out[n - 1] == '\r') n--;
        out[n] = '\0';
        return true;
    }
};

// Move up to want bytes from the connection into the body. False = stopped early.
static bool take(Reader& in, const WebRequest& q, WebResult* r, uint32_t want, uint32_t total) {
    while (want) {
        if (in.pos == in.len && !in.fill()) return false;
        uint32_t n = in.len - in.pos < want ? in.len - in.pos : want;
        if (r->body.limit < q.maxBytes) r->body.limit = q.maxBytes;
        if (r->body.len + n > q.maxBytes || !r->body.append(in.data + in.pos, n)) { r->code = 23; return false; }
        in.pos += n;
        want -= n;
        if (q.progress) q.progress(static_cast<uint32_t>(r->body.len), total);
        if (q.arriving) q.arriving(q.owner, r);
    }
    return true;
}

struct Workspace { Reader in; char line[32768]; };
// *keep: the connection can carry another request afterwards.
static bool exchangeIn(Workspace& w, const WebRequest& q, const char* method, bool withBody, const WebUrl& u, Link& link, WebResult* r, bool* keep) {
    Reader& in = w.in;
    char (&line)[32768] = w.line;
    Buffer req;
    req.append(method); req.append(" "); req.append(u.path);
    appendFormat(req, " HTTP/1.1\r\nHost: %s%s%s", findText(u.host, ":") ? "[" : "", u.host, findText(u.host, ":") ? "]" : "");
    if (u.port != (u.https ? 443 : 80)) appendFormat(req, ":%u", u.port);
    appendFormat(req, "\r\nUser-Agent: %s\r\n", q.userAgent ? q.userAgent : "curl/8.0 (MrHakOS)");
    if (!q.headers || !findText(q.headers, "Accept:")) req.append("Accept: */*\r\n");
    if (!q.session) req.append("Connection: close\r\n");
    if (q.headers) req.append(q.headers);
    if (withBody && (q.bodyLen || strcmp(method, "POST") == 0 || strcmp(method, "PUT") == 0)) appendFormat(req, "Content-Length: %u\r\n", q.bodyLen);
    if (q.trace) for (const char* p = req.text(); *p;) {
        uint32_t n = 0;
        for (; *p && *p != '\n'; p++) if (*p != '\r' && n + 1 < sizeof(line)) line[n++] = *p;
        line[n] = '\0';
        if (*p) p++;
        q.trace('>', line);
    }
    req.append("\r\n");
    if (withBody && q.bodyLen) req.append(q.body, q.bodyLen);
    bool sent = sendAll(link, reinterpret_cast<const uint8_t*>(req.text()), static_cast<uint32_t>(req.len));
    req.release();
    if (!sent) return fail(r, 55, "Failed sending data to %s", u.host);

    in.link = &link;
    in.timeoutMs = q.timeoutMs;
    in.pos = in.len = 0;
    do { // skip 1xx interim responses
        r->head.clear();
        if (!in.line(line, sizeof(line))) return fail(r, endedCleanly(link) ? 52 : 56, endedCleanly(link) ? "Empty reply from server" : "Connection broke before %s answered", u.host);
        if (!startsWith(line, "HTTP/1.") || strlen(line) < 12) return fail(r, 1, "%s did not answer with HTTP", u.host);
        r->status = (line[9] - '0') * 100 + (line[10] - '0') * 10 + line[11] - '0';
        for (;;) {
            if (q.trace) q.trace('<', line);
            if (r->head.len > 131072 || !appendFormat(r->head, "%s\r\n", line)) return fail(r, 56, "Response headers are too long");
            if (!line[0]) break;
            if (!in.line(line, sizeof(line))) return fail(r, 56, "Response headers were cut off");
        }
    } while (r->status >= 100 && r->status < 200 && !(q.upgrade && r->status == 101));
    if (r->status == 101) {
        r->body.clear();
        WebSession& s = *q.session;
        kfree(s.early);
        s.earlyAt = 0; s.earlyLen = in.len - in.pos;
        s.early = s.earlyLen ? static_cast<uint8_t*>(kmalloc(s.earlyLen)) : nullptr;
        if (s.earlyLen && !s.early) return fail(r, 27, "Out of memory");
        if (s.earlyLen) memcpy(s.early, in.data + in.pos, s.earlyLen);
        *keep = true;
        return true;
    }

    r->body.clear();
    char value[64];
    *keep = q.session && !(webHeader(r->head, "Connection", value, sizeof(value)) && sameNoCase(value, "close")) && !startsWith(r->head.text(), "HTTP/1.0");
    if (strcmp(method, "HEAD") == 0 || r->status == 204 || r->status == 304) return true;
    bool whole;
    if (webHeader(r->head, "Transfer-Encoding", value, sizeof(value)) && !sameNoCase(value, "identity")) {
        if (!sameNoCase(value, "chunked")) return fail(r, 61, "Unsupported transfer encoding: %s", value);
        for (;;) {
            uint32_t size = 0, digits = 0;
            whole = in.line(line, sizeof(line));
            if (!whole) break;
            for (const char* p = line; ; p++, digits++) {
                char c = lowerChar(*p);
                int d = c >= '0' && c <= '9' ? c - '0' : (c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1);
                if (d < 0) break;
                if (size >> 27) { digits = 0; break; }
                size = size * 16 + static_cast<uint32_t>(d);
            }
            if (!digits || digits > 32) return fail(r, 56, "Malformed chunked response");
            if (!size) { while (in.line(line, sizeof(line)) && line[0]) {} break; } // trailers
            whole = take(in, q, r, size, 0) && in.line(line, sizeof(line));
            if (!whole) break;
        }
    } else if (webHeader(r->head, "Content-Length", value, sizeof(value))) {
        uint32_t total;
        if (!parseNumber(value, &total)) return fail(r, 56, "Bad Content-Length: %s", value);
        if (total > q.maxBytes) return fail(r, 63, "Response is too large (%u bytes)", total);
        whole = take(in, q, r, total, total);
    } else {
        *keep = false; // the end of the connection ends the body
        whole = take(in, q, r, 0xFFFFFFFFu, 0) || (r->code != 23 && endedCleanly(link));
    }
    if (r->code == 23) return fail(r, 23, "Not enough memory for the response");
    if (!whole) return fail(r, 18, "Transfer closed early: only %u bytes arrived", static_cast<uint32_t>(r->body.len));
    return true;
}

static bool exchange(const WebRequest& q, const char* method, bool withBody, const WebUrl& u, Link& link, WebResult* r, bool* keep) {
    Workspace* w = static_cast<Workspace*>(kmalloc(sizeof(Workspace)));
    *keep = false;
    if (!w) return fail(r, 27, "Out of memory");
    bool ok = exchangeIn(*w, q, method, withBody, u, link, r, keep);
    kfree(w);
    return ok;
}

// One request, over the session's connection if it still fits and works.
static bool request(const WebRequest& q, const char* method, bool withBody, const WebUrl& u, WebResult* r) {
    WebSession* s = q.session;
    bool keep;
    if (s && s->link.open()) {
        if (s->port == u.port && s->https == u.https && strcmp(s->host, u.host) == 0 && s->link.tor == torModeActive()) {
            if (exchange(q, method, withBody, u, s->link, r, &keep)) { if (!keep) closeLink(s->link); return true; }
            if (interruptRequested()) { closeLink(s->link); return false; }
        }
        closeLink(s->link);
        r->code = 0;
    }
    Link link;
    if (!openLink(q, u, &link, r)) return false;
    bool ok = exchange(q, method, withBody, u, link, r, &keep);
    if (!ok || !keep) { closeLink(link); return ok; }
    s->link = link;
    copyText(s->host, sizeof(s->host), u.host);
    s->port = u.port;
    s->https = u.https;
    return true;
}

bool webFetch(const WebRequest& q, WebResult* r) {
    WebUrl* u = static_cast<WebUrl*>(kmalloc(sizeof(WebUrl))); // nested calls, small stack
    const uint32_t room = sizeof(u->path) + 300;
    char *at = static_cast<char*>(kmalloc(room * 2)), *to = at + room;
    if (!u || !at) { kfree(u); kfree(at); return fail(r, 27, "Out of memory"); }
    uint32_t start = timerMillis();
    bool ok = false, withBody = true;
    const char* method = q.method;
    copyText(at, room, q.url);
    r->code = 0;
    for (int hop = 0; ; hop++) {
        if (strlen(q.url) >= room || !webParseUrl(at, u)) { ok = fail(r, 3, "URL is malformed or uses an unsupported protocol"); break; }
        ok = request(q, method, withBody, *u, r);
        if (!ok) break;
        bool redirect = r->status == 301 || r->status == 302 || r->status == 303 || r->status == 307 || r->status == 308;
        if (!q.follow || !redirect || !webHeader(r->head, "Location", to, room)) break;
        if (hop == 10) { ok = fail(r, 47, "Maximum (10) redirects followed"); break; }
        if (r->status == 303 || ((r->status == 301 || r->status == 302) && strcmp(method, "POST") == 0)) {
            if (strcmp(method, "HEAD") != 0) method = "GET";
            withBody = false;
        }
        bool v6 = findText(u->host, ":") != nullptr;
        const char* scheme = u->https ? "https" : "http";
        char port[8] = "";
        if (u->port != (u->https ? 443 : 80)) formatText(port, sizeof(port), ":%u", u->port);
        if (findText(to, "://")) copyText(at, room, to);
        else if (startsWith(to, "//")) formatText(at, room, "%s:%s", scheme, to);
        else if (to[0] == '/') formatText(at, room, v6 ? "%s://[%s]%s%s" : "%s://%s%s%s", scheme, u->host, port, to);
        else {
            uint32_t cut = 0;
            for (uint32_t i = 0; u->path[i] && u->path[i] != '?'; i++) if (u->path[i] == '/') cut = i + 1;
            u->path[cut] = '\0';
            formatText(at, room, v6 ? "%s://[%s]%s%s%s" : "%s://%s%s%s%s", scheme, u->host, port, u->path, to);
        }
        say(q, '*', "Following redirect to %s", at);
        // An https page must not send us on in the clear.
        if (u->https && !startsWith(at, "https:")) { ok = fail(r, 1, "Refused a redirect from https to an unencrypted address: %s", at); break; }
    }
    copyText(r->url, sizeof(r->url), at);
    kfree(u); kfree(at);
    r->elapsedMs = timerMillis() - start;
    if (!ok) { Serial::writeString("[web] "); Serial::writeString(r->error); Serial::writeString("\n"); }
    return ok;
}
