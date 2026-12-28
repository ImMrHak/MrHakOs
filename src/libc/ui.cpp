#include <ui.hpp>
#include <string.hpp>
#include <text.hpp>

namespace ui {

struct UiGlyph { uint16_t at; uint8_t w, h; int8_t left, top; uint8_t advance; };
#include "font_ui.inc"
struct UiFont { const UiGlyph* glyphs; const uint8_t* bits; char first, last; int size; };
static const UiFont SMALL = {UI_15_G, UI_15, ' ', '~', 15}, MIDDLE = {UI_19_G, UI_19, ' ', '~', 19}, HEAD = {UI_30_G, UI_30, ' ', '~', 30}, BIG = {UI_BIG_G, UI_BIG, '0', ':', 84};

Vga* V = nullptr;
int W, H, U, F;
static const UiFont* g_font;

void uiStart(Vga* screen) {
    V = screen;
    W = static_cast<int>(V->pixelWidth());
    H = static_cast<int>(V->pixelHeight());
    U = H >= 1500 ? 2 : 1;
    g_font = H / U < 860 ? &SMALL : &MIDDLE;
    F = g_font->size * U;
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
void panel(const Rect& r, int radius, uint32_t rgb) {
    box(r, radius, LINE);
    box(r.x + U, r.y + U, r.w - 2 * U, r.h - 2 * U, radius - U, rgb);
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
void logo(int cx, int cy, int size) { ring(cx, cy, size, size / 4 > 3 ? size / 4 : 3, C_BLUE, C_VIOLET); }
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
        if (far < s) V->blend(x, y, 0, (s - far) * (s - far) * 135 / (s * s));
    }
}

// ---------------------------------------------------------------------------
// Letters
// ---------------------------------------------------------------------------
static const UiFont& fontOf(Size s) { return s == LARGE ? HEAD : s == CLOCK ? BIG : *g_font; }
static int scaleOf(Size s) { return s == CLOCK && H < 1500 ? 1 : U; }
static char letterOf(const char* t, const UiFont& f) { return *t < f.first || *t > f.last ? f.first <= '?' && f.last >= '?' ? '?' : 0 : *t; }
int width(const char* t, Size s) {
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
            for (int at = 0; at < total;) { // see scripts/gen_font.py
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
        for (int k = 0; k < 16; k++) if (in((x * 8 + (k & 3) * 2 + 1) * 32 / a.n, (y * 8 + (k >> 2) * 2 + 1) * 32 / a.n)) hits++;
        if (!hits) continue;
        uint32_t& d = a.px[y * a.n + x], rgb = mix(top, low, y * 255 / a.n);
        int s = hits * alpha / 16, was = static_cast<int>(d >> 24), all = s + was * (255 - s) / 255;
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

static void folderArt(Art& a) {
    stamp(a, Round{20, 44, 100, 60, 16}, 0x3E7FC8, 0x2F69AC);
    stamp(a, Round{20, 64, 216, 150, 18}, 0x3E7FC8, 0x2A5F9E);
    stamp(a, Round{36, 76, 184, 60, 8}, 0xE8EEF6, 0xC7D3E2);
    stamp(a, Round{20, 92, 216, 126, 18}, 0x86C2FA, 0x3F88DB);
}
static void sheetArt(Art& a) {
    auto page = [](int u, int v) { return Round{52, 20, 152, 216, 14}(u, v) && u - v <= 132; };
    stamp(a, [&](int u, int v) { return page(u - 3, v - 5); }, 0x05080C, 0x05080C, 60);
    stamp(a, page, 0xFFFFFF, 0xD3DBE6);
    stamp(a, Tri{152, 20, 204, 72, 152, 72}, 0xAEBBCC, 0x8FA0B6);
}
static void tileArt(Art& a, uint32_t top, uint32_t low) { stamp(a, Round{22, 22, 212, 212, 48}, top, low); }
static void globeArt(Art& a, int x, int y, int r, uint32_t rgb, int t) {
    stamp(a, Hoop{x, y, r, t}, rgb, rgb);
    stamp(a, Oval{x, y, r * 45 / 100, r, t}, rgb, rgb);
    stamp(a, Stick{x - r, y, x + r, y, t}, rgb, rgb);
    auto in = [&](auto s) { stamp(a, [&](int u, int v) { return s(u, v) && Disc{x, y, r}(u, v); }, rgb, rgb); };
    in(Stick{x - r, y - r / 2, x + r, y - r / 2, t * 2 / 3});
    in(Stick{x - r, y + r / 2, x + r, y + r / 2, t * 2 / 3});
}
static void hills(Art& a, int x, int y, int w, int h) { // a landscape
    Round frame{x, y, w, h, 12};
    stamp(a, frame, 0x9ED4FF, 0xDFF1FF);
    stamp(a, Disc{x + w * 72 / 100, y + h * 30 / 100, h * 14 / 100}, 0xFFD66B, 0xFFC23D);
    stamp(a, [&](int u, int v) { return frame(u, v) && Tri{x + w * 62 / 100, y + h * 42 / 100, x + w * 115 / 100, y + h, x + w * 10 / 100, y + h}(u, v); }, 0x59B07A, 0x2F8A58);
    stamp(a, [&](int u, int v) { return frame(u, v) && Tri{x + w * 30 / 100, y + h * 30 / 100, x + w * 75 / 100, y + h, x - w * 15 / 100, y + h}(u, v); }, 0x3F9A6A, 0x1F7048);
}
static void drawArt(Art& a, Icon k) {
    const uint32_t deep = 0x1F5796;
    switch (k) {
        case I_FOLDER: folderArt(a); break;
        case I_HOME: folderArt(a);
            stamp(a, Tri{128, 112, 176, 158, 80, 158}, deep, deep);
            stamp(a, [](int u, int v) { return Round{94, 152, 68, 46, 6}(u, v) && !Round{118, 170, 20, 40, 3}(u, v); }, deep, deep); break;
        case I_DOCS: folderArt(a); for (int i = 0; i < 3; i++) stamp(a, Stick{92, 130 + i * 25, i == 2 ? 138 : 164, 130 + i * 25, 6}, deep, deep); break;
        case I_DOWN: folderArt(a);
            stamp(a, Stick{128, 118, 128, 160, 9}, deep, deep); stamp(a, Tri{92, 150, 164, 150, 128, 186}, deep, deep); stamp(a, Stick{96, 198, 160, 198, 6}, deep, deep); break;
        case I_PICS: folderArt(a); hills(a, 78, 116, 100, 80); break;
        case I_DESK: folderArt(a);
            stamp(a, [](int u, int v) { return Round{82, 118, 92, 58, 8}(u, v) && !Round{92, 128, 72, 38, 4}(u, v); }, deep, deep); stamp(a, Stick{106, 192, 150, 192, 6}, deep, deep); stamp(a, Round{120, 174, 16, 18, 0}, deep, deep); break;
        case I_MUSIC: folderArt(a);
            stamp(a, Disc{106, 184, 15}, deep, deep); stamp(a, Disc{154, 174, 15}, deep, deep); stamp(a, Stick{117, 182, 117, 128, 5}, deep, deep); stamp(a, Stick{165, 172, 165, 118, 5}, deep, deep); stamp(a, Stick{117, 130, 165, 120, 9}, deep, deep); break;
        case I_FILE: sheetArt(a); break;
        case I_TEXT: sheetArt(a); for (int i = 0; i < 5; i++) stamp(a, Stick{80, 98 + i * 25, i == 4 ? 132 : 174, 98 + i * 25, 5}, i ? 0x8C9BB0 : C_BLUE, i ? 0x8C9BB0 : C_BLUE); break;
        case I_IMAGE:
            stamp(a, Round{22, 44, 212, 172, 18}, 0xFFFFFF, 0xCFD8E4); hills(a, 38, 60, 180, 140); break;
        case I_SOUND: sheetArt(a);
            stamp(a, Disc{102, 188, 18}, 0xC062DA, 0xA04CC4); stamp(a, Disc{156, 176, 18}, 0xC062DA, 0xA04CC4); stamp(a, Stick{115, 186, 115, 118, 6}, 0xC062DA, 0xA04CC4); stamp(a, Stick{169, 174, 169, 106, 6}, 0xC062DA, 0xA04CC4); stamp(a, Stick{115, 120, 169, 108, 10}, 0xC062DA, 0xA04CC4); break;
        case I_FILM: stamp(a, Round{22, 48, 212, 164, 18}, 0x39435A, 0x1E2534);
            for (int i = 0; i < 6; i++) { stamp(a, Round{36 + i * 32, 58, 18, 14, 3}, 0xAEBBCC, 0xAEBBCC); stamp(a, Round{36 + i * 32, 188, 18, 14, 3}, 0xAEBBCC, 0xAEBBCC); }
            stamp(a, Tri{106, 92, 164, 130, 106, 168}, 0xFFFFFF, 0xD5DCE6); break;
        case I_WEB: tileArt(a, 0x6DB2FF, 0x7E4FD6); globeArt(a, 128, 128, 68, 0xFFFFFF, 6); break;
        case I_TERM: tileArt(a, 0x46536B, 0x46536B); stamp(a, Round{28, 28, 200, 200, 43}, 0x232B39, 0x0F131A);
            stamp(a, Stick{74, 92, 112, 128, 10}, C_BLUE, C_BLUE); stamp(a, Stick{112, 128, 74, 164, 10}, C_VIOLET, C_VIOLET); stamp(a, Stick{130, 168, 178, 168, 9}, 0xFFFFFF, 0xFFFFFF); break;
        case I_TASKS: tileArt(a, 0x3CC79A, 0x1B7F78);
            for (int i = 0; i < 4; i++) { static const int HIGH[4] = {50, 96, 70, 118}; stamp(a, Round{62 + i * 36, 188 - HIGH[i], 24, HIGH[i], 7}, 0xFFFFFF, 0xE4F6F0); } break;
        case I_TOOLS: tileArt(a, 0x8593AB, 0x4C586E);
            stamp(a, [](int u, int v) { // a gear
                u -= 128; v -= 128;
                int d = u * u + v * v;
                if (d < 24 * 24 || d > 80 * 80) return false;
                if (d <= 58 * 58) return true;
                int m = u < 0 ? -u : u, n = v < 0 ? -v : v, s = (u + v) * 181 / 256, t = (u - v) * 181 / 256;
                return m < 14 || n < 14 || (s < 14 && s > -14) || (t < 14 && t > -14);
            }, 0xFFFFFF, 0xE3E9F2); break;
        case I_TRASH: case I_TRASHFULL:
            if (k == I_TRASHFULL) { stamp(a, Round{86, 28, 56, 70, 6}, 0xFFFFFF, 0xDCE3EC); stamp(a, Stick{150, 48, 176, 84, 16}, 0xD9E4F2, 0xB9C8DB); }
            stamp(a, [](int u, int v) { int in = (v - 76) / 9; return v >= 76 && Round{58 + in, 60, 140 - 2 * in, 172, 18}(u, v); }, 0xB4C1D2, 0x74849B);
            for (int i = 0; i < 3; i++) stamp(a, Stick{96 + i * 32 + (1 - i) * 0, 108, 100 + i * 28, 204, 5}, 0x5D6C82, 0x5D6C82);
            stamp(a, Round{44, 64, 168, 24, 12}, 0xDDE5EF, 0xA9B8CB);
            if (k == I_TRASH) stamp(a, [](int u, int v) { return Round{100, 44, 56, 30, 12}(u, v) && !Round{112, 56, 32, 30, 4}(u, v); }, 0xDDE5EF, 0xA9B8CB);
            break;
        case I_DRIVE: stamp(a, Round{26, 74, 204, 112, 22}, 0xC3CEDC, 0x7E8DA2); stamp(a, Round{26, 134, 204, 52, 20}, 0x8E9DB2, 0x5F6E84); stamp(a, Disc{196, 160, 9}, GREEN, GREEN); stamp(a, Stick{52, 160, 120, 160, 5}, 0x4A586C, 0x4A586C); break;
        case I_USER: stamp(a, Disc{128, 128, 124}, C_BLUE, 0x9B62DD);
            stamp(a, Disc{128, 100, 44}, 0xFFFFFF, 0xF1F5FB);
            stamp(a, [](int u, int v) { return Oval{128, 226, 40, 32, 38}(u, v) || (Disc{128, 226, 60}(u, v)) ? Disc{128, 128, 112}(u, v) : false; }, 0xFFFFFF, 0xE6EDF7); break;
        default: break;
    }
}
void icon(Icon which, int x, int y, int size, int alpha) {
    static struct Made { Icon k; Art a; } made[96];
    static int count = 0;
    if (which == I_NONE || size <= 0 || !seen({x, y, size, size})) return;
    Art* a = nullptr;
    for (int i = 0; i < count; i++) if (made[i].k == which && made[i].a.n == size) a = &made[i].a;
    if (!a) {
        if (count == 96) return;
        size_t bytes = static_cast<size_t>(size) * static_cast<size_t>(size) * 4;
        uint32_t* px = static_cast<uint32_t*>(kmallocAny(bytes));
        if (!px) return;
        memset(px, 0, bytes);
        made[count] = {which, {px, size}};
        a = &made[count++].a;
        drawArt(*a, which);
    }
    for (int j = 0; j < size; j++) for (int i = 0; i < size; i++) if (uint32_t p = a->px[j * size + i]) V->blend(x + i, y + j, p & 0xFFFFFF, static_cast<int>(p >> 24) * alpha / 255);
}
}
