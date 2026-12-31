#include <ui.hpp>
#include <desktop.hpp>
#include <filesystem.hpp>
#include <interrupts.hpp>
#include <page.hpp>
#include <player.hpp>
#include <sound.hpp>
#include <string.hpp>
#include <task.hpp>
#include <text.hpp>

// The window that plays music and films. The playing itself is player.cpp, the same as in
// web pages; a task of its own keeps it going, so that music goes on behind other windows.
// Nothing in player.cpp waits, so both the task and the window may call it.

bool deskFull();                        // desktop.cpp

namespace ui {
namespace {
Folder* g_folder;                       // where the file is: what comes before and after it
int g_at = -1;                          // of its items, the one that plays
char g_path[1024], g_name[256];
bool g_film, g_list, g_once, g_again;   // film: with a picture; once: stop after this one; again: this one for ever
bool g_showing;                         // the window is open
volatile bool g_load, g_close;          // for the task
Task* g_task;
Player* g_p;
Buffer g_file;
char g_why[96];
TuneTags g_tags;
Picture32 *g_cover, *g_small;           // as in the file; as on the screen
int g_scroll, g_drag;                   // drag: 1 the place in the piece, 2 how loud
int g_rows;
bool g_fresh;                           // another piece: show its line in the list
int64_t g_told = -1;                    // the time that the window shows
uint32_t g_movedMs;                     // the pointer or a key; the controls in full screen go a while later
bool g_hidden;
bool g_changed;
bool g_byItself;                         // it went on to this one without being asked

bool plays(const Item& i) { return !i.dir && i.icon == (g_film ? I_FILM : I_SOUND); }
int beside(int from, int by) { // the next one of its kind, -1: none
    if (!g_folder) return -1;
    for (int i = from + by; i >= 0 && i < g_folder->count; i += by) if (plays(g_folder->item[i])) return i;
    return -1;
}
int countAll() { int n = 0; if (g_folder) for (int i = 0; i < g_folder->count; i++) n += plays(g_folder->item[i]); return n; }
int nth(int n) { int i = beside(-1, 1); while (n-- > 0 && i >= 0) i = beside(i, 1); return i; }
int placeOf(int at) { int n = 0; for (int i = beside(-1, 1); i >= 0 && i != at; i = beside(i, 1)) n++; return n; }
void wake() { if (g_task && g_task->state == TASK_STOPPED) g_task->state = TASK_READY; }
void plain(char* out, size_t n, const char* name) { // without its ending
    copyText(out, n, name);
    for (size_t i = strlen(out); i > 1; i--) if (out[i - 1] == '.') { out[i - 1] = '\0'; break; }
}
void take(int at) {
    if (at < 0 || !g_folder) return;
    g_at = at;
    copyText(g_name, sizeof(g_name), g_folder->item[at].name);
    formatText(g_path, sizeof(g_path), "%s%s%s", g_folder->path, strcmp(g_folder->path, "/") ? "/" : "", g_name);
    g_load = true; g_fresh = true; g_changed = true; g_byItself = false;
    wake();
}
void letGo() {
    playerFree(g_p);
    g_file.release();
    freeImage(g_cover); freeImage(g_small);
    memset(static_cast<void*>(&g_tags), 0, sizeof(g_tags));
    g_why[0] = '\0';
}
void load() {
    letGo();
    g_file.limit = bigLimit();
    g_changed = true;
    char path[sizeof(g_path)];
    copyText(path, sizeof(path), g_path);
    const char* why = fileRead(path, g_file); // may wait for a stick
    if (g_load || g_close) return;
    if (why) { copyText(g_why, sizeof(g_why), why); g_file.release(); return; }
    const uint8_t* d = reinterpret_cast<const uint8_t*>(g_file.text());
    tuneTags(d, g_file.len, &g_tags);
    if (g_tags.coverLen && g_tags.coverLen < 32u << 20) { const char* no; g_cover = decodeImage(d + g_tags.cover, g_tags.coverLen, &no); }
    Player* p = playerNew(nullptr);
    if (!p) { copyText(g_why, sizeof(g_why), "Not enough memory"); return; }
    playerFile(*p, d, g_file.len, true);
    playerPlay(*p);
    g_p = p;
    g_changed = true;
}
void jukeTask(void*) {
    while (!g_close) {
        if (g_load) { g_load = false; load(); continue; }
        if (g_p) {
            Player& p = *g_p;
            const uint32_t began = timerMillis();
            while (playerWork(p, timerMillis()) && timerMillis() - began < 12) {}
            p.eventCount = 0;
            if (p.problem && !g_why[0]) { copyText(g_why, sizeof(g_why), p.problem); g_changed = true; if (const int next = g_byItself ? beside(g_at, 1) : -1; next >= 0) { take(next); g_byItself = true; } }
            if (p.ended && !g_once) { // on with the next one
                if (g_again) { playerSeek(p, 0); playerPlay(p); }
                else { const int next = g_film ? -1 : beside(g_at, 1); if (next >= 0) { take(next); g_byItself = true; } else { g_once = true; g_changed = true; } }
            }
        }
        if (g_p && !g_p->problem && (!g_p->paused || g_p->seeking || g_p->ready < 2)) cpuRelax(); else if (!g_load && !g_close) taskStopSelf();
    }
    letGo();
    if (g_folder) folderClose(g_folder);
    g_folder = nullptr;
    g_at = -1;
    g_close = false;
    g_task = nullptr;
}

// ---------------------------------------------------------------------------
// The window
// ---------------------------------------------------------------------------
enum Part { J_BEFORE = 1, J_PLAY, J_NEXT, J_TIME, J_MUTE, J_LOUD, J_AGAIN, J_LIST, J_FULL, J_PICTURE, J_ROW = 64 };
int barH() { return F * 7 / 2; }
int rowH() { return F * 2; }
bool covers() { return deskFull() && g_film; } // the controls lie on the picture
Rect barRect(const Rect& c) { return {c.x, c.y + c.h - barH(), c.w, barH()}; }
int listW(const Rect& c) { return g_list && !covers() ? (c.w / 3 < F * 20 ? c.w / 3 : F * 20) : 0; }
Rect stageRect(const Rect& c) { return {c.x, c.y, c.w - listW(c), covers() ? c.h : c.h - barH()}; }
Rect partRect(const Rect& c, int part) {
    const Rect b = barRect(c);
    const int s = F * 2, y = b.y + (b.h - s) / 2, g = F / 2, left = b.x + F * 3 / 4, right = b.x + b.w - F * 3 / 4;
    const int loud = b.w > F * 44 ? F * 6 : 0, from = left + 3 * s + 2 * g + F * 5, to = right - 4 * s - loud - g * 2 - F * 5;
    switch (part) {
        case J_BEFORE: return {left, y, s, s};
        case J_PLAY: return {left + s + g, y, s, s};
        case J_NEXT: return {left + 2 * (s + g), y, s, s};
        case J_TIME: return {from, y, to > from ? to - from : 0, s};
        case J_MUTE: return {right - 4 * s - loud - g, y, s, s};
        case J_LOUD: return {right - 3 * s - loud - g, y, loud, s};
        case J_AGAIN: return {right - 3 * s, y, s, s};
        case J_LIST: return {right - 2 * s, y, s, s};
        case J_FULL: return {right - s, y, s, s};
        default: return {0, 0, 0, 0};
    }
}
void timeText(char* out, size_t n, int64_t t) {
    const int s = static_cast<int>(t / 1000000);
    if (s >= 3600) formatText(out, n, "%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60); else formatText(out, n, "%d:%02d", s / 60, s % 60);
}
void slider(const Rect& r, int64_t at, int64_t of, bool hot) {
    if (r.w <= 0) return;
    const int y = r.y + r.h / 2, w = of > 0 ? static_cast<int>(at * r.w / of) : 0, h = 2 * U;
    box(r.x, y - h, r.w, 2 * h, h, KNOB);
    if (w > 0) box(r.x, y - h, w, 2 * h, h, ACCENT);
    if (hot && of > 0) { const int k = 5 * U; box(r.x + w - k, y - k, 2 * k, 2 * k, k, WHITE); }
}
void sign(const Rect& r, Icon what, bool hot, uint32_t rgb) {
    if (hot) box(r, 9 * U, HOT);
    const int s = r.h * 5 / 9;
    glyph(what, r.x + (r.w - s) / 2, r.y + (r.h - s) / 2, s, rgb);
}
void toPlace(const Rect& c, int x) { const Rect r = partRect(c, J_TIME); if (g_p && g_p->duration > 0 && g_p->duration != FOREVER && r.w > 0) { int k = x - r.x; k = k < 0 ? 0 : k > r.w ? r.w : k; playerSeek(*g_p, g_p->duration / r.w * k); wake(); } }
void toLoud(const Rect& c, int x) { const Rect r = partRect(c, J_LOUD); if (r.w > 0) { int k = (x - r.x) * 100 / r.w; soundVolume(k < 0 ? 0 : k > 100 ? 100 : k, false); } }
void playOrPause() { if (!g_p || g_p->problem) return; if (g_p->paused) { g_once = false; playerPlay(*g_p); } else playerPause(*g_p); wake(); }
void step(int by) { // back goes to the start first
    if (by < 0 && g_p && g_p->time > 4000000) { playerSeek(*g_p, 0); wake(); return; }
    const int to = beside(g_at, by);
    if (to >= 0) { g_once = false; take(to); } else if (by < 0 && g_p) { playerSeek(*g_p, 0); wake(); }
}
void skip(int seconds) { if (g_p && g_p->ready) { playerSeek(*g_p, g_p->time + static_cast<int64_t>(seconds) * 1000000); wake(); } }
void controls(const Rect& c, int hot) {
    const Rect b = barRect(c);
    V->fill(b.x, b.y, b.w, b.h, TITLE);
    V->fill(b.x, b.y, b.w, U, LINE);
    const bool going = g_p && !g_p->paused && !g_p->problem;
    sign(partRect(c, J_BEFORE), G_BEFORE, hot == J_BEFORE, TEXT);
    const Rect p = partRect(c, J_PLAY);
    box(p, p.h / 2, hot == J_PLAY ? PICK_HOT : PICK);
    const int s = p.h / 2;
    glyph(going ? G_PAUSE : G_PLAY, p.x + (p.w - s) / 2 + (going ? 0 : U), p.y + (p.h - s) / 2, s, WHITE);
    sign(partRect(c, J_NEXT), G_NEXT, hot == J_NEXT, beside(g_at, 1) >= 0 ? TEXT : FAINT);
    const Rect t = partRect(c, J_TIME);
    const int64_t all = g_p && g_p->duration > 0 && g_p->duration != FOREVER ? g_p->duration : 0;
    char w[24];
    if (g_p) {
        timeText(w, sizeof(w), g_p->time);
        say(t.x - F / 2 - width(w), baseIn(t.y, t.h), w, SOFT);
        if (all) { timeText(w, sizeof(w), all); say(t.x + t.w + F / 2, baseIn(t.y, t.h), w, SOFT); }
    }
    slider(t, g_p ? g_p->time : 0, all, hot == J_TIME || g_drag == 1);
    const Rect m = partRect(c, J_MUTE);
    sign(m, G_SOUND, hot == J_MUTE, g_mute || !soundHere() ? FAINT : TEXT);
    if (g_mute) for (int i = 0; i < m.h / 2; i++) V->fill(m.x + m.w / 4 + i, m.y + m.h / 4 + i, 2 * U, U, RED);
    slider(partRect(c, J_LOUD), g_mute ? 0 : g_volume, 100, hot == J_LOUD || g_drag == 2);
    sign(partRect(c, J_AGAIN), G_AGAIN, hot == J_AGAIN, g_again ? ACCENT : SOFT);
    sign(partRect(c, J_LIST), G_LIST, hot == J_LIST, g_list ? ACCENT : SOFT);
    sign(partRect(c, J_FULL), G_WHOLE, hot == J_FULL, SOFT);
}
Rect filmRect(const Rect& s) { // the picture in its own shape
    if (!g_p || g_p->w <= 0 || g_p->h <= 0) return {s.x, s.y, 0, 0};
    int w = s.w, h = static_cast<int>(static_cast<int64_t>(w) * g_p->h / g_p->w);
    if (h > s.h) { h = s.h; w = static_cast<int>(static_cast<int64_t>(h) * g_p->w / g_p->h); }
    if (w > s.w - 3) w = s.w;
    if (h > s.h - 3) h = s.h;
    return {s.x + (s.w - w) / 2, s.y + (s.h - h) / 2, w, h};
}
}

void jukeOpen(const char* path) {
    g_close = false;                    // the task has not seen it yet: it can stay
    if (g_folder) folderClose(g_folder);
    char dir[sizeof(g_path)];
    copyText(dir, sizeof(dir), path);
    size_t n = strlen(dir);
    while (n > 1 && dir[n] != '/') n--;
    dir[n] = '\0';
    g_folder = folderOpen(dir[0] ? dir : "/", false);
    const char* name = FileSystem::baseName(path);
    g_at = -1;
    if (g_folder) for (int i = 0; i < g_folder->count; i++) if (strcmp(g_folder->item[i].name, name) == 0) { g_at = i; g_film = g_folder->item[i].icon == I_FILM; }
    copyText(g_path, sizeof(g_path), path);
    copyText(g_name, sizeof(g_name), name);
    g_once = g_byItself = false; g_scroll = 0; g_drag = 0; g_fresh = true; g_showing = true;
    g_list = !g_film && countAll() > 1;
    g_movedMs = timerMillis();
    g_load = true;
    if (g_task) wake(); else if (!(g_task = taskStart(jukeTask, nullptr, "player", 512u << 10))) { g_load = false; copyText(g_why, sizeof(g_why), "Not enough memory"); }
}
void jukeClosed() { g_showing = false; g_drag = 0; if (g_task) { if (g_p) playerPause(*g_p); g_close = true; wake(); } }
bool jukeNews(const Rect& c, Rect* what) { // what has to be painted
    if (!g_showing) return false;
    if (covers()) { // the controls and the pointer go when nothing moves
        const bool hide = g_p && !g_p->paused && !g_drag && timerMillis() - g_movedMs > 2500;
        if (hide != g_hidden) { g_hidden = hide; g_changed = true; }
        if (hide) V->pointerOn = false;
    } else g_hidden = false;
    if (g_changed) { g_changed = false; *what = c; return true; }
    if (!g_p) return false;
    const bool time = g_p->time / 250000 != g_told;
    if (g_film && g_p->fresh) { *what = covers() ? c : time ? c : stageRect(c); if (time) g_told = g_p->time / 250000; return true; }
    if (!time) return false;
    g_told = g_p->time / 250000;
    if (covers() && g_hidden) return false;
    *what = barRect(c);
    return true;
}
void jukeMoved() { g_movedMs = timerMillis(); }
void jukeDraw(const Rect& c, int hot) {
    const Rect s = stageRect(c);
    char name[256];
    plain(name, sizeof(name), g_tags.title[0] ? "" : g_name);
    const char* title = g_tags.title[0] ? g_tags.title : name;
    if (g_film) {
        const Rect f = filmRect(s);
        V->fill(s.x, s.y, s.w, s.h, 0);
        if (Picture32* p = f.w ? playerPicture(*g_p, f.w, f.h) : nullptr) V->blit(f.x, f.y, f.w, f.h, p->px, f.w);
    } else {
        V->fill(s.x, s.y, s.w, s.h, BODY);
        int k = s.h - F * 9;
        if (k > s.w - F * 4) k = s.w - F * 4;
        if (k > F * 26) k = F * 26;
        if (k > F * 3) {
            const int x = s.x + (s.w - k) / 2, y = s.y + (s.h - k - F * 5) / 2;
            int w = k, h = k;
            if (g_cover && g_cover->w > 0 && g_cover->h > 0) {
                if (g_cover->w > g_cover->h) h = k * g_cover->h / g_cover->w; else w = k * g_cover->w / g_cover->h;
                if (h < 1) h = 1;
                if (w < 1) w = 1;
                if (!g_small || g_small->w != w || g_small->h != h) { freeImage(g_small); g_small = scaleImage(g_cover, w, h); }
            }
            if (g_small) V->blit(x + (k - w) / 2, y + (k - h) / 2, w, h, g_small->px, w);
            else { box(x, y, k, k, 13 * U, SIDE); glyph(G_MUSIC, x + k * 3 / 10, y + k * 3 / 10, k * 2 / 5, FAINT); }
            const int under = y + k + F * 2, room = s.w - F * 2;
            const int tw = width(title, LARGE);
            if (tw <= room) center(title, s.x + s.w / 2, under, STRONG, LARGE); else sayIn(s.x + F, under, title, STRONG, room);
            char who[300];
            formatText(who, sizeof(who), "%s%s%s", g_tags.artist, g_tags.artist[0] && g_tags.album[0] ? "  -  " : "", g_tags.album);
            const int ww = width(who);
            sayIn(ww <= room ? s.x + (s.w - ww) / 2 : s.x + F, under + F * 2, who, SOFT, room);
        } else sayIn(s.x + F, s.y + s.h / 2, title, STRONG, s.w - F * 2);
    }
    if (g_why[0] || !g_p) {
        const char* t = g_why[0] ? g_why : "Opening";
        const int w = width(t) + F * 2;
        const Rect k = {s.x + (s.w - w) / 2, s.y + F, w, F * 2};
        panel(k, 9 * U, PANEL);
        center(t, s.x + s.w / 2, baseIn(k.y, k.h), g_why[0] ? RED : SOFT);
    } else if (!soundHere() && g_p->sound.here) { const Rect k = {s.x + F, s.y + F, width("No sound chip was found") + F, F * 2}; panel(k, 9 * U, PANEL); say(k.x + F / 2, baseIn(k.y, k.h), "No sound chip was found", SOFT); }
    if (const int w = listW(c)) {
        const Rect l = {c.x + c.w - w, c.y, w, c.h - barH()};
        V->fill(l.x, l.y, l.w, l.h, SIDE);
        V->fill(l.x, l.y, U, l.h, LINE);
        const int n = countAll();
        g_rows = l.h / rowH();
        if (g_fresh) { const int at = placeOf(g_at); if (at < g_scroll || at >= g_scroll + g_rows) g_scroll = at - g_rows / 3; g_fresh = false; }
        if (g_scroll > n - g_rows) g_scroll = n - g_rows;
        if (g_scroll < 0) g_scroll = 0;
        int i = nth(g_scroll);
        for (int k = 0; k < g_rows && i >= 0; k++, i = beside(i, 1)) {
            const Rect r = {l.x + F / 4, l.y + k * rowH(), l.w - F / 2, rowH()};
            if (i == g_at) box(r, 8 * U, PICK); else if (hot == J_ROW + k) box(r, 8 * U, HOT);
            char t[256];
            plain(t, sizeof(t), g_folder->item[i].name);
            sayIn(r.x + F / 2, baseIn(r.y, r.h), t, i == g_at ? WHITE : TEXT, r.w - F);
        }
    }
    if (!covers() || !g_hidden) controls(c, hot);
}
int jukeAt(const Rect& c, int x, int y) {
    if (!covers() || !g_hidden) {
        if (inside(barRect(c), x, y)) { for (int i = J_BEFORE; i <= J_FULL; i++) { const Rect r = partRect(c, i); if (r.w > 0 && inside(r, x, y)) return i; } return 0; }
    }
    if (inside(stageRect(c), x, y)) return g_film ? J_PICTURE : 0;
    const int k = (y - c.y) / rowH();
    return listW(c) && k >= 0 && k < g_rows && g_scroll + k < countAll() ? J_ROW + k : 0;
}
void jukePress(const Rect& c, int x, int y) {
    static uint32_t lastMs = 0;
    const int what = jukeAt(c, x, y);
    const uint32_t ms = timerMillis();
    const bool twice = ms - lastMs < 400;
    lastMs = ms;
    g_movedMs = ms;
    g_drag = 0;
    if (what >= J_ROW) { g_once = false; take(nth(g_scroll + what - J_ROW)); g_fresh = false; return; }
    switch (what) {
        case J_BEFORE: step(-1); break;
        case J_PLAY: playOrPause(); break;
        case J_NEXT: step(1); break;
        case J_TIME: g_drag = 1; toPlace(c, x); break;
        case J_MUTE: soundVolume(g_volume, !g_mute); break;
        case J_LOUD: g_drag = 2; toLoud(c, x); break;
        case J_AGAIN: g_again = !g_again; break;
        case J_LIST: g_list = !g_list; g_fresh = true; break;
        case J_FULL: wholeScreen(); break;
        case J_PICTURE: playOrPause(); if (twice) wholeScreen(); break; // twice is once and back
        default: break;
    }
}
void jukeDrag(const Rect& c, int x) { if (g_drag == 1) toPlace(c, x); else if (g_drag == 2) toLoud(c, x); }
void jukeDrop() { g_drag = 0; }
void jukeWheel(const Rect& c, int by, int x) {
    if (listW(c) && x >= c.x + c.w - listW(c)) { g_scroll -= by * 3; return; }
    soundVolume(g_volume + (by > 0 ? 5 : -5), by > 0 ? false : g_mute);
}
void jukeKey(char k) {
    g_movedMs = timerMillis();
    const char l = lowerChar(k);
    if (k == ' ' || l == 'k') playOrPause();
    else if (k == KEY_LEFT) skip(-5); else if (k == KEY_RIGHT) skip(5);
    else if (k == KEY_PGUP) skip(-60); else if (k == KEY_PGDN) skip(60);
    else if (k == KEY_HOME) { if (g_p) { playerSeek(*g_p, 0); wake(); } }
    else if (k == KEY_UP) soundVolume(g_volume + 5, false); else if (k == KEY_DOWN) soundVolume(g_volume - 5, g_mute);
    else if (l == 'm') soundVolume(g_volume, !g_mute);
    else if (l == 'n') step(1); else if (l == 'p' || l == 'b') step(-1);
    else if (l == 'r') g_again = !g_again;
    else if (l == 'l') { g_list = !g_list; g_fresh = true; }
    else if (l == 'f' || (k == 27 && deskFull())) wholeScreen();
}
void jukeMedia(int what) { if (!g_showing) return; if (!what) playOrPause(); else if (what == 2) { if (g_p) { playerPause(*g_p); playerSeek(*g_p, 0); wake(); } } else step(what); g_changed = true; }
}
