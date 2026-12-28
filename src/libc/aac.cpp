// AAC sound (Low Complexity; of the newer kinds the part that is Low Complexity).
#include <heap.hpp>
#include <media.hpp>
#include <string.hpp>
#include "aac_tables.inc"

typedef float F;
static double sine(double v) { asm("fsin" : "+t"(v)); return v; }
static double cosine(double v) { asm("fcos" : "+t"(v)); return v; }
static double root(double v) { return __builtin_sqrt(v); }
static const double PI = 3.14159265358979323846;

namespace { // other files have one of the same name
struct Reader {
    const uint8_t* d;
    size_t n, at;
    uint32_t get(int k) { uint32_t v = 0; while (k--) { v = v << 1 | (at < n * 8 ? d[at >> 3] >> (7 - (at & 7)) & 1u : 0u); at++; } return v; }
    bool over() const { return at > n * 8; }
};
}
namespace { // other files have one of the same name
struct Tns { int from, to, order; bool back; F a[21]; };
}
struct Stream {                 // one channel of an element
    int kind, shape, bands, groups, length[8]; // kind: 0 long, 1 start, 2 short, 3 stop
    const uint16_t* longAt;
    const uint8_t* shortAt;
    int swb, gain;
    uint8_t book[128];
    int16_t scale[128];
    int tnsCount[8];
    Tns tns[8][3];
    int pulses, pulseBand, pulseAt[4], pulseBy[4];
    F x[1024];
};
struct Voice { F rest[1024]; int shape; };
struct Aac {
    int rate, channels, layout, table;
    int16_t trees[12][2][300];  // the next node, or -1 - what it means
    F power[8192], fine[4];     // n^(4/3); 2^(n/4)
    F window[2][1024], little[2][128];
    F turnC[2][512], turnS[2][512], fftC[256], fftS[256];
    Stream s[2];
    Voice voice[8];
    uint8_t same[128];          // bands where left and right were added
    int sameKind;
    uint32_t seed;
    F out[8][1024], work[2048], half[2048];
};

static double bessel(double x) { double s = 1, t = 1; for (int k = 1; k < 60; k++) { t *= x / 2 / k; s += t * t; } return s; }
static void kaiser(F* w, int n, double alpha) {
    double sum = 0, all = 0;
    for (int i = 0; i <= n; i++) { double r = 2.0 * i / n - 1; all += bessel(PI * alpha * root(1 - r * r)); }
    for (int i = 0; i < n; i++) { double r = 2.0 * i / n - 1; sum += bessel(PI * alpha * root(1 - r * r)); w[i] = static_cast<F>(root(sum / all)); }
}
Aac* aacOpen(const uint8_t* c, size_t n) {
    static const int RATES[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
    Reader b = {c, n, 0};
    auto kindOf = [&]() { int k = static_cast<int>(b.get(5)); return k == 31 ? 32 + static_cast<int>(b.get(6)) : k; };
    auto rateOf = [&]() { uint32_t i = b.get(4); return i == 15 ? static_cast<int>(b.get(24)) : i < 13 ? RATES[i] : 0; };
    int kind = kindOf(), rate = rateOf(), layout = static_cast<int>(b.get(4));
    if (kind == 5 || kind == 29) { rateOf(); kind = kindOf(); }
    if (kind != 2 || b.get(1) || b.over() || rate < 7000 || rate > 96000 || layout < 1 || layout > 7) return nullptr;
    Aac* a = static_cast<Aac*>(kmallocAny(sizeof(Aac)));
    if (!a) return nullptr;
    memset(static_cast<void*>(a), 0, sizeof(*a));
    static const int LIMITS[12] = {92017, 75132, 55426, 46009, 37566, 27713, 23004, 18783, 13856, 11502, 9391, 0};
    for (a->table = 0; rate < LIMITS[a->table]; a->table++) {}
    a->rate = rate; a->layout = layout; a->channels = layout; a->seed = 1;
    static const uint16_t SIZES[12] = {121, 81, 81, 81, 81, 81, 81, 64, 64, 169, 169, 289};
    for (int k = 0, at = 0; k < 12; at += SIZES[k++]) {
        int nodes = 1;
        for (int i = 0; i < SIZES[k]; i++) for (int bit = CODE_LEN[at + i] - 1, node = 0; bit >= 0; bit--) {
            int16_t& next = a->trees[k][CODE_BITS[at + i] >> bit & 1][node];
            if (!bit) next = static_cast<int16_t>(-1 - i);
            else { if (!next) next = static_cast<int16_t>(nodes++); node = next; }
        }
    }
    for (int i = 0; i < 8192; i++) { double x = i, r = i ? root(root(x)) : 0; if (i) for (int k = 0; k < 30; k++) r = (2 * r + x / (r * r)) / 3; a->power[i] = static_cast<F>(x * r); }
    double q = root(root(2.0));
    a->fine[0] = 1; for (int i = 1; i < 4; i++) a->fine[i] = static_cast<F>(i == 1 ? q : i == 2 ? q * q : q * q * q);
    for (int i = 0; i < 1024; i++) a->window[0][i] = static_cast<F>(sine(PI / 2048 * (i + 0.5)));
    for (int i = 0; i < 128; i++) a->little[0][i] = static_cast<F>(sine(PI / 256 * (i + 0.5)));
    kaiser(a->window[1], 1024, 4); kaiser(a->little[1], 128, 6);
    for (int k = 0; k < 2; k++) { int size = k ? 256 : 2048; for (int i = 0; i < size / 4; i++) { double t = 2 * PI * (i + 0.125) / size; a->turnC[k][i] = static_cast<F>(cosine(t)); a->turnS[k][i] = static_cast<F>(sine(t)); } }
    for (int i = 0; i < 256; i++) { a->fftC[i] = static_cast<F>(cosine(2 * PI * i / 512)); a->fftS[i] = static_cast<F>(sine(2 * PI * i / 512)); }
    return a;
}
void aacClose(Aac* a) { kfree(a); }
int aacRate(const Aac* a) { return a->rate; }
int aacChannels(const Aac* a) { return a->channels > 1 ? 2 : 1; }
void aacFlush(Aac* a) { memset(static_cast<void*>(a->voice), 0, sizeof(a->voice)); }

// Frequencies back to a wave. n: 2048 or 256; x: n / 2 values; o: n values.
static void wave(const Aac& a, const F* x, F* o, int n) {
    const int q = n / 4, k = n == 256;
    F re[512], im[512];
    for (int i = 0; i < q; i++) { F r = x[n / 2 - 1 - 2 * i], m = x[2 * i], c = a.turnC[k][i], s = a.turnS[k][i]; re[i] = r * c - m * s; im[i] = r * s + m * c; }
    for (int i = 1, j = 0; i < q; i++) { int bit = q >> 1; for (; j & bit; bit >>= 1) j ^= bit; j ^= bit; if (i < j) { F t = re[i]; re[i] = re[j]; re[j] = t; t = im[i]; im[i] = im[j]; im[j] = t; } }
    for (int len = 2; len <= q; len <<= 1) {
        int h = len >> 1, step = 512 / len;
        for (int i = 0; i < q; i += len) for (int j = 0; j < h; j++) {
            F c = a.fftC[j * step], s = a.fftS[j * step], ar = re[i + j + h], ai = im[i + j + h], tr = ar * c - ai * s, ti = ar * s + ai * c;
            re[i + j + h] = re[i + j] - tr; im[i + j + h] = im[i + j] - ti; re[i + j] += tr; im[i + j] += ti;
        }
    }
    const F scale = static_cast<F>(2) / static_cast<F>(n);
    F* mid = o + q; // the middle half; the rest mirrors it
    for (int i = 0; i < q; i++) {
        F c = a.turnC[k][i], s = a.turnS[k][i], r = re[i] * c - im[i] * s, m = re[i] * s + im[i] * c;
        mid[2 * i] = r * scale; mid[n / 2 - 1 - 2 * i] = -m * scale;
    }
    for (int i = 0; i < q; i++) { o[i] = -o[n / 2 - 1 - i]; o[n - 1 - i] = o[n / 2 + i]; }
}

static bool readInfo(Aac& a, Reader& b, Stream& s) {
    b.get(1);
    s.kind = static_cast<int>(b.get(2)); s.shape = static_cast<int>(b.get(1));
    s.longAt = BANDS_LONG; s.shortAt = BANDS_SHORT;
    static const uint8_t LONGS[12] = {6, 6, 5, 0, 0, 1, 4, 4, 3, 3, 3, 2}, SHORTS[12] = {5, 5, 4, 0, 0, 0, 3, 3, 2, 2, 2, 1};
    static const uint8_t COUNTS[7] = {49, 51, 40, 43, 47, 47, 41}, SMALL[6] = {14, 15, 15, 15, 12, 12};
    s.longAt = BANDS_LONG + LONG_AT[LONGS[a.table]]; s.shortAt = BANDS_SHORT + SHORT_AT[SHORTS[a.table]];
    s.groups = 1; s.length[0] = 1;
    if (s.kind == 2) {
        s.bands = static_cast<int>(b.get(4));
        s.swb = SMALL[SHORTS[a.table]];
        for (int i = 0; i < 7; i++) if (b.get(1)) s.length[s.groups - 1]++; else s.length[s.groups++] = 1;
    } else { s.bands = static_cast<int>(b.get(6)); s.swb = COUNTS[LONGS[a.table]]; if (b.get(1)) return false; } // prediction is for other kinds
    return s.bands <= s.swb && !b.over();
}
static int code(const Aac& a, Reader& b, int book) { int node = 0; for (int i = 0; i < 20; i++) { node = a.trees[book][b.get(1)][node]; if (node < 0) return -1 - node; if (!node) break; } b.at = b.n * 8 + 1; return 0; }
static F twoTo(const Aac& a, int quarters) { // 2^(quarters / 4)
    int e = quarters >> 2;
    if (e < -100) return 0;
    if (e > 60) e = 60;
    union { uint32_t i; F f; } u;
    u.i = static_cast<uint32_t>(127 + e) << 23;
    return u.f * a.fine[quarters & 3];
}
static bool readStream(Aac& a, Reader& b, Stream& s, bool shared, const Stream* first) {
    s.gain = static_cast<int>(b.get(8));
    if (!shared) { if (!readInfo(a, b, s)) return false; }
    else { s.kind = first->kind; s.shape = first->shape; s.bands = first->bands; s.groups = first->groups; memcpy(s.length, first->length, sizeof(s.length)); s.longAt = first->longAt; s.shortAt = first->shortAt; s.swb = first->swb; }
    bool small = s.kind == 2;
    memset(s.book, 0, sizeof(s.book));
    memset(s.x, 0, sizeof(s.x));
    for (int g = 0; g < s.groups; g++) for (int k = 0; k < s.bands;) {
        int book = static_cast<int>(b.get(4)), len = 0, most = small ? 7 : 31, part;
        if (book == 12) return false;
        do { part = static_cast<int>(b.get(small ? 3 : 5)); len += part; } while (part == most && !b.over());
        if (k + len > s.bands || b.over() || (!len && b.at >= b.n * 8)) return false;
        for (; len; len--) s.book[g * 16 * small + k++] = static_cast<uint8_t>(book);
    }
    int gain = s.gain, place = 0, noise = s.gain - 90;
    bool firstNoise = true;
    for (int g = 0; g < s.groups; g++) for (int k = 0; k < s.bands; k++) {
        int i = g * 16 * small + k, book = s.book[i];
        s.scale[i] = 0;
        if (!book) continue;
        if (book > 13) { place += code(a, b, 0) - 60; s.scale[i] = static_cast<int16_t>(place); }
        else if (book == 13) { if (firstNoise) { noise += static_cast<int>(b.get(9)) - 256; firstNoise = false; } else noise += code(a, b, 0) - 60; s.scale[i] = static_cast<int16_t>(noise); }
        else { gain += code(a, b, 0) - 60; if (gain < 0 || gain > 255) return false; s.scale[i] = static_cast<int16_t>(gain); }
        if (place < -2000 || place > 2000 || noise < -2000 || noise > 2000) return false;
    }
    s.pulses = 0;
    if (b.get(1)) {
        if (small) return false;
        s.pulses = static_cast<int>(b.get(2)) + 1; s.pulseBand = static_cast<int>(b.get(6));
        if (s.pulseBand >= s.swb) return false;
        int at = s.longAt[s.pulseBand];
        for (int i = 0; i < s.pulses; i++) { at += static_cast<int>(b.get(5)); s.pulseAt[i] = at; s.pulseBy[i] = static_cast<int>(b.get(4)); if (at > 1023) return false; }
    }
    memset(s.tnsCount, 0, sizeof(s.tnsCount));
    if (b.get(1)) {
        static const uint8_t WIDE[12] = {31, 31, 34, 40, 42, 51, 46, 46, 42, 42, 42, 39}, NARROW[12] = {9, 9, 10, 14, 14, 14, 14, 14, 14, 14, 14, 14};
        int limit = small ? NARROW[a.table] : WIDE[a.table];
        if (limit > s.bands) limit = s.bands;
        for (int w = 0; w < (small ? 8 : 1); w++) {
            int count = static_cast<int>(b.get(small ? 1 : 2)), top = s.swb;
            if (!count) continue;
            int fine = 3 + static_cast<int>(b.get(1));
            for (int f = 0; f < count; f++) {
                Tns& t = s.tns[w][f];
                int len = static_cast<int>(b.get(small ? 4 : 6)), low = top - len < 0 ? 0 : top - len;
                t.order = static_cast<int>(b.get(small ? 3 : 5));
                if (t.order > 20) return false;
                auto edge = [&](int k) { if (k > limit) k = limit; return static_cast<int>(small ? s.shortAt[k] : s.longAt[k]); };
                t.from = edge(low); t.to = edge(top);
                top = low;
                if (!t.order) continue;
                t.back = b.get(1);
                int bits = fine - static_cast<int>(b.get(1));
                F c[21];
                for (int i = 1; i <= t.order; i++) {
                    int v = static_cast<int>(b.get(bits));
                    if (v >> (bits - 1)) v -= 1 << bits;
                    double q = ((1 << (fine - 1)) + (v < 0 ? 0.5 : -0.5)) / (PI / 2);
                    c[i] = static_cast<F>(sine(v / q));
                }
                t.a[0] = 1;
                for (int m = 1; m <= t.order; m++) { F n[21]; for (int i = 1; i < m; i++) n[i] = t.a[i] + c[m] * t.a[m - i]; for (int i = 1; i < m; i++) t.a[i] = n[i]; t.a[m] = c[m]; }
            }
            s.tnsCount[w] = count;
        }
    }
    if (b.get(1) || b.over()) return false; // gain control: another kind
    // What the lines are.
    int start = 0; // first window of the group
    for (int g = 0; g < s.groups; start += s.length[g++]) for (int k = 0; k < s.bands; k++) {
        int i = g * 16 * small + k, book = s.book[i], from = small ? s.shortAt[k] : s.longAt[k], to = small ? s.shortAt[k + 1] : s.longAt[k + 1];
        if (!book || book > 13) continue;
        F by = twoTo(a, book == 13 ? s.scale[i] : s.scale[i] - 100);
        for (int w = 0; w < s.length[g]; w++) {
            F* x = s.x + (start + w) * 128;
            if (book == 13) { // noise
                F sum = 0;
                for (int j = from; j < to; j++) { a.seed = a.seed * 1664525 + 1013904223; F v = static_cast<F>(static_cast<int32_t>(a.seed)); x[j] = v; sum += v * v; }
                F f = sum > 0 ? by / static_cast<F>(__builtin_sqrtf(sum)) : 0;
                for (int j = from; j < to; j++) x[j] *= f;
                continue;
            }
            static const uint8_t MOD[12] = {0, 3, 3, 3, 3, 9, 9, 8, 8, 13, 13, 17};
            int wide = book < 5 ? 4 : 2, mod = MOD[book];
            bool sent = book == 1 || book == 2 || book == 5 || book == 6; // the sign is in the number itself
            for (int j = from; j < to; j += wide) {
                int c = code(a, b, book), v[4];
                for (int m = wide - 1; m >= 0; m--) { v[m] = c % mod - (sent ? mod / 2 : 0); c /= mod; }
                if (!sent) for (int m = 0; m < wide; m++) if (v[m] && b.get(1)) v[m] = -v[m];
                if (book == 11) for (int m = 0; m < 2; m++) if (v[m] == 16 || v[m] == -16) {
                    int e = 4;
                    while (b.get(1) && e < 13) e++;
                    int big = (1 << e) + static_cast<int>(b.get(e));
                    v[m] = v[m] < 0 ? -big : big;
                }
                for (int m = 0; m < wide; m++) {
                    int q = v[m];
                    if (s.pulses) for (int u = 0; u < s.pulses; u++) if (s.pulseAt[u] == j + m) q += q > 0 ? s.pulseBy[u] : -s.pulseBy[u];
                    x[j + m] = (q < 0 ? -a.power[-q < 8192 ? -q : 8191] : a.power[q < 8192 ? q : 8191]) * by;
                }
            }
            if (b.over()) return false;
        }
    }
    return true;
}
static void together(Aac& a) { // left and right that were sent as one
    Stream &l = a.s[0], &r = a.s[1];
    bool small = l.kind == 2;
    int start = 0;
    for (int g = 0; g < l.groups; start += l.length[g++]) for (int k = 0; k < l.bands; k++) {
        int i = g * 16 * small + k, from = small ? l.shortAt[k] : l.longAt[k], to = small ? l.shortAt[k + 1] : l.longAt[k + 1];
        bool same = a.sameKind == 2 || (a.sameKind == 1 && a.same[i]);
        int book = r.book[i];
        for (int w = start; w < start + l.length[g]; w++) {
            F *x = l.x + w * 128, *y = r.x + w * 128;
            if (book > 13) { F by = twoTo(a, -r.scale[i]); if ((book == 14) != (a.sameKind == 1 && a.same[i])) by = -by; for (int j = from; j < to; j++) y[j] = x[j] * by; }
            else if (same && l.book[i] == 13 && book == 13) { F by = twoTo(a, r.scale[i] - l.scale[i]); for (int j = from; j < to; j++) y[j] = x[j] * by; }
            else if (same && l.book[i] != 13 && book != 13) for (int j = from; j < to; j++) { F v = x[j], u = y[j]; x[j] = v + u; y[j] = v - u; }
        }
    }
}
static void sound(Aac& a, Stream& s, Voice& v, F* out) {
    for (int w = 0; w < 8; w++) for (int f = 0; f < s.tnsCount[w]; f++) { // shaping in time
        const Tns& t = s.tns[w][f];
        if (!t.order || t.to <= t.from) continue;
        F* x = s.x + w * 128 + (t.back ? t.to - 1 : t.from);
        int step = t.back ? -1 : 1, n = t.to - t.from;
        for (int i = 0; i < n; i++) { F y = x[i * step]; for (int k = 1; k <= t.order && k <= i; k++) y -= t.a[k] * x[(i - k) * step]; x[i * step] = y; }
    }
    F* o = a.work;
    const F *longNow = a.window[s.shape], *longOld = a.window[v.shape], *now = a.little[s.shape], *old = a.little[v.shape];
    if (s.kind == 2) {
        memset(o, 0, 2048 * sizeof(F));
        for (int w = 0; w < 8; w++) {
            F t[256];
            wave(a, s.x + w * 128, t, 256);
            const F* rise = w ? now : old;
            for (int i = 0; i < 128; i++) { o[448 + w * 128 + i] += t[i] * rise[i]; o[576 + w * 128 + i] += t[128 + i] * now[127 - i]; }
        }
    } else {
        wave(a, s.x, o, 2048);
        if (s.kind == 3) { for (int i = 0; i < 448; i++) o[i] = 0; for (int i = 0; i < 128; i++) o[448 + i] *= old[i]; } else for (int i = 0; i < 1024; i++) o[i] *= longOld[i];
        if (s.kind == 1) { for (int i = 0; i < 128; i++) o[1472 + i] *= now[127 - i]; for (int i = 1600; i < 2048; i++) o[i] = 0; } else for (int i = 0; i < 1024; i++) o[1024 + i] *= longNow[1023 - i];
    }
    for (int i = 0; i < 1024; i++) { out[i] = o[i] + v.rest[i]; v.rest[i] = o[1024 + i]; }
    v.shape = s.shape;
}
static int16_t clip(F v) { return static_cast<int16_t>(v > 32767 ? 32767 : v < -32768 ? -32768 : v < 0 ? v - static_cast<F>(0.5) : v + static_cast<F>(0.5)); }

int aacDecode(Aac* p, const uint8_t* d, size_t n, int16_t* out) {
    Aac& a = *p;
    Reader b = {d, n, 0};
    int have = 0;
    bool low[8] = {}; // which of them is the one for low tones
    for (int turns = 0; turns < 64 && !b.over(); turns++) {
        int what = static_cast<int>(b.get(3));
        if (what == 7) break;
        if (what == 0 || what == 3 || what == 1) {
            b.get(4);
            bool pair = what == 1, shared = false;
            if (have + 1 + pair > 8) return -1;
            a.sameKind = 0;
            if (pair && (shared = b.get(1))) {
                if (!readInfo(a, b, a.s[0])) return -1;
                a.sameKind = static_cast<int>(b.get(2));
                if (a.sameKind == 3) return -1;
                if (a.sameKind == 1) for (int g = 0; g < a.s[0].groups; g++) for (int k = 0; k < a.s[0].bands; k++) a.same[(a.s[0].kind == 2 ? g * 16 : 0) + k] = static_cast<uint8_t>(b.get(1));
            }
            if (shared) { Stream& s = a.s[0]; s.gain = 0; if (!readStream(a, b, a.s[1], true, &s)) return -1; }
            else if (!readStream(a, b, a.s[0], false, nullptr)) return -1;
            if (shared) { // the first one was read into the second place: it is needed there for its shape
                Stream* t = static_cast<Stream*>(kmallocAny(sizeof(Stream)));
                if (!t) return -1;
                memcpy(static_cast<void*>(t), &a.s[1], sizeof(Stream));
                bool ok = readStream(a, b, a.s[1], true, t);
                memcpy(static_cast<void*>(&a.s[0]), t, sizeof(Stream));
                kfree(t);
                if (!ok) return -1;
                together(a);
            } else if (pair && !readStream(a, b, a.s[1], false, nullptr)) return -1;
            low[have] = what == 3;
            sound(a, a.s[0], a.voice[have], a.out[have]); have++;
            if (pair) { sound(a, a.s[1], a.voice[have], a.out[have]); have++; }
        } else if (what == 4) { // data for others
            b.get(4);
            bool whole = b.get(1);
            uint32_t len = b.get(8);
            if (len == 255) len += b.get(8);
            if (whole) b.at = (b.at + 7) & ~static_cast<size_t>(7);
            b.at += len * 8;
        } else if (what == 6) { uint32_t len = b.get(4); if (len == 15) len += b.get(8) - 1; b.at += len * 8; }
        else return -1;
    }
    if (!have) return -1;
    if (have == 1) for (int i = 0; i < 1024; i++) out[2 * i] = out[2 * i + 1] = clip(a.out[0][i]);
    else if (have == 2) for (int i = 0; i < 1024; i++) { out[2 * i] = clip(a.out[0][i]); out[2 * i + 1] = clip(a.out[1][i]); }
    else { // middle, left, right, then those behind
        const F m = static_cast<F>(0.7071);
        for (int i = 0; i < 1024; i++) {
            F l = a.out[1][i] + m * a.out[0][i], r = a.out[2][i] + m * a.out[0][i], all = 1 + m;
            for (int k = 3; k < have; k++) { if (low[k]) continue; bool single = k + 1 >= have || low[k + 1]; if (single) { l += m * a.out[k][i]; r += m * a.out[k][i]; all += m; } else { l += m * a.out[k][i]; r += m * a.out[++k][i]; all += m; } }
            out[2 * i] = clip(l / all * static_cast<F>(1.4)); out[2 * i + 1] = clip(r / all * static_cast<F>(1.4));
        }
    }
    return 1024;
}
