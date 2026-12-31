#ifndef CAGE_HPP
#define CAGE_HPP

#include <stdint.h>

// The wall around the browser. On 64-bit systems the whole browser (pages, scripts, pictures,
// films, TLS) is a program of its own in the unprivileged mode: src/cage. It has no
// address of the kernel and no Linux system calls, only the calls below, and the kernel
// (cage.cpp) checks each of them. Both sides include this file.

enum CageCall : uint64_t {
    CAGE_RELAX,         // wait a little: others run
    CAGE_YIELD,         // the others get their turn, then go on
    CAGE_SELF,          // (at) what the fs register points to
    CAGE_THREAD,        // (entry, arg, stack size, fs) -> 0; entry(arg, lowest address of the stack)
    CAGE_END,           // of this thread
    CAGE_EXIT,          // of the program: (status)
    CAGE_GIVE,          // (from, to) whole pages whose content is not needed any more
    CAGE_RANDOM,        // (to, count)
    CAGE_LOG,           // (text, count) to the system log
    CAGE_PRINT,         // (text, count, 1: as an error) to the terminal; only for `browser text`
    CAGE_KEY,           // -> the next key, 0: none
    CAGE_EVENT,         // (to a ViewEvent) -> 1: there was one
    CAGE_CLEAR,         // forget Ctrl+C
    CAGE_SHOW,          // (pixels, w, h, first row, last row + 1) into the window
    CAGE_TITLE,         // (text) of the tab
    CAGE_FULL,          // the whole screen, or back
    CAGE_PASTE,         // (1: with lines) what was copied comes as keys; only just after a key
    CAGE_SAY,           // (text) a notice in the corner
    CAGE_TAB,           // (address or 0) a new tab, with Tor as this one
    CAGE_SWITCH,        // (what, address) 0: a new, empty tab of the other kind: with Tor, or direct. 1, 2: from now on with Tor, without. 3: ask the user about opening an address without Tor
    CAGE_OPEN,          // (name in Downloads, "": the folder) with the program for it
    CAGE_LIST,          // (to PageFile[], most) -> count: what lies in Downloads
    CAGE_THERE,         // (name) -> 1: there is such a file in Downloads
    CAGE_SAVE,          // (name, data, count) a new file in Downloads
    CAGE_MARKS,         // (to, room) -> length of the bookmarks
    CAGE_SETMARKS,      // (data, count)
    CAGE_LOOKUP,        // (host, to IpAddr[6], family, why[96]) -> count
    CAGE_CONNECT,       // (IpAddr, port, timeout, to refused) -> connection
    CAGE_TOR,           // (host, port, 1: fresh | 2: rotate, site, why[96]) -> connection
    CAGE_SEND,          // (connection, data, count) -> 1
    CAGE_RECV,          // (connection, to, room, timeout, 1: all of it) -> count
    CAGE_STATE,         // (connection) -> 1: alive | 2: ended properly
    CAGE_CLOSE,         // (connection)
    CAGE_CLOCK,         // make sure that the clock is right
    CAGE_ROOTS,         // (to CaRoot[], count, to keys, bytes) the authorities; without room: count | bytes << 32
    CAGE_PATH,          // (site, to TorRelay[3]) -> 1
    CAGE_LETTERS,       // (font, to a length) -> where it can be read; font -1: ask the user to fetch them
    CAGE_COOKIE,        // (key, data, count) a change for the other tabs; (to a number, to, room) with count 1 << 32 set: the next one -> length
    CAGE_FORGET,        // other ways through Tor from now on
    CAGE_VOICE,         // (rate) -> voice
    CAGE_HUSH,          // (voice) close it
    CAGE_SOUND,         // (voice, samples or 0, count)
    CAGE_TUNE,          // (voice, what, value) -> see CageTune
    // Only for the decoders, which have these, a few harmless ones from above, and nothing else:
    CAGE_WORK,          // (to a CageWork) -> 1: something to do; 0: the end
    CAGE_PART,          // (CagePart, data, count) of the answer
    CAGE_DONE,          // (value) the answer is complete
    CAGE_FILM,          // (from a CageFilm) how the playing goes
    CAGE_FRAME,         // (pixels, w, h) of the film
    CAGE_CALLS
};

// The same program also does what is dangerous about files from strangers: it takes PDF documents,
// pictures, music and films apart for the desktop. As a decoder it sees one file and has no
// network, no other files, no keys and no window. The kernel's side is helper.cpp.
enum CageKind : uint32_t { CAGE_BROWSER, CAGE_DOCUMENT, CAGE_PICTURE, CAGE_PLAYER };
enum CageJob : uint32_t { JOB_OPEN, JOB_DRAW, JOB_READ, JOB_PICTURE, JOB_TAGS, JOB_PLAY };
enum CagePart : uint32_t { PART_HEAD, PART_PIXELS, PART_LIST, PART_MORE, PART_TEXT, PARTS };
struct CageWork { uint32_t job; int32_t page, w, h; char word[128]; };
struct CageDocument { int32_t pages, titles; char name[256]; }; // PART_LIST: two int32_t for each page, PART_MORE: CageLink for the table of contents
struct CagePage { int32_t chars, links, missing; };         // PART_LIST: PdfChar, PART_MORE: CageLink
struct CageLink { int32_t x, y, w, h, page, text; };         // text: where in PART_TEXT, -1 none. In a table of contents x is the level
struct CagePicture { int32_t w, h, ownW, ownH, clear, drawing, loose; };
struct CageFilm {
    uint32_t order;                             // of CageNow, the last one that was followed
    uint8_t paused, seeking, ended, waiting, sound, picture;
    int32_t ready, w, h;
    int64_t duration, time;
    char problem[96];
};
enum CageTune : uint64_t { TUNE_RATE, TUNE_ROOM, TUNE_QUEUED, TUNE_RUN, TUNE_CLEAR, TUNE_LOUD };

static const uint32_t CAGE_VERSION = 6;
static const int CAGE_COLOURS = 17;

struct CageClock { volatile uint32_t ms; };     // one page for all, written by the timer

struct CageNow {                                // one page for each program; it can only read it
    volatile uint32_t version;
    volatile uint32_t at;                       // when this was written, in milliseconds
    volatile int64_t unixMs;                    // the clock then; 0: unknown
    volatile int32_t zone;
    volatile bool closing, interrupted;         // the tab is to end; Ctrl+C
    volatile bool keys, events;                 // there are some
    volatile bool tor, torReady;                // everything goes through Tor; a way is there
    volatile bool direct;                       // the program was started without Tor
    volatile uint8_t way;                       // g_browserWay
    volatile uint8_t search;                    // g_searchWith
    volatile bool online, full, sound, text;    // text: `browser text`
    volatile int32_t wantW, wantH, scale, mouseX, mouseY, columns;
    volatile uint32_t colour[CAGE_COLOURS];
    volatile uint32_t cookies;                  // cookiesVersion()
    volatile uint32_t letters;                  // lettersVersion()
    volatile uint64_t room;                     // bytes that it may still take
    uint64_t heap, heapEnd;
    uint64_t stackLow;                          // of the first thread
    char home[128];
    uint32_t kind;                              // CageKind
    volatile bool halt;                         // give up what you are doing
    uint64_t file, fileLen;                     // the file, for reading
    volatile uint32_t order;                    // counts what the user wants of a film:
    volatile bool paused;
    volatile uint32_t seeks;                    // counts too
    volatile int64_t seekTo;
    volatile int32_t filmW, filmH;
};

static_assert(sizeof(CageNow) <= 4096, "one page");

#if !defined(CAGE)
struct Space;
struct Regs;
struct Cage;
extern CageClock* volatile g_cageClock;         // null: no such program has run
int64_t cageCall(Cage* c, Space* s, Regs* r);
void cageTake(Cage* c);                         // only one thread at a time runs its code, as the browser expects
void cageGive(Cage* c);
void cageThreadGone(Cage* c, Space* s);         // the thread that calls this ends
void cageGone(Cage* c);                         // all have ended
bool cageAlone(const Cage* c);                  // a decoder: it belongs to no terminal
// linux.cpp
struct Task;
int cageRun(Cage* c, Space* s, uint64_t entry, uint64_t stack, uint64_t arg, uint64_t more, const char* name); // until its end; the status as wait() has it
bool cageThread(uint64_t entry, uint64_t stack, uint64_t arg, uint64_t low, uint64_t fs);
void cageSelf(uint64_t fs);
void cageExit(int status);
bool cageEnding();                              // the program of this task
#endif

#endif
