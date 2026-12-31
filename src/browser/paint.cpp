#include <page.hpp>
#include <letters.hpp>
#include <string.hpp>
#include <text.hpp>

// Letters from outlines, boxes and pictures into a surface. Lengths inside
// letters are in 1/256 pixel.
struct OutlineGlyph { uint16_t code, offset, advance; };
#include "font_web.inc"
#include "font_more.inc"

struct Font { const OutlineGlyph* list; const uint8_t* data; int count; };
static const Font FONTS[5] = {
    {SANS_G, SANS, sizeof(SANS_G) / sizeof(SANS_G[0])},
    {SANS_BOLD_G, SANS_BOLD, sizeof(SANS_BOLD_G) / sizeof(SANS_BOLD_G[0])},
    {MONO_G, MONO, sizeof(MONO_G) / sizeof(MONO_G[0])},
    {MORE_G, MORE, sizeof(MORE_G) / sizeof(MORE_G[0])}, // other scripts, for all faces
    {MORE_BOLD_G, MORE_BOLD, sizeof(MORE_BOLD_G) / sizeof(MORE_BOLD_G[0])}, // the Latin ones of them
};
static const Font& fontOf(int face) { return FONTS[face & F_MONO ? 2 : face & F_BOLD ? 1 : 0]; }
static const Font& homeOf(const Font& f, const OutlineGlyph* o) { for (const Font* k = FONTS + 3; k < FONTS + 5; k++) if (o >= k->list && o < k->list + k->count) return *k; return f; }
static uint16_t g_quick[5][256]; // code to place in the list + 1

static const OutlineGlyph* glyphOf(const Font& f, uint32_t c) {
    if (c == 0xA0 || (c >= 0x2000 && c <= 0x200A) || c == 0x202F || c == 0x3000) c = ' ';
    uint16_t* quick = c < 256 ? &g_quick[&f - FONTS][c] : nullptr;
    if (quick && *quick) return *quick == 0xFFFF ? nullptr : f.list + *quick - 1;
    int lo = 0, hi = f.count - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2;
        if (f.list[m].code == c) { if (quick) *quick = static_cast<uint16_t>(m + 1); return f.list + m; }
        if (f.list[m].code < c) lo = m + 1; else hi = m - 1;
    }
    if (quick) *quick = 0xFFFF;
    return nullptr;
}
static bool isInvisible(uint32_t c) { return c == 0x20E3 || (c >= 0xE000 && c <= 0xF8FF) || (c >= 0xF0000 && c < 0x200000) || /* signs of fonts that are never loaded */ c == 0xAD || (c >= 0x200B && c <= 0x200F) || (c >= 0x202A && c <= 0x202E) || c == 0x2060 || (c >= 0x2066 && c <= 0x2069) || c == 0xFEFF || (c >= 0xFE00 && c <= 0xFE0F) || (c >= 0x300 && c <= 0x36F) || c < 32 || c == 127; }
static int advanceOf(const Font& f, uint32_t c, int size, const OutlineGlyph** g) { // in 1/256 pixel
    *g = nullptr;
    if (isInvisible(c)) return 0;
    *g = glyphOf(f, c);
    if (!*g && c >= 0x180 && &f == FONTS + 1) *g = glyphOf(FONTS[4], c);
    if (!*g && c >= 0x180) *g = glyphOf(FONTS[3], c);
    if (!*g && c > 0x2000) { // one that looks much the same
        static const uint16_t ALIKE[][2] = {{0x276E, 0x2039}, {0x276F, 0x203A}, {0x2770, 0x2039}, {0x2771, 0x203A}, {0x2715, 0xD7}, {0x2716, 0xD7}, {0x2A2F, 0xD7}, {0x2795, '+'}, {0x2796, 0x2013}, {0x2011, '-'}, {0x2012, 0x2013}, {0x2015, 0x2014}, {0x2024, '.'}, {0x22C5, 0xB7}, {0x2219, 0xB7}, {0x30FB, 0xB7}, {0x2215, '/'}, {0x2044, '/'}, {0x2216, '\\'}, {0x2223, '|'}, {0x2758, '|'}, {0xFF5C, '|'}};
        for (const uint16_t* k : ALIKE) if (k[0] == c) *g = glyphOf(f, k[1]);
    }
    if (!*g && c > 0x2000) if (const int wide = letterAdvance(c); wide >= 0) return wide * size;
    return *g ? (*g)->advance * size / 16 : c >= 0x1100 ? size * 256 : size * 150; // a frame for letters we do not have
}

// Steps through text the way it is shown: blanks collapse unless pre.
struct Walk {
    const char *t, *end;
    bool pre, blank = false;
    int column = 0, tab = 0;
    Walk(const char* text, size_t n, bool keep) : t(text), end(text + n), pre(keep) {}
    // Several signs that make one picture: flags, colours of skin, and people who do something.
    void follow(uint32_t* k) {
        const char* q = t;
        uint32_t n = nextChar(q, end);
        if (*k < 0x1F1E6) { if (n == 0xFE0F && hasPicture(*k)) { *k = inColour(*k); t = q; } return; }
        if (isFlagHalf(*k)) { if (isFlagHalf(n)) { *k = flagOf(*k, n); t = q; } return; }
        for (;;) {
            if ((n >= 0x1F3FB && n <= 0x1F3FF) || n == 0xFE0F) t = q;
            else if (n == 0x200D && q < end) { nextChar(q, end); t = q; }
            else return;
            if (t >= end) return;
            n = nextChar(q, end);
        }
    }
    bool next(uint32_t* c) {
        if (tab) { tab--; *c = ' '; return true; }
        while (t < end) {
            uint32_t k = nextChar(t, end);
            if (k == ' ' || k == '\n' || k == '\t' || k == '\r' || k == '\f') {
                if (pre) { if (k == '\t') { tab = 7 - column % 8; column += tab + 1; } else column++; if (k == '\r') continue; }
                else { if (blank) continue; blank = true; }
                *c = ' ';
                return true;
            }
            blank = false;
            column++;
            if (k >= 0x203C && t < end) follow(&k);
            *c = k;
            return true;
        }
        return false;
    }
};

// ---- Scripts that run from right to left ----
bool hasRtl(const char* t, size_t n) { // Hebrew and Arabic, by their first byte
    for (size_t i = 0; i < n; i++) if (static_cast<uint8_t>(t[i]) >= 0xD6) { uint8_t c = static_cast<uint8_t>(t[i]); if (c <= 0xDB || (c == 0xEF && i + 1 < n && static_cast<uint8_t>(t[i + 1]) >= 0xAC && static_cast<uint8_t>(t[i + 1]) < 0xBC)) return true; }
    return false;
}
static bool isMark(uint32_t c) { return (c >= 0x64B && c <= 0x65F) || c == 0x670 || (c >= 0x6D6 && c <= 0x6DC) || (c >= 0x6DF && c <= 0x6E8) || (c >= 0x610 && c <= 0x61A) || (c >= 0x591 && c <= 0x5C7 && c != 0x5BE); }
static int strongOf(uint32_t c) { // 1 to the left, 2 to the right, 3 a digit, 0 takes after its neighbours
    if ((c >= 0x660 && c <= 0x669) || (c >= 0x6F0 && c <= 0x6F9) || (c >= '0' && c <= '9')) return 3;
    if ((c >= 0x5BE && c <= 0x7FF && c != 0x60C && (c < 0x66A || c > 0x66D)) || (c >= 0xFB1D && c <= 0xFDFF) || (c >= 0xFE70 && c <= 0xFEFF)) return 1;
    return (c | 32) >= 'a' && (c | 32) <= 'z' ? 2 : c < 0xC0 || c == 0xD7 || c == 0xF7 || (c >= 0x2000 && c < 0x2C00) || (c >= 0x3000 && c < 0x3004) || c == 0x60C || (c >= 0x66A && c <= 0x66D) ? 0 : 2;
}
int textSide(const char* t, size_t n) { // of its first letter: 1 to the left, 2 to the right, 0 has none
    for (const char* end = t + n; t < end;) { int k = strongOf(nextChar(t, end)); if (k == 1 || k == 2) return k; }
    return 0;
}
static uint32_t formsOf(uint32_t c, int* count) { // the first joined form of a letter: alone, at the end, at the beginning, in the middle
    static const uint8_t COUNT[41] = {1, 2, 2, 2, 2, 4, 2, 4, 2, 4, 4, 4, 4, 4, 2, 2, 2, 2, 4, 4, 4, 4, 4, 4, 4, 4, 0, 0, 0, 0, 0, 4, 4, 4, 4, 4, 4, 4, 2, 2, 4};
    static const uint16_t OTHER[][3] = {{0x671, 0xFB50, 2}, {0x679, 0xFB66, 4}, {0x67E, 0xFB56, 4}, {0x686, 0xFB7A, 4}, {0x688, 0xFB88, 2}, {0x691, 0xFB8C, 2}, {0x698, 0xFB8A, 2}, {0x6A4, 0xFB6A, 4}, {0x6A9, 0xFB8E, 4},
        {0x6AD, 0xFBD3, 4}, {0x6AF, 0xFB92, 4}, {0x6BA, 0xFB9E, 2}, {0x6BE, 0xFBAA, 4}, {0x6C1, 0xFBA6, 4}, {0x6CC, 0xFBFC, 4}, {0x6D2, 0xFBAE, 2}};
    *count = 0;
    if (c >= 0x621 && c <= 0x64A) {
        if (c == 0x640) { *count = 5; return c; } // the line between letters
        uint32_t at = 0xFE80;
        for (uint32_t k = 0x621; k < c; k++) at += k == 0x640 ? 0 : COUNT[k - 0x621 - (k > 0x640)];
        *count = COUNT[c - 0x621 - (c > 0x640)];
        return *count ? at : c;
    }
    for (const uint16_t* k : OTHER) if (k[0] == c) { *count = k[2]; return k[1]; }
    return c;
}
static const int ROW = 1024;
static uint32_t g_row[ROW];
static uint8_t g_level[ROW];
// The next piece of the text as it is shown from left to right. base: 0 the text as a whole runs to the right, 1 to the left, -1 as its first letter says.
static int arranged(Walk& w, int base) {
    int n = 0;
    uint32_t c;
    while (n < ROW && w.next(&c)) if (!isMark(c)) g_row[n++] = c;
    // Letters join. A left neighbour in the text is one to the right on the screen.
    bool open = false; // the one before reaches out to this one
    int k = 0;
    for (int i = 0; i < n; i++) {
        c = g_row[i];
        int forms, after = 0;
        uint32_t first = formsOf(c, &forms);
        if (i + 1 < n) { if (g_row[i + 1] == 0x200D) after = 2; else formsOf(g_row[i + 1], &after); }
        if (c == 0x644 && i + 1 < n && (g_row[i + 1] == 0x622 || g_row[i + 1] == 0x623 || g_row[i + 1] == 0x625 || g_row[i + 1] == 0x627)) { // lam and alef are one sign
            uint32_t a = g_row[++i];
            g_row[k++] = (a == 0x622 ? 0xFEF5 : a == 0x623 ? 0xFEF7 : a == 0x625 ? 0xFEF9 : 0xFEFB) + open;
            open = false;
            continue;
        }
        if (forms >= 4 && forms < 5) { bool on = after >= 2; g_row[k++] = first + (open ? on ? 3 : 1 : on ? 2 : 0); open = true; }
        else if (forms == 2) { g_row[k++] = first + open; open = false; }
        else { g_row[k++] = first; open = forms == 5 || c == 0x200D; }
    }
    n = k;
    // Which way each part runs: even levels to the right, odd ones to the left.
    if (base < 0) { base = 0; for (int i = 0; i < n; i++) { int s = strongOf(g_row[i]); if (s == 1 || s == 2) { base = s == 1; break; } } }
    const uint8_t right = base ? 2 : 0;
    int last = base ? 1 : 2;
    for (int i = 0; i < n; i++) {
        int s = strongOf(g_row[i]);
        if (s == 1 || s == 2) last = s;
        if (!s && i && i + 1 < n && (g_row[i] == '.' || g_row[i] == ',' || g_row[i] == ':' || g_row[i] == '/') && strongOf(g_row[i - 1]) == 3 && strongOf(g_row[i + 1]) == 3) s = 3;
        g_level[i] = s == 1 ? 1 : s == 2 ? right : s == 3 ? (last == 1 ? 2 : right) : 9;
    }
    for (int i = 0, e; i < n; i = e) {
        for (e = i + 1; e < n && (g_level[e] == 9) == (g_level[i] == 9); e++) {}
        if (g_level[i] != 9) continue;
        int a = i ? g_level[i - 1] : base, b = e < n ? g_level[e] : base;
        if (a == 2 && !base) a = 1; // digits among such letters count as theirs
        if (b == 2 && !base) b = 1;
        for (int j = i; j < e; j++) g_level[j] = static_cast<uint8_t>(a == b ? a : base);
    }
    static const char PAIRS[] = "()[]{}<>";
    for (int i = 0; i < n; i++) if (g_level[i] == 1) {
        if (g_row[i] < 128) { for (int j = 0; j < 8; j++) if (static_cast<uint32_t>(PAIRS[j]) == g_row[i]) { g_row[i] = static_cast<uint32_t>(PAIRS[j ^ 1]); break; } }
        else if (g_row[i] == 0xAB || g_row[i] == 0xBB) g_row[i] ^= 0xAB ^ 0xBB;
    }
    for (int level = 2; level; level--) for (int i = 0, e; i < n; i = e) {
        e = i + 1;
        if (g_level[i] < level) continue;
        while (e < n && g_level[e] >= level) e++;
        for (int a = i, b = e - 1; a < b; a++, b--) { uint32_t t = g_row[a]; g_row[a] = g_row[b]; g_row[b] = t; uint8_t v = g_level[a]; g_level[a] = g_level[b]; g_level[b] = v; }
    }
    return n;
}
// Steps through what is to be drawn, left to right.
struct Shown {
    Walk w;
    int base, n = 0, i = 0;
    bool turns;
    Shown(const char* t, size_t len, bool pre, int way) : w(t, len, pre), base(way), turns(way == 1 || hasRtl(t, len)) {}
    bool next(uint32_t* c) {
        if (!turns) return w.next(c);
        if (i == n) { n = arranged(w, base); i = 0; if (!n) return false; }
        *c = g_row[i++];
        return true;
    }
};
int textWidth(const char* t, size_t n, int size, int face, bool pre) {
    const Font& f = fontOf(face);
    Shown w(t, n, pre, 0);
    uint32_t c;
    int64_t x = 0;
    const OutlineGlyph* g;
    while (w.next(&c)) x += advanceOf(f, c, size, &g);
    x = (x + 128) / 256;
    return static_cast<int>(x > 10000000 ? 10000000 : x);
}
void fontMetrics(int size, int, int* ascent, int* descent) {
    *ascent = (size * 95 + 50) / 100;
    *descent = (size * 25 + 50) / 100;
}

// ---------------------------------------------------------------------------
// Outlines to coverage
// ---------------------------------------------------------------------------
struct Raster { // cover: how much the outline climbs in this cell; area: what of it lies to the right
    int32_t *cover, *area;
    int w, h;
    void cell(int x, int y, int dy, int fx) { // fx: twice the mean place inside the cell
        if (y < 0 || y >= h || x >= w) return;
        if (x < 0) { x = 0; fx = 0; }
        cover[y * w + x] += dy;
        area[y * w + x] += dy * fx;
    }
    void row(int y, int x0, int y0, int x1, int y1) { // inside one line of pixels; y0, y1: 0..256
        int c0 = x0 >> 8, c1 = x1 >> 8;
        if (c0 == c1) { cell(c0, y, y1 - y0, (x0 & 255) + (x1 & 255)); return; }
        int dx = x1 - x0, dy = y1 - y0, step = dx > 0 ? 1 : -1, x = x0, at = y0;
        for (int c = c0; c != c1; c += step) {
            int edge = step > 0 ? (c + 1) << 8 : c << 8, ny = y0 + static_cast<int>(static_cast<int64_t>(dy) * (edge - x0) / dx);
            cell(c, y, ny - at, (x - (c << 8)) + (edge - (c << 8)));
            x = edge; at = ny;
        }
        cell(c1, y, y1 - at, (x - (c1 << 8)) + (x1 - (c1 << 8)));
    }
    void line(int x0, int y0, int x1, int y1) {
        if (y0 == y1) return;
        int r0 = y0 >> 8, r1 = y1 >> 8, step = y1 > y0 ? 1 : -1, x = x0, y = y0;
        if (r0 == r1) { row(r0, x0, y0 & 255, x1, y1 & 255); return; }
        for (int r = r0; r != r1; r += step) {
            int edge = step > 0 ? (r + 1) << 8 : r << 8, nx = x0 + static_cast<int>(static_cast<int64_t>(x1 - x0) * (edge - y0) / (y1 - y0));
            row(r, x, y - (r << 8), nx, edge - (r << 8));
            x = nx; y = edge;
        }
        row(r1, x, y - (r1 << 8), x1, y1 - (r1 << 8));
    }
    void curve(int x0, int y0, int cx, int cy, int x1, int y1) {
        int bend = (x0 - 2 * cx + x1 < 0 ? -(x0 - 2 * cx + x1) : x0 - 2 * cx + x1) + (y0 - 2 * cy + y1 < 0 ? -(y0 - 2 * cy + y1) : y0 - 2 * cy + y1), n = 1;
        while (n < 16 && bend > n * n * 128) n *= 2;
        int px = x0, py = y0;
        for (int i = 1; i <= n; i++) {
            int64_t a = n - i, b = i;
            int x = static_cast<int>((a * a * x0 + 2 * a * b * cx + b * b * x1) / (n * n)), y = static_cast<int>((a * a * y0 + 2 * a * b * cy + b * b * y1) / (n * n));
            line(px, py, x, y);
            px = x; py = y;
        }
    }
};
static int number(const uint8_t*& d) {
    uint32_t v = 0;
    for (int s = 0; ; s += 7) { uint8_t b = *d++; v |= static_cast<uint32_t>(b & 127) << s; if (!(b & 128)) break; }
    return static_cast<int>(v >> 1) ^ -static_cast<int>(v & 1);
}

struct Glyph { uint32_t code; uint16_t size; uint8_t face, part; int16_t x, y; uint16_t w, h; uint8_t* cov; uint32_t* rgba; }; // x, y: from the pen to the corner
static const int SLOTS = 4096, CACHE = 3 << 20;
static Glyph* g_glyphs = nullptr;
static int g_cached = 0;
static int32_t* g_cells = nullptr;
static int g_cellCount = 0;

void paintRelease() {
    if (g_glyphs) for (int i = 0; i < SLOTS; i++) { kfree(g_glyphs[i].cov); kfree(g_glyphs[i].rgba); }
    kfree(g_glyphs);
    kfree(g_cells);
    g_glyphs = nullptr;
    g_cells = nullptr;
    g_cached = g_cellCount = 0;
}
static const Glyph* rendered(const Font& f, const OutlineGlyph* o, uint32_t code, int size, int face, int part) { // part: quarters of a pixel to the right
    if (!g_glyphs) {
        g_glyphs = static_cast<Glyph*>(kmallocAny(sizeof(Glyph) * SLOTS));
        if (!g_glyphs) return nullptr;
        memset(g_glyphs, 0, sizeof(Glyph) * SLOTS);
    }
    face &= F_BOLD | F_ITALIC | F_MONO;
    uint32_t key = code ? code : 1;
    Glyph* g = &g_glyphs[(key * 31 + static_cast<uint32_t>(size) * 977 + static_cast<uint32_t>(face) * 331 + static_cast<uint32_t>(part) * 1531) % SLOTS];
    if (g->code == key && g->size == size && g->face == face && g->part == part) return g;
    g_cached -= g->w * g->h * (g->rgba ? 4 : 1);
    kfree(g->cov); kfree(g->rgba);
    memset(g, 0, sizeof(*g));
    if (g_cached > CACHE) { for (int i = 0; i < SLOTS; i++) { kfree(g_glyphs[i].cov); kfree(g_glyphs[i].rgba); } memset(g_glyphs, 0, sizeof(Glyph) * SLOTS); g_cached = 0; }
    g->code = key; g->size = static_cast<uint16_t>(size); g->face = static_cast<uint8_t>(face); g->part = static_cast<uint8_t>(part);

    if (!o && code > 0x2000) if (uint32_t* px = letterPicture(code, size * 9 / 8)) { // in colours of its own
        g->rgba = px;
        g->x = static_cast<int16_t>(size / 16); g->y = static_cast<int16_t>(-size * 15 / 16);
        g->w = g->h = static_cast<uint16_t>(size * 9 / 8);
        g_cached += g->w * g->h * 4;
        return g;
    }
    int up = size + size / 4 + 2, h = up + size / 2 + 2, left = size / 3 + 2, w = left + (o ? o->advance * size / 4096 : size) + size / 2 + 4;
    int cells = w * h;
    if (cells > g_cellCount) {
        kfree(g_cells);
        g_cells = static_cast<int32_t*>(kmallocAny(static_cast<size_t>(cells) * 8));
        g_cellCount = g_cells ? cells : 0;
        if (!g_cells) return nullptr;
    }
    memset(g_cells, 0, static_cast<size_t>(cells) * 8);
    Raster r = {g_cells, g_cells + cells, w, h};
    auto px = [&](int x, int y) { return left * 256 + part * 64 + (x * size + (face & F_ITALIC ? y * size / 5 : 0)) / 2; };
    auto py = [&](int y) { return up * 256 - y * size / 2; };
    auto trace = [&r](int n, const int* xs, const int* ys, const bool* on) { // one closed line
        int sx, sy, first = 0;
        if (on[0]) { sx = xs[0]; sy = ys[0]; first = 1; }
        else if (on[n - 1]) { sx = xs[n - 1]; sy = ys[n - 1]; }
        else { sx = (xs[0] + xs[n - 1]) / 2; sy = (ys[0] + ys[n - 1]) / 2; }
        int ax = sx, ay = sy, cx = 0, cy = 0;
        bool bent = false;
        for (int i = first; i < n; i++) {
            if (on[i]) { if (bent) r.curve(ax, ay, cx, cy, xs[i], ys[i]); else r.line(ax, ay, xs[i], ys[i]); ax = xs[i]; ay = ys[i]; bent = false; continue; }
            if (bent) { int mx = (cx + xs[i]) / 2, my = (cy + ys[i]) / 2; r.curve(ax, ay, cx, cy, mx, my); ax = mx; ay = my; }
            cx = xs[i]; cy = ys[i]; bent = true;
        }
        if (bent) r.curve(ax, ay, cx, cy, sx, sy); else r.line(ax, ay, sx, sy);
    };
    struct Far { decltype(trace)* draw; int left, up, size, lean; } far = {&trace, left * 256 + part * 64, up * 256, size, face & F_ITALIC ? 1 : 0};
    auto contour = [](void* to, int n, const int* x, const int* y, const bool* on) {
        const Far& q = *static_cast<Far*>(to);
        static int xs[1024], ys[1024];
        if (n < 2 || n > 1024) return;
        for (int i = 0; i < n; i++) { xs[i] = q.left + x[i] * q.size + (q.lean ? y[i] * q.size / 5 : 0); ys[i] = q.up - y[i] * q.size; }
        (*q.draw)(n, xs, ys, on);
    };
    if (!o && code > 0x2000 && letterOutline(code, contour, &far)) {}
    else if (o) {
        const uint8_t* d = f.data + o->offset;
        int x = 0, y = 0;
        for (int contours = *d++; contours > 0; contours--) {
            int n = *d++;
            static int xs[256], ys[256];
            static bool on[256];
            for (int i = 0; i < n; i++) {
                int a = number(d);
                on[i] = a & 1;
                x += (a - (a & 1)) / 2;
                y += number(d);
                xs[i] = px(x, y); ys[i] = py(y);
            }
            if (n < 2) continue;
            trace(n, xs, ys, on);
        }
    } else { // a small frame
        int s = size * 256, x0 = left * 256 + s / 12, x1 = x0 + (code >= 0x1100 ? s * 10 / 12 : s * 5 / 12), y0 = up * 256 - s * 3 / 4, y1 = up * 256, t = s / 14;
        r.line(x0, y1, x0, y0); r.line(x1, y0, x1, y1);
        r.line(x0 + t, y0 + t, x0 + t, y1 - t); r.line(x1 - t, y1 - t, x1 - t, y0 + t);
    }
    // Sums along each line give the coverage; keep only what is not empty.
    int x0 = w, x1 = -1, y0 = h, y1 = -1;
    for (int y = 0; y < h; y++) {
        int sum = 0;
        for (int x = 0; x < w; x++) {
            int i = y * w + x, v = sum * 512 + r.cover[i] * 512 - r.area[i];
            sum += r.cover[i];
            if (v < 0) v = -v;
            v = v >> 9;
            r.cover[i] = v > 255 ? 255 : v;
            if (r.cover[i]) { if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; y1 = y; }
        }
    }
    int fat = face & F_BOLD && (face & F_MONO || !o) ? size * 256 / 16 : 0; // there is no bold cut of these letters
    if (x1 >= 0 && fat) x1 = x1 + 1 + fat / 256 < w ? x1 + 1 + fat / 256 : w - 1;
    if (x1 < 0) return g;
    g->x = static_cast<int16_t>(x0 - left); g->y = static_cast<int16_t>(y0 - up);
    g->w = static_cast<uint16_t>(x1 - x0 + 1); g->h = static_cast<uint16_t>(y1 - y0 + 1);
    g->cov = static_cast<uint8_t*>(kmallocAny(static_cast<size_t>(g->w) * g->h));
    if (!g->cov) { g->w = g->h = 0; g->code = 0; return nullptr; }
    g_cached += g->w * g->h;
    for (int y = 0; y < g->h; y++) for (int x = 0; x < g->w; x++) {
        const int32_t* q = r.cover + (y + y0) * w + x + x0;
        int v = q[0];
        if (fat) {
            for (int k = 1; k <= fat / 256 && x + x0 >= k; k++) if (q[-k] > v) v = q[-k];
            int k = fat / 256 + 1, part2 = x + x0 >= k ? q[-k] * (fat % 256) / 256 : 0;
            v += part2 * (255 - v) / 255;
        }
        g->cov[y * g->w + x] = static_cast<uint8_t>(v);
    }
    return g;
}

// ---------------------------------------------------------------------------
// Pixels
// ---------------------------------------------------------------------------
static inline uint32_t mixed(uint32_t under, uint32_t over, uint32_t a) { // a: 0..256
    uint32_t rb = under & 0xFF00FF, g = under & 0xFF00;
    rb += ((over & 0xFF00FF) - rb) * a >> 8;
    g += ((over & 0xFF00) - g) * a >> 8;
    return (rb & 0xFF00FF) | (g & 0xFF00);
}
static Clip inside(const Surface& s, Clip c) {
    if (c.x0 < 0) c.x0 = 0;
    if (c.y0 < 0) c.y0 = 0;
    if (c.x1 > s.w) c.x1 = s.w;
    if (c.y1 > s.h) c.y1 = s.h;
    return c;
}
static void fillRect(Surface& s, const Clip& c, int x, int y, int w, int h, uint32_t argb) {
    int x1 = x + w, y1 = y + h;
    if (x < c.x0) x = c.x0;
    if (y < c.y0) y = c.y0;
    if (x1 > c.x1) x1 = c.x1;
    if (y1 > c.y1) y1 = c.y1;
    uint32_t a = (argb >> 24) + (argb >> 31), rgb = argb & 0xFFFFFF;
    if (!a) return;
    for (; y < y1; y++) {
        uint32_t* p = s.px + static_cast<size_t>(y) * static_cast<size_t>(s.stride);
        if (a == 256) for (int i = x; i < x1; i++) p[i] = rgb;
        else for (int i = x; i < x1; i++) p[i] = mixed(p[i], rgb, a);
    }
}
// How much of the pixel dx, dy steps from the corner lies inside a circle of radius r: 0..256.
static int corner(int r, int dx, int dy) {
    if (r <= 0) return dx >= 0 && dy >= 0 ? 256 : 0;
    if (dx < 0 || dy < 0) return 0;
    if (dx >= r || dy >= r) return 256;
    int in = 0;
    for (int j = 1; j < 8; j += 2) for (int i = 1; i < 8; i += 2) { int64_t x = r * 8 - dx * 8 - i, y = r * 8 - dy * 8 - j; if (x * x + y * y <= static_cast<int64_t>(r) * r * 64) in++; }
    return in * 16;
}
static int boxCover(int x, int y, int w, int h, int r) { // of the pixel x, y of a box
    if (x < 0 || y < 0 || x >= w || y >= h) return 0;
    if (x >= w - r && x >= r) x = w - 1 - x;
    if (y >= h - r && y >= r) y = h - 1 - y;
    return corner(r, x, y);
}
static void dot(Surface& s, const Clip& c, int x, int y, uint32_t argb, int cover) {
    if (x < c.x0 || y < c.y0 || x >= c.x1 || y >= c.y1 || cover <= 0) return;
    uint32_t& p = s.px[static_cast<size_t>(y) * static_cast<size_t>(s.stride) + static_cast<size_t>(x)];
    p = mixed(p, argb & 0xFFFFFF, ((argb >> 24) + (argb >> 31)) * static_cast<uint32_t>(cover) >> 8);
}
void drawBox(Surface& s, const Clip& bounds, int x, int y, int w, int h, int r, uint32_t argb) {
    Clip c = inside(s, bounds);
    if (w <= 0 || h <= 0 || !(argb >> 24)) return;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (r <= 0) { fillRect(s, c, x, y, w, h, argb); return; }
    fillRect(s, c, x, y + r, w, h - 2 * r, argb);
    fillRect(s, c, x + r, y, w - 2 * r, r, argb);
    fillRect(s, c, x + r, y + h - r, w - 2 * r, r, argb);
    for (int j = 0; j < r; j++) {
        if (y + j >= c.y1 && y + h - 1 - j >= c.y1) continue;
        for (int i = 0; i < r; i++) {
            int k = corner(r, i, j);
            dot(s, c, x + i, y + j, argb, k); dot(s, c, x + w - 1 - i, y + j, argb, k);
            dot(s, c, x + i, y + h - 1 - j, argb, k); dot(s, c, x + w - 1 - i, y + h - 1 - j, argb, k);
        }
    }
}
static void drawBorder(Surface& s, const Clip& c, int x, int y, int w, int h, int r, const uint8_t* e, const uint32_t* color) {
    if (w <= 0 || h <= 0) return;
    int t = e[0], right = e[1], b = e[2], l = e[3];
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    if (t + b > h) { t = t < h ? t : h; b = h - t; }
    if (l + right > w) { l = l < w ? l : w; right = w - l; }
    int top = r > t ? r : t, low = r > b ? r : b, le = r > l ? r : l, re = r > right ? r : right;
    if (r <= 0) { top = t; low = b; le = re = 0; }
    fillRect(s, c, x + le, y, w - le - re, t, color[0]);
    fillRect(s, c, x + le, y + h - b, w - le - re, b, color[2]);
    fillRect(s, c, x, y + top, l, h - top - low, color[3]);
    fillRect(s, c, x + w - right, y + top, right, h - top - low, color[1]);
    if (r <= 0) return;
    int ir = r - (t > l ? t : l);
    if (ir < 0) ir = 0;
    auto corners = [&](int x0, int x1, int y0, int y1, bool isTop, bool isLeft) {
        for (int j = y0; j < y1; j++) if (y + j >= c.y0 && y + j < c.y1) for (int i = x0; i < x1; i++) {
            int k = boxCover(i, j, w, h, r) * (256 - boxCover(i - l, j - t, w - l - right, h - t - b, ir)) >> 8;
            int side = isTop && (t && j * (isLeft ? le : re) <= (isLeft ? i : w - 1 - i) * top) ? 0 : !isTop && (b && (h - 1 - j) * (isLeft ? le : re) <= (isLeft ? i : w - 1 - i) * low) ? 2 : isLeft ? 3 : 1;
            if (!e[side]) continue;
            dot(s, c, x + i, y + j, color[side], k);
        }
    };
    corners(0, le, 0, top, true, true);
    corners(w - re, w, 0, top, true, false);
    corners(0, le, h - low, h, false, true);
    corners(w - re, w, h - low, h, false, false);
}
void drawText(Surface& s, const Clip& bounds, int x, int base, const char* t, size_t n, int size, int face, uint32_t rgb, bool pre, int way) {
    uint32_t part = rgb >> 24 && rgb >> 24 != 255 ? (rgb >> 24) + (rgb >> 31) : 256; // of its strength
    Clip c = inside(s, bounds);
    if (base + size / 2 + 2 < c.y0 || base - size - size / 4 - 2 > c.y1) return;
    const Font& f = fontOf(face);
    Shown w(t, n, pre, way);
    uint32_t k;
    int64_t pen = static_cast<int64_t>(x) * 256;
    while (w.next(&k)) {
        const OutlineGlyph* o;
        int adv = advanceOf(f, k, size, &o);
        int64_t at = pen;
        pen += adv;
        if (!adv || k == ' ' || k == 0xA0 || (pen >> 8) + size < c.x0) continue;
        if ((at >> 8) - size > c.x1) break;
        at += 32;
        const Glyph* g = rendered(homeOf(f, o), o, k, size, face, static_cast<int>(at >> 6 & 3));
        if (g && g->rgba) {
            const int gx = static_cast<int>(at >> 8) + g->x, gy = base + g->y;
            for (int j = gy < c.y0 ? c.y0 - gy : 0; j < g->h && gy + j < c.y1; j++) for (int i = gx < c.x0 ? c.x0 - gx : 0; i < g->w && gx + i < c.x1; i++) {
                const uint32_t v = g->rgba[j * g->w + i], a = v >> 24;
                uint32_t& p = s.px[static_cast<size_t>(gy + j) * static_cast<size_t>(s.stride) + static_cast<size_t>(gx + i)];
                if (a) p = mixed(p, v & 0xFFFFFF, (a + (a >> 7)) * part >> 8);
            }
        }
        if (!g || !g->cov) continue;
        int gx = static_cast<int>(at >> 8) + g->x, gy = base + g->y;
        int x0 = gx < c.x0 ? c.x0 - gx : 0, x1 = gx + g->w > c.x1 ? c.x1 - gx : g->w;
        for (int j = gy < c.y0 ? c.y0 - gy : 0; j < g->h && gy + j < c.y1; j++) {
            uint32_t* p = s.px + static_cast<size_t>(gy + j) * static_cast<size_t>(s.stride) + gx;
            const uint8_t* v = g->cov + j * g->w;
            for (int i = x0; i < x1; i++) if (v[i]) p[i] = part != 256 ? mixed(p[i], rgb & 0xFFFFFF, (v[i] + (v[i] >> 7)) * part >> 8) : v[i] == 255 ? rgb & 0xFFFFFF : mixed(p[i], rgb & 0xFFFFFF, v[i] + (v[i] >> 7));
        }
    }
}
void textDots(int x, int base, const char* t, size_t n, int size, int face, void (*dot)(void* to, int x, int y, int cover), void* to) {
    const Font& f = fontOf(face);
    Shown w(t, n, true, -1);
    uint32_t k;
    int64_t pen = static_cast<int64_t>(x) * 256 + 32;
    while (w.next(&k)) {
        const OutlineGlyph* o;
        int adv = advanceOf(f, k, size, &o);
        const Glyph* g = adv && k != ' ' && k != 0xA0 ? rendered(homeOf(f, o), o, k, size, face, static_cast<int>(pen >> 6 & 3)) : nullptr;
        if (g && g->cov) for (int j = 0; j < g->h; j++) for (int i = 0; i < g->w; i++) if (int v = g->cov[j * g->w + i]) dot(to, static_cast<int>(pen >> 8) + g->x + i, base + g->y + j, v);
        pen += adv;
    }
}
int glyphPath(uint32_t c, int face, GlyphPoint* out, int most, int* step) {
    const Font& f = fontOf(face);
    const OutlineGlyph* o;
    *step = advanceOf(f, c, 4096, &o) / 256;
    if (!o || !most) return 0;
    const uint8_t* d = homeOf(f, o).data + o->offset;
    int x = 0, y = 0, count = 0;
    for (int contours = *d++; contours > 0; contours--) {
        int n = *d++;
        for (int i = 0; i < n; i++) {
            int a = number(d);
            x += (a - (a & 1)) / 2;
            y += number(d);
            if (count < most) out[count++] = {x, y, (a & 1) != 0, i + 1 == n};
        }
    }
    return count;
}
void fitSize(const Fit& f, int w, int h, int* pw, int* ph) {
    int ow = f.pic ? f.pic->ownW : 0, oh = f.pic ? f.pic->ownH : 0;
    if (ow <= 0 || oh <= 0) { *pw = w; *ph = h; if (f.how == 3) { if (f.w.set) *pw = f.w.of(w); if (f.h.set) *ph = f.h.of(h); } return; }
    if (f.how == 0 && !f.pic->loose) { *pw = ow; *ph = oh; return; }
    int64_t byW = static_cast<int64_t>(oh) * w / ow; // its height when as wide as the box
    if (f.how < 3) { bool wide = f.how == 1 ? byW >= h : byW <= h; *pw = wide ? w : static_cast<int>(static_cast<int64_t>(ow) * h / oh); *ph = wide ? static_cast<int>(byW) : h; }
    else {
        *pw = f.w.set ? f.w.of(w) : -1; *ph = f.h.set ? f.h.of(h) : -1;
        if (*pw < 0) *pw = static_cast<int>(static_cast<int64_t>(ow) * *ph / oh);
        if (*ph < 0) *ph = static_cast<int>(static_cast<int64_t>(oh) * *pw / ow);
    }
    if (*pw < 1) *pw = 1;
    if (*ph < 1) *ph = 1;
}
static uint32_t faded(uint32_t argb, uint8_t alpha) { return alpha == 255 ? argb : (argb & 0xFFFFFF) | ((argb >> 24) * alpha / 255) << 24; }
static void drawBlend(Surface& s, const Clip& c, int x, int y, int w, int h, int r, const Blend& b, uint8_t alpha) {
    const int ax = b.dx < 0 ? -b.dx : b.dx, ay = b.dy < 0 ? -b.dy : b.dy;
    const int64_t len = static_cast<int64_t>(w) * ax + static_cast<int64_t>(h) * ay; // corner to corner along its direction
    if (len <= 0) return;
    int at[Blend::MOST];
    for (int i = 0; i < b.count; i++) at[i] = b.at[i] != NOWHERE ? b.at[i] + static_cast<int>(b.px[i] * 1000000ll / len) : i == 0 ? 0 : i == b.count - 1 ? 1000 : NOWHERE;
    if (at[b.count - 1] < at[0]) at[b.count - 1] = at[0];
    for (int i = 1; i < b.count; i++) if (at[i] == NOWHERE) { int e = i; while (at[e] == NOWHERE) e++; for (int k = i; k < e; k++) at[k] = at[i - 1] + (at[e] - at[i - 1]) * (k - i + 1) / (e - i + 1); } else if (at[i] < at[i - 1]) at[i] = at[i - 1];
    uint32_t steps[257];
    for (int i = 0, k = 0; i <= 256; i++) {
        int t = i * 1000 / 256;
        while (k < b.count && at[k] <= t) k++;
        if (!k) { steps[i] = b.color[0]; continue; }
        if (k == b.count) { steps[i] = b.color[k - 1]; continue; }
        int span = at[k] - at[k - 1], part = span > 0 ? (t - at[k - 1]) * 256 / span : 256;
        const uint32_t p = b.color[k - 1], q = b.color[k];
        const int pa = static_cast<int>(p >> 24) * (256 - part), qa = static_cast<int>(q >> 24) * part, all = pa + qa; // a clear colour has no say in the mixture
        uint32_t out = static_cast<uint32_t>(all / 256) << 24;
        for (int sh = 0; all && sh < 24; sh += 8) out |= static_cast<uint32_t>((static_cast<int>(p >> sh & 255) * pa + static_cast<int>(q >> sh & 255) * qa) / all) << sh;
        steps[i] = out;
    }
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    for (int j = y < c.y0 ? c.y0 : y; j < y + h && j < c.y1; j++) for (int i = x < c.x0 ? c.x0 : x; i < x + w && i < c.x1; i++) {
        int64_t t = (static_cast<int64_t>(2 * (i - x) + 1 - w) * b.dx + static_cast<int64_t>(2 * (j - y) + 1 - h) * b.dy + len) * 128 / len;
        dot(s, c, i, j, faded(steps[t < 0 ? 0 : t > 256 ? 256 : t], alpha), r ? boxCover(i - x, j - y, w, h, r) : 256);
    }
}
static void drawPicture(Surface& s, const Clip& c, int x, int y, int w, int h, const Picture32& p, int r = 0, uint8_t alpha = 255, uint32_t color = 0) { // color: only its shape, in this colour
    if (w <= 0 || h <= 0 || p.w <= 0 || p.h <= 0) return;
    int y0 = y < c.y0 ? c.y0 : y, y1 = y + h > c.y1 ? c.y1 : y + h, x0 = x < c.x0 ? c.x0 : x, x1 = x + w > c.x1 ? c.x1 : x + w;
    bool same = p.w == w && p.h == h, special = r > 0 || alpha != 255 || color;
    if (r > w / 2) r = w / 2;
    if (r > h / 2) r = h / 2;
    for (int j = y0; j < y1; j++) {
        const uint32_t* from = p.px + (same ? static_cast<size_t>(j - y) : static_cast<size_t>(static_cast<int64_t>(j - y) * p.h / h)) * static_cast<size_t>(p.w);
        uint32_t* to = s.px + static_cast<size_t>(j) * static_cast<size_t>(s.stride);
        for (int i = x0; i < x1; i++) {
            uint32_t v = from[same ? i - x : static_cast<int>(static_cast<int64_t>(i - x) * p.w / w)];
            if (!special) { to[i] = !p.clear ? v & 0xFFFFFF : mixed(to[i], v & 0xFFFFFF, (v >> 24) + (v >> 31)); continue; }
            if (color) v = (color & 0xFFFFFF) | ((v >> 24) * (color >> 24) / 255) << 24;
            dot(s, c, i, j, faded(v, alpha), r ? boxCover(i - x, j - y, w, h, r) : 256);
        }
    }
}

// ---------------------------------------------------------------------------
// The page
// ---------------------------------------------------------------------------
static Clip both(const Clip& a, const Clip& b) { return {a.x0 > b.x0 ? a.x0 : b.x0, a.y0 > b.y0 ? a.y0 : b.y0, a.x1 < b.x1 ? a.x1 : b.x1, a.y1 < b.y1 ? a.y1 : b.y1}; }
static const uint32_t FOCUS = 0xFF2F6FDE;

static void drawField(Surface& s, const Clip& outer, const Item& k, int x, int y, bool focus) {
    const Elem* n = k.node;
    const Field* f = n->field;
    const char* type = attrOf(n, "type");
    auto is = [&](const char* t) { return n->tag == T_INPUT && type && sameNoCase(type, t); };
    int size = k.size, up, down;
    fontMetrics(size, k.face, &up, &down);
    if (is("checkbox") || is("radio")) {
        bool round = is("radio"), on = f && f->checked;
        int r = round ? k.w / 2 : 3;
        drawBox(s, outer, x, y, k.w, k.h, r, on || (focus && !n->style->noRing) ? FOCUS : 0xFF767F8C);
        if (on && !round) {
            for (int i = 0; i < k.w * 2; i++) { // a tick
                int px = x + k.w / 4 + i / 4, py = y + k.h / 2 + (i < k.w / 2 ? i / 4 : k.w / 8 - (i - k.w / 2) / 4);
                if (px < x + k.w * 4 / 5) drawBox(s, outer, px, py, 2, 2, 0, 0xFFFFFFFF);
            }
        } else if (on) drawBox(s, outer, x + k.w * 3 / 10, y + k.h * 3 / 10, k.w - 2 * (k.w * 3 / 10), k.h - 2 * (k.h * 3 / 10), k.w, 0xFFFFFFFF);
        else drawBox(s, outer, x + 1, y + 1, k.w - 2, k.h - 2, r > 1 ? r - 1 : 1, 0xFFFFFFFF);
        return;
    }
    Clip c = both(outer, {x, y - 2, x + k.w, y + k.h + 2});
    if (is("submit") || is("button") || is("reset") || is("image")) {
        const char* t = attrOf(n, "value");
        if (!t) t = is("image") ? attrOf(n, "alt") : is("reset") ? "Reset" : "Submit";
        if (t && k.color >> 24) { size_t m = strlen(t); drawText(s, c, x + (k.w - textWidth(t, m, size, k.face)) / 2, y + (k.h - up - down) / 2 + up, t, m, size, k.face, k.color); }
        return;
    }
    if (n->tag == T_SELECT) {
        int i = 0;
        for (Elem* o = n->first; o; o = nextNode(o, n)) if (o->tag == T_OPTION && f && i++ == f->chosen) {
            Buffer b;
            nodeText(o, b);
            Clip shown = c;
            shown.x1 -= size;
            if (k.color >> 24) drawText(s, shown, x, y + (k.h - up - down) / 2 + up, b.text(), b.len, size, k.face, k.color);
            b.release();
            break;
        }
        for (int j = 0; j < 4; j++) drawBox(s, outer, x + k.w - 10 + j, y + k.h / 2 - 2 + j, 8 - 2 * j, 1, 0, 0xFF555E6B);
        return;
    }
    if (!f) return;
    const char* t = f->text;
    size_t len = f->len;
    uint32_t color = k.color;
    char dots[3 * 64 + 1];
    size_t cursor = f->cursor;
    if (is("password")) {
        size_t m = len < 64 ? len : 64;
        for (size_t i = 0; i < m; i++) memcpy(dots + i * 3, "\xE2\x97\x8F", 3);
        t = dots; len = m * 3; cursor = (cursor < m ? cursor : m) * 3;
    }
    if (!len && !focus) { const char* p = attrOf(n, "placeholder"); if (p) { t = p; len = strlen(p); color = 0xFF7C8592; } }
    if (n->tag == T_TEXTAREA) {
        int line = size * 13 / 10, row = 0, at = 0, rows = k.h / line > 0 ? k.h / line : 1;
        size_t start = 0;
        for (int pass = 0; pass < 2; pass++) { // first find the row of the cursor, then draw
            int skip = pass && at >= rows ? at - rows + 1 : 0;
            row = 0; start = 0;
            for (;;) {
                size_t e = start, fit = start;
                while (e < len && t[e] != '\n') { const char* q = t + e; nextChar(q, t + len); size_t next = static_cast<size_t>(q - t); if (textWidth(t + start, next - start, size, k.face, true) > k.w && e > start) break; e = next; }
                fit = e;
                if (cursor >= start && cursor <= e) at = pass ? at : row;
                if (pass && row >= skip) {
                    int ty = y + (row - skip) * line;
                    if (color >> 24) drawText(s, c, x, ty + up, t + start, fit - start, size, k.face, color, true);
                    if (focus && at == row && cursor >= start && cursor <= e) drawBox(s, outer, x + textWidth(t + start, cursor - start, size, k.face, true), ty, 1, up + down, 0, 0xFF000000 | k.color);
                }
                if (e >= len) break;
                start = t[e] == '\n' ? e + 1 : e;
                row++;
            }
        }
        return;
    }
    int cx = textWidth(t, cursor < len ? cursor : len, size, k.face, true), shift = focus && cx > k.w - 2 ? cx - k.w + 2 : 0, base = y + (k.h - up - down) / 2 + up;
    if (color >> 24) drawText(s, c, x - shift, base, t, len, size, k.face, color, true);
    if (focus) drawBox(s, c, x - shift + (f->len ? cx : 0), base - up, 1, up + down, 0, 0xFF000000 | k.color);
}
static bool sameLetters(const char* t, const char* small, size_t n) { for (size_t i = 0; i < n; i++) if (lowerChar(t[i]) != small[i]) return false; return true; }

static const uint32_t GREYS[4] = {0xFF808080, 0xFF808080, 0xFF808080, 0xFF808080}; // the style went away meanwhile
void paintPage(const Page& p, Surface& s, int left, int top, const Clip& view, const Elem* focus) {
    Clip v = inside(s, view);
    if (!p.inFrame || !p.bare) fillRect(s, v, v.x0, v.y0, v.x1 - v.x0, v.y1 - v.y0, p.background | 0xFF000000);
    int dx = view.x0 - left, dy = view.y0 - top;
    for (int i = 0; i < p.order.n; i++) {
        const Item& k = p.items.at[p.order.at[i]];
        if (k.kind == I_NONE || k.kind == I_SPOT || k.alpha < 3) continue;
        int x = k.x + dx, y = k.y + dy;
        if (y > v.y1 + 4 || y + k.h < v.y0 - 4 || x > v.x1 || (k.kind != I_TEXT && x + k.w < v.x0)) continue;
        Clip c = v;
        if (k.clip >= 0) { Clip q = p.clips.at[k.clip]; if (q.x1 < 1 << 29) { q.x0 += dx; q.x1 += dx; } q.y0 += dy; q.y1 = q.y1 < 1 << 29 ? q.y1 + dy : q.y1; c = both(v, q); }
        if (c.x0 >= c.x1 || c.y0 >= c.y1) continue;
        switch (k.kind) {
            case I_BOX: if (!(k.color >> 24)) break; drawBox(s, c, x, y, k.w, k.h, k.radius, faded(k.color, k.alpha)); break;
            case I_BACK: case I_CUT: {
                const Fit* f = !k.node->style ? nullptr : k.kind == I_CUT ? k.node->style->cut : k.node->style->back;
                if (!f) break;
                if (f->blend) { drawBlend(s, c, x, y, k.w, k.h, k.radius, *f->blend, k.alpha); break; }
                if (!f->pic || k.w <= 0 || k.h <= 0) break;
                int pw, ph;
                int byX = 1000 + k.base, byY = 1000 + static_cast<int>(k.len), left, up;
                if (byX < 0) byX = -byX;
                if (byY < 0) byY = -byY;
                if ((byX == 1000 && byY == 1000) || !byX || !byY) { fitSize(*f, k.w, k.h, &pw, &ph); left = f->x.of(k.w - pw); up = f->y.of(k.h - ph); }
                else { // as it would be, then all of it larger or smaller
                    auto by = [](int v, int more) { return static_cast<int>((static_cast<int64_t>(v) * more + (v < 0 ? -500 : 500)) / 1000); };
                    const int w = static_cast<int>((static_cast<int64_t>(k.w) * 1000 + byX / 2) / byX), h = static_cast<int>((static_cast<int64_t>(k.h) * 1000 + byY / 2) / byY);
                    fitSize(*f, w, h, &pw, &ph);
                    left = by(f->x.of(w - pw), byX); up = by(f->y.of(h - ph), byY);
                    pw = by(pw, byX); ph = by(ph, byY);
                    if (pw < 1) pw = 1;
                    if (ph < 1) ph = 1;
                }
                int px = x + left, py = y + up, ex = px + pw, ey = py + ph;
                Clip q = both(c, {x, y, x + k.w, y + k.h});
                if (f->again & 1) { while (px > q.x0) px -= pw; while (px + pw <= q.x0) px += pw; ex = q.x1; }
                if (f->again & 2) { while (py > q.y0) py -= ph; while (py + ph <= q.y0) py += ph; ey = q.y1; }
                bool whole = px <= x && py <= y && px + pw >= x + k.w && py + ph >= y + k.h && pw == k.w && ph == k.h;
                for (int b = py; b < ey; b += ph) for (int a = px; a < ex; a += pw) drawPicture(s, q, a, b, pw, ph, *f->pic, whole ? k.radius : 0, k.alpha, k.kind == I_CUT ? k.color : 0);
                break;
            }
            case I_BORDER: {
                uint32_t color[4];
                for (int q = 0; q < 4; q++) color[q] = faded(k.node->style ? k.node->style->borderColor[q] : GREYS[q], k.alpha);
                drawBorder(s, c, x, y, k.w, k.h, k.radius, k.edge, color); if (k.node == focus && !k.node->framed && !k.node->style->noRing) { const uint32_t f[4] = {FOCUS, FOCUS, FOCUS, FOCUS}; const uint8_t e[4] = {2, 2, 2, 2}; drawBorder(s, c, x, y, k.w, k.h, k.radius, e, f); } break; }
            case I_TEXT: {
                if (faded(k.color, k.alpha) >> 24 < 3) break; // there, but not to be seen
                if (p.find && *p.find) {
                    size_t n = strlen(p.find);
                    for (size_t q = 0; q + n <= k.len; q++) if (sameLetters(k.text + q, p.find, n)) { int a = textWidth(k.text, q, k.size, k.face, k.radius), b = textWidth(k.text, q + n, k.size, k.face, k.radius); drawBox(s, c, x + a - 1, y, b - a + 2, k.h, 2, 0xFFFFD84D); q += n - 1; }
                }
                drawText(s, c, x, y + k.base, k.text, k.len, k.size, k.face, faded(k.color, k.alpha), k.radius, k.edge[0]);
                int thick = k.size / 14 > 0 ? k.size / 14 : 1;
                if (k.lines & F_UNDER) fillRect(s, c, x, y + k.base + 1 + k.size / 12, k.w, thick, faded(k.color, k.alpha));
                if (k.lines & F_STRIKE) fillRect(s, c, x, y + k.base - k.size * 3 / 10, k.w, thick, faded(k.color, k.alpha));
                break;
            }
            case I_IMAGE:
                if (k.node->framed) { if (p.paintFrame) p.paintFrame(p.frameOwner, k, s, both(c, {x, y, x + k.w, y + k.h}), x, y); break; }
                if (k.node->image) { drawPicture(s, c, x, y, k.w, k.h, *k.node->image, k.radius, k.alpha); break; }
                if (k.w > 32 && k.h > 20 && k.node->tag == T_IMG) { // a missing icon needs no frame
                    static const uint8_t THIN[4] = {1, 1, 1, 1};
                    static const uint32_t GRAY[4] = {0xFFC9CED6, 0xFFC9CED6, 0xFFC9CED6, 0xFFC9CED6};
                    drawBorder(s, c, x, y, k.w, k.h, 0, THIN, GRAY);
                    const char* a = attrOf(k.node, "alt");
                    if (a && k.h >= 14) drawText(s, both(c, {x + 3, y, x + k.w - 3, y + k.h}), x + 5, y + 4 + 11, a, strlen(a), 12, 0, 0x6B7480);
                }
                break;
            case I_FIELD: drawField(s, c, k, x, y, k.node == focus); break;
            case I_DOT:
                if (k.face == 3) drawBox(s, c, x, y, k.w, k.h, 0, 0xFF000000 | k.color);
                else if (k.face == 1) drawBox(s, c, x, y, k.w, k.h, k.w, 0xFF000000 | k.color);
                else { const uint8_t e[4] = {1, 1, 1, 1}; const uint32_t q = 0xFF000000 | k.color, col[4] = {q, q, q, q}; drawBorder(s, c, x, y, k.w, k.h, k.w / 2, e, col); }
                break;
            default: break;
        }
        if (k.node == focus && k.kind == I_TEXT && k.node && !(k.node->style && k.node->style->noRing)) fillRect(s, c, x, y + k.h - 1, k.w, 2, FOCUS);
    }
}
