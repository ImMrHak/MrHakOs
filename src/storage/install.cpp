#include <crypto.hpp>
#include <ed25519.hpp>
#include <heap.hpp>
#include <install.hpp>
#include <interrupts.hpp>
#include <kernel.hpp>
#include <nettools.hpp>
#include <page.hpp>
#include <serial.hpp>
#include <shell.hpp>
#include <string.hpp>
#include <task.hpp>
#include <text.hpp>
#include <users.hpp>
#include <web.hpp>
#include <stick.hpp>

// How the system lies on a disk, the same on sticks and hard disks (scripts/build/make_usb.py):
// boot sector, GRUB for old firmware, and one FAT partition with the kernels and the UEFI
// loader. There is room for two such partitions and two such GRUBs. A new version goes to the
// one that is not in use and is read back; then one sector is written, the table, and from that
// moment the new one counts. Whenever the power fails, one whole system is there.
//
//   sector  0          boot sector, with the table of an old-style disk
//           1, 2-33    GPT and its entries       \ on disks set up from a computer
//           34-65      the entries of the other   / that started with UEFI
//           64/66, 1056  GRUB, first and second place (the sticks have the first at 1)
//           2048, 2048 + SLOT   the partition, first and second place
//           KEEP_AT    the encrypted storage, if the user wants one (keep.cpp)
static const uint32_t SLOT = 196608, FIRST = 2048, SECOND = FIRST + SLOT, CORE_MOST = 960;
static const uint32_t CORE_A = 66, CORE_B = 1056, NEEDED = SECOND + SLOT + 64;
static_assert(KEEP_AT >= NEEDED, "the storage lies behind the system");
static const char WHERE[] = "https://github.com/ImMrHak/MrHakOs/releases/latest/download/";
// Updates are signed with a key that only the author has; this is its public half.
static const uint8_t UPDATE_KEY[32] = {
    0xee, 0x9c, 0x62, 0xf2, 0xbc, 0xe3, 0xf7, 0xb6, 0xa6, 0x80, 0x52, 0x79,
    0x66, 0xd0, 0x62, 0x68, 0x33, 0x53, 0xe8, 0x22, 0x7f, 0x88, 0x1e, 0x66,
    0x08, 0x9c, 0xc4, 0x0d, 0x83, 0x95, 0x6c, 0x86
};

InstallNews g_install = {IN_REST, 0, ""};
bool g_bootedUefi = false, g_bootedDisk = false, g_secureBoot = false;

struct System { // a whole one in memory
    uint8_t boot[512];
    uint8_t* core; uint32_t coreN;      // sectors
    uint8_t* part; uint32_t partN;      // the used beginning of the partition
    uint32_t version;                   // 14.0 is 1400
    Buffer raw;                         // what they point into
};
struct Found { bool there, gpt; uint32_t start, core, version; };

static uint32_t le32(const uint8_t* p) { return p[0] | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 | static_cast<uint32_t>(p[3]) << 24; }
static uint64_t le64(const uint8_t* p) { return le32(p) | static_cast<uint64_t>(le32(p + 4)) << 32; }
static void put32(uint8_t* p, uint32_t v) { for (int i = 0; i < 4; i++) p[i] = static_cast<uint8_t>(v >> 8 * i); }
static void put64(uint8_t* p, uint64_t v) { put32(p, static_cast<uint32_t>(v)); put32(p + 4, static_cast<uint32_t>(v >> 32)); }
static uint32_t crc32(const uint8_t* d, uint32_t n) {
    uint32_t c = 0xFFFFFFFF;
    for (uint32_t i = 0; i < n; i++) { c ^= d[i]; for (int b = 0; b < 8; b++) c = c >> 1 ^ (0xEDB88320 & (0u - (c & 1))); }
    return ~c;
}
static uint32_t ownVersion() { uint32_t a = 0, b = 0; const char* p = MRHAKOS_VERSION; while (*p >= '0' && *p <= '9') a = a * 10 + static_cast<uint32_t>(*p++ - '0'); if (*p == '.') p++; while (*p >= '0' && *p <= '9') b = b * 10 + static_cast<uint32_t>(*p++ - '0'); return a * 100 + b; }
static void versionText(char* to, size_t cap, uint32_t v) { formatText(to, cap, "%u.%u", v / 100, v % 100); }
static void tellPart(int part, const char* text) { g_install.part = part; if (text) copyText(g_install.text, sizeof(g_install.text), text); }

// ---------------------------------------------------------------------------
// Finding and reading one
// ---------------------------------------------------------------------------
static const uint8_t ESP[16] = {0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11, 0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B}; // "EFI system partition"
static bool ourFat(const uint8_t* s, uint32_t* version) { // the first sector of the partition; the version is its serial number
    if (s[510] != 0x55 || s[511] != 0xAA || memcmp(s + 71, "MRHAKOS    ", 11) || memcmp(s + 82, "FAT32", 5) || s[11] || s[12] != 2 || !s[13] || s[16] != 2) return false;
    const uint32_t id = le32(s + 67);
    *version = id >> 16 == 0x4D48 ? id & 0xFFFF : 0;
    return true;
}
static bool gptGood(const uint8_t* h) {
    uint8_t c[92];
    if (memcmp(h, "EFI PART", 8) || le32(h + 12) != 92 || le32(h + 80) != 128 || le32(h + 84) != 128) return false;
    memcpy(c, h, 92); put32(c + 16, 0);
    return crc32(c, 92) == le32(h + 16);
}
static Found findSystem(Drive& d) {
    Found f = {};
    static uint8_t s[512], h[512], e[512];
    if (d.sectorSize != 512 || d.sectors < FIRST + SLOT || !driveRead(d, 0, s, 1) || s[510] != 0x55 || s[511] != 0xAA) return f;
    f.core = static_cast<uint32_t>(le64(s + 0x5C));
    if (s[450] == 0xEE) {
        f.gpt = true;
        if (!driveRead(d, 1, h, 1) || !gptGood(h) || !driveRead(d, le64(h + 72), e, 1) || memcmp(e, ESP, 16)) return f;
        f.start = static_cast<uint32_t>(le64(e + 32));
    } else if (s[450] == 0x0C || s[450] == 0xEF) f.start = le32(s + 454);
    f.there = (f.start == FIRST || f.start == SECOND) && driveRead(d, f.start, h, 1) && ourFat(h, &f.version);
    return f;
}
static void drop(System& s) { s.raw.release(); memset(static_cast<void*>(&s), 0, sizeof(s)); s.raw = Buffer(); }
static bool checkSystem(System& s, char* why, size_t cap) { // whether its parts fit where they shall go
    uint32_t v = 0;
    const bool good = s.partN >= 64 && s.partN <= SLOT && ourFat(s.part, &v) && le32(s.part + 32) <= SLOT && s.coreN > 2 && s.coreN <= CORE_MOST && s.boot[510] == 0x55 && s.boot[511] == 0xAA && le64(s.boot + 0x5C);
    if (!good) copyText(why, cap, "The copy of the system is not complete");
    s.version = v;
    return good;
}
static bool readSystem(Drive& d, const Found& f, System& s, char* why, size_t cap) { // from the stick
    copyText(why, cap, "The stick could not be read");
    uint8_t b[512];
    if (!driveRead(d, 0, s.boot, 1) || !driveRead(d, f.start, b, 1)) return false;
    const uint32_t reserved = b[14] | b[15] << 8, fat = le32(b + 36), each = b[13], total = le32(b + 32), data = reserved + 2 * fat;
    if (!fat || fat > 4096 || total > SLOT || data >= total) return false;
    uint32_t* table = static_cast<uint32_t*>(kmallocAny(fat * 512));
    if (!table) { copyText(why, cap, "Not enough memory"); return false; }
    uint32_t last = 2;
    bool ok = driveRead(d, f.start + reserved, table, fat);
    for (uint32_t i = 2; ok && i < fat * 128 && data + (i - 1) * each <= total; i++) if (table[i] & 0x0FFFFFFF) last = i;
    kfree(table);
    s.partN = data + (last - 1) * each;
    const uint32_t first = le32(s.boot + 0x5C), space = CORE_MOST; // GRUB says itself how long it is
    uint8_t c[512];
    ok = ok && first && first < FIRST && driveRead(d, first, c, 1);
    s.coreN = ok ? 1u + c[508] + (c[509] << 8) : 0;
    if (!ok || s.coreN > space || s.partN > total) return false;
    const size_t whole = (static_cast<size_t>(s.coreN) + s.partN) * 512;
    s.raw.data = static_cast<char*>(kmallocAny(whole));
    if (!s.raw.data) { copyText(why, cap, "Not enough memory"); return false; }
    s.raw.len = s.raw.cap = whole;
    s.core = reinterpret_cast<uint8_t*>(s.raw.data); s.part = s.core + s.coreN * 512;
    if (!driveRead(d, first, s.core, s.coreN)) return false;
    for (uint32_t at = 0; at < s.partN; at += 2048) {
        const uint32_t n = s.partN - at < 2048 ? s.partN - at : 2048;
        if (!driveRead(d, f.start + at, s.part + at * 512, n)) return false;
        tellPart(static_cast<int>(400ll * at / s.partN), nullptr);
    }
    return checkSystem(s, why, cap);
}

// ---------------------------------------------------------------------------
// From the network: a header that is signed, then the rest, whose hash is in the header
// ---------------------------------------------------------------------------
struct Header { char magic[8]; uint32_t format, version, coreN, partN, packed, zero; uint8_t hash[32]; uint8_t rest[128]; uint8_t signature[64]; };
static_assert(sizeof(Header) == 256, "header of an update");
static bool headerGood(const Header& h) {
    return !memcmp(h.magic, "MRHAKSYS", 8) && h.format == 1 && h.coreN > 2 && h.coreN <= CORE_MOST && h.partN >= 64 && h.partN <= SLOT && h.packed < 120u << 20 &&
           ed25519_verify(UPDATE_KEY, reinterpret_cast<const uint8_t*>(&h), 192, h.signature);
}
static void arrives(uint32_t got, uint32_t total) { if (total) tellPart(static_cast<int>(400ll * got / total), nullptr); }
static bool get(const char* name, uint32_t most, WebResult& r, char* why, size_t cap) {
    char url[200];
    formatText(url, sizeof(url), "%s%s", WHERE, name);
    WebRequest q;
    q.url = url; q.maxBytes = most; q.follow = true; q.ignoreRevocation = true; q.timeoutMs = 60000;
    if (most > 4096) q.progress = arrives;
    if (!webFetch(q, &r)) { formatText(why, cap, "The update server did not answer: %s", r.error); return false; }
    if (r.status == 404) { copyText(why, cap, "No update has been published yet"); return false; }
    if (r.status != 200) { formatText(why, cap, "The update server answered with %d", r.status); return false; }
    return true;
}
static WebResult* newResult() { WebResult* r = static_cast<WebResult*>(kmallocAny(sizeof(WebResult))); if (r) *r = WebResult(); return r; }
static bool getHeader(Header& h, char* why, size_t cap) {
    WebResult* r = newResult();
    if (!r) { copyText(why, cap, "Not enough memory"); return false; }
    bool ok = get("mrhakos.sig", 4096, *r, why, cap);
    if (ok) {
        if (r->body.len == sizeof(h)) memcpy(static_cast<void*>(&h), r->body.data, sizeof(h));
        ok = r->body.len == sizeof(h) && headerGood(h);
        if (!ok) copyText(why, cap, "The update is not signed by the author of MrHakOS. Nothing was changed");
    }
    r->release();
    kfree(r);
    return ok;
}
static bool getSystem(const Header& h, System& s, char* why, size_t cap) {
    WebResult* r = newResult();
    if (!r) { copyText(why, cap, "Not enough memory"); return false; }
    bool ok = get("mrhakos.sys", 128u << 20, *r, why, cap);
    if (ok) {
        uint8_t hash[32];
        sha256(reinterpret_cast<const uint8_t*>(r->body.data), static_cast<uint32_t>(r->body.len), hash);
        const size_t whole = (1 + static_cast<size_t>(h.coreN) + h.partN) * 512;
        s.raw.limit = 200u << 20;
        copyText(why, cap, "The update arrived damaged. Nothing was changed");
        ok = r->body.len == h.packed && !memcmp(hash, h.hash, 32) && gunzip(reinterpret_cast<const uint8_t*>(r->body.data), r->body.len, s.raw, whole) && s.raw.len == whole;
        if (ok) {
            memcpy(s.boot, s.raw.data, 512);
            s.core = reinterpret_cast<uint8_t*>(s.raw.data) + 512; s.coreN = h.coreN;
            s.part = s.core + h.coreN * 512; s.partN = h.partN;
            ok = checkSystem(s, why, cap) && s.version == h.version;
        }
    }
    r->release();
    kfree(r);
    return ok;
}

// ---------------------------------------------------------------------------
// Writing
// ---------------------------------------------------------------------------
static bool put(Drive& d, uint64_t at, const uint8_t* from, uint32_t n, int part, int whole) { // write
    for (uint32_t i = 0; i < n; i += 2048) {
        if (!driveWrite(d, at + i, from + static_cast<size_t>(i) * 512, n - i < 2048 ? n - i : 2048)) return false;
        if (whole) tellPart(part + static_cast<int>(static_cast<int64_t>(whole) * i / n), nullptr);
    }
    return true;
}
static bool same(Drive& d, uint64_t at, const uint8_t* want, uint32_t n, int part, int whole) { // and read back
    uint8_t* b = static_cast<uint8_t*>(kmallocAny(65536));
    bool ok = b != nullptr;
    for (uint32_t i = 0; ok && i < n; i += 128) {
        const uint32_t m = n - i < 128 ? n - i : 128;
        ok = driveRead(d, at + i, b, m) && !memcmp(b, want + static_cast<size_t>(i) * 512, m * 512);
        if (whole) tellPart(part + static_cast<int>(static_cast<int64_t>(whole) * i / n), nullptr);
    }
    kfree(b);
    return ok;
}
static bool sure(Drive& d, uint64_t at, const uint8_t* b, uint32_t n) { return driveWrite(d, at, b, n) && d.flush(d) && same(d, at, b, n, 0, 0); }
static void gptHeader(uint8_t* h, uint64_t here, uint64_t other, uint64_t entries, uint64_t sectors, const uint8_t* id, uint32_t crc) {
    memset(h, 0, 512);
    memcpy(h, "EFI PART", 8);
    put32(h + 8, 0x10000); put32(h + 12, 92);
    put64(h + 24, here); put64(h + 32, other); put64(h + 40, FIRST); put64(h + 48, sectors - 34);
    memcpy(h + 56, id, 16);
    put64(h + 72, entries); put32(h + 80, 128); put32(h + 84, 128); put32(h + 88, crc);
    put32(h + 16, crc32(h, 92));
}
static void newId(uint8_t* id) { rng_bytes(id, 16); id[7] = static_cast<uint8_t>((id[7] & 15) | 64); id[8] = static_cast<uint8_t>((id[8] & 63) | 128); }

// t: 32 sectors of entries and room for one more. The second copy at the end comes last.
static bool saveGpt(Drive& d, uint8_t* t, uint64_t entries, const uint8_t* id) {
    uint8_t* h = t + 32 * 512;
    const uint32_t crc = crc32(t, 32 * 512);
    bool ok = sure(d, entries, t, 32);
    gptHeader(h, 1, d.sectors - 1, entries, d.sectors, id, crc);
    ok = ok && sure(d, 1, h, 1) && sure(d, d.sectors - 33, t, 32);
    gptHeader(h, d.sectors - 1, 1, d.sectors - 33, d.sectors, id, crc);
    return ok && sure(d, d.sectors - 1, h, 1);
}

// ---- Room for the encrypted storage, behind the two places for the system ----
static const uint8_t STORAGE[16] = {0x4D, 0x48, 0x4B, 0x45, 0x45, 0x50, 0x4D, 0x40, 0x9A, 0x51, 0x6B, 0x1D, 0x27, 0xC4, 0x83, 0x0E}; // a kind of partition no other system knows
bool installRoom(Drive& d, uint64_t* sectors, uint32_t* version) {
    const Found f = findSystem(d);
    if (!f.there || d.sectors < KEEP_AT + 65536) return false;
    uint64_t end = d.sectors - 34;
    static uint8_t s[512], e[32 * 512];
    if (!driveRead(d, 0, s, 1)) return false;
    auto taken = [&](uint64_t from, uint64_t to) { if (to >= KEEP_AT && from < end) end = from > KEEP_AT ? from : KEEP_AT; }; // from and to: first and last sector of another partition
    if (f.gpt) {
        if (!driveRead(d, 1, s, 1) || !gptGood(s) || !driveRead(d, le64(s + 72), e, 32)) return false;
        for (int i = 0; i < 128; i++) { const uint8_t* p = e + i * 128; if (le64(p) | le64(p + 8) && memcmp(p, STORAGE, 16)) taken(le64(p + 32), le64(p + 40)); }
    } else for (int i = 0; i < 4; i++) { const uint8_t* p = s + 446 + i * 16; if (p[4] && p[4] != 0xDA && le32(p + 12)) taken(le32(p + 8), static_cast<uint64_t>(le32(p + 8)) + le32(p + 12) - 1); }
    *version = f.version;
    *sectors = end - KEEP_AT;
    return end >= KEEP_AT + 65536;
}
// Tells other systems that this part of the disk is taken; 0 sectors: free again.
bool installClaim(Drive& d, uint64_t sectors) {
    const Found f = findSystem(d);
    if (!f.there) return false;
    uint8_t* t = static_cast<uint8_t*>(kmallocAny(33 * 512));
    if (!t) return false;
    uint8_t *h = t + 32 * 512, id[16];
    bool ok;
    if (f.gpt) {
        ok = driveRead(d, 1, h, 1) && gptGood(h) && driveRead(d, le64(h + 72), t, 32);
        const uint64_t entries = ok && le64(h + 72) == 2 ? 34 : 2;
        memcpy(id, h + 56, 16);
        int at = -1;
        for (int i = 127; ok && i > 0; i--) { const uint8_t* p = t + i * 128; if (!memcmp(p, STORAGE, 16) || (!(le64(p) | le64(p + 8)) && (at < 0 || memcmp(t + at * 128, STORAGE, 16)))) at = i; }
        ok = ok && at > 0;
        if (ok) {
            uint8_t* p = t + at * 128;
            memset(p, 0, 128);
            if (sectors) { memcpy(p, STORAGE, 16); newId(p + 16); put64(p + 32, KEEP_AT); put64(p + 40, KEEP_AT + sectors - 1); static const char NAME[] = "MrHakOS storage"; for (int i = 0; NAME[i]; i++) p[56 + 2 * i] = static_cast<uint8_t>(NAME[i]); }
            ok = saveGpt(d, t, entries, id);
        }
    } else {
        ok = driveRead(d, 0, h, 1);
        int at = -1;
        for (int i = 3; i > 0; i--) { const uint8_t* p = h + 446 + i * 16; if (p[4] == 0xDA || (!p[4] && (at < 0 || h[446 + at * 16 + 4] != 0xDA))) at = i; }
        ok = ok && at > 0;
        if (ok) {
            uint8_t* p = h + 446 + at * 16;
            memset(p, 0, 16);
            if (sectors) { const uint8_t kind[8] = {0, 0xFE, 0xFF, 0xFF, 0xDA, 0xFE, 0xFF, 0xFF}; memcpy(p, kind, 8); put32(p + 8, KEEP_AT); put32(p + 12, static_cast<uint32_t>(sectors)); }
            ok = sure(d, 0, h, 1);
        }
    }
    kfree(t);
    return ok;
}

// The loaders tell the kernel where it was started from: a word in grub.cfg and place.txt, always of the
// same length. The signed files do not hold it, so they stay as they are.
static void markPlace(System& s, bool stick) {
    static const char WORD[] = "mrhakos.from=";
    const uint32_t n = s.partN * 512 - 32;
    for (uint32_t i = 0; i < n; i++) {
        if (s.part[i] != 'm' || memcmp(s.part + i, WORD, 13)) continue;
        uint8_t* w = s.part + i + 13;
        if (!memcmp(w, "stick", 5) || !memcmp(w, "disk ", 5)) memcpy(w, stick ? "stick" : "disk ", 5);
    }
}

// old: what is there now. fresh: the disk is set up anew and all else on it is lost.
static bool writeSystem(Drive& d, System& s, const Found& old, bool fresh, char* why, size_t cap) {
    const bool gpt = fresh ? g_bootedUefi : old.gpt;
    const uint32_t start = !fresh && old.start == FIRST ? SECOND : FIRST, core = !fresh && old.core != CORE_B ? CORE_B : gpt ? CORE_A : 1;
    // The addresses inside: the boot sector knows where GRUB begins, that where it goes on, the partition where it lies.
    put64(s.boot + 0x5C, core);
    put64(s.core + 500, core + 1);
    put32(s.part + 28, start);
    const uint32_t spare = s.part[50] | s.part[51] << 8;
    if (spare && spare < 32) put32(s.part + spare * 512 + 28, start);
    markPlace(s, d.usb);
    formatText(why, cap, "%s could not be written", d.model);
    tellPart(400, "Writing the system");
    if (!put(d, core, s.core, s.coreN, 400, 0) || !put(d, start, s.part, s.partN, 400, 300) || !d.flush(d)) return false;
    tellPart(700, "Reading it back to be sure");
    if (!same(d, core, s.core, s.coreN, 700, 0) || !same(d, start, s.part, s.partN, 700, 280)) { formatText(why, cap, "%s did not keep what was written to it. It may be failing", d.model); return false; }
    tellPart(985, "Switching over");
    uint8_t* t = static_cast<uint8_t*>(kmallocAny(33 * 512));
    if (!t) { copyText(why, cap, "Not enough memory"); return false; }
    uint8_t *h = t + 32 * 512, id[16];
    bool ok = true;
    memset(s.boot + 440, 0, 70);
    if (fresh && d.sectors > KEEP_AT + 64) { memset(t, 0, 32 * 512); ok = sure(d, KEEP_AT, t, 32); } // the keys of an old storage
    if (gpt) {
        uint64_t entries = 2;
        memset(t, 0, 33 * 512);
        newId(id);
        if (!fresh) { ok = driveRead(d, 1, h, 1) && gptGood(h) && driveRead(d, le64(h + 72), t, 32); entries = le64(h + 72) == 2 ? 34 : 2; memcpy(id, h + 56, 16); }
        else { memcpy(t, ESP, 16); newId(t + 16); static const char NAME[] = "MrHakOS"; for (int i = 0; NAME[i]; i++) t[56 + 2 * i] = static_cast<uint8_t>(NAME[i]); }
        put64(t + 32, start); put64(t + 40, start + SLOT - 1);
        ok = ok && saveGpt(d, t, entries, id); // from here on it is the new one
        const uint8_t whole[8] = {0, 0, 2, 0, 0xEE, 0xFF, 0xFF, 0xFF};
        memcpy(s.boot + 446, whole, 8);
        put32(s.boot + 454, 1); put32(s.boot + 458, d.sectors - 1 > 0xFFFFFFFF ? 0xFFFFFFFF : static_cast<uint32_t>(d.sectors - 1));
    } else {
        if (fresh || !driveRead(d, 0, t, 1)) rng_bytes(s.boot + 440, 4); else { memcpy(s.boot + 440, t + 440, 4); memcpy(s.boot + 462, t + 462, 48); } // the other partitions stay
        const uint8_t whole[8] = {0x80, 0xFE, 0xFF, 0xFF, 0x0C, 0xFE, 0xFF, 0xFF};
        memcpy(s.boot + 446, whole, 8);
        put32(s.boot + 454, start); put32(s.boot + 458, SLOT);
        if (fresh) { memset(h, 0, 512); ok = sure(d, d.sectors - 1, h, 1); } // the second copy of an old GPT would only confuse
    }
    s.boot[510] = 0x55; s.boot[511] = 0xAA;
    ok = ok && sure(d, 0, s.boot, 1);
    kfree(t);
    if (ok) { const Found now = findSystem(d); ok = now.there && now.start == start && now.version == s.version; }
    return ok;
}

// ---------------------------------------------------------------------------
// The work as a whole
// ---------------------------------------------------------------------------
static bool mayHold(const Drive& d) { return d.sectorSize == 512 && d.sectors >= NEEDED; }
static const char HIDDEN[] = "The disks of this computer are managed by Intel RST or RAID. Set the storage mode to AHCI in its firmware setup";
int installDisks(DiskChoice* out_, int most, bool* hidden) {
    Locked l(g_drivesBusy);
    if (!l.ok) return 0;
    static Drive list[MAX_DRIVES];
    const int n = drivesFind(list, MAX_DRIVES, hidden);
    int k = 0;
    for (int i = 0; i < n && k < most; i++) {
        DiskChoice& c = out_[k++];
        memset(&c, 0, sizeof(c));
        copyText(c.name, sizeof(c.name), list[i].name); copyText(c.model, sizeof(c.model), list[i].model);
        const uint32_t mb = static_cast<uint32_t>(list[i].sectors / 1953); // thousands of thousands, as on the label
        if (mb >= 1000000) formatText(c.size, sizeof(c.size), "%u.%u TB", mb / 1000000, mb / 100000 % 10); else if (mb >= 1000) formatText(c.size, sizeof(c.size), "%u GB", mb / 1000); else formatText(c.size, sizeof(c.size), "%u MB", mb);
        c.can = mayHold(list[i]); c.usb = list[i].usb;
        const Found f = findSystem(list[i]);
        if (f.there) { char v[12]; versionText(v, sizeof(v), f.version); formatText(c.holds, sizeof(c.holds), f.version ? "MrHakOS %s" : "MrHakOS", v); }
    }
    drivesRest(list, n);
    return k;
}
static bool failed(const char* why) { copyText(g_install.text, sizeof(g_install.text), why); g_install.state = IN_FAILED; return false; }
static bool online() { return g_net && netReady("mrhak"); }

// Sets up `target` anew. The system comes from the stick, or from the network if none is found.
static bool install(const char* target) {
    Locked l(g_drivesBusy);
    if (!l.ok) return failed("Something else is using the disks");
    static Drive list[MAX_DRIVES];
    char why[160] = "";
    bool hidden = false;
    tellPart(0, "Looking for the disks");
    const int n = drivesFind(list, MAX_DRIVES, &hidden);
    Drive *to = nullptr, *from = nullptr;
    Found f = {};
    for (int i = 0; i < n; i++) if (!strcmp(list[i].name, target)) to = &list[i];
    for (int i = 0; i < n; i++) if (&list[i] != to) { const Found q = findSystem(list[i]); if (q.there && (!from || (list[i].usb && !from->usb) || (list[i].usb == from->usb && q.version == ownVersion() && f.version != ownVersion()))) { from = &list[i]; f = q; } }
    System* s = static_cast<System*>(kmallocAny(sizeof(System)));
    bool ok = false;
    if (!to) copyText(why, sizeof(why), "That disk is not there any more");
    else if (!mayHold(*to)) copyText(why, sizeof(why), "This disk cannot be used: it is too small or counts in large sectors");
    else if (!s) copyText(why, sizeof(why), "Not enough memory");
    else {
        memset(static_cast<void*>(s), 0, sizeof(*s)); s->raw = Buffer();
        if (from) { tellPart(0, "Reading the system from the stick"); ok = readSystem(*from, f, *s, why, sizeof(why)); }
        if (!ok) { // no stick, or it cannot be read by this system
            Header h;
            drop(*s);
            char first[160];
            copyText(first, sizeof(first), why);
            tellPart(0, "Getting the system from the network");
            ok = online() && getHeader(h, why, sizeof(why)) && getSystem(h, *s, why, sizeof(why));
            if (!ok && first[0]) copyText(why, sizeof(why), first);
            else if (!ok && !why[0]) copyText(why, sizeof(why), "The stick was not found, and there is no network to get the system from");
        }
        if (ok && to->usb) stickRelease(to->unit); // its files are not in Files any more
        if (ok) { why[0] = '\0'; ok = writeSystem(*to, *s, {}, true, why, sizeof(why)); }
        drop(*s);
    }
    kfree(s);
    drivesRest(list, n);
    if (!ok) return failed(why);
    tellPart(1000, "MrHakOS is installed. Take the stick out and restart.");
    g_install.state = IN_DONE;
    return true;
}
static char g_target[8];
static void installTask(void*) { install(g_target); }
bool installStart(const char* disk) {
    if (g_install.state == IN_WORKS) return false;
    copyText(g_target, sizeof(g_target), disk);
    g_install.state = IN_WORKS;
    tellPart(0, "Looking for the disks");
    if (!taskStart(installTask, nullptr, "installer", 256u << 10)) failed("Not enough memory");
    return true;
}

// ---- The command ----
static bool ask(const char* text, char* to, size_t cap) {
    size_t n = 0;
    out("%s", text);
    for (;;) {
        if (interruptRequested()) { out("\n"); return false; }
        if (!keyWaiting()) { cpuRelax(); continue; }
        const char k = getLastKey();
        if (k == '\n') { to[n] = '\0'; out("\n"); return true; }
        if (k == 27) { out("\n"); return false; }
        if (k == '\b') { if (n) { n--; out("\b \b"); } continue; }
        if (k >= ' ' && k < 0x7F && n + 1 < cap) { to[n++] = k; outBytes(&k, 1); }
    }
}
struct Job { bool (*run)(void*); void* with; bool good; };
static void jobTask(void* p) { Job& j = *static_cast<Job*>(p); j.good = j.run(j.with); if (g_install.state == IN_WORKS) g_install.state = j.good ? IN_DONE : IN_FAILED; }
static bool watch(bool (*run)(void*), void* with) { // do it in a task, and show how far it is. Ctrl+C does not stop it halfway.
    Job j = {run, with, false};
    g_install.state = IN_WORKS;
    tellPart(0, "Starting");
    Task* t = taskStart(jobTask, &j, "installer", 256u << 10);
    if (!t) { g_install.state = IN_REST; err("mrhak: not enough memory\n"); return false; }
    t->keep = true;
    char shown[160] = "";
    int last = -1;
    while (t->state != TASK_DONE) {
        if (strcmp(shown, g_install.text) || g_install.part / 10 != last) {
            if (shown[0] && strcmp(shown, g_install.text)) out("\n");
            copyText(shown, sizeof(shown), g_install.text);
            last = g_install.part / 10;
            if (g_install.state == IN_WORKS) out("\r%s... %d%%  ", shown, last);
        }
        clearInterruptRequest();
        cpuRelax();
    }
    taskReap(t);
    out("\n");
    if (g_install.state == IN_FAILED) err("mrhak: %s\n", g_install.text); else out("%s\n", g_install.text);
    const bool good = g_install.state == IN_DONE;
    g_install.state = IN_REST;
    return good;
}
static int showDisks() {
    static DiskChoice c[MAX_DRIVES];
    bool hidden = false;
    const int n = installDisks(c, MAX_DRIVES, &hidden);
    if (!n) out("No disk was found.\n");
    for (int i = 0; i < n; i++) out("%-7s %8s  %-28s %-14s%s\n", c[i].name, c[i].size, c[i].model, c[i].holds, c[i].can ? "" : "too small");
    if (hidden) out("%s.\n", HIDDEN);
    return n;
}
struct Update { char disk[8]; bool force; };
static bool update(void* p) {
    Update& u = *static_cast<Update*>(p);
    Locked l(g_drivesBusy);
    if (!l.ok) return failed("Something else is using the disks");
    static Drive list[MAX_DRIVES];
    char why[160] = "", have[12], next[12];
    bool hidden = false;
    tellPart(0, "Looking for a new version");
    Header h;
    if (!getHeader(h, why, sizeof(why))) return failed(why);
    versionText(next, sizeof(next), h.version);
    const int n = drivesFind(list, MAX_DRIVES, &hidden);
    Drive* to = nullptr;
    Found f = {};
    int many = 0;
    for (int i = 0; i < n; i++) {
        if (u.disk[0] && strcmp(u.disk, list[i].name)) continue;
        const Found q = findSystem(list[i]);
        if (!q.there) continue;
        if (!to || (to->usb && !list[i].usb)) { to = &list[i]; f = q; many = 1; } else if (to->usb == list[i].usb) many++; // a hard disk before a stick
    }
    System* s = static_cast<System*>(kmallocAny(sizeof(System)));
    bool ok = false;
    if (!to) formatText(why, sizeof(why), "MrHakOS %s is there, but no disk with MrHakOS was found. %s", next, hidden ? "The disks are managed by Intel RST or RAID" : "Install it first: mrhak install");
    else if (many > 1) copyText(why, sizeof(why), "MrHakOS is on several disks. Say which: mrhak update DISK (see mrhak disks)");
    else if (f.version >= h.version && !u.force) {
        versionText(have, sizeof(have), f.version);
        drivesRest(list, n);
        kfree(s);
        char t[160];
        formatText(t, sizeof(t), "MrHakOS %s is installed. That is the newest version.", have);
        tellPart(1000, t);
        g_install.state = IN_DONE;
        return true;
    } else if (!mayHold(*to)) formatText(why, sizeof(why), "There is no room for a second copy on %s", to->model);
    else if (!s) copyText(why, sizeof(why), "Not enough memory");
    else {
        memset(static_cast<void*>(s), 0, sizeof(*s)); s->raw = Buffer();
        char t[160];
        formatText(t, sizeof(t), "Getting MrHakOS %s", next);
        tellPart(0, t);
        ok = getSystem(h, *s, why, sizeof(why));
        if (ok) { why[0] = '\0'; ok = writeSystem(*to, *s, f, false, why, sizeof(why)); }
        drop(*s);
    }
    char on[42];
    copyText(on, sizeof(on), to ? to->model : "");
    kfree(s);
    drivesRest(list, n);
    if (!ok) return failed(why);
    char t[160];
    formatText(t, sizeof(t), "MrHakOS %s is on %s. Restart to use it.", next, on);
    tellPart(1000, t);
    g_install.state = IN_DONE;
    return true;
}
int cmdMrhak(int argc, char** argv) {
    const char* what = argc > 1 ? argv[1] : "";
    if (argc == 1) {
        out("MrHakOS %s, started from %s with %s.\n", MRHAKOS_VERSION, g_bootedDisk ? "a hard disk" : "a stick or an image", g_bootedUefi ? "UEFI" : "a BIOS");
        out("Everything runs in memory. Your disks are only used by these commands:\n  mrhak install [DISK]  put the system on a hard disk (erases it)\n  mrhak update [DISK]   get the newest version and save it there\n  mrhak disks           show the disks\n");
        return 0;
    }
    if (needRoot("mrhak")) return 1;
    if (g_install.state == IN_WORKS) { err("mrhak: it is at work already\n"); return 1; }
    if (!strcmp(what, "disks") && argc == 2) return showDisks() ? 0 : 1;
    if (!strcmp(what, "update")) {
        Update u = {"", false};
        for (int i = 2; i < argc; i++) if (!strcmp(argv[i], "--force")) u.force = true; else copyText(u.disk, sizeof(u.disk), argv[i]);
        if (!netReady("mrhak")) return 1;
        return watch(update, &u) ? 0 : 1;
    }
    if (!strcmp(what, "install") && argc <= 3) {
        static DiskChoice c[MAX_DRIVES];
        bool hidden = false;
        const int n = installDisks(c, MAX_DRIVES, &hidden);
        char disk[12] = "", word[12] = "";
        if (argc == 3) copyText(disk, sizeof(disk), argv[2]);
        else { showDisks(); if (!n || !ask("Install on which disk? ", disk, sizeof(disk)) || !disk[0]) return 1; }
        const DiskChoice* k = nullptr;
        for (int i = 0; i < n; i++) if (!strcmp(c[i].name, disk)) k = &c[i];
        if (!k || !k->can) { err("mrhak: %s\n", k ? "this disk cannot be used" : "there is no such disk"); return 1; }
        out("\nEVERYTHING on %s (%s, %s) will be lost: other systems, all files.\nMrHakOS puts only itself there. What you do later stays in memory and is forgotten.\n", k->name, k->model, k->size);
        if (!ask("Type ERASE to go on: ", word, sizeof(word)) || strcmp(word, "ERASE")) { out("Nothing was changed.\n"); return 1; }
        static char target[8];
        copyText(target, sizeof(target), k->name);
        return watch([](void* p) { return install(static_cast<const char*>(p)); }, target) ? 0 : 1;
    }
    return usageError("mrhak");
}
