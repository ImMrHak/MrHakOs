#ifndef PRIVACY_HPP
#define PRIVACY_HPP

#include <stdint.h>
#include <heap.hpp>

// What the browser keeps from sites and what it refuses. No network, no screen.

static const uint32_t URL_MAX_LEN = 16384;

// The registrable part of a host: news.bbc.co.uk -> bbc.co.uk. Everything is
// kept apart per site: circuits, cookies, permissions.
void siteOf(const char* host, char* out, uint32_t cap);
bool sameHouse(const char* host, const char* site); // both belong to one company
bool isTracker(const char* host);
bool isAdvert(const char* host, const char* path);      // of another site: names and paths that only advertising and counting use
extern const char ADVERT_SHEET[];                       // hides the places that wait for it           // advertising and analytics
int trackerCount();

// Resolve an address found on a page. Encodes what must be encoded, turns
// letters of other scripts in a host into xn--, and drops login names.
bool urlJoin(const char* base, const char* rel, char* out, uint32_t cap);
// Remove identifiers added for tracking, and go straight to the target of links
// that lead through a counting page. Returns how many things were removed.
int cleanUrl(char* url, uint32_t cap);
void urlEncode(Buffer& b, const char* text, size_t n, bool form); // form: blanks as +
void urlHost(const char* url, char* out, uint32_t cap);
bool isOnion(const char* host);

// Cookies: only from the site of the page itself, only in memory.
struct Cookie { char* domain; char* path; char* name; char* value; bool whole, secure, http; int64_t until; uint32_t used; Cookie* next; }; // whole: for all hosts below the domain; http: scripts do not get it
struct CookieJar {
    Cookie* first = nullptr;
    int count = 0;
    uint32_t turn = 0;
    void store(const char* host, const char* path, bool https, const char* line, int64_t now, bool script = false, Buffer* record = nullptr); // record: what changed, for apply()
    void apply(const char* record, size_t n); // the same change in another tab
    void header(const char* host, const char* path, bool https, int64_t now, Buffer& out, bool script = false); // "a=b; c=d"
    int forSite(const char* site) const;
    void clear();
private:
    void put(Cookie* c, bool gone);
};

// The day in a date such as "Wed, 21 Oct 2026 07:28:00 GMT", in seconds since 1970; -1: none.
int64_t cookieDate(const char* text);

#endif
