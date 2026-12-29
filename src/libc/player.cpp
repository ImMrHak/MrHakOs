// Playing MP4 inside pages: see player.hpp.
#include <heap.hpp>
#include <player.hpp>
#include <sound.hpp>
#include <string.hpp>
#include <text.hpp>

static const size_t MOST = 160u << 20;      // bytes that scripts may leave here
static const int64_t SECOND = 1000000, LEAD = 180000, HOLE = 120000; // decoded ahead; gaps up to this are none

static void say(Player& p, const char* e) {
    for (int i = 0; i < p.eventCount; i++) if (p.events[i] == e) { if (i == p.eventCount - 1) return; for (; i + 1 < p.eventCount; i++) p.events[i] = p.events[i + 1]; p.eventCount--; break; }
    if (p.eventCount < 48) p.events[p.eventCount++] = e;
}
void playerFail(Player& p, int code, const char* why) { if (p.problem) return; p.problem = why; p.code = code; p.waiting = p.seeking = false; if (p.voice) soundRun(p.voice, false); say(p, "error"); }

// ---------------------------------------------------------------------------
// Boxes of MP4
// ---------------------------------------------------------------------------
namespace { // other files have one of the same name
struct Bytes {
    const uint8_t* d;
    size_t n, at;
    uint32_t u8() { return at < n ? d[at++] : (at++, 0u); }
    uint32_t u16() { uint32_t a = u8(); return a << 8 | u8(); }
    uint32_t u32() { uint32_t a = u16(); return a << 16 | u16(); }
    uint64_t u64() { uint64_t a = u32(); return a << 32 | u32(); }
    bool over() const { return at > n; }
    size_t left() const { return at < n ? n - at : 0; }
};
}
static constexpr uint32_t name4(const char* t) { return static_cast<uint32_t>(t[0]) << 24 | static_cast<uint32_t>(t[1]) << 16 | static_cast<uint32_t>(t[2]) << 8 | static_cast<uint32_t>(t[3]); }
// The next box inside b. False: no more.
static bool nextBox(Bytes& b, uint32_t* name, Bytes* in) {
    if (b.left() < 8) return false;
    size_t from = b.at;
    uint64_t size = b.u32();
    *name = b.u32();
    if (size == 1) size = b.u64(); else if (!size) size = b.n - from;
    if (size < b.at - from || size > b.n - from) return false;
    *in = {b.d + b.at, static_cast<size_t>(size) - (b.at - from), 0};
    b.at = from + static_cast<size_t>(size);
    return true;
}
static bool find(Bytes b, const char* name, Bytes* in) { uint32_t k; while (nextBox(b, &k, in)) if (k == name4(name)) return true; return false; }
static int64_t scaled(int64_t v, uint32_t scale) { // to millionths
    if (!scale) return 0;
    return v / scale * SECOND + v % scale * SECOND / scale;
}
static int addSet(MediaTrack& t, const uint8_t* d, size_t n, int w, int h, TuneKind kind = TUNE_AAC) {
    for (int i = 0; i < t.setCount; i++) if (t.sets[i].n == n && memcmp(t.sets[i].d, d, n) == 0) return i;
    if (t.setCount == 64 || !n || n > 4096) return -1;
    uint8_t* c = static_cast<uint8_t*>(kmallocAny(n));
    if (!c) return -1;
    memcpy(c, d, n);
    t.sets[t.setCount] = {c, static_cast<uint32_t>(n), w, h, kind};
    return t.setCount++;
}
static bool soundSetup(Bytes b, Bytes* out) { // the part of an esds that the decoder wants
    b.u32();
    auto length = [&]() { uint32_t n = 0, c; int i = 0; do { c = b.u8(); n = n << 7 | (c & 127); } while (c & 128 && ++i < 4); return n; };
    if (b.u8() != 3) return false;
    length(); b.u16();
    uint32_t f = b.u8();
    if (f & 128) b.u16();
    if (f & 64) b.at += b.u8();
    if (f & 32) b.u16();
    if (b.u8() != 4) return false;
    length();
    uint32_t kind = b.u8();
    b.at += 12;
    if ((kind != 0x40 && kind != 0x67) || b.u8() != 5) return false;
    uint32_t n = length();
    if (!n || n > b.left()) return false;
    *out = {b.d + b.at, n, 0};
    return true;
}
// What a track holds. Gives the number of the set in the player, -1 when it cannot be played.
static int describe(Player& p, Bytes stsd, bool video, bool* coded) {
    stsd.at = 8;
    uint32_t kind;
    Bytes e, in;
    if (!nextBox(stsd, &kind, &e)) return -1;
    *coded = kind == name4("encv") || kind == name4("enca");
    if (video) {
        if (kind != name4("avc1") && kind != name4("avc3")) return -1;
        e.at = 24;
        int w = static_cast<int>(e.u16()), h = static_cast<int>(e.u16());
        e.at = 78;
        if (e.over() || !find(e, "avcC", &in)) return -1;
        return addSet(p.video, in.d, in.n, w, h);
    }
    if (kind != name4("mp4a")) return -1;
    e.at = 8;
    uint32_t version = e.u16();
    e.at = 28 + (version == 1 ? 16 : version == 2 ? 36 : 0);
    Bytes conf;
    if (e.over()) return -1;
    if (!find(e, "esds", &in)) { Bytes wave; if (!find(e, "wave", &wave) || !find(wave, "esds", &in)) return -1; }
    if (!soundSetup(in, &conf)) return -1;
    return addSet(p.sound, conf.d, conf.n, 0, 0);
}
static bool addSample(MediaTrack& t, const MediaSample& s) { MediaSample* n = t.s.add(); if (!n) return false; *n = s; return true; }
static void readTables(Player& p, Feed& f, Bytes stbl, bool video, uint32_t scale, int set) { // of a file that is not in pieces
    Bytes sizes, times, late, chunks, places, keys;
    bool small = false, isLate = find(stbl, "ctts", &late), isKeys = find(stbl, "stss", &keys), wide = false;
    if (!find(stbl, "stsz", &sizes)) { if (!find(stbl, "stz2", &sizes)) return; small = true; }
    if (!find(stbl, "stts", &times) || !find(stbl, "stsc", &chunks)) return;
    if (!find(stbl, "stco", &places)) { if (!find(stbl, "co64", &places)) return; wide = true; }
    sizes.u32();
    uint32_t same = sizes.u32(), count = sizes.u32(), bits = small ? same & 255 : 32;
    if (small) same = 0;
    times.at = chunks.at = places.at = late.at = keys.at = 4;
    uint32_t left = times.u32(), chunkRuns = chunks.u32(), placeCount = places.u32(), lateRuns = isLate ? late.u32() : 0, keyCount = isKeys ? keys.u32() : 0;
    uint32_t run = 0, step = 0, lateRun = 0, perChunk = 0, nextFirst = chunkRuns ? chunks.u32() : 0, key = keyCount ? keys.u32() : 0;
    int32_t by = 0;
    int64_t dts = 0;
    MediaTrack& t = video ? p.video : p.sound;
    uint32_t done = 0, used = 1;
    for (uint32_t c = 1; c <= placeCount && done < count && !places.over(); c++) {
        while (nextFirst && c >= nextFirst) { perChunk = chunks.u32(); chunks.u32(); used++; nextFirst = used <= chunkRuns && chunks.left() >= 12 ? chunks.u32() : 0; }
        uint64_t at = wide ? places.u64() : places.u32();
        for (uint32_t i = 0; i < perChunk && done < count; i++, done++) {
            if (sizes.over()) return;
            uint32_t size = same ? same : bits == 32 ? sizes.u32() : bits == 16 ? sizes.u16() : sizes.u8();
            while (!run && left) { run = times.u32(); step = times.u32(); left--; if (times.over()) return; }
            if (run) run--;
            while (!lateRun && lateRuns) { lateRun = late.u32(); by = static_cast<int32_t>(late.u32()); lateRuns--; }
            if (lateRun) lateRun--; else by = 0;
            bool isKey = !isKeys || !video || key == done + 1;
            if (key == done + 1 && keyCount) { keyCount--; key = keyCount ? keys.u32() : 0; }
            MediaSample s = {nullptr, at, size, static_cast<int32_t>(scaled(step, scale)), scaled(dts, scale) - f.shift[!video], scaled(dts + by, scale) - f.shift[!video], static_cast<uint8_t>(set), isKey};
            if (!addSample(t, s)) return;
            at += size;
            dts += step;
        }
    }
}
static bool readMoov(Player& p, Feed& f, Bytes b) {
    Bytes x, trak, scan = b;
    uint32_t kind;
    bool pieces = find(b, "mvex", &x), coded = false, first = !p.video.here && !p.sound.here, strange = false;
    int64_t length = 0;
    if (find(b, "mvhd", &x)) { bool wide = x.u8(); x.at = wide ? 20 : 12; uint32_t scale = x.u32(); uint64_t v = wide ? x.u64() : x.u32(); if (v != 0xFFFFFFFF && v < 1ull << 50) length = scaled(static_cast<int64_t>(v), scale); }
    f.has[0] = f.has[1] = false;
    while (nextBox(scan, &kind, &trak)) {
        if (kind != name4("trak")) continue;
        Bytes mdia, hdlr, minf, stbl, stsd, mdhd, tkhd;
        if (!find(trak, "mdia", &mdia) || !find(mdia, "hdlr", &hdlr) || !find(mdia, "minf", &minf) || !find(minf, "stbl", &stbl) || !find(stbl, "stsd", &stsd) || !find(mdia, "mdhd", &mdhd) || !find(trak, "tkhd", &tkhd)) continue;
        hdlr.at = 8;
        uint32_t what = hdlr.u32();
        bool video = what == name4("vide");
        if ((!video && what != name4("soun")) || f.has[!video]) continue;
        int set = describe(p, stsd, video, &coded);
        if (set < 0) { strange |= video; continue; }
        bool wide = tkhd.u8();
        tkhd.at = wide ? 20 : 12;
        int i = !video;
        f.id[i] = tkhd.u32();
        wide = mdhd.u8();
        mdhd.at = wide ? 20 : 12;
        f.scale[i] = mdhd.u32();
        if (!f.scale[i]) continue;
        f.has[i] = true;
        f.set[i] = set;
        f.span[i] = f.size[i] = f.flags[i] = 0;
        f.shift[i] = 0;
        Bytes edts, elst;
        if (f.file && find(trak, "edts", &edts) && find(edts, "elst", &elst)) {
            bool big = elst.u8();
            elst.at = 4;
            uint32_t n = elst.u32();
            Bytes mv;
            uint32_t movie = find(b, "mvhd", &mv) ? (mv.at = mv.d[0] ? 20 : 12, mv.u32()) : 0;
            for (uint32_t k = 0; k < n && k < 4 && elst.left() >= 12; k++) {
                int64_t span = static_cast<int64_t>(big ? elst.u64() : elst.u32()), from = big ? static_cast<int64_t>(elst.u64()) : static_cast<int32_t>(elst.u32());
                elst.u32();
                if (from == -1) f.shift[i] -= scaled(span & 0xFFFFFFFFFFFF, movie); else { f.shift[i] += scaled(from & 0xFFFFFFFFFFFF, f.scale[i]); break; }
            }
        }
        MediaTrack& t = video ? p.video : p.sound;
        t.here = true;
        if (video && first) { p.w = p.video.sets[set].w; p.h = p.video.sets[set].h; }
        if (f.file) readTables(p, f, stbl, video, f.scale[i], set);
        if (pieces && find(b, "mvex", &x)) {
            Bytes trex;
            uint32_t k;
            while (nextBox(x, &k, &trex)) { if (k != name4("trex")) continue; trex.at = 4; if (trex.u32() != f.id[i]) continue; trex.u32(); f.span[i] = trex.u32(); f.size[i] = trex.u32(); f.flags[i] = trex.u32(); }
        }
    }
    if (!f.has[0] && !f.has[1]) { playerFail(p, 4, coded ? "This is copy-protected" : "This file is in a format that is not known here"); return false; }
    if (strange && f.file) { playerFail(p, 4, "This file is in a format that is not known here"); return false; }
    if (f.file && pieces) length = 0; // what it says is often only the first piece
    if (p.duration < 0 || (p.duration == FOREVER && length)) { p.duration = length ? length : pieces ? FOREVER : 0; say(p, "durationchange"); }
    if (f.file && !pieces) for (int i = 0; i < 2; i++) { const MediaTrack& t = i ? p.sound : p.video; if (t.s.n) { int64_t end = t.s.at[t.s.n - 1].dts + t.s.at[t.s.n - 1].span; if (!length && end > p.duration) p.duration = end; } }
    return true;
}
static void readMoof(Player&, Feed& f, Bytes b, uint64_t start) { // start: where it lies, in the numbers of Coming::at
    Bytes traf;
    uint32_t kind;
    while (nextBox(b, &kind, &traf)) {
        if (kind != name4("traf")) continue;
        Bytes h, x;
        if (!find(traf, "tfhd", &h)) continue;
        uint32_t flags = h.u32() & 0xFFFFFF, id = h.u32();
        int i = f.has[0] && f.id[0] == id ? 0 : f.has[1] && f.id[1] == id ? 1 : f.has[0] != f.has[1] ? (f.has[0] ? 0 : 1) : -1;
        if (i < 0) continue;
        uint64_t base = start;
        if (flags & 1) base = h.u64() + (f.file ? 0 : start);
        if (flags & 2) h.u32();
        uint32_t span = flags & 8 ? h.u32() : f.span[i], size = flags & 16 ? h.u32() : f.size[i], like = flags & 32 ? h.u32() : f.flags[i];
        int64_t dts = 0;
        if (find(traf, "tfdt", &x)) { bool wide = x.u8(); x.at = 4; dts = static_cast<int64_t>(wide ? x.u64() : x.u32()) & 0x3FFFFFFFFFFFF; }
        else for (int k = f.coming.n - 1; k >= 0; k--) if (f.coming.at[k].video == !i) { dts = (f.coming.at[k].s.dts + f.coming.at[k].s.span - f.offset) / 1000 * f.scale[i] / 1000; break; }
        uint64_t at = base;
        Bytes scan = traf;
        while (nextBox(scan, &kind, &x)) {
            if (kind != name4("trun")) continue;
            uint32_t v = x.u8(), has = x.u8() << 16;
            has |= x.u16();
            uint32_t n = x.u32();
            if (has & 1) at = base + static_cast<uint64_t>(static_cast<int64_t>(static_cast<int32_t>(x.u32())));
            uint32_t firstFlags = has & 4 ? x.u32() : like;
            for (uint32_t k = 0; k < n; k++) {
                uint32_t d = has & 0x100 ? x.u32() : span, z = has & 0x200 ? x.u32() : size, g = has & 0x400 ? x.u32() : k ? like : firstFlags;
                int64_t by = !(has & 0x800) ? 0 : v ? static_cast<int64_t>(static_cast<int32_t>(x.u32())) : static_cast<int64_t>(x.u32());
                if (x.over() || (!(has & 0xF00) && k > 20000)) break;
                Coming* c = f.coming.add();
                if (!c) return;
                c->at = at;
                c->video = !i;
                c->from = f.from; c->to = f.to;
                int64_t shift = f.offset - f.shift[i];
                c->s = {nullptr, at, z, static_cast<int32_t>(scaled(d, f.scale[i])), scaled(dts, f.scale[i]) + shift, scaled(dts + by, f.scale[i]) + shift, static_cast<uint8_t>(f.set[i]), i == 1 || !(g & 0x10000)};
                at += z;
                dts += d;
            }
        }
    }
}

// ---------------------------------------------------------------------------
// The samples of a track
// ---------------------------------------------------------------------------
static int after(const MediaTrack& t, int64_t dts) { // the first with a later dts
    int a = 0, b = t.s.n;
    while (a < b) { int m = (a + b) / 2; if (t.s.at[m].dts <= dts) a = m + 1; else b = m; }
    return a;
}
static void cut(Player& p, MediaTrack& t, int from, int to) {
    if (from >= to) return;
    for (int i = from; i < to; i++) if (t.s.at[i].own) { p.bytes -= t.s.at[i].size; kfree(t.s.at[i].own); }
    memmove(t.s.at + from, t.s.at + to, static_cast<size_t>(t.s.n - to) * sizeof(MediaSample));
    t.s.n -= to - from;
    t.moved = true;
}
static bool insert(Player& p, MediaTrack& t, const MediaSample& s) { // in place of what was there
    int at = after(t, s.dts - 1), to = at;
    if (at > 0 && t.s.at[at - 1].dts + t.s.at[at - 1].span / 2 > s.dts) at--;
    while (to < t.s.n && t.s.at[to].dts + t.s.at[to].span / 2 < s.dts + s.span) to++;
    cut(p, t, at, to);
    if (!t.s.add()) return false;
    memmove(t.s.at + at + 1, t.s.at + at, static_cast<size_t>(t.s.n - 1 - at) * sizeof(MediaSample));
    t.s.at[at] = s;
    t.moved = true;
    return true;
}
void playerRemove(Player& p, int feed, int64_t from, int64_t to) {
    for (int i = 0; i < 2; i++) {
        if (feed >= 0 && !p.feeds[feed].has[i]) continue;
        MediaTrack& t = i ? p.sound : p.video;
        int a = 0, b;
        while (a < t.s.n && t.s.at[a].pts < from) a++;
        for (b = a; b < t.s.n && t.s.at[b].pts < to; b++) {}
        if (a < b && !i) while (b < t.s.n && !t.s.at[b].key) b++; // of no use without the ones before
        cut(p, t, a, b);
    }
}
static int64_t reaches(const Player& p, const MediaTrack& t, int64_t time) { // there is something without a hole from time up to here
    if (!t.s.n) return p.over ? FOREVER : -1;
    int i = after(t, time) - 1;
    if (i < 0) { if (t.s.at[0].dts - time > 2 * HOLE) return -1; i = 0; }
    if (t.s.at[i].dts + t.s.at[i].span + HOLE < time && i + 1 < t.s.n) return -1;
    int64_t end = -1;
    for (; i < t.s.n; i++) {
        const MediaSample& s = t.s.at[i];
        if (!s.own && s.at + s.size > p.fileLen) return p.whole && !p.stream ? FOREVER : end;
        if (end >= 0 && s.dts > end + HOLE) return end;
        end = s.dts + s.span;
        if (end > time + 12 * SECOND) return end;
    }
    return p.over ? FOREVER : end;
}
void playerRanges(const Player& p, int feed, List<int64_t>& out) {
    List<int64_t> own[2];
    int count = 0;
    for (int i = 0; i < 2; i++) {
        const MediaTrack& t = i ? p.sound : p.video;
        if (feed >= 0 ? !p.feeds[feed].has[i] : !t.here) continue;
        List<int64_t>& r = own[count++];
        int64_t end = 0;
        for (int k = 0; k < t.s.n; k++) {
            const MediaSample& s = t.s.at[k];
            if (!s.own && s.at + s.size > p.fileLen) break;
            if (!r.n || s.dts > end + HOLE) { int64_t from = s.pts > 0 && s.pts < HOLE && !r.n ? 0 : s.pts > 0 ? s.pts : 0; int64_t *a = r.add(), *b = a ? r.add() : nullptr; if (!b) break; r.at[r.n - 2] = from; }
            end = s.dts + s.span;
            if (s.pts + s.span > r.at[r.n - 1]) r.at[r.n - 1] = s.pts + s.span;
        }
    }
    if (count == 1) { out.release(); out = own[0]; return; }
    if (count == 2) {
        if (p.over && own[0].n && own[1].n) { int64_t &a = own[0].at[own[0].n - 1], &b = own[1].at[own[1].n - 1]; if (a < b) a = b; else b = a; }
        for (int i = 0, k = 0; i < own[0].n && k < own[1].n;) {
            int64_t from = own[0].at[i] > own[1].at[k] ? own[0].at[i] : own[1].at[k], to = own[0].at[i + 1] < own[1].at[k + 1] ? own[0].at[i + 1] : own[1].at[k + 1];
            if (from < to) { int64_t* a = out.add(); if (a) *a = from; a = out.add(); if (a) *a = to; }
            if (own[0].at[i + 1] < own[1].at[k + 1]) i += 2; else k += 2;
        }
    }
    own[0].release(); own[1].release();
}

// ---------------------------------------------------------------------------
// Taking in
// ---------------------------------------------------------------------------
int playerFeed(Player& p) {
    for (int i = 0; i < 4; i++) if (!p.feeds[i].used) { Feed& f = p.feeds[i]; f = Feed(); f.used = true; f.to = FOREVER; f.pend.limit = MOST; p.stream = true; return i; }
    return -1;
}
void playerAbort(Player& p, int feed) { Feed& f = p.feeds[feed]; f.pend.clear(); f.base = 0; f.coming.n = 0; f.waiting = 0; f.skip = 0; f.big = false; }
static bool take(Player& p, Feed& f) { // the samples whose bytes are here
    for (; f.waiting < f.coming.n; f.waiting++) {
        Coming& c = f.coming.at[f.waiting];
        if (c.at + c.s.size > f.pend.len) return true;
        MediaTrack& t = c.video ? p.video : p.sound;
        if (c.s.pts < c.from || c.s.pts + c.s.span > c.to) { if (c.video) t.needKey = true; continue; }
        c.s.own = static_cast<uint8_t*>(kmallocAny(c.s.size ? c.s.size : 1));
        if (!c.s.own) return false;
        memcpy(c.s.own, f.pend.data + c.at, c.s.size);
        p.bytes += c.s.size;
        if (!insert(p, t, c.s)) { kfree(c.s.own); p.bytes -= c.s.size; return false; }
        if (p.duration >= 0 && p.duration < c.s.pts + c.s.span) { p.duration = c.s.pts + c.s.span; say(p, "durationchange"); }
        f.group = c.s.pts + c.s.span;
    }
    f.coming.n = f.waiting = 0;
    return true;
}
int playerAppend(Player& p, int feed, const uint8_t* d, size_t n) {
    Feed& f = p.feeds[feed];
    if (p.bytes + n > MOST) playerRemove(p, -1, 0, p.time - 20 * SECOND);
    if (p.bytes + n > MOST) return 2;
    if (f.broken) return 1;
    if (f.skip) { size_t k = f.skip < n ? static_cast<size_t>(f.skip) : n; f.skip -= k; d += k; n -= k; }
    if (n && !f.pend.append(d, n)) return 2;
    p.over = false;
    size_t at = f.base; // samples that are announced count from the start of what is kept
    while (f.pend.len >= at + 8) {
        Bytes b = {reinterpret_cast<const uint8_t*>(f.pend.data), f.pend.len, at};
        uint64_t size = b.u32();
        uint32_t kind = b.u32();
        if (size == 1) { if (b.left() < 8) break; size = b.u64(); }
        size_t head = b.at - at;
        if (size < head) { f.broken = true; return 1; }
        if (kind == name4("mdat")) {
            if (!take(p, f)) return 2;
            if (f.coming.n) break; // wait for the rest
            if (size > f.pend.len - at) { f.skip = size - (f.pend.len - at); at = f.pend.len; break; }
            at += static_cast<size_t>(size);
            continue;
        }
        if (f.coming.n) { if (!take(p, f)) return 2; if (f.coming.n) break; }
        if (size > 64u << 20) { f.broken = true; return 1; }
        if (size > f.pend.len - at) break;
        Bytes in = {b.d + b.at, static_cast<size_t>(size) - head, 0};
        if (kind == name4("moov")) { if (!readMoov(p, f, in)) { f.broken = true; return 1; } }
        else if (kind == name4("moof")) {
            readMoof(p, f, in, at);
            if (f.sequence && f.coming.n) { int64_t by = f.group - f.coming.at[0].s.pts; for (int i = 0; i < f.coming.n; i++) { f.coming.at[i].s.pts += by; f.coming.at[i].s.dts += by; } f.offset += by; }
            if (f.coming.n) { // keep it from here on: the samples count from its start
                if (at) { memmove(f.pend.data, f.pend.data + at, f.pend.len - at); f.pend.len -= at; for (int i = 0; i < f.coming.n; i++) f.coming.at[i].at -= at; at = 0; }
            }
        } else if (kind == 0x1A45DFA3 || size > 16u << 20) { f.broken = true; return 1; }
        at += static_cast<size_t>(size);
    }
    if (f.coming.n && !take(p, f)) return 2;
    if (!f.coming.n && at) { memmove(f.pend.data, f.pend.data + at, f.pend.len - at); f.pend.len -= at; at = 0; }
    f.base = at;
    return 0;
}
void playerFile(Player& p, const uint8_t* d, size_t n, bool all) {
    Feed& f = p.feeds[0];
    p.file = d;
    p.fileLen = n;
    if (!f.used) { f = Feed(); f.used = f.file = true; f.to = FOREVER; }
    if (f.broken || p.problem) return;
    if (!f.looked) { const int is = tuneLook(f.tune, d, n, all); if (is < 0) return; f.looked = true; }
    if (f.tune.known) { // nothing but sound
        TuneFile& t = f.tune;
        MediaTrack& s = p.sound;
        if (!s.here) {
            if (addSet(s, t.config, t.configLen, 0, 0, t.kind) < 0) { playerFail(p, 2, "Not enough memory"); return; }
            s.here = true;
            p.duration = t.total ? scaled(t.total, static_cast<uint32_t>(t.rate)) : FOREVER;
        }
        TunePiece k;
        while (tuneNext(t, d, n, all, &k)) {
            const int64_t at = scaled(t.next - t.skip, static_cast<uint32_t>(t.rate));
            t.next += k.moments;
            if (!addSample(s, {nullptr, k.at, k.size, static_cast<int32_t>(scaled(t.next - t.skip, static_cast<uint32_t>(t.rate)) - at), at, at, 0, true})) break;
        }
    }
    while (!f.tune.known && f.base < n && n - f.base >= 16) {
        Bytes b = {d, n, f.base};
        uint64_t size = b.u32();
        uint32_t kind = b.u32();
        if (size == 1) size = b.u64(); else if (!size) size = all ? n - f.base : ~0ull >> 8;
        size_t head = b.at - f.base;
        if (!f.base && kind != name4("ftyp") && kind != name4("moov") && kind != name4("mdat") && kind != name4("free") && kind != name4("skip") && kind != name4("wide") && kind != name4("styp")) { f.broken = true; playerFail(p, 4, "This file is in a format that is not known here"); return; }
        if (size < head) { f.broken = true; break; }
        bool read = kind == name4("moov") || kind == name4("moof");
        if (read && size > n - f.base) break;
        Bytes in = {b.d + b.at, read ? static_cast<size_t>(size) - head : 0, 0};
        if (kind == name4("moov") && !p.video.here && !p.sound.here) { if (!readMoov(p, f, in)) { f.broken = true; return; } }
        else if (kind == name4("moof")) {
            readMoof(p, f, in, f.base);
            for (int i = 0; i < f.coming.n; i++) { MediaTrack& t = f.coming.at[i].video ? p.video : p.sound; if (!t.s.n || f.coming.at[i].s.dts > t.s.at[t.s.n - 1].dts) addSample(t, f.coming.at[i].s); }
            if (f.coming.n && p.duration >= 0 && p.duration != FOREVER) { const MediaSample& s = f.coming.at[f.coming.n - 1].s; if (s.dts + s.span > p.duration) p.duration = s.dts + s.span; }
            f.coming.n = 0;
        }
        f.base = size > ~static_cast<size_t>(0) / 2 ? ~static_cast<size_t>(0) / 2 : f.base + static_cast<size_t>(size); // may be past the end: the next one is not here yet
    }
    if (all && !p.whole) {
        p.whole = p.over = true;
        if (!p.video.here && !p.sound.here) playerFail(p, 4, "This file is damaged or in a format that is not known here");
        else if (p.duration == FOREVER || !p.duration) { for (int i = 0; i < 2; i++) { const MediaTrack& t = i ? p.sound : p.video; if (t.s.n) { int64_t e = t.s.at[t.s.n - 1].dts + t.s.at[t.s.n - 1].span; if (p.duration == FOREVER || e > p.duration) p.duration = e; } } say(p, "durationchange"); }
    }
}
void playerEnd(Player& p, bool over) {
    p.over = over;
    if (!over) return;
    int64_t end = 0;
    for (int i = 0; i < 2; i++) { const MediaTrack& t = i ? p.sound : p.video; if (t.s.n && t.s.at[t.s.n - 1].dts + t.s.at[t.s.n - 1].span > end) end = t.s.at[t.s.n - 1].dts + t.s.at[t.s.n - 1].span; }
    if (end && end != p.duration) { p.duration = end; say(p, "durationchange"); }
}

// ---------------------------------------------------------------------------
// Playing
// ---------------------------------------------------------------------------
Player* playerNew(Elem* owner) {
    Player* p = static_cast<Player*>(kmallocAny(sizeof(Player)));
    if (!p) return nullptr;
    memset(static_cast<void*>(p), 0, sizeof(*p));
    p->owner = owner;
    p->own.limit = 512u << 20;
    p->volume = 256; p->rate = 1000;
    p->paused = true;
    p->duration = -1;
    p->video.set = p->sound.set = -1;
    p->video.last = p->sound.last = -FOREVER;
    return p;
}
static void letGo(Player& p) { for (int i = 0; i < p.aheadCount; i++) p.ahead[i]->held = 0; p.aheadCount = 0; }
void playerReset(Player& p) {
    if (p.unload) p.unload(p);
    p.unload = nullptr; p.load = nullptr;
    letGo(p);
    if (p.show) p.show->held = 0;
    p.show = nullptr;
    if (p.h264) h264Close(p.h264);
    if (p.before) h264Close(p.before);
    p.before = p.showFrom = nullptr;
    if (p.tune) tuneClose(p.tune);
    if (p.voice) soundClose(p.voice);
    p.h264 = nullptr; p.tune = nullptr; p.voice = nullptr;
    for (Feed& f : p.feeds) { f.pend.release(); f.coming.release(); f = Feed(); }
    for (int i = 0; i < 2; i++) {
        MediaTrack& t = i ? p.sound : p.video;
        for (int k = 0; k < t.s.n; k++) kfree(t.s.at[k].own);
        t.s.release();
        for (int k = 0; k < t.setCount; k++) kfree(t.sets[k].d);
        memset(static_cast<void*>(&t), 0, sizeof(t));
        t.set = -1;
        t.last = -FOREVER;
    }
    p.own.release();
    p.own.limit = 512u << 20;
    kfree(p.url);
    if (p.owner && p.owner->image == p.pic) p.owner->image = nullptr;
    freeImage(p.pic);
    p.url = nullptr; p.file = nullptr;
    p.fileLen = p.bytes = 0;
    p.begun = p.asked = p.stream = p.seeking = p.ended = p.waiting = p.over = p.whole = p.fresh = false;
    p.ready = p.code = p.w = p.h = p.shown = p.lost = p.eventCount = 0;
    p.problem = nullptr;
    p.duration = -1; p.time = 0;
}
void playerFree(Player*& p) { if (!p) return; playerReset(*p); kfree(p); p = nullptr; }

static void allGone(Page& page) { while (Player* p = page.players) { page.players = p->next; if (p->owner) p->owner->player = nullptr; p->owner = nullptr; playerFree(p); } }
Player* playerOf(Page& page, Elem* n) {
    if (n->player || (n->tag != T_VIDEO && n->tag != T_AUDIO)) return n->player;
    Player* p = playerNew(n);
    if (!p) return nullptr;
    p->muted = attrOf(n, "muted");
    p->next = page.players;
    page.players = n->player = p;
    page.playersGone = allGone;
    return p;
}

static int seekPlace(const MediaTrack& t, bool video, int64_t time) {
    int i = after(t, time) - 1;
    if (i < 0) return 0;
    if (video) while (i > 0 && !(t.s.at[i].key && t.s.at[i].pts <= time)) i--; else { const int back = t.setCount && t.sets[0].kind == TUNE_MP3 ? 10 : 1; i = i > back ? i - back : 0; } // sound needs the one before to start cleanly, and MP3 leaves part of a frame in earlier ones
    return i;
}
void playerSeek(Player& p, int64_t to) {
    p.left = true;
    if (to < 0) to = 0;
    if (p.duration >= 0 && to > p.duration) to = p.duration;
    p.time = to;
    p.ended = false;
    if (!p.ready) return;
    p.seeking = true;
    say(p, "seeking");
    letGo(p);
    if (p.h264) h264Flush(p.h264);
    if (p.tune) tuneFlush(p.tune);
    if (p.voice) { soundRun(p.voice, false); soundClear(p.voice); }
    p.written = -1;
    p.video.next = seekPlace(p.video, true, to);
    p.sound.next = seekPlace(p.sound, false, to);
    p.video.last = p.sound.last = -FOREVER;
    p.video.needKey = true;
    p.video.moved = p.sound.moved = false;
}
void playerPlay(Player& p) {
    p.left = true;
    if (p.ended || (p.duration > 0 && p.time >= p.duration)) playerSeek(p, 0);
    if (!p.paused) return;
    p.paused = false;
    say(p, "play");
    if (p.ready >= 3 && !p.seeking) say(p, "playing"); else say(p, "waiting");
}
void playerPause(Player& p) { if (p.paused) return; p.paused = true; if (p.voice) soundRun(p.voice, false); say(p, "timeupdate"); say(p, "pause"); }

static const uint8_t* bytesOf(const Player& p, const MediaSample& s) { return s.own ? s.own : s.at + s.size <= p.fileLen ? p.file + s.at : nullptr; }
static void findAgain(Player& p, MediaTrack& t, bool video) { // samples came or went
    if (!t.moved) return;
    t.moved = false;
    if (t.last == -FOREVER) { t.next = seekPlace(t, video, p.time); return; }
    t.next = after(t, t.last);
    if (video && t.next < t.s.n && t.next > 0 && t.s.at[t.next].dts - t.last > HOLE + t.s.at[t.next].span) t.needKey = true;
}
static bool spare(const uint8_t* d, size_t n) { // no other picture needs this one
    for (size_t at = 0; at + 5 <= n;) {
        uint32_t len = static_cast<uint32_t>(d[at]) << 24 | static_cast<uint32_t>(d[at + 1]) << 16 | static_cast<uint32_t>(d[at + 2]) << 8 | d[at + 3];
        int kind = d[at + 4] & 31;
        if (kind >= 1 && kind <= 5) return !(d[at + 4] & 0x60);
        if (len > n - at - 4) return false;
        at += 4 + len;
    }
    return false;
}
static bool decodeVideo(Player& p) { // one picture; false: nothing to do
    MediaTrack& t = p.video;
    findAgain(p, t, true);
    if (t.next >= t.s.n || p.aheadCount >= MOST_AHEAD) return false;
    const MediaSample& s = t.s.at[t.next];
    if (s.dts > p.time + LEAD) return false;
    const uint8_t* d = bytesOf(p, s);
    if (!d) return false;
    if (s.set != t.set) {
        if (!s.key) { t.next++; t.last = s.dts; return true; }
        if (p.h264 && t.set >= 0 && (t.sets[t.set].w != t.sets[s.set].w || t.sets[t.set].h != t.sets[s.set].h)) { // the pictures of the old size stay until they were shown
            if (p.before) return false;
            p.before = p.h264; p.h264 = nullptr; t.set = -1;
        }
        if (!p.h264) p.h264 = h264Open();
        if (!p.h264) { playerFail(p, 3, "Not enough memory"); return false; }
        if (t.set >= 0) h264Flush(p.h264);
        if (!h264Setup(p.h264, t.sets[s.set].d, t.sets[s.set].n)) { const char* why = h264Problem(p.h264); playerFail(p, 3, why ? why : "The film is damaged"); return false; }
        t.set = s.set;
    }
    if (t.needKey && !s.key) { t.next++; t.last = s.dts; return true; }
    // Too slow for this film: leave out what nothing else is made of, or go on at the next picture that stands alone.
    if (!p.seeking && !p.paused && s.pts < p.time - 100000) {
        int k = t.next + 1;
        while (k < t.s.n && t.s.at[k].pts < p.time && !t.s.at[k].key) k++;
        if (s.pts < p.time - 700000 && k < t.s.n && t.s.at[k].key && t.s.at[k].pts < p.time) { p.lost += k - t.next; t.next = k; t.last = t.s.at[k - 1].dts; h264Flush(p.h264); return true; }
        if (spare(d, s.size)) { p.lost++; t.next++; t.last = s.dts; return true; }
    }
    if (t.needKey) h264Flush(p.h264);
    t.needKey = false;
    VideoFrame* f = h264Decode(p.h264, d, s.size, s.pts);
    t.next++;
    t.last = s.dts;
    if (!f) { if (const char* why = h264Problem(p.h264)) playerFail(p, 3, why); return true; }
    int at = p.aheadCount++;
    while (at > 0 && p.ahead[at - 1]->time > f->time) { p.ahead[at] = p.ahead[at - 1]; p.from[at] = p.from[at - 1]; at--; }
    p.ahead[at] = f; p.from[at] = p.h264;
    return true;
}
static bool decodeSound(Player& p) {
    MediaTrack& t = p.sound;
    findAgain(p, t, false);
    if (t.next >= t.s.n || !soundHere()) return false;
    const MediaSample& s = t.s.at[t.next];
    if (s.dts > p.time + 3 * LEAD) return false;
    const uint8_t* d = bytesOf(p, s);
    if (!d) return false;
    if (s.set != t.set) {
        Tune* a = tuneOpen(t.sets[s.set].kind, t.sets[s.set].d, t.sets[s.set].n);
        if (!a) { if (!p.video.here) playerFail(p, 3, "This kind of sound is unknown"); t.next = t.s.n; t.here = false; return false; }
        if (p.tune) tuneClose(p.tune);
        p.tune = a;
        t.set = s.set;
    }
    int rate = static_cast<int>(static_cast<int64_t>(tuneRate(p.tune)) * p.rate / 1000);
    if (!p.voice) { p.voice = soundOpen(rate); p.voiceRate = rate; if (!p.voice) return false; }
    if (rate != p.voiceRate) { soundRate(p.voice, rate); p.voiceRate = rate; }
    const int most = tuneMost(p.tune);
    if (soundRoom(p.voice) < most + 1024) return false;
    const int16_t* out;
    int n = tuneDecode(p.tune, d, s.size, &out);
    t.next++;
    t.last = s.dts;
    if (s.pts + s.span <= p.time - 5000 && p.written < 0) return true; // only to get the decoder going
    if (p.written >= 0 && s.pts + s.span / 2 < p.written) return true;  // that was played already
    if (p.written >= 0 && s.pts > p.written + 20000) { int64_t gap = (s.pts - p.written) * tuneRate(p.tune) / SECOND; int room = soundRoom(p.voice) - most; soundWrite(p.voice, nullptr, gap < room ? static_cast<int>(gap) : room); }
    if (n < 0) soundWrite(p.voice, nullptr, n = static_cast<int>(static_cast<int64_t>(s.span) * tuneRate(p.tune) / SECOND)); else soundWrite(p.voice, out, n);
    p.written = s.pts + static_cast<int64_t>(n) * SECOND / tuneRate(p.tune);
    return true;
}
static void retire(Player& p) { // the decoder of an earlier size, once nothing of it is needed
    if (!p.before || p.showFrom == p.before) return;
    for (int i = 0; i < p.aheadCount; i++) if (p.from[i] == p.before) return;
    h264Close(p.before);
    p.before = nullptr;
}
static void pickFrame(Player& p) { // what belongs on the screen now
    int k = -1;
    while (k + 1 < p.aheadCount && p.ahead[k + 1]->time <= p.time) k++;
    if (k < 0 && !p.show && p.aheadCount && p.ready < 2) k = 0; // the first one, though it starts a moment later
    if (k < 0) return;
    if (p.show) p.show->held = 0;
    for (int i = 0; i < k; i++) { p.ahead[i]->held = 0; if (!p.seeking) p.lost++; }
    p.show = p.ahead[k]; p.showFrom = p.from[k];
    p.shown++;
    p.fresh = true;
    for (int i = k + 1; i < p.aheadCount; i++) { p.ahead[i - k - 1] = p.ahead[i]; p.from[i - k - 1] = p.from[i]; }
    p.aheadCount -= k + 1;
    retire(p);
    if (p.show->w != p.w || p.show->h != p.h) { p.w = p.show->w; p.h = p.show->h; say(p, "resize"); }
}
static void thinOut(Player& p) { // on the way to a place, only the last picture before it counts
    int k = 0;
    while (k + 1 < p.aheadCount && p.ahead[k + 1]->time <= p.time) k++;
    if (!k) return;
    for (int i = 0; i < k; i++) p.ahead[i]->held = 0;
    for (int i = k; i < p.aheadCount; i++) { p.ahead[i - k] = p.ahead[i]; p.from[i - k] = p.from[i]; }
    p.aheadCount -= k;
    retire(p);
}
bool playerWork(Player& p, uint32_t ms) {
    uint32_t passed = ms - p.lastMs;
    p.lastMs = ms;
    if (p.problem || (!p.video.here && !p.sound.here)) return false;
    if (!p.ready) { p.ready = 1; p.written = -1; p.video.needKey = true; int64_t at = p.time; p.video.next = seekPlace(p.video, true, at); p.sound.next = seekPlace(p.sound, false, at); say(p, "durationchange"); say(p, "loadedmetadata"); if (at) { p.seeking = true; say(p, "seeking"); } }
    bool hasVideo = p.video.here, hasSound = p.sound.here;
    int64_t v = hasVideo ? reaches(p, p.video, p.time) : FOREVER, a = hasSound ? reaches(p, p.sound, p.time) : FOREVER, to = v < a ? v : a;
    // The clock.
    bool running = !p.paused && !p.waiting && !p.seeking && !p.ended && p.ready >= 3;
    if (running) {
        p.time += static_cast<int64_t>(passed < 500 ? passed : 500) * p.rate;
        if (p.voice && p.written > 0 && soundQueued(p.voice) > 0) {
            int64_t heard = p.written - static_cast<int64_t>(soundQueued(p.voice)) * SECOND / tuneRate(p.tune), off = heard - p.time;
            if (off > 90000 || off < -90000) p.time = heard > 0 ? heard : 0; else p.time += off / 8;
            if (p.time < 0) p.time = 0;
        }
        if (p.duration >= 0 && p.time > p.duration) p.time = p.duration;
        if (ms - p.tickMs > 250) { p.tickMs = ms; say(p, "timeupdate"); }
    }
    // Decoding.
    bool more = false;
    if (hasSound) for (int i = 0; i < 4 && decodeSound(p); i++) more = true;
    if (hasVideo && p.aheadCount >= MOST_AHEAD) thinOut(p);
    if (hasVideo && !p.problem) more |= decodeVideo(p);
    if (p.problem) return false;
    if (p.voice) { soundLoud(p.voice, p.muted ? 0 : p.volume); }
    // Where that brings us.
    bool videoIn = !hasVideo || p.video.next >= p.video.s.n || p.video.s.at[p.video.next].dts > p.time || (p.aheadCount >= MOST_AHEAD && p.ahead[MOST_AHEAD - 1]->time > p.time);
    if (videoIn && (hasVideo && p.video.s.n)) pickFrame(p); else if (running) pickFrame(p);
    bool here = to > p.time || (p.over && to == FOREVER) || (p.duration >= 0 && p.time >= p.duration), some = here && (!hasVideo || (videoIn && p.show));
    if (p.seeking && here && videoIn) { p.seeking = false; if (p.voice && !p.paused) soundRun(p.voice, true); say(p, "timeupdate"); say(p, "seeked"); if (!p.paused && !p.waiting && p.ready >= 3) say(p, "playing"); }
    int ready = p.seeking ? 1 : !some ? (p.ready > 2 && here ? p.ready : 1) : to > p.time + 2 * SECOND ? 4 : to > p.time + 60000 || to == FOREVER ? 3 : 2;
    if (ready == 2 && p.duration >= 0 && to + HOLE >= p.duration) ready = 4;
    int before = p.ready;
    p.ready = ready;
    if (before < 2 && ready >= 2 && p.shown <= 1) say(p, "loadeddata");
    if (before < 3 && ready >= 3) { say(p, "canplay"); }
    if (before < 4 && ready == 4) say(p, "canplaythrough");
    if (!p.paused && !p.ended) {
        if (!p.waiting && ready < 3 && !p.seeking && before >= 3) { p.waiting = true; if (p.voice) soundRun(p.voice, false); say(p, "waiting"); }
        else if ((p.waiting || before < 3) && (ready == 4 || (ready == 3 && !p.waiting))) { p.waiting = false; say(p, "playing"); }
        bool on = !p.waiting && !p.seeking && p.ready >= 3;
        if (p.voice) soundRun(p.voice, on);
        if (on && p.duration > 0 && (p.time >= p.duration || (p.over && (!hasVideo || p.video.next >= p.video.s.n) && !p.aheadCount && p.time + 60000 > p.duration))) {
            if (p.loop) playerSeek(p, 0);
            else { p.time = p.duration; p.ended = p.paused = true; if (p.voice) soundRun(p.voice, false); say(p, "timeupdate"); say(p, "pause"); say(p, "ended"); }
        }
    }
    return more;
}
Picture32* playerPicture(Player& p, int w, int h) {
    if (!p.show || w <= 0 || h <= 0 || w > 4096 || h > 4096) return nullptr;
    if (p.pic && (p.pic->w != w || p.pic->h != h)) freeImage(p.pic);
    if (!p.pic) {
        p.pic = static_cast<Picture32*>(kmallocAny(sizeof(Picture32)));
        if (!p.pic) return nullptr;
        *p.pic = {static_cast<uint32_t*>(kmallocAny(static_cast<size_t>(w) * static_cast<size_t>(h) * 4)), w, h, 0, 0, false, nullptr, 0};
        if (!p.pic->px) { kfree(p.pic); p.pic = nullptr; return nullptr; }
        p.fresh = true;
    }
    if (!p.fresh) return p.pic;
    p.fresh = false;
    p.pic->ownW = p.w; p.pic->ownH = p.h;
    int iw = w, ih = static_cast<int>(static_cast<int64_t>(w) * p.h / p.w); // all of it, in its own shape
    if (ih > h) { ih = h; iw = static_cast<int>(static_cast<int64_t>(h) * p.w / p.h); }
    if (iw >= w - 2) iw = w;
    if (ih >= h - 2) ih = h;
    int x = (w - iw) / 2, y = (h - ih) / 2;
    if (iw < 1 || ih < 1) return p.pic;
    p.pic->clear = x || y;
    if (p.pic->clear) memset(p.pic->px, 0, static_cast<size_t>(w) * static_cast<size_t>(h) * 4);
    videoToPixels(*p.show, p.pic->px + y * w + x, iw, ih, w);
    return p.pic;
}
bool playerKnows(const char* t, bool file) { // video/mp4; codecs="avc1.4d401e, mp4a.40.2"
    char s[200];
    copyText(s, sizeof(s), t);
    for (char* c = s; *c; c++) if (*c >= 'A' && *c <= 'Z') *c = static_cast<char>(*c + 32);
    static const char* const ALONE[] = {"audio/mpeg", "audio/mp3", "audio/flac", "audio/x-flac", "audio/wav", "audio/x-wav", "audio/wave", "audio/aac"};
    if (file) for (const char* a : ALONE) if (startsWith(s, a)) return true;
    if (!startsWith(s, "video/mp4") && !startsWith(s, "audio/mp4") && !startsWith(s, "audio/x-m4a") && !startsWith(s, "video/x-m4v")) return false;
    const char* c = findText(s, "codecs");
    if (!c) return true;
    for (c += 6; *c == '=' || *c == ' ' || *c == '"' || *c == '\''; c++) {}
    while (*c && *c != '"' && *c != '\'' && *c != ';') {
        while (*c == ' ' || *c == ',') c++;
        if (startsWith(c, "avc1") || startsWith(c, "avc3")) { // at most High, 8 bit
            const char* k = c + 4;
            if (*k == '.' && !(startsWith(k, ".42") || startsWith(k, ".4d") || startsWith(k, ".58") || startsWith(k, ".64"))) return false;
        } else if (!startsWith(c, "mp4a.40.2") && !startsWith(c, "mp4a.40.5") && !startsWith(c, "mp4a.67")) return false;
        while (*c && *c != ',' && *c != '"' && *c != '\'' && *c != ';') c++;
    }
    return true;
}
