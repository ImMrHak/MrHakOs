#include <aead.hpp>
#include <string.hpp>

// ---------------------------------------------------------------------------
// Hashing
// ---------------------------------------------------------------------------
uint32_t hash_size(HashAlg alg) { return alg == HASH_SHA384 ? 48 : alg == HASH_MD5SHA1 ? 36 : 32; }

void hash_init(HashCtx* c, HashAlg alg) {
    c->alg = alg;
    if (alg == HASH_MD5SHA1) { md5_init(&c->old.md5); sha1_init(&c->old.sha1); return; }
    if (alg == HASH_SHA384) sha384_init(c->s512.state), c->s512.length = 0;
    else sha256_init(&c->s256);
}

void hash_update(HashCtx* c, const uint8_t* data, uint32_t len) {
    if (c->alg == HASH_MD5SHA1) { md5_update(&c->old.md5, data, len); sha1_update(&c->old.sha1, data, len); return; }
    if (c->alg != HASH_SHA384) { sha256_update(&c->s256, data, len); return; }
    Sha512Ctx& s = c->s512;
    uint32_t have = static_cast<uint32_t>(s.length) & 127;
    s.length += len;
    while (len) {
        if (have == 0 && len >= 128) { sha512_block(s.state, data); data += 128; len -= 128; continue; }
        uint32_t n = 128 - have < len ? 128 - have : len;
        memcpy(s.buffer + have, data, n);
        have += n; data += n; len -= n;
        if (have == 128) { sha512_block(s.state, s.buffer); have = 0; }
    }
}

uint32_t hash_final(HashCtx* c, uint8_t out[48]) {
    if (c->alg == HASH_MD5SHA1) { md5_final(&c->old.md5, out); sha1_final(&c->old.sha1, out + 16); return 36; }
    if (c->alg != HASH_SHA384) { sha256_final(&c->s256, out); return 32; }
    Sha512Ctx& s = c->s512;
    uint64_t bits = s.length * 8;
    uint32_t have = static_cast<uint32_t>(s.length) & 127;
    s.buffer[have++] = 0x80;
    if (have > 112) { memset(s.buffer + have, 0, 128 - have); sha512_block(s.state, s.buffer); have = 0; }
    memset(s.buffer + have, 0, 128 - have);
    for (int i = 0; i < 8; i++) s.buffer[127 - i] = static_cast<uint8_t>(bits >> (8 * i));
    sha512_block(s.state, s.buffer);
    for (int i = 0; i < 48; i++) out[i] = static_cast<uint8_t>(s.state[i / 8] >> (56 - 8 * (i % 8)));
    return 48;
}

void hmac_parts(HashAlg alg, const uint8_t* key, uint32_t keyLen, const Part* parts, int count, uint8_t out[48]) {
    uint32_t block = alg == HASH_SHA384 ? 128 : 64, h = hash_size(alg);
    uint8_t pad[128] = {}, inner[48];
    HashCtx c;
    if (keyLen > block) { hash_init(&c, alg); hash_update(&c, key, keyLen); hash_final(&c, pad); }
    else if (keyLen) memcpy(pad, key, keyLen);
    for (uint32_t i = 0; i < block; i++) pad[i] ^= 0x36;
    hash_init(&c, alg);
    hash_update(&c, pad, block);
    for (int i = 0; i < count; i++) if (parts[i].len) hash_update(&c, parts[i].data, parts[i].len);
    hash_final(&c, inner);
    for (uint32_t i = 0; i < block; i++) pad[i] ^= 0x36 ^ 0x5c;
    hash_init(&c, alg);
    hash_update(&c, pad, block);
    hash_update(&c, inner, h);
    hash_final(&c, out);
}

void hkdf_expand(HashAlg alg, const uint8_t* prk, const uint8_t* info, uint32_t infoLen, uint8_t* out, uint32_t outLen) {
    uint8_t t[48], counter = 1;
    uint32_t h = hash_size(alg), have = 0;
    for (uint32_t off = 0; off < outLen; counter++) {
        Part p[3] = {{t, have}, {info, infoLen}, {&counter, 1}};
        hmac_parts(alg, prk, h, p, 3, t);
        have = h;
        uint32_t n = outLen - off < h ? outLen - off : h;
        memcpy(out + off, t, n);
        off += n;
    }
}

// ---------------------------------------------------------------------------
// TLS 1.0-1.2: HMAC with SHA-1 or MD5, CBC, and the old key derivation
// ---------------------------------------------------------------------------
uint32_t mac_size(MacAlg alg) { return alg == MAC_SHA1 ? 20 : alg == MAC_SHA256 ? 32 : 48; }
static void hmacOld(bool md5, const uint8_t* key, uint32_t keyLen, const Part* parts, int count, uint8_t* out) {
    uint8_t pad[64] = {};
    HashCtx c; // both digests run; only one is used
    uint8_t both[48];
    uint32_t at = md5 ? 0 : 16, h = md5 ? 16 : 20;
    if (keyLen > 64) { hash_init(&c, HASH_MD5SHA1); hash_update(&c, key, keyLen); hash_final(&c, both); memcpy(pad, both + at, h); }
    else if (keyLen) memcpy(pad, key, keyLen);
    for (uint8_t& b : pad) b ^= 0x36;
    hash_init(&c, HASH_MD5SHA1);
    hash_update(&c, pad, 64);
    for (int i = 0; i < count; i++) if (parts[i].len) hash_update(&c, parts[i].data, parts[i].len);
    hash_final(&c, both);
    uint8_t inner[20];
    memcpy(inner, both + at, h);
    for (uint8_t& b : pad) b ^= 0x36 ^ 0x5c;
    hash_init(&c, HASH_MD5SHA1);
    hash_update(&c, pad, 64);
    hash_update(&c, inner, h);
    hash_final(&c, both);
    memcpy(out, both + at, h);
}
void mac_parts(MacAlg alg, const uint8_t* key, const Part* parts, int count, uint8_t out[48]) {
    if (alg == MAC_SHA1) hmacOld(false, key, 20, parts, count, out);
    else hmac_parts(alg == MAC_SHA256 ? HASH_SHA256 : HASH_SHA384, key, mac_size(alg), parts, count, out);
}
void cbc_init(CbcKey* k, MacAlg mac, const uint8_t* key, uint32_t keyLen, const uint8_t* macKey) {
    k->mac = mac;
    k->rounds = aes_expand_key(key, keyLen, k->roundKey);
    memcpy(k->macKey, macKey, mac_size(mac));
}
void cbc_encrypt(const CbcKey* k, uint8_t iv[16], uint8_t* d, uint32_t len) {
    for (; len >= 16; d += 16, len -= 16) {
        for (int i = 0; i < 16; i++) iv[i] ^= d[i];
        aes_encrypt_block(k->roundKey, k->rounds, iv, iv);
        memcpy(d, iv, 16);
    }
}
void cbc_decrypt(const CbcKey* k, uint8_t iv[16], const uint8_t* in, uint8_t* out, uint32_t len) {
    for (; len >= 16; in += 16, out += 16, len -= 16) {
        uint8_t next[16];
        memcpy(next, in, 16);
        aes_decrypt_block(k->roundKey, k->rounds, in, out);
        for (int i = 0; i < 16; i++) out[i] ^= iv[i];
        memcpy(iv, next, 16);
    }
}

// P_hash of RFC 2246 for one of the two old digests, XORed into out.
static void oldExpand(bool md5, const uint8_t* secret, uint32_t secretLen, const Part seed[3], uint8_t* out, uint32_t outLen) {
    uint8_t a[20], block[20];
    uint32_t h = md5 ? 16 : 20;
    hmacOld(md5, secret, secretLen, seed, 3, a);
    for (uint32_t off = 0; off < outLen; off += h) {
        Part p[4] = {{a, h}, seed[0], seed[1], seed[2]};
        hmacOld(md5, secret, secretLen, p, 4, block);
        for (uint32_t i = 0; i < h && off + i < outLen; i++) out[off + i] ^= block[i];
        Part next = {a, h};
        hmacOld(md5, secret, secretLen, &next, 1, block);
        memcpy(a, block, h);
    }
}

void tls12_prf(HashAlg alg, const uint8_t* secret, uint32_t secretLen, const char* label,
               Part seed1, Part seed2, uint8_t* out, uint32_t outLen) {
    if (alg == HASH_MD5SHA1) { // TLS 1.0/1.1: each digest gets one half of the secret
        Part seed[3] = {{reinterpret_cast<const uint8_t*>(label), static_cast<uint32_t>(strlen(label))}, seed1, seed2};
        uint32_t half = (secretLen + 1) / 2;
        memset(out, 0, outLen);
        oldExpand(true, secret, half, seed, out, outLen);
        oldExpand(false, secret + secretLen - half, half, seed, out, outLen);
        return;
    }
    uint8_t a[48], block[48];
    uint32_t h = hash_size(alg);
    Part l = {reinterpret_cast<const uint8_t*>(label), static_cast<uint32_t>(strlen(label))};
    Part first[3] = {l, seed1, seed2};
    hmac_parts(alg, secret, secretLen, first, 3, a);
    for (uint32_t off = 0; off < outLen;) {
        Part p[4] = {{a, h}, l, seed1, seed2};
        hmac_parts(alg, secret, secretLen, p, 4, block);
        uint32_t n = outLen - off < h ? outLen - off : h;
        memcpy(out + off, block, n);
        off += n;
        Part next = {a, h};
        uint8_t b[48];
        hmac_parts(alg, secret, secretLen, &next, 1, b);
        memcpy(a, b, h);
    }
}

// ---------------------------------------------------------------------------
// AES-GCM
// ---------------------------------------------------------------------------
static uint64_t load64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v = (v << 8) | p[i];
    return v;
}
static void store64(uint8_t* p, uint64_t v) { for (int i = 7; i >= 0; i--) { p[i] = static_cast<uint8_t>(v); v >>= 8; } }

// Z = Z * H, four bits at a time.
static void ghashMul(const AeadKey* k, uint64_t z[2]) {
    static const uint16_t REDUCE[16] = {
        0x0000,0x1c20,0x3840,0x2460,0x7080,0x6ca0,0x48c0,0x54e0,
        0xe100,0xfd20,0xd940,0xc560,0x9180,0x8da0,0xa9c0,0xb5e0
    };
    uint64_t hi = 0, lo = 0;
    for (int i = 0; i < 32; i++) {
        uint32_t nibble = static_cast<uint32_t>((i < 16 ? z[1] >> (4 * i) : z[0] >> (4 * (i - 16))) & 15);
        if (i) {
            uint32_t drop = static_cast<uint32_t>(lo & 15);
            lo = (lo >> 4) | (hi << 60);
            hi = (hi >> 4) ^ (static_cast<uint64_t>(REDUCE[drop]) << 48);
        }
        hi ^= k->ghash[nibble][0];
        lo ^= k->ghash[nibble][1];
    }
    z[0] = hi; z[1] = lo;
}

static void ghashData(const AeadKey* k, uint64_t z[2], const uint8_t* d, uint32_t len) {
    while (len) {
        uint8_t b[16] = {};
        uint32_t n = len < 16 ? len : 16;
        for (uint32_t i = 0; i < n; i++) b[i] = d[i];
        z[0] ^= load64(b); z[1] ^= load64(b + 8);
        ghashMul(k, z);
        d += n; len -= n;
    }
}

static void gcmTag(const AeadKey* k, const uint8_t nonce[12], const uint8_t* aad, uint32_t aadLen,
                   const uint8_t* ct, uint32_t len, uint8_t tag[16]) {
    uint64_t z[2] = {0, 0};
    ghashData(k, z, aad, aadLen);
    ghashData(k, z, ct, len);
    z[0] ^= static_cast<uint64_t>(aadLen) * 8;
    z[1] ^= static_cast<uint64_t>(len) * 8;
    ghashMul(k, z);
    uint8_t j[16] = {}, e[16];
    memcpy(j, nonce, 12);
    j[15] = 1;
    aes_encrypt_block(k->roundKey, k->rounds, j, e);
    store64(tag, z[0]); store64(tag + 8, z[1]);
    for (int i = 0; i < 16; i++) tag[i] ^= e[i];
}

static void gcmCrypt(const AeadKey* k, const uint8_t nonce[12], const uint8_t* in, uint32_t len, uint8_t* out) {
    uint8_t ctr[16], ks[16];
    memcpy(ctr, nonce, 12);
    for (uint32_t block = 2, off = 0; off < len; block++) {
        for (int i = 0; i < 4; i++) ctr[12 + i] = static_cast<uint8_t>(block >> (24 - 8 * i));
        aes_encrypt_block(k->roundKey, k->rounds, ctr, ks);
        for (int i = 0; i < 16 && off < len; i++, off++) out[off] = in[off] ^ ks[i];
    }
}

// ---------------------------------------------------------------------------
// ChaCha20-Poly1305 (RFC 8439)
// ---------------------------------------------------------------------------
static uint32_t le32(const uint8_t* p) {
    return p[0] | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
static void putLe32(uint8_t* p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = static_cast<uint8_t>(v >> (8 * i)); }
static uint32_t rotl(uint32_t v, int n) { return (v << n) | (v >> (32 - n)); }

static void chachaBlock(const uint32_t key[8], uint32_t counter, const uint8_t nonce[12], uint8_t out[64]) {
    uint32_t s[16] = {0x61707865u, 0x3320646eu, 0x79622d32u, 0x6b206574u};
    for (int i = 0; i < 8; i++) s[4 + i] = key[i];
    s[12] = counter;
    for (int i = 0; i < 3; i++) s[13 + i] = le32(nonce + 4 * i);
    uint32_t x[16];
    for (int i = 0; i < 16; i++) x[i] = s[i];
    static const uint8_t Q[8][4] = {{0,4,8,12},{1,5,9,13},{2,6,10,14},{3,7,11,15},{0,5,10,15},{1,6,11,12},{2,7,8,13},{3,4,9,14}};
    for (int r = 0; r < 10; r++) {
        for (int q = 0; q < 8; q++) {
            uint32_t &a = x[Q[q][0]], &b = x[Q[q][1]], &c = x[Q[q][2]], &d = x[Q[q][3]];
            a += b; d = rotl(d ^ a, 16);
            c += d; b = rotl(b ^ c, 12);
            a += b; d = rotl(d ^ a, 8);
            c += d; b = rotl(b ^ c, 7);
        }
    }
    for (int i = 0; i < 16; i++) putLe32(out + 4 * i, x[i] + s[i]);
}

static void chachaCrypt(const AeadKey* k, const uint8_t nonce[12], const uint8_t* in, uint32_t len, uint8_t* out) {
    uint8_t ks[64];
    for (uint32_t block = 1, off = 0; off < len; block++) {
        chachaBlock(k->chacha, block, nonce, ks);
        for (int i = 0; i < 64 && off < len; i++, off++) out[off] = in[off] ^ ks[i];
    }
}

// Poly1305 with 26-bit limbs.
struct Poly {
    uint32_t r[5], h[5];
};
static void polyBlock(Poly& p, const uint8_t b[16]) { // always full blocks here
    uint32_t* h = p.h; const uint32_t* r = p.r;
    h[0] += le32(b) & 0x3ffffff;
    h[1] += (le32(b + 3) >> 2) & 0x3ffffff;
    h[2] += (le32(b + 6) >> 4) & 0x3ffffff;
    h[3] += (le32(b + 9) >> 6) & 0x3ffffff;
    h[4] += (le32(b + 12) >> 8) | (1u << 24);
    uint64_t d[5];
    for (int i = 0; i < 5; i++) {
        d[i] = 0;
        for (int j = 0; j < 5; j++) {
            uint32_t m = i >= j ? r[i - j] : r[5 + i - j] * 5;
            d[i] += static_cast<uint64_t>(h[j]) * m;
        }
    }
    uint64_t c = 0;
    for (int i = 0; i < 5; i++) { d[i] += c; h[i] = static_cast<uint32_t>(d[i]) & 0x3ffffff; c = d[i] >> 26; }
    c = c * 5 + h[0];
    h[0] = static_cast<uint32_t>(c) & 0x3ffffff;
    h[1] += static_cast<uint32_t>(c >> 26);
}
static void polyData(Poly& p, const uint8_t* d, uint32_t len) { // zero-padded to 16
    while (len) {
        uint8_t b[16] = {};
        uint32_t n = len < 16 ? len : 16;
        for (uint32_t i = 0; i < n; i++) b[i] = d[i];
        polyBlock(p, b);
        d += n; len -= n;
    }
}
static void polyTag(const AeadKey* k, const uint8_t nonce[12], const uint8_t* aad, uint32_t aadLen,
                    const uint8_t* ct, uint32_t len, uint8_t tag[16]) {
    uint8_t key[64];
    chachaBlock(k->chacha, 0, nonce, key);
    Poly p = {};
    p.r[0] = le32(key) & 0x3ffffff;
    p.r[1] = (le32(key + 3) >> 2) & 0x3ffff03;
    p.r[2] = (le32(key + 6) >> 4) & 0x3ffc0ff;
    p.r[3] = (le32(key + 9) >> 6) & 0x3f03fff;
    p.r[4] = (le32(key + 12) >> 8) & 0x00fffff;
    polyData(p, aad, aadLen);
    polyData(p, ct, len);
    uint8_t l[16] = {};
    putLe32(l, aadLen); putLe32(l + 8, len);
    polyBlock(p, l);

    uint32_t* h = p.h;
    uint32_t c = 0;
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < 5; i++) { h[i] += c; c = h[i] >> 26; h[i] &= 0x3ffffff; }
        c *= 5;
    }
    h[0] += c;
    // Subtract p = 2^130 - 5 if h >= p, without branching on the value.
    uint32_t g[5];
    c = 5;
    for (int i = 0; i < 5; i++) { g[i] = h[i] + c; c = g[i] >> 26; g[i] &= 0x3ffffff; }
    uint32_t mask = 0u - c;
    for (int i = 0; i < 5; i++) h[i] = (h[i] & ~mask) | (g[i] & mask);
    uint32_t w[4] = {h[0] | (h[1] << 26), (h[1] >> 6) | (h[2] << 20), (h[2] >> 12) | (h[3] << 14), (h[3] >> 18) | (h[4] << 8)};
    uint64_t f = 0;
    for (int i = 0; i < 4; i++) { f += static_cast<uint64_t>(w[i]) + le32(key + 16 + 4 * i); putLe32(tag + 4 * i, static_cast<uint32_t>(f)); f >>= 32; }
}

// ---------------------------------------------------------------------------
// Common interface
// ---------------------------------------------------------------------------
uint32_t aead_key_size(AeadAlg alg) { return alg == AEAD_AES128_GCM ? 16 : 32; }

void aead_init(AeadKey* k, AeadAlg alg, const uint8_t* key) {
    k->alg = alg;
    if (alg == AEAD_CHACHA20_POLY1305) {
        for (int i = 0; i < 8; i++) k->chacha[i] = le32(key + 4 * i);
        return;
    }
    k->rounds = aes_expand_key(key, aead_key_size(alg), k->roundKey);
    uint8_t h[16] = {};
    aes_encrypt_block(k->roundKey, k->rounds, h, h);
    // ghash[8] = H; halving gives H*x, the rest are sums.
    uint64_t hi = load64(h), lo = load64(h + 8);
    k->ghash[0][0] = k->ghash[0][1] = 0;
    for (int i = 8; i > 0; i >>= 1) {
        k->ghash[i][0] = hi; k->ghash[i][1] = lo;
        uint64_t carry = lo & 1;
        lo = (lo >> 1) | (hi << 63);
        hi = (hi >> 1) ^ (carry ? 0xe100000000000000ULL : 0);
    }
    for (int i = 2; i < 16; i <<= 1)
        for (int j = 1; j < i; j++)
            for (int w = 0; w < 2; w++) k->ghash[i + j][w] = k->ghash[i][w] ^ k->ghash[j][w];
}

static void makeTag(const AeadKey* k, const uint8_t nonce[12], const uint8_t* aad, uint32_t aadLen,
                    const uint8_t* ct, uint32_t len, uint8_t tag[16]) {
    (k->alg == AEAD_CHACHA20_POLY1305 ? polyTag : gcmTag)(k, nonce, aad, aadLen, ct, len, tag);
}

void aead_seal(const AeadKey* k, const uint8_t nonce[12], const uint8_t* aad, uint32_t aadLen,
               const uint8_t* in, uint32_t len, uint8_t* out, uint8_t tag[16]) {
    (k->alg == AEAD_CHACHA20_POLY1305 ? chachaCrypt : gcmCrypt)(k, nonce, in, len, out);
    makeTag(k, nonce, aad, aadLen, out, len, tag);
}

bool aead_open(const AeadKey* k, const uint8_t nonce[12], const uint8_t* aad, uint32_t aadLen,
               const uint8_t* in, uint32_t len, const uint8_t tag[16], uint8_t* out) {
    uint8_t expect[16];
    makeTag(k, nonce, aad, aadLen, in, len, expect);
    if (!crypto_equal(expect, tag, 16)) return false;
    (k->alg == AEAD_CHACHA20_POLY1305 ? chachaCrypt : gcmCrypt)(k, nonce, in, len, out);
    return true;
}
