#ifndef X509_HPP
#define X509_HPP

#include <stdint.h>
#include <pubkey.hpp>

// X.509 certificates: parsing, and verification that a TLS server's chain is
// trusted for a host name (built-in or updated Mozilla root, signatures, dates,
// CA rights, name constraints, host name). Revocation is separate: see
// revocation.hpp. No I/O, so it can be tested on a host.

struct Span {
    const uint8_t* p;
    uint32_t n;
};
bool spanEqual(Span a, Span b);

// DER reader: take the next element off `in`. value = contents; whole
// (optional) includes the header. Rejects non-minimal lengths.
bool derTake(Span& in, uint8_t* tag, Span* value, Span* whole = nullptr);
bool derExpect(Span& in, uint8_t tag, Span* value, Span* whole = nullptr);
bool derTime(Span& in, int64_t* unixTime);

enum SigAlg : uint8_t { SIG_UNKNOWN, SIG_RSA256, SIG_RSA384, SIG_RSA512, SIG_EC256, SIG_EC384, SIG_EC512 };
SigAlg derSigAlg(Span algorithmIdentifier); // contents of the SEQUENCE
bool x509Signed(Span message, SigAlg alg, Span signature, const PublicKey& key);

struct Cert {
    Span tbs, issuer, subject, serial, signature;
    SigAlg alg;
    int64_t notBefore, notAfter;
    PublicKey key;              // type KEY_NONE if weak or unsupported
    bool isCa;
    int32_t pathLen;            // -1 = unlimited
    bool hasKeyUsage, certSign, digitalSignature;
    bool hasEku, serverAuth, ocspSigning;
    bool unknownCritical;
    Span altNames, permitted, excluded;
    Span ocspUrl, crlUrl;       // first http:// address of each kind
    bool used;
};
bool x509Parse(Span der, Cert* out);

struct CaRoot {
    uint8_t nameHash[32];   // SHA-256 of the DER subject name
    KeyType type;
    uint16_t len;
    uint32_t exponent;
    uint32_t offset;        // into the store's key data
    int64_t distrustAfter;  // refuse leaves issued after this time; 0 = no limit
};
struct TrustStore {
    const CaRoot* roots;
    const uint8_t* keys;
    uint32_t count;
};
const TrustStore& x509BuiltinRoots();
const TrustStore& x509Roots();              // the one in use
void x509UseRoots(const TrustStore& store); // the memory must stay valid

static const int CHAIN_MAX = 10;
struct CertChain {
    Cert certs[CHAIN_MAX];
    int count;
    // TLS 1.3 extensions sent along with the leaf certificate, if any.
    const uint8_t* leafExtensions;
    uint32_t leafExtensionsLen;
    // Set by x509VerifyServer: the trusted path from the leaf (path[0]) up. The
    // issuer of the last entry is a root, whose key is rootKey.
    int path[8];
    int pathLength;
    PublicKey rootKey;
};

// body is a TLS Certificate message without its 4-byte header. The chain points
// into it. Both functions return null, or a reason ("The certificate ...").
const char* x509ParseChain(const uint8_t* body, uint32_t len, bool tls13, CertChain* chain);
const char* x509VerifyServer(CertChain& chain, const char* host, int64_t now, PublicKey* leafKey);

// Verify a TLS handshake signature by its SignatureScheme code.
bool x509VerifyTlsSignature(const PublicKey& key, uint16_t scheme, bool tls12, const uint8_t* msg, uint32_t msgLen,
                            const uint8_t* sig, uint32_t sigLen);

// Parse a dotted IPv4 literal; false if host is not one.
bool x509ParseIpv4(const char* host, uint8_t out[4]);
bool x509IsAddress(const char* host);  // IPv4 or IPv6 literal

#endif
