#include <desktop.hpp>
#include <top.hpp>
int cmdBrowser(int argc, char** argv);
static int cmdEdit(int argc, char** argv);
#include <aead.hpp>
#include <clock.hpp>
#include <crypto.hpp>
#include <editor.hpp>
#include <filesystem.hpp>
#include <stick.hpp>
#include <interrupts.hpp>
#include <kernel.hpp>
#include <nettools.hpp>
#include <shell.hpp>
#include <string.hpp>
#include <text.hpp>
#include <task.hpp>
#include <users.hpp>

// File, text and system commands. Each follows its Linux namesake for the
// options listed in its usage line and rejects the others.

// Collect single-letter options. allowed lists them; letters followed by ':'
// take a value. Stops at the first operand or "--". Returns its index, or -1.
struct Options { bool on[128]; const char* value[128]; };
static int parseOptions(int argc, char** argv, const char* allowed, Options& o) {
    memset(&o, 0, sizeof(o));
    // As in GNU tools, options may also follow the file names: move them forward.
    int front = 1;
    for (int i = 1; i < argc && strcmp(argv[i], "--"); i++) {
        if (argv[i][0] != '-' || !argv[i][1]) continue;
        int words = 1;
        for (const char* p = argv[i] + 1; *p; p++) {
            const char* a = allowed;
            while (*a && (*a != *p || *a == ':')) a++;
            if (*a && a[1] == ':') { if (!p[1] && i + 1 < argc) words = 2; break; }
        }
        for (int w = 0; w < words; w++, front++) {
            char* move = argv[i + w];
            for (int k = i + w; k > front; k--) argv[k] = argv[k - 1];
            argv[front] = move;
        }
        i += words - 1;
    }
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        if (strcmp(argv[i], "--") == 0) return i + 1;
        for (const char* p = argv[i] + 1; *p; p++) {
            const char* a = allowed;
            while (*a && (*a != *p || *a == ':')) a++;
            if (!*a || *p < 0) { err("%s: invalid option -- '%c'\n", argv[0], *p); usageError(argv[0]); return -1; }
            int k = *p;
            o.on[k] = true;
            if (a[1] != ':') continue;
            if (p[1]) o.value[k] = p + 1;
            else if (i + 1 < argc) o.value[k] = argv[++i];
            else { err("%s: option requires an argument -- '%c'\n", argv[0], *p); return -1; }
            break;
        }
    }
    return i;
}
static int complain(const char* command, const char* what, const char* problem) {
    err("%s: %s: %s\n", command, what, problem);
    return 1;
}

// Next line of data; false at the end. The newline is not included.
static bool nextLine(const Buffer& b, size_t* at, const char** line, uint32_t* len) {
    if (*at >= b.len) return false;
    *line = b.data + *at;
    size_t e = *at;
    while (e < b.len && b.data[e] != '\n') e++;
    *len = static_cast<uint32_t>(e - *at);
    *at = e + 1;
    return true;
}
static void outLine(const char* line, uint32_t len) { outBytes(line, len); outBytes("\n", 1); }

// ---------------------------------------------------------------------------
// Files
// ---------------------------------------------------------------------------
static void modeText(const Node* n, char t[11]) {
    static const char BITS[] = "rwxrwxrwx";
    t[0] = n->dir ? 'd' : n->link ? 'l' : '-';
    for (int i = 0; i < 9; i++) t[1 + i] = n->mode & (0400 >> i) ? BITS[i] : '-';
    if (n->mode & 01000) t[9] = n->mode & 1 ? 't' : 'T';
    t[10] = '\0';
}
static const char* nodeColor(const Node* n) { return !outIsTerminal() ? "" : n->dir ? "\033[1;34m" : n->link ? "\033[1;36m" : n->mode & 0111 ? "\033[1;32m" : ""; }
static uint64_t nodeSize(const Node* n) { return n->dir ? 4096 : fileSize(n); }

static void lsLong(const Node* n, const char* name, bool human) {
    char mode[11], size[16];
    modeText(n, mode);
    if (human) humanSize(size, sizeof(size), nodeSize(n)); else formatText(size, sizeof(size), "%u", static_cast<uint32_t>(nodeSize(n)));
    DateTime t = splitTime(clockLocal(n->mtime));
    out("%s 1 %-4s %-4s %8s %s %2d ", mode, userName(n->uid), groupName(n->gid), size, MONTHS[t.month - 1], t.day);
    if (clockUnixTime() - n->mtime > 180 * 86400) out("%5d ", t.year); else out("%02d:%02d ", t.hour, t.minute);
    const char* color = nodeColor(n);
    out("%s%s%s%s%s\n", color, name, *color ? "\033[0m" : "", n->link ? " -> " : "", n->link ? n->data.text() : "");
}

static bool mayList(const char* command, const Node* dir, const char* name) {
    if (FileSystem::may(dir, FileSystem::R)) return true;
    err("%s: cannot open directory '%s': Permission denied\n", command, name);
    return false;
}

static void lsDir(Node* dir, const Options& o) {
    Node* list[512];
    int n = 0;
    for (Node* c = dir->child; c && n < 512; c = c->next) if (o.on['a'] || o.on['A'] || c->name[0] != '.') list[n++] = c;
    // The directory is already sorted by name.
    for (int i = 1; (o.on['t'] || o.on['S']) && i < n; i++) {
        Node* k = list[i];
        int j = i;
        for (; j && (o.on['t'] ? list[j - 1]->mtime < k->mtime : nodeSize(list[j - 1]) < nodeSize(k)); j--) list[j] = list[j - 1];
        list[j] = k;
    }
    for (int i = 0; o.on['r'] && i < n / 2; i++) { Node* k = list[i]; list[i] = list[n - 1 - i]; list[n - 1 - i] = k; }
    if (o.on['l']) {
        uint64_t blocks = 0;
        for (int i = 0; i < n; i++) blocks += (nodeSize(list[i]) + 1023) / 1024;
        out("total %u\n", static_cast<uint32_t>(blocks));
        if (o.on['a']) { lsLong(dir, ".", o.on['h']); lsLong(dir->parent, "..", o.on['h']); }
        for (int i = 0; i < n; i++) lsLong(list[i], list[i]->name, o.on['h']);
        return;
    }
    if (!outIsTerminal() || o.on['1']) { for (int i = 0; i < n; i++) out("%s\n", list[i]->name); return; }
    int width = 1;
    for (int i = 0; i < n; i++) { int l = static_cast<int>(strlen(list[i]->name)); if (l > width) width = l; }
    width += 2;
    int cols = g_termCols / width ? g_termCols / width : 1, rows = (n + cols - 1) / cols;
    for (int r = 0; r < rows; r++) {
        for (int c = 0; c < cols && r + c * rows < n; c++) {
            Node* k = list[r + c * rows];
            bool last = r + (c + 1) * rows >= n;
            out("%s%s\033[0m%*s", nodeColor(k), k->name, last ? 0 : width - static_cast<int>(strlen(k->name)), "");
        }
        out("\n");
    }
}

static void lsTree(Node* dir, const char* name, const Options& o) {
    out("%s:\n", name);
    if (!mayList("ls", dir, name)) return;
    lsDir(dir, o);
    for (Node* c = dir->child; c && !interruptRequested(); c = c->next) {
        if (!c->dir) continue;
        char path[FileSystem::PATH_MAX_LEN];
        formatText(path, sizeof(path), endsWith(name, "/") ? "%s%s" : "%s/%s", name, c->name);
        out("\n");
        lsTree(c, path, o);
    }
}

static int cmdLs(int argc, char** argv) {
    Options o;
    FsWalk walk;
    int i = parseOptions(argc, argv, "laAhtrS1dRF", o);
    if (i < 0) return 2;
    static char dot[] = ".";
    static char* here[] = {dot};
    char** names = i < argc ? argv + i : here;
    int count = i < argc ? argc - i : 1, status = 0;
    bool printed = false;
    for (int pass = 0; pass < 2; pass++) { // files first, then directories
        for (int k = 0; k < count; k++) {
            Node* n = g_fs.find(names[k]);
            if (!n) { if (!pass) { err("ls: cannot access '%s': %s\n", names[k], g_fs.missing()); status = 2; } continue; }
            bool asFile = !n->dir || o.on['d'];
            if (asFile != (pass == 0)) continue;
            if (asFile) { if (o.on['l']) lsLong(n, names[k], o.on['h']); else out("%s%s%s\n", nodeColor(n), names[k], outIsTerminal() ? "\033[0m" : ""); printed = true; continue; }
            if (printed) out("\n");
            printed = true;
            if (o.on['R']) { lsTree(n, names[k], o); continue; }
            if (count > 1) out("%s:\n", names[k]);
            if (!mayList("ls", n, names[k])) { status = 2; continue; }
            lsDir(n, o);
        }
    }
    return status;
}

static int cmdPwd(int, char**) {
    char path[FileSystem::PATH_MAX_LEN];
    g_fs.pathOf(g_fs.cwd(), path);
    out("%s\n", path);
    return 0;
}

static int cmdCat(int argc, char** argv) {
    Options o;
    int i = parseOptions(argc, argv, "n", o);
    if (i < 0) return 2;
    Buffer b;
    int status = readInput("cat", argc, argv, i, b) ? 0 : 1;
    if (o.on['n']) {
        size_t at = 0;
        const char* l;
        uint32_t len, n = 0;
        while (nextLine(b, &at, &l, &len)) { out("%6u\t", ++n); outLine(l, len); }
    } else if (b.len) {
        outBytes(b.data, b.len);
        if (b.data[b.len - 1] != '\n' && outIsTerminal()) termWrite("\n", 1); // keeps the prompt on its own line
    }
    b.release();
    return status;
}

static int cmdMkdir(int argc, char** argv) {
    Options o;
    int i = parseOptions(argc, argv, "pv", o), status = 0;
    if (i < 0 || i == argc) return i < 0 ? 2 : usageError("mkdir");
    for (; i < argc; i++) {
        const char* e = g_fs.mkdir(argv[i], o.on['p']);
        if (e) { err("mkdir: cannot create directory '%s': %s\n", argv[i], e); status = 1; }
        else if (o.on['v']) out("mkdir: created directory '%s'\n", argv[i]);
    }
    return status;
}
static int cmdRmdir(int argc, char** argv) {
    int status = 0;
    if (argc < 2) return usageError("rmdir");
    for (int i = 1; i < argc; i++) if (const char* e = g_fs.rmdir(argv[i])) { err("rmdir: failed to remove '%s': %s\n", argv[i], e); status = 1; }
    return status;
}
static int cmdRm(int argc, char** argv) {
    Options o;
    int i = parseOptions(argc, argv, "rRfv", o), status = 0;
    if (i < 0 || (i == argc && !o.on['f'])) return i < 0 ? 2 : usageError("rm");
    for (; i < argc; i++) {
        if (g_fs.find(argv[i]) == g_fs.root()) { err("rm: refusing to remove '/'\n"); status = 1; continue; }
        const char* e = g_fs.remove(argv[i], o.on['r'] || o.on['R']);
        if (e && o.on['f'] && !g_fs.find(argv[i])) continue;
        if (e) { err("rm: cannot remove '%s': %s\n", argv[i], e); status = 1; }
        else if (o.on['v']) out("removed '%s'\n", argv[i]);
    }
    return status;
}
static int copyOrMove(int argc, char** argv, bool move) {
    Options o;
    int i = parseOptions(argc, argv, move ? "fv" : "rRapfv", o), status = 0;
    if (i < 0) return 2;
    if (argc - i < 2) return usageError(argv[0]);
    const char* to = argv[argc - 1];
    Node* dir = g_fs.find(to);
    if (argc - i > 2 && (!dir || !dir->dir)) return complain(argv[0], to, "target is not a directory");
    for (; i < argc - 1; i++) {
        const char* e = move ? g_fs.move(argv[i], to) : g_fs.copy(argv[i], to, o.on['r'] || o.on['R'] || o.on['a']);
        if (e) { err("%s: '%s' -> '%s': %s\n", argv[0], argv[i], to, e); status = 1; }
        else if (o.on['v']) out("'%s' -> '%s'\n", argv[i], to);
    }
    return status;
}
static int cmdCp(int argc, char** argv) { return copyOrMove(argc, argv, false); }
static int cmdMv(int argc, char** argv) { return copyOrMove(argc, argv, true); }
static int cmdTouch(int argc, char** argv) {
    int status = 0;
    if (argc < 2) return usageError("touch");
    for (int i = 1; i < argc; i++) if (const char* e = g_fs.touch(argv[i])) status = complain("touch", argv[i], e);
    return status;
}
static int cmdChmod(int argc, char** argv) {
    if (argc < 3) return usageError("chmod");
    int status = 0;
    for (int i = 2; i < argc; i++) {
        Node* n = g_fs.find(argv[i]);
        if (!n) { status = complain("chmod", argv[i], g_fs.missing()); continue; }
        uint32_t mode = n->mode;
        const char* m = argv[1];
        if (*m >= '0' && *m <= '7') {
            for (mode = 0; *m >= '0' && *m <= '7'; m++) mode = mode * 8 + static_cast<uint32_t>(*m - '0');
            if (*m || mode > 01777) { err("chmod: invalid mode: '%s'\n", argv[1]); return 1; }
        } else {
            uint32_t who = 0, bits = 0;
            for (; *m == 'u' || *m == 'g' || *m == 'o' || *m == 'a'; m++) who |= *m == 'u' ? 0700u : *m == 'g' ? 0070u : *m == 'o' ? 0007u : 0777u;
            if (!who) who = 0777;
            char op = *m ? *m++ : '\0';
            for (; *m == 'r' || *m == 'w' || *m == 'x'; m++) bits |= *m == 'r' ? 0444u : *m == 'w' ? 0222u : 0111u;
            if (*m || (op != '+' && op != '-' && op != '=')) { err("chmod: invalid mode: '%s'\n", argv[1]); return 1; }
            mode = op == '+' ? mode | (bits & who) : op == '-' ? mode & ~(bits & who) : (mode & ~who) | (bits & who);
        }
        if (const char* e = g_fs.chmod(n, static_cast<uint16_t>(mode))) status = complain("chmod", argv[i], e);
    }
    return status;
}
static int cmdStat(int argc, char** argv) {
    int status = 0;
    if (argc < 2) return usageError("stat");
    for (int i = 1; i < argc; i++) {
        Node* n = g_fs.find(argv[i]);
        if (!n) { status = complain("stat", argv[i], g_fs.missing()); continue; }
        char mode[11];
        modeText(n, mode);
        DateTime t = splitTime(n->mtime);
        out("  File: %s\n  Size: %-10u %s\nAccess: (%04u/%s)  Uid: (%u/%s)  Gid: (%u/%s)\nModify: %04d-%02d-%02d %02d:%02d:%02d +0000\n", argv[i], static_cast<uint32_t>(nodeSize(n)),
            n->dir ? "directory" : n->special ? "special file" : fileSize(n) ? "regular file" : "regular empty file",
            (n->mode >> 9) * 1000 + ((n->mode >> 6) & 7) * 100 + ((n->mode >> 3) & 7) * 10 + (n->mode & 7), mode, n->uid, userName(n->uid), n->gid, groupName(n->gid), t.year, t.month, t.day, t.hour, t.minute, t.second);
    }
    return status;
}

static bool wildcard(const char* p, const char* t) {
    for (; *p; p++, t++) {
        if (*p == '*') { while (*p == '*') p++; for (;; t++) { if (wildcard(p, t)) return true; if (!*t) return false; } }
        if (!*t || (*p != '?' && *p != *t)) return false;
    }
    return !*t;
}
static void findBelow(Node* n, const char* path, const char* name, char type) {
    if ((!name || wildcard(name, n->name)) && (!type || (type == 'd') == n->dir)) out("%s\n", path);
    if (n->child && !mayList("find", n, path)) return;
    for (Node* c = n->child; c && !interruptRequested(); c = c->next) {
        char sub[FileSystem::PATH_MAX_LEN];
        formatText(sub, sizeof(sub), endsWith(path, "/") ? "%s%s" : "%s/%s", path, c->name);
        findBelow(c, sub, name, type);
    }
}
static int cmdFind(int argc, char** argv) {
    const char* start = ".";
    const char* name = nullptr;
    char type = 0;
    int i = 1;
    if (i < argc && argv[i][0] != '-') start = argv[i++];
    for (; i < argc; i += 2) {
        if (i + 1 < argc && strcmp(argv[i], "-name") == 0) name = argv[i + 1];
        else if (i + 1 < argc && strcmp(argv[i], "-type") == 0) type = argv[i + 1][0];
        else return usageError("find");
    }
    Node* n = g_fs.find(start);
    if (!n) return complain("find", start, g_fs.missing());
    FsWalk walk;
    findBelow(n, start, name, type);
    return 0;
}
static int cmdDu(int argc, char** argv) {
    Options o;
    int i = parseOptions(argc, argv, "sh", o), status = 0;
    if (i < 0) return 2;
    for (bool once = i == argc; once || i < argc; i++, once = false) {
        const char* p = i < argc ? argv[i] : ".";
        Node* n = g_fs.find(p);
        if (!n) { status = complain("du", p, g_fs.missing()); continue; }
        char size[16];
        uint64_t bytes = FileSystem::usage(n);
        if (o.on['h']) humanSize(size, sizeof(size), bytes); else formatText(size, sizeof(size), "%u", static_cast<uint32_t>((bytes + 1023) / 1024));
        out("%s\t%s\n", size, p);
    }
    return status;
}
// ---------------------------------------------------------------------------
// Text
// ---------------------------------------------------------------------------
static int cmdEcho(int argc, char** argv) {
    bool newline = true, escapes = false;
    int i = 1;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        bool option = true;
        for (const char* p = argv[i] + 1; *p; p++) if (*p != 'n' && *p != 'e' && *p != 'E') option = false;
        if (!option) break;
        for (const char* p = argv[i] + 1; *p; p++) { if (*p == 'n') newline = false; else escapes = *p == 'e'; }
    }
    Buffer b;
    for (int first = i; i < argc; i++) {
        if (i > first) b.append(" ");
        for (const char* p = argv[i]; *p; p++) {
            if (!escapes || *p != '\\' || !p[1]) { b.append(p, 1); continue; }
            char c = *++p;
            char r = c == 'n' ? '\n' : c == 't' ? '\t' : c == 'r' ? '\r' : c == 'e' ? '\033' : c == 'a' ? '\a' : c == '\\' ? '\\' : '\0';
            if (c == '0' && p[1] == '3' && p[2] == '3') { r = '\033'; p += 2; }
            if (r) b.append(&r, 1); else { b.append("\\"); b.append(&c, 1); }
        }
    }
    if (newline) b.append("\n");
    outBytes(b.text(), b.len);
    b.release();
    return 0;
}
static int cmdPrintf(int argc, char** argv) {
    if (argc < 2) return usageError("printf");
    int a = 2;
    do {
        int before = a;
        for (const char* p = argv[1]; *p; p++) {
            if (*p == '\\' && p[1]) { p++; char c = *p == 'n' ? '\n' : *p == 't' ? '\t' : *p == 'e' ? '\033' : *p; outBytes(&c, 1); continue; }
            if (*p != '%') { outBytes(p, 1); continue; }
            char spec[16] = "%";
            uint32_t n = 1;
            for (p++; *p && n < 12 && ((*p >= '0' && *p <= '9') || *p == '-' || *p == '.'); p++) spec[n++] = *p;
            if (!*p) break;
            if (*p == '%') { out("%%"); continue; }
            const char* v = a < argc ? argv[a++] : "";
            Buffer b;
            uint32_t number = 0;
            bool negative = *v == '-';
            spec[n++] = *p; spec[n] = '\0';
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
#pragma GCC diagnostic ignored "-Wformat-security"
            if (*p == 's') appendFormat(b, spec, v);
            else if (*p == 'c') { spec[n - 1] = 's'; char one[2] = {*v, 0}; appendFormat(b, spec, one); }
            else if (*p == 'd' || *p == 'i' || *p == 'u' || *p == 'x') {
                if (*v && !parseNumber(v + negative, &number)) err("printf: '%s': invalid number\n", v);
                if (*p == 'i') spec[n - 1] = 'd';
                appendFormat(b, spec, negative ? 0 - number : number);
            }
#pragma GCC diagnostic pop
            outBytes(b.text(), b.len);
            b.release();
        }
        if (a == before) break;
    } while (a < argc);
    return 0;
}

static int headTail(int argc, char** argv, bool head) {
    // "-5" is short for "-n 5"
    char* fixed[64];
    char lines[] = "-n";
    int n = 0;
    for (int i = 0; i < argc && n < 62; i++) {
        if (i && argv[i][0] == '-' && argv[i][1] >= '0' && argv[i][1] <= '9') { fixed[n++] = lines; fixed[n++] = argv[i] + 1; }
        else fixed[n++] = argv[i];
    }
    Options o;
    int first = parseOptions(n, fixed, "n:c:", o);
    if (first < 0) return 2;
    uint32_t count = 10;
    const char* v = o.on['c'] ? o.value['c'] : o.value['n'];
    bool from = v && *v == '+';
    if (v && !parseNumber(v + from, &count)) { err("%s: invalid number: '%s'\n", argv[0], v); return 1; }
    Buffer b;
    int status = readInput(argv[0], n, fixed, first, b) ? 0 : 1;
    size_t cut = 0;
    if (o.on['c']) cut = head ? (count < b.len ? count : b.len) : (count < b.len ? b.len - count : 0);
    else if (head || from) { for (uint32_t left = from ? count - (count > 0) : count; left && cut < b.len; cut++) if (b.data[cut] == '\n') left--; }
    else {
        cut = b.len;
        if (cut && b.data[cut - 1] == '\n') cut--;
        uint32_t left = count;
        while (cut && left) { if (b.data[cut - 1] == '\n' && --left == 0) break; cut--; }
        if (!count) cut = b.len;
    }
    if (head) outBytes(b.text(), cut); else outBytes(b.text() + cut, b.len - cut);
    // These never end, but one read gives only a piece.
    const char* path = head && o.on['c'] && first < n ? fixed[first] : "";
    if (!strcmp(path, "/dev/zero") || !strcmp(path, "/dev/random") || !strcmp(path, "/dev/urandom")) {
        for (uint32_t left = count - static_cast<uint32_t>(cut); left && cut && !interruptRequested(); left -= static_cast<uint32_t>(cut)) {
            b.release();
            if (!g_fs.read(path, b) || !b.len) break;
            cut = left < b.len ? left : b.len;
            outBytes(b.text(), cut);
        }
    }
    b.release();
    return status;
}
static int cmdHead(int argc, char** argv) { return headTail(argc, argv, true); }
static int cmdTail(int argc, char** argv) { return headTail(argc, argv, false); }

static int cmdWc(int argc, char** argv) {
    Options o;
    int i = parseOptions(argc, argv, "lwc", o), status = 0;
    if (i < 0) return 2;
    bool all = !o.on['l'] && !o.on['w'] && !o.on['c'];
    uint32_t total[3] = {};
    int files = 0;
    for (bool once = i == argc; once || i < argc; i++, once = false) {
        Buffer b;
        if (!readInput("wc", i < argc ? i + 1 : i, argv, i, b)) { status = 1; b.release(); continue; }
        uint32_t n[3] = {0, 0, static_cast<uint32_t>(b.len)};
        bool in = false;
        for (size_t k = 0; k < b.len; k++) {
            char c = b.data[k];
            bool space = c == ' ' || c == '\n' || c == '\t' || c == '\r';
            if (c == '\n') n[0]++;
            if (!space && !in) n[1]++;
            in = !space;
        }
        b.release();
        for (int k = 0; k < 3; k++) { total[k] += n[k]; if (all || o.on[static_cast<int>("lwc"[k])]) out(all || argc > 2 ? "%7u" : "%u", n[k]); }
        out(i < argc ? " %s\n" : "\n", i < argc ? argv[i] : "");
        files++;
    }
    if (files > 1) { for (int k = 0; k < 3; k++) if (all || o.on[static_cast<int>("lwc"[k])]) out("%7u", total[k]); out(" total\n"); }
    return status;
}

// Regular expressions: . * + ? ^ $ [...] \x and a|b at the top level.
struct Regex {
    bool noCase;
    char fold(char c) const { return noCase ? lowerChar(c) : c; }
    static uint32_t atomLen(const char* p) {
        if (*p == '\\' && p[1]) return 2;
        if (*p != '[') return 1;
        const char* q = p + 1;
        if (*q == '^') q++;
        if (*q == ']') q++;
        while (*q && *q != ']') q++;
        return *q ? static_cast<uint32_t>(q - p) + 1 : 1;
    }
    bool atom(const char* p, uint32_t len, char c) const {
        if (*p == '\\' && len == 2) {
            if (p[1] == 'd') return c >= '0' && c <= '9';
            if (p[1] == 's') return c == ' ' || c == '\t';
            if (p[1] == 'w') return (lowerChar(c) >= 'a' && lowerChar(c) <= 'z') || (c >= '0' && c <= '9') || c == '_';
            return fold(p[1]) == fold(c);
        }
        if (*p == '.') return true;
        if (*p != '[' || len == 1) return fold(*p) == fold(c);
        bool negate = p[1] == '^', hit = false;
        for (uint32_t i = 1 + negate; i + 1 < len; i++) {
            if (i + 3 < len && p[i + 1] == '-') { if (fold(c) >= fold(p[i]) && fold(c) <= fold(p[i + 2])) hit = true; i += 2; }
            else if (fold(p[i]) == fold(c)) hit = true;
        }
        return hit != negate;
    }
    // Length of the match of p at t, or -1.
    int here(const char* p, const char* end, const char* t, const char* stop) const {
        if (p == end) return 0;
        if (*p == '$' && p + 1 == end) return t == stop ? 0 : -1;
        uint32_t n = atomLen(p);
        char q = p + n < end ? p[n] : '\0';
        if (q == '*' || q == '+' || q == '?') {
            const char* s = t;
            while (s < stop && (q != '?' || s == t) && atom(p, n, *s)) s++;
            for (;; s--) {
                if (s - t < (q == '+')) return -1;
                int r = here(p + n + 1, end, s, stop);
                if (r >= 0) return static_cast<int>(s - t) + r;
                if (s == t) return -1;
            }
        }
        if (t < stop && atom(p, n, *t)) { int r = here(p + n, end, t + 1, stop); return r < 0 ? -1 : r + 1; }
        return -1;
    }
    bool search(const char* pattern, const char* t, uint32_t len, uint32_t from, uint32_t* at, uint32_t* matched) const {
        for (uint32_t i = from; i <= len; i++) {
            for (const char* p = pattern;;) {
                const char* e = p;
                while (*e && *e != '|') e += atomLen(e);
                bool anchor = *p == '^';
                int r = anchor && i ? -1 : here(p + anchor, e, t + i, t + len);
                if (r >= 0) { *at = i; *matched = static_cast<uint32_t>(r); return true; }
                if (!*e) break;
                p = e + 1;
            }
        }
        return false;
    }
};

static bool supportedRegex(const char* command, const char* p) {
    for (; *p; p++) if (*p == '\\' && p[1]) { p++; if (*p == '(' || *p == '{') { err("%s: groups and \\{n\\} are not supported\n", command); return false; } }
    return true;
}
bool g_grepHit;
static void grepText(const Buffer& b, const char* name, const char* pattern, const Options& o) {
    Regex re = {o.on['i']};
    size_t at = 0;
    const char* l;
    uint32_t len, number = 0, count = 0;
    char escaped[512];
    if (o.on['F']) {
        uint32_t n = 0;
        for (const char* p = pattern; *p && n < sizeof(escaped) - 3; p++) { if (!((lowerChar(*p) >= 'a' && lowerChar(*p) <= 'z') || (*p >= '0' && *p <= '9'))) escaped[n++] = '\\'; escaped[n++] = *p; }
        escaped[n] = '\0';
        pattern = escaped;
    }
    while (nextLine(b, &at, &l, &len) && !interruptRequested()) {
        uint32_t pos, m;
        number++;
        bool hit = re.search(pattern, l, len, 0, &pos, &m);
        if (hit == o.on['v']) continue;
        g_grepHit = true;
        count++;
        if (o.on['q']) return;
        if (o.on['l']) { out("%s\n", name); return; }
        if (o.on['c']) continue;
        if (name) out(outIsTerminal() ? "\033[35m%s\033[0m:" : "%s:", name);
        if (o.on['n']) out("%u:", number);
        if (o.on['o'] && hit) { while (hit && m) { outLine(l + pos, m); hit = re.search(pattern, l, len, pos + m, &pos, &m); } continue; }
        if (!hit || !outIsTerminal()) { outLine(l, len); continue; }
        uint32_t done = 0;
        while (hit && m) {
            outBytes(l + done, pos - done);
            out("\033[1;31m%.*s\033[0m", static_cast<int>(m), l + pos);
            done = pos + m;
            hit = re.search(pattern, l, len, done, &pos, &m) && pos > 0;
        }
        outLine(l + done, len - done);
    }
    if (o.on['c'] && !o.on['q']) { if (name) out("%s:", name); out("%u\n", count); }
}
static void grepTree(Node* n, const char* path, const char* pattern, const Options& o) {
    if (!FileSystem::may(n, FileSystem::R)) { if (!o.on['s']) complain("grep", path, "Permission denied"); return; }
    if (n->dir) {
        for (Node* c = n->child; c && !interruptRequested(); c = c->next) {
            char sub[FileSystem::PATH_MAX_LEN];
            formatText(sub, sizeof(sub), endsWith(path, "/") ? "%s%s" : "%s/%s", path, c->name);
            grepTree(c, sub, pattern, o);
        }
    } else if (!n->special) {
        FileSystem::hold(n);            // it may have to come from a stick first
        if (const char* e = stickLoad(n)) complain("grep", path, e); else grepText(n->data, path, pattern, o);
        g_fs.drop(n);
    }
}
static int cmdGrep(int argc, char** argv) {
    Options o;
    int i = parseOptions(argc, argv, "invclqorREFshae:", o), status = 0;
    if (i < 0) return 2;
    const char* pattern = o.value['e'];
    FsWalk walk;
    char joined[512]; // several -e: any of them may match
    joined[0] = '\0';
    for (int k = 1; k + 1 < i; k++) if (strcmp(argv[k], "-e") == 0) {
        uint32_t n = static_cast<uint32_t>(strlen(joined));
        formatText(joined + n, sizeof(joined) - n, n ? "|%s" : "%s", argv[++k]);
        pattern = joined;
    }
    if (!pattern) { if (i >= argc) return usageError("grep"); pattern = argv[i++]; }
    if (!o.on['F'] && !supportedRegex("grep", pattern)) return 2;
    g_grepHit = false;
    bool tree = o.on['r'] || o.on['R'], many = argc - i > 1 || o.on['l'];
    if (i >= argc && !tree) {
        Buffer b;
        readInput("grep", argc, argv, i, b);
        grepText(b, o.on['l'] ? "(standard input)" : nullptr, pattern, o);
        b.release();
    }
    if (i >= argc && tree) grepTree(g_fs.cwd(), ".", pattern, o);
    for (; i < argc; i++) {
        Node* n = g_fs.find(argv[i]);
        if (!n) { if (!o.on['s']) complain("grep", argv[i], g_fs.missing()); status = 2; continue; }
        if (tree) { grepTree(n, argv[i], pattern, o); continue; }
        Buffer b;
        if (const char* e = g_fs.read(argv[i], b)) { complain("grep", argv[i], e); status = 2; }
        else grepText(b, many ? argv[i] : nullptr, pattern, o);
        b.release();
    }
    return g_grepHit ? 0 : (status ? status : 1);
}
static int cmdSed(int argc, char** argv) { // s/regex/text/[g] and /regex/d or p
    Options o;
    int i = parseOptions(argc, argv, "inEe:", o);
    if (i < 0) return 2;
    const char* e = o.value['e'];
    if (!e) { if (i >= argc) return usageError("sed"); e = argv[i++]; }
    char find[256] = "", with[256] = "";
    bool subst = *e == 's' && e[1], global = false, drop = false, show = false;
    char mark = subst ? e[1] : '/';
    const char* p = e + (subst ? 2 : 1);
    if (!subst && *e != '/') return complain("sed", e, "only s/a/b/[g], /a/d and /a/p are supported");
    for (int part = 0; part < (subst ? 2 : 1); part++) {
        char* t = part ? with : find;
        uint32_t n = 0;
        while (*p && *p != mark && n < 254) { if (*p == '\\' && p[1] == mark) p++; else if (*p == '\\' && p[1]) t[n++] = *p++; t[n++] = *p++; }
        t[n] = '\0';
        if (*p++ != mark) return complain("sed", e, "unterminated command");
    }
    for (; *p; p++) { if (*p == 'g') global = true; else if (*p == 'd' && !subst) drop = true; else if (*p == 'p') show = true; else if (*p != ' ' && *p != ';') return complain("sed", e, "unknown option"); }
    if (!supportedRegex("sed", find)) return 1;
    int status = 0;
    bool inPlace = o.on['i'] && i < argc;
    for (bool once = i == argc; once || i < argc; i++, once = false) {
        Buffer b, r;
        r.limit = bigLimit();
        if (!readInput("sed", i < argc ? i + 1 : i, argv, i, b)) { status = 1; b.release(); continue; }
        Regex re = {false};
        size_t at = 0;
        const char* l;
        uint32_t len, pos, m;
        while (nextLine(b, &at, &l, &len)) {
            bool hit = re.search(find, l, len, 0, &pos, &m);
            if (!subst) { if (hit && drop) continue; if (!o.on['n'] || (hit && show)) { r.append(l, len); r.append("\n"); } if (hit && show && !o.on['n']) { r.append(l, len); r.append("\n"); } continue; }
            if (o.on['n'] && !(hit && show)) continue;
            uint32_t done = 0;
            while (hit) {
                r.append(l + done, pos - done);
                for (const char* w = with; *w; w++) {
                    if (*w == '&') r.append(l + pos, m);
                    else { if (*w == '\\' && w[1]) w++; char c = w > with && w[-1] == '\\' && *w == 'n' ? '\n' : *w; r.append(&c, 1); }
                }
                done = pos + m;
                if (!global || done >= len) break;
                if (!m) { r.append(l + done, 1); done++; }
                hit = re.search(find, l, len, done, &pos, &m) && pos;
            }
            r.append(l + done, len - done);
            r.append("\n");
        }
        if (inPlace) { if (const char* e = g_fs.write(argv[i], r.data, r.len)) { err("sed: %s: %s\n", argv[i], e); r.release(); return 4; } } else outBytes(r.text(), r.len);
        b.release();
        r.release();
    }
    return status;
}

struct LineRef { const char* p; uint32_t n; };
static int compareLines(const LineRef& a, const LineRef& b, bool numeric) {
    if (numeric) {
        int64_t v[2];
        const LineRef* r[2] = {&a, &b};
        for (int k = 0; k < 2; k++) {
            uint32_t i = 0;
            v[k] = 0;
            while (i < r[k]->n && (r[k]->p[i] == ' ' || r[k]->p[i] == '\t')) i++;
            bool neg = i < r[k]->n && r[k]->p[i] == '-';
            for (i += neg; i < r[k]->n && r[k]->p[i] >= '0' && r[k]->p[i] <= '9'; i++) v[k] = v[k] * 10 + r[k]->p[i] - '0';
            if (neg) v[k] = -v[k];
        }
        if (v[0] != v[1]) return v[0] < v[1] ? -1 : 1;
    }
    for (uint32_t i = 0; i < a.n && i < b.n; i++) if (a.p[i] != b.p[i]) return static_cast<uint8_t>(a.p[i]) < static_cast<uint8_t>(b.p[i]) ? -1 : 1;
    return a.n == b.n ? 0 : a.n < b.n ? -1 : 1;
}
static int cmdSort(int argc, char** argv) {
    Options o;
    int i = parseOptions(argc, argv, "rnu", o);
    if (i < 0) return 2;
    Buffer b;
    int status = readInput("sort", argc, argv, i, b) ? 0 : 1;
    uint32_t n = 0, len;
    size_t at = 0;
    const char* l;
    while (nextLine(b, &at, &l, &len)) n++;
    LineRef* v = static_cast<LineRef*>(kmalloc(sizeof(LineRef) * (n + 1)));
    LineRef* t = static_cast<LineRef*>(kmalloc(sizeof(LineRef) * (n + 1)));
    if (v && t) {
        { TaskOpen open;
        at = 0; n = 0;
        while (nextLine(b, &at, &l, &len)) v[n++] = {l, len};
        for (uint32_t w = 1; w < n; w *= 2) { // merge sort: stable, no recursion
            for (uint32_t s = 0; s < n; s += 2 * w) {
                uint32_t a = s, m = s + w < n ? s + w : n, c = m, e = s + 2 * w < n ? s + 2 * w : n;
                for (uint32_t k = s; k < e; k++) {
                    bool left = a < m && (c >= e || (o.on['r'] ? -compareLines(v[a], v[c], o.on['n']) : compareLines(v[a], v[c], o.on['n'])) <= 0);
                    t[k] = left ? v[a++] : v[c++];
                }
            }
            LineRef* x = v; v = t; t = x;
        }
        }
        for (uint32_t k = 0; k < n; k++) if (!o.on['u'] || !k || compareLines(v[k], v[k - 1], false)) outLine(v[k].p, v[k].n);
    }
    kfree(v); kfree(t);
    b.release();
    return status;
}
static int cmdUniq(int argc, char** argv) {
    Options o;
    int i = parseOptions(argc, argv, "cd", o);
    if (i < 0) return 2;
    Buffer b;
    int status = readInput("uniq", argc, argv, i, b) ? 0 : 1;
    LineRef last = {nullptr, 0}, now;
    uint32_t count = 0;
    size_t at = 0;
    for (bool more = true; more;) {
        more = nextLine(b, &at, &now.p, &now.n);
        if (more && count && compareLines(last, now, false) == 0) { count++; continue; }
        if (count && (!o.on['d'] || count > 1)) { if (o.on['c']) out("%7u ", count); outLine(last.p, last.n); }
        last = now;
        count = 1;
    }
    b.release();
    return status;
}
static bool inList(const char* list, uint32_t n) { // "1,3-5,7-"
    while (*list) {
        uint32_t a = 0, b;
        bool any = false;
        for (; *list >= '0' && *list <= '9'; list++) { a = a * 10 + static_cast<uint32_t>(*list - '0'); any = true; }
        b = a;
        if (*list == '-') { b = 0; if (!any) a = 1; for (list++; *list >= '0' && *list <= '9'; list++) b = b * 10 + static_cast<uint32_t>(*list - '0'); if (!b) b = 0xFFFFFFFFu; }
        if (n >= a && n <= b && a) return true;
        if (*list == ',') list++; else if (*list) return false;
    }
    return false;
}
static int cmdCut(int argc, char** argv) {
    Options o;
    int i = parseOptions(argc, argv, "d:f:c:", o);
    if (i < 0) return 2;
    if (!o.on['f'] == !o.on['c']) return usageError("cut");
    char d = o.value['d'] ? o.value['d'][0] : '\t';
    Buffer b;
    int status = readInput("cut", argc, argv, i, b) ? 0 : 1;
    size_t at = 0;
    const char* l;
    uint32_t len;
    while (nextLine(b, &at, &l, &len)) {
        if (o.on['c']) { for (uint32_t k = 0; k < len; k++) if (inList(o.value['c'], k + 1)) outBytes(l + k, 1); outBytes("\n", 1); continue; }
        uint32_t field = 1, start = 0;
        bool any = false, found = false;
        for (uint32_t k = 0; k < len; k++) if (l[k] == d) found = true;
        if (!found) { outLine(l, len); continue; }
        for (uint32_t k = 0; k <= len; k++) {
            if (k < len && l[k] != d) continue;
            if (inList(o.value['f'], field++)) { if (any) outBytes(&d, 1); outBytes(l + start, k - start); any = true; }
            start = k + 1;
        }
        outBytes("\n", 1);
    }
    b.release();
    return status;
}
static uint32_t expandSet(const char* s, char* t) { // "a-z" and \n
    uint32_t n = 0;
    for (; *s && n < 255; s++) {
        char c = *s;
        if (c == '\\' && s[1]) { s++; c = *s == 'n' ? '\n' : *s == 't' ? '\t' : *s; }
        else if (s[1] == '-' && s[2]) { for (int k = static_cast<uint8_t>(c); k <= static_cast<uint8_t>(s[2]) && n < 255; k++) t[n++] = static_cast<char>(k); s += 2; continue; }
        t[n++] = c;
    }
    return n;
}
static int cmdTr(int argc, char** argv) {
    Options o;
    int i = parseOptions(argc, argv, "ds", o);
    if (i < 0) return 2;
    char a[256], b[256];
    if (i >= argc || (!o.on['d'] && !o.on['s'] && i + 1 >= argc)) return usageError("tr");
    uint32_t na = expandSet(argv[i], a), nb = i + 1 < argc ? expandSet(argv[i + 1], b) : 0;
    Buffer d, r;
    r.limit = bigLimit();
    readInput("tr", 0, argv, 0, d);
    char last = 0;
    for (size_t k = 0; k < d.len; k++) {
        char c = d.data[k];
        uint32_t j = 0;
        while (j < na && a[j] != c) j++;
        if (j < na) {
            if (o.on['d']) continue;
            if (nb) c = b[j < nb ? j : nb - 1];
            if (o.on['s'] && r.len && last == c) continue;
        }
        r.append(&c, 1);
        last = c;
    }
    outBytes(r.text(), r.len);
    d.release(); r.release();
    return 0;
}
static int cmdTee(int argc, char** argv) {
    Options o;
    int i = parseOptions(argc, argv, "a", o), status = 0;
    if (i < 0) return 2;
    Buffer b;
    readInput("tee", 0, argv, 0, b);
    outBytes(b.text(), b.len);
    for (; i < argc; i++) if (const char* e = g_fs.write(argv[i], b.data, b.len, o.on['a'])) status = complain("tee", argv[i], e);
    b.release();
    return status;
}
static int cmdXargs(int argc, char** argv) {
    Buffer in, line;
    readInput("xargs", 0, argv, 0, in);
    for (int i = 1; i < argc; i++) appendFormat(line, "%s ", argv[i]);
    if (argc == 1) line.append("echo ");
    bool open = false;
    for (size_t k = 0; k < in.len; k++) { // quote every item, so names cannot become commands
        char c = in.data[k];
        bool space = c == ' ' || c == '\n' || c == '\t';
        if (!space && !open) { line.append("'"); open = true; }
        if (space && open) { line.append("' "); open = false; }
        if (!space) { if (c == '\'') line.append("'\\''"); else line.append(&c, 1); }
    }
    if (open) line.append("'");
    char* args[] = {const_cast<char*>("sh"), const_cast<char*>("-c"), line.data};
    (void)args;
    const Buffer* saved = g_stdin;
    g_stdin = nullptr;
    int s = shellRun(line.text());
    g_stdin = saved;
    in.release(); line.release();
    return s;
}
static int cmdSeq(int argc, char** argv) {
    uint32_t v[3] = {1, 1, 1};
    if (argc < 2 || argc > 4) return usageError("seq");
    for (int i = 1; i < argc; i++) if (!parseNumber(argv[i], &v[i - 1], 100000000)) return complain("seq", argv[i], "invalid number");
    uint32_t from = argc > 2 ? v[0] : 1, step = argc > 3 ? v[1] : 1, to = v[argc - 2];
    if (!step) return complain("seq", "0", "invalid step");
    for (uint32_t k = from; k <= to && !interruptRequested(); k += step) out("%u\n", k);
    return 0;
}

static int hashFiles(int argc, char** argv, int kind) { // 1, 5, 256, 384
    int status = 0;
    for (int i = 1; i == 1 || i < argc; i++) {
        Buffer b;
        uint8_t h[48];
        if (!readInput(argv[0], i < argc ? i + 1 : i, argv, i, b)) { status = 1; b.release(); continue; }
        const uint8_t* d = reinterpret_cast<const uint8_t*>(b.text());
        uint32_t n = static_cast<uint32_t>(b.len), size = kind == 1 ? 20 : kind == 5 ? 16 : kind / 8;
        { TaskOpen open;
        if (kind == 1) sha1(d, n, h);
        else if (kind == 5) { Md5Ctx c; md5_init(&c); md5_update(&c, d, n); md5_final(&c, h); }
        else { HashCtx c; hash_init(&c, kind == 384 ? HASH_SHA384 : HASH_SHA256); hash_update(&c, d, n); hash_final(&c, h); } }
        for (uint32_t k = 0; k < size; k++) out("%02x", h[k]);
        out("  %s\n", i < argc ? argv[i] : "-");
        b.release();
    }
    return status;
}
static int cmdHash(int argc, char** argv) {
    int bits = 256;
    if (argc > 1 && strcmp(argv[1], "-a") == 0) {
        bits = argc < 3 ? 0 : strcmp(argv[2], "sha1") == 0 ? 1 : strcmp(argv[2], "md5") == 0 ? 5 : strcmp(argv[2], "sha256") == 0 ? 256 : strcmp(argv[2], "sha384") == 0 ? 384 : 0;
        if (!bits) return usageError("hash");
        argc -= 2;
        argv += 2;
    }
    return hashFiles(argc, argv, bits);
}

static int cmdBase64(int argc, char** argv) {
    static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    Options o;
    int i = parseOptions(argc, argv, "d", o);
    if (i < 0) return 2;
    Buffer b, r;
    r.limit = bigLimit();
    int status = readInput("base64", argc, argv, i, b) ? 0 : 1;
    if (o.on['d']) {
        uint32_t acc = 0, bits = 0;
        for (size_t k = 0; k < b.len; k++) {
            char c = b.data[k];
            int v = 0;
            while (v < 64 && B64[v] != c) v++;
            if (c == '\n' || c == '=' || c == '\r') continue;
            if (v == 64) { err("base64: invalid input\n"); status = 1; break; }
            acc = (acc << 6) | static_cast<uint32_t>(v);
            bits += 6;
            if (bits >= 8) { bits -= 8; char x = static_cast<char>(acc >> bits); r.append(&x, 1); }
        }
    } else for (size_t k = 0; k < b.len; k += 3) {
        const uint8_t* d = reinterpret_cast<const uint8_t*>(b.data) + k;
        size_t left = b.len - k;
        uint32_t v = static_cast<uint32_t>(d[0]) << 16 | (left > 1 ? static_cast<uint32_t>(d[1]) << 8 : 0) | (left > 2 ? d[2] : 0);
        char t[4] = {B64[v >> 18], B64[(v >> 12) & 63], left > 1 ? B64[(v >> 6) & 63] : '=', left > 2 ? B64[v & 63] : '='};
        r.append(t, 4);
        if ((k / 3) % 19 == 18 || left <= 3) r.append("\n");
    }
    outBytes(r.text(), r.len);
    b.release(); r.release();
    return status;
}
static int cmdHexdump(int argc, char** argv) {
    Options o;
    int i = parseOptions(argc, argv, "C", o);
    if (i < 0) return 2;
    Buffer b;
    int status = readInput(argv[0], argc, argv, i, b) ? 0 : 1;
    for (size_t k = 0; k < b.len && !interruptRequested(); k += 16) {
        out("%08x ", static_cast<uint32_t>(k));
        for (size_t j = 0; j < 16; j++) { if (j == 8) out(" "); if (k + j < b.len) out(" %02x", static_cast<uint8_t>(b.data[k + j])); else out("   "); }
        out("  |");
        for (size_t j = 0; j < 16 && k + j < b.len; j++) { char c = b.data[k + j]; out("%c", c >= 32 && c < 127 ? c : '.'); }
        out("|\n");
    }
    out("%08x\n", static_cast<uint32_t>(b.len));
    b.release();
    return status;
}

// ---------------------------------------------------------------------------
// System
// ---------------------------------------------------------------------------
#if defined(__x86_64__)
static const char* const ARCH = "x86_64";
#else
static const char* const ARCH = "i686";
#endif

static int cmdDate(int argc, char** argv) {
    int i = 1;
    int64_t now = clockUnixTime();
    if (argc == 2 && strcmp(argv[1], "sync") == 0) return needRoot("date") ? 1 : dateSync(1, argv);
    if (argc == 2 && strcmp(argv[1], "source") == 0) return dateSource(1, argv);
    if (argc > 1 && strcmp(argv[1], "zone") == 0) { // +1, -3:30
        if (argc == 3) {
            if (needRoot("date")) return 1;
            const char* t = argv[2];
            int v[2] = {}, k = 0, sign = *t == '-' ? -1 : 1;
            if (*t == '+' || *t == '-') t++;
            const char* from = t;
            for (; *t; t++) { if (*t == ':' && !k && t != from) k = 1; else if (*t >= '0' && *t <= '9' && v[k] < 100) v[k] = v[k] * 10 + *t - '0'; else break; }
            if (*t || t == from || v[0] > 14 || v[1] > 59) { err("date: a zone is hours from UTC, such as +1 or -3:30\n"); return 1; }
            g_clockZone = sign * (v[0] * 60 + v[1]);
        } else if (argc > 3) return usageError("date");
        argc = 1;
    }
    bool utc = i < argc && strcmp(argv[i], "-u") == 0;
    if (utc) i++;
    if (i + 1 < argc && (strcmp(argv[i], "set") == 0 || strcmp(argv[i], "-s") == 0)) { // "YYYY-MM-DD HH:MM[:SS]"
        if (needRoot("date")) return 1;
        const char* t = argv[i + 1];
        int v[6] = {}, k = 0;
        for (; *t && k < 6; k++) { if (!(*t >= '0' && *t <= '9')) break; while (*t >= '0' && *t <= '9') v[k] = v[k] * 10 + *t++ - '0'; if (*t) t++; }
        if (k < 5 || v[0] < 2020 || v[0] > 2200 || v[1] < 1 || v[1] > 12 || v[2] < 1 || v[2] > 31 || v[3] > 23 || v[4] > 59 || v[5] > 59) { err("date: invalid date '%s' (use \"YYYY-MM-DD HH:MM:SS\", local time)\n", argv[i + 1]); return 1; }
        clockSet((joinTime(v[0], v[1], v[2], v[3], v[4], v[5]) - g_clockZone * 60) * 1000, CLOCK_MANUAL);
        now = clockUnixTime();
        i = argc;
    }
    int zone = utc ? 0 : g_clockZone, z = zone < 0 ? -zone : zone;
    char numeric[8], shown[8];
    formatText(numeric, sizeof(numeric), "%c%02d%02d", zone < 0 ? '-' : '+', z / 60, z % 60);
    copyText(shown, sizeof(shown), zone ? numeric : "UTC");
    DateTime d = splitTime(now + zone * 60);
    if (i < argc && argv[i][0] == '+') {
        for (const char* p = argv[i] + 1; *p; p++) {
            if (*p != '%' || !p[1]) { outBytes(p, 1); continue; }
            switch (*++p) {
                case 'Y': out("%04d", d.year); break;   case 'm': out("%02d", d.month); break;  case 'd': out("%02d", d.day); break;
                case 'H': out("%02d", d.hour); break;   case 'M': out("%02d", d.minute); break; case 'S': out("%02d", d.second); break;
                case 'F': out("%04d-%02d-%02d", d.year, d.month, d.day); break;
                case 'T': out("%02d:%02d:%02d", d.hour, d.minute, d.second); break;
                case 's': out("%lld", static_cast<long long>(now)); break;
                case 'a': out("%s", WEEKDAYS[d.weekday]); break; case 'b': out("%s", MONTHS[d.month - 1]); break;
                case 'Z': out("%s", shown); break; case 'z': out("%s", numeric); break; case '%': out("%%"); break;
                default: out("%%%c", *p);
            }
        }
        out("\n");
        return 0;
    }
    if (i < argc) return usageError("date");
    out("%s %s %2d %02d:%02d:%02d %s %d\n", WEEKDAYS[d.weekday], MONTHS[d.month - 1], d.day, d.hour, d.minute, d.second, shown, d.year);
    return 0;
}
static int cmdSleep(int argc, char** argv) { // whole seconds or 0.5
    uint32_t ms = 0, scale = 1000;
    bool ok = argc == 2 && argv[1][0];
    for (const char* p = ok ? argv[1] : ""; *p; p++) {
        if (*p == '.' && scale == 1000) { scale = 100; continue; }
        if (*p < '0' || *p > '9' || ms > 200000000) ok = false;
        else if (scale == 1000) ms = ms * 10 + static_cast<uint32_t>(*p - '0') * 1000;
        else { ms += static_cast<uint32_t>(*p - '0') * scale; scale /= 10; }
    }
    if (!ok) return usageError("sleep");
    uint32_t start = timerMillis();
    while (timerMillis() - start < ms && !interruptRequested()) { g_net->service(); cpuRelax(); }
    return interruptRequested() ? 130 : 0;
}
static int cmdTime(int argc, char** argv) {
    Buffer line;
    for (int i = 1; i < argc; i++) { // quote each word again
        line.append("'");
        for (const char* p = argv[i]; *p; p++) { if (*p == '\'') line.append("'\\''"); else line.append(p, 1); }
        line.append("' ");
    }
    uint32_t start = timerMillis();
    int s = shellRun(line.text());
    uint32_t ms = timerMillis() - start;
    err("\nreal\t%um%u.%03us\n", ms / 60000, ms / 1000 % 60, ms % 1000);
    line.release();
    return s;
}
static int cmdTrue(int, char**) { return 0; }
static int cmdFalse(int, char**) { return 1; }
static int cmdClear(int, char**) { out("\033[H\033[2J"); return 0; }
static int cmdBasename(int argc, char** argv) { if (argc < 2) return usageError("basename"); Buffer b; b.append(FileSystem::baseName(argv[1])); while (b.len > 1 && b.data[b.len - 1] == '/') b.data[--b.len] = 0; if (argc > 2 && endsWith(b.text(), argv[2])) b.data[b.len - strlen(argv[2])] = 0; out("%s\n", b.text()); b.release(); return 0; }
static int cmdDirname(int argc, char** argv) {
    if (argc < 2) return usageError("dirname");
    size_t n = static_cast<size_t>(FileSystem::baseName(argv[1]) - argv[1]);
    while (n > 1 && argv[1][n - 1] == '/') n--;
    if (n) { outBytes(argv[1], n); out("\n"); } else out(".\n");
    return 0;
}

static int cmdEdit(int argc, char** argv) {
    char path[FileSystem::PATH_MAX_LEN];
    if (argc > 2) return usageError("edit");
    Node* n = g_fs.find(argc > 1 ? argv[1] : ".");
    if (!n && argc > 1) { // a new file
        if (const char* e = g_fs.writeText(argv[1], "")) { err("edit: %s: %s\n", argv[1], e); return 1; }
        n = g_fs.find(argv[1]);
    }
    if (!n) return 1;
    g_fs.pathOf(n, path);
    if (!deskEdit(path)) { err("edit: there is no desktop here; use nano\n"); return 1; }
    return 0;
}
static int cmdOpen(int argc, char** argv) {
    char path[FileSystem::PATH_MAX_LEN];
    if (argc > 2) return usageError("open");
    const Node* n = g_fs.find(argc > 1 ? argv[1] : ".");
    if (!n) { err("open: %s: %s\n", argv[1], g_fs.missing()); return 1; }
    if (!deskActive()) { err("open: there is no desktop here\n"); return 1; }
    g_fs.pathOf(n, path);
    deskOpen(path);
    return 0;
}
static int cmdHelp(int argc, char** argv) {
    if (argc > 1) {
        const Command* c = findCommand(argv[1]);
        if (!c) { err("help: nothing is called '%s'\n", argv[1]); return 1; }
        out("%s: %s\n\n", c->name, c->summary);
        // Alternatives are easier to read below each other.
        out("  ");
        for (const char* p = c->usage; *p; p++) { if (startsWith(p, " | ")) { out("\n  "); p += 2; } else outBytes(p, 1); }
        out("\n");
        return 0;
    }
    static const char* const GROUPS[] = {G_SYSTEM, G_NET, G_FILES, G_TEXT};
    for (const char* g : GROUPS) {
        out("\033[1;36m%s\033[0m\n", g);
        if (g == G_SYSTEM || g == G_NET) eachCommand([](const Command& c, void* want) { if (c.group == want) out("  \033[92m%-11s\033[0m %s\n", c.name, c.summary); }, const_cast<char*>(g));
        else {
            struct Line { const char* group; int at; } l = {g, 0};
            eachCommand([](const Command& c, void* ctx) {
                Line* k = static_cast<Line*>(ctx);
                if (c.group != k->group) return;
                if (k->at + 12 > (g_termCols < 100 ? g_termCols : 100)) { out("\n"); k->at = 0; }
                out(k->at ? "\033[92m%-10s\033[0m" : "  \033[92m%-10s\033[0m", c.name);
                k->at += k->at ? 10 : 12;
            }, &l);
            out("\n");
        }
    }
    out("\n`help NAME` explains one. Tab completes, the right arrow takes the grey suggestion,\nCtrl+R searches what you typed before, Ctrl and + or - changes the size of the letters.\n");
    return 0;
}

const Command CORE_COMMANDS[] = {
    {"help", cmdHelp, "help [COMMAND]", "list commands or explain one", G_SYSTEM},
    {"ls", cmdLs, "ls [-laAhtrS1dR] [FILE...]", "list directory contents", G_FILES},
    {"pwd", cmdPwd, "pwd", "print the current directory", G_FILES},
    {"cat", cmdCat, "cat [-n] [FILE...]", "print files", G_FILES},
    {"mkdir", cmdMkdir, "mkdir [-pv] DIR...", "create directories", G_FILES},
    {"rmdir", cmdRmdir, "rmdir DIR...", "remove empty directories", G_FILES},
    {"rm", cmdRm, "rm [-rfv] FILE...", "remove files or directories", G_FILES},
    {"cp", cmdCp, "cp [-rav] SOURCE... DEST", "copy files and directories", G_FILES},
    {"mv", cmdMv, "mv [-fv] SOURCE... DEST", "move or rename files", G_FILES},
    {"touch", cmdTouch, "touch FILE...", "create files or update their time", G_FILES},
    {"chmod", cmdChmod, "chmod MODE FILE...", "change permission bits (755, u+x)", G_FILES},
    {"stat", cmdStat, "stat FILE...", "show file details", G_FILES},
    {"find", cmdFind, "find [DIR] [-name PATTERN] [-type f|d]", "search for files", G_FILES},
    {"du", cmdDu, "du [-sh] [FILE...]", "show space used", G_FILES},
    {"echo", cmdEcho, "echo [-neE] [TEXT...]", "print text", G_TEXT},
    {"printf", cmdPrintf, "printf FORMAT [ARG...]", "print formatted text", G_TEXT},
    {"head", cmdHead, "head [-n LINES] [-c BYTES] [FILE...]", "print the first lines", G_TEXT},
    {"tail", cmdTail, "tail [-n LINES] [-c BYTES] [FILE...]", "print the last lines", G_TEXT},
    {"wc", cmdWc, "wc [-lwc] [FILE...]", "count lines, words and bytes", G_TEXT},
    {"grep", cmdGrep, "grep [-invclqorFs] PATTERN [FILE...]", "search text with a regular expression", G_TEXT},
    {"sed", cmdSed, "sed [-in] s/OLD/NEW/[g] [FILE...]", "edit a stream of text", G_TEXT},
    {"sort", cmdSort, "sort [-rnu] [FILE...]", "sort lines", G_TEXT},
    {"uniq", cmdUniq, "uniq [-cd] [FILE]", "drop repeated lines", G_TEXT},
    {"cut", cmdCut, "cut -d CHAR -f LIST | -c LIST [FILE...]", "print parts of lines", G_TEXT},
    {"tr", cmdTr, "tr [-ds] SET1 [SET2]", "replace or delete characters", G_TEXT},
    {"tee", cmdTee, "tee [-a] [FILE...]", "copy input to files and output", G_TEXT},
    {"xargs", cmdXargs, "xargs [COMMAND [ARG...]]", "turn input into arguments", G_TEXT},
    {"seq", cmdSeq, "seq [FIRST [STEP]] LAST", "print a sequence of numbers", G_TEXT},
    {"less", cmdLess, "less [FILE]", "view text page by page", G_FILES},
    {"open", cmdOpen, "open [FILE|FOLDER]", "show it in the window of the program for it", G_FILES},
    {"edit", cmdEdit, "edit [FILE|FOLDER]", "open MrHakEditor, for programs", G_FILES},
    {"nano", cmdNano, "nano [FILE]", "edit a text file", G_FILES},
    {"hash", cmdHash, "hash [-a md5|sha1|sha256|sha384] [FILE...]", "print checksums (SHA-256 unless told otherwise)", G_TEXT},
    {"base64", cmdBase64, "base64 [-d] [FILE]", "encode or decode base64", G_TEXT},
    {"hexdump", cmdHexdump, "hexdump [-C] [FILE]", "show bytes in hexadecimal", G_TEXT},
    {"basename", cmdBasename, "basename PATH [SUFFIX]", "strip the directory from a path", G_TEXT},
    {"dirname", cmdDirname, "dirname PATH", "strip the last part of a path", G_TEXT},
    {"date", cmdDate, "date [+FORMAT|set \"YYYY-MM-DD HH:MM:SS\"|zone [+HOURS]|sync|source]", "show or set the clock", G_SYSTEM},
    {"browser", cmdBrowser, "browser [-d|-t] [ADDRESS] | browser [-d|-t] text ADDRESS", "web browser (-t: through Tor, -d: without); text: print a page", G_NET},
    {"top", cmdTop, "top [list]", "task manager: processor, memory, network and what is running", G_SYSTEM},
    {"sleep", cmdSleep, "sleep SECONDS", "wait", G_SYSTEM},
    {"time", cmdTime, "time COMMAND [ARG...]", "measure how long a command takes", G_SYSTEM},
    {"true", cmdTrue, "true", "succeed", nullptr},
    {"false", cmdFalse, "false", "fail", nullptr},
    {"clear", cmdClear, "clear", "clear the screen", G_SYSTEM},
    {nullptr, nullptr, nullptr, nullptr, nullptr},
};
