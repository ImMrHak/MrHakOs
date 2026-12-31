#include <helper.hpp>

#if defined(__x86_64__)
#include <interrupts.hpp>
#include <page.hpp>
#include <pdf.hpp>
#include <string.hpp>
#include <text.hpp>

// PDF documents, pictures, music and films are taken apart by programs behind the wall
// (src/cage/decoders.cpp), as their files come from strangers. Here are the functions that the
// desktop calls instead. Whatever comes back is checked: at worst it is a wrong picture.

static int within(int64_t v, int64_t low, int64_t high) { return static_cast<int>(v < low ? low : v > high ? high : v); }
static void plain(char* t, size_t cap) { t[cap - 1] = '\0'; for (; *t; t++) if (static_cast<uint8_t>(*t) < ' ' || *t == 127) *t = ' '; }

static Helper* helperStart(CageKind kind, const char* name, const uint8_t* d, size_t n, Player* player = nullptr) {
    Helper* h = g_noSwitch || !n ? nullptr : static_cast<Helper*>(kmallocAny(sizeof(Helper)));
    if (!h) return nullptr;
    memset(static_cast<void*>(h), 0, sizeof(*h));
    h->kind = kind; h->name = name; h->file = d; h->fileLen = n; h->player = player;
    h->task = taskStart(helperTask, h, name);
    if (!h->task) { kfree(h); return nullptr; }
    return h;
}
static void dropParts(Helper* h) { for (Buffer& b : h->part) { b.release(); } }
static void helperEnd(Helper* h) { // returns when it is gone: only then the file may go
    if (!h) return;
    h->closing = true;
    if (h->now) h->now->halt = h->now->closing = true;
    h->waiter = taskCurrent();
    const uint32_t since = timerMillis();
    while (!h->gone) { if (timerMillis() - since > 60 && h->task) h->task->killed = true; cpuRelax(); }
    dropParts(h);
    kfree(h->frame);
    kfree(h);
}
static const int64_t NO_ANSWER = -1000;
static int64_t ask(Helper* h, bool (*stop)(), uint32_t limitMs = 0) { // h->work is filled in. NO_ANSWER: it is gone, or was stopped
    dropParts(h);
    h->done = h->painted = false;
    if (h->now) h->now->halt = false;
    h->waiter = taskCurrent();
    h->posted = true;
    const uint32_t since = timerMillis();
    bool stopped = false;
    while (!h->done && !h->gone) {
        if (!stopped && ((stop && stop()) || (limitMs && timerMillis() - since > limitMs))) {
            if (h->posted) { h->posted = false; return NO_ANSWER; } // it has not even begun
            stopped = true;
            if (h->now) h->now->halt = true;
        }
        if (stopped && timerMillis() - since > (limitMs ? limitMs + 1000 : 65000) && h->task && !h->gone) h->task->killed = true; // it does not listen
        cpuRelax();
    }
    h->waiter = nullptr;
    return h->done && !stopped ? h->value : NO_ANSWER;
}
template <typename T> static const T* partAs(const Helper* h, CagePart p, size_t count) { return h->part[p].len == count * sizeof(T) ? reinterpret_cast<const T*>(h->part[p].data) : nullptr; }
static const char* textAt(const Helper* h, int at) { const Buffer& t = h->part[PART_TEXT]; return at >= 0 && static_cast<size_t>(at) < t.len ? t.data + at : ""; } // a zero follows the last one

// ---------------------------------------------------------------------------
// Documents
// ---------------------------------------------------------------------------
struct Pdf {
    Helper* h;
    int pages, titleCount, charCount, linkCount, missing;
    int32_t* size;
    PdfTitle* titles;
    char* titleText;
    char* linkText;
    PdfChar* chars;
    PdfLink* links;
    char name[256];
};
static char* keepText(Helper* h) { char* t = h->part[PART_TEXT].data; if (t) for (size_t i = 0; i < h->part[PART_TEXT].len; i++) if ((static_cast<uint8_t>(t[i]) < ' ' && t[i]) || t[i] == 127) t[i] = ' '; h->part[PART_TEXT].data = nullptr; h->part[PART_TEXT].release(); return t; }
void pdfClose(Pdf* p) {
    if (!p) return;
    helperEnd(p->h);
    kfree(p->size); kfree(p->titles); kfree(p->titleText); kfree(p->linkText); kfree(p->chars); kfree(p->links);
    kfree(p);
}
Pdf* pdfOpen(const uint8_t* d, size_t n, const char* password, PdfWhy* why) {
    *why = PDF_MEMORY;
    if (n < 8) { *why = PDF_NOT; return nullptr; }
    Pdf* p = static_cast<Pdf*>(kmallocAny(sizeof(Pdf)));
    if (!p) return nullptr;
    memset(static_cast<void*>(p), 0, sizeof(*p));
    p->h = helperStart(CAGE_DOCUMENT, "documents", d, n);
    if (!p->h) { pdfClose(p); return nullptr; }
    Helper* h = p->h;
    h->work = {JOB_OPEN, 0, 0, 0, ""};
    copyText(h->work.word, sizeof(h->work.word), password);
    const int64_t v = ask(h, nullptr);
    memset(h->work.word, 0, sizeof(h->work.word));
    const CageDocument* head = v == PDF_OK ? partAs<CageDocument>(h, PART_HEAD, 1) : nullptr;
    const int pages = head ? within(head->pages, 0, 1 << 22) : 0, titles = head ? within(head->titles, 0, 1 << 20) : 0;
    const int32_t* size = pages ? partAs<int32_t>(h, PART_LIST, static_cast<size_t>(pages) * 2) : nullptr;
    const CageLink* t = titles ? partAs<CageLink>(h, PART_MORE, static_cast<size_t>(titles)) : nullptr;
    if (!size) {
        *why = v > PDF_OK && v <= PDF_MEMORY ? static_cast<PdfWhy>(v) : h->gone && h->status == -1 ? PDF_MEMORY : PDF_DAMAGED;
        pdfClose(p);
        return nullptr;
    }
    p->size = static_cast<int32_t*>(kmallocAny(static_cast<size_t>(pages) * 8));
    p->titles = t ? static_cast<PdfTitle*>(kmallocAny(static_cast<size_t>(titles) * sizeof(PdfTitle))) : nullptr;
    if (!p->size) { pdfClose(p); return nullptr; }
    for (int i = 0; i < pages * 2; i++) p->size[i] = within(size[i], 1, 16 * 20000);
    if (p->titles) {
        const char* own = h->part[PART_TEXT].data;
        for (int i = 0; i < titles; i++) p->titles[i] = {own ? textAt(h, t[i].text) : "", within(t[i].x, 0, 100), within(t[i].page, -1, pages - 1)};
        p->titleText = keepText(h); // the names point into it
        p->titleCount = titles;
    }
    p->pages = pages;
    memcpy(p->name, head->name, sizeof(p->name));
    plain(p->name, sizeof(p->name));
    dropParts(h);
    *why = PDF_OK;
    return p;
}
int pdfPages(Pdf* p) { return p->pages; }
const char* pdfName(Pdf* p) { return p->name; }
void pdfSize(Pdf* p, int page, int* w, int* h) { *w = p->size[page * 2]; *h = p->size[page * 2 + 1]; }
static bool page(Pdf* p, CageJob job, int number, int w, int high, uint32_t* px, bool (*stop)()) {
    Helper* h = p->h;
    kfree(p->chars); kfree(p->links); kfree(p->linkText);
    p->chars = nullptr; p->links = nullptr; p->linkText = nullptr;
    p->charCount = p->linkCount = p->missing = 0;
    if (h->gone) return false;
    h->work = {job, number, w, high, ""};
    h->pixels = px; h->pixelBytes = px ? static_cast<size_t>(w) * static_cast<size_t>(high) * 4 : 0;
    const bool ok = ask(h, stop) == 1;
    h->pixels = nullptr;
    const CagePage* head = ok && (!px || h->painted) ? partAs<CagePage>(h, PART_HEAD, 1) : nullptr;
    if (!head) return false;
    p->missing = within(head->missing, 0, 1 << 20);
    const int chars = within(head->chars, 0, 1 << 24), links = within(head->links, 0, 1 << 20), far = 16 * 40000;
    PdfChar* c = chars && partAs<PdfChar>(h, PART_LIST, static_cast<size_t>(chars)) ? reinterpret_cast<PdfChar*>(h->part[PART_LIST].data) : nullptr;
    if (c) {
        h->part[PART_LIST].data = nullptr;
        for (int i = 0; i < chars; i++) c[i] = {c[i].c <= 0x10FFFF ? c[i].c : 0xFFFD, within(c[i].x, -far, far), within(c[i].y, -far, far), within(c[i].w, 0, far), within(c[i].h, 0, far)};
        p->chars = c; p->charCount = chars;
    }
    const CageLink* l = links ? partAs<CageLink>(h, PART_MORE, static_cast<size_t>(links)) : nullptr;
    if (l && (p->links = static_cast<PdfLink*>(kmallocAny(static_cast<size_t>(links) * sizeof(PdfLink))))) {
        for (int i = 0; i < links; i++) p->links[i] = {within(l[i].x, -far, far), within(l[i].y, -far, far), within(l[i].w, 0, far), within(l[i].h, 0, far), within(l[i].page, -1, p->pages - 1), l[i].text >= 0 ? textAt(h, l[i].text) : nullptr};
        p->linkText = keepText(h);
        p->linkCount = links;
    }
    dropParts(h);
    return true;
}
bool pdfDraw(Pdf* p, int number, uint32_t* px, int w, int h, bool (*stop)()) { return page(p, JOB_DRAW, number, w, h, px, stop); }
bool pdfRead(Pdf* p, int number, bool (*stop)()) { return page(p, JOB_READ, number, 0, 0, nullptr, stop); }
const PdfChar* pdfChars(Pdf* p, int* n) { *n = p->charCount; return p->chars; }
const PdfLink* pdfLinks(Pdf* p, int, int* n) { *n = p->linkCount; return p->links; }
const PdfTitle* pdfTitles(Pdf* p, int* n) { *n = p->titleCount; return p->titles; }
int pdfMissing(Pdf* p) { return p->missing; }
bool pdfGone(Pdf* p) { return p->h->gone; }

// ---------------------------------------------------------------------------
// Pictures, and what music says about itself
// ---------------------------------------------------------------------------
static Picture32* picture(const uint8_t* d, size_t n, int w, int high, const char** problem) {
    *problem = "Not enough memory";
    Helper* h = helperStart(CAGE_PICTURE, "pictures", d, n);
    if (!h) return nullptr;
    h->work = {JOB_PICTURE, 0, w, high, ""};
    const bool ok = ask(h, nullptr, 20000) == 1;
    const CagePicture* k = ok ? partAs<CagePicture>(h, PART_HEAD, 1) : nullptr;
    Buffer& px = h->part[PART_PIXELS];
    Picture32* p = nullptr;
    if (k && k->w > 0 && k->h > 0 && k->w <= 65535 && k->h <= 65535 && px.len == static_cast<size_t>(k->w) * static_cast<size_t>(k->h) * 4 && (p = static_cast<Picture32*>(kmallocAny(sizeof(Picture32))))) {
        *p = {reinterpret_cast<uint32_t*>(px.data), k->w, k->h, within(k->ownW, 1, 65535), within(k->ownH, 1, 65535), k->clear != 0, nullptr, 0, k->loose != 0};
        px.data = nullptr;
        if (k->drawing && !w && (p->source = static_cast<uint8_t*>(kmallocAny(n + 1)))) { memcpy(p->source, d, n); p->source[n] = 0; p->sourceLen = n; } // to be drawn again in the size it is needed
    } else if (!(h->gone && h->status == -1)) *problem = "this picture is broken or of an unknown kind";
    helperEnd(h);
    return p;
}
Picture32* decodeImage(const uint8_t* d, size_t n, const char** problem) { return picture(d, n, 0, 0, problem); }
Picture32* helperDrawing(const uint8_t* d, size_t n, int w, int h) { const char* no; return picture(d, n, w, h, &no); }
void tuneTags(const uint8_t* d, size_t n, TuneTags* out) {
    memset(static_cast<void*>(out), 0, sizeof(*out));
    Helper* h = helperStart(CAGE_PICTURE, "music", d, n);
    if (!h) return;
    h->work = {JOB_TAGS, 0, 0, 0, ""};
    const TuneTags* t = ask(h, nullptr, 10000) == 1 ? partAs<TuneTags>(h, PART_HEAD, 1) : nullptr;
    if (t) {
        *out = *t;
        plain(out->title, sizeof(out->title)); plain(out->artist, sizeof(out->artist)); plain(out->album, sizeof(out->album));
        if (out->cover > n || out->coverLen > n - out->cover) out->cover = out->coverLen = 0;
    }
    helperEnd(h);
}

// ---------------------------------------------------------------------------
// Music and films: the program plays by itself, here is only what the window needs to know
// ---------------------------------------------------------------------------
static Helper* of(Player& p) { return static_cast<Helper*>(p.load); }
static void order(Player& p) {
    Helper* h = of(p);
    if (!h || !h->now) return;
    h->now->paused = p.paused;
    h->now->filmW = h->wantW; h->now->filmH = h->wantH;
    h->now->order = h->now->order + 1;
}
Player* playerNew(Elem*) {
    Player* p = static_cast<Player*>(kmallocAny(sizeof(Player)));
    if (!p) return nullptr;
    memset(static_cast<void*>(p), 0, sizeof(*p));
    p->volume = 256; p->rate = 1000;
    p->paused = true;
    p->duration = -1;
    return p;
}
void playerFile(Player& p, const uint8_t* d, size_t n, bool) {
    if (p.load) return;
    Helper* h = helperStart(CAGE_PLAYER, "player", d, n, &p);
    p.load = h;
    if (!h) { p.problem = n ? "Not enough memory" : "This file is empty"; return; }
    h->work = {JOB_PLAY, 0, 0, 0, ""};
    h->posted = true;
}
void playerFree(Player*& p) {
    if (!p) return;
    Player* k = p;
    p = nullptr;                // the window may look for it while this waits
    helperEnd(of(*k));
    freeImage(k->pic);
    kfree(k);
}
void playerSeek(Player& p, int64_t to) {
    if (to < 0) to = 0;
    if (p.duration >= 0 && to > p.duration) to = p.duration;
    p.time = to;
    p.ended = false;
    Helper* h = of(p);
    if (!h || !h->now) return;
    p.seeking = p.ready > 0;
    h->now->seekTo = to;
    h->now->seeks = h->now->seeks + 1;
    order(p);
}
void playerPlay(Player& p) {
    if (p.ended || (p.duration > 0 && p.time >= p.duration)) playerSeek(p, 0);
    if (!p.paused) return;
    p.paused = false;
    order(p);
}
void playerPause(Player& p) { if (p.paused) return; p.paused = true; order(p); }
bool playerWork(Player& p, uint32_t) { // takes over how it stands
    Helper* h = of(p);
    if (!h || p.problem) return false;
    if (h->gone) { p.problem = h->status == -1 ? "Not enough memory" : "The player made a mistake with this file and was closed"; return false; }
    CageFilm f = h->film;
    if (!h->now || f.order != h->now->order || !f.ready) { if (!f.problem[0]) return false; }
    const int64_t most = 1ll << 46;
    p.ready = within(f.ready, 0, 4); p.w = within(f.w, 0, 16384); p.h = within(f.h, 0, 16384);
    p.duration = f.duration == FOREVER ? FOREVER : f.duration < 0 ? -1 : f.duration < most ? f.duration : most;
    p.time = f.time < 0 ? 0 : f.time < most ? f.time : most;
    p.seeking = f.seeking; p.ended = f.ended; p.waiting = f.waiting; p.sound.here = f.sound; p.video.here = f.picture;
    p.paused = f.paused;
    if (h->now) h->now->paused = p.paused; // it stops by itself at the end
    if (f.problem[0]) { copyText(h->film.problem, sizeof(h->film.problem), f.problem); plain(h->film.problem, sizeof(h->film.problem)); p.problem = h->film.problem; }
    return false;
}
Picture32* playerPicture(Player& p, int w, int h) {
    Helper* k = of(p);
    if (!k || w <= 0 || h <= 0 || w > 4096 || h > 4096) return nullptr;
    if (w != k->wantW || h != k->wantH) { k->wantW = w; k->wantH = h; order(p); }
    p.fresh = false;
    if (!p.pic) { p.pic = static_cast<Picture32*>(kmallocAny(sizeof(Picture32))); if (!p.pic) return nullptr; memset(static_cast<void*>(p.pic), 0, sizeof(Picture32)); }
    Picture32& now = *p.pic;
    if (k->newFrame) { // the two change places, so that no memory has to be found for each picture
        uint32_t* px = now.px; const int pw = now.w, ph = now.h;
        now = {k->frame, k->frameW, k->frameH, p.w, p.h, false, nullptr, 0};
        k->frame = px; k->frameW = pw; k->frameH = ph;
        k->newFrame = false;
    }
    if (!now.px) return nullptr;
    if (now.w == w && now.h == h) return p.pic;
    // The window has just changed its size: the old picture until one of the new size is here.
    uint32_t* px = static_cast<uint32_t*>(kmallocAny(static_cast<size_t>(w) * static_cast<size_t>(h) * 4));
    if (!px) return nullptr;
    for (int y = 0; y < h; y++) { const uint32_t* row = now.px + static_cast<int64_t>(y) * now.h / h * now.w; for (int x = 0; x < w; x++) px[static_cast<int64_t>(y) * w + x] = row[static_cast<int64_t>(x) * now.w / w]; }
    kfree(now.px);
    now.px = px; now.w = w; now.h = h;
    return p.pic;
}
#endif
