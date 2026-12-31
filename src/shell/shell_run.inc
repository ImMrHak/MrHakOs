// Runs what a line says. Part of shell.cpp, which includes it.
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
