#include <stick.hpp>
#include <clock.hpp>
#include <desktop.hpp>
#include <drives.hpp>
#include <interrupts.hpp>
#include <kernel.hpp>
#include <serial.hpp>
#include <shell.hpp>
#include <string.hpp>
#include <task.hpp>
#include <text.hpp>
#include <users.hpp>

// After Microsoft's "FAT: General Overview of On-Disk Format" and "exFAT file system
// specification". Everything that comes from a stick may be damaged or malicious: all numbers
// are checked, all chains are bounded.
//
// How a change is written: new contents go to free clusters, then the entries in the
// directories change, and only then the old clusters are free. When the stick is pulled out in
// between, a file has its old contents or its new ones.

static const uint32_t LAST = 0xFFFFFFFF, BAD = 0xFFFFFFF7, NOWHERE = 0xFFFFFFFF;
static const uint32_t MOST_ENTRIES = 300000;

struct Chain { uint32_t first, run; };  // run: that many clusters in a row, and no chain (exFAT); 0: a chain
struct Gone { Node* in; uint32_t slot; uint16_t slots; Chain data; Gone* next; };
struct Mount {
    bool on, ex;
    Drive d;
    uint32_t number;                    // of the disk; another one means another stick
    int bits;                           // of an entry in the table: 12, 16, 32
    uint64_t at, tableAt, dataAt, rootAt; // sectors
    uint32_t tableSectors, tables, perCluster, clusters, rootSectors, infoAt;
    Chain root;
    uint32_t* next;                     // the table, one number for each cluster, whatever the disk uses
    uint8_t* stale;                     // a bit for each of its sectors that has to be written
    uint8_t* map; Chain mapAt; uint32_t mapBytes; uint8_t* mapStale; // exFAT: a bit for each cluster in use
    uint16_t* upper;                    // exFAT: capital letters
    uint32_t free, hint, entries;
    Node* node;
    Gone* gone;
    bool marked;                        // the stick says that it is being written
    char name[48];
    const char* trouble;
    const char* told;
};
struct Away {
    Mount* m;
    Node* in;                           // the directory with its entry; null: has none yet
    uint32_t slot; uint16_t slots;
    Chain data;
    uint64_t size;
    int64_t time;                       // as in the entry
    uint32_t sum;                       // of the name, as in the entry
    uint32_t usedMs;
    uint32_t up;                        // of a folder: the cluster its ".." names
    uint8_t attributes;
    bool loaded, dirty, stale;          // stale: the entry does not fit any more
};
static Mount g_mounts[4];
static uint32_t g_seen[PLUG_UNITS];              // the disks that were looked at
static bool g_hurry = false;
uint32_t g_stickTurn = 0;

static uint16_t u16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }
static uint32_t u32(const uint8_t* p) { return u16(p) | static_cast<uint32_t>(u16(p + 2)) << 16; }
static uint64_t u64(const uint8_t* p) { return u32(p) | static_cast<uint64_t>(u32(p + 4)) << 32; }
static void p16(uint8_t* p, uint32_t v) { p[0] = static_cast<uint8_t>(v); p[1] = static_cast<uint8_t>(v >> 8); }
static void p32(uint8_t* p, uint32_t v) { p16(p, v); p16(p + 2, v >> 16); }
static void p64(uint8_t* p, uint64_t v) { p32(p, static_cast<uint32_t>(v)); p32(p + 4, static_cast<uint32_t>(v >> 32)); }
static uint32_t sumOf(const char* t) { uint32_t s = 2166136261u; for (; *t; t++) s = (s ^ static_cast<uint8_t>(*t)) * 16777619u; return s; }
static void rest(uint32_t ms) { for (uint32_t t = timerMillis(); timerMillis() - t < ms;) cpuRelax(); }

// ---------------------------------------------------------------------------
// Sectors and clusters
// ---------------------------------------------------------------------------
static bool here(const Mount& m) { return m.on && plugNumber(m.d.unit) == m.number; }
static bool get(Mount& m, uint64_t sector, void* to, uint32_t n) { return here(m) && driveRead(m.d, m.at + sector, to, n); }
static bool put(Mount& m, uint64_t sector, const void* from, uint32_t n) { return here(m) && driveWrite(m.d, m.at + sector, from, n); }
static uint32_t clusterBytes(const Mount& m) { return m.perCluster * 512; }
static bool inside(const Mount& m, uint32_t c) { return c >= 2 && c < m.clusters + 2; }
static uint64_t sectorOf(const Mount& m, uint32_t c) { return m.dataAt + static_cast<uint64_t>(c - 2) * m.perCluster; }
static bool usedAt(const Mount& m, uint32_t c) { return m.ex ? m.map[(c - 2) / 8] >> ((c - 2) & 7) & 1 : m.next[c] != 0; }

static void setNext(Mount& m, uint32_t c, uint32_t v) {
    m.next[c] = v;
    const uint32_t from = m.bits == 12 ? c * 3 / 2 : c * static_cast<uint32_t>(m.bits / 8), to = m.bits == 12 ? from + 1 : from;
    m.stale[from / 512 / 8] = static_cast<uint8_t>(m.stale[from / 512 / 8] | 1 << (from / 512 & 7));
    m.stale[to / 512 / 8] = static_cast<uint8_t>(m.stale[to / 512 / 8] | 1 << (to / 512 & 7));
}
static void setUsed(Mount& m, uint32_t c, bool used) { // exFAT
    uint8_t& b = m.map[(c - 2) / 8];
    const uint8_t bit = static_cast<uint8_t>(1 << ((c - 2) & 7));
    b = static_cast<uint8_t>(used ? b | bit : b & ~bit);
    const uint32_t s = (c - 2) / 8 / 512;
    m.mapStale[s / 8] = static_cast<uint8_t>(m.mapStale[s / 8] | 1 << (s & 7));
}
static uint32_t after(const Mount& m, const Chain& c, uint32_t at) {
    if (c.run) return at + 1 < c.first + c.run ? at + 1 : LAST;
    return m.next[at];
}
static uint32_t lengthOf(const Mount& m, const Chain& c) { // in clusters; 0: broken
    if (c.run) return inside(m, c.first) && c.run <= m.clusters && inside(m, c.first + c.run - 1) ? c.run : 0;
    uint32_t n = 0;
    for (uint32_t at = c.first; at != LAST; at = m.next[at]) if (!inside(m, at) || ++n > m.clusters) return 0;
    return n;
}
static void release(Mount& m, const Chain& c) {
    uint32_t at = c.first;
    for (uint32_t n = 0; inside(m, at) && n <= m.clusters && usedAt(m, at); n++) {
        const uint32_t then = after(m, c, at);
        if (!c.run) setNext(m, at, 0);
        if (m.ex) setUsed(m, at, false);
        m.free++;
        at = then;
    }
}
static bool take(Mount& m, uint32_t n, Chain& out) { // n free clusters, in a row where possible
    out = {0, 0};
    if (n > m.free) return false;
    uint32_t last = 0, c = m.hint;
    for (uint32_t looked = 0; n && looked < m.clusters; looked++, c++) {
        if (!inside(m, c)) c = 2;
        if (usedAt(m, c)) continue;
        setNext(m, c, LAST);
        if (m.ex) setUsed(m, c, true);
        if (last) setNext(m, last, c); else out.first = c;
        last = c;
        m.free--;
        n--;
    }
    m.hint = c;
    if (n) { if (out.first) release(m, out); out = {0, 0}; return false; }
    return true;
}
// Moves bytes of a chain in as few steps as possible. each(sector, offset, sectors) gives false to stop.
template <class Each> static bool overChain(Mount& m, const Chain& c, uint64_t bytes, Each each) {
    uint64_t done = 0;
    for (uint32_t at = c.first, n = 0; done < bytes;) {
        if (!inside(m, at) || n > m.clusters) return false;
        uint32_t many = 1, to = after(m, c, at);
        while (to == at + many && done + static_cast<uint64_t>(many) * clusterBytes(m) < bytes && (many + 1) * m.perCluster <= DRIVE_PIECE) { many++; to = after(m, c, to); }
        n += many;
        uint64_t part = static_cast<uint64_t>(many) * clusterBytes(m);
        if (part > bytes - done) part = bytes - done;
        const uint32_t sectors = static_cast<uint32_t>((part + 511) / 512);
        for (uint32_t s = 0; s < sectors; s += DRIVE_PIECE) // one cluster can be more than what moves at once
            if (!each(sectorOf(m, at) + s, done + s * 512ull, sectors - s < DRIVE_PIECE ? sectors - s : DRIVE_PIECE)) return false;
        done += part;
        at = to;
    }
    return true;
}
static bool writeTable(Mount& m) {
    static uint8_t s[512];              // under the lock
    for (uint32_t i = 0; i < m.tableSectors; i++) {
        if (!(i & 7) && !m.stale[i / 8]) { i += 7; continue; }
        if (!(m.stale[i / 8] >> (i & 7) & 1)) continue;
        if (!get(m, m.tableAt + i, s, 1)) return false; // for the bits that are not ours
        if (m.bits == 12) {
            for (uint32_t c = i * 512 * 2 / 3; c < m.clusters + 2 && c * 3 / 2 <= i * 512 + 511; c++) {
                const uint32_t v = m.next[c] & 0xFFF, b = c * 3 / 2;
                const uint8_t lo = static_cast<uint8_t>(c & 1 ? v << 4 : v), hi = static_cast<uint8_t>(c & 1 ? v >> 4 : v >> 8);
                if (b / 512 == i) s[b % 512] = static_cast<uint8_t>(c & 1 ? (s[b % 512] & 15) | lo : lo);
                if ((b + 1) / 512 == i) s[(b + 1) % 512] = static_cast<uint8_t>(c & 1 ? hi : (s[(b + 1) % 512] & 0xF0) | hi);
            }
        } else {
            const uint32_t each = static_cast<uint32_t>(m.bits / 8), in = 512 / each;
            for (uint32_t k = 0; k < in; k++) {
                const uint32_t c = i * in + k;
                if (c >= m.clusters + 2) break;
                if (each == 2) p16(s + k * 2, m.next[c]);
                else p32(s + k * 4, m.ex ? m.next[c] : (u32(s + k * 4) & 0xF0000000) | (m.next[c] & 0x0FFFFFFF));
            }
        }
        for (uint32_t t = 0; t < m.tables; t++) if (!put(m, m.tableAt + static_cast<uint64_t>(t) * m.tableSectors + i, s, 1)) return false;
        m.stale[i / 8] = static_cast<uint8_t>(m.stale[i / 8] & ~(1 << (i & 7)));
    }
    if (m.ex) {
        const bool ok = overChain(m, m.mapAt, m.mapBytes, [&](uint64_t sector, uint64_t from, uint32_t n) {
            for (uint32_t k = 0; k < n; k++) {
                const uint32_t i = static_cast<uint32_t>(from / 512) + k;
                if (!(m.mapStale[i / 8] >> (i & 7) & 1)) continue;
                if (!put(m, sector + k, m.map + i * 512, 1)) return false;
                m.mapStale[i / 8] = static_cast<uint8_t>(m.mapStale[i / 8] & ~(1 << (i & 7)));
            }
            return true;
        });
        if (!ok) return false;
    } else if (m.infoAt) {              // how much is free, for other systems
        if (!get(m, m.infoAt, s, 1)) return false;
        if (u32(s) == 0x41615252 && u32(s + 484) == 0x61417272) { p32(s + 488, m.free); p32(s + 492, inside(m, m.hint) ? m.hint : 2); if (!put(m, m.infoAt, s, 1)) return false; }
    }
    return true;
}
static bool mark(Mount& m, bool busy) { // so that another system checks the stick if we do not get to the end
    if (m.marked == busy || m.bits == 12) return true;
    static uint8_t s[512];
    const uint64_t at = m.ex ? 0 : m.tableAt;
    if (!get(m, at, s, 1)) return false;
    if (m.ex) s[106] = static_cast<uint8_t>(busy ? s[106] | 2 : s[106] & ~2);
    else if (m.bits == 16) s[3] = static_cast<uint8_t>(busy ? s[3] & 0x7F : s[3] | 0x80);
    else s[7] = static_cast<uint8_t>(busy ? s[7] & 0xF7 : s[7] | 8);
    for (uint32_t t = 0; t < m.tables; t++) if (!put(m, at + static_cast<uint64_t>(t) * m.tableSectors, s, 1)) return false;
    if (!m.d.flush(m.d)) return false;
    if (!m.ex) m.next[1] = m.bits == 16 ? u16(s + 2) : u32(s + 4) & 0x0FFFFFFF;
    m.marked = busy;
    return true;
}

// ---------------------------------------------------------------------------
// Entries of directories
// ---------------------------------------------------------------------------
struct Entry { uint32_t slot; uint16_t slots; uint8_t attributes; Chain data; uint64_t size; int64_t time; char name[768]; };

static uint32_t toUtf8(const uint16_t* w, uint32_t n, char* out, uint32_t cap) {
    uint32_t k = 0;
    for (uint32_t i = 0; i < n && k + 5 < cap; i++) {
        uint32_t c = w[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < n && w[i + 1] >= 0xDC00 && w[i + 1] < 0xE000) c = 0x10000 + ((c - 0xD800) << 10) + (w[++i] - 0xDC00u);
        if (c < 0x20 || c == '/' || c == 0x7F) c = '_';
        if (c < 0x80) out[k++] = static_cast<char>(c);
        else if (c < 0x800) { out[k++] = static_cast<char>(0xC0 | c >> 6); out[k++] = static_cast<char>(0x80 | (c & 63)); }
        else if (c < 0x10000) { out[k++] = static_cast<char>(0xE0 | c >> 12); out[k++] = static_cast<char>(0x80 | (c >> 6 & 63)); out[k++] = static_cast<char>(0x80 | (c & 63)); }
        else { out[k++] = static_cast<char>(0xF0 | c >> 18); out[k++] = static_cast<char>(0x80 | (c >> 12 & 63)); out[k++] = static_cast<char>(0x80 | (c >> 6 & 63)); out[k++] = static_cast<char>(0x80 | (c & 63)); }
    }
    out[k] = '\0';
    return k;
}
static int toUtf16(const char* t, uint16_t* w) { // -1: such a name cannot be on a stick
    int n = 0;
    for (const uint8_t* p = reinterpret_cast<const uint8_t*>(t); *p;) {
        uint32_t c = *p++;
        const int more = c < 0x80 ? 0 : c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
        if (more) c &= 0x3Fu >> more;
        for (int i = 0; i < more; i++) { if ((*p & 0xC0) != 0x80) return -1; c = c << 6 | (*p++ & 63); }
        if (c < 0x20 || c > 0x10FFFF || c == '"' || c == '*' || c == ':' || c == '<' || c == '>' || c == '?' || c == '\\' || c == '|') return -1;
        if (n > 253) return -1;
        if (c >= 0x10000) { w[n++] = static_cast<uint16_t>(0xD800 + ((c - 0x10000) >> 10)); w[n++] = static_cast<uint16_t>(0xDC00 + ((c - 0x10000) & 0x3FF)); }
        else w[n++] = static_cast<uint16_t>(c);
    }
    return n && w[n - 1] != '.' && w[n - 1] != ' ' ? n : -1;
}
static int64_t fromStamp(uint32_t v) { // date and time as both formats write them, in local time
    const int y = 1980 + static_cast<int>(v >> 25), mo = v >> 21 & 15, d = v >> 16 & 31;
    if (!mo || mo > 12 || !d) return 0;
    const int64_t t = joinTime(y, mo, d, v >> 11 & 31, v >> 5 & 63, static_cast<int>(v & 31) * 2);
    return t - (clockLocal(t) - t);
}
static uint32_t toStamp(int64_t unixTime) {
    const DateTime t = splitTime(clockLocal(unixTime));
    if (t.year < 1980 || t.year > 2107) return 1u << 21 | 1u << 16;
    return static_cast<uint32_t>(t.year - 1980) << 25 | static_cast<uint32_t>(t.month) << 21 | static_cast<uint32_t>(t.day) << 16 | static_cast<uint32_t>(t.hour) << 11 | static_cast<uint32_t>(t.minute) << 5 | static_cast<uint32_t>(t.second / 2);
}
static uint8_t shortSum(const uint8_t* e) { uint8_t s = 0; for (int i = 0; i < 11; i++) s = static_cast<uint8_t>((s & 1) << 7 | s >> 1) + e[i]; return s; }
static const uint8_t LONG_AT[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};

// The next file or folder from slot `at` on; false: no more.
static bool nextEntry(const Mount& m, const uint8_t* dir, uint32_t slots, uint32_t& at, Entry& e) {
    static uint16_t w[260];
    if (m.ex) {
        for (; at < slots; at++) {
            const uint8_t* p = dir + at * 32;
            if (!p[0]) return false;
            if (p[0] != 0x85) continue;
            const uint32_t more = p[1];
            if (more < 2 || at + more >= slots || p[32] != 0xC0) continue;
            const uint8_t* s = p + 32;
            const uint32_t letters = s[3];
            if (!letters || (letters + 14) / 15 > more - 1) continue;
            bool good = true;
            for (uint32_t i = 0; i < letters; i++) { const uint8_t* q = p + 64 + i / 15 * 32; if (q[0] != 0xC1) good = false; w[i] = u16(q + 2 + i % 15 * 2); }
            if (!good) continue;
            e.slot = at; e.slots = static_cast<uint16_t>(more + 1); e.attributes = p[4]; e.size = u64(s + 24); e.time = fromStamp(u32(p + 12));
            e.data = {u32(s + 20), 0};
            if (s[1] & 2) e.data.run = static_cast<uint32_t>((e.size + clusterBytes(m) - 1) / clusterBytes(m));
            if (!e.size && !(p[4] & 16)) e.data = {0, 0};
            toUtf8(w, letters, e.name, sizeof(e.name));
            at += more + 1;
            return true;
        }
        return false;
    }
    uint32_t longs = 0, from = 0;       // pieces of a long name still to come, and its first slot
    uint8_t sum = 0;
    uint32_t letters = 0;
    for (; at < slots; at++) {
        const uint8_t* p = dir + at * 32;
        if (!p[0]) return false;
        if (p[0] == 0xE5) { letters = longs = 0; continue; }
        if ((p[11] & 0x3F) == 0x0F) {
            const uint32_t k = p[0] & 0x1F;
            if (p[0] & 0x40 && k && k <= 20) { longs = k; from = at; sum = p[13]; letters = k * 13; }
            if (!longs || k != longs || p[13] != sum) { letters = longs = 0; continue; }
            for (int i = 0; i < 13; i++) w[(k - 1) * 13 + static_cast<uint32_t>(i)] = u16(p + LONG_AT[i]);
            longs--;
            continue;
        }
        if (p[11] & 8 || p[0] == '.') { letters = longs = 0; continue; } // the name of the stick, "." and ".."
        if (letters && !longs && shortSum(p) == sum) {
            uint32_t n = 0;
            while (n < letters && n < 255 && w[n]) n++;
            toUtf8(w, n, e.name, sizeof(e.name));
            e.slot = from;
        } else {
            uint32_t n = 0;
            for (int i = 0; i < 11; i++) {
                if (i == 8 && p[8] != ' ') w[n++] = '.';
                uint8_t c = !i && p[0] == 5 ? 0xE5 : p[i];
                if (c == ' ') continue;
                if (p[12] & (i < 8 ? 8 : 16) && c >= 'A' && c <= 'Z') c = static_cast<uint8_t>(c + 32);
                w[n++] = c < 0x80 ? c : '_';
            }
            toUtf8(w, n, e.name, sizeof(e.name));
            e.slot = at;
        }
        e.slots = static_cast<uint16_t>(at - e.slot + 1);
        e.attributes = p[11];
        e.data = {(m.bits == 32 ? static_cast<uint32_t>(u16(p + 20)) << 16 : 0) | u16(p + 26), 0};
        e.size = u32(p + 28);
        e.time = fromStamp(u32(p + 22));
        at++;
        return true;
    }
    return false;
}

struct Listing { uint8_t* data; uint8_t* was; uint32_t bytes, old; Chain at; }; // was: as it is on the stick; old: how long it was there
static void drop(Listing& l) { kfree(l.data); l = {}; }
static bool dirMove(Mount& m, Listing& l, bool root, bool write, uint32_t start = 0) { // start: writes only from there on
    if (root && m.rootSectors) {
        for (uint32_t i = 0; i < m.rootSectors; i++) {
            if (!write) { if (!get(m, m.rootAt + i, l.data + i * 512, 1)) return false; }
            else if (memcmp(l.data + i * 512, l.was + i * 512, 512) && !put(m, m.rootAt + i, l.data + i * 512, 1)) return false;
        }
        return true;
    }
    return overChain(m, l.at, l.bytes, [&](uint64_t sector, uint64_t from, uint32_t n) {
        if (!write) return get(m, sector, l.data + from, n);
        for (uint32_t i = 0; i < n; i++, from += 512) if (from >= start && memcmp(l.data + from, l.was + from, 512)) { if (!put(m, sector + i, l.data + from, 1)) return false; memcpy(l.was + from, l.data + from, 512); }
        return true;
    });
}
static const char* const E_STICK = "The stick does not answer";
static const char* const E_BROKEN = "The stick is damaged; check it with another computer";
static const char* readList(Mount& m, const Chain& at, bool root, Listing& l) {
    l = {};
    l.at = at;
    if (root && m.rootSectors) l.bytes = m.rootSectors * 512;
    else {
        const uint32_t n = lengthOf(m, at);
        if (!n || n > (32u << 20) / clusterBytes(m) + 1) return E_BROKEN;
        l.bytes = n * clusterBytes(m);
    }
    l.data = static_cast<uint8_t*>(kmallocAny(l.bytes * 2));
    if (!l.data) return "Not enough memory";
    l.was = l.data + l.bytes;
    if (!dirMove(m, l, root, false)) { drop(l); return E_STICK; }
    memcpy(l.was, l.data, l.bytes);
    l.old = l.bytes;
    return nullptr;
}

// ---------------------------------------------------------------------------
// Plugging in
// ---------------------------------------------------------------------------
static Away* tie(Mount& m, Node* n) {
    if (!n->away) { n->away = static_cast<Away*>(kmallocAny(sizeof(Away))); if (n->away) memset(static_cast<void*>(n->away), 0, sizeof(Away)); }
    if (n->away) n->away->m = &m;
    return n->away;
}
static uint32_t above(const Mount& m, const Node* dir) { return m.ex || dir == m.node || !dir->away ? 0 : dir->away->data.first; } // as ".." says it
static const char* grow(Mount& m, Node* dir, const Chain& at, int depth) {
    Listing l;
    if (const char* why = readList(m, at, dir == m.node, l)) return why;
    Entry* e = static_cast<Entry*>(kmallocAny(sizeof(Entry)));
    const char* why = e ? nullptr : "Not enough memory";
    for (uint32_t i = 0; !why && nextEntry(m, l.data, l.bytes / 32, i, *e);) {
        if (m.entries >= MOST_ENTRIES) { m.trouble = "There are more files on it than can be shown"; break; }
        const bool isDir = e->attributes & 16;
        if (!e->name[0] || !strcmp(e->name, ".") || !strcmp(e->name, "..") || strlen(e->name) > 255) continue;
        if (!isDir && e->size && (!inside(m, e->data.first) || (e->size + clusterBytes(m) - 1) / clusterBytes(m) > m.clusters)) { m.trouble = E_BROKEN; continue; }
        Node* n = g_fs.plant(dir, e->name, isDir);
        Away* a = n ? tie(m, n) : nullptr;
        if (!a) { why = "Not enough memory"; break; }
        a->in = dir; a->slot = e->slot; a->slots = e->slots; a->data = e->data; a->size = isDir && !m.ex ? 0 : e->size; a->time = e->time; a->sum = sumOf(n->name); a->attributes = e->attributes; a->up = above(m, dir);
        n->mtime = e->time;
        if (e->attributes & 1) n->mode = 0444;
        m.entries++;
    }
    kfree(e);
    drop(l);
    if (depth < 40) for (Node* c = dir->child; c && !why; c = c->next) if (c->dir && c->away) {
        why = grow(m, c, c->away->data, depth + 1);
        if (why == E_BROKEN) { m.trouble = why; why = nullptr; c->special = true; } // that folder alone: nothing may be put into it
    }
    return why;
}
static const char* readTable(Mount& m) {
    if (m.clusters > (256u << 20) / 4) return "It is too large";
    m.next = static_cast<uint32_t*>(kmallocAny((static_cast<size_t>(m.clusters) + 2) * 4));
    m.stale = static_cast<uint8_t*>(kmallocAny(m.tableSectors / 8 + 1));
    const uint32_t PART = 128;
    uint8_t* s = static_cast<uint8_t*>(kmallocAny(PART * 512 + 512));
    if (!m.next || !m.stale || !s) { kfree(s); return "Not enough memory"; }
    memset(m.stale, 0, m.tableSectors / 8 + 1);
    const uint32_t all = m.clusters + 2;
    for (uint32_t i = 0, c = 0; c < all; i += PART) {
        // One sector more, because entries of 12 bits cross the border.
        const uint32_t left = m.tableSectors > i ? m.tableSectors - i : 0, n = left < PART + 1 ? left : PART + 1;
        if (!n || !get(m, m.tableAt + i, s, n)) { kfree(s); return n ? E_STICK : E_BROKEN; }
        for (; c < all; c++) {
            const uint64_t b = (m.bits == 12 ? c * 3ull / 2 : c * static_cast<uint64_t>(m.bits / 8)) - i * 512ull;
            if (b >= PART * 512) break;
            if (b + static_cast<uint32_t>(m.bits == 32 ? 4 : 2) > n * 512) { kfree(s); return E_BROKEN; }
            uint32_t v = m.bits == 12 ? (c & 1 ? u16(s + b) >> 4 : u16(s + b) & 0xFFF) : m.bits == 16 ? u16(s + b) : m.ex ? u32(s + b) : u32(s + b) & 0x0FFFFFFF;
            const uint32_t top = m.bits == 12 ? 0xFF0 : m.bits == 16 ? 0xFFF0 : m.ex ? 0xFFFFFFF0 : 0x0FFFFFF0;
            if (c >= 2 && v >= top) v = (v & 15) == 7 ? BAD : LAST;
            m.next[c] = v;
        }
    }
    kfree(s);
    return nullptr;
}
static void forget(Mount& m) {
    while (Gone* g = m.gone) { m.gone = g->next; kfree(g); }
    kfree(m.next); kfree(m.stale); kfree(m.map); kfree(m.mapStale); kfree(m.upper);
    memset(static_cast<void*>(&m), 0, sizeof(m));
}
static uint16_t capital(const Mount& m, uint16_t c) { return m.upper ? m.upper[c] : c >= 'a' && c <= 'z' ? static_cast<uint16_t>(c - 32) : c; }
static const char* readExtras(Mount& m, char* label) { // the special entries in the top folder
    Listing l;
    if (const char* why = readList(m, m.root, true, l)) return why;
    const char* why = nullptr;
    for (uint32_t i = 0; i < l.bytes && !why; i += 32) {
        const uint8_t* p = l.data + i;
        if (!p[0]) break;
        if (!m.ex) {
            if ((p[11] & 0x3F) == 0x0F || !(p[11] & 8) || p[0] == 0xE5) continue;
            for (int k = 0; k < 11; k++) label[k] = static_cast<char>(p[k] < 0x80 ? p[k] : '_');
            label[11] = '\0';
        } else if (p[0] == 0x83 && p[1] <= 11) {
            uint16_t w[11];
            for (int k = 0; k < p[1]; k++) w[k] = u16(p + 2 + k * 2);
            toUtf8(w, p[1], label, 40);
        } else if (p[0] == 0x81 && !(p[1] & 1) && !m.map) {
            const uint64_t size = u64(p + 24);
            m.mapAt = {u32(p + 20), 0};
            if (size < (m.clusters + 7) / 8 || size > m.clusters) { why = E_BROKEN; break; }
            m.mapBytes = (m.clusters + 7) / 8;
            const uint32_t room = (m.mapBytes + 511) / 512 * 512;
            m.map = static_cast<uint8_t*>(kmallocAny(room));
            m.mapStale = static_cast<uint8_t*>(kmallocAny(room / 512 / 8 + 1));
            if (!m.map || !m.mapStale) { why = "Not enough memory"; break; }
            memset(m.mapStale, 0, room / 512 / 8 + 1);
            if (!overChain(m, m.mapAt, m.mapBytes, [&](uint64_t s, uint64_t from, uint32_t n) { return get(m, s, m.map + from, n); })) why = E_STICK;
        } else if (p[0] == 0x82 && !m.upper) {
            const uint64_t size = u64(p + 24);
            const Chain at = {u32(p + 20), 0};
            if (size > 131072 || size < 2) { why = E_BROKEN; break; }
            uint8_t* t = static_cast<uint8_t*>(kmallocAny(static_cast<size_t>(size) + 512));
            m.upper = static_cast<uint16_t*>(kmallocAny(131072));
            if (!t || !m.upper) { kfree(t); why = "Not enough memory"; break; }
            for (uint32_t k = 0; k < 65536; k++) m.upper[k] = static_cast<uint16_t>(k);
            if (!overChain(m, at, size, [&](uint64_t s, uint64_t from, uint32_t n) { return get(m, s, t + from, n); })) why = E_STICK;
            else for (uint32_t k = 0, c = 0; k + 1 < size && c < 65536; k += 2) {
                const uint16_t v = u16(t + k);
                if (v == 0xFFFF && k + 3 < size) { k += 2; c += u16(t + k); } else m.upper[c++] = v; // a row of letters without capitals
            }
            kfree(t);
        }
    }
    drop(l);
    return why ? why : m.ex && !m.map ? E_BROKEN : nullptr;
}
static bool power2(uint32_t v) { return v && !(v & (v - 1)); }
static bool shape(Mount& m, const uint8_t* b, uint64_t room) { // what the first sector says; false: not one of ours
    if (b[510] != 0x55 || b[511] != 0xAA) return false;
    if (!memcmp(b + 3, "EXFAT   ", 8)) {
        if (b[108] != 9 || b[109] > 16 || !b[110] || b[110] > 2) return false;
        m.ex = true; m.bits = 32; m.tables = 1;
        m.perCluster = 1u << b[109];
        m.tableAt = u32(b + 80); m.tableSectors = u32(b + 84);
        m.dataAt = u32(b + 88); m.clusters = u32(b + 92);
        m.root = {u32(b + 96), 0};
        if (b[106] & 1) m.tableAt += m.tableSectors; // the second table is the one in use
        return m.clusters && m.clusters < 0x10000000 && u64(b + 72) <= room && m.dataAt + static_cast<uint64_t>(m.clusters) * m.perCluster <= room && m.tableAt + m.tableSectors <= room && m.tableSectors * 128ull >= m.clusters + 2ull && inside(m, m.root.first);
    }
    if (u16(b + 11) != 512 || !power2(b[13]) || !u16(b + 14) || !b[16] || b[16] > 2 || (b[0] != 0xEB && b[0] != 0xE9)) return false;
    const uint32_t small = u16(b + 19), total = small ? small : u32(b + 32), few = u16(b + 22);
    m.perCluster = b[13]; m.tables = b[16];
    m.tableAt = u16(b + 14); m.tableSectors = few ? few : u32(b + 36);
    m.rootSectors = (u16(b + 17) * 32u + 511) / 512;
    m.rootAt = m.tableAt + static_cast<uint64_t>(m.tables) * m.tableSectors;
    m.dataAt = m.rootAt + m.rootSectors;
    if (!few && b[40] & 0x80) { if ((b[40] & 15) >= m.tables) return false; m.tableAt += static_cast<uint64_t>(b[40] & 15) * m.tableSectors; m.tables = 1; } // only one of the tables is in use
    if (!m.tableSectors || total > room || m.dataAt >= total) return false;
    m.clusters = static_cast<uint32_t>((total - m.dataAt) / m.perCluster);
    m.bits = m.clusters < 4085 ? 12 : m.clusters < 65525 ? 16 : 32;
    if (!few != (m.bits == 32) || m.clusters >= 0x0FFFFFF0) return false;
    if (m.bits == 32) { m.root = {u32(b + 44), 0}; m.infoAt = u16(b + 48); if (m.infoAt == 0xFFFF || m.infoAt >= m.tableAt) m.infoAt = 0; if (m.rootSectors || !inside(m, m.root.first)) return false; }
    else if (!m.rootSectors) return false;
    return static_cast<uint64_t>(m.tableSectors) * 512 * 8 / static_cast<uint32_t>(m.bits) >= m.clusters + 2ull;
}
static Node* below(Node* n, const char* name) { for (Node* c = n ? n->child : nullptr; c; c = c->next) if (sameNoCase(c->name, name)) return c; return nullptr; }
static void cutLoose(Node* n) { kfree(n->away); n->away = nullptr; for (Node* c = n->child; c; c = c->next) cutLoose(c); }
static bool openAt(const Drive& d, uint32_t number, uint64_t at, uint64_t room) {
    static uint8_t b[512];
    Mount* free = nullptr;
    for (Mount& m : g_mounts) if (!m.on && !free) free = &m;
    if (!free) return false;
    Mount& m = *free;
    memset(static_cast<void*>(&m), 0, sizeof(m));
    m.on = true; m.d = d; m.number = number; m.at = at; m.hint = 2;
    if (!get(m, 0, b, 1) || !shape(m, b, room)) { m.on = false; return false; }
    char label[48] = "";
    if (!m.ex && b[m.bits == 32 ? 66 : 38] == 0x29) { memcpy(label, b + (m.bits == 32 ? 71 : 43), 11); label[11] = '\0'; if (startsWith(label, "NO NAME")) label[0] = '\0'; }
    const char* why = readTable(m);
    if (!why) why = readExtras(m, label);
    if (!why) {
        for (uint32_t c = 2; c < m.clusters + 2; c++) if (!usedAt(m, c)) m.free++;
        int n = static_cast<int>(strlen(label));
        while (n && label[n - 1] == ' ') label[--n] = '\0';
        for (char* c = label; *c; c++) if (*c == '/' || *c < ' ') *c = '_';
        if (!label[0] || label[0] == '.') copyText(label, sizeof(label), "USB stick");
        AsRoot root;
        g_fs.mkdir("/media");
        Node* media = g_fs.find("/media");
        if (media) media->special = true;
        copyText(m.name, sizeof(m.name), label);
        for (int i = 2; below(media, m.name) && i < 20; i++) formatText(m.name, sizeof(m.name), "%.40s %d", label, i);
        User u;
        if (userFind(DEFAULT_USER, &u)) g_cred = {u.uid, u.gid, false}; // whoever sits here owns what is on it
        m.node = media ? g_fs.plant(media, m.name, true) : nullptr;
        Away* a = m.node ? tie(m, m.node) : nullptr;
        why = a ? nullptr : "Not enough memory";
        if (a) { a->data = m.root; a->loaded = true; m.node->special = true; why = grow(m, m.node, m.root, 0); m.node->special = false; g_stickTurn++; }
    }
    char t[160];
    formatText(t, sizeof(t), "[stick] %s: %s, %u clusters of %u sectors, %u free, %u entries%s%s\n", m.name, m.ex ? "exFAT" : m.bits == 12 ? "FAT12" : m.bits == 16 ? "FAT16" : "FAT32", m.clusters, m.perCluster, m.free, m.entries, why ? ": " : "", why ? why : "");
    Serial::writeString(t);
    const bool ours = !why && below(below(m.node, "boot"), "new64.elf"); // this system itself: nobody should change it by accident
    if (why || ours) {
        if (why) { formatText(t, sizeof(t), "The stick cannot be read: %s", why); deskSay(t); }
        if (m.node) { Node* n = m.node; cutLoose(n); g_fs.uproot(n); }
        forget(m);
        return ours;
    }
    return true;
}
static void plugged(int unit, uint32_t number) {
    Drive list[PLUG_UNITS];
    Locked lock(g_drivesBusy);
    if (!lock.ok) return;
    const int n = plugDisks(list, PLUG_UNITS);
    const Drive* d = nullptr;
    for (int i = 0; i < n; i++) if (list[i].unit == unit) d = &list[i];
    if (!d) return;
    if (d->sectorSize != 512) { deskSay("This stick has sectors of a size that cannot be used here"); return; }
    static uint8_t b[512], entry[512];
    Drive disk = *d;
    if (!driveRead(disk, 0, b, 1)) return;
    int found = 0;
    if (openAt(disk, number, 0, disk.sectors)) found++;
    else if (b[510] == 0x55 && b[511] == 0xAA) {
        if (b[450] == 0xEE) {
            if (!driveRead(disk, 1, b, 1) || memcmp(b, "EFI PART", 8)) return;
            const uint64_t table = u64(b + 72);
            const uint32_t count = u32(b + 80), size = u32(b + 84);
            if (size != 128) return;
            for (uint32_t i = 0; i < count && i < 128; i++) {
                if (!(i & 3) && !driveRead(disk, table + i / 4, entry, 1)) return;
                const uint8_t* p = entry + (i & 3) * 128;
                const uint64_t from = u64(p + 32), to = u64(p + 40);
                if (u64(p) | u64(p + 8) && from && to >= from && to < disk.sectors && openAt(disk, number, from, to - from + 1)) found++;
            }
        } else {
            uint8_t table[64];
            memcpy(table, b + 446, 64);
            for (int i = 0; i < 4; i++) {
                const uint8_t* p = table + i * 16;
                const uint64_t from = u32(p + 8), many = u32(p + 12);
                if (p[4] && from && many && from + many <= disk.sectors && openAt(disk, number, from, many)) found++;
            }
        }
    }
    for (Mount& m : g_mounts) if (m.on && m.number == number) { char t[96]; formatText(t, sizeof(t), "%s is in Files now", m.name); deskSay(t); return; }
    if (!found) deskSay("There is nothing on this stick that can be read here");
}

// ---------------------------------------------------------------------------
// Contents
// ---------------------------------------------------------------------------
bool stickOnly(const Node* n) { return n->away && !n->dir && !n->away->loaded; }
uint64_t fileSize(const Node* n) { return stickOnly(n) ? n->away->size : n->data.len; }
const void* stickOf(const Node* n) { for (; n && n != n->parent; n = n->parent) if (n->away) return n->away->m; return nullptr; }
bool stickRoot(const Node* n) { return n->away && n->away->m && n->away->m->node == n; }
void stickFresh(Node* n) { if (n->away && !n->dir) n->away->loaded = true; }
void stickChanged(Node* n) { if (n->away && n->away->loaded) n->away->dirty = true; } // without its contents here nothing was changed
static void bury(Away* a, bool data) { // its entry has to go, and its clusters
    if (!a->m || !a->m->on || (!a->in && !(data && a->data.first))) return;
    Gone* g = static_cast<Gone*>(kmallocAny(sizeof(Gone)));
    if (!g) return;
    *g = {a->in, a->slot, a->slots, data ? a->data : Chain{0, 0}, a->m->gone};
    a->m->gone = g;
    a->in = nullptr;
}
void stickMoved(Node* n) { if (n->away) { bury(n->away, false); n->away->stale = true; } }
void stickCut(Node* n) { if (n->away) { bury(n->away, true); n->away->data = {0, 0}; } }
void stickGone(Node* n) {
    Away* a = n->away;
    if (!a) return;
    if (a->m && a->m->on) {
        for (Gone* g = a->m->gone; g; g = g->next) if (g->in == n) g->in = nullptr; // the folder goes, and its entries with it
        if (a->m->node != n) bury(a, true);
        g_fs.changes++;
    }
    kfree(a);
    n->away = nullptr;
}
const char* stickRead(const Node* n, Buffer& out) {
    if (!stickOnly(n)) return !n->data.len || out.append(n->data.data, n->data.len) ? nullptr : "Not enough memory";
    FsWalk hold;                        // the node stays while we wait
    Locked lock(g_drivesBusy);
    if (!lock.ok) return "Interrupted";
    const Away* a = n->away;
    if (!a || !here(*a->m)) return E_STICK;
    if (!a->size) return nullptr;
    if (a->size > bigLimit() || out.len + a->size > out.limit) return "The file does not fit into memory";
    const size_t need = out.len + static_cast<size_t>(a->size);
    if (out.cap < need + 512) {         // room for whole sectors, and the zero behind the end
        char* p = static_cast<char*>(kmallocAny(need + 512));
        if (!p) return "Not enough memory";
        if (out.len) memcpy(p, out.data, out.len);
        kfree(out.data);
        out.data = p; out.cap = need + 512;
    }
    uint8_t* to = reinterpret_cast<uint8_t*>(out.data) + out.len;
    const Chain from = a->data;         // it may be deleted meanwhile
    const bool ok = overChain(*a->m, from, a->size, [&](uint64_t s, uint64_t from, uint32_t many) { return !interruptRequested() && get(*a->m, s, to + from, many); });
    if (!ok) { out.data[out.len] = '\0'; return here(*a->m) ? "Input/output error" : E_STICK; }
    out.len = need;
    out.data[need] = '\0';
    return nullptr;
}
const char* stickLoad(Node* n) {
    if (!stickOnly(n)) { if (n->away) n->away->usedMs = timerMillis(); return nullptr; }
    Buffer b;
    b.limit = n->data.limit;
    const char* why = stickRead(n, b);
    if (!why && stickOnly(n)) { n->data.release(); n->data = b; n->away->loaded = true; n->away->usedMs = timerMillis(); return nullptr; }
    b.release();                        // it did not work, or somebody else was faster
    return why;
}

// ---------------------------------------------------------------------------
// Writing
// ---------------------------------------------------------------------------
static const char* const E_FULL = "The stick is full";
static const char* writeFile(Mount& m, Node* n) {
    Away* a = tie(m, n);
    if (!a) return "Not enough memory";
    const uint64_t size = n->data.len;
    if (!m.ex && size > 0xFFFFFFFFull) return "Files on this kind of stick end at 4 GB";
    Chain fresh = {0, 0};
    a->loaded = true;
    a->dirty = false;                   // set again if somebody changes it meanwhile
    if (size && !take(m, static_cast<uint32_t>((size + clusterBytes(m) - 1) / clusterBytes(m)), fresh)) { a->dirty = true; return E_FULL; }
    static uint8_t last[512];
    const bool ok = !size || overChain(m, fresh, size, [&](uint64_t s, uint64_t from, uint32_t many) {
        // While the stick works, the contents may move in memory: a piece at a time.
        if (n->data.len < from + many * 512ull) { // the end, filled up with zeros
            const size_t have = n->data.len > from ? n->data.len - static_cast<size_t>(from) : 0;
            const uint32_t full = static_cast<uint32_t>(have / 512);
            if (full && !put(m, s, n->data.data + from, full)) return false;
            for (uint32_t i = full; i < many; i++) {
                const size_t at = static_cast<size_t>(from) + i * 512u, k = n->data.len > at ? (n->data.len - at < 512 ? n->data.len - at : 512) : 0;
                memset(last, 0, 512);
                if (k) memcpy(last, n->data.data + at, k);
                if (!put(m, s + i, last, 1)) return false;
            }
            return true;
        }
        return put(m, s, n->data.data + from, many);
    });
    if (!ok) { release(m, fresh); a->dirty = true; return E_STICK; }
    if (a->data.first) { // the old contents can go once the entry shows the new ones
        Gone* g = static_cast<Gone*>(kmallocAny(sizeof(Gone)));
        if (g) { *g = {nullptr, 0, 0, a->data, m.gone}; m.gone = g; }
    }
    a->data = fresh; a->size = size; a->stale = true; a->usedMs = timerMillis();
    return nullptr;
}
static const char* newFolder(Mount& m, Node* n) {
    Away* a = tie(m, n);
    static uint8_t zero[4096];
    Chain c;
    if (!a) return "Not enough memory";
    if (!take(m, 1, c)) return E_FULL;
    memset(zero, 0, sizeof(zero));
    if (!m.ex) { // begins with itself and the one above
        const uint32_t t = toStamp(n->mtime);
        for (int i = 0; i < 2; i++) {
            uint8_t* e = zero + i * 32;
            const uint32_t to = i ? above(m, n->parent) : c.first;
            memset(e, ' ', 11);
            e[0] = '.'; if (i) e[1] = '.';
            e[11] = 16; p32(e + 14, t); p32(e + 22, t);
            p16(e + 20, m.bits == 32 ? to >> 16 : 0); p16(e + 26, to);
        }
    }
    for (uint32_t i = 0; i < m.perCluster; i += 8, memset(zero, 0, sizeof(zero))) if (!put(m, sectorOf(m, c.first) + i, zero, m.perCluster - i < 8 ? m.perCluster - i : 8)) { release(m, c); return E_STICK; }
    a->data = c; a->up = above(m, n->parent); a->size = m.ex ? clusterBytes(m) : 0; a->stale = true; a->loaded = true;
    return nullptr;
}
static void shortEntry(const Mount& m, const Away& a, const Node* n, uint8_t* e) { // all but the name
    const uint32_t t = toStamp(n->mtime);
    e[11] = a.attributes;
    p16(e + 18, t >> 16);
    p32(e + 22, t);
    p16(e + 20, m.bits == 32 ? a.data.first >> 16 : 0);
    p16(e + 26, a.data.first);
    p32(e + 28, n->dir ? 0 : static_cast<uint32_t>(a.size));
}
static void sealSet(uint8_t* p, uint32_t slots) { // the checksum of exFAT
    uint16_t s = 0;
    for (uint32_t i = 0; i < slots * 32; i++) if (i != 2 && i != 3) s = static_cast<uint16_t>((s & 1 ? 0x8000 : 0) + (s >> 1) + p[i]);
    p16(p + 2, s);
}
static void streamEntry(const Mount& m, const Away& a, const Node* n, uint8_t* p) {
    static_cast<void>(m);
    const uint32_t t = toStamp(n->mtime);
    p[4] = a.attributes;
    p32(p + 12, t); p32(p + 16, t);
    p[21] = 0; p[23] = p[24] = 0;       // no finer time, and local time without a zone
    uint8_t* s = p + 32;
    s[1] = static_cast<uint8_t>(a.data.first ? (a.data.run ? 3 : 1) : 1);
    p64(s + 8, a.size); p32(s + 20, a.data.first); p64(s + 24, a.size);
}
static bool shortTaken(const uint8_t* dir, uint32_t slots, const uint8_t* name) {
    for (uint32_t i = 0; i < slots && dir[i * 32]; i++) if (dir[i * 32] != 0xE5 && (dir[i * 32 + 11] & 0x3F) != 0x0F && !memcmp(dir + i * 32, name, 11)) return true;
    return false;
}
static void shortName(const uint8_t* dir, uint32_t slots, const char* name, uint8_t* out) {
    char base[7], end[4];
    int b = 0, x = 0;
    const char* dot = nullptr;
    for (const char* p = name; *p; p++) if (*p == '.' && p != name) dot = p;
    auto fit = [](char c) { return (c >= 'a' && c <= 'z') ? static_cast<char>(c - 32) : (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' ? c : '\0'; };
    for (const char* p = name; *p && p != dot && b < 6; p++) if (const char c = fit(*p)) base[b++] = c;
    if (dot) for (const char* p = dot + 1; *p && x < 3; p++) if (const char c = fit(*p)) end[x++] = c;
    if (!b) base[b++] = 'F';
    for (uint32_t k = 1; k < 1000000; k++) {
        char tail[9];
        formatText(tail, sizeof(tail), "~%u", k);
        const int l = static_cast<int>(strlen(tail)), keep = b < 8 - l ? b : 8 - l;
        memset(out, ' ', 11);
        memcpy(out, base, static_cast<size_t>(keep));
        memcpy(out + keep, tail, static_cast<size_t>(l));
        memcpy(out + 8, end, static_cast<size_t>(x));
        if (!shortTaken(dir, slots, out)) return;
    }
}
// Puts an entry into the list; it may get longer.
static const char* addEntry(Mount& m, Node* dir, Listing& l, Node* n) {
    static uint16_t w[260];
    const int letters = toUtf16(n->name, w);
    if (letters < 0) return "A name has signs that are not possible on a stick, such as : ? * or a point at the end";
    for (const Node* c = dir->child; c; c = c->next) if (c != n && c->away && c->away->in == dir && sameNoCase(c->name, n->name)) return "Two names differ only in capital letters, which a stick cannot keep apart";
    const uint32_t k = static_cast<uint32_t>(letters), per = m.ex ? 15 : 13, need = (k + per - 1) / per + (m.ex ? 2 : 1);
    const bool fixed = dir == m.node && m.rootSectors;
    uint32_t slots = l.bytes / 32, at = 0, run = 0, i = 0;
    bool end = false;                   // behind the end mark all is free
    for (; i < slots && run < need; i++) {
        const uint8_t first = l.data[i * 32];
        if (!first) end = true;
        const bool free = end || (m.ex ? !(first & 0x80) : first == 0xE5);
        if (free) { if (!run++) at = i; } else run = 0;
    }
    if (run < need) {
        if (fixed) return "The top folder of the stick is full; use a folder in it";
        const uint32_t more = (((need - run) * 32) + clusterBytes(m) - 1) / clusterBytes(m), was = l.bytes / clusterBytes(m);
        if (l.bytes + more * clusterBytes(m) > 32u << 20) return "The folder is too large";
        Chain add;
        if (!take(m, more, add)) return E_FULL;
        if (l.at.run) { for (uint32_t c = 0; c < l.at.run; c++) setNext(m, l.at.first + c, c + 1 < l.at.run ? l.at.first + c + 1 : LAST); l.at.run = 0; } // becomes a chain
        uint32_t last = l.at.first;
        for (uint32_t c = 1; c < was; c++) last = m.next[last];
        setNext(m, last, add.first);
        const uint32_t bytes = l.bytes + more * clusterBytes(m);
        uint8_t* p = static_cast<uint8_t*>(kmallocAny(bytes * 2));
        if (!p) { setNext(m, last, LAST); release(m, add); return "Not enough memory"; }
        memset(p, 0, bytes * 2);
        memcpy(p, l.data, l.bytes);
        memcpy(p + bytes, l.was, l.bytes);
        memset(p + bytes + l.bytes, 0xAA, bytes - l.bytes); // what is there now is not known: all of it gets written
        kfree(l.data);
        if (!run) at = slots;
        l.data = p; l.was = p + bytes; l.bytes = bytes;
        if (Away* d = dir->away) { d->data = l.at; if (m.ex && dir != m.node) { d->size = bytes; d->stale = true; } if (dir == m.node) m.root = l.at; }
        slots = bytes / 32;
    }
    Away* a = n->away;
    a->attributes = static_cast<uint8_t>(n->dir ? (a->attributes | 16) : (a->attributes | 32) & ~16);
    uint8_t* p = l.data + at * 32;
    uint8_t name[11];
    if (!m.ex) shortName(l.data, slots, n->name, name);
    memset(p, 0, need * 32);
    if (m.ex) {
        p[0] = 0x85; p[1] = static_cast<uint8_t>(need - 1);
        p32(p + 8, toStamp(n->mtime));
        uint8_t* s = p + 32;
        s[0] = 0xC0; s[3] = static_cast<uint8_t>(k);
        uint16_t hash = 0;
        for (uint32_t c = 0; c < k; c++) { const uint16_t u = capital(m, w[c]); for (int b = 0; b < 2; b++) hash = static_cast<uint16_t>((hash & 1 ? 0x8000 : 0) + (hash >> 1) + (u >> 8 * b & 255)); }
        p16(s + 4, hash);
        for (uint32_t c = 0; c < k; c++) { uint8_t* q = p + 64 + c / 15 * 32; q[0] = 0xC1; p16(q + 2 + c % 15 * 2, w[c]); }
        streamEntry(m, *a, n, p);
        sealSet(p, need);
    } else {
        uint8_t* s = p + (need - 1) * 32;
        memcpy(s, name, 11);
        const uint8_t sum = shortSum(s);
        for (uint32_t q = 1; q < need; q++) {
            uint8_t* e = p + (need - 1 - q) * 32;
            e[0] = static_cast<uint8_t>(q | (q == need - 1 ? 0x40 : 0)); e[11] = 0x0F; e[13] = sum;
            for (uint32_t c = 0; c < 13; c++) { const uint32_t x = (q - 1) * 13 + c; p16(e + LONG_AT[c], x < k ? w[x] : x == k ? 0 : 0xFFFF); }
        }
        p32(s + 14, toStamp(n->mtime));
        shortEntry(m, *a, n, s);
    }
    a->slot = at; a->slots = static_cast<uint16_t>(need); a->in = dir; a->time = n->mtime; a->sum = sumOf(n->name); a->stale = false;
    return nullptr;
}
// While the stick works, other tasks go on. A list may have changed then; what is missed comes with the next saving.
static bool still(const Node* dir, const Node* c, uint32_t& seen) {
    if (g_fs.changes == seen) return true;
    seen = g_fs.changes;
    for (const Node* k = dir->child; k; k = k->next) if (k == c) return true;
    return false;
}
static bool wanted(const Node* n) { return !n->link && (!n->special || n->dir); } // what a stick can hold
static const char* contents(Mount& m, Node* dir, bool& work) { // first the contents, before anything points at them
    const char* why = nullptr;
    uint32_t seen = g_fs.changes;
    for (Node* c = dir->child; c; c = still(dir, c, seen) ? c->next : nullptr) {
        if (!wanted(c)) { why = "Links stay in memory: a stick cannot hold them"; continue; }
        Away* a = c->away;
        const char* e = nullptr;
        if (c->dir ? !a : !a || a->dirty) {
            if (!c->dir && c->opens && !g_hurry && a && a->in) continue; // a program is still at it
            if (!mark(m, true)) return E_STICK;
            work = true;
            e = c->dir ? newFolder(m, c) : writeFile(m, c);
        } else if (a->stale || a->in != dir || a->time != c->mtime || a->sum != sumOf(c->name) || (c->dir && a->up != above(m, dir))) work = true;
        if (e == E_STICK) return e;
        if (e) why = e;
        if (c->dir && c->away && still(dir, c, seen)) { e = contents(m, c, work); if (e == E_STICK) return e; if (e) why = e; }
    }
    return why;
}
static const char* folders(Mount& m, Node* dir) { // the deepest first
    const char* why = nullptr;
    bool any = false;
    uint32_t seen = g_fs.changes;
    for (Node* c = dir->child; c; c = still(dir, c, seen) ? c->next : nullptr) if (c->dir && c->away && !c->special) { const char* e = folders(m, c); if (e == E_STICK) return e; if (e) why = e; }
    for (Node* c = dir->child; c && !any; c = c->next) if (const Away* a = c->away) any = a->stale || a->in != dir || a->time != c->mtime || a->sum != sumOf(c->name);
    if (!any) return why;
    if (!mark(m, true)) return E_STICK;
    Listing l;
    if (const char* e = readList(m, dir->away->data, dir == m.node, l)) return e;
    for (Node* c = dir->child; c; c = c->next) {
        Away* a = c->away;
        if (!a || (c->dir && !inside(m, a->data.first))) continue;
        if (a->in == dir && a->sum != sumOf(c->name)) bury(a, false); // a new name is a new entry
        if (a->in != dir) { if (const char* e = addEntry(m, dir, l, c)) why = e; continue; }
        if (!a->stale && a->time == c->mtime) continue;
        uint8_t* p = l.data + a->slot * 32;
        if ((a->slot + a->slots) * 32 > l.bytes || (m.ex ? p[0] != 0x85 : p[0] == 0xE5 || !p[0])) { drop(l); return E_BROKEN; }
        if (m.ex) { streamEntry(m, *a, c, p); sealSet(p, a->slots); } else shortEntry(m, *a, c, p + (a->slots - 1u) * 32);
        a->stale = false;
        a->time = c->mtime;
    }
    // If the folder has become longer: first what is in the new part, then the table that leads there.
    const bool ok = (l.bytes == l.old || (dirMove(m, l, dir == m.node, true, l.old) && m.d.flush(m.d) && writeTable(m) && m.d.flush(m.d))) && dirMove(m, l, dir == m.node, true);
    drop(l);
    return ok ? why : E_STICK;
}
static void upLink(Mount& m, Node* dir) { // folders that were moved: another one is above them now
    uint32_t seen = g_fs.changes;
    for (Node* c = dir->child; c; c = still(dir, c, seen) ? c->next : nullptr) if (c->dir && c->away && !c->special) {
        if (c->away->up != above(m, dir) && inside(m, c->away->data.first)) {
            Listing l;
            if (!readList(m, c->away->data, false, l)) {
                const uint32_t up = above(m, dir);
                if (l.data[32] == '.' && l.data[33] == '.') { p16(l.data + 52, m.bits == 32 ? up >> 16 : 0); p16(l.data + 58, up); dirMove(m, l, false, true); }
                c->away->up = up;
                drop(l);
            }
        }
        upLink(m, c);
    }
}
static const char* bye(Mount& m) { // entries and clusters nobody needs any more
    bool cut = false;
    Gone* mine = m.gone;                // what comes now has to wait for the next time
    m.gone = nullptr;
    auto back = [&](const char* e) { Gone** end = &mine; while (*end) end = &(*end)->next; *end = m.gone; m.gone = mine; return e; };
    for (Gone* g = mine; g; g = g->next) if (g->in && g->in->away) {
        Listing l;
        Node* dir = g->in;
        if (const char* e = readList(m, dir->away->data, dir == m.node, l)) return back(e);
        for (Gone* k = g; k; k = k->next) if (k->in == dir) {
            if ((k->slot + k->slots) * 32 <= l.bytes) for (uint32_t i = 0; i < k->slots; i++) { uint8_t& b = l.data[(k->slot + i) * 32]; b = m.ex ? b & 0x7F : 0xE5; }
            k->in = nullptr;
            cut = true;
        }
        const bool ok = dirMove(m, l, dir == m.node, true);
        drop(l);
        if (!ok) return back(E_STICK);
    }
    if (cut && !m.d.flush(m.d)) return back(E_STICK);
    while (Gone* g = mine) { mine = g->next; release(m, g->data); kfree(g); }
    return writeTable(m) ? nullptr : E_STICK;
}
static const char* save(Mount& m) {
    if (!m.on) return nullptr;
    FsWalk hold;
    Locked lock(g_drivesBusy);
    if (!lock.ok) return "Interrupted";
    if (!here(m)) return E_STICK;
    bool work = m.gone != nullptr;
    const char* why = contents(m, m.node, work);
    if (!work) return why;
    if (why == E_STICK || !mark(m, true) || !writeTable(m) || !m.d.flush(m.d)) return E_STICK;
    upLink(m, m.node);
    const char* e = folders(m, m.node);
    if (e == E_STICK || e == E_BROKEN) return e;
    if (e) why = e;
    if (!m.d.flush(m.d)) return E_STICK;
    if (const char* x = bye(m)) return x;
    return mark(m, false) && m.d.flush(m.d) ? why : E_STICK;
}
static bool unsaved(const Mount& m, const Node* dir) {
    if (m.gone) return true;
    for (const Node* c = dir->child; c; c = c->next) {
        const Away* a = c->away;
        if (wanted(c) && (!a || a->dirty || a->stale || a->in != dir || a->time != c->mtime || (c->dir && a->up != above(m, dir)))) return true;
        if (c->dir && unsaved(m, c)) return true;
    }
    return false;
}
static void tidy(Node* dir) { // contents that nobody has used for a while
    for (Node* c = dir->child; c; c = c->next) {
        Away* a = c->away;
        if (c->dir) tidy(c);
        else if (a && a->loaded && !a->dirty && !a->stale && a->in == dir && !c->opens && timerMillis() - a->usedMs > 30000) { c->data.release(); a->loaded = false; }
    }
}

// ---------------------------------------------------------------------------
// The task
// ---------------------------------------------------------------------------
static Node* g_leftover[4];             // of sticks that are gone, while somebody is still in there
static void unplug(Mount& m) {
    Node* n = m.node;
    cutLoose(n);
    forget(m);
    g_stickTurn++;
    if (g_fs.uproot(n)) return;
    for (Node*& l : g_leftover) if (!l) { l = n; return; }
}
static void stickTask(void*) {
    g_cred = {0, 0, true};
    uint32_t changes = g_fs.changes, since = 0, tidied = 0;
    bool waiting = false;
    for (;; rest(250)) {
        for (int u = 0; u < PLUG_UNITS; u++) {
            const uint32_t now = plugNumber(u);
            if (now == g_seen[u]) continue;
            for (Mount& m : g_mounts) if (m.on && m.d.unit == u) {
                Locked lock(g_drivesBusy);
                char t[128];
                formatText(t, sizeof(t), unsaved(m, m.node) ? "%s was pulled out too early: the last changes are lost" : "%s is gone", m.name);
                unplug(m);
                deskSay(t);
            }
            g_seen[u] = now;
            if (now) { plugged(u, now); changes = g_fs.changes; }
        }
        for (Node*& l : g_leftover) if (l && g_fs.uproot(l)) l = nullptr;
        if (g_fs.changes != changes) { changes = g_fs.changes; if (!waiting) tidied = timerMillis(); since = timerMillis(); waiting = true; }
        if (waiting && (timerMillis() - since > 1000 || timerMillis() - tidied > 15000)) {
            waiting = false;
            for (Mount& m : g_mounts) if (m.on) {
                m.trouble = save(m);
                if (m.trouble && m.trouble != m.told) { char t[160]; formatText(t, sizeof(t), "%s: %s", m.name, m.trouble); deskSay(t); }
                m.told = m.trouble;
                if (m.trouble || unsaved(m, m.node)) { waiting = true; since = tidied = timerMillis() + 4000; } // again in a while
            }
        }
        static uint32_t cleaned = 0;
        if (timerMillis() - cleaned > 10000) { cleaned = timerMillis(); for (Mount& m : g_mounts) if (m.on) { Locked lock(g_drivesBusy); tidy(m.node); } }
    }
}
void stickStart() { taskStart(stickTask, nullptr, "sticks", 256u << 10); }
int stickCount() { int n = 0; for (const Mount& m : g_mounts) n += m.on && m.node; return n; }
static Mount* byNumber(int i) { for (Mount& m : g_mounts) if (m.on && m.node && !i--) return &m; return nullptr; }
const char* stickName(int i) { const Mount* m = byNumber(i); return m ? m->name : nullptr; }
bool stickFacts(int i, StickFacts& f) {
    const Mount* m = byNumber(i);
    if (!m) return false;
    copyText(f.name, sizeof(f.name), m->name);
    formatText(f.path, sizeof(f.path), "/media/%s", m->name);
    copyText(f.kind, sizeof(f.kind), m->ex ? "exFAT" : m->bits == 12 ? "FAT12" : m->bits == 16 ? "FAT16" : "FAT32");
    f.size = static_cast<uint64_t>(m->clusters) * clusterBytes(*m);
    f.free = static_cast<uint64_t>(m->free) * clusterBytes(*m);
    f.unsaved = unsaved(*m, m->node);
    f.trouble = m->trouble;
    return true;
}
const char* stickEject(const char* name) {
    for (Mount& m : g_mounts) if (m.on && m.node && !strcmp(m.name, name)) {
        g_hurry = true;
        const char* why = save(m);
        g_hurry = false;
        if (why) return why;
        Locked lock(g_drivesBusy);
        if (!lock.ok) return "Interrupted";
        if (unsaved(m, m.node)) return "Something on it was just changed; try again";
        unplug(m);
        return nullptr;
    }
    return "There is no such stick";
}
void stickRelease(int unit) { for (Mount& m : g_mounts) if (m.on && m.d.unit == unit) unplug(m); }
void stickSaveAll() { g_hurry = true; for (Mount& m : g_mounts) if (m.on && m.node) save(m); g_hurry = false; }

int cmdStick(int argc, char** argv) {
    if (argc == 3 && !strcmp(argv[1], "eject")) {
        const char* name = argv[2];
        if (startsWith(name, "/media/")) name += 7;
        if (const char* why = stickEject(name)) { err("stick: %s\n", why); return 1; }
        out("You can pull it out now.\n");
        return 0;
    }
    if (argc != 1) return usageError("stick");
    StickFacts f;
    for (int i = 0; stickFacts(i, f); i++) {
        char a[16], b[16];
        humanSize(a, sizeof(a), f.free); humanSize(b, sizeof(b), f.size);
        out("%-30s %-6s %s of %s free%s\n", f.path, f.kind, a, b, f.unsaved ? ", still writing" : "");
        if (f.trouble) out("  %s\n", f.trouble);
    }
    if (!stickCount()) out("No stick with files is plugged in.\n");
    return 0;
}
