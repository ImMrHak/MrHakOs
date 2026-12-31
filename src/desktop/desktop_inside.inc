// Tabs, folders and pictures: the inside of windows. Part of desktop.cpp, which includes it.
// ---------------------------------------------------------------------------
// What is in a window
// ---------------------------------------------------------------------------
static int homeOf(const Console* c) { return c->web ? WEB : TERM; }
static bool tabIn(const Console& c, int win) { return c.open && homeOf(&c) == win; }
static int tabCount(int win) { int n = 0; for (Console& c : g_consoles) if (tabIn(c, win)) n++; return n; }
static bool tabRoom() { for (Console& c : g_consoles) if (!c.open && !c.ended) return true; return false; }
static Rect winButton(const Win& w, int k) { int s = g_titleH - 13 * U; return {w.r.x + w.r.w - (3 - k) * (s + 5 * U) - 5 * U, w.r.y + 7 * U, s, s}; } // small, large, close
static Rect tabRect(int win, int at) { // at == number of tabs: the + button
    const Rect& r = g_wins[win].r;
    int n = tabCount(win), pad = 8 * U, most = F * 13, space = winButton(g_wins[win], 0).x - r.x - pad - g_titleH - 8 * U, w = n && space / n < most ? space / n : most;
    return at < n ? Rect{r.x + pad + at * w, r.y + 5 * U, w - 3 * U, g_titleH - 5 * U} : Rect{r.x + pad + n * w + 4 * U, r.y + 7 * U, g_titleH - 12 * U, g_titleH - 12 * U};
}
static Rect within(const Win& w) { return g_full && &w == &g_wins[g_fullAt] ? Rect{0, 0, W, H} : Rect{w.r.x + U, w.r.y + g_titleH, w.r.w - 2 * U, w.r.h - g_titleH - U}; } // below the title
static void drawButtons(int at) {
    const Win& w = g_wins[at];
    for (int k = 0; k < 3; k++) {
        Rect b = winButton(w, k);
        bool hot = partOf(at) == P_MIN + k;
        if (hot) box(b, b.h / 2, k == 2 ? RED : HOT);
        int cx = b.x + b.w / 2, cy = b.y + b.h / 2, s = F / 4 + U;
        uint32_t ink = hot ? k == 2 ? WHITE : STRONG : SOFT;
        if (k == 0) V->fill(cx - s, cy + s / 2, 2 * s, U, ink);
        else if (k == 1) {
            int o = w.max ? s / 2 : 0;
            for (int q = 0; q <= (o ? 1 : 0); q++) { // one frame, or two
                int x = cx - s + (q ? 0 : o), y = cy - s + (q ? o : 0), z = 2 * s - o;
                if (q) V->fill(x, y, z, z, hot ? HOT : TITLE);
                V->fill(x, y, z, U, ink); V->fill(x, y + z - U, z, U, ink); V->fill(x, y, U, z, ink); V->fill(x + z - U, y, U, z, ink);
            }
        } else cross(cx, cy, s, ink);
    }
}
static void drawTabs(int win) {
    int at = 0, part = partOf(win);
    bool front = g_front_ == win;
    for (Console& c : g_consoles) if (tabIn(c, win)) {
        Rect t = tabRect(win, at);
        bool mine = &c == g_shows[win], shut = part == P_TABSHUT + at;
        const uint32_t paper = win == WEB ? BODY : C_DARK;
        if (mine) { box(t.x, t.y, t.w, t.h, 9 * U, LINE, 3); box(t.x + U, t.y + U, t.w - 2 * U, t.h - U, 8 * U, paper, 3); } else if (part == P_TAB + at || shut) box(t.x, t.y, t.w, t.h - 3 * U, 8 * U, HOT);
        int close = t.x + t.w - F;
        if (shut) box(close - F / 2, t.y + t.h / 2 - F / 2, F + 1, F + 1, 7 * U, RED);
        if (mine && front) V->fill(t.x + 5 * U, t.y, t.w - 10 * U, 2 * U, ACCENT);
        uint32_t ink = !mine ? SOFT : win != WEB ? 0xE4E5E3 : front ? STRONG : TEXT;
        say(t.x + F * 3 / 4, baseIn(t.y, t.h), win == WEB && (!c.view || startsWith(c.title, "browser")) ? "New tab" : c.title[0] ? c.title : "Terminal", ink, close - F / 2);
        cross(close, t.y + t.h / 2, F / 5, shut ? WHITE : mine && win != WEB ? 0x9A9E9F : SOFT);
        at++;
    }
    if (tabRoom()) {
        Rect p = tabRect(win, at);
        if (part == P_PLUS) box(p, 8 * U, HOT);
        V->fill(p.x + p.w / 2 - F / 3, p.y + p.h / 2 - U / 2, F / 3 * 2 + 1, U, TEXT);
        V->fill(p.x + p.w / 2, p.y + p.h / 2 - F / 3 - U / 2, U, F / 3 * 2 + 1, TEXT);
    }
}
static int g_thumb = -1;                // what the scroll bar of the terminal shows
static Rect scrollRect() { return {g_area.x + g_area.w + 3 * U, g_area.y, 4 * U, g_area.h}; }
static int thumbNow() { return V->viewed() ? 1 + V->viewed() * 1000 / (V->kept() ? V->kept() : 1) : 0; }
static void drawScroll() {
    Rect r = scrollRect();
    g_thumb = thumbNow();
    if (!V->viewed()) return;
    int all = V->kept() + V->lines(), size = r.h * V->lines() / all;
    if (size < 24 * U) size = 24 * U;
    box(r.x, r.y + (r.h - size) - (r.h - size) * V->viewed() / V->kept(), r.w, size, 2 * U, 0x4B4F52);
}
// The page of the browser fills its window below the title.
static Rect webRect() { const Win& w = g_wins[WEB]; return {w.r.x + U, w.r.y + g_titleH, w.r.w - 2 * U, w.r.h - g_titleH - U}; }
static Rect viewRect() { return g_full && g_fullAt == WEB ? Rect{0, 0, W, H} : webRect(); }
static bool tabSeen(int win) { return !g_locked && g_wins[win].open && !g_wins[win].min && g_shows[win] && !(g_full && g_fullAt != win); }
static bool termSeen() { return tabSeen(TERM); }
static TabView* shownView() { return tabSeen(WEB) ? g_page->view : nullptr; }
static void drawView() {
    const TabView* v = shownView();
    Rect r = viewRect();
    if (!v || !v->px) { V->fill(r.x, r.y, r.w, r.h, BODY); return; } // the browser is starting
    V->blit(r.x, r.y, v->w < r.w ? v->w : r.w, v->h < r.h ? v->h : r.h, v->px, v->w);
}

// Folder windows: places on the left, a line with buttons above, one about it below.
static const struct { const char* name; const char* path; Icon icon; } PLACES[] = {{"Home", "", G_HOME}, {"Desktop", "/Desktop", G_DESK}, {"Documents", "/Documents", G_DOCS}, {"Downloads", "/Downloads", G_DOWN},
    {"Music", "/Music", G_MUSIC}, {"Pictures", "/Pictures", G_PICS}, {"Computer", nullptr, G_DRIVE}, {"Trash", nullptr, G_TRASH}}; // path: in the home folder
static const int PLACE_COUNT = 8;      // and below them the sticks
static int placeCount() { const int n = stickCount(); return PLACE_COUNT + (n > 4 ? 4 : n); }
static const char* placePath(int i) {
    static char t[96];
    if (i >= PLACE_COUNT) { const char* s = stickName(i - PLACE_COUNT); formatText(t, sizeof(t), "/media/%s", s ? s : ""); return t; }
    if (!PLACES[i].path) return PLACES[i].icon == G_TRASH ? TRASH_DIR : "/";
    formatText(t, sizeof(t), "%s%s", HOME_DIR, PLACES[i].path);
    return t;
}
static int toolH() { return F * 5 / 2; }
static int footH() { return F * 9 / 5; }
static int sideW(const Win& w) { return w.r.w >= F * 30 ? F * 9 : 0; }
static Rect filesArea(const Win& w) { Rect c = within(w); int s = sideW(w); return {c.x + s + F / 2, c.y + toolH() + F / 2, c.w - s - F * 3 / 2, c.h - toolH() - footH() - F / 2}; }
static Rect placeRect(const Win& w, int i) { Rect c = within(w); return {c.x + F / 3, c.y + toolH() + F / 2 + i * F * 2 + (i >= PLACE_COUNT ? F / 2 : 0), sideW(w) - F * 2 / 3, F * 9 / 5}; }
static Rect ejectRect(const Win& w, int i) { const Rect p = placeRect(w, i); return {p.x + p.w - F * 9 / 5, p.y, F * 9 / 5, p.h}; }
static Rect toolButton(const Win& w, int k) { Rect c = within(w); int s = F * 9 / 5; return {c.x + F / 2 + k * (s + F / 4), c.y + (toolH() - s) / 2, s, s}; }
static Rect folderBar(const Win& w) { // the scroll bar; empty when all of it fits
    Rect a = filesArea(w);
    int all = folderHeight(*w.folder);
    if (all <= a.h) return {0, 0, 0, 0};
    int size = a.h * a.h / all;
    if (size < 24 * U) size = 24 * U;
    return {a.x + a.w + F / 3, a.y + (a.h - size) * w.folder->scroll / (all - a.h), 6 * U, size};
}
// Where the folder is, as a row of names. A press on one goes there; a press beside
// them, or Ctrl+L, makes a line to type in of it.
struct Crumb { char name[64]; int length, x, w; }; // length: of the path up to here
static const int CRUMBS = 24;
static struct { int win; char text[1024]; int len, at; bool all; } g_path = {-1, "", 0, 0, false}; // the one being typed; all: the first letter replaces it
static Rect pathBox(const Win& w) { Rect c = within(w), u = toolButton(w, 1); int x = u.x + u.w + F / 2; return {x, u.y, c.x + c.w - x - F / 2, u.h}; }
static int crumbs(const Win& w, Crumb* out) {
    const Folder& f = *w.folder;
    Rect b = pathBox(w);
    int n = 0, x = b.x + F / 3, gap = F, from = 0;
    if (folderIsTrash(f)) { copyText(out[0].name, 64, "Trash"); out[0].length = static_cast<int>(strlen(f.path)); out[0].x = x; out[0].w = width("Trash") + F; return 1; }
    size_t home = strlen(HOME_DIR);
    bool own = startsWith(f.path, HOME_DIR) && (!f.path[home] || f.path[home] == '/');
    copyText(out[0].name, 64, own ? "Home" : "Computer");
    out[0].length = own ? static_cast<int>(home) : 1;
    n = 1;
    for (const char* p = f.path + (own ? home : 0); *p && n < CRUMBS;) {
        while (*p == '/') p++;
        if (!*p) break;
        const char* e = p;
        while (*e && *e != '/') e++;
        copyText(out[n].name, e - p < 63 ? static_cast<uint32_t>(e - p) + 1 : 64, p);
        out[n++].length = static_cast<int>(e - f.path);
        p = e;
    }
    int all = 0;
    for (int i = 0; i < n; i++) all += (out[i].w = width(out[i].name) + F) + gap;
    while (from < n - 1 && all > b.w - F) all -= out[from++].w + gap; // the last ones matter most
    for (int i = 0; i < from; i++) out[i].x = out[i].w = 0;
    for (int i = from; i < n; i++) { out[i].x = x; x += out[i].w + gap; }
    return n;
}
static void pathEnd() { if (g_path.win < 0) return; int w = g_path.win; g_path.win = -1; if (g_wins[w].open) paint(g_wins[w].r); }
static void pathStart(int win) {
    Folder& f = *g_wins[win].folder;
    folderNamed(f, true);
    copyText(g_path.text, sizeof(g_path.text), f.path);
    g_path.len = g_path.at = static_cast<int>(strlen(g_path.text));
    g_path.all = true;
    g_path.win = win;
    paint(g_wins[win].r);
}
static void pathGo() {
    int win = g_path.win;
    Folder& f = *g_wins[win].folder;
    char full[1024];
    const char* t = g_path.text;
    while (*t == ' ') t++;
    if (*t == '~') formatText(full, sizeof(full), "%s%s", HOME_DIR, t + 1);
    else if (*t == '/') copyText(full, sizeof(full), t);
    else formatText(full, sizeof(full), "%s/%s", strcmp(f.path, "/") ? f.path : "", t);
    Node* n = g_fs.find(full);
    if (!n) { deskSay("There is no such folder"); return; }
    if (!n->dir) { deskSay("That is a file, not a folder"); return; }
    if (!mayRead(full)) { deskSay("You may not look into this folder"); return; }
    char clean[FileSystem::PATH_MAX_LEN];
    g_fs.pathOf(n, clean);
    g_path.win = -1;
    folderGo(f, clean);
    paint(g_wins[win].r);
}
static void pathComplete() { // the rest of the name, as far as it is certain
    char dir[1024], *slash = nullptr;
    formatText(dir, sizeof(dir), "%s%s", g_path.text[0] == '~' ? HOME_DIR : "", g_path.text + (g_path.text[0] == '~' ? 1 : 0));
    for (char* p = dir; *p; p++) if (*p == '/') slash = p;
    if (!slash) return;
    char start[256];
    copyText(start, sizeof(start), slash + 1);
    slash[slash == dir ? 1 : 0] = '\0';
    if (!mayRead(dir)) return;
    Node* d = g_fs.find(dir);
    char best[256] = "";
    int hits = 0;
    for (Node* n = d && d->dir ? d->child : nullptr; n; n = n->next) if (n->dir && startsWith(n->name, start)) {
        if (!hits++) copyText(best, sizeof(best), n->name);
        else for (int i = 0; best[i]; i++) if (best[i] != n->name[i]) { best[i] = '\0'; break; }
    }
    if (!hits) return;
    size_t had = strlen(start);
    for (const char* p = best + had; *p && g_path.len + 2 < static_cast<int>(sizeof(g_path.text)); p++) g_path.text[g_path.len++] = *p;
    if (hits == 1) g_path.text[g_path.len++] = '/';
    g_path.text[g_path.len] = '\0';
    g_path.at = g_path.len;
}
static void pathKey(char k) {
    uint8_t u = static_cast<uint8_t>(k);
    char* t = g_path.text;
    if (k == 27) { pathEnd(); return; }
    if (k == '\n') { pathGo(); return; }
    bool all = g_path.all;
    g_path.all = false;
    if (k == '\t') { g_path.at = g_path.len; pathComplete(); }
    else if (k == KEY_LEFT) { if (all) g_path.at = 0; else if (g_path.at) g_path.at--; }
    else if (k == KEY_RIGHT) { if (all) g_path.at = g_path.len; else if (g_path.at < g_path.len) g_path.at++; }
    else if (k == KEY_HOME) g_path.at = 0;
    else if (k == KEY_END) g_path.at = g_path.len;
    else if (u == KEY_CTRL + 22) { // paste
        for (const char* p = g_clip; p && *p >= ' ' && g_path.len + 1 < static_cast<int>(sizeof(g_path.text)); p++) {
            if (all) { g_path.len = g_path.at = 0; all = false; }
            memmove(t + g_path.at + 1, t + g_path.at, static_cast<size_t>(g_path.len - g_path.at));
            t[g_path.at++] = *p; t[++g_path.len] = '\0';
        }
    } else if (k == '\b' || k == KEY_DEL) {
        if (all) { g_path.len = g_path.at = 0; t[0] = '\0'; }
        else { if (k == '\b') { if (!g_path.at) return; g_path.at--; } if (g_path.at < g_path.len) { memmove(t + g_path.at, t + g_path.at + 1, static_cast<size_t>(g_path.len - g_path.at)); g_path.len--; } }
    } else if (u >= ' ' && u < 0x7F) {
        if (all) { g_path.len = g_path.at = 0; t[0] = '\0'; }
        if (g_path.len + 1 >= static_cast<int>(sizeof(g_path.text))) return;
        memmove(t + g_path.at + 1, t + g_path.at, static_cast<size_t>(g_path.len - g_path.at + 1));
        t[g_path.at++] = k; g_path.len++;
    }
    paint(pathBox(g_wins[g_path.win]));
}
static void drawPath(int at) {
    const Win& w = g_wins[at];
    Rect b = pathBox(w);
    int part = partOf(at), base = baseIn(b.y, b.h);
    if (g_path.win == at) {
        box(b, 10 * U, ACCENT);
        box(b.x + U, b.y + U, b.w - 2 * U, b.h - 2 * U, 9 * U, FIELD);
        char t[1024];
        copyText(t, sizeof(t), g_path.text);
        t[g_path.at] = '\0';
        const char* from = t; // what does not fit is left out in front
        while (*from && width(from) > b.w - F * 2) from++;
        int x = b.x + F * 2 / 3, line = x + width(from);
        if (g_path.all && g_path.len) box(x - 2 * U, b.y + F / 4, width(from) + 4 * U, b.h - F / 2, 7 * U, PICK);
        say(x, base, from, g_path.all && g_path.len ? WHITE : STRONG);
        say(line, base, g_path.text + g_path.at, STRONG, b.x + b.w - F / 2);
        V->fill(line, b.y + F / 3, U, b.h - F * 2 / 3, ACCENT);
        return;
    }
    box(b, 8 * U, part == P_PATH ? EDGE : LINE); box(b.x + U, b.y + U, b.w - 2 * U, b.h - 2 * U, 7 * U, FIELD);
    static Crumb c[CRUMBS];
    int n = crumbs(w, c);
    for (int i = 0; i < n; i++) if (c[i].w) {
        bool last = i == n - 1;
        if (part == P_CRUMB + i) box(c[i].x, b.y + F / 6, c[i].w, b.h - F / 3, 9 * U, HOT);
        sayIn(c[i].x + F / 2, base, c[i].name, last ? STRONG : TEXT, b.x + b.w - c[i].x - F);
        if (!last) for (int k = 0, s = F / 4; k < s; k++) { V->fill(c[i].x + c[i].w + F / 3 + k, b.y + b.h / 2 - s + k, 2 * U, U, SOFT); V->fill(c[i].x + c[i].w + F / 3 + k, b.y + b.h / 2 + s - k, 2 * U, U, SOFT); }
    }
}
static void arrow(int cx, int cy, int dx, int dy, uint32_t rgb) {
    int s = F / 3;
    for (int i = -s; i <= s; i++) { int k = i < 0 ? -i : i; V->fill(cx + (dx ? dx * (s / 2 - k) : i), cy + (dy ? dy * (s / 2 - k) : i), 2 * U, 2 * U, rgb); }
}
static AppKind appOf(const Win& w) { return w.kind == W_TASKS ? APP_TASKS : w.kind == W_CODE ? APP_CODE : w.kind == W_READ ? APP_READ : w.kind == W_PLAY ? APP_PLAY : APP_SETTINGS; }
static bool isApp(const Win& w) { return w.kind >= W_SETTINGS; }
static void drawFiles(int at) {
    Win& w = g_wins[at];
    Folder& f = *w.folder;
    Rect c = within(w);
    int part = partOf(at), side = sideW(w);
    V->fill(c.x, c.y, c.w, toolH(), BODY);
    V->fill(c.x, c.y + toolH(), c.w, U, LINE);
    for (int k = 0; k < 2; k++) {
        Rect b = toolButton(w, k);
        bool can = k ? strcmp(f.path, "/") != 0 : f.befores > 0;
        if (part == P_BACK + k && can) box(b, 10 * U, HOT);
        arrow(b.x + b.w / 2, b.y + b.h / 2, k ? 0 : -1, k ? -1 : 0, can ? TEXT : FAINT);
    }
    drawPath(at);
    if (side) {
        V->fill(c.x, c.y + toolH() + U, side, c.h - toolH() - U, SIDE);
        for (int i = 0; i < placeCount(); i++) {
            Rect p = placeRect(w, i);
            if (p.y + p.h > c.y + c.h - F / 2) break;
            bool here = strcmp(placePath(i), f.path) == 0;
            if (here) box(p, 8 * U, PICK); else if (part == P_PLACE + i) box(p, 8 * U, HOT);
            const char* name = i < PLACE_COUNT ? PLACES[i].name : stickName(i - PLACE_COUNT);
            if (i == PLACE_COUNT) V->fill(p.x, p.y - F / 3, p.w, U, LINE);
            glyph(i < PLACE_COUNT ? PLACES[i].icon : G_DRIVE, p.x + F / 2, p.y + (p.h - F * 6 / 5) / 2, F * 6 / 5, here ? WHITE : SOFT);
            say(p.x + F * 9 / 4, baseIn(p.y, p.h), name ? name : "", here ? WHITE : TEXT, p.x + p.w - (i < PLACE_COUNT ? 0 : F * 2));
            if (i >= PLACE_COUNT) { // to pull it out: an arrow up over a line
                const Rect e = ejectRect(w, i);
                if (part == P_EJECT + i - PLACE_COUNT) box(e, 8 * U, HOT);
                const int s = F / 3, cx = e.x + e.w / 2, cy = e.y + e.h / 2;
                for (int k = 0; k <= s; k++) V->fill(cx - k, cy - s + k, 2 * k + 1, 1, here ? WHITE : SOFT);
                V->fill(cx - s, cy + s / 2 + U, 2 * s + 1, 2 * U, here ? WHITE : SOFT);
            }
        }
        V->fill(c.x + side, c.y + toolH() + U, U, c.h - toolH() - U, LINE);
    }
    f.area = filesArea(w);
    int most = folderHeight(f) - f.area.h;
    if (f.scroll > most) f.scroll = most;
    if (f.scroll < 0) f.scroll = 0;
    folderDraw(f, g_front_ == at, part >= P_ITEM ? part - P_ITEM : -1);
    Rect s = folderBar(w);
    if (s.w) box(s, 7 * U, KNOB);
    char t[96];
    int n = pickedCount(f);
    if (n) {
        uint64_t all = 0;
        for (int i = 0; i < f.count; i++) if (f.item[i].picked) all += f.item[i].size;
        char size[16];
        humanSize(size, sizeof(size), all);
        formatText(t, sizeof(t), all ? "%d of %d chosen, %s" : "%d of %d chosen", n, f.count, size);
    } else formatText(t, sizeof(t), f.count == 1 ? "%d item" : "%d items", f.count);
    say(c.x + side + F, baseIn(c.y + c.h - footH(), footH()), t, SOFT, c.x + c.w - F);
}
static void drawPicture(int at) {
    Win& w = g_wins[at];
    Rect c = within(w);
    if (!w.whole) return;
    int fw = c.w - 2 * F, fh = c.h - 2 * F, pw = w.whole->w, ph = w.whole->h;
    if (pw > fw) { ph = static_cast<int>(static_cast<int64_t>(ph) * fw / pw); pw = fw; }
    if (ph > fh) { pw = static_cast<int>(static_cast<int64_t>(pw) * fh / ph); ph = fh; }
    if (pw < 1) pw = 1;
    if (ph < 1) ph = 1;
    if (!w.fit || w.fit->w != pw || w.fit->h != ph) { freeImage(w.fit); g_drawing = true; w.fit = scaleImage(w.whole, pw, ph); g_drawing = false; } // nobody else draws in between
    if (!w.fit) return;
    int x0 = c.x + (c.w - pw) / 2, y0 = c.y + (c.h - ph) / 2;
    if (!w.fit->clear) { V->blit(x0, y0, pw, ph, w.fit->px, w.fit->w); return; }
    for (int y = 0; y < ph; y++) for (int x = 0; x < pw; x++) { uint32_t p = w.fit->px[y * w.fit->w + x]; V->blend(x0 + x, y0 + y, p & 0xFFFFFF, static_cast<int>(p >> 24)); }
}
// The content of a window is square: its lower corners are given back to what lies behind.
static uint32_t g_behind[2][32 * 32];
static void lowerCorners(const Rect& r, int round, bool keep, uint32_t edge) {
    const Rect& c = V->clipped();
    for (int side = 0; side < 2; side++) for (int j = 0; j < round; j++) for (int i = 0; i < round; i++) {
        const int x = side ? r.x + r.w - 1 - i : r.x + i, y = r.y + r.h - 1 - j;
        if (x < c.x || y < c.y || x >= c.x + c.w || y >= c.y + c.h) continue;
        uint32_t &px = g_canvas[static_cast<size_t>(y) * static_cast<size_t>(W) + static_cast<size_t>(x)], &old = g_behind[side][j * 32 + i];
        if (keep) { old = px; continue; }
        const int whole = cornerCover(i, j, round), in = i < U || j < U ? 0 : cornerCover(i - U, j - U, round - U);
        if (whole < 255 || in < 255) px = mix(old, mix(edge, px, in), whole);
    }
}
static void drawInside(int at) {
    Win& w = g_wins[at];
    const Rect& r = w.r;
    drawButtons(at);
    if (at < TABBED) {
        drawTabs(at);
        if (at == WEB) drawView(); else { V->text(V->clipped()); drawScroll(); }
        return;
    }
    const char* title = w.kind == W_FILES ? folderTitle(*w.folder) : w.title;
    int s = F * 3 / 2, x = r.x + F * 3 / 4;
    icon(w.kind == W_PICTURE ? I_IMAGE : w.kind == W_TASKS ? I_TASKS : w.kind == W_SETTINGS ? I_TOOLS : w.kind == W_CODE ? I_EDIT : w.kind == W_READ ? I_PDF : w.kind == W_PLAY ? I_FILM : folderIsTrash(*w.folder) ? I_TRASH : I_FOLDER, x, r.y + (g_titleH - s) / 2, s);
    sayIn(x + s + F / 2, baseIn(r.y, g_titleH), title, g_front_ == at ? STRONG : SOFT, winButton(w, 0).x - x - s - F * 3 / 2);
    int part = partOf(at);
    if (w.kind == W_FILES) drawFiles(at); else if (w.kind == W_PICTURE) drawPicture(at); else appDraw(appOf(w), within(w), part >= P_ITEM ? part - P_ITEM : 0);
}
static int windowRound(const Win& w) { return w.max ? 0 : 11 * U; }
static void drawWindow(int at) {
    Win& w = g_wins[at];
    const Rect& r = w.r;
    if (!seen({r.x - 24 * U, r.y - 24 * U, r.w + 48 * U, r.h + 56 * U})) return;
    if (!w.max) shadow(r);
    if (!seen(r)) return;
    const int round = windowRound(w);
    const uint32_t edge = g_front_ == at ? EDGE : LINE;
    lowerCorners(r, round, true, edge);
    box(r, round, edge, 3);
    V->fill(r.x + U, r.y + g_titleH, r.w - 2 * U, r.h - g_titleH - U, w.kind == W_TERM ? C_DARK : BODY);
    frost({r.x + U, r.y + U, r.w - 2 * U, g_titleH - U}, round ? round - U : 0, TITLE, !g_dark ? 236 : g_front_ == at ? 200 : 228, 3);
    if (at >= TABBED) V->fill(r.x + U, r.y + g_titleH - U, r.w - 2 * U, U, LINE);
    drawInside(at);
    lowerCorners(r, round, false, edge);
}

static void drawPane();
static void drawShoot();
static bool g_shoot = false;            // a part of the screen is being chosen for a picture
static Rect g_shootAt;
