#include <splash.hpp>
#include <draw.hpp>
#include <heap.hpp>
#include <interrupts.hpp>
#include <land.hpp>
#include <motion.hpp>
#include <shell.hpp>
#include <string.hpp>
#include <ui.hpp>
#include "font.inc"

// The boot screen: the lines of a map spread over the dark, two peaks are drawn, the
// name follows, and a line fills up with each finished part of the start. If a machine
// stops here, the line and the words below it tell how far it came. The map is that of
// the background of the desktop (land.cpp), which then fills in; see desktop.cpp.
//
// Each picture is made in memory. Only dots that changed go to the glass, which is slow
// to reach.

void termSplash(bool on);       // terminal.cpp

static const int STAGES = 6, LETTERS = 16;
static const int SPREAD_MS = 1500, PEAKS_MS = 350, DRAW_MS = 900, NAME_MS = 1050, LETTER_MS = 45, RISE_MS = 420;
static const uint32_t INK = 0x63BC93, LINES = 0x4E7A67;

static Vga* g_screen = nullptr;
static uint32_t *g_new = nullptr, *g_old = nullptr; // this picture, and what is on the glass
static uint8_t *g_map = nullptr, *g_far = nullptr, *g_mark = nullptr; // map: how much of a line (0-15) << 4 | its height; far: how late a dot appears
static int g_w, g_h, g_unit = 1;        // size of the picture, each dot g_unit wide
static int g_cx, g_cy, g_size, g_stage = 0, g_filled = 0;
static int g_letter[LETTERS + 1], g_letters = 0; // where each one begins
static const char* g_doing = "Starting";
static uint32_t g_startMs = 0, g_endMs = 0, g_lastMs = 0;
static uint64_t cycles() { uint32_t a, d; asm volatile("rdtsc" : "=a"(a), "=d"(d)); return static_cast<uint64_t>(d) << 32 | a; }

static void add(int x, int y, uint32_t rgb, int part) { if (x >= 0 && y >= 0 && x < g_w && y < g_h) { uint32_t& p = g_new[y * g_w + x]; p = mix(p, rgb, part); } }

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
    g_h = h / g_unit; g_w = w / g_unit;
    g_cx = g_w / 2; g_cy = g_h * 2 / 5; g_size = g_h / 6;
    const size_t dots = static_cast<size_t>(g_w) * static_cast<size_t>(g_h);
    g_new = static_cast<uint32_t*>(kmallocAny(dots * 4));
    g_old = static_cast<uint32_t*>(kmallocAny(dots * 4));
    g_map = static_cast<uint8_t*>(kmallocAny(dots));
    g_far = static_cast<uint8_t*>(kmallocAny(dots));
    g_mark = static_cast<uint8_t*>(kmallocAny(MARK_W * MARK_H));
    LandRow r;
    if (!g_new || !g_old || !g_map || !g_far || !g_mark || !landStart(r, g_w, g_h)) return; // a dark screen, for a moment
    for (size_t i = 0; i < dots; i++) g_old[i] = C_DARK;
    const int most = root(static_cast<uint32_t>(g_cx * g_cx + (g_h - g_cy) * (g_h - g_cy))) + 1;
    for (int y = 0; y < g_h; y++) {
        landRow(r, y, g_w, g_h, 16);
        for (int x = 0; x < g_w; x++) {
            int at = y * g_w + x, dx = x - g_cx, dy = y - g_cy;
            g_map[at] = static_cast<uint8_t>(r.cover[x] >> 4 << 4 | (r.step[x] & 15));
            if (r.cover[x] >> 4) g_far[at] = static_cast<uint8_t>(root(static_cast<uint32_t>(dx * dx + dy * dy)) * 255 / most);
        }
    }
    landEnd(r);
    uint32_t total = MARK_W * MARK_H, at = 0;
    for (uint32_t k = 0; at < total;) { // as in vga.cpp
        auto next = [&]() { uint8_t b = MARK[k / 2]; return static_cast<uint8_t>(k++ & 1 ? b >> 4 : b & 15); };
        uint8_t v = next(), more = v == 0 || v == 15 ? next() : 0;
        for (int i = 0; i <= more && at < total; i++) g_mark[at++] = v;
    }
    bool before = false;
    for (int x = 0; x < MARK_W; x++) { // empty columns separate the letters
        bool ink = false;
        for (int y = 0; y < MARK_H; y++) if (g_mark[y * MARK_W + x]) ink = true;
        if (ink && !before && g_letters < LETTERS) g_letter[g_letters++] = x;
        before = ink;
    }
    g_letter[g_letters] = MARK_W;
    g_startMs = timerMillis();
    g_screen = screen;
}

static void drawMap(int t, int calm) {
    // How bright each line is: it appears from the middle outwards, and a slow light climbs up the heights.
    int seen[256], light[16];
    for (int i = 0; i < 256; i++) seen[i] = ease(t - i * SPREAD_MS / 255, 700);
    for (int i = 0; i < 16; i++) light[i] = 95 + sine(t * 1024 / 4200 - i * 70) * 45 / 1024 + calm * 60 / 255;
    uint32_t tone[256];
    for (int i = 0; i < 256; i++) tone[i] = mix(C_DARK, LINES, i);
    for (int i = 0, n = g_w * g_h; i < n; i++) {
        const uint8_t m = g_map[i];
        g_new[i] = m < 16 ? C_DARK : tone[(m >> 4) * 17 * seen[g_far[i]] / 255 * light[m & 15] / 255];
    }
}
static void drawPeaks(int t) { // an M of two peaks, in one stroke
    static const int P[5][2] = {{22, 204}, {86, 66}, {128, 142}, {170, 66}, {234, 204}}; // as in ui.cpp, on a sheet of 256
    static const int LONG[4] = {152, 87, 87, 152};
    int left = glide(t - PEAKS_MS, DRAW_MS) * 478 / 1024;
    if (t < PEAKS_MS || !left) return;
    int s = g_size, x0 = g_cx - s / 2, y0 = g_cy - s / 2;
    int ends[4][2], parts = 0;
    for (; parts < 4 && left > 0; left -= LONG[parts++]) for (int k = 0; k < 2; k++) ends[parts][k] = P[parts][k] + (P[parts + 1][k] - P[parts][k]) * (left < LONG[parts] ? left : LONG[parts]) / LONG[parts];
    const int soft = 256 * 8 / s + 1;   // half a dot, in eighths
    for (int y = 0; y < s; y++) for (int x = 0; x < s; x++) {
        int u = (x * 2 + 1) * 128 / s, v = (y * 2 + 1) * 128 / s, near = 1 << 20;
        for (int i = 0; i < parts; i++) {
            int dx = ends[i][0] - P[i][0], dy = ends[i][1] - P[i][1], l = dx * dx + dy * dy, p = (u - P[i][0]) * dx + (v - P[i][1]) * dy;
            if (!l) l = 1;
            if (p < 0) p = 0;
            if (p > l) p = l;
            int ex = (u - P[i][0]) * 8 - dx * 8 * p / l, ey = (v - P[i][1]) * 8 - dy * 8 * p / l, d = ex * ex + ey * ey;
            if (d < near) near = d;
        }
        int cover = 17 * 8 + soft / 2 - root(static_cast<uint32_t>(near));
        if (cover > 0) add(x0 + x, y0 + y, INK, cover >= soft ? 255 : cover * 255 / soft);
    }
}
static int nameY() { return g_cy + g_size * 3 / 4; }
static void drawName(int t) {
    int x0 = (g_w - MARK_W) / 2, y0 = nameY();
    for (int i = 0; i < g_letters; i++) {
        int p = ease(t - NAME_MS - i * LETTER_MS, RISE_MS);
        if (!p) continue;
        int lower = (255 - p) * 12 / 255;
        for (int y = 0; y < MARK_H; y++) for (int x = g_letter[i]; x < g_letter[i + 1]; x++) if (int c = g_mark[y * MARK_W + x]) add(x0 + x, y0 + y + lower, 0xF4F4F2, c * 17 * p / 255);
    }
}
static int g_wordsPower = 0;
static void drawLine(int t, bool whole) {
    int length = MARK_W * 3 / 4, x0 = (g_w - length) / 2, y0 = nameY() + MARK_H + 40, seen = ease(t - NAME_MS - 100, 500);
    if (!seen) return;
    int want = whole ? 1000 : g_stage * 1000 / STAGES;
    g_filled += (want - g_filled + 7) / 8;
    int full = length * g_filled / 1000;
    for (int x = 0; x < length; x++) for (int y = 0; y < 3; y++) add(x0 + x, y0 + y, x < full ? INK : 0x3A3E40, seen);
    g_wordsPower = seen * 220 / 255;
    ui::smallText((g_w - ui::smallText(0, 0, g_doing, nullptr)) / 2, y0 + 34, g_doing, [](int x, int y, int cover) { add(x, y, 0xA9AEAF, cover * g_wordsPower / 255); });
}
static void present() {
    const Rect all = {0, 0, static_cast<int>(g_screen->pixelWidth()), static_cast<int>(g_screen->pixelHeight())};
    g_screen->setClip(all);
    for (int y = 0; y < g_h; y++) {
        uint32_t *a = g_new + y * g_w, *b = g_old + y * g_w;
        for (int x = 0; x < g_w; x++) {
            if (a[x] == b[x]) continue;
            int from = x;
            for (; x < g_w && a[x] != b[x]; x++) b[x] = a[x];
            if (g_unit == 1) g_screen->blit(from, y, x - from, 1, a + from, g_w);
            else for (int k = from; k < x; k++) g_screen->fill(k * g_unit, y * g_unit, g_unit, g_unit, a[k]);
        }
    }
}

static void frame(uint32_t now) {
    int t = static_cast<int>(now - g_startMs), end = g_endMs ? static_cast<int>(now - g_endMs) : 0;
    if (!g_screen->graphical()) {
        int full = t * 24 / 900;
        g_screen->set_xy(28, 13);
        for (int i = 0; i < 24; i++) { g_screen->set_color(i < full ? 10 : 8, 0); g_screen->putChar(i < full ? 0x2588 : 0x2591); }
        g_screen->flush();
        return;
    }
    drawMap(t, end > 200 ? 255 : end * 255 / 200); // at the end all of it lights up
    drawPeaks(t);
    drawName(t);
    drawLine(t, end > 0);
    present();
}
void splashFrame() {
    static volatile bool busy = false;  // the timer interrupt also comes here
    static uint64_t last = 0, took = 0;
    uint32_t now = timerMillis();
    // On a slow screen the start itself still gets half of the time.
    if (!g_screen || busy || now - g_lastMs < 16 || cycles() - last < took) return;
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
void splashTimer() { if (g_screen && g_screen->graphical()) splashFrame(); }
void splashStage(const char* next) { g_stage++; g_doing = next; termTick(); }

void splashEnd(bool keep) {
    Vga* screen = g_screen;
    if (screen) {
        // Long enough to be seen, never in the way: any key goes straight on.
        uint32_t show = screen->graphical() ? 2600 : 900;
        while (timerMillis() - g_startMs < show && !keyWaiting()) { pollKeyboard(); cpuRelax(); }
        g_endMs = timerMillis() | 1;
        while (screen->graphical() && timerMillis() - g_endMs < 380 && !keyWaiting()) { pollKeyboard(); cpuRelax(); }
        g_screen = nullptr;             // from here on the timer leaves it alone
    }
    kfree(g_new); kfree(g_old); kfree(g_map); kfree(g_far); kfree(g_mark);
    g_new = g_old = nullptr; g_map = g_far = g_mark = nullptr;
    if (keep || !screen) { if (!keep) termSplash(false); return; }
    if (screen->graphical()) screen->fill(0, 0, static_cast<int>(screen->pixelWidth()), static_cast<int>(screen->pixelHeight()), C_DARK);
    screen->set_color(7, 0);
    screen->clear();
    screen->set_cursor_enabled(true);
    termSplash(false);
}
