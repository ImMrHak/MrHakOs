#include <stdint.h>

// Unpacks the kernel of the disk images: raw LZMA with lc=3, lp=0, pb=0, and
// call targets made absolute beforehand, which packs better. Built by
// scripts/build/pack_kernel.py and put behind unpack.asm; the kernel has it as well,
// for firmware files (scripts/build/pack_wifi.py). One function, no data, so it
// runs wherever it lies. prob: room for 8 K numbers of 16 bits.
extern "C" __attribute__((section(".text.unpack"))) void unpack(const uint8_t* in, uint8_t* out, uint32_t size, uint16_t* prob) {
    enum { MATCH = 0, REP = 12, REP0 = 24, REP1 = 36, REP2 = 48, LONG0 = 60, SLOT = 72, SPEC = 328, ALIGN = 456, LEN = 472, REPLEN = 1000, LITERAL = 1528, ALL = LITERAL + 0x300 * 8 };
    for (uint32_t i = 0; i < ALL; i++) prob[i] = 1024;
    uint32_t range = 0xFFFFFFFF, code = 0, state = 0, r0 = 0, r1 = 0, r2 = 0, r3 = 0;
    for (int i = 0; i < 5; i++) code = code << 8 | *in++;
    auto bit = [&](uint16_t* p) -> uint32_t {
        uint32_t bound = (range >> 11) * *p, b = code >= bound;
        if (b) { range -= bound; code -= bound; *p = static_cast<uint16_t>(*p - (*p >> 5)); }
        else { range = bound; *p = static_cast<uint16_t>(*p + ((2048 - *p) >> 5)); }
        if (range < 1u << 24) { range <<= 8; code = code << 8 | *in++; }
        return b;
    };
    auto tree = [&](uint16_t* p, int bits) { uint32_t m = 1; for (int i = 0; i < bits; i++) m = m << 1 | bit(p + m); return m - (1u << bits); };
    auto back = [&](uint16_t* p, int bits) { uint32_t m = 1, v = 0; for (int i = 0; i < bits; i++) { uint32_t b = bit(p + m); m = m << 1 | b; v |= b << i; } return v; };
    auto length = [&](uint16_t* p) { return !bit(p) ? tree(p + 2, 3) : !bit(p + 1) ? 8 + tree(p + 10, 3) : 16 + tree(p + 18, 8); };
    uint32_t at = 0;
    while (at < size) {
        if (!bit(prob + MATCH + state)) {
            uint16_t* p = prob + LITERAL + 0x300 * (at ? out[at - 1] >> 5 : 0);
            uint32_t m = 1;
            if (state >= 7) {
                uint32_t was = out[at - r0 - 1];
                while (m < 256) { uint32_t w = was >> 7 & 1; was <<= 1; uint32_t b = bit(p + ((1 + w) << 8) + m); m = m << 1 | b; if (w != b) break; }
            }
            while (m < 256) m = m << 1 | bit(p + m);
            out[at++] = static_cast<uint8_t>(m);
            state = state < 4 ? 0 : state < 10 ? state - 3 : state - 6;
            continue;
        }
        uint32_t n;
        if (bit(prob + REP + state)) {
            if (!bit(prob + REP0 + state)) {
                if (!bit(prob + LONG0 + state)) { state = state < 7 ? 9 : 11; out[at] = out[at - r0 - 1]; at++; continue; }
            } else {
                uint32_t d;
                if (!bit(prob + REP1 + state)) d = r1;
                else { if (!bit(prob + REP2 + state)) d = r2; else { d = r3; r3 = r2; } r2 = r1; }
                r1 = r0; r0 = d;
            }
            n = length(prob + REPLEN);
            state = state < 7 ? 8 : 11;
        } else {
            r3 = r2; r2 = r1; r1 = r0;
            n = length(prob + LEN);
            state = state < 7 ? 7 : 10;
            uint32_t slot = tree(prob + SLOT + ((n < 3 ? n : 3) << 6), 6);
            r0 = slot;
            if (slot >= 4) {
                int extra = static_cast<int>(slot >> 1) - 1;
                r0 = (2 | (slot & 1)) << extra;
                if (slot < 14) r0 += back(prob + SPEC + r0 - slot, extra);
                else {
                    uint32_t v = 0;
                    for (int i = extra - 4; i; i--) { range >>= 1; uint32_t b = code >= range; if (b) code -= range; v = v << 1 | b; if (range < 1u << 24) { range <<= 8; code = code << 8 | *in++; } }
                    r0 += (v << 4) + back(prob + ALIGN, 4);
                }
            }
        }
        for (n += 2; n && at < size; n--, at++) out[at] = out[at - r0 - 1];
    }
    for (uint32_t i = 0; i + 5 < size; i++) if ((out[i] & 0xFE) == 0xE8) { // the same walk as in pack_kernel.py
        uint32_t v = 0;
        for (int k = 3; k >= 0; k--) v = v << 8 | out[i + 1 + static_cast<uint32_t>(k)];
        if (v < size) v -= i;
        else if (i && v >= 0u - i) v += size;
        for (uint32_t k = 0; k < 4; k++) out[i + 1 + k] = static_cast<uint8_t>(v >> 8 * k);
        i += 4;
    }
}
