// How the login screen and the first set-up look. Part of desktop.cpp, which includes it.
// ---------------------------------------------------------------------------
// Login screen
// ---------------------------------------------------------------------------
static char g_word[65], g_message[48];
static int g_wordLen = 0;
static bool g_show = false, g_caps = false; // the password in letters; Caps Lock was on when last drawn
static uint32_t g_loginMs = 0, g_shakeMs = 0; // since when it slides in, and shakes; 0: it rests
static bool g_setup = true;            // the first time: a name can be chosen
static char g_name[25];
static int g_nameLen = 0;
static bool g_onWord = false;           // the password gets the letters, not the name
static bool g_wantKeep = false, g_onBox = false; // the box "Keep my files" is ticked; it gets the keys
// Work with the encrypted storage, in a task of its own while the desktop goes on.
enum KeepJob : uint8_t { KJ_NONE, KJ_OPEN, KJ_MAKE, KJ_RESTART, KJ_OFF };
static struct { KeepJob job; volatile bool done; const char* why; char word[65]; } g_store;
static void storeStart(KeepJob job);
// A panel at the left edge, from top to bottom; the clock stands on the background beside it.
static Rect loginCard() { int w = F * 24; return {0, 0, W < F * 40 ? W : w, H}; }
static int loginPad() { return F * 3; }
static int loginTop() { return H < F * 42 ? F * 7 / 2 : H * 30 / 100; }
static Rect loginLine(int down, int h) { return {loginPad(), loginTop() + down, loginCard().w - 2 * loginPad(), h}; }
static Rect loginField() { return loginLine(F * 21 / 2, F * 12 / 5); }
static Rect setupName() { return loginLine(F * 21 / 2, F * 12 / 5); }
static Rect setupWord() { return loginLine(F * 27 / 2, F * 12 / 5); }
static bool keepRoom() { return g_keep == KEEP_ROOM || g_store.job == KJ_MAKE; }
static Rect setupKeep() { return loginLine(F * 33 / 2, F * 2); }
static Rect setupGo() { Rect f = loginLine(keepRoom() ? F * 39 / 2 : F * 17, F * 12 / 5); f.w = F * 7; return f; }
static Rect setupSkip() { Rect f = setupGo(); f.x += f.w + F / 2; f.w = F * 5; return f; }
static Rect loginGo() { Rect f = loginField(); int s = f.h - 6 * U; return {f.x + f.w - s - 3 * U, f.y + 3 * U, s, s}; }
static Rect loginEye() { Rect g = loginGo(); return {g.x - g.w, g.y, g.w, g.h}; }
static Rect loginPower(int k) { return {loginPad() - F / 2 + k * F * 8, H - F * 7, F * 15 / 2, F * 2}; }
static Rect loginBand() { Rect c = loginCard(); if (c.w < W) c.w += 24 * U; return c; } // with its shadow
static void typeHere(const Rect& f, bool here, bool wrong) { box(f, 8 * U, wrong ? RED : here ? ACCENT : EDGE); box(f.x + U, f.y + U, f.w - 2 * U, f.h - 2 * U, 7 * U, FIELD); }
static int dots(int x, const Rect& f, int limit, int n) {
    int gap = F * 6 / 10, dot = F * 4 / 10, most = (limit - x) / gap;
    for (int i = 0; i < n && i < most; i++, x += gap) box(x, f.y + (f.h - dot) / 2, dot, dot, dot / 2, STRONG);
    return x;
}
static void action(const Rect& r, const char* text, bool can, bool hot) { box(r, 8 * U, !can ? HOT : hot ? PICK_HOT : PICK); center(text, r.x + r.w / 2, baseIn(r.y, r.h), can ? WHITE : FAINT); }
static Rect installLink();
static void drawSetup(int left, int shake) {
    for (int k = 0; k < 2; k++) {
        Rect f = k ? setupWord() : setupName();
        f.x += left + shake;
        bool here = g_onWord == (k == 1) && !g_onBox;
        typeHere(f, here, here && g_shakeMs && g_message[0]);
        int x = f.x + F * 3 / 4, limit = f.x + f.w - F, n = k ? g_wordLen : g_nameLen;
        if (!n) say(x, baseIn(f.y, f.h), k ? "Password, if you want one" : "Your name", SOFT);
        else if (k) x = dots(x, f, limit, n);
        else { const char* p = g_name; while (*p && width(p) > limit - x) p++; x = say(x, baseIn(f.y, f.h), p, STRONG); }
        if (here && !g_loginMs) V->fill(x + U, f.y + f.h / 4, U, f.h / 2, ACCENT);
    }
    Rect g = setupGo(), k = setupSkip();
    g.x += left; k.x += left;
    if (keepRoom()) {
        Rect b = setupKeep();
        b.x += left;
        const int s = F * 6 / 5, y = b.y + (b.h - s) / 2;
        box(b.x, y, s, s, 7 * U, g_onBox ? STRONG : g_wantKeep ? ACCENT : g_spot == S_KEEP ? SOFT : EDGE);
        if (g_onBox && g_wantKeep) box(b.x + 2 * U, y + 2 * U, s - 4 * U, s - 4 * U, 2 * U, ACCENT);
        if (!g_wantKeep) box(b.x + U, y + U, s - 2 * U, s - 2 * U, 2 * U, FIELD);
        else for (int i = 0; i < s / 2; i++) { const int d = i < s / 6 ? s / 6 - i : i - s / 6; V->fill(b.x + s / 4 + i, y + s * 2 / 3 - d, U, 3 * U, WHITE); }
        sayIn(b.x + s + F * 2 / 3, baseIn(b.y, b.h), g_bootedDisk ? "Keep my files on this disk, encrypted" : "Keep my files on this stick, encrypted", TEXT, b.w - s - F * 2 / 3);
    }
    action(g, "Start", g_nameLen > 0 && !g_store.job, g_spot == S_GO);
    if (g_spot == S_SKIP) box(k, 8 * U, HOT);
    center("Skip", k.x + k.w / 2, baseIn(k.y, k.h), g_spot == S_SKIP ? STRONG : SOFT);
    if (g_bootedDisk || g_message[0]) return;
    Rect q = installLink();
    q.x += left;
    if (g_spot == S_INSTALL) box(q, 8 * U, HOT);
    say(q.x + F * 3 / 4, baseIn(q.y, q.h), "Install on this computer...", g_spot == S_INSTALL ? STRONG : ACCENT);
}
// Instead of the name: putting the system on a hard disk (install.cpp does the work).
enum Setup : uint8_t { ST_NAME, ST_LOOKS, ST_DISKS, ST_SURE, ST_WORKS, ST_UNLOCK };
static Setup g_step = ST_NAME;
static const int SHOWN_DISKS = 6;
static DiskChoice g_disks[SHOWN_DISKS];
static int g_diskCount = 0, g_diskPick = -1, g_partSeen = -1;
static bool g_disksHidden = false;
static InstallState g_stateSeen = IN_REST;
static char g_eraseWord[8];
static Rect diskRow(int i) { return loginLine(F * 6 + i * (F * 3 + 4 * U), F * 3); }
static Rect sureField() { return loginLine(F * 14, F * 12 / 5); }
static Rect sureGo() { Rect f = loginLine(F * 35 / 2, F * 12 / 5); f.w = F * 9; return f; }
static Rect sureBack() { Rect f = sureGo(); f.x += f.w + F / 2; f.w = F * 5; return f; }
static Rect disksBack() { Rect f = loginLine(F * 7 + (g_diskCount ? g_diskCount : 2) * (F * 3 + 4 * U), F * 12 / 5); f.w = F * 5; return f; }
static Rect installLink() { Rect f = setupGo(); f.y += F * 7 / 2; f.w = F * 14; return f; }
static bool eraseTyped() { return !strcmp(g_eraseWord, "ERASE"); }
static void looksTask(void*) {
    bool hidden = false;
    static DiskChoice found[MAX_DRIVES];
    const int n = installDisks(found, MAX_DRIVES, &hidden);
    g_diskCount = 0;
    for (int i = 0; i < n && g_diskCount < SHOWN_DISKS; i++) if (found[i].can && !(found[i].usb && found[i].holds[0])) g_disks[g_diskCount++] = found[i]; // not the stick it came from
    g_disksHidden = hidden;
    if (g_step == ST_LOOKS) { g_step = ST_DISKS; if (g_locked) paint(loginBand()); }
}
static void stepTo(Setup to) {
    g_step = to;
    g_message[0] = '\0';
    g_eraseWord[0] = '\0';
    if (to == ST_LOOKS && !taskStart(looksTask, nullptr, "disks", 128u << 10)) g_step = ST_NAME;
    paint(loginBand());
}
static void plain(const Rect& r, const char* text, bool hot) { if (hot) box(r, 8 * U, HOT); center(text, r.x + r.w / 2, baseIn(r.y, r.h), hot ? STRONG : SOFT); }
static int words(int x, int y, const char* t, uint32_t ink, int room) { // over as many lines as it needs; returns the next
    char line[160];
    while (*t) {
        size_t n = 0, last = 0;
        for (size_t i = 0; ; i++) {
            if (t[i] && t[i] != ' ') { if (i + 1 >= sizeof(line)) break; continue; }
            memcpy(line, t, i); line[i] = '\0';
            if (width(line) > room && last) break;
            last = n = i;
            if (!t[i]) break;
        }
        if (!n) n = strlen(t) < sizeof(line) - 1 ? strlen(t) : sizeof(line) - 1;
        memcpy(line, t, n); line[n] = '\0';
        say(x, y, line, ink);
        t += n;
        while (*t == ' ') t++;
        y += F * 3 / 2;
    }
    return y;
}
static void drawUnlock(int left, int shake) {
    const int x = loginPad() + left, top = loginTop(), room = loginCard().w - 2 * loginPad();
    say(x - U, top + F * 5 / 2, "Your files", STRONG, 1 << 20, LARGE);
    char t[160];
    formatText(t, sizeof(t), "They are on %s, encrypted. The password opens them.", keepFacts().where);
    words(x, top + F * 9 / 2, t, SOFT, room);
    if (g_store.job) {
        say(x, top + F * 14, g_keepPart ? "Bringing everything back..." : "Checking...", TEXT);
        const Rect b = {x, top + F * 15, room, F / 2};
        box(b, b.h / 2, HOT);
        box(b.x, b.y, b.w * g_keepPart / 1000 > b.h ? b.w * g_keepPart / 1000 : b.h, b.h, b.h / 2, ACCENT);
        return;
    }
    Rect f = sureField(), g = sureGo(), k = sureBack();
    f.x += left + shake; g.x += left; k.x += left; k.w = F * 9;
    typeHere(f, true, g_message[0] && g_shakeMs);
    int at = f.x + F * 3 / 4;
    if (g_wordLen) at = dots(at, f, f.x + f.w - F, g_wordLen); else say(at, baseIn(f.y, f.h), "Password", SOFT);
    V->fill(at + U, f.y + f.h / 4, U, f.h / 2, ACCENT);
    action(g, "Open", g_wordLen > 0, g_spot == S_GO);
    plain(k, "Go on without", g_spot == S_BACK);
    words(x, g.y + g.h + F * 2, g_message[0] ? g_message : g_caps ? "Caps Lock is on" : "", g_message[0] ? RED : AMBER, room);
}
static void drawInstall(int left, int shake) {
    const int x = loginPad() + left, top = loginTop(), room = loginCard().w - 2 * loginPad();
    logo(x + F * 3 / 2, top - F, F * 3, ACCENT);
    if (g_step == ST_UNLOCK) { drawUnlock(left, shake); return; }
    say(x - U, top + F * 5 / 2, "Install MrHakOS", STRONG, 1 << 20, LARGE);
    auto moved = [&](Rect q) { q.x += left; return q; };
    if (g_step == ST_LOOKS) { say(x, top + F * 5, "Looking for the disks...", SOFT); return; }
    if (g_step == ST_DISKS) {
        say(x, top + F * 9 / 2, g_diskCount ? "Choose the disk to use." : "", SOFT);
        if (!g_diskCount) words(x, top + F * 5, g_disksHidden ? "The disks of this computer are managed by Intel RST or RAID. Set the storage mode to AHCI in its firmware setup." : "No disk was found that can be used.", TEXT, room);
        for (int i = 0; i < g_diskCount; i++) {
            const Rect q = moved(diskRow(i));
            box(q, 8 * U, g_spot == S_DISK + i ? PICK : EDGE);
            box(q.x + U, q.y + U, q.w - 2 * U, q.h - 2 * U, 7 * U, g_spot == S_DISK + i ? HOT : FIELD);
            sayIn(q.x + F, q.y + F * 5 / 4, g_disks[i].model, STRONG, q.w - 2 * F);
            char t[80];
            formatText(t, sizeof(t), "%s \xC2\xB7 %s%s%s", g_disks[i].size, g_disks[i].usb ? "USB" : "inside this computer", g_disks[i].holds[0] ? " \xC2\xB7 " : "", g_disks[i].holds);
            sayIn(q.x + F, q.y + F * 5 / 2, t, SOFT, q.w - 2 * F);
        }
        plain(moved(disksBack()), "Back", g_spot == S_BACK);
        return;
    }
    if (g_step == ST_SURE) {
        const DiskChoice& d = g_disks[g_diskPick];
        char t[200];
        formatText(t, sizeof(t), "Everything on %s (%s) will be erased: other systems and all files.", d.model, d.size);
        int y = words(x, top + F * 9 / 2, t, AMBER, room);
        words(x, y + F / 2, "Only the system goes there. What you do later is forgotten, unless you choose at its first start to keep your files.", SOFT, room);
        Rect f = sureField();
        f.x += left + shake;
        typeHere(f, true, false);
        int at = f.x + F * 3 / 4;
        at = say(at, baseIn(f.y, f.h), g_eraseWord[0] ? g_eraseWord : "Type ERASE to go on", g_eraseWord[0] ? STRONG : SOFT);
        if (g_eraseWord[0]) V->fill(at + U, f.y + f.h / 4, U, f.h / 2, ACCENT);
        const Rect g = moved(sureGo());
        box(g, 8 * U, !eraseTyped() ? HOT : g_spot == S_GO ? RED_HOT : RED);
        center("Erase and install", g.x + g.w / 2, baseIn(g.y, g.h), eraseTyped() ? WHITE : FAINT);
        plain(moved(sureBack()), "Back", g_spot == S_BACK);
        return;
    }
    const InstallState now = g_install.state;
    int y = words(x, top + F * 5, g_install.text, now == IN_FAILED ? RED : TEXT, room);
    if (now == IN_WORKS) {
        const Rect b = {x, y + F / 2, room, F / 2};
        box(b, b.h / 2, HOT);
        box(b.x, b.y, b.w * g_install.part / 1000 > b.h ? b.w * g_install.part / 1000 : b.h, b.h, b.h / 2, ACCENT);
        words(x, b.y + F * 5 / 2, "Do not switch the computer off.", SOFT, room);
    } else {
        if (now == IN_DONE) action(moved(sureGo()), "Restart", true, g_spot == S_GO);
        plain(moved(now == IN_DONE ? sureBack() : sureGo()), now == IN_DONE ? "Later" : "Back", g_spot == S_BACK);
    }
}
static void drawLogin() {
    int64_t now = clockLocal(clockUnixTime());
    int t = g_loginMs ? static_cast<int>(timerMillis() - g_loginMs) : 10000, a = ease(t - 120, 420);
    DateTime d = {};
    if (now) d = splitTime(now);
    const Rect c = loginCard();
    if (now && W > c.w + F * 24 && H >= 480) {
        char s[40];
        int x = c.w + F * 3, y = H - F * 6;
        formatText(s, sizeof(s), "%02d:%02d", d.hour, d.minute);
        say(x + U, y + 2 * U, s, 0, 1 << 20, CLOCK, 80 * a / 255);
        say(x, y, s, WHITE, 1 << 20, CLOCK, a);
        formatText(s, sizeof(s), "%s, %d %s", WEEKDAYS[d.weekday], d.day, MONTHS[d.month - 1]);
        say(x + F / 3 + U, y + F * 3 + U, s, 0, 1 << 20, LARGE, 80 * a / 255);
        say(x + F / 3, y + F * 3, s, WHITE, 1 << 20, LARGE, a);
    }
    const int left = (a - 255) * c.w / 255, x = loginPad() + left, top = loginTop();
    if (left <= -c.w) return;
    if (c.w == W) V->fill(left, 0, c.w, H, SIDE);
    else { const Rect card = {left + F * 2 / 3, F * 2 / 3, c.w - F * 2 / 3, H - F * 4 / 3}; shadow(card); panel(card, 18 * U, SIDE); }
    int shake = 0;
    if (g_shakeMs) { int q = static_cast<int>(timerMillis() - g_shakeMs); if (q < 420) shake = sine(q * 1024 / 105) * F / 1024 * (420 - q) / 840; }
    logo(x + F, F * 5 / 2, F * 2, ACCENT);
    say(x + F * 5 / 2, baseIn(F * 3 / 2, F * 2), "MrHakOS", STRONG, 1 << 20, BOLD);
    if (g_setup && g_step != ST_NAME) drawInstall(left, shake); else {
    // Who it is: the first letter of the name on a plain square.
    const int s = F * 7 / 2;
    char first[2] = {g_setup && g_nameLen ? g_name[0] : userShown()[0], '\0'};
    if (first[0] >= 'a' && first[0] <= 'z') first[0] = static_cast<char>(first[0] - 32);
    box(x, top, s, s, 8 * U, PICK);
    if (g_setup && !g_nameLen) glyph(G_USER, x + s / 5, top + s / 5, s * 3 / 5, WHITE); else center(first, x + s / 2, top + s / 2 + 9 * U, WHITE, LARGE);
    const char* hello = g_setup || !now ? "Welcome" : d.hour < 5 ? "Good night" : d.hour < 12 ? "Good morning" : d.hour < 18 ? "Good afternoon" : "Good evening";
    say(x - U, top + F * 13 / 2, hello, STRONG, 1 << 20, LARGE);
    sayIn(x, top + F * 17 / 2, g_setup ? "Choose a name for now, or skip" : userShown(), SOFT, c.w - 2 * loginPad());
    int below = 0;
    if (g_setup) { drawSetup(left, shake); below = setupGo().y + setupGo().h; }
    else {
        Rect f = loginField();
        f.x += left + shake;
        below = f.y + f.h;
        if (userHasPassword(DEFAULT_USER)) {
            typeHere(f, true, g_message[0] && g_shakeMs);
            Rect e = loginEye(), g = loginGo();
            e.x += left + shake; g.x += left + shake;
            int at = f.x + F * 3 / 4, limit = e.x - F / 3, base = baseIn(f.y, f.h);
            if (!g_wordLen) say(at, base, "Password", SOFT);
            else if (g_show) { const char* p = g_word; while (*p && width(p) > limit - at) p++; at = say(at, base, p, STRONG); } // the end of it, when it is long
            else at = dots(at, f, limit, g_wordLen);
            if (!g_loginMs) V->fill(at + U, f.y + f.h / 4, U, f.h / 2, ACCENT);
            if (g_wordLen) {
                uint32_t ink = g_spot == S_EYE ? STRONG : SOFT;
                int ex = e.x + e.w / 2, ey = e.y + e.h / 2, r = F * 2 / 5;
                for (int i = -r; i <= r; i++) { int h = r / 2 - i * i / (2 * r) + 1; V->fill(ex + i, ey - h, 1, U + (U > 1), ink); V->fill(ex + i, ey + h, 1, U + (U > 1), ink); }
                box(ex - r / 3, ey - r / 3, r * 2 / 3 + 1, r * 2 / 3 + 1, r / 3, ink);
                if (g_show) for (int i = -r; i <= r; i++) V->fill(ex + i, ey - i, 2 * U, U, ink);
            }
            box(g, 7 * U, g_spot == S_GO ? PICK_HOT : PICK);
            int gx = g.x + g.w / 2, gy = g.y + g.h / 2, r = F / 3;
            V->fill(gx - r, gy - U / 2, 2 * r, 2 * U, WHITE);
            for (int i = 0; i <= r; i++) { V->fill(gx + r - i, gy - i, 2 * U, 2 * U, WHITE); V->fill(gx + r - i, gy + i, 2 * U, 2 * U, WHITE); }
        } else action(f, "Log in", true, g_spot == S_GO);
    }
    const char* say2 = g_message[0] ? g_message : !g_setup && g_caps && userHasPassword(DEFAULT_USER) ? "Caps Lock is on" : "";
    sayIn(x, below + F * 2, say2, g_message[0] ? g_shakeMs ? RED : TEXT : AMBER, c.w - 2 * loginPad());
    }
    // Below: the switches, and what works.
    static const char* const SWITCH[2] = {"Restart", "Switch off"};
    for (int k = 0; k < 2; k++) {
        Rect b = loginPower(k);
        b.x += left;
        bool hot = g_spot == S_AGAIN + k;
        if (hot) box(b, 8 * U, HOT);
        int bx = b.x + F, ey = b.y + b.h / 2;
        uint32_t ink = hot ? k ? RED : STRONG : TEXT;
        if (k) powerIcon(bx, ey, F * 4 / 5, ink);
        else { ring(bx, ey, F * 4 / 5, 3 * U, ink, ink, 150, 1024); for (int i = 0; i <= F / 5; i++) V->fill(bx + i, ey - F * 2 / 5 - (F / 5 - i), U, 2 * (F / 5 - i) + 1, ink); }
        say(bx + F, baseIn(b.y, b.h), SWITCH[k], ink);
    }
    V->fill(x, H - F * 9 / 2, c.w - 2 * loginPad(), U, LINE);
    int by = H - F * 5 / 2, lx = x + F / 2;
    linkIcon(lx, by, g_status.link, SOFT);
    lx = say(lx + F, baseIn(by - F, 2 * F), g_status.net, SOFT) + F * 3 / 2;
    if (g_status.volume > -2) speakerIcon(lx, by, g_status.volume, SOFT);
}
