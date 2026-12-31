#ifndef DOM_HPP
#define DOM_HPP

#include <page.hpp>

// What scripts see of a page. The tree, places and styles are in dom.cpp; events,
// timers, requests, addresses, storage and the order in which scripts run are in
// the folder dom, which every page gets first. Nothing here knows the network or the screen:
// both are reached through DomHost, so all of it can be tested without the kernel.

struct Dom;
struct DomAsk { // a request of a script
    uint32_t id;
    const char *url, *method, *headers;     // headers: lines ending in \r\n
    const uint8_t* body;
    size_t bodyLen;
    char kind;                              // s: a script, f: fetch and the like
    bool cookies;                           // the page wants them sent
};
enum DomGo : uint8_t { GO_NEW, GO_REPLACE, GO_RELOAD, GO_HISTORY, GO_ADDRESS, GO_WINDOW }; // GO_HISTORY: `by` steps; GO_ADDRESS: only what is shown, by: place in the page's own history | last place << 16
struct DomHost {
    void* owner;
    bool (*send)(void*, const DomAsk&);     // domAnswer() follows; false: refused at once
    void (*cancel)(void*, uint32_t id);
    // Lines that stay open. what: w a web socket (text: address, data: protocols), e a stream of events (code: with cookies),
    // t and b send words or bytes, c close (code, data: why), g forget it, n how much waits. 0: no.
    // domAnswer() tells with a status: -1 open (url: protocol), -2 words, -3 bytes, -4 the end (url: code and why).
    int (*line)(void*, uint32_t id, char what, const char* text, const uint8_t* data, size_t n, int code);
    void (*go)(void*, DomGo how, const char* url, int by);
    void (*layout)(void*);                  // bring styles and places up to date
    void (*view)(void*, int* out);          // 7, in pixels of the page: scrolled x, y, inner width, height, page width, height; zoom
    void (*scroll)(void*, int x, int y);    // in pixels of the page, as are those of DomEvent
    void (*cookie)(void*, const char* set, Buffer* get);
    bool (*store)(void*, int what, const char* key, const char* value, Buffer* out); // 0 get, 1 set, 2 remove, 3 clear, 4 key number `value`; +8: of this tab
    void (*picture)(void*, Elem*);          // load what its src says; domLoaded() follows
    void (*focus)(void*, Elem*);            // null: nothing
    void (*submit)(void*, Elem* form, Elem* by);
    void (*activate)(void*, Elem*);         // what a click does by itself
    void (*log)(void*, char kind, const char* text);
    bool (*tick)(void*);                    // now and then while scripts run; true: stop them
    uint32_t (*clock)(void*);               // milliseconds, steady
    int64_t (*now)();                       // milliseconds since 1970
    void (*random)(uint8_t*, uint32_t);
    bool (*digest)(const char* name, const uint8_t* d, size_t n, uint8_t* out, int* size); // SHA-1 and SHA-2; out: 64 bytes
    // Secrets with a key: hmac, pbkdf2 (iv: the salt, n: rounds), gcm (n: tag's bytes; extra: vouched for as well), cbc, ctr (n: bits that count). False: wrong or not possible.
    bool (*secret)(const char* what, const char* hash, bool undo, const Buffer& key, const Buffer& iv, const Buffer& data, const Buffer& extra, uint32_t n, uint32_t size, Buffer* out);
    void (*title)(void*, const char*);
    // Pages in pages. Each has a number; scripts of one know the others by it.
    int id, parent, top;
    const char *name, *referrer;
    int (*frame)(void*, Elem* n, const char* text); // the number of what is inside this <iframe>, which begins to load; 0: nothing, negative: a text of our own. text: show this
    void (*post)(void*, int to, const char* text, size_t n, const char* origin, const char* port); // a message; origin: only if it is there, / the same as ours
    bool (*kin)(void*, int id, int* parent, int* top, char* name, List<int>& kids); // name: 128 bytes. False: no longer there
    void (*goFar)(void*, int id, const char* url, bool replace);
    void (*fill)(void*, Elem*);             // this is to fill the window; null: no longer
};
struct DomEvent { const char* type; int x, y, button, detail; const char *key, *code; int keyCode; bool shift, ctrl, alt; char kind; bool bubbles, cancel; Elem* other; }; // kind: m mouse, k key, i input, f focus, e other

Dom* domCreate(Page& p, const DomHost& h, const char* url, size_t memory); // null: no memory
void domDestroy(Dom*& d);
void domStart(Dom& d);                      // run what is in the page
void domStep(Dom& d);                       // timers that are due
int domWait(const Dom& d);                  // milliseconds until domStep() has something to do; -1: nothing
bool domRest(Dom& d);                      // true: it has given memory back
bool domChanged(const Dom& d);              // the page has to be styled and laid out again
void domShown(Dom& d);                      // that was done
void domAnswer(Dom& d, uint32_t id, int status, const char* url, const char* head, const uint8_t* body, size_t n); // status 0: failed
bool domFire(Dom& d, Elem* n, const DomEvent& e); // n null: the window. False: a script does not want the usual effect
void domMail(Dom& d, int from, const char* origin, const char* text, size_t n, const char* port); // what another page posted
void domPlaced(Dom& d, int what);           // 0: laid out anew, 1: scrolled, 2: other size, 3: all pictures and styles are here
void domLoaded(Dom& d, Elem* n, bool ok);
void domMedia(Dom& d, Elem* n);             // its player has news
bool domBack(Dom& d, int by);               // true: the page moves within its own history
void domJump(Dom& d, const char* url);        // to another place of the same page, or a javascript: address
bool domListens(const Dom& d, const char* type);  // false: surely nobody waits for this event
// For the developer tools. domTry() runs what was typed there; chosen: is called $0 meanwhile. False: `out` says what went wrong.
bool domTry(Dom& d, const char* text, Elem* chosen, Buffer& out);
void domLook(Dom& d, Elem* n, const char* name, Buffer& out); // the value of a style as it is now
bool domDead(const Dom& d);                 // stopped

#endif
