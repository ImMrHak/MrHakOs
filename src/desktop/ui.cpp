#include <ui.hpp>
#include <string.hpp>
#include <text.hpp>
#include <page.hpp>

namespace ui {

struct UiGlyph { uint16_t at; uint8_t w, h; int8_t left, top; uint8_t advance; };
#include "font_ui.inc"
struct UiFont { const UiGlyph* glyphs; const uint8_t* bits; char first, last; int size; };
static const UiFont SMALL = {UI_15_G, UI_15, ' ', '~', 15}, MIDDLE = {UI_19_G, UI_19, ' ', '~', 19}, SMALL_B = {UI_15B_G, UI_15B, ' ', '~', 15}, MIDDLE_B = {UI_19B_G, UI_19B, ' ', '~', 19},
    HEAD = {UI_26_G, UI_26, ' ', '~', 26}, BIG = {UI_BIG_G, UI_BIG, '0', ':', 104};

Vga* V = nullptr;
int W, H, U, F;
static const UiFont *g_font, *g_bold;

uint32_t BAR, TITLE, BODY, SIDE, FIELD, HOT, PANEL, LINE, EDGE, KNOB, STRONG, TEXT, SOFT, FAINT, ACCENT, PICK, PICK_HOT;
bool g_dark = true;
int g_accent = 0;
static const uint32_t PICKS[ACCENTS][3] = {{0x2C7A58, 0x348C66, 0x63BC93}, {0x2B68A8, 0x3478BE, 0x6BA8E0}, {0xB4511C, 0xC75D24, 0xE58A54}, {0x9A3B4A, 0xAE4757, 0xE07F8D}, {0x565C61, 0x656C72, 0xA9B0B5}}; // chosen, under the pointer, as a line on dark ground
uint32_t accentSample(int i) { return PICKS[i][0]; }
void lookSet(bool dark, int accent) {
    static uint32_t* const TO[14] = {&BAR, &TITLE, &BODY, &SIDE, &FIELD, &HOT, &PANEL, &LINE, &EDGE, &KNOB, &STRONG, &TEXT, &SOFT, &FAINT};
    static const uint32_t SET[2][14] = {
        {0xE7E7E3, 0xEFEFEB, 0xFBFBF9, 0xF2F2EE, 0xFFFFFF, 0xE2E3DE, 0xFDFDFB, 0xDADBD5, 0xB2B4AD, 0xC2C5BF, 0x141617, 0x2B2E2F, 0x666B6B, 0xA6A9A5},
        {0x191A1B, 0x232526, 0x1D1F20, 0x191A1B, 0x141516, 0x303335, 0x252728, 0x333638, 0x484C4E, 0x4B4F52, 0xF4F4F2, 0xDBDCDA, 0x9A9E9F, 0x5F6365}};
    for (int i = 0; i < 14; i++) *TO[i] = SET[dark][i];
    g_dark = dark;
    g_accent = accent;
    PICK = PICKS[accent][0]; PICK_HOT = PICKS[accent][1]; ACCENT = dark ? PICKS[accent][2] : PICK;
}

void uiStart(Vga* screen) {
    V = screen;
    W = static_cast<int>(V->pixelWidth());
    H = static_cast<int>(V->pixelHeight());
    U = H >= 1500 ? 2 : 1;
    g_font = H / U < 860 ? &SMALL : &MIDDLE;
    g_bold = g_font == &SMALL ? &SMALL_B : &MIDDLE_B;
    F = g_font->size * U;
    if (!BAR) lookSet(true, 0);
}

// ---------------------------------------------------------------------------
// Shapes
// ---------------------------------------------------------------------------
bool seen(const Rect& r) { return meet(r, V->clipped()); }
Rect around(const Rect& a, const Rect& b) {
    if (a.w <= 0 || a.h <= 0) return b;
    if (b.w <= 0 || b.h <= 0) return a;
    int x = a.x < b.x ? a.x : b.x, y = a.y < b.y ? a.y : b.y, x1 = a.x + a.w > b.x + b.w ? a.x + a.w : b.x + b.w, y1 = a.y + a.h > b.y + b.h ? a.y + a.h : b.y + b.h;
    return {x, y, x1 - x, y1 - y};
}
static void flat(int x, int y, int w, int h, uint32_t rgb, int alpha) {
    if (alpha >= 255) { V->fill(x, y, w, h, rgb); return; }
    const Rect& c = V->clipped();
    int x1 = x + w < c.x + c.w ? x + w : c.x + c.w, y1 = y + h < c.y + c.h ? y + h : c.y + c.h;
    for (int j = y > c.y ? y : c.y; j < y1; j++) for (int i = x > c.x ? x : c.x; i < x1; i++) V->blend(i, j, rgb, alpha);
}
void box(int x, int y, int w, int h, int r, uint32_t rgb, int corners, int alpha) {
    if (w <= 0 || h <= 0 || !seen({x, y, w, h})) return;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    flat(x + r, y, w - 2 * r, h, rgb, alpha);
    flat(x, y + r, r, h - 2 * r, rgb, alpha);
    flat(x + w - r, y + r, r, h - 2 * r, rgb, alpha);
    for (int c = 0; c < 4; c++) for (int j = 0; j < r; j++) for (int i = 0; i < r; i++) {
        int px = c & 1 ? x + w - 1 - i : x + i, py = c & 2 ? y + h - 1 - j : y + j;
        int dx = 2 * (r - i) - 1, dy = 2 * (r - j) - 1, over = root(static_cast<uint32_t>(dx * dx + dy * dy) * 64) - r * 16; // sixteenths
        int cover = !(corners >> c & 1) || over <= -8 ? 255 : over >= 8 ? 0 : (8 - over) * 255 / 16;
        V->blend(px, py, rgb, cover * alpha / 255);
    }
}
// How much of a corner pixel lies inside, 0 to 255; i, j: from the two edges.
static int coverAt(int i, int j, int r) {
    const int dx = 2 * (r - i) - 1, dy = 2 * (r - j) - 1, over = root(static_cast<uint32_t>(dx * dx + dy * dy) * 64) - r * 16;
    return over <= -8 ? 255 : over >= 8 ? 0 : (8 - over) * 255 / 16;
}
int cornerCover(int i, int j, int r) { return i >= r || j >= r ? 255 : coverAt(i, j, r); }
static const int CELL = 16;             // dots of the screen for one of the soft picture
static uint32_t *g_soft = nullptr, *g_line = nullptr;
static int g_softW, g_softH;
void frostFrom(const uint32_t* wall) {
    g_softW = (W + CELL - 1) / CELL; g_softH = (H + CELL - 1) / CELL;
    const size_t n = static_cast<size_t>(g_softW) * static_cast<size_t>(g_softH);
    if (!g_soft) { g_soft = static_cast<uint32_t*>(kmallocAny(n * 4)); g_line = static_cast<uint32_t*>(kmallocAny(static_cast<size_t>(W + CELL) * 4)); }
    uint32_t* other = static_cast<uint32_t*>(kmallocAny(n * 4));
    if (!g_soft || !g_line || !other) { kfree(g_soft); kfree(g_line); kfree(other); g_soft = g_line = nullptr; return; }
    for (int y = 0; y < g_softH; y++) for (int x = 0; x < g_softW; x++) { // sixteen dots of each cell are enough
        uint32_t sum[3] = {};
        for (int k = 0; k < 16; k++) {
            int px = x * CELL + (k & 3) * 4 + 2, py = y * CELL + (k >> 2) * 4 + 2;
            const uint32_t c = wall[static_cast<size_t>(py < H ? py : H - 1) * static_cast<size_t>(W) + static_cast<size_t>(px < W ? px : W - 1)];
            for (int i = 0; i < 3; i++) sum[i] += c >> i * 8 & 255;
        }
        g_soft[y * g_softW + x] = sum[0] / 16 | sum[1] / 16 << 8 | sum[2] / 16 << 16;
    }
    for (int round = 0; round < 4; round++) { // along, down, along, down
        const bool down = round & 1;
        const uint32_t* from = down ? other : g_soft;
        uint32_t* to = down ? g_soft : other;
        for (int y = 0; y < g_softH; y++) for (int x = 0; x < g_softW; x++) {
            uint32_t sum[3] = {};
            for (int k = -2; k <= 2; k++) {
                int u = down ? x : x + k, v = down ? y + k : y;
                u = u < 0 ? 0 : u >= g_softW ? g_softW - 1 : u; v = v < 0 ? 0 : v >= g_softH ? g_softH - 1 : v;
                for (int i = 0; i < 3; i++) sum[i] += from[v * g_softW + u] >> i * 8 & 255;
            }
            to[y * g_softW + x] = sum[0] / 5 | sum[1] / 5 << 8 | sum[2] / 5 << 16;
        }
    }
    kfree(other);
}
static inline uint32_t between2(uint32_t a, uint32_t b, uint32_t t) { // t: 0 to 256
    return ((((a & 0xFF00FF) * (256 - t) + (b & 0xFF00FF) * t) >> 8) & 0xFF00FF) | ((((a & 0xFF00) * (256 - t) + (b & 0xFF00) * t) >> 8) & 0xFF00);
}
void frost(const Rect& r, int radius, uint32_t rgb, int tint, int corners) {
    if (!g_soft) { box(r.x, r.y, r.w, r.h, radius, rgb, corners); return; }
    const Rect& c = V->clipped();
    const int x0 = r.x > c.x ? r.x : c.x, y0 = r.y > c.y ? r.y : c.y, x1 = r.x + r.w < c.x + c.w ? r.x + r.w : c.x + c.w, y1 = r.y + r.h < c.y + c.h ? r.y + r.h : c.y + c.h;
    if (x0 >= x1 || y0 >= y1 || x0 < 0 || y0 < 0 || x1 > W || y1 > H) return;
    if (radius > r.w / 2) radius = r.w / 2;
    if (radius > r.h / 2) radius = r.h / 2;
    for (int y = y0; y < y1; y++) {
        const int v = y - CELL / 2 < 0 ? 0 : y - CELL / 2, row = v / CELL, next = row + 1 < g_softH ? row + 1 : row;
        const uint32_t down = static_cast<uint32_t>(v % CELL) * 256 / CELL;
        for (int x = x0; x < x1;) {
            const int u = x - CELL / 2 < 0 ? 0 : x - CELL / 2, col = u / CELL, beside = col + 1 < g_softW ? col + 1 : col;
            const uint32_t a = between2(between2(g_soft[row * g_softW + col], g_soft[next * g_softW + col], down), rgb, static_cast<uint32_t>(tint)),
                b = between2(between2(g_soft[row * g_softW + beside], g_soft[next * g_softW + beside], down), rgb, static_cast<uint32_t>(tint));
            int end = (col + 1) * CELL + CELL / 2;
            if (end > x1) end = x1;
            if (a == b) for (; x < end; x++) g_line[x] = a;
            else for (; x < end; x++) g_line[x] = between2(a, b, x < CELL / 2 ? 0 : static_cast<uint32_t>((x - CELL / 2) % CELL) * 256 / CELL);
        }
        const int fromTop = y - r.y, fromEnd = r.y + r.h - 1 - y, j = fromTop < fromEnd ? fromTop : fromEnd;
        int left = x0, right = x1;
        if (j < radius) {
            const bool top = fromTop < fromEnd;
            if (corners & (top ? 1 : 4)) for (; left < r.x + radius && left < x1; left++) V->blend(left, y, g_line[left], coverAt(left - r.x, j, radius));
            if (corners & (top ? 2 : 8)) for (; right > r.x + r.w - radius && right > left; right--) V->blend(right - 1, y, g_line[right - 1], coverAt(r.x + r.w - right, j, radius));
        }
        if (right > left) V->blit(left, y, right - left, 1, g_line + left, W);
    }
}
void panel(const Rect& r, int radius, uint32_t rgb) {
    box(r, radius, LINE);
    frost({r.x + U, r.y + U, r.w - 2 * U, r.h - 2 * U}, radius - U, rgb, g_dark ? 212 : 234);
}
void ring(int cx, int cy, int radius2, int thick2, uint32_t a, uint32_t b, int from, int to) {
    int n = (radius2 + thick2) / 2 + 2;
    if (!seen({cx - n, cy - n, 2 * n + 1, 2 * n + 1})) return;
    for (int y = -n; y <= n; y++) for (int x = -n; x <= n; x++) {
        int off = root(static_cast<uint32_t>(x * x + y * y) * 256) - radius2 * 8, cover = thick2 * 4 + 8 - (off < 0 ? -off : off);
        if (cover <= 0) continue;
        int at = angleOf(x, y);
        if (from <= to ? at < from || at > to : at < from && at > to) continue;
        V->blend(cx + x, cy + y, a == b ? a : mix(a, b, at < 512 ? at / 2 : (1023 - at) / 2), cover > 16 ? 255 : cover * 255 / 16);
    }
}
void cross(int cx, int cy, int s, uint32_t rgb) {
    for (int i = -s; i <= s; i++) for (int k = 0; k < U + (U > 1); k++) { V->pixel(cx + i + k, cy + i, rgb); V->pixel(cx + i + k, cy - i, rgb); }
}
void logo(int cx, int cy, int size, uint32_t rgb) { glyph(G_LOGO, cx - size / 2, cy - size / 2, size, rgb); }
void powerIcon(int cx, int cy, int size, uint32_t rgb) { // size: radius in half pixels
    int t = U * 2;
    ring(cx, cy, size, t + 1, rgb, rgb, 110, 914);
    V->fill(cx - t / 2, cy - size / 2 - U, t, size / 2 + U, rgb);
}
void shadow(const Rect& r) {
    const int s = 24 * U, down = 7 * U;
    const Rect& c = V->clipped();
    int x1 = r.x + r.w + s < c.x + c.w ? r.x + r.w + s : c.x + c.w, y1 = r.y + r.h + s + down < c.y + c.h ? r.y + r.h + s + down : c.y + c.h;
    for (int y = r.y - s > c.y ? r.y - s : c.y; y < y1; y++) for (int x = r.x - s > c.x ? r.x - s : c.x; x < x1; x++) {
        if (y >= r.y + 14 * U && y < r.y + r.h - 14 * U && x >= r.x && x < r.x + r.w) { x = r.x + r.w - 1; continue; }
        int top = r.y + down + 8 * U, end = r.y + r.h + down - 8 * U, left = r.x + 8 * U, right = r.x + r.w - 8 * U;
        int dx = x < left ? left - x : x >= right ? x - right + 1 : 0, dy = y < top ? top - y : y >= end ? y - end + 1 : 0;
        int far = root(static_cast<uint32_t>(dx * dx + dy * dy));
        if (far < s) V->blend(x, y, 0, (s - far) * (s - far) * (g_dark ? 120 : 70) / (s * s));
    }
}

// ---------------------------------------------------------------------------
// Letters
// ---------------------------------------------------------------------------
static const UiFont& fontOf(Size s) { return s == LARGE ? HEAD : s == CLOCK ? BIG : s == BOLD ? *g_bold : *g_font; }
static int scaleOf(Size s) { return s == CLOCK && H < 1500 ? 1 : U; }
static char letterOf(const char* t, const UiFont& f) { return *t < f.first || *t > f.last ? f.first <= '?' && f.last >= '?' ? '?' : 0 : *t; }
// The letters of the desktop are the plain ones; a text with any others is drawn with those of the browser.
static bool isForeign(const char* t) { for (; *t; t++) if (static_cast<uint8_t>(*t) >= 0x80) return true; return false; }
static int foreignSize(Size s) { return fontOf(s).size * scaleOf(s) * 93 / 100; }
int width(const char* t, Size s) {
    if (isForeign(t)) return textWidth(t, strlen(t), foreignSize(s), s == BOLD || s == LARGE ? F_BOLD : 0, true);
    const UiFont& f = fontOf(s);
    int w = 0;
    for (; *t; t++) if ((*t & 0xC0) != 0x80) if (char c = letterOf(t, f)) w += f.glyphs[c - f.first].advance * scaleOf(s);
    return w;
}
int say(int x, int base, const char* t, uint32_t rgb, int limit, Size s, int alpha) {
    const UiFont& f = fontOf(s);
    const int k = scaleOf(s);
    const Rect& clip = V->clipped();
    if (base + f.size * k < clip.y || base - f.size * k > clip.y + clip.h) return x + width(t, s);
    if (isForeign(t)) {
        const int size = foreignSize(s), face = s == BOLD || s == LARGE ? F_BOLD : 0;
        size_t n = strlen(t);
        while (n && x + textWidth(t, n, size, face, true) > limit) for (n--; n && (t[n] & 0xC0) == 0x80; n--) {}
        struct Ink { uint32_t rgb; int alpha; Rect clip; } ink = {rgb, alpha, clip};
        textDots(x, base, t, n, size, face, [](void* to, int px, int py, int cover) {
            const Ink& i = *static_cast<Ink*>(to);
            if (px >= i.clip.x && px < i.clip.x + i.clip.w && py >= i.clip.y && py < i.clip.y + i.clip.h) V->blend(px, py, i.rgb, cover * i.alpha / 255);
        }, &ink);
        return x + textWidth(t, n, size, face, true);
    }
    for (; *t; t++) {
        if ((*t & 0xC0) == 0x80) continue; // rest of a UTF-8 character
        char c = letterOf(t, f);
        if (!c) continue;
        const UiGlyph& g = f.glyphs[c - f.first];
        if (x + g.advance * k > limit) break;
        if (x + (g.left + g.w) * k > clip.x && x + g.left * k < clip.x + clip.w) {
            const uint8_t* bits = f.bits + g.at;
            uint32_t n = 0;
            int total = g.w * g.h;
            for (int at = 0; at < total;) { // see scripts/generate/gen_font.py
                auto next = [&]() { uint8_t b = bits[n / 2]; return static_cast<uint8_t>(n++ & 1 ? b >> 4 : b & 15); };
                int v = next(), more = v == 0 || v == 15 ? next() : 0;
                for (int i = 0; i <= more && at < total; i++, at++) if (v) for (int q = 0; q < k * k; q++)
                    V->blend(x + (g.left + at % g.w) * k + q % k, base + (at / g.w - g.top) * k + q / k, rgb, v * 17 * alpha / 255);
            }
        }
        x += g.advance * k;
    }
    return x;
}
// For the boot animation, which has a picture of its own: every dot of a small line of text.
int smallText(int x, int base, const char* t, void (*dot)(int x, int y, int cover)) {
    const UiFont& f = SMALL;
    for (; *t; t++) {
        const UiGlyph& g = f.glyphs[letterOf(t, f) - f.first];
        const uint8_t* bits = f.bits + g.at;
        uint32_t n = 0;
        int total = g.w * g.h;
        for (int at = 0; dot && at < total;) {
            auto next = [&]() { uint8_t b = bits[n / 2]; return static_cast<uint8_t>(n++ & 1 ? b >> 4 : b & 15); };
            int v = next(), more = v == 0 || v == 15 ? next() : 0;
            for (int i = 0; i <= more && at < total; i++, at++) if (v) dot(x + g.left + at % g.w, base + at / g.w - g.top, v * 17);
        }
        x += g.advance;
    }
    return x;
}
void sayIn(int x, int base, const char* t, uint32_t rgb, int room) {
    if (width(t) <= room) { say(x, base, t, rgb); return; }
    x = say(x, base, t, rgb, x + room - width("..."));
    say(x, base, "...", rgb);
}
void center(const char* t, int cx, int base, uint32_t rgb, Size s, int alpha) { say(cx - width(t, s) / 2, base, t, rgb, 1 << 20, s, alpha); }
int baseIn(int y, int h) { return y + (h + F * 73 / 100) / 2; }

// ---------------------------------------------------------------------------
// Icons, on a sheet of 256 x 256. Each is made once for every size it is used in.
// ---------------------------------------------------------------------------
struct Art { uint32_t* px; int n; };        // 0xAARRGGBB
template <class In> static void stamp(Art& a, In in, uint32_t top, uint32_t low, int alpha = 255) {
    for (int y = 0; y < a.n; y++) for (int x = 0; x < a.n; x++) {
        int hits = 0;
        for (int k = 0; k < 36; k++) if (in((x * 12 + k % 6 * 2 + 1) * 64 / (3 * a.n), (y * 12 + k / 6 * 2 + 1) * 64 / (3 * a.n))) hits++;
        if (!hits) continue;
        uint32_t& d = a.px[y * a.n + x], rgb = mix(top, low, y * 255 / a.n);
        int s = hits * alpha / 36, was = static_cast<int>(d >> 24), all = s + was * (255 - s) / 255;
        d = static_cast<uint32_t>(all) << 24 | mix(d & 0xFFFFFF, rgb, all ? s * 255 / all : 0);
    }
}
struct Round { int x, y, w, h, r; bool operator()(int u, int v) const {
    if (u < x || v < y || u >= x + w || v >= y + h) return false;
    int dx = u < x + r ? x + r - u : u > x + w - r ? u - x - w + r : 0, dy = v < y + r ? y + r - v : v > y + h - r ? v - y - h + r : 0;
    return dx * dx + dy * dy <= r * r;
} };
struct Disc { int x, y, r; bool operator()(int u, int v) const { return (u - x) * (u - x) + (v - y) * (v - y) <= r * r; } };
struct Hoop { int x, y, r, t; bool operator()(int u, int v) const { int d = (u - x) * (u - x) + (v - y) * (v - y); return d <= (r + t) * (r + t) && d >= (r - t) * (r - t); } };
struct Oval { int x, y, rx, ry, t; bool operator()(int u, int v) const { // the line of an ellipse
    int64_t a = static_cast<int64_t>(u - x) * (u - x), b = static_cast<int64_t>(v - y) * (v - y);
    int64_t ox = rx + t, oy = ry + t, ix = rx - t, iy = ry - t;
    return a * oy * oy + b * ox * ox <= ox * ox * oy * oy && a * iy * iy + b * ix * ix >= ix * ix * iy * iy;
} };
struct Stick { int x0, y0, x1, y1, t; bool operator()(int u, int v) const { // a thick line with round ends
    int dx = x1 - x0, dy = y1 - y0, l = dx * dx + dy * dy, p = (u - x0) * dx + (v - y0) * dy;
    if (p < 0) p = 0;
    if (p > l) p = l;
    int ex = u - x0 - dx * p / l, ey = v - y0 - dy * p / l;
    return ex * ex + ey * ey <= t * t;
} };
struct Tri { int x0, y0, x1, y1, x2, y2; bool operator()(int u, int v) const { // clockwise
    return (x1 - x0) * (v - y0) - (y1 - y0) * (u - x0) >= 0 && (x2 - x1) * (v - y1) - (y2 - y1) * (u - x1) >= 0 && (x0 - x2) * (v - y2) - (y0 - y2) * (u - x2) >= 0;
} };


// Pictures: soft gradients from the top down, light from above. Programs stand on tiles.
static const uint32_t MANILA = 0xFFC94D, PAPER = 0xF7F8FA, PAPER_DARK = 0xCDD3DA, INK = 0x3A3F42, PENCIL = 0x9AA3AD, MOSS = 0x2F9A6B, RUST = 0xE0653A, SEA = 0x2F7FE0, STEEL = 0xA4AEB8, STEEL_DARK = 0x66707A;
template <class In> static void flatly(Art& a, In in, uint32_t rgb) { stamp(a, in, rgb, rgb); }
static void tile(Art& a, uint32_t top, uint32_t low) {
    const Round shape{16, 16, 224, 224, 56};
    stamp(a, shape, top, low);
    flatly(a, [&](int u, int v) { return v < 90 && shape(u, v) && !Round{16, 21, 224, 224, 56}(u, v); }, mix(top, 0xFFFFFF, 90)); // light on the upper edge
}
static void folderArt(Art& a) {
    stamp(a, Round{18, 42, 112, 70, 20}, 0xF0A32E, 0xD9861A);
    stamp(a, Round{18, 62, 220, 150, 22}, 0xF0A32E, 0xD07A14);
    stamp(a, Round{34, 76, 188, 60, 10}, 0xFFFFFF, 0xE6E9EE);
    stamp(a, Round{18, 94, 220, 122, 22}, 0xFFE08A, 0xF7AE35);
}
static void sheetArt(Art& a) {
    stamp(a, [](int u, int v) { return Round{48, 18, 160, 220, 24}(u, v) && u - v <= 130; }, 0xFFFFFF, 0xE2E6EC);
    stamp(a, [](int u, int v) { return Tri{150, 20, 208, 78, 150, 78}(u, v) && !(u < 158 && v > 70 && !Disc{160, 68, 10}(u, v)); }, 0xBCC5D0, 0xD6DCE4);
}
static void globeArt(Art& a, int x, int y, int r, uint32_t rgb, int t) {
    flatly(a, Hoop{x, y, r, t}, rgb);
    flatly(a, Oval{x, y, r * 45 / 100, r, t}, rgb);
    flatly(a, Stick{x - r, y, x + r, y, t}, rgb);
    auto in = [&](auto s) { flatly(a, [&](int u, int v) { return s(u, v) && Disc{x, y, r}(u, v); }, rgb); };
    in(Stick{x - r, y - r / 2, x + r, y - r / 2, t * 3 / 4});
    in(Stick{x - r, y + r / 2, x + r, y + r / 2, t * 3 / 4});
}
static void hills(Art& a, int x, int y, int w, int h) { // a landscape
    Round frame{x, y, w, h, 6};
    flatly(a, frame, 0xA9CBE0);
    flatly(a, Disc{x + w * 72 / 100, y + h * 28 / 100, h * 12 / 100}, 0xF6E2A8);
    flatly(a, [&](int u, int v) { return frame(u, v) && Tri{x + w * 62 / 100, y + h * 42 / 100, x + w * 115 / 100, y + h, x + w * 10 / 100, y + h}(u, v); }, 0x5E9A7A);
    flatly(a, [&](int u, int v) { return frame(u, v) && Tri{x + w * 30 / 100, y + h * 30 / 100, x + w * 75 / 100, y + h, x - w * 15 / 100, y + h}(u, v); }, MOSS);
}
static bool gearAt(int u, int v) {
    u -= 128; v -= 128;
    int d = u * u + v * v;
    if (d < 34 * 34 || d > 108 * 108) return false;
    if (d <= 80 * 80) return true;
    int m = u < 0 ? -u : u, n = v < 0 ? -v : v, s = (u + v) * 181 / 256, t = (u - v) * 181 / 256;
    return m < 19 || n < 19 || (s < 19 && s > -19) || (t < 19 && t > -19);
}
static void noteArt(Art& a, uint32_t rgb, int dx, int dy) {
    flatly(a, Disc{102 + dx, 188 + dy, 17}, rgb); flatly(a, Disc{154 + dx, 176 + dy, 17}, rgb);
    flatly(a, Stick{113 + dx, 186 + dy, 113 + dx, 122 + dy, 6}, rgb); flatly(a, Stick{165 + dx, 174 + dy, 165 + dx, 110 + dy, 6}, rgb); flatly(a, Stick{113 + dx, 124 + dy, 165 + dx, 112 + dy, 10}, rgb);
}
static void drawArt(Art& a, Icon k) {
    const uint32_t deep = 0x7A5412;
    const int t = 10; // of the lines of the signs
    switch (k) {
        case I_FOLDER: folderArt(a); break;
        case I_HOME: folderArt(a);
            flatly(a, Tri{128, 108, 178, 154, 78, 154}, deep);
            flatly(a, [](int u, int v) { return Round{94, 150, 68, 44, 2}(u, v) && !Round{118, 166, 20, 40, 0}(u, v); }, deep); break;
        case I_DOCS: folderArt(a); for (int i = 0; i < 3; i++) flatly(a, Stick{88, 126 + i * 25, i == 2 ? 138 : 168, 126 + i * 25, 6}, deep); break;
        case I_DOWN: folderArt(a); flatly(a, Stick{128, 112, 128, 154, 9}, deep); flatly(a, Tri{92, 146, 164, 146, 128, 182}, deep); flatly(a, Stick{96, 192, 160, 192, 6}, deep); break;
        case I_PICS: folderArt(a); hills(a, 78, 110, 100, 80); break;
        case I_DESK: folderArt(a);
            flatly(a, [](int u, int v) { return Round{82, 112, 92, 58, 4}(u, v) && !Round{92, 122, 72, 38, 0}(u, v); }, deep); flatly(a, Stick{106, 188, 150, 188, 6}, deep); flatly(a, Round{120, 170, 16, 18, 0}, deep); break;
        case I_MUSIC: folderArt(a); noteArt(a, deep, -4, -2); break;
        case I_FILE: sheetArt(a); break;
        case I_TEXT: sheetArt(a); for (int i = 0; i < 5; i++) flatly(a, Stick{80, 98 + i * 25, i == 4 ? 132 : 174, 98 + i * 25, 5}, PENCIL); break;
        case I_PDF: sheetArt(a); flatly(a, Round{58, 132, 140, 52, 6}, 0xC8372D); for (int i = 0; i < 3; i++) flatly(a, Stick{84 + i * 34, 146, 84 + i * 34, 170, 8}, 0xFFFFFF); break;
        case I_CODE: sheetArt(a);
            for (int i = 0; i < 2; i++) { int s = i ? 1 : -1, x = 128 + s * 26; flatly(a, Stick{x, 112, x + s * 26, 144, 8}, SEA); flatly(a, Stick{x + s * 26, 144, x, 176, 8}, SEA); }
            flatly(a, Stick{136, 104, 120, 184, 6}, RUST); break;
        case I_EDIT: tile(a, 0x9B7BF7, 0x5B35CF); // lines of a program, and the pencil
            flatly(a, Stick{68, 84, 128, 84, 9}, WHITE); stamp(a, Stick{68, 122, 108, 122, 9}, WHITE, WHITE, 190); stamp(a, Stick{68, 160, 92, 160, 9}, WHITE, WHITE, 140);
            stamp(a, Stick{192, 96, 138, 166, 17}, 0xFFD66B, 0xF7AE35); flatly(a, Stick{201, 84, 196, 91, 17}, 0xFF8A65); flatly(a, Tri{124, 156, 152, 177, 118, 192}, PAPER); break;
        case I_IMAGE: flatly(a, Round{22, 44, 212, 172, 8}, PAPER); hills(a, 38, 60, 180, 140); break;
        case I_SOUND: sheetArt(a); noteArt(a, RUST, 0, 0); break;
        case I_FILM: tile(a, 0xFF6B7D, 0xC62350); stamp(a, [](int u, int v) { return Disc{128, 128, 66}(u, v); }, WHITE, WHITE, 60); flatly(a, Tri{108, 92, 170, 128, 108, 164}, WHITE); flatly(a, Hoop{128, 128, 66, 6}, WHITE); break;
        case I_WEB: tile(a, 0x4FB4FF, 0x1A5FE0); globeArt(a, 128, 128, 68, WHITE, 6); break;
        case I_TERM: tile(a, 0x47505C, 0x15191F);
            flatly(a, Stick{76, 88, 114, 124, 11}, WHITE); flatly(a, Stick{114, 124, 76, 160, 11}, WHITE); flatly(a, Stick{130, 166, 182, 166, 10}, 0x5FE0A6); break;
        case I_TASKS: tile(a, 0x3ED6A0, 0x0E8A66);
            for (int i = 0; i < 4; i++) { static const int HIGH[4] = {46, 88, 64, 116}; stamp(a, Round{62 + i * 35, 188 - HIGH[i], 25, HIGH[i], 9}, WHITE, WHITE, i & 1 ? 255 : 200); } break;
        case I_TOOLS: tile(a, 0xA7B2BF, 0x55606D); flatly(a, [](int u, int v) { return gearAt(128 + (u - 128) * 108 / 74, 128 + (v - 128) * 108 / 74); }, WHITE); break;
        case I_TRASH: case I_TRASHFULL:
            if (k == I_TRASHFULL) { flatly(a, Round{82, 22, 60, 80, 8}, PAPER); flatly(a, Stick{152, 44, 178, 84, 18}, PAPER_DARK); }
            stamp(a, [](int u, int v) { int in = (v - 76) / 9; return v >= 70 && Round{54 + in, 50, 148 - 2 * in, 188, 26}(u, v); }, 0xD5DCE4, 0x8D99A6);
            for (int i = 0; i < 3; i++) flatly(a, Stick{98 + i * 30, 112, 101 + i * 27, 200, 6}, 0x77828F);
            stamp(a, Round{38, 58, 180, 26, 13}, 0xF4F6F9, 0xB4BEC9);
            if (k == I_TRASH) flatly(a, [](int u, int v) { return v < 60 && Round{98, 32, 60, 40, 14}(u, v) && !Round{112, 46, 32, 40, 4}(u, v); }, 0xDDE3EA);
            break;
        case I_DRIVE: stamp(a, Round{24, 62, 208, 132, 28}, 0xE4E9EF, 0x9AA6B3); stamp(a, Round{24, 128, 208, 66, 28}, 0x8D99A6, 0x66717E); flatly(a, Disc{196, 160, 10}, 0x5FE0A6); flatly(a, Stick{58, 160, 118, 160, 6}, 0xC6CFD9); break;
        case I_USER: tile(a, 0x6EC6B0, 0x2B7F78); flatly(a, Disc{128, 104, 38}, WHITE);
            flatly(a, [](int u, int v) { return Round{66, 154, 124, 90, 52}(u, v) && v < 206; }, WHITE); break;
        // ---- Signs: only where there is ink counts ----
        case G_LOGO: { // an M of two peaks
            static const int P[5][2] = {{22, 204}, {86, 66}, {128, 142}, {170, 66}, {234, 204}};
            for (int i = 0; i < 4; i++) flatly(a, Stick{P[i][0], P[i][1], P[i + 1][0], P[i + 1][1], 17}, WHITE); break; }
        case G_LOOK: flatly(a, Hoop{128, 128, 88, t}, WHITE); flatly(a, [](int u, int v) { return u >= 128 && Disc{128, 128, 88}(u, v); }, WHITE); break;
        case G_SOUND: flatly(a, Round{34, 96, 50, 64, 6}, WHITE); flatly(a, [](int u, int v) { int h = 32 + (u - 72) * 3 / 4; return u >= 72 && u < 132 && v > 128 - h && v < 128 + h; }, WHITE);
            for (int i = 0; i < 2; i++) flatly(a, [&](int u, int v) { int dv = v < 128 ? 128 - v : v - 128; return u > 132 + dv * 2 / 3 && Hoop{118, 128, 54 + i * 40, t}(u, v); }, WHITE); break;
        case G_NET: globeArt(a, 128, 128, 90, WHITE, t); break;
        case G_SHIELD: flatly(a, [](int u, int v) { auto in = [](int x, int y, int less) { int d = x < 128 ? 128 - x : x - 128, wide = y < 130 ? 82 - less : 82 - less - (y - 130) * (y - 130) / 105; return y > 36 + less && d < wide; }; return in(u, v, 0) && !in(u, v, 21); }, WHITE);
            flatly(a, Stick{96, 122, 120, 146, t}, WHITE); flatly(a, Stick{120, 146, 162, 98, t}, WHITE); break;
        case G_MOUSE: flatly(a, [](int u, int v) { return Round{66, 28, 124, 200, 62}(u, v) && !Round{86, 48, 84, 160, 42}(u, v); }, WHITE); flatly(a, Stick{128, 74, 128, 104, t}, WHITE); break;
        case G_CELL: flatly(a, [](int u, int v) { return Round{24, 72, 190, 112, 12}(u, v) && !Round{44, 92, 150, 72, 2}(u, v); }, WHITE); flatly(a, Round{222, 106, 16, 44, 4}, WHITE); flatly(a, Round{58, 106, 70, 44, 2}, WHITE); break;
        case G_CLOCK: flatly(a, Hoop{128, 128, 92, t}, WHITE); flatly(a, Stick{128, 76, 128, 130, t}, WHITE); flatly(a, Stick{128, 130, 166, 152, t}, WHITE); break;
        case G_USER: flatly(a, Hoop{128, 88, 44, t}, WHITE); flatly(a, [](int u, int v) { return v < 218 && Oval{128, 218, 84, 66, t}(u, v); }, WHITE); flatly(a, Stick{44, 216, 212, 216, t}, WHITE); break;
        case G_BOX: flatly(a, [](int u, int v) { return Round{36, 36, 184, 184, 10}(u, v) && !Round{56, 56, 144, 144, 2}(u, v); }, WHITE); flatly(a, Stick{46, 100, 210, 100, t}, WHITE); flatly(a, Stick{112, 134, 144, 134, t}, WHITE); break;
        case G_INFO: flatly(a, Hoop{128, 128, 92, t}, WHITE); flatly(a, Disc{128, 84, 13}, WHITE); flatly(a, Stick{128, 122, 128, 174, t}, WHITE); break;
        case G_HOME: flatly(a, Stick{34, 122, 128, 40, t}, WHITE); flatly(a, Stick{128, 40, 222, 122, t}, WHITE); flatly(a, Stick{62, 112, 62, 212, t}, WHITE); flatly(a, Stick{194, 112, 194, 212, t}, WHITE); flatly(a, Stick{62, 212, 194, 212, t}, WHITE); flatly(a, Stick{128, 160, 128, 206, t}, WHITE); break;
        case G_DESK: flatly(a, [](int u, int v) { return Round{28, 46, 200, 134, 10}(u, v) && !Round{48, 66, 160, 94, 2}(u, v); }, WHITE); flatly(a, Stick{88, 214, 168, 214, t}, WHITE); flatly(a, Stick{128, 176, 128, 210, t}, WHITE); break;
        case G_DOCS: for (int i = 0; i < 2; i++) flatly(a, Stick{96, 124 + i * 36, 160, 124 + i * 36, t}, WHITE);
            flatly(a, Stick{62, 34, 62, 222, t}, WHITE); flatly(a, Stick{62, 222, 194, 222, t}, WHITE); flatly(a, Stick{194, 222, 194, 84, t}, WHITE); flatly(a, Stick{194, 84, 144, 34, t}, WHITE); flatly(a, Stick{144, 34, 62, 34, t}, WHITE); break;
        case G_DOWN: flatly(a, Stick{128, 34, 128, 160, t}, WHITE); flatly(a, Stick{128, 160, 78, 110, t}, WHITE); flatly(a, Stick{128, 160, 178, 110, t}, WHITE); flatly(a, Stick{42, 214, 214, 214, t}, WHITE); break;
        case G_MUSIC: flatly(a, Hoop{76, 190, 26, t}, WHITE); flatly(a, Hoop{180, 172, 26, t}, WHITE); flatly(a, Stick{102, 188, 102, 62, t}, WHITE); flatly(a, Stick{206, 170, 206, 42, t}, WHITE); flatly(a, Stick{102, 62, 206, 42, t}, WHITE); break;
        case G_PICS: flatly(a, [](int u, int v) { return Round{28, 44, 200, 168, 10}(u, v) && !Round{48, 64, 160, 128, 2}(u, v); }, WHITE); flatly(a, Disc{166, 100, 15}, WHITE);
            flatly(a, Stick{44, 186, 100, 116, t}, WHITE); flatly(a, Stick{100, 116, 146, 172, t}, WHITE); flatly(a, Stick{146, 172, 170, 146, t}, WHITE); flatly(a, Stick{170, 146, 210, 188, t}, WHITE); break;
        case G_DRIVE: flatly(a, [](int u, int v) { return Round{28, 66, 200, 124, 10}(u, v) && !Round{48, 86, 160, 84, 2}(u, v); }, WHITE); flatly(a, Stick{40, 130, 216, 130, t}, WHITE); flatly(a, Disc{178, 151, 10}, WHITE); break;
        case G_TRASH: flatly(a, Stick{40, 70, 216, 70, t}, WHITE); flatly(a, Stick{66, 72, 80, 222, t}, WHITE); flatly(a, Stick{190, 72, 176, 222, t}, WHITE); flatly(a, Stick{80, 222, 176, 222, t}, WHITE); flatly(a, Stick{98, 66, 98, 36, t}, WHITE); flatly(a, Stick{98, 36, 158, 36, t}, WHITE); flatly(a, Stick{158, 36, 158, 66, t}, WHITE);
            flatly(a, Stick{110, 112, 113, 180, t}, WHITE); flatly(a, Stick{146, 112, 143, 180, t}, WHITE); break;
        case G_FOLDER: flatly(a, Stick{34, 56, 34, 204, t}, WHITE); flatly(a, Stick{34, 204, 222, 204, t}, WHITE); flatly(a, Stick{222, 204, 222, 82, t}, WHITE); flatly(a, Stick{222, 82, 126, 82, t}, WHITE); flatly(a, Stick{126, 82, 100, 56, t}, WHITE); flatly(a, Stick{100, 56, 34, 56, t}, WHITE); break;
        case G_PLAY: flatly(a, Tri{72, 40, 212, 128, 72, 216}, WHITE); break;
        case G_SAVE: flatly(a, [](int u, int v) { return Round{36, 36, 184, 184, 10}(u, v) && !Round{56, 56, 144, 144, 2}(u, v); }, WHITE); flatly(a, [](int u, int v) { return Round{84, 46, 84, 62, 2}(u, v); }, WHITE); flatly(a, Stick{86, 160, 170, 160, t}, WHITE); break;
        case G_FIND: flatly(a, Hoop{110, 110, 68, t + 2}, WHITE); flatly(a, Stick{160, 160, 218, 218, t + 3}, WHITE); break;
        case G_PLUS: flatly(a, Stick{128, 48, 128, 208, t + 1}, WHITE); flatly(a, Stick{48, 128, 208, 128, t + 1}, WHITE); break;
        case G_PAUSE: flatly(a, Round{68, 48, 40, 160, 6}, WHITE); flatly(a, Round{148, 48, 40, 160, 6}, WHITE); break;
        case G_NEXT: flatly(a, Tri{56, 48, 172, 128, 56, 208}, WHITE); flatly(a, Round{176, 48, 26, 160, 4}, WHITE); break;
        case G_BEFORE: flatly(a, Tri{200, 208, 84, 128, 200, 48}, WHITE); flatly(a, Round{54, 48, 26, 160, 4}, WHITE); break;
        case G_AGAIN: flatly(a, [&](int u, int v) { return Hoop{128, 136, 74, t}(u, v) && !(u > 128 && v < 120); }, WHITE); flatly(a, Tri{124, 28, 124, 100, 176, 64}, WHITE); break;
        case G_LIST: for (int i = 0; i < 3; i++) { flatly(a, Stick{96, 68 + i * 60, 212, 68 + i * 60, t}, WHITE); flatly(a, Round{38, 58 + i * 60, 22, 22, 6}, WHITE); } break;
        case G_WHOLE: for (int i = 0; i < 4; i++) { const int x = i & 1 ? 208 : 48, y = i & 2 ? 208 : 48, dx = i & 1 ? -54 : 54, dy = i & 2 ? -54 : 54; flatly(a, Stick{x, y, x + dx, y, t}, WHITE); flatly(a, Stick{x, y, x, y + dy, t}, WHITE); } break;
        case G_NEAR: flatly(a, Disc{128, 128, 20}, WHITE); for (int r = 58; r <= 98; r += 40) flatly(a, [&](int u, int v) { const int x = u < 128 ? 128 - u : u - 128, y = v < 128 ? 128 - v : v - 128; return Hoop{128, 128, r, t}(u, v) && y < x; }, WHITE); break;
        default: break;
    }
}
static const Art* artOf(Icon which, int size) {
    static struct Made { Icon k; Art a; uint32_t used; } made[128];
    static uint32_t turn = 0;
    Made* at = made;                    // the one that was not needed for longest makes room
    turn++;
    for (Made& m : made) { if (m.a.px && m.k == which && m.a.n == size) { m.used = turn; return &m.a; } if (m.used < at->used) at = &m; }
    size_t bytes = static_cast<size_t>(size) * static_cast<size_t>(size) * 4;
    uint32_t* px = static_cast<uint32_t*>(kmallocAny(bytes));
    if (!px) return nullptr;
    kfree(at->a.px);
    memset(px, 0, bytes);
    *at = {which, {px, size}, turn};
    drawArt(at->a, which);
    return &at->a;
}
static void put(Icon which, int x, int y, int size, int alpha, bool one, uint32_t rgb) {
    if (which == I_NONE || size <= 0 || !seen({x, y, size, size})) return;
    const Art* a = artOf(which, size);
    for (int j = 0; a && j < size; j++) for (int i = 0; i < size; i++) if (uint32_t p = a->px[j * size + i]) V->blend(x + i, y + j, one ? rgb : p & 0xFFFFFF, static_cast<int>(p >> 24) * alpha / 255);
}
void icon(Icon which, int x, int y, int size, int alpha) { put(which, x, y, size, alpha, which >= G_LOGO, ACCENT); }
void glyph(Icon which, int x, int y, int size, uint32_t rgb, int alpha) { put(which, x, y, size, alpha, true, rgb); }
}
