// What the buttons of the mouse do. Part of desktop.cpp, which includes it.
// ---------------------------------------------------------------------------
// Pressing and pulling
// ---------------------------------------------------------------------------
static bool twice(int x, int y) { // a second press soon after, at the same place
    static uint32_t lastMs = 0;
    static int lastX = 0, lastY = 0;
    bool same = timerMillis() - lastMs < 450 && x - lastX < 7 * U && lastX - x < 7 * U && y - lastY < 7 * U && lastY - y < 7 * U;
    lastMs = same ? 0 : timerMillis();
    lastX = x; lastY = y;
    return same;
}
static uint32_t g_holdMs = 0;           // since when the button is down
static bool g_dragTwice = false;        // it is the second press of a double click: that counts when it is let go without moving. On a touchpad the same presses start a drag
static void hold(int what, int x, int y, int at = -1) { g_dragTwice = false; g_holdMs = timerMillis(); g_drag = what; g_dragX = x; g_dragY = y; g_dragWin = at; if (at >= 0) g_dragRect = g_wins[at].r; }
static void pressIcons(Folder& f, int button, int i, int x, int y, bool again) {
    if (f.naming >= 0 && i != f.naming) folderNamed(f, true);
    else if (f.naming >= 0) return;
    if (button == 1) { folderMenu(f, i, x, y); return; }
    if (button) return;
    if (i < 0 && keyCtrl()) { folderMenu(f, i, x, y); return; } // where there is no right button
    bool more = keyCtrl() || keyShift();
    g_dragFrom = &f;
    g_dragMore = more;
    if (i < 0) { folderPick(f, -1, more); hold(D_BAND, x, y); g_band = {0, 0, 0, 0}; return; }
    g_dragOnly = !more && f.item[i].picked;
    folderPick(f, i, more);
    hold(D_ICONS, x, y);
    g_dragTwice = again;
}
static void pressText(int button, int x, int y, bool again) {
    int col, row;
    if (!g_shown || !V->cellAt(x, y, &col, &row)) return;
    if (button == 2) { pasteInto(g_shown); return; }
    if (button) {
        const MenuItem M[] = {{"Copy", "", A_COPY, static_cast<uint8_t>(g_shown->grid.marked ? 0 : M_OFF)}, {"Paste", "", A_PASTE, static_cast<uint8_t>(g_clip ? 0 : M_OFF)}, {"New tab", "Ctrl+T", A_TERM, M_LINE}, {"Full screen", "F11", A_FULL, 0}, {"Settings", "", A_SETTINGS, M_LINE}};
        popup(M, 5, x, y);
        return;
    }
    Grid& q = g_shown->grid;
    q.markFrom = q.markTo = V->markAt(col, row);
    q.marked = false;
    V->dirty = true;
    if (again) {
        if (!wordCell(q.markFrom)) return;
        while ((q.markFrom & 1023) && wordCell(q.markFrom - 1)) q.markFrom--;
        while ((q.markTo & 1023) + 1 < V->columns() && wordCell(q.markTo + 1)) q.markTo++;
        q.marked = true;
    }
    hold(D_WORDS, x, y);
    g_dragTwice = again;
}
static void pressWindow(int at, int button, int x, int y, bool again) {
    if (g_front_ != at) raise(at);
    Win& w = g_wins[at];
    int sides = sidesAt(w, x, y), p = partAt(at, x, y);
    if (sides) { if (!button) { hold(D_SIZE, x, y, at); g_dragSide = sides; g_frame = w.r; } return; }
    if (p == P_MIN && !button) { minimise(at); return; }
    if (p == P_MAX && !button) { maximise(at); return; }
    if (p == P_SHUT && !button) { closeWindow(at); return; }
    if (p == P_PLUS) { if (at == WEB) deskBrowser(nullptr); else newTab(); return; }
    if (p >= P_TABSHUT && p < P_TABSHUT + CONSOLES) { closeTab(at, p - P_TABSHUT); return; }
    if (p >= P_TAB && p < P_TAB + CONSOLES) {
        if (button == 2) { closeTab(at, p - P_TAB); return; }
        tabNumber(at, p - P_TAB);
        if (!button) hold(D_MOVE, x, y, at);
        return;
    }
    if (y < w.r.y + g_titleH && button == 1) { const MenuItem M[] = {{"Minimise", "", A_SMALL, 0}, {w.max ? "Usual size" : "Maximise", "", A_LARGE, 0}, {"Close", "", A_SHUT, M_LINE | M_RED}}; popup(M, 3, x, y); return; }
    if (y < w.r.y + g_titleH) { if (!button) { hold(D_MOVE, x, y, at); g_dragTwice = again; } return; }
    if (at == WEB) { viewEvent(0, button, x, y); return; }
    if (at == TERM) { pressText(button, x, y, again); return; }
    if (isApp(w)) { 
        if (button) return;
        auto go = [&] { appPress(appOf(w), within(w), x, y); if (w.open) { hold(D_APP, x, y, at); paint(placeNow(at)); } };
        if (w.kind == W_SETTINGS) moving(go, 120); else go();
        return;
    }
    if (w.kind != W_FILES) return;
    Folder& f = *w.folder;
    if (p == P_PATH) { if (g_path.win != at) pathStart(at); else { g_path.all = false; paint(pathBox(w)); } return; }
    if (g_path.win == at) pathEnd();
    if (p >= P_CRUMB && p < P_CRUMB + CRUMBS) {
        static Crumb c[CRUMBS];
        int n = crumbs(w, c), i = p - P_CRUMB;
        if (i == n - 1) { pathStart(at); return; } // it is this very folder
        char to[1024];
        copyText(to, static_cast<uint32_t>(c[i].length) + 1, f.path);
        moving([&] { folderGo(f, to); paint(w.r); });
        return;
    }
    if (p == P_BACK || p == P_UP) { moving([&] { if (p == P_BACK) folderBack(f); else folderUp(f); paint(w.r); }); return; }
    if (p >= P_EJECT && p < P_CRUMB) {
        static char name[48];
        const char* s = stickName(p - P_EJECT);
        if (!s) return;
        copyText(name, sizeof(name), s);
        deskSay("Writing what is left...");
        taskStart([](void*) {
            char t[128];
            const char* why = stickEject(name);
            formatText(t, sizeof(t), why ? "%s: %s" : "%s can be pulled out now", name, why);
            deskSay(t);
        }, nullptr, "sticks", 256u << 10);
        return;
    }
    if (p >= P_PLACE && p < P_PLACE + placeCount()) { moving([&] { folderGo(f, placePath(p - P_PLACE)); paint(w.r); }); return; }
    Rect bar = folderBar(w);
    if (bar.w && inside({bar.x - 3 * U, bar.y, bar.w + 8 * U, bar.h}, x, y)) { hold(D_BARMOVE, x, y, at); g_dragRect.x = f.scroll; return; }
    if (inside(f.area, x, y)) {
        auto go = [&] { pressIcons(f, button, p >= P_ITEM ? p - P_ITEM : -1, x, y, again); };
        if (again) moving(go); else go();
    }
    else folderNamed(f, true);
}
static void press(int button, int x, int y) {
    if (g_drag) return;
    hover();
    if (g_locked) {
        if (button) return;
        if (g_install.state == IN_WORKS && (g_spot == S_AGAIN || g_spot == S_OFF)) return; // not in the middle of it
        if (g_setup && g_spot == S_INSTALL) { stepTo(ST_LOOKS); return; }
        if (g_setup && g_step != ST_NAME && g_spot == S_BACK) { stepBack(); return; }
        if (g_setup && g_step != ST_NAME && g_spot == S_GO) { stepGo(); return; }
        if (g_setup && g_spot >= S_DISK && g_spot < S_DISK + SHOWN_DISKS) { g_diskPick = g_spot - S_DISK; stepTo(ST_SURE); return; }
        if (g_setup && g_store.job) return;
        if (g_setup && g_spot == S_KEEP) { g_wantKeep = !g_wantKeep; g_onBox = false; g_message[0] = '\0'; if (g_wantKeep && g_nameLen) g_onWord = true; paint(loginBand()); return; }
        if (g_setup && g_spot >= S_SKIP && g_spot <= S_WORD) { if (g_spot == S_SKIP) enter(); else { g_onWord = g_spot == S_WORD; g_onBox = false; paint(loginBand()); } }
        else if (g_setup && g_spot == S_GO) { if (g_nameLen) setupDone(); }
        else if (g_spot == S_GO) { if (!userHasPassword(DEFAULT_USER)) enter(); else if (g_wordLen) { tryPassword(); if (g_locked) paint(loginBand()); } }
        else if (g_spot == S_EYE) { g_show = !g_show; paint(loginBand()); }
        else if (g_spot == S_AGAIN) act(A_RESTART);
        else if (g_spot == S_OFF) act(A_OFF);
        return;
    }
    if (g_list.on) {
        int hit = -1;
        for (int i = 0; i < g_list.count; i++) if (inside(listCell(i), x, y)) hit = i;
        listEnd(button ? -1 : hit);
        return;
    }
    if (g_shoot) { if (button) shootEnd(false); else { g_shootAt = {x, y, 0, 0}; hold(D_SHOOT, x, y); } return; }
    if (g_pane.on) {
        if (inside(g_pane.r, x, y)) { if (!button) paneClick(x, y); return; }
        const bool again = g_pane.kind == PANE_NEWS ? inside(g_clockAt, x, y) : g_pane.kind == PANE_SEEK && inside(menuSlot(), x, y);
        closePane();
        if (again) return;
        hover();
    }
    if (g_menu.on) {
        if (g_menu.main && inside({g_menu.r.x, g_menu.r.y, g_menu.r.w, F / 2 + fieldH()}, x, y)) { openPane(PANE_SEEK); return; }
        int i = menuAt(x, y);
        if (i >= 0) act(g_menu.item[i].act);
        else if (!inside(g_menu.r, x, y)) { closeMenu(); if (button == 1) press(button, x, y); } // straight to another menu
        return;
    }
    if (g_slide.on) {
        if (inside(g_slide.r, x, y)) {
            int at = button ? 0 : slideAt(x, y);
            if (at == 1 && !g_slideCell) loudness(g_volume, !g_mute);
            else if (at == 2) { hold(D_LOUD, x, y); slideTo(x); }
            return;
        }
        bool again = inside(g_slideCell ? g_cell : g_loud, x, y);
        closeSlide();
        if (again) return;
        hover();
    }
    if (g_air.on) {
        if (inside(g_air.r, x, y)) { if (!button) airClick(x, y); return; }
        bool again = inside(g_netAt, x, y);
        closeAir();
        if (again) return;              // the same button closes it
        hover();
    }
    if (g_asking) { if (g_spot == S_YES) closeDialog(true); else if (g_spot == S_NO) closeDialog(false); return; }
    bool again = !button && twice(x, y);
    if (g_full) { if (g_fullAt == WEB) viewEvent(0, button, x, y); else if (g_fullAt >= TABBED) { const int at = g_fullAt; if (!button) { appPress(appOf(g_wins[at]), within(g_wins[at]), x, y); if (g_wins[at].open) { hold(D_APP, x, y, at); paint(placeNow(at)); } } } else pressText(button, x, y, again); return; }
    if (inside(dockRect(), x, y)) { if (g_spot >= S_DOCK && g_spot < S_DOCK + APPS) dockPress(g_spot - S_DOCK); return; }
    if (onBar(x, y)) { if (g_spot == S_VOLUME) { if (button) loudness(g_volume, !g_mute); else openSlide(); } else if (g_spot == S_CELL) openSlide(true); else if (g_spot == S_METERS) taskManager(); else if (g_spot == S_MENU) mainMenu(); else if (g_spot == S_POWER) powerMenu(); else if (g_spot == S_NET) openAir(); else if (g_spot == S_CLOCK) openPane(PANE_NEWS); return; }
    int at = windowAt(x, y);
    if (at >= 0) { pressWindow(at, button, x, y, again); return; }
    if (g_front_ >= 0) { focus(-1); paintAll(); }
    if (g_desk) pressIcons(*g_desk, button, folderAt(*g_desk, x, y), x, y, again);
}
static Rect snapAt(int x, int y) {
    Rect a = workRect();
    if (y <= 1) return a;
    if (x <= 1) return {a.x, a.y, a.w / 2, a.h};
    if (x >= W - 2) return {a.x + a.w / 2, a.y, a.w - a.w / 2, a.h};
    return {0, 0, 0, 0};
}
static void drag() {
    static int px = -1, py = -1;
    int x = g_mouseX, y = g_mouseY, dx = x - g_dragX, dy = y - g_dragY;
    if (!g_drag || (x == px && y == py)) return;
    px = x; py = y;
    bool far = dx > 5 * U || dx < -5 * U || dy > 5 * U || dy < -5 * U;
    if (g_drag == D_LOUD) { if (g_slide.on) slideTo(x); return; }
    if (g_drag == D_SHOOT) { const Rect was = g_shootAt; g_shootAt = {dx < 0 ? x : g_dragX, dy < 0 ? y : g_dragY, dx < 0 ? -dx : dx, dy < 0 ? -dy : dy}; Rect all = around(was, g_shootAt); paint({all.x - 2 * U, all.y - 2 * U, all.w + 4 * U, all.h + 4 * U}); return; }
    if (g_drag == D_APP) { Win& w = g_wins[g_dragWin]; if (w.open && isApp(w) && far) { appDrag(appOf(w), within(w), x, y); paint(placeNow(g_dragWin)); } return; }
    if (g_drag == D_WORDS) {
        if (!g_shown || !termSeen()) { g_drag = D_NONE; return; }
        if (g_dragTwice && !far) return; // the word stays marked
        g_dragTwice = false;
        int col, row;
        V->cellAt(x, y, &col, &row);
        int64_t m = V->markAt(col, row);
        Grid& q = g_shown->grid;
        if (m == q.markTo) return;
        q.markTo = m;
        q.marked = true;
        V->dirty = true;
    } else if (g_drag == D_MOVE) {
        Win& w = g_wins[g_dragWin];
        if (w.r.x == g_dragRect.x && w.r.y == g_dragRect.y && !far) return;
        g_dragTwice = false;
        Rect old = withShadow(w.r);
        if (w.max) { // it comes off the edge, under the pointer
            w.max = false;
            g_dragRect = {x - w.was.w * (x - w.r.x) / w.r.w, w.r.y, w.was.w, w.was.h};
            g_dragX = x;
            dx = 0;
        }
        Rect r = {g_dragRect.x + dx, g_dragRect.y + dy, g_dragRect.w, g_dragRect.h};
        if (r.y < 0) r.y = 0;
        if (r.y > g_bar.y - g_titleH) r.y = g_bar.y - g_titleH;
        if (r.x < F * 6 - r.w) r.x = F * 6 - r.w;
        if (r.x > W - F * 6) r.x = W - F * 6;
        reshape(g_dragWin, r);
        Rect snap = snapAt(x, y), was = g_snap;
        g_snap = snap;
        paint(around(old, withShadow(r)));
        if (snap.w != was.w || snap.x != was.x) paint(around(snap, was));
    } else if (g_drag == D_SIZE) {
        Rect r = g_dragRect, old = g_frame;
        const int lw = g_dragWin >= TABBED ? F * 18 : F * 26, lh = F * 13;
        if (g_dragSide & 1) { if (dx > r.w - lw) dx = r.w - lw; r.x += dx; r.w -= dx; } else if (g_dragSide & 2) r.w = r.w + dx < lw ? lw : r.w + dx;
        if (g_dragSide & 4) { if (dy > r.h - lh) dy = r.h - lh; if (r.y + dy < 0) dy = -r.y; r.y += dy; r.h -= dy; } else if (g_dragSide & 8) r.h = r.h + dy < lh ? lh : r.h + dy;
        g_frame = r;
        paint(around(old, r));
    } else if (g_drag == D_BARMOVE) {
        Win& w = g_wins[g_dragWin];
        Rect a = filesArea(w), s = folderBar(w);
        if (s.w && a.h > s.h) { w.folder->scroll = g_dragRect.x + dy * (folderHeight(*w.folder) - a.h) / (a.h - s.h); paint(w.r); }
    } else if (g_drag == D_BAND) {
        const Rect& a = g_dragFrom->area;
        int x0 = dx < 0 ? x : g_dragX, y0 = dy < 0 ? y : g_dragY, x1 = dx < 0 ? g_dragX : x, y1 = dy < 0 ? g_dragY : y;
        if (x0 < a.x) x0 = a.x;
        if (y0 < a.y) y0 = a.y;
        if (x1 > a.x + a.w) x1 = a.x + a.w;
        if (y1 > a.y + a.h) y1 = a.y + a.h;
        Rect old = g_band;
        g_band = {x0, y0, x1 - x0 + 1, y1 - y0 + 1};
        folderBand(*g_dragFrom, g_band, g_dragMore);
        Rect both = around(old, g_band);
        paint({both.x - F * 7, both.y - F * 7, both.w + F * 14, both.h + F * 14});
    } else if (g_drag == D_ICONS || g_drag == D_PULL) {
        if (g_drag == D_ICONS && !far) return;
        Rect old = g_drag == D_PULL ? ghostRect(g_ghostX, g_ghostY) : Rect{0, 0, 0, 0};
        g_drag = D_PULL;
        g_ghostX = x; g_ghostY = y;
        watchText();
        paint(old);
        paint(ghostRect(x, y));
    }
}
// Pressed and kept still on icons: the menu, as with the right button.
static void holding() {
    if (!g_holdMenu || (g_drag != D_ICONS && g_drag != D_BAND) || g_band.w > 6 * U || g_band.h > 6 * U || timerMillis() - g_holdMs < 600) return;
    int dx = g_mouseX - g_dragX, dy = g_mouseY - g_dragY;
    if (dx > 5 * U || dx < -5 * U || dy > 5 * U || dy < -5 * U) return;
    Folder& f = *g_dragFrom;
    g_drag = D_NONE;
    g_band = {0, 0, 0, 0};
    folderMenu(f, folderAt(f, g_dragX, g_dragY), g_dragX, g_dragY);
}
static void menuKey() { // the Menu key: for what is chosen, or where the pointer is
    if (g_menu.on) { closeMenu(); return; }
    if (g_asking || g_locked) return;
    Folder* f = g_front_ < 0 ? g_desk : g_wins[g_front_].folder;
    if (f) {
        int i = f->at >= 0 && f->at < f->count && f->item[f->at].picked ? f->at : -1;
        Rect c = i >= 0 ? folderCell(*f, i) : Rect{f->area.x + f->area.w / 3, f->area.y + f->area.h / 3, 0, 0};
        folderMenu(*f, i, c.x + c.w / 2, c.y + c.h / 2);
    } else if (g_front_ == TERM) pressText(1, g_area.x + g_area.w / 3, g_area.y + g_area.h / 3, false);
}
static void dropIcons(int x, int y) {
    Folder& from = *g_dragFrom;
    int s = spotAt(x, y);
    bool copy = keyCtrl();
    if (s == S_DOCK + D_TRASH) { folderTrash(from); return; }
    if (onBar(x, y)) return;
    int at = windowAt(x, y);
    if (at < 0) { if (g_desk) folderDrop(from, *g_desk, folderAt(*g_desk, x, y), x - g_dragX, y - g_dragY, copy); return; }
    Win& w = g_wins[at];
    if (w.kind != W_FILES) { deskSay("Icons can be dropped on folders and the desktop"); return; }
    int p = partAt(at, x, y);
    if (p >= P_PLACE && p < P_PLACE + placeCount()) {
        if (strcmp(placePath(p - P_PLACE), TRASH_DIR) == 0) folderTrash(from); else folderDropAt(from, placePath(p - P_PLACE), copy);
        return;
    }
    folderDrop(from, *w.folder, p >= P_ITEM ? p - P_ITEM : -1, 0, 0, copy);
}
static void release(int button, int x, int y) {
    viewEvent(1, button, x, y);
    if (button || !g_drag) return;
    drag();
    int what = g_drag;
    g_drag = D_NONE;
    if (what == D_APP) jukeDrop();
    if (what == D_SHOOT) shootEnd(true);
    else if (what == D_LOUD) { paint(g_slide.r); cuePlay(CUE_STEP); }
    else if (what == D_WORDS) { if (g_shown && g_shown->grid.marked) copyMarked(); }
    else if (what == D_MOVE && g_snap.w) {
        Win& w = g_wins[g_dragWin];
        Rect to = g_snap;
        g_snap = {0, 0, 0, 0};
        windowMoves(g_dragWin, [&] {
            if (to.w == workRect().w) { w.was = g_dragRect; w.max = true; }
            reshape(g_dragWin, to);
            paintAll();
            return g_dragWin;
        });
    } else if (what == D_MOVE) { if (g_dragTwice) maximise(g_dragWin); }
    else if (what == D_SIZE) { Rect r = g_frame; g_frame = {0, 0, 0, 0}; reshape(g_dragWin, r); paintAll(); }
    else if (what == D_BAND) { Rect r = g_band; g_band = {0, 0, 0, 0}; paint({r.x - F, r.y - F, r.w + 2 * F, r.h + 2 * F}); if (g_front_ >= TABBED) paint(g_wins[g_front_].r); }
    else if (what == D_ICONS && g_dragTwice) { Folder& f = *g_dragFrom; if (const int i = folderAt(f, g_dragX, g_dragY); i >= 0) folderOpenItem(f, i); }
    else if (what == D_ICONS) { if (g_dragOnly) { int i = folderAt(*g_dragFrom, x, y); if (i >= 0) { folderPick(*g_dragFrom, -1, false); folderPick(*g_dragFrom, i, false); } } }
    else if (what == D_PULL) { paint(ghostRect(g_ghostX, g_ghostY)); dropIcons(x, y); }
}
static void wheel(int by, int x, int y) {
    if (g_pane.on || g_shoot) return;
    if (g_air.on) { if (inside(g_air.r, x, y)) airWheel(by); return; }
    if (g_slide.on && g_slideCell && inside(g_slide.r, x, y)) { powerLight(g_power.light + (by > 0 ? 5 : -5)); paint(g_slide.r); return; }
    if ((g_slide.on && inside(g_slide.r, x, y)) || (!g_menu.on && !g_asking && !g_full && g_loud.w && inside(g_loud, x, y))) { loudness(g_volume + (by > 0 ? 5 : -5), by > 0 ? false : g_mute); cuePlay(CUE_STEP); return; }
    if (g_menu.on || g_asking || g_slide.on) return;
    int at = g_full ? g_fullAt : windowAt(x, y);
    if (at == WEB) viewEvent(2, by + 128, x, y);
    else if (at == TERM) V->view(by * 3);
    else if (at >= TABBED && isApp(g_wins[at])) { appWheel(appOf(g_wins[at]), within(g_wins[at]), by, x); paint(placeNow(at)); }
    else if (at > 0 && g_wins[at].folder) { g_wins[at].folder->scroll -= by * F * 4; paint(g_wins[at].r); }
}
