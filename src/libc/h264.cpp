// H.264 pictures (Baseline, Main and High, whole frames of 8 bits, colours at half size).
#include <heap.hpp>
#include <media.hpp>
#include <string.hpp>
#include "h264_tables.inc"

static inline uint8_t clamp8(int v) { return static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v); }
static inline int least(int a, int b) { return a < b ? a : b; }
static inline int most(int a, int b) { return a > b ? a : b; }
static inline int size(int a) { return a < 0 ? -a : a; }
static inline int between(int a, int v, int b) { return v < a ? a : v > b ? b : v; }
static inline int median(int a, int b, int c) { return a > b ? (b > c ? b : a > c ? c : a) : (a > c ? a : b > c ? c : b); }

namespace { // other files have one of the same name
struct Bits {
    const uint8_t* d;
    size_t n, at; // at: in bits
    uint32_t peek(int k) const { // up to 25
        uint32_t v = 0;
        size_t b = at >> 3;
        for (size_t i = 0; i < 4; i++) v = v << 8 | (b + i < n ? d[b + i] : 0);
        return v << (at & 7) >> (32 - k);
    }
    uint32_t get(int k) { if (!k) return 0; if (k > 24) { uint32_t h = get(k - 16); return h << 16 | get(16); } uint32_t v = peek(k); at += static_cast<size_t>(k); return v; }
    bool bit() { return get(1); }
    uint32_t ue() { int z = 0; while (z < 32 && at < n * 8 && !bit()) z++; return z ? (z > 31 ? 0xFFFFFFFE : (1u << z) - 1 + get(z)) : 0; }
    int32_t se() { uint32_t v = ue(); return v & 1 ? static_cast<int32_t>((v >> 1) + 1) : -static_cast<int32_t>(v >> 1); }
    bool over() const { return at > n * 8; }
    bool more() const { // something before the closing bit
        if (at >= n * 8) return false;
        size_t e = n;
        while (e && !d[e - 1]) e--;
        if (!e) return false;
        return at < e * 8 - 1 - static_cast<size_t>(__builtin_ctz(d[e - 1]));
    }
};
}

struct Mv { int16_t x, y; };
namespace { // other files have one of the same name
struct Frame {
    VideoFrame f;
    uint8_t *room, *plane[3];  // plane: from the corner; f shows only what is meant to be seen
    Mv* mv[2];                  // 16 for each macroblock, line by line
    int32_t* ref[2];            // 4 for each: the id of the picture, -1: none
    int8_t* refIdx[2];
    int32_t id, poc, number, wrapped, longIndex;
    uint8_t use;                // 0 none, 1 short, 2 long
    bool busy;
};
}
namespace { // other files have one of the same name
struct Sps {
    bool there, deltaZero, frames, direct8, crop;
    int profile, chroma, frameBits, pocKind, pocBits, refs, mw, mh, left, right, top, bottom, offsetNonRef, offsetTop, cycle;
    int32_t offsets[256];
    bool lists;
    uint8_t four[6][16], eight[2][64];
};
}
struct Pps {
    bool there, cabac, pocMore, weighted, control, constrained, redundant, eight, lists;
    int sps, bi, qp, chroma[2], refs[2];
    uint8_t four[6][16], big[2][64];
};
enum : uint8_t { M_NONE, M_I4, M_I8, M_I16, M_PCM, M_P, M_B };
struct Mb {
    int32_t slice;              // -1: not there yet
    uint8_t kind, cbp, chroma;  // cbp: 4 bits for brightness, 2 for colours
    int8_t qp;
    bool skip, eight, direct;   // direct: as a whole
    uint8_t dc;                 // bits: which DC blocks had something
    uint16_t some;              // blocks with coefficients
    uint8_t nz[24];
    int8_t modes[16];
    uint8_t above0[2];          // per list, 4 bits: reference index above 0
    uint8_t mvd[2][16][2];
};
struct SliceInfo { int8_t off, alpha, beta; };
struct Cabac {
    const uint8_t *p, *end;
    uint64_t v;
    uint32_t range;
    int bits;
};
struct Weight { int16_t w[3], o[3]; };
struct H264 {
    Sps sps[32];
    Pps pps[64];
    int lengthSize;
    const char* problem;
    int mw, mh, onSps;
    Frame frames[34];
    Frame *now, *lists[2][33];
    int counts[2];
    Mb* mbs;
    SliceInfo* slices;
    int sliceCount;
    uint32_t four[6][6][16], eight[2][6][64]; // the steps
    uint16_t token[4][128];
    uint8_t zeros[18][512], run[7][8];
    uint8_t* raw;
    size_t rawCap;
    // the slice
    const Sps* s;
    const Pps* p;
    int kind, qp, lastDelta, slice, initIdc, refIdc;
    bool spatial, intraOnly;
    Bits b;
    Cabac c;
    uint8_t states[1024];       // state << 1 | more likely bit
    int weightY, weightC, weightKind;
    Weight weights[2][33];
    int16_t implicit[33][33];
    int scale[33];
    int32_t ids[2][33];
    // picture order
    int32_t pocHigh, pocLow, frameOffset, lastNumber, nextId;
    bool lastFive;
    // the macroblock
    int x, y, at;
    Mb *m, *a, *up, *upRight, *upLeft;
    int8_t refs[2][4];
    int32_t co[384];
    uint32_t blocks;            // blocks with something to add
    uint8_t tmp[2][3][256];
};

// ---------------------------------------------------------------------------
// Reading
// ---------------------------------------------------------------------------
static inline void refill(Cabac& c) { while (c.bits <= 40) { c.v = c.v << 8 | (c.p < c.end ? *c.p : 0); c.p++; c.bits += 8; } }
static void cabacStart(Cabac& c, const uint8_t* p, const uint8_t* end) { c.p = p; c.end = end; c.v = 0; c.bits = -9; c.range = 510; refill(c); }
static inline int decide(H264& d, int ctx) {
    Cabac& c = d.c;
    uint8_t& s = d.states[ctx];
    uint32_t lps = LPS[(s >> 1) * 4 + (c.range >> 6 & 3)];
    c.range -= lps;
    uint64_t big = static_cast<uint64_t>(c.range) << c.bits;
    int bit = s & 1;
    if (c.v < big) { if (s < 124) s = static_cast<uint8_t>(s + 2); if (c.range >= 256) return bit; }
    else {
        c.v -= big;
        c.range = lps;
        if (s < 2) s ^= 1;
        s = static_cast<uint8_t>(NEXT_LPS[s >> 1] << 1 | (s & 1));
        bit ^= 1;
    }
    int shift = __builtin_clz(c.range) - 23;
    c.range <<= shift;
    c.bits -= shift;
    if (c.bits < 0) refill(c);
    return bit;
}
static inline int plain(H264& d) { // an even chance
    Cabac& c = d.c;
    if (--c.bits < 0) refill(c);
    uint64_t big = static_cast<uint64_t>(c.range) << c.bits;
    if (c.v < big) return 0;
    c.v -= big;
    return 1;
}
static bool closing(H264& d) {
    Cabac& c = d.c;
    c.range -= 2;
    if (c.v >= static_cast<uint64_t>(c.range) << c.bits) return true;
    if (c.range < 256) { c.range <<= 1; if (--c.bits < 0) refill(c); }
    return false;
}
static void lookups(H264& d) {
    for (int z = 0; z < 4; z++) for (int i = 0; i < 68; i++) {
        int len = TOKEN_LEN[z * 68 + i];
        if (!len) continue;
        uint32_t code = static_cast<uint32_t>(TOKEN_CODE[z * 68 + i]) << (16 - len); // zeros in front, then up to three bits after the first one
        int lead = code ? __builtin_clz(code) - 16 : len, rest = code ? len - lead - 1 : 0;
        if (rest > 3 || lead > 15) continue;
        uint32_t tail = code ? (code << (lead + 1) & 0xFFFF) >> 13 : 0;
        for (uint32_t k = 0; k < (code ? 8u >> rest : 8u); k++) d.token[z][static_cast<uint32_t>(lead) * 8 + ((tail | k) & 7)] = static_cast<uint16_t>(len << 8 | i);
        if (!code) for (int l = lead; l < 16; l++) for (int k = 0; k < 8; k++) if (!d.token[z][l * 8 + k]) d.token[z][l * 8 + k] = static_cast<uint16_t>(len << 8 | i);
    }
    for (int z = 0; z < 18; z++) for (int i = 0; i < 16; i++) {
        int len = ZEROS_LEN[z * 16 + i];
        if (len) for (int k = 0; k < 512 >> len; k++) d.zeros[z][(ZEROS_CODE[z * 16 + i] << (9 - len)) + k] = static_cast<uint8_t>(len << 4 | i);
    }
    static const uint8_t RUN_LEN[42] = {1, 1, 0, 0, 0, 0, 0, 1, 2, 2, 0, 0, 0, 0, 2, 2, 2, 2, 0, 0, 0, 2, 2, 2, 3, 3, 0, 0, 2, 2, 3, 3, 3, 3, 0, 2, 3, 3, 3, 3, 3, 3};
    static const uint8_t RUN_CODE[42] = {1, 0, 0, 0, 0, 0, 0, 1, 1, 0, 0, 0, 0, 0, 3, 2, 1, 0, 0, 0, 0, 3, 2, 1, 1, 0, 0, 0, 3, 2, 3, 2, 1, 0, 0, 3, 0, 1, 3, 2, 5, 4};
    for (int z = 0; z < 6; z++) for (int i = 0; i < 7; i++) { int len = RUN_LEN[z * 7 + i]; if (len) for (int k = 0; k < 8 >> len; k++) d.run[z][(RUN_CODE[z * 7 + i] << (3 - len)) + k] = static_cast<uint8_t>(len << 4 | i); }
}

static void readList(Bits& b, uint8_t* out, int n, const uint8_t* before, const uint8_t* standard) {
    if (!b.bit()) { memcpy(out, before, static_cast<size_t>(n)); return; }
    int last = 8, next = 8;
    for (int i = 0; i < n; i++) {
        if (next) { next = (last + b.se()) & 255; if (!i && !next) { memcpy(out, standard, static_cast<size_t>(n)); return; } }
        out[i] = static_cast<uint8_t>(next ? next : last);
        last = out[i];
    }
}
static void readLists(Bits& b, uint8_t four[6][16], uint8_t eight[2][64], int eights, const uint8_t (*from4)[16], const uint8_t (*from8)[64]) {
    for (int i = 0; i < 6; i++) { const uint8_t* standard = i < 3 ? FLAT4I : FLAT4P; readList(b, four[i], 16, i % 3 ? four[i - 1] : from4 ? from4[i] : standard, standard); }
    for (int i = 0; i < 2; i++) { const uint8_t *standard = i ? FLAT8P : FLAT8I, *before = from8 ? from8[i] : standard; if (i < eights) readList(b, eight[i], 64, before, standard); else memcpy(eight[i], before, 64); }
}
static bool readSps(H264& d, Bits b) {
    int profile = static_cast<int>(b.get(8));
    b.get(16);
    uint32_t id = b.ue();
    if (id > 31) return false;
    Sps s;
    memset(static_cast<void*>(&s), 0, sizeof(s));
    s.profile = profile;
    s.chroma = 1;
    memset(s.four, 16, sizeof(s.four)); memset(s.eight, 16, sizeof(s.eight));
    if (profile == 100 || profile == 110 || profile == 122 || profile == 244 || profile == 44 || profile == 83 || profile == 86 || profile == 118 || profile == 128) {
        s.chroma = static_cast<int>(b.ue());
        if (s.chroma != 1) { d.problem = "a video with this kind of colours cannot be played"; return false; }
        uint32_t deep = b.ue(); deep |= b.ue();
        if (deep || b.bit()) { d.problem = "a video with more than 8 bits cannot be played"; return false; }
        s.lists = b.bit();
        if (s.lists) readLists(b, s.four, s.eight, 2, nullptr, nullptr);
    }
    s.frameBits = static_cast<int>(b.ue()) + 4;
    s.pocKind = static_cast<int>(b.ue());
    if (s.pocKind == 0) s.pocBits = static_cast<int>(b.ue()) + 4;
    else if (s.pocKind == 1) {
        s.deltaZero = b.bit(); s.offsetNonRef = b.se(); s.offsetTop = b.se();
        s.cycle = static_cast<int>(b.ue());
        if (s.cycle > 255) return false;
        for (int i = 0; i < s.cycle; i++) s.offsets[i] = b.se();
    }
    s.refs = static_cast<int>(b.ue());
    b.bit();
    s.mw = static_cast<int>(b.ue()) + 1; s.mh = static_cast<int>(b.ue()) + 1;
    s.frames = b.bit();
    if (!s.frames) { d.problem = "an interlaced video cannot be played"; return false; }
    s.direct8 = b.bit();
    if (b.bit()) { s.left = static_cast<int>(b.ue()) * 2; s.right = static_cast<int>(b.ue()) * 2; s.top = static_cast<int>(b.ue()) * 2; s.bottom = static_cast<int>(b.ue()) * 2; }
    if (b.over() || s.frameBits > 16 || s.pocBits > 16 || s.pocKind > 2 || s.refs > 16 || s.mw < 1 || s.mh < 1 || s.mw > 256 || s.mh > 256 || s.left < 0 || s.right < 0 || s.top < 0 || s.bottom < 0 || s.left + s.right >= s.mw * 16 || s.top + s.bottom >= s.mh * 16) return false;
    s.there = true;
    d.sps[id] = s;
    return true;
}
static bool readPps(H264& d, Bits b) {
    uint32_t id = b.ue(), sps = b.ue();
    if (id > 63 || sps > 31 || !d.sps[sps].there) return false;
    Pps p;
    memset(static_cast<void*>(&p), 0, sizeof(p));
    p.sps = static_cast<int>(sps);
    p.cabac = b.bit(); p.pocMore = b.bit();
    if (b.ue()) { d.problem = "a video of this kind cannot be played"; return false; }
    for (int& r : p.refs) { r = static_cast<int>(b.ue()) + 1; if (r < 1 || r > 32) return false; }
    p.weighted = b.bit(); p.bi = static_cast<int>(b.get(2));
    p.qp = 26 + b.se(); b.se();
    p.chroma[0] = p.chroma[1] = b.se();
    p.control = b.bit(); p.constrained = b.bit(); p.redundant = b.bit();
    const Sps& s = d.sps[sps];
    memcpy(p.four, s.four, sizeof(p.four)); memcpy(p.big, s.eight, sizeof(p.big));
    if (b.more()) {
        p.eight = b.bit();
        p.lists = b.bit();
        if (p.lists) readLists(b, p.four, p.big, p.eight ? 2 : 0, s.lists ? s.four : nullptr, s.lists ? s.eight : nullptr);
        p.chroma[1] = b.se();
    }
    if (b.over() || p.qp < 0 || p.qp > 51 || size(p.chroma[0]) > 12 || size(p.chroma[1]) > 12) return false;
    p.there = true;
    d.pps[id] = p;
    return true;
}

// ---------------------------------------------------------------------------
// Pictures kept for reference
// ---------------------------------------------------------------------------
static void freeFrame(Frame& f) { kfree(f.room); kfree(f.mv[0]); kfree(f.ref[0]); kfree(f.refIdx[0]); memset(static_cast<void*>(&f), 0, sizeof(f)); }
static bool sized(H264& d, const Sps& s, int id) {
    if (d.mbs && d.mw == s.mw && d.mh == s.mh) { d.onSps = id; return true; }
    for (Frame& f : d.frames) { if (f.f.held) { d.problem = "the picture changed its size"; return false; } freeFrame(f); }
    kfree(d.mbs); kfree(d.slices);
    d.mw = s.mw; d.mh = s.mh; d.onSps = id;
    size_t n = static_cast<size_t>(d.mw) * static_cast<size_t>(d.mh);
    d.mbs = static_cast<Mb*>(kmallocAny(n * sizeof(Mb)));
    d.slices = static_cast<SliceInfo*>(kmallocAny(n * sizeof(SliceInfo)));
    if (!d.mbs || !d.slices) { d.problem = "there is not enough memory"; kfree(d.mbs); d.mbs = nullptr; return false; }
    return true;
}
static Frame* newFrame(H264& d) {
    for (Frame& f : d.frames) {
        if (f.busy && (f.use || f.f.held)) continue;
        if (!f.room) {
            size_t n = static_cast<size_t>(d.mw) * static_cast<size_t>(d.mh);
            f.f.stride = d.mw * 16; f.f.half = d.mw * 8;
            f.room = static_cast<uint8_t*>(kmallocAny(n * 384 + 64));
            f.mv[0] = static_cast<Mv*>(kmallocAny(n * 32 * sizeof(Mv)));
            f.ref[0] = static_cast<int32_t*>(kmallocAny(n * 8 * sizeof(int32_t)));
            f.refIdx[0] = static_cast<int8_t*>(kmallocAny(n * 8));
            if (!f.room || !f.mv[0] || !f.ref[0] || !f.refIdx[0]) { freeFrame(f); d.problem = "there is not enough memory"; return nullptr; }
            memset(f.room, 128, n * 384);
            f.mv[1] = f.mv[0] + n * 16; f.ref[1] = f.ref[0] + n * 4; f.refIdx[1] = f.refIdx[0] + n * 4;
        }
        f.busy = true;
        f.use = 0;
        f.id = d.nextId++;
        return &f;
    }
    d.problem = "too many pictures are held";
    return nullptr;
}
static void slide(H264& d) {
    int n = 0;
    Frame* old = nullptr;
    for (Frame& f : d.frames) if (f.use) { n++; if (f.use == 1 && (!old || f.wrapped < old->wrapped)) old = &f; }
    if (n >= most(d.s->refs, 1) && old) old->use = 0;
}
static bool makeLists(H264& d, int number, int32_t poc) { // before changes the stream asks for
    Frame *shorts[34], *longs[34];
    int n = 0, k = 0, top = 1 << d.s->frameBits;
    for (Frame& f : d.frames) {
        if (&f == d.now) continue;
        if (f.use == 1) { f.wrapped = f.number > number ? f.number - top : f.number; shorts[n++] = &f; } else if (f.use == 2) longs[k++] = &f;
    }
    auto sort = [](Frame** v, int count, auto before) { for (int i = 1; i < count; i++) for (int j = i; j > 0 && before(v[j], v[j - 1]); j--) { Frame* t = v[j]; v[j] = v[j - 1]; v[j - 1] = t; } };
    sort(longs, k, [](Frame* a, Frame* b) { return a->longIndex < b->longIndex; });
    memset(d.lists, 0, sizeof(d.lists));
    if (d.kind == 0) {
        sort(shorts, n, [](Frame* a, Frame* b) { return a->wrapped > b->wrapped; });
        for (int i = 0; i < n + k && i < 32; i++) d.lists[0][i] = i < n ? shorts[i] : longs[i - n];
    } else for (int l = 0; l < 2; l++) {
        sort(shorts, n, [&](Frame* a, Frame* b) { bool x = l ? a->poc > poc : a->poc < poc, y = l ? b->poc > poc : b->poc < poc; if (x != y) return x; return (a->poc > b->poc) == ((l == 0) == x); });
        for (int i = 0; i < n + k && i < 32; i++) d.lists[l][i] = i < n ? shorts[i] : longs[i - n];
        if (l && n + k > 1) { bool same = true; for (int i = 0; i < n + k; i++) if (d.lists[0][i] != d.lists[1][i]) same = false; if (same) { Frame* t = d.lists[1][0]; d.lists[1][0] = d.lists[1][1]; d.lists[1][1] = t; } }
    }
    return n + k > 0;
}
static bool reorder(H264& d, Bits& b, int l, int number) {
    if (!b.bit()) return true;
    int top = 1 << d.s->frameBits, guess = number, at = 0;
    for (int turns = 0; turns < 70; turns++) {
        uint32_t what = b.ue();
        if (what == 3) return true;
        if (what > 2 || at >= d.counts[l]) return false;
        int v = static_cast<int>(b.ue());
        Frame* f = nullptr;
        if (what < 2) {
            guess += what ? v + 1 : -(v + 1);
            if (guess < 0) guess += top;
            if (guess >= top) guess -= top;
            int want = guess > number ? guess - top : guess;
            for (Frame& x : d.frames) if (&x != d.now && x.use == 1 && x.wrapped == want) f = &x;
        } else for (Frame& x : d.frames) if (&x != d.now && x.use == 2 && x.longIndex == v) f = &x;
        if (!f) continue; // lost: what is there stays
        for (int i = d.counts[l]; i > at; i--) d.lists[l][i] = d.lists[l][i - 1];
        d.lists[l][at++] = f;
        int to = at;
        for (int i = at; i <= d.counts[l]; i++) if (d.lists[l][i] != f) d.lists[l][to++] = d.lists[l][i];
        if (to <= d.counts[l]) d.lists[l][to] = nullptr;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Coefficients
// ---------------------------------------------------------------------------
static inline void put(H264& d, int block, int spot, int level, uint32_t step, int shift, int off) { // off: how far to the right for the smallest steps
    int64_t v = static_cast<int64_t>(level) * static_cast<int32_t>(step);
    v = shift >= off ? v * (1 << (shift - off)) : (v + (1 << (off - shift - 1))) >> (off - shift);
    d.co[block * 16 + spot] = static_cast<int32_t>(v < -262144 ? -262144 : v > 262144 ? 262144 : v);
}
enum { C_DC, C_AC, C_FOUR, C_CDC, C_CAC, C_EIGHT }; // what a block is
struct Put { int block, part, plane; }; // part: of an 8x8 one, which of four, or -1
static void level(H264& d, int cat, const Put& p, int i, int v, int qp, const uint32_t* step) {
    switch (cat) {
        case C_DC: d.co[ZIG4[i]] = v; break;                  // gathered in front, spread later
        case C_AC: case C_CAC: put(d, p.block, ZIG4[i + 1], v, step[ZIG4[i + 1]], qp / 6, 4); break;
        case C_FOUR: put(d, p.block, ZIG4[i], v, step[ZIG4[i]], qp / 6, 4); break;
        case C_CDC: d.co[p.block * 16 + i * 16] = v; break;
        default: put(d, p.block, ZIG8[i], v, step[ZIG8[i]], qp / 6, 6);
    }
}
static const uint8_t MOST[6] = {16, 15, 16, 4, 15, 64};
static int cabacBlock(H264& d, int cat, const Put& p, int seenCtx, int qp, const uint32_t* step) { // returns how many
    static const uint16_t SEEN[5] = {85, 89, 93, 97, 101}, SOME[6] = {105, 120, 134, 149, 152, 402}, LAST[6] = {166, 181, 195, 210, 213, 417}, ABS[6] = {227, 237, 247, 257, 266, 426};
    if (cat != C_EIGHT && !decide(d, SEEN[cat] + seenCtx)) return 0;
    int some = SOME[cat], last = LAST[cat], abs = ABS[cat], n = MOST[cat], count = 0;
    uint8_t at[64];
    int i = 0;
    for (; i < n - 1; i++) {
        int a = cat == C_EIGHT ? SOME8[i] : cat == C_CDC ? least(i, 2) : i, b = cat == C_EIGHT ? LAST8[i] : cat == C_CDC ? least(i, 2) : i;
        if (!decide(d, some + a)) continue;
        at[count++] = static_cast<uint8_t>(i);
        if (decide(d, last + b)) break;
    }
    if (i == n - 1) at[count++] = static_cast<uint8_t>(i);
    int ones = 1, more = 0; // ones: 1 + how many were 1, until a larger one comes
    for (int k = count - 1; k >= 0; k--) {
        int v = 1;
        if (decide(d, abs + (more ? 0 : least(4, ones)))) {
            int ctx = abs + 5 + least(4 - (cat == C_CDC), more);
            v = 2;
            while (v < 15 && decide(d, ctx)) v++;
            if (v == 15) {
                int e = 0;
                while (e < 20 && plain(d)) { v += 1 << e; e++; }
                while (e--) v += plain(d) << e;
            }
            more++;
        } else ones++;
        if (plain(d)) v = -v;
        level(d, cat, p, at[k], v, qp, step);
    }
    return count;
}
static int cavlcBlock(H264& d, int cat, const Put& p, int near, int qp, const uint32_t* step) { // near: how many the neighbours have; -1: colours' DC
    Bits& b = d.b;
    int n = p.part >= 0 ? 16 : MOST[cat], token;
    if (near >= 8) { token = static_cast<int>(b.get(6)); token = token == 3 ? 0 : token + 4; }
    else {
        uint32_t v = b.peek(16);
        int lead = v ? __builtin_clz(v) - 16 : 15;
        uint16_t t = d.token[near < 0 ? 3 : near < 2 ? 0 : near < 4 ? 1 : 2][static_cast<uint32_t>(lead) * 8 + ((v << (lead + 1) & 0xFFFF) >> 13)];
        if (!t) { b.at = b.n * 8 + 1; return 0; }
        b.at += t >> 8;
        token = t & 255;
    }
    int count = token >> 2, ones = token & 3;
    if (!count) return 0;
    if (count > n) { b.at = b.n * 8 + 1; return 0; }
    int levels[16], suffix = count > 10 && ones < 3 ? 1 : 0;
    for (int i = 0; i < count; i++) {
        if (i < ones) { levels[i] = b.bit() ? -1 : 1; continue; }
        int prefix = 0;
        while (prefix < 25 && !b.bit()) { prefix++; if (b.over()) return 0; }
        int code = least(15, prefix) << suffix;
        int bits = prefix == 14 && !suffix ? 4 : prefix >= 15 ? prefix - 3 : suffix;
        if (bits) code += static_cast<int>(b.get(bits));
        if (prefix >= 15 && !suffix) code += 15;
        if (prefix >= 16) code += (1 << (prefix - 3)) - 4096;
        if (i == ones && ones < 3) code += 2;
        levels[i] = code & 1 ? (-code - 1) >> 1 : (code + 2) >> 1;
        if (!suffix) suffix = 1;
        if (size(levels[i]) > 3 << (suffix - 1) && suffix < 6) suffix++;
    }
    int left = 0;
    if (count < n) {
        uint8_t z = d.zeros[cat == C_CDC ? 14 + count : count - 1][b.peek(9)]; // one coefficient less makes no difference
        if (!z) { b.at = b.n * 8 + 1; return 0; }
        b.at += z >> 4;
        left = z & 15;
    }
    int at = count + left - 1;
    if (at >= n) { b.at = b.n * 8 + 1; return 0; }
    for (int i = 0; i < count; i++) {
        level(d, cat, p, p.part >= 0 ? at * 4 + p.part : at, levels[i], qp, step);
        if (i == count - 1) break;
        int run = 0;
        if (left > 0) {
            uint32_t v = b.peek(3);
            if (left <= 6) { uint8_t r = d.run[left - 1][v]; b.at += r >> 4; run = r & 15; }
            else if (v) { run = 7 - static_cast<int>(v); b.at += 3; }
            else { b.at += 3; run = 7; while (run < 15 && !b.bit()) run++; }
            if (run > left) { b.at = b.n * 8 + 1; return 0; }
            left -= run;
        }
        at -= run + 1;
    }
    return count;
}
static inline void four(int32_t* c, uint8_t* to, int stride) { // back to pixels
    for (int i = 0; i < 4; i++) { int32_t* q = c + i * 4; int a = q[0] + q[2], b = q[0] - q[2], e = (q[1] >> 1) - q[3], f = q[1] + (q[3] >> 1); q[0] = a + f; q[1] = b + e; q[2] = b - e; q[3] = a - f; }
    for (int i = 0; i < 4; i++) {
        int a = c[i] + c[8 + i], b = c[i] - c[8 + i], e = (c[4 + i] >> 1) - c[12 + i], f = c[4 + i] + (c[12 + i] >> 1);
        uint8_t* t = to + i;
        t[0] = clamp8(t[0] + ((a + f + 32) >> 6)); t[stride] = clamp8(t[stride] + ((b + e + 32) >> 6)); t[2 * stride] = clamp8(t[2 * stride] + ((b - e + 32) >> 6)); t[3 * stride] = clamp8(t[3 * stride] + ((a - f + 32) >> 6));
    }
    memset(c, 0, 64);
}
template <int S> static inline void line8(int32_t* c) {
    int a = c[0] + c[4 * S], b = c[0] - c[4 * S], e = (c[2 * S] >> 1) - c[6 * S], f = c[2 * S] + (c[6 * S] >> 1);
    int g0 = a + f, g2 = b + e, g4 = b - e, g6 = a - f;
    int h1 = c[5 * S] - c[3 * S] - c[7 * S] - (c[7 * S] >> 1), h3 = c[S] + c[7 * S] - c[3 * S] - (c[3 * S] >> 1), h5 = c[7 * S] - c[S] + c[5 * S] + (c[5 * S] >> 1), h7 = c[3 * S] + c[5 * S] + c[S] + (c[S] >> 1);
    int k1 = h1 + (h7 >> 2), k7 = h7 - (h1 >> 2), k3 = h3 + (h5 >> 2), k5 = (h3 >> 2) - h5;
    c[0] = g0 + k7; c[7 * S] = g0 - k7; c[S] = g2 + k5; c[6 * S] = g2 - k5; c[2 * S] = g4 + k3; c[5 * S] = g4 - k3; c[3 * S] = g6 + k1; c[4 * S] = g6 - k1;
}
static void eight(int32_t* c, uint8_t* to, int stride) {
    for (int i = 0; i < 8; i++) line8<1>(c + i * 8);
    for (int i = 0; i < 8; i++) line8<8>(c + i);
    for (int j = 0; j < 8; j++, to += stride) for (int i = 0; i < 8; i++) to[i] = clamp8(to[i] + ((c[j * 8 + i] + 32) >> 6));
    memset(c, 0, 256);
}
// The means of 16 blocks, sent on their own.
static void spreadMeans(H264& d, int qp, uint32_t step) {
    int32_t t[16];
    for (int i = 0; i < 4; i++) { const int32_t* q = d.co + i * 4; int a = q[0] + q[1], b = q[0] - q[1], c = q[2] + q[3], e = q[2] - q[3]; t[i * 4] = a + c; t[i * 4 + 1] = a - c; t[i * 4 + 2] = b - e; t[i * 4 + 3] = b + e; }
    memset(d.co, 0, 64);
    for (int i = 0; i < 4; i++) {
        int a = t[i] + t[4 + i], b = t[i] - t[4 + i], c = t[8 + i] + t[12 + i], e = t[8 + i] - t[12 + i];
        const int v[4] = {a + c, a - c, b - e, b + e};
        for (int j = 0; j < 4; j++) put(d, (j >> 1) * 8 + (i >> 1) * 4 + (j & 1) * 2 + (i & 1), 0, v[j], step, qp / 6, 6);
    }
}

// ---------------------------------------------------------------------------
// Guessing from what lies around
// ---------------------------------------------------------------------------
static void guess16(uint8_t* to, int stride, int mode, bool top, bool left) { // 0 down, 1 across, 2 mean, 3 a slope
    const uint8_t* a = to - stride;
    if (mode == 2) {
        int sum = 0, v = 128;
        if (top) for (int i = 0; i < 16; i++) sum += a[i];
        if (left) for (int i = 0; i < 16; i++) sum += to[i * stride - 1];
        if (top && left) v = (sum + 16) >> 5; else if (top || left) v = (sum + 8) >> 4;
        for (int i = 0; i < 16; i++) memset(to + i * stride, v, 16);
    } else if (mode == 0) for (int i = 0; i < 16; i++) memcpy(to + i * stride, a, 16);
    else if (mode == 1) for (int i = 0; i < 16; i++) memset(to + i * stride, to[i * stride - 1], 16);
    else {
        int h = 0, v = 0;
        for (int i = 1; i <= 8; i++) { h += i * (a[7 + i] - a[7 - i]); v += i * (to[(7 + i) * stride - 1] - to[(7 - i) * stride - 1]); }
        int b = (5 * h + 32) >> 6, c = (5 * v + 32) >> 6, e = 16 * (to[15 * stride - 1] + a[15]) - 7 * (b + c) + 16;
        for (int j = 0; j < 16; j++) for (int i = 0; i < 16; i++) to[j * stride + i] = clamp8((e + b * i + c * j) >> 5);
    }
}
static void guessColour(uint8_t* to, int stride, int mode, bool top, bool left) { // 0 mean, 1 across, 2 down, 3 a slope
    const uint8_t* a = to - stride;
    if (mode == 0) for (int k = 0; k < 4; k++) {
        int x = (k & 1) * 4, y = (k >> 1) * 4, s1 = 0, s2 = 0, v;
        if (top) for (int i = 0; i < 4; i++) s1 += a[x + i];
        if (left) for (int i = 0; i < 4; i++) s2 += to[(y + i) * stride - 1];
        if (top && left) v = k == 1 ? (s1 + 2) >> 2 : k == 2 ? (s2 + 2) >> 2 : (s1 + s2 + 4) >> 3;
        else v = top ? (s1 + 2) >> 2 : left ? (s2 + 2) >> 2 : 128;
        for (int i = 0; i < 4; i++) memset(to + (y + i) * stride + x, v, 4);
    } else if (mode == 2) for (int i = 0; i < 8; i++) memcpy(to + i * stride, a, 8);
    else if (mode == 1) for (int i = 0; i < 8; i++) memset(to + i * stride, to[i * stride - 1], 8);
    else {
        int h = 0, v = 0;
        for (int i = 1; i <= 4; i++) { h += i * (a[3 + i] - a[3 - i]); v += i * (to[(3 + i) * stride - 1] - to[(3 - i) * stride - 1]); }
        int b = (34 * h + 32) >> 6, c = (34 * v + 32) >> 6, e = 16 * (to[7 * stride - 1] + a[7]) - 3 * (b + c) + 16;
        for (int j = 0; j < 8; j++) for (int i = 0; i < 8; i++) to[j * stride + i] = clamp8((e + b * i + c * j) >> 5);
    }
}
// Small ones. e: the edge from below left (e[0]) over the corner (e[N]) to above right (e[3N]).
template <int N> static void guessSmall(uint8_t* to, int stride, const uint8_t* e, int mode, bool top, bool left) {
    const uint8_t *a = e + N + 1, *c = e + N;                 // above, corner; to the left: c[-1 - y]
    auto two = [](int x, int y) { return static_cast<uint8_t>((x + y + 1) >> 1); };
    auto mid = [](const uint8_t* p) { return static_cast<uint8_t>((p[-1] + 2 * p[0] + p[1] + 2) >> 2); };
    switch (mode) {
        case 0: for (int y = 0; y < N; y++) memcpy(to + y * stride, a, N); return;
        case 1: for (int y = 0; y < N; y++) memset(to + y * stride, c[-1 - y], N); return;
        case 2: {
            int sum = 0;
            if (top) for (int i = 0; i < N; i++) sum += a[i];
            if (left) for (int i = 0; i < N; i++) sum += c[-1 - i];
            int v = top && left ? (sum + N) / (2 * N) : top || left ? (sum + N / 2) / N : 128;
            for (int y = 0; y < N; y++) memset(to + y * stride, v, N);
            return;
        }
        case 3: for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) to[y * stride + x] = x + y == 2 * N - 2 ? static_cast<uint8_t>((a[2 * N - 2] + 3 * a[2 * N - 1] + 2) >> 2) : mid(a + x + y + 1); return;
        case 4: for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) to[y * stride + x] = mid(c + x - y); return;
        case 5: for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) { int z = 2 * x - y; to[y * stride + x] = z >= 0 ? (z & 1 ? mid(c + x - (y >> 1)) : two(c[x - (y >> 1)], c[x - (y >> 1) + 1])) : z == -1 ? mid(c) : mid(c - (y - 2 * x - 1)); } return;
        case 6: for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) { int z = 2 * y - x; to[y * stride + x] = z >= 0 ? (z & 1 ? mid(c - (y - (x >> 1))) : two(c[-(y - (x >> 1))], c[-(y - (x >> 1)) - 1])) : z == -1 ? mid(c) : mid(c + (x - 2 * y - 1)); } return;
        case 7: for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) { const uint8_t* p = a + x + (y >> 1); to[y * stride + x] = y & 1 ? mid(p + 1) : two(p[0], p[1]); } return;
        default: for (int y = 0; y < N; y++) for (int x = 0; x < N; x++) {
            int z = x + 2 * y, k = y + (x >> 1);
            const uint8_t* p = c - 1 - k;
            to[y * stride + x] = z > 2 * N - 3 ? e[0] : z == 2 * N - 3 ? static_cast<uint8_t>((e[1] + 3 * e[0] + 2) >> 2) : z & 1 ? mid(p - 1) : two(p[0], p[-1]);
        }
    }
}
static bool guess4(uint8_t* to, int stride, int mode, bool top, bool left, bool corner, bool right) {
    uint8_t e[13];
    if (((mode == 0 || mode == 3 || mode == 7) && !top) || ((mode == 1 || mode == 8) && !left) || (mode >= 4 && mode <= 6 && !(top && left && corner))) return false;
    if (left) for (int i = 0; i < 4; i++) e[3 - i] = to[i * stride - 1];
    if (corner) e[4] = to[-stride - 1];
    if (top) { memcpy(e + 5, to - stride, 4); if (right) memcpy(e + 9, to - stride + 4, 4); else memset(e + 9, e[8], 4); }
    guessSmall<4>(to, stride, e, mode, top, left);
    return true;
}
static bool guess8(uint8_t* to, int stride, int mode, bool top, bool left, bool corner, bool right) {
    uint8_t r[27], *q = r + 1, e[25];
    if (((mode == 0 || mode == 3 || mode == 7) && !top) || ((mode == 1 || mode == 8) && !left) || (mode >= 4 && mode <= 6 && !(top && left && corner))) return false;
    memset(r, 128, sizeof(r));
    if (left) for (int i = 0; i < 8; i++) q[7 - i] = to[i * stride - 1];
    if (corner) q[8] = to[-stride - 1];
    if (top) { memcpy(q + 9, to - stride, 8); if (right) memcpy(q + 17, to - stride + 8, 8); else memset(q + 17, q[16], 8); }
    auto mid = [](int a, int b, int c) { return static_cast<uint8_t>((a + 2 * b + c + 2) >> 2); };
    if (top) { e[9] = corner ? mid(q[8], q[9], q[10]) : mid(q[9], q[9], q[10]); for (int i = 10; i < 24; i++) e[i] = mid(q[i - 1], q[i], q[i + 1]); e[24] = mid(q[23], q[24], q[24]); }
    if (corner) e[8] = top && left ? mid(q[7], q[8], q[9]) : top ? mid(q[8], q[8], q[9]) : left ? mid(q[7], q[8], q[8]) : q[8];
    if (left) { e[7] = corner ? mid(q[8], q[7], q[6]) : mid(q[7], q[7], q[6]); for (int i = 1; i < 7; i++) e[i] = mid(q[i - 1], q[i], q[i + 1]); e[0] = mid(q[1], q[0], q[0]); }
    guessSmall<8>(to, stride, e, mode, top, left);
    return true;
}

// ---------------------------------------------------------------------------
// Guessing from other pictures
// ---------------------------------------------------------------------------
static inline int tap(int a, int b, int c, int e, int f, int g) { return a - 5 * b + 20 * c + 20 * e - 5 * f + g; }
template <int W> static void across(const uint8_t* s, int stride, uint8_t* o, int h) { for (; h; h--, s += stride, o += 16) for (int i = 0; i < W; i++) o[i] = clamp8((tap(s[i - 2], s[i - 1], s[i], s[i + 1], s[i + 2], s[i + 3]) + 16) >> 5); }
template <int W> static void down(const uint8_t* s, int stride, uint8_t* o, int h) { for (; h; h--, s += stride, o += 16) for (int i = 0; i < W; i++) o[i] = clamp8((tap(s[i - 2 * stride], s[i - stride], s[i], s[i + stride], s[i + 2 * stride], s[i + 3 * stride]) + 16) >> 5); }
template <int W> static void middle(const uint8_t* s, int stride, uint8_t* o, int h) {
    int16_t t[21][16];
    s -= 2 * stride;
    for (int j = 0; j < h + 5; j++, s += stride) for (int i = 0; i < W; i++) t[j][i] = static_cast<int16_t>(tap(s[i - 2], s[i - 1], s[i], s[i + 1], s[i + 2], s[i + 3]));
    for (int j = 0; j < h; j++, o += 16) for (int i = 0; i < W; i++) o[i] = clamp8((tap(t[j][i], t[j + 1][i], t[j + 2][i], t[j + 3][i], t[j + 4][i], t[j + 5][i]) + 512) >> 10);
}
template <int W> static void mix(const uint8_t* a, int stride, uint8_t* o, int h) { for (; h; h--, a += stride, o += 16) for (int i = 0; i < W; i++) o[i] = static_cast<uint8_t>((a[i] + o[i] + 1) >> 1); }
template <int W> static void bright(const uint8_t* s, int stride, uint8_t* o, int h, int fx, int fy) { // o: 16 to a line
    uint8_t t[256];
    if (!fx && !fy) { for (; h; h--, s += stride, o += 16) memcpy(o, s, W); return; }
    if (!fy) { across<W>(s, stride, o, h); if (fx != 2) mix<W>(s + (fx == 3), stride, o, h); return; }
    if (!fx) { down<W>(s, stride, o, h); if (fy != 2) mix<W>(s + (fy == 3) * stride, stride, o, h); return; }
    if (fx == 2 || fy == 2) {
        middle<W>(s, stride, o, h);
        if (fx == 2 && fy == 2) return;
        if (fx == 2) across<W>(s + (fy == 3) * stride, stride, t, h); else down<W>(s + (fx == 3), stride, t, h);
        mix<W>(t, 16, o, h);
        return;
    }
    across<W>(s + (fy == 3) * stride, stride, o, h);
    down<W>(s + (fx == 3), stride, t, h);
    mix<W>(t, 16, o, h);
}
static const uint8_t* inside(const uint8_t* p, int stride, int pw, int ph, int x, int y, int w, int h, uint8_t* room, int* s) { // with the border repeated
    if (x >= 0 && y >= 0 && x + w <= pw && y + h <= ph) { *s = stride; return p + y * stride + x; }
    for (int j = 0; j < h; j++) { const uint8_t* r = p + between(0, y + j, ph - 1) * stride; for (int i = 0; i < w; i++) room[j * 32 + i] = r[between(0, x + i, pw - 1)]; }
    *s = 32;
    return room;
}
static void fetch(H264& d, const Frame* f, Mv v, int bx, int by, int w, int h, uint8_t (*o)[256]) { // o: three planes
    uint8_t room[32 * 24];
    int pw = d.mw * 16, ph = d.mh * 16, s, x = d.x * 16 + bx + (v.x >> 2), y = d.y * 16 + by + (v.y >> 2);
    x = between(-64, x, pw + 64); y = between(-64, y, ph + 64);
    const uint8_t* p = inside(f->plane[0], f->f.stride, pw, ph, x - 2, y - 2, w + 5, h + 5, room, &s) + 2 * (s + 1);
    if (w == 16) bright<16>(p, s, o[0], h, v.x & 3, v.y & 3); else if (w == 8) bright<8>(p, s, o[0], h, v.x & 3, v.y & 3); else bright<4>(p, s, o[0], h, v.x & 3, v.y & 3);
    x = d.x * 8 + bx / 2 + (v.x >> 3); y = d.y * 8 + by / 2 + (v.y >> 3); w /= 2; h /= 2;
    x = between(-64, x, pw / 2 + 64); y = between(-64, y, ph / 2 + 64);
    int fx = v.x & 7, fy = v.y & 7, a = (8 - fx) * (8 - fy), b = fx * (8 - fy), c = (8 - fx) * fy, e = fx * fy;
    for (int k = 0; k < 2; k++) {
        p = inside(f->plane[1 + k], f->f.half, pw / 2, ph / 2, x, y, w + 1, h + 1, room, &s);
        uint8_t* q = o[1 + k];
        for (int j = 0; j < h; j++, p += s, q += 16) for (int i = 0; i < w; i++) q[i] = static_cast<uint8_t>((a * p[i] + b * p[i + 1] + c * p[s + i] + e * p[s + i + 1] + 32) >> 6);
    }
}
static void predict(H264& d, int bx, int by, int w, int h) { // a part that moved as one
    const int b4 = by / 4 * 4 + bx / 4, b8 = by / 8 * 2 + bx / 8;
    int r[2] = {d.refs[0][b8], d.refs[1][b8]};
    Frame* f[2];
    int n = 0;
    for (int l = 0; l < 2; l++) { f[l] = r[l] >= 0 ? d.lists[l][r[l]] : nullptr; if (f[l]) { fetch(d, f[l], d.now->mv[l][d.at * 16 + b4], bx, by, w, h, d.tmp[n]); n++; } }
    VideoFrame& v = d.now->f;
    uint8_t* to[3] = {v.y + (d.y * 16 + by) * v.stride + d.x * 16 + bx, v.u + (d.y * 8 + by / 2) * v.half + d.x * 8 + bx / 2, v.v + (d.y * 8 + by / 2) * v.half + d.x * 8 + bx / 2};
    for (int k = 0; k < 3; k++) {
        int pw = k ? w / 2 : w, ph = k ? h / 2 : h, s = k ? v.half : v.stride;
        const uint8_t *a = d.tmp[0][k], *b = d.tmp[1][k];
        uint8_t* o = to[k];
        if (n == 2) {
            int wa = 32, wb = 32, off = 0, shift = 5;
            if (d.weightKind == 1) { const Weight &x = d.weights[0][r[0]], &y = d.weights[1][r[1]]; wa = x.w[k]; wb = y.w[k]; off = (x.o[k] + y.o[k] + 1) >> 1; shift = k ? d.weightC : d.weightY; }
            else if (d.weightKind == 2) { wb = d.implicit[r[0]][r[1]]; wa = 64 - wb; }
            if (wa == wb && !off && wa == 1 << shift) for (int j = 0; j < ph; j++, a += 16, b += 16, o += s) for (int i = 0; i < pw; i++) o[i] = static_cast<uint8_t>((a[i] + b[i] + 1) >> 1);
            else for (int j = 0; j < ph; j++, a += 16, b += 16, o += s) for (int i = 0; i < pw; i++) o[i] = clamp8(((a[i] * wa + b[i] * wb + (1 << shift)) >> (shift + 1)) + off);
        } else {
            const Weight& x = d.weights[f[0] ? 0 : 1][f[0] ? r[0] : r[1]];
            int shift = k ? d.weightC : d.weightY;
            if (d.weightKind != 1 || (x.w[k] == 1 << shift && !x.o[k])) for (int j = 0; j < ph; j++, a += 16, o += s) memcpy(o, a, static_cast<size_t>(pw));
            else for (int j = 0; j < ph; j++, a += 16, o += s) for (int i = 0; i < pw; i++) o[i] = clamp8((shift ? (a[i] * x.w[k] + (1 << (shift - 1))) >> shift : a[i] * x.w[k]) + x.o[k]);
        }
    }
}

// ---------------------------------------------------------------------------
// Where parts moved from
// ---------------------------------------------------------------------------
struct Near { int ref; Mv v; }; // ref -2: not there, -1: not from this list
static const uint8_t ORDER[16] = {0, 1, 4, 5, 2, 3, 6, 7, 8, 9, 12, 13, 10, 11, 14, 15}; // line by line -> as they are sent
static Near nearby(H264& d, int l, int x, int y, int now) { // x and y in blocks, may lie outside; now: the block that asks, as they are sent
    const Mb* m = d.m;
    int at = d.at;
    if (y < 0) { if (x < 0) { m = d.upLeft; at -= d.mw + 1; x += 4; } else if (x > 3) { m = d.upRight; at -= d.mw - 1; x -= 4; } else { m = d.up; at -= d.mw; } y += 4; }
    else if (x < 0) { m = d.a; at--; x += 4; }
    else if (x > 3 || ORDER[y * 4 + x] >= now) return {-2, {0, 0}};
    if (!m) return {-2, {0, 0}};
    int b8 = (y >> 1) * 2 + (x >> 1), r = at == d.at ? d.refs[l][b8] : d.now->refIdx[l][at * 4 + b8];
    if (r < 0) return {-1, {0, 0}};
    return {r, d.now->mv[l][at * 16 + y * 4 + x]};
}
static Mv guessMv(H264& d, int l, int x, int y, int w, int ref, int shape) { // shape: 0 any, 1 two lying ones, 2 two standing ones
    int now = ORDER[y * 4 + x];
    Near a = nearby(d, l, x - 1, y, now), b = nearby(d, l, x, y - 1, now), c = nearby(d, l, x + w, y - 1, now);
    if (c.ref == -2) c = nearby(d, l, x - 1, y - 1, now);
    if (shape == 1) { if (!y) { if (b.ref == ref) return b.v; } else if (a.ref == ref) return a.v; }
    if (shape == 2) { if (!x) { if (a.ref == ref) return a.v; } else if (c.ref == ref) return c.v; }
    if (b.ref == -2 && c.ref == -2 && a.ref != -2) return a.v;
    int n = (a.ref == ref) + (b.ref == ref) + (c.ref == ref);
    if (n == 1) return a.ref == ref ? a.v : b.ref == ref ? b.v : c.v;
    return {static_cast<int16_t>(median(a.v.x, b.v.x, c.v.x)), static_cast<int16_t>(median(a.v.y, b.v.y, c.v.y))};
}
static void fillMv(H264& d, int l, int x, int y, int w, int h, Mv v) { Mv* m = d.now->mv[l] + d.at * 16; for (int j = y; j < y + h; j++) for (int i = x; i < x + w; i++) m[j * 4 + i] = v; }
static void fillDelta(H264& d, int l, int x, int y, int w, int h, int dx, int dy) { uint8_t a = static_cast<uint8_t>(least(size(dx), 100)), b = static_cast<uint8_t>(least(size(dy), 100)); for (int j = y; j < y + h; j++) for (int i = x; i < x + w; i++) { d.m->mvd[l][j * 4 + i][0] = a; d.m->mvd[l][j * 4 + i][1] = b; } }
// Parts whose movement is not sent. which: a bit for each quarter
static void direct(H264& d, int which) {
    Frame* col = d.lists[1][0];
    if (!col) return;
    int ref[2] = {-1, -1};
    Mv v[2] = {{0, 0}, {0, 0}};
    if (d.spatial) {
        for (int l = 0; l < 2; l++) {
            Near a = nearby(d, l, -1, 0, 0), b = nearby(d, l, 0, -1, 0), c = nearby(d, l, 4, -1, 0);
            if (c.ref == -2) c = nearby(d, l, -1, -1, 0);
            uint32_t r = static_cast<uint32_t>(a.ref < 0 ? -1 : a.ref), s = static_cast<uint32_t>(b.ref < 0 ? -1 : b.ref), t = static_cast<uint32_t>(c.ref < 0 ? -1 : c.ref);
            if (s < r) r = s;
            if (t < r) r = t;
            ref[l] = static_cast<int>(r);
            if (ref[l] >= 0) v[l] = guessMv(d, l, 0, 0, 4, ref[l], 0);
        }
        if (ref[0] < 0 && ref[1] < 0) { ref[0] = ref[1] = 0; v[0] = v[1] = {0, 0}; which |= 256; }
    }
    for (int q = 0; q < 4; q++) {
        if (!(which >> q & 1)) continue;
        int first = d.at * 16;
        for (int k = 0; k < 4; k++) {
            int bx = (q & 1) * 2 + (k & 1), by = (q >> 1) * 2 + (k >> 1), cx = d.s->direct8 ? (q & 1) * 3 : bx, cy = d.s->direct8 ? (q >> 1) * 3 : by;
            int l = col->ref[0][d.at * 4 + q] >= 0 ? 0 : 1;
            int32_t from = col->ref[l][d.at * 4 + q];
            Mv m = from >= 0 ? col->mv[l][first + cy * 4 + cx] : Mv{0, 0};
            Mv o[2];
            if (d.spatial) {
                bool still = !(which & 256) && col->use == 1 && from >= 0 && col->refIdx[l][d.at * 4 + q] == 0 && m.x >= -1 && m.x <= 1 && m.y >= -1 && m.y <= 1;
                for (int i = 0; i < 2; i++) o[i] = ref[i] < 0 || (still && ref[i] == 0) ? Mv{0, 0} : v[i];
            } else {
                ref[0] = 0; ref[1] = 0;
                if (from >= 0) for (int i = d.counts[0] - 1; i >= 0; i--) if (d.ids[0][i] == from) ref[0] = i;
                Frame* f = d.lists[0][ref[0]];
                if (!f || f->use == 2 || col->poc == f->poc) { o[0] = m; o[1] = {0, 0}; }
                else {
                    int s = d.scale[ref[0]];
                    o[0] = {static_cast<int16_t>((s * m.x + 128) >> 8), static_cast<int16_t>((s * m.y + 128) >> 8)};
                    o[1] = {static_cast<int16_t>(o[0].x - m.x), static_cast<int16_t>(o[0].y - m.y)};
                }
            }
            d.now->mv[0][first + by * 4 + bx] = o[0];
            d.now->mv[1][first + by * 4 + bx] = o[1];
        }
        d.refs[0][q] = static_cast<int8_t>(ref[0]); d.refs[1][q] = static_cast<int8_t>(ref[1]);
    }
}

// ---------------------------------------------------------------------------
// One macroblock
// ---------------------------------------------------------------------------
static int readRef(H264& d, int l, int q, int count) {
    if (count <= 1) return 0;
    if (!d.p->cabac) { uint32_t v = count == 2 ? !d.b.bit() : d.b.ue(); return v < static_cast<uint32_t>(count) ? static_cast<int>(v) : -1; }
    int a = q & 1 ? d.m->above0[l] >> (q - 1) & 1 : d.a ? d.a->above0[l] >> (q + 1) & 1 : 0;
    int b = q & 2 ? d.m->above0[l] >> (q - 2) & 1 : d.up ? d.up->above0[l] >> (q + 2) & 1 : 0;
    int ctx = a + 2 * b, v = 0;
    while (decide(d, 54 + ctx)) { v++; ctx = (ctx >> 2) + 4; if (v >= count) return -1; }
    return v;
}
static int readDelta(H264& d, int l, int x, int y, int part) {
    if (!d.p->cabac) return d.b.se();
    int sum = 0, base = part ? 47 : 40;
    if (x) sum += d.m->mvd[l][y * 4 + x - 1][part]; else if (d.a) sum += d.a->mvd[l][y * 4 + 3][part];
    if (y) sum += d.m->mvd[l][y * 4 - 4 + x][part]; else if (d.up) sum += d.up->mvd[l][12 + x][part];
    if (!decide(d, base + (sum > 2) + (sum > 32))) return 0;
    int v = 1, ctx = base + 3;
    while (v < 9 && decide(d, ctx)) { if (v < 4) ctx++; v++; }
    if (v == 9) { int k = 3; while (k < 24 && plain(d)) v += 1 << k++; while (k--) v += plain(d) << k; }
    return plain(d) ? -v : v;
}
static bool readMv(H264& d, int l, int x, int y, int w, int h, int ref, int shape) {
    Mv v = guessMv(d, l, x, y, w, ref, shape);
    int dx = readDelta(d, l, x, y, 0), dy = readDelta(d, l, x, y, 1);
    v.x = static_cast<int16_t>(v.x + dx); v.y = static_cast<int16_t>(v.y + dy);
    fillMv(d, l, x, y, w, h, v);
    if (d.p->cabac) fillDelta(d, l, x, y, w, h, dx, dy);
    return true;
}
static int readIntraKind(H264& d, int base, bool alone) { // 0 small blocks, 1..24 whole, 25 plain samples
    if (alone) {
        int n = (d.a && d.a->kind != M_I4 && d.a->kind != M_I8) + (d.up && d.up->kind != M_I4 && d.up->kind != M_I8);
        if (!decide(d, base + n)) return 0;
        base += 2;
    } else if (!decide(d, base)) return 0;
    if (closing(d)) return 25;
    int v = 1 + 12 * decide(d, base + 1);
    if (decide(d, base + 2)) v += 4 + 4 * decide(d, base + 2 + alone);
    v += 2 * decide(d, base + 3 + alone);
    return v + decide(d, base + 3 + 2 * alone);
}
static int chromaQp(const H264& d, int k, int qp) {
    static const uint8_t T[22] = {29, 30, 31, 32, 32, 33, 34, 34, 35, 35, 36, 36, 37, 37, 37, 38, 38, 38, 39, 39, 39, 39};
    int v = between(0, qp + d.p->chroma[k], 51);
    return v < 30 ? v : T[v - 30];
}
static bool usable(const H264& d, const Mb* m) { return m && (!d.p->constrained || (m->kind >= M_I4 && m->kind <= M_PCM)); } // to guess from
static int around(const H264& d, int plane, int x, int y) { // coefficients of the blocks left and above; plane 0: 4 x 4, 1 and 2: 2 x 2
    int side = plane ? 2 : 4, first = plane ? 12 + plane * 4 : 0, i = first + y * side + x, n = 0, v = 0;
    if (x) { v += d.m->nz[i - 1]; n++; } else if (d.a) { v += d.a->nz[i + side - 1]; n++; }
    if (y) { v += d.m->nz[i - side]; n++; } else if (d.up) { v += d.up->nz[first + (side - 1) * side + x]; n++; }
    return n == 2 ? (v + 1) >> 1 : v;
}
static int seenBefore(const H264& d, int cat, int plane, int x, int y) { // for the bit that says whether a block has something
    bool intra = d.m->kind <= M_PCM;
    auto had = [&](const Mb* m, int i) -> int {
        if (!m) return intra;
        if (m->kind == M_PCM) return 1;
        if (cat == C_DC) return m->dc & 1;
        if (cat == C_CDC) return m->dc >> plane & 1;
        return m->nz[i] != 0;
    };
    if (cat == C_DC || cat == C_CDC) return had(d.a, 0) + 2 * had(d.up, 0);
    int side = plane ? 2 : 4, first = plane ? 12 + plane * 4 : 0, i = first + y * side + x;
    return (x ? d.m->nz[i - 1] != 0 : had(d.a, i + side - 1)) + 2 * (y ? d.m->nz[i - side] != 0 : had(d.up, first + (side - 1) * side + x));
}
static bool residual(H264& d) {
    Mb& m = *d.m;
    bool cabac = d.p->cabac, intra = m.kind <= M_PCM;
    int qp = d.qp;
    d.blocks = 0;
    if (m.kind == M_I16) {
        int n = cabac ? cabacBlock(d, C_DC, {0, -1, 0}, seenBefore(d, C_DC, 0, 0, 0), qp, nullptr) : cavlcBlock(d, C_DC, {0, -1, 0}, around(d, 0, 0, 0), qp, nullptr);
        if (n) { m.dc |= 1; spreadMeans(d, qp, d.four[0][qp % 6][0]); d.blocks |= 0xFFFF; }
    }
    const uint32_t *step = d.four[intra ? 0 : 3][qp % 6], *step8 = d.eight[intra ? 0 : 1][qp % 6];
    for (int q = 0; q < 4; q++) {
        if (!(m.cbp >> q & 1)) continue;
        int qx = (q & 1) * 2, qy = (q >> 1) * 2;
        if (m.eight && cabac) {
            int n = cabacBlock(d, C_EIGHT, {q * 4, -1, 0}, 0, qp, step8);
            for (int k = 0; k < 4; k++) m.nz[(qy + (k >> 1)) * 4 + qx + (k & 1)] = static_cast<uint8_t>(n);
            if (n) { d.blocks |= 1u << (q * 4); m.some |= static_cast<uint16_t>(0x33 << (qy * 4 + qx)); }
            continue;
        }
        int all = 0;
        for (int k = 0; k < 4; k++) {
            int x = qx + (k & 1), y = qy + (k >> 1), cat = m.eight ? C_EIGHT : m.kind == M_I16 ? C_AC : C_FOUR;
            Put p = {m.eight ? q * 4 : q * 4 + k, m.eight ? k : -1, 0};
            int n = cabac ? cabacBlock(d, cat, p, seenBefore(d, cat, 0, x, y), qp, step) : cavlcBlock(d, cat, p, around(d, 0, x, y), qp, m.eight ? step8 : step);
            m.nz[y * 4 + x] = static_cast<uint8_t>(n);
            all += n;
            if (n && !m.eight) { d.blocks |= 1u << (q * 4 + k); m.some |= static_cast<uint16_t>(1 << (y * 4 + x)); }
        }
        if (m.eight && all) { d.blocks |= 1u << (q * 4); m.some |= static_cast<uint16_t>(0x33 << (qy * 4 + qx)); }
    }
    int colours = m.cbp >> 4;
    if (colours) for (int k = 0; k < 2; k++) {
        int qc = chromaQp(d, k, qp), first = 16 + k * 4;
        int n = cabac ? cabacBlock(d, C_CDC, {first, -1, k + 1}, seenBefore(d, C_CDC, k + 1, 0, 0), qc, nullptr) : cavlcBlock(d, C_CDC, {first, -1, k + 1}, -1, qc, nullptr);
        if (!n) continue;
        m.dc = static_cast<uint8_t>(m.dc | 2 << k);
        int32_t* c = d.co + first * 16;
        int a = c[0] + c[16], b = c[0] - c[16], e = c[32] + c[48], f = c[32] - c[48];
        uint32_t s = d.four[(intra ? 1 : 4) + k][qc % 6][0];
        const int v[4] = {a + e, b + f, a - e, b - f};
        for (int i = 0; i < 4; i++) c[i * 16] = static_cast<int32_t>((static_cast<int64_t>(v[i]) * static_cast<int32_t>(s) * (1 << (qc / 6))) >> 5);
        d.blocks |= 15u << first;
    }
    if (colours == 2) for (int k = 0; k < 2; k++) {
        int qc = chromaQp(d, k, qp);
        const uint32_t* s = d.four[(intra ? 1 : 4) + k][qc % 6];
        for (int i = 0; i < 4; i++) {
            Put p = {16 + k * 4 + i, -1, k + 1};
            int n = cabac ? cabacBlock(d, C_CAC, p, seenBefore(d, C_CAC, k + 1, i & 1, i >> 1), qc, s) : cavlcBlock(d, C_CAC, p, around(d, k + 1, i & 1, i >> 1), qc, s);
            m.nz[16 + k * 4 + i] = static_cast<uint8_t>(n);
            if (n) d.blocks |= 1u << (16 + k * 4 + i);
        }
    }
    return cabac ? d.c.p <= d.c.end + 16 : !d.b.over();
}
static bool addIntra(H264& d, int whole, int colourMode) { // guess and add what is missing
    VideoFrame& f = d.now->f;
    uint8_t* y = f.y + d.y * 16 * f.stride + d.x * 16;
    bool left = usable(d, d.a), top = usable(d, d.up), right = usable(d, d.upRight), corner = usable(d, d.upLeft);
    Mb& m = *d.m;
    if (m.kind == M_I16) {
        if ((whole == 0 && !top) || (whole == 1 && !left) || (whole == 3 && !(left && top && corner))) return false;
        guess16(y, f.stride, whole, top, left);
        for (int i = 0; i < 16; i++) if (d.blocks >> i & 1) four(d.co + i * 16, y + ((i >> 3) * 8 + (i >> 1 & 1) * 4) * f.stride + (i >> 2 & 1) * 8 + (i & 1) * 4, f.stride);
    } else if (m.kind == M_I8) for (int q = 0; q < 4; q++) {
        int x = q & 1, v = q >> 1;
        uint8_t* to = y + v * 8 * f.stride + x * 8;
        if (!guess8(to, f.stride, m.modes[v * 8 + x * 2], v || top, x || left, x ? (v || top) : v ? left : corner, q == 0 ? top : q == 1 ? right : q == 2)) return false;
        if (d.blocks >> (q * 4) & 1) eight(d.co + q * 64, to, f.stride);
    } else for (int i = 0; i < 16; i++) {
        int x = (i >> 2 & 1) * 2 + (i & 1), v = (i >> 3) * 2 + (i >> 1 & 1);
        uint8_t* to = y + v * 4 * f.stride + x * 4;
        bool more = v == 0 ? (x == 3 ? right : top) : x != 3 && ORDER[(v - 1) * 4 + x + 1] < i;
        if (!guess4(to, f.stride, m.modes[v * 4 + x], v || top, x || left, x ? (v || top) : v ? left : corner, more)) return false;
        if (d.blocks >> i & 1) four(d.co + i * 16, to, f.stride);
    }
    if ((colourMode == 2 && !top) || (colourMode == 1 && !left) || (colourMode == 3 && !(left && top && corner))) return false;
    guessColour(f.u + d.y * 8 * f.half + d.x * 8, f.half, colourMode, top, left);
    guessColour(f.v + d.y * 8 * f.half + d.x * 8, f.half, colourMode, top, left);
    return true;
}
static void addColours(H264& d) {
    VideoFrame& f = d.now->f;
    for (int k = 0; k < 2; k++) for (int i = 0; i < 4; i++) if (d.blocks >> (16 + k * 4 + i) & 1) four(d.co + (16 + k * 4 + i) * 16, (k ? f.v : f.u) + (d.y * 8 + (i >> 1) * 4) * f.half + d.x * 8 + (i & 1) * 4, f.half);
}
static void predictAll(H264& d, const uint8_t* sub, int parts) { // parts: 0 whole, 1 two lying, 2 two standing, 3 quarters
    if (parts == 0) predict(d, 0, 0, 16, 16);
    else if (parts == 1) { predict(d, 0, 0, 16, 8); predict(d, 0, 8, 16, 8); }
    else if (parts == 2) { predict(d, 0, 0, 8, 16); predict(d, 8, 0, 8, 16); }
    else for (int q = 0; q < 4; q++) {
        int x = (q & 1) * 8, y = (q >> 1) * 8, s = sub[q];
        if (s == 0) predict(d, x, y, 8, 8);
        else if (s == 1) { predict(d, x, y, 8, 4); predict(d, x, y + 4, 8, 4); }
        else if (s == 2) { predict(d, x, y, 4, 8); predict(d, x + 4, y, 4, 8); }
        else for (int k = 0; k < 4; k++) predict(d, x + (k & 1) * 4, y + (k >> 1) * 4, 4, 4);
    }
}
static void keepRefs(H264& d) {
    for (int l = 0; l < 2; l++) for (int q = 0; q < 4; q++) { int r = d.refs[l][q]; d.now->refIdx[l][d.at * 4 + q] = static_cast<int8_t>(r); d.now->ref[l][d.at * 4 + q] = r >= 0 ? d.ids[l][r] : -1; }
}
static void shapesOfDirect(H264& d, uint8_t* sub, int q) { // how finely a quarter must be fetched
    const Mv *a = d.now->mv[0] + d.at * 16 + (q >> 1) * 8 + (q & 1) * 2, *b = d.now->mv[1] + d.at * 16 + (q >> 1) * 8 + (q & 1) * 2;
    static const uint8_t K[3] = {1, 4, 5};
    sub[q] = 0;
    for (uint8_t k : K) if (a[k].x != a[0].x || a[k].y != a[0].y || b[k].x != b[0].x || b[k].y != b[0].y) sub[q] = 3;
}
static void startMb(H264& d) {
    d.m = d.mbs + d.at;
    Mb& m = *d.m;
    memset(static_cast<void*>(&m), 0, sizeof(m));
    m.slice = d.slice;
    auto same = [&](bool there, int at) -> Mb* { Mb* n = there ? d.mbs + at : nullptr; return n && n->slice == d.slice ? n : nullptr; };
    d.a = same(d.x > 0, d.at - 1); d.up = same(d.y > 0, d.at - d.mw);
    d.upRight = same(d.y > 0 && d.x + 1 < d.mw, d.at - d.mw + 1); d.upLeft = same(d.y > 0 && d.x > 0, d.at - d.mw - 1);
    memset(m.modes, 2, 16);
    memset(d.refs, -1, sizeof(d.refs));
    d.blocks = 0;
}
static void skipped(H264& d) {
    Mb& m = *d.m;
    m.skip = true;
    m.kind = d.kind == 1 ? M_B : M_P;
    m.qp = static_cast<int8_t>(d.qp);
    d.lastDelta = 0;
    uint8_t sub[4] = {};
    int parts = 0;
    if (d.kind == 1) { m.direct = true; direct(d, 15); parts = 3; for (int q = 0; q < 4; q++) shapesOfDirect(d, sub, q); }
    else {
        memset(d.refs[0], 0, 4);
        Near a = nearby(d, 0, -1, 0, 0), b = nearby(d, 0, 0, -1, 0);
        Mv v = {0, 0};
        if (a.ref != -2 && b.ref != -2 && !(a.ref == 0 && !a.v.x && !a.v.y) && !(b.ref == 0 && !b.v.x && !b.v.y)) v = guessMv(d, 0, 0, 0, 4, 0, 0);
        fillMv(d, 0, 0, 0, 4, 4, v);
        fillMv(d, 1, 0, 0, 4, 4, {0, 0});
    }
    keepRefs(d);
    predictAll(d, sub, parts);
}
static bool plainSamples(H264& d) {
    size_t at;
    const uint8_t *from, *end;
    if (d.p->cabac) {
        Cabac& c = d.c; // after the closing bit, seven bits more are read; then the next whole byte
        int loaded = c.bits - 7;
        from = c.p - (loaded >> 3);
        end = c.end;
    } else { at = (d.b.at + 7) >> 3; from = d.b.d + at; end = d.b.d + d.b.n; }
    if (from > end || end - from < 384) return false;
    VideoFrame& f = d.now->f;
    const uint8_t* s = from;
    for (int i = 0; i < 16; i++, s += 16) memcpy(f.y + (d.y * 16 + i) * f.stride + d.x * 16, s, 16);
    for (int i = 0; i < 8; i++, s += 8) memcpy(f.u + (d.y * 8 + i) * f.half + d.x * 8, s, 8);
    for (int i = 0; i < 8; i++, s += 8) memcpy(f.v + (d.y * 8 + i) * f.half + d.x * 8, s, 8);
    if (d.p->cabac) cabacStart(d.c, s, end); else d.b.at = static_cast<size_t>(s - d.b.d) * 8;
    return true;
}
static bool macroblock(H264& d) {
    Mb& m = *d.m;
    bool cabac = d.p->cabac;
    int kind = 0, intra = -1; // intra: 0..25
    if (d.kind == 2) intra = cabac ? readIntraKind(d, 3, true) : static_cast<int>(d.b.ue());
    else if (d.kind == 0) {
        if (!cabac) { kind = static_cast<int>(d.b.ue()); if (kind > 4) intra = kind - 5; }
        else if (!decide(d, 14)) kind = !decide(d, 15) ? 3 * decide(d, 16) : 2 - decide(d, 17);
        else { kind = 5; intra = readIntraKind(d, 17, false); }
    } else {
        if (!cabac) { kind = static_cast<int>(d.b.ue()); if (kind > 22) intra = kind - 23; }
        else {
            int n = (d.a && !d.a->direct) + (d.up && !d.up->direct);
            if (!decide(d, 27 + n)) kind = 0;
            else if (!decide(d, 30)) kind = 1 + decide(d, 32);
            else {
                int v = decide(d, 31) << 3;
                v |= decide(d, 32) << 2; v |= decide(d, 32) << 1; v |= decide(d, 32);
                if (v < 8) kind = v + 3;
                else if (v == 13) { kind = 23; intra = readIntraKind(d, 32, false); }
                else if (v == 14) kind = 11;
                else if (v == 15) kind = 22;
                else { v = v << 1 | decide(d, 32); kind = v - 4; }
            }
        }
    }
    int whole = 0, colourMode = 0, parts = 0;
    uint8_t sub[4] = {};
    bool fine = true; // whether the larger transform may be used
    if (intra >= 0) {
        if (intra > 25) return false;
        Mv* zero = d.now->mv[0] + d.at * 16;
        memset(static_cast<void*>(zero), 0, 64);
        memset(static_cast<void*>(d.now->mv[1] + d.at * 16), 0, 64);
        keepRefs(d);
        if (intra == 25) {
            m.kind = M_PCM;
            m.qp = 0;
            m.cbp = 0x2F; m.dc = 7; m.some = 0xFFFF;
            memset(m.nz, 16, 24);
            d.lastDelta = 0;
            return plainSamples(d);
        }
        m.kind = intra ? M_I16 : M_I4;
        if (!intra) {
            if (d.p->eight && (cabac ? decide(d, 399 + (d.a && d.a->eight) + (d.up && d.up->eight)) : d.b.bit())) { m.eight = true; m.kind = M_I8; }
            for (int i = 0; i < 16; i += m.eight ? 4 : 1) {
                int x = (i >> 2 & 1) * 2 + (i & 1), y = (i >> 3) * 2 + (i >> 1 & 1);
                const Mb *a = x ? &m : d.a, *b = y ? &m : d.up;
                int guess = 2;
                if (usable(d, a) && usable(d, b)) guess = least(a->modes[y * 4 + (x ? x - 1 : 3)], b->modes[(y ? y - 1 : 3) * 4 + x]);
                if (!(cabac ? decide(d, 68) : d.b.bit())) { int v; if (cabac) { v = decide(d, 69); v |= decide(d, 69) << 1; v |= decide(d, 69) << 2; } else v = static_cast<int>(d.b.get(3)); guess = v < guess ? v : v + 1; }
                int8_t g = static_cast<int8_t>(guess);
                m.modes[y * 4 + x] = g;
                if (m.eight) m.modes[y * 4 + x + 1] = m.modes[y * 4 + x + 4] = m.modes[y * 4 + x + 5] = g;
            }
        } else { whole = (intra - 1) & 3; m.cbp = static_cast<uint8_t>((intra > 12 ? 15 : 0) | ((intra - 1) / 4 % 3) << 4); }
        if (cabac) {
            if (decide(d, 64 + (d.a && d.a->chroma) + (d.up && d.up->chroma))) colourMode = !decide(d, 67) ? 1 : 2 + decide(d, 67);
        } else colourMode = static_cast<int>(d.b.ue());
        if (colourMode < 0 || colourMode > 3) return false;
        m.chroma = static_cast<uint8_t>(colourMode);
    } else {
        m.kind = d.kind ? M_B : M_P;
        uint8_t from[4] = {}; // per quarter: 1 first list, 2 second, 3 both; 0: not sent
        fillMv(d, 0, 0, 0, 4, 4, {0, 0}); fillMv(d, 1, 0, 0, 4, 4, {0, 0});
        if (d.kind == 0) { if (kind > 4) return false; parts = kind > 3 ? 3 : kind; memset(from, 1, 4); }
        else if (kind == 0) { m.direct = true; direct(d, 15); parts = 3; for (int q = 0; q < 4; q++) shapesOfDirect(d, sub, q); fine = d.s->direct8; }
        else if (kind < 4) memset(from, kind, 4);
        else if (kind < 22) {
            static const uint8_t A[9] = {1, 2, 1, 2, 1, 2, 3, 3, 3}, B[9] = {1, 2, 2, 1, 3, 3, 1, 2, 3};
            int k = (kind - 4) >> 1;
            parts = 1 + (kind & 1);
            from[0] = A[k]; from[3] = B[k];
            from[1] = parts == 1 ? A[k] : B[k]; from[2] = parts == 1 ? B[k] : A[k];
        } else if (kind == 22) parts = 3;
        else return false;
        if (parts == 3 && !m.direct) {
            int plainly = 0;
            for (int q = 0; q < 4; q++) {
                int s;
                if (d.kind == 0) {
                    s = cabac ? (decide(d, 21) ? 0 : !decide(d, 22) ? 1 : decide(d, 23) ? 2 : 3) : static_cast<int>(d.b.ue());
                    if (s < 0 || s > 3) return false;
                    sub[q] = static_cast<uint8_t>(s);
                } else {
                    if (!cabac) s = static_cast<int>(d.b.ue());
                    else if (!decide(d, 36)) s = 0;
                    else if (!decide(d, 37)) s = 1 + decide(d, 39);
                    else {
                        s = 3;
                        if (decide(d, 38)) { if (decide(d, 39)) s = 11 + decide(d, 39); else s = 7; }
                        if (s < 11) { s += 2 * decide(d, 39); s += decide(d, 39); }
                    }
                    if (s < 0 || s > 12) return false;
                    static const uint8_t F[13] = {0, 1, 2, 3, 1, 1, 2, 2, 3, 3, 1, 2, 3}, S[13] = {0, 0, 0, 0, 1, 2, 1, 2, 1, 2, 3, 3, 3};
                    from[q] = F[s]; sub[q] = S[s];
                    if (!s) plainly |= 1 << q;
                }
                if (sub[q]) fine = false;
            }
            if (plainly) { direct(d, plainly); for (int q = 0; q < 4; q++) if (plainly >> q & 1) shapesOfDirect(d, sub, q); if (!d.s->direct8) fine = false; }
        }
        if (!m.direct) {
            int8_t done[2][4];
            memcpy(done, d.refs, 8); // those of quarters that were not sent
            for (int l = 0; l < 2; l++) for (int q = 0; q < 4; q++) {
                if (!(from[q] >> l & 1)) continue;
                bool first = parts == 0 ? q == 0 : parts == 1 ? !(q & 1) : parts == 2 ? q < 2 : true;
                int v = first ? readRef(d, l, q, d.kind == 0 && kind == 4 ? 1 : d.counts[l]) : done[l][parts == 0 ? 0 : parts == 1 ? q - 1 : q - 2];
                if (v < 0) return false;
                done[l][q] = static_cast<int8_t>(v);
                if (v > 0) { m.above0[l] = static_cast<uint8_t>(m.above0[l] | 1 << q); if (first && parts < 2) m.above0[l] = static_cast<uint8_t>(m.above0[l] | 1 << (q + 1)); if (first && parts == 0) m.above0[l] |= 15; if (first && parts == 2) m.above0[l] = static_cast<uint8_t>(m.above0[l] | 1 << (q + 2)); }
            }
            memcpy(d.refs, done, 8);
            for (int l = 0; l < 2; l++) {
                if (parts == 0) { if (from[0] >> l & 1) readMv(d, l, 0, 0, 4, 4, done[l][0], 0); }
                else if (parts == 1) { for (int i = 0; i < 2; i++) if (from[i * 2] >> l & 1) readMv(d, l, 0, i * 2, 4, 2, done[l][i * 2], 1); }
                else if (parts == 2) { for (int i = 0; i < 2; i++) if (from[i] >> l & 1) readMv(d, l, i * 2, 0, 2, 4, done[l][i], 2); }
                else for (int q = 0; q < 4; q++) {
                    if (!(from[q] >> l & 1)) continue;
                    int x = (q & 1) * 2, y = (q >> 1) * 2, r = done[l][q], s = sub[q];
                    if (s == 0) readMv(d, l, x, y, 2, 2, r, 0);
                    else if (s == 1) { readMv(d, l, x, y, 2, 1, r, 0); readMv(d, l, x, y + 1, 2, 1, r, 0); }
                    else if (s == 2) { readMv(d, l, x, y, 1, 2, r, 0); readMv(d, l, x + 1, y, 1, 2, r, 0); }
                    else for (int k = 0; k < 4; k++) readMv(d, l, x + (k & 1), y + (k >> 1), 1, 1, r, 0);
                }
            }
        }
        keepRefs(d);
    }
    if (m.kind != M_I16) {
        if (cabac) {
            int v = 0;
            for (int q = 0; q < 4; q++) {
                int a = q & 1 ? !(v >> (q - 1) & 1) : d.a ? !(d.a->cbp >> (q + 1) & 1) : 0, b = q & 2 ? !(v >> (q - 2) & 1) : d.up ? !(d.up->cbp >> (q + 2) & 1) : 0;
                v |= decide(d, 73 + a + 2 * b) << q;
            }
            int a = d.a ? d.a->cbp >> 4 : 0, b = d.up ? d.up->cbp >> 4 : 0;
            if (decide(d, 77 + (a > 0) + 2 * (b > 0))) v |= 16 << decide(d, 81 + (a == 2) + 2 * (b == 2));
            m.cbp = static_cast<uint8_t>(v);
        } else {
            uint32_t v = d.b.ue();
            if (v > 47) return false;
            m.cbp = m.kind < M_I16 ? CBP_INTRA[v] : CBP_INTER[v];
        }
        if (m.kind >= M_P && (m.cbp & 15) && d.p->eight && fine) m.eight = cabac ? decide(d, 399 + (d.a && d.a->eight) + (d.up && d.up->eight)) : d.b.bit();
    }
    if (m.cbp || m.kind == M_I16) {
        int v;
        if (cabac) {
            v = 0;
            int ctx = 60 + (d.lastDelta != 0);
            while (decide(d, ctx)) { ctx = v ? 63 : 62; if (++v > 104) return false; }
            v = v & 1 ? (v + 1) >> 1 : -(v >> 1);
        } else v = d.b.se();
        if (v < -26 || v > 25) return false;
        d.lastDelta = v;
        d.qp = (d.qp + v + 52) % 52;
    } else d.lastDelta = 0;
    m.qp = static_cast<int8_t>(d.qp);
    if ((m.cbp || m.kind == M_I16) && !residual(d)) return false;
    if (intra >= 0) { if (!addIntra(d, whole, colourMode)) return false; }
    else {
        predictAll(d, sub, parts);
        VideoFrame& f = d.now->f;
        uint8_t* y = f.y + d.y * 16 * f.stride + d.x * 16;
        for (int i = 0; i < 16; i++) if (d.blocks >> i & 1) { uint8_t* to = y + ((i >> 3) * 8 + (i >> 1 & 1) * 4) * f.stride + (i >> 2 & 1) * 8 + (i & 1) * 4; if (m.eight) eight(d.co + i * 16, to, f.stride); else four(d.co + i * 16, to, f.stride); }
    }
    addColours(d);
    return true;
}

// ---------------------------------------------------------------------------
// Smoothing the edges of blocks
// ---------------------------------------------------------------------------
static void edge(uint8_t* p, int s, int along, int each, const uint8_t* strong, int alpha, int beta, int index, bool colour) { // four pieces of `each` pixels
    for (int k = 0; k < 4; k++, p += along * each) {
        int b = strong[k];
        if (!b) continue;
        uint8_t* q = p;
        int t = b < 4 ? TC0[(b - 1) * 52 + index] : 0;
        for (int i = 0; i < each; i++, q += along) {
            int p0 = q[-s], p1 = q[-2 * s], q0 = q[0], q1 = q[s];
            if (size(p0 - q0) >= alpha || size(p1 - p0) >= beta || size(q1 - q0) >= beta) continue;
            if (colour) {
                if (b < 4) { int c = t + 1, v = between(-c, ((q0 - p0) * 4 + (p1 - q1) + 4) >> 3, c); q[-s] = clamp8(p0 + v); q[0] = clamp8(q0 - v); }
                else { q[-s] = static_cast<uint8_t>((2 * p1 + p0 + q1 + 2) >> 2); q[0] = static_cast<uint8_t>((2 * q1 + q0 + p1 + 2) >> 2); }
                continue;
            }
            int p2 = q[-3 * s], q2 = q[2 * s];
            bool ap = size(p2 - p0) < beta, aq = size(q2 - q0) < beta;
            if (b < 4) {
                int c = t + ap + aq, v = between(-c, ((q0 - p0) * 4 + (p1 - q1) + 4) >> 3, c);
                if (ap) q[-2 * s] = static_cast<uint8_t>(p1 + between(-t, (p2 + ((p0 + q0 + 1) >> 1) - 2 * p1) >> 1, t));
                if (aq) q[s] = static_cast<uint8_t>(q1 + between(-t, (q2 + ((p0 + q0 + 1) >> 1) - 2 * q1) >> 1, t));
                q[-s] = clamp8(p0 + v); q[0] = clamp8(q0 - v);
                continue;
            }
            bool flat = size(p0 - q0) < (alpha >> 2) + 2;
            if (flat && ap) { int p3 = q[-4 * s]; q[-s] = static_cast<uint8_t>((p2 + 2 * p1 + 2 * p0 + 2 * q0 + q1 + 4) >> 3); q[-2 * s] = static_cast<uint8_t>((p2 + p1 + p0 + q0 + 2) >> 2); q[-3 * s] = static_cast<uint8_t>((2 * p3 + 3 * p2 + p1 + p0 + q0 + 4) >> 3); }
            else q[-s] = static_cast<uint8_t>((2 * p1 + p0 + q1 + 2) >> 2);
            if (flat && aq) { int q3 = q[3 * s]; q[0] = static_cast<uint8_t>((p1 + 2 * p0 + 2 * q0 + 2 * q1 + q2 + 4) >> 3); q[s] = static_cast<uint8_t>((p0 + q0 + q1 + q2 + 2) >> 2); q[2 * s] = static_cast<uint8_t>((2 * q3 + 3 * q2 + q1 + q0 + p0 + 4) >> 3); }
            else q[0] = static_cast<uint8_t>((2 * q1 + q0 + p1 + 2) >> 2);
        }
    }
}
static bool moved(const Frame& f, int a8, int a4, int b8, int b4) { // whether two blocks come from different places
    int32_t a0 = f.ref[0][a8], a1 = f.ref[1][a8], b0 = f.ref[0][b8], b1 = f.ref[1][b8];
    auto far = [](Mv x, Mv y) { return size(x.x - y.x) >= 4 || size(x.y - y.y) >= 4; };
    Mv p0 = f.mv[0][a4], p1 = f.mv[1][a4], q0 = f.mv[0][b4], q1 = f.mv[1][b4];
    if (!((a0 == b0 && a1 == b1) || (a0 == b1 && a1 == b0))) return true;
    auto pair = [&](int32_t r, Mv x, Mv y) { return r >= 0 && far(x, y); };
    bool straight = pair(a0, p0, q0) || pair(a1, p1, q1), crossed = pair(a0, p0, q1) || pair(a1, p1, q0);
    if (a0 != a1) return a0 == b0 ? straight : crossed;
    return straight && crossed;
}
static void smooth(H264& d) {
    Frame& f = *d.now;
    VideoFrame& v = f.f;
    for (int my = 0; my < d.mh; my++) { for (int mx = 0; mx < d.mw; mx++) {
        int at = my * d.mw + mx;
        const Mb& m = d.mbs[at];
        if (m.slice < 0) continue;
        const SliceInfo& s = d.slices[m.slice];
        if (s.off == 1) continue;
        bool intra = m.kind <= M_PCM;
        for (int turn = 0; turn < 2; turn++) for (int e = 0; e < 4; e++) { // standing edges, then lying ones
            const Mb* n = &m;
            int other = at;
            if (!e) { if (turn ? !my : !mx) continue; other = turn ? at - d.mw : at - 1; n = d.mbs + other; if (n->slice < 0 || (s.off == 2 && n->slice != m.slice)) continue; }
            else if (m.eight && (e & 1)) continue;
            uint8_t strong[4];
            if (intra || n->kind <= M_PCM) memset(strong, e ? 3 : 4, 4);
            else {
                if (e && m.skip && !m.direct) continue;
                bool any = false;
                for (int k = 0; k < 4; k++) {
                    int b4 = turn ? e * 4 + k : k * 4 + e, a4 = e ? (turn ? b4 - 4 : b4 - 1) : turn ? 12 + k : k * 4 + 3;
                    strong[k] = (m.some >> b4 & 1) || (n->some >> a4 & 1) ? 2 : moved(f, other * 4 + (a4 >> 3) * 2 + (a4 >> 1 & 1), other * 16 + a4, at * 4 + (b4 >> 3) * 2 + (b4 >> 1 & 1), at * 16 + b4);
                    if (strong[k]) any = true;
                }
                if (!any) continue;
            }
            int qp = (m.qp + n->qp + 1) >> 1, ia = between(0, qp + s.alpha, 51), ib = between(0, qp + s.beta, 51);
            uint8_t* y = v.y + (my * 16 + (turn ? e * 4 : 0)) * v.stride + mx * 16 + (turn ? 0 : e * 4);
            if (ALPHA[ia] && BETA[ib]) edge(y, turn ? v.stride : 1, turn ? 1 : v.stride, 4, strong, ALPHA[ia], BETA[ib], ia, false);
            if (e & 1) continue;
            for (int k = 0; k < 2; k++) {
                qp = (chromaQp(d, k, m.qp) + chromaQp(d, k, n->qp) + 1) >> 1; ia = between(0, qp + s.alpha, 51); ib = between(0, qp + s.beta, 51);
                uint8_t* c = (k ? v.v : v.u) + (my * 8 + (turn ? e * 2 : 0)) * v.half + mx * 8 + (turn ? 0 : e * 2);
                if (ALPHA[ia] && BETA[ib]) edge(c, turn ? v.half : 1, turn ? 1 : v.half, 2, strong, ALPHA[ia], BETA[ib], ia, true);
            }
        }
    } }
}

// ---------------------------------------------------------------------------
// Slices and pictures
// ---------------------------------------------------------------------------
struct Marks { bool idr, slides, longIdr; int n; struct { uint8_t what; int32_t a, b; } list[40]; };
static void steps(H264& d) {
    static const uint8_t N4[6][3] = {{10, 16, 13}, {11, 18, 14}, {13, 20, 16}, {14, 23, 18}, {16, 25, 20}, {18, 29, 23}};
    static const uint8_t N8[6][6] = {{20, 18, 32, 19, 25, 24}, {22, 19, 35, 21, 28, 26}, {26, 23, 42, 24, 33, 31}, {28, 25, 45, 26, 35, 33}, {32, 28, 51, 30, 40, 38}, {36, 32, 58, 34, 46, 43}};
    for (int q = 0; q < 6; q++) {
        for (int l = 0; l < 6; l++) for (int i = 0; i < 16; i++) { int z = ZIG4[i], x = z & 3, y = z >> 2; d.four[l][q][z] = static_cast<uint32_t>(d.p->four[l][i]) * N4[q][!(x & 1) && !(y & 1) ? 0 : (x & 1) && (y & 1) ? 1 : 2]; }
        for (int l = 0; l < 2; l++) for (int i = 0; i < 64; i++) {
            int z = ZIG8[i], x = z & 7, y = z >> 3, k = !(x & 3) && !(y & 3) ? 0 : (x & 1) && (y & 1) ? 1 : (x & 3) == 2 && (y & 3) == 2 ? 2 : (!(x & 3) && (y & 1)) || ((x & 1) && !(y & 3)) ? 3 : (!(x & 3) && (y & 3) == 2) || ((x & 3) == 2 && !(y & 3)) ? 4 : 5;
            d.eight[l][q][z] = static_cast<uint32_t>(d.p->big[l][i]) * N8[q][k];
        }
    }
}
static bool slice(H264& d, int nal, Bits b, int64_t time, Marks& marks) {
    bool idr = (nal & 31) == 5;
    int refIdc = nal >> 5 & 3;
    uint32_t first = b.ue(), kind = b.ue() % 5, pps = b.ue();
    if (pps > 63 || !d.pps[pps].there || kind > 2) return false;
    d.p = &d.pps[pps]; d.s = &d.sps[d.p->sps];
    d.kind = static_cast<int>(kind);
    d.refIdc = refIdc;
    if (!d.now && (first || !sized(d, *d.s, d.p->sps))) return false;
    if (d.p->sps != d.onSps || static_cast<int>(first) >= d.mw * d.mh) return false;
    int number = static_cast<int>(b.get(d.s->frameBits));
    if (idr) b.ue();
    int32_t low = 0, d0 = 0, bottom = 0;
    if (d.s->pocKind == 0) { low = static_cast<int32_t>(b.get(d.s->pocBits)); if (d.p->pocMore) bottom = b.se(); }
    else if (d.s->pocKind == 1 && !d.s->deltaZero) { d0 = b.se(); if (d.p->pocMore) b.se(); }
    if (d.p->redundant && b.ue()) return true;                // a second copy
    if (!d.now) { // the first slice of a picture
        if (idr) { for (Frame& f : d.frames) f.use = 0; d.pocHigh = d.pocLow = d.frameOffset = 0; d.lastNumber = 0; d.lastFive = false; }
        Frame* f = newFrame(d);
        if (!f) return false;
        int32_t poc, top = 1 << d.s->frameBits;
        if (d.lastFive) { d.lastNumber = 0; d.frameOffset = 0; }
        if (d.s->pocKind == 0) {
            int32_t range = 1 << d.s->pocBits, high = d.pocHigh;
            if (low < d.pocLow && d.pocLow - low >= range / 2) high += range; else if (low > d.pocLow && low - d.pocLow > range / 2) high -= range;
            poc = high + low;
            if (bottom < 0) poc += bottom;
            if (refIdc) { d.pocHigh = high; d.pocLow = low; }
        } else {
            int32_t offset = idr ? 0 : d.frameOffset + (d.lastNumber > number ? top : 0);
            d.frameOffset = offset;
            if (d.s->pocKind == 2) poc = idr ? 0 : 2 * (offset + number) - !refIdc;
            else {
                int32_t n = d.s->cycle ? offset + number : 0, sum = 0;
                if (!refIdc && n > 0) n--;
                poc = 0;
                for (int i = 0; i < d.s->cycle; i++) sum += d.s->offsets[i];
                if (n > 0) { poc = (n - 1) / d.s->cycle * sum; for (int i = 0; i <= (n - 1) % d.s->cycle; i++) poc += d.s->offsets[i]; }
                if (!refIdc) poc += d.s->offsetNonRef;
                poc += d0;
                if (d.s->offsetTop < 0) poc += d.s->offsetTop;
            }
        }
        d.lastNumber = number;
        d.lastFive = false;
        f->poc = poc; f->number = number;
        f->f.y = f->room; f->f.u = f->room + static_cast<size_t>(d.mw) * static_cast<size_t>(d.mh) * 256; f->f.v = f->f.u + static_cast<size_t>(d.mw) * static_cast<size_t>(d.mh) * 64;
        f->plane[0] = f->f.y; f->plane[1] = f->f.u; f->plane[2] = f->f.v;
        f->f.time = time;
        d.now = f;
        for (int i = 0; i < d.mw * d.mh; i++) d.mbs[i].slice = -1;
        d.sliceCount = 0;
        size_t n = static_cast<size_t>(d.mw) * static_cast<size_t>(d.mh);
        memset(f->ref[0], 255, n * 32); memset(f->refIdx[0], 255, n * 8);
    }
    if (d.sliceCount >= d.mw * d.mh) return false;
    d.slice = d.sliceCount++;
    SliceInfo& info = d.slices[d.slice];
    info = {1, 0, 0};
    d.spatial = d.kind == 1 && b.bit();
    d.counts[0] = d.kind == 2 ? 0 : d.p->refs[0]; d.counts[1] = d.kind == 1 ? d.p->refs[1] : 0;
    if (d.kind < 2 && b.bit()) { d.counts[0] = static_cast<int>(b.ue()) + 1; if (d.kind == 1) d.counts[1] = static_cast<int>(b.ue()) + 1; }
    if (d.counts[0] > 32 || d.counts[1] > 32 || d.counts[0] < 0 || d.counts[1] < 0) return false;
    d.weightKind = 0;
    if (d.kind < 2) {
        if (!makeLists(d, d.now->number, d.now->poc)) return false;
        for (int l = 0; l <= d.kind; l++) if (!reorder(d, b, l, number)) return false;
        for (int l = 0; l <= d.kind; l++) {
            Frame* some = nullptr;
            for (int i = 0; i < d.counts[l] && !some; i++) some = d.lists[l][i];
            if (!some) return false;
            for (int i = 0; i < d.counts[l]; i++) { if (!d.lists[l][i]) d.lists[l][i] = some; d.ids[l][i] = d.lists[l][i]->id; } // lost ones: the nearest there is
        }
        if (d.kind ? d.p->bi == 1 : d.p->weighted) {
            d.weightKind = 1;
            d.weightY = static_cast<int>(b.ue()); d.weightC = static_cast<int>(b.ue());
            if (d.weightY > 7 || d.weightC > 7 || d.weightY < 0 || d.weightC < 0) return false;
            for (int l = 0; l <= d.kind; l++) for (int i = 0; i < d.counts[l]; i++) {
                Weight& w = d.weights[l][i];
                w = {{static_cast<int16_t>(1 << d.weightY), static_cast<int16_t>(1 << d.weightC), static_cast<int16_t>(1 << d.weightC)}, {0, 0, 0}};
                if (b.bit()) { w.w[0] = static_cast<int16_t>(b.se()); w.o[0] = static_cast<int16_t>(b.se()); }
                if (b.bit()) for (int k = 1; k < 3; k++) { w.w[k] = static_cast<int16_t>(b.se()); w.o[k] = static_cast<int16_t>(b.se()); }
            }
        }
        if (d.kind) {
            if (d.p->bi == 2) d.weightKind = 2;
            for (int i = 0; i < d.counts[0]; i++) for (int j = 0; j < d.counts[1]; j++) {
                Frame *a = d.lists[0][i], *c = d.lists[1][j];
                int td = between(-128, c->poc - a->poc, 127), tb = between(-128, d.now->poc - a->poc, 127), s = 256;
                if (td) { int tx = (16384 + size(td / 2)) / td; s = between(-1024, (tb * tx + 32) >> 6, 1023); }
                if (!j) d.scale[i] = s;
                d.implicit[i][j] = static_cast<int16_t>(!td || a->use == 2 || c->use == 2 || (s >> 2) < -64 || (s >> 2) > 128 ? 32 : s >> 2);
            }
        }
    }
    if (refIdc) {
        marks.idr = idr; marks.slides = false; marks.n = 0; marks.longIdr = false;
        if (idr) { b.bit(); marks.longIdr = b.bit(); }
        else if (!b.bit()) marks.slides = true;
        else while (true) {
            uint32_t what = b.ue();
            if (!what) break;
            if (what > 6 || marks.n >= 40) return false;
            auto& m = marks.list[marks.n++];
            m = {static_cast<uint8_t>(what), 0, 0};
            if (what == 1 || what == 3) m.a = static_cast<int32_t>(b.ue());
            if (what == 2) m.a = static_cast<int32_t>(b.ue());
            if (what == 3 || what == 6) m.b = static_cast<int32_t>(b.ue());
            if (what == 4) m.a = static_cast<int32_t>(b.ue());
        }
    }
    d.initIdc = d.p->cabac && d.kind != 2 ? static_cast<int>(b.ue()) + 1 : 0;
    if (d.initIdc < 0 || d.initIdc > 3) return false;
    d.qp = d.p->qp + b.se();
    if (d.qp < 0 || d.qp > 51) return false;
    if (d.p->control) { uint32_t off = b.ue(); info.off = static_cast<int8_t>(off > 2 ? 1 : off); if (off != 1) { info.alpha = static_cast<int8_t>(between(-12, b.se() * 2, 12)); info.beta = static_cast<int8_t>(between(-12, b.se() * 2, 12)); } } else info.off = 0;
    if (b.over()) return false;
    steps(d);
    memset(d.co, 0, sizeof(d.co));
    d.lastDelta = 0;
    d.at = static_cast<int>(first);
    d.b = b;
    if (d.p->cabac) {
        size_t from = (b.at + 7) >> 3;
        const int8_t* t = CTX_START + d.initIdc * 313 * 2;
        for (int i = 0; i < 436; i++) {
            int k = i < 276 ? i : i < 399 ? 0 : i - 399 + 276, v = between(1, (t[k * 2] * d.qp >> 4) + t[k * 2 + 1], 126);
            d.states[i] = static_cast<uint8_t>(v <= 63 ? (63 - v) << 1 : (v - 64) << 1 | 1);
        }
        cabacStart(d.c, b.d + from, b.d + b.n);
    }
    int run = -1, end = d.mw * d.mh;
    for (; d.at < end; d.at++) {
        d.x = d.at % d.mw; d.y = d.at / d.mw;
        startMb(d);
        if (d.p->cabac) {
            bool skip = false;
            if (d.kind < 2) skip = decide(d, (d.kind ? 24 : 11) + (d.a && !d.a->skip) + (d.up && !d.up->skip));
            if (skip) skipped(d); else if (!macroblock(d)) return false;
            if (d.c.p > d.c.end + 16) return false;
            if (closing(d)) return true;
        } else {
            if (d.kind < 2) {
                if (run < 0) run = static_cast<int>(d.b.ue());
                if (run > 0) { skipped(d); run--; if (!run && !d.b.more()) return true; continue; }
                run = -1;
                if (!d.b.more()) { d.m->slice = -1; return true; }
            }
            if (!macroblock(d) || d.b.over()) return false;
            if (!d.b.more()) return true;
        }
    }
    return true;
}
static void mark(H264& d, const Marks& marks) { // which pictures stay
    Frame* now = d.now;
    if (marks.idr) { now->use = marks.longIdr ? 2 : 1; now->longIndex = 0; return; }
    if (marks.slides) { makeLists(d, now->number, now->poc); slide(d); now->use = 1; return; }
    int top = 1 << d.s->frameBits;
    now->use = 1;
    auto wrap = [&](const Frame& f) { return f.number > now->number ? f.number - top : f.number; };
    for (int i = 0; i < marks.n; i++) {
        const auto& m = marks.list[i];
        for (Frame& f : d.frames) {
            if (&f == now && m.what != 5) continue;
            if (m.what == 1 && f.use == 1 && wrap(f) == now->number - (m.a + 1)) f.use = 0;
            else if (m.what == 2 && f.use == 2 && f.longIndex == m.a) f.use = 0;
            else if (m.what == 3) { if (f.use == 1 && wrap(f) == now->number - (m.a + 1)) { for (Frame& g : d.frames) if (g.use == 2 && g.longIndex == m.b) g.use = 0; f.use = 2; f.longIndex = m.b; break; } }
            else if (m.what == 4 && f.use == 2 && f.longIndex >= m.a) f.use = 0;
            else if (m.what == 5 && &f != now) f.use = 0;
            else if (m.what == 6 && f.use == 2 && f.longIndex == m.b) f.use = 0;
        }
        if (m.what == 5) { now->number = 0; now->poc = 0; d.lastFive = true; d.pocHigh = 0; d.pocLow = 0; }
        if (m.what == 6) { now->use = 2; now->longIndex = m.b; }
    }
    int n = 0;
    Frame* old = nullptr;
    for (Frame& f : d.frames) if (f.use) { n++; if (&f != now && (!old || f.id < old->id)) old = &f; }
    if (n > most(d.s->refs, 1) && old) old->use = 0;
}
static Bits unwrap(H264& d, const uint8_t* p, size_t n) { // without the bytes that keep start codes out
    if (n > d.rawCap) { size_t cap = n + n / 2 + 64; uint8_t* r = static_cast<uint8_t*>(krealloc(d.raw, cap)); if (!r) return {nullptr, 0, 0}; d.raw = r; d.rawCap = cap; }
    size_t k = 0;
    int zeros = 0;
    for (size_t i = 0; i < n; i++) {
        if (zeros == 2 && p[i] == 3) { zeros = 0; continue; }
        zeros = p[i] ? 0 : zeros < 2 ? zeros + 1 : 2;
        d.raw[k++] = p[i];
    }
    return {d.raw, k, 0};
}

H264* h264Open() {
    H264* d = static_cast<H264*>(kmallocAny(sizeof(H264)));
    if (!d) return nullptr;
    memset(static_cast<void*>(d), 0, sizeof(*d));
    d->lengthSize = 4;
    lookups(*d);
    return d;
}
void h264Close(H264* d) {
    if (!d) return;
    for (Frame& f : d->frames) freeFrame(f);
    kfree(d->mbs); kfree(d->slices); kfree(d->raw);
    kfree(d);
}
const char* h264Problem(const H264* d) { return d->problem; }
void h264Flush(H264* d) { for (Frame& f : d->frames) f.use = 0; }
bool h264Setup(H264* d, const uint8_t* a, size_t n) {
    if (n < 7 || a[0] != 1) return false;
    d->lengthSize = (a[4] & 3) + 1;
    size_t at = 6;
    bool some = false;
    int count = a[5] & 31;
    for (int turn = 0; turn < 2; turn++) {
        for (int i = 0; i < count; i++) {
            if (at + 2 > n) return some;
            size_t len = static_cast<size_t>(a[at] << 8 | a[at + 1]);
            at += 2;
            if (len < 2 || len > n - at) return some;
            Bits b = unwrap(*d, a + at + 1, len - 1);
            if (b.d) { if (turn) some = readPps(*d, b) || some; else if (!readSps(*d, b)) { if (!d->problem) d->problem = "the video's header is broken"; return false; } }
            at += len;
        }
        if (!turn) { if (at >= n) return false; count = a[at++]; }
    }
    return some;
}
VideoFrame* h264Decode(H264* d, const uint8_t* s, size_t n, int64_t time) {
    size_t at = 0, len = static_cast<size_t>(d->lengthSize);
    Marks marks = {};
    marks.slides = true;
    int refIdc = 0;
    d->now = nullptr;
    while (at + len < n) {
        size_t k = 0;
        for (size_t i = 0; i < len; i++) k = k << 8 | s[at + i];
        at += len;
        if (k > n - at) k = n - at;
        if (k > 1) {
            int nal = s[at], kind = nal & 31;
            if (kind == 7 || kind == 8 || kind == 1 || kind == 5) {
                Bits b = unwrap(*d, s + at + 1, k - 1);
                if (b.d) { if (kind == 7) readSps(*d, b); else if (kind == 8) readPps(*d, b); else { slice(*d, nal, b, time, marks); refIdc = nal >> 5 & 3; } }
            }
        }
        at += k;
    }
    Frame* f = d->now;
    if (!f) return nullptr;
    // What did not arrive looks as before.
    Frame* last = nullptr;
    for (Frame& x : d->frames) if (&x != f && x.room && x.use && (!last || x.id > last->id)) last = &x;
    for (int i = 0; i < d->mw * d->mh; i++) if (d->mbs[i].slice < 0 && last) {
        int x = i % d->mw, y = i / d->mw;
        for (int j = 0; j < 16; j++) { size_t o = static_cast<size_t>((y * 16 + j) * f->f.stride + x * 16); memcpy(f->f.y + o, last->plane[0] + o, 16); }
        for (int j = 0; j < 8; j++) { size_t o = static_cast<size_t>((y * 8 + j) * f->f.half + x * 8); memcpy(f->f.u + o, last->plane[1] + o, 8); memcpy(f->f.v + o, last->plane[2] + o, 8); }
    }
    smooth(*d);
    if (refIdc) mark(*d, marks);
    const Sps& p = *d->s;
    f->f.w = d->mw * 16 - p.left - p.right; f->f.h = d->mh * 16 - p.top - p.bottom;
    f->f.y = f->plane[0] + p.top * f->f.stride + p.left;
    f->f.u = f->plane[1] + p.top / 2 * f->f.half + p.left / 2; f->f.v = f->plane[2] + p.top / 2 * f->f.half + p.left / 2;
    f->f.held = 1;
    d->now = nullptr;
    return &f->f;
}

// ---- For the screen ----
static uint8_t limit8(int v) { return static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v); }
static void across(const uint8_t* a, const uint8_t* b, int part, int from, uint8_t* line, uint8_t* out, int to) { // two rows into one, then that to another width
    const uint8_t* s = a;
    if (part) { for (int i = 0; i < from; i++) line[i] = static_cast<uint8_t>((a[i] * (256 - part) + b[i] * part) >> 8); s = line; }
    if (from == to) { memcpy(out, s, static_cast<size_t>(to)); return; }
    int step = static_cast<int>((static_cast<int64_t>(from) << 16) / to), at = step / 2 - 32768, last = (from - 1) << 16;
    for (int i = 0; i < to; i++, at += step) {
        int p = at < 0 ? 0 : at > last ? last : at, k = p >> 16, f = p >> 8 & 255;
        out[i] = static_cast<uint8_t>(k + 1 < from ? (s[k] * (256 - f) + s[k + 1] * f) >> 8 : s[k]);
    }
}
void videoToPixels(const VideoFrame& f, uint32_t* out, int w, int h, int stride) {
    int cw = f.w / 2, ch = f.h / 2;
    if (w < 1 || h < 1 || cw < 1 || ch < 1) return;
    size_t size = static_cast<size_t>(w);
    uint8_t* room = static_cast<uint8_t*>(kmallocAny(3 * size + static_cast<size_t>(f.w)));
    if (!room) return;
    uint8_t *y = room, *u = y + size, *v = u + size, *line = v + size;
    bool fine = f.h >= 720 || f.w >= 1280; // colours as in HD or as in old television
    const int rv = fine ? 459 : 409, gu = fine ? 55 : 100, gv = fine ? 136 : 208, bu = fine ? 541 : 516;
    int colour = -1;
    for (int r = 0; r < h; r++) {
        auto pick = [&](int from, int* part) { int64_t at = ((static_cast<int64_t>(2 * r + 1) * from << 16) / h - 65536) / 2; if (at < 0) at = 0; int k = static_cast<int>(at >> 16); *part = k + 1 < from ? static_cast<int>(at >> 8 & 255) : 0; return k < from ? k : from - 1; };
        int part, k = pick(f.h, &part);
        across(f.y + k * f.stride, f.y + (part ? k + 1 : k) * f.stride, part, f.w, line, y, w);
        k = pick(ch, &part);
        part &= ~31;
        if (colour != (k << 8 | part)) {
            colour = k << 8 | part;
            across(f.u + k * f.half, f.u + (part ? k + 1 : k) * f.half, part, cw, line, u, w);
            across(f.v + k * f.half, f.v + (part ? k + 1 : k) * f.half, part, cw, line, v, w);
        }
        uint32_t* o = out + static_cast<size_t>(r) * static_cast<size_t>(stride);
        for (int i = 0; i < w; i++) {
            int l = 298 * (y[i] - 16) + 128, a = u[i] - 128, b = v[i] - 128;
            o[i] = 0xFF000000u | static_cast<uint32_t>(limit8((l + rv * b) >> 8)) << 16 | static_cast<uint32_t>(limit8((l - gu * a - gv * b) >> 8)) << 8 | limit8((l + bu * a) >> 8);
        }
    }
    kfree(room);
}
