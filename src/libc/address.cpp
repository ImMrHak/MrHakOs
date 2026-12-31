#include <network.hpp>
#include <crypto.hpp>
#include <string.hpp>
#include <text.hpp>

// Addresses of IPv4 and IPv6 as text and back.
static uint32_t rd16(const uint8_t* p) { return static_cast<uint32_t>(p[0] << 8 | p[1]); }
IpAddr ipFrom4(uint32_t ip) {
    IpAddr a;
    memset(&a, 0, sizeof(a));
    a.b[10] = a.b[11] = 0xFF;
    for (int i = 0; i < 4; i++) a.b[12 + i] = static_cast<uint8_t>(ip >> (24 - 8 * i));
    return a;
}
bool parseIpv6(const char* text, IpAddr* out) { return parseIpv6Bytes(text, out->b); }
bool parseIpAddr(const char* t, IpAddr* out) {
    uint32_t four;
    if (parseIpv4(t, &four)) { *out = ipFrom4(four); return true; }
    return parseIpv6(t, out);
}
const char* ipText(const IpAddr& ip) {
    static char text[8][42];
    static int turn = 0;
    if (ip.v4()) return ipText(ip.ip4());
    char* t = text[turn = (turn + 1) & 7];
    int best = -1, bestLen = 1;
    for (int i = 0; i < 8; i++) {
        int j = i;
        while (j < 8 && rd16(ip.b + 2 * j) == 0) j++;
        if (j - i > bestLen) { best = i; bestLen = j - i; }
        if (j > i) i = j;
    }
    uint32_t at = 0;
    t[0] = '\0';
    for (int i = 0; i < 8; i++) {
        if (i == best) { formatText(t + at, 42 - at, "::"); at += 2; i += bestLen - 1; continue; }
        formatText(t + at, 42 - at, i && i != best + bestLen ? ":%x" : "%x", rd16(ip.b + 2 * i));
        at += static_cast<uint32_t>(strlen(t + at));
    }
    return t;
}
