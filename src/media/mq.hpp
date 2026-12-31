#pragma once
#include <stddef.h>
#include <stdint.h>

// The arithmetic decoder that JBIG2 and JPEG 2000 share. Every yes or no is stored in less than
// a bit, the better it could be foreseen from what lies around it (its context).
// Reference: ITU-T T.88 annex E, T.800 annex C.
struct MqDecoder {
    const uint8_t *p, *end;
    uint32_t c, a;
    int left;
    uint32_t byteAt(const uint8_t* q) const { return q < end ? *q : 0xFF; }
    void next() {
        if (byteAt(p) == 0xFF) {
            const uint32_t b = byteAt(p + 1);
            if (b > 0x8F) { c += 0xFF00; left = 8; } // a mark, or the end: ones without end
            else { p++; c += b << 9; left = 7; }
        } else { p++; c += byteAt(p) << 8; left = 8; }
    }
    void start(const uint8_t* d, size_t n) {
        p = d; end = d + n;
        c = byteAt(p) << 16;
        next();
        c <<= 7;
        left -= 7;
        a = 0x8000;
    }
    int bit(uint8_t& state) { // state: which line of the table << 1 | the likelier answer
        struct Line { uint16_t q; uint8_t more, less, turn; };
        static const Line T[47] = {{0x5601, 1, 1, 1}, {0x3401, 2, 6, 0}, {0x1801, 3, 9, 0}, {0x0AC1, 4, 12, 0}, {0x0521, 5, 29, 0}, {0x0221, 38, 33, 0}, {0x5601, 7, 6, 1}, {0x5401, 8, 14, 0}, {0x4801, 9, 14, 0}, {0x3801, 10, 14, 0},
            {0x3001, 11, 17, 0}, {0x2401, 12, 18, 0}, {0x1C01, 13, 20, 0}, {0x1601, 29, 21, 0}, {0x5601, 15, 14, 1}, {0x5401, 16, 14, 0}, {0x5101, 17, 15, 0}, {0x4801, 18, 16, 0}, {0x3801, 19, 17, 0}, {0x3401, 20, 18, 0},
            {0x3001, 21, 19, 0}, {0x2801, 22, 19, 0}, {0x2401, 23, 20, 0}, {0x2201, 24, 21, 0}, {0x1C01, 25, 22, 0}, {0x1801, 26, 23, 0}, {0x1601, 27, 24, 0}, {0x1401, 28, 25, 0}, {0x1201, 29, 26, 0}, {0x1101, 30, 27, 0},
            {0x0AC1, 31, 28, 0}, {0x09C1, 32, 29, 0}, {0x08A1, 33, 30, 0}, {0x0521, 34, 31, 0}, {0x0441, 35, 32, 0}, {0x02A1, 36, 33, 0}, {0x0221, 37, 34, 0}, {0x0141, 38, 35, 0}, {0x0111, 39, 36, 0}, {0x0085, 40, 37, 0},
            {0x0049, 41, 38, 0}, {0x0025, 42, 39, 0}, {0x0015, 43, 40, 0}, {0x0009, 44, 41, 0}, {0x0005, 45, 42, 0}, {0x0001, 45, 43, 0}, {0x5601, 46, 46, 0}};
        const Line& t = T[state >> 1];
        const int likely = state & 1;
        int d = likely;
        a -= t.q;
        if (c >> 16 >= t.q) {
            c -= static_cast<uint32_t>(t.q) << 16;
            if (a & 0x8000) return d;
            if (a < t.q) { d = 1 - likely; state = static_cast<uint8_t>(t.less << 1 | (likely ^ t.turn)); } else state = static_cast<uint8_t>(t.more << 1 | likely);
        } else {
            if (a < t.q) state = static_cast<uint8_t>(t.more << 1 | likely); else { d = 1 - likely; state = static_cast<uint8_t>(t.less << 1 | (likely ^ t.turn)); }
            a = t.q;
        }
        do { if (!left) next(); a <<= 1; c <<= 1; left--; } while (!(a & 0x8000));
        return d;
    }
};
