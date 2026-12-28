#include <tls.hpp>
#include <crypto.hpp>
#include <heap.hpp>
#include <interrupts.hpp>
#include <string.hpp>
#include <serial.hpp>
#include <clock.hpp>

// See tls.hpp for how servers are authenticated.

enum : uint8_t { REC_CHANGE_CIPHER = 0x14, REC_ALERT = 0x15, REC_HANDSHAKE = 0x16, REC_APPDATA = 0x17 };
enum : uint8_t {
    HS_CLIENT_HELLO = 1, HS_SERVER_HELLO = 2, HS_NEW_SESSION_TICKET = 4, HS_ENCRYPTED_EXTENSIONS = 8,
    HS_CERTIFICATE = 11, HS_SERVER_KEY_EXCHANGE = 12, HS_CERTIFICATE_REQUEST = 13, HS_SERVER_HELLO_DONE = 14,
    HS_CERTIFICATE_VERIFY = 15, HS_CLIENT_KEY_EXCHANGE = 16, HS_FINISHED = 20, HS_CERTIFICATE_STATUS = 22,
    HS_KEY_UPDATE = 24
};
enum : uint16_t { GROUP_P256 = 0x0017, GROUP_P384 = 0x0018, GROUP_X25519 = 0x001d };

enum KeyExchange : uint8_t { KX_ANY, KX_ECDHE, KX_DHE, KX_RSA };
struct Suite {
    uint16_t id;
    KeyExchange kx;     // KX_ANY = TLS 1.3
    AeadAlg aead;       // for CBC suites only the key size matters
    HashAlg hash;
    const char* name;
    MacAlg mac;         // set for CBC suites
    bool is13() const { return kx == KX_ANY; }
};
static const Suite SUITES[] = {
    {0x1301, KX_ANY, AEAD_AES128_GCM, HASH_SHA256, "TLS_AES_128_GCM_SHA256", MAC_NONE},
    {0x1302, KX_ANY, AEAD_AES256_GCM, HASH_SHA384, "TLS_AES_256_GCM_SHA384", MAC_NONE},
    {0x1303, KX_ANY, AEAD_CHACHA20_POLY1305, HASH_SHA256, "TLS_CHACHA20_POLY1305_SHA256", MAC_NONE},
    {0xc02b, KX_ECDHE, AEAD_AES128_GCM, HASH_SHA256, "ECDHE-ECDSA-AES128-GCM-SHA256", MAC_NONE},
    {0xc02f, KX_ECDHE, AEAD_AES128_GCM, HASH_SHA256, "ECDHE-RSA-AES128-GCM-SHA256", MAC_NONE},
    {0xc02c, KX_ECDHE, AEAD_AES256_GCM, HASH_SHA384, "ECDHE-ECDSA-AES256-GCM-SHA384", MAC_NONE},
    {0xc030, KX_ECDHE, AEAD_AES256_GCM, HASH_SHA384, "ECDHE-RSA-AES256-GCM-SHA384", MAC_NONE},
    {0xcca9, KX_ECDHE, AEAD_CHACHA20_POLY1305, HASH_SHA256, "ECDHE-ECDSA-CHACHA20-POLY1305", MAC_NONE},
    {0xcca8, KX_ECDHE, AEAD_CHACHA20_POLY1305, HASH_SHA256, "ECDHE-RSA-CHACHA20-POLY1305", MAC_NONE},
    // Older servers. Forward secrecy first, plain RSA key exchange last.
    {0xc027, KX_ECDHE, AEAD_AES128_GCM, HASH_SHA256, "ECDHE-RSA-AES128-SHA256", MAC_SHA256},
    {0xc023, KX_ECDHE, AEAD_AES128_GCM, HASH_SHA256, "ECDHE-ECDSA-AES128-SHA256", MAC_SHA256},
    {0xc028, KX_ECDHE, AEAD_AES256_GCM, HASH_SHA384, "ECDHE-RSA-AES256-SHA384", MAC_SHA384},
    {0xc024, KX_ECDHE, AEAD_AES256_GCM, HASH_SHA384, "ECDHE-ECDSA-AES256-SHA384", MAC_SHA384},
    {0xc013, KX_ECDHE, AEAD_AES128_GCM, HASH_SHA256, "ECDHE-RSA-AES128-SHA", MAC_SHA1},
    {0xc009, KX_ECDHE, AEAD_AES128_GCM, HASH_SHA256, "ECDHE-ECDSA-AES128-SHA", MAC_SHA1},
    {0xc014, KX_ECDHE, AEAD_AES256_GCM, HASH_SHA256, "ECDHE-RSA-AES256-SHA", MAC_SHA1},
    {0xc00a, KX_ECDHE, AEAD_AES256_GCM, HASH_SHA256, "ECDHE-ECDSA-AES256-SHA", MAC_SHA1},
    {0xccaa, KX_DHE, AEAD_CHACHA20_POLY1305, HASH_SHA256, "DHE-RSA-CHACHA20-POLY1305", MAC_NONE},
    {0x009e, KX_DHE, AEAD_AES128_GCM, HASH_SHA256, "DHE-RSA-AES128-GCM-SHA256", MAC_NONE},
    {0x009f, KX_DHE, AEAD_AES256_GCM, HASH_SHA384, "DHE-RSA-AES256-GCM-SHA384", MAC_NONE},
    {0x0067, KX_DHE, AEAD_AES128_GCM, HASH_SHA256, "DHE-RSA-AES128-SHA256", MAC_SHA256},
    {0x006b, KX_DHE, AEAD_AES256_GCM, HASH_SHA256, "DHE-RSA-AES256-SHA256", MAC_SHA256},
    {0x0033, KX_DHE, AEAD_AES128_GCM, HASH_SHA256, "DHE-RSA-AES128-SHA", MAC_SHA1},
    {0x0039, KX_DHE, AEAD_AES256_GCM, HASH_SHA256, "DHE-RSA-AES256-SHA", MAC_SHA1},
    {0x009c, KX_RSA, AEAD_AES128_GCM, HASH_SHA256, "AES128-GCM-SHA256", MAC_NONE},
    {0x009d, KX_RSA, AEAD_AES256_GCM, HASH_SHA384, "AES256-GCM-SHA384", MAC_NONE},
    {0x003c, KX_RSA, AEAD_AES128_GCM, HASH_SHA256, "AES128-SHA256", MAC_SHA256},
    {0x003d, KX_RSA, AEAD_AES256_GCM, HASH_SHA256, "AES256-SHA256", MAC_SHA256},
    {0x002f, KX_RSA, AEAD_AES128_GCM, HASH_SHA256, "AES128-SHA", MAC_SHA1},
    {0x0035, KX_RSA, AEAD_AES256_GCM, HASH_SHA256, "AES256-SHA", MAC_SHA1},
};
static const Suite* findSuite(uint16_t id) {
    for (const Suite& s : SUITES) if (s.id == id) return &s;
    return nullptr;
}
const char* TlsClient::cipherName() const {
    const Suite* s = findSuite(suite);
    return s ? s->name : "none";
}

// Per-session buffers.
static const uint32_t REC_MAX = 16384 + 2048 + 5;
static const uint32_t HS_MAX = 65536;
struct TlsBuffers {
    uint8_t rec[REC_MAX];    // record as received
    uint8_t out[REC_MAX];    // record being sent
    uint8_t app[REC_MAX];    // decrypted application data for read()
    uint8_t hs[HS_MAX];      // handshake messages; holds the certificate chain
};

static bool netSend(void* ctx, const uint8_t* data, uint32_t len) { return static_cast<TcpConn*>(ctx)->send(data, len); }
static uint32_t netRecv(void* ctx, uint8_t* out, uint32_t needed, uint32_t timeoutMs) { return static_cast<TcpConn*>(ctx)->read(out, needed, timeoutMs); }
TlsTransport tcpTransport(TcpConn* c) { return {c, netSend, netRecv}; }

static uint32_t get16(const uint8_t* p) { return static_cast<uint32_t>((p[0] << 8) | p[1]); }
static uint32_t get24(const uint8_t* p) { return (static_cast<uint32_t>(p[0]) << 16) | get16(p + 1); }

// Bounded message writer.
struct Writer {
    uint8_t* p;
    uint32_t cap, n;
    bool over;
    Writer(uint8_t* out, uint32_t size) : p(out), cap(size), n(0), over(false) {}
    void u8(uint32_t v) { if (n < cap) p[n++] = static_cast<uint8_t>(v); else over = true; }
    void u16(uint32_t v) { u8(v >> 8); u8(v); }
    void bytes(const void* d, uint32_t len) { for (uint32_t i = 0; i < len; i++) u8(static_cast<const uint8_t*>(d)[i]); }
    uint32_t open16() { u16(0); return n; }             // length field to fill in later
    void close16(uint32_t at) { if (!over) { uint32_t l = n - at; p[at - 2] = static_cast<uint8_t>(l >> 8); p[at - 1] = static_cast<uint8_t>(l); } }
};

// ---------------------------------------------------------------------------
// TLS 1.3 key schedule
// ---------------------------------------------------------------------------
static void expandLabel(HashAlg h, const uint8_t* secret, const char* label, const uint8_t* ctx, uint32_t ctxLen,
                        uint8_t* out, uint32_t outLen) {
    uint8_t info[96];
    Writer w(info, sizeof(info));
    uint32_t l = static_cast<uint32_t>(strlen(label));
    w.u16(outLen);
    w.u8(6 + l);
    w.bytes("tls13 ", 6);
    w.bytes(label, l);
    w.u8(ctxLen);
    w.bytes(ctx, ctxLen);
    hkdf_expand(h, secret, info, w.n, out, outLen);
}
static void extract(HashAlg h, const uint8_t* salt, const uint8_t* ikm, uint32_t ikmLen, uint8_t out[48]) {
    Part p = {ikm, ikmLen};
    hmac_parts(h, salt, hash_size(h), &p, 1, out);
}
static void emptyHash(HashAlg h, uint8_t out[48]) {
    HashCtx c;
    hash_init(&c, h);
    hash_final(&c, out);
}

// ---------------------------------------------------------------------------
// Setup
// ---------------------------------------------------------------------------
TlsClient* TlsClient::create(const TlsTransport& t, Profile profile) {
    TlsClient* c = static_cast<TlsClient*>(kmalloc(sizeof(TlsClient)));
    if (!c) return nullptr;
    memset(c, 0, sizeof(*c));
    c->buf = static_cast<TlsBuffers*>(kmalloc(sizeof(TlsBuffers)));
    if (!c->buf) { kfree(c); return nullptr; }
    c->io = t;
    c->stage = "idle";
    c->alpn = "http/1.1";
    c->version = 0x0303;
    c->webProfile = profile != TOR_LINK;
    c->insecure = profile == WEB_INSECURE;
    return c;
}
void TlsClient::destroy(TlsClient*& c) {
    if (!c) return;
    memset(c->buf->app, 0, sizeof(c->buf->app));
    kfree(c->buf);
    memset(c, 0, sizeof(*c));
    kfree(c);
    c = nullptr;
}

bool TlsClient::exportKey(const char* label, const uint8_t* context, uint32_t contextLen, uint8_t* out, uint32_t len) const {
    if (!est || !tls13) return false;
    uint8_t none[48], bound[48], derived[48];
    HashCtx c;
    emptyHash(hash, none);
    hash_init(&c, hash);
    hash_update(&c, context, contextLen);
    hash_final(&c, bound);
    expandLabel(hash, exporter, label, none, hash_size(hash), derived, hash_size(hash));
    expandLabel(hash, derived, "exporter", bound, hash_size(hash), out, len);
    return true;
}

bool TlsClient::setServerName(const char* host) {
    // Never shorten a name: the certificate would be checked for another site.
    uint32_t n = 0;
    while (host && host[n]) n++;
    if (n && host[n - 1] == '.') n--;
    if (n >= sizeof(serverName)) n = 0;
    for (uint32_t i = 0; i < n; i++) serverName[i] = host[i];
    serverName[n] = '\0';
    return n != 0;
}

// ---------------------------------------------------------------------------
// Record layer
// ---------------------------------------------------------------------------
void TlsClient::setKeys(Direction& d, const uint8_t* secret) {
    uint8_t key[32];
    AeadAlg alg = findSuite(suite)->aead;
    expandLabel(hash, secret, "key", nullptr, 0, key, aead_key_size(alg));
    expandLabel(hash, secret, "iv", nullptr, 0, d.iv, 12);
    aead_init(&d.key, alg, key);
    d.seq = 0;
    d.on = true;
}

static void put64(uint8_t* p, uint64_t v) { for (int i = 7; i >= 0; i--) { p[i] = static_cast<uint8_t>(v); v >>= 8; } }

static void sequenceNonce(const uint8_t iv[12], uint64_t seq, uint8_t nonce[12]) {
    memcpy(nonce, iv, 12);
    for (int i = 0; i < 8; i++) nonce[11 - i] ^= static_cast<uint8_t>(seq >> (8 * i));
}

// MAC and padding for the old CBC suites. record + 5 is where the body goes.
bool TlsClient::sealCbc(uint8_t type, uint8_t* r, const uint8_t* data, uint32_t len, uint32_t* total) {
    uint8_t* body = r + 5;
    uint32_t n = 0, m = mac_size(tx.cbc.mac);
    if (version > 0x0301) { rng_bytes(tx.iv, 16); memcpy(body, tx.iv, 16); n = 16; }
    uint32_t start = n;
    memcpy(body + n, data, len);
    n += len;
    uint8_t head[13];
    put64(head, tx.seq++);
    head[8] = type; head[9] = 3; head[10] = static_cast<uint8_t>(version);
    if (!encryptThenMac) {
        head[11] = static_cast<uint8_t>(len >> 8); head[12] = static_cast<uint8_t>(len);
        Part p[2] = {{head, 13}, {body + start, len}};
        mac_parts(tx.cbc.mac, tx.cbc.macKey, p, 2, body + n);
        n += m;
    }
    uint32_t pad = 15 - (n - start) % 16;
    for (uint32_t i = 0; i <= pad; i++) body[n++] = static_cast<uint8_t>(pad);
    cbc_encrypt(&tx.cbc, tx.iv, body + start, n - start);
    if (encryptThenMac) {
        head[11] = static_cast<uint8_t>(n >> 8); head[12] = static_cast<uint8_t>(n);
        Part p[2] = {{head, 13}, {body, n}};
        mac_parts(tx.cbc.mac, tx.cbc.macKey, p, 2, body + n);
        n += m;
    }
    *total = 5 + n;
    return true;
}
bool TlsClient::openCbc(uint8_t type, const uint8_t* in, uint32_t len, uint8_t* out, uint32_t* outLen) {
    uint32_t m = mac_size(rx.cbc.mac);
    uint8_t head[13], expect[48];
    put64(head, rx.seq++);
    head[8] = type; head[9] = 3; head[10] = static_cast<uint8_t>(version);
    if (encryptThenMac) {
        if (len < m) return false;
        len -= m;
        head[11] = static_cast<uint8_t>(len >> 8); head[12] = static_cast<uint8_t>(len);
        Part p[2] = {{head, 13}, {in, len}};
        mac_parts(rx.cbc.mac, rx.cbc.macKey, p, 2, expect);
        if (!crypto_equal(expect, in + len, m)) return false;
    }
    if (version > 0x0301) {
        if (len < 16) return false;
        memcpy(rx.iv, in, 16);
        in += 16;
        len -= 16;
    }
    if (!len || len % 16) return false;
    cbc_decrypt(&rx.cbc, rx.iv, in, out, len);
    uint32_t over = encryptThenMac ? 0 : m, pad = out[len - 1];
    uint8_t wrong = pad + 1 + over > len;
    if (wrong) pad = 0;
    for (uint32_t i = 0; i < 256 && i < len; i++) wrong |= static_cast<uint8_t>((i <= pad) & (out[len - 1 - i] != pad));
    if (wrong) pad = 0;
    if (len < pad + 1 + over) return false;
    uint32_t n = len - pad - 1 - over;
    if (!encryptThenMac) {
        // A wrong padding still costs a full MAC, and the bytes skipped because
        // of padding are hashed too: timing must not tell the cases apart.
        head[11] = static_cast<uint8_t>(n >> 8); head[12] = static_cast<uint8_t>(n);
        Part p[2] = {{head, 13}, {out, n}};
        mac_parts(rx.cbc.mac, rx.cbc.macKey, p, 2, expect);
        uint8_t unused[48];
        Part rest = {out, pad};
        mac_parts(rx.cbc.mac, rx.cbc.macKey, &rest, 1, unused);
        if (!crypto_equal(expect, out + n, m)) return false;
    }
    if (wrong) return false;
    *outLen = n;
    return true;
}

static bool gcm12(const AeadKey& k, bool tls13) { return !tls13 && k.alg != AEAD_CHACHA20_POLY1305; }

bool TlsClient::sendRecord(uint8_t type, const uint8_t* data, uint32_t len) {
    uint8_t* r = buf->out;
    uint32_t n = 5;
    r[1] = 0x03;
    // The first ClientHello uses 0x0301 for the widest compatibility.
    r[2] = type == REC_HANDSHAKE && !gotServerHello ? 0x01 : static_cast<uint8_t>(version);
    if (!tx.on || type == REC_CHANGE_CIPHER) {
        r[0] = type;
        memcpy(r + 5, data, len);
        n += len;
    } else if (tx.isCbc) {
        r[0] = type;
        if (!sealCbc(type, r, data, len, &n)) return false;
    } else {
        uint8_t nonce[12], aad[13];
        uint32_t aadLen;
        bool explicitNonce = gcm12(tx.key, tls13);
        if (explicitNonce) {
            memcpy(nonce, tx.iv, 4);
            put64(nonce + 4, tx.seq);
            memcpy(r + 5, nonce + 4, 8);
            n += 8;
        } else sequenceNonce(tx.iv, tx.seq, nonce);
        memcpy(r + n, data, len);
        if (tls13) {
            r[0] = REC_APPDATA;
            r[n + len++] = type;
            aad[0] = REC_APPDATA; aad[1] = 3; aad[2] = 3;
            aad[3] = static_cast<uint8_t>((len + 16) >> 8); aad[4] = static_cast<uint8_t>(len + 16);
            aadLen = 5;
        } else {
            r[0] = type;
            put64(aad, tx.seq);
            aad[8] = type; aad[9] = 3; aad[10] = 3;
            aad[11] = static_cast<uint8_t>(len >> 8); aad[12] = static_cast<uint8_t>(len);
            aadLen = 13;
        }
        aead_seal(&tx.key, nonce, aad, aadLen, r + n, len, r + n, r + n + len);
        n += len + 16;
        tx.seq++;
    }
    r[3] = static_cast<uint8_t>((n - 5) >> 8);
    r[4] = static_cast<uint8_t>(n - 5);
    return io.send(io.ctx, r, n);
}

// Read one record and remove its protection. out must hold REC_MAX bytes.
bool TlsClient::readRecord(uint8_t* type, uint8_t* out, uint32_t* lenOut, uint32_t timeoutMs) {
    uint8_t hdr[5];
    if (io.recv(io.ctx, hdr, 1, timeoutMs) != 1) return false; // nothing yet, or closed
    // Once a record has begun the rest must follow, however short the wait was.
    if (timeoutMs < 10000) timeoutMs = 10000;
    if (io.recv(io.ctx, hdr + 1, 4, timeoutMs) != 4) { bad = true; return false; }
    uint32_t len = get16(hdr + 3), got = 0;
    if (len > REC_MAX - 5 || hdr[1] != 3) { bad = true; return false; }
    while (got < len) {
        uint32_t want = len - got > 4096 ? 4096 : len - got;
        uint32_t n = io.recv(io.ctx, buf->rec + got, want, timeoutMs);
        if (n == 0) { bad = true; return false; }
        got += n;
    }
    *type = hdr[0];
    *lenOut = len;
    bool sealed = rx.on && hdr[0] != REC_CHANGE_CIPHER && !(tls13 && hdr[0] == REC_ALERT && !est);
    if (!sealed) { memcpy(out, buf->rec, len); return true; }

    if (rx.isCbc) {
        if (!openCbc(hdr[0], buf->rec, len, out, lenOut)) bad = true;
        return !bad;
    }
    uint8_t nonce[12], aad[13];
    const uint8_t* ct = buf->rec;
    uint32_t aadLen = 5;
    if (gcm12(rx.key, tls13)) {
        if (len < 8) { bad = true; return false; }
        memcpy(nonce, rx.iv, 4);
        memcpy(nonce + 4, ct, 8);
        ct += 8; len -= 8;
    } else sequenceNonce(rx.iv, rx.seq, nonce);
    if (len < 16) { bad = true; return false; }
    len -= 16;
    if (tls13) memcpy(aad, hdr, 5);
    else {
        put64(aad, rx.seq);
        memcpy(aad + 8, hdr, 3);
        aad[11] = static_cast<uint8_t>(len >> 8); aad[12] = static_cast<uint8_t>(len);
        aadLen = 13;
    }
    if (!aead_open(&rx.key, nonce, aad, aadLen, ct, len, ct + len, out)) { bad = true; return false; }
    rx.seq++;
    if (tls13) { // strip padding, then the real content type
        while (len && out[len - 1] == 0) len--;
        if (len == 0 || hdr[0] != REC_APPDATA) { bad = true; return false; }
        *type = out[--len];
    }
    *lenOut = len;
    return true;
}

void TlsClient::noteAlert(const uint8_t* p, uint32_t len) {
    if (len >= 2) { alertLvl = p[0]; alertDesc = p[1]; }
}

// ---------------------------------------------------------------------------
// Handshake messages
// ---------------------------------------------------------------------------
bool TlsClient::nextMessage(const uint8_t** msg, uint32_t* lenOut, uint32_t timeoutMs) {
    for (;;) {
        if (hsLen - hsPos >= 4) {
            uint32_t len = 4 + get24(buf->hs + hsPos + 1);
            if (len > HS_MAX) return fail("message_too_long");
            if (hsLen - hsPos >= len) {
                *msg = buf->hs + hsPos;
                *lenOut = len;
                hsPos += len;
                return true;
            }
        }
        uint8_t type;
        uint32_t len;
        if (timerMillis() - handshakeStart >= timeoutMs) return fail("timeout");
        if (!readRecord(&type, buf->app, &len, timeoutMs)) return fail(bad ? "bad_record" : "timeout");
        if (type == REC_CHANGE_CIPHER && tls13) continue;
        if (type == REC_ALERT) { noteAlert(buf->app, len); return fail("server_alert"); }
        if (type != REC_HANDSHAKE || len == 0) return fail("unexpected_record");
        if (len > HS_MAX - hsLen) return fail("flight_too_long");
        memcpy(buf->hs + hsLen, buf->app, len);
        hsLen += len;
    }
}

bool TlsClient::sendMessage(uint8_t type, const uint8_t* body, uint32_t len) {
    uint8_t m[RSA_MAX_BYTES + 16];
    if (len > sizeof(m) - 4) return false;
    m[0] = type; m[1] = 0; m[2] = static_cast<uint8_t>(len >> 8); m[3] = static_cast<uint8_t>(len);
    memcpy(m + 4, body, len);
    hash_update(&transcript, m, len + 4);
    return sendRecord(REC_HANDSHAKE, m, len + 4);
}

void TlsClient::transcriptHash(uint8_t out[48]) const {
    HashCtx c = transcript;
    hash_final(&c, out);
}

// ---------------------------------------------------------------------------
// Key exchange
// ---------------------------------------------------------------------------
bool TlsClient::makeKeyShare(uint16_t g, uint8_t* pub, uint32_t* pubLen) {
    offeredGroup = g;
    if (g == GROUP_X25519) {
        rng_bytes(priv, 32);
        x25519_base(pub, priv);
        *pubLen = 32;
        return true;
    }
    if (g != GROUP_P256 && g != GROUP_P384) return false;
    KeyType t = g == GROUP_P256 ? KEY_P256 : KEY_P384;
    uint32_t z = g == GROUP_P256 ? 32 : 48;
    do rng_bytes(priv, z); while (!ecdh_public(t, priv, pub + 1));
    pub[0] = 4;
    *pubLen = 1 + 2 * z;
    return true;
}

bool TlsClient::computeShared(const uint8_t* peer, uint32_t len) {
    group = offeredGroup;
    if (group == GROUP_X25519) {
        if (len != 32) return false;
        x25519_scalarmult(shared, priv, peer);
        sharedLen = 32;
        uint8_t any = 0;
        for (int i = 0; i < 32; i++) any |= shared[i];
        return any != 0;
    }
    uint32_t z = group == GROUP_P256 ? 32 : 48;
    if (len != 1 + 2 * z || peer[0] != 4) return false;
    sharedLen = z;
    return ecdh_shared(group == GROUP_P256 ? KEY_P256 : KEY_P384, priv, peer + 1, shared);
}

bool TlsClient::sendClientHello(const uint8_t* cookie, uint32_t cookieLen) {
    uint8_t pub[97];
    uint32_t pubLen;
    if (!makeKeyShare(offeredGroup, pub, &pubLen)) return false;

    // Tor relays fingerprint ClientHellos and drop unusual ones, so the link
    // keeps the exact profile that is known to work.
    static const uint16_t LINK_SIGS[] = {
        0x0403,0x0503, 0x0804,0x0805,0x0806, 0x0401,0x0501,0x0601, 0x0603, 0x0807,0x0808, 0x0201,0x0203
    };
    static const uint16_t WEB_GROUPS[] = {GROUP_X25519, GROUP_P256, GROUP_P384};
    uint32_t suites = webProfile ? sizeof(SUITES) / sizeof(SUITES[0]) : 1;
    uint32_t alpnLen = static_cast<uint32_t>(strlen(alpn));

    Writer w(hello, sizeof(hello));
    w.u8(HS_CLIENT_HELLO); w.u8(0); w.u16(0);
    w.u16(0x0303);
    w.bytes(clientRandom, 32);
    w.u8(32); w.bytes(sessionId, 32);
    w.u16(suites * 2);
    for (uint32_t i = 0; i < suites; i++) w.u16(SUITES[i].id);
    w.u8(1); w.u8(0);
    uint32_t exts = w.open16();
    if (serverName[0] && !x509IsAddress(serverName)) { // SNI never carries addresses
        uint32_t n = static_cast<uint32_t>(strlen(serverName));
        w.u16(0x0000); w.u16(n + 5); w.u16(n + 3); w.u8(0); w.u16(n); w.bytes(serverName, n);
    }
    w.u16(0x000b); w.u16(2); w.u8(1); w.u8(0);                   // uncompressed points
    w.u16(0x000a);
    uint32_t groups = webProfile ? 3 : 1;
    w.u16(2 + 2 * groups); w.u16(2 * groups);
    for (uint32_t i = 0; i < groups; i++) w.u16(WEB_GROUPS[i]);
    if (!webProfile) { w.u16(0x0023); w.u16(0); w.u16(0x0016); w.u16(0); } // ticket, encrypt-then-mac
    w.u16(0x0017); w.u16(0);                                     // extended master secret
    uint32_t sigs = webProfile ? 8 : sizeof(LINK_SIGS) / sizeof(LINK_SIGS[0]);
    w.u16(0x000d); w.u16(2 + 2 * sigs); w.u16(2 * sigs);         // only what x509.cpp verifies
    for (uint32_t i = 0; i < sigs; i++) w.u16(LINK_SIGS[i]);
    if (webProfile) {
        w.u16(0x0005); w.u16(5); w.u8(1); w.u16(0); w.u16(0);    // please staple OCSP
        w.u16(0x0010); w.u16(alpnLen + 3); w.u16(alpnLen + 1); w.u8(alpnLen); w.bytes(alpn, alpnLen);
        w.u16(0x0016); w.u16(0);                                 // encrypt-then-MAC for CBC suites
        w.u16(0xff01); w.u16(1); w.u8(0);                        // secure renegotiation
        uint32_t versions = oldAllowed ? 4 : 2;
        w.u16(0x002b); w.u16(1 + 2 * versions); w.u8(2 * versions);
        for (uint32_t i = 0; i < versions; i++) w.u16(0x0304 - i);
    } else {
        w.u16(0x002b); w.u16(3); w.u8(2); w.u16(0x0304);
    }
    w.u16(0x002d); w.u16(2); w.u8(1); w.u8(1);                   // psk_dhe_ke
    w.u16(0x0033); w.u16(pubLen + 6); w.u16(pubLen + 4); w.u16(offeredGroup); w.u16(pubLen); w.bytes(pub, pubLen);
    if (cookieLen) { w.u16(0x002c); w.u16(cookieLen); w.bytes(cookie, cookieLen); }
    if (!webProfile) { w.u16(0x001b); w.u16(5); w.u8(4); w.u16(1); w.u16(3); } // compress_certificate
    w.close16(exts);
    if (w.over) return false;
    helloLen = w.n;
    hello[2] = static_cast<uint8_t>((helloLen - 4) >> 8);
    hello[3] = static_cast<uint8_t>(helloLen - 4);
    return sendRecord(REC_HANDSHAKE, hello, helloLen);
}

bool TlsClient::readServerHello(uint32_t timeoutMs) {
    // SHA-256("HelloRetryRequest")
    static const uint8_t RETRY[32] = {
        0xcf,0x21,0xad,0x74,0xe5,0x9a,0x61,0x11,0xbe,0x1d,0x8c,0x02,0x1e,0x65,0xb8,0x91,
        0xc2,0xa2,0x11,0x16,0x7a,0xbb,0x8c,0x5e,0x07,0x9e,0x09,0xe2,0xc8,0xa8,0x33,0x9c
    };
    for (int round = 0; round < 2; round++) {
        stage = "server_hello";
        const uint8_t* m;
        uint32_t len;
        tls13 = round == 1; // only to skip a compatibility ChangeCipherSpec
        if (!nextMessage(&m, &len, timeoutMs)) return false;
        if (m[0] != HS_SERVER_HELLO || len < 4 + 38) return fail("bad_server_hello");
        const uint8_t* b = m + 4;
        uint32_t n = len - 4, at = 35 + b[34];
        if (at + 3 > n || b[0] != 3 || b[1] < 1 || b[1] > 3) return fail("bad_server_hello");
        bool retry = crypto_equal(b + 2, RETRY, 32);
        memcpy(serverRandom, b + 2, 32);
        uint16_t chosen = static_cast<uint16_t>(get16(b + at));
        if (b[at + 2] != 0) return fail("bad_server_hello");
        at += 3;

        uint32_t chosenVersion = get16(b), retryGroup = 0, cookieLen = 0, shareLen = 0;
        const uint8_t* cookie = nullptr;
        const uint8_t* share = nullptr;
        extendedMaster = encryptThenMac = false;
        uint32_t end = at;
        if (at + 2 <= n) { end = at + 2 + get16(b + at); at += 2; }
        if (end > n) return fail("bad_server_hello");
        while (at + 4 <= end) {
            uint32_t type = get16(b + at), el = get16(b + at + 2);
            const uint8_t* e = b + at + 4;
            at += 4 + el;
            if (at > end) return fail("bad_server_hello");
            if (type == 0x002b && el == 2) chosenVersion = get16(e);
            if (type == 0x0016) encryptThenMac = true;
            if (type == 0x0017) extendedMaster = true;
            if (type == 0x002c) { cookie = e; cookieLen = el; }
            if (type == 0x0033 && retry && el == 2) retryGroup = get16(e);
            if (type == 0x0033 && !retry && el >= 4 && get16(e + 2) == el - 4) {
                if (get16(e) != offeredGroup) return fail("wrong_group");
                share = e + 4;
                shareLen = el - 4;
            }
        }
        const Suite* s = findSuite(chosen);
        if (chosenVersion < 0x0303 && !oldAllowed) return fail("server_only_speaks_tls_1.0_or_1.1");
        // Before 1.2 there were only CBC suites with SHA-1.
        if (s && chosenVersion < 0x0303 && s->mac != MAC_SHA1) s = nullptr;
        if (!s || s->is13() != (chosenVersion == 0x0304) || (!webProfile && chosenVersion != 0x0304) ||
            (round == 1 && chosen != suite)) return fail("unexpected_suite");
        suite = chosen;
        hash = chosenVersion < 0x0303 ? HASH_MD5SHA1 : s->hash;
        tls13 = s->is13();
        version = tls13 ? 0x0303 : static_cast<uint16_t>(chosenVersion);
        if (s->mac == MAC_NONE) encryptThenMac = false;
        gotServerHello = true;

        if (retry) {
            // The server wants a different key share. Restart the transcript
            // with a hash of the first ClientHello (RFC 8446 4.4.1).
            if (round || !tls13 || (!retryGroup && !cookieLen) || retryGroup == offeredGroup ||
                (retryGroup && retryGroup != GROUP_P256 && retryGroup != GROUP_P384)) return fail("bad_retry");
            uint8_t h[4 + 48] = {254, 0, 0, static_cast<uint8_t>(hash_size(hash))};
            HashCtx c;
            hash_init(&c, hash);
            hash_update(&c, hello, helloLen);
            hash_final(&c, h + 4);
            hash_init(&transcript, hash);
            hash_update(&transcript, h, 4 + hash_size(hash));
            hash_update(&transcript, m, len);
            if (retryGroup) offeredGroup = static_cast<uint16_t>(retryGroup);
            if (!sendClientHello(cookie, cookieLen)) return fail("client_hello_send_fail");
            hash_update(&transcript, hello, helloLen);
            continue;
        }
        if (round == 0) {
            hash_init(&transcript, hash);
            hash_update(&transcript, hello, helloLen);
        }
        hash_update(&transcript, m, len);
        if (tls13) {
            if (hsPos != hsLen) return fail("bad_server_hello"); // keys change here
            if (!share || !computeShared(share, shareLen)) return fail("bad_key_share");
            gotKeyShare = true;
        } else if (crypto_equal(serverRandom + 24, reinterpret_cast<const uint8_t*>("DOWNGRD"), 7)) {
            // The server speaks 1.3 but someone on the path forced 1.2.
            return fail("downgrade_attack");
        }
        return true;
    }
    return fail("bad_retry");
}

// ---------------------------------------------------------------------------
// Certificates
// ---------------------------------------------------------------------------
bool TlsClient::checkCertificate(const uint8_t* body, uint32_t len) {
    if (certTrusted) { certProblem = "was sent twice"; return fail("certificate"); }
    certProblem = x509ParseChain(body, len, tls13, &chain);
    if (!certProblem && insecure) {
        peerKey = chain.certs[0].key;
        certTrusted = true;
        return true;
    }
    int64_t when = clockUnixTime();
    validFrom = 0;
    validTo = 0x7FFFFFFFFFFFFFFFLL;
    for (int i = 0; !certProblem && i < chain.count; i++) {
        if (chain.certs[i].notBefore > validFrom) validFrom = chain.certs[i].notBefore;
        if (chain.certs[i].notAfter < validTo) validTo = chain.certs[i].notAfter;
    }
    if (clockUnknown) when = validFrom + 1;
    if (!certProblem) certProblem = x509VerifyServer(chain, serverName, when, &peerKey);
    if (certProblem) {
        Serial::writeString("[tls] certificate REJECTED: "); Serial::writeString(certProblem); Serial::writeString("\n");
        return fail("certificate");
    }
    certTrusted = true;
    if (chain.leafExtensions) { // TLS 1.3: a staple travels with the certificate
        const uint8_t* e = chain.leafExtensions;
        for (uint32_t at = 0; at + 4 <= chain.leafExtensionsLen;) {
            uint32_t type = get16(e + at), el = get16(e + at + 2);
            at += 4 + el;
            if (at > chain.leafExtensionsLen) break;
            if (type == 5) takeStaple(e + at - el, el);
        }
    }
    return true;
}

void TlsClient::takeStaple(const uint8_t* s, uint32_t len) {
    if (len > 4 && s[0] == 1 && get24(s + 1) == len - 4) { staple = s + 4; stapleLen = len - 4; }
}

// Proof that the server holds the certificate's private key.
bool TlsClient::checkSignature(const uint8_t* sig, uint32_t len, const uint8_t* content, uint32_t contentLen) {
    bool good = false;
    if (certTrusted && !keyProven && version < 0x0303) { // no algorithm field, MD5+SHA-1
        uint8_t digest[48];
        HashCtx c;
        hash_init(&c, HASH_MD5SHA1);
        hash_update(&c, content, contentLen);
        hash_final(&c, digest);
        good = len >= 2 && get16(sig) == len - 2 &&
               (peerKey.type == KEY_RSA ? rsa_legacy_verify(peerKey, digest, sig + 2, len - 2) : ecdsa_verify(peerKey, HASH_MD5SHA1, content, contentLen, sig + 2, len - 2));
    } else if (certTrusted && !keyProven && len >= 4 && get16(sig + 2) == len - 4)
        good = x509VerifyTlsSignature(peerKey, static_cast<uint16_t>(get16(sig)), !tls13, content, contentLen, sig + 4, len - 4);
    if (good) {
        keyProven = true;
        Serial::writeString("[tls] certificate verified\n");
        return true;
    }
    certProblem = "is real, but the server could not prove it owns it";
    Serial::writeString("[tls] certificate REJECTED: no proof of the private key\n");
    return fail("certificate_verify");
}

// ---------------------------------------------------------------------------
// TLS 1.3: everything after ServerHello
// ---------------------------------------------------------------------------
bool TlsClient::finish13(uint32_t timeoutMs) {
    const uint32_t h = hash_size(hash);
    uint8_t zeros[48] = {}, none[48], th[48], early[48], derived[48], hs[48];
    emptyHash(hash, none);
    extract(hash, zeros, zeros, h, early);
    expandLabel(hash, early, "derived", none, h, derived, h);
    extract(hash, derived, shared, sharedLen, hs);
    transcriptHash(th);
    expandLabel(hash, hs, "c hs traffic", th, h, clientSecret, h);
    expandLabel(hash, hs, "s hs traffic", th, h, serverSecret, h);
    expandLabel(hash, hs, "derived", none, h, derived, h);
    extract(hash, derived, zeros, h, master);
    setKeys(rx, serverSecret);
    uint8_t one = 1;
    sendRecord(REC_CHANGE_CIPHER, &one, 1); // middlebox compatibility
    setKeys(tx, clientSecret);

    static const uint8_t ORDER[] = {HS_ENCRYPTED_EXTENSIONS, HS_CERTIFICATE_REQUEST, HS_CERTIFICATE, HS_CERTIFICATE_VERIFY, HS_FINISHED};
    uint8_t requestContext[256];
    uint32_t requestContextLen = 0;
    int step = 0;
    while (!gotServerFinished) {
        stage = "encrypted_flight";
        const uint8_t* m;
        uint32_t len;
        if (!nextMessage(&m, &len, timeoutMs)) return false;
        // Messages must come in order; the link may use a compressed certificate.
        int at = step;
        while (at < 5 && ORDER[at] != m[0]) at++;
        if (at == 5 && webProfile) return fail("unexpected_message");
        if (at < 5) step = at + 1;
        const uint8_t* b = m + 4;
        uint32_t n = len - 4;
        if (m[0] == HS_CERTIFICATE) {
            gotCertificate = true;
            if (webProfile && !checkCertificate(b, n)) return false;
        } else if (m[0] == HS_CERTIFICATE_REQUEST && n >= 1 && n > b[0]) {
            clientCertWanted = true;
            requestContextLen = b[0];
            memcpy(requestContext, b + 1, requestContextLen);
        } else if (m[0] == HS_CERTIFICATE_VERIFY && webProfile) {
            static const char CONTEXT[] = "TLS 1.3, server CertificateVerify";
            uint8_t content[64 + sizeof(CONTEXT) + 48];
            memset(content, 0x20, 64);
            memcpy(content + 64, CONTEXT, sizeof(CONTEXT)); // with its NUL separator
            transcriptHash(content + 64 + sizeof(CONTEXT));
            if (!checkSignature(b, n, content, 64 + sizeof(CONTEXT) + h)) return false;
        } else if (m[0] == HS_FINISHED) {
            if (webProfile && !keyProven) { certProblem = "is missing"; return fail("certificate_missing"); }
            uint8_t key[48], expected[48];
            expandLabel(hash, serverSecret, "finished", nullptr, 0, key, h);
            transcriptHash(th);
            Part p = {th, h};
            hmac_parts(hash, key, h, &p, 1, expected);
            if (n != h || !crypto_equal(expected, b, h)) return fail("server_finished_mismatch");
            gotServerFinished = true;
        }
        hash_update(&transcript, m, len);
    }

    uint8_t clientHs[48];
    memcpy(clientHs, clientSecret, h);
    transcriptHash(th);
    expandLabel(hash, master, "c ap traffic", th, h, clientSecret, h);
    expandLabel(hash, master, "s ap traffic", th, h, serverSecret, h);
    expandLabel(hash, master, "exp master", th, h, exporter, h);
    stage = "client_finished";
    if (clientCertWanted) { // we have none: say so and let the server decide
        uint8_t empty[260];
        if (requestContextLen > 200) return fail("bad_certificate_request");
        empty[0] = static_cast<uint8_t>(requestContextLen);
        memcpy(empty + 1, requestContext, requestContextLen);
        memset(empty + 1 + requestContextLen, 0, 3);
        if (!sendMessage(HS_CERTIFICATE, empty, 4 + requestContextLen)) return false;
    }
    uint8_t key[48], verify[48];
    expandLabel(hash, clientHs, "finished", nullptr, 0, key, h);
    transcriptHash(th);
    Part p = {th, h};
    hmac_parts(hash, key, h, &p, 1, verify);
    if (!sendMessage(HS_FINISHED, verify, h)) return false;
    setKeys(tx, clientSecret);
    setKeys(rx, serverSecret);
    return true;
}

// ---------------------------------------------------------------------------
// TLS 1.2 and older: everything after ServerHello
// ---------------------------------------------------------------------------

// ServerKeyExchange: the server's ephemeral key, signed together with both random
// values. Writes the ClientKeyExchange body that answers it.
bool TlsClient::readKeyExchange(const uint8_t* b, uint32_t n, uint8_t* reply, uint32_t* replyLen) {
    KeyExchange kx = findSuite(suite)->kx;
    if (gotKeyShare || kx == KX_RSA) return fail("bad_key_exchange");
    uint32_t paramLen = 0;
    if (kx == KX_ECDHE) { // named_curve, group, point
        if (n < 4 || b[0] != 3 || n < 4u + b[3]) return fail("bad_key_exchange");
        paramLen = 4 + b[3];
    } else for (int i = 0; i < 3; i++) { // p, g, public value
        if (paramLen + 2 > n || paramLen + 2 + get16(b + paramLen) > n) return fail("bad_key_exchange");
        paramLen += 2 + get16(b + paramLen);
    }
    if (paramLen > 3 * (RSA_MAX_BYTES + 2)) return fail("bad_key_exchange");
    uint8_t content[64 + 3 * (RSA_MAX_BYTES + 2)];
    memcpy(content, clientRandom, 32);
    memcpy(content + 32, serverRandom, 32);
    memcpy(content + 64, b, paramLen);
    if (!checkSignature(b + paramLen, n - paramLen, content, 64 + paramLen)) return false;
    if (kx == KX_ECDHE) {
        uint8_t pub[97];
        uint32_t pubLen;
        if (!makeKeyShare(static_cast<uint16_t>(get16(b + 1)), pub, &pubLen) || !computeShared(b + 4, b[3])) return fail("bad_key_exchange");
        reply[0] = static_cast<uint8_t>(pubLen);
        memcpy(reply + 1, pub, pubLen);
        *replyLen = 1 + pubLen;
    } else {
        uint32_t pLen = get16(b), gLen = get16(b + 2 + pLen);
        const uint8_t* p = b + 2;
        const uint8_t* g = p + pLen + 2;
        const uint8_t* y = g + gLen + 2;
        uint32_t yLen = get16(y - 2);
        rng_bytes(priv, 32);
        if (!dh_power(p, pLen, g, gLen, priv, reply + 2) || !dh_power(p, pLen, y, yLen, priv, shared)) return fail("weak_dh_parameters");
        reply[0] = static_cast<uint8_t>(pLen >> 8);
        reply[1] = static_cast<uint8_t>(pLen);
        *replyLen = 2 + pLen;
        dhLen = sharedLen = pLen;
        while (sharedLen && !shared[0]) memmove(shared, shared + 1, --sharedLen); // leading zeros do not count
    }
    gotKeyShare = true;
    return true;
}

void TlsClient::setKeys12(Direction& d, const uint8_t* block, bool server) {
    const Suite& s = *findSuite(suite);
    uint32_t keyLen = aead_key_size(s.aead), mac = s.mac ? mac_size(s.mac) : 0;
    uint32_t iv = s.mac ? 16 : s.aead == AEAD_CHACHA20_POLY1305 ? 12 : 4;
    const uint8_t* key = block + 2 * mac + (server ? keyLen : 0);
    memcpy(d.iv, block + 2 * (mac + keyLen) + (server ? iv : 0), iv);
    d.isCbc = s.mac != MAC_NONE;
    if (d.isCbc) cbc_init(&d.cbc, s.mac, key, keyLen, block + (server ? mac : 0));
    else aead_init(&d.key, s.aead, key);
    d.seq = 0;
    d.on = true;
}

bool TlsClient::finish12(uint32_t timeoutMs) {
    const uint8_t* m;
    uint32_t len;
    uint8_t cke[RSA_MAX_BYTES + 4];
    uint32_t ckeLen = 0;
    const Suite& s = *findSuite(suite);
    for (bool done = false; !done;) {
        stage = "server_flight";
        if (!nextMessage(&m, &len, timeoutMs)) return false;
        hash_update(&transcript, m, len);
        const uint8_t* b = m + 4;
        uint32_t n = len - 4;
        switch (m[0]) {
            case HS_CERTIFICATE:
                gotCertificate = true;
                if (!checkCertificate(b, n)) return false;
                break;
            case HS_CERTIFICATE_STATUS:
                takeStaple(b, n);
                break;
            case HS_SERVER_KEY_EXCHANGE:
                if (!readKeyExchange(b, n, cke, &ckeLen)) return false;
                break;
            case HS_CERTIFICATE_REQUEST: clientCertWanted = true; break;
            case HS_SERVER_HELLO_DONE: done = true; break;
            default: return fail("unexpected_message");
        }
    }
    if (s.kx == KX_RSA && certTrusted && !gotKeyShare) {
        // No signature here: only the owner of the key can read this secret, and
        // so produce the Finished message checked below.
        shared[0] = 3; shared[1] = 3; // the highest version we offered
        rng_bytes(shared + 2, 46);
        sharedLen = 48;
        uint32_t skip = version >= 0x0301 ? 2 : 0;
        if (!rsa_encrypt(peerKey, shared, 48, cke + skip)) return fail("bad_key_exchange");
        cke[0] = static_cast<uint8_t>(peerKey.len >> 8);
        cke[1] = static_cast<uint8_t>(peerKey.len);
        ckeLen = skip + peerKey.len;
        gotKeyShare = true;
    }
    if ((!keyProven && s.kx != KX_RSA) || !gotKeyShare || hsPos != hsLen) {
        if (!certProblem && !certTrusted) certProblem = "is missing";
        return fail("bad_key_exchange");
    }

    stage = "client_key_exchange";
    static const uint8_t NO_CERTS[3] = {0, 0, 0};
    if (clientCertWanted && !sendMessage(HS_CERTIFICATE, NO_CERTS, 3)) return false;
    if (!sendMessage(HS_CLIENT_KEY_EXCHANGE, cke, ckeLen)) return false;

    const uint32_t h = hash_size(hash);
    uint8_t th[48];
    transcriptHash(th);
    Part cr = {clientRandom, 32}, sr = {serverRandom, 32}, sessionHash = {th, h}, nil = {nullptr, 0};
    if (extendedMaster) tls12_prf(hash, shared, sharedLen, "extended master secret", sessionHash, nil, master, 48);
    else tls12_prf(hash, shared, sharedLen, "master secret", cr, sr, master, 48);

    uint8_t block[2 * (48 + 32 + 16)];
    tls12_prf(hash, master, 48, "key expansion", sr, cr, block, sizeof(block));
    uint8_t one = 1;
    if (!sendRecord(REC_CHANGE_CIPHER, &one, 1)) return false;
    setKeys12(tx, block, false);
    uint8_t verify[12];
    tls12_prf(hash, master, 48, "client finished", sessionHash, nil, verify, 12);
    if (!sendMessage(HS_FINISHED, verify, 12)) return false;

    // Server: optional ticket, ChangeCipherSpec, Finished.
    stage = "server_finished";
    for (;;) {
        uint8_t type;
        uint32_t n;
        if (hsPos == hsLen) {
            if (!readRecord(&type, buf->app, &n, timeoutMs)) return fail(bad ? "bad_record" : "timeout");
            if (type == REC_ALERT) { noteAlert(buf->app, n); return fail("server_alert"); }
            if (type == REC_CHANGE_CIPHER) {
                if (rx.on) return fail("unexpected_record");
                setKeys12(rx, block, true);
                continue;
            }
            if (type != REC_HANDSHAKE || n > HS_MAX - hsLen) return fail("unexpected_record");
            memcpy(buf->hs + hsLen, buf->app, n);
            hsLen += n;
        }
        if (!nextMessage(&m, &len, timeoutMs)) return false;
        if (m[0] == HS_NEW_SESSION_TICKET && !rx.on) { hash_update(&transcript, m, len); continue; }
        if (m[0] != HS_FINISHED || !rx.on || len != 16) return fail("unexpected_message");
        transcriptHash(th);
        tls12_prf(hash, master, 48, "server finished", sessionHash, nil, verify, 12);
        if (!crypto_equal(verify, m + 4, 12)) return fail("server_finished_mismatch");
        gotServerFinished = keyProven = true;
        return true;
    }
}

bool TlsClient::handshake(uint32_t timeoutMs) {
    handshakeStart = timerMillis();
    if (!io.ctx) return false;
    if (webProfile && !serverName[0]) return fail("no_server_name");
    rng_bytes(clientRandom, 32);
    rng_bytes(sessionId, 32);
    offeredGroup = GROUP_X25519;
    stage = "client_hello";
    if (!sendClientHello(nullptr, 0)) return fail("client_hello_send_fail");
    if (!readServerHello(timeoutMs)) return false;
    bool ok = tls13 ? finish13(timeoutMs) : finish12(timeoutMs);
    memset(priv, 0, sizeof(priv));
    memset(shared, 0, sizeof(shared));
    if (!ok) return false;
    est = true;
    stage = "established";
    Serial::writeString("[tls] ");
    Serial::writeString(versionName());
    Serial::writeString(" handshake established (");
    Serial::writeString(cipherName());
    Serial::writeString(")\n");
    return true;
}

// ---------------------------------------------------------------------------
// Application data
// ---------------------------------------------------------------------------
bool TlsClient::write(const uint8_t* data, uint32_t len) {
    if (!est || bad) return false;
    for (uint32_t off = 0; off < len;) {
        uint32_t n = len - off > 16384 ? 16384 : len - off;
        if (version == 0x0301 && !off && n > 1) n = 1; // hides the predictable IV of TLS 1.0
        if (!sendRecord(REC_APPDATA, data + off, n)) return false;
        off += n;
    }
    return true;
}

uint32_t TlsClient::readSome(uint8_t* out, uint32_t cap, uint32_t timeoutMs) {
    // One byte forces a record in; the rest of it is then free.
    uint32_t n = cap ? read(out, 1, timeoutMs) : 0;
    if (!n) return 0;
    uint32_t more = appLen - appPos < cap - 1 ? appLen - appPos : cap - 1;
    return more ? 1 + read(out + 1, more, timeoutMs) : 1;
}

uint32_t TlsClient::read(uint8_t* out, uint32_t needed, uint32_t timeoutMs) {
    if (!est) return 0;
    uint32_t done = 0;
    while (done < needed) {
        if (appPos < appLen) {
            uint32_t n = appLen - appPos;
            if (n > needed - done) n = needed - done;
            memcpy(out + done, buf->app + appPos, n);
            appPos += n; done += n;
            continue;
        }
        if (bad || alertLvl) break;
        uint8_t type;
        uint32_t len;
        appPos = appLen = 0;
        if (!readRecord(&type, buf->app, &len, timeoutMs)) break;
        if (type == REC_APPDATA) appLen = len;
        else if (type == REC_ALERT) { noteAlert(buf->app, len); break; }
        else if (type == REC_HANDSHAKE && tls13 && len == 5 && buf->app[0] == HS_KEY_UPDATE) {
            const uint32_t h = hash_size(hash);
            uint8_t next[48];
            bool reply = buf->app[4] == 1;
            expandLabel(hash, serverSecret, "traffic upd", nullptr, 0, next, h);
            memcpy(serverSecret, next, h);
            setKeys(rx, serverSecret);
            if (reply) {
                static const uint8_t UPDATE[5] = {HS_KEY_UPDATE, 0, 0, 1, 0};
                if (!sendRecord(REC_HANDSHAKE, UPDATE, 5)) { bad = true; break; }
                expandLabel(hash, clientSecret, "traffic upd", nullptr, 0, next, h);
                memcpy(clientSecret, next, h);
                setKeys(tx, clientSecret);
            }
        }
        // Anything else (session tickets, a 1.2 renegotiation offer) is ignored.
    }
    return done;
}
