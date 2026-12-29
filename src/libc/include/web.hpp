#ifndef WEB_HPP
#define WEB_HPP

#include <stdint.h>
#include <heap.hpp>

// The one HTTP/HTTPS client of the system: curl, wget, DNS-over-HTTPS,
// certificate status checks and root-list updates all use it. In Tor mode it
// goes through the circuit and never connects directly.

struct WebSession;          // an open connection kept for the next request
WebSession* webSessionCreate();
void webSessionFree(WebSession*& s);
// The bare connection, after an answer to `upgrade`:
uint32_t webSessionRead(WebSession* s, uint8_t* out, uint32_t cap, uint32_t timeoutMs); // 0: nothing came
bool webSessionWrite(WebSession* s, const uint8_t* d, uint32_t n);
bool webSessionAlive(const WebSession* s);

struct WebResult;
struct WebRequest {
    const char* url = nullptr;
    const char* method = "GET";
    const char* headers = nullptr;      // extra header lines, each ending in CRLF
    const char* userAgent = nullptr;    // null = default
    const uint8_t* body = nullptr;
    uint32_t bodyLen = 0;
    uint32_t maxBytes = 32u << 20;
    uint32_t timeoutMs = 20000;         // silence, not total time
    bool follow = false;                // redirects, up to 10
    bool insecure = false;              // accept any certificate
    bool ignoreRevocation = false;      // accept if the status cannot be fetched
    bool upgrade = false;               // status 101 ends HTTP: the session is then a bare connection
    bool rotate = false;                // Tor: apply `tor rotate`
    bool oldTls = false;                // also accept TLS 1.0 and 1.1
    bool stapleOnly = false;            // revocation: use what is at hand, fetch nothing
    bool clockUnknown = false;          // see TlsClient::ignoreClock
    bool statusCheck = false;           // set for revocation downloads: http:// only
    bool publicOnly = false;            // refuse addresses of the own network
    int family = 0;                     // 4 or 6 to insist on one
    uint32_t connectMs = 6000;
    WebSession* session = nullptr;      // reuse and keep the connection
    const char* socksHost = nullptr;    // SOCKS5 proxy
    uint16_t socksPort = 1080;
    void (*progress)(uint32_t got, uint32_t total) = nullptr; // total 0 = unknown
    void (*arriving)(void* owner, WebResult* r) = nullptr;     // may take the body away piece by piece, and may wait
    void* owner = nullptr;
    void (*trace)(char kind, const char* text) = nullptr;     // '*' info, '>' sent, '<' received
};

struct WebResult {
    int code = 0;                       // curl exit code, 0 = success
    char error[256] = "";
    int status = 0;                     // HTTP status
    Buffer head;                        // status line and headers of the last response
    Buffer body;
    char url[2048] = "";                // final address after redirects
    int64_t validFrom = 0, validTo = 0; // of the server's certificates
    uint32_t elapsedMs = 0;
    bool inside = false;                // it came from the own network
    void release() { head.release(); body.release(); }
};

// True when a complete response arrived, whatever its HTTP status.
bool webFetch(const WebRequest& request, WebResult* result);

// First value of a header, or false. Names are compared without case.
bool webHeader(const Buffer& head, const char* name, char* out, uint32_t cap);

struct IpAddr;
bool ipInside(const IpAddr& ip);        // this computer, or one of the own network

struct WebUrl {
    bool https;
    char host[256];
    uint16_t port;
    char path[16384];                   // with query, without fragment
};
bool webParseUrl(const char* url, WebUrl* out);

#endif
