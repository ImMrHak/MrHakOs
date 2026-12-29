#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.hpp>

// The keys of a USB keyboard that its simple reports leave out: loudness, playing, brightness.
// They come in reports whose layout the device describes itself (HID 1.11, chapter 6.2.2;
// their numbers are in the HID usage tables, page 12).

struct HidKeys {
    struct One { uint8_t id; uint16_t bit; uint8_t code; };                 // a bit for one key
    struct Many { uint8_t id, size; uint16_t bit, count; int32_t low; uint32_t first, last; }; // numbers of keys that are down
    One one[24];
    Many many[4];
    int ones, manys;
    bool ids;                   // reports begin with their number
    uint16_t down;              // which of KEYS are held
};
struct HidKey { uint16_t usage; uint8_t scancode; bool again; };             // again: goes on while held
static const HidKey HID_KEYS[] = {{0xE9, 0x30, true}, {0xEA, 0x2E, true}, {0xE2, 0x20, false}, {0xCD, 0x22, false}, {0xB5, 0x19, false}, {0xB6, 0x10, false}, {0xB7, 0x24, false}, {0x6F, 0x54, true}, {0x70, 0x55, true}}; // the last two have no PC scancode: our own
static const int HID_KEY_COUNT = sizeof(HID_KEYS) / sizeof(HID_KEYS[0]);
inline int hidKeyOf(uint32_t usage) { if (usage >> 16 != 12) return -1; for (int i = 0; i < HID_KEY_COUNT; i++) if (HID_KEYS[i].usage == (usage & 0xFFFF)) return i; return -1; }

inline bool hidRead(HidKeys& k, const uint8_t* d, size_t n) { // true: there are such keys
    memset(static_cast<void*>(&k), 0, sizeof(k));
    struct State { uint32_t page, size, count, id; int32_t low; } s = {}, kept[4];
    int depth = 0, uses = 0;
    uint32_t use[32], from = 0, to = 0;
    bool range = false;
    struct { uint8_t id; uint32_t bits; } len[16] = {};
    int lens = 0;
    for (size_t at = 0; at < n;) {
        const uint8_t head = d[at++];
        if (head == 0xFE) { if (at >= n) break; at += 2u + d[at]; continue; }
        const size_t size = (head & 3) == 3 ? 4 : head & 3;
        if (size > n - at) break;
        uint32_t v = 0;
        for (size_t i = 0; i < size; i++) v |= static_cast<uint32_t>(d[at + i]) << (8 * i);
        const int32_t sv = size == 1 ? static_cast<int8_t>(v) : size == 2 ? static_cast<int16_t>(v) : static_cast<int32_t>(v);
        at += size;
        const uint32_t full = size == 4 ? v : s.page << 16 | v;
        switch (head & 0xFC) {
            case 0x04: s.page = v & 0xFFFF; break;
            case 0x14: s.low = sv; break;
            case 0x74: s.size = v; break;
            case 0x94: s.count = v; break;
            case 0x84: s.id = v & 255; k.ids = true; break;
            case 0xA4: if (depth < 4) kept[depth++] = s; break;
            case 0xB4: if (depth) s = kept[--depth]; break;
            case 0x08: if (uses < 32) use[uses++] = full; break;
            case 0x18: from = full; range = true; break;
            case 0x28: to = full; break;
            case 0x80: { // a part of a report to us
                int l = 0;
                while (l < lens && len[l].id != s.id) l++;
                if (l == lens) { if (lens == 16) return k.ones || k.manys; len[lens++] = {static_cast<uint8_t>(s.id), 0}; }
                const uint32_t bit = len[l].bits;
                if (s.size > 32 || s.count > 4096 || bit > 4096) return k.ones || k.manys;
                len[l].bits += s.size * s.count;
                if (v & 1) ; // only filling
                else if (v & 2) { for (uint32_t i = 0; i < s.count; i++) { const uint32_t u = range ? from + i : uses ? use[i < static_cast<uint32_t>(uses) ? i : static_cast<uint32_t>(uses) - 1] : 0; const int q = range && u > to ? -1 : hidKeyOf(u); if (q >= 0 && k.ones < 24) k.one[k.ones++] = {static_cast<uint8_t>(s.id), static_cast<uint16_t>(bit + i * s.size), static_cast<uint8_t>(q)}; } }
                else if (range && from >> 16 == 12 && s.size && k.manys < 4) k.many[k.manys++] = {static_cast<uint8_t>(s.id), static_cast<uint8_t>(s.size), static_cast<uint16_t>(bit), static_cast<uint16_t>(s.count), s.low, from, to};
                uses = 0; range = false; break;
            }
            case 0x90: case 0xB0: case 0xA0: case 0xC0: uses = 0; range = false; break;
            default: break;
        }
    }
    return k.ones || k.manys;
}
inline uint32_t hidBits(const uint8_t* d, size_t n, uint32_t at, int size) { uint32_t v = 0; for (int i = 0; i < size; i++, at++) if (at / 8 < n) v |= static_cast<uint32_t>(d[at / 8] >> (at & 7) & 1) << i; return v; }
// Which of HID_KEYS are down after this report. What other reports of the device say stays as it was.
inline uint16_t hidDown(const HidKeys& k, const uint8_t* d, size_t n) {
    if (!n) return k.down;
    const uint8_t id = k.ids ? d[0] : 0;
    if (k.ids) { d++; n--; }
    uint16_t about = 0, now = 0;
    for (int i = 0; i < k.ones; i++) if (k.one[i].id == id) { about = static_cast<uint16_t>(about | 1u << k.one[i].code); if (hidBits(d, n, k.one[i].bit, 1)) now = static_cast<uint16_t>(now | 1u << k.one[i].code); }
    for (int i = 0; i < k.manys; i++) if (k.many[i].id == id) {
        const HidKeys::Many& m = k.many[i];
        for (int q = 0; q < HID_KEY_COUNT; q++) { const uint32_t u = 12u << 16 | HID_KEYS[q].usage; if (u >= m.first && u <= m.last) about = static_cast<uint16_t>(about | 1u << q); }
        for (uint32_t c = 0; c < m.count; c++) { const int q = hidKeyOf(m.first + hidBits(d, n, m.bit + c * m.size, m.size) - static_cast<uint32_t>(m.low)); if (q >= 0) now = static_cast<uint16_t>(now | 1u << q); }
    }
    return static_cast<uint16_t>((k.down & ~about) | now);
}
