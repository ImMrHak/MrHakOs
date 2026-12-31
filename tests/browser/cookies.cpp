// Cookies: dates, deleting, and a change that is told to another tab. Runs on this computer.
#include <privacy.hpp>
#include <cstdio>
#include <cstdlib>
#include <cstring>
void* kmallocAny(size_t n) { return malloc(n); }
void* kmalloc(size_t n) { return malloc(n); }
void* krealloc(void* p, size_t n) { return realloc(p, n); }
void kfree(void* p) { free(p); }
bool Buffer::append(const void* d, size_t n) { // the kernel's lives in heap.cpp
    if (len + n > limit) return false;
    char* p = static_cast<char*>(realloc(data, len + n + 1));
    if (!p) return false;
    if (n) memcpy(p + len, d, n);
    data = p; len += n; cap = len + 1; data[len] = 0;
    return true;
}
bool Buffer::append(const char* t) { return append(t, strlen(t)); }
static int g_bad = 0;
#define IS(x) do { if (!(x)) { g_bad++; printf("cookies: line %d is wrong\n", __LINE__); } } while (0)
int main() {
    IS(cookieDate("Wed, 21 Oct 2026 07:28:00 GMT") == 1792567680);
    IS(cookieDate("Wednesday, 21-Oct-26 07:28:00 GMT") == 1792567680);
    IS(cookieDate("Wed Oct 21 07:28:00 2026") == 1792567680);
    IS(cookieDate("Thu, 01 Jan 1970 00:00:00 GMT") == 0 && cookieDate("Mon, 01-Jan-1900 00:00:00 GMT") == 0);
    IS(cookieDate("Tue, 29 Feb 2028 00:00:01 GMT") == 1835395201);
    IS(cookieDate("0") == -1 && cookieDate("") == -1 && cookieDate("never") == -1 && cookieDate("99 Foo 2020") == -1);
    const int64_t now = 1798750000;
    CookieJar a, b;
    Buffer r;
    auto of = [&](CookieJar& j) { static char t[512]; Buffer o; j.header("www.site.com", "/", true, now, o); snprintf(t, sizeof(t), "%s", o.text()); o.release(); return t; };
    a.store("www.site.com", "/", true, "x=1; Path=/; Domain=site.com; Secure; HttpOnly; Expires=Fri, 31 Dec 2027 23:59:59 GMT", now, false, &r);
    IS(!strcmp(of(a), "x=1"));
    b.apply(r.data, r.len);
    IS(!strcmp(of(b), "x=1") && b.count == 1 && b.first->http && b.first->secure && b.first->whole && b.first->until == 1830297599);
    r.clear();
    a.store("www.site.com", "/", true, "x=; Path=/; Domain=site.com; Expires=Wed, 01 Jan 2025 00:00:00 GMT", now, false, &r); // the past: it goes
    b.apply(r.data, r.len);
    IS(!*of(a) && !*of(b) && !b.count);
    r.clear();
    a.store("www.site.com", "/", true, "y=2; Max-Age=60; Expires=Wed, 01 Jan 2025 00:00:00 GMT", now, false, &r); // the age counts more
    IS(!strcmp(of(a), "y=2"));
    a.store("www.site.com", "/", true, "z=1; Domain=com", now, false, nullptr); // for a whole suffix: refused
    IS(!strcmp(of(a), "y=2"));
    srand(1);
    for (int i = 0; i < 100000; i++) { // damaged ones
        char t[80];
        const size_t n = static_cast<size_t>(rand()) % sizeof(t);
        for (size_t k = 0; k < n; k++) t[k] = static_cast<char>(rand() % 4 ? rand() % 128 : 0);
        char* own = static_cast<char*>(malloc(n));
        memcpy(own, t, n);
        b.apply(own, n);
        free(own);
    }
    printf(g_bad ? "cookies: %d mistakes\n" : "cookies: all right\n", g_bad);
    a.clear(); b.clear(); r.release();
    return g_bad != 0;
}
