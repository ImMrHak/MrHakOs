#include <letters.hpp>
#include <heap.hpp>
#include <page.hpp>
#include <string.hpp>

// References: the OpenType specification, chapters cmap, glyf, loca, hmtx, CBLC, CBDT, GSUB.

bool g_lettersMissed = false;
struct File {
    const uint8_t* d; size_t n;
    uint32_t cmap, glyf, glyfLen, loca, locaLen, hmtx, hmtxLen, cblc, cbdt, cbdtLen, gsub;
    int em, wide, count;                // wide: how many have a width of their own
    bool longLoca;
    // Behind the end everything is zero.
    uint32_t at8(size_t p) const { return p < n ? d[p] : 0; }
    uint32_t at16(size_t p) const { return p + 2 <= n ? static_cast<uint32_t>(d[p] << 8 | d[p + 1]) : 0; }
    uint32_t at32(size_t p) const { return p + 4 <= n ? static_cast<uint32_t>(d[p]) << 24 | static_cast<uint32_t>(d[p + 1] << 16 | d[p + 2] << 8 | d[p + 3]) : 0; }
    int signed16(size_t p) const { return static_cast<int16_t>(at16(p)); }
};
static File g_file[LETTER_FONTS];

void lettersUse(int font, const uint8_t* d, size_t n) {
    File& f = g_file[font];
    memset(&f, 0, sizeof(f));
    if (!d || n < 1024 || n > 64u << 20) return;
    File k = {};
    k.d = d; k.n = n;
    const uint32_t tables = k.at16(4);
    uint32_t head = 0, hhea = 0, maxp = 0;
    for (uint32_t i = 0; i < tables && i < 64; i++) {
        const size_t e = 12 + i * 16;
        const uint32_t name = k.at32(e), at = k.at32(e + 8), len = k.at32(e + 12);
        if (at > n || len > n - at) continue;
        auto is = [&](const char* s) { return name == (static_cast<uint32_t>(s[0]) << 24 | static_cast<uint32_t>(s[1] << 16 | s[2] << 8 | s[3])); };
        if (is("cmap")) k.cmap = at; else if (is("glyf")) { k.glyf = at; k.glyfLen = len; } else if (is("loca")) { k.loca = at; k.locaLen = len; }
        else if (is("hmtx")) { k.hmtx = at; k.hmtxLen = len; } else if (is("head")) head = at; else if (is("hhea")) hhea = at; else if (is("maxp")) maxp = at;
        else if (is("CBLC")) k.cblc = at; else if (is("CBDT")) { k.cbdt = at; k.cbdtLen = len; } else if (is("GSUB")) k.gsub = at;
    }
    if (!head || !maxp || !k.cmap) return;
    k.em = static_cast<int>(k.at16(head + 18));
    k.longLoca = k.at16(head + 50) != 0;
    k.wide = hhea ? static_cast<int>(k.at16(hhea + 34)) : 0;
    k.count = static_cast<int>(k.at16(maxp + 4));
    if (k.em < 16 || k.em > 16384) return;
    // The table for all of Unicode, with 32 bits.
    uint32_t best = 0;
    for (uint32_t i = 0; i < k.at16(k.cmap + 2) && i < 32; i++) { const uint32_t at = k.cmap + k.at32(k.cmap + 4 + i * 8 + 4); if (k.at16(at) == 12) best = at; }
    if (!best) return;
    k.cmap = best;
    f = k;
}
static uint32_t glyphIn(const File& f, uint32_t c) { // 0: not there
    if (!f.d) return 0;
    uint32_t lo = 0, hi = f.at32(f.cmap + 12);
    if (hi > 100000) return 0;
    while (lo < hi) {
        const uint32_t m = (lo + hi) / 2, e = f.cmap + 16 + m * 12;
        if (c < f.at32(e)) hi = m;
        else if (c > f.at32(e + 4)) lo = m + 1;
        else { const uint32_t g = f.at32(e + 8) + c - f.at32(e); return g < static_cast<uint32_t>(f.count) ? g : 0; }
    }
    return 0;
}

// ---- Two halves of a flag: a rule of the font makes one picture of them ----
static uint32_t pairIn(const File& f, uint32_t a, uint32_t b) {
    if (!f.gsub || !a || !b) return 0;
    const uint32_t list = f.gsub + f.at16(f.gsub + 8);
    for (uint32_t i = 0; i < f.at16(list) && i < 256; i++) {
        const uint32_t look = list + f.at16(list + 2 + i * 2), kind = f.at16(look);
        for (uint32_t k = 0; k < f.at16(look + 4) && k < 256; k++) {
            uint32_t sub = look + f.at16(look + 6 + k * 2), what = kind;
            if (what == 7) { what = f.at16(sub + 2); sub += f.at32(sub + 4); }
            if (what != 4 || f.at16(sub) != 1) continue;
            const uint32_t cover = sub + f.at16(sub + 2), n = f.at16(cover + 2);
            int at = -1;
            if (f.at16(cover) == 1) { for (uint32_t q = 0; q < n; q++) if (f.at16(cover + 4 + q * 2) == a) { at = static_cast<int>(q); break; } }
            else for (uint32_t q = 0; q < n; q++) { const uint32_t r = cover + 4 + q * 6; if (a >= f.at16(r) && a <= f.at16(r + 2)) { at = static_cast<int>(f.at16(r + 4) + a - f.at16(r)); break; } }
            if (at < 0 || static_cast<uint32_t>(at) >= f.at16(sub + 4)) continue;
            const uint32_t set = sub + f.at16(sub + 6 + static_cast<uint32_t>(at) * 2);
            for (uint32_t q = 0; q < f.at16(set) && q < 4096; q++) { const uint32_t l = set + f.at16(set + 2 + q * 2); if (f.at16(l + 2) == 2 && f.at16(l + 4) == b) return f.at16(l); }
        }
    }
    return 0;
}
static uint32_t emojiOf(uint32_t c) {
    const File& f = g_file[LETTERS_EMOJI];
    if (!f.cblc || c < 0x203C) return 0;
    if (c >> 22) return glyphIn(f, c & 0x1FFFFF);
    if (c >> 21) { static uint32_t last = 0, was = 0; if (last != c) { last = c; was = pairIn(f, glyphIn(f, 0x1F1E6 + (c >> 5 & 31)), glyphIn(f, 0x1F1E6 + (c & 31))); } return was; }
    return glyphIn(f, c);
}

bool hasPicture(uint32_t c) { return emojiOf(c) != 0; }
static bool isEast(uint32_t c) { return (c >= 0x1100 && c < 0x1200) || (c >= 0x2E80 && c < 0xA4D0) || (c >= 0xAC00 && c < 0xD7B0) || (c >= 0xF900 && c < 0xFB00) || (c >= 0xFE30 && c < 0xFE50) || (c >= 0xFF00 && c < 0xFFF0) || (c >= 0x20000 && c < 0x30000); }
static bool isEmoji(uint32_t c) { return (c >= 0x1F300 && c < 0x1FB00) || isFlagHalf(c) || (c >> 21); }
int letterAdvance(uint32_t c) {
    if (emojiOf(c)) return 320;
    const File& f = g_file[LETTERS_EAST];
    if (const uint32_t g = f.glyf ? glyphIn(f, c) : 0) {
        const uint32_t at = static_cast<int>(g) < f.wide ? g : static_cast<uint32_t>(f.wide ? f.wide - 1 : 0);
        return static_cast<int>(f.at16(f.hmtx + at * 4)) * 256 / f.em;
    }
    if (c >> 21) return 320;
    if ((isEast(c) && !f.d) || (isEmoji(c) && !g_file[LETTERS_EMOJI].d)) g_lettersMissed = true;
    return -1;
}

// ---------------------------------------------------------------------------
// Outlines
// ---------------------------------------------------------------------------
static const int POINTS = 1024;
struct Tracer { LetterContour draw; void* to; int work; };
static bool outlineOf(const File& f, uint32_t g, int moveX, int moveY, Tracer& pen, int depth) {
    if (static_cast<int>(g) >= f.count || depth > 4 || ++pen.work > 64) return false;
    const uint32_t from = f.longLoca ? f.at32(f.loca + g * 4) : f.at16(f.loca + g * 2) * 2, end = f.longLoca ? f.at32(f.loca + g * 4 + 4) : f.at16(f.loca + g * 2 + 2) * 2;
    if (end <= from) return true;       // empty, like a blank
    if (end > f.glyfLen) return false;
    size_t p = f.glyf + from;
    const int contours = f.signed16(p);
    p += 10;
    if (contours < 0) { // made of others
        for (int part = 0; part < 16; part++) {
            const uint32_t flags = f.at16(p), other = f.at16(p + 2);
            int dx, dy;
            p += 4;
            if (flags & 1) { dx = f.signed16(p); dy = f.signed16(p + 2); p += 4; } else { dx = static_cast<int8_t>(f.at8(p)); dy = static_cast<int8_t>(f.at8(p + 1)); p += 2; }
            if (!(flags & 2)) dx = dy = 0;
            p += flags & 8 ? 2 : flags & 0x40 ? 4 : flags & 0x80 ? 8 : 0; // scaled ones are drawn as they are
            if (!outlineOf(f, other, moveX + dx, moveY + dy, pen, depth + 1)) return false;
            if (!(flags & 0x20)) break;
        }
        return true;
    }
    if (!contours || contours > 200) return !contours;
    const size_t ends = p;
    const int points = static_cast<int>(f.at16(ends + static_cast<size_t>(contours - 1) * 2)) + 1;
    if (points > POINTS) return false;
    p = ends + static_cast<size_t>(contours) * 2;
    p += 2 + f.at16(p);                 // instructions for small sizes: not needed
    static uint8_t flag[POINTS];
    static int xs[POINTS], ys[POINTS];
    static bool on[POINTS];
    for (int i = 0; i < points;) {
        const uint8_t v = static_cast<uint8_t>(f.at8(p++));
        int again = v & 8 ? static_cast<int>(f.at8(p++)) + 1 : 1;
        while (again-- && i < points) flag[i++] = v;
    }
    for (int axis = 0; axis < 2; axis++) {
        const int small = axis ? 4 : 2, same = axis ? 32 : 16;
        int v = 0;
        for (int i = 0; i < points; i++) {
            if (flag[i] & small) { const int by = static_cast<int>(f.at8(p++)); v += flag[i] & same ? by : -by; }
            else if (!(flag[i] & same)) { v += f.signed16(p); p += 2; }
            if (axis) ys[i] = (v + moveY) * 256 / f.em; else xs[i] = (v + moveX) * 256 / f.em;
            on[i] = flag[i] & 1;
        }
    }
    for (int i = 0, first = 0; i < contours; i++) {
        const int last = static_cast<int>(f.at16(ends + static_cast<size_t>(i) * 2));
        if (last < first || last >= points) return false;
        pen.draw(pen.to, last - first + 1, xs + first, ys + first, on + first);
        first = last + 1;
    }
    return true;
}
bool letterOutline(uint32_t c, LetterContour draw, void* to) {
    const File& f = g_file[LETTERS_EAST];
    const uint32_t g = f.glyf && f.loca ? glyphIn(f, c) : 0;
    Tracer pen = {draw, to, 0};
    return g && outlineOf(f, g, 0, 0, pen, 0);
}

// ---------------------------------------------------------------------------
// Pictures: each emoji is a PNG in the font
// ---------------------------------------------------------------------------
static const uint8_t* pngOf(const File& f, uint32_t g, uint32_t* len) {
    for (uint32_t s = 0; s < f.at32(f.cblc + 4) && s < 16; s++) {
        const uint32_t size = f.cblc + 8 + s * 48, array = f.cblc + f.at32(size), n = f.at32(size + 8);
        for (uint32_t i = 0; i < n && i < 4096; i++) {
            const uint32_t e = array + i * 8, first = f.at16(e), last = f.at16(e + 2);
            if (g < first || g > last) continue;
            const uint32_t h = array + f.at32(e + 4), how = f.at16(h), image = f.at16(h + 2), base = f.at32(h + 4), k = g - first;
            uint32_t at = 0;
            if (how == 1) at = f.at32(h + 8 + k * 4);
            else if (how == 3) at = f.at16(h + 8 + k * 2);
            else if (how == 2) at = k * f.at32(h + 8);
            else if (how == 4 || how == 5) {
                const uint32_t pairs = f.at32(h + (how == 4 ? 8 : 20));
                bool found = false;
                for (uint32_t q = 0; q < pairs && q < 65536 && !found; q++) if (f.at16(h + (how == 4 ? 12 + q * 4 : 24 + q * 2)) == g) { at = how == 4 ? f.at16(h + 14 + q * 4) : q * f.at32(h + 8); found = true; }
                if (!found) continue;
            } else continue;
            const uint64_t p = static_cast<uint64_t>(f.cbdt) + base + at + (image == 17 ? 5 : image == 18 ? 8 : 0);
            if ((image != 17 && image != 18 && image != 19) || p + 4 > f.n) return nullptr;
            *len = f.at32(p);
            return *len && *len <= f.n - p - 4 ? f.d + p + 4 : nullptr;
        }
    }
    return nullptr;
}
uint32_t* letterPicture(uint32_t c, int size) {
    const uint32_t g = emojiOf(c);
    uint32_t len = 0;
    const uint8_t* png = g && size > 0 && size < 1024 ? pngOf(g_file[LETTERS_EMOJI], g, &len) : nullptr;
    const char* problem = nullptr;
    Picture32* p = png ? decodeImage(png, len, &problem) : nullptr;
    if (!p) return nullptr;
    Picture32* small = p->w > 0 && p->h > 0 ? scaleImage(p, size, size) : nullptr;
    const bool clear = p->clear;
    freeImage(p);
    const size_t bytes = static_cast<size_t>(size) * static_cast<size_t>(size) * 4;
    uint32_t* out = small ? static_cast<uint32_t*>(kmallocAny(bytes)) : nullptr;
    if (out) { memcpy(out, small->px, bytes); if (!clear) for (size_t i = 0; i < bytes / 4; i++) out[i] |= 0xFF000000; }
    freeImage(small);
    return out;
}
