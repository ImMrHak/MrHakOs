#include <ui.hpp>
#include <desktop.hpp>
#include <interrupts.hpp>
#include <page.hpp>
#include <pdf.hpp>
#include <string.hpp>
#include <task.hpp>
#include <text.hpp>

// The window that shows PDF documents. Everything that touches the document (pdf.cpp) happens
// in a task of its own, so a heavy page never holds up the desktop: that task draws pages
// into sheets, and the window only shows sheets.

bool keyCtrl();                         // interrupts.cpp
bool keyShift();

namespace ui {
namespace {
struct Sheet { int page, w, h, chars, links, missing; uint32_t* px; PdfChar* c; PdfLink* l; uint32_t used; }; // px null: empty
enum Stage : uint8_t { NOTHING, OPENING, READY, WORD, FAILED };
enum Typing : uint8_t { T_NONE, T_PAGE, T_FIND, T_WORD };
enum Job : uint8_t { J_NONE, J_OPEN, J_FIND, J_COPY, J_CLOSE };
struct Mark { int page, at; };          // a letter
struct Hit { int from, to; };

const int SHEETS = 8;
Sheet g_sheet[SHEETS];
Stage g_stage = NOTHING;
char g_path[1024], g_why[96];
// the document; only the task may call anything of pdf.cpp
Pdf* g_pdf;
Buffer g_file;
int g_pages;
int* g_size;                            // two for each page, in 1/16 point
const PdfTitle* g_titles;
int g_titleCount;
// the view
int64_t* g_top;                         // where each page begins, and at the end how high all is
int g_scale;                            // of a point, in 1/1024 pixel
int g_fit;                              // 0 none, 1 the width, 2 the whole page
Rect g_view;
int64_t g_y;
int g_x, g_widest;
int g_listTop;
bool g_list;
// what is typed
Typing g_typing;
char g_typed[128], g_find[128];
bool g_all;                             // the first letter replaces what is there
// found and chosen
Hit g_hit[200];
int g_hits, g_hitNow, g_hitPage = -1;
char g_said[96];                        // about the search
Mark g_from, g_to;
bool g_marked;
int g_mouseWas;                         // how high the pointer was
int g_drag;                             // 1 choosing text, 2 the bar
int g_clicks;
uint32_t g_clickMs;
// the task
Task* g_task;
volatile Job g_job;
int g_findBy, g_findFrom;
char g_word[128];                       // the password
bool g_changed;                         // something to show
int g_busy;                          // the page the task is busy with, -1

int least(int a, int b) { return a < b ? a : b; }
int most(int a, int b) { return a > b ? a : b; }
void wake() { if (g_task && g_task->state == TASK_STOPPED) g_task->state = TASK_READY; }
void order(Job j) { g_job = j; wake(); }
void dropSheet(Sheet& s) { kfree(s.px); kfree(s.c); kfree(s.l); s = {}; s.page = -1; }
Sheet* sheetOf(int page) { for (Sheet& s : g_sheet) if (s.px && s.page == page) return &s; return nullptr; }
int wide(int page) { return most(static_cast<int>(static_cast<int64_t>(g_size[page * 2]) * g_scale / 16 / 1024), 1); }
int high(int page) { return most(static_cast<int>(static_cast<int64_t>(g_size[page * 2 + 1]) * g_scale / 16 / 1024), 1); }
int pageAt(int64_t y) { // the last one that begins above
    int lo = 0, hi = g_pages - 1;
    while (lo < hi) { const int m = (lo + hi + 1) / 2; if (g_top[m] <= y) lo = m; else hi = m - 1; }
    return lo;
}
int pageNow() { return g_pages ? pageAt(g_y + g_view.h / 3) : 0; }

// ---------------------------------------------------------------------------
// The task
// ---------------------------------------------------------------------------
int wantedPage() { // to be drawn next: what is seen, then its neighbours; -1: nothing
    if (g_stage != READY || !g_view.h || !g_scale) return -1;
    const int a = pageAt(g_y), b = pageAt(g_y + g_view.h);
    auto lacks = [](int p) { if (p < 0 || p >= g_pages) return false; const Sheet* s = sheetOf(p); return !s || s->w != wide(p) || s->h != high(p); };
    for (int p = a; p <= b && p < a + SHEETS - 2; p++) if (lacks(p)) return p;
    if (static_cast<int64_t>(wide(b)) * high(b) > 12000000) return -1; // too large to keep some in store
    if (lacks(b + 1)) return b + 1;
    if (lacks(a - 1)) return a - 1;
    return -1;
}
bool stopped() {
    taskSlice();
    if (g_job) return true;
    if (g_busy < 0) return false;
    const int a = pageAt(g_y), b = pageAt(g_y + g_view.h);
    return g_busy < a - 1 || g_busy > b + 1 || ((g_busy < a || g_busy > b) && wantedPage() >= a && wantedPage() <= b);
}
bool stoppedJob() { taskSlice(); return g_job == J_OPEN || g_job == J_CLOSE; }
void shut() {
    g_titles = nullptr; g_titleCount = 0; g_pages = 0; g_hits = 0; g_hitPage = -1; g_marked = false;
    for (Sheet& s : g_sheet) dropSheet(s);
    kfree(g_size); kfree(g_top);
    g_size = nullptr; g_top = nullptr;
    pdfClose(g_pdf);
    g_pdf = nullptr;
}
void failed(const char* why) { copyText(g_why, sizeof(g_why), why); g_stage = FAILED; g_changed = true; }
void openIt(bool again) { // again: with a password
    if (!again) {
        shut();
        g_file.release();
        g_file.limit = bigLimit();
        if (const char* why = fileRead(g_path, g_file)) { g_file.release(); failed(why); return; }
    }
    PdfWhy why;
    Pdf* p = pdfOpen(reinterpret_cast<const uint8_t*>(g_file.text()), g_file.len, g_word, &why);
    const bool tried = g_word[0] != '\0';
    memset(g_word, 0, sizeof(g_word));
    if (!p) {
        if (why == PDF_LOCKED) { copyText(g_why, sizeof(g_why), tried ? "That is not its password" : ""); g_stage = WORD; g_typing = T_WORD; g_typed[0] = '\0'; g_changed = true; return; }
        g_file.release();
        failed(why == PDF_NOT ? "This is not a PDF document" : why == PDF_UNKNOWN_LOCK ? "It is locked in a way that is not known here" : why == PDF_MEMORY ? "Not enough memory" : "The document is damaged");
        return;
    }
    const int n = pdfPages(p);
    int* size = static_cast<int*>(kmallocAny(static_cast<size_t>(n) * 2 * sizeof(int)));
    int64_t* top = static_cast<int64_t*>(kmallocAny(static_cast<size_t>(n + 1) * sizeof(int64_t)));
    if (!size || !top) { kfree(size); kfree(top); pdfClose(p); failed("Not enough memory"); return; }
    for (int i = 0; i < n; i++) { pdfSize(p, i, &size[i * 2], &size[i * 2 + 1]); if ((i & 63) == 0) taskSlice(); }
    g_pdf = p; g_size = size; g_top = top;
    g_titles = pdfTitles(p, &g_titleCount);
    g_pages = n;
    g_scale = 0;
    g_stage = READY;
    g_changed = true;
}
bool newLine(const PdfChar& a, const PdfChar& b) { const int d = b.y - a.y; return (d < 0 ? -d : d) > most(a.h, b.h) / 2; }
bool newWord(const PdfChar& a, const PdfChar& b) { return b.x > a.x + a.w + b.h / 7 && a.c != ' ' && b.c != ' '; }
uint32_t lower(uint32_t c) {
    if (c < 128) return static_cast<uint32_t>(lowerChar(static_cast<char>(c)));
    if ((c >= 0xC0 && c < 0xDF && c != 0xD7) || (c >= 0x391 && c < 0x3AA) || (c >= 0x410 && c < 0x430)) return c + 32;
    if (c == 0x2018 || c == 0x2019) return '\'';
    if (c == 0x201C || c == 0x201D) return '"';
    if (c == 0xA0) return ' ';
    return c;
}
void lookFor(int page) { // all places on this page
    g_hits = 0;
    int n;
    const PdfChar* c = pdfChars(g_pdf, &n);
    uint32_t w[128];
    int len = 0;
    const char *p = g_find, *end = g_find + strlen(g_find);
    while (p < end && len < 127) w[len++] = lower(nextChar(p, end));
    if (!len) return;
    for (int i = 0; i < n && g_hits < 200; i++) {
        int k = 0, j = i;
        for (; k < len && j < n; k++) {
            if (w[k] == ' ' && j > i && c[j].c != ' ' && (newWord(c[j - 1], c[j]) || newLine(c[j - 1], c[j]))) continue; // the space is not written there
            if (lower(c[j].c) != w[k]) break;
            j++;
        }
        if (k < len || j == i) continue;
        g_hit[g_hits++] = {i, j};
        i = j - 1;
    }
    g_hitPage = page;
}
void findIt() {
    int p = g_findFrom;
    for (int i = 0; i <= g_pages; i++) {
        if (!pdfRead(g_pdf, p, stoppedJob)) break;
        lookFor(p);
        if (g_hits) { g_hitNow = g_findBy > 0 ? 0 : g_hits - 1; g_said[0] = '\0'; g_changed = true; return; }
        p = (p + g_findBy + g_pages) % g_pages;
        if ((i & 15) == 15) { formatText(g_said, sizeof(g_said), "Looking on page %d", p + 1); g_changed = true; }
    }
    g_hitPage = -1; g_hits = 0;
    copyText(g_said, sizeof(g_said), "It is not in this document");
    g_changed = true;
}
void copyIt() {
    Mark a = g_from, b = g_to;
    if (b.page < a.page || (b.page == a.page && b.at < a.at)) { const Mark t = a; a = b; b = t; }
    Buffer t;
    for (int p = a.page; p <= b.page; p++) {
        if (!pdfRead(g_pdf, p, stoppedJob)) break;
        int n;
        const PdfChar* c = pdfChars(g_pdf, &n);
        const int from = p == a.page ? a.at : 0, to = p == b.page ? least(b.at + 1, n) : n;
        for (int i = from; i < to; i++) {
            if (i > from) { if (newLine(c[i - 1], c[i])) t.append("\n", 1); else if (newWord(c[i - 1], c[i])) t.append(" ", 1); }
            char u[4];
            const uint32_t v = c[i].c;
            int k = 1;
            if (v < 0x80) u[0] = static_cast<char>(v < 32 ? ' ' : v);
            else if (v < 0x800) { u[0] = static_cast<char>(0xC0 | v >> 6); u[1] = static_cast<char>(0x80 | (v & 63)); k = 2; }
            else if (v < 0x10000) { u[0] = static_cast<char>(0xE0 | v >> 12); u[1] = static_cast<char>(0x80 | (v >> 6 & 63)); u[2] = static_cast<char>(0x80 | (v & 63)); k = 3; }
            else { u[0] = static_cast<char>(0xF0 | (v >> 18 & 7)); u[1] = static_cast<char>(0x80 | (v >> 12 & 63)); u[2] = static_cast<char>(0x80 | (v >> 6 & 63)); u[3] = static_cast<char>(0x80 | (v & 63)); k = 4; }
            if (!t.append(u, static_cast<size_t>(k))) break;
        }
        if (p < b.page) t.append("\n", 1);
    }
    if (t.len) { clipSet(t.text(), t.len); deskSay("Copied"); }
    t.release();
}
void drawIt(int page) {
    Sheet s = {};
    s.page = page; s.w = wide(page); s.h = high(page);
    const size_t n = static_cast<size_t>(s.w) * static_cast<size_t>(s.h) * 4;
    // Room: those furthest away go first.
    auto worst = [&] { Sheet* w = nullptr; for (Sheet& q : g_sheet) if (q.px && q.page != page) { auto far = [&](const Sheet& z) { const int d = z.page - page; return d < 0 ? -d : d; }; if (!w || far(q) > far(*w)) w = &q; } return w; };
    Sheet* slot = nullptr;
    for (Sheet& q : g_sheet) if (!q.px) slot = &q;
    if (!slot) if (Sheet* w = worst()) { dropSheet(*w); slot = w; }
    while (!(s.px = static_cast<uint32_t*>(kmallocAny(n)))) { Sheet* w = worst(); if (!w) break; dropSheet(*w); }
    if (!s.px || !slot) { kfree(s.px); failed("Not enough memory for a page of this size"); return; }
    g_busy = page;
    const bool ok = pdfDraw(g_pdf, page, s.px, s.w, s.h, stopped);
    g_busy = -1;
    if (!ok) { kfree(s.px); if (pdfGone(g_pdf)) failed("This document was too much for the reader. It was closed"); return; }
    int k;
    const PdfChar* c = pdfChars(g_pdf, &k);
    if (k && (s.c = static_cast<PdfChar*>(kmallocAny(static_cast<size_t>(k) * sizeof(PdfChar))))) { memcpy(s.c, c, static_cast<size_t>(k) * sizeof(PdfChar)); s.chars = k; }
    s.missing = pdfMissing(g_pdf);
    const PdfLink* l = pdfLinks(g_pdf, page, &k);
    if (k && (s.l = static_cast<PdfLink*>(kmallocAny(static_cast<size_t>(k) * sizeof(PdfLink))))) { memcpy(s.l, l, static_cast<size_t>(k) * sizeof(PdfLink)); s.links = k; }
    if (Sheet* old = sheetOf(page)) dropSheet(*old);
    *slot = s;
    g_changed = true;
}
void readerTask(void*) {
    g_busy = -1;
    while (true) {
        const Job j = g_job;
        g_job = J_NONE;
        if (j == J_CLOSE) break;
        if (j == J_OPEN) { openIt(g_stage == WORD); continue; }
        if (g_stage == READY) {
            if (j == J_FIND) { findIt(); continue; }
            if (j == J_COPY) { copyIt(); continue; }
            const int p = wantedPage();
            if (p >= 0) { drawIt(p); taskSlice(); continue; }
        }
        if (!g_job) taskStopSelf();
    }
    shut();
    if (g_file.data) memset(g_file.data, 0, g_file.len); // it may have been a locked one
    g_file.release();
    g_stage = NOTHING;
    g_task = nullptr;
}

// ---------------------------------------------------------------------------
// The window
// ---------------------------------------------------------------------------
enum Part { R_LIST = 1, R_BEFORE, R_NEXT, R_PAGE, R_LESS, R_MORE, R_WIDTH, R_WHOLE, R_FIND, R_UP, R_DOWN, R_BAR, R_TEXT, R_ENTER, R_LINK = 32, R_TITLE = 1024 };
int barH() { return F * 2 + 4 * U; }
int rowH() { return F * 7 / 4; }
int barW() { return F * 3 / 4; }
Rect partRect(const Rect& c, int part) {
    const int h = F * 3 / 2, y = c.y + (barH() - h) / 2, g = F / 3;
    const int at[] = {0, g, g * 2 + h, g * 2 + h * 2, g * 3 + h * 3, 0, 0, 0, 0};
    const int page = F * 4, rest = at[4] + page + F * 4;
    switch (part) {
        case R_LIST: return {c.x + at[1], y, h, h};
        case R_BEFORE: return {c.x + at[2], y, h, h};
        case R_NEXT: return {c.x + at[3], y, h, h};
        case R_PAGE: return {c.x + at[4], y, page, h};
        case R_LESS: return {c.x + rest, y, h, h};
        case R_MORE: return {c.x + rest + h + F * 3, y, h, h};
        case R_WIDTH: return c.w > F * 46 ? Rect{c.x + rest + h * 2 + F * 7 / 2, y, F * 5, h} : Rect{0, 0, 0, 0};
        case R_WHOLE: return c.w > F * 46 ? Rect{c.x + rest + h * 2 + F * 9, y, F * 11 / 2, h} : Rect{0, 0, 0, 0};
        case R_FIND: return c.w > F * 34 ? Rect{c.x + c.w - g * 3 - h * 2 - F * 9, y, F * 9, h} : Rect{0, 0, 0, 0};
        case R_UP: return c.w > F * 34 ? Rect{c.x + c.w - g - h * 2, y, h, h} : Rect{0, 0, 0, 0};
        case R_DOWN: return c.w > F * 34 ? Rect{c.x + c.w - g - h, y, h, h} : Rect{0, 0, 0, 0};
        case R_ENTER: return {c.x + c.w / 2 - F * 8, c.y + c.h / 2, F * 16, F * 2};
        case R_BAR: return {c.x + c.w - barW(), c.y + barH(), barW(), c.h - barH()};
        default: return {0, 0, 0, 0};
    }
}
Rect listRect(const Rect& c) { return {c.x, c.y + barH(), g_list && g_titleCount ? least(F * 15, c.w / 3) : 0, c.h - barH()}; }
int gap() { return F * 2 / 3; }
void keepIn() {
    const int64_t end = g_pages ? g_top[g_pages] - g_view.h : 0;
    if (g_y > end) g_y = end;
    if (g_y < 0) g_y = 0;
    if (g_x > g_widest - g_view.w) g_x = g_widest - g_view.w;
    if (g_x < 0) g_x = 0;
}
void rescale(int scale) { // what is in the upper third stays where it is
    if (scale < 200) scale = 200;
    if (scale > 9000 * U) scale = 9000 * U;
    // a page may not become a picture of more than 24 million dots
    int64_t area = 1;
    for (int i = 0; i < g_pages; i++) { const int64_t a = static_cast<int64_t>(g_size[i * 2]) * g_size[i * 2 + 1] / 256; if (a > area) area = a; }
    while (scale > 64 && area * scale / 1024 * scale / 1024 > 24000000) scale = scale * 15 / 16;
    if (scale == g_scale) return;
    const int page = g_scale ? pageNow() : 0;
    const int64_t in = g_scale ? g_y + g_view.h / 3 - g_top[page] : 0;
    const int was = g_scale, wideWas = g_widest;
    g_scale = scale;
    int64_t y = gap();
    g_widest = 0;
    for (int i = 0; i < g_pages; i++) { g_top[i] = y; y += high(i) + gap(); if (wide(i) + 2 * gap() > g_widest) g_widest = wide(i) + 2 * gap(); }
    g_top[g_pages] = y;
    g_y = was ? g_top[page] + in * scale / was - g_view.h / 3 : 0;
    g_x = wideWas ? static_cast<int>(static_cast<int64_t>(g_x + g_view.w / 2) * g_widest / wideWas) - g_view.w / 2 : 0;
    keepIn();
    wake();
}
void layout(const Rect& c) {
    const Rect l = listRect(c), v = {l.x + l.w, c.y + barH(), c.w - l.w - barW(), c.h - barH()};
    const bool other = v.w != g_view.w || v.h != g_view.h;
    g_view = v;
    if (g_stage != READY) return;
    if (!g_scale) { g_fit = 1; g_y = 0; g_x = 0; }
    if (g_fit && (other || !g_scale)) {
        const int p = g_scale ? pageNow() : 0;
        int w = g_size[p * 2];
        if (g_fit == 1) for (int i = 0; i < g_pages && i < 2000; i++) if (g_size[i * 2] > w && g_size[i * 2] < w * 5 / 4) w = g_size[i * 2]; // one odd sheet does not make all the others small
        int s = static_cast<int>(static_cast<int64_t>(v.w - 2 * gap()) * 16 * 1024 / w);
        if (g_fit == 1 && s > 2400 * U) s = 2400 * U;   // a wide window does not make giant letters
        if (g_fit == 2) s = least(s, static_cast<int>(static_cast<int64_t>(v.h - 2 * gap()) * 16 * 1024 / g_size[p * 2 + 1]));
        rescale(s);
    }
    keepIn();
    if (wantedPage() >= 0) wake();
}
void fitTo(int how) { g_fit = how; const int p = pageNow(); g_view.w = 0; (void)p; }
void zoom(int by) { // in steps
    static const int STEP[] = {25, 33, 50, 67, 75, 90, 100, 110, 125, 150, 175, 200, 250, 300, 400, 500, 600};
    const int one = 1024 * 4 / 3 * U, now = g_scale * 100 / one;
    int want = by ? now : 100;
    if (by > 0) { for (int s : STEP) if (s > now + 2) { want = s; break; } }
    else if (by < 0) for (int s : STEP) if (s < now - 2) want = s;
    g_fit = 0;
    if (g_stage == READY) rescale(want * one / 100 + 1);
}
int pageX(int page) { const int w = wide(page); return g_view.x + (g_widest <= g_view.w ? (g_view.w - w) / 2 : (g_widest - w) / 2 - g_x); }
int pageY(int page) { return static_cast<int>(g_view.y + g_top[page] - g_y); }
void goPage(int page) { if (!g_pages) return; page = page < 0 ? 0 : page >= g_pages ? g_pages - 1 : page; g_y = g_top[page] - gap(); keepIn(); wake(); }
Rect charRect(int page, const PdfChar& c) { // on the screen
    const int64_t w = wide(page), h = high(page), pw = g_size[page * 2], ph = g_size[page * 2 + 1];
    const int x0 = static_cast<int>(c.x * w / pw), y0 = static_cast<int>(c.y * h / ph), x1 = static_cast<int>((c.x + c.w) * w / pw), y1 = static_cast<int>((c.y + c.h) * h / ph);
    return {pageX(page) + x0, pageY(page) + y0, most(x1 - x0, 1), most(y1 - y0, 1)};
}
void mark(const Sheet& s, int from, int to, uint32_t rgb, int alpha) { // the letters [from, to), as one strip for each line
    for (int i = from; i < to && i < s.chars;) {
        Rect r = charRect(s.page, s.c[i]);
        int j = i + 1;
        for (; j < to && j < s.chars && !newLine(s.c[j - 1], s.c[j]) && s.c[j].x + s.c[j].w / 2 >= s.c[j - 1].x; j++) r = around(r, charRect(s.page, s.c[j]));
        const Rect& v = g_view;
        const int x0 = most(r.x, v.x), y0 = most(r.y, v.y), x1 = least(r.x + r.w, v.x + v.w), y1 = least(r.y + r.h, v.y + v.h);
        if (x1 > x0 && y1 > y0) box(x0, y0, x1 - x0, y1 - y0, 0, rgb, 0, alpha);
        i = j;
    }
}
void showSheet(const Sheet* s, int page) {
    const int x = pageX(page), y = pageY(page), w = wide(page), h = high(page);
    const Rect& v = g_view;
    const int x0 = most(x, v.x), y0 = most(y, v.y), x1 = least(x + w, v.x + v.w), y1 = least(y + h, v.y + v.h);
    if (x1 <= x0 || y1 <= y0) return;
    if (!s) { V->fill(x0, y0, x1 - x0, y1 - y0, WHITE); if (y1 - y0 > F * 3) center("...", (x0 + x1) / 2, (y0 + y1) / 2, 0x909090, LARGE); return; }
    if (s->w == w && s->h == h) { V->blit(x0, y0, x1 - x0, y1 - y0, s->px + static_cast<size_t>(y0 - y) * static_cast<size_t>(s->w) + static_cast<size_t>(x0 - x), s->w); return; }
    static uint32_t row[8192];          // of another size, until the right one is ready
    const int n = least(x1 - x0, 8192), dirty0 = most(y0, V->clipped().y), dirty1 = least(y1, V->clipped().y + V->clipped().h);
    for (int yy = dirty0; yy < dirty1; yy++) {
        const uint32_t* from = s->px + static_cast<size_t>(static_cast<int64_t>(yy - y) * s->h / h) * static_cast<size_t>(s->w);
        const int64_t step = (static_cast<int64_t>(s->w) << 16) / w;
        int64_t at = step * (x0 - x);
        for (int i = 0; i < n; i++, at += step) row[i] = from[at >> 16];
        V->blit(x0, yy, n, 1, row, n);
    }
}
void field(const Rect& r, const char* t, bool here, const char* hint, bool stars = false) {
    box(r, 8 * U, here ? ACCENT : EDGE);
    box(r.x + U, r.y + U, r.w - 2 * U, r.h - 2 * U, 7 * U, FIELD);
    char dots[sizeof(g_typed)];
    if (stars) { size_t n = strlen(t); memset(dots, '*', n); dots[n] = '\0'; t = dots; }
    const int x = r.x + F / 2, room = r.w - F, base = baseIn(r.y, r.h);
    while (*t && width(t) > room) t++;
    if (!*t && !here) { say(x, base, hint, FAINT, r.x + r.w - F / 4); return; }
    if (here && g_all && *t) box(x - U, r.y + F / 5, width(t) + 2 * U, r.h - F * 2 / 5, 2 * U, PICK);
    const int end = say(x, base, t, here && g_all ? WHITE : STRONG, r.x + r.w - F / 4);
    if (here) V->fill(end + U, r.y + F / 4, U, r.h - F / 2, ACCENT);
}
void button(const Rect& r, bool hot, bool on = false) { if (r.w && (hot || on)) box(r, 8 * U, on ? PICK : HOT); }
void arrow(const Rect& r, int dy, int dx, uint32_t rgb) {
    const int s = F / 4, cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    for (int i = -s; i <= s; i++) { const int k = i < 0 ? -i : i; V->fill(cx + (dx ? dx * (s / 2 - k) : i), cy + (dy ? dy * (s / 2 - k) : i), 2 * U, 2 * U, rgb); }
}
const PdfLink* linkAt(int x, int y, int* index = nullptr) {
    if (g_stage != READY || !inside(g_view, x, y)) return nullptr;
    const int p = pageAt(y - g_view.y + g_y);
    const Sheet* s = sheetOf(p);
    if (!s) return nullptr;
    for (int i = 0; i < s->links; i++) { const PdfLink& l = s->l[i]; const PdfChar c = {0, l.x, l.y, l.w, l.h}; if (inside(charRect(p, c), x, y)) { if (index) *index = i; return &l; } }
    return nullptr;
}
bool markAt(int x, int y, Mark* m) { // the letter nearest to a place
    if (g_stage != READY || !g_pages) return false;
    const int p = pageAt(y - g_view.y + g_y);
    const Sheet* s = sheetOf(p);
    if (!s || !s->chars) return false;
    int best = -1;
    int64_t far = 0;
    for (int i = 0; i < s->chars; i++) {
        const Rect r = charRect(p, s->c[i]);
        const int64_t dx = x < r.x ? r.x - x : x >= r.x + r.w ? x - r.x - r.w + 1 : 0, dy = y < r.y ? r.y - y : y >= r.y + r.h ? y - r.y - r.h + 1 : 0, d = dx + dy * 8;
        if (best < 0 || d < far) { best = i; far = d; }
    }
    *m = {p, best};
    return true;
}
void seek(int by) { // the next place, or a search for it
    if (g_stage != READY || !g_find[0]) return;
    if (g_hits && g_hitNow + by >= 0 && g_hitNow + by < g_hits) { g_hitNow += by; g_changed = true; return; }
    g_findBy = by;
    g_findFrom = g_hits && g_hitPage >= 0 ? (g_hitPage + by + g_pages) % g_pages : pageNow();
    copyText(g_said, sizeof(g_said), "Looking for it");
    order(J_FIND);
}
void showHit() { // into view
    static int page = -1, at = -1;
    if (!g_hits || g_hitPage < 0 || g_hitPage >= g_pages) { page = -1; return; }
    if (page == g_hitPage && at == g_hit[g_hitNow].from) return;
    const Sheet* s = sheetOf(g_hitPage);
    if (!s || !g_scale) { const int a = pageAt(g_y), b = pageAt(g_y + g_view.h); if (g_hitPage < a || g_hitPage > b) goPage(g_hitPage); return; }
    page = g_hitPage; at = g_hit[g_hitNow].from;
    if (at >= s->chars) return;
    const Rect r = charRect(page, s->c[at]);
    if (r.y < g_view.y + F || r.y + r.h > g_view.y + g_view.h - F) g_y += r.y - g_view.y - g_view.h / 3;
    if (r.x < g_view.x || r.x + r.w > g_view.x + g_view.w) g_x += r.x - g_view.x - g_view.w / 3;
    keepIn();
    wake();
}
void enter() {
    const Typing t = g_typing;
    if (t == T_PAGE) { int n = 0; for (const char* p = g_typed; *p >= '0' && *p <= '9' && n < 1000000; p++) n = n * 10 + *p - '0'; g_typing = T_NONE; if (n) goPage(n - 1); }
    else if (t == T_WORD) { copyText(g_word, sizeof(g_word), g_typed); memset(g_typed, 0, sizeof(g_typed)); copyText(g_why, sizeof(g_why), "Opening"); order(J_OPEN); }
    else if (t == T_FIND) {
        const bool same = g_hits && strcmp(g_find, g_typed) == 0;
        copyText(g_find, sizeof(g_find), g_typed);
        g_all = false;
        if (!same) { g_hits = 0; g_hitPage = -1; g_said[0] = '\0'; }
        seek(keyShift() ? -1 : 1);
    }
}
void type(Typing t) {
    g_typing = t;
    g_all = true;
    if (t == T_PAGE) formatText(g_typed, sizeof(g_typed), "%d", pageNow() + 1); else if (t == T_FIND) copyText(g_typed, sizeof(g_typed), g_find); else g_typed[0] = '\0';
}
void toBar(const Rect& c, int y) { const Rect b = partRect(c, R_BAR); if (g_pages && b.h > 0) { g_y = g_top[g_pages] * (y - b.y) / b.h - g_view.h / 2; keepIn(); wake(); } }
}

void readerOpen(const char* path) {
    copyText(g_path, sizeof(g_path), path);
    memset(g_word, 0, sizeof(g_word));
    g_stage = OPENING; g_typing = T_NONE; g_hits = 0; g_hitPage = -1; g_marked = false; g_find[0] = g_said[0] = '\0'; g_listTop = 0; g_list = false;
    g_job = J_OPEN;
    if (g_task) wake(); else if (!(g_task = taskStart(readerTask, nullptr, "reader", 768u << 10))) { g_job = J_NONE; failed("Not enough memory"); }
}
void readerClosed() { memset(g_typed, 0, sizeof(g_typed)); g_typing = T_NONE; if (g_task) order(J_CLOSE); }
bool readerNews() { const bool c = g_changed; g_changed = false; return c; }
void readerDraw(const Rect& c, int hot) {
    layout(c);
    showHit();
    // The bar.
    V->fill(c.x, c.y, c.w, barH(), TITLE);
    V->fill(c.x, c.y + barH() - U, c.w, U, LINE);
    const bool ready = g_stage == READY;
    const uint32_t ink = ready ? TEXT : FAINT;
    Rect r = partRect(c, R_LIST);
    const bool lists = ready && g_titleCount;
    button(r, lists && hot == R_LIST, lists && g_list);
    for (int i = 0; i < 3; i++) V->fill(r.x + F * 2 / 5, r.y + F / 2 + i * F / 4, r.w - F * 4 / 5, 2 * U, lists ? g_list ? WHITE : TEXT : FAINT);
    r = partRect(c, R_BEFORE); button(r, ready && hot == R_BEFORE); arrow(r, -1, 0, ink);
    r = partRect(c, R_NEXT); button(r, ready && hot == R_NEXT); arrow(r, 1, 0, ink);
    char t[64];
    if (ready) {
        formatText(t, sizeof(t), "%d", pageNow() + 1);
        r = partRect(c, R_PAGE);
        field(r, g_typing == T_PAGE ? g_typed : t, g_typing == T_PAGE, "");
        formatText(t, sizeof(t), "of %d", g_pages);
        say(r.x + r.w + F / 2, baseIn(r.y, r.h), t, SOFT);
        r = partRect(c, R_LESS); button(r, hot == R_LESS); V->fill(r.x + F / 2, r.y + r.h / 2 - U, r.w - F, 2 * U, TEXT);
        formatText(t, sizeof(t), "%d %%", g_scale * 100 / (1024 * 4 / 3 * U));
        const Rect m = partRect(c, R_MORE);
        center(t, (r.x + r.w + m.x) / 2, baseIn(r.y, r.h), SOFT);
        button(m, hot == R_MORE); V->fill(m.x + F / 2, m.y + m.h / 2 - U, m.w - F, 2 * U, TEXT); V->fill(m.x + m.w / 2 - U, m.y + F / 2, 2 * U, m.h - F, TEXT);
        static const char* const FIT[2] = {"Fit width", "Whole page"};
        for (int k = 0; k < 2; k++) { r = partRect(c, R_WIDTH + k); if (!r.w) continue; button(r, hot == R_WIDTH + k, g_fit == k + 1); center(FIT[k], r.x + r.w / 2, baseIn(r.y, r.h), g_fit == k + 1 ? WHITE : TEXT); }
        r = partRect(c, R_FIND);
        if (r.w) {
            field(r, g_typing == T_FIND ? g_typed : g_find, g_typing == T_FIND, "Search");
            r = partRect(c, R_UP); button(r, hot == R_UP); arrow(r, -1, 0, g_find[0] ? TEXT : FAINT);
            r = partRect(c, R_DOWN); button(r, hot == R_DOWN); arrow(r, 1, 0, g_find[0] ? TEXT : FAINT);
        }
    }
    // The contents.
    const Rect l = listRect(c);
    if (l.w && ready) {
        V->fill(l.x, l.y, l.w, l.h, SIDE);
        const int rows = l.h / rowH(), now = pageNow();
        static int was = -1;
        int here = -1;
        for (int i = 0; i < g_titleCount; i++) if (g_titles[i].page >= 0 && g_titles[i].page <= now) here = i;
        if (here != was && here >= 0 && (here < g_listTop || here >= g_listTop + rows)) g_listTop = here - rows / 3; // it comes along
        was = here;
        if (g_listTop > g_titleCount - rows) g_listTop = g_titleCount - rows;
        if (g_listTop < 0) g_listTop = 0;
        for (int i = 0; i <= rows && g_listTop + i < g_titleCount; i++) {
            const PdfTitle& q = g_titles[g_listTop + i];
            const Rect k = {l.x + F / 4, l.y + i * rowH(), l.w - F / 2, rowH()};
            if (k.y + k.h > l.y + l.h) break;
            if (g_listTop + i == here) box(k, 8 * U, PICK); else if (hot == R_TITLE + i) box(k, 8 * U, HOT);
            const int in = F / 2 + least(q.level, 6) * F * 2 / 3;
            sayIn(k.x + in, baseIn(k.y, k.h), q.text, g_listTop + i == here ? WHITE : TEXT, k.w - in - F / 3);
        }
        V->fill(l.x + l.w - U, l.y, U, l.h, LINE);
    }
    // The pages.
    const Rect& v = g_view;
    V->fill(v.x, v.y, v.w + barW(), v.h, g_dark ? mix(SIDE, 0, 60) : mix(SIDE, 0, 24));
    if (!ready) {
        const int cx = c.x + c.w / 2, y = c.y + c.h / 2;
        if (g_stage == WORD) {
            glyph(G_SHIELD, cx - F, y - F * 6, F * 2, ACCENT);
            center("This document is locked", cx, y - F * 2, STRONG, LARGE);
            field(partRect(c, R_ENTER), g_typed, g_typing == T_WORD, "Password", true);
            center(g_job == J_OPEN ? "Opening" : g_why[0] ? g_why : "Type its password and press Enter", cx, y + F * 7 / 2, g_why[0] && g_job != J_OPEN ? RED : SOFT);
        } else if (g_stage == FAILED) { center("This document cannot be shown", cx, y - F, STRONG, LARGE); center(g_why, cx, y + F, SOFT); }
        else center("Opening", cx, y, SOFT);
        return;
    }
    const int a = pageAt(g_y), b = pageAt(g_y + v.h);
    Mark from = g_from, to = g_to;
    if (to.page < from.page || (to.page == from.page && to.at < from.at)) { from = g_to; to = g_from; }
    int missing = 0;
    for (int p = a; p <= b; p++) {
        const Sheet* s = sheetOf(p);
        showSheet(s, p);
        if (!s) continue;
        missing += s->missing;
        if (g_hitPage == p) for (int i = 0; i < g_hits; i++) mark(*s, g_hit[i].from, g_hit[i].to, i == g_hitNow ? 0xFF8C1A : 0xFFD84D, 110);
        if (g_marked && p >= from.page && p <= to.page) mark(*s, p == from.page ? from.at : 0, p == to.page ? to.at + 1 : s->chars, ACCENT, 90);
    }
    if (g_top[g_pages] > v.h) {
        const Rect bar = partRect(c, R_BAR);
        int h = static_cast<int>(static_cast<int64_t>(bar.h) * v.h / g_top[g_pages]);
        if (h < F * 3 / 2) h = F * 3 / 2;
        const int y = static_cast<int>(static_cast<int64_t>(bar.h - h) * g_y / most(static_cast<int>(least(static_cast<int>((g_top[g_pages] - v.h) >> 4), 0x7FFFFFFF)), 1) >> 4);
        box(bar.x + U, bar.y + y, bar.w - 2 * U, h, 2 * U, hot == R_BAR || g_drag == 2 ? SOFT : KNOB);
    }
    // A line at the bottom, when there is something to tell.
    const Sheet* s = hot >= R_LINK && hot < R_TITLE ? sheetOf(pageAt(g_mouseWas - v.y + g_y)) : nullptr;
    char say1[200] = "";
    if (s && hot - R_LINK < s->links) { const PdfLink& k = s->l[hot - R_LINK]; if (k.url) copyText(say1, sizeof(say1), k.url); else if (k.page >= 0) formatText(say1, sizeof(say1), "To page %d", k.page + 1); }
    else if (g_said[0]) copyText(say1, sizeof(say1), g_said);
    else if (g_hits) formatText(say1, sizeof(say1), "%d of %d on page %d", g_hitNow + 1, g_hits, g_hitPage + 1);
    else if (missing) copyText(say1, sizeof(say1), "A picture here is in a format that cannot be shown yet (a rare kind of JBIG2 or JPEG 2000)");
    if (say1[0]) {
        const int w = least(width(say1) + F * 3 / 2, v.w - F), h = F * 7 / 4;
        const Rect k = {v.x + F / 2, v.y + v.h - h - F / 2, w, h};
        panel(k, 9 * U, PANEL);
        sayIn(k.x + F * 3 / 4, baseIn(k.y, k.h), say1, TEXT, k.w - F * 3 / 2);
    }
}
int readerAt(const Rect& c, int x, int y) {
    if (g_stage == WORD) return inside(partRect(c, R_ENTER), x, y) ? R_ENTER : 0;
    if (g_stage != READY) return 0;
    if (y < c.y + barH()) { for (int i = R_LIST; i <= R_DOWN; i++) { const Rect r = partRect(c, i); if (r.w && inside(r, x, y)) return i; } return 0; }
    const Rect l = listRect(c);
    if (inside(l, x, y)) { const int i = (y - l.y) / rowH(); return g_listTop + i < g_titleCount && i < 2000 ? R_TITLE + i : 0; }
    if (inside(partRect(c, R_BAR), x, y)) return R_BAR;
    g_mouseWas = y;
    int i = 0;
    if (linkAt(x, y, &i) && i < R_TITLE - R_LINK) return R_LINK + i;
    return 0;
}
void readerPress(const Rect& c, int x, int y) {
    const int what = readerAt(c, x, y);
    g_drag = 0;
    if (g_typing != T_WORD && what != R_PAGE && what != R_FIND) g_typing = T_NONE;
    if (g_stage != READY) return;
    if (what >= R_TITLE) { const int i = g_listTop + what - R_TITLE; if (i < g_titleCount && g_titles[i].page >= 0) goPage(g_titles[i].page); return; }
    if (what >= R_LINK) {
        const PdfLink* l = linkAt(x, y);
        if (!l) return;
        if (l->page >= 0) goPage(l->page);
        else if (l->url && (startsWith(l->url, "https://") || startsWith(l->url, "http://"))) openWeb(l->url);
        else deskSay("Links of this kind are not opened");
        return;
    }
    switch (what) {
        case R_LIST: if (g_titleCount) { g_list = !g_list; } break;
        case R_BEFORE: goPage(pageNow() - 1); break;
        case R_NEXT: goPage(pageNow() + 1); break;
        case R_PAGE: type(T_PAGE); break;
        case R_LESS: zoom(-1); break;
        case R_MORE: zoom(1); break;
        case R_WIDTH: case R_WHOLE: fitTo(what == R_WIDTH ? 1 : 2); break;
        case R_FIND: type(T_FIND); break;
        case R_UP: seek(-1); break;
        case R_DOWN: seek(1); break;
        case R_BAR: g_drag = 2; toBar(c, y); break;
        default: {
            if (!inside(g_view, x, y)) break;
            const uint32_t ms = timerMillis();
            g_clicks = ms - g_clickMs < 450 ? g_clicks + 1 : 1;
            g_clickMs = ms;
            g_marked = false;
            Mark m;
            if (!markAt(x, y, &m)) break;
            g_from = g_to = m;
            g_drag = 1;
            const Sheet* s = sheetOf(m.page);
            if (g_clicks < 2 || !s) break;
            // twice: the word; three times: the line
            auto joined = [&](int a, int b) { return !newLine(s->c[a], s->c[b]) && (g_clicks > 2 || (!newWord(s->c[a], s->c[b]) && s->c[a].c > ' ' && s->c[b].c > ' ')); };
            while (g_from.at > 0 && joined(g_from.at - 1, g_from.at)) g_from.at--;
            while (g_to.at + 1 < s->chars && joined(g_to.at, g_to.at + 1)) g_to.at++;
            g_marked = true;
            g_drag = 0;
        }
    }
}
void readerDrag(const Rect& c, int x, int y) {
    if (g_drag == 2) { toBar(c, y); return; }
    if (g_drag != 1) return;
    if (y < g_view.y + F / 2) { g_y -= F; keepIn(); wake(); } else if (y > g_view.y + g_view.h - F / 2) { g_y += F; keepIn(); wake(); }
    Mark m;
    if (markAt(x, y, &m)) { g_to = m; g_marked = true; }
}
void readerWheel(int by, int x) {
    if (keyCtrl()) { zoom(by); return; }
    if (g_list && g_titleCount && x < g_view.x) { g_listTop -= by * 3; return; }
    g_y -= by * F * 4;
    if (g_stage == READY) { keepIn(); wake(); }
}
void readerKey(char k) {
    const uint8_t u = static_cast<uint8_t>(k);
    if (g_typing) {
        const size_t n = strlen(g_typed);
        if (k == '\n') { enter(); return; }
        if (k == 27) { if (g_typing != T_WORD) { g_typing = T_NONE; g_hits = 0; g_hitPage = -1; g_said[0] = '\0'; } return; }
        if (k == '\b') { if (g_all) g_typed[0] = '\0'; else if (n) { size_t e = n - 1; while (e && (static_cast<uint8_t>(g_typed[e]) & 0xC0) == 0x80) e--; g_typed[e] = '\0'; } g_all = false; return; }
        if (u == KEY_CTRL + 22) { if (g_all) g_typed[0] = '\0'; g_all = false; size_t e = strlen(g_typed); for (const char* p = clipText(); static_cast<uint8_t>(*p) >= ' ' && e + 1 < sizeof(g_typed); p++) { g_typed[e++] = *p; g_typed[e] = '\0'; } return; }
        if (u >= ' ' && u < 0x7F) { if (g_all) g_typed[0] = '\0'; g_all = false; const size_t e = strlen(g_typed); if (e + 1 < sizeof(g_typed)) { g_typed[e] = k; g_typed[e + 1] = '\0'; } return; }
        if (g_typing == T_WORD) return;
        if (u != KEY_CTRL + 6 && u != KEY_CTRL + 7) g_typing = T_NONE;
    }
    if (g_stage != READY) return;
    const int page = g_view.h - F * 2;
    if (k == KEY_DOWN) g_y += F * 3; else if (k == KEY_UP) g_y -= F * 3;
    else if (k == KEY_PGDN || k == ' ') g_y += page; else if (k == KEY_PGUP) g_y -= page;
    else if (k == KEY_HOME) g_y = 0; else if (k == KEY_END) g_y = g_top[g_pages];
    else if (k == KEY_LEFT) { if (g_widest > g_view.w) g_x -= F * 3; else goPage(pageNow() - 1); }
    else if (k == KEY_RIGHT) { if (g_widest > g_view.w) g_x += F * 3; else goPage(pageNow() + 1); }
    else if (u == KEY_BIGGER || k == '+') zoom(1); else if (u == KEY_SMALLER || k == '-') zoom(-1); else if (u == KEY_USUAL || k == '0') zoom(0);
    else if (u == KEY_CTRL + 6) type(T_FIND); else if (u == KEY_CTRL + 7) type(T_PAGE);
    else if (u == KEY_CTRL + 1) { g_from = {0, 0}; g_to = {g_pages - 1, 0x7FFFFFF0}; g_marked = true; }
    else if (u == KEY_CTRL + 3) { if (g_marked) order(J_COPY); }
    else if (k == '\n' && g_find[0]) seek(keyShift() ? -1 : 1);
    else if (k == 27) { g_marked = false; g_hits = 0; g_hitPage = -1; g_said[0] = '\0'; }
    keepIn();
    wake();
}
}
