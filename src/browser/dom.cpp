#include <dom.hpp>
const char* browserAgent(); // browser.cpp
#include <interrupts.hpp>
#include <js.hpp>
#include <wasm.hpp>
#include <player.hpp>
#include <string.hpp>
#include <text.hpp>

// See dom.hpp. Every node a script touches gets one object, which lives as long as
// the page: scripts hang things on it. Nodes themselves are never freed before that
// either, so no script can hold on to memory that is gone.

asm(".section .rodata\n.globl g_domScript\ng_domScript:\n.incbin \"bin/dom/1_base.js\"\n.incbin \"bin/dom/2_nodes.js\"\n.incbin \"bin/dom/3_document.js\"\n.incbin \"bin/dom/4_window.js\"\n.byte 0\n.previous\n");
extern "C" const char g_domScript[];
uint8_t* jsBytes(JsV v, size_t* n);
JsV jsUint8(Vm& vm, const void* data, size_t n);

enum Hook { H_FIRE, H_DUE, H_ANSWER, H_START, H_INSERTED, H_REMOVED, H_NOTE, H_PLACED, H_LOADED, H_BACK, H_ERROR, H_REPORT, H_MEDIA, H_MAIL, HOOKS };
struct Chosen { uint32_t hash; char* text; const Selector* s; };
struct Dom {
    Page* p;
    Vm* vm;
    DomHost h;
    JsV hooks[HOOKS], protos[T_DOCUMENT + 1], named, listening;
    List<Obj*> nodes;
    Elem* doc;
    bool changed, watching, custom, dead;
    uint32_t version, due, forced;          // version: of the tree; due: when domStep() is wanted, 0: never
    bool waits;
    int inside;                             // calls from outside that are running
    Chosen chosen[64];
    Arena selectors;
    const char* url;
    WasmStore* wasm;
    size_t bytesThen;                       // see domRest
};
static const char MINE = 0;
static int64_t (*g_now)();
#define FN [](Vm & vm, [[maybe_unused]] Args& a) -> JsV

static Dom& domOf(Vm& vm) { return *static_cast<Dom*>(vm.host); }
static void look(Vm& vm, JsV v, Buffer& out, int depth);
static Elem* elemOf(JsV v) { return isClass(v, O_HOST) && objOf(v)->host.q == &MINE ? static_cast<Elem*>(objOf(v)->host.p) : nullptr; }
static Elem* self(Vm& vm, Args& a) { Elem* e = elemOf(a.self); if (!e) jsThrow(vm, E_TYPE, "this is not a node of a page"); return e; }
static Elem* nodeArg(Vm& vm, JsV v) { Elem* e = elemOf(v); if (!e) jsThrow(vm, E_TYPE, "a node was expected"); return e; }
static bool addText(Vm& vm, JsV v, Buffer& b) { Str* s = jsString(vm, v); if (vm.thrown) return false; jsAddText(jsFlat(vm, s), b); return true; }
struct Text { // the words of a value
    Buffer b;
    bool ok;
    Text(Vm& vm, JsV v) { ok = addText(vm, v, b); }
    ~Text() { b.release(); }
    const char* c() const { return b.text(); }
};
static JsV textOf(Vm& vm, const char* t, size_t n) { return of(jsUtf8(vm, t, n)); }
static JsV textOf(Vm& vm, const char* t) { return textOf(vm, t, strlen(t)); }
static JsV fail(Vm& vm, const char* name, const char* why) { // a DOMException
    JsV v[2] = {textOf(vm, name), textOf(vm, why)};
    JsV e = jsCall(vm, domOf(vm).hooks[H_ERROR], UNDEF, v, 2);
    if (!vm.thrown) { vm.exc = e; vm.thrown = true; }
    return UNDEF;
}

// ---------------------------------------------------------------------------
// Nodes and their objects
// ---------------------------------------------------------------------------
static JsV wrap(Dom& d, Elem* e) {
    if (!e) return NUL;
    if (e->js) return of(static_cast<Obj*>(e->js));
    Vm& vm = *d.vm;
    JsV proto = d.protos[e->tag];
    if (e->tag == T_OTHER || !isObj(proto) || (e->svg && isElement(e->tag))) {
        proto = jsGet(vm, d.named, e->svg ? "#svg" : e->tag == T_OTHER && !findText(e->name, "-") ? jsHas(vm, objOf(d.named), keyOf(jsAtom(vm, e->name))) ? e->name : "#unknown" : "#html");
        if (vm.thrown) return UNDEF;
    }
    Obj* o = jsObject(vm, isObj(proto) ? objOf(proto) : nullptr, O_HOST);
    o->host.p = nullptr; o->host.q = nullptr; o->host.v = o->host.w = UNDEF;
    if (vm.thrown) return UNDEF;
    Obj** place = d.nodes.add();
    if (!place) return jsThrow(vm, E_RANGE, "not enough memory");
    *place = o;
    o->host.p = e;
    o->host.q = const_cast<char*>(&MINE);
    e->js = o;
    return of(o);
}
WasmStore*& wasmOf(Vm& vm) { return domOf(vm).wasm; }
static void markAll(Vm& vm) {
    Dom& d = domOf(vm);
    wasmMark(vm, d.wasm);
    for (JsV v : d.hooks) jsMark(vm, v);
    for (JsV v : d.protos) jsMark(vm, v);
    jsMark(vm, d.named);
    jsMark(vm, d.listening);
    for (int i = 0; i < d.nodes.n; i++) jsMark(vm, d.nodes.at[i]);
}
static Elem* fresh(Vm& vm, Tag tag, const char* name) {
    Dom& d = domOf(vm);
    if (d.p->nodes > 1000000) { jsThrow(vm, E_RANGE, "too many nodes"); return nullptr; }
    Elem* e = d.p->arena.make<Elem>();
    if (!e) { jsThrow(vm, E_RANGE, "not enough memory"); return nullptr; }
    d.p->nodes++;
    e->tag = tag;
    e->name = name;
    e->text = "";
    return e;
}
static Elem* freshText(Vm& vm, Tag tag, const char* t, size_t n) {
    Elem* e = fresh(vm, tag, tag ? "#comment" : nullptr);
    char* c = e ? domOf(vm).p->arena.copy(t, n) : nullptr;
    if (!c) { if (e) jsThrow(vm, E_RANGE, "not enough memory"); return nullptr; }
    e->text = c;
    e->len = static_cast<uint32_t>(n);
    return e;
}
static Elem* freshElement(Vm& vm, const char* name, bool svg) {
    char low[33];
    size_t n = strlen(name);
    for (size_t i = 0; i <= n && i < 33; i++) low[i] = lowerChar(name[i]);
    low[32] = '\0';
    Dom& d = domOf(vm);
    char* own = d.p->arena.copy(name, n);
    if (!own) { jsThrow(vm, E_RANGE, "not enough memory"); return nullptr; }
    for (char* c = own; *c; c++) *c = lowerChar(*c);
    Elem* e = fresh(vm, n < 32 ? tagOf(low) : T_OTHER, own);
    if (!e) return nullptr;
    e->svg = svg || e->tag == T_SVG;
    if (e->tag == T_TEMPLATE) if (Elem* c = fresh(vm, T_FRAGMENT, "#document-fragment")) { c->parent = e; e->content = c; }
    return e;
}
static bool inPage(const Dom& d, const Elem* n) { for (; n; n = outer(n)) if (n == d.p->html || n == d.doc) return true; return false; }
static void touch(Dom& d) { d.changed = true; d.version++; }
static bool hasSheets(const Elem* top) { for (const Elem* n = top; n; n = nextDeep(n, top)) if (n->tag == T_STYLE || n->tag == T_LINK) return true; return false; }
static void stale(Dom& d, Elem* n, uint8_t what) { // the page looks different here
    if (n->tag == T_STYLE || n->tag == T_LINK || (n->parent && n->parent->tag == T_STYLE)) d.p->sheetsStale = true;
    n->stale |= what;
    if (what == C_TREE && n->parent) staleKids(n->parent);
    if (Elem* h = treeOf(n)) h->stale |= C_TREE; // its children changed
    d.p->slotsStale = true;
    touch(d);
}
static Elem* parentOf(const Dom& d, const Elem* n) { return n == d.p->html ? d.doc : n->tag == T_FRAGMENT ? nullptr : n->parent; }
static Elem* firstOf(const Dom& d, const Elem* n) { return n == d.doc ? d.p->html : n->first; }
static Elem* lastOf(const Dom& d, const Elem* n) { return n == d.doc ? d.p->html : n->last; }
static JsV hook(Dom& d, Hook h, JsV* v, int n) { return jsCall(*d.vm, d.hooks[h], UNDEF, v, n); }
static void note(Dom& d, const char* what, Elem* target, JsV a, JsV b, JsV c = NUL, JsV e = NUL) {
    if (!d.watching) return;
    JsV v[6] = {textOf(*d.vm, what), wrap(d, target), a, b, c, e};
    hook(d, H_NOTE, v, 6);
}
static bool special(const Dom& d, const Elem* n) {
    return n->tag == T_SCRIPT ? !n->begun : n->tag == T_LINK || n->tag == T_STYLE || n->tag == T_VIDEO || n->tag == T_AUDIO || n->tag == T_SOURCE || n->tag == T_IFRAME || (d.custom && isElement(n->tag) && findText(n->name, "-"));
}
static void tellSpecial(Dom& d, Elem* top, Hook h) { // scripts to run, elements of the page's own making
    Vm& vm = *d.vm;
    Obj* list = nullptr;
    for (Elem* n = top; n; n = nextDeep(n, top)) if (h == H_INSERTED ? special(d, n) : d.custom && isElement(n->tag) && findText(n->name, "-")) {
        if (!list) list = jsArray(vm);
        JsV w = wrap(d, n);
        if (vm.thrown || !jsPush(vm, list, w)) return;
    }
    if (!list) return;
    JsV v = of(list);
    hook(d, h, &v, 1);
}
static void unlink(Dom& d, Elem* n) {
    Elem* up = n->parent;
    if (!up || n == d.p->html || n->tag == T_FRAGMENT) return;
    if (n->prev) n->prev->next = n->next; else if (up->first == n) up->first = n->next;
    if (n->next) n->next->prev = n->prev; else if (up->last == n) up->last = n->prev;
    n->parent = n->prev = n->next = nullptr;
}
static bool detach(Dom& d, Elem* n) {
    Elem* up = n->parent;
    if (!up || n == d.p->html) return true;
    bool shown = inPage(d, n);
    if (shown && hasSheets(n)) d.p->sheetsStale = true;
    Elem *before = n->prev, *after = n->next;
    unlink(d, n);
    if (shown) for (Elem* k = n; k; k = nextDeep(k, n)) { k->style = nullptr; for (Elem* x : k->extra) if (x) x->style = nullptr; } // styles live only as long as the page has them
    if (n == d.p->body) d.p->body = nullptr;
    if (n == d.p->head) d.p->head = nullptr;
    if (shown) stale(d, up, C_KIDS); else d.version++;
    note(d, "childList", up, NUL, wrap(d, n), wrap(d, before), wrap(d, after));
    if (shown && d.custom) tellSpecial(d, n, H_REMOVED);
    return !d.vm->thrown;
}
static bool insert(Dom& d, Elem* up, Elem* n, Elem* before) { // before null: at the end
    Vm& vm = *d.vm;
    if (n->tag == T_FRAGMENT) {
        for (const Elem* k = up; k; k = outer(k)) if (k == n) { fail(vm, "HierarchyRequestError", "a node cannot be inside itself"); return false; }
        while (Elem* k = n->first) if (!insert(d, up, k, before)) return false;
        return true;
    }
    if (up == d.doc || !(isElement(up->tag) || up->tag == T_FRAGMENT) || n == d.doc || n == d.p->html) { fail(vm, "HierarchyRequestError", "this node cannot go there"); return false; }
    int deep = 0;
    for (const Elem* k = up; k; k = outer(k), deep++) if (k == n || deep > 5000) { fail(vm, "HierarchyRequestError", "a node cannot be inside itself"); return false; }
    if (before == n) before = n->next;
    if (n->parent && !detach(d, n)) return false;
    if (before && before->parent != up) before = nullptr; // a script moved it meanwhile
    n->parent = up;
    n->next = before;
    n->prev = before ? before->prev : up->last;
    if (n->prev) n->prev->next = n; else up->first = n;
    if (before) before->prev = n; else up->last = n;
    if (up == d.p->html) { if (n->tag == T_BODY && !d.p->body) d.p->body = n; if (n->tag == T_HEAD && !d.p->head) d.p->head = n; }
    for (Elem* k = n; k; k = nextDeep(k, n)) k->style = nullptr; // that of its last place is gone
    if (inPage(d, up)) {
        stale(d, n, C_TREE);
        if (hasSheets(n)) d.p->sheetsStale = true;
        note(d, "childList", up, wrap(d, n), NUL, wrap(d, n->prev), wrap(d, n->next));
        tellSpecial(d, n, H_INSERTED);
        if (up->tag == T_SCRIPT && !up->begun) tellSpecial(d, up, H_INSERTED);
    } else { d.version++; note(d, "childList", up, wrap(d, n), NUL, wrap(d, n->prev), wrap(d, n->next)); }
    return !vm.thrown;
}
static bool empty(Dom& d, Elem* n) { while (n->first && n->first != d.p->html) if (!detach(d, n->last)) return false; return true; }
static void setData(Vm& vm, Elem* n, const char* t, size_t len) {
    Dom& d = domOf(vm);
    JsV old = d.watching ? textOf(vm, n->text, n->len) : NUL;
    if (len <= n->len && !(n->parent && n->parent->tag == T_STYLE)) { char* c = const_cast<char*>(n->text); memcpy(c, t, len); if (n->len) c[len] = '\0'; }
    else { char* c = d.p->arena.copy(t, len); if (!c) { jsThrow(vm, E_RANGE, "not enough memory"); return; } n->text = c; }
    n->len = static_cast<uint32_t>(len);
    if (n->tag != T_COMMENT && inPage(d, n)) stale(d, n, C_SELF);
    note(d, "characterData", n, NUL, NUL, NUL, old);
}
static Elem* copyOne(Vm& vm, const Elem* n) {
    Dom& d = domOf(vm);
    if (!n->tag || n->tag == T_COMMENT) return freshText(vm, n->tag, n->text, n->len);
    Elem* e = fresh(vm, n->tag, n->name);
    if (!e) return nullptr;
    e->svg = n->svg;
    e->begun = n->begun;
    e->open = n->open;
    for (const Attr* a = n->attrs; a; a = a->next) putAttr(*d.p, e, a->name, a->value);
    if (n->field && (e->field = d.p->arena.make<Field>())) *e->field = *n->field;
    return e;
}
static Elem* copyNode(Vm& vm, const Elem* top, bool deep, int level = 0) {
    Elem* r = copyOne(vm, top);
    if (!r) return nullptr;
    if (top->content && level < 20) { Elem* c = copyNode(vm, top->content, true, level + 1); if (!c) return nullptr; c->parent = r; r->content = c; }
    if (!deep) return r;
    const Elem* from = top;
    Elem* to = r;
    for (;;) {
        if (from->first) from = from->first; else {
            while (from != top && !from->next) { from = from->parent; to = to->parent; }
            if (from == top) return r;
            from = from->next;
            to = to->parent;
        }
        Elem* k = copyOne(vm, from);
        if (!k) return nullptr;
        if (from->content && level < 20) { Elem* c = copyNode(vm, from->content, true, level + 1); if (!c) return nullptr; c->parent = k; k->content = c; }
        k->parent = to;
        k->prev = to->last;
        if (to->last) to->last->next = k; else to->first = k;
        to->last = k;
        to = k;
    }
}

// ---------------------------------------------------------------------------
// Lists that follow the page
// ---------------------------------------------------------------------------
enum ListKind : uint8_t { LIST_NODES, LIST_CHILDREN, LIST_TAG, LIST_CLASS, LIST_FIELDS, LIST_NAME };
struct Living { Elem* root; ListKind kind; uint32_t version; char what[1]; }; // version + 1; 0: never filled
static bool hasWords(const char* have, const char* want) { // all of them
    if (!have) return false;
    for (const char* w = want; *w;) {
        while (*w == ' ') w++;
        size_t n = 0;
        while (w[n] && w[n] != ' ') n++;
        if (!n) break;
        bool found = false;
        for (const char* p = have; *p && !found;) {
            while (*p == ' ' || *p == '\n' || *p == '\t' || *p == '\r' || *p == '\f') p++;
            size_t k = 0;
            while (p[k] && p[k] != ' ' && p[k] != '\n' && p[k] != '\t' && p[k] != '\r' && p[k] != '\f') k++;
            found = k == n && memcmp(p, w, n) == 0;
            p += k;
        }
        if (!found) return false;
        w += n;
    }
    return true;
}
static Obj* listed(Vm& vm, Obj* o) { // what it holds now
    Dom& d = domOf(vm);
    Living& l = *static_cast<Living*>(o->host.p);
    if (l.version == d.version + 1 && isObj(o->host.w)) return objOf(o->host.w);
    Obj* r = jsArray(vm);
    o->host.w = of(r);
    if (l.kind == LIST_NODES || l.kind == LIST_CHILDREN) { for (Elem* k = firstOf(d, l.root); k; k = k == d.p->html ? nullptr : k->next) if (l.kind == LIST_NODES || isElement(k->tag)) if (!jsPush(vm, r, wrap(d, k))) break; }
    else for (Elem* k = firstOf(d, l.root); k; k = nextNode(k, l.root == d.doc ? d.p->html : l.root)) {
        if (!isElement(k->tag)) continue;
        bool in = l.kind == LIST_TAG ? l.what[0] == '*' || strcmp(k->name, l.what) == 0 : l.kind == LIST_CLASS ? hasWords(k->classes, l.what) : l.kind == LIST_NAME ? attrOf(k, "name") && strcmp(attrOf(k, "name"), l.what) == 0
            : k->tag == T_INPUT || k->tag == T_SELECT || k->tag == T_TEXTAREA || k->tag == T_BUTTON || k->tag == T_FIELDSET;
        if (in && !jsPush(vm, r, wrap(d, k))) break;
    }
    l.version = d.version + 1;
    return r;
}
static bool listGet(Vm& vm, Obj* o, JsV key, Desc* out) {
    if (!isInt(key) && !isStr(key)) return false;
    Obj* r = listed(vm, o);
    out->fl = P_ENUM | P_CONFIG;
    if (isInt(key)) { uint32_t i = static_cast<uint32_t>(intOf(key)); if (i >= r->elemN) return false; out->v = r->elems[i]; return true; }
    if (key == of(vm.at.length_)) { out->v = ofInt(static_cast<int32_t>(r->elemN)); out->fl = P_CONFIG; return true; }
    if (static_cast<Living*>(o->host.p)->kind == LIST_NODES || (o->proto && jsHas(vm, o->proto, key))) return false;
    Text t(vm, key);
    for (uint32_t i = 0; i < r->elemN && t.b.len; i++) { const Elem* e = elemOf(r->elems[i]); const char* n = e ? attrOf(e, "name") : nullptr; if (e && ((e->id && strcmp(e->id, t.c()) == 0) || (n && strcmp(n, t.c()) == 0))) { out->v = r->elems[i]; out->fl = P_CONFIG; return true; } }
    return false;
}
static bool listPut(Vm&, Obj*, JsV key, JsV, bool*) { return isInt(key); }
static void listKeys(Vm& vm, Obj* o, Buffer& out) { Obj* r = listed(vm, o); for (uint32_t i = 0; i < r->elemN; i++) { JsV k = ofInt(static_cast<int32_t>(i)); out.append(&k, sizeof(k)); } }
static void listDrop(Vm&, Obj* o) { kfree(o->host.p); }
static const Exotic LIVING = {listGet, listPut, nullptr, listKeys, nullptr, listDrop};
static JsV living(Vm& vm, Elem* root, ListKind kind, const char* what) {
    Dom& d = domOf(vm);
    JsV proto = jsGet(vm, d.named, kind == LIST_NODES || kind == LIST_NAME ? "#nodes" : "#collection");
    Obj* o = jsObject(vm, isObj(proto) ? objOf(proto) : nullptr, O_HOST);
    o->host.p = o->host.q = nullptr; o->host.v = o->host.w = UNDEF;
    size_t n = strlen(what);
    Living* l = static_cast<Living*>(kmallocAny(sizeof(Living) + n));
    if (!l) return jsThrow(vm, E_RANGE, "not enough memory");
    l->root = root; l->kind = kind; l->version = 0;
    memcpy(l->what, what, n + 1);
    o->host.p = l;
    o->ex = &LIVING;
    return of(o);
}

// ---------------------------------------------------------------------------
// Looking for elements
// ---------------------------------------------------------------------------
static const Selector* selector(Vm& vm, JsV v) {
    Dom& d = domOf(vm);
    Text t(vm, v);
    if (!t.ok) return nullptr;
    uint32_t h = 5381;
    for (const char* c = t.c(); *c; c++) h = h * 33 + static_cast<uint8_t>(*c);
    Chosen& k = d.chosen[h % 64];
    if (k.text && k.hash == h && strcmp(k.text, t.c()) == 0) return k.s;
    if (d.selectors.total > 4u << 20) { d.selectors.release(); memset(static_cast<void*>(d.chosen), 0, sizeof(d.chosen)); }
    const Selector* s = cssSelector(d.selectors, t.c(), t.b.len);
    if (!s) { Buffer m; appendFormat(m, "'%.100s' is not a valid selector", t.c()); fail(vm, "SyntaxError", m.text()); m.release(); return nullptr; }
    k.hash = h;
    k.text = d.selectors.copy(t.c(), t.b.len);
    k.s = s;
    return s;
}
static JsV search(Vm& vm, Elem* root, JsV what, bool all) {
    Dom& d = domOf(vm);
    const Selector* s = selector(vm, what);
    if (!s) return UNDEF;
    Obj* r = nullptr;
    if (all) { JsV proto = jsGet(vm, d.named, "#nodes"); r = jsArray(vm); if (isObj(proto)) jsSetProto(vm, r, objOf(proto)); }
    g_cssScope = root == d.doc ? d.p->html : root;
    int turn = 0;
    for (Elem* k = firstOf(d, root); k; k = nextNode(k, root == d.doc ? d.p->html : root)) {
        if (!isElement(k->tag) || !cssMatches(k, s)) continue;
        if (!all) { g_cssScope = nullptr; return wrap(d, k); }
        if (!jsPush(vm, r, wrap(d, k)) || (++turn & 1023) == 1023) if (vm.thrown) break;
    }
    g_cssScope = nullptr;
    return all ? of(r) : NUL;
}

// ---------------------------------------------------------------------------
// The functions of nodes
// ---------------------------------------------------------------------------
enum Get { G_PARENT, G_PARENTEL, G_FIRST, G_LAST, G_NEXT, G_PREV, G_TYPE, G_NAME, G_NODES, G_TEXT, G_DATA, G_DOC, G_CONNECTED, G_VALUE,
    G_TAG, G_LOCAL, G_ID, G_CLASS, G_FIRSTEL, G_LASTEL, G_NEXTEL, G_PREVEL, G_COUNT, G_CHILDREN, G_INNER, G_OUTER, G_CONTENT };
static Elem* elementFrom(Elem* k, bool forward) { while (k && !isElement(k->tag)) k = forward ? k->next : k->prev; return k; }
static JsV nodeGet(Vm& vm, Args& a) {
    Elem* n = self(vm, a);
    if (!n) return UNDEF;
    Dom& d = domOf(vm);
    bool words = !n->tag || n->tag == T_COMMENT;
    switch (a.callee->nat.magic) {
        case G_PARENT: return wrap(d, parentOf(d, n));
        case G_PARENTEL: { Elem* p = parentOf(d, n); return p && isElement(p->tag) ? wrap(d, p) : NUL; }
        case G_FIRST: return wrap(d, firstOf(d, n));
        case G_LAST: return wrap(d, lastOf(d, n));
        case G_NEXT: return wrap(d, n->next);
        case G_PREV: return wrap(d, n->prev);
        case G_TYPE: return ofInt(!n->tag ? 3 : n->tag == T_COMMENT ? 8 : n->tag == T_FRAGMENT ? 11 : n->tag == T_DOCUMENT ? 9 : 1);
        case G_NAME: if (!n->tag) return textOf(vm, "#text"); [[fallthrough]];
        case G_TAG: {
            if (!isElement(n->tag)) return n->tag == T_DOCUMENT ? textOf(vm, "#document") : textOf(vm, n->name);
            char t[40];
            size_t i = 0;
            if (n->svg || strlen(n->name) > 39) return textOf(vm, n->name);
            for (; n->name[i]; i++) t[i] = n->name[i] >= 'a' && n->name[i] <= 'z' ? static_cast<char>(n->name[i] - 32) : n->name[i];
            return of(jsAtom(vm, jsUtf8(vm, t, i)));
        }
        case G_LOCAL: return textOf(vm, n->name);
        case G_NODES: case G_CHILDREN: { // always the same object
            bool all = a.callee->nat.magic == G_NODES;
            JsV& held = objOf(a.self)->host.w;
            if (!isObj(held)) { Obj* pair = jsArray(vm); jsPush(vm, pair, UNDEF); jsPush(vm, pair, UNDEF); held = of(pair); }
            if (!isObj(objOf(held)->elems[all])) { JsV l = living(vm, n, all ? LIST_NODES : LIST_CHILDREN, ""); objOf(held)->elems[all] = l; }
            return objOf(held)->elems[all];
        }
        case G_TEXT: {
            if (words) return textOf(vm, n->text, n->len);
            if (n->tag == T_DOCUMENT) return NUL;
            Buffer b;
            nodeText(n, b);
            JsV r = textOf(vm, b.text(), b.len);
            b.release();
            return r;
        }
        case G_VALUE: if (!words) return NUL; [[fallthrough]];
        case G_DATA: return textOf(vm, n->text, n->len);
        case G_DOC: return n == d.doc ? NUL : wrap(d, d.doc);
        case G_CONNECTED: return ofBool(inPage(d, n));
        case G_ID: return textOf(vm, n->id ? n->id : "");
        case G_CLASS: return textOf(vm, n->classes ? n->classes : "");
        case G_FIRSTEL: return wrap(d, elementFrom(firstOf(d, n), true));
        case G_LASTEL: return wrap(d, elementFrom(lastOf(d, n), false));
        case G_NEXTEL: return wrap(d, elementFrom(n->next, true));
        case G_PREVEL: return wrap(d, elementFrom(n->prev, false));
        case G_COUNT: { int c = 0; for (const Elem* k = firstOf(d, n); k; k = k == d.p->html ? nullptr : k->next) c += isElement(k->tag); return ofInt(c); }
        case G_INNER: case G_OUTER: { Buffer b; htmlWrite(n, b, a.callee->nat.magic == G_OUTER); JsV r = textOf(vm, b.text(), b.len); b.release(); return r; }
        case G_CONTENT: return wrap(d, n->content);
    }
    return UNDEF;
}
static void attribute(Vm& vm, Elem* n, const char* name, const char* value) {
    Dom& d = domOf(vm);
    const char* old = attrOf(n, name);
    JsV was = d.watching ? old ? textOf(vm, old) : NUL : NUL;
    if (old && value && strcmp(old, value) == 0 && !d.watching) { if (n->tag != T_IMG || strcmp(name, "src")) return; }
    putAttr(*d.p, n, name, value);
    if (n->tag == T_IMG && (strcmp(name, "src") == 0 || strcmp(name, "srcset") == 0)) { n->wanted = false; n->image = nullptr; n->loads = value ? 1 : 0; if (value) d.h.picture(d.h.owner, n); }
    if (n->tag == T_LINK && (strcmp(name, "href") == 0 || strcmp(name, "rel") == 0)) n->loads = 0;
    if ((n->tag == T_VIDEO || n->tag == T_AUDIO) && value && strcmp(name, "src") == 0) { JsV v[2] = {wrap(d, n), TRUE_}; hook(d, H_MEDIA, v, 2); }
    if (n->tag == T_VIDEO && strcmp(name, "poster") == 0) n->wanted = false;
    if (n->tag == T_DETAILS && strcmp(name, "open") == 0) { n->open = value != nullptr; n->wanted = true; }
    if (inPage(d, n)) stale(d, n, strcmp(name, "style") ? C_TREE : C_SELF); else d.version++;
    note(d, "attributes", n, textOf(vm, name), was);
}
static JsV nodeSet(Vm& vm, Args& a) {
    Elem* n = self(vm, a);
    if (!n) return UNDEF;
    Dom& d = domOf(vm);
    int what = a.callee->nat.magic;
    Text t(vm, a[0] == NUL && what != G_ID && what != G_CLASS ? of(vm.at.empty) : a[0]);
    if (!t.ok) return UNDEF;
    bool words = !n->tag || n->tag == T_COMMENT;
    switch (what) {
        case G_ID: attribute(vm, n, "id", t.c()); break;
        case G_CLASS: attribute(vm, n, "class", t.c()); break;
        case G_VALUE: case G_DATA: if (words) setData(vm, n, t.c(), t.b.len); break;
        case G_TEXT:
            if (words) { setData(vm, n, t.c(), t.b.len); break; }
            if (n == d.doc) break;
            if (n->first && n->first == n->last && !n->first->tag && t.b.len) { setData(vm, n->first, t.c(), t.b.len); break; }
            if (!empty(d, n) || !t.b.len) break;
            if (Elem* k = freshText(vm, T_NONE, t.c(), t.b.len)) insert(d, n, k, nullptr);
            break;
        case G_INNER: {
            Elem* to = n->content ? n->content : n;
            if (!empty(d, to)) break;
            Elem* f = nullptr;
            if (n->tag == T_SCRIPT || n->tag == T_STYLE) { f = fresh(vm, T_FRAGMENT, "#document-fragment"); Elem* k = f ? freshText(vm, T_NONE, t.c(), t.b.len) : nullptr; if (k) { f->first = f->last = k; k->parent = f; } }
            else f = htmlFragment(*d.p, t.c(), t.b.len);
            if (!f) return vm.thrown ? UNDEF : jsThrow(vm, E_RANGE, "not enough memory");
            insert(d, to, f, nullptr);
            break;
        }
    }
    return UNDEF;
}
enum Do { D_APPEND, D_BEFORE, D_REMOVE, D_REPLACE, D_CLONE, D_CONTAINS, D_COMPARE, D_HASKIDS, D_GONE,
    D_GETATTR, D_SETATTR, D_REMATTR, D_HASATTR, D_NAMES, D_QUERY, D_QUERYALL, D_MATCHES, D_CLOSEST, D_BYTAG, D_BYCLASS, D_BYNAME, D_BYID };
static int order(const Dom& d, const Elem* a, const Elem* b) { // bits of compareDocumentPosition
    if (a == b) return 0;
    int da = 0, db = 0;
    for (const Elem* k = parentOf(d, a); k; k = parentOf(d, k)) { if (k == b) return 10; da++; }
    for (const Elem* k = parentOf(d, b); k; k = parentOf(d, k)) { if (k == a) return 20; db++; }
    for (; da > db; da--) a = parentOf(d, a);
    for (; db > da; db--) b = parentOf(d, b);
    while (parentOf(d, a) != parentOf(d, b)) { a = parentOf(d, a); b = parentOf(d, b); }
    if (!parentOf(d, a)) return 1 | 32 | (a < b ? 4 : 2);
    for (const Elem* k = a->next; k; k = k->next) if (k == b) return 4;
    return 2;
}
static JsV nodeDo(Vm& vm, Args& a) {
    Elem* n = self(vm, a);
    if (!n) return UNDEF;
    Dom& d = domOf(vm);
    int what = a.callee->nat.magic;
    switch (what) {
        case D_APPEND: case D_BEFORE: case D_REPLACE: {
            Elem *k = nodeArg(vm, a[0]), *at = what == D_APPEND || isNullish(a[1]) ? nullptr : nodeArg(vm, a[1]);
            if (vm.thrown) return UNDEF;
            if (at && at->parent != n) return fail(vm, "NotFoundError", "the node to put it before is not in this one");
            if (what != D_REPLACE) { insert(d, n, k, at); return a[0]; }
            if (!at) return fail(vm, "NotFoundError", "there is nothing to replace");
            if (at == k) return a[1];
            Elem* next = at->next == k ? k->next : at->next;
            if (detach(d, at)) insert(d, n, k, next);
            return a[1];
        }
        case D_REMOVE: { Elem* k = nodeArg(vm, a[0]); if (!k) return UNDEF; if (k->parent != n) return fail(vm, "NotFoundError", "the node to remove is not in this one"); detach(d, k); return a[0]; }
        case D_GONE: detach(d, n); return UNDEF;
        case D_CLONE: if (n == d.doc) return NUL; return wrap(d, copyNode(vm, n, jsTrue(a[0])));
        case D_CONTAINS: { const Elem* k = elemOf(a[0]); for (; k; k = parentOf(d, k)) if (k == n) return TRUE_; return FALSE_; }
        case D_COMPARE: { Elem* k = nodeArg(vm, a[0]); return k ? ofInt(order(d, n, k)) : UNDEF; }
        case D_HASKIDS: return ofBool(firstOf(d, n) != nullptr);
        case D_QUERY: case D_QUERYALL: return search(vm, n, a[0], what == D_QUERYALL);
        case D_MATCHES: case D_CLOSEST: {
            const Selector* s = selector(vm, a[0]);
            if (!s) return UNDEF;
            g_cssScope = n;
            Elem* k = n;
            bool hit = false;
            for (; k && isElement(k->tag); k = k->parent) if ((hit = cssMatches(k, s)) || what == D_MATCHES) break;
            g_cssScope = nullptr;
            return what == D_MATCHES ? ofBool(hit) : hit ? wrap(d, k) : NUL;
        }
        case D_NAMES: { Obj* r = jsArray(vm); for (const Attr* k = n->attrs; k; k = k->next) if (*k->name != ' ' && !jsPush(vm, r, textOf(vm, k->name))) break; return of(r); }
        default: break;
    }
    Text t(vm, a[0]);
    if (!t.ok) return UNDEF;
    if (what == D_BYID) { Elem* top = n->tag == T_FRAGMENT ? n : d.p->html; for (Elem* k = top; k; k = nextNode(k, top)) if (k->id && strcmp(k->id, t.c()) == 0) return wrap(d, k); return NUL; }
    if (what == D_BYCLASS || what == D_BYNAME) return living(vm, n, what == D_BYCLASS ? LIST_CLASS : LIST_NAME, t.c());
    for (size_t i = 0; i < t.b.len; i++) t.b.data[i] = lowerChar(t.b.data[i]);
    switch (what) {
        case D_BYTAG: return living(vm, n, LIST_TAG, t.c());
        case D_GETATTR: { const char* v = attrOf(n, t.c()); return v ? textOf(vm, v) : NUL; }
        case D_HASATTR: return ofBool(attrOf(n, t.c()) != nullptr);
        case D_REMATTR: if (attrOf(n, t.c())) attribute(vm, n, t.c(), nullptr); return UNDEF;
        case D_SETATTR: {
            for (size_t i = 0; i < t.b.len; i++) if (t.b.data[i] == ' ' || t.b.data[i] == '>' || t.b.data[i] == '=' || t.b.data[i] == '/') t.b.len = 0;
            if (!t.b.len) return fail(vm, "InvalidCharacterError", "this is no name for an attribute");
            Text v(vm, a[1]);
            if (v.ok) attribute(vm, n, t.c(), v.c());
            return UNDEF;
        }
    }
    return UNDEF;
}
struct Member { char on; const char* name; uint8_t what, set; int8_t length; }; // on: n node, e element, c words, f fragment, d document, p with children (e, f and d), t template; length -1: a value; set: may be written
static const Member MEMBERS[] = {
    {'n', "parentNode", G_PARENT, 0, -1}, {'n', "parentElement", G_PARENTEL, 0, -1}, {'n', "firstChild", G_FIRST, 0, -1}, {'n', "lastChild", G_LAST, 0, -1}, {'n', "nextSibling", G_NEXT, 0, -1}, {'n', "previousSibling", G_PREV, 0, -1},
    {'n', "nodeType", G_TYPE, 0, -1}, {'n', "nodeName", G_NAME, 0, -1}, {'n', "childNodes", G_NODES, 0, -1}, {'n', "textContent", G_TEXT, 1, -1}, {'n', "nodeValue", G_VALUE, 1, -1}, {'n', "ownerDocument", G_DOC, 0, -1}, {'n', "isConnected", G_CONNECTED, 0, -1},
    {'c', "data", G_DATA, 1, -1}, {'t', "content", G_CONTENT, 0, -1},
    {'e', "tagName", G_TAG, 0, -1}, {'e', "localName", G_LOCAL, 0, -1}, {'e', "id", G_ID, 1, -1}, {'e', "className", G_CLASS, 1, -1}, {'e', "innerHTML", G_INNER, 1, -1}, {'e', "$outer", G_OUTER, 0, -1},
    {'e', "nextElementSibling", G_NEXTEL, 0, -1}, {'e', "previousElementSibling", G_PREVEL, 0, -1}, {'c', "nextElementSibling", G_NEXTEL, 0, -1}, {'c', "previousElementSibling", G_PREVEL, 0, -1},
    {'p', "firstElementChild", G_FIRSTEL, 0, -1}, {'p', "lastElementChild", G_LASTEL, 0, -1}, {'p', "childElementCount", G_COUNT, 0, -1}, {'p', "children", G_CHILDREN, 0, -1},
    {'n', "appendChild", D_APPEND, 0, 1}, {'n', "insertBefore", D_BEFORE, 0, 2}, {'n', "removeChild", D_REMOVE, 0, 1}, {'n', "replaceChild", D_REPLACE, 0, 2}, {'n', "cloneNode", D_CLONE, 0, 0}, {'n', "contains", D_CONTAINS, 0, 1},
    {'n', "compareDocumentPosition", D_COMPARE, 0, 1}, {'n', "hasChildNodes", D_HASKIDS, 0, 0}, {'e', "remove", D_GONE, 0, 0}, {'c', "remove", D_GONE, 0, 0},
    {'e', "getAttribute", D_GETATTR, 0, 1}, {'e', "setAttribute", D_SETATTR, 0, 2}, {'e', "removeAttribute", D_REMATTR, 0, 1}, {'e', "hasAttribute", D_HASATTR, 0, 1}, {'e', "getAttributeNames", D_NAMES, 0, 0},
    {'p', "querySelector", D_QUERY, 0, 1}, {'p', "querySelectorAll", D_QUERYALL, 0, 1}, {'e', "matches", D_MATCHES, 0, 1}, {'e', "webkitMatchesSelector", D_MATCHES, 0, 1}, {'e', "closest", D_CLOSEST, 0, 1},
    {'e', "getElementsByTagName", D_BYTAG, 0, 1}, {'e', "getElementsByClassName", D_BYCLASS, 0, 1}, {'d', "getElementsByTagName", D_BYTAG, 0, 1}, {'d', "getElementsByClassName", D_BYCLASS, 0, 1}, {'d', "getElementsByName", D_BYNAME, 0, 1},
    {'d', "getElementById", D_BYID, 0, 1}, {'f', "getElementById", D_BYID, 0, 1},
};

// ---------------------------------------------------------------------------
// What dom.js is given: an object with these functions
// ---------------------------------------------------------------------------
static void layout(Dom& d) { // places that are right now; not without end, scripts ask for them in loops
    if (!d.changed || d.forced > 1500) return;
    uint32_t from = d.h.clock(d.h.owner);
    d.h.layout(d.h.owner);
    d.forced += d.h.clock(d.h.owner) - from + 1;
}
static void colorText(uint32_t c, Buffer& b) {
    uint32_t a = c >> 24;
    if (a == 255) appendFormat(b, "rgb(%u, %u, %u)", c >> 16 & 255, c >> 8 & 255, c & 255); else if (!c) b.append("rgba(0, 0, 0, 0)"); else appendFormat(b, "rgba(%u, %u, %u, 0.%02u)", c >> 16 & 255, c >> 8 & 255, c & 255, a * 100 / 255);
}
// Scripts count in the pixels of the page, the layout in those of the screen.
static int toCss(const Dom& d, int v) { return d.p->zoom == 100 ? v : static_cast<int>(static_cast<int64_t>(v) * 100 / d.p->zoom); }
static int toScreen(const Dom& d, int v) { return d.p->zoom == 100 ? v : static_cast<int>(static_cast<int64_t>(v) * d.p->zoom / 100); }
static bool computed(Dom& d, Elem* n, const char* name, Buffer& b) {
    const Style& s = *n->style;
    static const char* const DISPLAYS[] = {"inline", "none", "block", "inline-block", "list-item", "flex", "inline-flex", "grid", "inline-grid", "table", "inline-table", "table-row", "table-row-group", "table-cell", "table-caption", "table-column", "contents"};
    static const char* const ALIGNS[] = {"start", "center", "end", "stretch", "space-between", "space-around", "auto", "baseline"};
    static const char* const WHITES[] = {"normal", "nowrap", "pre", "pre-wrap", "pre-line"};
    static const char* const SIDES[] = {"top", "right", "bottom", "left"};
    auto is = [&](const char* t) { return strcmp(name, t) == 0; };
    auto px = [&](int v) { appendFormat(b, "%dpx", toCss(d, v)); };
    auto len = [&](const Len& l, const char* none) { if (!l.set) b.append(none); else if (l.part && !l.px) appendFormat(b, "%d%%", l.part / 100); else px(l.px); };
    if (is("display")) b.append(DISPLAYS[s.display]);
    else if (is("visibility")) b.append(s.hidden ? "hidden" : "visible");
    else if (is("position")) b.append(s.fixed ? "fixed" : s.sticky ? "sticky" : s.position == P_STATIC ? "static" : s.position == P_RELATIVE ? "relative" : "absolute");
    else if (is("color")) colorText(s.color, b);
    else if (is("background-color")) colorText(s.background, b);
    else if (is("font-size")) px(s.fontSize);
    else if (is("font-weight")) b.append(s.face & F_BOLD ? "700" : "400");
    else if (is("font-style")) b.append(s.face & F_ITALIC ? "italic" : "normal");
    else if (is("font-family")) b.append(s.face & F_MONO ? "monospace" : "sans-serif");
    else if (is("line-height")) { if (s.lineHeight < 0) px(s.fontSize * -s.lineHeight / 256); else px(s.lineHeight); }
    else if (is("text-align")) b.append(s.align == AL_STRETCH ? "left" : ALIGNS[s.align]);
    else if (is("direction")) b.append(s.rtl ? "rtl" : "ltr");
    else if (is("white-space")) b.append(WHITES[s.white]);
    else if (is("opacity")) { char t[16]; if (s.opacity >= 256) b.append("1"); else { formatText(t, sizeof(t), "0.%03u", static_cast<unsigned>(s.opacity * 1000 / 256)); size_t n = strlen(t); while (t[n - 1] == '0') t[--n] = '\0'; b.append(n == 2 ? "0" : t); } }
    else if (is("z-index")) { if (s.zSet) appendFormat(b, "%d", s.z); else b.append("auto"); }
    else if (is("float")) b.append(s.side == 1 ? "left" : s.side ? "right" : "none");
    else if (is("overflow") || is("overflow-x") || is("overflow-y")) b.append(s.scroll ? "auto" : s.clip ? "hidden" : "visible");
    else if (is("box-sizing")) b.append(s.borderBox ? "border-box" : "content-box");
    else if (is("flex-direction")) b.append(s.column ? s.reverse ? "column-reverse" : "column" : s.reverse ? "row-reverse" : "row");
    else if (is("align-items")) b.append(s.items == AL_STRETCH ? "normal" : s.items == AL_START || s.items == AL_END ? s.items == AL_START ? "flex-start" : "flex-end" : ALIGNS[s.items]);
    else if (is("align-self")) b.append(ALIGNS[s.self]);
    else if (is("justify-content")) b.append(s.justify == AL_START ? "normal" : s.justify == AL_END ? "flex-end" : ALIGNS[s.justify]);
    else if (is("flex-grow") || is("flex-shrink")) { int v = name[5] == 'g' ? s.grow : s.shrink; if (v % 1000) appendFormat(b, "%d.%03d", v / 1000, v % 1000); else appendFormat(b, "%d", v / 1000); }
    else if (is("flex-basis")) len(s.basis, "auto");
    else if (is("flex-wrap")) b.append(s.wrap ? "wrap" : "nowrap");
    else if (is("row-gap") || is("column-gap")) len(name[0] == 'r' ? s.gapY : s.gapX, "normal");
    else if (is("border-radius") || is("border-top-left-radius")) px(s.radius);
    else if (is("container-type")) b.append(s.contains ? s.contains > 1 ? "size" : "inline-size" : "normal");
    else if (is("margin") || is("padding") || is("border-width")) {
        int base = n->parent && n->parent->boxed ? n->parent->boxW : 0, v[4];
        for (int i = 0; i < 4; i++) v[i] = name[0] == 'b' ? s.border[i] : (name[0] == 'm' ? s.margin : s.padding)[i].of(base);
        for (int i = 0, most = v[1] != v[3] ? 4 : v[0] != v[2] ? 3 : v[0] != v[1] ? 2 : 1; i < most; i++) { if (i) b.append(" "); px(v[i]); }
    }
    else if (is("order")) appendFormat(b, "%d", s.order);
    else if (is("z-index")) b.append("auto");
    else if (is("transform") || is("animation-name") || is("background-image") || is("filter") || is("content") || is("clip-path")) b.append("none");
    else if (is("transition-duration") || is("animation-duration") || is("transition-delay") || is("animation-delay")) b.append("0s");
    else if (is("pointer-events")) b.append(s.through ? "none" : "auto");
    else if (is("cursor")) b.append("auto");
    else if (is("direction")) b.append("ltr");
    else if (is("max-width")) len(s.maxWidth, "none");
    else if (is("max-height")) len(s.maxHeight, "none");
    else if (is("min-width")) len(s.minWidth, "0px");
    else if (is("min-height")) len(s.minHeight, "0px");
    else if (is("width") || is("height")) {
        bool wide = name[0] == 'w';
        if (s.display == D_NONE || s.display == D_INLINE || !boxOf(*d.p, n)) { len(wide ? s.width : s.height, "auto"); return true; }
        int v = wide ? n->boxW : n->boxH, base = n->parent && n->parent->boxed ? n->parent->boxW : 0, a = wide ? 3 : 0, c = wide ? 1 : 2;
        if (!s.borderBox) v -= s.padding[a].of(base) + s.padding[c].of(base) + s.border[a] + s.border[c];
        px(v > 0 ? v : 0);
    } else {
        int base = n->parent && n->parent->boxed ? n->parent->boxW : 0;
        for (int i = 0; i < 4; i++) {
            char t[40];
            if (is(SIDES[i])) { len(s.inset[i], "auto"); return true; }
            formatText(t, sizeof(t), "margin-%s", SIDES[i]); if (is(t)) { px(s.margin[i].of(base)); return true; }
            formatText(t, sizeof(t), "padding-%s", SIDES[i]); if (is(t)) { px(s.padding[i].of(base)); return true; }
            formatText(t, sizeof(t), "border-%s-width", SIDES[i]); if (is(t)) { px(s.border[i]); return true; }
            formatText(t, sizeof(t), "border-%s-color", SIDES[i]); if (is(t)) { colorText(s.borderColor[i], b); return true; }
            formatText(t, sizeof(t), "border-%s-style", SIDES[i]); if (is(t)) { b.append(s.borderStyle[i] ? "solid" : "none"); return true; }
        }
        if (startsWith(name, "--")) { for (const Var* v = s.vars; v; v = v->next) if (strcmp(v->name, name) == 0) { b.append(v->value); return true; } return true; }
        return false;
    }
    return true;
}
static const struct { const char* name; Native f; int length; } TOOLS[] = {
    {"install", FN { // prototypes by the letter used in MEMBERS
        for (const Member& m : MEMBERS) {
            char k[2] = {m.on, '\0'};
            for (const char* on = m.on == 'p' ? "efd" : k; *on; on++) {
                char l[2] = {*on, '\0'};
                JsV p = jsGet(vm, a[0], l);
                if (!isObj(p)) continue;
                if (m.length < 0) jsGetter(vm, objOf(p), m.name, nodeGet, m.set ? nodeSet : nullptr, m.what); else jsMethod(vm, objOf(p), m.name, nodeDo, m.length, m.what);
            }
        }
        return UNDEF;
    }, 1},
    {"proto", FN {
        Dom& d = domOf(vm);
        Text t(vm, a[0]);
        if (!t.ok || !isObj(a[1])) return UNDEF;
        const char* n = t.c();
        int tag = strcmp(n, "#text") == 0 ? T_NONE : strcmp(n, "#comment") == 0 ? T_COMMENT : strcmp(n, "#fragment") == 0 ? T_FRAGMENT : strcmp(n, "#document") == 0 ? T_DOCUMENT : n[0] == '#' ? T_OTHER : tagOf(n);
        if (tag != T_OTHER) d.protos[tag] = a[1]; else jsPut(vm, d.named, n, a[1]);
        return UNDEF;
    }, 2},
    {"document", FN { return wrap(domOf(vm), domOf(vm).doc); }, 0},
    {"html", FN { return wrap(domOf(vm), domOf(vm).p->html); }, 0},
    {"head", FN { return wrap(domOf(vm), domOf(vm).p->head); }, 0},
    {"body", FN { return wrap(domOf(vm), domOf(vm).p->body); }, 0},
    {"element", FN { Text t(vm, a[0]); return t.ok ? wrap(domOf(vm), freshElement(vm, t.c(), jsTrue(a[1]))) : UNDEF; }, 2},
    {"text", FN { Text t(vm, a[0]); return t.ok ? wrap(domOf(vm), freshText(vm, T_NONE, t.c(), t.b.len)) : UNDEF; }, 1},
    {"comment", FN { Text t(vm, a[0]); return t.ok ? wrap(domOf(vm), freshText(vm, T_COMMENT, t.c(), t.b.len)) : UNDEF; }, 1},
    {"fragment", FN { return wrap(domOf(vm), fresh(vm, T_FRAGMENT, "#document-fragment")); }, 0},
    {"parse", FN { // text, scripts run
        Text t(vm, a[0]);
        if (!t.ok) return UNDEF;
        Elem* f = htmlFragment(*domOf(vm).p, t.c(), t.b.len);
        if (!f) return jsThrow(vm, E_RANGE, "not enough memory");
        if (jsTrue(a[1])) for (Elem* n = f->first; n; n = nextNode(n, f)) n->begun = false;
        return wrap(domOf(vm), f);
    }, 2},
    {"bag", FN { // a place for what dom.js keeps about a node; undefined for anything else
        if (!elemOf(a[0])) return UNDEF;
        Obj* o = objOf(a[0]);
        if (!isObj(o->host.v)) o->host.v = of(jsObject(vm, nullptr));
        return o->host.v;
    }, 1},
    {"begun", FN { (void)vm; Elem* n = elemOf(a[0]); if (!n) return TRUE_; bool was = n->begun; if (a[1] != UNDEF) n->begun = jsTrue(a[1]); return ofBool(was); }, 2},
    {"svg", FN { (void)vm; Elem* n = elemOf(a[0]); return ofBool(n && n->svg); }, 1},
    {"shadow", FN { // a tree of its own that is shown in place of what the element contains
        Elem* n = nodeArg(vm, a[0]);
        Elem* s = n ? fresh(vm, T_FRAGMENT, "#document-fragment") : nullptr;
        if (!s || !attachShadow(*domOf(vm).p, n, s)) return UNDEF;
        if (inPage(domOf(vm), n)) touch(domOf(vm));
        return wrap(domOf(vm), s);
    }, 1},
    {"shadowOf", FN { Elem* n = elemOf(a[0]); return n && isHost(n) ? wrap(domOf(vm), n->shadow) : NUL; }, 1}, // that the page was written with
    {"slots", FN { // those that show something else than before
        Dom& d = domOf(vm);
        if (!d.p->slotted.n) return NUL;
        Obj* r = jsArray(vm);
        for (int i = 0; i < d.p->slotted.n; i++) jsPush(vm, r, wrap(d, d.p->slotted.at[i]));
        d.p->slotted.n = 0;
        return of(r);
    }, 0},
    {"dashed", FN { // the elements in it that a page may have made its own; none when the second node lies in a template
        Dom& d = domOf(vm);
        Elem* n = elemOf(a[0]);
        Obj* r = jsArray(vm, 0);
        for (Elem* k = elemOf(a[1]); k; k = k->parent) if (k->tag == T_FRAGMENT && k->parent) return of(r);
        for (Elem* k = n; k; k = nextNode(k, n)) if (isElement(k->tag) && k->name) for (const char* c = k->name; *c; c++) if (*c == '-') { jsPush(vm, r, wrap(d, k)); break; }
        return of(r);
    }, 2},
    {"digest", FN {
        Dom& d = domOf(vm);
        Text t(vm, a[0]);
        size_t n = 0;
        const uint8_t* p = jsBytes(a[1], &n);
        uint8_t out[64];
        int size = 0;
        return t.ok && d.h.digest(t.c(), p, p ? n : 0, out, &size) ? jsUint8(vm, out, static_cast<size_t>(size)) : NUL;
    }, 2},
    {"secret", FN { // what, hash, undo, key, iv, data, extra, n, size
        Dom& d = domOf(vm);
        Text t(vm, a[0]), h(vm, a[1]);
        Buffer in[4], out;
        for (int i = 0; i < 4; i++) { size_t n = 0; const uint8_t* p = jsBytes(a[static_cast<uint32_t>(3 + i)], &n); in[i].limit = 64u << 20; if (p) in[i].append(p, n); }
        out.limit = 65u << 20;
        bool ok = t.ok && h.ok && d.h.secret && d.h.secret(t.c(), h.c(), jsTrue(a[2]), in[0], in[1], in[2], in[3], static_cast<uint32_t>(jsInt32(vm, a[7])), static_cast<uint32_t>(jsInt32(vm, a[8])), &out);
        JsV r = ok ? jsUint8(vm, reinterpret_cast<const uint8_t*>(out.data), out.len) : NUL;
        for (Buffer& b : in) { if (b.data) memset(b.data, 0, b.len); b.release(); }
        out.release();
        return r;
    }, 9},
    {"watch", FN { domOf(vm).watching = jsTrue(a[0]); return UNDEF; }, 1},
    {"custom", FN { domOf(vm).custom = jsTrue(a[0]); return UNDEF; }, 1},
    {"touch", FN { domOf(vm).p->sheetsStale = true; touch(domOf(vm)); return UNDEF; }, 0},
    {"box", FN { // [x, y, width, height] on the page, or null
        Dom& d = domOf(vm);
        Elem* n = nodeArg(vm, a[0]);
        if (!n || !inPage(d, n)) return NUL;
        layout(d);
        if (!n->style || n->style->display == D_NONE || !boxOf(*d.p, n)) return NUL;
        Obj* r = jsArray(vm, 4);
        const int box[4] = {n->left, n->top, n->boxW, n->boxH};
        for (int v : box) jsPush(vm, r, ofInt(toCss(d, v)));
        return of(r);
    }, 1},
    {"computed", FN {
        Dom& d = domOf(vm);
        Elem* n = nodeArg(vm, a[0]);
        Text t(vm, a[1]);
        if (!n || !t.ok || !inPage(d, n) || !isElement(n->tag)) return of(vm.at.empty);
        layout(d);
        if (!n->style) return of(vm.at.empty);
        Buffer b;
        computed(d, n, t.c(), b);
        JsV r = textOf(vm, b.text(), b.len);
        b.release();
        return r;
    }, 2},
    {"agent", FN { return textOf(vm, browserAgent(), strlen(browserAgent())); }, 0},
    {"view", FN {
        Dom& d = domOf(vm);
        if (jsTrue(a[0])) layout(d);
        int v[7] = {};
        d.h.view(d.h.owner, v);
        Obj* r = jsArray(vm, 7);
        for (int i : v) jsPush(vm, r, ofInt(i));
        return of(r);
    }, 1},
    {"scroll", FN { Dom& d = domOf(vm); layout(d); d.h.scroll(d.h.owner, jsInt32(vm, a[0]), jsInt32(vm, a[1])); return UNDEF; }, 2},
    {"at", FN { // the uppermost element at a place of the page
        Dom& d = domOf(vm);
        layout(d);
        int x = toScreen(d, jsInt32(vm, a[0])), y = toScreen(d, jsInt32(vm, a[1]));
        Elem* n = itemAt(*d.p, x, y);
        while (n && !isElement(n->tag)) n = n->parent;
        for (const Elem* s = n; s; ) { while (s->parent) s = s->parent; Elem* h = treeOf(s); if (!h) break; s = n = h; } // the page does not see into shadow trees
        return wrap(d, n);
    }, 2},
    {"field", FN { // node, what: 0 text, 1 checked, 2 chosen, 3 cursor[, new value]
        Dom& d = domOf(vm);
        Elem* n = nodeArg(vm, a[0]);
        Field* f = n ? fieldOf(*d.p, n) : nullptr;
        if (!f) return UNDEF;
        int what = jsInt32(vm, a[1]);
        if (a.n < 3) {
            if (what == 1) return ofBool(f->checked);
            if (what == 2) return ofInt(f->chosen == 0xFFFF ? -1 : f->chosen);
            if (what == 3) return ofInt(f->cursor);
            const char* v = f->changed ? nullptr : attrOf(n, LONG_VALUE) ? attrOf(n, LONG_VALUE) : n->tag == T_TEXTAREA ? n->first && !n->first->tag ? n->first->text : "" : attrOf(n, "value");
            return v ? textOf(vm, v) : textOf(vm, f->text, f->len);
        }
        if (what == 1) { bool on = jsTrue(a[2]); if (f->checked != on) { f->checked = on; if (inPage(d, n)) stale(d, n, C_TREE); } }
        else if (what == 2) { f->chosen = static_cast<uint16_t>(jsInt32(vm, a[2])); f->changed = true; if (inPage(d, n)) touch(d); }
        else if (what == 3) { int c = jsInt32(vm, a[2]); f->cursor = static_cast<uint16_t>(c < 0 ? 0 : c > f->len ? f->len : c); }
        else {
            Text t(vm, a[2]);
            if (!t.ok) return UNDEF;
            if (t.b.len >= sizeof(f->text)) { putAttr(*d.p, n, LONG_VALUE, t.c()); f->changed = false; } else f->changed = true;
            copyText(f->text, sizeof(f->text), t.c());
            f->len = f->cursor = static_cast<uint16_t>(strlen(f->text));
            if (inPage(d, n)) touch(d);
        }
        return UNDEF;
    }, 3},
    {"send", FN { // id, kind, url, method, headers, body, cookies
        Dom& d = domOf(vm);
        Text url(vm, a[2]), method(vm, a[3]), head(vm, a[4]);
        if (vm.thrown) return FALSE_;
        DomAsk q = {static_cast<uint32_t>(jsInt32(vm, a[0])), url.c(), method.c(), head.c(), nullptr, 0, jsTrue(a[1]) ? 's' : 'f', jsTrue(a[6])};
        q.body = jsBytes(a[5], &q.bodyLen);
        if (!q.body) q.bodyLen = 0;
        return ofBool(d.h.send(d.h.owner, q));
    }, 7},
    {"cancel", FN { Dom& d = domOf(vm); d.h.cancel(d.h.owner, static_cast<uint32_t>(jsInt32(vm, a[0]))); return UNDEF; }, 1},
    {"line", FN { // id, what, text, bytes, code
        Dom& d = domOf(vm);
        Text what(vm, a[1]), t(vm, a[2] == UNDEF ? of(vm.at.empty) : a[2]);
        if (vm.thrown || !d.h.line) return ofInt(0);
        size_t n = 0;
        const uint8_t* p = jsBytes(a[3], &n);
        return ofInt(d.h.line(d.h.owner, static_cast<uint32_t>(jsInt32(vm, a[0])), what.c()[0], t.c(), p, p ? n : 0, jsInt32(vm, a[4])));
    }, 5},
    {"go", FN { Dom& d = domOf(vm); Text t(vm, a[1]); if (t.ok) d.h.go(d.h.owner, static_cast<DomGo>(jsInt32(vm, a[0])), t.c(), jsInt32(vm, a[2])); return UNDEF; }, 3},
    {"cookie", FN {
        Dom& d = domOf(vm);
        if (a[0] != UNDEF) { Text t(vm, a[0]); if (t.ok) d.h.cookie(d.h.owner, t.c(), nullptr); return UNDEF; }
        Buffer b;
        d.h.cookie(d.h.owner, nullptr, &b);
        JsV r = textOf(vm, b.text(), b.len);
        b.release();
        return r;
    }, 1},
    {"store", FN {
        Dom& d = domOf(vm);
        Text k(vm, a[1]), v(vm, a[2]);
        if (vm.thrown) return UNDEF;
        Buffer b;
        bool ok = d.h.store(d.h.owner, jsInt32(vm, a[0]), k.c(), v.c(), &b);
        JsV r = (jsInt32(vm, a[0]) & 7) == 1 ? ofBool(ok) : ok ? textOf(vm, b.text(), b.len) : NUL;
        b.release();
        return r;
    }, 3},
    {"focus", FN { Dom& d = domOf(vm); d.h.focus(d.h.owner, elemOf(a[0])); return UNDEF; }, 1},
    {"submit", FN { Dom& d = domOf(vm); if (Elem* f = elemOf(a[0])) d.h.submit(d.h.owner, f, elemOf(a[1])); return UNDEF; }, 2},
    {"activate", FN { Dom& d = domOf(vm); if (Elem* n = elemOf(a[0])) d.h.activate(d.h.owner, n); return UNDEF; }, 1},
    {"title", FN { Dom& d = domOf(vm); Text t(vm, a[0]); if (t.ok) d.h.title(d.h.owner, t.c()); return UNDEF; }, 1},
    {"log", FN { Dom& d = domOf(vm); Text k(vm, a[0]), t(vm, a[1]); if (!vm.thrown) d.h.log(d.h.owner, k.c()[0], t.c()); return UNDEF; }, 2},
    {"look", FN { Buffer b; look(vm, a[0], b, 0); JsV r = textOf(vm, b.text(), b.len); b.release(); return r; }, 1},
    {"show", FN { Buffer b; jsText(vm, a[0], b); JsV r = textOf(vm, b.text(), b.len); b.release(); return r; }, 1},
    {"clock", FN { Dom& d = domOf(vm); return ofDouble(d.h.clock(d.h.owner)); }, 0},
    {"wake", FN { Dom& d = domOf(vm); double t = jsNumber(vm, a[0]); d.waits = t >= 0; d.due = d.waits ? static_cast<uint32_t>(t) : 0; return UNDEF; }, 1},
    {"random", FN { Dom& d = domOf(vm); size_t n; uint8_t* p = jsBytes(a[0], &n); if (p) d.h.random(p, static_cast<uint32_t>(n)); return a[0]; }, 1},
    {"bytes", FN { Text t(vm, a[0]); return t.ok ? jsUint8(vm, t.c(), t.b.len) : UNDEF; }, 1},
    {"string", FN { // bytes to text; second: a charset
        size_t n = 0;
        const uint8_t* p = jsBytes(a[0], &n);
        if (!p) return of(vm.at.empty);
        Text set(vm, a[1] == UNDEF ? of(vm.at.empty) : a[1]);
        if (n >= 3 && p[0] == 0xEF && p[1] == 0xBB && p[2] == 0xBF) { p += 3; n -= 3; }
        if (!set.b.len || findText(set.c(), "utf-8") || findText(set.c(), "UTF-8")) return textOf(vm, reinterpret_cast<const char*>(p), n);
        Buffer in, out;
        in.append(p, n);
        toUtf8(in, set.c(), out);
        JsV r = textOf(vm, out.text(), out.len);
        in.release(); out.release();
        return r;
    }, 2},
    {"latin", FN { // bytes to a string of the same numbers, or back
        size_t n = 0;
        if (const uint8_t* p = jsBytes(a[0], &n)) return of(jsNarrow(vm, reinterpret_cast<const char*>(p), n));
        const Str* s = jsFlat(vm, jsString(vm, a[0]));
        if (vm.thrown) return UNDEF;
        JsV r = jsUint8(vm, nullptr, s->n);
        uint8_t* p = vm.thrown ? nullptr : jsBytes(r, &n);
        for (uint32_t i = 0; p && i < s->n; i++) { if (s->at(i) > 255) return NUL; p[i] = static_cast<uint8_t>(s->at(i)); }
        return r;
    }, 1},
    {"run", FN { // text or bytes, address, line
        Text url(vm, a[1]);
        size_t n = 0;
        const uint8_t* p = jsBytes(a[0], &n);
        if (p) return jsRun(vm, reinterpret_cast<const char*>(p), n, url.c(), static_cast<uint32_t>(jsInt32(vm, a[2])), FN_SCRIPT);
        Text t(vm, a[0]);
        return vm.thrown ? UNDEF : jsRun(vm, t.c(), t.b.len, url.c(), static_cast<uint32_t>(jsInt32(vm, a[2])), FN_SCRIPT);
    }, 3},
    {"module", FN {
        Text url(vm, a[1]);
        size_t n = 0;
        const uint8_t* p = jsBytes(a[0], &n);
        Buffer t;
        if (!p) { addText(vm, a[0], t); p = reinterpret_cast<const uint8_t*>(t.text()); n = t.len; }
        Obj* m = vm.thrown ? nullptr : jsModule(vm, reinterpret_cast<const char*>(p), n, url.c());
        t.release();
        return m ? of(m) : UNDEF;
    }, 2},
    {"play", FN { // node, what, more: see `film` in 4_window.js
        Dom& d = domOf(vm);
        int what = jsInt32(vm, a[1]);
        if (what == 0) { Text t(vm, a[2]); return ofBool(t.ok && playerKnows(t.c(), !jsInt32(vm, a[3]))); }
        Elem* n = elemOf(a[0]);
        Player* p = n ? playerOf(*d.p, n) : nullptr;
        if (!p) return UNDEF;
        auto time = [&](int i) { double v = jsNumber(vm, a[i]) * 1e6; return v != v ? static_cast<int64_t>(0) : v > 9e18 ? FOREVER : v < -9e18 ? -FOREVER : static_cast<int64_t>(v); };
        auto seconds = [](int64_t t) { return ofDouble(t == FOREVER ? __builtin_inf() : static_cast<double>(t) / 1e6); };
        switch (what) {
            case 1: { // how it stands
                Obj* r = jsArray(vm, 16);
                const JsV is[16] = {ofInt(p->ready), ofBool(p->paused), ofBool(p->ended), ofBool(p->seeking), p->duration < 0 ? ofDouble(__builtin_nan("")) : seconds(p->duration), seconds(p->time), ofInt(p->code), p->problem ? textOf(vm, p->problem) : NUL, ofInt(p->w), ofInt(p->h), ofDouble(p->volume / 256.0), ofBool(p->muted), ofDouble(p->rate / 1000.0), ofInt(p->shown), ofInt(p->lost), ofBool(p->url && !p->whole)};
                for (JsV v : is) jsPush(vm, r, v);
                return of(r);
            }
            case 2: { // another source: an address, or null for what scripts will bring
                bool paused = p->paused;
                playerReset(*p);
                p->paused = paused;
                if (a[2] == NUL) { p->stream = true; return UNDEF; }
                Text t(vm, a[2]);
                size_t k = t.ok ? strlen(t.c()) : 0;
                if (k && (p->url = static_cast<char*>(kmallocAny(k + 1)))) memcpy(p->url, t.c(), k + 1);
                return UNDEF;
            }
            case 3: if (!p->muted && !d.p->acted) return FALSE_; playerPlay(*p); return TRUE_;
            case 4: playerPause(*p); return UNDEF;
            case 5: playerSeek(*p, time(2)); return UNDEF;
            case 6: p->volume = static_cast<int>(jsNumber(vm, a[2]) * 256 + 0.5); return UNDEF;
            case 7: p->muted = jsTrue(a[2]); if (!p->muted && !d.p->acted) playerPause(*p); return UNDEF;
            case 8: { double r = jsNumber(vm, a[2]); p->rate = r > 0.05 && r <= 16 ? static_cast<int>(r * 1000) : 1000; return UNDEF; }
            case 9: return ofInt(playerFeed(*p));
            case 17: { Obj* r = jsArray(vm); int k = p->eventCount; p->eventCount = 0; const char* list[48]; memcpy(list, p->events, sizeof(list)); for (int i = 0; i < k; i++) jsPush(vm, r, textOf(vm, list[i])); return of(r); }
            case 18: p->loop = jsTrue(a[2]); return UNDEF;
            case 19: if (p->duration != time(2)) { p->duration = time(2); if (p->eventCount < 48) p->events[p->eventCount++] = "durationchange"; } return UNDEF;
            case 20: playerEnd(*p, jsTrue(a[2])); return UNDEF;
            case 21: { List<int64_t> l; int f = jsInt32(vm, a[2]); playerRanges(*p, f >= 0 && f < 4 && p->feeds[f].used ? f : -1, l); Obj* r = jsArray(vm); for (int i = 0; i < l.n; i++) jsPush(vm, r, seconds(l.at[i])); l.release(); return of(r); }
            case 22: { size_t k = 0; const uint8_t* b = jsBytes(a[2], &k); if (b) { playerReset(*p); p->paused = true; if (!p->own.append(b, k)) return UNDEF; playerFile(*p, reinterpret_cast<const uint8_t*>(p->own.data), p->own.len, true); } return UNDEF; } // a file that scripts hold
        }
        int f = jsInt32(vm, a[2]);
        if (f < 0 || f > 3 || !p->feeds[f].used || p->feeds[f].file) return UNDEF;
        switch (what) {
            case 10: { size_t k = 0; const uint8_t* b = jsBytes(a[3], &k); return ofInt(b ? playerAppend(*p, f, b, k) : 0); }
            case 11: playerRemove(*p, f, time(3), time(4)); return UNDEF;
            case 12: playerAbort(*p, f); return UNDEF;
            case 13: { Feed& q = p->feeds[f]; q.offset = time(3); q.from = time(4); q.to = time(5); q.sequence = jsTrue(a[6]); return UNDEF; }
        }
        return UNDEF;
    }, 7},
    {"full", FN { Dom& d = domOf(vm); d.p->filling = elemOf(a[0]); d.h.fill(d.h.owner, d.p->filling); return UNDEF; }, 1},
    {"requests", FN { if (!isClass(a[0], O_NAMESPACE)) return UNDEF; Buffer b; jsModuleRequests(vm, objOf(a[0]), b); Obj* r = jsArray(vm); for (size_t i = 0; i < b.len; i += sizeof(JsV)) { JsV v; memcpy(&v, b.data + i, sizeof(v)); jsPush(vm, r, v); } b.release(); return of(r); }, 1},
    {"link", FN { if (isClass(a[0], O_NAMESPACE) && isClass(a[2], O_NAMESPACE)) jsModuleLink(vm, objOf(a[0]), a[1], objOf(a[2])); return UNDEF; }, 3},
    {"runModule", FN { return isClass(a[0], O_NAMESPACE) ? jsModuleRun(vm, objOf(a[0])) : UNDEF; }, 1},
    {"frame", FN {
        Dom& d = domOf(vm);
        Elem* n = elemOf(a[0]);
        if (!n || !d.h.frame) return ofInt(0);
        if (!isStr(a[1])) return ofInt(d.h.frame(d.h.owner, n, nullptr));
        Text t(vm, a[1]);
        return ofInt(t.ok ? d.h.frame(d.h.owner, n, t.c()) : 0);
    }, 2},
    {"post", FN { Dom& d = domOf(vm); Text t(vm, a[1]), o(vm, a[2]), p(vm, a[3]); if (!vm.thrown && d.h.post) d.h.post(d.h.owner, jsInt32(vm, a[0]), t.c(), t.b.len, o.c(), p.c()); return UNDEF; }, 4},
    {"kin", FN { // [parent, top, name, the numbers of its frames]
        Dom& d = domOf(vm);
        int up = 0, top = 0;
        char name[128] = "";
        List<int> kids;
        if (!d.h.kin || !d.h.kin(d.h.owner, jsInt32(vm, a[0]), &up, &top, name, kids)) { kids.release(); return NUL; }
        Obj *r = jsArray(vm, 4), *k = jsArray(vm);
        jsPush(vm, r, ofInt(up)); jsPush(vm, r, ofInt(top)); jsPush(vm, r, textOf(vm, name)); jsPush(vm, r, of(k));
        for (int i = 0; i < kids.n; i++) jsPush(vm, k, ofInt(kids.at[i]));
        kids.release();
        return of(r);
    }, 1},
    {"goFar", FN { Dom& d = domOf(vm); Text t(vm, a[1]); if (t.ok && d.h.goFar) d.h.goFar(d.h.owner, jsInt32(vm, a[0]), t.c(), jsTrue(a[2])); return UNDEF; }, 3},
    {"media", FN { Dom& d = domOf(vm); Text t(vm, a[0]); return ofBool(t.ok && mediaMatches(*d.p, t.c(), t.b.len)); }, 1},
    {"color", FN { Text t(vm, a[0]); uint32_t c = 0; return t.ok && cssColor(t.c(), t.b.len, 0xFF000000, &c) ? ofDouble(c) : NUL; }, 1},
    {"width", FN { Text t(vm, a[0]); return t.ok ? ofInt(textWidth(t.c(), t.b.len, jsInt32(vm, a[1]), jsInt32(vm, a[2]))) : UNDEF; }, 3},
    {"wasm", wasmTool, 5},
    {"ink", FN { // the pixels of a board, width, height, what to draw there as SVG
        size_t n = 0;
        const int w = jsInt32(vm, a[1]), h = jsInt32(vm, a[2]);
        uint8_t* px = jsBytes(a[0], &n);
        Text t(vm, a[3]);
        if (t.ok && px && w > 0 && h > 0 && static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * 4 <= n) svgFile(reinterpret_cast<const uint8_t*>(t.c()), t.b.len, w, h, reinterpret_cast<uint32_t*>(px));
        return UNDEF;
    }, 4},
    {"show", FN { // a <canvas>, its pixels, width, height
        Dom& d = domOf(vm);
        Elem* e = elemOf(a[0]);
        size_t n = 0;
        const int w = jsInt32(vm, a[2]), h = jsInt32(vm, a[3]);
        const uint8_t* from = jsBytes(a[1], &n);
        const size_t all = w > 0 && h > 0 ? static_cast<size_t>(w) * static_cast<size_t>(h) : 0;
        if (!e || e->tag != T_CANVAS || !from || !all || w > 100000 || h > 100000 || all > n / 4) return UNDEF;
        if (!e->image || e->image->w != w || e->image->h != h) {
            Picture32* q = static_cast<Picture32*>(kmallocAny(sizeof(Picture32)));
            uint32_t* px = static_cast<uint32_t*>(kmallocAny(all * 4));
            Elem** slot = q && px && !e->image ? d.p->boards.add() : nullptr;
            if (!q || !px || (!e->image && !slot)) { kfree(q); kfree(px); return UNDEF; }
            if (slot) *slot = e;
            freeImage(e->image);
            *q = Picture32();
            q->px = px; q->w = q->ownW = w; q->h = q->ownH = h; q->clear = true;
            e->image = q;
        }
        const uint32_t* s = reinterpret_cast<const uint32_t*>(from);
        for (size_t i = 0; i < all; i++) { // back to plain colours
            uint32_t v = s[i], k = v >> 24, r = k << 24;
            if (k && k != 255) { for (int c = 0; c < 24; c += 8) { uint32_t x = ((v >> c & 255) * 255 + k / 2) / k; r |= (x > 255 ? 255 : x) << c; } v = r; }
            e->image->px[i] = v;
        }
        d.p->inked = true;
        return UNDEF;
    }, 4},
    {"stamp", FN { // pixels, width, height, picture or bytes, numbers: see stamped()
        size_t n = 0, m = 0, l = 0;
        const int w = jsInt32(vm, a[1]), h = jsInt32(vm, a[2]);
        uint32_t* to = reinterpret_cast<uint32_t*>(jsBytes(a[0], &n));
        const double* q = reinterpret_cast<const double*>(jsBytes(a[4], &l));
        if (!to || !q || l < 20 * sizeof(double) || w <= 0 || h <= 0 || static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * 4 > n) return UNDEF;
        const Elem* e = elemOf(a[3]);
        const bool raw = q[19] != 0, plain = e != nullptr;
        const uint32_t* from = e ? (e->image ? e->image->px : nullptr) : reinterpret_cast<const uint32_t*>(jsBytes(a[3], &m));
        auto whole = [](double v) { return v >= 0 && v < 100000 ? static_cast<int>(v) : 0; };
        const int fw = e && e->image ? e->image->w : whole(q[12]), fh = e && e->image ? e->image->h : whole(q[13]), y1 = whole(q[18]), x1 = whole(q[17]);
        if (!from || fw < 1 || fh < 1 || (!e && static_cast<uint64_t>(fw) * static_cast<uint64_t>(fh) * 4 > m)) return UNDEF;
        const double kx = fw / q[10], ky = fh / q[11];
        auto size = [](double v) { return v < 0 ? -v : v; };
        const double step = (size(q[0]) + size(q[2])) * size(kx);
        const int part = raw || !(step > 1.5) ? 1 : step > 3 ? 4 : 2; // each way, so that small copies look right
        const uint32_t alpha = static_cast<uint32_t>(q[14] >= 0 && q[14] <= 1 ? q[14] * 256 : 256);
        for (int y = whole(q[16]); y < y1 && y < h; y++) {
            if ((y & 31) == 0) interruptRequested();
            for (int x = whole(q[15]); x < x1 && x < w; x++) {
                uint32_t sum[4] = {};
                for (int i = 0; i < part * part; i++) {
                    const double px = x + (i % part + 0.5) / part, py = y + (i / part + 0.5) / part;
                    const double u = q[0] * px + q[2] * py + q[4], v = q[1] * px + q[3] * py + q[5];
                    if (!(u >= 0 && v >= 0 && u < q[8] && v < q[9])) continue;
                    const double fx = (u + q[6]) * kx, fy = (v + q[7]) * ky;
                    if (!(fx >= 0 && fy >= 0 && fx < fw && fy < fh)) continue;
                    uint32_t c = from[static_cast<size_t>(fy) * static_cast<size_t>(fw) + static_cast<size_t>(fx)];
                    if (raw) c = (c & 0xFF00FF00) | (c & 255) << 16 | (c >> 16 & 255);
                    const uint32_t k = raw || plain ? c >> 24 : 255;
                    for (int j = 0; j < 3; j++) sum[j] += (c >> j * 8 & 255) * k / 255;
                    sum[3] += c >> 24;
                }
                uint32_t out = 0;
                for (int j = 0; j < 4; j++) out |= (sum[j] / static_cast<uint32_t>(part * part) * alpha >> 8) << j * 8;
                uint32_t& t = to[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)];
                if (raw || out >> 24 == 255) { t = out; continue; }
                const uint32_t rest = 255 - (out >> 24);
                uint32_t r = 0;
                for (int j = 0; j < 32; j += 8) { uint32_t c = (out >> j & 255) + (t >> j & 255) * rest / 255; r |= (c > 255 ? 255 : c) << j; }
                t = r;
            }
        }
        return UNDEF;
    }, 5},
    {"picture", FN { Elem* n = elemOf(a[0]); if (!n) return UNDEF; Obj* r = jsArray(vm, 3); const int is[3] = {static_cast<int>(n->loads), n->image ? n->image->ownW : 0, n->image ? n->image->ownH : 0}; for (int v : is) jsPush(vm, r, ofInt(v)); return of(r); }, 1},
};

// ---------------------------------------------------------------------------
// From outside
// ---------------------------------------------------------------------------
static void report(Dom& d) { // the waiting exception
    Vm& vm = *d.vm;
    if (vm.killed) {
        vm.killed = vm.thrown = false;
        d.dead = true;
        d.waits = false;
        d.h.log(d.h.owner, 's', "The scripts of this page were stopped");
        return;
    }
    JsV e = jsTake(vm);
    hook(d, H_REPORT, &e, 1);
    if (vm.killed) report(d); else if (vm.thrown) jsTake(vm);
}
struct Turn { // one entry into the scripts
    Dom& d;
    bool first;
    explicit Turn(Dom& x) : d(x), first(!x.inside++) { if (first) { d.forced = 0; } }
    ~Turn() {
        if (first && !d.dead) {
            if (d.vm->thrown) report(d);
            if (!d.dead) jsJobs(*d.vm);
            if (d.vm->killed || d.vm->thrown) report(d);
        }
        d.inside--;
    }
};
static bool domTick(Vm& vm) { Dom& d = domOf(vm); return d.h.tick(d.h.owner); }
static void unhandled(Vm& vm, JsV e) { Dom& d = domOf(vm); JsV v[2] = {e, TRUE_}; hook(d, H_REPORT, v, 2); }
static JsV byName(Vm& vm, JsV name) {
    Dom& d = domOf(vm);
    int nth = isInt(name) ? jsInt32(vm, name) : -1;
    if (!isStr(name) && nth < 0) return UNDEF;
    Text t(vm, name);
    if (nth < 0 && t.ok && *t.c() >= '0' && *t.c() <= '9') { uint32_t v = 0; if (parseNumber(t.c(), &v, 10000)) nth = static_cast<int>(v); }
    if (t.ok && *t.c()) for (Elem* k = d.p->html; k; k = nextNode(k, d.p->html)) if (k->tag == T_IFRAME) { // window.frames["name"], window[0]
        const char* own = attrOf(k, "name");
        if (nth >= 0 ? nth-- == 0 : own && strcmp(own, t.c()) == 0) return jsGet(vm, wrap(d, k), "contentWindow");
    }
    if (t.ok && *t.c()) for (Elem* k = d.p->html; k; k = nextNode(k, d.p->html)) if (k->id && strcmp(k->id, t.c()) == 0) return wrap(d, k);
    return UNDEF;
}
static JsV importing(Vm& vm, Source* from, JsV address) { JsV v[2] = {textOf(vm, from && from->url ? from->url : ""), address}; return jsCall(vm, jsGet(vm, domOf(vm).named, "import"), UNDEF, v, 2); }

__attribute__((noinline)) static bool setUp(Dom& d) {
    Vm& vm = *d.vm;
    vm.stackTop = reinterpret_cast<uintptr_t>(__builtin_frame_address(0)) + 64;
    d.inside++; // no turn of the page's own yet
    vm.host = &d;
    for (JsV& v : d.hooks) v = UNDEF;
    for (JsV& v : d.protos) v = UNDEF;
    d.named = d.listening = UNDEF;
    vm.mark = markAll; g_now = d.h.now; vm.now = [] { return static_cast<double>(g_now()); }; vm.tick = domTick; vm.import = importing; vm.missing = byName; vm.unhandled = unhandled;
    d.named = of(jsObject(vm, nullptr));
    d.listening = of(jsObject(vm, nullptr));
    Obj* tools = jsObject(vm);
    for (const auto& t : TOOLS) jsMethod(vm, tools, t.name, t.f, t.length);
    jsPut(vm, of(tools), "named", d.named);
    jsPut(vm, of(tools), "listening", d.listening);
    jsPut(vm, of(tools), "url", textOf(vm, d.url));
    Obj* me = jsArray(vm, 5);
    const JsV is[5] = {ofInt(d.h.id), ofInt(d.h.parent), ofInt(d.h.top), textOf(vm, d.h.name ? d.h.name : ""), textOf(vm, d.h.referrer ? d.h.referrer : "")};
    for (JsV v : is) jsPush(vm, me, v);
    jsPut(vm, of(tools), "me", of(me));
    JsV make = jsRun(vm, g_domScript, strlen(g_domScript), "browser:dom", 1, FN_EVAL);
    JsV arg = of(tools), got = vm.thrown ? UNDEF : jsCall(vm, make, UNDEF, &arg, 1);
    if (!vm.thrown && isClass(got, O_ARRAY)) for (uint32_t i = 0; i < HOOKS && i < objOf(got)->elemN; i++) d.hooks[i] = objOf(got)->elems[i];
    d.inside--;
    if (!vm.thrown && callable(d.hooks[HOOKS - 1])) return true;
    Buffer b;
    JsV e = jsTake(vm);
    JsV stack = isObj(e) ? jsGet(vm, e, "stack") : UNDEF;
    jsText(vm, e, b); b.append(" "); jsText(vm, stack, b);
    d.h.log(d.h.owner, 'e', b.text());
    b.release();
    return false;
}
Dom* domCreate(Page& p, const DomHost& h, const char* url, size_t memory) {
    if (!p.html) return nullptr;
    Dom* d = static_cast<Dom*>(kmallocAny(sizeof(Dom)));
    if (!d) return nullptr;
    Dom none = {};
    memcpy(static_cast<void*>(d), static_cast<const void*>(&none), sizeof(Dom));
    d->p = &p;
    d->h = h;
    d->url = p.arena.copy(url, strlen(url));
    d->doc = p.arena.make<Elem>();
    d->vm = d->doc && d->url ? jsCreate(memory) : nullptr;
    if (!d->vm) { kfree(d); return nullptr; }
    d->doc->tag = T_DOCUMENT;
    d->doc->name = "#document";
    if (!setUp(*d)) domDestroy(d);
    return d;
}
void domDestroy(Dom*& d) {
    if (!d) return;
    jsDestroy(d->vm);
    wasmDestroy(d->wasm);
    for (int i = 0; i < d->nodes.n; i++) {} // their nodes go with the page
    d->nodes.release();
    d->selectors.release();
    memset(static_cast<void*>(d), 0, sizeof(*d));
    kfree(d);
    d = nullptr;
}
static JsV ask(Dom& d, Hook h, JsV* v, int n) { return d.vm->thrown ? UNDEF : hook(d, h, v, n); }
// All values of the function that says ENTER lie below its own frame address.
#define ENTER(otherwise) if (d.dead) return otherwise; if (!d.inside) d.vm->stackTop = reinterpret_cast<uintptr_t>(__builtin_frame_address(0)) + 64; Turn turn(d); Vm& vm = *d.vm; (void)vm

void domStart(Dom& d) { d.changed = true; ENTER(); ask(d, H_START, nullptr, 0); }
void domStep(Dom& d) { ENTER(); if (!d.waits || static_cast<int32_t>(d.h.clock(d.h.owner) - d.due) < 0) return; d.waits = false; ask(d, H_DUE, nullptr, 0); }
int domWait(const Dom& d) { if (d.dead || !d.waits) return -1; int32_t left = static_cast<int32_t>(d.due - d.h.clock(d.h.owner)); return left > 0 ? left : 0; }
bool domChanged(const Dom& d) { return d.changed; }
bool domRest(Dom& d) { // called now and then: tidies up once nothing has run since the last time
    Vm& vm = *d.vm;
    if (d.dead || d.inside || vm.frame) return false;
    const bool still = vm.bytes == d.bytesThen;
    d.bytesThen = vm.bytes;
    if (!still || vm.bytes < (2u << 20)) return false;
    jsTrim(vm);
    d.bytesThen = vm.bytes;
    return true;
}
void domShown(Dom& d) { d.changed = false; }
bool domDead(const Dom& d) { return d.dead; }
void domAnswer(Dom& d, uint32_t id, int status, const char* url, const char* head, const uint8_t* body, size_t n) {
    ENTER();
    JsV v[5] = {ofInt(static_cast<int32_t>(id)), ofInt(status), textOf(vm, url), textOf(vm, head), jsUint8(vm, body, n)};
    ask(d, H_ANSWER, v, 5);
}
bool domListens(const Dom& d, const char* type) { return !d.dead && jsHas(*d.vm, objOf(d.listening), keyOf(jsAtom(*d.vm, type))); }
bool domFire(Dom& d, Elem* n, const DomEvent& e) {
    ENTER(true);
    if (!domListens(d, e.type)) return true;
    Obj* o = jsObject(vm);
    auto put = [&](const char* name, JsV v) { jsPut(vm, of(o), name, v); };
    put("bubbles", ofBool(e.bubbles)); put("cancelable", ofBool(e.cancel)); put("composed", TRUE_); put("detail", ofInt(e.detail));
    if (e.kind == 'm') { put("clientX", ofInt(e.x)); put("clientY", ofInt(e.y)); put("button", ofInt(e.button)); put("buttons", ofInt(strcmp(e.type, "mousedown") && strcmp(e.type, "pointerdown") ? 0 : e.button == 2 ? 2 : e.button == 1 ? 4 : 1)); }
    if (e.kind == 'k') { put("key", textOf(vm, e.key ? e.key : "")); put("code", textOf(vm, e.code ? e.code : "")); put("keyCode", ofInt(e.keyCode)); }
    if (e.other) put("relatedTarget", wrap(d, e.other));
    if (e.kind == 'i' && e.key) { put("data", textOf(vm, e.key)); put("inputType", textOf(vm, "insertText")); }
    put("shiftKey", ofBool(e.shift)); put("ctrlKey", ofBool(e.ctrl)); put("altKey", ofBool(e.alt));
    char kind[2] = {e.kind, '\0'};
    JsV v[4] = {n ? wrap(d, n) : NUL, textOf(vm, e.type), textOf(vm, kind), of(o)};
    JsV r = ask(d, H_FIRE, v, 4);
    return r != FALSE_;
}
void domMail(Dom& d, int from, const char* origin, const char* text, size_t, const char* port) {
    ENTER();
    JsV v[4] = {ofInt(from), textOf(vm, origin), textOf(vm, text), textOf(vm, port)};
    ask(d, H_MAIL, v, 4);
}
void domPlaced(Dom& d, int what) { ENTER(); JsV v = ofInt(what); ask(d, H_PLACED, &v, 1); }
// A value as the console shows it. Nothing of the page runs for this, no getter and no toString(), so that it cannot be noticed.
static bool own(Vm& vm, Obj* o, const char* name, JsV* v) { Desc d = {}; if (o->a == O_PROXY || !jsOwn(vm, o, keyOf(jsAtom(vm, name)), &d) || d.fl & P_ACCESSOR) return false; *v = d.v; return true; }
static void kindName(Vm& vm, Obj* o, Buffer& out) {
    JsV c, n;
    for (Obj* p = o->proto; p && p->a != O_PROXY; p = p->proto) if (own(vm, p, "constructor", &c)) { if (isObj(c) && own(vm, objOf(c), "name", &n) && isStr(n)) jsText(vm, n, out); return; }
}
static void look(Vm& vm, JsV v, Buffer& out, int depth) {
    if (out.len > 6000 || vm.killed || vm.thrown) return;
    if (!isObj(v)) { if (isStr(v) && depth) { out.append("'"); jsText(vm, v, out); out.append("'"); } else jsText(vm, v, out); return; }
    Obj* o = objOf(v);
    if (Elem* e = elemOf(v)) {
        if (e->tag == T_NONE) { out.append("#text "); out.append(e->text ? e->text : "", e->len > 200 ? 200 : e->len); return; }
        if (!isElement(e->tag)) { out.append(e->name ? e->name : "#fragment"); return; }
        out.append("<"); out.append(e->name ? e->name : "?");
        for (const Attr* a = e->attrs; a; a = a->next) if (*a->name != ' ') { out.append(" "); out.append(a->name); if (a->value && *a->value) { out.append("=\""); size_t n = strlen(a->value); out.append(a->value, n > 80 ? 80 : n); out.append("\""); } }
        out.append(">");
        return;
    }
    JsV t;
    if (o->a == O_PROXY) { out.append("Proxy"); return; }
    if (o->b & OF_CALL) { out.append("function "); if (own(vm, o, "name", &t) && isStr(t)) jsText(vm, t, out); out.append("()"); return; }
    if (o->a == O_ERROR) {
        kindName(vm, o, out);
        if (own(vm, o, "message", &t) && isStr(t)) { out.append(": "); jsText(vm, t, out); }
        if (!depth && own(vm, o, "stack", &t) && isStr(t)) { Buffer b; jsText(vm, t, b); const char* at = findText(b.text(), "\n"); if (at) out.append(at); else if (b.len && !findText(b.text(), "Error")) { out.append("\n"); out.append(b.text(), b.len); } b.release(); }
        return;
    }
    if (o->a == O_DATE || o->a == O_REGEXP) { // their own text, by the functions that every page has at first
        if (o->a == O_DATE && !(o->date.time == o->date.time)) { out.append("Invalid Date"); return; }
        if (o->a == O_DATE) { int64_t sec = static_cast<int64_t>(o->date.time / 1000), day = sec / 86400, left = sec % 86400; if (left < 0) { left += 86400; day--; }
            int64_t z = day + 719468, era = (z >= 0 ? z : z - 146096) / 146097, doe = z - era * 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365, doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153, m = mp < 10 ? mp + 3 : mp - 9;
            char b[60]; formatText(b, sizeof(b), "Date %d-%02d-%02dT%02d:%02d:%02dZ", static_cast<int>(yoe + era * 400 + (m <= 2)), static_cast<int>(m), static_cast<int>(doy - (153 * mp + 2) / 5 + 1), static_cast<int>(left / 3600), static_cast<int>(left / 60 % 60), static_cast<int>(left % 60)); out.append(b); return; }
        out.append("RegExp"); return;
    }
    const bool list = o->a == O_ARRAY;
    if (!list) { Buffer b; kindName(vm, o, b); if (b.len && strcmp(b.text(), "Object")) { out.append(b.text(), b.len); out.append(" "); } b.release(); }
    if (depth > 2) { out.append(list ? "[...]" : "{...}"); return; }
    out.append(list ? "[" : "{");
    Keys keys(vm);
    jsKeys(vm, o, keys, true, false);
    int shown = 0;
    for (size_t i = 0; i + 8 <= keys.len && !vm.thrown; i += 8) {
        JsV k; memcpy(&k, keys.data + i, 8);
        Desc d = {};
        if (!jsOwn(vm, o, k, &d) || !(d.fl & P_ENUM)) continue;
        if (shown) out.append(", ");
        if (++shown > 100 || out.len > 6000) { out.append("..."); break; }
        if (!list || !isInt(k)) { jsText(vm, k, out); out.append(": "); }
        if (d.fl & P_ACCESSOR) out.append("(getter)"); else look(vm, d.v, out, depth + 1);
    }
    out.append(list ? "]" : "}");
}
bool domTry(Dom& d, const char* text, Elem* chosen, Buffer& out) {
    ENTER(false);
    const JsV name = keyOf(jsAtom(vm, "$0"));
    const bool lend = chosen && findText(text, "$0") && !jsHas(vm, vm.global, name); // only while this runs: the page never finds it
    if (lend) jsDefine(vm, vm.global, name, wrap(d, chosen));
    Buffer b;
    const char* t = text;
    while (*t == ' ') t++;
    JsV r = UNDEF;
    bool done = false;
    if (*t == '{') { // most likely an object
        b.append("("); b.append(t); b.append("\n)");
        r = jsRun(vm, b.text(), b.len, "<console>", 1, FN_EVAL);
        if (vm.thrown && !vm.killed) jsTake(vm); else done = true;
    }
    if (!done) r = jsRun(vm, text, strlen(text), "<console>", 1, FN_EVAL);
    b.release();
    if (lend) jsDelete(vm, vm.global, name);
    if (vm.killed) return false;
    const bool good = !vm.thrown;
    if (!good) r = jsTake(vm);
    if (isStr(r)) { out.append("'"); jsText(vm, r, out); out.append("'"); } else look(vm, r, out, 0);
    return good;
}
void domLook(Dom& d, Elem* n, const char* name, Buffer& out) { if (!d.dead && inPage(d, n) && isElement(n->tag) && n->style) computed(d, n, name, out); }
void domMedia(Dom& d, Elem* n) { ENTER(); JsV v[2] = {wrap(d, n), FALSE_}; ask(d, H_MEDIA, v, 2); }
void domLoaded(Dom& d, Elem* n, bool ok) { if (n->loads != 1 && n->js == nullptr) { n->loads = ok ? 2 : 3; return; } n->loads = ok ? 2 : 3; ENTER(); JsV v[2] = {wrap(d, n), ofBool(ok)}; ask(d, H_LOADED, v, 2); }
void domJump(Dom& d, const char* url) { ENTER(); JsV v[2] = {ofInt(0), textOf(vm, url)}; ask(d, H_BACK, v, 2); }
bool domBack(Dom& d, int by) { ENTER(false); JsV v = ofInt(by); return ask(d, H_BACK, &v, 1) == TRUE_; }
