#include <vga.hpp>
#include <draw.hpp>
#include <gpu.hpp>
#include <heap.hpp>
#include <io.hpp>
#include <motion.hpp>
#include <string.hpp>
#include "font.inc"

static const int GLYPHS = sizeof(FONT_CODES) / sizeof(FONT_CODES[0]);
struct FontSize { int w, h, scale; };
static const FontSize FONTS[] = {{9, 18, 1}, {12, 24, 1}, {9, 18, 2}, {12, 24, 2}, {12, 24, 3}};
static const int FONT_COUNT = 5;

static uint8_t* g_glyphs = nullptr;     // coverage 0-15, one byte per pixel
static uint32_t g_textLive[80 * 25], g_textShown[80 * 25]; // needs no heap

// The first 16 colours; the rest of the 256 are computed.
static const uint32_t PALETTE[16] = {
    0x141617, 0xE0645C, 0x74BD8B, 0xDDAE55, 0x6BA8E0, 0xC48BC9, 0x5FBDBB, 0xD6D7D5,
    0x73787A, 0xF28880, 0x97D8AC, 0xF2CB7D, 0x93C3EE, 0xDDAAE1, 0x88DAD7, 0xFFFFFF,
};
static uint32_t colour(uint8_t n) {
    if (n < 16) return PALETTE[n];
    if (n >= 232) { uint32_t v = 8 + (n - 232) * 10u; return v << 16 | v << 8 | v; }
    auto level = [](uint32_t v) { return v ? 55 + v * 40 : 0; };
    n = static_cast<uint8_t>(n - 16);
    return level(n / 36) << 16 | level(n / 6 % 6) << 8 | level(n % 6);
}
// The nearest of the 16 colours of VGA text mode.
static uint8_t textColour(uint8_t n) {
    static const uint8_t PC[8] = {0, 4, 2, 6, 1, 5, 3, 7};
    if (n < 16) return static_cast<uint8_t>(PC[n & 7] | (n & 8));
    uint32_t c = colour(n), r = c >> 16, g = c >> 8 & 255, b = c & 255, top = r > g ? r : g;
    if (b > top) top = b;
    if (top < 60) return 0;
    uint8_t v = static_cast<uint8_t>((r * 2 > top ? 4 : 0) | (g * 2 > top ? 2 : 0) | (b * 2 > top ? 1 : 0));
    return top > 190 ? v | 8 : v;
}
static uint8_t textCharacter(uint32_t c) {
    static const struct { uint16_t code; uint8_t pc; } MAP[] = {
        {0x2500, 0xC4}, {0x2502, 0xB3}, {0x250C, 0xDA}, {0x2510, 0xBF}, {0x2514, 0xC0}, {0x2518, 0xD9}, {0x256D, 0xDA}, {0x256E, 0xBF}, {0x2570, 0xC0}, {0x256F, 0xD9},
        {0x251C, 0xC3}, {0x2524, 0xB4}, {0x252C, 0xC2}, {0x2534, 0xC1}, {0x253C, 0xC5}, {0x2588, 0xDB}, {0x2584, 0xDC}, {0x2580, 0xDF}, {0x258C, 0xDD}, {0x2590, 0xDE},
        {0x2591, 0xB0}, {0x2592, 0xB1}, {0x2593, 0xB2}, {0x25CF, 7}, {0x25CB, 9}, {0x2022, 7}, {0x276F, '>'}, {0x2013, '-'}, {0x2014, '-'}, {0x2018, '\''}, {0x2019, '\''},
        {0x201C, '"'}, {0x201D, '"'}, {0x2190, 0x1B}, {0x2191, 0x18}, {0x2192, 0x1A}, {0x2193, 0x19}, {0x2713, 0xFB}, {0x2717, 'x'}, {0x2026, 0xFA},
        {0xE9, 0x82}, {0xE8, 0x8A}, {0xE0, 0x85}, {0xE7, 0x87}, {0xEA, 0x88}, {0xF4, 0x93}, {0xEE, 0x8C}, {0xFB, 0x96}, {0xF9, 0x97}, {0xFC, 0x81}, {0xE4, 0x84}, {0xF6, 0x94},
        {0xF1, 0xA4}, {0xDF, 0xE1}, {0xB0, 0xF8}, {0xB1, 0xF1}, {0xB5, 0xE6}, {0xA3, 0x9C}, {0xD7, 'x'}, {0xE1, 0xA0}, {0xED, 0xA1}, {0xF3, 0xA2}, {0xFA, 0xA3}};
    if (c >= 0x20 && c < 0x7F) return static_cast<uint8_t>(c);
    for (auto& m : MAP) if (m.code == c) return m.pc;
    return '?';
}

Vga::Vga(Grid* first) {
    base = nullptr;
    width = height = pitch = 0;
    bytes = 0;
    redShift = 16; blueShift = 0;
    cols = 80; rows = 25;
    fontIndex = 0;
    cellW = 8; cellH = 16; scale = 1; originX = originY = 0;
    area = clip = {0, 0, 0, 0};
    canvas = nullptr; covered = nullptr;
    for (Grid*& q : grids) q = nullptr;
    grids[0] = g = front = first;
    memset(first, 0, sizeof(Grid));
    first->live = g_textLive; shown = g_textShown;
    pointerOn = pointerDrawn = false;
    pointerX = pointerY = 0;
    set_color(7, 0);
    clear();
    repaint();
}

// ---------------------------------------------------------------------------
// Sizes
// ---------------------------------------------------------------------------
int Vga::usualFont() const {
    // The largest letters that leave room for 120 columns, as on a big desktop
    // terminal window; small screens get the small ones.
    int best = 0;
    for (int i = 1; i < FONT_COUNT; i++) if (area.w / (FONTS[i].w * FONTS[i].scale) >= 120) best = i;
    return best;
}
void Vga::init_fb(uintptr_t addr, uint32_t p, uint32_t w, uint32_t h, uint8_t bpp, uint8_t redAt, uint8_t blueAt) {
    base = reinterpret_cast<volatile uint8_t*>(addr);
    pitch = p; width = w; height = h;
    bytes = static_cast<uint8_t>(bpp / 8);
    redShift = redAt; blueShift = blueAt;
    clip = area = {0, 0, static_cast<int>(w), static_cast<int>(h)};
    fontIndex = -1;
    useFont(usualFont());
    if (!g_glyphs || shown == g_textShown) base = nullptr; // no memory
}
void Vga::useFont(int index) {
    const FontSize& f = FONTS[index];
    if (fontIndex < 0 || FONTS[fontIndex].h != f.h || !g_glyphs) {
        uint32_t total = static_cast<uint32_t>(GLYPHS * f.w * f.h), at = 0;
        uint8_t* g = static_cast<uint8_t*>(kmalloc(total));
        if (!g) return;
        const uint8_t* p = f.h == 18 ? FONT_18 : FONT_24;
        for (uint32_t n = 0; at < total;) { // see scripts/generate/gen_font.py
            auto next = [&]() { uint8_t b = p[n / 2]; return static_cast<uint8_t>(n++ & 1 ? b >> 4 : b & 15); };
            uint8_t v = next(), more = v == 0 || v == 15 ? next() : 0;
            for (int i = 0; i <= more && at < total; i++) g[at++] = v;
        }
        kfree(g_glyphs);
        g_glyphs = g;
    }
    int across = f.w * f.scale, down = f.h * f.scale, c = area.w / across, r = area.h / down;
    if (!resize(c, r)) return;
    fontIndex = index;
    scale = f.scale;
    cellW = across;
    cellH = down;
    originX = area.x + (area.w - c * cellW) / 2;
    originY = area.y + (area.h - r * cellH) / 2;
    if (!covered) { lift(); fill(area.x, area.y, area.w, area.h, PALETTE[0]); }
    repaint();
}
void Vga::setArea(const Rect& r) {
    // Another area may want other letters, unless somebody chose a size.
    bool usual = fontIndex == usualFont();
    area = r;
    useFont(usual ? usualFont() : fontIndex);
}
static uint32_t* blank(size_t n) {
    uint32_t* p = static_cast<uint32_t*>(kmallocAny(n * 4));
    for (size_t i = 0; p && i < n; i++) p[i] = ' ' | 7u << 16;
    return p;
}
// Every grid gets another size. What was in it stays, up to the new width.
bool Vga::resize(int c, int r) {
    if (c == cols && r == rows && shown != g_textShown) return true;
    if (c < 20 || r < 5) return false;
    size_t n = static_cast<size_t>(c) * static_cast<size_t>(r);
    uint32_t *fresh[8] = {}, *glass = blank(n);
    bool ok = glass != nullptr;
    for (int i = 0; i < 8; i++) if (grids[i] && !(fresh[i] = blank(n))) ok = false;
    if (!ok) { kfree(glass); for (uint32_t* f : fresh) kfree(f); return false; }
    uint32_t keep = static_cast<uint32_t>(heapStats().total / 32 / (static_cast<uint32_t>(c) * 4));
    if (keep > 5000) keep = 5000;
    for (int k = 0; k < 8; k++) if (Grid* q = grids[k]) {
        uint32_t* l = fresh[k];
        uint32_t* h = static_cast<uint32_t*>(kmallocAny(static_cast<size_t>(keep) * static_cast<size_t>(c) * 4));
        int newY = q->y < r ? q->y : r - 1;
        auto copy = [&](uint32_t* to, int row) { // row: as for lineAt
            const uint32_t* from = row >= rows || row < -q->historyCount ? nullptr : lineAt(q, row);
            for (int i = 0; i < c; i++) to[i] = from && i < cols ? from[i] : (' ' | 7u << 16);
        };
        q->viewBack = 0;
        q->marked = false;
        q->top = q->bottom = 0;
        if (q->aside) { kfree(q->aside); q->aside = blank(n); q->asideX = 0; q->asideY = 0; }
        for (int i = 0; i < r; i++) copy(l + i * c, q->y - newY + i);
        int count = 0;
        if (h) {
            count = q->historyCount + q->y - newY;
            if (count < 0) count = 0;
            if (count > static_cast<int>(keep)) count = static_cast<int>(keep);
            for (int i = 0; i < count; i++) copy(h + i * c, q->y - newY - count + i);
        }
        if (q->live != g_textLive) kfree(q->live);
        kfree(q->history);
        q->live = l; q->history = h;
        q->historyLines = h ? static_cast<int>(keep) : 0;
        q->historyCount = count;
        q->historyNext = q->historyLines ? count % q->historyLines : 0;
        q->y = newY;
        if (q->x > c) q->x = c;
    }
    if (shown != g_textShown) kfree(shown);
    shown = glass;
    cols = c; rows = r;
    return true;
}
bool Vga::addGrid(Grid* q) {
    memset(q, 0, sizeof(*q));
    q->attribute = 7u << 16;
    q->cursor = true;
    q->live = blank(static_cast<size_t>(cols) * static_cast<size_t>(rows));
    if (!q->live) return false;
    uint32_t keep = static_cast<uint32_t>(heapStats().total / 32 / (static_cast<uint32_t>(cols) * 4));
    if (keep > 5000) keep = 5000;
    q->history = static_cast<uint32_t*>(kmallocAny(static_cast<size_t>(keep) * static_cast<size_t>(cols) * 4));
    q->historyLines = q->history ? static_cast<int>(keep) : 0;
    for (Grid*& at : grids) if (!at) { at = q; return true; }
    removeGrid(q);
    return false;
}
void Vga::removeGrid(Grid* q) {
    for (Grid*& at : grids) if (at == q) at = nullptr;
    if (front == q) front = nullptr;
    if (q->live != g_textLive) kfree(q->live);
    kfree(q->history);
    kfree(q->aside);
    q->live = q->history = q->aside = nullptr;
    q->historyLines = q->historyCount = q->historyNext = 0;
}
bool Vga::zoom(int step) {
    if (!base) return false;
    int i = step ? fontIndex + step : usualFont();
    if (i < 0 || i >= FONT_COUNT || i == fontIndex || area.w / (FONTS[i].w * FONTS[i].scale) < 60) return false;
    useFont(i);
    return fontIndex == i;
}

// ---------------------------------------------------------------------------
// The grid
// ---------------------------------------------------------------------------
const uint32_t* Vga::lineAt(const Grid* q, int row) const {
    return row >= 0 ? q->live + row * cols : q->history + ((q->historyNext + row + q->historyLines) % q->historyLines) * cols;
}
void Vga::erase(int fromX, int fromY, int toX, int toY) {
    for (int i = fromY * cols + fromX; i < toY * cols + toX && i < rows * cols; i++) g->live[i] = ' ' | g->attribute;
    if (g == front) dirty = true;
}
void Vga::clear() { erase(0, 0, 0, rows); g->x = g->y = 0; }
void Vga::set_xy(int newX, int newY) {
    if (newX >= 0 && newX < cols && newY >= 0 && newY < rows) { g->x = newX; g->y = newY; }
    dirty = true;
}
void Vga::scroll() {
    if (g->historyLines) {
        memcpy(g->history + g->historyNext * cols, g->live, static_cast<size_t>(cols) * 4);
        g->historyNext = (g->historyNext + 1) % g->historyLines;
        if (g->historyCount < g->historyLines) g->historyCount++;
    }
    g->scrolled++;
    memmove(g->live, g->live + cols, static_cast<size_t>(cols * (rows - 1)) * 4);
    g->y = rows - 1;
    erase(0, g->y, 0, rows);
}
void Vga::shift(int from, int to, int n) {
    if (from < 0 || to > rows || from >= to) return;
    int all = to - from, k = n < 0 ? -n : n;
    if (k > all) k = all;
    size_t bytes = static_cast<size_t>(cols * (all - k)) * 4;
    if (n > 0) { memmove(g->live + (from + k) * cols, g->live + from * cols, bytes); erase(0, from, 0, from + k); }
    else { memmove(g->live + from * cols, g->live + (from + k) * cols, bytes); erase(0, to - k, 0, to); }
}
void Vga::shiftCells(int n) {
    if (g->x >= cols) return;
    uint32_t* line = g->live + g->y * cols;
    int k = n < 0 ? -n : n, left = cols - g->x;
    if (k > left) k = left;
    if (n > 0) { memmove(line + g->x + k, line + g->x, static_cast<size_t>(left - k) * 4); erase(g->x, g->y, g->x + k, g->y); }
    else { memmove(line + g->x, line + g->x + k, static_cast<size_t>(left - k) * 4); erase(cols - k, g->y, cols, g->y); }
}
void Vga::other(bool on) {
    if (on == (g->aside != nullptr)) return;
    size_t n = static_cast<size_t>(cols) * static_cast<size_t>(rows) * 4;
    if (on) {
        g->aside = blank(n / 4);
        if (!g->aside) return;
        memcpy(g->aside, g->live, n);
        g->asideX = g->x; g->asideY = g->y;
        clear();
    } else {
        memcpy(g->live, g->aside, n);
        kfree(g->aside);
        g->aside = nullptr;
        g->x = g->asideX; g->y = g->asideY;
    }
    dirty = true;
}
void Vga::putChar(uint32_t c) {
    if (g == front) { endView(); dirty = true; }
    if (c == '\r') { g->x = 0; return; }
    if (c == '\b') { if (g->x > 0) g->x--; return; }
    if (c == '\t') { do putChar(' '); while (g->x % 8 && g->x < cols); return; }
    int end = g->bottom ? g->bottom : rows;
    auto down = [&]() {
        if (g->y == end - 1) { if (g->top || end < rows || g->aside) shift(g->top, end, -1); else scroll(); }
        else if (g->y < rows - 1) g->y++;
    };
    if (c == '\n') { g->x = 0; down(); return; }
    if (c < 0x20 || c == 0x7F) return;
    if (c > 0xFFFF) c = '?';
    if (g->x >= cols) { g->x = 0; down(); }
    g->live[g->y * cols + g->x++] = c | g->attribute;
}
void Vga::view(int n) {
    if (!front) return;
    Grid* g = front;
    g->viewBack += n;
    if (g->viewBack > g->historyCount) g->viewBack = g->historyCount;
    if (g->viewBack < 0) g->viewBack = 0;
    dirty = true;
}

// ---------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------
uint32_t Vga::device(uint32_t rgb) const {
    return (rgb >> 16 & 255) << redShift | (rgb >> 8 & 255) << 8 | (rgb & 255) << blueShift;
}
void Vga::pixel(int px, int py, uint32_t rgb) {
    if (px < clip.x || py < clip.y || px >= clip.x + clip.w || py >= clip.y + clip.h) return;
    if (canvas) { canvas[static_cast<uint32_t>(py) * width + static_cast<uint32_t>(px)] = rgb; return; }
    volatile uint8_t* p = base + static_cast<uint32_t>(py) * pitch + static_cast<uint32_t>(px) * bytes;
    uint32_t v = device(rgb);
    if (bytes == 4) *reinterpret_cast<volatile uint32_t*>(p) = v;
    else { p[0] = static_cast<uint8_t>(v); p[1] = static_cast<uint8_t>(v >> 8); p[2] = static_cast<uint8_t>(v >> 16); }
}
void Vga::fill(int px, int py, int w, int h, uint32_t rgb) {
    if (!canvas) gpuWait();
    int x1 = px + w < clip.x + clip.w ? px + w : clip.x + clip.w, y1 = py + h < clip.y + clip.h ? py + h : clip.y + clip.h;
    for (int j = py > clip.y ? py : clip.y; j < y1; j++) {
        int i = px > clip.x ? px : clip.x;
        if (canvas) for (uint32_t* d = canvas + static_cast<uint32_t>(j) * width + i; i < x1; i++) *d++ = rgb;
        else for (; i < x1; i++) pixel(i, j, rgb);
    }
}
void Vga::blit(int px, int py, int w, int h, const uint32_t* from, int stride) {
    if (!canvas) gpuWait();
    int x0 = px > clip.x ? px : clip.x, x1 = px + w < clip.x + clip.w ? px + w : clip.x + clip.w, y1 = py + h < clip.y + clip.h ? py + h : clip.y + clip.h;
    for (int y = py > clip.y ? py : clip.y; y < y1; y++) {
        const uint32_t* s = from + static_cast<size_t>(y - py) * static_cast<size_t>(stride) + (x0 - px);
        if (canvas) { if (x1 > x0) memcpy(canvas + static_cast<uint32_t>(y) * width + x0, s, static_cast<size_t>(x1 - x0) * 4); }
        else if (bytes == 4 && redShift == 16) {
            if (x1 > x0) pixelsOut(reinterpret_cast<volatile uint32_t*>(base + static_cast<uint32_t>(y) * pitch) + x0, s, static_cast<size_t>(x1 - x0));
        } else for (int x = x0; x < x1; x++) pixel(x, y, *s++);
    }
}
// Slow on real hardware: only for edges and letters.
uint32_t Vga::read(int px, int py) const {
    if (canvas) return canvas[static_cast<uint32_t>(py) * width + static_cast<uint32_t>(px)];
    const volatile uint8_t* p = base + static_cast<uint32_t>(py) * pitch + static_cast<uint32_t>(px) * bytes;
    uint32_t v = bytes == 4 ? *reinterpret_cast<const volatile uint32_t*>(p) : static_cast<uint32_t>(p[0] | p[1] << 8 | p[2] << 16);
    return (v >> redShift & 255) << 16 | (v & 0xFF00) | (v >> blueShift & 255);
}
void Vga::blend(int px, int py, uint32_t rgb, int alpha) {
    if (alpha <= 0 || px < clip.x || py < clip.y || px >= clip.x + clip.w || py >= clip.y + clip.h) return;
    if (alpha < 255) {
        uint32_t under = read(px, py), v = 0;
        for (int s = 0; s < 24; s += 8) v |= ((under >> s & 255) * static_cast<uint32_t>(255 - alpha) + (rgb >> s & 255) * static_cast<uint32_t>(alpha)) / 255 << s;
        rgb = v;
    }
    pixel(px, py, rgb);
}

// An arrow: X edge, . inside.
static const char* const ARROW[19] = {
    "X", "XX", "X.X", "X..X", "X...X", "X....X", "X.....X", "X......X", "X.......X", "X........X",
    "X.........X", "X......XXXXX", "X...X..X", "X..XX..X", "X.X  X..X", "XX   X..X", "X     X..X", "      X..X", "       XX"};
static int pointerScale(uint32_t height) { return height >= 1500 ? 2 : 1; }
void Vga::lift() {
    if (!pointerDrawn) return;
    gpuWait();
    pointerDrawn = false;
    Rect was = clip;
    clip = {0, 0, static_cast<int>(width), static_cast<int>(height)};
    int k = pointerScale(height), n = 0;
    for (int j = 0; j < 19 * k; j++) for (int i = 0; i < 12 * k; i++) pixel(pointerX + i, pointerY + j, under[n++]);
    clip = was;
}
void Vga::drop() {
    if (pointerDrawn || !pointerOn || !base) return;
    gpuWait();
    pointerDrawn = true;
    Rect was = clip;
    clip = {0, 0, static_cast<int>(width), static_cast<int>(height)};
    int k = pointerScale(height), n = 0;
    for (int j = 0; j < 19 * k; j++) for (int i = 0; i < 12 * k; i++) {
        int px = pointerX + i, py = pointerY + j;
        under[n++] = px < clip.w && py < clip.h ? read(px, py) : 0;
    }
    for (int j = 0; j < 19 * k; j++) for (int i = 0; ARROW[j / k][i / k]; i++) if (ARROW[j / k][i / k] != ' ') pixel(pointerX + i, pointerY + j, ARROW[j / k][i / k] == 'X' ? 0x10141B : 0xFFFFFF);
    clip = was;
}
void Vga::movePointer(int px, int py) {
    if (px == pointerX && py == pointerY && pointerOn == pointerDrawn) return;
    lift();
    pointerX = px; pointerY = py;
    drop();
}
void Vga::send(const Rect& r, uint32_t* from, int stride, int px, int py) {
    const int k = pointerScale(height), w = 12 * k, h = 19 * k;
    auto inside = [&](int x, int y) { return x >= r.x && y >= r.y && x + w <= r.x + r.w && y + h <= r.y + r.h; };
    const bool with = pointerOn && pointerDrawn && inside(pointerX, pointerY) && inside(px, py);
    if (with) { // no reading from the glass, and it does not flicker
        pointerX = px; pointerY = py;
        uint32_t* at = from + static_cast<size_t>(py - r.y) * static_cast<size_t>(stride) + (px - r.x);
        for (int j = 0, n = 0; j < h; j++, at += stride) {
            const char* row = ARROW[j / k];
            memcpy(under + n, at, static_cast<size_t>(w) * 4);
            n += w;
            for (int i = 0; row[i / k]; i++) if (row[i / k] != ' ') at[i] = row[i / k] == 'X' ? 0x10141B : 0xFFFFFF;
        }
    } else lift();
    if (bytes != 4 || redShift != 16 || !gpuCopy(r, from, stride)) blit(r.x, r.y, r.w, r.h, from, stride);
    if (with) return;
    drop();
    if (pointerOn) movePointer(px, py);
}
bool Vga::cellAt(int px, int py, int* col, int* row) const {
    int c = (px - originX) / cellW, r = (py - originY) / cellH;
    bool in = px >= area.x && py >= area.y && px < area.x + area.w && py < area.y + area.h;
    *col = px < originX || c < 0 ? 0 : c >= cols ? cols - 1 : c;
    *row = py < originY || r < 0 ? 0 : r >= rows ? rows - 1 : r;
    return in;
}
uint32_t Vga::markedCell(int64_t mark) const {
    int row = static_cast<int>((mark >> 10) - front->scrolled), col = static_cast<int>(mark & 1023);
    return row >= rows || row < -front->historyCount || col >= cols ? 0 : lineAt(front, row)[col];
}
void Vga::repaint() {
    for (int i = 0; i < cols * rows; i++) shown[i] = 0xFFFFFFFF;
    dirty = true;
}

static int glyphOf(uint32_t c) {
    if (c < 0x7F) return static_cast<int>(c - 0x20);
    int lo = 0, hi = GLYPHS - 1;
    while (lo <= hi) { int m = (lo + hi) / 2; if (FONT_CODES[m] == c) return m; if (FONT_CODES[m] < c) lo = m + 1; else hi = m - 1; }
    return -1;
}
// Lines and blocks are drawn to the edges of the cell so that they join up.
// Returns coverage, or -1 if the character is not one of them.
static int shape(uint32_t c, int px, int py, int w, int h) {
    if (c >= 0x2580 && c <= 0x2593) {
        if (c == 0x2580) return py < h / 2 ? 15 : 0;
        if (c <= 0x2588) return py >= h - static_cast<int>(c - 0x2580) * h / 8 ? 15 : 0;
        if (c <= 0x258F) return px < static_cast<int>(0x2590 - c) * w / 8 ? 15 : 0;
        if (c == 0x2590) return px >= w / 2 ? 15 : 0;
        return c == 0x2591 ? 4 : c == 0x2592 ? 8 : 12;
    }
    static const struct { uint16_t code; uint8_t arms; } LINES[] = { // up 1, down 2, left 4, right 8
        {0x2500, 12}, {0x2502, 3}, {0x250C, 10}, {0x2510, 6}, {0x2514, 9}, {0x2518, 5}, {0x251C, 11}, {0x2524, 7}, {0x252C, 14}, {0x2534, 13}, {0x253C, 15},
        {0x256D, 10}, {0x256E, 6}, {0x256F, 5}, {0x2570, 9}};
    for (auto& l : LINES) if (l.code == c) {
        int t = h / 16 ? h / 16 : 1, mx = (w - t) / 2, my = (h - t) / 2;
        bool inX = px >= mx && px < mx + t, inY = py >= my && py < my + t;
        bool on = (inX && ((l.arms & 1 && py < my + t) || (l.arms & 2 && py >= my))) || (inY && ((l.arms & 4 && px < mx + t) || (l.arms & 8 && px >= mx)));
        return on ? 15 : 0;
    }
    return -1;
}
void Vga::draw(int col, int row, uint32_t cell) {
    static uint32_t ramp[16], rampOf = 0xFFFFFFFF; // for both ways of drawing
    static bool rampPlain = false;
    if (rampOf != cell >> 16 || rampPlain != (canvas != nullptr)) {
        rampOf = cell >> 16;
        rampPlain = canvas != nullptr;
        uint32_t f = colour(cell >> 16 & 255), b = colour(static_cast<uint8_t>(cell >> 24));
        for (uint32_t i = 0; i < 16; i++) {
            uint32_t v = 0;
            for (int s = 0; s < 24; s += 8) v |= ((f >> s & 255) * i + (b >> s & 255) * (15 - i)) / 15 << s;
            ramp[i] = canvas ? v : device(v);
        }
    }
    uint32_t c = cell & 0xFFFF;
    int gw = cellW / scale, gh = cellH / scale, g = glyphOf(c);
    bool drawn = c >= 0x2500 && c < 0x25A0 && shape(c, 0, 0, gw, gh) >= 0;
    if (g < 0 && !drawn) g = glyphOf('?');
    const uint8_t* bits = g_glyphs + (drawn ? 0 : g) * gw * gh;
    for (int py = 0; py < gh; py++) {
        uint32_t line[12];
        for (int px = 0; px < gw; px++) line[px] = ramp[drawn ? shape(c, px, py, gw, gh) : bits[py * gw + px]];
        for (int s = 0; s < scale; s++) {
            if (canvas) {
                int y = originY + row * cellH + py * scale + s, x = originX + col * cellW;
                if (y >= clip.y && y < clip.y + clip.h) for (int k = 0; k < cellW; k++) if (x + k >= clip.x && x + k < clip.x + clip.w) canvas[static_cast<uint32_t>(y) * width + static_cast<uint32_t>(x + k)] = line[k / scale];
                continue;
            }
            volatile uint8_t* p = base + static_cast<uint32_t>(originY + row * cellH + py * scale + s) * pitch + static_cast<uint32_t>(originX + col * cellW) * bytes;
            if (bytes == 4) {
                volatile uint32_t* q = reinterpret_cast<volatile uint32_t*>(p);
                for (int px = 0; px < gw; px++) for (int k = 0; k < scale; k++) *q++ = line[px];
            } else for (int px = 0; px < gw; px++) for (int k = 0; k < scale; k++, p += 3) {
                p[0] = static_cast<uint8_t>(line[px]); p[1] = static_cast<uint8_t>(line[px] >> 8); p[2] = static_cast<uint8_t>(line[px] >> 16);
            }
        }
    }
}
void Vga::letter(int px, int py, uint32_t c, uint32_t rgb) {
    if (!canvas || !g_glyphs) return;
    const int gw = cellW / scale, gh = cellH / scale;
    int g = glyphOf(c);
    const bool drawn = c >= 0x2500 && c < 0x25A0 && shape(c, 0, 0, gw, gh) >= 0;
    if (g < 0 && !drawn) g = glyphOf('?');
    const uint8_t* bits = g_glyphs + (drawn ? 0 : g) * gw * gh;
    for (int y = 0; y < cellH; y++) {
        const int at = py + y;
        if (at < clip.y || at >= clip.y + clip.h) continue;
        uint32_t* line = canvas + static_cast<uint32_t>(at) * width;
        for (int x = 0; x < cellW; x++) {
            int v = drawn ? shape(c, x / scale, y / scale, gw, gh) : bits[y / scale * gw + x / scale];
            if (v && px + x >= clip.x && px + x < clip.x + clip.w) line[px + x] = mix(line[px + x], rgb, v * 17);
        }
    }
}
// What the front grid shows in a cell: with the selection and the cursor.
uint32_t Vga::cellNow(const uint32_t* line, int r, int c) const {
    const Grid* q = front;
    uint32_t v = line[c];
    if (q->marked) {
        int64_t from = q->markFrom < q->markTo ? q->markFrom : q->markTo, to = q->markFrom < q->markTo ? q->markTo : q->markFrom, at = (q->scrolled + r - q->viewBack) * 1024 + c;
        if (at >= from && at <= to) v = (v & 0xFFFF) | 15u << 16 | 24u << 24;
    }
    if (base && q->cursor && !q->viewBack && r == q->y && c == (q->x < cols ? q->x : cols - 1)) v = (v & 0xFFFF) | 7u << 24; // a light block, dark letter
    return v;
}
void Vga::text(const Rect& r) {
    if (!front || !front->live) return;
    if (!canvas) gpuWait();
    for (int j = 0; j < rows; j++) {
        int py = originY + j * cellH;
        if (py >= r.y + r.h || py + cellH <= r.y) continue;
        const uint32_t* line = lineAt(front, j - front->viewBack);
        for (int i = 0; i < cols; i++) {
            int px = originX + i * cellW;
            if (px >= r.x + r.w || px + cellW <= r.x) continue;
            uint32_t v = cellNow(line, j, i);
            draw(i, j, v);
            // Known to be on the glass only when all of it was drawn.
            if (px >= r.x && py >= r.y && px + cellW <= r.x + r.w && py + cellH <= r.y + r.h) shown[j * cols + i] = v;
        }
    }
}
void Vga::flush() {
    if (!dirty) return;
    dirty = false;
    gpuWait();
    const Grid* q = front;
    if (!q || !q->live) return;
    int cx = q->x < cols ? q->x : cols - 1, k = pointerScale(height);
    if (covered) { // one piece for all lines that changed
        int x0 = cols, x1 = -1, y0 = rows, y1 = -1;
        for (int r = 0; r < rows; r++) {
            const uint32_t* line = lineAt(q, r - q->viewBack);
            for (int c = 0; c < cols; c++) if (shown[r * cols + c] != cellNow(line, r, c)) { if (c < x0) x0 = c; if (c > x1) x1 = c; if (r < y0) y0 = r; y1 = r; }
        }
        if (x1 >= 0) covered({originX + x0 * cellW, originY + y0 * cellH, (x1 - x0 + 1) * cellW, (y1 - y0 + 1) * cellH});
        return;
    }
    for (int r = 0; r < rows; r++) {
        const uint32_t* line = lineAt(q, r - q->viewBack);
        uint32_t* old = shown + r * cols;
        for (int c = 0; c < cols; c++) {
            uint32_t v = cellNow(line, r, c);
            if (old[c] == v) continue;
            old[c] = v;
            if (base) {
                int px = originX + c * cellW, py = originY + r * cellH;
                if (pointerDrawn && px < pointerX + 12 * k && px + cellW > pointerX && py < pointerY + 19 * k && py + cellH > pointerY) lift();
                draw(c, r, v);
                continue;
            }
            reinterpret_cast<volatile uint16_t*>(0xB8000)[r * cols + c] =
                static_cast<uint16_t>(textCharacter(v & 0xFFFF) | (textColour(static_cast<uint8_t>(v >> 24)) & 7) << 12 | textColour(static_cast<uint8_t>(v >> 16)) << 8);
        }
    }
    drop();
    if (base) return;
    uint32_t at = q->cursor && !q->viewBack ? static_cast<uint32_t>(q->y * cols + cx) : 0xFFFF; // hardware cursor
    outb(0x3D4, 0x0A); outb(0x3D5, 0x0E);
    outb(0x3D4, 0x0B); outb(0x3D5, 0x0F);
    outb(0x3D4, 0x0F); outb(0x3D5, static_cast<uint8_t>(at));
    outb(0x3D4, 0x0E); outb(0x3D5, static_cast<uint8_t>(at >> 8));
}
