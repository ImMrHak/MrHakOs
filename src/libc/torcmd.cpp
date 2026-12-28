// The tor command: switching Tor mode, and tests for each layer below it.
#include <tormode.hpp>
#include <clock.hpp>
#include <interrupts.hpp>
#include <nettools.hpp>
#include <serial.hpp>
#include <shell.hpp>
#include <string.hpp>
#include <text.hpp>
#include <web.hpp>

static void show(const char* text) { out("%s", text); }
static void printHex(const char* label, const uint8_t* d, int n) {
    out("%s", label);
    for (int i = 0; i < n; i++) out("%02x", d[i]);
    out("\n");
}

// Fetch through Tor even when Tor mode is off: it is on for this one request.
static bool torFetch(const char* url, WebResult* r) {
    bool was = g_torOnce;
    g_torOnce = true;
    WebRequest q;
    q.url = url;
    q.rotate = true;
    bool ok = webFetch(q, r);
    if (ok) Serial::writeString("[tor] exit stream data received\n");
    else if (!interruptRequested()) err("tor: %s\n", r->error);
    g_torOnce = was;
    if (!torModeActive()) torModeSet(false);
    return ok;
}
static int torIp() {
    WebResult r;
    out("  Checking the public address through the circuit...\n");
    bool ok = torFetch("https://api.ipify.org/", &r) && r.status == 200 && r.body.len < 64;
    if (ok) {
        out("  Your public IP through Tor: %s\n", r.body.text());
        Serial::writeString("[tor] public IP over Tor exit: "); Serial::writeString(r.body.text()); Serial::writeString("\n");
    }
    r.release();
    return ok ? 0 : 1;
}
static int torAnon(const char* host, const char* path) {
    char url[400];
    formatText(url, sizeof(url), "http://%s%s%s", host, path[0] == '/' ? "" : "/", path);
    out("  GET %s via Tor\n", url);
    WebResult r;
    bool ok = torFetch(url, &r);
    if (ok) out("  HTTP %d, %u bytes through Tor\n", r.status, static_cast<uint32_t>(r.body.len));
    r.release();
    return ok ? 0 : 1;
}
// An external Tor client, for onion services or as a comparison.
static int viaProxy(const char* url, const char* proxy, const char* portText) {
    uint32_t port;
    if (!parseNumber(portText, &port, 65535) || !port) return usageError("tor");
    if (torBlocks("tor proxy")) return 1;
    WebRequest q;
    q.url = url;
    q.socksHost = proxy;
    q.socksPort = static_cast<uint16_t>(port);
    WebResult r;
    out("  Asking %s through the SOCKS5 proxy %s:%u\n", url, proxy, port);
    bool ok = webFetch(q, &r);
    if (ok) { outBytes(r.body.text(), r.body.len); out("\n"); }
    else if (!interruptRequested()) err("tor: %s; nothing was sent directly\n", r.error);
    r.release();
    return ok ? 0 : 1;
}

static int torRotate(const char* arg) {
    uint32_t minutes;
    if (strcmp(arg, "each") == 0) torModeRotate(0);
    else if (strcmp(arg, "off") == 0) torModeRotate(TOR_ROTATE_NEVER);
    else if (*arg) {
        if (!parseNumber(arg, &minutes, 9999) || !minutes) { err("usage: tor rotate each | MINUTES | off\n"); return 2; }
        torModeRotate(minutes * 60000u);
    }
    uint32_t ms = torModeRotation();
    if (ms == 0) out("  New IP: for every request\n");
    else if (ms == TOR_ROTATE_NEVER) out("  New IP: only with `tor new`\n");
    else out("  New IP: on the first request after %u minutes of use\n", ms / 60000u);
    return 0;
}

static void torStatus(const TorDirectory* d) {
    TorRelay path[3];
    out("  Tor mode: %s\n", torModeActive() ? "ON (direct commands blocked)" : "off");
    if (d) out("  Relay list: %u relays, %u usable guards, %u exits, signed by %d of 9 authorities (verified)\n  From: %s\n", d->relays, d->usableGuards, d->exits, d->signatures, d->source);
    else out("  Relay list: not loaded yet\n");
    if (torModePath(path)) {
        out("  Circuit: up, 3 hops%s\n", torModeSpares() ? "; a spare with another exit is ready" : "");
        torDescribeRelay("Guard ", path[0], show);
        torDescribeRelay("Middle", path[1], show);
        torDescribeRelay("Exit  ", path[2], show);
    } else out("  Circuit: down (built on demand)\n");
    torRotate("");
}

// Descriptor, TLS, link handshake, ntor circuit to one relay, directory stream.
enum { UP_TO_LINK, UP_TO_CIRCUIT, UP_TO_STREAM };
static int torLayers(const TorRelay& guard, const uint8_t* knownKey, int depth) {
    uint8_t key[32];
    torDescribeRelay("Relay", guard, show);
    if (knownKey) memcpy(key, knownKey, 32);
    else {
        out("  [1/4] descriptor: fetching the relay's ntor onion key\n");
        if (!torFetchNtorKey(guard, key)) { out("        FAILED\n"); return 1; }
    }
    printHex("        ntor key B = ", key, 32);
    out("  [2/4] TLS, and [3/4] link handshake (VERSIONS, CERTS, NETINFO)\n");
    const char* stage;
    TorLink* link = TorLink::open(guard, &stage);
    if (!link) { out("        FAILED at %s\n", stage); return 1; }
    out("        %s / %s / %s; link version %d, %u certificates\n", link->tlsClient().versionName(), link->tlsClient().cipherName(), link->tlsClient().groupName(), link->version, link->certs);
    int status = 0;
    if (depth >= UP_TO_CIRCUIT) {
        out("  [4/4] ntor: CREATE2 -> CREATED2 (curve25519)\n");
        TorCircuit* c = TorCircuit::create(link, key, 9000);
        if (!c) { out("        FAILED\n"); status = 1; }
        else {
            out("        circuit id: %08x\n", c->id);
            printHex("        forward digest seed Df = ", c->keyProof, 20);
            out("  Circuit ESTABLISHED to the relay (1 hop, cryptographically verified).\n");
            if (depth >= UP_TO_STREAM) {
                static const char ASK[] = "GET /tor/status-vote/current/consensus.z HTTP/1.0\r\n\r\n";
                uint8_t body[1024];
                uint32_t n = 0;
                TorStream* s = c->beginDir();
                if (s && s->waitOpen(9000) && s->send(reinterpret_cast<const uint8_t*>(ASK), sizeof(ASK) - 1)) n = s->read(body, sizeof(body), 9000);
                if (s) s->close();
                if (n) { out("  Directory stream returned %u bytes over RELAY cells\n", n); Serial::writeString("[tor] RELAY stream data received\n"); }
                else { out("  Directory stream returned nothing\n"); status = 1; }
            }
            c->close();
        }
    }
    link->close();
    return status;
}

static bool hexBytes(const char* t, uint8_t* o, int n) {
    if (static_cast<int>(strlen(t)) != n * 2) return false;
    for (int i = 0; i < n * 2; i++) {
        char c = lowerChar(t[i]);
        int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (v < 0) return false;
        o[i / 2] = static_cast<uint8_t>(i % 2 ? o[i / 2] | v : v << 4);
    }
    return true;
}
static int base64(const char* in, uint8_t* o, int cap) {
    static const char A[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    uint32_t acc = 0;
    int bits = 0, n = 0;
    for (; *in && *in != '='; in++) {
        const char* p = A;
        while (*p && *p != *in) p++;
        if (!*p) return -1;
        acc = (acc << 6) | static_cast<uint32_t>(p - A);
        bits += 6;
        if (bits >= 8) { bits -= 8; if (n == cap) return -1; o[n++] = static_cast<uint8_t>(acc >> bits); }
    }
    return n;
}

static int torHelp() {
    out("  tor on               everything goes through Tor or is refused\n"
        "  tor off              back to the direct connection\n"
        "  tor new              switch to another exit (new public IP)\n"
        "  tor rotate each|MINUTES|off   change the IP by itself\n"
        "  tor ip               show the public IP through Tor\n"
        "  tor status           show the circuit and the relay list\n"
        "  tor anon [HOST [PATH]]        one HTTP request through three hops\n"
        " Through another Tor client:\n"
        "  tor onion HOST.onion [PATH] [PROXY PORT]   open an onion service (natively, or through a proxy)\n"
        "  tor proxy [PROXY PORT]        show the public IP through it\n"
        " Tests of the layers:\n"
        "  tor crypto | consensus | descriptor | link | circuit | stream\n"
        "  tor connect IP PORT FINGERPRINT NTOR-KEY    a relay of your choice\n");
    return 0;
}

int cmdTor(int argc, char** argv) {
    const char* what = argc > 1 ? argv[1] : "help";
    auto is = [&](const char* a, const char* b = "") { return strcmp(what, a) == 0 || strcmp(what, b) == 0; };
    auto arg = [&](int i, const char* other) { return i < argc ? argv[i] : other; };
    if (is("help", "--help")) return torHelp();
    if (is("crypto")) {
        bool ok = crypto_self_test();
        out("  SHA-1, SHA-256, HMAC, HKDF, AES-128, AES-128-GCM, X25519 against published vectors: %s\n", ok ? "PASS" : "FAIL");
        return ok ? 0 : 1;
    }
    if (is("rotate")) return torRotate(arg(2, ""));
    if (is("off", "stop")) {
        torModeSet(false);
        out("  Tor mode is now OFF. Commands use the real network address again.\n");
        return 0;
    }
    static const TorDirectory* loaded = nullptr;
    if (is("status")) { torStatus(loaded); return 0; }
    // From here on, stay closed if anything fails rather than silently sending
    // later requests from the real address.
    bool on = is("on", "start"), fresh = is("new", "newip");
    if (on || fresh) torModeSet(true);
    if (!netReady("tor")) return 1;
    if (on || fresh) {
        out(on ? "Tor mode\n" : "New Tor identity\n");
        bool ok = fresh ? torModeNew(show) : torModeBuild(show);
        loaded = torModeReady() ? torDirectory(nullptr) : loaded;
        if (ok) {
            Serial::writeString(fresh ? "[tor] new identity ready\n" : "[tor] persistent Tor mode ON\n");
            out(fresh ? "  You now leave Tor from a different address. Check it with `tor ip`.\n"
                      : "  Tor mode is ON. All network commands now go through Tor or are blocked.\n  `tor ip` shows your exit address; `tor off` returns to direct access.\n");
        } else {
            Serial::writeString("[tor] Tor mode ON without circuit (fail-closed)\n");
            out("  No circuit yet. Direct traffic stays BLOCKED; the next request tries again.\n  Run `tor off` to go back to a direct connection.\n");
        }
        return ok ? 0 : 1;
    }
    if (is("ip", "exitip")) return torIp();
    if (is("anon", "3hop")) return torAnon(arg(2, "example.com"), arg(3, "/"));
    if (is("proxy", "socks5")) return viaProxy("http://api.ipify.org/", arg(2, "10.0.2.2"), arg(3, "9050"));
    if (is("onion") && argc > 2) {
        char url[300];
        int p = argc > 3 && argv[3][0] == '/' ? 4 : 3;
        formatText(url, sizeof(url), "http://%s%s", argv[2], p == 4 ? argv[3] : "/");
        return argc > p ? viaProxy(url, arg(p, "10.0.2.2"), arg(p + 1, "9050")) : torAnon(argv[2], p == 4 ? argv[3] : "/");
    }
    if (is("connect")) {
        TorRelay r;
        memset(&r, 0, sizeof(r));
        copyText(r.nickname, sizeof(r.nickname), "manual");
        uint32_t port;
        uint8_t key[32];
        if (argc != 6 || !parseIpv4(argv[2], &r.ip) || !parseNumber(argv[3], &port, 65535) || !hexBytes(argv[4], r.id, 20) || base64(argv[5], key, 32) != 32) return usageError("tor");
        r.orPort = static_cast<uint16_t>(port);
        return torLayers(r, key, UP_TO_STREAM);
    }
    bool consensus = is("consensus", "bootstrap");
    int depth = is("link", "tls") ? UP_TO_LINK : is("circuit") ? UP_TO_CIRCUIT : is("stream", "native") ? UP_TO_STREAM : -1;
    if (!consensus && depth < 0 && !is("descriptor")) return usageError("tor");
    TorDirectory* d = torDirectory(show, consensus);
    if (!d) return 1;
    loaded = d;
    if (consensus) {
        out("  Relays: %u  Guards: %u  Exits: %u  Usable guards: %u\n", d->relays, d->guards, d->exits, d->usableGuards);
        torDescribeRelay("Guard candidate", d->guard[0], show);
        torDescribeRelay("Middle candidate", d->middle[0], show);
        torDescribeRelay("Exit candidate", d->exit[0], show);
        return 0;
    }
    if (depth >= 0) return torLayers(d->guard[0], nullptr, depth);
    uint8_t key[32];
    torDescribeRelay("Guard", d->guard[0], show);
    if (!torFetchNtorKey(d->guard[0], key)) { err("tor: descriptor fetch failed\n"); return 1; }
    printHex("  Descriptor matches the consensus; ntor onion key:\n    ", key, 32);
    return 0;
}
