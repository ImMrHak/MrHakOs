// String and RegExp.
#include "js_text.hpp"
#include <string.hpp>

#define FN []([[maybe_unused]] Vm& vm, [[maybe_unused]] Args& a) -> JsV
#define TRY(x) x; if (vm.thrown) return UNDEF
Obj* jsClass(Vm& vm, const char* name, Native f, int length, Proto proto);
void jsTag(Vm& vm, Obj* o, const char* name);
JsV jsIterator(Vm& vm, JsV over, int kind, JsV more = UNDEF);
enum { IT_TEXT = 3, IT_MATCHES = 9 }; // as in js_lib.cpp
struct Item { const char* name; int length; Native f; };

// Text that grows: 16-bit units
struct Out {
    Vm& vm; Buffer b;
    explicit Out(Vm& v) : vm(v), b() { b.limit = MOST_STRING * 2; }
    ~Out() { b.release(); }
    void unit(uint16_t c) { b.append(&c, 2); }
    void point(uint32_t c) { if (c > 0xFFFF) { unit(static_cast<uint16_t>(0xD800 + ((c - 0x10000) >> 10))); unit(static_cast<uint16_t>(0xDC00 + ((c - 0x10000) & 0x3FF))); } else unit(static_cast<uint16_t>(c)); }
    void add(const Str* s, uint32_t from, uint32_t to) { if (s->a & S_WIDE) { if (to > from) b.append(s->wide() + from, (to - from) * 2u); } else for (uint32_t i = from; i < to; i++) unit(s->narrow()[i]); }
    void add(const Str* s) { add(jsFlat(vm, s), 0, s->n); }
    JsV done() { if (b.len >= b.limit) return jsThrow(vm, E_RANGE, "the text is too long"); return of(jsWide(vm, reinterpret_cast<uint16_t*>(b.data), b.len / 2)); }
};
static Str* thisText(Vm& vm, Args& a) { // null: thrown
    if (isStr(a.self)) { jsFlat(vm, strOf(a.self)); return strOf(a.self); }
    if (isNullish(a.self)) { jsThrow(vm, E_TYPE, "String functions need a value"); return nullptr; }
    Str* s = jsString(vm, a.self);
    if (vm.thrown) return nullptr;
    jsFlat(vm, s);
    return s;
}
static const uint32_t NONE = 0xFFFFFFFF;
static uint32_t findText(const Str* s, const Str* w, uint32_t from) {
    if (!w->n) return from <= s->n ? from : s->n;
    if (w->n > s->n) return NONE;
    uint16_t first = w->at(0);
    if (!(s->a & S_WIDE) && !(w->a & S_WIDE)) {
        const uint8_t *t = s->narrow(), *v = w->narrow();
        for (uint32_t i = from; i + w->n <= s->n; i++) if (t[i] == first && memcmp(t + i, v, w->n) == 0) return i;
        return NONE;
    }
    for (uint32_t i = from; i + w->n <= s->n; i++) { if (s->at(i) != first) continue; uint32_t k = 1; while (k < w->n && s->at(i + k) == w->at(k)) k++; if (k == w->n) return i; }
    return NONE;
}
static uint32_t place(Vm& vm, JsV v, uint32_t n, uint32_t none) { if (v == UNDEF) return none; double d = jsInteger(vm, v); if (d < 0) { d += n; return d < 0 ? 0 : static_cast<uint32_t>(d); } return d > n ? n : static_cast<uint32_t>(d); }
static uint32_t clamp(Vm& vm, JsV v, uint32_t n, uint32_t none) { if (v == UNDEF) return none; double d = jsInteger(vm, v); return d < 0 ? 0 : d > n ? n : static_cast<uint32_t>(d); }
static bool isRegex(Vm& vm, JsV v) { if (!isObj(v)) return false; JsV m = jsGet(vm, v, of(vm.sym.match_)); if (vm.thrown) return false; return m == UNDEF ? objOf(v)->a == O_REGEXP : jsTrue(m); }

// $1, $&, $<name> and so on in what replaces a match
static void expand(Out& o, const Str* s, uint32_t at, uint32_t end, const Str* with, JsV* group, int groups, JsV names) {
    Vm& vm = o.vm;
    for (uint32_t i = 0; i < with->n; i++) {
        uint16_t c = with->at(i), d = i + 1 < with->n ? with->at(i + 1) : 0;
        if (c != '$' || !d) { o.unit(c); continue; }
        if (d == '$') { o.unit('$'); i++; }
        else if (d == '&') { o.add(s, at, end); i++; }
        else if (d == '`') { o.add(s, 0, at); i++; }
        else if (d == '\'') { o.add(s, end, s->n); i++; }
        else if (d >= '0' && d <= '9') {
            int k = d - '0', len = 1;
            if (i + 2 < with->n && with->at(i + 2) >= '0' && with->at(i + 2) <= '9' && k * 10 + with->at(i + 2) - '0' < groups) { k = k * 10 + with->at(i + 2) - '0'; len = 2; }
            if (k < 1 || k >= groups) { o.unit('$'); continue; }
            if (group[k] != UNDEF) o.add(jsString(vm, group[k]));
            i += static_cast<uint32_t>(len);
        } else if (d == '<' && names != UNDEF) {
            uint32_t e = i + 2;
            while (e < with->n && with->at(e) != '>') e++;
            if (e == with->n) { o.unit('$'); continue; }
            JsV v = jsGet(vm, names, keyOf(jsAtom(vm, jsSlice(vm, const_cast<Str*>(with), i + 2, e))));
            if (v != UNDEF && !vm.thrown) o.add(jsString(vm, v));
            i = e;
        } else o.unit('$');
    }
}

// ---------------------------------------------------------------------------
// RegExp
// ---------------------------------------------------------------------------
static uint32_t lastIndex(Vm& vm, Obj* re) { double d = jsInteger(vm, jsGet(vm, of(re), of(vm.at.lastIndex_))); return d <= 0 ? 0 : d > 0xFFFFFFF0u ? 0xFFFFFFF0u : static_cast<uint32_t>(d); }
static bool find(Vm& vm, Obj* re, const Str* s, int32_t* found) { // with lastIndex, as exec does
    uint8_t fl = jsRegexFlags(re);
    bool moves = fl & (RF_GLOBAL | RF_STICKY);
    uint32_t from = lastIndex(vm, re);
    if (vm.thrown) return false;
    if (!moves) from = 0;
    bool hit = from <= s->n && jsRegexFind(vm, re, s, from, fl & RF_STICKY, found);
    if (vm.thrown) return false;
    if (moves) jsPut(vm, of(re), of(vm.at.lastIndex_), ofInt(hit ? found[1] : 0));
    return hit && !vm.thrown;
}
struct Groups { // room for the places of all groups
    int32_t small[40]; int32_t* p;
    explicit Groups(int n) { p = n * 2 <= 40 ? small : static_cast<int32_t*>(kmallocAny(static_cast<size_t>(n) * 8)); }
    ~Groups() { if (p != small) kfree(p); }
};
static JsV matchArray(Vm& vm, Obj* re, Str* s, const int32_t* f) {
    int n = jsRegexGroups(re);
    Obj* r = jsArray(vm, static_cast<uint32_t>(n));
    for (int i = 0; i < n; i++) jsPush(vm, r, f[i * 2] < 0 ? UNDEF : of(jsSlice(vm, s, static_cast<uint32_t>(f[i * 2]), static_cast<uint32_t>(f[i * 2 + 1]))));
    if (vm.thrown) return UNDEF;
    jsDefine(vm, r, of(vm.at.index_), ofInt(f[0]));
    jsDefine(vm, r, of(vm.at.input_), of(s));
    jsDefine(vm, r, of(vm.at.groups_), jsRegexNames(vm, re, r->elems));
    if (jsRegexFlags(re) & RF_INDICES) {
        Obj* k = jsArray(vm, static_cast<uint32_t>(n));
        for (int i = 0; i < n; i++) { if (f[i * 2] < 0) { jsPush(vm, k, UNDEF); continue; } Obj* e = jsArray(vm, 2); jsPush(vm, e, ofInt(f[i * 2])); jsPush(vm, e, ofInt(f[i * 2 + 1])); jsPush(vm, k, of(e)); }
        jsDefine(vm, k, of(vm.at.groups_), jsRegexNames(vm, re, k->elems));
        jsDefine(vm, r, keyOf(jsAtom(vm, "indices")), of(k));
    }
    return of(r);
}
static JsV builtinExec(Vm& vm, Obj* re, Str* s) {
    jsFlat(vm, s);
    Groups g(jsRegexGroups(re));
    if (!g.p) return jsThrow(vm, E_RANGE, "out of memory");
    return find(vm, re, s, g.p) ? matchArray(vm, re, s, g.p) : vm.thrown ? UNDEF : NUL;
}
static JsV execNative(Vm& vm, Args& a) { if (!isClass(a.self, O_REGEXP)) return jsThrow(vm, E_TYPE, "this is not a regular expression"); Str* s = TRY(jsString(vm, a[0])); return builtinExec(vm, objOf(a.self), s); }
static bool usual(Vm& vm, JsV re) { // exec was not replaced
    if (!isClass(re, O_REGEXP)) return false;
    JsV e = jsGet(vm, re, of(vm.at.exec_));
    return !vm.thrown && isClass(e, O_NATIVE) && objOf(e)->nat.call == execNative;
}
JsV jsRegexExec(Vm& vm, JsV re, Str* s) {
    if (usual(vm, re)) return builtinExec(vm, objOf(re), s);
    if (vm.thrown) return UNDEF;
    JsV e = TRY(jsGet(vm, re, of(vm.at.exec_)));
    if (!callable(e)) { if (isClass(re, O_REGEXP)) return builtinExec(vm, objOf(re), s); return jsThrow(vm, E_TYPE, "exec is not a function"); }
    JsV r = TRY(jsCall(vm, e, re, of(s)));
    return isObj(r) || r == NUL ? r : jsThrow(vm, E_TYPE, "exec gave neither an object nor null");
}
static JsV regexNew(Vm& vm, Args& a) {
    Str *text, *flags;
    bool re = isRegex(vm, a[0]);
    if (vm.thrown) return UNDEF;
    if (a.target == UNDEF && re && a[1] == UNDEF) { JsV c = TRY(jsGet(vm, a[0], of(vm.at.constructor_))); if (c == of(a.callee)) return a[0]; }
    if (isClass(a[0], O_REGEXP)) { text = strOf(objOf(a[0])->host.v); flags = a[1] == UNDEF ? strOf(objOf(a[0])->host.w) : jsString(vm, a[1]); }
    else if (re) { text = jsString(vm, jsGet(vm, a[0], of(vm.at.source_))); flags = vm.thrown ? nullptr : jsString(vm, a[1] == UNDEF ? jsGet(vm, a[0], of(vm.at.flags_)) : a[1]); }
    else { text = a[0] == UNDEF ? vm.at.empty : jsString(vm, a[0]); flags = vm.thrown || a[1] == UNDEF ? vm.at.empty : jsString(vm, a[1]); }
    if (vm.thrown) return UNDEF;
    JsV r = TRY(jsRegex(vm, text, flags));
    if (a.target != UNDEF && a.target != of(a.callee)) { Obj* p = jsProtoFor(vm, a.target, PR_REGEXP); objOf(r)->proto = p; }
    return vm.thrown ? UNDEF : r;
}
static JsV sourceText(Vm& vm, Obj* re) { // so that /.../ around it means the same
    const Str* s = strOf(re->host.v);
    if (!s->n) return of(jsNarrow(vm, "(?:)", 4));
    Out o(vm);
    bool in = false;
    for (uint32_t i = 0; i < s->n; i++) {
        uint16_t c = s->at(i);
        if (c == '\\' && i + 1 < s->n) { o.unit(c); c = s->at(++i); if (c == '\n') c = 'n'; o.unit(c); continue; }
        if (c == '[') in = true; else if (c == ']') in = false;
        if (c == '/' && !in) o.unit('\\');
        if (c == '\n') { o.unit('\\'); c = 'n'; } else if (c == '\r') { o.unit('\\'); c = 'r'; }
        o.unit(c);
    }
    return o.done();
}
#define REGEX if (!isObj(a.self)) return jsThrow(vm, E_TYPE, "this is not a regular expression"); JsV re = a.self; Str* s = jsString(vm, a[0]); if (vm.thrown) return UNDEF; jsFlat(vm, s)
static JsV flagGet(Vm& vm, Args& a);
static bool hasFlag(Vm& vm, JsV re, char f) { 
    Desc d;
    if (isClass(re, O_REGEXP) && objOf(re)->proto == vm.protos[PR_REGEXP] && objOf(re)->n <= 1 && jsOwn(vm, objOf(re)->proto, of(vm.at.flags_), &d) && isClass(d.get, O_NATIVE) && objOf(d.get)->nat.call == flagGet) { // nobody changed how it is asked
        const Str* s = strOf(objOf(re)->host.w); for (uint32_t i = 0; i < s->n; i++) if (s->at(i) == static_cast<uint8_t>(f)) return true; return false; }
    JsV v = jsGet(vm, re, of(vm.at.flags_)); if (vm.thrown) return false; const Str* s = jsFlat(vm, jsString(vm, v)); for (uint32_t i = 0; i < s->n; i++) if (s->at(i) == static_cast<uint8_t>(f)) return true; return false; }
static bool stepOver(Vm& vm, JsV re, const Str* s, bool unicode) { // after an empty match
    double d = jsInteger(vm, jsGet(vm, re, of(vm.at.lastIndex_)));
    if (vm.thrown) return false;
    uint32_t i = d < 0 ? 0 : static_cast<uint32_t>(d);
    return jsPut(vm, re, of(vm.at.lastIndex_), ofDouble(d + (unicode && i + 1 < s->n && s->at(i) >= 0xD800 && s->at(i) < 0xDC00 && s->at(i + 1) >= 0xDC00 && s->at(i + 1) < 0xE000 ? 2 : 1)));
}
static JsV regexReplace(Vm& vm, Args& a) {
    REGEX;
    JsV with = a[1];
    bool call = callable(with);
    if (!call) { with = of(jsString(vm, with)); if (vm.thrown) return UNDEF; jsFlat(vm, strOf(with)); }
    bool global = hasFlag(vm, re, 'g'), unicode = global && (hasFlag(vm, re, 'u') || hasFlag(vm, re, 'v'));
    if (vm.thrown) return UNDEF;
    Out o(vm);
    uint32_t done = 0;
    if (usual(vm, re)) {
        Obj* r = objOf(re);
        int n = jsRegexGroups(r);
        Groups g(n);
        if (!g.p) return jsThrow(vm, E_RANGE, "out of memory");
        if (global) { TRY(jsPut(vm, re, of(vm.at.lastIndex_), ofInt(0))); }
        const Str* w = call ? nullptr : strOf(with);
        bool plain = !call;
        for (uint32_t i = 0; plain && i < w->n; i++) plain = w->at(i) != '$';
        while (find(vm, r, s, g.p)) {
            uint32_t at = static_cast<uint32_t>(g.p[0]), end = static_cast<uint32_t>(g.p[1]);
            o.add(s, done, at);
            done = end;
            if (plain) o.add(w, 0, w->n);
            else {
                Obj* l = jsArray(vm, static_cast<uint32_t>(n) + 3);
                Keep keep(l);
                for (int i = 0; i < n; i++) jsPush(vm, l, g.p[i * 2] < 0 ? UNDEF : of(jsSlice(vm, s, static_cast<uint32_t>(g.p[i * 2]), static_cast<uint32_t>(g.p[i * 2 + 1]))));
                JsV names = jsRegexNames(vm, r, l->elems);
                if (call) {
                    jsPush(vm, l, ofInt(static_cast<int32_t>(at))); jsPush(vm, l, of(s));
                    if (names != UNDEF) jsPush(vm, l, names);
                    JsV next = TRY(jsGet(vm, re, of(vm.at.lastIndex_)));
                    JsV v = TRY(jsCall(vm, with, UNDEF, l->elems, static_cast<int>(l->elemN)));
                    Str* t = TRY(jsString(vm, v));
                    o.add(t);
                    if (global) { TRY(jsPut(vm, re, of(vm.at.lastIndex_), next)); } // it may have used the same expression
                } else expand(o, s, at, end, w, l->elems, n, names);
            }
            if (vm.thrown || !global) break;
            if (at == end && !stepOver(vm, re, s, unicode)) break;
        }
    } else {
        if (vm.thrown) return UNDEF;
        if (global) { TRY(jsPut(vm, re, of(vm.at.lastIndex_), ofInt(0))); }
        for (;;) {
            JsV r = TRY(jsRegexExec(vm, re, s));
            if (r == NUL) break;
            uint32_t n = TRY(jsLength(vm, r));
            Obj* l = jsArray(vm);
            Keep keep(l);
            for (uint32_t i = 0; i < (n ? n : 1); i++) { JsV v = TRY(jsGet(vm, r, ofInt(static_cast<int32_t>(i)))); if (v != UNDEF || !i) { v = of(jsString(vm, v)); if (vm.thrown) return UNDEF; } jsPush(vm, l, v); }
            uint32_t len = strOf(l->elems[0])->n, at = clamp(vm, jsGet(vm, r, of(vm.at.index_)), s->n, 0), end = at + len < s->n ? at + len : s->n;
            JsV names = TRY(jsGet(vm, r, of(vm.at.groups_)));
            JsV v = UNDEF;
            int count = static_cast<int>(l->elemN);
            if (call) { jsPush(vm, l, ofInt(static_cast<int32_t>(at))); jsPush(vm, l, of(s)); if (names != UNDEF) jsPush(vm, l, names); v = TRY(jsCall(vm, with, UNDEF, l->elems, static_cast<int>(l->elemN))); v = of(jsString(vm, v)); if (vm.thrown) return UNDEF; }
            if (at >= done) { o.add(s, done, at); done = end; if (call) o.add(strOf(v)); else expand(o, s, at, end, strOf(with), l->elems, count, names); }
            if (!global) break;
            if (!len) { TRY(stepOver(vm, re, s, unicode)); }
        }
    }
    if (vm.thrown) return UNDEF;
    if (!done && !o.b.len) return of(s);
    o.add(s, done, s->n);
    return o.done();
}
static JsV regexMatch(Vm& vm, Args& a) {
    REGEX;
    bool global = hasFlag(vm, re, 'g');
    if (vm.thrown) return UNDEF;
    if (!global) return jsRegexExec(vm, re, s);
    bool unicode = hasFlag(vm, re, 'u') || hasFlag(vm, re, 'v');
    TRY(jsPut(vm, re, of(vm.at.lastIndex_), ofInt(0)));
    Obj* l = jsArray(vm);
    if (usual(vm, re)) {
        Groups g(jsRegexGroups(objOf(re)));
        if (!g.p) return jsThrow(vm, E_RANGE, "out of memory");
        while (find(vm, objOf(re), s, g.p)) { jsPush(vm, l, of(jsSlice(vm, s, static_cast<uint32_t>(g.p[0]), static_cast<uint32_t>(g.p[1])))); if (vm.thrown || (g.p[0] == g.p[1] && !stepOver(vm, re, s, unicode))) return UNDEF; }
    } else for (;;) {
        JsV r = TRY(jsRegexExec(vm, re, s));
        if (r == NUL) break;
        Str* t = TRY(jsString(vm, jsGet(vm, r, ofInt(0))));
        jsPush(vm, l, of(t));
        if (!t->n) { TRY(stepOver(vm, re, s, unicode)); }
    }
    return vm.thrown ? UNDEF : l->elemN ? of(l) : NUL;
}
static JsV regexSplit(Vm& vm, Args& a) {
    REGEX;
    double most = a[1] == UNDEF ? 4294967295.0 : static_cast<double>(static_cast<uint32_t>(jsInt32(vm, a[1])));
    if (vm.thrown) return UNDEF;
    Obj* l = jsArray(vm);
    if (most == 0) return of(l);
    if (!isClass(re, O_REGEXP)) return jsThrow(vm, E_TYPE, "this is not a regular expression");
    Obj* r = objOf(re);
    int n = jsRegexGroups(r);
    Groups g(n);
    if (!g.p) return jsThrow(vm, E_RANGE, "out of memory");
    if (!s->n) { if (!jsRegexFind(vm, r, s, 0, true, g.p) && !vm.thrown) jsPush(vm, l, of(s)); return vm.thrown ? UNDEF : of(l); }
    uint32_t last = 0, at = 0;
    while (at < s->n && jsRegexFind(vm, r, s, at, false, g.p)) {
        uint32_t from = static_cast<uint32_t>(g.p[0]), to = static_cast<uint32_t>(g.p[1]);
        if (from >= s->n) break;
        if (to == last) { at = from + 1; continue; }
        jsPush(vm, l, of(jsSlice(vm, s, last, from)));
        if (l->elemN >= most) return of(l);
        for (int i = 1; i < n; i++) { jsPush(vm, l, g.p[i * 2] < 0 ? UNDEF : of(jsSlice(vm, s, static_cast<uint32_t>(g.p[i * 2]), static_cast<uint32_t>(g.p[i * 2 + 1])))); if (l->elemN >= most) return of(l); }
        last = to;
        at = to;
        if (vm.thrown) return UNDEF;
    }
    if (vm.thrown) return UNDEF;
    jsPush(vm, l, of(jsSlice(vm, s, last, s->n)));
    return of(l);
}
static JsV flagGet(Vm& vm, Args& a) { // hasIndices, global, ...: magic is the flag; 0 = flags, 255 = source
    int m = a.callee->nat.magic;
    if (m == 0) {
        static const struct { const char* name; char c; } F[] = {{"hasIndices", 'd'}, {"global", 'g'}, {"ignoreCase", 'i'}, {"multiline", 'm'}, {"dotAll", 's'}, {"unicode", 'u'}, {"unicodeSets", 'v'}, {"sticky", 'y'}};
        if (!isObj(a.self)) return jsThrow(vm, E_TYPE, "this is not a regular expression");
        char t[9];
        size_t n = 0;
        for (auto& f : F) { bool on = jsTrue(jsGet(vm, a.self, f.name)); if (vm.thrown) return UNDEF; if (on) t[n++] = f.c; }
        return of(jsNarrow(vm, t, n));
    }
    if (!isClass(a.self, O_REGEXP)) { if (a.self == of(vm.protos[PR_REGEXP])) return m == 255 ? of(jsNarrow(vm, "(?:)", 4)) : UNDEF; return jsThrow(vm, E_TYPE, "this is not a regular expression"); }
    if (m == 255) return sourceText(vm, objOf(a.self));
    if (m == RF_UNICODE || m == 256) { const Str* f = strOf(objOf(a.self)->host.w); bool on = false; for (uint32_t i = 0; i < f->n; i++) on |= f->at(i) == (m == 256 ? 'v' : 'u'); return ofBool(on); }
    return ofBool(jsRegexFlags(objOf(a.self)) & m);
}

// ---------------------------------------------------------------------------
// String
// ---------------------------------------------------------------------------
static JsV byRegex(Vm& vm, Args& a, Sym* what, bool* done) { // match, replace, search, split of the argument itself
    *done = false;
    if (!isObj(a[0])) return UNDEF;
    JsV f = jsGet(vm, a[0], of(what));
    if (vm.thrown) { *done = true; return UNDEF; }
    if (isNullish(f)) return UNDEF;
    *done = true;
    JsV args[2] = {a.self, a[1]};
    return jsCall(vm, f, a[0], args, 2);
}
#define VIA(which) { if (isNullish(a.self)) return jsThrow(vm, E_TYPE, "String functions need a value"); bool done; JsV r = byRegex(vm, a, vm.sym.which, &done); if (done || vm.thrown) return r; }
#define TEXT Str* s = thisText(vm, a); if (!s) return UNDEF
static JsV replaceText(Vm& vm, Args& a) { // magic 1: all
    bool all = a.callee->nat.magic;
    if (all && isRegex(vm, a[0])) { if (!hasFlag(vm, a[0], 'g')) return vm.thrown ? UNDEF : jsThrow(vm, E_TYPE, "replaceAll needs the flag g"); }
    if (vm.thrown) return UNDEF;
    VIA(replace_);
    TEXT;
    Str* w = TRY(jsString(vm, a[0]));
    jsFlat(vm, w);
    JsV with = a[1];
    bool call = callable(with);
    if (!call) { with = of(jsString(vm, with)); if (vm.thrown) return UNDEF; jsFlat(vm, strOf(with)); }
    Out o(vm);
    uint32_t done = 0, at = findText(s, w, 0);
    if (at == NONE) return of(s);
    while (at != NONE) {
        o.add(s, done, at);
        if (call) { JsV args[3] = {of(w), ofInt(static_cast<int32_t>(at)), of(s)}; JsV v = TRY(jsCall(vm, with, UNDEF, args, 3)); Str* t = TRY(jsString(vm, v)); o.add(t); }
        else expand(o, s, at, at + w->n, strOf(with), nullptr, 0, UNDEF);
        done = at + w->n;
        if (!all) break;
        uint32_t next = done + (w->n ? 0 : 1);
        if (next > s->n) break;
        at = findText(s, w, next);
    }
    o.add(s, done, s->n);
    return o.done();
}
static JsV changeCase(Vm& vm, Args& a) { // magic 1: upper
    TEXT;
    bool up = a.callee->nat.magic;
    uint32_t i = 0;
    for (; i < s->n; i++) { uint16_t c = s->at(i); if (c >= 0x80 || (up ? c >= 'a' && c <= 'z' : c >= 'A' && c <= 'Z')) break; }
    if (i == s->n) return of(s);
    Out o(vm);
    o.add(s, 0, i);
    for (; i < s->n; i++) {
        uint32_t c = s->at(i);
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < s->n && s->at(i + 1) >= 0xDC00 && s->at(i + 1) < 0xE000) c = 0x10000 + ((c - 0xD800) << 10) + (s->at(++i) - 0xDC00u);
        if (up && c == 0xDF) { o.unit('S'); o.unit('S'); continue; }
        if (up && c >= 0xFB00 && c <= 0xFB06) { static const char* const L[] = {"FF", "FI", "FL", "FFI", "FFL", "ST", "ST"}; for (const char* k = L[c - 0xFB00]; *k; k++) o.unit(static_cast<uint8_t>(*k)); continue; }
        if (!up && c == 0x130) { o.unit('i'); o.unit(0x307); continue; }
        if (!up && c == 0x3A3) { auto letter = [&](uint32_t k) { return k < s->n && jsLower(s->at(k)) != jsUpper(s->at(k)); }; o.unit(i && letter(i - 1) && !letter(i + 1) ? 0x3C2 : 0x3C3); continue; }
        o.point(up ? jsUpper(c) : jsLower(c));
    }
    return o.done();
}
static JsV trim(Vm& vm, Args& a) { TEXT; int m = a.callee->nat.magic; uint32_t from = 0, to = s->n; if (m & 1) while (from < to && jsBlank(s->at(from))) from++; if (m & 2) while (to > from && jsBlank(s->at(to - 1))) to--; return of(jsSlice(vm, s, from, to)); }
static JsV pad(Vm& vm, Args& a) {
    TEXT;
    double want = TRY(jsInteger(vm, a[0]));
    Str* f = a[1] == UNDEF ? vm.at.one[' '] : jsString(vm, a[1]);
    if (vm.thrown) return UNDEF;
    if (want <= s->n || !f->n) return of(s);
    if (want > MOST_STRING) return jsThrow(vm, E_RANGE, "the text is too long");
    jsFlat(vm, f);
    Out o(vm);
    uint32_t n = static_cast<uint32_t>(want) - s->n;
    if (a.callee->nat.magic) o.add(s, 0, s->n);
    for (uint32_t i = 0; i < n; i++) o.unit(f->at(i % f->n));
    if (!a.callee->nat.magic) o.add(s, 0, s->n);
    return o.done();
}
static JsV starts(Vm& vm, Args& a) { // startsWith 0, endsWith 1, includes 2
    TEXT;
    int m = a.callee->nat.magic;
    if (isRegex(vm, a[0])) return jsThrow(vm, E_TYPE, "a text was expected, not a regular expression");
    Str* w = TRY(jsString(vm, a[0]));
    jsFlat(vm, w);
    uint32_t at = clamp(vm, a[1], s->n, m == 1 ? s->n : 0);
    if (vm.thrown) return UNDEF;
    if (m == 2) return ofBool(findText(s, w, at) != NONE);
    if (m == 1) { if (w->n > at) return FALSE_; at -= w->n; }
    if (w->n > s->n - at) return FALSE_;
    for (uint32_t i = 0; i < w->n; i++) if (s->at(at + i) != w->at(i)) return FALSE_;
    return TRUE_;
}
static void surrogates(const Str* s, uint32_t i, uint32_t* c, uint32_t* n) { *c = s->at(i); *n = 1; if (*c >= 0xD800 && *c < 0xDC00 && i + 1 < s->n && s->at(i + 1) >= 0xDC00 && s->at(i + 1) < 0xE000) { *c = 0x10000 + ((*c - 0xD800) << 10) + (s->at(i + 1) - 0xDC00u); *n = 2; } }
// Letters with marks, taken apart and put together (Latin only)
static const char PARTS[] = "A0A1A2A3A8AaC,E0E1E2E8I0I1I2I8N3O0O1O2O3O8U0U1U2U8Y1a0a1a2a3a8aac,e0e1e2e8i0i1i2i8n3o0o1o2o3o8u0u1u2u8y1y8";
static const uint8_t WHOLE[] = {0xC0, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC7, 0xC8, 0xC9, 0xCA, 0xCB, 0xCC, 0xCD, 0xCE, 0xCF, 0xD1, 0xD2, 0xD3, 0xD4, 0xD5, 0xD6, 0xD9, 0xDA, 0xDB, 0xDC, 0xDD, 0xE0, 0xE1, 0xE2, 0xE3, 0xE4, 0xE5, 0xE7, 0xE8, 0xE9, 0xEA, 0xEB, 0xEC, 0xED, 0xEE, 0xEF, 0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF9, 0xFA, 0xFB, 0xFC, 0xFD, 0xFF};
static const struct { uint16_t whole; char base; uint16_t mark; } MORE[] = {{0x100, 'A', 0x304}, {0x102, 'A', 0x306}, {0x104, 'A', 0x328}, {0x106, 'C', 0x301}, {0x10C, 'C', 0x30C}, {0x10E, 'D', 0x30C}, {0x112, 'E', 0x304}, {0x116, 'E', 0x307}, {0x118, 'E', 0x328}, {0x11A, 'E', 0x30C}, {0x11E, 'G', 0x306}, {0x12A, 'I', 0x304}, {0x139, 'L', 0x301}, {0x13D, 'L', 0x30C}, {0x143, 'N', 0x301}, {0x147, 'N', 0x30C}, {0x14C, 'O', 0x304}, {0x150, 'O', 0x30B}, {0x154, 'R', 0x301}, {0x158, 'R', 0x30C}, {0x15A, 'S', 0x301}, {0x15E, 'S', 0x327}, {0x160, 'S', 0x30C}, {0x162, 'T', 0x327}, {0x164, 'T', 0x30C}, {0x16A, 'U', 0x304}, {0x16E, 'U', 0x30A}, {0x170, 'U', 0x30B}, {0x172, 'U', 0x328}, {0x179, 'Z', 0x301}, {0x17B, 'Z', 0x307}, {0x17D, 'Z', 0x30C}, {0x218, 'S', 0x326}, {0x21A, 'T', 0x326}};
static uint16_t markOf(char m) { return m == '0' ? 0x300 : m == '1' ? 0x301 : m == '2' ? 0x302 : m == '3' ? 0x303 : m == '8' ? 0x308 : m == 'a' ? 0x30A : 0x327; }
static JsV normalize(Vm& vm, Args& a) {
    TEXT;
    bool apart = false;
    if (a[0] != UNDEF) { Str* f = TRY(jsString(vm, a[0])); jsFlat(vm, f); bool ok = f->n >= 3 && f->n <= 4 && f->at(0) == 'N' && f->at(1) == 'F'; if (!ok) return jsThrow(vm, E_RANGE, "the form must be NFC, NFD, NFKC or NFKD"); apart = f->at(f->n - 1) == 'D'; }
    bool plain = true;
    for (uint32_t i = 0; i < s->n && plain; i++) plain = s->at(i) < 0xC0;
    if (plain) return of(s);
    Out o(vm);
    for (uint32_t i = 0; i < s->n; i++) {
        uint16_t c = s->at(i);
        if (apart) {
            bool found = false;
            if (c >= 0xC0 && c < 0x100) for (uint32_t k = 0; k < sizeof(WHOLE) && !found; k++) if (WHOLE[k] == c) { o.unit(static_cast<uint8_t>(PARTS[k * 2])); o.unit(markOf(PARTS[k * 2 + 1])); found = true; }
            for (auto& m : MORE) if (!found && (c == m.whole || c == m.whole + 1)) { o.unit(static_cast<uint8_t>(m.base + (c != m.whole ? 32 : 0))); o.unit(m.mark); found = true; }
            if (!found) o.unit(c);
        } else {
            uint16_t base = i ? s->at(i - 1) : 0;
            uint16_t w = 0;
            if (c >= 0x300 && c < 0x370 && base < 0x80 && o.b.len >= 2) {
                for (uint32_t k = 0; k < sizeof(WHOLE) && !w; k++) if (static_cast<uint8_t>(PARTS[k * 2]) == base && markOf(PARTS[k * 2 + 1]) == c) w = WHOLE[k];
                for (auto& m : MORE) if (!w && m.mark == c && (base | 32) == (m.base | 32)) w = static_cast<uint16_t>(m.whole + (base >= 'a' ? 1 : 0));
            }
            if (w) { o.b.len -= 2; o.unit(w); } else o.unit(c);
        }
    }
    return o.done();
}
static uint32_t orderOf(uint32_t c) { // for localeCompare: letters without their marks, small before large, digits first
    if (c >= 0xC0 && c < 0x100) for (uint32_t k = 0; k < sizeof(WHOLE); k++) if (WHOLE[k] == c) { c = static_cast<uint8_t>(PARTS[k * 2]); break; }
    for (auto& m : MORE) if (c == m.whole || c == static_cast<uint32_t>(m.whole) + 1) return static_cast<uint32_t>(m.base) | 32;
    if (c >= 'A' && c <= 'Z') return c + 32;
    if (c < 128 && !(c >= 'a' && c <= 'z') && !(c >= '0' && c <= '9')) return c > ' ' ? c % 47 + 1 : 0; // signs come before digits
    return c == '\0' ? 0 : c;
}
int jsCollate(const Str* s, const Str* t, bool numeric, bool base) { // flat ones
    uint32_t i = 0, j = 0;
    while (i < s->n && j < t->n) {
        uint32_t x = s->at(i), y = t->at(j);
        if (numeric && x >= '0' && x <= '9' && y >= '0' && y <= '9') {
            while (i < s->n && s->at(i) == '0') i++;
            while (j < t->n && t->at(j) == '0') j++;
            uint32_t p = i, q = j;
            while (p < s->n && s->at(p) >= '0' && s->at(p) <= '9') p++;
            while (q < t->n && t->at(q) >= '0' && t->at(q) <= '9') q++;
            if (p - i != q - j) return p - i < q - j ? -1 : 1;
            for (; i < p; i++, j++) if (s->at(i) != t->at(j)) return s->at(i) < t->at(j) ? -1 : 1;
            continue;
        }
        x = orderOf(x); y = orderOf(y);
        if (x != y) return x < y ? -1 : 1;
        i++; j++;
    }
    if (i < s->n || j < t->n) return i < s->n ? 1 : -1;
    if (base) return 0;
    for (i = 0; i < s->n && i < t->n; i++) { uint32_t x = s->at(i), y = t->at(i); if (x != y) { bool small = x >= 'a' && x <= 'z' && y < 'a'; return small || x < y ? (y >= 'a' && y <= 'z' && x < 'a' ? 1 : -1) : 1; } }
    return 0;
}
static const Item STRING[] = {
    {"at", 1, FN { TEXT; double i = TRY(jsInteger(vm, a[0])); if (i < 0) i += s->n; return i < 0 || i >= s->n ? UNDEF : of(jsSlice(vm, s, static_cast<uint32_t>(i), static_cast<uint32_t>(i) + 1)); }},
    {"charAt", 1, FN { TEXT; double i = TRY(jsInteger(vm, a[0])); return i < 0 || i >= s->n ? of(vm.at.empty) : of(jsSlice(vm, s, static_cast<uint32_t>(i), static_cast<uint32_t>(i) + 1)); }},
    {"charCodeAt", 1, FN { TEXT; if (isInt(a[0])) { uint32_t k = static_cast<uint32_t>(intOf(a[0])); if (k < s->n) return ofInt(s->at(k)); } double i = TRY(jsInteger(vm, a[0])); return i < 0 || i >= s->n ? ofDouble(__builtin_nan("")) : ofInt(s->at(static_cast<uint32_t>(i))); }},
    {"codePointAt", 1, FN { TEXT; double i = TRY(jsInteger(vm, a[0])); if (i < 0 || i >= s->n) return UNDEF; uint32_t c, n; surrogates(s, static_cast<uint32_t>(i), &c, &n); return ofInt(static_cast<int32_t>(c)); }},
    {"concat", 1, FN { TEXT; for (int i = 0; i < a.n; i++) { Str* t = TRY(jsString(vm, a.v[i])); s = TRY(jsConcat(vm, s, t)); } return of(s); }},
    {"indexOf", 1, FN { TEXT; Str* w = TRY(jsString(vm, a[0])); jsFlat(vm, w); uint32_t at = findText(s, w, clamp(vm, a[1], s->n, 0)); return at == NONE ? ofInt(-1) : ofInt(static_cast<int32_t>(at)); }},
    {"lastIndexOf", 1, FN {
        TEXT;
        Str* w = TRY(jsString(vm, a[0]));
        jsFlat(vm, w);
        double d = a[1] == UNDEF ? s->n : jsNumber(vm, a[1]);
        if (vm.thrown) return UNDEF;
        uint32_t from = d != d || d >= s->n ? s->n : d <= 0 ? 0 : static_cast<uint32_t>(d);
        if (w->n > s->n) return ofInt(-1);
        if (from > s->n - w->n) from = s->n - w->n;
        for (uint32_t i = from + 1; i-- > 0;) { uint32_t k = 0; while (k < w->n && s->at(i + k) == w->at(k)) k++; if (k == w->n) return ofInt(static_cast<int32_t>(i)); }
        return ofInt(-1);
    }},
    {"localeCompare", 1, FN { TEXT; Str* t = TRY(jsString(vm, a[0])); jsFlat(vm, t); bool numeric = isObj(a[2]) && jsTrue(jsGet(vm, a[2], "numeric")), base = false; if (isObj(a[2])) { JsV k = jsGet(vm, a[2], "sensitivity"); if (isStr(k)) { const Str* f = jsFlat(vm, strOf(k)); base = f->n >= 4 && (f->at(0) == 'b' || f->at(0) == 'a'); } } return ofInt(jsCollate(s, t, numeric, base)); }},
    {"normalize", 0, normalize},
    {"repeat", 1, FN { TEXT; double n = TRY(jsInteger(vm, a[0])); if (n < 0 || n * s->n > MOST_STRING) return jsThrow(vm, E_RANGE, "invalid count"); Str* r = vm.at.empty; uint32_t k = s->n ? static_cast<uint32_t>(n) : 0; for (Str* t = s; k; k >>= 1) { if (k & 1) r = jsConcat(vm, r, t); if (k > 1) t = jsConcat(vm, t, t); if (vm.thrown) return UNDEF; } return of(r); }},
    {"slice", 2, FN { TEXT; uint32_t from = place(vm, a[0], s->n, 0), to = place(vm, a[1], s->n, s->n); if (vm.thrown) return UNDEF; return of(from < to ? jsSlice(vm, s, from, to) : vm.at.empty); }},
    {"substring", 2, FN { TEXT; uint32_t from = clamp(vm, a[0], s->n, 0), to = clamp(vm, a[1], s->n, s->n); if (vm.thrown) return UNDEF; return of(from < to ? jsSlice(vm, s, from, to) : jsSlice(vm, s, to, from)); }},
    {"substr", 2, FN { TEXT; uint32_t from = place(vm, a[0], s->n, 0), n = clamp(vm, a[1], s->n - from, s->n - from); if (vm.thrown) return UNDEF; return of(jsSlice(vm, s, from, from + n)); }},
    {"split", 2, FN {
        VIA(split_);
        TEXT;
        double most = a[1] == UNDEF ? 4294967295.0 : static_cast<double>(static_cast<uint32_t>(jsInt32(vm, a[1])));
        Str* w = TRY(jsString(vm, a[0]));
        jsFlat(vm, w);
        Obj* l = jsArray(vm);
        if (most == 0) return of(l);
        if (a[0] == UNDEF) { jsPush(vm, l, of(s)); return of(l); }
        if (!w->n) { for (uint32_t i = 0; i < s->n && i < most; i++) if (!jsPush(vm, l, s->at(i) < 256 ? of(vm.at.one[s->at(i)]) : of(jsSlice(vm, s, i, i + 1)))) return UNDEF; return of(l); }
        uint32_t done = 0;
        for (uint32_t at; (at = findText(s, w, done)) != NONE; done = at + w->n) { if (!jsPush(vm, l, of(jsSlice(vm, s, done, at)))) return UNDEF; if (l->elemN >= most) return of(l); }
        jsPush(vm, l, of(jsSlice(vm, s, done, s->n)));
        return of(l);
    }},
    {"match", 1, FN { VIA(match_); TEXT; Str* w = a[0] == UNDEF ? vm.at.empty : jsString(vm, a[0]); if (vm.thrown) return UNDEF; JsV re = TRY(jsRegex(vm, w, vm.at.empty)); return jsRegexExec(vm, re, s); }},
    {"matchAll", 1, FN {
        if (isRegex(vm, a[0]) && !hasFlag(vm, a[0], 'g')) return vm.thrown ? UNDEF : jsThrow(vm, E_TYPE, "matchAll needs the flag g");
        VIA(matchAll_);
        TEXT;
        Str* w = a[0] == UNDEF ? vm.at.empty : jsString(vm, a[0]);
        if (vm.thrown) return UNDEF;
        JsV re = TRY(jsRegex(vm, w, vm.at.one['g']));
        return jsIterator(vm, re, IT_MATCHES, of(s));
    }},
    {"search", 1, FN { VIA(search_); TEXT; Str* w = a[0] == UNDEF ? vm.at.empty : jsString(vm, a[0]); if (vm.thrown) return UNDEF; JsV re = TRY(jsRegex(vm, w, vm.at.empty)); Groups g(jsRegexGroups(objOf(re))); return ofInt(g.p && jsRegexFind(vm, objOf(re), s, 0, false, g.p) ? g.p[0] : -1); }},
    {"toString", 0, FN { if (isStr(a.self)) return a.self; if (isClass(a.self, O_STRING)) return objOf(a.self)->slot.s[0]; return jsThrow(vm, E_TYPE, "this is not a text"); }},
    {"valueOf", 0, FN { if (isStr(a.self)) return a.self; if (isClass(a.self, O_STRING)) return objOf(a.self)->slot.s[0]; return jsThrow(vm, E_TYPE, "this is not a text"); }},
    {"isWellFormed", 0, FN { TEXT; for (uint32_t i = 0; i < s->n;) { uint32_t c, n; surrogates(s, i, &c, &n); if (c >= 0xD800 && c < 0xE000) return FALSE_; i += n; } return TRUE_; }},
    {"toWellFormed", 0, FN { TEXT; Out o(vm); for (uint32_t i = 0; i < s->n;) { uint32_t c, n; surrogates(s, i, &c, &n); o.point(c >= 0xD800 && c < 0xE000 ? 0xFFFD : c); i += n; } return o.done(); }},
};

void jsLibText(Vm& vm) {
    Obj* c = jsClass(vm, "String", FN {
        Str* s = vm.at.empty;
        if (a.n) { if (isSym(a[0]) && a.target == UNDEF) return jsInvoke(vm, a[0], of(vm.at.toString_)); s = TRY(jsString(vm, a[0])); }
        if (a.target == UNDEF) return of(s);
        Obj* o = jsToObject(vm, of(s));
        if (a.target != of(a.callee) && !vm.thrown) o->proto = jsProtoFor(vm, a.target, PR_STRING);
        return vm.thrown ? UNDEF : of(o);
    }, 1, PR_STRING);
    Obj* p = vm.protos[PR_STRING];
    p->a = O_STRING;
    p->slot.s[0] = of(vm.at.empty); p->slot.s[1] = p->slot.s[2] = p->slot.s[3] = UNDEF;
    jsMethod(vm, c, "fromCharCode", FN { if (a.n == 1 && isInt(a[0])) { uint16_t k = static_cast<uint16_t>(intOf(a[0])); return k < 256 ? of(vm.at.one[k]) : of(jsWide(vm, &k, 1)); } Out o(vm); for (int i = 0; i < a.n; i++) o.unit(static_cast<uint16_t>(jsInt32(vm, a.v[i]))); return vm.thrown ? UNDEF : o.done(); }, 1);
    jsMethod(vm, c, "fromCodePoint", FN { Out o(vm); for (int i = 0; i < a.n; i++) { double d = TRY(jsNumber(vm, a.v[i])); if (!(d >= 0 && d <= 0x10FFFF) || d != jsFloor(d)) return jsThrow(vm, E_RANGE, "invalid code point"); o.point(static_cast<uint32_t>(d)); } return o.done(); }, 1);
    jsMethod(vm, c, "raw", FN {
        JsV raw = TRY(jsGet(vm, a[0], of(vm.at.raw_)));
        uint32_t n = TRY(jsLength(vm, raw));
        Str* r = vm.at.empty;
        for (uint32_t i = 0; i < n; i++) { Str* t = TRY(jsString(vm, jsGet(vm, raw, ofInt(static_cast<int32_t>(i))))); r = TRY(jsConcat(vm, r, t)); if (i + 1 < n && static_cast<int>(i) + 1 < a.n) { t = TRY(jsString(vm, a.v[i + 1])); r = TRY(jsConcat(vm, r, t)); } }
        return of(r);
    }, 1);
    for (const Item& i : STRING) jsMethod(vm, p, i.name, i.f, i.length);
    jsMethod(vm, p, "replace", replaceText, 2, 0);
    jsMethod(vm, p, "replaceAll", replaceText, 2, 1);
    static const char* const UP[] = {"toLowerCase", "toUpperCase", "toLocaleLowerCase", "toLocaleUpperCase"};
    for (int i = 0; i < 4; i++) jsMethod(vm, p, UP[i], changeCase, 0, i & 1);
    jsMethod(vm, p, "trim", trim, 0, 3);
    JsV f = of(jsMethod(vm, p, "trimStart", trim, 0, 1));
    jsDefine(vm, p, keyOf(jsAtom(vm, "trimLeft")), f, P_METHOD);
    f = of(jsMethod(vm, p, "trimEnd", trim, 0, 2));
    jsDefine(vm, p, keyOf(jsAtom(vm, "trimRight")), f, P_METHOD);
    jsMethod(vm, p, "padStart", pad, 1, 0);
    jsMethod(vm, p, "padEnd", pad, 1, 1);
    jsMethod(vm, p, "startsWith", starts, 1, 0);
    jsMethod(vm, p, "endsWith", starts, 1, 1);
    jsMethod(vm, p, "includes", starts, 1, 2);
    jsMethod(vm, p, "@@iterator", FN { TEXT; return jsIterator(vm, of(s), IT_TEXT); }, 0);
    static const char* const TAGS[] = {"anchor", "big", "bold", "fixed", "italics", "small", "strike", "sub", "sup"}; // very old pages
    for (int i = 1; i < 9; i++) jsMethod(vm, p, TAGS[i], FN { TEXT; static const char* const H[] = {"a", "big", "b", "tt", "i", "small", "strike", "sub", "sup"}; const char* t = H[a.callee->nat.magic]; Out o(vm); for (int e = 0; e < 2; e++) { o.unit('<'); if (e) o.unit('/'); for (const char* k = t; *k; k++) o.unit(static_cast<uint8_t>(*k)); o.unit('>'); if (!e) o.add(s); } return o.done(); }, 0, i);

    // RegExp
    c = jsClass(vm, "RegExp", regexNew, 2, PR_REGEXP);
    p = vm.protos[PR_REGEXP];
    jsMethod(vm, p, "exec", execNative, 1);
    jsMethod(vm, p, "test", FN {
        REGEX;
        if (usual(vm, re)) { Groups g(jsRegexGroups(objOf(re))); return g.p ? ofBool(find(vm, objOf(re), s, g.p)) : FALSE_; }
        JsV r = TRY(jsRegexExec(vm, re, s));
        return ofBool(r != NUL);
    }, 1);
    jsMethod(vm, p, "toString", FN { if (!isObj(a.self)) return jsThrow(vm, E_TYPE, "this is not a regular expression"); Str* s = TRY(jsString(vm, jsGet(vm, a.self, of(vm.at.source_)))); Str* f = TRY(jsString(vm, jsGet(vm, a.self, of(vm.at.flags_)))); return of(jsConcat(vm, jsConcat(vm, vm.at.one['/'], s), jsConcat(vm, vm.at.one['/'], f))); }, 0);
    jsMethod(vm, p, "compile", FN { return a.self; }, 2);
    jsGetter(vm, p, "flags", flagGet, nullptr, 0);
    jsGetter(vm, p, "source", flagGet, nullptr, 255);
    static const struct { const char* name; int f; } F[] = {{"hasIndices", RF_INDICES}, {"global", RF_GLOBAL}, {"ignoreCase", RF_ICASE}, {"multiline", RF_LINES}, {"dotAll", RF_ALL}, {"unicode", RF_UNICODE}, {"unicodeSets", 256}, {"sticky", RF_STICKY}};
    for (auto& k : F) jsGetter(vm, p, k.name, flagGet, nullptr, k.f);
    jsMethod(vm, p, "@@replace", regexReplace, 2);
    jsMethod(vm, p, "@@match", regexMatch, 1);
    jsMethod(vm, p, "@@split", regexSplit, 2);
    jsMethod(vm, p, "@@search", FN {
        REGEX;
        JsV was = TRY(jsGet(vm, re, of(vm.at.lastIndex_)));
        jsPut(vm, re, of(vm.at.lastIndex_), ofInt(0));
        JsV r = TRY(jsRegexExec(vm, re, s));
        jsPut(vm, re, of(vm.at.lastIndex_), was);
        return r == NUL ? ofInt(-1) : jsGet(vm, r, of(vm.at.index_));
    }, 1);
    jsMethod(vm, p, "@@matchAll", FN {
        REGEX;
        JsV cls = TRY(jsGet(vm, re, of(vm.at.constructor_)));
        JsV args[2] = {re, jsGet(vm, re, of(vm.at.flags_))};
        if (vm.thrown) return UNDEF;
        JsV copy = TRY(callable(cls) ? jsNew(vm, cls, args, 2) : UNDEF);
        jsPut(vm, copy, of(vm.at.lastIndex_), jsGet(vm, re, of(vm.at.lastIndex_)));
        return vm.thrown ? UNDEF : jsIterator(vm, copy, IT_MATCHES, of(s));
    }, 1);
    jsGetter(vm, c, "@@species", FN { return a.self; });
}
