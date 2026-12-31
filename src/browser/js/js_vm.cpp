// The machine that runs JavaScript: memory, strings, objects, operators, and the
// interpreter. Memory is given back by marking what can still be reached; the machine's
// own stack is searched for anything that looks like a pointer, so C++ code can hold
// values in ordinary variables.
#include <js.hpp>
#include <stdarg.h>
#include <string.hpp>
#include <text.hpp>

// ---------------------------------------------------------------------------
// Memory
// ---------------------------------------------------------------------------
static const uint32_t PAGE = 64u << 10, SIZES[12] = {32, 48, 64, 80, 96, 112, 128, 160, 192, 256, 384, 512};
struct JsPage { JsPage* next; uint32_t size, count; uint8_t cls; };
static uint8_t* cellsOf(JsPage* p) { return reinterpret_cast<uint8_t*>(p) + 64; }
struct Chunk { void* raw; };

static uint32_t pageHash(uintptr_t a, uint32_t size) { return static_cast<uint32_t>(a >> 16) * 2654435761u & (size - 1); }
static bool addPage(Vm& vm, uint8_t* p) {
    if ((vm.pageCount + 1) * 2 > vm.pageTableSize) {
        uint32_t size = vm.pageTableSize ? vm.pageTableSize * 2 : 256;
        uint8_t** t = static_cast<uint8_t**>(kmallocAny(size * sizeof(uint8_t*)));
        if (!t) return false;
        memset(t, 0, size * sizeof(uint8_t*));
        for (uint32_t i = 0; i < vm.pageTableSize; i++) if (uint8_t* q = vm.pageTable[i]) { uint32_t h = pageHash(reinterpret_cast<uintptr_t>(q), size); while (t[h]) h = (h + 1) & (size - 1); t[h] = q; }
        kfree(vm.pageTable);
        vm.pageTable = t;
        vm.pageTableSize = size;
    }
    uint32_t h = pageHash(reinterpret_cast<uintptr_t>(p), vm.pageTableSize);
    while (vm.pageTable[h]) h = (h + 1) & (vm.pageTableSize - 1);
    vm.pageTable[h] = p;
    vm.pageCount++;
    return true;
}
struct Block { Block* next; };
static bool morePages(Vm& vm) { // 1 MiB at a time
    uint8_t* raw = static_cast<uint8_t*>(kmallocAligned(1u << 20, PAGE));
    if (!raw) return false;
    uint8_t* p = raw;
    for (int i = 0; i < 16; i++, p += PAGE) {
        if (!addPage(vm, p)) { if (!i) kfree(raw); return i > 0; }
        JsPage* g = reinterpret_cast<JsPage*>(p);
        g->next = vm.spare;
        g->size = i ? 0 : 1;            // 1: the raw block hangs here
        g->count = 0;
        *reinterpret_cast<void**>(p + 48) = i ? nullptr : raw;
        vm.spare = g;
    }
    return true;
}
static Cell* cellAt(const Vm& vm, uintptr_t a) { // the cell this address lies in, or null
    if (!vm.pageTableSize || a < PAGE) return nullptr;
    uintptr_t base = a & ~static_cast<uintptr_t>(PAGE - 1);
    uint32_t h = pageHash(base, vm.pageTableSize);
    while (vm.pageTable[h] && reinterpret_cast<uintptr_t>(vm.pageTable[h]) != base) h = (h + 1) & (vm.pageTableSize - 1);
    if (!vm.pageTable[h]) return nullptr;
    JsPage* p = reinterpret_cast<JsPage*>(base);
    if (!p->count || a < base + 64) return nullptr;
    uint32_t i = static_cast<uint32_t>(a - base - 64) / p->size;
    if (i >= p->count) return nullptr;
    Cell* c = reinterpret_cast<Cell*>(cellsOf(p) + i * p->size);
    return c->kind == C_FREE ? nullptr : c;
}
void jsHold(Vm& vm, int by) { vm.hold += by; }
static void* block(Vm& vm, size_t n) { // memory beside the cells; null with an exception
    void* p = vm.live + vm.bytes + n > vm.limit + (vm.limit >> 3) ? nullptr : kmallocAny(n);
    if (!p) { if (!vm.killed) jsThrow(vm, E_RANGE, "out of memory"); return nullptr; }
    vm.bytes += n;
    return p;
}
void* jsCell(Vm& vm, CellKind kind, size_t n) {
    if (vm.bytes > (vm.live > (16u << 20) ? vm.live : 16u << 20) && !vm.hold) jsCollect(vm);
    int k = 0;
    while (k < 12 && SIZES[k] < n) k++;
    if (k == 12) return nullptr; // cannot happen: larger things have blocks of their own
    if (!vm.freeCells[k]) {
        if (vm.live + vm.bytes > vm.limit && !vm.hold) jsCollect(vm);
        if (!vm.freeCells[k]) {
            bool full = vm.live + vm.bytes > vm.limit + (vm.limit >> 4);
            if (full || (!vm.spare && !morePages(vm))) {
                static uint64_t emergency[64];
                if (!vm.killed) { vm.killed = vm.thrown = true; vm.exc = UNDEF; } // there is not even room for an exception
                memset(emergency, 0, sizeof(emergency));
                Cell* c = reinterpret_cast<Cell*>(emergency);
                c->kind = kind;
                return c;
            }
            JsPage* p = vm.spare;
            vm.spare = p->next;
            p->next = vm.pages;
            vm.pages = p;
            p->size = SIZES[k]; p->cls = static_cast<uint8_t>(k);
            p->count = (PAGE - 64) / SIZES[k];
            uint8_t* at = cellsOf(p);
            for (uint32_t i = p->count; i-- > 0;) { Cell* c = reinterpret_cast<Cell*>(at + i * SIZES[k]); c->kind = C_FREE; *reinterpret_cast<Cell**>(c + 1) = vm.freeCells[k]; vm.freeCells[k] = c; }
        }
    }
    Cell* c = vm.freeCells[k];
    vm.freeCells[k] = *reinterpret_cast<Cell**>(c + 1);
    memset(static_cast<void*>(c), 0, SIZES[k]);
    c->kind = kind;
    vm.bytes += SIZES[k];
    return c;
}
void jsMark(Vm& vm, Cell* c) {
    if (!c || c->mark) return;
    c->mark = 1;
    if (vm.markN == vm.markCap) {
        uint32_t cap = vm.markCap ? vm.markCap * 2 : 4096;
        Cell** m = static_cast<Cell**>(krealloc(vm.marks, cap * sizeof(Cell*)));
        if (!m) { vm.lost = true; return; }
        vm.marks = m; vm.markCap = cap;
    }
    vm.marks[vm.markN++] = c;
}
void jsMark(Vm& vm, JsV v) { if (isCell(v)) jsMark(vm, static_cast<Cell*>(ptrOf(v))); }
static void markSafely(Vm& vm, JsV v) { if (isCell(v)) jsMark(vm, cellAt(vm, reinterpret_cast<uintptr_t>(ptrOf(v)))); } // of places that may hold old values
struct Entry; // of a Map
struct Entry : Cell { JsV key, v; Entry *next, *prev, *chain; }; // kind C_PAIR, a = 1; b = 1: deleted
static void children(Vm& vm, Cell* c) {
    switch (c->kind) {
        case C_STR: { Str* s = static_cast<Str*>(c); while (s->a & S_ROPE) { jsMark(vm, s->right); if (s->left->mark) return; s->left->mark = 1; s = s->left; } return; }
        case C_SYM: jsMark(vm, static_cast<Sym*>(c)->text); return;
        case C_PAIR:
            if (c->a) { Entry* e = static_cast<Entry*>(c); jsMark(vm, e->key); jsMark(vm, e->v); jsMark(vm, e->next); jsMark(vm, e->prev); return; }
            jsMark(vm, static_cast<Pair*>(c)->a); jsMark(vm, static_cast<Pair*>(c)->b);
            return;
        case C_ENV: { Env* e = static_cast<Env*>(c); jsMark(vm, e->up); if (e->v) for (uint32_t i = 0; i < e->n; i++) jsMark(vm, e->v[i]); return; }
        case C_CODE: {
            Code* k = static_cast<Code*>(c);
            for (uint32_t i = 0; i < k->constCount; i++) jsMark(vm, k->consts[i]);
            for (uint32_t i = 0; i < k->linkCount; i++) { jsMark(vm, k->links[i].name); jsMark(vm, k->links[i].from); jsMark(vm, k->links[i].there); }
            jsMark(vm, k->name); jsMark(vm, k->source);
            return;
        }
        case C_SOURCE: jsMark(vm, static_cast<Source*>(c)->module); return;
        case C_FRAME: {
            Gen* g = static_cast<Gen*>(c);
            jsMark(vm, g->code); jsMark(vm, g->func); jsMark(vm, g->env); jsMark(vm, g->self); jsMark(vm, g->target); jsMark(vm, g->promise); jsMark(vm, g->queue);
            if (g->area) for (uint32_t i = 0; i < g->areaN; i++) markSafely(vm, g->area[i]);
            for (int i = 0; i < g->argc && g->args; i++) jsMark(vm, g->args[i]);
            return;
        }
        case C_OBJ: {
            Obj* o = static_cast<Obj*>(c);
            jsMark(vm, o->proto);
            for (uint32_t i = 0; i < o->n; i++) { jsMark(vm, o->props[i].key); jsMark(vm, o->props[i].v); }
            for (uint32_t i = 0; i < o->elemN; i++) jsMark(vm, o->elems[i]);
            if (o->ex && o->ex->mark) o->ex->mark(vm, o);
            switch (o->a) {
                case O_FUNCTION: jsMark(vm, o->fn.code); jsMark(vm, o->fn.env); jsMark(vm, o->fn.home); jsMark(vm, o->fn.fields); return;
                case O_NATIVE: jsMark(vm, o->nat.data); jsMark(vm, o->nat.name); return;
                case O_BOUND: jsMark(vm, o->bound.f); jsMark(vm, o->bound.self); jsMark(vm, o->bound.args); return;
                case O_PLAIN: case O_ARRAY: case O_DATE: return;
                case O_WEAKREF: return;
                case O_WEAKMAP: case O_WEAKSET: return; // see jsCollect
                case O_REGEXP: jsMarkRegex(vm, o); return;
                case O_MAP: case O_SET: jsMark(vm, static_cast<Cell*>(o->host.q)); return; // the entries hang together
                case O_HOST: case O_BUFFER: jsMark(vm, o->host.v); jsMark(vm, o->host.w); return;
                default: for (JsV v : o->slot.s) jsMark(vm, v); return;
            }
        }
        default: return;
    }
}
static void drain(Vm& vm) { while (vm.markN) children(vm, vm.marks[--vm.markN]); }
__attribute__((noinline, no_sanitize("address"))) static void searchStack(Vm& vm) {
    uintptr_t here[8] = {};
    asm volatile("" : : "r"(here) : "memory");
    for (uintptr_t p = reinterpret_cast<uintptr_t>(here) & ~static_cast<uintptr_t>(sizeof(uintptr_t) - 1); p < vm.stackTop; p += sizeof(uintptr_t)) {
        uintptr_t v = *reinterpret_cast<uintptr_t*>(p);
#if defined(__x86_64__)
        if (v >> 48 >= TAG_CELL) v &= 0xFFFFFFFFFFFFull;
#endif
        if (Cell* c = cellAt(vm, v)) jsMark(vm, c);
    }
}
// Weak maps: host.p = Entry* table[], host.q = first entry, v = size of the table (int), w = count.
void jsWeakDrop(Vm& vm, Obj* map, bool (*dead)(Vm&, JsV key));
static bool isDead(Vm&, JsV key) { return isCell(key) && !static_cast<Cell*>(ptrOf(key))->mark; }
static void dropCell(Vm& vm, Cell* c) {
    switch (c->kind) {
        case C_STR: { Str* s = static_cast<Str*>(c); if (s->a & S_OWN) kfree(const_cast<void*>(s->p)); break; }
        case C_ENV: if (c->a) kfree(static_cast<Env*>(c)->v); break;
        case C_BIG: if (c->b) kfree(*reinterpret_cast<void**>(c + 1)); break;
        case C_CODE: { Code* k = static_cast<Code*>(c); kfree(k->ops); kfree(k->consts); kfree(k->handlers); kfree(k->positions); kfree(k->links); break; }
        case C_SOURCE: kfree(static_cast<Source*>(c)->text); kfree(static_cast<Source*>(c)->url); kfree(static_cast<Source*>(c)->starts); break;
        case C_FRAME: kfree(static_cast<Gen*>(c)->area); kfree(static_cast<Gen*>(c)->args); break;
        case C_OBJ: {
            Obj* o = static_cast<Obj*>(c);
            kfree(o->props); kfree(o->index); kfree(o->elems);
            if (o->ex && o->ex->drop) o->ex->drop(vm, o);
            if (o->a == O_REGEXP) jsDropRegex(o);
            if (o->a == O_MAP || o->a == O_SET || o->a == O_WEAKMAP || o->a == O_WEAKSET) kfree(o->host.p);
            break;
        }
        default: break;
    }
}
static size_t weightOf(Cell* c) { // of the blocks beside it
    switch (c->kind) {
        case C_STR: { Str* s = static_cast<Str*>(c); return s->a & S_OWN ? static_cast<size_t>(s->n) << (s->a & S_WIDE) : 0; }
        case C_ENV: return c->a ? c->n * 8u : 0;
        case C_CODE: { Code* k = static_cast<Code*>(c); return k->opCount + k->constCount * 8u + k->positionCount * 8u; }
        case C_SOURCE: return c->n;
        case C_FRAME: return static_cast<Gen*>(c)->areaN * 8u;
        case C_OBJ: { Obj* o = static_cast<Obj*>(c); return o->cap * sizeof(Prop) + o->indexSize * 4u + o->elemCap * 8u + (o->a == O_BUFFER ? reinterpret_cast<size_t>(o->host.q) : 0); }
        default: return 0;
    }
}
__attribute__((noinline)) void jsCollect(Vm& vm) {
    if (vm.hold) return;
#if defined(__x86_64__)
    void* regs[6]; // values the caller keeps in registers
    asm volatile("mov %%rbx, 0(%0)\n mov %%rbp, 8(%0)\n mov %%r12, 16(%0)\n mov %%r13, 24(%0)\n mov %%r14, 32(%0)\n mov %%r15, 40(%0)" : : "r"(regs) : "memory");
#else
    void* regs[4];
    asm volatile("mov %%ebx, 0(%0)\n mov %%esi, 4(%0)\n mov %%edi, 8(%0)\n mov %%ebp, 12(%0)" : : "r"(regs) : "memory");
#endif
    vm.markN = 0;
    vm.lost = false;
    for (void* r : regs) { uintptr_t v = reinterpret_cast<uintptr_t>(r);
#if defined(__x86_64__)
        if (v >> 48 >= TAG_CELL) v &= 0xFFFFFFFFFFFFull;
#endif
        if (Cell* c = cellAt(vm, v)) jsMark(vm, c); }
    searchStack(vm);
    for (JsV* p = vm.stack; p < vm.sp; p++) markSafely(vm, *p);
    jsMark(vm, vm.exc); jsMark(vm, vm.global); jsMark(vm, vm.lex); jsMark(vm, vm.privates); jsMark(vm, vm.symbols);
    for (Obj* o : vm.protos) jsMark(vm, o);
    for (int i = 0; i < vm.rootCount; i++) jsMark(vm, vm.roots[i]);
    for (Str** s = reinterpret_cast<Str**>(&vm.at); s < reinterpret_cast<Str**>(&vm.at + 1); s++) jsMark(vm, *s);
    for (Sym** s = reinterpret_cast<Sym**>(&vm.sym); s < reinterpret_cast<Sym**>(&vm.sym + 1); s++) jsMark(vm, *s);
    for (Frame* f = vm.frame; f; f = f->up) { jsMark(vm, f->code); jsMark(vm, f->func); }
    for (size_t i = vm.jobAt * sizeof(Job); i + sizeof(Job) <= vm.jobs.len; i += sizeof(Job)) for (JsV v : reinterpret_cast<Job*>(vm.jobs.data + i)->a) jsMark(vm, v);
    for (Keys* k = vm.keys; k; k = k->up) for (size_t i = 0; i + 8 <= k->len; i += 8) { JsV v; memcpy(&v, k->data + i, 8); jsMark(vm, v); }
    if (vm.mark) vm.mark(vm);
    for (;;) {
        drain(vm);
        bool more = false;
        if (vm.lost) { // the list of marked cells did not fit: look at all of them
            vm.lost = false;
            for (JsPage* p = vm.pages; p; p = p->next) for (uint32_t i = 0; i < p->count; i++) { Cell* c = reinterpret_cast<Cell*>(cellsOf(p) + i * p->size); if (c->kind != C_FREE && c->mark) { children(vm, c); drain(vm); } }
            more = true;
        }
        // A weak map keeps a value only as long as its key lives.
        for (JsPage* p = vm.pages; p; p = p->next) if (p->size >= sizeof(Obj)) for (uint32_t i = 0; i < p->count; i++) {
            Obj* o = reinterpret_cast<Obj*>(cellsOf(p) + i * p->size);
            if (o->kind != C_OBJ || !o->mark || (o->a != O_WEAKMAP && o->a != O_WEAKSET)) continue;
            for (Entry* e = static_cast<Entry*>(o->host.q); e; e = e->next) {
                if (!e->mark) e->mark = 1; // of the map alone
                if (!e->b && !isDead(vm, e->key) && isCell(e->v) && !static_cast<Cell*>(ptrOf(e->v))->mark) { jsMark(vm, e->v); more = true; }
            }
        }
        if (!more) break;
    }
    for (JsPage* p = vm.pages; p; p = p->next) if (p->size >= sizeof(Obj)) for (uint32_t i = 0; i < p->count; i++) {
        Obj* o = reinterpret_cast<Obj*>(cellsOf(p) + i * p->size);
        if (o->kind != C_OBJ || !o->mark) continue;
        if (o->a == O_WEAKMAP || o->a == O_WEAKSET) jsWeakDrop(vm, o, isDead);
        if (o->a == O_WEAKREF && isDead(vm, o->slot.s[0])) o->slot.s[0] = UNDEF;
    }
    // Names nobody uses
    for (uint32_t i = 0; i < vm.atomSize; i++) for (Str** s = &vm.atoms[i]; *s;) if ((*s)->mark) s = &(*s)->nextAtom; else { *s = (*s)->nextAtom; vm.atomCount--; }
    size_t live = 0;
    for (Cell*& c : vm.freeCells) c = nullptr;
    JsPage** at = &vm.pages;
    while (JsPage* p = *at) {
        Cell* list = vm.freeCells[p->cls];
        uint32_t used = 0;
        for (uint32_t i = p->count; i-- > 0;) {
            Cell* c = reinterpret_cast<Cell*>(cellsOf(p) + i * p->size);
            if (c->kind != C_FREE) { if (c->mark) { c->mark = 0; used++; live += p->size + weightOf(c); continue; } dropCell(vm, c); }
            c->kind = C_FREE;
            *reinterpret_cast<Cell**>(c + 1) = list;
            list = c;
        }
        if (used) { vm.freeCells[p->cls] = list; at = &p->next; }
        else { *at = p->next; p->next = vm.spare; p->count = 0; vm.spare = p; }
    }
    vm.live = live;
    vm.bytes = 0;
}
// Collects, and gives back what is empty: for a page that is at rest.
void jsTrim(Vm& vm) {
    if (vm.hold) return;
    jsCollect(vm);
    // 16 pages lie in one block of the heap, and the first of them knows it. It can go when all are empty.
    for (JsPage* p = vm.spare; p; p = p->next) p->cls = 0;
    bool any = false;
    for (JsPage* p = vm.spare; p; p = p->next) if (uint8_t* raw = *reinterpret_cast<uint8_t**>(reinterpret_cast<uint8_t*>(p) + 48)) {
        int empty = 0;
        for (int i = 0; i < 16; i++) empty += reinterpret_cast<JsPage*>(raw + static_cast<size_t>(i) * PAGE)->count == 0;
        if (empty == 16) { any = true; for (int i = 0; i < 16; i++) reinterpret_cast<JsPage*>(raw + static_cast<size_t>(i) * PAGE)->cls = 1; }
    }
    if (!any) return;
    JsPage* gone = nullptr;             // those that carry a block
    for (JsPage** at = &vm.spare; JsPage* p = *at;) {
        if (!p->cls) { at = &p->next; continue; }
        *at = p->next;
        if (*reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(p) + 48)) { p->next = gone; gone = p; }
        vm.pageCount--;
    }
    memset(vm.pageTable, 0, vm.pageTableSize * sizeof(uint8_t*));
    JsPage* const lists[2] = {vm.pages, vm.spare};
    for (JsPage* list : lists) for (JsPage* p = list; p; p = p->next) {
        uint32_t h = pageHash(reinterpret_cast<uintptr_t>(p), vm.pageTableSize);
        while (vm.pageTable[h]) h = (h + 1) & (vm.pageTableSize - 1);
        vm.pageTable[h] = reinterpret_cast<uint8_t*>(p);
    }
    while (gone) { JsPage* next = gone->next; kfree(*reinterpret_cast<void**>(reinterpret_cast<uint8_t*>(gone) + 48)); gone = next; }
}

// ---------------------------------------------------------------------------
// Strings
// ---------------------------------------------------------------------------
static Str* newStr(Vm& vm, uint32_t n, bool wide, void** to) {
    size_t bytes = static_cast<size_t>(n) << wide;
    static uint16_t nowhere[8];
    if (n > MOST_STRING) { jsThrow(vm, E_RANGE, "the string is too long"); *to = nowhere; return nullptr; }
    bool own = bytes > 512 - sizeof(Str);
    Str* s = static_cast<Str*>(jsCell(vm, C_STR, own ? sizeof(Str) : sizeof(Str) + bytes));
    s->index = NO_INDEX;
    if (own) {
        void* b = block(vm, bytes);
        if (!b) { s->p = nowhere; *to = nullptr; return nullptr; }
        s->p = b;
    } else s->p = s + 1;
    s->a = static_cast<uint8_t>((wide ? S_WIDE : 0) | (own ? S_OWN : 0));
    s->n = n;
    *to = const_cast<void*>(s->p);
    return s;
}
Str* jsNarrow(Vm& vm, const char* t, size_t n) {
    if (n == 0 && vm.at.empty) return vm.at.empty;
    if (n == 1 && vm.at.one[static_cast<uint8_t>(*t)]) return vm.at.one[static_cast<uint8_t>(*t)];
    void* to;
    Str* s = newStr(vm, n > MOST_STRING ? MOST_STRING + 1 : static_cast<uint32_t>(n), false, &to);
    if (!s) return vm.at.empty;
    memcpy(to, t, n);
    return s;
}
Str* jsWide(Vm& vm, const uint16_t* t, size_t n) {
    uint16_t all = 0;
    for (size_t i = 0; i < n; i++) all |= t[i];
    if (all < 256) {
        if (n == 0 && vm.at.empty) return vm.at.empty;
        if (n == 1 && vm.at.one[*t]) return vm.at.one[*t];
        void* to;
        Str* s = newStr(vm, n > MOST_STRING ? MOST_STRING + 1 : static_cast<uint32_t>(n), false, &to);
        if (!s) return vm.at.empty;
        for (size_t i = 0; i < n; i++) static_cast<uint8_t*>(to)[i] = static_cast<uint8_t>(t[i]);
        return s;
    }
    void* to;
    Str* s = newStr(vm, n > MOST_STRING ? MOST_STRING + 1 : static_cast<uint32_t>(n), true, &to);
    if (!s) return vm.at.empty;
    memcpy(to, t, n * 2);
    return s;
}
Str* jsUtf8(Vm& vm, const char* t, size_t n) {
    size_t i = 0;
    while (i < n && static_cast<uint8_t>(t[i]) < 0x80) i++;
    if (i == n) return jsNarrow(vm, t, n);
    Buffer b;
    b.limit = MOST_STRING * 2;
    uint16_t u[256];
    int k = 0;
    const char *p = t, *end = t + n;
    while (p < end) {
        uint8_t c = static_cast<uint8_t>(*p++);
        uint32_t v = c;
        if (c >= 0x80) {
            int more = c >= 0xF0 && c < 0xF5 ? 3 : c >= 0xE0 && c < 0xF0 ? 2 : c >= 0xC2 && c < 0xE0 ? 1 : 0;
            v = more ? c & (0x3F >> more) : 0xFFFD;
            for (int j = 0; j < more; j++) { if (p >= end || (*p & 0xC0) != 0x80) { v = 0xFFFD; break; } v = v << 6 | (*p++ & 0x3F); }
        }
        if (v > 0xFFFF) { v -= 0x10000; u[k++] = static_cast<uint16_t>(0xD800 + (v >> 10)); v = 0xDC00 + (v & 0x3FF); }
        u[k++] = static_cast<uint16_t>(v);
        if (k > 250) { b.append(u, static_cast<size_t>(k) * 2); k = 0; }
    }
    b.append(u, static_cast<size_t>(k) * 2);
    Str* s = jsWide(vm, reinterpret_cast<uint16_t*>(b.data), b.len / 2);
    b.release();
    return s;
}
const Str* jsFlat(Vm& vm, const Str* cs) { // a rope becomes one piece, in place
    Str* s = const_cast<Str*>(cs);
    if (!(s->a & S_ROPE)) return s;
    bool wide = s->a & S_WIDE;
    void* b = block(vm, static_cast<size_t>(s->n) << wide);
    if (!b) { s->a = 0; s->n = 0; s->p = vm.at.empty; return s; }
    // From the right, so that a += b over and over needs no memory.
    Str* todo[64];
    int depth = 0;
    uint32_t at = s->n;
    const Str* k = s;
    for (;;) {
        while (k->a & S_ROPE) {
            if (depth == 64) { k = jsFlat(vm, k); break; }
            todo[depth++] = k->left;
            k = k->right;
        }
        at -= k->n;
        if (!wide) memcpy(static_cast<uint8_t*>(b) + at, k->p, k->n);
        else if (k->a & S_WIDE) memcpy(static_cast<uint16_t*>(b) + at, k->p, k->n * 2u);
        else for (uint32_t i = 0; i < k->n; i++) static_cast<uint16_t*>(b)[at + i] = k->narrow()[i];
        if (!depth) break;
        k = todo[--depth];
    }
    s->a = static_cast<uint8_t>((s->a & S_WIDE) | S_OWN);
    s->p = b;
    s->nextAtom = nullptr;
    return s;
}
Str* jsConcat(Vm& vm, Str* a, Str* b) {
    if (!a->n) return b;
    if (!b->n) return a;
    uint64_t n = static_cast<uint64_t>(a->n) + b->n;
    if (n > MOST_STRING) { jsThrow(vm, E_RANGE, "the string is too long"); return vm.at.empty; }
    bool wide = (a->a | b->a) & S_WIDE;
    if (n < 48 && !((a->a | b->a) & S_ROPE)) {
        void* to;
        Str* s = newStr(vm, static_cast<uint32_t>(n), wide, &to);
        if (!s) return vm.at.empty;
        if (!wide) { memcpy(to, a->p, a->n); memcpy(static_cast<uint8_t*>(to) + a->n, b->p, b->n); }
        else { uint16_t* u = static_cast<uint16_t*>(to); for (uint32_t i = 0; i < a->n; i++) u[i] = a->at(i); for (uint32_t i = 0; i < b->n; i++) u[a->n + i] = b->at(i); }
        return s;
    }
    Str* s = static_cast<Str*>(jsCell(vm, C_STR, sizeof(Str)));
    s->a = static_cast<uint8_t>(S_ROPE | (wide ? S_WIDE : 0));
    s->index = NO_INDEX;
    s->n = static_cast<uint32_t>(n);
    s->left = a; s->right = b;
    return s;
}
Str* jsSlice(Vm& vm, Str* s, uint32_t from, uint32_t to) {
    if (to > s->n) to = s->n;
    if (from >= to) return vm.at.empty;
    if (from == 0 && to == s->n) return s;
    jsFlat(vm, s);
    return s->a & S_WIDE ? jsWide(vm, s->wide() + from, to - from) : jsNarrow(vm, reinterpret_cast<const char*>(s->narrow()) + from, to - from);
}
static uint32_t hashOf(const Str* s) {
    uint32_t h = 2166136261u;
    if (s->a & S_WIDE) for (uint32_t i = 0; i < s->n; i++) h = (h ^ s->wide()[i]) * 16777619u;
    else for (uint32_t i = 0; i < s->n; i++) h = (h ^ s->narrow()[i]) * 16777619u;
    return h ^ h >> 15;
}
static bool sameText(const Str* a, const Str* b) {
    if (a->n != b->n) return false;
    if ((a->a & S_WIDE) == (b->a & S_WIDE)) return memcmp(a->p, b->p, static_cast<size_t>(a->n) << (a->a & S_WIDE)) == 0;
    for (uint32_t i = 0; i < a->n; i++) if (a->at(i) != b->at(i)) return false;
    return true;
}
bool jsEqual(Vm& vm, const Str* a, const Str* b) { if (a == b) return true; if (a->n != b->n || (a->a & b->a & S_ATOM)) return false; return sameText(jsFlat(vm, a), jsFlat(vm, b)); }
int jsCompare(const Str* a, const Str* b) {
    uint32_t n = a->n < b->n ? a->n : b->n;
    for (uint32_t i = 0; i < n; i++) if (a->at(i) != b->at(i)) return a->at(i) < b->at(i) ? -1 : 1;
    return a->n < b->n ? -1 : a->n > b->n;
}
Str* jsAtom(Vm& vm, Str* s) {
    if (!s || s->a & S_ATOM) return s;
    jsFlat(vm, s);
    if (!s->hash) s->hash = hashOf(s);
    if (vm.atomCount >= vm.atomSize) {
        uint32_t size = vm.atomSize ? vm.atomSize * 2 : 2048;
        Str** t = static_cast<Str**>(kmallocAny(size * sizeof(Str*)));
        if (t) {
            memset(t, 0, size * sizeof(Str*));
            for (uint32_t i = 0; i < vm.atomSize; i++) for (Str *k = vm.atoms[i], *next; k; k = next) { next = k->nextAtom; k->nextAtom = t[k->hash & (size - 1)]; t[k->hash & (size - 1)] = k; }
            kfree(vm.atoms);
            vm.atoms = t; vm.atomSize = size;
        } else if (!vm.atomSize) return s;
    }
    Str** at = &vm.atoms[s->hash & (vm.atomSize - 1)];
    for (Str* k = *at; k; k = k->nextAtom) if (k->hash == s->hash && sameText(k, s)) return k;
    s->a |= S_ATOM;
    s->nextAtom = *at;
    *at = s;
    vm.atomCount++;
    if (s->n && s->n <= 10 && !(s->a & S_WIDE)) { // 0, 1, ... 2147483646 as written
        const uint8_t* t = s->narrow();
        uint64_t v = 0;
        uint32_t i = 0;
        for (; i < s->n && t[i] >= '0' && t[i] <= '9'; i++) v = v * 10 + (t[i] - '0');
        if (i == s->n && v < 0x7FFFFFFF && (t[0] != '0' || s->n == 1)) s->index = static_cast<uint32_t>(v);
    }
    return s;
}
Str* jsAtom(Vm& vm, const char* t) { return jsAtom(vm, jsNarrow(vm, t, strlen(t))); }
Sym* jsSymbol(Vm& vm, Str* text, uint8_t kind) { Sym* s = static_cast<Sym*>(jsCell(vm, C_SYM, sizeof(Sym))); s->text = text; s->a = kind; return s; }
void jsAddText(const Str* s, Buffer& out) {
    if (s->a & S_ROPE) return;
    char t[8];
    for (uint32_t i = 0; i < s->n;) {
        if (!(s->a & S_WIDE)) { uint32_t k = i; while (k < s->n && s->narrow()[k] < 0x80) k++; if (k > i) { out.append(s->narrow() + i, k - i); i = k; continue; } }
        uint32_t c = s->at(i++);
        if (c >= 0xD800 && c < 0xDC00 && i < s->n && s->at(i) >= 0xDC00 && s->at(i) < 0xE000) c = 0x10000 + ((c - 0xD800) << 10) + (s->at(i++) - 0xDC00);
        else if (c >= 0xD800 && c < 0xE000) c = 0xFFFD;
        int n = 0;
        if (c < 0x80) t[n++] = static_cast<char>(c);
        else if (c < 0x800) { t[n++] = static_cast<char>(0xC0 | c >> 6); t[n++] = static_cast<char>(0x80 | (c & 63)); }
        else if (c < 0x10000) { t[n++] = static_cast<char>(0xE0 | c >> 12); t[n++] = static_cast<char>(0x80 | (c >> 6 & 63)); t[n++] = static_cast<char>(0x80 | (c & 63)); }
        else { t[n++] = static_cast<char>(0xF0 | c >> 18); t[n++] = static_cast<char>(0x80 | (c >> 12 & 63)); t[n++] = static_cast<char>(0x80 | (c >> 6 & 63)); t[n++] = static_cast<char>(0x80 | (c & 63)); }
        out.append(t, static_cast<size_t>(n));
    }
}
void jsText(Vm& vm, JsV v, Buffer& out) {
    bool thrown = vm.thrown;
    JsV exc = vm.exc;
    vm.thrown = false;
    if (isSym(v)) { out.append("Symbol("); if (symOf(v)->text) jsAddText(jsFlat(vm, symOf(v)->text), out); out.append(")"); }
    else { Str* s = jsString(vm, v); if (!vm.thrown) jsAddText(jsFlat(vm, s), out); else out.append("(an object without text)"); }
    vm.thrown = thrown;
    vm.exc = exc;
}

// ---------------------------------------------------------------------------
// Exceptions
// ---------------------------------------------------------------------------
static void place(const Code* c, const uint8_t* pc, uint32_t* line, uint32_t* col) {
    uint32_t at = static_cast<uint32_t>(pc - c->ops), pos = c->from;
    uint32_t lo = 0, hi = c->positionCount;
    while (lo < hi) { uint32_t m = (lo + hi) / 2; if (c->positions[m].at <= at) { pos = c->positions[m].pos; lo = m + 1; } else hi = m; }
    *line = c->source->line; *col = 1;
    Source* s = c->source;
    if (pos > s->n) pos = s->n;
    if (!s->starts) { // where the lines begin; some pages make thousands of errors
        uint32_t count = 1;
        for (uint32_t i = 0; i < s->n; i++) count += s->text[i] == '\n';
        s->starts = static_cast<uint32_t*>(kmallocAny(count * 4));
        if (!s->starts) return;
        s->lines = 1; s->starts[0] = 0;
        for (uint32_t i = 0; i < s->n; i++) if (s->text[i] == '\n') s->starts[s->lines++] = i + 1;
    }
    lo = 0; hi = s->lines;
    while (hi - lo > 1) { uint32_t m = (lo + hi) / 2; if (s->starts[m] <= pos) lo = m; else hi = m; }
    *line += lo; *col = pos - s->starts[lo] + 1;
}
static void addTrace(Vm& vm, Obj* e, Str* head) {
    Buffer b;
    if (head) jsAddText(jsFlat(vm, head), b);
    int n = 0;
    for (Frame* f = vm.frame; f && n < 10; f = f->up, n++) {
        uint32_t line, col;
        place(f->code, f->pc, &line, &col);
        b.append("\n    at ");
        if (f->code->name) { jsAddText(jsFlat(vm, f->code->name), b); b.append(" ("); }
        appendFormat(b, "%s:%u:%u", f->code->source->url ? f->code->source->url : "<script>", line, col);
        if (f->code->name) b.append(")");
    }
    jsDefine(vm, e, of(vm.at.stack_), of(jsUtf8(vm, b.text(), b.len)), P_METHOD);
    b.release();
}
void jsNewTrace(Vm& vm, Obj* e) { // for Error(...)
    bool was = vm.thrown;
    Str* s = jsString(vm, of(e));
    if (vm.thrown && !was) { jsTake(vm); s = nullptr; }
    addTrace(vm, e, s);
}
JsV jsThrow(Vm& vm, int kind, const char* format, ...) {
    if (vm.killed) { vm.thrown = true; return UNDEF; }
    char text[400];
    va_list args;
    va_start(args, format);
    formatTextV(text, sizeof(text), format, args);
    va_end(args);
    static const Proto P[] = {PR_ERROR, PR_TYPEERROR, PR_RANGEERROR, PR_SYNTAXERROR, PR_REFERENCEERROR, PR_URIERROR, PR_EVALERROR};
    static const char* const NAME[] = {"Error: ", "TypeError: ", "RangeError: ", "SyntaxError: ", "ReferenceError: ", "URIError: ", "EvalError: "};
    vm.hold++;
    Obj* e = jsObject(vm, vm.protos[P[kind]], O_ERROR);
    Str* m = jsUtf8(vm, text, strlen(text));
    jsDefine(vm, e, of(vm.at.message_), of(m), P_METHOD);
    addTrace(vm, e, jsConcat(vm, jsNarrow(vm, NAME[kind], strlen(NAME[kind])), m));
    vm.hold--;
    vm.exc = of(e);
    vm.thrown = true;
    return UNDEF;
}
void jsSyntaxAt(Vm& vm, Source* s, uint32_t pos) {
    if (!vm.thrown || !isObj(vm.exc)) return;
    uint32_t line = s->line, col = 1;
    for (uint32_t i = 0; i < pos && i < s->n; i++) if (s->text[i] == '\n') { line++; col = 1; } else col++;
    char t[300];
    formatText(t, sizeof(t), "%s:%u:%u", s->url ? s->url : "<script>", line, col);
    jsDefine(vm, objOf(vm.exc), of(vm.at.stack_), of(jsConcat(vm, jsConcat(vm, jsString(vm, jsGet(vm, vm.exc, of(vm.at.message_))), jsNarrow(vm, "\n    at ", 8)), jsUtf8(vm, t, strlen(t)))), P_METHOD);
}
JsV jsTake(Vm& vm) { JsV e = vm.exc; vm.exc = UNDEF; vm.thrown = false; return e; }

// ---------------------------------------------------------------------------
// Properties
// ---------------------------------------------------------------------------
static uint32_t keyHash(JsV k) { return static_cast<uint32_t>((k.u ^ k.u >> 32) >> (isInt(k) ? 0 : 4)) * 2654435769u; }
static Prop* findProp(const Obj* o, JsV key) {
    if (!o->index) { for (uint32_t i = 0; i < o->n; i++) if (o->props[i].key == key) return &o->props[i]; return nullptr; }
    uint32_t mask = o->indexSize - 1, h = keyHash(key) >> 8 & mask;
    while (uint32_t i = o->index[h]) { if (o->props[i - 1].key == key) return &o->props[i - 1]; h = (h + 1) & mask; }
    return nullptr;
}
static void reindex(Obj* o) {
    memset(o->index, 0, o->indexSize * 4);
    for (uint32_t i = 0; i < o->n; i++) if (o->props[i].key != HOLE) { uint32_t h = keyHash(o->props[i].key) >> 8 & (o->indexSize - 1); while (o->index[h]) h = (h + 1) & (o->indexSize - 1); o->index[h] = i + 1; }
}
static Prop* addProp(Vm& vm, Obj* o, JsV key) {
    if (o->n == o->cap) {
        uint32_t gone = 0;
        for (uint32_t i = 0; i < o->n; i++) gone += o->props[i].key == HOLE;
        if (gone > o->n / 4) { // close the gaps
            uint32_t to = 0;
            for (uint32_t i = 0; i < o->n; i++) if (o->props[i].key != HOLE) o->props[to++] = o->props[i];
            o->n = to;
            if (o->index) reindex(o);
        } else {
            uint32_t cap = o->cap ? o->cap * 2 : 4;
            Prop* p = static_cast<Prop*>(block(vm, cap * sizeof(Prop)));
            if (!p) return nullptr;
            if (o->n) memcpy(p, o->props, o->n * sizeof(Prop));
            kfree(o->props);
            o->props = p; o->cap = cap;
            if (cap > 8) {
                uint32_t* t = static_cast<uint32_t*>(block(vm, cap * 2 * 4));
                if (!t) return nullptr;
                kfree(o->index);
                o->index = t; o->indexSize = cap * 2;
                reindex(o);
            }
        }
    }
    Prop* p = &o->props[o->n++];
    p->key = key; p->v = UNDEF; p->fl = P_ALL;
    if (o->index) { uint32_t h = keyHash(key) >> 8 & (o->indexSize - 1); while (o->index[h]) h = (h + 1) & (o->indexSize - 1); o->index[h] = o->n; }
    return p;
}
static void fillFunction(Vm& vm, Obj* f) { // OF_LAZY: length, name, prototype
    f->b &= static_cast<uint8_t>(~OF_LAZY);
    vm.hold++;
    if (f->a == O_NATIVE) {
        jsDefine(vm, f, of(vm.at.length_), ofInt(f->nat.length), P_CONFIG);
        jsDefine(vm, f, of(vm.at.name_), of(f->nat.name ? f->nat.name : vm.at.empty), P_CONFIG);
        vm.hold--;
        return;
    }
    Code* c = f->fn.code;
    jsDefine(vm, f, of(vm.at.length_), ofInt(c->length), P_CONFIG);
    if (!findProp(f, of(vm.at.name_))) jsDefine(vm, f, of(vm.at.name_), of(c->name ? c->name : vm.at.empty), P_CONFIG);
    if (c->flags & FN_GENERATOR) jsDefine(vm, f, of(vm.at.prototype_), of(jsObject(vm, vm.protos[c->flags & FN_ASYNC ? PR_ASYNCGENERATOR : PR_GENERATOR])), P_WRITE);
    else if (f->b & OF_NEW && !(c->flags & FN_CLASS)) {
        Obj* p = jsObject(vm);
        jsDefine(vm, p, of(vm.at.constructor_), of(f), P_METHOD);
        jsDefine(vm, f, of(vm.at.prototype_), of(p), P_WRITE);
    }
    vm.hold--;
}
static inline bool plainOwn(Vm& vm, Obj* o, JsV key, JsV* v, uint32_t* fl) { // stored ones
    if (isInt(key)) {
        uint32_t i = static_cast<uint32_t>(intOf(key));
        if (i < o->elemN && o->elems[i] != HOLE) { *v = o->elems[i]; *fl = o->b & OF_FROZEN ? 2u : o->b & OF_SEALED ? 3u : 7u; return true; }
        if (!o->n) return false;
    } else if (o->a == O_ARRAY && key == of(vm.at.length_)) { *v = o->arr.len <= 0x7FFFFFFF ? ofInt(static_cast<int32_t>(o->arr.len)) : ofDouble(o->arr.len); *fl = o->b & OF_FROZEN ? 0u : 1u; return true; }
    if (o->b & OF_LAZY && (key == of(vm.at.prototype_) || key == of(vm.at.name_) || key == of(vm.at.length_))) fillFunction(vm, o);
    Prop* p = findProp(o, key);
    if (!p) return false;
    *v = p->v; *fl = p->fl;
    return true;
}
bool jsOwn(Vm& vm, Obj* o, JsV key, Desc* d) {
    if (o->ex && o->ex->get && o->ex->get(vm, o, key, d)) return d->fl != 0xFFFFFFFF; // all ones: there is surely none
    JsV v; uint32_t fl;
    if (!plainOwn(vm, o, key, &v, &fl)) return false;
    d->fl = fl & P_ALL;
    d->v = d->get = d->set = UNDEF;
    if (fl & P_ACCESSOR) { Pair* p = static_cast<Pair*>(ptrOf(v)); d->get = p->a; d->set = p->b; d->has = P_HASGET | P_HASSET | P_ENUM | P_CONFIG; d->fl |= P_ACCESSOR; }
    else { d->v = v; d->has = P_HASVALUE | P_ALL; }
    return true;
}
JsV jsProxyGet(Vm& vm, Obj* o, JsV key, JsV receiver);
bool jsProxyPut(Vm& vm, Obj* o, JsV key, JsV v, JsV receiver);
bool jsProxyHas(Vm& vm, Obj* o, JsV key);
Obj* jsProxyProto(Vm& vm, Obj* o);
Obj* jsProtoOf(Vm& vm, Obj* o) { return o->a == O_PROXY ? jsProxyProto(vm, o) : o->proto; }
JsV jsGetFrom(Vm& vm, Obj* o, JsV key, JsV receiver) {
    for (int depth = 0; o; o = o->proto) {
        if (o->ex) {
            if (o->a == O_PROXY) return jsProxyGet(vm, o, key, receiver);
            Desc d;
            if (o->ex->get && o->ex->get(vm, o, key, &d)) { if (d.fl == 0xFFFFFFFF) return UNDEF; return d.fl & P_ACCESSOR ? callable(d.get) ? jsCall(vm, d.get, receiver) : UNDEF : d.v; }
            if (vm.thrown) return UNDEF;
        }
        JsV v; uint32_t fl;
        if (plainOwn(vm, o, key, &v, &fl)) {
            if (!(fl & P_ACCESSOR)) return v;
            Pair* p = static_cast<Pair*>(ptrOf(v));
            return p->a == UNDEF ? UNDEF : jsCall(vm, p->a, receiver);
        }
        if (++depth > 10000) break;
    }
    return UNDEF;
}
static Obj* protoOfValue(Vm& vm, JsV v) {
    if (isStr(v)) return vm.protos[PR_STRING];
    if (isNumber(v)) return vm.protos[PR_NUMBER];
    if (isBool(v)) return vm.protos[PR_BOOLEAN];
    if (isSym(v)) return vm.protos[PR_SYMBOL];
    if (isBig(v)) return vm.protos[PR_BIGINT];
    return nullptr;
}
static void keyText(Vm& vm, JsV key, char* out, uint32_t cap) { Buffer b; jsText(vm, key, b); copyText(out, cap, b.text()); b.release(); }
JsV jsGet(Vm& vm, JsV base, JsV key) {
    if (isObj(base)) {
        JsV v = jsGetFrom(vm, objOf(base), key, base);
        return v == UNDEF && objOf(base) == vm.global && vm.missing && !vm.thrown && !jsHas(vm, vm.global, key) ? vm.missing(vm, key) : v;
    }
    if (isStr(base)) {
        Str* s = strOf(base);
        if (isInt(key)) { uint32_t i = static_cast<uint32_t>(intOf(key)); if (i < s->n) { jsFlat(vm, s); uint16_t c = s->at(i); return of(c < 256 && vm.at.one[c] ? vm.at.one[c] : jsWide(vm, &c, 1)); } }
        else if (key == of(vm.at.length_)) return ofInt(static_cast<int32_t>(s->n));
    }
    Obj* p = protoOfValue(vm, base);
    if (!p) { char t[80]; keyText(vm, key, t, sizeof(t)); return jsThrow(vm, E_TYPE, "cannot read '%s' of %s", t, base == NUL ? "null" : "undefined"); }
    return jsGetFrom(vm, p, key, base);
}
JsV jsGet(Vm& vm, JsV base, const char* name) { return jsGet(vm, base, keyOf(jsAtom(vm, name))); }

static bool roomForElems(Vm& vm, Obj* o, uint32_t n) {
    if (n <= o->elemCap) return true;
    uint32_t cap = o->elemCap + (o->elemCap >> 1) + 4;
    if (cap < n) cap = n;
    JsV* e = static_cast<JsV*>(block(vm, static_cast<size_t>(cap) * 8));
    if (!e) return false;
    if (o->elemN) memcpy(e, o->elems, static_cast<size_t>(o->elemN) * 8);
    kfree(o->elems);
    o->elems = e; o->elemCap = cap;
    return true;
}
static bool putElem(Vm& vm, Obj* o, uint32_t i, JsV v) { // a new or existing one, plain
    if (i >= o->elemN) {
        bool far = false;
        if (i > o->elemN + 1024) { // flags 1, 2, 4 ... 2^30 as names would else take gigabytes
            uint32_t used = 0;
            for (uint32_t k = 0; k < o->elemN; k++) used += o->elems[k] != HOLE;
            far = i / 8 > used + 512;
        }
        if (far) { // far away: beside the names
            Prop* p = findProp(o, ofInt(static_cast<int32_t>(i)));
            if (!p) p = addProp(vm, o, ofInt(static_cast<int32_t>(i)));
            if (!p) return false;
            p->v = v; p->fl = P_ALL;
            if (o->a == O_ARRAY && i >= o->arr.len) o->arr.len = i + 1;
            return true;
        }
        if (!roomForElems(vm, o, i + 1)) return false;
        while (o->elemN < i) o->elems[o->elemN++] = HOLE;
        o->elemN = i + 1;
        if (o->a == O_ARRAY && i >= o->arr.len) o->arr.len = i + 1;
        if (o->n) if (Prop* p = findProp(o, ofInt(static_cast<int32_t>(i)))) p->key = HOLE; // cannot be both
        if (o->n && o->index) reindex(o);
    }
    o->elems[i] = v;
    return true;
}
bool jsSetLength(Vm& vm, Obj* a, uint32_t n) {
    if (n < a->elemN) a->elemN = n;
    if (n < a->arr.len && a->n) for (uint32_t i = 0; i < a->n; i++) if (isInt(a->props[i].key) && static_cast<uint32_t>(intOf(a->props[i].key)) >= n) a->props[i].key = HOLE;
    if (a->index) reindex(a);
    a->arr.len = n;
    (void)vm;
    return true;
}
bool jsDefine(Vm& vm, Obj* o, JsV key, JsV v, uint32_t fl) {
    if (o->b & OF_LAZY && !isInt(key)) fillFunction(vm, o);
    if (isInt(key)) {
        uint32_t i = static_cast<uint32_t>(intOf(key));
        if (fl == P_ALL && !(o->n && findProp(o, key))) return putElem(vm, o, i, v);
        if (i < o->elemN) o->elems[i] = HOLE;
        if (o->a == O_ARRAY && i >= o->arr.len) o->arr.len = i + 1;
    } else if (o->a == O_ARRAY && key == of(vm.at.length_)) return jsSetLength(vm, o, static_cast<uint32_t>(jsNumber(vm, v)));
    Prop* p = findProp(o, key);
    if (!p) p = addProp(vm, o, key);
    if (!p) return false;
    p->v = v; p->fl = fl;
    return true;
}
static bool isFixed(Obj* o) { return o->b & OF_FIXED; }
bool jsProxyDefine(Vm& vm, Obj* o, JsV key, const Desc& d);
bool jsDefineDesc(Vm& vm, Obj* o, JsV key, const Desc& d) {
    if (o->a == O_PROXY) return jsProxyDefine(vm, o, key, d);
    Desc was;
    if (o->ex && o->ex->put && !(d.has & (P_HASGET | P_HASSET)) ) { bool ok = true; if (o->ex->put(vm, o, key, d.v, &ok)) return ok; }
    bool have = jsOwn(vm, o, key, &was);
    if (vm.thrown) return false;
    uint32_t fl;
    if (!have) {
        if (isFixed(o)) return false;
        fl = d.fl & d.has & P_ALL;
        if (d.has & (P_HASGET | P_HASSET)) { Pair* p = static_cast<Pair*>(jsCell(vm, C_PAIR, sizeof(Pair))); p->a = d.has & P_HASGET ? d.get : UNDEF; p->b = d.has & P_HASSET ? d.set : UNDEF; return jsDefine(vm, o, key, tagged(TAG_CELL, reinterpret_cast<uintptr_t>(p)), (fl & ~P_WRITE) | P_ACCESSOR); }
        return jsDefine(vm, o, key, d.has & P_HASVALUE ? d.v : UNDEF, fl);
    }
    bool wasAcc = was.fl & P_ACCESSOR, acc = d.has & (P_HASGET | P_HASSET), val = d.has & (P_HASVALUE | P_WRITE);
    if (!(was.fl & P_CONFIG)) {
        if ((d.has & P_CONFIG && d.fl & P_CONFIG) || (d.has & P_ENUM && (d.fl & P_ENUM) != (was.fl & P_ENUM))) return false;
        if ((acc && !wasAcc) || (val && wasAcc)) return false;
        if (wasAcc) { if ((d.has & P_HASGET && d.get != was.get) || (d.has & P_HASSET && d.set != was.set)) return false; }
        else if (!(was.fl & P_WRITE) && ((d.has & P_WRITE && d.fl & P_WRITE) || (d.has & P_HASVALUE && !jsSame(d.v, was.v, false)))) return false;
    }
    if (o->a == O_ARRAY && key == of(vm.at.length_)) {
        if (d.has & P_HASVALUE) { double n = jsNumber(vm, d.v); if (n < 0 || n > 4294967295.0 || n != jsFloor(n)) { jsThrow(vm, E_RANGE, "invalid array length"); return false; } jsSetLength(vm, o, static_cast<uint32_t>(n)); }
        return true;
    }
    fl = (was.fl & P_ALL & ~d.has) | (d.fl & d.has & P_ALL);
    if (acc || (wasAcc && !val)) {
        Pair* p = static_cast<Pair*>(jsCell(vm, C_PAIR, sizeof(Pair)));
        p->a = d.has & P_HASGET ? d.get : wasAcc ? was.get : UNDEF;
        p->b = d.has & P_HASSET ? d.set : wasAcc ? was.set : UNDEF;
        return jsDefine(vm, o, key, tagged(TAG_CELL, reinterpret_cast<uintptr_t>(p)), (fl & ~P_WRITE) | P_ACCESSOR);
    }
    if (wasAcc && !(d.has & P_WRITE)) fl &= ~P_WRITE;
    return jsDefine(vm, o, key, d.has & P_HASVALUE ? d.v : wasAcc ? UNDEF : was.v, fl);
}
bool jsPutIn(Vm& vm, Obj* o, JsV key, JsV v, JsV receiver) {
    Obj* self = isObj(receiver) ? objOf(receiver) : nullptr;
    if (self == o && !o->ex && isInt(key)) { // the usual case of arrays
        uint32_t i = static_cast<uint32_t>(intOf(key));
        if (i < o->elemN && o->elems[i] != HOLE) { if (o->b & OF_FROZEN) return false; o->elems[i] = v; return true; }
    }
    for (Obj* k = o; k; k = k->proto) {
        if (k->ex) {
            if (k->a == O_PROXY) return jsProxyPut(vm, k, key, v, receiver);
            bool ok = true;
            if (k == self && k->ex->put && k->ex->put(vm, k, key, v, &ok)) return ok && !vm.thrown;
            Desc d;
            if (k->ex->get && k->ex->get(vm, k, key, &d)) { if (d.fl == 0xFFFFFFFF) return true; if (k != self || !(d.fl & P_WRITE)) { if (d.fl & P_ACCESSOR) { if (!callable(d.set)) return false; jsCall(vm, d.set, receiver, v); return !vm.thrown; } if (!(d.fl & P_WRITE)) return false; break; } }
            if (vm.thrown) return false;
        }
        JsV old; uint32_t fl;
        if (!plainOwn(vm, k, key, &old, &fl)) continue;
        if (fl & P_ACCESSOR) { JsV f = static_cast<Pair*>(ptrOf(old))->b; if (f == UNDEF) return false; jsCall(vm, f, receiver, v); return !vm.thrown; }
        if (!(fl & P_WRITE)) return false;
        if (k == self) {
            if (Prop* p = !isInt(key) || k->n ? findProp(k, key) : nullptr) { p->v = v; return true; }
            if (k->a == O_ARRAY && !isInt(key)) { double n = jsNumber(vm, v); if (vm.thrown) return false; if (n < 0 || n > 4294967295.0 || n != jsFloor(n)) { jsThrow(vm, E_RANGE, "invalid array length"); return false; } return jsSetLength(vm, k, static_cast<uint32_t>(n)); }
            return putElem(vm, k, static_cast<uint32_t>(intOf(key)), v);
        }
        break;
    }
    if (!self) return false;
    if (self != o) { Desc d; if (jsOwn(vm, self, key, &d)) { if (d.fl & P_ACCESSOR || !(d.fl & P_WRITE)) return false; Desc n = {v, UNDEF, UNDEF, 0, P_HASVALUE}; return jsDefineDesc(vm, self, key, n); } if (self->a == O_PROXY) { Desc n = {v, UNDEF, UNDEF, P_ALL, P_HASVALUE | P_ALL}; return jsDefineDesc(vm, self, key, n); } }
    if (isFixed(self)) return false;
    return jsDefine(vm, self, key, v, P_ALL);
}
bool jsPut(Vm& vm, JsV base, JsV key, JsV v, bool strict) {
    if (isObj(base)) {
        if (jsPutIn(vm, objOf(base), key, v, base)) return true;
        if (vm.thrown) return false;
        if (strict) { char t[80]; keyText(vm, key, t, sizeof(t)); jsThrow(vm, E_TYPE, "'%s' cannot be changed", t); return false; }
        return true;
    }
    Obj* p = protoOfValue(vm, base);
    if (!p) { char t[80]; keyText(vm, key, t, sizeof(t)); jsThrow(vm, E_TYPE, "cannot set '%s' of %s", t, base == NUL ? "null" : "undefined"); return false; }
    if (jsPutIn(vm, p, key, v, base) || vm.thrown) return !vm.thrown;
    if (strict) jsThrow(vm, E_TYPE, "a property cannot be set on a simple value");
    return !strict;
}
bool jsPut(Vm& vm, JsV base, const char* name, JsV v) { return jsPut(vm, base, keyOf(jsAtom(vm, name)), v); }
bool jsHas(Vm& vm, Obj* o, JsV key) {
    for (; o; o = o->proto) { if (o->a == O_PROXY) return jsProxyHas(vm, o, key); Desc d; if (jsOwn(vm, o, key, &d)) return true; if (vm.thrown) return false; }
    return false;
}
bool jsProxyDelete(Vm& vm, Obj* o, JsV key);
bool jsDelete(Vm& vm, Obj* o, JsV key) {
    if (o->ex) { if (o->a == O_PROXY) return jsProxyDelete(vm, o, key); bool ok = true; if (o->ex->remove && o->ex->remove(vm, o, key, &ok)) return ok; }
    if (isInt(key) && static_cast<uint32_t>(intOf(key)) < o->elemN && o->elems[intOf(key)] != HOLE) {
        if (o->b & (OF_SEALED | OF_FROZEN)) return false;
        o->elems[intOf(key)] = HOLE;
        if (o->a != O_ARRAY) while (o->elemN && o->elems[o->elemN - 1] == HOLE) o->elemN--;
        return true;
    }
    if (o->a == O_ARRAY && key == of(vm.at.length_)) return false;
    if (o->b & OF_LAZY && !isInt(key)) fillFunction(vm, o);
    Prop* p = findProp(o, key);
    if (!p) return true;
    if (!(p->fl & P_CONFIG)) return false;
    p->key = HOLE; p->v = UNDEF;
    if (o->index) { // the table still points to the place: harmless, no key equals HOLE
        if (p == &o->props[o->n - 1]) { o->n--; reindex(o); }
    } else if (p == &o->props[o->n - 1]) o->n--;
    return true;
}
static void sortInts(JsV* v, uint32_t n) { for (uint32_t gap = n / 2; gap; gap = gap == 2 ? 1 : gap * 5 / 11) for (uint32_t i = gap; i < n; i++) { JsV k = v[i]; uint32_t j = i; for (; j >= gap && intOf(v[j - gap]) > intOf(k); j -= gap) v[j] = v[j - gap]; v[j] = k; } }
void jsProxyKeys(Vm& vm, Obj* o, Buffer& out, bool strings, bool symbols);
void jsKeys(Vm& vm, Obj* o, Buffer& out, bool strings, bool symbols) {
    out.limit = 512u << 20;
    if (o->a == O_PROXY) { jsProxyKeys(vm, o, out, strings, symbols); return; }
    if (o->b & OF_LAZY) fillFunction(vm, o);
    if (strings) {
        if (o->ex && o->ex->keys) o->ex->keys(vm, o, out);
        for (uint32_t i = 0; i < o->elemN; i++) if (o->elems[i] != HOLE) { JsV k = ofInt(static_cast<int32_t>(i)); out.append(&k, 8); }
        size_t from = out.len;
        for (uint32_t i = 0; i < o->n; i++) if (isInt(o->props[i].key)) out.append(&o->props[i].key, 8);
        if (out.len > from) sortInts(reinterpret_cast<JsV*>(out.data + (o->elemN ? 0 : from)), static_cast<uint32_t>((out.len - (o->elemN ? 0 : from)) / 8));
        if (o->a == O_ARRAY) { JsV k = of(vm.at.length_); out.append(&k, 8); }
        for (uint32_t i = 0; i < o->n; i++) if (isStr(o->props[i].key)) out.append(&o->props[i].key, 8);
    }
    if (symbols) for (uint32_t i = 0; i < o->n; i++) if (isSym(o->props[i].key) && symOf(o->props[i].key)->a != 1) out.append(&o->props[i].key, 8);
}
bool jsProxySetProto(Vm& vm, Obj* o, Obj* proto);
bool jsSetProto(Vm& vm, Obj* o, Obj* proto) {
    if (o->a == O_PROXY) return jsProxySetProto(vm, o, proto);
    if (o->proto == proto) return true;
    if (isFixed(o)) return false;
    for (Obj* k = proto; k && k->a != O_PROXY; k = k->proto) if (k == o) return false;
    o->proto = proto;
    return true;
}
bool jsProxyExtensible(Vm& vm, Obj* o, bool prevent);
bool jsPreventExtensions(Vm& vm, Obj* o) { if (o->a == O_PROXY) return jsProxyExtensible(vm, o, true); if (o->b & OF_LAZY) fillFunction(vm, o); o->b |= OF_FIXED; return true; }
bool jsExtensible(Vm& vm, Obj* o) { return o->a == O_PROXY ? jsProxyExtensible(vm, o, false) : !isFixed(o); }
JsV jsKey(Vm& vm, JsV v) {
    if (isInt(v) && intOf(v) >= 0) return v;
    if (isSym(v)) return v;
    if (!isStr(v)) { v = jsPrimitive(vm, v, 2); if (isSym(v)) return v; }
    return keyOf(jsAtom(vm, jsString(vm, v)));
}
uint32_t jsLength(Vm& vm, JsV o) {
    if (isClass(o, O_ARRAY)) return objOf(o)->arr.len;
    double d = jsInteger(vm, jsGet(vm, o, of(vm.at.length_)));
    return d <= 0 ? 0 : d >= 4294967295.0 ? 0xFFFFFFFF : static_cast<uint32_t>(d);
}

// ---------------------------------------------------------------------------
// Making objects
// ---------------------------------------------------------------------------
Obj* jsObject(Vm& vm, Obj* proto, ObjClass c) { Obj* o = static_cast<Obj*>(jsCell(vm, C_OBJ, sizeof(Obj))); o->a = c; o->proto = proto; return o; }
Obj* jsObject(Vm& vm) { return jsObject(vm, vm.protos[PR_OBJECT]); }
Obj* jsArray(Vm& vm, uint32_t room) { Obj* o = jsObject(vm, vm.protos[PR_ARRAY], O_ARRAY); if (room) roomForElems(vm, o, room); return o; }
bool jsPush(Vm& vm, Obj* a, JsV v) {
    if (a->elemN == a->arr.len) { if (a->elemN == a->elemCap && !roomForElems(vm, a, a->elemN + 1)) return false; a->elems[a->elemN++] = v; a->arr.len++; return true; }
    return putElem(vm, a, a->arr.len, v);
}
Obj* jsFunction(Vm& vm, Native f, const char* name, int length, int magic, JsV data) {
    Obj* o = jsObject(vm, vm.protos[PR_FUNCTION], O_NATIVE);
    o->b = OF_CALL | OF_LAZY;
    o->nat.call = f; o->nat.magic = magic; o->nat.length = length; o->nat.data = data;
    o->nat.name = name ? jsAtom(vm, name) : nullptr;
    return o;
}
static JsV nameKey(Vm& vm, const char* name) { // "@@iterator" is the symbol
    if (name[0] == '@') {
        static const char* const N[] = {
#define X(n) #n,
            JS_SYMBOLS(X)
#undef X
        };
        for (uint32_t i = 0; i < sizeof(N) / sizeof(N[0]); i++) if (strcmp(N[i], name + 2) == 0) return of(reinterpret_cast<Sym**>(&vm.sym)[i]);
    }
    return keyOf(jsAtom(vm, name));
}
Obj* jsMethod(Vm& vm, Obj* on, const char* name, Native f, int length, int magic) {
    vm.hold++;
    char shown[40];
    if (name[0] == '@') formatText(shown, sizeof(shown), "[Symbol.%s]", name + 2);
    Obj* o = jsFunction(vm, f, name[0] == '@' ? shown : name, length, magic);
    jsDefine(vm, on, nameKey(vm, name), of(o), P_METHOD);
    vm.hold--;
    return o;
}
void jsGetter(Vm& vm, Obj* on, const char* name, Native get, Native set, int magic, JsV data) {
    vm.hold++;
    Pair* p = static_cast<Pair*>(jsCell(vm, C_PAIR, sizeof(Pair)));
    char shown[60];
    const char* k = name[0] == '@' ? name + 2 : name;
    const char* form = name[0] == '@' ? "%s [Symbol.%s]" : "%s %s";
    formatText(shown, sizeof(shown), form, "get", k);
    p->a = get ? of(jsFunction(vm, get, shown, 0, magic, data)) : UNDEF;
    formatText(shown, sizeof(shown), form, "set", k);
    p->b = set ? of(jsFunction(vm, set, shown, 1, magic, data)) : UNDEF;
    jsDefine(vm, on, nameKey(vm, name), tagged(TAG_CELL, reinterpret_cast<uintptr_t>(p)), vm.getters | P_ACCESSOR);
    vm.hold--;
}
Obj* jsProtoFor(Vm& vm, JsV target, Proto usual) {
    if (!isObj(target)) return vm.protos[usual];
    JsV p = jsGet(vm, target, of(vm.at.prototype_));
    return isObj(p) ? objOf(p) : vm.protos[usual];
}
JsV jsResult(Vm& vm, JsV v, bool done) {
    Obj* o = jsObject(vm);
    jsDefine(vm, o, of(vm.at.value_), v);
    jsDefine(vm, o, of(vm.at.done_), ofBool(done));
    return of(o);
}

// ---------------------------------------------------------------------------
// Conversions
// ---------------------------------------------------------------------------
bool jsTrue(JsV v) {
    if (isInt(v)) return intOf(v) != 0;
    if (isBool(v)) return v == TRUE_;
    if (isObj(v) || isSym(v)) return true;
    if (isStr(v)) return strOf(v)->n != 0;
    if (isBig(v)) return !jsBigZero(v);
    if (isDouble(v)) { double d = doubleOf(v); return d == d && d != 0; }
    return false;
}
JsV jsPrimitive(Vm& vm, JsV v, int hint) {
    if (!isObj(v)) return v;
    JsV f = jsGet(vm, v, of(vm.sym.toPrimitive_));
    if (vm.thrown) return UNDEF;
    if (!isNullish(f)) {
        JsV r = jsCall(vm, f, v, of(hint == 0 ? vm.at.default_ : hint == 1 ? vm.at.number_ : vm.at.string_));
        if (vm.thrown) return UNDEF;
        if (!isObj(r)) return r;
        return jsThrow(vm, E_TYPE, "an object cannot be turned into a simple value");
    }
    for (int i = 0; i < 2; i++) {
        f = jsGet(vm, v, of((hint == 2) == (i == 0) ? vm.at.toString_ : vm.at.valueOf_));
        if (vm.thrown) return UNDEF;
        if (!callable(f)) continue;
        JsV r = jsCall(vm, f, v);
        if (vm.thrown) return UNDEF;
        if (!isObj(r)) return r;
    }
    return jsThrow(vm, E_TYPE, "an object cannot be turned into a simple value");
}
static const double NAN_ = __builtin_nan("");
double jsNumber(Vm& vm, JsV v) {
    if (isNumber(v)) return numOf(v);
    if (isBool(v)) return v == TRUE_;
    if (v == NUL) return 0;
    if (isStr(v)) return jsTextNumber(vm, jsFlat(vm, strOf(v)));
    if (isSym(v) || isBig(v)) { jsThrow(vm, E_TYPE, "a %s cannot be turned into a number", isSym(v) ? "symbol" : "BigInt"); return NAN_; }
    if (isObj(v)) { v = jsPrimitive(vm, v, 1); return vm.thrown ? NAN_ : jsNumber(vm, v); }
    return NAN_;
}
double jsInteger(Vm& vm, JsV v) { if (isInt(v)) return intOf(v); double d = jsNumber(vm, v); return d != d ? 0 : d < 0 ? -jsFloor(-d) : jsFloor(d); }
int32_t jsInt32(double d) {
    if (d >= -2147483648.0 && d <= 2147483647.0) return static_cast<int32_t>(d);
    uint64_t b;
    __builtin_memcpy(&b, &d, 8);
    int e = static_cast<int>(b >> 52 & 0x7FF) - 1075;
    if (e >= 32 || e < -52) return 0; // too large to have low bits; infinity, NaN
    uint64_t m = (b & 0xFFFFFFFFFFFFFull) | 1ull << 52;
    uint32_t r = static_cast<uint32_t>(e >= 0 ? m << e : m >> -e);
    return static_cast<int32_t>(b >> 63 ? 0u - r : r);
}
int32_t jsInt32(Vm& vm, JsV v) { return isInt(v) ? intOf(v) : jsInt32(jsNumber(vm, v)); }
Str* jsString(Vm& vm, JsV v) {
    if (isStr(v)) return strOf(v);
    if (isInt(v)) {
        int32_t i = intOf(v);
        if (i >= 0 && i < 10 && vm.at.one['0' + i]) return vm.at.one['0' + i];
        char t[16];
        int at = 16;
        uint32_t u = i < 0 ? 0u - static_cast<uint32_t>(i) : static_cast<uint32_t>(i);
        do t[--at] = static_cast<char>('0' + u % 10); while (u /= 10);
        if (i < 0) t[--at] = '-';
        return jsNarrow(vm, t + at, static_cast<size_t>(16 - at));
    }
    if (isNumber(v)) { char t[40]; int n = jsNumberText(numOf(v), 10, t); return jsNarrow(vm, t, static_cast<size_t>(n)); }
    if (v == UNDEF) return vm.at.undefined_;
    if (v == NUL) return jsNarrow(vm, "null", 4);
    if (isBool(v)) return v == TRUE_ ? jsNarrow(vm, "true", 4) : jsNarrow(vm, "false", 5);
    if (isBig(v)) return jsBigText(vm, v, 10);
    if (isSym(v)) { jsThrow(vm, E_TYPE, "a symbol cannot be turned into a string"); return vm.at.empty; }
    if (isObj(v)) { v = jsPrimitive(vm, v, 2); return vm.thrown || isObj(v) ? vm.at.empty : jsString(vm, v); }
    return vm.at.empty;
}
extern const Exotic JS_STRING_OBJECT;
Obj* jsToObject(Vm& vm, JsV v) {
    if (isObj(v)) return objOf(v);
    if (isNullish(v)) { jsThrow(vm, E_TYPE, "%s is not an object", v == NUL ? "null" : "undefined"); return nullptr; }
    Obj* o = jsObject(vm, protoOfValue(vm, v), isStr(v) ? O_STRING : isNumber(v) ? O_NUMBER : isBool(v) ? O_BOOLEAN : isSym(v) ? O_SYMBOL : O_BIGINT);
    o->slot.s[0] = v; o->slot.s[1] = o->slot.s[2] = o->slot.s[3] = UNDEF;
    if (isStr(v)) { jsFlat(vm, strOf(v)); o->ex = &JS_STRING_OBJECT; }
    return o;
}
static bool stringOwn(Vm& vm, Obj* o, JsV key, Desc* d) {
    if (!isInt(key) && key != of(vm.at.length_)) return false;
    if (isInt(key) && static_cast<uint32_t>(intOf(key)) >= strOf(o->slot.s[0])->n) return false;
    d->v = jsGet(vm, o->slot.s[0], key); d->get = d->set = UNDEF; d->fl = isInt(key) ? P_ENUM : 0; d->has = P_HASVALUE | P_ALL;
    return true;
}
static void stringKeys(Vm&, Obj* o, Buffer& out) { for (uint32_t i = 0; i < strOf(o->slot.s[0])->n; i++) { JsV k = ofInt(static_cast<int32_t>(i)); out.append(&k, 8); } }
const Exotic JS_STRING_OBJECT = {stringOwn, nullptr, nullptr, stringKeys, nullptr, nullptr};
bool jsStrict(JsV a, JsV b) {
    if (isNumber(a) && isNumber(b)) return numOf(a) == numOf(b);
    if (a == b) return true;
    if (isStr(a) && isStr(b)) return false; // see callers: jsStrictV compares texts
    if (isBig(a) && isBig(b)) return jsBigCompare(a, b) == 0;
    return false;
}
static bool strictly(Vm& vm, JsV a, JsV b) { return isStr(a) && isStr(b) ? jsEqual(vm, strOf(a), strOf(b)) : jsStrict(a, b); }
bool jsStrictV(Vm& vm, JsV a, JsV b) { return strictly(vm, a, b); }
bool jsSame(JsV a, JsV b, bool zero) {
    if (isNumber(a) && isNumber(b)) { double x = numOf(a), y = numOf(b); if (x != x && y != y) return true; return x == y && (zero || x != 0 || __builtin_signbit(x) == __builtin_signbit(y)); }
    if (isStr(a) && isStr(b)) return a == b || (!((strOf(a)->a | strOf(b)->a) & S_ROPE) && sameText(strOf(a), strOf(b)));
    return jsStrict(a, b);
}
bool jsLoose(Vm& vm, JsV a, JsV b) {
    for (int i = 0; i < 8 && !vm.thrown; i++) {
        if (isNullish(a) || isNullish(b)) return isNullish(a) && isNullish(b);
        if ((isNumber(a) && isNumber(b)) || (isStr(a) && isStr(b)) || (isObj(a) && isObj(b)) || (isSym(a) && isSym(b)) || (isBool(a) && isBool(b)) || (isBig(a) && isBig(b))) return strictly(vm, a, b);
        if (isObj(a)) { a = jsPrimitive(vm, a, 0); continue; }
        if (isObj(b)) { b = jsPrimitive(vm, b, 0); continue; }
        if (isSym(a) || isSym(b)) return false;
        if (isBool(a)) { a = ofInt(a == TRUE_); continue; }
        if (isBool(b)) { b = ofInt(b == TRUE_); continue; }
        if (isBig(a) || isBig(b)) { double other = jsNumber(vm, isBig(a) ? b : a); return jsBigCompareNumber(isBig(a) ? a : b, other) == 0; }
        return jsNumber(vm, a) == jsNumber(vm, b);
    }
    return false;
}
Str* jsTypeOf(Vm& vm, JsV v) {
    if (isNumber(v)) return vm.at.number_;
    if (isStr(v)) return vm.at.string_;
    if (isBool(v)) return vm.at.boolean_;
    if (isSym(v)) return vm.at.symbol_;
    if (isBig(v)) return vm.at.bigint_;
    if (callable(v)) return vm.at.function_;
    return isObj(v) || v == NUL ? vm.at.object_ : vm.at.undefined_;
}
bool jsInstance(Vm& vm, JsV v, JsV f) {
    if (!isObj(f)) { jsThrow(vm, E_TYPE, "the right side of instanceof is not a class"); return false; }
    JsV h = jsGet(vm, f, of(vm.sym.hasInstance_));
    if (vm.thrown) return false;
    if (!isNullish(h) && !(isClass(h, O_NATIVE) && objOf(h)->nat.magic == 0x1157)) return jsTrue(jsCall(vm, h, f, v));
    if (!callable(f)) { jsThrow(vm, E_TYPE, "the right side of instanceof is not a class"); return false; }
    if (isClass(f, O_BOUND)) return jsInstance(vm, v, objOf(f)->bound.f);
    if (!isObj(v)) return false;
    JsV p = jsGet(vm, f, of(vm.at.prototype_));
    if (!isObj(p)) { if (!vm.thrown) jsThrow(vm, E_TYPE, "the class has no prototype"); return false; }
    for (Obj* o = jsProtoOf(vm, objOf(v)); o && !vm.thrown; o = jsProtoOf(vm, o)) if (o == objOf(p)) return true;
    return false;
}
static JsV add(Vm& vm, JsV a, JsV b) {
    if (isNumber(a) && isNumber(b)) return ofDouble(numOf(a) + numOf(b));
    if (isObj(a)) a = jsPrimitive(vm, a, 0);
    if (vm.thrown) return UNDEF;
    if (isObj(b)) b = jsPrimitive(vm, b, 0);
    if (vm.thrown) return UNDEF;
    if (isStr(a) || isStr(b)) { Str* x = jsString(vm, a); if (vm.thrown) return UNDEF; Str* y = jsString(vm, b); return vm.thrown ? UNDEF : of(jsConcat(vm, x, y)); }
    if (isBig(a) && isBig(b)) return jsBigOp(vm, OP_ADD, a, b);
    double x = jsNumber(vm, a);
    if (vm.thrown) return UNDEF;
    double y = jsNumber(vm, b);
    return ofDouble(x + y);
}
static JsV arithmetic(Vm& vm, Op op, JsV a, JsV b) {
    a = isObj(a) ? jsPrimitive(vm, a, 1) : a;
    if (vm.thrown) return UNDEF;
    b = isObj(b) ? jsPrimitive(vm, b, 1) : b;
    if (vm.thrown) return UNDEF;
    if (isBig(a) || isBig(b)) { if (isBig(a) && isBig(b)) return jsBigOp(vm, op, a, b); return jsThrow(vm, E_TYPE, "BigInt and other numbers cannot be mixed"); }
    double x = jsNumber(vm, a);
    if (vm.thrown) return UNDEF;
    double y = jsNumber(vm, b);
    if (vm.thrown) return UNDEF;
    switch (op) {
        case OP_SUB: return ofDouble(x - y);
        case OP_MUL: return ofDouble(x * y);
        case OP_DIV: return ofDouble(x / y);
        case OP_MOD: return ofDouble(jsMod(x, y));
        case OP_POW: return ofDouble(jsPow(x, y));
        case OP_AND: return ofInt(jsInt32(x) & jsInt32(y));
        case OP_OR: return ofInt(jsInt32(x) | jsInt32(y));
        case OP_XOR: return ofInt(jsInt32(x) ^ jsInt32(y));
        case OP_SHL: return ofInt(static_cast<int32_t>(static_cast<uint32_t>(jsInt32(x)) << (jsInt32(y) & 31)));
        case OP_SHR: return ofInt(jsInt32(x) >> (jsInt32(y) & 31));
        case OP_USHR: return ofDouble(static_cast<uint32_t>(jsInt32(x)) >> (jsInt32(y) & 31));
        default: return UNDEF;
    }
}
static bool less(Vm& vm, Op op, JsV a, JsV b) {
    if (op == OP_GT || op == OP_LE) { // the left side is still converted first
        a = jsPrimitive(vm, a, 1); if (vm.thrown) return false;
        b = jsPrimitive(vm, b, 1);
        return op == OP_GT ? less(vm, OP_LT, b, a) : less(vm, OP_GE, b, a);
    }
    a = jsPrimitive(vm, a, 1);
    if (vm.thrown) return false;
    b = jsPrimitive(vm, b, 1);
    if (vm.thrown) return false;
    if (isStr(a) && isStr(b)) { int c = jsCompare(jsFlat(vm, strOf(a)), jsFlat(vm, strOf(b))); return op == OP_LT ? c < 0 : c >= 0; }
    if (isBig(a) || isBig(b)) {
        int c;
        if (isBig(a) && isBig(b)) c = jsBigCompare(a, b);
        else if (isBig(a)) c = jsBigCompareNumber(a, jsNumber(vm, b));
        else { c = jsBigCompareNumber(b, jsNumber(vm, a)); if (c != 2) c = -c; }
        return c != 2 && (op == OP_LT ? c < 0 : c >= 0);
    }
    double x = jsNumber(vm, a);
    if (vm.thrown) return false;
    double y = jsNumber(vm, b);
    return op == OP_LT ? x < y : x >= y;
}

// ---------------------------------------------------------------------------
// Going through things
// ---------------------------------------------------------------------------
bool jsIter(Vm& vm, JsV from, Iter* i) {
    i->it = i->next = UNDEF;
    JsV f = isNullish(from) ? UNDEF : jsGet(vm, from, of(vm.sym.iterator_));
    if (vm.thrown) return false;
    if (!callable(f)) { Buffer b; jsText(vm, of(jsTypeOf(vm, from)), b); jsThrow(vm, E_TYPE, "this %s is not a list to go through", b.text()); b.release(); return false; }
    i->it = jsCall(vm, f, from);
    if (vm.thrown) return false;
    if (!isObj(i->it)) { jsThrow(vm, E_TYPE, "an iterator is not an object"); return false; }
    i->next = jsGet(vm, i->it, of(vm.at.next_));
    return !vm.thrown;
}
JsV jsNextOf(Vm& vm, Obj* it, bool* done);  // of our own iterators, without making a result object
extern JsV jsIterNative(Vm& vm, Args& a);   // their next()
bool jsIterNext(Vm& vm, Iter* i, JsV* v) {
    JsV next = i->next;
    if (next == UNDEF) return false;
    i->next = UNDEF;
    if (isClass(i->it, O_ITERATOR) && isClass(next, O_NATIVE) && objOf(next)->nat.call == jsIterNative) {
        bool done = false;
        *v = jsNextOf(vm, objOf(i->it), &done);
        if (vm.thrown || done) return false;
        i->next = next;
        return true;
    }
    JsV r = jsCall(vm, next, i->it);
    if (vm.thrown) return false;
    if (!isObj(r)) { jsThrow(vm, E_TYPE, "an iterator gave no object"); return false; }
    if (jsTrue(jsGet(vm, r, of(vm.at.done_))) || vm.thrown) return false;
    *v = jsGet(vm, r, of(vm.at.value_));
    if (vm.thrown) return false;
    i->next = next;
    return true;
}
void jsIterClose(Vm& vm, Iter* i) { // keeps a waiting exception
    if (i->next == UNDEF || !isObj(i->it) || isClass(i->it, O_ITERATOR)) return;
    i->next = UNDEF;
    bool thrown = vm.thrown;
    JsV exc = vm.exc;
    vm.thrown = false;
    JsV f = jsGet(vm, i->it, "return");
    if (!vm.thrown && !isNullish(f)) { JsV r = jsCall(vm, f, i->it); if (!vm.thrown && !thrown && !isObj(r)) jsThrow(vm, E_TYPE, "an iterator gave no object"); }
    if (thrown) { vm.thrown = true; vm.exc = exc; }
}
// for (k in o): the names are collected at the start; those deleted meanwhile are left out.
static JsV forIn(Vm& vm, JsV v) {
    Obj* it = jsObject(vm, nullptr, O_FORIN);
    for (JsV& s : it->slot.s) s = UNDEF;
    it->slot.s[1] = ofInt(0);
    if (isNullish(v)) return of(it);
    Obj* o = jsToObject(vm, v);
    if (!o) return UNDEF;
    Obj* names = jsArray(vm);
    it->slot.s[0] = of(names);
    it->slot.s[2] = of(o);
    Obj* seen = nullptr;
    for (Obj* k = o; k && !vm.thrown; k = jsProtoOf(vm, k)) {
        bool any = k == o || k->elemN || k->ex;
        for (uint32_t i = 0; i < k->n && !any; i++) any = isStr(k->props[i].key) && k->props[i].fl & P_ENUM;
        if (!any) continue;
        Keys b(vm);
        jsKeys(vm, k, b, true, false);
        if (k != o && !seen) { seen = jsObject(vm, nullptr); for (uint32_t i = 0; i < names->elemN; i++) jsDefine(vm, seen, names->elems[i], TRUE_); }
        for (size_t i = 0; i < b.len && !vm.thrown; i += 8) {
            JsV key; memcpy(&key, b.data + i, 8);
            Desc d;
            if (seen && findProp(seen, key)) continue;
            if (isInt(key) && seen && static_cast<uint32_t>(intOf(key)) < seen->elemN && seen->elems[intOf(key)] != HOLE) continue;
            if (!jsOwn(vm, k, key, &d)) continue;
            if (seen) jsDefine(vm, seen, key, TRUE_);
            if (d.fl & P_ENUM) jsPush(vm, names, key);
        }
        b.release();
    }
    return of(it);
}
static bool forInNext(Vm& vm, Obj* it, JsV* key) {
    if (!isObj(it->slot.s[0])) return false;
    Obj *names = objOf(it->slot.s[0]), *o = objOf(it->slot.s[2]);
    for (;;) {
        uint32_t i = static_cast<uint32_t>(intOf(it->slot.s[1]));
        if (i >= names->elemN) return false;
        it->slot.s[1] = ofInt(static_cast<int32_t>(i + 1));
        JsV k = names->elems[i];
        if (!jsHas(vm, o, k)) { if (vm.thrown) return false; continue; }
        *key = isInt(k) ? of(jsString(vm, k)) : k;
        return true;
    }
}

// ---------------------------------------------------------------------------
// Calls
// ---------------------------------------------------------------------------
static JsV run(Vm& vm, Code* c, Obj* func, JsV self, JsV* args, int argc, JsV target, Gen* g);
JsV jsProxyCall(Vm& vm, Obj* o, JsV self, JsV* args, int n, JsV target);

static JsV notCallable(Vm& vm, JsV f, bool construct) {
    Frame* k = vm.frame;
    char t[80] = "";
    if (k) { // show the source text
        const Code* c = k->code;
        uint32_t at = static_cast<uint32_t>(k->pc - c->ops), pos = c->from;
        for (uint32_t i = 0; i < c->positionCount && c->positions[i].at <= at; i++) pos = c->positions[i].pos;
        uint32_t from = pos, n = 0;
        const char* s = c->source->text;
        while (from && pos - from < 40) { char ch = s[from - 1]; if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '$' || ch == '.') from--; else break; }
        while (from + n < c->source->n && n < 60) { char ch = s[from + n]; if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_' || ch == '$' || ch == '.') t[n++] = ch; else break; }
        t[n] = '\0';
    }
    Buffer b;
    if (isObj(f)) b.append("an object"); else if (isStr(f)) b.append("a string"); else jsText(vm, f, b);
    jsThrow(vm, E_TYPE, "%s%sis not a %s (it is %s)", t, *t ? " " : "this ", construct ? "class" : "function", b.text());
    b.release();
    return UNDEF;
}
struct Deep { // guards against endless recursion
    Vm& vm; bool ok;
    explicit Deep(Vm& v) : vm(v), ok(true) { if (++vm.depth > 9000 || jsLowStack()) { ok = false; jsThrow(vm, E_RANGE, "too much recursion"); } }
    ~Deep() { vm.depth--; }
};
JsV jsCall(Vm& vm, JsV f, JsV self, JsV* args, int n) {
    if (!callable(f)) return notCallable(vm, f, false);
    Obj* o = objOf(f);
    Deep deep(vm);
    if (!deep.ok) return UNDEF;
    if (o->a == O_FUNCTION) {
        Code* c = o->fn.code;
        if (c->flags & FN_CLASS) return jsThrow(vm, E_TYPE, "a class must be called with new");
        if (!(c->flags & (FN_STRICT | FN_ARROW)) && !isObj(self)) { if (isNullish(self)) self = of(vm.global); else self = of(jsToObject(vm, self)); }
        return run(vm, c, o, self, args, n, UNDEF, nullptr);
    }
    if (o->a == O_NATIVE) { Args a = {self, args, n, UNDEF, o}; return o->nat.call(vm, a); }
    if (o->a == O_BOUND) {
        Obj* extra = objOf(o->bound.args);
        if (!extra->elemN) return jsCall(vm, o->bound.f, o->bound.self, args, n);
        int all = static_cast<int>(extra->elemN) + n;
        if (vm.stackEnd - vm.sp < all + 16) return jsThrow(vm, E_RANGE, "too much recursion");
        JsV* v = vm.sp;
        vm.sp += all;
        memcpy(v, extra->elems, extra->elemN * 8u);
        if (n) memcpy(v + extra->elemN, args, static_cast<size_t>(n) * 8);
        JsV r = jsCall(vm, o->bound.f, o->bound.self, v, all);
        vm.sp = v;
        return r;
    }
    if (o->a == O_PROXY) return jsProxyCall(vm, o, self, args, n, UNDEF);
    return notCallable(vm, f, false);
}
JsV jsCall(Vm& vm, JsV f, JsV self, JsV a) { return jsCall(vm, f, self, &a, 1); }
JsV jsNew(Vm& vm, JsV f, JsV* args, int n, JsV target) {
    if (!isObj(f) || !(objOf(f)->b & OF_NEW)) return notCallable(vm, f, true);
    if (target == UNDEF) target = f;
    Obj* o = objOf(f);
    Deep deep(vm);
    if (!deep.ok) return UNDEF;
    if (o->a == O_FUNCTION) {
        Code* c = o->fn.code;
        if (c->flags & FN_DERIVED) {
            JsV r = run(vm, c, o, UNINIT, args, n, target, nullptr);
            if (!vm.thrown && !isObj(r)) return jsThrow(vm, E_TYPE, "a constructor gave no object");
            return r;
        }
        Obj* self = jsObject(vm, jsProtoFor(vm, target, PR_OBJECT));
        if (vm.thrown) return UNDEF;
        if (o->fn.fields) { jsCall(vm, of(o->fn.fields), of(self)); if (vm.thrown) return UNDEF; }
        JsV r = run(vm, c, o, of(self), args, n, target, nullptr);
        return isObj(r) ? r : of(self);
    }
    if (o->a == O_NATIVE) { Args a = {UNDEF, args, n, target, o}; return o->nat.call(vm, a); }
    if (o->a == O_BOUND) {
        Obj* extra = objOf(o->bound.args);
        Obj* all = jsArray(vm, extra->elemN + static_cast<uint32_t>(n));
        Keep keep(all);
        for (uint32_t i = 0; i < extra->elemN; i++) jsPush(vm, all, extra->elems[i]);
        for (int i = 0; i < n; i++) jsPush(vm, all, args[i]);
        return jsNew(vm, o->bound.f, all->elems, static_cast<int>(all->elemN), target == f ? o->bound.f : target);
    }
    if (o->a == O_PROXY) return jsProxyCall(vm, o, UNDEF, args, n, target);
    return notCallable(vm, f, true);
}
JsV jsInvoke(Vm& vm, JsV o, JsV key, JsV* args, int n) { JsV f = jsGet(vm, o, key); return vm.thrown ? UNDEF : jsCall(vm, f, o, args, n); }

static JsV privateKey(Vm& vm, Str* name) { // #x: one hidden symbol per spelling
    Obj* t = objOf(vm.privates);
    JsV key = keyOf(name);
    if (Prop* p = findProp(t, key)) return p->v;
    Sym* s = jsSymbol(vm, name, 1);
    jsDefine(vm, t, key, of(s));
    return of(s);
}
static Prop* findPrivate(Obj* o, JsV key) { for (; o; o = o->proto) if (Prop* p = findProp(o, key)) return p; return nullptr; } // methods are on the prototype
static Obj* closure(Vm& vm, Code* c, Env* env, Obj* creator) {
    uint16_t fl = c->flags;
    Obj* o = jsObject(vm, vm.protos[fl & FN_ASYNC ? fl & FN_GENERATOR ? PR_FUNCTION : PR_ASYNCFUNCTION : fl & FN_GENERATOR ? PR_GENFUNCTION : PR_FUNCTION], O_FUNCTION);
    o->b = static_cast<uint8_t>(OF_CALL | OF_LAZY | (fl & FN_CLASS || !(fl & (FN_ARROW | FN_METHOD | FN_ASYNC | FN_GENERATOR)) ? static_cast<int>(OF_NEW) : 0));
    o->fn.code = c; o->fn.env = env;
    if (fl & FN_ARROW && creator) o->fn.home = creator->fn.home;
    return o;
}
static Env* newEnv(Vm& vm, Env* up, uint32_t n) {
    bool own = sizeof(Env) + n * 8 > 512;
    Env* e = static_cast<Env*>(jsCell(vm, C_ENV, own ? sizeof(Env) : sizeof(Env) + n * 8));
    e->up = up;
    if (own) { e->v = static_cast<JsV*>(block(vm, n * 8)); if (!e->v) return e; e->a = 1; } else e->v = e->own;
    e->n = n;
    for (uint32_t i = 0; i < n; i++) e->v[i] = UNINIT;
    return e;
}
JsV jsModuleVar(Vm& vm, JsV module, Str* name); // of another module (js_async.cpp)
void jsModuleEnv(Vm& vm, JsV module, Env* env);
bool jsAsyncFromSync(Vm& vm, Iter* i);
bool jsTypedGet(Vm& vm, Obj* o, uint32_t i, JsV* v);
bool jsTypedPut(Vm& vm, Obj* o, uint32_t i, JsV v);
JsV jsRegex(Vm& vm, Str* text, Str* flags);
static JsV noVariable(Vm& vm, Str* name) { char t[80]; keyText(vm, of(name), t, sizeof(t)); return jsThrow(vm, E_REFERENCE, "%s is not defined", t); }
static JsV tooEarly(Vm& vm, Str* name) { char t[80]; keyText(vm, of(name), t, sizeof(t)); if (t[0] == '%') return jsThrow(vm, E_REFERENCE, "super() must be called before this is used"); return jsThrow(vm, E_REFERENCE, "%s is used before its declaration", t); }

static inline uint16_t u16(const uint8_t* p) { uint16_t v; __builtin_memcpy(&v, p, 2); return v; }
static inline uint32_t u32(const uint8_t* p) { uint32_t v; __builtin_memcpy(&v, p, 4); return v; }

static JsV run(Vm& vm, Code* c, Obj* func, JsV self, JsV* args, int argc, JsV target, Gen* g) {
    uint32_t room = c->locals + static_cast<uint32_t>(c->height);
    JsV *loc, *sp, *top = vm.sp;
    Env* env;
    const uint8_t* pc;
    if (!g && c->flags & (FN_GENERATOR | FN_ASYNC)) { // the frame outlives the call
        g = static_cast<Gen*>(jsCell(vm, C_FRAME, sizeof(Gen)));
        g->code = c; g->func = func; g->self = self; g->target = target; g->promise = g->queue = UNDEF;
        g->env = func ? func->fn.env : nullptr;
        g->area = static_cast<JsV*>(block(vm, room * 8));
        if (!g->area) return UNDEF;
        for (uint32_t i = 0; i < room; i++) g->area[i] = UNDEF;
        g->areaN = room;
        if (argc) { g->args = static_cast<JsV*>(block(vm, static_cast<size_t>(argc) * 8)); if (!g->args) return UNDEF; memcpy(g->args, args, static_cast<size_t>(argc) * 8); g->argc = argc; }
        for (int i = 0; i < argc && i < c->params; i++) g->area[i] = args[i];
        g->sp = c->locals;
        return jsStartGen(vm, g);
    }
    if (g) { loc = g->area; sp = loc + g->sp; env = g->env; pc = c->ops + g->pc; args = g->args; argc = g->argc; }
    else {
        if (vm.stackEnd - vm.sp < static_cast<ptrdiff_t>(room) + 64) return jsThrow(vm, E_RANGE, "too much recursion");
        loc = vm.sp;
        vm.sp += room;
        int n = argc < c->params ? argc : c->params;
        for (int i = 0; i < n; i++) loc[i] = args[i];
        for (int i = n; i < c->locals; i++) loc[i] = UNDEF;
        sp = loc + c->locals;
        env = func ? func->fn.env : nullptr;
        pc = c->ops;
    }
    Frame frame = {vm.frame, c, pc, func, loc};
    vm.frame = &frame;
    const bool strict = c->flags & FN_STRICT;
    JsV result = UNDEF;
#define K(p) c->consts[u32(p)]
#define KS(p) strOf(K(p))
#define FAIL goto failed
#define CHECK if (vm.thrown) goto failed
#define NUMBERS(sym) { JsV a = sp[-2], b = sp[-1]; if (isNumber(a) && isNumber(b)) { sp[-2] = ofDouble(numOf(a) sym numOf(b)); sp--; break; } }
    Op op;
    if (g && vm.thrown) { frame.pc = pc - 1; goto failed; } // woken with an exception
    for (;;) {
        frame.pc = pc;
        op = static_cast<Op>(*pc++);
        switch (op) {
            case OP_UNDEF: *sp++ = UNDEF; break;
            case OP_NUL: *sp++ = NUL; break;
            case OP_TRUE: *sp++ = TRUE_; break;
            case OP_FALSE: *sp++ = FALSE_; break;
            case OP_HOLE: *sp++ = HOLE; break;
            case OP_INT8: *sp++ = ofInt(static_cast<int8_t>(*pc++)); break;
            case OP_INT: *sp++ = ofInt(static_cast<int32_t>(u32(pc))); pc += 4; break;
            case OP_CONST: *sp++ = K(pc); pc += 4; break;
            case OP_DUP: sp[0] = sp[-1]; sp++; break;
            case OP_DUP2: sp[0] = sp[-2]; sp[1] = sp[-1]; sp += 2; break;
            case OP_POP: sp--; break;
            case OP_NIP: sp[-2] = sp[-1]; sp--; break;
            case OP_NIP2: sp[-3] = sp[-1]; sp -= 2; break;
            case OP_SWAP: { JsV t = sp[-1]; sp[-1] = sp[-2]; sp[-2] = t; break; }
            case OP_ROT3: { JsV t = sp[-1]; sp[-1] = sp[-2]; sp[-2] = sp[-3]; sp[-3] = t; break; }
            case OP_ROT4: { JsV t = sp[-1]; sp[-1] = sp[-2]; sp[-2] = sp[-3]; sp[-3] = sp[-4]; sp[-4] = t; break; }
            case OP_PICK: sp[0] = sp[-1 - *pc++]; sp++; break;

            case OP_GETLOC: *sp++ = loc[u16(pc)]; pc += 2; break;
            case OP_PUTLOC: loc[u16(pc)] = *--sp; pc += 2; break;
            case OP_GETLOCC: *sp = loc[u16(pc)]; if (*sp == UNINIT) { tooEarly(vm, KS(pc + 2)); FAIL; } sp++; pc += 6; break;
            case OP_PUTLOCC: if (loc[u16(pc)] == UNINIT) { tooEarly(vm, KS(pc + 2)); FAIL; } loc[u16(pc)] = *--sp; pc += 6; break;
            case OP_CLEARLOC: loc[u16(pc)] = UNINIT; pc += 2; break;
            case OP_GETENV: case OP_GETENVC: {
                Env* e = env;
                for (int d = u16(pc); d; d--) e = e->up;
                JsV v = e->v[u16(pc + 2)];
                if (v == UNINIT) { if (op == OP_GETENVC) { tooEarly(vm, KS(pc + 4)); FAIL; } v = UNDEF; }
                *sp++ = v;
                pc += op == OP_GETENVC ? 8 : 4;
                break;
            }
            case OP_PUTENV: case OP_PUTENVC: {
                Env* e = env;
                for (int d = u16(pc); d; d--) e = e->up;
                JsV& v = e->v[u16(pc + 2)];
                if (op == OP_PUTENVC && v == UNINIT) { tooEarly(vm, KS(pc + 4)); FAIL; }
                v = *--sp;
                pc += op == OP_PUTENVC ? 8 : 4;
                break;
            }
            case OP_PUSHENV:
                env = newEnv(vm, env, u16(pc));
                CHECK;
                pc += 2;
                if (c->flags & FN_MODULE && !func && isObj(c->source->module) && frame.pc == c->ops) jsModuleEnv(vm, c->source->module, env);
                break;
            case OP_POPENV: env = env->up; break;
            case OP_COPYENV: { Env* e = newEnv(vm, env->up, env->n); CHECK; memcpy(e->v, env->v, env->n * 8u); env = e; break; }
            case OP_GETGLOB: case OP_GETGLOBU: {
                JsV key = K(pc);
                Prop* p = findProp(vm.lex, key);
                if (!p) p = findProp(vm.global, key);
                if (p && !(p->fl & P_ACCESSOR)) { if (p->v == UNINIT) { tooEarly(vm, strOf(key)); FAIL; } *sp++ = p->v; }
                else if (p || jsHas(vm, vm.global, key)) { JsV v = jsGetFrom(vm, vm.global, key, of(vm.global)); CHECK; *sp++ = v; }
                else { CHECK; JsV other = vm.missing ? vm.missing(vm, key) : UNDEF; if (other != UNDEF) { *sp++ = other; pc += 4; break; } if (op == OP_GETGLOB) { noVariable(vm, strOf(key)); FAIL; } *sp++ = UNDEF; }
                pc += 4;
                break;
            }
            case OP_PUTGLOB: {
                JsV key = K(pc);
                if (Prop* p = findProp(vm.lex, key)) {
                    if (p->v == UNINIT) { tooEarly(vm, strOf(key)); FAIL; }
                    if (!(p->fl & P_WRITE)) { char t[80]; keyText(vm, key, t, sizeof(t)); jsThrow(vm, E_TYPE, "%s is constant", t); FAIL; }
                    p->v = sp[-1];
                } else {
                    Prop* q = findProp(vm.global, key);
                    if (q && (q->fl & (P_ACCESSOR | P_WRITE)) == P_WRITE) q->v = sp[-1];
                    else { if (strict && !q && !jsHas(vm, vm.global, key)) { CHECK; noVariable(vm, strOf(key)); FAIL; } jsPut(vm, of(vm.global), key, sp[-1], strict); CHECK; }
                }
                sp--;
                pc += 4;
                break;
            }
            case OP_DEFVAR: { JsV key = K(pc); if (!findProp(vm.global, key)) jsDefine(vm, vm.global, key, UNDEF, c->flags & FN_EVAL ? P_ALL : P_WRITE | P_ENUM); pc += 4; CHECK; break; }
            case OP_DEFLEX: {
                JsV key = K(pc);
                if (findProp(vm.lex, key) && !(c->flags & FN_EVAL)) { char t[80]; keyText(vm, key, t, sizeof(t)); jsThrow(vm, E_SYNTAX, "%s is already declared", t); FAIL; }
                jsDefine(vm, vm.lex, key, UNINIT, pc[4] ? P_ENUM : P_ENUM | P_WRITE);
                CHECK;
                pc += 5;
                break;
            }
            case OP_INITLEX: { JsV key = K(pc); if (Prop* p = findProp(vm.lex, key)) p->v = sp[-1]; else jsPut(vm, of(vm.global), key, sp[-1], false); sp--; pc += 4; break; }
            case OP_GETMOD: { JsV v = jsModuleVar(vm, c->source->module, KS(pc)); CHECK; *sp++ = v; pc += 4; break; }
            case OP_BADCONST: { char t[80]; keyText(vm, K(pc), t, sizeof(t)); jsThrow(vm, E_TYPE, "%s is constant", t); FAIL; }

            case OP_GLOBAL: *sp++ = of(vm.global); break;
            case OP_THIS: *sp++ = !func && !(c->flags & FN_MODULE) && self == UNDEF ? of(vm.global) : self; break;
            case OP_CALLEE: *sp++ = of(func); break;
            case OP_NEWTARGET: *sp++ = target; break;
            case OP_ARGS: {
                Obj* a = jsObject(vm, vm.protos[PR_OBJECT], O_ARGUMENTS);
                for (JsV& s : a->slot.s) s = UNDEF;
                *sp = of(a);
                if (argc && !roomForElems(vm, a, static_cast<uint32_t>(argc))) FAIL;
                for (int i = 0; i < argc; i++) a->elems[i] = args[i];
                a->elemN = static_cast<uint32_t>(argc);
                jsDefine(vm, a, of(vm.at.length_), ofInt(argc), P_METHOD);
                jsDefine(vm, a, of(vm.sym.iterator_), jsGet(vm, of(vm.protos[PR_ARRAY]), "values"), P_METHOD);
                if (!strict && func) jsDefine(vm, a, of(vm.at.callee_), of(func), P_METHOD);
                CHECK;
                sp++;
                break;
            }
            case OP_REST: {
                int from = u16(pc);
                pc += 2;
                Obj* a = jsArray(vm, argc > from ? static_cast<uint32_t>(argc - from) : 0);
                CHECK;
                for (int i = from; i < argc; i++) jsPush(vm, a, args[i]);
                *sp++ = of(a);
                break;
            }
            case OP_ARGCOUNT: pc += 2; *sp++ = ofInt(argc); break;

            case OP_GETFIELD: {
                JsV key = K(pc), o = sp[-1];
                pc += 4;
                if (isObj(o)) {
                    // Straight through the usual objects.
                    Obj* k = objOf(o);
                    Prop* p = nullptr;
                    while (k && !k->ex && !(k->b & OF_LAZY) && (k->a != O_ARRAY || key != of(vm.at.length_)) && !(p = findProp(k, key))) k = k->proto;
                    if (!k) { sp[-1] = UNDEF; break; }
                    if (p && !(p->fl & P_ACCESSOR)) { sp[-1] = p->v; break; }
                    JsV v = jsGetFrom(vm, k, key, o);
                    CHECK;
                    sp[-1] = v;
                    break;
                }
                JsV v = jsGet(vm, o, key);
                CHECK;
                sp[-1] = v;
                break;
            }
            case OP_GETMETHOD: { JsV o = sp[-1], v = jsGet(vm, o, K(pc)); CHECK; sp[-1] = v; *sp++ = o; pc += 4; break; }
            case OP_PUTFIELD: {
                JsV key = K(pc), o = sp[-2], v = sp[-1];
                pc += 4;
                if (isObj(o) && !objOf(o)->ex) if (Prop* p = findProp(objOf(o), key)) if ((p->fl & (P_WRITE | P_ACCESSOR)) == P_WRITE) { p->v = v; sp[-2] = v; sp--; break; }
                if (!jsPut(vm, o, key, v, strict)) FAIL;
                sp[-2] = v;
                sp--;
                break;
            }
            case OP_GETELEM: case OP_GETELEM2: {
                JsV o = sp[-2], k = sp[-1], v;
                if (isInt(k) && isObj(o) && !objOf(o)->ex && static_cast<uint32_t>(intOf(k)) < objOf(o)->elemN && objOf(o)->elems[intOf(k)] != HOLE) v = objOf(o)->elems[intOf(k)];
                else if (isInt(k) && isObj(o) && objOf(o)->a == O_TYPED && jsTypedGet(vm, objOf(o), static_cast<uint32_t>(intOf(k)), &v)) {}
                else {
                    if (isNullish(o)) { jsGet(vm, o, isObj(k) ? of(vm.at.object_) : jsKey(vm, k)); FAIL; }
                    k = jsKey(vm, k);
                    CHECK;
                    if (op == OP_GETELEM2) sp[-1] = k;
                    v = jsGet(vm, o, k);
                    CHECK;
                }
                if (op == OP_GETELEM2) *sp++ = v; else { sp[-2] = v; sp--; }
                break;
            }
            case OP_GETMETHODEL: { JsV o = sp[-2]; if (isNullish(o)) { jsGet(vm, o, isObj(sp[-1]) ? of(vm.at.object_) : jsKey(vm, sp[-1])); FAIL; } JsV k = jsKey(vm, sp[-1]); CHECK; JsV v = jsGet(vm, o, k); CHECK; sp[-2] = v; sp[-1] = o; break; }
            case OP_PUTELEM: {
                JsV o = sp[-3], k = sp[-2], v = sp[-1];
                if (isInt(k) && isObj(o) && objOf(o)->a == O_ARRAY && !objOf(o)->b && !objOf(o)->n) {
                    uint32_t i = static_cast<uint32_t>(intOf(k));
                    if (i < objOf(o)->elemN && objOf(o)->elems[i] != HOLE) { objOf(o)->elems[i] = v; sp[-3] = v; sp -= 2; break; }
                }
                if (isInt(k) && intOf(k) >= 0 && isObj(o) && objOf(o)->a == O_TYPED) { if (!jsTypedPut(vm, objOf(o), static_cast<uint32_t>(intOf(k)), v)) FAIL; sp[-3] = v; sp -= 2; break; }
                if (!isNullish(o)) { k = jsKey(vm, k); CHECK; } else if (isObj(k)) k = of(vm.at.object_); else k = jsKey(vm, k);
                if (!jsPut(vm, o, k, v, strict)) FAIL;
                sp[-3] = v;
                sp -= 2;
                break;
            }
            case OP_DELETE: {
                JsV k = jsKey(vm, sp[-1]);
                CHECK;
                Obj* o = jsToObject(vm, sp[-2]);
                if (!o) FAIL;
                bool ok = jsDelete(vm, o, k);
                CHECK;
                if (!ok && strict) { char t[80]; keyText(vm, k, t, sizeof(t)); jsThrow(vm, E_TYPE, "'%s' cannot be deleted", t); FAIL; }
                sp[-2] = ofBool(ok);
                sp--;
                break;
            }
            case OP_TOKEY: { JsV k = jsKey(vm, sp[-1]); CHECK; sp[-1] = k; break; }
            case OP_GETPRIV: case OP_PUTPRIV: {
                JsV o = sp[op == OP_GETPRIV ? -1 : -2], key = privateKey(vm, KS(pc));
                pc += 4;
                Prop* p = isObj(o) ? findPrivate(objOf(o), key) : nullptr;
                if (!p) { char t[80]; keyText(vm, of(symOf(key)->text), t, sizeof(t)); for (char* q = t; *q; q++) if (*q == '@') *q = '\0'; jsThrow(vm, E_TYPE, "this object has no #%s", t); FAIL; }
                if (op == OP_GETPRIV) {
                    JsV v = p->v;
                    if (p->fl & P_ACCESSOR) { v = static_cast<Pair*>(ptrOf(v))->a; if (!callable(v)) { jsThrow(vm, E_TYPE, "a private property cannot be read"); FAIL; } v = jsCall(vm, v, o); CHECK; }
                    sp[-1] = v;
                } else {
                    JsV v = sp[-1];
                    if (p->fl & P_ACCESSOR) { JsV f = static_cast<Pair*>(ptrOf(p->v))->b; if (!callable(f)) { jsThrow(vm, E_TYPE, "a private property cannot be changed"); FAIL; } jsCall(vm, f, o, v); CHECK; }
                    else if (!(p->fl & P_WRITE)) { jsThrow(vm, E_TYPE, "a private method cannot be changed"); FAIL; }
                    else p->v = v;
                    sp[-2] = v;
                    sp--;
                }
                break;
            }
            case OP_DEFPRIV: { JsV key = privateKey(vm, KS(pc)); pc += 5; if (!isObj(sp[-2])) { jsThrow(vm, E_TYPE, "this is not an object"); FAIL; } jsDefine(vm, objOf(sp[-2]), key, sp[-1], P_WRITE); CHECK; sp--; break; }
            case OP_HASPRIV: { JsV key = privateKey(vm, KS(pc)); pc += 4; if (!isObj(sp[-1])) { jsThrow(vm, E_TYPE, "the right side of in is not an object"); FAIL; } sp[-1] = ofBool(findPrivate(objOf(sp[-1]), key) != nullptr); break; }
            case OP_GETSUPER: { // [this key] to [this value]
                Obj* home = func ? func->fn.home : nullptr;
                JsV k = jsKey(vm, sp[-1]);
                CHECK;
                Obj* p = home ? jsProtoOf(vm, home) : nullptr;
                JsV v = p ? jsGetFrom(vm, p, k, sp[-2]) : UNDEF;
                CHECK;
                sp[-1] = v;
                break;
            }
            case OP_PUTSUPER: { // [key value] to [value]; goes to this
                JsV k = jsKey(vm, sp[-2]);
                CHECK;
                if (!jsPut(vm, self, k, sp[-1], strict)) FAIL;
                sp[-2] = sp[-1];
                sp--;
                break;
            }

            case OP_OBJECT: *sp = of(jsObject(vm)); CHECK; sp++; break;
            case OP_ARRAY: *sp = of(jsArray(vm)); CHECK; sp++; break;
            case OP_APPEND: { Obj* a = objOf(sp[-2]); if (sp[-1] == HOLE) { if (!jsPush(vm, a, HOLE)) FAIL; } else if (!jsPush(vm, a, sp[-1])) FAIL; sp--; break; }
            case OP_SPREAD: {
                Iter i;
                Obj* a = objOf(sp[-2]);
                if (!jsIter(vm, sp[-1], &i)) FAIL;
                JsV v;
                while (jsIterNext(vm, &i, &v)) if (!jsPush(vm, a, v)) FAIL;
                CHECK;
                sp--;
                break;
            }
            case OP_INITFIELD: jsDefine(vm, objOf(sp[-2]), K(pc), sp[-1]); CHECK; if (isClass(sp[-1], O_FUNCTION) && objOf(sp[-1])->fn.code->flags & FN_METHOD && !objOf(sp[-1])->fn.home) objOf(sp[-1])->fn.home = objOf(sp[-2]); pc += 4; sp--; break;
            case OP_INITELEM: {
                JsV k = jsKey(vm, sp[-2]);
                CHECK;
                jsDefine(vm, objOf(sp[-3]), k, sp[-1]);
                CHECK;
                if (isClass(sp[-1], O_FUNCTION)) { // {[name]() {}} is called like its key
                    Obj* f = objOf(sp[-1]);
                    if (!f->fn.code->name && f->b & OF_LAZY && !findProp(f, of(vm.at.name_))) { Str* s = isSym(k) ? jsConcat(vm, jsConcat(vm, vm.at.one['['], symOf(k)->text ? symOf(k)->text : vm.at.empty), vm.at.one[']']) : jsString(vm, k); fillFunction(vm, f); jsDefine(vm, f, of(vm.at.name_), of(s), P_CONFIG); }
                    if (f->fn.code->flags & FN_METHOD && !f->fn.home) f->fn.home = objOf(sp[-3]);
                }
                sp -= 2;
                break;
            }
            case OP_INITACC: {
                JsV k = jsKey(vm, sp[-2]);
                CHECK;
                Desc d = {UNDEF, UNDEF, UNDEF, P_ENUM | P_CONFIG, static_cast<uint32_t>(P_ENUM | P_CONFIG | (*pc ? P_HASSET : P_HASGET))};
                (*pc++ ? d.set : d.get) = sp[-1];
                objOf(sp[-1])->fn.home = objOf(sp[-3]);
                jsDefineDesc(vm, objOf(sp[-3]), k, d);
                CHECK;
                sp -= 2;
                break;
            }
            case OP_INITPROTO: if (isObj(sp[-1]) || sp[-1] == NUL) objOf(sp[-2])->proto = isObj(sp[-1]) ? objOf(sp[-1]) : nullptr; sp--; break;
            case OP_COPYPROPS: case OP_RESTPROPS: {
                int skip = op == OP_RESTPROPS ? *pc++ : 0;
                JsV* keys = sp - skip;
                JsV from = op == OP_RESTPROPS ? keys[-1] : sp[-1];
                Obj* to = op == OP_RESTPROPS ? jsObject(vm) : objOf(sp[-2]);
                if (op == OP_RESTPROPS && isNullish(from)) { jsToObject(vm, from); FAIL; }
                if (!isNullish(from)) {
                    Obj* o = jsToObject(vm, from);
                    if (!o) FAIL;
                    Keys b(vm);
                    jsKeys(vm, o, b, true, true);
                    for (size_t i = 0; i < b.len && !vm.thrown; i += 8) {
                        JsV k; memcpy(&k, b.data + i, 8);
                        bool left = false;
                        for (int j = 0; j < skip; j++) left |= keys[j] == k;
                        Desc d;
                        if (left || !jsOwn(vm, o, k, &d) || !(d.fl & P_ENUM)) continue;
                        JsV v = jsGetFrom(vm, o, k, from);
                        if (!vm.thrown) jsDefine(vm, to, k, v);
                    }
                    b.release();
                    CHECK;
                }
                if (op == OP_RESTPROPS) { sp = keys; *sp++ = of(to); } else sp--;
                break;
            }

            case OP_CLOSURE: *sp = of(closure(vm, static_cast<Code*>(ptrOf(K(pc))), env, func)); CHECK; sp++; pc += 4; break;
            case OP_CLASS: { // [super constructor] to [constructor prototype]
                Obj *f = objOf(sp[-1]), *up = vm.protos[PR_OBJECT];
                JsV s = sp[-2];
                if (*pc++) {
                    if (s == NUL) up = nullptr;
                    else {
                        if (!isObj(s) || !(objOf(s)->b & OF_NEW)) { jsThrow(vm, E_TYPE, "a class cannot extend this"); FAIL; }
                        JsV p = jsGet(vm, s, of(vm.at.prototype_));
                        CHECK;
                        if (!isObj(p) && p != NUL) { jsThrow(vm, E_TYPE, "a class cannot extend this"); FAIL; }
                        up = isObj(p) ? objOf(p) : nullptr;
                        f->proto = objOf(s);
                    }
                }
                Obj* p = jsObject(vm, up);
                f->fn.home = p;
                jsDefine(vm, f, of(vm.at.prototype_), of(p), 0);
                jsDefine(vm, p, of(vm.at.constructor_), of(f), P_METHOD);
                jsDefine(vm, p, privateKey(vm, vm.at.constructor_), of(f), 0); // for super(): a page may change the other one
                CHECK;
                sp[-2] = of(f); sp[-1] = of(p);
                break;
            }
            case OP_METHOD: { // [constructor prototype key function]; 1 get, 2 set, 4 static, 8 private
                uint8_t how = *pc++;
                Obj *to = objOf(sp[how & 4 ? -4 : -3]), *f = objOf(sp[-1]);
                f->fn.home = to;
                JsV k = how & 8 ? privateKey(vm, strOf(sp[-2])) : jsKey(vm, sp[-2]);
                CHECK;
                if (!f->fn.code->name && !(how & 8)) { fillFunction(vm, f); jsDefine(vm, f, of(vm.at.name_), of(isSym(k) ? jsConcat(vm, jsConcat(vm, vm.at.one['['], symOf(k)->text ? symOf(k)->text : vm.at.empty), vm.at.one[']']) : jsString(vm, k)), P_CONFIG); }
                if (how & 8 && !(how & 4)) to = objOf(sp[-3]); // found through the prototype: see below
                if (how & 3) { Desc d = {UNDEF, UNDEF, UNDEF, P_CONFIG, static_cast<uint32_t>(P_CONFIG | P_ENUM | (how & 1 ? P_HASGET : P_HASSET))}; (how & 1 ? d.get : d.set) = sp[-1]; jsDefineDesc(vm, to, k, d); }
                else jsDefine(vm, to, k, sp[-1], how & 8 ? 0u : 5u);
                CHECK;
                sp -= 2;
                break;
            }
            case OP_FIELDS: objOf(sp[-1])->fn.home = objOf(sp[-2]); objOf(sp[-3])->fn.fields = objOf(sp[-1]); sp--; break;
            case OP_STATICS: objOf(sp[-1])->fn.home = objOf(sp[-3]); jsCall(vm, sp[-1], sp[-3]); CHECK; sp--; break;
            case OP_DEFFIELD: { JsV k = jsKey(vm, sp[-2]); CHECK; Desc d = {sp[-1], UNDEF, UNDEF, P_ALL, P_ALL | P_HASVALUE}; if (!jsDefineDesc(vm, objOf(sp[-3]), k, d)) { if (!vm.thrown) jsThrow(vm, E_TYPE, "a field cannot be defined"); FAIL; } sp -= 2; break; }
            case OP_REGEX: { JsV r = jsRegex(vm, KS(pc), KS(pc + 4)); CHECK; *sp++ = r; pc += 8; break; }
            case OP_TEMPLATE: { // see N_TAGGED in js_compile.cpp
                uint32_t i = u32(pc);
                pc += 4;
                if (!isObj(c->consts[i])) {
                    int n = intOf(c->consts[i + 1]);
                    Obj *t = jsArray(vm), *raw = jsArray(vm);
                    for (int k = 0; k < n; k++) { jsPush(vm, t, c->consts[i + 2 + static_cast<uint32_t>(k) * 2]); jsPush(vm, raw, c->consts[i + 3 + static_cast<uint32_t>(k) * 2]); }
                    raw->b |= OF_FIXED | OF_FROZEN;
                    jsDefine(vm, t, of(vm.at.raw_), of(raw), 0);
                    t->b |= OF_FIXED | OF_FROZEN;
                    CHECK;
                    c->consts[i] = of(t);
                }
                *sp++ = c->consts[i];
                break;
            }

            case OP_CALL: {
                int n = u16(pc);
                pc += 2;
                JsV r = jsCall(vm, sp[-n - 2], sp[-n - 1], sp - n, n);
                CHECK;
                sp -= n + 1;
                sp[-1] = r;
                break;
            }
            case OP_CALLSPREAD: { Obj* a = objOf(sp[-1]); JsV r = jsCall(vm, sp[-3], sp[-2], a->elems, static_cast<int>(a->elemN)); CHECK; sp -= 2; sp[-1] = r; break; }
            case OP_NEW: { int n = u16(pc); pc += 2; JsV r = jsNew(vm, sp[-n - 1], sp - n, n); CHECK; sp -= n; sp[-1] = r; break; }
            case OP_NEWSPREAD: { Obj* a = objOf(sp[-1]); JsV r = jsNew(vm, sp[-2], a->elems, static_cast<int>(a->elemN)); CHECK; sp--; sp[-1] = r; break; }
            case OP_SUPERCALL: { // [new.target arguments]
                Obj* home = func ? func->fn.home : nullptr;
                JsV cons = home ? jsGet(vm, of(home), privateKey(vm, vm.at.constructor_)) : UNDEF; // the class itself: its prototype object is `home`
                Obj* self_ = isObj(cons) ? objOf(cons) : nullptr;
                Obj* up = self_ ? jsProtoOf(vm, self_) : nullptr;
                Obj* a = objOf(sp[-1]);
                if (!up || !(up->b & OF_NEW)) { jsThrow(vm, E_TYPE, "super is not a class"); FAIL; }
                JsV r = jsNew(vm, of(up), a->elems, static_cast<int>(a->elemN), sp[-2]);
                CHECK;
                if (self_->a == O_FUNCTION && self_->fn.fields) { sp[-1] = r; jsCall(vm, of(self_->fn.fields), r); CHECK; }
                sp--;
                sp[-1] = r;
                self = r;
                break;
            }
            case OP_IMPORT: { JsV r = vm.import ? vm.import(vm, c->source, sp[-1]) : jsThrow(vm, E_TYPE, "import() does not work here"); CHECK; sp[-1] = r; break; }
            case OP_IMPORTMETA: {
                JsV known = isObj(c->source->module) ? objOf(objOf(c->source->module)->slot.s[3])->elems[3] : UNDEF;
                if (isObj(known)) { *sp++ = known; break; }
                Obj* o = jsObject(vm, nullptr);
                if (isObj(c->source->module)) objOf(objOf(c->source->module)->slot.s[3])->elems[3] = of(o);
                const char* url = c->source->url ? c->source->url : "";
                jsDefine(vm, o, of(vm.at.url_), of(jsUtf8(vm, url, strlen(url))));
                *sp++ = of(o);
                break;
            }

            case OP_JMP: {
                const uint8_t* to = c->ops + u32(pc);
                if (to <= pc && --vm.ticks < 0) { vm.ticks = 20000; if (vm.tick && vm.tick(vm)) { vm.killed = vm.thrown = true; vm.exc = UNDEF; } CHECK; }
                pc = to;
                break;
            }
            case OP_JT: case OP_JF: {
                JsV v = *--sp;
                bool t = v == TRUE_ || (v != FALSE_ && jsTrue(v));
                if (t == (op == OP_JT)) {
                    const uint8_t* to = c->ops + u32(pc);
                    if (to <= pc && --vm.ticks < 0) { vm.ticks = 20000; if (vm.tick && vm.tick(vm)) { vm.killed = vm.thrown = true; vm.exc = UNDEF; } CHECK; }
                    pc = to;
                } else pc += 4;
                break;
            }
            case OP_JTKEEP: if (jsTrue(sp[-1])) pc = c->ops + u32(pc); else { sp--; pc += 4; } break;
            case OP_JFKEEP: if (!jsTrue(sp[-1])) pc = c->ops + u32(pc); else { sp--; pc += 4; } break;
            case OP_JNNKEEP: if (!isNullish(sp[-1])) pc = c->ops + u32(pc); else { sp--; pc += 4; } break;
            case OP_JDEF: if (sp[-1] != UNDEF) pc = c->ops + u32(pc); else { sp--; pc += 4; } break;
            case OP_JNULL: if (isNullish(sp[-1])) { sp--; pc = c->ops + u32(pc); } else pc += 4; break;
            case OP_JNULL2: if (isNullish(sp[-2])) { sp -= 2; pc = c->ops + u32(pc); } else pc += 4; break;
            case OP_GOSUB: { const uint8_t* to = c->ops + u32(pc); *sp++ = ofInt(static_cast<int32_t>(pc + 4 - c->ops)); pc = to; break; }
            case OP_RETSUB: pc = c->ops + intOf(*--sp); break;
            case OP_THROW: vm.exc = *--sp; vm.thrown = true; FAIL;
            case OP_RETURN: result = *--sp; if (g) g->why = 0; goto leave;

            case OP_FORIN: { JsV i = forIn(vm, sp[-1]); CHECK; sp[-1] = i; break; }
            case OP_FORINNEXT: { JsV k; if (forInNext(vm, objOf(sp[-1]), &k)) { *sp++ = k; pc += 4; } else { CHECK; pc = c->ops + u32(pc); } break; }
            case OP_ITER: { Iter i; if (!jsIter(vm, sp[-1], &i)) FAIL; sp[-1] = i.it; *sp++ = i.next; break; }
            case OP_AITER: {
                JsV f = isNullish(sp[-1]) ? UNDEF : jsGet(vm, sp[-1], of(vm.sym.asyncIterator_));
                CHECK;
                Iter i;
                if (isNullish(f)) { if (!jsIter(vm, sp[-1], &i) || !jsAsyncFromSync(vm, &i)) FAIL; }
                else { i.it = jsCall(vm, f, sp[-1]); CHECK; if (!isObj(i.it)) { jsThrow(vm, E_TYPE, "an iterator is not an object"); FAIL; } i.next = jsGet(vm, i.it, of(vm.at.next_)); CHECK; }
                sp[-1] = i.it;
                *sp++ = i.next;
                break;
            }
            case OP_ITERNEXT: {
                Iter i = {sp[-2], sp[-1]};
                JsV v;
                bool more = jsIterNext(vm, &i, &v);
                sp[-1] = i.next;
                CHECK;
                if (more) { *sp++ = v; pc += 4; } else pc = c->ops + u32(pc);
                break;
            }
            case OP_ITERVALUE: { Iter i = {sp[-2], sp[-1]}; JsV v = UNDEF; bool more = jsIterNext(vm, &i, &v); sp[-1] = i.next; CHECK; *sp++ = more ? v : UNDEF; break; }
            case OP_ITERREST: { Iter i = {sp[-2], sp[-1]}; Obj* a = jsArray(vm); JsV v; sp[-1] = UNDEF; while (jsIterNext(vm, &i, &v)) if (!jsPush(vm, a, v)) FAIL; CHECK; *sp++ = of(a); break; }
            case OP_ITERCLOSE: { Iter i = {sp[-2], sp[-1]}; sp -= 2; jsIterClose(vm, &i); CHECK; break; }
            case OP_ITERCLOSEX: { Iter i = {sp[-3], sp[-2]}; sp[-2] = UNDEF; jsIterClose(vm, &i); if (vm.killed) FAIL; if (vm.thrown) jsTake(vm); break; }
            case OP_ITERCALL: { JsV next = sp[-1]; JsV r = next; sp[-1] = UNDEF; r = jsCall(vm, next, sp[-2]); CHECK; sp[-1] = next; *sp++ = r; break; }
            case OP_ITERCHECK: {
                JsV r = sp[-1];
                if (!isObj(r)) { jsThrow(vm, E_TYPE, "an iterator gave no object"); FAIL; }
                bool done = jsTrue(jsGet(vm, r, of(vm.at.done_)));
                CHECK;
                if (done) { sp--; sp[-1] = UNDEF; pc = c->ops + u32(pc); break; }
                JsV v = jsGet(vm, r, of(vm.at.value_));
                CHECK;
                sp[-1] = v;
                pc += 4;
                break;
            }

            case OP_INITYIELD: g->why = 1; result = UNDEF; goto suspend;
            case OP_YIELD: g->why = *pc++ ? 3 : 1; result = *--sp; goto suspend;
            case OP_AWAIT: g->why = 2; result = *--sp; goto suspend;
            case OP_STARCALL: { // [iterator next received how] to [iterator next how result]
                JsV it = sp[-4], next = sp[-3], got = sp[-2];
                int how = intOf(sp[-1]);
                JsV r;
                if (how == 0) r = jsCall(vm, next, it, got);
                else {
                    JsV f = jsGet(vm, it, how == 1 ? "return" : "throw");
                    CHECK;
                    if (isNullish(f)) {
                        if (how == 2) { Iter i = {it, next}; jsIterClose(vm, &i); if (!vm.thrown) jsThrow(vm, E_TYPE, "the iterator cannot throw"); FAIL; }
                        r = jsResult(vm, got, true);
                    } else r = jsCall(vm, f, it, got);
                }
                CHECK;
                sp[-2] = ofInt(how);
                sp[-1] = r;
                break;
            }
            case OP_STARCHECK: {
                JsV r = sp[-1];
                if (!isObj(r)) { jsThrow(vm, E_TYPE, "an iterator gave no object"); FAIL; }
                bool done = jsTrue(jsGet(vm, r, of(vm.at.done_)));
                CHECK;
                JsV v = jsGet(vm, r, of(vm.at.value_));
                CHECK;
                if (done) { bool back = intOf(sp[-2]) == 1; sp[-2] = v; sp[-1] = ofBool(back); pc = c->ops + u32(pc); }
                else { sp--; sp[-1] = v; pc += 4; }
                break;
            }

            case OP_ADD: {
                JsV a = sp[-2], b = sp[-1];
                if (isInt(a) && isInt(b)) { int32_t r; if (!__builtin_add_overflow(intOf(a), intOf(b), &r)) { sp[-2] = ofInt(r); sp--; break; } }
                if (isStr(a) && isStr(b)) a = of(jsConcat(vm, strOf(a), strOf(b))); else a = add(vm, a, b);
                CHECK;
                sp[-2] = a;
                sp--;
                break;
            }
            case OP_SUB: NUMBERS(-) goto slow;
            case OP_MUL: NUMBERS(*) goto slow;
            case OP_DIV: NUMBERS(/) goto slow;
            case OP_AND: if (isInt(sp[-2]) && isInt(sp[-1])) { sp[-2] = ofInt(intOf(sp[-2]) & intOf(sp[-1])); sp--; break; } goto slow;
            case OP_OR: if (isInt(sp[-2]) && isInt(sp[-1])) { sp[-2] = ofInt(intOf(sp[-2]) | intOf(sp[-1])); sp--; break; } goto slow;
            case OP_MOD: if (isInt(sp[-2]) && isInt(sp[-1]) && intOf(sp[-2]) >= 0 && intOf(sp[-1]) > 0) { sp[-2] = ofInt(intOf(sp[-2]) % intOf(sp[-1])); sp--; break; } goto slow;
            case OP_POW: case OP_SHL: case OP_SHR: case OP_USHR: case OP_XOR: slow: { JsV r = arithmetic(vm, op, sp[-2], sp[-1]); CHECK; sp[-2] = r; sp--; break; }
#define COMPARE(sym) { JsV a = sp[-2], b = sp[-1]; bool r; if (isInt(a) && isInt(b)) r = intOf(a) sym intOf(b); else if (isNumber(a) && isNumber(b)) r = numOf(a) sym numOf(b); else { r = less(vm, op, a, b); CHECK; } sp[-2] = ofBool(r); sp--; break; }
            case OP_LT: COMPARE(<)
            case OP_GT: COMPARE(>)
            case OP_LE: COMPARE(<=)
            case OP_GE: COMPARE(>=)
            case OP_EQ: case OP_NE: { bool r = jsLoose(vm, sp[-2], sp[-1]); CHECK; sp[-2] = ofBool(r == (op == OP_EQ)); sp--; break; }
            case OP_SEQ: case OP_SNE: { bool r = strictly(vm, sp[-2], sp[-1]); sp[-2] = ofBool(r == (op == OP_SEQ)); sp--; break; }
            case OP_IN: { if (!isObj(sp[-1])) { jsThrow(vm, E_TYPE, "the right side of in is not an object"); FAIL; } JsV k = jsKey(vm, sp[-2]); CHECK; bool r = jsHas(vm, objOf(sp[-1]), k); CHECK; sp[-2] = ofBool(r); sp--; break; }
            case OP_WITH: { // object, name: does the name mean a property of it?
                Obj* w = jsToObject(vm, sp[-2]);
                CHECK;
                const JsV k = jsKey(vm, sp[-1]);
                bool r = jsHas(vm, w, k);
                CHECK;
                if (r) { JsV u = jsGet(vm, of(w), of(vm.sym.unscopables_)); CHECK; if (isObj(u)) { u = jsGet(vm, u, k); CHECK; r = !jsTrue(u); } }
                sp[-2] = ofBool(r); sp--;
                break;
            }
            case OP_INSTANCEOF: { bool r = jsInstance(vm, sp[-2], sp[-1]); CHECK; sp[-2] = ofBool(r); sp--; break; }
            case OP_NEG: { JsV v = jsPrimitive(vm, sp[-1], 1); CHECK; if (isBig(v)) v = jsBigOp(vm, OP_NEG, v, v); else v = ofDouble(-jsNumber(vm, v)); CHECK; sp[-1] = v; break; }
            case OP_PLUS: if (!isNumber(sp[-1])) { double d = jsNumber(vm, sp[-1]); CHECK; sp[-1] = ofDouble(d); } break;
            case OP_NOT: sp[-1] = ofBool(!jsTrue(sp[-1])); break;
            case OP_BNOT: { JsV v = jsPrimitive(vm, sp[-1], 1); CHECK; if (isBig(v)) v = jsBigOp(vm, OP_BNOT, v, v); else v = ofInt(~jsInt32(vm, v)); CHECK; sp[-1] = v; break; }
            case OP_TYPEOF: sp[-1] = of(jsTypeOf(vm, sp[-1])); break;
            case OP_INC: case OP_DEC: {
                JsV v = sp[-1];
                if (isInt(v) && intOf(v) != (op == OP_INC ? 0x7FFFFFFF : -0x7FFFFFFF - 1)) { sp[-1] = ofInt(intOf(v) + (op == OP_INC ? 1 : -1)); break; }
                v = jsPrimitive(vm, v, 1);
                CHECK;
                if (isBig(v)) v = jsBigOp(vm, op, v, v); else v = ofDouble(jsNumber(vm, v) + (op == OP_INC ? 1 : -1));
                CHECK;
                sp[-1] = v;
                break;
            }
            case OP_TONUMERIC: { if (isNumber(sp[-1])) break; JsV v = jsPrimitive(vm, sp[-1], 1); CHECK; if (!isBig(v)) v = ofDouble(jsNumber(vm, v)); CHECK; sp[-1] = v; break; }
            case OP_TOSTRING: { if (isStr(sp[-1])) break; Str* s = jsString(vm, sp[-1]); CHECK; sp[-1] = of(s); break; }
            default: jsThrow(vm, E_ERROR, "internal error: opcode %d", op); FAIL;
        }
        continue;
      failed: {
            if (vm.killed) goto leave;
            uint32_t at = static_cast<uint32_t>(frame.pc - c->ops);
            const Handler* h = nullptr;
            for (uint32_t i = 0; i < c->handlerCount && !h; i++) if (at >= c->handlers[i].from && at < c->handlers[i].to) h = &c->handlers[i];
            if (!h) { if (g) g->why = 0; goto leave; }
            // The number of scopes above the function's own tells how many to leave.
            int depth = 0;
            for (Env* e = env; e != (func ? func->fn.env : nullptr) && e; e = e->up) depth++;
            for (; depth > h->env; depth--) env = env->up;
            sp = loc + c->locals + h->height;
            *sp++ = jsTake(vm);
            pc = c->ops + h->at;
        }
    }
  suspend:
    g->sp = static_cast<uint32_t>(sp - loc);
    g->pc = static_cast<uint32_t>(pc - c->ops);
    g->env = env;
    g->self = self;
  leave:
    vm.frame = frame.up;
    vm.sp = top;
    return result;
}
JsV jsRunGen(Vm& vm, Gen* g) { return run(vm, g->code, g->func, g->self, nullptr, 0, g->target, g); }
JsV jsRunCode(Vm& vm, Code* c, JsV self) { return run(vm, c, nullptr, self, nullptr, 0, UNDEF, nullptr); }

// ---------------------------------------------------------------------------
// From outside
// ---------------------------------------------------------------------------
__attribute__((noinline)) void jsEnter(Vm& vm) { // everything below the caller's frame is searched; a little above it does no harm
    uintptr_t here = reinterpret_cast<uintptr_t>(__builtin_frame_address(0));
    vm.stackTop = here + 256;
}
Source* jsSource(Vm& vm, const char* text, size_t n, const char* url, uint32_t line) {
    Source* s = static_cast<Source*>(jsCell(vm, C_SOURCE, sizeof(Source)));
    s->module = UNDEF;
    s->line = line;
    s->text = static_cast<char*>(block(vm, n + 1));
    if (!s->text) return nullptr;
    memcpy(s->text, text, n);
    s->text[n] = '\0';
    s->n = static_cast<uint32_t>(n);
    size_t u = strlen(url) + 1;
    s->url = static_cast<char*>(kmallocAny(u));
    if (s->url) memcpy(s->url, url, u);
    return s;
}
JsV jsRun(Vm& vm, const char* text, size_t n, const char* url, uint32_t line, uint16_t flags) {
    Source* s = jsSource(vm, text, n, url, line);
    Code* c = s ? jsCompile(vm, s, flags) : nullptr;
    return c ? jsRunCode(vm, c, UNDEF) : UNDEF;
}
void jsAddJob(Vm& vm, void (*f)(Vm&, JsV*), JsV a, JsV b, JsV c, JsV d) { Job j = {f, {a, b, c, d}}; vm.jobs.limit = 256u << 20; vm.jobs.append(&j, sizeof(j)); }
void jsJobs(Vm& vm) {
    while (vm.jobAt * sizeof(Job) < vm.jobs.len && !vm.killed) {
        Job j;
        memcpy(&j, vm.jobs.data + vm.jobAt * sizeof(Job), sizeof(j));
        vm.jobAt++;
        if (vm.jobAt > 4096 && vm.jobAt * sizeof(Job) * 2 > vm.jobs.len) { size_t at = vm.jobAt * sizeof(Job); for (size_t i = at; i < vm.jobs.len; i++) vm.jobs.data[i - at] = vm.jobs.data[i]; vm.jobs.len -= at; vm.jobAt = 0; }
        j.run(vm, j.a);
        if (vm.thrown && !vm.killed) jsTake(vm);
    }
    vm.jobs.len = 0;
    vm.jobAt = 0;
}
Vm* jsCreate(size_t limit) {
    Vm* vm = static_cast<Vm*>(kmallocAny(sizeof(Vm)));
    if (!vm) return nullptr;
    memset(static_cast<void*>(vm), 0, sizeof(Vm));
    static const uint32_t STACK = 128u << 10; // values
    vm->stack = static_cast<JsV*>(kmallocAny(STACK * 8));
    if (!vm->stack) { kfree(vm); return nullptr; }
    vm->sp = vm->stack;
    vm->stackEnd = vm->stack + STACK;
    vm->limit = limit;
    vm->ticks = 20000;
    vm->seed = 0x2545F491;
    vm->exc = vm->privates = vm->symbols = UNDEF;
    vm->getters = P_CONFIG;
    vm->hold = 1; // nothing is collected until everything is in place
    for (int i = 0; i < 256; i++) { char c = static_cast<char>(i); vm->at.one[i] = jsAtom(*vm, jsNarrow(*vm, &c, 1)); }
    vm->at.empty = jsAtom(*vm, jsNarrow(*vm, "", 0));
#define X(n) vm->at.n##_ = jsAtom(*vm, #n);
    JS_ATOMS(X)
#undef X
#define X(n) vm->sym.n##_ = jsSymbol(*vm, jsAtom(*vm, "Symbol." #n));
    JS_SYMBOLS(X)
#undef X
    vm->protos[PR_OBJECT] = jsObject(*vm, nullptr);
    vm->protos[PR_FUNCTION] = jsObject(*vm, vm->protos[PR_OBJECT]);
    for (int i = PR_ARRAY; i < PR_HOST; i++) vm->protos[i] = jsObject(*vm, vm->protos[PR_OBJECT], i == PR_ARRAY ? O_ARRAY : O_PLAIN);
    vm->global = jsObject(*vm);
    vm->lex = jsObject(*vm, nullptr);
    vm->privates = of(jsObject(*vm, nullptr));
    jsLibrary(*vm);
    jsLibText(*vm);
    jsLibNumber(*vm);
    jsLibData(*vm);
    jsLibAsync(*vm);
    vm->getters = P_CONFIG | P_ENUM; // those of pages are listed
    vm->hold = 0;
    if (vm->thrown) { jsDestroy(vm); return nullptr; }
    return vm;
}
void jsDestroy(Vm*& v) {
    if (!v) return;
    Vm& vm = *v;
    for (JsPage* p = vm.pages; p; p = p->next) for (uint32_t i = 0; i < p->count; i++) { Cell* c = reinterpret_cast<Cell*>(cellsOf(p) + i * p->size); if (c->kind != C_FREE) dropCell(vm, c); }
    // The blocks: found through the table, as pages move between the lists.
    for (int round = 0; round < 1; round++) {
        Buffer raw;
        for (uint32_t i = 0; i < vm.pageTableSize; i++) if (vm.pageTable[i]) if (void* r = *reinterpret_cast<void**>(vm.pageTable[i] + 48)) raw.append(&r, sizeof(r));
        for (size_t i = 0; i < raw.len; i += sizeof(void*)) kfree(*reinterpret_cast<void**>(raw.data + i));
        raw.release();
    }
    kfree(vm.pageTable); kfree(vm.marks); kfree(vm.atoms); kfree(vm.stack);
    vm.jobs.release();
    kfree(v);
    v = nullptr;
}
