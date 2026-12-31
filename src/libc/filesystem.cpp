#include <fence.hpp>
#include <filesystem.hpp>
#include <clock.hpp>
#include <stick.hpp>
#include <pagefile.hpp>
#include <string.hpp>
#include <text.hpp>

FileSystem g_fs;
Cred g_cred = {0, 0, true};

static const uint32_t NAME_MAX_LEN = 255;
static const char* const E_NOENT = "No such file or directory";
static const char* const E_NOTDIR = "Not a directory";
static const char* const E_ISDIR = "Is a directory";
static const char* const E_EXIST = "File exists";
static const char* const E_NOMEM = "Cannot allocate memory";
static const char* const E_NAME = "File name too long";
static const char* const E_BUSY = "Device or resource busy";
static const char* const E_PERM = "Operation not permitted";
static const char* const E_ACCES = "Permission denied";
static const char* const E_NOSPC = "No space left on device";

bool FileSystem::may(const Node* n, int want) {
    if (g_fence && !fenceLets(n, want)) return false;
    if (g_cred.uid == 0) return !(want & X) || n->dir || (n->mode & 0111);
    int bits = n->uid == g_cred.uid ? n->mode >> 6 : n->gid == g_cred.gid ? n->mode >> 3 : n->mode;
    return (bits & want) == want;
}
const char* FileSystem::missing() const { return denied ? E_ACCES : E_NOENT; }
FsWalk::~FsWalk() {
    if (--g_fs.walkers) return;
    while (Node* n = g_fs.graveyard) { g_fs.graveyard = n->next; n->next = nullptr; g_fs.destroy(n); }
}

void FileSystem::init() {
    rootNode = cwdNode = nullptr;
    nodes = changes = 0;
    walkers = 0;
    graveyard = nullptr;
    denied = false;
    rootNode = addNode(nullptr, "/", true);
    if (!rootNode) return;
    rootNode->parent = rootNode;
    setCwd(rootNode);
}

Node* FileSystem::lookup(const Node* dir, const char* name, uint32_t len) const {
    for (Node* n = dir->child; n; n = n->next) {
        uint32_t i = 0;
        while (i < len && n->name[i] == name[i]) i++;
        if (i == len && !n->name[i]) return n;
    }
    return nullptr;
}

Node* FileSystem::walk(Node* at, const char* path, bool follow, int depth) const {
    if (*path == '/') at = rootNode;
    while (*path) {
        while (*path == '/') path++;
        uint32_t len = 0;
        while (path[len] && path[len] != '/') len++;
        if (!len) break;
        if (!at->dir) return nullptr;
        if (!may(at, X)) { denied = true; return nullptr; }
        Node* dir = at;
        if (len == 2 && path[0] == '.' && path[1] == '.') at = at->parent;
        else if (!(len == 1 && path[0] == '.')) at = lookup(at, path, len);
        if (!at) return nullptr;
        path += len;
        if (at->link && (follow || *path == '/')) {
            at = depth < 20 && at->data.len ? walk(dir, at->data.text(), true, depth + 1) : nullptr;
            if (!at) return nullptr;
        }
        if (*path == '/' && !at->dir) return nullptr; // "file/" is not a file
    }
    return at;
}
Node* FileSystem::find(const char* path, bool follow) const {
    denied = false;
    if (!rootNode || !*path) return nullptr;
    return walk(cwdNode, path, follow, 0);
}
const char* FileSystem::symlink(const char* target, const char* path) {
    if (find(path, false)) return E_EXIST;
    if (denied) return E_ACCES;
    char name[NAME_MAX_LEN + 1];
    Node* dir;
    if (const char* e = findParent(path, &dir, name)) return e;
    if (dir->special || stickOf(dir)) return E_PERM; // FAT knows no links
    if (!may(dir, W | X)) return E_ACCES;
    Node* n = addNode(dir, name, false);
    if (!n || !n->data.append(target)) return E_NOMEM;
    n->link = true;
    n->mode = 0777;
    return nullptr;
}
static bool opened(const Node* n) { if (n->opens) return true; for (const Node* c = n->child; c; c = c->next) if (opened(c)) return true; return false; }
void FileSystem::changed(Node* n) {
    g_fs.changes++;
    n->made = false;
    if (n->kept) { kfree(n->kept); n->kept = nullptr; }
    stickChanged(n);
}
Node* FileSystem::plant(Node* dir, const char* name, bool isDir) {
    const int64_t time = dir->mtime;
    Node* n = addNode(dir, name, isDir);
    dir->mtime = time;
    return n;
}
bool FileSystem::uproot(Node* n) {
    unlink(n);
    if (walkers || inUse(n) || opened(n)) return false;
    destroy(n);
    return true;
}
static void markMade(Node* n) { n->made = true; for (Node* c = n->child; c; c = c->next) markMade(c); }
void FileSystem::allMade() { markMade(rootNode); }
void FileSystem::drop(Node* n) { if (--n->opens == 0 && n->gone) destroy(n); }

const char* FileSystem::baseName(const char* path) {
    const char* b = path;
    for (const char* p = path; *p; p++) if (*p == '/' && p[1] && p[1] != '/') b = p + 1;
    return b;
}

const char* FileSystem::findParent(const char* path, Node** dir, char* name) const {
    uint32_t end = static_cast<uint32_t>(strlen(path));
    while (end > 1 && path[end - 1] == '/') end--;
    uint32_t start = end;
    while (start && path[start - 1] != '/') start--;
    if (end == start || end - start > NAME_MAX_LEN) return end == start ? E_NOENT : E_NAME;
    memcpy(name, path + start, end - start);
    name[end - start] = '\0';
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) return E_EXIST;
    if (start == 0) { *dir = cwdNode; return *dir ? nullptr : E_NOENT; }
    char parent[PATH_MAX_LEN];
    if (start >= sizeof(parent)) return E_NAME;
    memcpy(parent, path, start);
    parent[start] = '\0';
    *dir = find(parent);
    if (!*dir) return missing();
    return (*dir)->dir ? nullptr : E_NOTDIR;
}

Node* FileSystem::addNode(Node* dir, const char* name, bool isDir) {
    Node* n = static_cast<Node*>(kmalloc(sizeof(Node)));
    uint32_t len = static_cast<uint32_t>(strlen(name));
    char* copy = static_cast<char*>(kmalloc(len + 1));
    if (!n || !copy) { kfree(n); kfree(copy); return nullptr; }
    memset(n, 0, sizeof(Node));
    memcpy(copy, name, len + 1);
    n->name = copy;
    n->dir = isDir;
    static uint32_t last = 1;
    n->ino = ++last;
    n->mode = isDir ? 0755 : 0644;
    n->uid = g_cred.uid;
    n->gid = g_cred.gid;
    n->mtime = clockUnixTime();
    n->data.limit = bigLimit();
    n->parent = dir;
    nodes++;
    changes++;
    if (dir) {
        Node** at = &dir->child;
        while (*at && strcmp((*at)->name, copy) < 0) at = &(*at)->next;
        n->next = *at;
        *at = n;
        dir->mtime = n->mtime;
        if (g_fence) fenceMade(dir, name);
    }
    return n;
}

void FileSystem::unlink(Node* n) {
    for (Node** at = &n->parent->child; *at; at = &(*at)->next)
        if (*at == n) { *at = n->next; break; }
    n->parent->mtime = clockUnixTime();
    changes++;
    n->next = nullptr;
}

void FileSystem::destroy(Node* n) {
    if (walkers) { n->next = graveyard; graveyard = n; return; }
    if (n->opens) { n->gone = true; if (!n->dir) stickGone(n); n->parent = rootNode; n->next = nullptr; if (!n->dir) return; }
    while (n->child) {
        Node* c = n->child;
        n->child = c->next;
        destroy(c);
    }
    stickGone(n);
    if (n->opens) return;
    n->data.release();
    kfree(n->kept);
    kfree(n->name);
    kfree(n);
    nodes--;
}

bool FileSystem::isInside(const Node* n, const Node* dir) const {
    for (;; n = n->parent) {
        if (n == dir) return true;
        if (n == n->parent) return false;
    }
}

bool FileSystem::inUse(const Node* n) {
    if (n->users) return true;
    for (const Node* c = n->child; c; c = c->next) if (c->dir && inUse(c)) return true;
    return false;
}
// Deleting or renaming an entry needs write access to its directory.
const char* FileSystem::mayRemove(const Node* n) const {
    const Node* dir = n->parent;
    if (n == rootNode || n->special || dir->special) return E_PERM;
    if (!may(dir, W | X) || !fenceMoves(n)) return E_ACCES;
    if ((dir->mode & 01000) && g_cred.uid && g_cred.uid != n->uid && g_cred.uid != dir->uid) return E_PERM;
    return nullptr;
}

const char* FileSystem::chown(const char* path, int uid, int gid) {
    Node* n = find(path);
    if (!n) return missing();
    if (g_cred.uid) return E_PERM;
    if (uid >= 0) n->uid = static_cast<uint16_t>(uid);
    if (gid >= 0) n->gid = static_cast<uint16_t>(gid);
    changes++;
    n->made = false;
    return nullptr;
}
const char* FileSystem::chmod(Node* n, uint16_t mode) {
    if (g_cred.uid && g_cred.uid != n->uid) return E_PERM;
    if (!fenceLets(n, W)) return E_ACCES;
    n->mode = mode;
    changes++;
    n->made = false;
    return nullptr;
}

const char* FileSystem::chdir(const char* path) {
    Node* n = find(path);
    if (!n) return missing();
    if (!n->dir) return E_NOTDIR;
    if (!may(n, X)) return E_ACCES;
    setCwd(n);
    return nullptr;
}

const char* FileSystem::mkdir(const char* path, bool parents) {
    char part[PATH_MAX_LEN];
    if (parents) {
        // Create every missing prefix, then fall through for the full path.
        for (uint32_t i = 0; path[i]; i++) {
            if (i + 1 >= sizeof(part)) return E_NAME;
            part[i] = path[i];
            part[i + 1] = '\0';
            if (path[i + 1] == '/' && path[i] != '/' && !find(part)) {
                const char* e = mkdir(part);
                if (e) return e;
            }
        }
    }
    Node* n = find(path);
    if (!n && !denied) n = find(path, false);
    if (n) return parents && n->dir ? nullptr : E_EXIST;
    if (denied) return E_ACCES;
    char name[NAME_MAX_LEN + 1];
    Node* dir;
    const char* e = findParent(path, &dir, name);
    if (e) return e;
    if (dir->special) return E_PERM;
    if (!may(dir, W | X)) return E_ACCES;
    return addNode(dir, name, true) ? nullptr : E_NOMEM;
}

const char* FileSystem::remove(const char* path, bool recursive) {
    Node* n = find(path, false);
    if (!n) return missing();
    if (n->dir && !recursive) return E_ISDIR;
    if (const char* e = mayRemove(n)) return e;
    if (inUse(n)) return E_BUSY;
    if (n->child && g_cred.uid) { // everything below must be removable too
        if (!may(n, R | W | X)) return E_ACCES;
        for (const Node* c = n->child; c; c = c->next) {
            if (const char* e = mayRemove(c)) return e;
            if (c->child && !may(c, R | W | X)) return E_ACCES;
        }
        while (Node* c = n->child) { // deeper levels check themselves
            char below[PATH_MAX_LEN];
            pathOf(c, below);
            if (const char* e = remove(below, true)) return e;
        }
    }
    stickCut(n);
    unlink(n);
    destroy(n);
    return nullptr;
}

const char* FileSystem::rmdir(const char* path) {
    Node* n = find(path, false);
    if (!n) return missing();
    if (!n->dir) return E_NOTDIR;
    if (n->child) return "Directory not empty";
    return remove(path, true);
}

const char* FileSystem::write(const char* path, const void* data, size_t len, bool append) {
    Node* n = find(path);
    if (n && n->dir) return E_ISDIR;
    if (n && (!may(n, W) || (n->special && !(n->mode & 0222)))) return E_ACCES;
    if (!n && denied) return E_ACCES;
    if (n && n->special) {
        if (n->sink && len) n->sink(static_cast<const char*>(data), len);
        return nullptr;
    }
    if (!n) {
        if (find(path, false)) return E_NOENT; // a link to nothing
        uint32_t l = static_cast<uint32_t>(strlen(path));
        if (l && path[l - 1] == '/') return E_ISDIR;
        char name[NAME_MAX_LEN + 1];
        Node* dir;
        const char* e = findParent(path, &dir, name);
        if (e) return e;
        if (dir->special) return E_PERM;
        if (!may(dir, W | X)) return E_ACCES;
        n = addNode(dir, name, false);
        if (!n) return E_NOMEM;
    }
    if (append && stickOnly(n)) {
        hold(n);
        const char* e = stickLoad(n);
        const bool gone = n->gone;
        drop(n);
        if (e || gone) return e ? e : E_NOENT;
    }
    n->mtime = clockUnixTime();
    stickFresh(n);
    changed(n);
    if (append) return !len || n->data.append(data, len) ? nullptr : E_NOSPC;
    // Build the new contents first: data may point into the old ones.
    Buffer fresh;
    fresh.limit = n->data.limit;
    if (len && !fresh.append(data, len)) return E_NOSPC;
    n->data.release();
    n->data = fresh;
    return nullptr;
}

const char* FileSystem::writeText(const char* path, const char* text) { return write(path, text, strlen(text)); }

const char* FileSystem::read(const char* path, Buffer& out) const {
    Node* n = find(path);
    if (!n) return missing();
    if (n->dir) return E_ISDIR;
    if (!may(n, R)) return E_ACCES;
    if (n->special) { if (n->read) n->read(out); return nullptr; }
    return stickRead(n, out);
}

const char* FileSystem::copyInto(Node* from, Node* dir, const char* name) {
    Node* to = lookup(dir, name, static_cast<uint32_t>(strlen(name)));
    if (to == from) return "source and destination are the same file";
    if (to && to->dir != from->dir) return to->dir ? E_ISDIR : E_NOTDIR;
    if (!may(from, from->dir ? R | X : R)) return E_ACCES;
    if (to && !to->dir && (!may(to, W) || !(to->mode & 0222))) return E_ACCES;
    if (to && to->special && !to->dir) {
        if (!to->sink) return nullptr;
        Buffer b;
        const char* e = nullptr;
        if (!from->special) e = stickRead(from, b); else if (from->read) from->read(b);
        if (!e && b.len) to->sink(b.text(), b.len);
        b.release();
        return e;
    }
    if (dir->special) return E_PERM;
    if (!to && !may(dir, W | X)) return E_ACCES;
    if (from->link && stickOf(dir)) return "A stick cannot hold links";
    if (!to) to = addNode(dir, name, from->dir);
    if (!to) return E_NOMEM;
    to->link = from->link;
    if (!from->special) to->mode = from->mode;
    if (from->dir) {
        for (Node* c = from->child; c; c = c->next) {
            const char* e = copyInto(c, to, c->name);
            if (e) return e;
        }
        return nullptr;
    }
    Buffer fresh;                       // reading from a stick takes a while: all of it, then the exchange
    fresh.limit = to->data.limit;
    const char* e = nullptr;
    if (!from->special) e = stickRead(from, fresh); else if (from->read) from->read(fresh);
    if (e) { fresh.release(); return e; }
    to->data.release();
    to->data = fresh;
    to->mtime = clockUnixTime();
    stickFresh(to);
    changed(to);
    return nullptr;
}

const char* FileSystem::copy(const char* from, const char* to, bool recursive) {
    FsWalk walk;
    Node* src = find(from);
    if (!src) return missing();
    if (src->dir && !recursive) return "omitting directory (use -r)";
    Node* dst = find(to);
    if (dst && dst->dir) {
        if (src->dir && isInside(dst, src)) return "cannot copy a directory into itself";
        return copyInto(src, dst, src == rootNode ? "root" : src->name);
    }
    char name[NAME_MAX_LEN + 1];
    Node* dir;
    const char* e = findParent(to, &dir, name);
    if (e) return e;
    if (src->dir && isInside(dir, src)) return "cannot copy a directory into itself";
    return copyInto(src, dir, name);
}

const char* FileSystem::move(const char* from, const char* to) {
    Node* src = find(from, false);
    if (!src) return missing();
    if (const char* e = mayRemove(src)) return e;
    char name[NAME_MAX_LEN + 1];
    Node* dir = find(to);
    if (dir && dir->dir) copyText(name, sizeof(name), src->name);
    else {
        const char* e = findParent(to, &dir, name);
        if (e) return e;
    }
    if (dir->special) return E_PERM;
    if (!may(dir, W | X)) return E_ACCES;
    if (src->dir && isInside(dir, src)) return "cannot move a directory into itself";
    Node* old = lookup(dir, name, static_cast<uint32_t>(strlen(name)));
    if (old == src) return nullptr;
    if (old) {
        if (old->dir != src->dir) return old->dir ? E_ISDIR : E_NOTDIR;
        if (old->child) return "Directory not empty";
        if (const char* e = mayRemove(old)) return e;
        if (inUse(old)) return E_BUSY;
    }
    if (stickOf(src) != stickOf(dir)) { // to or from a stick: a copy, and then the old one goes
        FsWalk walk;
        if (const char* e = copyInto(src, dir, name)) {
            Node* half = old ? nullptr : lookup(dir, name, static_cast<uint32_t>(strlen(name)));
            if (half) { stickCut(half); unlink(half); destroy(half); }
            return e;
        }
        return remove(from, true);
    }
    char* copy = static_cast<char*>(kmalloc(strlen(name) + 1));
    if (!copy) return E_NOMEM;
    memcpy(copy, name, strlen(name) + 1);
    stickMoved(src);
    if (g_fence) fenceMade(dir, name);
    if (old) { stickCut(old); unlink(old); destroy(old); }
    unlink(src);
    kfree(src->name);
    src->name = copy;
    src->parent = dir;
    Node** at = &dir->child;
    while (*at && strcmp((*at)->name, copy) < 0) at = &(*at)->next;
    src->next = *at;
    *at = src;
    dir->mtime = clockUnixTime();
    src->made = false;
    changes++;
    return nullptr;
}

const char* FileSystem::touch(const char* path) {
    Node* n = find(path);
    if (n && g_cred.uid && g_cred.uid != n->uid && !may(n, W)) return E_ACCES;
    if (n) { n->mtime = clockUnixTime(); changes++; return nullptr; }
    return write(path, "", 0);
}

bool FileSystem::addSpecial(const char* path, void (*reader)(Buffer&), uint16_t mode, void (*sink)(const char*, size_t)) {
    if (find(path) || write(path, "", 0)) return false;
    Node* n = find(path);
    n->special = true;
    n->read = reader;
    n->sink = sink;
    n->mode = mode;
    return true;
}

void FileSystem::pathOf(const Node* n, char* out) const {
    char tmp[PATH_MAX_LEN];
    uint32_t at = sizeof(tmp) - 1;
    tmp[at] = '\0';
    for (; n != rootNode; n = n->parent) {
        uint32_t len = static_cast<uint32_t>(strlen(n->name));
        if (len + 1 > at) break;
        at -= len;
        memcpy(tmp + at, n->name, len);
        tmp[--at] = '/';
    }
    if (at == sizeof(tmp) - 1) tmp[--at] = '/';
    copyText(out, PATH_MAX_LEN, tmp + at);
}

uint64_t FileSystem::usage(const Node* n) {
    uint64_t total = fileSize(n);
    for (const Node* c = n->child; c; c = c->next) total += usage(c);
    return total;
}

// For the browser (pagefile.hpp).
bool pageRead(const char* path, Buffer& out) { return !g_fs.read(path, out); }
bool pageWrite(const char* path, const Buffer& data) { return !g_fs.write(path, data.text(), data.len); }
bool pageThere(const char* path) { return g_fs.find(path) != nullptr; }
int pageFolder(const char* dir, PageFile* out, int most) {
    const Node* n = g_fs.find(dir);
    int count = 0;
    if (!n || !n->dir || !FileSystem::may(n, FileSystem::R)) return 0;
    for (const Node* c = n->child; c; c = c->next) {
        if (c->dir || c->name[0] == '.' || strlen(c->name) >= sizeof(out->name)) continue;
        int at = count;
        while (at && out[at - 1].time < c->mtime) at--;
        if (at >= most) continue;
        if (count < most) count++;
        for (int i = count - 1; i > at; i--) out[i] = out[i - 1];
        copyText(out[at].name, sizeof(out->name), c->name);
        out[at].size = fileSize(c);
        out[at].time = c->mtime;
    }
    return count;
}
bool pageSave(const char* dir, const char* path, const Buffer& data) { g_fs.mkdir(dir, true); return pageWrite(path, data); }
