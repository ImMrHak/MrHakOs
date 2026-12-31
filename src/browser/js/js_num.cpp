// Numbers for JavaScript: exact conversion between text and doubles, big integers,
// and Math. There is no C library here: the processor's own functions do the rest.
#include <js.hpp>
#include <string.hpp>

static const double INF = __builtin_inf(), NOT = __builtin_nan("");

// ---------------------------------------------------------------------------
// Unsigned numbers of any size up to 5000 bits, for exact conversion
// ---------------------------------------------------------------------------
struct Wide {
    uint32_t w[160]; int n;
    void set(uint64_t v) { n = 0; while (v) { w[n++] = static_cast<uint32_t>(v); v >>= 32; } }
    void trim() { while (n && !w[n - 1]) n--; }
    void mul(uint32_t by, uint32_t plus = 0) { uint64_t c = plus; for (int i = 0; i < n; i++) { c += static_cast<uint64_t>(w[i]) * by; w[i] = static_cast<uint32_t>(c); c >>= 32; } if (c && n < 160) w[n++] = static_cast<uint32_t>(c); }
    void ten(int power) { for (; power >= 9; power -= 9) mul(1000000000u); uint32_t t = 1; while (power-- > 0) t *= 10; if (t > 1) mul(t); }
    void shift(int by) { // left
        int words = by / 32, bits = by % 32;
        if (!n || n + words + 1 > 160) return;
        w[n] = 0;
        for (int i = n; i >= 0; i--) { uint32_t v = i < n ? w[i] << bits : 0; if (bits && i) v |= w[i - 1] >> (32 - bits); w[i + words] = v; }
        for (int i = 0; i < words; i++) w[i] = 0;
        n += words + 1;
        trim();
    }
    void sub(const Wide& o) { int64_t c = 0; for (int i = 0; i < n; i++) { c += static_cast<int64_t>(w[i]) - (i < o.n ? o.w[i] : 0); w[i] = static_cast<uint32_t>(c); c >>= 32; } trim(); }
    void add(const Wide& o) { uint64_t c = 0; int m = n > o.n ? n : o.n; for (int i = 0; i < m; i++) { c += (i < n ? w[i] : 0ull) + (i < o.n ? o.w[i] : 0ull); w[i] = static_cast<uint32_t>(c); c >>= 32; } n = m; if (c && n < 160) w[n++] = static_cast<uint32_t>(c); }
    int compare(const Wide& o) const { if (n != o.n) return n < o.n ? -1 : 1; for (int i = n; i-- > 0;) if (w[i] != o.w[i]) return w[i] < o.w[i] ? -1 : 1; return 0; }
    int bits() const { return n ? n * 32 - __builtin_clz(w[n - 1]) : 0; }
};
static double assemble(uint64_t m, int e, bool sticky) { // m * 2^e, m has its top bit set at 63; rounds to even
    int be = e + 63 + 1023; // exponent as stored
    int drop = 11;
    if (be <= 0) { drop += 1 - be; be = 0; if (drop > 64) return 0; }
    uint64_t kept = drop >= 64 ? 0 : m >> drop, half = 1ull << (drop - 1), rest = drop >= 64 ? m : m & ((half << 1) - 1);
    if (rest > half || (rest == half && (sticky || kept & 1))) kept++;
    uint64_t b;
    if (!be) b = kept; // may have become the smallest normal number: the same bits
    else { if (kept >> 53) { kept >>= 1; be++; } if (be >= 2047) return INF; b = (static_cast<uint64_t>(be) << 52) | (kept & 0xFFFFFFFFFFFFFull); }
    double d;
    __builtin_memcpy(&d, &b, 8);
    return d;
}
static const double TENS[] = {1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11, 1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};
double jsReadNumber(const char* t, size_t n, size_t* used) {
    Wide* a = nullptr;
    uint64_t m = 0;
    int digits = 0, exp = 0;
    size_t i = 0;
    bool point = false, any = false, sticky = false;
    static const int MOST = 780; // more digits cannot change the result except as "a little more"
    size_t first = 0, last = 0;
    for (; i < n; i++) {
        char c = t[i];
        if (c == '.' && !point) { point = true; continue; }
        if (c < '0' || c > '9') break;
        any = true;
        if (digits || c != '0') {
            if (!digits) first = i;
            if (digits < 19) m = m * 10 + static_cast<uint64_t>(c - '0');
            if (digits < MOST) { digits++; last = i + 1; if (point) exp--; } else { sticky |= c != '0'; if (!point) exp++; }
        } else if (point) exp--;
    }
    if (!any) { *used = 0; return NOT; }
    if (i < n && (t[i] | 32) == 'e') {
        size_t k = i + 1;
        bool neg = k < n && t[k] == '-';
        if (k < n && (t[k] == '-' || t[k] == '+')) k++;
        if (k < n && t[k] >= '0' && t[k] <= '9') { int e = 0; for (; k < n && t[k] >= '0' && t[k] <= '9'; k++) if (e < 100000) e = e * 10 + (t[k] - '0'); exp += neg ? -e : e; i = k; }
    }
    *used = i;
    if (!m) return 0;
    if (digits <= 19 && m < 1ull << 53 && exp >= -22 && exp <= 22) return exp < 0 ? static_cast<double>(m) / TENS[-exp] : static_cast<double>(m) * TENS[exp];
    if (digits + exp > 310) return INF;
    if (digits + exp < -326) return 0;
    a = static_cast<Wide*>(kmallocAny(sizeof(Wide) * 2));
    if (!a) return NOT;
    Wide& b = a[1];
    a->n = 0;
    uint32_t part = 0, scale = 1;
    for (size_t k = first; k < last; k++) if (t[k] != '.') { part = part * 10 + static_cast<uint32_t>(t[k] - '0'); scale *= 10; if (scale == 1000000000u) { if (a->n) a->mul(scale, part); else a->set(part); part = 0; scale = 1; } }
    if (scale > 1) { if (a->n) a->mul(scale, part); else a->set(part); }
    int e2 = 0;
    uint64_t q;
    if (exp >= 0) {
        a->ten(exp);
        int bits = a->bits();
        q = 0;
        for (int k = 0; k < 64; k++) { int at = bits - 1 - k; q = q << 1 | (at >= 0 ? a->w[at / 32] >> (at % 32) & 1 : 0); }
        for (int k = 0; k < bits - 64; k++) if (a->w[k / 32] >> (k % 32) & 1) { sticky = true; break; }
        e2 = bits - 64;
    } else {
        b.set(1);
        b.ten(-exp);
        int s = 65 - (a->bits() - b.bits()); // so that the quotient has 65 or 66 bits
        if (s > 0) a->shift(s); else b.shift(-s);
        q = 0;
        int lost = 0;
        // Long division, bit by bit from the top
        int d = a->bits() - b.bits();
        b.shift(d);
        bool begun = false;
        int count = 0;
        for (int k = d; k >= 0; k--) {
            bool one = a->compare(b) >= 0;
            if (one) a->sub(b);
            if (one) begun = true;
            if (begun) { if (count < 64) { q = q << 1 | one; count++; } else { sticky |= one; lost++; } }
            // b >>= 1
            for (int j = 0; j < b.n; j++) b.w[j] = b.w[j] >> 1 | (j + 1 < b.n ? b.w[j + 1] << 31 : 0);
            b.trim();
        }
        sticky |= a->n != 0;
        e2 = lost - s;
        if (count < 64) { q <<= 64 - count; e2 -= 64 - count; }
    }
    kfree(a);
    return assemble(q, e2, sticky);
}
double jsTextNumber(Vm& vm, const Str* s) {
    (void)vm;
    uint32_t from = 0, to = s->n;
    auto blank = [](uint16_t c) { return c == ' ' || (c >= 9 && c <= 13) || c == 0xA0 || c == 0xFEFF || c == 0x2028 || c == 0x2029 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x202F || c == 0x205F || c == 0x3000; };
    while (from < to && blank(s->at(from))) from++;
    while (to > from && blank(s->at(to - 1))) to--;
    if (from == to) return 0;
    char small[128];
    uint32_t n = to - from;
    char* t = n < sizeof(small) ? small : static_cast<char*>(kmallocAny(n + 1));
    if (!t) return NOT;
    double r = NOT;
    bool ok = true;
    for (uint32_t i = 0; i < n; i++) { uint16_t c = s->at(from + i); if (c > 127) ok = false; t[i] = static_cast<char>(c); }
    t[n] = '\0';
    if (ok) {
        bool neg = t[0] == '-';
        uint32_t k = neg || t[0] == '+';
        if (n - k == 8 && memcmp(t + k, "Infinity", 8) == 0) r = neg ? -INF : INF;
        else if (!k && n > 2 && t[0] == '0' && ((t[1] | 32) == 'x' || (t[1] | 32) == 'o' || (t[1] | 32) == 'b')) {
            int base = (t[1] | 32) == 'x' ? 16 : (t[1] | 32) == 'o' ? 8 : 2;
            r = 0;
            for (uint32_t i = 2; i < n; i++) { int d = t[i] >= '0' && t[i] <= '9' ? t[i] - '0' : (t[i] | 32) >= 'a' && (t[i] | 32) <= 'f' ? (t[i] | 32) - 'a' + 10 : 99; if (d >= base) { r = NOT; break; } r = r * base + d; }
        } else { size_t used; r = jsReadNumber(t + k, n - k, &used); if (used != n - k) r = NOT; else if (neg) r = -r; }
    }
    if (t != small) kfree(t);
    return r;
}
// Digits of d > 0, exact. count = 0: as few as tell it apart from its neighbours. Else that
// many (fromPoint: that many after the point). The point stands before digit 0, moved right by *point.
static int digitsOf(double d, int count, bool fromPoint, char* out, int most, int* point) {
    uint64_t bits;
    __builtin_memcpy(&bits, &d, 8);
    int e = static_cast<int>(bits >> 52 & 0x7FF);
    uint64_t f = bits & 0xFFFFFFFFFFFFFull;
    bool edge = e > 1 && !f; // the neighbour below is nearer
    if (e) f |= 1ull << 52; else e = 1;
    e -= 1075;
    Wide* x = static_cast<Wide*>(kmallocAny(sizeof(Wide) * 5));
    if (!x) { *point = 1; out[0] = '0'; return 1; }
    Wide &r = x[0], &s = x[1], &up = x[2], &down = x[3], &sum = x[4];
    int extra = edge ? 2 : 1;
    r.set(f); s.set(1); up.set(1); down.set(1);
    r.shift((e > 0 ? e : 0) + extra);
    s.shift((e < 0 ? -e : 0) + extra);
    down.shift(e > 0 ? e : 0);
    up.shift((e > 0 ? e : 0) + extra - 1);
    int high = 64 - __builtin_clzll(f) + e; // d < 2^high
    int k = static_cast<int>((static_cast<int64_t>(high - 1) * 78913) >> 18); // about log10
    if (k >= 0) s.ten(k); else { r.ten(-k); up.ten(-k); down.ten(-k); }
    bool even = !(f & 1);
    auto large = [&]() { if (count || fromPoint) return r.compare(s) >= 0; sum = r; sum.add(up); int c = sum.compare(s); return even ? c >= 0 : c > 0; };
    while (large()) { s.mul(10); k++; }
    for (;;) { // the first guess may have been too high
        Wide& t = sum;
        t = r; t.mul(10);
        bool low;
        if (count || fromPoint) low = t.compare(s) < 0; else { Wide u = up; u.mul(10); t.add(u); int c = t.compare(s); low = even ? c < 0 : c <= 0; }
        if (!low) break;
        r.mul(10); up.mul(10); down.mul(10); k--;
    }
    *point = k;
    int n = 0;
    if (fromPoint) count = count + k;
    bool fixed = fromPoint || count;
    if (fixed && count > most) count = most;
    if (fixed && count < 0) { kfree(x); return 0; }
    if (fixed && count == 0) { // round to nothing or to one unit
        r.mul(2);
        bool one = r.compare(s) >= 0;
        kfree(x);
        if (one) { out[0] = '1'; *point = k + 1; return 1; }
        return 0;
    }
    for (;;) {
        r.mul(10);
        int digit = 0;
        while (r.compare(s) >= 0) { r.sub(s); digit++; }
        if (fixed) {
            out[n++] = static_cast<char>('0' + digit);
            if (n < count) continue;
            r.mul(2);
            if (r.compare(s) >= 0) { // up
                int i = n - 1;
                while (i >= 0 && out[i] == '9') out[i--] = '0';
                if (i >= 0) out[i]++; else { for (int j = n; j > 0; j--) out[j] = out[j - 1]; out[0] = '1'; ++*point; if (fromPoint) n++; }
            }
            break;
        }
        up.mul(10); down.mul(10);
        int c = r.compare(down);
        bool low = even ? c <= 0 : c < 0;
        sum = r; sum.add(up);
        c = sum.compare(s);
        bool high_ = even ? c >= 0 : c > 0;
        if (!low && !high_) { out[n++] = static_cast<char>('0' + digit); continue; }
        if (low && high_) { r.mul(2); int h = r.compare(s); if (h > 0 || (h == 0 && digit & 1)) digit++; } else if (high_) digit++;
        if (digit == 10) { // carries
            int i = n - 1;
            while (i >= 0 && out[i] == '9') { i--; n--; }
            if (i >= 0) out[i]++; else { out[0] = '1'; n = 1; ++*point; }
        } else out[n++] = static_cast<char>('0' + digit);
        break;
    }
    kfree(x);
    return n;
}
static int putInt(int v, char* out) { char t[12]; int n = 0, k = 0; do t[n++] = static_cast<char>('0' + v % 10); while (v /= 10); while (n) out[k++] = t[--n]; return k; }
int jsNumberText(double d, int radix, char* out) {
    char* o = out;
    if (d != d) { memcpy(out, "NaN", 3); return 3; }
    if (d < 0) { *o++ = '-'; d = -d; }
    if (d == INF) { memcpy(o, "Infinity", 8); return static_cast<int>(o - out) + 8; }
    if (d == 0) { out[0] = '0'; return 1; }
    if (radix == 10) {
        char t[32];
        int point, n = digitsOf(d, 0, false, t, 20, &point);
        if (point > 0 && point <= 21) {
            for (int i = 0; i < (n > point ? n : point); i++) { if (i == point) *o++ = '.'; *o++ = i < n ? t[i] : '0'; }
        } else if (point <= 0 && point > -6) { *o++ = '0'; *o++ = '.'; for (int i = point; i < 0; i++) *o++ = '0'; for (int i = 0; i < n; i++) *o++ = t[i]; }
        else {
            *o++ = t[0];
            if (n > 1) { *o++ = '.'; for (int i = 1; i < n; i++) *o++ = t[i]; }
            *o++ = 'e';
            int e = point - 1;
            *o++ = e < 0 ? '-' : '+';
            o += putInt(e < 0 ? -e : e, o);
        }
        return static_cast<int>(o - out);
    }
    double whole = jsFloor(d), rest = d - whole;
    char t[1080];
    int n = 0;
    do { double q = jsFloor(whole / radix); int v = static_cast<int>(whole - q * radix); t[n++] = static_cast<char>(v < 10 ? '0' + v : 'a' + v - 10); whole = q; } while (whole > 0 && n < 1079);
    while (n) *o++ = t[--n];
    if (rest > 0) {
        *o++ = '.';
        uint64_t bits;
        __builtin_memcpy(&bits, &d, 8);
        double next;
        bits++;
        __builtin_memcpy(&next, &bits, 8);
        double delta = (next - d) / 2;
        if (delta < 5e-324) delta = 5e-324;
        for (int i = 0; i < 1000; i++) { // until the digits tell it apart
            rest *= radix; delta *= radix;
            int v = static_cast<int>(rest);
            rest -= v;
            if (rest > 1 - delta || (rest < delta)) { if (rest > 0.5 && v < radix - 1) v++; *o++ = static_cast<char>(v < 10 ? '0' + v : 'a' + v - 10); break; }
            *o++ = static_cast<char>(v < 10 ? '0' + v : 'a' + v - 10);
        }
    }
    return static_cast<int>(o - out);
}
int jsFixed(double d, int digits, int mode, char* out) {
    char* o = out;
    if (d != d || d == INF || d == -INF) return jsNumberText(d, 10, out);
    if (d < 0) { *o++ = '-'; d = -d; }
    char t[450];
    int point = 0, n = 0;
    if (mode == 0) {
        if (d > 0) n = digitsOf(d, digits, true, t, 440, &point); else point = 1;
        if (n <= 0) { n = 0; point = 0; }
        if (point <= 0) *o++ = '0';
        for (int i = 0; i < point; i++) *o++ = i < n ? t[i] : '0';
        if (digits) { *o++ = '.'; for (int i = 0; i < digits; i++) { int k = point + i; *o++ = k >= 0 && k < n ? t[k] : '0'; } }
        return static_cast<int>(o - out);
    }
    if (mode == 1) {
        if (d > 0) n = digitsOf(d, digits < 0 ? 0 : digits + 1, false, t, 440, &point); else { t[0] = '0'; n = 1; point = 1; }
        *o++ = t[0];
        int show = digits < 0 ? n - 1 : digits;
        if (show) { *o++ = '.'; for (int i = 1; i <= show; i++) *o++ = i < n ? t[i] : '0'; }
        *o++ = 'e';
        int e = point - 1;
        *o++ = e < 0 ? '-' : '+';
        return static_cast<int>(o - out) + putInt(e < 0 ? -e : e, o);
    }
    if (d > 0) n = digitsOf(d, digits, false, t, 440, &point); else { t[0] = '0'; n = 1; point = 1; }
    if (point - 1 < -6 || point - 1 >= digits) {
        *o++ = t[0];
        if (digits > 1) { *o++ = '.'; for (int i = 1; i < digits; i++) *o++ = i < n ? t[i] : '0'; }
        *o++ = 'e';
        int e = point - 1;
        *o++ = e < 0 ? '-' : '+';
        return static_cast<int>(o - out) + putInt(e < 0 ? -e : e, o);
    }
    if (point <= 0) { *o++ = '0'; *o++ = '.'; for (int i = point; i < 0; i++) *o++ = '0'; for (int i = 0; i < digits; i++) *o++ = i < n ? t[i] : '0'; }
    else for (int i = 0; i < digits; i++) { if (i == point) *o++ = '.'; *o++ = i < n ? t[i] : '0'; }
    return static_cast<int>(o - out);
}

// ---------------------------------------------------------------------------
// Mathematics
// ---------------------------------------------------------------------------
double jsFloor(double d) {
    if (!(d > -4503599627370496.0 && d < 4503599627370496.0)) return d;
    double t = static_cast<double>(static_cast<int64_t>(d));
    if (t > d) t -= 1;
    return t == 0 && __builtin_signbit(d) ? -0.0 : t;
}
double jsMod(double a, double b) {
    if (a != a || b != b || a == INF || a == -INF || b == 0) return NOT;
    if (b == INF || b == -INF || a == 0) return a;
    double r;
    uint16_t status;
    asm volatile("fldl %2\n fldl %3\n 1: fprem\n fnstsw %%ax\n testb $4, %%ah\n jnz 1b\n fstpl %0\n fstp %%st(0)\n mov %%ax, %1" : "=m"(r), "=r"(status) : "m"(b), "m"(a) : "ax", "cc", "st", "st(1)");
    return r == 0 && __builtin_signbit(a) ? -0.0 : r;
}
typedef long double Long;
static Long twoTo(Long x) { // 2^x
    if (x > 16000) return static_cast<Long>(INF);
    if (x < -16000) return 0;
    Long r;
    asm volatile("fld %%st(0)\n frndint\n fsubr %%st, %%st(1)\n fxch\n f2xm1\n fld1\n faddp\n fscale\n fstp %%st(1)" : "=t"(r) : "0"(x) : "st(1)", "st(2)", "st(3)");
    return r;
}
static Long log2Of(Long x) { Long r; asm volatile("fld1\n fxch\n fyl2x" : "=t"(r) : "0"(x) : "st(1)"); return r; }
static const Long LN2 = 0.693147180559945309417232121458176568L, LOG2E = 1.442695040888963407359924681001892137L, PI = 3.141592653589793238462643383279502884L;
static double root(double d) { double r; asm volatile("fsqrt" : "=t"(r) : "0"(d)); return r; }
double jsPow(double a, double b) {
    if (b == 0) return 1;
    if (b != b || a != a) return NOT;
    double size = a < 0 ? -a : a;
    if (b == INF || b == -INF) return size == 1 ? NOT : (size > 1) == (b > 0) ? INF : 0;
    bool whole = jsFloor(b) == b, odd = whole && b < 9007199254740992.0 && b > -9007199254740992.0 && jsMod(b, 2) != 0;
    if (a == 0 || size == INF) { double r = (size == INF) == (b > 0) ? INF : 0; return odd && __builtin_signbit(a) ? -r : r; }
    if (a < 0 && !whole) return NOT;
    if (whole && b >= -64 && b <= 64) { // exact as long as it can be
        Long r = 1, x = size;
        for (int n = static_cast<int>(b < 0 ? -b : b); n; n >>= 1) { if (n & 1) r *= x; x *= x; }
        if (b < 0) r = 1 / r;
        return static_cast<double>(odd && a < 0 ? -r : r);
    }
    if (b == 0.5) return root(a);
    Long r = twoTo(static_cast<Long>(b) * log2Of(size));
    return static_cast<double>(odd && a < 0 ? -r : r);
}
static Long expOf(double x) { return twoTo(static_cast<Long>(x) * LOG2E); }
static double sine(double d, bool cosine) {
    if (d != d || d == INF || d == -INF) return NOT;
    Long x = d;
    if (x > 1e6L || x < -1e6L) { Long two = 2 * PI, r; asm volatile("1: fprem1\n fnstsw %%ax\n testb $4, %%ah\n jnz 1b" : "=t"(r) : "0"(x), "u"(two) : "ax", "cc"); x = r; }
    Long r;
    if (cosine) asm volatile("fcos" : "=t"(r) : "0"(x)); else asm volatile("fsin" : "=t"(r) : "0"(x));
    return static_cast<double>(r);
}
static Long arc(Long y, Long x) { Long r; asm volatile("fpatan" : "=t"(r) : "0"(x), "u"(y) : "st(1)"); return r; }
static Long rootL(Long x) { Long r; asm volatile("fsqrt" : "=t"(r) : "0"(x)); return r; }
static double expm1Of(double d) { if (d == 0) return d; Long x = static_cast<Long>(d) * LOG2E; if (x > -1 && x < 1) { Long r; asm volatile("f2xm1" : "=t"(r) : "0"(x)); return static_cast<double>(r); } return static_cast<double>(expOf(d) - 1); }
static double log1pOf(double d) { if (d == 0) return d; if (d > -0.29 && d < 0.29) { Long r; asm volatile("fldln2\n fxch\n fyl2xp1" : "=t"(r) : "0"(static_cast<Long>(d)) : "st(1)"); return static_cast<double>(r); } return d < -1 ? NOT : d == -1 ? -INF : d == INF ? INF : static_cast<double>(log2Of(1 + static_cast<Long>(d)) * LN2); }
enum { M_ABS, M_ACOS, M_ACOSH, M_ASIN, M_ASINH, M_ATAN, M_ATANH, M_CBRT, M_CEIL, M_CLZ32, M_COS, M_COSH, M_EXP, M_EXPM1, M_FLOOR, M_FROUND, M_LOG, M_LOG10, M_LOG1P, M_LOG2, M_ROUND, M_SIGN, M_SIN, M_SINH, M_SQRT, M_TAN, M_TANH, M_TRUNC };
static const char* const ONES[] = {"abs", "acos", "acosh", "asin", "asinh", "atan", "atanh", "cbrt", "ceil", "clz32", "cos", "cosh", "exp", "expm1", "floor", "fround", "log", "log10", "log1p", "log2", "round", "sign", "sin", "sinh", "sqrt", "tan", "tanh", "trunc"};
static double one(int which, double d) {
    if (d != d && which != M_CLZ32) return d;
    bool endless = d == INF || d == -INF;
    switch (which) {
        case M_ABS: return __builtin_fabs(d);
        case M_FLOOR: return jsFloor(d);
        case M_CEIL: return -jsFloor(-d);
        case M_TRUNC: return d < 0 ? -jsFloor(-d) : jsFloor(d);
        case M_ROUND: { if (d >= -0.5 && d < 0) return -0.0; double f = jsFloor(d); return d - f >= 0.5 ? f + 1 : f; }
        case M_SIGN: return d > 0 ? 1 : d < 0 ? -1 : d;
        case M_SQRT: return d < 0 ? NOT : d == 0 || endless ? d : root(d);
        case M_CBRT: { if (d == 0 || endless) return d; Long x = d < 0 ? -d : d, r = twoTo(log2Of(x) / 3); r = r - (r * r * r - x) / (3 * r * r); return static_cast<double>(d < 0 ? -r : r); }
        case M_CLZ32: { uint32_t v = static_cast<uint32_t>(jsInt32(d)); return v ? __builtin_clz(v) : 32; }
        case M_SIN: return d == 0 ? d : sine(d, false);
        case M_COS: return sine(d, true);
        case M_TAN: return d == 0 ? d : sine(d, false) / sine(d, true);
        case M_ASIN: return d < -1 || d > 1 ? NOT : d == 0 ? d : static_cast<double>(arc(d, rootL((1 - static_cast<Long>(d)) * (1 + static_cast<Long>(d)))));
        case M_ACOS: return d < -1 || d > 1 ? NOT : static_cast<double>(arc(rootL((1 - static_cast<Long>(d)) * (1 + static_cast<Long>(d))), d));
        case M_ATAN: return d == 0 ? d : static_cast<double>(arc(d, 1));
        case M_EXP: return d == INF ? INF : d == -INF ? 0 : static_cast<double>(expOf(d));
        case M_EXPM1: return d == INF ? INF : d == -INF ? -1 : expm1Of(d);
        case M_LOG: return d < 0 ? NOT : d == 0 ? -INF : d == INF ? INF : static_cast<double>(log2Of(d) * LN2);
        case M_LOG2: return d < 0 ? NOT : d == 0 ? -INF : d == INF ? INF : static_cast<double>(log2Of(d));
        case M_LOG10: return d < 0 ? NOT : d == 0 ? -INF : d == INF ? INF : static_cast<double>(log2Of(d) * 0.301029995663981195213738894724493027L);
        case M_LOG1P: return log1pOf(d);
        case M_SINH: { if (d == 0 || endless) return d; double e = expm1Of(__builtin_fabs(d)); double r = d > 700 || d < -700 ? static_cast<double>(expOf(__builtin_fabs(d)) / 2) : (e + e / (e + 1)) / 2; return d < 0 ? -r : r; }
        case M_COSH: return endless ? INF : static_cast<double>((expOf(d) + expOf(-d)) / 2);
        case M_TANH: { if (d == 0) return d; if (d > 22) return 1; if (d < -22) return -1; double e = expm1Of(2 * d); return e / (e + 2); }
        case M_ASINH: { if (d == 0 || endless) return d; double a = __builtin_fabs(d); double r = a > 1e8 ? static_cast<double>((log2Of(a) + 1) * LN2) : log1pOf(a + a * a / (1 + root(a * a + 1))); return d < 0 ? -r : r; }
        case M_ACOSH: return d < 1 ? NOT : d == INF ? INF : static_cast<double>(log2Of(d + rootL((static_cast<Long>(d) - 1) * (static_cast<Long>(d) + 1))) * LN2);
        case M_ATANH: return d < -1 || d > 1 ? NOT : d == 1 ? INF : d == -1 ? -INF : d == 0 ? d : log1pOf(2 * d / (1 - d)) / 2;
        case M_FROUND: { float f = static_cast<float>(d); return f; }
        default: return d;
    }
}
static JsV mathOne(Vm& vm, Args& a) {
    int which = a.callee->nat.magic;
    if (isInt(a[0]) && (which == M_FLOOR || which == M_ROUND || which == M_CEIL || which == M_TRUNC)) return a[0];
    double d = jsNumber(vm, a[0]);
    return vm.thrown ? UNDEF : ofDouble(one(which, d));
}
static JsV mathMore(Vm& vm, Args& a) {
    int which = a.callee->nat.magic;
    double r = which == 0 ? -INF : which == 1 ? INF : 0;
    if (which <= 1) { // max, min
        bool bad = false;
        for (int i = 0; i < a.n; i++) {
            double d = jsNumber(vm, a.v[i]);
            if (vm.thrown) return UNDEF;
            if (d != d) bad = true;
            else if (which == 0 ? d > r || (d == 0 && r == 0 && !__builtin_signbit(d)) : d < r || (d == 0 && r == 0 && __builtin_signbit(d))) r = d;
        }
        return ofDouble(bad ? NOT : r);
    }
    if (which == 5) { // hypot
        Long s = 0;
        bool inf = false, bad = false;
        for (int i = 0; i < a.n; i++) { double d = jsNumber(vm, a.v[i]); if (vm.thrown) return UNDEF; inf |= d == INF || d == -INF; bad |= d != d; s += static_cast<Long>(d) * d; }
        return ofDouble(inf ? INF : bad ? NOT : s == 0 ? 0 : static_cast<double>(rootL(s)));
    }
    if (which == 6) { // random
        uint32_t x[2];
        for (uint32_t& v : x) { vm.seed ^= vm.seed << 13; vm.seed ^= vm.seed >> 17; vm.seed ^= vm.seed << 5; v = vm.seed * 0x9E3779B1u ^ vm.seed >> 15; }
        return ofDouble((static_cast<double>(x[0] >> 5) * 67108864.0 + (x[1] >> 6)) / 9007199254740992.0);
    }
    double x = jsNumber(vm, a[0]);
    if (vm.thrown) return UNDEF;
    double y = jsNumber(vm, a[1]);
    if (vm.thrown) return UNDEF;
    if (which == 2) return ofDouble(jsPow(x, y));
    if (which == 3) { // atan2
        if (x != x || y != y) return ofDouble(NOT);
        if (x == 0 && !__builtin_signbit(y)) return ofDouble(x);
        return ofDouble(static_cast<double>(arc(x, y)));
    }
    return ofInt(static_cast<int32_t>(static_cast<uint32_t>(jsInt32(x)) * static_cast<uint32_t>(jsInt32(y)))); // imul
}

// ---------------------------------------------------------------------------
// BigInt: sign and 32-bit digits, the lowest first
// ---------------------------------------------------------------------------
struct Big : Cell { uint32_t* w; uint32_t own[1]; }; // a = 1: negative; b = 1: w is a heap block
static Big* bigOf(JsV v) { return static_cast<Big*>(ptrOf(v)); }
static JsV of(Big* b) { return tagged(TAG_BIG, reinterpret_cast<uintptr_t>(b)); }
static Big* newBig(Vm& vm, uint32_t n) {
    static uint32_t nowhere[2];
    if (n > 1u << 20) { jsThrow(vm, E_RANGE, "the BigInt is too large"); n = 0; }
    bool own = sizeof(Big) + n * 4 > 480;
    Big* b = static_cast<Big*>(jsCell(vm, C_BIG, own ? sizeof(Big) : sizeof(Big) + n * 4));
    b->w = b->own;
    if (own) { uint32_t* w = static_cast<uint32_t*>(kmallocAny(n * 4)); if (!w) { jsThrow(vm, E_RANGE, "out of memory"); b->w = nowhere; return b; } memset(w, 0, n * 4); b->w = w; b->b = 1; vm.bytes += n * 4; }
    b->n = n;
    return b;
}
static JsV tidy(Big* b) { while (b->n && !b->w[b->n - 1]) b->n--; if (!b->n) b->a = 0; return of(b); }
bool jsBigZero(JsV v) { return !bigOf(v)->n; }
static int sizeCompare(const Big* a, const Big* b) { if (a->n != b->n) return a->n < b->n ? -1 : 1; for (uint32_t i = a->n; i-- > 0;) if (a->w[i] != b->w[i]) return a->w[i] < b->w[i] ? -1 : 1; return 0; }
int jsBigCompare(JsV x, JsV y) { Big *a = bigOf(x), *b = bigOf(y); if (a->a != b->a) return a->a ? -1 : 1; int c = sizeCompare(a, b); return a->a ? -c : c; }
double jsBigToDouble(JsV v) {
    Big* b = bigOf(v);
    if (!b->n) return 0;
    int bits = static_cast<int>(b->n) * 32 - __builtin_clz(b->w[b->n - 1]);
    if (b->n > 40) return b->a ? -INF : INF;
    uint64_t q = 0;
    for (int k = 0; k < 64; k++) { int at = bits - 1 - k; q = q << 1 | (at >= 0 ? b->w[at / 32] >> (at % 32) & 1 : 0); }
    bool sticky = false;
    for (int k = 0; k < bits - 64; k++) sticky |= b->w[k / 32] >> (k % 32) & 1;
    double d = assemble(q, bits - 64, sticky);
    return b->a ? -d : d;
}
int jsBigCompareNumber(JsV v, double d) {
    if (d != d) return 2;
    if (d == INF) return -1;
    if (d == -INF) return 1;
    double x = jsBigToDouble(v);
    if (x != d) return x < d ? -1 : 1;
    if (x < 9007199254740992.0 && x > -9007199254740992.0) return 0;
    // Equal after rounding: compare exactly.
    uint64_t bits;
    __builtin_memcpy(&bits, &d, 8);
    int e = static_cast<int>(bits >> 52 & 0x7FF) - 1075;
    uint64_t m = (bits & 0xFFFFFFFFFFFFFull) | 1ull << 52;
    Big* b = bigOf(v);
    for (uint32_t i = b->n; i-- > 0;) {
        uint32_t w = 0;
        for (int k = 0; k < 32; k++) { int at = static_cast<int>(i) * 32 + k - e; if (at >= 0 && at < 53 && m >> at & 1) w |= 1u << k; }
        if (b->w[i] != w) return (b->w[i] < w) != (b->a != 0) ? -1 : 1;
    }
    return 0;
}
JsV jsBigFromDouble(Vm& vm, double d) {
    if (d != d || d == INF || d == -INF || jsFloor(d) != d) return jsThrow(vm, E_RANGE, "only whole numbers can become a BigInt");
    if (d == 0) return of(newBig(vm, 0));
    uint64_t bits;
    __builtin_memcpy(&bits, &d, 8);
    int e = static_cast<int>(bits >> 52 & 0x7FF) - 1075;
    uint64_t m = (bits & 0xFFFFFFFFFFFFFull) | 1ull << 52;
    Big* b = newBig(vm, static_cast<uint32_t>((e > 0 ? e : 0) + 53) / 32 + 1);
    b->a = d < 0;
    for (int k = 0; k < 53; k++) if (m >> k & 1 && k + e >= 0) b->w[(k + e) / 32] |= 1u << ((k + e) % 32);
    return tidy(b);
}
JsV jsBigFrom(Vm& vm, const char* t, size_t n, int base) {
    Big* b = newBig(vm, static_cast<uint32_t>(n * (base <= 2 ? 1 : base <= 8 ? 3 : 4) / 32 + 1));
    if (vm.thrown) return UNDEF;
    uint32_t used = 0;
    for (size_t i = 0; i < n; i++) {
        int d = t[i] >= '0' && t[i] <= '9' ? t[i] - '0' : (t[i] | 32) >= 'a' && (t[i] | 32) <= 'z' ? (t[i] | 32) - 'a' + 10 : 99;
        if (d >= base) return UNDEF;
        uint64_t c = static_cast<uint64_t>(d);
        for (uint32_t k = 0; k < used; k++) { c += static_cast<uint64_t>(b->w[k]) * static_cast<uint32_t>(base); b->w[k] = static_cast<uint32_t>(c); c >>= 32; }
        if (c && used < b->n) b->w[used++] = static_cast<uint32_t>(c);
    }
    return tidy(b);
}
static uint32_t divSmall(uint32_t* w, uint32_t n, uint32_t by) { // gives the rest; no 64-bit division, for the 32-bit system
    uint32_t rest = 0;
    for (uint32_t i = n; i-- > 0;) {
        uint32_t q, lo = w[i];
        asm("divl %4" : "=a"(q), "=d"(rest) : "0"(lo), "1"(rest), "rm"(by) : "cc");
        w[i] = q;
    }
    return rest;
}
Str* jsBigText(Vm& vm, JsV v, int radix) {
    Big* b = bigOf(v);
    if (!b->n) return jsNarrow(vm, "0", 1);
    size_t cap = b->n * 32u + 2;
    char* t = static_cast<char*>(kmallocAny(cap + b->n * 4u));
    if (!t) { jsThrow(vm, E_RANGE, "out of memory"); return vm.at.empty; }
    uint32_t* w = reinterpret_cast<uint32_t*>(t + (cap & ~static_cast<size_t>(3)));
    memcpy(w, b->w, b->n * 4u);
    uint32_t n = b->n;
    size_t at = cap & ~static_cast<size_t>(3);
    uint32_t chunk = static_cast<uint32_t>(radix), len = 1;
    while (static_cast<uint64_t>(chunk) * static_cast<uint32_t>(radix) < 0x100000000ull) { chunk *= static_cast<uint32_t>(radix); len++; }
    while (n) {
        uint32_t r = divSmall(w, n, chunk);
        while (n && !w[n - 1]) n--;
        for (uint32_t i = 0; i < len && (n || r); i++) { uint32_t d = r % static_cast<uint32_t>(radix); r /= static_cast<uint32_t>(radix); t[--at] = static_cast<char>(d < 10 ? '0' + d : 'a' + d - 10); }
    }
    if (b->a) t[--at] = '-';
    Str* s = jsNarrow(vm, t + at, (cap & ~static_cast<size_t>(3)) - at);
    kfree(t);
    return s;
}
static JsV sumOf(Vm& vm, const Big* a, const Big* b, bool minus) { // a + b, or a - b
    bool negB = (b->a != 0) != minus;
    if ((a->a != 0) == negB) {
        Big* r = newBig(vm, (a->n > b->n ? a->n : b->n) + 1);
        if (vm.thrown) return UNDEF;
        uint64_t c = 0;
        for (uint32_t i = 0; i < r->n; i++) { c += (i < a->n ? a->w[i] : 0ull) + (i < b->n ? b->w[i] : 0ull); r->w[i] = static_cast<uint32_t>(c); c >>= 32; }
        r->a = a->a;
        return tidy(r);
    }
    int k = sizeCompare(a, b);
    if (!k) return of(newBig(vm, 0));
    const Big *x = k > 0 ? a : b, *y = k > 0 ? b : a;
    Big* r = newBig(vm, x->n);
    if (vm.thrown) return UNDEF;
    int64_t c = 0;
    for (uint32_t i = 0; i < x->n; i++) { c += static_cast<int64_t>(x->w[i]) - (i < y->n ? y->w[i] : 0); r->w[i] = static_cast<uint32_t>(c); c >>= 32; }
    r->a = k > 0 ? a->a : negB;
    return tidy(r);
}
static JsV times(Vm& vm, const Big* a, const Big* b) {
    Big* r = newBig(vm, a->n + b->n);
    if (vm.thrown) return UNDEF;
    for (uint32_t i = 0; i < a->n; i++) {
        uint64_t c = 0;
        for (uint32_t k = 0; k < b->n; k++) { c += static_cast<uint64_t>(a->w[i]) * b->w[k] + r->w[i + k]; r->w[i + k] = static_cast<uint32_t>(c); c >>= 32; }
        r->w[i + b->n] = static_cast<uint32_t>(c);
        if (!(i & 255) && vm.tick && a->n > 5000 && vm.tick(vm)) { vm.killed = vm.thrown = true; return UNDEF; }
    }
    r->a = a->a != b->a;
    return tidy(r);
}
static JsV divide(Vm& vm, const Big* a, const Big* b, bool rest) { // Knuth's algorithm D
    if (!b->n) return jsThrow(vm, E_RANGE, "division by zero");
    if (sizeCompare(a, b) < 0) { if (!rest) return of(newBig(vm, 0)); Big* r = newBig(vm, a->n); if (vm.thrown) return UNDEF; memcpy(r->w, a->w, a->n * 4u); r->a = a->a; return tidy(r); }
    if (b->n == 1) {
        Big* q = newBig(vm, a->n);
        if (vm.thrown) return UNDEF;
        memcpy(q->w, a->w, a->n * 4u);
        uint32_t r = divSmall(q->w, q->n, b->w[0]);
        if (!rest) { q->a = a->a != b->a; return tidy(q); }
        Big* k = newBig(vm, 1);
        k->w[0] = r; k->a = a->a;
        return tidy(k);
    }
    int s = __builtin_clz(b->w[b->n - 1]);
    Big *u = newBig(vm, a->n + 1), *v = newBig(vm, b->n), *q = newBig(vm, a->n - b->n + 1);
    if (vm.thrown) return UNDEF;
    uint32_t n = b->n, m = a->n - b->n;
    for (uint32_t i = 0; i < n; i++) v->w[i] = b->w[i] << s | (s && i ? b->w[i - 1] >> (32 - s) : 0);
    for (uint32_t i = 0; i <= a->n; i++) u->w[i] = (i < a->n ? a->w[i] << s : 0) | (s && i ? a->w[i - 1] >> (32 - s) : 0);
    for (uint32_t j = m + 1; j-- > 0;) {
        uint32_t hi = u->w[j + n], lo = u->w[j + n - 1], top = v->w[n - 1], qh, rh;
        uint64_t qhat, rhat;
        if (hi >= top) { qhat = 0xFFFFFFFFull; rhat = static_cast<uint64_t>(lo) + top; }
        else { asm("divl %4" : "=a"(qh), "=d"(rh) : "0"(lo), "1"(hi), "rm"(top) : "cc"); qhat = qh; rhat = rh; }
        while (rhat < 0x100000000ull && qhat * v->w[n - 2] > (rhat << 32 | u->w[j + n - 2])) { qhat--; rhat += top; }
        int64_t borrow = 0;
        uint64_t carry = 0;
        for (uint32_t i = 0; i < n; i++) { carry += qhat * v->w[i]; int64_t t = static_cast<int64_t>(u->w[i + j]) - static_cast<int64_t>(static_cast<uint32_t>(carry)) + borrow; u->w[i + j] = static_cast<uint32_t>(t); borrow = t >> 32; carry >>= 32; }
        int64_t t = static_cast<int64_t>(u->w[j + n]) - static_cast<int64_t>(carry) + borrow;
        u->w[j + n] = static_cast<uint32_t>(t);
        if (t < 0) { qhat--; uint64_t c = 0; for (uint32_t i = 0; i < n; i++) { c += static_cast<uint64_t>(u->w[i + j]) + v->w[i]; u->w[i + j] = static_cast<uint32_t>(c); c >>= 32; } u->w[j + n] += static_cast<uint32_t>(c); }
        q->w[j] = static_cast<uint32_t>(qhat);
        if (!(j & 255) && vm.tick && n > 5000 && vm.tick(vm)) { vm.killed = vm.thrown = true; return UNDEF; }
    }
    if (!rest) { q->a = a->a != b->a; return tidy(q); }
    for (uint32_t i = 0; i < n; i++) u->w[i] = u->w[i] >> s | (s ? u->w[i + 1] << (32 - s) : 0);
    u->n = n;
    u->a = a->a;
    return tidy(u);
}
static JsV shifted(Vm& vm, const Big* a, int64_t by) { // left; negative: right, rounding down
    if (!a->n) return of(newBig(vm, 0));
    if (by >= 0) {
        if (by > 1 << 25) return jsThrow(vm, E_RANGE, "the BigInt is too large");
        uint32_t words = static_cast<uint32_t>(by / 32);
        int bits = static_cast<int>(by % 32);
        Big* r = newBig(vm, a->n + words + 1);
        if (vm.thrown) return UNDEF;
        for (uint32_t i = 0; i <= a->n; i++) r->w[i + words] = (i < a->n ? a->w[i] << bits : 0) | (bits && i ? a->w[i - 1] >> (32 - bits) : 0);
        r->a = a->a;
        return tidy(r);
    }
    by = -by;
    uint64_t words = static_cast<uint64_t>(by) / 32;
    int bits = static_cast<int>(by % 32);
    bool lost = false;
    for (uint32_t i = 0; i < a->n && i < words; i++) lost |= a->w[i] != 0;
    if (words < a->n && bits) lost |= (a->w[words] & ((1u << bits) - 1)) != 0;
    Big* r = newBig(vm, words >= a->n ? 1 : a->n - static_cast<uint32_t>(words) + 1);
    if (vm.thrown) return UNDEF;
    for (uint64_t i = words; i < a->n; i++) r->w[i - words] = a->w[i] >> bits | (bits && i + 1 < a->n ? a->w[i + 1] << (32 - bits) : 0);
    r->a = a->a;
    if (a->a && lost) for (uint32_t i = 0; i < r->n && !++r->w[i]; i++) {}
    return tidy(r);
}
static uint32_t wordOf(const Big* b, uint32_t i, uint32_t& carry) { // of the two's complement; call with rising i, carry = 1 at first
    uint32_t w = i < b->n ? b->w[i] : 0;
    if (!b->a) return w;
    w = ~w + carry;
    carry = carry && !w;
    return w;
}
uint64_t jsBigBits(JsV v) { Big* b = bigOf(v); uint32_t c = 1; uint64_t lo = wordOf(b, 0, c); return lo | static_cast<uint64_t>(wordOf(b, 1, c)) << 32; }
static JsV fromBits(Big* r) { // the top bit is the sign
    if (r->n && r->w[r->n - 1] >> 31) { uint32_t c = 1; for (uint32_t i = 0; i < r->n; i++) { r->w[i] = ~r->w[i] + c; c = c && !r->w[i]; } r->a = 1; }
    return tidy(r);
}
JsV jsBigOp(Vm& vm, Op op, JsV x, JsV y) {
    Big *a = bigOf(x), *b = bigOf(y);
    switch (op) {
        case OP_ADD: return sumOf(vm, a, b, false);
        case OP_SUB: return sumOf(vm, a, b, true);
        case OP_MUL: return times(vm, a, b);
        case OP_DIV: return divide(vm, a, b, false);
        case OP_MOD: return divide(vm, a, b, true);
        case OP_NEG: { Big* r = newBig(vm, a->n); if (vm.thrown) return UNDEF; memcpy(r->w, a->w, a->n * 4u); r->a = !a->a; return tidy(r); }
        case OP_INC: case OP_DEC: case OP_BNOT: {
            Big* one_ = newBig(vm, 1);
            one_->w[0] = 1;
            JsV r = sumOf(vm, a, one_, op == OP_DEC);
            if (op == OP_BNOT && !vm.thrown) r = jsBigOp(vm, OP_NEG, r, r);
            return r;
        }
        case OP_POW: {
            if (b->a) return jsThrow(vm, E_RANGE, "the exponent is negative");
            if (b->n > 1 && (a->n > 1 || (a->n && a->w[0] > 1))) return jsThrow(vm, E_RANGE, "the BigInt is too large");
            uint32_t e = b->n ? b->w[0] : 0;
            Big* r = newBig(vm, 1);
            r->w[0] = 1;
            JsV result = of(r), base = x;
            if (a->n == 1 && a->w[0] == 1) return a->a && e & 1 ? x : result;
            for (; e && !vm.thrown; e >>= 1) { if (e & 1) result = times(vm, bigOf(result), bigOf(base)); if (e > 1 && !vm.thrown) base = times(vm, bigOf(base), bigOf(base)); }
            return result;
        }
        case OP_SHL: case OP_SHR: {
            if (b->n > 1) return (op == OP_SHL) != (b->a != 0) ? jsThrow(vm, E_RANGE, "the BigInt is too large") : shifted(vm, a, -(1ll << 40));
            int64_t by = b->n ? b->w[0] : 0;
            return shifted(vm, a, (op == OP_SHL) != (b->a != 0) ? by : -by);
        }
        case OP_AND: case OP_OR: case OP_XOR: {
            Big* r = newBig(vm, (a->n > b->n ? a->n : b->n) + 1);
            if (vm.thrown) return UNDEF;
            uint32_t ca = 1, cb = 1;
            for (uint32_t i = 0; i < r->n; i++) { uint32_t p = wordOf(a, i, ca), q = wordOf(b, i, cb); r->w[i] = op == OP_AND ? p & q : op == OP_OR ? p | q : p ^ q; }
            return fromBits(r);
        }
        default: return jsThrow(vm, E_TYPE, "BigInt has no unsigned shift");
    }
}
JsV jsBig(Vm& vm, JsV v) {
    v = jsPrimitive(vm, v, 1);
    if (vm.thrown || isBig(v)) return v;
    if (isBool(v)) return jsBigFromDouble(vm, v == TRUE_);
    if (isStr(v)) {
        Buffer b;
        jsText(vm, v, b);
        const char* t = b.text();
        size_t n = b.len;
        while (n && (*t == ' ' || (*t >= 9 && *t <= 13))) { t++; n--; }
        while (n && (t[n - 1] == ' ' || (t[n - 1] >= 9 && t[n - 1] <= 13))) n--;
        bool neg = n && *t == '-';
        if (n > 1 && (*t == '-' || *t == '+')) { t++; n--; }
        int base = n > 2 && *t == '0' ? (t[1] | 32) == 'x' ? 16 : (t[1] | 32) == 'o' ? 8 : (t[1] | 32) == 'b' ? 2 : 10 : 10;
        if (base != 10) { t += 2; n -= 2; }
        JsV r = jsBigFrom(vm, t, n, base);
        b.release();
        if (!isBig(r)) return vm.thrown ? UNDEF : jsThrow(vm, E_SYNTAX, "this text is no whole number");
        if (neg && bigOf(r)->n) bigOf(r)->a = 1;
        return r;
    }
    return jsThrow(vm, E_TYPE, "this cannot become a BigInt");
}
static JsV bigCall(Vm& vm, Args& a) {
    if (a.target != UNDEF) return jsThrow(vm, E_TYPE, "BigInt is not a class");
    JsV v = jsPrimitive(vm, a[0], 1);
    if (vm.thrown) return UNDEF;
    return isNumber(v) ? jsBigFromDouble(vm, numOf(v)) : jsBig(vm, v);
}
static JsV thisBig(Vm& vm, JsV v) { if (isBig(v)) return v; if (isClass(v, O_BIGINT)) return objOf(v)->slot.s[0]; return jsThrow(vm, E_TYPE, "this is not a BigInt"); }
static JsV bigMethod(Vm& vm, Args& a) {
    JsV v = thisBig(vm, a.self);
    if (vm.thrown || a.callee->nat.magic == 1) return v;
    double r = a[0] == UNDEF || a.callee->nat.magic == 2 ? 10 : jsInteger(vm, a[0]);
    if (vm.thrown) return UNDEF;
    if (r < 2 || r > 36) return jsThrow(vm, E_RANGE, "the radix must be from 2 to 36");
    return of(jsBigText(vm, v, static_cast<int>(r)));
}
static JsV bigCut(Vm& vm, Args& a) { // asIntN, asUintN
    double bits = jsInteger(vm, a[0]);
    JsV v = jsBig(vm, a[1]);
    if (vm.thrown) return UNDEF;
    if (bits < 0 || bits > 1 << 25) { if (bits > 0 && !(a.callee->nat.magic && bigOf(v)->a)) return v; return jsThrow(vm, E_RANGE, "invalid number of bits"); }
    uint32_t n = static_cast<uint32_t>(bits);
    if (!n) return of(newBig(vm, 0));
    Big *b = bigOf(v), *r = newBig(vm, n / 32 + 1);
    if (vm.thrown) return UNDEF;
    uint32_t c = 1;
    for (uint32_t i = 0; i < r->n; i++) r->w[i] = wordOf(b, i, c);
    r->w[n / 32] &= (1u << (n % 32)) - 1;
    if (!a.callee->nat.magic && r->w[(n - 1) / 32] >> ((n - 1) % 32) & 1) { r->w[n / 32] |= ~((1u << (n % 32)) - 1); return fromBits(r); }
    return tidy(r);
}

// ---------------------------------------------------------------------------
// Number
// ---------------------------------------------------------------------------
static JsV numberCall(Vm& vm, Args& a) {
    JsV v = ofInt(0);
    if (a.n) { v = jsPrimitive(vm, a[0], 1); if (vm.thrown) return UNDEF; v = isBig(v) ? ofDouble(jsBigToDouble(v)) : ofDouble(jsNumber(vm, v)); if (vm.thrown) return UNDEF; }
    if (a.target == UNDEF) return v;
    Obj* o = jsObject(vm, jsProtoFor(vm, a.target, PR_NUMBER), O_NUMBER);
    o->slot.s[0] = v; o->slot.s[1] = o->slot.s[2] = o->slot.s[3] = UNDEF;
    return of(o);
}
static double thisNumber(Vm& vm, JsV v) { if (isNumber(v)) return numOf(v); if (isClass(v, O_NUMBER)) return numOf(objOf(v)->slot.s[0]); jsThrow(vm, E_TYPE, "this is not a number"); return 0; }
JsV jsLocalNumber(Vm& vm, double d, JsV options); // js_data.cpp
static JsV numberMethod(Vm& vm, Args& a) {
    double d = thisNumber(vm, a.self);
    if (vm.thrown) return UNDEF;
    int which = a.callee->nat.magic; // 0 toString, 1 valueOf, 2 toFixed, 3 toExponential, 4 toPrecision, 5 toLocaleString
    char t[1200];
    if (which == 1) return ofDouble(d);
    if (which == 5) return jsLocalNumber(vm, d, a[1]);
    if (which == 0) {
        double r = a[0] == UNDEF ? 10 : jsInteger(vm, a[0]);
        if (vm.thrown) return UNDEF;
        if (r < 2 || r > 36) return jsThrow(vm, E_RANGE, "the radix must be from 2 to 36");
        if (r == 10) return of(jsString(vm, ofDouble(d)));
        return of(jsNarrow(vm, t, static_cast<size_t>(jsNumberText(d, static_cast<int>(r), t))));
    }
    double n = jsInteger(vm, a[0]);
    if (vm.thrown) return UNDEF;
    if (which == 4 && a[0] == UNDEF) return of(jsString(vm, ofDouble(d)));
    if (d != d || d == INF || d == -INF) return of(jsString(vm, ofDouble(d)));
    if (n < (which == 4 ? 1 : 0) || n > 100) return jsThrow(vm, E_RANGE, "the number of digits must be from %d to 100", which == 4);
    if (which == 2 && (d >= 1e21 || d <= -1e21)) return of(jsString(vm, ofDouble(d)));
    return of(jsNarrow(vm, t, static_cast<size_t>(jsFixed(d, which == 3 && a[0] == UNDEF ? -1 : static_cast<int>(n), which - 2, t))));
}
static JsV numberTest(Vm& vm, Args& a) { // 0 isFinite, 1 isInteger, 2 isNaN, 3 isSafeInteger; +4: the global ones, which convert
    int which = a.callee->nat.magic;
    double d;
    if (which & 4) { d = jsNumber(vm, a[0]); if (vm.thrown) return UNDEF; } else if (!isNumber(a[0])) return FALSE_; else d = numOf(a[0]);
    which &= 3;
    if (which == 2) return ofBool(d != d);
    bool finite = d == d && d != INF && d != -INF;
    if (which == 0) return ofBool(finite);
    return ofBool(finite && jsFloor(d) == d && (which == 1 || (d <= 9007199254740991.0 && d >= -9007199254740991.0)));
}
static bool blankChar(uint16_t c) { return c == ' ' || (c >= 9 && c <= 13) || c == 0xA0 || c == 0xFEFF || c == 0x2028 || c == 0x2029 || c == 0x3000 || (c >= 0x2000 && c <= 0x200A); }
static JsV parseNumberText(Vm& vm, Args& a) { // parseFloat, parseInt
    if (a.callee->nat.magic && isInt(a[0]) && a[1] == UNDEF) return a[0];
    Str* s = jsString(vm, a[0]);
    if (vm.thrown) return UNDEF;
    jsFlat(vm, s);
    int32_t radix = a.callee->nat.magic ? jsInt32(vm, a[1]) : 0;
    if (vm.thrown) return UNDEF;
    uint32_t i = 0;
    while (i < s->n && blankChar(s->at(i))) i++;
    char t[1100];
    size_t n = 0;
    bool neg = i < s->n && s->at(i) == '-';
    if (i < s->n && (s->at(i) == '-' || s->at(i) == '+')) i++;
    for (; i < s->n && n < sizeof(t) - 1; i++) { uint16_t c = s->at(i); if (c > 127) break; t[n++] = static_cast<char>(c); }
    t[n] = '\0';
    double r;
    if (!a.callee->nat.magic) { size_t used; if (n >= 8 && memcmp(t, "Infinity", 8) == 0) r = INF; else r = jsReadNumber(t, n, &used); return ofDouble(neg ? -r : r); }
    size_t k = 0;
    if ((radix == 0 || radix == 16) && n >= 2 && t[0] == '0' && (t[1] | 32) == 'x') { k = 2; radix = 16; }
    if (!radix) radix = 10;
    if (radix < 2 || radix > 36) return ofDouble(NOT);
    size_t from = k;
    r = 0;
    for (; k < n; k++) { int d = t[k] >= '0' && t[k] <= '9' ? t[k] - '0' : (t[k] | 32) >= 'a' && (t[k] | 32) <= 'z' ? (t[k] | 32) - 'a' + 10 : 99; if (d >= radix) break; r = r * radix + d; }
    if (k == from) return ofDouble(NOT);
    if (radix == 10 && r >= 9007199254740992.0) { size_t used; r = jsReadNumber(t + from, k - from, &used); }
    return ofDouble(neg ? -r : r);
}

void jsLibNumber(Vm& vm) {
    Obj* g = vm.global;
    Obj* m = jsObject(vm);
    jsDefine(vm, g, keyOf(jsAtom(vm, "Math")), of(m), P_METHOD);
    for (int i = 0; i <= M_TRUNC; i++) jsMethod(vm, m, ONES[i], mathOne, 1, i);
    static const char* const MORE[] = {"max", "min", "pow", "atan2", "imul", "hypot", "random"};
    for (int i = 0; i < 7; i++) jsMethod(vm, m, MORE[i], mathMore, i == 6 ? 0 : 2, i);
    static const struct { const char* name; double v; } C[] = {{"PI", 3.141592653589793}, {"E", 2.718281828459045}, {"LN2", 0.6931471805599453}, {"LN10", 2.302585092994046}, {"LOG2E", 1.4426950408889634}, {"LOG10E", 0.4342944819032518}, {"SQRT2", 1.4142135623730951}, {"SQRT1_2", 0.7071067811865476}};
    for (auto& c : C) jsDefine(vm, m, keyOf(jsAtom(vm, c.name)), ofDouble(c.v), 0);
    jsDefine(vm, m, of(vm.sym.toStringTag_), of(jsAtom(vm, "Math")), P_CONFIG);

    Obj* n = jsMethod(vm, g, "Number", numberCall, 1);
    n->b |= OF_NEW;
    Obj* p = vm.protos[PR_NUMBER];
    p->a = O_NUMBER; p->slot.s[0] = ofInt(0); p->slot.s[1] = p->slot.s[2] = p->slot.s[3] = UNDEF;
    jsDefine(vm, n, of(vm.at.prototype_), of(p), 0);
    jsDefine(vm, p, of(vm.at.constructor_), of(n), P_METHOD);
    static const char* const NM[] = {"toString", "valueOf", "toFixed", "toExponential", "toPrecision", "toLocaleString"};
    for (int i = 0; i < 6; i++) jsMethod(vm, p, NM[i], numberMethod, i == 1 || i == 5 ? 0 : 1, i);
    static const char* const NT[] = {"isFinite", "isInteger", "isNaN", "isSafeInteger"};
    for (int i = 0; i < 4; i++) jsMethod(vm, n, NT[i], numberTest, 1, i);
    jsMethod(vm, g, "isFinite", numberTest, 1, 4);
    jsMethod(vm, g, "isNaN", numberTest, 1, 6);
    for (int i = 0; i < 2; i++) { const char* name = i ? "parseInt" : "parseFloat"; Obj* f = jsMethod(vm, g, name, parseNumberText, i + 1, i); jsDefine(vm, n, keyOf(jsAtom(vm, name)), of(f), P_METHOD); }
    static const struct { const char* name; double v; } K[] = {{"MAX_SAFE_INTEGER", 9007199254740991.0}, {"MIN_SAFE_INTEGER", -9007199254740991.0}, {"MAX_VALUE", 1.7976931348623157e308}, {"MIN_VALUE", 5e-324}, {"EPSILON", 2.220446049250313e-16}, {"POSITIVE_INFINITY", INF}, {"NEGATIVE_INFINITY", -INF}, {"NaN", NOT}};
    for (auto& c : K) jsDefine(vm, n, keyOf(jsAtom(vm, c.name)), ofDouble(c.v), 0);
    jsDefine(vm, g, keyOf(jsAtom(vm, "NaN")), ofDouble(NOT), 0);
    jsDefine(vm, g, keyOf(jsAtom(vm, "Infinity")), ofDouble(INF), 0);

    Obj* b = jsMethod(vm, g, "BigInt", bigCall, 1);
    b->b |= OF_NEW; // only to say so itself
    p = vm.protos[PR_BIGINT];
    jsDefine(vm, b, of(vm.at.prototype_), of(p), 0);
    jsDefine(vm, p, of(vm.at.constructor_), of(b), P_METHOD);
    jsMethod(vm, p, "toString", bigMethod, 0, 0);
    jsMethod(vm, p, "valueOf", bigMethod, 0, 1);
    jsMethod(vm, p, "toLocaleString", bigMethod, 0, 2);
    jsDefine(vm, p, of(vm.sym.toStringTag_), of(jsAtom(vm, "BigInt")), P_CONFIG);
    jsMethod(vm, b, "asIntN", bigCut, 2, 0);
    jsMethod(vm, b, "asUintN", bigCut, 2, 1);
}
