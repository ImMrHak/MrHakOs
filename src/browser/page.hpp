#ifndef PAGE_HPP
#define PAGE_HPP

#include <stddef.h>
#include <stdint.h>
#include <heap.hpp>

// The engine of the browser: HTML and CSS to a list of things to draw. It knows
// nothing about the network, the screen or scripts (dom.cpp), and treats every page
// as hostile: all sizes and depths are limited. No floating point.

// Memory that lives as long as one page.
struct Arena {
    struct Block { Block* next; size_t used, cap; };
    Block* first = nullptr;
    size_t total = 0, limit = 96u << 20;
    void* get(size_t n);                    // zeroed, or null
    char* copy(const char* t, size_t n);    // adds a zero
    void release();
    template <typename T> T* make() { return static_cast<T*>(get(sizeof(T))); }
};

#define TAGS(X) X(A) X(ABBR) X(ADDRESS) X(AREA) X(ARTICLE) X(ASIDE) X(AUDIO) X(B) X(BASE) X(BIG) X(BLOCKQUOTE) X(BODY) X(BR) X(BUTTON) \
    X(CANVAS) X(CAPTION) X(CENTER) X(CITE) X(CODE) X(COL) X(COLGROUP) X(DD) X(DEL) X(DETAILS) X(DFN) X(DIALOG) X(DIR) X(DIV) X(DL) X(DT) \
    X(EM) X(EMBED) X(FIELDSET) X(FIGCAPTION) X(FIGURE) X(FONT) X(FOOTER) X(FORM) X(FRAME) X(FRAMESET) X(H1) X(H2) X(H3) X(H4) X(H5) X(H6) \
    X(HEAD) X(HEADER) X(HR) X(HTML) X(I) X(IFRAME) X(IMG) X(INPUT) X(INS) X(KBD) X(LABEL) X(LEGEND) X(LI) X(LINK) X(MAIN) X(MAP) X(MARK) \
    X(MENU) X(META) X(METER) X(NAV) X(NOFRAMES) X(NOSCRIPT) X(OBJECT) X(OL) X(OPTGROUP) X(OPTION) X(P) X(PICTURE) X(PRE) X(PROGRESS) \
    X(Q) X(S) X(SAMP) X(SCRIPT) X(SECTION) X(SELECT) X(SMALL) X(SOURCE) X(SPAN) X(STRIKE) X(STRONG) X(STYLE) X(SUB) X(SUMMARY) X(SUP) \
    X(SVG) X(TABLE) X(TBODY) X(TD) X(TEMPLATE) X(TEXTAREA) X(TFOOT) X(TH) X(THEAD) X(TIME) X(TITLE) X(TR) X(TRACK) X(TT) X(U) X(UL) \
    X(VAR) X(VIDEO) X(WBR) X(XMP)
enum Tag : uint8_t {
    T_NONE, // text
#define X(n) T_##n,
    TAGS(X)
#undef X
    T_OTHER, T_COMMENT, T_FRAGMENT, T_DOCUMENT // the last three are no elements
};
static inline bool isElement(Tag t) { return t && t <= T_OTHER; }

struct Attr { const char* name; const char* value; Attr* next; };
struct Style;
struct Picture32 { uint32_t* px; int w, h, ownW, ownH; bool clear; uint8_t* source; size_t sourceLen; bool loose; }; // 0xAARRGGBB; ownW, ownH: before scaling; clear: some of it is transparent; loose: a drawing that says its proportions but no size; source: of a drawing, to make it anew in another size

// What the user typed or chose. Lives outside the arena's zeroed copies, so it
// survives a new layout.
// A value that a script has set and that is too long for `text` lies in the attribute LONG_VALUE, a name
// no page can write; then `changed` is false and `text` holds only its beginning.
static const char LONG_VALUE[] = " value";
struct Field { char text[1024]; uint16_t len; uint16_t cursor; bool checked; uint16_t chosen; bool changed; };

enum : uint8_t { E_HOT = 1, E_FOCUS = 2, E_WITHIN = 4 }; // the mouse is over it; it, or something in it, gets the keys
struct Elem {
    Tag tag;
    bool link;                  // inside or itself a link: shown as clickable
    bool sized;                 // minW and maxW are known
    bool open;                  // details
    const char* name;           // of the element, small letters
    Elem *parent, *first, *last, *next, *prev;
    const char* text;           // T_NONE
    const char* shown;          // it in capitals or the like, made with the style; null: as it is
    uint32_t len;
    Attr* attrs;
    const char *id, *classes;
    const char* known;          // the classes that `mask` was made for
    uint64_t mask;              // a bit for each: most rules are ruled out by it
    Style* style;
    int minW, maxW;
    Field* field;
    Picture32* image;           // null: none, or not there yet
    bool wanted;                // the image was asked for
    int32_t top, left, boxW, boxH; // where it lies on the page; see boxOf()
    bool boxed;                 // those are known
    bool made;                  // by the layout, for itself
    bool svg, begun;            // begun: this script ran or never will
    uint8_t state;              // E_ bits
    uint8_t stale;              // C_ bits: what cssUpdate() has to do here
    uint8_t loads;              // pictures, for scripts: 1 on its way, 2 there, 3 failed
    Elem* content;              // of a template: a T_FRAGMENT whose parent is the template
    void* js;                   // what scripts hold
    struct Player* player;      // of a <video> or <audio>; see player.hpp
    Elem* shadow;               // a tree that is shown in place of the children; of that tree's T_FRAGMENT: the element it belongs to
    Elem *slot, *nextIn;        // the <slot> of such a tree that shows this child, and what comes after it there
    Elem* given;                // of a <slot>: the first that it shows
    bool hid;                   // this slot itself is not shown
    uint32_t gave;              // what that was, to see a change
    uint32_t asked;             // when that was last looked at
    uint32_t had;               // which :has() were true for it
    int place;                  // counted through the tree by the layout
    Elem* extra[2];             // ::before and ::after; in the tree only while it is laid out; without a style: not there
    bool listed;                // in Page::hosts
    struct SheetUse* uses;      // of the root of a shadow tree: its sheets
    int roomW, roomH;           // of a container: the space in it, as last laid out; 0: not known
    bool isRoom, roomAsked;     // in Page::rooms; some style depends on its size
    bool framed;                // an <iframe> that shows a page of its own: see Page::paintFrame
};
const char* attrOf(const Elem* n, const char* name); // null if missing

// Lengths: px + percent of something. Not set = auto or none.
struct Len { int32_t px; int32_t part; bool set; int of(int base) const { return px + static_cast<int>(static_cast<int64_t>(base) * part / 10000); } };
enum Display : uint8_t { D_INLINE, D_NONE, D_BLOCK, D_INLINE_BLOCK, D_LIST, D_FLEX, D_INLINE_FLEX, D_GRID, D_INLINE_GRID, D_TABLE, D_INLINE_TABLE, D_ROW, D_GROUP, D_CELL, D_CAPTION, D_COLUMN, D_CONTENTS };
enum : uint8_t { F_BOLD = 1, F_ITALIC = 2, F_MONO = 4, F_UNDER = 8, F_STRIKE = 16 };
enum : uint8_t { AL_START, AL_CENTER, AL_END, AL_STRETCH, AL_BETWEEN, AL_AROUND, AL_AUTO, AL_BASE };
enum : uint8_t { W_NORMAL, W_NOWRAP, W_PRE, W_PREWRAP, W_PRELINE };
enum : uint8_t { V_BASE, V_TOP, V_MIDDLE, V_BOTTOM, V_SUB, V_SUPER, V_TEXTTOP, V_TEXTBOTTOM };
enum : uint8_t { P_STATIC, P_RELATIVE, P_ABSOLUTE };
// What is drawn behind a box, or cuts its colour out.
struct Blend { static const int MOST = 12; int count; int32_t dx, dy; uint32_t color[MOST]; int16_t at[MOST], px[MOST]; }; // a gradient towards dx, dy (thousandths); at: thousandths, NOWHERE: not said; px: and so many pixels
static const int16_t NOWHERE = -32768;
struct Fit { const char *url, *base; Blend* blend; Len x, y, w, h; uint8_t how, again; Picture32* pic; }; // how: 0 its own size, 1 cover, 2 contain, 3 w and h; again: 1 across, 2 down
// What was said about the lines and areas of a drawing, for this element itself.
enum : uint32_t { PEN_FILL = 1, PEN_STROKE = 2, PEN_WIDTH = 4, PEN_FILLPART = 8, PEN_STROKEPART = 16, PEN_RULE = 32, PEN_CLIPRULE = 64, PEN_CAP = 128, PEN_JOIN = 256, PEN_MITER = 512, PEN_DASH = 1024, PEN_DASHAT = 2048, PEN_ANCHOR = 4096,
    PEN_FONT = 8192, PEN_COLOR = 16384, PEN_STOP = 32768, PEN_STOPPART = 65536, PEN_HIDDEN = 131072 };
enum : uint8_t { PEN_SOLID, PEN_NONE, PEN_CURRENT, PEN_URL };
struct Pen {
    uint32_t has, fill, stroke, stop;
    uint8_t fillHow, strokeHow, cap, join, anchor;  // cap: 1 round, 2 square; join: 1 round, 2 bevel; anchor: 1 middle, 2 end
    bool odd, clipOdd, stopCurrent;
    int32_t width, widthPart, miter, dashAt, fillPart, strokePart, stopPart; // thousandths
    const char *fillUrl, *strokeUrl, *dash, *clip, *mask;
};
struct Var { const char* name; const char* value; Var* next; };

struct Style {
    // Inherited
    uint32_t color;
    int32_t fontSize, lineHeight;   // lineHeight: px, or negative: -factor * 256
    uint8_t face;                   // F_BOLD, F_ITALIC, F_MONO
    uint8_t align, white, list, transform; // list: 0 none, 1 disc, 2 circle, 3 square, 4 numbers, 5 letters, 6 capitals, 7 roman; transform: 1 upper, 2 lower, 3 first letters
    bool hidden, noBreak, rtl;
    bool through;                   // clicks go to what lies below
    int32_t indent, cellSpacing;
    Var* vars;
    const Elem* room;               // the container that its sizes go by, if any
    // Not inherited
    bool noRing;                    // outline: none
    bool inLine;                    // its display was one of those that stand in a line, before the position changed it
    bool letters;                   // background-clip: text, the background shows only through the letters
    bool oldBox, boxDown;           // display: -webkit-box, and whether its parts stand below each other
    uint8_t clamp;                  // -webkit-line-clamp: only so many lines are shown; 0 all
    uint8_t contains;               // container-type: 1 for widths, 2 for heights as well
    const char* roomName;
    uint8_t lines;                  // F_UNDER, F_STRIKE; drawn below all children
    Display display;
    uint8_t position, side, clear, vertical; // side: 1 left, 2 right; clear: 1 left, 2 right, 3 both
    bool scroll;                    // scrolls in other browsers; here it is as large as its contents
    bool borderBox, clip, column, reverse, wrap, wipe, gradient, fixed, sticky, faint, masked; // clip: hides what does not fit; wipe: shows nothing at all
    uint32_t background;            // 0xAARRGGBB
    Len margin[4], padding[4];      // top, right, bottom, left; margins: not set = auto
    int32_t border[4];
    uint32_t borderColor[4];
    uint8_t borderStyle[4];         // 0 = none
    int32_t radius;
    Len width, height, minWidth, maxWidth, minHeight, maxHeight, inset[4], basis;
    int32_t grow, shrink;           // thousandths
    uint8_t justify, items, self, content;
    int32_t order, z;
    uint16_t opacity;               // 0..256
    bool zSet, moved, animated, svg; // moved: by shiftX, shiftY; svg: part of a drawing
    Len shiftX, shiftY, fromX, fromY; // from: what scaling starts at; unset: the middle
    int32_t moreX, moreY;           // scaled by 1 + this / 1000
    Fit *back, *cut;
    Pen* pen;
    Len gapX, gapY;
    const char* says; uint32_t saysLen; // content: of ::before and ::after
    const char *columns, *areas, *area, *gridColumn, *gridRow; // as written
    int32_t aspect;                  // aspect-ratio: the width for a height of 1000; 0: none
    bool aspectOwn;                  // a picture keeps its own shape
    const char *rowTracks, *autoCols, *autoRows;
    uint8_t itemsAcross, selfAcross; // justify-items, justify-self
    bool gridDown;                   // one column after the other
};

struct Rule;
struct Sheet;
struct Compound;
struct Selector;

// One thing to draw. Coordinates are those of the page.
enum ItemKind : uint8_t { I_NONE, I_TEXT, I_BOX, I_BORDER, I_IMAGE, I_FIELD, I_DOT, I_SPOT, I_BACK, I_CUT }; // I_SPOT: draws nothing, says where a box is; edge[0]: hidden
struct Item {
    ItemKind kind;
    uint8_t face, lines, alpha;     // alpha: 255 all of it
    uint16_t layer;                 // while painting: larger is above
    int16_t clip;                   // index into clips, -1 = none
    uint16_t size;                  // of the letters
    int32_t x, y, w, h, base;       // base: from y down to the line the letters stand on; I_BACK and I_CUT: base and len say how the picture is scaled, 1 + this / 1000 across and down
    uint32_t color;
    uint16_t radius;
    uint8_t edge[4];                // I_BORDER; I_TEXT: the first says that its lines run to the left
    const char* text;
    uint32_t len;
    Elem* node;
};
struct Clip { int32_t x0, y0, x1, y1; };

// Many shadow trees have the same styles: read once, the rules are copied.
struct SheetMemo { uint32_t hash; size_t len; const char* base; const void* group; }; // a sheet of shadow trees: read once, however many use it
struct SheetUse { const void* group; uint32_t place; SheetUse* next; };
template <typename T> struct List { // grows; add() returns null when out of memory
    T* at = nullptr;
    int n = 0, cap = 0;
    T* add() {
        if (n == cap) {
            int more = cap ? cap * 2 : 64;
            if (more > 1 << 20) return nullptr;
            T* t = static_cast<T*>(krealloc(at, static_cast<size_t>(more) * sizeof(T)));
            if (!t) return nullptr;
            at = t;
            cap = more;
        }
        T* t = at + n++;
        for (size_t i = 0; i < sizeof(T); i++) reinterpret_cast<uint8_t*>(t)[i] = 0;
        return t;
    }
    void release() { kfree(at); at = nullptr; n = cap = 0; }
};

struct Page {
    Arena arena;                    // the tree
    Arena look;                     // styles, made anew by lookFresh()
    bool scripts = false;           // they run here: keep their text and comments, skip <noscript>
    uint8_t stateRules = 0;         // E_ bits that a rule asks for
    List<Elem*> wraps;              // of the layout
    List<Elem*> shadows;            // elements that have, or had, a tree of their own
    List<Elem*> slotted;            // slots that show something else now; for scripts
    List<Elem*> givers;             // slots with something to show
    bool slotsStale = false;
    const void* group = nullptr;    // of the sheet that is being read, if it is for shadow trees
    Elem* scope = nullptr;          // the shadow tree that a sheet being added is for
    Style* nothing = nullptr;       // of all that is not shown
    List<SheetMemo> memo;
    List<Elem*> rooms;              // are, or were, containers
    List<Elem*> hosts;              // have, or had, a ::before or ::after
    Elem *html = nullptr, *head = nullptr, *body = nullptr;
    const char* title = "";
    const char* base = nullptr;     // <base href>
    const char* refresh = nullptr;  // <meta http-equiv=refresh>: the address
    int nodes = 0;
    bool full = false;              // a limit was reached; the rest is missing
    Sheet* sheets = nullptr;
    int ruleCount = 0;
    bool sheetsStale = true;        // a <style> or <link> has changed: everything has to be made anew
    size_t lookFull = 0;            // what `look` held after cssApply()
    List<const Compound*> near, stated, having;
    bool havingSide = false;        // a :has() looks at what comes after
    uint32_t round = 0; // parts of rules that depend on neighbours, and on the mouse or the focus
    // Layout
    int tall = 700;                 // of the window: what fixed and page-level boxes go by
    int width = 0, height = 0, wide = 0, zoom = 100; // wide: what is drawn may reach further than width
    List<Item> items;
    List<Clip> clips;
    List<int> order;                // the items from the lowest to the uppermost
    bool faded = false;             // something is partly transparent
    const char* sheetBase = nullptr; // where the sheet that is being added came from
    const char* ruleBase = nullptr;
    uint32_t background = 0xFFFFFFFF;
    List<Elem*> boards;             // each <canvas> with a picture of its own
    bool inked = false;             // one of them changed
    struct Player* players = nullptr; // all of them, and what frees them
    void (*playersGone)(Page&) = nullptr;
    bool acted = false;             // the user did something here: sound may start
    Elem* filling = nullptr;           // fills the window
    void (*paintFrame)(void* owner, const Item& k, struct Surface& s, const Clip& c, int x, int y) = nullptr; // what is inside an <iframe>
    void* frameOwner = nullptr;
    bool inFrame = false, bare = false; // it is itself in one; it says no background, so there one looks through
    const char* find = nullptr;     // marked while painting; small letters
    void release();
};

// html.cpp
void htmlParse(Page& p, const char* text, size_t len);
size_t decodeText(const char* t, size_t n, char* to);       // entities; to needs n + 1 bytes
void toUtf8(const Buffer& in, const char* charset, Buffer& out);
uint32_t nextChar(const char*& p, const char* end);         // UTF-8
int putChar8(uint32_t c, char* to);                         // returns 1-4
Elem* nextNode(const Elem* n, const Elem* within);          // depth first
Elem* nextDeep(const Elem* n, const Elem* within);          // the same with the shadow trees, each before the children of its element
inline Elem* treeOf(const Elem* n) { return n->tag == T_FRAGMENT ? n->shadow : nullptr; } // the element that this shadow tree belongs to
inline Elem* outer(const Elem* n) { Elem* p = n->parent; return p ? p : treeOf(n); } // up, out of shadow trees
inline bool isHost(const Elem* n) { return n->shadow && n->tag != T_FRAGMENT; }
Elem* shownParent(const Elem* n);                           // in the tree as it is shown; null: not shown, or the root
bool attachShadow(Page& p, Elem* n, Elem* tree);
Field* fieldOf(Page& p, Elem* n);                           // of an input, textarea or select
void nodeText(const Elem* n, Buffer& b);
Tag tagOf(const char* name);
bool isVoid(Tag t);
Elem* htmlFragment(Page& p, const char* text, size_t len);  // a T_FRAGMENT with the nodes; null: no memory
void htmlWrite(const Elem* n, Buffer& b, bool self);        // back to text; self: with the element, else what is in it
void putAttr(Page& p, Elem* n, const char* name, const char* value); // null: remove

// css.cpp
void cssAdd(Page& p, const char* text, size_t len, bool own = false, int depth = 0); // text stays in use
void lookFresh(Page& p);                                    // forget all styles and sheets; after a change of the tree
struct Selector;
const Selector* cssSelector(Arena& a, const char* text, size_t n); // null: not valid
bool cssMatches(const Elem* n, const Selector* s);
extern const Elem* g_cssScope;                              // what :scope means
void cssApply(Page& p);                                     // computes every style
enum : uint8_t { C_SELF = 1, C_TREE = 2, C_KIDS = 4 };      // itself; with all that is in it; those of its children whose rules look at neighbours
bool cssUpdate(Page& p);                                    // only the stale ones; false: cssApply() is needed
bool roomsChanged(Page& p);                                 // after the layout: true if a container has another size than its styles were made for; they are stale now
void staleKids(Elem* n);                                    // something among its children changed
bool cssState(Page& p, Elem* from, Elem* to, uint8_t bits); // the mouse or the focus went from one to the other; true: some rule cares
const char* cssImport(const char*& at, const char* end, Arena& a); // the next @import address of a sheet
bool cssLength(const Page& p, const char* t, size_t n, int font, int base, int* px); // with calc(), max() and all; base: what is 100%
bool cssColor(const char* t, size_t n, uint32_t current, uint32_t* out);
bool cssWideColor(const char* t, size_t n, uint32_t current, uint32_t* out); // color.cpp
bool mediaMatches(const Page& p, const char* t, size_t n);

// layout.cpp
void layoutPage(Page& p, int width);
Elem* itemAt(const Page& p, int x, int y);                  // the uppermost node there
bool boxOf(Page& p, Elem* n);                               // fills in top, left, boxW, boxH; false: it has none

// paint.cpp
struct Surface { uint32_t* px; int w, h, stride; };         // 0x00RRGGBB
int textWidth(const char* t, size_t n, int size, int face, bool pre = false);
bool hasRtl(const char* t, size_t n);  // has letters that run to the left
int textSide(const char* t, size_t n); // the way its first letter runs: 1 to the left, 2 to the right, 0 no letters
void fontMetrics(int size, int face, int* ascent, int* descent);
void drawText(Surface& s, const Clip& c, int x, int base, const char* t, size_t n, int size, int face, uint32_t rgb, bool pre = false, int way = -1); // way: 1 the text as a whole runs to the left, 0 to the right, -1 as its first letter says
void textDots(int x, int base, const char* t, size_t n, int size, int face, void (*dot)(void* to, int x, int y, int cover), void* to); // the same for other places than a surface
void drawBox(Surface& s, const Clip& c, int x, int y, int w, int h, int radius, uint32_t argb);
void paintPage(const Page& p, Surface& s, int left, int top, const Clip& c, const Elem* focus); // what is at left, top of the page goes to the corner of c
void paintRelease();
struct GlyphPoint { int x, y; bool on, last; };             // in 1/512 of the size, y upwards
int glyphPath(uint32_t c, int face, GlyphPoint* out, int most, int* step); // step: in 1/4096 of the size
void fitSize(const Fit& f, int w, int h, int* pw, int* ph);  // how large its picture gets in a box

// image.cpp
bool inflate(const uint8_t* d, size_t n, Buffer& out, size_t limit); // raw deflate
size_t gunzipPart(const uint8_t* d, size_t n, Buffer& out, size_t limit); // one gzip member: how long it was, 0 = damaged
bool gunzip(const uint8_t* d, size_t n, Buffer& out, size_t limit);  // gzip or zlib
Picture32* decodeImage(const uint8_t* d, size_t n, const char** problem); // PNG, JPEG, GIF, WebP, SVG
Picture32* decodeJpeg(const uint8_t* d, size_t n, const char** problem, bool inks); // inks: one with four colours is given as 0xCCMMYYKK, as it is stored
Picture32* scaleImage(const Picture32* from, int w, int h);
void freeImage(Picture32*& p);

// webp.cpp
Picture32* decodeWebp(const uint8_t* d, size_t n, const char** problem);

// svg.cpp
Picture32* svgDraw(Page& p, Elem* svg, int w, int h);       // an <svg> of the page
void svgSize(const Elem* svg, int* w, int* h);              // what it would like; 0: it does not say
uint32_t svgStamp(const Elem* svg);                         // changes when the drawing does
bool isSvg(const uint8_t* d, size_t n);
Picture32* svgFile(const uint8_t* d, size_t n, int w, int h, uint32_t* onto = nullptr); // w, h 0: its own size; onto: draws on these w * h pixels (colours times alpha), returns null

#endif
