// What login, lock and switching off do. Part of desktop.cpp, which includes it.
// ---------------------------------------------------------------------------
// Login, lock, off
// ---------------------------------------------------------------------------
static void lock();
void ui::lockNow() { lock(); }
static void lock() {
    if (g_locked) return;
    closeMenu();
    nameEnds();
    g_asking = g_shoot = false;
    g_drag = D_NONE;
    g_frame = g_snap = g_band = {0, 0, 0, 0};
    noteEnds();
    cuePlay(CUE_LOCK);
    crossfade([] {
        g_spot = S_NONE;
        g_locked = true;
        g_show = false;
        g_wordLen = 0; g_word[0] = g_message[0] = '\0';
        g_loginMs = g_shakeMs = 0;
        V->show(nullptr);
        keysTo(&g_deskKeys);
    });
}
static void enter() {
    cuePlay(CUE_UNLOCK);
    crossfade([] {
        g_locked = g_setup = false;
        g_step = ST_NAME;
        memset(g_name, 0, sizeof(g_name));
        g_nameLen = 0;
        memset(g_word, 0, sizeof(g_word));
        g_wordLen = 0; g_message[0] = '\0';
        g_loginMs = g_shakeMs = 0;
        g_spot = S_NONE;
        if (g_desk) folderLook(*g_desk);
        for (Win& w : g_wins) if (w.open && w.folder) folderLook(*w.folder);
        g_dockSeen = dockNow();
        showText();
        keysNow();
    });
    if (Serial::consoleActive() && !g_wins[0].open) newTab(); // whoever is on the wire sees no icons
}
static void act(int a);
static void tryPassword() {
    copyText(g_message, sizeof(g_message), "Checking...");
    g_shakeMs = 0;
    paint(loginBand());
    bool ok = userPasswordOk(DEFAULT_USER, g_word);
    memset(g_word, 0, sizeof(g_word));
    g_wordLen = 0;
    if (ok) { enter(); return; }
    copyText(g_message, sizeof(g_message), "Wrong password, try again");
    cuePlay(CUE_WRONG);
    g_shakeMs = timerMillis() | 1;
}
static void refuse(const char* why, bool word) { copyText(g_message, sizeof(g_message), why); g_shakeMs = timerMillis() | 1; g_onWord = word; g_onBox = false; paint(loginBand()); }
static void moveIn(const char* hello) { // the user is known: their home, and in
    homeMoved();
    if (g_desk) { copyText(g_desk->path, sizeof(g_desk->path), placePath(1)); folderLook(*g_desk); }
    char t[64];
    formatText(t, sizeof(t), hello, userShown());
    enter();
    deskSay(t);
}
static void setupDone() {
    if (g_store.job) return;
    if (g_wantKeep && keepRoom() && g_wordLen < 8) { refuse(g_wordLen ? "It needs 8 letters or more" : "Keeping files needs a password", true); return; }
    if (!g_nameLen) {
        if (!g_wordLen) { enter(); return; }
        copyText(g_message, sizeof(g_message), "A password needs a name");
        g_shakeMs = timerMillis() | 1;
        g_onWord = false;
        paint(loginBand());
        return;
    }
    if (const char* why = userSetup(g_name, g_word)) { copyText(g_message, sizeof(g_message), why); g_shakeMs = timerMillis() | 1; g_onWord = false; paint(loginBand()); return; }
    if (g_wantKeep && keepRoom()) { copyText(g_message, sizeof(g_message), "Making the storage..."); g_shakeMs = 0; storeStart(KJ_MAKE); paint(loginBand()); return; }
    moveIn("Welcome, %s");
}
static void storeTask(void*) {
    const KeepJob j = g_store.job;
    g_store.why = j == KJ_OPEN ? keepUnlock(g_store.word) : j == KJ_MAKE ? keepMake(g_store.word) : keepSave();
    memset(g_store.word, 0, sizeof(g_store.word));
    g_store.done = true;
}
static void storeStart(KeepJob job) {
    if (g_store.job) return;
    copyText(g_store.word, sizeof(g_store.word), job == KJ_OPEN || job == KJ_MAKE ? g_word : "");
    g_store.done = false; g_store.why = nullptr;
    g_store.job = job;
    if (!taskStart(storeTask, nullptr, "storage", 256u << 10)) { g_store.why = "Not enough memory"; g_store.done = true; }
}
static void leave(int a) { // A_RESTART or A_OFF, but first what is to be kept
    if (g_keep != KEEP_OPEN) { if (a == A_OFF) systemOff(); else restartNow(); }
    if (g_store.job) return;
    if (g_locked) { copyText(g_message, sizeof(g_message), "Saving your files..."); g_shakeMs = 0; paint(loginBand()); } else deskSay("Saving your files...");
    storeStart(a == A_OFF ? KJ_OFF : KJ_RESTART);
}
static void storeCheck() { // from the main loop
    static uint32_t looked = 0;
    static const char* told = nullptr;
    if (g_locked && g_setup) { // what the search for a storage has found
        static KeepState seen = KEEP_NONE;
        if (g_keep != seen && g_keep != KEEP_WORKS) {
            seen = g_keep;
            if (seen == KEEP_FOUND && g_step == ST_NAME && !g_nameLen && !g_wordLen) stepTo(ST_UNLOCK); else paint(loginBand());
        }
        static int part = 0;
        if (g_store.job == KJ_OPEN && part != g_keepPart) { part = g_keepPart; paint(loginBand()); }
    }
    if (!g_store.job) {
        if (g_keep != KEEP_OPEN || timerMillis() - looked < 60000) return;
        looked = timerMillis();
        { AsRoot root; settingsWrite(); }
        const char* trouble = keepFacts().trouble;
        if (trouble && trouble != told && !g_locked) deskSay("Your files are not saved: see Settings, Your account");
        told = trouble;
        if (keepChanged() && !taskStart([](void*) { keepSave(); }, nullptr, "storage", 256u << 10)) deskSay("Not enough memory to save your files");
        return;
    }
    if (!g_store.done) return;
    const KeepJob j = g_store.job;
    const char* why = g_store.why;
    g_store.job = KJ_NONE;
    looked = timerMillis();
    if (j == KJ_OPEN || j == KJ_MAKE) {
        if (why) { memset(g_word, 0, sizeof(g_word)); g_wordLen = 0; if (j == KJ_OPEN) cuePlay(CUE_WRONG); refuse(why, true); return; }
        settingsLook();
        moveIn(j == KJ_OPEN ? "Welcome back, %s" : "Welcome, %s");
        if (keepFacts().trouble) deskSay("Not everything could be read: see Settings, Your account");
        wifiJoinKnown();
        return;
    }
    if (!why) { if (j == KJ_OFF) systemOff(); else restartNow(); }
    Dialog d = {};
    copyText(d.title, sizeof(d.title), "Not everything is saved");
    copyText(d.text[0][0], sizeof(d.text[0][0]), why);
    copyText(d.text[1][0], sizeof(d.text[1][0]), "What is not saved is lost when you go on.");
    d.lines = 2; d.yes = j == KJ_OFF ? "Switch off" : "Restart"; d.act = j == KJ_OFF ? A_OFFNOW : A_RESTARTNOW; d.icon = G_INFO;
    if (g_locked) refuse("Your files could not be saved. Log in to see why", true); else openDialog(d);
}
static void stepBack();
static void stepGo() { // the button of the step
    if (g_step == ST_UNLOCK && !g_wordLen && !g_store.job && Serial::consoleActive()) { stepBack(); enter(); return; } // nobody there can press Esc or the button
    if (g_step == ST_UNLOCK) { if (g_wordLen && !g_store.job) { g_message[0] = '\0'; g_keepPart = 0; storeStart(KJ_OPEN); paint(loginBand()); } return; }
    if (g_step == ST_SURE && eraseTyped()) { g_partSeen = -1; char name[8]; copyText(name, sizeof(name), g_disks[g_diskPick].name); stepTo(ST_WORKS); installStart(name); }
    else if (g_step == ST_WORKS && g_install.state == IN_DONE) act(A_RESTART);
}
static void stepBack() {
    if (g_store.job) return;
    if (g_step == ST_UNLOCK) { memset(g_word, 0, sizeof(g_word)); g_wordLen = 0; }
    if (g_step == ST_WORKS) { if (g_install.state == IN_WORKS) return; g_install.state = IN_REST; stepTo(ST_NAME); }
    else stepTo(g_step == ST_SURE ? ST_DISKS : ST_NAME);
}
static void setupKey(char k) {
    uint8_t u = static_cast<uint8_t>(k);
    if (g_step != ST_NAME) {
        size_t n = strlen(g_eraseWord);
        if (g_step == ST_UNLOCK && g_store.job) return;
        if (g_step == ST_UNLOCK && u != 27 && k != '\n') {
            if (k == '\b') { if (g_wordLen) g_word[--g_wordLen] = '\0'; }
            else if (u >= ' ' && u < 0x7F && g_wordLen + 1 < static_cast<int>(sizeof(g_word))) { g_word[g_wordLen++] = k; g_word[g_wordLen] = '\0'; }
            else return;
            g_message[0] = '\0';
        } else if (k == 27) stepBack();
        else if (k == '\n') stepGo();
        else if (g_step == ST_SURE && k == '\b' && n) g_eraseWord[n - 1] = '\0';
        else if (g_step == ST_SURE && n + 1 < sizeof(g_eraseWord) && ((k >= 'a' && k <= 'z') || (k >= 'A' && k <= 'Z'))) { g_eraseWord[n] = static_cast<char>(k & ~32); g_eraseWord[n + 1] = '\0'; }
        paint(loginBand());
        return;
    }
    if (g_store.job) return;
    char* text = g_onWord ? g_word : g_name;
    int& len = g_onWord ? g_wordLen : g_nameLen;
    int most = static_cast<int>(g_onWord ? sizeof(g_word) : sizeof(g_name)) - 1;
    if (k == '\n') { setupDone(); return; }
    if (k == 27) { memset(g_word, 0, sizeof(g_word)); enter(); return; }
    if (k == '\t' || k == KEY_DOWN) { // name, password, box
        if (g_onBox) g_onBox = g_onWord = false; else if (!g_onWord) g_onWord = true; else if (keepRoom()) g_onBox = true; else g_onWord = false;
    } else if (k == KEY_UP) { if (g_onBox) g_onBox = false; else g_onWord = !g_onWord; }
    else if (g_onBox) { if (k != ' ') return; g_wantKeep = !g_wantKeep; }
    else if (k == '\b') { if (len) text[--len] = '\0'; }
    else if (u >= ' ' && u < 0x7F && (g_onWord || (k != ':' && k != ',')) && len < most) { text[len++] = k; text[len] = '\0'; }
    else return;
    g_message[0] = '\0';
    paint(loginBand());
}
static void loginKey(char k) {
    uint8_t u = static_cast<uint8_t>(k);
    if (g_loginMs) { g_loginMs = 0; paintAll(); } // whoever types does not want to wait
    if (g_setup) { setupKey(k); return; }
    if (!userHasPassword(DEFAULT_USER)) {
        if (u >= KEY_CTRL) return;
        enter();
        if (u > ' ' && u < 0x7F) { // started typing a command
            if (!g_shown) newTab(); else if (g_front_ != 0) raise(0);
            if (g_shown) consolePush(g_shown, k);
        }
        return;
    }
    if (k == '\n') { if (g_wordLen) tryPassword(); }
    else if (k == '\b') { if (g_wordLen) g_word[--g_wordLen] = '\0'; g_message[0] = '\0'; }
    else if (k == 27) { memset(g_word, 0, sizeof(g_word)); g_wordLen = 0; g_message[0] = '\0'; }
    else if (u >= ' ' && u < 0x7F && g_wordLen + 1 < static_cast<int>(sizeof(g_word))) { g_word[g_wordLen++] = k; g_word[g_wordLen] = '\0'; g_message[0] = '\0'; }
    else return;
    if (g_locked) paint(loginBand());
}
void deskGoodbye(const char* text) {
    if (!g_active) return;
    V->pointerOn = false;
    V->lift();
    V->covered = nullptr;
    size_t n = static_cast<size_t>(W) * static_cast<size_t>(H);
    memset(g_word, 0, sizeof(g_word));
    compose({0, 0, W, H});
    uint32_t* old = static_cast<uint32_t*>(kmallocAny(n * 4));
    for (uint32_t start = timerMillis(); old && timerInterruptsLive();) { // the light goes out
        int t = static_cast<int>(timerMillis() - start) * 256 / 350;
        if (t >= 256) break;
        for (size_t i = 0; i < n; i++) old[i] = mix(g_canvas[i], C_DARK, t);
        V->blit(0, 0, W, H, old, W);
    }
    kfree(old);
    V->show(nullptr);
    g_active = false;                   // nothing else draws from now on
    V->setClip({0, 0, W, H});
    V->fill(0, 0, W, H, C_DARK);
    logo(W / 2, H * 42 / 100, F * 5, 0x8FCFAE);
    center(text, W / 2, H * 42 / 100 + F * 5, 0xDBDCDA);
}
static void copyMarked();
static void shootPart();
static int windowAt(int x, int y);
static void pasteInto(Console* c);
static void act(int a) {
    closeMenu();
    if (a >= FILE_ACTS) fileAct(a);
    else if (a == A_FILES) openFolder(HOME_DIR);
    else if (a == A_TERM) newTab();
    else if (a == A_WEB) deskBrowser(nullptr);
    else if (a == A_CODE) openApp(W_CODE);
    else if (a == A_TASKS) taskManager();
    else if (a == A_SETTINGS) openSettings();
    else if (a == A_COPY) copyMarked();
    else if (a == A_PASTE) { if (g_shown) pasteInto(g_shown); }
    else if (a == A_SMALL) minimise(g_front_);
    else if (a == A_LARGE) maximise(g_front_);
    else if (a == A_SHUT) closeWindow(g_front_);
    else if (a == A_FULL) toggleFull();
    else if (a == A_WALL) nextWallpaper();
    else if (a == A_ABOUT) aboutThis();
    else if (a == A_LOCK) lock();
    else if (a == A_RESTART || a == A_OFF) leave(a);
    else if (a == A_RESTARTNOW) restartNow();
    else if (a == A_SLEEP) powerSleep();
    else if (a == A_SHOT) shootPart();
    else if (a == A_OFFNOW) systemOff();
}
static void choose(int i) { if (i != g_menu.pick) { g_menu.pick = i; paint(g_menu.r); } }
static int menuAt(int x, int y) { if (inside(g_menu.r, x, y)) for (int i = 0; i < g_menu.count; i++) if (inside(itemRect(i), x, y)) return g_menu.item[i].flags & M_OFF ? -1 : i; return -1; }
static void menuStep(int by) { for (int i = 0, k = g_menu.pick < 0 && by < 0 ? 0 : g_menu.pick; i < g_menu.count; i++) { k = (k + by + g_menu.count) % g_menu.count; if (!(g_menu.item[k].flags & M_OFF)) { choose(k); return; } } }
static void dockPress(int app) {
    int top = -1;
    if (app == D_FILES) {
        for (int i = 0; i < g_orders; i++) if (g_wins[g_order[i]].kind == W_FILES) top = g_order[i];
        if (top < 0) openFolder(HOME_DIR); else if (top == g_front_) minimise(top); else raise(top);
    } else if (app == D_TERM || app == D_WEB) {
        int win = app == D_WEB ? WEB : TERM;
        if (g_wins[win].open) { if (g_front_ == win) minimise(win); else raise(win); }
        else if (win == WEB) deskBrowser(nullptr);
        else newTab();
    }
    else if (app == D_TASKS || app == D_SETTINGS || app == D_CODE) { Kind k = kindOf(app); if (g_front_ >= TABBED && g_wins[g_front_].kind == k) minimise(g_front_); else openApp(k); }
    else openFolder(TRASH_DIR);
}
