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
static void ccmpNonce(uint8_t nonce[13], const uint8_t a2[6], uint64_t pn) {
    nonce[0] = 0x00; // non-QoS data: priority/TID = 0, management bit = 0
    for (int i = 0; i < 6; i++) nonce[1 + i] = a2[i];
    nonce[7]  = static_cast<uint8_t>((pn >> 40) & 0xFF);
    nonce[8]  = static_cast<uint8_t>((pn >> 32) & 0xFF);
    nonce[9]  = static_cast<uint8_t>((pn >> 24) & 0xFF);
    nonce[10] = static_cast<uint8_t>((pn >> 16) & 0xFF);
    nonce[11] = static_cast<uint8_t>((pn >> 8) & 0xFF);
    nonce[12] = static_cast<uint8_t>(pn & 0xFF);
}

// Build the AAD for a 3-address, non-QoS data MPDU (length 22).  Frame-control
// is masked (Retry/PwrMgmt/MoreData cleared, Protected set) and the sequence
// number is masked to 0, exactly as the standard's MIC computation requires.
static uint32_t ccmpAad(uint8_t aad[32], const uint8_t* hdr) {
    uint16_t fc = static_cast<uint16_t>(hdr[0]) | (static_cast<uint16_t>(hdr[1]) << 8);
    fc &= ~0x0070;            // mask subtype low bits (b4..b6)
    fc &= ~0x0800;            // Retry
    fc &= ~0x1000;            // PwrMgmt
    fc &= ~0x2000;            // MoreData
    fc |=  0x4000;            // Protected (always 1 for CCMP)
    aad[0] = static_cast<uint8_t>(fc & 0xFF);
    aad[1] = static_cast<uint8_t>(fc >> 8);
    // A1, A2, A3 (18 octets) copied verbatim from the header.
    for (int i = 0; i < 18; i++) aad[2 + i] = hdr[4 + i];
    // Sequence control with sequence number masked off (keep fragment number).
    aad[20] = hdr[22] & 0x0F;
    aad[21] = 0x00;
    return 22;
}

// CBC-MAC over B0 | AAD-blocks | plaintext-blocks, returning the 8-octet T in
// mic[].  S0 (counter 0 keystream) is returned so the caller can encrypt the
// MIC.  All per RFC 3610 with the CCMP flags.
static void ccmRun(const Aes128* aes, const uint8_t nonce[13],
                   const uint8_t* aad, uint32_t aadLen,
                   const uint8_t* data, uint32_t dataLen,
                   const uint8_t* cipherForMac, // plaintext used for MAC input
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
            b[i] = (idx < dataLen) ? cipherForMac[idx] : 0x00;
        }
        xor16(x, b);
        aes128_encrypt_block(aes, x, x);
        off += 16;
    }
    (void)data;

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
void WifiLink::reset() {
    configured = false;
    secured = false;
    ops.self = nullptr;
    ops.tx = nullptr;
    ops.rx = nullptr;
    for (int i = 0; i < 6; i++) { sta[i] = 0; bssid[i] = 0; }
    for (int i = 0; i < 16; i++) tk[i] = 0;
    txPn = 1;
    rxPn = 0;
}

void WifiLink::configure(const WifiPhyOps& o,
                         const uint8_t staMac[6], const uint8_t bss[6],
                         const uint8_t* key) {
    ops = o;
    for (int i = 0; i < 6; i++) { sta[i] = staMac[i]; bssid[i] = bss[i]; }
    if (key) {
        for (int i = 0; i < 16; i++) tk[i] = key[i];
        secured = true;
    } else {
        for (int i = 0; i < 16; i++) tk[i] = 0;
        secured = false;
    }
    txPn = 1;
    rxPn = 0;
    configured = true;
}

bool WifiLink::sendEthernet(const uint8_t dstMac[6], uint16_t etherType,
                            const uint8_t* payload, uint16_t payloadLen) {
    if (!configured || !ops.tx) return false;
    if (payloadLen > 1500) return false;

    uint8_t frame[2400];
    uint32_t pos = 0;

    // --- 802.11 MAC header (3-address, ToDS, non-QoS data) ---
    frame[0] = 0x08;                       // type=data subtype=0
    frame[1] = secured ? 0x41 : 0x01;      // ToDS=1, Protected when encrypted
    frame[2] = 0x00; frame[3] = 0x00;      // duration
    for (int i = 0; i < 6; i++) frame[4 + i]  = bssid[i];   // Addr1 = RA = BSSID
    for (int i = 0; i < 6; i++) frame[10 + i] = sta[i];     // Addr2 = TA = us
    for (int i = 0; i < 6; i++) frame[16 + i] = dstMac[i];  // Addr3 = DA
    frame[22] = 0x00; frame[23] = 0x00;    // sequence control
    pos = 24;

    // --- payload to protect: LLC/SNAP + EtherType + IP payload ---
    uint8_t body[1520];
    uint32_t bodyLen = 0;
    for (int i = 0; i < 6; i++) body[bodyLen++] = LLC_SNAP_HDR[i];
    body[bodyLen++] = static_cast<uint8_t>(etherType >> 8);
    body[bodyLen++] = static_cast<uint8_t>(etherType & 0xFF);
    for (uint16_t i = 0; i < payloadLen; i++) body[bodyLen++] = payload[i];

    if (!secured) {
        for (uint32_t i = 0; i < bodyLen; i++) frame[pos++] = body[i];
        return ops.tx(ops.self, frame, static_cast<uint16_t>(pos));
    }

    // --- CCMP header (8 octets) ---
    uint64_t pn = txPn++;
    uint8_t ccmpHdr[8];
    ccmpHdr[0] = static_cast<uint8_t>(pn & 0xFF);          // PN0
    ccmpHdr[1] = static_cast<uint8_t>((pn >> 8) & 0xFF);   // PN1
    ccmpHdr[2] = 0x00;                                     // reserved
    ccmpHdr[3] = 0x20;                                     // ExtIV=1, KeyID=0
    ccmpHdr[4] = static_cast<uint8_t>((pn >> 16) & 0xFF);  // PN2
    ccmpHdr[5] = static_cast<uint8_t>((pn >> 24) & 0xFF);  // PN3
    ccmpHdr[6] = static_cast<uint8_t>((pn >> 32) & 0xFF);  // PN4
    ccmpHdr[7] = static_cast<uint8_t>((pn >> 40) & 0xFF);  // PN5
    for (int i = 0; i < 8; i++) frame[pos++] = ccmpHdr[i];

    // --- CCM encrypt body + compute MIC ---
    Aes128 aes;
    aes128_init(&aes, tk);
    uint8_t nonce[13];
    ccmpNonce(nonce, sta, pn); // A2 = transmitter address = us
    uint8_t aad[32];
    uint32_t aadLen = ccmpAad(aad, frame);
    uint8_t mic[8], s0[16];
    ccmRun(&aes, nonce, aad, aadLen, body, bodyLen, body, mic, s0);

    // Encrypt body in place, then encrypt MIC with S0.
    ccmCtr(&aes, nonce, body, bodyLen);
    for (int i = 0; i < 8; i++) mic[i] ^= s0[i];

    for (uint32_t i = 0; i < bodyLen; i++) frame[pos++] = body[i];
    for (int i = 0; i < 8; i++) frame[pos++] = mic[i];

    return ops.tx(ops.self, frame, static_cast<uint16_t>(pos));
}

uint16_t WifiLink::pollEthernet(uint8_t* out, uint16_t cap) {
    if (!configured || !ops.rx) return 0;

    uint8_t frame[2400];
    uint16_t flen = ops.rx(ops.self, frame, sizeof(frame));
    if (flen < 24) return 0;

    // Only handle data frames addressed from the DS (AP -> STA).
    uint8_t type = frame[0] & 0x0C;
    if (type != 0x08) return 0;            // not a data frame
    bool fromDs = (frame[1] & 0x02) != 0;
    bool toDs   = (frame[1] & 0x01) != 0;
    if (!fromDs || toDs) return 0;         // expect 3-address FromDS
    bool prot = (frame[1] & 0x40) != 0;

    // Addr1 = DA (us), Addr2 = BSSID (TA), Addr3 = SA (source).
    const uint8_t* da  = frame + 4;
    const uint8_t* ta  = frame + 10;
    const uint8_t* sa  = frame + 16;
    (void)da;

    uint32_t hdrLen = 24;
    const uint8_t* body;
    uint32_t bodyLen;
    uint8_t plain[1600];

    if (prot) {
        if (!secured) return 0;
        if (flen < hdrLen + 8 + 8) return 0; // CCMP hdr + MIC minimum
        const uint8_t* ccmpHdr = frame + hdrLen;
        if ((ccmpHdr[3] & 0x20) == 0) return 0; // ExtIV must be set
        uint64_t pn =
            (static_cast<uint64_t>(ccmpHdr[7]) << 40) |
            (static_cast<uint64_t>(ccmpHdr[6]) << 32) |
            (static_cast<uint64_t>(ccmpHdr[5]) << 24) |
            (static_cast<uint64_t>(ccmpHdr[4]) << 16) |
            (static_cast<uint64_t>(ccmpHdr[1]) << 8)  |
            (static_cast<uint64_t>(ccmpHdr[0]));
        if (pn <= rxPn) return 0;          // replay

        uint32_t encLen = flen - hdrLen - 8 - 8; // minus CCMP hdr and MIC
        if (encLen > sizeof(plain)) return 0;
        for (uint32_t i = 0; i < encLen; i++) plain[i] = frame[hdrLen + 8 + i];
        const uint8_t* rxMic = frame + hdrLen + 8 + encLen;

        Aes128 aes;
        aes128_init(&aes, tk);
        uint8_t nonce[13];
        ccmpNonce(nonce, ta, pn);          // A2 = transmitter (the AP)
        // Decrypt first (CTR), then verify MIC over the recovered plaintext.
        ccmCtr(&aes, nonce, plain, encLen);
        uint8_t aad[32];
        uint32_t aadLen = ccmpAad(aad, frame);
        uint8_t mic[8], s0[16];
        ccmRun(&aes, nonce, aad, aadLen, plain, encLen, plain, mic, s0);
        for (int i = 0; i < 8; i++) mic[i] ^= s0[i];
        if (!crypto_equal(mic, rxMic, 8)) {
            Serial::writeString("[wifilink] CCMP MIC mismatch, dropping frame\n");
            return 0;
        }
        rxPn = pn;
        body = plain;
        bodyLen = encLen;
    } else {
        body = frame + hdrLen;
        bodyLen = flen - hdrLen;
    }

    // Strip LLC/SNAP and recover the EtherType.
    if (bodyLen < 8) return 0;
    for (int i = 0; i < 5; i++) {
        if (body[i] != LLC_SNAP_HDR[i]) return 0;
    }
    uint16_t etherType = (static_cast<uint16_t>(body[6]) << 8) | body[7];
    const uint8_t* ipPayload = body + 8;
    uint32_t ipLen = bodyLen - 8;

    // Build the Ethernet frame: dst = us, src = SA, ethertype, payload.
    if (14 + ipLen > cap) return 0;
    uint32_t p = 0;
    for (int i = 0; i < 6; i++) out[p++] = sta[i];
    for (int i = 0; i < 6; i++) out[p++] = sa[i];
    out[p++] = static_cast<uint8_t>(etherType >> 8);
    out[p++] = static_cast<uint8_t>(etherType & 0xFF);
    for (uint32_t i = 0; i < ipLen; i++) out[p++] = ipPayload[i];
    return static_cast<uint16_t>(p);
}

// ---------------------------------------------------------------------------
// Global active-link registry.
// ---------------------------------------------------------------------------
static WifiLink* g_activeWifiLink = nullptr;

void wifiLinkSetActive(WifiLink* link) { g_activeWifiLink = link; }
WifiLink* wifiLinkActive() { return g_activeWifiLink; }
