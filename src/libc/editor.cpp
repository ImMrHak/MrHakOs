#include <editor.hpp>
#include <filesystem.hpp>
#include <interrupts.hpp>
#include <shell.hpp>
#include <string.hpp>
#include <text.hpp>

static bool isCtrl(char k, char letter) { return k == static_cast<char>(KEY_CTRL + letter - 'a' + 1); }
static void screen(const Buffer& b) { termWrite(b.text(), b.len); }

// One full-width reverse-video line.
static void bar(Buffer& b, const char* text) { appendFormat(b, "\033[48;5;24m\033[97m%-*.*s\033[0m", g_termCols - 1, g_termCols - 1, text); }

struct Editor {
    Buffer text;
    size_t cursor = 0, top = 0;     // offsets; top is the start of the first visible line
    uint32_t left = 0;              // horizontal scroll
    bool changed = false;
    char name[256] = "", note[100] = "";
    Buffer cut;
    int ROWS = 0;                   // set at every drawing: the window can change
    uint32_t COLS = 0;

    size_t lineStart(size_t at) const { while (at && text.data[at - 1] != '\n') at--; return at; }
    size_t lineEnd(size_t at) const { while (at < text.len && text.data[at] != '\n') at++; return at; }
    // Screen column of `at` in its line (tabs count to the next multiple of 8).
    uint32_t column(size_t at) const {
        uint32_t c = 0;
        for (size_t i = lineStart(at); i < at; i++) c = text.data[i] == '\t' ? (c | 7) + 1 : c + 1;
        return c;
    }
    size_t atColumn(size_t start, uint32_t want) const {
        uint32_t c = 0;
        while (start < text.len && text.data[start] != '\n' && c < want) c = text.data[start++] == '\t' ? (c | 7) + 1 : c + 1;
        return start;
    }
    bool insert(const char* s, size_t n) {
        if (!text.append(s, n)) { copyText(note, sizeof(note), "Out of memory"); return false; }
        for (size_t i = text.len; i-- > cursor + n;) text.data[i] = text.data[i - n];
        for (size_t i = 0; i < n; i++) text.data[cursor + i] = s[i];
        cursor += n;
        return changed = true;
    }
    void erase(size_t from, size_t n) {
        for (size_t i = from; i + n < text.len; i++) text.data[i] = text.data[i + n];
        text.len -= n;
        text.data[text.len] = '\0';
        changed = true;
    }
    void draw() {
        ROWS = g_termRows - 4;
        COLS = static_cast<uint32_t>(g_termCols) - 1;
        // Scroll so that the cursor is visible.
        size_t start = lineStart(cursor);
        if (start < top) top = start;
        int row = 0;
        for (size_t i = top; i < start; i++) if (text.data[i] == '\n') row++;
        for (; row >= ROWS; row--) top = lineEnd(top) + 1;
        uint32_t col = column(cursor);
        if (col < left) left = col;
        if (col >= left + COLS - 1) left = col - COLS + 2;

        Buffer b;
        char title[96];
        formatText(title, sizeof(title), "  MrHakOS nano    File: %.40s%s", name[0] ? name : "(new)", changed ? "  Modified" : "");
        b.append("\033[H");
        bar(b, title);
        size_t at = top;
        for (int r = 0; r < ROWS; r++) {
            appendFormat(b, "\033[%d;1H\033[K", r + 2);
            if (at > text.len) continue;
            uint32_t c = 0;
            for (; at < text.len && text.data[at] != '\n'; at++) {
                uint32_t next = text.data[at] == '\t' ? (c | 7) + 1 : c + 1;
                char ch = text.data[at] >= ' ' && text.data[at] < 127 ? text.data[at] : (text.data[at] == '\t' ? ' ' : '?');
                for (; c < next; c++) if (c >= left && c < left + COLS) b.append(&ch, 1);
            }
            at++;
        }
        appendFormat(b, "\033[%d;1H\033[K%s", g_termRows - 2, note);
        appendFormat(b, "\033[%d;1H\033[K\033[7m^O\033[0m Save    \033[7m^X\033[0m Exit    \033[7m^W\033[0m Search    \033[7m^K\033[0m Cut line    \033[7m^U\033[0m Paste    \033[7m^A\033[0m Start  \033[7m^E\033[0m End", g_termRows - 1);
        appendFormat(b, "\033[%d;%uH", row + 2, col - left + 1);
        screen(b);
        b.release();
        note[0] = '\0';
    }
    // Ask on the message line. False when cancelled with Ctrl+C.
    bool ask(const char* question, char* answer, uint32_t cap) {
        uint32_t n = static_cast<uint32_t>(strlen(answer));
        for (;;) {
            Buffer b;
            appendFormat(b, "\033[%d;1H\033[K%s: %s", g_termRows - 2, question, answer);
            screen(b);
            b.release();
            char k = termReadKey();
            if (isCtrl(k, 'c') || interruptRequested()) { clearInterruptRequest(); return false; }
            if (k == '\n') return n != 0;
            if (k == '\b') { if (n) answer[--n] = '\0'; }
            else if (k >= ' ' && k < 127 && n + 1 < cap) { answer[n++] = k; answer[n] = '\0'; }
        }
    }
    bool save() {
        if (!ask("File Name to Write", name, sizeof(name))) { copyText(note, sizeof(note), "[ Cancelled ]"); return false; }
        const char* e = g_fs.write(name, text.text(), text.len);
        if (e) { formatText(note, sizeof(note), "[ Error writing %.40s: %s ]", name, e); return false; }
        changed = false;
        formatText(note, sizeof(note), "[ Saved %u bytes ]", static_cast<uint32_t>(text.len));
        return true;
    }
    void search() {
        static char what[64];
        if (!ask("Search", what, sizeof(what)) || !text.len) return;
        for (size_t k = 1; k <= text.len; k++) {
            size_t at = (cursor + k) % text.len;
            if (startsWith(text.data + at, what)) { cursor = at; return; }
        }
        formatText(note, sizeof(note), "[ \"%.50s\" not found ]", what);
    }
    void vertical(int lines) {
        uint32_t col = column(cursor);
        size_t s = lineStart(cursor);
        for (; lines < 0 && s; lines++) s = lineStart(s - 1);
        for (; lines > 0 && lineEnd(s) < text.len; lines--) s = lineEnd(s) + 1;
        cursor = atColumn(s, col);
    }
};

int cmdNano(int argc, char** argv) {
    if (argc > 2) return usageError("nano");
    Editor e;
    if (argc == 2) {
        copyText(e.name, sizeof(e.name), argv[1]);
        Node* n = g_fs.find(argv[1]);
        if (n && (n->dir || n->special)) { err("nano: %s: not a regular file\n", argv[1]); return 1; }
        if (n) g_fs.read(argv[1], e.text); else copyText(e.note, sizeof(e.note), "[ New File ]");
    }
    allowSuspend(false); // as in the real nano
    e.text.append("", 0);
    e.text.limit = bigLimit();
    termWrite("\033[H\033[2J", 7);
    for (bool run = true; run;) {
        e.draw();
        char k = termReadKey();
        clearInterruptRequest();
        if (isCtrl(k, 'x')) {
            if (!e.changed) break;
            char yes[4] = "";
            if (!e.ask("Save modified buffer? (y/n, Ctrl+C cancels)", yes, 2)) continue;
            if (lowerChar(yes[0]) == 'n') break;
            if (lowerChar(yes[0]) == 'y' && e.save()) run = false;
        }
        else if (isCtrl(k, 'o') || isCtrl(k, 's')) e.save();
        else if (isCtrl(k, 'w')) e.search();
        else if (isCtrl(k, 'k')) {
            size_t s = e.lineStart(e.cursor), n = e.lineEnd(s) - s;
            if (s + n < e.text.len) n++;
            e.cut.clear();
            if (n) { e.cut.append(e.text.data + s, n); e.erase(s, n); }
            e.cursor = s;
        }
        else if (isCtrl(k, 'u')) { if (e.cut.len) e.insert(e.cut.data, e.cut.len); }
        else if (isCtrl(k, 'c')) formatText(e.note, sizeof(e.note), "[ column %u, byte %u of %u ]", e.column(e.cursor) + 1, static_cast<uint32_t>(e.cursor), static_cast<uint32_t>(e.text.len));
        else if (k == KEY_LEFT) { if (e.cursor) e.cursor--; }
        else if (k == KEY_RIGHT) { if (e.cursor < e.text.len) e.cursor++; }
        else if (k == KEY_UP) e.vertical(-1);
        else if (k == KEY_DOWN) e.vertical(1);
        else if (k == KEY_PGUP) e.vertical(-(e.ROWS - 1));
        else if (k == KEY_PGDN) e.vertical(e.ROWS - 1);
        else if (k == KEY_HOME) e.cursor = e.lineStart(e.cursor);
        else if (k == KEY_END) e.cursor = e.lineEnd(e.cursor);
        else if (k == KEY_DEL) { if (e.cursor < e.text.len) e.erase(e.cursor, 1); }
        else if (k == '\b') { if (e.cursor) e.erase(--e.cursor, 1); }
        else if (k == '\n' || k == '\t' || (k >= ' ' && k < 127)) e.insert(&k, 1);
    }
    e.text.release();
    e.cut.release();
    allowSuspend(true);
    termWrite("\033[H\033[2J", 7);
    return 0;
}

int cmdLess(int argc, char** argv) {
    Buffer b;
    if (!readInput(argv[0], argc, argv, 1, b)) { b.release(); return 1; }
    if (!outIsTerminal()) { outBytes(b.text(), b.len); b.release(); return 0; }
    // Offsets of the screen lines, long ones wrapped.
    uint32_t cap = 1024, count = 0, col = 0;
    uint32_t* at = static_cast<uint32_t*>(kmalloc(cap * sizeof(uint32_t)));
    if (at) at[count++] = 0;
    for (size_t i = 0; at && i < b.len; i++) {
        bool cutLine = b.data[i] == '\n' || ++col == static_cast<uint32_t>(g_termCols) - 1;
        if (!cutLine || i + 1 == b.len) continue;
        col = 0;
        if (count == cap) { uint32_t* p = static_cast<uint32_t*>(krealloc(at, 2 * cap * sizeof(uint32_t))); if (!p) break; at = p; cap *= 2; }
        at[count++] = static_cast<uint32_t>(i) + 1;
    }
    uint32_t top = 0;
    while (at) {
        const uint32_t page = static_cast<uint32_t>(g_termRows) - 1, last = count > page ? count - page : 0;
        if (top > last) top = last;
        Buffer s;
        s.append("\033[H\033[2J");
        for (uint32_t r = 0; r < page && top + r < count; r++) {
            uint32_t from = at[top + r], to = top + r + 1 < count ? at[top + r + 1] : static_cast<uint32_t>(b.len);
            while (from < to) { char c = b.data[from++]; if (c == '\n') break; if (c < ' ' || c > 126) c = c == '\t' ? ' ' : '?'; s.append(&c, 1); }
            s.append("\n");
        }
        appendFormat(s, "\033[%d;1H\033[7m%s (%u%%)  space/b page  up/down line  q quit\033[0m", g_termRows, top >= last ? "END" : ":", count ? (top + page >= count ? 100 : (top + page) * 100 / count) : 100);
        screen(s);
        s.release();
        char k = termReadKey();
        if (k == 'q' || isCtrl(k, 'c')) break;
        if (k == ' ' || k == KEY_PGDN) top = top + page < last ? top + page : last;
        else if (k == 'b' || k == KEY_PGUP) top = top > page ? top - page : 0;
        else if (k == KEY_DOWN || k == '\n' || k == 'j') { if (top < last) top++; }
        else if (k == KEY_UP || k == 'k') { if (top) top--; }
        else if (k == 'g' || k == KEY_HOME) top = 0;
        else if (k == 'G' || k == KEY_END) top = last;
    }
    clearInterruptRequest();
    kfree(at);
    b.release();
    termWrite("\033[H\033[2J", 7);
    return 0;
}
