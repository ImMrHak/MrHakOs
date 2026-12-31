#include <page.hpp>
#include <interrupts.hpp>
#include <string.hpp>
#include <text.hpp>

static bool isBlank(char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r' || c == '\f'; }
static bool isDigit(char c) { return c >= '0' && c <= '9'; }
static bool isWord(char c) { return isDigit(c) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '-' || c == '_' || (c & 0x80); }

// ---------------------------------------------------------------------------
// Pieces of text
// ---------------------------------------------------------------------------
struct Bit { // a piece of the sheet, not terminated
    const char* t; size_t n;
    bool is(const char* w) const { size_t k = 0; while (k < n && w[k] && lowerChar(t[k]) == w[k]) k++; return k == n && !w[k]; }
    bool starts(const char* w) const { size_t k = 0; while (k < n && w[k] && lowerChar(t[k]) == w[k]) k++; return !w[k]; }
    bool has(const char* w) const { for (size_t i = 0; i < n; i++) if (Bit{t + i, n - i}.starts(w)) return true; return false; }
    Bit trim() const { Bit b = *this; while (b.n && isBlank(*b.t)) { b.t++; b.n--; } while (b.n && isBlank(b.t[b.n - 1])) b.n--; return b; }
    Bit inside() const { // of name( ... )
        size_t i = 0;
        while (i < n && t[i] != '(') i++;
        if (i == n) return {t, 0};
        size_t end = n;
        if (t[n - 1] == ')') end--;
        return end > i + 1 ? Bit{t + i + 1, end - i - 1}.trim() : Bit{t, 0};
    }
};
// Step over one character, a string or a bracket with everything in it.
static size_t skipOver(const char* t, size_t i, size_t n) {
    char c = t[i];
    if (c == '\\') return i + 2 < n ? i + 2 : n;
    if (c == '"' || c == '\'') {
        for (i++; i < n && t[i] != c; i++) if (t[i] == '\\') i++;
        return i < n ? i + 1 : n;
    }
    if (c == '(' || c == '[') {
        int deep = 0;
        for (; i < n; i++) {
            if (t[i] == '\\') { i++; continue; }
            if (t[i] == '"' || t[i] == '\'') { char q = t[i]; for (i++; i < n && t[i] != q; i++) if (t[i] == '\\') i++; if (i >= n) return n; continue; }
            if (t[i] == '(' || t[i] == '[') deep++;
            if ((t[i] == ')' || t[i] == ']') && --deep == 0) return i + 1;
        }
        return n;
    }
    return i + 1;
}
// The next part up to a separator (0 = blanks); false at the end.
static bool nextPart(Bit& rest, char separator, Bit* part) {
    rest = rest.trim();
    if (!rest.n) return false;
    size_t i = 0;
    while (i < rest.n && !(separator ? rest.t[i] == separator : isBlank(rest.t[i]))) i = skipOver(rest.t, i, rest.n);
    *part = Bit{rest.t, i}.trim();
    size_t used = i < rest.n ? i + 1 : i;
    rest = {rest.t + used, rest.n - used};
    return true;
}

// ---------------------------------------------------------------------------
// Colours
// ---------------------------------------------------------------------------
static const char COLORS[] = "aqua 0ff aquamarine 7fffd4 azure f0ffff beige f5f5dc black 000 blue 00f blueviolet 8a2be2 brown a52a2a chocolate d2691e coral ff7f50 cornflowerblue 6495ed crimson dc143c cyan 0ff darkblue 00008b "
    "darkcyan 008b8b darkgray a9a9a9 darkgreen 006400 darkgrey a9a9a9 darkorange ff8c00 darkred 8b0000 darkslateblue 483d8b darkslategray 2f4f4f deeppink ff1493 deepskyblue 00bfff dimgray 696969 dodgerblue 1e90ff "
    "firebrick b22222 floralwhite fffaf0 forestgreen 228b22 fuchsia f0f gainsboro dcdcdc ghostwhite f8f8ff gold ffd700 goldenrod daa520 gray 808080 green 008000 grey 808080 honeydew f0fff0 hotpink ff69b4 indianred cd5c5c "
    "indigo 4b0082 ivory fffff0 khaki f0e68c lavender e6e6fa lemonchiffon fffacd lightblue add8e6 lightcyan e0ffff lightgray d3d3d3 lightgreen 90ee90 lightgrey d3d3d3 lightpink ffb6c1 lightyellow ffffe0 lime 0f0 linen faf0e6 "
    "magenta f0f maroon 800000 mediumblue 0000cd midnightblue 191970 mintcream f5fffa navy 000080 oldlace fdf5e6 olive 808000 orange ffa500 orangered ff4500 orchid da70d6 pink ffc0cb plum dda0dd purple 800080 "
    "rebeccapurple 639 red f00 royalblue 4169e1 salmon fa8072 seagreen 2e8b57 silver c0c0c0 skyblue 87ceeb slateblue 6a5acd slategray 708090 snow fffafa steelblue 4682b4 tan d2b48c teal 008080 tomato ff6347 turquoise 40e0d0 "
    "violet ee82ee wheat f5deb3 white fff whitesmoke f5f5f5 yellow ff0 yellowgreen 9acd32 canvas fff canvastext 000 buttonface efefef buttontext 000 linktext 00e ";
static int hexDigit(char c) { c = lowerChar(c); return isDigit(c) ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }
static bool hexColor(const char* t, size_t n, uint32_t* out) {
    if (n != 3 && n != 4 && n != 6 && n != 8) return false;
    uint32_t v[4] = {0, 0, 0, 255};
    size_t each = n < 6 ? 1 : 2;
    for (size_t i = 0; i < n / each; i++) {
        int a = hexDigit(t[i * each]), b = each == 2 ? hexDigit(t[i * each + 1]) : a;
        if (a < 0 || b < 0) return false;
        v[i] = static_cast<uint32_t>(a * 16 + b);
    }
    *out = v[3] << 24 | v[0] << 16 | v[1] << 8 | v[2];
    return true;
}
// A number in thousandths, and how many characters it took.
static size_t readNumber(const char* t, size_t n, int64_t* v) {
    size_t i = 0;
    bool minus = false, any = false;
    if (i < n && (t[i] == '-' || t[i] == '+')) minus = t[i++] == '-';
    int64_t x = 0;
    for (; i < n && isDigit(t[i]); i++) { any = true; if (x < 1000000000) x = x * 10 + (t[i] - '0'); }
    x *= 1000;
    if (i + 1 < n && t[i] == '.' && isDigit(t[i + 1])) { int64_t w = 100; for (i++; i < n && isDigit(t[i]); i++, w /= 10) { any = true; x += w * (t[i] - '0'); } }
    if (!any) return 0;
    if (i + 1 < n && lowerChar(t[i]) == 'e' && (isDigit(t[i + 1]) || (t[i + 1] == '-' && i + 2 < n && isDigit(t[i + 2])))) {
        bool small = t[++i] == '-';
        if (small) i++;
        int e = 0;
        for (; i < n && isDigit(t[i]); i++) if (e < 20) e = e * 10 + (t[i] - '0');
        for (; e; e--) { if (small) x /= 10; else if (x < 1000000000000) x *= 10; }
    }
    *v = minus ? -x : x;
    return i;
}
bool cssColor(const char* t, size_t n, uint32_t current, uint32_t* out) {
    Bit b = Bit{t, n}.trim();
    if (!b.n) return false;
    if (b.t[0] == '#') return hexColor(b.t + 1, b.n - 1, out);
    if (b.is("transparent")) { *out = 0; return true; }
    if (b.is("currentcolor")) { *out = current; return true; }
    if (b.starts("light-dark(")) { Bit rest = b.inside(), first; return nextPart(rest, ',', &first) && cssColor(first.t, first.n, current, out); }
    bool hsl = b.starts("hsl"), plain = b.starts("rgb") || hsl;
    if (b.t[b.n - 1] == ')') {
        if (!plain) return cssWideColor(b.t, b.n, current, out);
        Bit in = b.inside();
        int64_t v[4] = {0, 0, 0, 1000};
        int k = 0;
        for (size_t i = 0; i < in.n && k < 4;) {
            int64_t x;
            size_t m = readNumber(in.t + i, in.n - i, &x);
            if (!m) { if (isWord(in.t[i]) || in.t[i] == '(') return cssWideColor(b.t, b.n, current, out); i++; continue; }
            i += m;
            bool percent = i < in.n && in.t[i] == '%';
            if (percent) x = k == 3 || hsl ? x / 100 : x * 255 / 100;
            else if (k == 0 && hsl && Bit{in.t + i, in.n - i}.starts("turn")) x *= 360;
            while (i < in.n && (isWord(in.t[i]) || in.t[i] == '%')) i++;
            v[k++] = x;
        }
        if (k < 3) return false;
        auto byte = [](int64_t x) { x = (x + 500) / 1000; return static_cast<uint32_t>(x < 0 ? 0 : x > 255 ? 255 : x); };
        if (hsl) {
            int64_t h = v[0] % 360000, s = v[1] < 0 ? 0 : v[1] > 1000 ? 1000 : v[1], l = v[2] < 0 ? 0 : v[2] > 1000 ? 1000 : v[2];
            if (h < 0) h += 360000;
            int64_t span = l < 500 ? 2 * l : 2000 - 2 * l, c = span * s / 1000, low = l - c / 2, part = h / 60 % 2000, x = c * (1000 - (part > 1000 ? part - 1000 : 1000 - part)) / 1000;
            int64_t r = 0, g = 0, u = 0;
            switch (h / 60000) { case 0: r = c; g = x; break; case 1: r = x; g = c; break; case 2: g = c; u = x; break; case 3: g = x; u = c; break; case 4: r = x; u = c; break; default: r = c; u = x; }
            v[0] = (r + low) * 255; v[1] = (g + low) * 255; v[2] = (u + low) * 255;
        }
        *out = byte(v[3] * 255) << 24 | byte(v[0]) << 16 | byte(v[1]) << 8 | byte(v[2]);
        return true;
    }
    for (const char* p = COLORS; *p;) {
        size_t k = 0;
        while (p[k] != ' ') k++;
        const char* hex = p + k + 1;
        size_t m = 0;
        while (hex[m] != ' ') m++;
        if (k == b.n) { size_t i = 0; while (i < k && lowerChar(b.t[i]) == p[i]) i++; if (i == k) return hexColor(hex, m, out); }
        p = hex + m + 1;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Selectors
// ---------------------------------------------------------------------------
enum PartKind : uint8_t { K_TAG, K_ID, K_CLASS, K_ATTR, K_NEVER, K_ROOT, K_LINK, K_NTH, K_NOT, K_IS, K_EMPTY, K_CHECKED, K_DISABLED, K_ENABLED, K_STATE, K_SCOPE, K_BEFORE, K_AFTER, K_HOST, K_SLOTTED, K_HAS, K_ANCHOR };
const Elem* g_cssScope;
struct Selector;
struct Part { PartKind kind; char op; bool last, ofType, small; const char *name, *value; int a, b; Selector* inner; Part* next; uint64_t mask; };
struct Compound { Part* parts; char relation; Compound* left; }; // relation to the one on the left
struct Selector { Compound* right; uint32_t weight; Selector* next; };
struct Decl { uint8_t prop; bool important; const char* name; const char* v; uint32_t n; Decl* next; };
struct When { const char* t; size_t n; const When* outer; }; // @container
struct Rule { Compound* selector; Decl* decls; const When* when; uint32_t weight, order; const char* base; Rule* next; const void* group; uint16_t at; uint8_t list; }; // list: 0 own, 1 page, 2 before, 3 after, 4 :host, 5 ::slotted
static const int BUCKETS = 512;
struct Sheet { Rule* own[BUCKETS + 1]; Rule* page[BUCKETS + 1]; Rule* extra[2][BUCKETS + 1]; Rule* outer[2][BUCKETS + 1]; }; // outer: rules of shadow trees for their element, and for what they show of its children
static uint32_t mixOf(const void* group) { uint64_t a = reinterpret_cast<uintptr_t>(group) >> 4; return static_cast<uint32_t>((a ^ a >> 9 ^ a >> 17) % BUCKETS); }
static const Elem* scopeOf(const Elem* n) { while (n->parent) n = n->parent; return treeOf(n) ? n : nullptr; } // the last bucket: rules without a name to look for

static uint32_t hashOf(char kind, const char* t) { uint32_t h = static_cast<uint8_t>(kind); while (*t) h = h * 33 + static_cast<uint8_t>(*t++); return (h ^ h >> 9) % BUCKETS; }
static uint32_t hashOf(char kind, const char* t, size_t n) { uint32_t h = static_cast<uint8_t>(kind); while (n--) h = h * 33 + static_cast<uint8_t>(*t++); return (h ^ h >> 9) % BUCKETS; }

static const char* readName(Arena& a, const char* t, size_t n, size_t* i, bool lower) {
    char* w = static_cast<char*>(a.get(n - *i < 200 ? n - *i + 1 : 200));
    if (!w) return nullptr;
    size_t k = 0;
    while (*i < n && k < 198) {
        char c = t[*i];
        if (c == '\\' && *i + 1 < n) { // \31 23 and \:
            (*i)++;
            uint32_t v = 0;
            int digits = 0;
            while (*i < n && digits < 6 && hexDigit(t[*i]) >= 0) { v = v * 16 + static_cast<uint32_t>(hexDigit(t[(*i)++])); digits++; }
            if (!digits) { w[k++] = t[(*i)++]; continue; }
            if (*i < n && isBlank(t[*i])) (*i)++;
            if (k < 190 && v && v < 0x110000) k += static_cast<size_t>(putChar8(v, w + k));
            continue;
        }
        if (!isWord(c)) break;
        w[k++] = lower ? lowerChar(c) : c;
        (*i)++;
    }
    return k ? w : nullptr;
}
static Selector* parseSelectors(Arena& a, Bit text, int depth);
static Selector* parseRelative(Arena& a, Bit text, int depth);
static uint32_t heaviest(const Selector* s) { uint32_t w = 0; for (; s; s = s->next) if (s->weight > w) w = s->weight; return w; }

static bool parseNth(Bit b, int* a, int* c) {
    if (b.is("odd")) { *a = 2; *c = 1; return true; }
    if (b.is("even")) { *a = 2; *c = 0; return true; }
    int64_t v;
    size_t i = 0;
    *a = *c = 0;
    size_t m = readNumber(b.t, b.n, &v);
    if (m && (m == b.n || lowerChar(b.t[m]) != 'n')) { *c = static_cast<int>(v / 1000); return m == b.n; }
    if (m) { *a = static_cast<int>(v / 1000); i = m; }
    else { *a = 1; if (b.n && (b.t[0] == '-' || b.t[0] == '+')) { *a = b.t[0] == '-' ? -1 : 1; i = 1; } }
    if (i >= b.n || lowerChar(b.t[i]) != 'n') return false;
    int sign = 1;
    for (i++; i < b.n && !isDigit(b.t[i]); i++) if (b.t[i] == '-') sign = -1; else if (b.t[i] != '+' && !isBlank(b.t[i])) return false;
    if (i < b.n && readNumber(b.t + i, b.n - i, &v)) *c = sign * static_cast<int>(v / 1000);
    while (i < b.n && isDigit(b.t[i])) i++;
    return i == b.n;
}

// One selector. Null: not understood; the rule is dropped then.
static Selector* parseSelector(Arena& a, Bit s, int depth) {
    Selector* out = a.make<Selector>();
    Compound* now = a.make<Compound>();
    if (!out || !now || !s.n) return nullptr;
    bool any = false;
    char relation = 0;
    int count = 0;
    for (size_t i = 0; i < s.n;) {
        char c = s.t[i];
        if (isBlank(c) || c == '>' || c == '+' || c == '~') {
            relation = ' ';
            for (; i < s.n && (isBlank(s.t[i]) || s.t[i] == '>' || s.t[i] == '+' || s.t[i] == '~'); i++) if (!isBlank(s.t[i])) relation = s.t[i];
            if (i == s.n || !any) return nullptr;
            Compound* next = a.make<Compound>();
            if (!next || ++count > 30) return nullptr;
            next->left = now;
            next->relation = relation;
            now = next;
            any = false;
            continue;
        }
        any = true;
        if (c == '*') { i++; continue; }
        Part* p = a.make<Part>();
        if (!p) return nullptr;
        if (c == '#' || c == '.') {
            i++;
            p->kind = c == '#' ? K_ID : K_CLASS;
            if (!(p->name = readName(a, s.t, s.n, &i, false))) return nullptr;
            out->weight += c == '#' ? 0x10000 : 0x100;
        } else if (c == '[') {
            size_t end = skipOver(s.t, i, s.n), k = 0;
            Bit in = Bit{s.t + i + 1, end - i - 2}.trim();
            if (end < i + 3) return nullptr;
            i = end;
            p->kind = K_ATTR;
            if (!(p->name = readName(a, in.t, in.n, &k, true))) return nullptr;
            while (k < in.n && isBlank(in.t[k])) k++;
            if (k < in.n) {
                p->op = in.t[k] == '=' ? '=' : in.t[k];
                if (in.t[k] != '=') k++;
                if (k >= in.n || in.t[k] != '=') return nullptr;
                Bit v = Bit{in.t + k + 1, in.n - k - 1}.trim();
                if (v.n > 2 && isBlank(v.t[v.n - 2]) && (lowerChar(v.t[v.n - 1]) == 'i' || lowerChar(v.t[v.n - 1]) == 's')) { p->small = lowerChar(v.t[v.n - 1]) == 'i'; v = Bit{v.t, v.n - 2}.trim(); }
                if (v.n >= 2 && (v.t[0] == '"' || v.t[0] == '\'')) { v.t++; v.n -= 2; }
                if (!(p->value = a.copy(v.t, v.n))) return nullptr;
            }
            out->weight += 0x100;
        } else if (c == ':') {
            i++;
            if (i < s.n && s.t[i] == ':') { p->kind = K_NEVER; i++; }
            const char* name = readName(a, s.t, s.n, &i, true);
            if (!name) return nullptr;
            Bit in = {s.t, 0};
            if (i < s.n && s.t[i] == '(') { size_t end = skipOver(s.t, i, s.n); in = Bit{s.t + i, end - i}.inside(); i = end; }
            auto is = [&](const char* w) { return strcmp(name, w) == 0; };
            out->weight += 0x100;
            if (is("host") || is("host-context") || is("slotted")) {
                p->kind = is("slotted") ? K_SLOTTED : K_HOST;
                p->last = is("host-context");
                if (in.n && depth < 4) { p->inner = parseSelectors(a, in, depth + 1); if (!p->inner) p->kind = K_NEVER; out->weight += heaviest(p->inner); }
            } else if (is("before") || is("after")) p->kind = is("before") ? K_BEFORE : K_AFTER;
            else if (p->kind == K_NEVER || is("first-line") || is("first-letter")) p->kind = K_NEVER;
            else if (is("root")) p->kind = K_ROOT;
            else if (is("link") || is("any-link")) p->kind = K_LINK;
            else if (is("hover") || is("focus") || is("focus-visible") || is("focus-within")) { p->kind = K_STATE; p->a = is("hover") ? E_HOT : is("focus-within") ? E_WITHIN : E_FOCUS; }
            else if (is("scope")) p->kind = K_SCOPE;
            else if (is("defined")) { p->kind = K_NOT; }
            else if (is("empty")) p->kind = K_EMPTY;
            else if (is("checked")) p->kind = K_CHECKED;
            else if (is("disabled")) p->kind = K_DISABLED;
            else if (is("enabled")) p->kind = K_ENABLED;
            else if (is("not") || is("is") || is("where") || is("matches") || is("-webkit-any") || is("-moz-any")) {
                p->kind = is("not") ? K_NOT : K_IS;
                p->inner = depth < 4 ? parseSelectors(a, in, depth + 1) : nullptr;
                if (!p->inner) p->kind = p->kind == K_NOT ? K_ROOT : K_NEVER;
                out->weight += (is("where") ? 0 : heaviest(p->inner)) - 0x100;
            } else if (is("has")) {
                p->kind = K_HAS;
                p->inner = depth < 4 ? parseRelative(a, in, depth + 1) : nullptr;
                if (!p->inner) return nullptr;
                out->weight += heaviest(p->inner) - 0x100;
            } else if (is("first-child") || is("last-child") || is("only-child") || is("first-of-type") || is("last-of-type") || is("nth-child") || is("nth-last-child") || is("nth-of-type") || is("nth-last-of-type")) {
                p->kind = K_NTH;
                p->b = 1;
                p->last = findText(name, "last") != nullptr;
                p->ofType = findText(name, "of-type") != nullptr;
                p->op = is("only-child");
                if (startsWith(name, "nth-") && !p->ofType) for (size_t k = 1; k + 3 < in.n; k++) if (isBlank(in.t[k - 1]) && lowerChar(in.t[k]) == 'o' && lowerChar(in.t[k + 1]) == 'f' && !isWord(in.t[k + 2])) { // counts only those: n+4 of .shown
                    p->inner = depth < 4 ? parseSelectors(a, Bit{in.t + k + 2, in.n - k - 2}.trim(), depth + 1) : nullptr;
                    if (!p->inner) p->kind = K_NEVER;
                    out->weight += heaviest(p->inner);
                    in = Bit{in.t, k}.trim();
                    break;
                }
                if (startsWith(name, "nth") && !parseNth(in, &p->a, &p->b)) p->kind = K_NEVER;
            } else p->kind = K_NEVER; // :hover, :visited and the like
        } else {
            p->kind = K_TAG;
            if (!(p->name = readName(a, s.t, s.n, &i, true))) return nullptr;
            out->weight += 1;
            if (i < s.n && s.t[i] == '|') return nullptr;
        }
        if (p->kind == K_CLASS) p->mask = 1ull << (hashOf('.', p->name) & 63);
        if (p->inner && now->parts) { // the slow ones last
            Part* k = now->parts;
            while (k->next) k = k->next;
            k->next = p;
        } else { p->next = now->parts; now->parts = p; }
    }
    if (!any) return nullptr;
    out->right = now;
    return out;
}
static Selector* parseSelectors(Arena& a, Bit text, int depth) {
    Selector* first = nullptr;
    Bit one;
    while (nextPart(text, ',', &one)) if (Selector* s = parseSelector(a, one, depth)) { s->next = first; first = s; }
    return first;
}

// What stands in :has(): `> a b` becomes `ANCHOR > a b`.
static Selector* parseRelative(Arena& a, Bit text, int depth) {
    Selector* first = nullptr;
    Bit one;
    while (nextPart(text, ',', &one)) {
        one = one.trim();
        char relation = ' ';
        if (one.n && (one.t[0] == '>' || one.t[0] == '+' || one.t[0] == '~')) { relation = one.t[0]; one = Bit{one.t + 1, one.n - 1}.trim(); }
        Selector* s = parseSelector(a, one, depth);
        Compound* anchor = a.make<Compound>();
        Part* p = a.make<Part>();
        if (!s || !anchor || !p) return nullptr;
        p->kind = K_ANCHOR;
        anchor->parts = p;
        Compound* c = s->right;
        while (c->left) c = c->left;
        c->left = anchor;
        c->relation = relation;
        s->next = first;
        first = s;
    }
    return first;
}

static bool hasWord(const char* list, const char* w, size_t n) {
    for (const char* p = list; *p;) {
        while (isBlank(*p)) p++;
        size_t k = 0;
        while (p[k] && !isBlank(p[k])) k++;
        if (k == n && memcmp(p, w, n) == 0) return true;
        p += k;
    }
    return false;
}
static uint64_t bitOf(const char* t, size_t n) { return 1ull << (hashOf('.', t, n) & 63); }
static uint64_t maskOf(const Elem* e) {
    if (e->known == e->classes) return e->mask;
    Elem* n = const_cast<Elem*>(e);
    n->known = n->classes;
    n->mask = 0;
    for (const char* p = n->classes; *p;) { while (isBlank(*p)) p++; size_t k = 0; while (p[k] && !isBlank(p[k])) k++; if (k) n->mask |= bitOf(p, k); p += k; }
    return n->mask;
}
static bool matches(const Elem* n, const Compound* c, int& steps);
static const Elem* g_slotted; // looked at for ::slotted()
static bool g_atHost;         // :host means this one
static PartKind g_extra; // the one that is being looked for
static const Elem* g_anchor; // the one whose :has() is looked at
static bool has(const Elem* n, const Selector* s, int& steps) {
    const Elem* was = g_anchor;
    bool hit = false;
    g_anchor = n;
    for (; s && !hit; s = s->next) {
        const Compound* c = s->right;
        bool one = c->left && !c->left->left; // a single step from here
        while (c->left && c->left->left) c = c->left;
        char how = c->relation;
        if (how == '+' || how == '~') {
            for (const Elem* k = n->next; k && !hit; k = k->next) {
                if (!isElement(k->tag)) continue;
                for (const Elem* q = k; q && !hit; q = one ? nullptr : nextNode(q, k)) if (isElement(q->tag)) hit = matches(q, s->right, steps);
                if (how == '+' && one) break;
            }
        } else if (how == '>' && one) { for (const Elem* k = n->first; k && !hit; k = k->next) if (isElement(k->tag)) hit = matches(k, s->right, steps); }
        else for (const Elem* k = n->first; k && !hit; k = nextNode(k, n)) if (isElement(k->tag)) hit = matches(k, s->right, steps);
    }
    g_anchor = was;
    return hit;
}
static bool partMatches(const Elem* n, const Part* p, int& steps) {
    switch (p->kind) {
        case K_TAG: return *n->name == *p->name && strcmp(n->name, p->name) == 0;
        case K_ID: return n->id && *n->id == *p->name && strcmp(n->id, p->name) == 0;
        case K_CLASS: return n->classes && maskOf(n) & p->mask && hasWord(n->classes, p->name, strlen(p->name));
        case K_ATTR: {
            const char* v = attrOf(n, p->name);
            if (!v || !p->op) return v != nullptr;
            size_t a = strlen(v), b = strlen(p->value);
            if (p->small && p->op == '=') return sameNoCase(v, p->value);
            switch (p->op) {
                case '=': return strcmp(v, p->value) == 0;
                case '~': return b && hasWord(v, p->value, b);
                case '|': return a >= b && memcmp(v, p->value, b) == 0 && (a == b || v[b] == '-');
                case '^': return b && a >= b && memcmp(v, p->value, b) == 0;
                case '$': return b && a >= b && memcmp(v + a - b, p->value, b) == 0;
                case '*': return b && findText(v, p->value);
                default: return false;
            }
        }
        case K_NEVER: return false;
        case K_HAS: return has(n, p->inner, steps);
        case K_ANCHOR: return n == g_anchor;
        case K_SLOTTED: { const Elem* k = g_slotted; if (!k || n != k->slot) return false; for (Selector* s = p->inner; s; s = s->next) if (matches(k, s->right, steps)) return true; return !p->inner; }
        case K_HOST: {
            if (!g_atHost || !isHost(n)) return false;
            g_atHost = false;
            bool hit = !p->inner;
            for (const Elem* k = n; k && !hit; k = p->last ? outer(k) : nullptr) if (isElement(k->tag)) for (Selector* s = p->inner; s && !hit; s = s->next) hit = matches(k, s->right, steps);
            g_atHost = true;
            return hit;
        }
        case K_BEFORE: case K_AFTER: return p->kind == g_extra;
        case K_ROOT: return n->tag == T_HTML && !n->parent;
        case K_SCOPE: return g_cssScope ? n == g_cssScope : n->tag == T_HTML;
        case K_STATE: return n->state & p->a;
        case K_LINK: return n->tag == T_A && attrOf(n, "href");
        case K_EMPTY: for (const Elem* k = n->first; k; k = k->next) if (k->tag != T_COMMENT) return false; return true;
        case K_CHECKED: return n->field ? n->field->checked : attrOf(n, "checked") != nullptr;
        case K_DISABLED: return attrOf(n, "disabled") != nullptr;
        case K_ENABLED: return !attrOf(n, "disabled") && (n->tag == T_INPUT || n->tag == T_BUTTON || n->tag == T_SELECT || n->tag == T_TEXTAREA);
        case K_NTH: {
            int at = 1, all = 1;
            auto counts = [&](const Elem* k) { for (const Selector* s = p->inner; s; s = s->next) if (matches(k, s->right, steps)) return true; return !p->inner; };
            if (!counts(n)) return false;
            for (const Elem* k = p->last ? n->next : n->prev; k; k = p->last ? k->next : k->prev) if (isElement(k->tag) && (!p->ofType || strcmp(k->name, n->name) == 0) && counts(k)) { at++; if (++steps > 2000000) return false; }
            if (p->op) { for (const Elem* k = n->next; k; k = k->next) if (isElement(k->tag)) all++; return at == 1 && all == 1; }
            int d = at - p->b;
            return p->a ? d % p->a == 0 && d / p->a >= 0 : d == 0;
        }
        case K_NOT: for (Selector* s = p->inner; s; s = s->next) if (matches(n, s->right, steps)) return false; return true;
        case K_IS: for (Selector* s = p->inner; s; s = s->next) if (matches(n, s->right, steps)) return true; return false;
    }
    return false;
}
static bool atHost(const Elem* tree, const Compound* c, int& steps) { // up from the uppermost elements of a shadow tree: only :host is there
    const Elem* h = tree ? treeOf(tree) : nullptr;
    bool asked = false;
    for (const Part* p = c->parts; p; p = p->next) asked |= p->kind == K_HOST;
    if (!h || !asked) return false;
    bool was = g_atHost;
    g_atHost = true;
    bool hit = matches(h, c, steps);
    g_atHost = was;
    return hit;
}
static bool matches(const Elem* n, const Compound* c, int& steps) {
    if (++steps > 2000000) return false;
    for (const Part* p = c->parts; p; p = p->next) if (!partMatches(n, p, steps)) return false;
    if (!c->left) return true;
    switch (c->relation) {
        case '>': return n->parent && (isElement(n->parent->tag) ? matches(n->parent, c->left, steps) : atHost(n->parent, c->left, steps));
        case '+': case '~':
            for (const Elem* k = n->prev; k; k = k->prev) if (isElement(k->tag)) { if (matches(k, c->left, steps)) return true; if (c->relation == '+') return false; }
            return false;
        default: for (const Elem* k = n->parent; k; k = k->parent) if (isElement(k->tag) ? matches(k, c->left, steps) : atHost(k, c->left, steps)) return true; return false;
    }
}
const Selector* cssSelector(Arena& a, const char* text, size_t n) {
    const char* copy = a.copy(text, n); // names in it stay in use
    if (!copy) return nullptr;
    Bit rest = {copy, n}, one;
    Selector* first = nullptr;
    int asked = 0, got = 0;
    while (nextPart(rest, ',', &one)) { asked++; if (Selector* s = parseSelector(a, one, 0)) { s->next = first; first = s; got++; } }
    return asked == got ? first : nullptr;
}
bool cssMatches(const Elem* n, const Selector* s) {
    int steps = 0;
    for (; s; s = s->next) if (matches(n, s->right, steps)) return true;
    return false;
}

// ---------------------------------------------------------------------------
// Properties
// ---------------------------------------------------------------------------
#define PROPS(X) X(_webkit_background_clip) X(_webkit_box_orient) X(_webkit_line_clamp) X(_webkit_mask) X(_webkit_mask_image) X(_webkit_mask_position) X(_webkit_mask_repeat) X(_webkit_mask_size) X(align_content) X(align_items) X(align_self) X(animation) X(animation_name) X(animation_play_state) X(aspect_ratio) X(background) X(background_clip) X(background_color) \
    X(background_image) X(background_position) X(background_position_x) X(background_position_y) X(background_repeat) X(background_size) X(border) X(border_bottom) X(border_bottom_color) X(border_bottom_style) \
    X(border_bottom_width) X(border_collapse) X(border_color) X(border_left) X(border_left_color) X(border_left_style) X(border_left_width) X(border_radius) X(border_right) X(border_right_color) X(border_right_style) \
    X(border_right_width) X(border_spacing) X(border_style) X(border_top) X(border_top_color) X(border_top_left_radius) X(border_top_style) X(border_top_width) X(border_width) X(bottom) X(box_sizing) X(clear) \
    X(clip) X(clip_path) X(clip_rule) X(color) X(column_gap) X(container) X(container_name) X(container_type) X(content) X(direction) X(display) X(fill) X(fill_opacity) X(fill_rule) X(flex) X(flex_basis) X(flex_direction) X(flex_flow) X(flex_grow) X(flex_shrink) X(flex_wrap) X(float) \
    X(font) X(font_family) X(font_size) X(font_style) X(font_weight) X(gap) X(grid) X(grid_area) X(grid_auto_columns) X(grid_auto_flow) X(grid_auto_rows) X(grid_column) X(grid_column_end) X(grid_column_gap) X(grid_column_start) X(grid_gap) X(grid_row) X(grid_row_end) X(grid_row_gap) X(grid_row_start) X(grid_template) X(grid_template_areas) \
    X(grid_template_columns) X(grid_template_rows) X(height) X(inset) X(inset_block) X(inset_block_end) X(inset_block_start) X(inset_inline) X(inset_inline_end) X(inset_inline_start) X(justify_content) X(justify_items) X(justify_self) X(left) \
    X(line_clamp) X(line_height) X(list_style) X(list_style_type) X(margin) X(margin_block) X(margin_block_end) X(margin_block_start) X(margin_bottom) X(margin_inline) X(margin_inline_end) X(margin_inline_start) X(margin_left) \
    X(margin_right) X(margin_top) X(mask) X(mask_image) X(mask_position) X(mask_repeat) X(mask_size) X(max_height) X(max_width) X(min_height) X(min_width) X(opacity) X(order) X(outline) X(outline_style) X(outline_width) X(overflow) X(overflow_x) X(overflow_y) \
    X(padding) X(padding_block) X(padding_block_end) X(padding_block_start) X(padding_bottom) X(padding_inline) X(padding_inline_end) X(padding_inline_start) X(padding_left) X(padding_right) X(padding_top) \
    X(place_content) X(place_items) X(place_self) X(pointer_events) X(position) X(right) X(row_gap) X(scale) X(stop_color) X(stop_opacity) X(stroke) X(stroke_dasharray) X(stroke_dashoffset) X(stroke_linecap) X(stroke_linejoin) X(stroke_miterlimit) \
    X(stroke_opacity) X(stroke_width) X(text_align) X(text_anchor) X(text_decoration) X(text_decoration_line) X(text_indent) X(text_transform) X(top) X(transform) X(transform_origin) X(translate) X(vertical_align) X(visibility) \
    X(white_space) X(width) X(z_index)
enum Prop : uint8_t { P_NONE, P_CUSTOM,
#define X(n) P_##n,
    PROPS(X)
#undef X
    P_COUNT };
static const char* const PROP_NAMES[] = {
#define X(n) #n,
    PROPS(X)
#undef X
};
static Prop propOf(Bit b) {
    int lo = 0, hi = P_COUNT - 3;
    while (lo <= hi) {
        int m = (lo + hi) / 2, d = 0;
        const char* a = PROP_NAMES[m];
        for (size_t i = 0; ; i++) {
            char x = a[i], y = i < b.n ? lowerChar(b.t[i]) : '\0';
            if (y == '-') y = '_';
            d = static_cast<int>(static_cast<uint8_t>(x)) - static_cast<uint8_t>(y);
            if (d || !x) break;
        }
        if (!d) return static_cast<Prop>(m + 2);
        if (d < 0) lo = m + 1; else hi = m - 1;
    }
    return P_NONE;
}
// border-inline-start-color, block-size and the like, for text that runs from left to right. The second one: where a name means two sides.
static Prop logical(Bit b, Prop* second) {
    char w[48], to[2][48];
    if (b.n > 34 || b.n < 9) return P_NONE;
    for (size_t i = 0; i < b.n; i++) w[i] = lowerChar(b.t[i]);
    w[b.n] = '\0';
    static const char* const SIZES[][2] = {{"inline-size", "width"}, {"block-size", "height"}, {"min-inline-size", "min-width"}, {"max-inline-size", "max-width"}, {"min-block-size", "min-height"}, {"max-block-size", "max-height"}, {"border-start-start-radius", "border-top-left-radius"}};
    for (const auto& s : SIZES) if (strcmp(w, s[0]) == 0) return propOf({s[1], strlen(s[1])});
    const bool across = startsWith(w, "border-inline"), down = startsWith(w, "border-block");
    if (!across && !down) return P_NONE;
    const char* rest = w + (across ? 13 : 12);
    const bool first = startsWith(rest, "-start"), last = startsWith(rest, "-end");
    rest += first ? 6 : last ? 4 : 0;
    for (int i = 0; i < 2; i++) formatText(to[i], sizeof(to[i]), "border-%s%s", across ? i ? "right" : "left" : i ? "bottom" : "top", rest);
    if (!first && !last) *second = propOf({to[1], strlen(to[1])});
    return propOf({to[last], strlen(to[last])});
}
static bool g_nested; // parseDecls() stepped over rules inside the rule
static Decl* parseDecls(Arena& a, const char* t, size_t n) {
    Decl *first = nullptr, **tail = &first;
    for (size_t i = 0; i < n;) {
        size_t start = i;
        bool nested = false;
        while (i < n && t[i] != ';' && t[i] != '{') i = skipOver(t, i, n);
        if (i < n && t[i] == '{') { // a rule inside a rule: addNested() comes for it
            nested = g_nested = true;
            int deep = 0;
            for (; i < n; i++) if (t[i] == '{') deep++; else if (t[i] == '}' && --deep == 0) { i++; break; }
        }
        Bit d = Bit{t + start, i - start}.trim();
        if (!nested) i++;
        if (nested || !d.n) continue;
        size_t colon = 0;
        while (colon < d.n && d.t[colon] != ':') colon++;
        if (colon == d.n) continue;
        Bit name = Bit{d.t, colon}.trim(), v = Bit{d.t + colon + 1, d.n - colon - 1}.trim();
        bool important = false;
        for (size_t k = v.n; k-- > 0 && k + 14 > v.n;) if (v.t[k] == '!') { if (Bit{v.t + k + 1, v.n - k - 1}.trim().is("important")) { important = true; v = Bit{v.t, k}.trim(); } break; }
        Prop p = name.n > 2 && name.t[0] == '-' && name.t[1] == '-' ? P_CUSTOM : propOf(name), twin = P_NONE;
        if (!p) p = logical(name, &twin);
        if (!p || (!v.n && p != P_CUSTOM)) continue;
        Decl* q = a.make<Decl>();
        if (!q) return first;
        q->prop = p;
        q->important = important;
        q->v = v.t;
        q->n = static_cast<uint32_t>(v.n);
        if (p == P_CUSTOM) { q->name = a.copy(name.t, name.n); q->v = a.copy(v.t, v.n); if (!q->name || !q->v) return first; }
        *tail = q;
        tail = &q->next;
        if (Decl* k = twin ? a.make<Decl>() : nullptr) { *k = *q; k->prop = twin; k->next = nullptr; *tail = k; tail = &k->next; }
    }
    return first;
}

// ---------------------------------------------------------------------------
// Sheets
// ---------------------------------------------------------------------------
static bool mediaSize(const Page& p, Bit b, int* px);
// Conditions see a common window, not the real one: it is rounded to 100 pixels.
static const Elem* g_room; // the container that is asked instead of the window
static bool oneFeature(const Page& p, Bit f) {
    int w = g_room ? g_room->roomW * 100 / p.zoom : (p.width * 100 / p.zoom + 50) / 100 * 100, h = g_room ? g_room->roomH * 100 / p.zoom : 900;
    auto across = [](Bit b) { return b.has("width") || b.has("inline-size"); };
    auto down = [](Bit b) { return b.has("height") || b.has("block-size"); };
    f = f.trim();
    if (f.starts("prefers-color-scheme")) return f.has("light");
    if (f.starts("prefers-reduced-motion") || f.starts("prefers-reduced-transparency")) return f.has("reduce") || !f.has(":");
    if (f.starts("hover") || f.starts("any-hover")) return f.has("hover:") ? f.has(": hover") || f.has(":hover") : true;
    if (f.starts("pointer") || f.starts("any-pointer")) return f.has("fine");
    if (f.starts("orientation")) return f.has("landscape") == (!g_room || w > h);
    if (f.starts("scripting")) return f.has("none");
    auto size = [&](Bit b, int* px) { return mediaSize(p, b, px); };
    size_t colon = 0;
    while (colon < f.n && f.t[colon] != ':') colon++;
    int px;
    if (colon < f.n) {
        Bit name = Bit{f.t, colon}.trim(), v = Bit{f.t + colon + 1, f.n - colon - 1}.trim();
        if (!size(v, &px)) return false;
        int have = down(name) ? h : w;
        if (!across(name) && !down(name)) return false;
        return name.starts("min-") ? have >= px : name.starts("max-") ? have <= px : have == px;
    }
    // width >= 600px, 600px <= width < 900px
    if (!across(f) && !down(f)) return false;
    int have = down(f) ? h : w;
    for (size_t i = 0; i < f.n; i++) if (f.t[i] == '<' || f.t[i] == '>') {
        bool equal = i + 1 < f.n && f.t[i + 1] == '=', less = f.t[i] == '<';
        Bit left = Bit{f.t, i}.trim(), right = Bit{f.t + i + 1 + equal, f.n - i - 1 - equal}.trim();
        size_t from = left.n;
        while (from && !isBlank(left.t[from - 1]) && left.t[from - 1] != '=' && left.t[from - 1] != '<' && left.t[from - 1] != '>') from--;
        left = {left.t + from, left.n - from};
        int a, b;
        if (size(left, &a)) b = have; else { a = have; if (!size(right, &b)) return false; }
        if (!(less ? a < b : a > b) && !(equal && a == b)) return false;
    }
    return true;
}
bool mediaMatches(const Page& p, const char* t, size_t n) {
    Bit rest = {t, n}, q;
    if (!rest.trim().n) return true;
    while (nextPart(rest, ',', &q)) {
        bool negated = false, ok = true, either = false;
        Bit word;
        while (ok && nextPart(q, 0, &word)) {
            if (word.is("not")) negated = !negated;
            else if (word.is("only") || word.is("and")) {}
            else if (word.is("or")) { either = true; break; }
            else if (word.t[0] == '(') {
                Bit in = word.inside();
                ok = in.n && in.t[0] == '(' ? mediaMatches(p, in.t, in.n) : oneFeature(p, in);
            } else ok = word.is("all") || word.is("screen");
        }
        if (either && !ok && mediaMatches(p, q.t, q.n)) ok = true;
        if (ok != negated) return true;
    }
    return false;
}

static bool roomFits(const Page& p, const Elem* room, const When* w) {
    for (; w; w = w->outer) {
        Bit rest = Bit{w->t, w->n}.trim(), look = rest, name;
        bool named = rest.n && rest.t[0] != '(' && nextPart(look, 0, &name) && !name.is("not") && !name.starts("style(") && !name.starts("scroll-state(");
        if (named) rest = look;
        bool tall = rest.has("height") || rest.has("block-size");
        const Elem* k = room;
        for (; k; k = k->style ? k->style->room : nullptr) {
            const Style* s = k->style;
            if (!s || (tall && s->contains < 2)) continue;
            if (!named) break;
            Bit all = {s->roomName, s->roomName ? strlen(s->roomName) : 0}, one;
            bool hit = false;
            while (!hit && nextPart(all, 0, &one)) hit = one.n == name.n && memcmp(one.t, name.t, one.n) == 0;
            if (hit) break;
        }
        if (!k) return false;
        const_cast<Elem*>(k)->roomAsked = true;
        if (!k->roomW) return false; // not laid out yet
        g_room = k;
        bool ok = !rest.trim().n || mediaMatches(p, rest.t, rest.n);
        g_room = nullptr;
        if (!ok) return false;
    }
    return true;
}
static bool dependsOn(const Compound* c, bool state) { // state: on the mouse; else on neighbours
    for (; c; c = c->left) {
        if (!state && (c->relation == '+' || c->relation == '~')) return true;
        for (const Part* k = c->parts; k; k = k->next) {
            if (state ? k->kind == K_STATE : k->kind == K_NTH || k->kind == K_EMPTY) return true;
            for (const Selector* s = k->inner; s; s = s->next) if (dependsOn(s->right, state)) return true;
        }
    }
    return false;
}
static bool dependsHere(const Compound* c, bool state) { // the same without what is to the left
    Compound one = *c;
    one.left = nullptr;
    return dependsOn(&one, state);
}
void staleKids(Elem* n) { if (Elem* h = treeOf(n)) h->stale |= C_TREE; else n->stale |= C_KIDS; }
static bool looksInside(const Compound* c, bool all = false) { // :has() somewhere in it
    for (; c; c = all ? c->left : nullptr) for (const Part* k = c->parts; k; k = k->next) {
        if (k->kind == K_HAS) return true;
        for (const Selector* s = k->inner; s; s = s->next) if (looksInside(s->right, true)) return true;
    }
    return false;
}
static uint32_t havingOf(const Page& p, const Elem* n) {
    uint32_t sum = 0;
    bool was = g_atHost;
    g_atHost = isHost(n);
    for (int i = 0; i < p.having.n; i++) {
        int steps = 0;
        bool hit = true;
        for (const Part* k = p.having.at[i]->parts; k && hit; k = k->next) hit = k->kind == K_BEFORE || k->kind == K_AFTER || k->kind == K_SLOTTED || partMatches(n, k, steps);
        if (hit) sum += static_cast<uint32_t>(i + 1) * 2654435761u;
    }
    g_atHost = was;
    return sum;
}
// A change can turn a :has() of what it lies in, and of what stands before that: ask those again.
static void askHaving(Page& p) {
    if (!p.having.n) return;
    p.round++;
    for (Elem* n = p.html; n; n = nextDeep(n, p.html)) {
        if (!n->stale) continue;
        Elem* low = n->stale & C_KIDS && p.havingSide && n->last ? n->last : n; // one of them may have gone
        for (Elem* a = low; a && (a == low || a->asked != p.round); a = outer(a)) for (Elem* k = a; k; k = k->prev) {
            if (k != a && (!p.havingSide || k->asked == p.round)) break;
            if (k->asked == p.round) continue;
            k->asked = p.round;
            if (!isElement(k->tag) || !k->style) continue;
            uint32_t sum = havingOf(p, k);
            if (sum == k->had) continue;
            k->had = sum;
            k->stale |= C_TREE;
            if (p.near.n && k->parent) staleKids(k->parent);
        }
    }
}
// Could it match if the mouse and the neighbours were as they would have to be?
static bool could(const Elem* n, const Compound* c) {
    int steps = 0;
    for (const Part* k = c->parts; k; k = k->next) {
        if (k->kind == K_HOST || k->kind == K_SLOTTED) { if (k->kind == K_HOST ? !isHost(n) : !n->slot) return false; if (k->kind == K_HOST) continue; return true; }
        if (k->kind == K_STATE || k->kind == K_NTH || k->kind == K_EMPTY || k->kind == K_BEFORE || k->kind == K_AFTER) continue;
        if (k->inner) { bool open = false; for (const Selector* s = k->inner; s; s = s->next) if (dependsOn(s->right, true) || dependsOn(s->right, false)) open = true; if (open) continue; }
        if (!partMatches(n, k, steps)) return false;
    }
    return true;
}
static bool couldAny(const Elem* n, const List<const Compound*>& l) { for (int i = 0; i < l.n; i++) if (could(n, l.at[i])) return true; return false; }
bool cssState(Page& p, Elem* from, Elem* to, uint8_t bits) {
    bool any = false;
    for (int turn = 0; turn < 2; turn++) for (Elem* k = turn ? to : from; k; k = outer(k)) {
        bool both = false;
        for (const Elem* o = turn ? from : to; o && !both; o = outer(o)) both = o == k;
        if (both) break; // from here on nothing changes
        k->state = static_cast<uint8_t>(turn ? k->state | bits : k->state & ~bits);
        if (!couldAny(k, p.stated)) continue;
        any = true;
        k->stale |= C_TREE;
        if (p.near.n && k->parent) staleKids(k->parent);
    }
    return any;
}
static const When* g_when; // that the rules being read are in
static void putRule(Page& p, Rule* r) {
    uint32_t at = r->group ? ((r->at == BUCKETS ? 0 : r->at) + mixOf(r->group)) % BUCKETS : r->at;
    Sheet& s = *p.sheets;
    Rule** list = r->list == 0 ? &s.own[at] : r->list == 1 ? &s.page[at] : r->list < 4 ? &s.extra[r->list - 2][at] : &s.outer[r->list - 4][at];
    r->next = *list;
    *list = r;
}
static void addRule(Page& p, Selector* s, Decl* d, bool own) {
    for (; s; s = s->next) {
        Rule* r = p.look.make<Rule>();
        if (!r) return;
        r->selector = s->right;
        r->decls = d;
        r->when = g_when;
        r->weight = s->weight;
        r->order = static_cast<uint32_t>(++p.ruleCount);
        r->base = p.sheetBase;
        r->group = own ? nullptr : p.group;
        const Part* key = nullptr; // the rarest name decides where to look for it
        bool never = false;
        int extra = -1, outside = -1;
        for (const Part* k = s->right->parts; k; k = k->next) {
            if (k->kind == K_BEFORE || k->kind == K_AFTER) extra = k->kind == K_AFTER;
            if (k->kind == K_HOST || k->kind == K_SLOTTED) outside = k->kind == K_SLOTTED;
            if (k->kind == K_NEVER) never = true;
            if (k->kind == K_STATE) p.stateRules = static_cast<uint8_t>(p.stateRules | k->a);
            if (k->kind == K_ID || (k->kind == K_CLASS && (!key || key->kind == K_TAG)) || (k->kind == K_TAG && !key)) key = k;
        }
        if (never || (outside >= 0 && (extra >= 0 || !r->group))) continue;
        for (const Compound* c = s->right; c && !own; c = c->left) {
            if (dependsHere(c, false)) if (const Compound** at = p.near.add()) *at = c;
            if (looksInside(c)) { if (const Compound** at = p.having.add()) *at = c; if (dependsHere(c, false)) p.havingSide = true; }
            if (dependsHere(c, true)) if (const Compound** at = p.stated.add()) *at = c;
        }
        r->at = static_cast<uint16_t>(outside >= 0 || !key ? BUCKETS : hashOf(key->kind == K_ID ? '#' : key->kind == K_CLASS ? '.' : 't', key->name));
        r->list = static_cast<uint8_t>(outside >= 0 ? 4 + outside : extra >= 0 ? 2 + extra : !own);
        putRule(p, r);
    }
}
static void parseBlock(Page& p, const char* t, size_t n, bool own, int depth);
// Rules inside a rule: each is written out with the selector around it and read again.
static void addNested(Page& p, Bit around, const char* t, size_t n, bool own, int depth) {
    bool several = false;
    for (size_t i = 0; i < around.n; i = skipOver(around.t, i, around.n)) several |= around.t[i] == ',';
    for (size_t i = 0; i < n && p.ruleCount < 60000;) {
        while (i < n && (isBlank(t[i]) || t[i] == ';' || t[i] == '}')) i++;
        const size_t start = i;
        while (i < n && t[i] != ';' && t[i] != '{') i = skipOver(t, i, n);
        if (i >= n) return;
        if (t[i] == ';') continue;
        Bit head = Bit{t + start, i - start}.trim(), one;
        const size_t from = ++i;
        for (int deep = 1; i < n; i++) {
            if (t[i] == '"' || t[i] == '\'' || t[i] == '\\') { i = skipOver(t, i, n) - 1; continue; }
            if (t[i] == '{') deep++;
            if (t[i] == '}' && --deep == 0) break;
        }
        const size_t to = i < n ? i++ : n;
        if (!head.n) continue;
        Buffer b;
        const bool at = head.t[0] == '@';
        if (at) { b.append(head.t, head.n); b.append("{", 1); b.append(around.t, around.n); }
        else while (nextPart(head, ',', &one)) {
            if (!one.n) continue;
            if (b.len) b.append(",", 1);
            bool named = false;
            auto put = [&](bool plain) { if (!plain) b.append(":is(", 4); b.append(around.t, around.n); if (!plain) b.append(")", 1); named = true; };
            for (size_t k = 0; k < one.n && !named; k++) named = one.t[k] == '&';
            if (!named) { put(!several); b.append(" ", 1); }
            for (size_t k = 0; k < one.n && b.len < 8000; k++) if (one.t[k] == '&') put(!several && !k); else b.append(one.t + k, 1);
        }
        if (b.len && b.len < 8000) {
            b.append("{", 1); b.append(t + from, to - from); b.append(at ? "}}" : "}", at ? 2 : 1);
            const char* whole = p.look.copy(b.text(), b.len); // names in it stay in use
            const size_t m = b.len;
            b.release();
            if (!whole) return;
            parseBlock(p, whole, m, own, depth + 1);
        } else b.release();
    }
}
static void parseBlock(Page& p, const char* t, size_t n, bool own, int depth) {
    for (size_t i = 0; i < n && p.ruleCount < 60000;) {
        while (i < n && (isBlank(t[i]) || t[i] == ';' || t[i] == '}')) i++;
        if (i + 4 <= n && memcmp(t + i, "<!--", 4) == 0) { i += 4; continue; }
        if (i + 3 <= n && memcmp(t + i, "-->", 3) == 0) { i += 3; continue; }
        size_t start = i;
        while (i < n && t[i] != '{' && t[i] != ';' && t[i] != '}') i = skipOver(t, i, n);
        if (i >= n) return;
        Bit head = Bit{t + start, i - start}.trim();
        if (t[i] == ';' && head.n && head.t[0] == '@') continue; // @import, @charset, @layer a, b
        if (t[i] != '{') { i++; continue; }
        size_t from = ++i;
        for (int deep = 1; i < n; i++) {
            if (t[i] == '"' || t[i] == '\'' || t[i] == '\\') { i = skipOver(t, i, n) - 1; continue; }
            if (t[i] == '{') deep++;
            if (t[i] == '}' && --deep == 0) break;
        }
        size_t to = i < n ? i++ : n;
        if (!head.n) continue;
        if (head.t[0] == '@') {
            bool enter = false;
            if (head.starts("@media")) enter = mediaMatches(p, head.t + 6, head.n - 6);
            else if (head.starts("@supports")) enter = !head.has("not ") && !head.has("not(") && !head.has("display-p3") && !head.has("-webkit-touch");
            else if (head.starts("@layer")) enter = true;
            else if (head.starts("@container") && depth < 8) {
                When* w = p.look.make<When>();
                if (!w) return;
                *w = {head.t + 10, head.n - 10, g_when};
                g_when = w;
                parseBlock(p, t + from, to - from, own, depth + 1);
                g_when = w->outer;
            }
            if (enter && depth < 8) parseBlock(p, t + from, to - from, own, depth + 1);
            continue;
        }
        g_nested = false;
        Decl* d = parseDecls(p.look, t + from, to - from);
        const bool more = g_nested;
        if (d) addRule(p, parseSelectors(p.look, head, 0), d, own);
        if (more && depth < 8) addNested(p, head, t + from, to - from, own, depth);
    }
}
static const char* withoutComments(Arena& a, const char* t, size_t* n) {
    char* c = static_cast<char*>(a.get(*n + 1));
    if (!c) return nullptr;
    size_t w = 0;
    for (size_t i = 0; i < *n;) {
        if (t[i] == '/' && i + 1 < *n && t[i + 1] == '*') {
            for (i += 2; i + 1 < *n && !(t[i] == '*' && t[i + 1] == '/'); i++) {}
            i += 2;
            c[w++] = ' ';
        } else if (t[i] == '"' || t[i] == '\'') { size_t e = skipOver(t, i, *n); memcpy(c + w, t + i, e - i); w += e - i; i = e; }
        else c[w++] = t[i++];
    }
    *n = w;
    return c;
}
void cssAdd(Page& p, const char* text, size_t len, bool own, int depth) {
    if (!p.sheets && !(p.sheets = p.look.make<Sheet>())) return;
    const void* group = nullptr;
    if (p.scope && !own) {
        uint32_t hash = 5381;
        for (size_t i = 0; i < len; i++) hash = hash * 33 + static_cast<uint8_t>(text[i]);
        for (int i = 0; i < p.memo.n && !group; i++) { const SheetMemo& m = p.memo.at[i]; if (m.hash == hash && m.len == len && m.base == p.sheetBase) group = m.group; }
        bool known = group != nullptr;
        if (!known) {
            group = p.look.make<uint64_t>();
            SheetMemo* m = group ? p.memo.add() : nullptr;
            if (!m) return;
            *m = {hash, len, p.sheetBase, group};
        }
        SheetUse** end = &p.scope->uses;
        uint32_t place = 0;
        for (; *end; end = &(*end)->next, place++) if ((*end)->group == group) return;
        SheetUse* u = p.look.make<SheetUse>();
        if (!u) return;
        *u = {group, place, nullptr};
        *end = u;
        if (known) return;
    }
    p.group = group;
    if (const char* t = withoutComments(p.look, text, &len)) parseBlock(p, t, len, own, depth);
    p.group = nullptr;
}
const char* cssImport(const char*& at, const char* end, Arena& a) {
    while (at < end) {
        while (at < end && isBlank(*at)) at++;
        if (at + 1 < end && at[0] == '/' && at[1] == '*') { for (at += 2; at + 1 < end && !(at[0] == '*' && at[1] == '/'); at++) {} at = at + 2 < end ? at + 2 : end; continue; }
        size_t n = static_cast<size_t>(end - at), i = 0;
        if (at >= end || *at != '@') return nullptr;
        while (i < n && at[i] != ';' && at[i] != '{') i = skipOver(at, i, n);
        if (i >= n || at[i] == '{') return nullptr;
        Bit b = {at, i};
        at += i + 1;
        if (!b.starts("@import")) continue;
        b = Bit{b.t + 7, b.n - 7}.trim();
        if (b.starts("url(")) { size_t e = skipOver(b.t, 3, b.n); b = Bit{b.t, e}.inside(); }
        else if (b.n) b = {b.t, skipOver(b.t, 0, b.n)};
        if (b.n >= 2 && (b.t[0] == '"' || b.t[0] == '\'')) { b.t++; b.n -= 2; }
        if (b.n) return a.copy(b.t, b.n);
    }
    return nullptr;
}

// ---------------------------------------------------------------------------
// Values
// ---------------------------------------------------------------------------
struct Around { const Page& p; int font, root; int zoom = 0; const Elem* room = nullptr; int base = 0; }; // what em, rem and vw refer to; base: what is 100%, if known
struct Value { int64_t px, part, number; bool plain; }; // thousandths; part: of a percent

static int64_t scaled(const Around& a, int64_t v) { return v * (a.zoom ? a.zoom : a.p.zoom) / 100; }
static bool unitValue(const Around& a, int64_t v, Bit u, Value* out) {
    *out = {0, 0, 0, false};
    if (!u.n) { out->number = v; out->plain = true; return true; }
    if (u.is("px")) out->px = scaled(a, v);
    else if (u.is("em")) out->px = v * a.font;
    else if (u.is("rem")) out->px = v * a.root;
    else if (u.is("%")) out->part = v;
    else if (u.is("ex") || u.is("ch")) out->px = v * a.font * 55 / 100;
    else if (u.is("vw") || u.is("dvw") || u.is("svw") || u.is("lvw") || u.is("vi")) out->px = v * a.p.width / 100;
    else if (u.is("vh") || u.is("dvh") || u.is("svh") || u.is("lvh") || u.is("vb")) out->px = scaled(a, v * 9);
    else if (u.is("vmin")) out->px = scaled(a, v * 9);
    else if (u.is("vmax")) out->px = v * a.p.width / 100;
    else if (u.starts("cq")) {
        const Elem *x = a.room, *y = a.room;
        while (y && y->style && y->style->contains < 2) y = y->style->room;
        if (x) const_cast<Elem*>(x)->roomAsked = true;
        if (y) const_cast<Elem*>(y)->roomAsked = true;
        const int64_t w = x && x->roomW ? v * x->roomW / 100 : v * a.p.width / 100, h = y && y->roomH ? v * y->roomH / 100 : scaled(a, v * 9);
        if (u.is("cqw") || u.is("cqi")) out->px = w;
        else if (u.is("cqh") || u.is("cqb")) out->px = h;
        else if (u.is("cqmin")) out->px = w < h ? w : h;
        else if (u.is("cqmax")) out->px = w > h ? w : h;
        else return false;
    }
    else if (u.is("pt")) out->px = scaled(a, v * 4 / 3);
    else if (u.is("cm")) out->px = scaled(a, v * 378 / 10);
    else if (u.is("mm")) out->px = scaled(a, v * 378 / 100);
    else if (u.is("in")) out->px = scaled(a, v * 96);
    else if (u.is("pc")) out->px = scaled(a, v * 16);
    else if (u.is("lh")) out->px = v * a.font * 3 / 2;
    else return false;
    return true;
}
struct Calc {
    const Around& a; const char* t; size_t n, i; int depth;
    void blanks() { while (i < n && isBlank(t[i])) i++; }
    int64_t size(const Value& v) const { return v.plain ? v.number : v.px + v.part * (a.base ? a.base : a.p.width) / 100; }
    bool term(Value* v) {
        blanks();
        if (i >= n || depth > 20) return false;
        if (t[i] == '-' && i + 1 < n && (t[i + 1] == '(' || (t[i + 1] >= 'a' && t[i + 1] <= 'z'))) { i++; if (!term(v)) return false; v->px = -v->px; v->part = -v->part; v->number = -v->number; return true; }
        int64_t x;
        if (size_t m = readNumber(t + i, n - i, &x)) {
            i += m;
            size_t u = i;
            while (i < n && ((t[i] >= 'a' && t[i] <= 'z') || (t[i] >= 'A' && t[i] <= 'Z') || t[i] == '%')) i++;
            return unitValue(a, x, {t + u, i - u}, v);
        }
        size_t word = i;
        while (i < n && isWord(t[i])) i++;
        Bit f = {t + word, i - word};
        if (i >= n || t[i] != '(') return false;
        i++;
        depth++;
        bool lowest = f.is("min"), highest = f.is("max"), clamp = f.is("clamp");
        if (f.n && !lowest && !highest && !clamp && !f.is("calc") && !f.is("-webkit-calc")) return false;
        Value got[3] = {};
        int count = 0;
        for (;;) {
            Value x2;
            if (!sum(&x2)) return false;
            if (!count || (lowest && size(x2) < size(got[0])) || (highest && size(x2) > size(got[0]))) got[0] = x2;
            if (clamp && count < 3) got[count] = x2;
            count++;
            blanks();
            if (i < n && t[i] == ',') { i++; continue; }
            break;
        }
        if (i >= n || t[i] != ')') return false;
        i++;
        depth--;
        *v = got[0];
        if (clamp) { if (count != 3) return false; *v = size(got[1]) > size(got[2]) ? got[2] : got[1]; if (size(*v) < size(got[0])) *v = got[0]; }
        return true;
    }
    bool product(Value* v) {
        if (!term(v)) return false;
        for (;;) {
            blanks();
            if (i >= n || (t[i] != '*' && t[i] != '/')) return true;
            char op = t[i++];
            Value b;
            if (!term(&b)) return false;
            if (op == '*') {
                if (v->plain) { Value s = *v; *v = b; b = s; }
                if (!b.plain) return false;
                v->px = v->px * b.number / 1000; v->part = v->part * b.number / 1000; v->number = v->number * b.number / 1000;
            } else {
                if (!b.plain || !b.number) return false;
                v->px = v->px * 1000 / b.number; v->part = v->part * 1000 / b.number; v->number = v->number * 1000 / b.number;
            }
            if (v->px > 1000000000000 || v->px < -1000000000000 || v->number > 1000000000000 || v->number < -1000000000000 || v->part > 1000000000 || v->part < -1000000000) return false;
        }
    }
    bool sum(Value* v) {
        if (++depth > 20 || !product(v)) return false;
        for (;;) {
            blanks();
            if (i >= n || (t[i] != '+' && t[i] != '-')) { depth--; return true; }
            int64_t sign = t[i++] == '-' ? -1 : 1;
            Value b;
            if (!product(&b)) return false;
            if (v->plain != b.plain) { if (v->plain && !v->number) v->plain = false; else if (!(b.plain && !b.number)) return false; }
            v->px += sign * b.px; v->part += sign * b.part; v->number += sign * b.number;
        }
    }
};
static bool valueOf(const Around& a, Bit b, Value* v) {
    b = b.trim();
    if (!b.n) return false;
    Calc c = {a, b.t, b.n, 0, 0};
    if (!c.term(v)) return false;
    c.blanks();
    return c.i == b.n;
}
bool cssLength(const Page& p, const char* t, size_t n, int font, int base, int* px) {
    const Around a = {p, font, p.html && p.html->style ? p.html->style->fontSize : font, 0, nullptr, base};
    Value v;
    if (!valueOf(a, {t, n}, &v)) return false;
    const int64_t r = (v.px + v.part * base / 100) / 1000;
    *px = static_cast<int>(r < 0 ? 0 : r > 1 << 23 ? 1 << 23 : r);
    return true;
}
static bool mediaSize(const Page& p, Bit b, int* px) {
    Around a = {p, 16, 16, 100};
    Value v;
    if (!valueOf(a, b, &v) || (v.plain && v.number)) return false;
    *px = static_cast<int>((v.px + 999) / 1000);
    return true;
}
static int32_t rounded(int64_t thousandths) {
    int64_t v = thousandths >= 0 ? (thousandths + 500) / 1000 : -((-thousandths + 500) / 1000);
    return static_cast<int32_t>(v > 1000000 ? 1000000 : v < -1000000 ? -1000000 : v);
}
static bool lengthOf(const Around& a, Bit b, Len* out) {
    if (b.is("auto") || b.is("none") || b.is("normal") || b.is("max-content") || b.is("min-content") || b.is("fit-content") || b.starts("fit-content(")) { *out = {0, 0, false}; return true; }
    Value v;
    if (!valueOf(a, b, &v) || (v.plain && v.number)) return false;
    int64_t part = v.part / 10;
    *out = {rounded(v.px), static_cast<int32_t>(part > 1000000 ? 1000000 : part < -1000000 ? -1000000 : part), true};
    if (!out->px && v.px > 400) out->px = 1; // a hairline stays visible
    return true;
}
static bool pixels(const Around& a, Bit b, int32_t* out) { Len l; if (!lengthOf(a, b, &l) || !l.set) return false; *out = l.px; return true; }
static bool borderWidth(const Around& a, Bit b, int32_t* out) {
    if (b.is("thin")) { *out = 1; return true; }
    if (b.is("medium")) { *out = 3; return true; }
    if (b.is("thick")) { *out = 5; return true; }
    return pixels(a, b, out) && *out >= 0;
}
static int borderStyleOf(Bit b) { return b.is("none") || b.is("hidden") ? 0 : b.is("solid") || b.is("dotted") || b.is("dashed") || b.is("double") || b.is("groove") || b.is("ridge") || b.is("inset") || b.is("outset") ? 1 : -1; }

// Put the values of var(--name) in place. False: one is missing.
static bool putVars(const Style& s, Bit in, Buffer& out, int depth) {
    for (size_t i = 0; i < in.n;) {
        if (!Bit{in.t + i, in.n - i}.starts("var(")) { out.append(in.t + i, 1); i++; continue; }
        size_t end = skipOver(in.t, i + 3, in.n);
        Bit rest = Bit{in.t + i, end - i}.inside(), name;
        i = end;
        if (!nextPart(rest, ',', &name) || depth > 8 || out.len > 8000) return false;
        const Var* v = s.vars;
        while (v && !(strlen(v->name) == name.n && memcmp(v->name, name.t, name.n) == 0)) v = v->next;
        size_t before = out.len;
        if (v && Bit{v->value, strlen(v->value)}.trim().n && !Bit{v->value, strlen(v->value)}.is("initial") && putVars(s, {v->value, strlen(v->value)}, out, depth + 1)) continue;
        out.len = before;
        if (!rest.trim().n || !putVars(s, rest, out, depth + 1)) return false;
    }
    return true;
}

static uint8_t alignOf(Bit b, uint8_t other) {
    if (b.starts("safe ") || b.starts("first ")) b = {b.t + 5, b.n - 5};
    return b.is("center") ? AL_CENTER : b.is("flex-end") || b.is("end") || b.is("right") ? AL_END : b.is("flex-start") || b.is("start") || b.is("left") ? AL_START : b.is("stretch") || b.is("normal") ? AL_STRETCH
        : b.is("space-between") ? AL_BETWEEN : b.is("space-around") || b.is("space-evenly") ? AL_AROUND : b.has("baseline") ? AL_BASE : b.is("auto") ? static_cast<uint8_t>(AL_AUTO) : other;
}
// A picture from url(...), or a gradient.
static bool lengthOf(const Around& a, Bit b, Len* out);
static bool pictureOf(Page& p, const Around& a, const Style& s, Bit w, Fit* f) {
    size_t at = 0;
    while (at + 4 <= w.n && !Bit{w.t + at, w.n - at}.starts("url(")) at++;
    if (at + 4 <= w.n) {
        size_t end = skipOver(w.t, at + 3, w.n);
        Bit u = Bit{w.t + at, end - at}.inside().trim();
        if (u.n >= 2 && (u.t[0] == '"' || u.t[0] == '\'')) { u.t++; u.n -= 2; }
        if (!u.n) return false;
        char* c = p.look.copy(u.t, u.n);
        if (!c) return false;
        size_t to = 0;
        for (size_t i = 0; i < u.n; i++) if (c[i] == '\\' && i + 1 < u.n) c[to++] = c[++i]; else c[to++] = c[i];
        c[to] = '\0';
        f->url = c;
        f->base = p.ruleBase;
        return true;
    }
    if (!w.starts("linear-gradient(") && !w.starts("-webkit-linear-gradient(") && !w.starts("repeating-linear-gradient(")) return false;
    Bit in = w.inside(), stop;
    Blend b;
    memset(&b, 0, sizeof(b));
    b.dy = 1000;
    bool first = true;
    while (nextPart(in, ',', &stop) && b.count < Blend::MOST) {
        Bit rest = stop, word;
        if (first) {
            first = false;
            int64_t n;
            size_t m = readNumber(stop.t, stop.n, &n);
            if (stop.starts("to ")) { b.dx = stop.has("right") ? 1000 : stop.has("left") ? -1000 : 0; b.dy = stop.has("bottom") ? 1000 : stop.has("top") ? -1000 : 0; continue; }
            if (m && m < stop.n && (stop.t[m] == 'd' || stop.t[m] == 't' || stop.t[m] == 'r')) { // an angle: from a table of sines
                static const int16_t SINE[19] = {0, 87, 174, 259, 342, 423, 500, 574, 643, 707, 766, 819, 866, 906, 940, 966, 985, 996, 1000};
                int d = static_cast<int>((stop.t[m] == 't' ? n * 360 : stop.t[m] == 'r' ? n * 573 / 10 : n) / 5000) % 72;
                if (d < 0) d += 72;
                auto sine = [&](int k) { k %= 72; return k <= 18 ? SINE[k] : k <= 36 ? SINE[36 - k] : k <= 54 ? -SINE[k - 36] : -SINE[72 - k]; };
                b.dx = sine(d); b.dy = -sine(d + 18);
                continue;
            }
        }
        uint32_t c = 0;
        int16_t place[2] = {NOWHERE, NOWHERE}, more[2] = {0, 0};
        int said = 0;
        bool any = false;
        while (nextPart(rest, 0, &word)) {
            Len l;
            if (cssColor(word.t, word.n, s.color, &c)) any = true;
            else if (said < 2 && lengthOf(a, word, &l) && l.set) { place[said] = static_cast<int16_t>(l.part < -100000 ? -10000 : l.part > 100000 ? 10000 : l.part / 10); more[said++] = static_cast<int16_t>(l.px < -30000 ? -30000 : l.px > 30000 ? 30000 : l.px); }
        }
        for (int i = 0; any && i < (said ? said : 1) && b.count < Blend::MOST; i++) { b.color[b.count] = c; b.px[b.count] = more[i]; b.at[b.count++] = place[i]; } // one colour can go from here to there
    }
    if (b.count < 2) return false;
    f->blend = p.look.make<Blend>();
    if (f->blend) *f->blend = b;
    return f->blend != nullptr;
}
static Fit* fitOf(Page& p, Fit*& f) { if (!f && (f = p.look.make<Fit>())) f->again = 3; return f; }
static void placeOf(const Around& a, Bit v, Fit* f) { // 50% 0, center top, right 10px center
    int axis = 0;
    Bit w;
    f->x = f->y = {0, 0, true};
    bool one = true, sides = false;
    while (nextPart(v, 0, &w) && axis < 2) {
        Len l;
        if (w.is("left") || w.is("right")) { f->x = {0, w.is("right") ? 10000 : 0, true}; sides = true; if (axis) one = false; axis = axis ? 2 : 1; }
        else if (w.is("top") || w.is("bottom")) { f->y = {0, w.is("bottom") ? 10000 : 0, true}; if (!axis) { f->x = {0, 5000, true}; axis = 0; one = true; sides = true; } else { one = false; axis = 2; } }
        else if (w.is("center")) { if (axis) { f->y = {0, 5000, true}; one = false; axis = 2; } else { f->x = {0, 5000, true}; axis = 1; } }
        else if (lengthOf(a, w, &l) && l.set) { if (axis) { f->y = l; one = false; axis = 2; } else { f->x = l; axis = 1; } }
    }
    if (one && !(sides && axis == 0)) f->y = {0, 5000, true};
}
static void extentOf(const Around& a, Bit v, Fit* f) {
    Bit w;
    f->how = 0;
    f->w = f->h = {};
    if (!nextPart(v, 0, &w)) return;
    if (w.is("cover")) { f->how = 1; return; }
    if (w.is("contain")) { f->how = 2; return; }
    f->how = 3;
    lengthOf(a, w, &f->w);
    if (nextPart(v, 0, &w)) lengthOf(a, w, &f->h);
    if (!f->w.set && !f->h.set) f->how = 0;
}
static bool againOf(Bit w, uint8_t* to) {
    if (w.is("repeat") || w.is("space") || w.is("round")) *to = 3; else if (w.is("no-repeat")) *to = 0; else if (w.is("repeat-x")) *to = 1; else if (w.is("repeat-y")) *to = 2; else return false;
    return true;
}
static Bit firstLayer(Bit v) { Bit one; return nextPart(v, ',', &one) ? one : v; }
static void setPicture(Page& p, const Around& a, Style& s, Bit v, Fit*& to) { // background or mask, all in one
    to = nullptr;
    if (v.is("none")) return;
    Bit rest = v, one;
    while (nextPart(rest, ',', &one)) {
        Fit f;
        memset(static_cast<void*>(&f), 0, sizeof(f));
        f.again = 3;
        f.x = f.y = {0, 0, true};
        bool any = false;
        Bit w, words = one;
        char place[80];
        size_t n = 0;
        while (nextPart(words, 0, &w)) {
            if (!any && (w.has("url(") || w.has("gradient("))) { any = pictureOf(p, a, s, w, &f); continue; }
            if (againOf(w, &f.again)) continue;
            Bit left = w, x;
            bool cut = false;
            for (size_t i = 0; i < w.n && !w.has("("); i++) if (w.t[i] == '/') { cut = true; x = {w.t + i + 1, w.n - i - 1}; left = {w.t, i}; break; }
            if (left.n && (left.is("left") || left.is("right") || left.is("top") || left.is("bottom") || left.is("center") || isDigit(left.t[0]) || left.t[0] == '-' || left.t[0] == '.' || left.starts("calc(")) && n + left.n + 2 < sizeof(place)) { memcpy(place + n, left.t, left.n); n += left.n; place[n++] = ' '; }
            if (cut) { char size[80]; size_t m = 0; if (x.n < 60) { memcpy(size, x.t, x.n); m = x.n; } Bit more = words, y; if (nextPart(more, 0, &y) && y.n + m + 2 < sizeof(size) && !againOf(y, &f.again) && (m == 0 || !y.has("(")) && !y.is("fixed") && !y.is("scroll")) { size[m++] = ' '; memcpy(size + m, y.t, y.n); m += y.n; words = more; if (!x.n) { Bit z; more = words; if (nextPart(more, 0, &z) && (isDigit(z.t[0]) || z.is("auto")) && z.n + m + 2 < sizeof(size)) { size[m++] = ' '; memcpy(size + m, z.t, z.n); m += z.n; words = more; } } } extentOf(a, Bit{size, m}.trim(), &f); }
        }
        if (n) placeOf(a, {place, n}, &f);
        if (any || n || f.again != 3 || f.how) { if ((to = p.look.make<Fit>())) *to = f; if (any) return; } // the picture may be said elsewhere
    }
}
static Pen* penOf(Page& p, Style& s, uint32_t bit) { if (!s.pen) s.pen = p.look.make<Pen>(); if (s.pen) s.pen->has |= bit; return s.pen; }
static void setBackground(Style& s, Bit v) {
    uint32_t c;
    Bit rest = v, w;
    s.gradient = false;
    s.background = 0;               // what is not said is back to nothing
    if (v.is("none")) return;
    while (nextPart(rest, 0, &w)) {
        if (w.n && w.t[w.n - 1] == ',') w.n--;
        if (cssColor(w.t, w.n, s.color, &c)) { s.background = c; continue; }
        if (w.has("gradient(")) { // its first colour stands for all of it
            Bit in = w.inside(), stop;
            while (nextPart(in, ',', &stop)) { Bit first; if (nextPart(stop, 0, &first) && cssColor(first.t, first.n, s.color, &c)) { s.background = c; s.gradient = true; break; } }
        }
    }
}

template <typename F> static void fourSides(Bit v, F set) { // 1 to 4 values, clockwise from the top
    Bit part[4];
    int n = 0;
    while (n < 4 && nextPart(v, 0, &part[n])) n++;
    if (!n) return;
    set(0, part[0]); set(1, part[n > 1 ? 1 : 0]); set(2, part[n > 2 ? 2 : 0]); set(3, part[n > 3 ? 3 : n > 1 ? 1 : 0]);
}
template <typename F> static void twoSides(Bit v, int a, int b, F set) {
    Bit x, y;
    if (!nextPart(v, 0, &x)) return;
    if (!nextPart(v, 0, &y)) y = x;
    set(a, x); set(b, y);
}

// The areas of a grid with a blank around every run of dots: ". .main. ." is allowed.
static const char* apart(Page& p, const char* t) {
    if (!t) return t;
    size_t n = 0;
    while (t[n]) n++;
    char* out = nullptr;
    size_t k = 0;
    for (int turn = 0; turn < 2; turn++) {
        bool in = false;
        k = 0;
        auto put = [&](char c) { if (out) out[k] = c; k++; };
        for (size_t i = 0; i < n; i++) {
            const char c = t[i], was = i ? t[i - 1] : ' ';
            if (c == '"' || c == '\'') in = !in;
            else if (in && !isBlank(c) && !isBlank(was) && was != '"' && was != '\'' && (c == '.') != (was == '.')) put(' ');
            put(c);
        }
        if (k == n) return t;
        if (!out && !(out = static_cast<char*>(p.look.get(k + 1)))) return t;
    }
    out[k] = '\0';
    return out;
}
static void apply(Page& p, Style& s, const Style& parent, uint8_t prop, Bit v, int root) {
    Around a = {p, s.fontSize, root, 0, s.room};
    if (v.is("inherit") || v.is("unset") || v.is("revert") || v.is("revert-layer") || v.is("initial")) {
        bool same = v.is("inherit"), first = v.is("initial");
        switch (prop) { // the ones that matter
            case P_color: s.color = first ? 0xFF000000 : parent.color; return;
            case P_font_size: s.fontSize = first ? rounded(scaled(a, 16000)) : parent.fontSize; return;
            case P_font_weight: s.face = static_cast<uint8_t>((s.face & ~F_BOLD) | (first ? 0 : parent.face & F_BOLD)); return;
            case P_font_style: s.face = static_cast<uint8_t>((s.face & ~F_ITALIC) | (first ? 0 : parent.face & F_ITALIC)); return;
            case P_font_family: s.face = static_cast<uint8_t>((s.face & ~F_MONO) | (first ? 0 : parent.face & F_MONO)); return;
            case P_font: s.face = first ? 0 : parent.face; s.fontSize = parent.fontSize; s.lineHeight = parent.lineHeight; return;
            case P_line_height: s.lineHeight = parent.lineHeight; return;
            case P_text_align: s.align = first ? static_cast<uint8_t>(AL_START) : parent.align; return;
            case P_white_space: s.white = first ? static_cast<uint8_t>(W_NORMAL) : parent.white; return;
            case P_visibility: s.hidden = first ? false : parent.hidden; return;
            case P_pointer_events: s.through = first ? false : parent.through; return;
            case P_list_style: case P_list_style_type: s.list = first ? 1 : parent.list; return;
            case P_text_decoration: case P_text_decoration_line: s.lines = 0; return;
            case P_background: case P_background_color: s.background = same ? parent.background : 0; return;
            case P_display: if (same) s.display = parent.display; else s.display = D_INLINE; return;
            case P_width: s.width = same ? parent.width : Len{}; return;
            case P_height: s.height = same ? parent.height : Len{}; return;
            case P_max_width: s.maxWidth = same ? parent.maxWidth : Len{}; return;
            case P_min_width: s.minWidth = {}; return;
            case P_max_height: s.maxHeight = {}; return;
            case P_margin: for (Len& l : s.margin) l = {0, 0, true}; return;
            case P_padding: for (Len& l : s.padding) l = {0, 0, true}; return;
            case P_border: for (uint8_t& b : s.borderStyle) b = 0; return;
            case P_position: s.position = same ? parent.position : static_cast<uint8_t>(P_STATIC); return;
            case P_background_image: s.back = nullptr; return;
            case P_mask: case P_mask_image: case P__webkit_mask: case P__webkit_mask_image: s.masked = false; s.cut = nullptr; return;
            case P_opacity: s.opacity = 256; s.faint = false; return;
            case P_transform: case P_translate: s.moved = false; return;
            case P_z_index: s.zSet = false; return;
            case P_animation: case P_animation_name: s.animated = false; return;
            case P_box_sizing: s.borderBox = same && parent.borderBox; return;
            case P_border_radius: s.radius = same ? parent.radius : 0; return;
            case P_overflow: s.clip = s.scroll = false; return;
            case P_float: s.side = 0; return;
            default: return;
        }
    }
    auto margin = [&](int i, Bit b) { Len l; if (lengthOf(a, b, &l)) s.margin[i] = l; };
    auto padding = [&](int i, Bit b) { Len l; if (lengthOf(a, b, &l) && l.set && l.px >= 0) s.padding[i] = l; };
    auto width = [&](int i, Bit b) { int32_t w; if (borderWidth(a, b, &w)) s.border[i] = w; };
    auto style = [&](int i, Bit b) { int k = borderStyleOf(b); if (k >= 0) s.borderStyle[i] = static_cast<uint8_t>(k); };
    auto color = [&](int i, Bit b) { uint32_t c; if (cssColor(b.t, b.n, s.color, &c)) s.borderColor[i] = c; };
    auto wholeBorder = [&](int from, int to) {
        for (int i = from; i <= to; i++) { s.border[i] = 3; s.borderStyle[i] = 0; s.borderColor[i] = s.color; }
        Bit rest = v, w;
        while (nextPart(rest, 0, &w)) for (int i = from; i <= to; i++) { if (borderStyleOf(w) >= 0) style(i, w); else { width(i, w); color(i, w); } }
    };
    auto length = [&](Len& to) { Len l; if (lengthOf(a, v, &l)) to = l; };
    auto keep = [&]() -> const char* { return p.look.copy(v.t, v.n); };
    int64_t number;
    Bit w, rest = v;
    switch (prop) {
        case P_color: { uint32_t c; if (cssColor(v.t, v.n, parent.color, &c)) s.color = c; break; }
        case P_background: setBackground(s, v); setPicture(p, a, s, v, s.back); if (s.back && s.back->blend) { s.background = 0; s.gradient = false; } break;
        case P_background_color: { uint32_t c; if (cssColor(v.t, v.n, s.color, &c)) { s.background = c; s.gradient = false; } break; }
        case P_background_clip: case P__webkit_background_clip: s.letters = v.is("text"); break;
        case P_background_image: {
            Fit was, *old = s.back;
            if (old) was = *old;
            s.back = nullptr;
            bool made = false;
            while (!v.is("none") && nextPart(rest, ',', &w)) { Fit f; memset(static_cast<void*>(&f), 0, sizeof(f)); if (pictureOf(p, a, s, w, &f) && fitOf(p, s.back)) { if (old) { was.url = f.url; was.base = f.base; was.blend = f.blend; *s.back = was; } else { s.back->url = f.url; s.back->base = f.base; s.back->blend = f.blend; } made = true; break; } }
            if (!made && v.has("gradient(") && !(s.background >> 24)) setBackground(s, v);
            if (!made && old) { was.url = nullptr; was.blend = nullptr; *(s.back = old) = was; }
            break;
        }
        case P_background_position: if (Fit* f = fitOf(p, s.back)) placeOf(a, firstLayer(v), f); break;
        case P_background_position_x: if (Fit* f = fitOf(p, s.back)) { Len y = f->y; placeOf(a, firstLayer(v), f); f->y = y; } break;
        case P_background_position_y: if (Fit* f = fitOf(p, s.back)) { Len x = f->x, l; if (v.is("center")) f->y = {0, 5000, true}; else if (v.is("bottom")) f->y = {0, 10000, true}; else if (lengthOf(a, firstLayer(v), &l) && l.set) f->y = l; else f->y = {0, 0, true}; f->x = x; } break;
        case P_background_size: if (Fit* f = fitOf(p, s.back)) extentOf(a, firstLayer(v), f); break;
        case P_background_repeat: if (Fit* f = fitOf(p, s.back)) againOf(firstLayer(v), &f->again); break;
        case P_mask_position: case P__webkit_mask_position: if (Fit* f = fitOf(p, s.cut)) placeOf(a, firstLayer(v), f); break;
        case P_mask_size: case P__webkit_mask_size: if (Fit* f = fitOf(p, s.cut)) extentOf(a, firstLayer(v), f); break;
        case P_mask_repeat: case P__webkit_mask_repeat: if (Fit* f = fitOf(p, s.cut)) againOf(firstLayer(v), &f->again); break;
        case P_display:
            s.oldBox = v.is("-webkit-box") || v.is("-webkit-inline-box");
            s.display = v.is("none") ? D_NONE : v.is("block") || v.is("flow-root") ? D_BLOCK : v.is("inline") ? D_INLINE : v.is("inline-block") ? D_INLINE_BLOCK : v.is("flex") || v.is("-webkit-box") || v.is("-webkit-flex") ? D_FLEX : v.is("-webkit-inline-box") ? D_INLINE_FLEX
                : v.is("inline-flex") ? D_INLINE_FLEX : v.is("grid") ? D_GRID : v.is("inline-grid") ? D_INLINE_GRID : v.is("list-item") ? D_LIST : v.is("table") ? D_TABLE : v.is("inline-table") ? D_INLINE_TABLE : v.is("table-row") ? D_ROW
                : v.is("table-cell") ? D_CELL : v.is("table-row-group") || v.is("table-header-group") || v.is("table-footer-group") ? D_GROUP : v.is("table-caption") ? D_CAPTION : v.is("table-column") || v.is("table-column-group") ? D_COLUMN
                : v.is("contents") ? D_CONTENTS : s.display;
            break;
        case P_position: s.fixed = v.is("fixed"); s.position = v.is("absolute") || s.fixed ? P_ABSOLUTE : v.is("relative") || v.has("sticky") ? P_RELATIVE : P_STATIC; if (v.has("sticky")) s.sticky = true; break;
        case P_float: s.side = v.is("left") || v.is(s.rtl ? "inline-end" : "inline-start") ? 1 : v.is("right") || v.is(s.rtl ? "inline-start" : "inline-end") ? 2 : 0; break;
        case P_clear: s.clear = v.is("left") ? 1 : v.is("right") ? 2 : v.is("both") ? 3 : 0; break;
        case P__webkit_mask: case P_mask: // an icon cut out of a colour
            if (s.svg) { if (Pen* q = penOf(p, s, 0)) q->mask = keep(); break; }
            s.masked = !v.starts("none") && !v.is("initial"); setPicture(p, a, s, v, s.cut); break;
        case P__webkit_mask_image: case P_mask_image: {
            Fit f;
            memset(static_cast<void*>(&f), 0, sizeof(f));
            s.masked = !v.starts("none");
            if (s.masked && pictureOf(p, a, s, firstLayer(v), &f)) { if (fitOf(p, s.cut)) { s.cut->url = f.url; s.cut->base = f.base; s.cut->blend = nullptr; } } else if (s.cut) s.cut->url = nullptr;
            break;
        }
        case P_fill: case P_stroke: {
            Pen* q = penOf(p, s, prop == P_fill ? PEN_FILL : PEN_STROKE);
            if (!q) break;
            uint8_t how = PEN_SOLID;
            uint32_t c = 0;
            const char* url = nullptr;
            if (v.is("none") || v.is("transparent")) how = PEN_NONE;
            else if (v.is("currentcolor")) how = PEN_CURRENT;
            else if (v.starts("url(")) { how = PEN_URL; size_t end = skipOver(v.t, 3, v.n); url = p.look.copy(v.t, end); Bit other = Bit{v.t + end, v.n - end}.trim(); if (other.n && !cssColor(other.t, other.n, s.color, &c)) c = 0; }
            else if (v.is("context-fill") || v.is("context-stroke")) how = PEN_CURRENT;
            else if (!cssColor(v.t, v.n, s.color, &c)) { q->has &= ~(prop == P_fill ? PEN_FILL : PEN_STROKE); break; }
            if (prop == P_fill) { q->fill = c; q->fillHow = how; q->fillUrl = url; } else { q->stroke = c; q->strokeHow = how; q->strokeUrl = url; }
            break;
        }
        case P_fill_opacity: case P_stroke_opacity: case P_stop_opacity:
            if (size_t m = readNumber(v.t, v.n, &number)) {
                if (m < v.n && v.t[m] == '%') number /= 100;
                int32_t k = static_cast<int32_t>(number < 0 ? 0 : number > 1000 ? 1000 : number);
                if (Pen* q = penOf(p, s, prop == P_fill_opacity ? PEN_FILLPART : prop == P_stop_opacity ? PEN_STOPPART : PEN_STROKEPART)) (prop == P_fill_opacity ? q->fillPart : prop == P_stop_opacity ? q->stopPart : q->strokePart) = k;
            }
            break;
        case P_stroke_width: case P_stroke_dashoffset: {
            Pen* q = penOf(p, s, prop == P_stroke_width ? PEN_WIDTH : PEN_DASHAT);
            Value x;
            Around one = {p, s.fontSize, root, 100};
            if (!q || !valueOf(one, v, &x)) break;
            int64_t to = x.plain ? x.number : x.px;
            to = to > 100000000 ? 100000000 : to < -100000000 ? -100000000 : to;
            if (prop == P_stroke_width) { q->width = static_cast<int32_t>(to); q->widthPart = static_cast<int32_t>(x.part > 1000000 ? 1000000 : x.part); } else q->dashAt = static_cast<int32_t>(to);
            break;
        }
        case P_stroke_miterlimit: if (readNumber(v.t, v.n, &number)) if (Pen* q = penOf(p, s, PEN_MITER)) q->miter = static_cast<int32_t>(number < 1000 ? 1000 : number > 1000000 ? 1000000 : number); break;
        case P_stroke_linecap: if (Pen* q = penOf(p, s, PEN_CAP)) q->cap = v.is("round") ? 1 : v.is("square") ? 2 : 0; break;
        case P_stroke_linejoin: if (Pen* q = penOf(p, s, PEN_JOIN)) q->join = v.is("round") ? 1 : v.is("bevel") ? 2 : 0; break;
        case P_stroke_dasharray: if (Pen* q = penOf(p, s, PEN_DASH)) q->dash = v.is("none") ? nullptr : keep(); break;
        case P_fill_rule: if (Pen* q = penOf(p, s, PEN_RULE)) q->odd = v.is("evenodd"); break;
        case P_clip_rule: if (Pen* q = penOf(p, s, PEN_CLIPRULE)) q->clipOdd = v.is("evenodd"); break;
        case P_text_anchor: if (Pen* q = penOf(p, s, PEN_ANCHOR)) q->anchor = v.is("middle") ? 1 : v.is("end") ? 2 : 0; break;
        case P_stop_color: if (Pen* q = penOf(p, s, PEN_STOP)) { q->stopCurrent = v.is("currentcolor"); if (!q->stopCurrent && !cssColor(v.t, v.n, s.color, &q->stop)) q->has &= ~PEN_STOP; } break;
        case P_animation: case P_animation_name: s.animated = !v.is("none") && !v.starts("none ") && !v.has("infinite") && !v.has("paused"); break; // one that ends: it leaves things visible
        case P_animation_play_state: if (v.has("paused")) s.animated = false; break;
        case P_z_index: s.zSet = readNumber(v.t, v.n, &number) != 0; if (s.zSet) s.z = static_cast<int32_t>(number / 1000 > 2000000000 ? 2000000000 : number / 1000 < -2000000000 ? -2000000000 : number / 1000); break;
        case P_scale: {
            if (v.is("0")) s.wipe = true;
            s.moreX = s.moreY = 0;
            Bit r = v, one;
            for (int i = 0; i < 2 && nextPart(r, 0, &one); i++) if (size_t m = readNumber(one.t, one.n, &number)) { int by = static_cast<int>(number < -20000 ? -20000 : number > 20000 ? 20000 : number) / (m < one.n && one.t[m] == '%' ? 100 : 1) - 1000; if (i) s.moreY = by; else s.moreX = s.moreY = by; }
            break;
        }
        case P_transform_origin: {
            Bit r = v, one;
            for (int i = 0; i < 2 && nextPart(r, 0, &one); i++) {
                Len l = {};
                bool down = i == 1;
                if (one.is("top") || one.is("bottom")) down = true; else if (one.is("left") || one.is("right")) down = false;
                if (one.is("left") || one.is("top")) l = {0, 0, true}; else if (one.is("right") || one.is("bottom")) lengthOf(a, Bit{"100%", 4}, &l); else if (!one.is("center")) lengthOf(a, one, &l);
                (down ? s.fromY : s.fromX) = l;
            }
            break;
        }
        case P_translate: case P_transform: {
            s.shiftX = s.shiftY = {0, 0, true};
            if (prop == P_transform) s.moreX = s.moreY = 0;
            s.moved = !v.is("none");
            if (prop == P_translate) { twoSides(v, 0, 1, [&](int i, Bit b) { Len l; if (lengthOf(a, b, &l) && l.set) (i ? s.shiftY : s.shiftX) = l; }); Bit x, y, r = v; if (nextPart(r, 0, &x) && !nextPart(r, 0, &y)) s.shiftY = {0, 0, true}; break; }
            while (rest.n) { // one function after the other
                size_t open = 0, end;
                while (open < rest.n && rest.t[open] != '(') open++;
                if (open == rest.n) break;
                int deep = 0;
                for (end = open; end < rest.n; end++) { if (rest.t[end] == '(') deep++; else if (rest.t[end] == ')' && !--deep) break; }
                w = {rest.t, end}; // without its last bracket
                rest = Bit{rest.t + (end < rest.n ? end + 1 : end), rest.n - (end < rest.n ? end + 1 : end)};
                Bit args = {w.t + open + 1, w.n - open - 1}, one;
                Bit name = Bit{w.t, open}.trim();
                Len l[6] = {};
                int count = 0;
                bool matrix = name.is("matrix"), none = false;
                for (; count < 6 && nextPart(args, ',', &one); count++) if (matrix) { if (readNumber(one.t, one.n, &number)) l[count] = {rounded(scaled(a, number)), 0, true}; } else lengthOf(a, one, &l[count]);
                auto more = [](Len& to, const Len& by) { to.px += by.px; to.part += by.part; };
                if (name.is("translate") || name.is("translate3d")) { more(s.shiftX, l[0]); more(s.shiftY, l[1]); }
                else if (name.is("translatex")) more(s.shiftX, l[0]);
                else if (name.is("translatey")) more(s.shiftY, l[0]);
                else if (matrix) { more(s.shiftX, l[4]); more(s.shiftY, l[5]); }
                else if (name.starts("scale")) {
                    none = readNumber(w.t + open + 1, w.n - open - 1, &number) && !number;
                    int by[2] = {1000, 1000}, k = 0;
                    Bit from = {w.t + open + 1, w.n - open - 1}, one2;
                    while (k < 2 && nextPart(from, ',', &one2)) if (readNumber(one2.t, one2.n, &number)) by[k++] = static_cast<int>(number < -20000 ? -20000 : number > 20000 ? 20000 : number); else break;
                    if (k == 1) by[1] = by[0];
                    if (name.is("scalex")) by[1] = 1000; else if (name.is("scaley")) { by[1] = by[0]; by[0] = 1000; }
                    s.moreX = by[0] - 1000; s.moreY = by[1] - 1000;
                }
                if (none) s.wipe = true;
            }
            break;
        }
        case P_opacity: if (size_t m = readNumber(v.t, v.n, &number)) { if (m < v.n && v.t[m] == '%') number /= 100; s.faint = number < 20; s.opacity = static_cast<uint16_t>(number <= 0 ? 0 : number >= 1000 ? 256 : number * 256 / 1000); } break;
        case P_pointer_events: s.through = v.is("none"); break;
        case P_visibility: s.hidden = v.is("hidden") || v.is("collapse"); break;
        case P_overflow: case P_overflow_x: case P_overflow_y: s.clip = v.starts("hidden") || v.is("clip"); s.scroll = v.has("auto") || v.has("scroll"); break;
        case P_clip: { Bit in = v.inside(); s.wipe = v.starts("rect(") && (in.starts("0") || in.starts("1px")) && !in.has("auto"); break; }
        case P_clip_path: if (s.svg) { if (Pen* q = penOf(p, s, 0)) q->clip = keep(); break; } s.wipe = v.is("inset(50%)") || v.is("inset(100%)") || v.is("circle(0)"); break;
        case P_box_sizing: s.borderBox = v.is("border-box"); break;
        case P_width: length(s.width); break;
        case P_height: length(s.height); break;
        case P_min_width: length(s.minWidth); break;
        case P_max_width: length(s.maxWidth); break;
        case P_min_height: length(s.minHeight); break;
        case P_max_height: length(s.maxHeight); break;
        case P_top: length(s.inset[0]); break;
        case P_right: length(s.inset[1]); break;
        case P_bottom: length(s.inset[2]); break;
        case P_left: length(s.inset[3]); break;
        case P_inset_block_start: length(s.inset[0]); break;
        case P_inset_inline_end: length(s.inset[s.rtl ? 3 : 1]); break;
        case P_inset_block_end: length(s.inset[2]); break;
        case P_inset_inline_start: length(s.inset[s.rtl ? 1 : 3]); break;
        case P_inset_inline: twoSides(v, 3, 1, [&](int i, Bit b) { Len l; if (lengthOf(a, b, &l)) s.inset[i] = l; }); break;
        case P_inset_block: twoSides(v, 0, 2, [&](int i, Bit b) { Len l; if (lengthOf(a, b, &l)) s.inset[i] = l; }); break;
        case P_inset: fourSides(v, [&](int i, Bit b) { Len l; if (lengthOf(a, b, &l)) s.inset[i] = l; }); break;
        case P_margin: fourSides(v, margin); break;
        case P_margin_top: case P_margin_block_start: margin(0, v); break;
        case P_margin_right: margin(1, v); break;
        case P_margin_inline_end: margin(s.rtl ? 3 : 1, v); break;
        case P_margin_bottom: case P_margin_block_end: margin(2, v); break;
        case P_margin_left: margin(3, v); break;
        case P_margin_inline_start: margin(s.rtl ? 1 : 3, v); break;
        case P_margin_block: twoSides(v, 0, 2, margin); break;
        case P_margin_inline: twoSides(v, s.rtl ? 1 : 3, s.rtl ? 3 : 1, margin); break;
        case P_padding: fourSides(v, padding); break;
        case P_padding_top: case P_padding_block_start: padding(0, v); break;
        case P_padding_right: padding(1, v); break;
        case P_padding_inline_end: padding(s.rtl ? 3 : 1, v); break;
        case P_padding_bottom: case P_padding_block_end: padding(2, v); break;
        case P_padding_left: padding(3, v); break;
        case P_padding_inline_start: padding(s.rtl ? 1 : 3, v); break;
        case P_padding_block: twoSides(v, 0, 2, padding); break;
        case P_padding_inline: twoSides(v, s.rtl ? 1 : 3, s.rtl ? 3 : 1, padding); break;
        case P_border: wholeBorder(0, 3); break;
        case P_border_top: wholeBorder(0, 0); break;
        case P_border_right: wholeBorder(1, 1); break;
        case P_border_bottom: wholeBorder(2, 2); break;
        case P_border_left: wholeBorder(3, 3); break;
        case P_border_width: fourSides(v, width); break;
        case P_border_style: fourSides(v, style); break;
        case P_border_color: fourSides(v, color); break;
        case P_border_top_width: width(0, v); break;
        case P_border_right_width: width(1, v); break;
        case P_border_bottom_width: width(2, v); break;
        case P_border_left_width: width(3, v); break;
        case P_border_top_style: style(0, v); break;
        case P_border_right_style: style(1, v); break;
        case P_border_bottom_style: style(2, v); break;
        case P_border_left_style: style(3, v); break;
        case P_border_top_color: color(0, v); break;
        case P_border_right_color: color(1, v); break;
        case P_border_bottom_color: color(2, v); break;
        case P_border_left_color: color(3, v); break;
        case P_border_radius: case P_border_top_left_radius: if (nextPart(rest, 0, &w)) { Len l; if (lengthOf(a, w, &l)) s.radius = l.part >= 4000 ? 10000 : l.px < 0 ? 0 : l.px; } break;
        case P_border_collapse: if (v.is("collapse")) s.cellSpacing = 0; break;
        case P_border_spacing: if (nextPart(rest, 0, &w)) { int32_t n; if (pixels(a, w, &n) && n >= 0) s.cellSpacing = n; } break;
        case P_font_size: {
            static const struct { const char* name; int px; } SIZES[] = {{"xx-small", 9}, {"x-small", 10}, {"small", 13}, {"medium", 16}, {"large", 18}, {"x-large", 24}, {"xx-large", 32}};
            int64_t to = 0;
            for (auto& k : SIZES) if (v.is(k.name)) to = scaled(a, k.px * 1000);
            if (v.is("smaller")) to = parent.fontSize * 833;
            if (v.is("larger")) to = parent.fontSize * 1200;
            Value x;
            Around up = {p, parent.fontSize, root, 0, s.room};
            if (!to && valueOf(up, v, &x) && !x.plain) to = x.px + x.part * parent.fontSize / 100;
            if (to > 0) { s.fontSize = rounded(to); if (s.fontSize < 6) s.fontSize = 6; if (s.fontSize > 400) s.fontSize = 400; } else if (v.is("0") || v.is("0px")) s.fontSize = 1;
            break;
        }
        case P_font_weight: if (v.is("bold") || v.is("bolder") || (readNumber(v.t, v.n, &number) && number >= 600000)) s.face |= F_BOLD; else s.face &= static_cast<uint8_t>(~F_BOLD); break;
        case P_font_style: if (v.is("italic") || v.starts("oblique")) s.face |= F_ITALIC; else s.face &= static_cast<uint8_t>(~F_ITALIC); break;
        case P_font_family: if (v.has("mono") || v.has("courier") || v.has("consol") || v.has("menlo")) s.face |= F_MONO; else s.face &= static_cast<uint8_t>(~F_MONO); break;
        case P_font: { // [style weight] size[/line] family
            s.face = 0;
            bool sized = false;
            while (nextPart(rest, 0, &w)) {
                if (w.is("bold") || w.is("600") || w.is("700") || w.is("800") || w.is("900")) { s.face |= F_BOLD; continue; }
                if (w.is("italic")) { s.face |= F_ITALIC; continue; }
                if (w.is("normal") || w.is("400") || w.is("500") || w.is("300")) continue;
                Bit size, all = w;
                if (nextPart(all, '/', &size)) { apply(p, s, parent, P_font_size, size, root); if (all.n) apply(p, s, parent, P_line_height, all, root); sized = true; }
                break;
            }
            if (sized) apply(p, s, parent, P_font_family, rest, root);
            break;
        }
        case P_line_height: {
            Value x;
            if (v.is("normal")) s.lineHeight = -320;
            else if (valueOf(a, v, &x)) { int64_t l = x.plain ? -x.number * 256 / 1000 : rounded(x.px + x.part * s.fontSize / 100); if (l > -5120 && l < 2000) s.lineHeight = static_cast<int32_t>(l); }
            break;
        }
        case P_text_align: s.align = v.is("center") || v.is("-webkit-center") ? AL_CENTER : v.is("right") || v.is("-webkit-right") || v.is(s.rtl ? "start" : "end") ? AL_END : v.is("left") || v.is("-webkit-left") ? AL_STRETCH : AL_START; break; // AL_STRETCH: left, even where lines run to the left
        case P_direction: s.rtl = v.is("rtl"); break;
        case P_text_indent: { int32_t n; if (pixels(a, v, &n)) s.indent = n; break; }
        case P_text_transform: s.transform = v.is("uppercase") ? 1 : v.is("lowercase") ? 2 : v.is("capitalize") ? 3 : 0; break;
        case P_text_decoration: case P_text_decoration_line: if (v.has("none")) s.lines = 0; else s.lines = static_cast<uint8_t>((v.has("underline") ? F_UNDER : 0) | (v.has("line-through") ? F_STRIKE : 0)); break;
        case P_white_space: s.white = v.is("pre") ? W_PRE : v.is("nowrap") ? W_NOWRAP : v.is("pre-wrap") || v.is("break-spaces") ? W_PREWRAP : v.is("pre-line") ? W_PRELINE : W_NORMAL; break;
        case P_vertical_align: s.vertical = v.is("top") ? V_TOP : v.is("text-top") ? V_TEXTTOP : v.is("text-bottom") ? V_TEXTBOTTOM : v.is("middle") ? V_MIDDLE : v.is("bottom") ? V_BOTTOM : v.is("sub") ? V_SUB : v.is("super") ? V_SUPER : V_BASE; break;
        case P_list_style: case P_list_style_type:
            while (nextPart(rest, 0, &w)) {
                int k = w.is("none") ? 0 : w.is("disc") ? 1 : w.is("circle") ? 2 : w.is("square") ? 3 : w.is("decimal") || w.is("decimal-leading-zero") ? 4 : w.is("lower-alpha") || w.is("lower-latin") ? 5 : w.is("upper-alpha") || w.is("upper-latin") ? 6 : w.is("lower-roman") ? 7 : -1;
                if (k >= 0) s.list = static_cast<uint8_t>(k);
            }
            break;
        case P__webkit_box_orient: s.boxDown = v.is("vertical") || v.is("block-axis"); break;
        case P__webkit_line_clamp: case P_line_clamp: { int n = 0; for (size_t i = 0; i < v.n && v.t[i] >= '0' && v.t[i] <= '9' && n < 100; i++) n = n * 10 + v.t[i] - '0'; s.clamp = static_cast<uint8_t>(n); break; }
        case P_flex_direction: s.column = v.starts("column"); s.reverse = v.has("reverse"); break;
        case P_flex_wrap: s.wrap = v.starts("wrap"); break;
        case P_flex_flow: while (nextPart(rest, 0, &w)) { if (w.has("wrap")) s.wrap = w.starts("wrap"); else { s.column = w.starts("column"); s.reverse = w.has("reverse"); } } break;
        case P_flex_grow: if (readNumber(v.t, v.n, &number)) s.grow = static_cast<int32_t>(number < 0 ? 0 : number > 1000000 ? 1000000 : number); break;
        case P_flex_shrink: if (readNumber(v.t, v.n, &number)) s.shrink = static_cast<int32_t>(number < 0 ? 0 : number > 1000000 ? 1000000 : number); break;
        case P_flex_basis: length(s.basis); break;
        case P_flex: {
            if (v.is("none")) { s.grow = s.shrink = 0; s.basis = {}; break; }
            if (v.is("auto")) { s.grow = s.shrink = 1000; s.basis = {}; break; }
            int count = 0;
            s.shrink = 1000;
            s.basis = {0, 0, true};
            while (nextPart(rest, 0, &w)) {
                size_t m = readNumber(w.t, w.n, &number);
                if (m == w.n && m && count < 2) { (count++ ? s.shrink : s.grow) = static_cast<int32_t>(number < 0 ? 0 : number > 1000000 ? 1000000 : number); }
                else { Len l; if (lengthOf(a, w, &l)) s.basis = l; }
            }
            break;
        }
        case P_content: s.says = keep(); s.saysLen = v.n; break;
        case P_order: if (readNumber(v.t, v.n, &number)) s.order = static_cast<int32_t>(number / 1000); break;
        case P_justify_content: s.justify = alignOf(v, s.justify); break;
        case P_align_content: s.content = alignOf(v, s.content); break;
        case P_align_items: s.items = alignOf(v, s.items); break;
        case P_align_self: s.self = alignOf(v, s.self); break;
        case P_place_items: if (nextPart(rest, 0, &w)) { s.items = alignOf(w, s.items); s.itemsAcross = alignOf(rest.trim().n ? rest.trim() : w, s.itemsAcross); } break;
        case P_place_self: if (nextPart(rest, 0, &w)) { s.self = alignOf(w, s.self); s.selfAcross = alignOf(rest.trim().n ? rest.trim() : w, s.selfAcross); } break;
        case P_justify_items: s.itemsAcross = alignOf(v, s.itemsAcross); break;
        case P_justify_self: s.selfAcross = alignOf(v, s.selfAcross); break;
        case P_place_content: if (nextPart(rest, 0, &w)) s.justify = s.content = alignOf(rest.trim().n ? rest.trim() : w, s.justify); break;
        case P_gap: case P_grid_gap: twoSides(v, 0, 1, [&](int i, Bit b) { Len l; if (lengthOf(a, b, &l)) (i ? s.gapX : s.gapY) = l; }); break;
        case P_column_gap: case P_grid_column_gap: length(s.gapX); break;
        case P_row_gap: case P_grid_row_gap: length(s.gapY); break;
        case P_grid_template_columns: s.columns = keep(); break;
        case P_grid_template_areas: s.areas = apart(p, keep()); break;
        case P_aspect_ratio: { // 16 / 9, 1.5, auto, auto 4 / 3
            int64_t a = 0, b = 1000;
            s.aspect = 0;
            s.aspectOwn = v.has("auto");
            for (size_t i = 0, k = 0; i < v.n && k < 2;) { const size_t m = readNumber(v.t + i, v.n - i, k ? &b : &a); if (m) { i += m; k++; } else i++; }
            if (a > 0 && b > 0) s.aspect = static_cast<int32_t>(a * 1000 / b < 1 ? 1 : a * 1000 / b > 1000000 ? 1000000 : a * 1000 / b);
            break;
        }
        case P_grid_template_rows: s.rowTracks = keep(); break;
        case P_grid_auto_columns: s.autoCols = keep(); break;
        case P_grid_auto_rows: s.autoRows = keep(); break;
        case P_grid_auto_flow: s.gridDown = v.has("column"); break;
        case P_grid: case P_grid_template: { // rows / columns, where rows may be "a b" 40px "c d" 1fr
            Bit rows, part;
            if (!nextPart(rest, '/', &rows)) break;
            Bit cols = rest.trim();
            auto held = [&](Bit b) { return b.n && !b.is("none") ? p.look.copy(b.t, b.n) : nullptr; };
            auto without = [&](Bit b) { char w[200]; size_t n = 0; Bit k; while (nextPart(b, 0, &k)) if (!k.is("auto-flow") && !k.is("dense") && n + k.n + 1 < sizeof(w)) { memcpy(w + n, k.t, k.n); n += k.n; w[n++] = ' '; } return n ? p.look.copy(w, n - 1) : nullptr; };
            if (prop == P_grid) { s.gridDown = false; s.autoCols = s.autoRows = s.rowTracks = s.columns = s.areas = nullptr; }
            if (rows.has("auto-flow")) { s.autoRows = without(rows); s.columns = held(cols); break; }
            if (cols.has("auto-flow")) { s.gridDown = true; s.autoCols = without(cols); s.rowTracks = held(rows); break; }
            if (cols.n) s.columns = held(cols);
            if (!rows.has("\"") && !rows.has("'")) { s.rowTracks = held(rows); break; }
            s.areas = apart(p, p.look.copy(rows.t, rows.n));
            char sizes[300];
            size_t n = 0;
            bool open = false; // a row whose size has not come
            for (Bit r = rows; nextPart(r, 0, &part) && n + part.n + 8 < sizeof(sizes);) {
                const bool name = *part.t == '"' || *part.t == '\'';
                if (name) { // "a b""c d"40px may be written without blanks
                    size_t i = 0;
                    while (i < part.n && (part.t[i] == '"' || part.t[i] == '\'') && n + 6 < sizeof(sizes)) {
                        const char q = part.t[i++];
                        while (i < part.n && part.t[i] != q) i++;
                        i++;
                        if (open) { memcpy(sizes + n, "auto ", 5); n += 5; }
                        open = true;
                    }
                    if (i >= part.n || n + part.n + 8 >= sizeof(sizes)) continue;
                    part = Bit{part.t + i, part.n - i};
                }
                if (*part.t != '[') open = false;
                memcpy(sizes + n, part.t, part.n); n += part.n; sizes[n++] = ' ';
            }
            s.rowTracks = n ? p.look.copy(sizes, n) : nullptr;
            break;
        }
        case P_grid_area: s.area = keep(); break;
        case P_container_type: s.contains = v.is("size") ? 2 : v.has("inline-size") ? 1 : 0; break;
        case P_container_name: s.roomName = v.is("none") ? nullptr : keep(); break;
        case P_container: if (nextPart(rest, '/', &w)) { w = w.trim(); s.roomName = w.is("none") ? nullptr : p.look.copy(w.t, w.n); rest = rest.trim(); s.contains = rest.is("size") ? 2 : rest.has("inline-size") ? 1 : 0; } break;
        case P_grid_column: s.gridColumn = keep(); break;
        case P_grid_row: s.gridRow = keep(); break;
        case P_grid_column_start: case P_grid_column_end: case P_grid_row_start: case P_grid_row_end: { // the other half stays
            const char*& to = prop == P_grid_column_start || prop == P_grid_column_end ? s.gridColumn : s.gridRow;
            Bit all = {to ? to : "", to ? strlen(to) : 0}, half[2] = {{"auto", 4}, {"auto", 4}};
            for (int i = 0; i < 2 && nextPart(all, '/', &w); i++) half[i] = w.trim();
            half[prop == P_grid_column_end || prop == P_grid_row_end] = v;
            Buffer b;
            if (b.append(half[0].t, half[0].n) && b.append(" / ") && b.append(half[1].t, half[1].n)) to = p.look.copy(b.text(), b.len);
            b.release();
            break;
        }
        case P_outline: case P_outline_style: case P_outline_width: s.noRing = v.is("0") || v.is("0px") || v.is("none") || v.starts("none ") || v.has(" none") || v.starts("0 "); break;
        default: break;
    }
}

// ---------------------------------------------------------------------------
// The browser's own sheet, and what old attributes mean
// ---------------------------------------------------------------------------
static const char OWN[] =
    "html,address,article,aside,blockquote,body,center,dd,details,dialog,dir,div,dl,dt,fieldset,figcaption,figure,footer,form,frameset,h1,h2,h3,h4,h5,h6,header,hr,legend,main,menu,nav,noframes,ol,optgroup,p,pre,section,summary,ul,xmp,search,hgroup{display:block}"
    "slot{display:contents}head,script,style,template,link,meta,title,base,area,map,datalist,noembed,param,source,track,audio:not([controls]),object,embed,dialog:not([open]),[hidden],progress,meter,rp,input[type=hidden]{display:none}"
    "body{margin:8px}p,dl,blockquote,figure,ul,ol,menu,dir,pre,xmp{margin:1em 0}li{display:list-item}ul,ol,menu,dir{padding-inline-start:40px}ul,menu,dir{list-style:disc}ol{list-style:decimal}li>ul,li>ol{margin:0}ul ul{list-style:circle}ul ul ul{list-style:square}"
    "dd{margin-inline-start:40px}blockquote,figure{margin-left:40px;margin-right:40px}h1{font-size:2em;margin:.67em 0}h2{font-size:1.5em;margin:.83em 0}h3{font-size:1.17em;margin:1em 0}h4{margin:1.33em 0}h5{font-size:.83em;margin:1.67em 0}h6{font-size:.67em;margin:2.33em 0}"
    "h1,h2,h3,h4,h5,h6,b,strong,th,dt b{font-weight:bold}i,em,cite,dfn,var,address{font-style:italic}code,kbd,samp,tt,pre,xmp{font-family:monospace}pre,xmp{white-space:pre}u,ins{text-decoration:underline}s,strike,del{text-decoration:line-through}"
    "a[href]{color:#0b57c4;text-decoration:underline}small{font-size:smaller}big{font-size:larger}sub{vertical-align:sub;font-size:smaller}sup{vertical-align:super;font-size:smaller}mark{background:#ffef9e;color:#000}center{text-align:center}"
    "hr{border-top:1px solid #aaa;margin:.5em 0}table{display:table;border-spacing:2px;text-align:left;font-size:inherit}caption{display:table-caption;text-align:center}thead,tbody,tfoot{display:table-row-group}tr{display:table-row}td,th{display:table-cell;padding:1px;vertical-align:middle}"
    "th{text-align:center}col,colgroup{display:table-column}img,svg,video,audio{display:inline-block}"
    "input,textarea,select,button{display:inline-block;font-size:14px;color:#111;line-height:1.3;text-align:left;font-weight:normal;font-style:normal;white-space:nowrap;text-transform:none}"
    "input,textarea,select{background:#fff;border:1px solid #8a93a0;border-radius:4px;padding:4px 6px;box-sizing:border-box}button,input[type=submit],input[type=button],input[type=reset]{background:#e9ecf1;border:1px solid #9aa3b0;border-radius:4px;padding:4px 12px;text-align:center;box-sizing:border-box}"
    "input[type=checkbox],input[type=radio]{margin:3px;padding:0}input[type=image]{border:0;padding:0;background:none}textarea{font-family:monospace;white-space:pre-wrap}fieldset{border:1px solid #bbb;padding:.4em .8em;margin:0 2px}legend{padding:0 4px}"
    "summary{display:list-item;list-style:disc}iframe{border:2px solid #bbb;color:#666}figcaption{font-size:.95em}";

static void ownLength(const Around& a, const char* v, Len& to) { // width="50%", "300"
    if (!v) return;
    int64_t x;
    size_t n = strlen(v), m = readNumber(v, n, &x);
    if (!m || x < 0) return;
    if (v[m] == '%') to = {0, static_cast<int32_t>(x / 10 > 100000 ? 100000 : x / 10), true}; else to = {rounded(scaled(a, x)), 0, true};
}
static void ownColor(const char* v, uint32_t* to) {
    uint32_t c;
    if (v && (cssColor(v, strlen(v), 0xFF000000, &c) || hexColor(v, strlen(v), &c))) *to = c;
}
static void apply(Page& p, Style& s, const Style& parent, uint8_t prop, Bit v, int root);
static void attributes(Page& p, Elem* n, Style& s, const Style& up, int root) {
    if (!n->attrs) return;
    Around a = {p, s.fontSize, root, 0, s.room};
    Tag t = n->tag;
    if (n->svg) {
        for (const Attr* k = n->attrs; k; k = k->next) {
            Bit name = {k->name, strlen(k->name)}, v = Bit{k->value, strlen(k->value)}.trim();
            Prop q = propOf(name);
            char size[32];
            if (!v.n) continue;
            Buffer text;
            if (v.has("var(")) { if (putVars(s, v, text, 0)) v = Bit{text.text(), text.len}.trim(); else v.n = 0; }
            if (!v.n) { text.release(); continue; }
            if (q == P_font_size && isDigit(v.t[v.n - 1]) && v.n < 28) { memcpy(size, v.t, v.n); memcpy(size + v.n, "px", 2); v = {size, v.n + 2}; }
            if (q == P_fill || q == P_stroke || q == P_color || (q >= P_fill_opacity && q <= P_fill_rule) || (q >= P_stroke_dasharray && q <= P_stroke_width) || q == P_clip_rule || q == P_clip_path || q == P_mask || q == P_opacity || q == P_stop_color || q == P_stop_opacity
                || q == P_text_anchor || q == P_display || q == P_visibility || q == P_font_size || q == P_font_weight || q == P_font_family || q == P_font_style) apply(p, s, up, q, v, root);
            text.release();
        }
        if (t == T_SVG && !(n->parent && n->parent->svg)) for (int i = 0; i < 2; i++) if (const char* v = attrOf(n, i ? "height" : "width")) {
            Len l;
            size_t m = strlen(v);
            int64_t x;
            if (readNumber(v, m, &x) == m) ownLength(a, v, i ? s.height : s.width); else if (lengthOf(a, {v, m}, &l) && l.set) (i ? s.height : s.width) = l;
        }
        return;
    }
    if (t == T_IFRAME) if (const char* b = attrOf(n, "frameborder")) if (*b == '0' || *b == 'n') for (uint8_t& k : s.borderStyle) k = 0;
    if (t == T_IMG || t == T_VIDEO || t == T_TABLE || t == T_TD || t == T_TH || t == T_HR || t == T_COL || t == T_IFRAME) {
        ownLength(a, attrOf(n, "width"), s.width);
        if (t != T_TABLE && t != T_COL) ownLength(a, attrOf(n, "height"), s.height);
    }
    if (t == T_TABLE || t == T_TR || t == T_TD || t == T_TH || t == T_BODY || t == T_TBODY || t == T_THEAD) ownColor(attrOf(n, "bgcolor"), &s.background);
    if (t == T_BODY) ownColor(attrOf(n, "text"), &s.color);
    if (t == T_FONT) {
        ownColor(attrOf(n, "color"), &s.color);
        if (const char* z = attrOf(n, "size")) {
            static const int SIZES[8] = {10, 10, 13, 16, 18, 24, 32, 48};
            int k = z[0] == '+' ? 3 + z[1] - '0' : z[0] == '-' ? 3 - (z[1] - '0') : z[0] - '0';
            s.fontSize = rounded(scaled(a, SIZES[k < 1 ? 1 : k > 7 ? 7 : k] * 1000));
        }
        if (const char* f = attrOf(n, "face")) if (findText(f, "ono") || findText(f, "ourier")) s.face |= F_MONO;
    }
    if (const char* v = attrOf(n, "align")) {
        Bit b = {v, strlen(v)};
        if (t == T_IMG || t == T_TABLE) { if (t == T_TABLE && b.is("center")) s.margin[1] = s.margin[3] = {}; else s.side = b.is("left") ? 1 : b.is("right") ? 2 : 0; }
        else if (t != T_FONT) s.align = b.is("center") || b.is("middle") ? AL_CENTER : b.is("right") ? AL_END : AL_START;
    }
    if (const char* v = attrOf(n, "valign")) { Bit b = {v, strlen(v)}; s.vertical = b.is("top") ? V_TOP : b.is("bottom") ? V_BOTTOM : V_MIDDLE; }
    if (t == T_TD || t == T_TH) {
        if (attrOf(n, "nowrap")) s.white = W_NOWRAP;
        const Elem* table = n->parent;
        while (table && table->tag != T_TABLE) table = table->parent;
        if (table) {
            uint32_t v;
            if (const char* c = attrOf(table, "cellpadding")) if (parseNumber(c, &v, 200)) for (Len& l : s.padding) l = {rounded(scaled(a, v * 1000)), 0, true};
            if (const char* c = attrOf(table, "border")) if (strcmp(c, "0") != 0) for (int i = 0; i < 4; i++) { s.border[i] = 1; s.borderStyle[i] = 1; s.borderColor[i] = 0xFF999999; }
        }
    }
    if (t == T_TABLE) {
        uint32_t v;
        if (const char* c = attrOf(n, "cellspacing")) if (parseNumber(c, &v, 200)) s.cellSpacing = rounded(scaled(a, v * 1000));
        if (const char* c = attrOf(n, "border")) if (parseNumber(c, &v, 100) && v) for (int i = 0; i < 4; i++) { s.border[i] = static_cast<int32_t>(v); s.borderStyle[i] = 1; s.borderColor[i] = 0xFF999999; }
    }
    if (t == T_OL) if (const char* v = attrOf(n, "type")) s.list = *v == 'a' ? 5 : *v == 'A' ? 6 : *v == 'i' ? 7 : 4;
}

// ---------------------------------------------------------------------------
// The cascade
// ---------------------------------------------------------------------------
struct Match { const Rule* rule; uint32_t key, place; };
void lookFresh(Page& p) {
    for (Elem* n = p.html; n; n = nextDeep(n, p.html)) n->style = nullptr;
    p.sheets = nullptr;
    for (int i = 0; i < p.shadows.n; i++) if (p.shadows.at[i]->shadow) p.shadows.at[i]->shadow->uses = nullptr;
    p.group = nullptr;
    p.nothing = nullptr;
    p.memo.n = 0;
    p.scope = nullptr;
    p.ruleCount = 0;
    p.stateRules = 0;
    p.items.n = p.clips.n = 0; // they show what is no more
    p.look.release();
    p.near.n = p.stated.n = p.having.n = 0;
    p.havingSide = false;
    for (int i = 0; i < p.hosts.n; i++) { Elem* n = p.hosts.at[i]; n->listed = false; for (Elem* k : n->extra) if (k) k->style = nullptr; }
    p.hosts.n = 0;
    p.faded = false;
    p.sheetsStale = true;
}
static void transform(char* c, uint32_t n, int how) { // 1: capitals, 2: small letters, 3: capitals first
    bool first = true;
    for (uint32_t i = 0; i < n; i++) {
        bool letter = (c[i] >= 'a' && c[i] <= 'z') || (c[i] >= 'A' && c[i] <= 'Z');
        if (letter && (how == 1 || (how == 3 && first)) && c[i] >= 'a') c[i] = static_cast<char>(c[i] - 32); else if (letter && how == 2) c[i] = lowerChar(c[i]);
        first = isBlank(c[i]) || c[i] == '-' || c[i] == '(';
    }
}
// What `content:` says, as text. False: there is nothing to show at all.
static bool saidText(const Elem* n, const Style& s, Buffer& out) {
    if (!s.says) return false;
    Bit v = {s.says, s.saysLen}, w;
    if (v.is("none") || v.is("normal")) return false;
    const char* t = v.t;
    for (size_t i = 0; i < v.n;) {
        if (t[i] == '/') break; // what follows is to be read aloud
        if (t[i] == '"' || t[i] == '\'') {
            char q = t[i++];
            while (i < v.n && t[i] != q) {
                if (t[i] != '\\') { out.append(t + i++, 1); continue; }
                uint32_t c = 0;
                size_t k = ++i;
                for (; i < v.n && i < k + 6; i++) { char h = lowerChar(t[i]); if (isDigit(h)) c = c * 16 + static_cast<uint32_t>(h - '0'); else if (h >= 'a' && h <= 'f') c = c * 16 + static_cast<uint32_t>(h - 'a' + 10); else break; }
                if (i == k) { if (i < v.n) out.append(t + i++, 1); continue; }
                if (i < v.n && isBlank(t[i])) i++;
                char u[4];
                if (c && c < 0x110000 && (c < 0xD800 || c > 0xF8FF) && c < 0xF0000) out.append(u, static_cast<size_t>(putChar8(c, u))); // not the signs of fonts that are never loaded
            }
            i++;
            continue;
        }
        size_t k = skipOver(t, i, v.n);
        w = {t + i, k - i};
        if (w.starts("attr(")) {
            char name[64];
            size_t e = 5, m = 0;
            while (e < w.n && isBlank(w.t[e])) e++;
            for (; e < w.n && m < sizeof(name) - 1 && w.t[e] != ')' && w.t[e] != ',' && !isBlank(w.t[e]); e++) name[m++] = lowerChar(w.t[e]);
            name[m] = '\0';
            if (const char* a = attrOf(n, name)) out.append(a, strlen(a));
            while (k < v.n && t[k - 1] != ')') k++;
        } else if (w.starts("open-quote")) out.append("\xE2\x80\x9C", 3);
        else if (w.starts("close-quote")) out.append("\xE2\x80\x9D", 3);
        i = k > i ? k : i + 1;
    }
    return true;
}
// ---- The tree as it is shown: with shadow trees, and what their slots show ----
static Elem* shownFirst(const Elem* n) { return isHost(n) ? n->shadow->first : n->given ? n->given : n->first; }
static Elem* afterShown(const Elem* n, const Elem* top) {
    for (; n && n != top; n = shownParent(n)) if (Elem* k = n->slot && n->parent && isHost(n->parent) ? n->nextIn : n->next) return k;
    return nullptr;
}
static Elem* nextShown(const Elem* n, const Elem* top) { Elem* k = shownFirst(n); return k ? k : afterShown(n, top); }
static uint32_t sumOf(const Elem* slot) { uint32_t h = 0; for (const Elem* k = slot->given; k; k = k->nextIn) h = h * 31 + static_cast<uint32_t>(reinterpret_cast<uintptr_t>(k) >> 4) + 1; return h; }
static Style* nothingOf(Page& p) { if (!p.nothing && (p.nothing = p.look.make<Style>())) p.nothing->display = D_NONE; return p.nothing; }
static void unshown(Elem* n, Style* nothing) { for (Elem* c = n->first; c; c = c->next) for (Elem* k = c; k; k = nextDeep(k, c)) { k->style = nothing; k->boxed = false; } }
static void giveSlots(Page& p) { // which child is shown by which slot
    if (!p.slotsStale) return;
    p.slotsStale = false;
    for (int i = 0; i < p.givers.n; i++) p.givers.at[i]->given = nullptr; // also those that are no longer in a shadow tree
    p.givers.n = 0;
    struct Slot { Elem* n; Elem* last; };
    List<Slot> slots;
    for (int i = 0; i < p.shadows.n; i++) {
        Elem* h = p.shadows.at[i];
        const Elem* top = h;
        while (const Elem* k = outer(top)) top = k;
        if (top != p.html) continue;
        slots.n = 0;
        for (Elem* k = h->shadow; k; k = nextNode(k, h->shadow)) if (k->tag == T_OTHER && strcmp(k->name, "slot") == 0) if (Slot* s = slots.add()) *s = {k, nullptr};
        bool other = false;
        for (Elem* k = h->first; k; k = k->next) {
            Elem* was = k->slot;
            k->slot = k->nextIn = nullptr;
            if (k->tag == T_COMMENT) continue;
            const char* name = k->tag ? attrOf(k, "slot") : nullptr;
            for (int j = 0; j < slots.n; j++) {
                Slot& s = slots.at[j];
                const char* own = attrOf(s.n, "name");
                if (strcmp(own ? own : "", name ? name : "")) continue;
                k->slot = s.n;
                if (s.last) s.last->nextIn = k; else s.n->given = k;
                s.last = k;
                break;
            }
            if (k->slot != was) other = true;
        }
        for (int j = 0; j < slots.n; j++) {
            Elem* s = slots.at[j].n;
            if (s->given) { if (Elem** at = p.givers.add()) *at = s; else s->given = nullptr; }
            uint32_t sum = sumOf(s);
            if (sum == s->gave) continue;
            s->gave = sum;
            other = true;
            if (Elem** at = p.slotted.add()) *at = s;
        }
        if (other) h->stale |= C_TREE;
    }
    for (int i = 0; i < p.givers.n; i++) { // a slot can lie where another one shows something else
        Elem* s = p.givers.at[i];
        const Elem* top = s;
        while (const Elem* k = shownParent(top)) top = k;
        bool hid = top != p.html;
        if (hid && !s->hid) for (Elem* c = s->given; c; c = c->nextIn) for (Elem* k = c; k; k = nextDeep(k, c)) { k->style = nothingOf(p); k->boxed = false; }
        s->hid = hid;
    }
    slots.release();
}
static bool isFlexible(Display d) { return d == D_FLEX || d == D_INLINE_FLEX || d == D_GRID || d == D_INLINE_GRID; }
static void applyTo(Page& p, Elem* start, bool alone) { // alone: not what is in it
    static const int MOST = 400;
    Match* found = static_cast<Match*>(kmallocAny(sizeof(Match) * MOST));
    if (!found) return;
    Style none;
    memset(&none, 0, sizeof(none));
    none.color = 0xFF000000;
    none.fontSize = 16 * p.zoom / 100;
    none.lineHeight = -320;
    none.list = 1;
    none.cellSpacing = 0;
    int root = none.fontSize, count = 0;
    bool stopped = false;
    Buffer text;
    Style* const nothing = nothingOf(p);
    if (start != p.html && p.html->style) root = p.html->style->fontSize;
    for (Elem* n = start; n; n = alone ? nullptr : nextShown(n, start)) {
        const Elem* above = shownParent(n);
        if (!alone && (isHost(n) || n->given)) unshown(n, nothing);
        n->shown = nullptr;
        n->stale = 0;
        if (p.having.n && isElement(n->tag)) n->had = havingOf(p, n);
        if (n->tag == T_COMMENT || stopped) { n->style = nothing; n->sized = false; continue; }
        if (!n->tag) {
            n->style = above ? above->style : nothing; n->link = above && above->link; n->sized = false;
            if (n->style && n->style->transform) if (char* c = p.look.copy(n->text, n->len)) { transform(c, n->len, n->style->transform); n->shown = c; }
            continue;
        }
        if ((++count & 255) == 0 && interruptRequested()) { stopped = true; n->style = nothing; continue; }
        const Style& up = above && above->style ? *above->style : none;
        if ((!n->style || n->style == nothing) && !(n->style = p.look.make<Style>())) break;
        for (Elem* k : n->extra) if (k) k->style = nullptr;
        auto begin = [&](Style& s, const Style& up) {
        memset(&s, 0, sizeof(s));
        s.color = up.color; s.fontSize = up.fontSize; s.lineHeight = up.lineHeight; s.face = up.face; s.align = up.align; s.white = up.white; s.list = up.list; s.transform = up.transform;
        s.hidden = up.hidden; s.rtl = up.rtl; s.through = up.through; s.indent = up.indent; s.cellSpacing = up.cellSpacing; s.vars = up.vars;
        for (int i = 0; i < 4; i++) { s.margin[i] = s.padding[i] = {0, 0, true}; s.borderColor[i] = s.color; s.border[i] = 3; }
        s.room = &s != n->style ? (up.contains ? n : up.room) : above && up.contains ? above : up.room;
        s.shrink = 1000;
        s.opacity = 256; s.svg = n->svg;
        s.items = s.itemsAcross = AL_STRETCH; s.self = s.selfAcross = AL_AUTO; s.justify = AL_START; s.content = AL_STRETCH;
        };
        Style& s = *n->style;
        begin(s, up);
        if (const char* way = attrOf(n, "dir")) {
            if (Bit{way, strlen(way)}.is("auto")) { Buffer b; nodeText(n, b); s.rtl = textSide(b.text(), b.len < 2000 ? b.len : 2000) == 1; b.release(); }
            else s.rtl = Bit{way, strlen(way)}.is("rtl");
        }
        Style* to = &s; // what use() works on
        const Style* over = &up;
        n->sized = false;
        n->link = (above && above->link) || (n->tag == T_A && attrOf(n, "href"));
        bool within = n->svg && n->parent && n->parent->svg; // <use> may show it elsewhere
        if (up.display == D_NONE && above && !within) { s.display = D_NONE; continue; } // nobody sees it

        const Elem* const scope = p.shadows.n ? scopeOf(n) : nullptr;
        auto collect = [&](Rule* const* lists, int have) {
            bool all = lists == p.sheets->own; // for every tree
            const Elem* who = n;
            const void* only = nullptr;
            uint32_t mix = 0, place = 0, plus = 1u << 30; // what a shadow tree says about its element gives way to the page
            auto from = [&](uint32_t bucket) {
                int steps = 0;
                if (only) bucket = ((bucket == BUCKETS ? 0 : bucket) + mix) % BUCKETS;
                for (const Rule* r = lists[bucket]; r && have < MOST; r = r->next) if ((all || r->group == only) && matches(who, r->selector, steps) && (!r->when || roomFits(p, g_extra != K_NEVER && n->style->contains ? n : n->style->room, r->when))) {
                    // Insert in order: weight, then place in the sheets.
                    int i = have++;
                    for (; i && (found[i - 1].key > r->weight + plus || (found[i - 1].key == r->weight + plus && (found[i - 1].place > place || (found[i - 1].place == place && found[i - 1].rule->order > r->order)))); i--) found[i] = found[i - 1];
                    found[i] = {r, r->weight + plus, place};
                }
            };
            auto names = [&] {
                from(BUCKETS);
                from(hashOf('t', n->name));
                if (n->classes) for (const char* c = n->classes; *c;) {
                    while (isBlank(*c)) c++;
                    size_t k = 0;
                    while (c[k] && !isBlank(c[k])) k++;
                    bool again = false; // two classes in one bucket
                    for (const char* d = n->classes; k && d < c;) { while (isBlank(*d)) d++; size_t m = 0; while (d[m] && !isBlank(d[m])) m++; if (d < c && hashOf('.', d, m) == hashOf('.', c, k)) again = true; d += m; }
                    if (k && !again) from(hashOf('.', c, k));
                    c += k;
                }
                if (n->id) from(hashOf('#', n->id));
            };
            auto sheetsOf = [&](const Elem* root, auto&& each) { for (const SheetUse* u = root ? root->uses : nullptr; u; u = u->next) { only = u->group; mix = mixOf(only); place = u->place; each(); } };
            if (all || !scope) names(); else sheetsOf(scope, names);
            if (lists == p.sheets->page && p.shadows.n) {
                plus = 0;
                if (isHost(n)) { lists = p.sheets->outer[0]; g_atHost = true; sheetsOf(n->shadow, [&] { from(BUCKETS); }); g_atHost = false; }
                if (n->slot) { lists = p.sheets->outer[1]; who = n->slot; g_slotted = n; sheetsOf(scopeOf(n->slot), [&] { from(BUCKETS); }); g_slotted = nullptr; }
            }
            // The same bucket may have been walked for two names: drop doubles.
            int w = 0;
            for (int i = 0; i < have; i++) if (!i || found[i].rule != found[i - 1].rule) found[w++] = found[i];
            return w;
        };
        auto use = [&](const Decl* d) {
            Bit v = {d->v, d->n};
            if (v.has("var(")) {
                text.clear();
                if (!putVars(*to, v, text, 0)) return;
                v = Bit{text.text(), text.len}.trim();
            }
            if (v.n) apply(p, *to, *over, d->prop, v, root);
        };
        auto pass = [&](const Decl* inlineDecls, int have, int what) { // 0: variables, 1: font size and colour, 2: the rest, 3: important
            auto one = [&](const Decl* d) {
                for (; d; d = d->next) {
                    bool early = d->prop == P_direction || d->prop == P_font_size || d->prop == P_font || d->prop == P_color;
                    if (d->prop == P_CUSTOM) { if (what == 0) if (Var* x = p.look.make<Var>()) { x->name = d->name; x->value = d->v; x->next = to->vars; to->vars = x; } continue; }
                    if (what == 0 || (what == 3) != d->important || (what != 3 && early != (what == 1))) continue;
                    use(d);
                }
            };
            for (int i = 0; i < have; i++) { p.ruleBase = found[i].rule->base; one(found[i].rule->decls); }
            p.ruleBase = nullptr;
            one(inlineDecls);
        };
        int have = collect(p.sheets->own, 0);
        pass(nullptr, have, 1);
        pass(nullptr, have, 2);
        p.ruleBase = nullptr;
        attributes(p, n, s, up, root);
        have = collect(p.sheets->page, 0);
        const char* written = attrOf(n, "style");
        const Decl* d = written ? parseDecls(p.look, written, strlen(written)) : nullptr;
        for (int what = 0; what < 4; what++) pass(d, have, what);
        if (n == p.html) root = s.fontSize;

        if (s.contains && !n->isRoom) { if (Elem** at = p.rooms.add()) { *at = n; n->isRoom = true; } }
        if (s.masked && !(s.cut && s.cut->url)) s.background = 0;
        if (within) { // told apart from what is only inherited
            if (s.color != up.color) penOf(p, s, PEN_COLOR);
            if (s.fontSize != up.fontSize || s.face != up.face) penOf(p, s, PEN_FONT);
            if (s.hidden) penOf(p, s, PEN_HIDDEN);
            continue;
        }
        if (s.animated || (s.faint && !p.scripts && s.position != P_ABSOLUTE)) { s.opacity = 256; s.faint = false; } // it would appear by and by
        if (s.opacity < 256) p.faded = true;
        if (s.moved && s.position == P_STATIC) { s.position = P_RELATIVE; for (Len& l : s.inset) l = {}; }
        for (int i = 0; i < 4; i++) if (!s.borderStyle[i]) s.border[i] = 0;
        if (n == p.filling) { // it fills the window, above all else
            s.position = P_ABSOLUTE; s.fixed = s.zSet = true; s.z = 0x7FFFFFFF;
            for (int i = 0; i < 4; i++) { s.inset[i] = s.margin[i] = s.padding[i] = {0, 0, true}; s.border[i] = 0; }
            s.width = {0, 10000, true}; s.height = {p.tall, 0, true};
            s.minWidth = s.minHeight = s.maxWidth = s.maxHeight = {};
            s.borderBox = true; s.moved = s.sticky = false; s.radius = 0; s.opacity = 256; s.background = 0xFF000000;
            if (s.display == D_NONE || s.display == D_INLINE) s.display = D_BLOCK;
        }
        if (n->tag == T_NOSCRIPT) s.display = p.scripts ? D_NONE : s.display == D_NONE ? D_BLOCK : s.display;
        if ((s.wipe || (s.faint && !p.scripts)) && s.position == P_ABSOLUTE) s.display = D_NONE;
        if (s.sticky) for (Len& l : s.inset) l = {}; // it would only move while scrolling
        if (s.display == D_INLINE && n->tag != T_IMG && n->tag != T_BR && n->tag != T_WBR && n->tag != T_IFRAME && n->tag != T_INPUT && n->tag != T_TEXTAREA && n->tag != T_SELECT && n->tag != T_CANVAS && n->tag != T_VIDEO && n->tag != T_AUDIO && n->tag != T_OBJECT && n->tag != T_EMBED && !n->svg) {
            const Elem* k = above;
            while (k && k->style && k->style->display == D_CONTENTS) k = shownParent(k);
            if (k && k->style && isFlexible(k->style->display)) s.display = D_BLOCK;
        }
        if (s.letters) { // one colour of it for the letters, and no box behind them
            const Blend* b = s.back ? s.back->blend : nullptr;
            if (s.color >> 24 < 40) { if (b && b->count) s.color = b->color[0] | 0xFF000000; else if (s.background >> 24) s.color = s.background; else if (n->parent && n->parent->style && n->parent->style->color >> 24) s.color = n->parent->style->color; }
            s.background = 0; s.back = nullptr;
        }
        if (s.oldBox && isFlexible(s.display)) { // the box model before flex, today only used to show a few lines of a text
            if (s.boxDown && s.clamp) {
                s.display = s.display == D_INLINE_FLEX ? D_INLINE_BLOCK : D_BLOCK;
                const int line = s.lineHeight >= 0 ? s.lineHeight : static_cast<int>(static_cast<int64_t>(s.fontSize) * -s.lineHeight / 256), most = line * s.clamp;
                if (most > 0 && (!s.maxHeight.set || s.maxHeight.part || s.maxHeight.px > most)) { s.maxHeight = {most, 0, true}; s.clip = true; }
            } else if (s.boxDown) s.column = true;
        }
        if (s.display != D_NONE && (s.side || s.position == P_ABSOLUTE || !n->parent)) {
            s.inLine = s.display == D_INLINE || s.display == D_INLINE_BLOCK || s.display == D_INLINE_FLEX || s.display == D_INLINE_GRID;
            if (s.display == D_INLINE || s.display == D_INLINE_BLOCK) s.display = D_BLOCK;
            else if (s.display == D_INLINE_FLEX) s.display = D_FLEX;
            else if (s.display == D_INLINE_GRID) s.display = D_GRID;
            else if (s.display == D_INLINE_TABLE) s.display = D_TABLE;
        }
        if (n->parent && n->parent->tag == T_DETAILS && n->tag != T_SUMMARY && !n->parent->open) s.display = D_NONE;
        if (n->tag == T_DETAILS && !n->open && attrOf(n, "open") && !n->wanted) { n->open = true; }

        // ::before and ::after
        if (s.display == D_NONE || n == p.html || n == p.filling || n->svg || isVoid(n->tag) || n->tag == T_VIDEO || n->tag == T_TEXTAREA || n->tag == T_SELECT || n->tag == T_IFRAME) continue;
        for (int side = 0; side < 2; side++) {
            g_extra = side ? K_AFTER : K_BEFORE;
            have = collect(p.sheets->extra[side], 0);
            g_extra = K_NEVER;
            if (!have) continue;
            Style* x = p.look.make<Style>();
            if (!x) break;
            begin(*x, s);
            x->svg = false;
            to = x; over = &s;
            for (int what = 0; what < 4; what++) pass(nullptr, have, what);
            text.clear();
            if (x->display == D_NONE || !saidText(n, *x, text)) continue;
            Elem*& e = n->extra[side];
            if (!e && !(e = p.arena.make<Elem>())) break;
            if (!e->first && !(e->first = e->last = p.arena.make<Elem>())) { e = nullptr; break; }
            if (!n->listed) { if (Elem** at = p.hosts.add()) *at = n; else break; n->listed = true; }
            Elem* t = e->first;
            char* c = p.look.copy(text.text(), text.len);
            if (!c) break;
            transform(c, static_cast<uint32_t>(text.len), x->transform);
            t->text = c; t->len = static_cast<uint32_t>(text.len); t->parent = e; t->style = x;
            e->tag = T_OTHER; e->name = side ? "::after" : "::before"; e->parent = n; e->style = x;
            e->link = t->link = n->link;
            e->sized = t->sized = false;
            if (x->masked && !(x->cut && x->cut->url)) x->background = 0;
            if (x->animated) { x->opacity = 256; x->faint = false; }
            if (x->opacity < 256) p.faded = true;
            if (x->moved && x->position == P_STATIC) { x->position = P_RELATIVE; for (Len& l : x->inset) l = {}; }
            for (int i = 0; i < 4; i++) if (!x->borderStyle[i]) x->border[i] = 0;
            if (x->sticky) for (Len& l : x->inset) l = {};
            if (x->display == D_INLINE && isFlexible(s.display)) x->display = D_BLOCK;
            if (x->side || x->position == P_ABSOLUTE) {
                if (x->display == D_INLINE || x->display == D_INLINE_BLOCK) x->display = D_BLOCK;
                else if (x->display == D_INLINE_FLEX) x->display = D_FLEX;
                else if (x->display == D_INLINE_GRID) x->display = D_GRID;
                else if (x->display == D_INLINE_TABLE) x->display = D_TABLE;
            }
        }
    }
    text.release();
    kfree(found);
}
void cssApply(Page& p) {
    if (!p.html) return;
    if (!p.sheets || !p.sheets->own[hashOf('t', "body")]) cssAdd(p, OWN, sizeof(OWN) - 1, true);
    if (!p.sheets) return;
    giveSlots(p);
    applyTo(p, p.html, false);
    p.sheetsStale = false;
    p.lookFull = p.look.total;
}
static bool sameForChildren(const Style& a, const Style& b) {
    if (a.rtl != b.rtl || a.room != b.room || a.contains != b.contains) return false;
    if (a.contains && a.roomName != b.roomName && (!a.roomName || !b.roomName || strcmp(a.roomName, b.roomName))) return false;
    if (a.color != b.color || a.fontSize != b.fontSize || a.lineHeight != b.lineHeight || a.face != b.face || a.align != b.align || a.white != b.white || a.list != b.list || a.transform != b.transform || a.hidden != b.hidden || a.through != b.through || a.indent != b.indent || a.cellSpacing != b.cellSpacing) return false;
    if (isFlexible(a.display) != isFlexible(b.display)) return false;
    if ((a.display == D_NONE) != (b.display == D_NONE) || (a.display != b.display && (a.display == D_CONTENTS || b.display == D_CONTENTS))) return false;
    const Var *x = a.vars, *y = b.vars;
    for (; x != y; x = x->next, y = y->next) if (!x || !y || strcmp(x->name, y->name) || strcmp(x->value, y->value)) return false;
    return true;
}
bool roomsChanged(Page& p) {
    bool any = false;
    for (int i = 0; i < p.rooms.n; i++) {
        Elem* n = p.rooms.at[i];
        const Style* s = n->style;
        if (!s || !s->contains || !n->boxed) continue;
        int w = n->boxW - s->border[1] - s->border[3] - s->padding[1].of(n->boxW) - s->padding[3].of(n->boxW), h = n->boxH - s->border[0] - s->border[2] - s->padding[0].of(n->boxW) - s->padding[2].of(n->boxW);
        if (w < 0) w = 0;
        if (h < 0) h = 0;
        if (w == n->roomW && (h == n->roomH || s->contains < 2)) continue;
        n->roomW = w; n->roomH = h;
        if (n->roomAsked) { n->stale |= C_TREE; any = true; }
    }
    return any;
}
bool cssUpdate(Page& p) {
    if (p.sheetsStale || !p.sheets || !p.html || !p.html->style || p.look.total > p.lookFull * 2 + (16u << 20)) return false;
    giveSlots(p);
    askHaving(p);
    for (Elem* n = p.html; n;) {
        if (n->stale & C_KIDS && !(n->stale & C_TREE)) {
            for (Elem* k = n->first; k; k = k->next) if (isElement(k->tag) && !(k->stale & C_TREE) && couldAny(k, p.near)) k->stale |= C_TREE;
            if (n != p.html && couldAny(n, p.near)) n->stale |= C_TREE; // :empty
        }
        bool tree = n->stale & C_TREE || !n->style || (n->tag == T_NONE && n->stale);
        if (!tree && n->stale & C_SELF) {
            Style was = *n->style;
            applyTo(p, n, true);
            tree = !sameForChildren(was, *n->style) || n == p.html;
        }
        if (!tree) { n->stale = 0; n = nextShown(n, p.html); continue; }
        applyTo(p, n, false);
        n = afterShown(n, p.html); // over all that is in it
    }
    return true;
}
