// From a document to a page that is laid out. Part of browser.cpp, which includes it.
// ---------------------------------------------------------------------------
// From a document to a laid out page
// ---------------------------------------------------------------------------
static bool isBlank(char c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r' || c == '\f'; }
struct Shown { Elem* n; Res* r; bool told; }; // told: scripts know that it is there
struct Behind { Fit* f; Res* r; };
struct Known { const char *url, *base; Res* r; };
struct Drawn { Elem* n; uint32_t stamp; Picture32* pic; };
struct Built { Page page; List<Shown> pictures, sheets; List<Behind> backs; List<Known> known; List<Drawn> drawings; bool styled = false, waiting = false; int css = -1, width = 0, zoom = 0; }; // what the styles were made for

static void addSheet(Doc* d, Page& p, Res* r, int depth, bool* waiting) {
    if (!r || depth > 5) return;
    if (r->state == R_WAIT || r->state == R_BUSY) { *waiting = true; return; }
    if (r->state != R_DONE) return;
    const char *at = r->text.text(), *end = at + r->text.len;
    while (const char* i = cssImport(at, end, p.look)) addSheet(d, p, resource(d, r->url, i, true), depth + 1, waiting);
    p.sheetBase = r->url;
    cssAdd(p, r->text.text(), r->text.len, false, 0);
    p.sheetBase = nullptr;
}
static bool isOn(const Page& p, const Elem* n) { const char* m = attrOf(n, "media"); return !m || mediaMatches(p, m, strlen(m)); }
static const char* baseOf(const Doc* d, const Page& p) { return p.base && startsWith(p.base, "http") ? p.base : d->url; }
// Collect the styles. *waiting: some are still on their way.
static void style(Doc* d, Built& b, int width, int zoom, bool* waiting) {
    Page& p = b.page;
    p.width = width;
    p.zoom = zoom;
    lookFresh(p);
    *waiting = false;
    b.sheets.n = 0;
    auto sheetsIn = [&](Elem* top) {
    for (Elem* n = top; n; n = nextNode(n, top)) {
        if (n->tag == T_STYLE && n->first && isOn(p, n)) {
            Buffer text;
            nodeText(n, text);
            const char *all = p.look.copy(text.text(), text.len), *at = all, *end = at + text.len;
            while (const char* i = all ? cssImport(at, end, p.look) : nullptr) addSheet(d, p, d->internal ? nullptr : resource(d, baseOf(d, p), i, true), 1, waiting);
            if (all) cssAdd(p, all, text.len);
            text.release();
        } else if (n->tag == T_LINK && !d->internal) {
            const char *rel = attrOf(n, "rel"), *href = attrOf(n, "href");
            if (rel && href && findText(rel, "stylesheet") && !findText(rel, "alternate") && !attrOf(n, "disabled")) { // one for another medium comes as well: scripts wait for it and then turn it on
                Res* r = resource(d, baseOf(d, p), href, true);
                if (isOn(p, n)) addSheet(d, p, r, 0, waiting);
                if (!p.scripts || n->loads > 1) continue;
                n->loads = 1;
                if (!r || r->state >= R_DONE) if (Shown* s = b.sheets.add()) *s = {n, r, false}; // scripts hear of it once it counts
            }
        }
    }
    };
    sheetsIn(p.html);
    for (int i = 0; i < p.shadows.n; i++) { // each with styles of its own
        const Elem* top = p.shadows.at[i];
        while (const Elem* k = outer(top)) top = k;
        if (top != p.html) continue;
        p.scope = p.shadows.at[i]->shadow;
        sheetsIn(p.shadows.at[i]->shadow);
        p.scope = nullptr;
    }
    if (!d->internal && d->owner && !blockerOff(*d->owner, d)) cssAdd(p, ADVERT_SHEET, strlen(ADVERT_SHEET));
    clearInterruptRequest();
    cssApply(p);
    b.styled = true;
}
// The best of "a.jpg 400w, b.jpg 800w" or "a.jpg, b.jpg 2x" for a width in pixels.
static bool fromSet(const char* set, int wanted, char* out, uint32_t cap) {
    int best = -1;
    for (const char* p = set; *p;) {
        while (isBlank(*p) || *p == ',') p++;
        size_t n = 0;
        while (p[n] && !isBlank(p[n])) n++;
        size_t url = n;
        while (url && p[url - 1] == ',') url--;
        const char *q = p + n, *name = p;
        bool ended = url != n;
        while (!ended && isBlank(*q)) q++;
        int size = 0;
        while (!ended && *q >= '0' && *q <= '9' && size < 100000) size = size * 10 + *q++ - '0';
        if (!ended && *q == 'x') size *= wanted; else if (!ended && *q != 'w') size = wanted;
        if (ended) size = wanted;
        while (!ended && *q && *q != ',') q++;
        if (url && url < cap && (best < 0 || (best < wanted ? size > best : size >= wanted && size < best))) { memcpy(out, name, url); out[url] = '\0'; best = size; }
        p = q;
    }
    return best >= 0;
}
static const char* sourceOf(const Page& p, const Elem* n, char* room, uint32_t cap) { // room: for what comes from a set
    if (n->tag == T_VIDEO) return attrOf(n, "poster");
    const char *src = attrOf(n, "src"), *set = attrOf(n, "srcset"), *later = attrOf(n, "data-src"), *w = attrOf(n, "width");
    if (later && !p.scripts && (!src || startsWith(src, "data:"))) return later; // for pages that load pictures by script
    uint32_t wide = 0;
    if (set && *set && fromSet(set, w && parseNumber(w, &wide, 4000) ? static_cast<int>(wide) * p.zoom / 100 : p.width < 900 ? p.width : 900, room, cap)) return room;
    return src;
}
static void showPicture(Doc* d, Built& b, Elem* n) {
    char* room = static_cast<char*>(kmallocAny(URL_MAX_LEN));
    const char* src = room ? sourceOf(b.page, n, room, URL_MAX_LEN) : nullptr;
    Res* r = src && *src ? resource(d, baseOf(d, b.page), src, false) : nullptr;
    n->wanted = true;
    kfree(room);
    if (r || b.page.scripts) if (Shown* s = b.pictures.add()) *s = {n, r, false};
}
static void findPictures(Doc* d, Built& b, int upTo) { // upTo: pictures below that may wait
    Page& p = b.page;
    for (Elem* n = p.html; n; n = nextDeep(n, p.html)) {
        if ((n->tag != T_IMG && n->tag != T_VIDEO) || n->wanted || !n->style || n->style->display == D_NONE) continue;
        if (n->tag == T_VIDEO) { if (attrOf(n, "poster")) showPicture(d, b, n); continue; }
        if (!attrOf(n, "src") && !attrOf(n, "srcset") && !attrOf(n, "data-src")) continue;
        const char* when = attrOf(n, "loading");
        if (when && sameNoCase(when, "lazy") && (upTo < 0 || !boxOf(p, n) || n->top > upTo)) continue;
        const char *w = attrOf(n, "width"), *h = attrOf(n, "height");
        if (w && h && strcmp(w, "1") == 0 && strcmp(h, "1") == 0) { d->blocked++; n->style->display = D_NONE; n->wanted = true; continue; } // a counting pixel
        if (p.scripts && !n->loads) n->loads = 1;
        showPicture(d, b, n);
    }
}
static void findBacks(Doc* d, Built& b) { // pictures that the styles ask for; anew after every styling
    b.backs.n = 0;
    b.known.n = 0;
    const char* own = baseOf(d, b.page);
    for (Elem* n = b.page.html; n; n = nextDeep(n, b.page.html)) {
        if (!n->tag || !n->style || n->style->display == D_NONE) continue;
        Fit* const both[2] = {n->style->back, n->style->cut};
        for (Fit* f : both) {
            if (!f || !f->url || *f->url == '#') continue;
            const char* base = f->base ? f->base : own;
            Res* r = nullptr;
            bool seen = false;
            for (int i = 0; i < b.known.n && !seen; i++) if (b.known.at[i].base == base && strcmp(b.known.at[i].url, f->url) == 0) { r = b.known.at[i].r; seen = true; }
            if (!seen) { r = resource(d, base, f->url, false); if (Known* k = b.known.add()) *k = {f->url, base, r}; }
            if (r) if (Behind* k = b.backs.add()) *k = {f, r};
        }
    }
}
static void setPictures(Built& b) {
    for (int i = 0; i < b.pictures.n; i++) { const Shown& s = b.pictures.at[i]; if (s.r) { s.n->image = s.r->pic; if (s.r->blocked && s.n->tag == T_IMG && s.n->style) s.n->style->display = D_NONE; } } // no empty frame for what was not fetched
    for (int i = 0; i < b.backs.n; i++) b.backs.at[i].f->pic = b.backs.at[i].r->pic;
}
static Picture32* sized(Res* r, int w, int h) { // the picture in this size
    if (!r->pic || w <= 0 || h <= 0 || w > 4000 || h > 8000 || (r->pic->w == w && r->pic->h == h)) return r->pic;
    int free = -1;
    for (int i = 0; i < SIZES; i++) {
        Sized& s = r->sizes[i];
        if (s.pic && s.pic->w == w && s.pic->h == h) { s.used = true; return s.pic; }
        if (!s.used) free = i;
    }
    if (free < 0) return r->pic; // drawn from the original
    freeImage(r->sizes[free].pic);
    r->sizes[free] = {scaleImage(r->pic, w, h), true};
    return r->sizes[free].pic ? r->sizes[free].pic : r->pic;
}
static void scalePictures(Doc* d, Built& b) { // to the sizes they are shown in, once
    Page& p = b.page;
    for (Res* r = d->res; r; r = r->next) for (Sized& s : r->sizes) s.used = false;
    for (int i = 0; i < p.items.n; i++) {
        const Item& k = p.items.at[i];
        if (k.kind == I_IMAGE && k.node->tag == T_IMG && k.node->image) {
            for (int j = 0; j < b.pictures.n; j++) if (b.pictures.at[j].n == k.node && b.pictures.at[j].r) { k.node->image = sized(b.pictures.at[j].r, k.w, k.h); break; }
        } else if ((k.kind == I_BACK || k.kind == I_CUT) && k.node->style) {
            Fit* f = k.kind == I_CUT ? k.node->style->cut : k.node->style->back;
            if (!f || !f->pic) continue;
            int w, h;
            fitSize(*f, k.w, k.h, &w, &h);
            for (int j = 0; j < b.backs.n; j++) if (b.backs.at[j].f == f) { f->pic = sized(b.backs.at[j].r, w, h); break; }
        }
    }
    for (Res* r = d->res; r; r = r->next) for (Sized& s : r->sizes) if (!s.used) freeImage(s.pic);
}
static void drawSvgs(Built& b, int from, int to) { // the drawings of the page between these heights
    Page& p = b.page;
    for (int i = 0; i < p.items.n; i++) {
        const Item& k = p.items.at[i];
        if (k.kind != I_IMAGE || k.node->tag != T_SVG || k.w <= 0 || k.h <= 0 || k.y > to || k.y + k.h < from) continue;
        Drawn* at = nullptr;
        for (int j = 0; j < b.drawings.n && !at; j++) if (b.drawings.at[j].n == k.node) at = &b.drawings.at[j];
        uint32_t stamp = svgStamp(k.node) ^ static_cast<uint32_t>(k.w * 40503 + k.h);
        if (at && at->stamp == stamp) { k.node->image = at->pic; continue; }
        if (!at) { if (b.drawings.n > 4000) return; at = b.drawings.add(); if (!at) return; at->n = k.node; }
        freeImage(at->pic);
        at->stamp = stamp;
        k.node->image = at->pic = svgDraw(p, k.node, k.w < 4000 ? k.w : 4000, k.h < 4000 ? k.h : 4000);
    }
}
static void drop(Built*& b) {
    if (!b) return;
    for (int i = 0; i < b->drawings.n; i++) freeImage(b->drawings.at[i].pic);
    b->drawings.release();
    b->backs.release();
    b->known.release();
    b->pictures.release();
    b->sheets.release();
    b->page.release();
    memset(static_cast<void*>(b), 0, sizeof(*b));
    kfree(b);
    b = nullptr;
}
static Built* build(const char* html, size_t n, bool scripts = false) {
    Built* b = static_cast<Built*>(kmallocAny(sizeof(Built)));
    if (!b) return nullptr;
    Built fresh;
    memcpy(static_cast<void*>(b), static_cast<const void*>(&fresh), sizeof(Built));
    b->page.scripts = scripts;
    if (scripts) b->page.arena.limit = 192u << 20;
    htmlParse(b->page, html, n);
    return b;
}
