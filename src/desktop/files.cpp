#include <chime.hpp>
#include <ui.hpp>
#include <clock.hpp>
#include <desktop.hpp>
#include <filesystem.hpp>
#include <stick.hpp>
#include <interrupts.hpp>
#include <string.hpp>
#include <task.hpp>
#include <text.hpp>
#include <users.hpp>

// Folders as icons: on the desktop and in windows. What is shown are the files
// that commands see too; both sides notice what the other one does.

bool keyCtrl();                         // interrupts.cpp
bool keyShift();

namespace ui {

char HOME_DIR[64] = "", TRASH_DIR[96] = "";
static char INFO_DIR[96] = "";
void homeMoved() {
    formatText(HOME_DIR, sizeof(HOME_DIR), "/home/%s", DEFAULT_USER);
    formatText(TRASH_DIR, sizeof(TRASH_DIR), "%s/.local/share/Trash/files", HOME_DIR);
    formatText(INFO_DIR, sizeof(INFO_DIR), "%s/.local/share/Trash/info", HOME_DIR);
}
static const uint32_t LONG = FileSystem::PATH_MAX_LEN;
typedef char Path[FileSystem::PATH_MAX_LEN];

// The desktop itself runs as root; whatever it does with files, the user does.
struct AsUser {
    Cred saved;
    AsUser() : saved(g_cred) { User u; if (userFind(DEFAULT_USER, &u)) g_cred = {u.uid, u.gid, u.sudoer}; }
    ~AsUser() { g_cred = saved; }
};

enum { FA_OPEN = FILE_ACTS, FA_TERMINAL, FA_FOLDER, FA_TEXT, FA_PASTE, FA_CUT, FA_COPY, FA_NAME, FA_TRASH, FA_ABOUT, FA_ARRANGE, FA_EMPTY, FA_EMPTYNOW, FA_RESTORE, FA_DESTROY, FA_DESTROYNOW, FA_ALL, FA_WALL, FA_PICTURE, FA_SETTINGS };
void fileAct(int act);
static Folder* g_on = nullptr;          // what the menu was opened for
static int g_wantCol = -1, g_wantRow = -1; // where the next new icon goes
static Buffer g_held;                   // copied or cut: paths, each with its zero
static bool g_heldCut = false;
static bool g_pickNew = false;          // what comes in now is chosen

static void join(char* out, const char* dir, const char* name) { formatText(out, LONG, "%s%s%s", dir, strcmp(dir, "/") ? "/" : "", name); }
static bool there(const char* path) { return g_fs.find(path) != nullptr; }
static void complain(const char* what, const char* why) { char t[64]; formatText(t, sizeof(t), "%s: %s", what, why); deskSay(t); }
static bool isTrash(const char* path) { return strcmp(path, TRASH_DIR) == 0; }
bool folderIsTrash(const Folder& f) { return isTrash(f.path); }
bool trashFull() { AsUser me; Node* n = g_fs.find(TRASH_DIR); return n && n->child; }

// "name.txt" -> "name 2.txt" while there is one already.
static void freeName(const char* dir, const char* name, char* out) {
    join(out, dir, name);
    const char* dot = nullptr;
    for (const char* p = name + 1; *name && *p; p++) if (*p == '.') dot = p;
    int stem = static_cast<int>(dot ? dot - name : static_cast<long>(strlen(name)));
    for (int i = 2; there(out) && i < 10000; i++) {
        char t[300];
        formatText(t, sizeof(t), "%.*s %d%s", stem, name, i, dot ? dot : "");
        join(out, dir, t);
    }
}
static Icon iconOf(const Node* n, const char* path) {
    if (n->dir) {
        if (stickRoot(n)) return I_DRIVE;
        static const struct { const char* path; Icon icon; } KNOWN[] = {{"", I_HOME}, {"/Desktop", I_DESK}, {"/Documents", I_DOCS}, {"/Downloads", I_DOWN}, {"/Pictures", I_PICS}, {"/Music", I_MUSIC}};
        if (startsWith(path, HOME_DIR)) for (auto& k : KNOWN) if (strcmp(path + strlen(HOME_DIR), k.path) == 0) return k.icon;
        return I_FOLDER;
    }
    static const struct { const char* end; Icon icon; } ENDS[] = {{".png", I_IMAGE}, {".jpg", I_IMAGE}, {".jpeg", I_IMAGE}, {".gif", I_IMAGE}, {".webp", I_IMAGE}, {".svg", I_IMAGE}, {".wav", I_SOUND}, {".mp3", I_SOUND}, {".flac", I_SOUND}, {".aac", I_SOUND}, {".m4v", I_FILM}, {".mov", I_FILM}, {".m4a", I_SOUND}, {".mp4", I_FILM}, {".pdf", I_PDF}, {".html", I_WEB}, {".htm", I_WEB}, {".bin", I_FILE}, {".gz", I_FILE}, {".zip", I_FILE}};
    char low[16];
    uint32_t l = static_cast<uint32_t>(strlen(n->name)), from = l > 15 ? l - 15 : 0;
    for (uint32_t i = from; i <= l; i++) low[i - from] = lowerChar(n->name[i]);
    for (auto& k : ENDS) if (endsWith(low, k.end)) return k.icon;
    return n->special ? I_FILE : codeFile(n->name) ? I_CODE : I_TEXT;
}

// ---------------------------------------------------------------------------
// What is in it
// ---------------------------------------------------------------------------
void filesStart() {
    homeMoved();
    AsUser me;
    static const char* const DIRS[] = {"Desktop", "Documents", "Downloads", "Music", "Pictures"};
    Path p;
    for (const char* d : DIRS) { join(p, HOME_DIR, d); g_fs.mkdir(p); }
    g_fs.mkdir(TRASH_DIR, true);
    g_fs.mkdir(INFO_DIR, true);
}
static void drop(Item* item, int count) { for (int i = 0; i < count; i++) kfree(item[i].name); kfree(item); }
static int cellW() { return F * 13 / 2; }
static int iconSize() { return F * 3; }
static int cellH() { return iconSize() + F * 3; }
static int columnsOf(const Folder& f) { int n = f.area.w / cellW(); return n > 0 ? n : 1; }
static int rowsOf(const Folder& f) { int n = f.area.h / cellH(); return n > 0 ? n : 1; }

static Item* add(Item*& list, int& n, int& room, const char* name) {
    if (n == room) {
        Item* more = static_cast<Item*>(krealloc(list, static_cast<size_t>(room ? room * 2 : 16) * sizeof(Item)));
        if (!more) return nullptr;
        list = more; room = room ? room * 2 : 16;
    }
    size_t l = strlen(name) + 1;
    char* t = static_cast<char*>(kmalloc(l));
    if (!t) return nullptr;
    memcpy(t, name, l);
    Item& i = list[n];
    memset(&i, 0, sizeof(i));
    i.name = t;
    i.col = i.row = -1;
    n++;
    return &i;
}
static bool earlier(const Item& a, const Item& b) { // folders first, then by name; numbers count as numbers
    if (a.dir != b.dir) return a.dir;
    const char *p = a.name, *q = b.name;
    for (;; p++, q++) {
        if (*p >= '0' && *p <= '9' && *q >= '0' && *q <= '9') {
            uint32_t x = 0, y = 0;
            for (; *p >= '0' && *p <= '9'; p++) x = x * 10 + static_cast<uint32_t>(*p - '0');
            for (; *q >= '0' && *q <= '9'; q++) y = y * 10 + static_cast<uint32_t>(*q - '0');
            if (x != y) return x < y;
        }
        char c = lowerChar(*p), d = lowerChar(*q);
        if (c != d || !c) return c != d ? static_cast<uint8_t>(c) < static_cast<uint8_t>(d) : strcmp(a.name, b.name) < 0;
    }
}
static bool taken(const Folder& f, int col, int row, const Item* but = nullptr) {
    for (int i = 0; i < f.count; i++) if (&f.item[i] != but && f.item[i].col == col && f.item[i].row == row) return true;
    return false;
}
// The free place nearest to this one.
static void settle(const Folder& f, Item& it, int col, int row) {
    int best = 1 << 30, cols = columnsOf(f), rows = rowsOf(f);
    it.col = it.row = -1;
    for (int c = 0; c < cols; c++) for (int r = 0; r < rows; r++) {
        int far = (c - col) * (c - col) + (r - row) * (r - row);
        if (far < best && !taken(f, c, r, &it)) { best = far; it.col = c; it.row = r; }
    }
}
static void place(Folder& f) { // icons without a place on the desktop
    int cols = columnsOf(f), rows = rowsOf(f);
    for (int i = 0; i < f.count; i++) {
        Item& it = f.item[i];
        if (it.col >= 0 && it.col < cols && it.row < rows) continue;
        if (it.col >= 0) { settle(f, it, it.col, it.row); continue; }
        if (g_wantCol >= 0 && !it.fixed) { settle(f, it, g_wantCol, g_wantRow); g_wantCol = -1; continue; }
        for (int k = 0; k < cols * rows; k++) if (!taken(f, k / rows, k % rows)) { it.col = k / rows; it.row = k % rows; break; }
    }
}
bool folderLook(Folder& f) {
    AsUser me;
    Node* n = g_fs.find(f.path);
    bool moved = false;
    while (!f.desk && (!n || !n->dir) && strcmp(f.path, "/")) { // it is gone: the one above it
        uint32_t i = static_cast<uint32_t>(strlen(f.path));
        while (i > 1 && f.path[i] != '/') i--;
        f.path[i == 1 && f.path[0] == '/' && f.path[1] != '/' ? 1 : i] = '\0';
        n = g_fs.find(f.path);
        moved = true;
    }
    const char* problem = !n ? g_fs.missing() : !n->dir ? "Not a directory" : !FileSystem::may(n, FileSystem::R | FileSystem::X) ? "You may not look into this folder" : nullptr;
    uint32_t sum = 2166136261u;
    auto count = [&](uint64_t v) { sum = (sum ^ static_cast<uint32_t>(v) ^ static_cast<uint32_t>(v >> 32)) * 16777619u; };
    if (!problem) for (const Node* c = n->child; c; c = c->next) {
        if (c->name[0] == '.') continue;
        for (const char* p = c->name; *p; p++) count(static_cast<uint8_t>(*p));
        count(fileSize(c)); count(static_cast<uint64_t>(c->mtime)); count(c->dir + 2u);
    }
    if (f.desk) count(trashFull() ? 7 : 5);
    count(problem ? 11 : 13);
    if (sum == f.sum && !moved) return false;
    f.sum = sum;
    f.problem = problem;

    Item *old = f.item, *list = nullptr;
    int had = f.count, all = 0, room = 0;
    if (f.desk) {
        static const struct { const char* name; Icon icon; } FIXED[] = {{"Home", I_HOME}, {"Browser", I_WEB}, {"Terminal", I_TERM}, {"Trash", I_TRASH}};
        for (auto& k : FIXED) if (Item* i = add(list, all, room, k.name)) { i->icon = k.icon == I_TRASH && trashFull() ? I_TRASHFULL : k.icon; i->fixed = true; }
    }
    int fixed = all;
    if (!problem) for (const Node* c = n->child; c; c = c->next) {
        if (c->name[0] == '.') continue;
        Item* i = add(list, all, room, c->name);
        if (!i) break;
        Path p;
        join(p, f.path, c->name);
        i->icon = iconOf(c, p);
        i->dir = c->dir;
        i->size = fileSize(c);
        i->time = c->mtime;
    }
    for (int i = fixed + 1; i < all; i++) { // the list comes nearly sorted
        Item v = list[i];
        int k = i;
        for (; k > fixed && earlier(v, list[k - 1]); k--) list[k] = list[k - 1];
        list[k] = v;
    }
    int naming = -1, at = -1;
    for (int i = 0; i < all; i++) if (g_pickNew && !list[i].fixed) { list[i].picked = true; at = i; }
    for (int i = 0; i < all; i++) for (int k = 0; k < had; k++) if (list[i].fixed == old[k].fixed && strcmp(list[i].name, old[k].name) == 0) {
        list[i].picked = old[k].picked; list[i].cut = old[k].cut;
        list[i].col = old[k].col; list[i].row = old[k].row;
        if (k == f.naming) naming = i;
        if (k == f.at && !g_pickNew) at = i;
        break;
    }
    if (g_pickNew) { at = -1; for (int i = 0; i < all; i++) if (list[i].picked) at = i; }
    drop(old, had);
    f.item = list; f.count = all; f.room = room;
    f.naming = naming; f.at = at;
    if (f.desk) place(f);
    return true;
}
Folder* folderOpen(const char* path, bool desk) {
    Folder* f = static_cast<Folder*>(kmalloc(sizeof(Folder)));
    if (!f) return nullptr;
    memset(f, 0, sizeof(*f));
    copyText(f->path, sizeof(f->path), path);
    f->desk = desk;
    f->at = f->naming = -1;
    if (!desk) folderLook(*f);
    return f;
}
void folderClose(Folder* f) {
    if (g_on == f) g_on = nullptr;
    drop(f->item, f->count);
    while (f->befores) kfree(f->before[--f->befores]);
    kfree(f);
}
bool folderGo(Folder& f, const char* path, bool remember) {
    if (strcmp(f.path, path) == 0) return false;
    folderNamed(f, true);
    if (remember) {
        size_t l = strlen(f.path) + 1;
        char* t = static_cast<char*>(kmalloc(l));
        if (t) {
            memcpy(t, f.path, l);
            if (f.befores == 16) { kfree(f.before[0]); for (int i = 1; i < 16; i++) f.before[i - 1] = f.before[i]; f.befores--; }
            f.before[f.befores++] = t;
        }
    }
    char p[sizeof(f.path)]; // it may point into f
    copyText(p, sizeof(p), path);
    memcpy(f.path, p, sizeof(p));
    drop(f.item, f.count);
    f.item = nullptr; f.count = f.room = 0;
    f.sum = 0; f.scroll = 0; f.at = f.naming = -1;
    folderLook(f);
    return true;
}
void folderUp(Folder& f) {
    if (folderIsTrash(f)) { folderGo(f, HOME_DIR); return; }
    Path p;
    copyText(p, sizeof(p), f.path);
    uint32_t i = static_cast<uint32_t>(strlen(p));
    while (i > 1 && p[i] != '/') i--;
    p[i] = '\0';
    folderGo(f, p[1] ? p : "/");
}
void folderBack(Folder& f) {
    if (!f.befores) return;
    char* t = f.before[--f.befores];
    folderGo(f, t, false);
    kfree(t);
}
const char* folderTitle(const Folder& f) {
    if (folderIsTrash(f)) return "Trash";
    if (strcmp(f.path, HOME_DIR) == 0) return "Home";
    if (strcmp(f.path, "/") == 0) return "Computer";
    return FileSystem::baseName(f.path);
}
int pickedCount(const Folder& f) { int n = 0; for (int i = 0; i < f.count; i++) if (f.item[i].picked) n++; return n; }

// ---------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------
Rect folderCell(const Folder& f, int i) {
    if (f.desk) return {f.area.x + f.item[i].col * cellW(), f.area.y + f.item[i].row * cellH(), cellW(), cellH()};
    int cols = columnsOf(f), wide = f.area.w / cols;
    return {f.area.x + i % cols * wide + (wide - cellW()) / 2, f.area.y + i / cols * cellH() - f.scroll, cellW(), cellH()};
}
int folderHeight(const Folder& f) { return (f.count + columnsOf(f) - 1) / columnsOf(f) * cellH(); }
int folderAt(const Folder& f, int x, int y) {
    if (!inside(f.area, x, y)) return -1;
    for (int i = 0; i < f.count; i++) { Rect c = folderCell(f, i); if (inside({c.x + F / 4, c.y, c.w - F / 2, c.h - F / 4}, x, y)) return i; }
    return -1;
}
static int fitting(const char* t, int room) { // how many bytes; never a part of a letter
    int n = 0, w = 0;
    while (t[n]) {
        char one[5] = {t[n]};
        int k = 1;
        while (k < 4 && (t[n + k] & 0xC0) == 0x80) { one[k] = t[n + k]; k++; }
        w += width(one);
        if (w > room) break;
        n += k;
    }
    return n;
}
static void label(const char* name, int cx, int y, int room, uint32_t rgb, bool glow) {
    if (glow && paleWall()) { glow = false; rgb = 0x16181A; }
    char first[300], rest[300] = "";
    int n = fitting(name, room);
    if (name[n]) {
        int cut = n;
        for (int i = n; i > 0; i--) if (name[i] == ' ' || (i < n && i > n / 2 && (name[i] == '-' || name[i] == '_' || name[i] == '.'))) { cut = name[i] == ' ' ? i : i + 1; break; }
        copyText(rest, sizeof(rest), name + cut + (name[cut] == ' '));
        n = cut;
    }
    copyText(first, static_cast<uint32_t>(n < 299 ? n + 1 : 300), name);
    const char* lines[2] = {first, rest};
    for (int i = 0; i < 2 && lines[i][0]; i++) {
        int w = width(lines[i]), base = y + F + i * F * 6 / 5;
        if (w > room) w = room;
        if (glow) for (int k = 0; k < 4; k++) sayIn(cx - w / 2 + (k & 1 ? U : -U) * (k < 2), base + (k & 1 ? U : -U) * (k > 1) + U, lines[i], 0x101213, room);
        sayIn(cx - w / 2, base, lines[i], rgb, room);
    }
}
static void typing(const Folder& f, const Rect& c) {
    int h = F * 8 / 5, w = width(f.typed) + F, most = cellW() * 3 / 2;
    if (w < c.w) w = c.w;
    if (w > most) w = most;
    Rect b = {c.x + (c.w - w) / 2, c.y + iconSize() + F / 2, w, h};
    box(b, 7 * U, ACCENT);
    box(b.x + U, b.y + U, b.w - 2 * U, b.h - 2 * U, 2 * U, FIELD);
    char before[sizeof(f.typed)];
    copyText(before, static_cast<uint32_t>(f.typedAt) + 1, f.typed);
    int room = b.w - F * 2 / 3, all = width(f.typed), to = width(before), x = all <= room ? b.x + (b.w - all) / 2 : to > room ? b.x + F / 3 - (to - room) : b.x + F / 3, base = baseIn(b.y, b.h);
    Rect was = V->clipped(), in = {b.x + 2 * U, b.y, b.w - 4 * U, b.h};
    int x0 = in.x > was.x ? in.x : was.x, x1 = in.x + in.w < was.x + was.w ? in.x + in.w : was.x + was.w;
    if (x1 <= x0) return;
    V->setClip({x0, was.y, x1 - x0, was.h});
    if (f.typedAll) box(x - U, b.y + 3 * U, to + 2 * U, b.h - 6 * U, 2 * U, PICK);
    say(x, base, f.typed, f.typedAll ? WHITE : STRONG);
    if (!f.typedAll) V->fill(x + to, b.y + 4 * U, U, b.h - 8 * U, STRONG);
    V->setClip(was);
}
void folderDraw(Folder& f, bool active, int hot) {
    Rect was = V->clipped();
    if (!f.desk) { // icons end where the window does
        int x0 = f.area.x > was.x ? f.area.x : was.x, y0 = f.area.y > was.y ? f.area.y : was.y, x1 = f.area.x + f.area.w < was.x + was.w ? f.area.x + f.area.w : was.x + was.w, y1 = f.area.y + f.area.h < was.y + was.h ? f.area.y + f.area.h : was.y + was.h;
        if (x1 <= x0 || y1 <= y0) return;
        V->setClip({x0, y0, x1 - x0, y1 - y0});
        if (f.problem || !f.count) center(f.problem ? f.problem : folderIsTrash(f) ? "The trash is empty" : "This folder is empty", f.area.x + f.area.w / 2, f.area.y + f.area.h * 2 / 5, SOFT);
    }
    for (int turn = 0; turn < 2; turn++) for (int i = 0; i < f.count; i++) { // the one that gets a name lies above the others
        Item& it = f.item[i];
        if ((i == f.naming) != (turn == 1) || (f.desk && it.col < 0)) continue;
        Rect c = folderCell(f, i);
        if (!seen({c.x - c.w / 4, c.y, c.w * 3 / 2, c.h})) continue;
        Rect back = {c.x + F / 4, c.y, c.w - F / 2, c.h - F / 4};
        const uint32_t light = f.desk ? WHITE : STRONG;
        if (it.picked) box(back, 8 * U, active ? PICK : light, 15, active ? 200 : 50);
        else if (i == hot) box(back, 8 * U, light, 15, 24);
        if (i == f.at && active && !it.picked) box(back, 8 * U, ACCENT, 15, 50);
        icon(it.icon, c.x + (c.w - iconSize()) / 2, c.y + F / 4, iconSize(), it.cut ? 110 : 255);
        if (i == f.naming) typing(f, c); else label(it.name, c.x + c.w / 2, c.y + iconSize() + F / 3, c.w - F / 2, f.desk || (it.picked && active) ? WHITE : TEXT, f.desk && !(it.picked && active));
    }
    V->setClip(was);
}

// ---------------------------------------------------------------------------
// Choosing
// ---------------------------------------------------------------------------
static void none(Folder& f) { for (int i = 0; i < f.count; i++) f.item[i].picked = false; }
static void bringIn(Folder& f, int i) {
    if (f.desk || i < 0) return;
    Rect c = folderCell(f, i);
    if (c.y < f.area.y) f.scroll -= f.area.y - c.y;
    else if (c.y + c.h > f.area.y + f.area.h) f.scroll += c.y + c.h - f.area.y - f.area.h;
}
static void only(Folder& f, int i) { none(f); f.at = i; if (i >= 0) f.item[i].picked = true; bringIn(f, i); }
void folderPick(Folder& f, int i, bool more) {
    if (i < 0) { if (!more) none(f); f.at = -1; }
    else if (more) { f.item[i].picked = !f.item[i].picked; f.at = i; }
    else if (!f.item[i].picked) only(f, i); else f.at = i;
    paint(f.area);
}
void folderBand(Folder& f, const Rect& r, bool more) {
    for (int i = 0; i < f.count; i++) { Rect c = folderCell(f, i); bool in = meet({c.x + F, c.y + F / 2, c.w - 2 * F, c.h - F}, r); f.item[i].picked = in || (more && f.item[i].picked); }
}
static int byName(const Folder& f, const char* path) {
    const char* name = FileSystem::baseName(path);
    for (int i = 0; i < f.count; i++) if (!f.item[i].fixed && strcmp(f.item[i].name, name) == 0) return i;
    return -1;
}

// ---------------------------------------------------------------------------
// Names
// ---------------------------------------------------------------------------
static int stemOf(const char* name, bool dir) {
    int n = static_cast<int>(strlen(name)), dot = n;
    if (!dir) for (int i = 1; i < n; i++) if (name[i] == '.') dot = i;
    return dot;
}
static void rename(Folder& f, int i) {
    if (i < 0 || f.item[i].fixed || folderIsTrash(f) || strlen(f.item[i].name) >= sizeof(f.typed)) return;
    only(f, i);
    f.naming = i;
    copyText(f.typed, sizeof(f.typed), f.item[i].name);
    f.typedLen = static_cast<int>(strlen(f.typed));
    f.typedAt = stemOf(f.typed, f.item[i].dir);
    f.typedAll = true;
    paint(f.area);
}
void folderNamed(Folder& f, bool keep) {
    if (f.naming < 0) return;
    int i = f.naming;
    f.naming = -1;
    if (keep && f.typedLen && strcmp(f.typed, f.item[i].name)) {
        AsUser me;
        Path from, to;
        join(from, f.path, f.item[i].name);
        join(to, f.path, f.typed);
        bool slash = false;
        for (const char* p = f.typed; *p; p++) if (*p == '/') slash = true;
        const char* e = slash ? "a name cannot contain /" : strcmp(f.typed, ".") == 0 || strcmp(f.typed, "..") == 0 ? "not a possible name" : there(to) ? "there is something with this name" : g_fs.move(from, to);
        if (e) complain("Not renamed", e);
        else {
            int col = f.item[i].col, row = f.item[i].row;
            folderLook(f);
            int now = byName(f, to);
            if (now >= 0 && f.desk) { f.item[now].col = f.item[now].row = -1; settle(f, f.item[now], col, row); }
            only(f, now);
        }
    }
    lookAgain();
    paint(f.area);
}
static void nameKey(Folder& f, char k) {
    uint8_t u = static_cast<uint8_t>(k);
    auto cut = [&](int from, int to) { memmove(f.typed + from, f.typed + to, static_cast<size_t>(f.typedLen - to + 1)); f.typedLen -= to - from; f.typedAt = from; };
    if (k == '\n') { folderNamed(f, true); return; }
    if (k == 27 || u == KEY_CTRL + 3) { folderNamed(f, false); return; }
    if (k == '\b') { if (f.typedAll) cut(0, f.typedAt); else if (f.typedAt) cut(f.typedAt - 1, f.typedAt); }
    else if (k == KEY_DEL) { if (f.typedAll) cut(0, f.typedAt); else if (f.typedAt < f.typedLen) { int at = f.typedAt; cut(at, at + 1); } }
    else if (k == KEY_LEFT) { if (f.typedAll) f.typedAt = 0; else if (f.typedAt) f.typedAt--; }
    else if (k == KEY_RIGHT) { if (!f.typedAll && f.typedAt < f.typedLen) f.typedAt++; }
    else if (k == KEY_HOME) f.typedAt = 0;
    else if (k == KEY_END) f.typedAt = f.typedLen;
    else if (u >= ' ' && u < 0x7F) {
        if (f.typedAll) cut(0, f.typedAt);
        if (f.typedLen + 1 < static_cast<int>(sizeof(f.typed))) {
            memmove(f.typed + f.typedAt + 1, f.typed + f.typedAt, static_cast<size_t>(f.typedLen - f.typedAt + 1));
            f.typed[f.typedAt++] = k;
            f.typedLen++;
        }
    } else return;
    f.typedAll = false;
    Rect c = folderCell(f, f.naming);
    paint({c.x - c.w / 3, c.y, c.w * 5 / 3, c.h});
}

// ---------------------------------------------------------------------------
// Doing things with files
// ---------------------------------------------------------------------------
static void create(Folder& f, bool dir) {
    if (folderIsTrash(f) || f.problem) return;
    folderNamed(f, true);
    AsUser me;
    Path p;
    freeName(f.path, dir ? "New folder" : "New text.txt", p);
    const char* e = dir ? g_fs.mkdir(p) : g_fs.write(p, "", 0);
    if (e) { complain(dir ? "No new folder" : "No new file", e); return; }
    lookAgain();
    rename(f, byName(f, p));
}
static void quoted(char* out, uint32_t cap, const char* path) { // for the shell
    uint32_t n = 0;
    out[n++] = '\'';
    for (; *path && n + 6 < cap; path++) if (*path == '\'') { memcpy(out + n, "'\\''", 4); n += 4; } else out[n++] = *path;
    out[n++] = '\'';
    out[n] = '\0';
}
static void command(const char* what, const char* path, const char* after) {
    char q[LONG + 64], line[LONG + 128];
    quoted(q, sizeof(q), path);
    formatText(line, sizeof(line), " %s %s%s\n", what, q, after); // the space keeps it out of the history
    runInTerminal(line);
}
void folderOpenItem(Folder& f, int i) {
    if (i < 0 || i >= f.count) return;
    const Item& it = f.item[i];
    if (it.fixed) {
        if (it.icon == I_HOME) openFolder(HOME_DIR);
        else if (it.icon == I_WEB) openWeb(nullptr);
        else if (it.icon == I_TERM) runInTerminal(nullptr);
        else openFolder(TRASH_DIR);
        return;
    }
    if (folderIsTrash(f)) { deskSay("Restore it first, then open it"); return; }
    Path p;
    join(p, f.path, it.name);
    if (it.dir && !f.desk) { folderGo(f, p); lookAgain(); paint({0, 0, W, H}); return; }
    fileOpen(p);
}
void fileOpen(const char* p) {
    Item it = {};
    {
        AsUser me;
        const Node* n = g_fs.find(p);
        if (!n) { deskSay("It is no longer there"); return; }
        if (n->dir) { openFolder(p); return; }
        it.icon = iconOf(n, p);
    }
    if (it.icon == I_IMAGE) { openPicture(p); return; }
    if (it.icon == I_PDF) { openReader(p); return; }
    if (it.icon == I_SOUND || it.icon == I_FILM) { openPlayer(p); return; }
    AsUser me;
    const Node* n = g_fs.find(p);
    if (!n || !FileSystem::may(n, FileSystem::R)) { deskSay("You may not read this file"); return; }
    if (n->special) { command("less", p, "; exit"); return; }
    if (!stickOnly(n)) for (size_t k = 0; k < n->data.len && k < 512; k++) if (!n->data.data[k]) { deskSay("No program here opens this kind of file"); return; }
    openCode(p);
}
const char* fileRead(const char* p, Buffer& out) {
    AsUser me;
    const Node* n = g_fs.find(p);
    if (!n || n->dir) return "It is no longer there";
    if (!FileSystem::may(n, FileSystem::R)) return "You may not read this file";
    return g_fs.read(p, out);
}
const char* pictureSave(const char* name, const Buffer& data, char* path, uint32_t cap) {
    AsUser me;
    Path dir, to;
    char file[96];
    join(dir, HOME_DIR, "Pictures");
    g_fs.mkdir(dir);
    const int64_t now = clockLocal(clockUnixTime());
    const DateTime t = splitTime(now);
    if (now) formatText(file, sizeof(file), "%s %04d-%02d-%02d %02d.%02d.%02d.png", name, t.year, t.month, t.day, t.hour, t.minute, t.second); else formatText(file, sizeof(file), "%s.png", name);
    freeName(dir, file, to);
    copyText(path, cap, to);
    return g_fs.write(to, data.data, data.len);
}
// ---- Search ----
int matches(const char* name, const char* words) { // every word has to be in it; the beginning counts most
    int sum = 0;
    for (const char* w = words; *w;) {
        while (*w == ' ') w++;
        size_t n = 0;
        while (w[n] && w[n] != ' ') n++;
        if (!n) break;
        int best = 0;
        for (const char* p = name; *p; p++) {
            size_t k = 0;
            while (k < n && p[k] && lowerChar(p[k]) == lowerChar(w[k])) k++;
            if (k < n) continue;
            const int v = p == name ? (p[n] ? 6 : 8) : p[-1] == ' ' || p[-1] == '-' || p[-1] == '_' || p[-1] == '.' ? 4 : 2;
            if (v > best) best = v;
        }
        if (!best) return 0;
        sum += best;
        w += n;
    }
    return sum;
}
static void findIn(Node* dir, const char* path, int depth, const char* words, Found* list, int& n, int most, int& looked) {
    if (depth > 12 || !FileSystem::may(dir, FileSystem::R | FileSystem::X)) return;
    for (const Node* c = dir->child; c; c = c->next) {
        if (c->name[0] == '.' || ++looked > 200000) continue;
        int rank = matches(c->name, words);
        if (rank) {
            rank = rank * 16 - depth;
            if (n < most || rank > list[n - 1].rank) {
                int i = n < most ? n++ : n - 1;
                for (; i > 0 && list[i - 1].rank < rank; i--) list[i] = list[i - 1];
                Found& f = list[i];
                copyText(f.name, sizeof(f.name), c->name);
                join(f.path, path, c->name);
                f.dir = c->dir; f.rank = rank; f.icon = iconOf(c, f.path);
            }
        }
        if (c->dir && c->child) { Path p; join(p, path, c->name); findIn(const_cast<Node*>(c), p, depth + 1, words, list, n, most, looked); }
    }
}
int filesFind(const char* words, Found* list, int most) {
    AsUser me;
    int n = 0, looked = 0;
    const char* const IN[] = {HOME_DIR, "/media"};
    for (const char* d : IN) if (Node* k = g_fs.find(d)) findIn(k, d, 0, words, list, n, most, looked);
    return n;
}

static void hold(Folder& f, bool cut) {
    g_held.clear();
    for (int i = 0; i < f.count; i++) {
        Item& it = f.item[i];
        it.cut = false;
        if (!it.picked || it.fixed) continue;
        Path p;
        join(p, f.path, it.name);
        g_held.append(p, strlen(p) + 1);
        it.cut = cut;
    }
    g_heldCut = cut;
    paint(f.area);
}
static void infoOf(const char* name, char* out) { formatText(out, LONG, "%s/%s.trashinfo", INFO_DIR, name); }
static const char* toTrash(const char* path) {
    Path to, info;
    freeName(TRASH_DIR, FileSystem::baseName(path), to);
    if (const char* e = g_fs.move(path, to)) return e;
    infoOf(FileSystem::baseName(to), info);
    Buffer b;
    DateTime t = splitTime(clockLocal(clockUnixTime()));
    appendFormat(b, "[Trash Info]\nPath=%s\nDeletionDate=%04d-%02d-%02dT%02d:%02d:%02d\n", path, t.year, t.month, t.day, t.hour, t.minute, t.second);
    g_fs.write(info, b.text(), b.len);
    b.release();
    cuePlay(CUE_TRASH);
    return nullptr;
}
static const char* moveInto(const char* path, const char* dir, bool copy) {
    if (isTrash(dir) && !copy) return toTrash(path);
    if (interruptRequested()) return "stopped";
    Path to;
    join(to, dir, FileSystem::baseName(path));
    if (!copy && strcmp(to, path) == 0) return nullptr;
    size_t l = strlen(path);
    if (startsWith(dir, path) && (dir[l] == '/' || !dir[l])) return "a folder does not fit into itself";
    freeName(dir, FileSystem::baseName(path), to);
    const char* e = copy ? g_fs.copy(path, to, true) : g_fs.move(path, to);
    if (e && copy && there(to)) g_fs.remove(to, true); // half a copy is worse than none
    char parent[sizeof(Path)];
    copyText(parent, sizeof(parent), path);
    l = strlen(TRASH_DIR);
    if (!e && !copy && startsWith(parent, TRASH_DIR) && parent[l] == '/') { Path info; infoOf(FileSystem::baseName(path), info); g_fs.remove(info, false); }
    return e;
}
// With a stick it can take long: a task of its own does it, and the desktop goes on.
struct Haul { Buffer paths; Path to; bool copy; };
static Haul* g_haul = nullptr;
static bool onStick(const char* path) { return stickOf(g_fs.find(path)) != nullptr; }
static void haulTask(void*) {
    AsUser me;
    Haul& h = *g_haul;
    const char* e = nullptr;
    int n = 0;
    for (size_t at = 0; at < h.paths.len; at += strlen(h.paths.data + at) + 1, n++)
        if (const char* bad = there(h.paths.data + at) ? moveInto(h.paths.data + at, h.to, h.copy) : "it is no longer there") e = bad;
    if (e) complain(h.copy ? "Not copied" : "Not moved", e);
    else { char t[64]; formatText(t, sizeof(t), n == 1 ? "%d item %s" : "%d items %s", n, h.copy ? "copied" : "moved"); deskSay(t); }
    h.paths.release();
    g_haul = nullptr;
    kfree(&h);
}
static bool haul(Buffer& paths, const char* to, bool copy) { // takes the paths; false: no stick has to do with it
    bool stick = onStick(to);
    for (size_t at = 0; at < paths.len && !stick; at += strlen(paths.data + at) + 1) stick = onStick(paths.data + at);
    if (!stick) return false;
    if (g_haul) { deskSay("Something is being copied: wait until that is done"); paths.release(); return true; }
    Haul* h = static_cast<Haul*>(kmallocAny(sizeof(Haul)));
    if (h) {
        memset(static_cast<void*>(h), 0, sizeof(*h));
        h->paths = paths; h->copy = copy;
        paths = Buffer();
        copyText(h->to, sizeof(h->to), to);
        g_haul = h;
        deskSay(copy ? "Copying..." : "Moving...");
        if (taskStart(haulTask, nullptr, "copy", 256u << 10)) return true;
        g_haul = nullptr;
        h->paths.release();
        kfree(h);
    }
    paths.release();
    deskSay("Not enough memory");
    return true;
}
static void paste(Folder& f) {
    if (!g_held.len || folderIsTrash(f)) return;
    AsUser me;
    Buffer all;
    if (g_held.len && !all.append(g_held.data, g_held.len)) return;
    if (haul(all, f.path, !g_heldCut)) { if (g_heldCut) g_held.clear(); return; }
    all.release();
    const char* e = nullptr;
    none(f);
    for (size_t at = 0; at < g_held.len; at += strlen(g_held.data + at) + 1) {
        const char* p = g_held.data + at;
        const char* bad = there(p) ? moveInto(p, f.path, !g_heldCut) : "it is no longer there";
        if (bad) e = bad;
    }
    if (g_heldCut) g_held.clear();
    if (e) complain("Not everything was pasted", e);
    f.at = -1;
    g_pickNew = true;
    if (folderLook(f)) paint({0, 0, W, H});
    g_pickNew = false;
    lookAgain();
}
static void eachPicked(Folder& f, const char* (*what)(const char* path, const char* extra), const char* extra, const char* trouble) {
    AsUser me;
    const char* e = nullptr;
    for (int i = 0; i < f.count; i++) if (f.item[i].picked && !f.item[i].fixed) {
        Path p;
        join(p, f.path, f.item[i].name);
        if (const char* bad = what(p, extra)) e = bad;
    }
    if (e) complain(trouble, e);
    lookAgain();
}
void folderTrash(Folder& f) {
    folderNamed(f, true);
    { AsUser me; if (onStick(f.path)) { g_on = &f; fileAct(FA_DESTROY); return; } } // the trash is in memory
    eachPicked(f, [](const char* p, const char*) { return toTrash(p); }, nullptr, "Not moved to the trash");
}
static const char* restore(const char* path, const char*) {
    Path info, to, dir;
    infoOf(FileSystem::baseName(path), info);
    Buffer b;
    g_fs.read(info, b);
    const char* p = findText(b.text(), "Path=");
    formatText(to, sizeof(to), "%s/%s", HOME_DIR, FileSystem::baseName(path)); // when nobody knows any more
    if (p && *p) { uint32_t n = 0; for (p += 5; p[n] && p[n] != '\n' && n + 1 < sizeof(to); n++) to[n] = p[n]; to[n] = '\0'; }
    b.release();
    copyText(dir, sizeof(dir), to);
    uint32_t i = static_cast<uint32_t>(strlen(dir));
    while (i > 1 && dir[i] != '/') i--;
    dir[i] = '\0';
    if (!there(dir)) g_fs.mkdir(dir, true);
    Path free;
    freeName(dir, FileSystem::baseName(to), free);
    const char* e = g_fs.move(path, free);
    if (!e) g_fs.remove(info, false);
    return e;
}
static const char* destroy(const char* path, const char*) {
    Path info;
    infoOf(FileSystem::baseName(path), info);
    const bool trash = startsWith(path, TRASH_DIR);
    const char* e = g_fs.remove(path, true);
    if (!e && trash) g_fs.remove(info, false);
    return e;
}
static void emptyTrash() {
    AsUser me;
    const char* e = nullptr;
    const char* const both[] = {TRASH_DIR, INFO_DIR};
    for (const char* dir : both) {
        Node* n = g_fs.find(dir);
        for (Node* c = n ? n->child : nullptr; c;) {
            Path p;
            Node* next = c->next;
            join(p, dir, c->name);
            if (const char* bad = g_fs.remove(p, true)) e = bad;
            c = next;
        }
    }
    if (e) complain("The trash is not empty yet", e);
    lookAgain();
}
void folderDropAt(Folder& from, const char* path, bool copy) {
    if (folderIsTrash(from) && isTrash(path)) return;
    if (strcmp(from.path, path) == 0) return;
    {
        AsUser me;
        if (isTrash(path) && onStick(from.path)) { folderTrash(from); return; }
        if (stickOf(g_fs.find(from.path)) != stickOf(g_fs.find(path))) copy = true; // as everywhere: from one disk to another it stays there too
        Buffer all;
        for (int i = 0; i < from.count; i++) if (from.item[i].picked && !from.item[i].fixed) { Path p; join(p, from.path, from.item[i].name); if (!all.append(p, strlen(p) + 1)) break; }
        if (all.len && haul(all, path, copy)) return;
        all.release();
    }
    if (copy) eachPicked(from, [](const char* p, const char* to) { return moveInto(p, to, true); }, path, "Not copied");
    else eachPicked(from, [](const char* p, const char* to) { return moveInto(p, to, false); }, path, "Not moved");
}
void folderDrop(Folder& from, Folder& to, int on, int dx, int dy, bool copy) {
    if (on >= 0 && (&from != &to || !to.item[on].picked)) {
        const Item& it = to.item[on];
        if (it.fixed && it.icon == I_HOME) { folderDropAt(from, HOME_DIR, copy); return; }
        if (it.icon == I_TRASH || it.icon == I_TRASHFULL) { folderDropAt(from, TRASH_DIR, false); return; }
        if (it.dir) { Path p; join(p, to.path, it.name); folderDropAt(from, p, copy); return; }
    }
    if (&from != &to) { folderDropAt(from, to.path, copy); return; }
    if (!to.desk) return;
    int cols = (dx + (dx < 0 ? -1 : 1) * cellW() / 2) / cellW(), rows = (dy + (dy < 0 ? -1 : 1) * cellH() / 2) / cellH();
    if (!cols && !rows) return;
    for (int i = 0; i < to.count; i++) if (to.item[i].picked) { to.item[i].col += cols + 1000; to.item[i].row += rows; } // out of each other's way
    for (int i = 0; i < to.count; i++) if (to.item[i].picked) settle(to, to.item[i], to.item[i].col - 1000, to.item[i].row);
    paint(to.area);
}
static void about(Folder& f) {
    Dialog d;
    memset(&d, 0, sizeof(d));
    AsUser me;
    int one = -1, n = 0;
    for (int i = 0; i < f.count; i++) if (f.item[i].picked && !f.item[i].fixed) { one = i; n++; }
    auto row = [&](const char* a, const char* b) { if (d.lines < 8) { copyText(d.text[d.lines][0], 96, a); copyText(d.text[d.lines++][1], 96, b); } };
    char t[96], size[16];
    if (n > 1) {
        uint64_t all = 0;
        for (int i = 0; i < f.count; i++) if (f.item[i].picked && !f.item[i].fixed) { Path p; join(p, f.path, f.item[i].name); if (const Node* k = g_fs.find(p)) all += FileSystem::usage(k); }
        formatText(d.title, sizeof(d.title), "%d items", n);
        humanSize(size, sizeof(size), all);
        row("Size", size);
        d.icon = I_FILE;
        openDialog(d);
        return;
    }
    Path p;
    if (one >= 0) join(p, f.path, f.item[one].name); else copyText(p, sizeof(p), f.path);
    const Node* k = g_fs.find(p);
    if (!k) return;
    copyText(d.title, sizeof(d.title), one >= 0 ? f.item[one].name : folderTitle(f));
    d.icon = one >= 0 ? f.item[one].icon : iconOf(k, p);
    static const char* const KIND[ICONS] = {"", "Folder", "Folder", "Folder", "Folder", "Folder", "Folder", "Folder", "File", "Text", "Picture", "Sound", "Video", "Web page"};
    row("Kind", d.icon < ICONS && KIND[d.icon] ? KIND[d.icon] : "Folder");
    char where[sizeof(Path)];
    copyText(where, sizeof(where), p);
    uint32_t l = static_cast<uint32_t>(strlen(where));
    while (l > 1 && where[l] != '/') l--;
    where[l] = '\0';
    row("In", where);
    humanSize(size, sizeof(size), FileSystem::usage(k));
    if (k->dir) { int in = 0; for (const Node* c = k->child; c; c = c->next) in++; formatText(t, sizeof(t), "%s, %d inside", size, in); } else formatText(t, sizeof(t), "%s (%u bytes)", size, static_cast<uint32_t>(fileSize(k)));
    row("Size", t);
    DateTime w = splitTime(clockLocal(k->mtime));
    formatText(t, sizeof(t), "%d %s %d, %02d:%02d", w.day, MONTHS[w.month - 1], w.year, w.hour, w.minute);
    row("Changed", t);
    row("Owner", userName(k->uid));
    formatText(t, sizeof(t), "%s, %s", FileSystem::may(k, FileSystem::R) ? "read" : "not read", FileSystem::may(k, FileSystem::W) ? "change" : "not change");
    row("You may", t);
    openDialog(d);
}

// ---------------------------------------------------------------------------
// Menu and keys
// ---------------------------------------------------------------------------
void folderMenu(Folder& f, int i, int x, int y) {
    folderNamed(f, true);
    g_on = &f;
    if (i >= 0 && !f.item[i].picked) only(f, i);
    if (i < 0) none(f);
    f.at = i;
    paint(f.area);
    const uint8_t held = g_held.len ? 0 : M_OFF;
    if (folderIsTrash(f)) {
        if (i >= 0) { const MenuItem M[] = {{"Restore", "", FA_RESTORE, 0}, {"Properties", "", FA_ABOUT, 0}, {"Delete forever", "Del", FA_DESTROY, M_LINE | M_RED}}; popup(M, 3, x, y); }
        else { const MenuItem M[] = {{"Select all", "Ctrl+A", FA_ALL, static_cast<uint8_t>(f.count ? 0 : M_OFF)}, {"Empty the trash", "", FA_EMPTY, static_cast<uint8_t>(M_LINE | M_RED | (f.count ? 0 : M_OFF))}}; popup(M, 2, x, y); }
        return;
    }
    if (i >= 0 && f.item[i].fixed) {
        bool trash = f.item[i].icon == I_TRASH || f.item[i].icon == I_TRASHFULL;
        const MenuItem M[] = {{"Open", "Enter", FA_OPEN, 0}, {"Empty the trash", "", FA_EMPTY, static_cast<uint8_t>(M_LINE | M_RED | (trashFull() ? 0 : M_OFF))}};
        popup(M, trash ? 2 : 1, x, y);
        return;
    }
    if (i >= 0) {
        const bool many = pickedCount(f) > 1, picture = f.item[i].icon == I_IMAGE;
        MenuItem m[10];
        int n = 0;
        m[n++] = {"Open", "Enter", FA_OPEN, 0};
        if (f.item[i].dir && !many) m[n++] = {"Open in terminal", "", FA_TERMINAL, 0};
        if (picture && !many) m[n++] = {"Use as background", "", FA_PICTURE, 0};
        m[n++] = {"Cut", "Ctrl+X", FA_CUT, M_LINE};
        m[n++] = {"Copy", "Ctrl+C", FA_COPY, 0};
        m[n++] = {"Rename", "F2", FA_NAME, static_cast<uint8_t>(M_LINE | (many ? M_OFF : 0))};
        { AsUser me; m[n++] = {onStick(f.path) ? "Delete forever" : "Move to trash", "Del", FA_TRASH, M_RED}; }
        m[n++] = {"Properties", "", FA_ABOUT, M_LINE};
        popup(m, n, x, y);
        return;
    }
    const uint8_t may = f.problem ? M_OFF : 0;
    MenuItem m[10];
    int n = 0;
    m[n++] = {"New folder", "Ctrl+Shift+N", FA_FOLDER, may};
    m[n++] = {"New text file", "", FA_TEXT, may};
    m[n++] = {"Paste", "Ctrl+V", FA_PASTE, static_cast<uint8_t>(M_LINE | held | may)};
    m[n++] = {"Select all", "Ctrl+A", FA_ALL, 0};
    if (f.desk) m[n++] = {"Arrange icons", "", FA_ARRANGE, 0};
    m[n++] = {"Open in terminal", "", FA_TERMINAL, M_LINE};
    if (f.desk) m[n++] = {"Change background", "", FA_WALL, 0};
    if (f.desk) m[n++] = {"Settings", "", FA_SETTINGS, 0};
    m[n++] = {"Properties", "", FA_ABOUT, static_cast<uint8_t>(f.desk ? 0 : M_LINE)};
    if (f.desk) { g_wantCol = (x - f.area.x) / cellW(); g_wantRow = (y - f.area.y) / cellH(); }
    popup(m, n, x, y);
}
void fileAct(int act) {
    if (act == FA_EMPTYNOW) { emptyTrash(); return; }
    if (act == FA_EMPTY) {
        Dialog d;
        memset(&d, 0, sizeof(d));
        copyText(d.title, sizeof(d.title), "Empty the trash?");
        copyText(d.text[d.lines++][0], 96, "What is in it is gone for good.");
        d.yes = "Empty"; d.act = FA_EMPTYNOW; d.icon = I_TRASHFULL;
        openDialog(d);
        return;
    }
    Folder* f = g_on;
    if (!f) return;
    if (act != FA_FOLDER && act != FA_TEXT && act != FA_PASTE) g_wantCol = -1;
    switch (act) {
        case FA_OPEN: {
            int first = f->at;
            if (f->desk) { for (int i = 0, n = 0; i < f->count && n < 5; i++) if (f->item[i].picked) { n++; folderOpenItem(*f, i); } }
            else folderOpenItem(*f, first);
            break;
        }
        case FA_TERMINAL: {
            Path p;
            if (f->at >= 0 && f->item[f->at].dir) join(p, f->path, f->item[f->at].name); else copyText(p, sizeof(p), f->path);
            command("cd", p, "; clear");
            break;
        }
        case FA_FOLDER: create(*f, true); break;
        case FA_TEXT: create(*f, false); break;
        case FA_PASTE: paste(*f); break;
        case FA_CUT: hold(*f, true); break;
        case FA_COPY: hold(*f, false); break;
        case FA_NAME: rename(*f, f->at); break;
        case FA_TRASH: folderTrash(*f); break;
        case FA_ABOUT: about(*f); break;
        case FA_ALL: for (int i = 0; i < f->count; i++) f->item[i].picked = true; paint(f->area); break;
        case FA_ARRANGE: for (int i = 0; i < f->count; i++) f->item[i].col = f->item[i].row = -1; place(*f); paint(f->area); break;
        case FA_WALL: nextWallpaper(); break;
        case FA_SETTINGS: openSettings(); break;
        case FA_PICTURE: { Path p; join(p, f->path, f->item[f->at].name); if (!wallpaperFrom(p)) deskSay("This picture cannot be shown"); break; }
        case FA_RESTORE: eachPicked(*f, restore, nullptr, "Not restored"); break;
        case FA_DESTROY: {
            Dialog d;
            memset(&d, 0, sizeof(d));
            int n = pickedCount(*f);
            if (!n) return;
            if (n == 1) copyText(d.title, sizeof(d.title), "Delete it forever?"); else formatText(d.title, sizeof(d.title), "Delete %d items forever?", n);
            for (int i = 0; n == 1 && i < f->count; i++) if (f->item[i].picked) copyText(d.text[d.lines][0], 96, f->item[i].name);
            if (n == 1) d.lines++;
            copyText(d.text[d.lines++][0], 96, "It cannot be brought back.");
            d.yes = "Delete"; d.act = FA_DESTROYNOW; d.icon = I_TRASHFULL;
            openDialog(d);
            break;
        }
        case FA_DESTROYNOW: eachPicked(*f, destroy, nullptr, "Not deleted"); break;
        default: break;
    }
}
static void walk(Folder& f, int dx, int dy) {
    if (!f.count) return;
    if (f.at < 0) { only(f, 0); return; }
    if (!f.desk) { int to = f.at + dx + dy * columnsOf(f); if (to >= 0 && to < f.count) only(f, to); return; }
    int best = 1 << 30, to = -1;
    const Item& a = f.item[f.at];
    for (int i = 0; i < f.count; i++) {
        int x = f.item[i].col - a.col, y = f.item[i].row - a.row, on = x * dx + y * dy, off = x * dy + y * dx;
        if (off < 0) off = -off;
        if (on > 0 && on * 2 + off * 5 < best) { best = on * 2 + off * 5; to = i; }
    }
    if (to >= 0) only(f, to);
}
void folderKey(Folder& f, char k) {
    if (f.naming >= 0) { nameKey(f, k); return; }
    uint8_t u = static_cast<uint8_t>(k);
    g_on = &f;
    g_wantCol = -1;
    if (k == '\n') { if (f.at >= 0) folderOpenItem(f, f.at); return; }
    if (u == KEY_NAME) { rename(f, f.at); return; }
    if (k == KEY_DEL) { if (folderIsTrash(f)) fileAct(FA_DESTROY); else folderTrash(f); return; }
    if (k == '\b' && !f.desk) { folderUp(f); paint({0, 0, W, H}); return; }
    if (u == KEY_BACK && !f.desk) { folderBack(f); paint({0, 0, W, H}); return; }
    if (u == KEY_CTRL + 3) { hold(f, false); return; }
    if (u == KEY_CTRL + 24) { hold(f, true); return; }
    if (u == KEY_CTRL + 22) { paste(f); return; }
    if (u == KEY_CTRL + 14 && keyShift()) { create(f, true); return; }
    if (k == KEY_HOME && keyCtrl()) { fileAct(FA_ALL); return; }
    if (k == KEY_LEFT) walk(f, -1, 0);
    else if (k == KEY_RIGHT) walk(f, 1, 0);
    else if (k == KEY_UP) walk(f, 0, -1);
    else if (k == KEY_DOWN) walk(f, 0, 1);
    else if (k == KEY_HOME) { if (f.count) only(f, 0); }
    else if (k == KEY_END) { if (f.count) only(f, f.count - 1); }
    else if (k == 27) { none(f); f.at = -1; }
    else if (u > ' ' && u < 0x7F) { // the next one that starts like this
        for (int i = 1; i <= f.count; i++) { int at = (f.at < 0 ? i - 1 : f.at + i) % f.count; if (lowerChar(f.item[at].name[0]) == lowerChar(k)) { only(f, at); break; } }
    } else return;
    paint(f.area);
}
}
