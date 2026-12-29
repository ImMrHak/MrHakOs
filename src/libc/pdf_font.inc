// Part of pdf.cpp: the letters. Outlines come from TrueType, CFF and Type 1 fonts in the
// document, or from our own when it has none. After the OpenType specification and Adobe's
// technical notes 5176 (CFF), 5177 (its outlines) and the book "Adobe Type 1 Font Format".
// Hints for coarse screens are not used.

namespace {
struct Step { uint8_t op; Pt a, b, c; };        // 0 move, 1 line, 2 curve, 3 close
struct Outline { int n; F wide; Step s[1]; };   // in 1/1000 of the size for the fonts of the document
enum FileKind : uint8_t { FILE_NONE, FILE_TRUE, FILE_CFF, FILE_ONE };
struct Piece { const uint8_t* d; uint32_t n; };
struct Glyph1 { const char* name; Piece code; };
struct Index { uint32_t count, at, data; uint8_t size; };   // of a CFF font: where the offsets and the data are
struct FontOf {
    FileKind kind;
    Buffer own;                 // the file
    const uint8_t* d;
    uint32_t n;
    int glyphs;
    Outline** cache;
    Mat m;                      // to 1/1000
    // TrueType
    uint32_t glyf, glyfLen, loca, locaLen, hmtx, hmtxLen, cmap, cmapLen, post, postLen;
    int metrics, em;
    bool longLoca;
    // CFF
    Index chars, global, names;
    uint32_t charset, encoding, select;
    bool cid;
    struct Private { Index local; F normal, usual; Mat m; bool set; } priv[64];
    int privs;
    // Type 1
    uint8_t* clear;             // the locked part, opened
    uint32_t clearLen;
    Glyph1* list;
    Piece* subr;
    int subrs, skip;            // skip: random bytes before each outline
    const char* builtin[256];   // its own encoding
    Arena arena;
};
struct Span { uint32_t lo, hi, to; uint8_t bytes; uint16_t more[2]; };
struct PdfFont {
    const Obj* dict;
    bool pair, drawn;           // letters of several bytes; its letters are little pages (Type 3)
    FontOf* file;
    int face;                   // of our own letters
    bool standard;              // one of the 14, or like one
    int like;                   // STANDARD_WIDTH, -1: all the same
    bool dots;                  // ZapfDingbats
    uint16_t gid[256];
    uint16_t letter[256];
    F wide[256];
    const char* name[256];
    // of several bytes
    F usual;
    bool two;                   // plain two-byte codes
    bool upright;               // runs downwards
    List<Span> codes, widths, letters; // codes to numbers (cid); numbers to widths; codes to Unicode
    Buffer places;              // numbers to outlines
    bool placed;
    Mat m;                      // Type 3
    const Obj *procs, *res;
};

uint32_t be16(const uint8_t* d) { return static_cast<uint32_t>(d[0] << 8 | d[1]); }
uint32_t be32(const uint8_t* d) { return static_cast<uint32_t>(d[0]) << 24 | static_cast<uint32_t>(d[1]) << 16 | static_cast<uint32_t>(d[2] << 8 | d[3]); }
int s16(uint32_t v) { return static_cast<int16_t>(v); }

// ---- Names ----
const char* nameAt(int i) { // 0 to NAMES - 1
    static uint16_t* where = nullptr;
    if (!where) {
        uint16_t* t = static_cast<uint16_t*>(kmallocAny(NAMES * sizeof(uint16_t)));
        if (!t) return "";
        size_t at = 0;
        for (int k = 0; k < NAMES; k++) { t[k] = static_cast<uint16_t>(at); at += strlen(NAME_TEXT + at) + 1; }
        where = t;
    }
    return i >= 0 && i < NAMES ? NAME_TEXT + where[i] : "";
}
uint32_t letterOf(const char* name) { // Unicode, 0: not known
    int lo = CFF_NAMES, hi = NAMES - 1;
    while (lo <= hi) { const int mid = (lo + hi) / 2, c = strcmp(name, nameAt(mid)); if (!c) return NAME_LETTER[mid]; if (c < 0) hi = mid - 1; else lo = mid + 1; }
    for (int i = 0; i < CFF_NAMES; i++) if (same(name, nameAt(i))) return NAME_LETTER[i];
    const size_t n = strlen(name);
    const size_t from = n >= 7 && startsWith(name, "uni") ? 3 : n >= 5 && name[0] == 'u' ? 1 : 0;
    if (from) { uint32_t v = 0; size_t k = from; for (; k < n && k < from + (from == 3 ? 4 : 6) && hexOf(name[k]) >= 0; k++) v = v << 4 | static_cast<uint32_t>(hexOf(name[k])); if (k >= from + 4) return v; }
    for (size_t i = 1; i < n; i++) if (name[i] == '.') { char t[64]; copyText(t, i + 1 < sizeof(t) ? static_cast<uint32_t>(i + 1) : sizeof(t), name); return letterOf(t); } // a.sc
    return 0;
}
const char* nameOf(uint32_t c) { if (c) for (int i = 0; i < NAMES; i++) if (NAME_LETTER[i] == c) return nameAt(i); return nullptr; }

// ---- Outlines being made ----
struct Maker {
    List<Step> s;
    Pt pen;
    bool open;
    void put(uint8_t op, Pt a, Pt b = {0, 0}, Pt c = {0, 0}) { if (s.n < 60000) if (Step* q = s.add()) *q = {op, a, b, c}; }
    void move(Pt p) { close(); put(0, p); pen = p; open = true; }
    void line(Pt p) { if (!open) move(pen); put(1, p); pen = p; }
    void curve(Pt a, Pt b, Pt c) { if (!open) move(pen); put(2, a, b, c); pen = c; }
    void quad(Pt a, Pt c) { curve({pen.x + (a.x - pen.x) * 2 / 3, pen.y + (a.y - pen.y) * 2 / 3}, {c.x + (a.x - c.x) * 2 / 3, c.y + (a.y - c.y) * 2 / 3}, c); }
    void close() { if (open) put(3, pen); open = false; }
};

// ---- TrueType ----
bool tables(FontOf& t) {
    if (t.n < 12) return false;
    uint32_t base = 0;
    if (memcmp(t.d, "ttcf", 4) == 0 && t.n > 16) base = be32(t.d + 12);
    if (base > t.n - 12) return false;
    const uint32_t many = be16(t.d + base + 4);
    uint32_t head = 0, maxp = 0, hhea = 0;
    for (uint32_t i = 0; i < many && base + 28 + i * 16 <= t.n; i++) {
        const uint8_t* e = t.d + base + 12 + i * 16;
        const uint32_t at = be32(e + 8);
        uint32_t len = be32(e + 12);
        if (at >= t.n) continue;
        if (len > t.n - at) len = t.n - at;
        if (!memcmp(e, "head", 4) && len >= 54) head = at; else if (!memcmp(e, "maxp", 4) && len >= 6) maxp = at; else if (!memcmp(e, "hhea", 4) && len >= 36) hhea = at;
        else if (!memcmp(e, "glyf", 4)) { t.glyf = at; t.glyfLen = len; } else if (!memcmp(e, "loca", 4)) { t.loca = at; t.locaLen = len; }
        else if (!memcmp(e, "hmtx", 4)) { t.hmtx = at; t.hmtxLen = len; } else if (!memcmp(e, "cmap", 4)) { t.cmap = at; t.cmapLen = len; }
        else if (!memcmp(e, "post", 4)) { t.post = at; t.postLen = len; } else if (!memcmp(e, "CFF ", 4)) { t.global.at = at; t.global.count = len; }
    }
    t.em = head ? static_cast<int>(be16(t.d + head + 18)) : 1000;
    if (t.em < 16) t.em = 1000;
    t.longLoca = head && be16(t.d + head + 50);
    t.metrics = hhea ? static_cast<int>(be16(t.d + hhea + 34)) : 0;
    t.glyphs = maxp ? static_cast<int>(be16(t.d + maxp + 4)) : static_cast<int>(t.locaLen / (t.longLoca ? 4 : 2)) - 1;
    return true;
}
bool trueGlyph(const FontOf& t, int id, const Mat& m, Maker& out, int depth) {
    if (id < 0 || id >= t.glyphs || depth > 8) return false;
    const uint32_t i = static_cast<uint32_t>(id), size = t.longLoca ? 4 : 2;
    if ((i + 2) * size > t.locaLen) return false;
    const uint8_t* l = t.d + t.loca + i * size;
    const uint32_t a = t.longLoca ? be32(l) : be16(l) * 2;
    uint32_t b = t.longLoca ? be32(l + 4) : be16(l + 2) * 2;
    if (b > t.glyfLen) b = t.glyfLen;
    if (a >= b || b - a < 10) return true;  // empty
    const uint8_t *p = t.d + t.glyf + a, *end = t.d + t.glyf + b;
    const int parts = s16(be16(p));
    p += 10;
    if (parts < 0) {
        for (int k = 0; k < 64; k++) {
            if (end - p < 4) return true;
            const uint32_t flags = be16(p), part = be16(p + 2);
            p += 4;
            Mat q = SAME;
            if (flags & 1) { if (end - p < 4) return true; if (flags & 2) { q.e = static_cast<F>(s16(be16(p))); q.f = static_cast<F>(s16(be16(p + 2))); } p += 4; }
            else { if (end - p < 2) return true; if (flags & 2) { q.e = static_cast<F>(static_cast<int8_t>(p[0])); q.f = static_cast<F>(static_cast<int8_t>(p[1])); } p += 2; }
            auto part14 = [&] { const F v = static_cast<F>(s16(be16(p))) / 16384; p += 2; return v; };
            if (flags & 8) { if (end - p < 2) return true; q.a = q.d = part14(); }
            else if (flags & 0x40) { if (end - p < 4) return true; q.a = part14(); q.d = part14(); }
            else if (flags & 0x80) { if (end - p < 8) return true; q.a = part14(); q.b = part14(); q.c = part14(); q.d = part14(); }
            trueGlyph(t, static_cast<int>(part), times(m, q), out, depth + 1);
            if (!(flags & 0x20) || out.s.n > 50000) return true;
        }
        return true;
    }
    if (end - p < parts * 2 + 2) return false;
    const uint8_t* ends = p;
    const int points = parts ? static_cast<int>(be16(p + parts * 2 - 2)) + 1 : 0;
    p += parts * 2;
    const uint32_t hints = be16(p);
    p += 2;
    if (static_cast<uint32_t>(end - p) < hints || !points) return !points;
    p += hints;
    struct Point { int x, y; bool on; };
    Point* q = static_cast<Point*>(kmallocAny(static_cast<size_t>(points) * sizeof(Point)));
    uint8_t* flag = static_cast<uint8_t*>(kmallocAny(static_cast<size_t>(points)));
    bool ok = q && flag;
    for (int k = 0; ok && k < points;) {
        if (p >= end) { ok = false; break; }
        const uint8_t f = *p++;
        int more = 0;
        if (f & 8) { if (p >= end) { ok = false; break; } more = *p++; }
        for (; more >= 0 && k < points; more--) flag[k++] = f;
    }
    for (int axis = 0; ok && axis < 2; axis++) {
        int v = 0;
        const int small = axis ? 4 : 2, keep = axis ? 32 : 16;
        for (int k = 0; k < points; k++) {
            if (flag[k] & small) { if (p >= end) { ok = false; break; } v += flag[k] & keep ? *p : -*p; p++; }
            else if (!(flag[k] & keep)) { if (end - p < 2) { ok = false; break; } v += s16(be16(p)); p += 2; }
            if (axis) q[k].y = v; else q[k].x = v;
            q[k].on = flag[k] & 1;
        }
    }
    int from = 0;
    for (int c = 0; ok && c < parts; c++) {
        const int last = static_cast<int>(be16(ends + c * 2));
        if (last < from || last >= points) break;
        const int n = last - from + 1;
        auto at = [&](int k) { return on(m, {static_cast<F>(q[from + k % n].x), static_cast<F>(q[from + k % n].y)}); };
        auto mid = [](Pt x, Pt y) { return Pt{(x.x + y.x) / 2, (x.y + y.y) / 2}; };
        int first = 0;
        while (first < n && !q[from + first].on) first++;
        const bool none = first == n;
        if (none) first = 0;
        const Pt start = none ? mid(at(n - 1), at(0)) : at(first);
        out.move(start);
        Pt bend = {};
        bool bent = false;
        for (int k = none ? 0 : 1; k < (none ? n : n + 1); k++) {
            const Pt here = at(first + k);
            if (q[from + (first + k) % n].on) { if (bent) out.quad(bend, here); else out.line(here); bent = false; }
            else { if (bent) out.quad(bend, mid(bend, here)); bend = here; bent = true; }
        }
        if (bent) out.quad(bend, start);
        out.close();
        from = last + 1;
    }
    kfree(q); kfree(flag);
    return ok;
}
int inTable(const FontOf& t, uint32_t at, uint32_t c) { // one subtable of cmap: the outline of a code, 0: none
    if (at + 8 > t.n) return 0;
    const uint8_t *s = t.d + at, *end = t.d + t.n;
    const uint32_t how = be16(s);
    if (how == 0) return c < 256 && s + 6 + c < end ? s[6 + c] : 0;
    if (how == 6) { if (s + 10 > end) return 0; const uint32_t lo = be16(s + 6), n = be16(s + 8); return c >= lo && c - lo < n && s + 12 + (c - lo) * 2 <= end ? static_cast<int>(be16(s + 10 + (c - lo) * 2)) : 0; }
    if (how == 4) {
        if (s + 16 > end || c > 0xFFFF) return 0;
        const uint32_t n = be16(s + 6) / 2;
        if (s + 16 + n * 8 > end) return 0;
        for (uint32_t i = 0; i < n; i++) {
            const uint8_t* e = s + 14 + i * 2;
            if (be16(e) < c) continue;
            const uint32_t lo = be16(e + 2 + n * 2), delta = be16(e + 2 + n * 4);
            const uint8_t* r = e + 2 + n * 6;
            const uint32_t off = be16(r);
            if (lo > c) return 0;
            if (!off) return static_cast<int>((c + delta) & 0xFFFF);
            const uint8_t* q = r + off + (c - lo) * 2;
            if (q + 2 > end) return 0;
            const uint32_t g = be16(q);
            return g ? static_cast<int>((g + delta) & 0xFFFF) : 0;
        }
        return 0;
    }
    if (how == 12) {
        if (s + 16 > end) return 0;
        const uint32_t n = be32(s + 12);
        for (uint32_t i = 0; i < n && s + 28 + i * 12 <= end; i++) { const uint8_t* e = s + 16 + i * 12; if (c >= be32(e) && c <= be32(e + 4)) return static_cast<int>((be32(e + 8) + c - be32(e)) & 0xFFFF); }
    }
    return 0;
}
uint32_t tableFor(const FontOf& t, int platform, int kind) { // where the subtable is, 0: there is none. kind -1: any
    if (!t.cmap || t.cmapLen < 4) return 0;
    const uint32_t n = be16(t.d + t.cmap + 2);
    for (uint32_t i = 0; i < n && 12 + i * 8 <= t.cmapLen; i++) { const uint8_t* e = t.d + t.cmap + 4 + i * 8; const uint32_t off = be32(e + 4); if (static_cast<int>(be16(e)) == platform && (kind < 0 || static_cast<int>(be16(e + 2)) == kind) && off < t.cmapLen) return t.cmap + off; }
    return 0;
}
int byPost(const FontOf& t, const char* name) { // the names in the table "post", version 2
    if (t.postLen < 34 || be32(t.d + t.post) != 0x20000) return 0;
    const uint32_t n = be16(t.d + t.post + 32);
    const uint8_t *p = t.d + t.post + 34 + n * 2, *end = t.d + t.post + t.postLen;
    const size_t len = strlen(name);
    for (uint32_t k = 258; p < end; k++) {
        const size_t have = *p++;
        if (have > static_cast<size_t>(end - p)) break;
        if (have == len && !memcmp(p, name, len)) { for (uint32_t i = 0; i < n; i++) if (be16(t.d + t.post + 34 + i * 2) == k) return static_cast<int>(i); return 0; }
        p += have;
    }
    return 0;
}

// ---- CFF ----
bool indexAt(const FontOf& t, uint32_t at, Index* x, uint32_t* after) {
    *x = {};
    if (at + 2 > t.n) return false;
    x->count = be16(t.d + at);
    if (!x->count) { *after = at + 2; return true; }
    if (at + 3 > t.n) return false;
    x->size = t.d[at + 2];
    x->at = at + 3;
    if (x->size < 1 || x->size > 4 || (x->count + 1) * x->size > t.n - x->at) return false;
    x->data = x->at + (x->count + 1) * x->size - 1;
    uint32_t end = 0;
    for (int k = 0; k < x->size; k++) end = end << 8 | t.d[x->at + x->count * x->size + static_cast<uint32_t>(k)];
    if (end > t.n - x->data) return false;
    *after = x->data + end;
    return true;
}
Piece pieceOf(const FontOf& t, const Index& x, int i) {
    if (i < 0 || static_cast<uint32_t>(i) >= x.count) return {nullptr, 0};
    uint32_t v[2] = {0, 0};
    for (uint32_t j = 0; j < 2; j++) for (uint32_t k = 0; k < x.size; k++) v[j] = v[j] << 8 | t.d[x.at + (static_cast<uint32_t>(i) + j) * x.size + k];
    if (v[0] < 1 || v[1] < v[0] || v[1] > t.n - x.data) return {nullptr, 0};
    return {t.d + x.data + v[0], v[1] - v[0]};
}
// Goes through a DICT; `use` gets the operator (12 x: 1200 + x) and its numbers.
template <typename T> void dictOf(Piece p, T use) {
    F v[48];
    int n = 0;
    const uint8_t *d = p.d, *end = p.d + p.n;
    while (d < end) {
        const int c = *d++;
        F x = 0;
        if (c <= 21) { int op = c; if (c == 12) { if (d >= end) return; op = 1200 + *d++; } for (int i = n; i < 48; i++) v[i] = 0; use(op, v, n); n = 0; continue; }
        if (c >= 32 && c <= 246) x = static_cast<F>(c - 139);
        else if (c >= 247 && c <= 250) { if (d >= end) return; x = static_cast<F>((c - 247) * 256 + *d++ + 108); }
        else if (c >= 251 && c <= 254) { if (d >= end) return; x = static_cast<F>(-(c - 251) * 256 - *d++ - 108); }
        else if (c == 28) { if (end - d < 2) return; x = static_cast<F>(s16(be16(d))); d += 2; }
        else if (c == 29) { if (end - d < 4) return; x = static_cast<F>(static_cast<int32_t>(be32(d))); if (n < 48) { v[n++] = x; } d += 4; continue; }
        else if (c == 30) {
            char t[40];
            int k = 0;
            for (bool on = true; on && d < end;) { const int b = *d++; for (int s = 4; s >= 0; s -= 4) { const int q = b >> s & 15; if (q == 15) { on = false; break; } if (k < 36) { if (q < 10) t[k++] = static_cast<char>('0' + q); else if (q == 10) t[k++] = '.'; else if (q == 11) t[k++] = 'E'; else if (q == 12) { t[k++] = 'E'; t[k++] = '-'; } else if (q == 14) t[k++] = '-'; } } }
            t[k] = '\0';
            const char* q = t;
            char z[44];
            if (t[0] == '.') { z[0] = '0'; memcpy(z + 1, t, static_cast<size_t>(k) + 1); q = z; } else if (t[0] == '-' && t[1] == '.') { z[0] = '-'; z[1] = '0'; memcpy(z + 2, t + 1, static_cast<size_t>(k)); q = z; }
            ::number(q, &x);
        } else continue;
        if (n < 48) v[n++] = x;
    }
}
uint32_t placeOf(F v) { return v < 0 ? 0 : static_cast<uint32_t>(v); }
void privateOf(FontOf& t, FontOf::Private& p, uint32_t size, uint32_t at) {
    if (at >= t.n || size > t.n - at) return;
    uint32_t local = 0;
    dictOf({t.d + at, size}, [&](int op, const F* v, int) { if (op == 19) local = placeOf(v[0]); else if (op == 20) p.normal = v[0]; else if (op == 21) p.usual = v[0]; });
    uint32_t after;
    if (local && local < t.n - at) indexAt(t, at + local, &p.local, &after);
}
bool openCff(FontOf& t) {
    if (t.n < 4 || t.d[0] != 1) return false;
    Index name, top;
    uint32_t at = t.d[2];
    if (!indexAt(t, at, &name, &at) || !indexAt(t, at, &top, &at) || !indexAt(t, at, &t.names, &at) || !indexAt(t, at, &t.global, &at)) return false;
    uint32_t chars = 0, size = 0, priv = 0, array = 0;
    Mat m = {0.001f, 0, 0, 0.001f, 0, 0};
    bool own = false;
    dictOf(pieceOf(t, top, 0), [&](int op, const F* v, int n) {
        if (op == 15) t.charset = placeOf(v[0]); else if (op == 16) t.encoding = placeOf(v[0]); else if (op == 17) chars = placeOf(v[0]);
        else if (op == 18) { size = placeOf(v[0]); priv = placeOf(v[1]); } else if (op == 1230) t.cid = true; else if (op == 1236) array = placeOf(v[0]); else if (op == 1237) t.select = placeOf(v[0]);
        else if (op == 1207 && n == 6) { m = {v[0], v[1], v[2], v[3], v[4], v[5]}; own = true; }
    });
    if (!chars || !indexAt(t, chars, &t.chars, &at)) return false;
    t.glyphs = static_cast<int>(t.chars.count);
    t.m = {m.a * 1000, m.b * 1000, m.c * 1000, m.d * 1000, m.e * 1000, m.f * 1000};
    t.privs = 1;
    t.priv[0].m = SAME;
    if (t.cid && array) {
        Index list;
        if (!indexAt(t, array, &list, &at)) return false;
        t.privs = list.count > 64 ? 64 : static_cast<int>(list.count);
        for (int i = 0; i < t.privs; i++) {
            FontOf::Private& p = t.priv[i];
            p.m = SAME;
            uint32_t s = 0, w = 0;
            dictOf(pieceOf(t, list, i), [&](int op, const F* v, int n) { if (op == 18) { s = placeOf(v[0]); w = placeOf(v[1]); } else if (op == 1207 && n == 6) p.m = own ? Mat{v[0], v[1], v[2], v[3], v[4], v[5]} : Mat{v[0] * 1000, v[1] * 1000, v[2] * 1000, v[3] * 1000, v[4] * 1000, v[5] * 1000}; });
            privateOf(t, p, s, w);
        }
    } else privateOf(t, t.priv[0], size, priv);
    return true;
}
int fontPart(const FontOf& t, int id) { // which of the fonts inside
    if (!t.cid || !t.select || t.select >= t.n) return 0;
    const uint8_t *p = t.d + t.select, *end = t.d + t.n;
    if (p[0] == 0) return p + 1 + id < end ? p[1 + id] : 0;
    if (p[0] != 3 || end - p < 5) return 0;
    const uint32_t n = be16(p + 1);
    for (uint32_t i = 0; i < n && p + 8 + i * 3 <= end; i++) if (static_cast<uint32_t>(id) >= be16(p + 3 + i * 3) && static_cast<uint32_t>(id) < be16(p + 6 + i * 3)) return p[5 + i * 3];
    return 0;
}
int nameIndex(const FontOf& t, int id) { // SID or CID of an outline
    if (!id) return 0;
    if (t.charset < 3) return t.charset == 0 ? id : -1;
    if (t.charset >= t.n) return -1;
    const uint8_t *p = t.d + t.charset, *end = t.d + t.n;
    const int how = *p++;
    if (how == 0) { p += (id - 1) * 2; return p + 2 <= end ? static_cast<int>(be16(p)) : -1; }
    const int step = how == 1 ? 3 : 4;
    for (int at = 1; at < t.glyphs && end - p >= step; p += step) { const int first = static_cast<int>(be16(p)), n = (how == 1 ? p[2] : static_cast<int>(be16(p + 2))) + 1; if (id < at + n) return first + id - at; at += n; }
    return -1;
}
bool nameIs(const FontOf& t, int sid, const char* name) {
    if (sid < 1) return false;
    if (sid <= CFF_NAMES) return same(nameAt(sid - 1), name);
    if (sid >= 266 && sid <= 268) return same(name, sid == 266 ? "ff" : sid == 267 ? "ffi" : "ffl");
    if (sid < 391) return false;        // the rest is small capitals and the like
    const Piece p = pieceOf(t, t.names, sid - 391);
    return p.d && p.n == strlen(name) && !memcmp(p.d, name, p.n);
}
int byName(const FontOf& t, const char* name) { // -1: not there
    if (!name) return -1;
    if (t.kind == FILE_ONE) { for (int i = 0; i < t.glyphs; i++) if (same(t.list[i].name, name)) return i; return -1; }
    if (t.kind != FILE_CFF || t.cid) return -1;
    if (t.charset >= 3 && t.charset < t.n) { // in one go
        const uint8_t *p = t.d + t.charset, *end = t.d + t.n;
        const int how = *p++, step = how == 0 ? 2 : how == 1 ? 3 : 4;
        for (int at = 1; at < t.glyphs && end - p >= step; p += step) {
            const int first = static_cast<int>(be16(p)), n = how == 0 ? 1 : (how == 1 ? p[2] : static_cast<int>(be16(p + 2))) + 1;
            for (int k = 0; k < n && at + k < t.glyphs; k++) if (nameIs(t, first + k, name)) return at + k;
            at += n;
        }
        return same(name, ".notdef") ? 0 : -1;
    }
    for (int i = 1; i < t.glyphs; i++) if (nameIs(t, nameIndex(t, i), name)) return i;
    return -1;
}
void cffCodes(const FontOf& t, uint16_t gid[256]) { // its own encoding
    for (int i = 0; i < 256; i++) gid[i] = 0;
    if (t.encoding < 2) { for (int i = 0; i < 256; i++) if (STANDARD_CODE[i]) { const int g = byName(t, nameOf(STANDARD_CODE[i])); if (g > 0) gid[i] = static_cast<uint16_t>(g); } return; }
    if (t.encoding + 2 > t.n) return;
    const uint8_t *p = t.d + t.encoding, *end = t.d + t.n;
    const int how = *p++, n = *p++;
    int g = 1;
    if ((how & 127) == 0) for (int i = 0; i < n && p < end; i++) gid[*p++] = static_cast<uint16_t>(g++);
    else for (int i = 0; i < n && end - p >= 2; i++, p += 2) for (int k = 0; k <= p[1]; k++) { if (p[0] + k < 256) gid[p[0] + k] = static_cast<uint16_t>(g); g++; }
}

// Runs the outline programs of both kinds.
struct Runner {
    const FontOf& t;
    Maker& out;
    const FontOf::Private* p;
    F v[64];
    int n, hints, work;
    bool seen, done;            // seen: the width had its turn
    F wide;
    Pt at;
    // Type 1
    F ps[32];
    int psn;
    bool bending;
    Pt bend[8];
    int bends;
    F left;

    void by(F x, F y) { at.x += x; at.y += y; }
    void line(F x, F y) { by(x, y); out.line(at); }
    void curve(F a, F b, F c, F d, F e, F f) { const Pt q = {at.x + a, at.y + b}, r = {q.x + c, q.y + d}; at = {r.x + e, r.y + f}; out.curve(q, r, at); }
    void width(bool odd) { if (!seen) { seen = true; if (odd) { wide = p->usual + v[0]; for (int i = 1; i < n; i++) v[i - 1] = v[i]; n--; } else wide = p->normal; } }
    static int bias(uint32_t c) { return c < 1240 ? 107 : c < 33900 ? 1131 : 32768; }

    void two(Piece code, int depth) { // Type 2
        const uint8_t *d = code.d, *end = d + code.n;
        while (d < end && !done) {
            if (++work > 200000) { done = true; return; }
            const int c = *d++;
            if (c >= 32 || c == 28) {
                F x;
                if (c == 28) { if (end - d < 2) return; x = static_cast<F>(s16(be16(d))); d += 2; }
                else if (c <= 246) x = static_cast<F>(c - 139);
                else if (c <= 250) { if (d >= end) return; x = static_cast<F>((c - 247) * 256 + *d++ + 108); }
                else if (c <= 254) { if (d >= end) return; x = static_cast<F>(-(c - 251) * 256 - *d++ - 108); }
                else { if (end - d < 4) return; x = static_cast<F>(static_cast<int32_t>(be32(d))) / 65536; d += 4; }
                if (n < 64) v[n++] = x;
                continue;
            }
            for (int i = n; i < 64; i++) v[i] = 0;
            int i = 0;
            switch (c) {
                case 1: case 3: case 18: case 23: width(n & 1); hints += n / 2; n = 0; break;
                case 19: case 20: width(n & 1); hints += n / 2; n = 0; d += (hints + 7) / 8; break;
                case 21: width(n > 2); by(v[0], v[1]); out.move(at); n = 0; break;
                case 22: width(n > 1); by(v[0], 0); out.move(at); n = 0; break;
                case 4: width(n > 1); by(0, v[0]); out.move(at); n = 0; break;
                case 5: for (; i + 1 < n; i += 2) line(v[i], v[i + 1]); n = 0; break;
                case 6: case 7: for (bool flat = c == 6; i < n; i++, flat = !flat) line(flat ? v[i] : 0, flat ? 0 : v[i]); n = 0; break;
                case 8: for (; i + 5 < n; i += 6) curve(v[i], v[i + 1], v[i + 2], v[i + 3], v[i + 4], v[i + 5]); n = 0; break;
                case 24: for (; i + 7 < n; i += 6) curve(v[i], v[i + 1], v[i + 2], v[i + 3], v[i + 4], v[i + 5]); line(v[i], v[i + 1]); n = 0; break;
                case 25: for (; i + 7 < n; i += 2) line(v[i], v[i + 1]); curve(v[i], v[i + 1], v[i + 2], v[i + 3], v[i + 4], v[i + 5]); n = 0; break;
                case 26: { F x = 0; if (n & 1) x = v[i++]; for (; i + 3 < n; i += 4) { curve(x, v[i], v[i + 1], v[i + 2], 0, v[i + 3]); x = 0; } n = 0; break; }
                case 27: { F y = 0; if (n & 1) y = v[i++]; for (; i + 3 < n; i += 4) { curve(v[i], y, v[i + 1], v[i + 2], v[i + 3], 0); y = 0; } n = 0; break; }
                case 30: case 31:
                    for (bool flat = c == 31; i + 3 < n; i += 4, flat = !flat) {
                        const F last = n - i == 5 ? v[i + 4] : 0;
                        if (flat) curve(v[i], 0, v[i + 1], v[i + 2], last, v[i + 3]); else curve(0, v[i], v[i + 1], v[i + 2], v[i + 3], last);
                    }
                    n = 0; break;
                case 10: case 29: {
                    if (!n || depth > 10) { done = true; return; }
                    const Index& x = c == 10 ? p->local : t.global;
                    const int k = static_cast<int>(v[--n]) + bias(x.count);
                    const Piece q = pieceOf(t, x, k);
                    if (!q.d) { done = true; return; }
                    two(q, depth + 1);
                    break;
                }
                case 11: return;
                case 14: {
                    width(n == 1 || n == 5);
                    out.close();
                    if (n >= 4 && depth < 10) { // a letter and its accent
                        const Pt move = {v[0], v[1]};
                        const int base = byName(t, nameOf(STANDARD_CODE[static_cast<int>(v[2]) & 255])), top = byName(t, nameOf(STANDARD_CODE[static_cast<int>(v[3]) & 255]));
                        const F keep = wide;
                        for (int k = 0; k < 2; k++) { n = 0; hints = 0; seen = true; done = false; at = k ? move : Pt{0, 0}; const Piece q = pieceOf(t, t.chars, k ? top : base); if (q.d) two(q, 11); out.close(); }
                        wide = keep;
                    }
                    done = true;
                    return;
                }
                case 12: {
                    if (d >= end) return;
                    const int e = *d++;
                    if (e == 35) { curve(v[0], v[1], v[2], v[3], v[4], v[5]); curve(v[6], v[7], v[8], v[9], v[10], v[11]); n = 0; }
                    else if (e == 34) { curve(v[0], 0, v[1], v[2], v[3], 0); curve(v[4], 0, v[5], -v[2], v[6], 0); n = 0; }
                    else if (e == 36) { curve(v[0], v[1], v[2], v[3], v[4], 0); curve(v[5], 0, v[6], v[7], v[8], -(v[1] + v[3] + v[7])); n = 0; }
                    else if (e == 37) {
                        const F x = v[0] + v[2] + v[4] + v[6] + v[8], y = v[1] + v[3] + v[5] + v[7] + v[9];
                        curve(v[0], v[1], v[2], v[3], v[4], v[5]);
                        if (absOf(x) > absOf(y)) curve(v[6], v[7], v[8], v[9], v[10], -y); else curve(v[6], v[7], v[8], v[9], -x, v[10]);
                        n = 0;
                    } else if (n >= 1 && (e == 9 || e == 14)) v[n - 1] = e == 9 ? absOf(v[n - 1]) : -v[n - 1];
                    else if (n >= 2 && (e == 10 || e == 11 || e == 12 || e == 24)) { const F a = v[n - 2], b = v[n - 1]; v[n-- - 2] = e == 10 ? a + b : e == 11 ? a - b : e == 24 ? a * b : b != 0 ? a / b : 0; }
                    else if (e == 18 && n) n--;
                    else n = 0;
                    break;
                }
                default: n = 0;
            }
        }
    }
    void one(Piece code, int depth) { // Type 1
        uint8_t* open = static_cast<uint8_t*>(kmallocAny(code.n + 1u));
        if (!open) { done = true; return; }
        uint32_t len = code.n;
        uint16_t r = 4330;
        if (t.skip >= 0) { for (uint32_t i = 0; i < code.n; i++) { open[i] = static_cast<uint8_t>(code.d[i] ^ r >> 8); r = static_cast<uint16_t>(static_cast<uint32_t>(code.d[i] + r) * 52845u + 22719); } }
        else memcpy(open, code.d, code.n);
        const uint8_t *d = open + (t.skip > 0 ? (static_cast<uint32_t>(t.skip) < len ? static_cast<uint32_t>(t.skip) : len) : 0), *end = open + len;
        while (d < end && !done) {
            if (++work > 200000) { done = true; break; }
            const int c = *d++;
            if (c >= 32) {
                F x;
                if (c <= 246) x = static_cast<F>(c - 139);
                else if (c <= 250) { if (d >= end) break; x = static_cast<F>((c - 247) * 256 + *d++ + 108); }
                else if (c <= 254) { if (d >= end) break; x = static_cast<F>(-(c - 251) * 256 - *d++ - 108); }
                else { if (end - d < 4) break; x = static_cast<F>(static_cast<int32_t>(be32(d))); d += 4; }
                if (n < 64) v[n++] = x;
                continue;
            }
            for (int i = n; i < 64; i++) v[i] = 0;
            auto go = [&](F x, F y) { by(x, y); if (bending) { if (bends < 8) bend[bends++] = at; } else out.move(at); };
            if (c == 11) break;
            switch (c) {
                case 13: left = v[0]; if (!seen) wide = v[1]; seen = true; at = {at.x + v[0], at.y}; n = 0; break;
                case 9: out.close(); n = 0; break;
                case 5: line(v[0], v[1]); n = 0; break;
                case 6: line(v[0], 0); n = 0; break;
                case 7: line(0, v[0]); n = 0; break;
                case 8: curve(v[0], v[1], v[2], v[3], v[4], v[5]); n = 0; break;
                case 30: curve(0, v[0], v[1], v[2], v[3], 0); n = 0; break;
                case 31: curve(v[0], 0, v[1], v[2], 0, v[3]); n = 0; break;
                case 21: go(v[0], v[1]); n = 0; break;
                case 22: go(v[0], 0); n = 0; break;
                case 4: go(0, v[0]); n = 0; break;
                case 14: out.close(); done = true; break;
                case 10: {
                    const int k = n ? static_cast<int>(v[--n]) : -1;
                    if (k < 0 || k >= t.subrs || depth > 10 || !t.subr[k].d) { done = true; break; }
                    one(t.subr[k], depth + 1);
                    break;
                }
                case 12: {
                    if (d >= end) break;
                    const int e = *d++;
                    if (e == 12) { if (n >= 2) { v[n - 2] = v[n - 1] != 0 ? v[n - 2] / v[n - 1] : 0; n--; } }
                    else if (e == 7) { left = v[0]; if (!seen) wide = v[2]; seen = true; at = {at.x + v[0], at.y + v[1]}; n = 0; }
                    else if (e == 6) { // a letter and its accent
                        const Pt move = {left - v[0] + v[1], v[2]};
                        const int base = byName(t, nameOf(STANDARD_CODE[static_cast<int>(v[3]) & 255])), top = byName(t, nameOf(STANDARD_CODE[static_cast<int>(v[4]) & 255]));
                        const F l = left;
                        (void)l;
                        for (int k = 0; k < 2 && depth < 10; k++) { const int g = k ? top : base; n = 0; done = false; at = k ? move : Pt{0, 0}; if (g >= 0) one(t.list[g].code, 11); out.close(); }
                        done = true;
                    } else if (e == 16) {
                        const int what = n ? static_cast<int>(v[--n]) : -1;
                        int many = n ? static_cast<int>(v[--n]) : 0;
                        if (many < 0 || many > n) many = n;
                        psn = 0;
                        if (what == 1) { bending = true; bends = 0; n -= many; }
                        else if (what == 2) n -= many;
                        else if (what == 0) {
                            if (bends >= 7) { out.curve(bend[1], bend[2], bend[3]); out.curve(bend[4], bend[5], bend[6]); }
                            bending = false;
                            ps[psn++] = v[n - 1 >= 0 ? n - 1 : 0]; ps[psn++] = v[n - 2 >= 0 ? n - 2 : 0];
                            n -= many;
                        } else if (what == 3) { ps[psn++] = 3; n -= many; }
                        else for (int k = 0; k < many && psn < 32; k++) ps[psn++] = v[--n];
                    } else if (e == 17) { if (n < 64) v[n++] = psn ? ps[--psn] : 0; }
                    else if (e == 33) { n = 0; }
                    else n = 0;
                    break;
                }
                default: n = 0;
            }
        }
        kfree(open);
    }
};

// ---- Type 1 files ----
struct Words { // in the text of a Type 1 font
    const uint8_t* d;
    uint32_t n, at;
    bool next(const char** s, uint32_t* len) { // a word, or one of [ ] { } ( ) or /name
        while (at < n && (isSpace(d[at]) || d[at] == '%')) { if (d[at] == '%') while (at < n && d[at] != '\n' && d[at] != '\r') at++; else at++; }
        if (at >= n) return false;
        const uint32_t from = at++;
        if (d[from] == '(') { int deep = 1; while (at < n && deep) { if (d[at] == '(') deep++; else if (d[at] == ')') deep--; at++; } }
        else if (!isDelim(d[from]) || d[from] == '/') while (at < n && !isSpace(d[at]) && !isDelim(d[at])) at++;
        *s = reinterpret_cast<const char*>(d + from); *len = at - from;
        return true;
    }
};
bool wordIs(const char* s, uint32_t n, const char* t) { return strlen(t) == n && !memcmp(s, t, n); }
int wordNumber(const char* s, uint32_t n) { int v = 0; bool minus = n && s[0] == '-'; for (uint32_t i = minus ? 1 : 0; i < n && isDigit(s[i]) && v < 100000000; i++) v = v * 10 + s[i] - '0'; return minus ? -v : v; }
bool openOne(FontOf& t) {
    // The parts of a PFB file have marks between them.
    if (t.n > 6 && t.d[0] == 0x80) {
        uint32_t to = 0, at = 0;
        uint8_t* w = reinterpret_cast<uint8_t*>(t.own.data);
        while (at + 6 <= t.n && t.d[at] == 0x80 && t.d[at + 1] != 3) {
            uint32_t len = static_cast<uint32_t>(t.d[at + 2] | t.d[at + 3] << 8 | t.d[at + 4] << 16) | static_cast<uint32_t>(t.d[at + 5]) << 24;
            at += 6;
            if (len > t.n - at) len = t.n - at;
            memmove(w + to, t.d + at, len);
            to += len; at += len;
        }
        t.n = to;
    }
    const uint32_t mark = static_cast<uint32_t>(findBytes(t.d, t.n, 0, "eexec"));
    if (mark == t.n) return false;
    t.m = SAME;
    Words w = {t.d, mark, 0};
    const char* s;
    uint32_t len;
    while (w.next(&s, &len)) {
        if (wordIs(s, len, "/FontMatrix")) {
            F v[6];
            int k = 0;
            while (w.at < w.n && t.d[w.at] != '[' && t.d[w.at] != '{') w.at++;
            w.at++;
            while (k < 6 && w.next(&s, &len)) { char b[40]; const char* q = b; copyText(b, len + 1 < 40 ? len + 1 : 40, s); char z[44]; if (b[0] == '.') { z[0] = '0'; copyText(z + 1, 40, b); q = z; } else if (b[0] == '-' && b[1] == '.') { z[0] = '-'; z[1] = '0'; copyText(z + 2, 40, b + 1); q = z; } if (!::number(q, &v[k])) break; k++; }
            if (k == 6 && v[0] != 0) t.m = {v[0] * 1000, v[1] * 1000, v[2] * 1000, v[3] * 1000, v[4] * 1000, v[5] * 1000};
        } else if (wordIs(s, len, "/Encoding")) {
            const uint32_t back = w.at;
            if (w.next(&s, &len) && wordIs(s, len, "StandardEncoding")) { for (int i = 0; i < 256; i++) t.builtin[i] = nameOf(STANDARD_CODE[i]); continue; }
            w.at = back;
            while (w.next(&s, &len) && !wordIs(s, len, "def") && !wordIs(s, len, "readonly")) if (wordIs(s, len, "dup")) {
                if (!w.next(&s, &len)) break;
                const int c = len > 2 && s[0] == '8' && s[1] == '#' ? (len > 4 ? (s[2] - '0') * 64 + (s[3] - '0') * 8 + s[4] - '0' : wordNumber(s + 2, len - 2)) : wordNumber(s, len);
                if (!w.next(&s, &len)) break;
                if (s[0] == '/' && c >= 0 && c < 256) t.builtin[c] = t.arena.copy(s + 1, len - 1);
            }
        }
    }
    uint32_t from = mark + 5;
    while (from < t.n && isSpace(t.d[from])) from++;
    if (from + 8 > t.n) return false;
    bool hex = true;
    for (uint32_t i = 0; i < 4; i++) if (hexOf(t.d[from + i]) < 0) hex = false;
    t.clear = static_cast<uint8_t*>(kmallocAny(t.n - from + 1));
    if (!t.clear) return false;
    uint16_t r = 55665;
    int hold = -1;
    for (uint32_t i = from; i < t.n; i++) {
        int c = t.d[i];
        if (hex) { const int v = hexOf(c); if (v < 0) { if (isSpace(c)) continue; break; } if (hold < 0) { hold = v; continue; } c = hold << 4 | v; hold = -1; }
        t.clear[t.clearLen++] = static_cast<uint8_t>(c ^ r >> 8);
        r = static_cast<uint16_t>(static_cast<uint32_t>(c + r) * 52845u + 22719);
    }
    Words x = {t.clear, t.clearLen, t.clearLen < 4 ? t.clearLen : 4};
    t.skip = 4;
    List<Glyph1> list;
    bool chars = false;
    int last = -1;
    const char* name = nullptr;
    uint32_t nameLen = 0;
    while (x.next(&s, &len)) {
        if (wordIs(s, len, "/lenIV")) { if (x.next(&s, &len)) t.skip = wordNumber(s, len); }
        else if (wordIs(s, len, "/Subrs") && !t.subr) {
            if (!x.next(&s, &len)) break;
            t.subrs = wordNumber(s, len);
            if (t.subrs < 0 || t.subrs > 65535) t.subrs = 0;
            t.subr = static_cast<Piece*>(t.arena.get(static_cast<size_t>(t.subrs) * sizeof(Piece) + 1));
            if (!t.subr) t.subrs = 0;
        } else if (wordIs(s, len, "/CharStrings")) chars = true;
        else if (s[0] == '/') { name = s + 1; nameLen = len - 1; last = -1; }
        else if (isDigit(s[0])) {
            // "dup 5 12 RD ...", "/A 12 RD ...": the bytes start one space after the word
            const int v = wordNumber(s, len);
            const uint32_t back = x.at;
            const char* o;
            uint32_t ol;
            if (!x.next(&o, &ol)) break;
            if (isDigit(o[0])) { last = v; x.at = back; continue; }
            if ((wordIs(o, ol, "RD") || wordIs(o, ol, "-|") || (ol && ol < 12 && !wordIs(o, ol, "def") && !wordIs(o, ol, "array") && !wordIs(o, ol, "dict") && !wordIs(o, ol, "dup") && !wordIs(o, ol, "ND") && !wordIs(o, ol, "|-") && !wordIs(o, ol, "NP") && !wordIs(o, ol, "put") && ((chars && name) || last >= 0) && o[0] != '/' && o[0] != '{' && o[0] != '[' && o[0] != ']' && o[0] != '}')) && x.at + 1 + static_cast<uint32_t>(v) <= x.n) {
                const Piece p = {t.clear + x.at + 1, static_cast<uint32_t>(v)};
                x.at += 1 + static_cast<uint32_t>(v);
                if (chars && name) { if (Glyph1* g = list.add()) { g->name = t.arena.copy(name, nameLen); g->code = p; if (!g->name) g->name = ""; } name = nullptr; }
                else if (last >= 0 && last < t.subrs) t.subr[last] = p;
                last = -1;
            } else x.at = back;
        } else if (chars && wordIs(s, len, "end") && list.n) break;
    }
    t.list = list.at;
    t.glyphs = list.n;
    return list.n > 0;
}

Outline* outlineOf(FontOf& t, int id) {
    if (id < 0 || id >= t.glyphs || !t.cache) return nullptr;
    if (t.cache[id]) return t.cache[id];
    Maker k = {};
    F wide = 0;
    Mat m = SAME;
    if (t.kind == FILE_TRUE) {
        const F s = 1000.0f / static_cast<F>(t.em);
        m = {s, 0, 0, s, 0, 0};
        trueGlyph(t, id, SAME, k, 0);
        if (t.metrics > 0) { const uint32_t at = static_cast<uint32_t>(id < t.metrics ? id : t.metrics - 1) * 4; if (at + 2 <= t.hmtxLen) wide = static_cast<F>(be16(t.d + t.hmtx + at)); }
    } else {
        Runner r = {t, k, &t.priv[0], {}, 0, 0, 0, false, false, 0, {0, 0}, {}, 0, false, {}, 0, 0};
        m = t.m;
        if (t.kind == FILE_CFF) {
            const int part = fontPart(t, id);
            r.p = &t.priv[part < t.privs ? part : 0];
            m = times(t.m, r.p->m);
            const Piece code = pieceOf(t, t.chars, id);
            if (code.d) r.two(code, 0);
        } else r.one(t.list[id].code, 0);
        wide = r.wide;
    }
    k.close();
    Outline* o = static_cast<Outline*>(t.arena.get(sizeof(Outline) + static_cast<size_t>(k.s.n) * sizeof(Step)));
    if (o) {
        o->n = k.s.n;
        o->wide = wide * m.a;
        for (int i = 0; i < k.s.n; i++) { const Step& s = k.s.at[i]; o->s[i] = {s.op, on(m, s.a), on(m, s.b), on(m, s.c)}; }
    }
    k.s.release();
    t.cache[id] = o;
    return o;
}

void closeFile(FontOf* t) {
    if (!t) return;
    t->own.release();
    kfree(t->cache); kfree(t->clear); kfree(t->list);
    t->arena.release();
    kfree(t);
}
FontOf* openFile(Pdf& f, const Obj& about) { // about: the FontDescriptor
    const Obj* s = &get(f, about, "FontFile2");
    if (s->kind != STREAM) s = &get(f, about, "FontFile3");
    if (s->kind != STREAM) s = &get(f, about, "FontFile");
    if (s->kind != STREAM) return nullptr;
    FontOf* t = static_cast<FontOf*>(kmallocAny(sizeof(FontOf)));
    if (!t) return nullptr;
    memset(static_cast<void*>(t), 0, sizeof(FontOf));
    t->arena.limit = 64u << 20;
    unpack(f, *s, t->own);
    t->d = reinterpret_cast<const uint8_t*>(t->own.text());
    t->n = static_cast<uint32_t>(t->own.len);
    t->m = SAME;
    bool ok = false;
    // What it is tells its beginning; the documents are not always right about it.
    if (t->n > 4 && (!memcmp(t->d, "\0\1\0\0", 4) || !memcmp(t->d, "true", 4) || !memcmp(t->d, "ttcf", 4) || !memcmp(t->d, "OTTO", 4))) {
        ok = tables(*t);
        if (ok && t->global.count) { // an OpenType font with CFF outlines
            const uint32_t at = t->global.at, len = t->global.count;
            t->d += at; t->n = len;
            t->global = {};
            t->cmap = t->post = t->glyf = 0; t->cmapLen = t->postLen = 0;
            t->kind = FILE_CFF;
            ok = openCff(*t);
        } else { t->kind = FILE_TRUE; ok = ok && t->glyf && t->loca; }
    } else if (t->n > 4 && t->d[0] == 1 && t->d[1] < 10 && t->d[2] < 32) { t->kind = FILE_CFF; ok = openCff(*t); }
    else { t->kind = FILE_ONE; ok = openOne(*t); }
    if (ok && t->glyphs > 0 && t->glyphs <= 65536) { t->cache = static_cast<Outline**>(kmallocAny(static_cast<size_t>(t->glyphs) * sizeof(Outline*))); if (t->cache) memset(static_cast<void*>(t->cache), 0, static_cast<size_t>(t->glyphs) * sizeof(Outline*)); }
    if (!t->cache) { closeFile(t); return nullptr; }
    return t;
}

// ---- Character maps ----
uint32_t codeOf(const Obj& o) { uint32_t v = 0; for (uint32_t i = 0; i < o.n && i < 4; i++) v = v << 8 | static_cast<uint8_t>(o.s[i]); return v; }
void lettersOf(const Obj& o, Span& s) { // UTF-16 texts
    uint32_t v[4] = {};
    int k = 0;
    for (uint32_t i = 0; i + 1 < o.n && k < 4; i += 2) { uint32_t c = be16(reinterpret_cast<const uint8_t*>(o.s) + i); if (c >= 0xD800 && c < 0xDC00 && i + 3 < o.n) { c = 0x10000 + ((c & 0x3FF) << 10) + (be16(reinterpret_cast<const uint8_t*>(o.s) + i + 2) & 0x3FF); i += 2; } v[k++] = c; }
    if (o.n == 1) v[0] = static_cast<uint8_t>(o.s[0]);
    s.to = v[0]; s.more[0] = static_cast<uint16_t>(v[1] > 0xFFFF ? 0 : v[1]); s.more[1] = static_cast<uint16_t>(v[2] > 0xFFFF ? 0 : v[2]);
}
void readMap(Pdf& f, const Obj& stream, List<Span>& out, bool letters, List<Span>* sizes) {
    Buffer b;
    if (!unpack(f, stream, b)) { b.release(); return; }
    Arena own;
    own.limit = 32u << 20;
    Lex x = lexOf(f, reinterpret_cast<const uint8_t*>(b.text()), b.len, 0);
    x.arena = &own;
    x.refs = false;
    Obj v[3] = {NONE, NONE, NONE};
    int mode = 0, k = 0;                // 1 char, 2 range, 3 how many bytes
    while (out.n < 200000) {
        const Obj o = x.next();
        if (o.kind == END) break;
        if (o.kind == OP) {
            k = 0;
            mode = same(o.s, letters ? "beginbfchar" : "begincidchar") ? 1 : same(o.s, letters ? "beginbfrange" : "begincidrange") ? 2 : same(o.s, "begincodespacerange") ? 3 : 0;
            continue;
        }
        if (!mode) continue;
        v[k++] = o;
        if (k < (mode == 2 ? 3 : 2)) continue;
        k = 0;
        Span s = {codeOf(v[0]), mode == 1 ? codeOf(v[0]) : codeOf(v[1]), 0, static_cast<uint8_t>(v[0].n), {0, 0}};
        if (v[0].kind != STR || s.hi < s.lo) continue;
        if (mode == 3) { if (sizes) if (Span* q = sizes->add()) *q = s; continue; }
        const Obj& to = v[mode == 1 ? 1 : 2];
        if (to.kind == ARR) {
            for (uint32_t i = 0; i < to.n && s.lo + i <= s.hi; i++) if (to.items[i].kind == STR) { Span one = s; one.lo = one.hi = s.lo + i; lettersOf(to.items[i], one); if (Span* q = out.add()) *q = one; }
            continue;
        }
        if (letters) { if (to.kind != STR) continue; lettersOf(to, s); } else s.to = static_cast<uint32_t>(intOf(to));
        if (Span* q = out.add()) *q = s;
    }
    x.release();
    own.release();
    b.release();
}
const Span* spanOf(const List<Span>& l, uint32_t c) { for (int i = l.n - 1; i >= 0; i--) if (c >= l.at[i].lo && c <= l.at[i].hi) return &l.at[i]; return nullptr; }

// ---- A font of the document ----
int faceOf(const char* name, int flags) {
    int face = 0;
    char t[128];
    copyText(t, sizeof(t), name);
    for (char* c = t; *c; c++) *c = lowerChar(*c);
    if (findText(t, "bold") || findText(t, "black") || findText(t, "heavy") || findText(t, "demi") || flags & 1 << 18) face |= F_BOLD;
    if (findText(t, "italic") || findText(t, "oblique") || flags & 64) face |= F_ITALIC;
    if (findText(t, "courier") || findText(t, "mono") || findText(t, "consol") || flags & 1) face |= F_MONO;
    return face;
}
void fontRelease(PdfFont& p) { closeFile(p.file); p.codes.release(); p.widths.release(); p.letters.release(); p.places.release(); kfree(&p); }
PdfFont* fontOf(Pdf& f, const Obj& d) {
    for (int i = 0; i < f.fonts.n; i++) if (f.fonts.at[i]->dict == &d) return f.fonts.at[i];
    if (!isDict(d) || f.fonts.n > 4000) return nullptr;
    PdfFont* p = static_cast<PdfFont*>(kmallocAny(sizeof(PdfFont)));
    if (!p) return nullptr;
    memset(static_cast<void*>(p), 0, sizeof(PdfFont));
    PdfFont** slot = f.fonts.add();
    if (!slot) { kfree(p); return nullptr; }
    *slot = p;
    p->dict = &d;
    p->m = {0.001f, 0, 0, 0.001f, 0, 0};
    const Obj &kind = get(f, d, "Subtype"), &enc = get(f, d, "Encoding"), &uni = get(f, d, "ToUnicode");
    const Obj* low = is(kind, "Type0") ? &item(f, get(f, d, "DescendantFonts"), 0) : &d;
    if (low->kind == NUL) low = &get(f, d, "DescendantFonts");
    const Obj &about = get(f, *low, "FontDescriptor"), &base = get(f, *low, "BaseFont");
    const char* name = base.kind == NAME ? base.s : "";
    if (strlen(name) > 7 && name[6] == '+') name += 7;
    const int flags = intOf(get(f, about, "Flags"));
    p->face = faceOf(name, flags);
    if (uni.kind == STREAM) readMap(f, uni, p->letters, true, nullptr);
    if (!is(kind, "Type3")) p->file = openFile(f, about);
    FontOf* t = p->file;
    if (is(kind, "Type0")) {
        p->pair = true;
        p->usual = static_cast<F>(numberOf(get(f, *low, "DW"), 1000));
        if (enc.kind == STREAM) { readMap(f, enc, p->codes, false, &p->widths); p->placed = false; p->upright = intOf(get(f, enc, "WMode")) == 1; }
        else { p->two = true; p->upright = enc.kind == NAME && endsWith(enc.s, "-V"); }
        // The ranges of code lengths were kept in `widths` for a moment: they go behind the codes, marked by `more`.
        for (int i = 0; i < p->widths.n; i++) if (Span* q = p->codes.add()) { *q = p->widths.at[i]; q->more[0] = 0xFFFF; }
        p->widths.n = 0;
        const Obj& w = get(f, *low, "W");
        for (uint32_t i = 0; w.kind == ARR && i + 1 < w.n;) {
            const uint32_t a = static_cast<uint32_t>(intOf(item(f, w, i)));
            const Obj& b = item(f, w, i + 1);
            if (b.kind == ARR) { for (uint32_t k = 0; k < b.n; k++) if (Span* q = p->widths.add()) { q->lo = q->hi = a + k; q->to = static_cast<uint32_t>(static_cast<int>(numberOf(item(f, b, k)) * 16)); } i += 2; }
            else { if (Span* q = p->widths.add()) { q->lo = a; q->hi = static_cast<uint32_t>(intOf(b)); q->to = static_cast<uint32_t>(static_cast<int>(numberOf(item(f, w, i + 2)) * 16)); } i += 3; }
        }
        const Obj& map = get(f, *low, "CIDToGIDMap");
        if (map.kind == STREAM) { p->placed = true; unpack(f, map, p->places); }
        return p;
    }
    // One byte for a letter: first what each is called, then where its outline is.
    const bool symbol = findText(name, "Symbol") && !t, ding = (findText(name, "Dingbats") || findText(name, "Wingdings")) && !t;
    const uint16_t* set = nullptr;
    const Obj& from = enc.kind == DICT ? get(f, enc, "BaseEncoding") : enc;
    if (is(from, "WinAnsiEncoding")) set = WIN_CODE; else if (is(from, "MacRomanEncoding")) set = MAC_CODE; else if (is(from, "StandardEncoding")) set = STANDARD_CODE;
    else if (symbol) set = SYMBOL_CODE; else if (!t) set = STANDARD_CODE;
    const bool told = set != nullptr;
    if (!set && enc.kind == DICT && t && t->kind == FILE_TRUE && !(flags & 4)) set = STANDARD_CODE;
    p->dots = ding;
    for (int i = 0; i < 256; i++) { if (set) { p->letter[i] = set[i]; p->name[i] = nullptr; } }
    const Obj& diff = get(f, enc, "Differences");
    for (uint32_t i = 0, c = 0; diff.kind == ARR && i < diff.n; i++) {
        const Obj& o = item(f, diff, i);
        if (o.kind == NUM) c = static_cast<uint32_t>(intOf(o)); else if (o.kind == NAME) { if (c < 256) { p->name[c] = o.s; p->letter[c] = static_cast<uint16_t>(letterOf(o.s)); } c++; }
    }
    if (is(kind, "Type3")) {
        p->drawn = true;
        const Obj& m = get(f, d, "FontMatrix");
        if (m.kind == ARR && m.n >= 6) p->m = {static_cast<F>(numberOf(item(f, m, 0))), static_cast<F>(numberOf(item(f, m, 1))), static_cast<F>(numberOf(item(f, m, 2))), static_cast<F>(numberOf(item(f, m, 3))), static_cast<F>(numberOf(item(f, m, 4))), static_cast<F>(numberOf(item(f, m, 5)))};
        p->procs = &get(f, d, "CharProcs"); p->res = &get(f, d, "Resources");
    } else if (t && t->kind == FILE_TRUE) {
        const uint32_t windows = tableFor(*t, 3, 1), sign = tableFor(*t, 3, 0), mac = tableFor(*t, 1, 0), any = tableFor(*t, 0, -1);
        for (int i = 0; i < 256; i++) {
            const uint32_t c = static_cast<uint32_t>(i), l = p->letter[i];
            int g = 0;
            const bool byLetter = l && (told || p->name[i]) && !(flags & 4 && !p->name[i] && sign);
            if (byLetter) {
                if (windows) g = inTable(*t, windows, l);
                if (!g && any) g = inTable(*t, any, l);
                if (!g && mac) for (uint32_t k = 32; k < 256 && !g; k++) if (MAC_CODE[k] == l) g = inTable(*t, mac, k);
                if (!g) if (const char* n = p->name[i] ? p->name[i] : nameOf(l)) g = byPost(*t, n);
            }
            if (!g && p->name[i] && !l) g = byPost(*t, p->name[i]);
            if (!g && sign) { g = inTable(*t, sign, c); for (uint32_t k = 0xF000; !g && k < 0xF300; k += 0x100) g = inTable(*t, sign, k + c); }
            if (!g && mac && (!l || !byLetter || sign)) g = inTable(*t, mac, c);
            if (!g && !byLetter && windows) { g = inTable(*t, windows, l ? l : WIN_CODE[c]); if (!g) g = inTable(*t, windows, 0xF000 + c); }
            if (!g && !byLetter && any) g = inTable(*t, any, c);
            if (!g && !t->cmap && c < static_cast<uint32_t>(t->glyphs)) g = i; // no table at all
            p->gid[i] = static_cast<uint16_t>(g);
        }
    } else if (t) {
        uint16_t* own = static_cast<uint16_t*>(kmallocAny(512));
        if (own) { if (t->kind == FILE_CFF && !t->cid) cffCodes(*t, own); else for (int i = 0; i < 256; i++) { own[i] = 0; if (t->kind == FILE_ONE && t->builtin[i]) { const int g = byName(*t, t->builtin[i]); own[i] = static_cast<uint16_t>(g < 0 ? 0xFFFF : g); } else if (t->kind == FILE_CFF && i < t->glyphs) own[i] = static_cast<uint16_t>(i); else own[i] = 0xFFFF; } }
        for (int i = 0; i < 256; i++) {
            int g = -1;
            const char* n = p->name[i] ? p->name[i] : told ? nameOf(p->letter[i]) : nullptr;
            if (n) g = byName(*t, n);
            if (g < 0 && p->letter[i] && told) { static const uint16_t TWINS[][2] = {{0xA0, 32}, {0xAD, 45}, {0x2126, 0x3A9}, {0x3A9, 0x2126}, {0x3BC, 0xB5}, {0xB5, 0x3BC}, {0x2206, 0x394}, {0x394, 0x2206}}; for (auto& q : TWINS) if (p->letter[i] == q[0] && g < 0) if (const char* o = nameOf(q[1])) g = byName(*t, o); }
            if (g < 0 && !p->name[i] && own) g = own[i] == 0xFFFF ? -1 : own[i];
            p->gid[i] = static_cast<uint16_t>(g < 0 ? 0xFFFF : g);
            if (!p->letter[i]) {
                if (t->kind == FILE_ONE && t->builtin[i]) p->letter[i] = static_cast<uint16_t>(letterOf(t->builtin[i]));
                else if (t->kind == FILE_CFF && g > 0) { const int sid = nameIndex(*t, g); if (sid > 0 && sid <= CFF_NAMES) p->letter[i] = NAME_LETTER[sid - 1]; else if (sid >= 391) { const Piece q = pieceOf(*t, t->names, sid - 391); char b[64]; if (q.d && q.n < 63) { memcpy(b, q.d, q.n); b[q.n] = '\0'; p->letter[i] = static_cast<uint16_t>(letterOf(b)); } } }
            }
        }
        kfree(own);
    }
    if (!set && t && t->kind == FILE_TRUE) for (int i = 0; i < 256; i++) if (!p->letter[i]) p->letter[i] = WIN_CODE[i];
    // How wide they are.
    const Obj& w = get(f, d, "Widths");
    const int first = intOf(get(f, d, "FirstChar"));
    char small[64];
    copyText(small, sizeof(small), name);
    for (char* c = small; *c; c++) *c = lowerChar(*c);
    const bool serif = findText(small, "times") || findText(small, "serif") || (flags & 2 && !findText(small, "arial") && !findText(small, "helvetica"));
    p->like = p->face & F_MONO ? -1 : serif ? 2 + (p->face & F_BOLD ? 1 : 0) + (p->face & F_ITALIC ? 2 : 0) : p->face & F_BOLD ? 1 : 0;
    p->standard = !t && !p->drawn;
    const F missing = static_cast<F>(numberOf(get(f, about, "MissingWidth"), w.kind == ARR ? 0 : -1));
    for (int i = 0; i < 256; i++) {
        F v = missing;
        if (w.kind == ARR && i >= first && static_cast<uint32_t>(i - first) < w.n) v = static_cast<F>(numberOf(item(f, w, static_cast<uint32_t>(i - first)), -1));
        if (v < 0) {
            const uint32_t l = p->letter[i];
            if (t && p->gid[i] != 0xFFFF) { const Outline* o = outlineOf(*t, p->gid[i]); v = o ? o->wide : 0; }
            else if (p->dots) v = i == 32 ? 278 : 790;
            else if (p->like < 0) v = 600;
            else if (l >= 32 && l < 127 && !symbol) v = STANDARD_WIDTH[p->like][l - 32];
            else if (l) { int step; glyphPath(l, p->face, nullptr, 0, &step); v = static_cast<F>(step) * 1000 / 4096; }
            else v = 0;
        }
        p->wide[i] = v;
    }
    return p;
}

// The next letter of a text. cid: its number; code: as it stands there.
int nextCode(const PdfFont& p, const uint8_t* d, uint32_t n, uint32_t* code, uint32_t* cid) { // returns how many bytes
    if (!p.pair) { *code = *cid = d[0]; return 1; }
    if (p.two || !p.codes.n) { *code = *cid = n > 1 ? be16(d) : d[0]; return n > 1 ? 2 : 1; }
    uint32_t v = 0;
    int size = 0;
    for (uint32_t k = 1; k <= 4 && k <= n && !size; k++) {
        v = v << 8 | d[k - 1];
        for (int i = p.codes.n - 1; i >= 0 && p.codes.at[i].more[0] == 0xFFFF; i--) {
            const Span& s = p.codes.at[i];
            if (s.bytes != k) continue;
            bool in = true;
            for (uint32_t b = 0; b < k; b++) { const uint32_t x = v >> (b * 8) & 255; if (x < (s.lo >> (b * 8) & 255) || x > (s.hi >> (b * 8) & 255)) in = false; }
            if (in) size = static_cast<int>(k);
        }
    }
    if (!size) { size = n > 1 ? 2 : 1; v = n > 1 ? be16(d) : d[0]; }
    *code = v; *cid = 0;
    for (int i = p.codes.n - 1; i >= 0; i--) { const Span& s = p.codes.at[i]; if (s.more[0] != 0xFFFF && s.bytes == size && v >= s.lo && v <= s.hi) { *cid = s.to + v - s.lo; break; } }
    return size;
}
F wideOf(const PdfFont& p, uint32_t cid) { if (!p.pair) return p.wide[cid & 255]; const Span* s = spanOf(p.widths, cid); return s ? static_cast<F>(static_cast<int>(s->to)) / 16 : p.usual; }
int glyphOf(const PdfFont& p, uint32_t cid) { // -1: none
    if (!p.pair) return p.gid[cid & 255] == 0xFFFF ? -1 : p.gid[cid & 255];
    if (p.placed) return cid * 2 + 1 < p.places.len ? static_cast<int>(be16(reinterpret_cast<const uint8_t*>(p.places.data) + cid * 2)) : 0;
    const FontOf* t = p.file;
    if (t && t->kind == FILE_CFF && t->cid) {
        if (t->charset < 3) return static_cast<int>(cid);
        const uint8_t *q = t->d + t->charset, *end = t->d + t->n;
        if (t->charset >= t->n || !cid) return 0;
        const int how = *q++, step = how == 0 ? 2 : how == 1 ? 3 : 4;
        for (int at = 1; at < t->glyphs && end - q >= step; q += step) { const uint32_t first = be16(q), n = how == 0 ? 1 : (how == 1 ? q[2] : be16(q + 2)) + 1; if (cid >= first && cid < first + n) return at + static_cast<int>(cid - first); at += static_cast<int>(n); }
        return 0;
    }
    return static_cast<int>(cid);
}
uint32_t unicodeOf(const PdfFont& p, uint32_t code, uint32_t cid, uint16_t more[2]) {
    more[0] = more[1] = 0;
    if (const Span* s = p.letters.n ? spanOf(p.letters, code) : nullptr) { if (s->lo == s->hi) { more[0] = s->more[0]; more[1] = s->more[1]; } return s->to + code - s->lo; }
    if (!p.pair) return p.letter[code & 255];
    (void)cid;
    return 0;
}
}
