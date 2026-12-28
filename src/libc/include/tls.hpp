#ifndef TLS_HPP
#define TLS_HPP

#include <stdint.h>
#include <network.hpp>
#include <crypto.hpp>
#include <aead.hpp>
#include <x509.hpp>

// TLS client for 1.3 (RFC 8446) and 1.2 (RFC 5246), and for 1.1 and 1.0 only when
// allowOld() was called.
//   Preferred: AES-GCM and ChaCha20-Poly1305 with X25519, P-256 or P-384
//   For older servers: AES-CBC, and finite-field Diffie-Hellman or RSA key
//   exchange. Never RC4, DES, export suites, or groups below 2048 bits.
//
// Server authentication: with WEB the certificate chain must be trusted
// for the name given to setServerName(), and the server must prove it holds the
// key, or handshake() fails before any application data is sent. With
// TOR_LINK certificates are ignored: relays use self-signed ones and prove
// their identity inside the protocol (ntor, bound to the signed consensus). The
// stream must already be open before handshake() is called.

// Where TLS records travel: a TCP connection or a stream inside a Tor circuit. recv returns fewer than `needed` bytes
// only on timeout or close. Plain function pointers: static constructors never
// run in this kernel, so objects with vtables are unsafe here.
struct TlsTransport {
    void* ctx;
    bool (*send)(void* ctx, const uint8_t* data, uint32_t len);
    uint32_t (*recv)(void* ctx, uint8_t* out, uint32_t needed, uint32_t timeoutMs);
};

TlsTransport tcpTransport(TcpConn* connection);

struct TlsBuffers;

class TlsClient {
public:
    enum Profile { WEB, TOR_LINK, WEB_INSECURE }; // the last accepts any certificate
    // Any number can exist at once. Null when out of memory.
    static TlsClient* create(const TlsTransport& t, Profile profile);
    static void destroy(TlsClient*& c);     // wipes the keys; null is fine
    void allowOld() { oldAllowed = true; }  // TLS 1.0 and 1.1
    void setAlpn(const char* protocol) { alpn = protocol; } // default http/1.1
    // For finding out the time: check that the chain is good at some moment, and
    // report from when to when, instead of comparing with this PC's clock.
    void ignoreClock() { clockUnknown = true; }
    void validity(int64_t* from, int64_t* to) const { *from = validFrom; *to = validTo; }
    // Key material bound to this session (RFC 5705 / 8446 7.5). TLS 1.3 only.
    bool exportKey(const char* label, const uint8_t* context, uint32_t contextLen, uint8_t* out, uint32_t len) const;
    // A record was cut short, or failed authentication: the stream is unusable.
    bool broken() const { return bad; }
    // False if the name is too long to use; the handshake then refuses to run.
    bool setServerName(const char* host);
    // Why the server's certificate was refused ("The certificate ..."), or null.
    const char* certificateProblem() const { return certProblem; }
    bool handshake(uint32_t timeoutMs);

    // Application-data I/O once established(). write() emits TLS records;
    // read() returns up to `needed` decrypted bytes (== needed on success).
    bool write(const uint8_t* data, uint32_t len);
    uint32_t read(uint8_t* out, uint32_t needed, uint32_t timeoutMs);
    // Whatever is available, up to cap, waiting for at least one byte.
    uint32_t readSome(uint8_t* out, uint32_t cap, uint32_t timeoutMs);

    bool established() const { return est; }
    // The server ended the session properly, so nothing was cut off.
    bool closedCleanly() const { return alertLvl == 1 && alertDesc == 0; }

    // What the server presented; valid until the next reset(). The chain is null
    // on the Tor link. The staple is a DER OCSPResponse, or null.
    const CertChain* peerChain() const { return certTrusted ? &chain : nullptr; }
    const uint8_t* ocspStaple(uint32_t* len) const { *len = stapleLen; return staple; }

    const char* stageName() const { return stage; }
    const char* versionName() const { return tls13 ? "TLSv1.3" : version == 0x0303 ? "TLSv1.2" : version == 0x0302 ? "TLSv1.1" : "TLSv1.0"; }
    const char* cipherName() const;
    const char* groupName() const { return group == 0x001d ? "X25519" : group == 0x0017 ? "P-256" : group == 0x0018 ? "P-384" : dhLen ? "DH" : "RSA"; }
    bool sawServerHello() const { return gotServerHello; }
    bool sawCertificate() const { return gotCertificate; }
    bool sawServerKeyExchange() const { return gotKeyShare; }
    bool sawServerFinished() const { return gotServerFinished; }
    uint8_t alertLevel() const { return alertLvl; }
    uint8_t alertDescription() const { return alertDesc; }

private:
    struct Direction {      // record protection in one direction
        union { AeadKey key; CbcKey cbc; };
        bool isCbc;
        uint8_t iv[16];     // TLS 1.2 GCM uses only the first four bytes
        uint64_t seq;
        bool on;
    };

    TlsBuffers* buf;
    TlsTransport io;
    uint32_t handshakeStart;    // for the total time limit
    bool webProfile;                // everything except the Tor link
    bool insecure;                  // skip trust, still check the signatures
    bool bad, est, tls13;
    bool oldAllowed, clockUnknown, encryptThenMac;
    uint16_t version;               // negotiated, 0x0303 for TLS 1.2
    const char* alpn;
    int64_t validFrom, validTo;
    uint8_t exporter[48];
    const char* stage;
    char serverName[256];

    // Transcript. The hash is known only after ServerHello, so the first
    // ClientHello is kept until then.
    HashCtx transcript;
    HashAlg hash;
    uint8_t hello[1200];
    uint32_t helloLen;

    uint8_t clientRandom[32], serverRandom[32], sessionId[32];
    uint16_t suite, group, offeredGroup;
    uint8_t priv[48];               // ephemeral key for offeredGroup
    uint8_t shared[RSA_MAX_BYTES];
    uint32_t dhLen;                 // finite-field Diffie-Hellman was used
    uint32_t sharedLen;

    uint8_t master[48];             // 1.3: master secret, 1.2: master secret
    uint8_t clientSecret[48], serverSecret[48]; // 1.3 traffic secrets
    Direction tx, rx;

    uint32_t hsLen, hsPos;          // handshake reassembly buffer
    uint32_t appPos, appLen;

    CertChain chain;
    bool certTrusted;               // chain is good for serverName
    bool keyProven;                 // server signed with the certificate's key
    const char* certProblem;
    PublicKey peerKey;              // points into chain
    const uint8_t* staple;
    uint32_t stapleLen;

    bool gotServerHello, gotKeyShare, gotCertificate, gotServerFinished;
    bool extendedMaster, clientCertWanted;
    uint8_t alertLvl, alertDesc;

    bool fail(const char* why) { stage = why; return false; }

    // Record layer
    bool sendRecord(uint8_t type, const uint8_t* data, uint32_t len);
    bool readRecord(uint8_t* type, uint8_t* out, uint32_t* len, uint32_t timeoutMs);
    void setKeys(Direction& d, const uint8_t* trafficSecret);
    void setKeys12(Direction& d, const uint8_t* block, bool server);
    bool sealCbc(uint8_t type, uint8_t* record, const uint8_t* data, uint32_t len, uint32_t* total);
    bool openCbc(uint8_t type, const uint8_t* in, uint32_t len, uint8_t* out, uint32_t* outLen);
    bool readKeyExchange(const uint8_t* b, uint32_t n, uint8_t* reply, uint32_t* replyLen);
    void noteAlert(const uint8_t* p, uint32_t len);

    // Handshake messages: *msg points at the header, *len counts it too.
    bool nextMessage(const uint8_t** msg, uint32_t* len, uint32_t timeoutMs);
    bool sendMessage(uint8_t type, const uint8_t* body, uint32_t len);
    void transcriptHash(uint8_t out[48]) const;

    bool makeKeyShare(uint16_t g, uint8_t* pub, uint32_t* pubLen);
    bool computeShared(const uint8_t* peer, uint32_t len);
    bool sendClientHello(const uint8_t* cookie, uint32_t cookieLen);
    bool readServerHello(uint32_t timeoutMs);
    bool finish13(uint32_t timeoutMs);
    bool finish12(uint32_t timeoutMs);
    bool checkCertificate(const uint8_t* body, uint32_t len);
    bool checkSignature(const uint8_t* sig, uint32_t len, const uint8_t* content, uint32_t contentLen);
    void takeStaple(const uint8_t* status, uint32_t len);
};

#endif // TLS_HPP
