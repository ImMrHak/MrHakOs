#include <page.hpp>
#include <string.hpp>
#include <ui.hpp>

// Pictures to PNG files (RFC 1950, 1951, PNG specification), for screenshots. The packing is a
// simple one: each row as the difference to the one above, repeats found by one guess, fixed codes.

namespace ui {

struct Packer {
    Buffer& b;
    uint32_t bits = 0;
    int count = 0;
    bool ok = true;
    void put(uint32_t v, int n) { bits |= v << count; count += n; while (count >= 8) { const char c = static_cast<char>(bits); ok = b.append(&c, 1) && ok; bits >>= 8; count -= 8; } }
    void code(uint32_t v, int n) { uint32_t r = 0; for (int i = 0; i < n; i++) r |= (v >> i & 1) << (n - 1 - i); put(r, n); } // these begin with the highest bit
    void letter(int v) { if (v < 144) code(static_cast<uint32_t>(0x30 + v), 8); else if (v < 256) code(static_cast<uint32_t>(0x190 + v - 144), 9); else if (v < 280) code(static_cast<uint32_t>(v - 256), 7); else code(static_cast<uint32_t>(0xC0 + v - 280), 8); }
    void repeat(int length, int far) {
        int s = 257, at = 3;
        for (int extra = 0;; s++) {
            extra = s < 265 ? 0 : s == 285 ? 0 : (s - 261) / 4;
            const int next = at + (1 << extra);
            if (length == 258) { letter(285); break; }
            if (length < next) { letter(s); put(static_cast<uint32_t>(length - at), extra); break; }
            at = next;
        }
        int d = 0;
        at = 1;
        for (;; d++) {
            const int extra = d < 4 ? 0 : d / 2 - 1, next = at + (1 << extra);
            if (far < next) { code(static_cast<uint32_t>(d), 5); put(static_cast<uint32_t>(far - at), extra); break; }
            at = next;
        }
    }
};
static uint32_t g_crc[256];
static uint32_t crcOf(uint32_t c, const void* data, size_t n) {
    if (!g_crc[1]) for (uint32_t i = 0; i < 256; i++) { uint32_t v = i; for (int k = 0; k < 8; k++) v = v & 1 ? 0xEDB88320 ^ v >> 1 : v >> 1; g_crc[i] = v; }
    const uint8_t* p = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < n; i++) c = g_crc[(c ^ p[i]) & 255] ^ c >> 8;
    return c;
}
static void big(uint8_t* p, uint32_t v) { p[0] = static_cast<uint8_t>(v >> 24); p[1] = static_cast<uint8_t>(v >> 16); p[2] = static_cast<uint8_t>(v >> 8); p[3] = static_cast<uint8_t>(v); }
static bool chunk(Buffer& out, const char* kind, const void* data, size_t n) {
    uint8_t h[8], t[4];
    big(h, static_cast<uint32_t>(n)); memcpy(h + 4, kind, 4);
    big(t, ~crcOf(crcOf(0xFFFFFFFF, h + 4, 4), data, n));
    return out.append(h, 8) && (!n || out.append(data, n)) && out.append(t, 4);
}
bool pngMake(const uint32_t* px, int w, int h, int across, Buffer& out) {
    const size_t line = static_cast<size_t>(w) * 3 + 1, all = line * static_cast<size_t>(h);
    uint8_t* raw = static_cast<uint8_t*>(kmallocAny(all));
    int32_t* seen = static_cast<int32_t*>(kmallocAny(sizeof(int32_t) << 15));
    Buffer z;
    z.limit = out.limit = 256u << 20;
    bool ok = raw && seen;
    if (ok) {
        for (int y = 0; y < h; y++) {
            uint8_t* r = raw + line * static_cast<size_t>(y);
            const uint32_t *p = px + static_cast<size_t>(y) * static_cast<size_t>(across), *up = y ? p - across : nullptr;
            *r++ = y ? 2 : 0;
            for (int x = 0; x < w; x++) for (int k = 16; k >= 0; k -= 8) *r++ = static_cast<uint8_t>((p[x] >> k) - (up ? up[x] >> k : 0));
        }
        for (int i = 0; i < 1 << 15; i++) seen[i] = -1;
        uint32_t a = 1, b = 0;
        for (size_t i = 0; i < all;) { const size_t end = i + 5552 < all ? i + 5552 : all; for (; i < end; i++) { a += raw[i]; b += a; } a %= 65521; b %= 65521; }
        z.append("\x78\x01", 2);
        Packer k{z};
        k.put(1, 1); k.put(1, 2);
        for (size_t i = 0; i < all && k.ok;) {
            int length = 0;
            size_t from = 0;
            if (i + 4 <= all) {
                uint32_t v;
                memcpy(&v, raw + i, 4);
                int32_t& s = seen[(v * 2654435761u) >> 17];
                if (s >= 0 && i - static_cast<size_t>(s) <= 32768) { from = static_cast<size_t>(s); while (length < 258 && i + static_cast<size_t>(length) < all && raw[from + static_cast<size_t>(length)] == raw[i + static_cast<size_t>(length)]) length++; }
                s = static_cast<int32_t>(i);
            }
            if (length >= 4) { k.repeat(length, static_cast<int>(i - from)); i += static_cast<size_t>(length); } else k.letter(raw[i++]);
        }
        k.letter(256);
        k.put(0, 7);
        uint8_t t[4], head[13] = {};
        big(t, b << 16 | a);
        big(head, static_cast<uint32_t>(w)); big(head + 4, static_cast<uint32_t>(h)); head[8] = 8; head[9] = 2;
        ok = k.ok && z.append(t, 4) && out.append("\x89PNG\r\n\x1a\n", 8) && chunk(out, "IHDR", head, 13) && chunk(out, "IDAT", z.data, z.len) && chunk(out, "IEND", nullptr, 0);
    }
    kfree(raw); kfree(seen);
    z.release();
    return ok;
}

} // namespace ui
