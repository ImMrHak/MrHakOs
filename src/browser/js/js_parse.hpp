#ifndef JS_PARSE_HPP
#define JS_PARSE_HPP

#include <js.hpp>

// Between js_parse.cpp (text to tree) and js_compile.cpp (tree to bytecode).
// The tree lives in one block of memory that goes when the script is compiled.
struct JsArena {
    struct Block { Block* next; size_t used, cap; };
    Block* first = nullptr;
    size_t total = 0;
    void* get(size_t n);        // zeroed, or null
    void release();
    template <typename T> T* make() { return static_cast<T*>(get(sizeof(T))); }
};

enum NodeType : uint8_t {
    // Expressions
    N_NUMBER, N_STRING, N_BIGINT, N_TEMPLATE, N_TAGGED, N_REGEX, N_IDENT, N_THIS, N_SUPER, N_NEWTARGET, N_IMPORTMETA, N_IMPORTCALL, N_NULL, N_TRUE, N_FALSE,
    N_ARRAY, N_OBJECT, N_PROP, N_FUNC, N_CLASS, N_UNARY, N_UPDATE, N_BINARY, N_LOGIC, N_ASSIGN, N_COND, N_CALL, N_NEW, N_DOT, N_INDEX, N_CHAIN,
    N_SEQ, N_SPREAD, N_YIELD, N_AWAIT, N_HOLE, N_PRIVATE, N_HASPRIVATE,
    // Statements
    N_EXPR, N_VAR, N_DECL, N_BLOCK, N_IF, N_FOR, N_FORIN, N_FOROF, N_WHILE, N_DO, N_RETURN, N_BREAK, N_CONTINUE, N_THROW, N_TRY, N_SWITCH, N_CASE,
    N_LABEL, N_WITH, N_EMPTY, N_FIELD, N_IMPORT, N_EXPORT
};
enum : uint16_t {
    NF_OPTIONAL = 1,            // N_DOT, N_INDEX, N_CALL: ?.
    NF_COMPUTED = 2, NF_SHORTHAND = 4, NF_GET = 8, NF_SET = 16, NF_METHOD = 32, NF_STATIC = 64, // N_PROP, N_FIELD
    NF_PAREN = 128,             // was in brackets: (a) = 1 is fine, (a, b) => is not (a) => ...
    NF_PREFIX = 256, NF_DELEGATE = 512, NF_AWAIT = 1024, NF_DECL = 2048, NF_COVER = 4096, // NF_COVER: {a = 1}, only good as a pattern
    NF_DEFAULT = 8192, NF_STATICBLOCK = 16384
};
enum VarKind : uint8_t { V_VAR, V_PARAM, V_FUNCTION, V_LET, V_CONST, V_CLASS, V_CATCH, V_IMPORT, V_HIDDEN, V_SELF };

struct Fn;
struct Scope;
struct Node {
    uint8_t t, op;              // op: an Op, or a VarKind for N_VAR
    uint16_t fl;
    uint32_t pos;
    Node *a, *b, *c, *d, *next;
    union { double num; Str* s; Fn* fn; };
    Scope* sc;
};
struct Fn {
    Node *params, *body;        // body: statements, or one expression with `expression`
    Str* name;
    Scope* scope;
    Fn* up;
    uint16_t flags;
    bool expression, simple, ownName;  // simple: only names as parameters; ownName: the name is visible inside
    uint32_t from, to;
};
struct Variable { Str* name; VarKind kind; bool captured, ready; uint16_t slot; Variable *next, *chain; Node* from; }; // ready: surely initialized from here on
struct Scope {
    Scope* up;
    Fn* fn;
    Variable *first, *last;
    Variable** table;           // by name, once there are many
    int count, buckets;
    uint16_t slots, base;       // slots: captured variables, kept in an Env
    bool isFunction, isGlobal, isSwitch, isWith; // isWith: its only variable holds the object
    Node* klass;                // of a class: where its #private names are
    uint32_t id;
};

struct Parser {
    Vm& vm;
    JsArena& arena;
    Source* src;
    const char *t, *end;
    // The current token
    uint8_t tok, kw;
    bool newLine, escaped;      // a line break before it; written with \u
    uint32_t pos, lastEnd;
    double num;
    Str* str;                   // of names (an atom) and strings; the digits of a BigInt
    Str* raw;                   // of a piece of a template
    bool lastPiece, badPiece;
    Fn* fn;
    bool failed, inClass, noIn;
    int depth;

    void fail(const char* what);
    void next();
    Node* node(NodeType t, uint32_t at);
    Fn* program(uint16_t flags);

  private:
    struct Mark { const char* t; uint8_t tok, kw; bool newLine, escaped; uint32_t pos, lastEnd; double num; Str *str, *raw; };
    Mark mark() const { return {t, tok, kw, newLine, escaped, pos, lastEnd, num, str, raw}; }
    void back(const Mark& m) { t = m.t; tok = m.tok; kw = m.kw; newLine = m.newLine; escaped = m.escaped; pos = m.pos; lastEnd = m.lastEnd; num = m.num; str = m.str; raw = m.raw; }
    bool blanks();
    void name();
    void quoted(char q);
    void number();
    void piece();
    bool escape(Buffer& b, bool inTemplate);
    void regex(Node* n);
    bool is(uint8_t p) const { return tok == p; }
    bool isWord(uint8_t k) const { return kw == k && !escaped; }
    bool take(uint8_t p) { if (tok != p) return false; next(); return true; }
    bool takeWord(uint8_t k) { if (!isWord(k)) return false; next(); return true; }
    void need(uint8_t p, const char* what) { if (tok != p) fail(what); else next(); }
    void semicolon();
    bool isName() const;
    Str* bindingName();
    Node* ident();
    Node* target();             // a name or pattern being declared
    Node* targetWithDefault();
    Node* primary();
    Node* paren(uint32_t at);
    Node* array();
    Node* object();
    Node* propertyName(uint16_t* fl);
    Node* templ();
    Node* arguments();
    Node* postfix(Node* n, bool calls);
    Node* newExpression();
    Node* unary();
    Node* binary(int least);
    Node* assign();
    Node* expression();
    Node* function(uint32_t at, uint16_t flags, Str* name);
    void declared(Node* n);
    void functionBody(Fn* f);
    Node* arrow(Node* params, uint32_t at, uint16_t flags);
    Node* classTail(uint32_t at, Str* name);
    bool checkPattern(Node* n, bool declares);
    Node* statement();
    Node* statements(uint8_t until);
    Node* block();
    Node* variables(VarKind kind, bool inFor);
    Node* forStatement();
    Node* tryStatement();
    Node* switchStatement();
    Node* importStatement();
    Node* exportStatement();
    bool isLet();
};

#endif
