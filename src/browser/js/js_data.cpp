// Date, raw memory (ArrayBuffer, typed arrays, DataView) and a small Intl.
// The clock is always shown in UTC and in American English: every page sees the same.
#include <js.hpp>
#include <string.hpp>
#include <text.hpp>
#include "js_text.hpp"

#define FN []([[maybe_unused]] Vm& vm, [[maybe_unused]] Args& a) -> JsV
#define TRY(x) x; if (vm.thrown) return UNDEF
Obj* jsClass(Vm& vm, const char* name, Native f, int length, Proto proto);
void jsTag(Vm& vm, Obj* o, const char* name);
bool jsSort(Vm& vm, JsV* v, uint32_t n, JsV f);
int jsCollate(const Str* s, const Str* t, bool numeric, bool base);
static const double NOT = __builtin_nan("");
static JsV text(Vm& vm, const char* t) { return of(jsUtf8(vm, t, strlen(t))); }

// ---------------------------------------------------------------------------
// Date
// ---------------------------------------------------------------------------
static const char* const MONTH_NAMES[] = {"January", "February", "March", "April", "May", "June", "July", "August", "September", "October", "November", "December"};
static const char* const DAY_NAMES[] = {"Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"};
struct When { int64_t year; int month, day, hour, minute, second, ms, week; };
static int64_t daysOf(int64_t y, int64_t m) { // from 1970 to the first of a month, m from 0
    y += m / 12; m %= 12; if (m < 0) { m += 12; y--; }
    m++;
    if (m <= 2) y--;
    int64_t era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400, doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}
static When whenOf(double t) {
    int64_t ms = static_cast<int64_t>(t), day = ms / 86400000, r = ms % 86400000;
    if (r < 0) { r += 86400000; day--; }
    When w;
    w.hour = static_cast<int>(r / 3600000); w.minute = static_cast<int>(r / 60000 % 60); w.second = static_cast<int>(r / 1000 % 60); w.ms = static_cast<int>(r % 1000);
    w.week = static_cast<int>(((day + 4) % 7 + 7) % 7);
    int64_t z = day + 719468, era = (z >= 0 ? z : z - 146096) / 146097, doe = z - era * 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    w.day = static_cast<int>(doy - (153 * mp + 2) / 5 + 1);
    w.month = static_cast<int>(mp < 10 ? mp + 2 : mp - 10);
    w.year = yoe + era * 400 + (w.month <= 1 ? 1 : 0);
    return w;
}
static double clip(double t) { return t >= -8.64e15 && t <= 8.64e15 ? static_cast<double>(static_cast<int64_t>(t)) : NOT; }
static double make(const double* f) { // year month day hour minute second ms
    for (int i = 0; i < 7; i++) if (!(f[i] > -1e15 && f[i] < 1e15)) return NOT;
    if (f[0] < -400000 || f[0] > 400000 || f[1] < -5e6 || f[1] > 5e6) return NOT;
    double r = (static_cast<double>(daysOf(static_cast<int64_t>(f[0]), static_cast<int64_t>(f[1]))) + static_cast<double>(static_cast<int64_t>(f[2])) - 1) * 86400000.0;
    return clip(r + static_cast<double>(static_cast<int64_t>(f[3])) * 3600000.0 + static_cast<double>(static_cast<int64_t>(f[4])) * 60000.0 + static_cast<double>(static_cast<int64_t>(f[5])) * 1000.0 + static_cast<double>(static_cast<int64_t>(f[6])));
}
static double parseDate(const char* t) {
    auto digit = [](char c) { return c >= '0' && c <= '9'; };
    const char* p = t;
    while (*p == ' ') p++;
    // 2024-05-06T07:08:09.123Z and its shorter forms
    const char* q = p;
    int sign = 1, need = 4;
    if (*q == '+' || *q == '-') { sign = *q == '-' ? -1 : 1; need = 6; q++; }
    int n = 0;
    double f[7] = {0, 0, 1, 0, 0, 0, 0};
    while (digit(q[n])) n++;
    if (n == need && (q[n] == '-' || !q[n] || q[n] == 'T')) {
        auto take = [&](int k, double* v) { *v = 0; for (int i = 0; i < k; i++) { if (!digit(*q)) return false; *v = *v * 10 + (*q++ - '0'); } return true; };
        bool ok = take(need, &f[0]);
        f[0] *= sign;
        if (ok && *q == '-') { q++; ok = take(digit(q[1]) ? 2 : 1, &f[1]); f[1]--; if (ok && *q == '-') { q++; ok = take(digit(q[1]) ? 2 : 1, &f[2]); } }
        double zone = 0;
        if (ok && (*q == 'T' || *q == 't' || (*q == ' ' && digit(q[1])))) {
            q++;
            ok = take(digit(q[1]) ? 2 : 1, &f[3]) && *q == ':';
            if (ok) { q++; ok = take(2, &f[4]); }
            if (ok && *q == ':') { q++; ok = take(2, &f[5]); if (ok && (*q == '.' || *q == ',')) { q++; double by = 100; if (!digit(*q)) ok = false; while (digit(*q)) { f[6] += (*q++ - '0') * by; by /= 10; } f[6] = static_cast<int>(f[6] + 1e-6); } }
            while (*q == ' ') q++;
            if (ok && (*q == 'Z' || *q == 'z')) q++;
            else if (ok && (*q == '+' || *q == '-')) { int s = *q++ == '-' ? -1 : 1; double h = 0, m = 0; ok = take(2, &h); if (*q == ':') q++; if (ok && digit(*q)) ok = take(2, &m); zone = s * (h * 60 + m); }
        }
        if (ok && !*q) return f[1] < 0 || f[1] > 11 || f[2] < 1 || f[2] > 31 || f[3] > 24 || f[4] > 59 || f[5] > 59 ? NOT : make(f) - zone * 60000;
    }
    // Anything else: words and numbers in the usual orders
    int month = -1, numbers = 0, zone = 0;
    double num[3] = {};
    bool time = false, pm = false, am = false, first4 = false;
    f[1] = f[2] = 0;
    while (*p) {
        if (*p == '(') { while (*p && *p != ')') p++; if (*p) p++; continue; }
        if ((*p | 32) >= 'a' && (*p | 32) <= 'z') {
            char w[12];
            size_t k = 0;
            while ((*p | 32) >= 'a' && (*p | 32) <= 'z') { if (k < 11) w[k++] = static_cast<char>(*p | 32); p++; }
            w[k] = '\0';
            if (k >= 3) for (int i = 0; i < 12; i++) if ((MONTH_NAMES[i][0] | 32) == w[0] && MONTH_NAMES[i][1] == w[1] && MONTH_NAMES[i][2] == w[2]) month = i;
            if (strcmp(w, "pm") == 0) pm = true;
            else if (strcmp(w, "am") == 0) am = true;
            else if (strcmp(w, "est") == 0) zone = -300; else if (strcmp(w, "edt") == 0 || strcmp(w, "cst") == 0) zone = w[0] == 'e' ? -240 : -360; else if (strcmp(w, "pst") == 0) zone = -480; else if (strcmp(w, "pdt") == 0) zone = -420;
            if (*p == '.') p++;
            continue;
        }
        if (digit(*p)) {
            double v = 0;
            const char* s = p;
            while (digit(*p)) v = v * 10 + (*p++ - '0');
            if (*p == ':' && !time) {
                time = true;
                f[3] = v;
                p++;
                f[4] = 0;
                while (digit(*p)) f[4] = f[4] * 10 + (*p++ - '0');
                if (*p == ':') { p++; while (digit(*p)) f[5] = f[5] * 10 + (*p++ - '0'); if (*p == '.') { p++; double by = 100; while (digit(*p)) { f[6] += (*p++ - '0') * by; by /= 10; } } }
            } else { if (numbers == 3) return NOT; if (!numbers) first4 = p - s >= 3; num[numbers++] = v; }
            continue;
        }
        if ((*p == '+' || *p == '-') && time && digit(p[1])) { int s = *p++ == '-' ? -1 : 1, v = 0, k = 0; while (digit(*p)) { v = v * 10 + (*p++ - '0'); k++; } if (k <= 2) { v *= 100; if (*p == ':') { p++; int m = 0; while (digit(*p)) m = m * 10 + (*p++ - '0'); v += m; } } zone = s * (v / 100 * 60 + v % 100); continue; }
        p++;
    }
    if (month >= 0) { if (numbers == 0) return NOT; f[1] = month; if (numbers == 1) { f[2] = num[0] > 31 ? 1 : num[0]; f[0] = num[0] > 31 ? num[0] : 2001; } else { bool y = num[0] > 31; f[2] = y ? num[1] : num[0]; f[0] = y ? num[0] : num[1]; } }
    else if (numbers == 3) { if (first4) { f[0] = num[0]; f[1] = num[1] - 1; f[2] = num[2]; } else { f[1] = num[0] - 1; f[2] = num[1]; f[0] = num[2]; } }
    else if (numbers == 2) { f[1] = num[0] - 1; f[2] = num[1]; f[0] = 2001; }
    else return NOT;
    if (f[0] < 50) f[0] += 2000; else if (f[0] < 100) f[0] += 1900;
    if (pm && f[3] < 12) f[3] += 12;
    if (am && f[3] == 12) f[3] = 0;
    if (f[1] > 11 || f[1] < 0 || f[2] < 1 || f[2] > 31 || f[3] > 24 || f[4] > 59 || f[5] > 59) return NOT;
    return make(f) - zone * 60000.0;
}
static double parseV(Vm& vm, JsV v) { Buffer b; jsText(vm, v, b); double d = b.len > 200 ? NOT : parseDate(b.text()); b.release(); return d; }
static JsV dateText(Vm& vm, double t, int how) { // 0 all, 1 date, 2 time, 3 ISO, 4 UTC
    if (t != t) return how == 3 ? jsThrow(vm, E_RANGE, "invalid date") : text(vm, "Invalid Date");
    When w = whenOf(t);
    char b[80];
    int y = static_cast<int>(w.year < 0 ? -w.year : w.year);
    if (how == 3) { if (w.year < 0 || w.year > 9999) formatText(b, sizeof(b), "%c%06d-%02d-%02dT%02d:%02d:%02d.%03dZ", w.year < 0 ? '-' : '+', y, w.month + 1, w.day, w.hour, w.minute, w.second, w.ms); else formatText(b, sizeof(b), "%04d-%02d-%02dT%02d:%02d:%02d.%03dZ", y, w.month + 1, w.day, w.hour, w.minute, w.second, w.ms); }
    else {
        char d[4], m[4];
        for (int i = 0; i < 3; i++) { d[i] = DAY_NAMES[w.week][i]; m[i] = MONTH_NAMES[w.month][i]; }
        d[3] = m[3] = '\0';
        const char* minus = w.year < 0 ? "-" : "";
        if (how == 0) formatText(b, sizeof(b), "%s %s %02d %s%04d %02d:%02d:%02d GMT+0000 (Coordinated Universal Time)", d, m, w.day, minus, y, w.hour, w.minute, w.second);
        else if (how == 1) formatText(b, sizeof(b), "%s %s %02d %s%04d", d, m, w.day, minus, y);
        else if (how == 2) formatText(b, sizeof(b), "%02d:%02d:%02d GMT+0000 (Coordinated Universal Time)", w.hour, w.minute, w.second);
        else formatText(b, sizeof(b), "%s, %02d %s %s%04d %02d:%02d:%02d GMT", d, w.day, m, minus, y, w.hour, w.minute, w.second);
    }
    return text(vm, b);
}
static JsV dateNew(Vm& vm, Args& a) {
    double now = vm.now ? vm.now() : 0;
    if (a.target == UNDEF) return dateText(vm, now, 0);
    double t = now;
    if (a.n == 1) {
        if (isClass(a[0], O_DATE)) t = objOf(a[0])->date.time;
        else { JsV v = TRY(jsPrimitive(vm, a[0], 0)); if (isStr(v)) t = parseV(vm, v); else { t = TRY(clip(jsNumber(vm, v))); } }
    } else if (a.n > 1) {
        double f[7] = {0, 0, 1, 0, 0, 0, 0};
        for (int i = 0; i < 7 && i < a.n; i++) { f[i] = TRY(jsNumber(vm, a.v[i])); }
        if (f[0] >= 0 && f[0] <= 99) f[0] = static_cast<int>(f[0]) + 1900;
        t = make(f);
    }
    Obj* o = jsObject(vm, jsProtoFor(vm, a.target, PR_DATE), O_DATE);
    o->date.time = t;
    return vm.thrown ? UNDEF : of(o);
}
#define DATE if (!isClass(a.self, O_DATE)) return jsThrow(vm, E_TYPE, "this is not a date"); Obj* o = objOf(a.self)
enum { D_YEAR, D_MONTH, D_DAY, D_HOUR, D_MINUTE, D_SECOND, D_MS, D_WEEK };
static JsV dateGet(Vm& vm, Args& a) {
    DATE;
    if (o->date.time != o->date.time) return ofDouble(NOT);
    When w = whenOf(o->date.time);
    switch (a.callee->nat.magic) { case D_YEAR: return ofDouble(static_cast<double>(w.year)); case D_MONTH: return ofInt(w.month); case D_DAY: return ofInt(w.day); case D_HOUR: return ofInt(w.hour); case D_MINUTE: return ofInt(w.minute); case D_SECOND: return ofInt(w.second); case D_MS: return ofInt(w.ms); default: return ofInt(w.week); }
}
static JsV dateSet(Vm& vm, Args& a) {
    DATE;
    int from = a.callee->nat.magic, most = from <= D_DAY ? 3 : 7;
    double t = o->date.time, v[7];
    int n = 0;
    for (; from + n < most && n < (a.n ? a.n : 1); n++) { v[n] = TRY(jsNumber(vm, a[n])); }
    if (t != t) { if (from != D_YEAR) return ofDouble(NOT); t = 0; }
    When w = whenOf(t);
    double f[7] = {static_cast<double>(w.year), static_cast<double>(w.month), static_cast<double>(w.day), static_cast<double>(w.hour), static_cast<double>(w.minute), static_cast<double>(w.second), static_cast<double>(w.ms)};
    for (int i = 0; i < n; i++) f[from + i] = v[i];
    o->date.time = make(f);
    return ofDouble(o->date.time);
}

// ---------------------------------------------------------------------------
// How dates and numbers look for people (American English)
// ---------------------------------------------------------------------------
struct Style { // of a date: 0 = not shown, 1 numeric, 2 two digits, 3 short, 4 long, 5 narrow
    uint8_t weekday, year, month, day, hour, minute, second, ms, zone; bool h24;
};
static uint8_t styleOf(Vm& vm, JsV o, const char* name) {
    JsV v = jsGet(vm, o, name);
    if (vm.thrown || v == UNDEF) return 0;
    if (isNumber(v)) return static_cast<uint8_t>(jsInt32(vm, v));
    const Str* s = jsFlat(vm, jsString(vm, v));
    return !s->n ? 0 : s->at(0) == '2' ? 2 : s->n == 7 ? 1 : s->at(0) == 's' ? 3 : s->at(0) == 'l' ? 4 : s->at(0) == 'f' ? 6 : s->at(0) == 'm' ? 7 : s->at(0) == 'n' ? (s->n > 2 && s->at(1) == 'u' ? 1 : 5) : 3;
}
static Style readStyle(Vm& vm, JsV o, int what) { // what: 0 as given (else a date), 1 date and time, 2 date, 3 time
    Style s = {};
    if (isObj(o)) {
        s = {styleOf(vm, o, "weekday"), styleOf(vm, o, "year"), styleOf(vm, o, "month"), styleOf(vm, o, "day"), styleOf(vm, o, "hour"), styleOf(vm, o, "minute"), styleOf(vm, o, "second"), styleOf(vm, o, "fractionalSecondDigits"), styleOf(vm, o, "timeZoneName"), false};
        JsV h = jsGet(vm, o, "hour12"), c = jsGet(vm, o, "hourCycle");
        s.h24 = h == FALSE_;
        if (h == UNDEF && isStr(c)) { const Str* t = jsFlat(vm, strOf(c)); s.h24 = t->n == 3 && t->at(1) == '2'; }
        uint8_t d = styleOf(vm, o, "dateStyle"), t = styleOf(vm, o, "timeStyle");
        if (d) { s.year = 1; s.day = 1; s.month = d == 3 ? 1 : d == 7 ? 3 : 4; if (d == 6) s.weekday = 4; if (d == 3) s.year = 2; }
        if (t) { s.hour = 1; s.minute = 2; if (t != 3) s.second = 2; if (t == 4 || t == 6) s.zone = 3; }
    }
    bool date = s.weekday || s.year || s.month || s.day, time = s.hour || s.minute || s.second || s.ms;
    if ((what == 1 || what == 0 || what == 2) && !date && (what == 2 || !time)) s.year = s.month = s.day = 1;
    if ((what == 1 && !date && !time) || (what == 3 && !time)) { s.hour = 1; s.minute = s.second = 2; }
    return s;
}
static void formatDate(double t, const Style& s, Buffer& b) {
    if (t != t) { b.append("Invalid Date"); return; }
    When w = whenOf(t);
    char x[40];
    auto num = [&](int v, int how) { formatText(x, sizeof(x), how == 2 ? "%02d" : "%d", v); b.append(x); };
    auto word = [&](const char* k, int how) { b.append(k, how == 4 ? strlen(k) : how == 5 ? 1 : 3); };
    bool date = s.year || s.month || s.day;
    if (s.weekday) { word(DAY_NAMES[w.week], s.weekday); if (date) b.append(", "); }
    if (s.month >= 3) {
        word(MONTH_NAMES[w.month], s.month);
        if (s.day) { b.append(" "); num(w.day, s.day); }
        if (s.year) { b.append(s.day ? ", " : " "); num(s.year == 2 ? static_cast<int>(w.year % 100) : static_cast<int>(w.year), s.year); }
    } else {
        bool any = false;
        if (s.month) { num(w.month + 1, s.month); any = true; }
        if (s.day) { if (any) b.append("/"); num(w.day, s.day); any = true; }
        if (s.year) { if (any) b.append("/"); num(s.year == 2 ? static_cast<int>(w.year % 100) : static_cast<int>(w.year), s.year); }
    }
    if (!(s.hour || s.minute || s.second || s.ms)) { if (s.zone) b.append(", UTC"); return; }
    if (date || s.weekday) b.append(s.month == 4 && s.zone ? " at " : ", ");
    if (s.hour) { int h = s.h24 ? w.hour : w.hour % 12 ? w.hour % 12 : 12; num(h, s.h24 ? 2 : s.hour); }
    if (s.minute) { if (s.hour) b.append(":"); num(w.minute, s.hour || s.second ? 2 : s.minute); }
    if (s.second) { if (s.hour || s.minute) b.append(":"); num(w.second, s.minute ? 2 : s.second); }
    if (s.ms) { formatText(x, sizeof(x), ".%03d", w.ms); b.append(x, 1u + (s.ms > 3 ? 3 : s.ms)); }
    if (s.hour && !s.h24) b.append(w.hour < 12 ? " AM" : " PM");
    if (s.zone) b.append(" UTC");
}
static JsV localDate(Vm& vm, Args& a) { DATE; Style s = readStyle(vm, a[1], a.callee->nat.magic); if (vm.thrown) return UNDEF; Buffer b; formatDate(o->date.time, s, b); JsV r = text(vm, b.text()); b.release(); return r; }
static int option(Vm& vm, JsV o, const char* name, int none) { if (!isObj(o)) return none; JsV v = jsGet(vm, o, name); if (vm.thrown || v == UNDEF) return none; double d = jsInteger(vm, v); return d < 0 ? 0 : d > 100 ? 100 : static_cast<int>(d); }
static bool optionIs(Vm& vm, JsV o, const char* name, const char* what) { if (!isObj(o)) return false; JsV v = jsGet(vm, o, name); if (!isStr(v)) return false; const Str* s = jsFlat(vm, strOf(v)); uint32_t i = 0; for (; what[i]; i++) if (i >= s->n || s->at(i) != static_cast<uint8_t>(what[i])) return false; return i == s->n; }
JsV jsLocalNumber(Vm& vm, double d, JsV o) { // 1,234.5
    if (d != d) return text(vm, "NaN");
    bool percent = optionIs(vm, o, "style", "percent"), money = optionIs(vm, o, "style", "currency"), compact = optionIs(vm, o, "notation", "compact"), unit = optionIs(vm, o, "style", "unit");
    Buffer b;
    if (d < 0 || (d == 0 && __builtin_signbit(d))) { if (d != 0) b.append("-"); d = -d; }
    if (percent) d *= 100;
    const char* tail = "";
    if (compact) { static const char* const T[] = {"", "K", "M", "B", "T"}; int k = 0; while (d >= 999.5 && k < 4) { d /= 1000; k++; } tail = T[k]; }
    int least = option(vm, o, "minimumFractionDigits", money ? 2 : 0), most = option(vm, o, "maximumFractionDigits", compact ? (d < 9.95 && *tail ? 1 : 0) : money ? 2 : percent ? 0 : 3);
    if (money && optionIs(vm, o, "currency", "JPY")) least = most = 0;
    if (most < least) { if (isObj(o) && jsGet(vm, o, "minimumFractionDigits") != UNDEF) most = least; else least = most; }
    if (money) {
        JsV c = jsGet(vm, o, "currency");
        Buffer n;
        jsText(vm, c, n);
        static const struct { const char *code, *sign; } S[] = {{"USD", "$"}, {"EUR", "\xE2\x82\xAC"}, {"GBP", "\xC2\xA3"}, {"JPY", "\xC2\xA5"}, {"INR", "\xE2\x82\xB9"}, {"CAD", "CA$"}, {"AUD", "A$"}, {"KRW", "\xE2\x82\xA9"}, {"BRL", "R$"}, {"CNY", "CN\xC2\xA5"}};
        bool known = false;
        for (auto& k : S) if (strcmp(n.text(), k.code) == 0) { b.append(k.sign); known = true; }
        if (!known) { b.append(n.text()); b.append("\xC2\xA0"); }
        n.release();
    }
    if (d - d != 0) b.append("\xE2\x88\x9E");
    else {
        char t[1200];
        int digits = option(vm, o, "maximumSignificantDigits", 0);
        if (digits && d) { int whole = 1; for (double k = d; k >= 10; k /= 10) whole++; for (double k = d; k < 1 && whole > -20; k *= 10) whole--; most = digits > whole ? digits - whole : 0; if (whole > digits) { double p = jsPow(10, whole - digits); d = jsFloor(d / p + 0.5) * p; } least = 0; }
        int n = d < 1e21 ? jsFixed(d, most > 100 ? 100 : most, 0, t) : jsNumberText(d, 10, t), dot = n;
        for (int i = 0; i < n; i++) if (t[i] == '.') { dot = i; break; }
        while (n > dot + 1 + least && n > dot && t[n - 1] == '0') n--;
        if (n == dot + 1) n = dot;
        bool group = !(isObj(o) && jsGet(vm, o, "useGrouping") == FALSE_);
        for (int i = dot; i < option(vm, o, "minimumIntegerDigits", 1); i++) b.append("0");
        for (int i = 0; i < n; i++) { if (group && i && i < dot && (dot - i) % 3 == 0) b.append(","); b.append(t + i, 1); }
    }
    b.append(tail);
    if (percent) b.append("%");
    if (unit) { JsV u = jsGet(vm, o, "unit"); b.append(" "); jsText(vm, u, b); }
    JsV r = text(vm, b.text());
    b.release();
    return r;
}

// ---------------------------------------------------------------------------
// Memory
// ---------------------------------------------------------------------------
enum Type : uint8_t { T_I8, T_U8, T_U8C, T_I16, T_U16, T_I32, T_U32, T_F32, T_F64, T_I64, T_U64 };
static const char* const TYPES[] = {"Int8Array", "Uint8Array", "Uint8ClampedArray", "Int16Array", "Uint16Array", "Int32Array", "Uint32Array", "Float32Array", "Float64Array", "BigInt64Array", "BigUint64Array"};
static const uint8_t SIZES[] = {1, 1, 1, 2, 2, 4, 4, 4, 8, 8, 8};
static void bufferDrop(Vm&, Obj* o) { kfree(o->host.p); }
static const Exotic BUFFER = {nullptr, nullptr, nullptr, nullptr, nullptr, bufferDrop};
Obj* jsBuffer(Vm& vm, const void* data, size_t n) { // data may be null: zeros. Null: thrown
    if (n > vm.limit / 2 || n > 0x7FFFFFF0) { jsThrow(vm, E_RANGE, "the buffer is too large"); return nullptr; }
    if (vm.bytes + n > (32u << 20) && !vm.hold) { vm.bytes += n; if (n > (4u << 20)) jsCollect(vm); }
    uint8_t* p = static_cast<uint8_t*>(kmallocAny(n + 8));
    if (!p) { jsCollect(vm); p = static_cast<uint8_t*>(kmallocAny(n + 8)); }
    if (!p) { jsThrow(vm, E_RANGE, "out of memory"); return nullptr; }
    if (data) memcpy(p, data, n); else memset(p, 0, n + 8);
    Obj* o = jsObject(vm, vm.protos[PR_BUFFER], O_BUFFER);
    if (vm.thrown) { kfree(p); return nullptr; }
    o->host.p = p; o->host.q = reinterpret_cast<void*>(n); o->host.v = o->host.w = UNDEF;
    o->ex = &BUFFER;
    vm.bytes += n;
    return o;
}
uint8_t* jsBytes(JsV v, size_t* n) { // of a buffer or a view of one; null: neither
    if (isClass(v, O_BUFFER)) { *n = reinterpret_cast<size_t>(objOf(v)->host.q); return static_cast<uint8_t*>(objOf(v)->host.p); }
    if (isClass(v, O_TYPED) || isClass(v, O_VIEW)) { Obj* o = objOf(v); *n = static_cast<size_t>(intOf(o->slot.s[2])) * (o->a == O_VIEW ? 1 : SIZES[intOf(o->slot.s[3])]); return static_cast<uint8_t*>(objOf(o->slot.s[0])->host.p) + intOf(o->slot.s[1]); }
    return nullptr;
}
static JsV load(Vm& vm, const uint8_t* p, int type) {
    switch (type) {
        case T_I8: return ofInt(static_cast<int8_t>(*p));
        case T_U8: case T_U8C: return ofInt(*p);
        case T_I16: { int16_t v; memcpy(&v, p, 2); return ofInt(v); }
        case T_U16: { uint16_t v; memcpy(&v, p, 2); return ofInt(v); }
        case T_I32: { int32_t v; memcpy(&v, p, 4); return ofInt(v); }
        case T_U32: { uint32_t v; memcpy(&v, p, 4); return ofDouble(v); }
        case T_F32: { float v; memcpy(&v, p, 4); return ofDouble(static_cast<double>(v)); }
        case T_F64: { double v; memcpy(&v, p, 8); return ofDouble(v); }
        default: {
            uint64_t v; memcpy(&v, p, 8);
            bool neg = type == T_I64 && v >> 63;
            if (neg) v = 0 - v;
            char t[24]; size_t n = sizeof(t);
            do t[--n] = static_cast<char>('0' + v % 10); while (v /= 10);
            JsV b = jsBigFrom(vm, t + n, sizeof(t) - n, 10);
            return neg && !vm.thrown ? jsBigOp(vm, OP_NEG, b, b) : b;
        }
    }
}
static bool convert(Vm& vm, JsV v, int type, uint8_t* out) { // may run code of the page: the memory is touched only afterwards
    if (type >= T_I64) { v = jsBig(vm, v); if (vm.thrown) return false; uint64_t b = jsBigBits(v); memcpy(out, &b, 8); return true; }
    if (type >= T_F32) { double d = jsNumber(vm, v); if (vm.thrown) return false; if (type == T_F32) { float f = static_cast<float>(d); memcpy(out, &f, 4); } else memcpy(out, &d, 8); return true; }
    if (type == T_U8C) { double d = jsNumber(vm, v); if (vm.thrown) return false; int i = d > 0 ? d >= 255 ? 255 : static_cast<int>(d) : 0; if (d > 0 && d < 255) { double r = d - i; if (r > 0.5 || (r == 0.5 && i & 1)) i++; } *out = static_cast<uint8_t>(i); return true; }
    int32_t i = isInt(v) ? intOf(v) : jsInt32(vm, v);
    if (vm.thrown) return false;
    memcpy(out, &i, SIZES[type]);
    return true;
}
bool jsTypedGet(Vm& vm, Obj* o, uint32_t i, JsV* v) { // false: outside
    if (i >= static_cast<uint32_t>(intOf(o->slot.s[2]))) return false;
    int type = intOf(o->slot.s[3]);
    *v = load(vm, static_cast<uint8_t*>(objOf(o->slot.s[0])->host.p) + intOf(o->slot.s[1]) + static_cast<size_t>(i) * SIZES[type], type);
    return true;
}
bool jsTypedPut(Vm& vm, Obj* o, uint32_t i, JsV v) { // false: thrown
    int type = intOf(o->slot.s[3]);
    uint8_t t[8];
    if (!convert(vm, v, type, t)) return false;
    if (i < static_cast<uint32_t>(intOf(o->slot.s[2]))) memcpy(static_cast<uint8_t*>(objOf(o->slot.s[0])->host.p) + intOf(o->slot.s[1]) + static_cast<size_t>(i) * SIZES[type], t, SIZES[type]);
    return true;
}
static bool typedOwn(Vm& vm, Obj* o, JsV key, Desc* d) {
    if (!isInt(key)) return false;
    *d = {UNDEF, UNDEF, UNDEF, P_ALL, P_HASVALUE | P_ALL};
    if (!jsTypedGet(vm, o, static_cast<uint32_t>(intOf(key)), &d->v)) d->fl = 0xFFFFFFFF;
    return true;
}
static bool typedPut(Vm& vm, Obj* o, JsV key, JsV v, bool* ok) { if (!isInt(key)) return false; *ok = jsTypedPut(vm, o, static_cast<uint32_t>(intOf(key)), v); return true; }
static bool typedRemove(Vm&, Obj* o, JsV key, bool* ok) { if (!isInt(key)) return false; *ok = intOf(key) >= intOf(o->slot.s[2]); return true; }
static void typedKeys(Vm&, Obj* o, Buffer& out) { for (int32_t i = 0; i < intOf(o->slot.s[2]); i++) { JsV k = ofInt(i); out.append(&k, 8); } }
static const Exotic TYPED = {typedOwn, typedPut, typedRemove, typedKeys, nullptr, nullptr};
static Obj* typed(Vm& vm, Obj* buffer, size_t offset, size_t n, int type, Obj* proto = nullptr) {
    if (!buffer) return nullptr;
    Obj* o = jsObject(vm, proto ? proto : vm.protos[PR_TYPED0 + type], O_TYPED);
    o->slot.s[0] = of(buffer); o->slot.s[1] = ofInt(static_cast<int32_t>(offset)); o->slot.s[2] = ofInt(static_cast<int32_t>(n)); o->slot.s[3] = ofInt(type);
    o->ex = &TYPED;
    return o;
}
static Obj* typedNew(Vm& vm, double n, int type) { if (n > 0x7FFFFFF0) { jsThrow(vm, E_RANGE, "invalid length"); return nullptr; } return typed(vm, jsBuffer(vm, nullptr, static_cast<size_t>(n) * SIZES[type]), 0, static_cast<size_t>(n), type); }
JsV jsUint8(Vm& vm, const void* data, size_t n) { Obj* o = typed(vm, jsBuffer(vm, data, n), 0, n, T_U8); return o ? of(o) : UNDEF; }
static bool copyIn(Vm& vm, Obj* to, uint32_t at, JsV from, uint32_t n) { // at + n fits
    if (isClass(from, O_TYPED)) {
        size_t x, y;
        uint8_t *s = jsBytes(from, &x), *d = jsBytes(of(to), &y);
        int st = intOf(objOf(from)->slot.s[3]), dt = intOf(to->slot.s[3]);
        if (st == dt || (st <= T_U8C && dt <= T_U8 && st != T_I8)) { memmove(d + static_cast<size_t>(at) * SIZES[dt], s, static_cast<size_t>(n) * SIZES[st]); return true; }
        if (objOf(from)->slot.s[0] == to->slot.s[0]) { Obj* c = typedNew(vm, n, st); if (!c) return false; memcpy(jsBytes(of(c), &y), s, x < y ? x : y); from = of(c); }
        for (uint32_t i = 0; i < n; i++) { JsV v; if (!jsTypedGet(vm, objOf(from), i, &v) || !jsTypedPut(vm, to, at + i, v)) return false; }
        return true;
    }
    for (uint32_t i = 0; i < n; i++) { JsV v = jsGet(vm, from, ofInt(static_cast<int32_t>(i))); if (vm.thrown || !jsTypedPut(vm, to, at + i, v)) return false; }
    return true;
}
static JsV typedMake(Vm& vm, Args& a) {
    int type = a.callee->nat.magic;
    if (a.target == UNDEF) return jsThrow(vm, E_TYPE, "a class must be called with new");
    Obj* proto = jsProtoFor(vm, a.target, static_cast<Proto>(PR_TYPED0 + type));
    if (vm.thrown) return UNDEF;
    Obj* r;
    if (isClass(a[0], O_BUFFER)) {
        size_t all = reinterpret_cast<size_t>(objOf(a[0])->host.q);
        double off = TRY(jsInteger(vm, a[1]));
        if (off < 0 || off > static_cast<double>(all) || static_cast<size_t>(off) % SIZES[type]) return jsThrow(vm, E_RANGE, "invalid offset");
        double n = a[2] == UNDEF ? static_cast<double>((all - static_cast<size_t>(off)) / SIZES[type]) : jsInteger(vm, a[2]);
        if (vm.thrown) return UNDEF;
        if (n < 0 || off + n * SIZES[type] > static_cast<double>(all) || (a[2] == UNDEF && all % SIZES[type])) return jsThrow(vm, E_RANGE, "invalid length");
        r = typed(vm, objOf(a[0]), static_cast<size_t>(off), static_cast<size_t>(n), type, proto);
    } else if (isObj(a[0])) {
        JsV from = a[0];
        if (!isClass(from, O_TYPED)) {
            JsV f = TRY(jsGet(vm, from, of(vm.sym.iterator_)));
            if (!isNullish(f)) { Obj* l = jsArray(vm); Iter i; if (!jsIter(vm, from, &i)) return UNDEF; JsV v; while (jsIterNext(vm, &i, &v)) if (!jsPush(vm, l, v)) return UNDEF; if (vm.thrown) return UNDEF; from = of(l); }
        }
        uint32_t n = TRY(jsLength(vm, from));
        r = typedNew(vm, n, type);
        if (r && !copyIn(vm, r, 0, from, n)) return UNDEF;
    } else { double n = TRY(jsInteger(vm, a[0])); if (n < 0) return jsThrow(vm, E_RANGE, "invalid length"); r = typedNew(vm, n, type); }
    if (!r || vm.thrown) return UNDEF;
    r->proto = proto;
    return of(r);
}
#define TYPED_THIS if (!isClass(a.self, O_TYPED)) return jsThrow(vm, E_TYPE, "this is not a typed array"); Obj* o = objOf(a.self); [[maybe_unused]] uint32_t n = static_cast<uint32_t>(intOf(o->slot.s[2])); [[maybe_unused]] int type = intOf(o->slot.s[3])
static uint32_t place(Vm& vm, JsV v, uint32_t n, uint32_t none) { if (v == UNDEF) return none; double d = jsInteger(vm, v); if (d < 0) { d += n; return d < 0 ? 0 : static_cast<uint32_t>(d); } return d > n ? n : static_cast<uint32_t>(d); }
static JsV typedInfo(Vm& vm, Args& a) { TYPED_THIS; if (objOf(o->slot.s[0])->host.v == TRUE_ && a.callee->nat.magic < 3) return ofInt(0); // its memory moved: see growMem() in wasm.cpp
    switch (a.callee->nat.magic) { case 0: return o->slot.s[2]; case 1: return ofInt(static_cast<int32_t>(n * SIZES[type])); case 2: return o->slot.s[1]; default: return o->slot.s[0]; } }
static JsV typedSort(Vm& vm, Args& a) { // magic 1: into a new one
    TYPED_THIS;
    if (a[0] != UNDEF && !callable(a[0])) return jsThrow(vm, E_TYPE, "a function was expected");
    Obj* l = jsArray(vm, n);
    Keep keep(l);
    for (uint32_t i = 0; i < n; i++) { JsV v = UNDEF; jsTypedGet(vm, o, i, &v); jsPush(vm, l, v); }
    if (vm.thrown) return UNDEF;
    JsV f = a[0];
    if (f == UNDEF) f = of(jsFunction(vm, FN { if (isNumber(a[0]) && isNumber(a[1])) { double x = numOf(a[0]), y = numOf(a[1]); return ofInt(x < y ? -1 : x > y ? 1 : x != x ? y != y ? 0 : 1 : y != y ? -1 : 0); } return ofInt(jsBigCompare(a[0], a[1])); }, "", 2));
    if (!jsSort(vm, l->elems, n, f)) return UNDEF;
    if (a.callee->nat.magic) o = typedNew(vm, n, type);
    for (uint32_t i = 0; o && i < n; i++) jsTypedPut(vm, o, i, l->elems[i]);
    return o ? of(o) : UNDEF;
}
static JsV viewCall(Vm& vm, Args& a) { // magic: type, +32 for set
    if (!isClass(a.self, O_VIEW)) return jsThrow(vm, E_TYPE, "this is not a DataView");
    int type = a.callee->nat.magic & 31, size = SIZES[type];
    bool set = a.callee->nat.magic & 32;
    double at = TRY(jsInteger(vm, a[0]));
    uint8_t t[8], u[8];
    if (set && !convert(vm, a[1], type, t)) return UNDEF;
    bool little = jsTrue(a[set ? 2 : 1]);
    size_t n;
    uint8_t* p = jsBytes(a.self, &n);
    if (at < 0 || at + size > static_cast<double>(n)) return jsThrow(vm, E_RANGE, "outside of the DataView");
    p += static_cast<size_t>(at);
    for (int i = 0; i < size; i++) u[i] = set ? t[little ? i : size - 1 - i] : p[little ? i : size - 1 - i];
    if (!set) return load(vm, u, type);
    memcpy(p, u, static_cast<size_t>(size));
    return UNDEF;
}

// ---------------------------------------------------------------------------
// Intl: enough for pages that ask for it. The options are kept in slot 0.
// ---------------------------------------------------------------------------
enum { I_DATE, I_NUMBER, I_COLLATOR, I_PLURAL, I_RELATIVE, I_LIST, I_SEGMENTER, I_NAMES };
static JsV intlNew(Vm& vm, Args& a) {
    JsV p = jsGet(vm, of(a.callee), of(vm.at.prototype_));
    Obj* o = jsObject(vm, a.target == UNDEF || a.target == of(a.callee) ? objOf(p) : jsProtoFor(vm, a.target, PR_OBJECT), O_HOST);
    o->host.p = o->host.q = nullptr;
    o->host.v = isObj(a[1]) ? a[1] : UNDEF; o->host.w = ofInt(a.callee->nat.magic);
    if (vm.thrown) return UNDEF;
    JsV self = of(o);
    if (a.callee->nat.magic <= I_COLLATOR) { // these are handed around without their object
        static const Native DO = FN {
            JsV self = a.callee->nat.data, opt = objOf(self)->host.v;
            switch (intOf(objOf(self)->host.w)) {
                case I_DATE: { double t = isClass(a[0], O_DATE) ? objOf(a[0])->date.time : a[0] == UNDEF ? (vm.now ? vm.now() : 0) : jsNumber(vm, a[0]); if (vm.thrown) return UNDEF; if (t != t) return jsThrow(vm, E_RANGE, "invalid date"); Style s = readStyle(vm, opt, 0); Buffer b; formatDate(t, s, b); JsV r = text(vm, b.text()); b.release(); return r; }
                case I_NUMBER: { double d = isBig(a[0]) ? jsBigToDouble(a[0]) : jsNumber(vm, a[0]); return vm.thrown ? UNDEF : jsLocalNumber(vm, d, opt); }
                default: { Str *x = jsString(vm, a[0]), *y = jsString(vm, a[1]); if (vm.thrown) return UNDEF; return ofInt(jsCollate(jsFlat(vm, x), jsFlat(vm, y), isObj(opt) && jsTrue(jsGet(vm, opt, "numeric")), optionIs(vm, opt, "sensitivity", "base") || optionIs(vm, opt, "sensitivity", "accent"))); }
            }
        };
        jsDefine(vm, o, keyOf(jsAtom(vm, a.callee->nat.magic == I_COLLATOR ? "compare" : "format")), of(jsFunction(vm, DO, "", 1, 0, self)), P_METHOD);
    }
    return self;
}
static JsV intlCall(Vm& vm, Args& a) {
    int what = a.callee->nat.magic;
    JsV opt = isClass(a.self, O_HOST) ? objOf(a.self)->host.v : UNDEF;
    int kind = isClass(a.self, O_HOST) && isInt(objOf(a.self)->host.w) ? intOf(objOf(a.self)->host.w) : -1;
    switch (what) {
        case 0: { // resolvedOptions
            Obj* o = jsObject(vm);
            if (isObj(opt)) { Keys b(vm); jsKeys(vm, objOf(opt), b, true, false); for (size_t i = 0; i < b.len; i += 8) { JsV k; memcpy(&k, b.data + i, 8); jsDefine(vm, o, k, jsGet(vm, opt, k)); } b.release(); }
            jsPut(vm, of(o), "locale", text(vm, "en-US"));
            if (kind == I_DATE) { jsPut(vm, of(o), "timeZone", text(vm, "UTC")); jsPut(vm, of(o), "calendar", text(vm, "gregory")); }
            jsPut(vm, of(o), "numberingSystem", text(vm, "latn"));
            return of(o);
        }
        case 1: { // formatToParts: one part per run of digits or of other text
            JsV s = TRY(jsInvoke(vm, a.self, keyOf(jsAtom(vm, "format")), a.v, a.n));
            Obj* l = jsArray(vm);
            const Str* t = jsFlat(vm, strOf(s));
            Style st = kind == I_DATE ? readStyle(vm, opt, 0) : Style();
            const char* order[8]; int count = 0, at = 0;
            if (kind == I_DATE) { if (st.weekday) order[count++] = "weekday"; if (st.month) order[count++] = "month"; if (st.day) order[count++] = "day"; if (st.year) order[count++] = "year"; if (st.hour) order[count++] = "hour"; if (st.minute) order[count++] = "minute"; if (st.second) order[count++] = "second"; if (st.hour && !st.h24) order[count++] = "dayPeriod"; }
            for (uint32_t i = 0; i < t->n;) {
                auto isWord = [&](uint32_t k) { uint16_t c = t->at(k); return (c >= '0' && c <= '9') || (c | 32) >= 'a'; };
                uint32_t e = i + 1;
                while (e < t->n && isWord(e) == isWord(i)) e++;
                Obj* p = jsObject(vm);
                const char* name = kind != I_DATE ? isWord(i) ? "integer" : t->at(i) == '.' ? "decimal" : t->at(i) == ',' ? "group" : "literal" : isWord(i) && at < count ? order[at++] : "literal";
                jsPut(vm, of(p), "type", text(vm, name));
                jsPut(vm, of(p), "value", of(jsSlice(vm, strOf(s), i, e)));
                jsPush(vm, l, of(p));
                i = e;
            }
            return of(l);
        }
        case 2: { // PluralRules.select
            double n = TRY(jsNumber(vm, a[0]));
            if (optionIs(vm, opt, "type", "ordinal")) { int k = static_cast<int>(jsMod(n, 100)); int d = k % 10; if (k / 10 == 1) d = 0; return text(vm, d == 1 ? "one" : d == 2 ? "two" : d == 3 ? "few" : "other"); }
            return text(vm, n == 1 ? "one" : "other");
        }
        case 3: { // RelativeTimeFormat.format
            double n = TRY(jsNumber(vm, a[0]));
            Buffer u;
            jsText(vm, a[1], u);
            if (u.len && u.text()[u.len - 1] == 's') u.len--;
            Buffer b;
            bool back = n < 0 || (n == 0 && __builtin_signbit(n));
            if (optionIs(vm, opt, "numeric", "auto") && (n == 0 || n == 1 || n == -1) && strcmp(u.text(), "day") == 0) b.append(n == 0 ? "today" : n > 0 ? "tomorrow" : "yesterday");
            else { if (!back) b.append("in "); JsV t = jsLocalNumber(vm, back ? -n : n, UNDEF); jsText(vm, t, b); b.append(" "); b.append(u.text()); if (n != 1 && n != -1) b.append("s"); if (back) b.append(" ago"); }
            JsV r = text(vm, b.text());
            b.release(); u.release();
            return r;
        }
        case 4: { // ListFormat.format
            uint32_t n = TRY(jsLength(vm, a[0]));
            Buffer b;
            const char* last = optionIs(vm, opt, "type", "disjunction") ? "or " : "and ";
            for (uint32_t i = 0; i < n; i++) { if (i) b.append(n > 2 ? ", " : " "); if (i && i + 1 == n) b.append(last); jsText(vm, jsGet(vm, a[0], ofInt(static_cast<int32_t>(i))), b); }
            JsV r = text(vm, b.text());
            b.release();
            return r;
        }
        case 5: { // Segmenter.segment: letters, or words
            Str* s = TRY(jsString(vm, a[0]));
            jsFlat(vm, s);
            bool words = optionIs(vm, opt, "granularity", "word");
            Obj* l = jsArray(vm);
            for (uint32_t i = 0; i < s->n;) {
                uint32_t e = i + 1;
                auto letter = [&](uint32_t k) { uint16_t c = s->at(k); return (c >= '0' && c <= '9') || c >= 0xC0 || ((c | 32) >= 'a' && (c | 32) <= 'z') || c == '\''; };
                if (words) { if (letter(i)) while (e < s->n && letter(e)) e++; }
                else while (e < s->n && ((s->at(e) >= 0xDC00 && s->at(e) < 0xE000) || (s->at(e) >= 0x300 && s->at(e) < 0x370) || s->at(e) == 0x200D || s->at(e - 1) == 0x200D || (s->at(e) & 0xFFF0) == 0xFE00)) e++;
                Obj* p = jsObject(vm);
                jsPut(vm, of(p), "segment", of(jsSlice(vm, s, i, e))); jsPut(vm, of(p), "index", ofInt(static_cast<int32_t>(i))); jsPut(vm, of(p), "input", of(s));
                if (words) jsPut(vm, of(p), "isWordLike", ofBool(letter(i)));
                jsPush(vm, l, of(p));
                i = e;
            }
            return of(l);
        }
        case 6: return a[0]; // DisplayNames.of
        case 7: { Obj* l = jsArray(vm); if (isStr(a[0])) jsPush(vm, l, a[0]); else if (isClass(a[0], O_ARRAY)) return a[0]; return of(l); } // supportedLocalesOf
        default: { Obj* l = jsArray(vm); jsPush(vm, l, text(vm, "en-US")); return of(l); } // getCanonicalLocales
    }
}

void jsLibData(Vm& vm) {
    Obj* c = jsClass(vm, "Date", dateNew, 7, PR_DATE);
    Obj* p = vm.protos[PR_DATE];
    jsMethod(vm, c, "now", FN { return ofDouble(vm.now ? vm.now() : 0); }, 0);
    jsMethod(vm, c, "parse", FN { return ofDouble(parseV(vm, a[0])); }, 1);
    jsMethod(vm, c, "UTC", FN { double f[7] = {0, 0, 1, 0, 0, 0, 0}; for (int i = 0; i < 7 && i < a.n; i++) { f[i] = TRY(jsNumber(vm, a.v[i])); } if (!a.n) return ofDouble(NOT); if (f[0] >= 0 && f[0] <= 99) f[0] += 1900; return ofDouble(make(f)); }, 7);
    static const char* const PARTS[] = {"FullYear", "Month", "Date", "Hours", "Minutes", "Seconds", "Milliseconds", "Day"};
    for (int i = 0; i < 8; i++) for (int u = 0; u < 2; u++) {
        char name[32];
        formatText(name, sizeof(name), "get%s%s", u ? "UTC" : "", PARTS[i]);
        jsMethod(vm, p, name, dateGet, 0, i);
        name[0] = 's';
        if (i < 7) jsMethod(vm, p, name, dateSet, i == 0 || i == 3 ? 3 : 1, i);
    }
    static const Native TIME = FN { DATE; return ofDouble(o->date.time); };
    jsMethod(vm, p, "getTime", TIME, 0);
    jsMethod(vm, p, "valueOf", TIME, 0);
    jsMethod(vm, p, "setTime", FN { DATE; double t = TRY(jsNumber(vm, a[0])); o->date.time = clip(t); return ofDouble(o->date.time); }, 1);
    jsMethod(vm, p, "getYear", FN { DATE; return ofDouble(static_cast<double>(whenOf(o->date.time).year - 1900)); }, 0);
    jsMethod(vm, p, "getTimezoneOffset", FN { DATE; return ofDouble(o->date.time == o->date.time ? 0 : NOT); }, 0);
    static const char* const TEXTS[] = {"toString", "toDateString", "toTimeString", "toISOString", "toUTCString"};
    for (int i = 0; i < 5; i++) jsMethod(vm, p, TEXTS[i], FN { DATE; return dateText(vm, o->date.time, a.callee->nat.magic); }, 0, i);
    jsMethod(vm, p, "toGMTString", FN { DATE; return dateText(vm, o->date.time, 4); }, 0);
    jsMethod(vm, p, "toJSON", FN { JsV t = TRY(jsPrimitive(vm, a.self, 1)); if (isNumber(t) && numOf(t) - numOf(t) != 0) return NUL; return jsInvoke(vm, a.self, keyOf(jsAtom(vm, "toISOString"))); }, 1);
    static const char* const LOCAL[] = {"toLocaleString", "toLocaleDateString", "toLocaleTimeString"};
    for (int i = 0; i < 3; i++) jsMethod(vm, p, LOCAL[i], localDate, 0, i + 1);
    jsMethod(vm, p, "@@toPrimitive", FN {
        if (!isObj(a.self)) return jsThrow(vm, E_TYPE, "this is not a date");
        bool number = isStr(a[0]) && strOf(a[0])->n == 6 && jsFlat(vm, strOf(a[0]))->at(0) == 'n';
        for (int i = 0; i < 2; i++) { JsV f = TRY(jsGet(vm, a.self, of(number == (i == 0) ? vm.at.valueOf_ : vm.at.toString_))); if (callable(f)) { JsV r = TRY(jsCall(vm, f, a.self)); if (!isObj(r)) return r; } }
        return jsThrow(vm, E_TYPE, "the date cannot be turned into a simple value");
    }, 1);

    // ArrayBuffer, typed arrays, DataView
    static const Native NEW_BUFFER = FN {
        if (a.target == UNDEF) return jsThrow(vm, E_TYPE, "a class must be called with new");
        double n = TRY(jsInteger(vm, a[0]));
        if (n < 0 || n > 0x7FFFFFF0) return jsThrow(vm, E_RANGE, "invalid length");
        Obj* o = jsBuffer(vm, nullptr, static_cast<size_t>(n));
        if (o) o->proto = jsProtoFor(vm, a.target, PR_BUFFER);
        return o && !vm.thrown ? of(o) : UNDEF;
    };
    c = jsClass(vm, "ArrayBuffer", NEW_BUFFER, 1, PR_BUFFER);
    p = vm.protos[PR_BUFFER];
    jsMethod(vm, c, "isView", FN { return ofBool(isClass(a[0], O_TYPED) || isClass(a[0], O_VIEW)); }, 1);
    jsGetter(vm, p, "byteLength", FN { size_t n = 0; if (!isClass(a.self, O_BUFFER)) return jsThrow(vm, E_TYPE, "this is not a buffer"); jsBytes(a.self, &n); return ofDouble(objOf(a.self)->host.v == TRUE_ ? 0 : static_cast<double>(n)); });
    jsGetter(vm, p, "detached", FN { return ofBool(isClass(a.self, O_BUFFER) && objOf(a.self)->host.v == TRUE_); });
    jsMethod(vm, p, "slice", FN { size_t n = 0; if (!isClass(a.self, O_BUFFER)) return jsThrow(vm, E_TYPE, "this is not a buffer"); jsBytes(a.self, &n); uint32_t from = place(vm, a[0], static_cast<uint32_t>(n), 0), to = place(vm, a[1], static_cast<uint32_t>(n), static_cast<uint32_t>(n)); if (vm.thrown) return UNDEF; Obj* o = jsBuffer(vm, jsBytes(a.self, &n) + from, to > from ? to - from : 0); return o ? of(o) : UNDEF; }, 2);
    jsTag(vm, p, "ArrayBuffer");
    Obj* base = jsClass(vm, "%TypedArray%", FN { return jsThrow(vm, E_TYPE, "this class cannot be made"); }, 0, PR_TYPED);
    jsDelete(vm, vm.global, of(jsAtom(vm, "%TypedArray%")));
    jsDefine(vm, base, of(vm.at.name_), of(jsAtom(vm, "TypedArray")), P_CONFIG);
    p = vm.protos[PR_TYPED];
    static const char* const INFO[] = {"length", "byteLength", "byteOffset", "buffer"};
    for (int i = 0; i < 4; i++) jsGetter(vm, p, INFO[i], typedInfo, nullptr, i);
    static const char* const SHARED[] = {"forEach", "every", "some", "find", "findIndex", "findLast", "findLastIndex", "indexOf", "lastIndexOf", "includes", "join", "reduce", "reduceRight", "reverse", "fill", "copyWithin", "at", "keys", "values", "entries", "toString", "toLocaleString"};
    for (const char* n : SHARED) jsDefine(vm, p, keyOf(jsAtom(vm, n)), jsGet(vm, of(vm.protos[PR_ARRAY]), n), P_METHOD); // they work on anything with a length
    jsDefine(vm, p, of(vm.sym.iterator_), jsGet(vm, of(p), "values"), P_METHOD);
    jsMethod(vm, p, "set", FN { TYPED_THIS; double at = TRY(jsInteger(vm, a[1])); uint32_t k = TRY(jsLength(vm, a[0])); if (at < 0 || at + k > n) return jsThrow(vm, E_RANGE, "it does not fit"); copyIn(vm, o, static_cast<uint32_t>(at), a[0], k); return UNDEF; }, 1);
    jsMethod(vm, p, "subarray", FN { TYPED_THIS; uint32_t from = place(vm, a[0], n, 0), to = place(vm, a[1], n, n); if (vm.thrown) return UNDEF; if (to < from) to = from; Obj* r = typed(vm, objOf(o->slot.s[0]), static_cast<size_t>(intOf(o->slot.s[1])) + static_cast<size_t>(from) * SIZES[type], to - from, type, o->proto); return r ? of(r) : UNDEF; }, 2);
    jsMethod(vm, p, "slice", FN { TYPED_THIS; uint32_t from = place(vm, a[0], n, 0), to = place(vm, a[1], n, n); if (vm.thrown) return UNDEF; if (to < from) to = from; Obj* r = typedNew(vm, to - from, type); if (!r) return UNDEF; r->proto = o->proto; size_t k, m; uint8_t *d = jsBytes(of(r), &k), *s = jsBytes(a.self, &m); memcpy(d, s + static_cast<size_t>(from) * SIZES[type], k); return of(r); }, 2);
    jsMethod(vm, p, "map", FN { TYPED_THIS; if (!callable(a[0])) return jsThrow(vm, E_TYPE, "a function was expected"); Obj* r = typedNew(vm, n, type); if (!r) return UNDEF; for (uint32_t i = 0; i < n; i++) { JsV args[3] = {UNDEF, ofInt(static_cast<int32_t>(i)), a.self}; jsTypedGet(vm, o, i, &args[0]); JsV v = TRY(jsCall(vm, a[0], a[1], args, 3)); if (!jsTypedPut(vm, r, i, v)) return UNDEF; } return of(r); }, 1);
    jsMethod(vm, p, "filter", FN { TYPED_THIS; if (!callable(a[0])) return jsThrow(vm, E_TYPE, "a function was expected"); Obj* l = jsArray(vm); for (uint32_t i = 0; i < n; i++) { JsV args[3] = {UNDEF, ofInt(static_cast<int32_t>(i)), a.self}; jsTypedGet(vm, o, i, &args[0]); JsV v = TRY(jsCall(vm, a[0], a[1], args, 3)); if (jsTrue(v)) jsPush(vm, l, args[0]); } Obj* r = typedNew(vm, l->elemN, type); return r && copyIn(vm, r, 0, of(l), l->elemN) ? of(r) : UNDEF; }, 1);
    jsMethod(vm, p, "sort", typedSort, 1, 0);
    jsMethod(vm, p, "toSorted", typedSort, 1, 1);
    jsMethod(vm, p, "toReversed", FN { TYPED_THIS; Obj* r = typedNew(vm, n, type); for (uint32_t i = 0; r && i < n; i++) { JsV v = UNDEF; jsTypedGet(vm, o, i, &v); jsTypedPut(vm, r, n - 1 - i, v); } return r ? of(r) : UNDEF; }, 0);
    jsMethod(vm, p, "with", FN { TYPED_THIS; double i = TRY(jsInteger(vm, a[0])); if (i < 0) i += n; if (i < 0 || i >= n) return jsThrow(vm, E_RANGE, "invalid index"); Obj* r = typedNew(vm, n, type); if (!r || !copyIn(vm, r, 0, a.self, n)) return UNDEF; jsTypedPut(vm, r, static_cast<uint32_t>(i), a[1]); return of(r); }, 2);
    jsGetter(vm, p, "@@toStringTag", FN { return isClass(a.self, O_TYPED) ? text(vm, TYPES[intOf(objOf(a.self)->slot.s[3])]) : UNDEF; });
    jsMethod(vm, base, "from", FN { JsV l = a[0]; Args b = {a.self, a.v, a.n, UNDEF, a.callee}; JsV f = jsGet(vm, jsGet(vm, of(vm.global), "Array"), "from"); (void)b; (void)l; JsV r = TRY(jsCall(vm, f, UNDEF, a.v, a.n)); return jsNew(vm, a.self, &r, 1); }, 1);
    jsMethod(vm, base, "of", FN { Obj* l = jsArray(vm); for (int i = 0; i < a.n; i++) jsPush(vm, l, a.v[i]); JsV r = of(l); return jsNew(vm, a.self, &r, 1); }, 0);
    for (int i = 0; i <= T_U64; i++) {
        c = jsClass(vm, TYPES[i], typedMake, 3, static_cast<Proto>(PR_TYPED0 + i));
        c->nat.magic = i;
        c->proto = base;
        vm.protos[PR_TYPED0 + i]->proto = p;
        jsDefine(vm, c, keyOf(jsAtom(vm, "BYTES_PER_ELEMENT")), ofInt(SIZES[i]), 0);
        jsDefine(vm, vm.protos[PR_TYPED0 + i], keyOf(jsAtom(vm, "BYTES_PER_ELEMENT")), ofInt(SIZES[i]), 0);
    }
    jsClass(vm, "DataView", FN {
        if (a.target == UNDEF || !isClass(a[0], O_BUFFER)) return jsThrow(vm, E_TYPE, "a DataView needs a buffer");
        size_t all = reinterpret_cast<size_t>(objOf(a[0])->host.q);
        double off = TRY(jsInteger(vm, a[1]));
        double n = a[2] == UNDEF ? static_cast<double>(all) - off : jsInteger(vm, a[2]);
        if (vm.thrown) return UNDEF;
        if (off < 0 || n < 0 || off + n > static_cast<double>(all)) return jsThrow(vm, E_RANGE, "outside of the buffer");
        Obj* o = jsObject(vm, jsProtoFor(vm, a.target, PR_VIEW), O_VIEW);
        o->slot.s[0] = a[0]; o->slot.s[1] = ofInt(static_cast<int32_t>(off)); o->slot.s[2] = ofInt(static_cast<int32_t>(n)); o->slot.s[3] = UNDEF;
        return vm.thrown ? UNDEF : of(o);
    }, 1, PR_VIEW);
    p = vm.protos[PR_VIEW];
    static const char* const KINDS[] = {"Int8", "Uint8", "", "Int16", "Uint16", "Int32", "Uint32", "Float32", "Float64", "BigInt64", "BigUint64"};
    for (int i = 0; i <= T_U64; i++) if (i != T_U8C) for (int s = 0; s < 2; s++) { char name[20]; formatText(name, sizeof(name), "%s%s", s ? "set" : "get", KINDS[i]); jsMethod(vm, p, name, viewCall, s + 1, i | s << 5); }
    static const Native VIEW_INFO = FN { if (!isClass(a.self, O_VIEW)) return jsThrow(vm, E_TYPE, "this is not a DataView"); return objOf(a.self)->slot.s[a.callee->nat.magic]; };
    jsGetter(vm, p, "buffer", VIEW_INFO, nullptr, 0);
    jsGetter(vm, p, "byteOffset", VIEW_INFO, nullptr, 1);
    jsGetter(vm, p, "byteLength", VIEW_INFO, nullptr, 2);
    jsTag(vm, p, "DataView");

    // Intl
    Obj* intl = jsObject(vm);
    static const struct { const char* name; const char* method; int8_t call, parts; } K[] = {{"DateTimeFormat", nullptr, 0, 1}, {"NumberFormat", nullptr, 0, 1}, {"Collator", nullptr, 0, 0}, {"PluralRules", "select", 2, 0}, {"RelativeTimeFormat", "format", 3, 0}, {"ListFormat", "format", 4, 0}, {"Segmenter", "segment", 5, 0}, {"DisplayNames", "of", 6, 0}};
    for (int i = 0; i < 8; i++) {
        c = jsMethod(vm, intl, K[i].name, intlNew, 0, i);
        c->b |= OF_NEW;
        p = jsObject(vm);
        jsDefine(vm, c, of(vm.at.prototype_), of(p), 0);
        jsDefine(vm, p, of(vm.at.constructor_), of(c), P_METHOD);
        jsMethod(vm, p, "resolvedOptions", intlCall, 0, 0);
        if (K[i].parts) jsMethod(vm, p, "formatToParts", intlCall, 1, 1);
        if (K[i].method) jsMethod(vm, p, K[i].method, intlCall, 1, K[i].call);
        jsMethod(vm, c, "supportedLocalesOf", intlCall, 1, 7);
    }
    jsMethod(vm, intl, "getCanonicalLocales", intlCall, 1, 8);
    jsTag(vm, intl, "Intl");
    jsDefine(vm, vm.global, keyOf(jsAtom(vm, "Intl")), of(intl), P_METHOD);
}
