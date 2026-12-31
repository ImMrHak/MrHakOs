#include <wifi_link.hpp>
#include <crypto.hpp>
#include <string.hpp>
#include <serial.hpp>

// ===========================================================================
// CCMP (AES-CCM-128) for 802.11 data frames, per IEEE 802.11-2012 §11.4.3.
// CCM parameters for CCMP: L = 2 (length field), M = 8 (MIC octets).
// Built on the existing AES-128 forward cipher (aes128_init/encrypt_block).
// ===========================================================================

static const uint8_t LLC_SNAP_HDR[6] = { 0xAA, 0xAA, 0x03, 0x00, 0x00, 0x00 };

static void xor16(uint8_t* dst, const uint8_t* a) {
    for (int i = 0; i < 16; i++) dst[i] ^= a[i];
}

// Build the 13-octet CCM nonce: flags(priority) | A2 (6) | PN big-endian (6).
static void ccmpNonce(uint8_t nonce[13], const uint8_t a2[6], uint64_t pn, uint8_t tid) {
    nonce[0] = tid; // 0 for frames without QoS
    for (int i = 0; i < 6; i++) nonce[1 + i] = a2[i];
    nonce[7]  = static_cast<uint8_t>((pn >> 40) & 0xFF);
    nonce[8]  = static_cast<uint8_t>((pn >> 32) & 0xFF);
    nonce[9]  = static_cast<uint8_t>((pn >> 24) & 0xFF);
    nonce[10] = static_cast<uint8_t>((pn >> 16) & 0xFF);
    nonce[11] = static_cast<uint8_t>((pn >> 8) & 0xFF);
    nonce[12] = static_cast<uint8_t>(pn & 0xFF);
}

// Build the AAD for a 3-address data MPDU (22 octets, 24 with QoS).  Frame-control
// is masked (Retry/PwrMgmt/MoreData cleared, Protected set) and the sequence
// number is masked to 0, exactly as the standard's MIC computation requires.
static uint32_t ccmpAad(uint8_t aad[32], const uint8_t* hdr) {
    uint16_t fc = static_cast<uint16_t>(hdr[0]) | (static_cast<uint16_t>(hdr[1]) << 8);
    fc &= ~0x0070;            // mask subtype low bits (b4..b6)
    fc &= ~0x0800;            // Retry
    fc &= ~0x1000;            // PwrMgmt
    fc &= ~0x2000;            // MoreData
    fc |=  0x4000;            // Protected (always 1 for CCMP)
    bool qos = (hdr[0] & 0x80) != 0;
    if (qos) fc &= 0x7FFF;    // Order
    aad[0] = static_cast<uint8_t>(fc & 0xFF);
    aad[1] = static_cast<uint8_t>(fc >> 8);
    // A1, A2, A3 (18 octets) copied verbatim from the header.
    for (int i = 0; i < 18; i++) aad[2 + i] = hdr[4 + i];
    // Sequence control with sequence number masked off (keep fragment number).
    aad[20] = hdr[22] & 0x0F;
    aad[21] = 0x00;
    if (!qos) return 22;
    aad[22] = hdr[24] & 0x0F; // TID
    aad[23] = 0x00;
    return 24;
}

// CBC-MAC over B0 | AAD-blocks | plaintext-blocks, returning the 8-octet T in
// mic[].  S0 (counter 0 keystream) is returned so the caller can encrypt the
// MIC.  All per RFC 3610 with the CCMP flags.
static void ccmRun(const Aes128* aes, const uint8_t nonce[13],
                   const uint8_t* aad, uint32_t aadLen,
                   const uint8_t* plain, uint32_t dataLen,
                   uint8_t outMic[8], uint8_t s0[16]) {
    uint8_t x[16];
    uint8_t blk[16];

    // B0: flags | nonce(13) | length(2, big-endian).
    blk[0] = 0x59; // Adata=0x40 | ((M-2)/2=3)<<3=0x18 | (L-1=1)=0x01
    for (int i = 0; i < 13; i++) blk[1 + i] = nonce[i];
    blk[14] = static_cast<uint8_t>((dataLen >> 8) & 0xFF);
    blk[15] = static_cast<uint8_t>(dataLen & 0xFF);
    aes128_encrypt_block(aes, blk, x);

    // AAD blocks: 2-octet length prefix, then AAD, zero-padded to a block.
    uint8_t ablk[32 + 2];
    ablk[0] = static_cast<uint8_t>((aadLen >> 8) & 0xFF);
    ablk[1] = static_cast<uint8_t>(aadLen & 0xFF);
    for (uint32_t i = 0; i < aadLen; i++) ablk[2 + i] = aad[i];
    uint32_t aTot = 2 + aadLen;
    uint32_t off = 0;
    while (off < aTot) {
        uint8_t b[16];
        for (int i = 0; i < 16; i++) {
            uint32_t idx = off + i;
            b[i] = (idx < aTot) ? ablk[idx] : 0x00;
        }
        xor16(x, b);
        aes128_encrypt_block(aes, x, x);
        off += 16;
    }

    // Plaintext blocks.
    off = 0;
    while (off < dataLen) {
        uint8_t b[16];
        for (int i = 0; i < 16; i++) {
            uint32_t idx = off + i;
            b[i] = (idx < dataLen) ? plain[idx] : 0x00;
        }
        xor16(x, b);
        aes128_encrypt_block(aes, x, x);
        off += 16;
    }

    // S0 = E(A0), A0 = flags(L-1) | nonce | counter=0.
    uint8_t a[16];
    a[0] = 0x01; // L-1
    for (int i = 0; i < 13; i++) a[1 + i] = nonce[i];
    a[14] = 0x00; a[15] = 0x00;
    aes128_encrypt_block(aes, a, s0);

    for (int i = 0; i < 8; i++) outMic[i] = x[i];
}

// Apply CTR keystream (A1, A2, ...) over buf in place.
static void ccmCtr(const Aes128* aes, const uint8_t nonce[13],
                   uint8_t* buf, uint32_t len) {
    uint8_t a[16], s[16];
    a[0] = 0x01;
    for (int i = 0; i < 13; i++) a[1 + i] = nonce[i];
    uint16_t ctr = 1;
    uint32_t off = 0;
    while (off < len) {
        a[14] = static_cast<uint8_t>((ctr >> 8) & 0xFF);
        a[15] = static_cast<uint8_t>(ctr & 0xFF);
        aes128_encrypt_block(aes, a, s);
        uint32_t n = len - off;
        if (n > 16) n = 16;
        for (uint32_t i = 0; i < n; i++) buf[off + i] ^= s[i];
        off += 16;
        ctr++;
    }
}

// ---------------------------------------------------------------------------
// WifiLink
// ---------------------------------------------------------------------------
void WifiLink::reset() { memset(this, 0, sizeof(*this)); }

void WifiLink::configure(const WifiPhyOps& o, const uint8_t staMac[6], const uint8_t bss[6], const StaKeys& k) {
    reset();
    ops = o;
    memcpy(sta, staMac, 6);
    memcpy(bssid, bss, 6);
    keys = k;
    txPn = 1;
    configured = true;
}

bool WifiLink::sendEthernet(const uint8_t dstMac[6], uint16_t etherType, const uint8_t* payload, uint16_t payloadLen) {
    if (!configured || lost || payloadLen > 1500) return false;
    if (paused) return true; // lost on the way, like any frame; it is sent again later
    uint8_t frame[24 + 8 + 8 + 1500 + 8];
    memset(frame, 0, 24);
    frame[0] = 0x08;                            // data
    frame[1] = keys.secured ? 0x41 : 0x01;      // to the access point, encrypted
    memcpy(frame + 4, bssid, 6);
    memcpy(frame + 10, sta, 6);
    memcpy(frame + 16, dstMac, 6);
    uint32_t pos = 24;
    uint64_t pn = txPn;
    if (keys.secured) {
        txPn++;
        const uint8_t ccmp[8] = { static_cast<uint8_t>(pn), static_cast<uint8_t>(pn >> 8), 0, 0x20, static_cast<uint8_t>(pn >> 16),
                                  static_cast<uint8_t>(pn >> 24), static_cast<uint8_t>(pn >> 32), static_cast<uint8_t>(pn >> 40) };
        memcpy(frame + pos, ccmp, 8);
        pos += 8;
    }
    uint8_t* body = frame + pos;
    memcpy(body, LLC_SNAP_HDR, 6);
    body[6] = static_cast<uint8_t>(etherType >> 8);
    body[7] = static_cast<uint8_t>(etherType);
    memcpy(body + 8, payload, payloadLen);
    uint32_t bodyLen = 8u + payloadLen;
    pos += bodyLen;
    if (keys.secured) {
        Aes128 aes;
        aes128_init(&aes, keys.tk);
        uint8_t nonce[13], aad[32], mic[8], s0[16];
        ccmpNonce(nonce, sta, pn, 0);
        ccmRun(&aes, nonce, aad, ccmpAad(aad, frame), body, bodyLen, mic, s0);
        ccmCtr(&aes, nonce, body, bodyLen);
        for (int i = 0; i < 8; i++) frame[pos++] = mic[i] ^ s0[i];
    }
    return ops.tx(ops.self, frame, static_cast<uint16_t>(pos));
}

uint16_t WifiLink::pollEthernet(uint8_t* out, uint16_t cap) {
    if (!configured || paused || lost) return 0;
    uint8_t frame[2400];
    // Skip beacons and the like, so that they do not hold up data.
    for (int i = 0; i < 32 && !lost; i++) {
        uint16_t n = ops.rx(ops.self, frame, sizeof(frame));
        if (!n) return 0;
        uint16_t got = decode(frame, n, out, cap);
        if (got) return got;
    }
    return 0;
}

uint16_t WifiLink::decode(uint8_t* frame, uint32_t len, uint8_t* out, uint16_t cap) {
    if (len < 24 || memcmp(frame + 10, bssid, 6)) return 0;
    const uint8_t* da = frame + 4;
    bool group = da[0] & 1;
    if (!group && memcmp(da, sta, 6)) return 0;
    if (frame[0] == 0xC0 || frame[0] == 0xA0) { // it threw us out
        Serial::writeString("[wifi] the access point ended the connection\n");
        lost = true;
        return 0;
    }
    bool qos = frame[0] == 0x88;
    // Whole data frames from the access point only.
    if ((!qos && frame[0] != 0x08) || (frame[1] & 0x07) != 0x02 || (frame[22] & 0x0F)) return 0;
    uint32_t at = qos ? 26 : 24;
    bool wasProtected = frame[1] & 0x40;
    if (wasProtected) {
        if (!keys.secured || len < at + 8 + 8 + 8 || !(frame[at + 3] & 0x20)) return 0;
        const uint8_t* c = frame + at;
        uint64_t pn = static_cast<uint64_t>(c[7]) << 40 | static_cast<uint64_t>(c[6]) << 32 | static_cast<uint64_t>(c[5]) << 24 |
                      static_cast<uint64_t>(c[4]) << 16 | static_cast<uint64_t>(c[1]) << 8 | c[0];
        uint64_t& last = group ? keys.gtkPn : rxPn[qos ? frame[24] & 0x0F : 0];
        if (group && c[3] >> 6 != keys.gtkId) return 0;
        if (pn <= last) return 0; // replayed
        Aes128 aes;
        aes128_init(&aes, group ? keys.gtk : keys.tk);
        uint8_t nonce[13], aad[32], mic[8], s0[16];
        ccmpNonce(nonce, frame + 10, pn, qos ? frame[24] & 0x0F : 0);
        at += 8;
        uint32_t n = len - at - 8;
        ccmCtr(&aes, nonce, frame + at, n);
        ccmRun(&aes, nonce, aad, ccmpAad(aad, frame), frame + at, n, mic, s0);
        for (int i = 0; i < 8; i++) mic[i] ^= s0[i];
        if (!crypto_equal(mic, frame + at + n, 8)) return 0;
        last = pn;
        len = at + n;
    }
    if (len < at + 8 || (qos && (frame[24] & 0x80))) return 0; // several packets in one: we never ask for that
    const uint8_t* body = frame + at;
    for (int i = 0; i < 6; i++) if (body[i] != LLC_SNAP_HDR[i]) return 0;
    uint32_t n = len - at - 8;
    if (body[6] == 0x88 && body[7] == 0x8E) { // new keys
        uint8_t answer[128];
        uint16_t m = group ? 0 : staKeyMessage(keys, body + 8, static_cast<uint16_t>(n), answer);
        if (m) sendEthernet(bssid, 0x888E, answer, m);
        return 0;
    }
    // Nothing unencrypted may slip in once there are keys.
    if ((keys.secured && !wasProtected) || 14 + n > cap) return 0;
    memcpy(out, da, 6);
    memcpy(out + 6, frame + 16, 6);
    out[12] = body[6];
    out[13] = body[7];
    memcpy(out + 14, body + 8, n);
    return static_cast<uint16_t>(14 + n);
}

// ---------------------------------------------------------------------------
// Global active-link registry.
// ---------------------------------------------------------------------------
static WifiLink* g_activeWifiLink = nullptr;

void wifiLinkSetActive(WifiLink* link) { g_activeWifiLink = link; }
WifiLink* wifiLinkActive() { return g_activeWifiLink; }
