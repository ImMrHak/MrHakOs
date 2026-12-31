#include <shell.hpp>
#include <console.hpp>
#include <filesystem.hpp>
#include <interrupts.hpp>
#include <linux.hpp>
#include <kernel.hpp>
#include <serial.hpp>
#include <string.hpp>
#include <task.hpp>
#include <text.hpp>
#include <users.hpp>

Stream g_stdout, g_stderr;
const Buffer* g_stdin = nullptr;
static size_t g_stdinAt = 0;            // how much of it was consumed, so `read` can take it line by line

static int g_status = 0;
static bool g_exit = false;
static int g_depth = 0;                 // nested scripts and $(...)
static bool tooDeep() {
    if (g_depth < 200 && taskStackLeft() > (72u << 10)) return false;
    err("sh: too deeply nested\n");
    return true;
}

// ---------------------------------------------------------------------------
// Streams
// ---------------------------------------------------------------------------
void streamWrite(Stream& s, const char* d, size_t n) {
    if (s.discard) return;
    if (s.buffer) s.buffer->append(d, n);
    else termWrite(d, n);
}
static void print(Stream& s, const char* fmt, va_list args) {
    Buffer b;
    appendFormatV(b, fmt, args);
    streamWrite(s, b.text(), b.len);
    b.release();
}
void out(const char* fmt, ...) { va_list a; va_start(a, fmt); print(g_stdout, fmt, a); va_end(a); }
void err(const char* fmt, ...) { va_list a; va_start(a, fmt); print(g_stderr, fmt, a); va_end(a); }
void outBytes(const void* d, size_t n) { streamWrite(g_stdout, static_cast<const char*>(d), n); }
void outLabel(const char* name) { out(outIsTerminal() ? "  \033[36m%-14s\033[0m" : "%-14s", name); }
bool outIsTerminal() { return !g_stdout.buffer && !g_stdout.discard; }

// ---------------------------------------------------------------------------
// Variables and aliases
// ---------------------------------------------------------------------------
struct Pair { char* name; char* value; bool exported; Pair* next; };
static Pair* g_vars = nullptr;
static Pair* g_aliases = nullptr;
static Pair* g_functions = nullptr;     // name and source text of the body
static int g_argc = 0;                  // positional parameters $1...
static char** g_argv = nullptr;

static char* duplicate(const char* s) {
    size_t n = strlen(s) + 1;
    char* d = static_cast<char*>(kmalloc(n));
    if (d) memcpy(d, s, n);
    return d;
}
static Pair* findPair(Pair* list, const char* name) {
    for (; list; list = list->next) if (strcmp(list->name, name) == 0) return list;
    return nullptr;
}
static void setPair(Pair** list, const char* name, const char* value) {
    Pair* p = findPair(*list, name);
    char* v = duplicate(value);
    if (!v) return;
    if (p) { kfree(p->value); p->value = v; return; }
    p = static_cast<Pair*>(kmalloc(sizeof(Pair)));
    char* n = duplicate(name);
    if (!p || !n) { kfree(p); kfree(n); kfree(v); return; }
    p->name = n; p->value = v; p->exported = false;
    while (*list && strcmp((*list)->name, name) < 0) list = &(*list)->next;
    p->next = *list;
    *list = p;
}
static Pair* clonePairs(const Pair* list, bool exportedOnly = false) {
    Pair* first = nullptr;
    Pair** at = &first;
    for (; list; list = list->next) {
        if (exportedOnly && !list->exported) continue;
        Pair* p = static_cast<Pair*>(kmalloc(sizeof(Pair)));
        if (!p) break;
        *p = {duplicate(list->name), duplicate(list->value), list->exported, nullptr};
        if (!p->name || !p->value) { kfree(p->name); kfree(p->value); kfree(p); break; }
        *at = p;
        at = &p->next;
    }
    return first;
}
static void freePairs(Pair*& list) {
    while (Pair* p = list) { list = p->next; kfree(p->name); kfree(p->value); kfree(p); }
}
static bool removePair(Pair** list, const char* name) {
    for (; *list; list = &(*list)->next) {
        Pair* p = *list;
        if (strcmp(p->name, name)) continue;
        *list = p->next;
        kfree(p->name); kfree(p->value); kfree(p);
        return true;
    }
    return false;
}
const char* shellGet(const char* name) { Pair* p = findPair(g_vars, name); return p ? p->value : ""; }
void shellSet(const char* name, const char* value) { setPair(&g_vars, name, value); }
int shellStatus() { return g_status; }
bool shellExitRequested() { bool e = g_exit; g_exit = false; return e; }

static bool nameStart(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_'; }
static bool nameChar(char c) { return nameStart(c) || (c >= '0' && c <= '9'); }

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------
static const Command* const TABLES[] = {CORE_COMMANDS, NET_COMMANDS, USER_COMMANDS, SYSTEM_COMMANDS, SOUND_COMMANDS, UNIX_COMMANDS};
const Command* findCommand(const char* name) {
    for (const Command* t : TABLES) for (; t->name; t++) if (strcmp(t->name, name) == 0) return t;
    return nullptr;
}
void eachCommand(void (*visit)(const Command&, void*), void* ctx) {
    for (const Command* t : TABLES) for (; t->name; t++) visit(*t, ctx);
}
extern const char G_FILES[] = "Files", G_TEXT[] = "Text", G_NET[] = "Network", G_SYSTEM[] = "System";
int runSubCommand(const SubCommand* list, int argc, char** argv) {
    for (; list->name; list++) if (strcmp(list->name, argv[1]) == 0) {
        if (list->root && needRoot(argv[0])) return 1;
        return list->run(argc - 1, argv + 1);
    }
    return usageError(argv[0]);
}
// Names people know from other systems, and from earlier versions.
static const char* knownAs(const char* name) {
    static const char* const OTHER[][2] = {
        {"ifconfig", "net"}, {"ip", "net"}, {"route", "net routes"}, {"arp", "net neighbors"}, {"arping", "net neighbors"}, {"netinfo", "net"}, {"ss", "net connections"}, {"netstat", "net connections"},
        {"dhcp", "sudo net up"}, {"dhclient", "sudo net up"}, {"dig", "dns -v"}, {"host", "dns"}, {"nslookup", "dns"}, {"resolvectl", "dns status"},
        {"wget", "curl -O"}, {"udp", "nc -u"}, {"tcp", "nc"}, {"socks5", "curl -x"}, {"ntpdate", "sudo date sync"}, {"timedatectl", "date source"},
        {"update-ca-certificates", "sudo sys certificates update"}, {"trust", "sys certificates"}, {"iwconfig", "wifi"}, {"iw", "wifi"}, {"nmcli", "wifi"},
        {"wifiscan", "wifi scan"}, {"wifilist", "wifi"}, {"wificonnect", "sudo wifi connect NAME"}, {"wifidisconnect", "sudo wifi disconnect"},
        {"mrhakos", "sys"}, {"fastfetch", "sys"}, {"meminfo", "sys security"}, 
        {"lspci", "sys devices"}, {"lsusb", "sys devices"}, {"kbd", "sys devices"}, {"dmesg", "sys log"}, {"spoof", "sys identity"}, {"hostname", "sys name"},
        {"su", "user switch"}, {"passwd", "user password"}, {"useradd", "sudo user add NAME"}, {"userdel", "sudo user remove NAME"},
        {"md5sum", "hash -a md5"}, {"sha1sum", "hash -a sha1"}, {"sha256sum", "hash"}, {"sha384sum", "hash -a sha384"}, {"more", "less"}, {"man", "help NAME"}, {"vi", "nano"}, {"vim", "nano"}, {"poweroff", "shutdown"}, {"halt", "shutdown"}, {"htop", "top"}, {"btop", "top"}, {"taskmgr", "top"}, {"cls", "clear"}, {"dir", "ls"}};
    for (auto& o : OTHER) if (strcmp(o[0], name) == 0) return o[1];
    return nullptr;
}
int usageError(const char* command) {
    const Command* c = findCommand(command);
    err("usage: %s\n", c ? c->usage : command);
    return 2;
}
bool readInput(const char* command, int argc, char** argv, int first, Buffer& data) {
    data.limit = bigLimit();
    if (first >= argc) {
        if (g_stdin) { size_t from = g_stdinAt; g_stdinAt = g_stdin->len; return from >= g_stdin->len || data.append(g_stdin->data + from, g_stdin->len - from); }
        // Typing at the terminal, until Ctrl+D.
        for (;;) {
            char k = termReadKey();
            if (k == static_cast<char>(KEY_CTRL + 4) || interruptRequested()) break;
            if (k == '\b') {
                if (data.len && data.data[data.len - 1] != '\n') { data.data[--data.len] = '\0'; termWrite("\b \b", 3); }
                continue;
            }
            if ((k >= ' ' && k < 127) || k == '\n' || k == '\t') { data.append(&k, 1); termWrite(&k, 1); }
        }
        return true;
    }
    bool ok = true;
    for (int i = first; i < argc; i++) {
        const char* e = nullptr;
        if (strcmp(argv[i], "-") == 0) { if (g_stdin) data.append(g_stdin->data, g_stdin->len); }
        else e = g_fs.read(argv[i], data);
        if (e) { err("%s: %s: %s\n", command, argv[i], e); ok = false; }
    }
    return ok;
}

#include "shell_tokens.inc"
#include "shell_expand.inc"
#include "shell_run.inc"
#include "shell_jobs.inc"
// ---------------------------------------------------------------------------
// Users
// ---------------------------------------------------------------------------
struct Session { Cred cred; Pair* vars; Node* cwd; Session* next; };

static void setUser(const User& u) {
    g_cred = {u.uid, u.gid, u.sudoer};
    if (!g_top) g_shellCred = g_cred;
    const char* pairs[][2] = {{"HOME", u.home}, {"USER", u.name}, {"LOGNAME", u.name}};
    for (auto& p : pairs) { shellSet(p[0], p[1]); findPair(g_vars, p[0])->exported = true; }
    if (g_fs.chdir(u.home)) g_fs.chdir("/");
    char now[FileSystem::PATH_MAX_LEN];
    g_fs.pathOf(g_fs.cwd(), now);
    shellSet("PWD", now);
}
// One command as root, or with `sudo su` a new session.
int shellSudo(int argc, char** argv) {
    Cred me = g_cred;
    Session* before = g_sessions;
    g_cred = {0, 0, true};
    int s = runCommand(argc, argv, false);
    if (g_sessions != before && g_sessions) g_sessions->cred = me; else g_cred = me;
    return s;
}
int shellAs(const User& u, const char* command) {
    if (command || g_depth || g_stdin || g_job) {
        Subshell inner;
        inner.enter();
        setUser(u);
        int s = command ? shellRun(command) : g_stdin ? shellRun(g_stdin->text()) : 1;
        inner.leave();
        return s;
    }
    Session* n = static_cast<Session*>(kmalloc(sizeof(Session)));
    if (!n) return 1;
    *n = {g_cred, clonePairs(g_vars), g_fs.cwd(), g_sessions};
    n->cwd->users++;
    g_sessions = n;
    setUser(u);
    return 0;
}
// `exit` from su or sudo -i. False if this was the login itself.
bool shellPop() {
    Session* n = g_sessions;
    if (!n) return false;
    freePairs(g_vars);
    g_vars = n->vars;
    g_cred = g_shellCred = n->cred;
    g_fs.setCwd(n->cwd);
    n->cwd->users--;
    g_sessions = n->next;
    kfree(n);
    return true;
}

// ---------------------------------------------------------------------------
// The shell task
// ---------------------------------------------------------------------------
int shellCommandLine(const char* line) {
    g_commandLine = line;
    allowSuspend(true);
    int s = shellRun(line);
    allowSuspend(false);
    g_commandLine = nullptr;
    return s;
}
bool shellIsJob() { return g_job != nullptr; } // Ctrl+Z made this task a job
static void shellLoop() {
    termShell();
    if (g_job) finishJob(g_job); // Ctrl+Z made it one
}
static void loginShell(void*) {
    shellInit();
    if (console() == &g_consoles[0]) termGreeting();
    shellLoop();
}
void shellStart(Console* c) {
    Task* t = taskStart(loginShell, nullptr, "sh", SHELL_STACK);
    if (!t) { if (c == console()) loginShell(nullptr); return; }
    t->user = true;
    t->console = c;
    c->foreground = t;
}
// The terminal closes: end everything this shell started, and forget its state.
void shellEnd() {
    Task* me = taskCurrent();
    while (g_sessions) shellPop();
    for (Job* j = g_jobs; j;) {
        Job* n = j->next;
        if (j->owner == me) {
            j->owner = nullptr;
            if (j->state == JOB_DONE) dropJob(j);
            else { j->task->killed = true; j->state = JOB_RUNNING; j->task->state = TASK_READY; }
        }
        j = n;
    }
    freePairs(g_vars); freePairs(g_aliases); freePairs(g_functions);
    g_fs.setCwd(nullptr);
}
void shellTitle(char* t, uint32_t cap) {
    char path[FileSystem::PATH_MAX_LEN];
    g_fs.pathOf(g_fs.cwd(), path);
    const char* home = shellGet("HOME");
    size_t h = strlen(home);
    bool tilde = h > 1 && startsWith(path, home) && (path[h] == '/' || !path[h]);
    formatText(t, cap, "%s: %s%s", userName(g_cred.uid), tilde ? "~" : "", tilde ? path + h : path);
}

#include "shell_builtins.inc"
// ---------------------------------------------------------------------------
// Prompt and completion
// ---------------------------------------------------------------------------
void shellPrompt(Buffer& b) {
    char path[FileSystem::PATH_MAX_LEN], host[64] = "mrhakos";
    g_fs.pathOf(g_fs.cwd(), path);
    const char* home = shellGet("HOME");
    size_t h = strlen(home);
    const char* shown = path;
    bool tilde = h > 1 && startsWith(path, home) && (path[h] == '/' || !path[h]);
    if (tilde) shown = path + h;
    copyText(host, sizeof(host), shellGet("HOSTNAME"));
    appendFormat(b, "\033[1;32m%s@%s\033[0m:\033[1;34m%s%s\033[0m%s ", userName(g_cred.uid), host, tilde ? "~" : "", shown, g_cred.uid ? "$" : "#");
}

struct Completion { const char* word; uint32_t len; Args* found; };
static void offer(Completion& c, const char* name) {
    for (uint32_t i = 0; i < c.len; i++) if (name[i] != c.word[i]) return;
    for (int i = 0; i < c.found->n; i++) if (strcmp(c.found->v[i], name) == 0) return;
    c.found->add(name);
}

// The tool with sub-commands that is the word before `end`, if it is the only one.
static const Command* toolBefore(const char* line, uint32_t end) {
    uint32_t from = end;
    char name[24];
    while (from && line[from - 1] != ' ') from--;
    if (end - from >= sizeof(name)) return nullptr;
    copyText(name, end - from + 1, line + from);
    static const char* const TOOLS[] = {"net", "wifi", "dns", "tor", "date", "sys", "user"};
    for (const char* t : TOOLS) if (strcmp(t, name) == 0) return findCommand(name);
    return nullptr;
}
void shellComplete(const char* line, uint32_t cursor, Buffer& insert, Buffer& options) {
    uint32_t start = cursor;
    while (start && line[start - 1] != ' ' && line[start - 1] != '|' && line[start - 1] != ';' && line[start - 1] != '>' && line[start - 1] != '<' && line[start - 1] != '=') start--;
    uint32_t before = start;
    while (before && line[before - 1] == ' ') before--;
    bool command = before == 0 || line[before - 1] == '|' || line[before - 1] == ';' || line[before - 1] == '&';
    char word[FileSystem::PATH_MAX_LEN];
    if (cursor - start >= sizeof(word)) return;
    copyText(word, cursor - start + 1, line + start);
    const char* base = word;
    for (const char* p = word; *p; p++) if (*p == '/') base = p + 1;
    Args found;
    Completion c = {base, static_cast<uint32_t>(strlen(base)), &found};
    Node* dir = nullptr;
    if (command && base == word) {
        eachCommand([](const Command& k, void* ctx) { offer(*static_cast<Completion*>(ctx), k.name); }, &c);
        for (Pair* p = g_aliases; p; p = p->next) offer(c, p->name);
        for (Pair* p = g_functions; p; p = p->next) offer(c, p->name);
        for (const char* o : BUILTINS) offer(c, o);
    } else if (const Command* tool = base == word ? toolBefore(line, before) : nullptr) {
        // `tool [one|two ARG|three ...]`: the words that start each choice
        int depth = 0;
        bool first = false;
        for (const char* p = tool->usage; *p; p++) {
            if (*p == '[') { if (++depth == 1) { first = true; continue; } }
            else if (*p == ']') depth--;
            else if (*p == '|' && depth == 1) { first = true; continue; }
            if (first && depth == 1 && *p >= 'a' && *p <= 'z') {
                char choice[24];
                uint32_t n = 0;
                while (*p >= 'a' && *p <= 'z' && n + 1 < sizeof(choice)) choice[n++] = *p++;
                choice[n] = '\0';
                p--;
                offer(c, choice);
            }
            first = false;
        }
    } else {
        Buffer path;
        if (base == word) path.append(".");
        else {
            const char* p = word;
            if (word[0] == '~' && word[1] == '/') { path.append(shellGet("HOME")); p++; }
            path.append(p, static_cast<size_t>(base - p));
        }
        dir = g_fs.find(path.text());
        path.release();
        for (Node* n = dir && dir->dir && FileSystem::may(dir, FileSystem::R) ? dir->child : nullptr; n; n = n->next) if (n->name[0] != '.' || base[0] == '.') offer(c, n->name);
    }
    if (found.n) {
        uint32_t common = static_cast<uint32_t>(strlen(found.v[0]));
        for (int i = 1; i < found.n; i++) { uint32_t k = 0; while (k < common && found.v[i][k] == found.v[0][k]) k++; common = k; }
        insert.append(found.v[0] + c.len, common - c.len);
        if (found.n == 1) {
            Node* n = nullptr;
            for (Node* k = dir ? dir->child : nullptr; k; k = k->next) if (strcmp(k->name, found.v[0]) == 0) n = k;
            insert.append(n && n->dir ? "/" : " ");
        } else if (common == c.len) for (int i = 0; i < found.n; i++) appendFormat(options, "%s\n", found.v[i]);
    }
    found.release();
}

// A login: the default user, as on a live system.
void shellInit() {
    static const char* const EXPORTS[][2] = {{"SHELL", "/bin/sh"}, {"PATH", "/usr/bin:/bin"}, {"TERM", "linux"}, {"LANG", "C.UTF-8"}, {"HOSTNAME", "mrhakos"}, {"EDITOR", "nano"}};
    while (g_sessions) shellPop();
    freePairs(g_vars); freePairs(g_aliases); freePairs(g_functions);
    for (auto& e : EXPORTS) { shellSet(e[0], e[1]); findPair(g_vars, e[0])->exported = true; }
    setPair(&g_aliases, "ll", "ls -l");
    setPair(&g_aliases, "la", "ls -A");
    User u;
    if (userFind(DEFAULT_USER, &u) || userFind("root", &u)) setUser(u);
}
