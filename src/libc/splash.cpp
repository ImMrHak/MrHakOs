#include <splash.hpp>
#include <draw.hpp>
#include <heap.hpp>
#include <interrupts.hpp>
#include <shell.hpp>
#include "font.inc"

// The boot animation: a ring draws itself and a light runs around it, the name
// appears letter by letter, and a line fills up with each finished part of the
// start. If a machine stops here, the line tells how far it came. The login
// screen then opens out of the ring; see desktop.cpp.

void termSplash(bool on);       // terminal.cpp

static const int STAGES = 5, LETTERS = 16;
static const int DRAW_MS = 550, NAME_MS = 420, LETTER_MS = 75, RISE_MS = 340;

struct Dot { int16_t x, y; uint16_t angle; uint8_t cover, glow; };
static Vga* g_screen = nullptr;
static Dot* g_ring = nullptr;
static uint8_t* g_mark = nullptr;
static int g_count = 0, g_unit = 1, g_stage = 0, g_filled = 0;
static int g_letter[LETTERS + 1], g_letters = 0; // where each one begins
static uint32_t g_startMs = 0, g_endMs = 0, g_lastMs = 0, g_settled = 0;

// Fast at first, then slower. 0-255 of 0-255.
static int ease(int t, int length) {
    if (t >= length) return 255;
    if (t <= 0) return 0;
    int left = 255 - t * 255 / length;
    return 255 - left * left / 255 * left / 255;
}

void splashStart(Vga* screen) {
    g_startMs = timerMillis();
    termSplash(true);
    if (!screen->graphical()) {
        g_screen = screen;
        screen->clear();
        screen->set_cursor_enabled(false);
        screen->set_color(15, 0);
        screen->set_xy(34, 10);
        for (const char* p = "M r H a k O S"; *p; p++) screen->putChar(static_cast<uint8_t>(*p));
        return;
    }
    int w = static_cast<int>(screen->pixelWidth()), h = static_cast<int>(screen->pixelHeight());
    screen->fill(0, 0, w, h, C_DARK);
    g_unit = h >= 1300 ? 2 : 1;
    int r = h / 15, half = r / 9 > 2 ? r / 9 : 2, reach = half * 6, cx = w / 2, cy = h * 2 / 5, n = r + reach + 1;
    int most = 8 * n * (reach + 2);
    g_ring = static_cast<Dot*>(kmallocAny(static_cast<size_t>(most) * sizeof(Dot)));
    for (int y = -n; g_ring && y <= n; y++) for (int x = -n; x <= n; x++) {
        // Sixteenths of a pixel give smooth edges.
        int off = root(static_cast<uint32_t>(x * x + y * y) * 256) - r * 16;
        if (off < 0) off = -off;
        int cover = half * 8 + 8 - off, near = 255 - off * 255 / (reach * 16);
        if (near <= 0 || g_count >= most) continue;
        g_ring[g_count++] = {static_cast<int16_t>(cx + x), static_cast<int16_t>(cy + y), static_cast<uint16_t>(angleOf(x, y)),
            static_cast<uint8_t>(cover <= 0 ? 0 : cover > 16 ? 255 : cover * 255 / 16), static_cast<uint8_t>(near * near / 255 * near / 255 * 100 / 255)};
    }
    uint32_t total = MARK_W * MARK_H, at = 0;
    g_mark = static_cast<uint8_t*>(kmallocAny(total));
    for (uint32_t k = 0; g_mark && at < total;) { // as in vga.cpp
        auto next = [&]() { uint8_t b = MARK[k / 2]; return static_cast<uint8_t>(k++ & 1 ? b >> 4 : b & 15); };
        uint8_t v = next(), more = v == 0 || v == 15 ? next() : 0;
        for (int i = 0; i <= more && at < total; i++) g_mark[at++] = v;
    }
    bool before = false;
    for (int x = 0; g_mark && x < MARK_W; x++) { // empty columns separate the letters
        bool ink = false;
        for (int y = 0; y < MARK_H; y++) if (g_mark[y * MARK_W + x]) ink = true;
        if (ink && !before && g_letters < LETTERS) g_letter[g_letters++] = x;
        before = ink;
    }
    g_letter[g_letters] = MARK_W;
    g_startMs = timerMillis();
    g_screen = screen;
}

static void drawRing(int t, int end) {
    int drawn = ease(t, DRAW_MS) * 1024 / 255, turn = t * 1024 / 1500;
    int calm = end > 250 ? 255 : end; // at the end all of it lights up
    for (int i = 0; i < g_count; i++) {
        const Dot& d = g_ring[i];
        if (d.angle > drawn) continue;
        int behind = (turn - d.angle) & 1023, tail = behind < 640 ? (640 - behind) * 255 / 640 : 0;
        int tip = drawn - d.angle;          // the pen that draws it glows
        if (drawn < 1024 && tip < 160) { int p = (160 - tip) * 255 / 160; if (p > tail) tail = p; }
        tail = tail * tail / 255;
        int light = 70 + tail * 185 / 255, glow = 20 + tail * 235 / 255;
        light += (255 - light) * calm / 255;
        glow += (200 - glow) * calm / 255;
        int shade = (d.angle + t / 4) & 1023;
        uint32_t colour = mix(C_BLUE, C_VIOLET, shade < 512 ? shade / 2 : (1023 - shade) / 2);
        if (tail > 200) colour = mix(colour, C_WHITE, (tail - 200) * 3);
        int body = d.cover * light / 255, halo = d.glow * glow / 255;
        g_screen->pixel(d.x, d.y, mix(C_DARK, colour, body > halo ? body : halo));
    }
}
static void drawName(int t, int w, int h) {
    int x0 = (w - MARK_W * g_unit) / 2, y0 = h * 2 / 5 + h / 8, room = 14;
    for (int i = 0; g_mark && i < g_letters; i++) {
        int p = ease(t - NAME_MS - i * LETTER_MS, RISE_MS);
        if (!p || g_settled >> i & 1) continue;
        if (p == 255) g_settled |= 1u << i;
        int lower = (255 - p) * room / 255;
        for (int y = 0; y < MARK_H + room; y++) for (int x = g_letter[i]; x < g_letter[i + 1]; x++) {
            int from = y - lower;
            int c = from >= 0 && from < MARK_H ? g_mark[from * MARK_W + x] : 0;
            g_screen->fill(x0 + x * g_unit, y0 + y * g_unit, g_unit, g_unit, mix(C_DARK, C_WHITE, c * 17 * p / 255));
        }
    }
}
static void drawLine(int t, int w, int h, bool whole) {
    int length = MARK_W * g_unit * 2 / 3, thick = 3 * g_unit, x0 = (w - length) / 2, y0 = h * 2 / 5 + h / 8 + (MARK_H + 44) * g_unit;
    int want = whole ? 1000 : g_stage * 1000 / STAGES, seen = ease(t - NAME_MS, 400);
    if (!seen) return;
    g_filled += (want - g_filled + 7) / 8;
    int full = length * g_filled / 1000;
    for (int x = 0; x < length; x++)
        g_screen->fill(x0 + x, y0, 1, thick, mix(C_DARK, x < full ? mix(C_BLUE, C_VIOLET, x * 255 / length) : 0x2A3342, seen));
}

static uint64_t cycles() { uint32_t a, d; asm volatile("rdtsc" : "=a"(a), "=d"(d)); return static_cast<uint64_t>(d) << 32 | a; }
static void frame(uint32_t now) {
    int t = static_cast<int>(now - g_startMs), end = g_endMs ? static_cast<int>(now - g_endMs) : 0;
    if (!g_screen->graphical()) {
        int full = t * 24 / 900;
        g_screen->set_xy(28, 13);
        for (int i = 0; i < 24; i++) { g_screen->set_color(i < full ? 12 : 8, 0); g_screen->putChar(i < full ? 0x2588 : 0x2591); }
        g_screen->flush();
        return;
    }
    int w = static_cast<int>(g_screen->pixelWidth()), h = static_cast<int>(g_screen->pixelHeight());
    drawRing(t, end);
    drawName(t, w, h);
    drawLine(t, w, h, end > 0);
}
void splashFrame() {
    static volatile bool busy = false;  // the timer interrupt also comes here
    static uint64_t last = 0, took = 0;
    uint32_t now = timerMillis();
    // On a slow screen the start itself still gets most of the time.
    if (!g_screen || busy || now - g_lastMs < 16 || cycles() - last < 2 * took) return;
    busy = true;
    g_lastMs = now;
    uint64_t begin = cycles();
    frame(now);
    last = cycles();
    took = last - begin;
    busy = false;
}
// Parts of the start keep the processor to themselves; the timer keeps the
// picture moving meanwhile.
void splashTimer() { if (g_screen && g_screen->graphical() && g_ring) splashFrame(); }
void splashStage() { g_stage++; termTick(); }

void splashEnd(bool keep) {
    if (!g_screen) return;
    // Long enough to be seen, never in the way: any key goes straight on.
    uint32_t show = g_screen->graphical() ? 1450 : 900;
    while (timerMillis() - g_startMs < show && !keyWaiting()) { pollKeyboard(); cpuRelax(); }
    g_endMs = timerMillis() | 1;
    while (g_screen->graphical() && timerMillis() - g_endMs < 300 && !keyWaiting()) { pollKeyboard(); cpuRelax(); }
    Vga* screen = g_screen;
    g_screen = nullptr;                 // from here on the timer leaves it alone
    kfree(g_ring);
    kfree(g_mark);
    g_ring = nullptr; g_mark = nullptr; g_count = 0;
    if (keep) return;
    if (screen->graphical()) screen->fill(0, 0, static_cast<int>(screen->pixelWidth()), static_cast<int>(screen->pixelHeight()), C_DARK);
    screen->set_color(7, 0);
    screen->clear();
    screen->set_cursor_enabled(true);
    termSplash(false);
}
