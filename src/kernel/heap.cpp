#include <heap.hpp>
#include <task.hpp>
#include <string.hpp>

struct Block {
    size_t size;     // payload bytes
    Block* prev;     // neighbour in memory
    uint32_t used;
    uint32_t magic;
    uint32_t high;   // above 4 GiB
    uint8_t pad[sizeof(void*) == 8 ? 4 : 12];
};
static_assert(sizeof(Block) % 16 == 0, "heap payloads must stay 16-byte aligned");
static const uint32_t MAGIC = 0x48414b4f;

static const uint32_t LAST = 0x454e4431;   // closes a region; never free

// Firmware leaves its memory in pieces: each is a region of its own. Those below
// 4 GiB can be reached by every device; the others are for everything else.
static bool g_high = false;
static HeapStats g_stats = {};

// Free blocks hang in lists by size: 8 for every power of two, so that finding one
// takes the same few steps however many there are. Their links lie in the payload.
struct Links { Block *next, *prev; };
static const int LISTS = sizeof(size_t) * 8 * 8;
static struct { Block* first[LISTS]; uint32_t filled[LISTS / 32]; } g_free[2]; // below 4 GiB, above

static uint8_t* payload(Block* b) { return reinterpret_cast<uint8_t*>(b + 1); }
static Block* nextOf(Block* b) {
    Block* n = reinterpret_cast<Block*>(payload(b) + b->size);
    return n->magic == LAST ? nullptr : n;
}

static Links* links(Block* b) { return reinterpret_cast<Links*>(payload(b)); }
static int listOf(size_t size) { // the list a block of this size hangs in
    int top = static_cast<int>(sizeof(size_t) * 8) - 1 - (sizeof(size_t) == 8 ? __builtin_clzll(size) : __builtin_clz(static_cast<uint32_t>(size)));
    return top * 8 + static_cast<int>(size >> (top - 3) & 7);
}
static void hang(Block* b) {
    auto& f = g_free[b->high];
    int i = listOf(b->size);
    *links(b) = {f.first[i], nullptr};
    if (f.first[i]) links(f.first[i])->prev = b;
    f.first[i] = b;
    f.filled[i >> 5] |= 1u << (i & 31);
}
static void unhang(Block* b) {
    auto& f = g_free[b->high];
    int i = listOf(b->size);
    Links* l = links(b);
    if (l->prev) links(l->prev)->next = l->next; else f.first[i] = l->next;
    if (l->next) links(l->next)->prev = l->prev;
    if (!f.first[i]) f.filled[i >> 5] &= ~(1u << (i & 31));
}

void heapInit(bool high, uintptr_t start, uintptr_t end) {
    start = (start + 15) & ~static_cast<uintptr_t>(15);
    end &= ~static_cast<uintptr_t>(15);
    if (end <= start + 4096) return;
    Block* first = reinterpret_cast<Block*>(start);
    Block* last = reinterpret_cast<Block*>(end) - 1;
    *first = Block();
    first->size = static_cast<size_t>(reinterpret_cast<uint8_t*>(last) - payload(first));
    first->magic = MAGIC;
    first->high = high;
    *last = Block();
    last->used = 1;
    last->magic = LAST;
    hang(first);
    if (high) g_high = true;
    g_stats.total += end - start;
}

// Cut the tail off b if it is worth a block of its own.
static void split(Block* b, size_t size) {
    if (b->size < size + sizeof(Block) + 32) return;
    Block* after = nextOf(b);
    Block* rest = reinterpret_cast<Block*>(payload(b) + size);
    *rest = Block();
    rest->size = b->size - size - sizeof(Block);
    rest->prev = b;
    rest->magic = MAGIC;
    rest->high = b->high;
    b->size = size;
    if (after) after->prev = rest;
    if (after && !after->used) { // only when a block in use shrinks
        unhang(after);
        rest->size += sizeof(Block) + after->size;
        after->magic = 0;
        if (Block* n = nextOf(rest)) n->prev = rest;
    }
    hang(rest);
}

#if defined(CAGE) // in the browser's own program (src/cage) memory comes when it is first touched
bool cageRoom(size_t size);
void cageGiveBack(uintptr_t from, uintptr_t to);
#endif
struct Alone { Alone() { g_noSwitch++; } ~Alone() { g_noSwitch--; } }; // the timer may interrupt a TaskOpen anywhere, but not in here
static void* take(bool high, size_t size) {
    Alone alone;
    if (size > g_stats.total) return nullptr;
#if defined(CAGE)
    if (!cageRoom(size)) return nullptr;
#endif
    size = (size + 15) & ~static_cast<size_t>(15);
    if (size == 0) size = 16;
    auto& f = g_free[high];
    int at = listOf(size);
    Block* b = nullptr;
    int tries = 0;
    for (Block* k = f.first[at]; k && tries < 8 && !b; k = links(k)->next, tries++) if (k->size >= size) b = k;
    for (int i = at + 1; i < LISTS && !b;) { // everything in the lists above is large enough
        uint32_t bits = f.filled[i >> 5] >> (i & 31);
        if (bits) b = f.first[i + __builtin_ctz(bits)]; else i = (i | 31) + 1;
    }
    for (Block* k = f.first[at]; k && !b; k = links(k)->next) if (k->size >= size) b = k;
    if (!b) return nullptr;
    unhang(b);
    b->used = 1;
    split(b, size);
    g_stats.used += b->size + sizeof(Block);
    g_stats.blocks++;
    if (g_stats.used > g_stats.peak) g_stats.peak = g_stats.used;
    return payload(b);
}

void* kmalloc(size_t size) { return take(false, size); }
void* kmallocAny(size_t size) {
    void* p = g_high ? take(true, size) : nullptr;
    return p ? p : take(false, size);
}

static void joinNext(Block* b) { // the next one is free and hangs nowhere any more
    Block* n = nextOf(b);
    b->size += sizeof(Block) + n->size;
    n->magic = 0;
    if (Block* after = nextOf(b)) after->prev = b;
}
void kfree(void* p) {
    if (!p) return;
    Alone alone;
    Block* b = static_cast<Block*>(p) - 1;
    if (b->magic != MAGIC || !b->used) return; // not ours, or freed twice
    b->used = 0;
    g_stats.used -= b->size + sizeof(Block);
    g_stats.blocks--;
    Block* n = nextOf(b);
    if (n && !n->used) { unhang(n); joinNext(b); }
#if defined(CAGE)
    const size_t big = b->size;
#endif
    if (b->prev && !b->prev->used) { b = b->prev; unhang(b); joinNext(b); }
    hang(b);
#if defined(CAGE)
    if (big >= 2u << 20) cageGiveBack(reinterpret_cast<uintptr_t>(links(b) + 1), reinterpret_cast<uintptr_t>(payload(b)) + b->size);
#endif
}

void* kmallocAligned(size_t size, size_t align) {
    Alone alone;
    if (size > g_stats.total) return nullptr;
    size = (size + 15) & ~static_cast<size_t>(15);
    if (!size) size = 16;
    uint8_t* p = static_cast<uint8_t*>(kmallocAny(size + 2 * align));
    if (!p) return nullptr;
    uint8_t* at = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(p) + align - 1) & ~(static_cast<uintptr_t>(align) - 1));
    while (at != p && at - p < 256) at += align;    // what is in front becomes a block of its own
    Block* b = reinterpret_cast<Block*>(p) - 1;
    const size_t was = b->size + sizeof(Block);
    if (at != p) {
        split(b, static_cast<size_t>(at - p) - sizeof(Block));
        Block* mine = nextOf(b);
        unhang(mine);
        mine->used = 1;
        b->used = 0;
        if (b->prev && !b->prev->used) { Block* front = b->prev; unhang(front); joinNext(front); b = front; }
        hang(b);
        b = mine;
    }
    split(b, size);
    g_stats.used -= was - (b->size + sizeof(Block));
    return payload(b);
}

void* krealloc(void* p, size_t size) {
    if (!p) return kmalloc(size);
    Block* b = static_cast<Block*>(p) - 1;
    if (b->magic != MAGIC || !b->used) return nullptr;
    if (size <= b->size) return p;
    if (size > g_stats.total) return nullptr;
    g_noSwitch++;
    Block* n = nextOf(b);
    size_t old = b->size;
    if (n && !n->used && b->size + sizeof(Block) + n->size >= size) { // it can grow where it is
        unhang(n);
        joinNext(b);
        split(b, (size + 15) & ~static_cast<size_t>(15));
        g_stats.used += b->size - old;
        if (g_stats.used > g_stats.peak) g_stats.peak = g_stats.used;
        g_noSwitch--;
        return p;
    }
    g_noSwitch--;
    void* q = b->high ? kmallocAny(size) : kmalloc(size);
    if (!q) return nullptr;
    memcpy(q, p, b->size);
    kfree(p);
    return q;
}

void heapRest() { // in the browser's program: free memory goes back to the system
#if defined(CAGE)
    for (auto& f : g_free) for (Block* first : f.first) for (Block* b = first; b; b = links(b)->next)
        if (b->size >= 65536) cageGiveBack(reinterpret_cast<uintptr_t>(links(b) + 1), reinterpret_cast<uintptr_t>(payload(b)) + b->size);
#endif
}
HeapStats heapStats() { return g_stats; }
// One runaway command must not take everything.
size_t bigLimit() { size_t half = g_stats.total / 2; return half < 1u << 30 ? half : 1u << 30; }

bool Buffer::append(const void* bytes, size_t n) {
    if (n > limit || len > limit - n) return false;
    if (len + n + 1 > cap) {
        size_t want = cap ? cap : 256;
        while (want < len + n + 1) want *= 2;
        char* d = static_cast<char*>(data ? krealloc(data, want) : kmallocAny(want));
        if (!d) return false;
        data = d;
        cap = want;
    }
    memcpy(data + len, bytes, n);
    len += n;
    data[len] = '\0';
    return true;
}
bool Buffer::append(const char* text) { return append(text, strlen(text)); }

void* operator new(size_t size) { return kmalloc(size); }
void* operator new[](size_t size) { return kmalloc(size); }
void operator delete(void* p) noexcept { kfree(p); }
void operator delete[](void* p) noexcept { kfree(p); }
void operator delete(void* p, size_t) noexcept { kfree(p); }
void operator delete[](void* p, size_t) noexcept { kfree(p); }
