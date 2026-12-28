#include <sound.hpp>
#include <desktop.hpp>
#include <clock.hpp>
#include <console.hpp>
#include <draw.hpp>
#include <heap.hpp>
#include <interrupts.hpp>
#include <kernel.hpp>
#include <top.hpp>
#include <nettools.hpp>
#include <serial.hpp>
#include <shell.hpp>
#include <string.hpp>
#include <text.hpp>
#include <tormode.hpp>
#include <users.hpp>
#include <wireless.hpp>

// The boot task runs the desktop. It paints only what changed; the text of the
// terminals is drawn by Vga::flush(). Painting never waits, so no other task
// can come in between.

struct UiGlyph { uint16_t at; uint8_t w, h; int8_t left, top; uint8_t advance; };
#include "font_ui.inc"
struct UiFont { const UiGlyph* glyphs; const uint8_t* bits; char first, last; int size; };
static const UiFont SMALL = {UI_15_G, UI_15, ' ', '~', 15}, MIDDLE = {UI_19_G, UI_19, ' ', '~', 19}, BIG = {UI_BIG_G, UI_BIG, '0', ':', 84};

static const uint32_t BAR = 0x11151D, TITLE = 0x1B212C, LINE = 0x2C3544, TEXT = 0xD5DCE6, SOFT = 0x8490A2, RED = 0xE5616B, GREEN = 0x7FCB7A;

extern Wireless g_wireless;             // system.cpp
void systemOff();                       // system.cpp
bool userPasswordOk(const char* name, const char* password); // users.cpp
bool userHasPassword(const char* name);

static Vga* V = nullptr;
static bool g_active = false, g_full = false, g_menu = false, g_locked = true;
static int W, H, U, F;                  // screen, scale, height of the letters
static const UiFont* g_font;
static Rect g_bar, g_win, g_area, g_menuBox;
static int g_titleH, g_pick = -1;
static Console* g_shown = nullptr;      // the terminal in the window
static char g_word[65], g_message[48];  // login
static int g_wordLen = 0;

struct Event { uint8_t kind, value; int16_t x, y; };
enum { E_KEY, E_PRESS, E_RELEASE, E_WHEEL };
static volatile Event g_events[32];
static volatile uint8_t g_eventIn = 0, g_eventOut = 0;
static volatile int g_mouseX = 0, g_mouseY = 0, g_buttons = 0;
static volatile bool g_moved = false;
static char* g_clip = nullptr;
static bool g_dragging = false;

bool deskActive() { return g_active; }
static void event(uint8_t kind, int value) {
    uint8_t next = static_cast<uint8_t>((g_eventIn + 1) & 31);
    if (next == g_eventOut) return;
    volatile Event& e = g_events[g_eventIn];
    e.kind = kind; e.value = static_cast<uint8_t>(value);
    e.x = static_cast<int16_t>(g_mouseX); e.y = static_cast<int16_t>(g_mouseY);
    g_eventIn = next;
}
bool deskKey(int key) { if (g_active) event(E_KEY, key); return g_active; }
void deskMouse(int dx, int dy, int buttons, int wheel) {
    if (!g_active) return;
    auto faster = [](int d) { int a = d < 0 ? -d : d; return a > 12 ? d * 2 : a > 5 ? d * 3 / 2 : d; };
    int x = g_mouseX + faster(dx) * U, y = g_mouseY + faster(dy) * U;
    g_mouseX = x < 0 ? 0 : x >= W ? W - 1 : x;
    g_mouseY = y < 0 ? 0 : y >= H ? H - 1 : y;
    if (dx || dy) g_moved = true;
    int changed = buttons ^ g_buttons;
    g_buttons = buttons;
    for (int i = 0; i < 3; i++) if (changed >> i & 1) event(buttons >> i & 1 ? E_PRESS : E_RELEASE, i);
    if (wheel) event(E_WHEEL, wheel + 128);
}

// ---------------------------------------------------------------------------
// Shapes and letters
// ---------------------------------------------------------------------------
static bool inside(const Rect& r, int x, int y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }

// A filled box with round corners. corners: 1 top left, 2 top right, 4 bottom left, 8 bottom right.
static void box(int x, int y, int w, int h, int r, uint32_t rgb, int corners = 15) {
    if (w <= 0 || h <= 0) return;
    V->fill(x + r, y, w - 2 * r, h, rgb);
    V->fill(x, y + r, r, h - 2 * r, rgb);
    V->fill(x + w - r, y + r, r, h - 2 * r, rgb);
    for (int c = 0; c < 4; c++) for (int j = 0; j < r; j++) for (int i = 0; i < r; i++) {
        int px = c & 1 ? x + w - 1 - i : x + i, py = c & 2 ? y + h - 1 - j : y + j;
        int dx = 2 * (r - i) - 1, dy = 2 * (r - j) - 1, over = root(static_cast<uint32_t>(dx * dx + dy * dy) * 64) - r * 16; // sixteenths
        V->blend(px, py, rgb, !(corners >> c & 1) || over <= -8 ? 255 : over >= 8 ? 0 : (8 - over) * 255 / 16);
    }
}
static void box(const Rect& r, int radius, uint32_t rgb, int corners = 15) { box(r.x, r.y, r.w, r.h, radius, rgb, corners); }

// A ring, or the part of it between two angles (0-1023, clockwise from the top).
// Sizes in half pixels.
static void ring(int cx, int cy, int radius2, int thick2, uint32_t a, uint32_t b, int from = 0, int to = 1024) {
    int n = (radius2 + thick2) / 2 + 2;
    for (int y = -n; y <= n; y++) for (int x = -n; x <= n; x++) {
        int off = root(static_cast<uint32_t>(x * x + y * y) * 256) - radius2 * 8, cover = thick2 * 4 + 8 - (off < 0 ? -off : off);
        if (cover <= 0) continue;
        int at = angleOf(x, y);
        if (from <= to ? at < from || at > to : at < from && at > to) continue;
        V->blend(cx + x, cy + y, a == b ? a : mix(a, b, at < 512 ? at / 2 : (1023 - at) / 2), cover > 16 ? 255 : cover * 255 / 16);
    }
}

static int textWidth(const char* t, const UiFont& f, int k) {
    int w = 0;
    for (; *t; t++) { if ((*t & 0xC0) == 0x80) continue; char c = *t < f.first || *t > f.last ? '?' : *t; if (c >= f.first && c <= f.last) w += f.glyphs[c - f.first].advance * k; }
    return w;
}
// base: the line the letters stand on. Stops before `limit`.
static int letters(int x, int base, const char* t, const UiFont& f, int k, uint32_t rgb, int limit = 1 << 20) {
    for (; *t; t++) {
        if ((*t & 0xC0) == 0x80) continue; // rest of a UTF-8 character
        char c = *t < f.first || *t > f.last ? '?' : *t;
        if (c < f.first || c > f.last) continue;
        const UiGlyph& g = f.glyphs[c - f.first];
        if (x + g.advance * k > limit) break;
        const uint8_t* bits = f.bits + g.at;
        uint32_t n = 0;
        int total = g.w * g.h;
        for (int at = 0; at < total;) { // see scripts/gen_font.py
            auto next = [&]() { uint8_t b = bits[n / 2]; return static_cast<uint8_t>(n++ & 1 ? b >> 4 : b & 15); };
            int v = next(), more = v == 0 || v == 15 ? next() : 0;
            for (int i = 0; i <= more && at < total; i++, at++) if (v) for (int s = 0; s < k * k; s++)
                V->blend(x + (g.left + at % g.w) * k + s % k, base + (at / g.w - g.top) * k + s / k, rgb, v * 17);
        }
        x += g.advance * k;
    }
    return x;
}
static int baseIn(int y, int h) { return y + (h + F * 73 / 100) / 2; }
static int width(const char* t) { return textWidth(t, *g_font, U); }
static int say(int x, int base, const char* t, uint32_t rgb, int limit = 1 << 20) { return letters(x, base, t, *g_font, U, rgb, limit); }

// ---------------------------------------------------------------------------
// Wallpaper
// ---------------------------------------------------------------------------
bool deskFull() { return g_full; }
static bool windowed() { return !g_locked && !g_full; }
static void wallpaper(const Rect& r) {
    static const uint8_t ORDER[16] = {0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5}; // hides the steps of the gradient
    static const struct { int x, y, r, strength; uint8_t c[3]; } GLOW[] = {{830, 160, 640, 120, {46, 118, 190}}, {150, 930, 600, 120, {128, 62, 160}}, {520, 560, 420, 40, {60, 90, 150}}};
    const int shade = 26 * U, radius[2] = {H * 38 / 100, H * 56 / 100}, cx = W * 77 / 100, cy = H * 44 / 100;
    for (int y = r.y; y < r.y + r.h; y++) {
        int ny = y * 1024 / H;
        for (int x = r.x; x < r.x + r.w; x++) {
            if (windowed()) {
                if (y < g_bar.h) { x = r.x + r.w; continue; }
                if (y >= g_win.y + 14 * U && y < g_win.y + g_win.h - 14 * U && x >= g_win.x && x < g_win.x + g_win.w) { x = g_win.x + g_win.w - 1; continue; }
            }
            int nx = x * 1024 / W, along = (nx + ny) / 2;
            int c[3] = {(14 << 6) + 26 * along * 64 / 1024, (20 << 6) - 4 * along * 64 / 1024, (36 << 6) + 22 * along * 64 / 1024}; // sixty-fourths
            for (auto& g : GLOW) {
                int dx = nx - g.x, dy = ny - g.y, left = g.r * g.r - dx * dx - dy * dy;
                if (left <= 0) continue;
                int f = left / (g.r * g.r / 256);
                f = f * f / 256 * g.strength / 256;
                for (int i = 0; i < 3; i++) c[i] += (g.c[i] * 64 - c[i]) * f / 256;
            }
            // Two faint circles, the sign of the system.
            int d = (x - cx) * (x - cx) + (y - cy) * (y - cy);
            for (int q : radius) {
                int off = d - q * q, band = q * H / 30;
                if (off < 0) off = -off;
                if (off < band) for (int& v : c) v += (band - off) / (band / 64 + 1) * 5;
            }
            if (windowed()) { // the shadow of the window
                int dx = x < g_win.x ? g_win.x - x : x >= g_win.x + g_win.w ? x - g_win.x - g_win.w + 1 : 0, top = g_win.y + 8 * U, end = g_win.y + g_win.h + 4 * U;
                int dy = y < top ? top - y : y >= end ? y - end + 1 : 0, far = dx > dy ? dx + dy / 2 : dy + dx / 2;
                if (far < shade) { int f = 256 - (shade - far) * (shade - far) * 120 / (shade * shade); for (int& v : c) v = v * f / 256; }
            }
            int o = ORDER[(y & 3) * 4 + (x & 3)] * 4;
            V->pixel(x, y, static_cast<uint32_t>((c[0] + o) >> 6) << 16 | static_cast<uint32_t>((c[1] + o) >> 6) << 8 | static_cast<uint32_t>((c[2] + o) >> 6));
        }
    }
}

// ---------------------------------------------------------------------------
// The bar at the top
// ---------------------------------------------------------------------------
enum Link { L_NONE, L_CABLE, L_WIFI, L_PHONE };
struct Status { char clock[40], net[40], tor[16]; Link link; int volume; }; // volume: -1 muted, -2 no sound at all
enum Spot { S_NONE, S_MENU, S_POWER, S_FULL, S_PLUS, S_METERS, S_VOLUME, S_TAB = 16, S_CLOSE = 32 }; // under the pointer
static int g_spot = S_NONE;
static Rect g_meters, g_loud;
static Status g_status;

static void readStatus(Status& s) {
    memset(&s, 0, sizeof(s));
    int64_t now = clockLocal(clockUnixTime());
    if (now) {
        DateTime t = splitTime(now);
        formatText(s.clock, sizeof(s.clock), "%.3s %d %.3s   %02d:%02d", WEEKDAYS[t.weekday], t.day, MONTHS[t.month - 1], t.hour, t.minute);
    }
    const NetworkInfo& i = g_net->getInfo();
    s.link = !i.rtl8139Present || !(i.linkUp || i.wifi || i.usb) ? L_NONE : i.wifi ? L_WIFI : i.usb ? L_PHONE : L_CABLE;
    const char* name = s.link == L_NONE ? "Offline" : !i.ipAddress ? "Connecting" : s.link == L_PHONE ? "USB" : s.link == L_CABLE ? "Online" : "Wi-Fi";
    if (s.link == L_WIFI && i.ipAddress) for (uint8_t k = 0; k < g_wireless.apCount(); k++) if (g_wireless.ap(k)->connected) name = g_wireless.ap(k)->ssid;
    copyText(s.net, sizeof(s.net), name);
    s.volume = !soundHere() ? -2 : g_mute ? -1 : g_volume;
    if (torModeOn()) copyText(s.tor, sizeof(s.tor), torModeReady() ? "Tor" : "Tor ...");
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
static void logo(int cx, int cy, int size) { ring(cx, cy, size, size / 4 > 3 ? size / 4 : 3, C_BLUE, C_VIOLET); }
static void powerIcon(int cx, int cy, int size, uint32_t rgb) { // size: radius in half pixels
    int t = U * 2;
    ring(cx, cy, size, t + 1, rgb, rgb, 110, 914);
    V->fill(cx - t / 2, cy - size / 2 - U, t, size / 2 + U, rgb);
}
static void linkIcon(int cx, int cy, Link link, uint32_t rgb) {
    int s = F / 2;
    if (link == L_WIFI) {
        cy += s * 3 / 4;
        for (int k = 1; k <= 3; k++) ring(cx, cy, k * s, 3 * U, rgb, rgb, 900, 124);
        ring(cx, cy, U, 2 * U, rgb, rgb);
    } else if (link == L_PHONE) {
        box(cx - s / 2 - U, cy - s, s + 2 * U, 2 * s, 2 * U, rgb);
        box(cx - s / 2, cy - s + 2 * U, s, 2 * s - 5 * U, U, BAR);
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
    int now = g_load.at(0), one = g_meters.w / 2, cy = g_bar.h / 2, thick = F * 2 / 5;
    const int value[2] = {g_load.cpu[now], g_load.memory[now]};
    static const char* const NAME[2] = {"CPU", "MEM"};
    for (int i = 0; i < 2; i++) {
        int x = say(g_meters.x + i * one, baseIn(0, g_bar.h), NAME[i], g_spot == S_METERS ? C_WHITE : SOFT) + F * 2 / 5, w = F * 5 / 2, full = w * value[i] / 1000;
        box(x, cy - thick / 2, w, thick, thick / 2, 0x2C3646);
        if (value[i] && full < thick) full = thick;
        box(x, cy - thick / 2, full, thick, thick / 2, value[i] > 850 ? RED : i ? C_VIOLET : value[i] > 500 ? 0xE3B65C : C_BLUE);
    }
}
static void drawBar() {
    V->fill(0, 0, W, g_bar.h, BAR);
    V->fill(0, g_bar.h - U, W, U, 0x1F2632);
    int base = baseIn(0, g_bar.h), cy = g_bar.h / 2, pad = F * 3 / 4;
    if (g_menu || g_spot == S_MENU) box(pad / 3, g_bar.h / 8, pad * 2 + F + width("MrHakOS"), g_bar.h * 3 / 4, 6 * U, TITLE);
    logo(pad + F / 2, cy, F * 4 / 5);
    say(pad + F * 3 / 2, base, "MrHakOS", C_WHITE);
    say((W - width(g_status.clock)) / 2, base, g_status.clock, TEXT);
    int x = W - pad - F / 2;
    if (g_spot == S_POWER) box(x - F, g_bar.h / 8, 2 * F, g_bar.h * 3 / 4, 6 * U, TITLE);
    powerIcon(x, cy, F * 4 / 5, TEXT);
    x -= F * 3 / 2 + width(g_status.net);
    say(x, base, g_status.net, TEXT);
    x -= F;
    linkIcon(x, cy, g_status.link, g_status.link == L_NONE ? SOFT : TEXT);
    if (g_status.tor[0]) {
        x -= F * 3 / 2 + width(g_status.tor);
        say(x, base, g_status.tor, C_VIOLET);
        for (int k = 1; k <= 3; k++) ring(x - F * 3 / 4, cy, F * k / 3, 2 * U, C_VIOLET, C_VIOLET); // an onion
        x -= F * 5 / 4;
    }
    g_loud = {};
    if (g_status.volume > -2) {
        char t[8];
        if (g_status.volume < 0) copyText(t, sizeof(t), "off"); else formatText(t, sizeof(t), "%d%%", g_status.volume);
        int full = width("100%");
        x -= F * 3 / 2 + full;
        if (g_spot == S_VOLUME) box(x - F * 2, g_bar.h / 8, full + F * 5 / 2, g_bar.h * 3 / 4, 6 * U, TITLE);
        say(x, base, t, TEXT);
        speakerIcon(x - F, cy, g_status.volume, TEXT);
        g_loud = {x - F * 2, 0, full + F * 5 / 2, g_bar.h};
        x -= F * 3 / 2;
    }
    int w = 2 * (width("MEM") + F * 15 / 4);
    g_meters = {x - F * 2 - w, 0, w, g_bar.h};
    if (g_meters.x < W / 2 + F * 6) g_meters.w = 0;
    drawMeters();
}

// ---------------------------------------------------------------------------
// The window
// ---------------------------------------------------------------------------
static int tabCount() { int n = 0; for (Console& c : g_consoles) if (c.open) n++; return n; }
static Rect tabRect(int at) { // at == number of tabs: the + button
    int n = tabCount(), pad = 8 * U, most = F * 13, room = g_win.w - 2 * pad - 5 * F, w = n && room / n < most ? room / n : most;
    return at < n ? Rect{g_win.x + pad + at * w, g_win.y + 5 * U, w - 3 * U, g_titleH - 5 * U} : Rect{g_win.x + pad + n * w + 4 * U, g_win.y + 7 * U, g_titleH - 12 * U, g_titleH - 12 * U};
}
static Rect fullButton() { int s = g_titleH - 12 * U; return {g_win.x + g_win.w - s - 8 * U, g_win.y + 7 * U, s, s}; }
static void cross(int cx, int cy, int s, uint32_t rgb) {
    for (int i = -s; i <= s; i++) for (int k = 0; k < U + (U > 1); k++) { V->pixel(cx + i + k, cy + i, rgb); V->pixel(cx + i + k, cy - i, rgb); }
}
static void drawTitle() {
    box(g_win.x + U, g_win.y + U, g_win.w - 2 * U, g_titleH - U, 12 * U, TITLE, 3);
    int at = 0;
    for (Console& c : g_consoles) if (c.open) {
        Rect t = tabRect(at++);
        bool front = &c == g_shown;
        if (front || g_spot == S_TAB + at - 1) box(t, 8 * U, front ? C_DARK : 0x232B38, 3);
        int close = t.x + t.w - F;
        if (g_spot == S_CLOSE + at - 1) box(close - F / 2, t.y + t.h / 2 - F / 2, F + 1, F + 1, F / 2, 0xB8434D);
        if (front) V->fill(t.x + 10 * U, t.y, t.w - 20 * U, 2 * U, C_BLUE);
        say(t.x + F * 3 / 4, baseIn(t.y, t.h), c.title[0] ? c.title : "Terminal", front ? C_WHITE : SOFT, close - F / 2);
        cross(close, t.y + t.h / 2, F / 5, g_spot == S_CLOSE + at - 1 ? C_WHITE : SOFT);
    }
    if (at < CONSOLES) {
        Rect p = tabRect(at);
        box(p, 6 * U, g_spot == S_PLUS ? 0x2B5F95 : 0x262E3B);
        V->fill(p.x + p.w / 2 - F / 3, p.y + p.h / 2 - U / 2, F / 3 * 2 + 1, U, TEXT);
        V->fill(p.x + p.w / 2, p.y + p.h / 2 - F / 3 - U / 2, U, F / 3 * 2 + 1, TEXT);
    }
    Rect b = fullButton(); // four corners
    if (g_spot == S_FULL) box(b, 6 * U, 0x303A4A);
    int s = F / 3, cx = b.x + b.w / 2, cy = b.y + b.h / 2;
    for (int k = 0; k < 4; k++) {
        int x = k & 1 ? cx + s : cx - s, y = k & 2 ? cy + s : cy - s, dx = k & 1 ? -s / 2 : 0, dy = k & 2 ? -s / 2 : 0;
        V->fill(x + dx, y, s / 2 + 1, U, SOFT);
        V->fill(x, y + dy, U, s / 2 + 1, SOFT);
    }
}
static int g_thumb = -1;                // what the scroll bar shows
static Rect scrollRect() { return {g_area.x + g_area.w + 3 * U, g_area.y, 4 * U, g_area.h}; }
static int thumbNow() { return V->viewed() ? 1 + V->viewed() * 1000 / (V->kept() ? V->kept() : 1) : 0; }
static void drawScroll() {
    Rect r = scrollRect();
    g_thumb = thumbNow();
    V->fill(r.x, r.y, r.w, r.h, C_DARK);
    if (!V->viewed()) return;
    int all = V->kept() + V->lines(), size = r.h * V->lines() / all;
    if (size < 24 * U) size = 24 * U;
    box(r.x, r.y + (r.h - size) - (r.h - size) * V->viewed() / V->kept(), r.w, size, 2 * U, 0x4A566A);
}
// A tab with a picture of its own fills the window below the title.
static Rect viewRect() { return g_full ? Rect{0, 0, W, H} : Rect{g_win.x + U, g_win.y + g_titleH, g_win.w - 2 * U, g_win.h - g_titleH - 10 * U}; }
static TabView* shownView() { return g_shown && !g_locked ? g_shown->view : nullptr; }
static void drawView() {
    const TabView* v = shownView();
    if (!v || !v->px) return;
    Rect r = viewRect();
    V->blit(r.x, r.y, v->w < r.w ? v->w : r.w, v->h < r.h ? v->h : r.h, v->px, v->w);
}
static void drawWindow() {
    box(g_win, 13 * U, LINE);
    box(g_win.x + U, g_win.y + U, g_win.w - 2 * U, g_win.h - 2 * U, 12 * U, C_DARK);
    drawTitle();
    if (!shownView()) drawScroll();
}

// ---------------------------------------------------------------------------
// Menu
// ---------------------------------------------------------------------------
enum Action { A_NEW, A_WEB, A_TASKS, A_FULL, A_LOCK, A_RESTART, A_OFF, ACTIONS };
static const char* const MENU[ACTIONS][2] = {{"New terminal", "Ctrl+T"}, {"Browser", ""}, {"Task manager", "Ctrl+Shift+Esc"}, {"Full screen", "F11"}, {"Lock", "Ctrl+Alt+L"}, {"Restart", ""}, {"Switch off", ""}};
static int itemH() { return F * 2; }
static void menuIcon(int a, int cx, int cy, uint32_t rgb) {
    int s = F * 2 / 5;
    if (a == A_NEW) {
        box(cx - s, cy - s * 4 / 5, 2 * s, s * 8 / 5, 2 * U, rgb);
        box(cx - s + U, cy - s * 4 / 5 + 2 * U, 2 * s - 2 * U, s * 8 / 5 - 3 * U, U, 0x171C26);
        V->fill(cx - s / 2, cy, s * 2 / 3, U, rgb);
    } else if (a == A_WEB) { // a globe
        ring(cx, cy, 2 * s, 3 * U, rgb, rgb);
        V->fill(cx - s, cy, 2 * s, U, rgb);
        V->fill(cx, cy - s, U, 2 * s, rgb);
        ring(cx, cy, s, 2 * U, rgb, rgb);
    } else if (a == A_TASKS) {
        static const uint8_t BARS[4] = {4, 9, 6, 10};
        for (int i = 0; i < 4; i++) { int h = 2 * s * BARS[i] / 10; V->fill(cx - s + i * (s / 2 + U / 2), cy + s - h, s / 2 - U, h, rgb); }
    } else if (a == A_FULL) for (int k = 0; k < 4; k++) {
        int x = k & 1 ? cx + s : cx - s, y = k & 2 ? cy + s : cy - s;
        V->fill(k & 1 ? x - s / 2 : x, y, s / 2 + 1, U, rgb);
        V->fill(x, k & 2 ? y - s / 2 : y, U, s / 2 + 1, rgb);
    } else if (a == A_LOCK) {
        ring(cx, cy - s / 3, s, 3 * U, rgb, rgb);
        box(cx - s * 4 / 5, cy - U, s * 8 / 5, s + U, 2 * U, rgb);
    } else if (a == A_RESTART) {
        ring(cx, cy, s * 2 - U, 3 * U, rgb, rgb, 150, 1024);
        for (int i = 0; i <= s / 2; i++) V->fill(cx + i, cy - s + U - (s / 2 - i), U, 2 * (s / 2 - i) + 1, rgb);
    } else powerIcon(cx, cy, s * 2, rgb);
}
static void drawMenu() {
    const Rect& m = g_menuBox;
    box(m, 10 * U, LINE);
    box(m.x + U, m.y + U, m.w - 2 * U, m.h - 2 * U, 9 * U, 0x171C26);
    for (int i = 0; i < ACTIONS; i++) {
        int y = m.y + F / 2 + i * itemH();
        if (i == g_pick) box(m.x + F / 2, y, m.w - F, itemH(), 6 * U, 0x2B5F95);
        uint32_t ink = i == A_OFF && i != g_pick ? RED : C_WHITE;
        menuIcon(i, m.x + F * 3 / 2, y + itemH() / 2, ink);
        if (i == A_LOCK) V->fill(m.x + F, y, m.w - 2 * F, U, LINE);
        say(m.x + F * 5 / 2, baseIn(y, itemH()), MENU[i][0], ink);
        say(m.x + m.w - F - width(MENU[i][1]), baseIn(y, itemH()), MENU[i][1], i == g_pick ? C_WHITE : SOFT);
    }
}

// ---------------------------------------------------------------------------
// Login screen
// ---------------------------------------------------------------------------
static Rect loginBand() { return {W / 2 - F * 14, H * 47 / 100, F * 28, H * 40 / 100}; }
static void center(const char* t, int base, uint32_t rgb) { say((W - width(t)) / 2, base, t, rgb); }
static void drawLogin() {
    int64_t now = clockLocal(clockUnixTime());
    int k = H >= 1500 ? 2 : 1;
    if (now) {
        char t[40];
        DateTime d = splitTime(now);
        formatText(t, sizeof(t), "%02d:%02d", d.hour, d.minute);
        if (H >= 560) letters((W - textWidth(t, BIG, k)) / 2, H * 27 / 100, t, BIG, k, C_WHITE);
        formatText(t, sizeof(t), "%s %d %s", WEEKDAYS[d.weekday], d.day, MONTHS[d.month - 1]);
        center(t, H * 27 / 100 + F * 2, TEXT);
    }
    // A person in a circle
    int r = F * 5 / 2, cy = H * 48 / 100 + r;
    box(W / 2 - r, cy - r, 2 * r, 2 * r, r, 0x31415A);
    box(W / 2 - r * 3 / 10, cy - r * 6 / 10, r * 6 / 10, r * 6 / 10, r * 3 / 10, TEXT);
    box(W / 2 - r * 5 / 10, cy + r * 1 / 10, r, r * 8 / 10, r * 4 / 10, TEXT, 3);
    int y = cy + r + F * 2;
    center(DEFAULT_USER, y, C_WHITE);
    y += F;
    int w = F * 14, h = F * 2;
    if (userHasPassword(DEFAULT_USER)) {
        box((W - w) / 2, y, w, h, h / 2, g_message[0] ? RED : 0x4A5A74);
        box((W - w) / 2 + U, y + U, w - 2 * U, h - 2 * U, h / 2 - U, 0x161C27);
        if (!g_wordLen) center("Password", baseIn(y, h), SOFT);
        int n = g_wordLen < 20 ? g_wordLen : 20, gap = F * 6 / 10, dot = F * 4 / 10;
        for (int i = 0; i < n; i++) box(W / 2 - n * gap / 2 + i * gap, y + (h - dot) / 2, dot, dot, dot / 2, C_WHITE);
    } else {
        box((W - w) / 2, y, w, h, h / 2, 0x2B5F95);
        center("Log in", baseIn(y, h), C_WHITE);
    }
    y += h + F * 2;
    if (g_message[0]) center(g_message, y, RED); else center("Press Enter", y, SOFT);
}

// ---------------------------------------------------------------------------
// Notices: a line in the corner, for a few seconds
// ---------------------------------------------------------------------------
static char g_note[64];
static uint32_t g_noteMs = 0;           // since when, 0 = none
static Rect g_noteBox;
static void drawNote() {
    const Rect& n = g_noteBox;
    box(n, 10 * U, LINE);
    box(n.x + U, n.y + U, n.w - 2 * U, n.h - 2 * U, 9 * U, 0x1A202B);
    ring(n.x + F * 5 / 4, n.y + n.h / 2, F * 4 / 5, 4 * U, C_BLUE, C_VIOLET);
    say(n.x + F * 9 / 4, baseIn(n.y, n.h), g_note, C_WHITE);
}

// ---------------------------------------------------------------------------
// Putting it together
// ---------------------------------------------------------------------------
static void paint(Rect r) {
    if (r.x < 0) { r.w += r.x; r.x = 0; }
    if (r.y < 0) { r.h += r.y; r.y = 0; }
    if (r.x + r.w > W) r.w = W - r.x;
    if (r.y + r.h > H) r.h = H - r.y;
    if (r.w <= 0 || r.h <= 0) return;
    V->lift();
    V->setClip(r);
    if (g_full && !g_locked) V->fill(r.x, r.y, r.w, r.h, C_DARK); else wallpaper(r);
    if (g_locked) drawLogin();
    else {
        if (!g_full) { drawBar(); drawWindow(); }
        V->touch(r);
        drawView();
        if (g_noteMs) drawNote();
        if (g_menu) drawMenu();
    }
    V->setClip({0, 0, W, H});
    V->drop();
}
static void newTab();
static void paintAll() { paint({0, 0, W, H}); }

static void noteEnds() {
    if (!g_noteMs) return;
    g_noteMs = 0;
    V->setHole(1, {0, 0, 0, 0});
    paint(g_noteBox);
}
void deskSay(const char* text) {
    if (!g_active || g_locked) return;
    noteEnds();
    copyText(g_note, sizeof(g_note), text);
    int w = width(g_note) + F * 7 / 2, right = g_full ? W - F : g_win.x + g_win.w - F;
    g_noteBox = {right - w, g_full ? F : g_area.y + F / 2, w, F * 5 / 2};
    V->setHole(1, g_noteBox);
    g_noteMs = timerMillis() | 1;
    paint(g_noteBox);
}

static void layout() {
    g_bar = {0, 0, W, F * 19 / 10};
    int mx = W / 64, my = H / 48;
    g_titleH = F * 21 / 10;
    g_win = {mx, g_bar.h + my, W - 2 * mx, H - g_bar.h - 2 * my - my / 3};
    int pad = 10 * U;
    g_area = g_full ? Rect{0, 0, W, H} : Rect{g_win.x + pad, g_win.y + g_titleH + pad / 2, g_win.w - 2 * pad, g_win.h - g_titleH - pad};
    V->setArea(g_area);
}
void termResized();                     // terminal.cpp
static void sizeView(TabView* v);
static void toggleFull() {
    noteEnds();
    g_spot = S_NONE;
    g_full = !g_full;
    layout();
    termResized();
    for (Console& c : g_consoles) if (c.view) sizeView(c.view);
    paintAll();
}

static void keysTo(Console* c) { g_front = c; }
static void show(Console* c) {
    g_shown = c;
    V->show(c && !c->view ? &c->grid : nullptr);
    keysTo(g_locked || g_menu || !c ? &g_deskKeys : c);
}
static void openMenu(bool on) {
    if (g_menu == on || g_locked) return;
    g_menu = on;
    g_pick = on ? 0 : -1;
    int w = F * 19;
    g_menuBox = {F / 2, g_full ? F / 2 : g_bar.h + F / 4, w, itemH() * ACTIONS + F};
    V->setHole(0, on ? g_menuBox : Rect{0, 0, 0, 0});
    keysTo(on || !g_shown ? &g_deskKeys : g_shown);
    paint(g_menuBox);
    if (!g_full) paint(g_bar);
}
static void newTab() {
    for (Console& c : g_consoles) if (!c.open && !c.ended) {
        if (!consoleOpen(&c)) return;
        shellStart(&c);
        show(&c);
        if (windowed()) paint(g_win);
        return;
    }
}
static void typeInto(Console* c, const char* text) {
    size_t n = strlen(text) + 1;
    char* t = static_cast<char*>(kmalloc(n));
    if (!t) return;
    memcpy(t, text, n);
    c->pasteAt = 0;
    c->paste = t;
}
char* g_browserStart = nullptr;
void deskBrowser(const char* url, bool direct) {
    if (tabCount() == CONSOLES) { deskSay("Close a tab first: all 8 are open"); return; }
    kfree(g_browserStart);
    g_browserStart = url ? static_cast<char*>(kmallocAny(strlen(url) + 1)) : nullptr;
    if (g_browserStart) memcpy(g_browserStart, url, strlen(url) + 1);
    newTab();
    if (g_shown) typeInto(g_shown, direct ? "browser -d\n" : "browser\n");
}
static void sizeView(TabView* v) { Rect r = viewRect(); v->wantW = r.w; v->wantH = r.h; v->scale = U; }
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
        if (c == g_shown && !g_locked) V->show(nullptr);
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
    if (c == g_shown && !g_locked) { V->show(&c->grid); paint(viewRect()); }
}
static void taskManager() { // where it already runs, or in a new terminal
    for (Console& c : g_consoles) if (c.open && !c.prompting && strcmp(c.title, "top") == 0) { if (&c != g_shown) { show(&c); if (windowed()) paint(g_win); } return; }
    if (tabCount() == CONSOLES) { deskSay("Close a terminal first: all 8 are open"); return; }
    newTab();
    if (g_shown) typeInto(g_shown, "top\n");
}
static void step(int by) {
    int at = static_cast<int>(g_shown - g_consoles);
    for (int i = 0; i < CONSOLES; i++) { at = (at + by + CONSOLES) % CONSOLES; if (g_consoles[at].open) break; }
    show(&g_consoles[at]);
    if (windowed()) paint(g_win);
}
static void tabNumber(int n) {
    for (Console& c : g_consoles) if (c.open && n-- == 0) { if (&c != g_shown) { show(&c); if (windowed()) paint(g_win); } return; }
}
static void lock() {
    openMenu(false);
    noteEnds();
    g_spot = S_NONE;
    g_locked = true;
    g_wordLen = 0; g_message[0] = '\0';
    V->show(nullptr);
    keysTo(&g_deskKeys);
    paintAll();
}
static void enter() {
    g_locked = false;
    memset(g_word, 0, sizeof(g_word));
    g_wordLen = 0; g_message[0] = '\0';
    if (g_shown) show(g_shown); else newTab();
    paintAll();
}
static void loginKey(char k) {
    uint8_t u = static_cast<uint8_t>(k);
    if (!userHasPassword(DEFAULT_USER)) {
        if (u >= KEY_CTRL) return;
        enter();
        if (u > ' ' && u < 0x7F && g_shown) consolePush(g_shown, k); // started typing a command
        return;
    }
    if (k == '\n') {
        copyText(g_message, sizeof(g_message), "Checking...");
        paint(loginBand());
        bool ok = userPasswordOk(DEFAULT_USER, g_word);
        memset(g_word, 0, sizeof(g_word));
        g_wordLen = 0;
        if (ok) { enter(); return; }
        copyText(g_message, sizeof(g_message), "Wrong password");
    } else if (k == '\b') { if (g_wordLen) g_word[--g_wordLen] = '\0'; g_message[0] = '\0'; }
    else if (u >= ' ' && u < 0x7F && g_wordLen + 1 < static_cast<int>(sizeof(g_word))) { g_word[g_wordLen++] = k; g_message[0] = '\0'; }
    else return;
    paint(loginBand());
}

void deskGoodbye(const char* text) {
    if (!g_active) return;
    V->pointerOn = false;
    V->lift();
    V->show(nullptr);
    g_active = false;                   // nothing else draws from now on
    V->setClip({0, 0, W, H});
    V->fill(0, 0, W, H, C_DARK);
    logo(W / 2, H * 42 / 100, F * 3);
    center(text, H * 42 / 100 + F * 4, TEXT);
}
static void act(int a) {
    openMenu(false);
    if (a == A_NEW) newTab();
    else if (a == A_WEB) deskBrowser(nullptr);
    else if (a == A_TASKS) taskManager();
    else if (a == A_FULL) toggleFull();
    else if (a == A_LOCK) lock();
    else if (a == A_RESTART) { deskGoodbye("Restarting"); rebootMachine(); }
    else if (a == A_OFF) systemOff();
}
static void pick(int i) { if (i != g_pick) { g_pick = i; paint(g_menuBox); } }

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
        char* t = static_cast<char*>(kmalloc(b.len + 1));
        if (t) { memcpy(t, b.text(), b.len + 1); kfree(g_clip); g_clip = t; }
    }
    b.release();
}
static void pasteInto(Console* c) {
    if (g_clip && !c->paste) typeInto(c, g_clip);
}
static int spotAt(int x, int y) {
    if (g_locked || g_full || g_menu) return S_NONE;
    if (inside(g_bar, x, y)) return x < F * 7 ? S_MENU : x > W - F * 5 / 2 ? S_POWER : g_meters.w && inside(g_meters, x, y) ? S_METERS : g_loud.w && inside(g_loud, x, y) ? S_VOLUME : S_NONE;
    if (inside(fullButton(), x, y)) return S_FULL;
    int n = tabCount();
    if (n < CONSOLES && inside(tabRect(n), x, y)) return S_PLUS;
    for (int i = 0; i < n; i++) { Rect t = tabRect(i); if (inside(t, x, y)) return (x > t.x + t.w - F * 3 / 2 ? S_CLOSE : S_TAB) + i; }
    return S_NONE;
}
static void hover() {
    int now = V->pointerOn ? spotAt(g_mouseX, g_mouseY) : S_NONE;
    if (now == g_spot) return;
    auto inBar = [](int s) { return s == S_MENU || s == S_POWER || s == S_METERS || s == S_VOLUME; };
    int old = g_spot;
    g_spot = now;
    if (!windowed()) return;
    if (inBar(old) || inBar(now)) paint(g_bar);
    if ((old && !inBar(old)) || (now && !inBar(now))) { V->lift(); drawTitle(); V->drop(); if (g_menu) paint(g_menuBox); }
}
static bool viewEvent(int kind, int value, int x, int y) {
    TabView* v = shownView();
    if (!v || g_menu) return false;
    Rect r = viewRect();
    uint8_t next = static_cast<uint8_t>((v->in + 1) & 31);
    if ((inside(r, x, y) || kind == 1) && next != v->out) { v->events[v->in] = {static_cast<uint8_t>(kind), static_cast<uint8_t>(value), static_cast<int16_t>(x - r.x), static_cast<int16_t>(y - r.y)}; v->in = next; }
    return true;
}
static void press(int button, int x, int y) {
    static uint32_t lastMs = 0;
    static int lastX = 0, lastY = 0;
    hover();
    if (g_locked) { if (!button && !userHasPassword(DEFAULT_USER)) enter(); return; }
    if (g_menu) {
        int i = inside(g_menuBox, x, y) ? (y - g_menuBox.y - F / 2) / itemH() : -1;
        if (i >= 0 && i < ACTIONS && y >= g_menuBox.y + F / 2) act(i);
        else if (!inside(g_menuBox, x, y)) openMenu(false);
        return;
    }
    if (!g_full) {
        if (inside(g_bar, x, y)) { if (g_spot == S_VOLUME) soundVolume(g_volume, !g_mute); else if (g_spot == S_METERS) taskManager(); else if (g_spot == S_MENU || g_spot == S_POWER) openMenu(true); return; }
        if (inside(fullButton(), x, y)) { toggleFull(); return; }
        int n = tabCount();
        for (int i = 0; i <= n; i++) if (inside(tabRect(i), x, y)) {
            if (i == n) { newTab(); return; }
            Rect t = tabRect(i);
            Console* c = nullptr;
            int k = i;
            for (Console& o : g_consoles) if (o.open && k-- == 0) c = &o;
            if (c && (button == 2 || x > t.x + t.w - F * 3 / 2)) { c->closing = true; if (c->foreground) c->foreground->state = TASK_READY; }
            else tabNumber(i);
            return;
        }
    }
    if (viewEvent(0, button, x, y)) return;
    int col, row;
    if (!g_shown || !V->cellAt(x, y, &col, &row)) return;
    if (button) { pasteInto(g_shown); return; }
    Grid& q = g_shown->grid;
    q.markFrom = q.markTo = V->markAt(col, row);
    bool twice = timerMillis() - lastMs < 400 && x - lastX < 6 && lastX - x < 6 && y - lastY < 6 && lastY - y < 6;
    lastMs = timerMillis(); lastX = x; lastY = y;
    q.marked = false;
    V->dirty = true;
    if (twice) {
        if (!wordCell(q.markFrom)) return;
        while ((q.markFrom & 1023) && wordCell(q.markFrom - 1)) q.markFrom--;
        while ((q.markTo & 1023) + 1 < V->columns() && wordCell(q.markTo + 1)) q.markTo++;
        q.marked = true;
        copyMarked();
    } else g_dragging = true;
}
static void drag() {
    if (!g_dragging || !g_shown || g_locked) { g_dragging = false; return; }
    int col, row;
    V->cellAt(g_mouseX, g_mouseY, &col, &row);
    int64_t m = V->markAt(col, row);
    Grid& q = g_shown->grid;
    if (m == q.markTo) return;
    q.markTo = m;
    q.marked = true;
    V->dirty = true;
}

// ---------------------------------------------------------------------------
// What changes by itself
// ---------------------------------------------------------------------------
void deskTick() {
    static uint32_t lastMs = 0, titles = 0;
    if (!g_active) return;
    if (g_moved) { g_moved = false; V->pointerOn = true; }
    if (V->pointerOn) V->movePointer(g_mouseX, g_mouseY);
    if (!g_locked && !g_full && !g_menu && !shownView() && g_thumb != thumbNow()) { V->lift(); drawScroll(); V->drop(); }
    if (TabView* v = shownView()) {
        Rect r = viewRect();
        bool in = V->pointerOn && !g_menu && inside(r, g_mouseX, g_mouseY);
        v->mouseX = in ? g_mouseX - r.x : -1;
        v->mouseY = in ? g_mouseY - r.y : -1;
        if (v->changed) {
            v->changed = false;
            V->lift();
            drawView();
            if (g_noteMs) drawNote();
            if (g_menu) drawMenu();
            V->drop();
        }
    }
    sampleSystem();
    static uint32_t sample = 0;
    if (sample != g_load.number) { sample = g_load.number; if (windowed() && !g_menu) { V->lift(); drawMeters(); V->drop(); } }
    if (g_noteMs && timerMillis() - g_noteMs > 3500) noteEnds();
    if (timerMillis() - lastMs < 250) return;
    lastMs = timerMillis();
    Status s;
    readStatus(s);
    if (memcmp(&s, &g_status, sizeof(s))) {
        bool time = strcmp(s.clock, g_status.clock);
        Status old = g_status;
        g_status = s;
        if (windowed()) paint(g_bar);
        else if (g_locked && time) paint({0, 0, W, H * 40 / 100});
        if (strcmp(old.tor, s.tor)) deskSay(!s.tor[0] ? "Tor is off" : strcmp(s.tor, "Tor") ? "Connecting to Tor" : "Tor protects everything you do now");
        else if (strcmp(old.net, s.net) && strcmp(s.net, "Connecting")) deskSay(s.link == L_NONE ? "The network connection is gone" : "Connected to the network");
    }
    uint32_t sum = 5381;
    for (Console& c : g_consoles) for (const char* p = c.open ? c.title : "-"; *p; p++) sum = sum * 33 + static_cast<uint8_t>(*p);
    if (sum != titles) { titles = sum; if (windowed()) { V->lift(); drawTitle(); V->drop(); if (g_menu) paint(g_menuBox); } }
}
static void clearUp() {
    for (Console& c : g_consoles) if (c.ended) {
        bool front = &c == g_shown;
        c.open = false;
        V->removeGrid(&c.grid);
        kfree(c.paste);
        if (c.view) { kfree(c.view->px); kfree(c.view); c.view = nullptr; }
        c.paste = nullptr;
        c.ended = c.closing = false;
        if (front) {
            Console* next = nullptr;
            for (Console& o : g_consoles) if (o.open && (!next || &o < &c)) next = &o;
            show(next);
            if (!next) { lock(); continue; }
        }
        if (windowed()) paint(g_win);
    }
}

// The login screen opens out of the ring of the boot animation.
static void opening() {
    const int cx = W / 2, cy = H * 2 / 5, first = H / 15, last = root(static_cast<uint32_t>(cx * cx + (H - cy) * (H - cy))) + 2, rim = 5 * U;
    uint32_t start = timerMillis();
    for (int done = 0; done < last;) {
        int t = static_cast<int>(timerMillis() - start), r = first + (last - first) * (t < 420 ? t : 420) / 420 * (t < 420 ? t : 420) / 420;
        if (keyWaiting() || r > last) r = last;
        if (r <= done) { cpuRelax(); continue; }
        for (int y = cy - r < 0 ? 0 : cy - r; y < H && y <= cy + r; y++) {
            int dy = y - cy, q = r * r - dy * dy, k = done * done - dy * dy;
            int out = root(static_cast<uint32_t>(q)), in = k > 0 ? root(static_cast<uint32_t>(k)) : 0;
            for (int side = 0; side < 2; side++) {
                int x0 = side ? cx + in : cx - out, x1 = side ? cx + out : cx - in;
                if (x0 < 0) x0 = 0;
                if (x1 > W) x1 = W;
                if (x1 > x0) wallpaper({x0, y, x1 - x0, 1});
            }
            int inner = q - 2 * r * rim, edge = r == last ? out : inner > 0 ? root(static_cast<uint32_t>(inner)) : 0; // a bright rim leads the way
            uint32_t rgb = mix(C_BLUE, C_VIOLET, (y * 255) / H);
            V->fill(cx - out, y, out - edge, 1, rgb);
            V->fill(cx + edge, y, out - edge, 1, rgb);
        }
        pollKeyboard();
        done = r == last ? last : r - rim - 1 > 0 ? r - rim - 1 : 1;
    }
    drawLogin();
}
bool deskFits(const Vga* screen) { return screen->graphical() && screen->pixelWidth() >= 640 && screen->pixelHeight() >= 400; }
void termSplash(bool on);               // terminal.cpp
void deskRun(Vga* screen) {
    V = screen;
    W = static_cast<int>(V->pixelWidth());
    H = static_cast<int>(V->pixelHeight());
    U = H >= 1500 ? 2 : 1;
    g_font = H / U < 860 ? &SMALL : &MIDDLE;
    F = g_font->size * U;
    g_mouseX = W / 2; g_mouseY = H / 2;
    // The first terminal is made again on login, by a shell of its own.
    g_consoles[0].open = false;
    V->removeGrid(&g_consoles[0].grid);
    taskCurrent()->console = &g_deskKeys;
    taskCurrent()->name = "desktop";
    g_deskKeys.foreground = taskCurrent();
    readStatus(g_status);
    g_shown = nullptr;
    V->show(nullptr);
    V->setClip({0, 0, 0, 0});           // the picture of the boot animation stays
    layout();
    V->setClip({0, 0, W, H});
    termResized();
    opening();
    keysTo(&g_deskKeys);
    termSplash(false);
    g_active = true;
    mouseStart();
    for (;;) {
        pollKeyboard();
        Serial::pollConsole();
        netTick();
        drag();
        hover();
        while (g_eventOut != g_eventIn) {
            volatile Event& at = g_events[g_eventOut];
            uint8_t kind = at.kind;
            int value = at.value, x = at.x, y = at.y;
            g_eventOut = static_cast<uint8_t>((g_eventOut + 1) & 31);
            if (kind == E_PRESS) press(value, x, y);
            else if (kind == E_RELEASE) { viewEvent(1, value, x, y); if (!value && g_dragging) { drag(); g_dragging = false; if (g_shown && g_shown->grid.marked) copyMarked(); } }
            else if (g_locked) continue;
            else if (kind == E_WHEEL && !g_full && g_loud.w && inside(g_loud, x, y)) soundVolume(g_volume + (value > 128 ? 5 : -5), false);
            else if (kind == E_WHEEL && viewEvent(2, value, x, y)) continue;
            else if (kind == E_WHEEL) V->view((value - 128) * 3);
            else if (value == DESK_MENU) openMenu(!g_menu);
            else if (value == DESK_BACK || value == DESK_FORWARD) { if (shownView()) consolePush(g_shown, value == DESK_BACK ? KEY_PGUP : KEY_PGDN); else V->view(value == DESK_BACK ? V->lines() / 2 : -V->lines() / 2); }
            else {
                openMenu(false);
                if (value == DESK_FULL) toggleFull();
                else if (value == DESK_NEW) newTab();
                else if (value == DESK_NEXT) step(1);
                else if (value == DESK_BEFORE) step(-1);
                else if (value == DESK_LOCK) lock();
                else if (value == DESK_TASKS) taskManager();
                else tabNumber(value - DESK_TAB);
            }
        }
        if (g_menu && V->pointerOn && inside(g_menuBox, g_mouseX, g_mouseY)) {
            static int px = 0, py = 0;
            int i = (g_mouseY - g_menuBox.y - F / 2) / itemH();
            if ((px != g_mouseX || py != g_mouseY) && i >= 0 && i < ACTIONS) pick(i);
            px = g_mouseX; py = g_mouseY;
        }
        while (char k = getLastKey()) {
            if (g_locked) { loginKey(k); if (g_front != &g_deskKeys) break; }
            else if (g_menu) {
                if (k == KEY_DOWN || k == '\t') pick((g_pick + 1) % ACTIONS);
                else if (k == KEY_UP) pick((g_pick + ACTIONS - 1) % ACTIONS);
                else if (k == '\n') act(g_pick);
                else openMenu(false);
            }
        }
        clearInterruptRequest();
        clearUp();
        cpuRelax();
    }
}
