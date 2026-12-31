#include <dns.hpp>
#include <clock.hpp>
#include <crypto.hpp>
#include <filesystem.hpp>
#include <interrupts.hpp>
#include <kernel.hpp>
#include <serial.hpp>
#include <string.hpp>
#include <task.hpp>
#include <text.hpp>
#include <tormode.hpp>
#include <web.hpp>

static uint32_t rd16(const uint8_t* p) { return static_cast<uint32_t>((p[0] << 8) | p[1]); }
static uint32_t rd32(const uint8_t* p) { return (rd16(p) << 16) | rd16(p + 2); }

static const struct { uint16_t type; const char* name; } TYPES[] = {
    {DNS_A, "A"}, {DNS_NS, "NS"}, {DNS_CNAME, "CNAME"}, {DNS_SOA, "SOA"}, {DNS_PTR, "PTR"}, {DNS_MX, "MX"}, {DNS_TXT, "TXT"},
    {DNS_AAAA, "AAAA"}, {DNS_SRV, "SRV"}, {DNS_CAA, "CAA"}, {DNS_ANY, "ANY"}, {46, "RRSIG"}, {43, "DS"}, {48, "DNSKEY"}, {65, "HTTPS"}, {47, "NSEC"},
};
const char* dnsTypeName(uint16_t type) {
    for (auto& t : TYPES) if (t.type == type) return t.name;
    static char other[12]; // printed at once
    formatText(other, sizeof(other), "TYPE%u", type);
    return other;
}
bool dnsTypeFromName(const char* name, uint16_t* type) {
    for (auto& t : TYPES) if (sameNoCase(t.name, name)) { *type = t.type; return true; }
    return false;
}
const char* dnsCodeName(int code) {
    static const char* const NAMES[] = {"NOERROR", "FORMERR", "SERVFAIL", "NXDOMAIN", "NOTIMP", "REFUSED"};
    return code >= 0 && code < 6 ? NAMES[code] : "ERROR";
}

// ---------------------------------------------------------------------------
// Message format
// ---------------------------------------------------------------------------

// Returns the encoded length, or 0 for an invalid name.
static uint32_t putName(uint8_t* out, uint32_t cap, const char* name) {
    uint32_t n = 0;
    if (name[0] == '.' && !name[1]) name++;
    while (*name) {
        uint32_t len = 0;
        while (name[len] && name[len] != '.') len++;
        if (len == 0 || len > 63 || n + len + 2 > cap || n + len + 2 > 255) return 0;
        out[n++] = static_cast<uint8_t>(len);
        for (uint32_t i = 0; i < len; i++) {
            char c = name[i];
            if (c <= ' ' || c == 127) return 0;
            out[n++] = static_cast<uint8_t>(c);
        }
        name += len;
        if (*name == '.') name++;
    }
    out[n++] = 0;
    return n;
}

// Expand a possibly compressed name. Pointers must go backwards, so this ends.
static bool getName(const uint8_t* m, uint32_t len, uint32_t* at, char out[256]) {
    uint32_t p = *at, n = 0, limit = p;
    bool jumped = false;
    for (;;) {
        if (p >= len) return false;
        uint32_t c = m[p];
        if (c == 0) { if (!jumped) *at = p + 1; break; }
        if ((c & 0xC0) == 0xC0) {
            if (p + 2 > len) return false;
            uint32_t to = rd16(m + p) & 0x3FFF;
            if (to >= limit) return false;
            if (!jumped) *at = p + 2;
            jumped = true;
            p = limit = to;
            continue;
        }
        if (c & 0xC0 || p + 1 + c > len || n + c + 2 > 255) return false;
        for (uint32_t i = 0; i < c; i++) {
            char ch = static_cast<char>(m[p + 1 + i]);
            out[n++] = ch > ' ' && ch < 127 ? ch : '?'; // never print raw control bytes
        }
        out[n++] = '.';
        p += c + 1;
    }
    if (n == 0) out[n++] = '.';
    out[n] = '\0';
    return true;
}

bool dnsNextRecord(const Buffer& b, uint32_t* offset, DnsRecord* r) {
    const uint8_t* m = reinterpret_cast<const uint8_t*>(b.data);
    uint32_t len = static_cast<uint32_t>(b.len), at = *offset;
    if (at == 0) {
        if (len < 12) return false;
        at = 12;
        for (uint32_t q = rd16(m + 4); q; q--) {
            if (!getName(m, len, &at, r->name) || at + 4 > len) return false;
            at += 4;
        }
    }
    if (at >= len || !getName(m, len, &at, r->name) || at + 10 > len) return false;
    r->type = static_cast<uint16_t>(rd16(m + at));
    r->klass = static_cast<uint16_t>(rd16(m + at + 2));
    r->ttl = rd32(m + at + 4);
    if (r->ttl & 0x80000000u) r->ttl = 0;
    r->dataLen = rd16(m + at + 8);
    r->data = at + 10;
    if (r->data + r->dataLen > len) return false;
    *offset = r->data + r->dataLen;
    return true;
}

static void printText(const uint8_t* d, uint32_t n, Buffer& out) {
    out.append("\"");
    for (uint32_t i = 0; i < n; i++) {
        if (d[i] == '"' || d[i] == '\\') appendFormat(out, "\\%c", d[i]);
        else if (d[i] >= 32 && d[i] < 127) out.append(&d[i], 1);
        else appendFormat(out, "\\%03u", d[i]);
    }
    out.append("\"");
}

void dnsPrintData(const Buffer& b, const DnsRecord& r, Buffer& out) {
    const uint8_t* m = reinterpret_cast<const uint8_t*>(b.data);
    const uint8_t* d = m + r.data;
    uint32_t n = r.dataLen, len = static_cast<uint32_t>(b.len), at = r.data;
    char name[256];
    if (r.type == DNS_A && n == 4) { out.append(ipText(rd32(d))); return; }
    if (r.type == DNS_AAAA && n == 16) { IpAddr a; memcpy(a.b, d, 16); out.append(ipText(a)); return; }
    if (r.type == DNS_NS || r.type == DNS_CNAME || r.type == DNS_PTR) { if (getName(m, len, &at, name)) out.append(name); return; }
    if (r.type == DNS_MX && n > 2) { at += 2; if (getName(m, len, &at, name)) appendFormat(out, "%u %s", rd16(d), name); return; }
    if (r.type == DNS_SRV && n > 6) { at += 6; if (getName(m, len, &at, name)) appendFormat(out, "%u %u %u %s", rd16(d), rd16(d + 2), rd16(d + 4), name); return; }
    if (r.type == DNS_TXT) {
        for (uint32_t i = 0; i < n && i + 1 + d[i] <= n; i += 1 + d[i]) { if (i) out.append(" "); printText(d + i + 1, d[i], out); }
        return;
    }
    if (r.type == DNS_CAA && n > 2 && 2u + d[1] <= n) {
        appendFormat(out, "%u %.*s ", d[0], static_cast<int>(d[1]), reinterpret_cast<const char*>(d + 2));
        printText(d + 2 + d[1], n - 2 - d[1], out);
        return;
    }
    if (r.type == DNS_SOA) {
        char mail[256];
        if (getName(m, len, &at, name) && getName(m, len, &at, mail) && at + 20 <= r.data + n) {
            appendFormat(out, "%s %s", name, mail);
            for (int i = 0; i < 5; i++) appendFormat(out, " %u", rd32(m + at + 4 * static_cast<uint32_t>(i)));
        }
        return;
    }
    appendFormat(out, "\\# %u ", n);
    for (uint32_t i = 0; i < n; i++) appendFormat(out, "%02x", d[i]);
}

// ---------------------------------------------------------------------------
// Transport
// ---------------------------------------------------------------------------
static DnsStats g_stats;

static uint32_t buildQuery(uint8_t* q, uint32_t cap, const char* name, uint16_t type, bool edns, bool secret) {
    memset(q, 0, 12);
    if (!secret) rng_bytes(q, 2); // over HTTPS the id is 0 (RFC 8484)
    q[2] = 1;                     // recursion desired
    q[5] = 1;
    uint32_t n = putName(q + 12, cap - 12 - 15, name);
    if (!n) return 0;
    n += 12;
    q[n++] = static_cast<uint8_t>(type >> 8); q[n++] = static_cast<uint8_t>(type);
    q[n++] = 0; q[n++] = 1;
    if (edns) { // OPT record: we accept 1232-byte UDP replies
        static const uint8_t OPT[11] = {0, 0, 41, 1232 >> 8, 1232 & 255, 0, 0, 0, 0, 0, 0};
        q[11] = 1;
        memcpy(q + n, OPT, 11);
        n += 11;
    }
    return n;
}

// A reply counts only if it echoes our id and our exact question.
static bool answers(const uint8_t* q, uint32_t qLen, bool edns, const uint8_t* r, uint32_t rLen) {
    uint32_t question = qLen - 12 - (edns ? 11 : 0);
    if (rLen < 12 || r[0] != q[0] || r[1] != q[1] || !(r[2] & 0x80) || (r[2] & 0x78)) return false;
    if (rd16(r + 4) == 0 && (r[3] & 15) != 0) return true; // bare error reply
    if (rd16(r + 4) != 1 || rLen < 12 + question) return false;
    for (uint32_t i = 0; i < question; i++)
        if (lowerChar(static_cast<char>(q[12 + i])) != lowerChar(static_cast<char>(r[12 + i]))) return false;
    return true;
}

// One length-prefixed question and answer over an open stream (TCP or TLS).
static bool converse(const TlsTransport& io, const uint8_t* q, uint32_t qLen, bool edns, Buffer& out, uint32_t timeoutMs) {
    uint8_t m[302];
    m[0] = static_cast<uint8_t>(qLen >> 8);
    m[1] = static_cast<uint8_t>(qLen);
    memcpy(m + 2, q, qLen);
    if (!io.send(io.ctx, m, qLen + 2) || io.recv(io.ctx, m, 2, timeoutMs) != 2) return false;
    uint32_t len = rd16(m);
    uint8_t* r = static_cast<uint8_t*>(kmalloc(len + 1));
    bool ok = r && io.recv(io.ctx, r, len, timeoutMs) == len && answers(q, qLen, edns, r, len);
    out.clear();
    if (ok) ok = out.append(r, len);
    kfree(r);
    return ok;
}

static bool askTcp(const IpAddr& server, const uint8_t* q, uint32_t qLen, bool edns, Buffer& out) {
    TcpConn* c = TcpConn::open(server, 53);
    if (!c) return false;
    bool ok = converse(tcpTransport(c), q, qLen, edns, out, 4000);
    c->close();
    return ok;
}

// Ask one server once, unencrypted.
static bool askUdp(const IpAddr& server, const char* name, uint16_t type, uint32_t timeoutMs, DnsReply* reply) {
    uint8_t q[300], r[1472];
    for (int edns = 1; edns >= 0; edns--) {
        uint32_t qLen = buildQuery(q, sizeof(q), name, type, edns, false);
        UdpSocket s;
        if (!qLen || !s.open(server, 53) || !s.send(q, qLen)) return false;
        g_stats.queries++;
        uint32_t start = timerMillis(), n = 0;
        while (timerMillis() - start < timeoutMs) {
            n = s.wait(r, sizeof(r), timeoutMs - (timerMillis() - start));
            if (!n || answers(q, qLen, edns, r, n)) break;
            Serial::writeString("[dns] ignored a reply that does not match the question\n");
            n = 0;
        }
        s.close();
        if (!n) return false;
        reply->tcp = false;
        if (r[2] & 2) { // truncated
            if (askTcp(server, q, qLen, edns, reply->raw)) { reply->tcp = true; return true; }
            if (interruptRequested()) return false;
        }
        reply->raw.clear();
        if (!reply->raw.append(r, n)) return false;
        if (edns && (r[3] & 15) == 1) continue; // very old server: retry without EDNS
        return true;
    }
    return reply->raw.len != 0;
}

// Public resolvers for encrypted questions. Addresses, not names: resolving the
// resolver would need a resolver. Their certificates name these addresses.
static const char* const RESOLVERS[] = {"1.1.1.1", "9.9.9.9", "8.8.8.8"};
static const char* const RESOLVERS6[] = {"2606:4700:4700::1111", "2620:fe::fe", "2001:4860:4860::8888"};

static bool askHttps(const char* name, uint16_t type, DnsReply* reply) {
    uint8_t q[300];
    uint32_t qLen = buildQuery(q, sizeof(q), name, type, false, true);
    if (!qLen) return false;
    static const char* const SERVERS[] = {"1.1.1.1", "8.8.8.8", "9.9.9.9"}; // the last may insist on HTTP/2
    bool tor = torModeActive();
    for (const char* server : SERVERS) {
        WebRequest w;
        char url[64];
        formatText(url, sizeof(url), "https://%s/dns-query", server);
        w.url = url;
        w.method = "POST";
        w.headers = "Content-Type: application/dns-message\r\nAccept: application/dns-message\r\n";
        w.body = q;
        w.bodyLen = qLen;
        w.maxBytes = 65535;
        w.timeoutMs = 8000;
        w.stapleOnly = !tor; // the status server's name would have to be resolved first
        w.clockUnknown = !tor && clockSource() < CLOCK_NTP;
        WebResult res;
        bool ok = webFetch(w, &res) && res.status == 200 &&
                  answers(q, qLen, false, reinterpret_cast<const uint8_t*>(res.body.data), static_cast<uint32_t>(res.body.len));
        g_stats.queries++;
        if (ok) {
            reply->raw.clear();
            ok = reply->raw.append(res.body.data, res.body.len);
            formatText(reply->server, sizeof(reply->server), tor ? "%s#443(HTTPS over Tor)" : "%s#443(HTTPS)", server);
        }
        res.release();
        if (ok) return true;
        if (interruptRequested()) return false;
    }
    return false;
}

// DNS over TLS (RFC 7858). One connection is kept open between questions.
static Mutex g_dotLock;
static TcpConn* g_dotTcp = nullptr;
static TlsClient* g_dotTls = nullptr;
static int g_dotServer = 0;         // the one that answered last is asked first
static uint32_t g_dotUsed = 0;
static bool dotSend(void*, const uint8_t* d, uint32_t n) { return g_dotTls->write(d, n); }
static uint32_t dotRecv(void*, uint8_t* out, uint32_t n, uint32_t timeoutMs) { return g_dotTls->read(out, n, timeoutMs); }
static void dotClose() { TlsClient::destroy(g_dotTls); closeTcp(g_dotTcp); }

static bool dotOpen(int server) {
    IpAddr ip;
    bool v6 = !g_net->getInfo().ipAddress;
    const char* text = v6 ? RESOLVERS6[server] : RESOLVERS[server];
    parseIpAddr(text, &ip);
    g_dotTcp = TcpConn::open(ip, 853, nullptr, 2500);
    if (!g_dotTcp) return false;
    g_dotTls = TlsClient::create(tcpTransport(g_dotTcp), TlsClient::WEB);
    if (g_dotTls) {
        g_dotTls->setServerName(text);
        g_dotTls->setAlpn("dot");
        // The time servers are found through DNS, so this must work before the
        // clock is known. They prove themselves separately.
        if (clockSource() < CLOCK_NTP) g_dotTls->ignoreClock();
        if (g_dotTls->handshake(6000)) return true;
    }
    dotClose();
    return false;
}
static bool askTls(const char* name, uint16_t type, DnsReply* reply) {
    uint8_t q[300];
    uint32_t qLen = buildQuery(q, sizeof(q), name, type, true, false);
    Locked hold(g_dotLock);
    if (!hold.ok || !qLen) return false;
    if (g_dotTls && (timerMillis() - g_dotUsed > 8000 || !g_dotTcp->alive())) dotClose();
    TlsTransport io = {g_net, dotSend, dotRecv};
    for (int i = 0; i < 4 && !interruptRequested(); i++) {
        bool reused = g_dotTls != nullptr;
        if (!reused && !dotOpen(g_dotServer)) { g_dotServer = (g_dotServer + 1) % 3; continue; }
        g_stats.queries++;
        if (converse(io, q, qLen, true, reply->raw, 4000)) {
            g_dotUsed = timerMillis();
            formatText(reply->server, sizeof(reply->server), "%s#853(TLS)", ipText(g_dotTcp->remote));
            return true;
        }
        dotClose();
        if (!reused) g_dotServer = (g_dotServer + 1) % 3; // else it was only idle too long
    }
    return false;
}

static bool g_encrypt = true;
bool dnsEncrypted() { return g_encrypt; }
void dnsSetEncrypted(bool on) { g_encrypt = on; dnsFlush(); }

// Names that only the local network can know. Asking a public server would tell
// it about them and get no answer.
static bool isLocalName(const char* name) {
    char n[256];
    copyText(n, sizeof(n), name);
    uint32_t len = static_cast<uint32_t>(strlen(n));
    if (len && n[len - 1] == '.') n[--len] = '\0';
    static const char* const LOCAL[] = {".local", ".lan", ".home", ".internal", ".home.arpa", ".localdomain", ".localhost",
                                        ".10.in-addr.arpa", ".168.192.in-addr.arpa", ".254.169.in-addr.arpa", ".127.in-addr.arpa", ".f.ip6.arpa"};
    for (const char* s : LOCAL) if (endsWith(n, s)) return true;
    for (int i = 16; i < 32; i++) { char s[24]; formatText(s, sizeof(s), ".%d.172.in-addr.arpa", i); if (endsWith(n, s)) return true; }
    const char* domain = g_net->getInfo().domain;
    uint32_t d = static_cast<uint32_t>(strlen(domain));
    if (d && len >= d && sameNoCase(n + len - d, domain) && (len == d || n[len - d - 1] == '.')) return true;
    return !findText(n, "."); // a bare name
}

static int configuredServers(IpAddr* out, int max) {
    int n = 0;
    Buffer b;
    if (!g_fs.read("/etc/resolv.conf", b)) {
        for (const char* l = b.text(); *l;) {
            if (startsWith(l, "nameserver ") && n < max) {
                char ip[46];
                uint32_t k = 0;
                for (l += 11; *l == ' '; l++) {}
                while (k < 45 && *l > ' ' && *l != '#') ip[k++] = *l++;
                ip[k] = '\0';
                if (parseIpAddr(ip, &out[n]) && !out[n].none()) n++;
            }
            while (*l && *l != '\n') l++;
            if (*l) l++;
        }
    }
    b.release();
    return n;
}

bool dnsQuery(const char* name, uint16_t type, const IpAddr* server, DnsReply* reply) {
    uint8_t probe[256];
    reply->error = nullptr;
    reply->rcode = 0;
    reply->tcp = false;
    reply->server[0] = '\0';
    reply->raw.clear();
    uint32_t start = timerMillis();
    bool ok = false;
    if (!putName(probe, sizeof(probe), name)) { reply->error = "not a valid name"; return false; }
    if (torModeActive()) {
        ok = askHttps(name, type, reply);
        if (!ok) reply->error = "no DNS answer through Tor";
    } else if (!server && g_encrypt && !isLocalName(name)) {
        // No silent fallback: whoever blocks encryption would then see every name.
        ok = askTls(name, type, reply) || (!interruptRequested() && askHttps(name, type, reply));
        if (!ok) reply->error = "encrypted DNS is unreachable; `sudo dns encrypt off` would use the network's own server, which can read and change every answer";
    } else {
        IpAddr servers[4];
        int count = 1;
        if (server) servers[0] = *server;
        else count = configuredServers(servers, 4);
        if (!count) { reply->error = "no DNS server configured (see /etc/resolv.conf)"; return false; }
        static const uint32_t WAIT[3] = {1500, 2500, 4000};
        bool spare = false; // a SERVFAIL/REFUSED reply, used if nobody does better
        for (int round = 0; round < 3 && !ok; round++) {
            for (int i = 0; i < count && !ok && !interruptRequested(); i++) {
                if (!askUdp(servers[i], name, type, WAIT[round], reply)) continue;
                formatText(reply->server, sizeof(reply->server), "%s#53", ipText(servers[i]));
                int code = reply->raw.data[3] & 15;
                ok = code != 2 && code != 5;
                spare = true;
            }
            if (spare) break;
        }
        ok = ok || (spare && reply->raw.len);
        if (!ok) reply->error = "connection timed out; no servers could be reached";
    }
    reply->elapsedMs = timerMillis() - start;
    if (ok) { reply->rcode = reply->raw.data[3] & 15; reply->error = nullptr; }
    return ok;
}

// ---------------------------------------------------------------------------
// Lookup with cache
// ---------------------------------------------------------------------------
struct CacheEntry {
    char name[128];
    IpAddr ips[8];
    uint16_t type;
    int count;                  // 0 = the name is known not to have an address
    uint32_t bornMs, ttlMs;
};
static CacheEntry g_cache[64];

static bool fresh(const CacheEntry& e) { return e.name[0] && timerMillis() - e.bornMs < e.ttlMs; }
void dnsFlush() { memset(g_cache, 0, sizeof(g_cache)); }
DnsStats dnsStats() {
    g_stats.entries = 0;
    for (auto& e : g_cache) if (fresh(e)) g_stats.entries++;
    return g_stats;
}

static void remember(const char* name, uint16_t type, const IpAddr* ips, int count, uint32_t ttl) {
    if (strlen(name) >= sizeof(g_cache[0].name) || !ttl) return;
    if (ttl > 86400) ttl = 86400;
    CacheEntry* slot = &g_cache[0];
    for (auto& e : g_cache) {
        if (!fresh(e)) { slot = &e; break; }
        if (timerMillis() - e.bornMs > timerMillis() - slot->bornMs) slot = &e; // else the oldest
    }
    copyText(slot->name, sizeof(slot->name), name);
    slot->type = type;
    slot->count = count;
    for (int i = 0; i < count; i++) slot->ips[i] = ips[i];
    slot->bornMs = timerMillis();
    slot->ttlMs = ttl * 1000;
}

// Resolve one absolute name (with trailing dot). -1 = no usable answer from any
// server, 0 = name does not exist or has no address.
static int resolve(const char* fqdn, uint16_t type, IpAddr* ips, int max, const char** error) {
    for (auto& e : g_cache) {
        if (!fresh(e) || e.type != type || !sameNoCase(e.name, fqdn)) continue;
        g_stats.hits++;
        int n = e.count < max ? e.count : max;
        for (int i = 0; i < n; i++) ips[i] = e.ips[i];
        return n;
    }
    g_stats.misses++;
    char want[256];
    copyText(want, sizeof(want), fqdn);
    uint32_t ttl = 86400;
    IpAddr found[8];
    int count = 0;
    DnsReply reply;
    for (int hop = 0; hop < 8; hop++) {
        if (!dnsQuery(want, type, nullptr, &reply) || (reply.rcode != 0 && reply.rcode != 3)) { reply.raw.release(); if (reply.error) *error = reply.error; return -1; }
        DnsRecord r;
        bool moved = false;
        uint32_t answersLeft = rd16(reinterpret_cast<uint8_t*>(reply.raw.data) + 6), negative = 60;
        // Follow CNAMEs in any order: rescan after each step along the chain.
        for (int step = 0; step < 12; step++) {
            bool stepped = false;
            uint32_t at = 0;
            for (uint32_t i = 0; i < answersLeft && dnsNextRecord(reply.raw, &at, &r); i++) {
                if (r.klass != 1 || !sameNoCase(r.name, want)) continue;
                const uint8_t* m = reinterpret_cast<const uint8_t*>(reply.raw.data);
                if (r.type == type && r.dataLen == (type == DNS_A ? 4u : 16u)) {
                    if (type == DNS_A) { if (count < 8) found[count++] = ipFrom4(rd32(m + r.data)); }
                    else if (count < 8) memcpy(found[count++].b, m + r.data, 16);
                    if (r.ttl < ttl) ttl = r.ttl;
                } else if (r.type == DNS_CNAME && count == 0) {
                    uint32_t p = r.data;
                    char next[256];
                    if (!getName(m, static_cast<uint32_t>(reply.raw.len), &p, next)) continue;
                    copyText(want, sizeof(want), next);
                    if (r.ttl < ttl) ttl = r.ttl;
                    stepped = moved = true;
                    break;
                }
            }
            if (!stepped) break;
        }
        if (!count) { // how long to remember "no": the SOA in the authority section
            uint32_t at = 0;
            while (dnsNextRecord(reply.raw, &at, &r))
                if (r.type == DNS_SOA && r.dataLen >= 20) {
                    uint32_t minimum = rd32(reinterpret_cast<const uint8_t*>(reply.raw.data) + r.data + r.dataLen - 4);
                    negative = r.ttl < minimum ? r.ttl : minimum;
                }
            if (negative > 900) negative = 900;
        }
        int code = reply.rcode;
        reply.raw.release();
        if (count || !moved || code == 3) {
            if (!count) ttl = negative;
            break;
        }
        // The chain left this reply without an address: ask for its end.
    }
    remember(fqdn, type, found, count, ttl);
    int n = count < max ? count : max;
    for (int i = 0; i < n; i++) ips[i] = found[i];
    return n;
}

static bool fromHosts(const char* host, IpAddr* ip, int family) {
    Buffer b;
    bool hit = false;
    g_fs.read("/etc/hosts", b);
    for (char* l = b.data; l && *l && !hit;) {
        char* end = l;
        while (*end && *end != '\n') end++;
        bool last = !*end;
        *end = '\0';
        for (char* c = l; *c; c++) if (*c == '#') { *c = '\0'; break; }
        IpAddr addr;
        bool first = true, valid = false;
        for (char* w = l; *w && !hit;) {
            while (*w == ' ' || *w == '\t') w++;
            char* e = w;
            while (*e && *e != ' ' && *e != '\t') e++;
            bool stop = !*e;
            *e = '\0';
            if (*w) {
                if (first) { valid = parseIpAddr(w, &addr) && !(family && addr.v4() != (family == 4)); first = false; }
                else if (valid && sameNoCase(w, host)) { *ip = addr; hit = true; }
            }
            if (stop) break;
            w = e + 1;
        }
        if (last) break;
        l = end + 1;
    }
    b.release();
    return hit;
}

bool netOnline() { return g_net->getInfo().ipAddress || haveIp6(); }
bool haveIp6(bool global) {
    for (const Ip6Address& a : g_net->getInfo().ip6)
        if (a.prefix && !a.tentative && (global ? a.ip.global6() : !a.ip.linkLocal()) && !g_net->getInfo().router6.none()) return true;
    return false;
}

// Both kinds of address, IPv6 first where it leads to the internet.
static int resolveBoth(const char* fqdn, IpAddr* ips, int max, int family, const char** error) {
    int n = 0, result = 0;
    bool six = family == 6 || (family == 0 && haveIp6(true));
    if (six) { result = resolve(fqdn, DNS_AAAA, ips, family ? max : max / 2, error); if (result > 0) n = result; }
    if (family != 6 && !interruptRequested()) {
        result = resolve(fqdn, DNS_A, ips + n, max - n, error);
        if (result > 0) n += result;
    }
    return n ? n : result;
}

int dnsLookup(const char* host, IpAddr* ips, int max, const char** error, int family) {
    *error = "Name or service not known";
    uint32_t len = static_cast<uint32_t>(strlen(host));
    if (!len || len > 253 || max < 1) return 0;
    if (parseIpAddr(host, ips)) return family && ips->v4() != (family == 4) ? 0 : 1;
    // Something that looks numeric but is not a valid address is never a name.
    bool numeric = true;
    for (uint32_t i = 0; i < len; i++) if (!((host[i] >= '0' && host[i] <= '9') || host[i] == '.')) numeric = false;
    if (numeric) return 0;
    uint8_t probe[256];
    if (!putName(probe, sizeof(probe), host)) return 0;
    if (fromHosts(host, ips, family)) return 1;

    char name[256];
    bool dotted = false, absolute = host[len - 1] == '.';
    for (uint32_t i = 0; i < len; i++) if (host[i] == '.') dotted = true;
    int result = 0;
    if (!dotted && !torModeActive()) { // a bare name belongs to the local domain first
        char domain[128] = "";
        Buffer b;
        if (!g_fs.read("/etc/resolv.conf", b)) {
            const char* s = findText(b.text(), "search ");
            for (uint32_t i = 0; s && s[7 + i] > ' ' && i < sizeof(domain) - 1; i++) { domain[i] = s[7 + i]; domain[i + 1] = '\0'; }
        }
        b.release();
        if (domain[0] && len + strlen(domain) + 3 < sizeof(name)) {
            formatText(name, sizeof(name), "%s.%s.", host, domain);
            result = resolveBoth(name, ips, max, family, error);
        }
    }
    if (result <= 0 && !interruptRequested()) {
        formatText(name, sizeof(name), absolute ? "%s" : "%s.", host);
        result = resolveBoth(name, ips, max, family, error);
    }
    if (result == 0) *error = "Name or service not known";
    return result > 0 ? result : 0;
}

void dnsConfigure(const NetworkInfo& info) {
    Buffer b;
    b.append("# Generated by the network setup. Public names go encrypted to 1.1.1.1, 9.9.9.9\n# or 8.8.8.8; these servers answer local names, or everything after\n# `sudo dns encrypt off`.\n");
    if (info.domain[0]) appendFormat(b, "search %s\n", info.domain);
    int n = 0;
    for (uint32_t s : info.dnsServers) if (s) { appendFormat(b, "nameserver %s\n", ipText(s)); n++; }
    for (const IpAddr& s : info.dns6) if (!s.none()) { appendFormat(b, "nameserver %s\n", ipText(s)); n++; }
    if (!n) b.append("# no DNS server was given: public ones\nnameserver 1.1.1.1\nnameserver 9.9.9.9\n");
    g_fs.write("/etc/resolv.conf", b.data, b.len);
    b.release();
    dnsFlush();
}
