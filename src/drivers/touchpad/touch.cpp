#include <touch.hpp>
#include <console.hpp>
#include <desktop.hpp>
#include <interrupts.hpp>
#include <serial.hpp>
#include <string.hpp>
#include <text.hpp>

bool g_touchTap = true, g_touchNatural = true, g_touchOff = false;
const char* g_touchName = nullptr;

// ---------------------------------------------------------------------------
// Fingers to gestures
//
//   one finger       moves the pointer; a tap is a click, a tap and then holding drags; at the edge of the pad the finger may be put down anew
//   two fingers      scroll; a tap is a right click; sideways: back and forward; apart and together: larger, smaller
//   three or four    sideways: the list of windows; up: the same, it stays; down: the empty desktop; a tap is the middle button
// ---------------------------------------------------------------------------
enum Mode { M_NEW, M_MOVE, M_SCROLL, M_PINCH, M_LIST, M_DONE };
static const int DROP_MS = 300, BOUNCE_MS = 60, EDGE = 700; // a drag goes on when the finger is back by then: at the edge of the pad, and anywhere, as pads lose a finger for a moment
static const int TAP_MOVE = 150, TAP_MS = 220, AGAIN_MS = 260, SCROLL_STEP = 330, SWIPE = 1100, PINCH_STEP = 700, LIST_STEP = 1300;
static Fingers g_last;
static Mode g_mode = M_NEW;
static uint32_t g_downMs = 0, g_changeMs = 0, g_tapMs = 0;  // first finger; number of fingers; last tap
static int g_most = 0, g_way = 0;       // fingers in this touch; how far they went
static int g_sumX = 0, g_sumY = 0, g_sumApart = 0;
static int g_restX = 0, g_restY = 0, g_held = 0;            // held: the buttons as last told
static bool g_dragging = false, g_pressed = false, g_mayTap = false;
static int g_speed = 0, g_glide = 0;    // of scrolling, hundredths of a millimetre in a second
static uint32_t g_frameMs = 0, g_glideMs = 0;

static void buttons(int now) { if (now != g_held) { g_held = now; deskMouse(0, 0, now, 0); } }
static int size(int v) { return v < 0 ? -v : v; }
static int apart(const Fingers& f) { // of the first two; the longer side and half of the other are close enough
    int x = size(f.at[0].x - f.at[1].x), y = size(f.at[0].y - f.at[1].y);
    return x > y ? x + y / 2 : y + x / 2;
}
static void scrollBy(int way) { // the way of the fingers down the pad
    g_sumY += way;
    const int ticks = g_sumY / SCROLL_STEP;
    if (!ticks) return;
    g_sumY -= ticks * SCROLL_STEP;
    deskScroll(g_touchNatural ? ticks : -ticks);
}
static uint32_t g_dropMs = 0;            // lifted while dragging
static int g_dropWait = 0;               // how long the finger may stay away
static void dropped() { g_dropMs = 0; if (g_dragging) { g_dragging = false; buttons(0); } }
static void lifted(uint32_t now) {
    if (g_mode == M_LIST) deskKey(DESK_SWITCHED);
    if (g_dragging) {
        const Finger& at = g_last.at[0];
        const bool edge = at.x < EDGE || at.y < EDGE || at.x > g_last.w - EDGE || at.y > g_last.h - EDGE;
        g_dropMs = now | 1; g_dropWait = edge && g_way >= TAP_MOVE ? DROP_MS : BOUNCE_MS;
        return;
    }
    const bool quick = now - g_downMs <= static_cast<uint32_t>(TAP_MS) && g_way < TAP_MOVE;
    if (g_mode == M_SCROLL && size(g_speed) > 4000 && now - g_frameMs < 60) { g_glide = g_speed; g_glideMs = now; } // it goes on by itself
    if (!g_touchTap || !g_mayTap || g_pressed || !quick || g_most > 3) return;
    const int which = g_most == 1 ? 1 : g_most == 2 ? 2 : 4;
    deskMouse(0, 0, which, 0);
    deskMouse(0, 0, 0, 0);
    g_tapMs = which == 1 && !g_tapMs ? now | 1 : 0; // the second tap ends it: what follows a double click is a new touch
}
void touchMoved(const Fingers& f) {
    const uint32_t now = timerMillis();
    if (f.count == 1 && g_last.count == 1) { // did the pad forget to say that the finger left?
        const int far = size(f.at[0].x - g_last.at[0].x) + size(f.at[0].y - g_last.at[0].y);
        if (f.at[0].id != g_last.at[0].id || (now - g_frameMs > 150 && far > 800)) { Fingers none = f; none.count = 0; none.left = none.right = false; touchMoved(none); dropped(); }
    }
    const int n = f.count, was = g_last.count;
    if (n && !was) { // a new touch
        g_downMs = g_changeMs = now;
        g_most = g_way = g_sumX = g_sumY = g_sumApart = g_speed = 0;
        g_restX = g_restY = 0;
        g_mode = M_NEW;
        g_pressed = false;
        if (g_tapMs && now - g_tapMs >= static_cast<uint32_t>(AGAIN_MS)) g_tapMs = 0; // that tap is long over
        g_mayTap = !g_glide && now - keyTyped() > 400;      // stopping a page is no click, nor is the hand while typing
        g_glide = 0;
        if (g_dropMs) { g_dropMs = 0; g_tapMs = 0; if (n == 1) g_mode = M_MOVE; else dropped(); }
    }
    if (g_dragging && n > 1) dropped();
    if (n > g_most) g_most = n;
    if (n != was && was && n) {
        g_changeMs = now;
        if (n < was && g_mode != M_MOVE) { if (g_mode == M_LIST) deskKey(DESK_SWITCHED); g_mode = M_DONE; } // the others follow
        else if (g_mode != M_LIST) { g_mode = M_NEW; g_sumX = g_sumY = g_sumApart = 0; }
    }
    // The buttons of the pad itself.
    int press = (f.left ? 1 : 0) | (f.right ? 2 : 0);
    if (f.left && f.corner) {
        static int kind = 1;            // decided when it goes down
        if (!g_last.left) kind = n >= 3 ? 4 : n == 2 ? 2 : n == 1 && f.at[0].x > f.w * 6 / 10 && f.at[0].y > f.h * 8 / 10 ? 2 : 1;
        press = kind;
    }
    if (press) g_pressed = true;
    if (press || (g_held && !g_dragging)) buttons(press);
    if (!n) { if (was) lifted(now); g_last = f; g_frameMs = now; return; }

    // How far has each finger gone that was there before?
    int dx = 0, dy = 0, farX = 0, farY = 0, same = 0;
    const int seen = n < 5 ? n : 5, before = was < 5 ? was : 5;
    for (int i = 0; i < seen; i++) for (int k = 0; k < before; k++) if (f.at[i].id == g_last.at[k].id) {
        const int x = f.at[i].x - g_last.at[k].x, y = f.at[i].y - g_last.at[k].y;
        dx += x; dy += y; same++;
        if (size(x) + size(y) > size(farX) + size(farY)) { farX = x; farY = y; }
    }
    if (same) { dx /= same; dy /= same; }
    if (n != was) dx = dy = farX = farY = 0;                // places jump when fingers come and go
    const int wider = n == 2 && was == 2 ? apart(f) - apart(g_last) : 0;
    g_way += size(dx) + size(dy) + size(wider) / 2;

    if (press || n == 1) {
        if (g_mode == M_DONE && (press || now - g_changeMs > 250)) g_mode = M_NEW;
        // One presses, another one drags: the one that moves counts.
        if (press) { dx = farX; dy = farY; }
        if (g_mode == M_NEW) {
            g_sumX += dx; g_sumY += dy;
            const bool again = g_touchTap && g_mayTap && !press && g_most == 1 && g_tapMs && g_downMs - g_tapMs < static_cast<uint32_t>(AGAIN_MS); // just tapped
            const bool far = size(g_sumX) + size(g_sumY) > (press ? 80 : again ? TAP_MOVE : 40);
            if (again && (far || g_way >= TAP_MOVE || now - g_downMs > static_cast<uint32_t>(TAP_MS))) { g_dragging = true; g_tapMs = 0; buttons(1); }
            if (far) { g_mode = M_MOVE; dx = dy = 0; }
        }
        if (g_mode == M_MOVE) {
            g_restX += dx * 12; g_restY += dy * 12;         // 12 steps for a millimetre
            const int mx = g_restX / 100, my = g_restY / 100;
            g_restX -= mx * 100; g_restY -= my * 100;
            if (mx || my) deskMouse(mx, my, g_held, 0);
        }
    } else if (n == 2) {
        if (g_mode == M_NEW || g_mode == M_MOVE) {
            if (g_mode == M_MOVE) { g_mode = M_NEW; g_sumX = g_sumY = g_sumApart = 0; }
            g_sumX += dx; g_sumY += dy; g_sumApart += wider;
            if (size(g_sumApart) > 500 && size(g_sumApart) > 2 * (size(g_sumX) + size(g_sumY))) { g_mode = M_PINCH; g_sumApart = 0; }
            else if (size(g_sumY) > 120 && size(g_sumY) >= size(g_sumX)) { g_mode = M_SCROLL; g_sumY = 0; }
            else if (size(g_sumX) > SWIPE && size(g_sumX) > 2 * size(g_sumY)) { pushKey(static_cast<char>((g_sumX > 0) == g_touchNatural ? KEY_BACK : KEY_FORWARD)); g_mode = M_DONE; }
        } else if (g_mode == M_SCROLL) {
            scrollBy(dy);
            const int ms = static_cast<int>(now - g_frameMs);
            if (ms > 0 && ms < 100) g_speed = (g_speed * 3 + dy * 1000 / ms) / 4;
        } else if (g_mode == M_PINCH) {
            g_sumApart += wider;
            if (size(g_sumApart) > PINCH_STEP) { pushKey(static_cast<char>(g_sumApart > 0 ? KEY_BIGGER : KEY_SMALLER)); g_sumApart = 0; }
        }
    } else {
        if (g_mode == M_MOVE || g_mode == M_SCROLL || g_mode == M_PINCH) { g_mode = M_NEW; g_sumX = g_sumY = 0; }
        g_sumX += dx; g_sumY += dy;
        if (g_mode == M_NEW) {
            if (size(g_sumX) > 700 && size(g_sumX) > size(g_sumY)) { deskKey(g_sumX > 0 ? DESK_SWITCH : DESK_SWITCHBACK); g_mode = M_LIST; g_sumX = 0; }
            else if (size(g_sumY) > 900) { deskKey(g_sumY < 0 ? DESK_ALL : DESK_SHOW); g_mode = M_DONE; }
        } else if (g_mode == M_LIST && size(g_sumX) > LIST_STEP) { deskKey(g_sumX > 0 ? DESK_SWITCH : DESK_SWITCHBACK); g_sumX = 0; }
    }
    g_last = f;
    g_frameMs = now;
}
void touchTick() {
    const uint32_t now = timerMillis();
    if (g_dropMs && static_cast<int>(now - g_dropMs) > g_dropWait) dropped();
    if (g_glide && now - g_glideMs >= 15) {
        int ms = static_cast<int>(now - g_glideMs);
        if (ms > 60) ms = 60;
        g_glideMs = now;
        scrollBy(g_glide * ms / 1000);
        g_glide -= g_glide * ms / 330;
        if (size(g_glide) < 1500) g_glide = 0;
    }
    // Holding still after a tap: drag, also when the pad says nothing new.
    if (g_last.count == 1 && g_mode == M_NEW && !g_held) { Fingers f = g_last; if (now - g_downMs > static_cast<uint32_t>(TAP_MS) && g_tapMs) touchMoved(f); }
}

// ---------------------------------------------------------------------------
// Pads at the PS/2 port. They start as a mouse; after a secret knock they tell
// where the fingers are, in packets of six bytes.
// ---------------------------------------------------------------------------
static enum { P_NONE, P_SYNAPTICS, P_ELAN3, P_ELAN4 } g_kind = P_NONE;
static uint8_t g_part[6];
static int g_parts = 0;
static uint32_t g_partMs = 0;
static int g_wide = 6000, g_high = 3500, g_perX = 40, g_perY = 40;    // points for a millimetre
static int g_lowX = 0, g_highY = 0;     // the left and the upper edge, in points
static bool g_press = false, g_elanSum = false;

static bool ask(const Ps2& p, uint8_t what, uint8_t* answer) {
    if (!p.say(what)) return false;
    for (int i = 0; i < 3; i++) { int b = p.hear(200); if (b < 0) return false; answer[i] = static_cast<uint8_t>(b); }
    return true;
}
// Synaptics: a byte in four pieces of two bits, as "resolutions" of a mouse.
static bool pieces(const Ps2& p, uint8_t v) {
    for (int s = 6; s >= 0; s -= 2) if (!p.say(0xE8) || !p.say(v >> s & 3)) return false;
    return true;
}
static bool startSynaptics(const Ps2& p) {
    uint8_t a[3];
    if (!pieces(p, 0) || !ask(p, 0xE9, a) || a[1] != 0x47) return false;
    const int version = (a[2] & 15) * 100 + a[0];
    if (version < 400) return false;    // older ones do not count fingers
    if (!pieces(p, 2) || !ask(p, 0xE9, a)) return false;
    const uint32_t can = static_cast<uint32_t>(a[0]) << 16 | static_cast<uint32_t>(a[1]) << 8 | a[2];
    if (!(can & 0x800000)) return false;
    g_perX = 85; g_perY = 94;           // of the usual pads
    if (pieces(p, 8) && ask(p, 0xE9, a) && a[0] && a[2] && (a[1] & 0x80)) { g_perX = a[0]; g_perY = a[2]; }
    g_press = false;
    if (((can >> 20) & 7) >= 4 && pieces(p, 0x0C) && ask(p, 0xE9, a)) g_press = (a[0] & 0x10) || (a[1] & 1); // the pad itself can be pressed
    if (!pieces(p, 0xC1) || !p.say(0xF3) || !p.say(20) || !p.say(0xF4)) return false; // places, 80 a second, with the number of fingers
    g_lowX = 1472; g_highY = 4448;
    g_wide = (5472 - 1472) * 100 / g_perX; g_high = (4448 - 1408) * 100 / g_perY;
    g_kind = P_SYNAPTICS;
    g_touchName = "Synaptics at the PS/2 port";
    return true;
}
// Elan: commands are bytes behind F8.
static bool elan(const Ps2& p, uint8_t what) { return p.say(0xF8) && p.say(what); }
static bool elanSet(const Ps2& p, bool four, uint8_t reg, uint8_t value) {
    if (four) { if (!elan(p, 0x00) || !elan(p, reg) || !elan(p, 0x00) || !elan(p, value)) return false; }
    else if (!elan(p, 0x00) || !elan(p, reg) || !elan(p, value)) return false;
    return p.say(0xE6);
}
static bool startElan(const Ps2& p) {
    uint8_t a[3], v[3];
    p.say(0xF5);
    for (int i = 0; i < 3; i++) if (!p.say(0xE6)) return false;
    if (!ask(p, 0xE9, a) || a[0] != 0x3C || a[1] != 0x03 || (a[2] != 0xC8 && a[2] != 0x00)) return false;
    if (!elan(p, 0x01) || !ask(p, 0xE9, v)) return false;                 // which firmware
    const int family = v[0] & 15;
    const bool four = family >= 6 && family <= 15, three = family == 5;
    if (!four && !three) return false;
    if (!elan(p, 0x00) || !ask(p, 0xE9, a)) return false;                 // how large
    const int x = (a[0] & 15) << 8 | a[1], y = (a[0] & 0xF0) << 4 | a[2];
    if (x < 200 || y < 100) return false;
    g_perX = g_perY = x / 100 ? x / 100 : 1;                              // taken as 10 cm wide
    if (four && elan(p, 0x04) && ask(p, 0xE9, a)) {                       // points for an inch, in tens from 790
        const int rx = ((a[1] & 15) * 10 + 790) * 10 / 254, ry = ((a[1] >> 4) * 10 + 790) * 10 / 254;
        if (rx > 0 && ry > 0) { g_perX = rx; g_perY = ry; }
    }
    g_elanSum = (v[1] & 0x40) != 0;
    if (!(four ? elanSet(p, true, 0x07, 0x01) : elanSet(p, false, 0x10, 0x0B)) || !p.say(0xF4)) return false;
    g_lowX = 0; g_highY = y;
    g_wide = x * 100 / g_perX; g_high = y * 100 / g_perY;
    g_press = four;                     // since then the pads themselves are buttons
    g_kind = four ? P_ELAN4 : P_ELAN3;
    g_touchName = "Elan at the PS/2 port";
    return true;
}
bool touchPs2Start(const Ps2& p) {
    g_kind = P_NONE;
    g_parts = 0;
    g_touchName = nullptr;
    if (!g_touchOff && (startSynaptics(p) || startElan(p))) {
        Serial::writeString("[touch] "); Serial::writeString(g_touchName); Serial::writeString("\n");
        return true;
    }
    return false;
}

static Finger place(int id, int x, int y) { return {id, (x - g_lowX) * 100 / g_perX, (g_highY - y) * 100 / g_perY}; }
static void tell(Fingers& f) {
    f.w = g_wide; f.h = g_high;
    f.corner = g_press;
    touchMoved(f);
}
static void synaptics(const uint8_t* b) {
    static bool on = false;
    const int w = (b[0] & 0x30) >> 2 | (b[0] & 4) >> 1 | (b[3] & 4) >> 2;
    if (w == 3) { // the stick between the keys speaks through the pad
        deskMouse(b[4] - (b[1] & 0x10 ? 256 : 0), (b[1] & 0x20 ? 256 : 0) - b[5], b[1] & 7, 0);
        return;
    }
    if (w == 2) return;                 // about the second finger; not needed
    const int x = (b[3] & 0x10) << 8 | (b[1] & 15) << 8 | b[4], y = (b[3] & 0x20) << 7 | (b[1] & 0xF0) << 4 | b[5], z = b[2];
    on = z > (on ? 24 : 30) && x > 1;
    Fingers f = {};
    f.left = g_press ? (b[0] ^ b[3]) & 1 || b[0] & 1 : b[0] & 1;
    f.right = !g_press && b[0] & 2;
    f.count = !on ? 0 : w == 0 ? 2 : w == 1 ? 3 : 1;
    if (f.count == 1 && w >= 12) f.count = 0;                             // a hand
    for (int i = 0; i < f.count; i++) { f.at[i] = place(i, x, y); f.at[i].x += i * 2000; } // it tells one place for all
    tell(f);
}
static bool elanStick(const uint8_t* b) { // the stick between the keys, in the words of the pad
    if ((b[3] & 0x0F) != 0x06 || (b[0] & 0xC8) || (b[1] & 0x7F) || (b[2] & 0x7F)) return false;
    deskMouse(b[4] - (b[0] & 0x20 ? 256 : 0), (b[0] & 0x10 ? 256 : 0) - b[5], b[0] & 7, 0);
    return true;
}
static void elan3(const uint8_t* b) {
    static Finger first;
    static bool half = false;
    if (b[0] == 0xC4 && b[1] == 0xFF && b[2] == 0xFF && b[3] == 0x02) return; // it is not sure yet
    const int n = b[0] >> 6, x = (b[1] & 15) << 8 | b[2], y = (b[4] & 15) << 8 | b[5];
    Fingers f = {};
    f.count = n;
    f.left = b[0] & 1; f.right = b[0] & 2;
    if (n == 2) {
        if ((b[3] & 0xCF) == 0x02) { first = place(0, x, y); half = true; return; }
        if (!half) return;
        half = false;
        f.at[0] = first;
        f.at[1] = place(1, x, y);
    } else { half = false; for (int i = 0; i < n; i++) { f.at[i] = place(i, x, y); f.at[i].x += i * 2000; } }
    tell(f);
}
static void elan4(const uint8_t* b) {
    static int px[5], py[5];
    static uint8_t on = 0, known = 0;   // fingers on the pad; those whose place was told
    const int kind = b[3] & 0x1F;
    if (kind == 0x10) { on = b[4] & 0x80 ? 0 : b[1] & 31; known &= on; }
    else if (kind == 0x11) {
        const int id = (b[3] >> 5) - 1;
        if (id < 0 || id > 4) return;
        px[id] = (b[1] & 15) << 8 | b[2]; py[id] = (b[4] & 15) << 8 | b[5];
        known |= static_cast<uint8_t>(1 << id);
        on |= static_cast<uint8_t>(1 << id);
    } else if (kind == 0x12) {
        const int k = b[0] & 0x10 ? 5 : 1;
        for (int i = 0; i < 2; i++) {
            const int id = (b[i * 3] >> 5) - 1;
            if (id < 0 || id > 4) continue;
            px[id] += static_cast<int8_t>(b[i * 3 + 1]) * k; py[id] += static_cast<int8_t>(b[i * 3 + 2]) * k;
        }
    } else return;
    if (on & ~known) return;            // their places are still to come
    Fingers f = {};
    f.left = b[0] & 1; f.right = b[0] & 2;
    for (int i = 0; i < 5; i++) if (on >> i & 1) f.at[f.count++] = place(i, px[i], py[i]);
    tell(f);
}
bool touchPs2Byte(uint8_t b) {
    if (timerMillis() - g_partMs > 100) g_parts = 0;                      // out of step: start again
    g_partMs = timerMillis();
    const int i = g_parts;
    const bool right = g_kind == P_SYNAPTICS ? (i == 0 ? (b & 0xC8) == 0x80 : i == 3 ? (b & 0xC8) == 0xC0 : true)
        : i == 0 ? g_elanSum || (b & 0x0C) == 0x04 || !(b & 0xC8) : i == 3 && g_kind == P_ELAN4 ? g_elanSum || (b & 0x1C) == 0x10 || (b & 0xCF) == 0x06 : true;
    if (!right) { g_parts = 0; return true; }
    g_part[g_parts++] = b;
    if (g_parts < 6) return false;
    g_parts = 0;
    if (g_kind == P_SYNAPTICS) synaptics(g_part); else if (elanStick(g_part)) return false; else if (g_kind == P_ELAN3) elan3(g_part); else elan4(g_part);
    return false;
}
