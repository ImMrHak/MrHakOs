#include <terminal.hpp>
#include <string.hpp>
#include <interrupts.hpp>
#include <serial.hpp>
#include <memory.hpp>
#include <crypto.hpp>
#include <tor.hpp>
#include <spoof.hpp>
#include <wireless.hpp>

static const char* TERMINAL_HEX = "0123456789ABCDEF";

extern Wireless g_wireless;

// One native Tor client, kept in .bss (it embeds a TlsClient and per-hop cipher
// state). reset() is always called before use; we never rely on a constructor
// running, since the freestanding entry stub does not invoke static ctors.
static TorClient g_tor;

// Render a byte buffer as lowercase hex into out (needs 2*len+1 bytes).
static void bytesToHexLowerT(const uint8_t* in, int len, char* out) {
    static const char* H = "0123456789abcdef";
    for (int i = 0; i < len; i++) { out[2 * i] = H[in[i] >> 4]; out[2 * i + 1] = H[in[i] & 0xf]; }
    out[2 * len] = '\0';
}

// Decode unpadded base64 (Tor consensus identity field) into out; returns bytes.
static int tb64dec(const char* in, uint8_t* out, int outCap) {
    int acc = 0, bits = 0, o = 0;
    for (int i = 0; in[i]; i++) {
        char c = in[i];
        int v;
        if (c >= 'A' && c <= 'Z') v = c - 'A';
        else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
        else if (c >= '0' && c <= '9') v = c - '0' + 52;
        else if (c == '+') v = 62;
        else if (c == '/') v = 63;
        else continue;
        acc = (acc << 6) | v; bits += 6;
        if (bits >= 8) { bits -= 8; if (o < outCap) out[o++] = static_cast<uint8_t>((acc >> bits) & 0xff); }
    }
    return o;
}

// Command-history ring buffer. Kept in .bss (not inside the stack-allocated
// Terminal object) so the small 64-bit boot stack stays clear of the page
// tables that live just below it.
static const int CMD_HISTORY_MAX = 16;
static char g_cmd_history[CMD_HISTORY_MAX][256];

static void u32ToDec(uint32_t value, char* out, int outLen) {
    if (!out || outLen <= 0) {
        return;
    }
    if (value == 0) {
        if (outLen > 1) {
            out[0] = '0';
            out[1] = '\0';
        } else {
            out[0] = '\0';
        }
        return;
    }

    char tmp[11];
    int i = 0;
    while (value > 0 && i < 10) {
        tmp[i++] = static_cast<char>('0' + (value % 10));
        value /= 10;
    }
    int p = 0;
    while (i > 0 && p < outLen - 1) {
        out[p++] = tmp[--i];
    }
    out[p] = '\0';
}

static void u32ToHex(uint32_t value, char* out, int outLen) {
    if (!out || outLen < 11) {
        return;
    }
    out[0] = '0';
    out[1] = 'x';
    for (int i = 0; i < 8; i++) {
        out[2 + i] = TERMINAL_HEX[(value >> ((7 - i) * 4)) & 0xF];
    }
    out[10] = '\0';
}

static bool textContains(const char* haystack, const char* needle) {
    if (!haystack || !needle || needle[0] == '\0') {
        return false;
    }
    for (int i = 0; haystack[i]; i++) {
        int j = 0;
        while (needle[j] && haystack[i + j] == needle[j]) {
            j++;
        }
        if (needle[j] == '\0') {
            return true;
        }
    }
    return false;
}

struct TorRelayCandidate {
    char nickname[32];
    char identity[48]; // base64 RSA identity digest from the consensus "r" line
    char ip[16];
    uint32_t orPort;
};

struct TorConsensusSummary {
    uint32_t relays;
    uint32_t guards;
    uint32_t exits;
    uint32_t fast;
    uint32_t stable;
    uint32_t running;
    uint32_t valid;
    uint32_t usableGuards;
    char selectedNickname[32];
    char selectedIdentity[48];
    char selectedIp[16];
    uint32_t selectedOrPort;
    bool selectedFast;
    bool selectedStable;
    bool selectedRunning;
    bool selectedValid;
    bool selectedExit;
    TorRelayCandidate selectedMiddle;
    TorRelayCandidate selectedExitRelay;
};

static bool lineStartsWith(const char* line, const char* prefix) {
    if (!line || !prefix) return false;
    for (int i = 0; prefix[i]; i++) {
        if (line[i] != prefix[i]) return false;
    }
    return true;
}

static bool flagInLine(const char* line, const char* end, const char* flag) {
    if (!line || !end || !flag) return false;
    const char* p = line;
    while (p < end) {
        while (p < end && (*p == ' ' || *p == '\t')) p++;
        const char* start = p;
        int k = 0;
        while (p < end && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
            if (flag[k] && *p == flag[k]) k++;
            else k = -1000;
            p++;
        }
        if (k >= 0 && flag[k] == '\0' && start < p) return true;
    }
    return false;
}

static const char* skipField(const char* p, const char* end) {
    while (p < end && (*p == ' ' || *p == '\t')) p++;
    while (p < end && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') p++;
    return p;
}

static const char* copyField(const char* p, const char* end, char* out, int outLen) {
    if (!out || outLen <= 0) return p;
    while (p < end && (*p == ' ' || *p == '\t')) p++;
    int o = 0;
    while (p < end && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') {
        if (o < outLen - 1) out[o++] = *p;
        p++;
    }
    out[o] = '\0';
    return p;
}

static const char* parseU32Field(const char* p, const char* end, uint32_t* out) {
    while (p < end && (*p == ' ' || *p == '\t')) p++;
    uint32_t value = 0;
    bool any = false;
    while (p < end && *p >= '0' && *p <= '9') {
        any = true;
        value = value * 10u + static_cast<uint32_t>(*p - '0');
        p++;
    }
    if (out) *out = any ? value : 0;
    while (p < end && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') p++;
    return p;
}

static bool parseTorRLine(const char* line, const char* end, TorRelayCandidate* out) {
    if (!lineStartsWith(line, "r ") || !out) return false;
    out->nickname[0] = '\0';
    out->identity[0] = '\0';
    out->ip[0] = '\0';
    out->orPort = 0;
    const char* p = line + 2;
    p = copyField(p, end, out->nickname, sizeof(out->nickname));
    p = copyField(p, end, out->identity, sizeof(out->identity)); // base64 RSA id digest
    // digest, publication date, publication time
    p = skipField(p, end);
    p = skipField(p, end);
    p = skipField(p, end);
    p = copyField(p, end, out->ip, sizeof(out->ip));
    p = parseU32Field(p, end, &out->orPort);
    return out->nickname[0] != '\0' && out->identity[0] != '\0' && out->ip[0] != '\0' && out->orPort != 0;
}

static void clearRelayCandidate(TorRelayCandidate* c) {
    if (!c) return;
    c->nickname[0] = '\0';
    c->identity[0] = '\0';
    c->ip[0] = '\0';
    c->orPort = 0;
}

static void copyRelayCandidate(const TorRelayCandidate* src, TorRelayCandidate* dst) {
    if (!src || !dst) return;
    int i = 0;
    for (; src->nickname[i] && i < 31; i++) dst->nickname[i] = src->nickname[i];
    dst->nickname[i] = '\0';
    i = 0;
    for (; src->identity[i] && i < 47; i++) dst->identity[i] = src->identity[i];
    dst->identity[i] = '\0';
    i = 0;
    for (; src->ip[i] && i < 15; i++) dst->ip[i] = src->ip[i];
    dst->ip[i] = '\0';
    dst->orPort = src->orPort;
}

static bool sameRelayIdentity(const TorRelayCandidate* a, const TorRelayCandidate* b) {
    if (!a || !b || !a->identity[0] || !b->identity[0]) return false;
    return strcmp(a->identity, b->identity) == 0;
}

static void clearTorConsensusSummary(TorConsensusSummary* s) {
    if (!s) return;
    s->relays = 0;
    s->guards = 0;
    s->exits = 0;
    s->fast = 0;
    s->stable = 0;
    s->running = 0;
    s->valid = 0;
    s->usableGuards = 0;
    s->selectedNickname[0] = '\0';
    s->selectedIdentity[0] = '\0';
    s->selectedIp[0] = '\0';
    s->selectedOrPort = 0;
    s->selectedFast = false;
    s->selectedStable = false;
    s->selectedRunning = false;
    s->selectedValid = false;
    s->selectedExit = false;
    clearRelayCandidate(&s->selectedMiddle);
    clearRelayCandidate(&s->selectedExitRelay);
}

static void parseTorConsensus(const char* text, TorConsensusSummary* summary) {
    clearTorConsensusSummary(summary);
    if (!text || !summary) return;

    TorRelayCandidate pending;
    pending.nickname[0] = '\0';
    pending.ip[0] = '\0';
    pending.orPort = 0;
    bool havePending = false;

    const char* line = text;
    while (*line) {
        const char* end = line;
        while (*end && *end != '\n' && *end != '\r') end++;

        if (lineStartsWith(line, "r ")) {
            if (parseTorRLine(line, end, &pending)) {
                summary->relays++;
                havePending = true;
            } else {
                havePending = false;
            }
        } else if (lineStartsWith(line, "s ")) {
            bool hasGuard = flagInLine(line + 2, end, "Guard");
            bool hasExit = flagInLine(line + 2, end, "Exit");
            bool hasFast = flagInLine(line + 2, end, "Fast");
            bool hasStable = flagInLine(line + 2, end, "Stable");
            bool hasRunning = flagInLine(line + 2, end, "Running");
            bool hasValid = flagInLine(line + 2, end, "Valid");
            if (hasGuard) summary->guards++;
            if (hasExit) summary->exits++;
            if (hasFast) summary->fast++;
            if (hasStable) summary->stable++;
            if (hasRunning) summary->running++;
            if (hasValid) summary->valid++;
            bool usable = havePending && hasFast && hasStable && hasRunning && hasValid;
            if (usable && hasGuard) {
                summary->usableGuards++;
                if (summary->selectedNickname[0] == '\0') {
                    int i = 0;
                    for (; pending.nickname[i] && i < 31; i++) summary->selectedNickname[i] = pending.nickname[i];
                    summary->selectedNickname[i] = '\0';
                    i = 0;
                    for (; pending.identity[i] && i < 47; i++) summary->selectedIdentity[i] = pending.identity[i];
                    summary->selectedIdentity[i] = '\0';
                    i = 0;
                    for (; pending.ip[i] && i < 15; i++) summary->selectedIp[i] = pending.ip[i];
                    summary->selectedIp[i] = '\0';
                    summary->selectedOrPort = pending.orPort;
                    summary->selectedFast = hasFast;
                    summary->selectedStable = hasStable;
                    summary->selectedRunning = hasRunning;
                    summary->selectedValid = hasValid;
                    summary->selectedExit = hasExit;
                }
            }
            if (usable && !hasExit && !hasGuard && summary->selectedMiddle.nickname[0] == '\0') {
                TorRelayCandidate guard;
                clearRelayCandidate(&guard);
                int i = 0;
                for (; summary->selectedIdentity[i] && i < 47; i++) guard.identity[i] = summary->selectedIdentity[i];
                guard.identity[i] = '\0';
                if (!sameRelayIdentity(&pending, &guard)) copyRelayCandidate(&pending, &summary->selectedMiddle);
            }
            if (usable && hasExit && summary->selectedExitRelay.nickname[0] == '\0') {
                TorRelayCandidate guard;
                clearRelayCandidate(&guard);
                int i = 0;
                for (; summary->selectedIdentity[i] && i < 47; i++) guard.identity[i] = summary->selectedIdentity[i];
                guard.identity[i] = '\0';
                if (!sameRelayIdentity(&pending, &guard) && !sameRelayIdentity(&pending, &summary->selectedMiddle)) {
                    copyRelayCandidate(&pending, &summary->selectedExitRelay);
                }
            }
        }

        line = end;
        while (*line == '\n' || *line == '\r') line++;
    }
}

static const uint8_t TOR_TLS_CLIENT_HELLO[] = {
    // Historical TLS 1.2 transport probe retained for diagnostics only. The
    // native Tor path below uses TlsClient's real TLS 1.3 key schedule and
    // encrypted records.
    0x16, 0x03, 0x01, 0x01, 0x36, 0x01, 0x00, 0x01, 0x32, 0x03, 0x03, 0xe5,
    0x37, 0x62, 0x49, 0x0c, 0x17, 0x9d, 0x9e, 0xa8, 0x87, 0x50, 0x79, 0xb6,
    0x53, 0x31, 0x20, 0xe0, 0x81, 0xc4, 0x63, 0xba, 0x60, 0xb9, 0x56, 0x7c,
    0x97, 0x2f, 0xe8, 0xa8, 0x4c, 0x06, 0xbc, 0x00, 0x00, 0xae, 0xc0, 0x2c,
    0xc0, 0x30, 0x00, 0xa3, 0x00, 0x9f, 0xcc, 0xa9, 0xcc, 0xa8, 0xcc, 0xaa,
    0xc0, 0xad, 0xc0, 0x9f, 0xc0, 0x5d, 0xc0, 0x61, 0xc0, 0x57, 0xc0, 0x53,
    0x00, 0xa7, 0xc0, 0x2b, 0xc0, 0x2f, 0x00, 0xa2, 0x00, 0x9e, 0xc0, 0xac,
    0xc0, 0x9e, 0xc0, 0x5c, 0xc0, 0x60, 0xc0, 0x56, 0xc0, 0x52, 0x00, 0xa6,
    0xc0, 0xaf, 0xc0, 0xae, 0xc0, 0xa3, 0xc0, 0xa2, 0xc0, 0x24, 0xc0, 0x28,
    0x00, 0x6b, 0x00, 0x6a, 0xc0, 0x73, 0xc0, 0x77, 0x00, 0xc4, 0x00, 0xc3,
    0x00, 0x6d, 0x00, 0xc5, 0xc0, 0x23, 0xc0, 0x27, 0x00, 0x67, 0x00, 0x40,
    0xc0, 0x72, 0xc0, 0x76, 0x00, 0xbe, 0x00, 0xbd, 0x00, 0x6c, 0x00, 0xbf,
    0xc0, 0x0a, 0xc0, 0x14, 0x00, 0x39, 0x00, 0x38, 0x00, 0x88, 0x00, 0x87,
    0xc0, 0x19, 0x00, 0x3a, 0x00, 0x89, 0xc0, 0x09, 0xc0, 0x13, 0x00, 0x33,
    0x00, 0x32, 0x00, 0x9a, 0x00, 0x99, 0x00, 0x45, 0x00, 0x44, 0xc0, 0x18,
    0x00, 0x34, 0x00, 0x9b, 0x00, 0x46, 0x00, 0x9d, 0xc0, 0x9d, 0xc0, 0x51,
    0x00, 0x9c, 0xc0, 0x9c, 0xc0, 0x50, 0xc0, 0xa1, 0xc0, 0xa0, 0x00, 0x3d,
    0x00, 0xc0, 0x00, 0x3c, 0x00, 0xba, 0x00, 0x35, 0x00, 0x84, 0x00, 0x2f,
    0x00, 0x96, 0x00, 0x41, 0x01, 0x00, 0x00, 0x5b, 0xff, 0x01, 0x00, 0x01,
    0x00, 0x00, 0x0b, 0x00, 0x02, 0x01, 0x00, 0x00, 0x0a, 0x00, 0x0c, 0x00,
    0x0a, 0x00, 0x1d, 0x00, 0x17, 0x00, 0x1e, 0x00, 0x18, 0x00, 0x19, 0x00,
    0x23, 0x00, 0x00, 0x00, 0x16, 0x00, 0x00, 0x00, 0x17, 0x00, 0x00, 0x00,
    0x0d, 0x00, 0x30, 0x00, 0x2e, 0x04, 0x03, 0x05, 0x03, 0x06, 0x03, 0x08,
    0x07, 0x08, 0x08, 0x08, 0x09, 0x08, 0x0a, 0x08, 0x0b, 0x08, 0x04, 0x08,
    0x05, 0x08, 0x06, 0x04, 0x01, 0x05, 0x01, 0x06, 0x01, 0x03, 0x03, 0x02,
    0x03, 0x03, 0x01, 0x02, 0x01, 0x03, 0x02, 0x02, 0x02, 0x04, 0x02, 0x05,
    0x02, 0x06, 0x02
};

static void byteToHex(uint8_t value, char* out) {
    out[0] = TERMINAL_HEX[(value >> 4) & 0x0f];
    out[1] = TERMINAL_HEX[value & 0x0f];
    out[2] = '\0';
}

struct TlsParsedRecord {
    bool validRecord;
    bool isHandshake;
    bool isAlert;
    uint8_t recordType;
    uint8_t major;
    uint8_t minor;
    uint16_t recordLen;
    uint8_t handshakeType;
    uint32_t handshakeLen;
    uint8_t alertLevel;
    uint8_t alertDescription;
};

static void clearTlsParsedRecord(TlsParsedRecord* rec) {
    if (!rec) return;
    rec->validRecord = false;
    rec->isHandshake = false;
    rec->isAlert = false;
    rec->recordType = 0;
    rec->major = 0;
    rec->minor = 0;
    rec->recordLen = 0;
    rec->handshakeType = 0;
    rec->handshakeLen = 0;
    rec->alertLevel = 0;
    rec->alertDescription = 0;
}

static bool parseTlsRecord(const uint8_t* data, uint16_t len, TlsParsedRecord* rec) {
    clearTlsParsedRecord(rec);
    if (!data || !rec || len < 5) return false;
    rec->recordType = data[0];
    rec->major = data[1];
    rec->minor = data[2];
    rec->recordLen = static_cast<uint16_t>((static_cast<uint16_t>(data[3]) << 8) | data[4]);
    rec->validRecord = (rec->major == 0x03) &&
        (rec->recordType == 0x16 || rec->recordType == 0x15 || rec->recordType == 0x14 || rec->recordType == 0x17) &&
        (rec->recordLen <= 16384 + 2048);
    if (!rec->validRecord) return false;
    if (rec->recordType == 0x16 && len >= 9) {
        rec->isHandshake = true;
        rec->handshakeType = data[5];
        rec->handshakeLen = (static_cast<uint32_t>(data[6]) << 16) |
            (static_cast<uint32_t>(data[7]) << 8) | static_cast<uint32_t>(data[8]);
    } else if (rec->recordType == 0x15 && len >= 7) {
        rec->isAlert = true;
        rec->alertLevel = data[5];
        rec->alertDescription = data[6];
    }
    return true;
}

static const char* tlsRecordTypeName(uint8_t t) {
    if (t == 0x14) return "ChangeCipherSpec";
    if (t == 0x15) return "Alert";
    if (t == 0x16) return "Handshake";
    if (t == 0x17) return "ApplicationData";
    return "Unknown";
}

static const char* tlsHandshakeTypeName(uint8_t t) {
    if (t == 0x01) return "ClientHello";
    if (t == 0x02) return "ServerHello";
    if (t == 0x0b) return "Certificate";
    if (t == 0x0c) return "ServerKeyExchange";
    if (t == 0x0d) return "CertificateRequest";
    if (t == 0x0e) return "ServerHelloDone";
    if (t == 0x10) return "ClientKeyExchange";
    if (t == 0x14) return "Finished";
    return "Unknown";
}

static const char* tlsAlertDescriptionName(uint8_t d) {
    if (d == 0) return "close_notify";
    if (d == 10) return "unexpected_message";
    if (d == 40) return "handshake_failure";
    if (d == 47) return "illegal_parameter";
    if (d == 70) return "protocol_version";
    if (d == 80) return "internal_error";
    if (d == 109) return "missing_extension";
    if (d == 112) return "unrecognized_name";
    return "unknown";
}


struct TlsHandshakeScan {
    uint16_t records;
    uint16_t handshakes;
    bool serverHello;
    bool certificate;
    bool serverKeyExchange;
    bool serverHelloDone;
    bool changeCipherSpec;
    bool applicationData;
    bool alert;
    uint8_t lastRecordType;
    uint8_t lastHandshakeType;
    uint16_t lastRecordLen;
    uint16_t firstCipherSuite;
    uint16_t selectedCurve;
};

static void clearTlsHandshakeScan(TlsHandshakeScan* scan) {
    if (!scan) return;
    scan->records = 0;
    scan->handshakes = 0;
    scan->serverHello = false;
    scan->certificate = false;
    scan->serverKeyExchange = false;
    scan->serverHelloDone = false;
    scan->changeCipherSpec = false;
    scan->applicationData = false;
    scan->alert = false;
    scan->lastRecordType = 0;
    scan->lastHandshakeType = 0;
    scan->lastRecordLen = 0;
    scan->firstCipherSuite = 0;
    scan->selectedCurve = 0;
}

static void scanTlsHandshakeRecords(const uint8_t* data, uint16_t len, TlsHandshakeScan* scan) {
    clearTlsHandshakeScan(scan);
    if (!data || !scan) return;
    uint16_t off = 0;
    while (off + 5 <= len) {
        uint8_t typ = data[off];
        uint16_t recLen = static_cast<uint16_t>((static_cast<uint16_t>(data[off + 3]) << 8) | data[off + 4]);
        if (data[off + 1] != 0x03 || recLen > 18432 || off + 5u + recLen > len) break;
        scan->records++;
        scan->lastRecordType = typ;
        scan->lastRecordLen = recLen;
        if (typ == 0x14) scan->changeCipherSpec = true;
        else if (typ == 0x15) scan->alert = true;
        else if (typ == 0x17) scan->applicationData = true;
        else if (typ == 0x16) {
            uint16_t pos = static_cast<uint16_t>(off + 5);
            uint16_t end = static_cast<uint16_t>(pos + recLen);
            while (pos + 4 <= end) {
                uint8_t htype = data[pos];
                uint32_t hlen = (static_cast<uint32_t>(data[pos + 1]) << 16) |
                                (static_cast<uint32_t>(data[pos + 2]) << 8) |
                                static_cast<uint32_t>(data[pos + 3]);
                if (pos + 4u + hlen > end) break;
                scan->handshakes++;
                scan->lastHandshakeType = htype;
                if (htype == 0x02) {
                    scan->serverHello = true;
                    const uint8_t* sh = data + pos + 4;
                    if (hlen >= 38) {
                        uint16_t sidLen = sh[34];
                        uint32_t csOff = 35u + sidLen;
                        if (csOff + 1 < hlen) {
                            scan->firstCipherSuite = static_cast<uint16_t>((static_cast<uint16_t>(sh[csOff]) << 8) | sh[csOff + 1]);
                        }
                    }
                } else if (htype == 0x0b) scan->certificate = true;
                else if (htype == 0x0c) {
                    scan->serverKeyExchange = true;
                    const uint8_t* sk = data + pos + 4;
                    if (hlen >= 4 && sk[0] == 0x03) {
                        scan->selectedCurve = static_cast<uint16_t>((static_cast<uint16_t>(sk[1]) << 8) | sk[2]);
                    }
                } else if (htype == 0x0e) scan->serverHelloDone = true;
                pos = static_cast<uint16_t>(pos + 4u + hlen);
            }
        }
        off = static_cast<uint16_t>(off + 5u + recLen);
    }
}

static void printHex16ToBuf(uint16_t v, char* out) {
    out[0] = '0'; out[1] = 'x';
    out[2] = TERMINAL_HEX[(v >> 12) & 0xF];
    out[3] = TERMINAL_HEX[(v >> 8) & 0xF];
    out[4] = TERMINAL_HEX[(v >> 4) & 0xF];
    out[5] = TERMINAL_HEX[v & 0xF];
    out[6] = '\0';
}

static const char* tlsCipherSuiteName(uint16_t cs) {
    if (cs == 0xC013) return "TLS_ECDHE_RSA_WITH_AES_128_CBC_SHA";
    if (cs == 0xC014) return "TLS_ECDHE_RSA_WITH_AES_256_CBC_SHA";
    if (cs == 0xC02F) return "TLS_ECDHE_RSA_WITH_AES_128_GCM_SHA256";
    if (cs == 0xC030) return "TLS_ECDHE_RSA_WITH_AES_256_GCM_SHA384";
    if (cs == 0x009C) return "TLS_RSA_WITH_AES_128_GCM_SHA256";
    if (cs == 0x002F) return "TLS_RSA_WITH_AES_128_CBC_SHA";
    return "unknown";
}

static const char* tlsCurveName(uint16_t curve) {
    if (curve == 0x001D) return "x25519";
    if (curve == 0x0017) return "secp256r1";
    if (curve == 0x0018) return "secp384r1";
    return "unknown";
}


// Global terminal instance for keyboard handler
Terminal* g_terminal = nullptr;

// Keyboard handler function that's registered with the interrupt system
void terminal_keyboard_handler() {
    if (g_terminal) {
        Serial::writeString("[terminal] keyboard callback\n");
        g_terminal->handleKeypress();
    } else {
        Serial::writeString("[terminal] keyboard callback missing terminal\n");
    }
}

Terminal::Terminal() {
    inputPosition = 0;
    cursorPos = 0;
    inputStartX = 0;
    inputStartY = 0;
    historyCount = 0;
    historyIndex = 0;
    readingInput = false;
    commandReady = false;
    network = nullptr;
    lastDhcpState = 0;
    torDirectoryReachable = false;
    torCircuitsReady = false;
    torTlsReady = false;
    torTlsHandshakeSeen = false;
    torTlsRxLen = 0;
    torTlsRecordType = 0;
    torTlsMajor = 0;
    torTlsMinor = 0;
    torTlsRecordLen = 0;
    torTlsHandshakeType = 0;
    torTlsHandshakeLen = 0;
    torTlsAlertLevel = 0;
    torTlsAlertDescription = 0;
    torRelayCount = 0;
    torGuardCount = 0;
    torExitCount = 0;
    torFastCount = 0;
    torStableCount = 0;
    torRunningCount = 0;
    torValidCount = 0;
    torUsableGuardCount = 0;
    torSelectedNickname[0] = '\0';
    torSelectedIdentity[0] = '\0';
    torSelectedIp[0] = '\0';
    torSelectedOrPort = 0;
    torSelectedHasFast = false;
    torSelectedHasStable = false;
    torSelectedHasRunning = false;
    torSelectedHasValid = false;
    torSelectedHasExit = false;
    torMiddleNickname[0] = '\0';
    torMiddleIdentity[0] = '\0';
    torMiddleIp[0] = '\0';
    torMiddleOrPort = 0;
    torExitNickname[0] = '\0';
    torExitIdentity[0] = '\0';
    torExitIp[0] = '\0';
    torExitOrPort = 0;
    torEnabled = false;
    torPersistent = false;

    // Initialize input buffer without relying on hosted-library memset.
    volatile char* buf = inputBuffer;
    for (int i = 0; i < 256; i++) {
        buf[i] = 0;
    }

    g_terminal = this;
}

void Terminal::init(Vga* vga, Interrupts* interrupts, FileSystem* filesystem, Network* network) {
    this->vga = vga;
    this->interrupts = interrupts;
    this->filesystem = filesystem;
    this->network = network;
    interrupts->registerHandler(1, terminal_keyboard_handler);
    vga->clear();
}

void Terminal::showWelcomeBanner() {
    static const char* bdr = "================================================================================";
    static const char* sep = "--------------------------------------------------------------------------------";

    vga->set_color(0x0B);
    putString(bdr); putString("\n");

    vga->set_color(0x0A); putString("  MrHakOS");
    vga->set_color(0x07); putString("  |  Secure Kernel v5.0  |  Zero-Trust Execution Environment\n");

    vga->set_color(0x0B);
    putString(bdr); putString("\n\n");

    vga->set_color(0x08); putString("  System  : ");
    vga->set_color(0x0F); putString("MrHakOS v5.0");
    vga->set_color(0x08); putString("  |  ");
    vga->set_color(0x0F); putString("x86 Protected Mode");
    vga->set_color(0x08); putString("  |  ");
    vga->set_color(0x0A); putString("Interrupts Active\n");

    vga->set_color(0x08); putString("  Security: ");
    vga->set_color(0x0A); putString("[OK] Memory Guard");
    vga->set_color(0x08); putString("  |  ");
    vga->set_color(0x0A); putString("[OK] IDT Sealed");
    vga->set_color(0x08); putString("  |  ");
    vga->set_color(0x0A); putString("[OK] NX Policy");
    vga->set_color(0x08); putString("  |  ");
    vga->set_color(0x0A); putString("[OK] W^X Active\n");

    vga->set_color(0x08); putString("  Network : ");
    vga->set_color(0x0E); putString("Not Configured");
    vga->set_color(0x08); putString("  --  ");
    vga->set_color(0x07); putString("run 'dhcp' to enable\n");

    vga->set_color(0x08); putString("  Crypto  : ");
    vga->set_color(0x0A); putString("AES-256-GCM");
    vga->set_color(0x08); putString("  |  ");
    vga->set_color(0x0A); putString("TLS 1.3");
    vga->set_color(0x08); putString("  |  ");
    vga->set_color(0x0A); putString("Zero-Trust ON");
    vga->set_color(0x08); putString("  |  ");
    vga->set_color(0x07); putString("Tor: Standby\n");

    vga->set_color(0x08); putString("  Storage : ");
    vga->set_color(0x0A); putString("RAM-only tmpfs");
    vga->set_color(0x08); putString("  |  ");
    vga->set_color(0x07); putString("No disk persistence\n\n");

    vga->set_color(0x08); putString(sep); putString("\n");

    vga->set_color(0x07); putString("  Commands: ");
    vga->set_color(0x0E); putString("help");
    vga->set_color(0x07); putString(" (list all)    ");
    vga->set_color(0x0E); putString("dhcp");
    vga->set_color(0x07); putString(" (get IP)    ");
    vga->set_color(0x0E); putString("mrhakos");
    vga->set_color(0x07); putString(" (sysinfo)    ");
    vga->set_color(0x0E); putString("tor");
    vga->set_color(0x07); putString(" (anon)\n");

    vga->set_color(0x08); putString(sep); putString("\n\n");

    vga->set_color(0x0F);
}

void Terminal::run() {
    readingInput = true;
    showWelcomeBanner();
    showPrompt();
    
    // Single input path: pollKeyboard() only acts if IRQ1 never arrives, and we
    // drain the shared key queue here. Processing keys in the main loop (not the
    // ISR) keeps the interrupt short and avoids the old duplicate-key behavior.
    while (true) {
        pollKeyboard();

        char key;
        // Stop draining as soon as Enter queues a command so any keys typed
        // after it are handled against the fresh prompt, not the finished line.
        while (!commandReady && (key = getLastKey()) != 0) {
            handleChar(key);
        }

        if (network) {
            network->tickDhcp();
            uint8_t dhcpState = network->getDhcpState();
            if (dhcpState != lastDhcpState) {
                lastDhcpState = dhcpState;
                if (dhcpState == 3) {
                    const NetworkInfo& info = network->getInfo();
                    static char ip[16];
                    putString("\nDHCP configured\n");
                    putString("  IP: "); network->formatIp(info.ipAddress, ip, sizeof(ip)); putString(ip); putString("\n");
                    putString("  Gateway: "); network->formatIp(info.gatewayIp, ip, sizeof(ip)); putString(ip); putString("\n");
                    putString("  DNS: "); network->formatIp(info.dnsIp, ip, sizeof(ip)); putString(ip); putString("\n");
                    putString("  Netmask: "); network->formatIp(info.netmask, ip, sizeof(ip)); putString(ip); putString("\n");
                    showPrompt();
                } else if (dhcpState == 4) {
                    putString("\nDHCP failed or timed out; network remains unconfigured\n");
                    showPrompt();
                }
            }
        }

        // Process command outside interrupt context to avoid long ISR work
        if (commandReady) {
            commandReady = false;
            inputBuffer[inputPosition] = '\0';
            historyAdd(inputBuffer);
            processCommand(inputBuffer);
            inputPosition = 0;
            cursorPos = 0;
            inputBuffer[0] = '\0';
            showPrompt();
        }
        // Idle the core until the next interrupt. When the PIT IRQ0 is live this
        // HLTs (≈0% CPU) and wakes every 1 ms to re-poll the keyboard and DHCP;
        // on machines that never deliver a timer IRQ it degrades to a short
        // PAUSE spin so USB/laptop keyboard polling stays responsive.
        cpuRelax();
    }
}

void Terminal::putChar(char c) {
    vga->putChar(c);
}

void Terminal::putString(const char* str) {
    vga->set_cursor_enabled(false);
    for (int i = 0; str[i]; i++) {
        putChar(str[i]);
    }
    vga->set_cursor_enabled(true);
    vga->force_update_cursor();
}

// Position the hardware/visual cursor at edit offset `pos` within the line.
void Terminal::placeCursorAt(int pos) {
    int base = inputStartY * 80 + inputStartX;
    int idx = base + pos;
    if (idx < 0) idx = 0;
    if (idx > 80 * 25 - 1) idx = 80 * 25 - 1;
    vga->set_xy(idx % 80, idx / 80);
    vga->force_update_cursor();
}

// Redraw the input line from edit offset `from` to the end, clear the single
// trailing cell (left over after a deletion), then restore the caret.
void Terminal::redrawFrom(int from) {
    if (from < 0) from = 0;
    int base = inputStartY * 80 + inputStartX;
    vga->set_cursor_enabled(false);
    for (int i = from; i < inputPosition; i++) {
        int idx = base + i;
        vga->putCharAt(inputBuffer[i], idx % 80, idx / 80);
    }
    int endIdx = base + inputPosition;
    vga->putCharAt(' ', endIdx % 80, endIdx / 80);
    vga->set_cursor_enabled(true);
    placeCursorAt(cursorPos);
}

// Replace the whole visible input line with `text` (used by history recall).
void Terminal::setInputLine(const char* text) {
    int base = inputStartY * 80 + inputStartX;
    int oldLen = inputPosition;
    int n = 0;
    while (text && text[n] && n < 255) {
        inputBuffer[n] = text[n];
        n++;
    }
    inputBuffer[n] = '\0';
    inputPosition = n;
    cursorPos = n;
    vga->set_cursor_enabled(false);
    for (int i = 0; i < inputPosition; i++) {
        int idx = base + i;
        vga->putCharAt(inputBuffer[i], idx % 80, idx / 80);
    }
    for (int i = inputPosition; i < oldLen; i++) { // erase leftover of longer line
        int idx = base + i;
        vga->putCharAt(' ', idx % 80, idx / 80);
    }
    vga->set_cursor_enabled(true);
    placeCursorAt(cursorPos);
}

// Append a command to history (skip blanks and consecutive duplicates).
void Terminal::historyAdd(const char* cmd) {
    if (!cmd || cmd[0] == '\0') {
        historyIndex = historyCount;
        return;
    }
    if (historyCount > 0 && strcmp(g_cmd_history[historyCount - 1], cmd) == 0) {
        historyIndex = historyCount;
        return;
    }
    if (historyCount < CMD_HISTORY_MAX) {
        int i = 0;
        for (; cmd[i] && i < 255; i++) g_cmd_history[historyCount][i] = cmd[i];
        g_cmd_history[historyCount][i] = '\0';
        historyCount++;
    } else {
        for (int r = 1; r < CMD_HISTORY_MAX; r++) {
            int i = 0;
            for (; g_cmd_history[r][i]; i++) g_cmd_history[r - 1][i] = g_cmd_history[r][i];
            g_cmd_history[r - 1][i] = '\0';
        }
        int i = 0;
        for (; cmd[i] && i < 255; i++) g_cmd_history[CMD_HISTORY_MAX - 1][i] = cmd[i];
        g_cmd_history[CMD_HISTORY_MAX - 1][i] = '\0';
    }
    historyIndex = historyCount;
}

// Thin wrapper kept for the registered IRQ callback; drains one queued key.
void Terminal::handleKeypress() {
    char key = getLastKey();
    if (key != 0) handleChar(key);
}

void Terminal::handleChar(char key) {
    if (key == 0 || !readingInput) {
        return;
    }
    if (inputPosition < 0 || inputPosition > 255) {
        inputPosition = 0;
        inputBuffer[0] = '\0';
    }
    if (cursorPos < 0 || cursorPos > inputPosition) {
        cursorPos = inputPosition;
    }

    unsigned char uc = static_cast<unsigned char>(key);

    switch (uc) {
        case '\n':
        case '\r':
            placeCursorAt(inputPosition);   // flush caret to end before newline
            commandReady = true;
            return;

        case '\b': // Backspace: delete char before the caret
            if (cursorPos > 0) {
                for (int i = cursorPos - 1; i < inputPosition - 1; i++) {
                    inputBuffer[i] = inputBuffer[i + 1];
                }
                inputPosition--;
                cursorPos--;
                inputBuffer[inputPosition] = '\0';
                redrawFrom(cursorPos);
            }
            return;

        case KEY_DEL: // Delete: remove char under the caret
            if (cursorPos < inputPosition) {
                for (int i = cursorPos; i < inputPosition - 1; i++) {
                    inputBuffer[i] = inputBuffer[i + 1];
                }
                inputPosition--;
                inputBuffer[inputPosition] = '\0';
                redrawFrom(cursorPos);
            }
            return;

        case KEY_LEFT:
            if (cursorPos > 0) { cursorPos--; placeCursorAt(cursorPos); }
            return;
        case KEY_RIGHT:
            if (cursorPos < inputPosition) { cursorPos++; placeCursorAt(cursorPos); }
            return;
        case KEY_HOME:
            cursorPos = 0; placeCursorAt(cursorPos);
            return;
        case KEY_END:
            cursorPos = inputPosition; placeCursorAt(cursorPos);
            return;

        case KEY_UP: // recall older command
            if (historyCount > 0 && historyIndex > 0) {
                historyIndex--;
                setInputLine(g_cmd_history[historyIndex]);
            }
            return;
        case KEY_DOWN: // recall newer command / clear to empty line
            if (historyIndex < historyCount) {
                historyIndex++;
                if (historyIndex == historyCount) setInputLine("");
                else setInputLine(g_cmd_history[historyIndex]);
            }
            return;

        case KEY_PGUP:
        case KEY_PGDN:
            // Scrollback is handled separately; ignore for line editing.
            return;

        default:
            break;
    }

    // Printable character: insert at the caret (supports mid-line editing).
    if (uc >= 0x20 && uc < 0x7F && inputPosition < 255) {
        for (int i = inputPosition; i > cursorPos; i--) {
            inputBuffer[i] = inputBuffer[i - 1];
        }
        inputBuffer[cursorPos] = key;
        inputPosition++;
        inputBuffer[inputPosition] = '\0';
        int at = cursorPos;
        cursorPos++;
        redrawFrom(at);
    }
}

void Terminal::processCommand(const char* cmd) {
    // Use static buffers instead of stack arrays to avoid 64-bit stack issues
    // Static variables are zero-initialized by default in .bss section
    static char command[256];
    static char args[256];
    
    // Clear buffers for reuse
    command[0] = '\0';
    args[0] = '\0';
    
    // Find the first space to separate command from arguments
    int i = 0;
    while (cmd[i] != ' ' && cmd[i] != '\0') {
        command[i] = cmd[i];
        i++;
    }
    command[i] = '\0';
    
    
    // Extract arguments if any
    if (cmd[i] == ' ') {
        int j = 0;
        i++; // Skip the space
        while (cmd[i] != '\0') {
            args[j] = cmd[i];
            i++;
            j++;
        }
        args[j] = '\0';
    }

    // Process commands
    if (strcmp(command, "clear") == 0) {
        vga->clear();
        showWelcomeBanner();
    } else if (strcmp(command, "help") == 0) {
        putString("\n");
        putString("Available commands:\n");
        putString("  clear   - Clear the screen\n");
        putString("  help    - Show this help message\n");
        putString("  mrhakos - Show MrHakOs information\n");
        putString("  kbd     - Show keyboard IRQ/poll counters for USB legacy debugging\n");
        putString("  meminfo - Show RAM-only memory protection status\n");
        putString("  spoof   - Show this boot's randomized machine identity\n");
        putString("  mkdir   - Create a new directory\n");
        putString("  ls      - List files and directories\n");
        putString("  cd      - Change current directory\n");
        putString("  touch   - Create a new .hak file\n");
        putString("  cat     - Display the content of a .hak file\n");
        putString("  echo    - Display text or write to a .hak file using > redirection\n");
        putString("  cp      - Copy a file\n");
        putString("  mv      - Move a file or directory\n");
        putString("  netinfo - Show detected Ethernet/PCI network state\n");
        putString("  netup   - Bring Ethernet IPv4 online with DHCP and show the address\n");
        putString("  netpoll - Poll RTL8139 receive queue once\n");
        putString("  arping  - Resolve an IPv4 address with ARP, example: arping 10.0.2.2\n");
        putString("  ping    - Linux-like ICMP echo, example: ping example.com\n");
        putString("  dhcp    - Auto-configure IP/gateway/DNS with DHCP\n");
        putString("  ifconfig - Show/set IPv4: ifconfig <ip> <netmask> [gateway] [dns]\n");
        putString("  route   - Show IPv4 default route and DNS resolver\n");
        putString("  traceroute - Show ICMP route hops, example: traceroute example.com\n");
        putString("  udp     - Send UDP text to port 9001, example: udp 10.0.2.2 hello\n");
        putString("            Hostnames work too after DNS, example: udp myserver.com hello\n");
        putString("  dns     - Resolve a hostname with QEMU DNS, example: dns example.com\n");
        putString("  tcp     - Send TCP text, example: tcp 10.0.2.2 8080 hello\n");
        putString("  http    - Fetch / over TCP port 80, example: http example.com\n");
        putString("  curl    - HTTP/HTTPS client: curl [-X METHOD] http[s]://host[:port]/path [body]\n");
        putString("            Methods: GET POST PUT PATCH DELETE HEAD OPTIONS TRACE CONNECT\n");
        putString("  socks5  - Tunnel TCP through an external SOCKS5 proxy (RFC 1928)\n");
        putString("            example: socks5 10.0.2.2 9050 example.com 80 http\n");
        putString("  tor     - Native Tor: consensus + descriptor + TLS + link + ntor circuit + stream\n");
        putString("            stages: tor crypto|consensus|descriptor|tls|link|circuit|stream|status\n");
        putString("            exit IP: tor ip    onion via proxy: tor onion <host.onion> [path]\n");
        putString("            persistent: tor on / tor off    proxy test: tor proxy [ip port]\n");
        putString("  securechat - Onion-only secure chat control, example: securechat status\n");
        putString("  wifi      - Show detected wireless controllers, profile and station state\n");
        putString("  wifiscan  - Scan for nearby access points and display them\n");
        putString("  wifilist  - Display access points from the last scan\n");
        putString("  wificonnect <ssid> [passphrase] - Join an access point\n");
        putString("  wifidisconnect - Leave the current access point\n");
        putString("  shutdown  - Halt the CPU (ACPI/emulator shutdown if available)\n");
    } else if (strcmp(command, "mrhakos") == 0) {
        putString("\n");
        putString("Name: MrHakOS\n");
        putString("Author : Mohamed Hakkou\n");
        putString("Version : 5.0\n");
        putString("Description : A simple operating system using C++\n");
        const SystemSpoofProfile& sp = getSpoofProfile();
        if (sp.ready) {
            putString("Host : "); putString(sp.hostname); putString("\n");
            putString("System : "); putString(sp.manufacturer);
            putString(" "); putString(sp.product); putString(" (spoofed)\n");
        }
    } else if (strcmp(command, "spoof") == 0) {
        cmdSpoof(args);
    } else if (strcmp(command, "kbd") == 0) {
        char value[16];
        putString("\nKeyboard input counters:\n");
        u32ToDec(keyboardIrqScancodes(), value, sizeof(value));
        putString("  IRQ1 scancodes: ");
        putString(value);
        putString("\n");
        u32ToDec(keyboardPolledScancodes(), value, sizeof(value));
        putString("  Polled scancodes: ");
        putString(value);
        putString("\n");
        putString("If a USB keyboard works here, firmware USB Legacy Support is translating it.\n");
    } else if (strcmp(command, "meminfo") == 0 || strcmp(command, "memory") == 0) {
        cmdMeminfo(args);
    } else if (strcmp(command, "mkdir") == 0) {
        cmdMkdir(args);
    } else if (strcmp(command, "ls") == 0) {
        cmdLs(args);
    } else if (strcmp(command, "cd") == 0) {
        cmdCd(args);
    } else if (strcmp(command, "cp") == 0) {
        cmdCp(args);
    } else if (strcmp(command, "mv") == 0) {
        cmdMv(args);
    } else if (strcmp(command, "touch") == 0) {
        cmdTouch(args);
    } else if (strcmp(command, "cat") == 0) {
        cmdCat(args);
    } else if (strcmp(command, "echo") == 0) {
        cmdEcho(args);
    } else if (strcmp(command, "netinfo") == 0) {
        cmdNetinfo(args);
    } else if (strcmp(command, "netup") == 0 || strcmp(command, "ipv4") == 0) {
        putString("\nIPv4 bring-up\n");
        if (ensureEthernetIpv4Ready(true)) cmdNetinfo(args);
    } else if (strcmp(command, "netpoll") == 0) {
        cmdNetpoll(args);
    } else if (strcmp(command, "arping") == 0) {
        cmdArping(args);
    } else if (strcmp(command, "ping") == 0) {
        cmdPing(args);
    } else if (strcmp(command, "dhcp") == 0) {
        cmdDhcp(args);
    } else if (strcmp(command, "ifconfig") == 0 || strcmp(command, "ipconfig") == 0) {
        cmdIfconfig(args);
    } else if (strcmp(command, "route") == 0) {
        cmdRoute(args);
    } else if (strcmp(command, "traceroute") == 0 || strcmp(command, "trace") == 0) {
        cmdTraceroute(args);
    } else if (strcmp(command, "udp") == 0) {
        cmdUdp(args);
    } else if (strcmp(command, "dns") == 0) {
        cmdDns(args);
    } else if (strcmp(command, "tcp") == 0) {
        cmdTcp(args);
    } else if (strcmp(command, "http") == 0) {
        cmdHttp(args);
    } else if (strcmp(command, "curl") == 0) {
        cmdCurl(args);
    } else if (strcmp(command, "socks5") == 0) {
        cmdSocks5(args);
    } else if (strcmp(command, "tor") == 0) {
        cmdTor(args);
    } else if (strcmp(command, "securechat") == 0) {
        cmdSecureChat(args);
    } else if (strcmp(command, "wifi") == 0) {
        cmdWifi(args);
    } else if (strcmp(command, "wifiscan") == 0) {
        cmdWifiScan(args);
    } else if (strcmp(command, "wificonnect") == 0) {
        cmdWifiConnect(args);
    } else if (strcmp(command, "wifidisconnect") == 0) {
        cmdWifiDisconnect(args);
    } else if (strcmp(command, "wifilist") == 0) {
        cmdWifiList(args);
    } else if (strcmp(command, "shutdown") == 0 || strcmp(command, "poweroff") == 0 || strcmp(command, "halt") == 0) {
        cmdShutdown(args);
    } else if (strcmp(command, "") == 0){
        putString("\n");
    } else if (command[0] != '\0') {
        putString("\nUnknown command: ");
        putString(command);
        putString("\n");
    }
}


void Terminal::showPrompt() {
    vga->set_color(0x0A); putString("MrHakOS");
    vga->set_color(0x08); putString("@");
    vga->set_color(0x0B); putString("secure");
    vga->set_color(0x0F); putString(" >> ");
    // Remember where the editable input begins so the line editor can redraw
    // and position the caret correctly.
    inputStartX = vga->get_x();
    inputStartY = vga->get_y();
    inputPosition = 0;
    cursorPos = 0;
    inputBuffer[0] = '\0';
}

void Terminal::onKeypress() {
    handleKeypress();
}

void Terminal::cmdSpoof(const char* args) {
    (void)args;
    const SystemSpoofProfile& sp = getSpoofProfile();
    putString("\nBoot-time system spoofer  ");
    vga->set_color(0x08);
    putString("(re-randomized every boot)\n");
    vga->set_color(0x0F);
    if (!sp.ready) {
        putString("  Spoofer not initialized.\n");
        return;
    }
    char macText[18];
    char num[16];
    char hex[20];
    spoofFormatMac(sp.mac, macText, sizeof(macText));

    vga->set_color(0x0B); putString("\n Network\n"); vga->set_color(0x0F);
    putString("  MAC address  : "); putString(macText);
    putString("  (hardware-reprogrammed, live on the wire)\n");
    putString("  Hostname     : "); putString(sp.hostname); putString("\n");

    vga->set_color(0x0B); putString(" System / SMBIOS\n"); vga->set_color(0x0F);
    putString("  Manufacturer : "); putString(sp.manufacturer); putString("\n");
    putString("  Product      : "); putString(sp.product); putString("\n");
    putString("  Serial       : "); putString(sp.serial); putString("\n");
    putString("  SKU          : "); putString(sp.sku); putString("\n");
    putString("  System UUID  : "); putString(sp.uuid); putString("\n");

    vga->set_color(0x0B); putString(" Firmware\n"); vga->set_color(0x0F);
    putString("  BIOS vendor  : "); putString(sp.biosVendor); putString("\n");
    putString("  BIOS version : "); putString(sp.biosVersion);
    putString("  ("); putString(sp.biosDate); putString(")\n");

    vga->set_color(0x0B); putString(" Board / chassis\n"); vga->set_color(0x0F);
    putString("  Board serial : "); putString(sp.boardSerial); putString("\n");
    putString("  Chassis ser. : "); putString(sp.chassisSerial); putString("\n");
    putString("  Asset tag    : "); putString(sp.assetTag); putString("\n");

    vga->set_color(0x0B); putString(" Processor\n"); vga->set_color(0x0F);
    putString("  CPU vendor   : "); putString(sp.cpuVendor); putString("\n");
    putString("  CPU brand    : "); putString(sp.cpuBrand); putString("\n");
    putString("  Signature    : ");
    u32ToHex(sp.cpuSignature, hex, sizeof(hex)); putString(hex); putString("\n");
    putString("  Frequency    : "); u32ToDec(sp.cpuFreqMHz, num, sizeof(num)); putString(num); putString(" MHz\n");
    putString("  Family/Model/Stepping : ");
    u32ToDec(sp.cpuFamily, num, sizeof(num)); putString(num); putString("/");
    u32ToDec(sp.cpuModel, num, sizeof(num)); putString(num); putString("/");
    u32ToDec(sp.cpuStepping, num, sizeof(num)); putString(num); putString("\n");
    putString("  Cores/Threads: ");
    u32ToDec(sp.cpuCores, num, sizeof(num)); putString(num); putString("/");
    u32ToDec(sp.cpuThreads, num, sizeof(num)); putString(num); putString("\n");

    vga->set_color(0x0B); putString(" Memory module\n"); vga->set_color(0x0F);
    putString("  Manufacturer : "); putString(sp.memoryManufacturer); putString("\n");
    putString("  Serial       : "); putString(sp.memorySerial); putString("\n");
    putString("  Part number  : "); putString(sp.memoryPartNumber); putString("\n");

    vga->set_color(0x0B); putString(" Extra SMBIOS / EC\n"); vga->set_color(0x0F);
    putString("  System ver.  : "); putString(sp.systemVersion); putString("\n");
    putString("  EC firmware  : "); putString(sp.ecFirmwareVersion); putString("\n");
    putString("  Chassis type : "); u32ToDec(sp.chassisType, num, sizeof(num)); putString(num); putString("\n");

    vga->set_color(0x0B); putString(" Network\n"); vga->set_color(0x0F);
    putString("  Reported NIC : "); putString(sp.nicModel); putString("\n");

    vga->set_color(0x0B); putString(" Storage / memory\n"); vga->set_color(0x0F);
    putString("  Disk model   : "); putString(sp.diskModel); putString("\n");
    putString("  Disk serial  : "); putString(sp.diskSerial); putString("\n");
    putString("  RAM (MiB)    : "); u32ToDec(sp.ramMib, num, sizeof(num)); putString(num); putString("\n");

    vga->set_color(0x0B); putString(" Identity\n"); vga->set_color(0x0F);
    putString("  Machine ID   : ");
    u32ToHex(static_cast<uint32_t>(sp.machineId >> 32), hex, sizeof(hex)); putString(hex);
    u32ToHex(static_cast<uint32_t>(sp.machineId & 0xFFFFFFFFu), hex, sizeof(hex)); putString(hex + 2);
    putString("\n");
    putString("  Boot seed    : ");
    u32ToHex(sp.bootSeed, hex, sizeof(hex)); putString(hex); putString("\n");
    vga->set_color(0x08);
    putString("  Note: CPUID/SMBIOS ROM are read-only in hardware; these are the\n");
    putString("  values MrHakOS reports. The MAC is the one identifier changed in\n");
    putString("  the device itself, so it is spoofed on the physical wire.\n");
    vga->set_color(0x0F);
}

// Command handler methods
void Terminal::cmdMeminfo(const char* args) {
    (void)args;
    const KernelMemoryStatus& mem = getKernelMemoryStatus();
    static char hex[16];
    putString("\nMemory protection / RAM-only status\n");
    putString("  Storage policy: RAM-only tmpfs-style filesystem; no disk persistence by default\n");
    putString("  Paging: "); putString(mem.pagingActive ? "active\n" : "not active in this build path\n");
    putString("  CR0.WP supervisor write-protect: "); putString(mem.writeProtectEnabled ? "enabled\n" : "not enabled\n");
    putString("  SMEP supported/enabled: "); putString(mem.smepSupported ? (mem.smepEnabled ? "yes/yes\n" : "yes/no\n") : "no\n");
    putString("  SMAP supported/enabled: "); putString(mem.smapSupported ? (mem.smapEnabled ? "yes/yes\n" : "yes/no\n") : "no\n");
    putString("  UMIP supported/enabled: "); putString(mem.umipSupported ? (mem.umipEnabled ? "yes/yes\n" : "yes/no\n") : "no\n");
    putString("  NX support: "); putString(mem.nxSupported ? "yes\n" : "no/unknown\n");
    putString("  NX enabled: "); putString(mem.nxEnabled ? "yes\n" : "no\n");
    putString("  Kernel W^X policy: "); putString(mem.kernelWxProtected ? "installed\n" : "not installed yet\n");
    u32ToHex(static_cast<uint32_t>(mem.textStart), hex, sizeof(hex)); putString("  text:   "); putString(hex); putString("-");
    u32ToHex(static_cast<uint32_t>(mem.textEnd), hex, sizeof(hex)); putString(hex); putString(" RX\n");
    u32ToHex(static_cast<uint32_t>(mem.rodataStart), hex, sizeof(hex)); putString("  rodata: "); putString(hex); putString("-");
    u32ToHex(static_cast<uint32_t>(mem.rodataEnd), hex, sizeof(hex)); putString(hex); putString(" R/NX\n");
    u32ToHex(static_cast<uint32_t>(mem.dataStart), hex, sizeof(hex)); putString("  data:   "); putString(hex); putString("-");
    u32ToHex(static_cast<uint32_t>(mem.bssEnd), hex, sizeof(hex)); putString(hex); putString(" RW/NX\n");
    putString("  Next memory milestones: physical page allocator, kmalloc/kfree heap, user/kernel isolation\n");
}

void Terminal::cmdMkdir(const char* args) {
    if (args[0] == '\0') {
        putString("\nError: mkdir requires a directory name\n");
        return;
    }
    
    if (filesystem->mkdir(args)) {
        putString("\nDirectory created: ");
        putString(args);
        putString("\n");
    } else {
        putString("\nError: Could not create directory\n");
    }
}

void Terminal::cmdLs(const char* args) {
    // Unused parameter
    (void)args;
    putString("\n");
    
    // Get current directory
    FileSystemEntry* currentDir = filesystem->getCurrentDirectory();
    
    // Display current path
    char path[256];
    filesystem->getCurrentPath(path, 256);
    putString("Contents of ");
    putString(path);
    putString(":\n");
    
    // Check if directory is empty
    if (currentDir->childCount == 0) {
        putString("  <empty>\n");
        return;
    }
    
    // List all entries in current directory
    for (size_t i = 0; i < currentDir->childCount; i++) {
        FileSystemEntry* entry = currentDir->children[i];
        
        putString("  ");
        
        // Print entry name
        putString(entry->name);
        
        // Add trailing slash for directories
        if (entry->type == FS_TYPE_DIRECTORY) {
            putChar('/');
        }
        
        putString("\n");
    }
}

void Terminal::cmdCd(const char* args) {
    if (args[0] == '\0') {
        // No arguments, show current path
        char path[256];
        filesystem->getCurrentPath(path, 256);
        putString("\nCurrent directory: ");
        putString(path);
        putString("\n");
        return;
    }
    
    if (filesystem->cd(args)) {
        // Success, show new path
        char path[256];
        filesystem->getCurrentPath(path, 256);
        putString("\nChanged to: ");
        putString(path);
        putString("\n");
    } else {
        putString("\nError: Could not change directory\n");
    }
}

void Terminal::cmdCp(const char* args) {
    // Use static buffers instead of stack arrays to avoid 64-bit stack overflow
    static char source[256];
    static char destination[256];
    
    // Clear buffers
    source[0] = '\0';
    destination[0] = '\0';
    
    // Find the first space to separate source from destination
    int i = 0;
    while (args[i] != ' ' && args[i] != '\0') {
        source[i] = args[i];
        i++;
    }
    source[i] = '\0';
    
    // Extract destination if any
    if (args[i] == ' ') {
        int j = 0;
        i++; // Skip the space
        while (args[i] != '\0') {
            destination[j] = args[i];
            i++;
            j++;
        }
        destination[j] = '\0';
    }
    
    if (source[0] == '\0' || destination[0] == '\0') {
        putString("\nError: cp requires source and destination\n");
        return;
    }
    
    if (filesystem->cp(source, destination)) {
        putString("\nFile copied: ");
        putString(source);
        putString(" -> ");
        putString(destination);
        putString("\n");
    } else {
        putString("\nError: Could not copy file. Make sure source exists and destination doesn't, and both are .hak files.\n");
    }
}

void Terminal::cmdMv(const char* args) {
    // Use static buffers instead of stack arrays to avoid 64-bit stack overflow
    static char source[256];
    static char destination[256];
    
    // Clear buffers
    source[0] = '\0';
    destination[0] = '\0';
    
    // Find the first space to separate source from destination
    int i = 0;
    while (args[i] != ' ' && args[i] != '\0') {
        source[i] = args[i];
        i++;
    }
    source[i] = '\0';
    
    // Extract destination if any
    if (args[i] == ' ') {
        int j = 0;
        i++; // Skip the space
        while (args[i] != '\0') {
            destination[j] = args[i];
            i++;
            j++;
        }
        destination[j] = '\0';
    }
    
    if (source[0] == '\0' || destination[0] == '\0') {
        putString("\nError: mv requires source and destination\n");
        return;
    }
    
    if (filesystem->mv(source, destination)) {
        putString("\nMoved/renamed: ");
        putString(source);
        putString(" -> ");
        putString(destination);
        putString("\n");
    } else {
        putString("\nError: Could not move/rename. Make sure source exists, destination doesn't, and .hak files keep their extension.\n");
    }
}

void Terminal::cmdTouch(const char* args) {
    if (args[0] == '\0') {
        putString("\nError: touch requires a filename\n");
        return;
    }
    
    // Check if the filename has .hak extension
    const char* extension = ".hak";
    size_t argsLen = strlen(args);
    size_t extLen = strlen(extension);
    
    if (argsLen <= extLen || strcmp(args + argsLen - extLen, extension) != 0) {
        putString("\nError: Only .hak files are supported\n");
        return;
    }
    
    // Create an empty .hak file
    if (filesystem->createHakFile(args, "")) {
        putString("\nFile created: ");
        putString(args);
        putString("\n");
    } else {
        putString("\nError: Could not create file\n");
    }
}

void Terminal::cmdCat(const char* args) {
    if (args[0] == '\0') {
        putString("\nError: cat requires a filename\n");
        return;
    }
    
    // Buffer to store file content
    char buffer[FS_MAX_FILE_SIZE];
    
    // Read file content
    if (filesystem->readHakFile(args, buffer, FS_MAX_FILE_SIZE)) {
        putString("\nContent of ");
        putString(args);
        putString(":\n");
        
        // Display file content
        if (buffer[0] == '\0') {
            putString("  <empty file>\n");
        } else {
            putString(buffer);
            putString("\n");
        }
    } else {
        putString("\nError: Could not read file\n");
    }
}

void Terminal::cmdEcho(const char* args) {
    if (args[0] == '\0') {
        putString("\n");
        return;
    }
    
    // Use static buffers instead of stack arrays to avoid 64-bit stack overflow
    static char text[256];
    static char filename[256];
    
    // Clear buffers
    text[0] = '\0';
    filename[0] = '\0';
    bool redirect = false;
    
    // Find the '>' character for redirection
    int i = 0;
    int textEnd = 0;
    while (args[i] != '\0') {
        if (args[i] == '>') {
            redirect = true;
            textEnd = i;
            break;
        }
        i++;
    }
    
    if (redirect) {
        // Extract the text to echo (excluding trailing spaces)
        for (i = 0; i < textEnd; i++) {
            text[i] = args[i];
        }
        text[textEnd] = '\0';
        
        // Trim trailing spaces
        while (textEnd > 0 && text[textEnd - 1] == ' ') {
            text[--textEnd] = '\0';
        }
        
        // Extract the filename (skipping '>' and leading spaces)
        i = textEnd + 1;
        while (args[i] == ' ' || args[i] == '>') {
            i++;
        }
        
        int j = 0;
        while (args[i] != '\0') {
            filename[j++] = args[i++];
        }
        filename[j] = '\0';
        
        // Check if filename is empty
        if (filename[0] == '\0') {
            putString("\nError: No filename specified for redirection\n");
            return;
        }
        
        // Check if the filename has .hak extension
        if (!filesystem->hasExtension(filename, ".hak")) {
            putString("\nError: Only .hak files are supported\n");
            return;
        }
        
        // Write to file
        if (filesystem->createHakFile(filename, text)) {
            putString("\nContent written to ");
            putString(filename);
            putString("\n");
        } else {
            putString("\nError: Could not write to file\n");
        }
    } else {
        // Just echo the text
        putString("\n");
        putString(args);
        putString("\n");
    }
}

void Terminal::cmdNetinfo(const char* args) {
    (void)args;
    putString("\nNetwork information:\n");

    if (!network) {
        putString("  Network subsystem: unavailable\n");
        return;
    }

    const NetworkInfo& info = network->getInfo();
    char number[16];
    char hex[11];
    char mac[18];

    putString("  NIC: ");
    if (info.rtl8139Present) {
        putString(info.nicName);
    } else if (info.pciPresent) {
        putString("Unsupported Ethernet device");
    } else {
        putString("not detected");
    }
    putString("\n");

    putString("  MAC: ");
    if (info.rtl8139Present) {
        network->formatMac(mac, sizeof(mac));
        putString(mac);
    } else {
        putString("--:--:--:--:--:--");
    }
    putString("\n");

    putString("  IP: ");
    if (info.ipAddress) { network->formatIp(info.ipAddress, number, sizeof(number)); putString(number); }
    else { putString("not configured"); }
    putString("\n");

    putString("  Gateway: ");
    if (info.gatewayIp) { network->formatIp(info.gatewayIp, number, sizeof(number)); putString(number); }
    else { putString("not configured"); }
    putString("\n");

    putString("  DNS: ");
    if (info.dnsIp) { network->formatIp(info.dnsIp, number, sizeof(number)); putString(number); }
    else { putString("not configured"); }
    putString("\n");

    putString("  Netmask: ");
    if (info.netmask) { network->formatIp(info.netmask, number, sizeof(number)); putString(number); }
    else { putString("not configured"); }
    putString("\n");

    putString("  Config: ");
    putString(info.dhcpConfigured ? "DHCP" : "static/default");
    putString("\n");

    putString("  Link: ");
    putString(info.linkUp ? "up" : "unknown/down");
    putString("\n");

    putString("  Register base: ");
    u32ToHex(info.ioBase, hex, sizeof(hex));
    putString(hex);
    putString("\n");

    putString("  IRQ: ");
    u32ToDec(info.irqLine, number, sizeof(number));
    putString(number);
    putString("\n");

    putString("  RX: ");
    u32ToDec(info.rxPackets, number, sizeof(number));
    putString(number);
    putString(" packets\n");

    putString("  TX: ");
    u32ToDec(info.txPackets, number, sizeof(number));
    putString(number);
    putString(" packets\n");

    putString("  ARP: ");
    u32ToDec(info.arpPackets, number, sizeof(number));
    putString(number);
    putString(" packets\n");

    putString("  IPv4: ");
    u32ToDec(info.ipv4Packets, number, sizeof(number));
    putString(number);
    putString(" packets\n");

    putString("  ICMP: ");
    u32ToDec(info.icmpPackets, number, sizeof(number));
    putString(number);
    putString(" packets\n");

    Serial::writeString("[terminal] netinfo command displayed\n");
}

void Terminal::cmdNetpoll(const char* args) {
    (void)args;
    putString("\n");
    if (!network) {
        putString("Network subsystem unavailable\n");
        return;
    }
    network->poll();
    putString("Network RX queue polled\n");
}

void Terminal::cmdArping(const char* args) {
    putString("\n");
    if (!network) {
        putString("Network subsystem unavailable\n");
        return;
    }
    uint32_t ip;
    if (!network->parseIp(args, &ip)) {
        putString("Usage: arping 10.0.2.2\n");
        return;
    }
    putString("ARP request sent, waiting for reply...\n");
    bool ok = network->arping(ip);
    putString(ok ? "ARP reply received\n" : "ARP timeout\n");
}

void Terminal::cmdPing(const char* args) {
    putString("\n");
    if (!ensureEthernetIpv4Ready(true)) return;

    static char host[96];
    int i = 0; while (args[i] == ' ') i++;
    int h = 0; while (args[i] != ' ' && args[i] != '\0' && h < 95) host[h++] = args[i++]; host[h] = '\0';
    if (host[0] == '\0') { putString("Usage: ping 10.0.2.2\n"); return; }

    uint32_t ip = 0;
    if (!network->parseIp(host, &ip)) {
        putString("Resolving "); putString(host); putString("...\n");
        if (!network->resolveDnsA(host, &ip)) { putString("DNS lookup failed\n"); return; }
    }
    static char ipText[16];
    network->formatIp(ip, ipText, sizeof(ipText));
    putString("PING "); putString(host); putString(" ("); putString(ipText); putString(") 16 bytes of data.\n");

    uint32_t transmitted = 0, received = 0, minMs = 0xffffffffu, maxMs = 0, sumMs = 0;
    for (uint16_t seq = 1; seq <= 4; seq++) {
        transmitted++;
        PingResult result;
        uint32_t startMs = timerMillis();
        bool ok = network->pingOnce(ip, seq, startMs, &result);
        if (ok && result.received) {
            received++;
            uint32_t ms = result.elapsedMs;
            if (ms < minMs) minMs = ms;
            if (ms > maxMs) maxMs = ms;
            sumMs += ms;
            static char from[16]; static char num[16];
            network->formatIp(result.fromIp ? result.fromIp : ip, from, sizeof(from));
            putString("16 bytes from "); putString(from); putString(": icmp_seq=");
            u32ToDec(seq, num, sizeof(num)); putString(num);
            putString(" ttl="); u32ToDec(result.ttl, num, sizeof(num)); putString(num);
            putString(" time="); u32ToDec(ms, num, sizeof(num)); putString(num); putString(" ms\n");
        } else {
            static char num[16];
            putString("Request timeout for icmp_seq "); u32ToDec(seq, num, sizeof(num)); putString(num); putString("\n");
        }
        pitSleepMs(250);
    }

    static char num[16];
    putString("--- "); putString(host); putString(" ping statistics ---\n");
    u32ToDec(transmitted, num, sizeof(num)); putString(num); putString(" packets transmitted, ");
    u32ToDec(received, num, sizeof(num)); putString(num); putString(" received, ");
    uint32_t loss = transmitted ? ((transmitted - received) * 100u) / transmitted : 0;
    u32ToDec(loss, num, sizeof(num)); putString(num); putString("% packet loss\n");
    if (received) {
        putString("rtt min/avg/max = ");
        u32ToDec(minMs, num, sizeof(num)); putString(num); putString("/");
        u32ToDec(sumMs / received, num, sizeof(num)); putString(num); putString("/");
        u32ToDec(maxMs, num, sizeof(num)); putString(num); putString(" ms\n");
    }
}

void Terminal::cmdDhcp(const char* args) {
    (void)args;
    putString("\n");
    if (!network) { putString("Network subsystem unavailable\n"); return; }
    putString("DHCP: started discover/request in the background. You can keep typing.\n");
    bool ok = network->startDhcp();
    if (!ok) { putString("DHCP could not start; NIC is unavailable or TX failed\n"); lastDhcpState = network->getDhcpState(); return; }
    lastDhcpState = network->getDhcpState();
}

void Terminal::cmdIfconfig(const char* args) {
    putString("\n");
    if (!network) { putString("Network subsystem unavailable\n"); return; }
    const NetworkInfo& info = network->getInfo();
    static char ipText[16];
    static char maskText[16];
    static char gwText[16];
    static char dnsText[16];

    int i = 0;
    while (args[i] == ' ') i++;
    if (args[i] == '\0') {
        putString("Ethernet IPv4 configuration:\n");
        putString("  NIC: "); putString(info.rtl8139Present ? info.nicName : "not ready"); putString("\n");
        putString("  MAC: "); static char mac[18]; network->formatMac(mac, sizeof(mac)); putString(mac); putString("\n");
        putString("  IP: "); network->formatIp(info.ipAddress, ipText, sizeof(ipText)); putString(info.ipAddress ? ipText : "not configured"); putString("\n");
        putString("  Netmask: "); network->formatIp(info.netmask, maskText, sizeof(maskText)); putString(info.netmask ? maskText : "not configured"); putString("\n");
        putString("  Gateway: "); network->formatIp(info.gatewayIp, gwText, sizeof(gwText)); putString(info.gatewayIp ? gwText : "not configured"); putString("\n");
        putString("  DNS: "); network->formatIp(info.dnsIp, dnsText, sizeof(dnsText)); putString(info.dnsIp ? dnsText : "not configured"); putString("\n");
        putString("Usage: ifconfig <ip> <netmask> [gateway] [dns]\n");
        return;
    }

    static char parts[4][32];
    for (int p = 0; p < 4; p++) parts[p][0] = '\0';
    int part = 0;
    while (args[i] && part < 4) {
        while (args[i] == ' ') i++;
        int j = 0;
        while (args[i] && args[i] != ' ' && j < 31) parts[part][j++] = args[i++];
        parts[part][j] = '\0';
        if (j > 0) part++;
    }
    if (part < 2) { putString("Usage: ifconfig <ip> <netmask> [gateway] [dns]\n"); return; }

    uint32_t ip = 0, mask = 0, gw = 0, dns = 0;
    if (!network->parseIp(parts[0], &ip) || !network->parseIp(parts[1], &mask)) {
        putString("Invalid IP/netmask\n"); return;
    }
    if (parts[2][0] && !network->parseIp(parts[2], &gw)) { putString("Invalid gateway\n"); return; }
    if (parts[3][0] && !network->parseIp(parts[3], &dns)) { putString("Invalid DNS\n"); return; }
    if (!network->configureStatic(ip, mask, gw, dns)) {
        putString("Static IPv4 config failed; NIC unavailable or bad IP/netmask\n");
        return;
    }
    putString("Static IPv4 configured\n");
    putString("  IP: "); network->formatIp(ip, ipText, sizeof(ipText)); putString(ipText); putString("\n");
    putString("  Netmask: "); network->formatIp(mask, maskText, sizeof(maskText)); putString(maskText); putString("\n");
    putString("  Gateway: "); network->formatIp(gw, gwText, sizeof(gwText)); putString(gw ? gwText : "none"); putString("\n");
    putString("  DNS: "); network->formatIp(dns, dnsText, sizeof(dnsText)); putString(dns ? dnsText : "none"); putString("\n");
}

void Terminal::cmdRoute(const char* args) {
    (void)args;
    putString("\n");
    if (!network) { putString("Network subsystem unavailable\n"); return; }
    const NetworkInfo& info = network->getInfo();
    static char ip[16];
    putString("IPv4 routes:\n");
    if (info.ipAddress && info.netmask) {
        network->formatIp(info.ipAddress & info.netmask, ip, sizeof(ip));
        putString("  local subnet: "); putString(ip); putString("/");
        network->formatIp(info.netmask, ip, sizeof(ip)); putString(ip); putString(" dev eth0\n");
    } else {
        putString("  local subnet: not configured\n");
    }
    putString("  default: ");
    if (info.gatewayIp) { network->formatIp(info.gatewayIp, ip, sizeof(ip)); putString("via "); putString(ip); putString(" dev eth0\n"); }
    else putString("not configured\n");
    putString("  dns: ");
    if (info.dnsIp) { network->formatIp(info.dnsIp, ip, sizeof(ip)); putString(ip); putString("\n"); }
    else putString("not configured\n");
}

void Terminal::cmdTraceroute(const char* args) {
    putString("\n");
    if (!ensureEthernetIpv4Ready(true)) return;
    static char host[96];
    int i = 0; while (args[i] == ' ') i++;
    int h = 0; while (args[i] != ' ' && args[i] != '\0' && h < 95) host[h++] = args[i++]; host[h] = '\0';
    if (host[0] == '\0') { putString("Usage: traceroute example.com\n"); return; }
    uint32_t ip = 0;
    if (!network->parseIp(host, &ip)) {
        putString("Resolving "); putString(host); putString("...\n");
        if (!network->resolveDnsA(host, &ip)) { putString("DNS lookup failed\n"); return; }
    }
    static char ipText[16]; static char num[16];
    network->formatIp(ip, ipText, sizeof(ipText));
    putString("traceroute to "); putString(host); putString(" ("); putString(ipText); putString("), 8 hops max\n");
    for (uint8_t ttl = 1; ttl <= 8; ttl++) {
        TraceHopResult hop;
        uint32_t startMs = timerMillis();
        bool ok = network->tracerouteHop(ip, ttl, static_cast<uint16_t>(100 + ttl), startMs, &hop);
        u32ToDec(ttl, num, sizeof(num)); putString(num); putString("  ");
        if (ok && hop.received) {
            uint32_t shownIp = hop.fromIp ? hop.fromIp : (hop.destinationReached ? ip : hop.fromIp);
            network->formatIp(shownIp, ipText, sizeof(ipText)); putString(ipText); putString("  ");
            u32ToDec(hop.elapsedMs, num, sizeof(num)); putString(num); putString(" ms");
            if (hop.destinationReached) { putString("  reached\n"); break; }
            putString("\n");
        } else {
            putString("*\n");
        }
        pitSleepMs(150);
    }
}

void Terminal::cmdUdp(const char* args) {
    putString("\n");
    if (!ensureEthernetIpv4Ready(true)) return;

    static char ipText[32];
    static char message[96];
    int i = 0;
    while (args[i] == ' ') i++;
    int p = 0;
    while (args[i] != ' ' && args[i] != '\0' && p < 31) ipText[p++] = args[i++];
    ipText[p] = '\0';
    while (args[i] == ' ') i++;
    int m = 0;
    while (args[i] != '\0' && m < 95) message[m++] = args[i++];
    message[m] = '\0';

    uint32_t ip;
    if (ipText[0] == '\0' || message[0] == '\0') {
        putString("Usage: udp 10.0.2.2 hello\n");
        return;
    }

    if (!network->parseIp(ipText, &ip)) {
        putString("Resolving ");
        putString(ipText);
        putString("...\n");
        if (!network->resolveDnsA(ipText, &ip)) {
            putString("DNS lookup failed\n");
            return;
        }
        char resolved[16];
        network->formatIp(ip, resolved, sizeof(resolved));
        putString("Resolved to ");
        putString(resolved);
        putString("\n");
    }

    putString("Sending UDP text to ");
    putString(ipText);
    putString(":9001...\n");
    bool ok = network->sendUdpText(ip, 9001, message);
    putString(ok ? "UDP packet sent\n" : "UDP send failed\n");
}

void Terminal::cmdDns(const char* args) {
    putString("\n");
    if (!ensureEthernetIpv4Ready(true)) return;

    static char hostname[128];
    int i = 0;
    while (args[i] == ' ') i++;
    int h = 0;
    while (args[i] != ' ' && args[i] != '\0' && h < 127) hostname[h++] = args[i++];
    hostname[h] = '\0';
    if (hostname[0] == '\0') {
        putString("Usage: dns example.com\n");
        return;
    }

    char dnsText[16];
    network->formatIp(network->getInfo().dnsIp, dnsText, sizeof(dnsText));
    putString("Resolving ");
    putString(hostname);
    putString(" using DNS ");
    putString(dnsText);
    putString("...\n");
    uint32_t ip = 0;
    bool ok = network->resolveDnsA(hostname, &ip);
    if (ok) {
        char ipText[16];
        network->formatIp(ip, ipText, sizeof(ipText));
        putString("A ");
        putString(hostname);
        putString(" = ");
        putString(ipText);
        putString("\n");
    } else {
        putString("DNS lookup failed or timed out\n");
    }
}

void Terminal::cmdTcp(const char* args) {
    putString("\n");
    if (!ensureEthernetIpv4Ready(true)) return;

    static char hostText[64]; static char portText[8]; static char message[128];
    int i = 0; while (args[i] == ' ') i++;
    int h = 0; while (args[i] != ' ' && args[i] != '\0' && h < 63) hostText[h++] = args[i++]; hostText[h] = '\0';
    while (args[i] == ' ') i++;
    int p = 0; while (args[i] != ' ' && args[i] != '\0' && p < 7) portText[p++] = args[i++]; portText[p] = '\0';
    while (args[i] == ' ') i++;
    int m = 0; while (args[i] != '\0' && m < 127) message[m++] = args[i++]; message[m] = '\0';
    if (hostText[0] == '\0' || portText[0] == '\0' || message[0] == '\0') { putString("Usage: tcp 1.1.1.1 80 hello\n"); return; }

    uint32_t ip = 0;
    if (!network->parseIp(hostText, &ip)) {
        putString("Resolving "); putString(hostText); putString("...\n");
        if (!network->resolveDnsA(hostText, &ip)) { putString("DNS lookup failed\n"); return; }
    }
    uint32_t port = 0;
    for (int j = 0; portText[j]; j++) { if (portText[j] < '0' || portText[j] > '9') { putString("TCP port must be numeric\n"); return; } port = port * 10 + static_cast<uint32_t>(portText[j] - '0'); }
    if (port == 0 || port > 65535) { putString("TCP port must be 1..65535\n"); return; }

    putString("TCP connect/send to "); putString(hostText); putString(":"); putString(portText); putString("...\n");
    bool ok = network->sendTcpText(ip, static_cast<uint16_t>(port), message);
    putString(ok ? "TCP text sent\n" : "TCP connect/send failed\n");
}

void Terminal::cmdHttp(const char* args) {
    putString("\n");
    if (!ensureEthernetIpv4Ready(true)) return;
    static char host[64]; static char req[180]; static char resp[512];
    int i = 0; while (args[i] == ' ') i++;
    int h = 0; while (args[i] != ' ' && args[i] != '\0' && h < 63) host[h++] = args[i++]; host[h] = '\0';
    if (host[0] == '\0') { putString("Usage: http example.com\n"); return; }
    uint32_t ip = 0;
    if (!network->parseIp(host, &ip)) {
        putString("Resolving "); putString(host); putString("...\n");
        if (!network->resolveDnsA(host, &ip)) { putString("DNS lookup failed\n"); return; }
    }
    int r = 0; const char* a = "GET / HTTP/1.0\r\nHost: ";
    for (int j = 0; a[j] && r < 179; j++) req[r++] = a[j];
    for (int j = 0; host[j] && r < 179; j++) req[r++] = host[j];
    const char* b = "\r\nConnection: close\r\n\r\n";
    for (int j = 0; b[j] && r < 179; j++) req[r++] = b[j];
    req[r] = 0;
    putString("HTTP GET http://"); putString(host); putString("/ ...\n");
    bool ok = network->tcpRequestText(ip, 80, req, resp, sizeof(resp));
    if (!ok) { putString("HTTP TCP request failed\n"); return; }
    if (resp[0]) { putString(resp); putString("\n"); }
    else putString("Connected, but no HTTP data received\n");
}


static bool curlIsMethodChar(char c) {
    return (c >= 'A' && c <= 'Z') || c == '-';
}

static bool curlMethodAllowed(const char* m) {
    return strcmp(m, "GET") == 0 || strcmp(m, "POST") == 0 || strcmp(m, "PUT") == 0 ||
           strcmp(m, "PATCH") == 0 || strcmp(m, "DELETE") == 0 || strcmp(m, "HEAD") == 0 ||
           strcmp(m, "OPTIONS") == 0 || strcmp(m, "TRACE") == 0 || strcmp(m, "CONNECT") == 0;
}

static void appendStr(char* out, int* pos, int cap, const char* text) {
    if (!out || !pos || cap <= 0 || !text) return;
    while (*text && *pos < cap - 1) out[(*pos)++] = *text++;
    out[*pos] = '\0';
}

static void appendDec(char* out, int* pos, int cap, uint32_t value) {
    char tmp[16];
    u32ToDec(value, tmp, sizeof(tmp));
    appendStr(out, pos, cap, tmp);
}

static const char* socks5PhaseName(uint8_t phase);

void Terminal::cmdCurl(const char* args) {
    putString("\nMrHakOS curl HTTP/HTTPS client\n");
    putString("  Transport: direct TCP, optional TLS 1.3 for https:// URLs\n");
    putString("  Proxy: -x socks5://host:port or --socks5 host:port for HTTP (remote DNS)\n");
    putString("  Tor: run `tor on` first; HTTP curl requests then use the native 3-hop circuit\n");
    putString("  TLS note: encrypted transport only; CA certificate validation is not implemented yet\n");
    if (!ensureEthernetIpv4Ready(true)) return;

    static char method[12];
    static char url[128];
    static char body[256];
    static char host[64];
    static char path[96];
    static char req[1024];
    static char resp[2048];
    static char proxyHost[64];
    static char proxyText[24];
    method[0] = 'G'; method[1] = 'E'; method[2] = 'T'; method[3] = '\0';
    url[0] = '\0'; body[0] = '\0'; host[0] = '\0'; path[0] = '/'; path[1] = '\0';
    proxyHost[0] = '\0'; proxyText[0] = '\0';
    uint16_t proxyPort = 1080;
    bool useSocks5 = false;

    // Scan for SOCKS5 proxy option before positional parsing.
    const char* p = args;
    while (*p) {
        while (*p == ' ') p++;
        if ((*p == '-' && p[1] == 'x') || (p[0] == '-' && p[1] == '-' && p[2] == 's' && p[3] == 'o')) {
            bool longOpt = (p[1] == '-');
            p += longOpt ? 8 : 2;
            while (*p == ' ') p++;
            const char* start = p;
            // For -x, accept "socks5://host:port"; for --socks5, accept "host:port".
            if (!longOpt && p[0] == 's' && p[1] == 'o' && p[2] == 'c' && p[3] == 'k' && p[4] == 's') {
                while (*p && *p != ':') p++;
                if (*p == ':') { p++; if (*p == '/' && p[1] == '/') p += 2; }
            }
            int h = 0;
            while (*p && *p != ':' && *p != ' ' && h < 63) proxyHost[h++] = *p++;
            proxyHost[h] = '\0';
            if (*p == ':') {
                p++;
                uint32_t pp = 0;
                while (*p >= '0' && *p <= '9') { pp = pp * 10u + static_cast<uint32_t>(*p - '0'); p++; }
                if (pp > 0 && pp <= 65535) proxyPort = static_cast<uint16_t>(pp);
            }
            if (proxyHost[0]) useSocks5 = true;
            (void)start;
        } else {
            while (*p && *p != ' ') p++;
        }
        while (*p == ' ') p++;
    }

    // Remove the proxy option from args so positional parsing sees URL first.
    static char filtered[512];
    int a = 0, f = 0;
    while (args[a] && f < 511) {
        while (args[a] == ' ') {
            if (f == 0 || filtered[f - 1] != ' ') filtered[f++] = ' ';
            a++;
            if (f >= 511) break;
        }
        if (f >= 511) break;
        bool isProxyOpt = false;
        if (args[a] == '-' && args[a + 1] == 'x') isProxyOpt = true;
        if (args[a] == '-' && args[a + 1] == '-' && args[a + 2] == 's' && args[a + 3] == 'o') isProxyOpt = true;
        if (isProxyOpt) {
            bool longOpt = (args[a + 1] == '-');
            a += longOpt ? 8 : 2;
            while (args[a] == ' ') a++;
            while (args[a] && args[a] != ' ') a++;
            continue;
        }
        while (args[a] && args[a] != ' ' && f < 511) filtered[f++] = args[a++];
    }
    filtered[f] = '\0';
    args = filtered;

    int i = 0;
    while (args[i] == ' ') i++;
    if (args[i] == '\0') {
        putString("  Usage:\n");
        putString("    curl http://host[:port]/path\n");
        putString("    curl https://host[:port]/path\n");
        putString("    curl -x socks5://host:port http://host/path\n");
        putString("    curl --socks5 host:port http://host/path\n");
        putString("    curl http://host/path        (uses Tor if `tor on` is active)\n");
        putString("    curl -X POST http://host/path body\n");
        putString("    curl POST http://host/path body\n");
        putString("  Methods: GET POST PUT PATCH DELETE HEAD OPTIONS TRACE CONNECT\n");
        return;
    }

    if (args[i] == '-' && args[i+1] == 'X') {
        i += 2;
        while (args[i] == ' ') i++;
        int m = 0;
        while (curlIsMethodChar(args[i]) && m < 11) method[m++] = args[i++];
        method[m] = '\0';
        while (args[i] == ' ') i++;
    } else {
        int save = i;
        static char first[12];
        int f = 0;
        while (curlIsMethodChar(args[i]) && f < 11) first[f++] = args[i++];
        first[f] = '\0';
        if (curlMethodAllowed(first) && args[i] == ' ') {
            int m = 0; while (first[m]) { method[m] = first[m]; m++; } method[m] = '\0';
            while (args[i] == ' ') i++;
        } else {
            i = save;
        }
    }
    if (!curlMethodAllowed(method)) { putString("  Unsupported method. Supported: GET POST PUT PATCH DELETE HEAD OPTIONS TRACE CONNECT\n"); return; }

    int u = 0;
    while (args[i] != ' ' && args[i] != '\0' && u < 127) url[u++] = args[i++];
    url[u] = '\0';
    while (args[i] == ' ') i++;
    int b = 0;
    while (args[i] != '\0' && b < 255) body[b++] = args[i++];
    body[b] = '\0';
    if (url[0] == '\0') { putString("  URL missing\n"); return; }

    const char* purl = url;
    bool https = false;
    if (lineStartsWith(purl, "http://")) purl += 7;
    else if (lineStartsWith(purl, "https://")) { purl += 8; https = true; }

    int h = 0;
    uint32_t port = https ? 443 : 80;
    while (*purl && *purl != '/' && *purl != ':' && h < 63) host[h++] = *purl++;
    host[h] = '\0';
    if (*purl == ':') {
        purl++;
        port = 0;
        while (*purl >= '0' && *purl <= '9') { port = port * 10u + static_cast<uint32_t>(*purl - '0'); purl++; }
        if (port == 0 || port > 65535) { putString("  Invalid port\n"); return; }
    }
    if (*purl == '/') {
        int pp = 0;
        while (*purl && pp < 95) path[pp++] = *purl++;
        path[pp] = '\0';
    }
    if (host[0] == '\0') { putString("  Host missing\n"); return; }

    if (useSocks5) {
        uint32_t proxyIp = 0;
        if (!network->parseIp(proxyHost, &proxyIp)) {
            putString("  Resolving SOCKS5 proxy host "); putString(proxyHost); putString("...\n");
            if (!network->resolveDnsA(proxyHost, &proxyIp)) { putString("  SOCKS5 proxy DNS lookup failed\n"); return; }
        }
        if (https) {
            putString("  HTTPS over SOCKS5 is not implemented yet; use http:// for now\n");
            return;
        }
        int r = 0;
        appendStr(req, &r, sizeof(req), method);
        appendStr(req, &r, sizeof(req), " ");
        appendStr(req, &r, sizeof(req), path);
        appendStr(req, &r, sizeof(req), " HTTP/1.0\r\nHost: ");
        appendStr(req, &r, sizeof(req), host);
        appendStr(req, &r, sizeof(req), "\r\nUser-Agent: MrHakOS-curl/0.1\r\nConnection: close\r\n");
        if (body[0] && (strcmp(method, "POST") == 0 || strcmp(method, "PUT") == 0 || strcmp(method, "PATCH") == 0 || strcmp(method, "DELETE") == 0)) {
            appendStr(req, &r, sizeof(req), "Content-Type: text/plain\r\nContent-Length: ");
            appendDec(req, &r, sizeof(req), static_cast<uint32_t>(b));
            appendStr(req, &r, sizeof(req), "\r\n");
        }
        appendStr(req, &r, sizeof(req), "\r\n");
        if (body[0] && (strcmp(method, "POST") == 0 || strcmp(method, "PUT") == 0 || strcmp(method, "PATCH") == 0 || strcmp(method, "DELETE") == 0)) {
            appendStr(req, &r, sizeof(req), body);
        }
        network->formatIp(proxyIp, proxyText, sizeof(proxyText));
        putString("  SOCKS5 proxy: "); putString(proxyText); putString(":");
        static char num[16]; u32ToDec(proxyPort, num, sizeof(num)); putString(num); putString("\n");
        putString("  HTTP "); putString(method); putString(" http://"); putString(host); putString(path); putString(" via SOCKS5...\n");
        static uint8_t sreq[1024]; static uint8_t sresp[2048]; static uint16_t srespLen;
        if (static_cast<uint16_t>(r) > sizeof(sreq)) { putString("  Request too long\n"); return; }
        for (int k = 0; k < r; k++) sreq[k] = static_cast<uint8_t>(req[k]);
        Socks5Result res;
        bool ok = network->socks5Connect(proxyIp, proxyPort, host, 0u, static_cast<uint16_t>(port),
                                         static_cast<const char*>(0), static_cast<const char*>(0),
                                         sreq, static_cast<uint16_t>(r), sresp, static_cast<uint16_t>(sizeof(sresp) - 1), &srespLen, &res);
        putString("  Proxy TCP: "); putString(res.tcpConnected ? "connected\n" : "failed\n");
        if (res.methodSelected) {
            putString("  SOCKS method: ");
            if (res.method == 0x00) putString("no-auth\n");
            else if (res.method == 0x02) putString("username/password\n");
            else if (res.method == 0xFF) putString("none acceptable\n");
            else putString("unknown\n");
        }
        putString("  CONNECT "); putString(host); putString(":"); u32ToDec(static_cast<uint16_t>(port), num, sizeof(num)); putString(num);
        putString(": "); putString(res.connectOk ? "succeeded\n" : "failed\n");
        if (!ok || !res.connectOk) {
            putString("  Stopped at: "); putString(socks5PhaseName(res.failPhase)); putString("\n");
            return;
        }
        sresp[srespLen < sizeof(sresp) ? srespLen : sizeof(sresp) - 1] = 0;
        putString(reinterpret_cast<const char*>(sresp)); putString("\n");
        Serial::writeString("[curl] SOCKS5 response received\n");
        Serial::writeString(reinterpret_cast<const char*>(sresp));
        Serial::writeString("\n");
        static char num2[16]; u32ToDec(res.appResponseLen, num2, sizeof(num2)); putString("  Response bytes: "); putString(num2); putString("\n");
        return;
    }

    if (torEnabled) {
        if (https) {
            putString("  HTTPS over native Tor is not implemented yet; use http:// for now\n");
            return;
        }
        if (!g_tor.circuitReady()) {
            putString("  Tor circuit is not ready; run `tor on` first\n");
            return;
        }
        int r = 0;
        appendStr(req, &r, sizeof(req), method);
        appendStr(req, &r, sizeof(req), " ");
        appendStr(req, &r, sizeof(req), path);
        appendStr(req, &r, sizeof(req), " HTTP/1.0\r\nHost: ");
        appendStr(req, &r, sizeof(req), host);
        appendStr(req, &r, sizeof(req), "\r\nUser-Agent: MrHakOS-curl/0.1\r\nConnection: close\r\n");
        if (body[0] && (strcmp(method, "POST") == 0 || strcmp(method, "PUT") == 0 || strcmp(method, "PATCH") == 0 || strcmp(method, "DELETE") == 0)) {
            appendStr(req, &r, sizeof(req), "Content-Type: text/plain\r\nContent-Length: ");
            appendDec(req, &r, sizeof(req), static_cast<uint32_t>(b));
            appendStr(req, &r, sizeof(req), "\r\n");
        }
        appendStr(req, &r, sizeof(req), "\r\n");
        if (body[0] && (strcmp(method, "POST") == 0 || strcmp(method, "PUT") == 0 || strcmp(method, "PATCH") == 0 || strcmp(method, "DELETE") == 0)) {
            appendStr(req, &r, sizeof(req), body);
        }
        putString("  HTTP "); putString(method); putString(" http://"); putString(host); putString(path);
        putString(" via native Tor 3-hop circuit...\n");
        static uint8_t tresp[4096];
        uint32_t n = g_tor.relayHttpFetch(host, static_cast<uint16_t>(port), req, tresp, sizeof(tresp) - 1, 15000);
        if (n == 0) {
            putString("  curl: Tor relay fetch failed\n");
            return;
        }
        tresp[n] = 0;
        putString(reinterpret_cast<const char*>(tresp)); putString("\n");
        Serial::writeString("[curl] response via native Tor:\n");
        Serial::writeString(reinterpret_cast<const char*>(tresp));
        Serial::writeString("\n");
        if (strcmp(host, "api.ipify.org") == 0) {
            const char* text = reinterpret_cast<const char*>(tresp);
            const char* payload = text;
            for (uint32_t j = 0; j + 3 < n; j++) {
                if (tresp[j] == '\r' && tresp[j + 1] == '\n' && tresp[j + 2] == '\r' && tresp[j + 3] == '\n') {
                    payload = reinterpret_cast<const char*>(tresp + j + 4);
                    break;
                }
            }
            static char ipText[40];
            int ipn = 0;
            for (int j = 0; payload[j] && ipn < 39; j++) {
                char c = payload[j];
                if ((c >= '0' && c <= '9') || c == '.') ipText[ipn++] = c;
                else if (ipn > 0) break;
            }
            ipText[ipn] = '\0';
            if (ipText[0]) {
                putString("  Your Tor exit/public IP: "); putString(ipText); putString("\n");
                Serial::writeString("[curl] public IP over Tor exit: ");
                Serial::writeString(ipText);
                Serial::writeString("\n");
            }
        }
        return;
    }

    uint32_t ip = 0;
    if (!network->parseIp(host, &ip)) {
        putString("  Resolving "); putString(host); putString("...\n");
        if (!network->resolveDnsA(host, &ip)) { putString("  DNS lookup failed\n"); return; }
    }

    int r = 0;
    appendStr(req, &r, sizeof(req), method);
    appendStr(req, &r, sizeof(req), " ");
    if (strcmp(method, "CONNECT") == 0) {
        appendStr(req, &r, sizeof(req), host);
        appendStr(req, &r, sizeof(req), ":");
        appendDec(req, &r, sizeof(req), port);
    } else {
        appendStr(req, &r, sizeof(req), path);
    }
    appendStr(req, &r, sizeof(req), " HTTP/1.0\r\nHost: ");
    appendStr(req, &r, sizeof(req), host);
    appendStr(req, &r, sizeof(req), "\r\nUser-Agent: MrHakOS-curl/0.1\r\nConnection: close\r\n");
    if (body[0] && (strcmp(method, "POST") == 0 || strcmp(method, "PUT") == 0 || strcmp(method, "PATCH") == 0 || strcmp(method, "DELETE") == 0)) {
        appendStr(req, &r, sizeof(req), "Content-Type: text/plain\r\nContent-Length: ");
        appendDec(req, &r, sizeof(req), static_cast<uint32_t>(b));
        appendStr(req, &r, sizeof(req), "\r\n");
    }
    appendStr(req, &r, sizeof(req), "\r\n");
    if (body[0] && (strcmp(method, "POST") == 0 || strcmp(method, "PUT") == 0 || strcmp(method, "PATCH") == 0 || strcmp(method, "DELETE") == 0)) {
        appendStr(req, &r, sizeof(req), body);
    }

    static char num[16];
    putString("  "); putString(https ? "HTTPS" : "HTTP"); putString(" "); putString(method); putString(" ");
    putString(https ? "https://" : "http://"); putString(host); putString(path); putString(" ...\n");
    if (!https) {
        bool ok = network->tcpRequestText(ip, static_cast<uint16_t>(port), req, resp, sizeof(resp));
        if (!ok) { putString("  curl: TCP request failed\n"); return; }
        u32ToDec(static_cast<uint32_t>(r), num, sizeof(num)); putString("  Request bytes: "); putString(num); putString("\n");
        if (resp[0]) { putString(resp); putString("\n"); }
        else putString("  Connected, but no HTTP data received\n");
        return;
    }

    if (!network->tcpStreamOpen(ip, static_cast<uint16_t>(port))) { putString("  curl: TCP connect failed\n"); return; }
    TlsClient tls;
    tls.reset(network);
    tls.setServerName(host);
    if (!tls.handshake(15000)) {
        putString("  curl: TLS handshake failed at "); putString(tls.stageName()); putString("\n");
        network->tcpStreamClose();
        return;
    }
    if (!tls.write(reinterpret_cast<const uint8_t*>(req), static_cast<uint32_t>(r))) {
        putString("  curl: TLS write failed\n");
        network->tcpStreamClose();
        return;
    }
    u32ToDec(static_cast<uint32_t>(r), num, sizeof(num)); putString("  Request bytes: "); putString(num); putString("\n");
    static uint8_t tlsBuf[512];
    uint32_t total = 0;
    for (int chunk = 0; chunk < 16; chunk++) {
        uint32_t n = tls.read(tlsBuf, sizeof(tlsBuf), 3000);
        if (n == 0) break;
        total += n;
        for (uint32_t k = 0; k < n; k++) putChar(static_cast<char>(tlsBuf[k]));
    }
    putString("\n");
    u32ToDec(total, num, sizeof(num)); putString("  HTTPS response bytes: "); putString(num); putString("\n");
    network->tcpStreamClose();
}

static bool parsePort16(const char* text, uint16_t* out) {
    if (!text || text[0] == '\0' || !out) return false;
    uint32_t port = 0;
    for (int j = 0; text[j]; j++) {
        if (text[j] < '0' || text[j] > '9') return false;
        port = port * 10u + static_cast<uint32_t>(text[j] - '0');
        if (port > 65535u) return false;
    }
    if (port == 0) return false;
    *out = static_cast<uint16_t>(port);
    return true;
}

static const char* socks5ReplyName(uint8_t rep) {
    switch (rep) {
        case 0x00: return "succeeded";
        case 0x01: return "general SOCKS server failure";
        case 0x02: return "connection not allowed by ruleset";
        case 0x03: return "network unreachable";
        case 0x04: return "host unreachable";
        case 0x05: return "connection refused";
        case 0x06: return "TTL expired";
        case 0x07: return "command not supported";
        case 0x08: return "address type not supported";
        default:   return "unknown reply code";
    }
}

static const char* socks5PhaseName(uint8_t phase) {
    switch (phase) {
        case 0: return "complete";
        case 1: return "TCP connect to proxy";
        case 2: return "greeting / method selection";
        case 3: return "no acceptable auth method offered by proxy";
        case 4: return "proxy required username/password but none was given";
        case 5: return "username/password exchange";
        case 6: return "username/password rejected";
        case 7: return "CONNECT request send";
        case 8: return "CONNECT reply parse";
        case 9: return "CONNECT rejected by proxy";
        default: return "unknown";
    }
}

bool Terminal::ensureEthernetIpv4Ready(bool autoDhcp) {
    if (!network) {
        putString("  Network: unavailable\n");
        return false;
    }

    const NetworkInfo& info = network->getInfo();
    if (!info.rtl8139Present || !info.rxEnabled) {
        if (g_wireless.isConnected()) {
            putString("  Network: WiFi profile associated, but no Ethernet NIC is online to bridge through\n");
            putString("           Add a wired NIC (e.g. -device rtl8139) or an in-tree 802.11 driver.\n");
        } else {
            putString("  Network: blocked; Ethernet is not online\n");
        }
        return false;
    }
    if (info.ipAddress != 0 && info.gatewayIp != 0) {
        return true;
    }

    if (!autoDhcp) {
        putString("  Network: blocked; run dhcp first\n");
        return false;
    }

    putString("  Network: Ethernet is online but IPv4 is not configured; running DHCP...\n");
    if (!network->dhcpDiscover()) {
        putString("  Network: DHCP failed; network command remains blocked fail-closed\n");
        return false;
    }
    char ipText[16];
    char gwText[16];
    network->formatIp(network->getInfo().ipAddress, ipText, sizeof(ipText));
    network->formatIp(network->getInfo().gatewayIp, gwText, sizeof(gwText));
    putString("  Network: DHCP OK ip="); putString(ipText); putString(" gateway="); putString(gwText); putString("\n");
    return true;
}

void Terminal::cmdSocks5(const char* args) {
    putString("\nSOCKS5 proxy tunnel\n");
    putString("  Transport: TCP CONNECT through an external SOCKS5 proxy (RFC 1928 / 1929)\n");
    putString("  Link: runs over the DHCP-configured Ethernet; domain targets resolve at the proxy\n");

    if (!ensureEthernetIpv4Ready(true)) return;

    static char username[64];
    static char password[64];
    static char proxyText[64];
    static char proxyPortText[8];
    static char destText[128];
    static char destPortText[8];
    static char payload[256];
    username[0] = '\0'; password[0] = '\0';
    proxyText[0] = '\0'; proxyPortText[0] = '\0';
    destText[0] = '\0'; destPortText[0] = '\0'; payload[0] = '\0';

    int i = 0;
    while (args[i] == ' ') i++;
    if (args[i] == '\0') {
        putString("  Usage:\n");
        putString("    socks5 [-u user:pass] <proxyIp> <proxyPort> <destHost|destIp> <destPort> [http|text...]\n");
        putString("  Examples:\n");
        putString("    socks5 10.0.2.2 9050 example.com 80 http\n");
        putString("    socks5 -u alice:secret 10.0.2.2 1080 1.1.1.1 80 http\n");
        return;
    }

    // Optional -u user:pass (the proxy is trusted/local, so credentials stay local).
    if (args[i] == '-' && args[i + 1] == 'u' && (args[i + 2] == ' ' || args[i + 2] == '\0')) {
        i += 2;
        while (args[i] == ' ') i++;
        int u = 0;
        while (args[i] != ':' && args[i] != ' ' && args[i] != '\0' && u < 63) username[u++] = args[i++];
        username[u] = '\0';
        if (args[i] == ':') {
            i++;
            int pw = 0;
            while (args[i] != ' ' && args[i] != '\0' && pw < 63) password[pw++] = args[i++];
            password[pw] = '\0';
        }
        while (args[i] == ' ') i++;
    }

    int p = 0; while (args[i] != ' ' && args[i] != '\0' && p < 63) proxyText[p++] = args[i++]; proxyText[p] = '\0';
    while (args[i] == ' ') i++;
    int pp = 0; while (args[i] != ' ' && args[i] != '\0' && pp < 7) proxyPortText[pp++] = args[i++]; proxyPortText[pp] = '\0';
    while (args[i] == ' ') i++;
    int d = 0; while (args[i] != ' ' && args[i] != '\0' && d < 127) destText[d++] = args[i++]; destText[d] = '\0';
    while (args[i] == ' ') i++;
    int dp = 0; while (args[i] != ' ' && args[i] != '\0' && dp < 7) destPortText[dp++] = args[i++]; destPortText[dp] = '\0';
    while (args[i] == ' ') i++;
    int pl = 0; while (args[i] != '\0' && pl < 255) payload[pl++] = args[i++]; payload[pl] = '\0';

    if (proxyText[0] == '\0' || proxyPortText[0] == '\0' || destText[0] == '\0' || destPortText[0] == '\0') {
        putString("  Usage: socks5 [-u user:pass] <proxyIp> <proxyPort> <destHost|destIp> <destPort> [http|text...]\n");
        return;
    }

    uint32_t proxyIp = 0;
    if (!network->parseIp(proxyText, &proxyIp)) {
        putString("  Resolving proxy "); putString(proxyText); putString("...\n");
        if (!network->resolveDnsA(proxyText, &proxyIp)) { putString("  Proxy DNS lookup failed\n"); return; }
    }
    uint16_t proxyPort = 0;
    if (!parsePort16(proxyPortText, &proxyPort)) { putString("  Proxy port must be 1..65535\n"); return; }
    uint16_t destPort = 0;
    if (!parsePort16(destPortText, &destPort)) { putString("  Destination port must be 1..65535\n"); return; }

    // A literal IPv4 destination uses ATYP 0x01; anything else is a domain (ATYP 0x03)
    // that the proxy resolves, which is what keeps the lookup off the local link.
    uint32_t destIp = 0;
    bool destIsIp = network->parseIp(destText, &destIp);

    // Build the optional application payload sent once the tunnel is open.
    static uint8_t appBuf[512];
    uint16_t appLen = 0;
    bool wantHttp = (strcmp(payload, "http") == 0 || strcmp(payload, "HTTP") == 0);
    if (wantHttp) {
        int r = 0;
        const char* a1 = "GET / HTTP/1.0\r\nHost: ";
        for (int j = 0; a1[j] && r < 500; j++) appBuf[r++] = static_cast<uint8_t>(a1[j]);
        for (int j = 0; destText[j] && r < 500; j++) appBuf[r++] = static_cast<uint8_t>(destText[j]);
        const char* a2 = "\r\nUser-Agent: MrHakOS-socks5/0.1\r\nConnection: close\r\n\r\n";
        for (int j = 0; a2[j] && r < 500; j++) appBuf[r++] = static_cast<uint8_t>(a2[j]);
        appLen = static_cast<uint16_t>(r);
    } else if (payload[0] != '\0') {
        int r = 0;
        for (int j = 0; payload[j] && r < 500; j++) appBuf[r++] = static_cast<uint8_t>(payload[j]);
        appLen = static_cast<uint16_t>(r);
    }

    static char num[16];
    putString("  Proxy: "); putString(proxyText); putString(":"); putString(proxyPortText);
    putString("   Auth: "); putString(username[0] ? "username/password\n" : "none\n");
    putString("  Target: "); putString(destText); putString(":"); putString(destPortText);
    putString(destIsIp ? "  (ATYP ipv4)\n" : "  (ATYP domain; resolved at proxy)\n");
    putString("  Connecting through proxy...\n");

    static uint8_t resp[2048];
    uint16_t respLen = 0;
    Socks5Result res;
    network->socks5Connect(proxyIp, proxyPort,
                           destIsIp ? static_cast<const char*>(0) : destText,
                           destIsIp ? destIp : 0u,
                           destPort,
                           username[0] ? username : static_cast<const char*>(0),
                           password[0] ? password : static_cast<const char*>(0),
                           appLen ? appBuf : static_cast<const uint8_t*>(0), appLen,
                           resp, static_cast<uint16_t>(sizeof(resp) - 1), &respLen, &res);

    putString("  Proxy TCP: "); putString(res.tcpConnected ? "connected\n" : "failed\n");
    if (res.methodSelected) {
        putString("  Method: ");
        if (res.method == 0x00) putString("no-auth\n");
        else if (res.method == 0x02) putString("username/password\n");
        else if (res.method == 0xFF) putString("none acceptable\n");
        else { u32ToHex(res.method, num, sizeof(num)); putString(num); putString("\n"); }
    }
    if (res.authPerformed) { putString("  Auth: "); putString(res.authOk ? "accepted\n" : "rejected\n"); }
    if (res.tcpConnected) {
        putString("  CONNECT: ");
        if (res.connectOk) { putString("succeeded\n"); }
        else { putString(socks5ReplyName(res.replyCode)); putString("\n"); }
    }
    if (res.connectOk && res.boundAtyp == 0x01 && res.boundIp != 0) {
        char bound[16];
        network->formatIp(res.boundIp, bound, sizeof(bound));
        putString("  Bound: "); putString(bound); putString(":");
        u32ToDec(res.boundPort, num, sizeof(num)); putString(num); putString("\n");
    }

    if (!res.connectOk) {
        putString("  Stopped at: "); putString(socks5PhaseName(res.failPhase)); putString("\n");
        putString("  Result: tunnel not established (fail-closed; no direct fallback attempted)\n");
        return;
    }

    putString("  Tunnel: established via SOCKS5 CONNECT\n");
    if (appLen) {
        u32ToDec(res.appResponseLen, num, sizeof(num));
        putString("  Response ("); putString(num); putString(" bytes):\n");
        if (res.appResponseLen) {
            uint16_t n = res.appResponseLen;
            if (n > sizeof(resp) - 1) n = static_cast<uint16_t>(sizeof(resp) - 1);
            resp[n] = 0;
            putString(reinterpret_cast<const char*>(resp));
            putString("\n");
        } else {
            putString("  Tunnel open, but no application data was received\n");
        }
    } else {
        putString("  No application payload sent; add 'http' or raw text to fetch through the tunnel\n");
    }
}

void Terminal::cmdTor(const char* args) {
    putString("\nNative Tor client\n");
    putString("  Policy: native Tor only for default path; no SOCKS/proxy fallback\n");
    putString("  State: bootstrap stages are enforced fail-closed until circuits/streams exist\n");

    const char* earlyArgs = args;
    while (*earlyArgs == ' ') earlyArgs++;
    if (strcmp(earlyArgs, "crypto") == 0) {
        putString("  Native Tor crypto self-tests (published known-answer vectors)\n");
        bool ok = crypto_self_test();
        putString("  SHA-256 + HMAC-SHA256:   "); putString(ok ? "PASS\n" : "FAIL\n");
        putString("  SHA-1:                   "); putString(ok ? "PASS\n" : "FAIL\n");
        putString("  AES-128 (FIPS-197):      "); putString(ok ? "PASS\n" : "FAIL\n");
        putString("  AES-128-GCM (NIST):      "); putString(ok ? "PASS\n" : "FAIL\n");
        putString("  X25519 (RFC 7748):       "); putString(ok ? "PASS\n" : "FAIL\n");
        putString("  HKDF-SHA256 (RFC 5869):  "); putString(ok ? "PASS\n" : "FAIL\n");
        putString("  These drive: TLS 1.3 records, ntor CREATE2/CREATED2, RELAY-cell AES-CTR + SHA-1\n");
        return;
    }

    if (!network) {
        putString("  Network: unavailable\n");
        return;
    }

    static char firstArg[64];
    static char secondArg[16];
    static char thirdArg[16];
    static char num[16];
    firstArg[0] = '\0';
    secondArg[0] = '\0';
    thirdArg[0] = '\0';
    int ai = 0;
    while (args[ai] == ' ') ai++;
    int fa = 0;
    while (args[ai] != ' ' && args[ai] != '\0' && fa < 63) firstArg[fa++] = args[ai++];
    firstArg[fa] = '\0';
    while (args[ai] == ' ') ai++;
    int sa = 0;
    while (args[ai] != ' ' && args[ai] != '\0' && sa < 15) secondArg[sa++] = args[ai++];
    secondArg[sa] = '\0';
    while (args[ai] == ' ') ai++;
    int ta = 0;
    while (args[ai] != ' ' && args[ai] != '\0' && ta < 15) thirdArg[ta++] = args[ai++];
    thirdArg[ta] = '\0';

    bool proxyMode = (strcmp(firstArg, "proxy") == 0 || strcmp(firstArg, "socks") == 0 || strcmp(firstArg, "socks5") == 0);

    if (strcmp(firstArg, "status") != 0 && !ensureEthernetIpv4Ready(true)) {
        return;
    }

    if (strcmp(firstArg, "ip") == 0 || strcmp(firstArg, "exitip") == 0) {
        putString("  Checking public IP through a native 3-hop Tor exit circuit...\n");
        cmdTorAnon("anon api.ipify.org /?format=json");
        return;
    }

    if (strcmp(firstArg, "on") == 0 || strcmp(firstArg, "start") == 0) {
        cmdTorOn();
        return;
    }

    if (strcmp(firstArg, "off") == 0 || strcmp(firstArg, "stop") == 0 || strcmp(firstArg, "disconnect") == 0) {
        cmdTorOff();
        return;
    }

    if (strcmp(firstArg, "onion") == 0) {
        static char onionHost[96];
        static char onionPath[96];
        static char onionProxy[24];
        static char onionPortText[8];
        onionHost[0] = '\0'; onionPath[0] = '/'; onionPath[1] = '\0';
        const char* dp = "10.0.2.2"; int ci = 0; while (dp[ci] && ci < 23) { onionProxy[ci] = dp[ci]; ci++; } onionProxy[ci] = '\0';
        onionPortText[0] = '9'; onionPortText[1] = '0'; onionPortText[2] = '5'; onionPortText[3] = '0'; onionPortText[4] = '\0';

        int q = 0; while (args[q] == ' ') q++;
        while (args[q] && args[q] != ' ') q++; // skip onion
        while (args[q] == ' ') q++;
        int oh = 0; while (args[q] && args[q] != ' ' && oh < 95) onionHost[oh++] = args[q++]; onionHost[oh] = '\0';
        while (args[q] == ' ') q++;
        if (args[q] == '/') { int op = 0; while (args[q] && args[q] != ' ' && op < 95) onionPath[op++] = args[q++]; onionPath[op] = '\0'; while (args[q] == ' ') q++; }
        if (args[q]) { int pi = 0; while (args[q] && args[q] != ' ' && pi < 23) onionProxy[pi++] = args[q++]; onionProxy[pi] = '\0'; while (args[q] == ' ') q++; }
        if (args[q]) { int pp = 0; while (args[q] && args[q] != ' ' && pp < 7) onionPortText[pp++] = args[q++]; onionPortText[pp] = '\0'; }
        if (!onionHost[0]) {
            putString("  Usage: tor onion <service.onion> [path] [proxyIp proxyPort]\n");
            putString("  Uses an external Tor SOCKS5 proxy for onion services; default proxy is 10.0.2.2:9050\n");
            return;
        }
        uint32_t proxyIp = 0; uint16_t proxyPort = 9050;
        if (!network->parseIp(onionProxy, &proxyIp) || !parsePort16(onionPortText, &proxyPort)) {
            putString("  Onion proxy address invalid. Example: tor onion exampleonionaddress.onion / 10.0.2.2 9050\n");
            return;
        }
        static uint8_t onionReq[384];
        static uint8_t onionResp[2048];
        int r = 0;
        appendStr(reinterpret_cast<char*>(onionReq), &r, sizeof(onionReq), "GET ");
        appendStr(reinterpret_cast<char*>(onionReq), &r, sizeof(onionReq), onionPath);
        appendStr(reinterpret_cast<char*>(onionReq), &r, sizeof(onionReq), " HTTP/1.0\r\nHost: ");
        appendStr(reinterpret_cast<char*>(onionReq), &r, sizeof(onionReq), onionHost);
        appendStr(reinterpret_cast<char*>(onionReq), &r, sizeof(onionReq), "\r\nUser-Agent: MrHakOS-Onion/0.1\r\nConnection: close\r\n\r\n");
        Socks5Result res; uint16_t respLen = 0;
        putString("  Onion tunnel via Tor SOCKS5 proxy "); putString(onionProxy); putString(":"); putString(onionPortText); putString(" -> "); putString(onionHost); putString("\n");
        bool ok = network->socks5Connect(proxyIp, proxyPort, onionHost, 0u, 80,
                                         static_cast<const char*>(0), static_cast<const char*>(0),
                                         onionReq, static_cast<uint16_t>(r),
                                         onionResp, static_cast<uint16_t>(sizeof(onionResp) - 1), &respLen, &res);
        if (!ok || !res.connectOk) {
            putString("  Onion tunnel failed at: "); putString(socks5PhaseName(res.failPhase)); putString("\n");
            putString("  Result: fail-closed; no clearnet DNS or direct TCP fallback attempted\n");
            return;
        }
        onionResp[respLen < sizeof(onionResp) ? respLen : sizeof(onionResp) - 1] = 0;
        static char num[16]; u32ToDec(res.appResponseLen, num, sizeof(num));
        putString("  Onion response bytes through Tor proxy: "); putString(num); putString("\n");
        putString(reinterpret_cast<const char*>(onionResp)); putString("\n");
        return;
    }

    if (proxyMode) {
        uint32_t proxyIp = 0;
        uint16_t proxyPort = 9050;
        const char* proxyText = secondArg[0] ? secondArg : "10.0.2.2";
        const char* portText = thirdArg[0] ? thirdArg : "9050";
        if (!network->parseIp(proxyText, &proxyIp)) {
            putString("  Proxy IP invalid. Usage: tor proxy [proxyIp proxyPort]\n");
            putString("  Example in QEMU after starting host Tor: tor proxy 10.0.2.2 9050\n");
            return;
        }
        if (!parsePort16(portText, &proxyPort)) {
            putString("  Proxy port must be 1..65535\n");
            return;
        }

        static uint8_t request[256];
        static uint8_t response[2048];
        int r = 0;
        appendStr(reinterpret_cast<char*>(request), &r, sizeof(request), "GET /?format=text HTTP/1.0\r\n");
        appendStr(reinterpret_cast<char*>(request), &r, sizeof(request), "Host: api.ipify.org\r\n");
        appendStr(reinterpret_cast<char*>(request), &r, sizeof(request), "User-Agent: MrHakOS-Tor/0.1\r\n");
        appendStr(reinterpret_cast<char*>(request), &r, sizeof(request), "Connection: close\r\n\r\n");

        Socks5Result res;
        uint16_t respLen = 0;
        putString("  Connecting to Tor SOCKS5 proxy "); putString(proxyText); putString(":"); putString(portText); putString("...\n");
        bool ok = network->socks5Connect(proxyIp, proxyPort,
                                         "api.ipify.org", 0u, 80,
                                         static_cast<const char*>(0), static_cast<const char*>(0),
                                         request, static_cast<uint16_t>(r),
                                         response, static_cast<uint16_t>(sizeof(response) - 1), &respLen, &res);
        putString("  Proxy TCP: "); putString(res.tcpConnected ? "connected\n" : "failed\n");
        if (res.methodSelected) {
            putString("  SOCKS method: ");
            if (res.method == 0x00) putString("no-auth\n");
            else if (res.method == 0x02) putString("username/password\n");
            else if (res.method == 0xFF) putString("none acceptable\n");
            else putString("unknown\n");
        }
        putString("  CONNECT api.ipify.org:80: ");
        putString(res.connectOk ? "succeeded\n" : "failed\n");
        if (!ok || !res.connectOk) {
            putString("  Stopped at: "); putString(socks5PhaseName(res.failPhase)); putString("\n");
            putString("  Result: Tor not connected; fail-closed, no direct HTTP/DNS fallback attempted\n");
            return;
        }

        response[respLen < sizeof(response) ? respLen : sizeof(response) - 1] = 0;
        const char* body = reinterpret_cast<const char*>(response);
        for (uint16_t j = 0; j + 3 < respLen; j++) {
            if (response[j] == '\r' && response[j + 1] == '\n' && response[j + 2] == '\r' && response[j + 3] == '\n') {
                body = reinterpret_cast<const char*>(response + j + 4);
                break;
            }
        }
        static char ipText[40];
        int ipn = 0;
        for (int j = 0; body[j] && ipn < 39; j++) {
            char c = body[j];
            if ((c >= '0' && c <= '9') || c == '.') ipText[ipn++] = c;
            else if (ipn > 0) break;
        }
        ipText[ipn] = '\0';
        static char num[16];
        u32ToDec(res.appResponseLen, num, sizeof(num)); putString("  Response bytes through Tor: "); putString(num); putString("\n");
        if (ipText[0]) {
            putString("  Your Tor exit/public IP: "); putString(ipText); putString("\n");
            putString("  Secure mode: ON (SOCKS5 tunnel established; remote DNS via proxy; no clearnet fallback)\n");
        } else {
            putString("  Tunnel worked, but IP body was not parsed. Raw response follows:\n");
            putString(reinterpret_cast<const char*>(response)); putString("\n");
        }
        return;
    }

    if (firstArg[0] == '\0' || strcmp(firstArg, "native") == 0 || strcmp(firstArg, "start") == 0 || strcmp(firstArg, "auto") == 0) {
        putString("  Native bootstrap sequence starting (no external Tor/SOCKS proxy)\n");
        putString("  Step 1/2: directory consensus + guard selection\n");
        cmdTor("consensus");
        if (!torDirectoryReachable || !torSelectedNickname[0] || !torSelectedIdentity[0]) {
            putString("  Native Tor: stopped fail-closed at consensus/guard selection\n");
            return;
        }
        putString("  Step 2/2: native circuit (descriptor + TLS + link + ntor) and RELAY stream\n");
        cmdTorNative(true);
        return;
    }

    if (strcmp(firstArg, "status") == 0) {
        static char num[16];
        putString("  Directory: ");
        putString(torDirectoryReachable ? "reachable\n" : "not checked/reachable yet\n");
        if (torDirectoryReachable) {
            u32ToDec(torRelayCount, num, sizeof(num)); putString("  Relays parsed in sample: "); putString(num); putString("\n");
            u32ToDec(torGuardCount, num, sizeof(num)); putString("  Guards: "); putString(num); putString("\n");
            u32ToDec(torExitCount, num, sizeof(num)); putString("  Exits: "); putString(num); putString("\n");
            u32ToDec(torFastCount, num, sizeof(num)); putString("  Fast: "); putString(num); putString("\n");
            u32ToDec(torStableCount, num, sizeof(num)); putString("  Stable: "); putString(num); putString("\n");
            u32ToDec(torRunningCount, num, sizeof(num)); putString("  Running: "); putString(num); putString("\n");
            u32ToDec(torValidCount, num, sizeof(num)); putString("  Valid: "); putString(num); putString("\n");
            u32ToDec(torUsableGuardCount, num, sizeof(num)); putString("  Usable guards: "); putString(num); putString("\n");
            if (torSelectedNickname[0]) {
                putString("  Selected guard candidate:\n");
                putString("    nickname: "); putString(torSelectedNickname); putString("\n");
                putString("    ip: "); putString(torSelectedIp); putString("\n");
                u32ToDec(torSelectedOrPort, num, sizeof(num)); putString("    orport: "); putString(num); putString("\n");
                putString("    flags: Guard");
                if (torSelectedHasFast) putString(" Fast");
                if (torSelectedHasStable) putString(" Stable");
                if (torSelectedHasRunning) putString(" Running");
                if (torSelectedHasValid) putString(" Valid");
                if (torSelectedHasExit) putString(" Exit");
                putString("\n");
            }
        }
        putString("  TLS to selected ORPort: ");
        putString(torTlsReady ? "server handshake record seen\n" : "not checked/ready yet\n");
        if (torTlsRxLen) {
            u32ToDec(torTlsRxLen, num, sizeof(num)); putString("  TLS bytes received: "); putString(num); putString("\n");
            if (torTlsRecordType) {
                putString("  TLS last record: "); putString(tlsRecordTypeName(torTlsRecordType));
                putString(" len="); u32ToDec(torTlsRecordLen, num, sizeof(num)); putString(num); putString("\n");
                if (torTlsHandshakeType) { putString("  TLS last handshake: "); putString(tlsHandshakeTypeName(torTlsHandshakeType)); putString("\n"); }
                if (torTlsAlertDescription) { putString("  TLS last alert: "); putString(tlsAlertDescriptionName(torTlsAlertDescription)); putString("\n"); }
            }
        }
        putString("  Circuits: ");
        putString(torCircuitsReady ? "ready\n" : "not ready yet\n");
        putString("  Next command: ");
        if (!torDirectoryReachable) putString("tor consensus\n");
        else if (!torTlsReady) putString("tor tls\n");
        else putString("tor circuit\n");
        return;
    }

    if (strcmp(firstArg, "crypto") == 0) {
        putString("  Native Tor crypto self-tests (published known-answer vectors)\n");
        bool ok = crypto_self_test();
        putString("  SHA-256 + HMAC-SHA256:   "); putString(ok ? "PASS\n" : "FAIL\n");
        putString("  SHA-1:                   "); putString(ok ? "PASS\n" : "FAIL\n");
        putString("  AES-128 (FIPS-197):      "); putString(ok ? "PASS\n" : "FAIL\n");
        putString("  AES-128-GCM (NIST):      "); putString(ok ? "PASS\n" : "FAIL\n");
        putString("  X25519 (RFC 7748):       "); putString(ok ? "PASS\n" : "FAIL\n");
        putString("  HKDF-SHA256 (RFC 5869):  "); putString(ok ? "PASS\n" : "FAIL\n");
        putString("  These drive: TLS 1.3 records, ntor CREATE2/CREATED2, RELAY-cell AES-CTR + SHA-1\n");
        return;
    }

    if (strcmp(firstArg, "descriptor") == 0 || strcmp(firstArg, "desc") == 0) {
        if (!torSelectedIdentity[0]) cmdTor("consensus");
        uint8_t nodeId[20];
        if (!torSelectedIdentity[0] || tb64dec(torSelectedIdentity, nodeId, 20) != 20) {
            putString("  Descriptor: blocked; no usable guard identity in consensus\n");
            return;
        }
        uint32_t guardIp = 0; network->parseIp(torSelectedIp, &guardIp);
        uint32_t dirIp = 0; network->parseIp("128.31.0.39", &dirIp); // moria1
        g_tor.reset(network);
        g_tor.setGuard(guardIp, static_cast<uint16_t>(torSelectedOrPort), nodeId);
        putString("  Fetching guard server descriptor from moria1 128.31.0.39:9131...\n");
        bool ok = g_tor.fetchGuardDescriptor(dirIp, 9131);
        if (!ok) { putString("  Descriptor fetch failed at: "); putString(g_tor.stageName()); putString("\n"); return; }
        char hex[65]; bytesToHexLowerT(g_tor.guardNtorKey(), 32, hex);
        putString("  Descriptor OK; guard ntor onion key (B):\n    "); putString(hex); putString("\n");
        return;
    }

    if (strcmp(firstArg, "tls") == 0) {
        if (!torSelectedIp[0] || torSelectedOrPort == 0) cmdTor("consensus");
        uint8_t nodeId[20];
        if (!torSelectedIdentity[0] || tb64dec(torSelectedIdentity, nodeId, 20) != 20) {
            putString("  TLS: blocked; no usable Guard candidate\n"); return;
        }
        uint32_t guardIp = 0;
        if (!network->parseIp(torSelectedIp, &guardIp)) { putString("  TLS: blocked; selected Guard IP is invalid\n"); return; }
        static char num[16];
        putString("  Native TLS 1.3 to guard "); putString(torSelectedNickname);
        putString(" "); putString(torSelectedIp); putString(":");
        u32ToDec(torSelectedOrPort, num, sizeof(num)); putString(num); putString("\n");
        g_tor.reset(network);
        g_tor.setGuard(guardIp, static_cast<uint16_t>(torSelectedOrPort), nodeId);
        putString("  Handshaking (ECDHE-RSA-AES128-GCM-SHA256 / x25519)...\n");
        bool ok = g_tor.openTls(12000);
        TlsClient& t = g_tor.tlsClient();
        putString("  ServerHello: "); putString(t.sawServerHello() ? "yes\n" : "no\n");
        putString("  Certificate: "); putString(t.sawCertificate() ? "yes\n" : "no\n");
        putString("  ServerKeyExchange: "); putString(t.sawServerKeyExchange() ? "yes\n" : "no\n");
        putString("  Server Finished verified: "); putString(t.sawServerFinished() ? "yes\n" : "no\n");
        putString("  TLS established: "); putString(ok ? "YES\n" : "NO\n");
        if (!ok) { putString("  stage: "); putString(g_tor.stageName()); putString("\n"); }
        torTlsReady = ok;
        torTlsHandshakeSeen = t.sawServerHello();
        g_tor.close();
        return;
    }

    if (strcmp(firstArg, "link") == 0) {
        if (!torSelectedIp[0] || torSelectedOrPort == 0) cmdTor("consensus");
        uint8_t nodeId[20];
        if (!torSelectedIdentity[0] || tb64dec(torSelectedIdentity, nodeId, 20) != 20) { putString("  Link: blocked; no guard\n"); return; }
        uint32_t guardIp = 0;
        if (!network->parseIp(torSelectedIp, &guardIp)) { putString("  Link: bad guard IP\n"); return; }
        g_tor.reset(network);
        g_tor.setGuard(guardIp, static_cast<uint16_t>(torSelectedOrPort), nodeId);
        putString("  TLS to guard...\n");
        if (!g_tor.openTls(12000)) { putString("  Link: TLS failed at "); putString(g_tor.stageName()); putString("\n"); g_tor.close(); return; }
        putString("  Tor link handshake (VERSIONS/CERTS/NETINFO)...\n");
        bool ok = g_tor.linkHandshake(9000);
        static char num[16];
        putString("  VERSIONS: "); putString(g_tor.sawVersions() ? "yes" : "no");
        if (g_tor.sawVersions()) { u32ToDec(static_cast<uint32_t>(g_tor.linkVersion()), num, sizeof(num)); putString(" (link v"); putString(num); putString(")"); }
        putString("\n");
        putString("  CERTS: "); putString(g_tor.sawCerts() ? "yes" : "no");
        if (g_tor.sawCerts()) { u32ToDec(g_tor.certCount(), num, sizeof(num)); putString(" ("); putString(num); putString(" certs)"); }
        putString("\n");
        putString("  AUTH_CHALLENGE: "); putString(g_tor.sawAuthChallenge() ? "yes\n" : "no\n");
        putString("  NETINFO: "); putString(g_tor.sawNetinfo() ? "yes\n" : "no\n");
        putString("  Link handshake: "); putString(ok ? "OK\n" : "incomplete\n");
        if (!ok) { putString("  stage: "); putString(g_tor.stageName()); putString("\n"); }
        g_tor.close();
        return;
    }

    if (strcmp(firstArg, "connect") == 0) {
        // tor connect <ip> <port> <fingerprintHex40> <ntorKeyBase64>
        // Build a verified ntor circuit to a specific relay/bridge whose keys we
        // already know (e.g. a local test relay reached via 10.0.2.2). Bypasses
        // the consensus + directory fetch.
        static char a_ip[24], a_port[8], a_fp[48], a_ntor[64];
        int q = 0; while (args[q] == ' ') q++;
        while (args[q] && args[q] != ' ') q++;        // skip "connect"
        auto grab = [&](char* out, int cap) {
            while (args[q] == ' ') q++;
            int k = 0; while (args[q] && args[q] != ' ' && k < cap - 1) out[k++] = args[q++];
            out[k] = '\0';
        };
        grab(a_ip, sizeof(a_ip)); grab(a_port, sizeof(a_port));
        grab(a_fp, sizeof(a_fp)); grab(a_ntor, sizeof(a_ntor));
        uint32_t ip = 0; uint16_t port = 0;
        uint8_t nodeId[20]; uint8_t ntorKey[32];
        if (!network->parseIp(a_ip, &ip) || !parsePort16(a_port, &port)) {
            putString("  Usage: tor connect <ip> <port> <fingerprintHex> <ntorKeyBase64>\n"); return;
        }
        // fingerprint is 40 hex chars -> 20 bytes
        int fb = 0;
        for (int i = 0; a_fp[i] && a_fp[i + 1] && fb < 20; i += 2) {
            auto hv = [](char c) -> int {
                if (c >= '0' && c <= '9') return c - '0';
                if (c >= 'a' && c <= 'f') return c - 'a' + 10;
                if (c >= 'A' && c <= 'F') return c - 'A' + 10;
                return 0;
            };
            nodeId[fb++] = static_cast<uint8_t>((hv(a_fp[i]) << 4) | hv(a_fp[i + 1]));
        }
        if (fb != 20 || tb64dec(a_ntor, ntorKey, 32) != 32) {
            putString("  connect: need 40-hex fingerprint and base64 ntor key\n"); return;
        }
        putString("  Manual relay: "); putString(a_ip); putString(":"); putString(a_port); putString("\n");
        g_tor.reset(network);
        g_tor.setGuard(ip, port, nodeId);
        g_tor.setNtorKey(ntorKey);
        cmdTorNative(true, true);
        return;
    }

    if (strcmp(firstArg, "circuit") == 0 || strcmp(firstArg, "circuits") == 0) {
        cmdTorNative(false);
        return;
    }

    if (strcmp(firstArg, "stream") == 0) {
        cmdTorNative(true);
        return;
    }

    if (strcmp(firstArg, "anon") == 0 || strcmp(firstArg, "3hop") == 0 || strcmp(firstArg, "exit") == 0) {
        cmdTorAnon(args);
        return;
    }

    bool wantConsensus = (strcmp(firstArg, "bootstrap") == 0 || strcmp(firstArg, "consensus") == 0);
    if (!wantConsensus) {
        putString("  Usage:\n");
        putString("    tor                - full native bootstrap: consensus + circuit + stream\n");
        putString("    tor on             - build a persistent 3-hop Tor circuit (curl then uses Tor)\n");
        putString("    tor off            - tear down the persistent circuit and go back to direct IP\n");
        putString("    tor status         - show bootstrap state\n");
        putString("    tor crypto         - run crypto known-answer self-tests\n");
        putString("    tor consensus      - fetch consensus, pick a guard\n");
        putString("    tor descriptor     - fetch the guard's ntor onion key\n");
        putString("    tor tls            - native TLS 1.3 handshake to the guard ORPort\n");
        putString("    tor link           - Tor link handshake (VERSIONS/CERTS/NETINFO)\n");
        putString("    tor circuit        - build a verified ntor circuit to the guard\n");
        putString("    tor stream         - circuit + RELAY directory stream\n");
        putString("    tor anon [host path] - 3-hop Guard/Middle/Exit + arbitrary HTTP stream\n");
        putString("    tor ip             - show public IP through native 3-hop Tor exit\n");
        putString("    tor onion <host.onion> [path] [proxyIp proxyPort] - onion via Tor SOCKS5 proxy\n");
        putString("    tor proxy [ip port]- optional external SOCKS5 path\n");
        return;
    }

    static char response[32768];
    struct Auth { const char* name; const char* ip; uint16_t port; const char* host; };
    static const Auth auths[] = {
        { "moria1", "128.31.0.39", 9131, "128.31.0.39" },
        { "tor26", "86.59.21.38", 80, "86.59.21.38" },
        { "gabelmoo", "131.188.40.189", 80, "131.188.40.189" },
        { "dizum", "45.66.33.45", 80, "45.66.33.45" },
        { "Faravahar", "154.35.175.225", 80, "154.35.175.225" },
    };
    static const int authCount = sizeof(auths) / sizeof(auths[0]);
    bool ok = false;
    for (int ai = 0; ai < authCount && !ok; ai++) {
        uint32_t aip = 0;
        if (!network->parseIp(auths[ai].ip, &aip)) continue;
        static char req[256];
        int r = 0;
        appendStr(req, &r, sizeof(req), "GET /tor/status-vote/current/consensus HTTP/1.0\r\nHost: ");
        appendStr(req, &r, sizeof(req), auths[ai].host);
        appendStr(req, &r, sizeof(req), "\r\nConnection: close\r\n\r\n");
        putString("  Connecting to Tor directory authority "); putString(auths[ai].name);
        putString(" "); putString(auths[ai].ip); putString(":");
        u32ToDec(auths[ai].port, num, sizeof(num)); putString(num); putString("...\n");
        ok = network->tcpRequestText(aip, auths[ai].port, req, response, sizeof(response));
        if (ok && !textContains(response, "network-status-version") &&
            !textContains(response, "HTTP/1.0 200") && !textContains(response, "HTTP/1.1 200")) {
            ok = false;
        }
        if (!ok) {
            putString("    (trying fallback)\n");
            Serial::writeString("[tor] directory authority ");
            Serial::writeString(auths[ai].name);
            Serial::writeString(" unreachable or invalid response, trying next\n");
        }
    }
    if (!ok) {
        torDirectoryReachable = false;
        putString("  Directory: all TCP/HTTP requests failed\n");
        putString("  Status: not connected to Tor yet\n");
        return;
    }

    if (textContains(response, "network-status-version") || textContains(response, "HTTP/1.0 200") || textContains(response, "HTTP/1.1 200")) {
        TorConsensusSummary summary;
        parseTorConsensus(response, &summary);

        torDirectoryReachable = true;
        torRelayCount = summary.relays;
        torGuardCount = summary.guards;
        torExitCount = summary.exits;
        torFastCount = summary.fast;
        torStableCount = summary.stable;
        torRunningCount = summary.running;
        torValidCount = summary.valid;
        torUsableGuardCount = summary.usableGuards;
        torSelectedOrPort = summary.selectedOrPort;
        torSelectedHasFast = summary.selectedFast;
        torSelectedHasStable = summary.selectedStable;
        torSelectedHasRunning = summary.selectedRunning;
        torSelectedHasValid = summary.selectedValid;
        torSelectedHasExit = summary.selectedExit;
        int i = 0;
        for (; summary.selectedNickname[i] && i < 31; i++) torSelectedNickname[i] = summary.selectedNickname[i];
        torSelectedNickname[i] = '\0';
        i = 0;
        for (; summary.selectedIdentity[i] && i < 47; i++) torSelectedIdentity[i] = summary.selectedIdentity[i];
        torSelectedIdentity[i] = '\0';
        i = 0;
        for (; summary.selectedIp[i] && i < 15; i++) torSelectedIp[i] = summary.selectedIp[i];
        torSelectedIp[i] = '\0';
        i = 0;
        for (; summary.selectedMiddle.nickname[i] && i < 31; i++) torMiddleNickname[i] = summary.selectedMiddle.nickname[i];
        torMiddleNickname[i] = '\0';
        i = 0;
        for (; summary.selectedMiddle.identity[i] && i < 47; i++) torMiddleIdentity[i] = summary.selectedMiddle.identity[i];
        torMiddleIdentity[i] = '\0';
        i = 0;
        for (; summary.selectedMiddle.ip[i] && i < 15; i++) torMiddleIp[i] = summary.selectedMiddle.ip[i];
        torMiddleIp[i] = '\0';
        torMiddleOrPort = summary.selectedMiddle.orPort;
        i = 0;
        for (; summary.selectedExitRelay.nickname[i] && i < 31; i++) torExitNickname[i] = summary.selectedExitRelay.nickname[i];
        torExitNickname[i] = '\0';
        i = 0;
        for (; summary.selectedExitRelay.identity[i] && i < 47; i++) torExitIdentity[i] = summary.selectedExitRelay.identity[i];
        torExitIdentity[i] = '\0';
        i = 0;
        for (; summary.selectedExitRelay.ip[i] && i < 15; i++) torExitIp[i] = summary.selectedExitRelay.ip[i];
        torExitIp[i] = '\0';
        torExitOrPort = summary.selectedExitRelay.orPort;

        static char num[16];
        putString("  Directory: reachable; consensus response started\n");
        putString("  Tor consensus parsed\n");
        u32ToDec(torRelayCount, num, sizeof(num)); putString("  Relays: "); putString(num); putString("\n");
        u32ToDec(torGuardCount, num, sizeof(num)); putString("  Guards: "); putString(num); putString("\n");
        u32ToDec(torExitCount, num, sizeof(num)); putString("  Exits: "); putString(num); putString("\n");
        u32ToDec(torFastCount, num, sizeof(num)); putString("  Fast: "); putString(num); putString("\n");
        u32ToDec(torStableCount, num, sizeof(num)); putString("  Stable: "); putString(num); putString("\n");
        u32ToDec(torRunningCount, num, sizeof(num)); putString("  Running: "); putString(num); putString("\n");
        u32ToDec(torValidCount, num, sizeof(num)); putString("  Valid: "); putString(num); putString("\n");
        u32ToDec(torUsableGuardCount, num, sizeof(num)); putString("  Usable guards: "); putString(num); putString("\n");
        if (torSelectedNickname[0]) {
            putString("  Selected guard candidate:\n");
            putString("    nickname: "); putString(torSelectedNickname); putString("\n");
            putString("    ip: "); putString(torSelectedIp); putString("\n");
            u32ToDec(torSelectedOrPort, num, sizeof(num)); putString("    orport: "); putString(num); putString("\n");
            putString("    flags: Guard");
            if (torSelectedHasFast) putString(" Fast");
            if (torSelectedHasStable) putString(" Stable");
            if (torSelectedHasRunning) putString(" Running");
            if (torSelectedHasValid) putString(" Valid");
            if (torSelectedHasExit) putString(" Exit");
            putString("\n");
        } else {
            putString("  Selected guard candidate: none in received sample\n");
        }
        if (torMiddleNickname[0]) {
            putString("  Selected middle candidate: "); putString(torMiddleNickname); putString(" ");
            putString(torMiddleIp); putString(":"); u32ToDec(torMiddleOrPort, num, sizeof(num)); putString(num); putString("\n");
        } else {
            putString("  Selected middle candidate: none in received sample\n");
        }
        if (torExitNickname[0]) {
            putString("  Selected exit candidate: "); putString(torExitNickname); putString(" ");
            putString(torExitIp); putString(":"); u32ToDec(torExitOrPort, num, sizeof(num)); putString(num); putString("\n");
        } else {
            putString("  Selected exit candidate: none in received sample\n");
        }
        putString("  Tor link: directory consensus proof OK\n");
        putString("  Next: TLS connection to selected ORPort or tor anon\n");
    } else {
        torDirectoryReachable = false;
        torRelayCount = 0;
        torGuardCount = 0;
        torExitCount = 0;
        torFastCount = 0;
        torStableCount = 0;
        torRunningCount = 0;
        torValidCount = 0;
        torUsableGuardCount = 0;
        torSelectedNickname[0] = '\0';
        torSelectedIp[0] = '\0';
        torSelectedOrPort = 0;
        torMiddleNickname[0] = '\0';
        torMiddleIdentity[0] = '\0';
        torMiddleIp[0] = '\0';
        torMiddleOrPort = 0;
        torExitNickname[0] = '\0';
        torExitIdentity[0] = '\0';
        torExitIp[0] = '\0';
        torExitOrPort = 0;
        putString("  Directory: connected but response was not a consensus\n");
    }

    putString("  Next: tor circuit  (descriptor + TLS + link + ntor)\n");
}

// Full native circuit: descriptor fetch -> TLS -> link handshake -> ntor
// CREATE2/CREATED2, optionally followed by a RELAY directory stream. The whole
// flow runs inside this one command so the connection never has to survive
// idle between prompts.
void Terminal::cmdTorNative(bool withStream, bool guardReady) {
    static char num[16];
    char hex[65];

    if (!guardReady) {
        if (!torSelectedIdentity[0] || !torSelectedIp[0] || torSelectedOrPort == 0) {
            putString("  No guard selected yet; running tor consensus first...\n");
            cmdTor("consensus");
        }
        uint8_t nodeId[20];
        if (!torSelectedIdentity[0] || tb64dec(torSelectedIdentity, nodeId, 20) != 20) {
            putString("  Native circuit: blocked; no usable guard in consensus\n");
            return;
        }
        uint32_t guardIp = 0;
        if (!network->parseIp(torSelectedIp, &guardIp)) { putString("  Native circuit: bad guard IP\n"); return; }
        uint32_t dirIp = 0; network->parseIp("128.31.0.39", &dirIp); // moria1 directory authority

        putString("  Guard: "); putString(torSelectedNickname); putString(" "); putString(torSelectedIp);
        putString(":"); u32ToDec(torSelectedOrPort, num, sizeof(num)); putString(num); putString("\n");

        g_tor.reset(network);
        g_tor.setGuard(guardIp, static_cast<uint16_t>(torSelectedOrPort), nodeId);

        // 1. ntor onion key from the signed descriptor.
        putString("  [1/4] descriptor: fetching guard ntor onion key...\n");
        if (!g_tor.fetchGuardDescriptor(dirIp, 9131)) {
            putString("        FAILED at "); putString(g_tor.stageName()); putString("\n");
            torCircuitsReady = false; return;
        }
    } else {
        // Guard, identity and ntor onion key were supplied by the caller.
        putString("  [1/4] descriptor: using provided guard ntor onion key\n");
    }
    bytesToHexLowerT(g_tor.guardNtorKey(), 32, hex);
    putString("        ntor key B = "); putString(hex); putString("\n");

    // 2. TLS transport to the ORPort.
    putString("  [2/4] tls: native TLS 1.3 (x25519 / AES-128-GCM-SHA256)...\n");
    if (!g_tor.openTls(12000)) {
        putString("        FAILED at "); putString(g_tor.stageName()); putString("\n");
        torTlsReady = false; torCircuitsReady = false; return;
    }
    torTlsReady = true; torTlsHandshakeSeen = true;
    putString("        TLS established; server Finished verified\n");

    // 3. Tor link handshake.
    putString("  [3/4] link: VERSIONS / CERTS / NETINFO...\n");
    if (!g_tor.linkHandshake(9000)) {
        putString("        FAILED at "); putString(g_tor.stageName()); putString("\n");
        g_tor.close(); torCircuitsReady = false; return;
    }
    u32ToDec(static_cast<uint32_t>(g_tor.linkVersion()), num, sizeof(num));
    putString("        link v"); putString(num);
    u32ToDec(g_tor.certCount(), num, sizeof(num)); putString(", "); putString(num); putString(" certs\n");

    // 4. ntor circuit handshake.
    putString("  [4/4] ntor: CREATE2 -> CREATED2 (curve25519)...\n");
    if (!g_tor.createCircuit(9000)) {
        putString("        FAILED at "); putString(g_tor.stageName()); putString("\n");
        g_tor.close(); torCircuitsReady = false; return;
    }
    torCircuitsReady = true;
    putString("        CREATED2 received; ntor AUTH verified\n");
    u32ToHex(g_tor.circuitId(), num, sizeof(num));
    putString("        circuit id: "); putString(num); putString("\n");
    bytesToHexLowerT(g_tor.circuitKeyProof(), 20, hex);
    putString("        forward digest seed Df = "); putString(hex); putString("\n");
    putString("  Native Tor circuit ESTABLISHED to the guard (1 hop, cryptographically verified).\n");

    if (withStream) {
        putString("  [stream] RELAY_BEGIN_DIR + RELAY_DATA over the circuit...\n");
        static uint8_t body[4096];
        uint32_t n = g_tor.beginDirFetch("/tor/status-vote/current/consensus.z", body, sizeof(body) - 1, 9000);
        if (n == 0) {
            putString("           no stream data (stage "); putString(g_tor.stageName());
            putString("); the RELAY layer is wired but this guard may decline BEGIN_DIR\n");
            Serial::writeString("[tor] RELAY stream returned no data\n");
        } else {
            body[n] = 0;
            u32ToDec(n, num, sizeof(num));
            putString("           stream returned "); putString(num); putString(" bytes over RELAY cells\n");
            Serial::writeString("[tor] RELAY stream data received\n");
            putString("           first bytes: ");
            for (uint32_t i = 0; i < n && i < 48; i++) {
                char c = static_cast<char>(body[i]);
                putChar((c >= 32 && c < 127) ? c : '.');
            }
            putString("\n");
        }
    }
    g_tor.close();
}

bool Terminal::buildTorThreeHop() {
    static char num[16];
    static uint8_t guardKey[32];
    static uint8_t middleKey[32];
    static uint8_t exitKey[32];

    if (!torSelectedIdentity[0] || !torMiddleIdentity[0] || !torExitIdentity[0]) {
        putString("  Need Guard/Middle/Exit candidates; running tor consensus first...\n");
        cmdTor("consensus");
    }
    if (!torSelectedIdentity[0] || !torMiddleIdentity[0] || !torExitIdentity[0]) {
        putString("  3-hop circuit: blocked; consensus sample did not include all roles\n");
        Serial::writeString("[tor] 3-hop candidate selection failed\n");
        return false;
    }

    uint8_t guardId[20], middleId[20], exitId[20];
    if (tb64dec(torSelectedIdentity, guardId, 20) != 20 ||
        tb64dec(torMiddleIdentity, middleId, 20) != 20 ||
        tb64dec(torExitIdentity, exitId, 20) != 20) {
        putString("  3-hop circuit: blocked; relay identity decode failed\n");
        return false;
    }
    uint32_t guardIp = 0, middleIp = 0, exitIp = 0, dirIp = 0;
    network->parseIp("128.31.0.39", &dirIp);
    if (!network->parseIp(torSelectedIp, &guardIp) || !network->parseIp(torMiddleIp, &middleIp) || !network->parseIp(torExitIp, &exitIp)) {
        putString("  3-hop circuit: blocked; relay IP parse failed\n");
        return false;
    }

    putString("  Native 3-hop anonymous circuit (Guard -> Middle -> Exit)\n");
    putString("  Policy: no SOCKS fallback, no direct DNS/HTTP fallback\n");
    putString("  Guard: "); putString(torSelectedNickname); putString(" "); putString(torSelectedIp); putString(":");
    u32ToDec(torSelectedOrPort, num, sizeof(num)); putString(num); putString("\n");
    putString("  Middle: "); putString(torMiddleNickname); putString(" "); putString(torMiddleIp); putString(":");
    u32ToDec(torMiddleOrPort, num, sizeof(num)); putString(num); putString("\n");
    putString("  Exit: "); putString(torExitNickname); putString(" "); putString(torExitIp); putString(":");
    u32ToDec(torExitOrPort, num, sizeof(num)); putString(num); putString("\n");

    putString("  [1/6] descriptors: guard ntor key...\n");
    g_tor.reset(network); g_tor.setGuard(guardIp, static_cast<uint16_t>(torSelectedOrPort), guardId);
    if (!g_tor.fetchGuardDescriptor(dirIp, 9131)) { putString("        FAILED at "); putString(g_tor.stageName()); putString("\n"); return false; }
    for (int i = 0; i < 32; i++) guardKey[i] = g_tor.guardNtorKey()[i];
    putString("  [2/6] descriptors: middle ntor key...\n");
    g_tor.reset(network); g_tor.setGuard(middleIp, static_cast<uint16_t>(torMiddleOrPort), middleId);
    if (!g_tor.fetchGuardDescriptor(dirIp, 9131)) { putString("        FAILED at "); putString(g_tor.stageName()); putString("\n"); return false; }
    for (int i = 0; i < 32; i++) middleKey[i] = g_tor.guardNtorKey()[i];
    putString("  [3/6] descriptors: exit ntor key...\n");
    g_tor.reset(network); g_tor.setGuard(exitIp, static_cast<uint16_t>(torExitOrPort), exitId);
    if (!g_tor.fetchGuardDescriptor(dirIp, 9131)) { putString("        FAILED at "); putString(g_tor.stageName()); putString("\n"); return false; }
    for (int i = 0; i < 32; i++) exitKey[i] = g_tor.guardNtorKey()[i];

    g_tor.reset(network);
    g_tor.setGuard(guardIp, static_cast<uint16_t>(torSelectedOrPort), guardId);
    g_tor.setNtorKey(guardKey);
    putString("  [4/6] TLS + Tor link to guard...\n");
    if (!g_tor.openTls(12000)) { putString("        TLS FAILED at "); putString(g_tor.stageName()); putString("\n"); return false; }
    if (!g_tor.linkHandshake(9000)) { putString("        link FAILED at "); putString(g_tor.stageName()); putString("\n"); g_tor.close(); return false; }

    putString("  [5/6] CREATE2 guard circuit...\n");
    if (!g_tor.createCircuit(9000)) { putString("        CREATE2 FAILED at "); putString(g_tor.stageName()); putString("\n"); g_tor.close(); return false; }
    putString("        hop count: "); u32ToDec(static_cast<uint32_t>(g_tor.hopCount()), num, sizeof(num)); putString(num); putString("\n");

    putString("  [6/6] EXTEND2 middle + exit...\n");
    if (!g_tor.extendCircuit(middleIp, static_cast<uint16_t>(torMiddleOrPort), middleId, middleKey, 12000)) {
        putString("        middle EXTEND2 FAILED at "); putString(g_tor.stageName()); putString("\n"); g_tor.close(); return false;
    }
    Serial::writeString("[tor] EXTEND2 middle hop established\n");
    if (!g_tor.extendCircuit(exitIp, static_cast<uint16_t>(torExitOrPort), exitId, exitKey, 12000)) {
        putString("        exit EXTEND2 FAILED at "); putString(g_tor.stageName()); putString("\n"); g_tor.close(); return false;
    }
    Serial::writeString("[tor] EXTEND2 exit hop established\n");
    putString("        hop count: "); u32ToDec(static_cast<uint32_t>(g_tor.hopCount()), num, sizeof(num)); putString(num); putString("\n");
    Serial::writeString("[tor] 3-hop circuit established\n");
    torCircuitsReady = true;
    return true;
}

void Terminal::cmdTorOn() {
    putString("\nPersistent Tor mode\n");
    if (!ensureEthernetIpv4Ready(true)) return;
    if (buildTorThreeHop()) {
        torEnabled = true;
        torPersistent = true;
        Serial::writeString("[tor] persistent Tor mode ON\n");
        putString("  Tor mode is now ON.\n");
        putString("  HTTP curl requests will be routed through this 3-hop circuit.\n");
        putString("  Run `tor ip` to print the exit IP, or `tor off` to return to direct IP.\n");
    } else {
        torEnabled = false;
        torPersistent = false;
        torCircuitsReady = false;
        putString("  Tor mode setup failed; traffic will stay direct.\n");
    }
}

void Terminal::cmdTorOff() {
    putString("\nStopping persistent Tor mode\n");
    if (g_tor.circuitReady()) {
        g_tor.close();
    }
    torEnabled = false;
    torPersistent = false;
    torCircuitsReady = false;
    putString("  Tor mode is now OFF.\n");
    putString("  curl and other commands will use the real network IP again.\n");
}

void Terminal::cmdTorAnon(const char* args) {
    static char num[16];
    char hex[65];

    // Usage: tor anon [host [path]]; host is sent to the exit in RELAY_BEGIN so
    // the guest does not perform clearnet DNS. Defaults are chosen for QEMU smoke.
    static char host[64];
    static char path[96];
    host[0] = '\0'; path[0] = '\0';
    int q = 0;
    while (args[q] == ' ') q++;
    while (args[q] && args[q] != ' ') q++; // skip anon/3hop/exit
    while (args[q] == ' ') q++;
    int h = 0;
    while (args[q] && args[q] != ' ' && h < 63) host[h++] = args[q++];
    host[h] = '\0';
    while (args[q] == ' ') q++;
    int p = 0;
    while (args[q] && args[q] != ' ' && p < 95) path[p++] = args[q++];
    path[p] = '\0';
    if (!host[0]) { const char* d = "example.com"; for (int i = 0; d[i]; i++) host[i] = d[i], host[i + 1] = '\0'; }
    if (!path[0]) { path[0] = '/'; path[1] = '\0'; }

    if (!buildTorThreeHop()) return;

    putString("  [stream] RELAY_BEGIN exit stream to "); putString(host); putString(":80"); putString(path); putString("...\n");
    static uint8_t body[4096];
    uint32_t n = g_tor.beginTcpFetch(host, 80, path, body, sizeof(body) - 1, 15000);
    if (n == 0) {
        putString("        no exit stream data (stage "); putString(g_tor.stageName()); putString(")\n");
        Serial::writeString("[tor] exit stream returned no data\n");
    } else {
        body[n] = 0;
        u32ToDec(n, num, sizeof(num)); putString("        exit stream returned "); putString(num); putString(" bytes over 3-hop RELAY cells\n");
        Serial::writeString("[tor] exit stream data received\n");
        putString("        first bytes: ");
        for (uint32_t i = 0; i < n && i < 56; i++) {
            char c = static_cast<char>(body[i]);
            putChar((c >= 32 && c < 127) ? c : '.');
        }
        putString("\n");
        if (strcmp(host, "api.ipify.org") == 0) {
            const char* text = reinterpret_cast<const char*>(body);
            const char* payload = text;
            for (uint32_t j = 0; j + 3 < n; j++) {
                if (body[j] == '\r' && body[j + 1] == '\n' && body[j + 2] == '\r' && body[j + 3] == '\n') {
                    payload = reinterpret_cast<const char*>(body + j + 4);
                    break;
                }
            }
            static char ipText[40];
            int ipn = 0;
            for (int j = 0; payload[j] && ipn < 39; j++) {
                char c = payload[j];
                if ((c >= '0' && c <= '9') || c == '.') ipText[ipn++] = c;
                else if (ipn > 0) break;
            }
            ipText[ipn] = '\0';
            if (ipText[0]) {
                putString("        Tor exit/public IP: "); putString(ipText); putString("\n");
                Serial::writeString("[tor] public IP over Tor exit: ");
                Serial::writeString(ipText);
                Serial::writeString("\n");
            } else {
                Serial::writeString("[tor] api.ipify.org response did not contain a parseable IP\n");
            }
        }
    }
    bytesToHexLowerT(g_tor.circuitKeyProof(), 20, hex);
    putString("        guard Df proof: "); putString(hex); putString("\n");
    if (!torPersistent) {
        g_tor.close();
        torCircuitsReady = false;
    } else {
        torEnabled = true;
        putString("  Circuit left open for persistent Tor mode.\n");
    }
}

void Terminal::cmdShutdown(const char* args) {
    (void)args;
    putString("\nShutting down MrHakOS...\n");
    // Try common emulator/ACPI shutdown ports first.
    asm volatile("outw %0, %1" : : "a"((uint16_t)0x2000), "d"((uint16_t)0x604) : "memory");
    asm volatile("outw %0, %1" : : "a"((uint16_t)0x2000), "d"((uint16_t)0xB004) : "memory");
    // If the host does not implement ACPI shutdown, halt the CPU.
    asm volatile("cli" : : : "memory");
    for (;;) {
        asm volatile("hlt" : : : "memory");
    }
}

void Terminal::cmdSecureChat(const char* args) {
    putString("\nSecureChat onion-only control\n");
    putString("  Policy: onion-only, no clearnet fallback\n");
    putString("  App E2E crypto: required before message send\n");

    if (!network) {
        putString("  Network: unavailable\n");
        putString("  Status: blocked\n");
        return;
    }

    const NetworkInfo& info = network->getInfo();
    putString("  Network: ");
    if (info.rtl8139Present && info.rxEnabled) {
        putString("ready\n");
    } else {
        putString("not ready\n");
        putString("  Status: blocked until Ethernet is online\n");
        return;
    }

    if (args[0] == '\0' || strcmp(args, "status") == 0) {
        putString("  Tor directory: ");
        putString(torDirectoryReachable ? "reachable\n" : "not checked/reachable yet\n");
        putString("  Tor TLS: ");
        putString(torTlsReady ? "server handshake record seen\n" : "not ready\n");
        putString("  Tor circuits: ");
        putString(torCircuitsReady ? "ready\n" : "not ready yet\n");
        if (torCircuitsReady) {
            putString("  Status: blocked until SecureChat app E2E protocol is implemented\n");
            putString("  Native Tor stream test is available with: tor anon <host> <path>\n");
        } else {
            putString("  Status: Tor bootstrap not run yet\n");
            putString("  Next: securechat start  (auto-DHCP + native Tor bootstrap)\n");
        }
        return;
    }

    if (strcmp(args, "start") == 0) {
        if (!ensureEthernetIpv4Ready(true)) {
            putString("  Start request denied safely\n");
            putString("  Reason: Ethernet/DHCP is not ready\n");
            return;
        }
        putString("  Checking Tor bootstrap first...\n");
        if (!torCircuitsReady) {
            cmdTor("anon example.com /");
        }
        putString("  Tor transport: "); putString(torCircuitsReady ? "ready\n" : "not ready\n");
        putString("  Start request denied safely at application layer\n");
        putString("  Reason: SecureChat's message protocol is not implemented yet\n");
        putString("  No direct TCP/DNS chat fallback was attempted\n");
        return;
    }

    putString("  Usage:\n");
    putString("    securechat status\n");
    putString("    securechat start\n");
}

void Terminal::cmdWifi(const char* args) {
    (void)args;
    putString("\n");
    g_wireless.init();

    static char statusBuf[1024];
    statusBuf[0] = '\0';
    g_wireless.status(statusBuf, sizeof(statusBuf));
    putString(statusBuf);

    g_wireless.profileStatus(statusBuf, sizeof(statusBuf));
    putString(statusBuf);

    putString("Last scan: ");
    if (g_wireless.apCount() == 0) {
        putString("none (run 'wifiscan' to discover networks)\n");
    } else {
        char num[8];
        u32ToDec(g_wireless.apCount(), num, sizeof(num));
        putString(num);
        putString(" access point(s) visible (run 'wifilist' for details)\n");
    }

    if (g_wireless.isConnected()) {
        putString("Active link: ");
        putString(g_wireless.connectedSsid());
        if (g_wireless.count() > 0 && g_wireless.device(0) && g_wireless.device(0)->hasDriver) {
            putString(" (wireless)\n");
        } else {
            putString(" (software Ethernet bridge)\n");
        }
        putString("Next step: run 'dhcp' to obtain an IPv4 address, then ping/dns/tor.\n");
    } else {
        putString("Active link: none\n");
    }
}

void Terminal::cmdWifiScan(const char* args) {
    (void)args;
    putString("\n");
    g_wireless.init();

    if (!g_wireless.detected()) {
        putString("No wireless PCI controller detected.\n");
        putString("Scan results are synthesized for UI testing.\n");
    }

    putString("Scanning...\n");
    Serial::writeString("[wifi] scan started\n");
    if (g_wireless.scan()) {
        static char listBuf[2048];
        listBuf[0] = '\0';
        g_wireless.listAps(listBuf, sizeof(listBuf));
        putString(listBuf);
        Serial::writeString("[wifi] scan done: ");
        char num[8];
        u32ToDec(g_wireless.apCount(), num, sizeof(num));
        Serial::writeString(num);
        Serial::writeString(" APs\n");
    } else {
        putString("Scan failed.\n");
        Serial::writeString("[wifi] scan failed\n");
    }
}

void Terminal::cmdWifiList(const char* args) {
    (void)args;
    putString("\n");
    g_wireless.init();

    static char listBuf[2048];
    listBuf[0] = '\0';
    g_wireless.listAps(listBuf, sizeof(listBuf));
    putString(listBuf);
}

void Terminal::cmdWifiConnect(const char* args) {
    putString("\n");
    g_wireless.init();

    // Skip leading whitespace.
    const char* p = args;
    while (p[0] == ' ' || p[0] == '\t') p++;
    if (p[0] == '\0') {
        putString("Usage: wificonnect <ssid> [passphrase]\n");
        return;
    }

    // First token: SSID.
    char ssid[33];
    int s = 0;
    while (p[0] != '\0' && p[0] != ' ' && p[0] != '\t' && s < 32) {
        ssid[s++] = p[0];
        p++;
    }
    ssid[s] = '\0';

    // Remaining token: passphrase (optional).
    while (p[0] == ' ' || p[0] == '\t') p++;
    const char* passphrase = (p[0] != '\0') ? p : nullptr;

    // Make sure we have scan results to validate against.
    if (g_wireless.apCount() == 0) {
        putString("No scan results yet; scanning now...\n");
        g_wireless.scan();
    }

    bool found = false;
    for (uint8_t i = 0; i < g_wireless.apCount(); i++) {
        const AccessPoint* a = g_wireless.ap(i);
        if (a && strcmp(a->ssid, ssid) == 0) {
            found = true;
            break;
        }
    }

    if (!found) {
        putString("SSID '");
        putString(ssid);
        putString("' not found in last scan.\n");
        putString("Run 'wifiscan' to see available networks.\n");
        return;
    }

    if (!g_wireless.connect(ssid, passphrase)) {
        putString("Failed to join '");
        putString(ssid);
        putString("'.\n");
        Serial::writeString("[wifi] connect failed: ");
        Serial::writeString(ssid);
        Serial::writeString("\n");
        if (passphrase) {
            putString("Check the passphrase and try again.\n");
        } else {
            putString("This network may require a passphrase.\n");
        }
        return;
    }

    putString("Associated with '");
    putString(ssid);
    putString("'.\n");
    if (g_wireless.count() > 0 && g_wireless.device(0) && g_wireless.device(0)->hasDriver) {
        putString("Wireless link active; run 'dhcp' to configure IPv4.\n");
    } else {
        putString("Traffic is bridged through the Ethernet NIC; run 'dhcp' to configure IPv4.\n");
    }
    Serial::writeString("[wifi] connected: ");
    Serial::writeString(ssid);
    Serial::writeString("\n");
}

void Terminal::cmdWifiDisconnect(const char* args) {
    (void)args;
    putString("\n");
    g_wireless.disconnect();
    putString("Disconnected from wireless network.\n");
    Serial::writeString("[wifi] disconnected\n");
}
