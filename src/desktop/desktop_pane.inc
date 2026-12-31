// Part of desktop.cpp: the search, what was copied, the notices with a calendar, and pictures of the screen.

enum { R_ACT, R_PAGE, R_FILE, R_RUN, R_WEB, R_CLIP, R_NEWS };
struct PaneRow { uint8_t kind; Icon icon; int id, rank; char name[128], more[128]; };
static PaneRow g_rows[12];
static Found g_found[8];
static int g_month = 0;                 // of the calendar: how many from this one
static const int SEEK_ROWS = 8;

static int rowH() { return g_pane.kind == PANE_NEWS ? F * 9 / 5 : F * 5 / 2; }
static int headH() { return F * 9 / 4; }
static int monthH() { return g_pane.kind == PANE_NEWS ? F * 14 : 0; }
static int rowsTop() { return g_pane.r.y + (g_pane.kind == PANE_SEEK ? F * 3 / 4 + fieldH() : monthH() + headH()); }
static Rect paneRow(int i) { return {g_pane.r.x + F / 3, rowsTop() + i * rowH(), g_pane.r.w - F * 2 / 3, rowH()}; }
static Rect paneClear() { const int w = width(g_pane.kind == PANE_CLIPS ? "Forget all" : "Clear") + F; return {g_pane.r.x + g_pane.r.w - F / 2 - w, g_pane.r.y + monthH() + F * 3 / 8, w, F * 3 / 2}; }
static Rect monthArrow(int k) { return {g_pane.r.x + g_pane.r.w - F * (k ? 5 : 9) / 2, g_pane.r.y + F / 2, F * 3 / 2, F * 3 / 2}; }
static int paneMost() { return g_pane.kind == PANE_SEEK ? SEEK_ROWS : 9; }

static void rowInto(uint8_t kind, Icon icon, int id, int rank, const char* name, const char* more) { // the best first
    int i = g_pane.count;
    if (i == paneMost() - 2 && g_pane.kind == PANE_SEEK) { if (g_rows[i - 1].rank >= rank) return; i--; } // two stay free for the terminal and the web
    else g_pane.count++;
    for (; i > 0 && g_rows[i - 1].rank < rank; i--) g_rows[i] = g_rows[i - 1];
    PaneRow& r = g_rows[i];
    r.kind = kind; r.icon = icon; r.id = id; r.rank = rank;
    copyText(r.name, sizeof(r.name), name);
    copyText(r.more, sizeof(r.more), more);
}
static void rowLast(uint8_t kind, Icon icon, const char* name, const char* more) {
    PaneRow& r = g_rows[g_pane.count++];
    r.kind = kind; r.icon = icon; r.id = 0; r.rank = -1;
    copyText(r.name, sizeof(r.name), name);
    copyText(r.more, sizeof(r.more), more);
}
static void seek() {
    static const struct { const char* name; const char* also; Icon icon; int act; bool grave; } THINGS[] = {
        {"Files", "folders documents explorer usb", I_FOLDER, A_FILES, false}, {"Terminal", "shell console command", I_TERM, A_TERM, false}, {"Browser", "internet web tor", I_WEB, A_WEB, false},
        {"MrHakEditor", "editor code text write", I_EDIT, A_CODE, false}, {"Task manager", "processes memory cpu", I_TASKS, A_TASKS, false}, {"Settings", "options control", I_TOOLS, A_SETTINGS, false},
        {"Screenshot", "picture of the screen", I_IMAGE, A_SHOT, false}, {"Full screen", "", G_DESK, A_FULL, false}, {"Change background", "wallpaper", I_IMAGE, A_WALL, false}, {"About MrHakOS", "version", G_INFO, A_ABOUT, false},
        {"Lock", "", G_SHIELD, A_LOCK, false}, {"Sleep", "", G_SHIELD, A_SLEEP, true}, {"Restart", "reboot", G_SHIELD, A_RESTART, true}, {"Switch off", "shutdown power off", G_SHIELD, A_OFF, true}};
    g_pane.count = 0; g_pane.pick = 0;
    const char* t = g_pane.text;
    while (*t == ' ') t++;
    if (*t) {
        for (auto& k : THINGS) {
            if (k.grave && strlen(t) < 4) continue; // not by two letters and Enter
            const int own = matches(k.name, t), other = matches(k.also, t);
            if (own || other) rowInto(R_ACT, k.icon, k.act, own ? own * 16 + 30 : 40, k.name, "");
        }
        static const char* const ALSO[] = {"theme colours background dark light animations", "volume speaker mute", "wifi internet dns ip", "tor memory spoof mac", "pointer touchpad buttons speed", "battery brightness lid sleep", "clock time zone", "password name keep files storage", "install linux packages", "version update"}; // in the order of the pages
        for (int i = 0; settingsName(i); i++) {
            const int own = matches(settingsName(i), t), other = i < 10 ? matches(ALSO[i], t) : 0;
            if (own || other) rowInto(R_PAGE, I_TOOLS, i, own ? own * 16 + 10 : 38, settingsName(i), "Settings");
        }
        const int n = filesFind(t, g_found, 6);
        for (int i = 0; i < n; i++) {
            char where[128];
            const char* p = g_found[i].path;
            const size_t home = strlen(HOME_DIR);
            formatText(where, sizeof(where), "%s", startsWith(p, HOME_DIR) ? p + home + 1 : p);
            char* end = where;
            for (char* c = where; *c; c++) if (*c == '/') end = c;
            *end = '\0';
            rowInto(R_FILE, g_found[i].icon, i, g_found[i].rank, g_found[i].name, where[0] ? where : "Home");
        }
        char word[48], line[128];
        size_t k = 0;
        while (t[k] && t[k] != ' ' && k + 1 < sizeof(word)) { word[k] = t[k]; k++; }
        word[k] = '\0';
        if (shellKnows(word)) { formatText(line, sizeof(line), "Run \"%s\"", t); rowLast(R_RUN, I_TERM, line, "in the terminal"); }
        const bool address = findText(t, ".") && !findText(t, " ");
        formatText(line, sizeof(line), address ? "Open %s" : "Search the web for \"%s\"", t);
        rowLast(R_WEB, I_WEB, line, "");
    }
}
static void paneFill() {
    if (g_pane.kind == PANE_SEEK) { seek(); return; }
    g_pane.count = 0; g_pane.pick = g_pane.kind == PANE_CLIPS ? 0 : -1;
    if (g_pane.kind == PANE_CLIPS) for (int i = 0; i < g_clipCount && i < paneMost(); i++) {
        char name[128], more[32];
        int n = 0, lines = 1;
        size_t all = 0;
        for (const char* p = g_clips[i]; *p; p++, all++) {
            if (*p == '\n' && p[1]) lines++;
            const char c = *p == '\n' || *p == '\t' ? ' ' : *p;
            if (n + 1 < static_cast<int>(sizeof(name)) && (c != ' ' || (n && name[n - 1] != ' '))) name[n++] = c;
        }
        name[n] = '\0';
        if (lines > 1) formatText(more, sizeof(more), "%d lines", lines); else formatText(more, sizeof(more), all == 1 ? "%u letter" : "%u letters", static_cast<uint32_t>(all));
        rowLast(R_CLIP, I_TEXT, n ? name : "(blank)", more);
        g_rows[g_pane.count - 1].id = i;
    }
}
static void drawMonth() {
    const int64_t now = clockLocal(clockUnixTime());
    const Rect& m = g_pane.r;
    if (!now) { say(m.x + F, m.y + F * 3, "The time is not known yet", SOFT); return; }
    const DateTime t = splitTime(now);
    const int all = t.year * 12 + t.month - 1 + g_month, y = all / 12, mo = all % 12 + 1;
    const int64_t first = joinTime(y, mo, 1, 0, 0, 0), next = joinTime(mo == 12 ? y + 1 : y, mo == 12 ? 1 : mo + 1, 1, 0, 0, 0);
    const int days = static_cast<int>((next - first) / 86400), lead = (splitTime(first).weekday + 6) % 7, cell = (m.w - F) / 7;
    char s[40];
    formatText(s, sizeof(s), "%s %d", MONTHS[mo - 1], y);
    say(m.x + F, baseIn(m.y + F / 2, F * 3 / 2), s, STRONG, 1 << 20, BOLD);
    for (int k = 0; k < 2; k++) { const Rect a = monthArrow(k); if (inside(a, g_mouseX, g_mouseY)) box(a, 4 * U, HOT); arrow(a.x + a.w / 2, a.y + a.h / 2, k ? 1 : -1, 0, TEXT); }
    static const char* const DAY[7] = {"Mo", "Tu", "We", "Th", "Fr", "Sa", "Su"};
    const int top = m.y + F * 5 / 2, high = F * 8 / 5;
    for (int d = 0; d < 7; d++) center(DAY[d], m.x + F / 2 + d * cell + cell / 2, baseIn(top, high), FAINT);
    for (int d = 1; d <= days; d++) {
        const int at = lead + d - 1, cx = m.x + F / 2 + at % 7 * cell + cell / 2, cy = top + high * (1 + at / 7);
        const bool today = !g_month && d == t.day;
        if (today) box(cx - F, cy, 2 * F, high - U, 4 * U, PICK);
        formatText(s, sizeof(s), "%d", d);
        center(s, cx, baseIn(cy, high), today ? WHITE : at % 7 > 4 ? SOFT : TEXT);
    }
    V->fill(m.x + U, m.y + monthH() - U, m.w - 2 * U, U, LINE);
}
static void drawPane() {
    const Rect& m = g_pane.r;
    if (!seen(withShadow(m))) return;
    shadow(m);
    panel(m, 5 * U, PANEL);
    if (g_pane.kind == PANE_SEEK) drawField({m.x + F / 2, m.y + F / 2, m.w - F, fieldH() - F / 4}, g_pane.text);
    else {
        if (g_pane.kind == PANE_NEWS) drawMonth();
        say(m.x + F, baseIn(m.y + monthH() + F * 3 / 8, F * 3 / 2), g_pane.kind == PANE_CLIPS ? "Copied" : "Notices", STRONG, 1 << 20, BOLD);
        if (g_pane.kind == PANE_CLIPS ? g_clipCount : g_newsCount) { const Rect c = paneClear(); if (inside(c, g_mouseX, g_mouseY)) box(c, 4 * U, HOT); center(g_pane.kind == PANE_CLIPS ? "Forget all" : "Clear", c.x + c.w / 2, baseIn(c.y, c.h), SOFT); }
    }
    if (g_pane.kind == PANE_NEWS) {
        for (int i = 0; i < g_newsCount && i < paneMost(); i++) {
            const Rect r = paneRow(i);
            const DateTime t = splitTime(clockLocal(g_news[i].at));
            char s[16] = "";
            if (g_news[i].at) formatText(s, sizeof(s), "%02d:%02d", t.hour, t.minute);
            say(r.x + F * 2 / 3, baseIn(r.y, r.h), s, SOFT);
            sayIn(r.x + F * 4, baseIn(r.y, r.h), g_news[i].text, TEXT, r.w - F * 9 / 2);
        }
        if (!g_newsCount) { const Rect r = paneRow(0); say(r.x + F * 2 / 3, baseIn(r.y, r.h), "Nothing new", SOFT); }
        return;
    }
    for (int i = 0; i < g_pane.count; i++) {
        const Rect r = paneRow(i);
        const PaneRow& k = g_rows[i];
        const bool on = i == g_pane.pick;
        if (on) box(r, 4 * U, PICK);
        const int s = F * 8 / 5;
        if (k.icon >= G_LOGO) glyph(k.icon, r.x + F / 2, r.y + (r.h - s) / 2, s, on ? WHITE : SOFT); else icon(k.icon, r.x + F / 2, r.y + (r.h - s) / 2, s);
        const int x = r.x + F * 3, right = r.x + r.w - F * 2 / 3, more = k.more[0] ? width(k.more) : 0, most = r.w * 2 / 5, w = more > most ? most : more;
        if (more) sayIn(right - w, baseIn(r.y, r.h), k.more, on ? WHITE : SOFT, w + U);
        sayIn(x, baseIn(r.y, r.h), k.name, on ? WHITE : TEXT, right - w - F - x);
    }
    if (!g_pane.count) { const Rect r = paneRow(0); say(r.x + F * 2 / 3, baseIn(r.y, r.h), g_pane.kind == PANE_CLIPS ? "Nothing was copied yet" : "Programs, files, settings, and the web", SOFT); }
}
static void closePane() {
    if (!g_pane.on) return;
    moving([] { g_pane.on = false; keysNow(); paint(withShadow(g_pane.r)); paint(g_bar); }, 80);
}
static void openPane(int kind) {
    g_keepKeys = true;
    closeMenu();
    g_pane.kind = kind; g_pane.text[0] = '\0'; g_pane.len = 0;
    g_month = 0;
    if (kind == PANE_NEWS) g_newsFresh = false;
    paneFill();
    const int news = g_newsCount < 1 ? 1 : g_newsCount > paneMost() ? paneMost() : g_newsCount, clips = g_pane.count < 1 ? 1 : g_pane.count;
    int w = kind == PANE_SEEK ? F * 34 : kind == PANE_CLIPS ? F * 32 : F * 27, h = (kind == PANE_SEEK ? F * 3 / 4 + fieldH() : monthH() + headH()) + (kind == PANE_SEEK ? SEEK_ROWS : kind == PANE_NEWS ? news : clips) * rowH() + F / 2;
    if (w > W - F) w = W - F;
    if (h > g_bar.y - F / 2) h = g_bar.y - F / 2;
    g_pane.r = {kind == PANE_SEEK ? F / 3 : kind == PANE_CLIPS ? (W - w) / 2 : W - F / 3 - w, kind == PANE_CLIPS ? (g_bar.y - h) / 2 : g_bar.y - F / 3 - h, w, h};
    moving([] { g_pane.on = true; g_spot = S_NONE; keysNow(); paint(withShadow(g_pane.r)); paint(g_bar); dropsDown(g_pane.r); });
    g_keepKeys = false;
    keysNow();
}
static void paneTake(int i) {
    if (i < 0 || i >= g_pane.count) return;
    const PaneRow k = g_rows[i];
    char text[72];
    copyText(text, sizeof(text), g_pane.text);
    closePane();
    if (k.kind == R_ACT) act(k.id);
    else if (k.kind == R_PAGE) settingsPage(k.id);
    else if (k.kind == R_FILE) fileOpen(g_found[k.id].path);
    else if (k.kind == R_RUN) { char line[80]; formatText(line, sizeof(line), "%s\n", text); runInTerminal(line); }
    else if (k.kind == R_WEB) openWeb(text);
    else if (k.kind == R_CLIP) {
        if (k.id >= g_clipCount) return;
        const size_t n = strlen(g_clips[k.id]);
        clipSet(g_clips[k.id], n);
        if (g_front_ == TERM && g_shown) pasteInto(g_shown);
        else if (g_front_ >= 0) pushKey(static_cast<char>(KEY_CTRL + 22));
    }
}
static void paneClick(int x, int y) {
    if (g_pane.kind == PANE_NEWS) for (int k = 0; k < 2; k++) if (inside(monthArrow(k), x, y)) { g_month += k ? 1 : -1; paint(g_pane.r); return; }
    if (g_pane.kind != PANE_SEEK && inside(paneClear(), x, y)) { if (g_pane.kind == PANE_CLIPS) clipsForget(); else g_newsCount = 0; closePane(); return; }
    if (g_pane.kind != PANE_NEWS) for (int i = 0; i < g_pane.count; i++) if (inside(paneRow(i), x, y)) { paneTake(i); return; }
}
static void paneHover() {
    static int px = 0, py = 0;
    if (px == g_mouseX && py == g_mouseY) return;
    px = g_mouseX; py = g_mouseY;
    static int hot = 0;
    int now = g_pane.kind != PANE_SEEK && inside(paneClear(), px, py) ? 1 : g_pane.kind == PANE_NEWS && inside(monthArrow(0), px, py) ? 2 : g_pane.kind == PANE_NEWS && inside(monthArrow(1), px, py) ? 3 : 0;
    if (g_pane.kind != PANE_NEWS) for (int i = 0; i < g_pane.count; i++) if (inside(paneRow(i), px, py) && i != g_pane.pick) { g_pane.pick = i; paint(g_pane.r); }
    if (now != hot) { hot = now; paint(g_pane.r); }
}
static void paneKey(char k) {
    const uint8_t u = static_cast<uint8_t>(k);
    if (k == 27) { closePane(); return; }
    if (g_pane.kind == PANE_NEWS) { if (k == KEY_LEFT || k == KEY_RIGHT) { g_month += k == KEY_RIGHT ? 1 : -1; paint(g_pane.r); } else closePane(); return; }
    if (k == KEY_DOWN || k == '\t' || k == KEY_UP) { if (g_pane.count) g_pane.pick = (g_pane.pick + (k == KEY_UP ? g_pane.count - 1 : 1)) % g_pane.count; paint(g_pane.r); return; }
    if (k == '\n') { paneTake(g_pane.pick); return; }
    if (g_pane.kind == PANE_CLIPS) { if (k >= '1' && k <= '9') paneTake(k - '1'); else closePane(); return; }
    if (k == '\b') {
        if (!g_pane.len) { mainMenu(); return; }
        do g_pane.len--; while (g_pane.len && (g_pane.text[g_pane.len] & 0xC0) == 0x80);
    } else if (u == KEY_CTRL + 22) { for (const char* p = clipText(); *p && g_pane.len + 1 < static_cast<int>(sizeof(g_pane.text)); p++) g_pane.text[g_pane.len++] = *p < ' ' && *p >= 0 ? ' ' : *p; }
    else if (k >= ' ' && k < 0x7F && g_pane.len + 1 < static_cast<int>(sizeof(g_pane.text))) g_pane.text[g_pane.len++] = k;
    else return;
    g_pane.text[g_pane.len] = '\0';
    seek();
    paint(g_pane.r);
}

// ---------------------------------------------------------------------------
// Pictures of the screen
// ---------------------------------------------------------------------------
static struct { uint32_t* px; int w, h; } g_shot; // on its way to a file
static void shotTask(void*) {
    Buffer b;
    char path[160], say[200];
    const bool made = pngMake(g_shot.px, g_shot.w, g_shot.h, g_shot.w, b);
    const char* why = made ? pictureSave("Screenshot", b, path, sizeof(path)) : "Not enough memory";
    if (why) formatText(say, sizeof(say), "The picture was not saved: %s", why); else formatText(say, sizeof(say), "%s is in Pictures", FileSystem::baseName(path));
    b.release();
    kfree(g_shot.px);
    g_shot.px = nullptr;
    deskSay(say);
}
static void shoot(Rect r) {
    r = onScreen(r);
    if (g_shot.px || r.w < 1 || r.h < 1) return;
    noteEnds();
    V->covered = nullptr;
    compose({0, 0, W, H});              // without the pointer
    uint32_t* px = static_cast<uint32_t*>(kmallocAny(static_cast<size_t>(r.w) * static_cast<size_t>(r.h) * 4));
    if (!px) { deskSay("Not enough memory for a picture"); return; }
    for (int y = 0; y < r.h; y++) memcpy(px + static_cast<size_t>(y) * static_cast<size_t>(r.w), g_canvas + static_cast<size_t>(r.y + y) * static_cast<size_t>(W) + r.x, static_cast<size_t>(r.w) * 4);
    g_shot = {px, r.w, r.h};
    if (!taskStart(shotTask, nullptr, "screenshot", 256u << 10)) { kfree(px); g_shot.px = nullptr; deskSay("Not enough memory for a picture"); return; }
    cuePlay(CUE_STEP);
}
static void shootAll(bool window) {
    if (window && !g_full && g_front_ >= 0) shoot(g_wins[g_front_].r); else shoot({0, 0, W, H});
}
static void shootPart() {
    if (g_asking || g_drag) return;
    closeMenu();
    noteEnds();
    g_shootAt = {0, 0, 0, 0};
    g_shoot = true;
    keysTo(&g_deskKeys);
    paintAll();
}
static void shootEnd(bool take) {
    Rect r = g_shootAt;
    g_shoot = false;
    g_drag = D_NONE;
    if (take && (r.w < 6 * U || r.h < 6 * U)) { const int at = g_full ? -1 : windowAt(r.x, r.y); r = at >= 0 ? g_wins[at].r : Rect{0, 0, W, H}; } // only a click: the window there
    keysNow();
    if (take) shoot(r);
    paintAll();
}
static void drawShoot() {
    const Rect& s = g_shootAt;
    const int A = 120;
    if (s.w < 1 || s.h < 1) box(0, 0, W, H, 0, 0, 15, A);
    else {
        box(0, 0, W, s.y, 0, 0, 15, A); box(0, s.y + s.h, W, H - s.y - s.h, 0, 0, 15, A);
        box(0, s.y, s.x, s.h, 0, 0, 15, A); box(s.x + s.w, s.y, W - s.x - s.w, s.h, 0, 0, 15, A);
        const int t = 2 * U;
        V->fill(s.x - t, s.y - t, s.w + 2 * t, t, WHITE); V->fill(s.x - t, s.y + s.h, s.w + 2 * t, t, WHITE);
        V->fill(s.x - t, s.y, t, s.h, WHITE); V->fill(s.x + s.w, s.y, t, s.h, WHITE);
    }
    if (g_drag == D_SHOOT) return;
    const char* t = "Drag over what you want, or click a window. Esc: never mind";
    const int w = width(t) + F * 2;
    const Rect r = {(W - w) / 2, F * 3, w, F * 5 / 2};
    panel(r, 5 * U, PANEL);
    center(t, W / 2, baseIn(r.y, r.h), TEXT);
}
