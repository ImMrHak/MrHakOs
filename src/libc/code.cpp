#include <ui.hpp>
#include <stick.hpp>
#include <desktop.hpp>
#include <filesystem.hpp>
#include <interrupts.hpp>
#include <string.hpp>
#include <text.hpp>
#include <users.hpp>

// MrHakEditor: writes programs. Files in tabs, the folders beside them, colours for the
// parts of a language, words to complete, and a button that runs what is written.
//
// The text of a file is one piece of memory. Where its lines begin, and in what state
// each of them does (inside a comment, for example), is kept beside it and worked out
// again from the line that changed, only as far as somebody looks.

bool keyCtrl();                         // interrupts.cpp
bool keyShift();

namespace ui {

// ---------------------------------------------------------------------------
// Languages
// ---------------------------------------------------------------------------
enum { L_HASHPRE = 1, L_TRIPLE = 2, L_TICK = 4, L_TAGS = 8, L_NOCASE = 16, L_LIFE = 32, L_COLON = 64, L_TABS = 128, L_KEYS = 256, L_DOLLAR = 512 };
// L_HASHPRE: #include and the like; L_TRIPLE: """ over several lines; L_TICK: the same with `; L_TAGS: <a b="c">;
// L_LIFE: 'a is no letter in quotes; L_COLON: a colon at the end begins a block; L_TABS: indented with tabs; L_KEYS: a word before : or = is a name.
struct Lang { const char *name, *ends, *words, *types, *line, *open, *close; int flags, step; };
#define C_WORDS " if else for while do switch case default break continue return goto sizeof typedef struct union enum static extern const volatile inline register restrict NULL true false "
#define C_TYPES " void char short int long float double signed unsigned bool size_t ssize_t int8_t int16_t int32_t int64_t uint8_t uint16_t uint32_t uint64_t uintptr_t intptr_t FILE "
#define JS_WORDS " if else for while do switch case default break continue return function var let const new delete typeof instanceof in of class extends super this import export from as async await yield try catch finally throw null undefined true false void static get set interface type enum implements private public protected readonly declare namespace "
static const Lang LANG[] = {
    {"Text", " .txt .log ", "", "", nullptr, nullptr, nullptr, 0, 4},
    {"C", " .c .h ", C_WORDS, C_TYPES, "//", "/*", "*/", L_HASHPRE, 4},
    {"C++", " .cpp .hpp .cc .hh .cxx .hxx .ino ", C_WORDS "class public private protected virtual override final namespace using template typename new delete this operator friend explicit constexpr noexcept try catch throw nullptr auto decltype static_cast reinterpret_cast const_cast dynamic_cast mutable export concept requires co_await co_return ", C_TYPES "string vector map set pair array unique_ptr shared_ptr optional string_view wchar_t char32_t ", "//", "/*", "*/", L_HASHPRE, 4},
    {"Java", " .java ", " abstract assert break case catch class const continue default do else enum extends final finally for goto if implements import instanceof interface native new package private protected public return static strictfp super switch synchronized this throw throws transient try volatile while true false null var record sealed permits yield ", " void boolean byte char short int long float double String Object Integer Long Double Boolean Character List ArrayList Map HashMap Set HashSet Scanner System Math Exception ", "//", "/*", "*/", 0, 4},
    {"Python", " .py .pyw ", " and as assert async await break class continue def del elif else except finally for from global if import in is lambda nonlocal not or pass raise return try while with yield match case True False None self ", " int float str bool list dict set tuple bytes object range print len open input enumerate zip map filter sorted sum min max abs super type isinstance Exception ValueError KeyError TypeError ", "#", nullptr, nullptr, L_TRIPLE | L_COLON, 4},
    {"JavaScript", " .js .mjs .cjs .jsx ", JS_WORDS, " console document window Array Object String Number Boolean Map Set Promise Math JSON Date RegExp Error Symbol ", "//", "/*", "*/", L_TICK, 2},
    {"TypeScript", " .ts .tsx ", JS_WORDS, " string number boolean any unknown never object console Array Object Map Set Promise Math JSON Date Record Partial ", "//", "/*", "*/", L_TICK, 2},
    {"Rust", " .rs ", " as async await break const continue crate dyn else enum extern false fn for if impl in let loop match mod move mut pub ref return self Self static struct super trait true type unsafe use where while ", " i8 i16 i32 i64 i128 isize u8 u16 u32 u64 u128 usize f32 f64 bool char str String Vec Option Some None Result Ok Err Box Rc Arc HashMap println print format vec panic ", "//", "/*", "*/", L_LIFE, 4},
    {"Go", " .go ", " break case chan const continue default defer else fallthrough for func go goto if import interface map package range return select struct switch type var true false nil iota ", " bool byte complex64 complex128 error float32 float64 int int8 int16 int32 int64 rune string uint uint8 uint16 uint32 uint64 uintptr any make len cap append new panic recover fmt ", "//", "/*", "*/", L_TICK | L_TABS, 4},
    {"C#", " .cs ", " abstract as async await base break case catch checked class const continue default delegate do else enum event explicit extern false finally fixed for foreach if implicit in interface internal is lock namespace new null operator out override params private protected public readonly record ref return sealed sizeof static struct switch this throw true try typeof unsafe using var virtual volatile while yield get set ", " bool byte char decimal double float int long object sbyte short string uint ulong ushort void Console List Dictionary Task ", "//", "/*", "*/", L_HASHPRE, 4},
    {"Kotlin", " .kt .kts ", " as break by class companion constructor continue data do else enum false for fun if import in init interface is lateinit null object open operator override package private protected public return sealed super suspend this throw true try typealias val var when while ", " Any Boolean Byte Char Double Float Int Long Short String Unit List Map Set Array println ", "//", "/*", "*/", L_TRIPLE, 4},
    {"PHP", " .php ", " abstract and array as break case catch class clone const continue declare default do echo else elseif empty extends final finally fn for foreach function global if implements include instanceof interface isset namespace new null or private protected public require return static switch throw trait true try use var while yield false ", " int float string bool void mixed iterable object ", "//", "/*", "*/", L_DOLLAR, 4},
    {"Ruby", " .rb ", " alias and begin break case class def defined do else elsif end ensure false for if in module next nil not or redo rescue retry return self super then true undef unless until when while yield require attr_accessor ", " puts print Array Hash String Integer Float Symbol ", "#", nullptr, nullptr, 0, 2},
    {"Lua", " .lua ", " and break do else elseif end false for function goto if in local nil not or repeat return then true until while ", " print pairs ipairs string table math io os require type tostring tonumber ", "--", "--[[", "]]", 0, 2},
    {"Shell", " .sh .bash .profile .bashrc .ash ", " if then else elif fi for while until do done case esac in function return break continue local export readonly exit set unset shift trap source eval exec ", " echo printf read cd ls cat grep sed awk test cp mv rm mkdir chmod sudo pkg ", "#", nullptr, nullptr, L_DOLLAR, 4},
    {"Assembly", " .asm .s .nasm ", " mov add sub mul imul div idiv inc dec and or xor not neg shl shr sar rol ror push pop call ret jmp je jne jz jnz jg jge jl jle ja jae jb jbe jc jnc cmp test lea nop int syscall iret hlt cli sti in out rep movsb stosb loop section segment global extern db dw dd dq resb resw resd resq equ times bits org default rel align ", " al ah ax eax rax bl bh bx ebx rbx cl ch cx ecx rcx dl dh dx edx rdx si esi rsi di edi rdi sp esp rsp bp ebp rbp r8 r9 r10 r11 r12 r13 r14 r15 cs ds es fs gs ss byte word dword qword ", ";", nullptr, nullptr, L_NOCASE, 4},
    {"HTML", " .html .htm .xml .svg .xhtml ", "", "", nullptr, "<!--", "-->", L_TAGS, 2},
    {"CSS", " .css .scss ", " important inherit initial unset none auto flex grid block inline absolute relative fixed sticky solid center ", "", nullptr, "/*", "*/", L_KEYS, 2},
    {"JSON", " .json ", " true false null ", "", nullptr, nullptr, nullptr, L_KEYS, 2},
    {"SQL", " .sql ", " select from where insert into values update set delete create table drop alter add index primary key foreign references not null unique default and or in is like between join left right inner outer on group by order having limit offset as distinct union all exists case when then else end begin commit rollback ", " int integer bigint text varchar char real float boolean date timestamp blob count sum avg min max ", "--", "/*", "*/", L_NOCASE, 4},
    {"Settings", " .yml .yaml .toml .ini .conf .cfg ", " true false null yes no on off ", "", "#", nullptr, nullptr, L_KEYS, 2},
    {"Makefile", " .mk ", " include ifeq ifneq ifdef ifndef else endif define endef export ", "", "#", nullptr, nullptr, L_TABS | L_KEYS | L_DOLLAR, 8},
    {"Markdown", " .md ", "", "", nullptr, nullptr, nullptr, L_TICK, 2},
};
enum { LG_TEXT, LG_C, LG_CPP, LG_JAVA, LG_PY, LG_JS, LG_TS, LG_RUST, LG_GO, LG_SH = 14, LG_HTML = 16, LG_MAKE = 21, LANGS = 23 };
static bool among(const char* list, const char* w, size_t n, bool anyCase = false) { // list: " one two "
    if (!n || n > 40) return false;
    for (const char* p = list; *p; p++) if (*p == ' ' && p[1]) {
        size_t i = 0;
        while (i < n && p[1 + i] && (p[1 + i] == w[i] || (anyCase && p[1 + i] == lowerChar(w[i])))) i++;
        if (i == n && p[1 + n] == ' ') return true;
    }
    return false;
}
static int langOf(const char* name) {
    name = FileSystem::baseName(name);
    if (!strcmp(name, "Makefile") || !strcmp(name, "makefile")) return LG_MAKE;
    const char* dot = nullptr;
    for (const char* p = name; *p; p++) if (*p == '.') dot = p;
    if (dot) for (int i = 1; i < LANGS; i++) if (among(LANG[i].ends, dot, strlen(dot), true)) return i;
    return LG_TEXT;
}
bool codeFile(const char* name) { return langOf(name) != LG_TEXT; }

enum Ink : uint8_t { K_TEXT, K_WORD, K_TYPE, K_STRING, K_NUMBER, K_NOTE, K_PRE, K_CALL, K_SIGN, KS };
static uint32_t inkOf(int k) {
    static const uint32_t DARK[KS] = {0xD6D7D5, 0x7FB4E3, 0x63BFA5, 0xD8B072, 0xE08E79, 0x7C8486, 0xC890CC, 0xE2D7A6, 0xA9AEAF};
    static const uint32_t LIGHT[KS] = {0x26292A, 0x1D5FA6, 0x14735A, 0x8F5A00, 0xB2432A, 0x7B8280, 0x8A3D96, 0x6A5714, 0x55595A};
    return (g_dark ? DARK : LIGHT)[k];
}
static bool wordy(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || static_cast<uint8_t>(c) >= 0x80; }
static bool digit(char c) { return c >= '0' && c <= '9'; }

// Colours one line, and tells in what state the next one begins. out may be null.
enum State : uint8_t { IN_CODE, IN_NOTE, IN_TRIPLE, IN_TRIPLE1, IN_TICK, IN_TAG };
static uint8_t colourLine(const Lang& l, const char* s, size_t n, uint8_t state, uint8_t* out, size_t room) {
    auto put = [&](size_t from, size_t to, uint8_t k) { if (out) for (; from < to && from < room; from++) out[from] = k; };
    auto at = [&](size_t i, const char* what) { size_t k = 0; if (!what) return false; for (; what[k]; k++) if (i + k >= n || s[i + k] != what[k]) return false; return true; };
    size_t i = 0;
    bool first = true;                  // nothing but spaces so far
    if (&l == &LANG[LANGS - 1] && state == IN_CODE && n && (s[0] == '#' || s[0] == '>')) { put(0, n, s[0] == '#' ? K_WORD : K_NOTE); return state; }
    while (i < n) {
        size_t from = i;
        if (state == IN_NOTE) {
            size_t k = strlen(l.close);
            while (i < n && !at(i, l.close)) i++;
            if (i < n) { i += k; state = IN_CODE; }
            put(from, i, K_NOTE);
            continue;
        }
        if (state == IN_TRIPLE || state == IN_TRIPLE1 || state == IN_TICK) {
            const char* end = state == IN_TICK ? "`" : state == IN_TRIPLE ? "\"\"\"" : "'''";
            while (i < n && !at(i, end)) i += s[i] == '\\' && i + 1 < n ? 2 : 1;
            if (i < n) { i += strlen(end); state = IN_CODE; }
            put(from, i, K_STRING);
            continue;
        }
        char c = s[i];
        if (c == ' ' || c == '\t') { i++; put(from, i, K_TEXT); continue; }
        if (l.open && at(i, l.open)) { i += strlen(l.open); put(from, i, K_NOTE); state = IN_NOTE; continue; }
        if (l.line && at(i, l.line) && !(l.flags & L_DOLLAR && i && wordy(s[i - 1]))) { put(i, n, K_NOTE); return state; }
        if (l.flags & L_HASHPRE && first && c == '#') {
            i++;
            while (i < n && s[i] == ' ') i++;
            while (i < n && wordy(s[i])) i++;
            put(from, i, K_PRE);
            size_t k = i;
            while (k < n && s[k] == ' ') k++;
            if (k < n && s[k] == '<') { while (i < n && s[i] != '>') i++; if (i < n) i++; put(k, i, K_STRING); }
            first = false;
            continue;
        }
        first = false;
        if (l.flags & L_TAGS && state != IN_TAG) {
            if (c == '<') { i++; if (i < n && (s[i] == '/' || s[i] == '!' || s[i] == '?')) i++; while (i < n && (wordy(s[i]) || s[i] == '-' || s[i] == ':')) i++; put(from, i, K_WORD); state = IN_TAG; }
            else if (c == '&') { while (i < n && s[i] != ';' && s[i] != ' ') i++; if (i < n && s[i] == ';') i++; put(from, i, K_NUMBER); }
            else { i++; put(from, i, K_TEXT); }
            continue;
        }
        if (l.flags & L_TRIPLE && (at(i, "\"\"\"") || at(i, "'''"))) { state = c == '"' ? IN_TRIPLE : IN_TRIPLE1; i += 3; put(from, i, K_STRING); continue; }
        if (l.flags & L_TICK && c == '`') { i++; state = IN_TICK; put(from, i, K_STRING); continue; }
        if ((c == '"' || c == '\'') && l.words != LANG[LANGS - 1].words + 1 && &l != &LANG[LANGS - 1] && &l != &LANG[0]) {
            if (c == '\'' && l.flags & L_LIFE && !(i + 2 < n && (s[i + 1] == '\\' || s[i + 2] == '\''))) { i++; while (i < n && wordy(s[i])) i++; put(from, i, K_TYPE); continue; }
            i++;
            while (i < n && s[i] != c) i += s[i] == '\\' && i + 1 < n ? 2 : 1;
            if (i < n) i++;
            size_t k = i;
            while (k < n && s[k] == ' ') k++;
            put(from, i, l.flags & L_KEYS && k < n && s[k] == ':' ? K_WORD : K_STRING);
            continue;
        }
        if (l.flags & L_DOLLAR && c == '$') { i++; if (i < n && (s[i] == '{' || s[i] == '(')) i++; while (i < n && wordy(s[i])) i++; put(from, i, K_TYPE); continue; }
        if (c == '@' && i + 1 < n && wordy(s[i + 1])) { i++; while (i < n && (wordy(s[i]) || s[i] == '.')) i++; put(from, i, K_PRE); continue; }
        if (digit(c) && &l != &LANG[0]) { while (i < n && (wordy(s[i]) || (s[i] == '.' && i + 1 < n && digit(s[i + 1])))) i++; put(from, i, K_NUMBER); continue; }
        if (wordy(c)) {
            while (i < n && (wordy(s[i]) || (l.flags & (L_TAGS | L_KEYS) && s[i] == '-'))) i++;
            size_t k = i;
            while (k < n && s[k] == ' ') k++;
            uint8_t ink = K_TEXT;
            if (state == IN_TAG) ink = K_CALL;
            else if (among(l.words, s + from, i - from, l.flags & L_NOCASE)) ink = K_WORD;
            else if (among(l.types, s + from, i - from, l.flags & L_NOCASE)) ink = K_TYPE;
            else if (l.flags & L_KEYS && k < n && (s[k] == ':' || s[k] == '=')) ink = K_CALL;
            else if (l.words[0] && k == i && i < n && (s[i] == '(' || (s[i] == '!' && l.flags & L_LIFE))) ink = K_CALL;
            put(from, i, ink);
            continue;
        }
        i++;
        if (state == IN_TAG && c == '>') { state = IN_CODE; put(from, i, K_WORD); } else put(from, i, l.words[0] || state == IN_TAG ? K_SIGN : K_TEXT);
    }
    return state;
}

// ---------------------------------------------------------------------------
// Files
// ---------------------------------------------------------------------------
static const int DOCS = 12;
static const uint32_t MOST = 8u << 20, KEPT = 16u << 20; // the largest file; what undoing may hold
struct Step { uint32_t at, removed, added, before; bool joined; char* text; Step* prev; Step* next; }; // text: what went, then what came; joined: goes with the one before
struct Doc {
    char path[1024];                    // empty: has no name yet
    char title[64];
    Buffer text;
    uint32_t* line; uint8_t* state;     // where each line begins, and how
    int lines, room, known;             // known: up to here the states are right
    uint32_t cursor, mark;              // mark: the other end of what is selected
    int want, top, left;                // want: the column that moving up and down keeps to
    int lang, tab; bool tabs, crlf;     // tab: how far one step of indenting goes; tabs: with that character
    Step *last, *undone; uint32_t held; const Step* saved; bool joinNext; // last: the newest change; undone: what can be done again
    bool lost;                          // the saved state cannot be reached any more by undoing
    int64_t seen;                       // when the file was changed last, as far as we know
};
static Doc* g_doc[DOCS];
static int g_docs = 0, g_now = 0;
static char g_root[1024];               // the folder at the side
static char* g_wide[64];                // folders that are unfolded
static int g_wides = 0, g_treeTop = 0;
static uint32_t g_pressMs = 0, g_pressAt = 0; static int g_presses = 0;
enum Ask { ASK_NONE, ASK_FIND, ASK_SWAP, ASK_LINE, ASK_SAVE, ASK_OPEN, ASK_CLOSE };
static Ask g_askFor = ASK_NONE;
static char g_typed[2][256];            // the line at the bottom: what to find, and what to put there
static int g_typedOn = 0; static bool g_typedAll = false;
static int g_closing = -1;
static bool g_side = true, g_grab = false;
static char g_words[8][48]; static int g_wordCount = 0, g_wordPick = 0; // what could be meant

struct Me {                             // files belong to the user, not to the system
    Cred was;
    Me() : was(g_cred) { User u; if (userFind(DEFAULT_USER, &u)) g_cred = {u.uid, u.gid, u.sudoer}; }
    ~Me() { g_cred = was; }
};
static Doc* now() { return g_docs ? g_doc[g_now] : nullptr; }
static bool changed(const Doc& d) { return d.lost || d.last != d.saved; }
static const char* str(const Doc& d) { return d.text.text(); }
static uint32_t size(const Doc& d) { return static_cast<uint32_t>(d.text.len); }

static int lineOf(const Doc& d, uint32_t at) { int lo = 0, hi = d.lines - 1; while (lo < hi) { int m = (lo + hi + 1) / 2; if (d.line[m] <= at) lo = m; else hi = m - 1; } return lo; }
static uint32_t lineEnd(const Doc& d, int l) { return l + 1 < d.lines ? d.line[l + 1] - 1 : size(d); }
static bool cutLines(Doc& d, int from) { // finds the lines again from this one on
    if (from < 0 || !d.lines) from = 0;
    int n = from;
    uint32_t at = from ? d.line[from] : 0;
    for (;;) {
        if (n + 1 >= d.room) {
            int room = d.room ? d.room * 2 : 256;
            uint32_t* a = static_cast<uint32_t*>(kmallocAny(static_cast<size_t>(room) * 4));
            uint8_t* b = static_cast<uint8_t*>(kmallocAny(static_cast<size_t>(room)));
            if (!a || !b) { kfree(a); kfree(b); d.lines = n ? n : d.lines; return false; }
            if (d.line) { memcpy(a, d.line, static_cast<size_t>(d.room) * 4); memcpy(b, d.state, static_cast<size_t>(d.room)); }
            kfree(d.line); kfree(d.state);
            d.line = a; d.state = b; d.room = room;
        }
        d.line[n++] = at;
        const char *e = str(d) + at, *end = str(d) + size(d);
        while (e < end && *e != '\n') e++;
        if (e == end) break;
        at = static_cast<uint32_t>(e - str(d)) + 1;
    }
    d.lines = n;
    if (d.known > from) d.known = from;
    return true;
}
static void learn(Doc& d, int upTo) { // the states of the lines
    if (upTo >= d.lines) upTo = d.lines - 1;
    if (d.known <= 0) { d.state[0] = IN_CODE; d.known = 0; }
    for (; d.known < upTo; d.known++) d.state[d.known + 1] = colourLine(LANG[d.lang], str(d) + d.line[d.known], lineEnd(d, d.known) - d.line[d.known], d.state[d.known], nullptr, 0);
}
static uint32_t nextChar(const Doc& d, uint32_t at) { if (at < size(d)) at++; while (at < size(d) && (str(d)[at] & 0xC0) == 0x80) at++; return at; }
static uint32_t prevChar(const Doc& d, uint32_t at) { if (at) at--; while (at && (str(d)[at] & 0xC0) == 0x80) at--; return at; }
static int columnOf(const Doc& d, uint32_t at) {
    int c = 0;
    for (uint32_t i = d.line[lineOf(d, at)]; i < at; i = nextChar(d, i)) c = str(d)[i] == '\t' ? (c / d.tab + 1) * d.tab : c + 1;
    return c;
}
static uint32_t atColumn(const Doc& d, int l, int want) {
    int c = 0;
    uint32_t i = d.line[l], e = lineEnd(d, l);
    while (i < e) { int next = str(d)[i] == '\t' ? (c / d.tab + 1) * d.tab : c + 1; if (next > want && (next - want > want - c || next == c + 1)) break; c = next; i = nextChar(d, i); }
    return i;
}

// ---------------------------------------------------------------------------
// Changing text. All of it goes through swap(), which can take it back.
// ---------------------------------------------------------------------------
static void dropSteps(Doc& d, Step* s, bool forward) { while (s) { Step* n = forward ? s->next : s->prev; d.held -= s->removed + s->added; kfree(s->text); kfree(s); s = n; } }
static bool raw(Doc& d, uint32_t at, uint32_t removed, const char* add, uint32_t added) {
    const uint32_t was = size(d);
    if (was - removed + added > MOST) { deskSay("This is as large as a file can get here"); return false; }
    if (added > removed) {
        char gap[256];
        memset(gap, 0, sizeof(gap));
        for (uint32_t more = added - removed; more;) { uint32_t k = more < sizeof(gap) ? more : sizeof(gap); if (!d.text.append(gap, k)) { d.text.len = was; deskSay("Not enough memory"); return false; } more -= k; }
    }
    if (!d.text.data) return true;      // nothing in, nothing out
    memmove(d.text.data + at + added, d.text.data + at + removed, was - at - removed);
    memcpy(d.text.data + at, add, added);
    d.text.len = was - removed + added;
    d.text.data[d.text.len] = '\0';
    int l = lineOf(d, at);
    cutLines(d, l);
    return true;
}
static bool swap(Doc& d, uint32_t at, uint32_t removed, const char* add, uint32_t added, bool joined = false) {
    if (!removed && !added) return true;
    dropSteps(d, d.undone, true);
    if (d.undone) { if (d.saved && !d.lost) { bool there = !d.saved; for (Step* s = d.last; s; s = s->prev) if (s == d.saved) there = true; if (!there) d.lost = true; } d.undone = nullptr; }
    // Letters typed one after the other are one step.
    Step* s = d.last;
    if (!joined && d.joinNext && s && s != d.saved && !s->removed && !removed && s->at + s->added == at && added == 1 && s->added < 200 && wordy(*add) == wordy(s->text[s->added - 1]) && *add != '\n') {
        char* t = static_cast<char*>(kmallocAny(s->added + 1));
        if (!t) return false;
        memcpy(t, s->text, s->added);
        t[s->added] = *add;
        if (!raw(d, at, 0, add, 1)) { kfree(t); return false; }
        kfree(s->text);
        s->text = t;
        s->added++;
        d.held++;
        d.cursor = d.mark = at + 1;
        return true;
    }
    s = static_cast<Step*>(kmallocAny(sizeof(Step)));
    char* t = static_cast<char*>(kmallocAny(removed + added + 1));
    if (!s || !t) { kfree(s); kfree(t); deskSay("Not enough memory"); return false; }
    memcpy(t, str(d) + at, removed);
    memcpy(t + removed, add, added);
    const char* from = t + removed;     // add may be part of the text itself
    if (!raw(d, at, removed, from, added)) { kfree(s); kfree(t); return false; }
    *s = {at, removed, added, d.cursor, joined, t, d.last, nullptr};
    if (d.last) d.last->next = s;
    d.last = s;
    d.held += removed + added;
    d.joinNext = true;
    d.cursor = d.mark = at + added;
    if (d.held > KEPT) { // the oldest ones go
        Step* o = s;
        while (o->prev) o = o->prev;
        while (o != s && (d.held > KEPT / 2 || o->joined)) { Step* n = o->next; if (o == d.saved || !d.saved) d.lost = true; d.held -= o->removed + o->added; kfree(o->text); kfree(o); o = n; }
        o->prev = nullptr;
    }
    return true;
}
static void undo(Doc& d) {
    for (Step* s = d.last; s; s = d.last) {
        if (!raw(d, s->at, s->added, s->text, s->removed)) return;
        d.cursor = d.mark = s->before < size(d) ? s->before : size(d);
        d.last = s->prev;
        d.undone = s;
        if (!s->joined) break;
    }
    d.joinNext = false;
}
static void redo(Doc& d) {
    for (Step* s = d.undone; s; s = d.undone) {
        if (!raw(d, s->at, s->removed, s->text + s->removed, s->added)) return;
        d.cursor = d.mark = s->at + s->added;
        d.last = s;
        d.undone = s->next;
        if (!d.undone || !d.undone->joined) break;
    }
    d.joinNext = false;
}
static uint32_t selFrom(const Doc& d) { return d.cursor < d.mark ? d.cursor : d.mark; }
static uint32_t selTo(const Doc& d) { return d.cursor < d.mark ? d.mark : d.cursor; }
static bool type(Doc& d, const char* t, uint32_t n) { uint32_t a = selFrom(d), b = selTo(d); return swap(d, a, b - a, t, n); }

// ---------------------------------------------------------------------------
// Opening and saving
// ---------------------------------------------------------------------------
static void nameIt(Doc& d) {
    copyText(d.title, sizeof(d.title), d.path[0] ? FileSystem::baseName(d.path) : "New file");
    d.lang = langOf(d.path);
    d.known = 0;
    d.tab = LANG[d.lang].step;
    d.tabs = LANG[d.lang].flags & L_TABS;
    for (int l = 0; l < d.lines && l < 400; l++) { // as the file does it
        const char* s = str(d) + d.line[l];
        if (*s == '\t') { d.tabs = true; if (d.tab < 4) d.tab = 4; break; }
        int n = 0;
        while (s[n] == ' ') n++;
        if (n >= 2 && n <= 8 && n % 2 == 0 && s[n] != '*' && s[n] != '\n') { d.tabs = false; d.tab = n; break; }
    }
}
static Doc* newDoc() {
    if (g_docs == DOCS) { deskSay("Close a file first: 12 are open"); return nullptr; }
    Doc* d = static_cast<Doc*>(kmallocAny(sizeof(Doc)));
    if (!d) return nullptr;
    memset(static_cast<void*>(d), 0, sizeof(Doc));
    d->text.limit = MOST + 4096;
    d->tab = 4;
    if (!cutLines(*d, 0)) { kfree(d); return nullptr; }
    g_doc[g_docs] = d;
    g_now = g_docs++;
    g_wordCount = 0;
    return d;
}
static void freeDoc(int i) {
    Doc* d = g_doc[i];
    dropSteps(*d, d->last, false);
    dropSteps(*d, d->undone, true);
    d->text.release();
    kfree(d->line); kfree(d->state); kfree(d);
    for (int k = i; k + 1 < g_docs; k++) g_doc[k] = g_doc[k + 1];
    g_docs--;
    if (g_now > i || g_now >= g_docs) g_now--;
    if (g_now < 0) g_now = 0;
    g_wordCount = 0;
}
static bool isWide(const char* path) { for (int i = 0; i < g_wides; i++) if (!strcmp(g_wide[i], path)) return true; return false; }
static void fold(const char* path) {
    for (int i = 0; i < g_wides; i++) if (!strcmp(g_wide[i], path)) { kfree(g_wide[i]); g_wide[i] = g_wide[--g_wides]; return; }
    if (g_wides == 64) return;
    size_t n = strlen(path) + 1;
    if (char* t = static_cast<char*>(kmalloc(n))) { memcpy(t, path, n); g_wide[g_wides++] = t; }
}
static void parentOf(const char* path, char* out) { copyText(out, 1024, path); char* cut = out; for (char* p = out; *p; p++) if (*p == '/') cut = p; if (cut == out) cut++; *cut = '\0'; }
static bool under(const char* path, const char* dir) { size_t n = strlen(dir); return startsWith(path, dir) && (n == 1 || path[n] == '/' || !path[n]); }
static void rootStart() { if (!g_root[0] || !g_fs.find(g_root)) formatText(g_root, sizeof(g_root), "%s", HOME_DIR); }

void codeOpen(const char* path) {
    Me me;
    char full[1024];
    Node* n = g_fs.find(path);
    if (!n) { deskSay("There is no such file"); return; }
    if (n->dir) { g_fs.pathOf(n, g_root); g_treeTop = 0; return; }
    g_fs.pathOf(n, full);
    for (int i = 0; i < g_docs; i++) if (!strcmp(g_doc[i]->path, full)) { g_now = i; g_wordCount = 0; return; }
    if (!FileSystem::may(n, FileSystem::R)) { deskSay("You may not read this file"); return; }
    if (fileSize(n) > MOST) { deskSay("This file is too large for the editor"); return; }
    Buffer b;
    b.limit = MOST + 4096;
    if (const char* e = g_fs.read(full, b)) { deskSay(e); b.release(); return; }
    for (size_t i = 0; i < b.len && i < 4096; i++) if (!b.data[i]) { deskSay("This is not a text"); b.release(); return; }
    Doc* d = g_docs == 1 && !g_doc[0]->path[0] && !changed(*g_doc[0]) && !g_doc[0]->text.len ? g_doc[0] : newDoc(); // an empty one is used
    if (!d) { b.release(); return; }
    size_t to = 0;
    for (size_t i = 0; i < b.len; i++) if (b.data[i] == '\r' && i + 1 < b.len && b.data[i + 1] == '\n') d->crlf = true; else b.data[to++] = b.data[i]; // put back when saving
    b.len = to;
    if (b.data) b.data[to] = '\0';
    d->text.release();
    d->text = b;
    copyText(d->path, sizeof(d->path), full);
    d->seen = n->mtime;
    d->known = 0;
    cutLines(*d, 0);
    nameIt(*d);
    rootStart();
    if (!under(full, g_root)) parentOf(full, g_root);
}
static void ask(Ask what) {
    g_askFor = what;
    g_typedOn = 0;
    g_typedAll = true;
    g_wordCount = 0;
    Doc* d = now();
    if (what == ASK_LINE) g_typed[0][0] = '\0';
    else if (what == ASK_OPEN) { rootStart(); formatText(g_typed[0], sizeof(g_typed[0]), "%s%s", g_root, g_root[1] ? "/" : ""); g_typedAll = false; }
    else if (what == ASK_SAVE && d) { rootStart(); if (d->path[0]) copyText(g_typed[0], sizeof(g_typed[0]), d->path); else formatText(g_typed[0], sizeof(g_typed[0]), "%s%s", g_root, g_root[1] ? "/" : ""); g_typedAll = false; }
    else if ((what == ASK_FIND || what == ASK_SWAP) && d && d->cursor != d->mark && selTo(*d) - selFrom(*d) < 100 && lineOf(*d, d->cursor) == lineOf(*d, d->mark)) { uint32_t n = selTo(*d) - selFrom(*d); memcpy(g_typed[0], str(*d) + selFrom(*d), n); g_typed[0][n] = '\0'; }
}
static bool saveAs(Doc& d, const char* path) {
    Me me;
    Buffer b;
    const Buffer* out = &d.text;
    if (d.crlf) { b.limit = MOST * 2; for (int l = 0; l < d.lines; l++) { b.append(str(d) + d.line[l], lineEnd(d, l) - d.line[l]); if (l + 1 < d.lines) b.append("\r\n", 2); } out = &b; }
    const char* e = g_fs.write(path, out->text(), out->len);
    b.release();
    if (e) { char t[64]; formatText(t, sizeof(t), "Not saved: %s", e); deskSay(t); return false; }
    Node* n = g_fs.find(path);
    if (n) { g_fs.pathOf(n, d.path); d.seen = n->mtime; }
    d.saved = d.last;
    d.lost = d.joinNext = false;
    int lang = d.lang;
    if (lang != langOf(d.path)) nameIt(d); else copyText(d.title, sizeof(d.title), FileSystem::baseName(d.path));
    lookAgain();
    return true;
}
static bool save(Doc& d) { if (d.path[0]) return saveAs(d, d.path); ask(ASK_SAVE); return false; }
static void closeDoc(int i) {
    if (i < 0 || i >= g_docs) return;
    if (changed(*g_doc[i])) { g_now = i; g_closing = i; ask(ASK_CLOSE); return; }
    freeDoc(i);
}

// ---------------------------------------------------------------------------
// Running it
// ---------------------------------------------------------------------------
struct Runner { int lang; const char *file, *pack, *how; }; // how: %s is the file in quotes, and its folder is the current one
static const Runner RUN[] = {
    {LG_C, "/usr/bin/gcc", "gcc musl-dev", "gcc -Wall -o /tmp/a.out %s -lm && /tmp/a.out"}, {LG_CPP, "/usr/bin/g++", "g++", "g++ -Wall -o /tmp/a.out %s && /tmp/a.out"},
    {LG_JAVA, "/usr/bin/java", "openjdk21-jdk", "java %s"}, {LG_PY, "/usr/bin/python3", "python3", "python3 %s"}, {LG_JS, "/usr/bin/node", "nodejs", "node %s"}, {LG_TS, "/usr/bin/node", "nodejs", "node --experimental-strip-types %s"},
    {LG_RUST, "/usr/bin/rustc", "rust", "rustc -o /tmp/a.out %s && /tmp/a.out"}, {LG_GO, "/usr/bin/go", "go", "go run %s"}, {LG_SH, nullptr, nullptr, "sh %s"}, {LG_MAKE, "/usr/bin/make", "make", "make -f %s"},
    {12, "/usr/bin/ruby", "ruby", "ruby %s"}, {13, "/usr/bin/lua5.4", "lua5.4", "lua5.4 %s"}, {11, "/usr/bin/php", "php", "php %s"}};
static const Runner* runner(const Doc& d) { for (auto& r : RUN) if (r.lang == d.lang) return &r; return nullptr; }
static void quote(char* out, uint32_t cap, const char* t) { uint32_t n = 0; out[n++] = '\''; for (; *t && n + 6 < cap; t++) if (*t == '\'') { memcpy(out + n, "'\\''", 4); n += 4; } else out[n++] = *t; out[n++] = '\''; out[n] = '\0'; }
static void run(Doc& d) {
    const Runner* r = runner(d);
    if (!r) { deskSay(d.lang == LG_TEXT ? "Save it with an ending first, like .c or .py" : "This kind of file does not run"); return; }
    if ((changed(d) || !d.path[0]) && !save(d)) return;
    if (r->file && sizeof(void*) == 4) { deskSay("Compilers need the 64-bit system"); return; }
    static char dir[1100], name[600], how[900], all[2400]; // too much for the stack of the desktop
    char folder[1024];
    parentOf(d.path, folder);
    quote(dir, sizeof(dir), folder);
    quote(name, sizeof(name), FileSystem::baseName(d.path));
    formatText(how, sizeof(how), r->how, name);
    all[0] = '\0';
    if (r->file && !g_fs.find(r->file)) formatText(all, sizeof(all), " cd %s; sudo pkg install %s && %s\n", dir, r->pack, how);
    else formatText(all, sizeof(all), " cd %s; %s\n", dir, how);
    runInTerminal(all);
}
static const struct { const char *name, *file, *text; } FRESH[] = {
    {"C", "main.c", "#include <stdio.h>\n\nint main(void) {\n    printf(\"Hello from MrHakOS\\n\");\n    return 0;\n}\n"},
    {"C++", "main.cpp", "#include <iostream>\n\nint main() {\n    std::cout << \"Hello from MrHakOS\\n\";\n}\n"},
    {"Java", "Main.java", "public class Main {\n    public static void main(String[] args) {\n        System.out.println(\"Hello from MrHakOS\");\n    }\n}\n"},
    {"Python", "main.py", "print(\"Hello from MrHakOS\")\n"},
    {"JavaScript", "main.js", "console.log(\"Hello from MrHakOS\");\n"},
    {"Rust", "main.rs", "fn main() {\n    println!(\"Hello from MrHakOS\");\n}\n"},
    {"Go", "main.go", "package main\n\nimport \"fmt\"\n\nfunc main() {\n\tfmt.Println(\"Hello from MrHakOS\")\n}\n"},
    {"Shell", "script.sh", "#!/bin/sh\necho \"Hello from MrHakOS\"\n"}};
static const int FRESHES = 8;
static void begin(int i) {
    Me me;
    rootStart();
    Doc* d = newDoc();
    if (!d) return;
    const char* dot = FRESH[i].file;
    while (*dot != '.') dot++;
    for (int k = 1; k < 1000; k++) { // not over a file that is there, or open
        if (k == 1) formatText(d->path, sizeof(d->path), "%s/%s", g_root, FRESH[i].file); else formatText(d->path, sizeof(d->path), "%s/%.*s%d%s", g_root, static_cast<int>(dot - FRESH[i].file), FRESH[i].file, k, dot);
        bool taken = g_fs.find(d->path) != nullptr;
        for (int o = 0; o < g_docs; o++) if (g_doc[o] != d && !strcmp(g_doc[o]->path, d->path)) taken = true;
        if (!taken) break;
    }
    swap(*d, 0, 0, FRESH[i].text, static_cast<uint32_t>(strlen(FRESH[i].text)));
    d->cursor = d->mark = 0;
    nameIt(*d);
}

// ---------------------------------------------------------------------------
// Finding, and words to complete
// ---------------------------------------------------------------------------
static bool sameText(const char* a, const char* b, size_t n) { for (size_t i = 0; i < n; i++) if (lowerChar(a[i]) != lowerChar(b[i])) return false; return true; }
static bool seek(Doc& d, uint32_t from, bool back) { // selects the next place, going round at the end
    const char* w = g_typed[0];
    const uint32_t n = static_cast<uint32_t>(strlen(w)), all = size(d);
    if (!n || n > all) return false;
    uint32_t places = all - n + 1, at = from % (all + 1);
    for (uint32_t k = 0; k <= all; k++) {
        uint32_t p = back ? (at + 2 * (all + 1) - 1 - k) % (all + 1) : (at + k) % (all + 1);
        if (p < places && sameText(str(d) + p, w, n)) { d.mark = p; d.cursor = p + n; return true; }
    }
    return false;
}
static int hits(const Doc& d, int* which) {
    const uint32_t n = static_cast<uint32_t>(strlen(g_typed[0]));
    int all = 0;
    *which = 0;
    if (!n) return 0;
    for (uint32_t p = 0; p + n <= size(d) && all < 9999;) if (sameText(str(d) + p, g_typed[0], n)) { all++; if (p == selFrom(d) && selTo(d) == p + n) *which = all; p += n; } else p++;
    return all;
}
static void swapAll(Doc& d) {
    const uint32_t n = static_cast<uint32_t>(strlen(g_typed[0])), m = static_cast<uint32_t>(strlen(g_typed[1]));
    if (!n) return;
    Buffer b;                           // the new text, in one step
    b.limit = MOST;
    int count = 0;
    bool good = true;
    uint32_t from = 0;
    for (uint32_t p = 0; p + n <= size(d);) if (sameText(str(d) + p, g_typed[0], n)) { good = b.append(str(d) + from, p - from) && b.append(g_typed[1], m) && good; p += n; from = p; count++; } else p++;
    good = b.append(str(d) + from, size(d) - from) && good;
    if (good && count) { uint32_t was = d.cursor; swap(d, 0, size(d), b.text(), static_cast<uint32_t>(b.len)); d.cursor = d.mark = was < size(d) ? was : size(d); }
    b.release();
    char t[60];
    formatText(t, sizeof(t), good ? "%d replaced" : "Not enough room", count);
    deskSay(t);
}
static uint32_t wordStart(const Doc& d, uint32_t at) { while (at && wordy(str(d)[at - 1])) at--; return at; }
static void suggest(Doc& d) {
    g_wordCount = g_wordPick = 0;
    uint32_t from = wordStart(d, d.cursor), n = d.cursor - from;
    if (n < 2 || n > 30 || d.lang == LG_TEXT || digit(str(d)[from]) || (d.cursor < size(d) && wordy(str(d)[d.cursor]))) return;
    int l = lineOf(d, d.cursor);        // not inside a text or a remark
    uint8_t ink[512];
    learn(d, l);
    uint32_t at = d.cursor - 1 - d.line[l];
    if (at >= sizeof(ink)) return;
    colourLine(LANG[d.lang], str(d) + d.line[l], lineEnd(d, l) - d.line[l], d.state[l], ink, sizeof(ink));
    if (ink[at] == K_STRING || ink[at] == K_NOTE) return;
    const char* w = str(d) + from;
    auto add = [&](const char* t, uint32_t k) {
        if (k <= n || k >= sizeof(g_words[0]) || g_wordCount == 8 || memcmp(t, w, n)) return;
        for (int i = 0; i < g_wordCount; i++) if (strlen(g_words[i]) == k && !memcmp(g_words[i], t, k)) return;
        memcpy(g_words[g_wordCount], t, k);
        g_words[g_wordCount++][k] = '\0';
    };
    // Near the cursor first, then the rest of the file, then the language.
    uint32_t start = from > 4000 ? from - 4000 : 0, stop = size(d) < 400000 ? size(d) : 400000;
    for (int pass = 0; pass < 2; pass++) for (uint32_t i = pass ? 0 : start, e = pass ? stop : from; i < e && g_wordCount < 6;) {
        if (!wordy(str(d)[i])) { i++; continue; }
        uint32_t k = i;
        while (k < size(d) && wordy(str(d)[k])) k++;
        if (i != from) add(str(d) + i, k - i);
        i = k;
    }
    for (int k = 0; k < 2; k++) for (const char* p = k ? LANG[d.lang].types : LANG[d.lang].words; *p;) { while (*p == ' ') p++; const char* s = p; while (*p && *p != ' ') p++; add(s, static_cast<uint32_t>(p - s)); }
}
static void take(Doc& d, int i) {
    if (i < 0 || i >= g_wordCount) return;
    uint32_t from = wordStart(d, d.cursor);
    d.mark = d.cursor;
    d.joinNext = false;
    swap(d, d.cursor, 0, g_words[i] + (d.cursor - from), static_cast<uint32_t>(strlen(g_words[i])) - (d.cursor - from));
    d.joinNext = false;
    g_wordCount = 0;
}
static char partner(char c) { return c == '(' ? ')' : c == '[' ? ']' : c == '{' ? '}' : c == ')' ? '(' : c == ']' ? '[' : c == '}' ? '{' : '\0'; }
static uint32_t matching(const Doc& d, uint32_t at) { // where the other bracket is; no such: past the end
    const uint32_t none = 0xFFFFFFFF;
    if (at >= size(d)) return none;
    char c = str(d)[at], p = partner(c);
    if (!p) return none;
    int deep = 0;
    bool back = c == ')' || c == ']' || c == '}';
    for (uint32_t i = at, k = 0; i < size(d) && k < 200000; back ? i-- : i++, k++) { if (str(d)[i] == c) deep++; else if (str(d)[i] == p && --deep == 0) return i; } // i-- below 0 is large
    return none;
}

// ---------------------------------------------------------------------------
// Where things are
// ---------------------------------------------------------------------------
enum What { W_NONE, W_RUN, W_SAVE, W_FIND, W_NEW, W_TEXT, W_BAR, W_YES, W_NO, W_STAY, W_LINE0, W_LINE1, W_ROOT, W_SIDE, W_LANG, W_OPEN, W_TABS = 20, W_SHUTS = 40, W_FRESH = 60, W_WORDS = 80, W_TREE = 100 };
struct Lay { Rect all, tabs, side, text, bar, ask, foot; int num, cw, ch, rows, cols, tabW; };
static Rect g_all;                      // the window, as last seen: for keys
static Lay lay(const Rect& c) {
    Lay l;
    g_all = c;
    l.all = c;
    l.cw = V->letterWidth(); l.ch = V->letterHeight() + 2 * U;
    int foot = F * 8 / 5, head = F * 9 / 4, side = g_side && c.w > F * 44 ? F * 14 : 0, askH = g_askFor ? F * 5 / 2 : 0;
    l.tabs = {c.x + side, c.y, c.w - side, head};
    l.side = {c.x, c.y, side, c.h - foot};
    l.foot = {c.x, c.y + c.h - foot, c.w, foot};
    l.ask = {c.x + side, l.foot.y - askH, c.w - side, askH};
    l.text = {c.x + side, c.y + head, c.w - side - F / 2, l.ask.y - c.y - head};
    l.bar = {l.text.x + l.text.w, l.text.y, F / 2, l.text.h};
    int digits = 3;
    if (Doc* d = now()) for (int k = d->lines; k > 999; k /= 10) digits++;
    l.num = (digits + 2) * l.cw;
    l.rows = l.text.h / l.ch;
    l.cols = (l.text.w - l.num) / l.cw;
    int room = l.tabs.w - F * 13;
    l.tabW = g_docs ? room / g_docs : 0;
    if (l.tabW > F * 11) l.tabW = F * 11;
    return l;
}
static Rect tabAt(const Lay& l, int i) { return {l.tabs.x + i * l.tabW, l.tabs.y, l.tabW, l.tabs.h}; }
static Rect tool(const Lay& l, int k) { int s = F * 17 / 10; Rect r = {l.tabs.x + l.tabs.w - F / 2 - (4 - k) * (s + F / 3), l.tabs.y + (l.tabs.h - s) / 2, s, s}; if (k == 0) { r.x -= F * 14 / 5; r.w += F * 5 / 2; } return r; } // run, save, find, new
static Rect lineBox(const Lay& l, int k) { int from = g_askFor == ASK_FIND || g_askFor == ASK_SWAP || g_askFor == ASK_LINE ? F * 4 : F * 6, right = g_askFor == ASK_SWAP ? F * 14 : F * 8, w = l.ask.w - from - right; if (g_askFor == ASK_SWAP) w = (w - F / 2) / 2; return {l.ask.x + from + k * (w + F / 2), l.ask.y + F / 3, w, l.ask.h - F * 2 / 3}; }
static Rect answer(const Lay& l, int k) { int w = F * 13 / 2; return {l.ask.x + l.ask.w - (3 - k) * (w + F / 3) - F / 3, l.ask.y + F / 3, w, l.ask.h - F * 2 / 3}; }
static Rect fresh(const Lay& l, int i) { int cw = F * 11, x = l.text.x + (l.text.w - 2 * cw - F) / 2, y = l.text.y + l.text.h / 2 - F * 2; return {x + (i & 1) * (cw + F), y + i / 2 * F * 5 / 2, cw, F * 2}; }
static int rowH() { return F * 13 / 8; }

struct Row { const Node* n; int deep; };
static Row g_row[1500];
static int g_rows = 0;
static void rowPath(int i, char* out) { g_fs.pathOf(g_row[i].n, out); }
static void grow(const Node* dir, int deep) {
    if (deep > 12 || !FileSystem::may(dir, FileSystem::R)) return;
    for (int pass = 0; pass < 2; pass++) for (const Node* n = dir->child; n && g_rows < 1500; n = n->next) { // folders first
        if (n->dir != (pass == 0) || n->name[0] == '.' || (n->special && !n->dir)) continue;
        g_row[g_rows++] = {n, deep};
        if (!n->dir || !g_wides) continue;
        char path[1024];
        g_fs.pathOf(n, path);
        if (isWide(path)) grow(n, deep + 1);
    }
}
static void tree() { // the desktop does not give way in between, so the nodes stay
    Me me;
    rootStart();
    g_rows = 0;
    const Node* n = g_fs.find(g_root);
    if (n && n->dir) grow(n, 0);
    if (g_treeTop > g_rows - 3) g_treeTop = g_rows - 3;
    if (g_treeTop < 0) g_treeTop = 0;
}
static int treeTopY(const Lay& l) { return l.side.y + F * 9 / 4; }
static void follow() { // the cursor stays in the picture
    Doc* d = now();
    if (!d || !g_all.w) return;
    Lay l = lay(g_all);
    int at = lineOf(*d, d->cursor), c = columnOf(*d, d->cursor);
    if (at < d->top) d->top = at;
    if (at >= d->top + l.rows) d->top = at - l.rows + 1;
    if (c < d->left) d->left = c > 4 ? c - 4 : 0;
    if (c >= d->left + l.cols - 1) d->left = c - l.cols + 5;
    if (d->left < 0) d->left = 0;
}

// ---------------------------------------------------------------------------
// The picture
// ---------------------------------------------------------------------------
static void drawTree(const Lay& l, int hot) {
    if (!l.side.w) return;
    V->fill(l.side.x, l.side.y, l.side.w, l.side.h, SIDE);
    V->fill(l.side.x + l.side.w - U, l.side.y, U, l.side.h, LINE);
    tree();
    if (hot == W_ROOT) box(l.side.x + F / 3, l.side.y + F / 4, l.side.w - F * 2 / 3, F * 7 / 4, 3 * U, HOT);
    const char* name = !strcmp(g_root, HOME_DIR) ? "Home" : g_root[1] ? FileSystem::baseName(g_root) : "Computer";
    int x = l.side.x + F * 2 / 3, y = l.side.y + F / 4;
    if (g_root[1]) for (int i = 0; i < F / 3; i++) V->fill(x + F / 3 - i, y + F * 5 / 8 + i, 2 * i + 1, U, SOFT); // up
    int size = F * 9 / 8;
    char t[80];
    copyText(t, sizeof(t), name);
    say(x + F * 6 / 5, baseIn(y, F * 7 / 4), t, STRONG, l.side.x + l.side.w - F, BOLD);
    y = treeTopY(l);
    char open[1024] = "";
    const Doc* d = now();
    for (int i = g_treeTop; i < g_rows && y + rowH() <= l.side.y + l.side.h; i++, y += rowH()) {
        const Row& r = g_row[i];
        x = l.side.x + F * 2 / 3 + r.deep * F * 4 / 5;
        bool on = false;
        char path[1024];
        rowPath(i, path);
        if (!r.n->dir && d) on = !strcmp(d->path, path);
        if (on || hot == W_TREE + i) box(l.side.x + F / 3, y, l.side.w - F * 2 / 3, rowH(), 3 * U, on ? PICK : HOT);
        uint32_t ink = on ? WHITE : TEXT;
        if (r.n->dir) {
            bool wide = isWide(path);
            int cx = x + F / 3, cy = y + rowH() / 2, s = F / 4;
            for (int k = 0; k <= s; k++) if (wide) V->fill(cx - s + k, cy - s / 2 + k, 2 * (s - k) + 1, 1, SOFT); else V->fill(cx - s / 2 + k, cy - s + k, 1, 2 * (s - k) + 1, SOFT);
        } else glyph(G_DOCS, x + (F - size) / 2, y + (rowH() - size) / 2, size, on ? WHITE : langOf(r.n->name) ? ACCENT : FAINT);
        sayIn(x + F * 6 / 5, baseIn(y, rowH()), r.n->name, ink, l.side.x + l.side.w - F / 2 - x - F * 6 / 5);
    }
    (void)open;
    if (!g_rows) say(l.side.x + F * 2 / 3, baseIn(y, rowH()), "Nothing here", FAINT);
}
static void drawTabs(const Lay& l, int hot) {
    V->fill(l.tabs.x, l.tabs.y, l.tabs.w, l.tabs.h, TITLE);
    V->fill(l.tabs.x, l.tabs.y + l.tabs.h - U, l.tabs.w, U, LINE);
    for (int i = 0; i < g_docs; i++) {
        Rect r = tabAt(l, i);
        bool on = i == g_now, over = hot == W_TABS + i || hot == W_SHUTS + i;
        if (on) { V->fill(r.x, r.y, r.w, r.h, FIELD); V->fill(r.x, r.y, r.w, 2 * U, ACCENT); } else if (over) V->fill(r.x, r.y, r.w, r.h - U, HOT);
        V->fill(r.x + r.w - U, r.y, U, r.h, LINE);
        sayIn(r.x + F * 2 / 3, baseIn(r.y, r.h), g_doc[i]->title, on ? STRONG : SOFT, r.w - F * 5 / 2);
        int cx = r.x + r.w - F, cy = r.y + r.h / 2;
        if (hot == W_SHUTS + i) box(cx - F * 2 / 3, cy - F * 2 / 3, F * 4 / 3, F * 4 / 3, 3 * U, KNOB);
        if (changed(*g_doc[i]) && !over) box(cx - F / 4, cy - F / 4, F / 2, F / 2, F / 4, on ? ACCENT : SOFT);
        else if (on || over) cross(cx, cy, F / 4, on ? TEXT : SOFT);
    }
    static const Icon SIGN[4] = {G_PLAY, G_SAVE, G_FIND, G_PLUS};
    const Doc* d = now();
    for (int k = 0; k < 4; k++) {
        Rect r = tool(l, k);
        bool can = k == 3 || (d && (k != 0 || runner(*d)));
        int s = F * 6 / 5;
        if (k == 0) {
            box(r, 4 * U, !can ? HOT : hot == W_RUN ? PICK_HOT : PICK);
            glyph(G_PLAY, r.x + F / 2, r.y + (r.h - s) / 2, s, can ? WHITE : FAINT);
            say(r.x + F * 9 / 5, baseIn(r.y, r.h), "Run", can ? WHITE : FAINT);
            continue;
        }
        if (can && hot == W_RUN + k) box(r, 4 * U, HOT);
        glyph(SIGN[k], r.x + (r.w - s) / 2, r.y + (r.h - s) / 2, s, can ? hot == W_RUN + k ? STRONG : TEXT : FAINT);
    }
}
static void drawText(const Lay& l, Doc& d) {
    const Rect& a = l.text;
    V->fill(a.x, a.y, a.w + l.bar.w, a.h, FIELD);
    if (d.top > d.lines - 1) d.top = d.lines - 1;
    if (d.top < 0) d.top = 0;
    learn(d, d.top + l.rows + 1);
    const int at = lineOf(d, d.cursor), x0 = a.x + l.num;
    const uint32_t from = selFrom(d), to = selTo(d);
    uint32_t one = d.cursor, two = matching(d, one);
    if (two == 0xFFFFFFFF && d.cursor) { one = d.cursor - 1; two = matching(d, one); }
    if (from != to || two == 0xFFFFFFFF) one = two = 0xFFFFFFFF;
    const uint32_t mark = mix(FIELD, ACCENT, g_dark ? 90 : 70), row = mix(FIELD, STRONG, 12), guide = mix(FIELD, STRONG, 24);
    const uint32_t found = static_cast<uint32_t>(strlen(g_typed[0]));
    const bool finds = (g_askFor == ASK_FIND || g_askFor == ASK_SWAP) && found;
    static uint8_t ink[4096];
    for (int r = 0; r <= l.rows && d.top + r < d.lines; r++) {
        const int n = d.top + r, y = a.y + r * l.ch, ty = y + U;
        const int h = y + l.ch > a.y + a.h ? a.y + a.h - y : l.ch;
        if (h <= 0) break;
        if (n == at && from == to) V->fill(a.x, y, a.w, h, row);
        char num[12];
        formatText(num, sizeof(num), "%d", n + 1);
        int nl = static_cast<int>(strlen(num));
        for (int i = 0; i < nl; i++) V->letter(x0 - (nl + 1 - i) * l.cw, ty, static_cast<uint8_t>(num[i]), n == at ? TEXT : FAINT);
        const uint32_t b = d.line[n], e = lineEnd(d, n);
        const char* s = str(d) + b;
        colourLine(LANG[d.lang], s, e - b, d.state[n], ink, sizeof(ink));
        int c = 0, blank = 0;
        while (b + static_cast<uint32_t>(blank) < e && s[blank] == ' ') blank++;
        for (int g = d.tab; g < blank; g += d.tab) if (g >= d.left && g - d.left < l.cols) V->fill(x0 + (g - d.left) * l.cw, y, U, h, guide);
        uint32_t hitTo = 0;
        for (uint32_t i = b; i <= e; ) {
            uint32_t next = i < e ? nextChar(d, i) : i + 1;
            int c1 = i < e && s[i - b] == '\t' ? (c / d.tab + 1) * d.tab : c + 1;
            if (finds && i >= hitTo && i + found <= e && sameText(str(d) + i, g_typed[0], found)) hitTo = i + found;
            if (c1 > d.left && c - d.left < l.cols + 1) {
                int x = x0 + (c < d.left ? 0 : c - d.left) * l.cw, w = (c1 - (c < d.left ? d.left : c)) * l.cw;
                if (x + w > a.x + a.w) w = a.x + a.w - x;
                if (i >= from && i < to && w > 0 && (i < e || n + 1 < d.lines)) V->fill(x, y, i < e ? w : l.cw / 2, h, mark);
                else if (i < hitTo && w > 0) V->fill(x, y, w, h, mix(FIELD, AMBER, 90));
                if ((i == one || i == two) && w > 0) { V->fill(x, y, w, h, guide); V->fill(x, y + h - 2 * U, w, 2 * U, ACCENT); }
                if (i < e && s[i - b] != ' ' && s[i - b] != '\t' && w >= l.cw) {
                    uint32_t code = static_cast<uint8_t>(s[i - b]);
                    if (code >= 0xE0 && next - i == 3) code = (code & 15) << 12 | (s[i - b + 1] & 63u) << 6 | (s[i - b + 2] & 63u); else if (code >= 0xC0 && next - i == 2) code = (code & 31) << 6 | (s[i - b + 1] & 63u); else if (code >= 0x80) code = '?';
                    V->letter(x, ty, code, inkOf(i - b < sizeof(ink) ? ink[i - b] : K_TEXT));
                }
            }
            if (c - d.left > l.cols) break;
            c = c1;
            i = next;
        }
    }
    int c = columnOf(d, d.cursor);
    if (at >= d.top && at <= d.top + l.rows && c >= d.left && c - d.left <= l.cols) V->fill(x0 + (c - d.left) * l.cw - (c ? U : 0), a.y + (at - d.top) * l.ch, 2 * U, l.ch, ACCENT);
    if (d.lines > l.rows) { int h = l.bar.h * l.rows / (d.lines + l.rows), y = static_cast<int>(static_cast<int64_t>(l.bar.h) * d.top / (d.lines + l.rows)); if (h < F) h = F; box(l.bar.x + U, l.bar.y + y, l.bar.w - 2 * U, h, 2 * U, KNOB); }
}
static Rect wordsBox(const Lay& l, const Doc& d) {
    int w = 0;
    for (int i = 0; i < g_wordCount; i++) { int k = static_cast<int>(strlen(g_words[i])) * l.cw; if (k > w) w = k; }
    int x = l.text.x + l.num + (columnOf(d, wordStart(d, d.cursor)) - d.left) * l.cw, y = l.text.y + (lineOf(d, d.cursor) - d.top + 1) * l.ch, h = g_wordCount * l.ch + 8 * U;
    if (y + h > l.text.y + l.text.h) y -= h + l.ch;
    w += F * 3 / 2;
    if (x + w > l.text.x + l.text.w) x = l.text.x + l.text.w - w;
    return {x - F / 2, y, w, h};
}
static void drawAsk(const Lay& l, int hot) {
    if (!g_askFor) return;
    V->fill(l.ask.x, l.ask.y, l.ask.w, l.ask.h, PANEL);
    V->fill(l.ask.x, l.ask.y, l.ask.w, U, LINE);
    const int base = baseIn(l.ask.y, l.ask.h), x = l.ask.x + F * 2 / 3;
    if (g_askFor == ASK_CLOSE) {
        char t[120];
        formatText(t, sizeof(t), "Save the changes in %s?", g_closing >= 0 && g_closing < g_docs ? g_doc[g_closing]->title : "");
        sayIn(x, base, t, STRONG, l.ask.w - F * 22);
        static const char* const T[3] = {"Save", "Do not save", "Cancel"};
        for (int k = 0; k < 3; k++) { Rect r = answer(l, k); bool on = hot == W_YES + k; box(r, 4 * U, k == 0 ? on ? PICK_HOT : PICK : on ? KNOB : HOT); center(T[k], r.x + r.w / 2, baseIn(r.y, r.h), k == 0 ? WHITE : TEXT); }
        return;
    }
    static const char* const T[] = {"", "Find", "Find", "Line", "Save as", "Open"};
    say(x, base, T[g_askFor], SOFT);
    for (int k = 0; k <= (g_askFor == ASK_SWAP); k++) {
        Rect f = lineBox(l, k);
        bool here = g_typedOn == k;
        box(f, 4 * U, here ? ACCENT : EDGE);
        box(f.x + U, f.y + U, f.w - 2 * U, f.h - 2 * U, 3 * U, FIELD);
        const char* p = g_typed[k];
        int tx = f.x + F / 2, limit = f.w - F * 3 / 2;
        while (*p && width(p) > limit) p++;
        if (!*p && k) say(tx, baseIn(f.y, f.h), "Replace with", FAINT);
        if (here && g_typedAll && *p) box(tx - U, f.y + F / 4, width(p) + 2 * U, f.h - F / 2, 2 * U, PICK);
        int end = say(tx, baseIn(f.y, f.h), p, here && g_typedAll ? WHITE : STRONG);
        if (here) V->fill(end + U, f.y + F / 3, U, f.h - F * 2 / 3, ACCENT);
    }
    Rect f = lineBox(l, g_askFor == ASK_SWAP);
    int rx = f.x + f.w + F / 2;
    if ((g_askFor == ASK_FIND || g_askFor == ASK_SWAP) && now()) {
        int which, all = hits(*now(), &which);
        char t[40];
        if (!g_typed[0][0]) t[0] = '\0'; else if (all) formatText(t, sizeof(t), "%d of %d", which, all); else copyText(t, sizeof(t), "Nothing");
        say(rx, base, t, all || !g_typed[0][0] ? SOFT : RED);
        if (g_askFor == ASK_SWAP) { Rect r = answer(l, 2); box(r, 4 * U, hot == W_STAY ? KNOB : HOT); center("Replace all", r.x + r.w / 2, baseIn(r.y, r.h), TEXT); }
    } else say(rx, base, "Enter", FAINT);
}
void codeDraw(const Rect& c, int hot) {
    Lay l = lay(c);
    Doc* d = now();
    drawTabs(l, hot);
    if (d) drawText(l, *d);
    else {
        V->fill(l.text.x, l.text.y, l.text.w + l.bar.w, l.text.h, FIELD);
        Rect top = fresh(l, 0);
        logo(l.text.x + l.text.w / 2, top.y - F * 8, F * 3, ACCENT);
        center("MrHakEditor", l.text.x + l.text.w / 2, top.y - F * 4, STRONG, LARGE);
        center("Begin with a new program, or choose a file on the left", l.text.x + l.text.w / 2, top.y - F * 2, SOFT);
        for (int i = 0; i < FRESHES; i++) {
            Rect r = fresh(l, i);
            if (hot == W_FRESH + i) box(r, 4 * U, HOT);
            V->fill(r.x, r.y + r.h, r.w, U, LINE);
            say(r.x + F * 2 / 3, baseIn(r.y, r.h), FRESH[i].name, TEXT);
            const char* f = FRESH[i].file;
            say(r.x + r.w - F * 2 / 3 - width(f), baseIn(r.y, r.h), f, FAINT);
        }
    }
    drawTree(l, hot);
    drawAsk(l, hot);
    // The foot.
    const Rect& f = l.foot;
    V->fill(f.x, f.y, f.w, f.h, TITLE);
    V->fill(f.x, f.y, f.w, U, LINE);
    const int base = baseIn(f.y, f.h);
    if (d) {
        char t[80];
        int x = f.x + F * 2 / 3;
        sayIn(x, base, d->path[0] ? d->path : "Not saved yet", SOFT, f.w - F * 26);
        x = f.x + f.w - F * 2 / 3;
        const char* name = LANG[d->lang].name;
        x -= width(name); say(x, base, name, TEXT);
        formatText(t, sizeof(t), d->tabs ? "Tabs" : "%d spaces", d->tab);
        x -= width(t) + F * 3 / 2; say(x, base, t, SOFT);
        if (d->cursor != d->mark) formatText(t, sizeof(t), "%u selected", selTo(*d) - selFrom(*d)); else formatText(t, sizeof(t), "Line %d, column %d", lineOf(*d, d->cursor) + 1, columnOf(*d, d->cursor) + 1);
        x -= width(t) + F * 3 / 2; say(x, base, t, SOFT);
    } else say(f.x + F * 2 / 3, base, "Ctrl+N new file, Ctrl+O open", SOFT);
    if (d && g_wordCount && !g_askFor) {
        Rect w = wordsBox(l, *d);
        shadow(w);
        panel(w, 4 * U, PANEL);
        for (int i = 0; i < g_wordCount; i++) {
            int y = w.y + 4 * U + i * l.ch;
            bool on = i == g_wordPick || hot == W_WORDS + i;
            if (on) box(w.x + 3 * U, y, w.w - 6 * U, l.ch, 2 * U, i == g_wordPick ? PICK : HOT);
            for (int k = 0; g_words[i][k]; k++) V->letter(w.x + F / 2 + k * l.cw, y + U, static_cast<uint8_t>(g_words[i][k]), i == g_wordPick ? WHITE : TEXT);
        }
    }
}
int codeAt(const Rect& c, int x, int y) {
    Lay l = lay(c);
    const Doc* d = now();
    if (d && g_wordCount && !g_askFor) { Rect w = wordsBox(l, *d); if (inside(w, x, y)) { int i = (y - w.y - 4 * U) / l.ch; return i >= 0 && i < g_wordCount ? W_WORDS + i : W_TEXT; } }
    if (inside(l.side, x, y)) {
        if (y < treeTopY(l)) return W_ROOT;
        int i = g_treeTop + (y - treeTopY(l)) / rowH();
        return i < g_rows ? W_TREE + i : 0;
    }
    if (inside(l.tabs, x, y)) {
        for (int k = 0; k < 4; k++) if (inside(tool(l, k), x, y)) return W_RUN + k;
        for (int i = 0; i < g_docs; i++) { Rect r = tabAt(l, i); if (inside(r, x, y)) return x > r.x + r.w - F * 5 / 3 ? W_SHUTS + i : W_TABS + i; }
        return 0;
    }
    if (g_askFor && inside(l.ask, x, y)) {
        if (g_askFor == ASK_CLOSE) { for (int k = 0; k < 3; k++) if (inside(answer(l, k), x, y)) return W_YES + k; return 0; }
        if (g_askFor == ASK_SWAP && inside(answer(l, 2), x, y)) return W_STAY;
        for (int k = 0; k <= (g_askFor == ASK_SWAP); k++) if (inside(lineBox(l, k), x, y)) return W_LINE0 + k;
        return 0;
    }
    if (inside(l.foot, x, y)) return 0;
    if (!d) { for (int i = 0; i < FRESHES; i++) if (inside(fresh(l, i), x, y)) return W_FRESH + i; return 0; }
    return inside(l.bar, x, y) ? W_BAR : inside(l.text, x, y) ? W_TEXT : 0;
}
static uint32_t under(const Lay& l, const Doc& d, int x, int y) {
    int r = y < l.text.y ? -1 : (y - l.text.y) / l.ch, n = d.top + r;
    if (n < 0) n = 0;
    if (n >= d.lines) return size(d);
    return atColumn(d, n, d.left + (x - l.text.x - l.num + l.cw / 2) / l.cw);
}
static void toBar(const Lay& l, Doc& d, int y) { int p = y - l.bar.y; if (p < 0) p = 0; d.top = static_cast<int>(static_cast<int64_t>(p) * (d.lines + l.rows) / (l.bar.h ? l.bar.h : 1)) - l.rows / 2; if (d.top > d.lines - 1) d.top = d.lines - 1; if (d.top < 0) d.top = 0; }
static void enterAsk();
void codePress(const Rect& c, int x, int y) {
    int what = codeAt(c, x, y);
    Lay l = lay(c);
    Doc* d = now();
    g_grab = false;
    if (what >= W_TREE) {
        char path[1024];
        tree();
        int i = what - W_TREE;
        if (i >= g_rows) return;
        rowPath(i, path);
        if (g_row[i].n->dir) fold(path); else codeOpen(path);
        return;
    }
    if (what >= W_WORDS) { if (d) take(*d, what - W_WORDS); return; }
    g_wordCount = 0;
    if (what >= W_FRESH) { begin(what - W_FRESH); return; }
    if (what >= W_SHUTS) { closeDoc(what - W_SHUTS); return; }
    if (what >= W_TABS) { g_now = what - W_TABS; if (g_askFor == ASK_CLOSE) g_askFor = ASK_NONE; return; }
    if (what == W_ROOT) { char up[1024]; parentOf(g_root, up); copyText(g_root, sizeof(g_root), up); g_treeTop = 0; }
    else if (what == W_NEW) newDoc();
    else if (what == W_LINE0 || what == W_LINE1) { g_typedOn = what - W_LINE0; g_typedAll = false; }
    else if (g_askFor == ASK_CLOSE && what >= W_YES && what <= W_STAY) {
        g_askFor = ASK_NONE;
        if (what == W_STAY || g_closing < 0 || g_closing >= g_docs) return;
        if (what == W_NO || save(*g_doc[g_closing])) freeDoc(g_closing);
    }
    else if (what == W_STAY && d) swapAll(*d);
    else if (!d) return;
    else if (what == W_RUN) run(*d);
    else if (what == W_SAVE) save(*d);
    else if (what == W_FIND) ask(ASK_FIND);
    else if (what == W_BAR) { g_grab = true; toBar(l, *d, y); }
    else if (what == W_TEXT) {
        uint32_t at = under(l, *d, x, y);
        uint32_t ms = timerMillis();
        g_presses = ms - g_pressMs < 450 && at == g_pressAt ? g_presses + 1 : 1;
        g_pressMs = ms;
        g_pressAt = at;
        d->joinNext = false;
        if (g_askFor != ASK_FIND && g_askFor != ASK_SWAP) g_askFor = ASK_NONE;
        if (x < l.text.x + l.num - l.cw / 2 || g_presses == 3) { int n = lineOf(*d, at); d->mark = d->line[n]; d->cursor = n + 1 < d->lines ? d->line[n + 1] : size(*d); return; } // the whole line
        if (g_presses == 2) { uint32_t b = at; while (b < size(*d) && wordy(str(*d)[b])) b++; d->mark = wordStart(*d, at); d->cursor = b; return; }
        d->cursor = at;
        if (!keyShift()) d->mark = at;
        d->want = columnOf(*d, at);
    }
}
void codeDrag(const Rect& c, int x, int y) {
    Lay l = lay(c);
    Doc* d = now();
    if (!d) return;
    if (g_grab) { toBar(l, *d, y); return; }
    if (g_presses != 1 || !g_pressMs || x < l.text.x) return;
    if (y < l.text.y && d->top) d->top--;
    if (y > l.text.y + l.text.h && d->top + l.rows < d->lines) d->top++;
    d->cursor = under(l, *d, x, y);
    d->want = columnOf(*d, d->cursor);
}
void codeWheel(int by) {
    Doc* d = now();
    if (keyShift() || !d) { g_treeTop -= by * 3; if (g_treeTop < 0) g_treeTop = 0; return; }
    d->top -= by * 3;
    if (d->top > d->lines - 1) d->top = d->lines - 1;
    if (d->top < 0) d->top = 0;
}

// ---------------------------------------------------------------------------
// Keys
// ---------------------------------------------------------------------------
static void enterAsk() {
    Doc* d = now();
    Ask what = g_askFor;
    if (what == ASK_FIND && d) { if (!seek(*d, keyShift() ? selFrom(*d) : selTo(*d), keyShift())) deskSay("It is not in this file"); return; }
    if (what == ASK_SWAP && d) { // this one, then on to the next
        uint32_t n = static_cast<uint32_t>(strlen(g_typed[0]));
        if (n && selTo(*d) - selFrom(*d) == n && sameText(str(*d) + selFrom(*d), g_typed[0], n)) type(*d, g_typed[1], static_cast<uint32_t>(strlen(g_typed[1])));
        seek(*d, selTo(*d), false);
        return;
    }
    g_askFor = ASK_NONE;
    if (what == ASK_LINE && d) { int n = 0; for (const char* p = g_typed[0]; digit(*p) && n < 100000000; p++) n = n * 10 + *p - '0'; if (n > d->lines) n = d->lines; if (n) { d->cursor = d->mark = d->line[n - 1]; d->want = 0; if (g_all.w) d->top = n - 1 - lay(g_all).rows / 3; } }
    else if (what == ASK_OPEN) codeOpen(g_typed[0]);
    else if (what == ASK_SAVE && d && g_typed[0][0]) {
        Me me;
        Node* n = g_fs.find(g_typed[0]);
        if (n && n->dir) { deskSay("That is a folder: add a name"); g_askFor = what; return; }
        if (!saveAs(*d, g_typed[0])) g_askFor = what;
    }
}
static void askKey(char k) {
    char* t = g_typed[g_typedOn];
    size_t n = strlen(t);
    uint8_t u = static_cast<uint8_t>(k);
    if (g_askFor == ASK_CLOSE) {
        if (k == 27 || k == 'c') g_askFor = ASK_NONE;
        else if (k == '\n' || k == 's') { g_askFor = ASK_NONE; if (g_closing >= 0 && g_closing < g_docs && save(*g_doc[g_closing])) freeDoc(g_closing); }
        else if (k == 'd' || k == 'n') { g_askFor = ASK_NONE; if (g_closing >= 0 && g_closing < g_docs) freeDoc(g_closing); }
        return;
    }
    if (k == 27) { g_askFor = ASK_NONE; return; }
    if (k == '\n') { enterAsk(); return; }
    if (k == '\t') { if (g_askFor == ASK_SWAP) g_typedOn ^= 1; g_typedAll = true; return; }
    if (k == KEY_DOWN || k == KEY_UP) { if (now() && (g_askFor == ASK_FIND || g_askFor == ASK_SWAP)) seek(*now(), k == KEY_UP ? selFrom(*now()) : selTo(*now()), k == KEY_UP); return; }
    if (u == KEY_CTRL + 6) { ask(ASK_FIND); return; }
    if (u == KEY_CTRL + 22) { for (const char* p = clipText(); *p && *p != '\n' && n + 1 < sizeof(g_typed[0]); p++) { if (g_typedAll) { n = 0; g_typedAll = false; } t[n++] = *p; t[n] = '\0'; } }
    else if (k == '\b') { if (g_typedAll) t[0] = '\0'; else { while (n && (t[n - 1] & 0xC0) == 0x80) n--; if (n) t[n - 1] = '\0'; } }
    else if (u >= ' ' && u < 127) { if (g_typedAll) n = 0; if (n + 1 < sizeof(g_typed[0])) { t[n] = k; t[n + 1] = '\0'; } }
    else if (k == KEY_END || k == KEY_HOME || k == KEY_LEFT || k == KEY_RIGHT) { g_typedAll = false; return; }
    else return;
    g_typedAll = false;
    if ((g_askFor == ASK_FIND || g_askFor == ASK_SWAP) && g_typedOn == 0 && now()) seek(*now(), selFrom(*now()), false); // while one types
}
static void newLine(Doc& d) {
    int l = lineOf(d, selFrom(d));
    const char* s = str(d) + d.line[l];
    uint32_t n = 0, here = selFrom(d) - d.line[l];
    char t[300];
    uint32_t k = 0;
    t[k++] = '\n';
    while (n < here && (s[n] == ' ' || s[n] == '\t') && k < 200) t[k++] = s[n++];
    const uint32_t same = k;
    uint32_t e = here;
    while (e && (s[e - 1] == ' ' || s[e - 1] == '\t')) e--;
    char before = e ? s[e - 1] : '\0', after = selTo(d) < size(d) ? str(d)[selTo(d)] : '\0';
    bool deeper = before == '{' || before == '(' || before == '[' || (before == ':' && LANG[d.lang].flags & L_COLON);
    if (deeper) { if (d.tabs) t[k++] = '\t'; else for (int i = 0; i < d.tab; i++) t[k++] = ' '; }
    uint32_t stay = k;
    if (deeper && after && after == partner(before)) { memcpy(t + k, t, same); k += same; } // the closing one on a line of its own
    uint32_t at = selFrom(d);
    if (type(d, t, k)) d.cursor = d.mark = at + stay;
}
static void shiftLines(Doc& d, bool in) { // the chosen lines
    int a = lineOf(d, selFrom(d)), b = lineOf(d, selTo(d));
    if (b > a && selTo(d) == d.line[b]) b--;
    bool joined = false;
    char t[9];
    int n = d.tabs ? 1 : d.tab > 8 ? 8 : d.tab;
    memset(t, d.tabs ? '\t' : ' ', sizeof(t));
    for (int l = a; l <= b; l++) {
        const char* s = str(d) + d.line[l];
        if (in) { if (lineEnd(d, l) == d.line[l]) continue; swap(d, d.line[l], 0, t, static_cast<uint32_t>(n), joined); }
        else { uint32_t k = 0; if (*s == '\t') k = 1; else while (k < static_cast<uint32_t>(d.tab) && s[k] == ' ') k++; if (!k) continue; swap(d, d.line[l], k, "", 0, joined); }
        joined = true;
    }
    d.mark = d.line[a];
    d.cursor = lineEnd(d, b);
    d.joinNext = false;
}
static void remark(Doc& d) { // turns lines into comments and back
    const char* w = LANG[d.lang].line;
    if (!w) return;
    const uint32_t wl = static_cast<uint32_t>(strlen(w));
    int a = lineOf(d, selFrom(d)), b = lineOf(d, selTo(d));
    if (b > a && selTo(d) == d.line[b]) b--;
    uint32_t cursor = d.cursor;
    const bool some = d.cursor != d.mark;
    auto start = [&](int l) { uint32_t i = d.line[l], e = lineEnd(d, l); while (i < e && (str(d)[i] == ' ' || str(d)[i] == '\t')) i++; return i; };
    bool all = true, joined = false;
    int least = 1 << 20;
    for (int l = a; l <= b; l++) { uint32_t i = start(l); if (i == lineEnd(d, l)) continue; if (!startsWith(str(d) + i, w)) all = false; int in = static_cast<int>(i - d.line[l]); if (in < least) least = in; }
    if (least == 1 << 20) return;
    char put[8];
    formatText(put, sizeof(put), "%s ", w);
    for (int l = a; l <= b; l++) {
        uint32_t i = start(l);
        if (i == lineEnd(d, l)) continue;
        if (all) { uint32_t n = wl + (str(d)[i + wl] == ' '); swap(d, i, n, "", 0, joined); if (!some) cursor -= cursor >= i + n ? n : 0; }
        else { swap(d, d.line[l] + static_cast<uint32_t>(least), 0, put, wl + 1, joined); if (!some && cursor >= d.line[l] + static_cast<uint32_t>(least)) cursor += wl + 1; }
        joined = true;
    }
    if (some) { d.mark = d.line[a]; d.cursor = lineEnd(d, b); } else d.cursor = d.mark = cursor < size(d) ? cursor : size(d);
    d.joinNext = false;
}
static void copy(Doc& d, bool cut) { // nothing chosen: the line
    uint32_t a = selFrom(d), b = selTo(d);
    if (a == b) { int l = lineOf(d, a); a = d.line[l]; b = l + 1 < d.lines ? d.line[l + 1] : size(d); }
    if (a == b) return;
    clipSet(str(d) + a, b - a);
    if (cut) { swap(d, a, b - a, "", 0); d.joinNext = false; }
}
static void moveTo(Doc& d, uint32_t at, bool keep = false) { d.cursor = at; if (!keyShift()) d.mark = at; if (!keep) d.want = columnOf(d, at); d.joinNext = false; }
void codeKey(char k) {
    const uint8_t u = static_cast<uint8_t>(k);
    const bool ctrl = keyCtrl();
    if (u == KEY_BIGGER || u == KEY_SMALLER || u == KEY_USUAL) { letters(u == KEY_BIGGER ? 1 : u == KEY_SMALLER ? -1 : 0); return; }
    if (u == KEY_CTRL + 14) { g_askFor = ASK_NONE; newDoc(); return; } // N
    if (u == KEY_CTRL + 15) { ask(ASK_OPEN); return; }                 // O
    if (u == KEY_CTRL + 2) { g_side = !g_side; return; }               // B
    Doc* d = now();
    if (d && u == KEY_CTRL + 19) { if (keyShift()) ask(ASK_SAVE); else { g_askFor = ASK_NONE; save(*d); } return; } // S
    if (g_askFor) { askKey(k); follow(); return; }
    if (!d) return;
    if (g_wordCount) {
        if (k == '\t') { take(*d, g_wordPick); follow(); return; }
        if (k == KEY_DOWN || k == KEY_UP) { g_wordPick = (g_wordPick + (k == KEY_DOWN ? 1 : g_wordCount - 1)) % g_wordCount; return; }
        if (k == 27) { g_wordCount = 0; return; }
    }
    g_wordCount = 0;
    const int line = lineOf(*d, d->cursor);
    if (u == KEY_CTRL + 26) { if (keyShift()) redo(*d); else undo(*d); }  // Z
    else if (u == KEY_CTRL + 25) redo(*d);                                // Y
    else if (u == KEY_CTRL + 3) copy(*d, false);
    else if (u == KEY_CTRL + 24) copy(*d, true);
    else if (u == KEY_CTRL + 22) { const char* t = clipText(); if (*t) { d->joinNext = false; type(*d, t, static_cast<uint32_t>(strlen(t))); d->joinNext = false; } }
    else if (u == KEY_CTRL + 6) ask(ASK_FIND);                            // F
    else if (u == KEY_CTRL + 18) run(*d);                                 // R
    else if (u == KEY_CTRL + 7) ask(ASK_LINE);                            // G
    else if (u == KEY_CTRL + 23) { closeDoc(g_now); return; }             // W; the text is gone now
    else if (u == KEY_CTRL + 11) { copy(*d, true); }                      // K: the line
    else if (u == KEY_CTRL + 21) ask(ASK_SWAP);                           // U
    else if (u == KEY_CTRL + 4) {                                         // D: the line once more
        uint32_t a = d->line[line], n = lineEnd(*d, line) - a, was = d->cursor;
        char* t = static_cast<char*>(kmallocAny(n + 2));
        if (t) { t[0] = '\n'; memcpy(t + 1, str(*d) + a, n); swap(*d, a + n, 0, t, n + 1); d->cursor = d->mark = was + n + 1; d->joinNext = false; kfree(t); }
    }
    else if (ctrl && k == '/') remark(*d);
    else if (k == KEY_HOME && ctrl) { d->mark = 0; d->cursor = size(*d); return; } // Ctrl+A comes as this
    else if (k == KEY_LEFT) moveTo(*d, d->cursor != d->mark && !keyShift() ? selFrom(*d) : prevChar(*d, d->cursor));
    else if (k == KEY_RIGHT) moveTo(*d, d->cursor != d->mark && !keyShift() ? selTo(*d) : nextChar(*d, d->cursor));
    else if (u == KEY_WORD_LEFT) { uint32_t p = d->cursor; while (p && !wordy(str(*d)[p - 1])) p--; moveTo(*d, wordStart(*d, p)); }
    else if (u == KEY_WORD_RIGHT) { uint32_t p = d->cursor; while (p < size(*d) && !wordy(str(*d)[p])) p++; while (p < size(*d) && wordy(str(*d)[p])) p++; moveTo(*d, p); }
    else if (k == KEY_UP || k == KEY_DOWN || k == KEY_PGUP || k == KEY_PGDN) {
        int by = k == KEY_UP ? -1 : k == KEY_DOWN ? 1 : (g_all.w ? lay(g_all).rows - 2 : 20) * (k == KEY_PGUP ? -1 : 1), n = line + by;
        if (n < 0) moveTo(*d, 0, true); else if (n >= d->lines) moveTo(*d, size(*d), true); else moveTo(*d, atColumn(*d, n, d->want), true);
    }
    else if (k == KEY_HOME) { uint32_t a = d->line[line], p = a; while (p < size(*d) && (str(*d)[p] == ' ' || str(*d)[p] == '\t')) p++; moveTo(*d, d->cursor == p ? a : p); }
    else if (k == KEY_END) moveTo(*d, ctrl ? size(*d) : lineEnd(*d, line));
    else if (k == '\n') newLine(*d);
    else if (k == '\t') {
        if (lineOf(*d, d->mark) != line || keyShift()) shiftLines(*d, !keyShift());
        else if (d->tabs) type(*d, "\t", 1);
        else type(*d, "                ", static_cast<uint32_t>(d->tab - columnOf(*d, selFrom(*d)) % d->tab));
    }
    else if (k == '\b' || u == KEY_DEL) {
        if (d->cursor != d->mark) type(*d, "", 0);
        else if (k == '\b' && d->cursor) {
            uint32_t p = prevChar(*d, d->cursor), a = d->line[line], n = 1;
            char gone = str(*d)[p];
            bool blank = d->cursor > a;
            for (uint32_t i = a; i < d->cursor; i++) if (str(*d)[i] != ' ') blank = false;
            if (blank) p = d->cursor - static_cast<uint32_t>((columnOf(*d, d->cursor) - 1) % d->tab + 1); // one step of indenting
            n = d->cursor - p;
            if (!blank && d->cursor < size(*d) && ((partner(gone) == str(*d)[d->cursor] && (gone == '(' || gone == '[' || gone == '{')) || ((gone == '"' || gone == '\'') && str(*d)[d->cursor] == gone))) n++; // both of an empty pair
            swap(*d, p, n, "", 0);
        } else if (u == KEY_DEL && d->cursor < size(*d)) swap(*d, d->cursor, nextChar(*d, d->cursor) - d->cursor, "", 0);
    }
    else if (u >= ' ' && u < 127 && !ctrl) {
        const char next = selTo(*d) < size(*d) ? str(*d)[selTo(*d)] : '\n', was = d->cursor ? str(*d)[d->cursor - 1] : ' ';
        const bool code = d->lang != LG_TEXT, free = next == '\n' || next == ' ' || next == ')' || next == ']' || next == '}' || next == ';' || next == ',';
        if (code && d->cursor == d->mark && next == k && (k == ')' || k == ']' || k == '}' || ((k == '"' || k == '\'') && was != '\\'))) { d->cursor = d->mark = d->cursor + 1; d->joinNext = false; } // over the one that is there
        else if (code && free && (k == '(' || k == '[' || k == '{' || ((k == '"' || k == '\'') && !wordy(was) && was != k)) && d->cursor == d->mark && !(k == '\'' && LANG[d->lang].flags & L_LIFE)) { char t[2] = {k, k == '"' || k == '\'' ? k : partner(k)}; if (type(*d, t, 2)) d->cursor = --d->mark; }
        else {
            if (k == '}' && d->cursor == d->mark) { // back to where its block began
                uint32_t a = d->line[line], n = 0;
                while (a + n < d->cursor && (str(*d)[a + n] == ' ' || str(*d)[a + n] == '\t')) n++;
                if (a + n == d->cursor && n) { uint32_t cut = str(*d)[d->cursor - 1] == '\t' ? 1 : n < static_cast<uint32_t>(d->tab) ? n : static_cast<uint32_t>(d->tab); d->mark = d->cursor - cut; }
            }
            type(*d, &k, 1);
            if (wordy(k)) suggest(*d);
        }
    }
    else return;
    if (k != KEY_UP && k != KEY_DOWN && k != KEY_PGUP && k != KEY_PGDN) d->want = columnOf(*d, d->cursor);
    follow();
}
}
