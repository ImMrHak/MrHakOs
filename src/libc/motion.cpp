#include <motion.hpp>
#include <heap.hpp>
#include <emmintrin.h>

// Pictures on their way from one place to another. Everything here only computes;
// desktop.cpp decides what moves and shows each picture. This is what every graphics
// card gets: four pixels at a time with the vector instructions of the processor.

static inline uint32_t blend(uint32_t a, uint32_t b, uint32_t t) { // t: 0 (a) to 256 (b)
    const uint32_t s = 256 - t;
    return ((((a & 0xFF00FF) * s + (b & 0xFF00FF) * t) >> 8) & 0xFF00FF) | ((((a & 0xFF00) * s + (b & 0xFF00) * t) >> 8) & 0xFF00);
}
static inline __m128i load4(const uint32_t* p) { return _mm_loadu_si128(reinterpret_cast<const __m128i*>(p)); }
static inline void store4(uint32_t* p, __m128i v) { _mm_storeu_si128(reinterpret_cast<__m128i*>(p), v); }
static inline __m128i wide(int v) { return _mm_set1_epi16(static_cast<short>(v)); }
// The same as blend(), for the 16-bit channels of two pixels.
static inline __m128i blend2(__m128i a, __m128i b, __m128i s, __m128i t) { return _mm_srli_epi16(_mm_add_epi16(_mm_mullo_epi16(a, s), _mm_mullo_epi16(b, t)), 8); }
static inline __m128i blend4(__m128i a, __m128i b, __m128i s, __m128i t) {
    const __m128i none = _mm_setzero_si128();
    return _mm_packus_epi16(blend2(_mm_unpacklo_epi8(a, none), _mm_unpacklo_epi8(b, none), s, t), blend2(_mm_unpackhi_epi8(a, none), _mm_unpackhi_epi8(b, none), s, t));
}
void pixelsMix(uint32_t* to, const uint32_t* a, const uint32_t* b, size_t n, int part) {
    const uint32_t t = static_cast<uint32_t>(part);
    const __m128i vt = wide(part), vs = wide(256 - part);
    size_t i = 0;
    for (; i + 4 <= n; i += 4) {
        const __m128i x = load4(a + i), y = load4(b + i);
        store4(to + i, _mm_movemask_epi8(_mm_cmpeq_epi32(x, y)) == 0xFFFF ? y : blend4(x, y, vs, vt));
    }
    for (; i < n; i++) to[i] = a[i] == b[i] ? b[i] : blend(a[i], b[i], t);
}
// To the memory of the screen, past the caches.
void pixelsOut(volatile uint32_t* to, const uint32_t* from, size_t n) {
    uint32_t* d = const_cast<uint32_t*>(to);
    for (; n && reinterpret_cast<uintptr_t>(d) & 15; n--) _mm_stream_si32(reinterpret_cast<int*>(d++), static_cast<int>(*from++));
    for (; n >= 16; n -= 16, d += 16, from += 16) for (int k = 0; k < 16; k += 4) _mm_stream_si128(reinterpret_cast<__m128i*>(d + k), load4(from + k));
    for (; n; n--) _mm_stream_si32(reinterpret_cast<int*>(d++), static_cast<int>(*from++));
    _mm_sfence();
}
int glide(int t, int length) { // 0..1024: quick at first, then it settles
    if (t <= 0) return 0;
    if (t >= length) return 1024;
    int left = 1024 - t * 1024 / length;
    return 1024 - ((left * left >> 10) * left >> 10);
}
Rect between(const Rect& a, const Rect& b, int t) {
    auto one = [t](int x, int y) { return x + (y - x) * t / 1024; };
    return {one(a.x, b.x), one(a.y, b.y), one(a.w, b.w), one(a.h, b.h)};
}

struct Steps { int* at; uint16_t* part; }; // where each point comes from, and how much of the next one
// One point between four, as channels of 16 bits in the lower half.
static inline __m128i pick(const uint32_t* up, const uint32_t* down, int x, int px, __m128i s, __m128i t) {
    const __m128i none = _mm_setzero_si128();
    const __m128i u = _mm_unpacklo_epi8(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(up + x)), none), d = _mm_unpacklo_epi8(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(down + x)), none);
    const __m128i h = blend2(_mm_unpacklo_epi64(u, d), _mm_unpackhi_epi64(u, d), wide(256 - px), wide(px));
    return blend2(h, _mm_unpackhi_epi64(h, h), s, t);
}

bool motionStart(Motion& m, const Rect& all, const uint32_t* canvas, int wide, bool two) {
    m.all = all;
    size_t n = static_cast<size_t>(all.w) * static_cast<size_t>(all.h);
    m.old = static_cast<uint32_t*>(kmallocAny(n * 4));
    m.out = static_cast<uint32_t*>(kmallocAny(n * 4));
    m.other = two ? static_cast<uint32_t*>(kmallocAny(n * 4)) : nullptr;
    m.steps = static_cast<int*>(kmallocAny(static_cast<size_t>(all.w + all.h) * 2 * (sizeof(int) + sizeof(uint16_t))));
    if (!m.old || !m.out || !m.steps || (two && !m.other)) { motionEnd(m); return false; }
    m.now = canvas + static_cast<size_t>(all.y) * static_cast<size_t>(wide) + all.x;
    m.wide = wide;
    for (int y = 0; y < all.h; y++) __builtin_memcpy(m.old + static_cast<size_t>(y) * static_cast<size_t>(all.w), m.now + static_cast<size_t>(y) * static_cast<size_t>(wide), static_cast<size_t>(all.w) * 4);
    return true;
}
void motionEnd(Motion& m) { kfree(m.old); kfree(m.out); kfree(m.other); kfree(m.steps); m.old = m.out = m.other = nullptr; m.steps = nullptr; }

// from and to: the place before and after, empty when it was or will be nowhere.
// at: where it is just now; t: how far the rest has come, solid: how solid it is (0..256).
void motionFrame(Motion& m, const Rect& from, const Rect& to, const Rect& at, int t, int solid) {
    const Rect& r = m.all;
    if (r.w < 2) return;
    if (m.other) { uint32_t* last = m.out; m.out = m.other; m.other = last; }
    int x0 = at.x < r.x ? r.x : at.x, x1 = at.x + at.w > r.x + r.w ? r.x + r.w : at.x + at.w;
    uint16_t* parts = reinterpret_cast<uint16_t*>(m.steps + 2 * (r.w + r.h));
    // Too large for a fine picture in the time of one: the nearest point will do.
    const bool fine = static_cast<int64_t>(r.w) * r.h < 2600000;
    Steps a = {m.steps, parts}, b = {m.steps + r.w, parts + r.w};
    auto column = [&](Steps& s, const Rect& q) { // only for what can be seen
        for (int x = x0; x < x1; x++) {
            int64_t p = (static_cast<int64_t>(2 * (x - at.x) + 1) * q.w * 128) / at.w - 128;
            int c = q.x - r.x + static_cast<int>(p >> 8), f = fine ? static_cast<int>(p & 255) : 0;
            if (c < 0) { c = 0; f = 0; }
            if (c >= r.w - 1) { c = r.w - 2; f = 256; } // all of the last one
            s.at[x - r.x] = c; s.part[x - r.x] = static_cast<uint16_t>(f);
        }
    };
    if (from.w && at.w > 0) column(a, from);
    if (to.w && at.w > 0) column(b, to);
    auto line = [&](const Rect& q, int y, int* up, uint32_t* f) {
        int64_t p = (static_cast<int64_t>(2 * (y - at.y) + 1) * q.h * 128) / at.h - 128;
        int c = q.y - r.y + static_cast<int>(p >> 8), k = fine ? static_cast<int>(p & 255) : 0;
        if (c < 0) { c = 0; k = 0; }
        if (c >= r.h - 1) { c = r.h - 1; k = 0; }
        *up = c; *f = static_cast<uint32_t>(k);
    };
    for (int y = r.y; y < r.y + r.h; y++) {
        const uint32_t *old = m.old + static_cast<size_t>(y - r.y) * static_cast<size_t>(r.w), *now = m.now + static_cast<size_t>(y - r.y) * static_cast<size_t>(m.wide);
        uint32_t* out = m.out + static_cast<size_t>(y - r.y) * static_cast<size_t>(r.w);
        const bool crossed = at.h > 0 && at.w > 0 && y >= at.y && y < at.y + at.h && x1 > x0;
        // What is covered completely needs nothing below it.
        const int hide = crossed && solid >= 256 ? x0 - r.x : r.w, on = crossed && solid >= 256 ? x1 - r.x : r.w;
        pixelsMix(out, old, now, static_cast<size_t>(hide), t);
        pixelsMix(out + on, old + on, now + on, static_cast<size_t>(r.w - on), t);
        // Where it has been the new picture shows, where it will be still the old one.
        auto lay = [&](const Rect& q, const uint32_t* what) {
            if (!q.w || y < q.y || y >= q.y + q.h) return;
            int l = q.x < r.x ? 0 : q.x - r.x, e = q.x + q.w > r.x + r.w ? r.w : q.x + q.w - r.x;
            if (e > l) __builtin_memcpy(out + l, what + l, static_cast<size_t>(e - l) * 4);
        };
        lay(to, old);
        lay(from, now);
        if (!crossed) continue;
        int ua = 0, ub = 0;
        uint32_t fa = 0, fb = 0;
        if (from.w) line(from, y, &ua, &fa);
        if (to.w) line(to, y, &ub, &fb);
        const uint32_t *a0 = m.old + static_cast<size_t>(ua) * static_cast<size_t>(r.w), *a1 = fa ? a0 + r.w : a0;
        const uint32_t *b0 = m.now + static_cast<size_t>(ub) * static_cast<size_t>(m.wide), *b1 = fb ? b0 + m.wide : b0;
        const __m128i at1 = wide(static_cast<int>(fa)), as = wide(256 - static_cast<int>(fa)), bt = wide(static_cast<int>(fb)), bs = wide(256 - static_cast<int>(fb));
        const __m128i pt = wide(t), ps = wide(256 - t), st = wide(solid), ss = wide(256 - solid), none = _mm_setzero_si128();
        const bool both = from.w && to.w;
        auto point = [&](int x) {
            if (both) return blend2(pick(a0, a1, a.at[x], a.part[x], as, at1), pick(b0, b1, b.at[x], b.part[x], bs, bt), ps, pt);
            return from.w ? pick(a0, a1, a.at[x], a.part[x], as, at1) : pick(b0, b1, b.at[x], b.part[x], bs, bt);
        };
        int x = x0 - r.x;
        const int end = x1 - r.x;
        for (; x + 2 <= end; x += 2) {
            __m128i v = _mm_unpacklo_epi64(point(x), point(x + 1));
            __m128i* o = reinterpret_cast<__m128i*>(out + x);
            if (solid < 256) v = blend2(_mm_unpacklo_epi8(_mm_loadl_epi64(o), none), v, ss, st);
            _mm_storel_epi64(o, _mm_packus_epi16(v, v));
        }
        if (x < end) {
            __m128i v = point(x);
            if (solid < 256) v = blend2(_mm_unpacklo_epi8(_mm_cvtsi32_si128(static_cast<int>(out[x])), none), v, ss, st);
            out[x] = static_cast<uint32_t>(_mm_cvtsi128_si32(_mm_packus_epi16(v, v)));
        }
    }
}
