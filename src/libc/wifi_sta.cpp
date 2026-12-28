#include <wifi_sta.hpp>
#include <crypto.hpp>
#include <interrupts.hpp>
#include <string.hpp>

enum : uint8_t { ASSOC_REQ = 0x00, ASSOC_RESP = 0x10, PROBE_REQ = 0x40, PROBE_RESP = 0x50, BEACON = 0x80, DISASSOC = 0xA0, AUTH = 0xB0, DEAUTH = 0xC0 };
enum : uint16_t { KEY_PAIRWISE = 1 << 3, KEY_ACK = 1 << 7, KEY_MIC = 1 << 8, KEY_SECURE = 1 << 9, KEY_ERROR = 1 << 10, KEY_REQUEST = 1 << 11, KEY_ENCRYPTED = 1 << 12 };

static const uint8_t BROADCAST[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
// What we ask for: version 1, group and pairwise CCMP, a pre-shared key.
static const uint8_t RSN[22] = {48, 20, 1, 0, 0, 0x0F, 0xAC, 4, 1, 0, 0, 0x0F, 0xAC, 4, 1, 0, 0, 0x0F, 0xAC, 2, 0, 0};

static uint16_t le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }
static uint16_t be16(const uint8_t* p) { return static_cast<uint16_t>(p[0] << 8 | p[1]); }
static void put16be(uint8_t* p, uint16_t v) { p[0] = static_cast<uint8_t>(v >> 8); p[1] = static_cast<uint8_t>(v); }

// ---------------------------------------------------------------------------
// Beacons
// ---------------------------------------------------------------------------
static bool suite(const uint8_t* p, uint8_t type) { return p[0] == 0 && p[1] == 0x0F && p[2] == 0xAC && p[3] == type; }

// Sets the security, and the reason if this station cannot join.
static void readRsn(const uint8_t* p, uint8_t n, AccessPoint& ap) {
    ap.security = SEC_WPA2;
    ap.refuse = "its security settings are not understood";
    if (n < 8 || le16(p) != 1) return;
    bool groupOk = suite(p + 2, 4), ccmp = false, psk = false, sae = false;
    uint32_t at = 6, count = le16(p + at);
    at += 2;
    if (at + count * 4 + 2 > n) return;
    for (; count; count--, at += 4) ccmp |= suite(p + at, 4);
    count = le16(p + at);
    at += 2;
    if (at + count * 4 > n) return;
    for (; count; count--, at += 4) { psk |= suite(p + at, 2); sae |= suite(p + at, 8); }
    bool protectedOnly = at + 2 <= n && (p[at] & 0x40);
    if (sae && !psk) ap.security = SEC_WPA3;
    ap.refuse = !psk ? (sae ? "it only accepts WPA3" : "it wants a company login, not a passphrase")
              : protectedOnly ? "it demands protected management frames"
              : !ccmp || !groupOk ? "it still uses TKIP, which is broken" : nullptr;
}

void staBeacon(const uint8_t* f, uint16_t len, uint8_t channel, int8_t rssi, AccessPoint* aps, uint8_t& count, uint8_t max) {
    if (len < 36 || (f[0] != BEACON && f[0] != PROBE_RESP)) return;
    AccessPoint ap;
    memset(&ap, 0, sizeof(ap));
    memcpy(ap.bssid, f + 16, 6);
    ap.channel = channel;
    ap.rssi = rssi;
    ap.beaconInterval = le16(f + 32);
    bool privacy = f[34] & 0x10, wpa = false;
    for (uint32_t at = 36; at + 2 <= len && at + 2 + f[at + 1] <= len; at += 2 + f[at + 1]) {
        const uint8_t* d = f + at + 2;
        uint8_t n = f[at + 1];
        if (f[at] == 0 && n <= 32) {
            // The name is printed on a terminal: no control characters.
            for (uint8_t i = 0; i < n; i++) ap.ssid[i] = d[i] >= 32 && d[i] != 127 ? static_cast<char>(d[i]) : '?';
            ap.ssid[n] = '\0';
        } else if (f[at] == 3 && n == 1) {
            ap.channel = d[0];
        } else if (f[at] == 5 && n >= 2) {
            ap.dtim = d[1];
        } else if (f[at] == 48 && n + 2u <= sizeof(ap.rsn)) {
            memcpy(ap.rsn, f + at, n + 2u);
            readRsn(d, n, ap);
        } else if (f[at] == 221 && n >= 4 && d[0] == 0 && d[1] == 0x50 && d[2] == 0xF2 && d[3] == 1) {
            wpa = true;
        }
    }
    if (!ap.rsn[0] && (wpa || privacy)) {
        ap.security = wpa ? SEC_WPA : SEC_WEP;
        ap.refuse = wpa ? "it only offers the old WPA" : "it uses WEP, which is broken";
    }
    if (!ap.ssid[0]) return; // hidden
    AccessPoint* slot = nullptr;
    for (uint8_t i = 0; i < count; i++) if (!memcmp(aps[i].bssid, ap.bssid, 6)) { slot = &aps[i]; ap.connected = slot->connected; }
    if (!slot && count < max) slot = &aps[count++];
    if (!slot) { // full: replace the weakest
        slot = &aps[0];
        for (uint8_t i = 1; i < count; i++) if (aps[i].rssi < slot->rssi) slot = &aps[i];
        if (slot->rssi >= ap.rssi || slot->connected) return;
    }
    *slot = ap;
}

// ---------------------------------------------------------------------------
// Frames
// ---------------------------------------------------------------------------
static uint16_t header(uint8_t* f, uint8_t type, uint8_t flags, const uint8_t* a1, const uint8_t* a2, const uint8_t* a3) {
    memset(f, 0, 24);
    f[0] = type;
    f[1] = flags;
    memcpy(f + 4, a1, 6);
    memcpy(f + 10, a2, 6);
    memcpy(f + 16, a3, 6);
    return 24;
}
uint8_t staRates(uint8_t* out, bool fiveGhz) { // in units of 500 kbit/s, 0x80 = basic
    static const uint8_t slow[] = {1, 8, 0x82, 0x84, 0x8B, 0x96, 12, 18, 24, 36, 50, 4, 48, 72, 96, 108};
    static const uint8_t fast[] = {1, 8, 0x8C, 18, 0x98, 36, 0xB0, 72, 96, 108};
    uint8_t n = fiveGhz ? sizeof(fast) : sizeof(slow);
    memcpy(out, fiveGhz ? fast : slow, n);
    return n;
}

// Wait for a frame that `wanted` accepts.
template <typename F> static bool waitFrame(const StaOps& ops, uint8_t* buf, uint16_t cap, uint32_t ms, F wanted) {
    uint32_t start = timerMillis();
    while (timerMillis() - start < ms && !interruptRequested()) {
        uint16_t n = ops.rx(ops.self, buf, cap);
        if (!n) { cpuRelax(); continue; }
        if (n >= 24 && wanted(buf, n)) return true;
    }
    return false;
}

void staScan(const StaOps& ops, const uint8_t mac[6], AccessPoint* aps, uint8_t& count, uint8_t max) {
    uint8_t buf[2400];
    AccessPoint where;
    memset(&where, 0, sizeof(where));
    for (uint8_t ch = 1; ch <= 13 && !interruptRequested(); ch++) {
        where.channel = ch;
        if (!ops.tune(ops.self, where, false)) continue;
        if (ch <= 11) { // 12 and 13: only listen, they are not allowed everywhere
            uint16_t n = header(buf, PROBE_REQ, 0, BROADCAST, mac, BROADCAST);
            buf[n++] = 0; buf[n++] = 0; // any name
            n = static_cast<uint16_t>(n + staRates(buf + n, false));
            ops.tx(ops.self, buf, n);
        }
        waitFrame(ops, buf, sizeof(buf), 120, [&](const uint8_t* f, uint16_t n) { staBeacon(f, n, ch, 0, aps, count, max); return false; });
    }
}

// ---------------------------------------------------------------------------
// Keys
// ---------------------------------------------------------------------------
// The generator of IEEE 802.11: HMAC-SHA1(key, label 0 data counter).
static void prf(const uint8_t* key, uint32_t keyLen, const char* label, const uint8_t* data, uint32_t n, uint8_t* out, uint32_t want) {
    uint8_t in[128], block[20];
    uint32_t l = static_cast<uint32_t>(strlen(label)) + 1;
    memcpy(in, label, l);
    memcpy(in + l, data, n);
    for (uint8_t i = 0; want; i++) {
        in[l + n] = i;
        hmac_sha1(key, keyLen, in, l + n + 1, block);
        uint32_t take = want < 20 ? want : 20;
        memcpy(out, block, take);
        out += take;
        want -= take;
    }
}
static void pairwiseKeys(const uint8_t pmk[32], const uint8_t* ap, const uint8_t* sta, const uint8_t* anonce, const uint8_t* snonce, StaKeys& k) {
    uint8_t d[76], out[48];
    bool apFirst = memcmp(ap, sta, 6) < 0, aFirst = memcmp(anonce, snonce, 32) < 0;
    memcpy(d, apFirst ? ap : sta, 6);
    memcpy(d + 6, apFirst ? sta : ap, 6);
    memcpy(d + 12, aFirst ? anonce : snonce, 32);
    memcpy(d + 44, aFirst ? snonce : anonce, 32);
    prf(pmk, 32, "Pairwise key expansion", d, sizeof(d), out, sizeof(out));
    memcpy(k.kck, out, 16);
    memcpy(k.kek, out + 16, 16);
    memcpy(k.tk, out + 32, 16);
    memset(out, 0, sizeof(out));
}

// AES key unwrap (RFC 3394), in place; the result is 8 bytes shorter.
static bool unwrap(const uint8_t kek[16], uint8_t* data, uint32_t len) {
    if (len < 24 || len % 8) return false;
    uint8_t schedule[240], b[16], a[8];
    uint8_t rounds = aes_expand_key(kek, 16, schedule);
    uint32_t n = len / 8 - 1;
    memcpy(a, data, 8);
    memmove(data, data + 8, n * 8);
    for (int j = 5; j >= 0; j--)
        for (uint32_t i = n; i; i--) {
            uint32_t t = n * static_cast<uint32_t>(j) + i;
            memcpy(b, a, 8);
            for (int k = 0; k < 4; k++) b[7 - k] ^= static_cast<uint8_t>(t >> (8 * k));
            memcpy(b + 8, data + (i - 1) * 8, 8);
            aes_decrypt_block(schedule, rounds, b, b);
            memcpy(a, b, 8);
            memcpy(data + (i - 1) * 8, b + 8, 8);
        }
    uint8_t bad = 0;
    for (int i = 0; i < 8; i++) bad |= a[i] ^ 0xA6;
    return !bad;
}

// Offsets inside an EAPOL-Key frame.
enum { E_LEN = 2, E_DESC = 4, E_INFO = 5, E_KEYLEN = 7, E_REPLAY = 9, E_NONCE = 17, E_RSC = 65, E_MIC = 81, E_DATALEN = 97, E_DATA = 99 };

static uint16_t eapolSize(const uint8_t* e, uint32_t len) { // 0 = not a complete WPA2 key message
    if (len < E_DATA || e[1] != 3 || e[E_DESC] != 2) return 0;
    uint32_t n = 4u + be16(e + E_LEN);
    return n >= E_DATA && n <= len && E_DATA + be16(e + E_DATALEN) <= n && (be16(e + E_INFO) & 7) == 2 ? static_cast<uint16_t>(n) : 0;
}
static bool micOk(const StaKeys& k, const uint8_t* e, uint16_t n) {
    uint8_t copy[1024], mac[20];
    if (n > sizeof(copy)) return false;
    memcpy(copy, e, n);
    memset(copy + E_MIC, 0, 16);
    hmac_sha1(k.kck, 16, copy, n, mac);
    return crypto_equal(mac, e + E_MIC, 16);
}
static uint16_t keyAnswer(const StaKeys& k, uint8_t* out, uint16_t info, const uint8_t* replay, const uint8_t* nonce, const uint8_t* data, uint16_t n) {
    memset(out, 0, E_DATA);
    out[0] = 1;
    out[1] = 3;
    put16be(out + E_LEN, static_cast<uint16_t>(E_DATA - 4 + n));
    out[E_DESC] = 2;
    put16be(out + E_INFO, static_cast<uint16_t>(info | KEY_MIC | 2));
    memcpy(out + E_REPLAY, replay, 8);
    if (nonce) memcpy(out + E_NONCE, nonce, 32);
    put16be(out + E_DATALEN, n);
    if (n) memcpy(out + E_DATA, data, n);
    uint8_t mac[20];
    hmac_sha1(k.kck, 16, out, E_DATA + n, mac);
    memcpy(out + E_MIC, mac, 16);
    return static_cast<uint16_t>(E_DATA + n);
}

// Check and use the encrypted part of message 3, or of a group key message.
// ap: also compare the security settings with the beacon's (message 3 of a join).
static const char* takeKeyData(StaKeys& k, const uint8_t* e, const AccessPoint* ap) {
    uint8_t d[512];
    uint32_t n = be16(e + E_DATALEN);
    if (!(be16(e + E_INFO) & KEY_ENCRYPTED) || n > sizeof(d)) return "the access point sent no usable group key";
    memcpy(d, e + E_DATA, n);
    if (!unwrap(k.kek, d, n)) return "the group key could not be decrypted";
    n -= 8;
    bool same = !ap, got = false;
    for (uint32_t at = 0; at + 2 <= n && at + 2 + d[at + 1] <= n; at += 2 + d[at + 1]) {
        const uint8_t* p = d + at;
        if (p[0] == 0xDD && p[1] == 0) break; // padding
        if (p[0] == 48 && ap && p[1] == ap->rsn[1] && !memcmp(p, ap->rsn, p[1] + 2u)) same = true;
        if (p[0] == 0xDD && p[1] == 22 && suite(p + 2, 1)) {
            uint8_t id = p[6] & 3;
            // Installing the same key again must not reset its counter.
            if (!id || memcmp(k.gtk, p + 8, 16) || k.gtkId != id) {
                memcpy(k.gtk, p + 8, 16);
                k.gtkId = id;
                k.gtkPn = 0;
                for (int i = 5; i >= 0; i--) k.gtkPn = k.gtkPn << 8 | e[E_RSC + i];
            }
            got = true;
        }
    }
    memset(d, 0, sizeof(d));
    return !same ? "its security settings differ from its beacon: this may be an attack" : got ? nullptr : "the access point sent no usable group key";
}

uint16_t staKeyMessage(StaKeys& k, const uint8_t* e, uint16_t len, uint8_t* answer) {
    uint16_t n = eapolSize(e, len);
    if (!n || !k.secured) return 0;
    uint16_t info = be16(e + E_INFO);
    if ((info & (KEY_ACK | KEY_MIC | KEY_SECURE | KEY_ERROR | KEY_REQUEST)) != (KEY_ACK | KEY_MIC | KEY_SECURE)) return 0;
    if (memcmp(e + E_REPLAY, k.replay, 8) <= 0 || !micOk(k, e, n)) return 0;
    if (takeKeyData(k, e, nullptr)) return 0;
    memcpy(k.replay, e + E_REPLAY, 8);
    return keyAnswer(k, answer, static_cast<uint16_t>((info & KEY_PAIRWISE) | KEY_SECURE), k.replay, nullptr, nullptr, 0);
}

static const char* handshake(const StaOps& ops, const uint8_t mac[6], const AccessPoint& ap, const char* pass, StaKeys& k, uint8_t* buf, uint16_t cap) {
    uint8_t pmk[32], snonce[32], anonce[32], out[24 + 8 + E_DATA + sizeof(RSN)];
    pbkdf2_sha1(reinterpret_cast<const uint8_t*>(pass), static_cast<uint32_t>(strlen(pass)), reinterpret_cast<const uint8_t*>(ap.ssid),
                static_cast<uint32_t>(strlen(ap.ssid)), 4096, pmk, 32);
    rng_bytes(snonce, 32);
    header(out, 0x08, 0x01, ap.bssid, mac, ap.bssid);
    static const uint8_t snap[8] = {0xAA, 0xAA, 3, 0, 0, 0, 0x88, 0x8E};
    memcpy(out + 24, snap, 8);

    bool have2 = false; // we answered message 1
    const char* why = nullptr;
    bool left = false, done = false;
    bool any = waitFrame(ops, buf, cap, 6000, [&](const uint8_t* f, uint16_t len) {
        if (memcmp(f + 10, ap.bssid, 6) || memcmp(f + 4, mac, 6)) return false;
        if (f[0] == DEAUTH || f[0] == DISASSOC) { left = true; return true; }
        uint32_t at = f[0] == 0x88 ? 26 : 24;
        if ((f[0] & 0x7F) != 0x08 || (f[1] & 0x43) != 0x02 || at + 8 > len || memcmp(f + at, snap, 8)) return false;
        const uint8_t* e = f + at + 8;
        uint16_t n = eapolSize(e, len - at - 8), info = n ? be16(e + E_INFO) : 0;
        if (!(info & KEY_PAIRWISE) || !(info & KEY_ACK)) return false;
        if (!(info & KEY_MIC)) { // message 1
            memcpy(anonce, e + E_NONCE, 32);
            pairwiseKeys(pmk, ap.bssid, mac, anonce, snonce, k);
            have2 = true;
            uint16_t m = keyAnswer(k, out + 32, KEY_PAIRWISE, e + E_REPLAY, snonce, RSN, sizeof(RSN));
            ops.tx(ops.self, out, static_cast<uint16_t>(32 + m));
            return false;
        }
        if (!have2 || memcmp(anonce, e + E_NONCE, 32) || !micOk(k, e, n)) return false;
        why = takeKeyData(k, e, &ap);
        if (!why) {
            memcpy(k.replay, e + E_REPLAY, 8);
            uint16_t m = keyAnswer(k, out + 32, KEY_PAIRWISE | KEY_SECURE, k.replay, nullptr, nullptr, 0);
            ops.tx(ops.self, out, static_cast<uint16_t>(32 + m));
            done = true;
        }
        return true;
    });
    memset(pmk, 0, sizeof(pmk));
    if (done) { k.secured = true; return nullptr; }
    if (why) return why;
    if (!any && !have2) return "it accepted us but sent no key message";
    return have2 ? "wrong passphrase" : "it sent us away";
}

const char* staJoin(const StaOps& ops, const uint8_t mac[6], const AccessPoint& ap, const char* pass, StaKeys& keys) {
    memset(&keys, 0, sizeof(keys));
    if (ap.refuse) return ap.refuse;
    size_t passLen = pass ? strlen(pass) : 0;
    if (ap.security != SEC_OPEN && (passLen < 8 || passLen > 63)) return "the passphrase must have 8 to 63 characters";
    if (!ops.tune(ops.self, ap, true)) return "the card could not switch to its channel";

    uint8_t buf[2400];
    uint16_t status = 0, aid = 0;
    auto exchange = [&](const uint8_t* request, uint16_t n, uint8_t answer) {
        for (int tries = 0; tries < 4 && !interruptRequested(); tries++) {
            ops.tx(ops.self, request, n);
            if (waitFrame(ops, buf, sizeof(buf), 300, [&](const uint8_t* f, uint16_t len) {
                    if (f[0] != answer || len < 30 || memcmp(f + 16, ap.bssid, 6) || memcmp(f + 4, mac, 6)) return false;
                    if (answer == AUTH && le16(f + 26) != 2) return false;
                    status = le16(f + (answer == AUTH ? 28 : 26));
                    aid = le16(f + 28) & 0x3FFF;
                    return true;
                })) return true;
        }
        return false;
    };
    uint8_t req[160];
    uint16_t n = header(req, AUTH, 0, ap.bssid, mac, ap.bssid);
    memset(req + n, 0, 6);
    req[n + 2] = 1; // open system, step 1
    if (!exchange(req, static_cast<uint16_t>(n + 6), AUTH)) return "no answer; it may be too far away";
    if (status) return "it refused to talk to this card";

    n = header(req, ASSOC_REQ, 0, ap.bssid, mac, ap.bssid);
    req[n++] = static_cast<uint8_t>(0x01 | (ap.security == SEC_OPEN ? 0 : 0x10));
    req[n++] = ap.channel > 14 ? 0 : 0x04; // short slots
    req[n++] = 1; req[n++] = 0;            // we never sleep through a beacon
    uint8_t name = static_cast<uint8_t>(strlen(ap.ssid));
    req[n++] = 0; req[n++] = name;
    memcpy(req + n, ap.ssid, name);
    n = static_cast<uint16_t>(n + name);
    n = static_cast<uint16_t>(n + staRates(req + n, ap.channel > 14));
    if (ap.security != SEC_OPEN) { memcpy(req + n, RSN, sizeof(RSN)); n = static_cast<uint16_t>(n + sizeof(RSN)); }
    if (!exchange(req, n, ASSOC_RESP)) return "no answer to the request to join";
    if (status) return status == 17 ? "it is full" : "it refused to let this card join";
    if (ops.associated && !ops.associated(ops.self, ap, aid)) return "the card did not accept the connection; `sys log` says why";
    return ap.security == SEC_OPEN ? nullptr : handshake(ops, mac, ap, pass, keys, buf, sizeof(buf));
}

void staLeave(const StaOps& ops, const uint8_t mac[6], const uint8_t bssid[6]) {
    uint8_t f[26];
    header(f, DEAUTH, 0, bssid, mac, bssid);
    f[24] = 3; f[25] = 0;
    ops.tx(ops.self, f, sizeof(f));
}
