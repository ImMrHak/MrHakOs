// The dock and the tray. Part of desktop.cpp, which includes it.
// ---------------------------------------------------------------------------
// The bar at the bottom: the menu, the programs, and what is going on
// ---------------------------------------------------------------------------
enum Link { L_NONE, L_CABLE, L_WIFI, L_PHONE };
struct Status { char clock[40], net[40], tor[16]; Link link; int volume, cell; bool plugged; }; // volume: -1 muted, -2 no sound at all; cell: percent, -1 unknown, -2 no battery
static Rect g_meters, g_loud, g_netAt, g_cell, g_clockAt;
static bool g_slideCell = false;       // the panel under the bar shows the battery, not the sound
static Status g_status;
struct Menu { MenuItem item[12]; int count, pick; Rect r; bool on; bool main; };
static Menu g_menu;
// Lists that open over everything: the search, what was copied, and the notices with a calendar.
enum { PANE_SEEK, PANE_CLIPS, PANE_NEWS };
static struct { bool on; int kind, pick, count; Rect r; char text[64]; int len; } g_pane;
static bool g_newsFresh = false;

static void readStatus(Status& s) {
    memset(&s, 0, sizeof(s));
    int64_t now = clockLocal(clockUnixTime());
    if (now) {
        DateTime t = splitTime(now);
        formatText(s.clock, sizeof(s.clock), "%.3s %d %.3s  %02d:%02d", WEEKDAYS[t.weekday], t.day, MONTHS[t.month - 1], t.hour, t.minute);
    }
    const NetworkInfo& i = g_net->getInfo();
    s.link = !i.ready || !(i.linkUp || i.wifi || i.usb) ? L_NONE : i.wifi ? L_WIFI : i.usb ? L_PHONE : L_CABLE;
    const char* name = s.link == L_NONE ? "Offline" : !i.ipAddress ? "Connecting" : s.link == L_PHONE ? "USB" : s.link == L_CABLE ? "Online" : "Wi-Fi";
    if (s.link == L_WIFI && i.ipAddress) for (uint8_t k = 0; k < g_wireless.apCount(); k++) if (g_wireless.ap(k)->connected) name = g_wireless.ap(k)->ssid;
    copyText(s.net, sizeof(s.net), name);
    s.volume = !soundHere() ? -2 : g_mute ? -1 : g_volume;
    if (torModeOn()) copyText(s.tor, sizeof(s.tor), torModeReady() ? "Tor" : "Tor ...");
    s.cell = g_power.battery ? g_power.percent : -2;
    s.plugged = g_power.battery && g_power.plugged;
}
static void cellIcon(int cx, int cy, int percent, bool plugged, uint32_t rgb) { // a battery lying down
    const int w = F * 6 / 5, h = F * 7 / 10, x = cx - w / 2, y = cy - h / 2, room = w - 6 * U;
    box(x, y, w, h, 2 * U, rgb);
    box(x + U * 3 / 2, y + U * 3 / 2, w - 3 * U, h - 3 * U, U, g_locked ? SIDE : BAR);
    V->fill(x + w, cy - h / 5, 2 * U, h * 2 / 5, rgb);
    const int full = percent < 0 ? 0 : room * percent / 100;
    if (full > 0) V->fill(x + 3 * U, y + 3 * U, full, h - 6 * U, percent <= 15 && !plugged ? RED : plugged ? ACCENT : rgb);
    if (percent < 0) V->fill(cx - 2 * U, cy - U / 2, 4 * U, U, rgb);
}
static void speakerIcon(int cx, int cy, int volume, uint32_t rgb) {
    int s = F / 3;
    V->fill(cx - s - U, cy - s / 2, s, s, rgb);
    for (int i = 0; i < s; i++) V->fill(cx - U + i - s / 3, cy - s / 2 - i * 2 / 3, 1, s + 2 * (i * 2 / 3), rgb);
    int x = cx + s;
    if (volume < 0) { for (int i = -s / 2; i <= s / 2; i++) { V->fill(x + i, cy + i, 2 * U, U, RED); V->fill(x + i, cy - i, 2 * U, U, RED); } return; }
    if (volume > 0) V->fill(x - U, cy - s / 3, U * 3 / 2, s * 2 / 3, rgb);
    if (volume > 33) V->fill(x + 2 * U, cy - s * 2 / 3, U * 3 / 2, s * 4 / 3, rgb);
    if (volume > 66) V->fill(x + 5 * U, cy - s, U * 3 / 2, 2 * s, rgb);
}
static void linkIcon(int cx, int cy, Link link, uint32_t rgb) {
    int s = F / 2;
    if (link == L_WIFI) {
        cy += s * 3 / 4;
        for (int k = 1; k <= 3; k++) ring(cx, cy, k * s, 3 * U, rgb, rgb, 900, 124);
        ring(cx, cy, U, 2 * U, rgb, rgb);
    } else if (link == L_PHONE) {
        box(cx - s / 2 - U, cy - s, s + 2 * U, 2 * s, 2 * U, rgb);
        box(cx - s / 2, cy - s + 2 * U, s, 2 * s - 5 * U, U, g_locked ? SIDE : BAR);
    } else if (link == L_CABLE) { // a globe
        ring(cx, cy, 2 * s, 3 * U, rgb, rgb);
        V->fill(cx - s, cy, 2 * s, U, rgb);
        ring(cx - s / 2 - U, cy, 2 * s, 2 * U, rgb, rgb, 160, 352);
        ring(cx + s / 2 + U, cy, 2 * s, 2 * U, rgb, rgb, 672, 864);
    } else { ring(cx, cy, 2 * s, 3 * U, rgb, rgb); V->fill(cx - s / 2, cy, s, 2 * U, rgb); }
}
// Processor and memory, as two small gauges.
static void drawMeters() {
    if (!g_meters.w || !g_load.count) return;
    int now = g_load.at(0), one = (g_meters.w - F / 2) / 2, cy = g_meters.y + g_meters.h / 2, thick = 4 * U;
    const int value[2] = {g_load.cpu[now], g_load.memory[now]};
    static const char* const NAME[2] = {"CPU", "RAM"};
    for (int i = 0; i < 2; i++) {
        int x = say(g_meters.x + F / 2 + i * one, baseIn(g_meters.y, g_meters.h), NAME[i], g_spot == S_METERS ? STRONG : SOFT) + F * 2 / 5, w = F * 5 / 3, full = w * value[i] / 1000;
        box(x, cy - thick / 2, w, thick, thick / 2, STRONG, 15, 52);
        if (value[i] && full < thick) full = thick;
        box(x, cy - thick / 2, full, thick, thick / 2, value[i] > 850 ? RED : ACCENT);
    }
}
static bool airOpen();
static bool slideOpen();
enum App { D_FILES, D_TERM, D_WEB, D_CODE, D_TASKS, D_SETTINGS, D_TRASH, APPS };
static const struct { const char* name; Icon icon; } DOCK[APPS] = {{"Files", I_FOLDER}, {"Terminal", I_TERM}, {"Browser", I_WEB}, {"MrHakEditor", I_EDIT}, {"Task manager", I_TASKS}, {"Settings", I_TOOLS}, {"Trash", I_TRASH}};
// The bar is a strip of the wallpaper with two things floating on it: the dock in the middle,
// and on the right a tray with what one wants to know at a glance.
static Rect g_tray, g_powerAt;
static bool g_trayMoved = false;       // it has another width, and with it perhaps the dock another place
static Rect floating() { return {0, g_bar.y + F / 8, W, F * 3}; } // where both of them stand; the rest is air
static int dockSlot() { return F * 3 + F / 5; }
static int dockLeft() { // in the middle, unless the tray needs the room
    const int all = dockSlot() * (APPS + 1) + F / 2, middle = (W - all) / 2, most = g_tray.w ? g_tray.x - F / 2 - all : middle;
    return middle < most ? middle : most < F / 3 ? F / 3 : most;
}
static Rect menuSlot() { const Rect p = floating(); return {dockLeft() + F / 4, p.y, dockSlot(), p.h}; } // the sign of the system
static Rect dockItem(int i) { Rect c = menuSlot(); c.x += (i + 1) * c.w; return c; }
static Rect dockRect() { Rect a = dockItem(0), b = dockItem(APPS - 1); return {a.x, a.y, b.x + b.w - a.x, a.h}; }
static bool onBar(int x, int y) { const Rect d = dockRect(), all = {dockLeft(), d.y, d.x + d.w + F / 4 - dockLeft(), H - d.y}; return inside(all, x, y) || (x >= g_tray.x && y >= g_tray.y); }
static Rect workRect() { return {0, 0, W, g_bar.y}; }
static void barHot(int x, int w) { const Rect p = floating(); box(x, p.y + 5 * U, w, p.h - 10 * U, 10 * U, STRONG, 15, 28); }

static bool openKind(Kind k) { for (const Win& w : g_wins) if (w.open && w.kind == k) return true; return false; }
static Kind kindOf(int app) { static const Kind K[APPS] = {W_FILES, W_TERM, W_WEB, W_CODE, W_TASKS, W_SETTINGS, W_FILES}; return K[app]; }
static bool running(int app) { return app == D_TERM ? g_wins[TERM].open : app == D_WEB ? g_wins[WEB].open : app != D_TRASH && openKind(kindOf(app)); }
static bool inFront(int app) { return g_front_ >= 0 && app != D_TRASH && g_wins[g_front_].open && !g_wins[g_front_].min && g_wins[g_front_].kind == kindOf(app); }
static uint32_t g_dockSeen = 0;         // what runs, as drawn
static uint32_t dockNow() { uint32_t v = trashFull() ? 1u << 31 : 0; for (int i = 0; i < APPS; i++) v |= (running(i) ? 1u << i : 0) | (inFront(i) ? 256u << i : 0); return v; }
static Rect dockLabel(int i) { Rect c = dockItem(i); int w = width(DOCK[i].name) + F * 4 / 3, x = c.x + c.w / 2 - w / 2; return {x < F / 3 ? F / 3 : x, g_bar.y - F * 9 / 4, w, F * 9 / 5}; }
bool ui::g_animate = true;
static int g_lift[APPS];                // how much each one is lit under the pointer, 0..256
static uint32_t g_hopMs[APPS];          // since when its program starts, 0 = it does not
static const uint32_t HOP = 700;
static void drawDock() {
    const Rect p = floating(), last = dockItem(APPS - 1);
    const Rect all = {dockLeft(), p.y, last.x + last.w + F / 4 - dockLeft(), p.h};
    panel(all, F, BAR);
    const Rect m = menuSlot();
    if ((g_menu.on && g_menu.main) || g_spot == S_MENU) box(m.x + 3 * U, m.y + 5 * U, m.w - 6 * U, m.h - 10 * U, 10 * U, STRONG, 15, 28);
    logo(m.x + m.w / 2, m.y + m.h / 2, F * 2, ACCENT);
    for (int i = 0; i < APPS; i++) {
        const Rect c = dockItem(i);
        if (inFront(i)) box(c.x + 2 * U, c.y + 5 * U, c.w - 4 * U, c.h - 10 * U, 10 * U, STRONG, 15, 24);
        const int lift = g_lift[i] * (512 - g_lift[i]) / 256, size = F * 21 / 10 + F * 3 / 4 * lift / 256; // it grows under the pointer
        int hop = 0;
        if (g_hopMs[i]) if (const int t = static_cast<int>(timerMillis() - g_hopMs[i]); t < static_cast<int>(HOP)) { const int wave = sine(t * 1024 / static_cast<int>(HOP)); hop = F * (wave < 0 ? -wave : wave) / 1024 * (static_cast<int>(HOP) - t) / static_cast<int>(HOP); }
        icon(i == D_TRASH && trashFull() ? I_TRASHFULL : DOCK[i].icon, c.x + (c.w - size) / 2, c.y + c.h - F * 11 / 20 - size - F / 3 * lift / 256 - hop, size);
        if (running(i)) { const int w = inFront(i) ? F : 4 * U; box(c.x + (c.w - w) / 2, c.y + c.h - 6 * U, w, 4 * U, 2 * U, inFront(i) ? ACCENT : SOFT); }
        if (g_spot == S_DOCK + i && !g_menu.on && !g_pane.on && !airOpen() && !slideOpen()) { Rect l = dockLabel(i); panel(l, 9 * U, PANEL); center(DOCK[i].name, l.x + l.w / 2, baseIn(l.y, l.h), TEXT); }
    }
}
// From the right to the left. The first time only the places are worked out, as what lies below comes first.
static void tray(bool ink) {
    const Rect p = floating();
    const int base = baseIn(p.y, p.h), cy = p.y + p.h / 2;
    const bool wide = W >= F * 68;
    int x = W - F / 3 - F * 3 / 2;
    g_powerAt = {x - F * 5 / 4, p.y, F * 5 / 2, p.h};
    if (ink) { if (g_spot == S_POWER) barHot(g_powerAt.x, g_powerAt.w); powerIcon(x, cy, F * 4 / 5, TEXT); }
    x -= F * 7 / 4 + width(g_status.clock);
    g_clockAt = {x - F / 2, p.y, width(g_status.clock) + F, p.h};
    if (ink) {
        if ((g_pane.on && g_pane.kind == PANE_NEWS) || g_spot == S_CLOCK) barHot(g_clockAt.x, g_clockAt.w);
        say(x, base, g_status.clock, TEXT);
        if (g_newsFresh) box(g_clockAt.x + g_clockAt.w - F / 2, p.y + F / 2, F / 2, F / 2, F / 4, ACCENT); // something new in the list
    }
    g_cell = {};
    if (g_status.cell > -2) {
        char t[8] = "";
        if (g_status.cell >= 0) formatText(t, sizeof(t), "%d%%", g_status.cell);
        const int w = F * 12 / 5 + (wide && t[0] ? width(t) + F / 2 : 0);
        x -= F / 2 + w;
        g_cell = {x, p.y, w, p.h};
        if (ink) {
            if ((slideOpen() && g_slideCell) || g_spot == S_CELL) barHot(g_cell.x, g_cell.w);
            cellIcon(x + F * 6 / 5, cy, g_status.cell, g_status.plugged, TEXT);
            if (wide) say(x + F * 11 / 5, base, t, TEXT);
        }
    }
    const char* name = wide ? g_status.net : "";
    x -= F + width(name);
    g_netAt = {x - F * 9 / 5, p.y, width(name) + F * 9 / 5 + (wide ? F / 2 : F * 3 / 4), p.h};
    if (ink) { if (airOpen() || g_spot == S_NET) barHot(g_netAt.x, g_netAt.w); say(x, base, name, TEXT); }
    x -= F * 9 / 10;
    if (ink) linkIcon(x, cy, g_status.link, g_status.link == L_NONE ? SOFT : TEXT);
    x -= F;
    g_loud = {};
    if (g_status.volume > -2) {
        x -= F * 11 / 5;
        g_loud = {x, p.y, F * 11 / 5, p.h};
        if (ink) { if ((slideOpen() && !g_slideCell) || g_spot == S_VOLUME) barHot(g_loud.x, g_loud.w); speakerIcon(x + F, cy, g_status.volume, TEXT); }
    }
    if (g_status.tor[0]) {
        x -= F * 3 / 4 + width(g_status.tor);
        if (ink) { say(x, base, g_status.tor, ACCENT); for (int k = 1; k <= 3; k++) ring(x - F * 3 / 4, cy, F * k / 3, 2 * U, ACCENT, ACCENT); } // an onion
        x -= F * 3 / 2;
    }
    const int w = 2 * (width("RAM") + F * 13 / 5) + F / 2, dock = dockSlot() * (APPS + 1) + F / 2;
    g_meters = {x - w, p.y, w, p.h};
    if (g_meters.x - F < W / 2 + dock / 2 - F * 5) g_meters.w = 0; else x -= w; // the dock may move a little for them
    if (ink) { if (g_meters.w && g_spot == S_METERS) barHot(g_meters.x, g_meters.w); drawMeters(); }
    g_tray = {x - F / 3, p.y, W - F / 3 - x + F / 3, p.h};
}
static void drawBar() {
    if (!seen({g_bar.x, g_bar.y - F * 3, g_bar.w, g_bar.h + F * 3})) return;
    const Rect was = g_tray;
    tray(false);
    if (was.x != g_tray.x) g_trayMoved = true;
    panel(g_tray, F, BAR);
    tray(true);
    drawDock();
}
