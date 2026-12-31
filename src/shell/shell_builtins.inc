// Commands that change the shell itself. Part of shell.cpp, which includes it.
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
