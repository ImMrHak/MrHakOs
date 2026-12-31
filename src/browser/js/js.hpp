#ifndef JS_HPP
#define JS_HPP

#include <stddef.h>
#include <stdint.h>
#include <heap.hpp>

// The JavaScript engine: source text to bytecode (js_compile.cpp), the machine that
// runs it with its memory (js_vm.cpp), and the built-in objects (js_lib.cpp, js_text.cpp,
// js_num.cpp). It knows nothing about pages; dom.cpp adds those.
//
// These files are the only ones in the kernel that use floating point. That is safe
// because interrupt handlers do not, and tasks are switched by a function call, across
// which the compiler keeps nothing in floating-point registers.

// ---------------------------------------------------------------------------
// Values: 64 bits, either a double or a tag in the top 16 bits and 48 bits of contents
// ---------------------------------------------------------------------------
struct JsV { uint64_t u; bool operator==(JsV o) const { return u == o.u; } bool operator!=(JsV o) const { return u != o.u; } };
enum : uint16_t { TAG_CELL = 0xFFF9, TAG_INT, TAG_WORD, TAG_STR, TAG_OBJ, TAG_SYM, TAG_BIG };

struct Cell { uint8_t kind, mark, a, b; uint32_t n; };  // everything the collector owns starts like this
enum CellKind : uint8_t { C_FREE, C_STR, C_SYM, C_OBJ, C_ENV, C_CODE, C_PAIR, C_BIG, C_FRAME, C_SOURCE };

static inline JsV tagged(uint16_t tag, uint64_t bits) { return {static_cast<uint64_t>(tag) << 48 | bits}; }
static inline uint16_t tagOfV(JsV v) { return static_cast<uint16_t>(v.u >> 48); }
static const JsV UNDEF = {0xFFFB000000000000ull}, NUL = {0xFFFB000000000001ull}, FALSE_ = {0xFFFB000000000002ull}, TRUE_ = {0xFFFB000000000003ull},
    HOLE = {0xFFFB000000000004ull},     // a gap in an array; "no value" in arguments of our own functions
    UNINIT = {0xFFFB000000000005ull};   // a let or const before its declaration ran
static inline bool isDouble(JsV v) { return v.u < 0xFFF9000000000000ull; }
static inline bool isInt(JsV v) { return tagOfV(v) == TAG_INT; }
static inline bool isNumber(JsV v) { return v.u < 0xFFFB000000000000ull && tagOfV(v) != TAG_CELL; }
static inline bool isStr(JsV v) { return tagOfV(v) == TAG_STR; }
static inline bool isObj(JsV v) { return tagOfV(v) == TAG_OBJ; }
static inline bool isSym(JsV v) { return tagOfV(v) == TAG_SYM; }
static inline bool isBig(JsV v) { return tagOfV(v) == TAG_BIG; }
static inline bool isBool(JsV v) { return v == TRUE_ || v == FALSE_; }
static inline bool isNullish(JsV v) { return v == UNDEF || v == NUL; }
static inline bool isCell(JsV v) { return tagOfV(v) == TAG_CELL || tagOfV(v) >= TAG_STR; }
static inline int32_t intOf(JsV v) { return static_cast<int32_t>(static_cast<uint32_t>(v.u)); }
static inline void* ptrOf(JsV v) { return reinterpret_cast<void*>(static_cast<uintptr_t>(v.u & 0xFFFFFFFFFFFFull)); }
static inline JsV ofInt(int32_t i) { return tagged(TAG_INT, static_cast<uint32_t>(i)); }
static inline JsV ofBool(bool b) { return b ? TRUE_ : FALSE_; }
static inline double doubleOf(JsV v) { double d; __builtin_memcpy(&d, &v.u, 8); return d; }
static inline JsV ofDouble(double d) { // whole numbers become ints, all NaNs the same one
    if (d >= -2147483648.0 && d <= 2147483647.0) { int32_t i = static_cast<int32_t>(d); if (i == d && (i || !__builtin_signbit(d))) return ofInt(i); }
    JsV v; __builtin_memcpy(&v.u, &d, 8);
    if (d != d) v.u = 0x7FF8000000000000ull;
    return v;
}
static inline double numOf(JsV v) { return isInt(v) ? intOf(v) : doubleOf(v); } // isNumber() must hold

// ---------------------------------------------------------------------------
// Strings and symbols
// ---------------------------------------------------------------------------
enum : uint8_t { S_WIDE = 1, S_ATOM = 2, S_ROPE = 4, S_OWN = 8 };   // S_OWN: `p` is a heap block of its own
static const uint32_t NO_INDEX = 0xFFFFFFFF, MOST_STRING = 1u << 28;
struct Str : Cell {             // a: S_ flags, n: length in UTF-16 units
    uint32_t hash, index;       // atoms: the array index they spell, or NO_INDEX
    union {
        struct { Str *left, *right; };  // S_ROPE: joined only when somebody looks
        struct { const void* p; Str* nextAtom; };
    };
    const uint8_t* narrow() const { return static_cast<const uint8_t*>(p); }
    const uint16_t* wide() const { return static_cast<const uint16_t*>(p); }
    uint16_t at(uint32_t i) const { return a & S_WIDE ? wide()[i] : narrow()[i]; } // not for ropes
};
struct Sym : Cell { Str* text; };               // a: 1 = a #private name, 2 = made by Symbol.for
static inline JsV of(Str* s) { return tagged(TAG_STR, reinterpret_cast<uintptr_t>(s)); }
static inline JsV of(Sym* s) { return tagged(TAG_SYM, reinterpret_cast<uintptr_t>(s)); }
static inline Str* strOf(JsV v) { return static_cast<Str*>(ptrOf(v)); }
static inline Sym* symOf(JsV v) { return static_cast<Sym*>(ptrOf(v)); }

// ---------------------------------------------------------------------------
// Compiled functions
// ---------------------------------------------------------------------------
// name, bytes after the opcode, change of the stack height (99: depends on the operand)
#define JS_OPS(X) \
    X(UNDEF, 0, 1) X(NUL, 0, 1) X(TRUE, 0, 1) X(FALSE, 0, 1) X(HOLE, 0, 1) X(INT8, 1, 1) X(INT, 4, 1) X(CONST, 4, 1) \
    X(DUP, 0, 1) X(DUP2, 0, 2) X(POP, 0, -1) X(NIP, 0, -1) X(NIP2, 0, -2) X(SWAP, 0, 0) X(ROT3, 0, 0) X(ROT4, 0, 0) X(PICK, 1, 1) \
    X(GETLOC, 2, 1) X(PUTLOC, 2, -1) X(GETLOCC, 6, 1) X(PUTLOCC, 6, -1) X(CLEARLOC, 2, 0) \
    X(GETENV, 4, 1) X(PUTENV, 4, -1) X(GETENVC, 8, 1) X(PUTENVC, 8, -1) X(PUSHENV, 2, 0) X(POPENV, 0, 0) X(COPYENV, 0, 0) \
    X(GETGLOB, 4, 1) X(GETGLOBU, 4, 1) X(PUTGLOB, 4, -1) X(DEFVAR, 4, 0) X(DEFLEX, 5, 0) X(INITLEX, 4, -1) X(GETMOD, 4, 1) X(BADCONST, 4, 0) \
    X(THIS, 0, 1) X(GLOBAL, 0, 1) X(CALLEE, 0, 1) X(NEWTARGET, 0, 1) X(ARGS, 0, 1) X(REST, 2, 1) X(ARGCOUNT, 2, 1) \
    X(GETFIELD, 4, 0) X(GETMETHOD, 4, 1) X(PUTFIELD, 4, -1) X(GETELEM, 0, -1) X(GETELEM2, 0, 1) X(GETMETHODEL, 0, 0) X(PUTELEM, 0, -2) X(DELETE, 0, -1) X(TOKEY, 0, 0) \
    X(GETPRIV, 4, 0) X(PUTPRIV, 4, -1) X(DEFPRIV, 5, -1) X(HASPRIV, 4, 0) X(GETSUPER, 0, 0) X(PUTSUPER, 0, -1) \
    X(OBJECT, 0, 1) X(ARRAY, 0, 1) X(APPEND, 0, -1) X(SPREAD, 0, -1) X(INITFIELD, 4, -1) X(INITELEM, 0, -2) X(INITACC, 1, -2) X(INITPROTO, 0, -1) X(COPYPROPS, 0, -1) X(RESTPROPS, 1, 99) \
    X(CLOSURE, 4, 1) X(CLASS, 1, 0) X(METHOD, 1, -2) X(FIELDS, 0, -1) X(STATICS, 0, -1) X(DEFFIELD, 0, -2) X(REGEX, 8, 1) X(TEMPLATE, 4, 1) \
    X(CALL, 2, 99) X(CALLSPREAD, 0, -2) X(NEW, 2, 99) X(NEWSPREAD, 0, -1) X(SUPERCALL, 0, -1) X(IMPORT, 0, 0) X(IMPORTMETA, 0, 1) \
    X(JMP, 4, 0) X(JT, 4, -1) X(JF, 4, -1) X(JTKEEP, 4, -1) X(JFKEEP, 4, -1) X(JNNKEEP, 4, -1) X(JNULL, 4, 0) X(JNULL2, 4, 0) X(JDEF, 4, -1) X(GOSUB, 4, 0) X(RETSUB, 0, -1) \
    X(THROW, 0, -1) X(RETURN, 0, -1) \
    X(FORIN, 0, 0) X(FORINNEXT, 4, 1) X(ITER, 0, 1) X(AITER, 0, 1) X(ITERNEXT, 4, 1) X(ITERVALUE, 0, 1) X(ITERREST, 0, 1) X(ITERCLOSE, 0, -2) X(ITERCLOSEX, 0, 0) X(ITERCALL, 0, 1) X(ITERCHECK, 4, 0) \
    X(INITYIELD, 0, 0) X(YIELD, 1, 1) X(AWAIT, 0, 0) X(STARCALL, 0, 0) X(STARCHECK, 4, -1) \
    X(ADD, 0, -1) X(SUB, 0, -1) X(MUL, 0, -1) X(DIV, 0, -1) X(MOD, 0, -1) X(POW, 0, -1) X(SHL, 0, -1) X(SHR, 0, -1) X(USHR, 0, -1) X(AND, 0, -1) X(OR, 0, -1) X(XOR, 0, -1) \
    X(LT, 0, -1) X(GT, 0, -1) X(LE, 0, -1) X(GE, 0, -1) X(EQ, 0, -1) X(NE, 0, -1) X(SEQ, 0, -1) X(SNE, 0, -1) X(IN, 0, -1) X(INSTANCEOF, 0, -1) X(WITH, 0, -1) \
    X(NEG, 0, 0) X(PLUS, 0, 0) X(NOT, 0, 0) X(BNOT, 0, 0) X(TYPEOF, 0, 0) X(INC, 0, 0) X(DEC, 0, 0) X(TONUMERIC, 0, 0) X(TOSTRING, 0, 0)
enum Op : uint8_t {
#define X(name, bytes, change) OP_##name,
    JS_OPS(X)
#undef X
    OPS
};
enum : uint16_t { FN_STRICT = 1, FN_ARROW = 2, FN_ASYNC = 4, FN_GENERATOR = 8, FN_METHOD = 16, FN_CLASS = 32, FN_DERIVED = 64, FN_MODULE = 128, FN_SCRIPT = 256, FN_EVAL = 512, FN_FIELDS = 1024 };

struct Source : Cell { char* text; char* url; uint32_t line; JsV module; uint32_t* starts; uint32_t lines; }; // n: length; line: where it starts in its file; module: what it belongs to
struct Handler { uint32_t from, to, at; uint16_t height, env; };
struct Position { uint32_t at, pos; };                          // code offset, source offset
// What a module asks for and offers. from: the address of another module as written.
enum LinkKind : uint8_t { L_REQUEST, L_IMPORT, L_IMPORTALL, L_EXPORT, L_REEXPORT, L_STAR, L_STARAS };
struct Link { LinkKind kind; uint16_t slot; Str *name, *from, *there; }; // name: the local one (imports) or the offered one; there: its name in `from`
struct Code : Cell {
    uint8_t* ops; uint32_t opCount;
    JsV* consts; uint32_t constCount;
    Handler* handlers; uint32_t handlerCount;
    Position* positions; uint32_t positionCount;
    Link* links; uint32_t linkCount;
    uint16_t flags, params, length, locals, height;             // params: how many are copied to the first locals; length: what .length says
    Str* name;
    Source* source; uint32_t from, to;
};
static inline JsV of(Code* c) { return tagged(TAG_CELL, reinterpret_cast<uintptr_t>(c)); }

struct Vm;
// Null with an exception waiting if the text is not valid. `flags`: FN_SCRIPT, FN_MODULE or FN_EVAL.
Code* jsCompile(Vm& vm, Source* source, uint16_t flags);
// For new Function(): the text is "(function anonymous(...) {...})"; it is run as FN_EVAL.

// ---------------------------------------------------------------------------
// What the compiler needs from the others
// ---------------------------------------------------------------------------
Str* jsNarrow(Vm& vm, const char* t, size_t n);                 // Latin-1
Str* jsWide(Vm& vm, const uint16_t* t, size_t n);               // made narrow if possible
Str* jsUtf8(Vm& vm, const char* t, size_t n);
Str* jsAtom(Vm& vm, Str* s);                                    // the one string of its kind: compared by address
Str* jsAtom(Vm& vm, const char* t);
Sym* jsSymbol(Vm& vm, Str* text, uint8_t kind = 0);
JsV jsBigFrom(Vm& vm, const char* digits, size_t n, int base);
double jsReadNumber(const char* t, size_t n, size_t* used);     // decimal, as in source text
void* jsCell(Vm& vm, CellKind kind, size_t bytes);              // zeroed after the header; null with an exception when out of memory
JsV jsThrow(Vm& vm, int kind, const char* format, ...) __attribute__((format(printf, 3, 4))); // returns UNDEF
enum { E_ERROR, E_TYPE, E_RANGE, E_SYNTAX, E_REFERENCE, E_URI, E_EVAL };
bool jsLowStack();                                              // little room left on the machine's stack
void jsHold(Vm& vm, int by);                                    // +1: no collection until -1
void jsSyntaxAt(Vm& vm, Source* s, uint32_t pos);               // adds the place to the waiting exception

// ---------------------------------------------------------------------------
// Objects
// ---------------------------------------------------------------------------
enum : uint32_t { P_WRITE = 1, P_ENUM = 2, P_CONFIG = 4, P_ALL = 7, P_METHOD = 5, P_ACCESSOR = 8 }; // P_ACCESSOR: the value is a Pair of functions
struct Prop { JsV key, v; uint32_t fl, spare; };        // key: an int >= 0, an atom or a symbol; HOLE when deleted
struct Pair : Cell { JsV a, b; };
struct Env : Cell { Env* up; JsV* v; JsV own[1]; };     // variables that outlive their function; a = 1: v is a heap block
enum ObjClass : uint8_t { O_PLAIN, O_ARRAY, O_FUNCTION, O_NATIVE, O_BOUND, O_ERROR, O_BOOLEAN, O_NUMBER, O_STRING, O_SYMBOL, O_BIGINT, O_DATE, O_REGEXP,
    O_MAP, O_SET, O_WEAKMAP, O_WEAKSET, O_WEAKREF, O_PROMISE, O_GENERATOR, O_PROXY, O_ARGUMENTS, O_ITERATOR, O_FORIN, O_BUFFER, O_TYPED, O_VIEW, O_NAMESPACE, O_HOST };
enum : uint8_t { OF_FIXED = 1, OF_SEALED = 2, OF_FROZEN = 4, OF_LAZY = 8, OF_CALL = 16, OF_NEW = 32, OF_ONCE = 64 }; // OF_SEALED, OF_FROZEN: of the elements; OF_LAZY: name, length and prototype are made when asked for

struct Obj;
struct Args { JsV self; JsV* v; int n; JsV target; Obj* callee; JsV operator[](int i) const { return i < n ? v[i] : UNDEF; } }; // target: new.target
typedef JsV (*Native)(Vm& vm, Args& a);
struct Desc { JsV v, get, set; uint32_t fl, has; };      // has: P_ bits that were given; P_HASVALUE...
enum : uint32_t { P_HASVALUE = 16, P_HASGET = 32, P_HASSET = 64 };
// Objects whose properties are not simply stored. Each returns true if it dealt with the key.
struct Exotic {
    bool (*get)(Vm&, Obj*, JsV key, Desc* out);         // own property
    bool (*put)(Vm&, Obj*, JsV key, JsV v, bool* ok);   // assignment
    bool (*remove)(Vm&, Obj*, JsV key, bool* ok);
    void (*keys)(Vm&, Obj*, Buffer& out);               // JsV each
    void (*mark)(Vm&, Obj*);
    void (*drop)(Vm&, Obj*);                            // the object goes
};
struct Obj : Cell {                                     // a: ObjClass, b: OF_ flags, n: entries in props, with deleted ones
    Obj* proto;
    Prop* props;
    uint32_t* index;                                    // hash table over props, once there are many
    uint32_t cap, indexSize;
    JsV* elems;                                         // 0, 1, 2 ... of arrays and of objects used as such; HOLE = none
    uint32_t elemN, elemCap;
    const Exotic* ex;
    union {
        struct { uint32_t len; } arr;
        struct { Code* code; Env* env; Obj *home, *fields; } fn; // home: where `super` looks; fields: sets those of a class
        struct { Native call; int32_t magic, length; JsV data; Str* name; } nat; // magic: tells apart what shares one function
        struct { JsV f, self, args; } bound;
        struct { JsV s[4]; } slot;
        struct { double time; } date;
        struct { void* p; void* q; JsV v, w; } host;
    };
};
static inline JsV of(Obj* o) { return tagged(TAG_OBJ, reinterpret_cast<uintptr_t>(o)); }
static inline Obj* objOf(JsV v) { return static_cast<Obj*>(ptrOf(v)); }
static inline bool isClass(JsV v, ObjClass c) { return isObj(v) && objOf(v)->a == c; }
static inline bool callable(JsV v) { return isObj(v) && objOf(v)->b & OF_CALL; }

struct Gen : Cell {                                     // a function that can wait: its frame lives here. kind C_FRAME
    Code* code; Obj* func; JsV self, target;
    JsV *area, *args; uint32_t areaN; int argc;
    uint32_t sp, pc; Env* env;
    uint8_t state, why;                                 // state: 0 not begun, 1 waits, 2 runs, 3 over; why it stopped: 0 return, 1 yield, 2 await, 3 yield* hands on
    JsV promise;                                        // async functions: what the caller got
    JsV queue;                                          // async generators: requests, an array of [how, value, promise]
};

struct Frame { Frame* up; Code* code; const uint8_t* pc; Obj* func; JsV* base; };
enum Proto : uint8_t { PR_OBJECT, PR_FUNCTION, PR_ARRAY, PR_STRING, PR_NUMBER, PR_BOOLEAN, PR_SYMBOL, PR_BIGINT, PR_ERROR, PR_TYPEERROR, PR_RANGEERROR, PR_SYNTAXERROR, PR_REFERENCEERROR, PR_URIERROR, PR_EVALERROR,
    PR_DATE, PR_REGEXP, PR_MAP, PR_SET, PR_WEAKMAP, PR_WEAKSET, PR_WEAKREF, PR_PROMISE, PR_ITERATOR, PR_ASYNCITERATOR, PR_ITER, PR_GENERATOR, PR_ASYNCGENERATOR, PR_BUFFER, PR_VIEW, PR_TYPED, PR_TYPED0, PR_TYPEDLAST = PR_TYPED0 + 10,
    PR_AGGREGATE, PR_GENFUNCTION, PR_ASYNCFUNCTION, PR_HOST, PROTOS = PR_HOST + 96 };
#define JS_ATOMS(X) X(length) X(name) X(prototype) X(constructor) X(message) X(stack) X(cause) X(value) X(done) X(next) X(get) X(set) X(writable) X(enumerable) X(configurable) \
    X(toString) X(valueOf) X(toJSON) X(then) X(index) X(input) X(groups) X(lastIndex) X(callee) X(raw) X(undefined) X(object) X(function) X(number) X(string) X(boolean) X(symbol) X(bigint) \
    X(url) X(default) X(proxy) X(revoke) X(errors) X(status) X(reason) X(exec) X(flags) X(source) X(resolve) X(promise) X(reject) X(size) X(has) X(keys) X(add) X(call) X(apply) X(bind)
#define JS_SYMBOLS(X) X(iterator) X(asyncIterator) X(hasInstance) X(toPrimitive) X(toStringTag) X(species) X(isConcatSpreadable) X(unscopables) X(match) X(matchAll) X(replace) X(search) X(split)

struct Job { void (*run)(Vm&, JsV* a); JsV a[4]; };     // microtasks
struct JsPage;
struct Vm {
    // Memory
    JsPage *pages, *spare; Cell* freeCells[12]; uint8_t** pageTable; uint32_t pageTableSize, pageCount;
    size_t bytes, live, limit;                          // bytes: used since the last collection; limit: of everything
    struct Keys* keys;
    int hold; uintptr_t stackTop; Cell** marks; uint32_t markN, markCap; bool lost;
    Str** atoms; uint32_t atomCount, atomSize;
    // Running
    JsV *stack, *sp, *stackEnd; Frame* frame;
    JsV exc; bool thrown, killed;                       // killed: the script was stopped, nothing catches that
    int32_t ticks; uint32_t depth;
    Obj *global, *lex, *protos[PROTOS]; JsV privates;
    Buffer jobs; uint32_t jobAt;
    JsV roots[32]; int rootCount;
    JsV symbols; uint32_t seed, classes, getters;                    // getters: P_ flags of those jsGetter() makes
    // Supplied by the page
    void* host;
    bool (*tick)(Vm&);                                  // from time to time while a script runs; true = stop it
    void (*mark)(Vm&);                                  // jsMark() what the page holds
    JsV (*missing)(Vm&, JsV name);                      // a global that nobody made: elements by their id. UNDEF: there is none
    JsV (*import)(Vm&, Source* from, JsV address);      // import(): gives a promise
    void (*unhandled)(Vm&, JsV reason);
    double (*now)();                                    // milliseconds since 1970
    struct {
#define X(n) Str* n##_;
        JS_ATOMS(X)
#undef X
        Str *empty, *one[256];
    } at;
    struct {
#define X(n) Sym* n##_;
        JS_SYMBOLS(X)
#undef X
    } sym;
};
Vm* jsCreate(size_t limit);             // null when out of memory
void jsDestroy(Vm*& vm);
void jsEnter(Vm& vm);                   // before running anything from a new place on the stack
JsV jsRun(Vm& vm, const char* text, size_t n, const char* url, uint32_t line, uint16_t flags); // UNDEF with vm.thrown on errors
JsV jsRunCode(Vm& vm, Code* c, JsV self);
void jsJobs(Vm& vm);                    // run all microtasks
void jsAddJob(Vm& vm, void (*run)(Vm&, JsV*), JsV a, JsV b = UNDEF, JsV c = UNDEF, JsV d = UNDEF);
void jsCollect(Vm& vm);
void jsTrim(Vm& vm);             // also gives the empty memory back; only from outside of scripts
void jsMark(Vm& vm, JsV v);
void jsMark(Vm& vm, Cell* c);
JsV jsTake(Vm& vm);                     // the waiting exception; it waits no more
void jsText(Vm& vm, JsV v, Buffer& out); // UTF-8, never throws
void jsAddText(const Str* s, Buffer& out);

// Objects
Obj* jsObject(Vm& vm, Obj* proto, ObjClass c = O_PLAIN);
Obj* jsObject(Vm& vm);
Obj* jsArray(Vm& vm, uint32_t room = 0);
bool jsPush(Vm& vm, Obj* array, JsV v);
Obj* jsFunction(Vm& vm, Native f, const char* name, int length, int magic = 0, JsV data = UNDEF);
Obj* jsMethod(Vm& vm, Obj* on, const char* name, Native f, int length, int magic = 0); // also defines it
void jsGetter(Vm& vm, Obj* on, const char* name, Native get, Native set = nullptr, int magic = 0, JsV data = UNDEF);
JsV jsGet(Vm& vm, JsV base, JsV key);
JsV jsGetFrom(Vm& vm, Obj* o, JsV key, JsV receiver);
JsV jsGet(Vm& vm, JsV base, const char* name);
bool jsPut(Vm& vm, JsV base, JsV key, JsV v, bool strict = true); // false: thrown
bool jsPutIn(Vm& vm, Obj* o, JsV key, JsV v, JsV receiver); // false: refused, or thrown
bool jsPut(Vm& vm, JsV base, const char* name, JsV v);
bool jsHas(Vm& vm, Obj* o, JsV key);
bool jsOwn(Vm& vm, Obj* o, JsV key, Desc* d);           // also an Exotic
bool jsDefine(Vm& vm, Obj* o, JsV key, JsV v, uint32_t fl = P_ALL); // replaces whatever is there
bool jsDefineDesc(Vm& vm, Obj* o, JsV key, const Desc& d); // by the rules; false: refused
bool jsDelete(Vm& vm, Obj* o, JsV key);
// A list of names while other code may run: the collector looks at it, and it goes with its block.
struct Keys : Buffer {
    Vm& vm; Keys* up;
    explicit Keys(Vm& v) : vm(v), up(v.keys) { v.keys = this; }
    ~Keys() { vm.keys = up; release(); }
    Keys(const Keys&) = delete;
    Keys& operator=(const Keys&) = delete;
};
void jsKeys(Vm& vm, Obj* o, Buffer& out, bool strings, bool symbols); // own ones, in order, JsV each
Obj* jsProtoOf(Vm& vm, Obj* o);
bool jsSetProto(Vm& vm, Obj* o, Obj* proto);
bool jsPreventExtensions(Vm& vm, Obj* o);
bool jsExtensible(Vm& vm, Obj* o);
Obj* jsProtoFor(Vm& vm, JsV target, Proto usual);       // prototype for `new target`
uint32_t jsLength(Vm& vm, JsV o);                       // ToLength, at most 2^32 - 1
bool jsSetLength(Vm& vm, Obj* array, uint32_t n);
JsV jsKey(Vm& vm, JsV v);                               // as a property key
static inline JsV keyOf(Str* atom) { return atom->index == NO_INDEX ? of(atom) : ofInt(static_cast<int32_t>(atom->index)); }

// Conversions and operators
bool jsTrue(JsV v);
double jsNumber(Vm& vm, JsV v);
double jsInteger(Vm& vm, JsV v);        // truncated, NaN = 0
int32_t jsInt32(Vm& vm, JsV v);
int32_t jsInt32(double d);
Str* jsString(Vm& vm, JsV v);           // never null; empty when thrown
JsV jsPrimitive(Vm& vm, JsV v, int hint); // 0 any, 1 number, 2 string
Obj* jsToObject(Vm& vm, JsV v);         // null: thrown
bool jsStrict(JsV a, JsV b);
bool jsLoose(Vm& vm, JsV a, JsV b);
bool jsSame(JsV a, JsV b, bool zero);   // SameValue; zero: 0 and -0 are the same
Str* jsConcat(Vm& vm, Str* a, Str* b);
const Str* jsFlat(Vm& vm, const Str* s);
Str* jsSlice(Vm& vm, Str* s, uint32_t from, uint32_t to);
int jsCompare(const Str* a, const Str* b);
bool jsEqual(Vm& vm, const Str* a, const Str* b);
Str* jsTypeOf(Vm& vm, JsV v);
bool jsInstance(Vm& vm, JsV v, JsV f);

// Calls
// While only `elems` of an object is in use the compiler may forget the object itself, and then the
// collector frees both. Whoever hands out elems and lets other code run keeps the object with this.
struct Keep { Cell* c; explicit Keep(Cell* cell) : c(cell) {} ~Keep() { asm volatile("" : : "g"(c)); } Keep(const Keep&) = delete; Keep& operator=(const Keep&) = delete; };
JsV jsCall(Vm& vm, JsV f, JsV self, JsV* args = nullptr, int n = 0);
JsV jsCall(Vm& vm, JsV f, JsV self, JsV a);
JsV jsNew(Vm& vm, JsV f, JsV* args, int n, JsV target = UNDEF);
JsV jsInvoke(Vm& vm, JsV o, JsV key, JsV* args = nullptr, int n = 0);
struct Iter { JsV it, next; };
bool jsIter(Vm& vm, JsV from, Iter* i);
bool jsIterNext(Vm& vm, Iter* i, JsV* v);   // false: over, or thrown
void jsIterClose(Vm& vm, Iter* i);
JsV jsResult(Vm& vm, JsV v, bool done);     // {value, done}

// Functions that wait (js_async.cpp)
JsV jsResume(Vm& vm, Gen* g, int how, JsV v);   // runs it until it stops; g->why
JsV jsStartGen(Vm& vm, Gen* g);
Obj* jsPromise(Vm& vm);
void jsSettle(Vm& vm, Obj* promise, bool ok, JsV v);    // ok: resolve, which follows other promises
JsV jsPromiseOf(Vm& vm, JsV v);
JsV jsThen(Vm& vm, JsV promise, JsV ok, JsV bad);

// Modules (js_async.cpp). The page loads the texts: every address in jsModuleRequests must
// be linked, and theirs in turn, before the first one is run.
Obj* jsModule(Vm& vm, const char* text, size_t n, const char* url); // null: thrown. Also what `import * as` gives
void jsModuleRequests(Vm& vm, Obj* module, Buffer& out);            // JsV each: addresses as written
void jsModuleLink(Vm& vm, Obj* module, JsV address, Obj* target);
JsV jsModuleRun(Vm& vm, Obj* module);                               // after those it needs; a promise of the module

// Numbers (js_num.cpp)
int jsNumberText(double d, int radix, char* out);       // up to 1100 bytes for other radixes
int jsFixed(double d, int digits, int mode, char* out); // mode 0 toFixed, 1 toExponential, 2 toPrecision
double jsTextNumber(Vm& vm, const Str* s);              // ToNumber of a string
double jsMod(double a, double b);
double jsPow(double a, double b);
double jsFloor(double d);
JsV jsBig(Vm& vm, JsV v);                               // ToBigInt
JsV jsBigOp(Vm& vm, Op op, JsV a, JsV b);
JsV jsBigFromDouble(Vm& vm, double d);
int jsBigCompare(JsV a, JsV b);
int jsBigCompareNumber(JsV a, double b);                // 2: not comparable
double jsBigToDouble(JsV a);
Str* jsBigText(Vm& vm, JsV a, int radix);
bool jsBigZero(JsV a);
uint64_t jsBigBits(JsV a);                              // the lowest 64, two's complement

void jsLibrary(Vm& vm); void jsLibText(Vm& vm); void jsLibNumber(Vm& vm); void jsLibAsync(Vm& vm); void jsLibData(Vm& vm); // fill the global object
void jsMarkRegex(Vm& vm, Obj* o); void jsDropRegex(Obj* o);

#endif
