#ifndef DRAW_HPP
#define DRAW_HPP

#include <stdint.h>

// Integer helpers for the boot animation and the desktop.
static const uint32_t C_DARK = 0x0E1218, C_BLUE = 0x5DA4F0, C_VIOLET = 0xBF83E8, C_WHITE = 0xF4F7FB;

inline uint32_t mix(uint32_t a, uint32_t b, int part) { // part of b, 0-255
    if (part <= 0) return a;
    if (part > 255) part = 255;
    uint32_t v = 0;
    for (int s = 0; s < 24; s += 8) v |= ((a >> s & 255) * static_cast<uint32_t>(255 - part) + (b >> s & 255) * static_cast<uint32_t>(part)) / 255 << s;
    return v;
}
inline int root(uint32_t v) {
    uint32_t r = 0;
    for (uint32_t bit = 1u << 15; bit; bit >>= 1) if ((r | bit) * (r | bit) <= v) r |= bit;
    return static_cast<int>(r);
}
// 0-1023 clockwise from the top.
inline int angleOf(int x, int y) {
    int ax = x < 0 ? -x : x, ay = y < 0 ? -y : y;
    if (!ax && !ay) return 0;
    int small = ax < ay ? ax : ay, big = ax < ay ? ay : ax, t = small * 256 / big;
    int a = (t * (200 + (256 - t) * 70 / 256)) / 400;       // arctangent of up to 45 degrees = 128
    if (ax > ay) a = 256 - a;                                // from the vertical axis
    return (y < 0 ? (x >= 0 ? a : 1024 - a) : (x >= 0 ? 512 - a : 512 + a)) & 1023;
}
// Of 0-1023 for a full turn; -1024 to 1024.
inline int sine(int a) {
    a &= 1023;
    int half = a & 511, p = half * (512 - half);            // Bhaskara's approximation
    int v = 4 * 1024 * (p / 16) / ((5 * 512 * 512 / 4 - p) / 16);
    return a < 512 ? v : -v;
}
inline int cosine(int a) { return sine(a + 256); }
// Fast at first, then slower. 0-255 while t goes from 0 to length.
inline int ease(int t, int length) {
    if (t >= length) return 255;
    if (t <= 0) return 0;
    int left = 255 - t * 255 / length;
    return 255 - left * left / 255 * left / 255;
}
#endif
