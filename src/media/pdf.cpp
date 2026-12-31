// PDF documents: what is in the file, how it is packed and locked. The letters are in
// pdf_font.inc, drawing in pdf_draw.inc.
#include <crypto.hpp>
#include <heap.hpp>
#include <page.hpp>
#include <pdf.hpp>
#include <pubkey.hpp>
#include <scans.hpp>
#include <shapes.hpp>
#include <string.hpp>
#include <task.hpp>
#include <text.hpp>

namespace {
#include "pdf_tables.inc"

// ---------------------------------------------------------------------------
// Objects
// ---------------------------------------------------------------------------
enum Kind : uint8_t { NUL, BOOL, NUM, NAME, STR, ARR, DICT, REF, STREAM, OP, END };
struct Obj;
struct Pair;
struct Obj {
    Kind kind;
    uint32_t n;                 // bytes, items or pairs
    union { double num; const char* s; Obj* items; Pair* pairs; struct { int id, gen; } ref; };
    uint32_t at, len;           // STREAM: its bytes in the file
    int id, gen;                // of a stream, for its key
};
struct Pair { const char* key; Obj value; };
const Obj NONE = {NUL, 0, {0}, 0, 0, 0, 0};

struct Entry { uint8_t type; bool loading; uint16_t gen; uint32_t at, index; Obj* obj; }; // type: 0 nothing, 1 at `at`, 2 in the object stream `at`
struct Packed { int id; Buffer b; int n; uint32_t first; };     // an object stream
struct FontOf;
struct PdfFont;
struct Tint;
struct Colors;
}

struct Pdf {
    const uint8_t* d;
    size_t n;
    Arena keep;                 // lives as long as the document
    Entry* entry;
    int entries;
    List<Packed*> packed;
    Obj trailer;
    bool repaired;
    // its lock
    int lock;                   // 0 none, 1 RC4, 2 AES-128, 3 AES-256
    int textLock;               // the same for texts
    uint8_t key[32];
    int keyLen;
    int lockId;                 // the object that describes it, whose texts are open
    List<Obj*> page;
    List<PdfFont*> fonts;
    List<Colors*> colors;
    List<PdfChar> chars;
    List<PdfLink> links;
    List<PdfTitle> titles;
    bool titled;
    char name[128];
    int missing;
    int64_t bytes;              // unpacked so far for one page
};

namespace {
bool isSpace(int c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\f' || c == 0; }
bool isDelim(int c) { return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '{' || c == '}' || c == '/' || c == '%'; }
bool isDigit(int c) { return c >= '0' && c <= '9'; }
int hexOf(int c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
bool same(const char* a, const char* b) { return strcmp(a, b) == 0; }
bool is(const Obj& o, const char* name) { return (o.kind == NAME || o.kind == OP) && same(o.s, name); }
int whole32(double v) { return v > 2e9 ? 2000000000 : v < -2e9 ? -2000000000 : static_cast<int>(v); }

void rc4(const uint8_t* key, int n, uint8_t* d, size_t len) {
    uint8_t s[256];
    for (int i = 0; i < 256; i++) s[i] = static_cast<uint8_t>(i);
    for (int i = 0, j = 0; i < 256; i++) { j = (j + s[i] + key[i % n]) & 255; uint8_t t = s[i]; s[i] = s[j]; s[j] = t; }
    int a = 0, b = 0;
    for (size_t i = 0; i < len; i++) { a = (a + 1) & 255; b = (b + s[a]) & 255; uint8_t t = s[a]; s[a] = s[b]; s[b] = t; d[i] ^= s[(s[a] + s[b]) & 255]; }
}
size_t aesOpen(const uint8_t* key, int keyLen, const uint8_t* iv, const uint8_t* in, size_t n, uint8_t* out, bool padded) { // CBC; returns how much it was
    uint8_t plan[240], last[16];
    const int rounds = aes_expand_key(key, static_cast<uint32_t>(keyLen), plan);
    memcpy(last, iv, 16);
    n &= ~static_cast<size_t>(15);
    for (size_t i = 0; i < n; i += 16) {
        uint8_t t[16], now[16];
        memcpy(now, in + i, 16);
        aes_decrypt_block(plan, rounds, now, t);
        for (int k = 0; k < 16; k++) out[i + static_cast<size_t>(k)] = static_cast<uint8_t>(t[k] ^ last[k]);
        memcpy(last, now, 16);
    }
    if (padded && n && out[n - 1] >= 1 && out[n - 1] <= 16) n -= out[n - 1];
    return n;
}
// Opens what belongs to an object. Returns the new length.
size_t openData(const Pdf& f, int lock, int id, int gen, const uint8_t* in, size_t n, uint8_t* out) {
    if (lock == 3) return n < 16 ? 0 : aesOpen(f.key, 32, in, in + 16, n - 16, out, true);
    uint8_t sum[16];
    Md5Ctx m;
    md5_init(&m);
    md5_update(&m, f.key, static_cast<uint32_t>(f.keyLen));
    const uint8_t extra[9] = {static_cast<uint8_t>(id), static_cast<uint8_t>(id >> 8), static_cast<uint8_t>(id >> 16), static_cast<uint8_t>(gen), static_cast<uint8_t>(gen >> 8), 's', 'A', 'l', 'T'};
    md5_update(&m, extra, lock == 2 ? 9 : 5);
    md5_final(&m, sum);
    const int len = f.keyLen + 5 > 16 ? 16 : f.keyLen + 5;
    if (lock == 2) return n < 16 ? 0 : aesOpen(sum, 16, in, in + 16, n - 16, out, true);
    memmove(out, in, n);
    rc4(sum, len, out, n);
    return n;
}

// ---------------------------------------------------------------------------
// Reading
// ---------------------------------------------------------------------------
struct Lex {
    Pdf* f;
    const uint8_t* d;
    size_t n, at;
    Arena* arena;
    bool refs;                  // "3 0 R" can stand here
    int id, gen;                // texts are locked with the key of this object, id 0: open
    List<Obj> stack;
    void release() { stack.release(); }

    int peek(size_t k = 0) const { return at + k < n ? d[at + k] : -1; }
    void skip() {
        while (at < n) {
            if (isSpace(d[at])) at++;
            else if (d[at] == '%') { while (at < n && d[at] != '\n' && d[at] != '\r') at++; }
            else break;
        }
    }
    Obj text(Kind k, const char* s, size_t len) { Obj o = NONE; o.s = arena->copy(s, len); if (o.s) { o.kind = k; o.n = static_cast<uint32_t>(len); } return o; }
    Obj string(Buffer& b) {
        Obj o = NONE;
        if (id && f->textLock && b.len) {
            uint8_t* t = static_cast<uint8_t*>(kmallocAny(b.len + 16));
            if (t) { size_t m = openData(*f, f->textLock, id, gen, reinterpret_cast<const uint8_t*>(b.data), b.len, t); o = text(STR, reinterpret_cast<const char*>(t), m); kfree(t); }
        } else o = text(STR, b.text(), b.len);
        b.release();
        return o;
    }
    bool number(double* out) {
        size_t p = at;
        bool minus = false, any = false;
        while (p < n && (d[p] == '+' || d[p] == '-')) { if (d[p] == '-') minus = true; p++; }
        double v = 0, unit = 1;
        for (; p < n && isDigit(d[p]); p++, any = true) v = v * 10 + (d[p] - '0');
        if (p < n && d[p] == '.') for (p++; p < n && (isDigit(d[p]) || d[p] == '-'); p++) { if (d[p] == '-') { while (p < n && (isDigit(d[p]) || d[p] == '-')) p++; any = true; break; } if (unit > 1e-12) { unit /= 10; v += (d[p] - '0') * unit; } any = true; }
        else if (any && p < n && d[p] == '-') while (p < n && (isDigit(d[p]) || d[p] == '-')) p++; // "12-34" is written by some; it means 12
        if (!any && !(p > at && (p >= n || isSpace(d[p]) || isDelim(d[p])))) return false;
        if (v > 1e30) v = 1e30;
        *out = minus ? -v : v;
        at = p;
        return true;
    }
    Obj next(int depth = 0) {
        skip();
        Obj o = NONE;
        if (at >= n) { o.kind = END; return o; }
        const int c = d[at];
        if (c == '/') {
            char t[256];
            size_t k = 0;
            for (at++; at < n && !isSpace(d[at]) && !isDelim(d[at]); at++) {
                int v = d[at];
                if (v == '#' && hexOf(peek(1)) >= 0 && hexOf(peek(2)) >= 0) { v = hexOf(peek(1)) << 4 | hexOf(peek(2)); at += 2; }
                if (k + 1 < sizeof(t) && v) t[k++] = static_cast<char>(v);
            }
            return text(NAME, t, k);
        }
        if (c == '(') {
            Buffer b;
            int deep = 1;
            for (at++; at < n; at++) {
                int v = d[at];
                if (v == '\\') {
                    v = peek(1);
                    at++;
                    if (v == '\r') { if (peek(1) == '\n') at++; continue; }
                    if (v == '\n') continue;
                    if (v == 'n') v = '\n'; else if (v == 'r') v = '\r'; else if (v == 't') v = '\t'; else if (v == 'b') v = '\b'; else if (v == 'f') v = '\f';
                    else if (v >= '0' && v <= '7') { v -= '0'; for (int i = 0; i < 2 && peek(1) >= '0' && peek(1) <= '7'; i++) v = v * 8 + d[++at] - '0'; }
                } else if (v == '(') deep++;
                else if (v == ')' && !--deep) { at++; break; }
                const char t = static_cast<char>(v);
                if (!b.append(&t, 1)) break;
            }
            return string(b);
        }
        if (c == '<' && peek(1) != '<') {
            Buffer b;
            int hold = -1;
            for (at++; at < n && d[at] != '>'; at++) {
                const int v = hexOf(d[at]);
                if (v < 0) continue;
                if (hold < 0) { hold = v; continue; }
                const char t = static_cast<char>(hold << 4 | v);
                hold = -1;
                if (!b.append(&t, 1)) break;
            }
            if (at < n) at++;
            if (hold >= 0) { const char t = static_cast<char>(hold << 4); b.append(&t, 1); }
            return string(b);
        }
        if (c == '[' || c == '<') {
            const bool list = c == '[';
            at += list ? 1 : 2;
            const int base = stack.n;
            if (depth > 60 || taskStackLeft() < 20000) { at = n; o.kind = END; return o; }
            while (true) {
                Obj v = next(depth + 1);
                if (v.kind == END) break;
                if (v.kind == OP) {
                    if (same(v.s, list ? "]" : ">>")) break;
                    if (same(v.s, "endobj") || same(v.s, "stream")) { at -= v.n; break; }
                    if (list) continue;
                    v = NONE;
                }
                if (!list && !((stack.n - base) & 1) && v.kind != NAME) continue; // a key is a name
                Obj* q = stack.add();
                if (!q) { at = n; break; }
                *q = v;
            }
            const int many = stack.n - base;
            if (list) {
                o.items = static_cast<Obj*>(arena->get(static_cast<size_t>(many) * sizeof(Obj) + 1));
                if (o.items) { o.kind = ARR; o.n = static_cast<uint32_t>(many); if (many) memcpy(o.items, stack.at + base, static_cast<size_t>(many) * sizeof(Obj)); }
            } else {
                o.pairs = static_cast<Pair*>(arena->get(static_cast<size_t>(many / 2) * sizeof(Pair) + 1));
                if (o.pairs) { o.kind = DICT; o.n = static_cast<uint32_t>(many / 2); for (int i = 0; i < many / 2; i++) o.pairs[i] = {stack.at[base + i * 2].s, stack.at[base + i * 2 + 1]}; }
            }
            stack.n = base;
            return o;
        }
        if (isDigit(c) || c == '+' || c == '-' || c == '.') {
            const size_t from = at;
            if (number(&o.num)) {
                o.kind = NUM;
                if (refs && isDigit(c) && o.num < 1e8) { // a number, or "3 0 R"
                    const size_t back = at;
                    bool plain = true;
                    for (size_t i = from; i < at; i++) if (!isDigit(d[i])) plain = false;
                    skip();
                    double g;
                    if (plain && at < n && isDigit(d[at]) && at > back && number(&g)) {
                        skip();
                        if (peek() == 'R' && (peek(1) < 0 || isSpace(peek(1)) || isDelim(peek(1)))) { at++; const int num = whole32(o.num); o.kind = REF; o.ref.id = num; o.ref.gen = whole32(g); return o; }
                    }
                    at = back;
                }
                return o;
            }
            at = from;
        }
        if (isDelim(c)) { // ] >> ) { }
            const size_t k = c == '>' && peek(1) == '>' ? 2 : 1;
            o = text(OP, reinterpret_cast<const char*>(d + at), k);
            at += k;
            return o;
        }
        const size_t from = at;
        while (at < n && !isSpace(d[at]) && !isDelim(d[at])) at++;
        const size_t k = at - from;
        const char* s = reinterpret_cast<const char*>(d + from);
        if (k == 4 && memcmp(s, "true", 4) == 0) { o.kind = BOOL; o.num = 1; return o; }
        if (k == 5 && memcmp(s, "false", 5) == 0) { o.kind = BOOL; return o; }
        if (k == 4 && memcmp(s, "null", 4) == 0) return o;
        o = text(OP, s, k > 120 ? 120 : k);
        if (o.kind != OP) at = n; // no memory
        return o;
    }
};

size_t findBytes(const uint8_t* d, size_t n, size_t from, const char* what) { // n: not there
    const size_t k = strlen(what);
    for (size_t i = from; i + k <= n; i++) if (d[i] == static_cast<uint8_t>(what[0]) && memcmp(d + i, what, k) == 0) return i;
    return n;
}

const Obj* load(Pdf& f, int id);
const Obj& follow(Pdf& f, const Obj& o) {
    const Obj* p = &o;
    for (int i = 0; p->kind == REF; i++) { if (i > 20) return NONE; p = load(f, p->ref.id); }
    return *p;
}
const Obj* rawOf(const Obj& dict, const char* key) {
    if (dict.kind == DICT || dict.kind == STREAM) for (uint32_t i = 0; i < dict.n; i++) if (same(dict.pairs[i].key, key)) return &dict.pairs[i].value;
    return &NONE;
}
const Obj& get(Pdf& f, const Obj& dict, const char* key, const char* other = nullptr) {
    const Obj* o = rawOf(dict, key);
    if (o->kind == NUL && other) o = rawOf(dict, other);
    return follow(f, *o);
}
const Obj& item(Pdf& f, const Obj& list, uint32_t i) { return list.kind == ARR && i < list.n ? follow(f, list.items[i]) : NONE; }
double numberOf(const Obj& o, double other = 0) { return o.kind == NUM ? o.num : other; }
int intOf(const Obj& o, int other = 0) { return o.kind == NUM ? whole32(o.num) : other; }
bool isDict(const Obj& o) { return o.kind == DICT || o.kind == STREAM; }

Entry* entryOf(Pdf& f, int id) {
    if (id < 0 || id > 5000000) return nullptr;
    if (id >= f.entries) {
        int more = f.entries ? f.entries : 256;
        while (more <= id) more *= 2;
        Entry* t = static_cast<Entry*>(krealloc(f.entry, static_cast<size_t>(more) * sizeof(Entry)));
        if (!t) return nullptr;
        memset(t + f.entries, 0, static_cast<size_t>(more - f.entries) * sizeof(Entry));
        f.entry = t; f.entries = more;
    }
    return &f.entry[id];
}
Lex lexOf(Pdf& f, const uint8_t* d, size_t n, size_t at) { Lex x = {}; x.f = &f; x.d = d; x.n = n; x.at = at; x.arena = &f.keep; x.refs = true; return x; }

// The object that starts at `at` with "7 0 obj". wanted: its number, -1: any.
bool readAt(Pdf& f, size_t at, int wanted, Obj* out, int* found = nullptr) {
    Lex x = lexOf(f, f.d, f.n, at);
    x.refs = false;
    Obj a = x.next(), b = x.next(), c = x.next();
    bool ok = a.kind == NUM && b.kind == NUM && is(c, "obj") && (wanted < 0 || whole32(a.num) == wanted);
    if (ok) {
        const int id = whole32(a.num), gen = whole32(b.num);
        if (found) *found = id;
        x.refs = true;
        x.id = id == f.lockId ? 0 : id; x.gen = gen;
        *out = x.next();
        if (out->kind == OP || out->kind == END) *out = NONE;
        x.skip();
        if (out->kind == DICT && x.at + 6 <= f.n && memcmp(f.d + x.at, "stream", 6) == 0) {
            x.at += 6;
            if (x.peek() == '\r') x.at++;
            if (x.peek() == '\n') x.at++;
            const size_t start = x.at;
            const Obj& len = get(f, *out, "Length");
            size_t end = f.n;
            if (len.kind == NUM && len.num >= 0 && len.num <= static_cast<double>(f.n - start)) {
                end = start + static_cast<size_t>(len.num);
                Lex y = lexOf(f, f.d, f.n, end);
                y.skip();
                if (y.at + 9 > f.n || memcmp(f.d + y.at, "endstream", 9) != 0) end = f.n;
            }
            if (end == f.n) { // the length is wrong
                end = findBytes(f.d, f.n, start, "endstream");
                if (end == f.n) end = findBytes(f.d, f.n, start, "endobj");
                if (end > start && f.d[end - 1] == '\n') end--;
                if (end > start && f.d[end - 1] == '\r') end--;
            }
            out->kind = STREAM;
            out->at = static_cast<uint32_t>(start); out->len = static_cast<uint32_t>(end - start);
            out->id = id; out->gen = gen;
        }
    }
    x.release();
    return ok;
}

// ---------------------------------------------------------------------------
// Filters
// ---------------------------------------------------------------------------
bool push(Buffer& b, int c) { const char t = static_cast<char>(c); return b.append(&t, 1); }
void hexFilter(const uint8_t* d, size_t n, Buffer& out) {
    int hold = -1;
    for (size_t i = 0; i < n && d[i] != '>'; i++) { const int v = hexOf(d[i]); if (v < 0) continue; if (hold < 0) hold = v; else { push(out, hold << 4 | v); hold = -1; } }
    if (hold >= 0) push(out, hold << 4);
}
void ascii85(const uint8_t* d, size_t n, Buffer& out) {
    uint32_t v = 0;
    int k = 0;
    for (size_t i = 0; i < n; i++) {
        const int c = d[i];
        if (c == '~') break;
        if (c == 'z' && !k) { for (int j = 0; j < 4; j++) push(out, 0); continue; }
        if (c < '!' || c > 'u') continue;
        v = v * 85 + static_cast<uint32_t>(c - '!');
        if (++k == 5) { for (int j = 24; j >= 0; j -= 8) push(out, static_cast<int>(v >> j & 255)); v = 0; k = 0; }
    }
    if (k > 1) { for (int j = k; j < 5; j++) v = v * 85 + 84; for (int j = 0; j < k - 1; j++) push(out, static_cast<int>(v >> (24 - j * 8) & 255)); }
}
void runLength(const uint8_t* d, size_t n, Buffer& out) {
    for (size_t i = 0; i < n && d[i] != 128;) {
        const size_t c = d[i++];
        if (c < 128) { const size_t k = c + 1 > n - i ? n - i : c + 1; if (!out.append(d + i, k)) return; i += k; }
        else if (i < n) { for (size_t k = 0; k < 257 - c; k++) if (!push(out, d[i])) return; i++; }
    }
}
void lzw(const uint8_t* d, size_t n, Buffer& out, bool early) {
    struct Word { uint16_t before, len; uint8_t c, first; };
    Word* w = static_cast<Word*>(kmallocAny(sizeof(Word) * 4097));
    uint8_t* t = static_cast<uint8_t*>(kmallocAny(4200));
    if (w && t) {
        for (int i = 0; i < 256; i++) w[i] = {0, 1, static_cast<uint8_t>(i), static_cast<uint8_t>(i)};
        int next = 258, bits = 9, last = -1, have = 0;
        uint32_t hold = 0;
        for (size_t i = 0; i < n || have >= bits;) {
            while (have < bits && i < n) { hold = hold << 8 | d[i++]; have += 8; }
            if (have < bits) break;
            const int code = static_cast<int>(hold >> (have - bits) & ((1u << bits) - 1));
            have -= bits;
            if (code == 256) { next = 258; bits = 9; last = -1; continue; }
            if (code == 257) break;
            if (code > next || (code >= next && last < 0) || (last < 0 && code > 255)) break;
            if (last >= 0 && next < 4096) { w[next] = {static_cast<uint16_t>(last), static_cast<uint16_t>(w[last].len + 1), code == next ? w[last].first : w[code].first, w[last].first}; next++; }
            else if (code >= next) break;
            int len = w[code].len;
            if (len > 4096) break;
            for (int k = code, j = len - 1; j >= 0; j--, k = w[k].before) t[j] = w[k].c;
            if (!out.append(t, static_cast<size_t>(len))) break;
            last = code;
            const int full = next + (early ? 1 : 0);
            bits = full >= 2048 ? 12 : full >= 1024 ? 11 : full >= 512 ? 10 : 9;
        }
    }
    kfree(w); kfree(t);
}
void predictor(Pdf& f, const Obj& parms, Buffer& b) {
    const int kind = intOf(get(f, parms, "Predictor"), 1);
    if (kind < 2 || !b.len) return;
    int colors = intOf(get(f, parms, "Colors"), 1), bits = intOf(get(f, parms, "BitsPerComponent"), 8), columns = intOf(get(f, parms, "Columns"), 1);
    if (colors < 1 || colors > 64 || bits < 1 || bits > 16 || columns < 1 || columns > 10000000) return;
    const size_t step = static_cast<size_t>((colors * bits + 7) / 8), row = (static_cast<size_t>(columns) * static_cast<size_t>(colors) * static_cast<size_t>(bits) + 7) / 8;
    uint8_t* d = reinterpret_cast<uint8_t*>(b.data);
    if (kind == 2) {
        for (size_t y = 0; y + row <= b.len; y += row) {
            if (bits == 8) for (size_t i = step; i < row; i++) d[y + i] = static_cast<uint8_t>(d[y + i] + d[y + i - step]);
            else if (bits == 16) for (size_t i = step; i + 1 < row; i += 2) { const int v = (d[y + i] << 8 | d[y + i + 1]) + (d[y + i - step] << 8 | d[y + i + 1 - step]); d[y + i] = static_cast<uint8_t>(v >> 8); d[y + i + 1] = static_cast<uint8_t>(v); }
            else {
                int last[64] = {};
                const int most = (1 << bits) - 1;
                for (int i = 0; i < columns * colors; i++) {
                    uint8_t& q = d[y + static_cast<size_t>(i * bits / 8)];
                    const int shift = 8 - bits - i * bits % 8, v = ((q >> shift & most) + last[i % colors]) & most;
                    last[i % colors] = v;
                    q = static_cast<uint8_t>((q & ~(most << shift)) | v << shift);
                }
            }
        }
        return;
    }
    size_t to = 0;
    const uint8_t* up = nullptr;
    for (size_t from = 0; from < b.len; from += row + 1) {
        const int how = d[from];
        size_t have = b.len - from - 1;
        if (have > row) have = row;
        uint8_t* q = d + to;
        memmove(q, d + from + 1, have);
        for (size_t i = 0; i < have; i++) {
            const int a = i >= step ? q[i - step] : 0, u = up ? up[i] : 0, c = up && i >= step ? up[i - step] : 0;
            int add = 0;
            if (how == 1) add = a; else if (how == 2) add = u; else if (how == 3) add = (a + u) / 2;
            else if (how == 4) { const int e = a + u - c, pa = e > a ? e - a : a - e, pb = e > u ? e - u : u - e, pc = e > c ? e - c : c - e; add = pa <= pb && pa <= pc ? a : pb <= pc ? u : c; }
            q[i] = static_cast<uint8_t>(q[i] + add);
        }
        to += have;
        up = q;
    }
    b.len = to;
}

// Fax pictures (CCITT groups 3 and 4), from ITU-T T.4 and T.6: rows of black and white runs.
struct Fax {
    const uint8_t* d;
    size_t n, bit;
    int see(int k) const { int v = 0; for (int i = 0; i < k; i++) { const size_t p = bit + static_cast<size_t>(i); v = v << 1 | (p / 8 < n ? d[p / 8] >> (7 - p % 8) & 1 : 0); } return v; }
    bool over() const { return bit >= n * 8; }
    int run(bool black) { // -1: damaged
        // Each: how many bits, the bits, the run.
        static const uint16_t WHITE[][3] = {{8, 53, 0}, {6, 7, 1}, {4, 7, 2}, {4, 8, 3}, {4, 11, 4}, {4, 12, 5}, {4, 14, 6}, {4, 15, 7}, {5, 19, 8}, {5, 20, 9}, {5, 7, 10}, {5, 8, 11}, {6, 8, 12}, {6, 3, 13}, {6, 52, 14}, {6, 53, 15}, {6, 42, 16}, {6, 43, 17},
            {7, 39, 18}, {7, 12, 19}, {7, 8, 20}, {7, 23, 21}, {7, 3, 22}, {7, 4, 23}, {7, 40, 24}, {7, 43, 25}, {7, 19, 26}, {7, 36, 27}, {7, 24, 28}, {8, 2, 29}, {8, 3, 30}, {8, 26, 31}, {8, 27, 32}, {8, 18, 33}, {8, 19, 34}, {8, 20, 35}, {8, 21, 36}, {8, 22, 37},
            {8, 23, 38}, {8, 40, 39}, {8, 41, 40}, {8, 42, 41}, {8, 43, 42}, {8, 44, 43}, {8, 45, 44}, {8, 4, 45}, {8, 5, 46}, {8, 10, 47}, {8, 11, 48}, {8, 82, 49}, {8, 83, 50}, {8, 84, 51}, {8, 85, 52}, {8, 36, 53}, {8, 37, 54}, {8, 88, 55}, {8, 89, 56}, {8, 90, 57},
            {8, 91, 58}, {8, 74, 59}, {8, 75, 60}, {8, 50, 61}, {8, 51, 62}, {8, 52, 63}, {5, 27, 64}, {5, 18, 128}, {6, 23, 192}, {7, 55, 256}, {8, 54, 320}, {8, 55, 384}, {8, 100, 448}, {8, 101, 512}, {8, 104, 576}, {8, 103, 640}, {9, 204, 704}, {9, 205, 768},
            {9, 210, 832}, {9, 211, 896}, {9, 212, 960}, {9, 213, 1024}, {9, 214, 1088}, {9, 215, 1152}, {9, 216, 1216}, {9, 217, 1280}, {9, 218, 1344}, {9, 219, 1408}, {9, 152, 1472}, {9, 153, 1536}, {9, 154, 1600}, {6, 24, 1664}, {9, 155, 1728}};
        static const uint16_t BLACK[][3] = {{10, 55, 0}, {3, 2, 1}, {2, 3, 2}, {2, 2, 3}, {3, 3, 4}, {4, 3, 5}, {4, 2, 6}, {5, 3, 7}, {6, 5, 8}, {6, 4, 9}, {7, 4, 10}, {7, 5, 11}, {7, 7, 12}, {8, 4, 13}, {8, 7, 14}, {9, 24, 15}, {10, 23, 16}, {10, 24, 17}, {10, 8, 18},
            {11, 103, 19}, {11, 104, 20}, {11, 108, 21}, {11, 55, 22}, {11, 40, 23}, {11, 23, 24}, {11, 24, 25}, {12, 202, 26}, {12, 203, 27}, {12, 204, 28}, {12, 205, 29}, {12, 104, 30}, {12, 105, 31}, {12, 106, 32}, {12, 107, 33}, {12, 210, 34}, {12, 211, 35},
            {12, 212, 36}, {12, 213, 37}, {12, 214, 38}, {12, 215, 39}, {12, 108, 40}, {12, 109, 41}, {12, 218, 42}, {12, 219, 43}, {12, 84, 44}, {12, 85, 45}, {12, 86, 46}, {12, 87, 47}, {12, 100, 48}, {12, 101, 49}, {12, 82, 50}, {12, 83, 51}, {12, 36, 52},
            {12, 55, 53}, {12, 56, 54}, {12, 39, 55}, {12, 40, 56}, {12, 88, 57}, {12, 89, 58}, {12, 43, 59}, {12, 44, 60}, {12, 90, 61}, {12, 102, 62}, {12, 103, 63}, {10, 15, 64}, {12, 200, 128}, {12, 201, 192}, {12, 91, 256}, {12, 51, 320}, {12, 52, 384},
            {12, 53, 448}, {13, 108, 512}, {13, 109, 576}, {13, 74, 640}, {13, 75, 704}, {13, 76, 768}, {13, 77, 832}, {13, 114, 896}, {13, 115, 960}, {13, 116, 1024}, {13, 117, 1088}, {13, 118, 1152}, {13, 119, 1216}, {13, 82, 1280}, {13, 83, 1344}, {13, 84, 1408},
            {13, 85, 1472}, {13, 90, 1536}, {13, 91, 1600}, {13, 100, 1664}, {13, 101, 1728}};
        static const uint16_t LONG[][3] = {{11, 8, 1792}, {11, 12, 1856}, {11, 13, 1920}, {12, 18, 1984}, {12, 19, 2048}, {12, 20, 2112}, {12, 21, 2176}, {12, 22, 2240}, {12, 23, 2304}, {12, 28, 2368}, {12, 29, 2432}, {12, 30, 2496}, {12, 31, 2560}};
        int all = 0;
        while (true) {
            const int v = see(13);
            int got = -1;
            const uint16_t (*t)[3] = black ? BLACK : WHITE;
            const int many = static_cast<int>(black ? sizeof(BLACK) / sizeof(BLACK[0]) : sizeof(WHITE) / sizeof(WHITE[0]));
            for (int i = 0; i < many && got < 0; i++) if (v >> (13 - t[i][0]) == t[i][1]) { got = t[i][2]; bit += t[i][0]; }
            for (int i = 0; i < 13 && got < 0; i++) if (v >> (13 - LONG[i][0]) == LONG[i][1]) { got = LONG[i][2]; bit += LONG[i][0]; }
            if (got < 0 || over()) return -1;
            all += got;
            if (got < 64) return all;
        }
    }
};
}
void faxRows(const uint8_t* d, size_t n, int k, int columns, int rows, bool align, bool blackIs1, Buffer& out) {
    if (columns < 1 || columns > 60000 || rows > 200000) return;
    Fax x = {d, n, 0};
    const size_t across = static_cast<size_t>(columns + 7) / 8;
    int* a = static_cast<int*>(kmallocAny(static_cast<size_t>(columns + 6) * sizeof(int))), *b = static_cast<int*>(kmallocAny(static_cast<size_t>(columns + 6) * sizeof(int)));
    uint8_t* row = static_cast<uint8_t*>(kmallocAny(across));
    if (a && b && row) {
        int* line = a; int* before = b;           // where the colour changes; ends with `columns`
        int count = 0;
        before[0] = before[1] = before[2] = columns;
        for (int y = 0; (!rows || y < rows) && !x.over(); y++) {
            if (align) x.bit = (x.bit + 7) & ~static_cast<size_t>(7);
            bool two = k < 0;
            if (k >= 0) { // a mark may stand before each row
                size_t zero = 0;
                while (!x.over() && x.bit + zero < n * 8 && !(d[(x.bit + zero) / 8] >> (7 - (x.bit + zero) % 8) & 1)) zero++;
                if (zero >= 11) {
                    x.bit += zero + 1;
                    if (k > 0) { two = !x.see(1); x.bit++; }
                    if (x.see(12) == 1) break;      // several: the end
                } else if (k > 0) { two = !x.see(1); x.bit++; }
            } else if (x.see(24) == 0x001001) break;
            count = 0;
            int at = 0, p = 0;
            bool black = false, bad = false;
            while (at < columns && !bad) {
                if (!two) { const int r = x.run(black); if (r < 0) { bad = true; break; } at += r; if (at > columns) at = columns; line[count++] = at; black = !black; if (count > columns + 1) bad = true; continue; }
                // the first change to the other colour right of here in the row before
                const int here = at || count ? at : -1;
                p = p > 3 ? p - 2 : 0;
                if ((p & 1) != (black ? 1 : 0)) p++;
                while (before[p] < columns && before[p] <= here) p += 2;
                const int b1 = before[p] > columns ? columns : before[p], b2 = b1 >= columns ? columns : before[p + 1];
                int move = 99;
                if (x.see(1) == 1) { x.bit += 1; move = 0; }
                else if (x.see(3) == 3) { x.bit += 3; move = 1; }
                else if (x.see(3) == 2) { x.bit += 3; move = -1; }
                else if (x.see(3) == 1) { // across: two runs
                    x.bit += 3;
                    const int r = x.run(black), s = r < 0 ? -1 : x.run(!black);
                    if (s < 0) { bad = true; break; }
                    at = at + r > columns ? columns : at + r; line[count++] = at;
                    at = at + s > columns ? columns : at + s; line[count++] = at;
                    if (count > columns) bad = true;
                    continue;
                } else if (x.see(4) == 1) { x.bit += 4; at = b2; continue; } // pass
                else if (x.see(6) == 3) { x.bit += 6; move = 2; }
                else if (x.see(6) == 2) { x.bit += 6; move = -2; }
                else if (x.see(7) == 3) { x.bit += 7; move = 3; }
                else if (x.see(7) == 2) { x.bit += 7; move = -3; }
                else { bad = true; break; }
                const int to = b1 + move;
                if (to < at || count > columns) { bad = true; break; }
                at = to > columns ? columns : to;
                line[count++] = at;
                black = !black;
            }
            if (bad && !count) break;
            line[count] = line[count + 1] = line[count + 2] = columns;
            memset(row, blackIs1 ? 0 : 255, across);
            for (int i = 0; i < count; i += 2) for (int c = line[i], e = i + 1 < count ? line[i + 1] : columns; c < e; c++) row[c / 8] = static_cast<uint8_t>(row[c / 8] ^ 128 >> (c & 7));
            if (!out.append(row, across)) break;
            int* t = line; line = before; before = t;
            if (bad && k < 0) break;
        }
        // what is missing is white
        memset(row, blackIs1 ? 0 : 255, across);
        while (rows && out.len < across * static_cast<size_t>(rows)) if (!out.append(row, across)) break;
    }
    kfree(a); kfree(b); kfree(row);
}
namespace {
void fax(Pdf& f, const Obj& parms, const uint8_t* d, size_t n, int height, Buffer& out) {
    const int rows = intOf(get(f, parms, "Rows"), 0);
    faxRows(d, n, intOf(get(f, parms, "K"), 0), intOf(get(f, parms, "Columns"), 1728), rows > 0 ? rows : height, get(f, parms, "EncodedByteAlign").num != 0, get(f, parms, "BlackIs1").num != 0, out);
}
bool unpack(Pdf& f, const Obj& s, Buffer& out, const char** format, int height, int width);
bool scan(Pdf& f, const Obj& how, const uint8_t* d, size_t n, int width, int height, Buffer& out) { // JBIG2
    Buffer shared;
    const Obj& common = get(f, how, "JBIG2Globals");
    if (common.kind == STREAM) unpack(f, common, shared, nullptr, 0, 0);
    const bool ok = jbig2(reinterpret_cast<const uint8_t*>(shared.text()), shared.len, d, n, width, height, out);
    shared.release();
    return ok;
}

// Everything around a stream undone. A picture format ends it: then `format` is its name.
bool unpack(Pdf& f, const Obj& s, Buffer& out, const char** format = nullptr, int height = 0, int width = 0) {
    if (format) *format = nullptr;
    out.limit = 400u << 20;
    if (s.kind != STREAM || s.at > f.n || s.len > f.n - s.at) return false;
    const Obj &filter = get(f, s, "Filter", "F"), &parms = get(f, s, "DecodeParms", "DP");
    const uint32_t many = filter.kind == ARR ? filter.n : filter.kind == NAME ? 1 : 0;
    const uint8_t* d = f.d + s.at;
    size_t n = s.len;
    Buffer b;
    b.limit = out.limit;
    bool open = s.id == 0 || is(get(f, s, "Type"), "XRef");
    for (uint32_t i = 0; i < many; i++) if (is(filter.kind == ARR ? item(f, filter, i) : filter, "Crypt")) open = true;
    if (f.lock && !open) {
        uint8_t* t = static_cast<uint8_t*>(kmallocAny(n + 32));
        if (!t) return false;
        n = openData(f, f.lock, s.id, s.gen, d, n, t);
        b.data = reinterpret_cast<char*>(t); b.len = n; b.cap = n + 32;
        d = t;
    }
    for (uint32_t i = 0; i < many && i < 12; i++) {
        const Obj &name = filter.kind == ARR ? item(f, filter, i) : filter, &how = parms.kind == ARR ? item(f, parms, i) : parms;
        if (name.kind != NAME) continue;
        const char* t = name.s;
        Buffer next;
        next.limit = out.limit;
        if (same(t, "FlateDecode") || same(t, "Fl")) {
            const size_t head = n > 2 && (d[0] & 15) == 8 && (d[0] << 8 | d[1]) % 31 == 0 ? 2 : 0;
            inflate(d + head, n - head, next, next.limit); // what came out of a damaged one is used
            predictor(f, how, next);
        } else if (same(t, "LZWDecode") || same(t, "LZW")) { lzw(d, n, next, intOf(get(f, how, "EarlyChange"), 1) != 0); predictor(f, how, next); }
        else if (same(t, "ASCII85Decode") || same(t, "A85")) ascii85(d, n, next);
        else if (same(t, "ASCIIHexDecode") || same(t, "AHx")) hexFilter(d, n, next);
        else if (same(t, "RunLengthDecode") || same(t, "RL")) runLength(d, n, next);
        else if (same(t, "CCITTFaxDecode") || same(t, "CCF")) fax(f, how, d, n, height, next);
        else if (same(t, "JBIG2Decode") && width > 0 && scan(f, how, d, n, width, height, next)) {}
        else if (same(t, "DCTDecode") || same(t, "DCT") || same(t, "JPXDecode") || same(t, "JBIG2Decode")) { if (format) *format = t; break; }
        else continue;
        b.release();
        b = next;
        d = reinterpret_cast<const uint8_t*>(b.data ? b.data : "");
        n = b.len;
        f.bytes += static_cast<int64_t>(n);
    }
    if (b.data) { out = b; return true; }
    return out.append(d, n) || !n;
}

// ---------------------------------------------------------------------------
// Where everything is
// ---------------------------------------------------------------------------
const Obj* load(Pdf& f, int id) {
    if (id < 0 || id >= f.entries) return &NONE;
    Entry& e = f.entry[id];
    if (e.obj) return e.obj;
    if (!e.type || e.loading || taskStackLeft() < 20000) return &NONE;
    e.loading = true;
    Obj got = NONE;
    if (e.type == 1) readAt(f, e.at, id, &got);
    else {
        const int home = static_cast<int>(e.at);
        const uint32_t index = e.index;
        Packed* p = nullptr;
        for (int i = 0; i < f.packed.n; i++) if (f.packed.at[i]->id == home) p = f.packed.at[i];
        if (!p && home < f.entries && f.entry[home].type == 1) {
            const Obj& s = *load(f, home);
            p = static_cast<Packed*>(f.keep.get(sizeof(Packed)));
            Packed** q = p ? f.packed.add() : nullptr;
            if (q) {
                *q = p;
                p->id = home;
                p->n = intOf(get(f, s, "N")); p->first = static_cast<uint32_t>(intOf(get(f, s, "First")));
                unpack(f, s, p->b);
            } else p = nullptr;
        }
        if (p && p->b.len) {
            Lex x = lexOf(f, reinterpret_cast<const uint8_t*>(p->b.data), p->b.len, 0);
            x.refs = false;
            // its place is told by the index; some have a wrong one, so the numbers decide
            double num = 0, off = 0;
            bool found = false;
            for (int i = 0; i < p->n && !found; i++) { x.skip(); if (!x.number(&num)) break; x.skip(); if (!x.number(&off)) break; if (whole32(num) == id && (static_cast<uint32_t>(i) == index || true)) found = true; }
            if (found && off >= 0 && off + p->first < static_cast<double>(p->b.len)) { x.refs = true; x.at = p->first + static_cast<size_t>(off); got = x.next(); if (got.kind == OP || got.kind == END) got = NONE; }
            x.release();
        }
    }
    Entry& e2 = f.entry[id];            // the table may have moved
    e2.loading = false;
    Obj* o = static_cast<Obj*>(f.keep.get(sizeof(Obj)));
    if (!o) return &NONE;
    *o = got;
    e2.obj = o;
    return o;
}
void note(Pdf& f, int id, uint8_t type, uint32_t at, uint32_t index) { // the newest is read first and stays
    Entry* e = entryOf(f, id);
    if (e && !e->type && !e->loading) { e->type = type; e->at = at; e->index = index; if (!type) e->type = 3; } // 3: freed later on
}
void mix(Pdf& f, const Obj& t) { // what the newer trailer lacks
    if (!isDict(t)) return;
    if (f.trailer.kind != DICT) { f.trailer = t; f.trailer.kind = DICT; return; }
    if (rawOf(f.trailer, "Root")->kind == NUL && rawOf(t, "Root")->kind != NUL) { f.trailer = t; f.trailer.kind = DICT; }
}
bool tableStream(Pdf& f, const Obj& s) {
    const Obj &w = get(f, s, "W"), &index = get(f, s, "Index");
    int size[3];
    for (uint32_t i = 0; i < 3; i++) { size[i] = intOf(item(f, w, i)); if (size[i] < 0 || size[i] > 8) return false; }
    const size_t each = static_cast<size_t>(size[0] + size[1] + size[2]);
    if (!each) return false;
    Buffer b;
    if (!unpack(f, s, b)) return false;
    const uint8_t *d = reinterpret_cast<const uint8_t*>(b.data), *end = d + b.len;
    const uint32_t parts = index.kind == ARR ? index.n / 2 : 1;
    for (uint32_t p = 0; p < parts; p++) {
        int id = index.kind == ARR ? intOf(item(f, index, p * 2)) : 0;
        const int count = index.kind == ARR ? intOf(item(f, index, p * 2 + 1)) : intOf(get(f, s, "Size"));
        for (int i = 0; i < count && static_cast<size_t>(end - d) >= each; i++, id++) {
            uint64_t v[3] = {size[0] ? 0u : 1u, 0, 0};
            for (int k = 0; k < 3; k++) for (int j = 0; j < size[k]; j++) v[k] = v[k] << 8 | *d++;
            if (v[0] == 1 && v[1] < f.n) note(f, id, 1, static_cast<uint32_t>(v[1]), 0);
            else if (v[0] == 2) note(f, id, 2, static_cast<uint32_t>(v[1]), static_cast<uint32_t>(v[2]));
            else if (v[0] == 0) note(f, id, 0, 0, 0);
        }
    }
    b.release();
    return true;
}
bool tableAt(Pdf& f, size_t at, size_t shift) { // with all before it
    for (int turn = 0; turn < 500; turn++) {
        if (at + shift >= f.n) return turn > 0;
        Lex x = lexOf(f, f.d, f.n, at + shift);
        x.skip();
        Obj dict = NONE;
        if (x.at + 4 < f.n && memcmp(f.d + x.at, "xref", 4) == 0) {
            x.at += 4;
            x.refs = false;
            while (true) {
                Obj a = x.next();
                if (a.kind != NUM) { if (!is(a, "trailer")) { x.release(); return false; } break; }
                Obj b = x.next();
                if (b.kind != NUM) { x.release(); return false; }
                int id = whole32(a.num);
                for (int i = 0; i < whole32(b.num); i++, id++) {
                    double off, gen;
                    x.skip();
                    if (!x.number(&off)) break;
                    x.skip();
                    if (!x.number(&gen)) break;
                    x.skip();
                    const int c = x.peek();
                    if (c != 'n' && c != 'f') break;
                    x.at++;
                    if (!i && id == 1 && c == 'f' && gen == 65535) id = 0; // starts at 1 by mistake
                    if (c == 'n' && off > 0 && off + static_cast<double>(shift) < static_cast<double>(f.n)) note(f, id, 1, static_cast<uint32_t>(off) + static_cast<uint32_t>(shift), 0); else note(f, id, 0, 0, 0);
                }
            }
            x.refs = true;
            dict = x.next();
            const Obj* also = rawOf(dict, "XRefStm");
            Obj more;
            if (also->kind == NUM && readAt(f, static_cast<size_t>(intOf(*also)) + shift, -1, &more) && more.kind == STREAM) tableStream(f, more);
        } else if (!readAt(f, at + shift, -1, &dict) || dict.kind != STREAM || !tableStream(f, dict)) { x.release(); return false; }
        x.release();
        if (!isDict(dict)) return false;
        mix(f, dict);
        const Obj* prev = rawOf(dict, "Prev");
        if (prev->kind != NUM || prev->num <= 0) return true;
        const size_t to = static_cast<size_t>(prev->num);
        if (to == at) return true;
        at = to;
    }
    return true;
}
void forget(Pdf& f) { // all that was read by a wrong table
    for (int i = 0; i < f.entries; i++) f.entry[i] = {};
    for (int i = 0; i < f.packed.n; i++) f.packed.at[i]->b.release();
    f.packed.n = 0;
}
void repair(Pdf& f) { // looks through the whole file for "7 0 obj"
    forget(f);
    f.repaired = true;
    f.trailer = NONE;
    int homes = 0;
    static const int MOST = 4000;
    int* home = static_cast<int*>(kmallocAny(MOST * sizeof(int)));
    for (size_t i = 0; i + 3 < f.n; i++) {
        if (f.d[i] == 'o' && f.d[i + 1] == 'b' && f.d[i + 2] == 'j' && i > 3 && (i < 3 || f.d[i - 1] != 'd')) {
            size_t p = i;
            while (p > 0 && isSpace(f.d[p - 1])) p--;
            const size_t g = p;
            while (p > 0 && isDigit(f.d[p - 1])) p--;
            if (p == g || p == 0 || !isSpace(f.d[p - 1])) continue;
            while (p > 0 && isSpace(f.d[p - 1])) p--;
            const size_t e = p;
            while (p > 0 && isDigit(f.d[p - 1]) && e - p < 9) p--;
            if (p == e) continue;
            int id = 0;
            for (size_t k = p; k < e; k++) id = id * 10 + f.d[k] - '0';
            Entry* q = entryOf(f, id);
            if (q) { *q = {}; q->type = 1; q->at = static_cast<uint32_t>(p); } // the last one counts
            // Is it an object stream or a table?
            size_t end = i + 400 < f.n ? i + 400 : f.n;
            const size_t s = findBytes(f.d, end, i, "/ObjStm"), k = findBytes(f.d, end, i, "endobj");
            if (home && s < end && s < k && homes < MOST) home[homes++] = id;
            const size_t x = findBytes(f.d, end, i, "/XRef");
            if (x < end && x < k) { Obj o; if (readAt(f, p, -1, &o)) mix(f, o); }
        } else if (f.d[i] == 't' && i + 7 < f.n && memcmp(f.d + i, "trailer", 7) == 0) {
            Lex x = lexOf(f, f.d, f.n, i + 7);
            Obj o = x.next();
            x.release();
            if (o.kind == DICT && rawOf(o, "Root")->kind != NUL) f.trailer = o; // the last one counts
        }
    }
    // The key has to be known before the packed ones can be opened: pdfOpen calls repairPacked() then.
    for (int i = 0; home && i < homes; i++) {
        Entry* e = entryOf(f, home[i]);
        if (e) e->index = 0xFFFFFFFFu; // a mark
    }
    kfree(home);
}
void repairPacked(Pdf& f) {
    const int all = f.entries;
    for (int h = 0; h < all; h++) {
        if (f.entry[h].type != 1 || f.entry[h].index != 0xFFFFFFFFu) continue;
        const Obj& s = *load(f, h);
        if (s.kind != STREAM) continue;
        Buffer b;
        unpack(f, s, b);
        const int n = intOf(get(f, s, "N"));
        Lex x = lexOf(f, reinterpret_cast<const uint8_t*>(b.text()), b.len, 0);
        for (int i = 0; i < n; i++) {
            double num, off;
            x.skip();
            if (!x.number(&num)) break;
            x.skip();
            if (!x.number(&off)) break;
            Entry* e = entryOf(f, whole32(num));
            if (e && e->type != 1) { *e = {}; e->type = 2; e->at = static_cast<uint32_t>(h); e->index = static_cast<uint32_t>(i); }
        }
        x.release();
        b.release();
    }
}

// ---------------------------------------------------------------------------
// The lock (chapter 7.6)
// ---------------------------------------------------------------------------
const uint8_t FILLING[32] = {0x28, 0xBF, 0x4E, 0x5E, 0x4E, 0x75, 0x8A, 0x41, 0x64, 0x00, 0x4E, 0x56, 0xFF, 0xFA, 0x01, 0x08, 0x2E, 0x2E, 0x00, 0xB6, 0xD0, 0x68, 0x3E, 0x80, 0x2F, 0x0C, 0xA9, 0xFE, 0x64, 0x53, 0x69, 0x7A};
void padded(const char* t, uint8_t out[32]) { size_t n = strlen(t); if (n > 32) n = 32; memcpy(out, t, n); memcpy(out + n, FILLING, 32 - n); }
void hardHash(int revision, const uint8_t* pass, uint32_t passLen, const uint8_t* salt, const uint8_t* user, uint8_t out[32]) { // user: 48 bytes or null
    uint8_t t[127 + 8 + 48], k[64];
    memcpy(t, pass, passLen); memcpy(t + passLen, salt, 8);
    if (user) memcpy(t + passLen + 8, user, 48);
    sha256(t, passLen + 8 + (user ? 48 : 0), k);
    if (revision >= 6) {
        const uint32_t most = 64 * (127 + 64 + 48);
        uint8_t* m = static_cast<uint8_t*>(kmallocAny(most));
        uint32_t size = 32;
        for (int round = 0; m; round++) {
            const uint32_t one = passLen + size + (user ? 48 : 0), all = one * 64;
            memcpy(m, pass, passLen); memcpy(m + passLen, k, size);
            if (user) memcpy(m + passLen + size, user, 48);
            for (uint32_t i = 1; i < 64; i++) memcpy(m + i * one, m, one);
            uint8_t plan[240], last[16];
            const int rounds = aes_expand_key(k, 16, plan);
            memcpy(last, k + 16, 16);
            for (uint32_t i = 0; i < all; i += 16) { for (int j = 0; j < 16; j++) last[j] ^= m[i + static_cast<uint32_t>(j)]; aes_encrypt_block(plan, rounds, last, last); memcpy(m + i, last, 16); }
            int sum = 0;
            for (int j = 0; j < 16; j++) sum += m[j];
            size = hash_digest(sum % 3 == 0 ? HASH_SHA256 : sum % 3 == 1 ? HASH_SHA384 : HASH_SHA512, m, all, k);
            if (round >= 63 && m[all - 1] <= round - 32) break;
        }
        kfree(m);
    }
    memcpy(out, k, 32);
}
PdfWhy unlock(Pdf& f, const char* password) {
    const Obj* raw = rawOf(f.trailer, "Encrypt");
    if (raw->kind == REF) f.lockId = raw->ref.id;
    const Obj& e = follow(f, *raw);
    if (!isDict(e)) return PDF_OK;
    if (!is(get(f, e, "Filter"), "Standard")) return PDF_UNKNOWN_LOCK;
    const int v = intOf(get(f, e, "V")), r = intOf(get(f, e, "R"));
    const Obj &o = get(f, e, "O"), &u = get(f, e, "U"), &id = item(f, get(f, f.trailer, "ID"), 0);
    int bits = intOf(get(f, e, "Length"), 40);
    if (bits < 40) bits *= 8;
    f.keyLen = v == 1 ? 5 : bits / 8;
    if (f.keyLen < 5 || f.keyLen > 16) f.keyLen = v >= 4 ? 16 : 5;
    int kind[2] = {1, 1};
    if (v >= 4) {
        const char* const WHICH[2] = {"StmF", "StrF"};
        for (int i = 0; i < 2; i++) {
            const Obj& name = get(f, e, WHICH[i]);
            const Obj& how = get(f, get(f, get(f, e, "CF"), name.kind == NAME ? name.s : "Identity"), "CFM");
            kind[i] = name.kind != NAME || is(name, "Identity") || is(how, "None") ? 0 : is(how, "V2") ? 1 : is(how, "AESV2") ? 2 : is(how, "AESV3") ? 3 : -1;
            if (kind[i] < 0) return PDF_UNKNOWN_LOCK;
        }
        if (v == 4) f.keyLen = 16;
    } else if (v != 1 && v != 2) return PDF_UNKNOWN_LOCK;
    bool good = false;
    if (v == 5) {
        const Obj &oe = get(f, e, "OE"), &ue = get(f, e, "UE");
        if (o.kind != STR || o.n < 48 || u.kind != STR || u.n < 48 || oe.kind != STR || oe.n < 32 || ue.kind != STR || ue.n < 32) return PDF_DAMAGED;
        const uint8_t *od = reinterpret_cast<const uint8_t*>(o.s), *ud = reinterpret_cast<const uint8_t*>(u.s), *p = reinterpret_cast<const uint8_t*>(password);
        uint32_t len = static_cast<uint32_t>(strlen(password));
        if (len > 127) len = 127;
        uint8_t h[32], zero[16] = {};
        hardHash(r, p, len, ud + 32, nullptr, h);
        if (memcmp(h, ud, 32) == 0) { hardHash(r, p, len, ud + 40, nullptr, h); aesOpen(h, 32, zero, reinterpret_cast<const uint8_t*>(ue.s), 32, f.key, false); good = true; }
        else {
            hardHash(r, p, len, od + 32, ud, h);
            if (memcmp(h, od, 32) == 0) { hardHash(r, p, len, od + 40, ud, h); aesOpen(h, 32, zero, reinterpret_cast<const uint8_t*>(oe.s), 32, f.key, false); good = true; }
        }
    } else {
        if (o.kind != STR || o.n < 32 || u.kind != STR || u.n < 16) return PDF_DAMAGED;
        const uint32_t rights = static_cast<uint32_t>(static_cast<int64_t>(numberOf(get(f, e, "P"))));
        const Obj& meta = get(f, e, "EncryptMetadata");
        for (int turn = 0; turn < 2 && !good; turn++) { // as the user's password, then as the owner's
            uint8_t pass[32], sum[16];
            padded(password, pass);
            if (turn) {
                Md5Ctx m;
                md5_init(&m); md5_update(&m, pass, 32); md5_final(&m, sum);
                if (r >= 3) for (int i = 0; i < 50; i++) { md5_init(&m); md5_update(&m, sum, 16); md5_final(&m, sum); }
                memcpy(pass, o.s, 32);
                for (int i = r >= 3 ? 19 : 0; i >= 0; i--) { uint8_t k[16]; for (int j = 0; j < 16; j++) k[j] = static_cast<uint8_t>(sum[j] ^ i); rc4(k, f.keyLen, pass, 32); }
            }
            Md5Ctx m;
            md5_init(&m);
            md5_update(&m, pass, 32); md5_update(&m, reinterpret_cast<const uint8_t*>(o.s), 32);
            const uint8_t p4[4] = {static_cast<uint8_t>(rights), static_cast<uint8_t>(rights >> 8), static_cast<uint8_t>(rights >> 16), static_cast<uint8_t>(rights >> 24)};
            md5_update(&m, p4, 4);
            if (id.kind == STR) md5_update(&m, reinterpret_cast<const uint8_t*>(id.s), id.n);
            if (r >= 4 && meta.kind == BOOL && !meta.num) { const uint8_t ff[4] = {255, 255, 255, 255}; md5_update(&m, ff, 4); }
            md5_final(&m, sum);
            if (r >= 3) for (int i = 0; i < 50; i++) { md5_init(&m); md5_update(&m, sum, static_cast<uint32_t>(f.keyLen)); md5_final(&m, sum); }
            memcpy(f.key, sum, 16);
            uint8_t check[32];
            if (r == 2) { memcpy(check, FILLING, 32); rc4(f.key, f.keyLen, check, 32); good = u.n >= 32 && memcmp(check, u.s, 32) == 0; }
            else {
                md5_init(&m); md5_update(&m, FILLING, 32);
                if (id.kind == STR) md5_update(&m, reinterpret_cast<const uint8_t*>(id.s), id.n);
                md5_final(&m, check);
                for (int i = 0; i < 20; i++) { uint8_t k[16]; for (int j = 0; j < 16; j++) k[j] = static_cast<uint8_t>(f.key[j] ^ i); rc4(k, f.keyLen, check, 16); }
                good = memcmp(check, u.s, 16) == 0;
            }
        }
    }
    if (!good) return PDF_LOCKED;
    f.lock = kind[0]; f.textLock = kind[1];
    // What was read before the key was known has locked texts in it.
    const int keep = f.lockId;
    for (int i = 0; i < f.entries; i++) if (i != keep) f.entry[i].obj = nullptr;
    return PDF_OK;
}

// ---------------------------------------------------------------------------
// Pages, texts, contents
// ---------------------------------------------------------------------------
void pagesOf(Pdf& f, const Obj& node, int depth, int* work) {
    if (!isDict(node) || depth > 60 || ++*work > 400000 || taskStackLeft() < 20000) return;
    const Obj& kids = get(f, node, "Kids");
    if (kids.kind != ARR) { if (Obj** q = f.page.add()) *q = const_cast<Obj*>(&node); return; }
    for (uint32_t i = 0; i < kids.n; i++) { const Obj& k = item(f, kids, i); if (&k != &node) pagesOf(f, k, depth + 1, work); }
}
const Obj& inherited(Pdf& f, const Obj& page, const char* key) {
    const Obj* p = &page;
    for (int i = 0; i < 60 && isDict(*p); i++) { const Obj& v = get(f, *p, key); if (v.kind != NUL) return v; p = &get(f, *p, "Parent"); }
    return NONE;
}
int putLetter(char* t, uint32_t c) {
    if (c < 0x80) { t[0] = static_cast<char>(c); return 1; }
    if (c < 0x800) { t[0] = static_cast<char>(0xC0 | c >> 6); t[1] = static_cast<char>(0x80 | (c & 63)); return 2; }
    if (c < 0x10000) { t[0] = static_cast<char>(0xE0 | c >> 12); t[1] = static_cast<char>(0x80 | (c >> 6 & 63)); t[2] = static_cast<char>(0x80 | (c & 63)); return 3; }
    t[0] = static_cast<char>(0xF0 | (c >> 18 & 7)); t[1] = static_cast<char>(0x80 | (c >> 12 & 63)); t[2] = static_cast<char>(0x80 | (c >> 6 & 63)); t[3] = static_cast<char>(0x80 | (c & 63));
    return 4;
}
void plainText(const Obj& o, char* out, size_t cap) { // UTF-16 or the PDF's own set
    size_t k = 0;
    out[0] = '\0';
    if (o.kind != STR) return;
    const uint8_t* d = reinterpret_cast<const uint8_t*>(o.s);
    if (o.n >= 3 && d[0] == 0xEF && d[1] == 0xBB && d[2] == 0xBF) { copyText(out, static_cast<uint32_t>(cap), o.s + 3); return; }
    const bool wide = o.n >= 2 && ((d[0] == 0xFE && d[1] == 0xFF) || (d[0] == 0xFF && d[1] == 0xFE)), low = wide && d[0] == 0xFF;
    for (uint32_t i = wide ? 2 : 0; i < o.n && k + 5 < cap;) {
        uint32_t c = d[i++];
        if (wide) {
            if (i >= o.n) break;
            c = low ? c | static_cast<uint32_t>(d[i]) << 8 : c << 8 | d[i];
            i++;
            if (c >= 0xD800 && c < 0xDC00 && i + 1 < o.n) { const uint32_t e = low ? d[i] | static_cast<uint32_t>(d[i + 1]) << 8 : static_cast<uint32_t>(d[i]) << 8 | d[i + 1]; i += 2; c = 0x10000 + ((c & 0x3FF) << 10) + (e & 0x3FF); }
        } else if (c >= 0x80 && c < 0xA0) c = WIN_CODE[c];
        if (c < 32) c = ' ';
        k += static_cast<size_t>(putLetter(out + k, c));
    }
    out[k] = '\0';
}
int pageOf(Pdf& f, const Obj& o) { // the number of a page object
    const Obj& p = follow(f, o);
    if (p.kind == NUM) return intOf(p);
    for (int i = 0; i < f.page.n; i++) if (f.page.at[i] == &p) return i;
    return -1;
}
const Obj& named(Pdf& f, const Obj& node, const char* key, int depth) { // in a name tree
    if (depth > 40 || taskStackLeft() < 20000) return NONE;
    const Obj &names = get(f, node, "Names"), &kids = get(f, node, "Kids");
    for (uint32_t i = 0; names.kind == ARR && i + 1 < names.n; i += 2) { const Obj& k = item(f, names, i); if (k.kind == STR && same(k.s, key)) return item(f, names, i + 1); }
    for (uint32_t i = 0; kids.kind == ARR && i < kids.n; i++) {
        const Obj &k = item(f, kids, i), &lim = get(f, k, "Limits");
        const Obj &a = item(f, lim, 0), &b = item(f, lim, 1);
        if (a.kind == STR && b.kind == STR && (strcmp(key, a.s) < 0 || strcmp(key, b.s) > 0)) continue;
        const Obj& v = named(f, k, key, depth + 1);
        if (v.kind != NUL) return v;
    }
    return NONE;
}
int targetOf(Pdf& f, const Obj& o) {
    const Obj* d = &follow(f, o);
    if (d->kind == NAME || d->kind == STR) {
        const Obj& root = get(f, f.trailer, "Root");
        const Obj& old = get(f, get(f, root, "Dests"), d->s);
        d = old.kind != NUL ? &old : &named(f, get(f, get(f, root, "Names"), "Dests"), d->s, 0);
    }
    if (isDict(*d)) d = &get(f, *d, "D");
    return d->kind == ARR && d->n ? pageOf(f, d->items[0]) : -1;
}
}

#include "pdf_font.inc"
#include "pdf_draw.inc"

// ---------------------------------------------------------------------------
// For others
// ---------------------------------------------------------------------------
Pdf* pdfOpen(const uint8_t* d, size_t n, const char* password, PdfWhy* why) {
    *why = PDF_NOT;
    size_t start = 0;
    const size_t head = n > 4096 ? 4096 : n;
    while (start + 5 <= head && memcmp(d + start, "%PDF-", 5) != 0) start++;
    if (start + 5 > head || n > 0xFFFFFFF0u) return nullptr;
    Pdf* p = static_cast<Pdf*>(kmallocAny(sizeof(Pdf)));
    *why = PDF_MEMORY;
    if (!p) return nullptr;
    memset(static_cast<void*>(p), 0, sizeof(Pdf));
    Pdf& f = *p;
    f.d = d; f.n = n;
    f.keep.limit = 512u << 20;
    bool ok = false;
    for (size_t i = n > 9 ? n - 9 : 0, k = 0; i > 0 && k < 4096 && !ok; i--, k++) if (memcmp(d + i, "startxref", 9) == 0) {
        Lex x = lexOf(f, d, n, i + 9);
        x.refs = false;
        const Obj at = x.next();
        x.release();
        if (at.kind == NUM && at.num >= 0) { ok = tableAt(f, static_cast<size_t>(at.num), 0); if (!ok && start) { forget(f); f.trailer = NONE; ok = tableAt(f, static_cast<size_t>(at.num), start); } }
        break;
    }
    *why = PDF_DAMAGED;
    for (int turn = ok ? 0 : 1; turn < 2; turn++) {
        if (turn) { repair(f); f.lock = f.textLock = 0; }
        const PdfWhy w = unlock(f, password);
        if (w != PDF_OK && (w != PDF_DAMAGED || turn)) { *why = w; if (w == PDF_LOCKED || w == PDF_UNKNOWN_LOCK || turn) { pdfClose(p); return nullptr; } }
        if (turn) {
            repairPacked(f);
            if (!isDict(get(f, f.trailer, "Root"))) for (int i = 0; i < f.entries; i++) if (f.entry[i].type) { // no trailer: the catalogue says what it is
                const Obj& o = *load(f, i);
                if (!isDict(o) || !is(get(f, o, "Type"), "Catalog")) continue;
                Pair* q = static_cast<Pair*>(f.keep.get(sizeof(Pair)));
                if (!q) break;
                q->key = "Root"; q->value = o;
                f.trailer = NONE; f.trailer.kind = DICT; f.trailer.n = 1; f.trailer.pairs = q;
            }
        }
        const Obj& root = get(f, f.trailer, "Root");
        int work = 0;
        f.page.n = 0;
        const Obj& tree = get(f, root, "Pages");
        if (isDict(tree)) pagesOf(f, tree, 0, &work);
        if (f.page.n) for (int i = 0, bad = 0; i < f.page.n; i++) { if (rawOf(*f.page.at[i], "Contents")->kind == NUL && rawOf(*f.page.at[i], "Type")->kind == NUL) bad++; if (bad == f.page.n && !turn) f.page.n = 0; }
        if (!f.page.n && turn) for (int i = 0; i < f.entries; i++) if (f.entry[i].type) { const Obj& o = *load(f, i); if (isDict(o) && is(get(f, o, "Type"), "Page")) if (Obj** q = f.page.add()) *q = const_cast<Obj*>(&o); }
        if (f.page.n) break;
    }
    if (!f.page.n) { pdfClose(p); return nullptr; }
    plainText(get(f, get(f, f.trailer, "Info"), "Title"), f.name, sizeof(f.name));
    *why = PDF_OK;
    return p;
}
void pdfClose(Pdf* p) {
    if (!p) return;
    Pdf& f = *p;
    for (int i = 0; i < f.fonts.n; i++) fontRelease(*f.fonts.at[i]);
    f.fonts.release();
    for (int i = 0; i < f.packed.n; i++) f.packed.at[i]->b.release();
    f.packed.release();
    for (int i = 0; i < f.colors.n; i++) colorsRelease(*f.colors.at[i]);
    f.colors.release();
    f.page.release(); f.chars.release(); f.links.release(); f.titles.release();
    kfree(f.entry);
    f.keep.release();
    memset(f.key, 0, sizeof(f.key));
    kfree(p);
}
int pdfPages(Pdf* p) { return p->page.n; }
const char* pdfName(Pdf* p) { return p->name; }
const PdfChar* pdfChars(Pdf* p, int* n) { *n = p->chars.n; return p->chars.at; }
int pdfMissing(Pdf* p) { return p->missing; }
const PdfLink* pdfLinks(Pdf* p, int page, int* n) {
    Pdf& f = *p;
    f.links.n = 0;
    *n = 0;
    if (page < 0 || page >= f.page.n) return nullptr;
    const Frame at = frameOf(f, page, 0, 0);
    const Obj& all = get(f, *f.page.at[page], "Annots");
    for (uint32_t i = 0; all.kind == ARR && i < all.n && i < 5000; i++) {
        const Obj& a = item(f, all, i);
        if (!is(get(f, a, "Subtype"), "Link")) continue;
        const Obj &r = get(f, a, "Rect"), &act = get(f, a, "A"), &dest = get(f, a, "Dest");
        if (r.kind != ARR || r.n < 4) continue;
        PdfLink l = {0, 0, 0, 0, -1, nullptr};
        if (dest.kind != NUL) l.page = targetOf(f, dest);
        else if (is(get(f, act, "S"), "GoTo")) l.page = targetOf(f, get(f, act, "D"));
        else if (is(get(f, act, "S"), "URI")) { const Obj& u = get(f, act, "URI"); if (u.kind == STR) l.url = u.s; }
        if (l.page < 0 && !l.url) continue;
        const Pt a0 = on(at.m, {static_cast<F>(numberOf(item(f, r, 0))), static_cast<F>(numberOf(item(f, r, 1)))}), a1 = on(at.m, {static_cast<F>(numberOf(item(f, r, 2))), static_cast<F>(numberOf(item(f, r, 3)))});
        l.x = whole((a0.x < a1.x ? a0.x : a1.x) * 16); l.y = whole((a0.y < a1.y ? a0.y : a1.y) * 16);
        l.w = whole(absOf(a0.x - a1.x) * 16); l.h = whole(absOf(a0.y - a1.y) * 16);
        if (PdfLink* q = f.links.add()) *q = l;
    }
    *n = f.links.n;
    return f.links.at;
}
namespace {
void titlesOf(Pdf& f, const Obj& first, int level) {
    const Obj* o = &first;
    for (int i = 0; i < 5000 && isDict(*o) && f.titles.n < 20000 && level < 12 && taskStackLeft() > 20000; i++) {
        char t[256];
        plainText(get(f, *o, "Title"), t, sizeof(t));
        const Obj &dest = get(f, *o, "Dest"), &act = get(f, *o, "A");
        if (PdfTitle* q = f.titles.add()) { q->text = f.keep.copy(t, strlen(t)); if (!q->text) q->text = ""; q->level = level; q->page = dest.kind != NUL ? targetOf(f, dest) : targetOf(f, get(f, act, "D")); }
        const Obj& kids = get(f, *o, "First");
        if (isDict(kids)) titlesOf(f, kids, level + 1);
        const Obj& next = get(f, *o, "Next");
        if (&next == o) break;
        o = &next;
    }
}
}
const PdfTitle* pdfTitles(Pdf* p, int* n) {
    if (!p->titled) { p->titled = true; titlesOf(*p, get(*p, get(*p, get(*p, p->trailer, "Root"), "Outlines"), "First"), 0); }
    *n = p->titles.n;
    return p->titles.at;
}
bool pdfGone(Pdf*) { return false; }
