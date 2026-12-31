#include <page.hpp>
#include <string.hpp>
#include <text.hpp>

// ---------------------------------------------------------------------------
// Memory
// ---------------------------------------------------------------------------
void* Arena::get(size_t n) {
    n = (n + 7) & ~static_cast<size_t>(7);
    if (!first || first->cap - first->used < n) {
        size_t cap = n > 65000 ? n : 65000;
        if (total + cap > limit) return nullptr;
        Block* b = static_cast<Block*>(kmallocAny(sizeof(Block) + cap));
        if (!b) return nullptr;
        total += cap;
        b->used = 0; b->cap = cap;
        // A big piece goes behind the current block, which still has room.
        if (n > 65000 && first) { b->next = first->next; first->next = b; b->used = n; void* p = b + 1; memset(p, 0, n); return p; }
        b->next = first;
        first = b;
    }
    void* p = reinterpret_cast<uint8_t*>(first + 1) + first->used;
    first->used += n;
    memset(p, 0, n);
    return p;
}
char* Arena::copy(const char* t, size_t n) {
    char* p = static_cast<char*>(get(n + 1));
    if (p) memcpy(p, t, n);
    return p;
}
void Arena::release() {
    while (first) { Block* b = first; first = b->next; memset(b + 1, 0, b->used); kfree(b); } // nothing of a page stays in memory
    total = 0;
}
void Page::release() {
    if (playersGone) playersGone(*this);
    for (int i = 0; i < boards.n; i++) freeImage(boards.at[i]->image);
    boards.release();
    items.release();
    clips.release();
    wraps.release();
    hosts.release();
    rooms.release();
    shadows.release();
    slotted.release();
    givers.release();
    memo.release();
    near.release();
    having.release();
    stated.release();
    order.release();
    look.release();
    arena.release();
    html = head = body = nullptr;
    sheets = nullptr;
    title = "";
    base = refresh = nullptr;
}

// ---------------------------------------------------------------------------
// Characters
// ---------------------------------------------------------------------------
uint32_t nextChar(const char*& p, const char* end) {
    uint8_t c = static_cast<uint8_t>(*p++);
    if (c < 0x80) return c;
    int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC2 ? 1 : 0;
    if (!more || c > 0xF4) return 0xFFFD;
    uint32_t v = c & (0x3Fu >> more);
    for (; more; more--) { if (p >= end || (*p & 0xC0) != 0x80) return 0xFFFD; v = v << 6 | (*p++ & 0x3F); }
    return v;
}
int putChar8(uint32_t c, char* to) {
    if (c < 0x80) { to[0] = static_cast<char>(c); return 1; }
    if (c < 0x800) { to[0] = static_cast<char>(0xC0 | c >> 6); to[1] = static_cast<char>(0x80 | (c & 63)); return 2; }
    if (c < 0x10000) { to[0] = static_cast<char>(0xE0 | c >> 12); to[1] = static_cast<char>(0x80 | (c >> 6 & 63)); to[2] = static_cast<char>(0x80 | (c & 63)); return 3; }
    to[0] = static_cast<char>(0xF0 | c >> 18); to[1] = static_cast<char>(0x80 | (c >> 12 & 63)); to[2] = static_cast<char>(0x80 | (c >> 6 & 63)); to[3] = static_cast<char>(0x80 | (c & 63));
    return 4;
}
// 0x80-0x9F of windows-1252, which is also what "iso-8859-1" means on the web.
static const uint16_t W1252[32] = {0x20AC, 0x81, 0x201A, 0x192, 0x201E, 0x2026, 0x2020, 0x2021, 0x2C6, 0x2030, 0x160, 0x2039, 0x152, 0x8D, 0x17D, 0x8F,
    0x90, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x2DC, 0x2122, 0x161, 0x203A, 0x153, 0x9D, 0x17E, 0x178};
void toUtf8(const Buffer& in, const char* charset, Buffer& out) {
    const uint8_t* d = reinterpret_cast<const uint8_t*>(in.data);
    if (in.len >= 2 && ((d[0] == 0xFF && d[1] == 0xFE) || (d[0] == 0xFE && d[1] == 0xFF))) { // UTF-16
        int low = d[0] == 0xFF ? 0 : 1;
        for (size_t i = 2; i + 1 < in.len; i += 2) {
            uint32_t c = d[i + static_cast<size_t>(low)] | static_cast<uint32_t>(d[i + 1 - static_cast<size_t>(low)]) << 8;
            if (c >= 0xD800 && c < 0xDC00 && i + 3 < in.len) { uint32_t e = d[i + 2 + static_cast<size_t>(low)] | static_cast<uint32_t>(d[i + 3 - static_cast<size_t>(low)]) << 8; c = 0x10000 + ((c - 0xD800) << 10) + (e - 0xDC00); i += 2; if (c > 0x10FFFF) c = 0xFFFD; }
            char t[4];
            out.append(t, static_cast<size_t>(putChar8(c, t)));
        }
        return;
    }
    char set[32];
    uint32_t n = 0;
    for (; charset && *charset && n < 31; charset++) set[n++] = lowerChar(*charset);
    set[n] = '\0';
    bool cyrillic = findText(set, "1251"), latin = cyrillic || findText(set, "8859") || findText(set, "1252") || findText(set, "latin") || findText(set, "ascii");
    if (!latin) { out.append(in.text(), in.len); return; }
    for (size_t i = 0, from = 0; i <= in.len; i++) {
        if (i < in.len && d[i] < 0x80) continue;
        out.append(in.data + from, i - from);
        from = i + 1;
        if (i == in.len) break;
        uint32_t c = d[i];
        if (cyrillic) c = c >= 0xC0 ? 0x410 + c - 0xC0 : c == 0xA8 ? 0x401 : c == 0xB8 ? 0x451 : c == 0xB9 ? 0x2116 : c >= 0x91 && c < 0x98 ? W1252[c - 0x80] : c >= 0xA0 ? c : 0xFFFD;
        else if (c < 0xA0) c = W1252[c - 0x80];
        char t[4];
        out.append(t, static_cast<size_t>(putChar8(c, t)));
    }
}

// Names of 160 to 255, then others with their number.
static const char LATIN[] = "nbsp iexcl cent pound curren yen brvbar sect uml copy ordf laquo not shy reg macr deg plusmn sup2 sup3 acute micro para middot cedil sup1 ordm raquo frac14 frac12 frac34 iquest "
    "Agrave Aacute Acirc Atilde Auml Aring AElig Ccedil Egrave Eacute Ecirc Euml Igrave Iacute Icirc Iuml ETH Ntilde Ograve Oacute Ocirc Otilde Ouml times Oslash Ugrave Uacute Ucirc Uuml Yacute THORN szlig "
    "agrave aacute acirc atilde auml aring aelig ccedil egrave eacute ecirc euml igrave iacute icirc iuml eth ntilde ograve oacute ocirc otilde ouml divide oslash ugrave uacute ucirc uuml yacute thorn yuml ";
static const struct { const char* name; uint16_t code; } NAMES[] = {
    {"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''}, {"AMP", '&'}, {"LT", '<'}, {"GT", '>'}, {"QUOT", '"'}, {"mdash", 0x2014}, {"ndash", 0x2013}, {"hellip", 0x2026}, {"lsquo", 0x2018}, {"rsquo", 0x2019},
    {"ldquo", 0x201C}, {"rdquo", 0x201D}, {"sbquo", 0x201A}, {"bdquo", 0x201E}, {"lsaquo", 0x2039}, {"rsaquo", 0x203A}, {"bull", 0x2022}, {"euro", 0x20AC}, {"trade", 0x2122}, {"larr", 0x2190}, {"uarr", 0x2191},
    {"rarr", 0x2192}, {"darr", 0x2193}, {"harr", 0x2194}, {"rArr", 0x21D2}, {"dagger", 0x2020}, {"Dagger", 0x2021}, {"permil", 0x2030}, {"prime", 0x2032}, {"Prime", 0x2033}, {"minus", 0x2212}, {"infin", 0x221E}, {"radic", 0x221A},
    {"ne", 0x2260}, {"le", 0x2264}, {"ge", 0x2265}, {"asymp", 0x2248}, {"ensp", 0x2002}, {"emsp", 0x2003}, {"thinsp", 0x2009}, {"zwnj", 0x200C}, {"zwj", 0x200D}, {"OElig", 0x152}, {"oelig", 0x153}, {"Scaron", 0x160},
    {"scaron", 0x161}, {"Yuml", 0x178}, {"fnof", 0x192}, {"circ", 0x2C6}, {"tilde", 0x2DC}, {"alpha", 0x3B1}, {"beta", 0x3B2}, {"gamma", 0x3B3}, {"delta", 0x3B4}, {"Delta", 0x394}, {"epsilon", 0x3B5}, {"lambda", 0x3BB},
    {"mu", 0x3BC}, {"pi", 0x3C0}, {"sigma", 0x3C3}, {"Sigma", 0x3A3}, {"tau", 0x3C4}, {"phi", 0x3C6}, {"omega", 0x3C9}, {"Omega", 0x3A9}, {"star", 0x2606}, {"starf", 0x2605}, {"check", 0x2713}, {"cross", 0x2717},
    {"num", '#'}, {"colon", ':'}, {"comma", ','}, {"period", '.'}, {"lpar", '('}, {"rpar", ')'}, {"sol", '/'}, {"excl", '!'}, {"quest", '?'}, {"equals", '='}, {"plus", '+'}, {"dollar", '$'}, {"percnt", '%'}, {"ast", '*'},
    {"lowbar", '_'}, {"grave", '`'}, {"lbrace", '{'}, {"rbrace", '}'}, {"lbrack", '['}, {"rbrack", ']'}, {"verbar", '|'}, {"vert", '|'}, {"bsol", '\\'}, {"commat", '@'}, {"NewLine", '\n'}, {"Tab", '\t'}, {"triangleright", 0x25B9}, {"hearts", 0x2764},
    {"numsp", 0x2007}, {"hyphen", 0x2010}, {"horbar", 0x2015}, {"rtrif", 0x25B8}, {"middot", 0xB7}, {"centerdot", 0xB7}, {"lang", 0x2329}, {"rang", 0x232A}, {"sect", 0xA7}, {"lrm", 0x200E}, {"rlm", 0x200F}};

static bool isLetter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static bool isDigit(char c) { return c >= '0' && c <= '9'; }
static bool isBlank(char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r' || c == '\f'; }
static uint32_t named(const char* t, size_t n) {
    uint32_t code = 160;
    for (const char* p = LATIN; *p; code++) {
        size_t k = 0;
        while (p[k] != ' ') k++;
        if (k == n && memcmp(p, t, n) == 0) return code;
        p += k + 1;
    }
    for (auto& e : NAMES) if (strlen(e.name) == n && memcmp(e.name, t, n) == 0) return e.code;
    return 0;
}
size_t decodeText(const char* t, size_t n, char* to) {
    size_t w = 0;
    for (size_t i = 0; i < n;) {
        if (t[i] != '&') { if (t[i]) to[w++] = t[i]; i++; continue; }
        size_t k = i + 1;
        uint32_t c = 0;
        if (k < n && t[k] == '#') {
            bool hex = ++k < n && (t[k] == 'x' || t[k] == 'X');
            if (hex) k++;
            size_t begin = k;
            for (; k < n; k++) {
                char l = lowerChar(t[k]);
                int d = isDigit(l) ? l - '0' : hex && l >= 'a' && l <= 'f' ? l - 'a' + 10 : -1;
                if (d < 0) break;
                if (c < 0x200000) c = c * (hex ? 16 : 10) + static_cast<uint32_t>(d);
            }
            if (k == begin) { to[w++] = t[i++]; continue; }
            if (c >= 0x80 && c < 0xA0) c = W1252[c - 0x80];
            if (!c || c > 0x10FFFF || (c >= 0xD800 && c < 0xE000)) c = 0xFFFD;
        } else {
            while (k < n && k - i < 16 && (isLetter(t[k]) || isDigit(t[k]))) k++;
            bool closed = k < n && t[k] == ';';
            c = named(t + i + 1, k - i - 1);
            // Old names also count without the semicolon, but not inside addresses.
            if (!closed && (c > 255 || (k < n && t[k] == '='))) c = 0;
            if (!c) { to[w++] = t[i++]; continue; }
        }
        if (k < n && t[k] == ';') k++;
        char u[4];
        int m = putChar8(c, u); // never longer than the entity itself, see NAMES
        if (static_cast<size_t>(m) > k - i) m = 0;
        memcpy(to + w, u, static_cast<size_t>(m));
        w += static_cast<size_t>(m);
        i = k;
    }
    to[w] = '\0';
    return w;
}

// ---------------------------------------------------------------------------
// The tree
// ---------------------------------------------------------------------------
static const char* const TAG_NAMES[] = {"",
#define X(n) #n,
    TAGS(X)
#undef X
};
Tag tagOf(const char* name) { // capitals in the table
    int lo = 1, hi = T_OTHER - 1;
    while (lo <= hi) {
        int m = (lo + hi) / 2, d = 0;
        const char *a = TAG_NAMES[m], *b = name;
        for (;; a++, b++) { char u = *b >= 'a' && *b <= 'z' ? static_cast<char>(*b - 32) : *b; d = static_cast<int>(*a) - u; if (d || !*a) break; }
        if (!d) return static_cast<Tag>(m);
        if (d < 0) lo = m + 1; else hi = m - 1;
    }
    return T_OTHER;
}
template <typename... Tags> static bool isOneOf([[maybe_unused]] Tag t, Tags... list) { return ((t == list) || ...); }
bool isVoid(Tag t) { return isOneOf(t, T_AREA, T_BASE, T_BR, T_COL, T_EMBED, T_FRAME, T_HR, T_IMG, T_INPUT, T_LINK, T_META, T_SOURCE, T_TRACK, T_WBR); }
static bool endsParagraph(Tag t) {
    return isOneOf(t, T_ADDRESS, T_ARTICLE, T_ASIDE, T_BLOCKQUOTE, T_CENTER, T_DETAILS, T_DIALOG, T_DIR, T_DIV, T_DL, T_FIELDSET, T_FIGCAPTION, T_FIGURE, T_FOOTER, T_FORM, T_H1, T_H2, T_H3, T_H4, T_H5, T_H6,
        T_HEADER, T_HR, T_MAIN, T_MENU, T_NAV, T_OL, T_P, T_PRE, T_SECTION, T_TABLE, T_UL, T_LI, T_DD, T_DT, T_XMP);
}
static bool isInline(Tag t) { return isOneOf(t, T_A, T_B, T_BIG, T_CODE, T_EM, T_FONT, T_I, T_S, T_SMALL, T_STRIKE, T_STRONG, T_TT, T_U, T_SPAN, T_SUB, T_SUP, T_LABEL, T_CITE, T_ABBR); }

const char* attrOf(const Elem* n, const char* name) {
    for (const Attr* a = n->attrs; a; a = a->next) if (*a->name == *name && strcmp(a->name, name) == 0) return a->value;
    return nullptr;
}
Elem* nextDeep(const Elem* n, const Elem* within) {
    if (isHost(n)) return n->shadow;
    if (n->first) return n->first;
    while (n && n != within) {
        if (n->next) return n->next;
        if (Elem* h = n->parent ? nullptr : treeOf(n)) { if (h->first) return h->first; n = h; } else n = n->parent;
    }
    return nullptr;
}
Elem* shownParent(const Elem* n) {
    Elem* p = n->parent;
    if (!p) return treeOf(n);
    if (Elem* h = treeOf(p)) return h;
    return isHost(p) ? n->slot : p->given ? nullptr : p;
}
bool attachShadow(Page& p, Elem* n, Elem* tree) {
    bool known = false;
    for (int i = 0; i < p.shadows.n && !known; i++) known = p.shadows.at[i] == n;
    if (!known) { Elem** at = p.shadows.add(); if (!at) return false; *at = n; }
    n->shadow = tree;
    tree->shadow = n;
    p.slotsStale = true;
    n->stale |= C_TREE;
    return true;
}
Elem* nextNode(const Elem* n, const Elem* within) {
    if (n->first) return n->first;
    while (n && n != within) { if (n->next) return n->next; n = n->parent; }
    return nullptr;
}
void nodeText(const Elem* n, Buffer& b) {
    for (const Elem* k = n; k; k = nextNode(k, n)) if (!k->tag) b.append(k->text, k->len);
}

static const int DEEPEST = 180, MOST_NODES = 150000;
struct Builder {
    Page& p;
    Elem* at;                           // where new nodes go
    int depth = 0;
    Elem* root = nullptr;               // nothing goes above it

    Elem* add(Elem* parent, Tag tag) {
        if (p.nodes >= MOST_NODES) { p.full = true; return nullptr; }
        Elem* n = p.arena.make<Elem>();
        if (!n) { p.full = true; return nullptr; }
        p.nodes++;
        n->tag = tag;
        n->parent = parent;
        n->prev = parent ? parent->last : nullptr;
        if (parent) { if (parent->last) parent->last->next = n; else parent->first = n; parent->last = n; }
        return n;
    }
    void up() { if (at != root) { at = at->parent; depth--; } }
    // Close elements up to and including the nearest `tag`, if there is one
    // before one of the boundaries.
    template <typename... Tags> bool close(Tag tag, Tags... boundary) {
        Elem* n = at;
        while (n && n->tag != tag) { if (n == p.body || n == root || (n->tag == T_FRAGMENT && tag != T_TEMPLATE) || isOneOf(n->tag, boundary...)) return false; n = n->parent; }
        if (!n || n == p.body || n == root) return false;
        while (at != n) up();
        up();
        return true;
    }
    void toBody() { if ((at == p.head || at == p.html) && p.body) { at = p.body; depth = 1; } }
    void text(const char* t, size_t n, bool decode) {
        if (!n) return;
        if (at == p.head || at == p.html) {
            size_t i = 0;
            while (i < n && isBlank(t[i])) i++;
            if (i == n) return;
            toBody();
        }
        char* copy = static_cast<char*>(p.arena.get(n + 1));
        Elem* k = copy ? add(at, T_NONE) : nullptr;
        if (!k) return;
        if (decode) n = decodeText(t, n, copy); else memcpy(copy, t, n);
        k->text = copy;
        k->len = static_cast<uint32_t>(n);
    }
};

// Reads the attributes behind a tag name. Returns the position after '>'.
static const char* readAttributes(Page& p, const char* t, const char* end, Elem* n, bool* selfClosed) {
    *selfClosed = false;
    int count = 0;
    Attr** tail = n ? &n->attrs : nullptr;
    while (t < end) {
        while (t < end && (isBlank(*t) || *t == '/')) { *selfClosed = *t == '/'; t++; }
        if (t >= end) return end;
        if (*t == '>') return t + 1;
        const char* name = t;
        t++;
        while (t < end && !isBlank(*t) && *t != '=' && *t != '>' && *t != '/') t++;
        size_t nameLen = static_cast<size_t>(t - name);
        while (t < end && isBlank(*t)) t++;
        const char* value = nullptr;
        size_t valueLen = 0;
        if (t < end && *t == '=') {
            t++;
            while (t < end && isBlank(*t)) t++;
            if (t < end && (*t == '"' || *t == '\'')) {
                char q = *t++;
                value = t;
                while (t < end && *t != q) t++;
                valueLen = static_cast<size_t>(t - value);
                if (t < end) t++;
            } else {
                value = t;
                while (t < end && !isBlank(*t) && *t != '>') t++;
                valueLen = static_cast<size_t>(t - value);
            }
        }
        if (!n || ++count > 100 || nameLen > 100) continue;
        Attr* a = p.arena.make<Attr>();
        char* key = p.arena.copy(name, nameLen);
        char* v = static_cast<char*>(p.arena.get(valueLen + 1));
        if (!a || !key || !v) { p.full = true; return end; }
        for (char* c = key; *c; c++) *c = lowerChar(*c);
        if (attrOf(n, key)) continue;
        if (value) decodeText(value, valueLen, v);
        a->name = key;
        a->value = v;
        *tail = a;
        tail = &a->next;
        if (strcmp(key, "id") == 0) n->id = v;
        else if (strcmp(key, "class") == 0) n->classes = v;
    }
    return end;
}
// The start of "</name", or end.
static const char* findEnd(const char* t, const char* end, const char* name) {
    size_t n = strlen(name);
    for (; t + n + 2 <= end; t++) {
        if (t[0] != '<' || t[1] != '/') continue;
        size_t i = 0;
        while (i < n && lowerChar(t[2 + i]) == name[i]) i++;
        if (i == n && (t + 2 + n == end || !isLetter(t[2 + n]))) return t;
    }
    return end;
}

static void startTag(Builder& b, Tag tag, Elem* n) { // what a new element ends without saying so
    Page& p = b.p;
    bool inHead = isOneOf(tag, T_TITLE, T_META, T_LINK, T_STYLE, T_SCRIPT, T_BASE, T_TEMPLATE) || (tag == T_NOSCRIPT && b.at == p.head);
    if (!inHead && (b.at == p.head || b.at == p.html || (b.at->tag == T_NOSCRIPT && b.at->parent == p.head)) && p.body) { b.at = p.body; b.depth = 1; }
    if (endsParagraph(tag)) b.close(T_P, T_TD, T_TH, T_TABLE, T_BUTTON, T_CAPTION);
    switch (tag) {
        case T_LI: b.close(T_LI, T_UL, T_OL, T_MENU, T_DIR, T_TABLE); break;
        case T_DD: case T_DT: if (!b.close(T_DD, T_DL, T_TABLE)) b.close(T_DT, T_DL, T_TABLE); break;
        case T_OPTION: b.close(T_OPTION, T_SELECT); break;
        case T_OPTGROUP: b.close(T_OPTION, T_SELECT); b.close(T_OPTGROUP, T_SELECT); break;
        case T_TD: case T_TH: if (!b.close(T_TD, T_TR, T_TABLE)) b.close(T_TH, T_TR, T_TABLE); break;
        case T_TR: b.close(T_TR, T_TABLE); b.close(T_CAPTION, T_TABLE); break;
        case T_TBODY: case T_THEAD: case T_TFOOT:
            b.close(T_CAPTION, T_TABLE);
            if (!b.close(T_TBODY, T_TABLE) && !b.close(T_THEAD, T_TABLE)) b.close(T_TFOOT, T_TABLE);
            break;
        case T_A: b.close(T_A, T_TD, T_TH, T_TABLE); break;
        case T_BUTTON: b.close(T_BUTTON, T_FORM); break;
        case T_H1: case T_H2: case T_H3: case T_H4: case T_H5: case T_H6: if (b.at->tag >= T_H1 && b.at->tag <= T_H6) b.up(); break;
        default: break;
    }
    if (tag == T_TR && b.at->tag == T_TABLE) if (Elem* body = b.add(b.at, T_TBODY)) { body->name = "tbody"; b.at = body; b.depth++; }
    n->parent = b.at;
    n->prev = b.at->last;
    if (b.at->last) b.at->last->next = n; else b.at->first = n;
    b.at->last = n;
}

static void parse(Builder& b, const char* t, const char* end);
void htmlParse(Page& p, const char* t, size_t len) {
    const char* end = t + len;
    Builder b{p, nullptr};
    b.root = p.html = b.add(nullptr, T_HTML);
    if (p.html) { p.head = b.add(p.html, T_HEAD); p.body = b.add(p.html, T_BODY); }
    if (!p.html || !p.head || !p.body) { p.html = nullptr; return; }
    p.html->name = "html"; p.head->name = "head"; p.body->name = "body";
    b.at = p.head;
    b.depth = 1;
    if (len >= 3 && memcmp(t, "\xEF\xBB\xBF", 3) == 0) t += 3;
    parse(b, t, end);
    for (int i = 0; i < p.shadows.n; i++) { // the <template> that held it goes
        Elem *s = p.shadows.at[i]->shadow, *k = s->parent;
        if (!k) continue;
        s->parent = nullptr;
        if (k->prev) k->prev->next = k->next; else k->parent->first = k->next;
        if (k->next) k->next->prev = k->prev; else k->parent->last = k->prev;
    }
}
static void parse(Builder& b, const char* t, const char* end) {
    Page& p = b.p;
    auto comment = [&](const char* from, size_t n) {
        if (!p.scripts || b.at == p.html) return;
        Elem* c = b.add(b.at, T_COMMENT);
        if (!c) return;
        c->name = "#comment";
        c->text = p.arena.copy(from, n);
        if (c->text) c->len = static_cast<uint32_t>(n); else c->text = "";
    };
    auto odd = [&](const char* from) { // <?x>, <!x> and </ x> are comments too; templates mark their places that way
        while (t < end && *t != '>') t++;
        comment(from, static_cast<size_t>(t - from));
        if (t < end) t++;
    };
    while (t < end && !p.full) {
        const char* open = t;
        while (open < end && !(*open == '<' && open + 1 < end && (isLetter(open[1]) || open[1] == '/' || open[1] == '!' || open[1] == '?'))) open++;
        b.text(t, static_cast<size_t>(open - t), true);
        if (open >= end) break;
        t = open + 1;
        if (*t == '!' || *t == '?') {
            if (*t == '!' && end - t >= 3 && t[1] == '-' && t[2] == '-') {
                t += 3;
                if (t < end && *t == '>') { t++; continue; }
                const char* from = t;
                while (t < end && !(t[0] == '-' && end - t >= 3 && t[1] == '-' && t[2] == '>')) t++;
                comment(from, static_cast<size_t>(t - from));
                t = t < end ? t + 3 : end;
            } else if (*t == '!' && end - t > 7 && lowerChar(t[1]) == 'd' && lowerChar(t[2]) == 'o' && lowerChar(t[3]) == 'c') { while (t < end && *t != '>') t++; if (t < end) t++; }
            else odd(*t == '?' ? t : t + 1);
            continue;
        }
        bool closing = *t == '/';
        if (closing) t++;
        if (t < end && !isLetter(*t)) { if (*t == '>') t++; else odd(t); continue; }
        char name[128];
        uint32_t n = 0;
        while (t < end && !isBlank(*t) && *t != '>' && *t != '/') { if (n < 127) name[n++] = lowerChar(*t); t++; }
        name[n] = '\0';
        Tag tag = tagOf(name);
        bool selfClosed;
        if (closing) {
            t = readAttributes(p, t, end, nullptr, &selfClosed);
            if (tag == T_BODY || tag == T_HTML) continue;
            if (tag == T_HEAD) { b.toBody(); continue; }
            if (tag == T_BR) tag = T_BR; // </br> is a line break
            else if (tag == T_OTHER) { // by name
                Elem* k = b.at;
                while (k && k != p.body && k != p.html && k->tag != T_FRAGMENT && !(k->tag == T_OTHER && strcmp(k->name, name) == 0)) k = k->parent;
                if (k && k->tag == T_OTHER) { while (b.at != k) b.up(); b.up(); }
                continue;
            } else {
                if (isInline(tag)) b.close(tag, T_TD, T_TH, T_TABLE);
                else if (tag == T_TABLE) b.close(tag);
                else if (isOneOf(tag, T_TR, T_TD, T_TH, T_TBODY, T_THEAD, T_TFOOT)) b.close(tag, T_TABLE);
                else if (tag >= T_H1 && tag <= T_H6) { for (int h = T_H1; h <= T_H6; h++) if (b.close(static_cast<Tag>(h), T_TD, T_TH, T_TABLE, T_DIV)) break; }
                else if (tag == T_LI) b.close(tag, T_UL, T_OL);
                else if (tag == T_TEMPLATE) b.close(tag);
                else b.close(tag, T_TD, T_TH, T_TABLE);
                continue;
            }
        }
        if (tag == T_HTML || tag == T_BODY || tag == T_HEAD) {
            Elem* known = tag == T_HTML ? p.html : tag == T_BODY ? p.body : p.head;
            t = readAttributes(p, t, end, known && !known->attrs ? known : nullptr, &selfClosed); // a script may have taken it away
            if (tag == T_BODY) b.toBody();
            continue;
        }
        if (p.nodes >= MOST_NODES) { p.full = true; break; }
        Elem* k = p.arena.make<Elem>();
        if (!k) { p.full = true; break; }
        p.nodes++;
        k->tag = tag;
        for (const Elem* o = b.at; o && !k->svg; o = o->parent) { if (o->tag == T_SVG) k->svg = true; if (o->tag == T_OTHER && o->svg && strcmp(o->name, "foreignobject") == 0) break; }
        k->svg |= tag == T_SVG;
        k->name = p.arena.copy(name, n);
        if (!k->name) { p.full = true; break; }
        t = readAttributes(p, t, end, k, &selfClosed);
        startTag(b, tag, k);
        if (tag == T_BASE && !p.base) p.base = attrOf(k, "href");
        if (tag == T_META && !p.refresh) if (const char* e = attrOf(k, "http-equiv")) if (sameNoCase(e, "refresh")) if (const char* c = attrOf(k, "content")) {
            for (; *c && !p.refresh; c++) if (lowerChar(c[0]) == 'u' && lowerChar(c[1]) == 'r' && lowerChar(c[2]) == 'l') {
                c += 3;
                while (*c == ' ' || *c == '=' || *c == '\'' || *c == '"') c++;
                size_t m = strlen(c);
                while (m && (c[m - 1] == '\'' || c[m - 1] == '"' || c[m - 1] == ' ')) m--;
                p.refresh = p.arena.copy(c, m);
                break;
            }
        }
        if (isVoid(tag)) continue;
        if (selfClosed && k->svg) continue; // as in drawings
        if (isOneOf(tag, T_SCRIPT, T_STYLE, T_TITLE, T_TEXTAREA, T_XMP, T_IFRAME, T_NOFRAMES) || (tag == T_NOSCRIPT && p.scripts)) { // only text inside
            const char* stop = findEnd(t, end, name);
            size_t m = static_cast<size_t>(stop - t);
            if (tag == T_TITLE && k->parent == p.head && !*p.title && !k->svg) {
                char* title = static_cast<char*>(p.arena.get(m + 1));
                if (title) {
                    size_t w = decodeText(t, m, title), to = 0;
                    for (size_t i = 0; i < w; i++) { char c = isBlank(title[i]) ? ' ' : title[i]; if (c != ' ' || (to && title[to - 1] != ' ')) title[to++] = c; }
                    title[to] = '\0';
                    p.title = title;
                    if (Elem* c = b.add(k, T_NONE)) { c->text = title; c->len = static_cast<uint32_t>(to); }
                }
            } else if (tag == T_STYLE || tag == T_TEXTAREA || tag == T_XMP || ((tag == T_SCRIPT || tag == T_TITLE) && p.scripts)) {
                const char* from = t;
                if (tag == T_TEXTAREA && m && *from == '\n') { from++; m--; }
                char* copy = static_cast<char*>(p.arena.get(m + 1));
                Elem* c = copy ? b.add(k, T_NONE) : nullptr;
                if (c) {
                    if (tag == T_TEXTAREA || tag == T_TITLE) m = decodeText(from, m, copy); else memcpy(copy, from, m);
                    c->text = copy;
                    c->len = static_cast<uint32_t>(m);
                }
            }
            if (tag == T_IFRAME && !p.scripts) if (const char* src = attrOf(k, "src")) if (Elem* a = b.add(k, T_A)) { // never opened by itself
                static const char LABEL[] = "Embedded page (not loaded): ";
                size_t sl = strlen(src);
                a->name = "a";
                Attr* h = p.arena.make<Attr>();
                char* w = static_cast<char*>(p.arena.get(sizeof(LABEL) + 80));
                Elem* c = h && w ? b.add(a, T_NONE) : nullptr;
                if (c) {
                    h->name = "href"; h->value = src; a->attrs = h;
                    memcpy(w, LABEL, sizeof(LABEL) - 1);
                    memcpy(w + sizeof(LABEL) - 1, src, sl < 60 ? sl : 60);
                    c->text = w; c->len = static_cast<uint32_t>(strlen(w));
                }
            }
            t = stop;
            while (t < end && *t != '>') t++;
            if (t < end) t++;
            continue;
        }
        if (tag == T_PRE && t < end && *t == '\n') t++;
        Elem* host = tag == T_TEMPLATE && b.root == p.html && attrOf(k, "shadowrootmode") ? k->parent : nullptr;
        if (host && (!isElement(host->tag) || isHost(host) || host == p.html || host == p.head)) host = nullptr;
        if (tag == T_TEMPLATE && (p.scripts || host)) { // what is inside does not belong to the page
            Elem* in = p.arena.make<Elem>();
            if (!in) { p.full = true; break; }
            in->tag = T_FRAGMENT; in->name = "#document-fragment"; in->parent = k;
            k->content = in;
            if (host) attachShadow(p, host, in); // written with the page; see below
            if (b.depth < DEEPEST) { b.at = in; b.depth += 2; }
            continue;
        }
        if (b.depth < DEEPEST) { b.at = k; b.depth++; }
    }
}

Elem* htmlFragment(Page& p, const char* t, size_t len) {
    Elem* f = p.arena.make<Elem>();
    if (!f) return nullptr;
    f->tag = T_FRAGMENT;
    f->name = "#document-fragment";
    Builder b{p, f};
    b.root = f;
    b.depth = 1;
    parse(b, t, t + len);
    for (Elem* n = f->first; n; n = nextNode(n, f)) if (n->tag == T_SCRIPT) n->begun = true; // these never run
    return f;
}
void putAttr(Page& p, Elem* n, const char* name, const char* value) {
    Attr** a = &n->attrs;
    while (*a && strcmp((*a)->name, name)) a = &(*a)->next;
    if (!value) { if (*a) *a = (*a)->next; }
    else {
        size_t m = strlen(value);
        if (*a && strlen((*a)->value) >= m && strcmp(name, "style") && strcmp(name, "src")) memcpy(const_cast<char*>((*a)->value), value, m + 1); // in place: pages change some all the time
        else {
            char* v = p.arena.copy(value, m);
            if (!*a) {
                Attr* fresh = p.arena.make<Attr>();
                char* key = fresh ? p.arena.copy(name, strlen(name)) : nullptr;
                if (!key) return;
                fresh->name = key;
                fresh->value = "";
                *a = fresh;
            }
            if (v) (*a)->value = v;
        }
        value = (*a)->value;
    }
    if (strcmp(name, "id") == 0) n->id = value;
    else if (strcmp(name, "class") == 0) { n->classes = value; n->known = nullptr; } // the text may lie where the old one was
}
static void escaped(const char* t, size_t n, Buffer& b, bool attribute) {
    size_t from = 0;
    for (size_t i = 0; i <= n; i++) {
        const char* e = i == n ? "" : t[i] == '&' ? "&amp;" : t[i] == '<' && !attribute ? "&lt;" : t[i] == '>' && !attribute ? "&gt;" : t[i] == '"' && attribute ? "&quot;" : static_cast<uint8_t>(t[i]) == 0xC2 && i + 1 < n && static_cast<uint8_t>(t[i + 1]) == 0xA0 ? "&nbsp;" : nullptr;
        if (!e) continue;
        b.append(t + from, i - from);
        b.append(e);
        if (e[0] == '&' && e[1] == 'n') i++;
        from = i + 1;
    }
}
void htmlWrite(const Elem* top, Buffer& b, bool self) {
    auto inside = [](const Elem* n) { return n->content ? n->content->first : n->first; };
    auto close = [&](const Elem* n) { if (isElement(n->tag) && !isVoid(n->tag)) { b.append("</"); b.append(n->name); b.append(">"); } };
    const Elem* n = self ? top : inside(top);
    while (n) {
        if (!n->tag) {
            const Elem* o = n->parent;
            if (o && isOneOf(o->tag, T_SCRIPT, T_STYLE, T_XMP, T_IFRAME, T_NOFRAMES, T_NOSCRIPT)) b.append(n->text, n->len); else escaped(n->text, n->len, b, false);
        } else if (n->tag == T_COMMENT) { b.append("<!--"); b.append(n->text, n->len); b.append("-->"); }
        else if (n->tag != T_FRAGMENT) {
            b.append("<"); b.append(n->name);
            for (const Attr* a = n->attrs; a; a = a->next) if (*a->name != ' ') { b.append(" "); b.append(a->name); b.append("=\""); escaped(a->value, strlen(a->value), b, true); b.append("\""); }
            b.append(">");
        }
        if (isElement(n->tag) || n->tag == T_FRAGMENT) if (const Elem* k = inside(n)) { n = k; continue; }
        close(n);
        while (n != top && !n->next) {
            n = n->parent;
            if (n && n->tag == T_FRAGMENT && n != top && n->parent) n = n->parent; // from the content to its template
            if (!n || n == top) { if (n && self) close(n); return; }
            close(n);
        }
        if (n == top) return;
        n = n->next;
    }
}

// ---------------------------------------------------------------------------
// Form fields
// ---------------------------------------------------------------------------
Field* fieldOf(Page& p, Elem* n) {
    if (n->field) return n->field;
    Field* f = n->field = p.arena.make<Field>();
    if (!f) return nullptr;
    const char* v = attrOf(n, "value");
    if (n->tag == T_TEXTAREA) v = n->first ? n->first->text : "";
    if (n->tag == T_SELECT) {
        uint16_t i = 0;
        for (Elem* k = n->first; k; k = nextNode(k, n)) if (k->tag == T_OPTION) { if (attrOf(k, "selected")) f->chosen = i; i++; }
        v = nullptr;
    }
    copyText(f->text, sizeof(f->text), v ? v : "");
    f->len = f->cursor = static_cast<uint16_t>(strlen(f->text));
    f->checked = attrOf(n, "checked") != nullptr;
    return f;
}
