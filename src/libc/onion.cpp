#include <onion.hpp>
#include <clock.hpp>
#include <ed25519.hpp>
#include <interrupts.hpp>
#include <page.hpp>
#include <serial.hpp>
#include <shell.hpp>
#include <string.hpp>
#include <text.hpp>
#include <tor_verify.hpp>
#include <tormode.hpp>

namespace {
struct HsDir { uint8_t ed[32], key[32], id[20], index[32]; uint32_t ip; uint16_t port; bool known; };
struct Intro { uint8_t specs[240]; uint32_t specLen; uint8_t id[20], onionKey[32], authKey[32], encKey[32]; };
struct Descriptor { uint8_t subcred[32]; Intro intro[20]; int count; int64_t period; uint32_t gotMs; };
struct Service {
    uint32_t key;               // g_torSite of whom it is for
    char host[64];              // without subdomains
    TorCircuit* circuit;
    Descriptor* desc;
    bool building;
    uint32_t lastMs;
};
}
static Service g_services[12];
// All relays that keep descriptors, for one consensus.
static Mutex g_tableLock;
static HsDir* g_table = nullptr;
static int g_tableCount = 0;
static int64_t g_validAfter = 0, g_indexed = 0;
static uint8_t g_random[2][32];     // shared random values: previous, current
static bool g_haveRandom[2];
static const uint64_t PERIOD = 1440;    // minutes

static void log(const char* t) { Serial::writeString("[onion] "); Serial::writeString(t); Serial::writeString("\n"); }

bool isOnionHost(const char* host) { size_t n = strlen(host); return n > 6 && strcmp(host + n - 6, ".onion") == 0; }

// ---------------------------------------------------------------------------
// Small tools
// ---------------------------------------------------------------------------
static int value64(char c) { return c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52 : c == '+' ? 62 : c == '/' ? 63 : -1; }
// Reads until something that is neither base64 nor a line end. Returns the bytes.
static uint32_t from64(const char* t, const char* end, uint8_t* out, uint32_t cap) {
    uint32_t v = 0, bits = 0, n = 0;
    for (; t < end; t++) {
        int k = value64(*t);
        if (k < 0) { if (*t == '\n' || *t == '\r') continue; break; }
        v = v << 6 | static_cast<uint32_t>(k);
        if ((bits += 6) >= 8) { bits -= 8; if (n < cap) out[n++] = static_cast<uint8_t>(v >> bits); }
    }
    return n;
}
static void to64(const uint8_t* in, uint32_t n, char* out) { // no padding
    static const char A[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    uint32_t v = 0, bits = 0;
    for (uint32_t i = 0; i < n; i++) { v = v << 8 | in[i]; bits += 8; while (bits >= 6) { bits -= 6; *out++ = A[v >> bits & 63]; } }
    if (bits) *out++ = A[v << (6 - bits) & 63];
    *out = '\0';
}
static void put64(uint8_t* p, uint64_t v) { for (int i = 7; i >= 0; i--) { p[i] = static_cast<uint8_t>(v); v >>= 8; } }
static uint32_t number(const char*& p) { uint32_t v = 0; while (*p == ' ') p++; while (*p >= '0' && *p <= '9') v = v * 10 + static_cast<uint32_t>(*p++ - '0'); return v; }
static const char* line(const char* p) { while (*p && *p != '\n') p++; return *p ? p + 1 : p; }
static const char* word(const char* p) { while (*p && *p != ' ' && *p != '\n') p++; while (*p == ' ') p++; return p; }
// The rest of the line that begins with key, between p and end.
static const char* find(const char* p, const char* end, const char* key) {
    for (; p < end && *p; p = line(p)) if (startsWith(p, key)) return p + strlen(key);
    return nullptr;
}
static uint32_t random(uint32_t below) { uint32_t v; rng_bytes(reinterpret_cast<uint8_t*>(&v), 4); return v % below; }

// Hash of several pieces in a row.
struct Piece { const void* p; uint32_t n; };
static void hash(uint8_t out[32], const Piece* list, int count) {
    Sha3Ctx c;
    sha3_init(&c);
    for (int i = 0; i < count; i++) sha3_update(&c, list[i].p, list[i].n);
    sha3_final(&c, out, 32);
}
static void mac(uint8_t out[32], const uint8_t* key, uint32_t keyLen, const Piece* list, int count) {
    uint8_t size[8];
    put64(size, keyLen);
    Sha3Ctx c;
    sha3_init(&c);
    sha3_update(&c, size, 8);
    sha3_update(&c, key, keyLen);
    for (int i = 0; i < count; i++) sha3_update(&c, list[i].p, list[i].n);
    sha3_final(&c, out, 32);
}
static void aes256ctr(const uint8_t key[32], const uint8_t* iv, uint8_t* p, uint32_t n) {
    uint8_t schedule[240], counter[16] = {}, stream[16];
    if (iv) memcpy(counter, iv, 16);
    aes_expand_key(key, 32, schedule);
    for (uint32_t i = 0; i < n; i++) {
        if (i % 16 == 0) { aes_encrypt_block(schedule, 14, counter, stream); for (int k = 15; k >= 0 && !++counter[k]; k--) {} }
        p[i] ^= stream[i % 16];
    }
}

// ---------------------------------------------------------------------------
// Directory requests inside a circuit
// ---------------------------------------------------------------------------
static bool ask(TorStream* s, const char* path) {
    char q[4300];
    formatText(q, sizeof(q), "GET %s HTTP/1.0\r\n\r\n", path);
    return s && s->waitOpen(10000) && s->send(reinterpret_cast<const uint8_t*>(q), static_cast<uint32_t>(strlen(q)));
}
// The whole answer, unpacked. Returns the HTTP status, 0 if none.
static int answer(TorStream* s, Buffer& out, uint32_t timeoutMs) {
    Buffer raw;
    uint8_t* chunk = static_cast<uint8_t*>(kmalloc(8192));
    for (uint32_t n; chunk && (n = s->readSome(chunk, 8192, timeoutMs)) != 0;) if (!raw.append(chunk, n)) break;
    kfree(chunk);
    const char* t = raw.text();
    const char* body = findText(t, "\r\n\r\n");
    int status = startsWith(t, "HTTP/1.") && raw.len > 12 ? (t[9] - '0') * 100 + (t[10] - '0') * 10 + t[11] - '0' : 0;
    out.clear();
    if (status == 200 && body) {
        body += 4;
        size_t n = raw.len - static_cast<size_t>(body - t);
        const uint8_t* b = reinterpret_cast<const uint8_t*>(body);
        bool packed = n > 2 && (b[0] & 15) == 8 && (b[0] * 256 + b[1]) % 31 == 0;
        if (packed ? !gunzip(b, n, out, 16u << 20) : !out.append(b, n)) status = 0;
    }
    raw.release();
    return status;
}
static int get(TorCircuit& c, const char* path, Buffer& out, uint32_t timeoutMs) {
    TorStream* s = c.beginDir();
    int status = ask(s, path) ? answer(s, out, timeoutMs) : 0;
    if (s) s->close();
    return status;
}

// ---------------------------------------------------------------------------
// The table of relays that keep descriptors. The usual relay list does not say
// their Ed25519 names, so this reads the small-descriptor one, checks its
// signatures the same way, and then all the descriptors, each named by its hash.
// ---------------------------------------------------------------------------
static bool readList(TorCircuit& guard, HsDir*& table, uint8_t (*&digests)[32], int& count) {
    Buffer list, certs;
    bool ok = false;
    ConsensusHasher* h = static_cast<ConsensusHasher*>(kmallocAny(sizeof(ConsensusHasher)));
    if (h && get(guard, "/tor/status-vote/current/consensus-microdesc.z", list, 20000) == 200 && get(guard, "/tor/keys/all.z", certs, 20000) == 200) {
        consensusHashInit(h, true);
        consensusHashFeed(h, reinterpret_cast<const uint8_t*>(list.text()), static_cast<uint32_t>(list.len));
        const char *t = list.text(), *end = t + list.len, *after = find(t, end, "valid-after "), *until = find(t, end, "valid-until ");
        int64_t now = clockUnixTime();
        ok = after && until && now > torParseTime(after) - 86400 && now < torParseTime(until) + 86400 && consensusCountSignatures(h, certs.text(), now) >= TOR_AUTHORITY_QUORUM;
        if (!ok) log("relay list rejected");
        if (ok) {
            g_validAfter = torParseTime(after);
            const char* const NAMES[2] = {"shared-rand-previous-value ", "shared-rand-current-value "};
            for (int i = 0; i < 2; i++) { const char* v = find(t, end, NAMES[i]); g_haveRandom[i] = v && from64(word(v), end, g_random[i], 32) == 32; }
            int all = 0;
            for (const char* p = t; *p; p = line(p)) if (p[0] == 'r' && p[1] == ' ') all++;
            table = static_cast<HsDir*>(kmallocAny(static_cast<size_t>(all + 1) * sizeof(HsDir)));
            digests = static_cast<uint8_t (*)[32]>(kmallocAny(static_cast<size_t>(all + 1) * 32));
            ok = table && digests;
            HsDir r;
            uint8_t digest[32];
            bool have = false;
            for (const char* p = t; ok && *p; p = line(p)) {
                if (p[0] == 'r' && p[1] == ' ') { // r nickname id date time ip orport dirport
                    memset(&r, 0, sizeof(r));
                    const char* q = word(p + 2);
                    have = from64(q, end, r.id, 20) == 20;
                    q = word(word(word(q)));
                    for (int i = 0; i < 4; i++) { r.ip = r.ip << 8 | (number(q) & 255); if (*q == '.') q++; }
                    r.port = static_cast<uint16_t>(number(q));
                } else if (p[0] == 'm' && p[1] == ' ') have = have && from64(p + 2, end, digest, 32) == 32;
                else if (p[0] == 's' && p[1] == ' ' && have) {
                    const char* stop = line(p);
                    auto flag = [&](const char* name) { for (const char* q = p + 1; q < stop; q++) if (*q == ' ' && startsWith(q, name)) return true; return false; };
                    if (flag(" HSDir") && flag(" Running") && !flag(" Sybil") && count < all) { table[count] = r; memcpy(digests[count++], digest, 32); }
                    have = false;
                    if (count % 256 == 0) cpuRelax();
                }
            }
        }
    }
    kfree(h);
    list.release();
    certs.release();
    return ok && count > 0;
}
static bool readDescriptors(TorCircuit& guard, HsDir* table, const uint8_t (*digests)[32], int count) {
    static const int EACH = 90, AT_ONCE = 8;
    char* path = static_cast<char*>(kmalloc(4200));
    Buffer text;
    int known = 0;
    for (int from = 0; path && from < count && guard.alive() && !interruptRequested(); from += EACH * AT_ONCE) {
        TorStream* s[AT_ONCE] = {};
        for (int k = 0; k < AT_ONCE && from + k * EACH < count; k++) s[k] = guard.beginDir();
        for (int k = 0; k < AT_ONCE; k++) {
            if (!s[k]) continue;
            copyText(path, 4200, "/tor/micro/d/");
            char* at = path + strlen(path);
            for (int i = from + k * EACH; i < count && i < from + (k + 1) * EACH; i++) { to64(digests[i], 32, at); at += strlen(at); *at++ = '-'; }
            memcpy(at - 1, ".z", 3);
            if (!ask(s[k], path)) { s[k]->close(); s[k] = nullptr; }
        }
        for (int k = 0; k < AT_ONCE; k++) {
            if (!s[k]) continue;
            if (answer(s[k], text, 15000) == 200) for (const char* p = text.text(); *p;) { // each starts with "onion-key"
                const char* e = line(p);
                while (*e && !startsWith(e, "onion-key")) e = line(e);
                uint8_t d[32];
                sha256(reinterpret_cast<const uint8_t*>(p), static_cast<uint32_t>(e - p), d);
                for (int i = from + k * EACH; i < count && i < from + (k + 1) * EACH; i++) {
                    if (memcmp(digests[i], d, 32)) continue;
                    const char *key = find(p, e, "ntor-onion-key "), *id = find(p, e, "id ed25519 ");
                    if (key && id && from64(key, e, table[i].key, 32) == 32 && from64(id, e, table[i].ed, 32) == 32) { table[i].known = true; known++; }
                    break;
                }
                p = e;
            }
            s[k]->close();
        }
    }
    text.release();
    kfree(path);
    return known > count * 9 / 10;
}
// Number of the time period, and which random value its positions use.
static int64_t periodNow(int* which) {
    int64_t minutes = g_validAfter / 60;
    int hour = static_cast<int>(minutes / 60 % 24);
    *which = hour >= 12 ? 1 : 0; // periods start at 12:00, new random values at 00:00
    return (minutes - 720) / static_cast<int64_t>(PERIOD);
}
static bool loadTable(char* why, uint32_t whyCap) {
    Locked hold(g_tableLock);
    if (!hold.ok) return false;
    if (!g_table || clockUnixTime() > g_validAfter + 3 * 3600) {
        for (int attempt = 0; attempt < 3 && !interruptRequested(); attempt++) {
            TorCircuit* guard = torModeGuard();
            if (!guard) continue;
            HsDir* table = nullptr;
            uint8_t (*digests)[32] = nullptr;
            int count = 0;
            uint32_t start = timerMillis();
            bool ok = readList(*guard, table, digests, count) && readDescriptors(*guard, table, digests, count);
            guard->close();
            kfree(digests);
            if (ok) {
                kfree(g_table);
                g_table = table;
                g_tableCount = count;
                g_indexed = 0;
                char t[80];
                formatText(t, sizeof(t), "%d directory relays known after %u ms", count, timerMillis() - start);
                log(t);
                break;
            }
            kfree(table);
        }
        if (!g_table) { copyText(why, whyCap, "the list of onion directories could not be loaded"); return false; }
    }
    int which;
    int64_t period = periodNow(&which);
    if (!g_haveRandom[which]) { copyText(why, whyCap, "the Tor network has no shared random value now"); return false; }
    if (g_indexed != g_validAfter) {
        uint8_t n[16];
        put64(n, static_cast<uint64_t>(period));
        put64(n + 8, PERIOD);
        for (int i = 0; i < g_tableCount; i++) { const Piece p[] = {{"node-idx", 8}, {g_table[i].ed, 32}, {g_random[which], 32}, {n, 16}}; hash(g_table[i].index, p, 4); }
        g_indexed = g_validAfter;
    }
    return true;
}

static bool g_preparing = false;
static void prepareTask(void*) {
    char why[96];
    g_torOnce = g_torQuiet = true;
    loadTable(why, sizeof(why));
    g_preparing = false;
}
void onionPrepare() {
    if (g_preparing || (g_table && clockUnixTime() <= g_validAfter + 3 * 3600)) return;
    g_preparing = taskStart(prepareTask, nullptr, "tor-onions") != nullptr;
}

// ---------------------------------------------------------------------------
// The descriptor of a service
// ---------------------------------------------------------------------------
static bool openLayer(const uint8_t* blinded, const uint8_t* subcred, uint64_t revision, const char* name, const Buffer& in, Buffer& out) {
    if (in.len < 48 + 1) return false;
    const uint8_t* d = reinterpret_cast<const uint8_t*>(in.data);
    uint8_t keys[80], secret[32 + 32 + 8 + 16 + 32], sum[32], sizes[8];
    uint32_t n = static_cast<uint32_t>(in.len) - 48, k = static_cast<uint32_t>(strlen(name));
    memcpy(secret, blinded, 32);
    memcpy(secret + 32, subcred, 32);
    put64(secret + 64, revision);
    memcpy(secret + 72, d, 16);
    memcpy(secret + 88, name, k);
    shake256(secret, 88 + k, keys, 80);     // key 32, IV 16, MAC key 32
    put64(sizes, 16);
    const Piece p[] = {{sizes, 8}, {d, 16}, {d + 16, n}};
    mac(sum, keys + 48, 32, p, 3);
    if (!crypto_equal(sum, d + 16 + n, 32)) return false;
    out.clear();
    if (!out.append(d + 16, n)) return false;
    aes256ctr(keys, keys + 32, reinterpret_cast<uint8_t*>(out.data), n);
    return true;
}
// The base64 between "-----BEGIN MESSAGE-----" and its end, after p.
static bool message(const char* p, Buffer& out) {
    p = p ? findText(p, "-----BEGIN MESSAGE-----\n") : nullptr;
    if (!p) return false;
    p += 24;
    const char* end = findText(p, "-----END");
    if (!end) return false;
    size_t n = static_cast<size_t>(end - p) * 3 / 4 + 4;
    uint8_t* d = static_cast<uint8_t*>(kmallocAny(n));
    if (!d) return false;
    out.clear();
    bool ok = out.append(d, 0) && out.append(d, from64(p, end, d, static_cast<uint32_t>(n)));
    kfree(d);
    return ok;
}
// The key inside a certificate, which starts on the line after p.
static bool certKey(const char* p, uint8_t type, uint8_t* cert, uint32_t cap, uint32_t* len) {
    p = p ? findText(p, "-----BEGIN ED25519 CERT-----\n") : nullptr;
    if (!p) return false;
    p += 29;
    const char* end = findText(p, "-----END");
    *len = end ? from64(p, end, cert, cap) : 0;
    return *len >= 40 + 64 && cert[0] == 1 && cert[1] == type;
}
static bool readDescriptor(const Buffer& text, const uint8_t* blinded, const uint8_t* subcred, Descriptor& out) {
    const char *t = text.text(), *end = t + text.len, *sig = nullptr;
    for (const char* p = t; *p; p = line(p)) if (startsWith(p, "signature ")) sig = p;
    const char *rev = find(t, end, "revision-counter "), *cert = find(t, end, "descriptor-signing-key-cert"), *body = find(t, end, "superencrypted");
    if (!startsWith(t, "hs-descriptor 3\n") || !sig || !rev || !cert || !body) return false;
    // The address signs a short-lived key, and that key the descriptor.
    uint8_t c[256], s[64];
    uint32_t n;
    if (!certKey(cert, 8, c, sizeof(c), &n) || !ed25519_verify(blinded, c, n - 64, c + n - 64) || from64(sig + 10, end, s, 64) != 64) return false;
    uint32_t hours = static_cast<uint32_t>(c[2]) << 24 | static_cast<uint32_t>(c[3]) << 16 | static_cast<uint32_t>(c[4]) << 8 | c[5];
    if (static_cast<int64_t>(hours) * 3600 < clockUnixTime() - 86400) return false;
    static const char PREFIX[] = "Tor onion service descriptor sig v3";
    Buffer all, sealed, one;
    all.append(PREFIX);
    all.append(t, static_cast<size_t>(sig - t));
    bool ok = ed25519_verify(c + 7, reinterpret_cast<const uint8_t*>(all.text()), static_cast<uint32_t>(all.len), s);
    all.release();
    uint64_t revision = 0;
    for (; *rev >= '0' && *rev <= '9'; rev++) revision = revision * 10 + static_cast<uint64_t>(*rev - '0');
    ok = ok && message(body, sealed) && openLayer(blinded, subcred, revision, "hsdir-superencrypted-data", sealed, one) && message(findText(one.text(), "\nencrypted"), sealed);
    one.clear();
    if (ok && !openLayer(blinded, subcred, revision, "hsdir-encrypted-data", sealed, one)) { log("this service wants a password (client authorization)"); ok = false; }
    if (ok) {
        const char *p = one.text(), *stop = p + strlen(p);
        for (p = find(p, stop, "introduction-point "); p && out.count < 20;) {
            const char *next = find(p, stop, "introduction-point "), *e = next ? next : stop;
            Intro& k = out.intro[out.count];
            memset(&k, 0, sizeof(k));
            k.specLen = from64(p, line(p), k.specs, sizeof(k.specs));
            const char *key = find(p, e, "onion-key ntor "), *enc = find(p, e, "enc-key ntor "), *auth = find(p, e, "auth-key");
            bool good = k.specLen > 1 && key && enc && auth && from64(key, line(key), k.onionKey, 32) == 32 && from64(enc, line(enc), k.encKey, 32) == 32 && certKey(auth, 9, c, sizeof(c), &n);
            if (good) memcpy(k.authKey, c + 7, 32);
            bool haveId = false; // the RSA name is needed for the handshake
            for (uint32_t at = 1, i = 0; i < k.specs[0] && at + 2 <= k.specLen; i++) {
                uint32_t len = k.specs[at + 1];
                if (at + 2 + len > k.specLen) { good = false; break; }
                if (k.specs[at] == 2 && len == 20) { memcpy(k.id, k.specs + at + 2, 20); haveId = true; }
                at += 2 + len;
            }
            if (good && haveId) out.count++;
            p = next;
        }
    }
    sealed.release();
    if (one.data) memset(one.data, 0, one.cap);
    one.release();
    return ok && out.count;
}

// Key of this period, derived from the address, so the directories cannot tell
// which service they store.
static bool blind(const uint8_t pub[32], int64_t period, uint8_t blinded[32], uint8_t subcred[32]) {
    static const char BASE[] = "(15112221349535400772501151409588531511454012693041857206046113283949847762202, 46316835694926478169428394003475163141307993866256225615783033603165251855960)";
    uint8_t n[16], h[32], cred[32];
    put64(n, static_cast<uint64_t>(period));
    put64(n + 8, PERIOD);
    const Piece p[] = {{"Derive temporary signing key", 29}, {pub, 32}, {BASE, sizeof(BASE) - 1}, {"key-blind", 9}, {n, 16}};
    hash(h, p, 5);
    h[0] &= 248; h[31] &= 63; h[31] |= 64;
    if (!ed25519_multiply(blinded, h, pub)) return false;
    const Piece a[] = {{"credential", 10}, {pub, 32}};
    hash(cred, a, 2);
    const Piece b[] = {{"subcredential", 13}, {cred, 32}, {blinded, 32}};
    hash(subcred, b, 3);
    return true;
}

static bool fetchDescriptor(const uint8_t pub[32], Descriptor& out, char* why, uint32_t whyCap) {
    int which;
    int64_t period = periodNow(&which);
    uint8_t blinded[32];
    if (!blind(pub, period, blinded, out.subcred)) { copyText(why, whyCap, "not a valid onion address"); return false; }
    out.period = period;
    out.count = 0;
    // Three relays after each of two places on the ring are responsible.
    int chosen[6], count = 0;
    for (uint64_t replica = 1; replica <= 2; replica++) {
        uint8_t n[24], place[32];
        put64(n, replica); put64(n + 8, PERIOD); put64(n + 16, static_cast<uint64_t>(period));
        const Piece p[] = {{"store-at-idx", 12}, {blinded, 32}, {n, 24}};
        hash(place, p, 3);
        for (int k = 0; k < 3; k++) {
            int best = -1;
            bool bestAfter = false;
            for (int i = 0; i < g_tableCount; i++) {
                if (!g_table[i].known) continue;
                bool taken = false;
                for (int j = 0; j < count; j++) taken = taken || chosen[j] == i;
                if (taken) continue;
                bool after = memcmp(g_table[i].index, place, 32) >= 0; // else it comes after going around
                if (best < 0 || (after != bestAfter ? after : memcmp(g_table[i].index, g_table[best].index, 32) < 0)) { best = i; bestAfter = after; }
            }
            if (best >= 0) chosen[count++] = best;
        }
    }
    char path[80] = "/tor/hs/3/";
    to64(blinded, 32, path + 10);
    int asked = 0, missing = 0;
    copyText(why, whyCap, "no onion directory answered");
    while (count && asked < 6 && !interruptRequested()) {
        int k = static_cast<int>(random(static_cast<uint32_t>(count)));
        HsDir d = g_table[chosen[k]];
        chosen[k] = chosen[--count];
        TorCircuit* c = torModeTake();
        if (!c) { copyText(why, whyCap, "no circuit"); return false; }
        asked++;
        TorRelay r;
        memset(&r, 0, sizeof(r));
        memcpy(r.id, d.id, 20);
        r.ip = d.ip;
        r.orPort = d.port;
        Buffer text;
        int status = c->extend(r, d.key, 10000) ? get(*c, path, text, 10000) : 0;
        c->close();
        bool ok = status == 200 && readDescriptor(text, blinded, out.subcred, out);
        char t[80];
        formatText(t, sizeof(t), "directory %d: status %d, %d introduction points", asked, status, out.count);
        log(t);
        text.release();
        if (ok) { out.gotMs = timerMillis(); return true; }
        if (status == 200) copyText(why, whyCap, "its descriptor could not be read; it may need a password");
        if (status == 404 && ++missing == 4) { copyText(why, whyCap, "no such onion site, or it is offline"); return false; }
    }
    if (missing && missing == asked) copyText(why, whyCap, "no such onion site, or it is offline");
    return false;
}

// ---------------------------------------------------------------------------
// Introduction and rendezvous
// ---------------------------------------------------------------------------
static const char PROTO[] = "tor-hs-ntor-curve25519-sha3-256-1";
static const uint32_t PROTO_LEN = sizeof(PROTO) - 1;

static bool introduce(const Descriptor& desc, const Intro& at, TorCircuit& meet, const uint8_t cookie[20], const uint8_t x[32], const uint8_t X[32], const char** problem) {
    *problem = "the introduction point does not answer";
    TorCircuit* c = torModeTake();
    if (!c) return false;
    bool ok = c->extendTo(at.specs, at.specLen, at.id, at.onionKey, 10000);
    if (ok) {
        uint8_t m[490], keys[64], shared[32], in[32 + 32 + 32 + 32 + 2 * PROTO_LEN + 64 + 32];
        memset(m, 0, sizeof(m));
        uint32_t n = 20;
        m[n++] = 2; m[n++] = 0; m[n++] = 32;
        memcpy(m + n, at.authKey, 32); n += 32;
        m[n++] = 0;                 // no extensions
        memcpy(m + n, X, 32); n += 32;
        uint32_t secret = n;        // encrypted from here
        memcpy(m + n, cookie, 20); n += 20;
        m[n++] = 0;
        m[n++] = 1; m[n++] = 0; m[n++] = 32;
        const TorRelay& r = meet.path[2]; // where to meet
        memcpy(m + n, meet.hopKey[2], 32); n += 32;
        m[n++] = 2;
        m[n++] = 0; m[n++] = 6;
        for (int i = 3; i >= 0; i--) m[n++] = static_cast<uint8_t>(r.ip >> 8 * i);
        m[n++] = static_cast<uint8_t>(r.orPort >> 8); m[n++] = static_cast<uint8_t>(r.orPort);
        m[n++] = 2; m[n++] = 20;
        memcpy(m + n, r.id, 20); n += 20;
        if (n < secret + 200) n = secret + 200; // always the same size

        x25519_scalarmult(shared, x, at.encKey);
        uint32_t k = 0;
        auto add = [&](const void* p, uint32_t len) { memcpy(in + k, p, len); k += len; };
        add(shared, 32); add(at.authKey, 32); add(X, 32); add(at.encKey, 32); add(PROTO, PROTO_LEN);
        add(PROTO, PROTO_LEN); add(":hs_key_extract", 15);
        add(PROTO, PROTO_LEN); add(":hs_key_expand", 14); add(desc.subcred, 32);
        shake256(in, k, keys, 64);
        aes256ctr(keys, nullptr, m + secret, n - secret);
        const Piece p[] = {{m, n}};
        mac(m + n, keys + 32, 32, p, 1);
        n += 32;
        memset(in, 0, sizeof(in));
        ok = c->control(34, m, static_cast<uint16_t>(n)) && c->waitAnswer(40, 15000);
        if (ok && (c->answerData[0] || c->answerData[1])) { ok = false; *problem = "the introduction point does not know the service any more"; }
    }
    c->close();
    return ok;
}
static bool finish(TorCircuit& meet, const Intro& at, const uint8_t x[32], const uint8_t X[32]) {
    const uint8_t *Y = meet.answerData, *proof = Y + 32;
    uint8_t in[32 * 6 + PROTO_LEN], sum[32], seed[32], check[32], keys[128];
    x25519_scalarmult(in, x, Y);
    x25519_scalarmult(in + 32, x, at.encKey);
    memcpy(in + 64, at.authKey, 32);
    memcpy(in + 96, at.encKey, 32);
    memcpy(in + 128, X, 32);
    memcpy(in + 160, Y, 32);
    memcpy(in + 192, PROTO, PROTO_LEN);
    const Piece verify[] = {{PROTO, PROTO_LEN}, {":hs_verify", 10}}, extract[] = {{PROTO, PROTO_LEN}, {":hs_key_extract", 15}}, last[] = {{PROTO, PROTO_LEN}, {":hs_mac", 7}};
    mac(sum, in, sizeof(in), verify, 2);
    mac(seed, in, sizeof(in), extract, 2);
    uint8_t auth[32 * 5 + PROTO_LEN + 6];
    memcpy(auth, sum, 32);
    memcpy(auth + 32, at.authKey, 32);
    memcpy(auth + 64, at.encKey, 32);
    memcpy(auth + 96, Y, 32);
    memcpy(auth + 128, X, 32);
    memcpy(auth + 160, PROTO, PROTO_LEN);
    memcpy(auth + 160 + PROTO_LEN, "Server", 6);
    mac(check, auth, sizeof(auth), last, 2);
    if (!crypto_equal(check, proof, 32)) { log("the service did not prove who it is"); return false; }
    uint8_t expand[32 + PROTO_LEN + 14];
    memcpy(expand, seed, 32);
    memcpy(expand + 32, PROTO, PROTO_LEN);
    memcpy(expand + 32 + PROTO_LEN, ":hs_key_expand", 14);
    shake256(expand, sizeof(expand), keys, 128);
    meet.addOnionHop(keys);
    memset(in, 0, sizeof(in)); memset(keys, 0, sizeof(keys)); memset(seed, 0, sizeof(seed));
    return true;
}
static TorCircuit* meetService(const Descriptor& desc, char* why, uint32_t whyCap) {
    uint8_t order[20];
    for (int i = 0; i < desc.count; i++) order[i] = static_cast<uint8_t>(i);
    for (int i = desc.count - 1; i > 0; i--) { int k = static_cast<int>(random(static_cast<uint32_t>(i + 1))); uint8_t t = order[i]; order[i] = order[k]; order[k] = t; }
    TorCircuit* meet = nullptr;
    for (int i = 0; i < desc.count && i < 4 && !interruptRequested(); i++) {
        const Intro& at = desc.intro[order[i]];
        uint8_t cookie[20], x[32], X[32];
        rng_bytes(cookie, 20);
        rng_bytes(x, 32);
        x25519_base(X, x);
        meet = torModeTake();
        if (!meet) { copyText(why, whyCap, "no circuit"); return nullptr; }
        const char* problem = "the meeting point does not answer";
        if (meet->control(33, cookie, 20) && meet->waitAnswer(39, 10000)) {
            meet->answer = 0;
            if (introduce(desc, at, *meet, cookie, x, X, &problem)) {
                problem = "the site was told but did not come to the meeting point";
                if (meet->waitAnswer(37, 25000) && finish(*meet, at, x, X)) { log("rendezvous complete"); memset(x, 0, 32); return meet; }
            }
        }
        copyText(why, whyCap, problem);
        log(problem);
        meet->close();
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// Connections
// ---------------------------------------------------------------------------
static void drop(Service& s) {
    if (s.circuit && !s.circuit->streams) s.circuit->close(); // else torModeClose() does it
    s.circuit = nullptr;
    if (s.desc) { memset(static_cast<void*>(s.desc), 0, sizeof(Descriptor)); kfree(s.desc); }
    memset(static_cast<void*>(&s), 0, sizeof(s));
}
bool onionUses(const TorCircuit* c) { for (const Service& s : g_services) if (s.circuit == c) return true; return false; }
TorCircuit* onionCircuit(uint32_t site) { for (Service& s : g_services) if (s.circuit && s.key == site && s.circuit->alive()) return s.circuit; return nullptr; }
void onionForget(uint8_t owner, bool all) { for (Service& s : g_services) if ((all || (s.key && s.key >> 24 == owner)) && !s.building) drop(s); }

static bool addressKey(const char* host, uint8_t pub[32]) { // base32: key, checksum, version
    uint8_t b[35];
    uint32_t v = 0, bits = 0, n = 0;
    for (int i = 0; i < 56; i++) {
        char c = lowerChar(host[i]);
        int k = c >= 'a' && c <= 'z' ? c - 'a' : c >= '2' && c <= '7' ? c - '2' + 26 : -1;
        if (k < 0) return false;
        v = v << 5 | static_cast<uint32_t>(k);
        if ((bits += 5) >= 8) { bits -= 8; b[n++] = static_cast<uint8_t>(v >> bits); }
    }
    uint8_t sum[32];
    const Piece p[] = {{".onion checksum", 15}, {b, 32}, {b + 34, 1}};
    hash(sum, p, 3);
    memcpy(pub, b, 32);
    return b[34] == 3 && sum[0] == b[32] && sum[1] == b[33];
}

TorStream* onionConnect(const char* host, uint16_t port, char* why, uint32_t whyCap) {
    size_t n = strlen(host) - 6; // the name in front of ".onion", without subdomains
    const char* name = host + n;
    while (name > host && name[-1] != '.') name--;
    uint8_t pub[32];
    if (static_cast<size_t>(host + n - name) == 16) { copyText(why, whyCap, "this is an old onion address (version 2), which Tor no longer supports"); return nullptr; }
    if (host + n - name != 56 || !addressKey(name, pub)) { copyText(why, whyCap, "this onion address has a typing error"); return nullptr; }
    for (int attempt = 0; attempt < 3 && !interruptRequested(); attempt++) {
        Service* s = nullptr;
        for (Service& k : g_services) if (k.key == g_torSite && memcmp(k.host, name, 56) == 0) s = &k;
        if (!s) {
            for (Service& k : g_services) if (!k.building && (!s || !k.host[0] || (s->host[0] && k.lastMs < s->lastMs))) s = &k;
            if (!s) { cpuRelax(); attempt--; continue; }
            drop(*s);
            s->key = g_torSite;
            memcpy(s->host, name, 56);
        }
        if (s->building) { cpuRelax(); attempt--; continue; } // another task does it
        s->lastMs = timerMillis();
        if (s->circuit && !s->circuit->alive()) { if (!s->circuit->streams) s->circuit->close(); s->circuit = nullptr; }
        if (!s->circuit) {
            s->building = true;
            bool ok = loadTable(why, whyCap);
            int which;
            if (s->desc && (s->desc->period != periodNow(&which) || timerMillis() - s->desc->gotMs > 1800000 || attempt)) { kfree(s->desc); s->desc = nullptr; }
            if (ok && !s->desc) {
                s->desc = static_cast<Descriptor*>(kmallocAny(sizeof(Descriptor)));
                ok = s->desc && fetchDescriptor(pub, *s->desc, why, whyCap);
                if (!ok) { kfree(s->desc); s->desc = nullptr; }
            }
            if (ok) s->circuit = meetService(*s->desc, why, whyCap);
            s->building = false;
            if (!s->circuit) { if (!ok) return nullptr; continue; }
        }
        TorStream* t = s->circuit->begin("", port);
        if (t && t->waitOpen(30000)) return t;
        bool said = t && t->state == TorStream::ENDED && t->circuit->alive();
        copyText(why, whyCap, said ? "the site does not offer this port" : "the site stopped answering");
        if (t) torModeClose(t);
        if (said) return nullptr;
        if (s->circuit) { if (!s->circuit->streams) s->circuit->close(); s->circuit = nullptr; }
    }
    return nullptr;
}
