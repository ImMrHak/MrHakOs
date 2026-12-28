#ifndef TOR_VERIFY_HPP
#define TOR_VERIFY_HPP

#include <stdint.h>
#include <crypto.hpp>
#include <pubkey.hpp>

// Authenticates a Tor network consensus against the hard-coded directory
// authorities (dir-spec: key certificates and consensus signatures). Pure
// computation with no I/O, so it can also be compiled and tested on a host.

// "YYYY-MM-DD HH:MM:SS" (UTC) to Unix seconds; 0 if malformed.
int64_t torParseTime(const char* text);

// Incrementally hashes the signed part of a consensus and keeps its signatures.
// Feed the HTTP body only, starting at "network-status-version".
struct ConsensusHasher {
    Sha1Ctx sha1;
    Sha256Ctx sha256;           // for the "microdesc" flavor
    bool micro;
    uint8_t digest[32];
    bool sealed;                // digest is final; bytes now go to tail
    uint32_t matched;           // progress matching "directory-signature "
    bool lineStart;
    bool overflow;
    char tail[16384];           // the signature section, NUL-terminated
    uint32_t tailLen;
};
void consensusHashInit(ConsensusHasher* h, bool micro = false);
void consensusHashFeed(ConsensusHasher* h, const uint8_t* data, uint32_t len);

static const int TOR_AUTHORITY_TOTAL = 9;
static const int TOR_AUTHORITY_QUORUM = 5; // strict majority

// Count distinct known authorities with a valid signature over the consensus.
// certs is the NUL-terminated reply body of /tor/keys/all; now is Unix time.
int consensusCountSignatures(const ConsensusHasher* h, const char* certs, int64_t now);

#endif
