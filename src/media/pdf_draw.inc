// Part of pdf.cpp: what a page says, turned into pixels.

namespace {
// ---- Functions ----
F power(F x, F y) { // by the processor's logarithm
    if (x <= 0) return y == 0 ? 1.0f : 0.0f;
    if (y == 1) return x;
    long double t, r;
    asm("fyl2x" : "=t"(t) : "0"(static_cast<long double>(x)), "u"(static_cast<long double>(y)) : "st(1)"); // y * log2(x)
    if (t > 120) return 1e30f;
    if (t < -120) return 0;
    const int n = whole(static_cast<F>(t));
    asm("f2xm1" : "=t"(r) : "0"(t - n));
    return static_cast<F>(r + 1) * (n >= 0 ? static_cast<F>(1ull << (n > 62 ? 62 : n)) * (n > 62 ? static_cast<F>(1ull << (n - 62)) : 1.0f) : 1.0f / (static_cast<F>(1ull << (-n > 62 ? 62 : -n)) * (-n > 62 ? static_cast<F>(1ull << (-n - 62)) : 1.0f)));
}
F logOf(F x) { long double r; if (x <= 0) return 0; asm volatile("fldln2\n\tfxch\n\tfyl2x" : "=t"(r) : "0"(static_cast<long double>(x))); return static_cast<F>(r); }
F held(F v, F lo, F hi) { return v != v ? lo : v < lo ? lo : v > hi ? hi : v; }
enum PsOp : uint8_t { P_NUM, P_IF, P_IFELSE, P_JUMP, P_ABS, P_ADD, P_AND, P_ATAN, P_BITSHIFT, P_CEIL, P_COPY, P_COS, P_CVI, P_CVR, P_DIV, P_DUP, P_EQ, P_EXCH, P_EXP, P_FALSE, P_FLOOR, P_GE, P_GT, P_IDIV, P_INDEX, P_LE, P_LN, P_LOG, P_LT, P_MOD, P_MUL, P_NE, P_NEG, P_NOT, P_OR, P_POP, P_ROLL, P_ROUND, P_SIN, P_SQRT, P_SUB, P_TRUE, P_TRUNC, P_XOR, P_OPS };
const char* const PS_NAMES[P_OPS] = {"", "if", "ifelse", "", "abs", "add", "and", "atan", "bitshift", "ceiling", "copy", "cos", "cvi", "cvr", "div", "dup", "eq", "exch", "exp", "false", "floor", "ge", "gt", "idiv", "index", "le", "ln", "log", "lt", "mod", "mul", "ne", "neg", "not", "or", "pop", "roll", "round", "sin", "sqrt", "sub", "true", "truncate", "xor"};
struct PsStep { PsOp op; F v; int to; };
}
namespace {
struct Tint { // a function of the document
    int kind;                   // 0 samples, 2 a power, 3 pieces, 4 a little program, -1: as it comes in
    int in, out;
    F domain[16], range[64];
    bool ranged;
    F c0[32], c1[32], e;
    int size[8], bits;
    F encode[64], decode[64];
    Buffer data;
    Tint** part;
    F* bound;
    int parts;
    List<PsStep> code;
};
void tintRelease(Tint* t) {
    if (!t) return;
    for (int i = 0; i < t->parts; i++) tintRelease(t->part[i]);
    kfree(t->part); kfree(t->bound);
    t->data.release(); t->code.release();
    kfree(t);
}
void program(Lex& x, Tint& t, int depth) { // after "{"
    int block[2] = {-1, -1}, ends[2] = {-1, -1}, have = 0;
    while (t.code.n < 5000 && depth < 20) {
        const Obj o = x.next();
        if (o.kind == END) return;
        if (o.kind == NUM) { if (PsStep* s = t.code.add()) *s = {P_NUM, static_cast<F>(o.num), 0}; continue; }
        if (o.kind == BOOL) { if (PsStep* s = t.code.add()) *s = {P_NUM, static_cast<F>(o.num), 0}; continue; }
        if (o.kind != OP) continue;
        if (o.s[0] == '}') return;
        if (o.s[0] == '{') { // a jump over it stands before
            const int at = t.code.n;
            if (PsStep* s = t.code.add()) *s = {P_JUMP, 0, 0};
            program(x, t, depth + 1);
            if (have == 2) { block[0] = block[1]; ends[0] = ends[1]; have = 1; }
            block[have] = at; ends[have++] = t.code.n;
            // room for the jump behind it
            if (PsStep* s = t.code.add()) *s = {P_JUMP, 0, t.code.n};
            continue;
        }
        if (same(o.s, "if") && have >= 1 && t.code.n) { const int b = block[have - 1]; t.code.at[b] = {P_IF, 0, ends[have - 1] + 1}; have = 0; continue; }
        if (same(o.s, "ifelse") && have == 2) {
            t.code.at[block[0]] = {P_IF, 0, block[1] + 1};          // not true: into the second
            t.code.at[ends[0]] = {P_JUMP, 0, ends[1] + 1};
            t.code.at[block[1]] = {P_JUMP, 0, block[1] + 1};
            have = 0;
            continue;
        }
        for (int i = P_ABS; i < P_OPS; i++) if (same(o.s, PS_NAMES[i])) { if (PsStep* s = t.code.add()) *s = {static_cast<PsOp>(i), 0, 0}; break; }
    }
}
Tint* tintOf(Pdf& f, const Obj& o, int depth = 0) {
    if (depth > 6) return nullptr;
    Tint* t = static_cast<Tint*>(kmallocAny(sizeof(Tint)));
    if (!t) return nullptr;
    memset(static_cast<void*>(t), 0, sizeof(Tint));
    if (!isDict(o)) { t->kind = -1; t->in = t->out = 1; return t; } // Identity
    t->kind = intOf(get(f, o, "FunctionType"), -2);
    const Obj &dom = get(f, o, "Domain"), &ran = get(f, o, "Range");
    t->in = dom.kind == ARR ? static_cast<int>(dom.n / 2) : 1;
    if (t->in < 1 || t->in > 8) { tintRelease(t); return nullptr; }
    for (int i = 0; i < t->in * 2; i++) t->domain[i] = static_cast<F>(numberOf(item(f, dom, static_cast<uint32_t>(i)), i & 1));
    t->ranged = ran.kind == ARR && ran.n >= 2;
    t->out = t->ranged ? static_cast<int>(ran.n / 2) : 1;
    if (t->out > 32) t->out = 32;
    for (int i = 0; i < t->out * 2 && t->ranged; i++) t->range[i] = static_cast<F>(numberOf(item(f, ran, static_cast<uint32_t>(i))));
    bool ok = true;
    if (t->kind == 2) {
        const Obj &a = get(f, o, "C0"), &b = get(f, o, "C1");
        const uint32_t n = a.kind == ARR ? a.n : b.kind == ARR ? b.n : 1;
        t->out = n > 32 ? 32 : static_cast<int>(n);
        for (int i = 0; i < t->out; i++) { t->c0[i] = static_cast<F>(numberOf(item(f, a, static_cast<uint32_t>(i)), 0)); t->c1[i] = static_cast<F>(numberOf(item(f, b, static_cast<uint32_t>(i)), 1)); }
        t->e = static_cast<F>(numberOf(get(f, o, "N"), 1));
    } else if (t->kind == 0) {
        const Obj &size = get(f, o, "Size"), &en = get(f, o, "Encode"), &de = get(f, o, "Decode");
        t->bits = intOf(get(f, o, "BitsPerSample"), 8);
        ok = t->ranged && t->in <= 4 && (t->bits == 1 || t->bits == 2 || t->bits == 4 || t->bits == 8 || t->bits == 12 || t->bits == 16 || t->bits == 24 || t->bits == 32);
        for (int i = 0; i < t->in && ok; i++) {
            t->size[i] = intOf(item(f, size, static_cast<uint32_t>(i)));
            if (t->size[i] < 1 || t->size[i] > 100000) ok = false;
            t->encode[i * 2] = static_cast<F>(numberOf(item(f, en, static_cast<uint32_t>(i * 2)), 0)); t->encode[i * 2 + 1] = static_cast<F>(numberOf(item(f, en, static_cast<uint32_t>(i * 2 + 1)), t->size[i] - 1));
        }
        for (int i = 0; i < t->out * 2; i++) t->decode[i] = static_cast<F>(numberOf(item(f, de, static_cast<uint32_t>(i)), static_cast<double>(t->range[i])));
        if (ok) unpack(f, o, t->data);
    } else if (t->kind == 3) {
        const Obj &fs = get(f, o, "Functions"), &bs = get(f, o, "Bounds"), &en = get(f, o, "Encode");
        const int n = fs.kind == ARR && fs.n <= 2000 ? static_cast<int>(fs.n) : 0;
        t->part = static_cast<Tint**>(kmallocAny(static_cast<size_t>(n + 1) * sizeof(Tint*)));
        t->bound = static_cast<F*>(kmallocAny(static_cast<size_t>(n * 3 + 3) * sizeof(F)));
        ok = n > 0 && t->part && t->bound;
        for (int i = 0; i < n && ok; i++) {
            t->part[i] = tintOf(f, item(f, fs, static_cast<uint32_t>(i)), depth + 1);
            if (!t->part[i]) { ok = false; break; }
            t->parts = i + 1;
            if (t->part[i]->in != 1) { ok = false; break; }
            t->bound[i] = i + 1 < n ? static_cast<F>(numberOf(item(f, bs, static_cast<uint32_t>(i)))) : t->domain[1];
            t->bound[n + i * 2] = static_cast<F>(numberOf(item(f, en, static_cast<uint32_t>(i * 2)), 0)); t->bound[n + i * 2 + 1] = static_cast<F>(numberOf(item(f, en, static_cast<uint32_t>(i * 2 + 1)), 1));
        }
        if (ok) t->out = t->part[0]->out;
    } else if (t->kind == 4) {
        Buffer b;
        unpack(f, o, b);
        Lex x = lexOf(f, reinterpret_cast<const uint8_t*>(b.text()), b.len, 0);
        Arena own;
        x.arena = &own; x.refs = false;
        const Obj first = x.next();
        ok = t->ranged && first.kind == OP && first.s[0] == '{';
        if (ok) program(x, *t, 0);
        x.release(); own.release(); b.release();
    } else ok = false;
    if ((t->kind == 2 || t->kind == 3) && t->in != 1) ok = false;
    if (!ok) { tintRelease(t); return nullptr; }
    return t;
}
F sampleOf(const Tint& t, uint32_t i) {
    const uint64_t bit = static_cast<uint64_t>(i) * static_cast<uint64_t>(t.bits);
    const size_t at = static_cast<size_t>(bit / 8);
    const uint8_t* d = reinterpret_cast<const uint8_t*>(t.data.text());
    if (at + static_cast<size_t>((t.bits + 7) / 8) > t.data.len) return 0;
    if (t.bits == 8) return static_cast<F>(d[at]) / 255;
    if (t.bits == 16) return static_cast<F>(be16(d + at)) / 65535;
    if (t.bits == 32) return static_cast<F>(static_cast<double>(be32(d + at)) / 4294967295.0);
    if (t.bits == 24) return static_cast<F>(d[at] << 16 | d[at + 1] << 8 | d[at + 2]) / 16777215;
    if (t.bits == 12) { const uint32_t v = bit & 7 ? (static_cast<uint32_t>(d[at] & 15) << 8 | d[at + 1]) : (static_cast<uint32_t>(d[at]) << 4 | d[at + 1] >> 4); return static_cast<F>(v) / 4095; }
    const uint32_t most = (1u << t.bits) - 1;
    return static_cast<F>(d[at] >> (8 - t.bits - static_cast<int>(bit & 7)) & most) / static_cast<F>(most);
}
void useTint(const Tint& t, const F* in, F* out) {
    F x[8];
    for (int i = 0; i < t.in; i++) x[i] = held(in[i], t.domain[i * 2], t.domain[i * 2 + 1]);
    if (t.kind == -1) { out[0] = in[0]; return; }
    if (t.kind == 2) { const F p = power(x[0], t.e); for (int i = 0; i < t.out; i++) out[i] = t.c0[i] + p * (t.c1[i] - t.c0[i]); }
    else if (t.kind == 3) {
        int k = 0;
        while (k + 1 < t.parts && x[0] >= t.bound[k]) k++;
        const F lo = k ? t.bound[k - 1] : t.domain[0], hi = t.bound[k], a = t.bound[t.parts + k * 2], b = t.bound[t.parts + k * 2 + 1];
        const F v = hi > lo ? a + (x[0] - lo) * (b - a) / (hi - lo) : a;
        useTint(*t.part[k], &v, out);
    } else if (t.kind == 0) {
        int at[8];
        F part[8];
        for (int i = 0; i < t.in; i++) {
            const F lo = t.domain[i * 2], hi = t.domain[i * 2 + 1];
            F v = hi > lo ? t.encode[i * 2] + (x[i] - lo) * (t.encode[i * 2 + 1] - t.encode[i * 2]) / (hi - lo) : 0;
            v = held(v, 0, static_cast<F>(t.size[i] - 1));
            at[i] = static_cast<int>(v);
            if (at[i] >= t.size[i] - 1 && at[i] > 0) at[i] = t.size[i] - 2;
            part[i] = v - static_cast<F>(at[i]);
        }
        for (int j = 0; j < t.out; j++) {
            F sum = 0;
            for (int c = 0; c < 1 << t.in; c++) {
                F w = 1;
                uint32_t index = 0, step = 1;
                for (int i = 0; i < t.in; i++) { const int up = c >> i & 1; w *= up ? part[i] : 1 - part[i]; int q = at[i] + up; if (q >= t.size[i]) q = t.size[i] - 1; index += static_cast<uint32_t>(q) * step; step *= static_cast<uint32_t>(t.size[i]); }
                if (w > 0) sum += w * sampleOf(t, index * static_cast<uint32_t>(t.out) + static_cast<uint32_t>(j));
            }
            out[j] = t.decode[j * 2] + sum * (t.decode[j * 2 + 1] - t.decode[j * 2]);
        }
    } else {
        F s[110];
        int n = 0;
        for (int i = 0; i < t.in; i++) s[n++] = x[i];
        int work = 0;
        auto i32 = [](F v) { return static_cast<int>(held(v, -2e9f, 2e9f)); };
        for (int i = 0; i < t.code.n && work < 20000 && n < 100; i++, work++) {
            const PsStep& q = t.code.at[i];
            if (q.op == P_NUM) { s[n++] = q.v; continue; }
            if (q.op == P_TRUE || q.op == P_FALSE) { s[n++] = q.op == P_TRUE ? 1.0f : 0.0f; continue; }
            if (q.op == P_JUMP) { if (q.to > i) i = q.to - 1; continue; }
            if (n < 1) break;
            F& a = s[n - 1];
            switch (q.op) {
                case P_IF: n--; if (s[n] == 0) i = q.to - 1; continue;
                case P_ABS: a = absOf(a); continue;
                case P_NEG: a = -a; continue;
                case P_CEIL: a = -static_cast<F>(whole(-a)); continue;
                case P_FLOOR: a = static_cast<F>(whole(a)); continue;
                case P_ROUND: a = static_cast<F>(whole(a + 0.5f)); continue;
                case P_TRUNC: case P_CVI: a = static_cast<F>(i32(a)); continue;
                case P_CVR: continue;
                case P_SQRT: a = root(a); continue;
                case P_SIN: a = sine(a * PI / 180); continue;
                case P_COS: a = cosine(a * PI / 180); continue;
                case P_LN: a = logOf(a); continue;
                case P_LOG: a = logOf(a) / 2.302585f; continue;
                case P_NOT: a = a == 0 ? 1.0f : a == 1 ? 0.0f : static_cast<F>(~i32(a)); continue;
                case P_DUP: s[n] = a; n++; continue;
                case P_POP: n--; continue;
                case P_INDEX: { const int k = i32(a); if (k >= 0 && k < n - 1) a = s[n - 2 - k]; continue; }
                case P_COPY: { const int k = i32(a); n--; if (k > 0 && k <= n && n + k < 100) for (int j = 0; j < k; j++, n++) s[n] = s[n - k]; continue; }
                default: break;
            }
            if (n < 2) break;
            if (q.op == P_ROLL) {
                int j = i32(s[n - 1]);
                const int k = i32(s[n - 2]);
                n -= 2;
                if (k > 0 && k <= n) { j = ((j % k) + k) % k; F r[110]; for (int m = 0; m < k; m++) r[(m + j) % k] = s[n - k + m]; for (int m = 0; m < k; m++) s[n - k + m] = r[m]; }
                continue;
            }
            const F b = s[n - 1];
            F& c = s[n - 2];
            if (q.op == P_EXCH) { s[n - 1] = c; c = b; continue; }
            n--;
            switch (q.op) {
                case P_ADD: c += b; break; case P_SUB: c -= b; break; case P_MUL: c *= b; break; case P_DIV: c = b != 0 ? c / b : 0; break;
                case P_IDIV: { const int d = i32(b); c = d ? static_cast<F>(static_cast<int64_t>(i32(c)) / d) : 0; break; }
                case P_MOD: { const int d = i32(b); c = d ? static_cast<F>(static_cast<int64_t>(i32(c)) % d) : 0; break; }
                case P_EXP: c = power(c, b); break;
                case P_ATAN: { F v = angle(c, b) * 180 / PI; if (v < 0) v += 360; c = v; break; }
                case P_EQ: c = c == b; break; case P_NE: c = c != b; break; case P_GT: c = c > b; break; case P_GE: c = c >= b; break; case P_LT: c = c < b; break; case P_LE: c = c <= b; break;
                case P_AND: c = static_cast<F>(i32(c) & i32(b)); break; case P_OR: c = static_cast<F>(i32(c) | i32(b)); break; case P_XOR: c = static_cast<F>(i32(c) ^ i32(b)); break;
                case P_BITSHIFT: { const int k = i32(b); c = k > 31 || k < -31 ? 0 : static_cast<F>(k >= 0 ? static_cast<int32_t>(static_cast<uint32_t>(i32(c)) << k) : i32(c) >> -k); break; }
                default: break;
            }
        }
        for (int j = 0; j < t.out; j++) { const int k = n - t.out + j; out[j] = k >= 0 ? s[k] : 0; }
    }
    if (t.ranged) for (int i = 0; i < t.out; i++) out[i] = held(out[i], t.range[i * 2], t.range[i * 2 + 1]);
}

// ---- Colours ----
enum ColorKind : uint8_t { C_GRAY, C_RGB, C_CMYK, C_LAB, C_TABLE, C_TINT, C_PATTERN };
struct Colors {
    const Obj* key;             // null: one of the simple ones
    ColorKind kind;
    int n;                      // numbers for one colour
    Colors* base;
    Tint* tint;
    bool none;                  // a separation called None
    Buffer table;
    int most;
    F range[4], white[3];
};
void colorsRelease(Colors& c) { tintRelease(c.tint); c.table.release(); kfree(&c); }
int byteOf(F v) { return static_cast<int>(held(v, 0, 1) * 255 + 0.5f); }
uint32_t rgbOf(F r, F g, F b) { return static_cast<uint32_t>(byteOf(r)) << 16 | static_cast<uint32_t>(byteOf(g)) << 8 | static_cast<uint32_t>(byteOf(b)); }
uint32_t inks(F c, F m, F y, F k) { // between the sixteen full mixtures of printing inks on paper
    static const uint8_t CORNER[16][3] = {{255, 255, 255}, {0, 174, 239}, {236, 0, 140}, {46, 49, 146}, {255, 242, 0}, {0, 166, 81}, {237, 28, 36}, {54, 54, 57}, {35, 31, 32}, {0, 18, 25}, {27, 0, 10}, {4, 2, 12}, {28, 26, 0}, {0, 19, 5}, {24, 1, 0}, {0, 0, 0}};
    const F v[4] = {held(c, 0, 1), held(m, 0, 1), held(y, 0, 1), held(k, 0, 1)};
    F s[3] = {0, 0, 0};
    for (int i = 0; i < 16; i++) { F w = 1; for (int j = 0; j < 4; j++) w *= i >> j & 1 ? v[j] : 1 - v[j]; if (w > 0) for (int j = 0; j < 3; j++) s[j] += w * CORNER[i][j]; }
    return rgbOf(s[0] / 255, s[1] / 255, s[2] / 255);
}
uint32_t colorOf(const Colors& c, const F* v) {
    switch (c.kind) {
        case C_GRAY: return rgbOf(v[0], v[0], v[0]);
        case C_RGB: return rgbOf(v[0], v[1], v[2]);
        case C_CMYK: return inks(v[0], v[1], v[2], v[3]);
        case C_LAB: {
            const F m = (v[0] + 16) / 116, l = m + v[1] / 500, n = m - v[2] / 200;
            auto g = [](F x) { return x >= 6.0f / 29 ? x * x * x : 108.0f / 841 * (x - 4.0f / 29); };
            const F x = 0.9505f * g(l), y = g(m), z = 1.089f * g(n);       // to the white of a screen
            auto s = [](F q) { return q <= 0.0031308f ? 12.92f * q : 1.055f * power(q, 1 / 2.4f) - 0.055f; };
            return rgbOf(s(3.2406f * x - 1.5372f * y - 0.4986f * z), s(-0.9689f * x + 1.8758f * y + 0.0415f * z), s(0.0557f * x - 0.204f * y + 1.057f * z));
        }
        case C_TABLE: {
            int i = static_cast<int>(held(v[0], 0, static_cast<F>(c.most)));
            F q[32] = {};
            const int n = c.base->n;
            if (n > 32) return 0;
            for (int k = 0; k < n; k++) { const size_t at = static_cast<size_t>(i * n + k); const F b = at < c.table.len ? static_cast<F>(static_cast<uint8_t>(c.table.data[at])) / 255 : 0; q[k] = c.base->kind == C_LAB ? (k ? c.base->range[k * 2 - 2] + b * (c.base->range[k * 2 - 1] - c.base->range[k * 2 - 2]) : b * 100) : b; }
            return colorOf(*c.base, q);
        }
        case C_TINT: { F q[32] = {}; if (!c.tint) return rgbOf(1 - v[0], 1 - v[0], 1 - v[0]); useTint(*c.tint, v, q); return colorOf(*c.base, q); }
        default: return 0;
    }
}
Colors* newColors(Pdf& f, const Obj* key, ColorKind kind, int n) {
    Colors* c = static_cast<Colors*>(kmallocAny(sizeof(Colors)));
    if (!c) return nullptr;
    memset(static_cast<void*>(c), 0, sizeof(Colors));
    c->key = key; c->kind = kind; c->n = n;
    Colors** q = f.colors.add();
    if (!q) { kfree(c); return nullptr; }
    *q = c;
    return c;
}
Colors* plainColors(Pdf& f, ColorKind kind) { for (int i = 0; i < f.colors.n; i++) if (!f.colors.at[i]->key && f.colors.at[i]->kind == kind) return f.colors.at[i]; return newColors(f, nullptr, kind, kind == C_GRAY ? 1 : kind == C_CMYK ? 4 : kind == C_PATTERN ? 0 : 3); }
Colors* colorsOf(Pdf& f, const Obj& given, const Obj* res, int depth = 0) { // null: not possible
    if (depth > 6) return nullptr;
    const Obj* o = &given;
    if (o->kind == NAME) {
        const char* s = o->s;
        if (same(s, "DeviceGray") || same(s, "G") || same(s, "CalGray")) return plainColors(f, C_GRAY);
        if (same(s, "DeviceRGB") || same(s, "RGB") || same(s, "CalRGB")) return plainColors(f, C_RGB);
        if (same(s, "DeviceCMYK") || same(s, "CMYK")) return plainColors(f, C_CMYK);
        if (same(s, "Pattern")) return plainColors(f, C_PATTERN);
        if (!res) return nullptr;
        o = &get(f, get(f, *res, "ColorSpace"), s);
        if (o->kind == NAME) return colorsOf(f, *o, nullptr, depth + 1);
    }
    if (o->kind != ARR || !o->n) return nullptr;
    for (int i = 0; i < f.colors.n; i++) if (f.colors.at[i]->key == o) return f.colors.at[i];
    const Obj &kind = item(f, *o, 0), &one = item(f, *o, 1);
    if (kind.kind != NAME) return nullptr;
    const char* s = kind.s;
    if (o->n == 1) return colorsOf(f, kind, nullptr, depth + 1);
    if (same(s, "CalGray")) return plainColors(f, C_GRAY);
    if (same(s, "CalRGB")) return plainColors(f, C_RGB);
    if (same(s, "ICCBased")) {
        const int n = intOf(get(f, one, "N"));
        if (n == 1 || n == 3 || n == 4) { const Obj& other = get(f, one, "Alternate"); if (n == 3 && other.kind == ARR && is(item(f, other, 0), "Lab")) return colorsOf(f, other, res, depth + 1); return plainColors(f, n == 1 ? C_GRAY : n == 3 ? C_RGB : C_CMYK); }
        return colorsOf(f, get(f, one, "Alternate"), res, depth + 1);
    }
    if (same(s, "Lab")) {
        Colors* c = newColors(f, o, C_LAB, 3);
        const Obj& r = get(f, one, "Range");
        for (uint32_t i = 0; c && i < 4; i++) c->range[i] = static_cast<F>(numberOf(item(f, r, i), i & 1 ? 100 : -100));
        return c;
    }
    if (same(s, "Pattern")) { Colors* b = colorsOf(f, one, res, depth + 1); Colors* c = newColors(f, o, C_PATTERN, 0); if (c) c->base = b; return c; }
    if (same(s, "Indexed") || same(s, "I")) {
        Colors* b = colorsOf(f, one, res, depth + 1);
        if (!b || b->kind == C_PATTERN || b->kind == C_TABLE) return nullptr;
        Colors* c = newColors(f, o, C_TABLE, 1);
        if (!c) return nullptr;
        c->base = b;
        c->most = intOf(item(f, *o, 2));
        if (c->most < 0) c->most = 0;
        if (c->most > 255) c->most = 255;
        const Obj& t = item(f, *o, 3);
        c->table.limit = 1u << 16;
        if (t.kind == STR) c->table.append(t.s, t.n); else unpack(f, t, c->table);
        return c;
    }
    if (same(s, "Separation") || same(s, "DeviceN")) {
        Colors* b = colorsOf(f, item(f, *o, 2), res, depth + 1);
        if (!b || b->kind == C_PATTERN || b->kind == C_TABLE) return nullptr;
        const int n = one.kind == ARR ? static_cast<int>(one.n) : 1;
        if (n < 1 || n > 32) return nullptr;
        Colors* c = newColors(f, o, C_TINT, n);
        if (!c) return nullptr;
        c->base = b;
        c->none = is(one, "None");
        c->tint = tintOf(f, item(f, *o, 3));
        if (c->tint && (c->tint->out < b->n || c->tint->in != n) && c->tint->kind != -1) { tintRelease(c->tint); c->tint = nullptr; }
        return c;
    }
    return nullptr;
}

// ---- The place of a page ----
struct Frame { Mat m; F w, h; };        // from the document's numbers to pixels, or to points for w = h = 0; how large it is in points
Frame frameOf(Pdf& f, int page, int w, int h) {
    const Obj& o = *f.page.at[page];
    F b[4] = {0, 0, 612, 792};
    const Obj &media = inherited(f, o, "MediaBox"), &crop = inherited(f, o, "CropBox");
    auto read = [&](const Obj& r, F* t) { if (r.kind != ARR || r.n < 4) return false; F v[4]; for (uint32_t i = 0; i < 4; i++) v[i] = held(static_cast<F>(numberOf(item(f, r, i))), -1e6f, 1e6f); t[0] = v[0] < v[2] ? v[0] : v[2]; t[1] = v[1] < v[3] ? v[1] : v[3]; t[2] = v[0] < v[2] ? v[2] : v[0]; t[3] = v[1] < v[3] ? v[3] : v[1]; return t[2] - t[0] > 0.5f && t[3] - t[1] > 0.5f; };
    F t[4];
    if (read(media, t)) memcpy(b, t, sizeof(b));
    if (read(crop, t)) { F c[4] = {t[0] > b[0] ? t[0] : b[0], t[1] > b[1] ? t[1] : b[1], t[2] < b[2] ? t[2] : b[2], t[3] < b[3] ? t[3] : b[3]}; if (c[2] - c[0] > 0.5f && c[3] - c[1] > 0.5f) memcpy(b, c, sizeof(b)); }
    const int turn = ((intOf(inherited(f, o, "Rotate")) / 90) % 4 + 4) % 4;
    const F pw = b[2] - b[0], ph = b[3] - b[1];
    Mat m = turn == 0 ? Mat{1, 0, 0, -1, -b[0], b[3]} : turn == 1 ? Mat{0, 1, 1, 0, -b[1], -b[0]} : turn == 2 ? Mat{-1, 0, 0, 1, b[2], -b[1]} : Mat{0, -1, -1, 0, b[3], b[2]};
    Frame r = {m, turn & 1 ? ph : pw, turn & 1 ? pw : ph};
    if (w && h) r.m = times({static_cast<F>(w) / r.w, 0, 0, static_cast<F>(h) / r.h, 0, 0}, m);
    return r;
}

// ---- Pixels ----
struct Cover { int refs, x0, y0, x1, y1; uint8_t* a; };         // how much of each pixel counts
Cover* newCover(int x0, int y0, int x1, int y1) {
    if (x1 < x0) x1 = x0;
    if (y1 < y0) y1 = y0;
    Cover* c = static_cast<Cover*>(kmallocAny(sizeof(Cover)));
    const size_t n = static_cast<size_t>(x1 - x0) * static_cast<size_t>(y1 - y0);
    uint8_t* a = c ? static_cast<uint8_t*>(kmallocAny(n + 1)) : nullptr;
    if (!a) { kfree(c); return nullptr; }
    memset(a, 0, n);
    *c = {1, x0, y0, x1, y1, a};
    return c;
}
Cover* keepCover(Cover* c) { if (c) c->refs++; return c; }
void dropCover(Cover*& c) { if (c && !--c->refs) { kfree(c->a); kfree(c); } c = nullptr; }
enum Mix : uint8_t { MIX_NORMAL, MIX_MULTIPLY, MIX_SCREEN, MIX_OVERLAY, MIX_DARKEN, MIX_LIGHTEN, MIX_DODGE, MIX_BURN, MIX_HARD, MIX_SOFT, MIX_DIFFERENCE, MIX_EXCLUSION, MIX_HUE, MIX_SATURATION, MIX_COLOR, MIX_LUMINOSITY, MIXES };
const char* const MIX_NAMES[MIXES] = {"Normal", "Multiply", "Screen", "Overlay", "Darken", "Lighten", "ColorDodge", "ColorBurn", "HardLight", "SoftLight", "Difference", "Exclusion", "Hue", "Saturation", "Color", "Luminosity"};
int mixOne(Mix how, int b, int s) { // 0 to 255: what is there, what comes
    switch (how) {
        case MIX_MULTIPLY: return b * s / 255;
        case MIX_SCREEN: return b + s - b * s / 255;
        case MIX_OVERLAY: return b < 128 ? 2 * b * s / 255 : 255 - 2 * (255 - b) * (255 - s) / 255;
        case MIX_HARD: return s < 128 ? 2 * b * s / 255 : 255 - 2 * (255 - b) * (255 - s) / 255;
        case MIX_DARKEN: return b < s ? b : s;
        case MIX_LIGHTEN: return b > s ? b : s;
        case MIX_DODGE: return !b ? 0 : s >= 255 ? 255 : b * 255 / (255 - s) > 255 ? 255 : b * 255 / (255 - s);
        case MIX_BURN: return b >= 255 ? 255 : !s ? 0 : (255 - b) * 255 / s > 255 ? 0 : 255 - (255 - b) * 255 / s;
        case MIX_SOFT: { const F x = static_cast<F>(b) / 255, y = static_cast<F>(s) / 255; return byteOf(y <= 0.5f ? x - (1 - 2 * y) * x * (1 - x) : x + (2 * y - 1) * ((x <= 0.25f ? ((16 * x - 12) * x + 4) * x : root(x)) - x)); }
        case MIX_DIFFERENCE: return b > s ? b - s : s - b;
        case MIX_EXCLUSION: return b + s - 2 * b * s / 255;
        default: return s;
    }
}
int lumOf(const int* c) { return (c[0] * 77 + c[1] * 151 + c[2] * 28) >> 8; }
void setLum(int* c, int l) {
    const int d = l - lumOf(c);
    for (int i = 0; i < 3; i++) c[i] += d;
    const int now = lumOf(c), lo = c[0] < c[1] ? (c[0] < c[2] ? c[0] : c[2]) : c[1] < c[2] ? c[1] : c[2], hi = c[0] > c[1] ? (c[0] > c[2] ? c[0] : c[2]) : c[1] > c[2] ? c[1] : c[2];
    if (lo < 0 && now > lo) for (int i = 0; i < 3; i++) c[i] = now + (c[i] - now) * now / (now - lo);
    if (hi > 255 && hi > now) for (int i = 0; i < 3; i++) c[i] = now + (c[i] - now) * (255 - now) / (hi - now);
    for (int i = 0; i < 3; i++) c[i] = c[i] < 0 ? 0 : c[i] > 255 ? 255 : c[i];
}
int satOf(const int* c) { const int lo = c[0] < c[1] ? (c[0] < c[2] ? c[0] : c[2]) : c[1] < c[2] ? c[1] : c[2], hi = c[0] > c[1] ? (c[0] > c[2] ? c[0] : c[2]) : c[1] > c[2] ? c[1] : c[2]; return hi - lo; }
void setSat(int* c, int s) { const int lo = c[0] < c[1] ? (c[0] < c[2] ? c[0] : c[2]) : c[1] < c[2] ? c[1] : c[2], d = satOf(c); for (int i = 0; i < 3; i++) c[i] = d ? (c[i] - lo) * s / d : 0; }
// Colours times their alpha. a: how much of it counts, 0 to 255.
inline void put(uint32_t& d, uint32_t s, uint32_t a, Mix how) {
    if (a != 255) s = div255((s >> 24) * a) << 24 | div255((s >> 16 & 255) * a) << 16 | div255((s >> 8 & 255) * a) << 8 | div255((s & 255) * a);
    const uint32_t sa = s >> 24;
    if (!sa) return;
    if (how == MIX_NORMAL) {
        if (sa == 255) { d = s; return; }
        const uint32_t k = 255 - sa;
        d = s + (div255((d >> 24) * k) << 24 | div255((d >> 16 & 255) * k) << 16 | div255((d >> 8 & 255) * k) << 8 | div255((d & 255) * k));
        return;
    }
    const int da = static_cast<int>(d >> 24), as = static_cast<int>(sa);
    int b[3], c[3], m[3];
    for (int i = 0; i < 3; i++) { b[i] = da ? static_cast<int>(d >> (16 - i * 8) & 255) * 255 / da : 0; c[i] = static_cast<int>(s >> (16 - i * 8) & 255) * 255 / as; if (b[i] > 255) b[i] = 255; if (c[i] > 255) c[i] = 255; }
    if (how < MIX_HUE) for (int i = 0; i < 3; i++) m[i] = mixOne(how, b[i], c[i]);
    else if (how == MIX_HUE) { memcpy(m, c, sizeof(m)); setSat(m, satOf(b)); setLum(m, lumOf(b)); }
    else if (how == MIX_SATURATION) { memcpy(m, b, sizeof(m)); setSat(m, satOf(c)); setLum(m, lumOf(b)); }
    else if (how == MIX_COLOR) { memcpy(m, c, sizeof(m)); setLum(m, lumOf(b)); }
    else { memcpy(m, b, sizeof(m)); setLum(m, lumOf(c)); }
    uint32_t r = static_cast<uint32_t>(as + da - as * da / 255) << 24;
    for (int i = 0; i < 3; i++) { int v = (c[i] * as * (255 - da) + m[i] * as * da + b[i] * da * (255 - as)) / 65025; if (v > 255) v = 255; r |= static_cast<uint32_t>(v) << (16 - i * 8); }
    d = r;
}

struct Ink { Colors* cs; F c[32]; uint32_t rgb; const Obj* pattern; }; // pattern: then the colour is for an uncoloured one
struct State {
    Mat m;
    int x0, y0, x1, y1;         // the clip's rectangle
    Cover *clip, *soft;         // and its shape; the soft mask
    Ink fill, stroke;
    F fillA, strokeA;
    Mix mix;
    Line line;
    // text
    const PdfFont* font;
    F size, space, word, across, lead, rise;
    int mode;
    State* before;
};
struct Source { // where the colour of a pixel comes from
    uint8_t kind;               // 0 one colour, 1 a gradient, 2 a tile, 3 a finished layer
    uint32_t color;
    Mat back;
    bool radial, from, to, ground;
    F x0, y0, r0, x1, y1, r1;
    static const int STEPS = 1024;
    uint32_t *steps, behind;
    uint32_t* tile;             // or the layer
    int w, h;
    F stepX, stepY, boxX, boxY, sx, sy;
    void release() { kfree(tile); kfree(steps); tile = steps = nullptr; }
    uint32_t at(int x, int y) const {
        if (!kind) return color;
        if (kind == 3) return tile[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)];
        const Pt q = on(back, {static_cast<F>(x) + 0.5f, static_cast<F>(y) + 0.5f});
        if (kind == 2) {
            F u = (q.x - boxX) / stepX, v = (q.y - boxY) / stepY;
            u = (u - static_cast<F>(whole(u))) * stepX * sx; v = (v - static_cast<F>(whole(v))) * stepY * sy;
            const int i = static_cast<int>(u), j = static_cast<int>(v);
            return i >= 0 && j >= 0 && i < w && j < h ? tile[j * w + i] : 0;
        }
        F t;
        if (!radial) { const F dx = x1 - x0, dy = y1 - y0, n = dx * dx + dy * dy; if (n <= 0) return behind; t = ((q.x - x0) * dx + (q.y - y0) * dy) / n; }
        else { // the largest circle through this point
            const F dx = x1 - x0, dy = y1 - y0, dr = r1 - r0, px = q.x - x0, py = q.y - y0;
            const F a = dx * dx + dy * dy - dr * dr, b = px * dx + py * dy + r0 * dr, c = px * px + py * py - r0 * r0;
            F s[2];
            int n = 0;
            if (absOf(a) < 1e-9f * (dr * dr + 1)) { if (absOf(b) < 1e-9f) return behind; s[n++] = c / (2 * b); }
            else { const F d = b * b - a * c; if (d < 0) return behind; const F e = root(d); s[n++] = (b + e) / a; s[n++] = (b - e) / a; if (s[0] < s[1]) { const F k = s[0]; s[0] = s[1]; s[1] = k; } }
            bool found = false;
            t = 0;
            for (int i = 0; i < n && !found; i++) if (r0 + s[i] * dr >= 0 && (s[i] >= 0 || from) && (s[i] <= 1 || to)) { t = s[i]; found = true; }
            if (!found) return behind;
        }
        if ((t < 0 && !from) || (t > 1 && !to) || t != t) return behind;
        return steps[t <= 0 ? 0 : t >= 1 ? STEPS - 1 : static_cast<int>(t * (STEPS - 1) + 0.5f)];
    }
};
bool never() { return false; }
const char* const PAIRS[] = {"ff", "fi", "fl", "ffi", "ffl"};   // U+FB00 and on

struct Painter {
    Pdf& f;
    uint32_t* px;               // null: only the letters are wanted
    int w, h;
    bool (*stop)();
    State* s;
    int depth, saved;
    bool dead;
    int hidden;                 // inside something that is switched off
    int marks;                  // marked parts that are open
    uint64_t markHides;         // which of them hide
    bool colorless;             // a letter or tile without colours of its own
    bool letters;               // to be collected
    F perPoint;                 // pixels
    int64_t work;
    Mat tm, lm;                 // of the text
    Shape path;
    int clipNext;               // 1: W, 2: W*
    Filler textClip;
    bool textClips;

    bool tired() { if (!dead && ((++work & 15) == 0) && stop()) dead = true; if (work > 60000000) dead = true; return dead; }

    // ---- Coverage ----
    // What the filler holds, inside the clip. Its sides are used up.
    Cover* cover(Filler& q, bool odd) {
        F lx = 1e9f, ly = 1e9f, hx = -1e9f, hy = -1e9f;
        for (int i = 0; i < q.edges.n; i++) {
            Edge& e = q.edges.at[i];
            if (e.x0 != e.x0 || e.x1 != e.x1 || e.y0 != e.y0 || e.y1 != e.y1) { e = {0, 0, 0, 0, 1}; continue; }
            e.x0 = held(e.x0, -1e6f, 1e6f); e.x1 = held(e.x1, -1e6f, 1e6f);
            if (e.x0 < lx) lx = e.x0;
            if (e.x1 < lx) lx = e.x1;
            if (e.x0 > hx) hx = e.x0;
            if (e.x1 > hx) hx = e.x1;
            if (e.y0 < ly) ly = e.y0;
            if (e.y1 > hy) hy = e.y1;
        }
        int x0 = whole(lx), y0 = whole(ly), x1 = whole(hx) + 1, y1 = whole(hy) + 1;
        if (x0 < s->x0) x0 = s->x0;
        if (y0 < s->y0) y0 = s->y0;
        if (x1 > s->x1) x1 = s->x1;
        if (y1 > s->y1) y1 = s->y1;
        if (!q.edges.n || x0 >= x1 || y0 >= y1) { q.edges.n = 0; return nullptr; }
        Cover* c = newCover(x0, y0, x1, y1);
        if (c) {
            const F dx = static_cast<F>(x0), dy = static_cast<F>(y0);
            for (int i = 0; i < q.edges.n; i++) { Edge& e = q.edges.at[i]; e.x0 -= dx; e.x1 -= dx; e.y0 -= dy; e.y1 -= dy; }
            q.w = x1 - x0; q.h = y1 - y0;
            Clip where;
            q.fill(c->a, odd, &where);
        }
        q.edges.n = 0;
        return c;
    }
    void lay(const Cover& c, const Source& q, F alpha) { // colour through the coverage, the clip and the mask
        const uint32_t whole = static_cast<uint32_t>(byteOf(alpha));
        if (!whole || !px || hidden) return;
        const Cover *k = s->clip, *m = s->soft;
        int x0 = c.x0 > s->x0 ? c.x0 : s->x0, x1 = c.x1 < s->x1 ? c.x1 : s->x1, y0 = c.y0 > s->y0 ? c.y0 : s->y0, y1 = c.y1 < s->y1 ? c.y1 : s->y1;
        if (k) { if (k->x0 > x0) x0 = k->x0; if (k->y0 > y0) y0 = k->y0; if (k->x1 < x1) x1 = k->x1; if (k->y1 < y1) y1 = k->y1; }
        for (int y = y0; y < y1; y++) {
            const uint8_t* a = c.a + static_cast<size_t>(y - c.y0) * static_cast<size_t>(c.x1 - c.x0) - c.x0;
            const uint8_t* b = k ? k->a + static_cast<size_t>(y - k->y0) * static_cast<size_t>(k->x1 - k->x0) - k->x0 : nullptr;
            const uint8_t* e = m ? m->a + static_cast<size_t>(y) * static_cast<size_t>(w) : nullptr;
            uint32_t* d = px + static_cast<size_t>(y) * static_cast<size_t>(w);
            for (int x = x0; x < x1; x++) {
                uint32_t v = a[x];
                if (!v) continue;
                if (b) v = div255(v * b[x]);
                if (e) v = div255(v * e[x]);
                if (whole != 255) v = div255(v * whole);
                if (v) put(d[x], q.at(x, y), v, s->mix);
            }
        }
        work += static_cast<int64_t>(x1 - x0) * (y1 - y0) / 256;
    }
    void paint(Filler& q, bool odd, const Ink& ink, F alpha) {
        if (hidden || !px) { q.edges.n = 0; return; }
        Cover* c = cover(q, odd);
        if (!c) return;
        Source src = {};
        if (sourceOf(ink, src)) lay(*c, src, alpha);
        src.release();
        dropCover(c);
    }
    void cutTo(Filler& q, bool odd) { // the clip becomes smaller
        Cover* c = cover(q, odd);
        if (!c) { s->x1 = s->x0; s->y1 = s->y0; return; }
        if (const Cover* k = s->clip) for (int y = c->y0; y < c->y1; y++) for (int x = c->x0; x < c->x1; x++) {
            uint8_t& a = c->a[static_cast<size_t>(y - c->y0) * static_cast<size_t>(c->x1 - c->x0) + static_cast<size_t>(x - c->x0)];
            a = x < k->x0 || x >= k->x1 || y < k->y0 || y >= k->y1 ? 0 : static_cast<uint8_t>(div255(static_cast<uint32_t>(a) * k->a[static_cast<size_t>(y - k->y0) * static_cast<size_t>(k->x1 - k->x0) + static_cast<size_t>(x - k->x0)]));
        }
        s->x0 = c->x0; s->y0 = c->y0; s->x1 = c->x1; s->y1 = c->y1;
        dropCover(s->clip);
        s->clip = c;
    }
    void sides(Filler& q, const Shape& p, const Mat& m) { for (int i = 0; i < p.parts.n; i++) q.polygon(p.pts.at + p.parts.at[i].from, p.parts.at[i].to - p.parts.at[i].from, m); }
    static bool boxOf(const Shape& p, int part, const Mat& m, int b[4]) { // an upright rectangle, moved to whole pixels
        if (absOf(m.b) + absOf(m.c) > 1e-6f && absOf(m.a) + absOf(m.d) > 1e-6f) return false;
        const Pt* q = p.pts.at + p.parts.at[part].from;
        int n = p.parts.at[part].to - p.parts.at[part].from;
        if (n == 5 && q[0].x == q[4].x && q[0].y == q[4].y) n = 4;
        if (n != 4 || !((q[0].x == q[1].x && q[1].y == q[2].y && q[2].x == q[3].x && q[3].y == q[0].y) || (q[0].y == q[1].y && q[1].x == q[2].x && q[2].y == q[3].y && q[3].x == q[0].x))) return false;
        const Pt c = on(m, q[0]), d = on(m, q[2]);
        const F lx = held(c.x < d.x ? c.x : d.x, -1e6f, 1e6f), hx = held(c.x < d.x ? d.x : c.x, -1e6f, 1e6f), ly = held(c.y < d.y ? c.y : d.y, -1e6f, 1e6f), hy = held(c.y < d.y ? d.y : c.y, -1e6f, 1e6f);
        b[0] = whole(lx + 0.5f); b[1] = whole(ly + 0.5f); b[2] = whole(hx + 0.5f); b[3] = whole(hy + 0.5f);
        if (b[2] == b[0] && hx > lx) { b[0] = whole(lx); b[2] = b[0] + 1; }
        if (b[3] == b[1] && hy > ly) { b[1] = whole(ly); b[3] = b[1] + 1; }
        return true;
    }
    void boxes(Filler& q, const Shape& p, const Mat& m) {
        for (int i = 0; i < p.parts.n; i++) {
            int b[4];
            if (boxOf(p, i, m, b)) {
                const Pt a = on(m, p.pts.at[p.parts.at[i].from]), c = on(m, p.pts.at[p.parts.at[i].from + 1]), d = on(m, p.pts.at[p.parts.at[i].from + 2]);
                const bool turn = (c.x - a.x) * (d.y - a.y) < (c.y - a.y) * (d.x - a.x); // the way round matters for holes
                const F x0 = static_cast<F>(b[0]), y0 = static_cast<F>(b[1]), x1 = static_cast<F>(b[2]), y1 = static_cast<F>(b[3]);
                const Pt r[4] = {{x0, y0}, turn ? Pt{x0, y1} : Pt{x1, y0}, {x1, y1}, turn ? Pt{x1, y0} : Pt{x0, y1}};
                q.polygon(r, 4, SAME);
            } else q.polygon(p.pts.at + p.parts.at[i].from, p.parts.at[i].to - p.parts.at[i].from, m);
        }
    }
    void cutPath(const Shape& p, const Mat& m, bool odd) {
        int b[4];
        if (p.parts.n == 1 && boxOf(p, 0, m, b)) {
            if (b[0] > s->x0) s->x0 = b[0];
            if (b[1] > s->y0) s->y0 = b[1];
            if (b[2] < s->x1) s->x1 = b[2];
            if (b[3] < s->y1) s->y1 = b[3];
            if (s->x1 < s->x0) s->x1 = s->x0;
            if (s->y1 < s->y0) s->y1 = s->y0;
            return;
        }
        Filler q = {};
        sides(q, p, m);
        cutTo(q, odd);
        q.edges.release();
    }
    void strokePath(const Shape& p, const Mat& m, F width) {
        if (hidden || !px) return;
        Filler q = {};
        Line l = s->line;
        const F big = scaleOf(m);
        if (big <= 0) return;
        l.width = width * big < 1 ? 1 / big : width;     // never thinner than a pixel
        stroked(q, p, l, m);
        const F thin = width * big;                      // but then paler, down to a third
        paint(q, false, s->stroke, thin > 0 && thin < 1 ? s->strokeA * (thin > 0.33f ? thin : 0.33f) : s->strokeA);
        q.edges.release();
    }

    // ---- Saving and layers ----
    bool save() {
        if (saved > 600) { saved++; return false; }
        State* n = static_cast<State*>(kmallocAny(sizeof(State)));
        if (!n) { dead = true; return false; }
        *n = *s;
        keepCover(n->clip); keepCover(n->soft);
        n->before = s;
        s = n;
        saved++;
        return true;
    }
    void restore() {
        if (saved > 601) { saved--; return; }
        State* b = s->before;
        if (!b) return;
        dropCover(s->clip); dropCover(s->soft);
        kfree(s);
        s = b;
        saved--;
    }
    uint32_t* layer() { const size_t n = static_cast<size_t>(w) * static_cast<size_t>(h) * 4; uint32_t* t = static_cast<uint32_t*>(kmallocAny(n)); if (t) memset(t, 0, n); else dead = true; return t; }
    void blendLayer(uint32_t* top, F alpha) { // onto the picture below, as the state says
        Source q = {};
        q.kind = 3; q.tile = top; q.w = w; q.h = h;
        Cover* c = newCover(s->x0, s->y0, s->x1, s->y1);
        if (c) { memset(c->a, 255, static_cast<size_t>(c->x1 - c->x0) * static_cast<size_t>(c->y1 - c->y0)); lay(*c, q, alpha); }
        dropCover(c);
    }

    // ---- Colours of patterns ----
    bool sourceOf(const Ink& ink, Source& q) {
        if (!ink.pattern) { q.kind = 0; q.color = 0xFF000000 | ink.rgb; return !(ink.cs && ink.cs->none); }
        const Obj& p = *ink.pattern;
        const Obj& m = get(f, p, "Matrix");
        const Mat own = m.kind == ARR && m.n >= 6 ? matOf(m) : SAME, all = times(home, own);
        if (intOf(get(f, p, "PatternType")) == 2) return shading(get(f, p, "Shading"), all, q, true);
        return tile(p, all, ink, q);
    }
    Mat home;                   // of the page or form: patterns do not move with the drawing
    Mat matOf(const Obj& m) { F v[6]; for (uint32_t i = 0; i < 6; i++) v[i] = static_cast<F>(numberOf(item(f, m, i))); return {v[0], v[1], v[2], v[3], v[4], v[5]}; }
    bool tile(const Obj& p, const Mat& all, const Ink& ink, Source& q) {
        const Obj& b = get(f, p, "BBox");
        F v[4];
        for (uint32_t i = 0; i < 4; i++) v[i] = static_cast<F>(numberOf(item(f, b, i)));
        if (v[2] < v[0]) { const F t = v[0]; v[0] = v[2]; v[2] = t; }
        if (v[3] < v[1]) { const F t = v[1]; v[1] = v[3]; v[3] = t; }
        F sx = absOf(static_cast<F>(numberOf(get(f, p, "XStep")))), sy = absOf(static_cast<F>(numberOf(get(f, p, "YStep"))));
        if (sx < 1e-4f) sx = v[2] - v[0];
        if (sy < 1e-4f) sy = v[3] - v[1];
        if (sx < 1e-4f || sy < 1e-4f || depth > 8 || p.kind != STREAM || !turned(all, &q.back)) return false;
        const F bx = root(all.a * all.a + all.b * all.b), by = root(all.c * all.c + all.d * all.d);
        F tw = sx * bx, th = sy * by;
        // a step that is far larger than the page needs only the part that can be seen
        if (v[2] - v[0] < sx) tw = (v[2] - v[0]) * bx;
        if (v[3] - v[1] < sy) th = (v[3] - v[1]) * by;
        const int cw = tw > 3000 ? 3000 : tw < 1 ? 1 : whole(tw + 0.99f), ch = th > 3000 ? 3000 : th < 1 ? 1 : whole(th + 0.99f);
        const F spanX = v[2] - v[0] < sx ? v[2] - v[0] : sx, spanY = v[3] - v[1] < sy ? v[3] - v[1] : sy;
        q.kind = 2; q.w = cw; q.h = ch;
        q.stepX = sx; q.stepY = sy; q.boxX = v[0]; q.boxY = v[1];
        q.sx = static_cast<F>(cw) / spanX; q.sy = static_cast<F>(ch) / spanY;
        q.tile = static_cast<uint32_t*>(kmallocAny(static_cast<size_t>(cw) * static_cast<size_t>(ch) * 4));
        if (!q.tile) return false;
        memset(q.tile, 0, static_cast<size_t>(cw) * static_cast<size_t>(ch) * 4);
        const Mat into = {q.sx, 0, 0, q.sy, -v[0] * q.sx, -v[1] * q.sy};
        Painter k = {f, q.tile, cw, ch, stop, nullptr, depth + 1, 0, false, 0, 0, 0, false, false, perPoint, work, SAME, SAME, {}, 0, {}, false, into, res};
        State st;
        k.start(st, into);
        if (intOf(get(f, p, "PaintType")) == 2) { k.colorless = true; st.fill = st.stroke = ink; st.fill.pattern = st.stroke.pattern = nullptr; }
        // what reaches over the edge comes in on the other side
        const int nx = v[2] - v[0] > sx * 1.01f ? 1 : 0, ny = v[3] - v[1] > sy * 1.01f ? 1 : 0;
        for (int i = -nx; i <= 0; i++) for (int j = -ny; j <= 0; j++) {
            if (!k.save()) break;
            k.s->m = k.home = times(into, {1, 0, 0, 1, static_cast<F>(i) * sx, static_cast<F>(j) * sy});
            k.stream(p, get(f, p, "Resources"));
            while (k.s != &st) k.restore();
        }
        work = k.work;
        if (k.dead) dead = true;
        k.finish(st);
        return true;
    }
    void start(State& st, const Mat& m) {
        memset(static_cast<void*>(&st), 0, sizeof(st));
        st.m = home = m;
        st.x1 = w; st.y1 = h;
        st.fill.cs = st.stroke.cs = plainColors(f, C_GRAY);
        st.fillA = st.strokeA = 1;
        st.line.width = 1; st.line.miter = 10;
        st.across = 1;
        s = &st;
    }
    void finish(State& st) { while (s != &st) restore(); dropCover(st.clip); dropCover(st.soft); path.release(); textClip.edges.release(); }

    bool shading(const Obj& o, const Mat& m, Source& q, bool ground) {
        const int kind = intOf(get(f, o, "ShadingType"));
        Colors* cs = colorsOf(f, get(f, o, "ColorSpace", "CS"), res);
        if (!cs || cs->kind == C_PATTERN || !turned(m, &q.back)) return false;
        const Obj &fn = get(f, o, "Function"), &back = get(f, o, "Background");
        Tint* t[32] = {};
        int parts = 0;
        if (fn.kind == ARR) for (; parts < static_cast<int>(fn.n) && parts < 32; parts++) { t[parts] = tintOf(f, item(f, fn, static_cast<uint32_t>(parts))); if (!t[parts]) break; }
        else if (isDict(fn)) { t[0] = tintOf(f, fn); parts = t[0] ? 1 : 0; }
        for (int i = 0; i < parts; i++) if (t[i]->in != (kind == 1 ? 2 : 1)) { while (parts) tintRelease(t[--parts]); return false; }
        auto color = [&](const F* in) { F v[64] = {}; if (parts == 1) useTint(*t[0], in, v); else if (parts > 1) for (int i = 0; i < parts; i++) { F r[32]; useTint(*t[i], in, r); v[i] = r[0]; } else memcpy(v, in, sizeof(F) * static_cast<size_t>(cs->n)); return 0xFF000000 | colorOf(*cs, v); };
        if (ground && back.kind == ARR) { F v[32] = {}; for (uint32_t i = 0; i < 32; i++) v[i] = static_cast<F>(numberOf(item(f, back, i))); q.behind = 0xFF000000 | colorOf(*cs, v); }
        bool ok = false;
        if ((kind == 2 || kind == 3) && parts) {
            const Obj &c = get(f, o, "Coords"), &d = get(f, o, "Domain"), &e = get(f, o, "Extend");
            const F t0 = static_cast<F>(numberOf(item(f, d, 0), 0)), t1 = static_cast<F>(numberOf(item(f, d, 1), 1));
            F v[6];
            for (uint32_t i = 0; i < 6; i++) v[i] = static_cast<F>(numberOf(item(f, c, i)));
            q.kind = 1; q.radial = kind == 3;
            if (kind == 2) { q.x0 = v[0]; q.y0 = v[1]; q.x1 = v[2]; q.y1 = v[3]; } else { q.x0 = v[0]; q.y0 = v[1]; q.r0 = v[2]; q.x1 = v[3]; q.y1 = v[4]; q.r1 = v[5]; }
            q.from = item(f, e, 0).num != 0; q.to = item(f, e, 1).num != 0;
            q.steps = static_cast<uint32_t*>(kmallocAny(Source::STEPS * sizeof(uint32_t)));
            for (int i = 0; i < Source::STEPS && q.steps; i++) { const F x = t0 + (t1 - t0) * static_cast<F>(i) / (Source::STEPS - 1); q.steps[i] = color(&x); }
            ok = q.steps != nullptr;
        } else if (kind == 1 && parts && px) {
            const Obj &d = get(f, o, "Domain"), &mm = get(f, o, "Matrix");
            F v[4];
            for (uint32_t i = 0; i < 4; i++) v[i] = static_cast<F>(numberOf(item(f, d, i), i & 1));
            Mat inside;
            q.kind = 3; q.w = w; q.h = h;
            if (turned(times(m, mm.kind == ARR ? matOf(mm) : SAME), &inside) && (q.tile = layer())) {
                for (int y = s->y0; y < s->y1 && !tired(); y++) for (int x = s->x0; x < s->x1; x++) { const Pt p = on(inside, {static_cast<F>(x) + 0.5f, static_cast<F>(y) + 0.5f}); const F in[2] = {p.x, p.y}; q.tile[y * w + x] = p.x < v[0] || p.x > v[1] || p.y < v[2] || p.y > v[3] ? q.behind : color(in); }
                ok = true;
            }
        } else if (kind >= 4 && kind <= 7 && o.kind == STREAM && px) {
            q.kind = 3; q.w = w; q.h = h;
            if ((q.tile = layer())) {
                if (q.behind) for (int y = s->y0; y < s->y1; y++) for (int x = s->x0; x < s->x1; x++) q.tile[y * w + x] = q.behind;
                mesh(o, kind, m, *cs, parts > 0, color, q.tile);
                ok = true;
            }
        }
        for (int i = 0; i < parts; i++) tintRelease(t[i]);
        return ok;
    }
    struct Corner { Pt p; F c[4]; };    // its colour as red, green and blue, or the number for the function
    template <typename C> void triangle(const Corner& a, const Corner& b, const Corner& c, bool one, C& color, uint32_t* to) {
        const F area = (b.p.x - a.p.x) * (c.p.y - a.p.y) - (b.p.y - a.p.y) * (c.p.x - a.p.x);
        if (area == 0 || area != area) return;
        F lx = a.p.x < b.p.x ? a.p.x : b.p.x, hx = a.p.x > b.p.x ? a.p.x : b.p.x, ly = a.p.y < b.p.y ? a.p.y : b.p.y, hy = a.p.y > b.p.y ? a.p.y : b.p.y;
        if (c.p.x < lx) lx = c.p.x;
        if (c.p.x > hx) hx = c.p.x;
        if (c.p.y < ly) ly = c.p.y;
        if (c.p.y > hy) hy = c.p.y;
        int x0 = whole(lx), x1 = whole(hx) + 1, y0 = whole(ly), y1 = whole(hy) + 1;
        if (x0 < s->x0) x0 = s->x0;
        if (y0 < s->y0) y0 = s->y0;
        if (x1 > s->x1) x1 = s->x1;
        if (y1 > s->y1) y1 = s->y1;
        work += static_cast<int64_t>(x1 > x0 ? x1 - x0 : 0) * (y1 > y0 ? y1 - y0 : 0) / 16 + 1;
        const F rim = -0.02f;
        for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) {
            const F px = static_cast<F>(x) + 0.5f, py = static_cast<F>(y) + 0.5f;
            const F u = ((b.p.x - px) * (c.p.y - py) - (b.p.y - py) * (c.p.x - px)) / area, v = ((c.p.x - px) * (a.p.y - py) - (c.p.y - py) * (a.p.x - px)) / area, k = 1 - u - v;
            if (u < rim || v < rim || k < rim) continue;
            F r[4];
            for (int i = 0; i < (one ? 1 : 3); i++) r[i] = a.c[i] * u + b.c[i] * v + c.c[i] * k;
            to[y * w + x] = one ? color(r) : 0xFF000000 | rgbOf(r[0], r[1], r[2]);
        }
    }
    template <typename C> void mesh(const Obj& o, int kind, const Mat& m, const Colors& cs, bool one, C& color, uint32_t* to) {
        Buffer b;
        unpack(f, o, b);
        const int bc = intOf(get(f, o, "BitsPerCoordinate")), bk = intOf(get(f, o, "BitsPerComponent")), bf = intOf(get(f, o, "BitsPerFlag"));
        const Obj& d = get(f, o, "Decode");
        const int n = one ? 1 : cs.n;
        F v[72] = {};
        for (uint32_t i = 0; i < 4 + static_cast<uint32_t>(n) * 2 && i < 72; i++) v[i] = static_cast<F>(numberOf(item(f, d, i), i & 1));
        size_t bit = 0;
        const size_t all = b.len * 8;
        const uint8_t* q = reinterpret_cast<const uint8_t*>(b.text());
        auto bits = [&](int k) { uint64_t r = 0; for (int i = 0; i < k; i++, bit++) r = r << 1 | (bit < all ? static_cast<uint64_t>(q[bit / 8] >> (7 - bit % 8) & 1) : 0); return r; };
        auto part = [&](int k, F lo, F hi) { const double most = k >= 64 ? 1.8446744e19 : static_cast<double>((1ull << k) - 1); return lo + static_cast<F>(static_cast<double>(bits(k)) / (most > 0 ? most : 1)) * (hi - lo); };
        auto point = [&] { const F x = part(bc, v[0], v[1]), y = part(bc, v[2], v[3]); return on(m, {x, y}); };
        auto shade = [&](Corner& c) { F r[32] = {}; for (int i = 0; i < n; i++) r[i] = part(bk, v[4 + i * 2], v[5 + i * 2]); if (one) { c.c[0] = r[0]; return; } const uint32_t x = colorOf(cs, r); c.c[0] = static_cast<F>(x >> 16 & 255) / 255; c.c[1] = static_cast<F>(x >> 8 & 255) / 255; c.c[2] = static_cast<F>(x & 255) / 255; };
        const bool fits = bc > 0 && bc <= 32 && bk > 0 && bk <= 16 && bf >= 0 && bf <= 8 && n >= 1 && n <= 32;
        if (fits && kind == 4) {
            Corner a = {}, e = {}, c = {};
            int have = 0;
            while (bit + static_cast<size_t>(bf + bc * 2 + bk * n) <= all && !tired()) {
                const int flag = static_cast<int>(bits(bf));
                Corner k = {};
                k.p = point(); shade(k);
                bit = (bit + 7) & ~static_cast<size_t>(7);
                if (have < 3) { (have == 0 ? a : have == 1 ? e : c) = k; if (++have < 3) continue; }
                else if (flag == 0) { a = k; have = 1; continue; }
                else { if (flag == 1) a = e; e = c; c = k; }
                triangle(a, e, c, one, color, to);
            }
        } else if (fits && kind == 5) {
            const int across = intOf(get(f, o, "VerticesPerRow"));
            if (across >= 2 && across <= 10000) if (Corner* row = static_cast<Corner*>(kmallocAny(static_cast<size_t>(across) * 2 * sizeof(Corner)))) {
                for (int y = 0; bit + static_cast<size_t>(bc * 2 + bk * n) <= all && !tired(); y++) {
                    Corner *now = row + (y & 1 ? across : 0), *up = row + (y & 1 ? 0 : across);
                    for (int x = 0; x < across; x++) { now[x].p = point(); shade(now[x]); bit = (bit + 7) & ~static_cast<size_t>(7); }
                    if (y) for (int x = 0; x + 1 < across; x++) { triangle(up[x], up[x + 1], now[x], one, color, to); triangle(up[x + 1], now[x], now[x + 1], one, color, to); }
                }
                kfree(row);
            }
        } else if (fits && kind >= 6) {
            Pt p[16] = {};              // round the edge: 12, then the 4 inside
            Corner k[4] = {};
            bool any = false;
            const int inner = kind == 7 ? 16 : 12;
            while (bit + static_cast<size_t>(bf + bc * 2 * 8 + bk * n * 2) <= all && !tired()) {
                const int flag = static_cast<int>(bits(bf)) & 3;
                int from = 0, colors = 0;
                if (flag && any) {
                    const Pt o4[4] = {p[flag * 3], p[flag * 3 + 1], p[flag * 3 + 2], p[(flag * 3 + 3) % 12]};
                    const Corner c0 = k[flag], c1 = k[(flag + 1) & 3];
                    for (int i = 0; i < 4; i++) p[i] = o4[i];
                    k[0] = c0; k[1] = c1;
                    from = 4; colors = 2;
                }
                for (int i = from; i < inner; i++) p[i] = point();
                for (int i = colors; i < 4; i++) shade(k[i]);
                bit = (bit + 7) & ~static_cast<size_t>(7);
                any = true;
                // as a net of 4 by 4 points: q[column][row]
                Pt q4[4][4];
                static const uint8_t PLACE[12][2] = {{0, 0}, {0, 1}, {0, 2}, {0, 3}, {1, 3}, {2, 3}, {3, 3}, {3, 2}, {3, 1}, {3, 0}, {2, 0}, {1, 0}};
                for (int i = 0; i < 12; i++) q4[PLACE[i][0]][PLACE[i][1]] = p[i];
                if (kind == 7) { q4[1][1] = p[12]; q4[1][2] = p[13]; q4[2][2] = p[14]; q4[2][1] = p[15]; }
                else {
                    auto in = [&](int a, int b2, int c, int d2) { // a corner, and the way to the opposite one
                        auto g = [&](F Pt::*z) { return (-4 * q4[a][b2].*z + 6 * (q4[a][b2 ? 2 : 1].*z + q4[a ? 2 : 1][b2].*z) - 2 * (q4[a][d2].*z + q4[c][b2].*z) + 3 * (q4[c][b2 ? 2 : 1].*z + q4[a ? 2 : 1][d2].*z) - q4[c][d2].*z) / 9; };
                        return Pt{g(&Pt::x), g(&Pt::y)};
                    };
                    const Pt a = in(0, 0, 3, 3), b2 = in(0, 3, 3, 0), c = in(3, 3, 0, 0), e = in(3, 0, 0, 3);
                    q4[1][1] = a; q4[1][2] = b2; q4[2][2] = c; q4[2][1] = e;
                }
                F far = 0;
                for (int i = 0; i < 12; i++) { const F x = absOf(p[i].x - p[0].x) + absOf(p[i].y - p[0].y); if (x > far) far = x; }
                const int steps = far > 400 ? 24 : far > 60 ? 12 : far > 12 ? 6 : 2;
                Corner net[2][25];
                for (int i = 0; i <= steps; i++) {
                    const F u = static_cast<F>(i) / static_cast<F>(steps), a = 1 - u, bu[4] = {a * a * a, 3 * a * a * u, 3 * a * u * u, u * u * u};
                    Corner *now = net[i & 1], *up = net[(i & 1) ^ 1];
                    for (int j = 0; j <= steps; j++) {
                        const F t = static_cast<F>(j) / static_cast<F>(steps), e = 1 - t, bv[4] = {e * e * e, 3 * e * e * t, 3 * e * t * t, t * t * t};
                        Pt r = {0, 0};
                        for (int x = 0; x < 4; x++) for (int y = 0; y < 4; y++) { r.x += bu[x] * bv[y] * q4[x][y].x; r.y += bu[x] * bv[y] * q4[x][y].y; }
                        now[j].p = r;
                        for (int c = 0; c < 3; c++) now[j].c[c] = a * (e * k[0].c[c] + t * k[1].c[c]) + u * (e * k[3].c[c] + t * k[2].c[c]);
                    }
                    if (i) for (int j = 0; j < steps; j++) { triangle(up[j], up[j + 1], now[j], one, color, to); triangle(up[j + 1], now[j], now[j + 1], one, color, to); }
                }
            }
        }
        b.release();
    }

    // ---- Pictures ----
    static int jpegParts(const uint8_t* d, size_t n) { for (size_t i = 2; i + 9 < n && d[i] == 0xFF;) { const int m = d[i + 1]; if (m == 0xFF) { i++; continue; } if (m >= 0xC0 && m <= 0xCF && m != 0xC4 && m != 0xC8 && m != 0xCC) return d[i + 9]; i += 2 + (static_cast<size_t>(d[i + 2]) << 8 | d[i + 3]); } return 0; }
    // The picture, 0xAARRGGBB. stencil: it only says where; then its colour is `rgb`. plain: only its brightness is wanted.
    Picture32* pictureOf(const Obj& o, const Obj* resources, bool stencil, uint32_t rgb, bool plain, int level) {
        int iw = intOf(get(f, o, "Width", "W")), ih = intOf(get(f, o, "Height", "H"));
        if (iw < 1 || ih < 1 || iw > 40000 || ih > 40000 || static_cast<int64_t>(iw) * ih > 120000000) return nullptr;
        const char* format = nullptr;
        Buffer b;
        if (!unpack(f, o, b, &format, ih, iw)) { b.release(); return nullptr; }
        Picture32* p = nullptr;
        const Obj& dec = get(f, o, "Decode", "D");
        const Obj& named = get(f, o, "ColorSpace", "CS");
        Colors* cs = stencil ? plainColors(f, C_GRAY) : colorsOf(f, named, resources);
        int stored = 0;                         // bits for each value, if the picture itself says it
        if (format && same(format, "JPXDecode")) { // it knows its size and often its colours
            Samples s;
            if (jpeg2000(reinterpret_cast<const uint8_t*>(b.text()), b.len, cs && cs->kind == C_TABLE, s)) {
                if (named.kind == NUL || !cs || cs->n > s.n) cs = plainColors(f, s.n < 3 ? C_GRAY : s.n == 4 && s.kind == 12 ? C_CMYK : C_RGB);
                const size_t many = static_cast<size_t>(s.w) * static_cast<size_t>(s.h);
                if (s.kind == 18 && s.n >= 3) for (size_t i = 0; i < many; i++) {
                    uint8_t* q = s.px + i * static_cast<size_t>(s.n);
                    const F y = q[0], u = static_cast<F>(q[1]) - 128, v = static_cast<F>(q[2]) - 128, c[3] = {y + 1.402f * v, y - 0.344136f * u - 0.714136f * v, y + 1.772f * u};
                    for (int k = 0; k < 3; k++) q[k] = static_cast<uint8_t>(c[k] < 0 ? 0 : c[k] > 255 ? 255 : c[k] + 0.5f);
                }
                const int want = cs ? cs->n : s.n;
                if (want < s.n) for (size_t i = 0; i < many; i++) for (int k = 0; k < want; k++) s.px[i * static_cast<size_t>(want) + static_cast<size_t>(k)] = s.px[i * static_cast<size_t>(s.n) + static_cast<size_t>(k)]; // what is over is how clear it is
                b.release();
                b.data = reinterpret_cast<char*>(s.px); b.len = b.cap = many * static_cast<size_t>(want);
                iw = s.w; ih = s.h;
                stored = 8;
                format = nullptr;
            }
        }
        const uint8_t* d = reinterpret_cast<const uint8_t*>(b.data ? b.data : "");
        if (format && (same(format, "DCTDecode") || same(format, "DCT"))) {
            const char* why = nullptr;
            const int parts = jpegParts(d, b.len);
            p = decodeJpeg(d, b.len, &why, true);
            if (p) {
                const bool turn = dec.kind == ARR && dec.n >= 2 && numberOf(item(f, dec, 0)) > numberOf(item(f, dec, 1));
                const size_t n = static_cast<size_t>(p->w) * static_cast<size_t>(p->h);
                if (parts == 1 && cs && cs->n == 1 && cs->kind != C_GRAY) { uint32_t t[256]; for (int i = 0; i < 256; i++) { const F v = cs->kind == C_TABLE ? static_cast<F>(i) : static_cast<F>(turn ? 255 - i : i) / 255; t[i] = 0xFF000000 | colorOf(*cs, &v); } for (size_t i = 0; i < n; i++) p->px[i] = t[p->px[i] & 255]; }
                else if (parts == 4) {
                    if (!cs || cs->n != 4) cs = plainColors(f, C_CMYK);
                    const F none[4] = {0, 0, 0, 0};
                    uint32_t last = 0, now = 0xFF000000 | colorOf(*cs, none);
                    for (size_t i = 0; i < n && cs; i++) {
                        const uint32_t c = turn ? ~p->px[i] : p->px[i];
                        if (c != last) { last = c; const F v[4] = {static_cast<F>(c >> 24) / 255, static_cast<F>(c >> 16 & 255) / 255, static_cast<F>(c >> 8 & 255) / 255, static_cast<F>(c & 255) / 255}; now = 0xFF000000 | colorOf(*cs, v); }
                        p->px[i] = now;
                        if ((i & 0xFFFF) == 0 && tired()) break;
                    }
                } else if (turn) for (size_t i = 0; i < n; i++) p->px[i] ^= 0xFFFFFF;
                else if (parts == 3 && cs && cs->kind == C_LAB) for (size_t i = 0; i < n; i++) { const uint32_t c = p->px[i]; const F v[3] = {static_cast<F>(c >> 16 & 255) / 2.55f, static_cast<F>(c >> 8 & 255) - 128, static_cast<F>(c & 255) - 128}; p->px[i] = 0xFF000000 | colorOf(*cs, v); }
            }
        } else if (format) { f.missing++; }
        else {
            const int bits = stored ? stored : stencil ? 1 : intOf(get(f, o, "BitsPerComponent", "BPC"), 8), n = cs ? cs->n : 0;
            const size_t row = (static_cast<size_t>(iw) * static_cast<size_t>(n) * static_cast<size_t>(bits) + 7) / 8;
            p = n && cs->kind != C_PATTERN && (bits == 1 || bits == 2 || bits == 4 || bits == 8 || bits == 16) ? static_cast<Picture32*>(kmallocAny(sizeof(Picture32))) : nullptr;
            if (p) { memset(p, 0, sizeof(Picture32)); p->w = p->ownW = iw; p->h = p->ownH = ih; p->px = static_cast<uint32_t*>(kmallocAny(static_cast<size_t>(iw) * static_cast<size_t>(ih) * 4)); if (!p->px) { kfree(p); p = nullptr; } }
            if (p) {
                F lo[32], hi[32];
                bool usual = true;
                for (int i = 0; i < n; i++) {
                    const F a = cs->kind == C_LAB && i ? cs->range[i * 2 - 2] : 0, z = cs->kind == C_TABLE ? static_cast<F>((1 << (bits > 8 ? 8 : bits)) - 1) : cs->kind == C_LAB ? (i ? cs->range[i * 2 - 1] : 100) : 1;
                    lo[i] = static_cast<F>(numberOf(item(f, dec, static_cast<uint32_t>(i * 2)), static_cast<double>(a))); hi[i] = static_cast<F>(numberOf(item(f, dec, static_cast<uint32_t>(i * 2 + 1)), static_cast<double>(z)));
                    if (lo[i] != a || hi[i] != z) usual = false;
                }
                const Obj& key = stencil ? NONE : get(f, o, "Mask");
                int keys[64];
                const bool keyed = key.kind == ARR && key.n >= static_cast<uint32_t>(n) * 2;
                for (int i = 0; keyed && i < n * 2; i++) keys[i] = intOf(item(f, key, static_cast<uint32_t>(i)));
                const F most = static_cast<F>((1 << bits) - 1);
                uint32_t table[256];
                if (n == 1 && bits <= 8) for (int i = 0; i < 1 << bits; i++) {
                    const F v = lo[0] + static_cast<F>(i) * (hi[0] - lo[0]) / most;
                    table[i] = stencil ? (v < 0.5f ? 0xFF000000 | rgb : rgb) : 0xFF000000 | colorOf(*cs, &v);
                    if (keyed && i >= keys[0] && i <= keys[1]) table[i] = 0;
                }
                p->clear = stencil || keyed;
                const uint32_t blank = stencil ? rgb : plain ? 0xFF000000 : 0xFFFFFFFF;
                uint32_t lastIn = 1, lastOut = 0;
                bool cached = false;
                for (int y = 0; y < ih; y++) {
                    if ((y & 15) == 0 && tired()) break;
                    uint32_t* to = p->px + static_cast<size_t>(y) * static_cast<size_t>(iw);
                    const uint8_t* r = d + static_cast<size_t>(y) * row;
                    size_t have = static_cast<size_t>(y) * row < b.len ? b.len - static_cast<size_t>(y) * row : 0;
                    if (have > row) have = row;
                    if (have < row && have < static_cast<size_t>(n)) { for (int x = 0; x < iw; x++) to[x] = blank; continue; }
                    for (int x = 0; x < iw; x++) {
                        if (n == 1 && bits <= 8) {
                            const size_t bit = static_cast<size_t>(x) * static_cast<size_t>(bits);
                            to[x] = bit / 8 < have ? table[r[bit / 8] >> (8 - bits - static_cast<int>(bit & 7)) & ((1 << bits) - 1)] : blank;
                            continue;
                        }
                        const size_t at = static_cast<size_t>(x) * static_cast<size_t>(n);
                        if (bits == 8 && usual && !keyed && cs->kind == C_RGB) { to[x] = at + 2 < have ? 0xFF000000 | static_cast<uint32_t>(r[at]) << 16 | static_cast<uint32_t>(r[at + 1]) << 8 | r[at + 2] : blank; continue; }
                        if (bits == 8 && n == 4 && !keyed && at + 3 < have) { const uint32_t in = be32(r + at); if (cached && in == lastIn) { to[x] = lastOut; continue; } lastIn = in; cached = true; }
                        F v[32];
                        bool out = keyed;
                        for (int i = 0; i < n; i++) {
                            const size_t bit = (at + static_cast<size_t>(i)) * static_cast<size_t>(bits);
                            int raw = 0;
                            if (bit / 8 < have) raw = bits == 16 ? r[bit / 8] << 8 | (bit / 8 + 1 < have ? r[bit / 8 + 1] : 0) : r[bit / 8] >> (8 - bits - static_cast<int>(bit & 7)) & ((1 << bits) - 1);
                            if (keyed && (raw < keys[i * 2] || raw > keys[i * 2 + 1])) out = false;
                            v[i] = lo[i] + static_cast<F>(raw) * (hi[i] - lo[i]) / most;
                        }
                        to[x] = out ? 0 : 0xFF000000 | colorOf(*cs, v);
                        lastOut = to[x];
                    }
                }
            }
        }
        b.release();
        if (!p || stencil || plain || level) return p;
        const Obj &soft = get(f, o, "SMask"), &hard = get(f, o, "Mask");
        const bool shape = soft.kind == STREAM;
        if (!shape && hard.kind != STREAM) return p;
        Picture32* a = pictureOf(shape ? soft : hard, resources, !shape, 0, true, level + 1);
        if (!a) return p;
        if (a->w > p->w || a->h > p->h) { if (static_cast<int64_t>(a->w) * a->h < 60000000) if (Picture32* big = scaleImage(p, a->w > p->w ? a->w : p->w, a->h > p->h ? a->h : p->h)) { freeImage(p); p = big; } }
        for (int y = 0; y < p->h; y++) {
            const uint32_t* r = a->px + static_cast<size_t>(static_cast<int64_t>(y) * a->h / p->h) * static_cast<size_t>(a->w);
            uint32_t* to = p->px + static_cast<size_t>(y) * static_cast<size_t>(p->w);
            for (int x = 0; x < p->w; x++) { const uint32_t v = r[static_cast<int64_t>(x) * a->w / p->w]; to[x] = (to[x] & 0xFFFFFF) | (shape ? v & 255 : v >> 24) << 24; }
        }
        p->clear = true;
        freeImage(a);
        return p;
    }
    void picture(const Obj& o, const Obj* resources) {
        if (hidden || !px) return;
        const bool stencil = get(f, o, "ImageMask", "IM").num != 0;
        const Mat m = s->m;
        // where the unit square goes
        const Pt c[4] = {on(m, {0, 0}), on(m, {1, 0}), on(m, {1, 1}), on(m, {0, 1})};
        F lx = c[0].x, hx = lx, ly = c[0].y, hy = ly;
        for (int i = 1; i < 4; i++) { if (c[i].x < lx) lx = c[i].x; if (c[i].x > hx) hx = c[i].x; if (c[i].y < ly) ly = c[i].y; if (c[i].y > hy) hy = c[i].y; }
        if (hx < static_cast<F>(s->x0) || lx > static_cast<F>(s->x1) || hy < static_cast<F>(s->y0) || ly > static_cast<F>(s->y1) || lx != lx) return;
        Picture32* p = pictureOf(o, resources, stencil, s->fill.pattern ? 0 : s->fill.rgb, false, 0);
        const bool upright = absOf(m.b) + absOf(m.c) < 0.01f || absOf(m.a) + absOf(m.d) < 0.01f;
        int x0 = whole(lx + 0.01f), y0 = whole(ly + 0.01f), x1 = whole(hx + 0.99f), y1 = whole(hy + 0.99f);
        if (x1 <= x0) x1 = x0 + 1;
        if (y1 <= y0) y1 = y0 + 1;
        Mat full = m;
        if (upright) { // to whole pixels, so that strips meet
            const F kx = static_cast<F>(x1 - x0) / (hx - lx > 0.001f ? hx - lx : 0.001f), ky = static_cast<F>(y1 - y0) / (hy - ly > 0.001f ? hy - ly : 0.001f);
            full = times({kx, 0, 0, ky, static_cast<F>(x0) - lx * kx, static_cast<F>(y0) - ly * ky}, m);
        }
        Filler q = {};
        const Pt unit[4] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
        q.polygon(unit, 4, full);
        if (!p) { // not known: a light grey place
            if (!stencil) { Ink gray = {}; gray.rgb = 0xE4E4E7; Source src = {}; src.color = 0xFF000000 | gray.rgb; if (Cover* v = cover(q, false)) { lay(*v, src, s->fillA); dropCover(v); } }
            q.edges.release();
            return;
        }
        const F wide = root(full.a * full.a + full.b * full.b), high = root(full.c * full.c + full.d * full.d);
        int tw = whole(wide + 0.5f), th = whole(high + 0.5f);
        if (tw < 1) tw = 1;
        if (th < 1) th = 1;
        const bool blocks = tw >= p->w * 4 && th >= p->h * 4 && get(f, o, "Interpolate", "I").num == 0; // so few that each is to be seen
        if ((tw != p->w || th != p->h) && !blocks && static_cast<int64_t>(tw) * th < static_cast<int64_t>(w) * h * 4 + 1000000) if (Picture32* n = scaleImage(p, tw, th)) { freeImage(p); p = n; }
        Source src = {};
        src.kind = 3; src.w = w; src.h = h;
        src.tile = layer();
        Mat back;
        if (src.tile && turned(full, &back)) {
            if (x0 < s->x0) x0 = s->x0;
            if (y0 < s->y0) y0 = s->y0;
            if (x1 > s->x1) x1 = s->x1;
            if (y1 > s->y1) y1 = s->y1;
            Source ink = {};
            const bool pattern = stencil && s->fill.pattern && sourceOf(s->fill, ink);
            const F fw = static_cast<F>(p->w), fh = static_cast<F>(p->h);
            for (int y = y0; y < y1; y++) for (int x = x0; x < x1; x++) {
                const Pt u = on(back, {static_cast<F>(x) + 0.5f, static_cast<F>(y) + 0.5f});
                int i = static_cast<int>(u.x * fw), j = static_cast<int>((1 - u.y) * fh);
                i = i < 0 ? 0 : i >= p->w ? p->w - 1 : i; j = j < 0 ? 0 : j >= p->h ? p->h - 1 : j;
                const uint32_t v = p->px[static_cast<size_t>(j) * static_cast<size_t>(p->w) + static_cast<size_t>(i)], a = v >> 24;
                uint32_t& t = src.tile[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)];
                if (pattern) { const uint32_t c2 = ink.at(x, y); t = div255((c2 >> 24) * a) << 24 | div255((c2 >> 16 & 255) * a) << 16 | div255((c2 >> 8 & 255) * a) << 8 | div255((c2 & 255) * a); }
                else t = a == 255 ? v : a << 24 | div255((v >> 16 & 255) * a) << 16 | div255((v >> 8 & 255) * a) << 8 | div255((v & 255) * a);
            }
            ink.release();
            if (Cover* v = cover(q, false)) { lay(*v, src, s->fillA); dropCover(v); }
        }
        src.release();
        q.edges.release();
        freeImage(p);
    }

    // ---- Text ----
    void outline(Shape& to, const Outline& o, const Mat& m) {
        for (int i = 0; i < o.n; i++) { const Step& k = o.s[i]; if (k.op == 0) to.move(on(m, k.a)); else if (k.op == 1) to.put(on(m, k.a)); else if (k.op == 2) to.curve(on(m, k.a), on(m, k.b), on(m, k.c)); else to.close(); }
    }
    bool ownLetter(Shape& to, uint32_t c, int face, F wide, const Mat& m) { // from the letters of the system, as wide as the document wants; m: from 1/1000
        static const int MOST = 1200;
        GlyphPoint* g = static_cast<GlyphPoint*>(kmallocAny(MOST * sizeof(GlyphPoint)));
        if (!g) return false;
        int step = 0;
        const int n = glyphPath(c, face, g, MOST, &step);
        const F own = static_cast<F>(step) * 1000 / 4096;
        F k = wide > 0 && own > 0 ? wide / own : 1;
        if (k > 1.15f) k = 1.15f; // a wide letter keeps its form
        if (k < 0.6f) k = 0.6f;
        const F left = wide > 0 && own * k < wide ? (wide - own * k) / 2 : 0;
        auto pt = [&](const GlyphPoint& q) { return on(m, {left + (static_cast<F>(q.x) * k + (face & F_ITALIC ? static_cast<F>(q.y) / 5 : 0)) * 1000 / 512, static_cast<F>(q.y) * 1000 / 512}); };
        for (int i = 0; i < n;) {
            int e = i;
            while (e < n && !g[e].last) e++;
            if (e >= n) break;
            const int many = e - i + 1;
            const Pt a = pt(g[i]), z = pt(g[e]), first = g[i].on ? a : g[e].on ? z : Pt{(a.x + z.x) / 2, (a.y + z.y) / 2};
            Pt bend = {};
            bool bent = false;
            to.move(first);
            for (int j = g[i].on ? 1 : 0; j < many; j++) {
                const Pt q = pt(g[i + j]);
                if (g[i + j].on) { if (bent) to.quad(bend, q); else to.put(q); bent = false; continue; }
                if (bent) to.quad(bend, {(bend.x + q.x) / 2, (bend.y + q.y) / 2});
                bend = q; bent = true;
            }
            if (bent) to.quad(bend, first);
            to.close();
            i = e + 1;
        }
        kfree(g);
        return n > 0;
    }
    void dingbat(Shape& to, int code, const Mat& m) { // the few that forms and lists use, simplified
        Shape t;
        t.fine = 5;
        if (code == 'l' || code == 'm') t.ellipse(395, 350, 345, 345);
        else if (code == 'n' || code == 'o' || code == 'q') t.box(75, 30, 610, 610, 0, 0);
        else if (code == 'u') { t.move({395, 700}); t.put({745, 350}); t.put({395, 0}); t.put({45, 350}); t.close(); }
        else if (code == '3' || code == '4') { t.move({40, 330}); t.put({140, 430}); t.put({290, 210}); t.put({650, 690}); t.put({730, 640}); t.put({310, 20}); t.close(); }
        else if (code == '5' || code == '6' || code == '7' || code == '8') { t.move({60, 600}); t.put({160, 690}); t.put({380, 440}); t.put({600, 690}); t.put({690, 600}); t.put({460, 350}); t.put({690, 100}); t.put({600, 10}); t.put({380, 260}); t.put({160, 10}); t.put({60, 100}); t.put({290, 350}); t.close(); }
        else if (code == 0xE8 || code == 0xD8 || code == 0xE4) { t.move({40, 280}); t.put({500, 280}); t.put({500, 120}); t.put({760, 350}); t.put({500, 580}); t.put({500, 420}); t.put({40, 420}); t.close(); }
        else if (code != 32) t.box(200, 200, 300, 300, 150, 150);
        for (int i = 0; i < t.parts.n; i++) { const Shape::Part& p = t.parts.at[i]; to.move(on(m, t.pts.at[p.from])); for (int k = p.from + 1; k < p.to; k++) to.put(on(m, t.pts.at[k])); to.close(); }
        t.release();
    }
    void collect(const PdfFont& p, uint32_t code, uint32_t cid, F wide, const Mat& m) { // m: from 1/1000 to pixels
        uint16_t more[2];
        uint32_t c = unicodeOf(p, code, cid, more);
        if (!c || c == 0xAD) { if (!c) return; c = '-'; }
        const Pt a = on(m, {0, -220}), b = on(m, {wide, 780}), e = on(m, {0, 780}), g = on(m, {wide, -220});
        F lx = a.x, hx = a.x, ly = a.y, hy = a.y;
        const Pt all[3] = {b, e, g};
        for (const Pt& q : all) { if (q.x < lx) lx = q.x; if (q.x > hx) hx = q.x; if (q.y < ly) ly = q.y; if (q.y > hy) hy = q.y; }
        if (lx != lx || hx - lx > 1e6f || f.chars.n > 900000) return;
        const F k = 16 / perPoint;
        PdfChar r = {c, whole(lx * k), whole(ly * k), whole((hx - lx) * k) + 1, whole((hy - ly) * k) + 1};
        uint32_t put4[4] = {c, more[0], more[1], 0};
        if (c >= 0xFB00 && c <= 0xFB04) { const char* t = PAIRS[c - 0xFB00]; for (int i = 0; i < 4; i++) put4[i] = i < static_cast<int>(strlen(t)) ? static_cast<uint32_t>(t[i]) : 0; }
        int n = 1;
        while (n < 4 && put4[n]) n++;
        for (int i = 0; i < n; i++) if (PdfChar* q = f.chars.add()) { *q = r; q->c = put4[i]; q->x = r.x + r.w * i / n; q->w = r.w / n; }
    }
    void show(const uint8_t* d, uint32_t n) {
        const PdfFont* p = s->font;
        if (!p) return;
        for (uint32_t i = 0; i < n && !tired();) {
            uint32_t code, cid;
            const int bytes = nextCode(*p, d + i, n - i, &code, &cid);
            i += static_cast<uint32_t>(bytes);
            const F wide = wideOf(*p, cid);
            const Mat text = times(times(s->m, tm), {s->size * s->across, 0, 0, s->size, 0, s->rise});
            const F unit = p->drawn ? 0 : 0.001f;
            const Mat m = p->drawn ? times(text, p->m) : times(text, {unit, 0, 0, unit, p->upright ? -wide / 2000 : 0, p->upright ? -0.88f : 0});
            F step = p->drawn ? wide * p->m.a : wide / 1000;
            if (letters && !hidden) collect(*p, code, cid, wide, p->drawn ? times(text, {0.001f * absOf(p->m.a) * 1000, 0, 0, 0.001f, 0, 0}) : m);
            if (px && p->drawn) letter(*p, static_cast<int>(cid), m);
            else if (px && (s->mode != 3)) {
                Shape shape;
                shape.fine = 0.08f;
                if (p->dots) dingbat(shape, static_cast<int>(cid), m);
                else {
                    const int g = p->file ? glyphOf(*p, cid) : -1;
                    const Outline* o = g >= 0 ? outlineOf(*p->file, g) : nullptr;
                    if (o) outline(shape, *o, m);
                    else if (!p->file) { uint16_t more[2]; const uint32_t c = unicodeOf(*p, code, cid, more); if (c >= 0xFB00 && c <= 0xFB04) { const char* t = PAIRS[c - 0xFB00]; const F each = wide / static_cast<F>(strlen(t)); for (int k = 0; t[k]; k++) ownLetter(shape, static_cast<uint32_t>(t[k]), p->face, each, times(m, {1, 0, 0, 1, each * static_cast<F>(k), 0})); } else if (c && c != 32 && c != 0xA0) ownLetter(shape, c, p->face, wide, m); }
                }
                if (shape.parts.n) {
                    const int how = s->mode & 3;
                    if (how == 0 || how == 2) { Filler q = {}; sides(q, shape, SAME); paint(q, false, s->fill, s->fillA); q.edges.release(); }
                    if (how == 1 || how == 2) strokePath(shape, SAME, s->line.width * scaleOf(s->m));
                    if (s->mode >= 4) { sides(textClip, shape, SAME); textClips = true; }
                }
                shape.release();
            }
            if (p->upright) { const F down = -s->size + 0 - s->space - (bytes == 1 && code == 32 ? s->word : 0); tm = times(tm, {1, 0, 0, 1, 0, down}); }
            else { const F across = (step * s->size + s->space + (bytes == 1 && code == 32 ? s->word : 0)) * s->across; tm = times(tm, {1, 0, 0, 1, across, 0}); }
        }
    }
    void letter(const PdfFont& p, int code, const Mat& m) { // of a Type 3 font
        if (depth > 6 || s->mode == 3) return;
        const char* name = p.name[code & 255] ? p.name[code & 255] : nameOf(p.letter[code & 255]);
        if (!name || !p.procs) return;
        const Obj& o = get(f, *p.procs, name);
        if (o.kind != STREAM || !save()) return;
        State* mine = s;
        const Mat keepT = tm, keepL = lm, keepH = home;
        const bool keepC = colorless, keepLetters = letters;
        s->m = m;
        letters = false;
        s->line.width = 1; s->line.dashes = 0; s->line.cap = s->line.join = 0;
        s->stroke = s->fill; s->strokeA = s->fillA;
        stream(o, isDict(*p.res) ? *p.res : *res);
        colorless = keepC; letters = keepLetters;
        while (s != mine) restore();
        restore();
        tm = keepT; lm = keepL; home = keepH;
    }

    // ---- Forms, masks, what is switched off ----
    const Obj* res;
    bool isOff(const Obj& o) {
        if (!isDict(o)) return false;
        const Obj& off = get(f, get(f, get(f, get(f, f.trailer, "Root"), "OCProperties"), "D"), "OFF");
        if (is(get(f, o, "Type"), "OCMD")) {
            const Obj& g = get(f, o, "OCGs");
            if (g.kind != ARR) return isDict(g) && !is(get(f, g, "Type"), "OCMD") && isOff(g);
            for (uint32_t i = 0; i < g.n; i++) { const Obj& k = item(f, g, i); if (!is(get(f, k, "Type"), "OCMD") && !isOff(k)) return false; }
            return g.n > 0;
        }
        for (uint32_t i = 0; off.kind == ARR && i < off.n; i++) if (&item(f, off, i) == &o) return true;
        return false;
    }
    void form(const Obj& o, const Mat* extra = nullptr) {
        if (depth > 14 || !save()) return;
        State* mine = s;
        const Obj &m = get(f, o, "Matrix"), &b = get(f, o, "BBox"), &r = get(f, o, "Resources"), &group = get(f, o, "Group");
        if (extra) s->m = times(s->m, *extra);
        if (m.kind == ARR && m.n >= 6) s->m = times(s->m, matOf(m));
        if (b.kind == ARR && b.n >= 4) { Shape t; const F x = static_cast<F>(numberOf(item(f, b, 0))), y = static_cast<F>(numberOf(item(f, b, 1))), x1 = static_cast<F>(numberOf(item(f, b, 2))), y1 = static_cast<F>(numberOf(item(f, b, 3))); t.move({x, y}); t.put({x1, y}); t.put({x1, y1}); t.put({x, y1}); t.close(); cutPath(t, s->m, false); t.release(); }
        const Mat keepT = tm, keepL = lm, keepH = home;
        home = s->m;
        const bool apart = px && is(get(f, group, "S"), "Transparency") && (s->fillA < 1 || s->soft || s->mix != MIX_NORMAL);
        uint32_t* below = px;
        const F alpha = s->fillA;
        if (s->x1 > s->x0 && s->y1 > s->y0) {
            if (apart) {
                px = layer();
                if (px && save()) {
                    s->fillA = s->strokeA = 1; s->mix = MIX_NORMAL;
                    dropCover(s->soft);
                    stream(o, isDict(r) ? r : *res);
                    while (s != mine) restore();
                    uint32_t* top = px;
                    px = below;
                    blendLayer(top, alpha);
                    px = top;
                }
                kfree(px);
                px = below;
            } else stream(o, isDict(r) ? r : *res);
        }
        while (s != mine) restore();
        restore();
        tm = keepT; lm = keepL; home = keepH;
    }
    void softMask(const Obj& o) {
        dropCover(s->soft);
        if (!isDict(o) || !px || depth > 8) return;
        const Obj &g = get(f, o, "G"), &bc = get(f, o, "BC"), &tr = get(f, o, "TR");
        const bool bright = is(get(f, o, "S"), "Luminosity");
        if (g.kind != STREAM) return;
        uint32_t* below = px;
        px = layer();
        Cover* c = px ? newCover(0, 0, w, h) : nullptr;
        if (c && save()) {
            State* mine = s;
            s->x0 = s->y0 = 0; s->x1 = w; s->y1 = h;
            dropCover(s->clip); dropCover(s->soft);
            s->fillA = s->strokeA = 1; s->mix = MIX_NORMAL;
            s->fill.cs = s->stroke.cs = plainColors(f, C_GRAY); s->fill.rgb = s->stroke.rgb = 0; s->fill.pattern = s->stroke.pattern = nullptr;
            uint32_t ground = 0;
            if (bright && bc.kind == ARR) { F v[32] = {}; for (uint32_t i = 0; i < 32; i++) v[i] = static_cast<F>(numberOf(item(f, bc, i))); if (Colors* cs = colorsOf(f, get(f, get(f, g, "Group"), "CS"), res)) ground = colorOf(*cs, v); }
            const bool keep = letters;
            letters = false;
            form(g);
            letters = keep;
            while (s != mine) restore();
            restore();
            Tint* t = isDict(tr) ? tintOf(f, tr) : nullptr;
            if (t && t->in != 1) { tintRelease(t); t = nullptr; }
            uint8_t turn[256];
            for (int i = 0; i < 256; i++) { turn[i] = static_cast<uint8_t>(i); if (t) { const F v = static_cast<F>(i) / 255; F r[32] = {}; useTint(*t, &v, r); turn[i] = static_cast<uint8_t>(byteOf(r[0])); } }
            tintRelease(t);
            const int gr[3] = {static_cast<int>(ground >> 16 & 255), static_cast<int>(ground >> 8 & 255), static_cast<int>(ground & 255)}, gl = lumOf(gr);
            for (size_t i = 0; i < static_cast<size_t>(w) * static_cast<size_t>(h); i++) {
                const uint32_t v = px[i];
                int a = static_cast<int>(v >> 24);
                if (bright) { const int q[3] = {static_cast<int>(v >> 16 & 255), static_cast<int>(v >> 8 & 255), static_cast<int>(v & 255)}; a = lumOf(q) + gl * (255 - a) / 255; if (a > 255) a = 255; }
                c->a[i] = turn[a];
            }
            s->soft = c;
            c = nullptr;
        }
        dropCover(c);
        kfree(px);
        px = below;
    }

    // ---- The language ----
    void setLook(const Obj& g) { // gs
        if (!isDict(g)) return;
        for (uint32_t i = 0; i < g.n; i++) {
            const char* k = g.pairs[i].key;
            const Obj& v = follow(f, g.pairs[i].value);
            if (same(k, "LW")) s->line.width = static_cast<F>(numberOf(v)); else if (same(k, "LC")) s->line.cap = static_cast<uint8_t>(intOf(v)); else if (same(k, "LJ")) s->line.join = static_cast<uint8_t>(intOf(v)); else if (same(k, "ML")) s->line.miter = static_cast<F>(numberOf(v));
            else if (same(k, "D")) dash(item(f, v, 0), item(f, v, 1));
            else if (same(k, "ca")) s->fillA = held(static_cast<F>(numberOf(v)), 0, 1); else if (same(k, "CA")) s->strokeA = held(static_cast<F>(numberOf(v)), 0, 1);
            else if (same(k, "BM")) { const Obj& n = v.kind == ARR ? item(f, v, 0) : v; s->mix = MIX_NORMAL; for (int b = 0; b < MIXES; b++) if (is(n, MIX_NAMES[b])) s->mix = static_cast<Mix>(b); }
            else if (same(k, "SMask")) softMask(v);
            else if (same(k, "Font") && v.kind == ARR) { s->font = fontOf(f, item(f, v, 0)); s->size = static_cast<F>(numberOf(item(f, v, 1))); }
        }
    }
    void dash(const Obj& a, const Obj& phase) {
        s->line.dashes = 0;
        F all = 0;
        for (uint32_t i = 0; a.kind == ARR && i < a.n && i < 16; i++) { s->line.dash[i] = static_cast<F>(numberOf(item(f, a, i))); if (s->line.dash[i] < 0) s->line.dash[i] = 0; all += s->line.dash[i]; s->line.dashes++; }
        if (all <= 0) s->line.dashes = 0;
        if (s->line.dashes & 1 && s->line.dashes <= 8) { for (int i = 0; i < s->line.dashes; i++) s->line.dash[s->line.dashes + i] = s->line.dash[i]; s->line.dashes *= 2; }
        s->line.dashAt = static_cast<F>(numberOf(phase));
    }
    void setInk(Ink& k, Colors* cs, const Obj* v, int n) {
        if (colorless || !cs) return;
        k.cs = cs; k.pattern = nullptr;
        for (int i = 0; i < 32; i++) k.c[i] = i < n ? static_cast<F>(numberOf(v[i])) : 0;
        if (cs->kind == C_CMYK && !n) k.c[3] = 1;
        if (cs->kind == C_TINT && !n) for (int i = 0; i < 32; i++) k.c[i] = 1;
        k.rgb = colorOf(*cs, k.c);
    }
    void setAny(Ink& k, const List<Obj>& a) { // SCN
        if (colorless || !k.cs) return;
        if (a.n && a.at[a.n - 1].kind == NAME) {
            const Obj& p = get(f, get(f, *res, "Pattern"), a.at[a.n - 1].s);
            Colors* cs = k.cs;
            if (cs->base && a.n > 1) { F v[32] = {}; for (int i = 0; i < a.n - 1 && i < 32; i++) v[i] = static_cast<F>(numberOf(a.at[i])); k.rgb = colorOf(*cs->base, v); }
            k.pattern = isDict(p) ? &p : nullptr;
            return;
        }
        setInk(k, k.cs, a.at, a.n);
    }
    void endPath() {
        if (clipNext) { if (path.parts.n) cutPath(path, s->m, clipNext == 2); else { s->x1 = s->x0; s->y1 = s->y0; } }
        clipNext = 0;
        path.pts.n = path.parts.n = 0;
        path.open = false;
    }
    void drawPath(bool fill, bool odd, bool stroke) {
        if (!hidden && px) {
            if (fill) { Filler q = {}; boxes(q, path, s->m); paint(q, odd, s->fill, s->fillA); q.edges.release(); }
            if (stroke) strokePath(path, s->m, s->line.width);
        }
        endPath();
    }
    void stream(const Obj& o, const Obj& resources) { Buffer b; unpack(f, o, b); run(b, resources); b.release(); }
    void inlinePicture(Lex& x) {
        List<Obj> v;
        while (true) { const Obj o = x.next(); if (o.kind == END || (o.kind == OP && same(o.s, "ID"))) break; if (Obj* q = v.add()) *q = o; }
        if (x.at < x.n && isSpace(x.d[x.at])) x.at++;
        const size_t from = x.at;
        // it ends with EI between spaces, and something readable behind it
        size_t end = from;
        for (;; end++) {
            if (end + 2 > x.n) { end = x.n; break; }
            if (x.d[end] != 'E' || x.d[end + 1] != 'I' || (end > from && !isSpace(x.d[end - 1])) || (end + 2 < x.n && !isSpace(x.d[end + 2]))) continue;
            bool fine = true;
            for (size_t i = end + 2; i < end + 12 && i < x.n; i++) if (x.d[i] > 126 || (x.d[i] < 32 && !isSpace(x.d[i]))) fine = false;
            if (fine) break;
        }
        Obj d = NONE;
        d.pairs = static_cast<Pair*>(x.arena->get(static_cast<size_t>(v.n / 2 + 1) * sizeof(Pair)));
        if (d.pairs) {
            d.kind = STREAM;
            for (int i = 0; i + 1 < v.n; i += 2) if (v.at[i].kind == NAME) d.pairs[d.n++] = {v.at[i].s, v.at[i + 1]};
            // the bytes are not in the file but here: a document of its own for a moment
            const uint8_t* was = f.d;
            const size_t wasN = f.n;
            Obj raw = d;
            raw.at = 0; raw.len = static_cast<uint32_t>(end - from);
            Pdf& g = f;
            // everything it refers to has to be read before
            const Obj& name = get(f, raw, "ColorSpace", "CS");
            colorsOf(f, name, res);
            g.d = x.d + from; g.n = end - from;
            picture(raw, res);
            g.d = was; g.n = wasN;
        }
        v.release();
        x.at = end + 2 > x.n ? x.n : end + 2;
    }
    void run(const Buffer& b, const Obj& resources) {
        if (depth > 16 || taskStackLeft() < 60000) return;
        depth++;
        const Obj* keepRes = res;
        res = &resources;
        const int keepMarks = marks, keepHidden = hidden;
        const uint64_t keepHides = markHides;
        State* const floor = s;
        Shape outer = path;             // a letter may be drawn in the middle of a path of others
        path = Shape();
        Arena own;
        own.limit = 128u << 20;
        Lex x = lexOf(f, reinterpret_cast<const uint8_t*>(b.text()), b.len, 0);
        x.arena = &own;
        x.refs = false;
        List<Obj> a;
        const size_t fresh = 1u << 20;
        while (!tired()) {
            if (!a.n && own.total > fresh) own.release();
            const Obj o = x.next();
            if (o.kind == END) break;
            if (o.kind != OP) { if (a.n >= 600) a.n = 0; if (Obj* q = a.add()) *q = o; continue; }
            auto v = [&](int i) { return i < a.n ? static_cast<F>(numberOf(a.at[i])) : 0.0f; };
            const char* t = o.s;
            const uint32_t op = static_cast<uint32_t>(static_cast<uint8_t>(t[0])) | (t[0] && t[1] ? static_cast<uint32_t>(static_cast<uint8_t>(t[1])) << 8 | (t[2] ? static_cast<uint32_t>(static_cast<uint8_t>(t[2])) << 16 : 0) : 0);
#define P1(a) static_cast<uint32_t>(a)
#define P2(a, b) (static_cast<uint32_t>(a) | static_cast<uint32_t>(b) << 8)
#define P3(a, b, c) (P2(a, b) | static_cast<uint32_t>(c) << 16)
            if (o.n > 3) { a.n = 0; continue; }
            switch (op) {
                case P1('q'): save(); break;
                case P1('Q'): if (s != floor) restore(); break;
                case P2('c', 'm'): if (a.n >= 6) s->m = times(s->m, {v(0), v(1), v(2), v(3), v(4), v(5)}); break;
                case P1('w'): s->line.width = absOf(v(0)); break;
                case P1('J'): s->line.cap = static_cast<uint8_t>(intOf(a.n ? a.at[0] : NONE)); break;
                case P1('j'): s->line.join = static_cast<uint8_t>(intOf(a.n ? a.at[0] : NONE)); break;
                case P1('M'): s->line.miter = v(0); break;
                case P1('d'): if (a.n >= 2) dash(a.at[0], a.at[1]); break;
                case P2('g', 's'): if (a.n && a.at[0].kind == NAME) setLook(get(f, get(f, *res, "ExtGState"), a.at[0].s)); break;
                // the path
                case P1('m'): { const F big = scaleOf(s->m); path.fine = big > 1e-6f ? 0.1f / big : 1000; path.move({v(0), v(1)}); break; }
                case P1('l'): path.put({v(0), v(1)}); break;
                case P1('c'): path.curve({v(0), v(1)}, {v(2), v(3)}, {v(4), v(5)}); break;
                case P1('v'): path.curve(path.pen, {v(0), v(1)}, {v(2), v(3)}); break;
                case P1('y'): path.curve({v(0), v(1)}, {v(2), v(3)}, {v(2), v(3)}); break;
                case P1('h'): path.close(); break;
                case P2('r', 'e'): { const F big = scaleOf(s->m), X = v(0), Y = v(1), W = v(2), H = v(3); path.fine = big > 1e-6f ? 0.1f / big : 1000; path.move({X, Y}); path.put({X + W, Y}); path.put({X + W, Y + H}); path.put({X, Y + H}); path.close(); break; }
                case P1('S'): drawPath(false, false, true); break;
                case P1('s'): path.close(); drawPath(false, false, true); break;
                case P1('f'): case P1('F'): drawPath(true, false, false); break;
                case P2('f', '*'): drawPath(true, true, false); break;
                case P1('B'): drawPath(true, false, true); break;
                case P2('B', '*'): drawPath(true, true, true); break;
                case P1('b'): path.close(); drawPath(true, false, true); break;
                case P2('b', '*'): path.close(); drawPath(true, true, true); break;
                case P1('n'): endPath(); break;
                case P1('W'): clipNext = 1; break;
                case P2('W', '*'): clipNext = 2; break;
                // colours
                case P2('C', 'S'): case P2('c', 's'): if (a.n) if (Colors* c = colorsOf(f, a.at[0], res)) setInk(op == P2('C', 'S') ? s->stroke : s->fill, c, nullptr, 0); break;
                case P2('S', 'C'): case P3('S', 'C', 'N'): setAny(s->stroke, a); break;
                case P2('s', 'c'): case P3('s', 'c', 'n'): setAny(s->fill, a); break;
                case P1('G'): setInk(s->stroke, plainColors(f, C_GRAY), a.at, a.n); break;
                case P1('g'): setInk(s->fill, plainColors(f, C_GRAY), a.at, a.n); break;
                case P2('R', 'G'): setInk(s->stroke, plainColors(f, C_RGB), a.at, a.n); break;
                case P2('r', 'g'): setInk(s->fill, plainColors(f, C_RGB), a.at, a.n); break;
                case P1('K'): setInk(s->stroke, plainColors(f, C_CMYK), a.at, a.n); break;
                case P1('k'): setInk(s->fill, plainColors(f, C_CMYK), a.at, a.n); break;
                case P2('s', 'h'): if (a.n && a.at[0].kind == NAME && px && !hidden) {
                    Source q = {};
                    const Obj& sh = get(f, get(f, *res, "Shading"), a.at[0].s);
                    if (save()) {
                        const Obj& bb = get(f, sh, "BBox");
                        if (bb.kind == ARR) { Shape r; const F X = static_cast<F>(numberOf(item(f, bb, 0))), Y = static_cast<F>(numberOf(item(f, bb, 1))), X1 = static_cast<F>(numberOf(item(f, bb, 2))), Y1 = static_cast<F>(numberOf(item(f, bb, 3))); r.move({X, Y}); r.put({X1, Y}); r.put({X1, Y1}); r.put({X, Y1}); r.close(); cutPath(r, s->m, false); r.release(); }
                        if (shading(sh, s->m, q, false)) if (Cover* c = newCover(s->x0, s->y0, s->x1, s->y1)) { memset(c->a, 255, static_cast<size_t>(c->x1 - c->x0) * static_cast<size_t>(c->y1 - c->y0)); lay(*c, q, s->fillA); dropCover(c); }
                        q.release();
                        restore();
                    }
                } break;
                // text
                case P2('B', 'T'): tm = lm = SAME; break;
                case P2('E', 'T'): if (textClips) { cutTo(textClip, false); textClips = false; } break;
                case P2('T', 'c'): s->space = v(0); break;
                case P2('T', 'w'): s->word = v(0); break;
                case P2('T', 'z'): s->across = v(0) / 100; break;
                case P2('T', 'L'): s->lead = v(0); break;
                case P2('T', 's'): s->rise = v(0); break;
                case P2('T', 'r'): s->mode = intOf(a.n ? a.at[0] : NONE) & 7; break;
                case P2('T', 'f'): if (a.n >= 2 && a.at[0].kind == NAME) { s->font = fontOf(f, get(f, get(f, *res, "Font"), a.at[0].s)); s->size = v(1); } break;
                case P2('T', 'd'): lm = tm = times(lm, {1, 0, 0, 1, v(0), v(1)}); break;
                case P2('T', 'D'): s->lead = -v(1); lm = tm = times(lm, {1, 0, 0, 1, v(0), v(1)}); break;
                case P2('T', 'm'): lm = tm = {v(0), v(1), v(2), v(3), v(4), v(5)}; break;
                case P2('T', '*'): lm = tm = times(lm, {1, 0, 0, 1, 0, -s->lead}); break;
                case P2('T', 'j'): if (a.n && a.at[0].kind == STR) show(reinterpret_cast<const uint8_t*>(a.at[0].s), a.at[0].n); break;
                case P1('\''): case P1('"'): {
                    if (op == P1('"') && a.n >= 3) { s->word = v(0); s->space = v(1); }
                    lm = tm = times(lm, {1, 0, 0, 1, 0, -s->lead});
                    if (a.n && a.at[a.n - 1].kind == STR) show(reinterpret_cast<const uint8_t*>(a.at[a.n - 1].s), a.at[a.n - 1].n);
                    break;
                }
                case P2('T', 'J'): if (a.n && a.at[0].kind == ARR) for (uint32_t i = 0; i < a.at[0].n; i++) {
                    const Obj& k = a.at[0].items[i];
                    if (k.kind == STR) show(reinterpret_cast<const uint8_t*>(k.s), k.n);
                    else if (k.kind == NUM) { const F by = -static_cast<F>(k.num) / 1000 * s->size; tm = times(tm, s->font && s->font->upright ? Mat{1, 0, 0, 1, 0, by} : Mat{1, 0, 0, 1, by * s->across, 0}); }
                } break;
                case P2('d', '1'): colorless = true; break;
                // the rest
                case P2('D', 'o'): if (a.n && a.at[0].kind == NAME) {
                    const Obj& k = get(f, get(f, *res, "XObject"), a.at[0].s);
                    if (k.kind != STREAM) break;
                    const bool off = isOff(get(f, k, "OC"));
                    if (off) hidden++;
                    if (is(get(f, k, "Subtype"), "Image")) picture(k, res); else if (is(get(f, k, "Subtype"), "Form") || get(f, k, "BBox").kind == ARR) form(k);
                    if (off) hidden--;
                } break;
                case P2('B', 'I'): inlinePicture(x); break;
                case P3('B', 'M', 'C'): case P3('B', 'D', 'C'): {
                    bool off = false;
                    if (op == P3('B', 'D', 'C') && a.n >= 2 && is(a.at[0], "OC") && a.at[1].kind == NAME) off = isOff(get(f, get(f, *res, "Properties"), a.at[1].s));
                    marks++;
                    if (marks < 64) { if (off) { markHides |= 1ull << marks; hidden++; } else markHides &= ~(1ull << marks); }
                    break;
                }
                case P3('E', 'M', 'C'): if (marks > keepMarks) { if (marks < 64 && markHides >> marks & 1) hidden--; marks--; } break;
                default: break;
            }
            a.n = 0;
        }
        while (s != floor) restore();
        marks = keepMarks; hidden = keepHidden; markHides = keepHides;
        a.release();
        x.release();
        own.release();
        path.release();
        path = outer;
        clipNext = 0;
        res = keepRes;
        depth--;
    }
    void notes(const Obj& page) { // what lies on the page: filled in fields, stamps, marks
        const Obj& all = get(f, page, "Annots");
        for (uint32_t i = 0; all.kind == ARR && i < all.n && i < 5000 && !tired(); i++) {
            const Obj& a = item(f, all, i);
            if (!isDict(a) || intOf(get(f, a, "F")) & (2 | 32) || is(get(f, a, "Subtype"), "Popup") || isOff(get(f, a, "OC"))) continue;
            const Obj* n = &get(f, get(f, a, "AP"), "N");
            if (n->kind == DICT) { const Obj& as = get(f, a, "AS"); n = as.kind == NAME ? &get(f, *n, as.s) : &NONE; }
            const Obj &r = get(f, a, "Rect"), &b = get(f, *n, "BBox"), &m = get(f, *n, "Matrix");
            if (n->kind != STREAM || r.kind != ARR || r.n < 4 || b.kind != ARR || b.n < 4) continue;
            F q[4], t[4];
            for (uint32_t k = 0; k < 4; k++) { q[k] = static_cast<F>(numberOf(item(f, r, k))); t[k] = static_cast<F>(numberOf(item(f, b, k))); }
            const Mat own = m.kind == ARR && m.n >= 6 ? matOf(m) : SAME;
            F lx = 1e9f, ly = 1e9f, hx = -1e9f, hy = -1e9f;
            for (int k = 0; k < 4; k++) { const Pt p = on(own, {t[k & 1 ? 2 : 0], t[k & 2 ? 3 : 1]}); if (p.x < lx) lx = p.x; if (p.x > hx) hx = p.x; if (p.y < ly) ly = p.y; if (p.y > hy) hy = p.y; }
            if (hx - lx < 1e-6f || hy - ly < 1e-6f) continue;
            const F rx = q[0] < q[2] ? q[0] : q[2], ry = q[1] < q[3] ? q[1] : q[3], kx = absOf(q[2] - q[0]) / (hx - lx), ky = absOf(q[3] - q[1]) / (hy - ly);
            const Mat fit = {kx, 0, 0, ky, rx - lx * kx, ry - ly * ky};
            form(*n, &fit);
        }
    }
};

bool drawPage(Pdf& f, int page, uint32_t* px, int w, int h, bool (*stop)()) {
    f.chars.n = 0;
    f.missing = 0;
    if (page < 0 || page >= f.page.n) return false;
    const Obj& o = *f.page.at[page];
    const Frame at = frameOf(f, page, px ? w : 0, px ? h : 0);
    if (!px) { w = whole(at.w) + 1; h = whole(at.h) + 1; }
    const bool apart = is(get(f, get(f, o, "Group"), "S"), "Transparency"); // a layer of its own, put on the paper at the end
    const size_t all = static_cast<size_t>(w) * static_cast<size_t>(h);
    if (px) for (size_t i = 0; i < all; i++) px[i] = apart ? 0 : 0xFFFFFFFF;
    Painter k = {f, px, w, h, stop ? stop : never, nullptr, 0, 0, false, 0, 0, 0, false, true, px ? static_cast<F>(w) / at.w : 1, 0, SAME, SAME, {}, 0, {}, false, at.m, &NONE};
    State st;
    k.start(st, at.m);
    const Obj &c = get(f, o, "Contents"), &res = inherited(f, o, "Resources");
    Buffer b;
    b.limit = 256u << 20;
    if (c.kind == ARR) for (uint32_t i = 0; i < c.n; i++) { Buffer one; unpack(f, item(f, c, i), one); b.append(one.text(), one.len); b.append("\n", 1); one.release(); }
    else unpack(f, c, b);
    if (k.save()) { k.run(b, res); while (k.s != &st) k.restore(); } // what lies on the page starts afresh
    b.release();
    k.res = &res;
    k.notes(o);
    k.finish(st);
    if (px && apart) for (size_t i = 0; i < all; i++) if (const uint32_t a = 255 - (px[i] >> 24)) px[i] += a << 24 | a << 16 | a << 8 | a;
    return !k.dead;
}
}
void pdfSize(Pdf* p, int page, int* w, int* h) { if (page < 0 || page >= p->page.n) { *w = *h = 16; return; } const Frame a = frameOf(*p, page, 0, 0); *w = whole(a.w * 16 + 0.5f); *h = whole(a.h * 16 + 0.5f); }
bool pdfDraw(Pdf* p, int page, uint32_t* px, int w, int h, bool (*stop)()) { return w > 0 && h > 0 && drawPage(*p, page, px, w, h, stop); }
bool pdfRead(Pdf* p, int page, bool (*stop)()) { return drawPage(*p, page, nullptr, 0, 0, stop); }
