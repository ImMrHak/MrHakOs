// JavaScript source text to a tree. ECMAScript 2024 without HTML comments
// aside. Whether names exist and what they mean is the business of js_compile.cpp.
#include "js_parse.hpp"
#include <string.hpp>

void* JsArena::get(size_t n) {
    n = (n + 15) & ~static_cast<size_t>(15);
    if (!first || first->used + n > first->cap) {
        size_t cap = n > (256u << 10) ? n : 256u << 10;
        Block* b = total > (768u << 20) ? nullptr : static_cast<Block*>(kmallocAny(sizeof(Block) + 16 + cap));
        if (!b) return nullptr;
        b->next = first; b->used = 0; b->cap = cap;
        first = b;
        total += cap;
    }
    uint8_t* p = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(first + 1) + 15) & ~static_cast<uintptr_t>(15)) + first->used;
    first->used += n;
    memset(p, 0, n);
    return p;
}
void JsArena::release() { while (first) { Block* b = first->next; kfree(first); first = b; } total = 0; }

// ---------------------------------------------------------------------------
// Tokens
// ---------------------------------------------------------------------------
enum Tok : uint8_t { K_END, K_NAME, K_PRIVATE, K_NUMBER, K_BIGINT, K_STRING, K_PIECE,
    K_LBRACE = 32, K_RBRACE, K_LPAREN, K_RPAREN, K_LBRACK, K_RBRACK, K_SEMI, K_COMMA, K_DOT, K_DOTS, K_COLON, K_QUEST, K_QDOT, K_ARROW, K_TILDE, K_BANG, K_INC, K_DEC,
    K_ASSIGN, // = and all that also assign; op says which
    K_ASSIGNOP, K_LOGASSIGN,
    K_BINARY, // op and level are in `kw` and `num`
};
#define WORDS(X) X(break) X(case) X(catch) X(class) X(const) X(continue) X(debugger) X(default) X(delete) X(do) X(else) X(export) X(extends) X(false) X(finally) X(for) \
    X(function) X(if) X(import) X(in) X(instanceof) X(new) X(null) X(return) X(super) X(switch) X(this) X(throw) X(true) X(try) X(typeof) X(var) X(void) X(while) X(with) X(enum) \
    X(async) X(await) X(yield) X(let) X(static) X(get) X(set) X(of) X(from) X(as) X(target) X(meta)
enum Word : uint8_t { W_none,
#define X(w) W_##w,
    WORDS(X)
#undef X
};
static const char* const WORD[] = {"",
#define X(w) #w,
    WORDS(X)
#undef X
};
static const uint8_t RESERVED = W_enum; // up to here never a name

struct Binary { const char* text; uint8_t level; uint8_t op; };
static const Binary BINARY[] = { // longest first
    {">>>", 8, OP_USHR}, {"===", 6, OP_SEQ}, {"!==", 6, OP_SNE}, {"**", 11, OP_POW}, {"<<", 8, OP_SHL}, {">>", 8, OP_SHR}, {"<=", 7, OP_LE}, {">=", 7, OP_GE}, {"==", 6, OP_EQ}, {"!=", 6, OP_NE},
    {"&&", 2, OP_JFKEEP}, {"||", 1, OP_JTKEEP}, {"?\?", 1, OP_JNNKEEP}, {"+", 9, OP_ADD}, {"-", 9, OP_SUB}, {"*", 10, OP_MUL}, {"/", 10, OP_DIV}, {"%", 10, OP_MOD},
    {"<", 7, OP_LT}, {">", 7, OP_GT}, {"&", 5, OP_AND}, {"^", 4, OP_XOR}, {"|", 3, OP_OR}};

static bool isDigit(char c) { return c >= '0' && c <= '9'; }
static int hexOf(char c) { return isDigit(c) ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
static bool startsName(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '$' || c == '_' || c == '\\' || static_cast<uint8_t>(c) >= 0x80; }
static uint32_t readUtf8(const char*& t, const char* end) {
    uint8_t c = static_cast<uint8_t>(*t++);
    if (c < 0x80) return c;
    int more = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
    if (!more || end - t < more) return 0xFFFD;
    uint32_t v = c & (0x3F >> more);
    for (int i = 0; i < more; i++) { if ((t[i] & 0xC0) != 0x80) return 0xFFFD; v = v << 6 | (t[i] & 0x3F); }
    t += more;
    return v;
}
static bool isWideBlank(uint32_t c) { return c == 0xA0 || c == 0xFEFF || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x202F || c == 0x205F || c == 0x3000 || c == 0x2028 || c == 0x2029; }
static void unit(Buffer& b, uint32_t c) { // as UTF-16
    uint16_t u[2] = {static_cast<uint16_t>(c), 0};
    int n = 1;
    if (c > 0xFFFF) { c -= 0x10000; u[0] = static_cast<uint16_t>(0xD800 + (c >> 10)); u[1] = static_cast<uint16_t>(0xDC00 + (c & 0x3FF)); n = 2; }
    b.append(u, static_cast<size_t>(n) * 2);
}
struct Units : Buffer { Units() { limit = 128u << 20; } ~Units() { release(); } };
static Str* made(Vm& vm, Buffer& b) { return jsWide(vm, reinterpret_cast<const uint16_t*>(b.data), b.len / 2); }

void Parser::fail(const char* what) {
    if (failed) return;
    failed = true;
    jsThrow(vm, E_SYNTAX, "%s", what);
    jsSyntaxAt(vm, src, pos);
    tok = K_END; kw = 0;
    t = end;
}
bool Parser::blanks() { // true: over a line break
    bool line = false;
    while (t < end) {
        char c = *t;
        if (c == '\n' || c == '\r') { line = true; t++; }
        else if (c == ' ' || c == '\t' || c == '\v' || c == '\f') t++;
        else if (c == '/' && end - t > 1 && t[1] == '/') { while (t < end && *t != '\n' && *t != '\r') t++; }
        else if (c == '/' && end - t > 1 && t[1] == '*') {
            for (t += 2;; t++) {
                if (end - t < 2) { t = end; fail("a comment does not end"); return line; }
                if (t[0] == '*' && t[1] == '/') break;
                line |= *t == '\n';
            }
            t += 2;
        } else if (c == '<' && end - t > 3 && memcmp(t, "<!--", 4) == 0) { while (t < end && *t != '\n') t++; }
        else if (c == '-' && end - t > 2 && memcmp(t, "-->", 3) == 0 && (line || !lastEnd)) { while (t < end && *t != '\n') t++; }
        else if (static_cast<uint8_t>(c) >= 0xC2) {
            const char* k = t;
            uint32_t u = readUtf8(k, end);
            if (!isWideBlank(u)) break;
            line |= u == 0x2028 || u == 0x2029;
            t = k;
        } else break;
    }
    return line;
}
void Parser::name() {
    const char* from = t;
    escaped = false;
    bool plain = true;
    while (t < end && (startsName(*t) || isDigit(*t))) {
        if (*t == '\\' || static_cast<uint8_t>(*t) >= 0x80) { plain = false; break; }
        t++;
    }
    if (plain) str = jsAtom(vm, jsNarrow(vm, from, static_cast<size_t>(t - from)));
    else {
        Units b;
        for (const char* k = from; k < t; k++) unit(b, static_cast<uint8_t>(*k));
        while (t < end && (startsName(*t) || isDigit(*t))) {
            if (*t == '\\') {
                escaped = true;
                t++;
                if (t >= end || *t != 'u' || !escape(b, false)) { fail("invalid name"); return; }
            } else {
                const char* k = t;
                uint32_t u = readUtf8(k, end);
                if (isWideBlank(u)) break;
                unit(b, u);
                t = k;
            }
        }
        str = jsAtom(vm, made(vm, b));
    }
    if (!str) { failed = true; tok = K_END; t = end; return; }
    tok = K_NAME;
    if (str->n >= 2 && str->n <= 10 && !(str->a & S_WIDE)) for (uint8_t k = 1; k < sizeof(WORD) / sizeof(WORD[0]); k++) if (static_cast<char>(str->narrow()[0]) == WORD[k][0] && strlen(WORD[k]) == str->n && memcmp(WORD[k], str->narrow(), str->n) == 0) { kw = k; break; }
}
// After the backslash. False: not valid (in a template that is allowed once tagged).
bool Parser::escape(Buffer& b, bool inTemplate) {
    if (t >= end) return false;
    char c = *t++;
    switch (c) {
        case 'n': unit(b, '\n'); return true;
        case 't': unit(b, '\t'); return true;
        case 'r': unit(b, '\r'); return true;
        case 'b': unit(b, '\b'); return true;
        case 'v': unit(b, '\v'); return true;
        case 'f': unit(b, '\f'); return true;
        case '\r': if (t < end && *t == '\n') t++; return true;
        case '\n': return true;
        case 'x': {
            int h = end - t >= 2 ? hexOf(t[0]) : -1, l = h >= 0 ? hexOf(t[1]) : -1;
            if (l < 0) return false;
            unit(b, static_cast<uint32_t>(h * 16 + l));
            t += 2;
            return true;
        }
        case 'u': {
            uint32_t v = 0;
            if (t < end && *t == '{') {
                const char* k = t + 1;
                int n = 0;
                for (; k < end && hexOf(*k) >= 0 && v <= 0x10FFFF; k++, n++) v = v * 16 + static_cast<uint32_t>(hexOf(*k));
                if (k >= end || *k != '}' || !n || v > 0x10FFFF) return false;
                t = k + 1;
            } else {
                if (end - t < 4) return false;
                for (int i = 0; i < 4; i++) { int h = hexOf(t[i]); if (h < 0) return false; v = v * 16 + static_cast<uint32_t>(h); }
                t += 4;
            }
            unit(b, v);
            return true;
        }
        default: break;
    }
    if (c >= '0' && c <= '7') {
        if (inTemplate) { if (c != '0' || (t < end && isDigit(*t))) return false; unit(b, 0); return true; }
        uint32_t v = static_cast<uint32_t>(c - '0');
        for (int i = 0; i < 2 && t < end && *t >= '0' && *t <= '7' && v * 8 + static_cast<uint32_t>(*t - '0') < 256; i++) v = v * 8 + static_cast<uint32_t>(*t++ - '0');
        unit(b, v);
        return true;
    }
    t--;
    uint32_t u = readUtf8(t, end);
    if (u != 0x2028 && u != 0x2029) unit(b, u);
    return true;
}
void Parser::quoted(char q) {
    const char* from = ++t;
    while (t < end && *t != q && *t != '\\' && *t != '\n' && static_cast<uint8_t>(*t) < 0x80) t++;
    tok = K_STRING;
    if (t < end && *t == q) { escaped = false; str = jsNarrow(vm, from, static_cast<size_t>(t - from)); t++; }
    else {
        Units b;
        t = from;
        escaped = true;
        for (;;) {
            if (t >= end || *t == '\n') { fail("a string does not end"); return; }
            if (*t == q) { t++; break; }
            if (*t == '\\') { t++; if (!escape(b, false)) { fail("invalid escape in a string"); return; } }
            else unit(b, readUtf8(t, end));
        }
        str = made(vm, b);
    }
    if (!str) { failed = true; tok = K_END; t = end; }
}
void nameIt(Node* value, Str* name);
void Parser::number() {
    const char* from = t;
    tok = K_NUMBER;
    int base = 10;
    if (*t == '0' && end - t > 1) { char c = static_cast<char>(t[1] | 32); base = c == 'x' ? 16 : c == 'o' ? 8 : c == 'b' ? 2 : 10; }
    char small[64];
    Buffer big;
    size_t n = 0;
    bool whole = true, power = false;
    if (base != 10) t += 2;
    else if (*t == '0' && end - t > 1 && isDigit(t[1])) { // 017 is octal, 019 is not
        const char* k = t;
        while (k < end && *k >= '0' && *k <= '7') k++;
        if (k >= end || !isDigit(*k)) { base = 8; t++; }
    }
    from = t;
    while (t < end) {
        char c = *t;
        if (c == '_') { t++; continue; }
        if (base == 10) {
            if ((c == '.' && !whole) || ((c | 32) == 'e' && power)) break;
            if (c == '.' || (c | 32) == 'e') { whole = false; power |= c != '.'; }
            else if (!isDigit(c) && !((c == '+' || c == '-') && (t[-1] | 32) == 'e')) break;
        } else if (hexOf(c) < 0 || hexOf(c) >= base) break;
        if (n < sizeof(small)) small[n] = c; else { if (n == sizeof(small)) big.append(small, n); big.append(&c, 1); }
        n++; t++;
    }
    const char* digits = n > sizeof(small) ? big.data : small;
    if (!digits || (!n && base != 10)) fail("invalid number");
    else if (t < end && *t == 'n' && whole) {
        t++;
        tok = K_BIGINT;
        JsV v = jsBigFrom(vm, digits, n, base);
        if (!isBig(v)) { failed = true; tok = K_END; t = end; } else str = static_cast<Str*>(ptrOf(v));
    } else if (base == 10) { size_t used; num = jsReadNumber(digits, n, &used); if (used != n) fail("invalid number"); }
    else { num = 0; for (size_t i = 0; i < n; i++) num = num * base + hexOf(digits[i]); }
    big.release();
    if (!failed && t < end && static_cast<uint8_t>(*t) < 128 && (startsName(*t) || isDigit(*t))) fail("a name follows directly on a number");
    (void)from;
}
void Parser::piece() { // of a template, from after the ` or }
    Units b, r;
    tok = K_PIECE;
    badPiece = false;
    for (;;) {
        if (t >= end) { fail("a template does not end"); return; }
        if (*t == '`') { t++; lastPiece = true; break; }
        if (*t == '$' && end - t > 1 && t[1] == '{') { t += 2; lastPiece = false; break; }
        if (*t == '\\') {
            const char* from = t++;
            if (!escape(b, true)) { badPiece = true; if (t == from + 1 && t < end) t++; }
            while (from < t) { if (*from == '\r') { unit(r, '\n'); from++; if (from < t && *from == '\n') from++; } else unit(r, readUtf8(from, t)); }
        } else if (*t == '\r') { t++; if (t < end && *t == '\n') t++; unit(b, '\n'); unit(r, '\n'); }
        else { uint32_t u = readUtf8(t, end); unit(b, u); unit(r, u); }
    }
    str = made(vm, b);
    raw = made(vm, r);
    if (!str || !raw) { failed = true; tok = K_END; t = end; }
}
void Parser::next() {
    if (failed) { tok = K_END; kw = 0; return; }
    lastEnd = static_cast<uint32_t>(t - src->text);
    newLine = blanks();
    kw = 0;
    escaped = false;
    if (failed) return;
    pos = static_cast<uint32_t>(t - src->text);
    if (t >= end) { tok = K_END; return; }
    char c = *t;
    if (startsName(c)) { name(); return; }
    if (isDigit(c) || (c == '.' && end - t > 1 && isDigit(t[1]))) { number(); return; }
    if (c == '"' || c == '\'') { quoted(c); return; }
    if (c == '#') { t++; if (t < end && startsName(*t)) { name(); tok = K_PRIVATE; kw = 0; } else fail("unexpected #"); return; }
    if (c == '`') { t++; piece(); return; }
    size_t left = static_cast<size_t>(end - t);
    static const char ONE[] = "{}()[];,:~";
    static const uint8_t ONES[] = {K_LBRACE, K_RBRACE, K_LPAREN, K_RPAREN, K_LBRACK, K_RBRACK, K_SEMI, K_COMMA, K_COLON, K_TILDE};
    for (int i = 0; ONE[i]; i++) if (c == ONE[i]) { t++; tok = ONES[i]; return; }
    if (c == '.') { if (left > 2 && t[1] == '.' && t[2] == '.') { t += 3; tok = K_DOTS; } else { t++; tok = K_DOT; } return; }
    if (left > 1) {
        if (c == '=' && t[1] == '>') { t += 2; tok = K_ARROW; return; }
        if (c == '?' && t[1] == '.' && !(left > 2 && isDigit(t[2]))) { t += 2; tok = K_QDOT; return; }
        if (c == '+' && t[1] == '+') { t += 2; tok = K_INC; return; }
        if (c == '-' && t[1] == '-') { t += 2; tok = K_DEC; return; }
    }
    for (const Binary& b : BINARY) {
        size_t n = strlen(b.text);
        if (left < n || memcmp(t, b.text, n)) continue;
        t += n;
        kw = 0;
        num = b.level;
        raw = nullptr;
        if (b.level != 6 && b.level != 7 && t < end && *t == '=') { t++; tok = b.level < 3 ? K_LOGASSIGN : K_ASSIGNOP; }
        else tok = K_BINARY;
        num = b.level * 256 + b.op;
        return;
    }
    t++;
    if (c == '=') { tok = K_ASSIGN; return; }
    if (c == '!') { tok = K_BANG; return; }
    if (c == '?') { tok = K_QUEST; return; }
    fail("unexpected character");
}
void Parser::regex(Node* n) { // the current token is the first slash
    const char* k = src->text + pos + 1;
    const char* from = k;
    bool set = false;
    for (;; k++) {
        if (k >= end || *k == '\n') { fail("a regular expression does not end"); return; }
        if (*k == '\\') { k++; continue; }
        if (*k == '[') set = true;
        else if (*k == ']') set = false;
        else if (*k == '/' && !set) break;
    }
    n->s = jsUtf8(vm, from, static_cast<size_t>(k - from));
    from = ++k;
    while (k < end && *k >= 'a' && *k <= 'z') k++;
    Node* flags = node(N_STRING, pos);
    if (!flags) return;
    flags->s = jsNarrow(vm, from, static_cast<size_t>(k - from));
    n->a = flags;
    t = k;
    next();
}

// ---------------------------------------------------------------------------
// Expressions
// ---------------------------------------------------------------------------
Node* Parser::node(NodeType type, uint32_t at) {
    static Node spare; // when memory is out: parsing ends at once, nobody runs the result
    Node* n = arena.make<Node>();
    if (!n) { if (!failed) { failed = true; jsThrow(vm, E_RANGE, "out of memory"); tok = K_END; kw = 0; t = end; } memset(&spare, 0, sizeof(spare)); n = &spare; }
    n->t = type;
    n->pos = at;
    return n;
}
struct Deeper { // nested too deep for the stack?
    Parser& p; bool ok;
    explicit Deeper(Parser& parser) : p(parser), ok(true) { if (jsLowStack()) { p.fail("nested too deeply"); ok = false; } }
};
#define DEEPER() Deeper deeper(*this); if (!deeper.ok) return node(N_NULL, pos)

bool Parser::isName() const {
    if (tok != K_NAME) return false;
    if (kw == W_none || kw > RESERVED) {
        if (kw == W_yield) return !(fn->flags & (FN_GENERATOR | FN_STRICT));
        if (kw == W_await) return !(fn->flags & (FN_ASYNC | FN_MODULE));
        return true;
    }
    return false;
}
Str* Parser::bindingName() {
    if (!isName()) { fail(tok == K_END ? "the text ends too early" : tok == K_NAME ? "a reserved word is used as a name" : "a name was expected"); return nullptr; }
    Str* s = str;
    next();
    return s;
}
Node* Parser::ident() { Node* n = node(N_IDENT, pos); n->s = bindingName(); return n; }
void Parser::semicolon() {
    if (take(K_SEMI) || is(K_RBRACE) || is(K_END) || newLine) return;
    fail("unexpected token");
}
Node* Parser::templ() {
    Node* n = node(N_TEMPLATE, pos);
    Node **piece_ = &n->a, **value = &n->b; // a: texts (b: as written), b: the values between them
    for (;;) {
        Node *p = node(N_STRING, pos), *w = node(N_STRING, pos);
        p->s = str; w->s = raw;
        p->a = w;
        if (badPiece) p->fl = NF_COVER;
        *piece_ = p; piece_ = &p->next;
        if (failed) return n;
        if (lastPiece) { next(); return n; }
        next();
        Node* e = expression();
        *value = e; value = &e->next;
        if (!is(K_RBRACE)) { fail("} was expected in a template"); return n; }
        pos = static_cast<uint32_t>(t - src->text);
        piece();
    }
}
Node* Parser::array() {
    Node* n = node(N_ARRAY, pos);
    next();
    Node** to = &n->a;
    while (!is(K_RBRACK) && !failed) {
        Node* e;
        if (is(K_COMMA)) { e = node(N_HOLE, pos); next(); *to = e; to = &e->next; continue; }
        if (is(K_DOTS)) { e = node(N_SPREAD, pos); next(); e->a = assign(); } else e = assign();
        *to = e; to = &e->next;
        if (!is(K_RBRACK)) need(K_COMMA, "] was expected");
    }
    need(K_RBRACK, "] was expected");
    return n;
}
Node* Parser::propertyName(uint16_t* fl) {
    Node* n;
    if (is(K_LBRACK)) {
        next();
        bool was = noIn;
        noIn = false;
        n = assign();
        noIn = was;
        need(K_RBRACK, "] was expected");
        *fl |= NF_COMPUTED;
        return n;
    }
    n = node(N_STRING, pos);
    if (is(K_NAME)) n->s = str;
    else if (is(K_STRING)) n->s = jsAtom(vm, str);
    else if (is(K_NUMBER)) { n->t = N_NUMBER; n->num = num; }
    else if (is(K_BIGINT)) { n->t = N_BIGINT; n->s = str; }
    else if (is(K_PRIVATE) && inClass) { n->t = N_PRIVATE; n->s = str; }
    else { fail("a property name was expected"); return n; }
    next();
    return n;
}
Node* Parser::object() {
    Node* n = node(N_OBJECT, pos);
    next();
    Node** to = &n->a;
    while (!is(K_RBRACE) && !failed) {
        uint32_t at = pos;
        Node* p;
        if (is(K_DOTS)) { p = node(N_SPREAD, at); next(); p->a = assign(); }
        else {
            p = node(N_PROP, at); // a: name, b: value
            uint16_t flags = FN_METHOD;
            bool star = false;
            uint8_t w = tok == K_NAME && !escaped ? kw : 0;
            Mark m = mark();
            if (w == W_async || w == W_get || w == W_set) {
                next();
                if (is(K_COMMA) || is(K_COLON) || is(K_LPAREN) || is(K_RBRACE) || is(K_ASSIGN) || (w == W_async && newLine)) back(m); // it is the name
                else if (w == W_async) flags |= FN_ASYNC;
                else p->fl |= w == W_get ? NF_GET : NF_SET;
            }
            if (is(K_BINARY) && static_cast<int>(num) % 256 == OP_MUL) { star = true; flags |= FN_GENERATOR; next(); }
            Mark before = mark();
            p->a = propertyName(&p->fl);
            if (is(K_LPAREN) || star || flags & FN_ASYNC || p->fl & (NF_GET | NF_SET)) {
                Str* called = p->fl & NF_COMPUTED || p->a->t != N_STRING ? nullptr : p->a->s;
                p->b = function(at, flags, called);
                p->fl |= NF_METHOD;
            } else if (take(K_COLON)) p->b = assign();
            else { // {a} or {a = 1}
                back(before);
                Node* id = ident();
                p->fl |= NF_SHORTHAND;
                p->b = id;
                if (is(K_ASSIGN)) {
                    Node* d = node(N_ASSIGN, pos);
                    next();
                    d->a = id;
                    d->b = assign();
                    nameIt(d->b, id->s);
                    p->b = d;
                    n->fl |= NF_COVER;
                }
            }
        }
        *to = p; to = &p->next;
        if (!is(K_RBRACE)) need(K_COMMA, "} was expected");
    }
    need(K_RBRACE, "} was expected");
    return n;
}
// Is this a list of things that can be assigned to? Then the same tree is the pattern.
bool Parser::checkPattern(Node* n, bool declares) {
    DEEPER();
    switch (n->t) {
        case N_IDENT: return true;
        case N_DOT: case N_INDEX: return !declares;
        case N_ASSIGN: return n->op == OP_NOT ? false : !n->op && !(n->fl & NF_PAREN) && checkPattern(n->a, declares);
        case N_ARRAY: case N_OBJECT:
            if (n->fl & NF_PAREN) return false;
            n->fl &= static_cast<uint16_t>(~NF_COVER);
            for (Node* k = n->a; k; k = k->next) {
                if (k->t == N_HOLE) continue;
                Node* v = k->t == N_SPREAD ? k->a : n->t == N_OBJECT ? k->b : k;
                if (k->t == N_SPREAD && (k->next || v->t == N_ASSIGN)) return false;
                if (k->t == N_PROP && k->fl & NF_METHOD) return false;
                if (!checkPattern(v, declares)) return false;
            }
            return true;
        default: return false;
    }
}
Node* Parser::arrow(Node* params, uint32_t at, uint16_t flags) {
    Node* n = node(N_FUNC, at);
    Fn* f = n->fn = arena.make<Fn>();
    if (!f) { n = node(N_NULL, at); if (!failed) fail("out of memory"); return n; }
    f->up = fn;
    f->flags = static_cast<uint16_t>(flags | FN_ARROW | (fn->flags & FN_STRICT));
    f->from = at;
    f->params = params;
    f->simple = true;
    for (Node* p = params; p; p = p->next) {
        if (p->t != N_IDENT) f->simple = false;
        if (p->fl & NF_PAREN || !checkPattern(p->t == N_SPREAD ? p->a : p, true) || (p->t == N_SPREAD && p->next)) { fail("invalid parameters of an arrow function"); return n; }
    }
    if (newLine) fail("unexpected line break before =>");
    Fn* was = fn;
    fn = f;
    next(); // =>
    if (is(K_LBRACE)) { bool in = noIn; noIn = false; functionBody(f); noIn = in; fn = was; next(); }
    else { f->expression = true; f->body = assign(); f->to = lastEnd; }
    fn = was;
    return n;
}
Node* Parser::paren(uint32_t at) { // ( ... ), or the parameters of an arrow function
    next();
    bool was = noIn;
    noIn = false;
    Node *first = nullptr, **to = &first;
    bool must = false; // must be followed by =>
    int count = 0;
    while (!is(K_RPAREN) && !failed) {
        Node* e;
        if (is(K_DOTS)) { e = node(N_SPREAD, pos); next(); e->a = target(); must = true; } else e = assign();
        *to = e; to = &e->next;
        count++;
        if (is(K_RPAREN)) break;
        need(K_COMMA, ") was expected");
        if (is(K_RPAREN)) must = true;
    }
    noIn = was;
    need(K_RPAREN, ") was expected");
    if (is(K_ARROW) && !newLine) return arrow(first, at, 0);
    if (must || !first) { fail("unexpected )"); return node(N_NULL, at); }
    if (count == 1) { first->fl |= NF_PAREN; return first; }
    Node* s = node(N_SEQ, at);
    s->a = first;
    s->fl = NF_PAREN;
    return s;
}
Node* Parser::primary() {
    uint32_t at = pos;
    Node* n;
    switch (tok) {
        case K_NUMBER: n = node(N_NUMBER, at); n->num = num; next(); return n;
        case K_BIGINT: n = node(N_BIGINT, at); n->s = str; next(); return n;
        case K_STRING: n = node(N_STRING, at); n->s = str; next(); return n;
        case K_PIECE: return templ();
        case K_LPAREN: return paren(at);
        case K_LBRACK: { bool was = noIn; noIn = false; n = array(); noIn = was; return n; }
        case K_LBRACE: { bool was = noIn; noIn = false; n = object(); noIn = was; return n; }
        case K_BINARY: case K_ASSIGNOP: if (static_cast<int>(num) % 256 == OP_DIV) { n = node(N_REGEX, at); regex(n); return n; } break;
        case K_PRIVATE: { // #x in object
            n = node(N_HASPRIVATE, at);
            n->s = str;
            next();
            if (!isWord(W_in)) { fail("unexpected private name"); return n; }
            next();
            n->a = binary(8);
            return n;
        }
        case K_NAME: {
            if (!escaped) switch (kw) {
                case W_function: next(); return function(at, 0, nullptr);
                case W_class: { next(); Str* s = isName() && kw != W_extends ? bindingName() : nullptr; return classTail(at, s); }
                case W_this: next(); return node(N_THIS, at);
                case W_null: next(); return node(N_NULL, at);
                case W_true: next(); return node(N_TRUE, at);
                case W_false: next(); return node(N_FALSE, at);
                case W_new: return newExpression();
                case W_super:
                    next();
                    if (!is(K_LPAREN) && !is(K_DOT) && !is(K_LBRACK)) fail("unexpected super");
                    return node(N_SUPER, at);
                case W_import:
                    next();
                    if (take(K_DOT)) { if (!isWord(W_meta)) fail("import.meta was expected"); next(); return node(N_IMPORTMETA, at); }
                    n = node(N_IMPORTCALL, at);
                    need(K_LPAREN, "( was expected");
                    n->a = assign();
                    if (take(K_COMMA) && !is(K_RPAREN)) { assign(); take(K_COMMA); }
                    need(K_RPAREN, ") was expected");
                    return n;
                case W_async: {
                    Mark m = mark();
                    next();
                    if (!newLine) {
                        if (isWord(W_function)) { next(); return function(at, FN_ASYNC, nullptr); }
                        if (tok == K_NAME && (isName() || kw == W_await)) {
                            n = node(N_IDENT, pos);
                            n->s = str;
                            next();
                            if (is(K_ARROW)) return arrow(n, at, FN_ASYNC);
                        }
                    }
                    back(m);
                    break;
                }
                default: break;
            }
            n = ident();
            if (is(K_ARROW) && !newLine) return arrow(n, at, 0);
            return n;
        }
        default: break;
    }
    fail(tok == K_END ? "the text ends too early" : "unexpected token");
    return node(N_NULL, at);
}
Node* Parser::arguments() {
    next(); // (
    bool was = noIn;
    noIn = false;
    Node *first = nullptr, **to = &first;
    while (!is(K_RPAREN) && !failed) {
        Node* e;
        if (is(K_DOTS)) { e = node(N_SPREAD, pos); next(); e->a = assign(); } else e = assign();
        *to = e; to = &e->next;
        if (!is(K_RPAREN)) need(K_COMMA, ") was expected");
    }
    noIn = was;
    need(K_RPAREN, ") was expected");
    return first;
}
Node* Parser::newExpression() {
    uint32_t at = pos;
    DEEPER();
    next();
    if (take(K_DOT)) { if (!isWord(W_target)) fail("new.target was expected"); next(); return node(N_NEWTARGET, at); }
    Node* n = node(N_NEW, at);
    n->a = postfix(isWord(W_new) ? newExpression() : primary(), false);
    if (is(K_LPAREN)) n->b = arguments();
    return n;
}
Node* Parser::postfix(Node* n, bool calls) {
    bool chain = false;
    while (!failed) {
        uint32_t at = pos;
        Node* k;
        bool optional = false;
        if (n->t == N_FUNC && n->fn && n->fn->flags & FN_ARROW && !(n->fl & NF_PAREN)) break;
        if (is(K_QDOT)) {
            if (!calls) { fail("?. cannot follow new"); break; }
            next();
            optional = chain = true;
            if (!is(K_LPAREN) && !is(K_LBRACK)) goto name;
        }
        if (is(K_LPAREN)) {
            if (!calls) break;
            bool async = n->t == N_IDENT && n->pos + 5 == lastEnd && !newLine && n->s && n->s->n == 5 && !(n->s->a & S_WIDE) && memcmp(n->s->narrow(), "async", 5) == 0;
            k = node(N_CALL, async ? n->pos : at);
            k->a = n;
            k->b = arguments();
            if (async && is(K_ARROW) && !newLine) return arrow(k->b, n->pos, FN_ASYNC);
        } else if (is(K_LBRACK)) {
            next();
            k = node(N_INDEX, at);
            k->a = n;
            bool was = noIn;
            noIn = false;
            k->b = expression();
            noIn = was;
            need(K_RBRACK, "] was expected");
        } else if (is(K_DOT)) {
            next();
          name:
            k = node(N_DOT, pos);
            k->a = n;
            if (is(K_PRIVATE)) { k->b = node(N_PRIVATE, pos); k->b->s = str; }
            else if (!is(K_NAME)) { fail("a property name was expected"); break; }
            k->s = str;
            next();
        } else if (is(K_PIECE)) {
            if (chain) { fail("a template cannot follow ?."); break; }
            k = node(N_TAGGED, at);
            k->a = n;
            k->b = templ();
        } else break;
        if (optional) k->fl |= NF_OPTIONAL;
        n = k;
    }
    if (chain) { Node* c = node(N_CHAIN, n->pos); c->a = n; n = c; }
    return n;
}
static bool isPlace(const Node* n) { return n->t == N_IDENT || n->t == N_DOT || n->t == N_INDEX; }
Node* Parser::unary() {
    DEEPER();
    uint32_t at = pos;
    uint8_t op = 0;
    if (is(K_BANG)) op = OP_NOT;
    else if (is(K_TILDE)) op = OP_BNOT;
    else if (is(K_BINARY) && static_cast<int>(num) % 256 == OP_ADD) op = OP_PLUS;
    else if (is(K_BINARY) && static_cast<int>(num) % 256 == OP_SUB) op = OP_NEG;
    else if (isWord(W_typeof)) op = OP_TYPEOF;
    else if (isWord(W_void)) op = OP_POP;
    else if (isWord(W_delete)) op = OP_DELETE;
    if (op) {
        next();
        Node* n = node(N_UNARY, at);
        n->op = op;
        n->a = unary();
        if (is(K_BINARY) && static_cast<int>(num) == 11 * 256 + OP_POW) fail("put brackets around the left side of **");
        return n;
    }
    if (is(K_INC) || is(K_DEC)) {
        Node* n = node(N_UPDATE, at);
        n->op = is(K_INC) ? OP_INC : OP_DEC;
        n->fl = NF_PREFIX;
        next();
        n->a = unary();
        if (!isPlace(n->a)) fail("this cannot be changed");
        return n;
    }
    if (isWord(W_await) && fn->flags & (FN_ASYNC | FN_MODULE)) {
        next();
        Node* n = node(N_AWAIT, at);
        n->a = unary();
        if (!(fn->flags & FN_ASYNC)) fn->flags |= FN_ASYNC; // a module that waits
        return n;
    }
    Node* n = postfix(primary(), true);
    if ((is(K_INC) || is(K_DEC)) && !newLine) {
        if (!isPlace(n)) { fail("this cannot be changed"); return n; }
        Node* u = node(N_UPDATE, pos);
        u->op = is(K_INC) ? OP_INC : OP_DEC;
        u->a = n;
        next();
        return u;
    }
    return n;
}
Node* Parser::binary(int least) {
    DEEPER();
    Node* left = unary();
    while (!failed) {
        int level, op;
        if (is(K_BINARY)) { level = static_cast<int>(num) / 256; op = static_cast<int>(num) % 256; }
        else if (isWord(W_in) && !noIn) { level = 7; op = OP_IN; }
        else if (isWord(W_instanceof)) { level = 7; op = OP_INSTANCEOF; }
        else break;
        if (level < least) break;
        if (left->t == N_FUNC && left->fn && left->fn->flags & FN_ARROW && !(left->fl & NF_PAREN)) { fail("unexpected operator after an arrow function"); break; }
        uint32_t at = pos;
        next();
        Node* right = binary(op == OP_POW ? level : level + 1);
        Node* n = node(level < 3 ? N_LOGIC : N_BINARY, at);
        n->op = static_cast<uint8_t>(op);
        n->a = left;
        n->b = right;
        left = n;
    }
    return left;
}
void nameIt(Node* value, Str* name) { // const f = () => ...: the function is called f
    if (value->fl & NF_PAREN && value->t != N_FUNC && value->t != N_CLASS) return;
    if (value->t == N_FUNC && value->fn && !value->fn->name) value->fn->name = name;
    if (value->t == N_CLASS && !value->s) { value->d = nullptr; value->s = name; value->op = 1; if (value->c) value->c->fn->name = name; } // 1: not a name inside the class
}
Node* Parser::assign() {
    DEEPER();
    uint32_t at = pos;
    if (isWord(W_yield) && fn->flags & FN_GENERATOR) {
        next();
        Node* n = node(N_YIELD, at);
        if (!newLine) {
            if (is(K_BINARY) && static_cast<int>(num) % 256 == OP_MUL) { next(); n->fl = NF_DELEGATE; n->a = assign(); }
            else if (!is(K_RPAREN) && !is(K_RBRACK) && !is(K_RBRACE) && !is(K_COMMA) && !is(K_SEMI) && !is(K_COLON) && !is(K_END) && !isWord(W_in) && !isWord(W_of)) n->a = assign();
        }
        return n;
    }
    Node* left = binary(1);
    if (is(K_QUEST)) {
        next();
        Node* n = node(N_COND, at);
        n->a = left;
        bool was = noIn;
        noIn = false;
        n->b = assign();
        noIn = was;
        need(K_COLON, ": was expected");
        n->c = assign();
        return n;
    }
    if (is(K_ASSIGN)) {
        if (!isPlace(left) && !((left->t == N_ARRAY || left->t == N_OBJECT) && checkPattern(left, false))) { fail("this cannot be assigned to"); return left; }
        next();
        Node* n = node(N_ASSIGN, at);
        n->a = left;
        n->b = assign();
        if (left->t == N_IDENT) nameIt(n->b, left->s);
        return n;
    }
    if (is(K_ASSIGNOP) || is(K_LOGASSIGN)) {
        if (!isPlace(left)) { fail("this cannot be assigned to"); return left; }
        Node* n = node(N_ASSIGN, at);
        n->op = static_cast<uint8_t>(static_cast<int>(num) % 256);
        next();
        n->a = left;
        n->b = assign();
        if (left->t == N_IDENT && n->op >= OP_JTKEEP && n->op <= OP_JNNKEEP) nameIt(n->b, left->s);
        return n;
    }
    return left;
}
Node* Parser::expression() {
    uint32_t at = pos;
    Node* n = assign();
    if (!is(K_COMMA)) return n;
    Node* s = node(N_SEQ, at);
    s->a = n;
    while (take(K_COMMA)) { n->next = assign(); n = n->next; }
    return s;
}

// ---------------------------------------------------------------------------
// Functions and classes
// ---------------------------------------------------------------------------
Node* Parser::target() {
    if (is(K_LBRACK) || is(K_LBRACE)) {
        Node* n = is(K_LBRACK) ? array() : object();
        if (!failed && !checkPattern(n, true)) fail("invalid pattern");
        return n;
    }
    return ident();
}
Node* Parser::targetWithDefault() {
    Node* n = target();
    if (!is(K_ASSIGN)) return n;
    Node* d = node(N_ASSIGN, pos);
    next();
    d->a = n;
    d->b = assign();
    if (n->t == N_IDENT) nameIt(d->b, n->s);
    return d;
}
void Parser::functionBody(Fn* f) {
    if (!is(K_LBRACE)) { fail("{ was expected"); return; }
    next();
    f->body = statements(K_RBRACE);
    f->to = static_cast<uint32_t>(t - src->text);
}
void Parser::declared(Node* n) { // its name belongs to what is around it, where it can be given to something else
    n->fl |= NF_DECL;
    if (!n->fn) return;
    n->fn->ownName = false;
    if (!n->fn->name) fail("a function needs a name here");
}
Node* Parser::function(uint32_t at, uint16_t flags, Str* called) { // from after `function`, or at the ( of a method
    DEEPER();
    Node* n = node(N_FUNC, at);
    Fn* f = n->fn = arena.make<Fn>();
    if (!f) { if (!failed) fail("out of memory"); return node(N_NULL, at); }
    if (is(K_BINARY) && static_cast<int>(num) % 256 == OP_MUL) { next(); flags |= FN_GENERATOR; }
    f->up = fn;
    f->flags = static_cast<uint16_t>(flags | (fn->flags & FN_STRICT));
    f->from = at;
    f->name = called;
    if (!is(K_LPAREN)) {
        if (tok != K_NAME || (kw && kw <= RESERVED)) { fail("a function name was expected"); return n; }
        f->name = str;
        f->ownName = true;
        next();
    }
    Fn* was = fn;
    bool in = noIn;
    noIn = false;
    fn = f;
    need(K_LPAREN, "( was expected");
    f->simple = true;
    Node** to = &f->params;
    while (!is(K_RPAREN) && !failed) {
        Node* p;
        if (is(K_DOTS)) { p = node(N_SPREAD, pos); next(); p->a = target(); if (!is(K_RPAREN)) fail("nothing may follow the rest parameter"); }
        else p = targetWithDefault();
        if (p->t != N_IDENT) f->simple = false;
        *to = p; to = &p->next;
        if (!is(K_RPAREN)) need(K_COMMA, ") was expected");
    }
    need(K_RPAREN, ") was expected");
    functionBody(f);
    // The token after the body is read as the outer function would.
    fn = was;
    noIn = in;
    next();
    return n;
}
Node* Parser::classTail(uint32_t at, Str* called) {
    DEEPER();
    // a: superclass, b: elements (N_FIELD), c: constructor, d: function that sets the fields; sc->...: see the compiler
    Node* n = node(N_CLASS, at);
    n->s = called;
    uint16_t strict = fn->flags;
    fn->flags |= FN_STRICT;
    if (takeWord(W_extends)) n->a = postfix(primary(), true);
    if (!is(K_LBRACE)) { fail("{ was expected"); return n; }
    bool was = inClass, in = noIn;
    inClass = true;
    noIn = false;
    next();
    Node** to = &n->b;
    while (!is(K_RBRACE) && !failed) {
        if (take(K_SEMI)) continue;
        uint32_t from = pos;
        Node* e = node(N_FIELD, from); // a: name, b: value or function
        uint16_t flags = FN_METHOD;
        auto isPlain = [&]() { return is(K_LPAREN) || is(K_ASSIGN) || is(K_SEMI) || is(K_RBRACE); };
        Mark m = mark();
        if (isWord(W_static)) {
            next();
            if (isPlain()) back(m);
            else e->fl |= NF_STATIC;
            if (e->fl && is(K_LBRACE)) { // static { ... }
                Node* k = node(N_FUNC, from);
                Fn* f = k->fn = arena.make<Fn>();
                if (!f) { fail("out of memory"); break; }
                f->up = fn; f->flags = FN_METHOD | FN_STRICT; f->from = from; f->simple = true;
                Fn* outer = fn;
                fn = f;
                functionBody(f);
                fn = outer;
                next();
                e->fl |= NF_STATICBLOCK;
                e->b = k;
                *to = e; to = &e->next;
                continue;
            }
        }
        m = mark();
        uint8_t w = tok == K_NAME && !escaped ? kw : 0;
        if (w == W_async || w == W_get || w == W_set) {
            next();
            if (isPlain() || ((w == W_async || !is(K_LBRACK)) && newLine && !is(K_PRIVATE) && w == W_async)) back(m);
            else if (w == W_async) flags |= FN_ASYNC;
            else e->fl |= w == W_get ? NF_GET : NF_SET;
        }
        bool star = false;
        if (is(K_BINARY) && static_cast<int>(num) % 256 == OP_MUL) { next(); star = true; flags |= FN_GENERATOR; }
        e->a = propertyName(&e->fl);
        if (is(K_LPAREN)) {
            Str* s = e->fl & NF_COMPUTED || (e->a->t != N_STRING && e->a->t != N_PRIVATE) ? nullptr : e->a->s;
            bool constructs = !(e->fl & (NF_STATIC | NF_COMPUTED | NF_GET | NF_SET)) && e->a->t == N_STRING && s && s->n == 11 && !(s->a & S_WIDE) && memcmp(s->narrow(), "constructor", 11) == 0;
            if (constructs) flags = static_cast<uint16_t>(FN_METHOD | FN_CLASS | (n->a ? FN_DERIVED : 0));
            Node* f = function(from, flags, constructs ? called : s);
            if (constructs) { n->c = f; continue; }
            e->b = f;
            e->fl |= NF_METHOD;
        } else {
            if (star || flags & FN_ASYNC || e->fl & (NF_GET | NF_SET)) { fail("( was expected"); break; }
            if (is(K_ASSIGN)) {
                // The value is computed later, inside the function that sets the fields: `yield` and `await` do not reach out.
                Fn* f = arena.make<Fn>();
                if (!f) { fail("out of memory"); break; }
                f->flags = FN_STRICT | FN_METHOD;
                f->up = fn;
                Fn* outer = fn;
                fn = f;
                next();
                e->b = assign();
                fn = outer;
                if (!(e->fl & NF_COMPUTED) && (e->a->t == N_STRING || e->a->t == N_PRIVATE)) nameIt(e->b, e->a->s);
            }
            semicolon();
        }
        *to = e; to = &e->next;
    }
    fn->flags = strict;
    n->num = 0;
    n->s = called;
    n->fl = 0;
    Node* range = node(N_NUMBER, at); // where the text of the class ends, for toString
    range->num = static_cast<double>(t - src->text);
    n->d = nullptr;
    range->next = nullptr;
    if (!n->c) { // the usual constructor
        Node* k = node(N_FUNC, at);
        Fn* f = k->fn = arena.make<Fn>();
        if (!f) { fail("out of memory"); return n; }
        f->up = fn; f->flags = static_cast<uint16_t>(FN_METHOD | FN_CLASS | FN_STRICT | (n->a ? FN_DERIVED : 0)); f->simple = !n->a; f->name = called;
        if (n->a) {
            Node *rest = node(N_SPREAD, at), *id = node(N_IDENT, at), *call = node(N_CALL, at), *give = node(N_SPREAD, at), *id2 = node(N_IDENT, at), *st = node(N_EXPR, at);
            id->s = id2->s = jsAtom(vm, "args");
            rest->a = id; give->a = id2;
            call->a = node(N_SUPER, at); call->b = give;
            st->a = call;
            f->params = rest;
            f->body = st;
        }
        n->c = k;
    }
    if (n->c->fn) { n->c->fn->from = at; n->c->fn->to = static_cast<uint32_t>(range->num); }
    inClass = was;
    noIn = in;
    need(K_RBRACE, "} was expected");
    return n;
}

// ---------------------------------------------------------------------------
// Statements
// ---------------------------------------------------------------------------
Node* Parser::statements(uint8_t until) { // leaves the closing token as the current one
    Node *first = nullptr, **to = &first;
    bool start = true;
    while (!is(until) && !failed) {
        if (is(K_END)) { fail("the text ends too early: } is missing"); break; }
        if (start) { // "use strict"
            if (is(K_STRING)) { const char* q = src->text + pos; if (end - q > 11 && memcmp(q + 1, "use strict", 10) == 0 && q[11] == q[0]) fn->flags |= FN_STRICT; }
            else start = false;
        }
        Node* s = statement();
        *to = s;
        while (s->next) s = s->next;
        to = &s->next;
    }
    return first;
}
Node* Parser::block() {
    Node* n = node(N_BLOCK, pos);
    need(K_LBRACE, "{ was expected");
    n->a = statements(K_RBRACE);
    need(K_RBRACE, "} was expected");
    return n;
}
Node* Parser::variables(VarKind kind, bool inFor) {
    Node* n = node(N_VAR, pos);
    n->op = kind;
    Node** to = &n->a;
    do {
        Node* d = node(N_DECL, pos); // a: target, b: value
        d->a = target();
        if (is(K_ASSIGN)) { next(); d->b = assign(); if (d->a->t == N_IDENT) nameIt(d->b, d->a->s); }
        else if (!inFor && (kind == V_CONST || d->a->t != N_IDENT)) fail("a value was expected");
        *to = d; to = &d->next;
    } while (take(K_COMMA) && !failed);
    return n;
}
bool Parser::isLet() { // `let` starts a declaration unless it is used as a name
    if (!isWord(W_let)) return false;
    Mark m = mark();
    next();
    bool yes = is(K_LBRACK) || is(K_LBRACE) || (tok == K_NAME && (isName() || kw == W_yield || kw == W_await || kw == W_let) && kw != W_in && kw != W_instanceof && kw != W_of) || (kw == W_of && tok == K_NAME);
    back(m);
    return yes;
}
Node* Parser::forStatement() {
    uint32_t at = pos;
    next();
    Node* n = node(N_FOR, at); // a: start, b: condition, c: step, d: body
    if (isWord(W_await)) { if (!(fn->flags & FN_ASYNC)) fail("for await works only in async functions"); next(); n->fl = NF_AWAIT; }
    need(K_LPAREN, "( was expected");
    Node* first = nullptr;
    noIn = true;
    if (is(K_SEMI)) {}
    else if (isWord(W_var)) { next(); first = variables(V_VAR, true); }
    else if (isWord(W_const)) { next(); first = variables(V_CONST, true); }
    else if (isLet()) { next(); first = variables(V_LET, true); }
    else first = expression();
    noIn = false;
    if (first && (isWord(W_of) || isWord(W_in))) {
        bool of_ = kw == W_of;
        n->t = of_ ? N_FOROF : N_FORIN; // a: target or N_VAR, b: what to go through, d: body
        if (first->t == N_VAR ? first->a->next || (first->a->b && of_) : !isPlace(first) && !checkPattern(first, false)) fail("invalid left side in a for loop");
        next();
        n->a = first;
        n->b = of_ ? assign() : expression();
    } else {
        if (first && first->t == N_VAR) for (Node* d = first->a; d; d = d->next) if (!d->b && (first->op == V_CONST || d->a->t != N_IDENT)) fail("a value was expected");
        n->a = first;
        need(K_SEMI, "; was expected");
        if (!is(K_SEMI)) n->b = expression();
        need(K_SEMI, "; was expected");
        if (!is(K_RPAREN)) n->c = expression();
    }
    need(K_RPAREN, ") was expected");
    n->d = statement();
    return n;
}
Node* Parser::tryStatement() {
    Node* n = node(N_TRY, pos); // a: block, b: catch target, c: catch block, d: finally
    next();
    n->a = block();
    if (takeWord(W_catch)) {
        if (take(K_LPAREN)) { n->b = target(); need(K_RPAREN, ") was expected"); }
        n->c = block();
    }
    if (takeWord(W_finally)) n->d = block();
    if (!n->c && !n->d) fail("catch or finally was expected");
    return n;
}
Node* Parser::switchStatement() {
    Node* n = node(N_SWITCH, pos);
    next();
    need(K_LPAREN, "( was expected");
    n->a = expression();
    need(K_RPAREN, ") was expected");
    need(K_LBRACE, "{ was expected");
    Node** to = &n->b;
    while (!is(K_RBRACE) && !failed) {
        Node* c = node(N_CASE, pos); // a: value or null for default, b: statements
        if (takeWord(W_case)) c->a = expression();
        else if (!takeWord(W_default)) { fail("case was expected"); break; }
        need(K_COLON, ": was expected");
        Node** st = &c->b;
        while (!is(K_RBRACE) && !isWord(W_case) && !isWord(W_default) && !failed) { Node* s = statement(); *st = s; while (s->next) s = s->next; st = &s->next; }
        *to = c; to = &c->next;
    }
    need(K_RBRACE, "} was expected");
    return n;
}
Node* Parser::importStatement() {
    // N_IMPORT: s = the module, a = list of N_PROP (s = name there, a = N_IDENT here; fl NF_DELEGATE: all of it)
    Node* n = node(N_IMPORT, pos);
    next();
    if (!(fn->flags & FN_MODULE)) { fail("import works only in modules"); return n; }
    Node** to = &n->a;
    if (!is(K_STRING)) {
        if (isName()) { Node* p = node(N_PROP, pos); p->s = jsAtom(vm, "default"); p->a = ident(); *to = p; to = &p->next; if (!isWord(W_from)) need(K_COMMA, "from was expected"); }
        if (is(K_BINARY) && static_cast<int>(num) % 256 == OP_MUL) {
            next();
            if (!takeWord(W_as)) fail("as was expected");
            Node* p = node(N_PROP, pos); p->fl = NF_DELEGATE; p->a = ident(); *to = p; to = &p->next;
        } else if (is(K_LBRACE)) {
            next();
            while (!is(K_RBRACE) && !failed) {
                Node* p = node(N_PROP, pos);
                if (tok != K_NAME && tok != K_STRING) { fail("a name was expected"); break; }
                p->s = jsAtom(vm, str);
                Mark m = mark();
                next();
                if (takeWord(W_as)) p->a = ident(); else { back(m); p->a = ident(); }
                *to = p; to = &p->next;
                if (!is(K_RBRACE)) need(K_COMMA, "} was expected");
            }
            need(K_RBRACE, "} was expected");
        }
        if (!takeWord(W_from)) fail("from was expected");
    }
    if (!is(K_STRING)) { fail("the address of a module was expected"); return n; }
    n->s = jsAtom(vm, str);
    next();
    if (isWord(W_with)) { next(); object(); }
    semicolon();
    return n;
}
Node* Parser::exportStatement() {
    // N_EXPORT: a = declaration or default value; b = list of N_PROP (s = name outside, a = N_IDENT inside); s = the module it comes from
    Node* n = node(N_EXPORT, pos);
    next();
    if (!(fn->flags & FN_MODULE)) { fail("export works only in modules"); return n; }
    if (takeWord(W_default)) {
        n->fl = NF_DEFAULT;
        uint32_t at = pos;
        Str* def = jsAtom(vm, "default");
        bool async = false;
        if (isWord(W_async)) { Mark m = mark(); next(); if (isWord(W_function) && !newLine) async = true; else back(m); }
        if (isWord(W_function)) { next(); n->a = function(at, async ? FN_ASYNC : 0, nullptr); if (n->a->fn && n->a->fn->ownName) declared(n->a); else if (n->a->fn && !n->a->fn->name) n->a->fn->name = def; }
        else if (isWord(W_class)) { next(); Str* s = isName() ? bindingName() : nullptr; n->a = classTail(at, s); if (s) n->a->fl |= NF_DECL; else nameIt(n->a, def); }
        else { n->a = assign(); nameIt(n->a, def); semicolon(); }
        return n;
    }
    if (is(K_BINARY) && static_cast<int>(num) % 256 == OP_MUL) {
        next();
        n->fl = NF_DELEGATE;
        if (takeWord(W_as)) { Node* p = node(N_PROP, pos); p->s = jsAtom(vm, str); next(); n->b = p; }
        if (!takeWord(W_from) || !is(K_STRING)) { fail("from was expected"); return n; }
        n->s = jsAtom(vm, str);
        next();
        semicolon();
        return n;
    }
    if (is(K_LBRACE)) {
        next();
        Node** to = &n->b;
        while (!is(K_RBRACE) && !failed) {
            Node* p = node(N_PROP, pos);
            if (tok != K_NAME && tok != K_STRING) { fail("a name was expected"); break; }
            p->a = node(N_IDENT, pos);
            p->a->s = p->s = jsAtom(vm, str);
            next();
            if (takeWord(W_as)) { p->s = jsAtom(vm, str); next(); }
            *to = p; to = &p->next;
            if (!is(K_RBRACE)) need(K_COMMA, "} was expected");
        }
        need(K_RBRACE, "} was expected");
        if (takeWord(W_from)) { if (!is(K_STRING)) { fail("the address of a module was expected"); return n; } n->s = jsAtom(vm, str); next(); }
        semicolon();
        return n;
    }
    n->a = statement();
    return n;
}
Node* Parser::statement() {
    DEEPER();
    uint32_t at = pos;
    Node* n;
    if (is(K_LBRACE)) return block();
    if (is(K_SEMI)) { next(); return node(N_EMPTY, at); }
    if (tok == K_NAME && !escaped) switch (kw) {
        case W_var: next(); n = variables(V_VAR, false); semicolon(); return n;
        case W_const: next(); n = variables(V_CONST, false); semicolon(); return n;
        case W_let: if (!isLet()) break; next(); n = variables(V_LET, false); semicolon(); return n;
        case W_function: next(); n = function(at, 0, nullptr); declared(n); return n;
        case W_async: {
            Mark m = mark();
            next();
            if (isWord(W_function) && !newLine) { next(); n = function(at, FN_ASYNC, nullptr); declared(n); return n; }
            back(m);
            break;
        }
        case W_class: next(); { Str* s = bindingName(); n = classTail(at, s); n->fl |= NF_DECL; } return n;
        case W_if:
            next();
            n = node(N_IF, at);
            need(K_LPAREN, "( was expected");
            n->a = expression();
            need(K_RPAREN, ") was expected");
            n->b = statement();
            if (takeWord(W_else)) n->c = statement();
            return n;
        case W_for: return forStatement();
        case W_while:
            next();
            n = node(N_WHILE, at);
            need(K_LPAREN, "( was expected");
            n->a = expression();
            need(K_RPAREN, ") was expected");
            n->d = statement();
            return n;
        case W_do:
            next();
            n = node(N_DO, at);
            n->d = statement();
            if (!takeWord(W_while)) fail("while was expected");
            need(K_LPAREN, "( was expected");
            n->a = expression();
            need(K_RPAREN, ") was expected");
            take(K_SEMI);
            return n;
        case W_return:
            next();
            n = node(N_RETURN, at);
            if (fn->flags & (FN_SCRIPT | FN_MODULE | FN_EVAL)) fail("return outside a function");
            if (!is(K_SEMI) && !is(K_RBRACE) && !is(K_END) && !newLine) n->a = expression();
            semicolon();
            return n;
        case W_break: case W_continue:
            n = node(kw == W_break ? N_BREAK : N_CONTINUE, at);
            next();
            if (tok == K_NAME && !newLine && isName()) n->s = bindingName();
            semicolon();
            return n;
        case W_throw:
            next();
            n = node(N_THROW, at);
            if (newLine) fail("unexpected line break after throw");
            n->a = expression();
            semicolon();
            return n;
        case W_try: return tryStatement();
        case W_switch: return switchStatement();
        case W_debugger: next(); semicolon(); return node(N_EMPTY, at);
        case W_with:
            if (fn->flags & FN_STRICT) fail("strict code knows no `with`");
            next();
            n = node(N_WITH, at);
            need(K_LPAREN, "( was expected");
            n->a = expression();
            need(K_RPAREN, ") was expected");
            n->d = statement();
            return n;
        case W_import: { Mark m = mark(); next(); bool call = is(K_LPAREN) || is(K_DOT); back(m); if (call) break; return importStatement(); }
        case W_export: return exportStatement();
        default: break;
    }
    Node* e = expression();
    if (e->t == N_IDENT && !(e->fl & NF_PAREN) && is(K_COLON)) {
        next();
        n = node(N_LABEL, at);
        n->s = e->s;
        n->a = statement();
        return n;
    }
    n = node(N_EXPR, at);
    n->a = e;
    semicolon();
    return n;
}
Fn* Parser::program(uint16_t flags) {
    Fn* f = arena.make<Fn>();
    if (!f) { failed = true; jsThrow(vm, E_RANGE, "out of memory"); return nullptr; }
    f->flags = static_cast<uint16_t>(flags | (flags & FN_MODULE ? FN_STRICT | FN_ASYNC : 0));
    f->simple = true;
    f->to = src->n;
    fn = f;
    t = src->text;
    end = t + src->n;
    if (src->n > 1 && t[0] == '#' && t[1] == '!') while (t < end && *t != '\n') t++;
    next();
    f->body = statements(K_END);
    return failed ? nullptr : f;
}
