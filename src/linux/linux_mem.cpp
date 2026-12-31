#include "linux_mem.hpp"
#include <cores.hpp>
#include <heap.hpp>
#include <string.hpp>

#if defined(__x86_64__)
// Memory of Linux programs. Every program has page tables of its own. They hold nothing
// of the kernel but its first 4 MB, for the way in and out: on every entry the kernel
// changes to its own tables, so a program cannot even guess at its memory. Pages are filled when they are first touched, and
// copied after a fork only when somebody writes. The kernel reaches the pages through
// its own one-to-one map, never through the addresses of the program.
// Reference: Intel SDM volume 3, chapter 4 (paging).

static const uint64_t P = 1, RW = 2, US = 4, DIRTY = 1 << 6, NX = 1ull << 63, ADDR = 0x000FFFFFFFFFF000ull;
static uint64_t g_kernelCr3 = 0;

// ---------------------------------------------------------------------------
// Pages: cut from chunks of 1 MB, whose first page keeps the books
// ---------------------------------------------------------------------------
static const uint64_t CHUNK = 1u << 20;
struct Group { void* raw; uint32_t busy, count; };  // chunks that the heap gave in one piece
struct Chunk { Chunk *next, *prev; Group* group; uint32_t free; uint16_t refs[256]; uint8_t list[256]; };
static_assert(sizeof(Chunk) <= PAGE, "one page");
static Chunk* g_chunks = nullptr;                   // those with free pages
static uint32_t g_have = 0;                         // chunks in all: the next piece is a quarter more, so a small program takes little

static void hang(Chunk* c) { c->prev = nullptr; c->next = g_chunks; if (g_chunks) g_chunks->prev = c; g_chunks = c; }
static void unhang(Chunk* c) { if (c->prev) c->prev->next = c->next; else g_chunks = c->next; if (c->next) c->next->prev = c->prev; }
static bool moreChunks(uint32_t count) {
    Group* g = static_cast<Group*>(kmalloc(sizeof(Group)));
    void* raw = g ? kmallocAligned(count * CHUNK, CHUNK) : nullptr;
    if (!raw) { kfree(g); return false; }
    *g = {raw, 0, count};
    uint64_t at = reinterpret_cast<uint64_t>(raw);
    g_have += count;
    for (uint32_t i = 0; i < count; i++, at += CHUNK) {
        Chunk* c = reinterpret_cast<Chunk*>(at);
        memset(c, 0, sizeof(Chunk));
        c->group = g;
        for (int k = 255; k > 0; k--) c->list[c->free++] = static_cast<uint8_t>(k);
        hang(c);
    }
    return true;
}
static inline Chunk* chunkOf(const uint8_t* p) { return reinterpret_cast<Chunk*>(reinterpret_cast<uint64_t>(p) & ~(CHUNK - 1)); }
static inline uint16_t& refsOf(const uint8_t* p) { return chunkOf(p)->refs[reinterpret_cast<uint64_t>(p) >> 12 & 255]; }
static inline void wipe(void* p) { uint64_t n = PAGE / 8; asm volatile("rep stosq" : "+D"(p), "+c"(n) : "a"(0ull) : "memory"); }
static inline void copyPage(void* to, const void* from) { uint64_t n = PAGE / 8; asm volatile("rep movsq" : "+D"(to), "+S"(from), "+c"(n) : : "memory"); }

uint8_t* pageNew(bool zero) {
    if (!g_chunks && !moreChunks(g_have < 4 ? 1 : g_have < 64 ? g_have / 4 : 16) && !moreChunks(1)) return nullptr;
    Chunk* c = g_chunks;
    int k = c->list[--c->free];
    if (!c->free) unhang(c);
    if (c->free == 254) c->group->busy++;
    c->refs[k] = 1;
    uint8_t* p = reinterpret_cast<uint8_t*>(c) + k * PAGE;
    if (zero) wipe(p);
    return p;
}
void pageDrop(uint8_t* p) {
    Chunk* c = chunkOf(p);
    int k = static_cast<int>(reinterpret_cast<uint64_t>(p) >> 12 & 255);
    if (--c->refs[k]) return;
    c->list[c->free++] = static_cast<uint8_t>(k);
    if (c->free == 1) hang(c);
    if (c->free < 255 || --c->group->busy) return;
    Group* g = c->group; // nobody uses any of it: back to the heap
    uint64_t at = reinterpret_cast<uint64_t>(g->raw);
    g_have -= g->count;
    for (uint32_t i = 0; i < g->count; i++) unhang(reinterpret_cast<Chunk*>(at + i * CHUNK));
    kfree(g->raw);
    kfree(g);
}

// ---------------------------------------------------------------------------
// Page tables
// ---------------------------------------------------------------------------
// Threads of this program on other cores (cores.cpp) come back before pages are taken from it or
// lose a right. They forget its page tables on the way.
static void alone(const Space* s) { if (coresReady()) coresLeave(reinterpret_cast<uint64_t>(s->pml4)); }
static inline void flushOne(uint64_t at) { asm volatile("invlpg (%0)" : : "r"(at) : "memory"); }
static inline void flushAll() { uint64_t v; asm volatile("mov %%cr3, %0\nmov %0, %%cr3" : "=r"(v) : : "memory"); }

static uint64_t* entryOf(Space* s, uint64_t at, bool make) {
    uint64_t* t = s->pml4;
    for (int shift = 39; shift > 12; shift -= 9) {
        uint64_t& e = t[at >> shift & 511];
        if (!(e & P)) {
            if (!make) return nullptr;
            uint8_t* p = pageNew(true);
            if (!p) return nullptr;
            e = reinterpret_cast<uint64_t>(p) | P | RW | US;
        }
        t = reinterpret_cast<uint64_t*>(e & ADDR);
    }
    return &t[at >> 12 & 511];
}
// Calls f(entry, address) for every page that is there.
template <typename F> static void eachPage(Space* s, uint64_t from, uint64_t to, F f) {
    for (uint64_t at = from; at < to;) {
        uint64_t* t = s->pml4;
        int shift = 39;
        for (; shift > 12; shift -= 9) {
            uint64_t e = t[at >> shift & 511];
            if (!(e & P)) break;
            t = reinterpret_cast<uint64_t*>(e & ADDR);
        }
        if (shift > 12) { at = ((at >> shift) + 1) << shift; continue; }
        for (int i = static_cast<int>(at >> 12 & 511); i < 512 && at < to; i++, at += PAGE) if (t[i] & P) f(t[i], at);
    }
}
static void dropTables(uint64_t* t, int level) { // level 3: the entries are tables of tables of tables
    for (int i = 0; i < 512; i++) if (t[i] & P) {
        uint64_t* below = reinterpret_cast<uint64_t*>(t[i] & ADDR);
        if (level > 1) dropTables(below, level - 1);
        pageDrop(reinterpret_cast<uint8_t*>(below));
    }
}

static uint64_t* tableOf(Space* s, uint64_t at, int level) { // the table whose entries stand for 2^level bytes
    uint64_t* t = s->pml4;
    for (int shift = 39; shift > level; shift -= 9) t = reinterpret_cast<uint64_t*>(t[at >> shift & 511] & ADDR);
    return t;
}
Space* spaceNew() {
    if (!g_kernelCr3) asm volatile("mov %%cr3, %0" : "=r"(g_kernelCr3)); // the kernel's own are always in use here
    Space* s = static_cast<Space*>(kmalloc(sizeof(Space)));
    uint8_t* top = s ? pageNew(true) : nullptr;
    if (!top) { kfree(s); return nullptr; }
    memset(s, 0, sizeof(Space));
    s->refs = 1;
    s->pml4 = reinterpret_cast<uint64_t*>(top);
    uint64_t* pd = entryOf(s, 0, true) ? tableOf(s, 0, 21) : nullptr;
    if (!pd) { spaceDrop(s); return nullptr; }
    const uint64_t* own = reinterpret_cast<uint64_t*>(g_kernelCr3 & ADDR);
    for (int i = 0; i < 2; i++) own = reinterpret_cast<uint64_t*>(own[0] & ADDR);
    pageDrop(reinterpret_cast<uint8_t*>(pd[0] & ADDR));
    pd[0] = own[0]; pd[1] = own[1];
    return s;
}
static const uint64_t LENT = 1ull << 9; // of the bits that the processor leaves to us: memory of the kernel, shown by spaceLend
static void letGo(const Space* s, uint64_t e) {
    if (e & LENT) return;
    uint8_t* p = reinterpret_cast<uint8_t*>(e & ADDR);
    if (s->secret && refsOf(p) == 1) wipe(p);
    pageDrop(p);
}
static void freeVma(Vma* v) { if (v->file) g_fs.drop(v->file); kfree(v); }
void spaceDrop(Space* s) {
    if (--s->refs) return;
    alone(s);
    spaceSync(s, 0, USER_TOP);
    eachPage(s, USER_LOW, USER_TOP, [&](uint64_t& e, uint64_t) { letGo(s, e); });
    for (int i = 0; i < 256; i++) if (s->pml4[i] & P) {
        uint64_t* below = reinterpret_cast<uint64_t*>(s->pml4[i] & ADDR);
        for (int k = 0; k < 512; k++) if (below[k] & P) {
            uint64_t* pd = reinterpret_cast<uint64_t*>(below[k] & ADDR);
            if (!i && !k) pd[0] = pd[1] = 0; // the kernel's
            dropTables(pd, 1);
            pageDrop(reinterpret_cast<uint8_t*>(pd));
        }
        pageDrop(reinterpret_cast<uint8_t*>(below));
    }
    while (Vma* v = s->vmas) { s->vmas = v->next; freeVma(v); }
    pageDrop(reinterpret_cast<uint8_t*>(s->pml4));
    kfree(s);
}

Vma* spaceAt(Space* s, uint64_t at) { for (Vma* v = s->vmas; v && v->from <= at; v = v->next) if (at < v->to) return v; return nullptr; }

bool spaceFault(Space* s, uint64_t at, int want) {
    if (at < USER_LOW || at >= USER_TOP) return false;
    Vma* v = spaceAt(s, at);
    if (!v || !v->prot || (want & v->prot) != want) return false;
    at &= ~(PAGE - 1);
    uint64_t* e = entryOf(s, at, true);
    if (!e) return false;
    if (!(*e & P)) {
        uint64_t pos = v->off + (at - v->from);
        if (v->file && pos >= ((v->file->data.len + PAGE - 1) & ~(PAGE - 1))) return false; // behind the end of the file
        uint8_t* p = pageNew(false);
        if (!p) return false;
        size_t n = 0;
        if (v->file && pos < v->file->data.len) { n = v->file->data.len - pos; if (n > PAGE) n = PAGE; memcpy(p, v->file->data.data + pos, n); }
        if (!n) wipe(p); else if (n < PAGE) memset(p + n, 0, PAGE - n);
        asm volatile("" : : : "memory");    // first the content, then the way to it
        *e = reinterpret_cast<uint64_t>(p) | P | US | (v->prot & PROT_WRITE ? RW : 0) | (v->prot & PROT_EXEC ? 0 : NX);
        s->pages++;
        return true;
    }
    alone(s);
    if (want & PROT_WRITE && !(*e & RW)) { // shared after a fork until now
        uint8_t* p = reinterpret_cast<uint8_t*>(*e & ADDR);
        if (refsOf(p) > 1 && !v->shared) {
            uint8_t* own = pageNew(false);
            if (!own) return false;
            copyPage(own, p);
            pageDrop(p);
            *e = reinterpret_cast<uint64_t>(own) | (*e & ~ADDR);
        }
        *e |= RW;
    }
    *e |= US;
    if (v->prot & PROT_EXEC) *e &= ~NX;
    flushOne(at);
    return true;
}

Space* spaceFork(Space* s) {
    Space* n = spaceNew();
    if (!n) return nullptr;
    n->brk0 = s->brk0; n->brk = s->brk;
    alone(s);
    bool ok = true;
    Vma** end = &n->vmas;
    for (Vma* v = s->vmas; v && ok; v = v->next) {
        Vma* c = static_cast<Vma*>(kmalloc(sizeof(Vma)));
        if (!c) { ok = false; break; }
        *c = *v;
        c->next = nullptr;
        if (c->file) FileSystem::hold(c->file);
        *end = c; end = &c->next;
        eachPage(s, v->from, v->to, [&](uint64_t& e, uint64_t at) {
            uint64_t* t = ok ? entryOf(n, at, true) : nullptr;
            if (!t) { ok = false; return; }
            if (!v->shared) e &= ~RW;
            *t = e;
            n->pages++;
            refsOf(reinterpret_cast<uint8_t*>(e & ADDR))++;
        });
    }
    flushAll();
    if (!ok) { spaceDrop(n); return nullptr; }
    return n;
}

// ---------------------------------------------------------------------------
// Mappings
// ---------------------------------------------------------------------------
static bool cutAt(Space* s, uint64_t at) { // no mapping crosses this address afterwards
    Vma* v = spaceAt(s, at);
    if (!v || v->from == at) return true;
    Vma* n = static_cast<Vma*>(kmalloc(sizeof(Vma)));
    if (!n) return false;
    *n = *v;
    if (n->file) FileSystem::hold(n->file);
    n->off += at - v->from;
    n->from = at;
    v->to = at;
    v->next = n;
    return true;
}
static void joinAll(Space* s, uint64_t near) { // neighbours of the same kind become one
    for (Vma* v = s->vmas; v && v->from <= near; ) {
        Vma* n = v->next;
        if (n && n->from == v->to && n->prot == v->prot && n->shared == v->shared && n->fixed == v->fixed && n->file == v->file && (!v->file || n->off == v->off + (v->to - v->from))) {
            v->to = n->to; v->next = n->next; freeVma(n);
        } else v = n;
    }
}
void spaceUnmap(Space* s, uint64_t from, uint64_t to) {
    if (!cutAt(s, from) || !cutAt(s, to)) return;
    alone(s);
    spaceSync(s, from, to);
    int n = 0;
    eachPage(s, from, to, [&](uint64_t& e, uint64_t at) { if (!(e & LENT)) s->pages--; letGo(s, e); e = 0; if (++n < 64) flushOne(at); });
    if (n >= 64) flushAll();
    for (Vma** at = &s->vmas; *at && (*at)->from < to;) { Vma* v = *at; if (v->from >= from) { *at = v->next; freeVma(v); } else at = &v->next; }
}
void spaceEmpty(Space* s, uint64_t from, uint64_t to) {
    alone(s);
    eachPage(s, from, to, [&](uint64_t& e, uint64_t) { if (!(e & LENT)) s->pages--; letGo(s, e); e = 0; });
    flushAll();
}
bool spaceShow(Space* s, uint64_t at, uint8_t* page) {
    if (spaceMap(s, at, PAGE, PROT_READ, true, false, nullptr, 0) < 0) return false;
    uint64_t* e = entryOf(s, at, true);
    if (!e) return false;
    refsOf(page)++;
    *e = reinterpret_cast<uint64_t>(page) | P | US | NX;
    s->pages++;
    return true;
}
uint64_t spaceLend(Space* s, uint64_t at, const uint8_t* d, size_t n) {
    const uint64_t from = reinterpret_cast<uint64_t>(d), off = from & (PAGE - 1), pages = (off + n + PAGE - 1) >> 12;
    if (!n || at & (PAGE - 1) || spaceMap(s, at, pages * PAGE, PROT_READ, true, false, nullptr, 0) < 0) return 0;
    for (uint64_t i = 0; i < pages; i++) {
        if (!(i & 4095)) taskSlice();
        uint64_t* e = entryOf(s, at + i * PAGE, true);
        if (!e) return 0;
        const uint64_t page = (from & ~(PAGE - 1)) + i * PAGE;
        if (page >= from && page + PAGE <= from + n) { *e = page | P | US | NX | LENT; continue; }
        uint8_t* own = pageNew(true); // the first and the last one hold other things too: a copy of our part
        if (!own) return 0;
        const uint64_t a = page < from ? from : page, b = page + PAGE > from + n ? from + n : page + PAGE;
        memcpy(own + (a - page), reinterpret_cast<const uint8_t*>(a), b - a);
        *e = reinterpret_cast<uint64_t>(own) | P | US | NX;
        s->pages++;
    }
    return at + off;
}
static uint64_t roomBelow(Space* s, uint64_t size) { // the highest free place
    const uint64_t top = 0x7FFF00000000ull;
    uint64_t best = 0, from = USER_LOW + (1ull << 40);
    for (Vma* v = s->vmas; v && v->from < top; v = v->next) { if (v->from >= from + size) best = v->from - size; if (v->to > from) from = v->to; }
    if (from + size <= top) best = top - size;
    return best;
}
static bool isFree(Space* s, uint64_t from, uint64_t to) { for (Vma* v = s->vmas; v && v->from < to; v = v->next) if (v->to > from) return false; return true; }
static bool insert(Space* s, const Vma& what) {
    Vma* v = static_cast<Vma*>(kmalloc(sizeof(Vma)));
    if (!v) return false;
    *v = what;
    if (v->file) FileSystem::hold(v->file);
    Vma** at = &s->vmas;
    while (*at && (*at)->from < v->from) at = &(*at)->next;
    v->next = *at;
    *at = v;
    return true;
}
int64_t spaceMap(Space* s, uint64_t at, uint64_t size, int prot, bool fixed, bool shared, Node* file, uint64_t off, bool readOnly) {
    size = (size + PAGE - 1) & ~(PAGE - 1);
    if (!size || size > 1ull << 45) return size ? -12 : -22;
    if (fixed) {
        if (at & (PAGE - 1) || at < USER_LOW || at + size > USER_TOP) return at < USER_LOW ? -1 : -22;
        spaceUnmap(s, at, at + size);
    } else {
        at &= ~(PAGE - 1);
        if (at < USER_LOW || at + size > USER_TOP || !isFree(s, at, at + size)) at = roomBelow(s, size);
        if (!at) return -12;
    }
    if (!insert(s, {at, at + size, static_cast<uint8_t>(prot), shared, readOnly, file, off, nullptr})) return -12;
    if (shared && !file && prot) for (uint64_t p = at; p < at + size; p += PAGE) if (!spaceFault(s, p, 0)) return -12; // a fork must find it there
    joinAll(s, at + size);
    return static_cast<int64_t>(at);
}
int spaceProtect(Space* s, uint64_t from, uint64_t to, int prot) {
    if (from < USER_LOW || to > USER_TOP || to < from) return -12;
    if (!cutAt(s, from) || !cutAt(s, to)) return -12;
    uint64_t at = from;
    if (prot & PROT_WRITE) for (Vma* v = s->vmas; v && v->from < to; v = v->next) if (v->from >= from && v->fixed) return -13;
    for (Vma* v = s->vmas; v && v->from < to; v = v->next) { if (v->from < from) continue; if (v->from != at) return -12; v->prot = static_cast<uint8_t>(prot); at = v->to; }
    if (at < to) return -12;
    int n = 0;
    alone(s);
    eachPage(s, from, to, [&](uint64_t& e, uint64_t a) {
        e &= ~(RW | US);
        e |= NX;
        if (prot) e |= US;
        if (prot & PROT_EXEC) e &= ~NX;
        if (prot & PROT_WRITE && refsOf(reinterpret_cast<uint8_t*>(e & ADDR)) == 1) e |= RW;
        if (++n < 64) flushOne(a);
    });
    if (n >= 64) flushAll();
    joinAll(s, to);
    return 0;
}
int64_t spaceMove(Space* s, uint64_t at, uint64_t old, uint64_t size, bool mayMove, uint64_t fixed) {
    old = (old + PAGE - 1) & ~(PAGE - 1);
    size = (size + PAGE - 1) & ~(PAGE - 1);
    Vma* v = spaceAt(s, at);
    if (at & (PAGE - 1) || !size) return -22;
    if (!v || at + old > v->to) return -14;
    if (size <= old && !fixed) { if (size < old) spaceUnmap(s, at + size, at + old); return static_cast<int64_t>(at); }
    if (!fixed && at + old == v->to && at + size <= USER_TOP && isFree(s, v->to, at + size)) { v->to = at + size; joinAll(s, v->to); return static_cast<int64_t>(at); }
    if (!mayMove) return -12;
    Vma like = *v;
    like.off += at - v->from;
    uint64_t to = fixed ? fixed : roomBelow(s, size);
    if (!to) return -12;
    if (fixed) spaceUnmap(s, to, to + size);
    like.from = to; like.to = to + size;
    if (!insert(s, like)) return -12;
    bool ok = true;
    alone(s);
    eachPage(s, at, at + (old < size ? old : size), [&](uint64_t& e, uint64_t a) { uint64_t* t = entryOf(s, to + (a - at), true); if (!t) { ok = false; return; } *t = e; e = 0; });
    flushAll();
    spaceUnmap(s, at, at + old);
    return ok ? static_cast<int64_t>(to) : -12;
}
void spaceSync(Space* s, uint64_t from, uint64_t to) {
    for (Vma* v = s->vmas; v && v->from < to; v = v->next) {
        if (!v->shared || !v->file || v->to <= from) continue;
        alone(s);
        Node* f = v->file;
        uint64_t a = v->from > from ? v->from : from, b = v->to < to ? v->to : to;
        eachPage(s, a, b, [&](uint64_t& e, uint64_t at) {
            uint64_t pos = v->off + (at - v->from);
            if (!(e & DIRTY) || pos >= f->data.len) return;
            size_t n = f->data.len - pos;
            FileSystem::changed(f);
            memcpy(f->data.data + pos, reinterpret_cast<void*>(e & ADDR), n < PAGE ? n : PAGE);
            e &= ~DIRTY;
            flushOne(at);
        });
    }
}

// ---------------------------------------------------------------------------
// Bytes between a program and the kernel
// ---------------------------------------------------------------------------
uint8_t* userByte(Space* s, uint64_t at, bool write) {
    if (at < USER_LOW || at >= USER_TOP) return nullptr;
    for (int i = 0; i < 2; i++) {
        uint64_t* e = entryOf(s, at, false);
        if (e && (*e & (P | US)) == (P | US) && (!write || *e & RW)) { if (write) *e |= DIRTY; return reinterpret_cast<uint8_t*>((*e & ADDR) + (at & (PAGE - 1))); }
        if (!spaceFault(s, at, write ? PROT_WRITE : 0)) return nullptr;
    }
    return nullptr;
}
bool copyIn(Space* s, void* to, uint64_t from, size_t n) {
    for (uint8_t* d = static_cast<uint8_t*>(to); n;) {
        size_t k = PAGE - (from & (PAGE - 1));
        if (k > n) k = n;
        const uint8_t* p = userByte(s, from, false);
        if (!p) return false;
        memcpy(d, p, k);
        d += k; from += k; n -= k;
    }
    return true;
}
bool copyOut(Space* s, uint64_t to, const void* from, size_t n) {
    for (const uint8_t* d = static_cast<const uint8_t*>(from); n;) {
        size_t k = PAGE - (to & (PAGE - 1));
        if (k > n) k = n;
        uint8_t* p = userByte(s, to, true);
        if (!p) return false;
        memcpy(p, d, k);
        d += k; to += k; n -= k;
    }
    return true;
}
bool textIn(Space* s, char* to, uint64_t from, size_t cap) {
    for (size_t i = 0; i < cap;) {
        const uint8_t* p = userByte(s, from + i, false);
        if (!p) return false;
        for (size_t k = PAGE - ((from + i) & (PAGE - 1)); k && i < cap; k--) { to[i] = static_cast<char>(*p); if (!*p++) return true; i++; }
    }
    return false;
}
#endif
