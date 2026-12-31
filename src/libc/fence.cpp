#include <fence.hpp>
#include <heap.hpp>
#include <linux.hpp>
#include <shell.hpp>
#include <string.hpp>
#include <text.hpp>
#include <console.hpp>

// See fence.hpp. The rules of the user are lines in RULES: program, tab, and "everything",
// "offline" or a place.

Fence* g_fence;                             // of the running task; null: no fence (filesystem.hpp)
static const char RULES[] = "/etc/mrhakos/allow";

static bool named(const Node* n, const char* name) { return !strcmp(n->name, name); }
static bool isTop(const Node* n) { return n->parent && n->parent == g_fs.root(); }
static bool isHome(const Node* n) { return n->dir && n->parent && (isTop(n) ? named(n, "root") : isTop(n->parent) && named(n->parent, "home")); }
// The closed place that holds n, or null.
static const Node* closedPlace(const Node* n, const Node* openHome) {
    static const char* const SECRETS[] = {".ssh", ".gnupg", ".netrc", ".git-credentials", ".password-store", ".aws", ".kube", ".docker", ".mozilla"};
    const Node* found = nullptr;
    for (const Node* c = n; c && c->parent && c != g_fs.root(); c = c->parent) {
        const Node* p = c->parent;
        if (isTop(p) && named(p, "media")) found = c;
        else if (isTop(p) && named(p, "etc")) { if (named(c, "mrhakos") || named(c, "shadow")) found = c; }
        else if (named(c, "Trash") && named(p, "share")) found = c;
        else if (isHome(p)) {
            if (c->name[0] != '.') { if (p != openHome || c->dir) found = c; }
            else for (const char* s : SECRETS) if (named(c, s)) found = c;
        }
    }
    return found;
}
static bool granted(const Fence* f, const Node* n) {
    for (const Node* c = n; c && c->parent && c != g_fs.root(); c = c->parent)
        for (int i = 0; i < f->count; i++) if (f->grants[i].dir == c->parent && named(c, f->grants[i].name)) return true;
    return false;
}
static bool isBelow(const Node* n, const Node* dir) { for (; n; n = n == g_fs.root() ? nullptr : n->parent) if (n == dir) return true; return false; }

bool fenceLets(const Node* n, int want) {
    Fence* f = g_fence;
    if (!f || f->all) return true;
    const Node* place = closedPlace(n, f->home);
    if (!place || granted(f, n)) return true;
    if (n->dir && !(want & FileSystem::R)) // the way to something open, and room for a new file that was named
        for (int i = 0; i < f->count; i++) if (f->grants[i].dir == n || (!(want & FileSystem::W) && isBelow(f->grants[i].dir, n))) return true;
    char path[FileSystem::PATH_MAX_LEN];
    g_fs.pathOf(place, path);
    if (strlen(path) >= sizeof(f->kept[0])) copyText(path + sizeof(f->kept[0]) - 4, 4, "...");
    for (int i = 0; i < f->keeps; i++) if (!strcmp(f->kept[i], path)) return false;
    if (f->keeps < 3) copyText(f->kept[f->keeps++], sizeof(f->kept[0]), path);
    return false;
}
bool fenceMoves(const Node* n) {
    if (!g_fence || g_fence->all) return true;
    if (isHome(n) || (isTop(n) && (named(n, "home") || named(n, "media") || named(n, "etc")))) return false; // closed places are known by where they are
    return fenceLets(n, FileSystem::W);
}

static void grant(Fence* f, Node* dir, const char* name) {
    if (f->count == f->room) {
        const int room = f->room ? f->room * 2 : 8;
        Grant* g = static_cast<Grant*>(kmalloc(static_cast<size_t>(room) * sizeof(Grant)));
        if (!g) return;
        if (f->count) memcpy(static_cast<void*>(g), f->grants, static_cast<size_t>(f->count) * sizeof(Grant));
        kfree(f->grants);
        f->grants = g; f->room = room;
    }
    char* copy = static_cast<char*>(kmalloc(strlen(name) + 1));
    if (!copy) return;
    memcpy(copy, name, strlen(name) + 1);
    FileSystem::hold(dir);
    f->grants[f->count++] = {dir, copy};
}
static void grant(Fence* f, Node* n) { if (n->parent && n != g_fs.root() && !granted(f, n)) grant(f, n->parent, n->name); }
void fenceMade(Node* dir, const char* name) {
    Fence* f = g_fence;
    if (!f || f->all) return;
    Node made = {};
    made.name = const_cast<char*>(name); made.parent = dir; made.dir = true;
    if (closedPlace(&made, f->home) && !granted(f, &made)) grant(f, dir, name);
}

// A program or source text needs what lies next to it, or, in X/bin, all of X. Not in the folders where
// everything comes together.
static bool ownFolder(const Fence* f, const Node* dir) {
    static const char* const SHARED[] = {"Desktop", "Documents", "Downloads", "Music", "Pictures", "Videos"};
    if (!dir->parent || dir == g_fs.root() || !closedPlace(dir, f->home) || (isTop(dir->parent) && named(dir->parent, "media"))) return false;
    if (isHome(dir->parent)) for (const char* s : SHARED) if (named(dir, s)) return false;
    return true;
}
static void beside(Fence* f, const Node* n) {
    Node* dir = n->parent;
    if (n->dir || !ownFolder(f, dir)) return;
    grant(f, named(dir, "bin") && ownFolder(f, dir->parent) ? dir->parent : dir);
}
// A word of the command line that names something in a closed place opens it.
static void openWord(Fence* f, const char* word, bool first) {
    if (word[0] == '-') { // --to=PLACE, -I/PLACE
        while (*word && *word != '=' && *word != '/') word++;
        if (*word == '=') word++;
        first = false;
    }
    if (!*word || strlen(word) >= FileSystem::PATH_MAX_LEN) return;
    Node* n = g_fs.find(word);
    if (n) {
        const Node* place = closedPlace(n, f->home);
        if (!place) return;
        grant(f, n);
        if (first) beside(f, n);
        return;
    }
    char path[FileSystem::PATH_MAX_LEN]; // something new
    copyText(path, sizeof(path), word);
    size_t end = strlen(path);
    while (end > 1 && path[end - 1] == '/') path[--end] = '\0';
    while (end && path[end - 1] != '/') end--;
    if (!end) return;                   // in the folder it was started in
    char name[256];
    if (strlen(path + end) >= sizeof(name) || !path[end]) return;
    copyText(name, sizeof(name), path + end);
    path[end] = '\0';
    Node* dir = g_fs.find(path);
    Node made = {};
    if (!dir || !dir->dir) return;
    made.name = name; made.parent = dir; made.dir = true;
    if (closedPlace(&made, f->home)) grant(f, dir, name);
}

// Calls use(value) for each rule of this program; without a program for all, use(program, value).
template <typename F> static void eachRule(const Buffer& b, F use) {
    char line[1400];
    for (const char* p = b.text(); *p;) {
        size_t n = 0;
        for (; *p && *p != '\n'; p++) if (n + 1 < sizeof(line)) line[n++] = *p;
        line[n] = '\0';
        if (*p) p++;
        char* tab = line;
        while (*tab && *tab != '\t') tab++;
        if (!*tab) continue;
        *tab = '\0';
        use(line, tab + 1);
    }
}
static void readRules(Buffer& b) { AsRoot root; g_fs.read(RULES, b); }

Fence* fenceNew(const char* path, int argc, char** argv) {
    Fence* f = static_cast<Fence*>(kmalloc(sizeof(Fence)));
    if (!f) return nullptr;
    memset(static_cast<void*>(f), 0, sizeof(Fence));
    f->refs = 1;
    char full[FileSystem::PATH_MAX_LEN];
    Node* n = g_fs.find(path, false);
    if (n) g_fs.pathOf(n, full); else copyText(full, sizeof(full), path);
    if (strlen(full) < sizeof(f->program)) copyText(f->program, sizeof(f->program), full); // or it has no rules
    Node* at = g_fs.cwd();
    if (isHome(at)) f->home = at; // only compared, never followed
    else if (closedPlace(at, nullptr)) grant(f, at);
    if (n) { if (closedPlace(n, f->home)) grant(f, n); beside(f, n); }
    bool first = true;
    for (int i = 1; i < argc; i++) { openWord(f, argv[i], first); if (argv[i][0] != '-') first = false; }
    Buffer rules;
    readRules(rules);
    if (f->program[0]) eachRule(rules, [&](const char* who, const char* what) {
        if (strcmp(who, f->program)) return;
        if (!strcmp(what, "everything")) f->all = true;
        else if (!strcmp(what, "offline")) f->offline = true;
        else if (Node* place = g_fs.find(what)) grant(f, place);
    });
    rules.release();
    return f;
}
void fenceDrop(Fence* f) {
    if (!f || --f->refs) return;
    for (int i = 0; i < f->count; i++) { g_fs.drop(f->grants[i].dir); kfree(f->grants[i].name); }
    kfree(f->grants);
    kfree(f);
}
void fenceReport(const Fence* f, const char* path) {
    char at[256];
    const char* name = FileSystem::baseName(path);
    if (!linuxFind(name, at, sizeof(at)) || strcmp(at, path)) name = path; // as the user has to write it
    if (f->wanted) err("%s is set to offline and did not reach the network. To change that: allow %s online\n", name, name);
    if (!f->keeps) return;
    err("%s was kept out of", name);
    for (int i = 0; i < f->keeps; i++) err("%s %s", i ? "," : "", f->kept[i]);
    err(". Only if you trust it with that: allow %s %s\n", name, f->kept[0]);
}

// ---- The command ----
static bool programPath(const char* name, char* out) {
    char at[256];
    const char* path = name;
    bool slash = false;
    for (const char* p = name; *p; p++) if (*p == '/') slash = true;
    if (!slash) { if (!linuxFind(name, at, sizeof(at))) return false; path = at; }
    Node* n = g_fs.find(path, false);
    if (!n || n->dir) return false;
    char full[FileSystem::PATH_MAX_LEN];
    g_fs.pathOf(n, full);
    if (strlen(full) >= 256) return false;
    copyText(out, 256, full);
    return true;
}
int cmdAllow(int argc, char** argv) {
    Buffer rules;
    readRules(rules);
    if (argc == 1) {
        if (!rules.len) out("No program has more than the usual: the folder it is started in, what you name on its\ncommand line, and the network.\n");
        eachRule(rules, [](const char* who, const char* what) { out("%-28s %s\n", who, what); });
        rules.release();
        return 0;
    }
    const bool usual = !strcmp(argv[1], "-d");
    char who[256];
    if (argc < 3) { rules.release(); err("usage: allow [PROGRAM everything|offline|online|PLACE... | -d PROGRAM]\n"); return 2; }
    const char* name = argv[usual ? 2 : 1];
    if (!programPath(name, who)) {
        if (usual && strlen(name) < sizeof(who)) copyText(who, sizeof(who), name); // it may be gone
        else { rules.release(); err("allow: %s: there is no such program\n", name); return 1; }
    }
    Buffer now;
    int status = 0;
    bool online = false;
    Buffer add;
    for (int i = 2; i < argc && !usual; i++) {
        if (!strcmp(argv[i], "online")) { online = true; continue; }
        if (!strcmp(argv[i], "everything") || !strcmp(argv[i], "offline")) { appendFormat(add, "%s\t%s\n", who, argv[i]); continue; }
        Node* n = g_fs.find(argv[i]);
        char full[FileSystem::PATH_MAX_LEN];
        if (!n || n == g_fs.root()) { err("allow: %s: %s\n", argv[i], n ? "for all of it, say: everything" : g_fs.missing()); status = 1; continue; }
        g_fs.pathOf(n, full);
        bool odd = false;
        for (const char* p = full; *p; p++) if (*p == '\n' || *p == '\t') odd = true;
        if (odd) { err("allow: this name cannot be kept\n"); status = 1; continue; }
        appendFormat(add, "%s\t%s\n", who, full);
    }
    eachRule(rules, [&](const char* w, const char* what) {
        const bool his = !strcmp(w, who);
        if (his && (usual || (online && !strcmp(what, "offline")))) return;
        bool again = false;
        eachRule(add, [&](const char* w2, const char* what2) { if (!strcmp(w, w2) && !strcmp(what, what2)) again = true; });
        if (!again) appendFormat(now, "%s\t%s\n", w, what);
    });
    now.append(add.text(), add.len);
    {
        AsRoot root;
        g_fs.mkdir("/etc/mrhakos", true);
        if (const char* e = g_fs.write(RULES, now.text(), now.len)) { err("allow: %s\n", e); status = 1; }
        else g_fs.chmod(g_fs.find(RULES), 0644);
    }
    rules.release(); now.release(); add.release();
    return status;
}
