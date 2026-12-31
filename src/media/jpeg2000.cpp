#include <scans.hpp>
#include <heap.hpp>
#include <mq.hpp>
#include <string.hpp>

// JPEG 2000, as scanners and archives put it into PDF documents. The picture is split into
// tiles, each colour of a tile by a wavelet into rough and fine parts ("bands"), those into
// small blocks, and each block is stored bit by bit, the most important ones first.
// Reference: ITU-T T.800. Not here: packet headers apart from their data (PPM, PPT) and a
// change of the order in the middle (POC), which are very rare.

namespace {
int up(int64_t a, int64_t b) { return static_cast<int>(a >= 0 ? (a + b - 1) / b : -(-a / b)); } // a / b, rounded up
int upShift(int64_t a, int s) { return static_cast<int>((a + (int64_t{1} << s) - 1) >> s); }
template <class T> T* get(size_t n) { T* p = static_cast<T*>(kmallocAny(n * sizeof(T) + 1)); if (p) memset(static_cast<void*>(p), 0, n * sizeof(T)); return p; }

// A tree over the blocks of a precinct: each node says the smallest value below it.
struct Tree {
    struct Node { int value, low; int parent; bool known; };
    Node* node = nullptr;
    int w = 0;
    bool make(int wide, int high) {
        w = wide;
        size_t all = 0;
        for (int a = wide, b = high;; a = (a + 1) / 2, b = (b + 1) / 2) { all += static_cast<size_t>(a) * static_cast<size_t>(b); if (a <= 1 && b <= 1) break; }
        node = get<Node>(all);
        if (!node) return false;
        int at = 0;
        for (int a = wide, b = high;; a = (a + 1) / 2, b = (b + 1) / 2) {
            const int next = at + a * b, across = (a + 1) / 2;
            for (int y = 0; y < b; y++) for (int x = 0; x < a; x++) node[at + y * a + x].parent = a <= 1 && b <= 1 ? -1 : next + y / 2 * across + x / 2;
            if (a <= 1 && b <= 1) break;
            at = next;
        }
        return true;
    }
    template <class Bit> bool below(int leaf, int limit, Bit bit) { // is its value smaller than limit?
        int way[32], n = 0;
        for (int k = leaf; k >= 0 && n < 32; k = node[k].parent) way[n++] = k;
        int low = 0;
        while (n--) {
            Node& k = node[way[n]];
            if (k.low < low) k.low = low;
            while (!k.known && k.low < limit) if (bit()) { k.known = true; k.value = k.low; } else k.low++;
            low = k.low;
        }
        return node[leaf].known && node[leaf].value < limit;
    }
};
struct Piece { int passes, most; uint32_t len; };      // of a block: coded without a break
struct Block { int x0, y0, x1, y1; bool there; int zeros, passes, lengthBits, pieces, room; Piece* piece; uint8_t* data; uint32_t len, cap; };
struct Precinct { int wide, high; Block* block; Tree in, zero; };
struct Band { int x0, y0, x1, y1, kind, bits; float step; Precinct* precinct; }; // kind: 0 LL, 1 HL, 2 LH, 3 HH
struct Level { int x0, y0, x1, y1, pw, ph, ppx, ppy, bands; Band band[3]; };
struct Style { int levels, cbw, cbh, how; bool whole; uint8_t size[33]; int quant, guard; int eps[97], mant[97]; };
struct Color { int bits, dx, dy; bool sign; Style s; };
struct Part { const uint8_t* d; size_t n; int tile; Part* next; };

struct Decoder {
    int x0, y0, x1, y1, tw, th, tx0, ty0, colors = 0, order = 0, layers = 1;
    bool mix = false, sop = false, eph = false;
    Color* color = nullptr;
    int** plane = nullptr;              // for each colour what came out
    int64_t room = 700000000;           // bytes that it may take
    bool failed = false;

    // ---- What the marks say ----
    struct Reader { const uint8_t *p, *end;
        uint32_t u8() { return p < end ? *p++ : 0; }
        uint32_t u16() { const uint32_t a = u8(); return a << 8 | u8(); }
        uint32_t u32() { const uint32_t a = u16(); return a << 16 | u16(); }
        size_t left() const { return static_cast<size_t>(end - p); }
    };
    bool size(Reader r) {
        r.u16();
        x1 = static_cast<int>(r.u32()); y1 = static_cast<int>(r.u32()); x0 = static_cast<int>(r.u32()); y0 = static_cast<int>(r.u32());
        const uint32_t a = r.u32(), b = r.u32();
        tx0 = static_cast<int>(r.u32()); ty0 = static_cast<int>(r.u32());
        colors = static_cast<int>(r.u16());
        if (x0 < 0 || y0 < 0 || x1 <= x0 || y1 <= y0 || x1 > 1 << 28 || y1 > 1 << 28 || !a || !b || tx0 < 0 || ty0 < 0 || tx0 > x0 || ty0 > y0 || colors < 1 || colors > 32 || r.left() < static_cast<size_t>(colors) * 3) return false;
        tw = a > 1u << 29 ? 1 << 29 : static_cast<int>(a); th = b > 1u << 29 ? 1 << 29 : static_cast<int>(b);
        if (static_cast<int64_t>(tx0) + tw <= x0 || static_cast<int64_t>(ty0) + th <= y0 || static_cast<int64_t>(x1 - x0) * (y1 - y0) > 120000000) return false;
        color = get<Color>(static_cast<size_t>(colors));
        plane = get<int*>(static_cast<size_t>(colors));
        if (!color || !plane) return false;
        for (int i = 0; i < colors; i++) {
            const uint32_t v = r.u8();
            color[i].sign = v & 128; color[i].bits = static_cast<int>(v & 127) + 1;
            color[i].dx = static_cast<int>(r.u8()); color[i].dy = static_cast<int>(r.u8());
            if (!color[i].dx || !color[i].dy || color[i].bits > 24) return false;
        }
        return true;
    }
    static bool style(Reader& r, Style& s, bool own) {
        s.levels = static_cast<int>(r.u8()); s.cbw = static_cast<int>(r.u8() & 15) + 2; s.cbh = static_cast<int>(r.u8() & 15) + 2;
        s.how = static_cast<int>(r.u8()); s.whole = r.u8() == 1;
        if (s.levels > 32 || s.cbw > 10 || s.cbh > 10 || s.cbw + s.cbh > 12) return false;
        for (int i = 0; i <= s.levels; i++) s.size[i] = static_cast<uint8_t>(own ? r.u8() : 0xFF);
        return true;
    }
    static void quant(Reader& r, Style& s) {
        const uint32_t v = r.u8();
        s.quant = static_cast<int>(v & 31); s.guard = static_cast<int>(v >> 5);
        for (int i = 0; i < 97 && r.left(); i++) {
            if (!s.quant) { s.eps[i] = static_cast<int>(r.u8() >> 3); s.mant[i] = 0; }
            else { const uint32_t k = r.u16(); s.eps[i] = static_cast<int>(k >> 11); s.mant[i] = static_cast<int>(k & 2047); }
            if (s.quant == 1) { for (int k = 1; k < 97; k++) { s.eps[k] = s.eps[0] - (k - 1) / 3; s.mant[k] = s.mant[0]; if (s.eps[k] < 0) s.eps[k] = 0; } break; }
        }
    }
    bool mark(uint32_t what, Reader r, uint32_t* ownStyle, uint32_t* ownQuant) { // the last two: which colours have one of their own
        const auto which = [&]() { return static_cast<int>(colors < 257 ? r.u8() : r.u16()); };
        if (what == 0xFF52) { // COD
            const uint32_t f = r.u8();
            sop = f & 2; eph = f & 4;
            order = static_cast<int>(r.u8()); layers = static_cast<int>(r.u16()); mix = r.u8() != 0;
            Style s = {};
            if (!style(r, s, f & 1) || !layers) return false;
            for (int i = 0; i < colors; i++) if (!(*ownStyle >> i & 1)) { Style& t = color[i].s; t.levels = s.levels; t.cbw = s.cbw; t.cbh = s.cbh; t.how = s.how; t.whole = s.whole; memcpy(t.size, s.size, 33); }
        } else if (what == 0xFF53) { // COC
            const int i = which();
            if (i >= colors) return true;
            const uint32_t f = r.u8();
            *ownStyle |= 1u << i;
            if (!style(r, color[i].s, f & 1)) return false;
        } else if (what == 0xFF5C) { Style s = {}; quant(r, s); for (int i = 0; i < colors; i++) if (!(*ownQuant >> i & 1)) { Style& t = color[i].s; t.quant = s.quant; t.guard = s.guard; memcpy(t.eps, s.eps, sizeof(s.eps)); memcpy(t.mant, s.mant, sizeof(s.mant)); } }
        else if (what == 0xFF5D) { const int i = which(); if (i < colors) { *ownQuant |= 1u << i; quant(r, color[i].s); } }
        else if (what == 0xFF60 || what == 0xFF61 || what == 0xFF5F) return false;
        return true;
    }

    // ---- One tile: where everything is ----
    struct TilePart { int x0, y0, x1, y1; Level* level; };
    template <class T> T* take(size_t n) { room -= static_cast<int64_t>(n * sizeof(T)); if (room < 0) return nullptr; return get<T>(n); }
    bool plan(TilePart& t, const Color& c) {
        const Style& s = c.s;
        t.level = take<Level>(static_cast<size_t>(s.levels) + 1);
        if (!t.level) return false;
        for (int r = 0; r <= s.levels; r++) {
            Level& l = t.level[r];
            const int down = s.levels - r;
            l.x0 = upShift(t.x0, down); l.y0 = upShift(t.y0, down); l.x1 = upShift(t.x1, down); l.y1 = upShift(t.y1, down);
            l.ppx = s.size[r] & 15; l.ppy = s.size[r] >> 4;
            if (r && (!l.ppx || !l.ppy)) return false;
            l.pw = l.x1 > l.x0 ? upShift(l.x1, l.ppx) - (l.x0 >> l.ppx) : 0; l.ph = l.y1 > l.y0 ? upShift(l.y1, l.ppy) - (l.y0 >> l.ppy) : 0;
            l.bands = r ? 3 : 1;
            const size_t all = static_cast<size_t>(l.pw) * static_cast<size_t>(l.ph);
            if (all > 4000000) return false;
            for (int b = 0; b < l.bands; b++) {
                Band& k = l.band[b];
                k.kind = r ? b + 1 : 0;
                const int nb = r ? down + 1 : down;
                const int64_t ox = k.kind & 1 ? int64_t{1} << (nb - 1) : 0, oy = k.kind & 2 ? int64_t{1} << (nb - 1) : 0;
                k.x0 = upShift(t.x0 - ox, nb); k.x1 = upShift(t.x1 - ox, nb); k.y0 = upShift(t.y0 - oy, nb); k.y1 = upShift(t.y1 - oy, nb);
                const int at = r ? 3 * (r - 1) + b + 1 : 0, gain = k.kind == 0 ? 0 : k.kind == 3 ? 2 : 1;
                k.bits = s.guard + s.eps[at] - 1;
                if (k.bits > 37) return false;
                k.step = 1;
                if (s.quant) { const int e = c.bits + gain - s.eps[at]; k.step = 1.0f + static_cast<float>(s.mant[at]) / 2048.0f; for (int i = 0; i < e; i++) k.step *= 2; for (int i = 0; i > e; i--) k.step /= 2; }
                k.precinct = take<Precinct>(all);
                if (!k.precinct) return false;
                const int less = r ? 1 : 0, px = l.ppx - less, py = l.ppy - less, cw = s.cbw < px ? s.cbw : px, ch = s.cbh < py ? s.cbh : py;
                for (size_t i = 0; i < all; i++) {
                    Precinct& p = k.precinct[i];
                    const int64_t gx = (static_cast<int64_t>(l.x0 >> l.ppx) + static_cast<int64_t>(i % static_cast<size_t>(l.pw))) << px, gy = (static_cast<int64_t>(l.y0 >> l.ppy) + static_cast<int64_t>(i / static_cast<size_t>(l.pw))) << py;
                    const int ax = static_cast<int>(gx > k.x0 ? gx : k.x0), ay = static_cast<int>(gy > k.y0 ? gy : k.y0);
                    const int bx = static_cast<int>(gx + (int64_t{1} << px) < k.x1 ? gx + (int64_t{1} << px) : k.x1), by = static_cast<int>(gy + (int64_t{1} << py) < k.y1 ? gy + (int64_t{1} << py) : k.y1);
                    if (ax >= bx || ay >= by) continue;
                    const int cx = ax >> cw, cy = ay >> ch;
                    p.wide = upShift(bx, cw) - cx; p.high = upShift(by, ch) - cy;
                    const size_t n = static_cast<size_t>(p.wide) * static_cast<size_t>(p.high);
                    p.block = take<Block>(n);
                    room -= static_cast<int64_t>(n) * 48;
                    if (!p.block || room < 0 || !p.in.make(p.wide, p.high) || !p.zero.make(p.wide, p.high)) return false;
                    for (size_t q = 0; q < n; q++) {
                        Block& o = p.block[q];
                        const int64_t u = (static_cast<int64_t>(cx) + static_cast<int64_t>(q % static_cast<size_t>(p.wide))) << cw, v = (static_cast<int64_t>(cy) + static_cast<int64_t>(q / static_cast<size_t>(p.wide))) << ch;
                        o.x0 = static_cast<int>(u > ax ? u : ax); o.y0 = static_cast<int>(v > ay ? v : ay);
                        o.x1 = static_cast<int>(u + (1 << cw) < bx ? u + (1 << cw) : bx); o.y1 = static_cast<int>(v + (1 << ch) < by ? v + (1 << ch) : by);
                        o.lengthBits = 3;
                    }
                }
            }
        }
        return true;
    }
    static void drop(TilePart& t, const Style& s) {
        if (!t.level) return;
        for (int r = 0; r <= s.levels; r++) for (int b = 0; b < t.level[r].bands; b++) {
            Precinct* p = t.level[r].band[b].precinct;
            for (size_t i = 0; p && i < static_cast<size_t>(t.level[r].pw) * static_cast<size_t>(t.level[r].ph); i++) {
                for (int q = 0; p[i].block && q < p[i].wide * p[i].high; q++) { kfree(p[i].block[q].piece); kfree(p[i].block[q].data); }
                kfree(p[i].block); kfree(p[i].in.node); kfree(p[i].zero.node);
            }
            kfree(p);
        }
        kfree(t.level);
    }

    // ---- Packets: for one layer, size, colour and place, which blocks go on and how far ----
    const uint8_t *at, *stop;
    bool addTo(Block& k, const uint8_t* d, uint32_t n) {
        if (k.len + n > k.cap) {
            const uint32_t cap = (k.len + n) * 3 / 2 + 16;
            room -= cap;
            uint8_t* p = room < 0 ? nullptr : static_cast<uint8_t*>(kmallocAny(cap));
            if (!p) return false;
            if (k.len) memcpy(p, k.data, k.len);
            kfree(k.data);
            k.data = p; k.cap = cap;
        }
        memcpy(k.data + k.len, d, n);
        k.len += n;
        return true;
    }
    static int mostPasses(const Block& k, int how) { // of the piece that begins now
        if (how & 4) return 1;
        if (!(how & 1)) return 1000;
        return !k.pieces ? 10 : k.pieces & 1 ? 2 : 1;
    }
    bool packet(Level& l, int place, int layer, int how) {
        if (at >= stop) return false;
        if (stop - at >= 6 && at[0] == 0xFF && at[1] == 0x91) at += 6;
        int left = 0;
        uint32_t byte = 0;
        auto bit = [&]() -> int {
            if (!left) { left = byte == 0xFF ? 7 : 8; byte = at < stop ? *at++ : 0; }
            return static_cast<int>(byte >> --left & 1);
        };
        auto bits = [&](int n) { uint32_t v = 0; while (n--) v = v << 1 | static_cast<uint32_t>(bit()); return v; };
        struct Go { Block* k; int piece; uint32_t n; };
        static Go* go = nullptr;            // of this packet, kept for the next one
        static size_t goRoom = 0;
        size_t many = 0;
        const bool any = bit();
        for (int b = 0; any && b < l.bands; b++) {
            Precinct& p = l.band[b].precinct[place];
            for (int q = 0; p.block && q < p.wide * p.high; q++) {
                Block& k = p.block[q];
                if (k.there ? !bit() : !p.in.below(q, layer + 1, bit)) continue;
                if (!k.there) { k.there = true; int z = 1; while (z < 80 && !p.zero.below(q, z, bit)) z++; k.zeros = z - 1; }
                int passes = 1;
                if (bit()) { passes = 2; if (bit()) { passes = 3 + static_cast<int>(bits(2)); if (passes == 6) { passes = 6 + static_cast<int>(bits(5)); if (passes == 37) passes = 37 + static_cast<int>(bits(7)); } } }
                while (bit()) if (++k.lengthBits > 32) return false;
                while (passes > 0) {
                    if (!k.pieces || k.piece[k.pieces - 1].passes >= k.piece[k.pieces - 1].most) {
                        if (k.pieces == k.room) { const int n = k.room ? k.room * 2 : 1; Piece* t = get<Piece>(static_cast<size_t>(n)); if (!t) return false; if (k.pieces) memcpy(t, k.piece, sizeof(Piece) * static_cast<size_t>(k.pieces)); kfree(k.piece); k.piece = t; k.room = n; }
                        k.piece[k.pieces] = {0, mostPasses(k, how), 0};
                        k.pieces++;
                    }
                    Piece& s = k.piece[k.pieces - 1];
                    const int now = passes < s.most - s.passes ? passes : s.most - s.passes;
                    int more = 0;
                    while (now >> (more + 1)) more++;
                    if (k.lengthBits + more > 32) return false;
                    const uint32_t n = bits(k.lengthBits + more);
                    if (many == goRoom) { const size_t r = goRoom ? goRoom * 2 : 256; Go* t = get<Go>(r); if (!t) return false; if (many) memcpy(t, go, many * sizeof(Go)); kfree(go); go = t; goRoom = r; }
                    go[many++] = {&k, k.pieces - 1, n};
                    s.passes += now;
                    passes -= now;
                }
            }
        }
        if (byte == 0xFF && at < stop) at++;    // a stuffed bit in the next one
        if (stop - at >= 2 && at[0] == 0xFF && at[1] == 0x92) at += 2;
        for (size_t i = 0; i < many; i++) {
            const uint32_t have = static_cast<uint32_t>(stop - at), n = go[i].n < have ? go[i].n : have;
            // pieces of one block follow each other, so its data stays in order
            if (!addTo(*go[i].k, at, n)) return false;
            go[i].k->piece[go[i].piece].len += n;
            at += n;
            if (n < go[i].n) return false;
        }
        return true;
    }
    // In the order that the file has chosen.
    void packets(TilePart* t, int px0, int py0, int px1, int py1) {
        int most = 0;
        for (int i = 0; i < colors; i++) if (color[i].s.levels > most) most = color[i].s.levels;
        auto all = [&](int l, int r, int c) { // every place
            if (r > color[c].s.levels) return true;
            Level& v = t[c].level[r];
            for (int k = 0; k < v.pw * v.ph; k++) if (!packet(v, k, l, color[c].s.how)) return false;
            return true;
        };
        if (order == 0) { for (int l = 0; l < layers; l++) for (int r = 0; r <= most; r++) for (int c = 0; c < colors; c++) if (!all(l, r, c)) return; return; }
        if (order == 1) { for (int r = 0; r <= most; r++) for (int l = 0; l < layers; l++) for (int c = 0; c < colors; c++) if (!all(l, r, c)) return; return; }
        // By place: from the top left, each precinct where it begins.
        auto one = [&](int64_t x, int64_t y, int r, int c) {
            const Color& k = color[c];
            if (r > k.s.levels) return true;
            Level& v = t[c].level[r];
            const int down = k.s.levels - r;
            if (!v.pw || !v.ph) return true;
            const int64_t sx = static_cast<int64_t>(k.dx) << down, sy = static_cast<int64_t>(k.dy) << down;
            if (!(y % (sy << v.ppy) == 0 || (y == py0 && (static_cast<int64_t>(v.y0) << down) % (int64_t{1} << (v.ppy + down))))) return true;
            if (!(x % (sx << v.ppx) == 0 || (x == px0 && (static_cast<int64_t>(v.x0) << down) % (int64_t{1} << (v.ppx + down))))) return true;
            const int i = (up(x, sx) >> v.ppx) - (v.x0 >> v.ppx), j = (up(y, sy) >> v.ppy) - (v.y0 >> v.ppy);
            if (i < 0 || j < 0 || i >= v.pw || j >= v.ph) return true;
            for (int l = 0; l < layers; l++) if (!packet(v, j * v.pw + i, l, k.s.how)) return false;
            return true;
        };
        auto step = [&](int c0, int c1, bool across) {
            int64_t s = int64_t{1} << 40;
            for (int c = c0; c < c1; c++) for (int r = 0; r <= color[c].s.levels; r++) { const Level& v = t[c].level[r]; const int64_t k = static_cast<int64_t>(across ? color[c].dx : color[c].dy) << ((across ? v.ppx : v.ppy) + color[c].s.levels - r); if (k < s) s = k; }
            return s;
        };
        auto places = [&](int c0, int c1, auto f) {
            const int64_t sx = step(c0, c1, true), sy = step(c0, c1, false);
            for (int64_t y = py0; y < py1; y = (y / sy + 1) * sy) for (int64_t x = px0; x < px1; x = (x / sx + 1) * sx) if (!f(x, y)) return false;
            return true;
        };
        if (order == 2) { for (int r = 0; r <= most; r++) if (!places(0, colors, [&](int64_t x, int64_t y) { for (int c = 0; c < colors; c++) if (!one(x, y, r, c)) return false; return true; })) return; }
        else if (order == 3) places(0, colors, [&](int64_t x, int64_t y) { for (int c = 0; c < colors; c++) for (int r = 0; r <= most; r++) if (!one(x, y, r, c)) return false; return true; });
        else for (int c = 0; c < colors; c++) if (!places(c, c + 1, [&](int64_t x, int64_t y) { for (int r = 0; r <= most; r++) if (!one(x, y, r, c)) return false; return true; })) return;
    }

    // ---- A block: its bits, plane by plane ----
    enum { SEEN = 1, NOW = 2, AGAIN = 4, MINUS = 8 };
    static const int EDGE = 1026;
    int32_t* value = nullptr;               // of the block
    uint8_t* flag = nullptr;                // with a rim of one
    bool block(const Block& k, const Band& band, int how) {
        const int w = k.x1 - k.x0, h = k.y1 - k.y0, line = w + 2;
        memset(value, 0, static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
        memset(flag, 0, static_cast<size_t>(line) * static_cast<size_t>(h + 2));
        int plane = band.bits - 1 - k.zeros, kind = 2;
        if (plane < 0 || plane > 30) return false;
        uint8_t c[19];
        auto fresh = [&]() { memset(c, 0, sizeof(c)); c[0] = 4 << 1; c[17] = 3 << 1; c[18] = 46 << 1; };
        fresh();
        MqDecoder m = {};
        const uint8_t *raw = nullptr, *rawEnd = nullptr;
        uint32_t rawByte = 0;
        int rawLeft = 0;
        auto rawBit = [&]() { if (!rawLeft) { rawLeft = rawByte == 0xFF ? 7 : 8; rawByte = raw < rawEnd ? *raw++ : 0xFF; } return static_cast<int>(rawByte >> --rawLeft & 1); };
        const bool causal = how & 8;
        auto look = [&](int x, int y) { // the context from the eight around it
            const uint8_t* f = flag + (y + 1) * line + x + 1;
            const bool cut = causal && (y & 3) == 3;
            int across = (f[-1] & 1) + (f[1] & 1), down = (f[-line] & 1) + (cut ? 0 : f[line] & 1);
            const int slant = (f[-line - 1] & 1) + (f[-line + 1] & 1) + (cut ? 0 : (f[line - 1] & 1) + (f[line + 1] & 1));
            if (band.kind == 3) { const int s = across + down; return slant >= 3 ? 8 : slant == 2 ? (s ? 7 : 6) : slant == 1 ? (s >= 2 ? 5 : s ? 4 : 3) : s >= 2 ? 2 : s; }
            if (band.kind == 1) { const int t = across; across = down; down = t; }
            return across == 2 ? 8 : across == 1 ? (down ? 7 : slant ? 6 : 5) : down == 2 ? 4 : down == 1 ? 3 : slant >= 2 ? 2 : slant;
        };
        auto sign = [&](int x, int y, bool plain) {
            uint8_t* f = flag + (y + 1) * line + x + 1;
            int minus;
            if (plain) minus = rawBit();
            else {
                auto of = [](uint8_t v) { return v & SEEN ? v & MINUS ? -1 : 1 : 0; };
                int a = of(f[-1]) + of(f[1]), b = of(f[-line]) + (causal && (y & 3) == 3 ? 0 : of(f[line]));
                a = a > 1 ? 1 : a < -1 ? -1 : a; b = b > 1 ? 1 : b < -1 ? -1 : b;
                const bool turn = a < 0 || (!a && b < 0);
                if (turn) { a = -a; b = -b; }
                minus = m.bit(c[a ? 12 + b : 9 + b]) ^ (turn ? 1 : 0);
            }
            *f = static_cast<uint8_t>(*f | SEEN | (minus ? MINUS : 0));
            value[y * w + x] = 1 << plane;
        };
        static const uint8_t NOTHING[1] = {0xFF};
        const uint8_t* d = k.data ? k.data : NOTHING;
        for (int i = 0; i < k.pieces; i++) {
            const Piece& s = k.piece[i];
            const bool plain = how & 1 && (how & 4 ? i >= 10 && kind != 2 : i & 1);
            if (plain) { raw = d; rawEnd = d + s.len; rawLeft = 0; rawByte = 0; } else m.start(d, s.len);
            d += s.len;
            for (int pass = 0; pass < s.passes; pass++) {
                if (plane < 0) return true;
                for (int top = 0; top < h; top += 4) for (int x = 0; x < w; x++) {
                    const int end = top + 4 < h ? top + 4 : h;
                    int y = top;
                    if (kind == 2 && end - top == 4) { // four at once, if nothing is near
                        bool quiet = true;
                        for (int j = top; j < end && quiet; j++) quiet = !(flag[(j + 1) * line + x + 1] & (SEEN | NOW)) && !look(x, j);
                        if (quiet) {
                            if (!m.bit(c[17])) continue;
                            y = top + (m.bit(c[18]) << 1);
                            y += m.bit(c[18]);
                            sign(x, y, false);
                            y++;
                        }
                    }
                    for (; y < end; y++) {
                        uint8_t& f = flag[(y + 1) * line + x + 1];
                        if (kind == 0) { // what has a neighbour
                            if (f & SEEN) continue;
                            const int t = look(x, y);
                            if (!t) continue;
                            f |= NOW;
                            if (plain ? rawBit() : m.bit(c[t])) sign(x, y, plain);
                        } else if (kind == 1) { // one more bit of what is there
                            if (!(f & SEEN) || f & NOW) continue;
                            const int v = plain ? rawBit() : m.bit(c[f & AGAIN ? 16 : look(x, y) ? 15 : 14]);
                            f |= AGAIN;
                            value[y * w + x] |= v << plane;
                        } else if (!(f & (SEEN | NOW)) && m.bit(c[look(x, y)])) sign(x, y, false);
                    }
                }
                if (kind == 2) {
                    if (how & 32) for (int q = 0; q < 4; q++) m.bit(c[18]);
                    for (int q = 0; q < line * (h + 2); q++) flag[q] = static_cast<uint8_t>(flag[q] & ~NOW);
                    plane--;
                }
                kind = (kind + 1) % 3;
                if (how & 2) fresh();
            }
        }
        // Bits that never came: the middle of what they could be.
        const int rest = kind == 0 ? plane + 1 : plane; // the lowest plane that is there everywhere, or in part
        half = rest > 0 ? 1 << (rest - 1) : 0;
        return true;
    }
    int half = 0;

    // ---- The wavelet backwards ----
    template <class T> static void wave(T* a, int from, int n, bool whole) { // a[-4 .. n + 4) can be written
        if (n == 1) { if (from & 1 && whole) a[0] = a[0] / 2; return; }
        for (int i = 1; i <= 4; i++) { // mirrored at both ends
            const int span = 2 * (n - 1), l = i % span, r = (n - 1 + i) % span;
            a[-i] = a[l < n ? l : span - l];
            a[n - 1 + i] = a[r < n ? r : span - r];
        }
        const int odd = from & 1;           // the first one is a fine one
        auto lift = [&](int start, auto f) { for (int i = start; i < n + 4 && i < n - start; i += 2) f(i); };
        if constexpr (sizeof(T) == 4 && static_cast<T>(0.5f) == 0) {
            for (int i = odd ? -1 : 0; i < n + 1; i += 2) a[i] -= (a[i - 1] + a[i + 1] + 2) >> 2;
            for (int i = odd ? 0 : 1; i < n; i += 2) a[i] += (a[i - 1] + a[i + 1]) >> 1;
        } else {
            const float K = 1.230174105f;
            for (int i = -4; i < n + 4; i++) a[i] *= ((i + from) & 1) ? 1 / K : K;
            for (int i = odd ? -3 : -2; i < n + 3; i += 2) a[i] -= 0.443506852f * (a[i - 1] + a[i + 1]);
            for (int i = odd ? -2 : -1; i < n + 2; i += 2) a[i] -= 0.882911076f * (a[i - 1] + a[i + 1]);
            for (int i = odd ? -1 : 0; i < n + 1; i += 2) a[i] += 0.052980119f * (a[i - 1] + a[i + 1]);
            for (int i = odd ? 0 : 1; i < n; i += 2) a[i] += 1.586134342f * (a[i - 1] + a[i + 1]);
        }
        (void)lift;
    }
    // a holds the bands of each level side by side, rough ones first, `wide` dots a line.
    template <class T> bool waves(T* a, const TilePart& t, const Style& s, int wide) {
        const int most = (t.x1 - t.x0 > t.y1 - t.y0 ? t.x1 - t.x0 : t.y1 - t.y0) + 16;
        T* line = static_cast<T*>(kmallocAny(static_cast<size_t>(most) * sizeof(T) * 9));
        if (!line) return false;
        for (int r = 1; r <= s.levels; r++) {
            const Level &l = t.level[r], &b = t.level[r - 1];
            const int w = l.x1 - l.x0, h = l.y1 - l.y0, lw = b.x1 - b.x0, lh = b.y1 - b.y0;
            if (w <= 0 || h <= 0) continue;
            for (int y = 0; y < h; y++) {
                T *row = a + static_cast<size_t>(y) * static_cast<size_t>(wide), *q = line + 8;
                for (int i = 0; i < lw; i++) q[2 * i + (l.x0 & 1)] = row[i];
                for (int i = 0; i < w - lw; i++) q[2 * i + 1 - (l.x0 & 1)] = row[lw + i];
                wave(q, l.x0, w, s.whole);
                memcpy(row, q, static_cast<size_t>(w) * sizeof(T));
            }
            for (int x = 0; x < w; x += 8) { // eight columns at a time, as lines of memory hold them together
                const int n = w - x < 8 ? w - x : 8;
                for (int k = 0; k < n; k++) {
                    T* q = line + static_cast<size_t>(k) * static_cast<size_t>(most) + 8;
                    const T* p = a + x + k;
                    for (int i = 0; i < lh; i++) q[2 * i + (l.y0 & 1)] = p[static_cast<size_t>(i) * static_cast<size_t>(wide)];
                    for (int i = 0; i < h - lh; i++) q[2 * i + 1 - (l.y0 & 1)] = p[static_cast<size_t>(lh + i) * static_cast<size_t>(wide)];
                    wave(q, l.y0, h, s.whole);
                }
                for (int i = 0; i < h; i++) for (int k = 0; k < n; k++) a[static_cast<size_t>(i) * static_cast<size_t>(wide) + static_cast<size_t>(x + k)] = line[static_cast<size_t>(k) * static_cast<size_t>(most) + 8 + static_cast<size_t>(i)];
            }
        }
        kfree(line);
        return true;
    }
    bool tile(int index, const uint8_t* d, size_t n) {
        const int across = up(x1 - tx0, tw);
        const int64_t p = index % across, q = index / across;
        const int64_t ax = tx0 + p * tw, ay = ty0 + q * th;
        const int bx0 = static_cast<int>(ax > x0 ? ax : x0), by0 = static_cast<int>(ay > y0 ? ay : y0), bx1 = static_cast<int>(ax + tw < x1 ? ax + tw : x1), by1 = static_cast<int>(ay + th < y1 ? ay + th : y1);
        if (bx0 >= bx1 || by0 >= by1) return false;
        const int64_t before = room;
        TilePart* t = get<TilePart>(static_cast<size_t>(colors));
        int32_t** a = get<int32_t*>(static_cast<size_t>(colors));  // whole numbers, or the bits of floats
        bool ok = t && a;
        for (int c = 0; ok && c < colors; c++) {
            t[c].x0 = up(bx0, color[c].dx); t[c].x1 = up(bx1, color[c].dx); t[c].y0 = up(by0, color[c].dy); t[c].y1 = up(by1, color[c].dy);
            ok = plan(t[c], color[c]);
        }
        if (ok) { at = d; stop = d + n; packets(t, bx0, by0, bx1, by1); }
        for (int c = 0; ok && c < colors; c++) {
            const Style& s = color[c].s;
            const int w = t[c].x1 - t[c].x0, h = t[c].y1 - t[c].y0;
            if (w <= 0 || h <= 0) continue;
            a[c] = take<int32_t>(static_cast<size_t>(w) * static_cast<size_t>(h));
            if (!a[c]) { ok = false; break; }
            for (int r = 0; r <= s.levels; r++) {
                const Level& l = t[c].level[r];
                for (int b = 0; b < l.bands; b++) {
                    const Band& k = l.band[b];
                    const int ox = k.kind & 1 ? t[c].level[r - 1].x1 - t[c].level[r - 1].x0 : 0, oy = k.kind & 2 ? t[c].level[r - 1].y1 - t[c].level[r - 1].y0 : 0;
                    for (int i = 0; i < l.pw * l.ph; i++) for (int e = 0; k.precinct[i].block && e < k.precinct[i].wide * k.precinct[i].high; e++) {
                        const Block& o = k.precinct[i].block[e];
                        half = 0;
                        if (!o.pieces || !block(o, k, s.how)) continue;
                        const int bw = o.x1 - o.x0;
                        for (int y = o.y0; y < o.y1; y++) {
                            int32_t* to = a[c] + static_cast<size_t>(y - k.y0 + oy) * static_cast<size_t>(w) + (o.x0 - k.x0 + ox);
                            const int32_t* v = value + static_cast<size_t>(y - o.y0) * static_cast<size_t>(bw);
                            const uint8_t* f = flag + static_cast<size_t>(y - o.y0 + 1) * static_cast<size_t>(bw + 2) + 1;
                            for (int x = 0; x < bw; x++) {
                                const int32_t m = v[x] ? v[x] | half : 0;
                                if (s.whole) to[x] = f[x] & MINUS ? -m : m;
                                else { const float z = (static_cast<float>(v[x]) + (v[x] ? half ? static_cast<float>(half) : 0.5f : 0.0f)) * k.step, g = f[x] & MINUS ? -z : z; memcpy(to + x, &g, 4); }
                            }
                        }
                    }
                }
            }
            ok = s.whole ? waves(a[c], t[c], s, w) : waves(reinterpret_cast<float*>(a[c]), t[c], s, w);
        }
        // Three colours that were mixed into brightness and two differences.
        if (ok && mix && colors >= 3 && a[0] && a[1] && a[2]) {
            const size_t many = static_cast<size_t>(t[0].x1 - t[0].x0) * static_cast<size_t>(t[0].y1 - t[0].y0);
            bool same = true;
            for (int c = 1; c < 3; c++) if (t[c].x0 != t[0].x0 || t[c].x1 != t[0].x1 || t[c].y0 != t[0].y0 || t[c].y1 != t[0].y1 || color[c].s.whole != color[0].s.whole) same = false;
            if (same && color[0].s.whole) for (size_t i = 0; i < many; i++) { const int g = a[0][i] - ((a[1][i] + a[2][i]) >> 2), r = a[2][i] + g, b = a[1][i] + g; a[0][i] = r; a[1][i] = g; a[2][i] = b; }
            else if (same) {
                float *y = reinterpret_cast<float*>(a[0]), *u = reinterpret_cast<float*>(a[1]), *v = reinterpret_cast<float*>(a[2]);
                for (size_t i = 0; i < many; i++) { const float r = y[i] + 1.402f * v[i], g = y[i] - 0.344136f * u[i] - 0.714136f * v[i], b = y[i] + 1.772f * u[i]; y[i] = r; u[i] = g; v[i] = b; }
            }
        }
        for (int c = 0; ok && c < colors; c++) if (a[c]) {
            const int w = t[c].x1 - t[c].x0, left = up(x0, color[c].dx), top = up(y0, color[c].dy), wide = up(x1, color[c].dx) - left, add = color[c].sign ? 0 : 1 << (color[c].bits - 1);
            const int low = color[c].sign ? -(1 << (color[c].bits - 1)) : 0, high = low + (1 << color[c].bits) - 1;
            for (int y = t[c].y0; y < t[c].y1; y++) for (int x = 0; x < w; x++) {
                const size_t i = static_cast<size_t>(y - t[c].y0) * static_cast<size_t>(w) + static_cast<size_t>(x);
                int v;
                if (color[c].s.whole) v = a[c][i];
                else { float g; memcpy(&g, &a[c][i], 4); v = g > 1e8f ? 100000000 : g > -1e8f ? static_cast<int>(g < 0 ? g - 0.5f : g + 0.5f) : -100000000; }
                v = v > 200000000 ? high : v < -200000000 ? low : v + add;
                plane[c][static_cast<size_t>(y - top) * static_cast<size_t>(wide) + static_cast<size_t>(t[c].x0 - left + x)] = v < low ? low : v > high ? high : v;
            }
        }
        for (int c = 0; c < colors; c++) { if (t) drop(t[c], color[c].s); if (a) kfree(a[c]); }
        kfree(t); kfree(a);
        room = before;
        return ok;
    }

    bool run(const uint8_t* d, size_t n) {
        const uint8_t *p = d + 2, *end = d + n;
        uint32_t ownStyle = 0, ownQuant = 0;
        bool sized = false, styled = false, quanted = false;
        Part* parts = nullptr;
        value = static_cast<int32_t*>(kmallocAny(4096 * 4)); flag = static_cast<uint8_t*>(kmallocAny(EDGE * 6 + 66 * 66));
        if (n < 4 || d[0] != 0xFF || d[1] != 0x4F || !value || !flag) return false;
        bool good = true;
        while (good && end - p >= 4) {
            const uint32_t what = static_cast<uint32_t>(p[0] << 8 | p[1]), len = static_cast<uint32_t>(p[2] << 8 | p[3]);
            if (what == 0xFFD9) break;
            if (len < 2 || len > static_cast<size_t>(end - p - 2)) break;
            const Reader r = {p + 4, p + 2 + len};
            if (what == 0xFF51 && !sized) { sized = size(r); good = sized; }
            else if (what == 0xFF90) { // a part of a tile
                Reader q = r;
                const uint32_t index = q.u16(), size2 = q.u32();
                const uint8_t* last = size2 >= 14 && size2 <= static_cast<size_t>(end - p) ? p + size2 : end;
                if (last < p + 2 + len) last = p + 2 + len; // shorter than its own head
                if (!sized || !styled || !quanted) { good = false; break; }
                Part* k = get<Part>(1);
                if (!k) break;
                *k = {p + 2 + len, static_cast<size_t>(last - (p + 2 + len)), static_cast<int>(index), nullptr};
                Part** e = &parts;
                while (*e) e = &(*e)->next;
                *e = k;
                p = last;
                continue;
            } else if (sized && !mark(what, r, &ownStyle, &ownQuant)) good = false;
            if (what == 0xFF52) styled = true;
            if (what == 0xFF5C) quanted = true;
            p += 2 + len;
        }
        for (int c = 0; good && c < colors; c++) {
            const int64_t many = static_cast<int64_t>(up(x1, color[c].dx) - up(x0, color[c].dx)) * (up(y1, color[c].dy) - up(y0, color[c].dy));
            plane[c] = many > 0 ? take<int>(static_cast<size_t>(many)) : nullptr;
            if (!plane[c]) good = false;
        }
        const int64_t tiles = sized ? static_cast<int64_t>(up(x1 - static_cast<int64_t>(tx0), tw)) * up(y1 - static_cast<int64_t>(ty0), th) : 0;
        const size_t colorBytes = sizeof(Color) * static_cast<size_t>(colors);
        Color* usual = good ? static_cast<Color*>(kmallocAny(colorBytes)) : nullptr;
        bool any = false;
        if (usual) {
            memcpy(usual, color, colorBytes);
            const int o = order, l = layers;
            const bool x = mix;
            while (Part* first = parts) { // all parts of the same tile together
                const int index = first->tile;
                Buffer all;
                all.limit = n + 16;
                bool fits = index < tiles;
                uint32_t s = 0, u = 0;
                for (Part** e = &parts; *e;) {
                    Part* k = *e;
                    if (k->tile != index) { e = &k->next; continue; }
                    const uint8_t *w = k->d, *z = k->d + k->n;
                    while (fits && z - w >= 4 && !(w[0] == 0xFF && w[1] == 0x93)) { // marks that hold for this tile only
                        const uint32_t len = static_cast<uint32_t>(w[2] << 8 | w[3]);
                        if (len < 2 || len > static_cast<size_t>(z - w - 2) || !mark(static_cast<uint32_t>(w[0] << 8 | w[1]), {w + 4, w + 2 + len}, &s, &u)) { fits = false; break; }
                        w += 2 + len;
                    }
                    if (fits && z - w >= 2) all.append(w + 2, static_cast<size_t>(z - w - 2));
                    *e = k->next;
                    kfree(k);
                }
                if (fits && tile(index, reinterpret_cast<const uint8_t*>(all.text()), all.len)) any = true;
                all.release();
                memcpy(color, usual, colorBytes);
                order = o; layers = l; mix = x;
            }
        }
        while (Part* k = parts) { parts = k->next; kfree(k); }
        kfree(usual);
        return any;
    }
    void end() {
        for (int c = 0; plane && c < colors; c++) kfree(plane[c]);
        kfree(plane); kfree(color); kfree(value); kfree(flag);
    }
};
}

bool jpeg2000(const uint8_t* d, size_t n, bool asStored, Samples& out) {
    out = {0, 0, 0, 0, nullptr};
    // The file may be the bare stream, or boxes around it.
    const uint8_t *stream = d, *palette = nullptr, *assign = nullptr;
    size_t len = n, paletteLen = 0, assignLen = 0;
    auto u32 = [](const uint8_t* p) { return static_cast<uint32_t>(p[0]) << 24 | static_cast<uint32_t>(p[1] << 16 | p[2] << 8 | p[3]); };
    if (n > 12 && u32(d + 4) == 0x6A502020) {
        stream = nullptr;
        const uint8_t *p = d, *end = d + n;
        for (int i = 0; i < 1000 && end - p >= 8 && !stream; i++) {
            size_t size = u32(p), head = 8;
            const uint32_t what = u32(p + 4);
            if (size == 1 && end - p >= 16) { size = u32(p + 12); head = 16; }
            if (!size || size > static_cast<size_t>(end - p)) size = static_cast<size_t>(end - p);
            if (size < head) break;
            if (what == 0x6A703268) { p += head; continue; }    // jp2h: look inside
            if (what == 0x6A703263) { stream = p + head; len = size - head; }
            else if (what == 0x70636C72) { palette = p + head; paletteLen = size - head; }
            else if (what == 0x636D6170) { assign = p + head; assignLen = size - head; }
            else if (what == 0x636F6C72 && size >= head + 7 && p[head] == 1 && !out.kind) out.kind = static_cast<int>(u32(p + head + 3));
            p += size;
        }
        if (!stream) return false;
    }
    Decoder* j = static_cast<Decoder*>(kmallocAny(sizeof(Decoder)));
    if (!j) return false;
    memset(static_cast<void*>(j), 0, sizeof(Decoder));
    *j = Decoder();
    bool ok = j->run(stream, len);
    if (ok) {
        const int w = j->x1 - j->x0, h = j->y1 - j->y0;
        // A palette: numbers of colours become the colours.
        const int entries = palette && paletteLen > 3 ? palette[0] << 8 | palette[1] : 0, columns = entries ? palette[2] : 0;
        const bool table = columns && entries <= 1024 && columns <= 4 && !asStored && paletteLen >= static_cast<size_t>(3 + columns + entries * columns) && assignLen >= static_cast<size_t>(columns) * 4;
        for (int i = 0; table && i < columns; i++) if ((palette[3 + i] & 127) > 7) ok = false;
        out.w = w; out.h = h; out.n = table ? columns : j->colors > 4 ? 4 : j->colors;
        out.px = ok ? static_cast<uint8_t*>(kmallocAny(static_cast<size_t>(w) * static_cast<size_t>(h) * static_cast<size_t>(out.n))) : nullptr;
        ok = out.px != nullptr;
        for (int k = 0; ok && k < out.n; k++) {
            int c = k, column = -1;
            if (table) { c = assign[k * 4] << 8 | assign[k * 4 + 1]; column = assign[k * 4 + 2] ? assign[k * 4 + 3] : -1; if (c >= j->colors) c = 0; if (column >= columns) column = 0; }
            const Color& s = j->color[c];
            const int left = up(j->x0, s.dx), top = up(j->y0, s.dy), wide = up(j->x1, s.dx) - left, high = up(j->y1, s.dy) - top;
            const int bias = s.sign ? 1 << (s.bits - 1) : 0, most = (1 << s.bits) - 1;
            for (int y = 0; y < h; y++) {
                int v = (y + j->y0) / s.dy - top;
                v = v < 0 ? 0 : v >= high ? high - 1 : v;
                const int* row = j->plane[c] + static_cast<size_t>(v) * static_cast<size_t>(wide);
                uint8_t* to = out.px + static_cast<size_t>(y) * static_cast<size_t>(w) * static_cast<size_t>(out.n) + k;
                for (int x = 0; x < w; x++, to += out.n) {
                    int u = s.dx == 1 ? x : (x + j->x0) / s.dx - left;
                    u = u < 0 ? 0 : u >= wide ? wide - 1 : u;
                    const int a = row[u] + bias;
                    if (column >= 0) *to = palette[3 + columns + (a < entries ? a : entries - 1) * columns + column];
                    else *to = static_cast<uint8_t>(s.bits == 8 ? a : asStored && s.bits < 8 ? a : s.bits > 8 ? a >> (s.bits - 8) : a * 255 / most);
                }
            }
        }
    }
    j->end();
    kfree(j);
    return ok;
}
