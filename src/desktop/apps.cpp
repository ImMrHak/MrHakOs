#include <wireless.hpp>
#include <bluetooth.hpp>
#include <keep.hpp>
#include <power.hpp>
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
#include <touch.hpp>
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

// ---- Rows ----
static int g_setScroll = 0;
static void heading(const char* t) { // the first one is that of the page
    if (q.y > q.c.y + F * 2 - g_setScroll) q.y += F; const bool first = q.y <= q.c.y + F * 2 - g_setScroll;
    if (draws()) say(q.x, q.y + F * 3 / 2, t, STRONG, 1 << 20, first ? LARGE : BOLD);
    q.y += first ? F * 3 : F * 9 / 4;
}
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
    q.y += r.h;
    if (draws()) { // rows with a thin line between them
        if (lit) box(r.x - F / 2, r.y + U, r.w + F, r.h - 2 * U, 7 * U, HOT);
        V->fill(r.x, r.y + r.h - U, r.w, U, LINE);
        say(r.x, sub ? r.y + F * 7 / 5 : baseIn(r.y, r.h), label, TEXT);
        if (sub) sayIn(r.x, r.y + F * 13 / 5, sub, SOFT, r.w - F * 7);
    }
    return r;
}
static bool toggle(const char* label, const char* sub, bool on) {
    Rect r = {q.x, q.y, q.w, sub ? F * 16 / 5 : F * 5 / 2};
    bool hit = control(r);
    card(label, sub, q.lit);
    if (draws()) {
        int w = F * 12 / 5, h = F * 13 / 10, x = r.x + r.w - w, y = r.y + (r.h - h) / 2, k = h - 6 * U;
        box(x, y, w, h, h / 2, on ? PICK : KNOB);
        box(on ? x + w - k - 3 * U : x + 3 * U, y + 3 * U, k, k, k / 2, WHITE);
    }
    return hit;
}
static bool press(const Rect& b, const char* text, bool can = true, bool red = false) {
    bool hit = control(b);
    if (draws()) { box(b, 8 * U, !can ? HOT : red ? q.lit ? RED_HOT : RED : q.lit ? PICK_HOT : PICK); center(text, b.x + b.w / 2, baseIn(b.y, b.h), can ? WHITE : FAINT); }
    return hit && can;
}
static bool button(const char* label, const char* sub, const char* text, bool can = true) {
    Rect r = card(label, sub);
    int w = width(text) + F * 2, h = F * 9 / 5;
    return press({r.x + r.w - w, r.y + (r.h - h) / 2, w, h}, text, can);
}
static void fact(const char* label, const char* value) {
    Rect r = card(label, nullptr);
    if (draws()) { int room = r.w - F * 11, w = width(value); if (w > room) w = room; sayIn(r.x + r.w - w, baseIn(r.y, r.h), value, SOFT, room); }
}
static int slider(const char* label, int value, const char* text) { // 0..100; -1: untouched
    Rect r = card(label, nullptr), t = {r.x + F * 9, r.y, r.w - F * 14, r.h};
    bool hit = control(t);
    if (draws()) {
        int cy = r.y + r.h / 2, thick = F * 2 / 5, knob = q.lit ? F * 13 / 10 : F * 11 / 10, at = t.w * value / 100;
        box(t.x, cy - thick / 2, t.w, thick, thick / 2, KNOB);
        if (at > thick) box(t.x, cy - thick / 2, at, thick, thick / 2, ACCENT);
        box(t.x + at - knob / 2, cy - knob / 2, knob, knob, knob / 2, g_dark ? STRONG : ACCENT);
        say(r.x + r.w - width(text), baseIn(r.y, r.h), text, SOFT);
    }
    if (!hit) return -1;
    int v = ((q.mx - t.x) * 100 + t.w / 2) / t.w;
    return v < 0 ? 0 : v > 100 ? 100 : v;
}
static int choice(const char* label, const char* const* names, int n, int now) { // -1: untouched
    Rect r = card(label, nullptr);
    int all = 0, hit = -1, h = F * 9 / 5;
    for (int i = 0; i < n; i++) all += width(names[i]) + F * 3 / 2;
    int x = r.x + r.w - all;
    if (draws()) box(x, r.y + (r.h - h) / 2, all, h, 8 * U, LINE);
    for (int i = 0; i < n; i++) {
        Rect b = {x, r.y + (r.h - h) / 2, width(names[i]) + F * 3 / 2, h};
        if (control(b)) hit = i;
        if (draws()) { if (i == now || q.lit) box(b, 8 * U, i == now ? PICK : HOT); center(names[i], b.x + b.w / 2, baseIn(b.y, b.h), i == now ? WHITE : TEXT); }
        x += b.w;
    }
    return hit;
}
static int stepper(const char* label, const char* text) { // -1, 0, 1
    Rect r = card(label, nullptr);
    int h = F * 9 / 5, x = r.x + r.w - h, by = 0;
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
    box(f, 8 * U, g_fieldOn == i ? ACCENT : q.lit ? SOFT : EDGE);
    box(f.x + U, f.y + U, f.w - 2 * U, f.h - 2 * U, 7 * U, FIELD);
    int x = f.x + F * 2 / 3, gap = F * 6 / 10, dot = F * 4 / 10, most = (f.w - F * 2) / gap;
    for (int k = 0; k < g_field[i].len && k < most; k++, x += gap) box(x, f.y + (f.h - dot) / 2, dot, dot, dot / 2, STRONG);
    if (g_fieldOn == i) V->fill(x + U, f.y + f.h / 4, U, f.h / 2, ACCENT);
}

// ---------------------------------------------------------------------------
// Settings
// ---------------------------------------------------------------------------
enum Page { S_LOOK, S_SOUND, S_NETWORK, S_NEAR, S_PRIVACY, S_MOUSE, S_ENERGY, S_TIME, S_USER, S_PROGRAMS, S_ABOUT, PAGES };
static const struct { const char* name; Icon icon; } PAGE[PAGES] = {{"Appearance", G_LOOK}, {"Sound", G_SOUND}, {"Network", G_NET}, {"Bluetooth", G_NEAR}, {"Privacy", G_SHIELD}, {"Mouse", G_MOUSE}, {"Power", G_CELL}, {"Date and time", G_CLOCK}, {"Your account", G_USER}, {"Programs", G_BOX}, {"About", G_INFO}};
static int g_pageAt = S_LOOK, g_setHeight = 0, g_dragging = 0;
const char* settingsName(int i) { return i < PAGES ? PAGE[i].name : nullptr; }
Icon settingsIcon(int i) { return PAGE[i].icon; }
void settingsPage(int i) { openSettings(); g_pageAt = i; g_setScroll = 0; }

static void noText(const char*) {}
static void torTask(void*) { g_torQuiet = true; torModeBuild(noText); }
static void look() {
    heading("Appearance");
    static const char* const STYLE[] = {"Dark", "Light"};
    int style = choice("Style", STYLE, 2, g_dark ? 0 : 1);
    if (style >= 0) lookChange(style == 0, g_accent);
    Rect line = card("Colour", nullptr);
    for (int i = 0, d = F * 3 / 2; i < ACCENTS; i++) {
        Rect r = {line.x + line.w - (ACCENTS - i) * (d + F * 2 / 3) + F * 2 / 3, line.y + (line.h - d) / 2, d, d};
        if (control(r)) lookChange(g_dark, i);
        if (!draws()) continue;
        if (i == g_accent || q.lit) { box(r.x - 3 * U, r.y - 3 * U, d + 6 * U, d + 6 * U, 9 * U, i == g_accent ? STRONG : SOFT); box(r.x - 2 * U, r.y - 2 * U, d + 4 * U, d + 4 * U, 8 * U, BODY); }
        box(r, 7 * U, accentSample(i));
    }
    q.y += F / 2;
    heading("Background");
    int n = themeCount(), w = (q.w - (n - 1) * F / 2) / n, h = w * 5 / 8;
    for (int i = 0; i < n; i++) {
        Rect r = {q.x + i * (w + F / 2), q.y, w, h};
        if (control(r)) themeSet(i);
        if (!draws()) continue;
        if (i == themeNow() || q.lit) { box(r.x - 3 * U, r.y - 3 * U, r.w + 6 * U, r.h + 6 * U, 2 * U, i == themeNow() ? ACCENT : SOFT); box(r.x - U, r.y - U, r.w + 2 * U, r.h + 2 * U, 0, BODY); }
        themeSample(i, r);
        center(themeName(i), r.x + r.w / 2, r.y + r.h + F * 3 / 2, i == themeNow() ? STRONG : SOFT);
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
    fact("State", !i.ready ? "No network" : !i.ipAddress ? "Not connected" : i.wifi ? "Connected by Wi-Fi" : i.usb ? "Connected through a phone" : "Connected by cable");
    if (i.ipAddress) fact("Address", ipText(i.ipAddress));
    g_net->formatMac(t, sizeof(t));
    if (i.ready) fact("Card address (made up)", t);
    if (button("Wi-Fi", "Choose a network and type its password", "Show networks")) showAir();
    if (toggle("Encrypted name lookups", "Nobody on the way sees which sites you ask for", dnsEncrypted())) dnsSetEncrypted(!dnsEncrypted());
}
static void bluetooth() {
    heading("Bluetooth");
    if (g_bt.state == BtView::NONE) { remark("No Bluetooth adapter was found that this system can drive."); return; }
    if (toggle("Bluetooth", "For wireless keyboards and mice. Off: the adapter sends nothing", g_btOn)) g_btOn = !g_btOn;
    if (!g_btOn) return;
    if (g_bt.state == BtView::BROKEN) { q.y += F / 2; remark(g_bt.problem); return; }
    if (g_bt.state != BtView::ON) { q.y += F / 2; remark("Starting..."); return; }
    if (g_bt.passkey <= 999999) {
        char t[16];
        formatText(t, sizeof(t), "%03u %03u", g_bt.passkey / 1000, g_bt.passkey % 1000);
        heading("Type this number on the new keyboard, then Enter");
        if (draws()) say(q.x, q.y + F * 2, t, STRONG, 1 << 20, LARGE);
        q.y += F * 3;
        return;
    }
    if (g_bt.mineCount) heading("Your devices");
    for (int i = 0; i < g_bt.mineCount; i++) { const BtDevice& d = g_bt.mine[i]; if (button(d.name, d.linked ? "Connected" : "Not connected. It comes back when it is used", "Forget", !g_bt.busy)) btForget(d.address); }
    heading("Add a device");
    if (button("New keyboard or mouse", "Switch on its pairing mode first", g_bt.searching ? "Searching..." : "Search", !g_bt.searching && !g_bt.busy)) btSearch();
    for (int i = 0; i < g_bt.seenCount; i++) {
        const BtDevice& d = g_bt.seen[i];
        const char* kind = d.keyboard ? "Keyboard" : d.mouse ? "Mouse" : "Keyboard, mouse or similar";
        if (button(d.name[0] ? d.name : kind, kind, "Pair", !g_bt.busy)) btPair(d.address);
    }
    if (g_bt.doing[0]) { q.y += F / 2; remark(g_bt.doing); }
    q.y += F / 2;
    remark("Only devices with Bluetooth Low Energy (since about 2012) work, not older ones. Your real Bluetooth address is never sent.");
}
static void privacy() {
    heading("Privacy");
    if (toggle("Send everything through Tor", "Hides your address. While it is on there is no other way out", torModeOn())) {
        bool on = !torModeOn();
        torModeSet(on);
        if (on) taskStart(torTask, nullptr, "tor", 384u << 10);
    }
    static const char* const WAY[] = {"Through Tor", "Normal"};
    const int way = choice("The browser opens", WAY, 2, g_browserWay == 2 ? 1 : 0);
    if (way >= 0) g_browserWay = way + 1;
    static const char* const SEARCH[] = {"Startpage", "Google", "DuckDuckGo", "Bing"};
    const int with = choice("Search with", SEARCH, 4, g_searchWith);
    if (with >= 0) g_searchWith = with;
    remark("Startpage shows the results of Google without telling Google who asks. Google itself often wants one tick at \"I'm not a robot\" first; after that it knows you until you switch off.");
    if (toggle("Made-up Wi-Fi address", "Off: networks see the one from the factory. Counts from the next start", !g_wifiReal)) g_wifiReal = !g_wifiReal;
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
    remark("Passwords, keys and everything else in memory are overwritten with random data when you switch off or restart.");
}
static void mouse() {
    heading("Mouse and touchpad");
    static const char* const SPEED[] = {"Slowest", "Slow", "Normal", "Fast", "Fastest"};
    int k = choice("Speed of the pointer", SPEED, 5, g_pointerSpeed);
    if (k >= 0) g_pointerSpeed = k;
    if (toggle("Swap left and right", "For the left hand", g_swapButtons)) g_swapButtons = !g_swapButtons;
    if (toggle("Hold to open the menu", "Press and keep still: the same as a right click", g_holdMenu)) g_holdMenu = !g_holdMenu;
    if (toggle("Tap to click", "One finger clicks, two fingers right click", g_touchTap)) g_touchTap = !g_touchTap;
    if (toggle("The page follows the fingers", "Off: it moves the other way", g_touchNatural)) g_touchNatural = !g_touchNatural;
    fact("Touchpad", g_touchName ? g_touchName : "None that tells where the fingers are");
    q.y += F / 2;
    remark("Two fingers scroll, apart or together they zoom, sideways they go back and forward. Three fingers sideways or up show the windows, down the empty desktop.");
    remark("More ways to the right-click menu: Ctrl with a click on an empty place, the Menu key, or Shift with F10.");
}
static void energy() {
    heading("Power");
    const PowerState& p = g_power;
    char t[64];
    if (p.light >= 0) {
        formatText(t, sizeof(t), "%d%%", p.light);
        const int v = slider("Brightness", p.light, t);
        if (v >= 0) powerLight(v);
    }
    if (p.battery) {
        if (p.percent >= 0) formatText(t, sizeof(t), "%d%%%s", p.percent, p.charging ? ", charging" : p.plugged ? ", plugged in" : ""); else copyText(t, sizeof(t), "Unknown");
        fact("Battery", t);
        if (p.minutes >= 0) { formatText(t, sizeof(t), "%d h %02d min", p.minutes / 60, p.minutes % 60); fact(p.charging ? "Until it is full" : "Until it is empty", t); }
    } else fact("Battery", p.ready ? "None" : "Still looking");
    static const char* const DOES[] = {"Nothing", "Sleep", "Switch off"};
    int k;
    if (p.lid && (k = choice("Closing the lid", DOES, 3, g_lidDoes)) >= 0) g_lidDoes = k;
    if ((k = choice("The power button", DOES, 3, g_buttonDoes)) >= 0) g_buttonDoes = k;
    if (button("Sleep now", "A key, the mouse or opening the lid wakes it up", "Sleep")) powerSleep();
    q.y += F / 2;
    remark("Asleep, the screen is dark and locked and the processor rests, but memory and devices stay on. It uses more power than the deep sleep of other systems: for a long time, switch it off.");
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
    heading("Your files");
    const KeepFacts k = keepFacts();
    char t[96], a[16], b[16];
    if (g_keep == KEEP_OPEN) {
        humanSize(a, sizeof(a), k.used); humanSize(b, sizeof(b), k.size);
        fact("Kept on", k.where);
        formatText(t, sizeof(t), "%s of %s", a, b);
        fact("In use", t);
        if (k.savedAt) { const DateTime d = splitTime(clockLocal(k.savedAt)); formatText(t, sizeof(t), "%d %.3s, %02d:%02d", d.day, MONTHS[d.month - 1], d.hour, d.minute); fact("Last saved", t); }
        if (k.trouble) fact("Trouble", k.trouble);
        remark("Everything is saved once a minute and when you switch off, encrypted with your password.");
        if (button("Save now", nullptr, "Save")) taskStart([](void*) { const char* why = keepSave(); deskSay(why ? why : "Your files are saved"); }, nullptr, "storage", 256u << 10);
        if (button("Stop keeping them", "Erases the storage. What is open now stays until you switch off", "Erase...")) runInTerminal("sudo keep off\n");
    } else if (g_keep == KEEP_ROOM) {
        remark("Files, settings, Wi-Fi passwords and installed programs are forgotten when the computer is switched off.");
        if (button("Keep them", "Encrypted with a password, beside the system", "Keep...")) runInTerminal("sudo keep on\n");
    } else if (g_keep == KEEP_FOUND) {
        fact("Locked storage on", k.where);
        if (button("Open it", "The files in it take the place of these", "Open...")) runInTerminal("sudo keep open\n");
    } else remark("They are forgotten when the computer is switched off. Keeping them needs MrHakOS on a stick or disk of 256 MB or more.");
}
static void programs() {
    heading("Programs");
    if (sizeof(void*) == 4) { remark("Programs for Linux need the 64-bit system."); return; }
    remark("These are the real programs, from the package servers of Alpine Linux. Every package is checked against their signature before it is installed.");
    static const struct { const char *name, *about, *pack, *file; } ALL[] = {
        {"C", "The GNU compiler, gcc", "gcc", "/usr/bin/gcc"}, {"C++", "The GNU compiler, g++", "g++", "/usr/bin/g++"}, {"Java", "OpenJDK 21, with the compiler", "openjdk21-jdk", "/usr/bin/java"}, {"Python 3", "The language and its library", "python3", "/usr/bin/python3"},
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
}
static void settings(const Rect& c) {
    int side = c.w > F * 34 ? F * 12 : F * 3;
    q.c = c;
    if (draws()) { V->fill(c.x, c.y, side, c.h, SIDE); V->fill(c.x + side, c.y, U, c.h, LINE); }
    for (int i = 0; i < PAGES; i++) {
        Rect r = {c.x + F / 3, c.y + F / 2 + i * F * 12 / 5, side - F * 2 / 3, F * 11 / 5};
        if (control(r)) { g_pageAt = i; g_setScroll = 0; forgetWords(); }
        if (!draws()) continue;
        if (i == g_pageAt || q.lit) box(r, 8 * U, i == g_pageAt ? PICK : HOT);
        glyph(PAGE[i].icon, r.x + F / 2, r.y + (r.h - F * 5 / 4) / 2, F * 5 / 4, i == g_pageAt ? WHITE : SOFT);
        if (side > F * 5) say(r.x + F * 5 / 2, baseIn(r.y, r.h), PAGE[i].name, i == g_pageAt ? WHITE : TEXT, r.x + r.w);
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
    static void (*const SHOW[PAGES])() = {look, sounds, network, bluetooth, privacy, mouse, energy, timePage, account, programs, aboutPage};
    SHOW[g_pageAt]();
    g_setHeight = q.y - top + F;
    int most = g_setHeight - p.h;
    if (draws()) {
        V->setClip(was);
        if (most > 0) { int size = p.h * p.h / g_setHeight; box(p.x + p.w - 8 * U, p.y + (p.h - size) * g_setScroll / most, 5 * U, size, 2 * U, KNOB); }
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
        V->fill(r.x + x, y, U, r.y + r.h - y, mix(FIELD, rgb, 60));
        int from = before < 0 || before > y ? y : before, to = before > y ? before : y;
        V->fill(r.x + x, from, U, to - from + 2 * U, rgb);
        before = y;
    }
}
static void gauge(const Rect& r, const char* name, const char* now, const char* more, uint32_t rgb, uint32_t top, uint32_t (*value)(int)) {
    say(r.x, r.y + F * 5 / 4, name, TEXT, 1 << 20, BOLD);
    say(r.x + r.w - width(now, BOLD), r.y + F * 5 / 4, now, STRONG, 1 << 20, BOLD);
    Rect g = {r.x + U, r.y + F * 9 / 5 + U, r.w - 2 * U, r.h - F * 19 / 5 - 2 * U};
    V->fill(g.x - U, g.y - U, g.w + 2 * U, g.h + 2 * U, LINE);
    V->fill(g.x, g.y, g.w, g.h, FIELD);
    for (int i = 1; i < 4; i++) V->fill(g.x, g.y + g.h * i / 4, g.w, U, mix(FIELD, LINE, 130));
    curve(g, rgb, top, value);
    sayIn(r.x, r.y + r.h - F / 2, more, SOFT, r.w);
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
        gauge({c.x + pad, c.y + pad, gw, gh}, "Processor", n, t, ACCENT, 1000, [](int k) { return static_cast<uint32_t>(g_load.cpu[g_load.at(k)]); });
        HeapStats m = heapStats();
        formatText(n, sizeof(n), "%d%%", (g_load.memory[now] + 5) / 10);
        humanSize(a, sizeof(a), m.used); humanSize(b, sizeof(b), m.total);
        formatText(t, sizeof(t), "%s of %s", a, b);
        gauge({c.x + 2 * pad + gw, c.y + pad, gw, gh}, "Memory", n, t, ACCENT, 1000, [](int k) { return static_cast<uint32_t>(g_load.memory[g_load.at(k)]); });
        uint32_t most = 2048;
        for (int i = 0; i < g_load.count && i < 200; i++) { uint32_t v = g_load.received[g_load.at(i)] + g_load.sent[g_load.at(i)]; if (v > most) most = v; }
        humanSize(a, sizeof(a), g_load.received[now] + g_load.sent[now]);
        formatText(n, sizeof(n), "%s/s", a);
        const NetworkInfo& i = g_net->getInfo();
        humanSize(a, sizeof(a), i.rxBytes); humanSize(b, sizeof(b), i.txBytes);
        formatText(t, sizeof(t), "%s in, %s out", a, b);
        gauge({c.x + 3 * pad + 2 * gw, c.y + pad, gw, gh}, "Network", n, t, ACCENT, most, [](int k) { return g_load.received[g_load.at(k)] + g_load.sent[g_load.at(k)]; });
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
        uint32_t ink = q.lit || g_order == ORDER[i] ? STRONG : SOFT;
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
        if (on || q.lit) box(r, 7 * U, on ? PICK : HOT);
        uint32_t kb = 0, share = k->share, ink = on ? WHITE : SOFT;
        linuxTask(k, &kb, &share);
        int base = baseIn(r.y, r.h);
        sayIn(x + F / 2, base, taskLabel(k), on ? WHITE : k->user ? STRONG : TEXT, right[0] - x - F);
        const Console* o = k->console;
        if (k->user && o >= g_consoles && o < g_consoles + CONSOLES) copyText(t, sizeof(t), o->web ? "Browser" : "Terminal"); else copyText(t, sizeof(t), "System");
        say(right[0], base, t, ink);
        formatText(t, sizeof(t), "%u.%u%%", share / 10, share % 10);
        say(right[2] - width(t), base, t, on ? WHITE : share > 500 ? AMBER : share ? STRONG : ink);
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
        if (count > rows) { int size = (foot - y) * rows / count; box(x + w + U, y + (foot - y - size) * g_first / (count - rows), 4 * U, size, 2 * U, KNOB); }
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
void appDraw(AppKind app, const Rect& c, int hot) { if (app == APP_CODE) { codeDraw(c, hot); return; } if (app == APP_READ) { readerDraw(c, hot); return; } if (app == APP_PLAY) { jukeDraw(c, hot); return; } auto was = q; go(app, DRAW, c, 0, 0, hot); q = was; }
int appAt(AppKind app, const Rect& c, int x, int y) { if (app == APP_CODE) return codeAt(c, x, y); if (app == APP_READ) return readerAt(c, x, y); if (app == APP_PLAY) return jukeAt(c, x, y); go(app, FIND, c, x, y, 0); return q.want; }
void appPress(AppKind app, const Rect& c, int x, int y) {
    if (app == APP_CODE) { codePress(c, x, y); return; }
    if (app == APP_READ) { readerPress(c, x, y); return; }
    if (app == APP_PLAY) { jukePress(c, x, y); return; }
    int what = appAt(app, c, x, y);
    g_dragging = what;
    if (g_fieldOn >= 0 && app == APP_SETTINGS) g_fieldOn = -1;
    if (what) go(app, PRESS, c, x, y, what);
}
void appDrag(AppKind app, const Rect& c, int x, int y) { if (app == APP_CODE) codeDrag(c, x, y); else if (app == APP_READ) readerDrag(c, x, y); else if (app == APP_PLAY) jukeDrag(c, x); else if (app == APP_SETTINGS && (g_pageAt == S_SOUND || g_pageAt == S_ENERGY) && g_dragging == PAGES + 1) go(app, PRESS, c, x, y, g_dragging); }
void appWheel(AppKind app, const Rect& c, int by, int x) { if (app == APP_CODE) codeWheel(by); else if (app == APP_READ) readerWheel(by, x); else if (app == APP_PLAY) jukeWheel(c, by, x); else if (app == APP_TASKS) { g_first -= by * 3; if (g_first < 0) g_first = 0; } else { g_setScroll -= by * F * 3; if (g_setScroll < 0) g_setScroll = 0; } }
void appKey(AppKind app, char k) {
    if (app == APP_CODE) { codeKey(k); return; }
    if (app == APP_READ) { readerKey(k); return; }
    if (app == APP_PLAY) { jukeKey(k); return; }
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
void appClosed(AppKind app) { if (app == APP_SETTINGS) forgetWords(); else if (app == APP_READ) readerClosed(); else if (app == APP_PLAY) jukeClosed(); }
}
