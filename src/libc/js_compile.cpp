// The tree of a script to bytecode. First every name is matched with its declaration,
// so that it is known which variables outlive their function; then the code is written.
#include "js_parse.hpp"
#include <string.hpp>

static bool same(const Str* s, const char* t) { size_t n = strlen(t); return s && s->n == n && !(s->a & S_WIDE) && memcmp(s->narrow(), t, n) == 0; }

struct Compiler {
    Vm& vm;
    JsArena& arena;
    Parser& p;
    Source* src;
    Str *sThis, *sTarget, *sArguments, *sDefault, *sResult, *sWith;
    bool failed = false, withs = false;

    void fail(uint32_t pos, const char* what) { if (failed) return; failed = true; jsThrow(vm, E_SYNTAX, "%s", what); jsSyntaxAt(vm, src, pos); }
    bool deep(uint32_t pos) { if (failed) return true; if (!jsLowStack()) return false; fail(pos, "nested too deeply"); return true; }
    template <typename T> T* make() { T* t = arena.make<T>(); if (!t && !failed) { failed = true; jsThrow(vm, E_RANGE, "out of memory"); } return t; }

    // ---- Names ----
    static uint32_t slotOf(const Scope* s, const Str* n) { return static_cast<uint32_t>(reinterpret_cast<uintptr_t>(n) >> 4) * 2654435761u % static_cast<uint32_t>(s->buckets); }
    static Variable* find(const Scope* s, const Str* n) {
        if (s->table) { for (Variable* v = s->table[slotOf(s, n)]; v; v = v->chain) if (v->name == n) return v; return nullptr; }
        for (Variable* v = s->first; v; v = v->next) if (v->name == n) return v;
        return nullptr;
    }
    Scope* scope(Scope* up, Fn* fn) { Scope* s = make<Scope>(); if (s) { s->up = up; s->fn = fn; } return s; }
    Variable* declare(Scope* s, Str* name, VarKind kind, uint32_t pos) {
        if (!s || !name) return nullptr;
        if (Variable* v = find(s, name)) {
            bool lexical = kind == V_LET || kind == V_CONST || kind == V_CLASS || kind == V_IMPORT, was = v->kind == V_LET || v->kind == V_CONST || v->kind == V_CLASS || v->kind == V_IMPORT;
            if (v->kind == V_SELF && kind != V_SELF) { v->kind = kind; return v; }
            if (kind == V_SELF) return v;
            if ((lexical || was) && !(kind == V_VAR && v->kind == V_CATCH)) fail(pos, "this name is already declared");
            if (kind == V_FUNCTION && v->kind != V_PARAM) v->kind = kind;
            return v;
        }
        Variable* v = make<Variable>();
        if (!v) return nullptr;
        v->name = name;
        v->kind = kind;
        if (s->last) s->last->next = v; else s->first = v;
        s->last = v;
        if (++s->count > 12 && (!s->table || s->count > s->buckets)) {
            int most = s->buckets ? s->buckets * 4 : 64;
            Variable** t = static_cast<Variable**>(arena.get(static_cast<size_t>(most) * sizeof(Variable*)));
            if (t) { s->table = t; s->buckets = most; for (Variable* k = s->first; k; k = k->next) if (k != v) { uint32_t h = slotOf(s, k->name); k->chain = t[h]; t[h] = k; } }
        }
        if (s->table) { uint32_t h = slotOf(s, name); v->chain = s->table[h]; s->table[h] = v; }
        return v;
    }
    void declareTarget(Scope* s, Node* n, VarKind kind) {
        if (!n || deep(n->pos)) return;
        switch (n->t) {
            case N_IDENT: declare(s, n->s, kind, n->pos); break;
            case N_ASSIGN: case N_SPREAD: declareTarget(s, n->a, kind); break;
            case N_ARRAY: for (Node* k = n->a; k; k = k->next) declareTarget(s, k, kind); break;
            case N_OBJECT: for (Node* k = n->a; k; k = k->next) declareTarget(s, k->t == N_PROP ? k->b : k->a, kind); break;
            default: break;
        }
    }
    // `var` belongs to the function, however deep it is written.
    void hoist(Scope* s, Node* n, bool top) {
        for (; n && !deep(n->pos); n = n->next) switch (n->t) {
            case N_VAR: if (n->op == V_VAR) for (Node* d = n->a; d; d = d->next) declareTarget(s, d->a, V_VAR); break;
            case N_FUNC: if (n->fl & NF_DECL && !(n->fn->flags & (FN_ASYNC | FN_GENERATOR)) && !top && !(s->fn->flags & FN_STRICT) && !find(s, n->fn->name)) declare(s, n->fn->name, V_VAR, n->pos); break;
            case N_BLOCK: hoist(s, n->a, false); break;
            case N_IF: hoist(s, n->b, false); if (n->c) hoist(s, n->c, false); break;
            case N_FOR: if (n->a) hoist(s, n->a, false); hoist(s, n->d, false); break;
            case N_FORIN: case N_FOROF: hoist(s, n->a, false); hoist(s, n->d, false); break;
            case N_WHILE: case N_DO: case N_WITH: hoist(s, n->d, false); break;
            case N_TRY: hoist(s, n->a, false); if (n->c) hoist(s, n->c, false); if (n->d) hoist(s, n->d, false); break;
            case N_SWITCH: for (Node* c = n->b; c; c = c->next) hoist(s, c->b, false); break;
            case N_LABEL: hoist(s, n->a, top); break;
            case N_EXPORT: if (n->a && !(n->fl & NF_DEFAULT)) hoist(s, n->a, top); break;
            default: break;
        }
    }
    void lexical(Scope* s, Node* n) { // let, const, class and functions directly in this list
        for (; n; n = n->next) {
            Node* k = n->t == N_EXPORT && n->a ? n->a : n;
            while (k->t == N_LABEL) k = k->a;
            if (k->t == N_VAR && k->op != V_VAR) for (Node* d = k->a; d; d = d->next) declareTarget(s, d->a, static_cast<VarKind>(k->op));
            else if (k->t == N_FUNC && k->fl & NF_DECL) declare(s, k->fn->name, V_FUNCTION, k->pos);
            else if (k->t == N_CLASS && k->fl & NF_DECL) declare(s, k->s, V_CLASS, k->pos);
            else if (k->t == N_IMPORT) for (Node* i = k->a; i; i = i->next) { declareTarget(s, i->a, V_IMPORT); if (Variable* v = find(s, i->a->s)) v->from = i, i->b = k; }
            if (n->t == N_EXPORT && n->fl & NF_DEFAULT && !(n->a->fl & NF_DECL)) declare(s, sDefault, V_LET, n->pos);
        }
    }
    static bool needsScope(Node* n) {
        for (; n; n = n->next) if ((n->t == N_VAR && n->op != V_VAR) || (n->t == N_FUNC && n->fl & NF_DECL) || (n->t == N_CLASS && n->fl & NF_DECL)) return true;
        return false;
    }
    static Scope* functionScope(Scope* s) { while (s && !s->isFunction) s = s->up; return s; }
    static Scope* ownThis(Scope* s) { // of the function whose `this` counts here; null: the program itself
        for (s = functionScope(s); s && s->fn->flags & FN_ARROW; s = functionScope(s->up)) {}
        return s && !(s->fn->flags & (FN_SCRIPT | FN_EVAL | FN_MODULE)) ? s : nullptr;
    }
    void use(Scope* s, Str* name) {
        Fn* fn = s->fn;
        for (; s; s = s->up) {
            if (s->isGlobal) return;
            if (s->isWith && s->fn != fn) s->first->captured = true;
            Variable* v = find(s, name);
            if (!v && name == sArguments && s->isFunction && !(s->fn->flags & (FN_ARROW | FN_SCRIPT | FN_EVAL | FN_MODULE))) v = declare(s, name, V_HIDDEN, 0);
            if (v) { if (s->fn != fn) v->captured = true; return; }
        }
    }
    void usePseudo(Scope* s, Str* name) { if (Scope* o = ownThis(s)) { declare(o, name, V_HIDDEN, 0); use(s, name); } }
    void resolveList(Scope* s, Node* n) { for (; n && !failed; n = n->next) resolve(s, n); }
    void resolveFn(Scope* up, Fn* f) {
        Scope* s = f->scope = scope(up, f);
        if (!s) return;
        s->isFunction = true;
        s->isGlobal = f->flags & (FN_SCRIPT | FN_EVAL);
        if (f->flags & FN_DERIVED) declare(s, sThis, V_HIDDEN, f->from);
        for (Node* k = f->params; k; k = k->next) declareTarget(s, k, V_PARAM);
        if (f->ownName) declare(s, f->name, V_SELF, f->from);
        if (!f->expression) { hoist(s, f->body, true); lexical(s, f->body); }
        resolveList(s, f->params);
        if (f->expression) resolve(s, f->body); else resolveList(s, f->body);
    }
    void resolve(Scope* s, Node* n) {
        if (!n || deep(n->pos)) return;
        n->sc = s;
        switch (n->t) {
            case N_IDENT: use(s, n->s); return;
            case N_THIS: usePseudo(s, sThis); return;
            case N_NEWTARGET: usePseudo(s, sTarget); return;
            case N_SUPER: usePseudo(s, sThis); usePseudo(s, sTarget); return;
            case N_FUNC: resolveFn(s, n->fn); return;
            case N_CLASS: {
                resolve(s, n->a);
                Scope* c = n->sc = scope(s, s->fn);
                if (!c) return;
                c->klass = n;
                c->id = ++vm.classes;
                if (n->s && n->op != 1) declare(c, n->s, V_CONST, n->pos);
                resolve(c, n->c);
                Fn *inst = nullptr, *stat = nullptr;    // functions that set the fields of objects and of the class
                Node **ti = nullptr, **ts = nullptr;
                int k = 0;
                for (Node *e = n->b, *next; e && !failed; e = next) {
                    next = e->next;
                    if (e->fl & NF_METHOD) { resolve(c, e->a); resolve(c, e->b); continue; }
                    bool st = e->fl & NF_STATIC;
                    if (e->fl & NF_COMPUTED) { // the name is computed once, with the class
                        char t[16] = "%k";
                        int i = 2;
                        for (int v = k++; i == 2 || v; v /= 10) t[i++] = static_cast<char>('0' + v % 10);
                        t[i] = '\0';
                        e->s = jsAtom(vm, t);
                        resolve(c, e->a);
                        declare(c, e->s, V_HIDDEN, e->pos);
                    }
                    Fn*& f = st ? stat : inst;
                    Node**& to = st ? ts : ti;
                    if (!f) {
                        f = make<Fn>();
                        if (!f) return;
                        f->flags = FN_METHOD | FN_STRICT | FN_FIELDS; f->simple = true; f->from = f->to = n->pos;
                        to = &f->body;
                    }
                    Node* copy = make<Node>();
                    if (!copy) return;
                    *copy = *e;
                    copy->next = nullptr;
                    *to = copy; to = &copy->next;
                }
                Node* two = make<Node>(); // d->fn: of objects, d->a->fn: of the class
                Node* one = make<Node>();
                if (!two || !one) return;
                n->d = one; one->a = two;
                one->fn = inst; two->fn = stat;
                if (inst) resolveFn(c, inst);
                if (stat) resolveFn(c, stat);
                return;
            }
            case N_FIELD: // inside such a function
                usePseudo(s, sThis);
                if (n->fl & NF_COMPUTED) use(s, n->s);
                resolve(s, n->b);
                return;
            case N_DOT: resolve(s, n->a); return;
            case N_PROP: if (n->fl & NF_COMPUTED) resolve(s, n->a); resolve(s, n->b); return;
            case N_LABEL: resolve(s, n->a); return;
            case N_BLOCK: {
                Scope* c = s;
                if (needsScope(n->a)) { c = scope(s, s->fn); if (!c) return; lexical(c, n->a); }
                n->sc = c;
                resolveList(c, n->a);
                return;
            }
            case N_WITH: {
                resolve(s, n->a);
                Scope* c = n->sc = scope(s, s->fn);
                if (!c || !declare(c, sWith, V_HIDDEN, n->pos)) return;
                c->isWith = withs = true;
                resolve(c, n->d);
                return;
            }
            case N_FOR: case N_FORIN: case N_FOROF: {
                Scope* c = s;
                if (n->t != N_FOR) resolve(s, n->b);
                if (n->a && n->a->t == N_VAR && n->a->op != V_VAR) { c = scope(s, s->fn); if (!c) return; lexical(c, n->a); }
                n->sc = c;
                resolve(c, n->a);
                if (n->t == N_FOR) { resolve(c, n->b); resolve(c, n->c); }
                resolve(c, n->d);
                return;
            }
            case N_TRY: {
                resolve(s, n->a);
                if (n->c) {
                    Scope* c = scope(s, s->fn);
                    if (!c) return;
                    declareTarget(c, n->b, V_CATCH);
                    n->sc = c;
                    resolve(c, n->b);
                    resolve(c, n->c);
                }
                resolve(s, n->d);
                return;
            }
            case N_SWITCH: {
                resolve(s, n->a);
                Scope* c = scope(s, s->fn);
                if (!c) return;
                c->isSwitch = true;
                for (Node* k = n->b; k; k = k->next) lexical(c, k->b);
                n->sc = c;
                for (Node* k = n->b; k; k = k->next) { resolve(c, k->a); resolveList(c, k->b); }
                return;
            }
            case N_IMPORT: return;
            case N_EXPORT: {
                resolve(s, n->a);
                if (n->s) return;
                for (Node* k = n->b; k; k = k->next) use(s, k->a->s);
                return;
            }
            default: break;
        }
        resolveList(s, n->a); // lists hang on a and b; the others are single
        resolveList(s, n->b);
        resolve(s, n->c);
        resolve(s, n->d);
    }

    // ---- Writing code ----
    enum CtlKind : uint8_t { CTL_LOOP, CTL_SWITCH, CTL_LABEL, CTL_ENV, CTL_FINALLY, CTL_INFINALLY, CTL_ITER, CTL_POP };
    struct Patch { uint32_t at; Patch* next; };
    struct Label { Str* name; Label* next; };
    struct Ctl { CtlKind kind; Label* labels; Patch *breaks, *continues, *subs; Ctl* up; };
    struct Out { // the function being written
        Fn* fn;
        Buffer code, consts, handlers, positions;
        uint32_t* seen; uint32_t seenSize;  // constants by value
        int height, most, locals, env;
        Ctl* ctl;
        uint32_t lastPos;
        int result, rv;                     // locals: of the last statement (for eval), and what return waits with
        uint32_t lastTarget;                // no joining of instructions across a place that is jumped to
    };
    Out* o = nullptr;
    Label* labels = nullptr;                // waiting for the loop that follows

    void byte(uint8_t b) { if (!o->code.append(&b, 1)) noMemory(); }
    void noMemory() { if (!failed) { failed = true; jsThrow(vm, E_RANGE, "out of memory"); } }
    void half(int v) { if (v < 0 || v > 0xFFFF) { fail(o->lastPos, "the function is too large"); v = 0; } uint16_t h = static_cast<uint16_t>(v); if (!o->code.append(&h, 2)) noMemory(); }
    void word(uint32_t v) { if (!o->code.append(&v, 4)) noMemory(); }
    void grow(int by) { o->height += by; if (o->height > o->most) o->most = o->height; }
    void op(Op k) {
        static const int8_t CHANGE[] = {
#define X(name, bytes, change) change,
            JS_OPS(X)
#undef X
        };
        byte(k);
        if (CHANGE[k] != 99) grow(CHANGE[k]);
    }
    void op16(Op k, int v) { op(k); half(v); }
    void op32(Op k, uint32_t v) { op(k); word(v); }
    uint32_t here() { o->lastTarget = static_cast<uint32_t>(o->code.len); return o->lastTarget; }
    uint32_t jump(Op k) { op(k); word(0); return static_cast<uint32_t>(o->code.len) - 4; }
    void land(uint32_t at) { if (failed) return; uint32_t to = here(); memcpy(o->code.data + at, &to, 4); }
    void jumpTo(Op k, uint32_t to) { op(k); word(to); }
    void jumpList(Op k, Patch*& list) { Patch* q = make<Patch>(); uint32_t at = jump(k); if (q) { q->at = at; q->next = list; list = q; } }
    void landAll(Patch* list) { for (; list; list = list->next) land(list->at); }
    uint32_t constant(JsV v) {
        uint32_t count = static_cast<uint32_t>(o->consts.len / 8);
        if (count * 2 >= o->seenSize) {
            uint32_t size = o->seenSize ? o->seenSize * 4 : 32;
            while (size <= count * 2) size *= 4; // functions are constants too, and do not come through here
            uint32_t* t = static_cast<uint32_t*>(arena.get(size * 4));
            if (!t) { noMemory(); return 0; }
            o->seen = t; o->seenSize = size;
            for (uint32_t i = 0; i < count; i++) { uint64_t k; memcpy(&k, o->consts.data + i * 8, 8); uint32_t h = static_cast<uint32_t>((k ^ k >> 21) * 0x9E3779B97F4A7C15ull >> 32) & (size - 1); while (t[h]) h = (h + 1) & (size - 1); t[h] = i + 1; }
        }
        uint32_t h = static_cast<uint32_t>((v.u ^ v.u >> 21) * 0x9E3779B97F4A7C15ull >> 32) & (o->seenSize - 1);
        for (; o->seen[h]; h = (h + 1) & (o->seenSize - 1)) { uint64_t k; memcpy(&k, o->consts.data + (o->seen[h] - 1) * 8, 8); if (k == v.u) return o->seen[h] - 1; }
        if (!o->consts.append(&v.u, 8)) { noMemory(); return 0; }
        o->seen[h] = count + 1;         // only then: a full table would be searched forever
        return count;
    }
    uint32_t text(Str* s) { return constant(of(s)); }
    void at(uint32_t pos) { // code from here on belongs to this place in the source
        if (pos == o->lastPos) return;
        o->lastPos = pos;
        Position k = {static_cast<uint32_t>(o->code.len), pos};
        o->positions.append(&k, sizeof(k));
    }
    void push(JsV v) {
        if (isInt(v)) { int i = intOf(v); if (i >= -128 && i < 128) { op(OP_INT8); byte(static_cast<uint8_t>(i)); } else op32(OP_INT, static_cast<uint32_t>(i)); }
        else op32(OP_CONST, constant(v));
    }
    int local() { return o->locals++; }

    // ---- Variables ----
    struct Found { Variable* v; int depth; };
    Found look(Scope* s, Str* name) {
        int depth = 0;
        for (; s; s = s->up) {
            if (s->isGlobal) break;
            if (Variable* v = find(s, name)) return {v, depth};
            if (s->slots) depth++;
        }
        return {nullptr, 0};
    }
    // `with`: the next object, from `s` outwards, that may have this name before a variable does.
    Scope* within(Scope* s, Str* name) {
        if (!withs || name == sThis || name == sTarget || name == sDefault || name == sResult) return nullptr;
        for (; s && !s->isGlobal; s = s->up) { if (s->isWith) return s; if (find(s, name)) return nullptr; }
        return nullptr;
    }
    void object(Scope* s, Scope* w) { // of the `with` scope w
        int depth = 0;
        for (; s != w; s = s->up) if (s->slots) depth++;
        const Variable* v = w->first;
        if (v->captured) { op(OP_GETENV); half(depth); half(v->slot); } else op16(OP_GETLOC, v->slot);
    }
    uint32_t asks(Scope* s, Scope* w, Str* name) { object(s, w); push(of(name)); op(OP_WITH); return jump(OP_JF); }
    static bool checked(const Found& f) { return !f.v->ready && (f.v->kind == V_LET || f.v->kind == V_CONST || f.v->kind == V_CLASS); }
    void get(Scope* s, Str* name, uint32_t pos, bool typeOf = false) {
        Patch* ends = nullptr;
        for (Scope* w = within(s, name); w; w = within(w->up, name)) {
            at(pos);
            const uint32_t no = asks(s, w, name);
            object(s, w); op32(OP_GETFIELD, text(name));
            jumpList(OP_JMP, ends);
            o->height--;
            land(no);
        }
        getPlain(s, name, pos, typeOf);
        landAll(ends);
    }
    void getPlain(Scope* s, Str* name, uint32_t pos, bool typeOf) {
        Found f = look(s, name);
        at(pos);
        if (!f.v) { op32(typeOf ? OP_GETGLOBU : OP_GETGLOB, text(name)); return; }
        if (f.v->kind == V_IMPORT) { op32(OP_GETMOD, text(name)); return; }
        bool check = checked(f) || (f.v->name == sThis && functionOf(s, sThis) && functionOf(s, sThis)->flags & FN_DERIVED);
        if (f.v->captured) { op(check ? OP_GETENVC : OP_GETENV); half(f.depth); half(f.v->slot); }
        else { op(check ? OP_GETLOCC : OP_GETLOC); half(f.v->slot); }
        if (check) word(text(name));
    }
    static Fn* functionOf(Scope* s, Str* name) { for (; s; s = s->up) if (find(s, name)) return s->fn; return nullptr; }
    void init(Scope* s, Str* name) { // the declaration itself
        Found f = look(s, name);
        if (!f.v) { op32(globals ? OP_INITLEX : OP_PUTGLOB, text(name)); return; }
        if (f.v->captured) { op(OP_PUTENV); half(f.depth); half(f.v->slot); } else op16(OP_PUTLOC, f.v->slot);
    }
    void put(Scope* s, Str* name, uint32_t pos) {
        Patch* ends = nullptr;
        for (Scope* w = within(s, name); w; w = within(w->up, name)) {
            at(pos);
            const uint32_t no = asks(s, w, name);
            object(s, w); op(OP_SWAP); op32(OP_PUTFIELD, text(name)); op(OP_POP);
            jumpList(OP_JMP, ends);
            o->height++;
            land(no);
        }
        putPlain(s, name, pos);
        landAll(ends);
    }
    void putPlain(Scope* s, Str* name, uint32_t pos) {
        Found f = look(s, name);
        at(pos);
        if (!f.v) { op32(OP_PUTGLOB, text(name)); return; }
        if (f.v->kind == V_SELF) { op(OP_POP); return; }
        if (f.v->kind == V_CONST || f.v->kind == V_IMPORT) { op(OP_POP); op32(OP_BADCONST, text(name)); return; }
        bool check = checked(f);
        if (f.v->captured) { op(check ? OP_PUTENVC : OP_PUTENV); half(f.depth); half(f.v->slot); } else { op(check ? OP_PUTLOCC : OP_PUTLOC); half(f.v->slot); }
        if (check) word(text(name));
    }
    void place(Scope* s) { // give every variable its slot
        for (Variable* v = s->first; v; v = v->next) {
            if (v->kind == V_IMPORT) continue;
            if (s->isFunction && s->fn->flags & FN_MODULE) v->captured = true; // other modules look at them
            if (v->captured) v->slot = s->slots++;
            else if (v->kind != V_PARAM || !s->isFunction) v->slot = static_cast<uint16_t>(local());
        }
    }
    void clear(Scope* s) { for (Variable* v = s->first; v; v = v->next) if (!v->captured && (v->kind == V_LET || v->kind == V_CONST || v->kind == V_CLASS)) op16(OP_CLEARLOC, v->slot); }
    // Variables of a scope begin: true if there is an Env that must be left again.
    bool open(Scope* s, Scope* outer) {
        if (s == outer) return false;
        place(s);
        clear(s);
        if (!s->slots) return false;
        op16(OP_PUSHENV, s->slots);
        o->env++;
        enter(CTL_ENV);
        return true;
    }
    void close(bool env) { if (!env) return; leave(); op(OP_POPENV); o->env--; }
    Ctl* enter(CtlKind k) { Ctl* c = make<Ctl>(); static Ctl spare; if (!c) { spare = {}; c = &spare; } c->kind = k; c->up = o->ctl; o->ctl = c; return c; }
    void leave() { if (o->ctl) o->ctl = o->ctl->up; }

    // Undo what lies between here and `to`, on the way out of it.
    void unwind(Ctl* to) {
        int height = o->height, env = o->env;
        for (Ctl* c = o->ctl; c && c != to; c = c->up) {
            Ctl* was = o->ctl;
            switch (c->kind) {
                case CTL_ENV: op(OP_POPENV); break;
                case CTL_FINALLY: o->ctl = c->up; jumpList(OP_GOSUB, c->subs); o->ctl = was; break;
                case CTL_INFINALLY: case CTL_POP: op(OP_POP); break;
                case CTL_ITER: op(OP_ITERCLOSE); break;
                default: break;
            }
        }
        o->height = height;
        o->env = env;
    }
    static bool labelled(const Ctl* c, const Str* name) { for (Label* l = c->labels; l; l = l->next) if (l->name == name) return true; return false; }
    void breakOut(Node* n, bool continues) {
        for (Ctl* c = o->ctl; c; c = c->up) {
            bool hit = n->s ? labelled(c, n->s) && (!continues || c->kind == CTL_LOOP) : c->kind == CTL_LOOP || (c->kind == CTL_SWITCH && !continues);
            if (!hit) continue;
            unwind(c);
            jumpList(OP_JMP, continues ? c->continues : c->breaks);
            return;
        }
        fail(n->pos, continues ? "continue without a loop" : "break without a loop");
    }
    void nothing(Scope* s) { if (o->fn->flags & FN_DERIVED) pseudo(s, sThis); else op(OP_UNDEF); } // what a function without return gives
    void giveBack() { // the value on the stack is returned
        bool busy = false;
        for (Ctl* c = o->ctl; c; c = c->up) busy |= c->kind != CTL_LOOP && c->kind != CTL_SWITCH && c->kind != CTL_LABEL && c->kind != CTL_ENV;
        if (o->fn->flags & FN_GENERATOR && o->fn->flags & FN_ASYNC) op(OP_AWAIT);
        if (busy) {
            if (o->rv < 0) o->rv = local();
            op16(OP_PUTLOC, o->rv);
            unwind(nullptr);
            op16(OP_GETLOC, o->rv);
        }
        op(OP_RETURN);
    }
    uint32_t start() { return static_cast<uint32_t>(o->code.len); }
    void handler(uint32_t from, uint32_t to, uint32_t where, int height) {
        if (from == to) return;
        Handler h = {from, to, where, static_cast<uint16_t>(height), static_cast<uint16_t>(o->env)};
        if (!o->handlers.append(&h, sizeof(h))) noMemory();
    }

    // ---- Patterns: the value is on the stack and is used up ----
    void assignTo(Scope* s, Node* n, bool declares) {
        if (deep(n->pos)) return;
        switch (n->t) {
            case N_IDENT: if (declares && !(within(s, n->s) && look(s, n->s).v && look(s, n->s).v->kind == V_VAR)) { init(s, n->s); if (Variable* v = look(s, n->s).v) if (!inSwitch(s, n->s)) v->ready = true; } else put(s, n->s, n->pos); return;
            case N_ASSIGN: { // with a default
                uint32_t have = jump(OP_JDEF); // undefined: goes on without it
                expr(n->b);
                land(have);
                assignTo(s, n->a, declares);
                return;
            }
            case N_DOT: case N_INDEX:
                if (n->a->t == N_SUPER) { superKey(n); op(OP_SWAP); op(OP_PUTSUPER); op(OP_POP); return; }
                expr(n->a);
                op(OP_SWAP);
                if (n->t == N_INDEX) { expr(n->b); op(OP_SWAP); at(n->pos); op(OP_PUTELEM); }
                else { at(n->pos); op32(n->b ? OP_PUTPRIV : OP_PUTFIELD, n->b ? priv(n->sc, n->s) : text(n->s)); }
                op(OP_POP);
                return;
            case N_ARRAY: {
                at(n->pos);
                op(OP_ITER);
                uint32_t from = start();
                int height = o->height;
                for (Node* k = n->a; k; k = k->next) {
                    if (k->t == N_SPREAD) { op(OP_ITERREST); assignTo(s, k->a, declares); break; }
                    op(OP_ITERVALUE);
                    if (k->t == N_HOLE) op(OP_POP); else assignTo(s, k, declares);
                }
                uint32_t to = start();
                op(OP_ITERCLOSE);
                uint32_t over = jump(OP_JMP);
                handler(from, to, here(), height);
                o->height = height + 1;
                op(OP_ITERCLOSEX);
                op(OP_THROW);
                o->height = height - 2;
                land(over);
                return;
            }
            case N_OBJECT: {
                at(n->pos);
                bool rest = false;
                int keys = 0;
                for (Node* k = n->a; k; k = k->next) rest |= k->t == N_SPREAD;
                if (!n->a) { op(OP_DUP); op32(OP_GETFIELD, text(jsAtom(vm, "constructor"))); op(OP_POP); } // null has nothing to take
                // [value], with a rest [value key key ...]
                for (Node* k = n->a; k; k = k->next) {
                    if (k->t == N_SPREAD) {
                        op(OP_RESTPROPS); byte(static_cast<uint8_t>(keys)); grow(1 - keys);
                        keys = 0;
                        assignTo(s, k->a, declares);
                        continue;
                    }
                    if (keys > 250) { fail(k->pos, "too many names beside a rest"); return; }
                    bool plain = !(k->fl & NF_COMPUTED) && k->a->t == N_STRING && k->a->s->index == NO_INDEX;
                    if (rest) {
                        key(k); op(OP_TOKEY);
                        op(OP_PICK); byte(static_cast<uint8_t>(keys + 1));
                        op(OP_PICK); byte(1);
                        op(OP_GETELEM);
                        keys++;
                    } else { op(OP_DUP); at(k->pos); if (plain) op32(OP_GETFIELD, text(k->a->s)); else { key(k); op(OP_GETELEM); } }
                    assignTo(s, k->b, declares);
                }
                op(OP_POP);
                return;
            }
            default: fail(n->pos, "this cannot be assigned to");
        }
    }
    static bool inSwitch(Scope* s, Str* name) { for (; s; s = s->up) if (find(s, name)) return s->isSwitch; return false; }
    void key(Node* k) { // of an N_PROP or N_FIELD
        if (k->fl & NF_COMPUTED) { expr(k->a); return; }
        if (k->a->t == N_NUMBER) push(ofDouble(k->a->num));
        else if (k->a->t == N_BIGINT) { push(tagged(TAG_BIG, reinterpret_cast<uintptr_t>(k->a->s))); op(OP_TOSTRING); }
        else push(of(k->a->s));
    }
    Str* privateName(Scope* s, Str* name) { // name@class: a class inside or below another may use the same names
        for (; s; s = s->up) if (s->klass) for (Node* e = s->klass->b; e; e = e->next) if (e->a && e->a->t == N_PRIVATE && e->a->s == name) {
            char t[12] = "@";
            int i = 1;
            for (uint32_t v = s->id; v; v /= 10) t[i++] = static_cast<char>('0' + v % 10);
            t[i] = '\0';
            return jsAtom(vm, jsConcat(vm, name, jsNarrow(vm, t, static_cast<size_t>(i))));
        }
        fail(o->lastPos, "this private name is not declared in the class");
        return name;
    }
    uint32_t priv(Scope* s, Str* name) { return text(privateName(s, name)); }

    // ---- Expressions: each leaves one value ----
    void superKey(Node* n) { if (n->t == N_INDEX) expr(n->b); else push(of(n->s)); }
    void arguments(Node* list, int* count, bool* spread) {
        *count = 0;
        *spread = false;
        for (Node* k = list; k; k = k->next) { ++*count; *spread |= k->t == N_SPREAD; }
        if (!*spread) { for (Node* k = list; k; k = k->next) expr(k); return; }
        op(OP_ARRAY);
        elements(list);
    }
    void elements(Node* k) {
        for (; k; k = k->next) {
            if (k->t == N_SPREAD) { expr(k->a); at(k->pos); op(OP_SPREAD); }
            else { if (k->t == N_HOLE) op(OP_HOLE); else expr(k); op(OP_APPEND); }
        }
    }
    Patch* chain = nullptr; // of the ?. being written
    void callee(Node* n) { // leaves function and this
        if ((n->t == N_DOT || n->t == N_INDEX) && n->a->t == N_SUPER) { pseudo(n->sc, sThis); superKey(n); at(n->pos); op(OP_GETSUPER); op(OP_SWAP); return; }
        if (n->t == N_DOT) {
            expr(n->a);
            if (n->fl & NF_OPTIONAL) jumpList(OP_JNULL, chain);
            at(n->pos);
            if (n->b) { op(OP_DUP); op32(OP_GETPRIV, priv(n->sc, n->s)); op(OP_SWAP); } else op32(OP_GETMETHOD, text(n->s));
            return;
        }
        if (n->t == N_INDEX) {
            expr(n->a);
            if (n->fl & NF_OPTIONAL) jumpList(OP_JNULL, chain);
            Patch* was = chain;
            expr(n->b);
            chain = was;
            at(n->pos);
            op(OP_GETMETHODEL);
            return;
        }
        if (n->t == N_IDENT) if (Scope* w = within(n->sc, n->s)) {
            Patch* ends = nullptr;
            for (; w; w = within(w->up, n->s)) {
                at(n->pos);
                const uint32_t no = asks(n->sc, w, n->s);
                object(n->sc, w); op32(OP_GETMETHOD, text(n->s));
                jumpList(OP_JMP, ends);
                o->height -= 2;
                land(no);
            }
            getPlain(n->sc, n->s, n->pos, false);
            op(OP_UNDEF);
            landAll(ends);
            return;
        }
        if (n->t == N_CHAIN) { // (a?.b)()
            Patch* was = chain;
            chain = nullptr;
            callee(n->a);
            uint32_t end = jump(OP_JMP);
            int height = o->height;
            landAll(chain);
            o->height = height - 2;
            op(OP_UNDEF); op(OP_UNDEF);
            land(end);
            chain = was;
            return;
        }
        expr(n);
        op(OP_UNDEF);
    }
    void pseudo(Scope* s, Str* name) {
        if (ownThis(s)) get(s, name, o->lastPos);
        else if (name == sTarget) op(OP_UNDEF);
        else { while (s->up) s = s->up; op(s->fn->flags & FN_MODULE || o->fn == s->fn ? OP_THIS : OP_GLOBAL); }
    }
    void binary(Node* n) { // a + b + c + ... is as deep as it is long
        int count = 0;
        for (Node* k = n; k->t == N_BINARY; k = k->a) count++;
        Node** line = static_cast<Node**>(arena.get(static_cast<size_t>(count) * sizeof(Node*)));
        if (!line) { noMemory(); return; }
        Node* k = n;
        for (int i = count - 1; i >= 0; i--, k = k->a) line[i] = k;
        if (k->t == N_NUMBER && line[0]->b->t == N_NUMBER && line[0]->op == OP_MUL) push(ofDouble(k->num * line[0]->b->num)); // 60 * 1000
        else { expr(k); expr(line[0]->b); at(line[0]->pos); op(static_cast<Op>(line[0]->op)); }
        for (int i = 1; i < count; i++) { expr(line[i]->b); at(line[i]->pos); op(static_cast<Op>(line[i]->op)); }
    }
    void assignment(Node* n) {
        Node* to = n->a;
        Scope* s = n->sc;
        if (!n->op) {
            if (to->t == N_IDENT) { expr(n->b); op(OP_DUP); put(s, to->s, to->pos); return; }
            if (to->t == N_ARRAY || to->t == N_OBJECT) { expr(n->b); op(OP_DUP); assignTo(s, to, false); return; }
            if (to->a->t == N_SUPER) { superKey(to); expr(n->b); op(OP_PUTSUPER); return; }
            expr(to->a);
            if (to->t == N_INDEX) { expr(to->b); expr(n->b); at(to->pos); op(OP_PUTELEM); }
            else { expr(n->b); at(to->pos); op32(to->b ? OP_PUTPRIV : OP_PUTFIELD, to->b ? priv(to->sc, to->s) : text(to->s)); }
            return;
        }
        bool logic = n->op == OP_JTKEEP || n->op == OP_JFKEEP || n->op == OP_JNNKEEP;
        int under = place(to, s); // [what is needed to write] value
        uint32_t skip = 0;
        if (logic) skip = jump(static_cast<Op>(n->op)); // the old value is good: it stays
        expr(n->b);
        if (!logic) { at(n->pos); op(static_cast<Op>(n->op)); }
        store(to, s);
        if (logic) {
            uint32_t end = jump(OP_JMP);
            land(skip);
            o->height += under;
            if (under == 1) op(OP_NIP); else if (under == 2) op(OP_NIP2);
            land(end);
        }
    }
    int place(Node* to, Scope* s) { // reads it, and leaves below what store() needs
        if (to->t == N_IDENT) { get(s, to->s, to->pos); return 0; }
        if (to->a->t == N_SUPER) { superKey(to); op(OP_TOKEY); op(OP_DUP); pseudo(s, sThis); op(OP_SWAP); op(OP_GETSUPER); op(OP_NIP); return 1; }
        expr(to->a);
        if (to->t == N_INDEX) { expr(to->b); at(to->pos); op(OP_GETELEM2); return 2; }
        op(OP_DUP);
        at(to->pos);
        op32(to->b ? OP_GETPRIV : OP_GETFIELD, to->b ? priv(to->sc, to->s) : text(to->s));
        return 1;
    }
    void store(Node* to, Scope* s) { // leaves the value
        if (to->t == N_IDENT) { op(OP_DUP); put(s, to->s, to->pos); return; }
        at(to->pos);
        if (to->a->t == N_SUPER) op(OP_PUTSUPER);
        else if (to->t == N_INDEX) op(OP_PUTELEM);
        else op32(to->b ? OP_PUTPRIV : OP_PUTFIELD, to->b ? priv(to->sc, to->s) : text(to->s));
    }
    void function(Fn* f) { Code* c = write(f); if (c) op32(OP_CLOSURE, constant(of(c))); else op(OP_UNDEF); }
    void discard(Node* n) { // only for its effect
        if (n->t == N_UPDATE && n->a->t == N_IDENT) { get(n->sc, n->a->s, n->a->pos); at(n->pos); op(static_cast<Op>(n->op)); put(n->sc, n->a->s, n->a->pos); return; }
        if (n->t == N_ASSIGN && !n->op && n->a->t == N_IDENT) { expr(n->b); put(n->sc, n->a->s, n->a->pos); return; }
        if (n->t == N_SEQ) { for (Node* k = n->a; k; k = k->next) discard(k); return; }
        if (n->t == N_LOGIC) { expr(n->a); uint32_t end = jump(static_cast<Op>(n->op)); int h = o->height; discard(n->b); uint32_t over = jump(OP_JMP); land(end); o->height = h + 1; op(OP_POP); land(over); return; }
        if (n->t == N_COND) { expr(n->a); uint32_t no = jump(OP_JF); discard(n->b); uint32_t end = jump(OP_JMP); land(no); discard(n->c); land(end); return; }
        expr(n);
        op(OP_POP);
    }
    void expr(Node* n) {
        if (deep(n->pos)) { op(OP_UNDEF); return; }
        Scope* s = n->sc;
        switch (n->t) {
            case N_NUMBER: push(ofDouble(n->num)); return;
            case N_STRING: push(of(n->s)); return;
            case N_BIGINT: push(tagged(TAG_BIG, reinterpret_cast<uintptr_t>(n->s))); return;
            case N_NULL: op(OP_NUL); return;
            case N_TRUE: op(OP_TRUE); return;
            case N_FALSE: op(OP_FALSE); return;
            case N_IDENT: if (same(n->s, "undefined") && !look(s, n->s).v) op(OP_UNDEF); else get(s, n->s, n->pos); return;
            case N_THIS: pseudo(s, sThis); return;
            case N_NEWTARGET: pseudo(s, sTarget); return;
            case N_IMPORTMETA: op(OP_IMPORTMETA); return;
            case N_IMPORTCALL: expr(n->a); at(n->pos); op(OP_IMPORT); return;
            case N_REGEX: op(OP_REGEX); word(text(n->s)); word(text(n->a->s)); return;
            case N_TEMPLATE: {
                push(of(n->a->s));
                Node* t = n->a->next;
                if (n->a->fl & NF_COVER) fail(n->pos, "invalid escape in a template");
                for (Node* v = n->b; v && t; v = v->next, t = t->next) {
                    if (t->fl & NF_COVER) fail(t->pos, "invalid escape in a template");
                    expr(v);
                    op(OP_TOSTRING);
                    op(OP_ADD);
                    if (t->s->n) { push(of(t->s)); op(OP_ADD); }
                }
                return;
            }
            case N_TAGGED: {
                callee(n->a);
                // The list of texts is made once; a constant array of [text, as written, text, ...]
                Out* q = o;
                uint32_t first = static_cast<uint32_t>(q->consts.len / 8);
                int count = 0, values = 0;
                for (Node* t = n->b->a; t; t = t->next) count++;
                JsV head = {0}; // a slot of its own, where the machine keeps the finished array
                q->consts.append(&head.u, 8);
                JsV m = ofInt(count);
                q->consts.append(&m.u, 8);
                for (Node* t = n->b->a; t; t = t->next) { JsV v = t->fl & NF_COVER ? UNDEF : of(t->s), w = of(t->a->s); q->consts.append(&v.u, 8); q->consts.append(&w.u, 8); }
                op32(OP_TEMPLATE, first);
                for (Node* v = n->b->b; v; v = v->next) { expr(v); values++; }
                at(n->pos);
                op16(OP_CALL, values + 1);
                grow(-(values + 2));
                return;
            }
            case N_ARRAY: op(OP_ARRAY); elements(n->a); return;
            case N_OBJECT:
                if (n->fl & NF_COVER) fail(n->pos, "unexpected = in an object");
                op(OP_OBJECT);
                for (Node* k = n->a; k; k = k->next) {
                    if (k->t == N_SPREAD) { expr(k->a); op(OP_COPYPROPS); continue; }
                    bool plain = !(k->fl & NF_COMPUTED) && k->a->t == N_STRING && k->a->s->index == NO_INDEX;
                    if (k->fl & (NF_GET | NF_SET)) { key(k); function(k->b->fn); op(OP_INITACC); byte(k->fl & NF_SET ? 1 : 0); }
                    else if (plain && !(k->fl & (NF_SHORTHAND | NF_METHOD)) && same(k->a->s, "__proto__")) { expr(k->b); op(OP_INITPROTO); }
                    else if (plain) { if (k->b->t == N_FUNC && !k->b->fn->name) k->b->fn->name = k->a->s; else if (k->b->t == N_CLASS && !k->b->s) { k->b->s = k->b->c->fn->name = k->a->s; k->b->op = 1; } expr(k->b); op32(OP_INITFIELD, text(k->a->s)); }
                    else { key(k); expr(k->b); op(OP_INITELEM); }
                }
                return;
            case N_FUNC: function(n->fn); return;
            case N_CLASS: klass(n); return;
            case N_UNARY:
                if (n->op == OP_TYPEOF && n->a->t == N_IDENT) { get(s, n->a->s, n->a->pos, true); op(OP_TYPEOF); return; }
                if (n->op == OP_DELETE) {
                    Node* k = n->a;
                    Patch* was = chain;
                    if (k->t == N_CHAIN) { chain = nullptr; k = k->a; }
                    if (k->t == N_DOT || k->t == N_INDEX) {
                        expr(k->a);
                        if (k->fl & NF_OPTIONAL) jumpList(OP_JNULL, chain);
                        if (k->t == N_INDEX) expr(k->b); else push(of(k->s));
                        at(n->pos);
                        op(OP_DELETE);
                    } else if (k->t == N_IDENT && !look(s, k->s).v) { op(OP_GLOBAL); push(of(k->s)); op(OP_DELETE); }
                    else { expr(k); op(OP_POP); op(OP_TRUE); }
                    if (n->a->t == N_CHAIN) { uint32_t end = jump(OP_JMP); landAll(chain); o->height--; op(OP_TRUE); land(end); chain = was; }
                    return;
                }
                if (n->op == OP_NEG && n->a->t == N_NUMBER) { push(ofDouble(-n->a->num)); return; }
                expr(n->a);
                at(n->pos);
                op(static_cast<Op>(n->op));
                if (n->op == OP_POP) op(OP_UNDEF);
                return;
            case N_UPDATE:
                if (n->a->t == N_IDENT) {
                    get(s, n->a->s, n->a->pos);
                    at(n->pos);
                    if (n->fl & NF_PREFIX) { op(static_cast<Op>(n->op)); op(OP_DUP); } else { op(OP_TONUMERIC); op(OP_DUP); op(static_cast<Op>(n->op)); }
                    put(s, n->a->s, n->a->pos);
                    return;
                } else {
                    int under = place(n->a, s);
                    at(n->pos);
                    if (n->fl & NF_PREFIX) { op(static_cast<Op>(n->op)); store(n->a, s); return; }
                    op(OP_TONUMERIC);
                    int keep = local();
                    op(OP_DUP); op16(OP_PUTLOC, keep);
                    op(static_cast<Op>(n->op));
                    store(n->a, s);
                    op(OP_POP);
                    op16(OP_GETLOC, keep);
                    (void)under;
                }
                return;
            case N_BINARY: binary(n); return;
            case N_LOGIC: { expr(n->a); uint32_t end = jump(static_cast<Op>(n->op)); expr(n->b); land(end); return; }
            case N_ASSIGN: assignment(n); return;
            case N_COND: { expr(n->a); uint32_t no = jump(OP_JF); expr(n->b); uint32_t end = jump(OP_JMP); o->height--; land(no); expr(n->c); land(end); return; }
            case N_CHAIN: {
                Patch* was = chain;
                chain = nullptr;
                expr(n->a);
                uint32_t end = jump(OP_JMP);
                landAll(chain);
                o->height--;
                op(OP_UNDEF);
                land(end);
                chain = was;
                return;
            }
            case N_CALL: {
                int count; bool spread;
                if (n->a->t == N_SUPER) { // always as an array: rare enough
                    pseudo(s, sTarget);
                    op(OP_ARRAY);
                    elements(n->b);
                    at(n->pos);
                    op(OP_SUPERCALL);   // [new.target arguments] to [this]; also sets the fields
                    op(OP_DUP);
                    if (!ownThis(s)) { fail(n->pos, "unexpected super"); return; }
                    init(s, sThis);
                    return;
                }
                callee(n->a);
                if (n->fl & NF_OPTIONAL) { jumpList(OP_JNULL2, chain); }
                Patch* was = chain;
                arguments(n->b, &count, &spread);
                chain = was;
                at(n->pos);
                if (spread) op(OP_CALLSPREAD); else { op16(OP_CALL, count); grow(-(count + 1)); }
                return;
            }
            case N_NEW: {
                int count; bool spread;
                expr(n->a);
                arguments(n->b, &count, &spread);
                at(n->pos);
                if (spread) op(OP_NEWSPREAD); else { op16(OP_NEW, count); grow(-count); }
                return;
            }
            case N_DOT:
                if (n->a->t == N_SUPER) { pseudo(s, sThis); superKey(n); op(OP_GETSUPER); op(OP_NIP); return; }
                expr(n->a);
                if (n->fl & NF_OPTIONAL) jumpList(OP_JNULL, chain);
                at(n->pos);
                op32(n->b ? OP_GETPRIV : OP_GETFIELD, n->b ? priv(n->sc, n->s) : text(n->s));
                return;
            case N_INDEX:
                if (n->a->t == N_SUPER) { pseudo(s, sThis); superKey(n); op(OP_GETSUPER); op(OP_NIP); return; }
                expr(n->a);
                if (n->fl & NF_OPTIONAL) jumpList(OP_JNULL, chain);
                { Patch* was = chain; expr(n->b); chain = was; }
                at(n->pos);
                op(OP_GETELEM);
                return;
            case N_HASPRIVATE: expr(n->a); at(n->pos); op32(OP_HASPRIV, priv(n->sc, n->s)); return;
            case N_SEQ: for (Node* k = n->a; k; k = k->next) { if (k->next) discard(k); else expr(k); } return;
            case N_AWAIT: expr(n->a); at(n->pos); op(OP_AWAIT); return;
            case N_YIELD: {
                if (n->fl & NF_DELEGATE) {
                    bool async = o->fn->flags & FN_ASYNC;
                    expr(n->a);
                    at(n->pos);
                    op(async ? OP_AITER : OP_ITER);
                    op(OP_UNDEF);
                    push(ofInt(0));             // [iterator next received how]
                    uint32_t top = here();
                    op(OP_STARCALL);            // [iterator next how result]
                    if (async) op(OP_AWAIT);
                    uint32_t done = jump(OP_STARCHECK); // done: [iterator next value how]; else [iterator next value], to be given out
                    op(OP_YIELD);
                    byte(1);                    // as it is, and back comes how: 0 next, 1 return, 2 throw
                    jumpTo(OP_JMP, top);
                    land(done);
                    uint32_t normal = jump(OP_JF);
                    int h = o->height;
                    op(OP_NIP2);
                    giveBack();
                    o->height = h;
                    land(normal);
                    op(OP_NIP2);
                    return;
                }
                if (n->a) expr(n->a); else op(OP_UNDEF);
                at(n->pos);
                if (o->fn->flags & FN_ASYNC) op(OP_AWAIT);
                op(OP_YIELD);
                byte(0);
                uint32_t go = jump(OP_JF);      // [value, was it return()?]
                int h = o->height;
                giveBack();
                o->height = h;
                land(go);
                return;
            }
            default: fail(n->pos, "unexpected token"); op(OP_UNDEF); return;
        }
    }
    void klass(Node* n) {
        Scope* c = n->sc;
        if (n->a) expr(n->a); else op(OP_HOLE);
        bool env = open(c, nullptr);
        Code* k = write(n->c->fn);
        if (!k) { op(OP_UNDEF); return; }
        op32(OP_CLOSURE, constant(of(k)));
        at(n->pos);
        op(OP_CLASS); byte(n->a ? 1 : 0);  // [constructor prototype]
        for (Node* e = n->b; e && !failed; e = e->next) {
            if (!(e->fl & NF_METHOD)) {
                if (e->fl & NF_COMPUTED) { expr(e->a); op(OP_TOKEY); init(c, e->s); }
                continue;
            }
            uint8_t how = static_cast<uint8_t>((e->fl & NF_GET ? 1 : e->fl & NF_SET ? 2 : 0) | (e->fl & NF_STATIC ? 4 : 0));
            if (e->a->t == N_PRIVATE) { push(of(privateName(c, e->a->s))); how |= 8; } else key(e);
            function(e->b->fn);
            op(OP_METHOD); byte(how);
        }
        if (Fn* f = n->d->fn) { function(f); op(OP_FIELDS); }
        if (n->s && n->op != 1) { op(OP_PICK); byte(1); init(c, n->s); if (Variable* v = find(c, n->s)) v->ready = true; }
        if (Fn* f = n->d->a->fn) { function(f); op(OP_STATICS); }
        op(OP_POP);
        close(env);
    }

    // ---- Statements: the stack is as before ----
    void body(Node* n) { for (; n && !failed; n = n->next) statement(n); }
    void functions(Scope* s, Node* n) { // they exist before the first statement of their block runs
        for (; n && !failed; n = n->next) {
            Node* k = n->t == N_EXPORT && n->a ? n->a : n;
            while (k->t == N_LABEL) k = k->a;
            if (k->t != N_FUNC || !(k->fl & NF_DECL)) continue;
            function(k->fn);
            Scope* f = functionScope(s);
            if (s != f && !(s->fn->flags & FN_STRICT) && !(k->fn->flags & (FN_ASYNC | FN_GENERATOR))) { // old scripts also use them outside the block
                Variable* v = find(f, k->fn->name);
                bool blocked = false;
                for (Scope* q = s->up; q && q != f; q = q->up) blocked |= find(q, k->fn->name) != nullptr;
                if (!blocked && (v ? v->kind == V_VAR || v->kind == V_FUNCTION : f->isGlobal)) { op(OP_DUP); init(s->up, k->fn->name); }
            }
            init(s, k->fn->name);
        }
    }
    void condition(Node* n, bool when, Patch*& list) { // jump there if it is `when`
        if (n->t == N_UNARY && n->op == OP_NOT) { condition(n->a, !when, list); return; }
        if (n->t == N_LOGIC && n->op != OP_JNNKEEP && !deep(n->pos)) {
            bool isOr = n->op == OP_JTKEEP;
            if (isOr == when) { condition(n->a, when, list); condition(n->b, when, list); }
            else { Patch* over = nullptr; condition(n->a, !when, over); condition(n->b, when, list); landAll(over); }
            return;
        }
        expr(n);
        jumpList(when ? OP_JT : OP_JF, list);
    }
    Ctl* loop() { Ctl* c = enter(CTL_LOOP); c->labels = labels; labels = nullptr; return c; }
    void statement(Node* n) {
        if (deep(n->pos)) return;
        Scope* s = n->sc;
        if (n->t != N_FOR && n->t != N_FORIN && n->t != N_FOROF && n->t != N_WHILE && n->t != N_DO && n->t != N_LABEL && n->t != N_SWITCH && labels) { // a labelled block
            Ctl* c = enter(CTL_LABEL);
            c->labels = labels;
            labels = nullptr;
            statement(n);
            leave();
            landAll(c->breaks);
            return;
        }
        switch (n->t) {
            case N_EXPR:
                if (o->result >= 0) { expr(n->a); op16(OP_PUTLOC, o->result); } else discard(n->a);
                return;
            case N_EMPTY: case N_IMPORT: return;
            case N_FUNC: if (!(n->fl & NF_DECL)) { function(n->fn); op(OP_POP); } return;
            case N_CLASS: klass(n); declared(n->sc->up, n->s); return;
            case N_VAR:
                for (Node* d = n->a; d; d = d->next) {
                    if (d->b) expr(d->b); else if (n->op == V_VAR) continue; else op(OP_UNDEF);
                    at(d->pos);
                    if (n->op == V_VAR || !s->isGlobal) assignTo(s, d->a, true);
                    else globalLet(s, d->a);
                }
                return;
            case N_BLOCK: { bool env = open(s, n->a ? upOf(n) : s); functions(s, n->a); body(n->a); close(env); return; }
            case N_IF: {
                Patch* no = nullptr;
                condition(n->a, false, no);
                statement(n->b);
                if (n->c) { uint32_t end = jump(OP_JMP); landAll(no); statement(n->c); land(end); } else landAll(no);
                return;
            }
            case N_WITH: {
                expr(n->a);
                const bool env = open(s, nullptr);
                init(s, sWith);
                statement(n->d);
                close(env);
                return;
            }
            case N_WHILE: {
                Ctl* c = loop();
                uint32_t top = jump(OP_JMP), again = here();
                statement(n->d);
                landAll(c->continues);
                land(top);
                Patch* yes = nullptr;
                condition(n->a, true, yes);
                for (Patch* q = yes; q && !failed; q = q->next) memcpy(o->code.data + q->at, &again, 4);
                leave();
                landAll(c->breaks);
                return;
            }
            case N_DO: {
                Ctl* c = loop();
                uint32_t again = here();
                statement(n->d);
                landAll(c->continues);
                expr(n->a);
                jumpTo(OP_JT, again);
                leave();
                landAll(c->breaks);
                return;
            }
            case N_FOR: {
                Label* mine = labels;
                labels = nullptr;
                Scope* outer = n->a && n->a->t == N_VAR && n->a->op != V_VAR ? nullptr : s;
                bool env = open(s, outer);
                if (n->a) { if (n->a->t == N_VAR) statement(n->a); else discard(n->a); }
                labels = mine;
                Ctl* c = loop();
                if (env) op(OP_COPYENV);
                uint32_t top = here();
                Patch* no = nullptr;
                if (n->b) condition(n->b, false, no);
                statement(n->d);
                landAll(c->continues);
                if (env) op(OP_COPYENV); // functions made in this round keep its variables
                if (n->c) discard(n->c);
                jumpTo(OP_JMP, top);
                leave();
                landAll(no);
                landAll(c->breaks);
                close(env);
                return;
            }
            case N_FORIN: case N_FOROF: {
                Label* mine = labels;
                labels = nullptr;
                bool of_ = n->t == N_FOROF, async = n->fl & NF_AWAIT;
                expr(n->b);
                at(n->pos);
                op(of_ ? async ? OP_AITER : OP_ITER : OP_FORIN);
                labels = mine;
                Ctl* out = enter(CTL_LABEL);    // where break ends up, with the iterator gone
                out->labels = labels;
                enter(of_ ? CTL_ITER : CTL_POP);
                Ctl* c = loop();
                int height = o->height;
                uint32_t top = here();
                at(n->pos);
                uint32_t done;
                if (async) { op(OP_ITERCALL); op(OP_AWAIT); done = jump(OP_ITERCHECK); }
                else done = jump(of_ ? OP_ITERNEXT : OP_FORINNEXT);
                uint32_t from = start();
                bool own = n->a->t == N_VAR && n->a->op != V_VAR;
                bool env = false;
                if (own) env = open(s, nullptr);
                assignTo(s, n->a->t == N_VAR ? n->a->a->a : n->a, n->a->t == N_VAR);
                statement(n->d);
                close(env);
                landAll(c->continues);
                uint32_t to = start();
                jumpTo(OP_JMP, top);
                // break: the loop itself needs no undoing, the iterator does
                Patch* breaks = c->breaks;
                leave();
                leave();
                uint32_t over = 0;
                if (of_) {
                    handler(from, to, here(), height);
                    o->height = height + 1;
                    op(OP_ITERCLOSEX);
                    op(OP_THROW);
                }
                if (breaks) { landAll(breaks); o->height = height; op(of_ ? OP_ITERCLOSE : OP_POP); over = jump(OP_JMP); }
                land(done);
                o->height = height;
                if (of_) op(OP_NIP);
                op(OP_POP);
                if (over) land(over);
                leave();
                landAll(out->breaks);
                return;
            }
            case N_RETURN: if (n->a) expr(n->a); else nothing(s); at(n->pos); giveBack(); return;
            case N_BREAK: breakOut(n, false); return;
            case N_CONTINUE: breakOut(n, true); return;
            case N_THROW: expr(n->a); at(n->pos); op(OP_THROW); return;
            case N_LABEL: {
                Label* l = make<Label>();
                if (!l) return;
                l->name = n->s;
                l->next = labels;
                labels = l;
                statement(n->a);
                labels = nullptr;
                return;
            }
            case N_SWITCH: {
                expr(n->a);
                Label* mine = labels;
                labels = nullptr;
                Ctl* outer = enter(CTL_LABEL);
                outer->labels = mine;
                enter(CTL_POP);
                bool env = open(s, nullptr);
                for (Node* k = n->b; k; k = k->next) functions(s, k->b);
                Ctl* c = enter(CTL_SWITCH);
                int cases = 0, i = 0;
                for (Node* k = n->b; k; k = k->next) cases++;
                uint32_t* at_ = static_cast<uint32_t*>(arena.get(static_cast<size_t>(cases + 1) * 4));
                if (!at_) { noMemory(); return; }
                for (Node* k = n->b; k; k = k->next, i++) if (k->a) { op(OP_DUP); expr(k->a); op(OP_SEQ); at_[i] = jump(OP_JT); }
                uint32_t none = jump(OP_JMP);
                bool hasDefault = false;
                i = 0;
                for (Node* k = n->b; k; k = k->next, i++) {
                    if (k->a) land(at_[i]); else { land(none); hasDefault = true; }
                    body(k->b);
                }
                if (!hasDefault) land(none);
                leave();
                landAll(c->breaks);
                close(env);
                leave();
                op(OP_POP);
                leave();
                landAll(outer->breaks);
                return;
            }
            case N_TRY: {
                int height = o->height;
                Ctl* fin = nullptr;
                if (n->d) fin = enter(CTL_FINALLY);
                uint32_t from = start();
                statement(n->a);
                uint32_t to = start();
                if (fin) jumpList(OP_GOSUB, fin->subs);
                uint32_t end = jump(OP_JMP), end2 = 0;
                if (n->c) {
                    handler(from, to, here(), height);
                    uint32_t from2 = start();
                    o->height = height + 1;
                    if (o->most < height + 1) o->most = height + 1;
                    bool env = false;
                    if (n->b) { // the scope is entered with the exception on the stack
                        env = open(s, nullptr);
                        assignTo(s, n->b, true);
                    } else op(OP_POP);
                    statement(n->c);
                    close(env);
                    uint32_t to2 = start();
                    if (fin) { jumpList(OP_GOSUB, fin->subs); end2 = jump(OP_JMP); from = from2; to = to2; }
                }
                if (fin) {
                    // Whatever was thrown in the block (without catch) or in the catch: run the end, then throw on.
                    handler(from, to, here(), height);
                    o->height = height + 1;
                    if (o->most < height + 3) o->most = height + 3;
                    int keep = local();         // so that the stack is the same however the end is reached
                    op16(OP_PUTLOC, keep);
                    jumpList(OP_GOSUB, fin->subs);
                    op16(OP_GETLOC, keep);
                    op(OP_THROW);
                    leave();
                    landAll(fin->subs);
                    o->height = height + 1;     // where to go on
                    enter(CTL_INFINALLY);
                    statement(n->d);
                    leave();
                    op(OP_RETSUB);
                }
                o->height = height;
                land(end);
                if (end2) land(end2);
                return;
            }
            case N_FIELD: // this.name = value, as a new property
                if (n->fl & NF_STATICBLOCK) { function(n->b->fn); pseudo(s, sThis); op16(OP_CALL, 0); grow(-1); op(OP_POP); return; }
                pseudo(s, sThis);
                if (n->a->t == N_PRIVATE) { if (n->b) expr(n->b); else op(OP_UNDEF); op32(OP_DEFPRIV, priv(s, n->a->s)); byte(0); op(OP_POP); return; }
                if (n->fl & NF_COMPUTED) get(s, n->s, n->pos); else key(n);
                if (n->b) expr(n->b); else op(OP_UNDEF);
                op(OP_DEFFIELD);
                op(OP_POP);
                return;
            case N_EXPORT:
                if (!n->a) return;
                if (n->fl & NF_DEFAULT && !(n->a->fl & NF_DECL)) { expr(n->a); init(s, sDefault); if (Variable* v = find(s, sDefault)) v->ready = true; return; }
                statement(n->a);
                return;
            default: fail(n->pos, "unexpected statement");
        }
    }
    static Scope* upOf(Node* n) { return needsScope(n->a) ? nullptr : n->sc; } // equal to n->sc: no scope of its own
    void declared(Scope* s, Str* name) {
        if (s->isGlobal) { op32(OP_INITLEX, text(name)); return; }
        init(s, name);
        if (Variable* v = find(s, name)) if (!s->isSwitch) v->ready = true;
    }
    void globalLet(Scope* s, Node* n) { // let and const of a script live beside the global object
        if (n->t == N_IDENT) { op32(OP_INITLEX, text(n->s)); return; }
        globals = true;
        assignTo(s, n, true);
        globals = false;
    }
    bool globals = false;
    void declareGlobals(Scope* s) {
        // Scripts: `var` and functions become properties of the global object. They were declared
        // in a scope only to be found here; no name resolves to it.
        for (Variable* v = s->first; v; v = v->next) {
            if (v->kind == V_VAR || v->kind == V_FUNCTION) op32(OP_DEFVAR, text(v->name));
            else if (v->kind == V_LET || v->kind == V_CONST || v->kind == V_CLASS) { op32(OP_DEFLEX, text(v->name)); byte(v->kind == V_CONST); }
        }
    }

    void link(Code* c, Scope* s, Node* list) {
        Buffer b;
        b.limit = 16u << 20;
        auto add = [&](LinkKind kind, Str* name, Str* from, Str* there) {
            Link l = {kind, 0, name, from, there};
            if (kind == L_EXPORT) { // of an imported name: handed on
                Variable* v = find(s, there);
                if (!v) { fail(0, "a name is exported that does not exist"); return; }
                if (v->kind == V_IMPORT) { Node* i = v->from; l.from = i->b->s; l.kind = i->fl & NF_DELEGATE ? L_STARAS : L_REEXPORT; l.there = i->s; }
                l.slot = v->slot;
            }
            if (!b.append(&l, sizeof(l))) noMemory();
        };
        for (Node* n = list; n; n = n->next) {
            if (n->t == N_IMPORT) {
                add(L_REQUEST, nullptr, n->s, nullptr);
                for (Node* k = n->a; k; k = k->next) add(k->fl & NF_DELEGATE ? L_IMPORTALL : L_IMPORT, k->a->s, n->s, k->s);
            } else if (n->t == N_EXPORT) {
                if (n->s) {
                    add(L_REQUEST, nullptr, n->s, nullptr);
                    if (n->fl & NF_DELEGATE) add(n->b ? L_STARAS : L_STAR, n->b ? n->b->s : nullptr, n->s, nullptr);
                    else for (Node* k = n->b; k; k = k->next) add(L_REEXPORT, k->s, n->s, k->a->s);
                } else if (n->fl & NF_DEFAULT) add(L_EXPORT, jsAtom(vm, "default"), nullptr, n->a->fl & NF_DECL ? n->a->t == N_FUNC ? n->a->fn->name : n->a->s : sDefault);
                else if (n->a) {
                    if (n->a->t == N_FUNC) add(L_EXPORT, n->a->fn->name, nullptr, n->a->fn->name);
                    else if (n->a->t == N_CLASS) add(L_EXPORT, n->a->s, nullptr, n->a->s);
                    else if (n->a->t == N_VAR) { Scope* k = scope(nullptr, s->fn); if (k) { for (Node* d = n->a->a; d; d = d->next) declareTarget(k, d->a, V_VAR); for (Variable* v = k->first; v; v = v->next) add(L_EXPORT, v->name, nullptr, v->name); } }
                } else for (Node* k = n->b; k; k = k->next) add(L_EXPORT, k->s, nullptr, k->a->s);
            }
        }
        c->links = reinterpret_cast<Link*>(b.data);
        c->linkCount = static_cast<uint32_t>(b.len / sizeof(Link));
    }
    Code* write(Fn* f) {
        if (deep(f->from)) return nullptr;
        Out out = {};
        Out* was = o;
        Label* wasLabels = labels;
        Patch* wasChain = chain;
        bool wasGlobals = globals;
        labels = nullptr; chain = nullptr; globals = false;
        o = &out;
        out.fn = f;
        out.result = out.rv = -1;
        out.lastPos = 0xFFFFFFFF;
        for (Buffer* b : list(out)) b->limit = 256u << 20;
        Scope* s = f->scope;
        int params = 0, length = -1;
        bool program = f->flags & (FN_SCRIPT | FN_EVAL | FN_MODULE);
        for (Node* k = f->params; k; k = k->next) { if (k->t == N_SPREAD) { if (length < 0) length = params; break; } if (k->t == N_ASSIGN && length < 0) length = params; params++; }
        if (length < 0) length = params;
        out.locals = params;
        if (!s->isGlobal) place(s);
        if (s->slots) op16(OP_PUSHENV, s->slots); // stays until the end: no POPENV
        if (s->slots) out.env = 1;
        if (!s->isGlobal) clear(s);
        if (Variable* v = find(s, sThis)) if (v->kind == V_HIDDEN) { if (f->flags & FN_DERIVED && f->flags & FN_CLASS) { if (!v->captured) op16(OP_CLEARLOC, v->slot); } else { op(OP_THIS); init(s, sThis); } }
        if (Variable* v = find(s, sTarget)) if (v->kind == V_HIDDEN) { op(OP_NEWTARGET); init(s, sTarget); }
        if (!program && !(f->flags & FN_ARROW)) if (Variable* v = find(s, sArguments)) if (v->kind == V_HIDDEN) { op(OP_ARGS); init(s, sArguments); }
        if (f->ownName) if (Variable* v = find(s, f->name)) if (v->kind == V_SELF) { op(OP_CALLEE); init(s, f->name); }
        // Parameters
        int i = 0;
        for (Node* k = f->params; k; k = k->next, i++) if (k->t == N_IDENT) if (Variable* v = find(s, k->s)) if (!v->captured) v->slot = static_cast<uint16_t>(i);
        if (!f->simple) for (Variable* v = s->first; v; v = v->next) if (v->kind == V_PARAM && !v->captured) { // those inside patterns
            bool direct = false;
            for (Node* k = f->params; k; k = k->next) direct |= k->t == N_IDENT && k->s == v->name;
            if (!direct) v->slot = static_cast<uint16_t>(local());
        }
        i = 0;
        for (Node* k = f->params; k; k = k->next, i++) {
            if (k->t == N_SPREAD) { op16(OP_REST, i); assignTo(s, k->a, true); break; }
            if (k->t == N_IDENT) { Variable* v = find(s, k->s); if (v && v->captured) { op16(OP_GETLOC, i); init(s, k->s); } continue; }
            op16(OP_GETLOC, i);
            assignTo(s, k, true);
        }
        if (s->isGlobal) declareGlobals(s);
        if (f->flags & FN_GENERATOR) op(OP_INITYIELD);
        if (f->flags & FN_EVAL) { out.result = local(); }
        if (f->expression) { expr(f->body); giveBack(); }
        else {
            functions(s, f->body);
            if (f->flags & FN_MODULE) op(OP_INITYIELD); // the functions of all modules exist before any of them runs
            body(f->body);
            if (out.result >= 0) op16(OP_GETLOC, out.result); else nothing(s);
            op(OP_RETURN);
        }
        Code* c = nullptr;
        if (!failed) {
            jsHold(vm, 1);
            c = static_cast<Code*>(jsCell(vm, C_CODE, sizeof(Code)));
            if (!c) failed = true;
            else {
                c->ops = reinterpret_cast<uint8_t*>(out.code.data); c->opCount = static_cast<uint32_t>(out.code.len);
                c->consts = reinterpret_cast<JsV*>(out.consts.data); c->constCount = static_cast<uint32_t>(out.consts.len / 8);
                c->handlers = reinterpret_cast<Handler*>(out.handlers.data); c->handlerCount = static_cast<uint32_t>(out.handlers.len / sizeof(Handler));
                c->positions = reinterpret_cast<Position*>(out.positions.data); c->positionCount = static_cast<uint32_t>(out.positions.len / sizeof(Position));
                c->flags = f->flags;
                c->params = static_cast<uint16_t>(params); c->length = static_cast<uint16_t>(length);
                c->locals = static_cast<uint16_t>(out.locals); c->height = static_cast<uint16_t>(out.most + 4);
                if (out.locals > 60000 || out.most > 60000) fail(f->from, "the function is too large");
                c->name = f->name;
                if (f->flags & FN_MODULE) link(c, s, f->body);
                c->source = src; c->from = f->from; c->to = f->to;
            }
            jsHold(vm, -1);
        }
        if (!c) for (Buffer* b : list(out)) b->release();
        o = was;
        labels = wasLabels;
        chain = wasChain;
        globals = wasGlobals;
        return failed ? nullptr : c;
    }
    struct Four { Buffer* b[4]; Buffer** begin() { return b; } Buffer** end() { return b + 4; } };
    static Four list(Out& x) { return {{&x.code, &x.consts, &x.handlers, &x.positions}}; }
};

Code* jsCompile(Vm& vm, Source* source, uint16_t flags) {
    jsHold(vm, 1);
    JsArena arena;
    Parser p = {vm, arena, source, nullptr, nullptr, 0, 0, false, false, 0, 0, 0, nullptr, nullptr, false, false, nullptr, false, false, false, 0};
    Fn* f = p.program(flags);
    Code* c = nullptr;
    if (f) {
        Compiler k = {vm, arena, p, source, jsAtom(vm, "%this"), jsAtom(vm, "%target"), jsAtom(vm, "arguments"), jsAtom(vm, "*default*"), nullptr, jsAtom(vm, "%with")};
        k.resolveFn(nullptr, f);
        if (!k.failed) c = k.write(f);
    }
    arena.release();
    jsHold(vm, -1);
    return c;
}
