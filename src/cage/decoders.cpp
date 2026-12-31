// The other work of this program (see CageKind in cage.hpp): it takes files from strangers
// apart for the desktop. It sees one file and can do nothing but answer.
#include <cage.hpp>
#include <interrupts.hpp>
#include <page.hpp>
#include <pdf.hpp>
#include <player.hpp>
#include <string.hpp>
#include <text.hpp>

int64_t cageAsk(uint64_t n, uint64_t a, uint64_t b, uint64_t c);

static const CageNow* g_now;
static const uint8_t* g_file;
static size_t g_len;

static uint64_t at(const void* p) { return reinterpret_cast<uint64_t>(p); }
static void give(CagePart part, const void* d, size_t n) { if (n) cageAsk(CAGE_PART, part, at(d), n); }
static bool halted() { return interruptRequested() || g_now->halt; }
static int put(Buffer& t, const char* s) { const int where = static_cast<int>(t.len); return t.append(s, strlen(s) + 1) ? where : -1; }

static bool add(List<CageLink>& to, const CageLink& l) { CageLink* k = to.add(); if (k) *k = l; return k; }

static Pdf* g_pdf;
static int64_t openIt(const CageWork& w) {
    PdfWhy why;
    if (g_pdf) return PDF_DAMAGED;
    g_pdf = pdfOpen(g_file, g_len, w.word, &why);
    if (!g_pdf) return why;
    CageDocument head = {pdfPages(g_pdf), 0, ""};
    copyText(head.name, sizeof(head.name), pdfName(g_pdf));
    const PdfTitle* t = pdfTitles(g_pdf, &head.titles);
    int32_t* size = static_cast<int32_t*>(kmallocAny(static_cast<size_t>(head.pages) * 8));
    if (!size) return PDF_MEMORY;
    List<CageLink> links;
    Buffer text;
    for (int i = 0; i < head.pages; i++) pdfSize(g_pdf, i, &size[i * 2], &size[i * 2 + 1]);
    for (int i = 0; i < head.titles; i++) if (!add(links, {t[i].level, 0, 0, 0, t[i].page, put(text, t[i].text)})) return PDF_MEMORY;
    give(PART_HEAD, &head, sizeof(head));
    give(PART_LIST, size, static_cast<size_t>(head.pages) * 8);
    give(PART_MORE, links.at, static_cast<size_t>(links.n) * sizeof(CageLink));
    give(PART_TEXT, text.data, text.len);
    kfree(size); links.release(); text.release();
    return PDF_OK;
}
static int64_t page(const CageWork& w) {
    if (!g_pdf || w.page < 0 || w.page >= pdfPages(g_pdf)) return 0;
    if (w.job == JOB_DRAW) {
        const size_t n = static_cast<size_t>(w.w) * static_cast<size_t>(w.h) * 4;
        uint32_t* px = static_cast<uint32_t*>(kmallocAny(n));
        const bool ok = px && pdfDraw(g_pdf, w.page, px, w.w, w.h, halted);
        if (ok) give(PART_PIXELS, px, n);
        kfree(px);
        if (!ok) return 0;
    } else if (!pdfRead(g_pdf, w.page, halted)) return 0;
    CagePage head = {0, 0, pdfMissing(g_pdf)};
    const PdfChar* c = pdfChars(g_pdf, &head.chars);
    give(PART_LIST, c, static_cast<size_t>(head.chars) * sizeof(PdfChar));
    Buffer text;
    List<CageLink> links;
    if (w.job == JOB_DRAW) {
        int n;
        const PdfLink* l = pdfLinks(g_pdf, w.page, &n);
        for (int i = 0; i < n; i++) add(links, {l[i].x, l[i].y, l[i].w, l[i].h, l[i].page, l[i].url ? put(text, l[i].url) : -1});
    }
    head.links = links.n;
    give(PART_HEAD, &head, sizeof(head));
    give(PART_MORE, links.at, static_cast<size_t>(links.n) * sizeof(CageLink));
    give(PART_TEXT, text.data, text.len);
    links.release(); text.release();
    return 1;
}
static int64_t picture(const CageWork& w) {
    const char* why = nullptr;
    Picture32* p = w.w > 0 && w.h > 0 ? svgFile(g_file, g_len, w.w, w.h) : decodeImage(g_file, g_len, &why);
    if (!p) return 0;
    const CagePicture head = {p->w, p->h, p->ownW, p->ownH, p->clear, p->source != nullptr, p->loose};
    give(PART_HEAD, &head, sizeof(head));
    give(PART_PIXELS, p->px, static_cast<size_t>(p->w) * static_cast<size_t>(p->h) * 4);
    freeImage(p);
    return 1;
}
static int64_t tags() {
    TuneTags t;
    memset(static_cast<void*>(&t), 0, sizeof(t));
    tuneTags(g_file, g_len, &t);
    give(PART_HEAD, &t, sizeof(t));
    return 1;
}
static void play() {
    Player* p = playerNew(nullptr);
    if (!p) return;
    playerFile(*p, g_file, g_len, true);
    uint32_t order = 0, seeks = 0, told = 0;
    int sentW = 0, sentH = 0;
    bool first = true;
    while (!g_now->closing) {
        const uint32_t next = g_now->order;
        if (first || next != order) { // what the user wants
            const uint32_t s = g_now->seeks;
            if (s != seeks) { seeks = s; playerSeek(*p, g_now->seekTo); }
            if (g_now->paused != p->paused) { if (p->paused) playerPlay(*p); else playerPause(*p); }
            order = next; first = false; told = 0;
        }
        const uint32_t began = timerMillis();
        while (playerWork(*p, timerMillis()) && timerMillis() - began < 12) {}
        p->eventCount = 0;
        const int w = g_now->filmW, h = g_now->filmH;
        if (w > 0 && h > 0 && p->show && (p->fresh || w != sentW || h != sentH)) if (Picture32* k = playerPicture(*p, w, h)) if (cageAsk(CAGE_FRAME, at(k->px), static_cast<uint64_t>(w), static_cast<uint64_t>(h))) { sentW = w; sentH = h; }
        const uint32_t now = timerMillis() | 1;
        if (!told || now - told >= 8 || p->ended || p->problem) {
            told = now;
            CageFilm f;
            memset(&f, 0, sizeof(f));
            f.order = order;
            f.paused = p->paused; f.seeking = p->seeking; f.ended = p->ended; f.waiting = p->waiting; f.sound = p->sound.here; f.picture = p->video.here;
            f.ready = p->ready; f.w = p->w; f.h = p->h; f.duration = p->duration; f.time = p->time;
            if (p->problem) copyText(f.problem, sizeof(f.problem), p->problem);
            cageAsk(CAGE_FILM, at(&f), 0, 0);
        }
        cpuRelax();
    }
    playerFree(p);
}
void decoderMain(const CageNow* now) {
    g_now = now;
    g_file = reinterpret_cast<const uint8_t*>(now->file);
    g_len = now->fileLen;
    CageWork w;
    while (cageAsk(CAGE_WORK, at(&w), 0, 0) == 1) {
        w.word[sizeof(w.word) - 1] = '\0';
        int64_t v = 0;
        switch (w.job) {
            case JOB_OPEN: v = openIt(w); break;
            case JOB_DRAW: case JOB_READ: v = page(w); break;
            case JOB_PICTURE: v = picture(w); break;
            case JOB_TAGS: v = tags(); break;
            case JOB_PLAY: play(); break;
            default: break;
        }
        cageAsk(CAGE_DONE, static_cast<uint64_t>(v), 0, 0);
    }
}
