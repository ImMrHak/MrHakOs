#include <page.hpp>
#include <interrupts.hpp>
#include <string.hpp>
#include <task.hpp>
#include <text.hpp>

// Pictures and the compression of web pages. All input is hostile. Integers only.
static const int64_t MOST_PIXELS = 24000000;

// ---------------------------------------------------------------------------
// Deflate
// ---------------------------------------------------------------------------
struct Codes { uint16_t count[16], symbol[288], quick[1024]; }; // quick: by the next ten bits, symbol * 16 + length; 0: a longer code
namespace { // other files have one of the same name
struct Bits {
    const uint8_t *d, *end;
    size_t hold = 0;
    int have = 0;
    bool bad = false;
    void fill() { while (have <= static_cast<int>(sizeof(size_t) * 8) - 8 && d != end) { hold |= static_cast<size_t>(*d++) << have; have += 8; } }
    uint32_t get(int n) {
        if (have < n) { fill(); if (have < n) { bad = true; return 0; } }
        uint32_t v = static_cast<uint32_t>(hold) & ((1u << n) - 1);
        hold >>= n; have -= n;
        return v;
    }
    void giveBack() { d -= have / 8; hold = 0; have = 0; } // whole bytes that were not needed
    int code(const Codes& c) {
        if (have < 15) fill();
        int q = c.quick[hold & 1023];
        if (q && (q & 15) <= have) { hold >>= q & 15; have -= q & 15; return q >> 4; }
        int v = 0, first = 0, index = 0;
        for (int len = 1; len < 16; len++) {
            v |= static_cast<int>(get(1));
            if (bad) return -1;
            int n = c.count[len];
            if (v - n < first) return c.symbol[index + v - first];
            index += n; first = (first + n) << 1; v <<= 1;
        }
        bad = true;
        return -1;
    }
};
}
static bool makeCodes(Codes& c, const uint8_t* len, int n) {
    memset(&c, 0, sizeof(c));
    for (int i = 0; i < n; i++) c.count[len[i]]++;
    c.count[0] = 0;
    int left = 1;
    uint16_t at[16];
    at[1] = 0;
    for (int i = 1; i < 16; i++) { left = left * 2 - c.count[i]; if (left < 0) return false; if (i < 15) at[i + 1] = static_cast<uint16_t>(at[i] + c.count[i]); }
    for (int i = 0; i < n; i++) if (len[i]) c.symbol[at[len[i]]++] = static_cast<uint16_t>(i);
    int code = 0, k = 0;
    for (int l = 1; l <= 10; l++, code <<= 1) for (int i = 0; i < c.count[l]; i++, code++, k++) {
        int back = 0; // the first bit of a code comes first
        for (int b = 0; b < l; b++) if (code >> b & 1) back |= 1 << (l - 1 - b);
        for (; back < 1024; back += 1 << l) c.quick[back] = static_cast<uint16_t>(c.symbol[k] << 4 | l);
    }
    return true;
}
// Room for more output; Buffer::append would check and copy byte by byte.
static bool roomFor(Buffer& b, size_t more) {
    if (b.cap > b.len + more + 1) return true;
    size_t to = b.cap ? b.cap * 2 : 65536;
    while (to < b.len + more + 1) to *= 2;
    char* t = static_cast<char*>(krealloc(b.data, to));
    if (!t) return false;
    b.data = t;
    b.cap = to;
    return true;
}
static bool inflateBits(Bits& b, Buffer& out, size_t limit) {
    TaskOpen open;
    static const uint16_t LENGTH[] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const uint8_t LENGTH_BITS[] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const uint16_t BACK[] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
    static const uint8_t ORDER[] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    Codes* codes = static_cast<Codes*>(kmallocAny(sizeof(Codes) * 2));
    if (!codes) return false;
    size_t start = out.len;
    bool last = false, ok = true;
    int work = 0;
    while (ok && !last) {
        last = b.get(1);
        uint32_t type = b.get(2);
        if (b.bad) { ok = false; break; }
        if (type == 0) {
            b.giveBack();
            if (b.end - b.d < 4) { ok = false; break; }
            size_t n = static_cast<size_t>(b.d[0] | b.d[1] << 8);
            if ((b.d[2] | b.d[3] << 8) != (~static_cast<int>(n) & 0xFFFF)) { ok = false; break; }
            b.d += 4;
            if (static_cast<size_t>(b.end - b.d) < n || out.len - start + n > limit || !roomFor(out, n)) { ok = false; break; }
            memcpy(out.data + out.len, b.d, n);
            out.len += n;
            b.d += n;
            continue;
        }
        uint8_t len[320];
        memset(len, 0, sizeof(len));
        if (type == 1) {
            for (int i = 0; i < 288; i++) len[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
            makeCodes(codes[0], len, 288);
            for (int i = 0; i < 30; i++) len[i] = 5;
            makeCodes(codes[1], len, 30);
        } else if (type == 2) {
            int nl = static_cast<int>(b.get(5)) + 257, nd = static_cast<int>(b.get(5)) + 1, nc = static_cast<int>(b.get(4)) + 4;
            if (nl > 286 || nd > 30) { ok = false; break; }
            for (int i = 0; i < nc; i++) len[ORDER[i]] = static_cast<uint8_t>(b.get(3));
            if (b.bad || !makeCodes(codes[0], len, 19)) { ok = false; break; }
            memset(len, 0, sizeof(len));
            for (int i = 0; ok && i < nl + nd;) {
                int s = b.code(codes[0]);
                if (s < 0) { ok = false; break; }
                if (s < 16) { len[i++] = static_cast<uint8_t>(s); continue; }
                uint8_t v = 0;
                int n;
                if (s == 16) { if (!i) { ok = false; break; } v = len[i - 1]; n = 3 + static_cast<int>(b.get(2)); }
                else n = s == 17 ? 3 + static_cast<int>(b.get(3)) : 11 + static_cast<int>(b.get(7));
                if (i + n > nl + nd) { ok = false; break; }
                while (n--) len[i++] = v;
            }
            if (!ok || b.bad || !makeCodes(codes[0], len, nl) || !makeCodes(codes[1], len + nl, nd)) { ok = false; break; }
        } else { ok = false; break; }
        for (;;) {
            if ((++work & 0x3FFFF) == 0) interruptRequested();
            int s = b.code(codes[0]);
            if (s < 0) { ok = false; break; }
            if (s == 256) break;
            if (out.len - start >= limit || !roomFor(out, 300)) { ok = false; break; }
            if (s < 256) { out.data[out.len++] = static_cast<char>(s); continue; }
            s -= 257;
            if (s >= 29) { ok = false; break; }
            size_t n = LENGTH[s] + b.get(LENGTH_BITS[s]);
            int q = b.code(codes[1]);
            if (q < 0 || q >= 30) { ok = false; break; }
            size_t back = BACK[q] + b.get(q < 4 ? 0 : q / 2 - 1);
            if (b.bad || back > out.len - start) { ok = false; break; }
            char* to = out.data + out.len;
            out.len += n;
            for (; n; n--, to++) *to = *(to - back);
        }
    }
    kfree(codes);
    if (out.data && roomFor(out, 1)) out.data[out.len] = '\0';
    return ok;
}
bool inflate(const uint8_t* d, size_t n, Buffer& out, size_t limit) { Bits b; b.d = d; b.end = d + n; return inflateBits(b, out, limit); }
size_t gunzipPart(const uint8_t* d, size_t n, Buffer& out, size_t limit) {
    if (n < 18 || d[0] != 0x1F || d[1] != 0x8B || d[2] != 8) return 0;
    size_t i = 10;
    uint8_t f = d[3];
    if (f & 4) i += 2u + d[i] + d[i + 1] * 256u;
    if (f & 8) { while (i < n && d[i]) i++; i++; }
    if (f & 16) { while (i < n && d[i]) i++; i++; }
    if (f & 2) i += 2;
    if (i >= n) return 0;
    Bits b;
    b.d = d + i;
    b.end = d + n;
    if (!inflateBits(b, out, limit)) return 0;
    b.giveBack();
    size_t used = static_cast<size_t>(b.d - d) + 8;
    return used <= n ? used : 0;
}
bool gunzip(const uint8_t* d, size_t n, Buffer& out, size_t limit) {
    if (n >= 18 && d[0] == 0x1F && d[1] == 0x8B && d[2] == 8) {
        size_t i = 10;
        uint8_t f = d[3];
        if (f & 4) { if (i + 2 > n) return false; i += 2u + d[i] + d[i + 1] * 256u; }
        if (f & 8) { while (i < n && d[i]) i++; i++; }
        if (f & 16) { while (i < n && d[i]) i++; i++; }
        if (f & 2) i += 2;
        return i < n && inflate(d + i, n - i, out, limit);
    }
    if (n > 2 && (d[0] & 15) == 8 && (d[0] * 256 + d[1]) % 31 == 0 && !(d[1] & 32)) return inflate(d + 2, n - 2, out, limit);
    return inflate(d, n, out, limit);
}

// ---------------------------------------------------------------------------
// Pictures
// ---------------------------------------------------------------------------
static Picture32* newPicture(int64_t w, int64_t h) {
    if (w <= 0 || h <= 0 || w > 30000 || h > 30000 || w * h > MOST_PIXELS) return nullptr;
    Picture32* p = static_cast<Picture32*>(kmallocAny(sizeof(Picture32)));
    if (!p) return nullptr;
    size_t size = static_cast<size_t>(w * h) * 4;
    *p = {static_cast<uint32_t*>(kmallocAny(size)), static_cast<int>(w), static_cast<int>(h), static_cast<int>(w), static_cast<int>(h), false, nullptr, 0};
    if (!p->px) { kfree(p); return nullptr; }
    memset(p->px, 0, size);
    return p;
}
void freeImage(Picture32*& p) { if (p) { kfree(p->px); kfree(p->source); kfree(p); } p = nullptr; }
#if defined(__x86_64__) && !defined(CAGE) // the desktop has the decoders do it
Picture32* helperDrawing(const uint8_t* d, size_t n, int w, int h);
#else
static uint32_t be32(const uint8_t* d) { return static_cast<uint32_t>(d[0]) << 24 | static_cast<uint32_t>(d[1]) << 16 | static_cast<uint32_t>(d[2]) << 8 | d[3]; }
static uint8_t clamp8(int v) { return static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v); }

static Picture32* decodePng(const uint8_t* d, size_t n, const char** problem) {
    *problem = "damaged PNG";
    if (n < 33 || memcmp(d + 12, "IHDR", 4) != 0) return nullptr;
    uint32_t w = be32(d + 16), h = be32(d + 20);
    int depth = d[24], type = d[25];
    bool laced = d[28] == 1;
    int channels = type == 0 || type == 3 ? 1 : type == 2 ? 3 : type == 4 ? 2 : type == 6 ? 4 : 0;
    if (!channels || !w || !h || w > 30000 || h > 30000 || (depth != 1 && depth != 2 && depth != 4 && depth != 8 && depth != 16)) return nullptr;
    if ((depth < 8 && channels != 1) || (type == 3 && depth == 16)) return nullptr;
    uint32_t palette[256];
    for (uint32_t& c : palette) c = 0xFF000000;
    int keyed[3] = {-1, -1, -1};
    bool clear = channels == 2 || channels == 4;
    Buffer packed;
    packed.limit = n + 1;
    for (size_t i = 8; i + 12 <= n;) {
        size_t len = be32(d + i);
        const uint8_t *id = d + i + 4, *v = d + i + 8;
        if (len > n - i - 12) len = n - i - 12; // cut off: show what there is
        if (memcmp(id, "PLTE", 4) == 0) for (size_t k = 0; k < len / 3 && k < 256; k++) palette[k] = 0xFF000000 | static_cast<uint32_t>(v[k * 3]) << 16 | static_cast<uint32_t>(v[k * 3 + 1]) << 8 | v[k * 3 + 2];
        else if (memcmp(id, "tRNS", 4) == 0) {
            clear = true;
            if (type == 3) for (size_t k = 0; k < len && k < 256; k++) palette[k] = (palette[k] & 0xFFFFFF) | static_cast<uint32_t>(v[k]) << 24;
            else for (size_t k = 0; k < 3 && k * 2 + 1 < len; k++) keyed[k] = v[k * 2] << 8 | v[k * 2 + 1];
        } else if (memcmp(id, "IDAT", 4) == 0) { if (!packed.append(v, len)) { packed.release(); return nullptr; } }
        else if (memcmp(id, "IEND", 4) == 0) break;
        i += len + 12;
    }
    Picture32* p = newPicture(w, h);
    if (!p) { packed.release(); *problem = "too large"; return nullptr; }
    p->clear = clear;
    size_t bits = static_cast<size_t>(channels * depth), step = bits < 8 ? 1 : bits / 8;
    static const uint8_t X0[] = {0, 4, 0, 2, 0, 1, 0}, Y0[] = {0, 0, 4, 0, 2, 0, 1}, DX[] = {8, 8, 4, 4, 2, 2, 1}, DY[] = {8, 8, 8, 4, 4, 2, 2};
    size_t need = 0;
    auto size = [&](int pass, uint32_t* pw, uint32_t* ph) { *pw = laced ? (w - X0[pass] + DX[pass] - 1) / DX[pass] : w; *ph = laced ? (h - Y0[pass] + DY[pass] - 1) / DY[pass] : h; if (laced && w <= X0[pass]) *pw = 0; if (laced && h <= Y0[pass]) *ph = 0; };
    for (int pass = 0; pass < (laced ? 7 : 1); pass++) { uint32_t pw, ph; size(pass, &pw, &ph); if (pw) need += ph * ((pw * bits + 7) / 8 + 1); }
    Buffer raw;
    if (packed.len > 2) inflate(reinterpret_cast<const uint8_t*>(packed.data) + 2, packed.len - 2, raw, need); // damaged data: the part before is shown
    packed.release();
    uint8_t* r = reinterpret_cast<uint8_t*>(raw.data);
    size_t at = 0;
    for (int pass = 0; pass < (laced ? 7 : 1); pass++) {
        uint32_t pw, ph;
        size(pass, &pw, &ph);
        if (!pw || !ph) continue;
        size_t row = (pw * bits + 7) / 8;
        const uint8_t* above = nullptr;
        for (uint32_t y = 0; y < ph && at + row + 1 <= raw.len; y++, at += row + 1) {
            uint8_t filter = r[at], *c = r + at + 1;
            for (size_t x = 0; x < row; x++) {
                int a = x >= step ? c[x - step] : 0, b = above ? above[x] : 0, q = above && x >= step ? above[x - step] : 0, add = 0;
                if (filter == 1) add = a;
                else if (filter == 2) add = b;
                else if (filter == 3) add = (a + b) / 2;
                else if (filter == 4) { int e = a + b - q, pa = e > a ? e - a : a - e, pb = e > b ? e - b : b - e, pc = e > q ? e - q : q - e; add = pa <= pb && pa <= pc ? a : pb <= pc ? b : q; }
                c[x] = static_cast<uint8_t>(c[x] + add);
            }
            above = c;
            uint32_t* to = p->px + static_cast<size_t>(laced ? Y0[pass] + y * DY[pass] : y) * w;
            for (uint32_t x = 0; x < pw; x++) {
                int v[4];
                if (depth < 8) v[0] = c[x * static_cast<uint32_t>(depth) / 8] >> (8 - depth - static_cast<int>(x * static_cast<uint32_t>(depth) % 8)) & ((1 << depth) - 1);
                else for (int k = 0; k < channels; k++) v[k] = depth == 8 ? c[x * static_cast<uint32_t>(channels) + static_cast<uint32_t>(k)] : c[(x * static_cast<uint32_t>(channels) + static_cast<uint32_t>(k)) * 2] << 8 | c[(x * static_cast<uint32_t>(channels) + static_cast<uint32_t>(k)) * 2 + 1];
                uint32_t alpha = 255, color;
                if (type == 3) color = palette[v[0]];
                else {
                    if (keyed[0] >= 0 && v[0] == keyed[0] && (channels < 3 || (v[1] == keyed[1] && v[2] == keyed[2]))) alpha = 0;
                    if (depth == 16) for (int k = 0; k < channels; k++) v[k] >>= 8;
                    if (depth < 8) v[0] = v[0] * 255 / ((1 << depth) - 1);
                    if (channels == 2) alpha = static_cast<uint32_t>(v[1]);
                    if (channels == 4) alpha = static_cast<uint32_t>(v[3]);
                    color = alpha << 24 | (channels < 3 ? static_cast<uint32_t>(v[0]) * 0x10101u : static_cast<uint32_t>(v[0] << 16 | v[1] << 8 | v[2]));
                }
                to[laced ? X0[pass] + x * DX[pass] : x] = color;
            }
            if ((y & 63) == 0) interruptRequested();
        }
    }
    raw.release();
    if (!at) { freeImage(p); return nullptr; }
    return p;
}

static Picture32* decodeGif(const uint8_t* d, size_t n, const char** problem) { // the first picture only
    *problem = "damaged GIF";
    if (n < 13) return nullptr;
    int w = d[6] | d[7] << 8, h = d[8] | d[9] << 8, clear = -1;
    size_t i = 13;
    const uint8_t* colors = nullptr;
    int count = 0;
    if (d[10] & 128) { count = 2 << (d[10] & 7); colors = d + i; i += static_cast<size_t>(count) * 3; }
    while (i < n && d[i] != 0x2C) {
        if (d[i] != 0x21 || i + 2 >= n) return nullptr;
        if (d[i + 1] == 0xF9 && i + 7 < n && (d[i + 3] & 1)) clear = d[i + 6];
        for (i += 2; i < n && d[i]; i += d[i] + 1u) {}
        i++;
    }
    if (i + 10 >= n) return nullptr;
    int x0 = d[i + 1] | d[i + 2] << 8, y0 = d[i + 3] | d[i + 4] << 8, iw = d[i + 5] | d[i + 6] << 8, ih = d[i + 7] | d[i + 8] << 8, flags = d[i + 9];
    i += 10;
    if (flags & 128) { count = 2 << (flags & 7); colors = d + i; i += static_cast<size_t>(count) * 3; }
    if (!colors || i >= n || iw <= 0 || ih <= 0) return nullptr;
    if (colors + count * 3 > d + n) return nullptr;
    int least = d[i++];
    if (least < 1 || least > 11) return nullptr;
    if (w < x0 + iw) w = x0 + iw;
    if (h < y0 + ih) h = y0 + ih;
    Picture32* p = newPicture(w, h);
    struct Entry { uint16_t before; uint8_t value, first; uint16_t len; };
    Entry* t = static_cast<Entry*>(kmallocAny(sizeof(Entry) * 4096));
    if (!p || !t) { kfree(t); freeImage(p); *problem = "too large"; return nullptr; }
    p->clear = true;
    int start = 1 << least, bits = least + 1, next = start + 2, before = -1, have = 0;
    for (int k = 0; k < start; k++) t[k] = {0, static_cast<uint8_t>(k), static_cast<uint8_t>(k), 1};
    uint32_t hold = 0;
    size_t left = 0;
    int64_t at = 0, all = static_cast<int64_t>(iw) * ih;
    auto line = [&](int y) { // interlaced: every 8th, 8th from 4, 4th from 2, 2nd from 1
        if (!(flags & 64)) return y;
        int a = (ih + 7) / 8, b = (ih + 3) / 8, c = (ih + 1) / 4;
        return y < a ? y * 8 : (y -= a) < b ? y * 8 + 4 : (y -= b) < c ? y * 4 + 2 : (y - c) * 2 + 1;
    };
    while (at < all) {
        while (have < bits) {
            if (!left) { if (i >= n || !d[i]) goto done; left = d[i++]; }
            if (i >= n) goto done;
            hold |= static_cast<uint32_t>(d[i++]) << have; have += 8; left--;
        }
        int code = static_cast<int>(hold & ((1u << bits) - 1));
        hold >>= bits; have -= bits;
        if (code == start) { bits = least + 1; next = start + 2; before = -1; continue; }
        if (code == start + 1) break;
        if (code > next || (code == next && before < 0) || (before < 0 && code >= start)) break;
        if (before >= 0 && next < 4096) {
            uint8_t first = code == next ? t[before].first : t[code].first;
            t[next] = {static_cast<uint16_t>(before), first, t[before].first, static_cast<uint16_t>(t[before].len + 1)};
            next++;
            if (next == 1 << bits && bits < 12) bits++;
        } else if (code >= next) break;
        int len = t[code].len;
        for (int k = code, j = len - 1; j >= 0; j--, k = t[k].before) if (at + j < all) {
            int64_t q = at + j;
            int v = t[k].value;
            if (v != clear && v < count) p->px[static_cast<int64_t>(y0 + line(static_cast<int>(q / iw))) * w + x0 + q % iw] = 0xFF000000 | static_cast<uint32_t>(colors[v * 3]) << 16 | static_cast<uint32_t>(colors[v * 3 + 1]) << 8 | colors[v * 3 + 2];
        }
        at += len;
        before = code;
    }
done:
    kfree(t);
    return p;
}

// ---- JPEG ----
struct Huff { uint8_t look[512]; uint8_t bits[17], value[256]; int most[18], delta[17]; bool set; }; // look: length for short codes, value beside it
struct Part { int id, h, v, q, dc, ac, bw, bh, w, h2, pred; int16_t* c; uint8_t* out; }; // bw, bh: blocks in memory
struct Jpeg {
    const uint8_t *d, *end;
    uint32_t hold; int have; int marker;
    uint16_t quant[4][64];
    Huff huff[2][4];
    Part part[4];
    int parts, w, h, hMax, vMax, restart, eob;
    bool progressive;
};
static const uint8_t ZIG[64] = {0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28, 35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

static void fillBits(Jpeg& j) {
    while (j.have <= 24) {
        uint32_t b = 0;
        if (!j.marker && j.d < j.end) {
            b = *j.d++;
            if (b == 0xFF) {
                while (j.d < j.end && *j.d == 0xFF) j.d++;
                uint8_t m = j.d < j.end ? *j.d++ : 0xD9;
                if (m) { j.marker = m; b = 0; }
            }
        }
        j.hold |= b << (24 - j.have);
        j.have += 8;
    }
}
static int bitsOf(Jpeg& j, int n) {
    if (!n) return 0;
    if (j.have < n) fillBits(j);
    int v = static_cast<int>(j.hold >> (32 - n));
    j.hold <<= n; j.have -= n;
    return v;
}
static int extended(Jpeg& j, int n) { if (!n) return 0; int v = bitsOf(j, n); return v < 1 << (n - 1) ? v - (1 << n) + 1 : v; }
static int symbolOf(Jpeg& j, const Huff& h) {
    if (j.have < 16) fillBits(j);
    uint32_t top = j.hold >> 24;
    if (int len = h.look[top * 2]) { j.hold <<= len; j.have -= len; return h.look[top * 2 + 1]; }
    int code = static_cast<int>(j.hold >> 16);
    for (int len = 9; len <= 16; len++) if (code < h.most[len]) { j.hold <<= len; j.have -= len; int k = (code >> (16 - len)) + h.delta[len]; return k >= 0 && k < 256 ? h.value[k] : 0; }
    j.hold <<= 16; j.have -= 16;
    return 0;
}
static void makeHuff(Huff& h) {
    int code = 0, k = 0;
    memset(h.look, 0, sizeof(h.look));
    for (int len = 1; len <= 16; len++) {
        h.delta[len] = k - code;
        for (int i = 0; i < h.bits[len]; i++, code++, k++) if (len <= 8 && k < 256) for (int q = code << (8 - len); q < (code + 1) << (8 - len) && q < 256; q++) { h.look[q * 2] = static_cast<uint8_t>(len); h.look[q * 2 + 1] = h.value[k]; }
        h.most[len] = code << (16 - len);
        code <<= 1;
    }
    h.set = true;
}
// The inverse transform in integers, first columns, then rows.
static void inverse(const int16_t* in, const uint16_t* q, uint8_t* out, size_t stride) {
    int32_t t[64];
    auto one = [](int32_t* s, int step, int32_t bias, int shift) {
        int32_t p2 = s[2 * step], p3 = s[6 * step], p1 = (p2 + p3) * 2217, t2 = p1 - p3 * 7567, t3 = p1 + p2 * 3135;
        p2 = s[0]; p3 = s[4 * step];
        int32_t t0 = (p2 + p3) * 4096, t1 = (p2 - p3) * 4096, x0 = t0 + t3 + bias, x3 = t0 - t3 + bias, x1 = t1 + t2 + bias, x2 = t1 - t2 + bias;
        t0 = s[7 * step]; t1 = s[5 * step]; t2 = s[3 * step]; t3 = s[step];
        p3 = t0 + t2; int32_t p4 = t1 + t3; p1 = t0 + t3; p2 = t1 + t2;
        int32_t p5 = (p3 + p4) * 4816;
        t0 *= 1223; t1 *= 8410; t2 *= 12586; t3 *= 6149;
        p1 = p5 - p1 * 3685; p2 = p5 - p2 * 10497; p3 *= -8034; p4 *= -1597;
        t3 += p1 + p4; t2 += p2 + p3; t1 += p2 + p4; t0 += p1 + p3;
        s[0] = (x0 + t3) >> shift; s[7 * step] = (x0 - t3) >> shift; s[step] = (x1 + t2) >> shift; s[6 * step] = (x1 - t2) >> shift;
        s[2 * step] = (x2 + t1) >> shift; s[5 * step] = (x2 - t1) >> shift; s[3 * step] = (x3 + t0) >> shift; s[4 * step] = (x3 - t0) >> shift;
    };
    for (int i = 0; i < 64; i++) { int v = in[i] * q[i]; t[i] = v > 16000 ? 16000 : v < -16000 ? -16000 : v; } // hostile numbers must not overflow
    for (int i = 0; i < 8; i++) one(t + i, 8, 512, 10);
    for (int i = 0; i < 64; i++) if (t[i] > 40000) t[i] = 40000; else if (t[i] < -40000) t[i] = -40000;
    for (int i = 0; i < 8; i++) {
        one(t + i * 8, 1, 65536 + (128 << 17), 17);
        for (int k = 0; k < 8; k++) out[static_cast<size_t>(i) * stride + static_cast<size_t>(k)] = clamp8(t[i * 8 + k]);
    }
}
static void blockOf(Jpeg& j, Part& p, int16_t* c, int from, int to, int high, int low) {
    const Huff &dc = j.huff[0][p.dc], &ac = j.huff[1][p.ac];
    if (!j.progressive) {
        int n = symbolOf(j, dc);
        p.pred += extended(j, n > 15 ? 15 : n);
        c[0] = static_cast<int16_t>(p.pred);
        for (int k = 1; k < 64;) {
            int rs = symbolOf(j, ac), r = rs >> 4, s = rs & 15;
            if (!s) { if (r != 15) break; k += 16; continue; }
            k += r;
            if (k > 63) break;
            c[ZIG[k++]] = static_cast<int16_t>(extended(j, s));
        }
        return;
    }
    if (!from) {
        if (!high) { int n = symbolOf(j, dc); p.pred += extended(j, n > 15 ? 15 : n); c[0] = static_cast<int16_t>(static_cast<uint32_t>(p.pred) << low); }
        else if (bitsOf(j, 1)) c[0] = static_cast<int16_t>(c[0] | 1 << low);
        return;
    }
    if (!high) {
        if (j.eob) { j.eob--; return; }
        for (int k = from; k <= to;) {
            int rs = symbolOf(j, ac), r = rs >> 4, s = rs & 15;
            if (!s) { if (r < 15) { j.eob = (1 << r) - 1 + (r ? bitsOf(j, r) : 0); break; } k += 16; continue; }
            k += r;
            if (k > 63) break;
            c[ZIG[k++]] = static_cast<int16_t>(extended(j, s) * (1 << low));
        }
        return;
    }
    int bit = 1 << low, k = from;
    auto refine = [&](int16_t& v) { if (bitsOf(j, 1) && !(v & bit)) v = static_cast<int16_t>(v > 0 ? v + bit : v - bit); };
    if (!j.eob) for (; k <= to; k++) {
        int rs = symbolOf(j, ac), r = rs >> 4, s = rs & 15, v = 0;
        if (!s) { if (r < 15) { j.eob = (1 << r) + (r ? bitsOf(j, r) : 0); break; } }
        else v = bitsOf(j, 1) ? bit : -bit;
        for (; k <= to; k++) {
            int16_t& q = c[ZIG[k]];
            if (q) { refine(q); continue; }
            if (!r) { if (v) q = static_cast<int16_t>(v); break; }
            r--;
        }
    }
    if (j.eob) { for (; k <= to; k++) if (c[ZIG[k]]) refine(c[ZIG[k]]); j.eob--; }
}
static bool scan(Jpeg& j, const uint8_t* s, size_t n) {
    int count = s[0];
    if (count < 1 || count > 4 || n < static_cast<size_t>(4 + count * 2)) return false;
    Part* use[4];
    for (int i = 0; i < count; i++) {
        use[i] = nullptr;
        for (int k = 0; k < j.parts; k++) if (j.part[k].id == s[1 + i * 2]) use[i] = &j.part[k];
        if (!use[i] || (s[2 + i * 2] >> 4) > 3 || (s[2 + i * 2] & 15) > 3) return false;
        use[i]->dc = s[2 + i * 2] >> 4; use[i]->ac = s[2 + i * 2] & 15;
    }
    int from = s[1 + count * 2], to = s[2 + count * 2], high = s[3 + count * 2] >> 4, low = s[3 + count * 2] & 15;
    if (!j.progressive) { from = 0; to = 63; high = low = 0; }
    if (from > to || to > 63 || low > 13 || high > 13 || (j.progressive && from && count > 1)) return false;
    auto reset = [&] { j.hold = 0; j.have = 0; j.marker = 0; j.eob = 0; for (int k = 0; k < j.parts; k++) j.part[k].pred = 0; };
    reset();
    int mw = 8 * j.hMax, mh = 8 * j.vMax, across, down;
    if (count == 1) { across = (use[0]->w + 7) / 8; down = (use[0]->h2 + 7) / 8; } else { across = (j.w + mw - 1) / mw; down = (j.h + mh - 1) / mh; }
    int left = j.restart;
    for (int y = 0; y < down; y++) {
        if ((y & 7) == 0) interruptRequested();
        for (int x = 0; x < across; x++) {
            if (j.restart && !left--) {
                if (!j.marker) { while (j.d + 1 < j.end && !(j.d[0] == 0xFF && j.d[1] >= 0xD0 && j.d[1] <= 0xD9)) j.d++; if (j.d + 1 < j.end) { j.marker = j.d[1]; j.d += 2; } }
                if (j.marker < 0xD0 || j.marker > 0xD7) return true;
                reset();
                left = j.restart - 1;
            }
            if (count == 1) blockOf(j, *use[0], use[0]->c + static_cast<size_t>(y * use[0]->bw + x) * 64, from, to, high, low);
            else for (int i = 0; i < count; i++) for (int v = 0; v < use[i]->v; v++) for (int u = 0; u < use[i]->h; u++) blockOf(j, *use[i], use[i]->c + static_cast<size_t>((y * use[i]->v + v) * use[i]->bw + x * use[i]->h + u) * 64, from, to, high, low);
            if (j.marker && j.have <= 0 && j.d >= j.end) return true;
        }
    }
    return true;
}
Picture32* decodeJpeg(const uint8_t* d, size_t n, const char** problem, bool inks) {
    *problem = "damaged JPEG";
    Jpeg* m = static_cast<Jpeg*>(kmallocAny(sizeof(Jpeg)));
    if (!m) return nullptr;
    memset(m, 0, sizeof(Jpeg));
    Jpeg& j = *m;
    j.end = d + n;
    Picture32* p = nullptr;
    bool any = false, plain = false; // plain: no brightness and colour, but RGB or CMYK as it is
    int transform = -1;
    int scans = 0;
    for (size_t i = 2; i + 4 <= n;) {
        if (d[i] != 0xFF) { i++; continue; }
        uint8_t k = d[i + 1];
        if (k == 0xFF) { i++; continue; }
        if (k == 0xD8 || k == 0 || (k >= 0xD0 && k <= 0xD7) || k == 1) { i += 2; continue; }
        if (k == 0xD9) break;
        size_t len = static_cast<size_t>(d[i + 2] << 8 | d[i + 3]);
        if (len < 2 || i + 2 + len > n) break;
        const uint8_t* s = d + i + 4;
        len -= 2;
        i += len + 4;
        if (k == 0xDB) for (size_t q = 0; q < len;) {
            int wide = s[q] >> 4, t = s[q] & 3;
            q++;
            if (q + (wide ? 128 : 64) > len) break;
            for (int z = 0; z < 64; z++) { j.quant[t][ZIG[z]] = static_cast<uint16_t>(wide ? s[q] << 8 | s[q + 1] : s[q]); q += wide ? 2 : 1; }
        } else if (k == 0xC4) for (size_t q = 0; q + 17 <= len;) {
            Huff& h = j.huff[s[q] >> 4 & 1][s[q] & 3];
            size_t total = 0;
            for (int z = 1; z <= 16; z++) total += h.bits[z] = s[q + static_cast<size_t>(z)];
            q += 17;
            if (total > 256 || q + total > len) break;
            memcpy(h.value, s + q, total);
            q += total;
            makeHuff(h);
        } else if (k == 0xDD && len >= 2) j.restart = s[0] << 8 | s[1];
        else if (k == 0xEE && len >= 12 && memcmp(s, "Adobe", 5) == 0) transform = s[11];
        else if (k == 0xC0 || k == 0xC1 || k == 0xC2) {
            if (j.parts || len < 6 || s[0] != 8) break;
            j.progressive = k == 0xC2;
            j.h = s[1] << 8 | s[2]; j.w = s[3] << 8 | s[4];
            int parts = s[5];
            if ((parts != 1 && parts != 3 && parts != 4) || len < static_cast<size_t>(6 + parts * 3) || !j.w || !j.h || static_cast<int64_t>(j.w) * j.h > MOST_PIXELS) { *problem = "too large, or an unusual JPEG"; break; }
            bool ok = true;
            j.hMax = j.vMax = 1;
            for (int z = 0; z < parts; z++) {
                Part& c = j.part[z];
                c.id = s[6 + z * 3]; c.h = s[7 + z * 3] >> 4; c.v = s[7 + z * 3] & 15; c.q = s[8 + z * 3] & 3;
                if (c.h < 1 || c.h > 4 || c.v < 1 || c.v > 4) ok = false;
                if (c.h > j.hMax) j.hMax = c.h;
                if (c.v > j.vMax) j.vMax = c.v;
            }
            if (!ok) break;
            int across = (j.w + 8 * j.hMax - 1) / (8 * j.hMax), down = (j.h + 8 * j.vMax - 1) / (8 * j.vMax);
            for (int z = 0; z < parts; z++) {
                Part& c = j.part[z];
                c.bw = across * c.h; c.bh = down * c.v;
                c.w = (j.w * c.h + j.hMax - 1) / j.hMax; c.h2 = (j.h * c.v + j.vMax - 1) / j.vMax;
                size_t size = static_cast<size_t>(c.bw) * static_cast<size_t>(c.bh) * 128;
                c.c = static_cast<int16_t*>(kmallocAny(size));
                if (!c.c) { ok = false; break; }
                memset(c.c, 0, size);
            }
            j.parts = parts;
            if (!ok) { *problem = "not enough memory"; any = false; break; }
        } else if (k >= 0xC3 && k <= 0xCF && k != 0xC8 && k != 0xCC) { *problem = "an unusual JPEG"; break; }
        else if (k == 0xDA) {
            if (!j.parts || len < 6 || ++scans > 100) break;
            j.d = d + i;
            if (!scan(j, s, len)) break;
            any = true;
            i = static_cast<size_t>(j.d - d);
            if (j.marker) i -= 2; // it was read already
            if (i < 2) break;
        }
    }
    if (any && j.parts) p = newPicture(j.w, j.h);
    if (p) {
        bool ok = true;
        for (int z = 0; z < j.parts && ok; z++) {
            Part& c = j.part[z];
            size_t stride = static_cast<size_t>(c.bw) * 8;
            c.out = static_cast<uint8_t*>(kmallocAny(stride * static_cast<size_t>(c.bh) * 8));
            if (!c.out) { ok = false; break; }
            for (int y = 0; y < c.bh; y++) {
                if ((y & 15) == 0) interruptRequested();
                for (int x = 0; x < c.bw; x++) inverse(c.c + static_cast<size_t>(y * c.bw + x) * 64, j.quant[c.q], c.out + (static_cast<size_t>(y) * stride + static_cast<size_t>(x)) * 8, stride);
            }
            kfree(c.c);
            c.c = nullptr;
        }
        plain = transform == 0 || (transform < 0 && (j.parts == 4 || (j.part[0].id == 'R' && j.part[1].id == 'G' && j.part[2].id == 'B')));
        if (ok) for (int y = 0; y < j.h; y++) {
            const uint8_t* row[4] = {};
            for (int z = 0; z < j.parts; z++) row[z] = j.part[z].out + static_cast<size_t>(y * j.part[z].v / j.vMax) * static_cast<size_t>(j.part[z].bw) * 8;
            uint32_t* to = p->px + static_cast<size_t>(y) * static_cast<size_t>(j.w);
            for (int x = 0; x < j.w; x++) {
                int v[4] = {0, 128, 128, 255};
                for (int z = 0; z < j.parts; z++) v[z] = row[z][x * j.part[z].h / j.hMax];
                int r = v[0], g = v[0], b = v[0];
                if (j.parts >= 3) {
                    if (plain) { g = v[1]; b = v[2]; }
                    else { int cb = v[1] - 128, cr = v[2] - 128; r = clamp8(v[0] + ((91881 * cr + 32768) >> 16)); g = clamp8(v[0] - ((22554 * cb + 46802 * cr + 32768) >> 16)); b = clamp8(v[0] + ((116130 * cb + 32768) >> 16)); }
                    if (j.parts == 4 && !plain) { r = 255 - r; g = 255 - g; b = 255 - b; }
                    if (j.parts == 4 && inks) { to[x] = static_cast<uint32_t>(r) << 24 | static_cast<uint32_t>(g) << 16 | static_cast<uint32_t>(b) << 8 | static_cast<uint32_t>(v[3]); continue; }
                    if (j.parts == 4) { r = r * v[3] / 255; g = g * v[3] / 255; b = b * v[3] / 255; }
                }
                to[x] = 0xFF000000 | static_cast<uint32_t>(r) << 16 | static_cast<uint32_t>(g) << 8 | static_cast<uint32_t>(b);
            }
        }
        if (!ok) { freeImage(p); *problem = "not enough memory"; }
    }
    for (Part& c : j.part) { kfree(c.c); kfree(c.out); }
    kfree(m);
    return p;
}

Picture32* decodeImage(const uint8_t* d, size_t n, const char** problem) {
    if (n > 8 && memcmp(d, "\x89PNG\r\n\x1A\n", 8) == 0) return decodePng(d, n, problem);
    if (n > 6 && (memcmp(d, "GIF87a", 6) == 0 || memcmp(d, "GIF89a", 6) == 0)) return decodeGif(d, n, problem);
    if (n > 16 && memcmp(d, "RIFF", 4) == 0 && memcmp(d + 8, "WEBP", 4) == 0) return decodeWebp(d, n, problem);
    if (isSvg(d, n)) {
        Picture32* p = svgFile(d, n, 0, 0);
        if (!p) { *problem = "the drawing is broken"; return nullptr; }
        p->source = static_cast<uint8_t*>(kmallocAny(n + 1)); // to be drawn again in the size it is needed
        if (p->source) { memcpy(p->source, d, n); p->source[n] = 0; p->sourceLen = n; }
        return p;
    }
    if (n > 4 && d[0] == 0xFF && d[1] == 0xD8) return decodeJpeg(d, n, problem, false);
    *problem = "this kind of picture is not supported";
    return nullptr;
}
#endif
// Smaller: the mean of what falls into a pixel. Larger: between the neighbours.
Picture32* scaleImage(const Picture32* f, int w, int h) {
#if defined(__x86_64__) && !defined(CAGE)
    if (f->source) if (Picture32* p = helperDrawing(f->source, f->sourceLen, w, h)) { p->ownW = f->ownW; p->ownH = f->ownH; p->loose = f->loose; return p; } // helper.cpp
#else
    if (f->source) if (Picture32* p = svgFile(f->source, f->sourceLen, w, h)) { p->ownW = f->ownW; p->ownH = f->ownH; p->loose = f->loose; return p; }
#endif
    Picture32* p = newPicture(w, h);
    if (!p) return nullptr;
    p->clear = f->clear; p->ownW = f->ownW; p->ownH = f->ownH; p->loose = f->loose;
    for (int y = 0; y < h; y++) {
        if ((y & 31) == 0) interruptRequested();
        int64_t y0 = static_cast<int64_t>(y) * f->h * 256 / h, y1 = static_cast<int64_t>(y + 1) * f->h * 256 / h;
        if (y1 - y0 < 256) { y0 = (y0 + y1) / 2 - 128; y1 = y0 + 256; }
        for (int x = 0; x < w; x++) {
            int64_t x0 = static_cast<int64_t>(x) * f->w * 256 / w, x1 = static_cast<int64_t>(x + 1) * f->w * 256 / w;
            if (x1 - x0 < 256) { x0 = (x0 + x1) / 2 - 128; x1 = x0 + 256; }
            uint64_t a = 0, r = 0, g = 0, b = 0, all = 0;
            for (int64_t j = y0 >> 8; j * 256 < y1; j++) {
                int64_t hi = (j + 1) * 256 < y1 ? (j + 1) * 256 : y1, lo = j * 256 > y0 ? j * 256 : y0, sy = j < 0 ? 0 : j >= f->h ? f->h - 1 : j;
                const uint32_t* row = f->px + sy * f->w;
                for (int64_t i = x0 >> 8; i * 256 < x1; i++) {
                    int64_t hx = (i + 1) * 256 < x1 ? (i + 1) * 256 : x1, lx = i * 256 > x0 ? i * 256 : x0, sx = i < 0 ? 0 : i >= f->w ? f->w - 1 : i;
                    uint32_t v = row[sx];
                    uint64_t part = static_cast<uint64_t>((hi - lo) * (hx - lx)) >> 4, pa = part * (v >> 24);
                    all += part; a += pa;
                    r += pa * (v >> 16 & 255); g += pa * (v >> 8 & 255); b += pa * (v & 255);
                }
            }
            if (!all || !a) continue;
            p->px[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)] = static_cast<uint32_t>(a / all) << 24 | static_cast<uint32_t>(r / a) << 16 | static_cast<uint32_t>(g / a) << 8 | static_cast<uint32_t>(b / a);
        }
    }
    return p;
}
