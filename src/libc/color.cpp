#include <page.hpp>
#include <js.hpp>
#include <string.hpp>

// The colours of newer style sheets: oklch(), oklab(), lch(), lab(), hwb(), color(), color-mix(), rgb(from ...)
// and calc() inside any of them. Everything passes through sRGB with 1 as white; what does not fit is cut off at the end.

namespace {
struct Text { const char* t; size_t n; };
enum Space { S_RGB, S_LINEAR, S_P3, S_XYZ, S_OKLAB, S_OKLCH, S_LAB, S_LCH, S_HSL, S_HWB, SPACES };
const double PI = 3.14159265358979323846;
int g_deep;

char low(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }
bool blank(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }
bool letter(char c) { c = low(c); return (c >= 'a' && c <= 'z') || c == '-' || (c >= '0' && c <= '9'); }
bool starts(Text x, const char* w) { size_t i = 0; for (; w[i]; i++) if (i >= x.n || low(x.t[i]) != w[i]) return false; return true; }
bool same(Text x, const char* w) { return starts(x, w) && strlen(w) == x.n; }
Text trim(Text x) { while (x.n && blank(*x.t)) { x.t++; x.n--; } while (x.n && blank(x.t[x.n - 1])) x.n--; return x; }
double within(double v, double a, double b) { return v < a ? a : v > b ? b : v; }

double root3(double x) {
    if (x == 0) return 0;
    const double a = x < 0 ? -x : x;
    double r = jsPow(a, 1.0 / 3);
    return x < 0 ? -r : r;
}
double wave(double x) { // sine
    x -= jsFloor(x / (2 * PI) + 0.5) * 2 * PI;
    if (x > PI / 2) x = PI - x; else if (x < -PI / 2) x = -PI - x;
    double sum = x, part = x;
    for (int i = 1; i < 10; i++) { part *= -x * x / ((2 * i) * (2 * i + 1)); sum += part; }
    return sum;
}
double angleOf(double y, double x) { // in degrees, 0 to 360
    const double ax = x < 0 ? -x : x, ay = y < 0 ? -y : y;
    if (ax < 1e-9 && ay < 1e-9) return 0;
    double q = ax > ay ? ay / ax : ax / ay, r = 0;
    int halved = 0;
    for (; q > 0.1 && halved < 6; halved++) q = q / (1 + jsPow(1 + q * q, 0.5));
    double part = q;
    for (int i = 0; i < 8; i++) { r += part / (2 * i + 1); part *= -q * q; }
    r *= 1 << halved;
    if (ay >= ax) r = PI / 2 - r;
    if (x < 0) r = PI - r;
    if (y < 0) r = 2 * PI - r;
    return r * 180 / PI;
}
double straight(double v) { const double a = v < 0 ? -v : v, r = a <= 0.04045 ? a / 12.92 : jsPow((a + 0.055) / 1.055, 2.4); return v < 0 ? -r : r; }
double curved(double v) { const double a = v < 0 ? -v : v, r = a <= 0.0031308 ? a * 12.92 : 1.055 * jsPow(a, 1 / 2.4) - 0.055; return v < 0 ? -r : r; }
void times(const double m[9], double v[3]) {
    const double a = v[0], b = v[1], c = v[2];
    for (int i = 0; i < 3; i++) v[i] = m[i * 3] * a + m[i * 3 + 1] * b + m[i * 3 + 2] * c;
}
const double RGB_XYZ[9] = {0.41239079926595934, 0.357584339383878, 0.1804807884018343, 0.21263900587151027, 0.715168678767756, 0.07219231536073371, 0.01933081871559182, 0.11919477979462598, 0.9505321522496607};
const double XYZ_RGB[9] = {3.2409699419045226, -1.537383177570094, -0.4986107602930034, -0.9692436362808796, 1.8759675015077202, 0.04155505740717559, 0.05563007969699366, -0.20397695888897652, 1.0569715142428786};
const double P3_XYZ[9] = {0.4865709486482162, 0.26566769316909306, 0.1982172852343625, 0.2289745640697488, 0.6917385218365064, 0.079286914093745, 0, 0.04511338185890264, 1.043944368900976};
const double XYZ_P3[9] = {2.493496911941425, -0.9313836179191239, -0.40271078445071684, -0.8294889695615747, 1.7626640603183463, 0.023624685841943577, 0.03584583024378447, -0.07617238926804182, 0.9568845240076872};
const double TO_D50[9] = {1.0479298208405488, 0.022946793341019088, -0.05019222954313557, 0.029627815688159344, 0.990434484573249, -0.01707382502938514, -0.009243058152591178, 0.015055144896577895, 0.7518742899580008};
const double TO_D65[9] = {0.9554734527042182, -0.023098536874261423, 0.0632593086610217, -0.028369706963208136, 1.0099954580058226, 0.021041398966943008, 0.012314001688319899, -0.020507696433477912, 1.3303659366080753};
const double RGB_LMS[9] = {0.4122214708, 0.5363325363, 0.0514459929, 0.2119034982, 0.6806995451, 0.1073969566, 0.0883024619, 0.2817188376, 0.6299787005};
const double LMS_RGB[9] = {4.0767416621, -3.3077115913, 0.2309699292, -1.2684380046, 2.6097574011, -0.3413193965, -0.0041960863, -0.7034186147, 1.7076147010};
const double LMS_OK[9] = {0.2104542553, 0.7936177850, -0.0040720468, 1.9779984951, -2.4285922050, 0.4505937099, 0.0259040371, 0.7827717662, -0.8086757660};
const double OK_LMS[9] = {1, 0.3963377774, 0.2158037573, 1, -0.1055613458, -0.0638541728, 1, -0.0894841775, -1.2914855480};
const double WHITE50[3] = {0.9642956764295677, 1, 0.8251046025104602};

void polar(double v[3]) { const double a = v[1], b = v[2]; v[1] = jsPow(a * a + b * b, 0.5); v[2] = angleOf(b, a); }
void flat(double v[3]) { const double c = v[1], h = v[2] * PI / 180; v[1] = c * wave(h + PI / 2); v[2] = c * wave(h); }

void fromRgb(Space s, double v[3]) {
    if (s == S_RGB) return;
    if (s == S_HSL || s == S_HWB) {
        const double r = v[0], g = v[1], b = v[2], hi = r > g ? r > b ? r : b : g > b ? g : b, lo = r < g ? r < b ? r : b : g < b ? g : b, d = hi - lo, l = (hi + lo) / 2;
        double h = d < 1e-9 ? 0 : hi == r ? (g - b) / d : hi == g ? (b - r) / d + 2 : (r - g) / d + 4;
        if (h < 0) h += 6;
        v[0] = h * 60;
        if (s == S_HSL) { const double room = l < 0.5 ? 2 * l : 2 - 2 * l; v[1] = d < 1e-9 || room < 1e-9 ? 0 : d / room * 100; v[2] = l * 100; }
        else { v[1] = lo * 100; v[2] = (1 - hi) * 100; }
        return;
    }
    for (int i = 0; i < 3; i++) v[i] = straight(v[i]);
    switch (s) {
        case S_P3: times(RGB_XYZ, v); times(XYZ_P3, v); for (int i = 0; i < 3; i++) v[i] = curved(v[i]); break;
        case S_XYZ: times(RGB_XYZ, v); break;
        case S_OKLAB: case S_OKLCH:
            times(RGB_LMS, v);
            for (int i = 0; i < 3; i++) v[i] = root3(v[i]);
            times(LMS_OK, v);
            if (s == S_OKLCH) polar(v);
            break;
        case S_LAB: case S_LCH: {
            times(RGB_XYZ, v);
            times(TO_D50, v);
            for (int i = 0; i < 3; i++) { const double q = v[i] / WHITE50[i]; v[i] = q > 216.0 / 24389 ? root3(q) : (24389.0 / 27 * q + 16) / 116; }
            const double x = v[0], y = v[1], z = v[2];
            v[0] = 116 * y - 16; v[1] = 500 * (x - y); v[2] = 200 * (y - z);
            if (s == S_LCH) polar(v);
            break;
        }
        default: break;
    }
}
void toRgb(Space s, double v[3]) {
    if (s == S_RGB) return;
    if (s == S_HSL || s == S_HWB) {
        double h = v[0] / 60, a = within(v[1] / 100, 0, 1), b = within(v[2] / 100, 0, 1), chroma, least;
        h -= jsFloor(h / 6) * 6;
        if (s == S_HSL) { chroma = (b < 0.5 ? 2 * b : 2 - 2 * b) * a; least = b - chroma / 2; }
        else { if (a + b > 1) { const double sum = a + b; a /= sum; b /= sum; } least = a; chroma = 1 - a - b; }
        for (int i = 0; i < 3; i++) { double k = h - (i == 0 ? 0 : i == 1 ? 2 : 4); if (k < -3) k += 6; if (k > 3) k -= 6; if (k < 0) k = -k; v[i] = least + chroma * within(2 - k, 0, 1); }
        return;
    }
    switch (s) {
        case S_P3: for (int i = 0; i < 3; i++) v[i] = straight(v[i]); times(P3_XYZ, v); times(XYZ_RGB, v); break;
        case S_XYZ: times(XYZ_RGB, v); break;
        case S_OKLAB: case S_OKLCH:
            if (s == S_OKLCH) flat(v);
            times(OK_LMS, v);
            for (int i = 0; i < 3; i++) v[i] = v[i] * v[i] * v[i];
            times(LMS_RGB, v);
            break;
        case S_LAB: case S_LCH: {
            if (s == S_LCH) flat(v);
            const double y = (v[0] + 16) / 116, f[3] = {y + v[1] / 500, y, y - v[2] / 200};
            for (int i = 0; i < 3; i++) { const double c = f[i] * f[i] * f[i]; v[i] = (c > 216.0 / 24389 ? c : (116 * f[i] - 16) * 27 / 24389) * WHITE50[i]; }
            times(TO_D65, v);
            times(XYZ_RGB, v);
            break;
        }
        default: break;
    }
    for (int i = 0; i < 3; i++) v[i] = curved(v[i]);
}

// One value: a number, a percentage, an angle, `none`, a channel of the colour it starts from, or calc() of those.
struct Reader {
    Text x;
    size_t i;
    const char* names;     // one letter for each channel of the colour it starts from, or null
    const double* from;    // those channels and the opacity
    double whole;          // what 100% is here
    bool bad;
    int deep;
    void skip() { while (i < x.n && blank(x.t[i])) i++; }
    double one() {
        skip();
        if (i >= x.n || ++deep > 12) { bad = true; return 0; }
        double v = 0;
        const char c = x.t[i];
        if (c == '(' || starts({x.t + i, x.n - i}, "calc(")) {
            i += c == '(' ? 1 : 5;
            v = sum();
            skip();
            if (i < x.n && x.t[i] == ')') i++; else bad = true;
        } else if ((c >= '0' && c <= '9') || c == '.' || c == '-' || c == '+') {
            const bool minus = c == '-';
            if (c == '-' || c == '+') i++;
            double each = 1;
            bool any = false;
            for (; i < x.n && x.t[i] >= '0' && x.t[i] <= '9'; i++) { v = v * 10 + (x.t[i] - '0'); any = true; }
            if (i < x.n && x.t[i] == '.') for (i++; i < x.n && x.t[i] >= '0' && x.t[i] <= '9'; i++) { each /= 10; v += each * (x.t[i] - '0'); any = true; }
            if (!any) bad = true;
            if (i + 1 < x.n && low(x.t[i]) == 'e' && ((x.t[i + 1] >= '0' && x.t[i + 1] <= '9') || x.t[i + 1] == '-' || x.t[i + 1] == '+')) {
                const bool less = x.t[++i] == '-';
                if (less || x.t[i] == '+') i++;
                int e = 0;
                for (; i < x.n && x.t[i] >= '0' && x.t[i] <= '9'; i++) if (e < 300) e = e * 10 + (x.t[i] - '0');
                v *= jsPow(10, less ? -e : e);
            }
            if (minus) v = -v;
            if (i < x.n && x.t[i] == '%') { i++; v = v / 100 * whole; }
            else {
                size_t k = i;
                while (k < x.n && letter(x.t[k]) && x.t[k] != '-') k++;
                const Text unit = {x.t + i, k - i};
                if (same(unit, "turn")) v *= 360; else if (same(unit, "rad")) v *= 180 / PI; else if (same(unit, "grad")) v *= 0.9; else if (unit.n && !same(unit, "deg")) bad = true;
                i = k;
            }
        } else {
            size_t k = i;
            while (k < x.n && letter(x.t[k])) k++;
            const Text word = {x.t + i, k - i};
            i = k;
            if (same(word, "none")) v = 0;
            else if (same(word, "pi")) v = PI;
            else if (from && same(word, "alpha")) v = from[3];
            else {
                int at = -1;
                if (from && word.n == 1) for (int m = 0; m < 3; m++) if (names[m] == low(*word.t)) at = m;
                if (at < 0) bad = true; else v = from[at];
            }
        }
        deep--;
        return v;
    }
    double product() {
        double v = one();
        for (skip(); !bad && i < x.n && (x.t[i] == '*' || x.t[i] == '/'); skip()) { const bool by = x.t[i++] == '*'; const double w = one(); if (by) v *= w; else if (w != 0) v /= w; else bad = true; }
        return v;
    }
    double sum() {
        double v = product();
        for (skip(); !bad && i < x.n && (x.t[i] == '+' || x.t[i] == '-'); skip()) { const bool plus = x.t[i++] == '+'; const double w = product(); v = plus ? v + w : v - w; }
        return v;
    }
};
bool partOf(Text& rest, char separator, Text* part) { // up to a separator (0: blanks) outside brackets
    rest = trim(rest);
    if (!rest.n) return false;
    size_t i = 0;
    int deep = 0;
    for (; i < rest.n; i++) {
        const char c = rest.t[i];
        if (c == '(') deep++; else if (c == ')') deep--; else if (deep <= 0 && (separator ? c == separator : blank(c))) break;
    }
    *part = trim({rest.t, i});
    const size_t used = i < rest.n ? i + 1 : i;
    rest = {rest.t + used, rest.n - used};
    return true;
}
bool wide(Text t, uint32_t current, double v[4]);

bool mixed(Text in, uint32_t current, double out[4]) { // in oklab, red 30%, blue
    Text how, side[2], word;
    if (!partOf(in, ',', &how) || !partOf(in, ',', &side[0]) || !partOf(in, ',', &side[1])) return false;
    if (!partOf(how, 0, &word) || !same(word, "in") || !partOf(how, 0, &word)) return false;
    static const struct { const char* name; Space s; } NAMES[] = {{"srgb", S_RGB}, {"srgb-linear", S_LINEAR}, {"display-p3", S_P3}, {"xyz", S_XYZ}, {"xyz-d65", S_XYZ}, {"xyz-d50", S_XYZ}, {"oklab", S_OKLAB}, {"oklch", S_OKLCH}, {"lab", S_LAB}, {"lch", S_LCH}, {"hsl", S_HSL}, {"hwb", S_HWB}};
    Space s = SPACES;
    for (const auto& k : NAMES) if (same(word, k.name)) s = k.s;
    if (s == SPACES) return false;
    const bool longer = partOf(how, 0, &word) && same(word, "longer");
    double v[2][4], part[2] = {-1, -1};
    for (int i = 0; i < 2; i++) {
        Text rest = side[i], piece, colour = {nullptr, 0};
        while (partOf(rest, 0, &piece)) {
            const bool number = (*piece.t >= '0' && *piece.t <= '9') || *piece.t == '.' || *piece.t == '+' || *piece.t == '-' || starts(piece, "calc(");
            if (!number) { if (colour.t) return false; colour = piece; continue; }
            Reader r = {piece, 0, nullptr, nullptr, 1, false, 0};
            part[i] = within(r.sum(), 0, 1);
            if (r.bad) return false;
        }
        if (!colour.t || !wide(colour, current, v[i])) return false;
        fromRgb(s, v[i]);
    }
    if (part[0] < 0 && part[1] < 0) part[0] = part[1] = 0.5;
    else if (part[0] < 0) part[0] = 1 - part[1];
    else if (part[1] < 0) part[1] = 1 - part[0];
    const double all = part[0] + part[1];
    if (all <= 0) return false;
    const double a = part[0] / all, b = part[1] / all;
    const int hue = s == S_HSL || s == S_HWB ? 0 : s == S_OKLCH || s == S_LCH ? 2 : -1;
    if (hue >= 0) { // a grey has no hue of its own
        auto grey = [&](const double* c) { return c[3] <= 0 || (s == S_HWB ? c[1] + c[2] > 99.99 : c[1] < (s == S_OKLCH ? 0.0004 : 0.02)); };
        if (grey(v[0])) v[0][hue] = v[1][hue]; else if (grey(v[1])) v[1][hue] = v[0][hue];
        double way = v[1][hue] - v[0][hue];
        if (longer ? way > 0 && way < 180 : way > 180) v[1][hue] -= 360; else if (longer ? way > -180 && way <= 0 : way < -180) v[1][hue] += 360;
    }
    out[3] = v[0][3] * a + v[1][3] * b;
    for (int i = 0; i < 3; i++) out[i] = i == hue ? v[0][i] * a + v[1][i] * b : out[3] > 0 ? (v[0][i] * v[0][3] * a + v[1][i] * v[1][3] * b) / out[3] : 0;
    toRgb(s, out);
    if (all < 1) out[3] *= all;
    return true;
}
bool wide(Text t, uint32_t current, double v[4]) {
    t = trim(t);
    size_t open = 0;
    while (open < t.n && t.t[open] != '(') open++;
    const Text name = {t.t, open};
    static const struct { const char *name, *channels; Space s; double whole[3]; } KINDS[] = {
        {"rgb", "rgb", S_RGB, {255, 255, 255}}, {"rgba", "rgb", S_RGB, {255, 255, 255}}, {"hsl", "hsl", S_HSL, {360, 100, 100}}, {"hsla", "hsl", S_HSL, {360, 100, 100}}, {"hwb", "hwb", S_HWB, {360, 100, 100}},
        {"oklab", "lab", S_OKLAB, {1, 0.4, 0.4}}, {"oklch", "lch", S_OKLCH, {1, 0.4, 360}}, {"lab", "lab", S_LAB, {100, 125, 125}}, {"lch", "lch", S_LCH, {100, 150, 360}}, {"color", "rgb", S_RGB, {1, 1, 1}}};
    const bool mix = same(name, "color-mix");
    int kind = -1;
    for (int i = 0; i < 10; i++) if (same(name, KINDS[i].name)) kind = i;
    if (open >= t.n || t.t[t.n - 1] != ')' || (kind < 0 && !mix)) { // names, #abc and the like
        uint32_t c;
        if (t.n && t.t[t.n - 1] == ')' && !same(name, "light-dark")) return false; // cssColor() would ask here again
        if (!cssColor(t.t, t.n, current, &c)) return false;
        v[0] = (c >> 16 & 255) / 255.0; v[1] = (c >> 8 & 255) / 255.0; v[2] = (c & 255) / 255.0; v[3] = (c >> 24) / 255.0;
        return true;
    }
    if (g_deep > 6) return false;
    Text in = trim({t.t + open + 1, t.n - open - 2}), word;
    g_deep++;
    bool ok = true;
    if (mix) ok = mixed(in, current, v);
    else {
        Space s = KINDS[kind].s;
        double from[4];
        bool relative = false;
        if (starts(in, "from") && in.n > 4 && blank(in.t[4])) {
            in = {in.t + 4, in.n - 4};
            relative = partOf(in, 0, &word) && wide(word, current, from);
            ok = relative;
        }
        const char* channels = KINDS[kind].channels;
        if (ok && kind == 9) {
            ok = partOf(in, 0, &word);
            if (same(word, "srgb-linear")) s = S_LINEAR; else if (same(word, "display-p3")) s = S_P3; else if (starts(word, "xyz")) { s = S_XYZ; channels = "xyz"; }
        }
        if (relative) { fromRgb(s, from); if (s == S_RGB && kind < 9) for (int i = 0; i < 3; i++) from[i] *= 255; }
        Reader r = {in, 0, channels, relative ? from : nullptr, 1, false, 0};
        v[3] = relative ? from[3] : 1;
        for (int i = 0; i < 4 && ok; i++) {
            r.skip();
            while (r.i < in.n && (in.t[r.i] == ',' || in.t[r.i] == '/')) { r.i++; r.skip(); }
            if (r.i >= in.n) { ok = i == 3; break; }
            r.whole = i < 3 ? KINDS[kind].whole[i] : 1;
            v[i] = r.one();
            ok = !r.bad;
        }
        r.skip();
        if (r.i < in.n) ok = false;
        if (ok) {
            if (s == S_RGB && kind < 9) for (int i = 0; i < 3; i++) v[i] = v[i] / 255;
            if (s == S_OKLAB || s == S_OKLCH) v[0] = within(v[0], 0, 1); else if (s == S_LAB || s == S_LCH) v[0] = within(v[0], 0, 100);
            if ((s == S_OKLCH || s == S_LCH) && v[1] < 0) v[1] = 0;
            v[3] = within(v[3], 0, 1);
            toRgb(s, v);
        }
    }
    g_deep--;
    return ok;
}
} // namespace

bool cssWideColor(const char* t, size_t n, uint32_t current, uint32_t* out) {
    double v[4];
    if (!wide({t, n}, current, v)) return false;
    uint32_t c = 0;
    static const int AT[4] = {16, 8, 0, 24};
    for (int i = 0; i < 4; i++) c |= static_cast<uint32_t>(within(v[i], 0, 1) * 255 + 0.5) << AT[i];
    *out = c;
    return true;
}
