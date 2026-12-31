#include <cores.hpp>
#include <top.hpp>
#include <console.hpp>
#include <cpu.hpp>
#include <filesystem.hpp>
#include <heap.hpp>
#include <kernel.hpp>
#include <linux.hpp>
#include <interrupts.hpp>
#include <nettools.hpp>
#include <serial.hpp>
#include <shell.hpp>
#include <string.hpp>
#include <text.hpp>

// `top`: a live view of processor, memory, network and tasks.

History g_load;
void sampleSystem() {
    static uint32_t lastMs = 0;
    static uint64_t lastAll = 0, lastIdle = 0, lastIn = 0, lastOut = 0;
    uint32_t now = timerMillis(), passed = now - lastMs;
    if (passed < 1000) return;
    lastMs = now;
    uint64_t all, idle;
    taskTimes(&all, &idle);
    uint64_t span = (all - lastAll) / 1000 + 1;
    for (Task* t = taskFirst(); t; t = t->next) {
        uint64_t share = (t->cycles - t->seenCycles) / span;
        t->share = static_cast<uint16_t>(share > 1000 ? 1000 : share);
        t->seenCycles = t->cycles;
    }
    // Of all cores together: what the others did counts as well.
    static uint64_t lastWorked = 0;
    const uint64_t cores = static_cast<uint64_t>(coresReady()) + 1, worked = coresWorked(), others = (worked - lastWorked) / span;
    lastWorked = worked;
    uint64_t rest = ((idle - lastIdle) / span + (others > (cores - 1) * 1000 ? 0 : (cores - 1) * 1000 - others)) / cores;
    const NetworkInfo& n = g_net->getInfo();
    HeapStats h = heapStats();
    History& k = g_load;
    bool first = !k.number;
    k.cpu[k.next] = static_cast<uint16_t>(first || rest > 1000 ? 0 : 1000 - rest);
    k.memory[k.next] = static_cast<uint16_t>((h.used >> 10) / ((h.total >> 10) / 1000 + 1));
    k.received[k.next] = first || n.rxBytes < lastIn ? 0 : static_cast<uint32_t>((n.rxBytes - lastIn) * 1000 / passed);
    k.sent[k.next] = first || n.txBytes < lastOut ? 0 : static_cast<uint32_t>((n.txBytes - lastOut) * 1000 / passed);
    k.next = (k.next + 1) % History::KEEP;
    if (k.count < History::KEEP) k.count++;
    k.number++;
    lastAll = all; lastIdle = idle; lastIn = n.rxBytes; lastOut = n.txBytes;
}

// ---------------------------------------------------------------------------
// Drawing: a picture made of characters, sent to the terminal as a whole
// ---------------------------------------------------------------------------
enum { C_TEXT = 7, C_SOFT = 8, C_TITLE = 15, C_LINE = 240, C_EMPTY = 237, C_KEY = 203 };
struct Picture {
    uint32_t* cell = nullptr;           // character | fg << 16 | bg << 24
    int cols = 0, rows = 0;
    uint8_t bg = 0;
    bool size(int c, int r) {
        if (c != cols || r != rows) {
            kfree(cell);
            cell = static_cast<uint32_t*>(kmallocAny(static_cast<size_t>(c * r) * 4));
            cols = c; rows = r;
        }
        for (int i = 0; cell && i < c * r; i++) cell[i] = ' ' | 7u << 16;
        return cell != nullptr;
    }
    void put(int x, int y, uint32_t c, int fg) { if (x >= 0 && y >= 0 && x < cols && y < rows) cell[y * cols + x] = c | static_cast<uint32_t>(fg) << 16 | static_cast<uint32_t>(bg) << 24; }
    int text(int x, int y, const char* t, int fg, int most = 1000) {
        for (; *t && most > 0; t++, most--) put(x++, y, static_cast<uint8_t>(*t) < 0x80 ? static_cast<uint8_t>(*t) : '?', fg);
        return x;
    }
    int right(int x, int y, const char* t, int fg) { text(x - static_cast<int>(strlen(t)), y, t, fg); return x; } // ends before x
    void box(int x, int y, int w, int h, const char* title, int colour) {
        for (int i = 1; i < w - 1; i++) { put(x + i, y, 0x2500, C_LINE); put(x + i, y + h - 1, 0x2500, C_LINE); }
        for (int i = 1; i < h - 1; i++) { put(x, y + i, 0x2502, C_LINE); put(x + w - 1, y + i, 0x2502, C_LINE); }
        put(x, y, 0x256D, C_LINE); put(x + w - 1, y, 0x256E, C_LINE);
        put(x, y + h - 1, 0x2570, C_LINE); put(x + w - 1, y + h - 1, 0x256F, C_LINE);
        put(x + 2, y, ' ', C_LINE);
        put(text(x + 3, y, title, colour, w - 6), y, ' ', C_LINE);
    }
    void show() {
        Buffer b;
        uint32_t last = 0xFFFFFFFF;
        for (int y = 0; y < rows; y++) {
            appendFormat(b, "\033[%d;1H", y + 1);
            for (int x = 0; x < cols; x++) {
                uint32_t v = cell[y * cols + x], c = v & 0xFFFF;
                if (v >> 16 != last) { last = v >> 16; appendFormat(b, "\033[0;38;5;%u%sm", last & 255, last >> 8 ? ";48;5;24" : ""); }
                char u[3] = {static_cast<char>(0xE0 | c >> 12), static_cast<char>(0x80 | (c >> 6 & 63)), static_cast<char>(0x80 | (c & 63))};
                if (c < 0x80) { char a = static_cast<char>(c); b.append(&a, 1); } else b.append(u, 3);
            }
        }
        b.append("\033[0m");
        termWrite(b.text(), b.len);
        b.release();
    }
};
// Green over yellow to red; or shades of one colour.
static const uint8_t HEAT[8] = {78, 114, 150, 186, 222, 215, 209, 203}, BLUES[8] = {67, 68, 74, 75, 111, 117, 153, 159}, VIOLETS[8] = {97, 98, 134, 140, 141, 177, 183, 219};
static void graph(Picture& p, int x, int y, int w, int h, const uint8_t* ramp, uint32_t top, uint32_t (*value)(int back), bool down = false) {
    if (w <= 0 || h <= 0) return;
    if (!top) top = 1;
    while (top > 0xFFFFFFFFu / static_cast<uint32_t>(h * 8 + 1)) top >>= 1;
    for (int i = 0; i < w; i++) {
        int back = w - 1 - i;
        uint32_t v = back < g_load.count && back < History::KEEP ? value(back) : 0;
        int full = static_cast<int>((v > top ? top : v) * static_cast<uint32_t>(h * 8) / top);
        if (v && !full) full = 1;
        for (int r = 0; r < h; r++) {
            int part = full - r * 8, row = down ? y + r : y + h - 1 - r;
            if (part <= 0) { if (!r) p.put(x + i, row, 0x2581, C_EMPTY); break; }
            p.put(x + i, row, 0x2580 + static_cast<uint32_t>(part > 8 ? 8 : part), ramp[r * 8 / h]);
        }
    }
}
static void meter(Picture& p, int x, int y, int w, int thousandth, const uint8_t* ramp) {
    int full = (thousandth * w + 999) / 1000;
    for (int i = 0; i < w; i++) p.put(x + i, y, 0x25A0, i < full ? ramp[i * 8 / w] : C_EMPTY);
}
static void line(Picture& p, int x, int y, int w, const char* name, const char* value) { p.text(x, y, name, C_SOFT, w); p.right(x + w, y, value, C_TEXT); }

// ---------------------------------------------------------------------------
// The tasks
// ---------------------------------------------------------------------------
enum Order { BY_CPU, BY_TIME, BY_NAME, BY_ID, ORDERS };
static const char* const ORDER_NAMES[ORDERS] = {"cpu", "time", "name", "id"};
static const int MOST = 64;
static const char* taskName(const Task* t) { // a shell that runs a command: the command
    const Console* c = t->console;
    return c && c->foreground == t && t->user && c->title[0] && !c->prompting ? c->title : t->name;
}
static int tabOf(const Task* t) { return t->console >= g_consoles && t->console < g_consoles + CONSOLES ? static_cast<int>(t->console - g_consoles) + 1 : 0; }
static const char* taskState(const Task* t) { return t->state == TASK_STOPPED ? "stopped" : t->share >= 20 || t == taskCurrent() ? "running" : "waiting"; }
static void timeText(char* t, uint32_t cap, const Task* k) {
    uint32_t s = taskMillis(k) / 10;
    if (s < 360000) formatText(t, cap, "%u:%02u.%02u", s / 6000, s / 100 % 60, s % 100); else formatText(t, cap, "%u:%02u h", s / 360000, s / 6000 % 60);
}
static int collect(Task** list, Order order) {
    int n = 0;
    for (Task* t = taskFirst(); t && n < MOST; t = t->next) if (t->state != TASK_DONE) list[n++] = t;
    auto before = [&](const Task* a, const Task* b) {
        int d = order == BY_CPU ? b->share - a->share : order == BY_NAME ? strcmp(taskName(a), taskName(b)) : order == BY_TIME ? (a->cycles > b->cycles ? -1 : a->cycles < b->cycles) : 0;
        return d ? d < 0 : a->id < b->id;
    };
    for (int i = 1; i < n; i++) for (int k = i; k && before(list[k], list[k - 1]); k--) { Task* t = list[k]; list[k] = list[k - 1]; list[k - 1] = t; }
    return n;
}
const char* taskLabel(const Task* t) { return taskName(t); }
int tasksCollect(Task** list, int most, int order) {
    int n = 0;
    auto memory = [](const Task* t) { uint32_t kb = 0; linuxTask(t, &kb, nullptr); return kb; };
    auto share = [](const Task* t) { uint32_t s = t->share; linuxTask(t, nullptr, &s); return static_cast<int>(s); };
    for (Task* t = taskFirst(); t && n < most; t = t->next) if (t->state != TASK_DONE && linuxTask(t, nullptr, nullptr)) list[n++] = t;
    auto before = [&](const Task* a, const Task* b) {
        int d = order == 0 ? share(b) - share(a) : order == 1 ? (a->cycles > b->cycles ? -1 : a->cycles < b->cycles) : order == 2 ? strcmp(taskName(a), taskName(b)) : order == 3 ? tabOf(b) - tabOf(a) : order == 4 ? (memory(a) > memory(b) ? -1 : memory(a) < memory(b)) : 0;
        return d ? d < 0 : a->id < b->id;
    };
    for (int i = 1; i < n; i++) for (int k = i; k && before(list[k], list[k - 1]); k--) { Task* t = list[k]; list[k] = list[k - 1]; list[k - 1] = t; }
    return n;
}
static void percent(char* t, uint32_t cap, int thousandth) { formatText(t, cap, "%d.%d%%", thousandth / 10, thousandth % 10); }

struct View { Order order; int chosen, first; char note[80]; int asking; }; // asking: the task to end, after a yes
static void drawTasks(Picture& p, int x, int y, int w, int h, View& v) {
    Task* list[MOST];
    int n = collect(list, v.order), at = 0, shown = h - 3;
    char t[24];
    formatText(t, sizeof(t), "Tasks (%d)", n);
    p.box(x, y, w, h, t, C_TITLE);
    formatText(t, sizeof(t), " by %s ", ORDER_NAMES[v.order]);
    p.right(x + w - 2, y, t, 75);
    for (int i = 0; i < n; i++) if (list[i]->id == v.chosen) at = i;
    if (at < v.first) v.first = at;
    if (at >= v.first + shown) v.first = at - shown + 1;
    if (v.first > n - shown) v.first = n > shown ? n - shown : 0;
    int wide = w - 4, name = wide - 6 - 8 - 9 - 8 - 10;
    p.text(x + 2, y + 1, "   ID  Task", C_SOFT);
    p.text(x + 2 + 6 + name, y + 1, " Where", C_SOFT);
    p.text(x + 2 + 14 + name, y + 1, " State", C_SOFT);
    p.right(x + 2 + 31 + name, y + 1, "CPU", C_SOFT);
    p.right(x + 2 + wide, y + 1, "Time", C_SOFT);
    for (int i = v.first; i < n && i < v.first + shown; i++) {
        const Task* k = list[i];
        int row = y + 2 + i - v.first;
        p.bg = i == at;
        if (p.bg) for (int c = 0; c < wide + 2; c++) p.put(x + 1 + c, row, ' ', 15);
        formatText(t, sizeof(t), "%5d", k->id);
        p.text(x + 2, row, t, p.bg ? 15 : C_SOFT);
        p.text(x + 2 + 7, row, taskName(k), k->user ? 15 : C_TEXT, name - 1);
        if (int tab = k->user ? tabOf(k) : 0) formatText(t, sizeof(t), "tab %d", tab); else copyText(t, sizeof(t), "system");
        p.text(x + 3 + 6 + name, row, t, p.bg ? 15 : C_SOFT);
        const char* s = taskState(k);
        p.text(x + 3 + 14 + name, row, s, s[0] == 'r' ? 78 : s[0] == 's' ? 203 : p.bg ? 15 : C_SOFT);
        percent(t, sizeof(t), k->share);
        p.right(x + 2 + 31 + name, row, t, k->share ? HEAT[k->share * 7 / 1000] : p.bg ? 15 : C_SOFT);
        timeText(t, sizeof(t), k);
        p.right(x + 2 + wide, row, t, C_TEXT);
        p.bg = 0;
    }
}

// ---------------------------------------------------------------------------
// The whole screen
// ---------------------------------------------------------------------------
static void draw(Picture& p, View& v) {
    if (!p.size(g_termCols, g_termRows)) return;
    const History& h = g_load;
    int C = p.cols, R = p.rows, now = h.at(0);
    bool wide = C >= 100;
    char t[48], a[16], b[16];
    // Processor
    int ch = R / 3 < 8 ? 8 : R / 3 > 15 ? 15 : R / 3, side = C >= 70 ? 30 : 0;
    p.box(0, 0, C, ch, cpuName(), C_TITLE);
    percent(t, sizeof(t), h.cpu[now]);
    char big[24];
    formatText(big, sizeof(big), " %s ", t);
    p.right(C - 2, 0, big, HEAT[h.cpu[now] * 7 / 1000]);
    graph(p, 2, 1, C - 4 - side, ch - 2, HEAT, 1000, [](int k) { return static_cast<uint32_t>(g_load.cpu[g_load.at(k)]); });
    if (side) {
        int x = C - side, w = side - 3, y = 1 + (ch - 8 > 0 ? (ch - 8) / 2 : 0), active = 0, all = 0;
        for (Task* k = taskFirst(); k; k = k->next) if (k->state != TASK_DONE) { all++; if (k->share >= 20) active++; }
        meter(p, x, y, w, h.cpu[now], HEAT);
        uint32_t sum = 0, most = 0, n = h.count < 60 ? static_cast<uint32_t>(h.count) : 60;
        for (uint32_t i = 0; i < n; i++) { uint32_t c = h.cpu[h.at(static_cast<int>(i))]; sum += c; if (c > most) most = c; }
        percent(t, sizeof(t), static_cast<int>(sum / (n ? n : 1))); line(p, x, y + 1, w, "Average, a minute", t);
        percent(t, sizeof(t), static_cast<int>(most)); line(p, x, y + 2, w, "Highest", t);
        formatText(t, sizeof(t), "%d, %d busy", all, active); line(p, x, y + 3, w, "Tasks", t);
        static uint32_t mhz = 0, of = 0;
        if (of != h.number || !mhz) { of = h.number; mhz = cpuSpeedMhz(); }
        formatText(t, sizeof(t), "%u.%02u GHz", mhz / 1000, mhz % 1000 / 10); if (ch >= 8) line(p, x, y + 5, w, "Speed now", t);
        uint32_t s = timerMillis() / 1000;
        formatText(t, sizeof(t), "%u:%02u:%02u", s / 3600, s / 60 % 60, s % 60); line(p, x, y + 4, w, "Running for", t);
    }
    // Memory and network: beside the tasks, or side by side above them
    int left = wide ? C * 2 / 5 : C / 2, room = R - 1 - ch, mh = wide ? room / 2 : 7;
    HeapStats m = heapStats();
    p.box(0, ch, left, mh, "Memory", C_TITLE);
    percent(t, sizeof(t), h.memory[now]);
    formatText(big, sizeof(big), " %s ", t);
    p.right(left - 2, ch, big, VIOLETS[4]);
    int x = 2, w = left - 4, y = ch + 1;
    meter(p, x, y++, w, h.memory[now], VIOLETS);
    humanSize(a, sizeof(a), m.used); humanSize(b, sizeof(b), m.total);
    formatText(t, sizeof(t), "%s of %s", a, b); line(p, x, y++, w, "Used", t);
    humanSize(a, sizeof(a), m.total - m.used); line(p, x, y++, w, "Free", a);
    humanSize(a, sizeof(a), m.peak); line(p, x, y++, w, "Most since the start", a);
    humanSize(a, sizeof(a), FileSystem::usage(g_fs.root())); formatText(t, sizeof(t), "%s%s", a, FileSystem::usage(g_fs.root()) < 1024 ? " bytes" : ""); if (mh >= 7) line(p, x, y++, w, "Files", t);
    if (mh - 7 >= 2) { // the graph zooms in, as little memory is used
        uint32_t most = 10;
        for (int i = 0; i < w && i < h.count; i++) if (h.memory[h.at(i)] > most) most = h.memory[h.at(i)];
        graph(p, x, y, w, mh - 7, VIOLETS, most + most / 4, [](int k) { return static_cast<uint32_t>(g_load.memory[g_load.at(k)]); });
    }
    int nx = wide ? 0 : left, ny = wide ? ch + mh : ch, nw = wide ? left : C - left, nh = wide ? room - mh : mh;
    const NetworkInfo& n = g_net->getInfo();
    p.box(nx, ny, nw, nh, "Network", C_TITLE);
    formatText(big, sizeof(big), " %s ", n.ipAddress ? ipText(n.ipAddress) : "offline");
    p.right(nx + nw - 2, ny, big, n.ipAddress ? 75 : C_KEY);
    x = nx + 2; w = nw - 4; y = ny + 1;
    int gh = (nh - 4) / 2;
    uint32_t most = 1024;
    for (int i = 0; i < w && i < h.count; i++) { int k = h.at(i); if (h.received[k] > most) most = h.received[k]; if (h.sent[k] > most) most = h.sent[k]; }
    humanSize(a, sizeof(a), h.received[now]); humanSize(b, sizeof(b), n.rxBytes);
    formatText(t, sizeof(t), "%s/s, %s in all", a, b); line(p, x, y++, w, "Received", t);
    graph(p, x, y, w, gh, BLUES, most, [](int k) { return g_load.received[g_load.at(k)]; });
    y += gh;
    graph(p, x, y, w, gh, VIOLETS, most, [](int k) { return g_load.sent[g_load.at(k)]; }, true);
    y = ny + nh - 2;
    humanSize(a, sizeof(a), h.sent[now]); humanSize(b, sizeof(b), n.txBytes);
    formatText(t, sizeof(t), "%s/s, %s in all", a, b); line(p, x, y, w, "Sent", t);
    if (wide) drawTasks(p, left, ch, C - left, room, v); else drawTasks(p, 0, ch + mh, C, room - mh, v);
    // Keys
    if (v.note[0]) { p.text(1, R - 1, v.note, v.asking ? 222 : C_KEY); return; }
    static const char* const KEYS[][2] = {{"Up/Down", "choose"}, {"E", "end the task"}, {"Left/Right", "order"}, {"Q", "quit"}};
    x = 1;
    for (auto& k : KEYS) { x = p.text(x, R - 1, k[0], C_KEY) + 1; x = p.text(x, R - 1, k[1], C_SOFT) + 3; }
}
static void move(View& v, int by) {
    Task* list[MOST];
    int n = collect(list, v.order), at = 0;
    for (int i = 0; i < n; i++) if (list[i]->id == v.chosen) at = i;
    at += by;
    if (n) v.chosen = list[at < 0 ? 0 : at >= n ? n - 1 : at]->id;
}
static int plain() {
    out("  ID  Where   State      CPU       Time  Task\n");
    Task* list[MOST];
    int n = collect(list, BY_ID);
    for (int i = 0; i < n; i++) {
        char where[12], share[12], time[16];
        const Task* k = list[i];
        if (int tab = k->user ? tabOf(k) : 0) formatText(where, sizeof(where), "tab %d", tab); else copyText(where, sizeof(where), "system");
        percent(share, sizeof(share), k->share);
        timeText(time, sizeof(time), k);
        out("%4d  %-6s  %-8s %6s %10s  %s\n", k->id, where, taskState(k), share, time, taskName(k));
    }
    return 0;
}
int cmdTop(int argc, char** argv) {
    if (argc > 2 || (argc == 2 && strcmp(argv[1], "list"))) return usageError("top");
    sampleSystem();
    if (argc == 2 || !outIsTerminal() || g_stdin) return plain();
    if (g_termCols < 60 || g_termRows < 24) { err("top: the terminal is too small; `top list` prints the tasks\n"); return 1; }
    Picture p;
    View v = {BY_CPU, 0, 0, "", 0};
    allowSuspend(false);
    termWrite("\033[H\033[2J\033[?25l", 13);
    uint32_t seen = 0;
    bool again = true;
    while (!interruptRequested()) {
        sampleSystem();
        if (seen != g_load.number) { seen = g_load.number; again = true; }
        if (again) { draw(p, v); if (p.cell) p.show(); again = false; }
        char k = getLastKey();
        if (!k) { pollKeyboard(); Serial::pollConsole(); netTick(); cpuRelax(); continue; }
        again = true;
        if (v.asking) {
            const char* why = lowerChar(k) == 'y' || k == '\n' ? shellEndTask(v.asking, true) : "";
            v.asking = 0;
            if (why) formatText(v.note, sizeof(v.note), "%s", why); else copyText(v.note, sizeof(v.note), "Ended.");
            continue;
        }
        v.note[0] = '\0';
        char l = lowerChar(k);
        int chosen = v.chosen;
        if (!chosen) { Task* list[MOST]; if (collect(list, v.order)) chosen = list[0]->id; } // the first, until one is chosen
        if (l == 'q') break;
        if (k == KEY_UP) move(v, -1);
        else if (k == KEY_DOWN) move(v, 1);
        else if (k == KEY_PGUP) move(v, -10);
        else if (k == KEY_PGDN) move(v, 10);
        else if (k == KEY_RIGHT || k == '\t') v.order = static_cast<Order>((v.order + 1) % ORDERS);
        else if (k == KEY_LEFT) v.order = static_cast<Order>((v.order + ORDERS - 1) % ORDERS);
        else if (l == 'e' || l == 'k' || k == KEY_DEL) for (Task* t = taskFirst(); t; t = t->next) if (t->id == chosen) {
            if (const char* why = shellEndTask(t->id, false)) { copyText(v.note, sizeof(v.note), why); continue; }
            v.asking = t->id;
            formatText(v.note, sizeof(v.note), "End \"%.40s\"? Y ends it, any other key does not.", taskName(t));
        }
    }
    clearInterruptRequest();
    kfree(p.cell);
    termWrite("\033[0m\033[?25h\033[H\033[2J", 17);
    allowSuspend(true);
    return 0;
}
