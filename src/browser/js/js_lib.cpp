// The built-in objects of JavaScript, first part: Object, Function, Error, Array, Symbol,
// Boolean, JSON, Map, Set and their weak kin, Proxy, Reflect, iterators.
#include <js.hpp>
#include <string.hpp>
#include <text.hpp>

struct Item { const char* name; int length; Native f; };
#define FN []([[maybe_unused]] Vm& vm, [[maybe_unused]] Args& a) -> JsV
#define TRY(x) x; if (vm.thrown) return UNDEF
template <int N> static void define(Vm& vm, Obj* on, const Item (&list)[N]) { for (const Item& i : list) jsMethod(vm, on, i.name, i.f, i.length); }
static JsV text(Vm& vm, const char* t) { return of(jsNarrow(vm, t, strlen(t))); }
static JsV typeError(Vm& vm, const char* t) { return jsThrow(vm, E_TYPE, "%s", t); }
Obj* jsClass(Vm& vm, const char* name, Native f, int length, Proto proto) { // a constructor with its prototype, in the global object
    Obj* c = jsMethod(vm, vm.global, name, f, length);
    c->b |= OF_NEW;
    jsDefine(vm, c, of(vm.at.prototype_), of(vm.protos[proto]), 0);
    jsDefine(vm, vm.protos[proto], of(vm.at.constructor_), of(c), P_METHOD);
    return c;
}
void jsTag(Vm& vm, Obj* o, const char* name) { jsDefine(vm, o, of(vm.sym.toStringTag_), of(jsAtom(vm, name)), P_CONFIG); }
static JsV indexKey(Vm& vm, uint32_t i) { return i < 0x7FFFFFFF ? ofInt(static_cast<int32_t>(i)) : jsKey(vm, ofDouble(i)); }
static bool stopped(Vm& vm) { if (--vm.ticks < 0) { vm.ticks = 20000; if (vm.tick && vm.tick(vm)) { vm.killed = vm.thrown = true; vm.exc = UNDEF; } } return vm.thrown; } // long loops over nothing
static JsV at(Vm& vm, Obj* o, uint32_t i) { if (i < o->elemN && !o->ex && o->elems[i] != HOLE) return o->elems[i]; return stopped(vm) ? UNDEF : jsGetFrom(vm, o, indexKey(vm, i), of(o)); }
static bool has(Vm& vm, Obj* o, uint32_t i) { if (i < o->elemN && !o->ex && o->elems[i] != HOLE) return true; return !stopped(vm) && jsHas(vm, o, indexKey(vm, i)); }
static JsV number(uint32_t n) { return n <= 0x7FFFFFFF ? ofInt(static_cast<int32_t>(n)) : ofDouble(n); }
static bool setLength(Vm& vm, Obj* o, uint32_t n) { return jsPut(vm, of(o), of(vm.at.length_), number(n)); }
static uint32_t place(Vm& vm, JsV v, uint32_t n, uint32_t none) { // relative index: negative counts from the end
    if (v == UNDEF) return none;
    double d = jsInteger(vm, v);
    if (d < 0) { d += n; return d < 0 ? 0 : static_cast<uint32_t>(d); }
    return d > n ? n : static_cast<uint32_t>(d);
}

// ---------------------------------------------------------------------------
// Object
// ---------------------------------------------------------------------------
static JsV describe(Vm& vm, const Desc& d) {
    Obj* o = jsObject(vm);
    if (d.fl & P_ACCESSOR) { jsDefine(vm, o, of(vm.at.get_), d.get); jsDefine(vm, o, of(vm.at.set_), d.set); }
    else { jsDefine(vm, o, of(vm.at.value_), d.v); jsDefine(vm, o, of(vm.at.writable_), ofBool(d.fl & P_WRITE)); }
    jsDefine(vm, o, of(vm.at.enumerable_), ofBool(d.fl & P_ENUM));
    jsDefine(vm, o, of(vm.at.configurable_), ofBool(d.fl & P_CONFIG));
    return of(o);
}
static bool readDesc(Vm& vm, JsV v, Desc* d) {
    if (!isObj(v)) { typeError(vm, "a property description must be an object"); return false; }
    *d = {UNDEF, UNDEF, UNDEF, 0, 0};
    Obj* o = objOf(v);
    struct { Str* name; uint32_t bit; } F[] = {{vm.at.enumerable_, P_ENUM}, {vm.at.configurable_, P_CONFIG}, {vm.at.writable_, P_WRITE}};
    for (auto& f : F) if (jsHas(vm, o, of(f.name))) { d->has |= f.bit; if (jsTrue(jsGetFrom(vm, o, of(f.name), v))) d->fl |= f.bit; }
    if (jsHas(vm, o, of(vm.at.value_))) { d->has |= P_HASVALUE; d->v = jsGetFrom(vm, o, of(vm.at.value_), v); }
    if (jsHas(vm, o, of(vm.at.get_))) { d->has |= P_HASGET; d->get = jsGetFrom(vm, o, of(vm.at.get_), v); if (d->get != UNDEF && !callable(d->get) && !vm.thrown) typeError(vm, "a getter must be a function"); }
    if (jsHas(vm, o, of(vm.at.set_))) { d->has |= P_HASSET; d->set = jsGetFrom(vm, o, of(vm.at.set_), v); if (d->set != UNDEF && !callable(d->set) && !vm.thrown) typeError(vm, "a setter must be a function"); }
    if (!vm.thrown && d->has & (P_HASGET | P_HASSET) && d->has & (P_HASVALUE | P_WRITE)) typeError(vm, "a property has either a value or functions");
    return !vm.thrown;
}
static bool defineAll(Vm& vm, Obj* o, JsV from) {
    Obj* f = jsToObject(vm, from);
    if (!f) return false;
    Keys b(vm);
    jsKeys(vm, f, b, true, true);
    for (size_t i = 0; i < b.len && !vm.thrown; i += 8) {
        JsV k; memcpy(&k, b.data + i, 8);
        Desc d;
        if (!jsOwn(vm, f, k, &d) || !(d.fl & P_ENUM)) continue;
        JsV v = jsGetFrom(vm, f, k, of(f));
        if (vm.thrown || !readDesc(vm, v, &d)) break;
        if (!jsDefineDesc(vm, o, k, d) && !vm.thrown) typeError(vm, "a property cannot be redefined");
    }
    b.release();
    return !vm.thrown;
}
static JsV listOf(Vm& vm, JsV v, int what) { // 0 keys, 1 values, 2 entries
    Obj* o = jsToObject(vm, v);
    if (!o) return UNDEF;
    Obj* r = jsArray(vm);
    Keys b(vm);
    jsKeys(vm, o, b, true, false);
    for (size_t i = 0; i < b.len && !vm.thrown; i += 8) {
        JsV k; memcpy(&k, b.data + i, 8);
        Desc d;
        if (!jsOwn(vm, o, k, &d) || !(d.fl & P_ENUM)) continue;
        JsV name = isInt(k) ? of(jsString(vm, k)) : k;
        if (what == 0) { jsPush(vm, r, name); continue; }
        JsV x = d.fl & P_ACCESSOR || o->a == O_PROXY ? jsGetFrom(vm, o, k, of(o)) : d.v;
        if (what == 1) jsPush(vm, r, x);
        else { Obj* e = jsArray(vm, 2); jsPush(vm, e, name); jsPush(vm, e, x); jsPush(vm, r, of(e)); }
    }
    b.release();
    return of(r);
}
static bool level(Vm& vm, Obj* o, bool freeze) { // seal, freeze
    if (!jsPreventExtensions(vm, o)) return false;
    if (o->a == O_PROXY || o->a == O_TYPED) return !vm.thrown;
    o->b |= freeze ? OF_FROZEN | OF_SEALED : OF_SEALED;
    for (uint32_t i = 0; i < o->n; i++) { o->props[i].fl &= ~static_cast<uint32_t>(P_CONFIG); if (freeze && !(o->props[i].fl & P_ACCESSOR)) o->props[i].fl &= ~static_cast<uint32_t>(P_WRITE); }
    return true;
}
static bool isLevel(Vm& vm, Obj* o, bool frozen) {
    if (jsExtensible(vm, o)) return false;
    Keys b(vm);
    jsKeys(vm, o, b, true, true);
    bool yes = true;
    for (size_t i = 0; i < b.len && yes && !vm.thrown; i += 8) { JsV k; memcpy(&k, b.data + i, 8); Desc d; if (jsOwn(vm, o, k, &d) && (d.fl & P_CONFIG || (frozen && !(d.fl & P_ACCESSOR) && d.fl & P_WRITE))) yes = false; }
    b.release();
    return yes;
}
static JsV objectText(Vm& vm, Args& a) {
    if (a.self == UNDEF) return text(vm, "[object Undefined]");
    if (a.self == NUL) return text(vm, "[object Null]");
    Obj* o = jsToObject(vm, a.self);
    JsV tag = TRY(jsGetFrom(vm, o, of(vm.sym.toStringTag_), a.self));
    if (isStr(tag)) return of(jsConcat(vm, jsConcat(vm, jsNarrow(vm, "[object ", 8), strOf(tag)), vm.at.one[']']));
    const char* n = o->a == O_ARRAY ? "[object Array]" : o->b & OF_CALL ? "[object Function]" : o->a == O_ERROR ? "[object Error]" : o->a == O_BOOLEAN ? "[object Boolean]" : o->a == O_NUMBER ? "[object Number]" : o->a == O_STRING ? "[object String]"
        : o->a == O_DATE ? "[object Date]" : o->a == O_REGEXP ? "[object RegExp]" : o->a == O_ARGUMENTS ? "[object Arguments]" : "[object Object]";
    return text(vm, n);
}
static JsV groupBy(Vm& vm, Args& a, bool map);
static const Item OBJECT[] = {
    {"assign", 2, FN {
        Obj* o = jsToObject(vm, a[0]);
        if (!o) return UNDEF;
        for (int i = 1; i < a.n; i++) {
            if (isNullish(a.v[i])) continue;
            Obj* f = jsToObject(vm, a.v[i]);
            Keys b(vm);
            jsKeys(vm, f, b, true, true);
            for (size_t k = 0; k < b.len && !vm.thrown; k += 8) { JsV key; memcpy(&key, b.data + k, 8); Desc d; if (jsOwn(vm, f, key, &d) && d.fl & P_ENUM) { JsV v = jsGetFrom(vm, f, key, of(f)); if (!vm.thrown) jsPut(vm, of(o), key, v); } }
            b.release();
            if (vm.thrown) return UNDEF;
        }
        return of(o);
    }},
    {"create", 2, FN {
        if (!isObj(a[0]) && a[0] != NUL) return typeError(vm, "a prototype must be an object or null");
        Obj* o = jsObject(vm, isObj(a[0]) ? objOf(a[0]) : nullptr);
        if (a[1] != UNDEF && !defineAll(vm, o, a[1])) return UNDEF;
        return of(o);
    }},
    {"defineProperty", 3, FN {
        if (!isObj(a[0])) return typeError(vm, "defineProperty needs an object");
        JsV k = TRY(jsKey(vm, a[1]));
        Desc d;
        if (!readDesc(vm, a[2], &d)) return UNDEF;
        if (!jsDefineDesc(vm, objOf(a[0]), k, d) && !vm.thrown) { Buffer b; jsText(vm, k, b); jsThrow(vm, E_TYPE, "'%s' cannot be redefined", b.text()); b.release(); }
        return a[0];
    }},
    {"defineProperties", 2, FN { if (!isObj(a[0])) return typeError(vm, "defineProperties needs an object"); defineAll(vm, objOf(a[0]), a[1]); return a[0]; }},
    {"entries", 1, FN { return listOf(vm, a[0], 2); }},
    {"keys", 1, FN { return listOf(vm, a[0], 0); }},
    {"values", 1, FN { return listOf(vm, a[0], 1); }},
    {"freeze", 1, FN { if (isObj(a[0]) && !level(vm, objOf(a[0]), true) && !vm.thrown) return typeError(vm, "the object cannot be frozen"); return a[0]; }},
    {"seal", 1, FN { if (isObj(a[0])) level(vm, objOf(a[0]), false); return a[0]; }},
    {"preventExtensions", 1, FN { if (isObj(a[0]) && !jsPreventExtensions(vm, objOf(a[0])) && !vm.thrown) return typeError(vm, "the object can still grow"); return a[0]; }},
    {"isExtensible", 1, FN { return ofBool(isObj(a[0]) && jsExtensible(vm, objOf(a[0]))); }},
    {"isFrozen", 1, FN { return ofBool(!isObj(a[0]) || isLevel(vm, objOf(a[0]), true)); }},
    {"isSealed", 1, FN { return ofBool(!isObj(a[0]) || isLevel(vm, objOf(a[0]), false)); }},
    {"fromEntries", 1, FN {
        Obj* o = jsObject(vm);
        Iter i;
        if (!jsIter(vm, a[0], &i)) return UNDEF;
        JsV e;
        while (jsIterNext(vm, &i, &e)) {
            if (!isObj(e)) { typeError(vm, "an entry must be an object"); jsIterClose(vm, &i); return UNDEF; }
            JsV k = jsGet(vm, e, ofInt(0)), v = vm.thrown ? UNDEF : jsGet(vm, e, ofInt(1));
            if (!vm.thrown) k = jsKey(vm, k);
            if (vm.thrown) { jsIterClose(vm, &i); return UNDEF; }
            jsDefine(vm, o, k, v);
        }
        return of(o);
    }},
    {"getOwnPropertyDescriptor", 2, FN { Obj* o = jsToObject(vm, a[0]); if (!o) return UNDEF; JsV k = TRY(jsKey(vm, a[1])); Desc d; return jsOwn(vm, o, k, &d) ? describe(vm, d) : UNDEF; }},
    {"getOwnPropertyDescriptors", 1, FN {
        Obj *o = jsToObject(vm, a[0]), *r = jsObject(vm);
        if (!o) return UNDEF;
        Keys b(vm);
        jsKeys(vm, o, b, true, true);
        for (size_t i = 0; i < b.len; i += 8) { JsV k; memcpy(&k, b.data + i, 8); Desc d; if (jsOwn(vm, o, k, &d)) jsDefine(vm, r, k, describe(vm, d)); }
        b.release();
        return of(r);
    }},
    {"getOwnPropertyNames", 1, FN { Obj *o = jsToObject(vm, a[0]), *r = jsArray(vm); if (!o) return UNDEF; Keys b(vm); jsKeys(vm, o, b, true, false); for (size_t i = 0; i < b.len; i += 8) { JsV k; memcpy(&k, b.data + i, 8); jsPush(vm, r, isInt(k) ? of(jsString(vm, k)) : k); } b.release(); if (o->a == O_ARRAY || o->a == O_STRING) jsPush(vm, r, of(vm.at.length_)); return of(r); }},
    {"getOwnPropertySymbols", 1, FN { Obj *o = jsToObject(vm, a[0]), *r = jsArray(vm); if (!o) return UNDEF; Keys b(vm); jsKeys(vm, o, b, false, true); for (size_t i = 0; i < b.len; i += 8) { JsV k; memcpy(&k, b.data + i, 8); if (isSym(k)) jsPush(vm, r, k); } b.release(); return of(r); }},
    {"getPrototypeOf", 1, FN { Obj* o = jsToObject(vm, a[0]); if (!o) return UNDEF; o = jsProtoOf(vm, o); return o ? of(o) : NUL; }},
    {"setPrototypeOf", 2, FN {
        if (!isObj(a[1]) && a[1] != NUL) return typeError(vm, "a prototype must be an object or null");
        if (isObj(a[0]) && !jsSetProto(vm, objOf(a[0]), isObj(a[1]) ? objOf(a[1]) : nullptr) && !vm.thrown) return typeError(vm, "the prototype cannot be changed");
        return a[0];
    }},
    {"hasOwn", 2, FN { Obj* o = jsToObject(vm, a[0]); if (!o) return UNDEF; JsV k = TRY(jsKey(vm, a[1])); Desc d; return ofBool(jsOwn(vm, o, k, &d)); }},
    {"is", 2, FN { if (isStr(a[0])) jsFlat(vm, strOf(a[0])); if (isStr(a[1])) jsFlat(vm, strOf(a[1])); return ofBool(jsSame(a[0], a[1], false)); }},
    {"groupBy", 2, FN { return groupBy(vm, a, false); }},
};
static const Item OBJECT_PROTO[] = {
    {"hasOwnProperty", 1, FN { JsV k = TRY(jsKey(vm, a[0])); Obj* o = jsToObject(vm, a.self); Desc d; return ofBool(o && jsOwn(vm, o, k, &d)); }},
    {"isPrototypeOf", 1, FN { if (!isObj(a[0]) || !isObj(a.self)) return FALSE_; for (Obj* o = jsProtoOf(vm, objOf(a[0])); o; o = jsProtoOf(vm, o)) if (o == objOf(a.self)) return TRUE_; return FALSE_; }},
    {"propertyIsEnumerable", 1, FN { JsV k = TRY(jsKey(vm, a[0])); Obj* o = jsToObject(vm, a.self); Desc d; return ofBool(o && jsOwn(vm, o, k, &d) && d.fl & P_ENUM); }},
    {"toLocaleString", 0, FN { return jsInvoke(vm, a.self, of(vm.at.toString_)); }},
    {"toString", 0, objectText},
    {"valueOf", 0, FN { Obj* o = jsToObject(vm, a.self); return o ? of(o) : UNDEF; }},
    {"__defineGetter__", 2, FN { JsV k = TRY(jsKey(vm, a[0])); if (isObj(a.self)) jsDefineDesc(vm, objOf(a.self), k, {UNDEF, a[1], UNDEF, P_ENUM | P_CONFIG, P_ENUM | P_CONFIG | P_HASGET}); return UNDEF; }},
    {"__defineSetter__", 2, FN { JsV k = TRY(jsKey(vm, a[0])); if (isObj(a.self)) jsDefineDesc(vm, objOf(a.self), k, {UNDEF, UNDEF, a[1], P_ENUM | P_CONFIG, P_ENUM | P_CONFIG | P_HASSET}); return UNDEF; }},
    {"__lookupGetter__", 1, FN { JsV k = TRY(jsKey(vm, a[0])); for (Obj* o = jsToObject(vm, a.self); o; o = jsProtoOf(vm, o)) { Desc d; if (jsOwn(vm, o, k, &d)) return d.get; } return UNDEF; }},
};

// ---------------------------------------------------------------------------
// Function
// ---------------------------------------------------------------------------
Source* jsSource(Vm& vm, const char* text, size_t n, const char* url, uint32_t line);
static JsV functionNew(Vm& vm, Args& a) { // new Function("a", "b", "return a + b")
    static const char* const HEAD[] = {"(function anonymous(", "(async function anonymous(", "(function* anonymous(", "(async function* anonymous("};
    Buffer b;
    b.append(HEAD[a.callee->nat.magic & 3]);
    for (int i = 0; i < a.n - 1; i++) { if (i) b.append(","); Str* s = jsString(vm, a.v[i]); if (vm.thrown) { b.release(); return UNDEF; } jsAddText(jsFlat(vm, s), b); }
    b.append("\n) {\n");
    if (a.n) { Str* s = jsString(vm, a.v[a.n - 1]); if (vm.thrown) { b.release(); return UNDEF; } jsAddText(jsFlat(vm, s), b); }
    b.append("\n})");
    JsV f = jsRun(vm, b.text(), b.len, "<function>", 1, FN_EVAL);
    b.release();
    return f;
}
static const Item FUNCTION[] = {
    {"call", 1, FN { return jsCall(vm, a.self, a[0], a.v + 1, a.n > 1 ? a.n - 1 : 0); }},
    {"apply", 2, FN {
        if (isNullish(a[1])) return jsCall(vm, a.self, a[0]);
        if (!isObj(a[1])) return typeError(vm, "apply needs a list of arguments");
        Obj* l = objOf(a[1]);
        uint32_t n = TRY(jsLength(vm, a[1]));
        if (n > 100000) return jsThrow(vm, E_RANGE, "too many arguments");
        Obj* c = jsArray(vm, n);
        for (uint32_t i = 0; i < n; i++) { JsV v = at(vm, l, i); if (vm.thrown || !jsPush(vm, c, v)) return UNDEF; }
        Keep keep(c);
        return jsCall(vm, a.self, a[0], c->elems, static_cast<int>(n));
    }},
    {"bind", 1, FN {
        if (!callable(a.self)) return typeError(vm, "bind needs a function");
        Obj *f = objOf(a.self), *extra = jsArray(vm), *o = jsObject(vm, f->proto, O_BOUND);
        for (int i = 1; i < a.n; i++) jsPush(vm, extra, a.v[i]);
        o->b = static_cast<uint8_t>(f->b & (OF_CALL | OF_NEW));
        o->bound.f = a.self; o->bound.self = a[0]; o->bound.args = of(extra);
        double n = jsNumber(vm, jsGet(vm, a.self, of(vm.at.length_))) - (a.n > 1 ? a.n - 1 : 0);
        JsV name = TRY(jsGet(vm, a.self, of(vm.at.name_)));
        jsDefine(vm, o, of(vm.at.length_), ofDouble(n > 0 ? n : 0), P_CONFIG);
        jsDefine(vm, o, of(vm.at.name_), of(jsConcat(vm, jsNarrow(vm, "bound ", 6), isStr(name) ? strOf(name) : vm.at.empty)), P_CONFIG);
        return of(o);
    }},
    {"toString", 0, FN {
        if (!callable(a.self)) return typeError(vm, "this is not a function");
        Obj* f = objOf(a.self);
        if (f->a == O_FUNCTION) { Code* c = f->fn.code; if (c->source->url && startsWith(c->source->url, "browser:")) { JsV n = jsGet(vm, a.self, of(vm.at.name_)); return of(jsConcat(vm, jsConcat(vm, jsNarrow(vm, "function ", 9), isStr(n) ? strOf(n) : vm.at.empty), jsNarrow(vm, "() {\n    [native code]\n}", 24))); } if (c->to > c->from) return of(jsUtf8(vm, c->source->text + c->from, c->to - c->from)); }
        Str* name = f->a == O_NATIVE && f->nat.name ? f->nat.name : vm.at.empty;
        return of(jsConcat(vm, jsConcat(vm, jsNarrow(vm, "function ", 9), name), jsNarrow(vm, "() {\n    [native code]\n}", 24)));
    }},
};

// ---------------------------------------------------------------------------
// Error
// ---------------------------------------------------------------------------
void jsNewTrace(Vm& vm, Obj* e);
static JsV errorNew(Vm& vm, Args& a) {
    int kind = a.callee->nat.magic; // a Proto
    int m = kind == PR_AGGREGATE ? 1 : 0;
    Obj* e = jsObject(vm, jsProtoFor(vm, a.target, static_cast<Proto>(kind)), O_ERROR);
    if (vm.thrown) return UNDEF;
    if (a[m] != UNDEF) { Str* s = TRY(jsString(vm, a[m])); jsDefine(vm, e, of(vm.at.message_), of(s), P_METHOD); }
    if (isObj(a[m + 1]) && jsHas(vm, objOf(a[m + 1]), of(vm.at.cause_))) jsDefine(vm, e, of(vm.at.cause_), jsGet(vm, a[m + 1], of(vm.at.cause_)), P_METHOD);
    if (m) { Obj* l = jsArray(vm); Iter i; if (!jsIter(vm, a[0], &i)) return UNDEF; JsV v; while (jsIterNext(vm, &i, &v)) jsPush(vm, l, v); jsDefine(vm, e, of(vm.at.errors_), of(l), P_METHOD); }
    if (vm.thrown) return UNDEF;
    jsNewTrace(vm, e);
    return of(e);
}

// ---------------------------------------------------------------------------
// Iterators
// ---------------------------------------------------------------------------
enum { IT_KEYS, IT_VALUES, IT_ENTRIES, IT_TEXT, IT_MAPKEYS, IT_MAPVALUES, IT_MAPENTRIES, IT_SETVALUES, IT_SETENTRIES, IT_MATCHES, IT_WRAP, IT_MAP, IT_FILTER, IT_TAKE, IT_DROP, IT_FLATMAP };
struct Entry : Cell { JsV key, v; Entry *next, *prev, *chain; };
static JsV cellV(Cell* c) { return tagged(TAG_CELL, reinterpret_cast<uintptr_t>(c)); }
JsV jsIterator(Vm& vm, JsV over, int kind, JsV more = UNDEF) {
    static const char* const NAMES[] = {"Array Iterator", "Array Iterator", "Array Iterator", "String Iterator", "Map Iterator", "Map Iterator", "Map Iterator", "Set Iterator", "Set Iterator", "RegExp String Iterator", "Iterator Helper", "Iterator Helper", "Iterator Helper", "Iterator Helper", "Iterator Helper", "Iterator Helper"};
    (void)NAMES;
    Obj* i = jsObject(vm, vm.protos[PR_ITER], O_ITERATOR);
    i->slot.s[0] = over; i->slot.s[1] = ofInt(0); i->slot.s[2] = ofInt(kind); i->slot.s[3] = more;
    return of(i);
}
JsV jsNextOf(Vm& vm, Obj* it, bool* done);
JsV jsRegexExec(Vm& vm, JsV re, Str* s);
JsV jsIterNative(Vm& vm, Args& a) {
    if (!isClass(a.self, O_ITERATOR)) return typeError(vm, "this is not an iterator");
    bool done = false;
    JsV v = jsNextOf(vm, objOf(a.self), &done);
    return vm.thrown ? UNDEF : jsResult(vm, done ? UNDEF : v, done);
}
static JsV pair(Vm& vm, JsV x, JsV y) { Obj* e = jsArray(vm, 2); jsPush(vm, e, x); jsPush(vm, e, y); return of(e); }
JsV jsNextOf(Vm& vm, Obj* it, bool* done) {
    JsV* s = it->slot.s;
    int kind = intOf(s[2]);
    if (s[0] == UNDEF) { *done = true; return UNDEF; }
    if (kind <= IT_ENTRIES) {
        Obj* o = objOf(s[0]);
        uint32_t i = static_cast<uint32_t>(intOf(s[1])), n = o->a == O_ARRAY ? o->arr.len : jsLength(vm, s[0]);
        if (vm.thrown) return UNDEF;
        if (i >= n) { s[0] = UNDEF; *done = true; return UNDEF; }
        s[1] = ofInt(static_cast<int32_t>(i + 1));
        if (kind == IT_KEYS) return number(i);
        JsV v = at(vm, o, i);
        return kind == IT_VALUES ? v : pair(vm, number(i), v);
    }
    if (kind == IT_TEXT) {
        const Str* t = jsFlat(vm, strOf(s[0]));
        uint32_t i = static_cast<uint32_t>(intOf(s[1]));
        if (i >= t->n) { s[0] = UNDEF; *done = true; return UNDEF; }
        uint32_t n = t->at(i) >= 0xD800 && t->at(i) < 0xDC00 && i + 1 < t->n && t->at(i + 1) >= 0xDC00 && t->at(i + 1) < 0xE000 ? 2 : 1;
        s[1] = ofInt(static_cast<int32_t>(i + n));
        return of(jsSlice(vm, strOf(s[0]), i, i + n));
    }
    if (kind <= IT_SETENTRIES) {
        Obj* m = objOf(s[0]);
        Entry* e = isInt(s[1]) ? static_cast<Entry*>(m->host.q) : static_cast<Entry*>(ptrOf(s[1]));
        while (e && e->b) e = e->prev; // deleted meanwhile: back to one that is still there
        e = e ? e->next : nullptr;
        if (!e) { s[0] = UNDEF; *done = true; return UNDEF; }
        s[1] = cellV(e);
        return kind == IT_MAPKEYS || kind == IT_SETVALUES ? e->key : kind == IT_MAPVALUES ? e->v : kind == IT_MAPENTRIES ? pair(vm, e->key, e->v) : pair(vm, e->key, e->key);
    }
    if (kind == IT_MATCHES) { // s[1]: 1 once a match that is not global was given
        if (s[1] == ofInt(1)) { s[0] = UNDEF; *done = true; return UNDEF; }
        JsV r = jsRegexExec(vm, s[0], strOf(s[3]));
        if (vm.thrown) return UNDEF;
        if (r == NUL) { s[0] = UNDEF; *done = true; return UNDEF; }
        JsV flags = jsGet(vm, s[0], of(vm.at.flags_));
        bool all = false;
        if (isStr(flags)) { const Str* f = jsFlat(vm, strOf(flags)); for (uint32_t i = 0; i < f->n; i++) all |= f->at(i) == 'g'; }
        if (!all) s[1] = ofInt(1);
        else { JsV m = jsGet(vm, r, ofInt(0)); if (isStr(m) && !strOf(m)->n) jsPut(vm, s[0], of(vm.at.lastIndex_), ofDouble(jsInteger(vm, jsGet(vm, s[0], of(vm.at.lastIndex_))) + 1)); }
        return r;
    }
    // Helpers: s[0] = array [iterator, next, inner iterator, inner next], s[1] = count, s[3] = function or number
    Obj* p = objOf(s[0]);
    Iter i = {p->elems[0], p->elems[1]};
    for (;;) {
        JsV v;
        if (kind == IT_FLATMAP && p->elems[2] != UNDEF) { Iter k = {p->elems[2], p->elems[3]}; if (jsIterNext(vm, &k, &v)) return v; if (vm.thrown) return UNDEF; p->elems[2] = UNDEF; }
        int32_t count = intOf(s[1]);
        s[1] = ofInt(count + 1);
        if (kind == IT_TAKE && count >= numOf(s[3])) { jsIterClose(vm, &i); s[0] = UNDEF; *done = true; return UNDEF; }
        if (!jsIterNext(vm, &i, &v)) { s[0] = UNDEF; *done = true; return UNDEF; }
        if (kind == IT_WRAP || kind == IT_TAKE || (kind == IT_DROP && count >= numOf(s[3]))) return v;
        if (kind == IT_DROP) continue;
        JsV args[2] = {v, ofInt(count)};
        JsV r = jsCall(vm, s[3], UNDEF, args, 2);
        if (vm.thrown) { jsIterClose(vm, &i); return UNDEF; }
        if (kind == IT_MAP) return r;
        if (kind == IT_FILTER) { if (jsTrue(r)) return v; continue; }
        Iter k;
        if (!jsIter(vm, r, &k)) { jsIterClose(vm, &i); return UNDEF; }
        p->elems[2] = k.it; p->elems[3] = k.next;
    }
}
static JsV helper(Vm& vm, JsV self, int kind, JsV more) {
    if (!isObj(self)) return typeError(vm, "this is not an iterator");
    JsV next = TRY(jsGet(vm, self, of(vm.at.next_)));
    Obj* p = jsArray(vm, 4);
    jsPush(vm, p, self); jsPush(vm, p, next); jsPush(vm, p, UNDEF); jsPush(vm, p, UNDEF);
    if ((kind == IT_MAP || kind == IT_FILTER || kind == IT_FLATMAP) && !callable(more)) return typeError(vm, "a function was expected");
    if (kind == IT_TAKE || kind == IT_DROP) { double d = jsNumber(vm, more); if (vm.thrown) return UNDEF; if (d != d || d < 0) return jsThrow(vm, E_RANGE, "a number from 0 was expected"); more = ofDouble(d); }
    return jsIterator(vm, of(p), kind, more);
}
static JsV consume(Vm& vm, Args& a) { // forEach 0, toArray 1, reduce 2, some 3, every 4, find 5
    int what = a.callee->nat.magic;
    if (!isObj(a.self)) return typeError(vm, "this is not an iterator");
    Iter i = {a.self, jsGet(vm, a.self, of(vm.at.next_))};
    if (vm.thrown) return UNDEF;
    if (what != 1 && !callable(a[0])) return typeError(vm, "a function was expected");
    Obj* list = what == 1 ? jsArray(vm) : nullptr;
    JsV v, sum = a[1];
    int32_t n = 0;
    if (what == 2 && a.n < 2) { if (!jsIterNext(vm, &i, &sum)) return vm.thrown ? UNDEF : typeError(vm, "nothing to reduce"); n = 1; }
    while (jsIterNext(vm, &i, &v)) {
        if (what == 1) { jsPush(vm, list, v); continue; }
        JsV args[3] = {what == 2 ? sum : v, what == 2 ? v : ofInt(n), ofInt(n)};
        n++;
        JsV r = jsCall(vm, a[0], UNDEF, args, what == 2 ? 3 : 2);
        if (vm.thrown) { jsIterClose(vm, &i); return UNDEF; }
        if (what == 2) sum = r;
        if ((what == 3 && jsTrue(r)) || (what == 4 && !jsTrue(r)) || (what == 5 && jsTrue(r))) { jsIterClose(vm, &i); return what == 5 ? v : ofBool(what == 3); }
    }
    if (vm.thrown) return UNDEF;
    return what == 1 ? of(list) : what == 2 ? sum : what == 3 ? FALSE_ : what == 4 ? TRUE_ : UNDEF;
}

// ---------------------------------------------------------------------------
// Array
// ---------------------------------------------------------------------------
static JsV arrayNew(Vm& vm, Args& a) {
    Obj* o = jsObject(vm, jsProtoFor(vm, a.target, PR_ARRAY), O_ARRAY);
    if (vm.thrown) return UNDEF;
    if (a.n == 1 && isNumber(a[0])) {
        double d = numOf(a[0]);
        if (d < 0 || d > 4294967295.0 || d != jsFloor(d)) return jsThrow(vm, E_RANGE, "invalid array length");
        o->arr.len = static_cast<uint32_t>(d);
        return of(o);
    }
    for (int i = 0; i < a.n; i++) if (!jsPush(vm, o, a.v[i])) return UNDEF;
    return of(o);
}
static const Item ARRAY[] = {
    {"isArray", 1, FN { JsV v = a[0]; while (isClass(v, O_PROXY)) v = objOf(v)->slot.s[0]; return ofBool(isClass(v, O_ARRAY)); }},
    {"of", 0, FN { Obj* o = jsArray(vm, static_cast<uint32_t>(a.n)); for (int i = 0; i < a.n; i++) jsPush(vm, o, a.v[i]); return of(o); }},
    {"from", 1, FN {
        JsV made = UNDEF;
        if (isObj(a.self) && objOf(a.self)->b & OF_NEW && !(isClass(a.self, O_NATIVE) && objOf(a.self)->nat.call == arrayNew)) { made = TRY(jsNew(vm, a.self, nullptr, 0)); }
        Obj* o = isObj(made) ? objOf(made) : jsArray(vm);
        bool map = a[1] != UNDEF;
        if (map && !callable(a[1])) return typeError(vm, "a function was expected");
        if (isNullish(a[0])) return typeError(vm, "nothing to make an array from");
        JsV f = TRY(jsGet(vm, a[0], of(vm.sym.iterator_)));
        uint32_t k = 0;
        if (!isNullish(f)) {
            Iter i;
            if (!jsIter(vm, a[0], &i)) return UNDEF;
            JsV v;
            while (jsIterNext(vm, &i, &v)) {
                if (map) { JsV args[2] = {v, number(k)}; v = jsCall(vm, a[1], a[2], args, 2); }
                if (vm.thrown || !jsDefine(vm, o, indexKey(vm, k++), v)) { jsIterClose(vm, &i); return UNDEF; }
            }
            if (vm.thrown) return UNDEF;
        } else {
            Obj* l = jsToObject(vm, a[0]);
            uint32_t n = TRY(jsLength(vm, of(l)));
            for (; k < n; k++) { JsV v = TRY(at(vm, l, k)); if (map) { JsV args[2] = {v, number(k)}; v = TRY(jsCall(vm, a[1], a[2], args, 2)); } if (!jsDefine(vm, o, indexKey(vm, k), v)) return UNDEF; }
        }
        if (o->a != O_ARRAY || o->arr.len != k) setLength(vm, o, k);
        return of(o);
    }},
};
#define SELF Obj* o = jsToObject(vm, a.self); if (!o) return UNDEF; uint32_t n = jsLength(vm, of(o)); if (vm.thrown) return UNDEF
static JsV each(Vm& vm, Args& a, int what) { // 0 forEach, 1 map, 2 filter, 3 some, 4 every, 5 find, 6 findIndex, 7 findLast, 8 findLastIndex, 9 flatMap
    SELF;
    if (!callable(a[0])) return typeError(vm, "a function was expected");
    Obj* r = what == 1 || what == 2 || what == 9 ? jsArray(vm, what == 1 && n < 1000000 ? n : 0) : nullptr;
    if (what == 1) r->arr.len = n;
    bool finds = what >= 5 && what <= 8;
    for (uint32_t k = 0; k < n; k++) {
        uint32_t i = what == 7 || what == 8 ? n - 1 - k : k;
        if (!finds && !has(vm, o, i)) { if (vm.thrown) return UNDEF; continue; }
        JsV v = TRY(at(vm, o, i));
        JsV args[3] = {v, number(i), of(o)};
        JsV x = TRY(jsCall(vm, a[0], a[1], args, 3));
        switch (what) {
            case 1: if (!jsDefine(vm, r, indexKey(vm, i), x)) return UNDEF; break;
            case 2: if (jsTrue(x)) jsPush(vm, r, v); break;
            case 3: if (jsTrue(x)) return TRUE_; break;
            case 4: if (!jsTrue(x)) return FALSE_; break;
            case 5: case 7: if (jsTrue(x)) return v; break;
            case 6: case 8: if (jsTrue(x)) return number(i); break;
            case 9: if (isClass(x, O_ARRAY)) { for (uint32_t j = 0; j < objOf(x)->arr.len; j++) if (has(vm, objOf(x), j)) jsPush(vm, r, at(vm, objOf(x), j)); } else jsPush(vm, r, x); break;
            default: break;
        }
        if (vm.thrown) return UNDEF;
    }
    if (r) return of(r);
    return what == 3 ? FALSE_ : what == 4 ? TRUE_ : what == 6 || what == 8 ? ofInt(-1) : UNDEF;
}
static JsV reduce(Vm& vm, Args& a, bool right) {
    SELF;
    if (!callable(a[0])) return typeError(vm, "a function was expected");
    uint32_t k = 0;
    JsV sum = a[1];
    if (a.n < 2) { while (k < n && !has(vm, o, right ? n - 1 - k : k)) k++; if (k >= n) return vm.thrown ? UNDEF : typeError(vm, "nothing to reduce"); sum = TRY(at(vm, o, right ? n - 1 - k : k)); k++; }
    for (; k < n; k++) {
        uint32_t i = right ? n - 1 - k : k;
        if (!has(vm, o, i)) { if (vm.thrown) return UNDEF; continue; }
        JsV args[4] = {sum, at(vm, o, i), number(i), of(o)};
        if (vm.thrown) return UNDEF;
        sum = TRY(jsCall(vm, a[0], UNDEF, args, 4));
    }
    return sum;
}
bool jsStrictV(Vm& vm, JsV a, JsV b);
static JsV search(Vm& vm, Args& a, int what) { // 0 indexOf, 1 lastIndexOf, 2 includes
    SELF;
    if (!n) return what == 2 ? FALSE_ : ofInt(-1);
    if (what == 1) {
        double from = a.n > 1 ? jsInteger(vm, a[1]) : n - 1.0;
        if (from < 0) from += n;
        if (from < 0) return ofInt(-1);
        for (uint32_t i = from >= n ? n : static_cast<uint32_t>(from) + 1; i-- > 0;) if (has(vm, o, i) && jsStrictV(vm, at(vm, o, i), a[0])) return number(i);
        return ofInt(-1);
    }
    uint32_t i = place(vm, a[1], n, 0);
    if (vm.thrown) return UNDEF;
    if (what == 2 && isStr(a[0])) jsFlat(vm, strOf(a[0]));
    for (; i < n; i++) {
        JsV v = at(vm, o, i);
        if (vm.thrown) return UNDEF;
        if (what == 2) { if (isStr(v)) jsFlat(vm, strOf(v)); if (jsSame(v, a[0], true)) return TRUE_; }
        else if (jsStrictV(vm, v, a[0]) && has(vm, o, i)) return number(i);
    }
    return what == 2 ? FALSE_ : ofInt(-1);
}
static int order(Vm& vm, JsV f, JsV x, JsV y) {
    if (f != UNDEF) { JsV args[2] = {x, y}; JsV r = jsCall(vm, f, UNDEF, args, 2); double d = isInt(r) ? intOf(r) : vm.thrown ? 0 : jsNumber(vm, r); return d < 0 ? -1 : d > 0; }
    if (isInt(x) && isInt(y) && intOf(x) >= 0 && intOf(y) >= 0 && intOf(x) < 10 && intOf(y) < 10) return intOf(x) - intOf(y);
    Str *s = jsString(vm, x), *t = jsString(vm, y);
    return vm.thrown ? 0 : jsCompare(jsFlat(vm, s), jsFlat(vm, t));
}
bool jsSort(Vm& vm, JsV* v, uint32_t n, JsV f) { // stable; the caller keeps the owner of v, see Keep
    if (n < 2) return true;
    Obj* other = jsArray(vm, n);
    if (vm.thrown) return false;
    Keep keep(other);
    for (uint32_t i = 0; i < n; i++) other->elems[i] = UNDEF;
    other->elemN = other->arr.len = n;
    JsV *from = v, *to = other->elems;
    for (uint32_t i = 0; i < n; i += 8) for (uint32_t j = i + 1; j < i + 8 && j < n; j++) { // short runs first
        JsV x = v[j];
        uint32_t k = j;
        while (k > i) { int c = order(vm, f, v[k - 1], x); if (vm.thrown) return false; if (c <= 0) break; v[k] = v[k - 1]; k--; }
        v[k] = x;
    }
    for (uint32_t run = 8; run < n; run *= 2) {
        for (uint32_t i = 0; i < n; i += run * 2) {
            uint32_t m = i + run < n ? i + run : n, e = i + run * 2 < n ? i + run * 2 : n, l = i, r = m;
            for (uint32_t k = i; k < e; k++) {
                bool left = l < m && (r >= e || order(vm, f, from[l], from[r]) <= 0);
                if (vm.thrown) return false;
                to[k] = left ? from[l++] : from[r++];
            }
        }
        JsV* t = from; from = to; to = t;
    }
    if (from != v) memcpy(v, from, n * 8u);
    return true;
}
static JsV sortInto(Vm& vm, Obj* o, uint32_t n, JsV f, Obj* into) {
    if (f != UNDEF && !callable(f)) return typeError(vm, "a function was expected");
    Obj* l = jsArray(vm, n < 1000000 ? n : 0);
    Keep keep(l);
    uint32_t undefined = 0;
    for (uint32_t i = 0; i < n; i++) { if (o == into && !has(vm, o, i)) continue; JsV v = at(vm, o, i); if (vm.thrown) return UNDEF; if (v == UNDEF) undefined++; else jsPush(vm, l, v); }
    if (vm.thrown || !jsSort(vm, l->elems, l->elemN, f)) return UNDEF;
    uint32_t k = l->elemN;
    for (uint32_t i = 0; i < k; i++) if (!jsPut(vm, of(into), indexKey(vm, i), l->elems[i])) return UNDEF;
    for (uint32_t i = 0; i < undefined; i++) if (!jsPut(vm, of(into), indexKey(vm, k++), UNDEF)) return UNDEF;
    for (; k < n; k++) if (stopped(vm) || !jsDelete(vm, into, indexKey(vm, k))) return UNDEF;
    return of(into);
}
static bool flatten(Vm& vm, Obj* from, double depth, Obj* to) {
    if (jsLowStack()) { jsThrow(vm, E_RANGE, "too much recursion"); return false; }
    uint32_t n = jsLength(vm, of(from));
    for (uint32_t i = 0; i < n && !vm.thrown; i++) {
        if (!has(vm, from, i)) continue;
        JsV v = at(vm, from, i);
        if (depth >= 1 && isClass(v, O_ARRAY)) { if (!flatten(vm, objOf(v), depth - 1, to)) return false; } else jsPush(vm, to, v);
    }
    return !vm.thrown;
}
static int g_joining = 0;
static JsV join(Vm& vm, Obj* o, uint32_t n, Str* sep, bool locale) {
    struct Guard { Guard() { g_joining++; } ~Guard() { g_joining--; } } guard;
    if (g_joining > 60) return of(vm.at.empty); // an array inside itself
    Str* r = vm.at.empty;
    for (uint32_t i = 0; i < n; i++) {
        if (i && sep->n) r = jsConcat(vm, r, sep);
        JsV v = TRY(at(vm, o, i));
        if (isNullish(v) || v == HOLE) continue;
        if (locale) { v = TRY(jsInvoke(vm, v, keyOf(jsAtom(vm, "toLocaleString")))); }
        Str* s = TRY(jsString(vm, v));
        r = TRY(jsConcat(vm, r, s));
    }
    return of(r);
}
static JsV splice(Vm& vm, Args& a) {
    SELF;
    uint32_t from = place(vm, a[0], n, 0);
    uint32_t add = a.n > 2 ? static_cast<uint32_t>(a.n - 2) : 0, gone = a.n == 0 ? 0 : n - from;
    if (a.n > 1) { double d = jsInteger(vm, a[1]); gone = d < 0 ? 0 : d < gone ? static_cast<uint32_t>(d) : gone; }
    if (vm.thrown) return UNDEF;
    Obj* r = jsArray(vm, gone < 1000000 ? gone : 0);
    if (o->a == O_ARRAY && o->elemN == n && !o->b && !o->ex) { // moved in one piece
        for (uint32_t i = 0; i < gone; i++) jsPush(vm, r, o->elems[from + i]);
        if (add > gone) { for (uint32_t i = 0; i < add - gone; i++) if (!jsPush(vm, o, UNDEF)) return UNDEF; }
        uint32_t rest = n - from - gone;
        JsV* e = o->elems;
        if (add > gone) for (uint32_t i = rest; i-- > 0;) e[from + add + i] = e[from + gone + i];
        else if (add < gone) for (uint32_t i = 0; i < rest; i++) e[from + add + i] = e[from + gone + i];
        for (uint32_t i = 0; i < add; i++) e[from + i] = a.v[2 + i];
        if (add < gone) o->elemN = o->arr.len = n - gone + add;
        return of(r);
    }
    for (uint32_t i = 0; i < gone; i++) if (has(vm, o, from + i)) { JsV v = TRY(at(vm, o, from + i)); jsDefine(vm, r, indexKey(vm, i), v); } else if (vm.thrown) return UNDEF;
    setLength(vm, r, gone);
    uint32_t rest = n - from - gone;
    for (uint32_t k = 0; k < rest && add != gone; k++) {
        uint32_t i = add > gone ? rest - 1 - k : k;
        if (has(vm, o, from + gone + i)) { JsV v = TRY(at(vm, o, from + gone + i)); if (!jsPut(vm, of(o), indexKey(vm, from + add + i), v)) return UNDEF; } else if (!vm.thrown) jsDelete(vm, o, indexKey(vm, from + add + i));
        if (vm.thrown) return UNDEF;
    }
    for (uint32_t i = n; i > n - gone + add && i > 0; i--) { if (stopped(vm)) return UNDEF; jsDelete(vm, o, indexKey(vm, i - 1)); }
    for (uint32_t i = 0; i < add; i++) if (!jsPut(vm, of(o), indexKey(vm, from + i), a.v[2 + i])) return UNDEF;
    setLength(vm, o, n - gone + add);
    return of(r);
}
static const Item ARRAY_PROTO[] = {
    {"forEach", 1, FN { return each(vm, a, 0); }}, {"map", 1, FN { return each(vm, a, 1); }}, {"filter", 1, FN { return each(vm, a, 2); }}, {"some", 1, FN { return each(vm, a, 3); }},
    {"every", 1, FN { return each(vm, a, 4); }}, {"find", 1, FN { return each(vm, a, 5); }}, {"findIndex", 1, FN { return each(vm, a, 6); }}, {"findLast", 1, FN { return each(vm, a, 7); }},
    {"findLastIndex", 1, FN { return each(vm, a, 8); }}, {"flatMap", 1, FN { return each(vm, a, 9); }}, {"reduce", 1, FN { return reduce(vm, a, false); }}, {"reduceRight", 1, FN { return reduce(vm, a, true); }},
    {"indexOf", 1, FN { return search(vm, a, 0); }}, {"lastIndexOf", 1, FN { return search(vm, a, 1); }}, {"includes", 1, FN { return search(vm, a, 2); }},
    {"push", 1, FN {
        if (isClass(a.self, O_ARRAY) && !(objOf(a.self)->b & OF_FIXED)) { Obj* o = objOf(a.self); for (int i = 0; i < a.n; i++) if (!jsPush(vm, o, a.v[i])) return UNDEF; return number(o->arr.len); }
        SELF;
        for (int i = 0; i < a.n; i++) if (!jsPut(vm, of(o), indexKey(vm, n++), a.v[i])) return UNDEF;
        setLength(vm, o, n);
        return number(n);
    }},
    {"pop", 0, FN {
        SELF;
        if (!n) { setLength(vm, o, 0); return UNDEF; }
        JsV v = TRY(at(vm, o, n - 1));
        if (!jsDelete(vm, o, indexKey(vm, n - 1))) return vm.thrown ? UNDEF : typeError(vm, "the array cannot be changed");
        setLength(vm, o, n - 1);
        return v;
    }},
    {"shift", 0, FN { JsV args[2] = {ofInt(0), ofInt(1)}; Args b = {a.self, args, 2, UNDEF, a.callee}; if (isClass(a.self, O_ARRAY) && objOf(a.self)->b & OF_FROZEN) return typeError(vm, "the array cannot be changed"); JsV r = TRY(splice(vm, b)); return jsGet(vm, r, ofInt(0)); }},
    {"unshift", 1, FN {
        Obj* l = jsArray(vm, static_cast<uint32_t>(a.n) + 2);
        jsPush(vm, l, ofInt(0)); jsPush(vm, l, ofInt(0));
        for (int i = 0; i < a.n; i++) jsPush(vm, l, a.v[i]);
        Keep keep(l);
        Args b = {a.self, l->elems, a.n + 2, UNDEF, a.callee};
        TRY(splice(vm, b));
        return jsGet(vm, a.self, of(vm.at.length_));
    }},
    {"splice", 2, splice},
    {"slice", 2, FN {
        SELF;
        uint32_t from = place(vm, a[0], n, 0), to = place(vm, a[1], n, n);
        if (vm.thrown) return UNDEF;
        Obj* r = jsArray(vm, to > from && to - from < 1000000 ? to - from : 0);
        for (uint32_t i = from; i < to; i++) { if (!has(vm, o, i)) jsPush(vm, r, HOLE); else jsPush(vm, r, at(vm, o, i)); if (vm.thrown) return UNDEF; }
        return of(r);
    }},
    {"concat", 1, FN {
        Obj *o = jsToObject(vm, a.self), *r = jsArray(vm);
        if (!o) return UNDEF;
        for (int k = -1; k < a.n; k++) {
            JsV v = k < 0 ? of(o) : a.v[k];
            bool spread = isClass(v, O_ARRAY);
            if (isObj(v)) { JsV s = TRY(jsGet(vm, v, of(vm.sym.isConcatSpreadable_))); if (s != UNDEF) spread = jsTrue(s); }
            if (!spread) { jsPush(vm, r, v); continue; }
            uint32_t n = TRY(jsLength(vm, v));
            for (uint32_t i = 0; i < n; i++) { jsPush(vm, r, has(vm, objOf(v), i) ? at(vm, objOf(v), i) : HOLE); if (vm.thrown) return UNDEF; }
        }
        return of(r);
    }},
    {"join", 1, FN { SELF; Str* s = a[0] == UNDEF ? vm.at.one[','] : jsString(vm, a[0]); return vm.thrown ? UNDEF : join(vm, o, n, s, false); }},
    {"toString", 0, FN { Obj* o = jsToObject(vm, a.self); if (!o) return UNDEF; JsV f = TRY(jsGet(vm, of(o), "join")); return callable(f) ? jsCall(vm, f, of(o)) : objectText(vm, a); }},
    {"toLocaleString", 0, FN { SELF; return join(vm, o, n, vm.at.one[','], true); }},
    {"reverse", 0, FN {
        SELF;
        for (uint32_t i = 0; i < n / 2; i++) {
            uint32_t j = n - 1 - i;
            bool x = has(vm, o, i), y = has(vm, o, j);
            JsV v = x ? at(vm, o, i) : UNDEF, w = y ? at(vm, o, j) : UNDEF;
            if (vm.thrown) return UNDEF;
            if (y) { if (!jsPut(vm, of(o), indexKey(vm, i), w)) return UNDEF; } else jsDelete(vm, o, indexKey(vm, i));
            if (x) { if (!jsPut(vm, of(o), indexKey(vm, j), v)) return UNDEF; } else jsDelete(vm, o, indexKey(vm, j));
        }
        return of(o);
    }},
    {"sort", 1, FN { SELF; return sortInto(vm, o, n, a[0], o); }},
    {"toSorted", 1, FN { SELF; return sortInto(vm, o, n, a[0], jsArray(vm)); }},
    {"toReversed", 0, FN { SELF; Obj* r = jsArray(vm, n < 1000000 ? n : 0); for (uint32_t i = n; i-- > 0;) { JsV v = TRY(at(vm, o, i)); jsPush(vm, r, v); } return of(r); }},
    {"toSpliced", 2, FN { SELF; Obj* r = jsArray(vm); for (uint32_t i = 0; i < n; i++) { JsV v = TRY(at(vm, o, i)); jsPush(vm, r, v); } Args b = {of(r), a.v, a.n, UNDEF, a.callee}; TRY(splice(vm, b)); return of(r); }},
    {"with", 2, FN {
        SELF;
        double i = TRY(jsInteger(vm, a[0]));
        if (i < 0) i += n;
        if (i < 0 || i >= n) return jsThrow(vm, E_RANGE, "the index is outside of the array");
        Obj* r = jsArray(vm);
        for (uint32_t k = 0; k < n; k++) { JsV v = TRY(at(vm, o, k)); jsPush(vm, r, k == i ? a[1] : v); }
        return of(r);
    }},
    {"at", 1, FN { SELF; double i = TRY(jsInteger(vm, a[0])); if (i < 0) i += n; return i < 0 || i >= n ? UNDEF : at(vm, o, static_cast<uint32_t>(i)); }},
    {"fill", 1, FN { SELF; uint32_t i = place(vm, a[1], n, 0), to = place(vm, a[2], n, n); if (vm.thrown) return UNDEF; for (; i < to; i++) if (!jsPut(vm, of(o), indexKey(vm, i), a[0])) return UNDEF; return of(o); }},
    {"copyWithin", 2, FN {
        SELF;
        uint32_t to = place(vm, a[0], n, 0), from = place(vm, a[1], n, 0), end = place(vm, a[2], n, n);
        if (vm.thrown) return UNDEF;
        uint32_t count = end > from ? end - from : 0;
        if (count > n - to) count = n - to;
        for (uint32_t k = 0; k < count; k++) { uint32_t i = from < to ? count - 1 - k : k; if (has(vm, o, from + i)) { if (!jsPut(vm, of(o), indexKey(vm, to + i), at(vm, o, from + i))) return UNDEF; } else jsDelete(vm, o, indexKey(vm, to + i)); if (vm.thrown) return UNDEF; }
        return of(o);
    }},
    {"flat", 0, FN { Obj* o = jsToObject(vm, a.self); if (!o) return UNDEF; double d = a[0] == UNDEF ? 1 : jsInteger(vm, a[0]); Obj* r = jsArray(vm); return !vm.thrown && flatten(vm, o, d, r) ? of(r) : UNDEF; }},
    {"keys", 0, FN { Obj* o = jsToObject(vm, a.self); return o ? jsIterator(vm, of(o), IT_KEYS) : UNDEF; }},
    {"entries", 0, FN { Obj* o = jsToObject(vm, a.self); return o ? jsIterator(vm, of(o), IT_ENTRIES) : UNDEF; }},
    {"values", 0, FN { Obj* o = jsToObject(vm, a.self); return o ? jsIterator(vm, of(o), IT_VALUES) : UNDEF; }},
};

// ---------------------------------------------------------------------------
// Map, Set, WeakMap, WeakSet
// ---------------------------------------------------------------------------
static uint32_t hashV(Vm& vm, JsV v) {
    if (isStr(v)) { Str* s = strOf(v); if (!s->hash) { jsFlat(vm, s); uint32_t h = 2166136261u; for (uint32_t i = 0; i < s->n; i++) h = (h ^ s->at(i)) * 16777619u; s->hash = h ^ h >> 15; } return s->hash; }
    if (isBig(v)) return static_cast<uint32_t>(jsBigBits(v)) * 2654435769u;
    uint64_t u = v.u;
    if (isDouble(v) && doubleOf(v) == 0) u = ofInt(0).u;
    u ^= u >> 33; u *= 0xff51afd7ed558ccdull; u ^= u >> 33;
    return static_cast<uint32_t>(u);
}
static Entry* lookup(Vm& vm, Obj* m, JsV key) {
    if (!m->host.p) return nullptr;
    if (isStr(key)) jsFlat(vm, strOf(key));
    for (Entry* e = static_cast<Entry**>(m->host.p)[hashV(vm, key) & static_cast<uint32_t>(intOf(m->host.v) - 1)]; e; e = e->chain) if (jsSame(e->key, key, true)) return e;
    return nullptr;
}
static void initMap(Vm& vm, Obj* m) { Entry* e = static_cast<Entry*>(jsCell(vm, C_PAIR, sizeof(Entry))); e->a = 1; e->key = e->v = UNDEF; e->prev = e; m->host.p = nullptr; m->host.q = e; m->host.v = m->host.w = ofInt(0); }
static bool insert(Vm& vm, Obj* m, JsV key, JsV v) {
    if (Entry* e = lookup(vm, m, key)) { e->v = v; return true; }
    Entry* e = static_cast<Entry*>(jsCell(vm, C_PAIR, sizeof(Entry)));
    if (vm.thrown) return false;
    e->a = 1;
    e->key = isDouble(key) && doubleOf(key) == 0 ? ofInt(0) : key;
    e->v = v;
    uint32_t size = static_cast<uint32_t>(intOf(m->host.v)), count = static_cast<uint32_t>(intOf(m->host.w));
    Entry* head = static_cast<Entry*>(m->host.q);
    if (count >= size) {
        uint32_t more = size ? size * 2 : 8;
        Entry** t = static_cast<Entry**>(kmallocAny(more * sizeof(Entry*)));
        if (!t) { jsThrow(vm, E_RANGE, "out of memory"); return false; }
        memset(t, 0, more * sizeof(Entry*));
        for (Entry* k = head->next; k; k = k->next) { uint32_t h = hashV(vm, k->key) & (more - 1); k->chain = t[h]; t[h] = k; }
        kfree(m->host.p);
        m->host.p = t;
        m->host.v = ofInt(static_cast<int32_t>(more));
        size = more;
        vm.bytes += more * sizeof(Entry*);
    }
    Entry** t = static_cast<Entry**>(m->host.p);
    uint32_t h = hashV(vm, e->key) & (size - 1);
    e->chain = t[h]; t[h] = e;
    e->prev = head->prev;
    head->prev->next = e;
    head->prev = e;
    m->host.w = ofInt(static_cast<int32_t>(count + 1));
    return true;
}
static void unlink(Obj* m, Entry* e) {
    Entry* head = static_cast<Entry*>(m->host.q);
    if (e->next) e->next->prev = e->prev; else head->prev = e->prev;
    e->prev->next = e->next;
    e->b = 1;
    m->host.w = ofInt(intOf(m->host.w) - 1);
}
static bool removeKey(Vm& vm, Obj* m, JsV key) {
    Entry* e = lookup(vm, m, key);
    if (!e) return false;
    Entry** at_ = &static_cast<Entry**>(m->host.p)[hashV(vm, key) & static_cast<uint32_t>(intOf(m->host.v) - 1)];
    while (*at_ != e) at_ = &(*at_)->chain;
    *at_ = e->chain;
    unlink(m, e);
    e->key = e->v = UNDEF;
    return true;
}
void jsWeakDrop(Vm& vm, Obj* m, bool (*dead)(Vm&, JsV)) { // during a collection
    uint32_t size = static_cast<uint32_t>(intOf(m->host.v));
    Entry** t = static_cast<Entry**>(m->host.p);
    for (uint32_t i = 0; i < size; i++) for (Entry** k = &t[i]; *k;) { Entry* e = *k; if (dead(vm, e->key)) { *k = e->chain; unlink(m, e); e->mark = 0; } else k = &e->chain; }
}
static Obj* thisMap(Vm& vm, Args& a, int kinds) { // bits: 1 Map, 2 Set, 4 WeakMap, 8 WeakSet
    if (isObj(a.self)) { int c = objOf(a.self)->a - O_MAP; if (c >= 0 && c < 4 && kinds >> c & 1) return objOf(a.self); }
    typeError(vm, "this is not a Map or Set of the right kind");
    return nullptr;
}
static JsV mapNew(Vm& vm, Args& a) {
    int kind = a.callee->nat.magic; // 0 to 3
    static const Proto P[] = {PR_MAP, PR_SET, PR_WEAKMAP, PR_WEAKSET};
    if (a.target == UNDEF) return typeError(vm, "a class must be called with new");
    Obj* m = jsObject(vm, jsProtoFor(vm, a.target, P[kind]), O_PLAIN);
    if (vm.thrown) return UNDEF;
    initMap(vm, m);
    m->a = static_cast<uint8_t>(O_MAP + kind);
    if (isNullish(a[0])) return of(m);
    JsV f = TRY(jsGet(vm, of(m), kind & 1 ? "add" : "set"));
    bool usual = isClass(f, O_NATIVE);
    Iter i;
    if (!jsIter(vm, a[0], &i)) return UNDEF;
    JsV v;
    while (jsIterNext(vm, &i, &v)) {
        JsV args[2] = {v, UNDEF};
        if (!(kind & 1)) { if (!isObj(v)) { typeError(vm, "an entry must be an object"); jsIterClose(vm, &i); return UNDEF; } args[0] = jsGet(vm, v, ofInt(0)); if (!vm.thrown) args[1] = jsGet(vm, v, ofInt(1)); }
        if (!vm.thrown) { if (usual && kind < 2) insert(vm, m, args[0], args[1]); else jsCall(vm, f, of(m), args, 2); }
        if (vm.thrown) { jsIterClose(vm, &i); return UNDEF; }
    }
    return vm.thrown ? UNDEF : of(m);
}
static JsV mapPut(Vm& vm, Args& a) { // set, add; magic: the kinds
    Obj* m = thisMap(vm, a, a.callee->nat.magic);
    if (!m) return UNDEF;
    if (m->a >= O_WEAKMAP && !isObj(a[0]) && !isSym(a[0])) return typeError(vm, "only objects can be weak keys");
    return insert(vm, m, a[0], m->a == O_MAP || m->a == O_WEAKMAP ? a[1] : UNDEF) ? a.self : UNDEF;
}
static JsV mapGet(Vm& vm, Args& a) { Obj* m = thisMap(vm, a, a.callee->nat.magic); if (!m) return UNDEF; Entry* e = lookup(vm, m, a[0]); return e ? e->v : UNDEF; }
static JsV mapHas(Vm& vm, Args& a) { Obj* m = thisMap(vm, a, a.callee->nat.magic); return m ? ofBool(lookup(vm, m, a[0])) : UNDEF; }
static JsV mapDelete(Vm& vm, Args& a) { Obj* m = thisMap(vm, a, a.callee->nat.magic); return m ? ofBool(removeKey(vm, m, a[0])) : UNDEF; }
static JsV mapClear(Vm& vm, Args& a) {
    Obj* m = thisMap(vm, a, a.callee->nat.magic);
    if (!m) return UNDEF;
    Entry* head = static_cast<Entry*>(m->host.q);
    for (Entry *e = head->next, *next; e; e = next) { next = e->next; e->b = 1; e->prev = head; e->next = nullptr; e->key = e->v = UNDEF; }
    head->next = nullptr; head->prev = head;
    kfree(m->host.p);
    m->host.p = nullptr;
    m->host.v = m->host.w = ofInt(0);
    return UNDEF;
}
static JsV mapSize(Vm& vm, Args& a) { Obj* m = thisMap(vm, a, a.callee->nat.magic); return m ? m->host.w : UNDEF; }
static JsV mapEach(Vm& vm, Args& a) {
    Obj* m = thisMap(vm, a, a.callee->nat.magic);
    if (!m) return UNDEF;
    if (!callable(a[0])) return typeError(vm, "a function was expected");
    JsV it = jsIterator(vm, a.self, m->a == O_MAP ? IT_MAPENTRIES : IT_SETENTRIES);
    for (;;) {
        bool done = false;
        JsV e = jsNextOf(vm, objOf(it), &done);
        if (done || vm.thrown) return UNDEF;
        JsV args[3] = {objOf(e)->elems[1], objOf(e)->elems[0], a.self};
        TRY(jsCall(vm, a[0], a[1], args, 3));
    }
}
static JsV mapList(Vm& vm, Args& a) { int k = a.callee->nat.magic; return thisMap(vm, a, k <= IT_MAPENTRIES ? 1 : 2) ? jsIterator(vm, a.self, k) : UNDEF; }
static JsV setMath(Vm& vm, Args& a) { // 0 union, 1 intersection, 2 difference, 3 symmetricDifference, 4 isSubsetOf, 5 isSupersetOf, 6 isDisjointFrom
    int what = a.callee->nat.magic;
    Obj* m = thisMap(vm, a, 2);
    if (!m) return UNDEF;
    if (!isObj(a[0])) return typeError(vm, "a Set was expected");
    JsV test = TRY(jsGet(vm, a[0], "has"));
    JsV keys = TRY(jsInvoke(vm, a[0], keyOf(jsAtom(vm, "keys"))));
    Obj* r = nullptr;
    if (what < 4) { r = jsObject(vm, vm.protos[PR_SET]); initMap(vm, r); r->a = O_SET; }
    if (what != 5 && what != 0) for (Entry* e = static_cast<Entry*>(m->host.q)->next; e; e = e->next) {
        bool in = jsTrue(jsCall(vm, test, a[0], e->key));
        if (vm.thrown) return UNDEF;
        if (what == 4 && !in) return FALSE_;
        if (what == 6 && in) return FALSE_;
        if (what < 4 && in == (what == 1)) insert(vm, r, e->key, UNDEF);
    }
    if (what == 0) for (Entry* e = static_cast<Entry*>(m->host.q)->next; e; e = e->next) insert(vm, r, e->key, UNDEF);
    if (what == 0 || what == 3 || what == 5) {
        Iter i = {keys, jsGet(vm, keys, of(vm.at.next_))};
        JsV v;
        while (!vm.thrown && jsIterNext(vm, &i, &v)) { bool in = lookup(vm, m, v); if (what == 5 && !in) { jsIterClose(vm, &i); return FALSE_; } if (what == 0 || (what == 3 && !in)) insert(vm, r, v, UNDEF); }
    }
    return vm.thrown ? UNDEF : r ? of(r) : TRUE_;
}
static JsV groupBy(Vm& vm, Args& a, bool map) {
    Iter i;
    if (!callable(a[1])) return typeError(vm, "a function was expected");
    if (!jsIter(vm, a[0], &i)) return UNDEF;
    Obj* r = jsObject(vm, map ? vm.protos[PR_MAP] : nullptr);
    if (map) { initMap(vm, r); r->a = O_MAP; }
    JsV v;
    int32_t n = 0;
    while (jsIterNext(vm, &i, &v)) {
        JsV args[2] = {v, ofInt(n++)};
        JsV k = jsCall(vm, a[1], UNDEF, args, 2);
        if (!vm.thrown && !map) k = jsKey(vm, k);
        if (vm.thrown) { jsIterClose(vm, &i); return UNDEF; }
        JsV l = UNDEF;
        if (map) { if (Entry* e = lookup(vm, r, k)) l = e->v; } else l = jsGetFrom(vm, r, k, of(r));
        if (l == UNDEF) { l = of(jsArray(vm)); if (map) insert(vm, r, k, l); else jsDefine(vm, r, k, l); }
        jsPush(vm, objOf(l), v);
    }
    return vm.thrown ? UNDEF : of(r);
}

// ---------------------------------------------------------------------------
// Proxy and Reflect. slot: 0 target, 1 handler (null once revoked)
// ---------------------------------------------------------------------------
static bool trap(Vm& vm, Obj* p, const char* name, JsV* f) { // false: none (or thrown)
    *f = UNDEF;
    if (p->slot.s[1] == NUL) { typeError(vm, "the proxy was revoked"); return false; }
    if (jsLowStack()) { jsThrow(vm, E_RANGE, "too much recursion"); return false; }
    *f = jsGet(vm, p->slot.s[1], name);
    return !vm.thrown && !isNullish(*f);
}
static JsV named(Vm& vm, JsV key) { return isInt(key) ? of(jsString(vm, key)) : key; }
static JsV callTrap(Vm& vm, Obj* p, JsV f, JsV b = HOLE, JsV c = HOLE, JsV d = HOLE) { JsV args[4] = {p->slot.s[0], b, c, d}; return jsCall(vm, f, p->slot.s[1], args, b == HOLE ? 1 : c == HOLE ? 2 : d == HOLE ? 3 : 4); }
static bool proxyOwn(Vm& vm, Obj* p, JsV key, Desc* d) {
    JsV f;
    if (!trap(vm, p, "getOwnPropertyDescriptor", &f)) { if (vm.thrown) { d->fl = 0xFFFFFFFF; return true; } if (!jsOwn(vm, objOf(p->slot.s[0]), key, d)) d->fl = 0xFFFFFFFF; return true; }
    JsV r = callTrap(vm, p, f, named(vm, key));
    if (vm.thrown || r == UNDEF || !readDesc(vm, r, d)) { d->fl = 0xFFFFFFFF; return true; }
    if (d->has & (P_HASGET | P_HASSET)) d->fl |= P_ACCESSOR;
    d->has |= P_HASVALUE | P_ALL;
    return true;
}
static bool proxyPut(Vm&, Obj*, JsV, JsV, bool*) { return false; }
extern const Exotic JS_PROXY;
const Exotic JS_PROXY = {proxyOwn, proxyPut, nullptr, nullptr, nullptr, nullptr};
JsV jsProxyGet(Vm& vm, Obj* p, JsV key, JsV receiver) { JsV f; if (trap(vm, p, "get", &f)) return callTrap(vm, p, f, named(vm, key), receiver); return vm.thrown ? UNDEF : jsGetFrom(vm, objOf(p->slot.s[0]), key, receiver); }
bool jsProxyPut(Vm& vm, Obj* p, JsV key, JsV v, JsV receiver) { JsV f; if (trap(vm, p, "set", &f)) return jsTrue(callTrap(vm, p, f, named(vm, key), v, receiver)) && !vm.thrown; return !vm.thrown && jsPutIn(vm, objOf(p->slot.s[0]), key, v, receiver); }
bool jsProxyHas(Vm& vm, Obj* p, JsV key) { JsV f; if (trap(vm, p, "has", &f)) return jsTrue(callTrap(vm, p, f, named(vm, key))) && !vm.thrown; return !vm.thrown && jsHas(vm, objOf(p->slot.s[0]), key); }
bool jsProxyDelete(Vm& vm, Obj* p, JsV key) { JsV f; if (trap(vm, p, "deleteProperty", &f)) return jsTrue(callTrap(vm, p, f, named(vm, key))) && !vm.thrown; return !vm.thrown && jsDelete(vm, objOf(p->slot.s[0]), key); }
Obj* jsProxyProto(Vm& vm, Obj* p) { JsV f; if (trap(vm, p, "getPrototypeOf", &f)) { JsV r = callTrap(vm, p, f); return isObj(r) ? objOf(r) : nullptr; } return vm.thrown ? nullptr : jsProtoOf(vm, objOf(p->slot.s[0])); }
bool jsProxySetProto(Vm& vm, Obj* p, Obj* proto) { JsV f; if (trap(vm, p, "setPrototypeOf", &f)) return jsTrue(callTrap(vm, p, f, proto ? of(proto) : NUL)); return !vm.thrown && jsSetProto(vm, objOf(p->slot.s[0]), proto); }
bool jsProxyExtensible(Vm& vm, Obj* p, bool prevent) { JsV f; if (trap(vm, p, prevent ? "preventExtensions" : "isExtensible", &f)) return jsTrue(callTrap(vm, p, f)); return !vm.thrown && (prevent ? jsPreventExtensions(vm, objOf(p->slot.s[0])) : jsExtensible(vm, objOf(p->slot.s[0]))); }
void jsProxyKeys(Vm& vm, Obj* p, Buffer& out, bool strings, bool symbols) {
    JsV f;
    if (!trap(vm, p, "ownKeys", &f)) { if (!vm.thrown) jsKeys(vm, objOf(p->slot.s[0]), out, strings, symbols); return; }
    JsV r = callTrap(vm, p, f);
    if (vm.thrown) return;
    if (!isObj(r)) { typeError(vm, "ownKeys must give a list"); return; }
    uint32_t n = jsLength(vm, r);
    for (uint32_t i = 0; i < n && !vm.thrown; i++) { JsV k = at(vm, objOf(r), i); if (!isStr(k) && !isSym(k)) { typeError(vm, "ownKeys gave something that is no key"); return; } if (isSym(k) ? symbols : strings) { k = jsKey(vm, k); out.append(&k, 8); } }
}
bool jsProxyDefine(Vm& vm, Obj* p, JsV key, const Desc& d) {
    JsV f;
    if (!trap(vm, p, "defineProperty", &f)) return !vm.thrown && jsDefineDesc(vm, objOf(p->slot.s[0]), key, d);
    Obj* o = jsObject(vm);
    if (d.has & P_HASVALUE) jsDefine(vm, o, of(vm.at.value_), d.v);
    if (d.has & P_HASGET) jsDefine(vm, o, of(vm.at.get_), d.get);
    if (d.has & P_HASSET) jsDefine(vm, o, of(vm.at.set_), d.set);
    if (d.has & P_WRITE) jsDefine(vm, o, of(vm.at.writable_), ofBool(d.fl & P_WRITE));
    if (d.has & P_ENUM) jsDefine(vm, o, of(vm.at.enumerable_), ofBool(d.fl & P_ENUM));
    if (d.has & P_CONFIG) jsDefine(vm, o, of(vm.at.configurable_), ofBool(d.fl & P_CONFIG));
    return jsTrue(callTrap(vm, p, f, named(vm, key), of(o))) && !vm.thrown;
}
JsV jsProxyCall(Vm& vm, Obj* p, JsV self, JsV* args, int n, JsV target) {
    JsV f;
    bool make = target != UNDEF;
    if (!trap(vm, p, make ? "construct" : "apply", &f)) return vm.thrown ? UNDEF : make ? jsNew(vm, p->slot.s[0], args, n, target == of(p) ? p->slot.s[0] : target) : jsCall(vm, p->slot.s[0], self, args, n);
    Obj* l = jsArray(vm, static_cast<uint32_t>(n));
    for (int i = 0; i < n; i++) jsPush(vm, l, args[i]);
    if (!make) return callTrap(vm, p, f, self, of(l));
    JsV r = callTrap(vm, p, f, of(l), target);
    return vm.thrown || isObj(r) ? r : typeError(vm, "construct must give an object");
}
static JsV proxyNew(Vm& vm, Args& a) {
    if (a.callee->nat.magic == 0 && a.target == UNDEF) return typeError(vm, "a class must be called with new");
    if (!isObj(a[0]) || !isObj(a[1])) return typeError(vm, "a proxy needs two objects");
    Obj* p = jsObject(vm, nullptr, O_PROXY);
    p->ex = &JS_PROXY;
    p->b = static_cast<uint8_t>(objOf(a[0])->b & (OF_CALL | OF_NEW));
    p->slot.s[0] = a[0]; p->slot.s[1] = a[1]; p->slot.s[2] = p->slot.s[3] = UNDEF;
    if (a.callee->nat.magic == 0) return of(p);
    Obj* r = jsObject(vm);
    jsDefine(vm, r, of(vm.at.proxy_), of(p));
    jsDefine(vm, r, of(vm.at.revoke_), of(jsFunction(vm, FN { (void)vm; objOf(a.callee->nat.data)->slot.s[1] = NUL; return UNDEF; }, "", 0, 0, of(p))));
    return of(r);
}
#define TARGET if (!isObj(a[0])) return typeError(vm, "Reflect needs an object"); Obj* o = objOf(a[0])
static const Item REFLECT[] = {
    {"apply", 3, FN { JsV args[2] = {a[1], a[2]}; Args b = {a[0], args, 2, UNDEF, a.callee}; if (isNullish(a[2])) return typeError(vm, "apply needs a list of arguments"); return FUNCTION[1].f(vm, b); }},
    {"construct", 2, FN { uint32_t n = TRY(jsLength(vm, a[1])); Obj* l = jsArray(vm); Keep keep(l); for (uint32_t i = 0; i < n && isObj(a[1]); i++) { JsV v = TRY(at(vm, objOf(a[1]), i)); jsPush(vm, l, v); } if (a.n > 2 && (!isObj(a[2]) || !(objOf(a[2])->b & OF_NEW))) return typeError(vm, "new.target must be a class"); return jsNew(vm, a[0], l->elems, static_cast<int>(l->elemN), a[2]); }},
    {"defineProperty", 3, FN { TARGET; JsV k = TRY(jsKey(vm, a[1])); Desc d; if (!readDesc(vm, a[2], &d)) return UNDEF; return ofBool(jsDefineDesc(vm, o, k, d)); }},
    {"deleteProperty", 2, FN { TARGET; JsV k = TRY(jsKey(vm, a[1])); return ofBool(jsDelete(vm, o, k)); }},
    {"get", 2, FN { TARGET; JsV k = TRY(jsKey(vm, a[1])); return jsGetFrom(vm, o, k, a.n > 2 ? a[2] : a[0]); }},
    {"set", 3, FN { TARGET; JsV k = TRY(jsKey(vm, a[1])); return ofBool(jsPutIn(vm, o, k, a[2], a.n > 3 ? a[3] : a[0])); }},
    {"has", 2, FN { TARGET; JsV k = TRY(jsKey(vm, a[1])); return ofBool(jsHas(vm, o, k)); }},
    {"getOwnPropertyDescriptor", 2, FN { TARGET; JsV k = TRY(jsKey(vm, a[1])); Desc d; return jsOwn(vm, o, k, &d) ? describe(vm, d) : UNDEF; }},
    {"getPrototypeOf", 1, FN { TARGET; o = jsProtoOf(vm, o); return o ? of(o) : NUL; }},
    {"setPrototypeOf", 2, FN { TARGET; return ofBool(jsSetProto(vm, o, isObj(a[1]) ? objOf(a[1]) : nullptr)); }},
    {"isExtensible", 1, FN { TARGET; return ofBool(jsExtensible(vm, o)); }},
    {"preventExtensions", 1, FN { TARGET; return ofBool(jsPreventExtensions(vm, o)); }},
    {"ownKeys", 1, FN { TARGET; Obj* r = jsArray(vm); Keys b(vm); jsKeys(vm, o, b, true, true); for (size_t i = 0; i < b.len; i += 8) { JsV k; memcpy(&k, b.data + i, 8); jsPush(vm, r, named(vm, k)); } b.release(); return of(r); }},
};

// ---------------------------------------------------------------------------
// JSON
// ---------------------------------------------------------------------------
struct Reader {
    Vm& vm; const Str* s; uint32_t at;
    uint16_t now() const { return at < s->n ? s->at(at) : 0; }
    void blanks() { while (at < s->n && (now() == ' ' || now() == '\n' || now() == '\r' || now() == '\t')) at++; }
    JsV bad() { if (vm.thrown) return UNDEF; if (at >= s->n) return jsThrow(vm, E_SYNTAX, "JSON ends too early"); return jsThrow(vm, E_SYNTAX, "unexpected character in JSON at position %u", at); }
    Str* string() {
        uint32_t from = ++at;
        while (at < s->n && now() != '"' && now() != '\\' && now() >= 32) at++;
        if (at < s->n && now() == '"') { Str* r = jsSlice(vm, const_cast<Str*>(s), from, at); at++; return r; }
        Buffer b;
        b.limit = MOST_STRING * 2;
        for (uint32_t i = from; i < at; i++) { uint16_t c = s->at(i); b.append(&c, 2); }
        for (;;) {
            if (at >= s->n || now() < 32) { b.release(); bad(); return nullptr; }
            uint16_t c = s->at(at++);
            if (c == '"') break;
            if (c == '\\') {
                c = now(); at++;
                switch (c) {
                    case 'n': c = '\n'; break; case 't': c = '\t'; break; case 'r': c = '\r'; break; case 'b': c = '\b'; break; case 'f': c = '\f'; break;
                    case '"': case '\\': case '/': break;
                    case 'u': { uint32_t v = 0; for (int i = 0; i < 4; i++) { uint16_t h = now(); int d = h >= '0' && h <= '9' ? h - '0' : (h | 32) >= 'a' && (h | 32) <= 'f' ? (h | 32) - 'a' + 10 : -1; if (d < 0) { b.release(); bad(); return nullptr; } v = v * 16 + static_cast<uint32_t>(d); at++; } c = static_cast<uint16_t>(v); break; }
                    default: at--; b.release(); bad(); return nullptr;
                }
            }
            b.append(&c, 2);
        }
        Str* r = jsWide(vm, reinterpret_cast<uint16_t*>(b.data), b.len / 2);
        b.release();
        return r;
    }
    bool word(const char* w) { uint32_t n = 0; for (; w[n]; n++) if (at + n >= s->n || s->at(at + n) != static_cast<uint8_t>(w[n])) return false; at += n; return true; }
    JsV value() {
        if (jsLowStack()) return jsThrow(vm, E_RANGE, "JSON is nested too deeply");
        blanks();
        uint16_t c = now();
        if (c == '"') { Str* r = string(); return r ? of(r) : UNDEF; }
        if (c == '{') {
            Obj* o = jsObject(vm);
            at++;
            blanks();
            if (now() == '}') { at++; return of(o); }
            for (;;) {
                blanks();
                if (now() != '"') return bad();
                Str* k = string();
                if (!k) return UNDEF;
                blanks();
                if (now() != ':') return bad();
                at++;
                JsV v = value();
                if (vm.thrown) return UNDEF;
                jsDefine(vm, o, keyOf(jsAtom(vm, k)), v);
                blanks();
                if (now() == '}') { at++; return of(o); }
                if (now() != ',') return bad();
                at++;
            }
        }
        if (c == '[') {
            Obj* o = jsArray(vm);
            at++;
            blanks();
            if (now() == ']') { at++; return of(o); }
            for (;;) {
                JsV v = value();
                if (vm.thrown || !jsPush(vm, o, v)) return UNDEF;
                blanks();
                if (now() == ']') { at++; return of(o); }
                if (now() != ',') return bad();
                at++;
            }
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            char t[400];
            size_t n = 0;
            uint32_t from = at;
            if (c == '-') t[n++] = static_cast<char>(s->at(at++));
            if (!(now() >= '0' && now() <= '9') || (now() == '0' && at + 1 < s->n && s->at(at + 1) >= '0' && s->at(at + 1) <= '9')) return bad();
            while (at < s->n && n < sizeof(t) - 1) { uint16_t k = now(); if (!((k >= '0' && k <= '9') || k == '.' || k == 'e' || k == 'E' || ((k == '+' || k == '-') && (s->at(at - 1) | 32) == 'e'))) break; t[n++] = static_cast<char>(k); at++; }
            size_t used, skip = t[0] == '-';
            double d = jsReadNumber(t + skip, n - skip, &used);
            if (used != n - skip || t[n - 1] == '.') { at = from; return bad(); }
            return ofDouble(skip ? -d : d);
        }
        if (word("true")) return TRUE_;
        if (word("false")) return FALSE_;
        if (word("null")) return NUL;
        return bad();
    }
};
static JsV revive(Vm& vm, Obj* holder, JsV key, JsV f) {
    if (jsLowStack()) return jsThrow(vm, E_RANGE, "too much recursion");
    JsV v = TRY(jsGetFrom(vm, holder, key, of(holder)));
    if (isObj(v)) {
        Keys b(vm);
        jsKeys(vm, objOf(v), b, true, false);
        for (size_t i = 0; i < b.len && !vm.thrown; i += 8) {
            JsV k; memcpy(&k, b.data + i, 8);
            Desc d;
            if (!jsOwn(vm, objOf(v), k, &d) || !(d.fl & P_ENUM)) continue;
            JsV x = revive(vm, objOf(v), k, f);
            if (vm.thrown) break;
            if (x == UNDEF) jsDelete(vm, objOf(v), k); else jsDefine(vm, objOf(v), k, x);
        }
        b.release();
        if (vm.thrown) return UNDEF;
    }
    JsV args[2] = {named(vm, key), v};
    return jsCall(vm, f, of(holder), args, 2);
}
struct Writer {
    Vm& vm; Buffer out; JsV replace; Obj* only; Buffer gap; Buffer indent; Obj* stack; // out: UTF-16
    void put(uint16_t c) { out.append(&c, 2); }
    void puts(const char* t) { while (*t) put(static_cast<uint8_t>(*t++)); }
    void quote(const Str* s) {
        s = jsFlat(vm, s);
        put('"');
        for (uint32_t i = 0; i < s->n; i++) {
            uint16_t c = s->at(i);
            bool alone = c >= 0xD800 && c < 0xE000 && !(c < 0xDC00 && i + 1 < s->n && s->at(i + 1) >= 0xDC00 && s->at(i + 1) < 0xE000) && !(c >= 0xDC00 && i && s->at(i - 1) >= 0xD800 && s->at(i - 1) < 0xDC00);
            if (c == '"' || c == '\\') { put('\\'); put(c); }
            else if (c == '\n') puts("\\n"); else if (c == '\r') puts("\\r"); else if (c == '\t') puts("\\t"); else if (c == '\b') puts("\\b"); else if (c == '\f') puts("\\f");
            else if (c < 32 || alone) { puts("\\u"); for (int k = 12; k >= 0; k -= 4) put(static_cast<uint8_t>("0123456789abcdef"[c >> k & 15])); }
            else put(c);
        }
        put('"');
    }
    void line() { if (gap.len) { put('\n'); out.append(indent.text(), indent.len); } }
    bool write(Obj* holder, JsV key, JsV v) { // false: nothing to write
        if (jsLowStack()) { jsThrow(vm, E_RANGE, "too much recursion"); return false; }
        if (isObj(v) || isBig(v)) { JsV f = jsGet(vm, v, of(vm.at.toJSON_)); if (vm.thrown) return false; if (callable(f)) { v = jsCall(vm, f, v, named(vm, key)); if (vm.thrown) return false; } }
        if (replace != UNDEF) { JsV args[2] = {named(vm, key), v}; v = jsCall(vm, replace, holder ? of(holder) : UNDEF, args, 2); if (vm.thrown) return false; }
        if (isObj(v)) { uint8_t c = objOf(v)->a; if (c == O_NUMBER) v = ofDouble(jsNumber(vm, v)); else if (c == O_STRING) v = of(jsString(vm, v)); else if (c == O_BOOLEAN || c == O_BIGINT) v = objOf(v)->slot.s[0]; if (vm.thrown) return false; }
        if (v == NUL) { puts("null"); return true; }
        if (isBool(v)) { puts(v == TRUE_ ? "true" : "false"); return true; }
        if (isStr(v)) { quote(strOf(v)); return true; }
        if (isNumber(v)) { double d = numOf(v); if (d != d || d - d != 0) { puts("null"); return true; } const Str* s = jsString(vm, v); for (uint32_t i = 0; i < s->n; i++) put(s->at(i)); return true; }
        if (isBig(v)) { typeError(vm, "a BigInt cannot be written as JSON"); return false; }
        if (!isObj(v) || callable(v)) return false;
        Obj* o = objOf(v);
        for (uint32_t i = 0; i < stack->elemN; i++) if (stack->elems[i] == v) { typeError(vm, "the object contains itself and cannot be written as JSON"); return false; }
        jsPush(vm, stack, v);
        size_t was = indent.len;
        if (gap.len) indent.append(gap.text(), gap.len);
        JsV real = v;
        while (isClass(real, O_PROXY)) real = objOf(real)->slot.s[0];
        bool first = true;
        if (isClass(real, O_ARRAY)) {
            put('[');
            uint32_t n = jsLength(vm, v);
            for (uint32_t i = 0; i < n && !vm.thrown; i++) { if (i) put(','); line(); JsV x = ::at(vm, o, i); if (vm.thrown) break; if (!write(o, number(i), x) && !vm.thrown) puts("null"); }
            first = !n;
        } else {
            put('{');
            Keys b(vm);
            if (only) b.append(only->elems, only->elemN * 8u); else jsKeys(vm, o, b, true, false);
            for (size_t i = 0; i < b.len && !vm.thrown; i += 8) {
                JsV k; memcpy(&k, b.data + i, 8);
                Desc d;
                if (!only && (!jsOwn(vm, o, k, &d) || !(d.fl & P_ENUM))) continue;
                JsV x = jsGetFrom(vm, o, k, v);
                if (vm.thrown) break;
                size_t mark = out.len;
                if (!first) put(',');
                line();
                quote(jsString(vm, k));
                put(':');
                if (gap.len) put(' ');
                if (write(o, k, x)) first = false; else out.len = mark;
            }
            b.release();
        }
        indent.len = was;
        if (!first) line();
        put(isClass(real, O_ARRAY) ? ']' : '}');
        stack->elemN--; stack->arr.len--;
        if (out.len >= out.limit - 16 && !vm.thrown) jsThrow(vm, E_RANGE, "the JSON text is too long");
        return !vm.thrown;
    }
};
JsV jsJsonParse(Vm& vm, Str* s) { Reader r = {vm, jsFlat(vm, s), 0}; JsV v = r.value(); if (vm.thrown) return UNDEF; r.blanks(); return r.at < r.s->n ? r.bad() : v; }
static const Item JSON[] = {
    {"parse", 2, FN {
        Str* s = TRY(jsString(vm, a[0]));
        JsV v = TRY(jsJsonParse(vm, s));
        if (!callable(a[1])) return v;
        Obj* h = jsObject(vm);
        jsDefine(vm, h, of(vm.at.empty), v);
        return revive(vm, h, of(vm.at.empty), a[1]);
    }},
    {"stringify", 3, FN {
        Writer w = {vm, {}, callable(a[1]) ? a[1] : UNDEF, nullptr, {}, {}, jsArray(vm)};
        w.out.limit = MOST_STRING;
        Obj* only = nullptr;
        if (isClass(a[1], O_ARRAY)) { only = jsArray(vm); for (uint32_t i = 0; i < objOf(a[1])->arr.len; i++) { JsV k = at(vm, objOf(a[1]), i); if (isStr(k) || isNumber(k)) jsPush(vm, only, jsKey(vm, k)); } }
        w.only = only;
        if (isNumber(a[2]) || isClass(a[2], O_NUMBER)) { double n = jsInteger(vm, a[2]); for (int i = 0; i < n && i < 10; i++) { uint16_t c = ' '; w.gap.append(&c, 2); } }
        else if (isStr(a[2])) { const Str* s = jsFlat(vm, strOf(a[2])); for (uint32_t i = 0; i < s->n && i < 10; i++) { uint16_t c = s->at(i); w.gap.append(&c, 2); } }
        bool any = w.write(nullptr, of(vm.at.empty), a[0]);
        JsV r = any && !vm.thrown ? of(jsWide(vm, reinterpret_cast<uint16_t*>(w.out.data), w.out.len / 2)) : UNDEF;
        w.out.release(); w.gap.release(); w.indent.release();
        return r;
    }},
};

// ---------------------------------------------------------------------------
// Global functions
// ---------------------------------------------------------------------------
static JsV encode(Vm& vm, Args& a) { // encodeURIComponent 0, encodeURI 1, escape 2
    Str* s = TRY(jsString(vm, a[0]));
    jsFlat(vm, s);
    int what = a.callee->nat.magic;
    const char* keep = what == 0 ? "-_.!~*'()" : what == 1 ? "-_.!~*'();/?:@&=+$,#" : "@*_+-./";
    Buffer b;
    b.limit = MOST_STRING;
    static const char HEX[] = "0123456789ABCDEF";
    for (uint32_t i = 0; i < s->n; i++) {
        uint32_t c = s->at(i);
        bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
        for (const char* k = keep; *k && !plain; k++) plain = c == static_cast<uint8_t>(*k);
        if (plain) { char t = static_cast<char>(c); b.append(&t, 1); continue; }
        if (what == 2) { char t[7] = "%u"; int n = 2; if (c < 256) n = 1; for (int k = c < 256 ? 4 : 12; k >= 0; k -= 4) t[n++] = HEX[c >> k & 15]; b.append(t, static_cast<size_t>(n)); continue; }
        if (c >= 0xD800 && c < 0xE000) { if (c >= 0xDC00 || i + 1 >= s->n || s->at(i + 1) < 0xDC00 || s->at(i + 1) >= 0xE000) { b.release(); return jsThrow(vm, E_URI, "the text cannot be encoded"); } c = 0x10000 + ((c - 0xD800) << 10) + (s->at(++i) - 0xDC00); }
        uint8_t u[4];
        int n = 0;
        if (c < 0x80) u[n++] = static_cast<uint8_t>(c); else if (c < 0x800) { u[n++] = static_cast<uint8_t>(0xC0 | c >> 6); u[n++] = static_cast<uint8_t>(0x80 | (c & 63)); }
        else if (c < 0x10000) { u[n++] = static_cast<uint8_t>(0xE0 | c >> 12); u[n++] = static_cast<uint8_t>(0x80 | (c >> 6 & 63)); u[n++] = static_cast<uint8_t>(0x80 | (c & 63)); }
        else { u[n++] = static_cast<uint8_t>(0xF0 | c >> 18); u[n++] = static_cast<uint8_t>(0x80 | (c >> 12 & 63)); u[n++] = static_cast<uint8_t>(0x80 | (c >> 6 & 63)); u[n++] = static_cast<uint8_t>(0x80 | (c & 63)); }
        for (int k = 0; k < n; k++) { char t[3] = {'%', HEX[u[k] >> 4], HEX[u[k] & 15]}; b.append(t, 3); }
    }
    JsV r = of(jsNarrow(vm, b.text(), b.len));
    b.release();
    return r;
}
static int hexAt(const Str* s, uint32_t i, int n) { int v = 0; for (int k = 0; k < n; k++) { if (i + static_cast<uint32_t>(k) >= s->n) return -1; uint16_t c = s->at(i + static_cast<uint32_t>(k)); int d = c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1; if (d < 0) return -1; v = v * 16 + d; } return v; }
static JsV decode(Vm& vm, Args& a) { // decodeURIComponent 0, decodeURI 1, unescape 2
    Str* s = TRY(jsString(vm, a[0]));
    jsFlat(vm, s);
    int what = a.callee->nat.magic;
    Buffer b;
    b.limit = MOST_STRING * 2;
    for (uint32_t i = 0; i < s->n; i++) {
        uint16_t c = s->at(i);
        if (c != '%') { b.append(&c, 2); continue; }
        if (what == 2) { int v = i + 1 < s->n && s->at(i + 1) == 'u' ? hexAt(s, i + 2, 4) : -1; if (v >= 0) i += 5; else { v = hexAt(s, i + 1, 2); if (v >= 0) i += 2; else v = '%'; } c = static_cast<uint16_t>(v); b.append(&c, 2); continue; }
        int v = hexAt(s, i + 1, 2), more = v < 0x80 ? 0 : v >= 0xC2 && v < 0xE0 ? 1 : v >= 0xE0 && v < 0xF0 ? 2 : v >= 0xF0 && v < 0xF5 ? 3 : -1;
        if (v < 0 || more < 0) { b.release(); return jsThrow(vm, E_URI, "the text is not encoded correctly"); }
        uint32_t from = i, u = more ? static_cast<uint32_t>(v & (0x3F >> more)) : static_cast<uint32_t>(v);
        i += 2;
        for (int k = 0; k < more; k++) { int w = i + 1 < s->n && s->at(i + 1) == '%' ? hexAt(s, i + 2, 2) : -1; if (w < 0x80 || w >= 0xC0) { b.release(); return jsThrow(vm, E_URI, "the text is not encoded correctly"); } u = u << 6 | static_cast<uint32_t>(w & 63); i += 3; }
        bool left = false;
        if (what == 1 && u < 128) for (const char* k = ";/?:@&=+$,#"; *k; k++) left |= u == static_cast<uint8_t>(*k);
        if (left) { for (uint32_t k = from; k <= i; k++) { c = s->at(k); b.append(&c, 2); } continue; }
        if (u > 0xFFFF) { u -= 0x10000; c = static_cast<uint16_t>(0xD800 + (u >> 10)); b.append(&c, 2); u = 0xDC00 + (u & 0x3FF); }
        c = static_cast<uint16_t>(u);
        b.append(&c, 2);
    }
    JsV r = of(jsWide(vm, reinterpret_cast<uint16_t*>(b.data), b.len / 2));
    b.release();
    return r;
}

void jsLibrary(Vm& vm) {
    Obj* g = vm.global;
    jsDefine(vm, g, keyOf(jsAtom(vm, "globalThis")), of(g), P_METHOD);
    jsDefine(vm, g, of(vm.at.undefined_), UNDEF, 0);
    // Object, Function
    Obj* c = jsClass(vm, "Object", FN { if (a.target != UNDEF && a.target != of(a.callee)) return of(jsObject(vm, jsProtoFor(vm, a.target, PR_OBJECT))); if (isNullish(a[0])) return of(jsObject(vm)); return of(jsToObject(vm, a[0])); }, 1, PR_OBJECT);
    define(vm, c, OBJECT);
    Obj* p = vm.protos[PR_OBJECT];
    define(vm, p, OBJECT_PROTO);
    jsGetter(vm, p, "__proto__", FN { Obj* o = jsToObject(vm, a.self); if (!o) return UNDEF; o = jsProtoOf(vm, o); return o ? of(o) : NUL; },
        FN { if (isObj(a.self) && (isObj(a[0]) || a[0] == NUL)) { if (!jsSetProto(vm, objOf(a.self), isObj(a[0]) ? objOf(a[0]) : nullptr) && !vm.thrown) typeError(vm, "the prototype cannot be changed"); } return UNDEF; });
    p = vm.protos[PR_FUNCTION];
    p->a = O_NATIVE; p->b = OF_CALL;
    p->nat.call = FN { return UNDEF; };
    p->nat.data = UNDEF;
    jsDefine(vm, p, of(vm.at.length_), ofInt(0), P_CONFIG);
    jsDefine(vm, p, of(vm.at.name_), of(vm.at.empty), P_CONFIG);
    jsClass(vm, "Function", functionNew, 1, PR_FUNCTION);
    define(vm, p, FUNCTION);
    jsDefine(vm, p, of(vm.sym.hasInstance_), of(jsFunction(vm, FN { if (!callable(a.self) || !isObj(a[0])) return FALSE_; JsV f = a.self; while (isClass(f, O_BOUND)) f = objOf(f)->bound.f; JsV q = jsGet(vm, f, of(vm.at.prototype_)); for (Obj* o = isObj(q) ? jsProtoOf(vm, objOf(a[0])) : nullptr; o; o = jsProtoOf(vm, o)) if (o == objOf(q)) return TRUE_; return FALSE_; }, "[Symbol.hasInstance]", 1, 0x1157)), 0);
    static const Proto KINDS[] = {PR_ASYNCFUNCTION, PR_GENFUNCTION};
    for (int i = 0; i < 2; i++) {
        Obj* q = vm.protos[KINDS[i]];
        q->proto = p;
        Obj* f = jsFunction(vm, functionNew, i ? "GeneratorFunction" : "AsyncFunction", 1, i + 1);
        f->b |= OF_NEW;
        jsDefine(vm, f, of(vm.at.prototype_), of(q), 0);
        jsDefine(vm, q, of(vm.at.constructor_), of(f), P_CONFIG);
        jsTag(vm, q, i ? "GeneratorFunction" : "AsyncFunction");
    }
    // Errors
    static const struct { const char* name; Proto p; } E[] = {{"Error", PR_ERROR}, {"TypeError", PR_TYPEERROR}, {"RangeError", PR_RANGEERROR}, {"SyntaxError", PR_SYNTAXERROR}, {"ReferenceError", PR_REFERENCEERROR}, {"URIError", PR_URIERROR}, {"EvalError", PR_EVALERROR}, {"AggregateError", PR_AGGREGATE}};
    Obj* base = nullptr;
    for (auto& e : E) {
        Obj* f = jsClass(vm, e.name, errorNew, 1, e.p);
        f->nat.magic = e.p;
        jsDefine(vm, vm.protos[e.p], of(vm.at.name_), of(jsAtom(vm, e.name)), P_METHOD);
        jsDefine(vm, vm.protos[e.p], of(vm.at.message_), of(vm.at.empty), P_METHOD);
        if (base) { f->proto = base; vm.protos[e.p]->proto = vm.protos[PR_ERROR]; } else base = f;
    }
    jsMethod(vm, vm.protos[PR_ERROR], "toString", FN {
        if (!isObj(a.self)) return typeError(vm, "this is not an object");
        JsV n = TRY(jsGet(vm, a.self, of(vm.at.name_)));
        JsV m = TRY(jsGet(vm, a.self, of(vm.at.message_)));
        Str* s = n == UNDEF ? jsNarrow(vm, "Error", 5) : jsString(vm, n);
        Str* t = vm.thrown || m == UNDEF ? vm.at.empty : jsString(vm, m);
        return vm.thrown ? UNDEF : of(!s->n ? t : !t->n ? s : jsConcat(vm, jsConcat(vm, s, jsNarrow(vm, ": ", 2)), t));
    }, 0);
    jsMethod(vm, base, "captureStackTrace", FN { if (isObj(a[0])) jsNewTrace(vm, objOf(a[0])); return UNDEF; }, 2);
    jsDefine(vm, base, keyOf(jsAtom(vm, "stackTraceLimit")), ofInt(10));
    // Iterators
    p = vm.protos[PR_ITERATOR];
    jsMethod(vm, p, "@@iterator", FN { (void)vm; return a.self; }, 0);
    jsMethod(vm, vm.protos[PR_ASYNCITERATOR], "@@asyncIterator", FN { (void)vm; return a.self; }, 0);
    vm.protos[PR_ITER]->proto = p;
    jsMethod(vm, vm.protos[PR_ITER], "next", jsIterNative, 0);
    jsTag(vm, vm.protos[PR_ITER], "Iterator");
    c = jsClass(vm, "Iterator", FN { if (a.target == UNDEF || a.target == of(a.callee)) return typeError(vm, "Iterator can only be extended"); return of(jsObject(vm, jsProtoFor(vm, a.target, PR_ITERATOR))); }, 0, PR_ITERATOR);
    jsMethod(vm, c, "from", FN { Iter i; if (!jsIter(vm, a[0], &i)) { if (!isObj(a[0])) return UNDEF; jsTake(vm); return helper(vm, a[0], IT_WRAP, UNDEF); } return helper(vm, i.it, IT_WRAP, UNDEF); }, 1);
    static const struct { const char* name; int kind; } H[] = {{"map", IT_MAP}, {"filter", IT_FILTER}, {"take", IT_TAKE}, {"drop", IT_DROP}, {"flatMap", IT_FLATMAP}};
    for (auto& h : H) jsMethod(vm, p, h.name, FN { return helper(vm, a.self, a.callee->nat.magic, a[0]); }, 1, h.kind);
    static const char* const CONSUME[] = {"forEach", "toArray", "reduce", "some", "every", "find"};
    for (int i = 0; i < 6; i++) jsMethod(vm, p, CONSUME[i], consume, i == 1 ? 0 : 1, i);
    // Array
    c = jsClass(vm, "Array", arrayNew, 1, PR_ARRAY);
    define(vm, c, ARRAY);
    p = vm.protos[PR_ARRAY];
    define(vm, p, ARRAY_PROTO);
    jsDefine(vm, p, of(vm.sym.iterator_), jsGet(vm, of(p), "values"), P_METHOD);
    // Symbol
    c = jsClass(vm, "Symbol", FN { if (a.target != UNDEF) return typeError(vm, "Symbol is not a class"); Str* s = nullptr; if (a[0] != UNDEF) { s = jsString(vm, a[0]); if (vm.thrown) return UNDEF; } return of(jsSymbol(vm, s)); }, 0, PR_SYMBOL);
    static const char* const SYMBOLS[] = {
#define X(n) #n,
        JS_SYMBOLS(X)
#undef X
    };
    for (uint32_t i = 0; i < sizeof(SYMBOLS) / sizeof(SYMBOLS[0]); i++) jsDefine(vm, c, keyOf(jsAtom(vm, SYMBOLS[i])), of(reinterpret_cast<Sym**>(&vm.sym)[i]), 0);
    vm.symbols = of(jsObject(vm, nullptr));
    jsMethod(vm, c, "for", FN {
        Str* s = TRY(jsString(vm, a[0]));
        s = jsAtom(vm, s);
        JsV v = jsGetFrom(vm, objOf(vm.symbols), keyOf(s), vm.symbols);
        if (v == UNDEF) { v = of(jsSymbol(vm, s, 2)); jsDefine(vm, objOf(vm.symbols), keyOf(s), v); }
        return v;
    }, 1);
    jsMethod(vm, c, "keyFor", FN { if (!isSym(a[0])) return typeError(vm, "a symbol was expected"); return symOf(a[0])->a == 2 ? of(symOf(a[0])->text) : UNDEF; }, 1);
    p = vm.protos[PR_SYMBOL];
    static const Native SYMBOL_THIS = FN {
        JsV v = a.self;
        if (isClass(v, O_SYMBOL)) v = objOf(v)->slot.s[0];
        if (!isSym(v)) return typeError(vm, "this is not a symbol");
        int what = a.callee->nat.magic;
        if (what == 1) return v;
        Str* t = symOf(v)->text;
        if (what == 2) return t ? of(t) : UNDEF;
        return of(jsConcat(vm, jsConcat(vm, jsNarrow(vm, "Symbol(", 7), t ? t : vm.at.empty), vm.at.one[')']));
    };
    jsMethod(vm, p, "toString", SYMBOL_THIS, 0, 0);
    jsMethod(vm, p, "valueOf", SYMBOL_THIS, 0, 1);
    jsDefine(vm, p, of(vm.sym.toPrimitive_), of(jsFunction(vm, SYMBOL_THIS, "[Symbol.toPrimitive]", 1, 1)), P_CONFIG);
    jsGetter(vm, p, "description", SYMBOL_THIS, nullptr, 2);
    jsTag(vm, p, "Symbol");
    // Boolean
    jsClass(vm, "Boolean", FN { JsV v = ofBool(jsTrue(a[0])); if (a.target == UNDEF) return v; Obj* o = jsObject(vm, jsProtoFor(vm, a.target, PR_BOOLEAN), O_BOOLEAN); o->slot.s[0] = v; o->slot.s[1] = o->slot.s[2] = o->slot.s[3] = UNDEF; return of(o); }, 1, PR_BOOLEAN);
    p = vm.protos[PR_BOOLEAN];
    p->a = O_BOOLEAN; p->slot.s[0] = FALSE_; p->slot.s[1] = p->slot.s[2] = p->slot.s[3] = UNDEF;
    static const Native BOOL_THIS = FN { JsV v = isClass(a.self, O_BOOLEAN) ? objOf(a.self)->slot.s[0] : a.self; if (!isBool(v)) return typeError(vm, "this is not a boolean"); return a.callee->nat.magic ? v : of(jsString(vm, v)); };
    jsMethod(vm, p, "toString", BOOL_THIS, 0, 0);
    jsMethod(vm, p, "valueOf", BOOL_THIS, 0, 1);
    // Map, Set, WeakMap, WeakSet, WeakRef
    static const struct { const char* name; Proto p; } M[] = {{"Map", PR_MAP}, {"Set", PR_SET}, {"WeakMap", PR_WEAKMAP}, {"WeakSet", PR_WEAKSET}};
    for (int i = 0; i < 4; i++) {
        c = jsClass(vm, M[i].name, mapNew, 0, M[i].p);
        c->nat.magic = i;
        p = vm.protos[M[i].p];
        jsMethod(vm, p, i & 1 ? "add" : "set", mapPut, i & 1 ? 1 : 2, 1 << i);
        if (!(i & 1)) jsMethod(vm, p, "get", mapGet, 1, 1 << i);
        jsMethod(vm, p, "has", mapHas, 1, 1 << i);
        jsMethod(vm, p, "delete", mapDelete, 1, 1 << i);
        if (i < 2) {
            jsMethod(vm, p, "clear", mapClear, 0, 1 << i);
            jsMethod(vm, p, "forEach", mapEach, 1, 1 << i);
            jsGetter(vm, p, "size", mapSize, nullptr, 1 << i);
            Obj* values = jsMethod(vm, p, "values", mapList, 0, i ? IT_SETVALUES : IT_MAPVALUES);
            Obj* entries = jsMethod(vm, p, "entries", mapList, 0, i ? IT_SETENTRIES : IT_MAPENTRIES);
            if (i) jsDefine(vm, p, of(vm.at.keys_), of(values), P_METHOD); else jsMethod(vm, p, "keys", mapList, 0, IT_MAPKEYS);
            jsDefine(vm, p, of(vm.sym.iterator_), of(i ? values : entries), P_METHOD);
        }
        if (i == 0) jsMethod(vm, c, "groupBy", FN { return groupBy(vm, a, true); }, 2);
        jsTag(vm, p, M[i].name);
    }
    static const char* const SETS[] = {"union", "intersection", "difference", "symmetricDifference", "isSubsetOf", "isSupersetOf", "isDisjointFrom"};
    for (int i = 0; i < 7; i++) jsMethod(vm, vm.protos[PR_SET], SETS[i], setMath, 1, i);
    jsClass(vm, "WeakRef", FN { if (a.target == UNDEF || !isObj(a[0])) return typeError(vm, "WeakRef needs an object"); Obj* o = jsObject(vm, jsProtoFor(vm, a.target, PR_WEAKREF), O_WEAKREF); o->slot.s[0] = a[0]; return of(o); }, 1, PR_WEAKREF);
    jsMethod(vm, vm.protos[PR_WEAKREF], "deref", FN { return isClass(a.self, O_WEAKREF) ? objOf(a.self)->slot.s[0] : typeError(vm, "this is not a WeakRef"); }, 0);
    jsTag(vm, vm.protos[PR_WEAKREF], "WeakRef");
    // FinalizationRegistry: nothing is ever reported, which the language allows.
    c = jsMethod(vm, g, "FinalizationRegistry", FN { return of(jsObject(vm, jsProtoFor(vm, a.target, PR_OBJECT))); }, 1);
    c->b |= OF_NEW;
    p = jsObject(vm);
    jsDefine(vm, c, of(vm.at.prototype_), of(p), 0);
    jsMethod(vm, p, "register", FN { return UNDEF; }, 2);
    jsMethod(vm, p, "unregister", FN { return FALSE_; }, 1);
    // Proxy, Reflect, JSON
    c = jsMethod(vm, g, "Proxy", proxyNew, 2);
    c->b |= OF_NEW;
    jsMethod(vm, c, "revocable", proxyNew, 2, 1);
    p = jsObject(vm);
    define(vm, p, REFLECT);
    jsTag(vm, p, "Reflect");
    jsDefine(vm, g, keyOf(jsAtom(vm, "Reflect")), of(p), P_METHOD);
    p = jsObject(vm);
    define(vm, p, JSON);
    jsTag(vm, p, "JSON");
    jsDefine(vm, g, keyOf(jsAtom(vm, "JSON")), of(p), P_METHOD);
    // Functions
    static const char* const ENC[] = {"encodeURIComponent", "encodeURI", "escape"};
    static const char* const DEC[] = {"decodeURIComponent", "decodeURI", "unescape"};
    for (int i = 0; i < 3; i++) { jsMethod(vm, g, ENC[i], encode, 1, i); jsMethod(vm, g, DEC[i], decode, 1, i); }
    jsMethod(vm, g, "eval", FN { // always in the global scope
        if (!isStr(a[0])) return a[0];
        Buffer b;
        jsText(vm, a[0], b);
        JsV r = jsRun(vm, b.text(), b.len, "<eval>", 1, FN_EVAL);
        b.release();
        return r;
    }, 1);
}
