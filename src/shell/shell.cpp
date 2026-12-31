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

// ---------------------------------------------------------------------------
// Tokens
// ---------------------------------------------------------------------------
enum TokenType : uint8_t {
    T_WORD, T_SEMI, T_AND, T_OR, T_PIPE, T_AMP, T_DSEMI, T_OPEN, T_CLOSE,
    T_OUT, T_APPEND, T_IN, T_HERESTRING, T_ERR, T_ERRAPPEND, T_BOTH,    // redirections that need a word
    T_ERR2OUT, T_OUT2ERR, T_HERE,                                       // redirections that do not
    T_END
};
// end is where the token stops in the source. For T_HERE start and len are the
// text of the here-document instead.
struct Token { TokenType type; bool quoted; uint32_t start, len, end; };
struct Script {
    const char* text;
    Token* tokens;
    uint32_t count;
    const char* error;
    bool more;              // it only lacks its end: another line may complete it
    bool jobs;              // contains an &
};

// Length of a $(...) or `...` starting at s, or 0 if it never ends.
static uint32_t substitutionLength(const char* s) {
    if (*s == '`') { uint32_t i = 1; while (s[i] && s[i] != '`') i++; return s[i] ? i + 1 : 0; }
    int depth = 0;
    char quote = 0;
    for (uint32_t i = 0; s[i]; i++) {
        char c = s[i];
        if (quote) { if (c == '\\' && quote == '"' && s[i + 1]) i++; else if (c == quote) quote = 0; continue; }
        if (c == '\\' && s[i + 1]) i++;
        else if (c == '\'' || c == '"') quote = c;
        else if (c == '(') depth++;
        else if (c == ')' && --depth == 0) return i + 1;
    }
    return 0;
}

// Length of ${...} starting at s, or 0.
static uint32_t braceLength(const char* s) {
    char quote = 0;
    int depth = 0;
    for (uint32_t i = 1; s[i]; i++) {
        char c = s[i];
        if (c == '\\' && quote != '\'' && s[i + 1]) { i++; continue; }
        if (quote) { if (c == quote) quote = 0; continue; }
        if (c == '\'' || c == '"') quote = c;
        else if (c == '{') depth++;
        else if (c == '}' && --depth == 0) return i + 1;
    }
    return 0;
}
// Length of the expansion at s ('$' or '`'); 1 if it has no brackets, 0 if unfinished.
static uint32_t expansionLength(const char* s) {
    if (*s == '`') return substitutionLength(s);
    if (s[1] == '(') { uint32_t n = substitutionLength(s + 1); return n ? n + 1 : 0; }
    return s[1] == '{' ? braceLength(s) : 1;
}

// Read the words of a line that starts here-documents: called at a newline.
struct Pending { uint32_t token; char end[64]; bool strip; };
static bool hereTexts(const char* s, uint32_t* at, Script* out, Pending* list, int n) {
    for (int k = 0; k < n; k++) {
        Token& t = out->tokens[list[k].token];
        t.start = *at;
        for (;;) {
            if (!s[*at]) { out->error = "here-document without its end line"; out->more = true; return false; }
            uint32_t from = *at, e = from;
            while (s[e] && s[e] != '\n') e++;
            *at = s[e] ? e + 1 : e;
            uint32_t b = from;
            while (list[k].strip && s[b] == '\t') b++;
            if (e - b == strlen(list[k].end) && startsWith(s + b, list[k].end)) { t.len = from - t.start; break; }
        }
    }
    return true;
}

static bool tokenize(const char* s, Script* out) {
    uint32_t cap = 32;
    Pending pending[4];
    int waiting = 0;
    out->text = s;
    out->count = 0;
    out->error = nullptr;
    out->more = out->jobs = false;
    out->tokens = static_cast<Token*>(kmalloc(cap * sizeof(Token)));
    if (!out->tokens) { out->error = "out of memory"; return false; }
    auto bad = [&](const char* why, bool more) { out->error = why; out->more = more; return false; };
    uint32_t i = 0;
    for (;;) {
        if (out->count) out->tokens[out->count - 1].end = i;
        if (out->count + 2 >= cap) {
            Token* t = static_cast<Token*>(krealloc(out->tokens, cap * 2 * sizeof(Token)));
            if (!t) return bad("out of memory", false);
            out->tokens = t;
            cap *= 2;
        }
        while (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || (s[i] == '\\' && s[i + 1] == '\n')) i += s[i] == '\\' ? 2 : 1;
        if (s[i] == '#') while (s[i] && s[i] != '\n') i++;
        Token& t = out->tokens[out->count++];
        t.start = i;
        t.len = 1;
        t.quoted = false;
        char c = s[i], n = c ? s[i + 1] : '\0';
        auto simple = [&](TokenType type, uint32_t len) { t.type = type; i += len; };
        if (!c) {
            t.type = T_END; t.len = 0; t.end = i;
            return waiting ? bad("here-document without its end line", true) : true;
        }
        if (c == '\n') { simple(T_SEMI, 1); if (waiting && !hereTexts(s, &i, out, pending, waiting)) return false; waiting = 0; continue; }
        if (c == ';') { if (n == ';') simple(T_DSEMI, 2); else simple(T_SEMI, 1); continue; }
        if (c == '&' && n == '&') { simple(T_AND, 2); continue; }
        if (c == '|' && n == '|') { simple(T_OR, 2); continue; }
        if (c == '|') { simple(T_PIPE, 1); continue; }
        if (c == '&' && n == '>') { simple(T_BOTH, 2); continue; }
        if (c == '&') { out->jobs = true; simple(T_AMP, 1); continue; }
        if (c == '(') { simple(T_OPEN, 1); continue; }
        if (c == ')') { simple(T_CLOSE, 1); continue; }
        if (c == '<' && n == '<' && s[i + 2] == '<') { simple(T_HERESTRING, 3); continue; }
        if (c == '<' && n == '<') {
            if (waiting == 4) return bad("too many here-documents", false);
            Pending& p = pending[waiting++];
            i += 2;
            p.strip = s[i] == '-';
            if (p.strip) i++;
            while (s[i] == ' ') i++;
            uint32_t k = 0;
            for (char quote = 0; s[i] && (quote || !(s[i] == ' ' || s[i] == '\n' || s[i] == ';' || s[i] == '|' || s[i] == '&' || s[i] == '>' || s[i] == '<' || s[i] == ')')); i++) {
                if (quote ? s[i] == quote : s[i] == '\'' || s[i] == '"') { quote = quote ? 0 : s[i]; t.quoted = true; continue; }
                if (s[i] == '\\' && !quote) { t.quoted = true; continue; }
                if (k + 1 < sizeof(p.end)) p.end[k++] = s[i];
            }
            p.end[k] = '\0';
            if (!k) return bad("missing word after <<", false);
            p.token = out->count - 1;
            t.type = T_HERE;
            t.len = 0;
            continue;
        }
        if (c == '<') { simple(T_IN, 1); continue; }
        if (c == '>') { if (n == '&' && s[i + 2] == '2') simple(T_OUT2ERR, 3); else if (n == '>') simple(T_APPEND, 2); else simple(T_OUT, 1); continue; }
        if ((c == '1' || c == '2') && n == '>') {
            if (s[i + 2] == '&' && s[i + 3] == (c == '2' ? '1' : '2')) { simple(c == '2' ? T_ERR2OUT : T_OUT2ERR, 4); continue; }
            bool twice = s[i + 2] == '>';
            simple(c == '2' ? (twice ? T_ERRAPPEND : T_ERR) : (twice ? T_APPEND : T_OUT), twice ? 3 : 2);
            continue;
        }
        t.type = T_WORD;
        while (s[i] && s[i] != ' ' && s[i] != '\t' && s[i] != '\n' && s[i] != ';' && s[i] != '|' && s[i] != '&' && s[i] != '<' && s[i] != '>' && s[i] != '(' && s[i] != ')' && s[i] != '\r') {
            if (s[i] == '\\') { i += s[i + 1] ? 2 : 1; continue; }
            if (s[i] == '\'') {
                for (i++; s[i] && s[i] != '\''; i++) {}
                if (!s[i]) return bad("missing closing '", true);
                i++;
                continue;
            }
            if (s[i] == '"') {
                for (i++; s[i] && s[i] != '"';) {
                    if (s[i] == '\\' && s[i + 1]) { i += 2; continue; }
                    uint32_t len = s[i] == '$' || s[i] == '`' ? expansionLength(s + i) : 1;
                    if (!len) return bad("missing closing bracket", true);
                    i += len;
                }
                if (!s[i]) return bad("missing closing \"", true);
                i++;
                continue;
            }
            uint32_t len = s[i] == '$' || s[i] == '`' ? expansionLength(s + i) : 1;
            if (!len) return bad("missing closing bracket", true);
            i += len;
        }
        t.len = i - t.start;
    }
}

// ---------------------------------------------------------------------------
// Expansion
// ---------------------------------------------------------------------------
struct Args {
    char** v = nullptr;
    int n = 0, cap = 0;
    bool add(const char* s) {
        if (n + 1 >= cap) {
            int c = cap ? cap * 2 : 16;
            char** p = static_cast<char**>(krealloc(v, static_cast<size_t>(c) * sizeof(char*)));
            if (!p) return false;
            v = p; cap = c;
        }
        v[n] = duplicate(s);
        if (!v[n]) return false;
        v[++n] = nullptr;
        return true;
    }
    void release() { for (int i = 0; i < n; i++) kfree(v[i]); kfree(v); v = nullptr; n = cap = 0; }
};

// During expansion, QUOTED marks the next character as literal and SPLIT is a
// field boundary, so quoting survives until globbing is done.
static const char QUOTED = 1, SPLIT = 2;

static void addText(Buffer& b, const char* s, bool quoted) {
    for (; *s; s++) {
        if (!quoted && (*s == ' ' || *s == '\n' || *s == '\t')) { b.append(&SPLIT, 1); continue; }
        // Expanded text can contain globs, like in any POSIX shell; quotes stop that.
        if (quoted) b.append(&QUOTED, 1);
        b.append(s, 1);
    }
}

// A copy of the shell's state for ( ), $( ) and scripts: what they change is
// gone when they end.
struct Subshell {
    Pair *vars, *aliases, *functions, *locals;
    Node* cwd;
    Cred cred;
    int argc;
    char** argv;
    void* ownArgs;
    void enter(bool script = false);
    void leave();
};
struct Session;
static Subshell* g_top = nullptr;       // the outermost one: holds the state of the shell itself
static void* g_ownArgs = nullptr;       // what `set --` allocated for this call
static Cred g_shellCred;                // who the shell itself runs as, without sudo
static Pair* g_locals = nullptr;        // variables hidden by `local` in this call

enum { FLOW_NONE, FLOW_BREAK, FLOW_CONTINUE, FLOW_RETURN, FLOW_EXIT };
static int g_flow = FLOW_NONE;
static bool stopping() { return g_flow != FLOW_NONE || interruptRequested(); }

void Subshell::enter(bool script) {
    if (!g_top) g_top = this;
    vars = g_vars; aliases = g_aliases; functions = g_functions; locals = g_locals;
    cwd = g_fs.cwd(); cred = g_cred; argc = g_argc; argv = g_argv; ownArgs = g_ownArgs;
    g_ownArgs = nullptr;
    cwd->users++; // it must still be there afterwards
    g_vars = clonePairs(vars, script);
    g_aliases = script ? nullptr : clonePairs(aliases);
    g_functions = script ? nullptr : clonePairs(functions);
    g_locals = nullptr;
    g_depth++;
}
void Subshell::leave() {
    if (g_top == this) g_top = nullptr;
    g_depth--;
    freePairs(g_vars); freePairs(g_aliases); freePairs(g_functions); freePairs(g_locals);
    g_vars = vars; g_aliases = aliases; g_functions = functions; g_locals = locals;
    g_fs.setCwd(cwd);
    cwd->users--;
    kfree(g_ownArgs);
    g_cred = cred; g_argc = argc; g_argv = argv; g_ownArgs = ownArgs;
    g_flow = FLOW_NONE;
}
static void waitWriters(const Buffer* b);
static bool globMatch(const char* p, const char* t);
static void expandRaw(const char* s, uint32_t len, Buffer& b, bool* quotes, bool split);
static void unquote(char* s);
static int g_lastJob = 0;               // $!

static void capture(const char* text, uint32_t len, Buffer& result) {
    if (tooDeep()) return;
    Buffer code;
    Subshell inner;
    inner.enter();
    code.append(text, len);
    Stream saved = g_stdout;
    g_stdout.buffer = &result;
    g_stdout.discard = false;
    shellRun(code.text());
    inner.leave();
    waitWriters(&result);
    g_stdout = saved;
    code.release();
    while (result.len && result.data[result.len - 1] == '\n') result.data[--result.len] = '\0';
}

// ---- $(( )) ----
struct Arithmetic {
    const char* p;
    const char* bad;
    void space() { while (*p == ' ' || *p == '\t' || *p == '\n') p++; }
    bool take(const char* op) {
        space();
        size_t n = strlen(op);
        if (!startsWith(p, op)) return false;
        // Not the beginning of a longer operator.
        if (n == 1 && (p[1] == *op || (p[1] == '=' && (*op == '<' || *op == '>' || *op == '!'))) && (*op == '&' || *op == '|' || *op == '<' || *op == '>' || *op == '!')) return false;
        p += n;
        return true;
    }
    int64_t value() {
        space();
        if (*p == '(') { p++; int64_t v = all(); if (!take(")")) bad = "missing )"; return v; }
        if (*p == '-') { p++; return -value(); }
        if (*p == '+') { p++; return value(); }
        if (*p == '~') { p++; return ~value(); }
        if (take("!")) return !value();
        if (*p >= '0' && *p <= '9') {
            int64_t v = 0;
            if (p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) for (p += 2;; p++) { char c = lowerChar(*p); int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; if (d < 0) break; v = v * 16 + d; }
            else for (; *p >= '0' && *p <= '9'; p++) v = v * 10 + (*p - '0');
            return v;
        }
        if (nameStart(*p)) {
            char name[64];
            uint32_t n = 0;
            for (; nameChar(*p); p++) if (n + 1 < sizeof(name)) name[n++] = *p;
            name[n] = '\0';
            space();
            if (*p == '=' && p[1] != '=') { p++; int64_t v = ternary(); store(name, v); return v; }
            bool twice = (*p == '+' || *p == '-') && p[1] == *p;
            static const char OPS[] = "+-*/%";
            for (const char* o = OPS; *o; o++) if (*p == *o && p[1] == '=') {
                p += 2;
                int64_t v = binary(number(name), *o, ternary());
                store(name, v);
                return v;
            }
            int64_t v = number(name);
            if (twice) { store(name, v + (*p == '+' ? 1 : -1)); p += 2; }
            return v;
        }
        if (!bad) bad = *p ? "syntax error" : "operand expected";
        return 0;
    }
    static int64_t number(const char* name) { Arithmetic a = {shellGet(name), nullptr}; a.space(); if (!*a.p || nameStart(*a.p)) return 0; int64_t v = a.value(); return v; }
    static void store(const char* name, int64_t v) { char t[24]; formatText(t, sizeof(t), "%lld", static_cast<long long>(v)); shellSet(name, t); }
    int64_t binary(int64_t a, char op, int64_t b) {
        if ((op == '/' || op == '%') && !b) { bad = "division by 0"; return 0; }
        if ((op == '/' || op == '%') && b == -1) return op == '/' ? static_cast<int64_t>(0 - static_cast<uint64_t>(a)) : 0;
        return op == '+' ? a + b : op == '-' ? a - b : op == '*' ? a * b : op == '/' ? a / b : a % b;
    }
    int64_t product() {
        int64_t v = value();
        for (;;) { space(); char op = *p; if ((op != '*' && op != '/' && op != '%') || p[1] == '=') return v; p++; v = binary(v, op, value()); }
    }
    int64_t sum() {
        int64_t v = product();
        for (;;) { space(); char op = *p; if ((op != '+' && op != '-') || p[1] == '=') return v; p++; v = binary(v, op, product()); }
    }
    int64_t shift() { int64_t v = sum(); for (;;) { if (take("<<")) v = static_cast<int64_t>(static_cast<uint64_t>(v) << (sum() & 63)); else if (take(">>")) v >>= sum() & 63; else return v; } }
    int64_t order() { int64_t v = shift(); for (;;) { if (take("<=")) v = v <= shift(); else if (take(">=")) v = v >= shift(); else if (take("<")) v = v < shift(); else if (take(">")) v = v > shift(); else return v; } }
    int64_t equal() { int64_t v = order(); for (;;) { if (take("==")) v = v == order(); else if (take("!=")) v = v != order(); else return v; } }
    int64_t bitAnd() { int64_t v = equal(); while (take("&")) v &= equal(); return v; }
    int64_t bitXor() { int64_t v = bitAnd(); while (take("^")) v ^= bitAnd(); return v; }
    int64_t bitOr() { int64_t v = bitXor(); while (take("|")) v |= bitXor(); return v; }
    int64_t both() { int64_t v = bitOr(); while (take("&&")) { int64_t w = bitOr(); v = v && w; } return v; }
    int64_t either() { int64_t v = both(); while (take("||")) { int64_t w = both(); v = v || w; } return v; }
    int64_t all() { int64_t v = ternary(); while (take(",")) v = ternary(); return v; }
    int64_t ternary() {
        int64_t v = either();
        if (!take("?")) return v;
        int64_t a = ternary();
        if (!take(":")) { bad = "missing :"; return 0; }
        int64_t b = ternary();
        return v ? a : b;
    }
};

// The value of a variable or special parameter; null if it is not set.
static const char* parameter(const char* name, char num[16]) {
    if (!name[1]) {
        int n = name[0] == '?' ? g_status : name[0] == '$' ? taskCurrent()->id : name[0] == '#' ? (g_argc > 0 ? g_argc - 1 : 0) : name[0] == '!' ? g_lastJob : -1;
        if (n >= 0) { formatText(num, 16, "%d", n); return num; }
    }
    uint32_t k;
    if (name[0] >= '0' && name[0] <= '9') return parseNumber(name, &k, 100000) && static_cast<int>(k) < g_argc ? g_argv[k] : k == 0 ? "sh" : nullptr;
    Pair* p = findPair(g_vars, name);
    return p ? p->value : nullptr;
}
static void allParameters(Buffer& b, bool quoted, char kind) {
    for (int i = 1; i < g_argc; i++) { if (i > 1) { if (quoted && kind == '*') addText(b, " ", true); else b.append(&SPLIT, 1); } addText(b, g_argv[i], quoted); }
}

// ${NAME...}: s is just after the brace, len up to the closing one.
static void expandBrace(const char* s, uint32_t len, Buffer& b, bool quoted) {
    char name[64], num[16];
    uint32_t i = 0, n = 0;
    bool length = len > 1 && s[0] == '#';
    if (length) i++;
    if (i < len && !nameChar(s[i])) name[n++] = s[i++];
    else while (i < len && nameChar(s[i]) && n < sizeof(name) - 1) name[n++] = s[i++];
    name[n] = '\0';
    if ((name[0] == '@' || name[0] == '*') && i == len) { if (length) { formatText(num, sizeof(num), "%d", g_argc ? g_argc - 1 : 0); addText(b, num, quoted); } else allParameters(b, quoted, name[0]); return; }
    const char* value = parameter(name, num);
    if (length && i == len) { char t[16]; formatText(t, sizeof(t), "%u", static_cast<uint32_t>(strlen(value ? value : ""))); addText(b, t, quoted); return; }
    if (i == len) { addText(b, value ? value : "", quoted); return; }
    bool colon = s[i] == ':';
    if (colon) i++;
    char op = i < len ? s[i++] : '\0';
    bool have = value && (!colon || *value), q = false;
    Buffer word;
    if (op == '-' || op == '=' || op == '+' || op == '?') {
        if (op == '+' ? have : !have) expandRaw(s + i, len - i, word, &q, !quoted);
        if (op == '-' || op == '+') { if (word.len) b.append(word.data, word.len); if (op == '-' && have) addText(b, value, quoted); }
        else if (have) addText(b, value, quoted);
        else {
            if (word.data) unquote(word.data);
            if (op == '=') { shellSet(name, word.text()); addText(b, word.text(), quoted); }
            else { err("sh: %s: %s\n", name, word.len ? word.text() : "parameter not set"); g_status = 1; g_flow = FLOW_EXIT; }
        }
    } else if (!colon && (op == '#' || op == '%')) {
        bool longest = i < len && s[i] == op;
        if (longest) i++;
        expandRaw(s + i, len - i, word, &q, false);
        char* v = duplicate(value ? value : "");
        uint32_t size = v ? static_cast<uint32_t>(strlen(v)) : 0, cutAt = op == '#' ? 0 : size;
        for (uint32_t k = 0; v && k <= size; k++) { // try the shortest (or longest) piece first
            uint32_t piece = longest ? size - k : k, at = op == '#' ? piece : size - piece;
            char kept = v[at];
            bool hit;
            if (op == '#') { v[at] = '\0'; hit = globMatch(word.text(), v); v[at] = kept; } else hit = globMatch(word.text(), v + at);
            if (hit) { cutAt = at; break; }
        }
        if (v) { if (op == '%') v[cutAt] = '\0'; addText(b, op == '#' ? v + cutAt : v, quoted); }
        kfree(v);
    } else { err("sh: ${%s...}: bad substitution\n", name); g_status = 1; }
    word.release();
}

// Handle a '$' or '`' at s. Returns the characters consumed (0 = literal '$').
static uint32_t expandDollar(const char* s, uint32_t left, Buffer& b, bool quoted) {
    uint32_t len = expansionLength(s);
    if (len > left) return 0;
    if (*s == '$' && len > 5 && s[1] == '(' && s[2] == '(' && s[len - 2] == ')') {
        Buffer e;
        bool q = false;
        char num[24];
        expandRaw(s + 3, len - 5, e, &q, false);
        if (e.data) unquote(e.data);
        Arithmetic a = {e.text(), nullptr};
        int64_t v = a.all();
        a.space();
        if (!a.bad && *a.p) a.bad = "syntax error";
        if (a.bad) { err("sh: %s: %s\n", e.text(), a.bad); g_status = 1; v = 0; }
        formatText(num, sizeof(num), "%lld", static_cast<long long>(v));
        addText(b, num, quoted);
        e.release();
        return len;
    }
    if (*s == '`' || (left > 1 && s[1] == '(')) {
        uint32_t skip = *s == '`' ? 1 : 2;
        Buffer r;
        r.limit = 32u << 20;
        capture(s + skip, len - skip - 1, r);
        addText(b, r.text(), quoted);
        r.release();
        return len;
    }
    if (left < 2) return 0;
    char c = s[1], name[64], num[16];
    if (c == '{') { expandBrace(s + 2, len - 3, b, quoted); return len; }
    if (c == '@' || c == '*') { allParameters(b, quoted, c); return 2; }
    uint32_t i = 1, n = 0;
    if (c == '?' || c == '$' || c == '#' || c == '!' || (c >= '0' && c <= '9')) name[n++] = s[i++];
    else while (i < left && nameChar(s[i]) && n < sizeof(name) - 1) name[n++] = s[i++];
    name[n] = '\0';
    if (!n) return 0;
    const char* value = parameter(name, num);
    if (value) addText(b, value, quoted);
    return i;
}

static bool globMatch(const char* p, const char* t) { // p may contain QUOTED marks
    for (; *p; p++, t++) {
        if (*p == QUOTED) { p++; if (*p != *t) return false; continue; }
        if (*p == '*') {
            while (*p == '*') p++;
            if (!*p) return true;
            for (; *t; t++) if (globMatch(p, t)) return true;
            return globMatch(p, t);
        }
        if (!*t) return false;
        if (*p == '?') continue;
        if (*p == '[') {
            const char* q = p + 1;
            bool negate = *q == '!' || *q == '^', hit = false;
            if (negate) q++;
            for (bool first = true; *q && (*q != ']' || first); q++, first = false) {
                if (q[1] == '-' && q[2] && q[2] != ']') { if (*t >= *q && *t <= q[2]) hit = true; q += 2; }
                else if (*q == *t) hit = true;
            }
            if (*q != ']') { if (*t != '[') return false; continue; } // no closing bracket: literal
            if (hit == negate) return false;
            p = q;
            continue;
        }
        if (*p != *t) return false;
    }
    return !*t;
}

static bool hasGlob(const char* s) {
    for (; *s; s++) { if (*s == QUOTED) { if (s[1]) s++; } else if (*s == '*' || *s == '?' || *s == '[') return true; }
    return false;
}
static void unquote(char* s) {
    char* o = s;
    for (; *s; s++) if (*s != QUOTED) *o++ = *s;
    *o = '\0';
}

// Match one path component at a time below prefix.
static void glob(const char* prefix, const char* pattern, Args& found) {
    while (*pattern == '/') pattern++;
    Buffer part, next;
    while (*pattern && *pattern != '/') part.append(pattern++, 1);
    Node* dir = g_fs.find(*prefix ? prefix : ".");
    if (dir && dir->dir && part.len && (!hasGlob(part.text()) || FileSystem::may(dir, FileSystem::R))) {
        if (!hasGlob(part.text())) {
            unquote(part.data);
            appendFormat(next, "%s%s", prefix, part.text());
            if (g_fs.find(next.text())) { if (*pattern) { next.append("/"); glob(next.text(), pattern, found); } else found.add(next.text()); }
        } else for (Node* n = dir->child; n; n = n->next) {
            if (n->name[0] == '.' && part.data[0] != '.') continue;
            if (!globMatch(part.text(), n->name)) continue;
            next.clear();
            appendFormat(next, "%s%s", prefix, n->name);
            if (!*pattern) found.add(next.text());
            else if (n->dir) { next.append("/"); glob(next.text(), pattern, found); }
        }
    }
    part.release();
    next.release();
}

// Expand quotes, variables and substitutions; the result has QUOTED and SPLIT marks.
static void expandRaw(const char* s, uint32_t len, Buffer& b, bool* quotes, bool split) {
    uint32_t i = 0;
    if (len && s[0] == '~' && (len == 1 || s[1] == '/')) { addText(b, shellGet("HOME"), true); i = 1; }
    while (i < len) {
        char c = s[i];
        if (c == '\\' && i + 1 < len) { if (s[i + 1] != '\n') { b.append(&QUOTED, 1); b.append(s + i + 1, 1); } i += 2; continue; }
        if (c == '\'') {
            *quotes = true;
            for (i++; i < len && s[i] != '\''; i++) { b.append(&QUOTED, 1); b.append(s + i, 1); }
            i++;
            continue;
        }
        if (c == '"') {
            if (g_argc < 2 && i + 3 < len && startsWith(s + i, "\"$@\"")) { i += 4; continue; } // no arguments, no word
            *quotes = true;
            for (i++; i < len && s[i] != '"';) {
                if (s[i] == '\\' && i + 1 < len && (s[i + 1] == '"' || s[i + 1] == '\\' || s[i + 1] == '$' || s[i + 1] == '`')) i++;
                else if (s[i] == '$' || s[i] == '`') { uint32_t n = expandDollar(s + i, len - i, b, true); if (n) { i += n; continue; } }
                b.append(&QUOTED, 1);
                b.append(s + i++, 1);
            }
            i++;
            continue;
        }
        if (c == '$' || c == '`') { uint32_t n = expandDollar(s + i, len - i, b, !split); if (n) { i += n; continue; } }
        b.append(&c, 1);
        i++;
    }
}
// The text of a here-document: like inside double quotes, but " is ordinary.
static void expandHere(const char* s, uint32_t len, Buffer& out) {
    for (uint32_t i = 0; i < len;) {
        if (s[i] == '\\' && i + 1 < len && (s[i + 1] == '$' || s[i + 1] == '`' || s[i + 1] == '\\' || s[i + 1] == '\n')) { if (s[i + 1] != '\n') out.append(s + i + 1, 1); i += 2; continue; }
        if (s[i] == '$' || s[i] == '`') {
            Buffer v;
            uint32_t n = expandDollar(s + i, len - i, v, true);
            if (v.data) unquote(v.data);
            out.append(v.text());
            v.release();
            if (n) { i += n; continue; }
        }
        out.append(s + i++, 1);
    }
}

// Expand one raw word into zero or more arguments.
static void expandWord(const char* s, uint32_t len, Args& args, bool split = true) {
    Buffer b;
    bool quotes = false;
    expandRaw(s, len, b, &quotes, split);
    // Split into fields, glob each one.
    bool any = false;
    for (char* p = b.data; p && *p;) {
        while (*p == SPLIT) p++;
        if (!*p) break;
        char* e = p;
        while (*e && *e != SPLIT) { if (*e == QUOTED && e[1]) e++; e++; }
        bool last = !*e;
        *e = '\0';
        any = true;
        int before = args.n;
        if (split && hasGlob(p)) glob(*p == '/' ? "/" : "", p, args);
        if (args.n == before) { unquote(p); args.add(p); }
        if (last) break;
        p = e + 1;
    }
    if (!any && (quotes || !split)) args.add("");
    b.release();
}

// ---------------------------------------------------------------------------
// Execution
// ---------------------------------------------------------------------------
static const char* const BUILTINS[] = {"cd", "exit", "export", "alias", "unalias", "unset", "set", "source", "read", "test", "history", "type", "which", "eval", "break", "continue", "local", "shift", "return", "jobs", "fg", "bg", "wait", "kill"};
bool shellKnows(const char* name) {
    static const char* const WORDS[] = {"if", "then", "else", "elif", "fi", "for", "while", "until", "do", "done", "case", "esac", "!", "[", ".", ":", "command", "sh"};
    for (const char* b : BUILTINS) if (strcmp(b, name) == 0) return true;
    for (const char* w : WORDS) if (strcmp(w, name) == 0) return true;
    char at[256];
    return linuxFind(name, at, sizeof(at)) || findCommand(name) || knownAs(name) || findPair(g_aliases, name) || findPair(g_functions, name);
}
static int runBuiltin(int argc, char** argv, bool* handled);

// A program for Linux, or a script that names one in its first line.
static bool isProgram(const Node* n) { return linuxProgram(n) || (n && !n->dir && n->data.len > 2 && n->data.data[0] == '#' && n->data.data[1] == '!'); }
static int runProgram(const char* path, int argc, char** argv, const char* as = nullptr) {
    Node* n = g_fs.find(path);
    if (!linuxProgram(n)) { // is its interpreter there? The system's own shell stands in for sh
        char line[200];
        size_t k = 2, w = 0;
        while (k < n->data.len && n->data.data[k] == ' ') k++;
        while (k < n->data.len && n->data.data[k] != '\n' && w + 1 < sizeof(line)) line[w++] = n->data.data[k++];
        while (w && (line[w - 1] == ' ' || line[w - 1] == '\r')) w--;
        line[w] = '\0';
        char* a = line;
        while (*a && *a != ' ') a++;
        if (*a) *a++ = '\0';
        const char* name = FileSystem::baseName(line);
        bool viaEnv = !strcmp(name, "env");
        if (viaEnv) { while (startsWith(a, "-S ")) a += 3; name = a; while (*a && *a != ' ') a++; if (*a) *a++ = '\0'; }
        bool shell = !strcmp(name, "sh") || !strcmp(name, "ash") || !strcmp(name, "bash") || !strcmp(name, "dash");
        char at[256];
        if (viaEnv || !linuxProgram(g_fs.find(line))) {
            if (!linuxFind(name, at, sizeof(at))) {
                if (shell) return runScript(path, argc, argv);
                const char* pack = pkgHint(name);
                if (pack) err("sh: %s: it needs %s, which is not installed. Get it with: sudo pkg install %s\n", argv[0], name, pack); else err("sh: %s: %s: No such interpreter\n", argv[0], name);
                return 126;
            }
            Args all;
            all.add(name);
            if (*a) all.add(a);
            all.add(path);
            for (int i = 1; i < argc; i++) all.add(argv[i]);
            int status = runProgram(at, all.n, all.v, as ? as : path);
            all.release();
            return status;
        }
    }
    int count = 0;
    for (Pair* p = g_vars; p; p = p->next) if (p->exported) count++;
    char** env = static_cast<char**>(kmalloc(static_cast<size_t>(count + 4) * sizeof(char*)));
    if (!env) return 1;
    int k = 0;
    bool path_ = false;
    for (Pair* p = g_vars; p && k < count; p = p->next) if (p->exported) {
        if (!strcmp(p->name, "TERM")) continue;
        if (!strcmp(p->name, "PATH")) path_ = true;
        size_t n1 = strlen(p->name), n2 = strlen(p->value);
        char* e = static_cast<char*>(kmalloc(n1 + n2 + 2));
        if (!e) break;
        memcpy(e, p->name, n1); e[n1] = '='; memcpy(e + n1 + 1, p->value, n2 + 1);
        env[k++] = e;
    }
    env[k++] = duplicate("TERM=linux");
    if (!path_) env[k++] = duplicate("PATH=/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin");
    env[k] = nullptr;
    const char* why = nullptr;
    int status = linuxRun(path, argc, argv, env, as ? as : path, &why);
    for (int i = 0; i < k; i++) kfree(env[i]);
    kfree(env);
    if (status < 0) { err("sh: %s: %s\n", argv[0], why); return 126; }
    return status;
}

static int callFunction(const char* source, int argc, char** argv);

static int runCommand(int argc, char** argv, bool functions = true) {
    if (Pair* f = functions ? findPair(g_functions, argv[0]) : nullptr) return callFunction(f->value, argc, argv);
    bool handled = false;
    int s = runBuiltin(argc, argv, &handled);
    if (handled) return s;
    const char* name = argv[0];
    if (name[0] == '/' && isProgram(g_fs.find(name))) return runProgram(name, argc, argv);
    if (startsWith(name, "/usr/bin/") || startsWith(name, "/bin/") || startsWith(name, "/usr/sbin/") || startsWith(name, "/sbin/")) name = FileSystem::baseName(name);
    else if (findText(name, "/") && *findText(name, "/")) {
        Node* n = g_fs.find(name);
        if (!n) { err("sh: %s: %s\n", name, g_fs.missing()); return 127; }
        if (n->dir) { err("sh: %s: Is a directory\n", name); return 126; }
        if (!FileSystem::may(n, FileSystem::X | FileSystem::R)) { err("sh: %s: Permission denied\n", name); return 126; }
        return isProgram(n) ? runProgram(name, argc, argv) : runScript(name, argc, argv);
    }
    const Command* c = findCommand(name);
    char at[256];
    if (linuxFind(name, at, sizeof(at))) {
        // Something installed on purpose comes before a command of the system with its name,
        // but not one of the many names of busybox, and never what controls the system.
        Node* n = c ? g_fs.find(at, false) : nullptr;
        bool shared = n && n->link && (findText(n->data.text(), "busybox") || findText(n->data.text(), "coreutils"));
        if (!c || (c->group != G_SYSTEM && !shared)) return runProgram(at, argc, argv);
    }
    if (!c) {
        if (const char* pack = pkgHint(name)) { if (sizeof(void*) == 8) err("%s is not installed. Get it with: sudo pkg install %s\n", name, pack); else err("%s: only the 64-bit system can run this\n", name); return 127; }
        const char* here = knownAs(name);
        if (!strcmp(name, "ip") && argc > 1) here = argv[1][0] == 'r' ? "net routes" : argv[1][0] == 'n' ? "net neighbors" : "net";
        if (!here) { err("%s: command not found\n", name); return 127; }
        if (findText(here, "NAME")) { err("%s: here this is `%s`\n", name, here); return 127; }
        static const char* const ALONE[] = {"ip", "ifconfig", "ss", "netstat", "iwconfig", "iw", "nmcli", "lspci", "lsusb", "poweroff", "halt", "hostname"}; // their options mean nothing here
        bool alone = false;
        for (const char* o : ALONE) if (!strcmp(o, name)) alone = argc > 1 && (argv[1][0] == '-' || strcmp(name, "hostname"));
        char words[64];
        copyText(words, sizeof(words), here);
        Args all;
        for (char* w = words; *w;) { char* e = w; while (*e && *e != ' ') e++; bool more = *e; *e = '\0'; all.add(w); w = e + (more ? 1 : 0); }
        for (int k = 1; k < argc && !alone; k++) all.add(argv[k]);
        int status = runCommand(all.n, all.v, false);
        all.release();
        return status;
    }
    if (argc == 2 && strcmp(argv[1], "--help") == 0 && strcmp(name, "echo") && strcmp(name, "printf")) {
        out("%s - %s\nusage: %s\n", c->name, c->summary, c->usage);
        return 0;
    }
    return c->run(argc, argv);
}

static bool isAssignment(const char* s, uint32_t len) {
    if (!len || !nameStart(s[0])) return false;
    uint32_t i = 0;
    while (i < len && nameChar(s[i])) i++;
    return i < len && s[i] == '=';
}

static bool hasSubstitution(const char* s, uint32_t len) {
    for (uint32_t i = 0; i < len; i++) { if (s[i] == '\\') i++; else if (s[i] == '`' || (s[i] == '$' && i + 1 < len && s[i + 1] == '(')) return true; }
    return false;
}

// Was the here-document started with <<- ?
static bool hereStrips(const Script& sc, const Token& t) {
    uint32_t k = t.end;
    while (k > 1 && !(sc.text[k - 1] == '<' && sc.text[k - 2] == '<') && sc.text[k - 1] != '\n') k--;
    return sc.text[k] == '-';
}

// The redirections of one command. add() is called for each while parsing;
// begin() and end() go around running it.
struct Redirections {
    Buffer inFile, outText, errText;
    char* outPath = nullptr;
    char* errPath = nullptr;
    const Buffer* input;
    Buffer* output;
    bool outAppend = false, errAppend = false, both = false, errToOut = false, outToErr = false;
    Stream so, se;
    const Buffer* si = nullptr;
    size_t siAt = 0;

    Redirections(const Buffer* pipeIn, Buffer* pipeOut) : input(pipeIn), output(pipeOut) { inFile.limit = outText.limit = errText.limit = bigLimit(); }
    // *i is at a redirection token; leaves it on the last token used.
    bool add(const Script& sc, uint32_t* i, uint32_t to) {
        const Token& t = sc.tokens[*i];
        if (t.type == T_ERR2OUT) return errToOut = true;
        if (t.type == T_OUT2ERR) return outToErr = true;
        if (t.type == T_HERE) {
            Buffer text;
            const char* s = sc.text + t.start;
            bool strip = s > sc.text && hereStrips(sc, t);
            for (uint32_t k = 0; k < t.len; k++) { if (strip && s[k] == '\t' && (!k || s[k - 1] == '\n')) { while (k + 1 < t.len && s[k + 1] == '\t') k++; continue; } text.append(s + k, 1); }
            inFile.clear();
            if (t.quoted) inFile.append(text.text()); else expandHere(text.text(), static_cast<uint32_t>(text.len), inFile);
            text.release();
            input = &inFile;
            return true;
        }
        if (*i + 1 >= to || sc.tokens[*i + 1].type != T_WORD) { err("sh: syntax error: missing file name after redirection\n"); return false; }
        ++*i;
        Args target;
        expandWord(sc.text + sc.tokens[*i].start, sc.tokens[*i].len, target);
        const char* e = target.n == 1 || t.type == T_HERESTRING ? nullptr : "ambiguous redirect";
        const char* path = target.n ? target.v[0] : "";
        if (!e && t.type == T_HERESTRING) { inFile.clear(); inFile.append(path); inFile.append("\n"); input = &inFile; }
        else if (!e && t.type == T_IN) { inFile.clear(); e = g_fs.read(path, inFile); input = &inFile; }
        else if (!e) {
            bool isErr = t.type == T_ERR || t.type == T_ERRAPPEND;
            bool append = t.type == T_ERRAPPEND || t.type == T_APPEND;
            e = g_fs.write(path, "", 0, append); // as in Unix: created and emptied before the command runs
            char** slot = isErr ? &errPath : &outPath;
            kfree(*slot);
            *slot = duplicate(path);
            (isErr ? errAppend : outAppend) = append;
            if (t.type == T_BOTH) both = true;
        }
        if (e) err("sh: %s: %s\n", path, e);
        target.release();
        return !e;
    }
    void begin() {
        so = g_stdout; se = g_stderr; si = g_stdin; siAt = g_stdinAt;
        if (output) { g_stdout.buffer = output; g_stdout.discard = false; }
        if (outPath) { g_stdout.buffer = &outText; g_stdout.discard = false; }
        if (errPath) { g_stderr.buffer = &errText; g_stderr.discard = false; }
        if (errToOut || both) g_stderr = g_stdout;
        if (outToErr) g_stdout = g_stderr;
        if (input) { g_stdin = input; g_stdinAt = 0; }
    }
    bool end() {
        if (outPath) waitWriters(&outText);
        if (errPath) waitWriters(&errText);
        if (output) waitWriters(output);
        g_stdout = so; g_stderr = se; if (input) { g_stdin = si; g_stdinAt = siAt; }
        const char* e = outPath ? g_fs.write(outPath, outText.text(), outText.len, outAppend) : nullptr;
        const char* bad = outPath;
        if (!e && errPath) { e = g_fs.write(errPath, errText.text(), errText.len, errAppend); bad = errPath; }
        if (e) err("sh: %s: %s\n", bad, e);
        return !e;
    }
    void release() { kfree(outPath); kfree(errPath); inFile.release(); outText.release(); errText.release(); }
};

// One simple command: tokens [from, to), without pipes or separators.
static int runSimple(const Script& sc, uint32_t from, uint32_t to, const Buffer* input, Buffer* output) {
    Args args;
    Redirections redirect(input, output);
    bool failed = false, words = false;
    struct Saved { char* name; char* value; bool exported; } saved[8]; // value null: was not set
    int savedCount = 0;
    int before = g_status;
    g_status = 0; // X=$(false) reports the status of the substitution

    for (uint32_t i = from; i < to && !failed; i++) {
        const Token& t = sc.tokens[i];
        const char* text = sc.text + t.start;
        if (t.type != T_WORD) { failed = !redirect.add(sc, &i, to); continue; }
        if (!words && isAssignment(text, t.len)) {
            char name[64];
            uint32_t k = 0;
            while (text[k] != '=' && k < sizeof(name) - 1) { name[k] = text[k]; k++; }
            name[k] = '\0';
            if (text[k] != '=') continue;
            Args v;
            g_status = before;
            expandWord(text + k + 1, t.len - k - 1, v, false);
            if (g_status == before && !hasSubstitution(text, t.len)) g_status = 0;
            if (savedCount < 8) { Pair* p = findPair(g_vars, name); saved[savedCount++] = {duplicate(name), p ? duplicate(p->value) : nullptr, p && p->exported}; }
            shellSet(name, v.n ? v.v[0] : "");
            v.release();
            continue;
        }
        // An alias replaces the first word, once.
        Pair* alias = nullptr;
        char name[64];
        if (!words && t.len < sizeof(name)) { copyText(name, t.len + 1, text); alias = findPair(g_aliases, name); }
        words = true;
        int assigned = g_status;
        g_status = before; // for $?
        if (alias) {
            Script a;
            if (tokenize(alias->value, &a)) for (uint32_t k = 0; k < a.count && a.tokens[k].type == T_WORD; k++) expandWord(a.text + a.tokens[k].start, a.tokens[k].len, args);
            kfree(a.tokens);
        } else expandWord(text, t.len, args);
        if (!args.n) before = g_status; else g_status = assigned;
    }

    int status = failed ? 1 : g_status;
    g_status = before;
    if (!failed) {
        for (int k = 0; args.n && k < savedCount; k++) if (Pair* p = findPair(g_vars, saved[k].name ? saved[k].name : "")) p->exported = true;
        redirect.begin();
        if (args.n) status = runCommand(args.n, args.v);
        if (!redirect.end()) status = 1;
    }
    // VAR=x command: only for that command. VAR=x alone: permanent.
    for (int i = 0; i < savedCount; i++) {
        if (args.n && saved[i].name) {
            if (saved[i].value) shellSet(saved[i].name, saved[i].value); else removePair(&g_vars, saved[i].name);
            if (Pair* p = findPair(g_vars, saved[i].name)) p->exported = saved[i].exported;
        }
        kfree(saved[i].name); kfree(saved[i].value);
    }
    redirect.release();
    args.release();
    return status;
}

static bool isWord(const Script& s, uint32_t i, const char* w) {
    const Token& t = s.tokens[i];
    return t.type == T_WORD && t.len == strlen(w) && startsWith(s.text + t.start, w);
}


static const char* const STOP_THEN[] = {"then", nullptr};
static const char* const STOP_IF[] = {"elif", "else", "fi", nullptr};
static const char* const STOP_DO[] = {"do", nullptr};
static const char* const STOP_DONE[] = {"done", nullptr};
static const char* const STOP_ESAC[] = {"esac", nullptr};
static const char* const STOP_BRACE[] = {"}", nullptr};
static const char* const STOP_CLOSE[] = {")", nullptr};     // stands for T_CLOSE

static void startJob(const char* code, uint32_t len);

struct Runner {
    const Script& s;
    uint32_t i;
    const char* problem;
    bool unfinished;        // the problem is that the text ends too early

    bool at(const char* w) const { return isWord(s, i, w); }
    void wrong(const char* wanted) { if (problem) return; problem = wanted; unfinished = s.tokens[i].type == T_END; }
    void need(const char* w) { if (at(w)) i++; else wrong(w); }
    void needToken(TokenType t, const char* name) { if (s.tokens[i].type == t) i++; else wrong(name); }

    bool atStop(const char* const* stop) const {
        TokenType t = s.tokens[i].type;
        if (stop == STOP_CLOSE) return t == T_CLOSE;
        if (stop == STOP_ESAC && t == T_DSEMI) return true;
        for (int k = 0; stop && stop[k]; k++) if (at(stop[k])) return true;
        return false;
    }

    // Run (or with run = false skip) until one of the stop words.
    void list(bool run, const char* const* stop) {
        for (uint32_t begin = i; !problem;) {
            while (s.tokens[i].type == T_SEMI) i++;
            if (atStop(stop)) {
                bool empty = stop != STOP_ESAC;
                for (uint32_t k = begin; k < i; k++) if (s.tokens[k].type != T_SEMI) empty = false;
                if (empty) wrong("a command");
                return;
            }
            if (s.tokens[i].type == T_END) { if (stop) { while (stop[1]) stop++; wrong(stop[0]); } return; }
            uint32_t from = i;
            bool job = false;
            if (run && s.jobs) { // does this one end in &?
                andOr(false);
                job = s.tokens[i].type == T_AMP;
                if (job && !problem && !stopping()) startJob(s.text + s.tokens[from].start, s.tokens[i].start - s.tokens[from].start);
                if (!job) i = from;
            }
            if (!job) andOr(run);
            if (problem) return;
            TokenType t = s.tokens[i].type;
            if (t == T_SEMI || t == T_AMP) i++;
            else if (t != T_END && !atStop(stop)) { wrong("; or a new line"); return; }
        }
    }
    void andOr(bool run) {
        for (bool go = run; !problem;) {
            pipeline(go && !stopping());
            TokenType t = s.tokens[i].type;
            if (t == T_AND) go = run && g_status == 0;
            else if (t == T_OR) go = run && g_status != 0;
            else return;
            i++;
            while (s.tokens[i].type == T_SEMI) i++;
        }
    }

    bool isRedirect() const { return s.tokens[i].type >= T_OUT && s.tokens[i].type < T_END; }
    bool compound(bool run) {
        if (at("if")) ifBlock(run);
        else if (at("while") || at("until")) whileBlock(run);
        else if (at("for")) forBlock(run);
        else if (at("case")) caseBlock(run);
        else if (at("{")) { i++; list(run, STOP_BRACE); need("}"); }
        else if (s.tokens[i].type == T_OPEN) {
            i++;
            Subshell inner;
            if (run && tooDeep()) run = false;
            if (run) inner.enter();
            list(run, STOP_CLOSE);
            if (run) inner.leave();
            needToken(T_CLOSE, ")");
        }
        else return false;
        return true;
    }
    // name() body, or: function name body
    bool definition(bool run) {
        bool word = at("function");
        uint32_t k = i + (word ? 1 : 0);
        const Token& n = s.tokens[k];
        if (n.type != T_WORD) return false;
        bool brackets = s.tokens[k + 1].type == T_OPEN && s.tokens[k + 2 < s.count ? k + 2 : k + 1].type == T_CLOSE;
        if (!word && !brackets) return false;
        char name[64];
        copyText(name, n.len + 1 < sizeof(name) ? n.len + 1 : sizeof(name), s.text + n.start);
        i = k + (brackets ? 3 : 1);
        while (s.tokens[i].type == T_SEMI) i++;
        uint32_t from = i;
        if (!compound(false)) { wrong("{"); return true; }
        if (!run || problem) return true;
        Buffer body;
        body.append(s.text + s.tokens[from].start, s.tokens[i - 1].end - s.tokens[from].start);
        setPair(&g_functions, name, body.text());
        body.release();
        g_status = 0;
        return true;
    }

    // One stage of a pipeline: a simple command or a whole block.
    void stage(bool run, const Buffer* input, Buffer* output) {
        uint32_t from = i;
        if (definition(run)) return;
        if (compound(false)) { // skipped first, to find its redirections
            Redirections redirect(input, output);
            bool ok = true;
            uint32_t stop = i;
            while (s.tokens[stop].type >= T_OUT && s.tokens[stop].type < T_END) {
                bool word = s.tokens[stop].type < T_ERR2OUT;
                stop++;
                if (word && s.tokens[stop].type == T_WORD) stop++;
            }
            for (; ok && i < stop && !problem; i++) if (run) ok = redirect.add(s, &i, s.count);
            i = stop;
            if (s.tokens[i].type == T_WORD && !problem) wrong("; or a new line");
            if (run && !problem) {
                if (ok) { redirect.begin(); i = from; compound(true); i = stop; if (!redirect.end()) g_status = 1; }
                else g_status = 1;
            }
            redirect.release();
            return;
        }
        static const char* const RESERVED[] = {"then", "else", "elif", "fi", "do", "done", "esac", "}"};
        for (const char* w : RESERVED) if (at(w)) { wrong("a command"); return; }
        while (s.tokens[i].type == T_WORD || isRedirect()) i++;
        if (from == i || s.tokens[i].type == T_OPEN) { wrong("a command"); return; }
        if (run) g_status = runSimple(s, from, i, input, output);
    }

    void pipeline(bool run) {
        bool negate = false;
        while (at("!")) { negate = !negate; i++; }
        Buffer pipes[2];
        pipes[0].limit = pipes[1].limit = bigLimit();
        const Buffer* input = nullptr;
        for (int n = 0; !problem; n++) {
            // Does a pipe follow this stage? Walk over it without running it.
            uint32_t from = i;
            stage(false, nullptr, nullptr);
            bool more = s.tokens[i].type == T_PIPE;
            Buffer& result = pipes[n & 1];
            if (run && !problem) {
                i = from;
                result.clear();
                bool alone = !more && !input;
                Subshell inner; // as in every Unix shell, the parts of a pipe cannot change our variables
                if (!alone) inner.enter();
                stage(true, input, more ? &result : nullptr);
                if (!alone) inner.leave();
                if (interruptRequested()) { g_status = 130; run = false; }
            }
            if (!more || problem) break;
            input = &result;
            i++;
            while (s.tokens[i].type == T_SEMI) i++;
        }
        pipes[0].release();
        pipes[1].release();
        if (run && negate) g_status = g_status == 0;
    }

    void ifBlock(bool run) {
        i++;
        list(run, STOP_THEN);
        bool hit = run && g_status == 0 && !stopping(), done = hit;
        need("then");
        list(hit, STOP_IF);
        while (at("elif") && !problem) {
            i++;
            list(run && !done, STOP_THEN);
            hit = run && !done && g_status == 0;
            done = done || hit;
            need("then");
            list(hit, STOP_IF);
        }
        if (at("else")) { i++; list(run && !done, STOP_IF + 2); if (run && !done) hit = true; }
        need("fi");
        if (run && !hit && !done && !stopping()) g_status = 0;
    }

    // Shared by all loops: returns true to go on with the next round.
    bool afterRound() {
        if (g_flow == FLOW_BREAK) { g_flow = FLOW_NONE; return false; }
        if (g_flow == FLOW_CONTINUE) g_flow = FLOW_NONE;
        return !stopping() && !problem;
    }

    void whileBlock(bool run) {
        bool until = at("until");
        uint32_t condition = ++i;
        int last = 0;
        for (;;) {
            i = condition;
            list(run, STOP_DO);
            bool go = run && (g_status == 0) != until && !stopping();
            need("do");
            list(go, STOP_DONE);
            if (go) last = g_status;
            if (!go || !afterRound()) break;
        }
        need("done");
        if (run && !stopping()) g_status = last;
    }

    void forBlock(bool run) {
        i++;
        char name[64];
        const Token& n = s.tokens[i];
        if (n.type != T_WORD || n.len >= sizeof(name)) { wrong("a variable name"); return; }
        copyText(name, n.len + 1, s.text + n.start);
        i++;
        Args items;
        if (at("in")) {
            i++;
            while (s.tokens[i].type == T_WORD) { if (run) expandWord(s.text + s.tokens[i].start, s.tokens[i].len, items); i++; }
        } else for (int k = 1; run && k < g_argc; k++) items.add(g_argv[k]);
        while (s.tokens[i].type == T_SEMI) i++;
        need("do");
        uint32_t body = i;
        bool ran = false;
        for (int k = 0; k < items.n && !problem; k++) {
            shellSet(name, items.v[k]);
            i = body;
            ran = true;
            list(true, STOP_DONE);
            if (!afterRound()) break;
        }
        if (!ran) list(false, STOP_DONE);
        items.release();
        need("done");
    }

    void caseBlock(bool run) {
        i++;
        if (s.tokens[i].type != T_WORD) { wrong("a word"); return; }
        Args word;
        if (run) expandWord(s.text + s.tokens[i].start, s.tokens[i].len, word, false);
        i++;
        while (s.tokens[i].type == T_SEMI) i++;
        need("in");
        bool done = !run;
        if (run) g_status = 0;
        while (!problem) {
            while (s.tokens[i].type == T_SEMI) i++;
            if (at("esac")) break;
            if (s.tokens[i].type == T_OPEN) i++;
            bool hit = false;
            for (;;) {
                if (s.tokens[i].type != T_WORD) { wrong("a pattern"); break; }
                if (!done && !hit) {
                    Buffer p;
                    bool q = false;
                    expandRaw(s.text + s.tokens[i].start, s.tokens[i].len, p, &q, false);
                    hit = globMatch(p.text(), word.n ? word.v[0] : "");
                    p.release();
                }
                i++;
                if (s.tokens[i].type != T_PIPE) break;
                i++;
            }
            needToken(T_CLOSE, ")");
            list(hit, STOP_ESAC);
            done = done || hit;
            if (s.tokens[i].type == T_DSEMI) i++;
            else if (!at("esac")) wrong("esac");
        }
        need("esac");
        word.release();
    }
};

int shellRun(const char* text) {
    Script s;
    if (!tokenize(text, &s)) { err("sh: syntax error: %s\n", s.error); g_status = 2; }
    else {
        Runner check = {s, 0, nullptr, false}; // the whole text, before anything runs
        check.list(false, nullptr);
        Runner r = {s, 0, nullptr, false};
        if (check.problem) { err("sh: syntax error: expected %s\n", check.problem); g_status = 2; }
        else r.list(true, nullptr);
    }
    kfree(s.tokens);
    if (g_depth == 0) { if (g_flow == FLOW_EXIT) g_exit = true; g_flow = FLOW_NONE; }
    return g_status;
}
bool shellNeedsMore(const char* text) {
    Script s;
    bool more;
    if (!tokenize(text, &s)) more = s.more;
    else { Runner r = {s, 0, nullptr, false}; r.list(false, nullptr); more = r.problem && r.unfinished; }
    kfree(s.tokens);
    return more;
}

static int callFunction(const char* source, int argc, char** argv) {
    if (tooDeep()) return 1;
    char* body = duplicate(source); // the function may redefine itself
    if (!body) return 1;
    int oldArgc = g_argc;
    char** oldArgv = g_argv;
    Pair* outer = g_locals;
    void* ownArgs = g_ownArgs;
    g_locals = nullptr;
    g_ownArgs = nullptr;
    g_argc = argc;
    g_argv = argv;
    g_depth++;
    int status = shellRun(body);
    g_depth--;
    if (g_flow == FLOW_RETURN) g_flow = FLOW_NONE;
    for (Pair* p = g_locals; p; p = p->next) if (p->exported) shellSet(p->name, p->value); else removePair(&g_vars, p->name);
    freePairs(g_locals);
    g_locals = outer;
    kfree(g_ownArgs);
    g_ownArgs = ownArgs;
    g_argc = oldArgc;
    g_argv = oldArgv;
    kfree(body);
    return status;
}

// source runs in this shell, a script gets its own copy of the variables.
static int runFile(const char* path, int argc, char** argv, bool source) {
    Buffer code;
    const char* e = g_fs.read(path, code);
    if (e) { err("sh: %s: %s\n", path, e); return 127; }
    if (tooDeep()) { code.release(); return 1; }
    Subshell inner;
    int oldArgc = g_argc;
    char** oldArgv = g_argv;
    void* ownArgs = g_ownArgs;
    if (source) { g_depth++; g_ownArgs = nullptr; } else inner.enter(true);
    g_argc = argc;
    g_argv = argv;
    int status = shellRun(code.text());
    if (source) { g_depth--; if (g_flow == FLOW_RETURN) g_flow = FLOW_NONE; kfree(g_ownArgs); g_ownArgs = ownArgs; g_argc = oldArgc; g_argv = oldArgv; }
    else inner.leave();
    code.release();
    return status;
}
int runScript(const char* path, int argc, char** argv) { return runFile(path, argc, argv, false); }

// ---------------------------------------------------------------------------
// Jobs: commands that run in a task of their own
// ---------------------------------------------------------------------------
enum JobState : uint8_t { JOB_RUNNING, JOB_STOPPED, JOB_DONE };
struct Job {
    int id, status;
    JobState state;
    bool tell;              // it stopped by itself: say so at the next prompt
    bool quiet;             // started by a script or $(...)
    Task* task;             // null when done
    Task* owner;            // the shell that started it
    Task* waiter;           // the shell that waits for it in the foreground
    char* text;
    const Buffer* writes[2];
    Subshell state0;        // its starting state; vars etc. belong to the task
    Cred cred;
    Job* next;
};
static Job* g_jobs = nullptr;
static Job* g_job = nullptr;            // task-local: the one this task runs, if any
static Session* g_sessions = nullptr;
static const size_t SHELL_STACK = 384u << 10;

static Job* newJob(const char* text, uint32_t len) {
    Job* j = static_cast<Job*>(kmalloc(sizeof(Job)));
    char* t = static_cast<char*>(kmalloc(len + 1));
    if (!j || !t) { kfree(j); kfree(t); return nullptr; }
    memset(j, 0, sizeof(Job));
    memcpy(t, text, len);
    while (len && (t[len - 1] == ' ' || t[len - 1] == '\n')) len--;
    t[len] = '\0';
    j->text = t;
    j->owner = taskCurrent();
    j->cred = g_cred;
    j->quiet = g_depth > 0;
    for (Job* o = g_jobs; o; o = o->next) if (o->id >= j->id) j->id = o->id;
    j->id++;
    j->next = g_jobs;
    g_jobs = j;
    return j;
}
static void dropJob(Job* j) {
    for (Job** at = &g_jobs; *at; at = &(*at)->next) if (*at == j) { *at = j->next; break; }
    kfree(j->text);
    kfree(j);
}
static void finishJob(Job* j) {
    Task* me = taskCurrent();
    for (Job* o = g_jobs; o;) { // its own background jobs go on without it
        Job* n = o->next;
        if (o->owner == me) { o->owner = nullptr; if (o->state == JOB_DONE) dropJob(o); }
        o = n;
    }
    freePairs(g_vars); freePairs(g_aliases); freePairs(g_functions); freePairs(g_locals);
    kfree(g_ownArgs);
    g_fs.setCwd(nullptr);
    j->status = me->killed ? 143 : g_status;
    j->state = JOB_DONE;
    j->task = nullptr;
    j->writes[0] = j->writes[1] = nullptr;
    me->name = "sh";
    if (!j->owner) dropJob(j);
}
static void cleanStart(const Subshell& from) {
    static const Buffer NOTHING;
    g_vars = from.vars; g_aliases = from.aliases; g_functions = from.functions;
    g_locals = nullptr;
    g_top = nullptr;
    g_ownArgs = nullptr;
    g_fs.cwdNode = from.cwd;            // already counted
    g_stdin = g_job ? &NOTHING : nullptr;
    g_stdinAt = 0;
    g_flow = FLOW_NONE;
    g_exit = false;
    g_argc = 0;
}
// whole: the state of the shell itself, not of the subshell that is running.
static void snapshot(Subshell& s, bool whole = false) {
    const Subshell* t = whole ? g_top : nullptr;
    s.vars = clonePairs(t ? t->vars : g_vars); s.aliases = clonePairs(t ? t->aliases : g_aliases); s.functions = clonePairs(t ? t->functions : g_functions);
    s.cwd = t ? t->cwd : g_fs.cwd();
    s.cwd->users++;
}
static void discard(Subshell& s) { freePairs(s.vars); freePairs(s.aliases); freePairs(s.functions); s.cwd->users--; }

static void jobMain(void* arg) {
    Job* j = static_cast<Job*>(arg);
    g_job = j;
    cleanStart(j->state0);
    g_argv = j->state0.argv; g_argc = j->state0.argc;
    g_depth = 1;
    g_sessions = nullptr;
    g_status = 0;
    char** args = g_argv;
    int count = g_argc;
    shellRun(j->text);
    for (int i = 0; i < count; i++) kfree(args[i]);
    kfree(args);
    finishJob(j);
}
static void startJob(const char* code, uint32_t len) {
    Job* j = newJob(code, len);
    if (!j) { err("sh: out of memory\n"); g_status = 1; return; }
    snapshot(j->state0);
    Args a;
    for (int i = 0; i < g_argc; i++) a.add(g_argv[i]);
    j->state0.argv = a.v;
    j->state0.argc = a.n;
    j->writes[0] = g_stdout.buffer;
    j->writes[1] = g_stderr.buffer;
    j->task = taskStart(jobMain, j, j->text, SHELL_STACK);
    if (!j->task) { discard(j->state0); a.release(); dropJob(j); err("sh: cannot start a job: out of memory\n"); g_status = 1; return; }
    j->task->user = true;
    g_lastJob = j->task->id;
    if (g_depth == 0) err("[%d] %d\n", j->id, j->task->id);
    g_status = 0;
}

// Like the end of a pipe: wait until no job can write to the buffer any more.
static void waitWriters(const Buffer* b) {
    for (;;) {
        bool busy = false, stop = interruptRequested();
        for (Job* j = g_jobs; j; j = j->next) {
            if (j->writes[0] != b && j->writes[1] != b) continue;
            busy = true;
            if ((stop || j->state == JOB_STOPPED) && j->task) { j->task->killed = true; j->task->state = TASK_READY; j->state = JOB_RUNNING; }
        }
        if (!busy) return;
        cpuRelax();
    }
}

static void jobLine(const Job* j, bool pid) {
    char what[32];
    if (j->state == JOB_DONE) {
        if (j->status == 143) copyText(what, sizeof(what), "Terminated");
        else if (j->status) formatText(what, sizeof(what), "Exit %d", j->status);
        else copyText(what, sizeof(what), "Done");
    } else copyText(what, sizeof(what), j->state == JOB_STOPPED ? "Stopped" : "Running");
    out("[%d]  ", j->id);
    if (pid && j->task) out("%5d ", j->task->id);
    out("%-12s %s\n", what, j->text);
}
void shellNotify() {
    for (int id = 1; id; ) {
        Job* j = nullptr; // in the order they were started
        for (Job* o = g_jobs; o; o = o->next) if (o->owner == taskCurrent() && o->id >= id && (!j || o->id < j->id)) j = o;
        id = j ? j->id + 1 : 0;
        if (!j) break;
        if (j->state == JOB_DONE) { if (!j->quiet) jobLine(j, false); dropJob(j); }
        else if (j->tell) { j->tell = false; if (j->state == JOB_STOPPED) jobLine(j, false); }
    }
}

// %1, %%, a process number, or null for the newest one.
static Job* findJob(const char* command, const char* which) {
    uint32_t n = 0;
    bool job = which && which[0] == '%';
    if (which && !(job && (!which[1] || which[1] == '%' || which[1] == '+')) && !parseNumber(which + job, &n)) n = 0xFFFFFFFF;
    for (Job* j = g_jobs; j; j = j->next) {
        if (j->state == JOB_DONE && j->owner != taskCurrent()) continue;
        if (!n || (job ? static_cast<uint32_t>(j->id) == n : j->task && static_cast<uint32_t>(j->task->id) == n)) return j;
    }
    if (which) err("sh: %s: %s: no such job\n", command, which); else err("sh: %s: no current job\n", command);
    return nullptr;
}
static void resume(Job* j) {
    if (j->state != JOB_STOPPED) return;
    j->state = JOB_RUNNING;
    j->task->state = TASK_READY;
}
static int bringForward(Job* j) {
    Task* me = taskCurrent();
    if (me != console()->foreground) { err("sh: fg: no job control here\n"); return 1; }
    out("%s\n", j->text);
    j->owner = me;
    j->waiter = me;
    if (j->task) { console()->foreground = j->task; resume(j); }
    while (j->state == JOB_RUNNING) cpuRelax();
    console()->foreground = me;
    j->waiter = nullptr;
    if (j->state == JOB_STOPPED) { out("\n"); jobLine(j, false); return 148; }
    int status = j->status;
    dropJob(j);
    return status;
}

// ---- Ctrl+Z ----
// The shell runs commands itself. To stop one, its task becomes a job and a new
// task takes over as the shell, with a copy of the variables.
static const char* g_commandLine = nullptr; // task-local: what the shell is running
static void shellLoop();
static void newShell(void* arg) {
    Subshell* s = static_cast<Subshell*>(arg);
    Job* stopped = g_job;
    g_job = nullptr;
    cleanStart(*s);
    kfree(s);
    g_cred = g_shellCred;
    allowSuspend(false);
    g_stdout = Stream();
    g_stderr = Stream();
    g_depth = 0;
    g_status = 148;
    g_commandLine = nullptr;
    termWrite("\n", 1);
    jobLine(stopped, false);
    shellLoop();
}
void shellSuspend() {
    Task* me = taskCurrent();
    if (g_job) {
        if (!g_job->waiter) return;
        g_job->state = JOB_STOPPED;
        taskStopSelf();
        return;
    }
    if (!g_commandLine) return;
    Job* j = newJob(g_commandLine, static_cast<uint32_t>(strlen(g_commandLine)));
    Subshell* s = static_cast<Subshell*>(kmalloc(sizeof(Subshell)));
    if (!j || !s) { if (j) dropJob(j); kfree(s); return; }
    snapshot(*s, true);
    j->task = me;
    j->state = JOB_STOPPED;
    g_job = j;
    Task* t = taskStart(newShell, s, "sh", SHELL_STACK);
    if (!t) { discard(*s); kfree(s); dropJob(j); g_job = nullptr; return; }
    t->user = true;
    me->name = j->text;
    for (Job* o = g_jobs; o; o = o->next) if (o->owner == me) o->owner = t;
    console()->foreground = t;
    g_sessions = nullptr; // they went to the new shell
    taskStopSelf();
}
// The processor closed this task in the middle of a command (fault.cpp). Another
// one goes on as the shell, with the same variables, and nobody waits in vain.
static void nextShell(void*) {
    g_cred = g_shellCred;
    allowSuspend(false);
    g_stdout = Stream();
    g_stderr = Stream();
    g_depth = 0;
    g_status = 139;
    g_commandLine = nullptr;
    shellLoop();
}
void shellCrashed() {
    Task* me = taskCurrent();
    if (g_job) { g_job->status = 139; finishJob(g_job); return; }
    if (console()->foreground != me || me->keep) return; // no shell, or its command waits for it
    Task* t = taskStart(nextShell, nullptr, "sh", SHELL_STACK);
    if (!t) return;
    t->user = true;
    for (Job* o = g_jobs; o; o = o->next) if (o->owner == me) o->owner = t;
    console()->foreground = t;
}
// A background job wants the keyboard: it stops until `fg`.
void shellNeedsKeyboard() {
    if (!g_job || taskCurrent() == console()->foreground || taskCurrent()->killed) return;
    g_job->state = JOB_STOPPED;
    g_job->tell = true;
    taskStopSelf();
}

extern bool g_grepHit;
void shellLocals() {
    taskLocal(&g_top, sizeof(g_top)); taskLocal(&g_ownArgs, sizeof(g_ownArgs)); taskLocal(&g_shellCred, sizeof(g_shellCred)); taskLocal(&g_grepHit, sizeof(g_grepHit));
    taskLocal(&g_stdin, sizeof(g_stdin)); taskLocal(&g_stdinAt, sizeof(g_stdinAt));
    taskLocal(&g_stdout, sizeof(g_stdout)); taskLocal(&g_stderr, sizeof(g_stderr));
    taskLocal(&g_status, sizeof(g_status)); taskLocal(&g_exit, sizeof(g_exit));
    taskLocal(&g_depth, sizeof(g_depth)); taskLocal(&g_flow, sizeof(g_flow));
    taskLocal(&g_vars, sizeof(g_vars)); taskLocal(&g_aliases, sizeof(g_aliases));
    taskLocal(&g_functions, sizeof(g_functions)); taskLocal(&g_locals, sizeof(g_locals));
    taskLocal(&g_argc, sizeof(g_argc)); taskLocal(&g_argv, sizeof(g_argv));
    taskLocal(&g_job, sizeof(g_job)); taskLocal(&g_sessions, sizeof(g_sessions));
    taskLocal(&g_commandLine, sizeof(g_commandLine)); taskLocal(&g_lastJob, sizeof(g_lastJob));
    taskLocal(&g_cred, sizeof(g_cred)); taskLocal(&g_fence, sizeof(g_fence)); taskLocal(&g_fs.cwdNode, sizeof(g_fs.cwdNode));
}

// For the task manager. Null, or why not.
const char* shellEndTask(int id, bool really) {
    Task* t = taskFirst();
    while (t && t->id != id) t = t->next;
    if (!t || t->state == TASK_DONE) return "It has already ended.";
    for (Job* j = g_jobs; j; j = j->next) if (j->task == t) {
        if (j == g_job) return "That is the task manager itself. Q leaves it.";
        if (g_cred.uid && g_cred.uid != j->cred.uid) return "It belongs to another user.";
        if (really) { t->killed = true; resume(j); }
        return nullptr;
    }
    if (t == console()->foreground) return "That is the task manager itself. Q leaves it.";
    if (!t->user || !t->console || t->console->foreground != t) return "It belongs to the system.";
    if (really) t->console->closing = true;         // another tab: its shell ends, and the tab closes
    return nullptr;
}

static int jobCommand(int argc, char** argv) {
    const char* c = argv[0];
    if (strcmp(c, "jobs") == 0) {
        for (int id = 1; id < 1000; id++) for (Job* j = g_jobs; j; j = j->next) if (j->id == id && j != g_job && (j->owner == taskCurrent() || g_depth)) {
            jobLine(j, argc > 1);
            if (j->state == JOB_DONE) dropJob(j);
            break;
        }
        return 0;
    }
    if (strcmp(c, "wait") == 0) {
        int status = 0;
        for (int i = 1; i < argc || i == 1; i++) {
            Job* j = argc > 1 ? findJob(c, argv[i]) : nullptr;
            if (argc > 1 && !j) return 127;
            for (;;) {
                bool busy = false;
                for (Job* o = g_jobs; o; o = o->next) if (o->state == JOB_RUNNING && (j ? o == j : o->owner == taskCurrent())) busy = true;
                if (!busy) break;
                if (interruptRequested()) return 130;
                cpuRelax();
            }
            if (j) { status = j->status; if (j->state == JOB_DONE) dropJob(j); }
            else for (Job* o = g_jobs; o;) { Job* n = o->next; if (g_depth && o->owner == taskCurrent() && o->state == JOB_DONE) dropJob(o); o = n; }
        }
        return status;
    }
    if (strcmp(c, "kill") == 0) {
        const char* sig = "TERM";
        int i = 1, status = 0;
        if (i < argc && argv[i][0] == '-') sig = argv[i++] + 1;
        if (startsWith(sig, "SIG")) sig += 3;
        bool stop = strcmp(sig, "STOP") == 0 || strcmp(sig, "19") == 0, go = strcmp(sig, "CONT") == 0 || strcmp(sig, "18") == 0;
        bool end = false;
        static const char* const ENDING[] = {"TERM", "KILL", "INT", "HUP", "15", "9", "2", "1"};
        for (const char* s : ENDING) if (strcmp(sig, s) == 0) end = true;
        if (!stop && !go && !end) { err("sh: kill: %s: invalid signal\n", sig); return 1; }
        if (i >= argc) { err("usage: kill [-SIGNAL] PID|%%JOB...\n"); return 2; }
        for (; i < argc; i++) {
            uint32_t pid;
            bool system = false;
            if (parseNumber(argv[i], &pid) && linuxSignal(static_cast<int>(pid), stop ? 19 : go ? 18 : !strcmp(sig, "9") || !strcmp(sig, "KILL") ? 9 : 15)) continue;
            if (parseNumber(argv[i], &pid)) { bool found = false; for (Task* t = taskFirst(); t; t = t->next) if (static_cast<uint32_t>(t->id) == pid) { found = true; system = true; for (Job* j = g_jobs; j; j = j->next) if (j->task == t) system = false; } if (!found) { err("sh: kill: (%s) - No such process\n", argv[i]); status = 1; continue; } }
            if (system) { err("sh: kill: (%s) - Operation not permitted: it belongs to the system\n", argv[i]); status = 1; continue; }
            Job* j = findJob(c, argv[i]);
            if (!j || !j->task) { status = 1; continue; }
            if (g_cred.uid && g_cred.uid != j->cred.uid) { err("sh: kill: (%s) - Operation not permitted\n", argv[i]); status = 1; continue; }
            if (stop) {
                for (uint32_t start = timerMillis(); j->task && j->task->held && timerMillis() - start < 2000;) cpuRelax();
                if (j->task && !j->task->held && j->state == JOB_RUNNING && j != g_job) { j->task->state = TASK_STOPPED; j->state = JOB_STOPPED; }
            } else { if (end) j->task->killed = true; resume(j); }
        }
        return status;
    }
    Job* j = nullptr; // fg, bg
    if (argc > 1) j = findJob(c, argv[1]);
    else {
        for (Job* o = g_jobs; o && !j; o = o->next) if (o->state == JOB_STOPPED && o != g_job) j = o;
        if (!j) j = findJob(c, nullptr);
    }
    if (!j) return 1;
    if (c[0] == 'f') return bringForward(j);
    if (j->state == JOB_STOPPED) { out("[%d] %s &\n", j->id, j->text); resume(j); }
    return 0;
}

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

// ---------------------------------------------------------------------------
// Commands that change the shell itself
// ---------------------------------------------------------------------------
static int testExpression(int argc, char** argv) { // argv[1..], already without ]
    if (argc > 1 && strcmp(argv[1], "!") == 0) return !testExpression(argc - 1, argv + 1);
    if (argc == 1) return 1;
    if (argc == 2) return argv[1][0] ? 0 : 1;
    if (argc == 3) {
        const char* a = argv[2];
        Node* n = g_fs.find(a);
        if (strcmp(argv[1], "-n") == 0) return a[0] ? 0 : 1;
        if (strcmp(argv[1], "-z") == 0) return a[0] ? 1 : 0;
        if (strcmp(argv[1], "-e") == 0) return n ? 0 : 1;
        if (strcmp(argv[1], "-f") == 0) return n && !n->dir ? 0 : 1;
        if (strcmp(argv[1], "-d") == 0) return n && n->dir ? 0 : 1;
        if (strcmp(argv[1], "-s") == 0) return n && n->data.len ? 0 : 1;
        if (strcmp(argv[1], "-x") == 0) return n && FileSystem::may(n, FileSystem::X) ? 0 : 1;
        if (strcmp(argv[1], "-r") == 0) return n && FileSystem::may(n, FileSystem::R) ? 0 : 1;
        if (strcmp(argv[1], "-w") == 0) return n && FileSystem::may(n, FileSystem::W) ? 0 : 1;
    }
    if (argc == 4) {
        const char* op = argv[2];
        if (strcmp(op, "=") == 0 || strcmp(op, "==") == 0) return strcmp(argv[1], argv[3]) == 0 ? 0 : 1;
        if (strcmp(op, "!=") == 0) return strcmp(argv[1], argv[3]) != 0 ? 0 : 1;
        uint32_t a, b;
        bool na = argv[1][0] == '-', nb = argv[3][0] == '-';
        if (!parseNumber(argv[1] + na, &a, 0x7FFFFFFF) || !parseNumber(argv[3] + nb, &b, 0x7FFFFFFF)) { err("test: integer expression expected\n"); return 2; }
        int x = na ? -static_cast<int>(a) : static_cast<int>(a), y = nb ? -static_cast<int>(b) : static_cast<int>(b);
        if (strcmp(op, "-eq") == 0) return x == y ? 0 : 1;
        if (strcmp(op, "-ne") == 0) return x != y ? 0 : 1;
        if (strcmp(op, "-lt") == 0) return x < y ? 0 : 1;
        if (strcmp(op, "-le") == 0) return x <= y ? 0 : 1;
        if (strcmp(op, "-gt") == 0) return x > y ? 0 : 1;
        if (strcmp(op, "-ge") == 0) return x >= y ? 0 : 1;
    }
    err("test: unsupported expression\n");
    return 2;
}

// The new $1, $2, ...: copies, in one block.
static int setArguments(int n, char** from) {
    size_t size = (static_cast<size_t>(n) + 1) * sizeof(char*);
    for (int i = 0; i < n; i++) size += strlen(from[i]) + 1;
    char** v = static_cast<char**>(kmalloc(size));
    if (!v) return 1;
    static char name[] = "sh";
    v[0] = g_argc ? g_argv[0] : name;
    char* p = reinterpret_cast<char*>(v + n + 1);
    for (int i = 0; i < n; i++) { size_t l = strlen(from[i]) + 1; v[i + 1] = p; memcpy(p, from[i], l); p += l; }
    kfree(g_ownArgs);
    g_ownArgs = v;
    g_argv = v;
    g_argc = n + 1;
    return 0;
}

// A line from standard input or the keyboard. False at the end of the input.
bool shellReadLine(char* line, uint32_t cap) {
    uint32_t n = 0;
    bool got = true;
    if (g_stdin) {
        got = g_stdinAt < g_stdin->len;
        while (g_stdinAt < g_stdin->len && g_stdin->data[g_stdinAt] != '\n') { if (n + 1 < cap) line[n++] = g_stdin->data[g_stdinAt]; g_stdinAt++; }
        g_stdinAt++;
    } else for (;;) {
        char k = termReadKey();
        if (k == '\n' || interruptRequested()) { termWrite("\n", 1); got = k == '\n'; break; }
        if (k == static_cast<char>(KEY_CTRL + 4)) { got = false; break; }
        if (k == '\b') { if (n) { n--; termWrite("\b \b", 3); } }
        else if (k >= ' ' && k < 127 && n + 1 < cap) { line[n++] = k; termWrite(&k, 1); }
    }
    line[n] = '\0';
    return got;
}

static int runBuiltin(int argc, char** argv, bool* handled) {
    const char* c = argv[0];
    *handled = true;
    if (strcmp(c, "cd") == 0) {
        const char* to = argc > 1 ? argv[1] : shellGet("HOME");
        bool back = strcmp(to, "-") == 0;
        if (back) to = shellGet("OLDPWD");
        char old[FileSystem::PATH_MAX_LEN], now[FileSystem::PATH_MAX_LEN];
        g_fs.pathOf(g_fs.cwd(), old);
        const char* e = g_fs.chdir(to);
        if (e) { err("sh: cd: %s: %s\n", to, e); return 1; }
        g_fs.pathOf(g_fs.cwd(), now);
        shellSet("OLDPWD", old);
        shellSet("PWD", now);
        if (back) out("%s\n", now);
        return 0;
    }
    if (strcmp(c, "jobs") == 0 || strcmp(c, "fg") == 0 || strcmp(c, "bg") == 0 || strcmp(c, "wait") == 0 || strcmp(c, "kill") == 0) return jobCommand(argc, argv);
    if (strcmp(c, "exit") == 0 || strcmp(c, "logout") == 0 || strcmp(c, "return") == 0) {
        uint32_t code = static_cast<uint32_t>(g_status);
        if (argc > 1) parseNumber(argv[1], &code, 255);
        g_status = static_cast<int>(code);
        if (c[0] == 'r' && !g_depth) { err("sh: return: only in a function or a sourced file\n"); return 1; }
        g_flow = c[0] == 'r' ? FLOW_RETURN : FLOW_EXIT;
        return g_status;
    }
    if (strcmp(c, "break") == 0) { g_flow = FLOW_BREAK; return 0; }
    if (strcmp(c, "continue") == 0) { g_flow = FLOW_CONTINUE; return 0; }
    if (strcmp(c, ":") == 0) return 0;
    if (strcmp(c, "shift") == 0) {
        uint32_t n = 1;
        if (argc > 1 && !parseNumber(argv[1], &n, 10000)) return 1;
        if (n && static_cast<int>(n) >= g_argc) return 1;
        return n ? setArguments(g_argc - 1 - static_cast<int>(n), g_argv + 1 + n) : 0;
    }
    if (strcmp(c, "set") == 0 && argc > 1) { // set [--] WORD...: the new $1, $2, ...
        int from = strcmp(argv[1], "--") == 0 ? 2 : 1, n = argc - from;
        if (from == 1 && (argv[1][0] == '-' || argv[1][0] == '+')) { err("sh: set: %s: not supported\n", argv[1]); return 2; }
        return setArguments(n, argv + from);
    }
    if (strcmp(c, "local") == 0) {
        for (int i = 1; i < argc; i++) {
            char name[64];
            uint32_t n = 0;
            while (nameChar(argv[i][n]) && n < sizeof(name) - 1) { name[n] = argv[i][n]; n++; }
            name[n] = '\0';
            if (!n || (argv[i][n] && argv[i][n] != '=')) { err("sh: local: `%s': not a valid identifier\n", argv[i]); return 1; }
            if (!findPair(g_locals, name)) { // here "exported" means: it was set before
                Pair* old = findPair(g_vars, name);
                setPair(&g_locals, name, old ? old->value : "");
                if (Pair* p = findPair(g_locals, name)) p->exported = old != nullptr;
            }
            shellSet(name, argv[i][n] ? argv[i] + n + 1 : "");
        }
        return 0;
    }
    if (strcmp(c, "export") == 0 || strcmp(c, "alias") == 0) {
        bool alias = c[0] == 'a';
        Pair** list = alias ? &g_aliases : &g_vars;
        if (argc == 1) {
            for (Pair* p = *list; p; p = p->next) if (alias || p->exported) out(alias ? "alias %s='%s'\n" : "export %s=\"%s\"\n", p->name, p->value);
            return 0;
        }
        int status = 0;
        for (int i = 1; i < argc; i++) {
            char* eq = argv[i];
            while (*eq && *eq != '=') eq++;
            if (*eq) {
                *eq = '\0';
                if (!alias && !nameStart(argv[i][0])) { err("sh: export: `%s': not a valid identifier\n", argv[i]); status = 1; continue; }
                setPair(list, argv[i], eq + 1);
            } else if (alias) {
                Pair* p = findPair(*list, argv[i]);
                if (p) out("alias %s='%s'\n", p->name, p->value); else { err("sh: alias: %s: not found\n", argv[i]); status = 1; }
            }
            if (Pair* p = findPair(*list, argv[i])) p->exported = true;
        }
        return status;
    }
    if (strcmp(c, "unset") == 0 || strcmp(c, "unalias") == 0) {
        for (int i = 1; i < argc; i++) {
            if (strcmp(argv[i], "-f") == 0) { while (++i < argc) removePair(&g_functions, argv[i]); break; }
            if (!removePair(c[2] == 's' ? &g_vars : &g_aliases, argv[i]) && c[2] == 's') removePair(&g_functions, argv[i]);
        }
        return 0;
    }
    if (strcmp(c, "env") == 0 || strcmp(c, "printenv") == 0 || strcmp(c, "set") == 0) {
        if (argc > 1 && c[0] == 'p') { Pair* p = findPair(g_vars, argv[1]); if (p) out("%s\n", p->value); return p ? 0 : 1; }
        for (Pair* p = g_vars; p; p = p->next) if (p->exported || c[0] == 's') out("%s=%s\n", p->name, p->value);
        return 0;
    }
    if (strcmp(c, "source") == 0 || strcmp(c, ".") == 0) {
        if (argc < 2) { err("sh: %s: filename argument required\n", c); return 2; }
        return runFile(argv[1], argc - 1, argv + 1, true);
    }
    char real[256];
    if (strcmp(c, "sh") == 0 || (strcmp(c, "bash") == 0 && !linuxFind(c, real, sizeof(real)))) {
        if (argc > 2 && strcmp(argv[1], "-c") == 0) {
            if (tooDeep()) return 1;
            Subshell inner;
            inner.enter(true);
            g_argc = argc > 3 ? argc - 3 : 0;
            g_argv = argv + 3;
            int s = shellRun(argv[2]);
            inner.leave();
            return s;
        }
        if (argc > 1 && argv[1][0] == '-' && argv[1][1]) {
            if (c[0] == 'b') err("bash: the complete bash is not installed. Get it with: sudo pkg install bash\n"); else err("usage: sh [-c COMMAND | FILE [ARGUMENT...]]\n");
            return 2;
        }
        if (argc > 1) return runScript(argv[1], argc - 1, argv + 1);
        if (g_stdin) { Subshell inner; inner.enter(true); int s = shellRun(g_stdin->text()); inner.leave(); return s; }
        return 0;
    }
    if (strcmp(c, "eval") == 0) {
        Buffer b;
        for (int i = 1; i < argc; i++) appendFormat(b, "%s ", argv[i]);
        g_depth++;
        int s = shellRun(b.text());
        g_depth--;
        b.release();
        return s;
    }
    if (strcmp(c, "read") == 0) {
        char line[1024];
        int first = argc > 1 && strcmp(argv[1], "-r") == 0 ? 2 : 1;
        bool got = shellReadLine(line, sizeof(line));
        // One word for each name, the rest of the line for the last.
        char* p = line;
        for (int i = first; i < argc || i == first; i++) {
            while (*p == ' ' || *p == '\t') p++;
            char* from = p;
            if (i + 1 < argc) { while (*p && *p != ' ' && *p != '\t') p++; if (*p) *p++ = '\0'; }
            else { p += strlen(p); while (p > from && (p[-1] == ' ' || p[-1] == '\t')) *--p = '\0'; }
            shellSet(i < argc ? argv[i] : "REPLY", from);
        }
        return got ? 0 : 1;
    }
    if (strcmp(c, "test") == 0) return testExpression(argc, argv);
    if (strcmp(c, "[") == 0) {
        if (strcmp(argv[argc - 1], "]")) { err("sh: [: missing `]'\n"); return 2; }
        return testExpression(argc - 1, argv);
    }
    if (strcmp(c, "history") == 0) {
        if (argc > 1 && strcmp(argv[1], "-c") == 0) { termClearHistory(); return 0; }
        int n;
        const char* const* h = termHistory(&n);
        for (int i = 0; i < n; i++) out("%5d  %s\n", i + 1, h[i]);
        return 0;
    }
    if (strcmp(c, "command") == 0 && argc > 1 && argv[1][0] != '-') return runCommand(argc - 1, argv + 1, false);
    if (strcmp(c, "type") == 0 || strcmp(c, "which") == 0 || strcmp(c, "command") == 0) {
        int status = argc > 1 ? 0 : 1;
        for (int i = 1; i < argc; i++) {
            if (argv[i][0] == '-') continue;
            bool own = false;
            char at[256];
            for (const char* b : BUILTINS) if (strcmp(b, argv[i]) == 0) own = true;
            Pair* a = findPair(g_aliases, argv[i]);
            bool type = c[0] == 't';
            Pair* f = findPair(g_functions, argv[i]);
            if (f) { if (type) out("%s is a function\n%s () %s\n", argv[i], argv[i], f->value); else out("%s\n", argv[i]); }
            else if (a && type) out("%s is aliased to `%s'\n", argv[i], a->value);
            else if (own && type) out("%s is a shell builtin\n", argv[i]);
            else if (own && c[0] == 'c') out("%s\n", argv[i]);
            else if (findCommand(argv[i])) { if (type) out("%s is ", argv[i]); out("/usr/bin/%s\n", argv[i]); }
            else if (linuxFind(argv[i], at, sizeof(at))) { if (type) out("%s is ", argv[i]); out("%s\n", at); }
            else if (const char* here = knownAs(argv[i])) { if (type) out("%s is here `%s'\n", argv[i], here); else out("/usr/bin/%s\n", argv[i]); }
            else { if (type) err("sh: type: %s: not found\n", argv[i]); status = 1; }
        }
        return status;
    }
    *handled = false;
    return 0;
}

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
