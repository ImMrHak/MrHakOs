#include <page.hpp>
#include <player.hpp>
#include <interrupts.hpp>
#include <string.hpp>
#include <task.hpp>
#include <text.hpp>

// Boxes to places on the page. All coordinates are those of the page; what was
// laid out is a range of items that can still be moved as a whole.

struct Float { int x0, x1, y0, y1; bool left; };
struct Opened { int start; bool set; Opened* up; };   // a box whose top depends on the margins inside
struct Space {                                      // an independent area: its floats and margins stay inside
    int y, plus, minus;                             // plus, minus: margins not used yet
    Opened* open;
    Float floats[24];
    int floatCount;
};
struct Atom { int from, to, w, up, down; uint8_t vertical; bool noHeight; int x; uint8_t side; }; // side: 1 its letters run to the left, 2 to the right, 0 has none; items; up, down: from the base line
struct Deco { Elem* n; int item, x; };
struct Flow {                                       // the lines of one box
    Elem* box;
    int x0, x1, left, right, x;                     // left, right: of this line; x: where the next thing goes
    int first;                                      // of its atoms
    bool started, space, breaks, begun;                     // space: one is due before the next word, breaks: and the line may end there; begun: not the first line
    int spaceW;
    Deco deco[10];
    int decos;
    bool turns;                                     // not everything in this line runs to the right
    const Elem* lastText;                           // to continue its item
    int under;                                      // how many of `waiting` come below this line
};
struct Flow;
struct Waiting { Elem* n; int x, y; uint16_t layer; const Flow* under; }; // under: its place is below the line that this one is still filling
struct Track { int px, share, least; bool fits, range; };
struct Context { uint16_t up; bool own; int32_t z; int rank; int place; }; // up: the stacking context around it; own: it is one itself
struct Child { Elem* n; int w, min, h, from, to, x, y, col, row, cols, rows, waits, clips, layers; }; // the last three: how far those lists were before it

static bool isBlank(char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r' || c == '\f'; }
static const char* said(const Elem* n) { return n->shown ? n->shown : n->text; }
static bool allBlank(const Elem* n) { for (uint32_t i = 0; i < n->len; i++) if (!isBlank(said(n)[i])) return false; return true; }
static int least(int a, int b) { return a < b ? a : b; }
static int most(int a, int b) { return a > b ? a : b; }
static int lineOf(const Style& s) { return s.lineHeight < 0 ? s.fontSize * -s.lineHeight / 256 : s.lineHeight; }
static bool isField(const Elem* n) { return n->tag == T_INPUT || n->tag == T_TEXTAREA || n->tag == T_SELECT; }
static bool isDrawing(const Elem* n) { return n->tag == T_SVG && n->svg; }
static bool isFilm(const Elem* n) { return n->tag == T_VIDEO || n->tag == T_AUDIO; }
static bool isReplaced(const Elem* n) { return n->framed || isField(n) || isDrawing(n) || isFilm(n) || n->tag == T_CANVAS || (n->tag == T_IMG && (n->image || n->style->width.set || n->style->height.set)); }
static bool isType(const Elem* n, const char* type) { const char* t = attrOf(n, "type"); return t && sameNoCase(t, type); }
static bool isButton(const Elem* n) { return n->tag == T_INPUT && (isType(n, "submit") || isType(n, "button") || isType(n, "reset") || isType(n, "image")); }
static bool isTick(const Elem* n) { return n->tag == T_INPUT && (isType(n, "checkbox") || isType(n, "radio")); }

struct Layout {
    Page& p;
    explicit Layout(Page& page) : p(page) {}
    Space* sp = nullptr;
    List<Atom> atoms;
    List<Waiting> waiting;
    int depth = 0, lastBase = -1, work = 0, again = 0;
    int16_t clip = -1;
    bool asking = false; // how wide it would like to be: a share of a width that is not known yet does not count
    uint16_t layer = 0;
    List<Context> contexts;
    Elem* marker = nullptr;
    int markerX = 0;
    int within = -1;                // height of the box that parts of a height go by; -1: it depends on what is inside
    int high(const Len& l) const { return !l.set || (l.part && within < 0) ? -1 : most(l.of(within < 0 ? 0 : within), 0); } // -1: as it comes
    struct Inside { Layout& l; int before; Inside(Layout& x, int h) : l(x), before(x.within) { x.within = h; } ~Inside() { l.within = before; } };

    int zoomed(int px) const { return px * p.zoom / 100; }
    bool tooDeep() const { return depth > 150 || taskStackLeft() < 24000; }

    // ---- What lies above what ----
    uint16_t enter(const Elem* n) { // returns what to put back into `layer`
        const Style& s = *n->style;
        uint16_t before = layer;
        if ((s.position == P_STATIC && !s.zSet) || n->made || contexts.n >= 65000) return before;
        uint16_t up = layer;
        while (!contexts.at[up].own) up = contexts.at[up].up;
        if (Context* c = contexts.add()) { *c = {up, s.zSet || s.fixed || s.moved || s.opacity < 256, s.zSet ? s.z : 0, 0, n->place}; layer = static_cast<uint16_t>(contexts.n - 1); }
        return before;
    }
    void rank() { // from the lowest to the uppermost, then the items in that order
        int n = contexts.n, next = 0;
        int* first = static_cast<int*>(kmallocAny(static_cast<size_t>(n) * 16));
        p.order.n = 0;
        if (first) {
            int *last = first + n, *after = last + n, *todo = after + n; // the children of each, sorted by z
            for (int i = 0; i < n; i++) first[i] = last[i] = after[i] = -1;
            for (int i = 1; i < n; i++) {
                int up = contexts.at[i].up;
                auto below = [&](int a) { const Context &x = contexts.at[a], &y = contexts.at[i]; return x.z < y.z || (x.z == y.z && x.place <= y.place); }; // what lies somewhere of its own is laid out late, but its place in the page counts
                if (last[up] < 0 || below(last[up])) { if (last[up] < 0) first[up] = i; else after[last[up]] = i; last[up] = i; continue; }
                int* at = &first[up];
                while (*at >= 0 && below(*at)) at = &after[*at];
                after[i] = *at; *at = i;
            }
            int depth = 0;
            todo[depth++] = 0;
            while (depth) { // first what is below, then itself, then the rest
                int c = todo[depth - 1];
                if (first[c] >= 0 && contexts.at[first[c]].z < 0) { int k = first[c]; first[c] = after[k]; todo[depth++] = k; continue; }
                if (!contexts.at[c].rank) contexts.at[c].rank = ++next;
                if (first[c] >= 0) { int k = first[c]; first[c] = after[k]; todo[depth++] = k; continue; }
                depth--;
            }
            kfree(first);
        }
        int* count = static_cast<int*>(kmallocAny(static_cast<size_t>(n + 2) * 4));
        if (count) {
            memset(count, 0, static_cast<size_t>(n + 2) * 4);
            for (int i = 0; i < p.items.n; i++) { Item& k = p.items.at[i]; k.layer = static_cast<uint16_t>(contexts.at[k.layer].rank); count[k.layer + 1]++; }
            for (int i = 1; i < n + 2; i++) count[i] += count[i - 1];
            while (p.order.n < p.items.n) if (!p.order.add()) break;
            if (p.order.n == p.items.n) for (int i = 0; i < p.items.n; i++) p.order.at[count[p.items.at[i].layer]++] = i;
            kfree(count);
        }
        if (p.faded) for (int i = 0; i < p.items.n; i++) {
            int part = 256;
            for (const Elem* e = p.items.at[i].node; e; e = e->parent) if (e->style && e->tag && e->style->opacity < 256) part = part * e->style->opacity / 256;
            p.items.at[i].alpha = static_cast<uint8_t>(part > 255 ? 255 : part);
        }
    }

    // ---- Items ----
    Item* item(ItemKind kind, Elem* n) {
        Item* i = p.items.n < 400000 ? p.items.add() : nullptr;
        if (!i) { p.full = true; return nullptr; }
        i->kind = kind; i->node = n; i->clip = clip; i->layer = layer; i->alpha = 255;
        return i;
    }
    void move(int from, int to, int dx, int dy) {
        if (!dx && !dy) return;
        int c0 = 1 << 30, c1 = -1; // clips that lie inside move with it
        for (int i = from; i < to; i++) {
            Item& k = p.items.at[i];
            k.x += dx; k.y += dy;
            if (k.clip > clip) { c0 = least(c0, k.clip); c1 = most(c1, k.clip); }
        }
        for (int c = most(c0, 0); c <= c1; c++) { Clip& k = p.clips.at[c]; k.x0 += dx; k.x1 += dx; k.y0 += dy; k.y1 += dy; }
    }
    // The background and border of a box: made before its contents, sized after.
    struct Frame { int box, border, spot, back; };
    Frame frame(Elem* n) {
        const Style& s = *n->style;
        Frame f = {-1, -1, -1, -1};
        if (s.hidden) { if (p.scripts && !n->made) if (Item* i = item(I_SPOT, n)) { i->edge[0] = 1; f.spot = p.items.n - 1; } return f; }
        if (s.background >> 24) if (Item* i = item(s.masked ? I_CUT : I_BOX, n)) { i->color = s.background; f.box = p.items.n - 1; }
        if (s.back && (s.back->url || s.back->blend) && !s.masked && item(I_BACK, n)) f.back = p.items.n - 1;
        if (s.border[0] || s.border[1] || s.border[2] || s.border[3]) if (Item* i = item(I_BORDER, n)) { for (int k = 0; k < 4; k++) i->edge[k] = static_cast<uint8_t>(least(s.border[k], 255)); f.border = p.items.n - 1; }
        if ((p.scripts || n->isRoom) && !n->made && item(I_SPOT, n)) f.spot = p.items.n - 1;
        return f;
    }
    void setFrame(const Frame& f, const Style& s, int x, int y, int w, int h) {
        for (int turn = 0; turn < 4; turn++) {
            int k = turn == 3 ? f.back : turn == 2 ? f.spot : turn ? f.border : f.box;
            if (k < 0) continue;
            Item& i = p.items.at[k];
            i.x = x; i.y = y; i.w = w; i.h = h;
            i.radius = static_cast<uint16_t>(least(s.radius, least(w, h) / 2 > 0 ? least(w, h) / 2 : 0));
        }
    }
    static bool heeds(const Elem* n) { // does its inside depend on its height?
        const uint8_t d = n->style->display;
        if (isReplaced(n)) return false;
        if (d == D_FLEX || d == D_INLINE_FLEX || d == D_GRID || d == D_INLINE_GRID) return true;
        for (const Elem* c = n->first; c; c = c->next) if (c->tag && c->style && c->style->display != D_NONE && (c->style->position == P_ABSOLUTE || (c->style->height.set && c->style->height.part))) return true;
        return false;
    }
    // Give a finished box another height: its frame items come first.
    void stretch(int from, int to, const Elem* n, int h) {
        for (int i = from; i < to && i < from + 4; i++) { Item& k = p.items.at[i]; if (k.node == n && (k.kind == I_BOX || k.kind == I_BACK || k.kind == I_CUT || k.kind == I_BORDER || k.kind == I_SPOT) && k.h < h) k.h = h; }
    }

    // ---- Vertical space ----
    void flush() {
        sp->y += sp->plus - sp->minus;
        sp->plus = sp->minus = 0;
        for (Opened* o = sp->open; o && !o->set; o = o->up) { o->set = true; o->start = sp->y; }
    }
    void margin(int m) { if (m > 0) sp->plus = most(sp->plus, m); else sp->minus = most(sp->minus, -m); }
    void range(int y, int h, int* left, int* right) const { // what the floats leave free
        for (int i = 0; i < sp->floatCount; i++) {
            const Float& f = sp->floats[i];
            if (f.y1 <= y || f.y0 >= y + h) continue;
            if (f.left) *left = most(*left, f.x1); else *right = least(*right, f.x0);
        }
    }
    bool belowNext(int* y) const { // down to where the next float ends
        int to = 1 << 30;
        for (int i = 0; i < sp->floatCount; i++) if (sp->floats[i].y1 > *y) to = least(to, sp->floats[i].y1);
        if (to == 1 << 30) return false;
        *y = to;
        return true;
    }
    void clearSide(int side) {
        int to = 0;
        for (int i = 0; i < sp->floatCount; i++) if (sp->floats[i].left ? side & 1 : side & 2) to = most(to, sp->floats[i].y1);
        if (to > sp->y + sp->plus - sp->minus) { flush(); sp->y = to; }
    }

    // ---- Widths ----
    static __attribute__((noinline)) int edges(const Style& s, int base) { // capped: pages ask for absurd ones
        int64_t v = static_cast<int64_t>(s.padding[1].of(base)) + s.padding[3].of(base) + s.border[1] + s.border[3];
        return static_cast<int>(v < 0 ? 0 : v > 1 << 26 ? 1 << 26 : v);
    }
    static int margins(const Style& s, int base) { return (s.margin[1].set ? s.margin[1].of(base) : 0) + (s.margin[3].set ? s.margin[3].of(base) : 0); }
    static int limited(const Style& s, int w, int base) {
        int e = s.borderBox ? 0 : edges(s, base);
        if (s.maxWidth.set) w = least(w, s.maxWidth.of(base) + e);
        if (s.minWidth.set) w = most(w, s.minWidth.of(base) + e);
        return most(w, 0);
    }
    int byShape(const Style& s, int base) { // the width that goes with its height, or -1
        const int h = s.aspect && !s.width.set ? high(s.height) : -1;
        return h < 0 ? -1 : static_cast<int>(least(static_cast<int64_t>(h) * s.aspect / 1000, static_cast<int64_t>(20000))) + (s.borderBox ? 0 : edges(s, base));
    }
    int usedWidth(Elem* n, int base, bool shrink) { // of the border box
        const Style& s = *n->style;
        int w, h;
        if (isReplaced(n)) { sizeOf(n, base, &w, &h); return w; }
        if (s.width.set) w = s.width.of(base) + (s.borderBox ? 0 : edges(s, base));
        else {
            w = base - margins(s, base);
            if (const int by = byShape(s, base); shrink && by >= 0) w = by;
            else if (shrink) { measure(n); w = least(most(n->minW, w), n->maxW); }
        }
        w = limited(s, w, base);
        if (s.display == D_TABLE || s.display == D_INLINE_TABLE) { measure(n); w = most(w, n->minW); } // never narrower than what is in it
        return w;
    }
    // Images and form fields know their size.
    void sizeOf(Elem* n, int base, int* w, int* h) {
        const Style& s = *n->style;
        int e = s.borderBox ? 0 : edges(s, base), v = s.borderBox ? 0 : s.padding[0].of(base) + s.padding[2].of(base) + s.border[0] + s.border[2], ownW = 0, ownH = 0;
        if (n->framed) { // no shape of its own to keep
            int tall = high(s.height), top = high(s.maxHeight), low = high(s.minHeight);
            *w = limited(s, (s.width.set ? s.width.of(base) : zoomed(300)) + e, base);
            *h = (tall >= 0 ? tall : s.aspect ? static_cast<int>(least(static_cast<int64_t>(most(*w - e, 0)) * 1000 / s.aspect, static_cast<int64_t>(20000))) : zoomed(150)) + v;
            if (top >= 0) *h = least(*h, top + v);
            if (low >= 0) *h = most(*h, low + v);
            *w = least(most(*w, 0), 20000); *h = least(most(*h, 0), 20000);
            return;
        }
        if (n->tag == T_IMG) {
            if (n->image) { ownW = zoomed(n->image->ownW); ownH = zoomed(n->image->ownH); }
            else {
                uint32_t a = 0, b = 0;
                const char *x = attrOf(n, "width"), *y = attrOf(n, "height");
                if (x) parseNumber(x, &a, 10000);
                if (y) parseNumber(y, &b, 10000);
                ownW = zoomed(static_cast<int>(a)); ownH = zoomed(static_cast<int>(b));
            }
        } else if (n->tag == T_CANVAS) {
            uint32_t a = 300, b = 150;
            const char *x = attrOf(n, "width"), *y = attrOf(n, "height");
            if (x && !parseNumber(x, &a, 20000)) a = 300;
            if (y && !parseNumber(y, &b, 20000)) b = 150;
            ownW = zoomed(static_cast<int>(a)); ownH = zoomed(static_cast<int>(b));
        } else if (isFilm(n)) {
            const Player* f = n->player;
            if (n->tag == T_AUDIO) { ownW = 300; ownH = 48; }
            else if (f && f->w > 0 && f->h > 0) { ownW = f->w; ownH = f->h; }
            else if (n->image) { ownW = n->image->ownW; ownH = n->image->ownH; }
            else {
                uint32_t a = 300, b = 150;
                const char *x = attrOf(n, "width"), *y = attrOf(n, "height");
                if (x && y && parseNumber(x, &a, 10000) && parseNumber(y, &b, 10000) && a && b) {} else { a = 300; b = 150; }
                ownW = static_cast<int>(a); ownH = static_cast<int>(b);
            }
            ownW = zoomed(ownW); ownH = zoomed(ownH);
        } else if (isDrawing(n)) {
            svgSize(n, &ownW, &ownH);
            ownW = zoomed(ownW); ownH = zoomed(ownH);
            if (!ownW || !ownH) { ownW = zoomed(300); ownH = zoomed(150); }
            else if (!s.width.set && !s.height.set && !attrOf(n, "width") && !attrOf(n, "height") && base > 0) { ownH = static_cast<int>(static_cast<int64_t>(ownH) * most(base - margins(s, base) - e, 0) / ownW); ownW = most(base - margins(s, base) - e, 0); } // as wide as there is room
        } else if (isTick(n)) ownW = ownH = zoomed(14);
        else {
            int line = lineOf(s);
            ownH = line;
            v = s.padding[0].of(base) + s.padding[2].of(base) + s.border[0] + s.border[2];
            e = edges(s, base);
            if (isButton(n)) { const char* t = attrOf(n, "value"); if (!t) t = isType(n, "image") ? attrOf(n, "alt") : "Submit"; ownW = t ? textWidth(t, strlen(t), s.fontSize, s.face) : 0; }
            else if (n->tag == T_SELECT) {
                Buffer b;
                for (Elem* k = n->first; k; k = nextNode(k, n)) if (k->tag == T_OPTION) { b.clear(); nodeText(k, b); ownW = most(ownW, textWidth(b.text(), b.len, s.fontSize, s.face)); }
                b.release();
                ownW += zoomed(22);
            } else {
                uint32_t c = 0, r = 0;
                const char* t = attrOf(n, n->tag == T_TEXTAREA ? "cols" : "size");
                if (!t || !parseNumber(t, &c, 200) || !c) c = n->tag == T_TEXTAREA ? 40 : 24;
                ownW = static_cast<int>(c) * s.fontSize * 55 / 100;
                if (n->tag == T_TEXTAREA) { t = attrOf(n, "rows"); if (!t || !parseNumber(t, &r, 100) || !r) r = 3; ownH = line * static_cast<int>(r); }
            }
            ownW += e; ownH += v;
            e = v = 0;
            if (!s.borderBox) { e = edges(s, base); v = s.padding[0].of(base) + s.padding[2].of(base) + s.border[0] + s.border[2]; }
        }
        bool img = n->tag == T_IMG || isDrawing(n) || isFilm(n);
        int iw = s.width.set && !(asking && s.width.part) ? s.width.of(base) : -1, ih = high(s.height);
        if (img && s.aspect && (iw >= 0 || ih >= 0) && !(s.aspectOwn && ownW && ownH)) { ownW = s.aspect; ownH = 1000; }
        if (iw >= 0) *w = iw + e; else if (ih >= 0 && img && ownH) *w = static_cast<int>(static_cast<int64_t>(ownW) * ih / ownH) + e; else *w = ownW + (img ? e : 0);
        int before = *w;
        if (asking && s.maxWidth.part) *w = most(*w, s.minWidth.set ? s.minWidth.of(base) + e : 0); else *w = limited(s, *w, base);
        if (ih >= 0) *h = ih + v;
        else if (img && ownW) *h = static_cast<int>(static_cast<int64_t>(ownH) * (*w - e) / ownW) + v;
        else *h = ownH + (img ? v : 0);
        if (img && ih >= 0 && before > 0 && *w < before && s.maxWidth.set && iw < 0) *h = static_cast<int>(static_cast<int64_t>(*h) * *w / before);
        if (int top = high(s.maxHeight); top >= 0 && *h > top + v) {
            int to = top + v;
            if (img && iw < 0 && *h) *w = static_cast<int>(static_cast<int64_t>(*w) * to / *h);
            *h = to;
        }
        if (int low = high(s.minHeight); low >= 0) *h = most(*h, low + v);
        *w = least(most(*w, 0), 20000); *h = least(most(*h, 0), 20000);
    }

    // The narrowest and widest a box wants to be, border box without margins.
    struct Run { int line, word, max, min; bool space; };
    static void endWord(Run& r) { r.min = most(r.min, r.word); r.word = 0; }
    static void endLine(Run& r) { endWord(r); r.max = most(r.max, r.line); r.line = 0; r.space = false; }
    void measureText(const Elem* n, Run& r) {
        const Style& s = *n->style;
        bool pre = s.white == W_PRE || s.white == W_PREWRAP, stays = s.white == W_NOWRAP;
        const char *t = said(n), *end = t + n->len;
        int gap = textWidth(" ", 1, s.fontSize, s.face);
        while (t < end) {
            if (pre || s.white == W_PRELINE) {
                const char* e = t;
                while (e < end && *e != '\n') e++;
                int w = textWidth(t, static_cast<size_t>(e - t), s.fontSize, s.face, true);
                r.line += w;
                r.word += s.white == W_PRE ? least(w, zoomed(300)) : least(w, zoomed(100));
                if (e < end) endLine(r);
                t = e + 1;
                continue;
            }
            const char* e = t;
            if (isBlank(*t)) { while (t < end && isBlank(*t)) t++; if (r.line > 0) { r.space = true; if (!stays) endWord(r); } continue; }
            while (e < end && !isBlank(*e)) e++;
            int w = textWidth(t, static_cast<size_t>(e - t), s.fontSize, s.face);
            if (r.space) { r.line += gap; if (r.word) r.word += gap; r.space = false; }
            r.line += w;
            r.word += w;
            t = e;
        }
    }
    void measureChildren(Elem* n, Run& r) {
        for (Elem* c = n->first; c; c = c->next) {
            const Style& s = *c->style;
            if (!c->tag) { if (n->tag != T_DETAILS || n->open) measureText(c, r); continue; }
            if (s.display == D_NONE || s.position == P_ABSOLUTE) continue;
            if (c->tag == T_BR) { endLine(r); continue; }
            if ((s.display == D_INLINE && !isReplaced(c)) || s.display == D_CONTENTS) {
                if (c->tag == T_IMG) { if (const char* a = attrOf(c, "alt")) { int w = textWidth(a, strlen(a), s.fontSize, s.face); r.line += w; r.word += least(w, 100); } continue; }
                int e = edges(s, 0) + margins(s, 0);
                r.line += e; r.word += e;
                if (!tooDeep()) { depth++; measureChildren(c, r); depth--; }
                continue;
            }
            measure(c);
            int m = margins(s, 0);
            if (s.display == D_INLINE_BLOCK || s.display == D_INLINE || s.display == D_INLINE_FLEX || s.display == D_INLINE_GRID || s.display == D_INLINE_TABLE || s.side) {
                const bool stays = !s.side && (n->style->white == W_NOWRAP || n->style->white == W_PRE); // on the line of what is before and behind it
                if (r.space) { r.line += s.fontSize / 4; if (stays && r.word) r.word += s.fontSize / 4; r.space = false; }
                r.line += c->maxW + m;
                if (stays) { r.word += c->minW + m; continue; }
                endWord(r);
                r.min = most(r.min, c->minW + m);
            } else { endLine(r); r.max = most(r.max, c->maxW + m); r.min = most(r.min, c->minW + m); }
        }
    }
    void measureGrid(Elem* n, int* lo, int* hi) { // column by column
        const Style& s = *n->style;
        static const int COLS = 24;
        Track t[COLS];
        int low[COLS] = {}, high[COLS] = {}, cols = tracks(s, 0, t, COLS), at = 0;
        const int gap = s.gapX.set ? s.gapX.px : 0;
        const bool open = !cols;
        if (!cols && s.areas) { bool in = false; for (const char* a = s.areas; *a; a++) { if (*a == '"' || *a == '\'') { if (in) break; in = true; continue; } if (in && !isBlank(*a) && (isBlank(a[1]) || a[1] == '"' || a[1] == '\'')) cols++; } cols = least(cols, COLS); }
        for (int j = open ? 0 : cols; j < COLS; j++) t[j] = {0, 0, 0, true, false};
        cols = most(cols, 1);
        for (int j = 0; j < cols; j++) if (!t[j].fits && !t[j].share) low[j] = high[j] = most(t[j].px, t[j].least);
        const bool side = s.gridDown && open && !s.areas && !s.rowTracks;
        for (int pass = 0; pass < 2; pass++) for (Elem* c = n->first; c; c = c->next) { // those in one column first
            int a, b, from = 0, span = 1, row, rows;
            if (c->tag ? c->style->display == D_NONE || c->style->position == P_ABSOLUTE : allBlank(c)) continue;
            if (!c->tag) { Run r = {}; measureText(c, r); endLine(r); a = r.min; b = r.max; }
            else {
                const Style& k = *c->style;
                measure(c);
                a = c->minW + margins(k, 0); b = c->maxW + margins(k, 0);
                if (k.area && s.areas && findArea(s.areas, k.area, &row, &from, &rows, &span)) from++;
                else if (k.gridColumn) lines(k.gridColumn, cols, &from, &span, s.columns, s.areas);
            }
            if ((span > 1) != (pass > 0)) { if (!from && !pass) at += span; continue; }
            if (from) from--; else if (side) from = least(at++, COLS - 1); else { from = cols > 1 ? at % cols : 0; at += span; }
            from = least(from, COLS - 1);
            span = least(span, COLS - from);
            cols = most(cols, from + span);
            int last = -1;
            for (int j = from; j < from + span; j++) if (t[j].fits || t[j].share || t[j].range) last = j;
            if (last < 0) continue;
            for (int j = from; j < from + span; j++) { if (j > from) { a -= gap; b -= gap; } if (j != last) { a -= low[j]; b -= high[j]; } }
            low[last] = most(low[last], t[last].range ? t[last].least : a);
            high[last] = most(high[last], t[last].range && !t[last].share && !t[last].fits ? most(t[last].least, least(b, t[last].px)) : b);
        }
        int64_t unit = 0;
        for (int j = 0; j < cols; j++) if (t[j].share) unit = unit > high[j] * 1000ll / t[j].share ? unit : high[j] * 1000ll / t[j].share;
        *lo = *hi = gap * (cols - 1);
        for (int j = 0; j < cols; j++) { *lo += low[j]; *hi += most(t[j].share ? static_cast<int>(unit * t[j].share / 1000) : high[j], low[j]); }
        *hi = least(*hi, 1 << 24);
    }
    void measure(Elem* n) {
        if (n->sized) return;
        n->sized = true;
        const Style& s = *n->style;
        int e = edges(s, 0), h;
        n->minW = n->maxW = e;
        if (isReplaced(n)) {
            asking = true;
            sizeOf(n, 0, &n->maxW, &h);
            asking = false;
            const bool open = isDrawing(n) && !s.width.set && !s.height.set && !attrOf(n, "width");
            n->minW = open || (s.width.set && s.width.part) || (s.maxWidth.set && s.maxWidth.part) ? 0 : n->maxW;
            return;
        }
        if (const int by = byShape(s, 0); by >= 0) { n->minW = n->maxW = limited(s, by, 0); return; }
        bool isTable = s.display == D_TABLE || s.display == D_INLINE_TABLE;
        if (s.width.set && !s.width.part && !isTable) { n->minW = n->maxW = limited(s, s.width.px + (s.borderBox ? 0 : e), 0); return; }
        if (tooDeep()) return;
        depth++;
        int lo = 0, hi = 0;
        bool row = (s.display == D_FLEX || s.display == D_INLINE_FLEX) && !s.column;
        if (row || s.display == D_ROW) {
            int gap = s.gapX.set ? s.gapX.px : 0;
            for (Elem* c = n->first; c; c = c->next) {
                if (!c->tag) { if (!allBlank(c)) { Run r = {}; measureText(c, r); endLine(r); hi += r.max; lo += r.min; } continue; }
                if (c->style->display == D_NONE || c->style->position == P_ABSOLUTE) continue;
                measure(c);
                const int m = margins(*c->style, 0), min = c->minW; // an item may shrink below that, the row around it does not ask for less
                hi += (hi ? gap : 0) + c->maxW + m;
                if (s.wrap) lo = most(lo, min + m); else lo += (lo ? gap : 0) + min + m;
            }
        } else if (s.display == D_TABLE || s.display == D_INLINE_TABLE || s.display == D_GROUP) {
            for (Elem* c = n->first; c; c = c->next) if (c->tag && c->style->display != D_NONE && c->style->display != D_COLUMN) {
                measure(c);
                int cells = 0;
                if (c->style->display == D_CELL) { // cells without a row share one
                    int w1 = s.cellSpacing, w2 = w1;
                    for (; c; c = c->next) { if (!c->tag || c->style->display == D_NONE) { if (!c->next) break; continue; } if (c->style->display != D_CELL) break; measure(c); w1 += c->maxW + s.cellSpacing; w2 += c->minW + s.cellSpacing; if (!c->next) break; }
                    hi = most(hi, w1); lo = most(lo, w2);
                    if (!c || !c->next) break;
                    c = c->prev;
                    continue;
                }
                if (c->style->display == D_ROW) for (Elem* k = c->first; k; k = k->next) if (k->tag) cells++;
                hi = most(hi, c->maxW + (cells ? cells + 1 : 0) * s.cellSpacing); lo = most(lo, c->minW + (cells ? cells + 1 : 0) * s.cellSpacing);
            }
        } else if (s.display == D_GRID || s.display == D_INLINE_GRID) {
            measureGrid(n, &lo, &hi);
        } else { Run r = {}; measureChildren(n, r); endLine(r); lo = r.min; hi = r.max; }
        depth--;
        if (isTable && s.width.set && !s.width.part) hi = most(lo, s.width.px - (s.borderBox ? e : 0));
        n->minW = limited(s, lo + e, 0);
        n->maxW = limited(s, hi + e, 0);
        if (s.maxWidth.set && s.maxWidth.part) { const int floor = s.minWidth.set && !s.minWidth.part ? s.minWidth.px + (s.borderBox ? 0 : e) : 0; n->minW = most(lo + e, floor); n->maxW = most(hi + e, floor); } // a share of a width that is not known yet
        n->maxW = most(n->maxW, n->minW);
    }

    // ---- Lines ----
    void startLine(Flow& f, int need) {
        if (f.started) return;
        flush();
        int h = lineOf(*f.box->style);
        for (;;) {
            f.left = f.x0; f.right = f.x1;
            range(sp->y, h, &f.left, &f.right);
            if (f.right - f.left >= need || (f.left == f.x0 && f.right == f.x1) || !belowNext(&sp->y)) break;
        }
        f.started = true;
        f.turns = f.box->style->rtl;
        f.x = f.left + (f.begun ? 0 : f.box->style->indent);
        f.begun = true;
        f.lastText = nullptr;
        for (int i = 0; i < f.decos; i++) openDeco(f, f.deco[i]);
    }
    void openDeco(Flow& f, Deco& d) {
        d.item = -1;
        d.x = f.x;
        const Style& s = *d.n->style;
        Frame k = frame(d.n);
        int from = k.box >= 0 ? k.box : k.border;
        if (from < 0) return;
        int up, down;
        fontMetrics(s.fontSize, s.face, &up, &down);
        d.item = from;
        Atom* a = atoms.add();
        if (!a) return;
        int top = up + s.padding[0].px + s.border[0], h = top + down + s.padding[2].px + s.border[2];
        for (int i = from; i < p.items.n; i++) { Item& t = p.items.at[i]; t.x = f.x; t.y = -top; t.h = h; t.radius = static_cast<uint16_t>(least(s.radius, h / 2)); }
        *a = {from, p.items.n, 0, 0, 0, V_BASE, true, f.x, 0};
        f.lastText = nullptr;
    }
    void closeDeco(Flow& f, const Deco& d) {
        for (int i = d.item; i >= 0 && i < p.items.n && i < d.item + 2; i++) { Item& t = p.items.at[i]; if (t.node == d.n && (t.kind == I_BOX || t.kind == I_BORDER)) t.w = f.x - d.x; }
    }
    // Puts the pieces of a line in the order in which they are seen.
    void turn(Flow& f, bool rtl) {
        int n = atoms.n - f.first;
        if (n < 2) return;
        struct Piece { int at, level, gap, to; }; // gap: behind it
        Piece* q = static_cast<Piece*>(kmallocAny(static_cast<size_t>(n) * 2 * sizeof(Piece)));
        if (!q) return;
        Piece* seen = q + n;
        int k = 0, start = 0;
        for (int i = f.first; i < atoms.n; i++) if (!atoms.at[i].noHeight) q[k++] = {i, atoms.at[i].side == 1 ? 1 : atoms.at[i].side == 2 ? rtl ? 2 : 0 : -1, 0, 0};
        if (k) start = atoms.at[q[0].at].x;
        for (int i = 0; i + 1 < k; i++) q[i].gap = atoms.at[q[i + 1].at].x - atoms.at[q[i].at].x - atoms.at[q[i].at].w;
        for (int i = 0, e; i < k; i = e) { // what has no letters goes with both its neighbours, or with the line
            for (e = i + 1; e < k && (q[e].level < 0) == (q[i].level < 0); e++) {}
            if (q[i].level >= 0) continue;
            int a = i ? q[i - 1].level : rtl, b = e < k ? q[e].level : rtl;
            for (int j = i; j < e; j++) q[j].level = a == b ? a : rtl;
        }
        for (int i = 0; i < k; i++) { seen[i] = q[i]; seen[i].to = i; } // in `seen`: which one it is
        for (int level = 2; level; level--) for (int i = 0, e; i < k; i = e) {
            e = i + 1;
            if (seen[i].level < level) continue;
            while (e < k && seen[e].level >= level) e++;
            for (int a = i, b = e - 1; a < b; a++, b--) { Piece t = seen[a]; seen[a] = seen[b]; seen[b] = t; }
        }
        for (int i = 0, x = start; i < k; i++) {
            q[seen[i].to].to = x;
            x += atoms.at[seen[i].at].w + (i + 1 < k ? q[least(seen[i].to, seen[i + 1].to)].gap : 0);
        }
        // Boxes around some of the pieces go along.
        for (int i = f.first; i < atoms.n; i++) {
            const Atom& a = atoms.at[i];
            if (!a.noHeight || a.from >= a.to) continue;
            int l = p.items.at[a.from].x, r = l + p.items.at[a.from].w, was0 = 1 << 30, was1 = -(1 << 30), now0 = was0, now1 = was1;
            for (int j = 0; j < k; j++) {
                const Atom& b = atoms.at[q[j].at];
                if (q[j].at < i || b.x < l || b.x + b.w > r) continue;
                was0 = least(was0, b.x); was1 = most(was1, b.x + b.w); now0 = least(now0, q[j].to); now1 = most(now1, q[j].to + b.w);
            }
            if (was0 > was1) continue;
            for (int j = a.from; j < a.to; j++) { Item& t = p.items.at[j]; t.x += now0 - was0; t.w += now1 - now0 - (was1 - was0); }
        }
        for (int j = 0; j < k; j++) { Atom& a = atoms.at[q[j].at]; move(a.from, a.to, q[j].to - a.x, 0); a.x = q[j].to; }
        kfree(q);
    }
    void endLine(Flow& f) {
        f.space = false;
        if (!f.started) return;
        const Style& s = *f.box->style;
        for (int i = 0; i < f.decos; i++) closeDeco(f, f.deco[i]);
        bool any = false;
        for (int i = f.first; i < atoms.n; i++) if (!atoms.at[i].noHeight) any = true;
        int up, down, line = lineOf(s);
        fontMetrics(s.fontSize, s.face, &up, &down);
        up += (line - up - down) / 2; down = line - up;
        if (!any) up = down = 0;
        for (int i = f.first; i < atoms.n; i++) { const Atom& a = atoms.at[i]; if (!a.noHeight && a.vertical != V_TOP && a.vertical != V_BOTTOM) { up = most(up, a.up); down = most(down, a.down); } }
        for (int i = f.first; i < atoms.n; i++) { const Atom& a = atoms.at[i]; if (!a.noHeight && (a.vertical == V_TOP || a.vertical == V_BOTTOM)) down = most(down, a.up + a.down - up); }
        if (f.turns) turn(f, s.rtl);
        int free = f.right - f.x, dx = s.align == AL_CENTER ? free / 2 : s.align == AL_END || (s.align == AL_START && s.rtl) ? free : 0, base = sp->y + up;
        if (dx < 0) dx = 0;
        for (int i = f.first; i < atoms.n; i++) {
            const Atom& a = atoms.at[i];
            move(a.from, a.to, dx, base + (a.vertical == V_TOP ? a.up - up : a.vertical == V_BOTTOM ? down - a.down : 0));
        }
        if (any && marker) placeMarker(base);
        if (any) lastBase = base;
        sp->y += up + down;
        for (int i = waiting.n - 1; i >= 0 && f.under; i--) if (waiting.at[i].under == &f) { waiting.at[i].y = sp->y + sp->plus - sp->minus; waiting.at[i].under = nullptr; f.under--; }
        f.under = 0;
        atoms.n = f.first;
        f.started = false;
        f.lastText = nullptr;
    }
    // A full stop or bracket right behind a link stays with it: how many letters.
    static size_t clinging(const char* t, const char* end) {
        size_t n = 0;
        while (t + n < end && !isBlank(t[n]) && n < 4) n++;
        const char* mark = ".,;:!?)]}'\"";
        while (n && *mark && *mark != t[0]) mark++;
        return n && n < 4 && *mark ? n : 0;
    }
    int glueAfter(const Elem* n) { // width of such a piece in the text that follows
        while (!n->next) { n = n->parent; if (!n || !n->style || n->style->display != D_INLINE) return 0; }
        n = n->next;
        while (n->tag != T_NONE) { if (!n->style || n->style->display != D_INLINE || !n->first) return 0; n = n->first; }
        size_t len = said(n) && n->style ? clinging(said(n), said(n) + n->len) : 0;
        return len ? textWidth(said(n), len, n->style->fontSize, n->style->face) : 0;
    }
    int glue = 0;
    // Room for something w wide; goes to the next line if there is none.
    void room(Flow& f, int w, bool wraps) {
        int gap = f.space ? f.spaceW : 0;
        wraps |= f.space && f.breaks;
        if (f.started && wraps && f.x + gap + w + glue > f.right && atoms.n > f.first) {
            bool only = true;
            for (int i = f.first; i < atoms.n; i++) if (!atoms.at[i].noHeight) only = false;
            if (!only) { endLine(f); gap = 0; }
        }
        if (!f.started) { startLine(f, wraps ? w : 0); gap = 0; }
        f.x += gap;
        f.space = false;
    }
    void word(Flow& f, Elem* n, const char* t, size_t len, int w, bool wraps, bool pre) {
        const Style& s = *n->style;
        bool joined = f.space;
        room(f, w, wraps);
        if (f.lastText == n && atoms.n > f.first) { // goes on in the same item
            Item& i = p.items.at[p.items.n - 1];
            if (i.kind == I_TEXT && (joined || i.text + i.len == t)) {
                i.len = static_cast<uint32_t>(t + len - i.text);
                i.w = textWidth(i.text, i.len, s.fontSize, s.face, pre); // measured as a whole: no rounding adds up
                f.x = i.x + i.w;
                Atom& a = atoms.at[atoms.n - 1];
                a.w = i.w;
                if (f.turns || hasRtl(t, len)) { f.turns = true; if (!a.side) a.side = static_cast<uint8_t>(textSide(i.text, i.len)); }
                return;
            }
        }
        int up, down, line = lineOf(s);
        fontMetrics(s.fontSize, s.face, &up, &down);
        Item* i = s.hidden ? nullptr : item(I_TEXT, n);
        Atom* a = atoms.add();
        if (!a) return;
        int shift = 0;
        for (const Elem* k = n->parent; k && k != f.box; k = k->parent) if (k->style->display == D_INLINE) { if (k->style->vertical == V_SUPER) shift -= k->parent->style->fontSize / 3; else if (k->style->vertical == V_SUB) shift += k->parent->style->fontSize / 6; }
        if (i) {
            i->x = f.x; i->y = shift - up; i->w = w; i->h = up + down; i->base = up;
            i->text = t; i->len = static_cast<uint32_t>(len);
            i->size = static_cast<uint16_t>(s.fontSize); i->face = s.face; i->color = s.color;
            i->radius = pre; i->edge[0] = f.box->style->rtl;
            for (const Elem* k = n->parent; k; k = k->parent) { i->lines |= k->style->lines; if (k->style->display != D_INLINE) break; }
        }
        int above = up + (line - up - down) / 2;
        *a = {i ? p.items.n - 1 : 0, i ? p.items.n : 0, w, above - shift, line - above + shift, V_BASE, false, f.x, 0};
        if (f.box->style->rtl || hasRtl(t, len)) { a->side = static_cast<uint8_t>(textSide(t, len)); f.turns = true; }
        f.x += w;
        f.lastText = i ? n : nullptr;
    }
    // A word that is wider than the line is cut into pieces.
    void longWord(Flow& f, Elem* n, const char* t, size_t len, bool wraps, bool pre) {
        const Style& s = *n->style;
        int w = textWidth(t, len, s.fontSize, s.face, pre), all = f.x1 - f.x0;
        if (w <= all || !wraps || all < s.fontSize) { word(f, n, t, len, w, wraps, pre); return; }
        while (len) {
            int have = f.started ? f.right - f.x - (f.space ? f.spaceW : 0) : all;
            if (have < s.fontSize * 2) { endLine(f); have = all; }
            const char *q = t, *end = t + len;
            size_t fit = 0;
            int x = 0;
            while (q < end) { // by halves would be faster, but words like this are rare
                const char* c = q;
                nextChar(q, end);
                x += textWidth(c, static_cast<size_t>(q - c), s.fontSize, s.face, true) ;
                if (x > have && fit) break;
                fit = static_cast<size_t>(q - t);
            }
            word(f, n, t, fit, textWidth(t, fit, s.fontSize, s.face, pre), false, pre);
            t += fit; len -= fit;
            if (len) endLine(f);
        }
    }
    void text(Flow& f, Elem* n) {
        const Style& s = *n->style;
        const char *t = said(n), *end = t + n->len;
        if (s.white == W_PRE || s.white == W_PREWRAP) {
            while (t < end) {
                const char* e = t;
                while (e < end && *e != '\n') e++;
                size_t len = static_cast<size_t>(e - t);
                if (len && t[len - 1] == '\r') len--;
                if (len) longWord(f, n, t, len, true, true); // even <pre> breaks rather than running out of the window
                if (e < end) { if (!f.started) { startLine(f, 0); Atom* a = atoms.add(); if (a) *a = {0, 0, 0, 0, 0, V_BASE, false, f.x, 0}; } endLine(f); }
                t = e + 1;
            }
            return;
        }
        bool wraps = s.white != W_NOWRAP;
        if (!wraps && f.space && f.breaks && !allBlank(n)) { // stays together, so all of it must fit
            int w = textWidth(said(n), n->len, s.fontSize, s.face);
            if (f.x + f.spaceW + w > f.right) endLine(f);
        }
        while (t < end) {
            if (isBlank(*t)) {
                bool line = false;
                while (t < end && isBlank(*t)) line |= *t++ == '\n';
                if (line && s.white == W_PRELINE) { endLine(f); continue; }
                if (f.started && !f.space) for (int i = f.first; i < atoms.n; i++) if (!atoms.at[i].noHeight) { f.space = true; f.breaks = wraps; f.spaceW = textWidth(" ", 1, s.fontSize, s.face); break; }
                continue;
            }
            const char* e = t;
            while (e < end && !isBlank(*e)) { e++; if (e[-1] == '-' && e - t > 2 && e < end && wraps && e[-2] != '-' && !isBlank(*e)) break; }
            glue = e == end && wraps ? glueAfter(n) : 0;
            bool clings = t == said(n) && f.started && !f.space && f.x < f.right + s.fontSize && clinging(t, end) == static_cast<size_t>(e - t);
            longWord(f, n, t, static_cast<size_t>(e - t), wraps && !clings, false);
            glue = 0;
            t = e;
            if ((++work & 1023) == 0) interruptRequested(); // let the others run
        }
    }
    void placeMarker(int base) {
        Elem* li = marker;
        marker = nullptr;
        const Style& s = *li->style;
        int size = s.fontSize;
        if (s.list <= 3) {
            Item* i = item(I_DOT, li);
            if (!i) return;
            i->w = i->h = most(size * 3 / 8, 4);
            i->x = s.rtl ? markerX + size * 7 / 8 - i->w : markerX - size * 7 / 8; i->y = base - size * 3 / 8 - i->h / 2;
            i->color = s.color; i->face = s.list;
            return;
        }
        int number = 1;
        if (li->parent) if (const char* v = attrOf(li->parent, "start")) { uint32_t k; if (parseNumber(v, &k, 1000000)) number = static_cast<int>(k); }
        for (const Elem* k = li->prev; k; k = k->prev) if (k->tag == T_LI && k->style->display != D_NONE) { number++; if (const char* v = attrOf(k, "value")) { uint32_t x; if (parseNumber(v, &x, 1000000)) { for (const Elem* q = k->next; q != li; q = q->next) if (q->tag == T_LI) x++; number = static_cast<int>(x) + 1; break; } } }
        if (const char* v = attrOf(li, "value")) { uint32_t x; if (parseNumber(v, &x, 1000000)) number = static_cast<int>(x); }
        char* t = static_cast<char*>(p.look.get(24));
        if (!t) return;
        if (s.list == 7 && number < 40) {
            static const char* const ONES[] = {"", "i", "ii", "iii", "iv", "v", "vi", "vii", "viii", "ix"};
            formatText(t, 24, "%s%s.", number >= 30 ? "xxx" : number >= 20 ? "xx" : number >= 10 ? "x" : "", ONES[number % 10]);
        } else if ((s.list == 5 || s.list == 6) && number <= 26 && number > 0) formatText(t, 24, "%c.", (s.list == 5 ? 'a' : 'A') + number - 1);
        else formatText(t, 24, "%d.", number);
        int up, down;
        fontMetrics(size, s.face, &up, &down);
        if (Item* i = item(I_TEXT, li)) {
            i->text = t; i->len = static_cast<uint32_t>(strlen(t));
            i->w = textWidth(t, i->len, size, s.face);
            i->x = s.rtl ? markerX + size * 3 / 8 : markerX - i->w - size * 3 / 8; i->y = base - up; i->h = up + down; i->base = up;
            i->size = static_cast<uint16_t>(size); i->face = s.face; i->color = s.color;
        }
    }

    // ---- Things in a line that are boxes ----
    void replaced(Elem* n, int x, int y, int w, int h) {
        const Style& s = *n->style;
        Frame k = frame(n);
        setFrame(k, s, x, y, w, h);
        if (s.hidden) return; // but scripts ask where it is
        Item* i = item(n->tag == T_IMG || n->framed || n->tag == T_CANVAS || isDrawing(n) || isFilm(n) ? I_IMAGE : I_FIELD, n);
        if (!i) return;
        int l = s.padding[3].px + s.border[3], r = s.padding[1].px + s.border[1], t = s.padding[0].px + s.border[0], b = s.padding[2].px + s.border[2];
        if (isTick(n)) l = r = t = b = 0;
        i->x = x + l; i->y = y + t; i->w = most(w - l - r, 0); i->h = most(h - t - b, 0);
        i->size = static_cast<uint16_t>(s.fontSize); i->face = s.face; i->color = s.color;
        i->radius = static_cast<uint16_t>(least(s.radius, least(i->w, i->h) / 2));
        if (isField(n)) fieldOf(p, n);
    }
    int anyBox(Elem* n, int x, int y, int w, int tall = -1) { // returns the height
        if (!isReplaced(n)) return box(n, x, y, w, tall);
        int rw, h, from = p.items.n;
        sizeOf(n, w, &rw, &h);
        uint16_t before = enter(n);
        replaced(n, x, y, w, h);
        layer = before;
        shift(*n->style, from, w, h);
        return h;
    }
    void atom(Flow& f, Elem* n) {
        const Style& s = *n->style;
        int base = f.x1 - f.x0, w = usedWidth(n, base, true), ml = s.margin[3].set ? s.margin[3].of(base) : 0, mr = s.margin[1].set ? s.margin[1].of(base) : 0, mt = s.margin[0].of(base), mb = s.margin[2].of(base);
        room(f, w + ml + mr, s.white != W_NOWRAP || f.box->style->white != W_NOWRAP);
        int from = p.items.n, y = sp->y, h;
        lastBase = -1;
        if (isReplaced(n)) { int rw; sizeOf(n, base, &rw, &h); uint16_t before = enter(n); replaced(n, f.x + ml, y, rw, h); layer = before; zoom(s, from, f.x + ml, y, rw, h); shift(s, from, rw, h); w = rw; if (!isTick(n) && !n->framed && n->tag != T_IMG && !isDrawing(n) && !isFilm(n)) { int up, down; fontMetrics(s.fontSize, s.face, &up, &down); lastBase = y + s.padding[0].px + s.border[0] + (lineOf(s) - up - down) / 2 + up; } }
        else h = box(n, f.x + ml, y, w, -1);
        int up = lastBase >= y && lastBase <= y + h && !s.clip ? lastBase - y : h;
        move(from, p.items.n, 0, -y - up);
        Atom* a = atoms.add();
        if (!a) return;
        *a = {from, p.items.n, w + ml + mr, up + mt, h - up + mb, s.vertical, false, f.x, 0};
        if (s.vertical == V_MIDDLE) {
            int middle = f.box->style->fontSize / 4, shift = up - h / 2 - middle; // its middle at half the height of an x
            move(from, p.items.n, 0, shift);
            a->up = h / 2 + middle + mt; a->down = h - h / 2 - middle + mb;
        }
        if (s.vertical == V_TEXTTOP || s.vertical == V_TEXTBOTTOM) { // at the edges of the letters, however high the line is
            int top, bottom;
            fontMetrics(f.box->style->fontSize, f.box->style->face, &top, &bottom);
            const int all = mt + h + mb;
            if (s.vertical == V_TEXTTOP) bottom = all - top; else top = all - bottom;
            move(from, p.items.n, 0, bottom - mb - (h - up));
            a->up = top; a->down = bottom;
        }
        if (s.position == P_RELATIVE) nudge(s, from, base);
        f.x += w + ml + mr;
        f.lastText = nullptr;
        lastBase = -1;
    }
    void floating(Flow& f, Elem* n) {
        const Style& s = *n->style;
        int base = f.x1 - f.x0, w = usedWidth(n, base, true), ml = s.margin[3].set ? s.margin[3].of(base) : 0, mr = s.margin[1].set ? s.margin[1].of(base) : 0, mt = s.margin[0].of(base), mb = s.margin[2].of(base);
        int all = w + ml + mr;
        if (!f.started) flush();
        if (s.clear) clearSide(s.clear);
        int y = sp->y, l, r;
        if (f.started && f.x + all > f.right) y += lineOf(*f.box->style); // no room beside this line
        for (;;) { l = f.x0; r = f.x1; range(y, 1, &l, &r); if (r - l >= all || (l == f.x0 && r == f.x1) || !belowNext(&y)) break; }
        int x = s.side == 1 ? l + ml : r - mr - w;
        Elem* held = marker;
        marker = nullptr;
        int h = anyBox(n, x, y + mt, w);
        marker = held;
        if (sp->floatCount == 24) { for (int i = 1; i < 24; i++) sp->floats[i - 1] = sp->floats[i]; sp->floatCount--; }
        sp->floats[sp->floatCount++] = {x - ml, x + w + mr, y, y + mt + h + mb, s.side == 1};
        if (f.started && y == sp->y) { // the line gets shorter
            if (s.side == 1) { for (int i = f.first; i < atoms.n; i++) move(atoms.at[i].from, atoms.at[i].to, all, 0); f.x += all; f.left += all; for (int i = 0; i < f.decos; i++) f.deco[i].x += all; }
            else f.right -= all;
        }
        f.lastText = nullptr;
    }
    static bool isBlockLevel(Display d) { return d == D_BLOCK || d == D_LIST || d == D_FLEX || d == D_GRID || d == D_TABLE || d >= D_ROW; }
    void children(Flow& f, Elem* parent) {
        for (Elem* c = parent->first; c; c = c->next) {
            const Style& s = *c->style;
            if (!c->tag) { if (parent->tag != T_DETAILS || parent->open) text(f, c); continue; }
            if (s.display == D_NONE || s.display == D_COLUMN) continue;
            if (c->tag == T_BR) {
                if (!f.started) { startLine(f, 0); if (Atom* a = atoms.add()) *a = {0, 0, 0, 0, 0, V_BASE, false, f.x, 0}; }
                endLine(f);
                if (s.clear) clearSide(s.clear);
                continue;
            }
            c->top = sp->y;
            c->left = f.started ? f.x : f.x0;
            if (s.position == P_ABSOLUTE) { if (Waiting* w = waiting.add()) { const bool below = f.started && !s.inLine; *w = {c, f.started && !below ? f.x : f.x0, sp->y + sp->plus - sp->minus, layer, below ? &f : nullptr}; f.under += below; } continue; }
            if (s.side) { floating(f, c); continue; }
            if (s.display == D_CONTENTS) { if (!tooDeep()) { depth++; children(f, c); depth--; } continue; }
            if (isBlockLevel(s.display)) { endLine(f); if (!tooDeep()) { depth++; block(c, f.x0, f.x1); depth--; } continue; }
            if (isReplaced(c) || s.display != D_INLINE) { if (!tooDeep()) { depth++; atom(f, c); depth--; } continue; }
            if (c->tag == T_IMG) { // no picture (yet): its description
                const char* a = attrOf(c, "alt");
                if (a && *a) longWord(f, c, a, strlen(a), true, false);
                continue;
            }
            // An inline element: goes on in this line.
            int base = f.x1 - f.x0, before = (s.margin[3].set ? s.margin[3].of(base) : 0), lead = s.padding[3].of(base) + s.border[3], tail = s.padding[1].of(base) + s.border[1] + (s.margin[1].set ? s.margin[1].of(base) : 0);
            bool drawn = ((s.background >> 24) || s.border[0] || s.border[1] || s.border[2] || s.border[3]) && f.decos < 10 && c->first;
            if (before || lead || drawn) {
                int need = before + lead + s.fontSize * 2;
                room(f, need, s.white != W_NOWRAP);
                f.x += before;
                f.lastText = nullptr;
            }
            if (drawn) { f.deco[f.decos] = {c, -1, f.x}; openDeco(f, f.deco[f.decos++]); }
            f.x += lead;
            if (!tooDeep()) { depth++; children(f, c); depth--; }
            if (drawn) { f.decos--; if (f.started) { f.x += s.padding[1].of(base) + s.border[1]; closeDeco(f, f.deco[f.decos]); f.x += tail - s.padding[1].of(base) - s.border[1]; } f.lastText = nullptr; }
            else if (tail && f.started) { f.x += tail; f.lastText = nullptr; }
        }
    }
    void contents(Elem* n, int x0, int x1) {
        Flow f;
        f.under = 0;
        memset(&f, 0, sizeof(f));
        f.box = n; f.x0 = x0; f.x1 = most(x1, x0); f.first = atoms.n;
        children(f, n);
        endLine(f);
    }

    // ---- Boxes among others, one below the other ----
    void block(Elem* n, int x0, int x1) {
        x0 = most(least(x0, 1 << 23), -(1 << 23)); x1 = most(least(x1, 1 << 23), -(1 << 23)); // shares of shares can grow without end
        const Style& s = *n->style;
        int base = x1 - x0;
        if ((++work & 255) == 0) interruptRequested();
        if (s.clear) clearSide(s.clear);
        margin(s.margin[0].of(base));
        bool apart = s.display == D_FLEX || s.display == D_GRID || s.display == D_TABLE || s.clip || s.scroll || s.aspect || isReplaced(n) || s.display == D_CAPTION;
        int left = x0, right = x1;
        if (apart) {
            flush();
            int y = sp->y;
            if (sp->floatCount) {
                if (!s.width.set) measure(n);
                int need = s.width.set ? usedWidth(n, base, false) : least(n->minW, base);
                for (;;) { left = x0; right = x1; range(y, 1, &left, &right); if (right - left >= need || (left == x0 && right == x1) || !belowNext(&y)) break; }
                sp->y = y;
            }
        }
        int space = right - left, w = usedWidth(n, s.width.set ? base : space, s.display == D_TABLE || isReplaced(n));
        int ml = s.margin[3].set ? s.margin[3].of(base) : 0, mr = s.margin[1].set ? s.margin[1].of(base) : 0, over = space - w - ml - mr;
        int x = left + ml;
        bool centered = n->parent && n->parent->style->align == AL_CENTER && (n->parent->tag == T_CENTER || attrOf(n->parent, "align"));
        bool rtl = n->parent && n->parent->style->rtl;
        if (over < 0 && rtl && s.margin[3].set) x += over; // sticks out on the other side
        if (over > 0) { if (!s.margin[3].set && !s.margin[1].set) x += over / 2; else if (!s.margin[3].set) x += over; else if (centered) x += over / 2; else if (n->parent && n->parent->style->align == AL_END && attrOf(n->parent, "align")) x += over; else if (rtl && s.margin[1].set) x += over; }
        int from = p.items.n, waits = waiting.n;
        if (apart) {
            int h = isReplaced(n) ? anyBox(n, x, sp->y, w) : box(n, x, sp->y, w, -1);
            if (s.position == P_RELATIVE) nudge(s, from, base);
            sp->y += h;
            margin(s.margin[2].of(base));
            return;
        }
        Opened o = {0, false, sp->open};
        sp->open = &o;
        uint16_t before = enter(n);
        Frame k = frame(n);
        int top = s.padding[0].of(base) + s.border[0], bottom = s.padding[2].of(base) + s.border[2];
        int given = high(s.height), low = high(s.minHeight), fixed = given >= 0 ? given + (s.borderBox ? 0 : top + bottom) : 0;
        int inner = given >= 0 ? most(fixed - top - bottom, 0) : -1;
        if (low >= 0) fixed = most(fixed, low + (s.borderBox ? 0 : top + bottom));
        if (top || fixed || n == p.html) flush(); // margins do not reach out of the root
        sp->y += top;
        int in0 = x + s.padding[3].of(base) + s.border[3], in1 = x + w - s.padding[1].of(base) - s.border[1];
        if (s.display == D_LIST && s.list) { marker = n; markerX = s.rtl ? in1 : in0; }
        if (n->tag == T_SUMMARY && s.list && in0 < p.width) in0 += s.fontSize;
        if (n->tag == T_SUMMARY) markerX = in0;
        { Inside i(*this, inner); contents(n, in0, in1); }
        if (marker == n) marker = nullptr;
        if (bottom) flush();
        sp->y += bottom;
        sp->open = o.up;
        if (!o.set) o.start = sp->y + sp->plus - sp->minus;
        else if (fixed && sp->y < o.start + fixed) { sp->plus = sp->minus = 0; sp->y = o.start + fixed; }
        n->top = o.start;
        int h = o.set ? sp->y - o.start : 0;
        setFrame(k, s, x, o.start, w, h);
        if (s.position != P_STATIC || n == p.html) place(waits, x + s.border[3], o.start + s.border[0], w - s.border[1] - s.border[3], n == p.html ? p.tall : h - s.border[0] - s.border[2], n == p.html);
        layer = before;
        zoom(s, from, x, o.start, w, h);
        if (s.position == P_RELATIVE) nudge(s, from, base);
        shift(s, from, w, h);
        margin(s.margin[2].of(base));
    }
    void shift(const Style& s, int from, int w, int h) { if (s.moved) move(from, p.items.n, s.shiftX.of(w), s.shiftY.of(h)); }
    // Boxes and pictures change their size, and so do letters if they keep their form; else those only move, or go away when they would be far too large.
    void zoom(const Style& s, int from, int x, int y, int w, int h) {
        if (!s.moreX && !s.moreY) return;
        int ox = x + (s.fromX.set ? s.fromX.of(w) : w / 2), oy = y + (s.fromY.set ? s.fromY.of(h) : h / 2), c0 = 1 << 30, c1 = -1;
        auto within1 = [](int64_t v) { return static_cast<int>(v < -500000000 ? -500000000 : v > 500000000 ? 500000000 : v); };
        auto span = [&](int o, int more, int* a, int* b) { // from a to b
            int64_t p0 = o + (static_cast<int64_t>(*a) - o) * (1000 + more) / 1000, p1 = o + (static_cast<int64_t>(*b) - o) * (1000 + more) / 1000;
            *a = within1(p0 < p1 ? p0 : p1); *b = within1(p0 < p1 ? p1 : p0);
        };
        for (int i = from; i < p.items.n; i++) {
            Item& k = p.items.at[i];
            int xe = k.x + k.w, ye = k.y + k.h;
            span(ox, s.moreX, &k.x, &xe); span(oy, s.moreY, &k.y, &ye);
            if (k.kind == I_TEXT && s.moreX == s.moreY) { // the letters as well
                const int size = static_cast<int>(static_cast<int64_t>(k.size) * (1000 + s.moreX) / 1000);
                if (size < 5 || size > 400) k.kind = I_NONE; else { k.size = static_cast<uint16_t>(size); k.base = within1(static_cast<int64_t>(k.base) * (1000 + s.moreX) / 1000); k.w = xe - k.x; k.h = ye - k.y; }
            } else if (k.kind == I_TEXT || k.kind == I_FIELD || k.kind == I_DOT) { if (xe - k.x < k.w / 2 || ye - k.y < k.h / 2) k.kind = I_NONE; else { k.x += (xe - k.x - k.w) / 2; k.y += (ye - k.y - k.h) / 2; } }
            else {
                k.w = xe - k.x; k.h = ye - k.y;
                if (k.kind == I_BACK || k.kind == I_CUT) { // the picture in it goes along
                    auto both = [](int64_t was, int more) { const int64_t v = (1000 + was) * (1000 + more) / 1000 - 1000; return static_cast<int>(v < -100000 ? -100000 : v > 100000 ? 100000 : v); };
                    k.base = both(k.base, s.moreX); k.len = static_cast<uint32_t>(both(static_cast<int>(k.len), s.moreY));
                }
            }
            if (k.clip > clip) { c0 = least(c0, k.clip); c1 = most(c1, k.clip); }
        }
        for (int c = most(c0, 0); c <= c1; c++) { Clip& k = p.clips.at[c]; span(ox, s.moreX, &k.x0, &k.x1); span(oy, s.moreY, &k.y0, &k.y1); }
    }
    void nudge(const Style& s, int from, int base) {
        int dx = s.inset[3].set ? s.inset[3].of(base) : s.inset[1].set ? -s.inset[1].of(base) : 0, tall = most(within, 0), dy = s.inset[0].set ? s.inset[0].of(tall) : s.inset[2].set ? -s.inset[2].of(tall) : 0;
        if (dx || dy) move(from, p.items.n, dx, dy);
    }
    // A box that arranges its inside by itself. x, y, w: of the border box; tall:
    // a height given from outside, or -1. Returns the height.
    int box(Elem* n, int x, int y, int w, int tall) {
        const Style& s = *n->style;
        if (tooDeep()) return 0;
        depth++;
        Space own;
        own.y = y; own.plus = own.minus = 0; own.open = nullptr; own.floatCount = 0;
        Space* before = sp;
        sp = &own;
        Elem* held = marker;
        marker = nullptr;
        n->top = y;
        int waits = waiting.n, items = p.items.n;
        uint16_t below = enter(n);
        Frame k = frame(n);
        const int inside = p.items.n;
        int top = s.padding[0].of(w) + s.border[0], bottom = s.padding[2].of(w) + s.border[2], x0 = x + s.padding[3].of(w) + s.border[3], x1 = most(x + w - s.padding[1].of(w) - s.border[1], x0);
        int extra = s.borderBox ? 0 : top + bottom, given = high(s.height), upper = high(s.maxHeight), lower = high(s.minHeight), fixed = tall >= 0 ? tall : given >= 0 ? given + extra : -1, limit = upper >= 0 ? upper + extra : 1 << 30;
        const bool shaped = fixed < 0 && s.aspect && !s.height.set;
        if (shaped) fixed = most(static_cast<int>(least((static_cast<int64_t>(w) - (s.borderBox ? 0 : edges(s, w))) * 1000 / s.aspect, static_cast<int64_t>(1 << 24))) + extra, 0);
        int16_t outer = clip;
        bool cut = s.clip;
        if (cut && p.clips.n < 30000) {
            Clip c = {x + s.border[3], y + s.border[0], x + w - s.border[1], 1 << 30};
            if (fixed >= 0) c.y1 = y + least(fixed, limit) - s.border[2]; else if (limit < 1 << 30) c.y1 = y + limit - s.border[2];
            if (outer >= 0) { const Clip& q = p.clips.at[outer]; c.x0 = most(c.x0, q.x0); c.y0 = most(c.y0, q.y0); c.x1 = least(c.x1, q.x1); c.y1 = least(c.y1, q.y1); }
            if (Clip* a = p.clips.add()) { *a = c; clip = static_cast<int16_t>(p.clips.n - 1); }
        }
        own.y = y + top;
        int least1 = lower >= 0 ? lower + extra : 0, inner = fixed >= 0 ? fixed - top - bottom : least1 ? least1 - top - bottom : -1;
        Inside in(*this, fixed >= 0 && s.display != D_GRID && s.display != D_INLINE_GRID && s.display != D_TABLE && s.display != D_INLINE_TABLE ? most(fixed - top - bottom, 0) : -1);
        if (s.display == D_FLEX || s.display == D_INLINE_FLEX) flex(n, x0, x1, inner);
        else if (s.display == D_GRID || s.display == D_INLINE_GRID) grid(n, x0, x1, inner);
        else if (s.display == D_TABLE || s.display == D_INLINE_TABLE) table(n, x0, x1, inner);
        else {
            if (s.display == D_LIST && s.list) { marker = n; markerX = s.rtl ? x1 : x0; }
            contents(n, x0, x1);
        }
        flush();
        for (int i = 0; i < own.floatCount; i++) own.y = most(own.y, own.floats[i].y1);
        int h = own.y + bottom - y;
        if (shaped && !s.clip) h = most(h, least(fixed, limit)); // grows with what is in it
        else if (fixed >= 0 && (h < fixed || tall < 0 || (s.clip && !s.scroll)) && (h < fixed || (s.display != D_CELL && s.display != D_TABLE && s.display != D_INLINE_TABLE && s.display != D_ROW))) h = fixed; // what does not fit sticks out
        if (s.clip && h > limit) h = limit;
        h = most(h, least1);
        if (n->tag == T_BUTTON && s.display != D_FLEX && s.display != D_INLINE_FLEX && s.display != D_GRID && s.display != D_INLINE_GRID && h > own.y + bottom - y + 1) move(inside, p.items.n, 0, (h - (own.y + bottom - y)) / 2); // in the middle
        if (clip != outer) { Clip& c = p.clips.at[clip]; c.y1 = least(c.y1, y + h - s.border[2]); } // now its height is known
        setFrame(k, s, x, y, w, h);
        if (s.position != P_STATIC) place(waits, x + s.border[3], y + s.border[0], w - s.border[1] - s.border[3], h - s.border[0] - s.border[2]); // cut off by this box as well
        clip = outer;
        layer = below;
        zoom(s, items, x, y, w, h);
        shift(s, items, w, h);
        sp = before;
        marker = held;
        depth--;
        return h;
    }
    // Boxes that lie somewhere in their nearest positioned parent.
    void place(int from, int x, int y, int w, int h, bool root = false) {
        const uint16_t mine = layer;
        int keep = from, base = lastBase; // fixed ones go on to the root
        Inside in(*this, h);
        for (int i = from; i < waiting.n; i++) { // the list can grow
            Waiting k = waiting.at[i];
            if (k.n->style->fixed && !root) { waiting.at[keep++] = k; continue; }
            const Style& s = *k.n->style;
            if (tooDeep()) break;
            layer = k.layer;
            int start = p.items.n, ml = s.margin[3].set ? s.margin[3].of(w) : 0, mr = s.margin[1].set ? s.margin[1].of(w) : 0, bw;
            if (!s.width.set && s.inset[1].set && s.inset[3].set && !isReplaced(k.n)) bw = limited(s, w - s.inset[1].of(w) - s.inset[3].of(w) - ml - mr, w); else bw = usedWidth(k.n, w, true);
            int bx = s.inset[3].set ? x + s.inset[3].of(w) + ml : s.inset[1].set ? x + w - s.inset[1].of(w) - mr - bw : k.x + ml;
            if (s.inset[3].set && s.inset[1].set && !s.margin[3].set && !s.margin[1].set) bx = x + (w - bw) / 2;
            int by = s.inset[0].set ? y + s.inset[0].of(h) + s.margin[0].of(w) : s.inset[2].set ? y : k.y + s.margin[0].of(w);
            int tall = s.height.set && s.height.part ? s.height.of(h) : !s.height.set && s.inset[0].set && s.inset[2].set && !isReplaced(k.n) ? most(h - s.inset[0].of(h) - s.inset[2].of(h) - s.margin[0].of(w) - s.margin[2].of(w), 0) : -1;
            int bh;
            if (isReplaced(k.n)) bh = anyBox(k.n, bx, by, bw); else bh = box(k.n, bx, by, bw, tall);
            if (!s.inset[0].set && s.inset[2].set) move(start, p.items.n, 0, h - s.inset[2].of(h) - bh - s.margin[2].of(w));
        }
        waiting.n = least(waiting.n, keep);
        lastBase = base;
        layer = mine;
    }

    // ---- Flexible rows and columns ----
    // Text directly inside gets a box of its own.
    void wrapTexts(Elem* n) {
        for (Elem* c = n->first; c; c = c->next) {
            if (c->tag || allBlank(c)) continue;
            Elem* w = p.look.make<Elem>();
            Style* s = w ? p.look.make<Style>() : nullptr;
            Elem** known = s ? p.wraps.add() : nullptr;
            if (!known) return;
            *known = w;
            w->made = true;
            *s = *n->style;
            Style plain;
            memset(&plain, 0, sizeof(plain));
            s->display = D_BLOCK; s->position = P_STATIC; s->side = 0; s->background = 0; s->radius = 0; s->lines = 0; s->back = s->cut = nullptr; s->masked = s->zSet = s->moved = false; s->opacity = 256;
            s->clip = s->scroll = s->borderBox = false;
            for (int i = 0; i < 4; i++) { s->margin[i] = s->padding[i] = {0, 0, true}; s->border[i] = 0; s->inset[i] = plain.inset[i]; }
            s->width = s->height = s->minWidth = s->maxWidth = s->minHeight = s->maxHeight = s->basis = plain.width;
            s->grow = 0; s->shrink = 1000; s->self = AL_AUTO; s->order = 0; s->areas = s->area = s->columns = s->gridColumn = s->gridRow = nullptr;
            w->tag = T_OTHER; w->name = ""; w->style = s; w->link = n->link;
            w->parent = n; w->prev = c->prev; w->next = c->next;
            if (c->prev) c->prev->next = w; else n->first = w;
            if (c->next) c->next->prev = w; else n->last = w;
            w->first = w->last = c;
            c->parent = w; c->prev = c->next = nullptr;
            c->style = s;
            c = w;
        }
    }
    bool collect(Elem* n, List<Child>& list, int x0) {
        wrapTexts(n);
        for (Elem* c = n->first; c; c = c->next) {
            if (!c->tag || c->style->display == D_NONE || list.n >= 3000) continue;
            if (c->style->position == P_ABSOLUTE) { if (Waiting* w = waiting.add()) *w = {c, x0, sp->y, layer, nullptr}; continue; }
            if (c->style->display == D_CONTENTS) { if (!tooDeep()) { depth++; collect(c, list, x0); depth--; } continue; }
            Child* k = list.add();
            if (!k) return false;
            k->n = c;
            for (int i = list.n - 1; i && list.at[i - 1].n->style->order > c->style->order; i--) { Child t = list.at[i]; list.at[i] = list.at[i - 1]; list.at[i - 1] = t; }
        }
        return true;
    }
    void flex(Elem* n, int x0, int x1, int inner) {
        const Style& s = *n->style;
        List<Child> list;
        collect(n, list, x0);
        int W = x1 - x0, gapX = s.gapX.set ? s.gapX.of(W) : 0, gapY = s.gapY.set ? s.gapY.px : 0;
        if (s.reverse) for (int i = 0; i < list.n / 2; i++) { Child t = list.at[i]; list.at[i] = list.at[list.n - 1 - i]; list.at[list.n - 1 - i] = t; }
        if (s.column) {
            int top = sp->y, first = p.items.n;
            for (int i = 0; i < list.n; i++) {
                Child& c = list.at[i];
                const Style& k = *c.n->style;
                int align = k.self == AL_AUTO ? s.items : k.self, ml = k.margin[3].set ? k.margin[3].of(W) : 0, mr = k.margin[1].set ? k.margin[1].of(W) : 0;
                bool autoL = !k.margin[3].set, autoR = !k.margin[1].set;
                int w = usedWidth(c.n, W, align != AL_STRETCH || autoL || autoR), free = W - w - ml - mr;
                int x = x0 + ml + (free > 0 ? autoL && autoR ? free / 2 : autoL ? free : autoR ? 0 : align == AL_CENTER ? free / 2 : align == AL_END ? free : 0 : 0);
                if (s.rtl && free > 0 && !autoL && !autoR && align != AL_CENTER) x = x0 + ml + (align == AL_END ? 0 : free);
                if (i) sp->y += gapY;
                sp->y += k.margin[0].of(W);
                c.x = x; c.w = w; c.y = sp->y; c.waits = waiting.n; c.clips = p.clips.n; c.layers = contexts.n;
                int from = p.items.n, h = anyBox(c.n, x, sp->y, w);
                if (k.position == P_RELATIVE) nudge(k, from, W);
                c.from = from; c.to = p.items.n; c.h = h;
                sp->y += h + k.margin[2].of(W);
            }
            int free = inner - (sp->y - top);
            int64_t grows = 0;
            if (free > 0) for (int i = 0; i < list.n; i++) grows += list.at[i].n->style->grow;
            if (grows) { // those that grow share what is left
                int by = 0;
                bool anew = false; // what is inside has to know the height as well: everything from there on is made again
                for (int i = 0; i < list.n; i++) {
                    Child& c = list.at[i];
                    int more = static_cast<int>(static_cast<int64_t>(free) * c.n->style->grow / (grows < 1000 ? 1000 : grows));
                    if (!anew && more && again < 4 && heeds(c.n)) { anew = true; p.items.n = c.from; waiting.n = c.waits; p.clips.n = c.clips; contexts.n = c.layers; }
                    if (anew) {
                        again++;
                        c.from = p.items.n;
                        const int h = anyBox(c.n, c.x, c.y + by, c.w, more ? c.h + more : -1);
                        again--;
                        if (c.n->style->position == P_RELATIVE) nudge(*c.n->style, c.from, W);
                        c.to = p.items.n;
                        if (more) by += most(h - c.h, 0);
                        continue;
                    }
                    if (by) move(c.from, c.to, 0, by);
                    if (more) { stretch(c.from, c.to, c.n, c.h + more); by += more; }
                }
                sp->y += by;
                free = 0;
            }
            if (free > 0) { if (s.justify == AL_CENTER) move(first, p.items.n, 0, free / 2); else if (s.justify == AL_END) move(first, p.items.n, 0, free); sp->y += free; }
            list.release();
            return;
        }
        for (int i = 0; i < list.n; i++) {
            Child& c = list.at[i];
            const Style& k = *c.n->style;
            int e = k.borderBox ? 0 : edges(k, W);
            measure(c.n);
            if (k.basis.set) c.w = most(k.basis.of(W) + e, isReplaced(c.n) ? 0 : edges(k, W));
            else if (k.width.set || isReplaced(c.n)) c.w = usedWidth(c.n, W, true);
            else c.w = c.n->maxW;
            c.w = limited(k, c.w, W);
            c.min = k.minWidth.set ? k.minWidth.of(W) + e : k.clip || k.scroll ? edges(k, W) : least(c.n->minW, k.width.set ? c.w : c.n->minW);
            if (c.min > W) c.min = W;
        }
        for (int a = 0, b; a < list.n; a = b) {
            int sum = 0;
            for (b = a; b < list.n; b++) { int add = list.at[b].w + margins(*list.at[b].n->style, W) + (b > a ? gapX : 0); if (s.wrap && b > a && sum + add > W) break; sum += add; }
            int free = W - sum;
            for (int round = 0; round < 6 && free; round++) {
                int64_t total = 0;
                for (int i = a; i < b; i++) {
                    Child& c = list.at[i];
                    const Style& k = *c.n->style;
                    if (free > 0) { if (limited(k, c.w + 1, W) > c.w) total += k.grow; }
                    else if (c.w > c.min) total += static_cast<int64_t>(k.shrink) * most(c.w, 1);
                }
                if (!total) break;
                int left = free;
                for (int i = a; i < b; i++) {
                    Child& c = list.at[i];
                    const Style& k = *c.n->style;
                    int64_t part = free > 0 ? (limited(k, c.w + 1, W) > c.w ? k.grow : 0) : c.w > c.min ? static_cast<int64_t>(k.shrink) * most(c.w, 1) : 0;
                    if (!part) continue;
                    int to = c.w + static_cast<int>(free * part / (total < 1000 && free > 0 ? 1000 : total));
                    to = free > 0 ? limited(k, to, W) : most(to, c.min);
                    left -= to - c.w;
                    c.w = to;
                }
                if (left == free) break;
                free = left;
            }
            int autos = 0, count = b - a, x = x0, between = gapX;
            for (int i = a; i < b; i++) { const Style& k = *list.at[i].n->style; autos += !k.margin[3].set + !k.margin[1].set; }
            if (free > 0 && !autos) {
                if (s.justify == AL_CENTER) x += free / 2;
                else if (s.justify == AL_END) x += free;
                else if (s.justify == AL_BETWEEN && count > 1) between += free / (count - 1);
                else if (s.justify == AL_AROUND) { x += free / count / 2; between += free / count; }
            }
            int top = sp->y, tall = 0, baseline = 0, before = s.rtl ? 1 : 3, behind = 4 - before;
            for (int i = a; i < b; i++) {
                Child& c = list.at[i];
                const Style& k = *c.n->style;
                x += k.margin[before].set ? k.margin[before].of(W) : free > 0 ? free / autos : 0;
                c.from = p.items.n;
                lastBase = -1;
                bool fills = inner >= 0 && !s.wrap && !k.height.set && (k.self == AL_AUTO ? s.items : k.self) == AL_STRETCH && k.margin[0].set && k.margin[2].set && !k.maxHeight.set;
                c.h = anyBox(c.n, s.rtl ? x0 + x1 - x - c.w : x, top + k.margin[0].of(W), c.w, fills ? most(inner - k.margin[0].of(W) - k.margin[2].of(W), 0) : -1);
                c.y = lastBase >= 0 ? lastBase - top : c.h;
                baseline = most(baseline, c.y);
                c.to = p.items.n;
                tall = most(tall, c.h + k.margin[0].of(W) + k.margin[2].of(W));
                x += c.w + (k.margin[behind].set ? k.margin[behind].of(W) : free > 0 ? free / autos : 0) + between;
            }
            if (!s.wrap || (a == 0 && b == list.n)) tall = most(tall, inner);
            for (int i = a; i < b; i++) {
                Child& c = list.at[i];
                const Style& k = *c.n->style;
                int align = k.self == AL_AUTO ? s.items : k.self, spare = tall - c.h - k.margin[0].of(W) - k.margin[2].of(W);
                if (align == AL_CENTER) move(c.from, c.to, 0, spare / 2);
                else if (align == AL_END) move(c.from, c.to, 0, spare);
                else if (align == AL_BASE) move(c.from, c.to, 0, least(baseline - c.y, spare));
                else if (align == AL_STRETCH && !k.height.set) stretch(c.from, c.to, c.n, c.h + spare);
                if (k.position == P_RELATIVE) { int dx = k.inset[3].set ? k.inset[3].of(W) : 0, dy = k.inset[0].set ? k.inset[0].px : 0; move(c.from, c.to, dx, dy); }
            }
            sp->y = top + tall + (b < list.n ? gapY : 0);
        }
        list.release();
    }

    // ---- Grids ----
    static bool partOf(const char*& t, const char** at, size_t* n) { // up to a blank, brackets kept whole
        while (isBlank(*t)) t++;
        if (!*t || *t == '/') return false;
        *at = t;
        int deep = 0;
        while (*t && (deep || (!isBlank(*t) && *t != '/'))) { if (*t == '(' || *t == '[') deep++; const bool close = *t == ')' || *t == ']'; t++; if (close && --deep <= 0) break; }
        *n = static_cast<size_t>(t - *at);
        return true;
    }
    Track track(const char* t, size_t n) const {
        Track k = {0, 0, 0, false, false};
        char w[256];
        copyText(w, sizeof(w), "");
        size_t m = n < 255 ? n : 255;
        memcpy(w, t, m);
        w[m] = '\0';
        if (startsWith(w, "minmax(")) {
            char* comma = w + 7;
            int deep = 0;
            while (*comma && (deep || *comma != ',')) { if (*comma == '(') deep++; if (*comma == ')') deep--; comma++; }
            if (*comma) {
                *comma = '\0';
                Track low = track(w + 7, strlen(w + 7));
                char* high = comma + 1;
                while (*high == ' ') high++;
                size_t h = strlen(high);
                if (h && high[h - 1] == ')') h--;
                k = track(high, h);
                k.least = low.px;
                k.range = true;
            }
            return k;
        }
        int whole = 0, part = 0, digits = 0;
        const char* q = w;
        for (; *q >= '0' && *q <= '9'; q++) if (whole < 100000) whole = whole * 10 + *q - '0';
        if (*q == '.') for (q++; *q >= '0' && *q <= '9'; q++) if (digits < 3) { part = part * 10 + *q - '0'; digits++; }
        for (; digits < 3; digits++) part *= 10;
        if (q != w && startsWith(q, "fr")) k.share = whole * 1000 + part;
        else if (!cssLength(p, w, m, p.html->style->fontSize, gridWidth, &k.px)) k.fits = true;
        return k;
    }
    int gridWidth = 0;
    static size_t firstOf(const char* t) { const char* w; size_t n = 0; return partOf(t, &w, &n) ? n : 0; }
    int tracks(const Style& s, int W, Track* out, int cap) { return tracksOf(s.columns, s.gapX.set ? s.gapX.of(W) : 0, W, out, cap); }
    int tracksOf(const char* t, int gap, int W, Track* out, int cap) {
        int n = 0;
        const char* w;
        size_t m;
        gridWidth = W;
        while (t && n < cap && partOf(t, &w, &m)) {
            if (*w == '[') continue;
            if (m > 8 && startsWith(w, "repeat(")) {
                const char *in = w + 7, *end = w + m - 1, *q;
                int times = 0;
                bool fill = startsWith(in, "auto-fi");
                while (in < end && *in >= '0' && *in <= '9') times = least(times * 10 + *in++ - '0', 1000);
                while (in < end && *in != ',') in++;
                in++;
                Track one[8];
                int each = 0;
                size_t k;
                while (in < end && each < 8 && partOf(in, &q, &k)) { if (q + k > end) k = static_cast<size_t>(end - q); if (*q != '[') one[each++] = track(q, k); }
                if (!each) continue;
                if (fill) { int size = 0; for (int i = 0; i < each; i++) size += most(one[i].px, one[i].least) + gap; times = size > 0 && W ? most((W + gap) / size, 1) : 1; }
                for (int i = 0; i < times; i++) for (int j = 0; j < each && n < cap; j++) out[n++] = one[j];
                continue;
            }
            out[n++] = track(w, m);
        }
        return n;
    }
    // "2", "1 / 3", "span 2", "1 / -1": start (0 = anywhere) and how many.
    // The number of a line with a name, as in [content-start] 1fr [content-end].
    static int lineNamed(const char* columns, const char* name, size_t n, const char* more) {
        size_t m = strlen(more);
        int line = 1;
        const char* w;
        for (size_t len; columns && partOf(columns, &w, &len);) {
            if (*w != '[') {
                int times = 1, each = 1;
                if (startsWith(w, "repeat(")) { // names in it are not looked for
                    const char *in = w + 7, *end = w + len - 1, *q;
                    size_t k;
                    times = 0; each = 0;
                    while (in < end && *in >= '0' && *in <= '9') times = least(times * 10 + *in++ - '0', 1000);
                    while (in < end && *in != ',') in++;
                    in++;
                    while (in < end && partOf(in, &q, &k)) if (q < end && *q != '[') each++;
                    times = most(times, 1);
                }
                line += times * each;
                continue;
            }
            for (size_t i = 1; i + 1 < len;) {
                while (i < len && isBlank(w[i])) i++;
                size_t k = i;
                while (k < len && !isBlank(w[k]) && w[k] != ']') k++;
                if (k - i == n + m && memcmp(w + i, name, n) == 0 && memcmp(w + i + n, more, m) == 0) return line;
                i = k + 1;
            }
        }
        return 0;
    }
    // A line that an area begins or ends at; 0: there is no such area.
    static int areaLine(const char* areas, const char* name, size_t n, bool across, bool last) {
        char word[64];
        int r, c, rs, cs;
        if (!areas || n >= sizeof(word)) return 0;
        memcpy(word, name, n); word[n] = '\0';
        size_t cut = n > 6 && !strcmp(word + n - 6, "-start") ? 6 : n > 4 && !strcmp(word + n - 4, "-end") ? 4 : 0;
        bool found = findArea(areas, word, &r, &c, &rs, &cs);
        if (!found && cut) { word[n - cut] = '\0'; last = cut == 4; found = findArea(areas, word, &r, &c, &rs, &cs); }
        return found ? (across ? c + (last ? cs : 0) : r + (last ? rs : 0)) + 1 : 0;
    }
    static void lines(const char* t, int count, int* start, int* span, const char* columns = nullptr, const char* areas = nullptr, bool across = true) {
        *start = 0; *span = 1;
        int v[2] = {0, 0};
        bool spans[2] = {false, false};
        int k = 0;
        for (; t && *t && k < 2; ) {
            if (*t == '/') { k++; t++; continue; }
            if (startsWith(t, "span")) { spans[k] = true; t += 4; continue; }
            if ((*t >= '0' && *t <= '9') || *t == '-') { bool minus = *t == '-'; if (minus) t++; int x = 0; bool any = false; while (*t >= '0' && *t <= '9') { x = least(x * 10 + *t++ - '0', 1000); any = true; } if (any) v[k] = minus ? most(count + 2 - x, 1) : x; /* never before the first line */ continue; }
            size_t n = 0;
            while (t[n] && !isBlank(t[n]) && t[n] != '/') n++;
            if (n == 4 && !memcmp(t, "auto", 4)) { t += n; continue; }
            if (n && (v[k] = areaLine(areas, t, n, across, k))) { if (!k && !t[n]) v[1] = areaLine(areas, t, n, across, true); t += n; continue; }
            if (columns && n) { v[k] = lineNamed(columns, t, n, ""); if (!v[k]) v[k] = lineNamed(columns, t, n, k ? "-end" : "-start"); if (!k && v[0] && !strlen(t + n)) v[1] = lineNamed(columns, t, n, "-end"); }
            t += n ? n : 1;
        }
        if (spans[0]) *span = most(v[0], 1);
        else { *start = v[0]; if (spans[1]) *span = most(v[1], 1); else if (v[1] > v[0] && v[0]) *span = v[1] - v[0]; }
    }
    static bool findArea(const char* areas, const char* name, int* row, int* col, int* rows, int* cols) {
        int r = -1, c = 0, r0 = -1, c0 = 0, r1 = 0, c1 = 0;
        bool in = false;
        size_t n = strlen(name);
        while (n && isBlank(name[n - 1])) n--;
        for (const char* t = areas; *t;) {
            if (*t == '"' || *t == '\'') { in = !in; if (in) { r++; c = 0; } t++; continue; }
            if (!in || isBlank(*t)) { t++; continue; }
            size_t k = 0;
            while (t[k] && !isBlank(t[k]) && t[k] != '"' && t[k] != '\'') k++;
            if (k == n && memcmp(t, name, n) == 0) { if (r0 < 0) { r0 = r; c0 = c; } r1 = r; c1 = c; }
            c++;
            t += k;
        }
        if (r0 < 0 || r1 > 100) return false;
        *row = r0; *col = c0; *rows = r1 - r0 + 1; *cols = most(c1 - c0 + 1, 1);
        return true;
    }
    void grid(Elem* n, int x0, int x1, int H) { // H: the height it has, or -1
        const Style& s = *n->style;
        static const int COLS = 24, ROWS = 600, SAID = 60;
        List<Child> list;
        collect(n, list, x0);
        Track t[COLS];
        int W = x1 - x0, gapX = s.gapX.set ? s.gapX.of(W) : 0, gapY = s.gapY.set ? s.gapY.px : 0, cols = tracks(s, W, t, COLS);
        if (!cols) {
            if (s.areas) { int c = 0; bool in = false; for (const char* a = s.areas; *a; a++) { if (*a == '"' || *a == '\'') { if (in) break; in = true; continue; } if (in && !isBlank(*a) && (isBlank(a[1]) || a[1] == '"' || a[1] == '\'')) c++; } cols = most(1, least(c, COLS)); }
            else cols = 1;
            for (int i = 0; i < cols; i++) t[i] = s.areas && cols > 1 ? Track{0, 0, 0, true, false} : Track{0, 1000, 0, false, false};
        }
        const int written = cols; // -1 is the last of these
        const bool open = !s.columns && !s.areas;
        Track rt[SAID];
        const int said = tracksOf(s.rowTracks, gapY, most(H, 0), rt, SAID); // rows with a size of their own
        gridWidth = W;
        const char* more = s.autoCols ? s.autoCols : "auto";
        const size_t moreLen = strlen(more);
        auto want = [&](int c) { if (open && (c > 1 || s.autoCols)) t[0] = track(more, moreLen); while (cols < c && cols < COLS) t[cols++] = track(more, moreLen); }; // columns that nobody described
        if (s.areas) { int c = 0; bool in = false; for (const char* a = s.areas; *a; a++) { if (*a == '"' || *a == '\'') { in = !in; if (in) c = 0; continue; } if (in && !isBlank(*a) && (isBlank(a[1]) || a[1] == '"' || a[1] == '\'')) want(++c); } }
        struct Place { int start, span, row, rows; bool set; };
        auto placeOf = [&](const Style& k) {
            Place q = {0, 1, 0, 1, false};
            const char *part[4] = {}, *a = k.area;
            size_t size[4] = {};
            int n = 0;
            for (; a && *a && n < 4; n++) { while (isBlank(*a)) a++; part[n] = a; while (*a && *a != '/') a++; size[n] = static_cast<size_t>(a - part[n]); while (size[n] && isBlank(part[n][size[n] - 1])) size[n]--; if (*a) a++; }
            if (n > 1) { // row / column / row / column
                char text[2][140];
                for (int i = 0; i < 2; i++) { size_t m = 0; for (int j = i; j < n && j < 4; j += 2) { if (j > 1) text[i][m++] = '/'; size_t z = size[j] < 60 ? size[j] : 60; memcpy(text[i] + m, part[j], z); m += z; } text[i][m] = '\0'; }
                lines(text[0], most(said, 1), &q.row, &q.rows, s.rowTracks, s.areas, false);
                if (n > 1) lines(text[1], written, &q.start, &q.span, s.columns, s.areas);
                return q;
            }
            if (k.area && s.areas && findArea(s.areas, k.area, &q.row, &q.start, &q.rows, &q.span)) { q.set = true; return q; }
            if (k.gridColumn) lines(k.gridColumn, written, &q.start, &q.span, s.columns, s.areas);
            else if (k.area && s.columns) lines(k.area, written, &q.start, &q.span, s.columns);
            if (k.gridRow) lines(k.gridRow, most(said, 1), &q.row, &q.rows, s.rowTracks, s.areas, false);
            return q;
        };
        for (int i = 0; i < list.n; i++) { Place q = placeOf(*list.at[i].n->style); want((q.set ? q.start : most(q.start - 1, 0)) + q.span); }
        uint32_t* used = static_cast<uint32_t*>(kmallocAny(ROWS * 12));
        if (!used) { list.release(); return; }
        memset(used, 0, ROWS * 12);
        int *height = reinterpret_cast<int*>(used) + ROWS, *at = height + ROWS, row = 0, col = 0, rows = 0;
        for (int i = 0; i < list.n; i++) {
            Child& c = list.at[i];
            const Style& k = *c.n->style;
            c.cols = c.rows = 1;
            int start = 0, startRow = 0;
            const Place q = placeOf(k);
            c.cols = q.span; c.rows = q.rows;
            if (q.set) { c.row = q.row; c.col = q.start; if (c.col >= cols) c.col = cols - 1; if (c.col + c.cols > cols) c.cols = cols - c.col; start = -1; }
            else { start = q.start; startRow = q.row; }
            c.cols = least(c.cols, cols);
            c.rows = least(c.rows, 50);
            uint32_t mask = (1u << c.cols) - 1;
            if (start >= 0 && s.gridDown && !startRow && !start) { // down first, then the next column
                const int deep = most(most(said, 1), c.rows);
                int r = row, q = col;
                for (;;) {
                    if (r + c.rows > deep) { r = 0; q++; }
                    want(q + c.cols);
                    if (q + c.cols > cols) { q = cols - c.cols; r = least(rows, ROWS - c.rows - 1); break; } // no more columns: below
                    bool taken = false;
                    for (int j = 0; j < c.rows; j++) if (used[r + j] & mask << q) taken = true;
                    if (!taken) break;
                    r++;
                }
                c.row = r; c.col = q;
                if (r < deep) { row = r + c.rows; col = q; }
            } else if (start >= 0) {
                int r = startRow ? least(startRow - 1, ROWS - 60) : row, q = start ? least(start - 1, cols - c.cols) : startRow ? 0 : col;
                for (;;) {
                    if (s.gridDown && startRow && !start) want(q + c.cols);
                    if (q + c.cols > cols) { q = start ? least(start - 1, cols - c.cols) : 0; r++; }
                    if (r + c.rows >= ROWS) { r = ROWS - c.rows - 1; break; }
                    bool taken = false;
                    for (int j = 0; j < c.rows; j++) if (used[r + j] & mask << q) taken = true;
                    if (!taken || (start && startRow)) break;
                    if (start) r++; else q++;
                }
                c.row = r; c.col = q;
                if (!startRow) { row = r; col = q + c.cols; }
            }
            for (int j = 0; j < c.rows; j++) used[c.row + j] |= mask << c.col;
            rows = most(rows, c.row + c.rows);
        }
        // Widths: fixed ones, then what the contents want, then shares of the rest.
        int64_t shares = 0;
        int left = W - gapX * (cols - 1);
        for (int j = 0; j < cols; j++) {
            Track& k = t[j];
            if (k.share) { shares += k.share; continue; }
            if (k.fits) {
                int min = 0;
                for (int i = 0; i < list.n; i++) { Child& c = list.at[i]; if (c.col == j && c.cols == 1) { measure(c.n); int m = margins(*c.n->style, W); k.px = most(k.px, c.n->maxW + m); min = most(min, c.n->minW + m); } }
                if (k.px > left) k.px = most(min, most(left, 0));
            }
            k.px = most(k.px, k.least);
            left -= k.px;
        }
        int need = 0;
        for (int j = 0; j < cols; j++) if (t[j].share) need += t[j].least;
        for (int j = 0; j < cols && left < need; j++) if (!t[j].share && !t[j].fits && t[j].least < t[j].px && t[j].range) { int cut = least(need - left, t[j].px - t[j].least); t[j].px -= cut; left += cut; }
        if (shares) {
            for (int round = 0; round < 3; round++) for (int j = 0; j < cols; j++) { // a share is never smaller than its minimum
                Track& k = t[j];
                if (k.share && k.least && left * static_cast<int64_t>(k.share) / shares < k.least) { k.px = k.least; left -= k.px; shares -= k.share; k.share = 0; if (!shares) break; }
            }
            for (int j = 0; j < cols; j++) if (t[j].share) t[j].px = most(static_cast<int>(most(left, 0) * static_cast<int64_t>(t[j].share) / shares), 0);
        } else if (left > 0) { int loose = 0; for (int j = 0; j < cols; j++) loose += t[j].fits; if (loose && s.justify == AL_START) for (int j = 0; j < cols; j++) if (t[j].fits) t[j].px += left / loose; }
        int start[COLS + 1];
        start[0] = x0;
        for (int j = 0; j < cols; j++) start[j + 1] = start[j] + t[j].px + gapX;
        int top = sp->y;
        // Rows whose height is known before anything is in them: what is in them can be a share of that.
        int early[SAID];
        bool sure = H >= 0 && rows > 0 && rows <= SAID && said <= SAID;
        {
            int64_t all = 0;
            int room = H - gapY * (most(rows, said) - 1);
            const bool one = sure && !said && rows == 1 && !s.autoRows && s.content == AL_STRETCH; // a single row fills it
            if (sure && !one && rows > said) sure = false;
            for (int r = 0; sure && !one && r < said; r++) { if (rt[r].fits || rt[r].range) sure = false; else if (rt[r].share) all += rt[r].share; else room -= rt[r].px; }
            for (int r = 0; sure && r < rows; r++) early[r] = one ? H : rt[r].share ? static_cast<int>(most(room, 0) * static_cast<int64_t>(rt[r].share) / all) : rt[r].px;
        }
        for (int i = 0; i < list.n; i++) {
            Child& c = list.at[i];
            const Style& k = *c.n->style;
            int known = -1;
            if (sure && c.row + c.rows <= rows) { known = gapY * (c.rows - 1); for (int j = 0; j < c.rows; j++) known += early[c.row + j]; }
            Inside area(*this, known);
            int w = start[c.col + c.cols] - gapX - start[c.col], ml = k.margin[3].set ? k.margin[3].of(w) : 0, across = k.selfAcross == AL_AUTO ? s.itemsAcross : k.selfAcross, bw = usedWidth(c.n, w, isReplaced(c.n) || across != AL_STRETCH || !k.margin[1].set || !k.margin[3].set), over = w - bw - margins(k, w);
            c.x = start[c.col] + ml + (over > 0 && !k.margin[3].set ? !k.margin[1].set ? over / 2 : over : 0);
            if (s.rtl) c.x += x0 + x1 - 2 * start[c.col] - w;
            if (over > 0 && k.margin[1].set && k.margin[3].set && across != AL_STRETCH) c.x = start[c.col] + ml + (across == AL_CENTER ? over / 2 : (across == AL_END) != s.rtl ? over : 0);
            c.from = p.items.n;
            c.h = anyBox(c.n, c.x, top + k.margin[0].of(w), bw) + k.margin[0].of(w) + k.margin[2].of(w);
            c.to = p.items.n;
            if (c.rows == 1) height[c.row] = most(height[c.row], c.h);
        }
        for (int i = 0; i < list.n; i++) if (list.at[i].rows > 1) {
            Child& c = list.at[i];
            int have = gapY * (c.rows - 1);
            for (int j = 0; j < c.rows; j++) have += height[c.row + j];
            if (c.h > have) height[c.row + c.rows - 1] += c.h - have;
        }
        rows = most(rows, said);
        const Track other = s.autoRows ? (gridWidth = most(H, 0), track(s.autoRows, firstOf(s.autoRows))) : Track{0, 0, 0, true, false};
        int64_t rowShares = 0;
        int sum = gapY * (rows - 1), unit = 0, loose = 0;
        for (int r = 0; r < rows; r++) {
            const Track& k = r < said ? rt[r] : other;
            if (k.share) { rowShares += k.share; unit = most(unit, static_cast<int>(height[r] * 1000ll / k.share)); height[r] = most(height[r], k.least); }
            else { height[r] = k.fits ? most(height[r], k.least) : k.range ? most(k.least, least(height[r], k.px)) : k.px; loose += k.fits; }
            sum += height[r];
        }
        if (rowShares && H < 0) for (int r = 0; r < rows; r++) { const Track& k = r < said ? rt[r] : other; if (k.share) height[r] = most(height[r], static_cast<int>(static_cast<int64_t>(unit) * k.share / 1000)); }
        if (rowShares && H >= 0) { // what is left of the height; none is lower than what it holds
            int64_t open = rowShares;
            int room = H - gapY * (rows - 1);
            for (int r = 0; r < rows; r++) if (!(r < said ? rt[r] : other).share) room -= height[r];
            uint32_t* full = used; // done with: marks the rows that are settled
            memset(full, 0, static_cast<size_t>(rows) * 4);
            for (bool again = true; again && open > 0;) {
                again = false;
                for (int r = 0; r < rows && open > 0; r++) { const Track& k = r < said ? rt[r] : other; if (k.share && !full[r] && most(room, 0) * static_cast<int64_t>(k.share) / open < height[r]) { full[r] = 1; room -= height[r]; open -= k.share; again = true; } }
            }
            for (int r = 0; r < rows && open > 0; r++) { const Track& k = r < said ? rt[r] : other; if (k.share && !full[r]) height[r] = static_cast<int>(most(room, 0) * static_cast<int64_t>(k.share) / open); }
        }
        int y = 0;
        if (!rowShares && H > sum && rows) {
            if (s.content == AL_STRETCH) { if (loose) for (int r = 0; r < rows; r++) if ((r < said ? rt[r] : other).fits) height[r] += (H - sum) / loose; }
            else if (s.content == AL_CENTER) y = (H - sum) / 2; else if (s.content == AL_END) y = H - sum;
        }
        for (int r = 0; r < rows; r++) { at[r] = y; y += height[r] + (height[r] || r + 1 < rows ? gapY : 0); }
        for (int i = 0; i < list.n; i++) {
            Child& c = list.at[i];
            const Style& k = *c.n->style;
            int tall = at[c.row + c.rows - 1] + height[c.row + c.rows - 1] - at[c.row], align = k.self == AL_AUTO ? s.items : k.self;
            if (!k.margin[0].set) align = k.margin[2].set ? AL_END : AL_CENTER; // margins that take all that is left
            else if (!k.margin[2].set) align = AL_START;
            move(c.from, c.to, 0, at[c.row] + (align == AL_CENTER ? (tall - c.h) / 2 : align == AL_END ? tall - c.h : 0));
            if (align == AL_STRETCH && !k.height.set && !k.aspect) stretch(c.from, c.to, c.n, tall - k.margin[0].px - k.margin[2].px);
        }
        sp->y = top + (rows ? at[rows - 1] + height[rows - 1] : 0);
        kfree(used);
        list.release();
    }

    // ---- Tables ----
    void rowsOf(Elem* n, List<Child>& cells, List<int>& until, int* row, List<Elem*>& rowNodes) {
        for (Elem* c = n->first; c; c = c->next) {
            if (!c->tag || c->style->display == D_NONE) continue;
            if (c->style->display == D_GROUP || c->tag == T_FORM) { if (!tooDeep()) { depth++; rowsOf(c, cells, until, row, rowNodes); depth--; } continue; }
            bool loose = c->style->display == D_CELL;  // cells without a row share one, for which their table stands in
            if ((c->style->display != D_ROW && !loose) || *row > 20000) continue;
            Elem** r = rowNodes.add();
            if (!r) return;
            *r = loose ? n : c;
            int col = 0;
            for (Elem* k = loose ? c : c->first; k; k = k->next) {
                if (loose) { if (k->tag && k->style->display != D_CELL && k->style->display != D_NONE) break; c = k; }
                if (!k->tag || k->style->display == D_NONE || k->style->position == P_ABSOLUTE) continue;
                while (col < until.n && until.at[col] > *row) col++; // taken by a cell from above
                uint32_t cs = 1, rs = 1;
                if (const char* v = attrOf(k, "colspan")) if (!parseNumber(v, &cs, 100) || !cs) cs = 1;
                if (const char* v = attrOf(k, "rowspan")) if (!parseNumber(v, &rs, 1000) || !rs) rs = 1;
                if (col + static_cast<int>(cs) > 100) break;
                while (until.n < col + static_cast<int>(cs)) if (!until.add()) return;
                for (uint32_t i = 0; i < cs; i++) until.at[col + static_cast<int>(i)] = *row + static_cast<int>(rs);
                Child* x = cells.add();
                if (!x) return;
                x->n = k; x->row = *row; x->col = col; x->cols = static_cast<int>(cs); x->rows = static_cast<int>(rs);
                col += static_cast<int>(cs);
            }
            (*row)++;
        }
    }
    static bool isRow(const Elem* n) { return n->style->display == D_ROW; }
    void table(Elem* n, int x0, int x1, int tall) { // tall: the height it was given, or -1
        const Style& s = *n->style;
        List<Child> cells;
        List<int> until;
        List<Elem*> rowNodes;
        int rows = 0, W = x1 - x0;
        for (Elem* c = n->first; c; c = c->next) if (c->tag && c->style->display == D_CAPTION) { int m = c->style->margin[0].px; sp->y += m; sp->y += box(c, x0, sp->y, W, -1) + c->style->margin[2].px; }
        rowsOf(n, cells, until, &rows, rowNodes);
        int cols = until.n, gap = s.cellSpacing;
        // Anything that is not a row would be lost.
        if (!cols) { contents(n, x0, x1); cells.release(); until.release(); rowNodes.release(); return; }
        int* memory = static_cast<int*>(kmallocAny(static_cast<size_t>(cols * 6 + rows * 2 + 4) * sizeof(int)));
        if (!memory) { cells.release(); until.release(); rowNodes.release(); return; }
        memset(memory, 0, static_cast<size_t>(cols * 6 + rows * 2 + 4) * sizeof(int));
        int *lo = memory, *hi = lo + cols, *wide = hi + cols, *part = wide + cols, *at = part + cols, *high = at + cols + 1, *topOf = high + rows, *said = topOf + rows; // said: it has a width of its own
        int space = W - gap * (cols + 1);
        for (int span = 1; span <= 100; span = span == 1 ? 2 : 101) for (int i = 0; i < cells.n; i++) { // single columns first
            Child& c = cells.at[i];
            if ((span == 1) != (c.cols == 1)) continue;
            const Style& k = *c.n->style;
            measure(c.n);
            int min = c.n->minW, max = c.n->maxW;
            if (c.cols == 1) {
                if (k.width.set && k.width.part) part[c.col] = most(part[c.col], k.width.part);
                else if (k.width.set) said[c.col] = 1;
                lo[c.col] = most(lo[c.col], min); hi[c.col] = most(hi[c.col], most(max, min));
                continue;
            }
            int sumLo = gap * (c.cols - 1), sumHi = sumLo;
            for (int j = 0; j < c.cols; j++) { sumLo += lo[c.col + j]; sumHi += hi[c.col + j]; }
            for (int j = 0; j < c.cols; j++) {
                if (min > sumLo) lo[c.col + j] += (min - sumLo) / c.cols;
                if (max > sumHi) hi[c.col + j] += (max - sumHi) / c.cols;
                hi[c.col + j] = most(hi[c.col + j], lo[c.col + j]);
            }
        }
        for (Elem* c = n->first, *next; c; c = next) { // widths from <col>
            next = c->next;
            if (c->tag == T_COLGROUP && c->first) { next = c->first; }
            else if (c->tag == T_COL) {
                int j = 0;
                for (const Elem* q = c->prev; q; q = q->prev) if (q->tag == T_COL) j++;
                if (j < cols && c->style->width.set) { if (c->style->width.part) part[j] = most(part[j], c->style->width.part); else hi[j] = most(lo[j], c->style->width.px); }
                if (!next && c->parent->tag == T_COLGROUP) next = c->parent->next;
            }
        }
        int sumLo = 0, sumHi = 0;
        for (int j = 0; j < cols; j++) { if (part[j]) hi[j] = most(lo[j], static_cast<int>(static_cast<int64_t>(space) * part[j] / 10000)); sumLo += lo[j]; sumHi += hi[j]; }
        for (int j = 0; j < cols; j++) {
            if (sumHi <= space) {
                int extra = space - sumHi, loose = 0;
                for (int q = 0; q < cols; q++) if (!part[q] && !said[q]) loose += hi[q];
                bool stays = part[j] || said[j];
                if (!loose) { stays = part[j]; for (int q = 0; q < cols; q++) if (!part[q]) loose += hi[q]; }
                wide[j] = hi[j] + (loose ? stays ? 0 : static_cast<int>(static_cast<int64_t>(extra) * hi[j] / loose) : extra / cols);
            } else if (sumLo >= space || sumHi == sumLo) wide[j] = lo[j];
            else wide[j] = lo[j] + static_cast<int>(static_cast<int64_t>(hi[j] - lo[j]) * (space - sumLo) / (sumHi - sumLo));
        }
        at[0] = x0 + gap;
        for (int j = 0; j < cols; j++) at[j + 1] = at[j] + wide[j] + gap;
        int y = sp->y + gap, cell = 0;
        Frame* frames = static_cast<Frame*>(kmallocAny(static_cast<size_t>(rows + 1) * sizeof(Frame)));
        for (int r = 0; r < rows; r++) {
            const bool made = !isRow(rowNodes.at[r]);
            const Style& q = *rowNodes.at[r]->style;
            Frame f = {-1, -1, -1, -1};
            if (!made) f = frame(rowNodes.at[r]);
            if (frames) frames[r] = f;
            topOf[r] = y;
            if (!made) rowNodes.at[r]->top = y;
            high[r] = !made && q.height.set && !q.height.part ? q.height.px : 0;
            for (; cell < cells.n && cells.at[cell].row == r; cell++) {
                Child& c = cells.at[cell];
                c.x = at[c.col];
                c.w = at[c.col + c.cols] - gap - at[c.col];
                if (s.rtl) c.x = x0 + at[cols] - c.x - c.w;
                c.from = p.items.n;
                c.h = box(c.n, c.x, y, c.w, -1);
                c.to = p.items.n;
                if (c.rows == 1) high[r] = most(high[r], c.h);
                if ((++work & 63) == 0) interruptRequested();
            }
            for (int i = 0; i < cell; i++) { // cells over several rows that end here
                Child& c = cells.at[i];
                if (c.rows > 1 && (c.row + c.rows - 1 == r || (r == rows - 1 && c.row + c.rows > rows))) high[r] = most(high[r], topOf[c.row] + c.h - y);
            }
            setFrame(f, q, x0 + gap, y, at[cols] - 2 * gap - x0, high[r]);
            y += high[r] + gap;
        }
        if (tall > y - sp->y && frames) { // the rows share what is left
            int more = tall - (y - sp->y), loose = 0, given = 0, down = 0, i = 0;
            for (int r = 0; r < rows; r++) if (!isRow(rowNodes.at[r]) || !rowNodes.at[r]->style->height.set) loose++;
            for (int r = 0, k = 0; r < rows; r++) {
                bool takes = !loose || !isRow(rowNodes.at[r]) || !rowNodes.at[r]->style->height.set;
                int part2 = takes ? static_cast<int>(static_cast<int64_t>(more) * (k + 1) / (loose ? loose : rows)) - given : 0;
                if (takes) k++;
                topOf[r] += down; high[r] += part2;
                if (isRow(rowNodes.at[r])) rowNodes.at[r]->top = topOf[r];
                setFrame(frames[r], *rowNodes.at[r]->style, x0 + gap, topOf[r], at[cols] - 2 * gap - x0, high[r]);
                for (; i < cells.n && cells.at[i].row == r; i++) if (down) move(cells.at[i].from, cells.at[i].to, 0, down);
                given += part2; down = given;
            }
            y += more;
        }
        for (int i = 0; i < cells.n; i++) {
            Child& c = cells.at[i];
            const Style& k = *c.n->style;
            int last = least(c.row + c.rows, rows) - 1, tall = topOf[last] + high[last] - topOf[c.row], spare = tall - c.h;
            int skip = 0; // the frame stays, only the contents move
            for (int j = c.from; j < c.to && j < c.from + 3; j++) if (p.items.at[j].node == c.n && (p.items.at[j].kind == I_BOX || p.items.at[j].kind == I_BORDER || p.items.at[j].kind == I_SPOT)) skip = j - c.from + 1;
            stretch(c.from, c.to, c.n, tall);
            if (spare > 0 && (k.vertical == V_MIDDLE || k.vertical == V_BOTTOM)) move(c.from + skip, c.to, 0, k.vertical == V_BOTTOM ? spare : spare / 2);
        }
        sp->y = rows ? y : sp->y;
        kfree(frames);
        kfree(memory);
        cells.release(); until.release(); rowNodes.release();
    }
};

// ::before and ::after are part of the tree while it is laid out, and only then:
// scripts must not come across them.
static void extras(Page& p, bool in) {
    for (int i = 0; i < p.hosts.n; i++) {
        Elem *n = p.hosts.at[i], *a = n->extra[0], *z = n->extra[1];
        if (in) {
            bool here = false;
            for (const Elem* k = n; k && !here; k = k->parent) here = k == p.html;
            if (!here || !n->style || n->style->display == D_NONE) continue;
            if (a && a->style) { a->sized = a->boxed = false; a->prev = nullptr; a->next = n->first; if (n->first) n->first->prev = a; else n->last = a; n->first = a; }
            if (z && z->style) { z->sized = z->boxed = false; z->next = nullptr; z->prev = n->last; if (n->last) n->last->next = z; else n->first = z; n->last = z; }
        } else {
            if (a && n->first == a) { n->first = a->next; if (a->next) a->next->prev = nullptr; else n->last = nullptr; a->next = nullptr; }
            if (z && n->last == z) { n->last = z->prev; if (z->prev) z->prev->next = nullptr; else n->first = nullptr; z->prev = nullptr; }
        }
    }
}
// Shadow trees take the place of what their elements contain, slots show some of
// that. Elements are linked that way for as long as the layout runs.
struct Linked { Elem *n, *parent, *prev, *next, *first, *last; };
static void asShown(Page& p, List<Linked>& kept) {
    auto keep = [&](Elem* n) { Linked* k = kept.add(); if (k) *k = {n, n->parent, n->prev, n->next, n->first, n->last}; return k != nullptr; };
    for (int i = 0; i < p.shadows.n; i++) {
        Elem* h = p.shadows.at[i];
        const Elem* top = h;
        while (const Elem* k = outer(top)) top = k;
        if (top != p.html || !h->style || h->style->display == D_NONE) continue;
        for (Elem* s = h->first; s; s = s->next) if (s->slot && !keep(s)) return; // all first: a list is walked while it changes
        for (Elem* k = h->first, *next; k; k = next) {
            next = k->next;
            Elem* s = k->slot;
            if (!s) continue;
            if (s->given == k) { if (!keep(s)) return; s->first = s->last = nullptr; }
            k->parent = s; k->prev = s->last; k->next = nullptr;
            if (s->last) s->last->next = k; else s->first = k;
            s->last = k;
        }
        if (!keep(h)) return;
        for (Elem* k = h->shadow->first; k; k = k->next) { if (!keep(k)) return; k->parent = h; }
        h->first = h->shadow->first; h->last = h->shadow->last;
    }
}
static void asBefore(List<Linked>& kept) {
    while (kept.n) { const Linked& k = kept.at[--kept.n]; k.n->parent = k.parent; k.n->prev = k.prev; k.n->next = k.next; k.n->first = k.first; k.n->last = k.last; }
    kept.release();
}
void layoutPage(Page& p, int width) {
    p.items.n = 0;
    p.clips.n = 0;
    p.width = width;
    p.height = p.wide = 0;
    if (!p.html || !p.html->style) return;
    List<Linked> kept;
    asShown(p, kept);
    for (Elem* n = p.html; n; n = nextNode(n, p.html)) { n->sized = n->boxed = false; if (!n->style) { asBefore(kept); return; } }
    extras(p, true);
    int place = 0;
    for (Elem* n = p.html; n; n = nextNode(n, p.html)) n->place = ++place;
    // Cutting off at the root concerns the window, which scrolls anyway.
    Style& root = *p.html->style;
    if (!root.clip && !root.scroll && p.body && p.body->style) p.body->style->clip = p.body->style->scroll = false;
    root.clip = root.scroll = false;
    Layout* l = static_cast<Layout*>(kmallocAny(sizeof(Layout)));
    if (!l) { extras(p, false); asBefore(kept); return; }
    Layout fresh(p);
    memcpy(static_cast<void*>(l), static_cast<const void*>(&fresh), sizeof(Layout));
    Space s;
    s.y = s.plus = s.minus = 0; s.open = nullptr; s.floatCount = 0;
    l->sp = &s;
    l->within = p.tall > 0 ? p.tall : -1;
    if (Context* c = l->contexts.add()) c->own = true;
    if (l->contexts.n) { l->block(p.html, 0, width); l->rank(); }
    l->contexts.release();
    l->atoms.release();
    l->waiting.release();
    kfree(l);
    for (int i = p.wraps.n; i-- > 0;) { // the tree as it was
        Elem *w = p.wraps.at[i], *c = w->first, *n = w->parent;
        for (Elem* k = c; k; k = k->next) { k->parent = n; k->style = n->style; }
        if (!c) continue;
        c->prev = w->prev; w->last->next = w->next;
        if (w->prev) w->prev->next = c; else n->first = c;
        if (w->next) w->next->prev = w->last; else n->last = w->last;
    }
    p.wraps.n = 0;
    extras(p, false);
    asBefore(kept);
    for (int i = 0; i < p.items.n; i++) {
        const Item& k = p.items.at[i];
        if (k.kind == I_SPOT) { k.node->left = k.x; k.node->top = k.y; k.node->boxW = k.w; k.node->boxH = k.h; k.node->boxed = true; continue; }
        if (k.kind == I_NONE || k.w <= 0) continue;
        int bottom = k.y + k.h, right = k.x + k.w;
        if (k.clip >= 0) { const Clip& c = p.clips.at[k.clip]; if (c.x1 <= c.x0 || c.y1 <= c.y0 || c.y1 <= k.y || c.x1 <= k.x) continue; bottom = least(bottom, c.y1); right = least(right, c.x1); }
        if (bottom < 2000000) p.height = most(p.height, bottom);
        if (k.kind != I_BOX && k.kind != I_BACK && k.kind != I_CUT && right < width * 4) p.wide = most(p.wide, right);
    }
    const Style &h = *p.html->style, &b = p.body && p.body->style ? *p.body->style : h; // scripts may take the body away
    uint32_t back = h.background >> 24 ? h.background : b.background;
    p.bare = !(back >> 24);
    p.background = back >> 24 ? back | 0xFF000000 : 0xFFFFFFFF;
}

bool boxOf(Page& p, Elem* n) {
    if (n->boxed) return true;
    int x0 = 1 << 30, y0 = 1 << 30, x1 = -(1 << 30), y1 = -(1 << 30);
    for (int i = 0; i < p.items.n; i++) { // an inline element: around all that belongs to it
        const Item& k = p.items.at[i];
        const Elem* e = k.node;
        while (e && e != n && !e->boxed) e = shownParent(e);
        if (e != n || k.kind == I_NONE) continue;
        x0 = least(x0, k.x); y0 = least(y0, k.y); x1 = most(x1, k.x + k.w); y1 = most(y1, k.y + k.h);
    }
    if (x1 < x0) return false;
    n->left = x0; n->top = y0; n->boxW = x1 - x0; n->boxH = y1 - y0;
    return n->boxed = true;
}
Elem* itemAt(const Page& p, int x, int y) {
    Elem* found = nullptr;
    for (int i = 0; i < p.order.n; i++) {
        const Item& k = p.items.at[p.order.at[i]];
        if (k.kind == I_NONE || !k.node || (k.kind == I_SPOT && k.edge[0]) || (k.node->style && k.node->style->through) || x < k.x || y < k.y || x >= k.x + k.w || y >= k.y + k.h) continue;
        if (k.clip >= 0) { const Clip& c = p.clips.at[k.clip]; if (x < c.x0 || y < c.y0 || x >= c.x1 || y >= c.y1) continue; }
        found = k.node;
    }
    while (found && found->parent && (found->parent->extra[0] == found || found->parent->extra[1] == found)) found = found->parent;
    return found;
}
