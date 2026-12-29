#include <wasm.hpp>
#include <heap.hpp>
#include <string.hpp>
#include <text.hpp>

// WebAssembly 2.0 without vectors, threads and exceptions.
//
// load() reads a program and checks its tables. A function is translated when it is first
// called: from the stack machine of the format to instructions that name their places in the
// frame, which saves most of the copying. Places are 64 bits wide and carry no type. That is safe:
// numbers are only numbers, and references to functions and to objects of the page are
// numbers too, looked up and checked where they are used. So the translator watches the height of
// the stack, and the machine every access to memory, tables and frames.

Obj* jsBuffer(Vm& vm, const void* data, size_t n);
uint8_t* jsBytes(JsV v, size_t* n);

static void* kcalloc(size_t n, size_t each) { void* p = kmallocAny(n * each); if (p) memset(p, 0, n * each); return p; }

template <typename T> struct Vec {
    T* at = nullptr;
    uint32_t n = 0, cap = 0;
    T* add(uint32_t more = 1) { // zeroed; null when out of memory
        if (more > (1u << 28) || n + more > (1u << 28)) return nullptr;
        if (n + more > cap) {
            uint32_t c = cap ? cap * 2 : 16;
            while (c < n + more) c *= 2;
            if (static_cast<uint64_t>(c) * sizeof(T) > 0x40000000u) return nullptr;
            T* t = static_cast<T*>(krealloc(at, static_cast<size_t>(c) * sizeof(T)));
            if (!t) return nullptr;
            at = t; cap = c;
        }
        T* t = at + n;
        memset(static_cast<void*>(t), 0, sizeof(T) * more);
        n += more;
        return t;
    }
    bool put(T v) { T* t = add(); if (t) *t = v; return t != nullptr; }
    void release() { kfree(at); at = nullptr; n = cap = 0; }
};

enum : uint8_t { W_I32 = 0x7F, W_I64 = 0x7E, W_F32 = 0x7D, W_F64 = 0x7C, W_FUNC = 0x70, W_EXTERN = 0x6F };
enum : uint8_t { K_FUNC, K_TABLE, K_MEMORY, K_GLOBAL };
static bool isType(uint8_t t) { return (t >= W_F64 && t <= W_I32) || t == W_FUNC || t == W_EXTERN; }

struct Type { uint32_t params, results; const uint8_t* list; }; // the types of both, one after the other
struct Name { const uint8_t* t; uint32_t n; };
struct Limits { uint32_t least, most; };                        // most: NONE if it is not said
static const uint32_t NONE = 0xFFFFFFFF, PAGE = 65536, PAGES = 16384; // no more than 1 GB
struct Import { Name module, name; uint8_t kind, type, changes; uint32_t index; Limits size; }; // index: of the type
struct Export { Name name; uint8_t kind; uint32_t index; };
struct Table { uint8_t type; Limits size; };
struct GlobalDef { uint8_t type, changes; const uint8_t* start; }; // start: null if imported
struct Segment { uint8_t mode, type; bool plain; uint32_t where, count; const uint8_t *offset, *data; }; // mode 0 active, 1 passive, 2 declared; plain: a list of numbers
struct Custom { Name name; const uint8_t* data; uint32_t len; };
struct Body { const uint8_t *from, *end; };
struct Module {
    uint8_t* bytes; uint32_t len;
    Vec<Type> types; Vec<uint32_t> ids;                         // ids: the number the store has for that type
    Vec<Import> imports; Vec<Export> exports;
    Vec<uint32_t> funcs; Vec<Body> bodies;                      // funcs: the type of each, imported ones first
    Vec<Table> tables; Vec<Limits> memories; Vec<GlobalDef> globals; Vec<Segment> elems, datas; Vec<Custom> customs;
    uint32_t importedFuncs, start; bool counted; uint32_t dataCount;
};
struct Tab { Vec<uint32_t> v; uint8_t type; uint32_t most; };
struct Mem { JsV buffer; uint32_t most; };
struct Glob { uint8_t type; bool changes; uint64_t v; };
struct Inst;
struct Fn {
    uint32_t id, type;                                          // type: of the store
    Inst* in; uint32_t index;                                   // null: a function of the page
    uint32_t* code; uint32_t slots, locals;                     // code: null until it is first called
    uint32_t params, results; const uint8_t* list;
    JsV host, shown;                                            // shown: what the page sees of it
};
struct Inst { Module* m; Fn** funcs; Tab** tabs; Mem** mems; Glob** globs; bool *noElem, *noData; };
struct Frame2 { Fn* f; const uint32_t* pc; uint64_t* fp; };
struct WasmStore {
    Vec<Module*> modules; Vec<Inst*> insts; Vec<Fn*> fns; Vec<Tab*> tabs; Vec<Mem*> mems; Vec<Glob*> globs;
    Vec<Type> types;
    Vec<JsV> things; uint32_t freeThing, thingsUsed, sweepAt;   // objects of the page that programs hold: numbers + 1. A free one has the next as an int
    uint64_t *stack, *top, *end;
    Frame2* frames; uint32_t depth;
    JsV errors[3];                                              // CompileError, LinkError, RuntimeError
    int32_t ticks;
};
static const uint32_t STACK = 1u << 17, DEEP = 12000;

static JsV raise(Vm& vm, int kind, const char* text) {
    if (vm.thrown) return UNDEF;
    WasmStore* s = wasmOf(vm);
    JsV t = of(jsUtf8(vm, text, strlen(text)));
    JsV e = s && callable(s->errors[kind]) ? jsNew(vm, s->errors[kind], &t, 1) : UNDEF;
    if (vm.thrown) return UNDEF;
    vm.exc = e; vm.thrown = true;
    return UNDEF;
}

// ---------------------------------------------------------------------------
// Reading
// ---------------------------------------------------------------------------
struct In {
    const uint8_t *p, *end;
    bool bad = false;
    uint8_t byte() { if (p >= end) { bad = true; return 0; } return *p++; }
    uint32_t u32() {
        uint32_t v = 0;
        for (int s = 0; s < 35; s += 7) { uint8_t b = byte(); v |= static_cast<uint32_t>(b & 127) << s; if (!(b & 128)) { if (s == 28 && b > 15) bad = true; return v; } }
        bad = true;
        return 0;
    }
    int64_t s64(int bits) {
        uint64_t v = 0;
        for (int s = 0; s < bits; ) { uint8_t b = byte(); v |= static_cast<uint64_t>(b & 127) << s; s += 7; if (!(b & 128)) { if (s < 64 && b & 64) v |= ~0ull << s; return static_cast<int64_t>(v); } }
        bad = true;
        return 0;
    }
    const uint8_t* take(uint32_t n) { if (n > static_cast<size_t>(end - p)) { bad = true; return p; } const uint8_t* t = p; p += n; return t; }
    Name name() { uint32_t n = u32(); const uint8_t* t = take(n); return {t, bad ? 0 : n}; }
    uint32_t many(uint32_t most) { uint32_t n = u32(); if (n > most || n > static_cast<size_t>(end - p)) { bad = true; return 0; } return n; } // each takes a byte at least
    Limits limits(uint32_t most) { uint8_t f = byte(); if (f > 1) bad = true; Limits l = {u32(), NONE}; if (f & 1) { l.most = u32(); if (l.most < l.least) bad = true; } if (l.least > most) bad = true; return l; }
};
static uint32_t typeId(WasmStore& s, const Type& t) { // the same number for the same type
    for (uint32_t i = 0; i < s.types.n; i++) { const Type& k = s.types.at[i]; if (k.params == t.params && k.results == t.results && !memcmp(k.list, t.list, t.params + t.results)) return i; }
    uint8_t* list = static_cast<uint8_t*>(kmallocAny(t.params + t.results + 1)); // of its own: the module may turn out to be damaged
    if (!list) return NONE;
    memcpy(list, t.list, t.params + t.results);
    if (s.types.put({t.params, t.results, list})) return s.types.n - 1;
    kfree(list);
    return NONE;
}
static void skipConstant(In& in, const Module& m) { // what gives a first value
    for (int left = 1000; left && !in.bad; left--) switch (in.byte()) {
        case 0x0B: return;
        case 0x41: in.s64(32); break;
        case 0x42: in.s64(64); break;
        case 0x43: in.take(4); break;
        case 0x44: in.take(8); break;
        case 0x23: if (in.u32() >= m.globals.n) in.bad = true; break;
        case 0xD0: in.byte(); break;
        case 0xD2: if (in.u32() >= m.funcs.n) in.bad = true; break;
        case 0x6A: case 0x6B: case 0x6C: case 0x7C: case 0x7D: case 0x7E: break;
        default: in.bad = true;
    }
    in.bad = true;
}
static void drop(Module*& m) {
    if (!m) return;
    m->types.release(); m->ids.release(); m->imports.release(); m->exports.release(); m->funcs.release(); m->bodies.release(); m->tables.release();
    m->memories.release(); m->globals.release(); m->elems.release(); m->datas.release(); m->customs.release();
    kfree(m->bytes); kfree(m);
    m = nullptr;
}
static uint32_t* translate(const Module& m, uint32_t index, uint32_t* slots, uint32_t* locals, const char** why);

static Module* load(WasmStore& store, const uint8_t* bytes, size_t len, const char** why) {
    *why = "this is not a WebAssembly program";
    if (len < 8 || len > 0x10000000 || memcmp(bytes, "\0asm\1\0\0\0", 8)) return nullptr;
    Module* m = static_cast<Module*>(kcalloc(1, sizeof(Module)));
    uint8_t* own = static_cast<uint8_t*>(kmallocAny(len));
    if (!m || !own) { kfree(m); kfree(own); *why = "not enough memory"; return nullptr; }
    memcpy(own, bytes, len);
    m->bytes = own; m->len = static_cast<uint32_t>(len); m->start = NONE;
    In all = {own + 8, own + len};
    bool ok = true;
    uint32_t defined = 0, order = 0;
    const char* what = nullptr;
    while (ok && !all.bad && all.p < all.end) {
        const uint8_t id = all.byte();
        const uint32_t size = all.u32();
        const uint8_t* from = all.take(size);
        if (all.bad) break;
        In in = {from, from + size};
        if (id) { // each once, in this order
            static const uint8_t ORDER[] = {0, 1, 2, 3, 4, 5, 7, 8, 9, 10, 12, 13, 11};
            if (id == 13) { what = "it needs exceptions, which are not supported"; ok = false; break; }
            if (id > 12 || ORDER[id] <= order) { ok = false; break; }
            order = ORDER[id];
        }
        const uint32_t count = id && id != 8 && id != 12 ? in.many(10000000) : 0;
        if (id == 0) { Name n = in.name(); if (in.bad || !m->customs.put({n, in.p, static_cast<uint32_t>(in.end - in.p)})) ok = false; continue; }
        if (id == 8) m->start = in.u32();
        if (id == 12) { m->counted = true; m->dataCount = in.u32(); }
        if (id == 10 && count != defined) ok = false;
        for (uint32_t i = 0; i < count && ok && !in.bad; i++) switch (id) {
            case 1: {
                if (in.byte() != 0x60) { what = "it needs garbage collection, which is not supported"; ok = false; break; }
                Type t;
                uint8_t* list = const_cast<uint8_t*>(in.p); // both lists end up next to each other, over the count between them
                t.params = in.many(1000); const uint8_t* a = in.take(t.params);
                t.results = in.many(1000); const uint8_t* b = in.take(t.results);
                if (in.bad) break;
                memmove(list, a, t.params); memmove(list + t.params, b, t.results);
                t.list = list;
                for (uint32_t k = 0; k < t.params + t.results; k++) if (!isType(list[k])) { what = "it uses a kind of value that is not supported"; ok = false; }
                if (t.params > 200 || t.results > 200) ok = false;
                if (ok) { uint32_t k = typeId(store, t); ok = k != NONE && m->types.put(t) && m->ids.put(k); }
                break;
            }
            case 2: {
                Import k = {};
                k.module = in.name(); k.name = in.name(); k.kind = in.byte();
                if (k.kind == K_FUNC) { k.index = in.u32(); ok = k.index < m->types.n && m->funcs.put(k.index); m->importedFuncs++; }
                else if (k.kind == K_TABLE) { k.type = in.byte(); k.size = in.limits(NONE); ok = (k.type == W_FUNC || k.type == W_EXTERN) && m->tables.put({k.type, k.size}); }
                else if (k.kind == K_MEMORY) { k.size = in.limits(65536); ok = m->memories.put(k.size); }
                else if (k.kind == K_GLOBAL) { k.type = in.byte(); k.changes = in.byte(); ok = isType(k.type) && k.changes < 2 && m->globals.put({k.type, k.changes, nullptr}); }
                else ok = false;
                ok = ok && m->imports.put(k);
                break;
            }
            case 3: { uint32_t t = in.u32(); ok = t < m->types.n && m->funcs.put(t); defined++; break; }
            case 4: { Table t; t.type = in.byte(); t.size = in.limits(10000000); ok = (t.type == W_FUNC || t.type == W_EXTERN) && m->tables.put(t); break; }
            case 5: ok = m->memories.put(in.limits(65536)); break;
            case 6: { GlobalDef g; g.type = in.byte(); g.changes = in.byte(); g.start = in.p; skipConstant(in, *m); ok = isType(g.type) && g.changes < 2 && m->globals.put(g); break; }
            case 7: { Export e; e.name = in.name(); e.kind = in.byte(); e.index = in.u32(); ok = m->exports.put(e); break; }
            case 9: {
                Segment g = {};
                uint32_t f = in.u32();
                if (f > 7) { ok = false; break; }
                g.mode = f & 1 ? f & 2 ? 2 : 1 : 0; g.plain = !(f & 4); g.type = W_FUNC;
                if (!g.mode) { if (f & 2) g.where = in.u32(); g.offset = in.p; skipConstant(in, *m); }
                if (f & 3) { uint8_t t = in.byte(); if (f & 4) g.type = t; else if (t) in.bad = true; }
                g.count = in.many(10000000); g.data = in.p;
                for (uint32_t k = 0; k < g.count && !in.bad; k++) if (g.plain) { if (in.u32() >= m->funcs.n) in.bad = true; } else skipConstant(in, *m);
                ok = (g.mode || g.where < m->tables.n) && m->elems.put(g);
                break;
            }
            case 10: { uint32_t n = in.u32(); const uint8_t* b = in.take(n); ok = m->bodies.put({b, b + n}); break; }
            case 11: {
                Segment g = {};
                uint32_t f = in.u32();
                if (f > 2) { ok = false; break; }
                g.mode = f == 1;
                if (f == 2) g.where = in.u32();
                if (f != 1) { g.offset = in.p; skipConstant(in, *m); ok = g.where < m->memories.n; }
                g.count = in.u32(); g.data = in.take(g.count);
                ok = ok && m->datas.put(g);
                break;
            }
            default: ok = false;
        }
        if (in.bad || (ok && in.p != in.end)) ok = false;
    }
    if (all.bad) ok = false;
    if (ok && (m->bodies.n != defined || m->memories.n > 1 || (m->counted && m->dataCount != m->datas.n))) ok = false;
    if (ok && m->start != NONE && (m->start >= m->funcs.n || m->types.at[m->funcs.at[m->start]].params || m->types.at[m->funcs.at[m->start]].results)) ok = false;
    for (uint32_t i = 0; i < m->exports.n && ok; i++) { const Export& e = m->exports.at[i]; const uint32_t have[] = {m->funcs.n, m->tables.n, m->memories.n, m->globals.n}; ok = e.kind < 4 && e.index < have[e.kind]; }
    if (ok && len < 65536) for (uint32_t i = 0; i < defined && ok; i++) { // small ones are often made to see what works
        uint32_t a, b;
        uint32_t* c = translate(*m, m->importedFuncs + i, &a, &b, &what);
        ok = c != nullptr;
        kfree(c);
    }
    if (ok) return m;
    if (!what) what = "the WebAssembly program is damaged";
    *why = what;
    drop(m);
    return nullptr;
}

// ---------------------------------------------------------------------------
// Translating. The numbers of the format are kept for what counts; these are added.
// Each is followed by the places of: result, operands, and what else it needs.
// ---------------------------------------------------------------------------
enum : uint32_t {
    X_MOVE = 0x100, X_CONST, X_JMP, X_BACK, X_JZ, X_JNZ, X_SWITCH, X_CALL, X_CALLREF, X_RET, X_RET1, X_TRAP, X_SELECT, X_GETGLOB, X_PUTGLOB,
    X_ADDI, X_ANDI, X_SHLI, X_SHRI, X_SARI, X_JEQ, X_JNE, X_JLTS, X_JLTU, X_JGTS, X_JGTU, X_JLES, X_JLEU, X_JGES, X_JGEU,
    X_SIZE, X_GROW, X_TABGET, X_TABPUT, X_ISNULL, X_FUNCREF, X_FC = 0x200 // + the number after 0xFC
};
struct Ctl { uint8_t kind; bool live, reached; uint32_t height, params, results, loop, chain, other, stub, stubOf; }; // kind 0 block, 1 loop, 2 if, 3 the function; chain: jumps to its end
struct Opd { int32_t local; bool fixed; uint64_t v; };          // local: >= 0 is that one, not copied yet; fixed: a number, not written yet
struct Maker {
    const Module& m;
    In in;
    uint32_t locals;
    Vec<uint32_t> code; Vec<Opd> st; Vec<Ctl> ctl;
    uint32_t most = 0, lastTo = NONE, lastEnd = NONE;           // where the latest instruction says its result goes
    bool lost = false;                                          // out of memory
    const char* why = nullptr;

    void put(uint32_t v) { if (!code.put(v)) lost = true; }
    void op(uint32_t o, uint32_t a) { put(o); put(a); }
    void op(uint32_t o, uint32_t a, uint32_t b) { put(o); put(a); put(b); }
    void op(uint32_t o, uint32_t a, uint32_t b, uint32_t c) { put(o); put(a); put(b); put(c); }
    uint32_t slot(uint32_t i) const { return locals + i; }
    void bad(const char* t = "a function of the WebAssembly program is damaged") { in.bad = true; if (!why) why = t; }
    void settle(uint32_t i) { // the operand is really in its place
        Opd& o = st.at[i];
        if (o.local >= 0) op(X_MOVE, slot(i), static_cast<uint32_t>(o.local));
        else if (o.fixed) op(X_CONST, slot(i), static_cast<uint32_t>(o.v), static_cast<uint32_t>(o.v >> 32));
        o.local = -1; o.fixed = false;
    }
    void settleAll() { for (uint32_t i = 0; i < st.n; i++) settle(i); }
    bool room(uint32_t n) { if (st.n < ctl.at[ctl.n - 1].height + n) { bad(); return false; } return true; }
    uint32_t pop() {
        if (!room(1)) return 0;
        uint32_t i = st.n - 1;
        if (st.at[i].fixed) settle(i);
        st.n--;
        return st.at[i].local >= 0 ? static_cast<uint32_t>(st.at[i].local) : slot(i);
    }
    uint32_t push() { if (!st.put({-1, false, 0})) lost = true; if (st.n > most) most = st.n; return slot(st.n - 1); }
    void push(Opd o) { if (!st.put(o)) lost = true; if (st.n > most) most = st.n; }
    void made() { lastEnd = code.n; }                           // the instruction just written gives one result, its first place
    void to(uint32_t o) { lastTo = code.n + 1; put(o); }
    void unary(uint32_t o) { uint32_t a = pop(), d = push(); to(o); put(d); put(a); made(); }
    void binary(uint32_t o) {
        if (!room(2)) return;
        const Opd& r = st.at[st.n - 1];
        if (r.fixed) {
            uint32_t v = static_cast<uint32_t>(r.v), i = o == 0x6A ? X_ADDI : o == 0x6B ? X_ADDI : o == 0x71 ? X_ANDI : o == 0x74 ? X_SHLI : o == 0x75 ? X_SARI : o == 0x76 ? X_SHRI : 0;
            if (i) { if (o == 0x6B) v = 0 - v; if (o >= 0x74) v &= 31; st.n--; uint32_t a = pop(), d = push(); to(i); put(d); put(a); put(v); made(); return; }
        }
        uint32_t b = pop(), a = pop(), d = push();
        to(o); put(d); put(a); put(b); made();
    }
    void setLocal(uint32_t x) {
        if (x >= locals) { bad(); return; }
        if (!room(1)) return;
        Opd v = st.at[--st.n];
        const uint32_t from = slot(st.n);
        for (uint32_t i = 0; i < st.n; i++) if (st.at[i].local == static_cast<int32_t>(x)) settle(i);
        if (v.fixed) op(X_CONST, x, static_cast<uint32_t>(v.v), static_cast<uint32_t>(v.v >> 32));
        else if (v.local >= 0) { if (v.local != static_cast<int32_t>(x)) op(X_MOVE, x, static_cast<uint32_t>(v.local)); }
        else if (lastEnd == code.n && lastTo < code.n && code.at[lastTo] == from) code.at[lastTo] = x;
        else op(X_MOVE, x, from);
        lastEnd = NONE;
    }
    // Jumps. The place of a jump that is not known yet holds the one before it in the chain.
    void link(uint32_t* chain) { put(*chain); *chain = code.n - 1; }
    void patch(uint32_t chain) { while (chain && !lost) { uint32_t next = code.at[chain]; code.at[chain] = code.n; chain = next; } lastEnd = NONE; }
    void leave(uint32_t label) { // the way out to there; the stack stays as it is for what follows
        Ctl& t = ctl.at[ctl.n - 1 - label];
        const uint32_t n = t.kind == 1 ? t.params : t.results;
        if (!room(n)) return;
        const uint32_t first = t.kind == 3 ? 0 : slot(t.height), src = st.n - n;
        if (t.kind == 3 && n == 1) {
            const Opd& o = st.at[src];
            if (o.fixed) { op(X_CONST, slot(src), static_cast<uint32_t>(o.v), static_cast<uint32_t>(o.v >> 32)); op(X_RET1, slot(src)); }
            else op(X_RET1, o.local >= 0 ? static_cast<uint32_t>(o.local) : slot(src));
            return;
        }
        if (t.kind == 3) for (uint32_t i = 0; i < n; i++) { const Opd& o = st.at[src + i]; if (o.local >= 0) op(X_MOVE, slot(src + i), static_cast<uint32_t>(o.local)); } // before the locals are written over
        for (uint32_t i = 0; i < n; i++) {
            const Opd& o = st.at[src + i];
            const uint32_t d = first + i, from = o.local >= 0 && t.kind != 3 ? static_cast<uint32_t>(o.local) : slot(src + i);
            if (o.fixed) op(X_CONST, d, static_cast<uint32_t>(o.v), static_cast<uint32_t>(o.v >> 32)); else if (d != from) op(X_MOVE, d, from);
        }
        if (t.kind == 3) { put(X_RET); return; }
        if (t.kind == 1) { put(X_BACK); put(t.loop); }
        else { put(X_JMP); link(&t.chain); t.reached = true; }
    }
    // A jump that depends on the operand on top. when: jump if it is not zero. Returns the place that says where to.
    uint32_t condition(bool when) {
        const uint32_t c = pop();
        if (in.bad) return 0;
        if (lastEnd == code.n && lastTo < code.n && lastTo && code.at[lastTo] == c && c >= locals) {
            const uint32_t at = lastTo - 1, o = code.at[at];
            static const uint32_t YES[] = {X_JEQ, X_JNE, X_JLTS, X_JLTU, X_JGTS, X_JGTU, X_JLES, X_JLEU, X_JGES, X_JGEU}, NO[] = {X_JNE, X_JEQ, X_JGES, X_JGEU, X_JLES, X_JLEU, X_JGTS, X_JGTU, X_JLTS, X_JLTU};
            if (o >= 0x46 && o <= 0x4F) { uint32_t a = code.at[at + 2], b = code.at[at + 3]; code.n = at; op((when ? YES : NO)[o - 0x46], a, b, 0); lastEnd = NONE; return code.n - 1; }
            if (o == 0x45) { uint32_t a = code.at[at + 2]; code.n = at; op(when ? X_JZ : X_JNZ, a, 0); lastEnd = NONE; return code.n - 1; }
        }
        op(when ? X_JNZ : X_JZ, c, 0);
        lastEnd = NONE;
        return code.n - 1;
    }
    bool blockType(uint32_t* params, uint32_t* results) {
        const uint8_t b = in.p < in.end ? *in.p : 0;
        *params = 0;
        if (b == 0x40) { in.p++; *results = 0; return true; }
        if (isType(b)) { in.p++; *results = 1; return true; }
        const int64_t t = in.s64(33);
        if (in.bad || t < 0 || t >= m.types.n) { bad("it uses a kind of value that is not supported"); return false; }
        *params = m.types.at[t].params; *results = m.types.at[t].results;
        return true;
    }
    void block(uint8_t kind) {
        uint32_t p, r;
        if (!blockType(&p, &r)) return;
        uint32_t other = 0;
        if (kind == 2) {
            if (!room(p + 1)) return;
            for (uint32_t i = 0; i + 1 < st.n; i++) if (st.at[i].local >= 0 || st.at[i].fixed) { // these copies must not come between a comparison and its jump
                uint32_t c = pop();
                if (c >= locals) { push(); } else push({static_cast<int32_t>(c), false, 0});
                for (uint32_t k = 0; k + 1 < st.n; k++) settle(k);
                break;
            }
            other = condition(false);
        } else { if (!room(p)) return; settleAll(); }
        Ctl c = {};
        c.kind = kind; c.live = true; c.height = st.n - p; c.params = p; c.results = r; c.other = other; c.loop = code.n;
        if (!ctl.put(c) || ctl.n > 5000) { lost = true; return; }
        lastEnd = NONE;
    }
    void dead() { st.n = ctl.at[ctl.n - 1].height; ctl.at[ctl.n - 1].live = false; }
    void otherwise() { // else
        Ctl& c = ctl.at[ctl.n - 1];
        if (c.kind != 2 || !c.other) { bad(); return; }
        if (c.live) { if (st.n != c.height + c.results) { bad(); return; } settleAll(); put(X_JMP); link(&c.chain); c.reached = true; }
        code.at[c.other] = code.n; c.other = 0; c.live = true; lastEnd = NONE;
        for (uint32_t i = c.height; i < c.height + c.params; i++) if (i >= st.n) push();
        st.n = c.height + c.params;
        for (uint32_t i = c.height; i < st.n; i++) st.at[i] = {-1, false, 0};
    }
    void finish() { // end
        Ctl c = ctl.at[ctl.n - 1];
        if (c.live && st.n != c.height + c.results) { bad(); return; }
        if (c.kind == 3) { if (c.live) leave(0); ctl.n--; return; }
        if (c.live) settleAll();
        if (c.kind == 2 && c.other) { if (c.params != c.results) { bad(); return; } code.at[c.other] = code.n; c.live = true; }
        patch(c.chain);
        ctl.n--;
        while (st.n < c.height + c.results && !lost) push();
        st.n = c.height + c.results;
        for (uint32_t i = c.height; i < st.n; i++) st.at[i] = {-1, false, 0};
        if (!c.live && !c.reached) dead();
    }
    void call(const Type& t, uint32_t kind, uint32_t what, uint32_t table, uint32_t index) { // the operands lie in a row at the end
        if (!room(t.params)) return;
        for (uint32_t i = st.n - t.params; i < st.n; i++) settle(i);
        st.n -= t.params;
        const uint32_t base = slot(st.n);
        if (kind == X_CALL) op(X_CALL, what, base); else { op(X_CALLREF, what, base, table); put(index); }
        for (uint32_t i = 0; i < t.results; i++) push();
        lastEnd = NONE;
    }
    uint32_t offset() { uint32_t align = in.u32(); if (align > 4) bad(align & 64 ? "it uses more than one memory, which is not supported" : nullptr); return in.u32(); }
    void skip(uint32_t o); // over what follows an instruction that is never reached
    void one(uint32_t o);
    bool run(uint32_t index);
};
void Maker::skip(uint32_t o) {
    if (o == 0x0E) { uint32_t n = in.many(1000000); for (uint32_t i = 0; i <= n && !in.bad; i++) in.u32(); }
    else if (o == 0x0C || o == 0x0D || o == 0x10 || (o >= 0x20 && o <= 0x26) || o == 0xD2) in.u32();
    else if (o == 0x11) { in.u32(); in.u32(); }
    else if (o == 0x1C) in.take(in.u32());
    else if (o >= 0x28 && o <= 0x3E) { in.u32(); in.u32(); }
    else if (o == 0x3F || o == 0x40 || o == 0xD0) in.byte();
    else if (o == 0x41) in.s64(32);
    else if (o == 0x42) in.s64(64);
    else if (o == 0x43) in.take(4);
    else if (o == 0x44) in.take(8);
    else if (o == 0xFC) { uint32_t k = in.u32(); if (k > 17) bad(); if (k == 8 || k == 10 || k == 12 || k == 14) { in.u32(); in.u32(); } else if (k > 8) in.u32(); }
    else if ((o > 0xC4 && o != 0xD1) || (o > 0x11 && o < 0x1A) || (o > 0x05 && o < 0x0B)) bad("it uses instructions that are not supported");
}
void Maker::one(uint32_t o) {
    switch (o) {
        case 0x00: put(X_TRAP); dead(); return;
        case 0x01: return;
        case 0x02: block(0); return;
        case 0x03: block(1); return;
        case 0x04: block(2); return;
        case 0x0C: { uint32_t l = in.u32(); if (l >= ctl.n) { bad(); return; } leave(l); dead(); lastEnd = NONE; return; }
        case 0x0D: {
            uint32_t l = in.u32();
            if (l >= ctl.n || !room(1)) { bad(); return; }
            Ctl& t = ctl.at[ctl.n - 1 - l];
            const uint32_t n = t.kind == 1 ? t.params : t.results;
            if (!n && t.kind == 0) { uint32_t at = condition(true); if (in.bad || lost) return; code.at[at] = t.chain; t.chain = at; t.reached = true; return; }
            if (!n && t.kind == 2) { uint32_t at = condition(true); if (in.bad || lost) return; code.at[at] = t.chain; t.chain = at; t.reached = true; return; }
            const uint32_t at = condition(false);
            if (in.bad || lost) return;
            leave(l);
            if (!lost) code.at[at] = code.n;
            lastEnd = NONE;
            return;
        }
        case 0x0E: {
            const uint32_t n = in.many(1000000), what = pop();
            if (in.bad) return;
            op(X_SWITCH, what, n);
            const uint32_t list = code.n;
            if (!code.add(n + 1)) { lost = true; return; }
            for (uint32_t i = 0; i <= n && !in.bad && !lost; i++) {
                const uint32_t l = in.u32();
                if (l >= ctl.n) { bad(); return; }
                Ctl& t = ctl.at[ctl.n - 1 - l];
                if (t.stubOf != list) { t.stubOf = list; t.stub = code.n; leave(l); }
                if (!lost) code.at[list + i] = ctl.at[ctl.n - 1 - l].stub;
            }
            dead(); lastEnd = NONE;
            return;
        }
        case 0x0F: leave(ctl.n - 1); dead(); lastEnd = NONE; return;
        case 0x10: { uint32_t f = in.u32(); if (f >= m.funcs.n) { bad(); return; } call(m.types.at[m.funcs.at[f]], X_CALL, f, 0, 0); return; }
        case 0x11: { uint32_t t = in.u32(), k = in.u32(); if (t >= m.types.n || k >= m.tables.n) { bad(); return; } uint32_t i = pop(); call(m.types.at[t], X_CALLREF, m.ids.at[t], k, i); return; }
        case 0x1A: if (room(1)) st.n--; return;
        case 0x1C: if (in.u32() != 1) { bad(); return; } in.byte(); [[fallthrough]];
        case 0x1B: { if (!room(3)) return; uint32_t c = pop(), b = pop(), a = pop(), d = push(); to(X_SELECT); put(d); put(a); put(b); put(c); made(); return; }
        case 0x20: { uint32_t x = in.u32(); if (x >= locals) { bad(); return; } push({static_cast<int32_t>(x), false, 0}); return; }
        case 0x21: setLocal(in.u32()); return;
        case 0x22: { uint32_t x = in.u32(); setLocal(x); if (!in.bad) push({static_cast<int32_t>(x), false, 0}); return; }
        case 0x23: { uint32_t x = in.u32(); if (x >= m.globals.n) { bad(); return; } uint32_t d = push(); to(X_GETGLOB); put(d); put(x); made(); return; }
        case 0x24: { uint32_t x = in.u32(); if (x >= m.globals.n || !m.globals.at[x].changes) { bad(); return; } uint32_t a = pop(); op(X_PUTGLOB, x, a); return; }
        case 0x25: { uint32_t t = in.u32(); if (t >= m.tables.n) { bad(); return; } uint32_t a = pop(), d = push(); to(X_TABGET); put(d); put(a); put(t); made(); return; }
        case 0x26: { uint32_t t = in.u32(); if (t >= m.tables.n) { bad(); return; } uint32_t v = pop(), a = pop(); op(X_TABPUT, a, v, t); return; }
        case 0x3F: { if (in.byte() || !m.memories.n) { bad(); return; } uint32_t d = push(); to(X_SIZE); put(d); made(); return; }
        case 0x40: { if (in.byte() || !m.memories.n) { bad(); return; } uint32_t a = pop(), d = push(); op(X_GROW, d, a); return; }
        case 0x41: push({-1, true, static_cast<uint32_t>(in.s64(32))}); return;
        case 0x42: push({-1, true, static_cast<uint64_t>(in.s64(64))}); return;
        case 0x43: { uint32_t v = 0; const uint8_t* p = in.take(4); if (!in.bad) memcpy(&v, p, 4); push({-1, true, v}); return; }
        case 0x44: { uint64_t v = 0; const uint8_t* p = in.take(8); if (!in.bad) memcpy(&v, p, 8); push({-1, true, v}); return; }
        case 0xD0: in.byte(); push({-1, true, 0}); return;
        case 0xD1: unary(X_ISNULL); return;
        case 0xD2: { uint32_t f = in.u32(); if (f >= m.funcs.n) { bad(); return; } uint32_t d = push(); to(X_FUNCREF); put(d); put(f); made(); return; }
        case 0xFC: {
            const uint32_t k = in.u32();
            if (k < 8) { unary(X_FC + k); return; }
            uint32_t x = 0, y = 0;
            switch (k) {
                case 8: x = in.u32(); y = in.u32(); if (!m.counted || x >= m.dataCount || y >= m.memories.n) bad(); break;
                case 9: x = in.u32(); if (!m.counted || x >= m.dataCount) bad(); break;
                case 10: x = in.u32(); y = in.u32(); if (x || y || !m.memories.n) bad(); break;
                case 11: x = in.u32(); if (x || !m.memories.n) bad(); break;
                case 12: x = in.u32(); y = in.u32(); if (x >= m.elems.n || y >= m.tables.n) bad(); break;
                case 13: x = in.u32(); if (x >= m.elems.n) bad(); break;
                case 14: x = in.u32(); y = in.u32(); if (x >= m.tables.n || y >= m.tables.n) bad(); break;
                case 15: case 16: case 17: x = in.u32(); if (x >= m.tables.n) bad(); break;
                default: bad("it uses instructions that are not supported");
            }
            if (in.bad) return;
            if (k == 9 || k == 13) { op(X_FC + k, x); return; }
            if (k == 16) { uint32_t d = push(); op(X_FC + k, d, x); return; }
            if (k == 15) { uint32_t n = pop(), v = pop(), d = push(); op(X_FC + k, d, v, n); put(x); return; }
            if (!room(3)) return;
            uint32_t c = pop(), b = pop(), a = pop();
            op(X_FC + k, a, b, c); put(x); put(y);
            return;
        }
        default: break;
    }
    if (o >= 0x28 && o <= 0x3E) {
        if (!m.memories.n) { bad(); return; }
        const uint32_t at = offset();
        if (o < 0x36) { uint32_t a = pop(), d = push(); to(o); put(d); put(a); put(at); made(); }
        else { uint32_t v = pop(), a = pop(); op(o, a, v, at); }
        return;
    }
    if (o < 0x45 || o > 0xC4) { bad(o == 0xFD ? "it uses vectors, which are not supported" : "it uses instructions that are not supported"); return; }
    const bool single = o == 0x45 || o == 0x50 || (o >= 0x67 && o <= 0x69) || (o >= 0x79 && o <= 0x7B) || (o >= 0x8B && o <= 0x91) || (o >= 0x99 && o <= 0x9F) || o >= 0xA7;
    if (single) unary(o); else binary(o);
}
bool Maker::run(uint32_t index) {
    const Type& t = m.types.at[m.funcs.at[index]];
    locals = t.params;
    const uint32_t groups = in.many(50000);
    for (uint32_t i = 0; i < groups && !in.bad; i++) { uint32_t n = in.u32(); uint8_t k = in.byte(); if (n > 50000 || locals + n > 50000 || !isType(k)) bad(k == 0x7B ? "it uses vectors, which are not supported" : nullptr); else locals += n; }
    Ctl c = {};
    c.kind = 3; c.live = true; c.results = t.results;
    put(X_TRAP); // so that no place is 0
    if (!ctl.put(c)) lost = true;
    uint32_t nested = 0;
    while (ctl.n && !in.bad && !lost) {
        const uint32_t o = in.byte();
        if (in.bad) break;
        if (!ctl.at[ctl.n - 1].live) { // nobody gets here
            if (o >= 0x02 && o <= 0x04) { uint32_t a, b; blockType(&a, &b); nested++; }
            else if (nested) { if (o == 0x0B) nested--; else if (o != 0x05) skip(o); }
            else if (o == 0x05) otherwise();
            else if (o == 0x0B) finish();
            else skip(o);
            continue;
        }
        if (o == 0x05) otherwise(); else if (o == 0x0B) finish(); else one(o);
    }
    return !in.bad && !lost && in.p == in.end;
}
static uint32_t* translate(const Module& m, uint32_t index, uint32_t* slots, uint32_t* locals, const char** why) {
    const Body& b = m.bodies.at[index - m.importedFuncs];
    Maker k = {m, {b.from, b.end}, 0, {}, {}, {}};
    const bool ok = k.run(index);
    const Type& t = m.types.at[m.funcs.at[index]];
    k.st.release(); k.ctl.release();
    if (!ok) { *why = k.lost ? "not enough memory" : k.why ? k.why : "a function of the WebAssembly program is damaged"; k.code.release(); return nullptr; }
    *locals = k.locals;
    *slots = (k.locals + k.most > t.results ? k.locals + k.most : t.results) + 1;
    uint32_t* c = static_cast<uint32_t*>(krealloc(k.code.at, static_cast<size_t>(k.code.n) * 4));
    return c ? c : k.code.at;
}

// ---------------------------------------------------------------------------
// Values between programs and the page
// ---------------------------------------------------------------------------
static void sweepThings(WasmStore& s) { // those that no program holds any more. Numbers that only look like one keep it too
    if (s.thingsUsed < s.sweepAt) return;
    uint8_t* held = static_cast<uint8_t*>(kcalloc(s.things.n / 8 + 1, 1));
    if (!held) return;
    auto hold = [&](uint64_t v) { if (v && v <= s.things.n) held[(v - 1) >> 3] |= static_cast<uint8_t>(1u << ((v - 1) & 7)); };
    for (uint64_t* p = s.stack; p < s.top; p++) hold(static_cast<uint32_t>(*p));
    for (uint32_t i = 0; i < s.tabs.n; i++) if (s.tabs.at[i]->type == W_EXTERN) for (uint32_t k = 0; k < s.tabs.at[i]->v.n; k++) hold(s.tabs.at[i]->v.at[k]);
    for (uint32_t i = 0; i < s.globs.n; i++) if (s.globs.at[i]->type == W_EXTERN) hold(static_cast<uint32_t>(s.globs.at[i]->v));
    s.freeThing = NONE; s.thingsUsed = 0;
    for (uint32_t i = 0; i < s.things.n; i++) {
        if (held[i >> 3] >> (i & 7) & 1) { s.thingsUsed++; continue; }
        s.things.at[i] = tagged(TAG_INT, s.freeThing); // hidden from marking
        s.freeThing = i;
    }
    kfree(held);
    s.sweepAt = s.thingsUsed * 2 > 2000 ? s.thingsUsed * 2 : 2000;
}
static uint32_t putThing(Vm& vm, WasmStore& s, JsV v) {
    if (v == NUL) return 0;
    uint32_t i = s.freeThing;
    if (i != NONE) { s.freeThing = static_cast<uint32_t>(intOf(s.things.at[i])); s.things.at[i] = v; }
    else { i = s.things.n; if (!s.things.put(v)) { jsThrow(vm, E_RANGE, "not enough memory"); return 0; } }
    s.thingsUsed++;
    return i + 1;
}
static JsV callShown(Vm& vm, Args& a);
static JsV shownOf(Vm& vm, WasmStore& s, uint32_t ref) { // a function, for the page
    if (!ref || ref > s.fns.n) return NUL;
    Fn* f = s.fns.at[ref - 1];
    if (f->shown == UNDEF) { char name[12]; formatText(name, sizeof(name), "%u", f->index); Obj* o = jsFunction(vm, callShown, name, static_cast<int>(f->params), static_cast<int>(f->id)); if (!vm.thrown) f->shown = of(o); }
    return f->shown;
}
static JsV fromBits(Vm& vm, WasmStore& s, uint64_t v, uint8_t type) {
    switch (type) {
        case W_I32: return ofInt(static_cast<int32_t>(static_cast<uint32_t>(v)));
        case W_F32: { float f; uint32_t b = static_cast<uint32_t>(v); memcpy(&f, &b, 4); return ofDouble(static_cast<double>(f)); }
        case W_F64: { double d; memcpy(&d, &v, 8); return ofDouble(d); }
        case W_FUNC: return shownOf(vm, s, static_cast<uint32_t>(v));
        case W_EXTERN: return v && v <= s.things.n ? s.things.at[v - 1] : NUL;
        default: {
            const bool neg = v >> 63;
            if (neg) v = 0 - v;
            char t[24]; size_t n = sizeof(t);
            do t[--n] = static_cast<char>('0' + v % 10); while (v /= 10);
            JsV b = jsBigFrom(vm, t + n, sizeof(t) - n, 10);
            return neg && !vm.thrown ? jsBigOp(vm, OP_NEG, b, b) : b;
        }
    }
}
static uint64_t toBits(Vm& vm, WasmStore& s, JsV v, uint8_t type) { // may run code of the page, but not for W_EXTERN
    switch (type) {
        case W_I32: return static_cast<uint32_t>(isInt(v) ? intOf(v) : jsInt32(vm, v));
        case W_F32: { float f = static_cast<float>(jsNumber(vm, v)); uint32_t b; memcpy(&b, &f, 4); return b; }
        case W_F64: { double d = jsNumber(vm, v); uint64_t b; memcpy(&b, &d, 8); return b; }
        case W_I64: { JsV b = jsBig(vm, v); return vm.thrown ? 0 : jsBigBits(b); }
        case W_FUNC:
            if (v == NUL) return 0;
            if (isClass(v, O_NATIVE) && objOf(v)->nat.call == callShown) return static_cast<uint32_t>(objOf(v)->nat.magic) + 1;
            jsThrow(vm, E_TYPE, "a function of a WebAssembly program was expected");
            return 0;
        default: return putThing(vm, s, v);
    }
}

// ---------------------------------------------------------------------------
// Running
// ---------------------------------------------------------------------------
static bool growMem(Vm& vm, Mem& m, uint32_t by, uint32_t* before) { // false: refused
    size_t n = 0;
    const uint8_t* old = jsBytes(m.buffer, &n);
    const uint32_t pages = static_cast<uint32_t>(n / PAGE);
    *before = pages;
    if (by > PAGES || pages + by > PAGES || pages + by > m.most) return false;
    Obj* b = jsBuffer(vm, nullptr, (static_cast<size_t>(pages) + by) * PAGE);
    if (!b) { vm.thrown = false; vm.exc = UNDEF; return false; }
    memcpy(b->host.p, old, n);
    // Views of the old one stay safe, as its bytes go only with them; they are told that it is empty.
    objOf(m.buffer)->host.v = TRUE_;
    m.buffer = of(b);
    return true;
}
static bool growTab(Tab& t, uint32_t by, uint32_t v) {
    if (by > 10000000 || t.v.n + by > 10000000 || t.v.n + by > t.most) return false;
    if (!by) return true;
    uint32_t* p = t.v.add(by);
    if (!p) return false;
    for (uint32_t i = 0; i < by; i++) p[i] = v;
    return true;
}
static uint64_t constant(Inst& in, const uint8_t* at) {
    In r = {at, in.m->bytes + in.m->len};
    uint64_t st[16] = {};
    uint32_t n = 0;
    for (int left = 1000; left && !r.bad; left--) {
        const uint8_t o = r.byte();
        uint64_t v = 0;
        if (o == 0x0B) return n ? st[n - 1] : 0;
        if (o >= 0x6A) if (o <= 0x7E) {
            if (n < 2) return 0;
            uint64_t b = st[--n], a = st[--n];
            v = o == 0x6A || o == 0x7C ? a + b : o == 0x6B || o == 0x7D ? a - b : a * b;
            if (o < 0x70) v = static_cast<uint32_t>(v);
        }
        if (o == 0x41) v = static_cast<uint32_t>(r.s64(32));
        else if (o == 0x42) v = static_cast<uint64_t>(r.s64(64));
        else if (o == 0x43) { uint32_t k = 0; const uint8_t* p = r.take(4); if (!r.bad) memcpy(&k, p, 4); v = k; }
        else if (o == 0x44) { const uint8_t* p = r.take(8); if (!r.bad) memcpy(&v, p, 8); }
        else if (o == 0x23) { uint32_t i = r.u32(); if (i < in.m->globals.n && in.globs[i]) v = in.globs[i]->v; }
        else if (o == 0xD0) r.byte();
        else if (o == 0xD2) { uint32_t i = r.u32(); if (i < in.m->funcs.n) v = in.funcs[i]->id + 1; }
        if (n < 16) st[n++] = v;
    }
    return 0;
}
static uint32_t elemAt(Inst& in, const Segment& g, In& r) { // the next of a segment, as a reference
    if (!g.plain) { const uint8_t* at = r.p; skipConstant(r, *in.m); return static_cast<uint32_t>(constant(in, at)); }
    uint32_t i = r.u32();
    return i < in.m->funcs.n ? in.funcs[i]->id + 1 : 0;
}
static bool fillTab(Inst& in, uint32_t seg, uint32_t tab, uint32_t to, uint32_t from, uint32_t n) {
    const Segment& g = in.m->elems.at[seg];
    Tab& t = *in.tabs[tab];
    const uint32_t have = in.noElem[seg] ? 0 : g.count;
    if (static_cast<uint64_t>(from) + n > have || static_cast<uint64_t>(to) + n > t.v.n) return false;
    if (!n) return true;
    In r = {g.data, in.m->bytes + in.m->len};
    for (uint32_t i = 0; i < from + n; i++) { uint32_t v = elemAt(in, g, r); if (i >= from) t.v.at[to + i - from] = v; }
    return true;
}
static inline double rootD(double x) { double r; asm("sqrtsd %1, %0" : "=x"(r) : "x"(x)); return r; }
static inline float rootF(float x) { float r; asm("sqrtss %1, %0" : "=x"(r) : "x"(x)); return r; }
static const double TWO52 = 4503599627370496.0;
static double nearD(double x) { if (!(x < TWO52 && x > -TWO52)) return x; volatile double r = x < 0 ? x - TWO52 : x + TWO52; r = x < 0 ? r + TWO52 : r - TWO52; return __builtin_copysign(r, x); }
static double cutD(double x) { if (!(x < TWO52 && x > -TWO52)) return x; return __builtin_copysign(static_cast<double>(static_cast<int64_t>(x)), x); }
static double downD(double x) { double t = cutD(x); return t > x ? t - 1 : t; }
static double upD(double x) { double t = cutD(x); return t < x ? __builtin_copysign(t + 1, x) : t; }
static uint64_t bigU(double d) { return d >= 9223372036854775808.0 ? static_cast<uint64_t>(static_cast<int64_t>(d - 9223372036854775808.0)) ^ 1ull << 63 : static_cast<uint64_t>(static_cast<int64_t>(d)); }
template <typename T> static T leastF(T a, T b) { if (a != a || b != b) return a + b; if (a == b) return __builtin_signbit(a) ? a : b; return a < b ? a : b; }
template <typename T> static T mostF(T a, T b) { if (a != a || b != b) return a + b; if (a == b) return __builtin_signbit(a) ? b : a; return a > b ? a : b; }

static bool hostCall(Vm& vm, WasmStore& s, Fn& f, uint64_t* at) {
    JsV v[200];
    if (jsLowStack()) { jsThrow(vm, E_RANGE, "too much recursion"); return false; }
    uint64_t* const was = s.top;
    s.top = at + (f.params > f.results ? f.params : f.results) + 1;
    for (uint32_t i = 0; i < f.params; i++) { v[i] = fromBits(vm, s, at[i], f.list[i]); if (vm.thrown) { s.top = was; return false; } }
    JsV r = jsCall(vm, f.host, UNDEF, v, static_cast<int>(f.params));
    if (!vm.thrown) {
        sweepThings(s);
        const uint8_t* types = f.list + f.params;
        if (f.results == 1) { uint64_t b = toBits(vm, s, r, types[0]); at[0] = b; }
        else if (f.results) for (uint32_t i = 0; i < f.results && !vm.thrown; i++) { JsV k = jsGet(vm, r, ofInt(static_cast<int32_t>(i))); if (!vm.thrown) { uint64_t b = toBits(vm, s, k, types[i]); at[i] = b; } }
    }
    s.top = was;
    return !vm.thrown;
}
static bool ready(Vm& vm, Fn& f) { // translated
    if (f.code) return true;
    const char* why = "";
    f.code = translate(*f.in->m, f.index, &f.slots, &f.locals, &why);
    if (!f.code) raise(vm, 0, why);
    return f.code != nullptr;
}

#define U32(i) static_cast<uint32_t>(fp[pc[i]])
#define I32(i) static_cast<int32_t>(U32(i))
#define U64(i) fp[pc[i]]
#define I64(i) static_cast<int64_t>(U64(i))
static inline float asF(uint64_t v) { float f; uint32_t b = static_cast<uint32_t>(v); __builtin_memcpy(&f, &b, 4); return f; }
static inline double asD(uint64_t v) { double d; __builtin_memcpy(&d, &v, 8); return d; }
static inline uint64_t bitsF(float f) { uint32_t b; __builtin_memcpy(&b, &f, 4); return b; }
static inline uint64_t bitsD(double d) { uint64_t b; __builtin_memcpy(&b, &d, 8); return b; }
#define F32(i) asF(fp[pc[i]])
#define F64(i) asD(fp[pc[i]])
#define DO(n, value, words) case n: fp[pc[1]] = (value); pc += words; break;
#define BIN32(n, value) case n: { uint32_t a = U32(2), b = U32(3); fp[pc[1]] = static_cast<uint32_t>(value); pc += 4; break; }
#define BINS32(n, value) case n: { int32_t a = I32(2), b = I32(3); fp[pc[1]] = static_cast<uint32_t>(value); pc += 4; break; }
#define BIN64(n, value) case n: { uint64_t a = U64(2), b = U64(3); fp[pc[1]] = (value); pc += 4; break; }
#define BINS64(n, value) case n: { int64_t a = I64(2), b = I64(3); fp[pc[1]] = static_cast<uint64_t>(value); pc += 4; break; }
#define BINF(n, value) case n: { float a = F32(2), b = F32(3); fp[pc[1]] = (value); pc += 4; break; }
#define BIND(n, value) case n: { double a = F64(2), b = F64(3); fp[pc[1]] = (value); pc += 4; break; }
#define LOAD(n, T, as) case n: { uint64_t at = static_cast<uint64_t>(U32(2)) + pc[3]; if (at + sizeof(T) > size) goto outside; T v; __builtin_memcpy(&v, mem + at, sizeof(T)); fp[pc[1]] = static_cast<uint64_t>(as); pc += 4; break; }
#define STORE(n, T) case n: { uint64_t at = static_cast<uint64_t>(U32(1)) + pc[3]; if (at + sizeof(T) > size) goto outside; T v = static_cast<T>(U64(2)); __builtin_memcpy(mem + at, &v, sizeof(T)); pc += 4; break; }
#define JUMP(n, T, test) case n: { T a = static_cast<T>(U32(1)), b = static_cast<T>(U32(2)); pc = test ? code + pc[3] : pc + 4; break; }
#define CUT(n, from, low, high, value) case n: { double d = from; if (d != d) TRAP("invalid conversion to integer"); if (!(d > low && d < high)) TRAP("integer overflow"); fp[pc[1]] = (value); pc += 3; break; }
#define SAT(n, from, low, high, least, most, value) case X_FC + n: { double d = from; fp[pc[1]] = d != d ? 0 : d <= low ? (least) : d >= high ? (most) : (value); pc += 3; break; }
#define TRAP(text) do { trap = text; goto fail; } while (0)
#define FRESH() do { if (in->mems[0]) { size_t n_ = 0; mem = jsBytes(in->mems[0]->buffer, &n_); size = n_; } else { mem = nullptr; size = 0; } } while (0)

// The arguments lie at fp, and the results afterwards. False: something was thrown.
static bool run(Vm& vm, WasmStore& s, Fn* f, uint64_t* fp) {
    if (!f->in) return hostCall(vm, s, *f, fp);
    const uint32_t floor = s.depth;
    const char* trap = nullptr;
    Inst* in = nullptr;
    const uint32_t *code = nullptr, *pc = nullptr;
    uint8_t* mem = nullptr;
    uint64_t size = 0;
    goto enter;
    for (;;) switch (pc[0]) {
        case X_TRAP: TRAP("unreachable");
        case X_MOVE: fp[pc[1]] = fp[pc[2]]; pc += 3; break;
        case X_CONST: fp[pc[1]] = static_cast<uint64_t>(pc[3]) << 32 | pc[2]; pc += 4; break;
        case X_BACK: pc = code + pc[1]; if (--s.ticks < 0) goto tick; break;
        case X_JMP: pc = code + pc[1]; break;
        case X_JZ: pc = U32(1) ? pc + 3 : code + pc[2]; break;
        case X_JNZ: pc = U32(1) ? code + pc[2] : pc + 3; break;
        case X_SWITCH: { uint32_t i = U32(1), n = pc[2]; pc = code + pc[3 + (i < n ? i : n)]; break; }
        JUMP(X_JEQ, uint32_t, a == b) JUMP(X_JNE, uint32_t, a != b) JUMP(X_JLTS, int32_t, a < b) JUMP(X_JLTU, uint32_t, a < b) JUMP(X_JGTS, int32_t, a > b)
        JUMP(X_JGTU, uint32_t, a > b) JUMP(X_JLES, int32_t, a <= b) JUMP(X_JLEU, uint32_t, a <= b) JUMP(X_JGES, int32_t, a >= b) JUMP(X_JGEU, uint32_t, a >= b)
        case X_CALLREF: {
            const Tab& t = *in->tabs[pc[3]];
            const uint32_t i = U32(4);
            if (i >= t.v.n) TRAP("table index is out of bounds");
            const uint32_t r = t.v.at[i];
            if (!r || r > s.fns.n) TRAP("null function");
            f = s.fns.at[r - 1];
            if (f->type != pc[1]) TRAP("the function has another signature");
            uint64_t* base = fp + pc[2];
            s.frames[s.depth - 1].pc = pc + 5;
            fp = base;
            goto call;
        }
        case X_CALL: f = in->funcs[pc[1]]; s.frames[s.depth - 1].pc = pc + 3; fp += pc[2];
        call:
            if (!f->in) {
                if (!hostCall(vm, s, *f, fp)) goto fail;
                goto back;
            }
        enter:
            if (!f->code && !ready(vm, *f)) goto fail;
            if (s.depth >= DEEP || static_cast<size_t>(s.end - fp) < f->slots + 256u) { jsThrow(vm, E_RANGE, "too much recursion"); goto fail; }
            for (uint32_t i = f->params; i < f->locals; i++) fp[i] = 0;
            s.frames[s.depth++] = {f, nullptr, fp};
            code = f->code; pc = code + 1;
            if (f->in != in) in = f->in;
            FRESH();
            if (--s.ticks < 0) goto tick;
            break;
        case X_RET1: fp[0] = fp[pc[1]]; [[fallthrough]];
        case X_RET:
            s.depth--;
            if (s.depth == floor) return true;
        back: {
            const Frame2& k = s.frames[s.depth - 1];
            f = k.f; fp = k.fp; pc = k.pc; code = f->code; in = f->in;
            FRESH();
            break;
        }
        tick:
            s.ticks = 100000;
            if (vm.tick) {
                uint64_t* const was = s.top;
                s.top = fp + f->slots;
                const bool stop = vm.tick(vm);
                s.top = was;
                if (stop) { vm.killed = vm.thrown = true; vm.exc = UNDEF; goto fail; }
            }
            break;
        case X_SELECT: { uint64_t v = U32(4) ? U64(2) : U64(3); fp[pc[1]] = v; pc += 5; break; }
        case X_GETGLOB: fp[pc[1]] = in->globs[pc[2]]->v; pc += 3; break;
        case X_PUTGLOB: in->globs[pc[1]]->v = U64(2); pc += 3; break;
        case X_TABGET: { const Tab& t = *in->tabs[pc[3]]; uint32_t i = U32(2); if (i >= t.v.n) TRAP("table index is out of bounds"); fp[pc[1]] = t.v.at[i]; pc += 4; break; }
        case X_TABPUT: { const Tab& t = *in->tabs[pc[3]]; uint32_t i = U32(1); if (i >= t.v.n) TRAP("table index is out of bounds"); t.v.at[i] = U32(2); pc += 4; break; }
        DO(X_ISNULL, U32(2) == 0, 3)
        DO(X_FUNCREF, in->funcs[pc[2]]->id + 1, 3)
        DO(X_ADDI, static_cast<uint32_t>(U32(2) + pc[3]), 4)
        DO(X_ANDI, U32(2) & pc[3], 4)
        DO(X_SHLI, static_cast<uint32_t>(U32(2) << pc[3]), 4)
        DO(X_SHRI, U32(2) >> pc[3], 4)
        DO(X_SARI, static_cast<uint32_t>(I32(2) >> pc[3]), 4)
        DO(X_SIZE, size / PAGE, 2)
        case X_GROW: {
            uint32_t before, by = U32(2);
            uint64_t* const was = s.top;
            s.top = fp + f->slots;
            fp[pc[1]] = growMem(vm, *in->mems[0], by, &before) ? before : NONE;
            s.top = was;
            FRESH();
            pc += 3;
            break;
        }
        LOAD(0x28, uint32_t, v) LOAD(0x29, uint64_t, v) LOAD(0x2A, uint32_t, v) LOAD(0x2B, uint64_t, v)
        LOAD(0x2C, int8_t, static_cast<uint32_t>(static_cast<int32_t>(v))) LOAD(0x2D, uint8_t, v) LOAD(0x2E, int16_t, static_cast<uint32_t>(static_cast<int32_t>(v))) LOAD(0x2F, uint16_t, v)
        LOAD(0x30, int8_t, static_cast<int64_t>(v)) LOAD(0x31, uint8_t, v) LOAD(0x32, int16_t, static_cast<int64_t>(v)) LOAD(0x33, uint16_t, v) LOAD(0x34, int32_t, static_cast<int64_t>(v)) LOAD(0x35, uint32_t, v)
        STORE(0x36, uint32_t) STORE(0x37, uint64_t) STORE(0x38, uint32_t) STORE(0x39, uint64_t) STORE(0x3A, uint8_t) STORE(0x3B, uint16_t) STORE(0x3C, uint8_t) STORE(0x3D, uint16_t) STORE(0x3E, uint32_t)
        DO(0x45, U32(2) == 0, 3)
        BIN32(0x46, a == b) BIN32(0x47, a != b) BINS32(0x48, a < b) BIN32(0x49, a < b) BINS32(0x4A, a > b) BIN32(0x4B, a > b) BINS32(0x4C, a <= b) BIN32(0x4D, a <= b) BINS32(0x4E, a >= b) BIN32(0x4F, a >= b)
        DO(0x50, U64(2) == 0, 3)
        BIN64(0x51, a == b) BIN64(0x52, a != b) BINS64(0x53, a < b) BIN64(0x54, a < b) BINS64(0x55, a > b) BIN64(0x56, a > b) BINS64(0x57, a <= b) BIN64(0x58, a <= b) BINS64(0x59, a >= b) BIN64(0x5A, a >= b)
        BINF(0x5B, a == b) BINF(0x5C, a != b) BINF(0x5D, a < b) BINF(0x5E, a > b) BINF(0x5F, a <= b) BINF(0x60, a >= b)
        BIND(0x61, a == b) BIND(0x62, a != b) BIND(0x63, a < b) BIND(0x64, a > b) BIND(0x65, a <= b) BIND(0x66, a >= b)
        case 0x67: { uint32_t v = U32(2); fp[pc[1]] = v ? static_cast<uint32_t>(__builtin_clz(v)) : 32; pc += 3; break; }
        case 0x68: { uint32_t v = U32(2); fp[pc[1]] = v ? static_cast<uint32_t>(__builtin_ctz(v)) : 32; pc += 3; break; }
        DO(0x69, static_cast<uint32_t>(__builtin_popcount(U32(2))), 3)
        BIN32(0x6A, a + b) BIN32(0x6B, a - b) BIN32(0x6C, a * b)
        case 0x6D: { int32_t a = I32(2), b = I32(3); if (!b) TRAP("divide by zero"); if (b == -1 && static_cast<uint32_t>(a) == 1u << 31) TRAP("integer overflow"); fp[pc[1]] = static_cast<uint32_t>(a / b); pc += 4; break; }
        case 0x6E: { uint32_t a = U32(2), b = U32(3); if (!b) TRAP("divide by zero"); fp[pc[1]] = a / b; pc += 4; break; }
        case 0x6F: { int32_t a = I32(2), b = I32(3); if (!b) TRAP("divide by zero"); fp[pc[1]] = b == -1 ? 0 : static_cast<uint32_t>(a % b); pc += 4; break; }
        case 0x70: { uint32_t a = U32(2), b = U32(3); if (!b) TRAP("divide by zero"); fp[pc[1]] = a % b; pc += 4; break; }
        BIN32(0x71, a & b) BIN32(0x72, a | b) BIN32(0x73, a ^ b) BIN32(0x74, a << (b & 31)) BINS32(0x75, a >> (b & 31)) BIN32(0x76, a >> (b & 31)) BIN32(0x77, a << (b & 31) | a >> (-b & 31)) BIN32(0x78, a >> (b & 31) | a << (-b & 31))
        case 0x79: { uint64_t v = U64(2); fp[pc[1]] = v ? static_cast<uint32_t>(__builtin_clzll(v)) : 64; pc += 3; break; }
        case 0x7A: { uint64_t v = U64(2); fp[pc[1]] = v ? static_cast<uint32_t>(__builtin_ctzll(v)) : 64; pc += 3; break; }
        case 0x7B: { uint64_t v = U64(2); fp[pc[1]] = static_cast<uint32_t>(__builtin_popcount(static_cast<uint32_t>(v)) + __builtin_popcount(static_cast<uint32_t>(v >> 32))); pc += 3; break; }
        BIN64(0x7C, a + b) BIN64(0x7D, a - b) BIN64(0x7E, a * b)
        case 0x7F: { int64_t a = I64(2), b = I64(3); if (!b) TRAP("divide by zero"); if (b == -1 && static_cast<uint64_t>(a) == 1ull << 63) TRAP("integer overflow"); fp[pc[1]] = static_cast<uint64_t>(a / b); pc += 4; break; }
        case 0x80: { uint64_t a = U64(2), b = U64(3); if (!b) TRAP("divide by zero"); fp[pc[1]] = a / b; pc += 4; break; }
        case 0x81: { int64_t a = I64(2), b = I64(3); if (!b) TRAP("divide by zero"); fp[pc[1]] = b == -1 ? 0 : static_cast<uint64_t>(a % b); pc += 4; break; }
        case 0x82: { uint64_t a = U64(2), b = U64(3); if (!b) TRAP("divide by zero"); fp[pc[1]] = a % b; pc += 4; break; }
        BIN64(0x83, a & b) BIN64(0x84, a | b) BIN64(0x85, a ^ b) BIN64(0x86, a << (b & 63)) BINS64(0x87, a >> (b & 63)) BIN64(0x88, a >> (b & 63)) BIN64(0x89, a << (b & 63) | a >> (-b & 63)) BIN64(0x8A, a >> (b & 63) | a << (-b & 63))
        DO(0x8B, U32(2) & 0x7FFFFFFF, 3) DO(0x8C, U32(2) ^ 0x80000000, 3)
        DO(0x8D, bitsF(static_cast<float>(upD(static_cast<double>(F32(2))))), 3) DO(0x8E, bitsF(static_cast<float>(downD(static_cast<double>(F32(2))))), 3)
        DO(0x8F, bitsF(static_cast<float>(cutD(static_cast<double>(F32(2))))), 3) DO(0x90, bitsF(static_cast<float>(nearD(static_cast<double>(F32(2))))), 3) DO(0x91, bitsF(rootF(F32(2))), 3)
        BINF(0x92, bitsF(a + b)) BINF(0x93, bitsF(a - b)) BINF(0x94, bitsF(a * b)) BINF(0x95, bitsF(a / b)) BINF(0x96, bitsF(leastF(a, b))) BINF(0x97, bitsF(mostF(a, b)))
        BIN32(0x98, (a & 0x7FFFFFFF) | (b & 0x80000000))
        DO(0x99, U64(2) & ~(1ull << 63), 3) DO(0x9A, U64(2) ^ 1ull << 63, 3)
        DO(0x9B, bitsD(upD(F64(2))), 3) DO(0x9C, bitsD(downD(F64(2))), 3) DO(0x9D, bitsD(cutD(F64(2))), 3) DO(0x9E, bitsD(nearD(F64(2))), 3) DO(0x9F, bitsD(rootD(F64(2))), 3)
        BIND(0xA0, bitsD(a + b)) BIND(0xA1, bitsD(a - b)) BIND(0xA2, bitsD(a * b)) BIND(0xA3, bitsD(a / b)) BIND(0xA4, bitsD(leastF(a, b))) BIND(0xA5, bitsD(mostF(a, b)))
        BIN64(0xA6, (a & ~(1ull << 63)) | (b & 1ull << 63))
        DO(0xA7, U32(2), 3)
        CUT(0xA8, static_cast<double>(F32(2)), -2147483649.0, 2147483648.0, static_cast<uint32_t>(static_cast<int32_t>(d))) CUT(0xA9, static_cast<double>(F32(2)), -1.0, 4294967296.0, static_cast<uint32_t>(static_cast<int64_t>(d)))
        CUT(0xAA, F64(2), -2147483649.0, 2147483648.0, static_cast<uint32_t>(static_cast<int32_t>(d))) CUT(0xAB, F64(2), -1.0, 4294967296.0, static_cast<uint32_t>(static_cast<int64_t>(d)))
        DO(0xAC, static_cast<uint64_t>(static_cast<int64_t>(I32(2))), 3) DO(0xAD, U32(2), 3)
        CUT(0xAE, static_cast<double>(F32(2)), -9223372036854777856.0, 9223372036854775808.0, static_cast<uint64_t>(static_cast<int64_t>(d))) CUT(0xAF, static_cast<double>(F32(2)), -1.0, 18446744073709551616.0, bigU(d))
        CUT(0xB0, F64(2), -9223372036854777856.0, 9223372036854775808.0, static_cast<uint64_t>(static_cast<int64_t>(d))) CUT(0xB1, F64(2), -1.0, 18446744073709551616.0, bigU(d))
        DO(0xB2, bitsF(static_cast<float>(I32(2))), 3) DO(0xB3, bitsF(static_cast<float>(U32(2))), 3) DO(0xB4, bitsF(static_cast<float>(I64(2))), 3)
        case 0xB5: { uint64_t v = U64(2); fp[pc[1]] = bitsF(v >> 63 ? static_cast<float>(static_cast<int64_t>(v >> 1 | (v & 1))) * 2 : static_cast<float>(static_cast<int64_t>(v))); pc += 3; break; }
        DO(0xB6, bitsF(static_cast<float>(F64(2))), 3) DO(0xB7, bitsD(I32(2)), 3) DO(0xB8, bitsD(U32(2)), 3) DO(0xB9, bitsD(static_cast<double>(I64(2))), 3)
        case 0xBA: { uint64_t v = U64(2); fp[pc[1]] = bitsD(v >> 63 ? static_cast<double>(static_cast<int64_t>(v >> 1 | (v & 1))) * 2 : static_cast<double>(static_cast<int64_t>(v))); pc += 3; break; }
        DO(0xBB, bitsD(static_cast<double>(F32(2))), 3) DO(0xBC, U32(2), 3) DO(0xBD, U64(2), 3) DO(0xBE, U32(2), 3) DO(0xBF, U64(2), 3)
        DO(0xC0, static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(U32(2)))), 3) DO(0xC1, static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(U32(2)))), 3)
        DO(0xC2, static_cast<uint64_t>(static_cast<int64_t>(static_cast<int8_t>(U64(2)))), 3) DO(0xC3, static_cast<uint64_t>(static_cast<int64_t>(static_cast<int16_t>(U64(2)))), 3) DO(0xC4, static_cast<uint64_t>(static_cast<int64_t>(I32(2))), 3)
        SAT(0, static_cast<double>(F32(2)), -2147483648.0, 2147483647.0, 1u << 31, 0x7FFFFFFFu, static_cast<uint32_t>(static_cast<int32_t>(d))) SAT(1, static_cast<double>(F32(2)), 0, 4294967295.0, 0, NONE, static_cast<uint32_t>(static_cast<int64_t>(d)))
        SAT(2, F64(2), -2147483648.0, 2147483647.0, 1u << 31, 0x7FFFFFFFu, static_cast<uint32_t>(static_cast<int32_t>(d))) SAT(3, F64(2), 0, 4294967295.0, 0, NONE, static_cast<uint32_t>(static_cast<int64_t>(d)))
        SAT(4, static_cast<double>(F32(2)), -9223372036854775808.0, 9223372036854775808.0, 1ull << 63, ~0ull >> 1, static_cast<uint64_t>(static_cast<int64_t>(d))) SAT(5, static_cast<double>(F32(2)), 0, 18446744073709551616.0, 0, ~0ull, bigU(d))
        SAT(6, F64(2), -9223372036854775808.0, 9223372036854775808.0, 1ull << 63, ~0ull >> 1, static_cast<uint64_t>(static_cast<int64_t>(d))) SAT(7, F64(2), 0, 18446744073709551616.0, 0, ~0ull, bigU(d))
        case X_FC + 8: {
            const Segment& g = in->m->datas.at[pc[4]];
            const uint64_t d = U32(1), from = U32(2), n = U32(3), have = in->noData[pc[4]] ? 0 : g.count;
            if (from + n > have || d + n > size) goto outside;
            if (n) memcpy(mem + d, g.data + from, n);
            pc += 6; break;
        }
        case X_FC + 9: in->noData[pc[1]] = true; pc += 2; break;
        case X_FC + 10: { const uint64_t d = U32(1), from = U32(2), n = U32(3); if (from + n > size || d + n > size) goto outside; if (n) memmove(mem + d, mem + from, n); pc += 6; break; }
        case X_FC + 11: { const uint64_t d = U32(1), n = U32(3); if (d + n > size) goto outside; if (n) memset(mem + d, static_cast<int>(U32(2) & 255), n); pc += 6; break; }
        case X_FC + 12: if (!fillTab(*in, pc[4], pc[5], U32(1), U32(2), U32(3))) TRAP("table index is out of bounds"); pc += 6; break;
        case X_FC + 13: in->noElem[pc[1]] = true; pc += 2; break;
        case X_FC + 14: {
            Tab &t = *in->tabs[pc[4]], &g = *in->tabs[pc[5]];
            const uint64_t d = U32(1), from = U32(2), n = U32(3);
            if (from + n > g.v.n || d + n > t.v.n) TRAP("table index is out of bounds");
            if (n) memmove(t.v.at + d, g.v.at + from, n * 4);
            pc += 6; break;
        }
        case X_FC + 15: { Tab& t = *in->tabs[pc[4]]; const uint32_t was = t.v.n; fp[pc[1]] = growTab(t, U32(3), U32(2)) ? was : NONE; pc += 5; break; }
        case X_FC + 16: fp[pc[1]] = in->tabs[pc[2]]->v.n; pc += 3; break;
        case X_FC + 17: { Tab& t = *in->tabs[pc[4]]; const uint64_t d = U32(1), n = U32(3); if (d + n > t.v.n) TRAP("table index is out of bounds"); const uint32_t v = U32(2); for (uint64_t i = 0; i < n; i++) t.v.at[d + i] = v; pc += 6; break; }
        default: TRAP("unreachable");
        outside: TRAP("memory access out of bounds");
    }
fail:
    s.depth = floor;
    if (trap) raise(vm, 2, trap);
    return false;
}

static JsV callFn(Vm& vm, WasmStore& s, Fn* f, JsV* v, int given) {
    uint64_t own[200];
    if (jsLowStack()) return jsThrow(vm, E_RANGE, "too much recursion");
    for (int pass = 0; pass < 2; pass++) { // what may run code comes first, so that no new number of an object waits here meanwhile
        if (pass) sweepThings(s);
        for (uint32_t i = 0; i < f->params; i++) if ((f->list[i] == W_EXTERN) == (pass == 1)) { own[i] = toBits(vm, s, static_cast<int>(i) < given ? v[i] : UNDEF, f->list[i]); if (vm.thrown) return UNDEF; }
    }
    uint64_t* at = s.top;
    if (static_cast<size_t>(s.end - at) < 512) return jsThrow(vm, E_RANGE, "too much recursion");
    memcpy(at, own, f->params * sizeof(uint64_t));
    if (!run(vm, s, f, at)) return UNDEF;
    const uint8_t* types = f->list + f->params;
    if (!f->results) return UNDEF;
    if (f->results == 1) return fromBits(vm, s, at[0], types[0]);
    memcpy(own, at, f->results * sizeof(uint64_t));
    Obj* l = jsArray(vm, f->results);
    Keep keep(l);
    for (uint32_t i = 0; i < f->results && !vm.thrown; i++) jsPush(vm, l, fromBits(vm, s, own[i], types[i]));
    return vm.thrown ? UNDEF : of(l);
}
static JsV callShown(Vm& vm, Args& a) {
    WasmStore* s = wasmOf(vm);
    const uint32_t id = static_cast<uint32_t>(a.callee->nat.magic);
    return s && id < s->fns.n ? callFn(vm, *s, s->fns.at[id], a.v, a.n) : UNDEF;
}

// ---------------------------------------------------------------------------
// The tool for dom/4_window.js: what to do, then what it needs
// ---------------------------------------------------------------------------
static JsV textOf(Vm& vm, Name n) { return of(jsUtf8(vm, reinterpret_cast<const char*>(n.t), n.n)); }
template <typename T> static T* fresh(Vec<T*>& l) { T* t = static_cast<T*>(kcalloc(1, sizeof(T))); if (t && !l.put(t)) { kfree(t); return nullptr; } return t; }
static Fn* freshFn(WasmStore& s, uint32_t type) {
    Fn* f = fresh(s.fns);
    if (!f) return nullptr;
    const Type& t = s.types.at[type];
    f->id = s.fns.n - 1; f->type = type; f->params = t.params; f->results = t.results; f->list = t.list; f->host = f->shown = UNDEF;
    return f;
}
template <typename T> static uint32_t numberOf(const Vec<T*>& l, const T* t) { for (uint32_t i = 0; i < l.n; i++) if (l.at[i] == t) return i; return NONE; }

static JsV instantiate(Vm& vm, WasmStore& s, Module& m, JsV given) {
    static const char SHORT[] = "not enough memory";
    Inst* in = fresh(s.insts);
    if (!in) return jsThrow(vm, E_RANGE, SHORT);
    in->m = &m;
    in->funcs = static_cast<Fn**>(kcalloc(m.funcs.n + 1, sizeof(Fn*))); in->tabs = static_cast<Tab**>(kcalloc(m.tables.n + 1, sizeof(Tab*)));
    in->mems = static_cast<Mem**>(kcalloc(m.memories.n + 1, sizeof(Mem*))); in->globs = static_cast<Glob**>(kcalloc(m.globals.n + 1, sizeof(Glob*)));
    in->noElem = static_cast<bool*>(kcalloc(m.elems.n + 1, 1)); in->noData = static_cast<bool*>(kcalloc(m.datas.n + 1, 1));
    if (!in->funcs || !in->tabs || !in->mems || !in->globs || !in->noElem || !in->noData) return jsThrow(vm, E_RANGE, SHORT);
    uint32_t nf = 0, nt = 0, nm = 0, ng = 0;
    for (uint32_t i = 0; i < m.imports.n; i++) {
        const Import& k = m.imports.at[i];
        JsV v = jsGet(vm, given, ofInt(static_cast<int32_t>(i)));
        if (vm.thrown) return UNDEF;
        if (k.kind == K_FUNC) {
            if (!callable(v)) return raise(vm, 1, "an import is not a function");
            Fn* f = nullptr;
            if (isClass(v, O_NATIVE) && objOf(v)->nat.call == callShown && static_cast<uint32_t>(objOf(v)->nat.magic) < s.fns.n) {
                f = s.fns.at[objOf(v)->nat.magic];
                if (f->type != m.ids.at[k.index]) return raise(vm, 1, "an imported function has another signature");
            } else { f = freshFn(s, m.ids.at[k.index]); if (!f) return jsThrow(vm, E_RANGE, SHORT); f->host = v; }
            in->funcs[nf++] = f;
            continue;
        }
        const uint32_t h = isInt(v) ? static_cast<uint32_t>(intOf(v)) : NONE;
        if (k.kind == K_TABLE) {
            if (h >= s.tabs.n) return raise(vm, 1, "an import is not a table");
            Tab* t = s.tabs.at[h];
            if (t->type != k.type || t->v.n < k.size.least || t->most > k.size.most) return raise(vm, 1, "an imported table does not fit");
            in->tabs[nt++] = t;
        } else if (k.kind == K_MEMORY) {
            if (h >= s.mems.n) return raise(vm, 1, "an import is not a memory");
            Mem* t = s.mems.at[h];
            size_t n = 0;
            jsBytes(t->buffer, &n);
            if (n / PAGE < k.size.least || t->most > k.size.most) return raise(vm, 1, "an imported memory does not fit");
            in->mems[nm++] = t;
        } else {
            if (h >= s.globs.n) return raise(vm, 1, "an import is not a global");
            Glob* t = s.globs.at[h];
            if (t->type != k.type || t->changes != (k.changes != 0)) return raise(vm, 1, "an imported global does not fit");
            in->globs[ng++] = t;
        }
    }
    for (; nf < m.funcs.n; nf++) { Fn* f = freshFn(s, m.ids.at[m.funcs.at[nf]]); if (!f) return jsThrow(vm, E_RANGE, SHORT); f->in = in; f->index = nf; in->funcs[nf] = f; }
    for (; nt < m.tables.n; nt++) { Tab* t = fresh(s.tabs); if (!t) return jsThrow(vm, E_RANGE, SHORT); t->type = m.tables.at[nt].type; t->most = m.tables.at[nt].size.most; if (!growTab(*t, m.tables.at[nt].size.least, 0)) return jsThrow(vm, E_RANGE, SHORT); in->tabs[nt] = t; }
    for (; nm < m.memories.n; nm++) {
        Mem* t = fresh(s.mems);
        if (!t) return jsThrow(vm, E_RANGE, SHORT);
        t->buffer = UNDEF; t->most = m.memories.at[nm].most;
        Obj* b = m.memories.at[nm].least <= PAGES ? jsBuffer(vm, nullptr, static_cast<size_t>(m.memories.at[nm].least) * PAGE) : nullptr;
        if (!b) return vm.thrown ? UNDEF : jsThrow(vm, E_RANGE, SHORT);
        t->buffer = of(b); in->mems[nm] = t;
    }
    for (; ng < m.globals.n; ng++) { const GlobalDef& d = m.globals.at[ng]; uint64_t v = constant(*in, d.start); Glob* t = fresh(s.globs); if (!t) return jsThrow(vm, E_RANGE, SHORT); t->type = d.type; t->changes = d.changes; t->v = v; in->globs[ng] = t; }
    for (uint32_t i = 0; i < m.elems.n; i++) {
        const Segment& g = m.elems.at[i];
        if (!g.mode && !fillTab(*in, i, g.where, static_cast<uint32_t>(constant(*in, g.offset)), 0, g.count)) return raise(vm, 2, "a table is too small for the program");
        if (g.mode != 1) in->noElem[i] = true;
    }
    for (uint32_t i = 0; i < m.datas.n; i++) {
        const Segment& g = m.datas.at[i];
        if (g.mode) continue;
        size_t n = 0;
        uint8_t* p = jsBytes(in->mems[0]->buffer, &n);
        const uint64_t at = static_cast<uint32_t>(constant(*in, g.offset));
        if (at + g.count > n) return raise(vm, 2, "the memory is too small for the program");
        if (g.count) memcpy(p + at, g.data, g.count);
        in->noData[i] = true;
    }
    Obj* l = jsArray(vm, m.exports.n);
    Keep keep(l);
    for (uint32_t i = 0; i < m.exports.n && !vm.thrown; i++) {
        const Export& e = m.exports.at[i];
        jsPush(vm, l, e.kind == K_FUNC ? shownOf(vm, s, in->funcs[e.index]->id + 1) : ofInt(static_cast<int32_t>(e.kind == K_TABLE ? numberOf(s.tabs, in->tabs[e.index]) : e.kind == K_MEMORY ? numberOf(s.mems, in->mems[e.index]) : numberOf(s.globs, in->globs[e.index]))));
    }
    if (!vm.thrown && m.start != NONE) callFn(vm, s, in->funcs[m.start], nullptr, 0);
    return vm.thrown ? UNDEF : of(l);
}
static WasmStore* storeOf(Vm& vm) {
    WasmStore*& s = wasmOf(vm);
    if (s) return s;
    s = static_cast<WasmStore*>(kcalloc(1, sizeof(WasmStore)));
    if (!s) return nullptr;
    s->stack = static_cast<uint64_t*>(kmallocAny(STACK * sizeof(uint64_t)));
    s->frames = static_cast<Frame2*>(kmallocAny(DEEP * sizeof(Frame2)));
    if (!s->stack || !s->frames) { kfree(s->stack); kfree(s->frames); kfree(s); s = nullptr; return nullptr; }
    s->top = s->stack; s->end = s->stack + STACK; s->freeThing = NONE; s->sweepAt = 2000; s->ticks = 100000;
    for (JsV& e : s->errors) e = UNDEF;
    return s;
}
JsV wasmTool(Vm& vm, Args& a) {
    WasmStore* s = storeOf(vm);
    if (!s) return jsThrow(vm, E_RANGE, "not enough memory");
    const int what = isInt(a[0]) ? intOf(a[0]) : -1;
    const uint32_t h = isInt(a[1]) ? static_cast<uint32_t>(intOf(a[1])) : NONE;
    auto limit = [](JsV v) { return isNumber(v) && numOf(v) >= 0 && numOf(v) < 4294967295.0 ? static_cast<uint32_t>(numOf(v)) : NONE; };
    static const uint8_t TYPES[] = {W_I32, W_I64, W_F32, W_F64, W_FUNC, W_EXTERN};
    auto typeAt = [](JsV v) { return isInt(v) && intOf(v) >= 0 && intOf(v) < 6 ? TYPES[intOf(v)] : W_I32; };
    switch (what) {
        case 0: for (int i = 0; i < 3; i++) s->errors[i] = a[1 + i]; return UNDEF; // the classes of errors
        case 1: { // bytes: the number of the module
            size_t n = 0;
            const uint8_t* p = jsBytes(a[1], &n);
            const char* why = "";
            Module* m = p ? load(*s, p, n, &why) : nullptr;
            if (!m) return p ? raise(vm, 0, why) : jsThrow(vm, E_TYPE, "bytes were expected");
            if (!s->modules.put(m)) { return jsThrow(vm, E_RANGE, "not enough memory"); }
            return ofInt(static_cast<int32_t>(s->modules.n - 1));
        }
        case 2: case 3: { // imports, exports: name after name, with the kind
            if (h >= s->modules.n) return UNDEF;
            const Module& m = *s->modules.at[h];
            static const char* const KINDS[] = {"function", "table", "memory", "global"};
            Obj* l = jsArray(vm);
            Keep keep(l);
            for (uint32_t i = 0; i < (what == 2 ? m.imports.n : m.exports.n) && !vm.thrown; i++) {
                if (what == 2) jsPush(vm, l, textOf(vm, m.imports.at[i].module));
                jsPush(vm, l, textOf(vm, what == 2 ? m.imports.at[i].name : m.exports.at[i].name));
                jsPush(vm, l, of(jsAtom(vm, KINDS[what == 2 ? m.imports.at[i].kind : m.exports.at[i].kind])));
            }
            return vm.thrown ? UNDEF : of(l);
        }
        case 4: return h < s->modules.n && isObj(a[2]) ? instantiate(vm, *s, *s->modules.at[h], a[2]) : UNDEF;
        case 5: { // a memory
            const uint32_t least = limit(a[1]);
            Obj* b = least <= PAGES ? jsBuffer(vm, nullptr, static_cast<size_t>(least) * PAGE) : nullptr;
            if (!b) return vm.thrown ? UNDEF : jsThrow(vm, E_RANGE, "the memory is too large");
            Keep keep(b);
            Mem* m = fresh(s->mems);
            if (!m) return jsThrow(vm, E_RANGE, "not enough memory");
            m->buffer = of(b); m->most = limit(a[2]);
            return ofInt(static_cast<int32_t>(s->mems.n - 1));
        }
        case 6: return h < s->mems.n ? s->mems.at[h]->buffer : UNDEF;
        case 7: { uint32_t was; if (h >= s->mems.n) return UNDEF; return growMem(vm, *s->mems.at[h], limit(a[2]), &was) ? ofInt(static_cast<int32_t>(was)) : jsThrow(vm, E_RANGE, "the memory cannot grow that much"); }
        case 8: { // a table: type, least, most, value
            const uint8_t type = typeAt(a[1]);
            uint32_t v = static_cast<uint32_t>(toBits(vm, *s, a[4] == UNDEF ? NUL : a[4], type));
            if (vm.thrown) return UNDEF;
            Tab* t = fresh(s->tabs);
            if (!t) return jsThrow(vm, E_RANGE, "not enough memory");
            t->type = type; t->most = limit(a[3]);
            return growTab(*t, limit(a[2]), v) ? ofInt(static_cast<int32_t>(s->tabs.n - 1)) : jsThrow(vm, E_RANGE, "the table is too large");
        }
        case 9: case 10: case 11: case 12: { // table: length, get, set, grow
            if (h >= s->tabs.n) return UNDEF;
            Tab& t = *s->tabs.at[h];
            if (what == 9) return ofInt(static_cast<int32_t>(t.v.n));
            const uint32_t i = limit(a[2]);
            if (what == 10) return i < t.v.n ? fromBits(vm, *s, t.v.at[i], t.type) : jsThrow(vm, E_RANGE, "outside of the table");
            const uint32_t v = static_cast<uint32_t>(toBits(vm, *s, a[3] == UNDEF ? NUL : a[3], t.type)), was = t.v.n;
            if (vm.thrown) return UNDEF;
            if (what == 11) { if (i >= t.v.n) return jsThrow(vm, E_RANGE, "outside of the table"); t.v.at[i] = v; return UNDEF; }
            return growTab(t, i, v) ? ofInt(static_cast<int32_t>(was)) : jsThrow(vm, E_RANGE, "the table cannot grow that much");
        }
        case 13: { // a global: type, changes, value
            const uint8_t type = typeAt(a[1]);
            uint64_t v = a[3] == UNDEF && type != W_EXTERN ? 0 : toBits(vm, *s, a[3], type);
            if (vm.thrown) return UNDEF;
            Glob* g = fresh(s->globs);
            if (!g) return jsThrow(vm, E_RANGE, "not enough memory");
            g->type = type; g->changes = jsTrue(a[2]); g->v = v;
            return ofInt(static_cast<int32_t>(s->globs.n - 1));
        }
        case 14: return h < s->globs.n ? fromBits(vm, *s, s->globs.at[h]->v, s->globs.at[h]->type) : UNDEF;
        case 15: {
            if (h >= s->globs.n) return UNDEF;
            Glob& g = *s->globs.at[h];
            if (!g.changes) return jsThrow(vm, E_TYPE, "this global does not change");
            uint64_t v = toBits(vm, *s, a[2], g.type);
            if (!vm.thrown) g.v = v;
            return UNDEF;
        }
        case 16: { // sections with that name
            if (h >= s->modules.n) return UNDEF;
            const Module& m = *s->modules.at[h];
            Buffer name;
            jsText(vm, a[2], name);
            Obj* l = jsArray(vm);
            Keep keep(l);
            for (uint32_t i = 0; i < m.customs.n && !vm.thrown; i++) { const Custom& c = m.customs.at[i]; if (c.name.n == name.len && !memcmp(c.name.t, name.text(), name.len)) if (Obj* b = jsBuffer(vm, c.data, c.len)) jsPush(vm, l, of(b)); }
            name.release();
            return vm.thrown ? UNDEF : of(l);
        }
        case 18: { // a global for the import with that number among the globals of the module, from a plain number
            if (h >= s->modules.n) return UNDEF;
            const Module& m = *s->modules.at[h];
            const uint32_t i = limit(a[2]);
            if (i >= m.globals.n || m.globals.at[i].start || m.globals.at[i].changes) return raise(vm, 1, "an imported global does not fit");
            const uint8_t type = m.globals.at[i].type;
            if (type > W_I32 || type < W_F64 || (type == W_I64) != isBig(a[3])) return raise(vm, 1, "an imported global does not fit");
            uint64_t v = toBits(vm, *s, a[3], type);
            if (vm.thrown) return UNDEF;
            Glob* g = fresh(s->globs);
            if (!g) return jsThrow(vm, E_RANGE, "not enough memory");
            g->type = type; g->v = v;
            return ofInt(static_cast<int32_t>(s->globs.n - 1));
        }
        default: return UNDEF;
    }
}
void wasmMark(Vm& vm, WasmStore* s) {
    if (!s) return;
    for (JsV e : s->errors) jsMark(vm, e);
    for (uint32_t i = 0; i < s->fns.n; i++) { jsMark(vm, s->fns.at[i]->host); jsMark(vm, s->fns.at[i]->shown); }
    for (uint32_t i = 0; i < s->mems.n; i++) jsMark(vm, s->mems.at[i]->buffer);
    for (uint32_t i = 0; i < s->things.n; i++) jsMark(vm, s->things.at[i]);
}
void wasmDestroy(WasmStore*& s) {
    if (!s) return;
    for (uint32_t i = 0; i < s->modules.n; i++) drop(s->modules.at[i]);
    for (uint32_t i = 0; i < s->insts.n; i++) { Inst* k = s->insts.at[i]; kfree(k->funcs); kfree(k->tabs); kfree(k->mems); kfree(k->globs); kfree(k->noElem); kfree(k->noData); kfree(k); }
    for (uint32_t i = 0; i < s->fns.n; i++) { kfree(s->fns.at[i]->code); kfree(s->fns.at[i]); }
    for (uint32_t i = 0; i < s->tabs.n; i++) { s->tabs.at[i]->v.release(); kfree(s->tabs.at[i]); }
    for (uint32_t i = 0; i < s->mems.n; i++) kfree(s->mems.at[i]);
    for (uint32_t i = 0; i < s->globs.n; i++) kfree(s->globs.at[i]);
    for (uint32_t i = 0; i < s->types.n; i++) kfree(const_cast<uint8_t*>(s->types.at[i].list));
    s->modules.release(); s->insts.release(); s->fns.release(); s->tabs.release(); s->mems.release(); s->globs.release(); s->types.release(); s->things.release();
    kfree(s->stack); kfree(s->frames); kfree(s);
    s = nullptr;
}
