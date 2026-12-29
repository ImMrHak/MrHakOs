#include <aead.hpp>
#include <argon2.hpp>
#include <clock.hpp>
#include <crypto.hpp>
#include <drives.hpp>
#include <filesystem.hpp>
#include <install.hpp>
#include <interrupts.hpp>
#include <keep.hpp>
#include <kernel.hpp>
#include <serial.hpp>
#include <shell.hpp>
#include <string.hpp>
#include <task.hpp>
#include <text.hpp>
#include <users.hpp>

// The storage is a row of units of 4 KiB:
//
//   0, 1     the lock, twice: the main key, encrypted with a key made from the password
//   2, 3     the last two states: where the list of files lies, and its key
//   256 on   pieces: encrypted contents of files, and the list
//
// Nothing that counts is ever overwritten. Saving writes the changed files and a new list
// to free units, then the older of the two states; from that moment the new list counts. If
// the power fails before, everything is as it was saved the time before.
//
// Every piece has a random key of its own, which stands in the list, and the key of the list
// stands in the state. So a piece cannot be exchanged for another or for an older one, and
// no key ever encrypts two things. Cipher: ChaCha20-Poly1305 (RFC 8439). Password: Argon2id.
static const uint32_t UNIT = 4096, SECTORS = UNIT / 512, FIRST_FREE = 256;
static const uint32_t PART = 65536, TAG = 16;               // a piece is encrypted in parts, each with its tag; the tags follow
static const uint32_t PIECE_MOST = 64 * PART;               // files are cut into pieces of 4 MiB
static const uint32_t SMALL_FILE = 1024;                    // these stand in the list itself
static const uint64_t MOST = 32ull << 30;                   // the files have to fit in memory, so more is no use

struct Lock { // one sector
    char magic[8];
    uint32_t format, kib, passes, zero;
    uint64_t sectors;                   // of the whole storage
    uint8_t id[16], salt[32];
    uint8_t key[32], tag[16];           // encrypted; all above is authenticated with it
    uint8_t rest[384];
};
struct State {
    uint64_t number;                    // the higher one counts
    uint32_t unit, files;
    uint64_t length;
    uint8_t key[32];
    int64_t time;
};
struct StateBox { uint8_t salt[32], text[sizeof(State)], tag[16], rest[512 - 48 - sizeof(State)]; };
static_assert(sizeof(Lock) == 512 && sizeof(State) == 64 && sizeof(StateBox) == 512, "one sector each");
static const char MAGIC[] = "MRHAKEEP";

struct Piece { uint32_t unit; uint8_t key[32]; };
struct Pieces { uint32_t count, turn; bool whole; Piece at[1]; }; // turn: of the saving that wrote them

volatile KeepState g_keep = KEEP_NONE;
volatile int g_keepPart = 0;
bool g_keepNever = false;
static uint8_t g_main[32], g_id[16];
static State g_state;
static uint64_t g_sectors, g_usedUnits;
static uint32_t *g_used, g_units, g_cursor, g_turn, g_savedChanges;
static uint8_t g_listHash[32];
static bool g_damaged;                  // not everything could be read: saving would lose the rest for good
static char g_where[42];
static char g_trouble[120];
static Mutex g_saving;

static uint64_t le64(const uint8_t* p) { uint64_t v; memcpy(&v, p, 8); return v; }
static uint32_t le32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint32_t unitsFor(uint64_t length) { return static_cast<uint32_t>((length + (length + PART - 1) / PART * TAG + UNIT - 1) / UNIT); }
static bool isUsed(uint32_t u) { return g_used[u >> 5] >> (u & 31) & 1; }
static void markUsed(uint32_t* map, uint32_t from, uint32_t n) { for (uint32_t u = from; u < from + n; u++) map[u >> 5] |= 1u << (u & 31); }

// ---------------------------------------------------------------------------
// The disk: started for each use and put to rest again
// ---------------------------------------------------------------------------
struct Access {
    Drive* list = nullptr;
    Drive* d = nullptr;
    int n = 0;
    bool locked = false;
    bool open() {
        locked = g_drivesBusy.lock(true);
        list = locked ? static_cast<Drive*>(kmallocAny(sizeof(Drive) * MAX_DRIVES)) : nullptr;
        bool hidden;
        if (list) n = drivesFind(list, MAX_DRIVES, &hidden, g_bootedDisk ? DRIVES_INSIDE : DRIVES_USB); // never the disks of a computer that was started from a stick
        return list;
    }
    ~Access() { if (list) { drivesRest(list, n); kfree(list); } if (locked) g_drivesBusy.unlock(); }
};
static bool lockGood(const Lock& k, const Drive& d) { return !memcmp(k.magic, MAGIC, 8) && k.format == 1 && k.kib >= 8 && k.kib <= 1u << 20 && k.passes && k.passes < 100 && k.sectors >= 65536 && k.sectors <= MOST / 512 && KEEP_AT + k.sectors <= d.sectors; }
static bool readLock(Drive& d, int which, Lock& k) { return d.sectorSize == 512 && d.sectors > KEEP_AT + 65536 && driveRead(d, KEEP_AT + static_cast<uint32_t>(which) * SECTORS, &k, 1) && lockGood(k, d); }
static bool openOurs(Access& a) { // the disk with the storage that is open
    if (!a.open()) return false;
    Lock k;
    for (int i = 0; i < a.n && !a.d; i++) for (int w = 0; w < 2; w++) if (readLock(a.list[i], w, k) && !memcmp(k.id, g_id, 16)) a.d = &a.list[i];
    return a.d;
}
static bool readUnits(Drive& d, uint32_t unit, void* to, uint32_t n) { return driveRead(d, KEEP_AT + static_cast<uint64_t>(unit) * SECTORS, to, n * SECTORS); }

void keepLook() {
    if (g_keepNever || g_keep != KEEP_NONE) return;
    // A stick needs a moment until the system knows it.
    for (int turn = 0; turn < (g_bootedDisk ? 1 : 12) && g_keep == KEEP_NONE; turn++) {
        if (turn) for (uint32_t t = timerMillis(); timerMillis() - t < 1000;) cpuRelax();
        Access a;
        if (!a.open()) return;
        Lock k;
        int room = -1;
        for (int i = 0; i < a.n; i++) {
            Drive& d = a.list[i];
            uint64_t sectors;
            uint32_t version;
            if (readLock(d, 0, k) || readLock(d, 1, k)) { copyText(g_where, sizeof(g_where), d.model); g_sectors = k.sectors; g_keep = KEEP_FOUND; return; }
            if (room < 0 && installRoom(d, &sectors, &version)) { room = i; copyText(g_where, sizeof(g_where), d.model); g_sectors = sectors; }
        }
        if (room >= 0) { g_keep = KEEP_ROOM; return; }
    }
}

// ---------------------------------------------------------------------------
// Pieces
// ---------------------------------------------------------------------------
static void nonceOf(uint8_t* n, uint32_t part) { memset(n, 0, 12); memcpy(n, &part, 4); }
static uint32_t findFree(uint32_t n) { // 0: nothing is free
    for (int turn = 0; turn < 2; turn++) {
        uint32_t run = 0;
        const uint32_t from = turn ? FIRST_FREE : g_cursor, to = turn && g_cursor + n < g_units ? g_cursor + n : g_units;
        for (uint32_t u = from; u < to; u++) {
            if (!run && !(u & 31) && g_used[u >> 5] == 0xFFFFFFFF) { u += 31; continue; }
            run = isUsed(u) ? 0 : run + 1;
            if (run == n) return u + 1 - n;
        }
    }
    return 0;
}
struct Writer { // gathers what lies side by side
    Drive* d = nullptr;
    uint8_t* room = nullptr;
    uint64_t at = 0;                    // byte in the storage where room begins
    uint32_t n = 0;
    bool failed = false;
    static const uint32_t SIZE = 4 * PART;
    bool send() {
        if (n && !failed) { // the last unit is filled up; what follows begins behind it
            const uint32_t whole = (n + UNIT - 1) / UNIT * UNIT;
            memset(room + n, 0, whole - n);
            failed = !driveWrite(*d, KEEP_AT + at / 512, room, whole / 512);
        }
        n = 0;
        return !failed;
    }
    void put(const uint8_t* p, uint32_t k) {
        while (k && !failed) {
            const uint32_t m = k < SIZE - n ? k : SIZE - n;
            memcpy(room + n, p, m);
            n += m; p += m; k -= m;
            if (n == SIZE) { const uint64_t next = at + SIZE; send(); at = next; }
        }
    }
    void begin(uint32_t unit) {
        const uint64_t want = static_cast<uint64_t>(unit) * UNIT;
        if (n) { const uint32_t whole = (n + UNIT - 1) / UNIT * UNIT; if (at + whole == want && whole < SIZE) { memset(room + n, 0, whole - n); n = whole; return; } send(); }
        at = want;
    }
};
// The contents may change while others have their turn: `still` says whether they count yet.
template <typename F> static bool writePiece(Writer& w, const uint8_t* data, uint64_t length, Piece& p, F still) {
    const uint32_t units = unitsFor(length), parts = static_cast<uint32_t>((length + PART - 1) / PART);
    p.unit = findFree(units);
    if (!p.unit) { copyText(g_trouble, sizeof(g_trouble), "The storage is full"); return false; }
    markUsed(g_used, p.unit, units);
    g_cursor = p.unit + units;
    rng_bytes(p.key, 32);
    AeadKey k;
    aead_init(&k, AEAD_CHACHA20_POLY1305, p.key);
    uint8_t* box = static_cast<uint8_t*>(kmallocAny(PART + parts * TAG));
    if (!box) { copyText(g_trouble, sizeof(g_trouble), "Not enough memory to save"); return false; }
    w.begin(p.unit);
    bool ok = true;
    for (uint32_t i = 0; i < parts && ok; i++) {
        if (!still()) break;
        const uint32_t n = length - static_cast<uint64_t>(i) * PART < PART ? static_cast<uint32_t>(length - static_cast<uint64_t>(i) * PART) : PART;
        uint8_t nonce[12];
        nonceOf(nonce, i);
        aead_seal(&k, nonce, nullptr, 0, data + static_cast<size_t>(i) * PART, n, box, box + PART + i * TAG);
        w.put(box, n);
        ok = !w.failed;
    }
    w.put(box + PART, parts * TAG);
    kfree(box);
    memset(&k, 0, sizeof(k));
    if (w.failed) copyText(g_trouble, sizeof(g_trouble), "The storage could not be written");
    return !w.failed;
}
static bool readPiece(Drive& d, const Piece& p, uint64_t length, uint8_t* to, uint8_t* room, uint32_t roomUnits) { // room: for the encrypted data
    const uint32_t units = unitsFor(length), parts = static_cast<uint32_t>((length + PART - 1) / PART);
    if (p.unit < FIRST_FREE || units > roomUnits || p.unit >= g_units || units > g_units - p.unit || !readUnits(d, p.unit, room, units)) return false;
    AeadKey k;
    aead_init(&k, AEAD_CHACHA20_POLY1305, p.key);
    bool ok = true;
    for (uint32_t i = 0; i < parts && ok; i++) {
        const uint64_t from = static_cast<uint64_t>(i) * PART;
        const uint32_t n = length - from < PART ? static_cast<uint32_t>(length - from) : PART;
        uint8_t nonce[12];
        nonceOf(nonce, i);
        ok = aead_open(&k, nonce, nullptr, 0, room + from, n, room + length + i * TAG, to + from);
        interruptRequested();
    }
    memset(&k, 0, sizeof(k));
    return ok;
}

// ---------------------------------------------------------------------------
// The list: every file and folder, in the order of the tree
//   kind 1, mode 2, uid 2, gid 2, time 8, name length 1, name; then for a file or link
//   its length 8 and the contents if they are small, else the pieces. An "up" ends a folder.
// ---------------------------------------------------------------------------
enum : uint8_t { L_UP, L_DIR, L_FILE, L_LINK };
static bool skipped(const Node* n) { // of the first level: made anew at every start, or not worth keeping
    static const char* const NOT[] = {"proc", "dev", "tmp", "sys", "run", "media"};
    for (const char* s : NOT) if (!strcmp(n->name, s)) return true;
    return false;
}
struct Listing { Buffer b; uint32_t *map, *before; uint64_t bytes; uint32_t files; Node* missing[256]; int misses; bool full; }; // map: units in use; before: as they were when the saving began; missing: files whose contents are not written yet, held
static void listNode(Listing& l, Node* n) {
    if (n->special || l.full) return;
    if (!n->dir && n->made) return;     // it is there anyway, perhaps in a newer version
    if (n->parent->parent == g_fs.root() && !strcmp(n->name, "resolv.conf") && !strcmp(n->parent->name, "etc")) return; // of the network, not of the user
    const uint8_t kind = n->dir ? L_DIR : n->link ? L_LINK : L_FILE, len = static_cast<uint8_t>(strlen(n->name));
    uint8_t h[16];
    h[0] = kind; memcpy(h + 1, &n->mode, 2); memcpy(h + 3, &n->uid, 2); memcpy(h + 5, &n->gid, 2); memcpy(h + 7, &n->mtime, 8); h[15] = len;
    bool ok = l.b.append(h, 16) && l.b.append(n->name, len);
    if (n->dir) { for (Node* c = n->child; c; c = c->next) listNode(l, c); h[0] = L_UP; ok = ok && l.b.append(h, 1); }
    else {
        const uint64_t size = n->data.len;
        ok = ok && l.b.append(&size, 8);
        l.files++;
        if (size <= SMALL_FILE) ok = ok && (!size || l.b.append(n->data.data, static_cast<size_t>(size)));
        else if (!n->kept || !n->kept->whole) { if (l.misses < 256) { FileSystem::hold(n); l.missing[l.misses] = n; } l.misses++; }
        else for (uint32_t i = 0; i < n->kept->count; i++) {
            const Piece& p = n->kept->at[i];
            const uint64_t left = size - static_cast<uint64_t>(i) * PIECE_MOST;
            ok = ok && l.b.append(&p.unit, 4) && l.b.append(p.key, 32);
            markUsed(l.map, p.unit, unitsFor(left < PIECE_MOST ? left : PIECE_MOST));
        }
    }
    if (!ok) l.full = true;
}
static void letGo(Listing& l) { for (int i = 0; i < l.misses && i < 256; i++) g_fs.drop(l.missing[i]); l.misses = 0; }
static bool makeList(Listing& l) { // no task switch in here. False: no memory
    l.b.clear();
    l.b.limit = 256u << 20;
    memset(l.map, 0, (g_units + 31) / 32 * 4);
    markUsed(l.map, 0, FIRST_FREE);
    l.files = 0; l.misses = 0; l.full = false;
    for (Node* n = g_fs.root()->child; n; n = n->next) if (!skipped(n)) listNode(l, n);
    if (l.full) letGo(l);
    return !l.full;
}
static bool writeFile(Writer& w, Node* n) { // true also if it changed meanwhile: then it is still missing
    const uint64_t size = n->data.len;
    const uint32_t count = static_cast<uint32_t>((size + PIECE_MOST - 1) / PIECE_MOST);
    Pieces* k = static_cast<Pieces*>(kmallocAny(sizeof(Pieces) + count * sizeof(Piece)));
    if (!k) { copyText(g_trouble, sizeof(g_trouble), "Not enough memory to save"); return false; }
    k->count = count; k->turn = g_turn; k->whole = false;
    kfree(n->kept);
    n->kept = k;
    FileSystem::hold(n);
    bool ok = true;
    auto still = [&] { return n->kept == k && !n->gone; };
    for (uint32_t i = 0; i < count && ok && still(); i++) {
        const uint64_t from = static_cast<uint64_t>(i) * PIECE_MOST;
        Piece p;
        ok = writePiece(w, reinterpret_cast<const uint8_t*>(n->data.data) + from, size - from < PIECE_MOST ? size - from : PIECE_MOST, p, still);
        if (still()) k->at[i] = p;
    }
    if (still()) { if (ok) k->whole = true; else { kfree(k); n->kept = nullptr; } }
    g_fs.drop(n);
    return ok;
}
static void forgetTurn(Node* n, bool all = false) { // what a failed saving wrote may not be there
    if (n->kept && (all || n->kept->turn == g_turn)) { kfree(n->kept); n->kept = nullptr; }
    for (Node* c = n->child; c; c = c->next) forgetTurn(c, all);
}
static uint64_t countUnits(const uint32_t* map) { uint64_t n = 0; for (uint32_t u = 0; u < g_units; u++) n += map[u >> 5] >> (u & 31) & 1; return n; }

// ---------------------------------------------------------------------------
// The state
// ---------------------------------------------------------------------------
static void stateKey(const uint8_t* salt, AeadKey& k) {
    uint8_t info[40], key[32];
    memcpy(info, "mrhakeep", 8); memcpy(info + 8, salt, 32);
    hkdf_sha256_expand(g_main, info, sizeof(info), key, 32);
    aead_init(&k, AEAD_CHACHA20_POLY1305, key);
    memset(key, 0, 32);
}
static bool writeState(Drive& d, const State& s) {
    static StateBox b, c;
    AeadKey k;
    const uint8_t nonce[12] = {};
    rng_bytes(reinterpret_cast<uint8_t*>(&b), sizeof(b));
    stateKey(b.salt, k);
    aead_seal(&k, nonce, g_id, 16, reinterpret_cast<const uint8_t*>(&s), sizeof(s), b.text, b.tag);
    memset(&k, 0, sizeof(k));
    const uint64_t at = KEEP_AT + (2 + (s.number & 1)) * SECTORS;
    return driveWrite(d, at, &b, 1) && d.flush(d) && driveRead(d, at, &c, 1) && !memcmp(&b, &c, sizeof(b));
}
static bool readState(Drive& d, int which, State& s) {
    static StateBox b;
    AeadKey k;
    const uint8_t nonce[12] = {};
    if (!driveRead(d, KEEP_AT + static_cast<uint32_t>(2 + which) * SECTORS, &b, 1)) return false;
    stateKey(b.salt, k);
    const bool ok = aead_open(&k, nonce, g_id, 16, b.text, sizeof(State), b.tag, reinterpret_cast<uint8_t*>(&s));
    memset(&k, 0, sizeof(k));
    return ok && s.length && s.length < 256u << 20;
}

bool keepChanged() { return g_keep == KEEP_OPEN && !g_damaged && g_fs.changes != g_savedChanges; }
static bool saveAll(Listing& l) {
    AsRoot root;
    settingsWrite();
    uint32_t changes = g_fs.changes;
    if (!makeList(l)) { copyText(g_trouble, sizeof(g_trouble), "Not enough memory to save"); return false; }
    uint8_t hash[32];
    if (!l.misses) {
        sha256(reinterpret_cast<const uint8_t*>(l.b.data), static_cast<uint32_t>(l.b.len), hash);
        if (g_state.number && !memcmp(hash, g_listHash, 32)) { g_savedChanges = changes; return true; } // nothing that counts is new: the disk may rest
    }
    Access a;
    if (!openOurs(a)) { letGo(l); copyText(g_trouble, sizeof(g_trouble), "The storage is not there. Is the stick in?"); return false; }
    Writer w;
    w.d = a.d;
    w.room = static_cast<uint8_t*>(kmallocAny(Writer::SIZE));
    if (!w.room) { letGo(l); copyText(g_trouble, sizeof(g_trouble), "Not enough memory to save"); return false; }
    memcpy(l.before, g_used, (g_units + 31) / 32 * 4);
    bool ok = true, alone = false;
    g_turn++;
    const uint32_t began = timerMillis();
    while (ok && l.misses) {
        if (!alone && timerMillis() - began > 120000) { alone = true; g_noSwitch++; } // somebody keeps changing files: the others wait now
        for (int i = 0; i < l.misses && i < 256 && ok; i++) if (Node* n = l.missing[i]; !n->gone && !(n->kept && n->kept->whole)) ok = writeFile(w, n);
        letGo(l);
        if (!ok) break;
        changes = g_fs.changes;
        ok = makeList(l);
        if (!ok) copyText(g_trouble, sizeof(g_trouble), "Not enough memory to save");
    }
    State s = {};
    if (ok) {
        // The list as it is now: files may change from here on, that is for the next time.
        sha256(reinterpret_cast<const uint8_t*>(l.b.data), static_cast<uint32_t>(l.b.len), hash);
        Piece p;
        ok = writePiece(w, reinterpret_cast<const uint8_t*>(l.b.data), l.b.len, p, [] { return true; });
        s.number = g_state.number + 1; s.unit = p.unit; s.files = l.files; s.length = l.b.len; s.time = clockUnixTime();
        memcpy(s.key, p.key, 32);
        if (ok && !(w.send() && a.d->flush(*a.d) && writeState(*a.d, s))) { ok = false; copyText(g_trouble, sizeof(g_trouble), "The storage could not be written"); }
    }
    if (alone) g_noSwitch--;
    kfree(w.room);
    if (!ok) { forgetTurn(g_fs.root()); memcpy(g_used, l.before, (g_units + 31) / 32 * 4); return false; }
    markUsed(l.map, s.unit, unitsFor(s.length));
    memcpy(g_used, l.map, (g_units + 31) / 32 * 4); // what the state before needed is free now
    g_usedUnits = countUnits(g_used);
    g_state = s;
    memcpy(g_listHash, hash, 32);
    g_savedChanges = changes;
    return true;
}
const char* keepSave() {
    if (g_keep != KEEP_OPEN) return "There is no open storage";
    if (g_damaged) return "Not everything in the storage could be read, so nothing is written to it. `keep save --anyway` gives up what was damaged";
    if (!g_saving.lock(true)) return "It is being saved already";
    Listing l = {};
    l.map = static_cast<uint32_t*>(kmallocAny((g_units + 31) / 32 * 8));
    l.before = l.map ? l.map + (g_units + 31) / 32 : nullptr;
    char before[sizeof(g_trouble)];
    copyText(before, sizeof(before), g_trouble);
    bool ok = l.map;
    if (ok) ok = saveAll(l); else copyText(g_trouble, sizeof(g_trouble), "Not enough memory to save");
    if (ok) g_trouble[0] = '\0';
    else if (strcmp(before, g_trouble)) { Serial::writeString("[keep] "); Serial::writeString(g_trouble); Serial::writeString("\n"); }
    l.b.release();
    kfree(l.map);
    g_saving.unlock();
    return ok ? nullptr : g_trouble;
}
KeepFacts keepFacts() {
    KeepFacts f = {};
    copyText(f.where, sizeof(f.where), g_where);
    f.size = g_sectors * 512; f.used = g_usedUnits * UNIT; f.savedAt = g_state.time; f.files = g_state.files;
    f.trouble = g_damaged ? "Not everything in it could be read" : g_trouble[0] ? g_trouble : nullptr;
    return f;
}

// ---------------------------------------------------------------------------
// Making and opening one
// ---------------------------------------------------------------------------
static bool wordKey(const char* password, const Lock& k, AeadKey& to) {
    uint8_t key[32];
    if (!argon2id(password, k.salt, sizeof(k.salt), k.kib, k.passes, key)) return false;
    aead_init(&to, AEAD_CHACHA20_POLY1305, key);
    memset(key, 0, 32);
    return true;
}
static const uint32_t SIGNED = __builtin_offsetof(Lock, key);
static bool makeLock(Lock& k, const char* password) { // with g_main, g_id and g_sectors
    memset(&k, 0, sizeof(k));
    memcpy(k.magic, MAGIC, 8);
    k.format = 1; k.sectors = g_sectors;
    const HeapStats h = heapStats();
    const bool roomy = h.total - h.used > 160u << 20;
    k.kib = roomy ? 65536 : 16384; k.passes = roomy ? 4 : 12;
    memcpy(k.id, g_id, 16);
    rng_bytes(k.salt, sizeof(k.salt));
    AeadKey a;
    const uint8_t nonce[12] = {};
    if (!wordKey(password, k, a)) return false;
    aead_seal(&a, nonce, reinterpret_cast<const uint8_t*>(&k), SIGNED, g_main, 32, k.key, k.tag);
    memset(&a, 0, sizeof(a));
    return true;
}
static bool writeLock(Drive& d, const Lock& k) { // one after the other: one of them is always whole
    Lock c;
    for (uint32_t w = 0; w < 2; w++) {
        const uint64_t at = KEEP_AT + w * SECTORS;
        if (!driveWrite(d, at, &k, 1) || !d.flush(d) || !driveRead(d, at, &c, 1) || memcmp(&k, &c, sizeof(k))) return false;
    }
    return true;
}
static bool startMap() {
    g_units = static_cast<uint32_t>(g_sectors / SECTORS);
    const uint32_t size = (g_units + 31) / 32 * 4;
    kfree(g_used);
    g_used = static_cast<uint32_t*>(kmallocAny(size));
    if (!g_used) return false;
    memset(g_used, 0, size);
    markUsed(g_used, 0, FIRST_FREE);
    g_cursor = FIRST_FREE;
    return true;
}
static const char NO_MEMORY[] = "Not enough memory";
static const char* make(const char* password) {
    Access a;
    if (!a.open()) return "The disks are in use";
    uint32_t version;
    for (int i = 0; i < a.n && !a.d; i++) if (installRoom(a.list[i], &g_sectors, &version)) a.d = &a.list[i];
    if (!a.d) return "There is no room for a storage where the system was started from";
    if (g_sectors > MOST / 512) g_sectors = MOST / 512;
    g_sectors &= ~2047ull;
    copyText(g_where, sizeof(g_where), a.d->model);
    rng_bytes(g_main, 32); rng_bytes(g_id, 16);
    Lock k;
    if (!startMap() || !makeLock(k, password)) return NO_MEMORY;
    static const uint8_t NOTHING[512] = {};
    g_state = {}; g_damaged = false; g_trouble[0] = '\0';
    for (uint32_t w = 0; w < 4; w++) if (!driveWrite(*a.d, KEEP_AT + w * SECTORS, NOTHING, 1)) return "The storage could not be written";
    if (!installClaim(*a.d, g_sectors) || !writeLock(*a.d, k)) return "The storage could not be written";
    return nullptr;
}
const char* keepMake(const char* password) {
    if (strlen(password) < 8) return "The password needs 8 letters or more";
    if (g_keep != KEEP_ROOM) return g_keep == KEEP_NONE ? "There is no room for a storage where the system was started from" : "There is a storage already";
    g_keep = KEEP_WORKS;
    const char* why = make(password);
    if (why) { g_keep = KEEP_ROOM; memset(g_main, 0, 32); return why; }
    g_keep = KEEP_OPEN;
    why = keepSave();
    return why;
}

// Reads the list. Everything in it is checked, although only who has the key can write it.
struct Reader { const uint8_t *p, *end; bool bad; const uint8_t* take(uint64_t n) { if (bad || static_cast<uint64_t>(end - p) < n) { bad = true; return nullptr; } const uint8_t* q = p; p += n; return q; } };
static bool goodName(const char* n, uint32_t len) { if (!len || !strcmp(n, ".") || !strcmp(n, "..")) return false; for (uint32_t i = 0; i < len; i++) if (n[i] == '/' || !n[i]) return false; return true; }
static uint32_t g_lost;
static const char* bringBack(Drive& d, Reader& r) {
    static char path[FileSystem::PATH_MAX_LEN], name[256];
    const uint32_t roomUnits = unitsFor(PIECE_MOST);
    uint8_t* room = static_cast<uint8_t*>(kmallocAny(roomUnits * UNIT));
    if (!room) return NO_MEMORY;
    const uint8_t* const all = r.p;
    const uint64_t whole = static_cast<uint64_t>(r.end - r.p);
    uint32_t len = 0;
    const char* why = nullptr;
    path[0] = '\0';
    while (r.p < r.end && !why) {
        const uint8_t* h = r.take(1);
        if (*h == L_UP) { while (len && path[--len] != '/') {} path[len] = '\0'; continue; }
        const uint8_t* q = r.take(15);
        const uint8_t* n = q ? r.take(q[14]) : nullptr;
        if (!n || *h > L_LINK) { why = "The list of files is damaged"; break; }
        memcpy(name, n, q[14]); name[q[14]] = '\0';
        if (!goodName(name, q[14]) || len + q[14] + 2 > sizeof(path)) { why = "The list of files is damaged"; break; }
        const uint32_t up = len;
        path[len++] = '/';
        memcpy(path + len, name, q[14] + 1u);
        len += q[14];
        uint16_t mode, uid, gid;
        memcpy(&mode, q, 2); memcpy(&uid, q + 2, 2); memcpy(&gid, q + 4, 2);
        const int64_t time = static_cast<int64_t>(le64(q + 6));
        Node* f = g_fs.find(path, false);
        if (*h == L_DIR) {
            if (f && !f->dir) { g_fs.remove(path, false); f = nullptr; }
            if (!f && !g_fs.mkdir(path)) f = g_fs.find(path, false);
            if (!f) { why = NO_MEMORY; break; }
        } else {
            const uint8_t* s = r.take(8);
            const uint64_t size = s ? le64(s) : 0;
            const uint8_t* small = s && size <= SMALL_FILE ? r.take(size) : nullptr;
            const uint32_t count = static_cast<uint32_t>((size + PIECE_MOST - 1) / PIECE_MOST);
            const uint8_t* pieces = s && size > SMALL_FILE && size < MOST ? r.take(static_cast<uint64_t>(count) * 36) : nullptr;
            if (!s || (!small && !pieces)) { why = "The list of files is damaged"; break; }
            if (f && (f->dir || f->link || *h == L_LINK)) { if (f->special || g_fs.remove(path, true)) { path[len = up] = '\0'; continue; } f = nullptr; }
            if (*h == L_LINK) {
                char target[SMALL_FILE + 1];
                if (small) { memcpy(target, small, static_cast<size_t>(size)); target[size] = '\0'; g_fs.symlink(target, path); }
                f = g_fs.find(path, false);
            } else {
                if (g_fs.write(path, small ? small : reinterpret_cast<const uint8_t*>(""), small ? static_cast<size_t>(size) : 0)) { why = NO_MEMORY; break; }
                f = g_fs.find(path, false);
                if (pieces) {
                    char* data = static_cast<char*>(kmallocAny(static_cast<size_t>(size) + 1));
                    Pieces* k = static_cast<Pieces*>(kmallocAny(sizeof(Pieces) + count * sizeof(Piece)));
                    if (!data || !k) { kfree(data); kfree(k); why = "There is not enough memory for everything in the storage"; break; }
                    k->count = count; k->turn = 0; k->whole = true;
                    bool ok = true;
                    for (uint32_t i = 0; i < count && ok; i++) {
                        const uint64_t from = static_cast<uint64_t>(i) * PIECE_MOST, m = size - from < PIECE_MOST ? size - from : PIECE_MOST;
                        k->at[i].unit = le32(pieces + i * 36);
                        memcpy(k->at[i].key, pieces + i * 36 + 4, 32);
                        ok = readPiece(d, k->at[i], m, reinterpret_cast<uint8_t*>(data) + from, room, roomUnits);
                        if (ok) markUsed(g_used, k->at[i].unit, unitsFor(m));
                    }
                    if (ok) {
                        data[size] = '\0';
                        f->data.release();
                        f->data.data = data; f->data.len = static_cast<size_t>(size); f->data.cap = static_cast<size_t>(size) + 1;
                        f->kept = k;
                    } else {
                        kfree(data); kfree(k);
                        g_lost++;
                        g_fs.remove(path, false);
                        Serial::writeString("[keep] a file could not be read back\n");
                        f = nullptr;
                    }
                }
            }
            path[len = up] = '\0';
        }
        if (f) { f->mode = mode; f->uid = uid; f->gid = gid; f->mtime = time; f->made = false; }
        g_keepPart = static_cast<int>(static_cast<uint64_t>(r.p - all) * 1000 / whole);
    }
    kfree(room);
    return why;
}
static const char* unlock(const char* password) {
    Access a;
    if (!a.open()) return "The disks are in use";
    static Lock k;
    bool open = false, seen = false;
    for (int i = 0; i < a.n && !open; i++) for (int w = 0; w < 2 && !open; w++) {
        static uint8_t tried[32];
        if (!readLock(a.list[i], w, k)) continue;
        if (seen && !memcmp(tried, k.salt, 32)) continue; // the same lock again
        seen = true;
        memcpy(tried, k.salt, 32);
        AeadKey key;
        const uint8_t nonce[12] = {};
        if (!wordKey(password, k, key)) return "There is not enough memory to check the password";
        open = aead_open(&key, nonce, reinterpret_cast<const uint8_t*>(&k), SIGNED, k.key, 32, k.tag, g_main);
        memset(&key, 0, sizeof(key));
        if (open) a.d = &a.list[i];
    }
    if (!seen) return "The storage is not there any more. Is the stick in?";
    if (!open) return "Wrong password, try again";
    memcpy(g_id, k.id, 16);
    g_sectors = k.sectors;
    copyText(g_where, sizeof(g_where), a.d->model);
    g_state = {}; g_damaged = false; g_trouble[0] = '\0'; g_lost = 0;
    if (!startMap()) return NO_MEMORY;
    State s[2] = {};
    const bool have[2] = {readState(*a.d, 0, s[0]), readState(*a.d, 1, s[1])};
    if (!have[0] && !have[1]) return nullptr; // made, but nothing was saved yet
    int first = !have[0] || (have[1] && s[1].number > s[0].number);
    uint8_t *list = nullptr, *room = nullptr;
    for (int turn = 0; turn < 2 && !list; turn++, first ^= 1) {
        if (!have[first] || s[first].length > 256u << 20) continue;
        const uint32_t units = unitsFor(s[first].length);
        Piece p;
        p.unit = s[first].unit; memcpy(p.key, s[first].key, 32);
        list = static_cast<uint8_t*>(kmallocAny(static_cast<size_t>(s[first].length)));
        room = static_cast<uint8_t*>(kmallocAny(static_cast<size_t>(units) * UNIT));
        if (!list || !room) { kfree(list); kfree(room); return NO_MEMORY; }
        if (readPiece(*a.d, p, s[first].length, list, room, units)) { g_state = s[first]; markUsed(g_used, p.unit, units); if (turn) g_lost++; }
        else { kfree(list); list = nullptr; }
        kfree(room);
    }
    if (!list) return "The list of files in the storage is damaged";
    if (g_state.number < s[0].number) g_state.number = s[0].number;
    if (g_state.number < s[1].number) g_state.number = s[1].number;
    AsRoot root;
    // The homes come from there: the one made at the start may have another name.
    if (Node* home = g_fs.find("/home")) for (Node* n = home->child; n;) {
        char path[FileSystem::PATH_MAX_LEN];
        g_fs.pathOf(n, path);
        n = n->next;
        g_fs.remove(path, true);
    }
    Reader r = {list, list + g_state.length, false};
    const char* why = bringBack(*a.d, r);
    sha256(list, static_cast<uint32_t>(g_state.length), g_listHash);
    memset(list, 0, static_cast<size_t>(g_state.length));
    kfree(list);
    g_usedUnits = countUnits(g_used);
    g_savedChanges = g_fs.changes;
    if (why || g_lost) { // the rest stays as it is on the disk
        g_damaged = true;
        if (why) { Serial::writeString("[keep] "); Serial::writeString(why); Serial::writeString("\n"); }
    }
    return nullptr;
}
const char* keepUnlock(const char* password) {
    if (g_keep != KEEP_FOUND) return "There is no locked storage";
    g_keep = KEEP_WORKS;
    g_keepPart = 0;
    const char* why = unlock(password);
    g_keep = why ? KEEP_FOUND : KEEP_OPEN;
    if (why) memset(g_main, 0, 32); else { AsRoot root; settingsRead(); if (!userPasswordOk(DEFAULT_USER, password)) userSetPassword(password); } // it differs if the power failed while it was changed
    return why;
}
const char* keepPassword(const char* password) {
    if (g_keep != KEEP_OPEN) return nullptr;
    if (strlen(password) < 8) return "The password needs 8 letters or more: it protects your files";
    if (!g_saving.lock(true)) return "The storage is in use";
    const char* why = nullptr;
    {
        Lock k;
        Access a;
        if (!makeLock(k, password)) why = NO_MEMORY;
        else if (!openOurs(a)) why = "The storage is not there. Is the stick in?";
        else if (!writeLock(*a.d, k)) why = "The storage could not be written";
    }
    g_saving.unlock();
    return why;
}
const char* keepErase() { // without its keys the rest is only noise
    if (g_keep != KEEP_OPEN && g_keep != KEEP_FOUND) return "There is no storage";
    if (!g_saving.lock(true)) return "The storage is in use";
    const char* why = nullptr;
    {
        Access a;
        Lock k;
        if (g_keep == KEEP_OPEN) openOurs(a);
        else if (a.open()) for (int i = 0; i < a.n && !a.d; i++) if (readLock(a.list[i], 0, k) || readLock(a.list[i], 1, k)) a.d = &a.list[i];
        uint8_t* noise = static_cast<uint8_t*>(kmallocAny(4 * UNIT));
        if (!a.d) why = "The storage is not there. Is the stick in?";
        else if (!noise) why = NO_MEMORY;
        else {
            for (int turn = 0; turn < 2 && !why; turn++) { rng_bytes(noise, 4 * UNIT); if (!driveWrite(*a.d, KEEP_AT, noise, 4 * SECTORS) || !a.d->flush(*a.d)) why = "The storage could not be written"; }
            if (!why) installClaim(*a.d, 0);
        }
        kfree(noise);
    }
    if (!why) {
        memset(g_main, 0, 32);
        g_state = {}; g_damaged = false; g_trouble[0] = '\0'; g_usedUnits = 0;
        forgetTurn(g_fs.root(), true);
        kfree(g_used); g_used = nullptr;
        g_keep = KEEP_NONE;
    }
    g_saving.unlock();
    if (!why) keepLook();
    return why;
}

// ---------------------------------------------------------------------------
// The command
// ---------------------------------------------------------------------------
static int keepShow() {
    const KeepFacts f = keepFacts();
    char a[16], b[16];
    if (g_keep == KEEP_NONE) { out("Nothing is kept: everything is forgotten when the computer is switched off.\nThere is no room for a storage where the system was started from (a stick or disk\nwith MrHakOS on it, of 256 MB or more).\n"); return 0; }
    humanSize(a, sizeof(a), f.size); humanSize(b, sizeof(b), f.used);
    if (g_keep == KEEP_ROOM) { out("Nothing is kept: everything is forgotten when the computer is switched off.\n`sudo keep on` makes an encrypted storage on %s (%s free).\n", f.where, a); return 0; }
    if (g_keep != KEEP_OPEN) { out("There is an encrypted storage on %s, and it is locked. `sudo keep open` unlocks it.\n", f.where); return 0; }
    outLabel("Storage"); out("%s, encrypted, open\n", f.where);
    outLabel("Size"); out("%s, %s in use by %u files\n", a, b, f.files);
    if (f.savedAt) { const DateTime d = splitTime(clockLocal(f.savedAt)); outLabel("Last saved"); out("%d %s, %02d:%02d%s\n", d.day, MONTHS[d.month - 1], d.hour, d.minute, keepChanged() ? "; there are newer changes" : ""); }
    if (f.trouble) { outLabel("Trouble"); out("%s\n", f.trouble); }
    return 0;
}
int cmdKeep(int argc, char** argv) {
    const char* what = argc > 1 ? argv[1] : "";
    if (argc == 1) return keepShow();
    if (needRoot("keep")) return 1;
    const char* why = nullptr;
    char word[128], again[128];
    if (!strcmp(what, "on") && argc == 2) {
        if (g_keep == KEEP_NONE) keepLook();
        if (g_keep != KEEP_ROOM) why = g_keep == KEEP_NONE ? "there is no room for a storage where the system was started from" : "there is a storage already";
        else {
            out("Files, settings, Wi-Fi passwords and installed programs will be kept on %s,\nencrypted. The password is the one of %s. Without it nobody can read them, and\nnobody can help if it is forgotten.\n", g_where, DEFAULT_USER);
            if (!askPassword("Password: ", word, sizeof(word)) || !askPassword("Password again: ", again, sizeof(again))) return 1;
            why = strcmp(word, again) ? "the passwords do not match" : keepMake(word);
            if (!why) why = userSetPassword(word);
            if (!why) why = keepSave();
            if (!why) out("From now on everything is kept.\n");
        }
    } else if (!strcmp(what, "open") && argc == 2) {
        if (g_keep == KEEP_NONE) keepLook();
        if (!askPassword("Password: ", word, sizeof(word))) return 1;
        why = keepUnlock(word);
        if (!why) out("Your files are back.\n");
    } else if (!strcmp(what, "save") && argc <= 3) {
        if (argc == 3 && strcmp(argv[2], "--anyway")) return usageError("keep");
        if (argc == 3) g_damaged = false;
        why = keepSave();
        if (!why) out("Saved.\n");
    } else if (!strcmp(what, "off") && argc == 2) {
        out("The storage on %s will be erased. What is in memory stays until the computer is\nswitched off, and then it is gone.\n", g_where);
        if (!askPassword("Type ERASE to go on: ", word, sizeof(word)) || strcmp(word, "ERASE")) { out("Nothing was changed.\n"); return 1; }
        why = keepErase();
        if (!why) out("It is erased. Nothing is kept any more.\n");
    } else return usageError("keep");
    memset(word, 0, sizeof(word)); memset(again, 0, sizeof(again));
    if (why) { err("keep: %s\n", why); return 1; }
    return 0;
}
