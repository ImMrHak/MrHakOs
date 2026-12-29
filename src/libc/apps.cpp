#include <chime.hpp>
#include <clock.hpp>
#include <console.hpp>
#include <cpu.hpp>
#include <desktop.hpp>
#include <dns.hpp>
#include <filesystem.hpp>
#include <interrupts.hpp>
#include <kernel.hpp>
#include <linux.hpp>
#include <nettools.hpp>
#include <shell.hpp>
#include <sound.hpp>
#include <spoof.hpp>
#include <string.hpp>
#include <text.hpp>
#include <top.hpp>
#include <tormode.hpp>
#include <ui.hpp>
#include <users.hpp>

// The windows "Settings" and "Task manager". Their content is not kept anywhere: one
// function goes through all of it, to draw it, to find what is under the pointer, or
// to do what a pressed control stands for. So these three can never disagree.

namespace ui {
int g_pointerSpeed = 2;                 // 0..4
bool g_swapButtons = false, g_holdMenu = true;

enum Mode { DRAW, FIND, PRESS };
static struct {
    Mode mode;
    Rect c;                             // where things may be
    int x, w, y;                        // the next row
    int id, want, hot;                  // the last control; the one under the pointer, or pressed; the lit one
    int mx, my;
    bool lit;                           // the control just made is under the pointer
} q;
static bool control(const Rect& r) {
    q.id++;
    q.lit = q.mode == DRAW && q.hot == q.id;
    if (q.mode == FIND && inside(r, q.mx, q.my) && inside(q.c, q.mx, q.my)) q.want = q.id;
    return q.mode == PRESS && q.want == q.id;
}
static bool draws() { return q.mode == DRAW; }
static const uint32_t CARD = 0x181E28, HOT = 0x202836, KNOB = 0x39445A;

// ---- Rows ----
static int g_setScroll = 0;
static void heading(const char* t) { if (q.y > q.c.y + F * 2 - g_setScroll) q.y += F; if (draws()) say(q.x, q.y + F * 3 / 2, t, C_WHITE, 1 << 20, LARGE); q.y += F * 5 / 2; }
static void remark(const char* text) { // over several lines
    char t[320];
    copyText(t, sizeof(t), text);
    for (char* s = t; *s;) {
        char *end = s + strlen(s), *cut = end;
        if (width(s) > q.w) for (char* p = s; *p; p++) if (*p == ' ') { *p = '\0'; bool fits = width(s) <= q.w; *p = ' '; if (!fits) break; cut = p; }
        bool more = cut != end;
        *cut = '\0';
        if (draws()) say(q.x, q.y + F, s, SOFT);
        q.y += F * 3 / 2;
        s = more ? cut + 1 : cut;
    }
    q.y += F / 2;
}
static Rect card(const char* label, const char* sub, bool lit = false) {
    Rect r = {q.x, q.y, q.w, sub ? F * 16 / 5 : F * 5 / 2};
    q.y += r.h + F / 3;
    if (draws()) {
        box(r, 8 * U, lit ? HOT : CARD);
        say(r.x + F, sub ? r.y + F * 7 / 5 : baseIn(r.y, r.h), label, TEXT);
        if (sub) sayIn(r.x + F, r.y + F * 13 / 5, sub, SOFT, r.w - F * 8);
    }
    return r;
}
static bool toggle(const char* label, const char* sub, bool on) {
    Rect r = {q.x, q.y, q.w, sub ? F * 16 / 5 : F * 5 / 2};
    bool hit = control(r);
    card(label, sub, q.lit);
    if (draws()) {
        int w = F * 5 / 2, h = F * 7 / 5, x = r.x + r.w - F - w, y = r.y + (r.h - h) / 2, k = h - 4 * U;
        box(x, y, w, h, h / 2, on ? 0x3A7BC8 : KNOB);
        box(on ? x + w - k - 2 * U : x + 2 * U, y + 2 * U, k, k, k / 2, C_WHITE);
    }
    return hit;
}
static bool press(const Rect& b, const char* text, bool can = true, bool red = false) {
    bool hit = control(b);
    if (draws()) { box(b, 6 * U, !can ? 0x232A36 : red ? q.lit ? 0xD6515D : 0xB8434D : q.lit ? 0x4C8FDB : 0x3A7BC8); center(text, b.x + b.w / 2, baseIn(b.y, b.h), can ? C_WHITE : SOFT); }
    return hit && can;
}
static bool button(const char* label, const char* sub, const char* text, bool can = true) {
    Rect r = card(label, sub);
    int w = width(text) + F * 2, h = F * 9 / 5;
    return press({r.x + r.w - F * 2 / 3 - w, r.y + (r.h - h) / 2, w, h}, text, can);
}
static void fact(const char* label, const char* value) {
    Rect r = card(label, nullptr);
    if (draws()) { int room = r.w - F * 11, w = width(value); if (w > room) w = room; sayIn(r.x + r.w - F - w, baseIn(r.y, r.h), value, SOFT, room); }
}
static int slider(const char* label, int value, const char* text) { // 0..100; -1: untouched
    Rect r = card(label, nullptr), t = {r.x + F * 9, r.y, r.w - F * 14, r.h};
    bool hit = control(t);
    if (draws()) {
        int cy = r.y + r.h / 2, thick = F * 2 / 5, knob = q.lit ? F * 13 / 10 : F * 11 / 10, at = t.w * value / 100;
        box(t.x, cy - thick / 2, t.w, thick, thick / 2, KNOB);
        if (at > thick) box(t.x, cy - thick / 2, at, thick, thick / 2, C_BLUE);
        box(t.x + at - knob / 2, cy - knob / 2, knob, knob, knob / 2, C_WHITE);
        say(r.x + r.w - F - width(text), baseIn(r.y, r.h), text, SOFT);
    }
    if (!hit) return -1;
    int v = ((q.mx - t.x) * 100 + t.w / 2) / t.w;
    return v < 0 ? 0 : v > 100 ? 100 : v;
}
static int choice(const char* label, const char* const* names, int n, int now) { // -1: untouched
    Rect r = card(label, nullptr);
    int all = 0, hit = -1, h = F * 9 / 5;
    for (int i = 0; i < n; i++) all += width(names[i]) + F * 3 / 2;
    int x = r.x + r.w - F * 2 / 3 - all;
    if (draws()) box(x, r.y + (r.h - h) / 2, all, h, 6 * U, 0x0F131A);
    for (int i = 0; i < n; i++) {
        Rect b = {x, r.y + (r.h - h) / 2, width(names[i]) + F * 3 / 2, h};
        if (control(b)) hit = i;
        if (draws()) { if (i == now || q.lit) box(b, 6 * U, i == now ? 0x3A7BC8 : HOT); center(names[i], b.x + b.w / 2, baseIn(b.y, b.h), i == now ? C_WHITE : TEXT); }
        x += b.w;
    }
    return hit;
}
static int stepper(const char* label, const char* text) { // -1, 0, 1
    Rect r = card(label, nullptr);
    int h = F * 9 / 5, x = r.x + r.w - F * 2 / 3 - h, by = 0;
    if (press({x, r.y + (r.h - h) / 2, h, h}, "+")) by = 1;
    if (draws()) center(text, x - F * 7 / 2, baseIn(r.y, r.h), TEXT);
    if (press({x - F * 7 - h, r.y + (r.h - h) / 2, h, h}, "-")) by = -1;
    return by;
}
static struct Field { char text[64]; int len; } g_field[2];
static int g_fieldOn = -1;
static void forgetWords() { memset(g_field, 0, sizeof(g_field)); g_fieldOn = -1; }
static void field(const char* label, int i) {
    Rect r = card(label, nullptr), f = {r.x + F * 11, r.y + F / 3, r.w - F * 12, r.h - F * 2 / 3};
    if (control(f)) g_fieldOn = i;
    if (!draws()) return;
    box(f, 6 * U, g_fieldOn == i ? C_BLUE : q.lit ? 0x4A566A : 0x323C4C);
    box(f.x + U, f.y + U, f.w - 2 * U, f.h - 2 * U, 5 * U, 0x0F131A);
    int x = f.x + F * 2 / 3, gap = F * 6 / 10, dot = F * 4 / 10, most = (f.w - F * 2) / gap;
    for (int k = 0; k < g_field[i].len && k < most; k++, x += gap) box(x, f.y + (f.h - dot) / 2, dot, dot, dot / 2, C_WHITE);
    if (g_fieldOn == i) V->fill(x + U, f.y + f.h / 4, U, f.h / 2, C_BLUE);
}

// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------
enum Page { S_LOOK, S_SOUND, S_NETWORK, S_PRIVACY, S_MOUSE, S_TIME, S_USER, S_PROGRAMS, S_ABOUT, PAGES };
static const struct { const char* name; Icon icon; } PAGE[PAGES] = {{"Appearance", I_IMAGE}, {"Sound", I_SOUND}, {"Network", I_WEB}, {"Privacy", I_FILE}, {"Mouse", I_DESK}, {"Date and time", I_TEXT}, {"Your account", I_USER}, {"Programs", I_DOWN}, {"About", I_DRIVE}};
static int g_pageAt = S_LOOK, g_setHeight = 0, g_dragging = 0;

static void noText(const char*) {}
static void torTask(void*) { g_torQuiet = true; torModeBuild(noText); }
static void look() {
    heading("Background");
    int n = themeCount(), w = (q.w - (n - 1) * F / 2) / n, h = w * 5 / 8;
    for (int i = 0; i < n; i++) {
        Rect r = {q.x + i * (w + F / 2), q.y, w, h};
        if (control(r)) themeSet(i);
        if (!draws()) continue;
        if (i == themeNow() || q.lit) box(r.x - 3 * U, r.y - 3 * U, r.w + 6 * U, r.h + 6 * U, 9 * U, i == themeNow() ? C_BLUE : 0x4A566A);
        themeSample(i, r);
        center(themeName(i), r.x + r.w / 2, r.y + r.h + F * 3 / 2, i == themeNow() ? C_WHITE : SOFT);
    }
    q.y += h + F * 5 / 2;
    remark("Any picture can be the background as well: right-click it in a folder and choose \"Use as background\".");
    heading("Movement");
    if (toggle("Animations", "Windows and menus grow, slide and fade", g_animate)) g_animate = !g_animate;
    heading("Terminal");
    static const char* const STEP[] = {"Smaller", "Usual", "Larger"};
    int k = choice("Size of the letters", STEP, 3, -1);
    if (k >= 0) letters(k - 1);
}
static void sounds() {
    heading("Sound");
    if (!soundHere()) { remark("No sound chip was found that this system can drive."); return; }
    char t[8];
    formatText(t, sizeof(t), "%d%%", g_volume);
    int v = slider("Loudness", g_volume, t);
    if (v >= 0) soundVolume(v, false);
    if (toggle("Silence everything", nullptr, g_mute)) soundVolume(g_volume, !g_mute);
    if (toggle("System sounds", "For messages, locking, the trash and the loudness", g_cues)) { g_cues = !g_cues; cuePlay(CUE_NOTE); }
    fact("Sound chip", soundName());
}
static void network() {
    heading("Network");
    const NetworkInfo& i = g_net->getInfo();
    char t[64];
    fact("State", !i.rtl8139Present ? "No network" : !i.ipAddress ? "Not connected" : i.wifi ? "Connected by Wi-Fi" : i.usb ? "Connected through a phone" : "Connected by cable");
    if (i.ipAddress) fact("Address", ipText(i.ipAddress));
    g_net->formatMac(t, sizeof(t));
    if (i.rtl8139Present) fact("Card address (made up)", t);
    if (button("Wi-Fi", "Choose a network and type its password", "Show networks")) showAir();
    if (toggle("Encrypted name lookups", "Nobody on the way sees which sites you ask for", dnsEncrypted())) dnsSetEncrypted(!dnsEncrypted());
}
static void privacy() {
    heading("Privacy");
    if (toggle("Send everything through Tor", "Hides your address. While it is on there is no other way out", torModeOn())) {
        bool on = !torModeOn();
        torModeSet(on);
        if (on) taskStart(torTask, nullptr, "tor", 384u << 10);
    }
    static const char* const KEEP[] = {"New at every start", "Always this one"};
    int k = choice("Identity of this computer", KEEP, 2, getSpoofMode() == SPOOF_MODE_PERMANENT);
    if (k == 0) spoofSetTemporary();
    if (k == 1 && !spoofSetPermanent()) deskSay("The identity could not be written to the disk");
    const SystemSpoofProfile& p = getSpoofProfile();
    char t[96];
    formatText(t, sizeof(t), "%s %s", p.manufacturer, p.product);
    fact("It looks like", t);
    fact("Processor shown", p.cpuBrand);
    fact("Serial number shown", p.serial);
    q.y += F / 2;
    remark("Files, passwords and the history live in memory only. Switching off or restarting overwrites the memory first.");
}
static void mouse() {
    heading("Mouse and touchpad");
    static const char* const SPEED[] = {"Slowest", "Slow", "Normal", "Fast", "Fastest"};
    int k = choice("Speed of the pointer", SPEED, 5, g_pointerSpeed);
    if (k >= 0) g_pointerSpeed = k;
    if (toggle("Swap left and right", "For the left hand", g_swapButtons)) g_swapButtons = !g_swapButtons;
    if (toggle("Hold to open the menu", "Press and keep still: the same as a right click", g_holdMenu)) g_holdMenu = !g_holdMenu;
    q.y += F / 2;
    remark("More ways to the right-click menu: Ctrl with a click on an empty place, the Menu key, or Shift with F10.");
}
static void timePage() {
    heading("Date and time");
    char t[48];
    int64_t now = clockLocal(clockUnixTime());
    DateTime d = splitTime(now);
    formatText(t, sizeof(t), "%.3s %d %.3s %d, %02d:%02d", WEEKDAYS[d.weekday], d.day, MONTHS[d.month - 1], static_cast<int>(d.year), d.hour, d.minute);
    fact("Now", now ? t : "The clock is not set");
    int z = g_clockZone < 0 ? -g_clockZone : g_clockZone;
    formatText(t, sizeof(t), "UTC%c%d:%02d", g_clockZone < 0 ? '-' : '+', z / 60, z % 60);
    int by = stepper("Time zone", t);
    if (by && g_clockZone + by * 30 >= -720 && g_clockZone + by * 30 <= 840) g_clockZone += by * 30;
    static const char* const FROM[] = {"none", "the clock of this computer", "the Tor network", "the internet", "set by hand"};
    fact("Taken from", FROM[clockSource()]);
}
static void newWord() {
    const char* why = g_field[1].len ? userNewPassword(g_field[0].text, g_field[1].text) : "Type the new password first";
    if (!why) forgetWords();
    deskSay(why ? why : "The password was changed");
}
static void account() {
    heading("Your account");
    fact("Name", userShown());
    fact("Home folder", HOME_DIR);
    heading("Password");
    bool has = userHasPassword(DEFAULT_USER);
    if (has) field("Current password", 0);
    field("New password", 1);
    if (button(has ? "Change the password" : "Protect this session with a password", nullptr, has ? "Change" : "Set", g_field[1].len > 0)) newWord();
    if (has && button("Lock the screen now", nullptr, "Lock")) lockNow();
}
static void programs() {
    heading("Programs");
    if (sizeof(void*) == 4) { remark("Programs for Linux need the 64-bit system."); return; }
    remark("These are the real programs, from the package servers of Alpine Linux. They are checked, then kept in memory: after switching off they have to be fetched again.");
    static const struct { const char *name, *about, *pack, *file; } ALL[] = {
        {"C", "The GNU compiler, gcc", "gcc", "/usr/bin/gcc"}, {"C++", "The GNU compiler, g++", "g++", "/usr/bin/g++"}, {"Python 3", "The language and its library", "python3", "/usr/bin/python3"},
        {"Rust", "The compiler rustc, with Cargo", "rust cargo", "/usr/bin/rustc"}, {"Go", "The compiler and its tools", "go", "/usr/bin/go"}, {"JavaScript", "Node.js", "nodejs", "/usr/bin/node"}, {"Bash", "The usual shell of Linux", "bash", "/bin/bash"},
        {"Linux commands", "GNU coreutils, findutils, grep, sed, gawk, tar", "coreutils findutils grep sed gawk tar", "/bin/coreutils"}, {"Make", "Builds projects", "make", "/usr/bin/make"}, {"Git", "Keeps the history of projects", "git", "/usr/bin/git"}, {"Vim", "Text editor", "vim", "/usr/bin/vim"}};
    for (auto& p : ALL) {
        bool here = g_fs.find(p.file) != nullptr;
        if (button(p.name, p.about, here ? "Installed" : "Install", !here)) { char t[120]; formatText(t, sizeof(t), "sudo pkg install %s\n", p.pack); runInTerminal(t); }
    }
    q.y += F / 2;
    remark("Thousands more: pkg search WORD, then sudo pkg install NAME.");
}
static void aboutPage() {
    heading("MrHakOS " MRHAKOS_VERSION);
    char t[96], a[16], b[16];
    fact("System", sizeof(void*) == 8 ? "64-bit" : "32-bit");
    fact("Processor", cpuName());
    HeapStats h = heapStats();
    humanSize(a, sizeof(a), h.used); humanSize(b, sizeof(b), static_cast<uint64_t>(g_ramKiB) << 10);
    formatText(t, sizeof(t), "%s, %s in use", b, a);
    fact("Memory", t);
    formatText(t, sizeof(t), "%d x %d", W, H);
    fact("Screen", t);
    uint32_t m = timerMillis() / 60000;
    formatText(t, sizeof(t), "%u h %u min", m / 60, m % 60);
    fact("Running for", t);
    q.y += F / 2;
    remark("Settings last until the computer is switched off, like all files.");
}
static void settings(const Rect& c) {
    int side = c.w > F * 34 ? F * 12 : F * 3;
    q.c = c;
    if (draws()) { V->fill(c.x, c.y, side, c.h - 10 * U, 0x151A23); V->fill(c.x + side, c.y, U, c.h - 10 * U, LINE); }
    for (int i = 0; i < PAGES; i++) {
        Rect r = {c.x + F / 3, c.y + F / 2 + i * F * 12 / 5, side - F * 2 / 3, F * 11 / 5};
        if (control(r)) { g_pageAt = i; g_setScroll = 0; forgetWords(); }
        if (!draws()) continue;
        if (i == g_pageAt || q.lit) box(r, 6 * U, i == g_pageAt ? PICK : 0x232B38);
        icon(PAGE[i].icon, r.x + F / 2, r.y + (r.h - F * 5 / 4) / 2, F * 5 / 4);
        if (side > F * 5) say(r.x + F * 5 / 2, baseIn(r.y, r.h), PAGE[i].name, i == g_pageAt ? C_WHITE : TEXT, r.x + r.w);
    }
    Rect p = {c.x + side + U, c.y, c.w - side - U, c.h - 8 * U}, was = V->clipped();
    q.c = p;
    q.x = p.x + F * 3 / 2; q.w = p.w - F * 3; q.y = p.y + F - g_setScroll;
    if (q.w > F * 46) q.w = F * 46;
    int top = q.y;
    if (draws()) { // nothing may stand out above or below
        int y0 = was.y > p.y ? was.y : p.y, y1 = was.y + was.h < p.y + p.h ? was.y + was.h : p.y + p.h;
        if (y1 <= y0) return;
        V->setClip({was.x, y0, was.w, y1 - y0});
    }
    static void (*const SHOW[PAGES])() = {look, sounds, network, privacy, mouse, timePage, account, programs, aboutPage};
    SHOW[g_pageAt]();
    g_setHeight = q.y - top + F;
    int most = g_setHeight - p.h;
    if (draws()) {
        V->setClip(was);
        if (most > 0) { int size = p.h * p.h / g_setHeight; box(p.x + p.w - 8 * U, p.y + (p.h - size) * g_setScroll / most, 5 * U, size, 2 * U, 0x4A566A); }
    }
    if (g_setScroll > (most > 0 ? most : 0)) g_setScroll = most > 0 ? most : 0;
}

// ---------------------------------------------------------------------------
// Task manager
// ---------------------------------------------------------------------------
static int g_order = 0, g_chosen = 0, g_first = 0, g_rows = 0, g_shownRows = 1;
static Task* chosenTask() { for (Task* t = taskFirst(); t; t = t->next) if (t->id == g_chosen && t->state != TASK_DONE) return t; return nullptr; }
static void curve(const Rect& r, uint32_t rgb, uint32_t top, uint32_t (*value)(int)) {
    if (!top) top = 1;
    int before = -1;
    for (int x = 0; x < r.w; x += U) {
        int back = (r.w - 1 - x) / (3 * U), part = (r.w - 1 - x) % (3 * U);
        uint32_t a = back < g_load.count && back < History::KEEP ? value(back) : 0, b = back + 1 < g_load.count && back + 1 < History::KEEP ? value(back + 1) : 0;
        if (a > top) a = top;
        if (b > top) b = top;
        int h = static_cast<int>((static_cast<uint64_t>(a) * static_cast<uint32_t>(3 * U - part) + static_cast<uint64_t>(b) * static_cast<uint32_t>(part)) * static_cast<uint32_t>(r.h - 2 * U) / (3u * static_cast<uint32_t>(U)) / top);
        int y = r.y + r.h - h - 2 * U;
        V->fill(r.x + x, y, U, r.y + r.h - y, mix(0x0F131A, rgb, 70));
        int from = before < 0 || before > y ? y : before, to = before > y ? before : y;
        V->fill(r.x + x, from, U, to - from + 2 * U, rgb);
        before = y;
    }
}
static void gauge(const Rect& r, const char* name, const char* now, const char* more, uint32_t rgb, uint32_t top, uint32_t (*value)(int)) {
    box(r, 8 * U, CARD);
    say(r.x + F * 2 / 3, r.y + F * 3 / 2, name, SOFT);
    say(r.x + r.w - F * 2 / 3 - width(now), r.y + F * 3 / 2, now, C_WHITE);
    Rect g = {r.x + F * 2 / 3, r.y + F * 2, r.w - F * 4 / 3, r.h - F * 4};
    V->fill(g.x, g.y, g.w, g.h, 0x0F131A);
    for (int i = 1; i < 4; i++) V->fill(g.x, g.y + g.h * i / 4, g.w, U, 0x1C2330);
    curve(g, rgb, top, value);
    sayIn(r.x + F * 2 / 3, r.y + r.h - F * 2 / 3, more, SOFT, r.w - F * 4 / 3);
}
static void askEnd() {
    Task* t = chosenTask();
    if (!t) return;
    const char* why = linuxTask(t, nullptr, nullptr) && t->linux ? nullptr : shellEndTask(t->id, false);
    if (why) { deskSay(startsWith(why, "That is") ? "It belongs to the system." : why); return; }
    Dialog d;
    memset(&d, 0, sizeof(d));
    formatText(d.title, sizeof(d.title), "End \"%.40s\"?", taskLabel(t));
    copyText(d.text[0][0], 96, t->linux ? "What it has not saved is lost." : "Its tab closes. What was not saved is lost.");
    d.lines = 1;
    d.yes = "End task";
    d.act = ACT_END;
    d.icon = I_TASKS;
    openDialog(d);
}
void endChosen() {
    Task* t = chosenTask();
    const char* why = !t ? "It has already ended." : t->linux ? linuxEnd(t) : shellEndTask(t->id, true);
    if (why) deskSay(why);
}
static void tasks(const Rect& c) {
    q.c = c;
    int now = g_load.at(0), pad = F * 2 / 3, gh = c.h / 3 > F * 11 ? F * 11 : c.h / 3, gw = (c.w - 4 * pad) / 3;
    char t[64], a[16], b[16], n[24];
    if (draws() && g_load.count) {
        formatText(n, sizeof(n), "%d%%", (g_load.cpu[now] + 5) / 10);
        uint32_t mhz = cpuSpeedMhz();
        formatText(t, sizeof(t), "%u.%02u GHz", mhz / 1000, mhz % 1000 / 10);
        gauge({c.x + pad, c.y + pad, gw, gh}, "Processor", n, t, C_BLUE, 1000, [](int k) { return static_cast<uint32_t>(g_load.cpu[g_load.at(k)]); });
        HeapStats m = heapStats();
        formatText(n, sizeof(n), "%d%%", (g_load.memory[now] + 5) / 10);
        humanSize(a, sizeof(a), m.used); humanSize(b, sizeof(b), m.total);
        formatText(t, sizeof(t), "%s of %s", a, b);
        gauge({c.x + 2 * pad + gw, c.y + pad, gw, gh}, "Memory", n, t, C_VIOLET, 1000, [](int k) { return static_cast<uint32_t>(g_load.memory[g_load.at(k)]); });
        uint32_t most = 2048;
        for (int i = 0; i < g_load.count && i < 200; i++) { uint32_t v = g_load.received[g_load.at(i)] + g_load.sent[g_load.at(i)]; if (v > most) most = v; }
        humanSize(a, sizeof(a), g_load.received[now] + g_load.sent[now]);
        formatText(n, sizeof(n), "%s/s", a);
        const NetworkInfo& i = g_net->getInfo();
        humanSize(a, sizeof(a), i.rxBytes); humanSize(b, sizeof(b), i.txBytes);
        formatText(t, sizeof(t), "%s in, %s out", a, b);
        gauge({c.x + 3 * pad + 2 * gw, c.y + pad, gw, gh}, "Network", n, t, GREEN, most, [](int k) { return g_load.received[g_load.at(k)] + g_load.sent[g_load.at(k)]; });
    }
    int x = c.x + pad, w = c.w - 2 * pad, y = c.y + gh + 2 * pad, foot = c.y + c.h - F * 3, high = F * 19 / 10;
    // Name, where it runs, processor, memory, time
    const int right[5] = {x + w - F * 27, x + w - F * 19, x + w - F * 13, x + w - F * 6, x + w - F};
    static const char* const HEAD[5] = {"Name", "Where", "Processor", "Memory", "Time"};
    static const int ORDER[5] = {2, 3, 0, 4, 1}; // as tasksCollect() counts
    for (int i = 0; i < 5; i++) {
        int x0 = i ? right[i - 1] + (i == 1 ? 0 : F / 2) : x, x1 = i < 1 ? right[0] : right[i];
        if (control({x0, y, x1 - x0, high})) { g_order = ORDER[i]; g_first = 0; }
        if (!draws()) continue;
        uint32_t ink = q.lit ? C_WHITE : g_order == ORDER[i] ? C_BLUE : SOFT;
        if (i < 2) say(i ? x0 : x0 + F / 2, baseIn(y, high), HEAD[i], ink); else say(x1 - width(HEAD[i]), baseIn(y, high), HEAD[i], ink);
    }
    y += high;
    if (draws()) V->fill(x, y - U, w, U, LINE);
    static Task* all[128];
    int count = tasksCollect(all, 128, g_order), rows = (foot - y) / high;
    if (rows < 1) rows = 1;
    g_rows = count; g_shownRows = rows;
    if (g_first > count - rows) g_first = count - rows;
    if (g_first < 0) g_first = 0;
    for (int i = g_first; i < count && i < g_first + rows; i++) {
        const Task* k = all[i];
        Rect r = {x, y + (i - g_first) * high, w, high};
        if (control(r)) g_chosen = k->id;
        if (!draws()) continue;
        bool on = k->id == g_chosen;
        if (on || q.lit) box(r, 5 * U, on ? PICK : HOT);
        uint32_t kb = 0, share = k->share, ink = on ? C_WHITE : SOFT;
        linuxTask(k, &kb, &share);
        int base = baseIn(r.y, r.h);
        sayIn(x + F / 2, base, taskLabel(k), k->user || on ? C_WHITE : TEXT, right[0] - x - F);
        const Console* o = k->console;
        if (k->user && o >= g_consoles && o < g_consoles + CONSOLES) copyText(t, sizeof(t), o->web ? "Browser" : "Terminal"); else copyText(t, sizeof(t), "System");
        say(right[0], base, t, ink);
        formatText(t, sizeof(t), "%u.%u%%", share / 10, share % 10);
        say(right[2] - width(t), base, t, share > 500 ? 0xE3B65C : share ? C_WHITE : ink);
        if (kb) humanSize(t, sizeof(t), static_cast<uint64_t>(kb) << 10); else copyText(t, sizeof(t), "-");
        say(right[3] - width(t), base, t, ink);
        uint32_t s = taskMillis(k) / 1000;
        if (s < 3600) formatText(t, sizeof(t), "%u:%02u", s / 60, s % 60); else formatText(t, sizeof(t), "%u:%02u h", s / 3600, s / 60 % 60);
        say(right[4] - width(t), base, t, ink);
    }
    Task* one = chosenTask();
    if (draws()) {
        V->fill(x, foot, w, U, LINE);
        formatText(t, sizeof(t), count == 1 ? "%d task" : "%d tasks", count);
        say(x + F / 2, baseIn(foot, F * 5 / 2), t, SOFT);
        if (count > rows) { int size = (foot - y) * rows / count; box(x + w + U, y + (foot - y - size) * g_first / (count - rows), 4 * U, size, 2 * U, 0x4A566A); }
    }
    int bw = width("End task") + F * 2;
    if (press({x + w - bw, foot + F / 2, bw, F * 9 / 5}, "End task", one != nullptr, true)) askEnd();
}
static void stepTask(int by) {
    static Task* all[128];
    int n = tasksCollect(all, 128, g_order), at = -1;
    for (int i = 0; i < n; i++) if (all[i]->id == g_chosen) at = i;
    if (!n) return;
    at = at < 0 ? 0 : at + by;
    if (at < 0) at = 0;
    if (at >= n) at = n - 1;
    g_chosen = all[at]->id;
    if (at < g_first) g_first = at;
    if (at >= g_first + g_shownRows) g_first = at - g_shownRows + 1;
}

// ---------------------------------------------------------------------------
// For the desktop
// ---------------------------------------------------------------------------
static void go(AppKind app, Mode mode, const Rect& c, int x, int y, int what) {
    q.mode = mode;
    q.id = 0; q.lit = false;
    q.want = mode == PRESS ? what : 0;
    q.hot = mode == DRAW ? what : 0;
    q.mx = x; q.my = y;
    if (app == APP_TASKS) tasks(c); else settings(c);
}
// A press can have the whole screen drawn (a new background): it goes on where it was.
void appDraw(AppKind app, const Rect& c, int hot) { auto was = q; go(app, DRAW, c, 0, 0, hot); q = was; }
int appAt(AppKind app, const Rect& c, int x, int y) { go(app, FIND, c, x, y, 0); return q.want; }
void appPress(AppKind app, const Rect& c, int x, int y) {
    int what = appAt(app, c, x, y);
    g_dragging = what;
    if (g_fieldOn >= 0 && app == APP_SETTINGS) g_fieldOn = -1;
    if (what) go(app, PRESS, c, x, y, what);
}
void appDrag(AppKind app, const Rect& c, int x, int y) { if (app == APP_SETTINGS && g_pageAt == S_SOUND && g_dragging == PAGES + 1) go(app, PRESS, c, x, y, g_dragging); }
void appWheel(AppKind app, int by) { if (app == APP_TASKS) { g_first -= by * 3; if (g_first < 0) g_first = 0; } else { g_setScroll -= by * F * 3; if (g_setScroll < 0) g_setScroll = 0; } }
void appKey(AppKind app, char k) {
    if (app == APP_TASKS) {
        if (k == KEY_UP) stepTask(-1);
        else if (k == KEY_DOWN) stepTask(1);
        else if (k == KEY_PGUP) stepTask(-g_shownRows);
        else if (k == KEY_PGDN) stepTask(g_shownRows);
        else if (k == KEY_LEFT || k == KEY_RIGHT) g_order = (g_order + (k == KEY_RIGHT ? 1 : 4)) % 5;
        else if (k == KEY_DEL) askEnd();
        return;
    }
    uint8_t u = static_cast<uint8_t>(k);
    if (g_fieldOn >= 0) {
        Field& f = g_field[g_fieldOn];
        if (k == '\n') { newWord(); return; }
        if (k == '\t') { g_fieldOn = userHasPassword(DEFAULT_USER) ? !g_fieldOn : 1; return; }
        if (k == '\b') { if (f.len) f.text[--f.len] = '\0'; return; }
        if (u >= ' ' && u < 0x7F) { if (f.len + 1 < static_cast<int>(sizeof(f.text))) f.text[f.len++] = k; return; }
    }
    if (k == KEY_UP || k == KEY_DOWN) { g_pageAt = (g_pageAt + (k == KEY_DOWN ? 1 : PAGES - 1)) % PAGES; g_setScroll = 0; forgetWords(); }
    else if (k == KEY_PGDN) g_setScroll += F * 12;
    else if (k == KEY_PGUP) { g_setScroll -= F * 12; if (g_setScroll < 0) g_setScroll = 0; }
    else if (k == '\t' && g_pageAt == S_USER) g_fieldOn = userHasPassword(DEFAULT_USER) ? 0 : 1;
}
void appClosed(AppKind app) { if (app == APP_SETTINGS) forgetWords(); }
}
