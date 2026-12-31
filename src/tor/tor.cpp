#include <heap.hpp>
#include <tor.hpp>
#include <tor_verify.hpp>
#include <clock.hpp>
#include <interrupts.hpp>
#include <string.hpp>
#include <text.hpp>
#include <serial.hpp>

// ===========================================================================
// Encoding helpers
// ===========================================================================
static int b64val(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static int base64_decode(const char* in, int inLen, uint8_t* out, int outCap) {
    int acc = 0, bits = 0, o = 0;
    for (int i = 0; i < inLen; i++) {
        int v = b64val(in[i]);
        if (v < 0) continue; // skip '=', whitespace, newlines
        acc = (acc << 6) | v;
        bits += 6;
        if (bits >= 8) { bits -= 8; if (o < outCap) out[o++] = static_cast<uint8_t>((acc >> bits) & 0xff); }
    }
    return o;
}

static void bytes_to_hex_upper(const uint8_t* in, int len, char* out) {
    static const char* H = "0123456789ABCDEF";
    for (int i = 0; i < len; i++) { out[2 * i] = H[in[i] >> 4]; out[2 * i + 1] = H[in[i] & 0xf]; }
    out[2 * len] = '\0';
}

static void put16(uint8_t* p, uint16_t v) { p[0] = static_cast<uint8_t>(v >> 8); p[1] = static_cast<uint8_t>(v); }
static void put32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v >> 24); p[1] = static_cast<uint8_t>(v >> 16);
    p[2] = static_cast<uint8_t>(v >> 8);  p[3] = static_cast<uint8_t>(v);
}

// ===========================================================================
// ntor handshake (tor-spec 5.1.4)
// ===========================================================================
static const char NTOR_PROTOID[] = "ntor-curve25519-sha256-1";
static const uint32_t NTOR_PROTOID_LEN = 24;

static void ntor_hmac(const char* keySuffix, const uint8_t* msg, uint32_t msgLen, uint8_t out[32]) {
    uint8_t key[64];
    uint32_t k = 0;
    for (uint32_t i = 0; i < NTOR_PROTOID_LEN; i++) key[k++] = static_cast<uint8_t>(NTOR_PROTOID[i]);
    for (uint32_t i = 0; keySuffix[i]; i++) key[k++] = static_cast<uint8_t>(keySuffix[i]);
    hmac_sha256(key, k, msg, msgLen, out);
}

void ntor_client_begin(const uint8_t nodeId[20], const uint8_t B[32],
                       uint8_t xPriv[32], uint8_t X[32], uint8_t hdata84[84]) {
    rng_bytes(xPriv, 32);
    x25519_base(X, xPriv);
    for (int i = 0; i < 20; i++) hdata84[i] = nodeId[i];
    for (int i = 0; i < 32; i++) hdata84[20 + i] = B[i];
    for (int i = 0; i < 32; i++) hdata84[52 + i] = X[i];
}

static bool all_zero(const uint8_t* p, int n) {
    uint8_t d = 0; for (int i = 0; i < n; i++) d |= p[i]; return d == 0;
}

bool ntor_client_finish(const uint8_t nodeId[20], const uint8_t B[32],
                        const uint8_t xPriv[32], const uint8_t X[32],
                        const uint8_t Y[32], const uint8_t AUTH[32],
                        uint8_t keyMaterial[72]) {
    uint8_t xy[32], xb[32];
    x25519_scalarmult(xy, xPriv, Y);
    x25519_scalarmult(xb, xPriv, B);
    if (all_zero(xy, 32) || all_zero(xb, 32)) return false; // reject low-order points

    // secret_input = xy | xb | ID | B | X | Y | PROTOID
    uint8_t si[32 + 32 + 20 + 32 + 32 + 32 + 24];
    uint32_t p = 0;
    for (int i = 0; i < 32; i++) si[p++] = xy[i];
    for (int i = 0; i < 32; i++) si[p++] = xb[i];
    for (int i = 0; i < 20; i++) si[p++] = nodeId[i];
    for (int i = 0; i < 32; i++) si[p++] = B[i];
    for (int i = 0; i < 32; i++) si[p++] = X[i];
    for (int i = 0; i < 32; i++) si[p++] = Y[i];
    for (uint32_t i = 0; i < NTOR_PROTOID_LEN; i++) si[p++] = static_cast<uint8_t>(NTOR_PROTOID[i]);

    uint8_t keySeed[32], verify[32];
    ntor_hmac(":key_extract", si, p, keySeed);
    ntor_hmac(":verify", si, p, verify);

    // auth_input = verify | ID | B | Y | X | PROTOID | "Server"
    uint8_t ai[32 + 20 + 32 + 32 + 32 + 24 + 6];
    uint32_t a = 0;
    for (int i = 0; i < 32; i++) ai[a++] = verify[i];
    for (int i = 0; i < 20; i++) ai[a++] = nodeId[i];
    for (int i = 0; i < 32; i++) ai[a++] = B[i];
    for (int i = 0; i < 32; i++) ai[a++] = Y[i];
    for (int i = 0; i < 32; i++) ai[a++] = X[i];
    for (uint32_t i = 0; i < NTOR_PROTOID_LEN; i++) ai[a++] = static_cast<uint8_t>(NTOR_PROTOID[i]);
    const char* srv = "Server";
    for (int i = 0; i < 6; i++) ai[a++] = static_cast<uint8_t>(srv[i]);

    uint8_t authExpect[32];
    ntor_hmac(":mac", ai, a, authExpect);
    if (!crypto_equal(authExpect, AUTH, 32)) return false;

    // KDF-RFC5869: PRK = keySeed, info = PROTOID || ":key_expand"
    uint8_t mexpand[24 + 11];
    uint32_t m = 0;
    for (uint32_t i = 0; i < NTOR_PROTOID_LEN; i++) mexpand[m++] = static_cast<uint8_t>(NTOR_PROTOID[i]);
    const char* ke = ":key_expand";
    for (int i = 0; ke[i]; i++) mexpand[m++] = static_cast<uint8_t>(ke[i]);
    hkdf_sha256_expand(keySeed, mexpand, m, keyMaterial, 72);
    return true;
}

// ===========================================================================
// Link
// ===========================================================================
enum : uint8_t { CELL_RELAY = 3, CELL_DESTROY = 4, CELL_VERSIONS = 7, CELL_NETINFO = 8, CELL_RELAY_EARLY = 9, CELL_CREATE2 = 10, CELL_CREATED2 = 11, CELL_CERTS = 129 };
enum : uint8_t { RELAY_BEGIN = 1, RELAY_DATA = 2, RELAY_END = 3, RELAY_CONNECTED = 4, RELAY_SENDME = 5, RELAY_TRUNCATED = 9, RELAY_BEGIN_DIR = 13, RELAY_EXTEND2 = 14, RELAY_EXTENDED2 = 15 };
static const uint32_t VAR_CELL = 8192;

bool TorLink::sendCell(uint32_t circ, uint8_t command, const uint8_t payload[509]) {
    uint8_t c[5 + 509];
    uint32_t h = circIdLen;
    if (h == 4) put32(c, circ); else put16(c, static_cast<uint16_t>(circ));
    c[h++] = command;
    memcpy(c + h, payload, 509);
    writing.lock(true); // a cell is never cut short, not even by Ctrl+C
    bool ok = !dead && tls->write(c, h + 509);
    if (!ok) dead = true;
    writing.unlock();
    return ok;
}

bool TorLink::readCell(uint32_t* circ, uint8_t* command, uint8_t* payload, uint32_t cap, uint32_t* lenOut, uint32_t timeoutMs) {
    uint8_t h[7];
    if (tls->read(h, 1, timeoutMs) != 1) { if (tls->broken() || !tcp->alive()) dead = true; return false; }
    const uint32_t rest = 15000; // the remainder of a cell must follow
    uint32_t idLen = circIdLen;
    bool ok = tls->read(h + 1, idLen, rest) == idLen; // the other id bytes and the command
    if (ok) {
        *circ = idLen == 4 ? (static_cast<uint32_t>(h[0]) << 24) | (static_cast<uint32_t>(h[1]) << 16) | (static_cast<uint32_t>(h[2]) << 8) | h[3]
                           : (static_cast<uint32_t>(h[0]) << 8) | h[1];
        *command = h[idLen];
        uint32_t len = 509;
        if (*command == CELL_VERSIONS || *command >= 128) { // variable length
            uint8_t l[2];
            ok = tls->read(l, 2, rest) == 2;
            len = (static_cast<uint32_t>(l[0]) << 8) | l[1];
        }
        uint32_t take = len < cap ? len : cap;
        ok = ok && (!take || tls->read(payload, take, rest) == take);
        for (uint32_t left = len - take; ok && left;) {
            uint8_t skip[256];
            uint32_t n = left < sizeof(skip) ? left : sizeof(skip);
            ok = tls->read(skip, n, rest) == n;
            left -= n;
        }
        *lenOut = take;
    }
    if (!ok) dead = true;
    return ok;
}

bool TorLink::handshake(uint32_t timeoutMs) {
    // VERSIONS always uses a 2-byte circuit id: offer link versions 3, 4 and 5.
    static const uint8_t VERSIONS[] = {0, 0, CELL_VERSIONS, 0, 6, 0, 3, 0, 4, 0, 5};
    if (!tls->write(VERSIONS, sizeof(VERSIONS))) return false;
    uint8_t* p = static_cast<uint8_t*>(kmalloc(VAR_CELL));
    if (!p) return false;
    for (int i = 0; i < 24 && !gotNetinfo; i++) {
        uint32_t circ, len;
        uint8_t cmd;
        if (!readCell(&circ, &cmd, p, VAR_CELL, &len, timeoutMs)) break;
        if (cmd == CELL_VERSIONS) {
            for (uint32_t k = 0; k + 1 < len; k += 2) {
                int v = (p[k] << 8) | p[k + 1];
                if (v >= 3 && v <= 5 && v > version) version = v;
            }
            circIdLen = version >= 4 ? 4 : 2;
        } else if (cmd == CELL_CERTS && len) certs = p[0];
        else if (cmd == CELL_NETINFO) gotNetinfo = true;
    }
    kfree(p);
    if (!gotNetinfo || !version) return false;
    // Our time stays 0 and our own address is left out, as clients should.
    uint8_t info[509] = {0, 0, 0, 0, 4, 4};
    put32(info + 6, guard.ip);
    return sendCell(0, CELL_NETINFO, info);
}

TorLink* TorLink::open(const TorRelay& guard, const char** stage) {
    *stage = "tcp_connect";
    TcpConn* tcp = TcpConn::open(ipFrom4(guard.ip), guard.orPort);
    if (!tcp) return nullptr;
    tcp->patient = true;
    TorLink* l = static_cast<TorLink*>(kmalloc(sizeof(TorLink)));
    TlsClient* tls = TlsClient::create(tcpTransport(tcp), TlsClient::TOR_LINK);
    bool ok = l && tls;
    if (ok) {
        memset(l, 0, sizeof(*l));
        l->guard = guard;
        l->tcp = tcp;
        l->tls = tls;
        l->circIdLen = 2;
        ok = tls->handshake(10000);
        *stage = tls->stageName();
        if (ok) { *stage = "link_handshake"; ok = l->handshake(8000); }
        if (ok) ok = taskStart(receiver, l, "tor-link") != nullptr;
    }
    if (ok) { *stage = "link_ok"; return l; }
    TlsClient::destroy(tls);
    tcp->close();
    kfree(l);
    return nullptr;
}

void TorLink::receiver(void* self) {
    TorLink* l = static_cast<TorLink*>(self);
    uint8_t* p = static_cast<uint8_t*>(kmalloc(VAR_CELL));
    if (!p) l->dead = true;
    while (!l->dead) {
        uint32_t circ, len;
        uint8_t cmd;
        if (!l->readCell(&circ, &cmd, p, VAR_CELL, &len, 1000)) continue;
        for (TorCircuit* c = l->circuits; c; c = c->next) {
            if (c->id != circ) continue;
            if (cmd == CELL_DESTROY) c->dead = true;
            else if (cmd == CELL_CREATED2 && !c->hopCount) { memcpy(c->answerData, p, sizeof(c->answerData)); c->answer = cmd; }
            else if (cmd == CELL_RELAY || cmd == CELL_RELAY_EARLY) c->receive(p);
            break;
        }
    }
    kfree(p);
    // The circuits' owners see alive() turn false and close them.
    while (!l->released || l->circuits || l->writing.depth) cpuRelax();
    TlsClient::destroy(l->tls);
    l->tcp->close();
    kfree(l);
}
void TorLink::close() { dead = released = true; }

// ===========================================================================
// Circuit
// ===========================================================================
void TorCircuit::addHop(const uint8_t km[72]) { // Df | Db | Kf | Kb
    static const uint8_t ZERO_IV[16] = {};
    TorHop& h = hops[hopCount];
    sha1_init(&h.fwdDigest); sha1_update(&h.fwdDigest, km, 20);
    sha1_init(&h.bwdDigest); sha1_update(&h.bwdDigest, km + 20, 20);
    aes128_ctr_init(&h.fwdCipher, km + 40, ZERO_IV);
    aes128_ctr_init(&h.bwdCipher, km + 56, ZERO_IV);
    h.dataCells = 0;
    h.onion = false;
    hopCount++;
}
void TorCircuit::addOnionHop(const uint8_t km[128]) { // Df | Db | Kf | Kb, 32 bytes each
    if (hopCount >= HOPS) return;
    TorHop& h = hops[hopCount];
    memset(&h, 0, sizeof(h));
    sha3_init(&h.fwd3); sha3_update(&h.fwd3, km, 32);
    sha3_init(&h.bwd3); sha3_update(&h.bwd3, km + 32, 32);
    aes_expand_key(km + 64, 32, h.fwdKey.schedule);
    aes_expand_key(km + 96, 32, h.bwdKey.schedule);
    h.fwdKey.pos = h.bwdKey.pos = 16;
    h.onion = true;
    hopCount++;
}
static void cryptOnion(TorHop::Ctr& c, uint8_t* p, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        if (c.pos == 16) {
            aes_encrypt_block(c.schedule, 14, c.counter, c.stream);
            for (int k = 15; k >= 0 && !++c.counter[k]; k--) {}
            c.pos = 0;
        }
        p[i] = static_cast<uint8_t>(p[i] ^ c.stream[c.pos++]);
    }
}
bool TorCircuit::control(uint8_t command, const uint8_t* data, uint16_t len) { answer = 0; return sendRelay(command, 0, data, len); }
bool TorCircuit::waitAnswer(uint8_t wanted, uint32_t timeoutMs) {
    for (uint32_t start = timerMillis(); alive() && !answer && timerMillis() - start < timeoutMs && !interruptRequested();) cpuRelax();
    return alive() && answer == wanted;
}

TorCircuit* TorCircuit::create(TorLink* link, const uint8_t key[32], uint32_t timeoutMs) {
    TorCircuit* c = static_cast<TorCircuit*>(kmalloc(sizeof(TorCircuit)));
    if (!c) return nullptr;
    memset(c, 0, sizeof(*c));
    c->link = link;
    c->path[0] = link->guard;
    c->sendWindow = 1000;
    c->nextStream = 1;
    for (bool taken = true; taken;) { // the high bit marks the side that connected
        uint8_t r[4];
        rng_bytes(r, 4);
        c->id = link->circIdLen == 4 ? 0x80000000u | (static_cast<uint32_t>(r[0] & 0x7F) << 24) | (static_cast<uint32_t>(r[1]) << 16) | (static_cast<uint32_t>(r[2]) << 8) | r[3]
                                     : 0x8000u | (static_cast<uint32_t>(r[0] & 0x7F) << 8) | r[1];
        taken = false;
        for (TorCircuit* o = link->circuits; o; o = o->next) if (o->id == c->id) taken = true;
    }
    c->next = link->circuits;
    link->circuits = c;
    uint8_t x[32], X[32], km[72], payload[509] = {0, 2, 0, 84}; // HTYPE ntor, HLEN
    ntor_client_begin(link->guard.id, key, x, X, payload + 4);
    if (link->sendCell(c->id, CELL_CREATE2, payload) && c->waitAnswer(CELL_CREATED2, timeoutMs) &&
        ((c->answerData[0] << 8) | c->answerData[1]) >= 64 && ntor_client_finish(link->guard.id, key, x, X, c->answerData + 2, c->answerData + 34, km)) {
        memcpy(c->keyProof, km, 20);
        memcpy(c->hopKey[0], key, 32);
        c->addHop(km);
        Serial::writeString("[tor] ntor circuit established (guard)\n");
        return c;
    }
    c->close();
    return nullptr;
}

bool TorCircuit::extend(const TorRelay& r, const uint8_t key[32], uint32_t timeoutMs) {
    uint8_t b[32];
    uint32_t n = 0;
    b[n++] = 2; // two ways to name the relay: IPv4 address, and RSA identity
    b[n++] = 0; b[n++] = 6; put32(b + n, r.ip); n += 4; put16(b + n, r.orPort); n += 2;
    b[n++] = 2; b[n++] = 20; memcpy(b + n, r.id, 20); n += 20;
    if (!extendTo(b, n, r.id, key, timeoutMs)) return false;
    path[hopCount - 1] = r;
    return true;
}
bool TorCircuit::extendTo(const uint8_t* specs, uint32_t n, const uint8_t id[20], const uint8_t key[32], uint32_t timeoutMs) {
    uint8_t x[32], X[32], km[72], b[498];
    if (!hopCount || hopCount >= HOPS || n > sizeof(b) - 88) return false;
    memcpy(b, specs, n);
    put16(b + n, 2); put16(b + n + 2, 84); n += 4;
    ntor_client_begin(id, key, x, X, b + n);
    answer = 0;
    if (!sendRelay(RELAY_EXTEND2, 0, b, static_cast<uint16_t>(n + 84), true) || !waitAnswer(RELAY_EXTENDED2, timeoutMs) ||
        ((answerData[0] << 8) | answerData[1]) < 64 || !ntor_client_finish(id, key, x, X, answerData + 2, answerData + 34, km)) return false;
    memset(&path[hopCount], 0, sizeof(TorRelay));
    memcpy(path[hopCount].id, id, 20);
    memcpy(hopKey[hopCount], key, 32);
    addHop(km);
    return true;
}

bool TorCircuit::sendRelay(uint8_t command, uint16_t stream, const uint8_t* data, uint16_t len, bool early) {
    if (!alive() || !hopCount || len > 498) return false;
    uint8_t p[509], digest[32];
    memset(p, 0, sizeof(p));
    p[0] = command;
    put16(p + 3, stream);
    put16(p + 9, len);
    if (len) memcpy(p + 11, data, len);
    // Cipher and digest run on from cell to cell: cells must leave in the order
    // they were prepared.
    link->writing.lock(true);
    TorHop& last = hops[hopCount - 1];
    if (last.onion) {
        sha3_update(&last.fwd3, p, 509);
        Sha3Ctx fin = last.fwd3;
        sha3_final(&fin, digest, 32);
    } else {
        sha1_update(&last.fwdDigest, p, 509); // over the cell with an empty digest field
        Sha1Ctx fin = last.fwdDigest;
        sha1_final(&fin, digest);
    }
    memcpy(p + 5, digest, 4);
    for (int h = hopCount - 1; h >= 0; h--) if (hops[h].onion) cryptOnion(hops[h].fwdKey, p, 509); else aes128_ctr_crypt(&hops[h].fwdCipher, p, p, 509);
    bool ok = link->sendCell(id, early ? CELL_RELAY_EARLY : CELL_RELAY, p);
    link->writing.unlock();
    return ok;
}

void TorCircuit::receive(uint8_t* p) {
    // Peel one layer per hop; the hop that sent the cell is recognized by the
    // running digest.
    for (int h = 0; h < hopCount; h++) {
        if (hops[h].onion) cryptOnion(hops[h].bwdKey, p, 509); else aes128_ctr_crypt(&hops[h].bwdCipher, p, p, 509);
        if (p[1] || p[2]) continue;
        uint8_t saved[4], digest[32];
        memcpy(saved, p + 5, 4);
        memset(p + 5, 0, 4);
        Sha1Ctx run = {};
        Sha3Ctx run3 = {};
        if (hops[h].onion) {
            run3 = hops[h].bwd3;
            sha3_update(&run3, p, 509);
            Sha3Ctx fin = run3;
            sha3_final(&fin, digest, 32);
        } else {
            run = hops[h].bwdDigest;
            sha1_update(&run, p, 509);
            Sha1Ctx fin = run;
            sha1_final(&fin, digest);
        }
        if (!crypto_equal(digest, saved, 4)) { memcpy(p + 5, saved, 4); continue; }
        if (hops[h].onion) hops[h].bwd3 = run3; else hops[h].bwdDigest = run;

        uint8_t command = p[0];
        uint16_t stream = static_cast<uint16_t>((p[3] << 8) | p[4]), len = static_cast<uint16_t>((p[9] << 8) | p[10]);
        const uint8_t* d = p + 11;
        if (len > 498) return;
        if (command == RELAY_DATA && ++hops[h].dataCells >= 100) {
            // Circuit SENDME, authenticated with the digest of the cell that
            // filled the window.
            hops[h].dataCells = 0;
            uint8_t ack[23] = {1, 0, 20};
            memcpy(ack + 3, digest, 20);
            sendRelay(RELAY_SENDME, 0, ack, sizeof(ack));
        }
        // The answer to EXTEND2 and to the messages for onion services.
        if (command == RELAY_EXTENDED2 || command == 37 || command == 39 || command == 40) { memcpy(answerData, d, sizeof(answerData)); answer = command; return; }
        if (command == RELAY_TRUNCATED) { dead = true; return; }
        if (command == RELAY_SENDME && !stream) { sendWindow += 100; return; }
        for (TorStream* s = streams; s; s = s->next) {
            if (s->id != stream) continue;
            if (command == RELAY_CONNECTED) s->state = TorStream::OPEN;
            else if (command == RELAY_SENDME) s->sendWindow += 50;
            else if (command == RELAY_END) { s->state = TorStream::ENDED; s->reason = len ? d[0] : static_cast<uint8_t>(TorStream::MISC); }
            else if (command == RELAY_DATA) {
                if (s->rx.append(d, len)) s->cells++;
                else { s->state = TorStream::ENDED; s->reason = TorStream::MISC; }
                s->acknowledge();
            }
            break;
        }
        return;
    }
}

TorStream* TorCircuit::open(uint8_t command, const uint8_t* body, uint16_t len) {
    TorStream* s = static_cast<TorStream*>(kmalloc(sizeof(TorStream)));
    if (!s) return nullptr;
    memset(s, 0, sizeof(*s));
    s->rx = Buffer();
    s->circuit = this;
    s->id = nextStream++;
    if (!nextStream) nextStream = 1;
    s->sendWindow = 500;
    s->next = streams;
    streams = s;
    if (!sendRelay(command, s->id, body, len)) { s->state = TorStream::ENDED; s->reason = TorStream::DESTROYED; }
    return s;
}
TorStream* TorCircuit::beginDir() { return open(RELAY_BEGIN_DIR, nullptr, 0); }
TorStream* TorCircuit::begin(const char* host, uint16_t port) {
    char b[280];
    if (strlen(host) > 253) return nullptr;
    formatText(b, sizeof(b), findText(host, ":") ? "[%s]:%u" : "%s:%u", host, port);
    return open(RELAY_BEGIN, reinterpret_cast<const uint8_t*>(b), static_cast<uint16_t>(strlen(b) + 1));
}

void TorCircuit::close() {
    while (streams) streams->close();
    if (alive()) {
        uint8_t p[509] = {};
        link->sendCell(id, CELL_DESTROY, p);
    }
    for (TorCircuit** at = &link->circuits; *at; at = &(*at)->next) if (*at == this) { *at = next; break; }
    memset(hops, 0, sizeof(hops));
    kfree(this);
}

// ===========================================================================
// Stream
// ===========================================================================
void TorStream::acknowledge() {
    // Hold it back while the reader is far behind, so memory use stays bounded.
    while (cells >= 50 && rx.len - used < 262144 && state != ENDED) {
        cells = static_cast<uint16_t>(cells - 50);
        if (!circuit->sendRelay(RELAY_SENDME, id, nullptr, 0)) return;
    }
}
bool TorStream::waitOpen(uint32_t timeoutMs) {
    for (uint32_t start = timerMillis(); state == OPENING && circuit->alive() && timerMillis() - start < timeoutMs && !interruptRequested();) cpuRelax();
    return state == OPEN;
}
bool TorStream::send(const uint8_t* data, uint32_t len) {
    uint32_t start = timerMillis();
    while (len) {
        if (state != OPEN || !circuit->alive() || interruptRequested() || timerMillis() - start > 30000) return false;
        if (sendWindow <= 0 || circuit->sendWindow <= 0) { cpuRelax(); continue; }
        uint16_t n = len > 498 ? 498 : static_cast<uint16_t>(len);
        sendWindow--;
        circuit->sendWindow--;
        if (!circuit->sendRelay(RELAY_DATA, id, data, n)) return false;
        data += n;
        len -= n;
        start = timerMillis();
    }
    return true;
}
uint32_t TorStream::readSome(uint8_t* out, uint32_t cap, uint32_t timeoutMs) {
    for (uint32_t start = timerMillis(); rx.len == used && state != ENDED && circuit->alive() && timerMillis() - start < timeoutMs && !interruptRequested();) cpuRelax();
    uint32_t n = static_cast<uint32_t>(rx.len - used);
    if (n > cap) n = cap;
    if (!n) return 0;
    memcpy(out, rx.data + used, n);
    used += n;
    if (used == rx.len) { rx.clear(); used = 0; }
    else if (used > 131072) { memmove(rx.data, rx.data + used, rx.len - used); rx.len -= used; used = 0; }
    acknowledge();
    return n;
}
uint32_t TorStream::read(uint8_t* out, uint32_t needed, uint32_t timeoutMs) {
    uint32_t got = 0, start = timerMillis();
    while (got < needed) {
        uint32_t passed = timerMillis() - start;
        uint32_t n = readSome(out + got, needed - got, passed < timeoutMs ? timeoutMs - passed : 0);
        if (!n) break;
        got += n;
    }
    return got;
}
void TorStream::close() {
    uint8_t why = DONE;
    if (state != ENDED) circuit->sendRelay(RELAY_END, id, &why, 1);
    for (TorStream** at = &circuit->streams; *at; at = &(*at)->next) if (*at == this) { *at = next; break; }
    rx.release();
    kfree(this);
}

// --------------------------------------------------------------------------
// Directory
// --------------------------------------------------------------------------
struct TorAuthority { const char* name; const char* ip; uint16_t port; };
static const TorAuthority AUTHORITIES[] = {
    { "moria1",     "128.31.0.39",     9231 },
    { "tor26",      "217.196.147.77",  80 },
    { "dizum",      "45.66.35.11",     80 },
    { "gabelmoo",   "131.188.40.189",  80 },
    { "dannenberg", "193.23.244.244",  80 },
    { "maatuska",   "91.223.231.13",   443 },
    { "longclaw",   "199.58.81.140",   80 },
    { "sekhmet",    "204.13.164.118",  80 },
    { "Faravahar",  "216.218.219.41",  80 },
};
static const int AUTHORITY_COUNT = sizeof(AUTHORITIES) / sizeof(AUTHORITIES[0]);

// Fast random numbers for sampling: AES-CTR keyed from the kernel RNG.
static uint32_t rand32() {
    static AesCtrState stream;
    static bool keyed = false;
    static uint8_t pool[1024];
    static uint32_t left = 0;
    if (!keyed) {
        uint8_t seed[32];
        rng_bytes(seed, sizeof(seed));
        aes128_ctr_init(&stream, seed, seed + 16);
        keyed = true;
    }
    if (left < 4) {
        memset(pool, 0, sizeof(pool));
        aes128_ctr_crypt(&stream, pool, pool, sizeof(pool));
        left = sizeof(pool);
    }
    left -= 4;
    uint32_t v;
    memcpy(&v, pool + left, 4);
    return v;
}

// Copy the next space-separated word and return the position after it.
static const char* nextWord(const char* p, char* out, int cap) {
    while (*p == ' ') p++;
    int n = 0;
    while (*p && *p != ' ') { if (n < cap - 1) out[n++] = *p; p++; }
    out[n] = '\0';
    return p;
}

static uint32_t takeNumber(const char** p) {
    uint32_t v = 0;
    while (**p >= '0' && **p <= '9') { v = v * 10u + static_cast<uint32_t>(**p - '0'); (*p)++; }
    return v;
}

// Evaluate an exit policy summary such as "accept 80,443,1000-2000".
static bool policyAllows(const char* p, uint32_t port) {
    bool accept = startsWith(p, "accept ");
    p += 7;
    while (*p) {
        uint32_t lo = takeNumber(&p), hi = lo;
        if (*p == '-') { p++; hi = takeNumber(&p); }
        if (port >= lo && port <= hi) return accept;
        if (*p != ',') break;
        p++;
    }
    return !accept;
}

// Relays by capability, because Tor weights each class differently per position.
enum RelayClass { CLASS_M, CLASS_G, CLASS_E, CLASS_D, CLASS_COUNT }; // middle-only, guard, exit, both

struct ConsensusParser {
    TorDirectory* dir;
    TorRelay guard[CLASS_COUNT][TorDirectory::GUARDS];
    TorRelay middle[CLASS_COUNT][TorDirectory::MIDDLES];
    TorRelay exit[CLASS_COUNT][TorDirectory::EXITS];
    uint32_t guardTotal[CLASS_COUNT], middleTotal[CLASS_COUNT], exitTotal[CLASS_COUNT];
    uint32_t guardW[CLASS_COUNT], middleW[CLASS_COUNT], exitW[CLASS_COUNT];
    int64_t validAfter, validUntil;
    bool isDir;                     // V2Dir: can answer descriptor requests
    const uint8_t* keepGuard;       // identity to keep, or null
    TorRelay kept;
    bool keptFound;
    TorRelay cur;
    bool have, isGuard, isExit, usable, exitWeb;
    uint32_t bandwidth;
    bool sawHeader, sawFooter;
    char line[512];
    uint32_t lineLen;
};
static ConsensusParser g_parser;
static ConsensusHasher g_hasher;

// Weighted reservoir sampling: after the whole list has been seen, each slot
// holds relay R with probability weight(R) / total, independently per slot.
static void offerRelay(TorRelay* slots, int count, uint32_t* total, const TorRelay& relay, uint32_t weight) {
    if (weight == 0) return;
    *total += weight;
    for (int i = 0; i < count; i++)
        if (rand32() % *total < weight) slots[i] = relay;
}

static void finishRelay(ConsensusParser& c) {
    if (c.have && c.usable) {
        int k = c.isGuard ? (c.isExit ? CLASS_D : CLASS_G) : (c.isExit ? CLASS_E : CLASS_M);
        if (c.isGuard && c.keepGuard && crypto_equal(c.cur.id, c.keepGuard, 20)) { c.kept = c.cur; c.keptFound = true; }
        if (c.isGuard) offerRelay(c.guard[k], TorDirectory::GUARDS, &c.guardTotal[k], c.cur, c.bandwidth);
        if (c.isExit && c.exitWeb) offerRelay(c.exit[k], TorDirectory::EXITS, &c.exitTotal[k], c.cur, c.bandwidth);
        if (c.isDir) offerRelay(c.middle[k], TorDirectory::MIDDLES, &c.middleTotal[k], c.cur, c.bandwidth);
    }
    c.have = false;
}

// Merge the per-class samples into the final slots: choose a class with
// probability proportional to (class bandwidth x position weight).
static bool mergeSlots(TorRelay* out, int count, const TorRelay* classes, const uint32_t* totals, const uint32_t* w) {
    uint32_t share[CLASS_COUNT], sum = 0;
    for (int k = 0; k < CLASS_COUNT; k++) { share[k] = (totals[k] >> 12) * w[k]; sum += share[k]; }
    if (sum == 0) return false;
    for (int i = 0; i < count; i++) {
        uint32_t pick = rand32() % sum;
        int k = 0;
        while (pick >= share[k]) pick -= share[k++];
        out[i] = classes[k * count + i];
    }
    return true;
}

static uint32_t weightValue(const char* line, const char* name) {
    char word[24];
    uint32_t n = static_cast<uint32_t>(strlen(name));
    const char* p = line;
    while (*p) {
        p = nextWord(p, word, sizeof(word));
        if (startsWith(word, name) && word[n] == '=') {
            const char* v = word + n + 1;
            uint32_t x = takeNumber(&v);
            return x > 10000 ? 10000 : x;
        }
    }
    return 10000;
}

static void consensusLine(ConsensusParser& c) {
    const char* l = c.line;
    TorDirectory& d = *c.dir;
    if (startsWith(l, "r ")) {
        finishRelay(c);
        c.isDir = c.isGuard = c.isExit = c.usable = c.exitWeb = false;
        c.bandwidth = 0;
        char word[48];
        const char* p = nextWord(l + 2, c.cur.nickname, sizeof(c.cur.nickname));
        p = nextWord(p, word, sizeof(word));
        bool ok = base64_decode(word, static_cast<int>(strlen(word)), c.cur.id, 20) == 20;
        p = nextWord(p, word, sizeof(word));
        ok = ok && base64_decode(word, static_cast<int>(strlen(word)), c.cur.digest, 20) == 20;
        p = nextWord(p, word, sizeof(word)); // publication date
        p = nextWord(p, word, sizeof(word)); // publication time
        while (*p == ' ') p++;
        c.cur.ip = 0;
        for (int i = 0; i < 4; i++) { c.cur.ip = (c.cur.ip << 8) | (takeNumber(&p) & 0xff); if (*p == '.') p++; }
        while (*p == ' ') p++;
        c.cur.orPort = static_cast<uint16_t>(takeNumber(&p));
        c.have = ok && c.cur.ip && c.cur.orPort;
        if (c.have) d.relays++;
    } else if (startsWith(l, "s ") && c.have) {
        bool fast = false, stable = false, running = false, valid = false, bad = false;
        char flag[20];
        const char* p = l + 2;
        while (*p) {
            p = nextWord(p, flag, sizeof(flag));
            if (!strcmp(flag, "Guard")) c.isGuard = true;
            else if (!strcmp(flag, "Exit")) c.isExit = true;
            else if (!strcmp(flag, "V2Dir")) c.isDir = true;
            else if (!strcmp(flag, "Fast")) fast = true;
            else if (!strcmp(flag, "Stable")) stable = true;
            else if (!strcmp(flag, "Running")) running = true;
            else if (!strcmp(flag, "Valid")) valid = true;
            else if (!strcmp(flag, "BadExit") || !strcmp(flag, "MiddleOnly") || !strcmp(flag, "Sybil")) bad = true;
        }
        d.guards += c.isGuard; d.exits += c.isExit; d.fast += fast;
        d.stable += stable; d.running += running; d.valid += valid;
        c.usable = fast && stable && running && valid && !bad;
        c.isGuard = c.isGuard && c.isDir; // as in Tor, guards must serve directory requests
        if (c.usable && c.isGuard) d.usableGuards++;
    } else if (startsWith(l, "w Bandwidth=")) {
        const char* p = l + 12;
        c.bandwidth = takeNumber(&p);
    } else if (startsWith(l, "p ")) {
        c.exitWeb = policyAllows(l + 2, 80) && policyAllows(l + 2, 443);
    } else if (startsWith(l, "network-status-version 3")) {
        c.sawHeader = true;
    } else if (startsWith(l, "directory-footer")) {
        finishRelay(c);
        c.sawFooter = true;
    } else if (startsWith(l, "valid-after ")) {
        c.validAfter = torParseTime(l + 12);
    } else if (startsWith(l, "valid-until ")) {
        c.validUntil = torParseTime(l + 12);
    } else if (startsWith(l, "bandwidth-weights ")) {
        c.guardW[CLASS_G] = weightValue(l, "Wgg");  c.guardW[CLASS_D] = weightValue(l, "Wgd");
        c.middleW[CLASS_M] = weightValue(l, "Wmm"); c.middleW[CLASS_G] = weightValue(l, "Wmg");
        c.middleW[CLASS_E] = weightValue(l, "Wme"); c.middleW[CLASS_D] = weightValue(l, "Wmd");
        c.exitW[CLASS_E] = weightValue(l, "Wee");   c.exitW[CLASS_D] = weightValue(l, "Wed");
    }
}

static TcpConn* openAndRequest(const TorAuthority& a, const char* request) {
    uint32_t ip;
    TcpConn* c = parseIpv4(a.ip, &ip) ? TcpConn::open(ipFrom4(ip), a.port) : nullptr;
    if (c && !c->send(reinterpret_cast<const uint8_t*>(request), static_cast<uint32_t>(strlen(request)))) closeTcp(c);
    return c;
}

// Fetch the authorities' key certificates and check the consensus signatures.
static int verifyConsensus(int64_t now) {
    static const uint32_t ROOM = 128u << 10;
    char* certs = static_cast<char*>(kmalloc(ROOM));
    if (!certs) return 0; // not checked is not trusted
    int good = 0;
    uint32_t firstAuth = rand32() % AUTHORITY_COUNT;
    for (int n = 0; n < 4 && good < TOR_AUTHORITY_QUORUM; n++) {
        TcpConn* c = openAndRequest(AUTHORITIES[(firstAuth + n) % AUTHORITY_COUNT], "GET /tor/keys/all HTTP/1.0\r\n\r\n");
        if (!c) continue;
        uint32_t len = 0;
        while (len < ROOM - 1) {
            uint32_t room = ROOM - 1 - len;
            uint32_t got = c->readSome(reinterpret_cast<uint8_t*>(certs) + len, room, 8000);
            if (got == 0) break;
            len += got;
        }
        c->close();
        certs[len] = '\0';
        good = consensusCountSignatures(&g_hasher, certs, now);
    }
    kfree(certs);
    return good >= TOR_AUTHORITY_QUORUM ? good : 0;
}

bool torFetchDirectory(TorDirectory* dir, void (*progress)(const char*),
                       const uint8_t* keepGuard) {
    static uint8_t chunk[4096];
    uint32_t firstAuth = rand32() % AUTHORITY_COUNT;
    for (int n = 0; n < AUTHORITY_COUNT; n++) {
        const TorAuthority& a = AUTHORITIES[(firstAuth + n) % AUTHORITY_COUNT];
        memset(dir, 0, sizeof(*dir));
        memset(&g_parser, 0, sizeof(g_parser));
        g_parser.dir = dir;
        g_parser.keepGuard = keepGuard;
        consensusHashInit(&g_hasher);
        uint32_t blank = 0; // progress through the CRLFCRLF that ends the HTTP header
        if (progress) { progress("  Directory authority "); progress(a.name); progress(": "); }
        TcpConn* conn = openAndRequest(a, "GET /tor/status-vote/current/consensus HTTP/1.0\r\n\r\n");
        if (!conn) {
            if (interruptRequested()) return false;
            if (progress) progress("unreachable\n");
            Serial::writeString("[tor] directory authority unreachable, trying next\n");
            continue;
        }
        uint32_t start = timerMillis(), nextDot = 512 * 1024;
        while (timerMillis() - start < 120000) {
            uint16_t got = static_cast<uint16_t>(conn->readSome(chunk, sizeof(chunk), 10000));
            if (got == 0) break;
            dir->bytes += got;
            uint16_t body = 0;
            while (blank < 4 && body < got) {
                char ch = static_cast<char>(chunk[body++]);
                blank = (ch == "\r\n\r\n"[blank]) ? blank + 1 : (ch == '\r' ? 1 : 0);
            }
            if (blank < 4) continue;
            consensusHashFeed(&g_hasher, chunk + body, static_cast<uint32_t>(got - body));
            for (uint16_t i = body; i < got; i++) {
                char ch = static_cast<char>(chunk[i]);
                if (ch == '\n') {
                    g_parser.line[g_parser.lineLen] = '\0';
                    consensusLine(g_parser);
                    g_parser.lineLen = 0;
                } else if (ch != '\r' && g_parser.lineLen < sizeof(g_parser.line) - 1) {
                    g_parser.line[g_parser.lineLen++] = ch;
                }
            }
            if (progress && dir->bytes >= nextDot) { progress("."); nextDot += 512 * 1024; }
        }
        conn->close();
        if (interruptRequested()) return false;
        ConsensusParser& c = g_parser;
        const char* problem = nullptr;
        int64_t now = clockUnixTime();
        // A signed consensus proves that its start time has passed. That can only
        // move a clock that is behind forward, never back, and it needs no
        // unencrypted time lookup.
        if (c.sawFooter && now < c.validAfter && clockSource() != CLOCK_NTP && verifyConsensus(c.validAfter) >= TOR_AUTHORITY_QUORUM) {
            Serial::writeString("[tor] clock was behind; set from the signed consensus\n");
            clockSet(c.validAfter * 1000, CLOCK_TOR);
            now = c.validAfter;
        }
        if (!c.sawHeader || !c.sawFooter ||
            !mergeSlots(dir->guard, TorDirectory::GUARDS, c.guard[0], c.guardTotal, c.guardW) ||
            !mergeSlots(dir->middle, TorDirectory::MIDDLES, c.middle[0], c.middleTotal, c.middleW) ||
            !mergeSlots(dir->exit, TorDirectory::EXITS, c.exit[0], c.exitTotal, c.exitW)) {
            problem = "incomplete relay list";
        } else if (now + 86400 < c.validAfter || now - 86400 > c.validUntil) {
            // A day of slack, like Tor, also covers clocks set to local time.
            problem = "relay list is out of date (or this PC's clock is wrong)";
        } else if ((dir->signatures = verifyConsensus(now)) < TOR_AUTHORITY_QUORUM) {
            problem = "SIGNATURES NOT VALID, relay list rejected";
        }
        if (!problem) {
            if (c.keptFound) dir->guard[0] = c.kept;
            dir->validUntil = c.validUntil;
            dir->source = a.name;
            dir->ready = true;
            if (progress) progress(" ok, signatures verified\n");
            Serial::writeString("[tor] consensus loaded, valid authority signatures: ");
            Serial::writeChar(static_cast<char>('0' + dir->signatures));
            Serial::writeString("\n");
            return true;
        }
        if (progress) { progress(" "); progress(problem); progress("\n"); }
        Serial::writeString("[tor] consensus rejected: "); Serial::writeString(problem); Serial::writeString("\n");
    }
    return false;
}

static int findBytes(const uint8_t* hay, int len, int from, const char* needle) {
    int n = static_cast<int>(strlen(needle));
    for (int i = from; i + n <= len; i++) {
        int j = 0;
        while (j < n && hay[i + j] == static_cast<uint8_t>(needle[j])) j++;
        if (j == n) return i;
    }
    return -1;
}

static const uint32_t DOC = 24576; // room for one server descriptor

static void descriptorRequest(const TorRelay& relay, char req[96]) {
    static const char HEAD[] = "GET /tor/server/d/", TAIL[] = " HTTP/1.0\r\n\r\n";
    uint32_t r = sizeof(HEAD) - 1;
    memcpy(req, HEAD, r);
    bytes_to_hex_upper(relay.digest, 20, req + r);
    memcpy(req + r + 40, TAIL, sizeof(TAIL));
}

// Authenticate a descriptor and extract key and family from it.
static bool parseDescriptor(const uint8_t* doc, int len, const TorRelay& relay, uint8_t key[32], const TorRelay* path, bool* listed) {
    // The digest covers "router " through the "router-signature" line.
    int begin = findBytes(doc, len, 0, "\nrouter ");
    int end = findBytes(doc, len, begin < 0 ? 0 : begin, "\nrouter-signature\n");
    if (begin < 0 || end < 0) return false;
    begin += 1;
    end += 18;
    uint8_t digest[20];
    sha1(doc + begin, static_cast<uint32_t>(end - begin), digest);
    if (!crypto_equal(digest, relay.digest, 20)) {
        Serial::writeString("[tor] descriptor does not match consensus digest, rejected\n");
        return false;
    }
    int k = findBytes(doc, end, begin, "\nntor-onion-key ");
    if (k < 0) return false;
    k += 16;
    if (path && listed) {
        int f = findBytes(doc, end, begin, "\nfamily ");
        int stop = f < 0 ? -1 : findBytes(doc, end, f + 1, "\n");
        for (int i = 0; i < 3; i++) {
            char fp[41];
            bytes_to_hex_upper(path[i].id, 20, fp);
            fp[40] = '\0';
            listed[i] = f >= 0 && findBytes(doc, stop, f, fp) >= 0;
        }
    }
    int e = k;
    while (e < end && b64val(static_cast<char>(doc[e])) >= 0) e++;
    return base64_decode(reinterpret_cast<const char*>(doc + k), e - k, key, 32) == 32;
}

// Some of the directory servers are slow or gone. So the next one is asked before the last
// one has answered, each by a task of its own; the first good answer counts.
struct KeyRace {
    int users;                  // the one who asks, and each task
    int running, unreachable, reached;
    bool ok, over, wantFamily, listed[3];
    uint8_t key[32];
    TorRelay relay, path[3];
};
static void leaveRace(KeyRace* r) { if (!--r->users) kfree(r); }
struct KeyAsk { KeyRace* race; const TorAuthority* from; };
static void askForKey(void* arg) {
    KeyAsk* a = static_cast<KeyAsk*>(arg);
    KeyRace* r = a->race;
    char req[96];
    descriptorRequest(r->relay, req);
    uint8_t* doc = static_cast<uint8_t*>(kmalloc(DOC));
    TcpConn* c = doc ? openAndRequest(*a->from, req) : nullptr;
    if (!c) r->unreachable++;
    else {
        r->reached++;
        uint8_t key[32];
        bool listed[3] = {};
        const uint32_t len = r->over ? 0 : c->read(doc, DOC, 8000);
        c->close();
        if (!r->over && parseDescriptor(doc, static_cast<int>(len), r->relay, key, r->wantFamily ? r->path : nullptr, listed)) {
            memcpy(r->key, key, 32);
            memcpy(r->listed, listed, sizeof(listed));
            r->ok = r->over = true;
        }
    }
    kfree(doc);
    kfree(a);
    r->running--;
    leaveRace(r);
}
bool torFetchNtorKey(const TorRelay& relay, uint8_t key[32], bool* offline, const TorRelay* path, bool* listed) {
    if (offline) *offline = false;
    KeyRace* r = static_cast<KeyRace*>(kmalloc(sizeof(KeyRace)));
    if (!r) return false;
    memset(static_cast<void*>(r), 0, sizeof(*r));
    r->users = 1;
    r->relay = relay;
    r->wantFamily = path && listed;
    if (r->wantFamily) for (int i = 0; i < 3; i++) r->path[i] = path[i];
    const uint32_t first = rand32() % AUTHORITY_COUNT;
    uint32_t asked = 0, lastMs = 0;
    while (!r->ok && !interruptRequested()) {
        if (!r->reached && r->unreachable >= 3) { if (offline) *offline = true; break; } // our own network is down
        if (asked < AUTHORITY_COUNT && r->running < 4 && (!r->running || timerMillis() - lastMs > 1200)) {
            KeyAsk* a = static_cast<KeyAsk*>(kmalloc(sizeof(KeyAsk)));
            if (!a) break;
            *a = {r, &AUTHORITIES[(first + asked) % AUTHORITY_COUNT]};
            r->users++; r->running++; asked++;
            lastMs = timerMillis();
            if (!taskStart(askForKey, a, "tor-key")) { kfree(a); r->users--; r->running--; break; }
        }
        if (asked == AUTHORITY_COUNT && !r->running) break;
        cpuRelax();
    }
    const bool ok = r->ok;
    if (ok) { memcpy(key, r->key, 32); if (r->wantFamily) memcpy(listed, r->listed, sizeof(r->listed)); }
    r->over = true;
    leaveRace(r);
    return ok;
}

bool torFetchNtorKeyVia(TorCircuit& circuit, const TorRelay& relay, uint8_t key[32], const TorRelay* path, bool* listed) {
    char req[96];
    descriptorRequest(relay, req);
    TorStream* s = circuit.beginDir();
    uint8_t* doc = static_cast<uint8_t*>(kmalloc(DOC));
    bool ok = false;
    if (s && doc && s->waitOpen(6000) && s->send(reinterpret_cast<const uint8_t*>(req), static_cast<uint32_t>(strlen(req))))
        ok = parseDescriptor(doc, static_cast<int>(s->read(doc, DOC, 6000)), relay, key, path, listed);
    if (s) s->close();
    kfree(doc);
    return ok;
}

bool torRelaysConflict(const TorRelay& a, const TorRelay& b) {
    return (a.ip >> 16) == (b.ip >> 16) || crypto_equal(a.id, b.id, 20);
}
