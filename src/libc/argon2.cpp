#include <argon2.hpp>
#include <heap.hpp>
#include <interrupts.hpp>
#include <string.hpp>

// References: RFC 7693 (BLAKE2b) and RFC 9106 (Argon2).

static inline uint64_t turn(uint64_t v, int n) { return v >> n | v << (64 - n); }
static inline uint64_t load(const uint8_t* p) { uint64_t v; memcpy(&v, p, 8); return v; }

// ---------------------------------------------------------------------------
// BLAKE2b without a key
// ---------------------------------------------------------------------------
static const uint64_t IV[8] = {0x6A09E667F3BCC908ull, 0xBB67AE8584CAA73Bull, 0x3C6EF372FE94F82Bull, 0xA54FF53A5F1D36F1ull, 0x510E527FADE682D1ull, 0x9B05688C2B3E6C1Full, 0x1F83D9ABFB41BD6Bull, 0x5BE0CD19137E2179ull};
static const uint8_t SIGMA[10][16] = {
    {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15}, {14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3}, {11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4},
    {7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8}, {9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13}, {2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9},
    {12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11}, {13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10}, {6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5},
    {10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0}};
struct Blake { uint64_t h[8], len; uint8_t room[128]; uint32_t at, size; };
static void squeeze(Blake& b, bool last) {
    uint64_t v[16], m[16];
    for (int i = 0; i < 16; i++) m[i] = load(b.room + i * 8);
    for (int i = 0; i < 8; i++) { v[i] = b.h[i]; v[i + 8] = IV[i]; }
    v[12] ^= b.len;
    if (last) v[14] = ~v[14];
    for (int r = 0; r < 12; r++) {
        const uint8_t* s = SIGMA[r % 10];
        for (int i = 0; i < 8; i++) {
            uint64_t &a = v[i & 3], &q = v[4 + ((i + i / 4) & 3)], &c = v[8 + ((i + i / 4 * 2) & 3)], &d = v[12 + ((i + i / 4 * 3) & 3)];
            a += q + m[s[2 * i]]; d = turn(d ^ a, 32); c += d; q = turn(q ^ c, 24);
            a += q + m[s[2 * i + 1]]; d = turn(d ^ a, 16); c += d; q = turn(q ^ c, 63);
        }
    }
    for (int i = 0; i < 8; i++) b.h[i] ^= v[i] ^ v[i + 8];
}
static void start(Blake& b, uint32_t size) {
    memset(&b, 0, sizeof(b));
    for (int i = 0; i < 8; i++) b.h[i] = IV[i];
    b.h[0] ^= 0x01010000 ^ size;
    b.size = size;
}
static void add(Blake& b, const void* from, uint32_t n) {
    for (const uint8_t* p = static_cast<const uint8_t*>(from); n;) {
        if (b.at == 128) { b.len += 128; squeeze(b, false); b.at = 0; }
        const uint32_t k = n < 128 - b.at ? n : 128 - b.at;
        memcpy(b.room + b.at, p, k);
        b.at += k; p += k; n -= k;
    }
}
static void add32(Blake& b, uint32_t v) { add(b, &v, 4); }
static void finish(Blake& b, uint8_t* to) {
    b.len += b.at;
    memset(b.room + b.at, 0, 128 - b.at);
    squeeze(b, true);
    memcpy(to, b.h, b.size);
    memset(&b, 0, sizeof(b));
}
static void stretch(uint8_t* to, uint32_t size, const uint8_t* from, uint32_t n) { // H' of the RFC
    Blake b;
    uint8_t v[64];
    start(b, size < 64 ? size : 64);
    add32(b, size); add(b, from, n);
    finish(b, size <= 64 ? to : v);
    if (size <= 64) return;
    for (;;) {
        memcpy(to, v, 32);
        to += 32; size -= 32;
        start(b, size < 64 ? size : 64);
        add(b, v, 64);
        finish(b, v);
        if (size <= 64) { memcpy(to, v, size); return; }
    }
}

// ---------------------------------------------------------------------------
// Argon2
// ---------------------------------------------------------------------------
static const uint32_t WORDS = 128;      // of a block of 1 KiB
static inline uint64_t mul(uint64_t a, uint64_t b) { return a + b + 2 * static_cast<uint64_t>(static_cast<uint32_t>(a)) * static_cast<uint32_t>(b); }
static inline void mixFour(uint64_t& a, uint64_t& b, uint64_t& c, uint64_t& d) {
    a = mul(a, b); d = turn(d ^ a, 32); c = mul(c, d); b = turn(b ^ c, 24);
    a = mul(a, b); d = turn(d ^ a, 16); c = mul(c, d); b = turn(b ^ c, 63);
}
static inline void round16(uint64_t* v, uint32_t pair, uint32_t step) { // sixteen words: pairs, `step` apart
    uint64_t t[16];
    for (uint32_t i = 0; i < 8; i++) { t[2 * i] = v[pair + i * step]; t[2 * i + 1] = v[pair + i * step + 1]; }
    for (uint32_t i = 0; i < 4; i++) mixFour(t[i], t[4 + i], t[8 + i], t[12 + i]);
    for (uint32_t i = 0; i < 4; i++) mixFour(t[i], t[4 + ((i + 1) & 3)], t[8 + ((i + 2) & 3)], t[12 + ((i + 3) & 3)]);
    for (uint32_t i = 0; i < 8; i++) { v[pair + i * step] = t[2 * i]; v[pair + i * step + 1] = t[2 * i + 1]; }
}
static void fill(const uint64_t* x, const uint64_t* y, uint64_t* to, bool over) { // over: mixed with what is there
    uint64_t r[WORDS], z[WORDS];
    for (uint32_t i = 0; i < WORDS; i++) { r[i] = x[i] ^ y[i]; z[i] = over ? r[i] ^ to[i] : r[i]; }
    for (uint32_t i = 0; i < 8; i++) round16(r, i * 16, 2);
    for (uint32_t i = 0; i < 8; i++) round16(r, i * 2, 16);
    for (uint32_t i = 0; i < WORDS; i++) to[i] = z[i] ^ r[i];
}
bool argon2id(const char* password, const uint8_t* salt, uint32_t saltLen, uint32_t kib, uint32_t passes, uint8_t key[32]) {
    kib &= ~3u;
    if (kib < 8 || !passes) return false;
    uint64_t* room = static_cast<uint64_t*>(kmallocAny(static_cast<size_t>(kib) * 1024));
    if (!room) return false;
    uint8_t h[72], first[1024];
    Blake b;
    const uint32_t n = static_cast<uint32_t>(strlen(password)), part = kib / 4;
    start(b, 64);
    add32(b, 1); add32(b, 32); add32(b, kib); add32(b, passes); add32(b, 0x13); add32(b, 2);
    add32(b, n); add(b, password, n);
    add32(b, saltLen); add(b, salt, saltLen);
    add32(b, 0); add32(b, 0);           // no secret, nothing else
    finish(b, h);
    for (uint32_t i = 0; i < 2; i++) {
        memcpy(h + 64, &i, 4); memset(h + 68, 0, 4);
        stretch(first, 1024, h, 72);
        memcpy(room + i * WORDS, first, 1024);
    }
    uint64_t input[WORDS], address[WORDS], none[WORDS];
    memset(none, 0, sizeof(none));
    for (uint32_t pass = 0; pass < passes; pass++) for (uint32_t slice = 0; slice < 4; slice++) {
        const bool blind = !pass && slice < 2; // where it reads does not depend on the password yet
        memset(input, 0, sizeof(input));
        input[0] = pass; input[2] = slice; input[3] = kib; input[4] = passes; input[5] = 2;
        auto next = [&] { input[6]++; fill(none, input, address, false); fill(none, address, address, false); };
        uint32_t i = !pass && !slice ? 2 : 0;
        if (blind && i) next();
        for (; i < part; i++) {
            const uint32_t at = slice * part + i, before = at ? at - 1 : kib - 1;
            if (blind && i % WORDS == 0) next();
            const uint32_t j = static_cast<uint32_t>(blind ? address[i % WORDS] : room[static_cast<size_t>(before) * WORDS]);
            const uint32_t area = pass ? kib - part + i - 1 : at - 1; // how many blocks it may choose from
            const uint32_t x = static_cast<uint32_t>(static_cast<uint64_t>(j) * j >> 32);
            uint32_t from = area - 1 - static_cast<uint32_t>(static_cast<uint64_t>(area) * x >> 32);
            if (pass && slice < 3) from += (slice + 1) * part;
            if (from >= kib) from -= kib;
            fill(room + static_cast<size_t>(before) * WORDS, room + static_cast<size_t>(from) * WORDS, room + static_cast<size_t>(at) * WORDS, pass > 0);
            if (i % 1024 == 0) interruptRequested(); // the others get their turn
        }
    }
    memcpy(first, room + static_cast<size_t>(kib - 1) * WORDS, 1024);
    stretch(key, 32, first, 1024);
    memset(room, 0, static_cast<size_t>(kib) * 1024);
    memset(first, 0, sizeof(first)); memset(h, 0, sizeof(h));
    kfree(room);
    return true;
}
