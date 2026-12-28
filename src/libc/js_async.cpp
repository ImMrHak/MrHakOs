// What waits: promises, generators, async functions, modules.
#include <js.hpp>
#include <string.hpp>

#define FN []([[maybe_unused]] Vm& vm, [[maybe_unused]] Args& a) -> JsV
#define TRY(x) x; if (vm.thrown) return UNDEF
JsV jsRunGen(Vm& vm, Gen* g);
Source* jsSource(Vm& vm, const char* text, size_t n, const char* url, uint32_t line);
Obj* jsClass(Vm& vm, const char* name, Native f, int length, Proto proto);
void jsTag(Vm& vm, Obj* o, const char* name);
static JsV cellV(Cell* c) { return tagged(TAG_CELL, reinterpret_cast<uintptr_t>(c)); }
static bool isGen(JsV v) { return tagOfV(v) == TAG_CELL && static_cast<Cell*>(ptrOf(v))->kind == C_FRAME; }

// ---------------------------------------------------------------------------
// Promises. slot: 0 state, 1 value, 2 array of [ok, bad, next] for those who wait
// ---------------------------------------------------------------------------
enum { PENDING, KEPT, BROKEN, SEEN = 4 };
static int stateOf(Obj* p) { return intOf(p->slot.s[0]) & 3; }
static Obj* newPromise(Vm& vm, Obj* proto) { Obj* p = jsObject(vm, proto, O_PROMISE); p->slot.s[0] = ofInt(PENDING); p->slot.s[1] = p->slot.s[2] = p->slot.s[3] = UNDEF; return p; }
Obj* jsPromise(Vm& vm) { return newPromise(vm, vm.protos[PR_PROMISE]); }
static void wake(Vm& vm, Gen* g, int mode, bool ok, JsV v);
// next: UNDEF, a promise, or for other classes an array [promise, resolve, reject]. For a function that waits: ok = its frame, next = mode.
static void finish(Vm& vm, JsV next, bool ok, JsV v) {
    if (isClass(next, O_PROMISE)) jsSettle(vm, objOf(next), ok, v);
    else if (isClass(next, O_ARRAY)) jsCall(vm, objOf(next)->elems[ok ? 1 : 2], UNDEF, v);
}
static void reaction(Vm& vm, JsV* a) { // handler, value, next, kept?
    bool ok = a[3] == TRUE_;
    if (isGen(a[0])) { wake(vm, static_cast<Gen*>(ptrOf(a[0])), intOf(a[2]), ok, a[1]); return; }
    if (!callable(a[0])) { finish(vm, a[2], ok, a[1]); return; }
    JsV r = jsCall(vm, a[0], UNDEF, a[1]);
    if (vm.killed) return;
    if (vm.thrown) finish(vm, a[2], false, jsTake(vm)); else finish(vm, a[2], true, r);
}
static void nobodySaw(Vm& vm, JsV* a) { // a few rounds later: does anybody care about this one by now?
    if (intOf(objOf(a[0])->slot.s[0]) & SEEN) return;
    int left = intOf(a[1]);
    if (left) jsAddJob(vm, nobodySaw, a[0], ofInt(left - 1)); else if (vm.unhandled) vm.unhandled(vm, objOf(a[0])->slot.s[1]);
}
static void decide(Vm& vm, Obj* p, bool ok, JsV v) {
    if (stateOf(p) != PENDING) return;
    JsV waiting = p->slot.s[2];
    p->slot.s[0] = ofInt((ok ? KEPT : BROKEN) | (intOf(p->slot.s[0]) & SEEN));
    p->slot.s[1] = v;
    p->slot.s[2] = UNDEF;
    if (isObj(waiting)) { Obj* w = objOf(waiting); for (uint32_t i = 0; i + 2 < w->elemN; i += 3) jsAddJob(vm, reaction, w->elems[i + (ok || isGen(w->elems[i]) ? 0 : 1)], v, w->elems[i + 2], ofBool(ok)); }
    if (!ok && !(intOf(p->slot.s[0]) & SEEN)) jsAddJob(vm, nobodySaw, of(p), ofInt(3));
}
static void wait(Vm& vm, Obj* p, JsV ok, JsV bad, JsV next) {
    p->slot.s[0] = ofInt(intOf(p->slot.s[0]) | SEEN);
    int state = stateOf(p);
    if (state != PENDING) { jsAddJob(vm, reaction, state == KEPT || isGen(ok) ? ok : bad, p->slot.s[1], next, ofBool(state == KEPT)); return; }
    if (!isObj(p->slot.s[2])) p->slot.s[2] = of(jsArray(vm, 3));
    Obj* w = objOf(p->slot.s[2]);
    jsPush(vm, w, ok); jsPush(vm, w, bad); jsPush(vm, w, next);
}
static JsV settler(Vm& vm, Args& a) { // resolve and reject; data: [promise, used]
    Obj* d = objOf(a.callee->nat.data);
    if (d->elems[1] == TRUE_) return UNDEF;
    d->elems[1] = TRUE_;
    jsSettle(vm, objOf(d->elems[0]), a.callee->nat.magic, a[0]);
    return UNDEF;
}
static void settlers(Vm& vm, Obj* p, JsV* f) {
    Obj* d = jsArray(vm, 2);
    jsPush(vm, d, of(p)); jsPush(vm, d, FALSE_);
    f[0] = of(jsFunction(vm, settler, "", 1, 1, of(d)));
    f[1] = of(jsFunction(vm, settler, "", 1, 0, of(d)));
}
static void follow(Vm& vm, JsV* a) { // promise, what it follows, its then
    if (isClass(a[1], O_PROMISE) && isClass(a[2], O_NATIVE) && a[2] == vm.roots[0]) { wait(vm, objOf(a[1]), UNDEF, UNDEF, a[0]); return; }
    JsV f[2];
    settlers(vm, objOf(a[0]), f);
    jsCall(vm, a[2], a[1], f, 2);
    if (vm.thrown && !vm.killed) { JsV e = jsTake(vm); jsCall(vm, f[1], UNDEF, e); }
}
void jsSettle(Vm& vm, Obj* p, bool ok, JsV v) {
    if (!ok || !isObj(v)) { decide(vm, p, ok, v); return; }
    if (objOf(v) == p) { jsThrow(vm, E_TYPE, "a promise cannot wait for itself"); decide(vm, p, false, jsTake(vm)); return; }
    JsV then = jsGet(vm, v, of(vm.at.then_));
    if (vm.killed) return;
    if (vm.thrown) { decide(vm, p, false, jsTake(vm)); return; }
    if (callable(then)) jsAddJob(vm, follow, of(p), v, then); else decide(vm, p, true, v);
}
static bool isOurs(Vm& vm, JsV v) { // a plain Promise
    if (!isClass(v, O_PROMISE)) return false;
    JsV c = jsGet(vm, v, of(vm.at.constructor_));
    return !vm.thrown && c == vm.roots[1];
}
JsV jsPromiseOf(Vm& vm, JsV v) {
    if (isOurs(vm, v)) return v;
    if (vm.thrown) return UNDEF;
    Obj* p = jsPromise(vm);
    jsSettle(vm, p, true, v);
    return of(p);
}
static JsV capability(Vm& vm, JsV c) { // [promise, resolve, reject] of any class
    if (c == vm.roots[1]) return of(jsPromise(vm));
    if (!isObj(c) || !(objOf(c)->b & OF_NEW)) return jsThrow(vm, E_TYPE, "a class of promises was expected");
    Obj* d = jsArray(vm, 3);
    for (int i = 0; i < 3; i++) jsPush(vm, d, UNDEF);
    JsV f = of(jsFunction(vm, FN { Obj* o = objOf(a.callee->nat.data); o->elems[1] = a[0]; o->elems[2] = a[1]; return UNDEF; }, "", 2, 0, of(d)));
    JsV p = TRY(jsNew(vm, c, &f, 1));
    if (!callable(d->elems[1]) || !callable(d->elems[2])) return jsThrow(vm, E_TYPE, "the class of promises gave no functions");
    d->elems[0] = p;
    return of(d);
}
static JsV promiseIn(JsV cap) { return isClass(cap, O_ARRAY) ? objOf(cap)->elems[0] : cap; }
static JsV classOf(Vm& vm, JsV p) { // SpeciesConstructor
    JsV c = TRY(jsGet(vm, p, of(vm.at.constructor_)));
    if (c == vm.roots[1] || c == UNDEF) return vm.roots[1];
    JsV s = TRY(jsGet(vm, c, of(vm.sym.species_)));
    return isNullish(s) ? vm.roots[1] : s;
}
JsV jsThen(Vm& vm, JsV promise, JsV ok, JsV bad) {
    JsV c = TRY(classOf(vm, promise));
    JsV next = TRY(capability(vm, c));
    wait(vm, objOf(promise), ok, bad, next);
    return promiseIn(next);
}
static JsV resolveWith(Vm& vm, JsV c, JsV v) { // C.resolve(v)
    if (c == vm.roots[1]) return jsPromiseOf(vm, v);
    if (isClass(v, O_PROMISE)) { JsV k = TRY(jsGet(vm, v, of(vm.at.constructor_))); if (k == c) return v; }
    JsV cap = TRY(capability(vm, c));
    finish(vm, cap, true, v);
    return promiseIn(cap);
}
enum { ALL, SETTLED, ANY, RACE };
static JsV together(Vm& vm, Args& a) { // Promise.all and the like
    int what = a.callee->nat.magic;
    JsV cap = TRY(capability(vm, a.self));
    // shared: [values, left, cap]; each gives a function with data [shared, index, used, what of it]
    Obj *shared = jsArray(vm, 3), *values = jsArray(vm);
    jsPush(vm, shared, of(values)); jsPush(vm, shared, ofInt(1)); jsPush(vm, shared, cap);
    auto fail = [&]() -> JsV { if (vm.killed) return UNDEF; finish(vm, cap, false, jsTake(vm)); return promiseIn(cap); };
    static const Native ONE = FN {
        Obj *d = objOf(a.callee->nat.data), *shared = objOf(d->elems[0]);
        if (d->elems[2] == TRUE_) return UNDEF;
        d->elems[2] = TRUE_;
        int what = intOf(d->elems[3]), ok = a.callee->nat.magic;
        JsV v = a[0];
        if (what == SETTLED) {
            Obj* o = jsObject(vm);
            jsDefine(vm, o, of(vm.at.status_), of(jsNarrow(vm, ok ? "fulfilled" : "rejected", ok ? 9 : 8)));
            jsDefine(vm, o, of(ok ? vm.at.value_ : vm.at.reason_), v);
            v = of(o);
        }
        objOf(shared->elems[0])->elems[intOf(d->elems[1])] = v;
        int left = intOf(shared->elems[1]) - 1;
        shared->elems[1] = ofInt(left);
        if (left) return UNDEF;
        if (what != ANY) { finish(vm, shared->elems[2], true, shared->elems[0]); return UNDEF; }
        jsThrow(vm, E_ERROR, "all promises were rejected");
        JsV e = jsTake(vm);
        objOf(e)->proto = vm.protos[PR_AGGREGATE];
        jsDefine(vm, objOf(e), of(vm.at.errors_), shared->elems[0], P_METHOD);
        finish(vm, shared->elems[2], false, e);
        return UNDEF;
    };
    JsV resolve = jsGet(vm, a.self, of(vm.at.resolve_));
    if (vm.thrown) return fail();
    Iter it;
    if (!jsIter(vm, a[0], &it)) return fail();
    JsV v;
    int32_t n = 0;
    while (jsIterNext(vm, &it, &v)) {
        JsV p = a.self == vm.roots[1] && resolve == vm.roots[2] ? jsPromiseOf(vm, v) : jsCall(vm, resolve, a.self, v);
        if (vm.thrown) { jsIterClose(vm, &it); return fail(); }
        JsV f[2];
        if (what == RACE) {
            if (isClass(cap, O_ARRAY)) { f[0] = objOf(cap)->elems[1]; f[1] = objOf(cap)->elems[2]; } else settlers(vm, objOf(cap), f);
        } else {
            jsPush(vm, values, UNDEF);
            Obj* d = jsArray(vm, 4);
            jsPush(vm, d, of(shared)); jsPush(vm, d, ofInt(n++)); jsPush(vm, d, FALSE_); jsPush(vm, d, ofInt(what));
            shared->elems[1] = ofInt(intOf(shared->elems[1]) + 1);
            JsV out[2];
            if (isClass(cap, O_ARRAY)) { out[0] = objOf(cap)->elems[1]; out[1] = objOf(cap)->elems[2]; } else settlers(vm, objOf(cap), out);
            f[0] = what == ANY ? out[0] : of(jsFunction(vm, ONE, "", 1, 1, of(d)));
            f[1] = what == ALL ? out[1] : of(jsFunction(vm, ONE, "", 1, 0, of(d)));
        }
        jsInvoke(vm, p, of(vm.at.then_), f, 2);
        if (vm.thrown) { jsIterClose(vm, &it); return fail(); }
    }
    if (vm.thrown) return fail();
    if (what != RACE) { // the one it began with
        jsPush(vm, values, UNDEF);
        Obj* d = jsArray(vm, 4);
        jsPush(vm, d, of(shared)); jsPush(vm, d, ofInt(n)); jsPush(vm, d, FALSE_); jsPush(vm, d, ofInt(what == ANY ? ANY : ALL));
        int left = intOf(shared->elems[1]) - 1;
        values->elemN = values->arr.len = static_cast<uint32_t>(n);
        shared->elems[1] = ofInt(left);
        if (!left) { shared->elems[1] = ofInt(1); jsPush(vm, values, UNDEF); values->elemN = values->arr.len = static_cast<uint32_t>(n); // nothing to wait for
            if (what != ANY) finish(vm, cap, true, of(values));
            else { jsThrow(vm, E_ERROR, "all promises were rejected"); JsV e = jsTake(vm); objOf(e)->proto = vm.protos[PR_AGGREGATE]; jsDefine(vm, objOf(e), of(vm.at.errors_), of(values), P_METHOD); finish(vm, cap, false, e); } }
    }
    return promiseIn(cap);
}

// ---------------------------------------------------------------------------
// Generators and async functions
// ---------------------------------------------------------------------------
JsV jsResume(Vm& vm, Gen* g, int how, JsV v) { // how: 0 goes on with v, 1 returns it, 2 throws it
    if (jsLowStack()) return jsThrow(vm, E_RANGE, "too much recursion");
    if (g->state) {
        if (how == 2 && g->why != 3) { vm.exc = v; vm.thrown = true; }
        else { g->area[g->sp++] = v; if (g->why == 1) g->area[g->sp++] = ofBool(how == 1); else if (g->why == 3) g->area[g->sp++] = ofInt(how); }
    }
    g->state = 2;
    JsV r = jsRunGen(vm, g);
    if (vm.thrown || !g->why) {
        g->state = 3;
        kfree(g->area); kfree(g->args);
        g->area = g->args = nullptr; g->areaN = 0; g->argc = 0; g->env = nullptr;
    } else g->state = 1;
    return r;
}
static void await(Vm& vm, Gen* g, JsV v, int mode) { // mode 0: go on with it; 1: return it at the yield; 2: the generator is over
    JsV p = jsPromiseOf(vm, v);
    if (vm.killed) return;
    if (vm.thrown) { Obj* q = jsPromise(vm); decide(vm, q, false, jsTake(vm)); p = of(q); }
    wait(vm, objOf(p), cellV(g), cellV(g), ofInt(mode));
}
static void step(Vm& vm, Gen* g, int how, JsV v) { // of an async function
    JsV r = jsResume(vm, g, how, v);
    if (vm.killed) return;
    if (vm.thrown) jsSettle(vm, objOf(g->promise), false, jsTake(vm));
    else if (g->why == 2) await(vm, g, r, 0);
    else jsSettle(vm, objOf(g->promise), true, r);
}
// Async generators: requests are answered one after another.
static void answer(Vm& vm, Gen* g, bool ok, JsV v, bool done) {
    Obj* q = objOf(g->queue);
    Obj* p = objOf(q->elems[2]);
    for (uint32_t i = 3; i < q->elemN; i++) q->elems[i - 3] = q->elems[i];
    q->elemN -= 3; q->arr.len -= 3;
    jsSettle(vm, p, ok, ok ? jsResult(vm, v, done) : v);
}
static void after(Vm& vm, Gen* g, JsV r) { // it stopped, with r
    if (vm.killed) return;
    if (vm.thrown) answer(vm, g, false, jsTake(vm), true);
    else if (g->why == 2) { g->state = 2; await(vm, g, r, 0); }
    else answer(vm, g, true, r, g->why == 0);
}
static void serve(Vm& vm, Gen* g) {
    while (objOf(g->queue)->elemN && g->state != 2 && !vm.killed) {
        int how = intOf(objOf(g->queue)->elems[0]);
        JsV v = objOf(g->queue)->elems[1];
        if (!g->state && how) g->state = 3;
        if (g->state == 3) {
            if (how == 0) answer(vm, g, true, UNDEF, true);
            else if (how == 2) answer(vm, g, false, v, true);
            else { g->state = 2; await(vm, g, v, 2); }
        } else if (g->state == 1 && how == 1 && g->why == 1) { g->state = 2; await(vm, g, v, 1); }
        else after(vm, g, jsResume(vm, g, how, v));
    }
}
static void wake(Vm& vm, Gen* g, int mode, bool ok, JsV v) {
    if (g->queue == UNDEF) { g->state = 1; step(vm, g, ok ? 0 : 2, v); return; }
    if (mode == 2) { g->state = 3; answer(vm, g, ok, v, true); }
    else { g->state = 1; after(vm, g, jsResume(vm, g, ok ? mode : 2, v)); }
    serve(vm, g);
}
JsV jsStartGen(Vm& vm, Gen* g) {
    bool async = g->code->flags & FN_ASYNC;
    if (g->code->flags & FN_MODULE) { // as far as its functions; jsModuleRun goes on
        g->promise = of(jsPromise(vm));
        jsResume(vm, g, 0, UNDEF);
        g->state = 0;
        return cellV(g);
    }
    if (!(g->code->flags & FN_GENERATOR)) {
        g->promise = of(jsPromise(vm));
        JsV p = g->promise;
        step(vm, g, 0, UNDEF);
        return p;
    }
    jsResume(vm, g, 0, UNDEF); // the parameters
    if (vm.thrown) return UNDEF;
    g->state = 0;
    JsV proto = TRY(jsGet(vm, of(g->func), of(vm.at.prototype_)));
    Obj* o = jsObject(vm, isObj(proto) ? objOf(proto) : vm.protos[async ? PR_ASYNCGENERATOR : PR_GENERATOR], O_GENERATOR);
    o->slot.s[0] = cellV(g); o->slot.s[1] = o->slot.s[2] = o->slot.s[3] = UNDEF;
    if (async) g->queue = of(jsArray(vm));
    return of(o);
}
static JsV generatorCall(Vm& vm, Args& a) { // next 0, return 1, throw 2
    int how = a.callee->nat.magic;
    Gen* g = isClass(a.self, O_GENERATOR) ? static_cast<Gen*>(ptrOf(objOf(a.self)->slot.s[0])) : nullptr;
    if (!g || g->queue != UNDEF) return jsThrow(vm, E_TYPE, "this is not a generator");
    if (g->state == 2) return jsThrow(vm, E_TYPE, "the generator is already running");
    if (g->state == 0 && how) g->state = 3;
    if (g->state == 3) { if (how == 2) { vm.exc = a[0]; vm.thrown = true; return UNDEF; } return jsResult(vm, how ? a[0] : UNDEF, true); }
    JsV r = TRY(jsResume(vm, g, how, a[0]));
    return jsResult(vm, r, g->why == 0);
}
static JsV asyncGeneratorCall(Vm& vm, Args& a) {
    Obj* p = jsPromise(vm);
    Gen* g = isClass(a.self, O_GENERATOR) ? static_cast<Gen*>(ptrOf(objOf(a.self)->slot.s[0])) : nullptr;
    if (!g || g->queue == UNDEF) { jsThrow(vm, E_TYPE, "this is not an async generator"); jsSettle(vm, p, false, jsTake(vm)); return of(p); }
    Obj* q = objOf(g->queue);
    jsPush(vm, q, ofInt(a.callee->nat.magic)); jsPush(vm, q, a[0]); jsPush(vm, q, of(p));
    serve(vm, g);
    return of(p);
}
// for await over something that gives its values at once, or promises of them
bool jsAsyncFromSync(Vm& vm, Iter* i) {
    static const Native CALL = FN {
        Obj* d = objOf(a.callee->nat.data);
        int how = a.callee->nat.magic;
        Obj* p = jsPromise(vm);
        JsV f = how == 0 ? d->elems[1] : jsGet(vm, d->elems[0], how == 1 ? "return" : "throw");
        JsV r = UNDEF;
        if (!vm.thrown) {
            if (isNullish(f)) { if (how == 1) r = jsResult(vm, a[0], true); else { vm.exc = a[0]; vm.thrown = true; } }
            else { r = jsCall(vm, f, d->elems[0], a.v, a.n ? 1 : 0); if (!vm.thrown && !isObj(r)) jsThrow(vm, E_TYPE, "an iterator gave no object"); }
        }
        bool done = !vm.thrown && jsTrue(jsGet(vm, r, of(vm.at.done_)));
        JsV v = vm.thrown ? UNDEF : jsGet(vm, r, of(vm.at.value_));
        if (!vm.thrown) v = jsPromiseOf(vm, v);
        if (vm.killed) return UNDEF;
        if (vm.thrown) { jsSettle(vm, p, false, jsTake(vm)); return of(p); }
        wait(vm, objOf(v), of(jsFunction(vm, FN { return jsResult(vm, a[0], a.callee->nat.magic); }, "", 1, done)), UNDEF, of(p));
        return of(p);
    };
    Obj *d = jsArray(vm, 2), *o = jsObject(vm, vm.protos[PR_ASYNCITERATOR]);
    jsPush(vm, d, i->it); jsPush(vm, d, i->next);
    JsV next = of(jsFunction(vm, CALL, "next", 1, 0, of(d)));
    jsDefine(vm, o, of(vm.at.next_), next);
    jsDefine(vm, o, keyOf(jsAtom(vm, "return")), of(jsFunction(vm, CALL, "return", 1, 1, of(d))));
    jsDefine(vm, o, keyOf(jsAtom(vm, "throw")), of(jsFunction(vm, CALL, "throw", 1, 2, of(d))));
    i->it = of(o);
    i->next = next;
    return !vm.thrown;
}

// ---------------------------------------------------------------------------
// Modules. slot: 0 the code, 1 its variables once it began, 2 array of [address, module, ...],
// 3 array [names already found, state, promise, import.meta, its frame]
// ---------------------------------------------------------------------------
enum { M_NEW, M_LISTED, M_BEGUN };
static Code* codeOf(Obj* m) { return static_cast<Code*>(ptrOf(m->slot.s[0])); }
static Obj* linked(Vm& vm, Obj* m, Str* from) { Obj* l = objOf(m->slot.s[2]); for (uint32_t i = 0; i + 1 < l->elemN; i += 2) if (isStr(l->elems[i]) && jsEqual(vm, strOf(l->elems[i]), from)) return isObj(l->elems[i + 1]) ? objOf(l->elems[i + 1]) : nullptr; return nullptr; }
struct Found { Obj* module; uint16_t slot; bool all; };
static bool offered(Vm& vm, Obj* m, Str* name, Found* f, int depth) { // where an offered name really lives
    Code* c = codeOf(m);
    if (depth > 200 || jsLowStack()) return false;
    for (uint32_t i = 0; i < c->linkCount; i++) {
        Link& l = c->links[i];
        if (l.kind < L_EXPORT || l.kind == L_STAR || l.name != name) continue;
        if (l.kind == L_EXPORT) { *f = {m, l.slot, false}; return true; }
        Obj* t = linked(vm, m, l.from);
        if (!t) return false;
        if (l.kind == L_STARAS) { *f = {t, 0, true}; return true; }
        return offered(vm, t, l.there, f, depth + 1);
    }
    if (name == vm.at.default_) return false;
    for (uint32_t i = 0; i < c->linkCount; i++) if (c->links[i].kind == L_STAR) if (Obj* t = linked(vm, m, c->links[i].from)) if (offered(vm, t, name, f, depth + 1)) return true;
    return false;
}
static JsV valueOf(Vm& vm, const Found& f, Str* name) {
    if (f.all) return of(f.module);
    JsV e = f.module->slot.s[1];
    JsV v = e == UNDEF ? UNINIT : static_cast<Env*>(ptrOf(e))->v[f.slot];
    if (v == UNINIT) { Buffer b; jsAddText(name, b); jsThrow(vm, E_REFERENCE, "%s is used before its module ran", b.text()); b.release(); return UNDEF; }
    return v;
}
void jsModuleEnv(Vm&, JsV module, Env* env) { objOf(module)->slot.s[1] = cellV(env); }
JsV jsModuleVar(Vm& vm, JsV module, Str* name) {
    Obj *m = objOf(module), *known = objOf(objOf(m->slot.s[3])->elems[0]);
    JsV k = jsGetFrom(vm, known, of(name), of(known));
    if (tagOfV(k) == TAG_CELL) { Pair* p = static_cast<Pair*>(ptrOf(k)); if (p->b == UNDEF) return p->a; return valueOf(vm, {objOf(p->a), static_cast<uint16_t>(intOf(p->b)), false}, name); }
    Code* c = codeOf(m);
    for (uint32_t i = 0; i < c->linkCount; i++) {
        Link& l = c->links[i];
        if ((l.kind != L_IMPORT && l.kind != L_IMPORTALL) || l.name != name) continue;
        Obj* t = linked(vm, m, l.from);
        Found f = {t, 0, true};
        if (!t || (l.kind == L_IMPORT && !offered(vm, t, l.there, &f, 0))) break;
        Pair* p = static_cast<Pair*>(jsCell(vm, C_PAIR, sizeof(Pair)));
        if (vm.thrown) return UNDEF;
        p->a = of(f.module); p->b = f.all ? UNDEF : ofInt(f.slot);
        jsDefine(vm, known, of(name), cellV(p));
        return valueOf(vm, f, name);
    }
    Buffer b;
    jsAddText(name, b);
    jsThrow(vm, E_SYNTAX, "the module does not offer what is imported as %s", b.text());
    b.release();
    return UNDEF;
}
static bool nameGet(Vm& vm, Obj* m, JsV key, Desc* d) {
    if (!isStr(key)) return false;
    Found f;
    if (!offered(vm, m, strOf(key), &f, 0)) return false;
    *d = {valueOf(vm, f, strOf(key)), UNDEF, UNDEF, P_WRITE | P_ENUM, P_HASVALUE | P_ALL};
    return true;
}
static bool namePut(Vm&, Obj*, JsV, JsV, bool* ok) { *ok = false; return true; }
static bool nameRemove(Vm& vm, Obj* m, JsV key, bool* ok) { Found f; *ok = !isStr(key) || !offered(vm, m, strOf(key), &f, 0); return true; }
static void collect(Vm& vm, Obj* m, Obj* seen, Obj* names, bool star) {
    for (uint32_t i = 0; i < seen->elemN; i++) if (seen->elems[i] == of(m)) return;
    jsPush(vm, seen, of(m));
    Code* c = codeOf(m);
    for (uint32_t i = 0; i < c->linkCount; i++) {
        Link& l = c->links[i];
        if (l.kind == L_STAR) { if (Obj* t = linked(vm, m, l.from)) collect(vm, t, seen, names, true); continue; }
        if (l.kind < L_EXPORT || (star && l.name == vm.at.default_)) continue;
        bool twice = false;
        for (uint32_t k = 0; k < names->elemN && !twice; k++) twice = names->elems[k] == of(l.name);
        if (!twice) jsPush(vm, names, of(l.name));
    }
}
static void nameKeys(Vm& vm, Obj* m, Buffer& out) {
    Obj *seen = jsArray(vm), *names = jsArray(vm);
    collect(vm, m, seen, names, false);
    for (uint32_t i = 1; i < names->elemN; i++) { JsV x = names->elems[i]; uint32_t k = i; while (k && jsCompare(jsFlat(vm, strOf(names->elems[k - 1])), jsFlat(vm, strOf(x))) > 0) { names->elems[k] = names->elems[k - 1]; k--; } names->elems[k] = x; }
    out.append(names->elems, names->elemN * 8u);
}
static const Exotic NAMESPACE = {nameGet, namePut, nameRemove, nameKeys, nullptr, nullptr};
Obj* jsModule(Vm& vm, const char* text, size_t n, const char* url) {
    Source* s = jsSource(vm, text, n, url, 1);
    Code* c = s ? jsCompile(vm, s, FN_MODULE) : nullptr;
    if (!c) return nullptr;
    Obj *m = jsObject(vm, nullptr, O_NAMESPACE), *state = jsArray(vm, 5);
    jsPush(vm, state, of(jsObject(vm, nullptr))); jsPush(vm, state, ofInt(M_NEW)); jsPush(vm, state, UNDEF); jsPush(vm, state, UNDEF); jsPush(vm, state, UNDEF);
    m->slot.s[0] = of(c); m->slot.s[1] = UNDEF; m->slot.s[2] = of(jsArray(vm)); m->slot.s[3] = of(state);
    jsTag(vm, m, "Module");
    m->ex = &NAMESPACE;
    m->b |= OF_FIXED;
    s->module = of(m);
    return m;
}
void jsModuleRequests(Vm&, Obj* m, Buffer& out) {
    Code* c = codeOf(m);
    for (uint32_t i = 0; i < c->linkCount; i++) if (c->links[i].kind == L_REQUEST) { JsV v = of(c->links[i].from); out.append(&v, 8); }
}
void jsModuleLink(Vm& vm, Obj* m, JsV address, Obj* target) { Obj* l = objOf(m->slot.s[2]); jsPush(vm, l, address); jsPush(vm, l, of(target)); }
static void listModules(Vm& vm, Obj* m, Obj* list) { // those needed come first
    JsV* state = objOf(m->slot.s[3])->elems;
    if (state[1] == ofInt(M_LISTED) || jsLowStack()) return;
    if (state[1] == ofInt(M_BEGUN)) { jsPush(vm, list, of(m)); return; }
    state[1] = ofInt(M_LISTED);
    Code* c = codeOf(m);
    for (uint32_t i = 0; i < c->linkCount; i++) if (c->links[i].kind == L_REQUEST) if (Obj* t = linked(vm, m, c->links[i].from)) listModules(vm, t, list);
    jsPush(vm, list, of(m));
}
static JsV runList(Vm& vm, Args& a) { // data: [list, next index, promise, module]; magic 1: one of them failed
    Obj* d = objOf(a.callee->nat.data);
    Obj *list = objOf(d->elems[0]), *promise = objOf(d->elems[2]);
    if (a.callee->nat.magic) { jsSettle(vm, promise, false, a[0]); return UNDEF; }
    for (uint32_t i = static_cast<uint32_t>(intOf(d->elems[1])); i < list->elemN; i++) {
        Obj* m = objOf(list->elems[i]);
        JsV* state = objOf(m->slot.s[3])->elems;
        if (state[1] != ofInt(M_BEGUN)) {
            state[1] = ofInt(M_BEGUN);
            Gen* g = static_cast<Gen*>(ptrOf(state[4]));
            Obj* p = objOf(g->promise);
            step(vm, g, 0, UNDEF);
            if (vm.killed) return UNDEF;
            objOf(m->slot.s[3])->elems[2] = of(p);
        }
        JsV pv = objOf(m->slot.s[3])->elems[2];
        if (!isObj(pv)) continue;
        Obj* p = objOf(pv);
        if (stateOf(p) == KEPT) continue;
        d->elems[1] = ofInt(static_cast<int32_t>(i + 1));
        wait(vm, p, of(jsFunction(vm, runList, "", 0, 0, of(d))), of(jsFunction(vm, runList, "", 0, 1, of(d))), UNDEF);
        for (uint32_t k = i + 1; k < list->elemN; k++) if (stateOf(p) == BROKEN) { JsV* s = objOf(objOf(list->elems[k])->slot.s[3])->elems; if (s[1] == ofInt(M_LISTED)) { s[1] = ofInt(M_BEGUN); s[2] = of(p); } }
        return UNDEF;
    }
    decide(vm, promise, true, d->elems[3]);
    return UNDEF;
}
JsV jsModuleRun(Vm& vm, Obj* m) {
    Obj *list = jsArray(vm), *d = jsArray(vm, 4), *p = jsPromise(vm);
    listModules(vm, m, list);
    for (uint32_t i = 0; i < list->elemN && !vm.thrown; i++) { JsV* state = objOf(objOf(list->elems[i])->slot.s[3])->elems; if (state[1] == ofInt(M_LISTED) && state[4] == UNDEF) { JsV g = jsRunCode(vm, codeOf(objOf(list->elems[i])), UNDEF); state[4] = g; } }
    if (vm.thrown) { if (!vm.killed) decide(vm, p, false, jsTake(vm)); return of(p); }
    jsPush(vm, d, of(list)); jsPush(vm, d, ofInt(0)); jsPush(vm, d, of(p)); jsPush(vm, d, of(m));
    Obj* f = jsFunction(vm, runList, "", 0, 0, of(d));
    jsCall(vm, of(f), UNDEF);
    return of(p);
}

void jsLibAsync(Vm& vm) {
    // Promise. roots: 0 its then, 1 the class, 2 its resolve
    Obj* p = vm.protos[PR_PROMISE];
    Obj* c = jsClass(vm, "Promise", FN {
        if (a.target == UNDEF) return jsThrow(vm, E_TYPE, "a class must be called with new");
        if (!callable(a[0])) return jsThrow(vm, E_TYPE, "a promise needs a function");
        Obj* proto = jsProtoFor(vm, a.target, PR_PROMISE);
        if (vm.thrown) return UNDEF;
        Obj* o = newPromise(vm, proto);
        JsV f[2];
        settlers(vm, o, f);
        jsCall(vm, a[0], UNDEF, f, 2);
        if (vm.killed) return UNDEF;
        if (vm.thrown) { JsV e = jsTake(vm); jsCall(vm, f[1], UNDEF, e); }
        return of(o);
    }, 1, PR_PROMISE);
    vm.roots[1] = of(c);
    vm.roots[0] = of(jsMethod(vm, p, "then", FN { if (!isClass(a.self, O_PROMISE)) return jsThrow(vm, E_TYPE, "this is not a promise"); return jsThen(vm, a.self, a[0], a[1]); }, 2));
    vm.roots[2] = of(jsMethod(vm, c, "resolve", FN { return resolveWith(vm, a.self, a[0]); }, 1));
    if (vm.rootCount < 3) vm.rootCount = 3;
    jsMethod(vm, p, "catch", FN { JsV f[2] = {UNDEF, a[0]}; return jsInvoke(vm, a.self, of(vm.at.then_), f, 2); }, 1);
    jsMethod(vm, p, "finally", FN {
        JsV f[2] = {a[0], a[0]};
        if (callable(a[0])) {
            static const Native DO = FN { // data: [function, value]; magic: 0 and 1 call it, 2 and 3 pass on what there was
                Obj* d = objOf(a.callee->nat.data);
                int what = a.callee->nat.magic;
                if (what == 2) return d->elems[1];
                if (what == 3) { vm.exc = d->elems[1]; vm.thrown = true; return UNDEF; }
                JsV r = TRY(jsCall(vm, d->elems[0], UNDEF));
                JsV q = TRY(jsPromiseOf(vm, r));
                Obj* e = jsArray(vm, 2);
                jsPush(vm, e, UNDEF); jsPush(vm, e, a[0]);
                return jsThen(vm, q, of(jsFunction(vm, a.callee->nat.call, "", 0, what + 2, of(e))), UNDEF);
            };
            Obj* d = jsArray(vm, 2);
            jsPush(vm, d, a[0]); jsPush(vm, d, UNDEF);
            f[0] = of(jsFunction(vm, DO, "", 1, 0, of(d)));
            f[1] = of(jsFunction(vm, DO, "", 1, 1, of(d)));
        }
        return jsInvoke(vm, a.self, of(vm.at.then_), f, 2);
    }, 1);
    jsMethod(vm, c, "reject", FN { JsV cap = TRY(capability(vm, a.self)); finish(vm, cap, false, a[0]); return promiseIn(cap); }, 1);
    static const char* const NAMES[] = {"all", "allSettled", "any", "race"};
    for (int i = 0; i < 4; i++) jsMethod(vm, c, NAMES[i], together, 1, i);
    jsMethod(vm, c, "withResolvers", FN {
        JsV cap = TRY(capability(vm, a.self));
        JsV f[2];
        if (isClass(cap, O_ARRAY)) { f[0] = objOf(cap)->elems[1]; f[1] = objOf(cap)->elems[2]; } else settlers(vm, objOf(cap), f);
        Obj* o = jsObject(vm);
        jsDefine(vm, o, of(vm.at.promise_), promiseIn(cap)); jsDefine(vm, o, of(vm.at.resolve_), f[0]); jsDefine(vm, o, of(vm.at.reject_), f[1]);
        return of(o);
    }, 0);
    jsMethod(vm, c, "try", FN {
        JsV cap = TRY(capability(vm, a.self));
        JsV r = jsCall(vm, a[0], UNDEF, a.v + 1, a.n > 1 ? a.n - 1 : 0);
        if (vm.killed) return UNDEF;
        if (vm.thrown) finish(vm, cap, false, jsTake(vm)); else finish(vm, cap, true, r);
        return promiseIn(cap);
    }, 1);
    jsGetter(vm, c, "@@species", FN { return a.self; });
    jsTag(vm, p, "Promise");
    jsMethod(vm, vm.global, "queueMicrotask", FN { if (!callable(a[0])) return jsThrow(vm, E_TYPE, "a function was expected"); jsAddJob(vm, [](Vm& v, JsV* k) { jsCall(v, k[0], UNDEF); }, a[0]); return UNDEF; }, 1);
    // Generators
    static const char* const CALLS[] = {"next", "return", "throw"};
    vm.protos[PR_GENERATOR]->proto = vm.protos[PR_ITERATOR];
    vm.protos[PR_ASYNCGENERATOR]->proto = vm.protos[PR_ASYNCITERATOR];
    for (int i = 0; i < 3; i++) { jsMethod(vm, vm.protos[PR_GENERATOR], CALLS[i], generatorCall, 1, i); jsMethod(vm, vm.protos[PR_ASYNCGENERATOR], CALLS[i], asyncGeneratorCall, 1, i); }
    jsTag(vm, vm.protos[PR_GENERATOR], "Generator");
    jsTag(vm, vm.protos[PR_ASYNCGENERATOR], "AsyncGenerator");
    jsDefine(vm, vm.protos[PR_GENFUNCTION], of(vm.at.prototype_), of(vm.protos[PR_GENERATOR]), P_CONFIG);
    jsDefine(vm, vm.protos[PR_GENERATOR], of(vm.at.constructor_), of(vm.protos[PR_GENFUNCTION]), P_CONFIG);
}
