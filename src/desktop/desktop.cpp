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

struct Picture32 { uint32_t* px; int w, h, ownW, ownH; bool clear; uint8_t* source; size_t sourceLen; bool loose; }; // as in page.hpp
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

#include "desktop_bar.inc"
#include "desktop_inside.inc"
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

#include "desktop_login.inc"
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
int g_browserWay = 0, g_searchWith = 0;
static char* g_leaveTor = nullptr;       // waits for the question, then for the answer
static bool g_leaveAsked = false;
void deskLeaveTor(const char* url) {
    if (g_leaveTor || !(startsWith(url, "https://") || startsWith(url, "http://"))) return;
    char* t = static_cast<char*>(kmallocAny(strlen(url) + 1));
    if (t) { memcpy(t, url, strlen(url) + 1); g_leaveAsked = false; g_leaveTor = t; }
}
static bool g_lettersWanted = false, g_repaint = false;
void deskRepaint() { g_repaint = true; }
void deskAskLetters() { g_lettersWanted = true; }
static void lettersQuestion() {
    if (!g_lettersWanted || g_asking || g_locked || g_full) return;
    g_lettersWanted = false;
    Dialog d;
    memset(&d, 0, sizeof(d));
    copyText(d.title, sizeof(d.title), "Get more letters?");
    copyText(d.text[0][0], 96, "There are emoji, or Chinese, Japanese or Korean letters here.");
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
#include "desktop_air.inc"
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

#include "desktop_lock.inc"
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

#include "desktop_mouse.inc"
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
        if (g_repaint && !g_locked) { g_repaint = false; paintAll(); }
        if (!g_locked) lettersLook();
        lettersQuestion();
        clearInterruptRequest();
        clearUp();
        cpuRelax();
    }
}
bool deskStart() { return taskStart(deskTask, nullptr, "desktop", 256u << 10) != nullptr; }
