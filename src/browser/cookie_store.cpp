#include <cookie_store.hpp>
#include <heap.hpp>
#include <string.hpp>

static const uint32_t MOST = 1000;
static struct Piece { uint64_t key; uint32_t number, len; uint8_t* d; } g_pieces[MOST];
static uint32_t g_version = 0;

static void drop(Piece& p) { if (p.d) { memset(p.d, 0, p.len); kfree(p.d); } p = {0, 0, 0, nullptr}; }
uint32_t cookiesVersion() { return g_version; }
void cookiesPut(uint64_t key, const uint8_t* d, uint32_t n) {
    if (n > COOKIE_PIECE) return;
    if (!key) for (Piece& p : g_pieces) drop(p); // the others learn of it by a piece of their own
    Piece* at = nullptr;
    for (Piece& p : g_pieces) if (p.number && p.key == key) at = &p;
    if (!at) { at = g_pieces; for (Piece& p : g_pieces) if (p.number < at->number) at = &p; } // an empty place, or the oldest
    if (at->number && at->len == n && at->key == key && (!n || !memcmp(at->d, d, n))) return;
    uint8_t* own = static_cast<uint8_t*>(kmallocAny(n + 1));
    if (!own) return;
    if (n) memcpy(own, d, n);
    drop(*at);
    *at = {key, ++g_version, n, own};
}
uint32_t cookiesNext(uint32_t* since, uint8_t* to, uint32_t room) {
    const Piece* next = nullptr;
    for (const Piece& p : g_pieces) if (p.number > *since && (!next || p.number < next->number)) next = &p;
    if (!next || next->len > room) { *since = g_version; return 0; }
    memcpy(to, next->d, next->len);
    *since = next->number;
    return next->len;
}
