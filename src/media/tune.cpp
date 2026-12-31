// Sound files: MP3 (ISO 11172-3 and 13818-3, layer III), FLAC (RFC 9639), WAV and plain AAC,
// and the names inside them. See media.hpp.
#include <heap.hpp>
#include <media.hpp>
#include <string.hpp>
#include <text.hpp>
#include "mp3_tables.inc"

typedef float F;
static double sine(double v) { asm("fsin" : "+t"(v)); return v; }
static double cosine(double v) { asm("fcos" : "+t"(v)); return v; }
static double root(double v) { return __builtin_sqrt(v); }
static const double PI = 3.14159265358979323846;

namespace { // other files have one of the same name
struct Reader {
    const uint8_t* d;
    size_t n, at;
    uint32_t bit() { const uint32_t v = at < n * 8 ? d[at >> 3] >> (7 - (at & 7)) & 1u : 0u; at++; return v; }
    uint32_t get(int k) {
        uint32_t v = 0;
        while (k > 0) {
            const int here = 8 - static_cast<int>(at & 7), take = k < here ? k : here;
            v = v << take | ((at < n * 8 ? d[at >> 3] : 0u) >> (here - take) & ((1u << take) - 1));
            at += static_cast<size_t>(take); k -= take;
        }
        return v;
    }
    int32_t sign(int k) { if (!k) return 0; const uint32_t v = get(k); return static_cast<int32_t>(v << (32 - k)) >> (32 - k); }
    bool over() const { return at > n * 8; }
};

// ---------------------------------------------------------------------------
// MP3
// ---------------------------------------------------------------------------
struct Head { int rate, table, channels, mode, moments; bool one, check; uint32_t size; }; // one: MPEG 1; the others have halves of everything
bool headOf(const uint8_t* d, Head* h) {
    static const int KBIT[2][15] = {{0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320}, {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160}};
    static const int RATE[3] = {44100, 48000, 32000};
    if (d[0] != 0xFF || (d[1] & 0xE0) != 0xE0 || (d[1] >> 1 & 3) != 1) return false;
    const int version = d[1] >> 3 & 3, bits = d[2] >> 4, rate = d[2] >> 2 & 3;
    if (version == 1 || rate == 3 || !bits || bits == 15) return false;
    h->one = version == 3;
    h->rate = RATE[rate] >> (version == 3 ? 0 : version == 2 ? 1 : 2);
    h->table = rate + (version == 3 ? 0 : version == 2 ? 3 : 6);
    h->mode = d[3] >> 4;
    h->channels = h->mode >> 2 == 3 ? 1 : 2;
    h->moments = h->one ? 1152 : 576;
    h->check = !(d[1] & 1);
    h->size = static_cast<uint32_t>((h->one ? 144000 : 72000) * KBIT[!h->one][bits] / h->rate) + (d[2] >> 1 & 1);
    return h->size > 40;
}
struct Part { // one granule of one channel
    int bits, big, gain, pack, kind, table[3], more[3], sub[3], quad, slen[4];
    bool mixed, pre, coarse;
    int first, second;          // where the second and third region begin
    int last;                   // after the last line that is not zero
};
struct Mp3 {
    int16_t node[2900], top[16];// trees: the next node, or -1 - value
    F power[8207], cos36[36][18], cos12[12][6], win[4][36], cosSyn[64][32], window[512], cs[8], ca[8];
    uint8_t main[4096];         // what frames left for later ones, and the present one
    size_t kept;
    uint8_t scaleLong[2][23], scaleShort[2][13][3], wrong[2][39]; // wrong: this place is not a direction (39: 23 long; 13 * 3 short)
    F x[2][576], swap[576], rest[2][576], v[2][1024];
    int vAt;
    int16_t out[1152 * 2];
};
const uint8_t LIN[32] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 6, 8, 10, 13, 4, 5, 6, 7, 8, 9, 11, 13};
int plant(Mp3& m, Reader& b, int& used) { // a tree from the packed ones
    if (b.bit()) return -1 - static_cast<int>(b.get(8));
    const int at = used;
    used += 2;
    const int left = plant(m, b, used), right = plant(m, b, used);
    m.node[at] = static_cast<int16_t>(left); m.node[at + 1] = static_cast<int16_t>(right);
    return at;
}
Mp3* mp3Open() {
    Mp3* m = static_cast<Mp3*>(kmallocAny(sizeof(Mp3)));
    if (!m) return nullptr;
    memset(static_cast<void*>(m), 0, sizeof(*m));
    Reader b = {TREES, sizeof(TREES), 0};
    int used = 0;
    for (int i = 0; i < 16; i++) m->top[i] = static_cast<int16_t>(plant(*m, b, used));
    for (int i = 0; i < 8207; i++) { // i^(4/3) by Newton from the one before
        double c = i ? 1 : 0;
        if (i) { c = i < 8 ? 1.5 : root(root(static_cast<double>(i))) * 1.5; for (int k = 0; k < 30; k++) c = c - (c * c * c - i) / (3 * c * c); }
        m->power[i] = static_cast<F>(i * c);
    }
    for (int i = 0; i < 36; i++) for (int k = 0; k < 18; k++) m->cos36[i][k] = static_cast<F>(cosine(PI / 72 * (2 * i + 19) * (2 * k + 1)));
    for (int i = 0; i < 12; i++) for (int k = 0; k < 6; k++) m->cos12[i][k] = static_cast<F>(cosine(PI / 24 * (2 * i + 7) * (2 * k + 1)));
    for (int i = 0; i < 36; i++) {
        const F full = static_cast<F>(sine(PI / 36 * (i + 0.5)));
        m->win[0][i] = full;
        m->win[1][i] = i < 18 ? full : i < 24 ? 1 : i < 30 ? static_cast<F>(sine(PI / 12 * (i - 18 + 0.5))) : 0;
        m->win[2][i] = i < 12 ? static_cast<F>(sine(PI / 12 * (i + 0.5))) : 0;
        m->win[3][i] = i < 6 ? 0 : i < 12 ? static_cast<F>(sine(PI / 12 * (i - 6 + 0.5))) : i < 18 ? 1 : full;
    }
    for (int i = 0; i < 64; i++) for (int k = 0; k < 32; k++) m->cosSyn[i][k] = static_cast<F>(cosine(PI / 64 * (16 + i) * (2 * k + 1)));
    for (int i = 0; i < 257; i++) { const F v = static_cast<F>(WINDOW[i]) / 65536 * 32768; m->window[i] = v; if (i && i < 256) m->window[512 - i] = i & 63 ? -v : v; }
    static const F CI[8] = {-0.6f, -0.535f, -0.33f, -0.185f, -0.095f, -0.041f, -0.0142f, -0.0037f};
    for (int i = 0; i < 8; i++) { const double r = root(1 + static_cast<double>(CI[i]) * CI[i]); m->cs[i] = static_cast<F>(1 / r); m->ca[i] = static_cast<F>(CI[i] / r); }
    return m;
}
void mp3Flush(Mp3& m) { m.kept = 0; memset(m.rest, 0, sizeof(m.rest)); memset(m.v, 0, sizeof(m.v)); }
F quarter(int e) { // 2^(e/4)
    static const F PARTS[4] = {1, 1.189207115f, 1.414213562f, 1.681792831f};
    int k = e >> 2;
    if (k < -120) return 0;
    if (k > 120) k = 120;
    union { uint32_t u; F f; } v = {static_cast<uint32_t>(k + 127) << 23};
    return v.f * PARTS[e & 3];
}
void scalesOne(Mp3& m, Reader& b, const Part& p, int ch, int again) { // MPEG 1; again: parts that are as in the granule before
    static const uint8_t A[16] = {0, 0, 0, 0, 3, 1, 1, 1, 2, 2, 2, 3, 3, 3, 4, 4}, B[16] = {0, 1, 2, 3, 0, 1, 2, 3, 1, 2, 3, 1, 2, 3, 2, 3};
    const int a = A[p.pack & 15], c = B[p.pack & 15];
    if (p.kind == 2) {
        if (p.mixed) for (int i = 0; i < 8; i++) m.scaleLong[ch][i] = static_cast<uint8_t>(b.get(a));
        for (int i = p.mixed ? 3 : 0; i < 12; i++) for (int w = 0; w < 3; w++) m.scaleShort[ch][i][w] = static_cast<uint8_t>(b.get(i < 6 ? a : c));
        for (int w = 0; w < 3; w++) m.scaleShort[ch][12][w] = 0;
        return;
    }
    static const uint8_t FROM[5] = {0, 6, 11, 16, 21};
    for (int k = 0; k < 4; k++) if (!(again >> (3 - k) & 1)) for (int i = FROM[k]; i < FROM[k + 1]; i++) m.scaleLong[ch][i] = static_cast<uint8_t>(b.get(k < 2 ? a : c));
    m.scaleLong[ch][21] = m.scaleLong[ch][22] = 0;
}
void scalesTwo(Mp3& m, Reader& b, Part& p, int ch, bool aim) { // MPEG 2; aim: they are directions
    static const uint8_t COUNT[6][3][4] = {
        {{6, 5, 5, 5}, {9, 9, 9, 9}, {6, 9, 9, 9}}, {{6, 5, 7, 3}, {9, 9, 12, 6}, {6, 9, 12, 6}}, {{11, 10, 0, 0}, {18, 18, 0, 0}, {15, 18, 0, 0}},
        {{7, 7, 7, 0}, {12, 12, 12, 0}, {6, 15, 12, 0}}, {{6, 6, 6, 3}, {12, 9, 9, 6}, {6, 12, 9, 6}}, {{8, 8, 5, 0}, {15, 12, 9, 0}, {6, 18, 9, 0}}};
    int s = p.pack, k, l[4] = {0, 0, 0, 0};
    if (!aim) {
        if (s < 400) { k = 0; l[0] = (s >> 4) / 5; l[1] = (s >> 4) % 5; l[2] = s >> 2 & 3; l[3] = s & 3; }
        else if (s < 500) { k = 1; s -= 400; l[0] = (s >> 2) / 5; l[1] = (s >> 2) % 5; l[2] = s & 3; }
        else { k = 2; s -= 500; l[0] = s / 3; l[1] = s % 3; p.pre = true; }
    } else {
        s >>= 1;
        if (s < 180) { k = 3; l[0] = s / 36; l[1] = s % 36 / 6; l[2] = s % 6; }
        else if (s < 244) { k = 4; s -= 180; l[0] = s >> 4 & 3; l[1] = s >> 2 & 3; l[2] = s & 3; }
        else { k = 5; s -= 244; l[0] = s / 3; l[1] = s % 3; }
    }
    memset(m.scaleLong[ch], 0, sizeof(m.scaleLong[ch]));
    memset(m.scaleShort[ch], 0, sizeof(m.scaleShort[ch]));
    memset(m.wrong[ch], 0, sizeof(m.wrong[ch]));
    const int longs = p.kind != 2 ? 21 : p.mixed ? 6 : 0;
    int at = 0;
    for (int part = 0; part < 4; part++) for (int i = 0; i < COUNT[k][p.kind != 2 ? 0 : p.mixed ? 2 : 1][part]; i++, at++) {
        const uint32_t v = b.get(l[part]);
        const bool bad = aim && l[part] && v == (1u << l[part]) - 1;
        if (at < longs) { m.scaleLong[ch][at] = static_cast<uint8_t>(v); m.wrong[ch][at] = bad; }
        else if (p.kind == 2) { const int q = at - longs + (p.mixed ? 9 : 0); if (q < 39) { m.scaleShort[ch][q / 3][q % 3] = static_cast<uint8_t>(v); if (q < 16 * 3) m.wrong[ch][q] = p.mixed ? false : bad; } }
    }
}
void linesOf(Mp3& m, Reader& b, Part& p, int ch, const uint16_t* bands, size_t end) { // the numbers, already with their scale
    static const uint8_t TREE[32] = {0, 0, 1, 2, 0, 3, 4, 5, 6, 7, 8, 9, 10, 11, 0, 12, 13, 13, 13, 13, 13, 13, 13, 13, 14, 14, 14, 14, 14, 14, 14, 14};
    static const uint8_t PRE[22] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 3, 3, 3, 2, 0};
    F* x = m.x[ch];
    memset(x, 0, sizeof(m.x[ch]));
    auto walk = [&](int tree) { int at = m.top[tree]; while (at >= 0) at = m.node[at + static_cast<int>(b.bit())]; return -1 - at; };
    const int big = p.big * 2 > 576 ? 576 : p.big * 2;
    int i = 0;
    p.last = 0;
    for (; i < big && b.at < end; i += 2) {
        const int r = i < p.first ? 0 : i < p.second ? 1 : 2, t = p.table[r];
        if (!t || t == 4 || t == 14) { if (t) return; continue; }
        const int v = walk(TREE[t]);
        int q[2] = {v >> 4, v & 15};
        for (int k = 0; k < 2; k++) if (q[k]) {
            if (q[k] == 15 && LIN[t]) q[k] += static_cast<int>(b.get(LIN[t]));
            x[i + k] = b.bit() ? -m.power[q[k]] : m.power[q[k]];
            p.last = i + k + 1;
        }
    }
    if (b.at > end) { memset(x, 0, sizeof(m.x[ch])); p.last = 0; return; }
    for (i = big; i + 4 <= 576 && b.at < end; i += 4) {
        const int v = p.quad ? 15 - static_cast<int>(b.get(4)) : walk(15);
        F q[4] = {0, 0, 0, 0};
        for (int k = 0; k < 4; k++) if (v >> (3 - k) & 1) q[k] = b.bit() ? -1 : 1;
        if (b.at > end) break; // that was filling, not music
        for (int k = 0; k < 4; k++) if (q[k] != 0) { x[i + k] = q[k]; p.last = i + k + 1; }
    }
    // The scale of each band.
    const int step = p.coarse ? 4 : 2, gain = p.gain - 210;
    int line = 0;
    if (p.kind != 2 || p.mixed) for (int s = 0; s < 22 && (p.kind != 2 || bands[s] < 36); s++) {
        const F by = quarter(gain - step * (m.scaleLong[ch][s] + (p.pre ? PRE[s] : 0)));
        for (; line < bands[s + 1]; line++) x[line] *= by;
    }
    if (p.kind == 2) {
        const uint16_t* w = bands + 23;
        for (int s = 0; s < 13; s++) {
            if (w[s] * 3 < line) continue;
            const int n = w[s + 1] - w[s];
            for (int k = 0; k < 3; k++) {
                const F by = quarter(gain - 8 * p.sub[k] - step * m.scaleShort[ch][s][k]);
                for (int f = 0; f < n; f++) m.swap[f * 3 + k] = x[w[s] * 3 + k * n + f] * by; // the three blocks side by side
            }
            memcpy(x + w[s] * 3, m.swap, static_cast<size_t>(n) * 3 * sizeof(F));
        }
        if (p.last) { p.last = (p.last + 2) / 3 * 3; for (int s = 0; s < 13; s++) if (w[s] * 3 < p.last && p.last <= w[s + 1] * 3) { p.last = w[s + 1] * 3; break; } }
    }
}
void stereo(Mp3& m, const Head& h, const Part* p, const uint16_t* bands) {
    const bool sides = h.mode & 2, aims = h.mode & 1; // mode: two bits kind, two bits of joint stereo
    F *l = m.x[0], *r = m.x[1];
    static const F HALF = 0.70710678f;
    auto both = [&](int from, int to, int step) { for (int i = from; i < to; i += step) { const F a = l[i], b = r[i]; l[i] = (a + b) * HALF; r[i] = (a - b) * HALF; } };
    auto aim = [&](int from, int to, int step, int at, bool bad) {
        if (bad) { if (sides) both(from, to, step); return; }
        F a, b;
        if (h.one) { const double t = PI / 12 * at, s = sine(t), c = cosine(t); a = static_cast<F>(s / (s + c)); b = static_cast<F>(c / (s + c)); }
        else { const F q = quarter(-(p[1].pack & 1 ? 2 : 1) * ((at + 1) / 2)); a = at & 1 ? q : 1; b = at & 1 ? 1 : q; }
        for (int i = from; i < to; i += step) { const F v = l[i]; l[i] = v * a; r[i] = v * b; }
    };
    if (!aims) { if (sides) both(0, 576, 1); return; }
    const bool shorts = p[1].kind == 2;
    int from = 0;
    if (!shorts || p[1].mixed) {
        int s = 0, bound = p[1].last;
        const int top = shorts ? 36 : 576;
        if (bound > top) bound = top;
        while (s < 22 && bands[s] < bound) s++;
        if (sides) both(0, bands[s] < top ? bands[s] : top, 1);
        for (; s < 22 && bands[s] < top; s++) { const int q = s == 21 ? 20 : s, at = m.scaleLong[1][q]; aim(bands[s], bands[s + 1], 1, at, h.one ? at == 7 : m.wrong[1][q]); }
        from = top;
    }
    if (shorts) {
        const uint16_t* w = bands + 23;
        for (int k = 0; k < 3; k++) {
            int s = 13;
            while (s > 0) { bool any = false; for (int i = w[s - 1] * 3 + k; i < w[s] * 3; i += 3) any |= r[i] != 0; if (any || w[s - 1] * 3 < from) break; s--; }
            if (sides) both(from + k, w[s] * 3, 3);
            for (; s < 13; s++) { const int q = s == 12 ? 11 : s, at = m.scaleShort[1][q][k]; if (w[s] * 3 >= from) aim(w[s] * 3 + k, w[s + 1] * 3, 3, at, h.one ? at == 7 : m.wrong[1][q * 3 + k]); }
        }
    }
}
void sound(Mp3& m, const Part& p, int ch, int16_t* out) { // lines to moments
    F* x = m.x[ch];
    const int folds = p.kind != 2 ? 31 : p.mixed ? 1 : 0;
    for (int s = 1; s <= folds; s++) for (int i = 0; i < 8; i++) { F &a = x[s * 18 - 1 - i], &b = x[s * 18 + i]; const F u = a * m.cs[i] - b * m.ca[i], v = b * m.cs[i] + a * m.ca[i]; a = u; b = v; }
    F time[18][32];
    for (int s = 0; s < 32; s++) {
        const F* q = x + s * 18;
        const int kind = p.mixed && s < 2 ? 0 : p.kind;
        F y[36];
        memset(y, 0, sizeof(y));
        bool any = false;
        for (int i = 0; i < 18; i++) any |= q[i] != 0;
        if (any && kind == 2) { for (int w = 0; w < 3; w++) for (int i = 0; i < 12; i++) { F v = 0; for (int k = 0; k < 6; k++) v += q[k * 3 + w] * m.cos12[i][k]; y[6 + w * 6 + i] += v * m.win[2][i]; } }
        else if (any) for (int i = 0; i < 36; i++) { if (m.win[kind][i] == 0) continue; F v = 0; for (int k = 0; k < 18; k++) v += q[k] * m.cos36[i][k]; y[i] = v * m.win[kind][i]; }
        F* rest = m.rest[ch] + s * 18;
        for (int i = 0; i < 18; i++) { const F v = y[i] + rest[i]; time[i][s] = s & i & 1 ? -v : v; rest[i] = y[i + 18]; }
    }
    int at = m.vAt;
    F* v = m.v[ch];
    for (int t = 0; t < 18; t++) {
        at = (at - 64) & 1023;
        for (int i = 0; i < 64; i++) { F a = 0; for (int k = 0; k < 32; k++) a += m.cosSyn[i][k] * time[t][k]; v[at + i] = a; }
        for (int j = 0; j < 32; j++) {
            F a = 0;
            for (int i = 0; i < 8; i++) a += v[(at + i * 128 + j) & 1023] * m.window[i * 64 + j] + v[(at + i * 128 + 96 + j) & 1023] * m.window[i * 64 + 32 + j];
            const int o = a > 32767 ? 32767 : a < -32768 ? -32768 : static_cast<int>(a < 0 ? a - 0.5f : a + 0.5f);
            out[(t * 32 + j) * 2 + ch] = static_cast<int16_t>(o < -32768 ? -32768 : o);
        }
    }
}
int mp3Decode(Mp3& m, const uint8_t* d, size_t n) {
    Head h;
    if (n < 40 || !headOf(d, &h) || h.size > n) return -1;
    Reader b = {d, h.size, static_cast<size_t>(h.check ? 48 : 32)};
    const int parts = h.one ? 2 : 1;
    const size_t back = b.get(h.one ? 9 : 8);
    b.get(h.one ? (h.channels == 1 ? 5 : 3) : h.channels == 1 ? 1 : 2);
    int again[2] = {0, 0};
    if (h.one) for (int c = 0; c < h.channels; c++) again[c] = static_cast<int>(b.get(4));
    Part part[2][2] = {};
    const uint16_t* bands = BANDS[h.table];
    for (int g = 0; g < parts; g++) for (int c = 0; c < h.channels; c++) {
        Part& p = part[g][c];
        p.bits = static_cast<int>(b.get(12)); p.big = static_cast<int>(b.get(9)); p.gain = static_cast<int>(b.get(8)); p.pack = static_cast<int>(b.get(h.one ? 4 : 9));
        if (b.bit()) {
            p.kind = static_cast<int>(b.get(2)); p.mixed = b.bit() && p.kind == 2;
            p.table[0] = static_cast<int>(b.get(5)); p.table[1] = static_cast<int>(b.get(5));
            for (int& s : p.sub) s = static_cast<int>(b.get(3));
            p.first = p.kind == 2 ? bands[23 + 3] * 3 : bands[8];
            p.second = 576;
        } else {
            for (int& t : p.table) t = static_cast<int>(b.get(5));
            const int r = static_cast<int>(b.get(4)), q = static_cast<int>(b.get(3));
            p.first = bands[r + 1 > 22 ? 22 : r + 1]; p.second = bands[r + q + 2 > 22 ? 22 : r + q + 2];
        }
        if (h.one) p.pre = b.bit();
        p.coarse = b.bit(); p.quad = static_cast<int>(b.bit());
    }
    const size_t head = b.at / 8, body = h.size > head ? h.size - head : 0;
    const bool good = back <= m.kept && head <= h.size;
    // The music of this frame may begin in what the ones before it left.
    const size_t use = good ? back : m.kept > 511 ? 511 : m.kept;
    memmove(m.main, m.main + m.kept - use, use);
    memcpy(m.main + use, d + head, body);
    m.kept = use + body;
    if (!good) { memset(m.out, 0, sizeof(m.out)); memset(m.rest, 0, sizeof(m.rest)); return h.moments; }
    Reader r = {m.main, m.kept, 0};
    for (int g = 0; g < parts; g++) {
        for (int c = 0; c < h.channels; c++) {
            Part& p = part[g][c];
            const size_t end = r.at + static_cast<size_t>(p.bits);
            if (end > m.kept * 8) { memset(m.x[c], 0, sizeof(m.x[c])); p.last = 0; r.at = m.kept * 8; continue; }
            if (h.one) scalesOne(m, r, p, c, g ? again[c] : 0); else scalesTwo(m, r, p, c, c == 1 && h.mode >> 2 == 1 && (h.mode & 1));
            linesOf(m, r, p, c, bands, end);
            r.at = end;
        }
        if (h.mode >> 2 == 1) stereo(m, h, part[g], bands);
        for (int c = 0; c < h.channels; c++) sound(m, part[g][c], c, m.out + g * 576 * 2);
        m.vAt = (m.vAt - 18 * 64) & 1023;
    }
    if (h.channels == 1) for (int i = 0; i < h.moments; i++) m.out[i * 2 + 1] = m.out[i * 2];
    return h.moments;
}

// ---------------------------------------------------------------------------
// FLAC
// ---------------------------------------------------------------------------
struct FlacHead { int block, rate, channels, side, bits; uint64_t number; bool counted; size_t size; }; // side: 1 left and difference, 2 difference and right, 3 middle; counted: number counts blocks
bool flacHead(const uint8_t* d, size_t n, FlacHead* h) { // needs 16 bytes, or the end of the file
    if (n < 6 || d[0] != 0xFF || (d[1] & 0xFE) != 0xF8 || (d[3] & 1)) return false;
    static const int RATES[12] = {0, 88200, 176400, 192000, 8000, 16000, 22050, 24000, 32000, 44100, 48000, 96000};
    static const int BITS[8] = {0, 8, 12, -1, 16, 20, 24, 32};
    const int b = d[2] >> 4, r = d[2] & 15, c = d[3] >> 4;
    h->bits = BITS[d[3] >> 1 & 7];
    if (!b || r == 15 || c > 10 || h->bits < 0) return false;
    h->channels = c < 8 ? c + 1 : 2;
    h->side = c < 8 ? 0 : c - 7;
    h->counted = !(d[1] & 1);
    size_t at = 4;
    int more = 0;
    uint64_t v = d[at++];
    if (v & 0x80) { while (more < 7 && (v & (0x40u >> more))) more++; if (!more || more > 6) return false; v &= (0x3Fu >> more); }
    if (at + static_cast<size_t>(more) + 5 > n) return false;
    while (more--) { if ((d[at] & 0xC0) != 0x80) return false; v = v << 6 | (d[at++] & 63); }
    h->number = v;
    h->block = b == 1 ? 192 : b < 6 ? 576 << (b - 2) : b >= 8 ? 256 << (b - 8) : 0;
    if (b == 6) h->block = d[at++] + 1;
    if (b == 7) { h->block = (d[at] << 8 | d[at + 1]) + 1; at += 2; }
    h->rate = r < 12 ? RATES[r] : 0;
    if (r == 12) h->rate = d[at++] * 1000;
    if (r > 12) { h->rate = (d[at] << 8 | d[at + 1]) * (r == 14 ? 10 : 1); at += 2; }
    if (at >= n) return false;
    uint32_t crc = 0;
    for (size_t i = 0; i < at; i++) { crc ^= d[i]; for (int k = 0; k < 8; k++) crc = crc & 0x80 ? (crc << 1 ^ 7) & 255 : crc << 1; }
    h->size = at + 1;
    return crc == d[at];
}
struct Flac { int rate, bits, channels, most; int32_t* x[8]; int16_t* out; };
void flacClose(Flac* f) { if (!f) return; for (int32_t* x : f->x) kfree(x); kfree(f->out); kfree(f); }
Flac* flacOpen(const uint8_t* c, size_t n) { // the STREAMINFO of the file
    if (n < 18) return nullptr;
    Flac* f = static_cast<Flac*>(kmallocAny(sizeof(Flac)));
    if (!f) return nullptr;
    *f = {static_cast<int>(static_cast<uint32_t>(c[10]) << 12 | static_cast<uint32_t>(c[11]) << 4 | c[12] >> 4), ((c[12] & 1) << 4 | c[13] >> 4) + 1, (c[12] >> 1 & 7) + 1, c[2] << 8 | c[3], {}, nullptr};
    bool good = f->rate >= 1000 && f->bits <= 24 && f->most >= 16 && f->most <= 16384;
    for (int i = 0; i < f->channels && good; i++) good = (f->x[i] = static_cast<int32_t*>(kmallocAny(static_cast<size_t>(f->most) * 4)));
    good = good && (f->out = static_cast<int16_t*>(kmallocAny(static_cast<size_t>(f->most) * 4)));
    if (!good) { flacClose(f); return nullptr; }
    return f;
}
bool flacRest(Reader& b, int32_t* x, int n, int order) { // what the guess was off by
    const int kind = static_cast<int>(b.get(2));
    if (kind > 1) return false;
    const int wide = kind ? 5 : 4, parts = static_cast<int>(b.get(4));
    if (n >> parts << parts != n || n >> parts < order) return false;
    int at = order;
    for (int p = 0; p < 1 << parts; p++) {
        const int k = static_cast<int>(b.get(wide)), end = (p + 1) * (n >> parts);
        if (k == (1 << wide) - 1) { const int raw = static_cast<int>(b.get(5)); for (; at < end; at++) x[at] = b.sign(raw); continue; }
        for (; at < end; at++) {
            uint32_t q = 0;
            while (!b.bit()) if (++q > 1u << 24 || b.over()) return false;
            const uint32_t v = q << k | b.get(k);
            x[at] = static_cast<int32_t>(v >> 1) ^ -static_cast<int32_t>(v & 1);
        }
        if (b.over()) return false;
    }
    return true;
}
bool flacChannel(Reader& b, int32_t* x, int n, int bits) {
    if (b.bit()) return false;
    const int kind = static_cast<int>(b.get(6));
    int wasted = 0;
    if (b.bit()) { wasted = 1; while (!b.bit()) if (++wasted >= bits) return false; }
    bits -= wasted;
    if (kind == 0) { const int32_t v = b.sign(bits); for (int i = 0; i < n; i++) x[i] = v; }
    else if (kind == 1) for (int i = 0; i < n; i++) x[i] = b.sign(bits);
    else if (kind >= 8 && kind <= 12) {
        const int order = kind - 8;
        if (order > n) return false;
        for (int i = 0; i < order; i++) x[i] = b.sign(bits);
        if (!flacRest(b, x, n, order)) return false;
        uint32_t* u = reinterpret_cast<uint32_t*>(x); // may run over in damaged files
        for (int i = order; i < n; i++) u[i] += order == 0 ? 0 : order == 1 ? u[i - 1] : order == 2 ? 2 * u[i - 1] - u[i - 2] : order == 3 ? 3 * (u[i - 1] - u[i - 2]) + u[i - 3] : 4 * (u[i - 1] + u[i - 3]) - 6 * u[i - 2] - u[i - 4];
    } else if (kind >= 32) {
        const int order = kind - 31;
        if (order > n) return false;
        for (int i = 0; i < order; i++) x[i] = b.sign(bits);
        const int fine = static_cast<int>(b.get(4)) + 1, shift = b.sign(5);
        if (fine == 16 || shift < 0) return false;
        int32_t by[32];
        for (int i = 0; i < order; i++) by[i] = b.sign(fine);
        if (!flacRest(b, x, n, order)) return false;
        for (int i = order; i < n; i++) { int64_t v = 0; for (int k = 0; k < order; k++) v += static_cast<int64_t>(by[k]) * x[i - 1 - k]; x[i] = static_cast<int32_t>(static_cast<uint32_t>(x[i]) + static_cast<uint32_t>(v >> shift)); }
    } else return false;
    if (wasted) for (int i = 0; i < n; i++) x[i] = static_cast<int32_t>(static_cast<uint32_t>(x[i]) << wasted);
    return !b.over();
}
int16_t narrow(int64_t v) { return static_cast<int16_t>(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }
int flacDecode(Flac& f, const uint8_t* d, size_t n) {
    FlacHead h;
    if (!flacHead(d, n, &h) || h.block > f.most || h.channels != f.channels) return -1;
    const int bits = h.bits ? h.bits : f.bits;
    if (bits > 24) return -1;
    Reader b = {d + h.size, n - h.size, 0};
    for (int c = 0; c < h.channels; c++) if (!flacChannel(b, f.x[c], h.block, bits + ((h.side == 1 && c == 1) || (h.side == 2 && c == 0) || (h.side == 3 && c == 1)))) return -1;
    int32_t *l = f.x[0], *r = h.channels > 1 ? f.x[1] : f.x[0];
    const int32_t* mid = h.channels == 3 || h.channels > 4 ? f.x[2] : nullptr;
    for (int i = 0; i < h.block; i++) {
        int64_t a = l[i], c = r[i];
        if (h.side == 1) c = a - c;
        else if (h.side == 2) a = a + c;
        else if (h.side == 3) { const int64_t s = c, m = a * 2 | (s & 1); a = (m + s) >> 1; c = (m - s) >> 1; }
        if (mid) { a = (a * 5 + static_cast<int64_t>(mid[i]) * 3) >> 3; c = (c * 5 + static_cast<int64_t>(mid[i]) * 3) >> 3; } // voices are in the middle
        if (bits > 16) { a >>= bits - 16; c >>= bits - 16; } else { a *= 1 << (16 - bits); c *= 1 << (16 - bits); }
        f.out[2 * i] = narrow(a); f.out[2 * i + 1] = narrow(c);
    }
    return h.block;
}

// ---------------------------------------------------------------------------
// WAV: what is in it is ready
// ---------------------------------------------------------------------------
const int WAVE_PIECE = 2048;
struct Wave { int rate, channels, bits; bool real; int16_t out[WAVE_PIECE * 2]; };
uint32_t le(const uint8_t* d, int n) { uint32_t v = 0; for (int i = n - 1; i >= 0; i--) v = v << 8 | d[i]; return v; }
uint32_t be(const uint8_t* d, int n = 4) { uint32_t v = 0; for (int i = 0; i < n; i++) v = v << 8 | d[i]; return v; }
bool waveKind(const uint8_t* c, int* channels, int* rate, int* bits, bool* real) { // of the "fmt " part
    uint32_t kind = le(c, 2);
    if (kind == 0xFFFE) kind = le(c + 24, 2);
    *channels = static_cast<int>(le(c + 2, 2)); *rate = static_cast<int>(le(c + 4, 4)); *bits = static_cast<int>(le(c + 14, 2)); *real = kind == 3;
    return (kind == 1 || (kind == 3 && *bits == 32)) && *channels > 0 && *channels < 9 && *rate >= 1000 && *rate <= 384000 && (*bits == 8 || *bits == 16 || *bits == 24 || *bits == 32);
}
int waveDecode(Wave& w, const uint8_t* d, size_t n) {
    const size_t one = static_cast<size_t>(w.channels * w.bits / 8);
    const int count = n / one > WAVE_PIECE ? WAVE_PIECE : static_cast<int>(n / one);
    for (int i = 0; i < count; i++) for (int q = 0; q < 2; q++) {
        const uint8_t* s = d + static_cast<size_t>(i) * one + (q && w.channels > 1 ? w.bits / 8 : 0);
        int16_t& o = w.out[2 * i + q];
        if (w.real) { union { uint32_t u; F f; } v = {le(s, 4)}; o = v.f >= 1 ? static_cast<int16_t>(32767) : v.f > -1 ? static_cast<int16_t>(v.f * 32767) : static_cast<int16_t>(-32768); }
        else o = w.bits == 8 ? static_cast<int16_t>((*s - 128) * 256) : static_cast<int16_t>(le(s + w.bits / 8 - 2, 2));
    }
    return count;
}
}

// ---------------------------------------------------------------------------
// All kinds alike
// ---------------------------------------------------------------------------
struct Tune { TuneKind kind; int rate, most; Aac* aac; Mp3* mp3; Flac* flac; Wave* wave; int16_t* out; };
void tuneClose(Tune* t) { if (!t) return; if (t->aac) aacClose(t->aac); kfree(t->mp3); flacClose(t->flac); kfree(t->wave); kfree(t->out); kfree(t); }
Tune* tuneOpen(TuneKind kind, const uint8_t* c, size_t n) {
    Tune* t = static_cast<Tune*>(kmallocAny(sizeof(Tune)));
    if (!t) return nullptr;
    *t = {kind, 0, 0, nullptr, nullptr, nullptr, nullptr, nullptr};
    if (kind == TUNE_AAC) { t->aac = aacOpen(c, n); if (t->aac && (t->out = static_cast<int16_t*>(kmallocAny(2048 * 2)))) { t->rate = aacRate(t->aac); t->most = 1024; } }
    else if (kind == TUNE_MP3) { Head h; if (n >= 4 && headOf(c, &h) && (t->mp3 = mp3Open())) { t->rate = h.rate; t->most = 1152; } }
    else if (kind == TUNE_FLAC) { if ((t->flac = flacOpen(c, n))) { t->rate = t->flac->rate; t->most = t->flac->most; } }
    else if (n >= 40 && (t->wave = static_cast<Wave*>(kmallocAny(sizeof(Wave))))) { Wave& w = *t->wave; if (waveKind(c, &w.channels, &w.rate, &w.bits, &w.real)) { t->rate = w.rate; t->most = WAVE_PIECE; } }
    if (!t->rate) { tuneClose(t); return nullptr; }
    return t;
}
int tuneRate(const Tune* t) { return t->rate; }
int tuneMost(const Tune* t) { return t->most; }
int tuneDecode(Tune* t, const uint8_t* d, size_t n, const int16_t** out) {
    switch (t->kind) {
        case TUNE_AAC: *out = t->out; return aacDecode(t->aac, d, n, t->out);
        case TUNE_MP3: *out = t->mp3->out; return mp3Decode(*t->mp3, d, n);
        case TUNE_FLAC: *out = t->flac->out; return flacDecode(*t->flac, d, n);
        default: *out = t->wave->out; return waveDecode(*t->wave, d, n);
    }
}
void tuneFlush(Tune* t) { if (t->aac) aacFlush(t->aac); if (t->mp3) mp3Flush(*t->mp3); }

// ---------------------------------------------------------------------------
// Files
// ---------------------------------------------------------------------------
static size_t tagEnd(const uint8_t* d, size_t n) { return n >= 10 && memcmp(d, "ID3", 3) == 0 ? 10 + (static_cast<size_t>(d[6] & 127) << 21 | static_cast<size_t>(d[7] & 127) << 14 | static_cast<size_t>(d[8] & 127) << 7 | (d[9] & 127)) + (d[5] & 16 ? 10 : 0) : 0; }
static bool adts(const uint8_t* d, uint32_t* size, int* rate = nullptr) {
    static const int RATES[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
    const int r = d[2] >> 2 & 15;
    if (d[0] != 0xFF || (d[1] & 0xF6) != 0xF0 || r > 12 || (d[6] & 3)) return false;
    *size = static_cast<uint32_t>((d[3] & 3) << 11 | d[4] << 3 | d[5] >> 5);
    if (rate) *rate = RATES[r];
    return *size > 7;
}
int tuneLook(TuneFile& f, const uint8_t* d, size_t n, bool all) {
    f = {};
    if (n < 16) return all ? 0 : -1;
    const size_t from = tagEnd(d, n);
    if (n < from + 16) return all ? 0 : -1;
    f.end = ~0ull;
    const uint8_t* s = d + from;
    if (memcmp(s, "fLaC", 4) == 0) {
        size_t at = from + 4;
        for (bool last = false; !last;) {
            if (n < at + 38) return all ? 0 : -1;
            last = d[at] & 0x80;
            const size_t size = be(d + at + 1, 3);
            if ((d[at] & 127) == 0 && size >= 34 && !f.rate) {
                const uint8_t* i = d + at + 4;
                memcpy(f.config, i, 34); f.configLen = 34;
                f.rate = static_cast<int>(be(i + 10, 3) >> 4);
                f.most = static_cast<int>(be(i + 2, 2));
                f.total = static_cast<int64_t>(i[13] & 15) << 32 | be(i + 14);
            }
            at += 4 + size;
        }
        f.kind = TUNE_FLAC; f.at = at;
        return f.known = f.rate > 0;
    }
    if (memcmp(s, "RIFF", 4) == 0 && memcmp(s + 8, "WAVE", 4) == 0) {
        int channels = 0, bits = 0;
        bool real;
        for (size_t at = from + 12;;) {
            if (at + 8 > n) return all ? 0 : -1;
            const uint32_t size = le(d + at + 4, 4);
            if (memcmp(d + at, "fmt ", 4) == 0) {
                if (size < 16) return 0;
                if (at + 8 + size > n) return all ? 0 : -1;
                memcpy(f.config, d + at + 8, size > 40 ? 40 : size); f.configLen = 40;
                if (!waveKind(f.config, &channels, &f.rate, &bits, &real)) return 0;
            } else if (memcmp(d + at, "data", 4) == 0) {
                if (!f.rate) return 0;
                f.kind = TUNE_WAVE; f.at = at + 8; f.most = channels * bits / 8;
                if (size && size < 0xFFFFFF00u) { f.end = f.at + size; f.total = size / static_cast<uint32_t>(f.most); }
                return f.known = true;
            }
            at += 8 + static_cast<size_t>(size) + (size & 1);
        }
    }
    // MP3 and plain AAC have no head: two frames in a row make one.
    for (size_t at = from; at < from + 65536; at++) {
        if (at + 16 > n) return all ? 0 : -1;
        if (d[at] != 0xFF) continue;
        Head h, k;
        uint32_t size, next;
        if (headOf(d + at, &h)) {
            if (at + h.size + 4 > n && !all) return -1;
            if (at + h.size + 4 <= n && (!headOf(d + at + h.size, &k) || k.rate != h.rate)) continue;
            if (at + h.size + 4 > n && at != from) continue;
            f.kind = TUNE_MP3; f.rate = h.rate; f.most = h.moments; f.at = at;
            memcpy(f.config, d + at, 4); f.configLen = 4;
            const size_t side = at + 4 + (h.one ? h.channels == 1 ? 17u : 32u : h.channels == 1 ? 9u : 17u);
            if (side + 150 <= n && at + h.size >= side + 8 && (memcmp(d + side, "Xing", 4) == 0 || memcmp(d + side, "Info", 4) == 0)) { // about the file: how many frames, and what the encoder added
                const uint32_t has = be(d + side + 4);
                size_t q = side + 8;
                if (has & 1) { f.total = static_cast<int64_t>(be(d + q)) * h.moments; q += 4; }
                if (has & 2) q += 4;
                if (has & 4) q += 100;
                if (has & 8) q += 4;
                if (q + 24 <= at + h.size && q + 24 <= n && d[q] >= ' ' && d[q] < 127) {
                    const int before = d[q + 21] << 4 | d[q + 22] >> 4, behind = (d[q + 22] & 15) << 8 | d[q + 23];
                    if (before || behind) { f.skip = before + 529; if (f.total > f.skip + behind) f.total -= before + behind; }
                }
                f.at = at + h.size;
            } else if (at + 60 <= n && memcmp(d + at + 36, "VBRI", 4) == 0) { f.total = static_cast<int64_t>(be(d + at + 50)) * h.moments; f.at = at + h.size; }
            return f.known = true;
        }
        if (adts(d + at, &size, &f.rate)) {
            if (at + size + 7 > n && !all) return -1;
            if (at + size + 7 <= n && !adts(d + at + size, &next)) continue;
            if (at + size + 7 > n && at != from) continue;
            f.kind = TUNE_AAC; f.most = 1024; f.at = at;
            const int r = d[at + 2] >> 2 & 15, c = (d[at + 2] & 1) << 2 | d[at + 3] >> 6;
            f.config[0] = static_cast<uint8_t>(2 << 3 | r >> 1); f.config[1] = static_cast<uint8_t>((r & 1) << 7 | c << 3); f.configLen = 2;
            return f.known = true;
        }
    }
    return 0;
}
bool tuneNext(TuneFile& f, const uint8_t* d, size_t n, bool all, TunePiece* out) {
    const size_t end = f.end < n ? static_cast<size_t>(f.end) : n;
    if (f.kind == TUNE_WAVE) {
        const size_t left = end > f.at ? end - f.at : 0, whole = static_cast<size_t>(WAVE_PIECE * f.most);
        size_t take = left < whole ? left / static_cast<size_t>(f.most) * static_cast<size_t>(f.most) : whole;
        if (!take || (take < whole && !all && end != f.end)) return false;
        *out = {f.at, static_cast<uint32_t>(take), static_cast<int>(take / static_cast<size_t>(f.most))};
        f.at += take;
        return true;
    }
    if (f.kind == TUNE_FLAC) {
        FlacHead h, k;
        for (; f.at + 16 <= end || (all && f.at + 6 <= end); f.at++) if (d[f.at] == 0xFF && flacHead(d + f.at, end - f.at, &h)) break;
        if (!(f.at + 6 <= end) || (f.at + 16 > end && !all)) return false;
        for (size_t at = f.at + h.size + 2;; at++) { // it ends where the next one begins, that has the right number
            if (at + 16 > end) { if (!all) return false; if (at + 6 > end) { at = end; } }
            if (at < end && (d[at] != 0xFF || !flacHead(d + at, end - at, &k) || k.counted != h.counted || k.number != h.number + (h.counted ? 1 : static_cast<uint64_t>(h.block)))) {
                if (at - f.at > 1u << 21) { f.at++; return false; } // no block is that large
                continue;
            }
            *out = {f.at, static_cast<uint32_t>(at - f.at), h.block};
            f.at = at;
            return true;
        }
    }
    for (; f.at + 8 <= end; f.at++) {
        if (d[f.at] != 0xFF) continue;
        if (f.kind == TUNE_MP3) {
            Head h;
            if (!headOf(d + f.at, &h) || h.rate != f.rate) continue;
            if (f.at + h.size > end) { if (!all) return false; continue; }
            *out = {f.at, h.size, h.moments};
            f.at += h.size;
            return true;
        }
        uint32_t size;
        if (!adts(d + f.at, &size)) continue;
        if (f.at + size > end) { if (!all) return false; continue; }
        const uint32_t head = d[f.at + 1] & 1 ? 7 : 9;
        if (size <= head) continue;
        *out = {f.at + head, size - head, 1024};
        f.at += size;
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Names
// ---------------------------------------------------------------------------
static void letters(char* out, const uint8_t* d, size_t n, int code) { // 0 Latin-1, 1 UTF-16 with a mark, 2 UTF-16 big, 3 UTF-8
    size_t o = 0;
    auto put = [&](uint32_t c) {
        if (c < ' ') return;
        const size_t k = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
        if (o + k > 127) return;
        if (k == 1) out[o++] = static_cast<char>(c);
        else { out[o++] = static_cast<char>((0xF00 >> k & 0xFF) | c >> (6 * (k - 1))); for (size_t i = k - 1; i-- > 0;) out[o++] = static_cast<char>(0x80 | (c >> (6 * i) & 63)); }
    };
    if (code == 3) { for (size_t i = 0; i < n && d[i] && o < 127; i++) if (d[i] >= ' ') out[o++] = static_cast<char>(d[i]); while (o && o == 127 && (out[o - 1] & 0xC0) == 0x80) o--; }
    else if (code == 0) for (size_t i = 0; i < n && d[i]; i++) put(d[i]);
    else {
        bool little = false;
        size_t i = 0;
        if (code == 1 && n >= 2) { little = d[0] == 0xFF; i = 2; }
        for (; i + 1 < n; i += 2) {
            uint32_t c = little ? le(d + i, 2) : be(d + i, 2);
            if (!c) break;
            if (c >= 0xD800 && c < 0xDC00 && i + 3 < n) { const uint32_t k = little ? le(d + i + 2, 2) : be(d + i + 2, 2); c = 0x10000 + ((c & 0x3FF) << 10 | (k & 0x3FF)); i += 2; }
            put(c);
        }
    }
    out[o] = '\0';
}
static bool box(const uint8_t* d, size_t& at, size_t end, const char* name, size_t* from, size_t* to) { // of MP4: the next one of this name
    while (at + 8 <= end) {
        size_t size = be(d + at), head = 8;
        if (size == 1 && at + 16 <= end) { if (be(d + at + 8)) return false; size = be(d + at + 12); head = 16; }
        if (!size) size = end - at;
        if (size < head || size > end - at) return false;
        const size_t here = at;
        at += size;
        if (!name || memcmp(d + here + 4, name, 4) == 0) { *from = here + head; *to = here + size; return true; }
    }
    return false;
}
void tuneTags(const uint8_t* d, size_t n, TuneTags* t) {
    memset(static_cast<void*>(t), 0, sizeof(*t));
    if (n < 64) return;
    size_t from = tagEnd(d, n);
    if (from > n) from = n;
    if (from && d[3] >= 2 && d[3] <= 4 && !(d[5] & 0x80)) { // ID3
        const int v = d[3];
        const size_t head = v == 2 ? 6 : 10;
        size_t at = 10;
        if (d[5] & 0x40) at += v == 4 ? (static_cast<size_t>(d[10] & 127) << 21 | static_cast<size_t>(d[11] & 127) << 14 | static_cast<size_t>(d[12] & 127) << 7 | (d[13] & 127)) : 4 + be(d + 10);
        while (at < from && from - at > head && d[at]) {
            const uint8_t* s = d + at;
            const size_t size = v == 2 ? be(s + 3, 3) : v == 3 ? be(s + 4) : static_cast<size_t>(s[4] & 127) << 21 | static_cast<size_t>(s[5] & 127) << 14 | static_cast<size_t>(s[6] & 127) << 7 | (s[7] & 127);
            if (size > from - at - head) break;
            const uint8_t* b = s + head;
            auto is = [&](const char* two, const char* four) { return v == 2 ? memcmp(s, two, 3) == 0 : memcmp(s, four, 4) == 0; };
            const bool plain = v == 2 || !(s[9] & (v == 3 ? 0xC0 : 0x0E));
            if (size > 1 && plain) {
                if (is("TT2", "TIT2")) letters(t->title, b + 1, size - 1, b[0]);
                else if (is("TP1", "TPE1")) letters(t->artist, b + 1, size - 1, b[0]);
                else if (is("TAL", "TALB")) letters(t->album, b + 1, size - 1, b[0]);
                else if (is("PIC", "APIC") && !t->coverLen) {
                    size_t i = 1;
                    if (v == 2) i = 4; else { while (i < size && b[i]) i++; i++; }
                    i++; // what it shows
                    if (b[0] == 1 || b[0] == 2) { while (i + 1 < size && (b[i] || b[i + 1])) i += 2; i += 2; } else { while (i < size && b[i]) i++; i++; }
                    if (i < size) { t->cover = at + head + i; t->coverLen = size - i; }
                }
            }
            at += head + size;
        }
    }
    if (from + 8 < n && memcmp(d + from, "fLaC", 4) == 0) {
        for (size_t at = from + 4; at + 4 <= n;) {
            const int kind = d[at] & 127;
            const bool last = d[at] & 0x80;
            const size_t size = be(d + at + 1, 3), end = at + 4 + size;
            if (end > n) break;
            size_t p = at + 4;
            if (kind == 4 && size >= 8) {
                size_t k = le(d + p, 4);
                if (k <= size - 8) {
                    p += 4 + k;
                    uint32_t count = le(d + p, 4);
                    for (p += 4; count-- && p + 4 <= end;) {
                        k = le(d + p, 4);
                        p += 4;
                        if (k > end - p) break;
                        auto word = [&](const char* name, char* out) { const size_t m = strlen(name); if (k <= m || out[0]) return; for (size_t i = 0; i < m; i++) if (lowerChar(static_cast<char>(d[p + i])) != name[i]) return; letters(out, d + p + m, k - m, 3); };
                        word("title=", t->title); word("artist=", t->artist); word("album=", t->album);
                        p += k;
                    }
                }
            } else if (kind == 6 && size >= 32 && !t->coverLen) {
                p += 4;
                size_t k = be(d + p);
                if (k < size - 32) { p += 4 + k; k = be(d + p); if (k < end - p && end - p - k > 24) { p += 4 + k + 16; k = be(d + p); p += 4; if (p < end && k <= end - p) { t->cover = p; t->coverLen = k; } } }
            }
            if (last) break;
            at = end;
        }
    }
    if (memcmp(d + 4, "ftyp", 4) == 0) {
        size_t at = 0, a, b;
        const char* const WAY[4] = {"moov", "udta", "meta", "ilst"};
        size_t end = n;
        for (int i = 0; i < 4; i++) { if (!box(d, at, end, WAY[i], &a, &b)) return; at = a + (i == 2 ? 4 : 0); end = b; }
        size_t e, g;
        while (box(d, at, end, nullptr, &a, &b)) {
            size_t in = a;
            if (!box(d, in, b, "data", &e, &g) || g - e <= 8) continue;
            const uint8_t* name = d + a - 4;
            if (memcmp(name, "\251nam", 4) == 0) letters(t->title, d + e + 8, g - e - 8, 3);
            else if (memcmp(name, "\251ART", 4) == 0) letters(t->artist, d + e + 8, g - e - 8, 3);
            else if (memcmp(name, "\251alb", 4) == 0) letters(t->album, d + e + 8, g - e - 8, 3);
            else if (memcmp(name, "covr", 4) == 0) { t->cover = e + 8; t->coverLen = g - e - 8; }
        }
    }
}
