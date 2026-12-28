#include <pubkey.hpp>
#include <crypto.hpp>

// ---------------------------------------------------------------------------
// RSA (Montgomery multiplication, 32-bit limbs, little-endian limb order)
// ---------------------------------------------------------------------------
static const uint32_t MAX_LIMBS = RSA_MAX_BYTES / 4;

static bool geq(const uint32_t* a, const uint32_t* b, uint32_t k) {
    for (uint32_t i = k; i-- > 0;) if (a[i] != b[i]) return a[i] > b[i];
    return true;
}
static uint32_t subtract(uint32_t* a, const uint32_t* b, uint32_t k) {
    uint64_t borrow = 0;
    for (uint32_t i = 0; i < k; i++) {
        uint64_t d = static_cast<uint64_t>(a[i]) - b[i] - borrow;
        a[i] = static_cast<uint32_t>(d);
        borrow = (d >> 32) & 1u;
    }
    return static_cast<uint32_t>(borrow);
}
static void montMul(uint32_t* r, const uint32_t* a, const uint32_t* b,
                    const uint32_t* n, uint32_t n0inv, uint32_t k) {
    uint32_t t[MAX_LIMBS + 2];
    for (uint32_t i = 0; i < k + 2; i++) t[i] = 0;
    for (uint32_t i = 0; i < k; i++) {
        uint64_t c = 0;
        for (uint32_t j = 0; j < k; j++) {
            c += static_cast<uint64_t>(a[j]) * b[i] + t[j];
            t[j] = static_cast<uint32_t>(c); c >>= 32;
        }
        c += t[k]; t[k] = static_cast<uint32_t>(c); t[k + 1] = static_cast<uint32_t>(c >> 32);
        uint32_t m = t[0] * n0inv;
        c = static_cast<uint64_t>(m) * n[0] + t[0];
        c >>= 32;
        for (uint32_t j = 1; j < k; j++) {
            c += static_cast<uint64_t>(m) * n[j] + t[j];
            t[j - 1] = static_cast<uint32_t>(c); c >>= 32;
        }
        c += t[k]; t[k - 1] = static_cast<uint32_t>(c);
        t[k] = t[k + 1] + static_cast<uint32_t>(c >> 32);
    }
    if (t[k] || geq(t, n, k)) subtract(t, n, k);
    for (uint32_t i = 0; i < k; i++) r[i] = t[i];
}
static void loadBig(uint32_t* out, const uint8_t* in, uint32_t len) {
    for (uint32_t i = 0; i < len / 4; i++) {
        const uint8_t* p = in + len - 4 * (i + 1);
        out[i] = (static_cast<uint32_t>(p[0]) << 24) | (static_cast<uint32_t>(p[1]) << 16) |
                 (static_cast<uint32_t>(p[2]) << 8) | p[3];
    }
}

static void storeBig(uint8_t* out, const uint32_t* x, uint32_t k) {
    for (uint32_t i = 0; i < k; i++) {
        uint8_t* p = out + 4 * (k - 1 - i);
        p[0] = static_cast<uint8_t>(x[i] >> 24); p[1] = static_cast<uint8_t>(x[i] >> 16);
        p[2] = static_cast<uint8_t>(x[i] >> 8);  p[3] = static_cast<uint8_t>(x[i]);
    }
}

// -n^-1 mod 2^32 for odd n, by Newton iteration.
static uint32_t negInverse(uint32_t n0) {
    uint32_t inv = 1;
    for (int i = 0; i < 5; i++) inv *= 2 - n0 * inv;
    return 0u - inv;
}
// R^2 mod n, R = 2^(32k): start from R mod n (= R - n, as the top bit of n is
// set) and double 32k times.
static void montRR(uint32_t* rr, const uint32_t* n, uint32_t k) {
    for (uint32_t i = 0; i < k; i++) rr[i] = 0;
    subtract(rr, n, k);
    for (uint32_t i = 0; i < 32 * k; i++) {
        uint32_t carry = 0;
        for (uint32_t j = 0; j < k; j++) { uint32_t c = rr[j] >> 31; rr[j] = (rr[j] << 1) | carry; carry = c; }
        if (carry || geq(rr, n, k)) subtract(rr, n, k);
    }
}

bool rsa_public(const uint8_t* nBytes, uint32_t nLen, uint32_t e, const uint8_t* sig, uint8_t* out) {
    if (nLen < 256 || nLen > RSA_MAX_BYTES || (nLen & 3) || !(nBytes[0] & 0x80) ||
        !(nBytes[nLen - 1] & 1) || e < 3 || !(e & 1)) return false;
    uint32_t k = nLen / 4;
    uint32_t n[MAX_LIMBS], s[MAX_LIMBS], rr[MAX_LIMBS], x[MAX_LIMBS];
    loadBig(n, nBytes, nLen);
    loadBig(s, sig, nLen);
    if (geq(s, n, k)) return false;
    uint32_t inv = negInverse(n[0]);
    montRR(rr, n, k);
    montMul(s, s, rr, n, inv, k);
    for (uint32_t i = 0; i < k; i++) x[i] = s[i];
    int bit = 31;
    while (!((e >> bit) & 1)) bit--;
    while (bit-- > 0) {
        montMul(x, x, x, n, inv, k);
        if ((e >> bit) & 1) montMul(x, x, s, n, inv, k);
    }
    uint32_t one[MAX_LIMBS];
    for (uint32_t i = 0; i < k; i++) one[i] = (i == 0);
    montMul(x, x, one, n, inv, k);
    storeBig(out, x, k);
    return true;
}

bool dh_power(const uint8_t* pBytes, uint32_t pLen, const uint8_t* base, uint32_t baseLen, const uint8_t e[32], uint8_t* out) {
    if (pLen < 256 || pLen > RSA_MAX_BYTES || (pLen & 3) || !(pBytes[0] & 0x80) || !(pBytes[pLen - 1] & 1) || baseLen > pLen) return false;
    uint32_t k = pLen / 4, p[MAX_LIMBS], b[MAX_LIMBS], rr[MAX_LIMBS], x[MAX_LIMBS], t[MAX_LIMBS];
    uint8_t full[RSA_MAX_BYTES];
    for (uint32_t i = 0; i < pLen; i++) full[i] = i < pLen - baseLen ? 0 : base[i - (pLen - baseLen)];
    loadBig(p, pBytes, pLen);
    loadBig(b, full, pLen);
    // Refuse 0, 1 and p-1, which would make the result predictable.
    uint32_t high = 0;
    for (uint32_t i = 1; i < k; i++) high |= b[i];
    if ((!high && b[0] < 2) || geq(b, p, k)) return false;
    for (uint32_t i = 0; i < k; i++) t[i] = p[i];
    t[0] -= 1;
    if (geq(b, t, k)) return false;
    uint32_t inv = negInverse(p[0]), one[MAX_LIMBS];
    montRR(rr, p, k);
    for (uint32_t i = 0; i < k; i++) one[i] = i == 0;
    montMul(b, b, rr, p, inv, k);
    montMul(x, one, rr, p, inv, k);
    for (int i = 0; i < 256; i++) { // both products every time, whatever the bit
        montMul(x, x, x, p, inv, k);
        montMul(t, x, b, p, inv, k);
        uint32_t take = 0u - ((e[i / 8] >> (7 - i % 8)) & 1u);
        for (uint32_t j = 0; j < k; j++) x[j] = (x[j] & ~take) | (t[j] & take);
    }
    montMul(x, x, one, p, inv, k);
    storeBig(out, x, k);
    return true;
}

bool rsa_encrypt(const PublicKey& k, const uint8_t* msg, uint32_t len, uint8_t* out) {
    uint8_t em[RSA_MAX_BYTES];
    if (k.type != KEY_RSA || k.len > sizeof(em) || len + 11 > k.len) return false;
    em[0] = 0; em[1] = 2;
    for (uint32_t i = 2; i < k.len - len - 1; i++) do rng_bytes(em + i, 1); while (!em[i]);
    em[k.len - len - 1] = 0;
    for (uint32_t i = 0; i < len; i++) em[k.len - len + i] = msg[i];
    return rsa_public(k.data, k.len, k.exponent, em, out);
}

// ---------------------------------------------------------------------------
// SHA-512 / SHA-384
// ---------------------------------------------------------------------------
static const uint64_t K512[80] = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
    0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
    0xd807aa98a3030242ULL, 0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
    0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
    0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
    0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL, 0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
    0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
    0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
    0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
    0xd192e819d6ef5218ULL, 0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
    0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
    0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
    0xca273eceea26619cULL, 0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
    0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
    0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
    0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL
};
static uint64_t rotr(uint64_t x, int n) { return (x >> n) | (x << (64 - n)); }

void sha512_block(uint64_t st[8], const uint8_t* p) {
    uint64_t w[80];
    for (int i = 0; i < 16; i++) {
        w[i] = 0;
        for (int j = 0; j < 8; j++) w[i] = (w[i] << 8) | p[8 * i + j];
    }
    for (int i = 16; i < 80; i++) {
        uint64_t s0 = rotr(w[i - 15], 1) ^ rotr(w[i - 15], 8) ^ (w[i - 15] >> 7);
        uint64_t s1 = rotr(w[i - 2], 19) ^ rotr(w[i - 2], 61) ^ (w[i - 2] >> 6);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint64_t v[8];
    for (int i = 0; i < 8; i++) v[i] = st[i];
    for (int i = 0; i < 80; i++) {
        uint64_t s1 = rotr(v[4], 14) ^ rotr(v[4], 18) ^ rotr(v[4], 41);
        uint64_t t1 = v[7] + s1 + ((v[4] & v[5]) ^ (~v[4] & v[6])) + K512[i] + w[i];
        uint64_t s0 = rotr(v[0], 28) ^ rotr(v[0], 34) ^ rotr(v[0], 39);
        uint64_t t2 = s0 + ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        for (int j = 7; j > 0; j--) v[j] = v[j - 1];
        v[4] += t1;
        v[0] = t1 + t2;
    }
    for (int i = 0; i < 8; i++) st[i] += v[i];
}

static void sha512Any(const uint64_t iv[8], const uint8_t* data, uint32_t len, uint8_t* out, uint32_t outLen) {
    uint64_t st[8];
    for (int i = 0; i < 8; i++) st[i] = iv[i];
    uint32_t off = 0;
    for (; len - off >= 128; off += 128) sha512_block(st, data + off);
    uint8_t last[256];
    uint32_t n = len - off, total = n < 112 ? 128 : 256;
    for (uint32_t i = 0; i < total; i++) last[i] = i < n ? data[off + i] : 0;
    last[n] = 0x80;
    uint64_t bits = static_cast<uint64_t>(len) * 8;
    for (int i = 0; i < 8; i++) { last[total - 1 - i] = static_cast<uint8_t>(bits); bits >>= 8; }
    sha512_block(st, last);
    if (total == 256) sha512_block(st, last + 128);
    for (uint32_t i = 0; i < outLen; i++) out[i] = static_cast<uint8_t>(st[i / 8] >> (56 - 8 * (i % 8)));
}

static const uint64_t IV384[8] = {0xcbbb9d5dc1059ed8ULL, 0x629a292a367cd507ULL, 0x9159015a3070dd17ULL, 0x152fecd8f70e5939ULL, 0x67332667ffc00b31ULL, 0x8eb44a8768581511ULL, 0xdb0c2e0d64f98fa7ULL, 0x47b5481dbefa4fa4ULL};
void sha384_init(uint64_t state[8]) { for (int i = 0; i < 8; i++) state[i] = IV384[i]; }

uint32_t hash_digest(HashAlg alg, const uint8_t* data, uint32_t len, uint8_t out[64]) {
    static const uint64_t IV512[8] = {0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL, 0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL, 0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL};
    if (alg == HASH_MD5SHA1) { Sha1Ctx c; sha1_init(&c); sha1_update(&c, data, len); sha1_final(&c, out); return 20; } // for ECDSA, which uses this half
    if (alg == HASH_SHA256) { sha256(data, len, out); return 32; }
    if (alg == HASH_SHA384) { sha512Any(IV384, data, len, out, 48); return 48; }
    sha512Any(IV512, data, len, out, 64);
    return 64;
}

// ---------------------------------------------------------------------------
// RSA signatures (RFC 8017)
// ---------------------------------------------------------------------------
static bool rsaOpen(const PublicKey& k, const uint8_t* sig, uint32_t sigLen, uint8_t* em) {
    return k.type == KEY_RSA && sigLen == k.len && rsa_public(k.data, k.len, k.exponent, sig, em);
}

bool rsa_pkcs1_verify(const PublicKey& k, HashAlg alg, const uint8_t* msg, uint32_t msgLen,
                      const uint8_t* sig, uint32_t sigLen) {
    // DigestInfo up to the digest itself; only two bytes differ between hashes.
    uint8_t info[19] = {0x30, 0, 0x30, 0x0d, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x02, 0, 0x05, 0x00, 0x04, 0};
    uint8_t em[RSA_MAX_BYTES], digest[64];
    if (!rsaOpen(k, sig, sigLen, em)) return false;
    uint32_t h = hash_digest(alg, msg, msgLen, digest);
    info[1] = static_cast<uint8_t>(17 + h);
    info[14] = alg == HASH_SHA256 ? 1 : (alg == HASH_SHA384 ? 2 : 3);
    info[18] = static_cast<uint8_t>(h);
    // Rebuild the only valid block and compare all of it.
    uint32_t pad = k.len - h - 19 - 1;
    uint8_t bad = em[0] | (em[1] ^ 1) | em[pad];
    for (uint32_t i = 2; i < pad; i++) bad |= em[i] ^ 0xff;
    for (uint32_t i = 0; i < 19; i++) bad |= em[pad + 1 + i] ^ info[i];
    for (uint32_t i = 0; i < h; i++) bad |= em[pad + 20 + i] ^ digest[i];
    return bad == 0;
}

bool rsa_legacy_verify(const PublicKey& k, const uint8_t digest[36], const uint8_t* sig, uint32_t sigLen) {
    uint8_t em[RSA_MAX_BYTES];
    if (!rsaOpen(k, sig, sigLen, em)) return false;
    uint32_t pad = k.len - 36 - 1;
    uint8_t bad = em[0] | (em[1] ^ 1) | em[pad];
    for (uint32_t i = 2; i < pad; i++) bad |= em[i] ^ 0xff;
    for (uint32_t i = 0; i < 36; i++) bad |= em[pad + 1 + i] ^ digest[i];
    return bad == 0;
}

// PSS with MGF1 on the same hash and a salt as long as the digest, the only
// form TLS 1.3 allows. The modulus length is a multiple of 32 bits with its top
// bit set (rsa_public checks), so the encoded block has exactly k.len bytes.
bool rsa_pss_verify(const PublicKey& k, HashAlg alg, const uint8_t* msg, uint32_t msgLen,
                    const uint8_t* sig, uint32_t sigLen) {
    uint8_t em[RSA_MAX_BYTES], buf[8 + 64 + 64], digest[64], mask[64];
    if (!rsaOpen(k, sig, sigLen, em)) return false;
    uint32_t h = hash_digest(alg, msg, msgLen, buf + 8);
    uint32_t db = k.len - h - 1;
    if (em[k.len - 1] != 0xbc || (em[0] & 0x80)) return false;
    uint8_t seed[68];
    for (uint32_t i = 0; i < h; i++) seed[i] = em[db + i];
    for (uint32_t i = 0, block = 0; i < db; i++) {
        if (i % h == 0) {
            seed[h] = seed[h + 1] = seed[h + 2] = 0;
            seed[h + 3] = static_cast<uint8_t>(block++);
            hash_digest(alg, seed, h + 4, mask);
        }
        em[i] ^= mask[i % h];
    }
    em[0] &= 0x7f;
    uint32_t one = db - h - 1; // zeros, 01, salt
    for (uint32_t i = 0; i < one; i++) if (em[i]) return false;
    if (em[one] != 1) return false;
    for (int i = 0; i < 8; i++) buf[i] = 0;
    for (uint32_t i = 0; i < h; i++) buf[8 + h + i] = em[one + 1 + i];
    hash_digest(alg, buf, 8 + 2 * h, digest);
    return crypto_equal(digest, em + db, h);
}

// ---------------------------------------------------------------------------
// ECDSA over P-256 and P-384 (FIPS 186-5). Verification handles public data
// only, so it does not need to run in constant time.
// ---------------------------------------------------------------------------
static const uint32_t EC_LIMBS = 12;
struct Curve {
    uint32_t bytes;
    uint8_t p[48], n[48], b[48], gx[48], gy[48];
};
static const Curve CURVES[2] = {
    { 32,
      {0xff,0xff,0xff,0xff,0x00,0x00,0x00,0x01,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff},
      {0xff,0xff,0xff,0xff,0x00,0x00,0x00,0x00,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xbc,0xe6,0xfa,0xad,0xa7,0x17,0x9e,0x84,0xf3,0xb9,0xca,0xc2,0xfc,0x63,0x25,0x51},
      {0x5a,0xc6,0x35,0xd8,0xaa,0x3a,0x93,0xe7,0xb3,0xeb,0xbd,0x55,0x76,0x98,0x86,0xbc,0x65,0x1d,0x06,0xb0,0xcc,0x53,0xb0,0xf6,0x3b,0xce,0x3c,0x3e,0x27,0xd2,0x60,0x4b},
      {0x6b,0x17,0xd1,0xf2,0xe1,0x2c,0x42,0x47,0xf8,0xbc,0xe6,0xe5,0x63,0xa4,0x40,0xf2,0x77,0x03,0x7d,0x81,0x2d,0xeb,0x33,0xa0,0xf4,0xa1,0x39,0x45,0xd8,0x98,0xc2,0x96},
      {0x4f,0xe3,0x42,0xe2,0xfe,0x1a,0x7f,0x9b,0x8e,0xe7,0xeb,0x4a,0x7c,0x0f,0x9e,0x16,0x2b,0xce,0x33,0x57,0x6b,0x31,0x5e,0xce,0xcb,0xb6,0x40,0x68,0x37,0xbf,0x51,0xf5} },
    { 48,
      {0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xfe,0xff,0xff,0xff,0xff,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xff,0xff,0xff,0xff},
      {0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xff,0xc7,0x63,0x4d,0x81,0xf4,0x37,0x2d,0xdf,0x58,0x1a,0x0d,0xb2,0x48,0xb0,0xa7,0x7a,0xec,0xec,0x19,0x6a,0xcc,0xc5,0x29,0x73},
      {0xb3,0x31,0x2f,0xa7,0xe2,0x3e,0xe7,0xe4,0x98,0x8e,0x05,0x6b,0xe3,0xf8,0x2d,0x19,0x18,0x1d,0x9c,0x6e,0xfe,0x81,0x41,0x12,0x03,0x14,0x08,0x8f,0x50,0x13,0x87,0x5a,0xc6,0x56,0x39,0x8d,0x8a,0x2e,0xd1,0x9d,0x2a,0x85,0xc8,0xed,0xd3,0xec,0x2a,0xef},
      {0xaa,0x87,0xca,0x22,0xbe,0x8b,0x05,0x37,0x8e,0xb1,0xc7,0x1e,0xf3,0x20,0xad,0x74,0x6e,0x1d,0x3b,0x62,0x8b,0xa7,0x9b,0x98,0x59,0xf7,0x41,0xe0,0x82,0x54,0x2a,0x38,0x55,0x02,0xf2,0x5d,0xbf,0x55,0x29,0x6c,0x3a,0x54,0x5e,0x38,0x72,0x76,0x0a,0xb7},
      {0x36,0x17,0xde,0x4a,0x96,0x26,0x2c,0x6f,0x5d,0x9e,0x98,0xbf,0x92,0x92,0xdc,0x29,0xf8,0xf4,0x1d,0xbd,0x28,0x9a,0x14,0x7c,0xe9,0xda,0x31,0x13,0xb5,0xf0,0xb8,0xc0,0x0a,0x60,0xb1,0xce,0x1d,0x7e,0x81,0x9d,0x7a,0x43,0x1d,0x7c,0x90,0xea,0x0e,0x5f} }
};

// Arithmetic modulo an odd number, values kept in Montgomery form.
struct Field {
    uint32_t k;
    uint32_t m[EC_LIMBS], rr[EC_LIMBS], one[EC_LIMBS];
    uint32_t inv;
};
typedef uint32_t Num[EC_LIMBS];

static bool isZero(const uint32_t* a, uint32_t k) { uint32_t v = 0; for (uint32_t i = 0; i < k; i++) v |= a[i]; return v == 0; }
static void copyNum(uint32_t* r, const uint32_t* a, uint32_t k) { for (uint32_t i = 0; i < k; i++) r[i] = a[i]; }

static void fieldInit(Field& f, const uint8_t* modulus, uint32_t bytes) {
    f.k = bytes / 4;
    loadBig(f.m, modulus, bytes);
    f.inv = negInverse(f.m[0]);
    montRR(f.rr, f.m, f.k);
    Num one = {1};
    montMul(f.one, one, f.rr, f.m, f.inv, f.k);
}
static void mul(const Field& f, uint32_t* r, const uint32_t* a, const uint32_t* b) { montMul(r, a, b, f.m, f.inv, f.k); }
static void add(const Field& f, uint32_t* r, const uint32_t* a, const uint32_t* b) {
    uint64_t c = 0;
    for (uint32_t i = 0; i < f.k; i++) { c += static_cast<uint64_t>(a[i]) + b[i]; r[i] = static_cast<uint32_t>(c); c >>= 32; }
    if (c || geq(r, f.m, f.k)) subtract(r, f.m, f.k);
}
static void sub(const Field& f, uint32_t* r, const uint32_t* a, const uint32_t* b) {
    Num t;
    copyNum(t, a, f.k);
    if (subtract(t, b, f.k)) {
        uint64_t c = 0;
        for (uint32_t i = 0; i < f.k; i++) { c += static_cast<uint64_t>(t[i]) + f.m[i]; t[i] = static_cast<uint32_t>(c); c >>= 32; }
    }
    copyNum(r, t, f.k);
}
// r = a^-1 by Fermat: a^(m-2), m prime.
static void invert(const Field& f, uint32_t* r, const uint32_t* a) {
    Num e, two = {2}, x;
    copyNum(e, f.m, f.k);
    subtract(e, two, f.k);
    copyNum(x, f.one, f.k);
    for (uint32_t i = 32 * f.k; i-- > 0;) {
        mul(f, x, x, x);
        if ((e[i / 32] >> (i % 32)) & 1) mul(f, x, x, a);
    }
    copyNum(r, x, f.k);
}

struct Point { Num x, y, z; }; // Jacobian; z = 0 is the point at infinity

static void pointDouble(const Field& f, Point& r, const Point& p) {
    if (isZero(p.z, f.k)) { r = p; return; }
    Num delta, gamma, beta, alpha, t, u, x3, z3;
    mul(f, delta, p.z, p.z);
    mul(f, gamma, p.y, p.y);
    mul(f, beta, p.x, gamma);
    sub(f, t, p.x, delta);
    add(f, u, p.x, delta);
    mul(f, alpha, t, u);
    add(f, t, alpha, alpha);
    add(f, alpha, t, alpha);          // 3(x - z^2)(x + z^2), using a = -3
    add(f, beta, beta, beta);
    add(f, beta, beta, beta);         // 4 x y^2
    mul(f, x3, alpha, alpha);
    sub(f, x3, x3, beta);
    sub(f, x3, x3, beta);
    add(f, t, p.y, p.z);
    mul(f, z3, t, t);
    sub(f, z3, z3, gamma);
    sub(f, z3, z3, delta);
    sub(f, t, beta, x3);
    mul(f, t, alpha, t);
    mul(f, u, gamma, gamma);
    for (int i = 0; i < 3; i++) add(f, u, u, u);
    sub(f, r.y, t, u);
    copyNum(r.x, x3, f.k);
    copyNum(r.z, z3, f.k);
}

static void pointAdd(const Field& f, Point& r, const Point& p, const Point& q) {
    if (isZero(p.z, f.k)) { r = q; return; }
    if (isZero(q.z, f.k)) { r = p; return; }
    Num z1, z2, u1, u2, s1, s2, h, hh, hhh, v, t, x3;
    mul(f, z1, p.z, p.z);
    mul(f, z2, q.z, q.z);
    mul(f, u1, p.x, z2);
    mul(f, u2, q.x, z1);
    mul(f, t, z2, q.z); mul(f, s1, p.y, t);
    mul(f, t, z1, p.z); mul(f, s2, q.y, t);
    sub(f, h, u2, u1);
    sub(f, s2, s2, s1);
    if (isZero(h, f.k)) {
        if (isZero(s2, f.k)) { pointDouble(f, r, p); return; }
        for (uint32_t i = 0; i < EC_LIMBS; i++) r.x[i] = r.y[i] = r.z[i] = 0;
        return;
    }
    mul(f, hh, h, h);
    mul(f, hhh, hh, h);
    mul(f, v, u1, hh);
    mul(f, x3, s2, s2);
    sub(f, x3, x3, hhh);
    sub(f, x3, x3, v);
    sub(f, x3, x3, v);
    mul(f, t, p.z, q.z);
    mul(f, r.z, t, h);
    sub(f, t, v, x3);
    mul(f, t, s2, t);
    mul(f, s1, s1, hhh);
    sub(f, r.y, t, s1);
    copyNum(r.x, x3, f.k);
}

// Load affine big-endian coordinates; false unless the point is on the curve.
static bool loadPoint(const Field& f, const Curve& c, const uint8_t* x, const uint8_t* y, Point& p) {
    Num a, b, l, r;
    loadBig(a, x, c.bytes);
    loadBig(b, y, c.bytes);
    if (geq(a, f.m, f.k) || geq(b, f.m, f.k)) return false;
    mul(f, p.x, a, f.rr);
    mul(f, p.y, b, f.rr);
    copyNum(p.z, f.one, f.k);
    mul(f, l, p.y, p.y);
    mul(f, r, p.x, p.x);
    for (int i = 0; i < 3; i++) sub(f, r, r, f.one);
    mul(f, r, r, p.x);                // x(x^2 - 3)
    loadBig(a, c.b, c.bytes);
    mul(f, a, a, f.rr);
    add(f, r, r, a);
    sub(f, r, r, l);
    return isZero(r, f.k);
}

// One DER INTEGER into exactly `bytes` big-endian bytes; minimal encoding only.
static bool derScalar(const uint8_t*& p, const uint8_t* end, uint8_t* out, uint32_t bytes) {
    if (end - p < 3 || p[0] != 0x02) return false;
    uint32_t len = p[1];
    p += 2;
    if (len == 0 || len > bytes + 1 || static_cast<uint32_t>(end - p) < len || (p[0] & 0x80)) return false;
    if (p[0] == 0 && (len == 1 || !(p[1] & 0x80))) return false;
    if (p[0] == 0) { p++; len--; }
    if (len > bytes) return false;
    for (uint32_t i = 0; i < bytes; i++) out[i] = i < bytes - len ? 0 : p[i - (bytes - len)];
    p += len;
    return true;
}

bool ecdsa_verify(const PublicKey& key, HashAlg alg, const uint8_t* msg, uint32_t msgLen,
                  const uint8_t* sig, uint32_t sigLen) {
    if (key.type != KEY_P256 && key.type != KEY_P384) return false;
    const Curve& c = CURVES[key.type == KEY_P384];
    if (key.len != 2 * c.bytes || sigLen < 8 || sig[0] != 0x30 || sig[1] != sigLen - 2 || sigLen > 129) return false;
    uint8_t rb[48], sb[48];
    const uint8_t* p = sig + 2; const uint8_t* end = sig + sigLen;
    if (!derScalar(p, end, rb, c.bytes) || !derScalar(p, end, sb, c.bytes) || p != end) return false;

    static Field fp, fn;
    fieldInit(fp, c.p, c.bytes);
    fieldInit(fn, c.n, c.bytes);
    const uint32_t k = fp.k;
    Num r, s;
    loadBig(r, rb, c.bytes);
    loadBig(s, sb, c.bytes);
    if (isZero(r, k) || isZero(s, k) || geq(r, fn.m, k) || geq(s, fn.m, k)) return false;

    // e = leftmost bits of the digest, reduced mod n.
    uint8_t digest[64], eb[48];
    uint32_t h = hash_digest(alg, msg, msgLen, digest);
    for (uint32_t i = 0; i < c.bytes; i++) {
        if (h >= c.bytes) eb[i] = digest[i];
        else eb[i] = i < c.bytes - h ? 0 : digest[i - (c.bytes - h)];
    }
    Num e, w, u1, u2;
    loadBig(e, eb, c.bytes);
    if (geq(e, fn.m, k)) subtract(e, fn.m, k);
    mul(fn, w, s, fn.rr);
    invert(fn, w, w);                 // s^-1, Montgomery form
    mul(fn, u1, e, w);                // plain form
    mul(fn, u2, r, w);

    Point g, q, both, acc;
    if (!loadPoint(fp, c, key.data, key.data + c.bytes, q) || !loadPoint(fp, c, c.gx, c.gy, g)) return false;
    pointAdd(fp, both, g, q);
    for (uint32_t i = 0; i < EC_LIMBS; i++) acc.x[i] = acc.y[i] = acc.z[i] = 0;
    for (uint32_t i = 32 * k; i-- > 0;) {
        pointDouble(fp, acc, acc);
        int bits = ((u1[i / 32] >> (i % 32)) & 1) | (((u2[i / 32] >> (i % 32)) & 1) << 1);
        if (bits) pointAdd(fp, acc, acc, bits == 1 ? g : (bits == 2 ? q : both));
    }
    if (isZero(acc.z, k)) return false;
    Num zi, x, one = {1};
    invert(fp, zi, acc.z);
    mul(fp, zi, zi, zi);
    mul(fp, x, acc.x, zi);
    mul(fp, x, x, one);               // leave Montgomery form
    if (geq(x, fn.m, k)) subtract(x, fn.m, k);
    for (uint32_t i = 0; i < k; i++) if (x[i] != r[i]) return false;
    return true;
}

// ---------------------------------------------------------------------------
// ECDH. The scalar is secret, so every bit does the same work: double, add,
// and pick the result with a mask.
// ---------------------------------------------------------------------------
static bool scalarMult(const Curve& c, const uint8_t* scalar, const uint8_t* point, uint8_t* out, bool withY) {
    static Field f;
    fieldInit(f, c.p, c.bytes);
    Point p, acc = {}, sum;
    if (!loadPoint(f, c, point, point + c.bytes, p)) return false;
    for (uint32_t i = 0; i < 8 * c.bytes; i++) {
        pointDouble(f, acc, acc);
        pointAdd(f, sum, acc, p);
        uint32_t mask = 0u - ((scalar[i / 8] >> (7 - i % 8)) & 1u);
        for (uint32_t j = 0; j < EC_LIMBS; j++) {
            acc.x[j] = (acc.x[j] & ~mask) | (sum.x[j] & mask);
            acc.y[j] = (acc.y[j] & ~mask) | (sum.y[j] & mask);
            acc.z[j] = (acc.z[j] & ~mask) | (sum.z[j] & mask);
        }
    }
    if (isZero(acc.z, f.k)) return false;
    Num zi, z2, one = {1};
    invert(f, zi, acc.z);
    mul(f, z2, zi, zi);
    mul(f, acc.x, acc.x, z2);
    mul(f, acc.x, acc.x, one);
    mul(f, z2, z2, zi);
    mul(f, acc.y, acc.y, z2);
    mul(f, acc.y, acc.y, one);
    storeBig(out, acc.x, f.k);
    if (withY) storeBig(out + c.bytes, acc.y, f.k);
    return true;
}

bool ecdh_public(KeyType type, const uint8_t* scalar, uint8_t* point) {
    const Curve& c = CURVES[type == KEY_P384];
    uint8_t g[96];
    for (uint32_t i = 0; i < c.bytes; i++) { g[i] = c.gx[i]; g[c.bytes + i] = c.gy[i]; }
    // Reject 0 and values >= n, so the key is uniform.
    Num s, n;
    loadBig(s, scalar, c.bytes);
    loadBig(n, c.n, c.bytes);
    if (isZero(s, c.bytes / 4) || geq(s, n, c.bytes / 4)) return false;
    return scalarMult(c, scalar, g, point, true);
}

bool ecdh_shared(KeyType type, const uint8_t* scalar, const uint8_t* peer, uint8_t* secret) {
    return scalarMult(CURVES[type == KEY_P384], scalar, peer, secret, false);
}
