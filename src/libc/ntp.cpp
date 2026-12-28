#include <ntp.hpp>
#include <clock.hpp>
#include <crypto.hpp>
#include <dns.hpp>
#include <interrupts.hpp>
#include <kernel.hpp>
#include <serial.hpp>
#include <string.hpp>
#include <task.hpp>
#include <text.hpp>
#include <tls.hpp>
#include <tormode.hpp>
#include <web.hpp>

static int64_t g_lastSync = 0;
int64_t ntpLastSync() { return g_lastSync; }

static int monthOf(const char* d) {
    for (int i = 0; i < 12; i++) if (d[0] == MONTHS[i][0] && d[1] == MONTHS[i][1] && d[2] == MONTHS[i][2]) return i + 1;
    return 0;
}
int64_t buildTime() {
    static const char D[] = __DATE__; // "Mmm dd yyyy"
    int day = (D[4] == ' ' ? 0 : D[4] - '0') * 10 + D[5] - '0';
    int year = (D[7] - '0') * 1000 + (D[8] - '0') * 100 + (D[9] - '0') * 10 + D[10] - '0';
    return joinTime(year, monthOf(D), day, 0, 0, 0) - 86400; // a day of slack for time zones
}

// ---------------------------------------------------------------------------
// AES-SIV-CMAC-256 (RFC 5297), the cipher NTS requires
// ---------------------------------------------------------------------------
static void doubleBlock(uint8_t b[16]) {
    uint8_t top = b[0] >> 7;
    for (int i = 0; i < 15; i++) b[i] = static_cast<uint8_t>((b[i] << 1) | (b[i + 1] >> 7));
    b[15] = static_cast<uint8_t>((b[15] << 1) ^ (top * 0x87));
}
// CMAC; `mix` (optional) is XORed into the last 16 bytes of the message.
static void cmac(const Aes128& k, const uint8_t* m, uint32_t len, const uint8_t* mix, uint8_t out[16]) {
    uint8_t sub[16] = {}, x[16] = {};
    aes128_encrypt_block(&k, sub, sub);
    doubleBlock(sub);
    bool whole = len && len % 16 == 0;
    if (!whole) doubleBlock(sub);
    uint32_t blocks = len ? (len + 15) / 16 : 1;
    for (uint32_t b = 0; b < blocks; b++) {
        for (uint32_t i = 0; i < 16; i++) {
            uint32_t at = b * 16 + i;
            uint8_t v = at < len ? m[at] : at == len ? 0x80 : 0;
            if (mix && at < len && at + 16 >= len) v ^= mix[at + 16 - len];
            x[i] ^= v;
            if (b == blocks - 1) x[i] ^= sub[i];
        }
        aes128_encrypt_block(&k, x, x);
    }
    memcpy(out, x, 16);
}
static void siv(const uint8_t key[32], const uint8_t* ad, uint32_t adLen, const uint8_t* nonce, uint32_t nonceLen, const uint8_t* text, uint32_t len, uint8_t v[16]) {
    Aes128 k;
    aes128_init(&k, key);
    uint8_t d[16] = {}, t[16];
    cmac(k, d, 16, nullptr, d);
    doubleBlock(d); cmac(k, ad, adLen, nullptr, t); for (int i = 0; i < 16; i++) d[i] ^= t[i];
    doubleBlock(d); cmac(k, nonce, nonceLen, nullptr, t); for (int i = 0; i < 16; i++) d[i] ^= t[i];
    if (len >= 16) { cmac(k, text, len, d, v); return; }
    doubleBlock(d);
    for (uint32_t i = 0; i < len; i++) d[i] ^= text[i];
    d[len] ^= 0x80;
    cmac(k, d, 16, nullptr, v);
}
static bool sivOpen(const uint8_t key[32], const uint8_t* ad, uint32_t adLen, const uint8_t* nonce, uint32_t nonceLen, uint8_t* c, uint32_t len) {
    if (len < 16) return false;
    uint8_t iv[16], v[16];
    memcpy(iv, c, 16);
    iv[8] &= 0x7F; iv[12] &= 0x7F;
    AesCtrState ctr;
    aes128_ctr_init(&ctr, key + 16, iv);
    aes128_ctr_crypt(&ctr, c + 16, c + 16, len - 16);
    siv(key, ad, adLen, nonce, nonceLen, c + 16, len - 16, v);
    return crypto_equal(v, c, 16);
}

// ---------------------------------------------------------------------------
// NTS
// ---------------------------------------------------------------------------
struct Session {
    uint8_t toServer[32], toClient[32];
    uint8_t cookie[256];
    uint32_t cookieLen;
    char host[128];
    uint16_t port;
    int64_t validFrom, validTo;
};
static uint32_t rd16(const uint8_t* p) { return static_cast<uint32_t>((p[0] << 8) | p[1]); }
static void wr16(uint8_t* p, uint32_t v) { p[0] = static_cast<uint8_t>(v >> 8); p[1] = static_cast<uint8_t>(v); }

static bool keyExchange(const char* server, Session* s) {
    memset(s, 0, sizeof(*s));
    copyText(s->host, sizeof(s->host), server);
    s->port = 123;
    IpAddr ip;
    const char* e;
    if (!dnsLookup(server, &ip, 1, &e)) return false;
    TcpConn* c = TcpConn::open(ip, 4460, nullptr, 2500);
    if (!c) return false;
    TlsClient* t = TlsClient::create(tcpTransport(c), TlsClient::WEB);
    bool ok = false;
    if (t) {
        t->setServerName(server);
        t->setAlpn("ntske/1");
        t->ignoreClock(); // the result is compared with the certificate's dates below
        // Protocol NTPv4, algorithm AES-SIV-CMAC-256, end of message.
        static const uint8_t ASK[] = {0x80, 1, 0, 2, 0, 0, 0x80, 4, 0, 2, 0, 15, 0x80, 0, 0, 0};
        bool algorithm = false;
        if (t->handshake(5000) && t->write(ASK, sizeof(ASK))) for (int i = 0; i < 40; i++) {
            uint8_t h[4], b[512];
            if (t->read(h, 4, 4000) != 4) break;
            uint32_t type = rd16(h) & 0x7FFF, n = rd16(h + 2);
            if (n > sizeof(b) || (n && t->read(b, n, 4000) != n)) break;
            if (type == 0) { ok = algorithm && s->cookieLen; break; }
            if (type == 2) break; // error
            if (type == 4) algorithm = n == 2 && rd16(b) == 15;
            if (type == 5 && !s->cookieLen && n && n <= sizeof(s->cookie)) { memcpy(s->cookie, b, n); s->cookieLen = n; }
            if (type == 6 && n && n < sizeof(s->host)) { memcpy(s->host, b, n); s->host[n] = '\0'; }
            if (type == 7 && n == 2) s->port = static_cast<uint16_t>(rd16(b));
        }
        uint8_t context[5] = {0, 0, 0, 15, 0};
        ok = ok && t->exportKey("EXPORTER-network-time-security", context, 5, s->toServer, 32);
        context[4] = 1;
        ok = ok && t->exportKey("EXPORTER-network-time-security", context, 5, s->toClient, 32);
        t->validity(&s->validFrom, &s->validTo);
    }
    TlsClient::destroy(t);
    c->close();
    return ok;
}

static const int64_t EPOCH = 2208988800LL; // 1900 to 1970
static int64_t stamp(const uint8_t* p) { // NTP timestamp to Unix milliseconds
    uint32_t s = (rd16(p) << 16) | rd16(p + 2), f = (rd16(p + 4) << 16) | rd16(p + 6);
    int64_t sec = static_cast<int64_t>(s) - EPOCH;
    if (!(s & 0x80000000u)) sec += 0x100000000LL; // era 1, from 2036
    return sec * 1000 + static_cast<int64_t>((static_cast<uint64_t>(f) * 1000) >> 32);
}

// Is the reply complete, for this very question, and made with the shared key?
static bool authentic(const Session& s, const uint8_t* unique, uint8_t* r, uint32_t n) {
    bool mine = false;
    for (uint32_t at = 48; at + 4 <= n;) {
        uint32_t type = rd16(r + at), len = rd16(r + at + 2);
        if (len < 4 || at + len > n) return false;
        uint8_t* d = r + at + 4;
        if (type == 0x0104 && len == 36) mine = crypto_equal(d, unique, 32);
        if (type == 0x0404) {
            if (len < 8) return false;
            uint32_t nonce = rd16(d), text = rd16(d + 2), padded = (nonce + 3) & ~3u;
            return mine && 8 + padded + text <= len && sivOpen(s.toClient, r, at, d + 4, nonce, d + 4 + padded, text);
        }
        at += len;
    }
    return false;
}

static bool askNts(const char* server, int64_t* offset) {
    Session* s = static_cast<Session*>(kmalloc(sizeof(Session)));
    if (!s) return false;
    IpAddr ip;
    const char* e;
    bool ok = false;
    if (keyExchange(server, s) && dnsLookup(s->host, &ip, 1, &e)) for (int attempt = 0; attempt < 2 && !ok && !interruptRequested(); attempt++) {
        uint8_t q[512], r[1200];
        memset(q, 0, sizeof(q));
        q[0] = 0x23; // version 4, client; random bits stand in for our time
        rng_bytes(q + 40, 8);
        uint32_t n = 48, c = (s->cookieLen + 3) & ~3u;
        wr16(q + n, 0x0104); wr16(q + n + 2, 36); rng_bytes(q + n + 4, 32);
        n += 36;
        wr16(q + n, 0x0204); wr16(q + n + 2, 4 + c); memcpy(q + n + 4, s->cookie, s->cookieLen);
        n += 4 + c;
        uint8_t* a = q + n;
        wr16(a, 0x0404); wr16(a + 2, 40); wr16(a + 4, 16); wr16(a + 6, 16);
        rng_bytes(a + 8, 16);
        siv(s->toServer, q, n, a + 8, 16, nullptr, 0, a + 24);
        n += 40;
        UdpSocket u;
        if (!u.open(ip, s->port)) break;
        int64_t sent = clockUnixMillis();
        if (!u.send(q, n)) break;
        uint32_t got = u.wait(r, sizeof(r), 1500);
        int64_t trip = clockUnixMillis() - sent;
        if (got < 48 || (r[0] & 7) != 4 || (r[0] >> 6) == 3 || r[1] < 1 || r[1] > 15 || !crypto_equal(r + 24, q + 40, 8) || !authentic(*s, q + 52, r, got)) continue;
        int64_t in = stamp(r + 32), out = stamp(r + 40);
        if (out < in || out - in > 1000) continue;
        *offset = out + (trip - (out - in)) / 2 - (sent + trip);
        // The certificate must be valid at the time it vouches for.
        ok = out / 1000 >= buildTime() && out / 1000 >= s->validFrom && out / 1000 <= s->validTo;
    }
    memset(s, 0, sizeof(*s));
    kfree(s);
    return ok;
}

// ---------------------------------------------------------------------------
// The Date header of an HTTPS answer
// ---------------------------------------------------------------------------
static int64_t parseHttpDate(const char* d) { // "Tue, 29 Dec 2026 08:49:37 GMT"
    if (strlen(d) != 29) return 0;
    int v[4], at[4] = {5, 17, 20, 23};
    for (int i = 0; i < 4; i++) {
        if (d[at[i]] < '0' || d[at[i]] > '9' || d[at[i] + 1] < '0' || d[at[i] + 1] > '9') return 0;
        v[i] = (d[at[i]] - '0') * 10 + d[at[i] + 1] - '0';
    }
    uint32_t year;
    char y[5];
    copyText(y, 5, d + 12);
    int month = monthOf(d + 8);
    return month && parseNumber(y, &year, 9999) ? joinTime(static_cast<int>(year), month, v[0], v[1], v[2], v[3]) : 0;
}
static bool askHttps(const char* server, int64_t* offset) {
    char url[64], date[40];
    formatText(url, sizeof(url), "https://%s/", server);
    WebRequest q;
    q.url = url;
    q.method = "HEAD";
    q.timeoutMs = 6000;
    q.clockUnknown = true;
    WebResult r;
    int64_t sent = clockUnixMillis();
    bool ok = webFetch(q, &r) && webHeader(r.head, "Date", date, sizeof(date));
    int64_t now = clockUnixMillis(), t = ok ? parseHttpDate(date) : 0;
    r.release();
    if (!t || t < buildTime() || t < r.validFrom || t > r.validTo) return false;
    // Whole seconds, stamped somewhere during the exchange.
    (void)sent;
    *offset = t * 1000 + 500 - now;
    return true;
}

// ---------------------------------------------------------------------------
static Mutex g_lock;
static bool agree(bool (*ask)(const char*, int64_t*), const char* const* servers, int count, int64_t within, NtpResult* res) {
    int64_t offsets[6];
    const char* names[6];
    int n = 0;
    for (int s = 0; s < count && !interruptRequested(); s++) {
        res->asked++;
        if (!ask(servers[s], &offsets[n])) continue;
        names[n++] = servers[s];
        res->answered++;
        for (int i = 0; i < n - 1; i++) {
            int64_t d = offsets[i] - offsets[n - 1];
            if (d > within || d < -within) continue;
            res->agreed = 2;
            res->offsetMs = offsets[i];
            copyText(res->server, sizeof(res->server), names[i]);
            return true;
        }
    }
    return false;
}

bool ntpSync(NtpResult* res) {
    static const char* const NTS[] = {"time.cloudflare.com", "nts.netnod.se", "ptbtime1.ptb.de", "nts.time.nl", "ptbtime2.ptb.de"};
    static const char* const SITES[] = {"www.cloudflare.com", "www.google.com", "www.wikipedia.org", "www.debian.org"};
    *res = NtpResult();
    Locked hold(g_lock);
    if (!hold.ok) { res->error = "interrupted"; return false; }
    bool ok = !torModeActive() && agree(askNts, NTS, 5, 1000, res);
    if (!ok && !interruptRequested()) ok = res->https = agree(askHttps, SITES, 4, 5000, res);
    if (!ok) {
        res->error = res->answered > 1 ? "the time servers do not agree" : "no two time servers answered";
        return false;
    }
    clockSet(clockUnixMillis() + res->offsetMs, CLOCK_NTP);
    g_lastSync = clockUnixTime();
    Serial::writeString("[ntp] clock synchronized with ");
    Serial::writeString(res->server);
    Serial::writeString(res->https ? " (HTTPS)\n" : " (NTS)\n");
    return true;
}

void timeEnsure() {
    static uint32_t lastTry = 0;
    if (clockSource() >= CLOCK_NTP) return;
    Locked hold(g_lock); // somebody may be at it already
    if (!hold.ok || clockSource() >= CLOCK_NTP || (lastTry && timerMillis() - lastTry < 600000)) return;
    lastTry = timerMillis() | 1;
    NtpResult r;
    if (!ntpSync(&r)) {
        if (interruptRequested()) lastTry = 0;
        Serial::writeString("[ntp] not synchronized: "); Serial::writeString(r.error); Serial::writeString("\n");
    }
}
