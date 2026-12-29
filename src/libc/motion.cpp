#include <motion.hpp>
#include <heap.hpp>

// Pictures on their way from one place to another. Everything here only computes;
// desktop.cpp decides what moves and shows each picture.

static inline uint32_t blend(uint32_t a, uint32_t b, uint32_t t) { // t: 0 (a) to 256 (b)
    const uint32_t s = 256 - t;
    return ((((a & 0xFF00FF) * s + (b & 0xFF00FF) * t) >> 8) & 0xFF00FF) | ((((a & 0xFF00) * s + (b & 0xFF00) * t) >> 8) & 0xFF00);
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
static inline uint32_t pick(const uint32_t* up, const uint32_t* down, int x, uint32_t px, uint32_t py) {
    uint32_t v = px ? blend(up[x], up[x + 1], px) : up[x];
    return py ? blend(v, px ? blend(down[x], down[x + 1], px) : down[x], py) : v;
}

bool motionStart(Motion& m, const Rect& all, const uint32_t* canvas, int wide) {
    m.all = all;
    size_t n = static_cast<size_t>(all.w) * static_cast<size_t>(all.h);
    m.old = static_cast<uint32_t*>(kmallocAny(n * 4));
    m.out = static_cast<uint32_t*>(kmallocAny(n * 4));
    m.steps = static_cast<int*>(kmallocAny(static_cast<size_t>(all.w + all.h) * 2 * (sizeof(int) + sizeof(uint16_t))));
    if (!m.old || !m.out || !m.steps) { motionEnd(m); return false; }
    m.now = canvas + static_cast<size_t>(all.y) * static_cast<size_t>(wide) + all.x;
    m.wide = wide;
    for (int y = 0; y < all.h; y++) __builtin_memcpy(m.old + static_cast<size_t>(y) * static_cast<size_t>(all.w), m.now + static_cast<size_t>(y) * static_cast<size_t>(wide), static_cast<size_t>(all.w) * 4);
    return true;
}
void motionEnd(Motion& m) { kfree(m.old); kfree(m.out); kfree(m.steps); m.old = m.out = nullptr; m.steps = nullptr; }

// from and to: the place before and after, empty when it was or will be nowhere.
// at: where it is just now; t: how far the rest has come, solid: how solid it is (0..256).
void motionFrame(Motion& m, const Rect& from, const Rect& to, const Rect& at, int t, int solid) {
    const Rect& r = m.all;
    const uint32_t part = static_cast<uint32_t>(t);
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
            if (c >= r.w - 1) { c = r.w - 1; f = 0; }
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
        for (int x = 0; x < r.w; x++) out[x] = old[x] == now[x] ? now[x] : blend(old[x], now[x], part);
        // Where it has been the new picture shows, where it will be still the old one.
        auto lay = [&](const Rect& q, const uint32_t* what) {
            if (!q.w || y < q.y || y >= q.y + q.h) return;
            int l = q.x < r.x ? 0 : q.x - r.x, e = q.x + q.w > r.x + r.w ? r.w : q.x + q.w - r.x;
            for (int x = l; x < e; x++) out[x] = what[x];
        };
        lay(to, old);
        lay(from, now);
        if (at.h <= 0 || at.w <= 0 || y < at.y || y >= at.y + at.h) continue;
        int ua = 0, ub = 0;
        uint32_t fa = 0, fb = 0;
        if (from.w) line(from, y, &ua, &fa);
        if (to.w) line(to, y, &ub, &fb);
        const uint32_t *a0 = m.old + static_cast<size_t>(ua) * static_cast<size_t>(r.w), *a1 = fa ? a0 + r.w : a0;
        const uint32_t *b0 = m.now + static_cast<size_t>(ub) * static_cast<size_t>(m.wide), *b1 = fb ? b0 + m.wide : b0;
        const uint32_t s = static_cast<uint32_t>(solid);
        for (int x = x0 - r.x; x < x1 - r.x; x++) {
            uint32_t v;
            if (from.w && to.w) v = blend(pick(a0, a1, a.at[x], a.part[x], fa), pick(b0, b1, b.at[x], b.part[x], fb), part);
            else if (from.w) v = pick(a0, a1, a.at[x], a.part[x], fa);
            else v = pick(b0, b1, b.at[x], b.part[x], fb);
            out[x] = s >= 256 ? v : blend(out[x], v, s);
        }
    }
}
