// Developer tools of the browser (part of browser.cpp).
//
// They lie over the page and belong to the window, not to the page: its size stays the same,
// it gets no event of the mouse or the keys that go to them, and nothing is added to its
// scripts or its tree. What scripts write to the console is made into text and kept whether
// or not anybody looks, so a page cannot find out by timing or by getters that run either.
enum ToolTab : uint8_t { TT_CONSOLE, TT_TREE, TT_NET, TT_STORE, TT_SOURCE, TT_COUNT };
enum ToolPart : int { TP_NONE = -1, TP_CLOSE = 100, TP_SIDE, TP_PICK, TP_CLEAR, TP_EDGE };
static const char* const TOOL_NAMES[TT_COUNT] = {"Console", "Elements", "Network", "Storage", "Source"};
static const char* const WANTS[] = {"page", "style", "picture", "script", "data", "film"};
static const char* const LOOKS[] = {"display", "position", "width", "height", "margin", "padding", "border", "color", "background-color", "font-size", "font-weight", "line-height", "z-index", "opacity", "overflow", "transform", "flex-direction", "justify-content", "align-items", "gap", "grid-template-columns", "pointer-events", "visibility"};
struct Tools {
    bool open, top, keys, pick;             // top: at the upper edge; keys: they get the keys; pick: the next click chooses an element
    ToolTab tab;
    int tall, drag, hot;                    // hot: the part or row under the mouse
    int scroll[TT_COUNT];
    bool follow;                            // the console shows its newest line
    Field line;
    char* past[32]; int pastN, pastAt;
    int on;                                 // the number of the page they look at; 0: the outermost
    Built* of;                              // whose elements these are:
    Elem* chosen;
    List<Elem*> open_;
    uint32_t net;                           // the chosen request
    Rect at;
};
static int most(int a, int b) { return a > b ? a : b; }

// ---- The page they look at ----
static Ui* uiById(Ui& u, int id) { if (u.id == id) return &u; for (Frame* f = u.frames; f; f = f->next) if (!f->worker) if (Ui* k = uiById(*f->ui, id)) return k; return nullptr; }
static void toggle(Tools& t, Elem* e) { for (int i = 0; i < t.open_.n; i++) if (t.open_.at[i] == e) { t.open_.at[i] = t.open_.at[--t.open_.n]; return; } if (Elem** p = t.open_.add()) *p = e; }
static Ui& toolUi(Ui& r) {
    Tools& t = *r.tools;
    Ui* u = t.on ? uiById(r, t.on) : nullptr;
    if (!u) { t.on = 0; u = &r; }
    if (t.of != u->built) { t.of = u->built; t.chosen = nullptr; t.open_.n = 0; if (u->built) { if (u->built->page.html) toggle(t, u->built->page.html); if (u->built->page.body) toggle(t, u->built->page.body); } }
    return *u;
}
static bool toolIn(const Ui& r, int x, int y) { return r.tools && r.tools->open && in(r.tools->at, x, y); }
static bool isOpen(const Tools& t, const Elem* e) { for (int i = 0; i < t.open_.n; i++) if (t.open_.at[i] == e) return true; return false; }
static Elem* firstIn(Elem* e) { return e->content ? e->content : e->shadow ? e->shadow : e->first; }
static bool blankText(const Elem* e) { if (e->tag != T_NONE) return false; for (uint32_t i = 0; i < e->len; i++) if (!isBlank(e->text[i])) return false; return true; }
static Elem* afterIn(Elem* e) { return e->tag == T_FRAGMENT && e->parent && e->parent->shadow == e ? e->parent->first : e->next; }
static bool stillThere(const Ui& u, const Elem* e) { while (e->parent) e = e->parent; const Elem* r = u.built->page.html; while (r && r->parent) r = r->parent; return e == r; }
struct TreeRow { Elem* e; int depth; bool end; };
static void treeRows(const Tools& t, Elem* e, int depth, List<TreeRow>& out) {
    for (; e && out.n < 20000; e = afterIn(e)) {
        if (e->made || blankText(e)) continue;
        if (TreeRow* r = out.add()) *r = {e, depth, false};
        if (e->tag == T_NONE || depth > 100 || !isOpen(t, e) || !firstIn(e)) continue;
        treeRows(t, firstIn(e), depth + 1, out);
        if (TreeRow* r = out.add()) *r = {e, depth, true};
    }
}
static void oneLine(Buffer& b, const char* t, size_t n, size_t most) { // blanks folded, cut at a letter
    bool space = false;
    size_t i = 0;
    for (; i < n && i < most; i++) { char c = t[i]; if (isBlank(c)) { if (!space) b.append(" ", 1); space = true; } else { b.append(&c, 1); space = false; } }
    while (i < n && i >= most && (t[i] & 0xC0) == 0x80) b.append(t + i++, 1);
    if (i < n) b.append("...");
}
static void showTree(Ui& r, Elem* e) { // open all that is around it, and bring it into sight
    Tools& t = *r.tools;
    for (Elem* k = e->parent; k; k = k->parent) if (!isOpen(t, k)) toggle(t, k);
    List<TreeRow> rows;
    treeRows(t, t.of->page.html, 0, rows);
    for (int i = 0; i < rows.n; i++) if (rows.at[i].e == e && !rows.at[i].end) { t.scroll[TT_TREE] = i > 4 ? i - 4 : 0; break; }
    rows.release();
}
static void choose(Ui& r, Ui& u, Elem* e) {
    Tools& t = *r.tools;
    t.on = &u == &r ? 0 : u.id;
    toolUi(r);
    while (e && e->made) e = e->parent;
    t.chosen = e;
    t.tab = TT_TREE;
    if (e) showTree(r, e);
}

// ---- What is typed ----
static void toolRun(Ui& r) {
    Tools& t = *r.tools;
    if (!t.line.len) return;
    sayTo(r.b, '>', t.line.text);
    if (char* c = copyOf(t.line.text)) { if (t.pastN == 32) { forgetText(t.past[0]); memmove(t.past, t.past + 1, 31 * sizeof(char*)); t.pastN--; } t.past[t.pastN++] = c; }
    t.pastAt = t.pastN;
    Ui& u = toolUi(r);
    if (!strcmp(t.line.text, "clear()")) saidDrop(r.b);
    else if (!u.dom || domDead(*u.dom) || u.shown != now(u)) sayTo(r.b, 'e', "No scripts run in this page");
    else {
        Buffer out;
        bool good = domTry(*u.dom, t.line.text, t.chosen && stillThere(u, t.chosen) ? t.chosen : nullptr, out);
        sayTo(r.b, good ? '<' : 'e', out.text());
        wipe(out);
    }
    setField(t.line, "");
    t.follow = true;
}
static void toolToggle(Ui& r) {
    if (!r.tools) {
        r.tools = static_cast<Tools*>(kmallocAny(sizeof(Tools)));
        if (!r.tools) { tell(r, "Not enough memory"); return; }
        memset(static_cast<void*>(r.tools), 0, sizeof(Tools));
        r.tools->drag = -1; r.tools->hot = TP_NONE; r.tools->follow = true;
    }
    Tools& t = *r.tools;
    t.open = !t.open;
    t.keys = t.open; t.pick = false; t.drag = -1;
    if (t.open) r.inAddress = r.inFind = false;
    r.dirty = true;
}
static void toolDrop(Ui& r) {
    saidDrop(r.b); netDrop(r.b);
    if (!r.tools) return;
    for (int i = 0; i < r.tools->pastN; i++) forgetText(r.tools->past[i]);
    r.tools->open_.release();
    memset(static_cast<void*>(r.tools), 0, sizeof(Tools));
    kfree(r.tools);
    r.tools = nullptr;
}

// ---- The panel ----
static int toolTall(Ui& r) { Tools& t = *r.tools; int H = r.h - r.barH, low = 120 * r.U; if (!t.tall) t.tall = H * 45 / 100; int v = t.tall > H - 40 * r.U ? H - 40 * r.U : t.tall; return v < low ? H < low ? H : low : v; }
static void placeTools(Ui& r) { Tools& t = *r.tools; int h = toolTall(r); t.at = {0, t.top ? r.barH : r.h - h, r.w, h}; }
struct ToolDraw { // the same walk draws the rows and finds what the mouse is on
    Ui& r; Surface& s; Clip c; int x, y, rowH, size, skip, rows, room; // skip: rows above; room: that fit
    bool row(uint32_t back = 0) { // false: not to be seen
        int i = rows++ - skip;
        y = c.y0 + i * rowH;
        if (i < 0 || i >= room) return false;
        if (back) drawBox(s, c, c.x0, y, c.x1 - c.x0, rowH, 0, back);
        x = c.x0 + 8 * r.U;
        return true;
    }
    void put(const char* t, size_t n, uint32_t rgb, int face = F_MONO) { if (x < c.x1 && n) { drawText(s, c, x, y + (rowH + size * 72 / 100) / 2, t, n, size, face, rgb, true); x += textWidth(t, n, size, face, true); } }
    void put(const char* t, uint32_t rgb, int face = F_MONO) { put(t, strlen(t), rgb, face); }
    void goTo(int at) { x = c.x0 + at; }
    void wrapped(const char* t, uint32_t rgb, int indent, uint32_t back) { // a text over as many rows as it needs
        const int one = textWidth("M", 1, size, F_MONO, true), fits = most((c.x1 - c.x0 - 24 * r.U - indent) / (one ? one : 1), 10);
        do {
            size_t n = 0; int cells = 0;
            while (t[n] && t[n] != '\n' && cells < fits) { n++; while ((t[n] & 0xC0) == 0x80) n++; cells++; }
            if (row(back)) { x += indent; put(t, n, rgb); }
            t += n;
            if (*t == '\n') t++;
        } while (*t);
    }
};
static const uint32_t TAGS = 0x7FC8A0, NAMES = 0xD9B36C, VALUES = 0x9DB7E8;
static void drawTree(Ui& r, ToolDraw& d) {
    Tools& t = *r.tools;
    Ui& u = toolUi(r);
    if (!u.built || !u.built->page.html) return;
    List<TreeRow> rows;
    treeRows(t, u.built->page.html, 0, rows);
    for (int i = 0; i < rows.n; i++) {
        const TreeRow& w = rows.at[i];
        Elem* e = w.e;
        if (!d.row(e == t.chosen ? 0xFF000000 | ui::PICK : t.hot == i ? LIT : 0)) continue;
        d.x += w.depth * 14 * r.U;
        if (w.end) { d.x += 14 * r.U; d.put(e->tag == T_FRAGMENT ? "" : "</", TAGS); if (e->tag != T_FRAGMENT) { d.put(e->name ? e->name : "", TAGS); d.put(">", TAGS); } continue; }
        const bool more = e->tag != T_NONE && firstIn(e) && !(firstIn(e)->tag == T_NONE && !firstIn(e)->next && firstIn(e)->len < 80);
        if (more) { // a small triangle, down or to the right
            const int n = 4 * r.U, mx = d.x + 5 * r.U, my = d.y + d.rowH / 2;
            for (int k = 0; k <= n; k++) if (isOpen(t, e)) drawBox(d.s, d.c, mx - n + k, my - n / 2 + k, 2 * (n - k) + 1, 1, 0, 0xFF000000 | SOFT); else drawBox(d.s, d.c, mx - n / 2 + k, my - n + k, 1, 2 * (n - k) + 1, 0, 0xFF000000 | SOFT);
        }
        d.x = d.c.x0 + 8 * r.U + (w.depth + 1) * 14 * r.U;
        Buffer b;
        if (e->tag == T_NONE) { oneLine(b, e->text, e->len, 300); d.put(b.text(), INK); b.release(); continue; }
        if (e->tag == T_FRAGMENT) { d.put(e->parent && e->parent->content == e ? "contents of the template" : "shadow tree", SOFT); continue; }
        d.put("<", TAGS); d.put(e->name ? e->name : "?", TAGS);
        for (const Attr* a = e->attrs; a && d.x < d.c.x1; a = a->next) {
            d.put(" ", INK); d.put(a->name, NAMES);
            if (!a->value || !*a->value) continue;
            d.put("=\"", SOFT); b.clear(); oneLine(b, a->value, strlen(a->value), 120); d.put(b.text(), VALUES); d.put("\"", SOFT);
        }
        d.put(">", TAGS);
        if (!isOpen(t, e) && firstIn(e)) {
            b.clear();
            if (more) b.append("..."); else oneLine(b, firstIn(e)->text, firstIn(e)->len, 80);
            d.put(b.text(), INK); d.put("</", TAGS); d.put(e->name ? e->name : "?", TAGS); d.put(">", TAGS);
        }
        b.release();
    }
    rows.release();
}
static void drawLooks(Ui& r, Surface& s, Clip c, int rowH, int size) { // beside the tree: what the chosen element looks like
    Tools& t = *r.tools;
    Ui& u = toolUi(r);
    const int U = r.U;
    drawBox(s, c, c.x0, c.y0, U, c.y1 - c.y0, 0, 0xFF000000 | ui::EDGE);
    c.x0 += U;
    ToolDraw d = {r, s, c, 0, 0, rowH, size, 0, 0, (c.y1 - c.y0) / rowH + 1};
    char line[300];
    Elem* e = t.chosen;
    if (!e || !u.built || !stillThere(u, e) || !isElement(e->tag)) { if (d.row()) d.put("Choose an element in the tree or on the page.", SOFT, 0); return; }
    if (d.row()) { d.put(e->name ? e->name : "", TAGS); if (e->id) { d.put("#", NAMES); d.put(e->id, NAMES); } }
    if (boxOf(u.built->page, e)) {
        const int z = u.built->page.zoom > 0 ? u.built->page.zoom : 100;
        formatText(line, sizeof(line), "%d x %d at %d, %d", e->boxW * 100 / z, e->boxH * 100 / z, e->left * 100 / z, e->top * 100 / z);
        if (d.row()) d.put(line, INK);
    } else if (d.row()) d.put("It is not shown", SOFT, 0);
    if (!u.dom || domDead(*u.dom)) return;
    for (const char* name : LOOKS) {
        Buffer b;
        domLook(*u.dom, e, name, b);
        if (b.len && d.row()) { d.put(name, NAMES); d.put(": ", SOFT); d.put(b.text(), INK); }
        b.release();
    }
}
static void drawTools(Ui& r, Surface& s) {
    Tools& t = *r.tools;
    const int U = r.U, head = 30 * U, rowH = 20 * U, size = 13 * U;
    placeTools(r);
    const Rect a = t.at;
    Clip all = {a.x, a.y, a.x + a.w, a.y + a.h};
    drawBox(s, all, a.x, a.y, a.w, a.h, 0, 0xFF000000 | ui::PANEL);
    drawBox(s, all, a.x, a.y, a.w, head, 0, BAR);
    drawBox(s, all, a.x, t.top ? a.y + a.h - 2 * U : a.y, a.w, 2 * U, 0, t.hot == TP_EDGE || t.drag >= 0 ? MARK : 0xFF000000 | ui::EDGE);
    int x = a.x + 6 * U;
    t.hot = TP_NONE;
    const int mx = r.v->mouseX, my = r.v->mouseY;
    if (mx >= 0 && toolIn(r, mx, my)) { int far = t.top ? a.y + a.h - 1 - my : my - a.y; if (far < 5 * U) t.hot = TP_EDGE; }
    auto button = [&](const char* name, int part, bool on) {
        const int w = width(name, 14 * U) + 20 * U;
        const Rect b = {x, a.y + 2 * U, w, head - 2 * U};
        const bool hot = in(b, mx, my) && t.hot != TP_EDGE;
        if (hot) { t.hot = part; drawBox(s, all, b.x, b.y + 2 * U, b.w, b.h - 4 * U, 4 * U, LIT); }
        word(s, all, x + 10 * U, b.y, b.h, name, 14 * U, on ? ui::STRONG : SOFT);
        if (on) drawBox(s, all, x + 8 * U, a.y + head - 2 * U, w - 16 * U, 2 * U, 0, MARK);
        x += w;
    };
    button("Pick", TP_PICK, t.pick);
    for (int i = 0; i < TT_COUNT; i++) button(TOOL_NAMES[i], i, t.tab == i);
    x = most(x, a.x + a.w - width("Clear", 14 * U) - width(t.top ? "To the bottom" : "To the top", 14 * U) - width("Close", 14 * U) - 66 * U);
    button("Clear", TP_CLEAR, false); button(t.top ? "To the bottom" : "To the top", TP_SIDE, false); button("Close", TP_CLOSE, false);

    const int foot = t.tab == TT_CONSOLE ? 28 * U : 0;
    Clip c = {a.x, a.y + head, a.x + a.w, a.y + a.h - foot - (t.top ? 2 * U : 0)};
    const int side = t.tab == TT_TREE && a.w > 620 * U ? 300 * U : 0;
    c.x1 -= side;
    ToolDraw d = {r, s, c, 0, 0, rowH, size, t.scroll[t.tab], 0, (c.y1 - c.y0) / rowH};
    if (d.room < 1) return;
    if (t.hot == TP_NONE && mx >= c.x0 && mx < c.x1 && my >= c.y0 && my < c.y1) t.hot = 1000 + (my - c.y0) / rowH + t.scroll[t.tab];
    const int over = t.hot >= 1000 ? t.hot - 1000 : -1;
    char line[400];
    Browser& b = r.b;
    if (t.tab == TT_CONSOLE) {
        auto walk = [&] {
            d.rows = 0; d.skip = t.scroll[TT_CONSOLE];
            for (int i = 0; i < b.said.n; i++) {
                const Said& q = b.said.at[i];
                const uint32_t ink = q.kind == 'e' || q.kind == 's' ? 0xF0908C : q.kind == 'w' ? 0xE5C07B : q.kind == '>' ? VALUES : q.kind == '<' ? TAGS : q.kind == 'd' || q.kind == '-' ? SOFT : INK;
                const int from = d.rows;
                d.wrapped(q.text, ink, 14 * U, 0);
                if (from >= d.skip && from - d.skip < d.room && (q.kind == '>' || q.kind == '<')) { d.y = c.y0 + (from - d.skip) * rowH; d.x = c.x0 + 6 * U; d.put(q.kind == '>' ? ">" : "<", SOFT); }
            }
        };
        walk();
        if (t.follow && t.scroll[TT_CONSOLE] != most(d.rows - d.room, 0)) { t.scroll[TT_CONSOLE] = most(d.rows - d.room, 0); drawBox(s, c, c.x0, c.y0, c.x1 - c.x0, c.y1 - c.y0, 0, 0xFF000000 | ui::PANEL); walk(); }
        const int y = c.y1;
        Clip f = {a.x, y, a.x + a.w, y + foot};
        drawBox(s, f, a.x, y, a.w, foot, 0, FIELD_);
        drawBox(s, f, a.x, y, a.w, U, 0, t.keys ? MARK : 0xFF000000 | ui::EDGE);
        word(s, f, a.x + 6 * U, y, foot, ">", size, MARK & 0xFFFFFF, F_MONO);
        const int cx = textWidth(t.line.text, t.line.cursor, size, F_MONO, true), room = a.w - 32 * U, shift = cx > room ? cx - room : 0;
        Clip g = {a.x + 20 * U, y, a.x + a.w - 8 * U, y + foot};
        if (t.line.len) drawText(s, g, g.x0 - shift, y + (foot + size * 72 / 100) / 2, t.line.text, t.line.len, size, F_MONO, ui::STRONG, true);
        else word(s, g, g.x0 + 4 * U, y, foot, "Type JavaScript here; $0 is the chosen element", size, ui::FAINT);
        if (t.keys) drawBox(s, g, g.x0 - shift + cx, y + 6 * U, U, foot - 12 * U, 0, MARK);
    } else if (t.tab == TT_TREE) {
        t.hot = over >= 0 ? over : t.hot;
        drawTree(r, d);
        if (over >= 0) t.hot = 1000 + over;
        if (side) drawLooks(r, s, {c.x1, c.y0, c.x1 + side, c.y1}, rowH, size);
    } else if (t.tab == TT_NET) {
        const NetLine* pick = nullptr;
        const uint32_t began = b.net ? b.net->began : 0;
        for (const NetLine* n = b.net; n; n = n->next) {
            if (n->id == t.net) pick = n;
            if (!d.row(n->id == t.net ? 0xFF000000 | ui::PICK : over == d.rows ? LIT : 0)) continue;
            const uint32_t ink = n->busy ? SOFT : !n->ok || n->status >= 400 ? 0xF0908C : INK;
            if (n->busy) copyText(line, sizeof(line), "..."); else if (n->status) formatText(line, sizeof(line), "%d", n->status); else copyText(line, sizeof(line), "failed");
            d.put(line, ink); d.goTo(66 * U); d.put(n->method, SOFT); d.goTo(120 * U); d.put(WANTS[n->want < 6 ? n->want : 4], SOFT);
            formatText(line, sizeof(line), n->bytes >= 1024 ? "%u KB" : "%u B", n->bytes >= 1024 ? n->bytes >> 10 : n->bytes);
            d.goTo(190 * U); if (!n->busy) d.put(line, SOFT);
            formatText(line, sizeof(line), "%u ms", n->busy ? timerMillis() - n->began : n->took);
            d.goTo(270 * U); d.put(line, SOFT);
            formatText(line, sizeof(line), "+%u", n->began - began);
            d.goTo(350 * U); d.put(line, ui::FAINT);
            d.goTo(430 * U); d.put(n->url ? n->url : "", ink);
        }
        if (!b.net && d.row()) d.put("Nothing was loaded yet.", SOFT, 0);
        if (pick) { d.row(); d.wrapped(pick->url ? pick->url : "", ui::STRONG, 0, 0); if (pick->why[0]) d.wrapped(pick->why, 0xF0908C, 0, 0); if (pick->head) d.wrapped(pick->head, SOFT, 0, 0); }
    } else if (t.tab == TT_STORE) {
        Ui& u = toolUi(r);
        Doc* p = u.shown;
        char origin[300] = "";
        if (p) originOf(p->url, origin, sizeof(origin));
        auto title = [&](const char* q) { if (d.row()) d.put(q, ui::STRONG, F_BOLD); };
        auto pair = [&](const char* k, const char* v, const char* where) { if (!d.row()) return; d.put(k, NAMES); d.put(" = ", SOFT); Buffer q; oneLine(q, v, strlen(v), 400); d.put(q.text(), INK); if (*where) { d.put("  ", INK); d.put(where, ui::FAINT); } q.release(); };
        title("Cookies");
        if (p && !p->internal) for (const Cookie* k = jarOf(b, p).first; k; k = k->next) { formatText(line, sizeof(line), "%s%s%s%s", k->domain, k->path, k->secure ? ", secure" : "", k->http ? ", not for scripts" : ""); pair(k->name, k->value, line); }
        title("Local storage"); for (const Kept* k = b.kept; k; k = k->next) if (!k->tab && !strcmp(k->origin, origin)) pair(k->key, k->value, "");
        title("Session storage"); for (const Kept* k = b.kept; k; k = k->next) if (k->tab && !strcmp(k->origin, origin)) pair(k->key, k->value, "");
        if (d.row()) d.put("All of this is only in memory and is gone when the window closes.", SOFT, 0);
    } else if (t.tab == TT_SOURCE) {
        Doc* p = toolUi(r).shown;
        const char* q = p && !p->internal && p->kept ? p->body.text() : "";
        for (int n = 1; *q; n++) {
            size_t len = 0;
            while (q[len] && q[len] != '\n') len++;
            if (d.row()) { formatText(line, sizeof(line), "%5d  ", n); d.put(line, ui::FAINT); d.put(q, len > 2000 ? 2000 : len, INK); }
            q += len + (q[len] == '\n');
        }
        if (!d.rows && d.row()) d.put("The source of this page is not kept.", SOFT, 0);
    }
    const int last = most(d.rows - d.room, 0);
    if (t.scroll[t.tab] > last) { t.scroll[t.tab] = last; r.dirty = true; }
    if (last) { const int H = d.room * rowH, h = most(H * d.room / d.rows, 20 * U); drawBox(s, c, c.x1 - 6 * U, c.y0 + static_cast<int>(static_cast<int64_t>(H - h) * t.scroll[t.tab] / last), 4 * U, h, 2 * U, 0xFF6A7072); }
}
static void drawChosen(Ui& r, Surface& s) { // over the page: where the element is
    Tools& t = *r.tools;
    Ui& u = toolUi(r);
    Elem* e = t.chosen;
    if (t.tab != TT_TREE && !t.pick) return;
    Ui* at = &u;
    if (t.pick) { at = &r; e = nullptr; int x = r.v->mouseX, y = r.v->mouseY; if (x >= 0 && !toolIn(r, x, y)) { while ((e = elementOf(elementAt(*at, x, y))) && e->framed) { Frame* f = frameOf(*at, e); if (!f || !f->ui->built) break; x -= f->ui->spot.x; y -= f->ui->spot.y; at = f->ui; } } }
    if (!e || !at->built || at->shown != now(*at) || !stillThere(*at, e) || !isElement(e->tag) || !boxOf(at->built->page, e)) return;
    const Rect w = placeOf(*at);
    const int x = w.x + e->left - at->shown->scrollX, y = w.y + at->barH + e->top - at->shown->scroll;
    Clip c = {0, r.barH, pageW(r), r.h};
    drawBox(s, c, x, y, e->boxW, e->boxH, 0, 0x555AA0E0);
    for (int i = 0; i < 4; i++) drawBox(s, c, i == 1 ? x + e->boxW - r.U : x, i == 3 ? y + e->boxH - r.U : y, i < 2 ? r.U : e->boxW, i < 2 ? e->boxH : r.U, 0, 0xFF5AA0E0);
}

// ---- Mouse and keys. True: it was for the tools, the page does not hear of it. ----
static bool toolPress(Ui& r, int button, int x, int y) {
    Tools* t = r.tools;
    if (!t || !t->open) return false;
    if (toolIn(r, x, y)) {
        t->keys = true;
        r.inAddress = r.inFind = false;
        if (t->hot == TP_EDGE) { t->drag = y; return true; }
        switch (t->hot) {
            case TP_CLOSE: toolToggle(r); return true;
            case TP_SIDE: t->top = !t->top; return true;
            case TP_PICK: t->pick = !t->pick; return true;
            case TP_CLEAR: if (t->tab == TT_NET) netDrop(r.b); else saidDrop(r.b); return true;
            default: break;
        }
        if (t->hot >= 0 && t->hot < TT_COUNT) { t->tab = static_cast<ToolTab>(t->hot); return true; }
        const int row = t->hot - 1000;
        if (row < 0 || button) return true;
        if (t->tab == TT_NET) { int i = 0; for (NetLine* n = r.b.net; n; n = n->next) if (i++ == row) t->net = t->net == n->id ? 0 : n->id; }
        if (t->tab == TT_TREE) {
            Ui& u = toolUi(r);
            if (!u.built || !u.built->page.html) return true;
            List<TreeRow> rows;
            treeRows(*t, u.built->page.html, 0, rows);
            if (row < rows.n) { Elem* e = rows.at[row].e; const int mark = (8 + 14 * (rows.at[row].depth + 1)) * r.U; if (e == t->chosen || x < t->at.x + mark) toggle(*t, e); if (x >= t->at.x + mark) t->chosen = e; }
            rows.release();
        }
        return true;
    }
    if (y < r.barH) { t->keys = false; return false; }
    if (!t->pick) { t->keys = false; return false; }
    t->pick = false;
    Ui* at = &r;
    Elem* e;
    while ((e = elementOf(elementAt(*at, x, y))) && e->framed) { Frame* f = frameOf(*at, e); if (!f || !f->ui->built) break; x -= f->ui->spot.x; y -= f->ui->spot.y; at = f->ui; }
    if (e) choose(r, *at, e);
    r.toolHeld = true; // letting go is not for the page either
    return true;
}
static bool toolRelease(Ui& r, int x, int y) {
    Tools* t = r.tools;
    if (!t) return false;
    if (t->drag >= 0) { t->drag = -1; return true; }
    if (r.toolHeld) { r.toolHeld = false; return true; }
    return t->open && toolIn(r, x, y) && !r.pressed && !r.pressedIn && r.dragging < 0 && !r.sliding;
}
static bool toolHover(Ui& r) {
    Tools* t = r.tools;
    if (!t || !t->open) return false;
    const int x = r.v->mouseX, y = r.v->mouseY;
    const bool was = toolIn(r, r.lastX, r.lastY);
    if (t->drag >= 0 && y >= 0) { t->tall = toolTall(r) + (t->top ? y - t->drag : t->drag - y); if (t->tall < 120 * r.U) t->tall = 120 * r.U; t->drag = y; r.dirty = true; r.lastX = x; r.lastY = y; return true; }
    if ((toolIn(r, x, y) || (t->pick && y >= r.barH)) && r.dragging < 0 && !r.sliding) { r.lastX = x; r.lastY = y; r.hint[0] = '\0'; r.dirty = true; return true; }
    if (was) r.dirty = true;
    return false;
}
static bool toolWheel(Ui& r, int x, int y, int by) {
    if (!toolIn(r, x, y)) return false;
    Tools& t = *r.tools;
    int& s = t.scroll[t.tab];
    s = most(s - by * 3, 0);
    if (t.tab == TT_CONSOLE) t.follow = by < 0; // the drawing puts it right if this is past the end
    r.dirty = true;
    return true;
}
static bool toolKey(Ui& r, char key) {
    Tools* t = r.tools;
    const uint8_t k = static_cast<uint8_t>(key);
    if (k == KEY_TOOLS) { toolToggle(r); return true; }
    if (!t || !t->open || !t->keys || r.inAddress || r.inFind) return false;
    if (k == KEY_CTRL + 12 || k == KEY_CTRL + 18 || k == KEY_CTRL + 17 || k == KEY_CTRL + 14 || k == KEY_BIGGER || k == KEY_SMALLER || k == KEY_USUAL) { if (k == KEY_CTRL + 12) t->keys = false; return false; }
    r.dirty = true;
    if (key == 27) { if (t->pick) t->pick = false; else toolToggle(r); return true; }
    const int page = most(t->at.h / (20 * r.U) - 3, 1);
    int& s = t->scroll[t->tab];
    if (k == KEY_PGUP) { s = most(s - page, 0); t->follow = false; return true; }
    if (k == KEY_PGDN) { s += page; return true; }
    if (t->tab == TT_CONSOLE) {
        if (key == '\n') toolRun(r);
        else if (k == KEY_UP) { if (t->pastAt > 0) setField(t->line, t->past[--t->pastAt]); }
        else if (k == KEY_DOWN) { if (t->pastAt < t->pastN) setField(t->line, ++t->pastAt < t->pastN ? t->past[t->pastAt] : ""); }
        else editKey(t->line, key, false);
        return true;
    }
    if (k == KEY_UP) s = most(s - 1, 0); else if (k == KEY_DOWN) s++;
    return true;
}
