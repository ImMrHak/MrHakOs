// The Wi-Fi panel. Part of desktop.cpp, which includes it.
// ---------------------------------------------------------------------------
// Wi-Fi: a panel under the network name in the bar. The card is driven by a
// task of its own; the panel only shows what that has found.
// ---------------------------------------------------------------------------
struct AirRow { char name[33]; int bars; bool locked, joined; const char* refuse; };
static struct {
    bool on;
    AirRow row[WIRELESS_MAX_APS];
    int rows, pick, top;                // pick: the opened one, -1 none; top: the first that is seen
    char word[64];
    int len;
    bool show;                          // the password in letters
    char note[128];
    bool bad;                           // the note is about a failure
    uint32_t lookedMs;                  // when the list was made
    int hot;
    Rect r;
    // For the task:
    volatile int job;                   // 0: it rests
    volatile bool done;
    char name[33], secret[64];
    const char* why;
} g_air;
enum { AIR_AGAIN = 1, AIR_SHOW, AIR_GO, AIR_ROW = 16 };
static int airSeen() { int n = (g_bar.y - F * 13) * 2 / (F * 5); return n > 7 ? 7 : n < 2 ? 2 : n; } // rows at once
static int airOpens() { return g_air.pick >= 0 && (g_air.row[g_air.pick].joined || !g_air.row[g_air.pick].refuse) ? F * 3 : 0; } // below the opened row
static Rect airRect() {
    int w = F * 23, h = F * 3 + (g_air.rows || !g_air.job ? F / 2 : F * 5 / 2);
    if (g_status.link == L_CABLE || g_status.link == L_PHONE) h += F * 2;
    int n = g_air.rows < airSeen() ? g_air.rows : airSeen();
    h += n * F * 5 / 2;
    h += airOpens();
    if (g_air.note[0]) h += F * 7 / 5 * (width(g_air.note) > w - 2 * F ? 2 : 1);
    if (h > g_bar.y - F) h = g_bar.y - F;
    return {W - w - F / 3, g_bar.y - h - F / 3, w, h};
}
static int airList() { return g_air.r.y + F * 3 + (g_status.link == L_CABLE || g_status.link == L_PHONE ? F * 2 : 0); }
static Rect airRow(int i) { // without what opens below it
    int k = i - g_air.top;
    return {g_air.r.x + F / 2, airList() + k * F * 5 / 2 + (g_air.pick >= g_air.top && g_air.pick < i ? airOpens() : 0), g_air.r.w - F, F * 12 / 5};
}
static Rect airGo() { Rect r = airRow(g_air.pick); int w = width("Disconnect") + F * 3 / 2; return {r.x + r.w - w - F / 2, r.y + F * 5 / 2, w, F * 11 / 5}; }
static Rect airField() { Rect r = airRow(g_air.pick), g = airGo(); return {r.x + F / 2, g.y, g.x - r.x - F, g.h}; }
static Rect airShow() { Rect f = airField(); int w = width("Show") + F; return {f.x + f.w - w, f.y, w, f.h}; }
static Rect airAgain() { int w = width("Look again") + F * 3 / 2; return {g_air.r.x + g_air.r.w - w - F / 2, g_air.r.y + F / 2, w, F * 2}; }
static bool airAsks() { return g_air.pick >= 0 && !g_air.row[g_air.pick].joined && g_air.row[g_air.pick].locked; }
static void paintAir() { // it may have another size now
    Rect old = g_air.r;
    g_air.r = airRect();
    paint(around(withShadow(old), withShadow(g_air.r)));
}
static void airSay(const char* text, bool bad) { copyText(g_air.note, sizeof(g_air.note), text); if (g_air.note[0] >= 'a' && g_air.note[0] <= 'z') g_air.note[0] = static_cast<char>(g_air.note[0] - 32); g_air.bad = bad; }
static void airList(bool keep) { // from the card's last search: each name once, the best ones first
    char had[33] = "";
    if (keep && g_air.pick >= 0) copyText(had, sizeof(had), g_air.row[g_air.pick].name);
    g_air.rows = 0;
    g_air.pick = -1;
    for (uint8_t i = 0; i < g_wireless.apCount(); i++) {
        const AccessPoint* a = g_wireless.ap(i);
        if (!a->ssid[0] || (g_wireless.find(a->ssid) != a && !a->connected)) continue;
        bool twice = false, joined = a->connected && g_wireless.isConnected();
        for (int k = 0; k < g_air.rows; k++) if (strcmp(g_air.row[k].name, a->ssid) == 0) { twice = true; if (joined) g_air.row[k].joined = true; }
        if (twice) continue;
        AirRow& r = g_air.row[g_air.rows++];
        copyText(r.name, sizeof(r.name), a->ssid);
        r.bars = a->rssi >= -55 ? 4 : a->rssi >= -67 ? 3 : a->rssi >= -78 ? 2 : 1;
        r.locked = a->security != SEC_OPEN;
        r.joined = joined;
        r.refuse = a->refuse;
    }
    auto worth = [](const AirRow& r) { return (r.joined ? 100 : 0) + (r.refuse ? 0 : 10) + r.bars; };
    for (int i = 1; i < g_air.rows; i++) for (int k = i; k > 0 && worth(g_air.row[k]) > worth(g_air.row[k - 1]); k--) { AirRow t = g_air.row[k]; g_air.row[k] = g_air.row[k - 1]; g_air.row[k - 1] = t; }
    for (int i = 0; had[0] && i < g_air.rows; i++) if (strcmp(had, g_air.row[i].name) == 0) g_air.pick = i;
    if (g_air.top > g_air.rows - airSeen()) g_air.top = g_air.rows > airSeen() ? g_air.rows - airSeen() : 0;
}
static bool airOpen() { return g_air.on; }
static void airForget() { memset(g_air.word, 0, sizeof(g_air.word)); g_air.len = 0; g_air.show = false; }
static void airTask(void*) {
    g_air.why = wifiDo(g_air.job, g_air.name, g_air.secret);
    memset(g_air.secret, 0, sizeof(g_air.secret));
    g_air.done = true;
}
static void airStart(int job) {
    if (g_air.job) return;
    g_air.name[0] = g_air.secret[0] = '\0';
    if (g_air.pick >= 0) copyText(g_air.name, sizeof(g_air.name), g_air.row[g_air.pick].name);
    if (job == WIFI_JOIN) copyText(g_air.secret, sizeof(g_air.secret), g_air.word);
    char t[96];
    if (job == WIFI_JOIN) formatText(t, sizeof(t), "Connecting to %s...", g_air.name);
    else copyText(t, sizeof(t), job == WIFI_SCAN ? "" : "Disconnecting...");
    airSay(t, false);
    g_air.done = false;
    g_air.job = job;
    if (!taskStart(airTask, nullptr, "wifi", 384u << 10)) { g_air.job = 0; airSay("Not enough memory", true); }
}
static void airDone() { // from the main loop
    if (!g_air.job || !g_air.done) return;
    int job = g_air.job;
    g_air.job = 0;
    g_air.lookedMs = timerMillis() | 1;
    if (g_air.why) airSay(g_air.why, true);
    else if (job == WIFI_JOIN) { char t[96]; formatText(t, sizeof(t), "Connected to %s", g_air.name); airSay(t, false); airForget(); }
    else airSay("", false);
    airList(true);
    if (!g_air.why && job != WIFI_SCAN) g_air.pick = -1;
    if (job == WIFI_SCAN && !g_air.why && !g_air.rows) airSay("No networks in range", false);
    if (g_air.on) paintAir();
    else if (job == WIFI_JOIN && g_air.why && !g_locked) deskSay(g_air.why);
}
static void closeAir() {
    if (!g_air.on) return;
    moving([] { g_air.on = false; airForget(); keysNow(); paint(withShadow(g_air.r)); paint(g_bar); }, 80);
}
static void openAir() {
    g_air.on = true;
    g_air.hot = 0;
    g_air.pick = -1;
    g_air.top = 0;
    if (!g_air.job) {
        airSay("", false);
        if (const char* why = wifiProblem()) { g_air.rows = 0; airSay(why, false); }
        else {
            airList(false);
            if (!g_air.rows || timerMillis() - g_air.lookedMs > 30000) airStart(WIFI_SCAN);
        }
    }
    g_spot = S_NONE;
    keysNow();
    g_air.on = false;
    moving([] { g_air.on = true; keysNow(); g_air.r = airRect(); paint(withShadow(g_air.r)); paint(g_bar); dropsDown(g_air.r); });
}
void ui::showAir() { openAir(); }
static void airPick(int i) {
    if (i == g_air.pick) i = -1;
    g_air.pick = i;
    airForget();
    if (!g_air.job) airSay(i >= 0 && g_air.row[i].refuse && !g_air.row[i].joined ? g_air.row[i].refuse : "", true);
    if (i >= 0) { if (i < g_air.top) g_air.top = i; if (i >= g_air.top + airSeen()) g_air.top = i - airSeen() + 1; }
    paintAir();
}
static bool airCan() { // the button does something
    if (g_air.job || g_air.pick < 0) return false;
    const AirRow& r = g_air.row[g_air.pick];
    return r.joined || (!r.refuse && (!r.locked || g_air.len >= 8 || (!g_air.len && wifiKnown(r.name, nullptr, 0))));
}
static void airPress() {
    if (g_air.pick < 0 || g_air.job) return;
    const AirRow& r = g_air.row[g_air.pick];
    if (airCan()) airStart(r.joined ? WIFI_LEAVE : WIFI_JOIN);
    else if (!r.refuse) airSay("A Wi-Fi password has at least 8 letters", true);
    paintAir();
}
static int airAt(int x, int y) {
    if (!inside(g_air.r, x, y)) return 0;
    if (inside(airAgain(), x, y)) return AIR_AGAIN;
    if (g_air.pick >= g_air.top && airOpens()) {
        if (airAsks() && inside(airShow(), x, y)) return AIR_SHOW;
        if (inside(airGo(), x, y)) return AIR_GO;
    }
    for (int i = g_air.top; i < g_air.rows && i < g_air.top + airSeen(); i++) if (inside(airRow(i), x, y)) return AIR_ROW + i;
    return 0;
}
static void airClick(int x, int y) {
    int at = airAt(x, y);
    if (at == AIR_AGAIN) { if (!g_air.job && !wifiProblem()) { airStart(WIFI_SCAN); paintAir(); } }
    else if (at == AIR_SHOW) { g_air.show = !g_air.show; paintAir(); }
    else if (at == AIR_GO) airPress();
    else if (at >= AIR_ROW) airPick(at - AIR_ROW);
}
static void airKey(char k) {
    uint8_t u = static_cast<uint8_t>(k);
    if (k == 27) { closeAir(); return; }
    if ((k == KEY_DOWN || k == '\t') && g_air.rows) { airPick((g_air.pick + 1) % g_air.rows); return; }
    if (k == KEY_UP && g_air.rows) { airPick(g_air.pick > 0 ? g_air.pick - 1 : g_air.rows - 1); return; }
    if (k == '\n') { airPress(); return; }
    if (!airAsks()) return;
    if (k == '\b') { if (g_air.len) g_air.word[--g_air.len] = '\0'; }
    else if (u >= ' ' && u < 0x7F && g_air.len + 1 < static_cast<int>(sizeof(g_air.word))) { g_air.word[g_air.len++] = k; g_air.word[g_air.len] = '\0'; }
    else return;
    paint(airRow(g_air.pick).y ? Rect{g_air.r.x, airField().y - U, g_air.r.w, airField().h + 2 * U} : g_air.r);
}
static void airWheel(int by) {
    int most = g_air.rows - airSeen(), t = g_air.top - by;
    if (t > most) t = most;
    if (t < 0) t = 0;
    if (t == g_air.top) return;
    g_air.top = t;
    if (g_air.pick >= 0 && (g_air.pick < t || g_air.pick >= t + airSeen())) { g_air.pick = -1; airForget(); }
    paintAir();
}
// Letters or dots, and the end of them when it is long. Returns where the next one goes.
static int drawSecret(int x, const Rect& f, int limit, const char* word, int len, bool show) {
    if (show) { while (*word && width(word) > limit - x) word++; return say(x, baseIn(f.y, f.h), word, STRONG); }
    int gap = F * 6 / 10, dot = F * 4 / 10, most = (limit - x) / gap, n = len < most ? len : most;
    for (int i = 0; i < n; i++, x += gap) box(x, f.y + (f.h - dot) / 2, dot, dot, dot / 2, STRONG);
    return x;
}
static void padlock(int cx, int cy, uint32_t rgb) {
    int s = F / 3;
    ring(cx, cy - s / 2, s * 3 / 2, 3 * U, rgb, rgb, 768, 1024);
    ring(cx, cy - s / 2, s * 3 / 2, 3 * U, rgb, rgb, 0, 256);
    box(cx - s, cy - s / 3, 2 * s, s * 3 / 2, 2 * U, rgb);
}
static void drawAir() {
    const Rect& p = g_air.r;
    if (!seen(withShadow(p))) return;
    shadow(p);
    panel(p, 9 * U, PANEL);
    int x = p.x + F, right = p.x + p.w - F;
    say(x, baseIn(p.y + F / 2, F * 2), "Wi-Fi", STRONG, 1 << 20, BOLD);
    Rect again = airAgain();
    bool looking = g_air.job == WIFI_SCAN;
    if (!wifiProblem()) {
        if (g_air.hot == AIR_AGAIN && !g_air.job) box(again, 10 * U, HOT);
        center(looking ? "Looking..." : "Look again", again.x + again.w / 2, baseIn(again.y, again.h), looking ? SOFT : ACCENT);
    }
    V->fill(p.x + U, p.y + F * 14 / 5, p.w - 2 * U, U, LINE);
    if (g_status.link == L_CABLE || g_status.link == L_PHONE) {
        int y = p.y + F * 3;
        linkIcon(x + F / 2, y + F, g_status.link, GREEN);
        say(x + F * 2, baseIn(y, F * 2), g_status.link == L_CABLE ? "Connected by cable" : "Connected through a phone", TEXT);
    }
    for (int i = g_air.top; i < g_air.rows && i < g_air.top + airSeen(); i++) {
        const AirRow& r = g_air.row[i];
        Rect b = airRow(i);
        bool open = i == g_air.pick;
        if (open) box(b.x, b.y, b.w, b.h + airOpens(), 8 * U, HOT);
        else if (g_air.hot == AIR_ROW + i) box(b, 8 * U, HOT);
        for (int k = 0; k < 4; k++) { int h = F * (k + 2) / 5; V->fill(b.x + F / 2 + k * F * 2 / 5, b.y + b.h / 2 + F / 2 - h, F / 4, h, k < r.bars ? r.refuse ? SOFT : ACCENT : KNOB); }
        int base = baseIn(b.y, b.h), end = b.x + b.w - F / 2;
        if (r.locked) { padlock(end - F / 2, b.y + b.h / 2, SOFT); end -= F * 3 / 2; }
        if (r.joined) { end -= width("Connected"); say(end, base, "Connected", GREEN); end -= F / 2; }
        else if (g_air.job == WIFI_JOIN && !g_air.done && strcmp(g_air.name, r.name) == 0) { end -= width("Connecting"); say(end, base, "Connecting", SOFT); end -= F / 2; }
        sayIn(b.x + F * 13 / 5, base, r.name, r.refuse ? SOFT : STRONG, end - b.x - F * 13 / 5);
        if (!open) continue;
        Rect go = airGo(), f = airField();
        bool can = airCan();
        if (airAsks() && !r.refuse) {
            box(f, 8 * U, EDGE);
            box(f.x + U, f.y + U, f.w - 2 * U, f.h - 2 * U, 9 * U, FIELD);
            Rect s = airShow();
            int tx = f.x + F * 2 / 3;
            if (g_air.len) tx = drawSecret(tx, f, s.x - F / 3, g_air.word, g_air.len, g_air.show); else say(tx, baseIn(f.y, f.h), "Password", SOFT);
            V->fill(tx + U, f.y + f.h / 4, U, f.h / 2, ACCENT);
            center(g_air.show ? "Hide" : "Show", s.x + s.w / 2, baseIn(s.y, s.h), g_air.hot == AIR_SHOW ? STRONG : SOFT);
        }
        if (r.joined || !r.refuse) {
            box(go, 8 * U, !can ? LINE : r.joined ? 0x5C6468 : g_air.hot == AIR_GO ? PICK_HOT : PICK);
            center(r.joined ? "Disconnect" : "Connect", go.x + go.w / 2, baseIn(go.y, go.h), can ? WHITE : SOFT);
        }
    }
    if (g_air.top + airSeen() < g_air.rows || g_air.top) { // there is more
        int all = airSeen() * F * 5 / 2, size = all * airSeen() / g_air.rows;
        box(p.x + p.w - 6 * U, airList() + all * g_air.top / g_air.rows, 3 * U, size, U, KNOB);
    }
    if (looking && !g_air.rows) say(x, baseIn(p.y + p.h - F * 5 / 2, F * 2), "Looking for networks...", SOFT);
    if (g_air.note[0]) { // on two lines when it is long
        uint32_t ink = g_air.bad ? RED : TEXT;
        char t[128];
        copyText(t, sizeof(t), g_air.note);
        int base = p.y + p.h - F * 4 / 5;
        char* cut = nullptr;
        if (width(t) > right - x) for (char* q = t; *q; q++) if (*q == ' ') { *q = '\0'; bool fits = width(t) <= right - x; *q = ' '; if (fits) cut = q; else break; }
        if (cut) { *cut = '\0'; say(x, base - F * 7 / 5, t, ink); sayIn(x, base, cut + 1, ink, right - x); }
        else sayIn(x, base, t, ink, right - x);
    }
}
