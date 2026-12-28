#ifndef REVOCATION_HPP
#define REVOCATION_HPP

#include <stdint.h>
#include <x509.hpp>

// Certificate revocation: has the authority cancelled this certificate before
// its end date? Sources, in order: the answer cache, an OCSP response stapled by
// the server, an OCSP query, and the authority's revocation list (CRL). Every
// answer must be signed by the issuer and be current. No I/O here: the caller
// downloads what revocationCheck() asks for.

enum RevStatus : uint8_t {
    REV_GOOD,
    REV_REVOKED,
    REV_NEED,           // download target.ocspUrl or target.crlUrl, then apply
    REV_NO_SOURCE       // the certificate names no way to check it
};

// What is needed to ask about one certificate, copied out of the chain so it
// survives the connection being closed.
struct RevTarget {
    uint8_t serial[64];  uint32_t serialLen;
    uint8_t issuer[768]; uint32_t issuerLen;    // DER name
    uint8_t keyData[RSA_MAX_BYTES];
    PublicKey issuerKey;                        // points at keyData
    char ocspUrl[256], crlUrl[256];             // empty = none
    bool isCa;
};

// Checks the verified path in chain. On REV_NEED target is filled in. *who is
// "certificate" or "issuing authority" for messages.
RevStatus revocationCheck(const CertChain& chain, const uint8_t* staple, uint32_t stapleLen, int64_t now,
                          RevTarget* target, const char** who);

// Build a DER OCSPRequest for target. Returns its length, or 0.
uint32_t revocationOcspRequest(const RevTarget& target, uint8_t* out, uint32_t cap);

// Verify a downloaded answer and remember it. Returns null if it settled the
// question (good or revoked), otherwise why it was not usable.
const char* revocationApplyOcsp(const RevTarget& target, const uint8_t* der, uint32_t len, int64_t now);
const char* revocationApplyCrl(const RevTarget& target, const uint8_t* der, uint32_t len, int64_t now);
void revocationForget();        // drop the cache (after a large clock change)

#endif
