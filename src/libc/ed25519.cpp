#include <ed25519.hpp>
#include <heap.hpp>
#include <pubkey.hpp>
#include <string.hpp>

// ---------------------------------------------------------------------------
// SHA-3 (FIPS 202)
// ---------------------------------------------------------------------------
static uint64_t rol(uint64_t x, int n) { return n ? x << n | x >> (64 - n) : x; }
static void keccak(uint64_t* a) {
    uint8_t lfsr = 1;
    for (int round = 0; round < 24; round++) {
        uint64_t c[5], b[25];
        for (int x = 0; x < 5; x++) c[x] = a[x] ^ a[x + 5] ^ a[x + 10] ^ a[x + 15] ^ a[x + 20];
        for (int i = 0; i < 25; i++) a[i] ^= c[(i + 4) % 5] ^ rol(c[(i + 1) % 5], 1);
        // Rotate every lane and move it to its new place.
        b[0] = a[0];
        for (int t = 0, x = 1, y = 0; t < 24; t++) {
            int to = (2 * x + 3 * y) % 5;
            b[y + 5 * to] = rol(a[x + 5 * y], (t + 1) * (t + 2) / 2 % 64);
            x = y; y = to;
        }
        for (int i = 0; i < 25; i++) { int row = i / 5 * 5; a[i] = b[i] ^ (~b[row + (i + 1) % 5] & b[row + (i + 2) % 5]); }
        for (int j = 0; j < 7; j++) { // the round constant, from its defining shift register
            if (lfsr & 1) a[0] ^= 1ULL << ((1 << j) - 1);
            lfsr = static_cast<uint8_t>(lfsr << 1 ^ (lfsr & 0x80 ? 0x71 : 0));
        }
    }
}
void sha3_init(Sha3Ctx* c, uint32_t rate) { memset(c, 0, sizeof(*c)); c->rate = rate; }
void sha3_update(Sha3Ctx* c, const void* data, uint32_t len) {
    const uint8_t* d = static_cast<const uint8_t*>(data);
    while (len--) {
        c->st[c->at / 8] ^= static_cast<uint64_t>(*d++) << 8 * (c->at % 8);
        if (++c->at == c->rate) { keccak(c->st); c->at = 0; }
    }
}
void sha3_final(Sha3Ctx* c, uint8_t* out, uint32_t len, uint8_t pad) {
    c->st[c->at / 8] ^= static_cast<uint64_t>(pad) << 8 * (c->at % 8);
    c->st[c->rate / 8 - 1] ^= 1ULL << 63;
    for (uint32_t i = 0; i < len; i++) {
        if (i % c->rate == 0) keccak(c->st);
        out[i] = static_cast<uint8_t>(c->st[i % c->rate / 8] >> 8 * (i % 8));
    }
}
void sha3_256(const void* data, uint32_t len, uint8_t out[32]) { Sha3Ctx c; sha3_init(&c); sha3_update(&c, data, len); sha3_final(&c, out, 32); }
void shake256(const void* data, uint32_t len, uint8_t* out, uint32_t outLen) { Sha3Ctx c; sha3_init(&c); sha3_update(&c, data, len); sha3_final(&c, out, outLen, 0x1F); }

// ---------------------------------------------------------------------------
// Numbers modulo p = 2^255 - 19, eight words, little-endian; kept below 2^256
// and only reduced fully when written out.
// ---------------------------------------------------------------------------
namespace {
struct Fe { uint32_t v[8]; };
struct EdPoint { Fe x, y, z, t; };  // extended coordinates: x*y = z*t
}
static void carry38(Fe& r, uint64_t top) { // top * 2^256 = top * 38
    uint64_t c = top * 38;
    for (int round = 0; round < 2; round++) {
        for (int i = 0; i < 8; i++) { c += r.v[i]; r.v[i] = static_cast<uint32_t>(c); c >>= 32; }
        c *= 38;
    }
}
static Fe feAdd(const Fe& a, const Fe& b) {
    Fe r;
    uint64_t c = 0;
    for (int i = 0; i < 8; i++) { c += static_cast<uint64_t>(a.v[i]) + b.v[i]; r.v[i] = static_cast<uint32_t>(c); c >>= 32; }
    carry38(r, c);
    return r;
}
static Fe feSub(const Fe& a, const Fe& b) {
    Fe r;
    int64_t c = 0;
    for (int i = 0; i < 8; i++) { c += static_cast<int64_t>(a.v[i]) - b.v[i]; r.v[i] = static_cast<uint32_t>(c); c >>= 32; }
    while (c) { // it wrapped: 2^256 too much is 38 too much
        c = -38;
        for (int i = 0; i < 8; i++) { c += r.v[i]; r.v[i] = static_cast<uint32_t>(c); c >>= 32; }
    }
    return r;
}
static Fe feMul(const Fe& a, const Fe& b) {
    uint32_t w[16] = {};
    for (int i = 0; i < 8; i++) {
        uint64_t c = 0;
        for (int j = 0; j < 8; j++) { c += static_cast<uint64_t>(a.v[i]) * b.v[j] + w[i + j]; w[i + j] = static_cast<uint32_t>(c); c >>= 32; }
        w[i + 8] = static_cast<uint32_t>(c);
    }
    Fe r;
    uint64_t c = 0;
    for (int i = 0; i < 8; i++) { c += static_cast<uint64_t>(w[i + 8]) * 38 + w[i]; r.v[i] = static_cast<uint32_t>(c); c >>= 32; }
    carry38(r, c);
    return r;
}
static void feBytes(const Fe& a, uint8_t out[32]) {
    Fe r = a;
    for (int round = 0; round < 3; round++) { // take p away while possible: add 19 and see whether bit 255 appears
        Fe t;
        uint64_t c = 19;
        for (int i = 0; i < 8; i++) { c += r.v[i]; t.v[i] = static_cast<uint32_t>(c); c >>= 32; }
        if (!c && !(t.v[7] >> 31)) break;
        t.v[7] = static_cast<uint32_t>(t.v[7] - 0x80000000u);
        r = t;
    }
    for (int i = 0; i < 32; i++) out[i] = static_cast<uint8_t>(r.v[i / 4] >> 8 * (i % 4));
}
static Fe feLoad(const uint8_t in[32]) {
    Fe r = {};
    for (int i = 0; i < 32; i++) r.v[i / 4] |= static_cast<uint32_t>(in[i]) << 8 * (i % 4);
    r.v[7] &= 0x7FFFFFFF;
    return r;
}
static const Fe ZERO = {{0}}, ONE = {{1}};
static bool feSame(const Fe& a, const Fe& b) { uint8_t x[32], y[32]; feBytes(a, x); feBytes(b, y); return memcmp(x, y, 32) == 0; }
// a^(2^255 - low): all exponents used here have this shape, low at most 2^31.
static Fe fePower(const Fe& a, uint32_t low, int bits) { // exponent 2^bits - low
    Fe r = ONE;
    for (int i = bits - 1; i >= 0; i--) {
        r = feMul(r, r);
        uint32_t minus = low - 1;       // 2^bits - low = (2^bits - 1) - (low - 1)
        if (i >= 32 || !(minus >> i & 1)) r = feMul(r, a);
    }
    return r;
}
static Fe feInvert(const Fe& a) { return fePower(a, 21, 255); }

static const Fe D = {{0x135978A3, 0x75EB4DCA, 0x4141D8AB, 0x00700A4D, 0x7779E898, 0x8CC74079, 0x2B6FFE73, 0x52036CEE}};
static const Fe ROOT = {{0x4A0EA0B0, 0xC4EE1B27, 0xAD2FE478, 0x2F431806, 0x3DFBD7A7, 0x2B4D0099, 0x4FC1DF0B, 0x2B832480}}; // of -1
static const uint8_t BASE[32] = {0x58, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66, 0x66};

static EdPoint edAdd(const EdPoint& p, const EdPoint& q) { // complete: also doubles
    Fe a = feMul(feSub(p.y, p.x), feSub(q.y, q.x)), b = feMul(feAdd(p.y, p.x), feAdd(q.y, q.x));
    Fe c = feMul(feMul(p.t, q.t), feAdd(D, D)), d = feMul(p.z, q.z);
    d = feAdd(d, d);
    Fe e = feSub(b, a), f = feSub(d, c), g = feAdd(d, c), h = feAdd(b, a);
    return {feMul(e, f), feMul(g, h), feMul(f, g), feMul(e, h)};
}
static bool edLoad(const uint8_t in[32], EdPoint& p) { // x from y: x^2 = (y^2 - 1) / (d y^2 + 1)
    Fe y = feLoad(in), yy = feMul(y, y), u = feSub(yy, ONE), v = feAdd(feMul(D, yy), ONE);
    Fe v3 = feMul(feMul(v, v), v), v7 = feMul(feMul(v3, v3), v);
    Fe x = feMul(feMul(u, v3), fePower(feMul(u, v7), 3, 252)), check = feMul(v, feMul(x, x));
    if (!feSame(check, u)) { if (!feSame(check, feSub(ZERO, u))) return false; x = feMul(x, ROOT); }
    uint8_t b[32];
    feBytes(x, b);
    if ((b[0] & 1) != in[31] >> 7) x = feSub(ZERO, x);
    p = {x, y, ONE, feMul(x, y)};
    return true;
}
static EdPoint edTimes(const uint8_t* scalar, int bytes, const EdPoint& p) {
    EdPoint r = {ZERO, ONE, ONE, ZERO};
    for (int i = bytes * 8 - 1; i >= 0; i--) {
        r = edAdd(r, r);
        if (scalar[i / 8] >> (i % 8) & 1) r = edAdd(r, p);
    }
    return r;
}
static void edBytes(const EdPoint& p, uint8_t out[32]) {
    Fe z = feInvert(p.z);
    uint8_t x[32];
    feBytes(feMul(p.x, z), x);
    feBytes(feMul(p.y, z), out);
    out[31] = static_cast<uint8_t>(out[31] | (x[0] & 1) << 7);
}
bool ed25519_multiply(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]) {
    EdPoint p;
    if (!edLoad(point, p)) return false;
    edBytes(edTimes(scalar, 32, p), out);
    return true;
}
bool ed25519_verify(const uint8_t key[32], const uint8_t* msg, uint32_t len, const uint8_t sig[64]) {
    static const uint8_t ORDER[32] = {0xED, 0xD3, 0xF5, 0x5C, 0x1A, 0x63, 0x12, 0x58, 0xD6, 0x9C, 0xF7, 0xA2, 0xDE, 0xF9, 0xDE, 0x14, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x10};
    for (int i = 31;; i--) { if (i < 0 || sig[32 + i] > ORDER[i]) return false; if (sig[32 + i] < ORDER[i]) break; } // only one form of a signature
    EdPoint a, b;
    if (!edLoad(key, a) || !edLoad(BASE, b)) return false;
    a.x = feSub(ZERO, a.x);
    a.t = feSub(ZERO, a.t);
    uint8_t* all = static_cast<uint8_t*>(kmallocAny(len + 64));
    if (!all) return false;
    memcpy(all, sig, 32);
    memcpy(all + 32, key, 32);
    memcpy(all + 64, msg, len);
    uint8_t h[64], r[32];
    hash_digest(HASH_SHA512, all, len + 64, h);
    kfree(all);
    // S*B - h*A has to be R. h need not be reduced: it only costs time.
    edBytes(edAdd(edTimes(sig + 32, 32, b), edTimes(h, 64, a)), r);
    return memcmp(r, sig, 32) == 0;
}
