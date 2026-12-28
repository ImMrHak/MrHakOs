// WebP pictures: the lossy kind (one frame of VP8), the lossless kind (VP8L), with or without transparency.
#include <heap.hpp>
#include <page.hpp>
#include <interrupts.hpp>
#include <task.hpp>
#include <text.hpp>
#include <string.hpp>
#include "webp_tables.inc"

static uint32_t le32(const uint8_t* d) { return static_cast<uint32_t>(d[0]) | static_cast<uint32_t>(d[1]) << 8 | static_cast<uint32_t>(d[2]) << 16 | static_cast<uint32_t>(d[3]) << 24; }
static uint32_t le24(const uint8_t* d) { return static_cast<uint32_t>(d[0]) | static_cast<uint32_t>(d[1]) << 8 | static_cast<uint32_t>(d[2]) << 16; }
static inline uint8_t clamp8(int v) { return static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v); }
static const int64_t MOST = 24000000;
static uint32_t* pixels(int64_t w, int64_t h) { return w > 0 && h > 0 && w * h <= MOST ? static_cast<uint32_t*>(kmallocAny(static_cast<size_t>(w * h) * 4)) : nullptr; }

// ---------------------------------------------------------------------------
// Lossless
// ---------------------------------------------------------------------------
struct Bits8L {
    const uint8_t *p, *end;
    uint64_t v = 0;
    int n = 0;
    bool over = false;

    uint32_t get(int k) { if (n < k) more(k); uint32_t r = static_cast<uint32_t>(v & ((1ull << k) - 1)); v >>= k; n -= k; return r; }
    void more(int k) { while (n < k) { if (p < end) v |= static_cast<uint64_t>(*p++) << n; else if (++late > 8) over = true; n += 8; } while (n <= 48 && p < end) { v |= static_cast<uint64_t>(*p++) << n; n += 8; } }
    int late = 0;
};
struct Tree { uint16_t fast[256]; uint16_t count[16]; uint16_t* symbols; int only; }; // fast: length << 12 | symbol; only: the one symbol there is, or -1
struct Group { Tree t[5]; };                                // green and lengths, red, blue, alpha, distance
static bool makeTree(Tree& t, const uint8_t* len, int n) {
    memset(&t, 0, sizeof(t));
    t.only = -1;
    int used = 0, last = 0;
    for (int i = 0; i < n; i++) if (len[i]) { t.count[len[i]]++; used++; last = i; }
    if (used <= 1) { t.only = last; return used == 1; }
    int left = 1, at[17] = {};
    for (int i = 1; i < 16; i++) { left = left * 2 - t.count[i]; if (left < 0) return false; at[i + 1 > 16 ? 16 : i + 1] = at[i] + t.count[i]; }
    if (left) return false;
    t.symbols = static_cast<uint16_t*>(kmallocAny(static_cast<size_t>(used) * 2));
    if (!t.symbols) return false;
    for (int i = 0; i < n; i++) if (len[i]) t.symbols[at[len[i]]++] = static_cast<uint16_t>(i);
    int code = 0, k = 0;
    for (int l = 1; l <= 8; l++, code <<= 1) for (int i = 0; i < t.count[l]; i++, code++, k++) {
        int back = 0;
        for (int b = 0; b < l; b++) if (code >> b & 1) back |= 1 << (l - 1 - b);
        for (int f = back; f < 256; f += 1 << l) t.fast[f] = static_cast<uint16_t>(l << 12 | t.symbols[k]);
    }
    return true;
}
static inline int symbolOf(Bits8L& b, const Tree& t) {
    if (t.only >= 0) return t.only;
    if (b.n < 15) b.more(15);
    uint16_t f = t.fast[b.v & 255];
    if (f) { b.v >>= f >> 12; b.n -= f >> 12; return f & 4095; }
    int code = 0, first = 0, index = 0;
    for (int l = 1; l < 16; l++) {
        code |= static_cast<int>(b.v & 1); b.v >>= 1; b.n--;
        int c = t.count[l];
        if (code - c < first) return t.symbols[index + code - first];
        index += c; first = (first + c) << 1; code <<= 1;
    }
    b.over = true;
    return 0;
}
static bool readTree(Bits8L& b, Tree& t, int n, uint8_t* len) {
    memset(len, 0, static_cast<size_t>(n));
    if (b.get(1)) {
        int count = static_cast<int>(b.get(1)) + 1, a = static_cast<int>(b.get(b.get(1) ? 8 : 1));
        if (a >= n) return false;
        len[a] = 1;
        if (count == 2) { int c = static_cast<int>(b.get(8)); if (c >= n) return false; len[c] = 1; }
        return makeTree(t, len, n);
    }
    static const uint8_t ORDER[19] = {17, 18, 0, 1, 2, 3, 4, 5, 16, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
    uint8_t own[19] = {};
    int count = 4 + static_cast<int>(b.get(4));
    for (int i = 0; i < count; i++) own[ORDER[i]] = static_cast<uint8_t>(b.get(3));
    Tree k;
    int most = n;
    bool ok = makeTree(k, own, 19);
    if (ok && b.get(1)) { int bits = 2 + 2 * static_cast<int>(b.get(3)); most = 2 + static_cast<int>(b.get(bits)); ok = most <= n; }
    int before = 8;
    for (int i = 0; ok && i < n && most-- > 0 && !b.over;) {
        int s = symbolOf(b, k);
        if (s < 16) { len[i++] = static_cast<uint8_t>(s); if (s) before = s; continue; }
        int times = s == 16 ? 3 + static_cast<int>(b.get(2)) : s == 17 ? 3 + static_cast<int>(b.get(3)) : 11 + static_cast<int>(b.get(7));
        if (i + times > n) { ok = false; break; }
        for (; times > 0; times--) len[i++] = static_cast<uint8_t>(s == 16 ? before : 0);
    }
    kfree(k.symbols);
    return ok && !b.over && makeTree(t, len, n);
}
static void freeGroups(Group* g, int n) { if (g) for (int i = 0; i < n; i++) for (Tree& t : g[i].t) kfree(t.symbols); kfree(g); }
static uint32_t distanceOf(Bits8L& b, int s) { if (s < 4) return static_cast<uint32_t>(s) + 1; int extra = (s - 2) >> 1; return ((2u + (static_cast<uint32_t>(s) & 1)) << extra) + b.get(extra) + 1; }
// The pixels of one picture; the main one may use several sets of codes.
static uint32_t* readPixels(Bits8L& b, int w, int h, bool main) {
    int cacheBits = 0, blockBits = 0, groups = 1, bw = 0;
    if (b.get(1)) { cacheBits = static_cast<int>(b.get(4)); if (cacheBits < 1 || cacheBits > 11) return nullptr; }
    uint32_t* which = nullptr;
    if (main && b.get(1)) {
        blockBits = static_cast<int>(b.get(3)) + 2;
        bw = (w + (1 << blockBits) - 1) >> blockBits;
        int bh = (h + (1 << blockBits) - 1) >> blockBits;
        which = readPixels(b, bw, bh, false);
        if (!which) return nullptr;
        for (int i = 0; i < bw * bh; i++) { which[i] = which[i] >> 8 & 0xFFFF; if (static_cast<int>(which[i]) >= groups) groups = static_cast<int>(which[i]) + 1; }
        if (groups > 20000) { kfree(which); return nullptr; }
    }
    const int cache = cacheBits ? 1 << cacheBits : 0, sizes[5] = {256 + 24 + cache, 256, 256, 256, 40};
    Group* g = static_cast<Group*>(kmallocAny(static_cast<size_t>(groups) * sizeof(Group)));
    uint8_t* len = static_cast<uint8_t*>(kmallocAny(4096));
    uint32_t* colors = cache ? static_cast<uint32_t*>(kmallocAny(static_cast<size_t>(cache) * 4)) : nullptr;
    uint32_t* out = pixels(w, h);
    bool ok = g && len && out && (!cache || colors);
    if (g) memset(static_cast<void*>(g), 0, static_cast<size_t>(groups) * sizeof(Group));
    if (colors) memset(colors, 0, static_cast<size_t>(cache) * 4);
    for (int i = 0; ok && i < groups; i++) for (int k = 0; ok && k < 5; k++) ok = readTree(b, g[i].t[k], sizes[k], len);
    size_t at = 0, all = static_cast<size_t>(w) * static_cast<size_t>(h), cached = 0;
    int x = 0, y = 0;
    const Group* now = g;
    auto keep = [&]() { for (; cached < at; cached++) colors[(0x1E35A7BDu * out[cached]) >> (32 - cacheBits)] = out[cached]; };
    while (ok && at < all) {
        if (which && (x & ((1 << blockBits) - 1)) == 0) now = &g[which[(y >> blockBits) * bw + (x >> blockBits)]];
        int s = symbolOf(b, now->t[0]);
        if (s < 256) {
            uint32_t red = static_cast<uint32_t>(symbolOf(b, now->t[1])), blue = static_cast<uint32_t>(symbolOf(b, now->t[2])), alpha = static_cast<uint32_t>(symbolOf(b, now->t[3]));
            out[at++] = alpha << 24 | red << 16 | static_cast<uint32_t>(s) << 8 | blue;
            if (++x == w) { x = 0; y++; if ((y & 63) == 0) interruptRequested(); }
        } else if (s < 280) {
            uint32_t n = distanceOf(b, s - 256), d = distanceOf(b, symbolOf(b, now->t[4]));
            int64_t back = d > 120 ? static_cast<int64_t>(d) - 120 : NEAR[(d - 1) * 2] + static_cast<int64_t>(NEAR[(d - 1) * 2 + 1]) * w;
            if (back < 1) back = 1;
            if (static_cast<size_t>(back) > at || n > all - at) { ok = false; break; }
            for (uint32_t i = 0; i < n; i++, at++) out[at] = out[at - static_cast<size_t>(back)];
            x += static_cast<int>(n);
            while (x >= w) { x -= w; y++; }
            if (which && at < all) now = &g[which[(y >> blockBits) * bw + (x >> blockBits)]];
        } else {
            if (s - 280 >= cache) { ok = false; break; }
            keep();
            out[at++] = colors[s - 280];
            if (++x == w) { x = 0; y++; }
        }
        if (b.over) ok = false;
    }
    freeGroups(g, g ? groups : 0);
    kfree(len); kfree(colors); kfree(which);
    if (!ok) { kfree(out); return nullptr; }
    return out;
}
static inline uint32_t plus(uint32_t a, uint32_t b) { return ((a & 0xFF00FF00) + (b & 0xFF00FF00) & 0xFF00FF00) | ((a & 0xFF00FF) + (b & 0xFF00FF) & 0xFF00FF); }
static inline uint32_t mean(uint32_t a, uint32_t b) { return (((a ^ b) & 0xFEFEFEFE) >> 1) + (a & b); }
template <typename F> static inline uint32_t each(uint32_t a, uint32_t b, uint32_t c, F f) { uint32_t r = 0; for (int s = 0; s < 32; s += 8) r |= static_cast<uint32_t>(clamp8(f(static_cast<int>(a >> s & 255), static_cast<int>(b >> s & 255), static_cast<int>(c >> s & 255)))) << s; return r; }
static uint32_t select(uint32_t l, uint32_t t, uint32_t tl) {
    int a = 0, b = 0;
    for (int s = 0; s < 32; s += 8) { int x = static_cast<int>(t >> s & 255) - static_cast<int>(tl >> s & 255), y = static_cast<int>(l >> s & 255) - static_cast<int>(tl >> s & 255); a += x < 0 ? -x : x; b += y < 0 ? -y : y; }
    return a < b ? l : t;
}
static uint32_t* lossless(const uint8_t* d, size_t n, int* pw, int* ph, bool headless, bool* clear) { // headless: size from outside
    Bits8L b;
    b.p = d; b.end = d + n;
    int w = *pw, h = *ph;
    if (!headless) {
        if (b.get(8) != 0x2F) return nullptr;
        w = static_cast<int>(b.get(14)) + 1; h = static_cast<int>(b.get(14)) + 1;
        *clear = b.get(1);
        if (b.get(3)) return nullptr;
        *pw = w; *ph = h;
    }
    struct Step { int kind, bits, w, colors; uint32_t* data; } steps[4];
    int count = 0, seen = 0, inW = w;
    bool ok = true;
    while (ok && b.get(1)) {
        int kind = static_cast<int>(b.get(2));
        if (seen & 1 << kind) { ok = false; break; }
        seen |= 1 << kind;
        Step& s = steps[count++];
        s = {kind, 0, inW, 0, nullptr};
        if (kind < 2) {
            s.bits = static_cast<int>(b.get(3)) + 2;
            s.data = readPixels(b, (inW + (1 << s.bits) - 1) >> s.bits, (h + (1 << s.bits) - 1) >> s.bits, false);
            ok = s.data != nullptr;
        } else if (kind == 3) {
            s.colors = static_cast<int>(b.get(8)) + 1;
            s.data = readPixels(b, s.colors, 1, false);
            ok = s.data != nullptr;
            if (ok) for (int i = 1; i < s.colors; i++) s.data[i] = plus(s.data[i], s.data[i - 1]);
            s.bits = s.colors <= 2 ? 3 : s.colors <= 4 ? 2 : s.colors <= 16 ? 1 : 0;
            inW = (inW + (1 << s.bits) - 1) >> s.bits;
        }
        if (b.over) ok = false;
    }
    uint32_t* px = ok ? readPixels(b, inW, h, true) : nullptr;
    while (count-- > 0) {
        Step& s = steps[count];
        size_t size = static_cast<size_t>(s.w) * static_cast<size_t>(h);
        if (px && s.kind == 2) for (size_t i = 0; i < size; i++) { uint32_t v = px[i], g = v >> 8 & 255; px[i] = (v & 0xFF00FF00) | ((v & 0xFF00FF) + (g << 16 | g) & 0xFF00FF); }
        else if (px && s.kind == 1) {
            int bw = (s.w + (1 << s.bits) - 1) >> s.bits;
            auto part = [](uint32_t m, uint32_t c) { return static_cast<int>(static_cast<int8_t>(m)) * static_cast<int8_t>(c) >> 5; };
            for (int y = 0; y < h; y++) for (int x = 0; x < s.w; x++) {
                uint32_t& v = px[static_cast<size_t>(y) * static_cast<size_t>(s.w) + static_cast<size_t>(x)], m = s.data[(y >> s.bits) * bw + (x >> s.bits)], g = v >> 8 & 255;
                uint32_t red = static_cast<uint32_t>(static_cast<int>(v >> 16 & 255) + part(m & 255, g)) & 255;
                uint32_t blue = static_cast<uint32_t>(static_cast<int>(v & 255) + part(m >> 8 & 255, g) + part(m >> 16 & 255, red)) & 255;
                v = (v & 0xFF00FF00) | red << 16 | blue;
            }
        } else if (px && s.kind == 0) {
            int bw = (s.w + (1 << s.bits) - 1) >> s.bits;
            for (int y = 0; y < h; y++) {
                uint32_t* r = px + static_cast<size_t>(y) * static_cast<size_t>(s.w);
                const uint32_t* u = r - s.w;
                for (int x = 0; x < s.w; x++) {
                    uint32_t p;
                    if (!y) p = x ? r[x - 1] : 0xFF000000;
                    else if (!x) p = u[0];
                    else {
                        uint32_t l = r[x - 1], t = u[x], tl = u[x - 1], tr = u[x + 1]; // at the right edge: the first of this line
                        switch (s.data[(y >> s.bits) * bw + (x >> s.bits)] >> 8 & 15) {
                            case 1: p = l; break;
                            case 2: p = t; break;
                            case 3: p = tr; break;
                            case 4: p = tl; break;
                            case 5: p = mean(mean(l, tr), t); break;
                            case 6: p = mean(l, tl); break;
                            case 7: p = mean(l, t); break;
                            case 8: p = mean(tl, t); break;
                            case 9: p = mean(t, tr); break;
                            case 10: p = mean(mean(l, tl), mean(t, tr)); break;
                            case 11: p = select(l, t, tl); break;
                            case 12: p = each(l, t, tl, [](int a, int c, int e) { return a + c - e; }); break;
                            case 13: p = each(mean(l, t), tl, 0, [](int a, int c, int) { return a + (a - c) / 2; }); break;
                            default: p = 0xFF000000;
                        }
                    }
                    r[x] = plus(r[x], p);
                }
            }
        } else if (px && s.kind == 3) {
            uint32_t* out = pixels(s.w, h);
            int bw = (s.w + (1 << s.bits) - 1) >> s.bits, each8 = 8 >> s.bits;
            if (out) for (int y = 0; y < h; y++) for (int x = 0; x < s.w; x++) {
                uint32_t k = px[static_cast<size_t>(y) * static_cast<size_t>(bw) + static_cast<size_t>(x >> s.bits)] >> 8 & 255;
                k = k >> ((x & ((1 << s.bits) - 1)) * each8) & ((1u << each8) - 1);
                out[static_cast<size_t>(y) * static_cast<size_t>(s.w) + static_cast<size_t>(x)] = static_cast<int>(k) < s.colors ? s.data[k] : 0;
            }
            kfree(px);
            px = out;
        }
        kfree(s.data);
    }
    return px;
}

// ---------------------------------------------------------------------------
// Lossy: a key frame of VP8
// ---------------------------------------------------------------------------
struct Coder { // reads bits of unequal likelihood
    const uint8_t *p, *end;
    uint32_t value, range;
    int bits;
    void begin(const uint8_t* d, size_t n) { p = d; end = d + n; range = 255; value = 0; bits = -8; load(); }
    void load() { while (bits < 0) { value = value << 8 | (p < end ? *p : 0); p++; bits += 8; } }
    int bit(int prob) {
        uint32_t split = 1 + ((range - 1) * static_cast<uint32_t>(prob) >> 8);
        if (bits < 0) load();
        uint32_t big = split << bits;
        int r = 0;
        if (value >= big) { value -= big; range -= split; r = 1; } else range = split;
        int shift = __builtin_clz(range) - 24;
        range <<= shift;
        bits -= shift;
        return r;
    }
    int get(int n) { int v = 0; while (n--) v = v << 1 | bit(128); return v; }
    int sign(int n) { int v = get(n); return bit(128) ? -v : v; }
    int option(int n) { return bit(128) ? sign(n) : 0; }
};
struct Block { uint8_t mode, uv, segment; bool subs, full; }; // full: has coefficients
struct Lossy {
    int w, h, mw, mh, stride, uvStride;
    uint8_t *y, *u, *v;                                     // with a border: one line above, one column to the left
    Block* blocks;
    uint8_t* above;                                         // per block: 9 flags of what was not zero, 4 modes
    uint8_t probs[1056];
    int step[4][6], level[4];
    bool segments, map, absolute, simple, deltas;
    int sharp, refDelta, subDelta;
};
static const uint8_t ZAG[16] = {0, 1, 4, 8, 5, 2, 3, 6, 9, 12, 13, 10, 7, 11, 14, 15};
static int coefficients(Coder& c, const uint8_t* probs, int ctx, int i, const int* step, int16_t* out) { // returns how many
    static const uint8_t BANDS[17] = {0, 1, 2, 3, 6, 4, 5, 6, 6, 6, 6, 6, 6, 6, 6, 7, 0};
    static const uint8_t CAT[6][12] = {{159, 0}, {165, 145, 0}, {173, 148, 140, 0}, {176, 155, 140, 135, 0}, {180, 157, 141, 134, 130, 0}, {254, 254, 243, 230, 196, 177, 153, 140, 133, 130, 129, 0}};
    static const uint8_t BASE[6] = {5, 7, 11, 19, 35, 67};
    const uint8_t* p = probs + BANDS[i] * 33 + ctx * 11;
    bool after = false; // a zero came before: no end here
    int last = 0;
    while (i < 16) {
        if (!after && !c.bit(p[0])) break;
        if (!c.bit(p[1])) { i++; after = true; p = probs + BANDS[i] * 33; continue; }
        int v;
        if (!c.bit(p[2])) { v = 1; ctx = 1; }
        else {
            ctx = 2;
            if (!c.bit(p[3])) v = !c.bit(p[4]) ? 2 : 3 + c.bit(p[5]);
            else {
                int k = !c.bit(p[6]) ? c.bit(p[7]) : 2 + (!c.bit(p[8]) ? c.bit(p[9]) : 2 + c.bit(p[10]));
                v = 0;
                for (const uint8_t* q = CAT[k]; *q; q++) v = v * 2 + c.bit(*q);
                v += BASE[k];
            }
        }
        if (c.bit(128)) v = -v;
        out[ZAG[i]] = static_cast<int16_t>(v * step[i > 0]);
        last = ++i;
        after = false;
        p = probs + BANDS[i] * 33 + ctx * 11;
    }
    return last;
}
static void whole(const int16_t* in, int16_t* out) { // the mean values of 16 blocks; out: every 16th
    int t[16];
    for (int i = 0; i < 4; i++) { int a = in[i] + in[12 + i], b = in[4 + i] + in[8 + i], c = in[4 + i] - in[8 + i], d = in[i] - in[12 + i]; t[i] = a + b; t[4 + i] = c + d; t[8 + i] = a - b; t[12 + i] = d - c; }
    for (int i = 0; i < 4; i++) { const int* q = t + i * 4; int a = q[0] + q[3], b = q[1] + q[2], c = q[1] - q[2], d = q[0] - q[3]; int16_t* o = out + i * 64; o[0] = static_cast<int16_t>((a + b + 3) >> 3); o[16] = static_cast<int16_t>((c + d + 3) >> 3); o[32] = static_cast<int16_t>((a - b + 3) >> 3); o[48] = static_cast<int16_t>((d - c + 3) >> 3); }
}
static void addBlock(const int16_t* in, uint8_t* to, int stride) {
    int t[16];
    auto big = [](int v) { return v + (v * 20091 >> 16); };
    auto small = [](int v) { return v * 35468 >> 16; };
    for (int i = 0; i < 4; i++) { int a = in[i] + in[8 + i], b = in[i] - in[8 + i], c = small(in[4 + i]) - big(in[12 + i]), d = big(in[4 + i]) + small(in[12 + i]); t[i] = static_cast<int16_t>(a + d); t[12 + i] = static_cast<int16_t>(a - d); t[4 + i] = static_cast<int16_t>(b + c); t[8 + i] = static_cast<int16_t>(b - c); }
    for (int i = 0; i < 4; i++, to += stride) {
        const int* q = t + i * 4;
        int a = q[0] + q[2], b = q[0] - q[2], c = small(q[1]) - big(q[3]), d = big(q[1]) + small(q[3]);
        to[0] = clamp8(to[0] + ((a + d + 4) >> 3)); to[3] = clamp8(to[3] + ((a - d + 4) >> 3)); to[1] = clamp8(to[1] + ((b + c + 4) >> 3)); to[2] = clamp8(to[2] + ((b - c + 4) >> 3));
    }
}
static void predict(uint8_t* to, int stride, int size, int mode, bool hasTop, bool hasLeft) { // 0 mean, 1 down, 2 across, 3 both
    const uint8_t* a = to - stride;
    if (mode == 0) {
        int sum = 0, n = 0, shift = size == 16 ? 3 : 2;
        if (hasTop) { for (int i = 0; i < size; i++) sum += a[i]; n++; }
        if (hasLeft) { for (int i = 0; i < size; i++) sum += to[i * stride - 1]; n++; }
        shift += n;
        int v = n ? (sum + (1 << (shift - 1))) >> shift : 128;
        for (int i = 0; i < size; i++) memset(to + i * stride, v, static_cast<size_t>(size));
        return;
    }
    int corner = a[-1];
    for (int j = 0; j < size; j++, to += stride) {
        int l = to[-1];
        if (mode == 1) memcpy(to, a, static_cast<size_t>(size)); else if (mode == 2) memset(to, l, static_cast<size_t>(size)); else for (int i = 0; i < size; i++) to[i] = clamp8(l + a[i] - corner);
    }
}
static void predictSmall(uint8_t* b, int stride, const uint8_t* top, int mode) { // top: 8 pixels above
    uint8_t e[13]; // from below left over the corner to above right
    for (int i = 0; i < 4; i++) e[i] = b[(3 - i) * stride - 1];
    e[4] = b[-stride - 1];
    for (int i = 0; i < 8; i++) e[5 + i] = top[i];
    const uint8_t* a = e + 5;
    uint8_t l[4] = {e[3], e[2], e[1], e[0]};
    auto two = [](int x, int y) { return static_cast<uint8_t>((x + y + 1) >> 1); };
    auto three = [](int x, int y, int z) { return static_cast<uint8_t>((x + 2 * y + z + 2) >> 2); };
    auto E = [&](int i) { return three(e[i - 1], e[i], e[i + 1]); };
    auto A = [&](int i) { return i == 7 ? three(a[6], a[7], a[7]) : three(a[i - 1], a[i], a[i + 1]); };
    auto put = [&](int r, int c, uint8_t v) { b[r * stride + c] = v; };
    switch (mode) {
        case 0: { int v = 4; for (int i = 0; i < 4; i++) v += a[i] + l[i]; for (int r = 0; r < 4; r++) memset(b + r * stride, v >> 3, 4); break; }
        case 1: for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) put(r, c, clamp8(l[r] + a[c] - e[4])); break;
        case 2: for (int c = 0; c < 4; c++) { uint8_t v = A(c); for (int r = 0; r < 4; r++) put(r, c, v); } break;
        case 3: for (int r = 0; r < 4; r++) memset(b + r * stride, r == 3 ? three(l[2], l[3], l[3]) : E(3 - r), 4); break;
        case 4: for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) put(r, c, A(r + c + 1)); break;
        case 5: for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) put(r, c, E(4 - r + c)); break;
        case 6:
            put(3, 0, E(2)); put(2, 0, E(3)); put(3, 1, E(4)); put(1, 0, E(4)); put(2, 1, two(e[4], e[5])); put(0, 0, two(e[4], e[5])); put(3, 2, E(5)); put(1, 1, E(5)); put(2, 2, two(e[5], e[6])); put(0, 1, two(e[5], e[6]));
            put(3, 3, E(6)); put(1, 2, E(6)); put(2, 3, two(e[6], e[7])); put(0, 2, two(e[6], e[7])); put(1, 3, E(7)); put(0, 3, two(e[7], e[8])); break;
        case 7:
            put(0, 0, two(a[0], a[1])); put(1, 0, A(1)); put(2, 0, two(a[1], a[2])); put(0, 1, two(a[1], a[2])); put(1, 1, A(2)); put(3, 0, A(2)); put(2, 1, two(a[2], a[3])); put(0, 2, two(a[2], a[3])); put(3, 1, A(3)); put(1, 2, A(3));
            put(2, 2, two(a[3], a[4])); put(0, 3, two(a[3], a[4])); put(3, 2, A(4)); put(1, 3, A(4)); put(2, 3, A(5)); put(3, 3, A(6)); break;
        case 8:
            put(3, 0, two(e[0], e[1])); put(3, 1, E(1)); put(2, 0, two(e[1], e[2])); put(3, 2, two(e[1], e[2])); put(2, 1, E(2)); put(3, 3, E(2)); put(2, 2, two(e[2], e[3])); put(1, 0, two(e[2], e[3])); put(2, 3, E(3)); put(1, 1, E(3));
            put(1, 2, two(e[3], e[4])); put(0, 0, two(e[3], e[4])); put(1, 3, E(4)); put(0, 1, E(4)); put(0, 2, E(5)); put(0, 3, E(6)); break;
        default:
            put(0, 0, two(l[0], l[1])); put(0, 1, three(l[0], l[1], l[2])); put(0, 2, two(l[1], l[2])); put(1, 0, two(l[1], l[2])); put(0, 3, three(l[1], l[2], l[3])); put(1, 1, three(l[1], l[2], l[3]));
            put(1, 2, two(l[2], l[3])); put(2, 0, two(l[2], l[3])); put(1, 3, three(l[2], l[3], l[3])); put(2, 1, three(l[2], l[3], l[3])); put(2, 2, l[3]); put(2, 3, l[3]); for (int c = 0; c < 4; c++) put(3, c, l[3]);
    }
}
// Smooth the edges between blocks. s: the step across the edge.
static inline int near8(int v) { return v < -128 ? -128 : v > 127 ? 127 : v; }
static inline int away(int a, int b) { return a < b ? b - a : a - b; }
static void smooth(uint8_t* p, int s, int along, int n, int edge, int inner, int high, bool outer, bool simple) {
    for (; n > 0; n--, p += along) {
        int p1 = p[-2 * s], p0 = p[-s], q0 = p[0], q1 = p[s];
        if (away(p0, q0) * 2 + away(p1, q1) / 2 > edge) continue;
        bool rough = true;
        if (!simple) {
            int p3 = p[-4 * s], p2 = p[-3 * s], q2 = p[2 * s], q3 = p[3 * s];
            if (away(p3, p2) > inner || away(p2, p1) > inner || away(p1, p0) > inner || away(q3, q2) > inner || away(q2, q1) > inner || away(q1, q0) > inner) continue;
            rough = away(p1, p0) > high || away(q1, q0) > high;
        }
        p1 -= 128; p0 -= 128; q0 -= 128; q1 -= 128;
        if (!simple && outer && !rough) {
            int w = near8(near8(p1 - q1) + 3 * (q0 - p0)), p2 = p[-3 * s] - 128, q2 = p[2 * s] - 128;
            int a = near8((27 * w + 63) >> 7), b = near8((18 * w + 63) >> 7), c = near8((9 * w + 63) >> 7);
            p[0] = static_cast<uint8_t>(near8(q0 - a) + 128); p[-s] = static_cast<uint8_t>(near8(p0 + a) + 128);
            p[s] = static_cast<uint8_t>(near8(q1 - b) + 128); p[-2 * s] = static_cast<uint8_t>(near8(p1 + b) + 128);
            p[2 * s] = static_cast<uint8_t>(near8(q2 - c) + 128); p[-3 * s] = static_cast<uint8_t>(near8(p2 + c) + 128);
            continue;
        }
        int a = near8((rough || outer ? near8(p1 - q1) : 0) + 3 * (q0 - p0)), f = near8(a + 4) >> 3, e = near8(a + 3) >> 3;
        p[0] = static_cast<uint8_t>(near8(q0 - f) + 128); p[-s] = static_cast<uint8_t>(near8(p0 + e) + 128);
        if (!rough) { a = (f + 1) >> 1; p[s] = static_cast<uint8_t>(near8(q1 - a) + 128); p[-2 * s] = static_cast<uint8_t>(near8(p1 + a) + 128); }
    }
}
static uint32_t* lossy(const uint8_t* d, size_t n, int* pw, int* ph) {
    if (n < 10 || d[0] & 1 || d[3] != 0x9D || d[4] != 1 || d[5] != 0x2A) return nullptr;
    uint32_t first = le24(d) >> 5;
    int w = (d[6] | d[7] << 8) & 0x3FFF, h = (d[8] | d[9] << 8) & 0x3FFF;
    d += 10; n -= 10;
    if (first > n || !w || !h || static_cast<int64_t>(w) * h > MOST) return nullptr;
    *pw = w; *ph = h;
    Lossy* z = static_cast<Lossy*>(kmallocAny(sizeof(Lossy)));
    if (!z) return nullptr;
    memset(static_cast<void*>(z), 0, sizeof(*z));
    z->w = w; z->h = h; z->mw = (w + 15) >> 4; z->mh = (h + 15) >> 4;
    z->stride = z->mw * 16 + 32; z->uvStride = z->mw * 8 + 32;
    size_t ySize = static_cast<size_t>(z->stride) * static_cast<size_t>(z->mh * 16 + 1), uvSize = static_cast<size_t>(z->uvStride) * static_cast<size_t>(z->mh * 8 + 1);
    uint8_t* room = static_cast<uint8_t*>(kmallocAny(ySize + 2 * uvSize));
    z->blocks = static_cast<Block*>(kmallocAny(static_cast<size_t>(z->mw) * static_cast<size_t>(z->mh) * sizeof(Block)));
    z->above = static_cast<uint8_t*>(kmallocAny(static_cast<size_t>(z->mw) * 13));
    uint32_t* out = pixels(w, h);
    bool ok = room && z->blocks && z->above && out;
    Coder c;
    c.begin(d, first);
    int parts = 1, skip = 0;
    uint8_t segProb[3] = {255, 255, 255};
    Coder data[8];
    if (ok) {
        z->y = room + z->stride + 16; z->u = room + ySize + z->uvStride + 16; z->v = z->u + uvSize;
        memset(room, 127, ySize + 2 * uvSize);
        for (int i = 0; i < z->mh * 16; i++) z->y[i * z->stride - 1] = 129;
        for (int i = 0; i < z->mh * 8; i++) z->u[i * z->uvStride - 1] = z->v[i * z->uvStride - 1] = 129;
        c.get(2);
        int quant[4] = {}, strength[4] = {};
        z->segments = c.get(1);
        if (z->segments) {
            z->map = c.get(1);
            if (c.get(1)) { z->absolute = c.get(1); for (int& q : quant) q = c.option(7); for (int& q : strength) q = c.option(6); }
            if (z->map) for (uint8_t& p : segProb) if (c.get(1)) p = static_cast<uint8_t>(c.get(8));
        }
        z->simple = c.get(1);
        int level = c.get(6);
        z->sharp = c.get(3);
        z->deltas = c.get(1);
        if (z->deltas && c.get(1)) for (int i = 0; i < 8; i++) if (c.get(1)) { int v = c.sign(6); if (i == 0) z->refDelta = v; else if (i == 4) z->subDelta = v; }
        parts = 1 << c.get(2);
        int q = c.get(7), more[5];
        for (int& v : more) v = c.option(4);
        for (int s = 0; s < 4; s++) {
            int base = !z->segments ? q : z->absolute ? quant[s] : q + quant[s];
            auto at = [&](int by) { int v = base + by; return v < 0 ? 0 : v > 127 ? 127 : v; };
            int* t = z->step[s];
            t[0] = DC_STEP[at(more[0])]; t[1] = AC_STEP[at(0)];
            t[2] = DC_STEP[at(more[1])] * 2; t[3] = AC_STEP[at(more[2])] * 155 / 100; if (t[3] < 8) t[3] = 8;
            t[4] = DC_STEP[at(more[3])]; if (t[4] > 132) t[4] = 132;
            t[5] = AC_STEP[at(more[4])];
            z->level[s] = !z->segments ? level : z->absolute ? strength[s] : level + strength[s];
            if (z->level[s] < 0) z->level[s] = 0;
            if (z->level[s] > 63) z->level[s] = 63;
        }
        c.get(1);
        for (int i = 0; i < 1056; i++) z->probs[i] = c.bit(UPDATE[i]) ? static_cast<uint8_t>(c.get(8)) : START[i];
        if (c.get(1)) skip = c.get(8);
        const uint8_t *p = d + first, *end = d + n, *table = p;
        if (end - p < 3 * (parts - 1)) ok = false;
        p += 3 * (parts - 1);
        for (int i = 0; ok && i < parts; i++) {
            size_t size = static_cast<size_t>(end - p), said = i + 1 < parts ? le24(table + 3 * i) : size;
            if (said > size) said = size;
            data[i].begin(p, said);
            p += said;
        }
        memset(z->above, 0, static_cast<size_t>(z->mw) * 13);
        memset(static_cast<void*>(z->blocks), 0, static_cast<size_t>(z->mw) * static_cast<size_t>(z->mh) * sizeof(Block)); // rows that are missing stay so
    }
    int16_t co[25 * 16];
    for (int my = 0; ok && my < z->mh; my++) {
        uint8_t left[13] = {};
        Coder& t = data[my & (parts - 1)];
        interruptRequested();
        if (c.p > c.end + 16) { ok = my > 0; break; } // cut off: what is there is shown
        for (int mx = 0; mx < z->mw; mx++) {
            Block& b = z->blocks[my * z->mw + mx];
            uint8_t *up = z->above + mx * 13, sub[16];
            b.segment = 0;
            if (z->map) b.segment = static_cast<uint8_t>(c.bit(segProb[0]) ? 2 + c.bit(segProb[2]) : c.bit(segProb[1]));
            bool empty = skip && c.bit(skip);
            b.subs = !c.bit(145);
            if (b.subs) for (int i = 0; i < 16; i++) {
                const uint8_t* p = SUBMODES + (i < 4 ? up[9 + i] : sub[i - 4]) * 90 + (i & 3 ? sub[i - 1] : left[9 + (i >> 2)]) * 9;
                sub[i] = static_cast<uint8_t>(!c.bit(p[0]) ? 0 : !c.bit(p[1]) ? 1 : !c.bit(p[2]) ? 2 : !c.bit(p[3]) ? (!c.bit(p[4]) ? 3 : 5 + c.bit(p[5])) : !c.bit(p[6]) ? 4 : !c.bit(p[7]) ? 7 : 8 + c.bit(p[8]));
            } else {
                b.mode = static_cast<uint8_t>(!c.bit(156) ? c.bit(163) : 2 + c.bit(128));
                static const uint8_t SAME[4] = {0, 2, 3, 1};
                memset(sub, SAME[b.mode], 16);
            }
            for (int i = 0; i < 4; i++) { up[9 + i] = sub[12 + i]; left[9 + i] = sub[i * 4 + 3]; }
            b.uv = static_cast<uint8_t>(!c.bit(142) ? 0 : !c.bit(114) ? 1 : 2 + c.bit(183));
            const int* step = z->step[b.segment];
            uint32_t some = 0; // blocks with coefficients
            memset(co, 0, sizeof(co));
            if (empty) { for (int i = 0; i < 8; i++) up[i] = left[i] = 0; if (!b.subs) up[8] = left[8] = 0; }
            else {
                int kind = 3, from = 0;
                if (!b.subs) {
                    int k = coefficients(t, z->probs + 264, up[8] + left[8], 0, step + 2, co + 384);
                    up[8] = left[8] = k > 0;
                    if (k) { whole(co + 384, co); some |= 1u << 24; }
                    kind = 0; from = 1;
                }
                for (int i = 0; i < 24; i++) {
                    int x = i < 16 ? i & 3 : (i & 1) + (i < 20 ? 4 : 6), y = i < 16 ? i >> 2 : (i >> 1 & 1) + (i < 20 ? 4 : 6);
                    int k = coefficients(t, z->probs + 264 * (i < 16 ? kind : 2), up[x] + left[y], i < 16 ? from : 0, step + (i < 16 ? 0 : 4), co + i * 16);
                    up[x] = left[y] = k > 0;
                    if (k) some |= 1u << i;
                }
            }
            b.full = some != 0;
            uint8_t *y = z->y + my * 16 * z->stride + mx * 16, *u = z->u + my * 8 * z->uvStride + mx * 8, *v = z->v + my * 8 * z->uvStride + mx * 8;
            if (b.subs) {
                uint8_t extra[4];
                const uint8_t* a = y - z->stride;
                if (my && mx + 1 == z->mw) memset(extra, a[15], 4); else memcpy(extra, a + 16, 4);
                for (int i = 0; i < 16; i++) {
                    uint8_t* q = y + (i >> 2) * 4 * z->stride + (i & 3) * 4, top[8];
                    memcpy(top, q - z->stride, 8);
                    if ((i & 3) == 3) memcpy(top + 4, extra, 4);
                    predictSmall(q, z->stride, top, sub[i]);
                    if (some >> i & 1) addBlock(co + i * 16, q, z->stride);
                }
            } else {
                predict(y, z->stride, 16, b.mode, my > 0, mx > 0);
                for (int i = 0; i < 16; i++) if (some >> i & 1 || co[i * 16]) addBlock(co + i * 16, y + (i >> 2) * 4 * z->stride + (i & 3) * 4, z->stride);
            }
            predict(u, z->uvStride, 8, b.uv, my > 0, mx > 0);
            predict(v, z->uvStride, 8, b.uv, my > 0, mx > 0);
            for (int i = 16; i < 24; i++) if (some >> i & 1) addBlock(co + i * 16, (i < 20 ? u : v) + (i >> 1 & 1) * 4 * z->uvStride + (i & 1) * 4, z->uvStride);
        }
    }
    if (ok) for (int my = 0; my < z->mh; my++) for (int mx = 0; mx < z->mw; mx++) {
        const Block& b = z->blocks[my * z->mw + mx];
        int l = z->level[b.segment];
        if (z->deltas) { l += z->refDelta; if (b.subs) l += z->subDelta; l = l < 0 ? 0 : l > 63 ? 63 : l; }
        if (!l) continue;
        int in = l;
        if (z->sharp) { in >>= z->sharp > 4 ? 2 : 1; if (in > 9 - z->sharp) in = 9 - z->sharp; }
        if (in < 1) in = 1;
        int high = l >= 40 ? 2 : l >= 15 ? 1 : 0, outer = (l + 2) * 2 + in, inner = l * 2 + in, s = z->stride, us = z->uvStride;
        bool all = b.full || b.subs;
        uint8_t *y = z->y + my * 16 * s + mx * 16, *u = z->u + my * 8 * us + mx * 8, *v = z->v + my * 8 * us + mx * 8;
        for (int turn = 0; turn < 2; turn++) { // edges that stand, edges that lie
            int across = turn ? s : 1, along = turn ? 1 : s, ua = turn ? us : 1, ub = turn ? 1 : us;
            if (turn ? my : mx) {
                smooth(y, across, along, 16, outer, in, high, true, z->simple);
                if (!z->simple) { smooth(u, ua, ub, 8, outer, in, high, true, false); smooth(v, ua, ub, 8, outer, in, high, true, false); }
            }
            if (!all) continue;
            for (int i = 4; i < 16; i += 4) smooth(y + i * across, across, along, 16, inner, in, high, false, z->simple);
            if (!z->simple) { smooth(u + 4 * ua, ua, ub, 8, inner, in, high, false, false); smooth(v + 4 * ua, ua, ub, 8, inner, in, high, false, false); }
        }
    }
    if (ok) for (int j = 0; j < h; j++) { // colours: between the four nearest ones
        const uint8_t *y = z->y + j * z->stride;
        int near = j >> 1, far = j & 1 ? near + 1 : near - 1, uh = (h + 1) >> 1, uw = (w + 1) >> 1;
        if (far < 0 || far >= uh) far = near;
        const uint8_t *u0 = z->u + near * z->uvStride, *u1 = z->u + far * z->uvStride, *v0 = z->v + near * z->uvStride, *v1 = z->v + far * z->uvStride;
        uint32_t* o = out + static_cast<size_t>(j) * static_cast<size_t>(w);
        for (int i = 0; i < w; i++) {
            int a = i >> 1, b = i & 1 ? a + 1 : a - 1;
            if (b < 0 || b >= uw) b = a;
            int u = (9 * u0[a] + 3 * u0[b] + 3 * u1[a] + u1[b] + 8) >> 4, v = (9 * v0[a] + 3 * v0[b] + 3 * v1[a] + v1[b] + 8) >> 4, l = y[i] * 19077 >> 8;
            o[i] = 0xFF000000 | static_cast<uint32_t>(clamp8((l + (v * 26149 >> 8) - 14234) >> 6)) << 16 | static_cast<uint32_t>(clamp8((l - (u * 6419 >> 8) - (v * 13320 >> 8) + 8708) >> 6)) << 8 | clamp8((l + (u * 33050 >> 8) - 17685) >> 6);
        }
    }
    if (!ok) { kfree(out); out = nullptr; }
    kfree(room); kfree(z->blocks); kfree(z->above); kfree(z);
    return out;
}
static bool readAlpha(const uint8_t* d, size_t n, uint32_t* px, int w, int h) {
    if (n < 2) return false;
    int how = d[0] & 3, filter = d[0] >> 2 & 3;
    size_t size = static_cast<size_t>(w) * static_cast<size_t>(h);
    uint32_t* own = nullptr;
    bool clear;
    if (how == 1) { int a = w, b = h; own = lossless(d + 1, n - 1, &a, &b, true, &clear); if (!own) return false; } else if (how || n - 1 < size) return false;
    uint8_t *line = static_cast<uint8_t*>(kmallocAny(static_cast<size_t>(w) * 2)), *before = line + w;
    if (!line) { kfree(own); return false; }
    for (int y = 0; y < h; y++) {
        size_t row = static_cast<size_t>(y) * static_cast<size_t>(w);
        for (int x = 0; x < w; x++) {
            size_t i = row + static_cast<size_t>(x);
            int v = own ? static_cast<int>(own[i] >> 8 & 255) : d[1 + i], p = 0;
            if (filter) {
                if (!x && !y) p = 0;
                else if (!y) p = line[x - 1];
                else if (!x) p = before[0];
                else p = filter == 1 ? line[x - 1] : filter == 2 ? before[x] : clamp8(line[x - 1] + before[x] - before[x - 1]);
            }
            line[x] = static_cast<uint8_t>(v + p);
            px[i] = (px[i] & 0xFFFFFF) | static_cast<uint32_t>(line[x]) << 24;
        }
        memcpy(before, line, static_cast<size_t>(w));
    }
    kfree(line); kfree(own);
    return true;
}

Picture32* decodeWebp(const uint8_t* d, size_t n, const char** problem) {
    *problem = "the picture is broken";
    size_t size = le32(d + 4) + 8ull < n ? le32(d + 4) + 8 : n, at = 12;
    uint32_t* px = nullptr;
    int w = 0, h = 0, wide = 0, high = 0, x = 0, y = 0;
    const uint8_t* alpha = nullptr;
    size_t alphaLen = 0;
    bool clear = false;
    while (!px && at + 8 <= size) {
        const uint8_t *id = d + at, *p = id + 8;
        size_t len = le32(id + 4), room = size - at - 8;
        if (len > room) len = room;
        if (memcmp(id, "VP8X", 4) == 0 && len >= 10) { wide = static_cast<int>(le24(p + 4)) + 1; high = static_cast<int>(le24(p + 7)) + 1; }
        else if (memcmp(id, "ANMF", 4) == 0 && len >= 16) { x = static_cast<int>(le24(p)) * 2; y = static_cast<int>(le24(p + 3)) * 2; at += 24; continue; } // the first picture of several: go on inside
        else if (memcmp(id, "ALPH", 4) == 0) { alpha = p; alphaLen = len; }
        else if (memcmp(id, "VP8L", 4) == 0) px = lossless(p, len, &w, &h, false, &clear);
        else if (memcmp(id, "VP8 ", 4) == 0) { px = lossy(p, len, &w, &h); if (px && alpha) clear = readAlpha(alpha, alphaLen, px, w, h); }
        if (len == room) break;
        at += 8 + len + (len & 1);
    }
    if (!px) return nullptr;
    if (!clear) for (size_t i = 0; i < static_cast<size_t>(w) * static_cast<size_t>(h); i++) px[i] |= 0xFF000000;
    if (wide && high && (x || y || wide != w || high != h)) { // a part of a larger one
        uint32_t* all = pixels(wide, high);
        if (!all) { kfree(px); return nullptr; }
        memset(all, 0, static_cast<size_t>(wide) * static_cast<size_t>(high) * 4);
        for (int j = 0; j < h && j + y < high; j++) for (int i = 0; i < w && i + x < wide; i++) all[static_cast<size_t>(j + y) * static_cast<size_t>(wide) + static_cast<size_t>(i + x)] = px[static_cast<size_t>(j) * static_cast<size_t>(w) + static_cast<size_t>(i)];
        kfree(px);
        px = all; w = wide; h = high; clear = true;
    }
    Picture32* out = static_cast<Picture32*>(kmallocAny(sizeof(Picture32)));
    if (!out) { kfree(px); return nullptr; }
    *out = Picture32();
    out->px = px; out->w = out->ownW = w; out->h = out->ownH = h; out->clear = clear;
    *problem = nullptr;
    return out;
}
