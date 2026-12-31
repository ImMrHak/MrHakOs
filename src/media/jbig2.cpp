#include <scans.hpp>
#include <heap.hpp>
#include <mq.hpp>
#include <string.hpp>

// JBIG2: pages from scanners, in black and white. The same letter is stored once and then only
// its places. Reference: ITU-T T.88. In PDF documents the parts come without the head of a file.
// Not here, as no scanner was found that writes them: the variants with Huffman codes.

namespace {
struct Bits { int w, h; uint8_t* px; };     // one byte for each dot; 1 is black
struct Symbols { Bits* at; uint32_t n; };
struct Part { uint32_t id; Symbols symbols; Bits bits; Part* next; }; // what later parts refer to
struct Head { uint32_t id, type, size; uint32_t refs[64]; int refCount; };

struct Jbig2 {
    Bits page = {0, 0, nullptr};
    Part* parts = nullptr;
    int64_t room = 400000000, work = 6000000000ll; // dots in memory, and dots to touch: a page that wants more is not honest
    bool strange = false;                   // uses what is missing here

    // ---- Pictures ----
    bool make(Bits& b, int64_t w, int64_t h, uint8_t fill = 0) {
        b = {0, 0, nullptr};
        if (w < 0 || h < 0 || w > 65535 || h > 200000 || w * h > room) return false;
        room -= w * h;
        b.px = static_cast<uint8_t*>(kmallocAny(static_cast<size_t>(w * h) + 1));
        if (!b.px) return false;
        memset(b.px, fill, static_cast<size_t>(w * h));
        b.w = static_cast<int>(w); b.h = static_cast<int>(h);
        return true;
    }
    static int dot(const Bits& b, int x, int y) { return x < 0 || y < 0 || x >= b.w || y >= b.h ? 0 : b.px[static_cast<size_t>(y) * static_cast<size_t>(b.w) + static_cast<size_t>(x)]; }
    void put(Bits& to, const Bits& b, int64_t x, int64_t y, int how) { // 0 or, 1 and, 2 xor, 3 xnor, 4 replace
        const int64_t x0 = x < 0 ? -x : 0, x1 = x + b.w > to.w ? to.w - x : b.w;
        for (int64_t j = y < 0 ? -y : 0; j < b.h && y + j < to.h; j++) {
            if (x1 <= x0 || (work -= x1 - x0) < 0) return;
            uint8_t* d = to.px + (y + j) * to.w + x;
            const uint8_t* s = b.px + j * b.w;
            for (int64_t i = x0; i < x1; i++) d[i] = static_cast<uint8_t>(how == 0 ? d[i] | s[i] : how == 1 ? d[i] & s[i] : how == 2 ? d[i] ^ s[i] : how == 3 ? !(d[i] ^ s[i]) : s[i]);
        }
    }

    // ---- Numbers ----
    struct Numbers { uint8_t c[512]; };
    static const int NONE = -0x7FFFFFFF;    // "out of band": the end of a list
    static int number(MqDecoder& m, Numbers& k) {
        static const struct { int bits, add; } STEP[6] = {{2, 0}, {4, 4}, {6, 20}, {8, 84}, {12, 340}, {32, 4436}};
        uint32_t before = 1;
        auto bit = [&]() { const int b = m.bit(k.c[before]); before = before < 256 ? before << 1 | static_cast<uint32_t>(b) : ((before << 1 | static_cast<uint32_t>(b)) & 511) | 256; return b; };
        const int minus = bit();
        int s = 0;
        while (s < 5 && bit()) s++;
        uint32_t v = 0;
        for (int i = 0; i < STEP[s].bits; i++) v = v << 1 | static_cast<uint32_t>(bit());
        v += static_cast<uint32_t>(STEP[s].add);
        if (v > 0x3FFFFFFF) v = 0x3FFFFFFF;
        return minus ? v ? -static_cast<int>(v) : NONE : static_cast<int>(v);
    }
    static uint32_t symbolId(MqDecoder& m, uint8_t* c, int bits) {
        uint32_t v = 1;
        for (int i = 0; i < bits; i++) v = v << 1 | static_cast<uint32_t>(m.bit(c[v]));
        return v - (1u << bits);
    }

    // ---- A region dot by dot, each foreseen from the ones around it ----
    bool generic(MqDecoder& m, uint8_t* c, Bits& b, int how, bool repeat, const int8_t* at) {
        // of the two rows above and of this one: how many dots count, and how far they reach to the right
        static const struct { int n2, r2, n1, r1, n0, same; } T[4] = {{5, 2, 7, 3, 4, 0x9B25}, {4, 2, 6, 3, 3, 0x0795}, {3, 1, 5, 2, 2, 0x00E5}, {0, 0, 6, 2, 4, 0x0195}};
        static const int8_t USUAL[4][8] = {{3, -1, -3, -1, 2, -2, -2, -2}, {3, -1}, {2, -1}, {2, -1}};
        static const int WHERE[4][4] = {{4, 10, 11, 15}, {3}, {2}, {4}};
        const auto& t = T[how];
        const int moving = how ? 1 : 4;
        bool usual = true;
        for (int i = 0; i < moving * 2; i++) if (at[i] != USUAL[how][i]) usual = false;
        for (int i = 0; i < moving; i++) if (at[i * 2 + 1] > 0 || (!at[i * 2 + 1] && at[i * 2] >= 0)) return false; // not known yet
        if ((work -= static_cast<int64_t>(b.w) * b.h * 4) < 0) return false;
        int same = 0;
        const uint32_t m2 = (1u << t.n2) - 1, m1 = (1u << t.n1) - 1, m0 = (1u << t.n0) - 1;
        for (int y = 0; y < b.h; y++) {
            uint8_t* row = b.px + static_cast<size_t>(y) * static_cast<size_t>(b.w);
            if (repeat) {
                same ^= m.bit(c[t.same]);
                if (same) { if (y) memcpy(row, row - b.w, static_cast<size_t>(b.w)); continue; }
            }
            uint32_t w2 = 0, w1 = 0, w0 = 0;
            for (int i = 0; i < t.r2; i++) w2 = w2 << 1 | static_cast<uint32_t>(dot(b, i, y - 2));
            for (int i = 0; i < t.r1; i++) w1 = w1 << 1 | static_cast<uint32_t>(dot(b, i, y - 1));
            for (int x = 0; x < b.w; x++) {
                if (m2) w2 = (w2 << 1 | (y > 1 && x + t.r2 < b.w ? row[x + t.r2 - 2 * b.w] : 0u)) & m2;
                w1 = (w1 << 1 | (y > 0 && x + t.r1 < b.w ? row[x + t.r1 - b.w] : 0u)) & m1;
                uint32_t k = (w2 << t.n1 | w1) << t.n0 | w0;
                if (!usual) for (int i = 0; i < moving; i++) k = (k & ~(1u << WHERE[how][i])) | static_cast<uint32_t>(dot(b, x + at[i * 2], y + at[i * 2 + 1])) << WHERE[how][i];
                const int v = m.bit(c[k]);
                row[x] = static_cast<uint8_t>(v);
                w0 = (w0 << 1 | static_cast<uint32_t>(v)) & m0;
            }
        }
        return true;
    }
    // A region that corrects another picture, r, which lies dx, dy away.
    bool refine(MqDecoder& m, uint8_t* c, Bits& b, const Bits& r, int64_t dx, int64_t dy, int how, bool repeat, const int8_t* at) {
        if (dx < -70000 || dx > 70000 || dy < -300000 || dy > 300000 || (work -= static_cast<int64_t>(b.w) * b.h * 12) < 0) return false;
        if (!how && (at[1] > 0 || (!at[1] && at[0] >= 0))) return false;
        int same = 0;
        for (int y = 0; y < b.h; y++) {
            if (repeat) same ^= m.bit(c[how ? 0x080 : 0x100]);
            for (int x = 0; x < b.w; x++) {
                const int u = x - static_cast<int>(dx), v = y - static_cast<int>(dy);
                int o[3][3];
                for (int j = 0; j < 3; j++) for (int i = 0; i < 3; i++) o[j][i] = dot(r, u + i - 1, v + j - 1);
                int& mid = o[1][1];
                uint8_t& to = b.px[static_cast<size_t>(y) * static_cast<size_t>(b.w) + static_cast<size_t>(x)];
                if (same) {
                    bool all = true;
                    for (auto& j : o) for (int i : j) if (i != mid) all = false;
                    if (all) { to = static_cast<uint8_t>(mid); continue; }
                }
                int k = dot(b, x - 1, y) | dot(b, x + 1, y - 1) << 1 | dot(b, x, y - 1) << 2;
                if (!how) k |= dot(b, x + at[0], y + at[1]) << 3 | o[2][2] << 4 | o[2][1] << 5 | o[2][0] << 6 | o[1][2] << 7 | mid << 8 | o[1][0] << 9 | o[0][2] << 10 | o[0][1] << 11 | dot(r, u + at[2], v + at[3]) << 12;
                else k |= dot(b, x - 1, y - 1) << 3 | o[2][2] << 4 | o[2][1] << 5 | o[1][2] << 6 | mid << 7 | o[1][0] << 8 | o[0][1] << 9;
                to = static_cast<uint8_t>(m.bit(c[k]));
            }
        }
        return true;
    }

    // ---- Text: symbols and their places ----
    struct TextNumbers { Numbers dt, fs, ds, it, ri, rdw, rdh, rdx, rdy; uint8_t* id; uint8_t fine[1 << 13]; };
    struct Text { uint32_t count; int strips, corner, how, offset, fineHow, idBits; bool turned, fine; int8_t at[4]; };
    static bool textNumbers(TextNumbers*& t, int idBits) {
        t = static_cast<TextNumbers*>(kmallocAny(sizeof(TextNumbers)));
        if (!t) return false;
        memset(t, 0, sizeof(*t));
        t->id = static_cast<uint8_t*>(kmallocAny(static_cast<size_t>(2) << idBits));
        if (!t->id) { kfree(t); t = nullptr; return false; }
        memset(t->id, 0, static_cast<size_t>(2) << idBits);
        return true;
    }
    static void drop(TextNumbers* t) { if (t) { kfree(t->id); kfree(t); } }
    bool text(MqDecoder& m, TextNumbers& k, const Text& t, Bits& b, Bits* const* symbols, uint32_t symbolCount) {
        int64_t strip = -static_cast<int64_t>(number(m, k.dt)) * t.strips, first = 0;
        for (uint32_t done = 0; done < t.count;) {
            const int down = number(m, k.dt);
            if (down == NONE) return false;
            strip += static_cast<int64_t>(down) * t.strips;
            int64_t along = 0;
            for (bool start = true;; start = false) {
                const int step = number(m, start ? k.fs : k.ds);
                if (step == NONE) { if (start) return false; break; }
                if (start) { first += step; along = first; } else along += step + t.offset;
                if (done == t.count || (work -= 50) < 0) return done == t.count;
                const int64_t at = strip + (t.strips > 1 ? number(m, k.it) : 0);
                const uint32_t id = symbolId(m, k.id, t.idBits);
                if (id >= symbolCount || !symbols[id]) return false;
                const Bits* s = symbols[id];
                Bits own = {0, 0, nullptr};
                if (t.fine && number(m, k.ri) > 0) {
                    const int64_t w = number(m, k.rdw), h = number(m, k.rdh), x = number(m, k.rdx), y = number(m, k.rdy);
                    if (!make(own, s->w + w, s->h + h)) return false;
                    if (!refine(m, k.fine, own, *s, (w >> 1) + x, (h >> 1) + y, t.fineHow, false, t.at)) { room += static_cast<int64_t>(own.w) * own.h; kfree(own.px); return false; }
                    s = &own;
                }
                const bool right = t.corner >= 2, top = t.corner & 1; // 0 bottom left, 1 top left, 2 bottom right, 3 top right
                const int size = t.turned ? s->h : s->w;
                const bool before = t.turned ? !top : right;
                if (before) along += size - 1;
                const int64_t x = t.turned ? at : along, y = t.turned ? along : at;
                put(b, *s, right ? x - s->w + 1 : x, top ? y : y - s->h + 1, t.how);
                if (!before) along += size - 1;
                if (own.px) { room += static_cast<int64_t>(own.w) * own.h; kfree(own.px); }
                done++;
            }
        }
        return true;
    }

    // ---- The parts ----
    struct Reader { const uint8_t *p, *end; bool bad = false;
        uint32_t u8() { if (p >= end) { bad = true; return 0; } return *p++; }
        uint32_t u16() { const uint32_t a = u8(); return a << 8 | u8(); }
        uint32_t u32() { const uint32_t a = u16(); return a << 16 | u16(); }
        void at(int8_t* to, int n) { for (int i = 0; i < n; i++) to[i] = static_cast<int8_t>(u8()); }
        size_t left() const { return static_cast<size_t>(end - p); }
    };
    Part* find(uint32_t id) { for (Part* p = parts; p; p = p->next) if (p->id == id) return p; return nullptr; }
    Part* keep(uint32_t id) {
        Part* p = static_cast<Part*>(kmallocAny(sizeof(Part)));
        if (p) { memset(p, 0, sizeof(*p)); p->id = id; p->next = parts; parts = p; }
        return p;
    }
    // All symbols of the parts that this one refers to.
    Bits** gather(const Head& h, uint32_t more, uint32_t* n) {
        *n = 0;
        for (int i = 0; i < h.refCount; i++) if (const Part* p = find(h.refs[i])) *n += p->symbols.n;
        if (*n > 1u << 20 || more > 1u << 20) return nullptr;
        Bits** all = static_cast<Bits**>(kmallocAny((static_cast<size_t>(*n) + more + 1) * sizeof(Bits*)));
        uint32_t k = 0;
        for (int i = 0; all && i < h.refCount; i++) if (const Part* p = find(h.refs[i])) for (uint32_t s = 0; s < p->symbols.n; s++) all[k++] = &p->symbols.at[s];
        return all;
    }
    static int bitsFor(uint32_t n) { int b = 0; while (b < 30 && (1u << b) < n) b++; return b; }

    bool symbolPart(const Head& h, Reader r) {
        const uint32_t flags = r.u16();
        const bool made = flags & 2;                // of others, corrected
        const int how = flags >> 10 & 3, fineHow = flags >> 12 & 1;
        int8_t at[8] = {}, fineAt[4] = {};
        if (flags & 1 || flags & 0x100) { strange = true; return false; }
        r.at(at, how ? 2 : 8);
        if (made && !fineHow) r.at(fineAt, 4);
        const uint32_t out = r.u32(), fresh = r.u32();
        uint32_t have = 0;
        if (r.bad || out > 1u << 20) return false;
        Bits** all = gather(h, fresh, &have);
        if (!all) return false;
        Bits* own = static_cast<Bits*>(kmallocAny((static_cast<size_t>(fresh) + 1) * sizeof(Bits)));
        uint8_t* c = static_cast<uint8_t*>(kmallocAny(1 << 16));
        struct Set { Numbers dh, dw, ex, ai; }* k = static_cast<Set*>(kmallocAny(sizeof(Set)));
        TextNumbers* t = nullptr;
        const int idBits = bitsFor(have + fresh);
        bool ok = own && c && k && (!made || textNumbers(t, idBits));
        uint32_t done = 0;
        MqDecoder m;
        if (ok) {
            memset(static_cast<void*>(own), 0, (static_cast<size_t>(fresh) + 1) * sizeof(Bits));
            memset(c, 0, 1 << 16); memset(k, 0, sizeof(Set));
            m.start(r.p, r.left());
        }
        int64_t high = 0;
        for (int empty = 0; ok && done < fresh;) {
            const int dh = number(m, k->dh);
            int64_t wide = 0;
            high += dh;
            if (dh == NONE || high < 0 || high > 65535 || ++empty > 100000) { ok = false; break; }
            for (;;) {
                const int dw = number(m, k->dw);
                if (dw == NONE) break;
                wide += dw;
                if (done == fresh || !make(own[done], wide, high)) { ok = false; break; }
                Bits& b = own[done];
                if (!made) ok = generic(m, c, b, how, false, at);
                else {
                    const int parts2 = number(m, k->ai);
                    if (parts2 == 1) {
                        const uint32_t id = symbolId(m, t->id, idBits);
                        const int x = number(m, t->rdx), y = number(m, t->rdy);
                        ok = id < have + done && refine(m, t->fine, b, *all[id], x, y, fineHow, false, fineAt);
                    } else {
                        Text q = {static_cast<uint32_t>(parts2 < 0 ? 0 : parts2), 1, 1, 0, 0, fineHow, idBits, false, true, {fineAt[0], fineAt[1], fineAt[2], fineAt[3]}};
                        ok = parts2 > 0 && text(m, *t, q, b, all, have + done);
                    }
                }
                if (!ok) break;
                all[have + done] = &b;
                done++;
                empty = 0;
            }
        }
        // Which ones others may use: runs of no and yes.
        Part* p = ok ? keep(h.id) : nullptr;
        if (p) p->symbols.at = static_cast<Bits*>(kmallocAny((static_cast<size_t>(out) + 1) * sizeof(Bits)));
        ok = p && p->symbols.at;
        bool yes = false;
        for (uint32_t i = 0, turns = 0; ok && i < have + fresh; yes = !yes) {
            const int run = number(m, k->ex);
            if (run < 0 || static_cast<uint32_t>(run) > have + fresh - i || ++turns > 2 * (have + fresh) + 8) { ok = false; break; }
            for (int q = 0; q < run; q++, i++) if (yes) {
                if (p->symbols.n == out) { ok = false; break; }
                Bits& to = p->symbols.at[p->symbols.n];
                if (i >= have) { to = own[i - have]; own[i - have].px = nullptr; }
                else { if (!make(to, all[i]->w, all[i]->h)) { ok = false; break; } memcpy(to.px, all[i]->px, static_cast<size_t>(to.w) * static_cast<size_t>(to.h)); }
                p->symbols.n++;
            }
        }
        if (own) for (uint32_t i = 0; i < fresh; i++) kfree(own[i].px);
        kfree(own); kfree(c); kfree(k); kfree(all);
        drop(t);
        return ok;
    }

    struct Place { int64_t w, h, x, y; int how; };
    static Place placeOf(Reader& r) { Place p; p.w = r.u32(); p.h = r.u32(); p.x = static_cast<int32_t>(r.u32()); p.y = static_cast<int32_t>(r.u32()); p.how = static_cast<int>(r.u8() & 7); return p; }
    // Onto the page, or kept for a part that corrects it.
    bool finish(const Head& h, const Place& p, Bits& b, bool ok) {
        if (ok && (h.type & 3) == 0) { if (Part* k = keep(h.id)) { k->bits = b; return true; } }
        if (b.px && page.px) put(page, b, p.x, p.y, p.how); // also what there is of a damaged one
        room += static_cast<int64_t>(b.w) * b.h;
        kfree(b.px);
        return ok;
    }
    bool textPart(const Head& h, Reader r) {
        const Place p = placeOf(r);
        const uint32_t flags = r.u16();
        if (flags & 1) { strange = true; return false; }
        Text t = {};
        t.fine = flags & 2; t.strips = 1 << (flags >> 2 & 3); t.corner = flags >> 4 & 3; t.turned = flags & 0x40; t.how = flags >> 7 & 3;
        t.offset = static_cast<int>(flags >> 10 & 31); if (t.offset > 15) t.offset -= 32;
        t.fineHow = flags >> 15 & 1;
        if (t.fine && !t.fineHow) r.at(t.at, 4);
        t.count = r.u32();
        uint32_t have = 0;
        if (r.bad || t.count > 1u << 24) return false;
        Bits** all = gather(h, 0, &have);
        if (!all) return false;
        t.idBits = bitsFor(have);
        TextNumbers* k = nullptr;
        Bits b;
        bool ok = make(b, p.w, p.h, flags >> 9 & 1);
        if (ok && textNumbers(k, t.idBits)) { MqDecoder m; m.start(r.p, r.left()); ok = text(m, *k, t, b, all, have); } else ok = false;
        drop(k);
        kfree(all);
        return finish(h, p, b, ok);
    }
    // Rows of the fax format, as JBIG2 may use them too.
    static bool faxInto(const uint8_t* d, size_t n, Bits& b) {
        Buffer rows;
        rows.limit = 100u << 20;
        faxRows(d, n, -1, b.w, b.h, false, true, rows);
        const size_t across = static_cast<size_t>(b.w + 7) / 8;
        for (int y = 0; y < b.h; y++) for (int x = 0; x < b.w; x++) { const size_t i = static_cast<size_t>(y) * across + static_cast<size_t>(x) / 8; b.px[static_cast<size_t>(y) * static_cast<size_t>(b.w) + static_cast<size_t>(x)] = i < rows.len ? static_cast<uint8_t>(rows.data[i]) >> (7 - x % 8) & 1 : 0; }
        rows.release();
        return true;
    }
    bool genericPart(const Head& h, Reader r) {
        const Place p = placeOf(r);
        const uint32_t flags = r.u8();
        int8_t at[8] = {};
        if (!(flags & 1)) r.at(at, flags & 6 ? 2 : 8);
        Bits b;
        if (r.bad || !make(b, p.w, p.h)) return false;
        uint8_t* c = static_cast<uint8_t*>(kmallocAny(1 << 16));
        bool ok = c != nullptr;
        if (ok && flags & 1) ok = faxInto(r.p, r.left(), b);
        else if (ok) { memset(c, 0, 1 << 16); MqDecoder m; m.start(r.p, r.left()); ok = generic(m, c, b, flags >> 1 & 3, flags & 8, at); }
        kfree(c);
        return finish(h, p, b, ok);
    }
    bool refinePart(const Head& h, Reader r) {
        const Place p = placeOf(r);
        const uint32_t flags = r.u8();
        int8_t at[4] = {};
        if (!(flags & 1)) r.at(at, 4);
        const Part* from = nullptr;
        for (int i = 0; i < h.refCount && !from; i++) if (const Part* k = find(h.refs[i])) if (k->bits.px) from = k;
        Bits b;
        if (r.bad || (!from && !page.px) || !make(b, p.w, p.h)) return false;
        uint8_t* c = static_cast<uint8_t*>(kmallocAny(1 << 13));
        bool ok = c != nullptr;
        if (ok) { memset(c, 0, 1 << 13); MqDecoder m; m.start(r.p, r.left()); ok = refine(m, c, b, from ? from->bits : page, from ? 0 : -p.x, from ? 0 : -p.y, flags & 1, flags & 2, at); }
        kfree(c);
        return finish(h, p, b, ok);
    }
    // Shades of grey: a set of patterns, and which one stands where.
    bool patternPart(const Head& h, Reader r) {
        const uint32_t flags = r.u8(), w = r.u8(), high = r.u8(), most = r.u32();
        if (r.bad || !w || !high || most > 65535) return false;
        const int8_t at[8] = {static_cast<int8_t>(-static_cast<int>(w)), 0, -3, -1, 2, -2, -2, -2};
        Bits all;
        if (!make(all, static_cast<int64_t>(most + 1) * w, high)) return false;
        uint8_t* c = static_cast<uint8_t*>(kmallocAny(1 << 16));
        bool ok = c != nullptr;
        if (ok && flags & 1) ok = faxInto(r.p, r.left(), all);
        else if (ok) { memset(c, 0, 1 << 16); MqDecoder m; m.start(r.p, r.left()); ok = generic(m, c, all, flags >> 1 & 3, false, at); }
        kfree(c);
        Part* p = ok ? keep(h.id) : nullptr;
        if (p) p->symbols.at = static_cast<Bits*>(kmallocAny(sizeof(Bits) * (most + 1)));
        for (uint32_t i = 0; p && p->symbols.at && i <= most; i++) {
            Bits& b = p->symbols.at[i];
            if (!make(b, w, high)) break;
            for (uint32_t y = 0; y < high; y++) memcpy(b.px + y * w, all.px + static_cast<size_t>(y) * static_cast<size_t>(all.w) + i * w, w);
            p->symbols.n++;
        }
        room += static_cast<int64_t>(all.w) * all.h;
        kfree(all.px);
        return ok && p && p->symbols.n == most + 1;
    }
    bool halftonePart(const Head& h, Reader r) {
        const Place p = placeOf(r);
        const uint32_t flags = r.u8(), gw = r.u32(), gh = r.u32();
        const int64_t gx = static_cast<int32_t>(r.u32()), gy = static_cast<int32_t>(r.u32()), rx = r.u16(), ry = r.u16();
        const int how = flags >> 1 & 3;
        uint32_t have = 0;
        if (flags & 9) { strange = true; return false; }
        Bits** all = gather(h, 0, &have);
        Bits b = {0, 0, nullptr}, plane[2] = {}, grey = {};
        const int planes = bitsFor(have);
        uint8_t* c = static_cast<uint8_t*>(kmallocAny(1 << 16));
        uint32_t* value = nullptr;
        bool ok = all && c && !r.bad && have && make(b, p.w, p.h, flags >> 7 & 1) && make(plane[0], gw, gh) && make(plane[1], gw, gh);
        const size_t cells = ok ? static_cast<size_t>(gw) * gh : 0;
        if (ok) { value = static_cast<uint32_t*>(kmallocAny(cells * 4 + 4)); ok = value != nullptr; }
        if (ok) {
            const int8_t at[8] = {static_cast<int8_t>(how < 2 ? 3 : 2), -1, -3, -1, 2, -2, -2, -2};
            memset(c, 0, 1 << 16); memset(value, 0, cells * 4);
            MqDecoder m;
            m.start(r.p, r.left());
            for (int i = planes - 1; ok && i >= 0; i--) { // in Gray's code: each plane is what changes to the one above
                Bits &now = plane[i & 1], &above = plane[(i & 1) ^ 1];
                ok = generic(m, c, now, how, false, at);
                for (size_t k = 0; ok && k < cells; k++) { if (i < planes - 1) now.px[k] ^= above.px[k]; value[k] = value[k] << 1 | now.px[k]; }
            }
            for (uint32_t y = 0; ok && y < gh; y++) for (uint32_t x = 0; x < gw; x++) {
                const uint32_t v = value[static_cast<size_t>(y) * gw + x];
                if ((work -= 20) < 0) { ok = false; break; }
                put(b, *all[v < have ? v : have - 1], (gx + y * ry + x * rx) >> 8, (gy + y * rx - x * ry) >> 8, flags >> 4 & 7);
            }
        }
        (void)grey;
        for (Bits& k : plane) { room += static_cast<int64_t>(k.w) * k.h; kfree(k.px); }
        kfree(value); kfree(c); kfree(all);
        return finish(h, p, b, ok);
    }

    void run(const uint8_t* d, size_t n, int w, int height) {
        Reader r = {d, d + n};
        while (r.left() >= 11 && !r.bad) {
            Head h = {};
            h.id = r.u32();
            const uint32_t flags = r.u8();
            h.type = flags & 63;
            uint32_t refs = r.u8() >> 5;
            if (refs == 7) { r.p--; refs = r.u32() & 0x1FFFFFFF; if (refs > r.left()) return; r.p += (refs + 8) / 8; }
            for (uint32_t i = 0; i < refs && !r.bad; i++) { const uint32_t id = h.id <= 256 ? r.u8() : h.id <= 65536 ? r.u16() : r.u32(); if (h.refCount < 64) h.refs[h.refCount++] = id; }
            if (flags & 64) r.u32(); else r.u8();
            h.size = r.u32();
            if (r.bad || r.p > r.end) return;
            if (h.size > r.left()) h.size = static_cast<uint32_t>(r.left()); // cut short, or not known when it was written
            const Reader part = {r.p, r.p + h.size};
            r.p += h.size;
            if (h.type == 0) symbolPart(h, part);
            else if (h.type == 4 || h.type == 6 || h.type == 7) textPart(h, part);
            else if (h.type == 16) patternPart(h, part);
            else if (h.type == 20 || h.type == 22 || h.type == 23) halftonePart(h, part);
            else if (h.type == 36 || h.type == 38 || h.type == 39) genericPart(h, part);
            else if (h.type == 40 || h.type == 42 || h.type == 43) refinePart(h, part);
            else if (h.type == 48 && !page.px) {
                Reader q = part;
                const uint32_t pw = q.u32(), ph = q.u32();
                q.u32(); q.u32();
                const uint32_t how = q.u8();
                if (q.bad || !make(page, pw ? pw : static_cast<uint32_t>(w), ph == 0xFFFFFFFF ? static_cast<uint32_t>(height) : ph, how >> 2 & 1)) return;
            } else if (h.type == 51) return;
        }
    }
    void end() {
        while (Part* p = parts) { parts = p->next; for (uint32_t i = 0; i < p->symbols.n; i++) kfree(p->symbols.at[i].px); kfree(p->symbols.at); kfree(p->bits.px); kfree(p); }
        kfree(page.px);
    }
};
}

bool jbig2(const uint8_t* shared, size_t sharedLen, const uint8_t* d, size_t n, int w, int h, Buffer& out) {
    if (w < 1 || h < 1 || w > 65535 || h > 200000) return false;
    Jbig2* j = static_cast<Jbig2*>(kmallocAny(sizeof(Jbig2)));
    if (!j) return false;
    *j = Jbig2();
    if (sharedLen) j->run(shared, sharedLen, w, h);
    j->run(d, n, w, h);
    const bool ok = j->page.px && !j->strange;
    const size_t across = static_cast<size_t>(w + 7) / 8;
    uint8_t* row = ok ? static_cast<uint8_t*>(kmallocAny(across)) : nullptr;
    for (int y = 0; row && y < h; y++) { // in PDF white is 1
        memset(row, 0xFF, across);
        for (int x = 0; x < w; x++) if (Jbig2::dot(j->page, x, y)) row[x / 8] = static_cast<uint8_t>(row[x / 8] & ~(128 >> x % 8));
        if (!out.append(row, across)) break;
    }
    kfree(row);
    j->end();
    kfree(j);
    return ok;
}
