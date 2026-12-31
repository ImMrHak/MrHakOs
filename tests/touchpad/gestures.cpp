// Fingers on a pad, and what the desktop is told: touch.cpp without a kernel. See gestures.sh.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include "touch.hpp"
#include "interrupts.hpp"
#include "desktop.hpp"
static uint32_t g_now = 1000;
static std::string g_said;              // P: pressed, R: released, m: moved while held, .: moved, r p: right button
static int g_buttons = 0;
uint32_t timerMillis() { return g_now; }
uint32_t keyTyped() { return 0; }
void deskMouse(int dx, int dy, int b, int) {
    if ((b ^ g_buttons) & 1) g_said += b & 1 ? 'P' : 'R';
    if ((b ^ g_buttons) & 2) g_said += b & 2 ? 'p' : 'r';
    if (dx || dy) { const char c = b & 1 ? 'm' : '.'; if (g_said.empty() || g_said.back() != c) g_said += c; }
    g_buttons = b;
}
bool deskKey(int) { return true; }
void deskScroll(int) {}
void pushKey(char) {}
bool interruptRequested() { return false; }
void cpuRelax() {}
#include "serial.hpp"
void Serial::writeString(const char*) {}

static int g_id = 0;
static double g_x = 5000, g_y = 3000;
static void frame(int n, bool left = false) {
    Fingers f = {};
    f.count = n; f.w = 10500; f.h = 6600; f.corner = true; f.left = left;
    for (int i = 0; i < n; i++) f.at[i] = {g_id + i, static_cast<int>(g_x) + i * 2000, static_cast<int>(g_y)};
    touchMoved(f);
}
static void wait(int ms) { for (int i = 0; i < ms; i++) { g_now++; touchTick(); } }
static void down(int n = 1) { g_id += 10; frame(n); }
static void hold(int ms, int n = 1) { for (int i = 0; i < ms; i += 8) { wait(8); frame(n); } }
static void slide(int dx, int dy, int ms, int n = 1) { const int k = ms / 8; for (int i = 0; i < k; i++) { g_x += double(dx) / k; g_y += double(dy) / k; wait(8); frame(n); } }
static void up() { wait(8); frame(0); }
static void tap(int ms = 60) { down(); hold(ms); up(); }

static int g_bad = 0;
static void is(const char* name, const char* want) {
    wait(1500);
    const bool ok = g_said == want && !g_buttons;
    printf("%s %-58s %s", ok ? "ok    " : "FAILED", name, g_said.c_str());
    if (!ok) { g_bad++; printf("   wanted %s%s", want, g_buttons ? ", and the button is still held" : ""); }
    puts("");
    if (g_buttons) { deskMouse(0, 0, 0, 0); }
    g_said.clear(); g_x = 5000; g_y = 3000;
    wait(2000);
}
int main() {
    tap(); is("a tap is a click", "PR");
    tap(); wait(90); tap(); is("two taps are a double click", "PRPR");
    tap(); wait(90); tap(240); is("a double click with a slow second tap", "PRPR");
    tap(); wait(90); down(); slide(1500, 0, 300); up(); is("tap, then hold and move: drags, and lets go", "PRPmR");
    tap(); wait(90); down(); hold(500); slide(1500, 0, 300); up(); is("tap, hold still, then move", "PRPmR");
    tap(); wait(90); down(); hold(3000); slide(1500, 0, 300); up(); is("tap, hold still for long, then move", "PRPmR");
    // The mistakes of 14.3
    tap(); wait(90); tap(); wait(120); down(); slide(1500, 0, 300); up(); is("moving right after a double click does not drag", "PRPR.");
    tap(); wait(90); down(); slide(1500, 0, 300); up(); wait(120); down(); slide(-1500, 0, 300); up(); is("moving right after a drag does not go on with it", "PRPmR.");
    tap(); wait(90); tap(260); wait(120); down(); slide(1500, 0, 300); up(); is("the same after a slow double click", "PRPR.");
    tap(); wait(90); tap(); wait(90); tap(); is("three taps are three clicks", "PRPRPR");
    // At the edge one has to put the finger down anew
    tap(); wait(90); down(); slide(5300, 0, 400); up(); wait(120); g_x = 3000; down(); slide(3000, 0, 300); up(); is("a drag goes on after the edge of the pad", "PRPmR");
    tap(); wait(90); down(); slide(5300, 0, 400); up(); is("but it ends when no finger comes back", "PRPmR");
    // The pad does not say that the finger left
    tap(); wait(90); down(); slide(1500, 0, 300); wait(400); g_x = 1000; g_y = 1000; frame(1); slide(800, 0, 200); up(); is("a lost lift ends the drag at the next touch", "PRPmR.");
    down(2); hold(60, 2); up(); is("two fingers: right click", "pr");
    down(); slide(2000, 500, 300); up(); is("a finger only moves", ".");
    down(); hold(100); frame(1, true); hold(100); frame(1, false); up(); is("pressing the pad itself is a click", "PR");
    down(); frame(1, true); for (int i = 0; i < 40; i++) { g_x += 40; wait(8); frame(1, true); } frame(1, false); up(); is("pressing and moving drags", "PmR");
    puts(g_bad ? "some failed" : "all right");
    return g_bad != 0;
}
