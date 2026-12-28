#ifndef TOR_HPP
#define TOR_HPP

#include <stdint.h>
#include <network.hpp>
#include <tls.hpp>
#include <crypto.hpp>
#include <ed25519.hpp>
#include <heap.hpp>
#include <task.hpp>

// Native Tor client. A TorLink is the TLS connection to the guard; it carries any
// number of TorCircuits, and each circuit any number of TorStreams. Every link has
// a task of its own that receives cells and hands them out, so the functions here
// only wait for their own result.

// ntor onion handshake (tor-spec 5.1.4). Pure functions so they can be unit
// tested offline against a reference ntor responder.
//   hdata84 receives NODEID(20) || B(32) || X(32) for the CREATE2 cell.
void ntor_client_begin(const uint8_t nodeId[20], const uint8_t B[32],
                       uint8_t xPriv[32], uint8_t X[32], uint8_t hdata84[84]);
//   Verify the responder's reply (Y, AUTH) and, on success, derive 72 bytes of
//   key material (Df[20] | Db[20] | Kf[16] | Kb[16]). Returns false if AUTH fails.
bool ntor_client_finish(const uint8_t nodeId[20], const uint8_t B[32],
                        const uint8_t xPriv[32], const uint8_t X[32],
                        const uint8_t Y[32], const uint8_t AUTH[32],
                        uint8_t keyMaterial[72]);

// ---------------------------------------------------------------------------
// Directory: relay selection from the network consensus
// ---------------------------------------------------------------------------
struct TorRelay {
    char nickname[20];
    uint8_t id[20];         // RSA identity digest
    uint8_t digest[20];     // SHA-1 of the relay's server descriptor
    uint32_t ip;
    uint16_t orPort;
};

struct TorDirectory {
    static const int GUARDS = 8, MIDDLES = 16, EXITS = 64; // independent random picks
    bool ready;
    const char* source;             // authority the consensus came from
    uint32_t bytes;
    uint32_t relays, guards, exits, fast, stable, running, valid, usableGuards;
    int64_t validUntil;             // Unix time after which it must be replaced
    int signatures;                 // authorities whose signature was verified
    TorRelay guard[GUARDS];
    TorRelay middle[MIDDLES];
    TorRelay exit[EXITS];           // policy allows ports 80 and 443
};

// Stream the full consensus from a directory authority (random starting point,
// falling back through the rest) and fill every slot with an independent random
// relay, weighted by bandwidth and the consensus position weights. The list is
// used only if a majority of the nine hard-coded authorities signed it and it is
// current. progress may be null. keepGuard (optional, an identity digest) stays
// in guard[0] if that relay is still a usable guard: changing guards often would
// expose more of the user's traffic to different first relays.
bool torFetchDirectory(TorDirectory* dir, void (*progress)(const char* text),
                       const uint8_t* keepGuard = nullptr);

class TorCircuit;

// Fetch a relay's ntor onion key. The descriptor must hash to the digest in the
// consensus, otherwise it is rejected. listed (optional, three entries) reports
// which of the three relays in path the relay declares as its own family.
//
// The direct form asks an authority in the clear, so an observer learns which
// relay was asked about: use it only for the guard, which they see anyway.
// offline reports that no authority was reachable.
bool torFetchNtorKey(const TorRelay& relay, uint8_t key[32], bool* offline = nullptr,
                     const TorRelay* path = nullptr, bool* listed = nullptr);
// The circuit form asks the current last hop, encrypted. That hop is about to be
// told the relay's address by EXTEND2, so nobody learns anything new.
bool torFetchNtorKeyVia(TorCircuit& circuit, const TorRelay& relay, uint8_t key[32],
                        const TorRelay* path = nullptr, bool* listed = nullptr);

// Relays that must not share a circuit: same relay or same /16 network.
bool torRelaysConflict(const TorRelay& a, const TorRelay& b);

struct TorHop {
    Sha1Ctx fwdDigest;     // running SHA-1 over relay cells we send
    Sha1Ctx bwdDigest;     // running SHA-1 over relay cells we receive
    AesCtrState fwdCipher; // AES-128-CTR forward
    AesCtrState bwdCipher; // AES-128-CTR backward
    // DATA cells received from this hop since the last circuit SENDME. Every hop
    // has its own window: a SENDME at the wrong cell makes it drop the circuit.
    uint16_t dataCells;
    // The last hop to an onion service: SHA3-256 and AES-256 instead.
    bool onion;
    Sha3Ctx fwd3, bwd3;
    struct Ctr { uint8_t schedule[240], counter[16], stream[16], pos; } fwdKey, bwdKey;
};

struct TorStream {
    enum State : uint8_t { OPENING, OPEN, ENDED };
    // Why a stream ended (tor-spec 6.3), for the cases that matter here.
    enum Reason : uint8_t { MISC = 1, RESOLVE_FAILED = 2, REFUSED = 3, EXIT_POLICY = 4, DESTROYED = 5, DONE = 6, TIMEOUT = 7, NO_ROUTE = 8 };

    // Wait for the answer to begin(). False if it ended or time ran out.
    bool waitOpen(uint32_t timeoutMs);
    bool send(const uint8_t* data, uint32_t len);
    // As TcpConn: fewer than `needed` bytes only on timeout or end of stream.
    uint32_t read(uint8_t* out, uint32_t needed, uint32_t timeoutMs);
    uint32_t readSome(uint8_t* out, uint32_t cap, uint32_t timeoutMs);
    void close();                   // tells the exit, frees the stream

    TorCircuit* circuit;
    uint16_t id;
    State state;
    uint8_t reason;
    Buffer rx;                      // received; the first `used` bytes were read
    size_t used;
    uint16_t cells;                 // DATA cells since the last stream SENDME
    int32_t sendWindow;
    TorStream* next;
private:
    friend class TorCircuit;
    void acknowledge();
};

class TorLink {
public:
    // TCP, TLS and the link handshake. Null on failure, with the step in *stage.
    static TorLink* open(const TorRelay& guard, const char** stage);
    void close();                   // ends every circuit; freed once they are closed
    bool alive() const { return !dead; }
    const TlsClient& tlsClient() const { return *tls; }

    TorRelay guard;
    int version;
    uint8_t certs;
private:
    friend class TorCircuit;
    friend struct TorStream;
    TcpConn* tcp;
    TlsClient* tls;
    uint8_t circIdLen;
    bool dead, released, gotNetinfo;
    TorCircuit* circuits;
    Mutex writing;

    static void receiver(void* self);
    bool handshake(uint32_t timeoutMs);
    bool sendCell(uint32_t circuit, uint8_t command, const uint8_t payload[509]);
    // One cell. False on timeout (link fine) or when the link broke (dead).
    bool readCell(uint32_t* circuit, uint8_t* command, uint8_t* payload, uint32_t cap, uint32_t* len, uint32_t timeoutMs);
};

class TorCircuit {
public:
    // First hop. Null if the guard refused or failed to prove its identity.
    static TorCircuit* create(TorLink* link, const uint8_t ntorKey[32], uint32_t timeoutMs);
    bool extend(const TorRelay& relay, const uint8_t ntorKey[32], uint32_t timeoutMs);
    // specs: count and link specifiers as in EXTEND2, from an onion descriptor.
    bool extendTo(const uint8_t* specs, uint32_t specLen, const uint8_t id[20], const uint8_t ntorKey[32], uint32_t timeoutMs);
    void addOnionHop(const uint8_t keys[128]); // the service itself, after the rendezvous
    // A message to the last hop outside of streams, and its answer.
    bool control(uint8_t command, const uint8_t* data, uint16_t len);
    bool waitAnswer(uint8_t wanted, uint32_t timeoutMs);
    // The host name goes to the exit as text, so DNS happens there and never here.
    TorStream* begin(const char* host, uint16_t port);
    TorStream* beginDir();          // directory service of the last hop
    bool alive() const { return !dead && link->alive(); }
    void close();                   // ends its streams

    static const int HOPS = 5;
    TorRelay path[HOPS];
    uint8_t hopKey[HOPS][32];       // ntor onion keys, to describe a hop to others
    int hopCount;
    uint32_t id;
    TorStream* streams;
    uint8_t keyProof[20];           // first digest seed of hop 1
private:
    friend class TorLink;
    friend struct TorStream;
    TorLink* link;
    TorHop hops[HOPS];
    bool dead;
    uint16_t nextStream;
    int32_t sendWindow;
public:
    uint8_t answer;                 // CREATED2, EXTENDED2 or 0 while waiting
    uint8_t answerData[498];
private:
    TorCircuit* next;

    TorStream* open(uint8_t command, const uint8_t* body, uint16_t len);
    bool sendRelay(uint8_t command, uint16_t stream, const uint8_t* data, uint16_t len, bool early = false);
    void receive(uint8_t* payload); // from the link's task
    void addHop(const uint8_t keys[72]);
};

#endif // TOR_HPP
