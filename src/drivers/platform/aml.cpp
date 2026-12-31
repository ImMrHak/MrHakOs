#include <aml.hpp>
#include <heap.hpp>
#include <string.hpp>
#include <text.hpp>

// An interpreter for ACPI Machine Language, after the ACPI Specification 6.5, chapters 5, 19
// and 20. The tables are foreign programs with mistakes of their own: every read of code is
// checked against its end, and depth, time and memory are limited. A mistake ends the call,
// not the system.

static AmlDoor g_door;
alignas(16) static uint8_t g_topRoom[sizeof(AmlName)]; // no global constructors here
static AmlName& g_top = *reinterpret_cast<AmlName*>(g_topRoom);
static bool g_wide, g_loading;
static const char* g_bad = nullptr;     // why the running call has to end
static uint32_t g_began;                // the running call
static int g_live = 0, g_depth = 0;
static const uint32_t CALL_MS = 15000, MOST_BYTES = 1u << 20, MOST_OBJECTS = 400000;

static bool bad(const char* why) { if (!g_bad) g_bad = why; return false; }

// ---------------------------------------------------------------------------
// Objects
// ---------------------------------------------------------------------------
static void drop(AmlObj* o) {
    if (!o || --o->uses) return;
    kfree(o->data);
    if (o->item) { for (uint32_t i = 0; i < o->len; i++) o->item[i].~AmlRef(); kfree(o->item); }
    o->of.~AmlRef();
    o->index.~AmlRef();
    kfree(o);
    g_live--;
}
AmlRef::AmlRef(const AmlRef& o) : p(o.p) { if (p) p->uses++; }
AmlRef::~AmlRef() { drop(p); p = nullptr; }

static AmlRef make(AmlType type) {
    AmlObj* o = g_live < static_cast<int>(MOST_OBJECTS) ? static_cast<AmlObj*>(kmallocAny(sizeof(AmlObj))) : nullptr;
    if (!o) { bad("out of memory"); return AmlRef(); }
    memset(static_cast<void*>(o), 0, sizeof(*o));
    o->uses = 1;
    o->type = type;
    g_live++;
    return AmlRef(o);
}
static uint64_t cut(uint64_t v) { return g_wide ? v : static_cast<uint32_t>(v); }
AmlRef amlInt(uint64_t v) { AmlRef r = make(A_INT); if (r) r->num = cut(v); return r; }
static AmlRef bytes(AmlType type, const void* p, uint32_t n) {
    if (n > MOST_BYTES) { bad("an object is too large"); return AmlRef(); }
    AmlRef r = make(type);
    if (!r) return r;
    r->data = static_cast<uint8_t*>(kmallocAny(n + 1));
    if (!r->data) { bad("out of memory"); return AmlRef(); }
    if (p) memcpy(r->data, p, n); else memset(r->data, 0, n);
    r->data[n] = 0;
    r->len = n;
    return r;
}
AmlRef amlBytes(const void* p, uint32_t n) { return bytes(A_BUF, p, n); }
AmlRef amlPack(uint32_t n) {
    if (n > 65536) { bad("a package is too large"); return AmlRef(); }
    AmlRef r = make(A_PKG);
    if (!r) return r;
    r->item = static_cast<AmlRef*>(kmallocAny((n + 1) * sizeof(AmlRef)));
    if (!r->item) { bad("out of memory"); return AmlRef(); }
    memset(static_cast<void*>(r->item), 0, (n + 1) * sizeof(AmlRef));
    r->len = n;
    return r;
}
static AmlRef copyOf(const AmlRef& r, int depth = 0) {
    if (!r || depth > 16) return AmlRef();
    if (r->type == A_INT) return amlInt(r->num);
    if (r->type == A_STR || r->type == A_BUF) return bytes(r->type, r->data, r->len);
    if (r->type != A_PKG) return r;     // the others are not copied, only pointed at
    AmlRef c = amlPack(r->len);
    for (uint32_t i = 0; c && i < r->len; i++) c->item[i] = copyOf(r->item[i], depth + 1);
    return c;
}
static AmlRef boxed(AmlRef v) { AmlRef b = make(A_BOX); if (b) b->of = v; return b; }
static AmlRef refer(const AmlRef& to, uint32_t at = 0) { AmlRef r = make(A_REF); if (r) { r->of = to; r->at = at; } return r; }

// ---------------------------------------------------------------------------
// Names
// ---------------------------------------------------------------------------
static uint32_t word(const char* s) { char w[4]; for (char& c : w) c = *s && *s != '.' ? *s++ : '_'; uint32_t v; memcpy(&v, w, 4); return v; }
static AmlName* real(AmlName* n) { for (int i = 0; n && n->same && i < 8; i++) n = n->same; return n; }
static AmlName* child(AmlName* n, uint32_t w) {
    for (AmlName* c = real(n)->first; c; c = c->next) if (c->word == w) return c;
    return nullptr;
}
static AmlName* addChild(AmlName* up, uint32_t w) {
    up = real(up);
    AmlName* n = static_cast<AmlName*>(kmallocAny(sizeof(AmlName)));
    if (!n) { bad("out of memory"); return nullptr; }
    memset(static_cast<void*>(n), 0, sizeof(*n));
    n->word = w;
    n->up = up;
    AmlName** end = &up->first;         // in the order of the table
    while (*end) end = &(*end)->next;
    *end = n;
    return n;
}
static void removeName(AmlName* n) {
    while (n->first) removeName(n->first);
    for (AmlName** p = &n->up->first; *p; p = &(*p)->next) if (*p == n) { *p = n->next; break; }
    if (AmlObj* o = amlHeld(n)) if (o->name == n) o->name = nullptr;
    n->box.~AmlRef();
    kfree(n);
}
AmlName* amlRoot() { return &g_top; }
AmlObj* amlHeld(AmlName* n) { n = real(n); return n && n->box ? n->box->of.p : nullptr; }
AmlName* amlFind(AmlName* from, const char* path) {
    if (*path == '\\') { from = &g_top; path++; }
    while (from && *path) {
        from = child(from, word(path));
        while (*path && *path != '.') path++;
        if (*path) path++;
    }
    return from;
}
void amlPath(AmlName* n, char* out, size_t cap) {
    AmlName* chain[24];
    int k = 0;
    for (; n && n != &g_top && k < 24; n = n->up) chain[k++] = n;
    size_t at = 0;
    if (cap < 2) return;
    out[at++] = '\\';
    while (k-- && at + 6 < cap) { memcpy(out + at, &chain[k]->word, 4); at += 4; if (k) out[at++] = '.'; }
    out[at] = '\0';
}
void amlEach(AmlName* from, void (*look)(AmlName*, void*), void* arg) {
    for (AmlName *c = from->first, *next; c; c = next) { next = c->next; look(c, arg); if (!c->same) amlEach(c, look, arg); }
}

// ---------------------------------------------------------------------------
// A running method
// ---------------------------------------------------------------------------
struct Made { AmlName* name; Made* next; };
struct Frame {
    const uint8_t *at, *end;            // the code
    AmlName* scope;
    AmlRef slot[15];                    // boxes: 8 locals, 7 arguments
    AmlRef result;
    Made* made;                         // names that go when the method ends
    bool method;
};
enum Flow { F_ON, F_BREAK, F_CONTINUE, F_RETURN, F_BAD };

static AmlRef term(Frame& f);
static AmlRef place(Frame& f);
static Flow run(Frame& f, const uint8_t* end);
static bool store(const AmlRef& v, const AmlRef& to, bool asIs = false);
static AmlRef load(const AmlRef& r);

static bool step() {
    if (g_bad) return false;
    if (g_door.clock() - g_began > CALL_MS) return bad("it takes too long");
    return g_door.stackLeft() > 12000 || bad("it goes too deep");
}
static uint8_t next(Frame& f) { if (f.at >= f.end) { bad("the code ends too early"); return 0; } return *f.at++; }
static uint64_t little(Frame& f, int n) { uint64_t v = 0; for (int i = 0; i < n; i++) v |= static_cast<uint64_t>(next(f)) << 8 * i; return v; }
// The length of a piece, and with it its end.
static const uint8_t* piece(Frame& f) {
    const uint8_t* from = f.at;
    const uint8_t first = next(f);
    uint32_t len = first >> 6 ? first & 15 : first & 63;
    for (int i = 0; i < first >> 6; i++) len |= static_cast<uint32_t>(next(f)) << (4 + 8 * i);
    if (g_bad || len > static_cast<size_t>(f.end - from) || from + len < f.at) { bad("a piece has a wrong length"); return f.at; }
    return from + len;
}

struct Path { uint8_t up, count; bool top; const uint8_t* words; };
static bool nameLetter(uint8_t c) { return (c >= 'A' && c <= 'Z') || c == '_'; }
static bool nameStart(uint8_t c) { return nameLetter(c) || c == '\\' || c == '^' || c == 0x2E || c == 0x2F; }
static bool readPath(Frame& f, Path& p) {
    p = {};
    uint8_t c = next(f);
    if (c == '\\') { p.top = true; c = next(f); }
    while (c == '^' && !g_bad) { p.up++; c = next(f); }
    if (c == 0) return !g_bad;
    if (c == 0x2E) p.count = 2;
    else if (c == 0x2F) p.count = next(f);
    else if (nameLetter(c)) { p.count = 1; f.at--; }
    else return bad("a name was expected");
    if (static_cast<size_t>(f.end - f.at) < p.count * 4u) return bad("the code ends too early");
    p.words = f.at;
    f.at += p.count * 4;
    return !g_bad;
}
static uint32_t wordAt(const Path& p, int i) { uint32_t w; memcpy(&w, p.words + i * 4, 4); return w; }
static AmlName* start(AmlName* scope, const Path& p) {
    AmlName* n = p.top ? &g_top : scope;
    for (int i = 0; i < p.up && n->up; i++) n = n->up;
    return n;
}
static AmlName* resolve(AmlName* scope, const Path& p) {
    AmlName* n = start(scope, p);
    if (p.count == 1 && !p.top && !p.up) { // a single name is looked for further and further out
        for (; n; n = n->up) if (AmlName* c = child(n, wordAt(p, 0))) return c;
        return nullptr;
    }
    for (int i = 0; n && i < p.count; i++) n = child(n, wordAt(p, i));
    return n;
}
// A name that is being defined.
static AmlName* define(Frame& f, AmlRef v) {
    Path p;
    if (!readPath(f, p)) return nullptr;
    AmlName* n = start(f.scope, p);
    for (int i = 0; n && i + 1 < p.count; i++) n = child(n, wordAt(p, i));
    if (!n || !p.count) return nullptr;
    AmlName* c = child(n, wordAt(p, p.count - 1));
    if (c && !f.method && amlHeld(c)) return c; // the first one stays, as in other systems
    if (!c) {
        c = addChild(n, wordAt(p, p.count - 1));
        if (!c) return nullptr;
        if (f.method) if (Made* m = static_cast<Made*>(kmallocAny(sizeof(Made)))) { *m = {c, f.made}; f.made = m; }
    }
    if (v) switch (v->type) { case A_DEVICE: case A_METHOD: case A_REGION: case A_POWER: case A_CPU: case A_THERMAL: v->name = c; break; default: break; }
    c->box = boxed(v);
    return c;
}

// ---------------------------------------------------------------------------
// Fields: bits in memory, in ports and elsewhere
// ---------------------------------------------------------------------------
uint32_t amlPci(AmlName* n) { // of the device a region belongs to
    AmlName* chain[16];
    int k = 0;
    uint32_t bus = 0;
    for (; n && n != &g_top; n = n->up) {
        if (amlHasId(n, "PNP0A03") || amlHasId(n, "PNP0A08")) { bus = static_cast<uint32_t>(amlNumber(amlAsk(n, "_BBN"), 0)) & 255; break; }
        if (k < 16 && child(n, word("_ADR"))) chain[k++] = n;
    }
    uint32_t at = bus << 8;
    while (k--) {
        const uint64_t a = amlNumber(amlAsk(chain[k], "_ADR"), 0);
        at = bus << 8 | (static_cast<uint32_t>(a >> 16) & 31) << 3 | (static_cast<uint32_t>(a) & 7);
        if (k) { // a bridge knows the number of the bus behind it
            uint64_t behind = 0;
            if (!g_door.move(2, 0x19, 8, &behind, false, at)) return at;
            bus = static_cast<uint32_t>(behind) & 255;
        }
    }
    return at;
}
static bool moveRegion(AmlObj* r, uint64_t at, int bits, uint64_t* v, bool write) {
    if (at + static_cast<uint64_t>(bits / 8) > r->size) return bad("a field lies outside its region");
    if (r->space == 2 && r->pci == ~0u) r->pci = amlPci(r->name);
    if (g_bad) return false;
    if (!write) *v = 0;
    return g_door.move(r->space, r->num + at, bits, v, write, r->pci) || bad("a kind of memory that is not supported");
}
static AmlRef readUnit(AmlObj* u);
static bool writeUnit(AmlObj* u, const AmlRef& v);
static bool putNumber(const AmlRef& unit, uint64_t v) { return unit && writeUnit(unit.p, amlInt(v)); }

// One piece as wide as the access.
static bool moveUnit(AmlObj* u, uint64_t at, int bits, uint64_t* v, bool write) {
    if (u->kind == 1) {                 // behind an index and a data register
        if (!putNumber(u->index, at)) return false;
        if (write) return putNumber(u->of, *v);
        AmlRef r = readUnit(u->of.p);
        if (!r) return false;
        *v = amlNumber(r, 0);
        return true;
    }
    if (!u->of || u->of->type != A_REGION) return bad("a field without a region");
    return moveRegion(u->of.p, at, bits, v, write);
}
static void copyBits(uint8_t* to, uint32_t toBit, const uint8_t* from, uint32_t fromBit, uint32_t n) {
    while (n) {
        if (!((toBit | fromBit) & 7) && n >= 8) { const uint32_t whole = n / 8; memcpy(to + toBit / 8, from + fromBit / 8, whole); toBit += whole * 8; fromBit += whole * 8; n -= whole * 8; continue; }
        const uint8_t mask = static_cast<uint8_t>(1 << (toBit & 7));
        if (from[fromBit / 8] >> (fromBit & 7) & 1) to[toBit / 8] = static_cast<uint8_t>(to[toBit / 8] | mask);
        else to[toBit / 8] = static_cast<uint8_t>(to[toBit / 8] & ~mask);
        toBit++; fromBit++; n--;
    }
}
static int widthOf(const AmlObj* u) { const int a = u->access & 15; return a == 2 ? 16 : a == 3 ? 32 : a == 4 ? 64 : 8; }
struct Shared { // the firmware's lock, for the fields that want it
    bool on;
    explicit Shared(bool wanted) : on(wanted && g_door.lock(true)) {}
    ~Shared() { if (on) g_door.lock(false); }
};
static AmlRef readUnit(AmlObj* u) {
    if (!u || (u->type != A_UNIT && u->type != A_BITS)) { bad("not a field"); return AmlRef(); }
    AmlRef out = bytes(A_BUF, nullptr, (u->len + 7) / 8);
    if (!out) return out;
    if (u->type == A_BITS) copyBits(out->data, 0, u->of->data, u->at, u->len); // checked when it was made
    else {
        Shared s(u->access & 16);
        if (u->kind == 2 && !putNumber(u->index, u->num)) return AmlRef();
        const int w = widthOf(u);
        for (uint32_t bit = u->at, end = u->at + u->len; bit < end;) {
            const uint32_t unit = bit / static_cast<uint32_t>(w), from = bit % static_cast<uint32_t>(w);
            uint32_t n = static_cast<uint32_t>(w) - from;
            if (n > end - bit) n = end - bit;
            uint64_t v = 0;
            if (!moveUnit(u, static_cast<uint64_t>(unit) * static_cast<uint32_t>(w / 8), w, &v, false)) return AmlRef();
            copyBits(out->data, bit - u->at, reinterpret_cast<uint8_t*>(&v), from, n);
            bit += n;
        }
    }
    if (u->kind == 3 || u->len > (g_wide ? 64u : 32u)) return out; // kind 3: CreateField always gives bytes
    uint64_t v = 0;
    memcpy(&v, out->data, out->len);
    return amlInt(v);
}
static AmlRef toBuf(const AmlRef& v);
static bool writeUnit(AmlObj* u, const AmlRef& v) {
    if (!u || (u->type != A_UNIT && u->type != A_BITS)) return bad("not a field");
    AmlRef raw = toBuf(v), in = bytes(A_BUF, nullptr, (u->len + 7) / 8 + 8);
    if (!raw || !in) return false;
    memcpy(in->data, raw->data, raw->len < in->len ? raw->len : in->len);
    if (u->type == A_BITS) { copyBits(u->of->data, u->at, in->data, 0, u->len); return true; }
    Shared s(u->access & 16);
    if (u->kind == 2 && !putNumber(u->index, u->num)) return false;
    const int w = widthOf(u);
    for (uint32_t bit = u->at, end = u->at + u->len; bit < end;) {
        const uint32_t unit = bit / static_cast<uint32_t>(w), from = bit % static_cast<uint32_t>(w);
        uint32_t n = static_cast<uint32_t>(w) - from;
        if (n > end - bit) n = end - bit;
        const uint64_t at = static_cast<uint64_t>(unit) * static_cast<uint32_t>(w / 8);
        uint64_t x = u->update == 1 ? ~0ull : 0;
        if (n < static_cast<uint32_t>(w) && u->update == 0 && !moveUnit(u, at, w, &x, false)) return false;
        copyBits(reinterpret_cast<uint8_t*>(&x), from, in->data, bit - u->at, n);
        if (w < 64) x &= (1ull << w) - 1;
        if (!moveUnit(u, at, w, &x, true)) return false;
        bit += n;
    }
    return true;
}

// ---------------------------------------------------------------------------
// Conversions
// ---------------------------------------------------------------------------
static char* hex(char* to, uint64_t v, int digits) { // capital letters, which formatText does not have
    for (int i = digits - 1; i >= 0; i--) *to++ = "0123456789ABCDEF"[v >> 4 * i & 15];
    *to = '\0';
    return to;
}
static AmlRef load(const AmlRef& r) { // what a reference points at
    if (!r) { bad("a value that was never set"); return AmlRef(); }
    AmlRef v = r;
    for (int i = 0; i < 8 && v && (v->type == A_REF || v->type == A_BOX); i++) {
        if (v->type == A_REF && v->of && v->of->type == A_PKG) { if (v->at >= v->of->len) { bad("behind the end of a package"); return AmlRef(); } AmlRef e = v->of->item[v->at]; v = e; break; }
        if (v->type == A_REF && v->of && (v->of->type == A_BUF || v->of->type == A_STR)) { if (v->at >= v->of->len) { bad("behind the end of a buffer"); return AmlRef(); } return amlInt(v->of->data[v->at]); }
        AmlRef e = v->of;
        v = e;
    }
    if (v && v->type == A_PATH) {       // a name in a package
        AmlName* n = amlFind(&g_top, reinterpret_cast<const char*>(v->data));
        if (!n || !amlHeld(n)) { bad("a name that does not exist"); return AmlRef(); }
        AmlRef e = real(n)->box->of;
        v = e;
    }
    if (v && (v->type == A_UNIT || v->type == A_BITS)) return readUnit(v.p);
    if (!v) bad("a value that was never set");
    return v;
}
static int hexDigit(uint8_t c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
static bool toNum(const AmlRef& r, uint64_t& out, bool asked = false) { // asked: ToInteger, where 0x means hexadecimal
    AmlRef v = r && (r->type == A_REF || r->type == A_UNIT || r->type == A_BITS || r->type == A_PATH) ? load(r) : r;
    out = 0;
    if (!v) return bad("a number was expected");
    if (v->type == A_INT) { out = v->num; return true; }
    if (v->type == A_BUF) { memcpy(&out, v->data, v->len < 8 ? v->len : 8); out = cut(out); return true; }
    if (v->type != A_STR) return bad("a number was expected");
    const uint8_t* p = v->data;
    while (*p == ' ' || *p == '\t') p++;
    const bool hex = p[0] == '0' && (p[1] | 32) == 'x';
    if (hex) p += 2;
    const unsigned base = asked && !hex ? 10 : 16;
    for (int d; (d = hexDigit(*p)) >= 0 && d < static_cast<int>(base); p++) out = out * base + static_cast<unsigned>(d);
    out = cut(out);
    return true;
}
static AmlRef toBuf(const AmlRef& v) {
    if (v && v->type == A_BUF) return v;
    if (v && v->type == A_STR) return bytes(A_BUF, v->data, v->len ? v->len + 1 : 0);
    uint64_t n;
    if (!toNum(v, n)) return AmlRef();
    return bytes(A_BUF, &n, g_wide ? 8 : 4);
}
// how 0: as other operations see it, 1: ToHexString, 2: ToDecimalString
static AmlRef toStr(const AmlRef& v, int how = 0) {
    if (v && v->type == A_STR) return v;
    char t[24];
    if (v && v->type == A_BUF) {
        AmlRef s = bytes(A_STR, nullptr, v->len * 5 + 1);
        if (!s) return s;
        uint32_t at = 0;
        for (uint32_t i = 0; i < v->len; i++) {
            if (how == 2) formatText(t, sizeof(t), "%s%u", i ? "," : "", v->data[i]);
            else { char* c = t; if (i) *c++ = how ? ',' : ' '; if (how) { *c++ = '0'; *c++ = 'x'; } hex(c, v->data[i], 2); }
            for (char* c = t; *c; c++) s->data[at++] = static_cast<uint8_t>(*c);
        }
        s->data[at] = 0;
        s->len = at;
        return s;
    }
    uint64_t n;
    if (!toNum(v, n)) return AmlRef();
    if (how == 2) formatText(t, sizeof(t), "%llu", static_cast<unsigned long long>(n));
    else if (how == 1) { int digits = 1; while (digits < 16 && n >> 4 * digits) digits++; t[0] = '0'; t[1] = 'x'; hex(t + 2, n, digits); }
    else hex(t, n, g_wide ? 16 : 8);
    return bytes(A_STR, t, static_cast<uint32_t>(strlen(t)));
}
uint64_t amlNumber(const AmlRef& r, uint64_t otherwise) {
    uint64_t v;
    const char* before = g_bad;
    if (!r || !toNum(r, v)) { g_bad = before; return otherwise; }
    return v;
}

// ---------------------------------------------------------------------------
// Storing
// ---------------------------------------------------------------------------
static AmlRef own(const AmlRef& v) { return v->uses > 1 ? copyOf(v) : v; }
// `to` is a reference as place() makes them; null: nowhere. asIs: CopyObject, without conversion.
static bool store(const AmlRef& v, const AmlRef& to, bool asIs) {
    if (g_bad) return false;
    if (!to || to->type == A_DEBUG) return true;
    if (!v) return bad("nothing to store");
    if (to->type != A_REF || !to->of) return bad("this cannot be stored to");
    AmlObj* o = to->of.p;
    if (o->type == A_PKG) { if (to->at >= o->len) return bad("behind the end of a package"); o->item[to->at] = copyOf(v); return !g_bad; }
    if (o->type == A_BUF || o->type == A_STR) {
        if (to->at >= o->len) return bad("behind the end of a buffer");
        uint64_t n = 0;
        if (v->type == A_STR) n = v->data[0]; else if (!toNum(v, n)) return false;
        o->data[to->at] = static_cast<uint8_t>(n);
        return true;
    }
    if (o->type != A_BOX) return bad("this cannot be stored to");
    AmlRef now = o->of;
    if (o->kind) {                      // a local or an argument
        if (o->kind == 2 && now && now->type == A_REF && !asIs) return store(v, now);
        o->of = copyOf(v);
        return !g_bad;
    }
    if (now && (now->type == A_UNIT || now->type == A_BITS) ) return writeUnit(now.p, v->type == A_REF ? load(v) : v);
    if (now && !asIs) {
        AmlRef x;
        if (now->type == A_INT) { uint64_t n; if (v->type == A_PKG) x = copyOf(v); else { if (!toNum(v, n)) return false; x = amlInt(n); } }
        else if (now->type == A_STR && v->type != A_PKG) x = own(toStr(v));
        else if (now->type == A_BUF && v->type != A_PKG) {
            AmlRef b = toBuf(v);
            if (!b) return false;
            if (!now->len) x = own(b);
            else { memset(now->data, 0, now->len); memcpy(now->data, b->data, b->len < now->len ? b->len : now->len); return true; } // its length stays
        }
        if (x) { o->of = x; return !g_bad; }
        if (g_bad) return false;
    }
    o->of = copyOf(v);
    return !g_bad;
}

// ---------------------------------------------------------------------------
// Calls
// ---------------------------------------------------------------------------
static AmlRef osi(const AmlRef& what) { // which systems we behave like: what the tables were tested with
    static const char* const YES[] = {"Windows 2000", "Windows 2001", "Windows 2001 SP1", "Windows 2001 SP2", "Windows 2001 SP3", "Windows 2001 SP4", "Windows 2001.1", "Windows 2001.1 SP1", "Windows 2006", "Windows 2006.1", "Windows 2006 SP1", "Windows 2006 SP2", "Windows 2009", "Windows 2012", "Windows 2013", "Windows 2015", "Windows 2016", "Windows 2017", "Windows 2017.2", "Windows 2018", "Windows 2018.2", "Windows 2019", "Windows 2020", "Windows 2021", "Windows 2022", "Extended Address Space Descriptor"};
    if (what && what->type == A_STR) for (const char* y : YES) if (!strcmp(y, reinterpret_cast<const char*>(what->data))) return amlInt(~0ull);
    return amlInt(0);
}
static AmlRef invoke(AmlObj* m, AmlRef* args, int count) {
    if (m->kind) return osi(count ? args[0] : AmlRef());
    if (!step()) return AmlRef();
    if (g_depth > 60) { bad("it goes too deep"); return AmlRef(); }
    AmlRef hold(m);                     // it must not go while it runs
    m->uses++;
    Frame* f = static_cast<Frame*>(kmallocAny(sizeof(Frame)));
    if (!f) { bad("out of memory"); return AmlRef(); }
    memset(static_cast<void*>(f), 0, sizeof(*f));
    f->at = m->code; f->end = m->code + m->len; f->scope = m->name; f->method = true;
    for (int i = 0; i < 15; i++) { f->slot[i] = boxed(i >= 8 && i - 8 < count ? args[i - 8] : AmlRef()); if (f->slot[i]) f->slot[i]->kind = i < 8 ? 1 : 2; }
    g_depth++;
    if (!g_bad && f->scope) run(*f, f->end);
    g_depth--;
    AmlRef out = f->result;
    while (f->made) { Made* d = f->made; f->made = d->next; removeName(d->name); kfree(d); }
    for (AmlRef& s : f->slot) s.~AmlRef();
    f->result.~AmlRef();
    kfree(f);
    return g_bad ? AmlRef() : out;
}
struct Call { // from outside: a fresh limit, and no old trouble
    bool outer;
    Call() : outer(!g_depth) { if (outer) { g_bad = nullptr; g_began = g_door.clock(); } }
};
AmlRef amlCall(AmlName* n, AmlRef* args, int count) {
    Call c;
    AmlObj* o = n ? amlHeld(n) : nullptr;
    if (!o) return AmlRef();
    if (o->type == A_METHOD) { AmlRef r = invoke(o, args, count); return r && r->type == A_REF ? load(r) : r; }
    AmlRef r = real(n)->box->of;
    return r->type == A_UNIT || r->type == A_BITS ? readUnit(r.p) : r;
}
AmlRef amlAsk(AmlName* device, const char* name, AmlRef* args, int count) { AmlName* n = device ? child(device, word(name)) : nullptr; return n ? amlCall(n, args, count) : AmlRef(); }
const char* amlTrouble() { return g_bad; }
int amlLive() { return g_live; }

static bool sameId(const AmlRef& r, const char* id) {
    if (!r) return false;
    if (r->type == A_STR) return !strcmp(reinterpret_cast<const char*>(r->data), id);
    if (r->type == A_PKG) { for (uint32_t i = 0; i < r->len; i++) if (r->item[i] && r->item[i]->type != A_PKG && sameId(r->item[i], id)) return true; return false; }
    if (r->type != A_INT || strlen(id) != 7) return false;
    uint32_t v = static_cast<uint32_t>(r->num); // three letters of 5 bits and four digits, bytes turned around
    v = v >> 24 | (v >> 8 & 0xFF00) | (v & 0xFF00) << 8 | v << 24;
    char t[8] = {static_cast<char>('@' + (v >> 26 & 31)), static_cast<char>('@' + (v >> 21 & 31)), static_cast<char>('@' + (v >> 16 & 31))};
    hex(t + 3, v & 0xFFFF, 4);
    return !strcmp(t, id);
}
bool amlHasId(AmlName* n, const char* id) {
    const char* before = g_bad;
    const bool yes = sameId(amlAsk(n, "_HID"), id) || sameId(amlAsk(n, "_CID"), id);
    g_bad = before;
    return yes;
}
uint32_t amlStatus(AmlName* n) { return child(n, word("_STA")) ? static_cast<uint32_t>(amlNumber(amlAsk(n, "_STA"), 0)) : 15; }

// ---------------------------------------------------------------------------
// Expressions
// ---------------------------------------------------------------------------
static uint64_t number(Frame& f) { uint64_t v = 0; AmlRef t = term(f); if (!g_bad) toNum(t, v); return v; }
static AmlRef whole(Frame& f) { AmlRef t = term(f); return t && (t->type == A_REF || t->type == A_PATH) ? load(t) : t; } // the thing itself, not a reference
static AmlRef put(Frame& f, AmlRef v) { AmlRef to = place(f); if (v && !g_bad) store(v, to); return g_bad ? AmlRef() : v; }

static AmlRef named(Frame& f, bool asPlace) {
    const uint8_t* from = f.at;
    Path p;
    if (!readPath(f, p)) return AmlRef();
    AmlName* n = real(resolve(f.scope, p));
    if (!n || !n->box || !n->box->of) {
        if (n && n->box && asPlace) return refer(n->box);
        if (g_loading && !f.method) return amlInt(0); // a table that names things of tables this computer does not have
        static char why[40];
        formatText(why, sizeof(why), "there is no %.4s", p.count ? reinterpret_cast<const char*>(p.words) + (p.count - 1) * 4 : "name");
        static_cast<void>(from);
        bad(why);
        return AmlRef();
    }
    AmlRef v = n->box->of;
    if (asPlace) return refer(n->box);
    if (v->type == A_METHOD) {
        AmlRef args[7];
        const int count = v->args & 7;
        for (int i = 0; i < count && !g_bad; i++) args[i] = term(f);
        return g_bad ? AmlRef() : invoke(v.p, args, count);
    }
    return v->type == A_UNIT || v->type == A_BITS ? readUnit(v.p) : v;
}
static AmlRef index(Frame& f) {
    AmlRef v = whole(f);
    const uint64_t i = number(f);
    AmlRef to = place(f);
    if (g_bad) return AmlRef();
    if (!v || (v->type != A_PKG && v->type != A_BUF && v->type != A_STR)) { bad("only packages, buffers and text have elements"); return AmlRef(); }
    if (i >= v->len) { bad("behind the end of a package or buffer"); return AmlRef(); }
    AmlRef r = refer(v, static_cast<uint32_t>(i));
    if (r) store(r, to);
    return r;
}
// Something that can be written to or asked about: a reference, null for "nowhere".
static AmlRef place(Frame& f) {
    if (!step()) return AmlRef();
    if (f.at >= f.end) { bad("the code ends too early"); return AmlRef(); }
    const uint8_t c = *f.at;
    if (c == 0) { f.at++; return AmlRef(); }
    if (c >= 0x60 && c <= 0x6E) { f.at++; if (!f.method) { bad("a local value outside a method"); return AmlRef(); } return refer(f.slot[c - 0x60]); }
    if (c == 0x5B && f.end - f.at > 1 && f.at[1] == 0x31) { f.at += 2; return make(A_DEBUG); }
    if (nameStart(c)) return named(f, true);
    if (c == 0x88) { f.at++; return index(f); }
    AmlRef r = term(f);                 // DerefOf, RefOf, or a method that gives a reference
    if (g_bad) return AmlRef();
    if (r && r->type == A_REF) return r;
    return refer(boxed(r));             // a value without a place: storing to it changes nothing
}

static AmlRef package(Frame& f, bool variable) {
    const uint8_t* end = piece(f);
    const uint32_t n = variable ? static_cast<uint32_t>(number(f)) : next(f);
    if (g_bad) return AmlRef();
    AmlRef r = amlPack(n);
    if (!r) return r;
    for (uint32_t i = 0; i < n && f.at < end && !g_bad; i++) {
        if (nameStart(*f.at)) {         // names in packages are looked up when they are used
            Path p;
            if (!readPath(f, p)) break;
            AmlName* to = resolve(f.scope, p);
            char t[128];
            if (to) amlPath(to, t, sizeof(t));
            else { // not there yet: as it would be called at the top
                AmlName* s = start(f.scope, p);
                amlPath(s, t, sizeof(t));
                size_t at = strlen(t);
                for (int k = 0; k < p.count && at + 6 < sizeof(t); k++) { if (at > 1) t[at++] = '.'; memcpy(t + at, p.words + k * 4, 4); at += 4; }
                t[at] = '\0';
            }
            AmlObj* held = to ? amlHeld(to) : nullptr;
            if (held && (held->type == A_INT || held->type == A_STR || held->type == A_BUF || held->type == A_PKG)) r->item[i] = copyOf(real(to)->box->of); // a value
            else r->item[i] = bytes(A_PATH, t, static_cast<uint32_t>(strlen(t)));
        } else r->item[i] = term(f);
    }
    f.at = end;
    return g_bad ? AmlRef() : r;
}
static AmlRef buffer(Frame& f) {
    const uint8_t* end = piece(f);
    uint64_t n = number(f);
    if (g_bad || f.at > end) { bad("a buffer has a wrong length"); return AmlRef(); }
    const uint32_t have = static_cast<uint32_t>(end - f.at);
    if (n < have) n = have;
    if (n > MOST_BYTES) { bad("a buffer is too large"); return AmlRef(); }
    AmlRef r = bytes(A_BUF, nullptr, static_cast<uint32_t>(n));
    if (r) memcpy(r->data, f.at, have);
    f.at = end;
    return r;
}
static int compare(const AmlRef& a, const AmlRef& b) { // in the kind of the first
    if (a && a->type != A_INT && (a->type == A_STR || a->type == A_BUF)) {
        AmlRef c = a->type == A_STR ? toStr(b) : toBuf(b);
        if (!c) return 0;
        const uint32_t n = a->len < c->len ? a->len : c->len;
        const int d = memcmp(a->data, c->data, n);
        return d ? d : a->len < c->len ? -1 : a->len > c->len;
    }
    uint64_t x, y;
    if (!toNum(a, x) || !toNum(b, y)) return 0;
    return x < y ? -1 : x > y;
}
static AmlRef concat(const AmlRef& a, const AmlRef& b) {
    if (g_bad || !a || !b) { bad("nothing to join"); return AmlRef(); }
    if (a->type == A_STR || (a->type != A_BUF && a->type != A_INT)) {
        AmlRef x = a->type == A_STR ? a : bytes(A_STR, "[object]", 8), y = toStr(b);
        AmlRef r = y ? bytes(A_STR, nullptr, x->len + y->len) : AmlRef();
        if (r) { memcpy(r->data, x->data, x->len); memcpy(r->data + x->len, y->data, y->len); }
        return r;
    }
    uint64_t n = 0;
    AmlRef x = toBuf(a), y;
    if (a->type == A_INT) { if (!toNum(b, n)) return AmlRef(); y = toBuf(amlInt(n)); } else y = toBuf(b);
    AmlRef r = x && y ? bytes(A_BUF, nullptr, x->len + y->len) : AmlRef();
    if (r) { memcpy(r->data, x->data, x->len); memcpy(r->data + x->len, y->data, y->len); }
    return r;
}
static uint64_t divide(uint64_t a, uint64_t b, uint64_t* rest) { // also where the processor has no such order
    uint64_t q = 0, r = 0;
    for (int i = 63; i >= 0; i--) { r = r << 1 | (a >> i & 1); if (r >= b) { r -= b; q |= 1ull << i; } }
    *rest = r;
    return q;
}
static bool matches(uint8_t op, const AmlRef& item, const AmlRef& v) {
    if (op == 0) return true;
    if (!item || item->type > A_BUF || item->type == A_NONE) return false;
    const int d = compare(v, item);     // the element compared with v: turned around
    return op == 1 ? d == 0 : op == 2 ? d >= 0 : op == 3 ? d > 0 : op == 4 ? d <= 0 : d < 0;
}
static AmlRef makeBits(Frame& f, uint8_t op) { // CreateField and its relatives
    AmlRef b = whole(f);
    uint64_t at = number(f);
    const uint64_t n = op == 0x13 ? number(f) : op == 0x8D ? 1 : op == 0x8C ? 8 : op == 0x8B ? 16 : op == 0x8A ? 32 : 64;
    if (op != 0x13 && op != 0x8D) at *= 8;
    AmlRef v = make(A_BITS);
    if (g_bad) return AmlRef();
    if (!b || b->type != A_BUF || !n || at > b->len * 8ull || n > b->len * 8ull - at) bad("a field outside its buffer");
    else { v->of = b; v->at = static_cast<uint32_t>(at); v->len = static_cast<uint32_t>(n); v->kind = op == 0x13 ? 3 : 0; }
    AmlRef gone = g_bad ? AmlRef() : v;
    define(f, gone);
    return gone;
}

static AmlRef extended(Frame& f) {
    const uint8_t op = next(f);
    switch (op) {
    case 0x12: {                        // CondRefOf
        Path p;
        const uint8_t* at = f.at;
        AmlRef r;
        if (f.at < f.end && nameStart(*f.at)) {
            if (!readPath(f, p)) return AmlRef();
            AmlName* n = real(resolve(f.scope, p));
            if (n && n->box && n->box->of) r = refer(n->box);
        } else r = place(f);
        static_cast<void>(at);
        AmlRef to = place(f);
        if (r && !g_bad) store(r, to);
        return amlInt(r ? ~0ull : 0);
    }
    case 0x13: return makeBits(f, op);
    case 0x1F: for (int i = 0; i < 6; i++) term(f); return amlInt(0); // LoadTable: not done
    case 0x20: place(f); place(f); return amlInt(0);                  // Load: not done
    case 0x21: { const uint64_t us = number(f); if (!g_bad) g_door.wait(static_cast<uint32_t>(us < 1000 ? us : 1000)); return amlInt(0); }
    case 0x22: { const uint64_t ms = number(f); if (!g_bad) g_door.wait(static_cast<uint32_t>(ms < 5000 ? ms : 5000) * 1000); return amlInt(0); }
    case 0x23: {                        // Acquire: nobody else runs, but the firmware may hold its lock
        AmlRef m = place(f);
        little(f, 2);
        AmlObj* o = m && m->of ? (m->of->type == A_BOX ? m->of->of.p : m->of.p) : nullptr;
        if (g_bad) return AmlRef();
        if (o && o->type == A_MUTEX && o->kind && !o->num++) return amlInt(g_door.lock(true) ? 0 : ~0ull);
        return amlInt(0);
    }
    case 0x27: {
        AmlRef m = place(f);
        AmlObj* o = m && m->of ? (m->of->type == A_BOX ? m->of->of.p : m->of.p) : nullptr;
        if (!g_bad && o && o->type == A_MUTEX && o->kind && o->num && !--o->num) g_door.lock(false);
        return amlInt(0);
    }
    case 0x24: case 0x26: {             // Signal, Reset
        AmlRef e = place(f);
        if (!g_bad && e && e->of && e->of->type == A_BOX && e->of->of && e->of->of->type == A_EVENT) { if (op == 0x24) e->of->of->num++; else e->of->of->num = 0; }
        return amlInt(0);
    }
    case 0x25: {                        // Wait: nobody could signal while we wait
        AmlRef e = place(f);
        number(f);
        if (g_bad || !e || !e->of || e->of->type != A_BOX || !e->of->of || !e->of->of->num) return amlInt(~0ull);
        e->of->of->num--;
        return amlInt(0);
    }
    case 0x28: case 0x29: {             // FromBCD, ToBCD
        uint64_t v = number(f), r = 0, rest;
        if (op == 0x28) { uint64_t by = 1; for (; v; v >>= 4, by *= 10) r += (v & 15) * by; }
        else for (int s = 0; v && s < 64; s += 4) { v = divide(v, 10, &rest); r |= rest << s; }
        return put(f, amlInt(r));
    }
    case 0x30: return amlInt(2);        // Revision
    case 0x31: return make(A_DEBUG);
    case 0x32: little(f, 5); number(f); bad("the firmware reports a serious mistake"); return AmlRef(); // Fatal
    case 0x33: return amlInt(static_cast<uint64_t>(g_door.clock()) * 10000); // Timer: units of 100 ns
    default: bad("an order nobody knows"); return AmlRef();
    }
}

static AmlRef term(Frame& f) {
    if (!step()) return AmlRef();
    if (f.at >= f.end) { bad("the code ends too early"); return AmlRef(); }
    if (nameStart(*f.at)) return named(f, false);
    const uint8_t op = next(f);
    if (op >= 0x60 && op <= 0x6E) {
        if (!f.method) { bad("a local value outside a method"); return AmlRef(); }
        AmlRef v = f.slot[op - 0x60] ? f.slot[op - 0x60]->of : AmlRef();
        if (!v) { bad("a value that was never set"); return AmlRef(); }
        return v->type == A_UNIT || v->type == A_BITS ? readUnit(v.p) : v;
    }
    switch (op) {
    case 0x00: return amlInt(0);
    case 0x01: return amlInt(1);
    case 0xFF: return amlInt(~0ull);
    case 0x0A: return amlInt(little(f, 1));
    case 0x0B: return amlInt(little(f, 2));
    case 0x0C: return amlInt(little(f, 4));
    case 0x0E: return amlInt(little(f, 8));
    case 0x0D: {
        const uint8_t* from = f.at;
        while (next(f)) {}
        return g_bad ? AmlRef() : bytes(A_STR, from, static_cast<uint32_t>(f.at - from - 1));
    }
    case 0x11: return buffer(f);
    case 0x12: return package(f, false);
    case 0x13: return package(f, true);
    case 0x5B: return extended(f);
    case 0x70: { AmlRef v = term(f); return put(f, v); }                // Store
    case 0x9D: { AmlRef v = term(f), to = place(f); store(v, to, true); return g_bad ? AmlRef() : v; } // CopyObject
    case 0x71: { AmlRef r = place(f); if (!g_bad && !r) bad("a reference to nothing"); return g_bad ? AmlRef() : r; } // RefOf
    case 0x83: {                        // DerefOf
        AmlRef r = term(f);
        if (g_bad) return AmlRef();
        if (r && r->type == A_STR) { AmlName* n = nullptr; const char* p = reinterpret_cast<const char*>(r->data); for (AmlName* s = f.scope; s && !n; s = *p == '\\' ? nullptr : s->up) n = amlFind(s, p); if (!n || !amlHeld(n)) { bad("there is no such name"); return AmlRef(); } return load(refer(real(n)->box)); }
        return load(r);
    }
    case 0x88: return index(f);
    case 0x75: case 0x76: {             // Increment, Decrement
        AmlRef to = place(f), now = g_bad ? AmlRef() : load(to);
        uint64_t v;
        if (g_bad || !toNum(now, v)) return AmlRef();
        AmlRef r = amlInt(op == 0x75 ? v + 1 : v - 1);
        store(r, to);
        return r;
    }
    case 0x72: case 0x74: case 0x77: case 0x79: case 0x7A: case 0x7B: case 0x7C: case 0x7D: case 0x7E: case 0x7F: {
        const uint64_t a = number(f), b = number(f);
        uint64_t r = 0;
        if (op == 0x72) r = a + b; else if (op == 0x74) r = a - b; else if (op == 0x77) r = a * b;
        else if (op == 0x79) r = b < 64 ? a << b : 0; else if (op == 0x7A) r = b < 64 ? a >> b : 0;
        else if (op == 0x7B) r = a & b; else if (op == 0x7C) r = ~(a & b); else if (op == 0x7D) r = a | b; else if (op == 0x7E) r = ~(a | b); else r = a ^ b;
        return put(f, amlInt(r));
    }
    case 0x78: case 0x85: {             // Divide, Mod
        const uint64_t a = number(f), b = number(f);
        uint64_t rest = 0, q = 0;
        if (!g_bad && !b) bad("a division by zero");
        if (!g_bad) q = divide(a, b, &rest);
        if (op == 0x78) put(f, amlInt(rest));
        return put(f, amlInt(op == 0x78 ? q : rest));
    }
    case 0x80: { const uint64_t a = number(f); return put(f, amlInt(~a)); }
    case 0x81: case 0x82: {             // the highest and the lowest bit that is set
        const uint64_t a = number(f);
        uint64_t n = 0;
        if (a && op == 0x81) for (uint64_t v = a; v; v >>= 1) n++;
        if (a && op == 0x82) { n = 1; for (uint64_t v = a; !(v & 1); v >>= 1) n++; }
        return put(f, amlInt(n));
    }
    case 0x73: { AmlRef a = whole(f), b = whole(f); return put(f, concat(a, b)); }
    case 0x84: {                        // ConcatRes: two lists of resources
        AmlRef a = whole(f), b = whole(f);
        if (g_bad || !a || !b || a->type != A_BUF || b->type != A_BUF) { bad("buffers were expected"); return AmlRef(); }
        const uint32_t x = a->len >= 2 ? a->len - 2 : 0, y = b->len >= 2 ? b->len - 2 : 0;
        AmlRef r = bytes(A_BUF, nullptr, x + y + 2);
        if (!r) return r;
        memcpy(r->data, a->data, x); memcpy(r->data + x, b->data, y);
        r->data[x + y] = 0x79;
        return put(f, r);
    }
    case 0x86: {                        // Notify
        AmlRef who = place(f);
        const uint64_t what = number(f);
        AmlObj* o = who && who->of ? (who->of->type == A_BOX ? who->of->of.p : who->of.p) : nullptr;
        while (o && o->type == A_REF && o->of) o = o->of->type == A_BOX ? o->of->of.p : o->of.p;
        if (!g_bad && o && o->name) g_door.notify(o->name, static_cast<uint32_t>(what));
        return amlInt(0);
    }
    case 0x87: {                        // SizeOf
        AmlRef r = place(f), v = g_bad ? AmlRef() : load(r);
        if (g_bad) return AmlRef();
        return amlInt(v->type == A_STR || v->type == A_BUF || v->type == A_PKG ? v->len : g_wide ? 8 : 4);
    }
    case 0x89: {                        // Match
        AmlRef p = whole(f);
        const uint8_t one = next(f);
        AmlRef a = whole(f);
        const uint8_t two = next(f);
        AmlRef b = whole(f);
        const uint64_t from = number(f);
        if (g_bad || !p || p->type != A_PKG) { bad("a package was expected"); return AmlRef(); }
        for (uint64_t i = from; i < p->len; i++) if (matches(one, p->item[i], a) && matches(two, p->item[i], b)) return amlInt(i);
        return amlInt(~0ull);
    }
    case 0x8A: case 0x8B: case 0x8C: case 0x8D: case 0x8F: return makeBits(f, op);
    case 0x8E: {                        // ObjectType
        AmlRef r = place(f);
        if (g_bad) return AmlRef();
        if (r && r->type == A_DEBUG) return amlInt(A_DEBUG);
        for (int i = 0; i < 8 && r && (r->type == A_REF || r->type == A_BOX); i++) {
            AmlRef e = r->type == A_REF && r->of && r->of->type == A_PKG ? (r->at < r->of->len ? r->of->item[r->at] : AmlRef()) : r->of;
            if (r->type == A_REF && r->of && (r->of->type == A_BUF || r->of->type == A_STR)) return amlInt(A_BITS);
            r = e;
        }
        if (r && r->type == A_PATH) { AmlName* n = amlFind(&g_top, reinterpret_cast<const char*>(r->data)); AmlObj* o = n ? amlHeld(n) : nullptr; return amlInt(o ? o->type : 0); }
        return amlInt(r ? r->type : 0);
    }
    case 0x90: { const bool a = number(f) != 0, b = number(f) != 0; return amlInt(a && b ? ~0ull : 0); }
    case 0x91: { const bool a = number(f) != 0, b = number(f) != 0; return amlInt(a || b ? ~0ull : 0); }
    case 0x92: { const uint64_t a = number(f); return amlInt(a ? 0 : ~0ull); } // LNot; also in front of the next three
    case 0x93: case 0x94: case 0x95: { AmlRef a = whole(f), b = whole(f); const int d = g_bad ? 0 : compare(a, b); return amlInt((op == 0x93 ? d == 0 : op == 0x94 ? d > 0 : d < 0) ? ~0ull : 0); }
    case 0x96: { AmlRef v = whole(f), r = g_bad ? AmlRef() : toBuf(v); return put(f, r ? own(r) : r); }
    case 0x97: case 0x98: { AmlRef v = whole(f), r = g_bad ? AmlRef() : toStr(v, op == 0x97 ? 2 : 1); return put(f, r); }
    case 0x99: { AmlRef v = whole(f); uint64_t n = 0; if (!g_bad) toNum(v, n, true); return put(f, amlInt(n)); }
    case 0x9C: {                        // ToString: up to a zero or a length
        AmlRef v = whole(f);
        const uint64_t most = number(f);
        AmlRef b = g_bad ? AmlRef() : toBuf(v);
        if (!b) return b;
        uint32_t n = 0;
        while (n < b->len && n < most && b->data[n]) n++;
        return put(f, bytes(A_STR, b->data, n));
    }
    case 0x9E: {                        // Mid
        AmlRef v = whole(f);
        uint64_t at = number(f), n = number(f);
        if (g_bad) return AmlRef();
        if (v && v->type != A_STR && v->type != A_BUF) v = toBuf(v);
        if (!v) return v;
        if (at > v->len) at = v->len;
        if (n > v->len - at) n = v->len - at;
        return put(f, bytes(v->type, v->data + at, static_cast<uint32_t>(n)));
    }
    default: bad("an order nobody knows"); return AmlRef();
    }
}

// ---------------------------------------------------------------------------
// Definitions and statements
// ---------------------------------------------------------------------------
static AmlRef heldAt(Frame& f) { // a name that has to be there already: region or register
    Path p;
    if (!readPath(f, p)) return AmlRef();
    AmlName* n = real(resolve(f.scope, p));
    return n && n->box ? n->box->of : AmlRef();
}
static void fields(Frame& f, uint8_t op) { // Field, IndexField, BankField
    const uint8_t* end = piece(f);
    AmlRef first = heldAt(f), second, bankUnit;
    uint64_t bank = 0;
    if (op == 0x86) second = heldAt(f);
    if (op == 0x87) { bankUnit = heldAt(f); bank = number(f); }
    uint8_t flags = next(f);
    uint32_t bit = 0;
    while (f.at < end && !g_bad) {
        const uint8_t c = *f.at;
        if (c == 0) { f.at++; const uint8_t* from = f.at; const uint8_t one = next(f); uint32_t n = one >> 6 ? one & 15 : one & 63; for (int i = 0; i < one >> 6; i++) n |= static_cast<uint32_t>(next(f)) << (4 + 8 * i); bit += n; static_cast<void>(from); continue; }
        if (c == 1) { f.at++; flags = static_cast<uint8_t>((flags & 0xF0) | (next(f) & 15)); next(f); continue; }
        if (c == 3) { f.at++; flags = static_cast<uint8_t>((flags & 0xF0) | (next(f) & 15)); next(f); next(f); continue; }
        if (c == 2) { f.at++; if (f.at < f.end && nameStart(*f.at)) { Path p; readPath(f, p); } else term(f); continue; } // a connection
        if (!nameLetter(c)) { bad("a field without a name"); break; }
        const uint8_t* name = f.at;
        f.at += 4;
        if (f.at >= end) { bad("the code ends too early"); break; }
        const uint8_t one = next(f);
        uint32_t n = one >> 6 ? one & 15 : one & 63;
        for (int i = 0; i < one >> 6; i++) n |= static_cast<uint32_t>(next(f)) << (4 + 8 * i);
        if (g_bad) break;
        AmlRef u = make(A_UNIT);
        if (!u) break;
        u->at = bit; u->len = n; u->access = flags & 31; u->update = flags >> 5 & 3;
        u->kind = op == 0x86 ? 1 : op == 0x87 ? 2 : 0;
        if (op == 0x86) { u->index = first; u->of = second; }
        else { u->of = first; u->index = bankUnit; u->num = bank; }
        bit += n;
        if (n > MOST_BYTES * 8 || !u->of || (op != 0x81 && !u->index)) continue; // belongs to something that is not there
        Frame g = {};
        g.at = name; g.end = name + 4; g.scope = f.scope; g.method = f.method; g.made = f.made;
        define(g, u);
        f.made = g.made;
    }
    f.at = end;
}
static void inside(Frame& f, AmlType type, int skip) { // things that have others in them
    const uint8_t* end = piece(f);
    if (g_bad) return;
    AmlRef v = make(type);
    AmlName* n = define(f, v);
    if (g_bad) return;
    f.at += skip;                       // numbers of processors and power switches: not needed
    if (n && f.at <= end) {
        AmlName* before = f.scope;
        f.scope = real(n);
        run(f, end);
        f.scope = before;
    }
    f.at = end;
}
static bool define5B(Frame& f, uint8_t op) { // false: not a definition
    switch (op) {
    case 0x01: { AmlRef m = make(A_MUTEX); define(f, m); next(f); return true; }
    case 0x02: { AmlRef e = make(A_EVENT); define(f, e); return true; }
    case 0x80: {
        AmlRef r = make(A_REGION);
        if (!r) return true;
        define(f, r);
        r->space = next(f);
        r->num = number(f);
        r->size = number(f);
        r->pci = ~0u;
        return true;
    }
    case 0x81: case 0x86: case 0x87: fields(f, op); return true;
    case 0x82: inside(f, A_DEVICE, 0); return true;
    case 0x83: inside(f, A_CPU, 6); return true;
    case 0x84: inside(f, A_POWER, 3); return true;
    case 0x85: inside(f, A_THERMAL, 0); return true;
    case 0x88: { AmlRef r = make(A_REGION); define(f, r); term(f); term(f); term(f); return true; } // a region in another table: stays empty
    default: return false;
    }
}
static Flow statement(Frame& f) {
    if (!step()) return F_BAD;
    const uint8_t op = *f.at;
    switch (op) {
    case 0x06: {                        // Alias
        f.at++;
        Path p;
        if (!readPath(f, p)) return F_BAD;
        AmlName* of = resolve(f.scope, p);
        AmlName* n = define(f, AmlRef());
        if (n && of && n != of && !amlHeld(n)) n->same = of;
        break;
    }
    case 0x08: {                        // Name
        f.at++;
        const uint8_t* at = f.at;
        Path p;
        if (!readPath(f, p)) return F_BAD;
        const uint8_t* after = f.at;
        AmlRef v = term(f);
        if (g_bad) return F_BAD;
        const uint8_t* done = f.at;
        f.at = at;
        define(f, v ? own(v) : v);
        static_cast<void>(after);
        f.at = done;
        break;
    }
    case 0x10: {                        // Scope
        f.at++;
        const uint8_t* end = piece(f);
        Path p;
        if (!readPath(f, p)) return F_BAD;
        AmlName* n = real(resolve(f.scope, p));
        if (n) { AmlName* before = f.scope; f.scope = n; run(f, end); f.scope = before; }
        f.at = end;
        break;
    }
    case 0x14: {                        // Method
        f.at++;
        const uint8_t* end = piece(f);
        const uint8_t* at = f.at;
        Path p;
        if (!readPath(f, p)) return F_BAD;
        const uint8_t flags = next(f);
        AmlRef m = make(A_METHOD);
        if (g_bad || f.at > end) return F_BAD;
        m->args = flags & 7; m->code = f.at; m->len = static_cast<uint32_t>(end - f.at);
        f.at = at;
        define(f, m);
        f.at = end;
        break;
    }
    case 0x15: { f.at++; Path p; readPath(f, p); little(f, 2); break; } // External
    case 0x9F: { f.at++; return F_CONTINUE; }
    case 0xA5: { f.at++; return F_BREAK; }
    case 0xA3: case 0xCC: f.at++; break;
    case 0xA4: {
        f.at++;
        AmlRef v = term(f);
        if (g_bad) return F_BAD;
        f.result = v;
        return F_RETURN;
    }
    case 0xA0: {                        // If, Else
        f.at++;
        const uint8_t* end = piece(f);
        const bool yes = number(f) != 0;
        if (g_bad) return F_BAD;
        Flow w = yes ? run(f, end) : F_ON;
        if (w != F_ON) return w;
        f.at = end;
        if (f.at < f.end && *f.at == 0xA1) {
            f.at++;
            end = piece(f);
            if (g_bad) return F_BAD;
            if (!yes) w = run(f, end);
            if (w != F_ON) return w;
            f.at = end;
        }
        break;
    }
    case 0xA1: { f.at++; f.at = piece(f); break; } // without its If
    case 0xA2: {                        // While
        f.at++;
        const uint8_t* end = piece(f);
        const uint8_t* test = f.at;
        while (!g_bad) {
            f.at = test;
            if (!number(f) || g_bad) break;
            const Flow w = run(f, end);
            if (w == F_RETURN || w == F_BAD) return w;
            if (w == F_BREAK) break;
        }
        f.at = end;
        break;
    }
    case 0x5B:
        if (f.end - f.at > 1) {
            const uint8_t* at = f.at;
            f.at += 2;
            if (define5B(f, at[1])) break;
            f.at = at;
        }
        [[fallthrough]];
    default: term(f);
    }
    return g_bad ? F_BAD : F_ON;
}
static Flow run(Frame& f, const uint8_t* end) {
    const uint8_t* before = f.end;
    if (end > before) { bad("a piece has a wrong length"); return F_BAD; }
    f.end = end;
    Flow w = F_ON;
    while (f.at < end && w == F_ON) {
        w = statement(f);
        if (w == F_BAD && !f.method) {  // while loading, a mistake costs only the rest of this piece
            if (g_door.stackLeft() <= 12000 || g_live >= static_cast<int>(MOST_OBJECTS)) break;
            g_bad = nullptr;
            w = F_ON;
            break;
        }
    }
    f.end = before;
    return w;
}

// ---------------------------------------------------------------------------
// Loading and starting
// ---------------------------------------------------------------------------
void amlOpen(const AmlDoor& door, bool wide) {
    g_door = door;
    g_wide = wide;
    memset(static_cast<void*>(&g_top), 0, sizeof(g_top));
    g_bad = nullptr;
    static const char* const FIRST[] = {"_GPE", "_PR", "_SB", "_SI", "_TZ"};
    for (const char* n : FIRST) if (AmlName* c = addChild(&g_top, word(n))) { AmlRef d = make(A_DEVICE); if (d) d->name = c; c->box = boxed(d); }
    auto set = [](const char* n, AmlRef v) { if (AmlName* c = addChild(&g_top, word(n))) c->box = boxed(v); };
    set("_REV", amlInt(2));
    set("_OS", bytes(A_STR, "Microsoft Windows NT", 20));
    AmlRef gl = make(A_MUTEX), os = make(A_METHOD);
    if (gl) gl->kind = 1;
    if (os) { os->kind = 1; os->args = 1; }
    set("_GL", gl);
    set("_OSI", os);
}
bool amlLoad(const uint8_t* t, uint32_t size) {
    if (size < 36) return false;
    Call c;
    Frame* f = static_cast<Frame*>(kmallocAny(sizeof(Frame)));
    if (!f) return false;
    memset(static_cast<void*>(f), 0, sizeof(*f));
    f->at = t + 36; f->end = t + size; f->scope = &g_top;
    g_loading = true;
    run(*f, f->end);
    g_loading = false;
    const bool whole = f->at >= f->end;
    f->result.~AmlRef();
    kfree(f);
    return whole && !g_bad;
}
static void wakeDevices(AmlName* n) {
    for (AmlName *c = n->first, *next; c; c = next) {
        next = c->next;
        AmlObj* o = amlHeld(c);
        if (c->same || !o || (o->type != A_DEVICE && o->type != A_CPU && o->type != A_THERMAL)) continue;
        const uint32_t s = amlStatus(c);
        if (s & 1) amlAsk(c, "_INI");
        if (s & 1 || s & 8) wakeDevices(c); // not there and not working: neither are those inside it
    }
}
void amlInit(bool devices) {
    AmlName* sb = devices ? amlFind(&g_top, "_SB") : nullptr;
    if (sb) { amlAsk(&g_top, "_INI"); amlAsk(sb, "_INI"); }
    // Which kinds of memory can be used from now on: ours are always there, but the programs want to hear it.
    amlEach(&g_top, [](AmlName* n, void*) {
        if (n->word != word("_REG") || !n->up) return;
        bool has[256] = {};
        amlEach(n->up, [](AmlName* r, void* seen) { AmlObj* o = amlHeld(r); if (o && o->type == A_REGION) static_cast<bool*>(seen)[o->space] = true; }, has);
        if (amlHasId(n->up, "PNP0C09")) has[3] = true;
        for (unsigned s = 2; s < 4; s++) if (has[s]) { AmlRef a[2] = {amlInt(s), amlInt(1)}; amlCall(n, a, 2); }
    }, nullptr);
    if (sb) wakeDevices(sb);
}
