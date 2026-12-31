#include <install.hpp>
#include <keep.hpp>
#include <power.hpp>
#include <bluetooth.hpp>
#include <stick.hpp>
#include <desktop.hpp>
#include <clock.hpp>
#include <console.hpp>
#include <chime.hpp>
#include <cpu.hpp>
#include <filesystem.hpp>
#include <heap.hpp>
#include <interrupts.hpp>
#include <kernel.hpp>
#include <motion.hpp>
#include <gpu.hpp>
#include <nettools.hpp>
#include <serial.hpp>
#include <shell.hpp>
#include <sound.hpp>
#include <string.hpp>
#include <text.hpp>
#include <top.hpp>
#include <tormode.hpp>
#include <land.hpp>
#include <ui.hpp>
#include <users.hpp>
#include <wireless.hpp>

// The desktop runs in a task of its own. Every picture is put together in memory
// (g_canvas), from the wallpaper up to the menus, and then copied to the glass, so
// nothing flickers and windows may lie above each other. Only text that nothing
// covers goes straight to the glass; see Vga::flush(). Painting never waits, so no
// other task can come in between.

using namespace ui;

struct Picture32 { uint32_t* px; int w, h, ownW, ownH; bool clear; uint8_t* source; size_t sourceLen; }; // as in page.hpp
Picture32* decodeImage(const uint8_t* d, size_t n, const char** problem); // image.cpp
Picture32* scaleImage(const Picture32* from, int w, int h);
void freeImage(Picture32*& p);

extern Wireless g_wireless;             // system.cpp
static bool mayRead(const char* path);
bool keyCtrl();                         // interrupts.cpp
bool keyShift();
bool keyCaps();
void termResized();                     // terminal.cpp

static bool g_active = false, g_full = false, g_locked = true;
static uint32_t *g_canvas = nullptr, *g_wall = nullptr;
static Rect g_bar, g_area;              // the bar at the top; the text of the terminal
static int g_titleH;
static Console* g_shows[2] = {};        // the tab that is seen, in the window of the terminals and in that of the browsers
static Console*& g_shown = g_shows[0];
static Console*& g_page = g_shows[1];
static int g_fullAt = 0;                // which of the two has the whole screen

// ---------------------------------------------------------------------------
// Windows. The first one holds the terminals as tabs, the second one the browsers.
// ---------------------------------------------------------------------------
enum Kind : uint8_t { W_TERM, W_WEB, W_FILES, W_PICTURE, W_SETTINGS, W_TASKS, W_CODE, W_READ, W_PLAY };
enum { TERM, WEB, TABBED };              // these windows
struct Win { Kind kind; bool open, min, max; Rect r, was; Folder* folder; Picture32 *whole, *fit; char title[64]; };
static const int WINS = 10;
static Win g_wins[WINS];
static int g_order[WINS], g_orders = 0; // from the back to the front, with the small ones
static int g_front_ = -1;               // has the keys; -1: the desktop
static Folder* g_desk = nullptr;        // the icons on it
static Rect& g_win = g_wins[0].r;

struct Event { uint8_t kind, value; int16_t x, y; };
enum { E_KEY, E_PRESS, E_RELEASE, E_WHEEL };
static volatile Event g_events[64];
static volatile uint8_t g_eventIn = 0, g_eventOut = 0;
static volatile int g_mouseX = 0, g_mouseY = 0, g_buttons = 0;
static volatile bool g_moved = false;
static char* g_clip = nullptr;

bool deskActive() { return g_active; }
bool deskFull() { return g_full; }
static void event(uint8_t kind, int value) {
    const uint8_t next = static_cast<uint8_t>((g_eventIn + 1) & 63), used = static_cast<uint8_t>((g_eventIn - g_eventOut) & 63);
    if (next == g_eventOut || (used > 47 && (kind == E_WHEEL || kind == E_KEY))) return; // the last places are for buttons
    volatile Event& e = g_events[g_eventIn];
    e.kind = kind; e.value = static_cast<uint8_t>(value);
    e.x = static_cast<int16_t>(g_mouseX); e.y = static_cast<int16_t>(g_mouseY);
    g_eventIn = next;
}
bool deskKey(int key) { if (g_active) event(E_KEY, key); return g_active; }
void deskScroll(int by) { if (g_active && by) event(E_WHEEL, by + 128); }
void deskMouse(int dx, int dy, int buttons, int wheel) {
    if (!g_active) return;
    if (powerResting()) { if (dx || dy || buttons) powerWake(); return; }
    auto faster = [](int d) { int a = d < 0 ? -d : d; return a > 12 ? d * 2 : a > 5 ? d * 3 / 2 : d; };
    static const uint8_t SPEED[5] = {2, 3, 4, 6, 8}; // quarters
    static int restX = 0, restY = 0;
    if (g_swapButtons) buttons = (buttons & 4) | (buttons & 1) << 1 | (buttons >> 1 & 1);
    restX += faster(dx) * U * SPEED[g_pointerSpeed]; restY += faster(dy) * U * SPEED[g_pointerSpeed];
    int x = g_mouseX + restX / 4, y = g_mouseY + restY / 4;
    restX %= 4; restY %= 4;
    g_mouseX = x < 0 ? 0 : x >= W ? W - 1 : x;
    g_mouseY = y < 0 ? 0 : y >= H ? H - 1 : y;
    if (dx || dy) g_moved = true;
    int changed = buttons ^ g_buttons;
    g_buttons = buttons;
    for (int i = 0; i < 3; i++) if (changed >> i & 1) event(buttons >> i & 1 ? E_PRESS : E_RELEASE, i);
    if (wheel) event(E_WHEEL, wheel + 128);
}

// What the pointer is over. Zero: nothing that lights up.
enum Spot { S_NONE, S_MENU, S_POWER, S_METERS, S_VOLUME, S_NET, S_CELL, S_CLOCK, S_GO = 10, S_EYE, S_AGAIN, S_OFF, S_SKIP, S_NAME, S_WORD, S_INSTALL, S_BACK, S_KEEP, S_NO = 20, S_YES, S_DISK = 22, S_DOCK = 32, S_WIN = 1 << 12, S_ICON = 1 << 20 };
enum WinPart { P_MIN = 1, P_MAX, P_SHUT, P_PLUS, P_BACK, P_UP, P_PATH, P_TAB = 16, P_TABSHUT = 32, P_PLACE = 48, P_EJECT = 60, P_CRUMB = 64, P_ITEM = 256 }; // in S_WIN * (window + 1)
static int g_spot = S_NONE;
static int partOf(int w) { return g_spot >= S_WIN && g_spot < S_ICON && g_spot / S_WIN == w + 1 ? g_spot % S_WIN : 0; }

// ---------------------------------------------------------------------------
// Wallpaper: a map of hills (land.cpp). Made once and kept.
// ---------------------------------------------------------------------------
static int g_theme = 0;
static bool g_ownWall = false;          // a picture of the user
static void makeWallpaper(int i) { landPaint(LANDS[i], g_wall, W, H, W, 16 * U); frostFrom(g_wall); }
static bool room(const Vga* s) { return s->graphical() && s->pixelWidth() >= 640 && s->pixelHeight() >= 400; }
void deskPrepare(Vga* screen) {
    if (!room(screen)) return;
    uiStart(screen);
    size_t bytes = static_cast<size_t>(W) * static_cast<size_t>(H) * 4;
    HeapStats h = heapStats();
    if (h.total - h.used < bytes * 3) return; // then there is one plain terminal
    g_canvas = static_cast<uint32_t*>(kmallocAny(bytes));
    g_wall = static_cast<uint32_t*>(kmallocAny(bytes));
    if (g_canvas && g_wall) makeWallpaper(0);
}
bool deskFits(const Vga*) { return g_canvas && g_wall; }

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
    s.link = !i.rtl8139Present || !(i.linkUp || i.wifi || i.usb) ? L_NONE : i.wifi ? L_WIFI : i.usb ? L_PHONE : L_CABLE;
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

// ---------------------------------------------------------------------------
// Menus, questions, notices
// ---------------------------------------------------------------------------
static int itemH() { return F * 19 / 10; }
static int fieldH() { return F * 5 / 2; } // of the main menu: what is typed there searches
static void drawField(const Rect& r, const char* text) {
    box(r.x, r.y, r.w, r.h, 8 * U, EDGE);
    box(r.x + U, r.y + U, r.w - 2 * U, r.h - 2 * U, 7 * U, BODY);
    glyph(G_FIND, r.x + F / 2, r.y + (r.h - F) / 2, F, SOFT);
    const int x = r.x + F * 2, end = say(x, baseIn(r.y, r.h), text[0] ? text : "Type to search", text[0] ? TEXT : FAINT, r.x + r.w - F / 2);
    if (g_pane.on) V->fill((text[0] ? end : x) + U, r.y + r.h / 5, 2 * U, r.h * 3 / 5, ACCENT);
}
static int itemY(int i) { int y = g_menu.r.y + F / 2; for (int k = 0; k < i; k++) y += itemH() + (g_menu.item[k + 1].flags & M_LINE ? F / 2 : 0); return y; }
// The main menu: a field for the search, the programs as icons, and what else there is below.
static const int MAIN_APPS = 6, MAIN_ROW = 3;
static int mainW() { return F * 27; }
static int mainBig() { return F * 27 / 5; }
static int mainLow() { return itemH() + F / 4; }
static int mainH() { return F * 5 / 4 + fieldH() + 2 * mainBig() + F / 2 + 2 * mainLow(); }
static Rect itemRect(int i) {
    const Rect& m = g_menu.r;
    if (!g_menu.main) return {m.x + 5 * U, itemY(i), m.w - 10 * U, itemH()};
    const int w = (m.w - F) / MAIN_ROW, y = m.y + F * 3 / 4 + fieldH(), x = m.x + F / 2 + i % MAIN_ROW * w;
    return i < MAIN_APPS ? Rect{x, y + i / MAIN_ROW * mainBig(), w, mainBig()} : Rect{x, y + 2 * mainBig() + F / 2 + (i - MAIN_APPS) / MAIN_ROW * mainLow(), w, mainLow()};
}
static void padlock(int cx, int cy, uint32_t rgb);
static void drawMain() {
    static const Icon SIGN[6] = {G_WHOLE, G_PICS, G_INFO, G_SHIELD, G_AGAIN, G_LOGO};
    const Rect& m = g_menu.r;
    drawField({m.x + F / 2, m.y + F / 2, m.w - F, fieldH() - F / 4}, "");
    for (int i = 0; i < g_menu.count; i++) {
        const MenuItem& k = g_menu.item[i];
        const Rect c = itemRect(i);
        const bool on = i == g_menu.pick, red = k.flags & M_RED;
        if (on) box(c.x + 2 * U, c.y + U, c.w - 4 * U, c.h - 2 * U, i < MAIN_APPS ? 12 * U : 8 * U, red ? RED : STRONG, 15, red ? 255 : 30);
        if (i < MAIN_APPS) {
            const int size = on ? F * 3 : F * 27 / 10;
            icon(DOCK[i].icon, c.x + (c.w - size) / 2, c.y + F * 19 / 10 - size / 2 + F / 4, size);
            center(k.label, c.x + c.w / 2, baseIn(c.y + F * 18 / 5, F * 3 / 2), on ? STRONG : TEXT);
            continue;
        }
        const int size = F * 11 / 10, x = c.x + F * 3 / 5, cy = c.y + c.h / 2;
        const uint32_t ink = red ? on ? WHITE : RED : on ? STRONG : TEXT;
        if (red) powerIcon(x + size / 2, cy, F * 7 / 10, ink); else if (SIGN[i - MAIN_APPS] == G_SHIELD) padlock(x + size / 2, cy, on ? STRONG : SOFT); else glyph(SIGN[i - MAIN_APPS], x, cy - size / 2, size, on ? STRONG : SOFT);
        say(x + size + F / 2, baseIn(c.y, c.h), k.label, ink);
    }
    const int y = itemRect(MAIN_APPS).y - F / 4;
    V->fill(m.x + F, y, m.w - 2 * F, U, LINE);
}
static void drawMenu() {
    const Rect& m = g_menu.r;
    if (!seen({m.x - 24 * U, m.y - 24 * U, m.w + 48 * U, m.h + 56 * U})) return;
    shadow(m);
    panel(m, g_menu.main ? 16 * U : 11 * U, PANEL);
    if (g_menu.main) { drawMain(); return; }
    for (int i = 0; i < g_menu.count; i++) {
        const MenuItem& k = g_menu.item[i];
        const Rect c = itemRect(i);
        bool on = i == g_menu.pick, off = k.flags & M_OFF;
        if (on) box(c, 7 * U, k.flags & M_RED ? RED : PICK);
        if (k.flags & M_LINE && i) V->fill(m.x + F, c.y - F / 4 - U / 2, m.w - 2 * F, U, LINE);
        say(m.x + F, baseIn(c.y, c.h), k.label, off ? FAINT : on ? WHITE : k.flags & M_RED ? RED : TEXT);
        say(m.x + m.w - F - width(k.hint), baseIn(c.y, c.h), k.hint, on ? WHITE : off ? FAINT : SOFT);
    }
}
static Dialog g_ask;
static bool g_asking = false;
static Rect askRect() {
    int w = F * 22, label = 0;
    for (int i = 0; i < g_ask.lines; i++) if (g_ask.text[i][1][0]) label = F * 7;
    for (int i = 0; i < g_ask.lines; i++) { int l = label + F * 7 + width(g_ask.text[i][label ? 1 : 0]); if (l > w) w = l; }
    if (width(g_ask.title, LARGE) + F * 7 > w) w = width(g_ask.title, LARGE) + F * 7;
    if (w > W * 8 / 10) w = W * 8 / 10;
    int h = F * 8 + g_ask.lines * F * 8 / 5;
    return {(W - w) / 2, (H - h) * 2 / 5, w, h};
}
static Rect askButton(int k) { Rect r = askRect(); int w = F * 6, h = F * 2; return {r.x + r.w - F - w * (g_ask.yes ? 2 - k : 1) - (g_ask.yes && !k ? F / 2 : 0), r.y + r.h - F - h, w, h}; } // 0 no or close, 1 yes
static void drawDialog() {
    box(0, 0, W, H, 0, 0, 15, 110);
    Rect r = askRect();
    shadow(r);
    panel(r, 12 * U, PANEL);
    icon(g_ask.icon, r.x + F, r.y + F, F * 3);
    int x = r.x + F * 5, y = r.y + F * 5 / 2, room = r.x + r.w - F - x;
    if (width(g_ask.title, LARGE) <= room) say(x, y, g_ask.title, STRONG, 1 << 20, LARGE); else sayIn(x, y, g_ask.title, STRONG, room);
    y += F * 2;
    for (int i = 0; i < g_ask.lines; i++, y += F * 8 / 5) {
        bool pair = g_ask.text[i][1][0];
        if (pair) say(x, y, g_ask.text[i][0], SOFT);
        sayIn(pair ? x + F * 7 : x, y, g_ask.text[i][pair ? 1 : 0], TEXT, room - (pair ? F * 7 : 0));
    }
    for (int k = 0; k <= (g_ask.yes ? 1 : 0); k++) {
        Rect b = askButton(k);
        bool hot = g_spot == S_NO + k;
        if (k) { const bool bad = g_ask.act != ACT_LETTERS; box(b, 8 * U, bad ? hot ? RED_HOT : RED : hot ? PICK_HOT : PICK); } else { box(b, 8 * U, EDGE); box(b.x + U, b.y + U, b.w - 2 * U, b.h - 2 * U, 7 * U, hot ? HOT : PANEL); }
        center(k ? g_ask.yes : g_ask.yes ? "Cancel" : "Close", b.x + b.w / 2, baseIn(b.y, b.h), k ? WHITE : TEXT);
    }
}
static char g_note[160];
static uint32_t g_noteMs = 0;           // since when, 0 = none
static Rect g_noteBox;
static uint32_t g_noteEndMs = 0;         // since when it leaves
static const int NOTE_IN = 280, NOTE_OUT = 200;
static Rect noteArea() { return {g_noteBox.x, g_noteBox.y, W - g_noteBox.x, g_noteBox.h}; }
static bool noteMoves() { return g_noteMs && g_animate && (g_noteEndMs || timerMillis() - g_noteMs < static_cast<uint32_t>(NOTE_IN) + 40); }
static void drawNote() { // it comes in from the right and leaves there
    Rect n = g_noteBox;
    if (!seen(noteArea())) return;
    if (noteMoves()) {
        int t = g_noteEndMs ? static_cast<int>(timerMillis() - g_noteEndMs) * 1024 / NOTE_OUT : 1024 - glide(static_cast<int>(timerMillis() - g_noteMs), NOTE_IN);
        if (t > 1024) t = 1024;
        n.x += (W - n.x) * (g_noteEndMs ? t * t / 1024 : t) / 1024;
    }
    panel(n, 8 * U, PANEL);
    box(n.x + F / 2, n.y + F * 3 / 5, 4 * U, n.h - F * 6 / 5, 2 * U, ACCENT);
    sayIn(n.x + F * 5 / 4, baseIn(n.y, n.h), g_note, TEXT, g_noteBox.w - F * 2);
}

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

// ---------------------------------------------------------------------------
// Putting it together
// ---------------------------------------------------------------------------
enum Drag { D_NONE, D_WORDS, D_MOVE, D_SIZE, D_ICONS, D_PULL, D_BAND, D_BARMOVE, D_LOUD, D_APP, D_SHOOT }; // D_ICONS: pressed on one, D_PULL: they move
static int g_drag = D_NONE, g_dragX = 0, g_dragY = 0, g_dragWin = -1, g_dragSide = 0; // side: 1 left, 2 right, 4 top, 8 bottom
static Rect g_dragRect;                 // of the window before
static Folder* g_dragFrom = nullptr;
static bool g_dragMore = false, g_dragOnly = false;
static Rect g_frame, g_band, g_snap;    // the new size; chosen icons; where a window would go

static Rect ghostRect(int x, int y) { return {x + F, y + F / 2, F * 5, F * 4}; }
static int g_ghostX = -1, g_ghostY = 0;
static void drawGhost() {
    Rect g = ghostRect(g_ghostX, g_ghostY);
    if (!seen(g) || !g_dragFrom) return;
    int n = pickedCount(*g_dragFrom), s = F * 5 / 2;
    for (int i = 0; i < g_dragFrom->count; i++) if (g_dragFrom->item[i].picked) { icon(g_dragFrom->item[i].icon, g.x, g.y, s, 200); break; }
    if (n > 1) { char t[8]; formatText(t, sizeof(t), "%d", n); int w = width(t) + F * 4 / 5; box(g.x + s - F / 2, g.y + s - F, w, F * 7 / 5, F * 7 / 10, ACCENT); center(t, g.x + s - F / 2 + w / 2, baseIn(g.y + s - F, F * 7 / 5), WHITE); }
}
static void drawAir();
static void drawSlide();
static void drawList();
static bool listOpen();
static bool panelOpen();
static Rect panelPlace();
static void scene(const Rect& r) {
    if (g_full && !g_locked) {
        V->fill(r.x, r.y, r.w, r.h, C_DARK);
        if (g_fullAt == WEB) drawView(); else if (g_fullAt >= TABBED) appDraw(appOf(g_wins[g_fullAt]), {0, 0, W, H}, g_spot / S_WIN - 1 == g_fullAt && g_spot % S_WIN >= P_ITEM ? g_spot % S_WIN - P_ITEM : 0); else V->text(r);
    } else {
        V->blit(0, 0, W, H, g_wall, W);
        if (g_locked) { drawLogin(); return; }
        if (g_desk) folderDraw(*g_desk, g_front_ < 0, g_spot >= S_ICON ? g_spot - S_ICON : -1);
        if (g_drag == D_BAND && g_dragFrom == g_desk && g_band.w) { box(g_band, 7 * U, ACCENT, 15, 50); }
        for (int i = 0; i < g_orders; i++) if (!g_wins[g_order[i]].min) drawWindow(g_order[i]);
        if (g_drag == D_BAND && g_dragFrom != g_desk && g_band.w) { box(g_band, 7 * U, ACCENT, 15, 50); }
        drawBar();
        if (g_snap.w) { box(g_snap, 0, ACCENT, 15, 60); }
        if (g_frame.w) { const Rect& q = g_frame; int t = 3 * U; V->fill(q.x, q.y, q.w, t, ACCENT); V->fill(q.x, q.y + q.h - t, q.w, t, ACCENT); V->fill(q.x, q.y, t, q.h, ACCENT); V->fill(q.x + q.w - t, q.y, t, q.h, ACCENT); }
        if (g_drag == D_PULL) drawGhost();
    }
    if (g_noteMs) drawNote();
    if (g_asking) drawDialog();
    if (g_menu.on) drawMenu();
    if (airOpen()) drawAir();
    if (slideOpen()) drawSlide();
    if (g_pane.on) drawPane();
    if (listOpen()) drawList();
    if (g_shoot) drawShoot();
}
// The list of windows: Alt+Tab, or three fingers on the touchpad.
static struct { bool on, stays; int at[WINS], count, pick; } g_list; // stays: until one is chosen, not until Alt is released
static bool listOpen() { return g_list.on; }

static Rect listCell(int i) { // -1: all of it
    const int w = F * 9, h = F * 13 / 2, most = (W - 4 * F) / w, across = g_list.count < most ? g_list.count : most, down = (g_list.count + across - 1) / across;
    const Rect all = {(W - across * w) / 2 - F, (H - down * h) / 2 - F, across * w + 2 * F, down * h + 2 * F};
    return i < 0 ? all : Rect{all.x + F + i % across * w, all.y + F + i / across * h, w, h};
}
static void drawList() {
    const Rect all = listCell(-1);
    shadow(all);
    panel(all, 13 * U, PANEL);
    for (int i = 0; i < g_list.count; i++) {
        const Win& w = g_wins[g_list.at[i]];
        const Rect c = listCell(i);
        const bool on = i == g_list.pick;
        if (on) box(c, 9 * U, PICK);
        const Icon sign = w.kind == W_WEB ? I_WEB : w.kind == W_TERM ? I_TERM : w.kind == W_PICTURE ? I_IMAGE : w.kind == W_TASKS ? I_TASKS : w.kind == W_SETTINGS ? I_TOOLS : w.kind == W_CODE ? I_EDIT : w.kind == W_READ ? I_PDF : w.kind == W_PLAY ? I_FILM : I_FOLDER;
        const char* name = w.kind == W_WEB ? "Browser" : w.kind == W_TERM ? "Terminal" : w.kind == W_FILES ? folderTitle(*w.folder) : w.title;
        icon(sign, c.x + (c.w - F * 3) / 2, c.y + F * 3 / 4, F * 3, w.min ? 130 : 255);
        const int room = c.w - F, wide = width(name);
        sayIn(wide < room ? c.x + (c.w - wide) / 2 : c.x + F / 2, baseIn(c.y + c.h - F * 2, F * 3 / 2), name, on ? WHITE : TEXT, room);
    }
}
static Rect onScreen(Rect r) {
    if (r.x < 0) { r.w += r.x; r.x = 0; }
    if (r.y < 0) { r.h += r.y; r.y = 0; }
    if (r.x + r.w > W) r.w = W - r.x;
    if (r.y + r.h > H) r.h = H - r.y;
    if (r.w < 0) r.w = 0;
    if (r.h < 0) r.h = 0;
    return r;
}
static void compose(const Rect& r) { // in memory only
    V->setCanvas(g_canvas);
    V->setClip(r);
    scene(r);
    V->setCanvas(nullptr);
    V->setClip({0, 0, W, H});
}
static void toGlass(const Rect& r, const uint32_t* from) {
    V->lift();
    V->blit(r.x, r.y, r.w, r.h, from + static_cast<size_t>(r.y) * static_cast<size_t>(W) + r.x, W);
    V->drop();
}
static bool g_quiet = false;            // something is about to move: changes are only collected
static Rect g_changed;
void ui::paint(const Rect& where) {
    Rect r = onScreen(where);
    if (!g_active || !r.w || !r.h) return;
    if (g_quiet) { g_changed = around(g_changed, r); return; }
    compose(r);
    toGlass(r, g_canvas);
}
static void paintAll() { paint({0, 0, W, H}); }
static void repaintText(const Rect& r) { paint(r); }
bool deskMeasure(uint32_t us[3]) { // the whole screen: by the processor; by the card; of that, what the processor is busy with
    if (!g_active || !timerInterruptsLive()) return false;
    const Rect all = {0, 0, W, H};
    compose(all);
    V->lift();
    const uint32_t rounds = 60;
    uint32_t start = timerMillis(), busy = 0;
    for (uint32_t i = 0; i < rounds; i++) V->blit(0, 0, W, H, g_canvas, W);
    us[0] = (timerMillis() - start) * 1000 / rounds;
    us[1] = us[2] = 0;
    if (gpuWorks()) {
        start = timerMillis();
        for (uint32_t i = 0; i < rounds; i++) { gpuCopy(all, g_canvas, W); gpuWait(); }
        us[1] = (timerMillis() - start) * 1000 / rounds;
        for (uint32_t i = 0; i < rounds; i++) { start = timerMillis(); gpuCopy(all, g_canvas, W); busy += timerMillis() - start; gpuWait(); }
        us[2] = busy * 1000 / rounds;
    }
    toGlass(all, g_canvas);
    return true;
}

static void watchText();
// While something moves the others go on, but what they draw is only collected.
struct Hush {
    bool on = true;
    Hush() { g_changed = {0, 0, 0, 0}; g_quiet = true; V->covered = [](const Rect& r) { g_changed = around(g_changed, onScreen(r)); }; }
    bool over() { if (!on) return false; on = false; g_quiet = false; watchText(); return g_changed.w && g_changed.h; } // true: they did
    ~Hush() { over(); }
};

// From one picture to the next, softly.
static int g_softMs = 0;                 // how long the change may take that is being collected
template <class Change> static void crossfade(Change change, int span = 260) {
    if (g_quiet) { change(); paintAll(); if (span > g_softMs) g_softMs = span; return; }
    size_t n = static_cast<size_t>(W) * static_cast<size_t>(H);
    uint32_t* old = static_cast<uint32_t*>(kmallocAny(n * 4));
    if (old) { compose({0, 0, W, H}); memcpy(old, g_canvas, n * 4); }
    change();
    compose({0, 0, W, H});
    uint32_t start = timerMillis();
    if (!g_animate) span = 0;
    V->lift();
    Hush hush;
    for (int part = 0; old && part < 256;) {
        int now = span ? static_cast<int>(timerMillis() - start) * 256 / span : 256;
        if (now >= 256 || !timerInterruptsLive()) break;
        if (now <= part) { taskWaitUntil(timerMillis() + 1); continue; }
        // What is left of the old one: the part that was mixed in already counts.
        int step = (now - part) * 256 / (256 - part);
        part = now;
        pixelsMix(old, old, g_canvas, n, step);
        V->blit(0, 0, W, H, old, W);
        taskWaitUntil(timerMillis() + 2);
    }
    kfree(old);
    if (hush.over()) compose({0, 0, W, H});
    toGlass({0, 0, W, H}, g_canvas);
}

// Windows, menus and panels do not just appear: they grow, slide or fade. The change
// is made at once and only collected; then the old picture turns into the new one.
struct Path2 { Rect from, to, start, end; int ms, solid0, solid1; int8_t rest; }; // from, to: where it was and will be (w 0: nowhere); start, end: the way it goes; rest: what does not travel changes early (-1), late (1) or evenly
static Path2 g_way;                     // ms 0: nothing travels, the pictures only melt together
static void watchText();
static bool pressWaits() { for (uint8_t i = g_eventOut; i != g_eventIn; i = static_cast<uint8_t>((i + 1) & 63)) if (g_events[i].kind == E_PRESS) return true; return false; }
template <class Change> static void moving(Change change, int ms = 110) {
    if (g_quiet) { change(); if (ms > g_softMs) g_softMs = ms; return; }
    if (!g_active || g_locked || !g_animate || !timerInterruptsLive()) { change(); return; }
    compose({0, 0, W, H});              // text and pages have been drawn past it
    g_changed = {0, 0, 0, 0};
    g_way = {};
    g_softMs = ms;
    g_quiet = true;
    V->covered = [](const Rect&) {};
    change();
    g_quiet = false;
    watchText();
    Rect all = onScreen(g_changed);
    if (!all.w || !all.h) return;
    Path2 w = g_way;
    if (!w.ms) w.ms = g_softMs;
    Motion m;
    bool good = motionStart(m, all, g_canvas, W, gpuWorks());
    compose(all);
    Hush hush;
    const uint32_t start = timerMillis();
    for (uint32_t last = start - 100; good;) {
        uint32_t now = timerMillis();
        int age = static_cast<int>(now - start);
        if (age >= w.ms || pressWaits()) break; // who goes on working does not wait for it
        if (now - last < 7) { taskWaitUntil(last + 7); continue; }
        last = now;
        int t = glide(age + 4, w.ms), solid = w.solid0 + (w.solid1 - w.solid0) * t / 1024, part = w.rest < 0 ? t * 256 / 400 : w.rest ? (t - 700) * 256 / 324 : t / 4;
        motionFrame(m, w.from, w.to, between(w.start, w.end, t), part > 256 ? 256 : part < 0 ? 0 : part, solid > 256 ? 256 : solid < 0 ? 0 : solid);
        V->send(all, m.out, all.w, g_mouseX, g_mouseY);
    }
    gpuWait();
    motionEnd(m);
    if (hush.over()) { all = around(all, onScreen(g_changed)); compose(all); }
    toGlass(all, g_canvas);
}
static Rect smaller(const Rect& r, int percent) { int w = r.w * percent / 100, h = r.h * percent / 100; return {r.x + (r.w - w) / 2, r.y + (r.h - h) / 2, w, h}; }
static void dropsDown(const Rect& r) { g_way = {{0, 0, 0, 0}, r, {r.x, r.y + (r.y + r.h > g_bar.y - F ? F / 2 : -F / 2), r.w, r.h}, r, 130, 0, 400, 0}; } // from the bar below, or from above
static int dockOf(Kind k) { return k == W_TERM ? D_TERM : k == W_WEB ? D_WEB : k == W_TASKS ? D_TASKS : k == W_SETTINGS ? D_SETTINGS : k == W_CODE ? D_CODE : D_FILES; }
static Rect placeNow(int at) { // of a window that can be seen
    if (at < 0 || !g_wins[at].open || g_wins[at].min) return {0, 0, 0, 0};
    return g_full && g_fullAt == at ? Rect{0, 0, W, H} : g_wins[at].r;
}
// change tells which window it was about, for a new one; at: that is known before.
template <class Change> static void windowMoves(int at, Change change) {
    moving([&] {
        const Rect none = {0, 0, 0, 0}, from = placeNow(at);
        const bool was = at >= 0 && g_wins[at].open;
        const int icon = was ? dockOf(g_wins[at].kind) : 0;
        int now = change();
        if (now < 0) return;
        const Rect to = placeNow(now);
        if (from.w && to.w) { if (from.x != to.x || from.y != to.y || from.w != to.w || from.h != to.h) g_way = {from, to, from, to, 210, 256, 256, -1}; }
        else if (to.w) {
            Rect d = dockItem(dockOf(g_wins[now].kind));
            if (was) g_way = {none, to, d, to, 230, 60, 420, 1};
            else { g_way = {none, to, smaller(to, 92), to, 180, 0, 420, 0}; g_hopMs[dockOf(g_wins[now].kind)] = timerMillis() | 1; }
        }
        else if (from.w && g_wins[now].open) g_way = {from, none, from, dockItem(icon), 230, 300, 30, -1};
        else if (from.w) g_way = {from, none, from, smaller(from, 93), 140, 256, -20, 0};
    });
}

// Something lies above the text of the terminal: then it is not drawn directly.
static bool g_viewHidden = false;       // the same for the page of the browser
static bool isHidden(int win) {
    bool hidden = false;
    if (tabSeen(win)) {
        if (win == WEB && !g_full && !g_wins[WEB].max) hidden = true; // its lower corners are round
        Rect a = win == WEB ? viewRect() : g_full ? Rect{0, 0, W, H} : g_area;
        if ((g_menu.on && meet(g_menu.r, a)) || (panelOpen() && meet(panelPlace(), a))) hidden = true;
        if (g_quiet || g_asking || g_list.on || g_drag == D_PULL || g_frame.w || g_snap.w || (g_noteMs && meet(noteArea(), a)) || g_shoot) hidden = true;
        if (!g_full) {
            if (meet(g_bar, a) || (g_spot >= S_DOCK && g_spot < S_DOCK + APPS && meet(dockLabel(g_spot - S_DOCK), a))) hidden = true;
            if (a.x < 0 || a.x + a.w > W || a.y + a.h > H) hidden = true;
            bool above = false;
            for (int i = 0; i < g_orders; i++) {
                const Win& w = g_wins[g_order[i]];
                if (g_order[i] == win) above = true;
                else if (above && !w.min && meet({w.r.x - 24 * U, w.r.y - 24 * U, w.r.w + 48 * U, w.r.h + 56 * U}, a)) hidden = true;
            }
        }
    }
    return hidden;
}
static void watchText() { V->covered = isHidden(TERM) ? repaintText : nullptr; g_viewHidden = isHidden(WEB); }

static void noteEnds() {
    if (!g_noteMs) return;
    g_noteMs = g_noteEndMs = 0;
    paint(noteArea());
}
struct News { char text[160]; int64_t at; };
static News g_news[30];
static int g_newsCount = 0;             // the newest first
void deskSay(const char* text) {
    if (!g_active) return;
    if (!g_newsCount || strcmp(g_news[0].text, text)) {
        if (g_newsCount < 30) g_newsCount++;
        for (int i = g_newsCount - 1; i > 0; i--) g_news[i] = g_news[i - 1];
    }
    copyText(g_news[0].text, sizeof(g_news[0].text), text);
    g_news[0].at = clockUnixTime();
    if (g_locked) { g_newsFresh = !g_setup; return; } // nobody is told now; the list has it
    if (g_pane.on && g_pane.kind == PANE_NEWS) paint(g_pane.r);
    noteEnds();
    copyText(g_note, sizeof(g_note), text);
    int w = width(g_note) + F * 5 / 2;
    if (w > W * 2 / 3) w = W * 2 / 3;
    g_noteBox = {W - F - w, (g_full ? H : g_bar.y) - F * 7 / 2, w, F * 5 / 2};
    g_noteMs = timerMillis() | 1;
    paint(noteArea());
    cuePlay(CUE_NOTE);
}

// ---------------------------------------------------------------------------
// Windows: which one is in front, where they are
// ---------------------------------------------------------------------------
static void keysTo(Console* c) { g_front = c; }
static bool g_keepKeys = false;         // one list closes and another opens: no key gets to a window between them
static void keysNow() { // who gets what is typed
    bool tab = !g_keepKeys && g_front_ >= 0 && g_front_ < TABBED && tabSeen(g_front_) && !g_menu.on && !g_asking && !g_list.on && !panelOpen();
    keysTo(tab ? g_shows[g_front_] : &g_deskKeys);
}
static void showText() { V->show(termSeen() ? &g_shown->grid : nullptr); }
static void sizeView(TabView* v) { Rect r = viewRect(); v->wantW = r.w; v->wantH = r.h; v->scale = U; }
static void fitTerminal() { // after its window has moved or changed
    static int lastW = 0, lastH = 0;
    int c = V->columns(), l = V->lines(), pad = 10 * U;
    g_area = g_full && g_fullAt == TERM ? Rect{0, 0, W, H} : Rect{g_win.x + pad, g_win.y + g_titleH + pad / 2, g_win.w - 2 * pad, g_win.h - g_titleH - pad};
    static Rect set = {0, 0, 0, 0};
    if (memcmp(&set, &g_area, sizeof(set))) { set = g_area; V->setArea(g_area); } // it clears what is there
    Rect r = viewRect();
    if (c == V->columns() && l == V->lines() && r.w == lastW && r.h == lastH) return;
    lastW = r.w; lastH = r.h;
    for (Console& k : g_consoles) if (k.view) sizeView(k.view);
    termResized();
}
static Rect shape(const Win& w) { return w.max ? workRect() : w.r; }
static Rect withShadow(const Rect& r) { return {r.x - 24 * U, r.y - 24 * U, r.w + 48 * U, r.h + 56 * U}; }
static void toFront(int at) {
    int n = 0;
    for (int i = 0; i < g_orders; i++) if (g_order[i] != at) g_order[n++] = g_order[i];
    g_order[n++] = at;
    g_orders = n;
}
static void nameEnds() { // a name is being typed somewhere: done
    if (g_desk) folderNamed(*g_desk, true);
    for (Win& w : g_wins) if (w.open && w.folder) folderNamed(*w.folder, true);
}
static void focus(int at) {
    if (!g_locked && !g_full && g_front_ != at) paint(g_bar);
    if (at >= 0) toFront(at);
    if (g_front_ != at) nameEnds();
    g_front_ = at;
    if (g_full && at != g_fullAt) { g_full = false; fitTerminal(); }
    showText();
    keysNow();
}
static void focusNext() { // the one below the closed one
    int next = -1;
    for (int i = 0; i < g_orders; i++) if (!g_wins[g_order[i]].min) next = g_order[i];
    focus(next);
}
static void raise(int at) {
    if (!g_wins[at].min) { if (g_front_ != at) { focus(at); paintAll(); } return; }
    windowMoves(at, [&] { g_wins[at].min = false; focus(at); paintAll(); return at; });
}
static void place(Win& w, int wide, int high) { // each new one a little further
    static int turn = 0;
    Rect a = workRect();
    if (wide > a.w - F) wide = a.w - F;
    if (high > a.h - F) high = a.h - F;
    int s = turn++ % 5 * F * 3 / 2;
    int x = (W - wide) / 2 + F * 3 + s, y = a.y + (a.h - high) / 3 + s;
    if (x + wide > W - F / 2) x = W - F / 2 - wide;
    if (y + high > a.y + a.h) y = a.y + a.h - high;
    w.r = {x, y, wide, high};
}
static int newWindow(Kind kind) {
    for (int i = TABBED; i < WINS; i++) if (!g_wins[i].open) {
        Win& w = g_wins[i];
        memset(&w, 0, sizeof(w));
        w.kind = kind;
        w.open = true;
        return i;
    }
    deskSay("Too many windows: close one first");
    return -1;
}
static void dropWindow(int at);
static void closeWindow(int at) {
    if (at < TABBED) { // all of its tabs; the window goes with the last one
        for (Console& c : g_consoles) if (tabIn(c, at)) { c.closing = true; if (c.foreground) c.foreground->state = TASK_READY; }
        return;
    }
    windowMoves(at, [&] { dropWindow(at); return at; });
}
static void dropWindow(int at) {
    Win& w = g_wins[at];
    if (isApp(w)) appClosed(appOf(w));
    if (g_path.win == at) g_path.win = -1;
    if (g_dragFrom && g_dragFrom == w.folder) { g_drag = D_NONE; g_dragFrom = nullptr; }
    Rect r = withShadow(w.r);
    w.open = false;
    if (w.folder) { folderNamed(*w.folder, true); folderClose(w.folder); }
    freeImage(w.whole);
    freeImage(w.fit);
    w.folder = nullptr;
    int n = 0;
    for (int i = 0; i < g_orders; i++) if (g_order[i] != at) g_order[n++] = g_order[i];
    g_orders = n;
    g_spot = S_NONE;
    if (g_front_ == at) { focusNext(); paintAll(); } else { paint(r); paint(g_bar); }
}
static void reshape(int at, const Rect& r) {
    Win& w = g_wins[at];
    w.r = r;
    if (at < TABBED) fitTerminal();
}
static void minimise(int at) { windowMoves(at, [&] { g_wins[at].min = true; g_spot = S_NONE; if (g_front_ == at) focusNext(); paintAll(); return at; }); }
static void maximise(int at) {
    windowMoves(at, [&] {
        Win& w = g_wins[at];
        if (w.max) { w.max = false; reshape(at, w.was); }
        else { w.was = w.r; w.max = true; reshape(at, shape(w)); }
        g_spot = S_NONE;
        paintAll();
        return at;
    });
}
static void toggleFull() {
    if (g_front_ >= TABBED && g_wins[g_front_].kind != W_PLAY) { maximise(g_front_); return; }
    if (g_front_ < 0 || (g_front_ < TABBED && !tabSeen(g_front_))) return;
    noteEnds();
    windowMoves(g_front_, [] {
        g_spot = S_NONE;
        g_fullAt = g_front_;
        g_full = !g_full;
        fitTerminal();
        paintAll();
        return g_front_;
    });
}

static void listEnd(int take) { // -1: none of them
    if (!g_list.on) return;
    g_list.on = false;
    const Rect r = withShadow(listCell(-1));
    const int at = take >= 0 && take < g_list.count ? g_list.at[take] : -1;
    paint(r);
    keysNow();
    if (at >= 0 && g_wins[at].open) raise(at);
}
static void listStep(int by, bool stays) {
    if (g_list.on && by) g_list.pick = (g_list.pick + by + g_list.count) % g_list.count;
    else if (g_list.on) { listEnd(-1); return; }
    else {
        g_list.count = 0;
        for (int i = g_orders - 1; i >= 0; i--) g_list.at[g_list.count++] = g_order[i]; // the newest first
        if (!g_list.count) return;
        // From one window to the one before it; from the empty desktop to the newest.
        g_list.pick = !by || g_front_ < 0 ? 0 : by > 0 ? (g_list.count > 1 ? 1 : 0) : g_list.count - 1;
        g_list.on = true;
        g_list.stays = stays;
        keysNow();
    }
    paint(withShadow(listCell(-1)));
}
static void listCheck() { // a window in it has closed by itself
    for (int i = 0; g_list.on && i < g_list.count; i++) if (!g_wins[g_list.at[i]].open) listEnd(-1);
}
// Everything small, and back again.
static void showDesk() {
    static uint32_t hidden = 0;
    uint32_t now = 0;
    for (int i = 0; i < g_orders; i++) if (!g_wins[g_order[i]].min) now |= 1u << g_order[i];
    if (!now && !hidden) return;
    if (g_full) toggleFull();
    moving([&] {
        for (int i = 0; i < WINS; i++) if (g_wins[i].open && (now ? now : hidden) >> i & 1) g_wins[i].min = now != 0;
        g_spot = S_NONE;
        focusNext();
        paintAll();
    }, 180);
    hidden = now;
}
// The Windows key with an arrow: to a half of the screen, large, back, small.
static void toSide(int key) {
    if (g_front_ < 0 || g_drag) return;
    const int at = g_front_;
    if (g_full) { if (key == DESK_DOWN) toggleFull(); return; }
    Win& w = g_wins[at];
    if (w.min) return;
    if (key == DESK_UP) { if (!w.max) maximise(at); return; }
    const Rect a = workRect(), left = {a.x, a.y, a.w / 2, a.h}, right = {a.x + a.w / 2, a.y, a.w - a.w / 2, a.h};
    auto is = [&](const Rect& r) { return w.r.x == r.x && w.r.y == r.y && w.r.w == r.w && w.r.h == r.h; };
    const bool half = is(left) || is(right);
    if (key == DESK_DOWN) {
        if (w.max) maximise(at);
        else if (half && w.was.w) windowMoves(at, [&] { reshape(at, w.was); paintAll(); return at; });
        else minimise(at);
        return;
    }
    windowMoves(at, [&] {
        if (!w.max && !half) w.was = w.r;
        w.max = false;
        reshape(at, key == DESK_LEFT ? left : right);
        paintAll();
        return at;
    });
}

// ---------------------------------------------------------------------------
// The windows of the terminals and of the browsers, and their tabs
// ---------------------------------------------------------------------------
static void show(Console* c) {
    g_shows[homeOf(c)] = c;
    showText();
    keysNow();
}
static void openTabbed(int win) {
    Win& w = g_wins[win];
    if (w.open) { w.min = false; focus(win); return; }
    w.kind = win == WEB ? W_WEB : W_TERM;
    w.open = true; w.min = false;
    Rect a = workRect();
    place(w, W * (win == WEB ? 86 : 78) / 100, a.h * (win == WEB ? 96 : 88) / 100);
    w.was = w.r;
    w.max = W < (win == WEB ? 1300 : 1000); // pages want room
    w.r = shape(w);
    fitTerminal();
    focus(win);
}
static bool newTab(int win = TERM) {
    for (Console& c : g_consoles) if (!c.open && !c.ended) {
        if (!consoleOpen(&c)) { deskSay("Not enough memory for another tab"); return false; }
        c.web = win == WEB;
        windowMoves(win, [&] {
            openTabbed(win);
            shellStart(&c);
            show(&c);
            paintAll();
            return win;
        });
        return true;
    }
    deskSay("Close a tab first: all 8 are open");
    return false;
}
static bool pasting(const Console* c) { return c->paste && c->paste[c->pasteAt]; }
static void typeInto(Console* c, const char* text) {
    size_t n = strlen(text) + 1;
    char* t = static_cast<char*>(kmalloc(n));
    if (!t) return;
    memcpy(t, text, n);
    char* old = c->paste;               // read to its end, but nobody asked for more since
    c->pasteAt = 0;
    c->paste = t;
    kfree(old);
}
void ui::runInTerminal(const char* command) { if (newTab() && command && g_shown) typeInto(g_shown, command); }
char* g_browserStart = nullptr;
static struct { char* url; bool direct, on; } g_wanted; // a program asks for a browser tab
static char g_editWanted[1024];         // or for the editor, with this file
bool deskEdit(const char* path) { if (!V || !V->graphical() || g_editWanted[0]) return false; copyText(g_editWanted, sizeof(g_editWanted), path); return true; }
static char g_openWanted[1024];
void deskOpen(const char* path) { if (!g_openWanted[0]) copyText(g_openWanted, sizeof(g_openWanted), path); }
void deskBrowser(const char* url, bool direct) {
    if (console() != &g_deskKeys) {
        // A new shell takes over the variables of the task that starts it, so
        // only the desktop, which has none, may do that.
        for (uint32_t t = timerMillis(); g_wanted.on && timerMillis() - t < 2000;) cpuRelax();
        if (g_wanted.on) return;
        g_wanted.url = url ? static_cast<char*>(kmallocAny(strlen(url) + 1)) : nullptr;
        if (g_wanted.url) memcpy(g_wanted.url, url, strlen(url) + 1);
        g_wanted.direct = direct;
        g_wanted.on = true;
        return;
    }
    if (!tabRoom()) { deskSay("Close a tab first: all 8 are open"); return; }
    kfree(g_browserStart);
    g_browserStart = url ? static_cast<char*>(kmallocAny(strlen(url) + 1)) : nullptr;
    if (g_browserStart) memcpy(g_browserStart, url, strlen(url) + 1);
    if (newTab(WEB)) typeInto(g_page, direct ? "browser -d; exit\n" : "browser -t; exit\n"); // the tab goes with it
}
bool deskWebTab() { return console()->web; }
int g_browserWay = 0;
static char* g_leaveTor = nullptr;       // waits for the question, then for the answer
static bool g_leaveAsked = false;
void deskLeaveTor(const char* url) {
    if (g_leaveTor || !(startsWith(url, "https://") || startsWith(url, "http://"))) return;
    char* t = static_cast<char*>(kmallocAny(strlen(url) + 1));
    if (t) { memcpy(t, url, strlen(url) + 1); g_leaveAsked = false; g_leaveTor = t; }
}
static bool g_lettersWanted = false;
void deskAskLetters() { g_lettersWanted = true; }
static void lettersQuestion() {
    if (!g_lettersWanted || g_asking || g_locked || g_full) return;
    g_lettersWanted = false;
    Dialog d;
    memset(&d, 0, sizeof(d));
    copyText(d.title, sizeof(d.title), "Get more letters?");
    copyText(d.text[0][0], 96, "This page has emoji, or Chinese, Japanese or Korean letters.");
    copyText(d.text[1][0], 96, "The system can fetch them now, about 15 MB, from Alpine Linux.");
    copyText(d.text[2][0], 96, "Until then you see small frames.");
    d.lines = 3;
    d.yes = "Get them";
    d.act = ACT_LETTERS;
    d.icon = I_TEXT;
    openDialog(d);
}
static void leaveTorAsk() {
    if (!g_leaveTor || g_leaveAsked || g_asking || g_locked) return;
    Dialog d;
    memset(&d, 0, sizeof(d));
    const char* host = findText(g_leaveTor, "://") + 3;
    int n = 0;
    while (host[n] && host[n] != '/' && host[n] != '?' && host[n] != '#' && n < 60) n++;
    formatText(d.title, sizeof(d.title), "Open without Tor?");
    formatText(d.text[0][0], 96, "%.*s", n, host);
    copyText(d.text[1][0], 96, "The site then sees your real address, and your");
    copyText(d.text[2][0], 96, "provider sees that you visit it. Other tabs stay in Tor.");
    d.lines = 3;
    d.yes = "Open";
    d.act = ACT_LEAVE_TOR;
    d.icon = I_WEB;
    g_leaveAsked = true;
    openDialog(d);
}
void ui::openWeb(const char* address) { deskBrowser(address); }
TabView* deskView() {
    Console* c = console();
    if (!g_active || c == &g_deskKeys) return nullptr;
    if (!c->view) {
        TabView* v = static_cast<TabView*>(kmallocAny(sizeof(TabView)));
        if (!v) return nullptr;
        memset(v, 0, sizeof(*v));
        v->mouseX = v->mouseY = -1;
        sizeView(v);
        c->view = v;
    }
    return c->view;
}
void deskViewEnd() {
    Console* c = console();
    TabView* v = c->view;
    if (!v) return;
    c->view = nullptr;
    if (v->px) memset(v->px, 0, static_cast<size_t>(v->w) * static_cast<size_t>(v->h) * 4);
    kfree(v->px);
    kfree(v);
    if (c == g_page && tabSeen(WEB)) paint(viewRect());
}
static void goTo(Console* c) { moving([&] { int win = homeOf(c); bool other = c != g_shows[win]; if (other) show(c); if (g_wins[win].min || g_front_ != win) raise(win); else if (other) paint(g_full ? Rect{0, 0, W, H} : g_wins[win].r); }, 90); }
static int tabsNow() { return g_front_ == WEB ? WEB : TERM; } // where the keys for tabs work
static void wantedTab() {
    static uint32_t since = 0;
    if (g_editWanted[0] && !g_locked) { openCode(g_editWanted); g_editWanted[0] = '\0'; }
    if (g_openWanted[0] && !g_locked) { fileOpen(g_openWanted); g_openWanted[0] = '\0'; }
    if (!g_wanted.on || g_locked) return;
    if (!since) since = timerMillis() | 1;
    if (g_browserStart && timerMillis() - since < 2000) return; // the one before has not read its address yet
    since = 0;
    deskBrowser(g_wanted.url, g_wanted.direct);
    kfree(g_wanted.url);
    g_wanted.url = nullptr;
    g_wanted.on = false;
}
static void openApp(Kind kind) { // there is one of each
    for (int i = TABBED; i < WINS; i++) if (g_wins[i].open && g_wins[i].kind == kind) { raise(i); return; }
    int at = newWindow(kind);
    if (at < 0) return;
    g_wins[at].open = false;
    windowMoves(at, [&] {
        g_wins[at].open = true;
        copyText(g_wins[at].title, sizeof(g_wins[at].title), kind == W_TASKS ? "Task manager" : kind == W_CODE ? "MrHakEditor" : kind == W_READ ? "Document" : kind == W_PLAY ? "Player" : "Settings");
        if (kind == W_CODE || kind == W_READ) place(g_wins[at], W * 78 / 100, workRect().h * 90 / 100); else if (kind == W_PLAY) place(g_wins[at], W * 64 / 100, workRect().h * 76 / 100); else place(g_wins[at], F * 52, F * 40);
        focus(at);
        paintAll();
        return at;
    });
}
static void taskManager() { openApp(W_TASKS); }
void ui::openCode(const char* path) { codeOpen(path); openApp(W_CODE); paint({0, 0, W, H}); }
void ui::openReader(const char* path) {
    readerOpen(path);
    openApp(W_READ);
    for (Win& w : g_wins) if (w.open && w.kind == W_READ) { copyText(w.title, sizeof(w.title), FileSystem::baseName(path)); paint(w.r); }
}
void ui::openPlayer(const char* path) {
    jukeOpen(path);
    openApp(W_PLAY);
    for (Win& w : g_wins) if (w.open && w.kind == W_PLAY) paint(within(w));
}
void ui::wholeScreen() { toggleFull(); }
const char* ui::clipText() { return g_clip ? g_clip : ""; }
static char* g_clips[12];               // what was copied, the newest first; g_clip is the first one
static int g_clipCount = 0;
void ui::clipSet(const char* text, size_t n) {
    char* t = static_cast<char*>(kmallocAny(n + 1));
    if (!t) return;
    memcpy(t, text, n); t[n] = '\0';
    int at = 0;                         // the same again only moves to the front
    while (at < g_clipCount && strcmp(g_clips[at], t)) at++;
    if (at < g_clipCount) kfree(g_clips[at]);
    else if (g_clipCount < 12) g_clipCount++;
    else kfree(g_clips[--at]);
    for (; at > 0; at--) g_clips[at] = g_clips[at - 1];
    g_clip = g_clips[0] = t;
}
static void clipsForget() { for (int i = 0; i < g_clipCount; i++) { memset(g_clips[i], 0, strlen(g_clips[i])); kfree(g_clips[i]); } g_clipCount = 0; g_clip = nullptr; }
void ui::openSettings() { openApp(W_SETTINGS); }
static void step(int by) {
    int win = tabsNow();
    if (!g_shows[win]) return;
    int at = static_cast<int>(g_shows[win] - g_consoles);
    for (int i = 0; i < CONSOLES; i++) { at = (at + by + CONSOLES) % CONSOLES; if (tabIn(g_consoles[at], win)) break; }
    goTo(&g_consoles[at]);
}
static void tabNumber(int win, int n) { for (Console& c : g_consoles) if (tabIn(c, win) && n-- == 0) { goTo(&c); return; } }
static void shutTab(Console& c) { c.closing = true; if (c.foreground) c.foreground->state = TASK_READY; }
static void closeTab(int win, int n) { for (Console& c : g_consoles) if (tabIn(c, win) && n-- == 0) { shutTab(c); return; } }

// ---------------------------------------------------------------------------
// Folder and picture windows, wallpaper
// ---------------------------------------------------------------------------
void ui::openFolder(const char* path) {
    for (int i = 1; i < WINS; i++) if (g_wins[i].open && g_wins[i].folder && strcmp(g_wins[i].folder->path, path) == 0) { raise(i); return; }
    int at = newWindow(W_FILES);
    if (at < 0) return;
    Win& w = g_wins[at];
    w.folder = folderOpen(path, false);
    if (!w.folder) { w.open = false; return; }
    w.open = false;
    windowMoves(at, [&] {
        w.open = true;
        place(w, F * 46, F * 30);
        w.folder->area = filesArea(w);
        focus(at);
        paintAll();
        return at;
    });
}
static Picture32* readPicture(const char* path) {
    Buffer b;
    b.limit = bigLimit();
    g_fs.read(path, b);
    const char* problem = nullptr;
    Picture32* p = b.len ? decodeImage(reinterpret_cast<const uint8_t*>(b.data), b.len, &problem) : nullptr;
    b.release();
    return p;
}
static bool mayRead(const char* path) {
    Cred me = g_cred;
    User u;
    if (userFind(DEFAULT_USER, &u)) g_cred = {u.uid, u.gid, false};
    Node* n = g_fs.find(path);
    bool ok = n && FileSystem::may(n, FileSystem::R);
    g_cred = me;
    return ok;
}
void ui::openPicture(const char* path) {
    Picture32* p = mayRead(path) ? readPicture(path) : nullptr;
    if (!p) { deskSay("This picture cannot be shown"); return; }
    int at = newWindow(W_PICTURE);
    if (at < 0) { freeImage(p); return; }
    Win& w = g_wins[at];
    w.whole = p;
    copyText(w.title, sizeof(w.title), FileSystem::baseName(path));
    int wide = p->w + 2 * F + 2 * U, high = p->h + 2 * F + g_titleH + U;
    if (wide < F * 20) wide = F * 20;
    if (high < F * 12) high = F * 12;
    w.open = false;
    windowMoves(at, [&] {
        w.open = true;
        place(w, wide, high);
        focus(at);
        paintAll();
        return at;
    });
}
int ui::themeCount() { return LAND_COUNT; }
int ui::themeNow() { return g_ownWall ? -1 : g_theme; }
bool ui::paleWall() { // some dots of the side where the icons stand
    if (!g_wall) return false;
    int sum = 0;
    for (int i = 0; i < 96; i++) { uint32_t c = g_wall[static_cast<size_t>(H * (i / 6 * 2 + 1) / 40) * static_cast<size_t>(W) + static_cast<size_t>(W * (i % 6 + 1) / 60)]; sum += static_cast<int>((c >> 16 & 255) * 3 + (c >> 8 & 255) * 6 + (c & 255)); }
    return sum > 96 * 10 * 150;
}
const char* ui::themeName(int i) { return LANDS[i].name; }
void ui::themeSet(int i) { static int to; to = i; crossfade([] { g_theme = to; g_ownWall = false; g_wallPicture[0] = '\0'; makeWallpaper(g_theme); }, 400); }
void ui::themeSample(int i, const Rect& r) { // the background in small, kept
    static uint32_t* kept[8];
    static Rect size;
    if (size.w != r.w || size.h != r.h) { for (uint32_t*& p : kept) { kfree(p); p = nullptr; } size = r; }
    if (!kept[i] && (kept[i] = static_cast<uint32_t*>(kmallocAny(static_cast<size_t>(r.w) * static_cast<size_t>(r.h) * 4)))) landPaint(LANDS[i], kept[i], r.w, r.h, r.w, 10);
    if (kept[i]) V->blit(r.x, r.y, r.w, r.h, kept[i], r.w); else V->fill(r.x, r.y, r.w, r.h, LANDS[i].low);
}
void ui::lookChange(bool dark, int accent) { static bool d; static int a; d = dark; a = accent; crossfade([] { lookSet(d, a); }); }
void ui::letters(int step) { if (V->zoom(step)) { termResized(); paintAll(); } }
void ui::nextWallpaper() {
    crossfade([] { g_theme = (g_theme + 1) % LAND_COUNT; g_ownWall = false; g_wallPicture[0] = '\0'; makeWallpaper(g_theme); }, 400);
    char t[48];
    formatText(t, sizeof(t), "Background: %s", LANDS[g_theme].name);
    deskSay(t);
}
bool ui::wallpaperFrom(const char* path) { // fills the screen; what is too much is cut off
    Picture32* p = mayRead(path) ? readPicture(path) : nullptr;
    if (!p) return false;
    int64_t w = W, h = static_cast<int64_t>(p->h) * W / p->w;
    if (h < H) { h = H; w = static_cast<int64_t>(p->w) * H / p->h; }
    Picture32* q = w < 20000 && h < 20000 ? scaleImage(p, static_cast<int>(w), static_cast<int>(h)) : nullptr;
    freeImage(p);
    if (!q) return false;
    crossfade([&] {
        int x0 = (q->w - W) / 2, y0 = (q->h - H) / 2;
        for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) {
            uint32_t c = x + x0 < q->w && y + y0 < q->h ? q->px[(y + y0) * q->w + x + x0] : 0;
            g_wall[y * W + x] = q->clear ? mix(C_DARK, c & 0xFFFFFF, static_cast<int>(c >> 24)) : c & 0xFFFFFF;
        }
        frostFrom(g_wall);
    }, 400);
    freeImage(q);
    g_ownWall = true;
    copyText(g_wallPicture, sizeof(g_wallPicture), path);
    return true;
}
void ui::lookAgain() {
    static uint32_t near = 0;
    uint32_t sum = static_cast<uint32_t>(g_bt.state) + g_bt.passkey * 31 + static_cast<uint32_t>(g_bt.seenCount * 64 + g_bt.mineCount * 1024 + g_bt.searching * 8 + g_bt.busy * 16);
    for (const char* p = g_bt.doing; *p; p++) sum = sum * 33 + static_cast<uint8_t>(*p);
    for (int i = 0; i < g_bt.mineCount; i++) sum = sum * 3 + g_bt.mine[i].linked;
    for (int i = 0; i < g_bt.seenCount; i++) sum = sum * 33 + static_cast<uint8_t>(g_bt.seen[i].name[0]);
    if (sum != near) { near = sum; for (Win& w : g_wins) if (w.open && w.kind == W_SETTINGS) paint(w.r); }
    static uint32_t sticks = 0;
    if (sticks != g_stickTurn) { sticks = g_stickTurn; for (Win& w : g_wins) if (w.open && w.kind == W_FILES) paint(w.r); }
    if (g_locked || !g_desk) return;
    if (folderLook(*g_desk)) paint(g_desk->area);
    for (int i = 1; i < WINS; i++) if (g_wins[i].open && g_wins[i].folder && folderLook(*g_wins[i].folder)) paint(g_wins[i].r);
    if (g_dockSeen != dockNow()) { g_dockSeen = dockNow(); paint(g_bar); }
}
void ui::aboutThis() {
    Dialog d;
    memset(&d, 0, sizeof(d));
    auto row = [&](const char* a, const char* b) { copyText(d.text[d.lines][0], 96, a); copyText(d.text[d.lines++][1], 96, b); };
    copyText(d.title, sizeof(d.title), "MrHakOS " MRHAKOS_VERSION);
    d.icon = G_LOGO;
    char t[96], size[16];
    row("System", sizeof(void*) == 8 ? "64-bit, written from scratch" : "32-bit, written from scratch");
    row("Processor", cpuName());
    humanSize(size, sizeof(size), static_cast<uint64_t>(g_ramKiB) << 10);
    row("Memory", size);
    formatText(t, sizeof(t), "%d x %d", W, H);
    row("Screen", t);
    row("Network", g_status.net);
    uint32_t m = timerMillis() / 60000;
    formatText(t, sizeof(t), "%u h %u min", m / 60, m % 60);
    row("Running for", t);
    openDialog(d);
}
void ui::openDialog(const Dialog& d) {
    moving([&] {
        g_ask = d; g_asking = true; g_spot = S_NONE; keysNow(); paintAll();
        Rect r = askRect();
        g_way = {{0, 0, 0, 0}, r, smaller(r, 94), r, 170, 0, 420, 0};
    });
}
static void closeDialog(bool yes) {
    moving([] { g_asking = false; g_spot = S_NONE; keysNow(); paintAll(); }, 120);
    if (g_ask.act == ACT_LEAVE_TOR && g_leaveTor) { if (yes) deskBrowser(g_leaveTor, true); memset(g_leaveTor, 0, strlen(g_leaveTor)); kfree(g_leaveTor); g_leaveTor = nullptr; g_ask.act = 0; return; }
    if (g_ask.act == ACT_LETTERS) { g_ask.act = 0; if (yes) lettersGet(); return; }
    if (yes && g_ask.yes) { if (g_ask.act == ACT_END) endChosen(); else fileAct(g_ask.act); }
}

// ---------------------------------------------------------------------------
// The menu
// ---------------------------------------------------------------------------
enum Action { A_FILES, A_TERM, A_WEB, A_CODE, A_TASKS, A_SETTINGS, A_COPY, A_PASTE, A_SMALL, A_LARGE, A_SHUT, A_FULL, A_WALL, A_ABOUT, A_LOCK, A_RESTART, A_OFF, A_RESTARTNOW, A_OFFNOW, A_SLEEP, A_SHOT };
static Rect spotRect(int s);
static void closeAir();
static void closeSlide();
static void closePane();
static void closeMenu() {
    closePane();
    closeAir();
    closeSlide();
    if (!g_menu.on) return;
    moving([] {
        g_menu.on = false;
        keysNow();
        paint(withShadow(g_menu.r));
        if (g_menu.main) paint(g_bar);
    }, 70);
}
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

// ---------------------------------------------------------------------------
// Loudness: a slider under the speaker in the bar
// ---------------------------------------------------------------------------
static struct { bool on; Rect r; int hot; } g_slide; // hot: 1 the speaker, 2 the slider. The battery uses the same panel for the brightness: g_slideCell
static Rect slideRect() {
    const Rect& at = g_slideCell ? g_cell : g_loud;
    int w = F * 18, h = g_slideCell ? (g_power.light < 0 ? F * 9 / 2 : F * 19 / 2) : F * 6, x = at.x + at.w - w;
    if (x < F / 3) x = F / 3;
    return {x, g_bar.y - h - F / 3, w, h};
}
static Rect slideMute() { return {g_slide.r.x + F / 2, g_slide.r.y + g_slide.r.h - F * 16 / 5, F * 5 / 2, F * 5 / 2}; }
static Rect slideTrack() { Rect m = slideMute(); int x = m.x + m.w + F; return {x, m.y, g_slide.r.x + g_slide.r.w - F * 3 / 2 - x, m.h}; } // as high as the hand needs
static void loudness(int percent, bool mute) { // now, and seen at once
    soundVolume(percent, mute);
    g_status.volume = g_mute ? -1 : g_volume;
    if (!g_full) paint(g_bar);
    if (g_slide.on) paint(g_slide.r);
}
static void slideTo(int x) {
    Rect t = slideTrack();
    if (g_slideCell) { powerLight(((x - t.x) * 100 + t.w / 2) / t.w); paint(g_slide.r); return; }
    loudness(((x - t.x) * 100 + t.w / 2) / t.w, false);
}
static int slideAt(int x, int y) {
    if (g_slideCell && g_power.light < 0) return 0;
    Rect t = slideTrack();
    t.x -= F * 2 / 3; t.w += F * 4 / 3;
    return inside(slideMute(), x, y) ? 1 : inside(t, x, y) ? 2 : 0;
}
static void closeSlide() {
    if (!g_slide.on) return;
    moving([] { g_slide.on = false; keysNow(); paint(withShadow(g_slide.r)); paint(g_bar); }, 80);
}
static void openSlide(bool cell = false) {
    g_slideCell = cell;
    moving([] {
        g_slide.on = true;
        g_slide.hot = 0;
        g_slide.r = slideRect();
        g_spot = S_NONE;
        keysNow();
        paint(withShadow(g_slide.r));
        paint(g_bar);
        dropsDown(g_slide.r);
    });
}
static void slideKey(char k) {
    if (k == 27 || k == '\n') closeSlide();
    else if (g_slideCell) { if (k == KEY_UP || k == KEY_RIGHT || k == '+' || k == KEY_DOWN || k == KEY_LEFT || k == '-') { powerLight(g_power.light + (k == KEY_UP || k == KEY_RIGHT || k == '+' ? 5 : -5)); paint(g_slide.r); } }
    else if (k == KEY_UP || k == KEY_RIGHT || k == '+') { loudness(g_volume + 5, false); cuePlay(CUE_STEP); }
    else if (k == KEY_DOWN || k == KEY_LEFT || k == '-') { loudness(g_volume - 5, g_mute); cuePlay(CUE_STEP); }
    else if (k == ' ' || k == 'm') loudness(g_volume, !g_mute);
}
static void drawSlide() {
    const Rect& p = g_slide.r;
    if (!seen(withShadow(p))) return;
    shadow(p);
    panel(p, 9 * U, PANEL);
    int base = baseIn(p.y + F / 2, F * 2);
    if (g_slideCell) {
        const PowerState& s = g_power;
        char t[48];
        say(p.x + F, base, "Battery", STRONG, 1 << 20, BOLD);
        if (s.percent >= 0) formatText(t, sizeof(t), "%d%%", s.percent); else copyText(t, sizeof(t), "Unknown");
        say(p.x + p.w - F - width(t), base, t, s.percent >= 0 && s.percent <= 15 && !s.plugged ? RED : TEXT);
        if (s.minutes >= 0) formatText(t, sizeof(t), "%d h %02d min until it is %s", s.minutes / 60, s.minutes % 60, s.charging ? "full" : "empty");
        else copyText(t, sizeof(t), s.charging ? "Charging" : s.plugged ? "Plugged in" : "In use");
        say(p.x + F, base + F * 7 / 4, t, SOFT);
        if (s.light < 0) return;
        const Rect m = slideMute(), k = slideTrack();
        say(p.x + F, m.y - F * 2 / 5, "Brightness", STRONG, 1 << 20, BOLD);
        const int cx = m.x + m.w / 2, cy = m.y + m.h / 2, at = k.w * s.light / 100, thick = F * 2 / 5, knob = g_slide.hot == 2 || g_drag == D_LOUD ? F * 13 / 10 : F * 11 / 10;
        ring(cx, cy, F * 4 / 5, 2 * U, TEXT, TEXT); // a sun
        for (int i = 0; i < 4; i++) { const int dx = i & 1 ? 0 : i ? -1 : 1, dy = i & 1 ? i - 2 : 0; V->fill(cx + dx * F * 3 / 4 - U, cy + dy * F * 3 / 4 - U, 2 * U, 2 * U, TEXT); }
        box(k.x, cy - thick / 2, k.w, thick, thick / 2, KNOB);
        if (at > thick) box(k.x, cy - thick / 2, at, thick, thick / 2, ACCENT);
        box(k.x + at - knob / 2, cy - knob / 2, knob, knob, knob / 2, g_dark ? STRONG : ACCENT);
        return;
    }
    say(p.x + F, base, "Sound", STRONG, 1 << 20, BOLD);
    char t[8];
    if (g_mute) copyText(t, sizeof(t), "Off"); else formatText(t, sizeof(t), "%d%%", g_volume);
    say(p.x + p.w - F - width(t), base, t, g_mute ? SOFT : TEXT);
    Rect m = slideMute(), s = slideTrack();
    if (g_slide.hot == 1) box(m, 13 * U, HOT);
    speakerIcon(m.x + m.w / 2 - F / 6, m.y + m.h / 2, g_mute ? -1 : g_volume, TEXT);
    int cy = s.y + s.h / 2, thick = F * 2 / 5, at = s.w * g_volume / 100, knob = g_slide.hot == 2 || g_drag == D_LOUD ? F * 13 / 10 : F * 11 / 10;
    box(s.x, cy - thick / 2, s.w, thick, thick / 2, KNOB);
    if (at > thick) box(s.x, cy - thick / 2, at, thick, thick / 2, g_mute ? SOFT : ACCENT);
    box(s.x + at - knob / 2, cy - knob / 2, knob, knob, knob / 2, g_mute ? SOFT : g_dark ? STRONG : ACCENT);
}
static bool slideOpen() { return g_slide.on; }
static bool panelOpen() { return g_air.on || g_slide.on || g_pane.on; } // one of those at the bar
static Rect panelPlace() { return withShadow(g_air.on ? g_air.r : g_slide.on ? g_slide.r : g_pane.r); }

static bool g_mainNext = false;
void ui::popup(const MenuItem* items, int n, int x, int y) {
    closeMenu();
    g_menu.count = n > 12 ? 12 : n;
    int w = 0, h = F;
    for (int i = 0; i < g_menu.count; i++) {
        g_menu.item[i] = items[i];
        int l = width(items[i].label) + width(items[i].hint) + F * 4;
        if (l > w) w = l;
        h += itemH() + (i && items[i].flags & M_LINE ? F / 2 : 0);
    }
    if (w < F * 13) w = F * 13;
    if (g_mainNext) { w = mainW(); h = mainH(); }
    if (x + w > W - F / 4) x = x - w > 0 ? x - w : W - F / 4 - w;
    if (y + h > g_bar.y) y = y - h > 0 ? y - h : g_bar.y - F / 4 - h;
    if (y < 0) y = 0;
    g_menu.r = {x, y, w, h};
    g_menu.pick = -1;
    g_menu.main = g_mainNext;
    moving([] {
        g_menu.on = true;
        int lit = g_spot;
        g_spot = S_NONE;
        keysNow();
        paint(spotRect(lit));
        paint(withShadow(g_menu.r));
        dropsDown(g_menu.r);
    });
}
static void mainMenu() {
    static const MenuItem M[] = {{"Files", "", A_FILES, 0}, {"Terminal", "Ctrl+T", A_TERM, 0}, {"Browser", "", A_WEB, 0}, {"MrHakEditor", "", A_CODE, 0}, {"Task manager", "Ctrl+Shift+Esc", A_TASKS, 0}, {"Settings", "", A_SETTINGS, 0},
        {"Full screen", "F11", A_FULL, M_LINE}, {"Screenshot", "PrtSc", A_SHOT, 0}, {"About", "", A_ABOUT, 0}, {"Lock", "Ctrl+Alt+L", A_LOCK, M_LINE}, {"Restart", "", A_RESTART, 0}, {"Switch off", "", A_OFF, M_RED}};
    g_keepKeys = true;
    closeMenu();
    moving([] {
        g_mainNext = true;
        popup(M, 12, (W - mainW()) / 2, g_bar.y - F / 3 + 1);
        g_mainNext = false;
        g_menu.pick = 0;
        paint(g_bar);
    });
    g_keepKeys = false;
    keysNow();
}
static void powerMenu() {
    static const MenuItem M[] = {{"Lock", "Ctrl+Alt+L", A_LOCK, 0}, {"Sleep", "", A_SLEEP, 0}, {"Restart", "", A_RESTART, M_LINE}, {"Switch off", "", A_OFF, M_RED}};
    popup(M, 4, W - F / 3, g_bar.y - F / 3 + 1);
}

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

// ---------------------------------------------------------------------------
// Mouse in the text: select, copy, paste
// ---------------------------------------------------------------------------
static bool wordCell(int64_t m) { uint32_t c = V->markedCell(m) & 0xFFFF; return c > ' ' && c != '\'' && c != '"' && c != '(' && c != ')' && c != 0x2502; }
static void copyMarked() {
    const Grid& q = g_shown->grid;
    int64_t from = q.markFrom < q.markTo ? q.markFrom : q.markTo, to = q.markFrom < q.markTo ? q.markTo : q.markFrom;
    Buffer b;
    for (int64_t line = from >> 10; line <= to >> 10; line++) {
        int c0 = line == from >> 10 ? static_cast<int>(from & 1023) : 0, c1 = line == to >> 10 ? static_cast<int>(to & 1023) : V->columns() - 1, end = c0;
        for (int c = c0; c <= c1; c++) if ((V->markedCell(line << 10 | c) & 0xFFFF) > ' ') end = c + 1;
        for (int c = c0; c < end; c++) { uint32_t v = V->markedCell(line << 10 | c) & 0xFFFF; char t = v >= ' ' && v < 0x7F ? static_cast<char>(v) : v ? '?' : ' '; b.append(&t, 1); }
        if (line < to >> 10 && end < V->columns()) b.append("\n"); // a full line goes on in the next
    }
    if (b.len) {
        clipSet(b.text(), b.len);
    }
    b.release();
}
static void pasteInto(Console* c) { if (g_clip && !pasting(c)) typeInto(c, g_clip); }
void deskPaste(bool lines) { // for a program with a window of its own: the browser
    Console* c = console();
    if (!g_clip || pasting(c)) return;
    typeInto(c, g_clip);
    if (!lines && c->paste) { char* p = c->paste; size_t n = strlen(p); while (n && (p[n - 1] == '\n' || p[n - 1] == '\r')) p[--n] = '\0'; for (; *p; p++) if (*p == '\n' || *p == '\r' || *p == '\t') *p = ' '; }
}
#include "desktop_pane.inc"

static bool viewEvent(int kind, int value, int x, int y) {
    TabView* v = shownView();
    if (!v || g_menu.on || g_asking || panelOpen()) return false;
    Rect r = viewRect();
    uint8_t next = static_cast<uint8_t>((v->in + 1) & 31);
    if ((inside(r, x, y) || kind == 1) && next != v->out) { v->events[v->in] = {static_cast<uint8_t>(kind), static_cast<uint8_t>(value), static_cast<int16_t>(x - r.x), static_cast<int16_t>(y - r.y)}; v->in = next; }
    return true;
}

// ---------------------------------------------------------------------------
// What is under the pointer
// ---------------------------------------------------------------------------
static int windowAt(int x, int y) { // with a small rim to take hold of
    for (int i = g_orders; i-- > 0;) {
        const Win& w = g_wins[g_order[i]];
        int rim = w.max ? 0 : 5 * U;
        if (!w.min && inside({w.r.x - rim, w.r.y - rim, w.r.w + 2 * rim, w.r.h + 2 * rim}, x, y)) return g_order[i];
    }
    return -1;
}
static int sidesAt(const Win& w, int x, int y) {
    if (w.max) return 0;
    const Rect& r = w.r;
    int in = 5 * U, s = (x < r.x + in ? 1 : 0) | (x >= r.x + r.w - in ? 2 : 0) | (y < r.y + 4 * U ? 4 : 0) | (y >= r.y + r.h - in ? 8 : 0), far = 16 * U;
    if (s & 12) s |= (x < r.x + far ? 1 : 0) | (x >= r.x + r.w - far ? 2 : 0); // the corners are easier to hit
    if (s & 3) s |= (y < r.y + far ? 4 : 0) | (y >= r.y + r.h - far ? 8 : 0);
    return s;
}
static int partAt(int at, int x, int y) {
    const Win& w = g_wins[at];
    if (sidesAt(w, x, y)) return 0;
    for (int k = 0; k < 3; k++) if (inside(winButton(w, k), x, y)) return P_MIN + k;
    if (at < TABBED) {
        int n = tabCount(at);
        if (tabRoom() && inside(tabRect(at, n), x, y)) return P_PLUS;
        for (int i = 0; i < n; i++) { Rect t = tabRect(at, i); if (inside(t, x, y)) return (x > t.x + t.w - F * 3 / 2 ? P_TABSHUT : P_TAB) + i; }
    } else if (w.kind == W_FILES) {
        for (int k = 0; k < 2; k++) if (inside(toolButton(w, k), x, y)) return P_BACK + k;
        if (inside(pathBox(w), x, y)) {
            static Crumb c[CRUMBS];
            for (int i = g_path.win == at ? 0 : crumbs(w, c); i-- > 0;) if (c[i].w && inside({c[i].x, pathBox(w).y, c[i].w, pathBox(w).h}, x, y)) return P_CRUMB + i;
            return P_PATH;
        }
        if (sideW(w)) for (int i = 0; i < placeCount(); i++) if (inside(placeRect(w, i), x, y)) return i >= PLACE_COUNT && inside(ejectRect(w, i), x, y) ? P_EJECT + i - PLACE_COUNT : P_PLACE + i;
        int i = folderAt(*w.folder, x, y);
        if (i >= 0 && i < S_WIN - P_ITEM) return P_ITEM + i;
    } else if (isApp(w) && inside(within(w), x, y)) { int i = appAt(appOf(w), within(w), x, y); return i ? P_ITEM + i : 0; }
    return 0;
}
static int spotAt(int x, int y) {
    if (g_locked) {
        if (inside(loginPower(0), x, y)) return S_AGAIN;
        if (inside(loginPower(1), x, y)) return S_OFF;
        if (g_setup && g_step != ST_NAME) {
            if (g_store.job) return S_NONE;
            if (g_step == ST_UNLOCK) { Rect k = sureBack(); k.w = F * 9; return inside(sureGo(), x, y) ? S_GO : inside(k, x, y) ? S_BACK : S_NONE; }
            if (g_step == ST_DISKS) { for (int i = 0; i < g_diskCount; i++) if (inside(diskRow(i), x, y)) return S_DISK + i; return inside(disksBack(), x, y) ? S_BACK : S_NONE; }
            if (g_step == ST_WORKS && g_install.state == IN_FAILED) return inside(sureGo(), x, y) ? S_BACK : S_NONE;
            return g_step == ST_LOOKS || (g_step == ST_WORKS && g_install.state == IN_WORKS) ? S_NONE : inside(sureGo(), x, y) ? S_GO : inside(sureBack(), x, y) ? S_BACK : S_NONE;
        }
        if (g_setup && !g_bootedDisk && !g_message[0] && inside(installLink(), x, y)) return S_INSTALL;
        if (g_setup && keepRoom() && inside(setupKeep(), x, y)) return S_KEEP;
        if (g_setup) return inside(setupName(), x, y) ? S_NAME : inside(setupWord(), x, y) ? S_WORD : inside(setupGo(), x, y) ? S_GO : inside(setupSkip(), x, y) ? S_SKIP : S_NONE;
        if (!userHasPassword(DEFAULT_USER)) return inside(loginField(), x, y) ? S_GO : S_NONE;
        return inside(loginGo(), x, y) ? S_GO : g_wordLen && inside(loginEye(), x, y) ? S_EYE : S_NONE;
    }
    if (g_menu.on || (g_air.on && inside(g_air.r, x, y)) || (g_slide.on && inside(g_slide.r, x, y)) || (g_pane.on && inside(g_pane.r, x, y)) || g_shoot) return S_NONE;
    if (g_asking) return inside(askButton(0), x, y) ? S_NO : g_ask.yes && inside(askButton(1), x, y) ? S_YES : S_NONE;
    if (g_full) { const int i = g_fullAt >= TABBED ? appAt(appOf(g_wins[g_fullAt]), {0, 0, W, H}, x, y) : 0; return i ? S_WIN * (g_fullAt + 1) + P_ITEM + i : S_NONE; }
    if (onBar(x, y)) return inside(menuSlot(), x, y) ? S_MENU : inside(dockRect(), x, y) ? S_DOCK + (x - dockRect().x) / dockItem(0).w : inside(g_powerAt, x, y) ? S_POWER : inside(g_clockAt, x, y) ? S_CLOCK : g_meters.w && inside(g_meters, x, y) ? S_METERS : g_loud.w && inside(g_loud, x, y) ? S_VOLUME : g_cell.w && inside(g_cell, x, y) ? S_CELL : inside(g_netAt, x, y) ? S_NET : S_NONE;
    int at = windowAt(x, y);
    if (at >= 0) { int p = partAt(at, x, y); return p ? S_WIN * (at + 1) + p : S_NONE; }
    int i = g_desk ? folderAt(*g_desk, x, y) : -1;
    return i >= 0 ? S_ICON + i : S_NONE;
}
static Rect spotRect(int s) {
    if (s == S_NONE) return {0, 0, 0, 0};
    if (s < S_GO) return g_bar;
    if (s < S_NO) return loginBand();
    if (s < S_DOCK) return askRect();
    if (s < S_WIN) { Rect d = dockRect(); return {0, d.y - F * 3, d.x + d.w + F * 6, H - d.y + F * 3}; }
    if (s >= S_ICON) return g_desk && s - S_ICON < g_desk->count ? folderCell(*g_desk, s - S_ICON) : Rect{0, 0, 0, 0};
    const Win& w = g_wins[s / S_WIN - 1];
    int p = s % S_WIN;
    if (!w.open) return {0, 0, 0, 0};
    if (p >= P_ITEM && isApp(w)) return within(w);
    if (p >= P_ITEM) return w.folder && p - P_ITEM < w.folder->count ? folderCell(*w.folder, p - P_ITEM) : Rect{0, 0, 0, 0};
    if (p == P_PATH || p >= P_CRUMB) return pathBox(w);
    if (p >= P_EJECT) return placeRect(w, p - P_EJECT + PLACE_COUNT);
    if (p >= P_PLACE) return placeRect(w, p - P_PLACE);
    if (p == P_BACK || p == P_UP) return toolButton(w, p - P_BACK);
    return {w.r.x, w.r.y, w.r.w, g_titleH};
}
static void hover() {
    bool still = g_drag != D_NONE && g_drag != D_PULL;
    int now = still ? g_spot : V->pointerOn ? spotAt(g_mouseX, g_mouseY) : S_NONE;
    if (now == g_spot) return;
    int old = g_spot;
    g_spot = now;
    paint(spotRect(old));
    paint(spotRect(now));
}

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

// ---------------------------------------------------------------------------
// What changes by itself
// ---------------------------------------------------------------------------
static void motions() { // what moves without stopping anything: the dock and the message
    static uint32_t last = 0;
    uint32_t now = timerMillis(), gone = now - last;
    if (gone < 15) return;
    last = now;
    if (gone > 60) gone = 60;
    bool dock = false;
    for (int i = 0; i < APPS; i++) {
        const int far = g_spot - S_DOCK - i;
        int to = g_spot < S_DOCK || g_spot >= S_DOCK + APPS ? 0 : !far ? 256 : far == 1 || far == -1 ? 80 : 0, by = g_animate ? static_cast<int>(gone) * 256 / 150 : 256, is = g_lift[i];
        int next = is < to ? (is + by > to ? to : is + by) : is - by < to ? to : is - by;
        if (next != is) { g_lift[i] = next; dock = true; }
        if (g_hopMs[i]) { dock = true; if (!g_animate || now - g_hopMs[i] >= HOP) g_hopMs[i] = 0; }
    }
    if (g_trayMoved && !g_locked && !g_full) { g_trayMoved = false; paint(g_bar); }
    if (dock && !g_locked && !g_full) paint(spotRect(S_DOCK));
    if (!g_noteMs) return;
    if (g_noteEndMs) { if (!g_animate || now - g_noteEndMs >= static_cast<uint32_t>(NOTE_OUT)) noteEnds(); }
    else if (now - g_noteMs > 3500) { if (g_animate) g_noteEndMs = now | 1; else noteEnds(); }
    if (noteMoves()) paint(noteArea());
}
void deskTick() {
    static uint32_t lastMs = 0, titles = 0;
    if (!g_active || g_quiet) return;
    cueTidy();
    if (g_moved) { g_moved = false; V->pointerOn = true; jukeMoved(); }
    if (V->pointerOn) V->movePointer(g_mouseX, g_mouseY);
    if (g_locked) {
        if (g_loginMs) {
            if (timerMillis() - g_loginMs > 700) g_loginMs = 0;
            paintAll();
        } else if (g_shakeMs && timerMillis() - g_shakeMs < 480) paint(loginBand());
        if (g_step == ST_WORKS && (g_partSeen != g_install.part || g_stateSeen != g_install.state)) { g_partSeen = g_install.part; g_stateSeen = g_install.state; paint(loginBand()); }
        if (g_caps != keyCaps()) { g_caps = keyCaps(); paint(loginBand()); }
    }
    watchText();
    if (termSeen() && !g_full && g_thumb != thumbNow()) paint(scrollRect());
    if (TabView* v = shownView()) {
        Rect r = viewRect();
        bool in = V->pointerOn && !panelOpen() && !g_menu.on && !g_asking && inside(r, g_mouseX, g_mouseY) && (g_full || windowAt(g_mouseX, g_mouseY) == WEB) && (g_full || !onBar(g_mouseX, g_mouseY));
        v->mouseX = in ? g_mouseX - r.x : -1;
        v->mouseY = in ? g_mouseY - r.y : -1;
        if (v->changed) {
            v->changed = false;
            if (g_viewHidden) paint(r); else { V->lift(); drawView(); V->drop(); }
        }
    }
    sampleSystem();
    static uint32_t sample = 0;
    if (sample != g_load.number) { sample = g_load.number; if (!g_locked && !g_full) { paint(g_meters); for (Win& w : g_wins) if (w.open && !w.min && isApp(w) && !g_asking) paint(within(w)); } }
    motions();
    if (timerMillis() - lastMs < 250) return;
    lastMs = timerMillis();
    lookAgain();
    Status s;
    readStatus(s);
    if (memcmp(&s, &g_status, sizeof(s))) {
        Status old = g_status;
        g_status = s;
        if (g_locked) paintAll(); else if (!g_full) paint(g_bar);
        if (g_air.on) paintAir();
        if (g_slide.on) { if (!(g_slideCell ? g_cell : g_loud).w) closeSlide(); else paint(g_slide.r); }
        if (strcmp(old.tor, s.tor)) deskSay(!s.tor[0] ? "Tor is off" : strcmp(s.tor, "Tor") ? "Connecting to Tor" : "Tor protects everything you do now");
        else if (strcmp(old.net, s.net) && strcmp(s.net, "Connecting")) deskSay(s.link == L_NONE ? "The network connection is gone" : "Connected to the network");
    }
    uint32_t sum = 5381;
    for (Console& c : g_consoles) for (const char* p = c.open ? c.title : "-"; *p; p++) sum = sum * 33 + static_cast<uint8_t>(*p);
    if (sum != titles) { titles = sum; if (!g_full) for (int k = 0; k < TABBED; k++) if (tabSeen(k)) paint({g_wins[k].r.x, g_wins[k].r.y, g_wins[k].r.w, g_titleH}); }
}
static void clearUp() {
    for (Console& c : g_consoles) if (c.ended) {
        int win = homeOf(&c);
        bool front = &c == g_shows[win];
        c.open = c.web = false;
        V->removeGrid(&c.grid);
        kfree(c.paste);
        if (c.view) { kfree(c.view->px); kfree(c.view); c.view = nullptr; }
        c.paste = nullptr;
        c.ended = c.closing = false;
        if (!front) { if (tabSeen(win)) moving([&] { paint(g_wins[win].r); }); continue; }
        windowMoves(win, [&] {
            Console* next = nullptr;
            for (Console& o : g_consoles) if (tabIn(o, win) && (!next || &o < &c)) next = &o;
            g_shows[win] = next;
            if (!next) { // the window goes with its last tab
                if (g_drag == D_WORDS || (g_drag && g_dragWin == win)) g_drag = D_NONE;
                g_wins[win].open = false;
                if (g_full && g_fullAt == win) { g_full = false; fitTerminal(); }
                int n = 0;
                for (int i = 0; i < g_orders; i++) if (g_order[i] != win) g_order[n++] = g_order[i];
                g_orders = n;
                if (g_front_ == win) focusNext();
            }
            showText();
            keysNow();
            paintAll();
            return win;
        });
    }
}

// The lines of the boot screen are those of the background: the land fills in between them.
static void opening() {
    const int cx = W / 2, cy = H * 2 / 5, first = H / 15, last = root(static_cast<uint32_t>(cx * cx + (H - cy) * (H - cy))) + 2, rim = 3 * U;
    uint32_t start = timerMillis();
    for (int done = 0; done < last;) {
        int t = static_cast<int>(timerMillis() - start), p = t < 300 ? t : 300, r = first + (last - first) * p / 300 * p / 300;
        if (keyWaiting() || r > last) r = last;
        if (r <= done) { cpuRelax(); continue; }
        for (int y = cy - r < 0 ? 0 : cy - r; y < H && y <= cy + r; y++) {
            int dy = y - cy, q = r * r - dy * dy, k = done * done - dy * dy;
            int out = root(static_cast<uint32_t>(q)), in = k > 0 ? root(static_cast<uint32_t>(k)) : 0;
            for (int side = 0; side < 2; side++) {
                int x0 = side ? cx + in : cx - out, x1 = side ? cx + out : cx - in;
                if (x0 < 0) x0 = 0;
                if (x1 > W) x1 = W;
                if (x1 > x0) V->blit(x0, y, x1 - x0, 1, g_wall + static_cast<size_t>(y) * static_cast<size_t>(W) + x0, W);
            }
            int inner = q - 2 * r * rim, edge = r == last ? out : inner > 0 ? root(static_cast<uint32_t>(inner)) : 0; // a bright rim leads the way
            V->fill(cx - out, y, out - edge, 1, ACCENT);
            V->fill(cx + edge, y, out - edge, 1, ACCENT);
        }
        pollKeyboard();
        done = r == last ? last : r - rim - 1 > 0 ? r - rim - 1 : 1;
    }
}
static void keys() {
    while (char k = getLastKey()) {
        if (g_locked) { loginKey(k); if (g_front != &g_deskKeys) break; }
        else if (g_list.on) {
            if (k == KEY_RIGHT || k == '\t' || k == KEY_DOWN) listStep(1, true);
            else if (k == KEY_LEFT || k == KEY_UP) listStep(-1, true);
            else listEnd(k == '\n' ? g_list.pick : -1);
        }
        else if (g_menu.on) {
            if (k == KEY_DOWN || k == '\t') menuStep(g_menu.main && k == KEY_DOWN ? MAIN_ROW : 1);
            else if (k == KEY_UP) menuStep(g_menu.main ? -MAIN_ROW : -1);
            else if (g_menu.main && (k == KEY_LEFT || k == KEY_RIGHT)) menuStep(k == KEY_LEFT ? -1 : 1);
            else if (k == '\n') { if (g_menu.pick >= 0) act(g_menu.item[g_menu.pick].act); }
            else if (g_menu.main && k > ' ' && k < 0x7F) { openPane(PANE_SEEK); paneKey(k); }
            else closeMenu();
        } else if (g_shoot) { if (k == 27) shootEnd(false); }
        else if (g_pane.on) paneKey(k);
        else if (g_slide.on) slideKey(k);
        else if (g_air.on) airKey(k);
        else if (g_asking) { if (k == '\n') closeDialog(g_ask.yes != nullptr); else if (k == 27 || k == '\b') closeDialog(false); }
        else if (g_front_ < 0) { if (g_desk) folderKey(*g_desk, k); }
        else if (g_path.win == g_front_) pathKey(k);
        else if (g_wins[g_front_].kind == W_FILES && static_cast<uint8_t>(k) == KEY_CTRL + 12) pathStart(g_front_);
        else if (isApp(g_wins[g_front_])) { appKey(appOf(g_wins[g_front_]), k); if (g_front_ >= 0) paint(placeNow(g_front_)); }
        else if (g_wins[g_front_].folder) { folderKey(*g_wins[g_front_].folder, k); }
        else if (g_wins[g_front_].kind == W_PICTURE && k == 27) closeWindow(g_front_);
    }
}
static void deskKeyPressed(int value) {
    if (value >= DESK_PLAY && value <= DESK_SONG_STOP) { jukeMedia(value == DESK_PLAY ? 0 : value == DESK_SONG_NEXT ? 1 : value == DESK_SONG_BEFORE ? -1 : 2); return; }
    if (value == DESK_SWITCHED) { listEnd(g_list.pick); return; }
    if (value == DESK_UNSWITCH) { listEnd(-1); return; }
    if (g_asking && value != DESK_LOCK) { if (value != DESK_MENU && value != DESK_CONTEXT) return; }
    if (value == DESK_SWITCH || value == DESK_SWITCHBACK || value == DESK_ALL) {
        closeMenu();
        if (!g_drag) listStep(value == DESK_SWITCH ? 1 : value == DESK_ALL ? 0 : -1, value == DESK_ALL);
        return;
    }
    listEnd(-1);
    if (g_shoot && value != DESK_LOCK) return;
    if (value == DESK_SHOT || value == DESK_SHOTWIN) { shootAll(value == DESK_SHOTWIN); return; } // with an open menu, too
    if (value == DESK_SHOTPART) { shootPart(); return; }
    if (value == DESK_CLIPS || value == DESK_NEWS) { const int kind = value == DESK_CLIPS ? PANE_CLIPS : PANE_NEWS; if (g_asking) return; if (g_pane.on && g_pane.kind == kind) closePane(); else openPane(kind); return; }
    if (value == DESK_MENU) { if (g_menu.on || g_pane.on) closeMenu(); else if (!g_asking) mainMenu(); return; }
    if (value == DESK_CONTEXT) { menuKey(); return; }
    if (value == DESK_BACK || value == DESK_FORWARD) { if (g_front_ == WEB && shownView()) consolePush(g_page, value == DESK_BACK ? KEY_PGUP : KEY_PGDN); else if (g_front_ == TERM) V->view(value == DESK_BACK ? V->lines() / 2 : -V->lines() / 2); return; }
    closeMenu();
    if (g_asking) return;
    if (value == DESK_FULL) toggleFull();
    else if (value == DESK_NEW) { if (g_front_ == WEB) deskBrowser(nullptr); else newTab(); }
    else if (value == DESK_NEXT) step(1);
    else if (value == DESK_BEFORE) step(-1);
    else if (value == DESK_LOCK) lock();
    else if (value == DESK_TASKS) taskManager();
    else if (value == DESK_SHOW) showDesk();
    else if (value >= DESK_LEFT && value <= DESK_DOWN) toSide(value);
    else if (value == DESK_FILES) openFolder(HOME_DIR);
    else if (value == DESK_TERMINAL) newTab();
    else if (value == DESK_WEB) deskBrowser(nullptr);
    else if (value == DESK_SETTINGS) openSettings();
    else if (value == DESK_CLOSE) { if (g_front_ >= TABBED) closeWindow(g_front_); else if (g_front_ >= 0 && g_shows[g_front_]) shutTab(*g_shows[g_front_]); }
    else tabNumber(tabsNow(), value - DESK_TAB);
}
void termSplash(bool on);               // terminal.cpp
static volatile bool g_offAsked = false;
void deskOff() { g_offAsked = true; }
static void asleep() { // the computer sleeps: locked and black until it wakes up
    lock();
    V->lift();                          // the pointer goes, too
    const bool pointer = V->pointerOn;
    V->pointerOn = false;
    V->setClip({0, 0, W, H});
    V->fill(0, 0, W, H, 0);
    V->flush();
    while (powerResting()) { pollKeyboard(); netTick(); cpuRelax(); }
    V->pointerOn = pointer;
    g_eventOut = g_eventIn;
    paintAll();
}
static void deskTask(void*) {
    g_mouseX = W / 2; g_mouseY = H / 2;
    // The first terminal is made again when it is wanted, by a shell of its own.
    g_consoles[0].open = false;
    V->removeGrid(&g_consoles[0].grid);
    taskCurrent()->console = &g_deskKeys;
    g_deskKeys.foreground = taskCurrent();
    readStatus(g_status);
    V->show(nullptr);
    V->setClip({0, 0, 0, 0});           // the picture of the boot animation stays
    const int bar = F * 7 / 2;
    g_bar = {0, H - bar, W, bar};
    g_titleH = F * 23 / 10;
    g_wins[TERM].r = g_wins[WEB].r = workRect();
    fitTerminal();
    filesStart();
    g_desk = folderOpen(placePath(1), true);
    if (g_desk) { Rect a = workRect(); g_desk->area = {F / 2, a.y + F / 2, W - F, a.h - F / 2}; folderLook(*g_desk); }
    V->setClip({0, 0, W, H});
    opening();
    keysTo(&g_deskKeys);
    termSplash(false);
    g_loginMs = timerMillis() | 1;
    g_active = true;
    mouseStart();
    for (;;) {
        pollKeyboard();
        Serial::pollConsole();
        netTick();
        if (powerResting()) asleep();
        if (g_offAsked) { g_offAsked = false; act(A_OFF); }
        drag();
        holding();
        hover();
        static bool held = false;       // the left button, as far as the windows know
        while (g_eventOut != g_eventIn) {
            volatile Event& at = g_events[g_eventOut];
            uint8_t kind = at.kind;
            int value = at.value, x = at.x, y = at.y;
            g_eventOut = static_cast<uint8_t>((g_eventOut + 1) & 63);
            if (kind == E_PRESS) { if (!value) held = true; press(value, x, y); }
            else if (kind == E_RELEASE) { if (!value) held = false; release(value, x, y); }
            else if (g_locked) continue;
            else if (kind == E_WHEEL) wheel(value - 128, x, y);
            else deskKeyPressed(value);
        }
        if (held && !(g_buttons & 1)) { held = false; release(0, g_mouseX, g_mouseY); } // that it was let go got lost
        if (g_menu.on && V->pointerOn) {
            static int px = 0, py = 0;
            int i = menuAt(g_mouseX, g_mouseY);
            if ((px != g_mouseX || py != g_mouseY) && i >= 0) choose(i);
            px = g_mouseX; py = g_mouseY;
        }
        if (g_pane.on && V->pointerOn) paneHover();
        if (g_slide.on && V->pointerOn && !g_drag) { int at = slideAt(g_mouseX, g_mouseY); if (at != g_slide.hot) { g_slide.hot = at; paint(g_slide.r); } }
        if (g_air.on && V->pointerOn) { int at = airAt(g_mouseX, g_mouseY); if (at != g_air.hot) { g_air.hot = at; paint(g_air.r); } }
        airDone();
        if (!g_locked) for (Win& w : g_wins) if (Rect what; w.open && !w.min && w.kind == W_PLAY && !(g_full && &w != &g_wins[g_fullAt]) && jukeNews(within(w), &what)) paint(what);
        if (readerNews() && !g_locked) for (Win& w : g_wins) if (w.open && !w.min && w.kind == W_READ) paint(within(w));
        storeCheck();
        listCheck();
        keys();
        wantedTab();
        leaveTorAsk();
        lettersQuestion();
        clearInterruptRequest();
        clearUp();
        cpuRelax();
    }
}
bool deskStart() { return taskStart(deskTask, nullptr, "desktop", 256u << 10) != nullptr; }
