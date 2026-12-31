// Variables, patterns and `$( )` in words. Part of shell.cpp, which includes it.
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
