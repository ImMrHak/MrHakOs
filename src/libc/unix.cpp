#include <clock.hpp>
#include <console.hpp>
#include <cpu.hpp>
#include <crypto.hpp>
#include <filesystem.hpp>
#include <interrupts.hpp>
#include <kernel.hpp>
#include <linux.hpp>
#include <nettools.hpp>
#include <serial.hpp>
#include <shell.hpp>
#include <spoof.hpp>
#include <string.hpp>
#include <task.hpp>
#include <text.hpp>
#include <top.hpp>
#include <users.hpp>

// More of the small commands that everyone knows from Linux. The complete ones of GNU
// can be installed (pkg install coreutils); these are there from the start.

static int fail(const char* command, const char* what, const char* problem) { err("%s: %s: %s\n", command, what, problem); return 1; }
struct Lines { // of a text; the ends are cut off in place
    Buffer b;
    char** at = nullptr;
    int n = 0;
    bool from(const char* command, int argc, char** argv, int first) {
        bool ok = readInput(command, argc, argv, first, b);
        int most = 1;
        for (size_t i = 0; i < b.len; i++) if (b.data[i] == '\n') most++;
        at = static_cast<char**>(kmallocAny(static_cast<size_t>(most) * sizeof(char*)));
        if (!at) return false;
        for (size_t i = 0; i < b.len;) { at[n++] = b.data + i; while (i < b.len && b.data[i] != '\n') i++; if (i < b.len) b.data[i++] = '\0'; }
        return ok;
    }
    ~Lines() { kfree(at); b.release(); }
};
static bool flag(int argc, char** argv, int* first, char letter) { // -x anywhere in the options before the names
    bool on = false;
    for (int i = 1; i < argc && argv[i][0] == '-' && argv[i][1]; i++) { *first = i + 1; for (const char* p = argv[i] + 1; *p; p++) if (*p == letter) on = true; }
    return on;
}
static bool countOption(int argc, char** argv, int* first, uint32_t* n) { // -n N, -nN or -N
    if (argc < 2 || argv[1][0] != '-') return true;
    const char* t = argv[1] + 1;
    if (*t && (*t < '0' || *t > '9')) t++;
    *first = 2;
    if (!*t) { if (argc < 3) return false; t = argv[2]; *first = 3; }
    return parseNumber(t, n);
}

// ---- Files ----
static int cmdLn(int argc, char** argv) {
    int i = 1;
    bool soft = flag(argc, argv, &i, 's'), force = flag(argc, argv, &i, 'f');
    if (argc - i < 1 || argc - i > 2) return usageError("ln");
    const char *target = argv[i], *name = argc - i == 2 ? argv[i + 1] : FileSystem::baseName(target);
    char path[FileSystem::PATH_MAX_LEN];
    Node* n = g_fs.find(name);
    if (n && n->dir) { formatText(path, sizeof(path), "%s/%s", name, FileSystem::baseName(target)); name = path; }
    if (force && g_fs.find(name, false)) g_fs.remove(name, false);
    if (!soft) { err("ln: only links with -s are possible here\n"); return 1; }
    const char* why = g_fs.symlink(target, name);
    return why ? fail("ln", name, why) : 0;
}
static int cmdReadlink(int argc, char** argv) {
    int i = 1;
    bool all = flag(argc, argv, &i, 'f');
    if (i >= argc) return usageError("readlink");
    Node* n = g_fs.find(argv[i], all);
    if (!n || (!all && !n->link)) return 1;
    char path[FileSystem::PATH_MAX_LEN];
    if (all) { g_fs.pathOf(n, path); out("%s\n", path); } else out("%s\n", n->data.text());
    return 0;
}
static int cmdRealpath(int argc, char** argv) {
    if (argc < 2) return usageError("realpath");
    int bad = 0;
    for (int i = 1; i < argc; i++) { char path[FileSystem::PATH_MAX_LEN]; Node* n = g_fs.find(argv[i]); if (!n) { bad = fail("realpath", argv[i], g_fs.missing()); continue; } g_fs.pathOf(n, path); out("%s\n", path); }
    return bad;
}
static void branch(Node* dir, Buffer& lead, int deep, int most, bool all, uint32_t* folders, uint32_t* files) {
    for (Node* n = dir->child; n && !interruptRequested(); n = n->next) {
        if (!all && n->name[0] == '.') continue;
        Node* next = n->next;
        while (next && !all && next->name[0] == '.') next = next->next;
        const char* c = n->dir ? "\033[94m" : n->link ? "\033[96m" : n->mode & 0111 ? "\033[92m" : "";
        if (!outIsTerminal()) c = "";
        out("%s%s%s%s%s%s%s\n", lead.text(), next ? "\u251C\u2500\u2500 " : "\u2514\u2500\u2500 ", c, n->name, *c ? "\033[0m" : "", n->link ? " -> " : "", n->link ? n->data.text() : "");
        if (!n->dir) { ++*files; continue; }
        ++*folders;
        if (deep >= most || !FileSystem::may(n, FileSystem::R)) continue;
        size_t was = lead.len;
        lead.append(next ? "\u2502   " : "    ");
        branch(n, lead, deep + 1, most, all, folders, files);
        lead.len = was; lead.data[was] = '\0';
    }
}
static int cmdTree(int argc, char** argv) {
    int i = 1;
    bool all = flag(argc, argv, &i, 'a');
    uint32_t most = 60, folders = 0, files = 0;
    for (int k = 1; k + 1 < argc; k++) if (!strcmp(argv[k], "-L")) { if (!parseNumber(argv[k + 1], &most, 60) || !most) return usageError("tree"); if (i == k + 1) i = k + 2; }
    const char* name = i < argc ? argv[i] : ".";
    Node* n = g_fs.find(name);
    if (!n) return fail("tree", name, g_fs.missing());
    FsWalk walk;
    Buffer lead;
    out("%s\n", name);
    if (n->dir) branch(n, lead, 1, static_cast<int>(most), all, &folders, &files);
    out("\n%u folder%s, %u file%s\n", folders, folders == 1 ? "" : "s", files, files == 1 ? "" : "s");
    lead.release();
    return 0;
}
static int cmdMktemp(int argc, char** argv) {
    int i = 1;
    bool dir = flag(argc, argv, &i, 'd');
    char path[64];
    do {
        uint8_t r[10];
        rng_bytes(r, sizeof(r));
        copyText(path, sizeof(path), "/tmp/tmp.");
        for (int k = 0; k < 10; k++) path[9 + k] = "ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz23456789"[r[k] % 57];
        path[19] = '\0';
    } while (g_fs.find(path, false));
    const char* why = dir ? g_fs.mkdir(path) : g_fs.write(path, "", 0);
    if (why) return fail("mktemp", path, why);
    g_fs.chmod(g_fs.find(path), dir ? 0700 : 0600);
    out("%s\n", path);
    return 0;
}
static int cmdTruncate(int argc, char** argv) {
    uint32_t size;
    if (argc < 4 || strcmp(argv[1], "-s") || !parseNumber(argv[2], &size, 1u << 30)) return usageError("truncate");
    int bad = 0;
    for (int i = 3; i < argc; i++) {
        Buffer b;
        b.limit = 1u << 30;
        g_fs.read(argv[i], b);
        static const char ZERO[512] = {};
        while (b.len < size) if (!b.append(ZERO, size - b.len < 512 ? size - b.len : 512)) break;
        const char* why = b.len < size ? "Cannot allocate memory" : g_fs.write(argv[i], b.text(), size);
        if (why) bad = fail("truncate", argv[i], why);
        b.release();
    }
    return bad;
}
static int cmdSplit(int argc, char** argv) {
    uint32_t per = 1000;
    int i = 1;
    if (!countOption(argc, argv, &i, &per) || !per) return usageError("split");
    Lines l;
    if (!l.from("split", i < argc ? i + 1 : i, argv, i)) return 1;
    const char* start = i + 1 < argc ? argv[i + 1] : "x";
    for (int k = 0, part = 0; k < l.n && part < 676; part++) {
        char name[200];
        formatText(name, sizeof(name), "%s%c%c", start, 'a' + part / 26, 'a' + part % 26);
        Buffer b;
        b.limit = 1u << 30;
        for (uint32_t n = 0; n < per && k < l.n; n++, k++) { b.append(l.at[k]); b.append("\n"); }
        const char* why = g_fs.write(name, b.text(), b.len);
        b.release();
        if (why) return fail("split", name, why);
    }
    return 0;
}

// ---- Text ----
static int cmdTac(int argc, char** argv) { Lines l; bool ok = l.from("tac", argc, argv, 1); for (int i = l.n; i-- > 0;) out("%s\n", l.at[i]); return !ok; }
static int cmdRev(int argc, char** argv) {
    Lines l;
    bool ok = l.from("rev", argc, argv, 1);
    for (int i = 0; i < l.n; i++) { char* s = l.at[i]; for (size_t a = 0, b = strlen(s); a + 1 < b; a++, b--) { char t = s[a]; s[a] = s[b - 1]; s[b - 1] = t; } out("%s\n", s); }
    return !ok;
}
static int cmdNl(int argc, char** argv) { Lines l; bool ok = l.from("nl", argc, argv, 1); for (int i = 0, n = 1; i < l.n; i++) if (l.at[i][0]) out("%6d\t%s\n", n++, l.at[i]); else out("\n"); return !ok; }
static int cmdFold(int argc, char** argv) {
    uint32_t w = 80;
    int i = 1;
    if (!countOption(argc, argv, &i, &w) || !w) return usageError("fold");
    Lines l;
    bool ok = l.from("fold", argc, argv, i);
    for (int k = 0; k < l.n; k++) { const char* s = l.at[k]; size_t n = strlen(s); while (n > w) { outBytes(s, w); out("\n"); s += w; n -= w; } out("%s\n", s); }
    return !ok;
}
static int cmdPaste(int argc, char** argv) {
    if (argc < 2 || argc > 9) return usageError("paste");
    Lines l[8];
    int most = 0;
    for (int i = 1; i < argc; i++) { if (!l[i - 1].from("paste", i + 1, argv, i)) return 1; if (l[i - 1].n > most) most = l[i - 1].n; }
    for (int k = 0; k < most; k++) for (int i = 0; i < argc - 1; i++) out("%s%s", k < l[i].n ? l[i].at[k] : "", i + 2 < argc ? "\t" : "\n");
    return 0;
}
static int cmdComm(int argc, char** argv) {
    int i = 1;
    bool a1 = !flag(argc, argv, &i, '1'), a2 = !flag(argc, argv, &i, '2'), a3 = !flag(argc, argv, &i, '3');
    if (argc - i != 2) return usageError("comm");
    Lines a, b;
    if (!a.from("comm", i + 1, argv, i) || !b.from("comm", i + 2, argv, i + 1)) return 1;
    for (int x = 0, y = 0; x < a.n || y < b.n;) {
        int c = x == a.n ? 1 : y == b.n ? -1 : strcmp(a.at[x], b.at[y]);
        if (c < 0) { if (a1) out("%s\n", a.at[x]); x++; } else if (c > 0) { if (a2) out("%s%s\n", a1 ? "\t" : "", b.at[y]); y++; } else { if (a3) out("%s%s%s\n", a1 ? "\t" : "", a2 ? "\t" : "", a.at[x]); x++; y++; }
    }
    return 0;
}
static int cmdCmp(int argc, char** argv) {
    if (argc != 3) return usageError("cmp");
    Buffer a, b;
    int status = readInput("cmp", 2, argv, 1, a) && readInput("cmp", 3, argv, 2, b) ? 0 : 2;
    if (!status) {
        size_t i = 0, line = 1;
        while (i < a.len && i < b.len && a.data[i] == b.data[i]) if (a.data[i++] == '\n') line++;
        if (i < a.len && i < b.len) { out("%s %s differ: byte %u, line %u\n", argv[1], argv[2], static_cast<uint32_t>(i + 1), static_cast<uint32_t>(line)); status = 1; }
        else if (a.len != b.len) { err("cmp: %s ends first, after %u bytes\n", a.len < b.len ? argv[1] : argv[2], static_cast<uint32_t>(i)); status = 1; }
    }
    a.release(); b.release();
    return status;
}
static int cmdDiff(int argc, char** argv) { // the longest common lines; as `diff -u` shows it
    int i = 1;
    bool quiet = flag(argc, argv, &i, 'q');
    if (argc - i != 2) return usageError("diff");
    Lines a, b;
    if (!a.from("diff", i + 1, argv, i) || !b.from("diff", i + 2, argv, i + 1)) return 2;
    int from = 0, na = a.n, nb = b.n;
    while (from < na && from < nb && !strcmp(a.at[from], b.at[from])) from++;
    while (na > from && nb > from && !strcmp(a.at[na - 1], b.at[nb - 1])) { na--; nb--; }
    if (na == from && nb == from) return 0;
    if (quiet) { out("Files %s and %s differ\n", argv[i], argv[i + 1]); return 1; }
    size_t w = static_cast<size_t>(nb - from) + 1, h = static_cast<size_t>(na - from) + 1;
    if (h * w > (64u << 20)) { err("diff: too many changed lines\n"); return 2; }
    uint32_t* best = static_cast<uint32_t*>(kmallocAny(h * w * 4)); // length of what the rests have in common
    if (!best) { err("diff: not enough memory\n"); return 2; }
    memset(best, 0, h * w * 4);
    for (int x = na - 1; x >= from; x--) {
        if (interruptRequested()) { kfree(best); return 130; }
        for (int y = nb - 1; y >= from; y--) {
            uint32_t* c = best + static_cast<size_t>(x - from) * w + (y - from);
            *c = !strcmp(a.at[x], b.at[y]) ? c[w + 1] + 1 : c[w] > c[1] ? c[w] : c[1];
        }
    }
    bool colour = outIsTerminal();
    const char *red = colour ? "\033[91m" : "", *green = colour ? "\033[92m" : "", *blue = colour ? "\033[96m" : "", *end = colour ? "\033[0m" : "";
    out("--- %s\n+++ %s\n", argv[i], argv[i + 1]);
    int x = from, y = from, top = from > 3 ? from - 3 : 0, a1 = na + 3 < a.n ? na + 3 : a.n, b1 = nb + 3 < b.n ? nb + 3 : b.n;
    out("%s@@ -%d,%d +%d,%d @@%s\n", blue, top + 1, a1 - top, top + 1, b1 - top, end);
    for (int k = top; k < from; k++) out(" %s\n", a.at[k]);
    while (x < na || y < nb) {
        const uint32_t* c = best + static_cast<size_t>(x - from) * w + (y - from);
        if (x < na && y < nb && !strcmp(a.at[x], b.at[y])) { out(" %s\n", a.at[x]); x++; y++; }
        else if (y == nb || (x < na && c[w] >= c[1])) out("%s-%s%s\n", red, a.at[x++], end);
        else out("%s+%s%s\n", green, b.at[y++], end);
    }
    for (int k = na; k < a1; k++) out(" %s\n", a.at[k]);
    kfree(best);
    return 1;
}
static int cmdStrings(int argc, char** argv) {
    uint32_t least = 4;
    int i = 1;
    if (!countOption(argc, argv, &i, &least) || !least) return usageError("strings");
    Buffer b;
    bool ok = readInput("strings", argc, argv, i, b);
    for (size_t k = 0; k < b.len && !interruptRequested();) {
        size_t from = k;
        while (k < b.len && ((b.data[k] >= ' ' && b.data[k] < 127) || b.data[k] == '\t')) k++;
        if (k - from >= least) { outBytes(b.data + from, k - from); out("\n"); }
        if (k == from) k++;
    }
    b.release();
    return !ok;
}
static int cmdShuf(int argc, char** argv) {
    uint32_t most = 0xFFFFFFFF;
    int i = 1;
    if (!countOption(argc, argv, &i, &most)) return usageError("shuf");
    Lines l;
    bool ok = l.from("shuf", argc, argv, i);
    for (int k = l.n; k > 1; k--) { uint32_t r; rng_bytes(reinterpret_cast<uint8_t*>(&r), 4); int j = static_cast<int>(r % static_cast<uint32_t>(k)); char* t = l.at[k - 1]; l.at[k - 1] = l.at[j]; l.at[j] = t; }
    for (int k = 0; k < l.n && static_cast<uint32_t>(k) < most; k++) out("%s\n", l.at[k]);
    return !ok;
}
static int cmdYes(int argc, char** argv) { // a pipe is read when the writer is done, so it has to end some time
    for (uint32_t i = 0; (outIsTerminal() || i < 100000) && !interruptRequested(); i++) { for (int k = 1; k < argc; k++) out("%s%s", argv[k], k + 1 < argc ? " " : ""); out(argc < 2 ? "y\n" : "\n"); }
    return 0;
}
static int cmdFactor(int argc, char** argv) {
    if (argc < 2) return usageError("factor");
    for (int i = 1; i < argc; i++) {
        uint32_t n;
        if (!parseNumber(argv[i], &n) || !n) return fail("factor", argv[i], "invalid number");
        out("%u:", n);
        for (uint32_t p = 2; p <= n / p; p++) while (n % p == 0) { out(" %u", p); n /= p; }
        if (n > 1) out(" %u", n);
        out("\n");
    }
    return 0;
}

// ---- The system ----
static const char* hostName() { static Buffer b; b.clear(); if (g_fs.read("/etc/hostname", b)) return "mrhakos"; while (b.len && b.data[b.len - 1] == '\n') b.data[--b.len] = '\0'; return b.text(); }
static const char* machine() { return sizeof(void*) == 8 ? "x86_64" : "i686"; }
static int cmdUname(int argc, char** argv) {
    int i = 1;
    bool a = flag(argc, argv, &i, 'a'), s = flag(argc, argv, &i, 's'), n = flag(argc, argv, &i, 'n'), r = flag(argc, argv, &i, 'r'), m = flag(argc, argv, &i, 'm');
    if (!a && !n && !r && !m) s = true;
    const char* gap = "";
    auto part = [&](bool on, const char* t) { if (on || a) { out("%s%s", gap, t); gap = " "; } };
    part(s, "MrHakOS"); part(n, hostName()); part(r, MRHAKOS_VERSION); part(m, machine());
    out("\n");
    return 0;
}
static int cmdArch(int, char**) { out("%s\n", machine()); return 0; }
static int cmdNproc(int, char**) { out("1\n"); return 0; } // all of the system runs on one
static int cmdWhoami(int, char**) { out("%s\n", userName(g_cred.uid)); return 0; }
static int cmdId(int argc, char** argv) {
    int i = 1;
    bool u = flag(argc, argv, &i, 'u'), g = flag(argc, argv, &i, 'g'), n = flag(argc, argv, &i, 'n');
    User who;
    if (i < argc ? !userFind(argv[i], &who) : !userFind(userName(g_cred.uid), &who)) return fail("id", i < argc ? argv[i] : "you", "no such user");
    if (u) { if (n) out("%s\n", who.name); else out("%u\n", who.uid); return 0; }
    if (g) { if (n) out("%s\n", groupName(who.gid)); else out("%u\n", who.gid); return 0; }
    out("uid=%u(%s) gid=%u(%s) groups=%u(%s)%s\n", who.uid, who.name, who.gid, groupName(who.gid), who.gid, groupName(who.gid), who.sudoer ? ",27(sudo)" : "");
    return 0;
}
static void running(char* t, uint32_t cap) { uint32_t m = timerMillis() / 60000; if (m >= 1440) formatText(t, cap, "%u days, %u:%02u", m / 1440, m / 60 % 24, m % 60); else formatText(t, cap, "%u:%02u", m / 60, m % 60); }
static int cmdUptime(int, char**) {
    char t[48];
    running(t, sizeof(t));
    DateTime d = splitTime(clockLocal(clockUnixTime()));
    sampleSystem();
    out(" %02d:%02d:%02d up %s, processor %u%% busy\n", d.hour, d.minute, d.second, t, g_load.count ? (g_load.cpu[g_load.at(0)] + 5u) / 10 : 0);
    return 0;
}
static void sizes(char* t, uint32_t cap, uint64_t bytes, bool human) { if (human) humanSize(t, cap, bytes); else formatText(t, cap, "%u", static_cast<uint32_t>(bytes >> 10)); }
static int cmdFree(int argc, char** argv) {
    int i = 1;
    bool human = flag(argc, argv, &i, 'h');
    HeapStats h = heapStats();
    uint64_t files = FileSystem::usage(g_fs.root());
    char a[16], b[16], c[16], d[16];
    sizes(a, 16, h.total, human); sizes(b, 16, h.used, human); sizes(c, 16, h.total - h.used, human); sizes(d, 16, files, human);
    out("%-8s%12s%12s%12s%12s\n%-8s%12s%12s%12s%12s\n%-8s%12s%12s%12s\n", "", "total", "used", "free", "files", "Mem:", a, b, c, d, "Swap:", "0", "0", "0");
    return 0;
}
static int cmdDf(int argc, char** argv) {
    int i = 1;
    bool human = flag(argc, argv, &i, 'h');
    HeapStats h = heapStats();
    uint64_t used = FileSystem::usage(g_fs.root()), room = h.total - h.used;
    char a[16], b[16], c[16];
    sizes(a, 16, used + room, human); sizes(b, 16, used, human); sizes(c, 16, room, human);
    out("%-12s%12s%12s%12s %4s Mounted on\n%-12s%12s%12s%12s %3u%% /\n", "Filesystem", human ? "Size" : "1K-blocks", "Used", "Available", "Use%", "memory", a, b, c, static_cast<uint32_t>((used + 1) * 100 / (used + room + 1)));
    return 0;
}
static int cmdPs(int argc, char** argv) {
    bool all = false;
    for (int i = 1; i < argc; i++) for (const char* p = argv[i]; *p; p++) if (*p == 'a' || *p == 'e' || *p == 'A' || *p == 'x') all = true;
    static Task* list[128];
    int n = tasksCollect(list, 128, -1);
    out("%5s %-8s %6s %8s %8s  %s\n", "PID", "TTY", "%CPU", "MEMORY", "TIME", "COMMAND");
    for (int i = 0; i < n; i++) {
        const Task* t = list[i];
        if (!all && t->console != console()) continue;
        uint32_t kb = 0, share = t->share, s = taskMillis(t) / 1000;
        linuxTask(t, &kb, &share);
        char tty[12], size[16];
        if (t->user && t->console >= g_consoles && t->console < g_consoles + CONSOLES) formatText(tty, sizeof(tty), "tty%d", static_cast<int>(t->console - g_consoles) + 1); else copyText(tty, sizeof(tty), "?");
        if (kb) humanSize(size, sizeof(size), static_cast<uint64_t>(kb) << 10); else copyText(size, sizeof(size), "-");
        out("%5d %-8s %4u.%u %8s %5u:%02u  %s\n", t->id, tty, share / 10, share % 10, size, s / 60, s % 60, taskLabel(t));
    }
    return 0;
}
static int cmdPgrep(int argc, char** argv) { // also pkill and killall
    bool end = argv[0][1] != 'g', exact = argv[0][0] == 'k', found = false;
    int i = 1;
    bool names = flag(argc, argv, &i, 'l');
    if (i >= argc) return usageError(argv[0]);
    static Task* list[128];
    int n = tasksCollect(list, 128, -1);
    for (int k = 0; k < n; k++) {
        Task* t = list[k];
        const char* name = taskLabel(t);
        if (exact ? strcmp(name, argv[i]) && strcmp(t->name, argv[i]) : !findText(name, argv[i]) && !findText(t->name, argv[i])) continue;
        if (t == taskCurrent()) continue;
        if (!end) { found = true; if (names) out("%d %s\n", t->id, name); else out("%d\n", t->id); continue; }
        const char* why = t->linux ? linuxEnd(t) : shellEndTask(t->id, true);
        if (why) err("%s: %s: %s\n", argv[0], name, why); else found = true;
    }
    if (!found && end) err("%s: %s: no such task\n", argv[0], argv[i]);
    return !found;
}
static int cmdLscpu(int, char**) {
    const SystemSpoofProfile& p = getSpoofProfile();
    out("Architecture:  %s\nVendor:        %s\nModel name:    %s\nFamily:        %u\nModel:         %u\nStepping:      %u\nSpeed now:     %u MHz\nIn use:        1 processor\n", machine(), p.cpuVendor, cpuName(), p.cpuFamily, p.cpuModel, p.cpuStepping, cpuSpeedMhz());
    return 0;
}
static int cmdNeofetch(int, char**) {
    static const char* const ART[] = {"    .-======-.    ", "  .=+-.    .-+=.  ", " =+.          .+= ", "-+.    .--.    .+-", "+=    +####+    =+", "-+.    '--'    .+-", " =+.          .+= ", "  '=+-.    .-+='  ", "    '-======-'    "};
    char t[9][96] = {}, a[16], b[16];
    HeapStats h = heapStats();
    formatText(t[0], 96, "\033[96m%s\033[0m@\033[96m%s\033[0m", userName(g_cred.uid), hostName());
    copyText(t[1], 96, "-----------------");
    formatText(t[2], 96, "\033[94mSystem\033[0m     MrHakOS %s %s", MRHAKOS_VERSION, machine());
    char up[48];
    running(up, sizeof(up));
    formatText(t[3], 96, "\033[94mRunning\033[0m    %s", up);
    formatText(t[4], 96, "\033[94mTerminal\033[0m   %d x %d", g_termCols, g_termRows);
    formatText(t[5], 96, "\033[94mProcessor\033[0m  %s", cpuName());
    humanSize(a, sizeof(a), h.used); humanSize(b, sizeof(b), h.total);
    formatText(t[6], 96, "\033[94mMemory\033[0m     %s of %s", a, b);
    formatText(t[7], 96, "\033[94mNetwork\033[0m    %s", g_net->getInfo().ipAddress ? ipText(g_net->getInfo().ipAddress) : "offline");
    copyText(t[8], 96, "\033[40m   \033[41m   \033[42m   \033[43m   \033[44m   \033[45m   \033[46m   \033[47m   \033[0m");
    for (int i = 0; i < 9; i++) out("\033[%dm%s\033[0m  %s\n", i < 4 ? 96 : i < 6 ? 94 : 95, ART[i], t[i]);
    return 0;
}
static int cmdWatch(int argc, char** argv) {
    uint32_t every = 2;
    int i = 1;
    if (argc > 1 && startsWith(argv[1], "-n") && !countOption(argc, argv, &i, &every)) return usageError("watch");
    if (i >= argc || !every) return usageError("watch");
    Buffer line;
    for (; i < argc; i++) { line.append(argv[i]); line.append(" "); }
    int status = 0;
    while (!interruptRequested()) {
        out("\033[H\033[2J\033[90mEvery %u s: %s\033[0m\n\n", every, line.text());
        status = shellRun(line.text());
        for (uint32_t from = timerMillis(); timerMillis() - from < every * 1000 && !interruptRequested();) { netTick(); cpuRelax(); }
    }
    line.release();
    return status;
}
static int cmdCal(int argc, char** argv) {
    DateTime now = splitTime(clockLocal(clockUnixTime()));
    uint32_t month = static_cast<uint32_t>(now.month), year = static_cast<uint32_t>(now.year);
    if (argc == 3 ? !parseNumber(argv[1], &month, 12) || !month || !parseNumber(argv[2], &year, 9999) || year < 1970 : argc != 1) return usageError("cal");
    int m = static_cast<int>(month), y = static_cast<int>(year), first = splitTime(joinTime(y, m, 1, 12, 0, 0)).weekday, days = 28;
    while (days < 31 && splitTime(joinTime(y, m, days, 12, 0, 0) + 86400).month == m) days++;
    out("      %.3s %d\nSu Mo Tu We Th Fr Sa\n%*s", MONTHS[m - 1], y, first * 3, "");
    for (int d = 1; d <= days; d++) {
        bool today = d == now.day && m == now.month && y == now.year && outIsTerminal();
        out("%s%2d%s%s", today ? "\033[7m" : "", d, today ? "\033[0m" : "", (first + d) % 7 && d < days ? " " : "\n");
    }
    return 0;
}

extern const Command UNIX_COMMANDS[];
const Command UNIX_COMMANDS[] = {
    {"ln", cmdLn, "ln -s [-f] TARGET [NAME]", "make a link to a file or folder", G_FILES},
    {"readlink", cmdReadlink, "readlink [-f] LINK", "show where a link leads", G_FILES},
    {"realpath", cmdRealpath, "realpath FILE...", "show the full path", G_FILES},
    {"tree", cmdTree, "tree [-a] [-L DEPTH] [FOLDER]", "show folders as a tree", G_FILES},
    {"mktemp", cmdMktemp, "mktemp [-d]", "make a temporary file or folder", G_FILES},
    {"truncate", cmdTruncate, "truncate -s BYTES FILE...", "give files this size", G_FILES},
    {"split", cmdSplit, "split [-l LINES] [FILE [PREFIX]]", "cut a file into pieces", G_FILES},
    {"df", cmdDf, "df [-h]", "room for files", G_FILES},
    {"tac", cmdTac, "tac [FILE...]", "print lines, the last one first", G_TEXT},
    {"rev", cmdRev, "rev [FILE...]", "turn each line around", G_TEXT},
    {"nl", cmdNl, "nl [FILE...]", "number the lines", G_TEXT},
    {"fold", cmdFold, "fold [-w WIDTH] [FILE...]", "break long lines", G_TEXT},
    {"paste", cmdPaste, "paste FILE...", "put the lines of files side by side", G_TEXT},
    {"comm", cmdComm, "comm [-123] FILE FILE", "compare two sorted files", G_TEXT},
    {"cmp", cmdCmp, "cmp FILE FILE", "find the first difference", G_TEXT},
    {"diff", cmdDiff, "diff [-q] FILE FILE", "show the lines that differ", G_TEXT},
    {"strings", cmdStrings, "strings [-n LENGTH] [FILE...]", "show the text in any file", G_TEXT},
    {"shuf", cmdShuf, "shuf [-n COUNT] [FILE...]", "mix the lines", G_TEXT},
    {"yes", cmdYes, "yes [TEXT]", "print the same again and again", G_TEXT},
    {"factor", cmdFactor, "factor NUMBER...", "find the prime factors", G_TEXT},
    {"uname", cmdUname, "uname [-asnrm]", "name and version of the system", G_SYSTEM},
    {"arch", cmdArch, "arch", "kind of processor", G_SYSTEM},
    {"nproc", cmdNproc, "nproc", "number of processors in use", G_SYSTEM},
    {"whoami", cmdWhoami, "whoami", "your name", G_SYSTEM},
    {"id", cmdId, "id [-ugn] [USER]", "numbers and groups of a user", G_SYSTEM},
    {"uptime", cmdUptime, "uptime", "how long the system has been running", G_SYSTEM},
    {"free", cmdFree, "free [-h]", "memory in use", G_SYSTEM},
    {"ps", cmdPs, "ps [aux]", "list tasks and programs", G_SYSTEM},
    {"pgrep", cmdPgrep, "pgrep [-l] NAME", "find tasks by name", G_SYSTEM},
    {"pkill", cmdPgrep, "pkill NAME", "end tasks whose name has this in it", G_SYSTEM},
    {"killall", cmdPgrep, "killall NAME", "end tasks with this name", G_SYSTEM},
    {"lscpu", cmdLscpu, "lscpu", "about the processor", G_SYSTEM},
    {"neofetch", cmdNeofetch, "neofetch", "the system at a glance", G_SYSTEM},
    {"watch", cmdWatch, "watch [-n SECONDS] COMMAND...", "run a command again and again", G_SYSTEM},
    {"cal", cmdCal, "cal [MONTH YEAR]", "show a calendar", G_SYSTEM},
    {nullptr, nullptr, nullptr, nullptr, nullptr}};
