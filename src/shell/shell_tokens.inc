// Cuts a line into words and signs. Part of shell.cpp, which includes it.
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
