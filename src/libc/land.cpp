#include <land.hpp>
#include <draw.hpp>
#include <heap.hpp>
#include <task.hpp>

const Land LANDS[] = {
    {"Moss", 0x15231D, 0x35584A, 0x5E8A76},
    {"Harbour", 0x13222B, 0x2C5164, 0x5487A0},
    {"Slate", 0x1D2023, 0x41474C, 0x6B747B},
    {"Clay", 0x33201A, 0x82503B, 0xB67D62},
    {"Sand", 0xCFC2A8, 0xF1EADB, 0xA8987A},
};
const int LAND_COUNT = 5;

// Hills: slopes at the corners of a grid, melted together (gradient noise), twice in
// two sizes. All in whole numbers; a cell of the grid is 1024 wide.
static uint32_t chanceAt(int x, int y, int k) {
    uint32_t v = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(y) * 668265263u + static_cast<uint32_t>(k) * 2147483647u;
    v = (v ^ v >> 13) * 1274126177u;
    return v ^ v >> 16;
}
static int64_t soft(int64_t t) { // 0..65536: starts and ends flat
    int64_t in = (t * 6 - (15 << 16)) * t / 65536 + (10 << 16);
    return t * t / 65536 * t / 65536 * in / 65536;
}
static void hills(int32_t* out, int w, int64_t y, int cell, int size, int kind) {
    int64_t gy = y * 65536 / cell, fy = gy & 65535, sy = soft(fy);
    int cy = static_cast<int>(gy >> 16), had = -1, a[4][2] = {};
    for (int x = 0; x < w; x++) {
        int64_t gx = static_cast<int64_t>(x) * 65536 / cell, fx = gx & 65535;
        int cx = static_cast<int>(gx >> 16);
        if (cx != had) { // the four corners
            had = cx;
            for (int k = 0; k < 4; k++) { int turn = static_cast<int>(chanceAt(cx + (k & 1), cy + (k >> 1), kind) & 1023); a[k][0] = sine(turn); a[k][1] = cosine(turn); }
        }
        auto slope = [&](int k) { return a[k][0] * (fx - (k & 1 ? 65536 : 0)) + a[k][1] * (fy - (k & 2 ? 65536 : 0)); }; // 2^26: one
        int64_t sx = soft(fx), p = slope(0), r = slope(2), top = p + ((slope(1) - p) * sx >> 16), low = r + ((slope(3) - r) * sx >> 16);
        out[x] += static_cast<int32_t>((top + ((low - top) * sy >> 16)) * size >> 10);
    }
}
static void heights(int32_t* out, int w, int h, int y) { // 65536 for each step
    const int cell = h * 62 / 100 + 1;
    for (int x = 0; x < w; x++) out[x] = 0;
    hills(out, w, y + cell / 3, cell, 3, 7);
    hills(out, w, y, cell * 45 / 100 + 1, 1, 11);
    for (int x = 0; x < w; x++) out[x] = static_cast<int32_t>(static_cast<int64_t>(out[x]) * LAND_STEPS * 25 >> 6) + (LAND_STEPS << 15);
}
bool landStart(LandRow& r, int w, int h) {
    const size_t n = static_cast<size_t>(w);
    r.here = static_cast<int32_t*>(kmallocAny(n * 10));
    if (!r.here) return false;
    r.next = r.here + n;
    r.cover = reinterpret_cast<uint8_t*>(r.next + n);
    r.step = r.cover + n;
    heights(r.next, w, h, 0);
    return true;
}
void landRow(LandRow& r, int y, int w, int h, int thick) {
    int32_t* t = r.here; r.here = r.next; r.next = t;
    heights(r.next, w, h, y + 1);
    for (int x = 0; x < w; x++) {
        int v = r.here[x], dx = (x + 1 < w ? r.here[x + 1] : v) - v, dy = r.next[x] - v;
        if (dx < 0) dx = -dx;
        if (dy < 0) dy = -dy;
        int steep = (dx > dy ? dx + dy * 3 / 8 : dy + dx * 3 / 8) / 16 + 1; // for a sixteenth of a dot
        int k = (v + 32768) >> 16, off = v - (k << 16);
        if (off < 0) off = -off;
        off = off / steep; // to the line, in sixteenths
        int wide = k % 5 ? thick : thick * 2, c = wide / 2 + 8 - off;
        r.cover[x] = static_cast<uint8_t>(k < 1 || k >= LAND_STEPS || c <= 0 ? 0 : c >= 16 ? 255 : c * 16);
        int s = v >> 16;
        r.step[x] = static_cast<uint8_t>(s < 0 ? 0 : s > LAND_STEPS ? LAND_STEPS : s);
    }
}
void landEnd(LandRow& r) { kfree(r.here); r.here = nullptr; }
void landPaint(const Land& l, uint32_t* out, int w, int h, int stride, int thick) {
    TaskOpen open;
    LandRow r;
    if (!landStart(r, w, h)) { for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) out[y * stride + x] = l.low; return; }
    uint32_t ground[LAND_STEPS + 1];
    for (int i = 0; i <= LAND_STEPS; i++) ground[i] = mix(l.low, l.high, i * 255 / LAND_STEPS);
    for (int y = 0; y < h; y++) {
        landRow(r, y, w, h, thick);
        for (int x = 0; x < w; x++) { uint32_t g = ground[r.step[x]]; out[y * stride + x] = r.cover[x] ? mix(g, l.line, r.cover[x] * 150 / 255) : g; }
    }
    landEnd(r);
}
