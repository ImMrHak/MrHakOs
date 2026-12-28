#include <terminal.hpp>
#include <console.hpp>
#include <desktop.hpp>
#include <interrupts.hpp>
#include <nettools.hpp>
#include <serial.hpp>
#include <shell.hpp>
#include <splash.hpp>
#include <task.hpp>
#include <string.hpp>
#include <text.hpp>

Terminal* g_terminal = nullptr;


// ---------------------------------------------------------------------------
// Screen: a small ANSI terminal, copied to the serial console when one is used
// ---------------------------------------------------------------------------
static Vga* g_vga = nullptr;
int g_termCols = 80, g_termRows = 25;
Console g_consoles[CONSOLES], g_deskKeys;
Console* volatile g_front;

static void fresh(Console* c) {
    c->head = c->tail = 0;
    c->interrupted = c->suspend = c->maySuspend = false;
    c->state = 0; c->more = 0;
    c->fg = 7; c->bg = 0;
    c->bold = c->reverse = c->lines = false;
    c->closing = c->ended = c->prompting = false;
    c->title[0] = '\0';
    c->open = true;
}
bool consoleOpen(Console* c) {
    if (!g_vga->addGrid(&c->grid)) return false;
    fresh(c);
    return true;
}
// The screen has another number of columns and lines: whoever reads keys draws again.
void termResized() {
    g_termCols = g_vga->columns();
    g_termRows = g_vga->lines();
    for (Console& c : g_consoles) if (c.open) consolePush(&c, static_cast<char>(KEY_RESIZED));
}

static void applyColors(Console& k, const int* code, int n) {
    int &fg = k.fg, &bg = k.bg;
    bool &bold = k.bold, &reverse = k.reverse;
    for (int i = 0; i < n; i++) {
        int c = code[i];
        if (c == 0) { fg = 7; bg = 0; bold = reverse = false; }
        else if (c == 1) bold = true;
        else if (c == 22) bold = false;
        else if (c == 7) reverse = true;
        else if (c == 27) reverse = false;
        else if (c >= 30 && c <= 37) fg = c - 30;
        else if (c == 39) fg = 7;
        else if (c >= 40 && c <= 47) bg = c - 40;
        else if (c == 49) bg = 0;
        else if (c >= 90 && c <= 97) fg = c - 82;
        else if (c >= 100 && c <= 107) bg = c - 92;
        else if ((c == 38 || c == 48) && i + 1 < n) { // 38;5;NUMBER or 38;2;RED;GREEN;BLUE
            int v = 7;
            if (code[i + 1] == 5 && i + 2 < n) { v = code[i + 2] & 255; i += 2; }
            else if (code[i + 1] == 2 && i + 4 < n) {
                auto level = [](int k) { return k < 48 ? 0 : k < 115 ? 1 : (k - 35) / 40; };
                v = 16 + 36 * level(code[i + 2] & 255) + 6 * level(code[i + 3] & 255) + level(code[i + 4] & 255);
                i += 4;
            } else break;
            (c == 38 ? fg : bg) = v;
        }
    }
    uint8_t f = static_cast<uint8_t>(bold && fg < 8 ? fg + 8 : fg), b = static_cast<uint8_t>(bg);
    g_vga->set_color(reverse ? b : f, reverse ? f : b);
}
static void screenChar(Console& k, char ch) {
    uint8_t& state = k.state;
    int* arg = k.arg;
    int& args = k.args;
    uint32_t &code = k.code, &more = k.more;
    uint8_t u = static_cast<uint8_t>(ch);
    if (state == 0) {
        if (ch == 27) { state = 1; return; }
        if (ch == 14 || ch == 15) { k.lines = ch == 14; return; }
        if (k.lines && u >= 'j' && u <= 'x') {
            static const uint16_t LINES[] = {0x2518, 0x2510, 0x250C, 0x2514, 0x253C, 0x2500, 0x2500, 0x2500, 0x2500, 0x2500, 0x251C, 0x2524, 0x2534, 0x252C, 0x2502};
            g_vga->putChar(LINES[u - 'j']);
            return;
        }
        if (u < 0x80) { more = 0; g_vga->putChar(u); return; }
        if (u >= 0xC0) { more = u >= 0xF0 ? 3 : u >= 0xE0 ? 2 : 1; code = u & (0x3F >> more); return; }
        if (!more) { g_vga->putChar('?'); return; }
        code = code << 6 | (u & 0x3F);
        if (--more == 0) g_vga->putChar(code);
        return;
    }
    if (state == 1) {
        state = ch == '[' ? 2 : ch == ']' || ch == 'P' ? 3 : ch == '(' ? 4 : ch == ')' || ch == '%' || ch == '#' ? 5 : 0;
        args = 0;
        k.asked = false;
        memset(arg, 0, sizeof(k.arg));
        if (ch == '7') { k.keptX = g_vga->get_x(); k.keptY = g_vga->get_y(); }
        if (ch == '8') g_vga->set_xy(k.keptX < g_termCols ? k.keptX : g_termCols - 1, k.keptY);
        if (ch == 'M') g_vga->lineUp();
        if (ch == 'D' || ch == 'E') { int x = g_vga->get_x(); g_vga->putChar('\n'); if (ch == 'D') g_vga->set_xy(x, g_vga->get_y()); }
        if (ch == 'c') { consoleCalm(); g_vga->clear(); }
        return;
    }
    if (state == 3) { if (ch == 7) state = 0; else if (ch == 27) state = 5; return; } // a title and the like, up to BEL or ESC backslash
    if (state == 4 || state == 5) { if (state == 4) k.lines = ch == '0'; state = 0; return; }
    if (ch >= '0' && ch <= '9') { if (args < 8 && arg[args] < 1000) arg[args] = arg[args] * 10 + ch - '0'; return; }
    if (ch == ';' || ch == ':') { args++; return; }
    if (ch == '?' || ch == '>' || ch == '=' || ch == '<') { k.asked = true; return; }
    if (u < 0x40) return; // a space or the like before the last letter
    state = 0;
    int x = g_vga->get_x(), y = g_vga->get_y(), n = arg[0] ? arg[0] : 1, end = k.grid.bottom ? k.grid.bottom : g_termRows;
    if (x >= g_termCols) x = g_termCols - 1;
    auto go = [](int column, int line) { g_vga->set_xy(column < 0 ? 0 : column < g_termCols ? column : g_termCols - 1, line < 0 ? 0 : line < g_termRows ? line : g_termRows - 1); };
    bool inside = y >= k.grid.top && y < end;
    switch (ch) {
        case 'h': case 'l':
            if (!k.asked) break;
            for (int i = 0; i <= args && i < 8; i++) {
                if (arg[i] == 25) g_vga->set_cursor_enabled(ch == 'h');
                if (arg[i] == 1049 || arg[i] == 47 || arg[i] == 1047) g_vga->other(ch == 'h');
            }
            break;
        case 'm': if (!k.asked) applyColors(k, arg, args < 8 ? args + 1 : 8); break;
        case 'A': go(x, y - n); break;
        case 'B': case 'e': go(x, y + n); break;
        case 'C': case 'a': go(x + n, y); break;
        case 'D': go(x - n, y); break;
        case 'E': go(0, y + n); break;
        case 'F': go(0, y - n); break;
        case 'G': case '`': go(n - 1, y); break;
        case 'd': go(x, n - 1); break;
        case 'H': case 'f': go(arg[1] ? arg[1] - 1 : 0, n - 1); break;
        case 'K': g_vga->erase(arg[0] ? 0 : x, y, arg[0] == 1 ? x + 1 : g_termCols, y); break;
        case 'J':
            if (arg[0] == 1) g_vga->erase(0, 0, x + 1, y);
            else if (arg[0] >= 2) { if (args || k.grid.aside || k.grid.top || k.grid.bottom) g_vga->erase(0, 0, 0, g_termRows); else g_vga->clear(); }
            else g_vga->erase(x, y, 0, g_termRows);
            break;
        case 'X': g_vga->erase(x, y, x + n < g_termCols ? x + n : g_termCols, y); break;
        case 'L': if (inside) g_vga->shift(y, end, n); break;
        case 'M': if (inside) g_vga->shift(y, end, -n); break;
        case 'S': g_vga->shift(k.grid.top, end, -n); break;
        case 'T': g_vga->shift(k.grid.top, end, n); break;
        case '@': g_vga->shiftCells(n); break;
        case 'P': g_vga->shiftCells(-n); break;
        case 'r': {
            int top = n - 1, bottom = arg[1] && arg[1] < g_termRows ? arg[1] : g_termRows;
            if (top < bottom - 1) g_vga->region(top, bottom == g_termRows ? 0 : bottom);
            go(0, 0);
            break;
        }
        case 's': k.keptX = x; k.keptY = y; break;
        case 'u': if (!k.asked) go(k.keptX, k.keptY); break;
        case 'n': case 'c': { // questions; the answer comes as if typed
            char t[24];
            if (ch == 'n' && arg[0] == 6) formatText(t, sizeof(t), "\033[%d;%dR", y + 1, x + 1); else if (ch == 'c' && !k.asked) copyText(t, sizeof(t), "\033[?6c"); else break;
            for (const char* p = t; *p; p++) consolePush(&k, *p);
            break;
        }
        default: break;
    }
}
void consoleCalm() {
    Console* c = console();
    if (!c->open) return;
    g_vga->select(&c->grid);
    c->state = 0; c->more = 0; c->lines = false;
    c->fg = 7; c->bg = 0; c->bold = c->reverse = false;
    g_vga->set_color(7, 0);
    g_vga->calm();
}
// Printing only changes the screen in memory. The glass follows at most 60
// times a second, however fast a command prints.
static uint32_t g_shownMs = 0;
static bool g_splash = false;   // the boot animation owns the glass
void termTick() {
    if (g_splash) { splashFrame(); return; }
    if (!g_vga || !(g_vga->dirty || deskActive()) || timerMillis() - g_shownMs < 16) return;
    g_shownMs = timerMillis();
    deskTick();
    g_vga->flush();
}
void termWrite(const char* d, size_t n) {
    Console* c = console();
    if (!c->open) return; // it closed while this task still had something to say
    g_vga->select(&c->grid);
    bool serial = c == g_front && Serial::consoleActive();
    for (size_t i = 0; i < n; i++) {
        screenChar(*c, d[i]);
        if (serial) Serial::consoleWrite(d[i]);
    }
    termTick();
}
void termSplash(bool on) { g_splash = on; if (!on) g_vga->repaint(); }
char termReadKey() {
    uint32_t idle = timerMillis();
    Console* c = console();
    for (;;) {
        shellNeedsKeyboard();
        if (taskCurrent()->killed || c->closing) return static_cast<char>(KEY_CTRL + 3);
        pollKeyboard();
        Serial::pollConsole();
        char k = getLastKey();
        if (k) return k;
        netTick();
        if (c->prompting && c == g_front && timerMillis() - idle > 3000) {
            netIdle();
            idle = timerMillis() - 2000;
        }
        cpuRelax();
    }
}

// ---------------------------------------------------------------------------
// History and line editor
// ---------------------------------------------------------------------------
static const int HISTORY_MAX = 200;
static char* g_history[HISTORY_MAX];
static int g_historyCount = 0;
const char* const* termHistory(int* count) { *count = g_historyCount; return g_history; }
void termClearHistory() { while (g_historyCount) kfree(g_history[--g_historyCount]); }
static void remember(const char* line) {
    if (!line[0] || line[0] == ' ' || (g_historyCount && strcmp(g_history[g_historyCount - 1], line) == 0)) return;
    char* copy = static_cast<char*>(kmalloc(strlen(line) + 1));
    if (!copy) return;
    memcpy(copy, line, strlen(line) + 1);
    if (g_historyCount == HISTORY_MAX) {
        kfree(g_history[0]);
        for (int i = 1; i < HISTORY_MAX; i++) g_history[i - 1] = g_history[i];
        g_historyCount--;
    }
    g_history[g_historyCount++] = copy;
}

struct LineEditor {
    Buffer prompt, line;
    uint32_t width = 0;     // visible length of the prompt
    uint32_t cursor = 0;
    bool cancelled = false; // Ctrl+C
    bool plain = false;     // no colours and suggestions: a continued line, or a serial console
    uint32_t row = 0;       // screen row of the cursor, counted from the prompt's
    const char* hint = "";  // rest of the newest history line that starts like this one

    void measure() {
        width = 0;
        for (size_t i = 0; i < prompt.len; i++) {
            if (prompt.data[i] != 27) { if ((prompt.data[i] & 0xC0) != 0x80) width++; continue; }
            while (i < prompt.len && prompt.data[i] != 'm') i++;
        }
    }
    void colourLine(Buffer& b) {
        // The first word is green if it can be run, red if not.
        size_t from = 0, to;
        const char* t = line.text();
        while (t[from] == ' ') from++;
        for (to = from; to < line.len && t[to] != ' ' && t[to] != '|' && t[to] != ';' && t[to] != '&'; to++) {}
        char word[64];
        bool simple = to > from && to - from < sizeof(word);
        for (size_t i = from; i < to; i++) if (t[i] == '=' || t[i] == '$' || t[i] == '"' || t[i] == '\'' || t[i] == '/' || t[i] == '(' || t[i] == '{') simple = false;
        if (!simple) { b.append(t, line.len); return; }
        copyText(word, static_cast<uint32_t>(to - from + 1), t + from);
        b.append(t, from);
        appendFormat(b, "\033[%dm%s\033[0m", shellKnows(word) ? 92 : 91, word);
        for (size_t i = to; i < line.len;) { // options and quoted text
            size_t e = i;
            if ((t[i] == '"' || t[i] == '\'')) {
                for (e = i + 1; e < line.len && t[e] != t[i]; e++) {}
                if (e < line.len) e++;
                b.append("\033[33m"); b.append(t + i, e - i); b.append("\033[0m");
            } else if (t[i] == '-' && t[i - 1] == ' ') {
                while (e < line.len && t[e] != ' ' && t[e] != '=') e++;
                b.append("\033[36m"); b.append(t + i, e - i); b.append("\033[0m");
            } else if (t[i] == '|' || t[i] == ';' || t[i] == '&') { // another command follows
                while (e < line.len && (t[e] == '|' || t[e] == ';' || t[e] == '&' || t[e] == ' ')) e++;
                b.append(t + i, e - i);
                uint32_t n = 0;
                while (e < line.len && n + 1 < sizeof(word) && ((t[e] >= 'a' && t[e] <= 'z') || (t[e] >= '0' && t[e] <= '9'))) word[n++] = t[e++];
                word[n] = '\0';
                bool whole = e == line.len || t[e] == ' ' || t[e] == ';' || t[e] == '|' || t[e] == '&';
                if (n && whole) appendFormat(b, "\033[%dm%s\033[0m", shellKnows(word) ? 92 : 91, word); else b.append(word, n);
            } else { b.append(t + i, 1); e = i + 1; }
            i = e;
        }
    }
    void suggest() {
        hint = "";
        if (plain || line.len < 2 || cursor != line.len) return;
        for (int i = g_historyCount; i-- > 0;) if (startsWith(g_history[i], line.text()) && g_history[i][line.len]) { hint = g_history[i] + line.len; return; }
    }
    // Repaint everything with relative moves only, so it also works when the
    // screen scrolls and on a serial terminal.
    void draw() {
        const uint32_t cols = static_cast<uint32_t>(g_termCols);
        Buffer b;
        plain = Serial::consoleActive();
        suggest();
        if (row) appendFormat(b, "\033[%uA", row);
        b.append("\r\033[J");
        b.append(prompt.data, prompt.len);
        if (plain) b.append(line.text(), line.len); else colourLine(b);
        uint32_t end = width + static_cast<uint32_t>(line.len), at = width + cursor;
        uint32_t room = cols - 1 - end % cols, more = static_cast<uint32_t>(strlen(hint));
        if (more > room) more = room;
        if (more) { b.append("\033[90m"); b.append(hint, more); b.append("\033[0m"); }
        if (end % cols == 0) b.append(" \r"); // finish the pending wrap
        if (end / cols > at / cols) appendFormat(b, "\033[%uA", end / cols - at / cols);
        b.append("\r");
        if (at % cols) appendFormat(b, "\033[%uC", at % cols);
        row = at / cols;
        termWrite(b.text(), b.len);
        b.release();
    }
    void insert(const char* s, uint32_t n) {
        if (line.len + n > 2000 || !line.append(s, n)) return;
        for (size_t i = line.len; i-- > cursor + n;) line.data[i] = line.data[i - n];
        memcpy(line.data + cursor, s, n);
        cursor += n;
        if (plain && n == 1 && cursor == line.len && (width + cursor) % static_cast<uint32_t>(g_termCols)) { termWrite(s, 1); return; }
        draw();
    }
    void erase(uint32_t from, uint32_t n) {
        for (size_t i = from; i + n < line.len; i++) line.data[i] = line.data[i + n];
        line.len -= n;
        if (line.data) line.data[line.len] = '\0';
        cursor = from;
        draw();
    }
    void replace(const char* s) { line.clear(); line.append(s); cursor = static_cast<uint32_t>(line.len); draw(); }
    void toEnd() {
        suggest(); // other terminals share the history
        if (cursor == line.len && !*hint) return;
        cursor = static_cast<uint32_t>(line.len);
        draw();
        if (*hint) termWrite("\033[J", 3);
        hint = "";
    }
    bool takeHint() {
        suggest();
        if (!*hint) return false;
        Buffer b;
        b.append(hint);
        insert(b.text(), static_cast<uint32_t>(b.len));
        b.release();
        return true;
    }
    uint32_t wordStart(uint32_t at) const {
        while (at && line.data[at - 1] == ' ') at--;
        while (at && line.data[at - 1] != ' ') at--;
        return at;
    }
    // Ctrl+R: type a part of an earlier command; again for an older one.
    void searchHistory() {
        char what[64] = "";
        uint32_t n = 0;
        int at = g_historyCount;
        Buffer kept;
        kept.append(prompt.data, prompt.len);
        auto find = [&](int from) { for (int i = from; i-- > 0;) if (*what && findText(g_history[i], what) && *findText(g_history[i], what)) return i; return -1; };
        for (;;) {
            prompt.clear();
            appendFormat(prompt, "\033[36msearch\033[0m %s\033[36m:\033[0m ", what);
            measure();
            draw();
            char k = termReadKey();
            uint8_t u = static_cast<uint8_t>(k);
            if (u == KEY_CTRL + 18) { int i = find(at); if (i >= 0) { at = i; line.clear(); line.append(g_history[i]); cursor = static_cast<uint32_t>(line.len); } continue; }
            if (k == '\b') { if (n) what[--n] = '\0'; }
            else if (u >= 0x20 && u < 0x7F) { if (n + 1 < sizeof(what)) { what[n++] = k; what[n] = '\0'; } }
            else {
                if (u == KEY_CTRL + 3) { clearInterruptRequest(); line.clear(); cursor = 0; }
                else if (k == '\n') pushKey(k);
                break;
            }
            int i = find(g_historyCount);
            if (i >= 0) { at = i; line.clear(); line.append(g_history[i]); cursor = static_cast<uint32_t>(line.len); }
        }
        prompt.clear();
        prompt.append(kept.data, kept.len);
        kept.release();
        measure();
        draw();
    }

    // False on Ctrl+D with an empty line.
    bool read() {
        int browse = g_historyCount;
        bool viewing = false, tabbed = false;
        cancelled = false;
        draw();
        for (;;) {
            char k = termReadKey();
            uint8_t u = static_cast<uint8_t>(k);
            if (k == KEY_PGUP || k == KEY_PGDN) { g_vga->view(k == KEY_PGUP ? g_termRows - 2 : -(g_termRows - 2)); viewing = true; continue; }
            if (browse > g_historyCount) browse = g_historyCount;
            console()->grid.marked = false;
            if (viewing) { g_vga->select(&console()->grid); g_vga->endView(); viewing = false; }
            bool tabAgain = tabbed;
            tabbed = false;
            if (k == '\n') { toEnd(); termWrite("\n", 1); return true; }
            else if (k == '\b') { if (cursor) erase(cursor - 1, 1); }
            else if (k == KEY_DEL) { if (cursor < line.len) erase(cursor, 1); }
            else if (k == KEY_LEFT) { if (cursor) { cursor--; draw(); } }
            else if (k == KEY_RIGHT) { if (cursor < line.len) { cursor++; draw(); } else takeHint(); }
            else if (k == KEY_HOME) { cursor = 0; draw(); }
            else if (k == KEY_END) { if (cursor < line.len || !takeHint()) toEnd(); }
            else if (u == KEY_WORD_LEFT) { cursor = wordStart(cursor); draw(); }
            else if (u == KEY_WORD_RIGHT) { while (cursor < line.len && line.data[cursor] == ' ') cursor++; while (cursor < line.len && line.data[cursor] != ' ') cursor++; draw(); }
            else if (k == KEY_UP) { if (browse) replace(g_history[--browse]); }
            else if (k == KEY_DOWN) { if (browse < g_historyCount) replace(++browse == g_historyCount ? "" : g_history[browse]); }
            else if (u == KEY_BIGGER || u == KEY_SMALLER || u == KEY_USUAL) {
                if (g_vga->zoom(u == KEY_BIGGER ? 1 : u == KEY_SMALLER ? -1 : 0)) termResized();
            }
            else if (u == KEY_RESIZED) {
                Buffer b;
                if (row) appendFormat(b, "\033[%uA", row);
                b.append("\r\033[J");
                termWrite(b.text(), b.len);
                b.release();
                row = 0;
                draw();
            }
            else if (k == '\t') {
                Buffer add, options;
                shellComplete(line.text(), cursor, add, options);
                if (add.len) insert(add.data, static_cast<uint32_t>(add.len));
                else if (options.len && tabAgain) showOptions(options);
                tabbed = true;
                add.release(); options.release();
            }
            else if (u == KEY_CTRL + 3) { toEnd(); termWrite("^C\n", 3); clearInterruptRequest(); line.clear(); cancelled = true; return true; }
            else if (u == KEY_CTRL + 4) { if (!line.len) { termWrite("\n", 1); return false; } if (cursor < line.len) erase(cursor, 1); }
            else if (u == KEY_CTRL + 11) { if (cursor < line.len) erase(cursor, static_cast<uint32_t>(line.len) - cursor); }
            else if (u == KEY_CTRL + 12) { termWrite("\033[H\033[2J", 7); row = 0; draw(); }
            else if (u == KEY_CTRL + 18) searchHistory();
            else if (u == KEY_CTRL + 21) erase(0, cursor);
            else if (u == KEY_CTRL + 23) { uint32_t from = wordStart(cursor); erase(from, cursor - from); }
            else if (u >= 0x20 && u < 0x7F) insert(&k, 1);
        }
    }
    void showOptions(const Buffer& options) {
        uint32_t widest = 0, n = 0, col = 0;
        for (size_t i = 0; i < options.len; i++) { if (options.data[i] == '\n') n = 0; else if (++n > widest) widest = n; }
        widest += 2;
        toEnd();
        Buffer b;
        b.append("\n");
        for (const char* p = options.text(); *p;) {
            const char* e = p;
            while (*e != '\n') e++;
            appendFormat(b, "%-*.*s", static_cast<int>(widest), static_cast<int>(e - p), p);
            if (++col >= static_cast<uint32_t>(g_termCols) / widest) { b.append("\n"); col = 0; }
            p = e + 1;
        }
        if (col) b.append("\n");
        termWrite(b.text(), b.len);
        b.release();
        row = 0;
        draw();
    }
};

// ---------------------------------------------------------------------------
// Session
// ---------------------------------------------------------------------------
Terminal::Terminal() {
    vga = nullptr;
    network = nullptr;
    g_terminal = this;
}
void Terminal::init(Vga* v, Network* net) {
    vga = g_vga = v;
    network = net;
    g_termCols = vga->columns();
    g_termRows = vga->lines();
    fresh(&g_consoles[0]);
    vga->set_cursor_enabled(true);
    vga->clear();
}

void Terminal::run() {
    if (!deskFits(vga) || !deskStart()) { termSplash(false); shellStart(console()); }
    // From here on the boot task has nothing left to do.
    taskCurrent()->state = TASK_DONE;
    for (;;) taskYield();
}
void termShell() { g_terminal->shell(); }
void Terminal::shell() {
    LineEditor e;
    Buffer command;
    Console* c = console();
    for (;;) {
        clearInterruptRequest();
        vga->select(&c->grid);
        if (vga->get_x()) termWrite("\n", 1); // output without a final newline
        shellNotify();
        command.clear();
        bool go;
        for (;;) { // more lines while the command is incomplete
            e.prompt.clear();
            e.line.clear();
            e.cursor = e.row = 0;
            if (command.len) e.prompt.append("> "); else shellPrompt(e.prompt);
            e.measure();
            shellTitle(c->title, sizeof(c->title));
            c->prompting = true;
            go = e.read();
            c->prompting = false;
            if (e.cancelled) { command.clear(); break; }
            if (!go) break;
            if (e.line.len) remember(e.line.text());
            if (command.len) command.append("\n");
            command.append(e.line.text());
            if (!shellNeedsMore(command.text())) break;
        }
        if (!go && command.len) go = true; // Ctrl+D inside a command: it stays incomplete
        if (go && command.len) {
            copyText(c->title, sizeof(c->title), command.text());
            shellCommandLine(command.text());
            if (shellIsJob()) break;
            if (interruptRequested()) termWrite("^C\n", 3);
        }
        if (c->closing || ((!go || shellExitRequested()) && !shellPop())) {
            if (deskActive()) { shellEnd(); c->ended = true; break; }
            // log out and straight back in
            termClearHistory();
            termWrite("\033[H\033[2J", 7);
            shellInit();
            termGreeting();
        }
    }
    e.prompt.release();
    e.line.release();
    command.release();
}
