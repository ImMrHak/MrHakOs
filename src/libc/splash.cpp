#include <splash.hpp>
#include <draw.hpp>
#include <heap.hpp>
#include <interrupts.hpp>
#include <shell.hpp>
#include <string.hpp>
#include <ui.hpp>
#include "font.inc"

// The boot animation: stars swirl in from all sides and become a ring, a comet
// runs around it and loses sparks, the name appears letter by letter, and a line
// fills up with each finished part of the start. If a machine stops here, the
// line and the words below it tell how far it came. The login screen then opens
// out of the ring; see desktop.cpp.
//
// Each picture is made in memory. Only dots that changed go to the glass, which
// is slow to reach.

void termSplash(bool on);       // terminal.cpp

static const int STAGES = 6, LETTERS = 16, STARS = 300, SPARKS = 34;
static const int GATHER_MS = 950, RING_MS = 780, NAME_MS = 1150, LETTER_MS = 70, RISE_MS = 420;

struct Dot { int16_t x, y; uint16_t angle; uint8_t cover, glow; };
struct Star { uint16_t to, from; int16_t far, late; uint8_t size, tint; };
static Vga* g_screen = nullptr;
static uint32_t *g_new = nullptr, *g_old = nullptr; // this picture, and what is on the glass
static uint8_t *g_light = nullptr, *g_mark = nullptr;
static Dot* g_ring = nullptr;
static Star* g_star = nullptr;
static int g_w, g_h, g_atX, g_atY, g_unit = 1;  // size of the picture and where it is, each dot g_unit wide
static int g_cx, g_cy, g_r, g_count = 0, g_stage = 0, g_filled = 0;
static int g_letter[LETTERS + 1], g_letters = 0; // where each one begins
static const char* g_doing = "Starting";
static uint32_t g_startMs = 0, g_endMs = 0, g_lastMs = 0;
static uint32_t g_seed = 0x2545F491;
static uint64_t cycles() { uint32_t a, d; asm volatile("rdtsc" : "=a"(a), "=d"(d)); return static_cast<uint64_t>(d) << 32 | a; }
static uint32_t chance() { g_seed ^= g_seed << 13; g_seed ^= g_seed >> 17; g_seed ^= g_seed << 5; return g_seed; }

static void add(int x, int y, uint32_t rgb, int part) { if (x >= 0 && y >= 0 && x < g_w && y < g_h) { uint32_t& p = g_new[y * g_w + x]; p = mix(p, rgb, part); } }
// A soft point of light. x and y in sixteenths, so that it glides.
static void spark(int x, int y, int size, uint32_t rgb, int power) { // size: radius in sixteenths
    int x0 = (x - size) >> 4, x1 = (x + size) >> 4, y0 = (y - size) >> 4, y1 = (y + size) >> 4;
    for (int j = y0; j <= y1 + 1; j++) for (int i = x0; i <= x1 + 1; i++) {
        int dx = i * 16 - x, dy = j * 16 - y, far = dx * dx + dy * dy, all = size * size;
        if (far >= all) continue;
        int f = 255 - far * 255 / all;
        add(i, j, rgb, f * f / 255 * power / 255);
    }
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
    g_h = h / g_unit;
    g_w = (w < h * 4 / 3 ? w : h * 4 / 3) / g_unit;
    g_atX = (w - g_w * g_unit) / 2;
    g_atY = 0;
    g_cx = g_w / 2; g_cy = h * 2 / 5 / g_unit;
    g_r = h / 15 / g_unit;
    const size_t dots = static_cast<size_t>(g_w) * static_cast<size_t>(g_h);
    int half = g_r / 9 > 2 ? g_r / 9 : 2, reach = half * 7, n = g_r + reach + 1, most = 8 * n * (reach + 2);
    g_new = static_cast<uint32_t*>(kmallocAny(dots * 4));
    g_old = static_cast<uint32_t*>(kmallocAny(dots * 4));
    g_light = static_cast<uint8_t*>(kmallocAny(dots));
    g_star = static_cast<Star*>(kmallocAny(STARS * sizeof(Star)));
    g_ring = static_cast<Dot*>(kmallocAny(static_cast<size_t>(most) * sizeof(Dot)));
    g_mark = static_cast<uint8_t*>(kmallocAny(MARK_W * MARK_H));
    if (!g_new || !g_old || !g_light || !g_star || !g_ring || !g_mark) return; // a dark screen, for a moment
    for (size_t i = 0; i < dots; i++) g_old[i] = C_DARK;
    g_seed ^= static_cast<uint32_t>(cycles()) << 1;
    // The light behind the ring; a little noise hides its steps.
    const int wide = g_w / 2;
    for (int y = 0; y < g_h; y++) for (int x = 0; x < g_w; x++) {
        int dx = x - g_cx, dy = y - g_cy, far = root(static_cast<uint32_t>(dx * dx + dy * dy)), v = far >= wide ? 0 : (wide - far) * 255 / wide;
        v = v * v / 255;
        if (v) v += static_cast<int>(chance() % 21) - 10;
        g_light[y * g_w + x] = static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v);
    }
    for (int y = -n; y <= n; y++) for (int x = -n; x <= n; x++) {
        // Sixteenths of a dot give smooth edges.
        int off = root(static_cast<uint32_t>(x * x + y * y) * 256) - g_r * 16;
        if (off < 0) off = -off;
        int cover = half * 8 + 8 - off, near = 255 - off * 255 / (reach * 16);
        if (near <= 0 || g_count >= most) continue;
        g_ring[g_count++] = {static_cast<int16_t>(g_cx + x), static_cast<int16_t>(g_cy + y), static_cast<uint16_t>(angleOf(x, y)),
            static_cast<uint8_t>(cover <= 0 ? 0 : cover > 16 ? 255 : cover * 255 / 16), static_cast<uint8_t>(near * near / 255 * near / 255 * 100 / 255)};
    }
    for (int i = 0; i < STARS; i++) {
        int to = i * 1024 / STARS;
        g_star[i] = {static_cast<uint16_t>(to), static_cast<uint16_t>(300 + chance() % 420), static_cast<int16_t>(g_r * 2 + static_cast<int>(chance() % static_cast<uint32_t>(g_h * 2 / 3))),
            static_cast<int16_t>(chance() % 360), static_cast<uint8_t>(20 + chance() % 32), static_cast<uint8_t>(chance())};
    }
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

static uint32_t tintAt(int a) { a &= 1023; return mix(C_BLUE, C_VIOLET, a < 512 ? a / 2 : (1023 - a) / 2); }
static void drawLight(int t, int flash) {
    int breath = ease(t, 1400) * (200 + sine(t * 1024 / 3600) * 40 / 1024) / 255 + flash / 2;
    uint32_t shade[256];
    for (int i = 0; i < 256; i++) shade[i] = mix(C_DARK, 0x31508F, i * breath / 255 * 3 / 4);
    for (int i = 0, n = g_w * g_h; i < n; i++) g_new[i] = shade[g_light[i]];
}
static void drawStars(int t) {
    for (int i = 0; i < STARS; i++) {
        const Star& s = g_star[i];
        int own = t - s.late;
        if (own < 0 || own > GATHER_MS + 260) continue;
        uint32_t rgb = mix(tintAt(s.to), C_WHITE, s.tint / 2);
        int left = own > GATHER_MS ? 255 - (own - GATHER_MS) * 255 / 260 : 255, come = own < 200 ? own * 255 / 200 : 255;
        for (int k = 3; k >= 0; k--) { // with a tail
            int q = own - k * 16;
            if (q < 0) continue;
            if (q > GATHER_MS) q = GATHER_MS;
            int p = 1024 - q * 1024 / GATHER_MS;    // what is still to go; slow at first, then drawn in
            p = 1024 - (1024 - p) * (1024 - p) / 1024 * (1536 - (1024 - p) / 2) / 1024;
            int a = s.to + s.from * p / 1024, r = g_r * 16 + s.far * p / 64;
            spark(g_cx * 16 + sine(a) * r / 1024, g_cy * 16 - cosine(a) * r / 1024, s.size, rgb, left * come / 255 / (1 + k));
        }
    }
}
static int cometAt(int t) { return t * 1024 / 1500 + sine(t * 1024 / 3000) * 60 / 1024; }
static void drawRing(int t, int calm) {
    int there = ease(t - RING_MS, 700), turn = cometAt(t);
    if (!there) return;
    for (int i = 0; i < g_count; i++) {
        const Dot& d = g_ring[i];
        int behind = (turn - d.angle) & 1023, tail = behind < 640 ? (640 - behind) * 255 / 640 : 0;
        tail = tail * tail / 255;
        int light = 90 + tail * 165 / 255, glow = 26 + tail * 229 / 255;
        light += (255 - light) * calm / 255;
        glow += (255 - glow) * calm / 255;
        uint32_t colour = tintAt(d.angle + t / 4);
        if (tail > 200) colour = mix(colour, C_WHITE, (tail - 200) * 3);
        colour = mix(colour, C_WHITE, calm * 100 / 255);
        int body = d.cover * light / 255, halo = d.glow * glow / 255, all = (body > halo ? body : halo) * there / 255;
        uint32_t& p = g_new[d.y * g_w + d.x];
        p = mix(p, colour, all);
    }
    // Sparks that the comet lost. Each lives for a while and starts anew.
    for (int i = 0; i < SPARKS; i++) {
        int life = 520 + i * 37 % 380, age = (t + i * 173) % life, born = t - age;
        if (born < RING_MS + 350) continue;
        int a = cometAt(born) + (i * 71 % 40) - 20, out = age * (30 + i * 53 % 60) / 1000, r = (g_r + out * g_r / 60) * 16, left = 255 - age * 255 / life;
        a += age * (i % 3 + 1) / 26;
        spark(g_cx * 16 + sine(a) * r / 1024, g_cy * 16 - cosine(a) * r / 1024, 22 + i % 3 * 8, mix(tintAt(a), C_WHITE, 110), left * there / 255 * left / 255);
    }
    if (there > 100) { int r = g_r * 16; spark(g_cx * 16 + sine(turn) * r / 1024, g_cy * 16 - cosine(turn) * r / 1024, g_r * 5, C_WHITE, (there - 100) * 150 / 155 * (255 - calm) / 255); }
}
static void drawWave(int end) { // runs outward when everything is ready
    if (end <= 0 || end > 420) return;
    int r = g_r + ease(end, 420) * g_r * 2 / 255, thick = 3 + end / 40, power = 170 - end * 170 / 420;
    for (int y = -r - thick; y <= r + thick; y++) for (int x = -r - thick; x <= r + thick; x++) {
        int far = x * x + y * y;
        if (far < (r - thick) * (r - thick) || far > (r + thick) * (r + thick)) continue;
        int off = root(static_cast<uint32_t>(far) * 16) - r * 4;
        if (off < 0) off = -off;
        if (off < thick * 4) add(g_cx + x, g_cy + y, tintAt(angleOf(x, y)), (thick * 4 - off) * power / (thick * 4));
    }
}
static int nameY() { return g_cy + g_h / 8; }
static void drawName(int t) {
    int x0 = (g_w - MARK_W) / 2, y0 = nameY(), shine = (t - NAME_MS - 700) * (MARK_W + 200) / 900 - 60; // a light passes over it once
    for (int i = 0; i < g_letters; i++) {
        int p = ease(t - NAME_MS - i * LETTER_MS, RISE_MS);
        if (!p) continue;
        int lower = (255 - p) * 22 / 255;
        for (int y = 0; y < MARK_H; y++) for (int x = g_letter[i]; x < g_letter[i + 1]; x++) {
            int c = g_mark[y * MARK_W + x];
            if (!c) continue;
            int off = x + y / 2 - shine;
            uint32_t rgb = mix(C_WHITE, tintAt(x * 700 / MARK_W + 60), 40 + (255 - p) * 200 / 255);
            if (off < 0) off = -off;
            if (off < 40) rgb = mix(rgb, C_BLUE, (40 - off) * 4);
            add(x0 + x, y0 + y + lower, rgb, c * 17 * p / 255);
        }
    }
}
static int g_wordsPower = 0;
static void drawLine(int t, bool whole) {
    int length = MARK_W * 3 / 4, x0 = (g_w - length) / 2, y0 = nameY() + MARK_H + 44, seen = ease(t - NAME_MS - 100, 500);
    if (!seen) return;
    int want = whole ? 1000 : g_stage * 1000 / STAGES;
    g_filled += (want - g_filled + 7) / 8;
    int full = length * g_filled / 1000, run = t * length / 1100 % (length + 80) - 40;
    for (int x = 0; x < length; x++) for (int y = 0; y < 4; y++) {
        int edge = (x == 0 || x == length - 1) && (y == 0 || y == 3) ? 90 : 255, off = x - run;
        uint32_t rgb = x < full ? mix(C_BLUE, C_VIOLET, x * 255 / length) : 0x2A3342;
        if (off < 0) off = -off;
        if (x < full && off < 40) rgb = mix(rgb, C_WHITE, (40 - off) * 4);
        add(x0 + x, y0 + y, rgb, seen * edge / 255);
    }
    if (full > 2 && full < length) spark((x0 + full) * 16, y0 * 16 + 28, 130, C_WHITE, seen * 150 / 255);
    g_wordsPower = seen * 200 / 255;
    ui::smallText((g_w - ui::smallText(0, 0, g_doing, nullptr)) / 2, y0 + 34, g_doing, [](int x, int y, int cover) { add(x, y, 0x9FB0C6, cover * g_wordsPower / 255); });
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
            if (g_unit == 1) g_screen->blit(g_atX + from, g_atY + y, x - from, 1, a + from, g_w);
            else for (int k = from; k < x; k++) g_screen->fill(g_atX + k * g_unit, g_atY + y * g_unit, g_unit, g_unit, a[k]);
        }
    }
}

static void frame(uint32_t now) {
    int t = static_cast<int>(now - g_startMs), end = g_endMs ? static_cast<int>(now - g_endMs) : 0;
    if (!g_screen->graphical()) {
        int full = t * 24 / 900;
        g_screen->set_xy(28, 13);
        for (int i = 0; i < 24; i++) { g_screen->set_color(i < full ? 12 : 8, 0); g_screen->putChar(i < full ? 0x2588 : 0x2591); }
        g_screen->flush();
        return;
    }
    int calm = end > 200 ? 255 : end * 255 / 200; // at the end all of it lights up
    drawLight(t, calm);
    drawStars(t);
    drawRing(t, calm);
    drawWave(end);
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
        uint32_t show = screen->graphical() ? 3000 : 900;
        while (timerMillis() - g_startMs < show && !keyWaiting()) { pollKeyboard(); cpuRelax(); }
        g_endMs = timerMillis() | 1;
        while (screen->graphical() && timerMillis() - g_endMs < 380 && !keyWaiting()) { pollKeyboard(); cpuRelax(); }
        g_screen = nullptr;             // from here on the timer leaves it alone
    }
    kfree(g_new); kfree(g_old); kfree(g_light); kfree(g_star); kfree(g_ring); kfree(g_mark);
    g_new = g_old = nullptr; g_light = g_mark = nullptr; g_star = nullptr; g_ring = nullptr;
    if (keep || !screen) { if (!keep) termSplash(false); return; }
    if (screen->graphical()) screen->fill(0, 0, static_cast<int>(screen->pixelWidth()), static_cast<int>(screen->pixelHeight()), C_DARK);
    screen->set_color(7, 0);
    screen->clear();
    screen->set_cursor_enabled(true);
    termSplash(false);
}
