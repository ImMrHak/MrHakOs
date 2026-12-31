#include <text.hpp>
#include <string.hpp>

const char* const WEEKDAYS[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
const char* const MONTHS[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};

bool appendFormatV(Buffer& b, const char* f, va_list args) {
    bool ok = true;
    while (*f) {
        const char* run = f;
        while (*f && *f != '%') f++;
        if (f != run) ok = b.append(run, static_cast<size_t>(f - run)) && ok;
        if (!*f) break;
        f++;
        bool left = false, zero = false, wide = false;
        for (;; f++) {
            if (*f == '-') left = true;
            else if (*f == '0') zero = true;
            else break;
        }
        uint32_t width = 0, precision = 0xFFFFFFFFu;
        if (*f == '*') { int w = va_arg(args, int); if (w < 0) { left = true; w = -w; } width = static_cast<uint32_t>(w); f++; }
        while (*f >= '0' && *f <= '9') width = width * 10 + static_cast<uint32_t>(*f++ - '0');
        if (*f == '.') {
            f++;
            precision = 0;
            if (*f == '*') { precision = static_cast<uint32_t>(va_arg(args, int)); f++; }
            while (*f >= '0' && *f <= '9') precision = precision * 10 + static_cast<uint32_t>(*f++ - '0');
        }
        while (*f == 'l' || *f == 'z') { if (*f == 'l' && f[1] == 'l') { wide = true; f++; } else if (sizeof(long) == 8) wide = true; f++; }
        char tmp[24];
        const char* s = tmp;
        uint32_t len = 0;
        char kind = *f ? *f++ : '%';
        if (kind == 's') {
            s = va_arg(args, const char*);
            if (!s) s = "(null)";
            while (len < precision && s[len]) len++;
        } else if (kind == 'c') {
            tmp[len++] = static_cast<char>(va_arg(args, int));
        } else if (kind == 'd' || kind == 'u' || kind == 'x') {
            uint64_t v;
            bool negative = false;
            if (kind == 'd') {
                int64_t n = wide ? va_arg(args, long long) : va_arg(args, int);
                negative = n < 0;
                v = negative ? 0 - static_cast<uint64_t>(n) : static_cast<uint64_t>(n);
            } else v = wide ? va_arg(args, unsigned long long) : va_arg(args, unsigned int);
            uint32_t base = kind == 'x' ? 16 : 10, at = sizeof(tmp);
            do { tmp[--at] = "0123456789abcdef"[v % base]; v /= base; } while (v);
            if (negative && zero && width) { ok = b.append("-", 1) && ok; width--; }
            else if (negative) tmp[--at] = '-';
            s = tmp + at;
            len = sizeof(tmp) - at;
        } else tmp[len++] = kind;
        if (!left) for (uint32_t i = len; i < width; i++) ok = b.append(zero && kind != 's' ? "0" : " ", 1) && ok;
        ok = b.append(s, len) && ok;
        if (left) for (uint32_t i = len; i < width; i++) ok = b.append(" ", 1) && ok;
    }
    return ok;
}

bool appendFormat(Buffer& b, const char* f, ...) {
    va_list args;
    va_start(args, f);
    bool ok = appendFormatV(b, f, args);
    va_end(args);
    return ok;
}

void formatTextV(char* out, uint32_t cap, const char* f, va_list args) {
    Buffer b;
    appendFormatV(b, f, args);
    copyText(out, cap, b.text());
    b.release();
}
void formatText(char* out, uint32_t cap, const char* f, ...) {
    Buffer b;
    va_list args;
    va_start(args, f);
    appendFormatV(b, f, args);
    va_end(args);
    copyText(out, cap, b.text());
    b.release();
}

bool startsWith(const char* t, const char* p) {
    while (*p) if (*t++ != *p++) return false;
    return true;
}
bool endsWith(const char* t, const char* s) {
    size_t a = strlen(t), b = strlen(s);
    return a >= b && strcmp(t + a - b, s) == 0;
}
const char* findText(const char* h, const char* n) {
    for (;; h++) {
        if (startsWith(h, n)) return h;
        if (!*h) return nullptr;
    }
}
char lowerChar(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }
bool sameNoCase(const char* a, const char* b) {
    while (*a && lowerChar(*a) == lowerChar(*b)) { a++; b++; }
    return lowerChar(*a) == lowerChar(*b);
}
void copyText(char* out, uint32_t cap, const char* t) {
    uint32_t i = 0;
    for (; t[i] && i + 1 < cap; i++) out[i] = t[i];
    out[i] = '\0';
}
bool parseNumber(const char* t, uint32_t* out, uint32_t max) {
    if (!*t) return false;
    uint64_t v = 0;
    for (; *t; t++) {
        if (*t < '0' || *t > '9') return false;
        v = v * 10 + static_cast<uint32_t>(*t - '0');
        if (v > max) return false;
    }
    *out = static_cast<uint32_t>(v);
    return true;
}
bool parseIpv4(const char* t, uint32_t* out) {
    uint32_t ip = 0;
    for (int part = 0; part < 4; part++) {
        if (part && *t++ != '.') return false;
        uint32_t v = 0;
        int digits = 0;
        while (*t >= '0' && *t <= '9' && digits < 4) { v = v * 10 + static_cast<uint32_t>(*t++ - '0'); digits++; }
        if (!digits || digits > 3 || v > 255) return false;
        ip = (ip << 8) | v;
    }
    if (*t) return false;
    *out = ip;
    return true;
}
bool parseIpv6Bytes(const char* t, uint8_t out[16]) {
    uint16_t part[8] = {};
    int n = 0, gap = -1;
    if (*t == ':') { if (t[1] != ':') return false; }
    while (*t) {
        if (t[0] == ':' && t[1] == ':') {
            if (gap >= 0) return false;
            gap = n;
            t += 2;
            if (!*t) break;
        } else if (n) { if (*t++ != ':') return false; }
        if (n == 8) return false;
        const char* start = t;
        uint32_t v = 0;
        int digits = 0;
        for (; digits < 5; t++, digits++) {
            char c = lowerChar(*t);
            if (c >= '0' && c <= '9') v = v * 16 + static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') v = v * 16 + static_cast<uint32_t>(c - 'a' + 10);
            else break;
        }
        uint32_t four;
        if (*t == '.' && n <= 6 && parseIpv4(start, &four)) { part[n++] = static_cast<uint16_t>(four >> 16); part[n++] = static_cast<uint16_t>(four); break; }
        if (!digits || digits > 4) return false;
        part[n++] = static_cast<uint16_t>(v);
    }
    if (gap < 0 ? n != 8 : n > 7) return false;
    for (int i = 0; i < 16; i++) out[i] = 0;
    for (int i = 0; i < n; i++) {
        int at = 2 * (gap >= 0 && i >= gap ? 8 - n + i : i);
        out[at] = static_cast<uint8_t>(part[i] >> 8);
        out[at + 1] = static_cast<uint8_t>(part[i]);
    }
    return true;
}
const char* ipText(uint32_t ip) {
    static char text[8][16];
    static int next = 0;
    char* t = text[next = (next + 1) & 7];
    formatText(t, 16, "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
    return t;
}

// Civil-calendar arithmetic (Howard Hinnant's algorithms).
int64_t joinTime(int y, int m, int d, int hh, int mm, int ss) {
    y -= m <= 2;
    int era = (y >= 0 ? y : y - 399) / 400, yoe = y - era * 400;
    int doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1, doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return (static_cast<int64_t>(era) * 146097 + doe - 719468) * 86400 + hh * 3600 + mm * 60 + ss;
}
DateTime splitTime(int64_t t) {
    int64_t days = t / 86400;
    int rest = static_cast<int>(t % 86400);
    if (rest < 0) { rest += 86400; days--; }
    DateTime r;
    r.hour = rest / 3600; r.minute = rest / 60 % 60; r.second = rest % 60;
    r.weekday = static_cast<int>(((days % 7) + 11) % 7);
    int z = static_cast<int>(days) + 719468, era = (z >= 0 ? z : z - 146096) / 146097, doe = z - era * 146097;
    int yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int mp = (5 * doy + 2) / 153;
    r.day = doy - (153 * mp + 2) / 5 + 1;
    r.month = mp < 10 ? mp + 3 : mp - 9;
    r.year = yoe + era * 400 + (r.month <= 2);
    return r;
}

#if !defined(__x86_64__)
// 64-bit division for the 32-bit kernel: there is no compiler runtime library.
extern "C" uint64_t __udivmoddi4(uint64_t n, uint64_t d, uint64_t* rem) {
    uint64_t q = 0, r = 0;
    for (int i = 63; i >= 0; i--) {
        r = (r << 1) | ((n >> i) & 1);
        if (r >= d) { r -= d; q |= 1ull << i; }
    }
    if (rem) *rem = r;
    return q;
}
// Shifts in halves: written with a 64-bit shift they would call themselves.
extern "C" uint64_t __ashldi3(uint64_t v, int by) {
    uint32_t low = static_cast<uint32_t>(v), high = static_cast<uint32_t>(v >> 32), n = static_cast<uint32_t>(by) & 63;
    if (n >= 32) { high = low << (n - 32); low = 0; } else if (n) { high = high << n | low >> (32 - n); low <<= n; }
    return static_cast<uint64_t>(high) << 32 | low;
}
extern "C" uint64_t __lshrdi3(uint64_t v, int by) {
    uint32_t low = static_cast<uint32_t>(v), high = static_cast<uint32_t>(v >> 32), n = static_cast<uint32_t>(by) & 63;
    if (n >= 32) { low = high >> (n - 32); high = 0; } else if (n) { low = low >> n | high << (32 - n); high >>= n; }
    return static_cast<uint64_t>(high) << 32 | low;
}
extern "C" uint64_t __udivdi3(uint64_t n, uint64_t d) { return __udivmoddi4(n, d, nullptr); }
extern "C" uint64_t __umoddi3(uint64_t n, uint64_t d) { uint64_t r; __udivmoddi4(n, d, &r); return r; }
extern "C" int64_t __divdi3(int64_t n, int64_t d) {
    uint64_t q = __udivmoddi4(n < 0 ? 0 - static_cast<uint64_t>(n) : static_cast<uint64_t>(n), d < 0 ? 0 - static_cast<uint64_t>(d) : static_cast<uint64_t>(d), nullptr);
    return static_cast<int64_t>((n < 0) != (d < 0) ? 0 - q : q);
}
extern "C" int64_t __moddi3(int64_t n, int64_t d) {
    uint64_t r;
    __udivmoddi4(n < 0 ? 0 - static_cast<uint64_t>(n) : static_cast<uint64_t>(n), d < 0 ? 0 - static_cast<uint64_t>(d) : static_cast<uint64_t>(d), &r);
    return static_cast<int64_t>(n < 0 ? 0 - r : r);
}
#endif

void humanSize(char* t, uint32_t cap, uint64_t n) {
    static const char UNITS[] = "KMGT";
    if (n < 1024) { formatText(t, cap, "%u", static_cast<uint32_t>(n)); return; }
    int u = 0;
    uint64_t tenths = n * 10 / 1024;
    while (tenths >= 10240 && u < 3) { tenths /= 1024; u++; }
    if (tenths < 100) formatText(t, cap, "%u.%u%c", static_cast<uint32_t>(tenths / 10), static_cast<uint32_t>(tenths % 10), UNITS[u]);
    else formatText(t, cap, "%u%c", static_cast<uint32_t>((tenths + 9) / 10), UNITS[u]);
}
