#ifndef ROOTS_HPP
#define ROOTS_HPP

#include <stdint.h>
#include <heap.hpp>
#include <x509.hpp>

// Keeps the list of trusted authorities current. The built-in list ages with the
// kernel, so it is refreshed from Mozilla's own source file (certdata.txt), over
// HTTPS verified against the list in use. That file also carries the dates from
// which Mozilla distrusts an authority, which ready-made .pem bundles lose.

struct RootSet {
    CaRoot* roots = nullptr;
    uint8_t* keys = nullptr;
    uint32_t count = 0, keyBytes = 0;
    uint32_t skipped = 0;       // trusted, but with a key type we cannot verify
    Buffer pem;                 // for /etc/ssl/certs/ca-certificates.crt
    void release();
};
// Parse certdata.txt. Returns null or an error message. Pure computation.
const char* rootsParse(const char* text, uint32_t len, RootSet* out);
// Refuse a list that is implausibly different from the one in use.
const char* rootsCheck(const RootSet& fresh, const TrustStore& current);

// Download, check and activate. Returns null or an error message.
const char* rootsUpdate();
int64_t rootsUpdated();         // Unix time of the list in use
bool rootsAreBuiltin();
uint32_t rootsAdded();          // by the last update, compared with the built-in list
uint32_t rootsRemoved();
bool rootsUpdateDue();          // older than a month and not tried recently

#endif
