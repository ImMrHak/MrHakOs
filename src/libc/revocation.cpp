#include <revocation.hpp>
#include <crypto.hpp>
#include <string.hpp>

static const uint8_t OID_SHA1[] = {0x2b,0x0e,0x03,0x02,0x1a};
static const uint8_t OID_SHA256[] = {0x60,0x86,0x48,0x01,0x65,0x03,0x04,0x02,0x01};
static const uint8_t OID_BASIC[] = {0x2b,0x06,0x01,0x05,0x05,0x07,0x30,0x01,0x01};
static const int64_t SKEW = 300;

template <uint32_t N> static bool is(Span s, const uint8_t (&b)[N]) { return s.n == N && crypto_equal(s.p, b, N); }

// ---------------------------------------------------------------------------
// Answers already verified
// ---------------------------------------------------------------------------
struct Known { uint8_t id[16]; int64_t until; bool revoked, used; };
static Known g_known[256];
void revocationForget() { memset(g_known, 0, sizeof(g_known)); }

static void certId(const RevTarget& t, uint8_t id[16]) {
    Sha256Ctx c;
    uint8_t h[32];
    sha256_init(&c);
    sha256_update(&c, t.issuerKey.data, t.issuerKey.len);
    sha256_update(&c, t.serial, t.serialLen);
    sha256_final(&c, h);
    memcpy(id, h, 16);
}
static void learn(const RevTarget& t, bool revoked, int64_t until) {
    uint8_t id[16];
    certId(t, id);
    Known* slot = &g_known[0];
    for (Known& k : g_known) {
        if (k.used && crypto_equal(k.id, id, 16)) { slot = &k; break; }
        if (!k.used) { slot = &k; break; }
        if (k.until < slot->until) slot = &k;
    }
    memcpy(slot->id, id, 16);
    slot->used = true;
    slot->revoked = revoked;
    slot->until = until;
}
static const Known* recall(const RevTarget& t, int64_t now) {
    uint8_t id[16];
    certId(t, id);
    for (Known& k : g_known) if (k.used && crypto_equal(k.id, id, 16)) return now < k.until ? &k : nullptr;
    return nullptr;
}

// ---------------------------------------------------------------------------
// OCSP
// ---------------------------------------------------------------------------
static uint32_t putHeader(uint8_t* out, uint8_t tag, uint32_t len) {
    out[0] = tag;
    if (len < 128) { out[1] = static_cast<uint8_t>(len); return 2; }
    if (len < 256) { out[1] = 0x81; out[2] = static_cast<uint8_t>(len); return 3; }
    out[1] = 0x82; out[2] = static_cast<uint8_t>(len >> 8); out[3] = static_cast<uint8_t>(len);
    return 4;
}

// Hash of the issuer's public key as it stands in its certificate (the contents
// of the BIT STRING), rebuilt from the parsed key.
static void keyHash(const PublicKey& k, bool useSha1, uint8_t out[32]) {
    static uint8_t der[RSA_MAX_BYTES + 32];
    uint32_t n = 0;
    if (k.type == KEY_RSA) {
        uint8_t e[5];
        uint32_t eLen = 0;
        for (int i = 3; i >= 0; i--) {
            uint8_t b = static_cast<uint8_t>(k.exponent >> (8 * i));
            if (eLen == 0 && b == 0) continue;
            if (eLen == 0 && (b & 0x80)) e[eLen++] = 0;
            e[eLen++] = b;
        }
        uint32_t pad = k.data[0] >> 7;
        uint8_t head[4];
        uint32_t modLen = k.len + pad, inner = putHeader(head, 2, modLen) + modLen + 2 + eLen;
        n = putHeader(der, 0x30, inner);
        n += putHeader(der + n, 2, modLen);
        if (pad) der[n++] = 0;
        memcpy(der + n, k.data, k.len); n += k.len;
        n += putHeader(der + n, 2, eLen);
        memcpy(der + n, e, eLen); n += eLen;
    } else {
        der[n++] = 4;
        memcpy(der + n, k.data, k.len); n += k.len;
    }
    if (useSha1) sha1(der, n, out); else sha256(der, n, out);
}

uint32_t revocationOcspRequest(const RevTarget& t, uint8_t* out, uint32_t cap) {
    // OCSPRequest { tbsRequest { requestList { Request { CertID } } } }. SHA-1
    // only names the issuer here; it is what every responder understands.
    uint8_t id[160];
    uint32_t n = 0;
    static const uint8_t ALG[] = {0x30,0x09,0x06,0x05,0x2b,0x0e,0x03,0x02,0x1a,0x05,0x00};
    memcpy(id, ALG, sizeof(ALG)); n = sizeof(ALG);
    id[n++] = 4; id[n++] = 20; sha1(t.issuer, t.issuerLen, id + n); n += 20;
    uint8_t h[32];
    keyHash(t.issuerKey, true, h);
    id[n++] = 4; id[n++] = 20; memcpy(id + n, h, 20); n += 20;
    n += putHeader(id + n, 2, t.serialLen);
    memcpy(id + n, t.serial, t.serialLen); n += t.serialLen;
    if (n + 24 > cap) return 0;
    uint8_t head[5][4];
    uint32_t len = n, hl[5];
    for (int i = 0; i < 5; i++) { hl[i] = putHeader(head[i], 0x30, len); len += hl[i]; }
    uint32_t at = 0;
    for (int i = 4; i >= 0; i--) { memcpy(out + at, head[i], hl[i]); at += hl[i]; }
    memcpy(out + at, id, n);
    return at + n;
}

const char* revocationApplyOcsp(const RevTarget& t, const uint8_t* der, uint32_t len, int64_t now) {
    static const char* const BAD = "OCSP answer is malformed";
    Span in = {der, len}, resp, v, bytes, oid, octets, basic, data, dataWhole, alg, sig, certs = {nullptr, 0};
    uint8_t tag;
    if (!derExpect(in, 0x30, &resp) || in.n || !derExpect(resp, 0x0a, &v) || v.n != 1) return BAD;
    if (v.p[0] != 0) return "OCSP responder refused to answer";
    if (!derExpect(resp, 0xa0, &v) || !derExpect(v, 0x30, &bytes) || !derExpect(bytes, 0x06, &oid) || !is(oid, OID_BASIC) ||
        !derExpect(bytes, 0x04, &octets) || !derExpect(octets, 0x30, &basic) || !derExpect(basic, 0x30, &data, &dataWhole) ||
        !derExpect(basic, 0x30, &alg) || !derExpect(basic, 0x03, &sig) || sig.n < 2 || sig.p[0] != 0) return BAD;
    sig.p++; sig.n--;
    if (basic.n && (!derExpect(basic, 0xa0, &v) || !derExpect(v, 0x30, &certs))) return BAD;

    // Signed by the issuer itself, or by a responder the issuer appointed.
    SigAlg sigAlg = derSigAlg(alg);
    bool trusted = x509Signed(dataWhole, sigAlg, sig, t.issuerKey);
    for (int i = 0; !trusted && certs.n && i < 4; i++) {
        static Cert c;
        Span body, whole;
        if (!derTake(certs, &tag, &body, &whole)) return BAD;
        if (!x509Parse(whole, &c) || !c.ocspSigning || c.unknownCritical || now < c.notBefore || now > c.notAfter ||
            !spanEqual(c.issuer, Span{t.issuer, t.issuerLen}) || c.key.type == KEY_NONE) continue;
        trusted = x509Signed(c.tbs, c.alg, c.signature, t.issuerKey) && x509Signed(dataWhole, sigAlg, sig, c.key);
    }
    if (!trusted) return "OCSP answer is not signed by the authority";

    Span list;
    if (data.n && data.p[0] == 0xa0 && !derTake(data, &tag, &v)) return BAD; // version
    if (!derTake(data, &tag, &v) || (tag != 0xa1 && tag != 0xa2)) return BAD; // responder name
    if (!derTake(data, &tag, &v) || !derExpect(data, 0x30, &list)) return BAD; // producedAt
    while (list.n) {
        Span one, id, hashAlg, nameHash, keyHashed, serial, status;
        int64_t thisUpdate, nextUpdate = 0;
        if (!derExpect(list, 0x30, &one) || !derExpect(one, 0x30, &id) || !derExpect(id, 0x30, &hashAlg) || !derExpect(hashAlg, 0x06, &oid) ||
            !derExpect(id, 0x04, &nameHash) || !derExpect(id, 0x04, &keyHashed) || !derExpect(id, 0x02, &serial) ||
            !derTake(one, &tag, &status)) return BAD;
        uint8_t statusTag = tag;
        if (!derTime(one, &thisUpdate)) return BAD;
        if (one.n && one.p[0] == 0xa0 && (!derTake(one, &tag, &v) || !derTime(v, &nextUpdate))) return BAD;
        bool useSha1 = is(oid, OID_SHA1);
        if (!useSha1 && !is(oid, OID_SHA256)) continue;
        uint32_t hashLen = useSha1 ? 20 : 32;
        uint8_t h[32];
        if (useSha1) sha1(t.issuer, t.issuerLen, h); else sha256(t.issuer, t.issuerLen, h);
        if (!spanEqual(serial, Span{t.serial, t.serialLen}) || !spanEqual(nameHash, Span{h, hashLen})) continue;
        keyHash(t.issuerKey, useSha1, h);
        if (!spanEqual(keyHashed, Span{h, hashLen})) continue;
        if (thisUpdate > now + SKEW) return "OCSP answer is from the future";
        if (!nextUpdate) nextUpdate = thisUpdate + 86400;
        if (nextUpdate + SKEW < now || thisUpdate + 14 * 86400 < now) return "OCSP answer is out of date";
        if (statusTag == 0xa1) { learn(t, true, now + 30 * 86400); return nullptr; }
        if (statusTag != 0x80) return "the authority does not know this certificate";
        learn(t, false, nextUpdate);
        return nullptr;
    }
    return "OCSP answer is about another certificate";
}

// ---------------------------------------------------------------------------
// CRL
// ---------------------------------------------------------------------------

// issuingDistributionPoint: is this list the one that covers our certificate?
static bool pointCovers(Span v, const RevTarget& t) {
    Span seq, name, full, url;
    uint8_t tag;
    if (!derExpect(v, 0x30, &seq) || v.n) return false;
    while (seq.n) {
        Span f;
        if (!derTake(seq, &tag, &f)) return false;
        bool on = f.n == 1 && f.p[0] != 0;
        if (tag == 0xa0) {
            uint32_t want = static_cast<uint32_t>(strlen(t.crlUrl));
            bool match = false;
            if (!derExpect(f, 0xa0, &full)) return false;
            while (full.n && derTake(full, &tag, &url))
                if (tag == 0x86 && spanEqual(url, Span{reinterpret_cast<const uint8_t*>(t.crlUrl), want})) match = true;
            if (!match) return false;
        } else if (tag == 0x81) { if (on && t.isCa) return false; }
        else if (tag == 0x82) { if (on && !t.isCa) return false; }
        else if (tag == 0x83) return false;     // only some reasons
        else if (on) return false;              // indirect or attribute lists
    }
    (void)name;
    return true;
}

const char* revocationApplyCrl(const RevTarget& t, const uint8_t* der, uint32_t len, int64_t now) {
    static const char* const BAD = "revocation list is malformed";
    Span in = {der, len}, crl, tbs, whole, alg, sig, v, issuer, revoked = {nullptr, 0};
    uint8_t tag;
    int64_t thisUpdate, nextUpdate = 0;
    if (!derExpect(in, 0x30, &crl) || in.n || !derExpect(crl, 0x30, &tbs, &whole) || !derExpect(crl, 0x30, &alg) ||
        !derExpect(crl, 0x03, &sig) || crl.n || sig.n < 2 || sig.p[0] != 0) return BAD;
    sig.p++; sig.n--;
    if (tbs.n && tbs.p[0] == 0x02 && !derTake(tbs, &tag, &v)) return BAD;
    if (!derExpect(tbs, 0x30, &v) || !spanEqual(v, alg) || !derExpect(tbs, 0x30, &v, &issuer) || !derTime(tbs, &thisUpdate)) return BAD;
    if (tbs.n && (tbs.p[0] == 0x17 || tbs.p[0] == 0x18) && !derTime(tbs, &nextUpdate)) return BAD;
    if (tbs.n && tbs.p[0] == 0x30 && !derTake(tbs, &tag, &revoked)) return BAD;
    if (tbs.n) {
        Span exts;
        if (!derExpect(tbs, 0xa0, &v) || tbs.n || !derExpect(v, 0x30, &exts)) return BAD;
        while (exts.n) {
            Span ext, oid, value, b;
            bool critical = false;
            if (!derExpect(exts, 0x30, &ext) || !derExpect(ext, 0x06, &oid)) return BAD;
            if (ext.n && ext.p[0] == 0x01) { if (!derExpect(ext, 0x01, &b) || b.n != 1) return BAD; critical = b.p[0] != 0; }
            if (!derExpect(ext, 0x04, &value)) return BAD;
            bool std = oid.n == 3 && oid.p[0] == 0x55 && oid.p[1] == 0x1d;
            if (std && oid.p[2] == 28) { if (!pointCovers(value, t)) return "revocation list covers other certificates"; }
            else if (critical) return "revocation list uses an unsupported feature";
        }
    }
    if (!spanEqual(issuer, Span{t.issuer, t.issuerLen})) return "revocation list is from another authority";
    if (thisUpdate > now + SKEW) return "revocation list is from the future";
    if (!nextUpdate) nextUpdate = thisUpdate + 7 * 86400;
    if (nextUpdate + SKEW < now) return "revocation list is out of date";
    if (!x509Signed(whole, derSigAlg(alg), sig, t.issuerKey)) return "revocation list is not signed by the authority";

    while (revoked.n) {
        Span entry, serial;
        if (!derExpect(revoked, 0x30, &entry) || !derExpect(entry, 0x02, &serial)) return BAD;
        if (spanEqual(serial, Span{t.serial, t.serialLen})) { learn(t, true, now + 30 * 86400); return nullptr; }
    }
    // Lists for authorities can be valid for a year: look again within a week.
    learn(t, false, nextUpdate < now + 7 * 86400 ? nextUpdate : now + 7 * 86400);
    return nullptr;
}

// ---------------------------------------------------------------------------
// Whole chain
// ---------------------------------------------------------------------------
static void copySpan(char* out, uint32_t cap, Span s) {
    out[0] = '\0';
    if (!s.p || s.n >= cap) return;
    for (uint32_t i = 0; i < s.n; i++) if (s.p[i] <= ' ' || s.p[i] >= 127) return;
    memcpy(out, s.p, s.n);
    out[s.n] = '\0';
}

RevStatus revocationCheck(const CertChain& chain, const uint8_t* staple, uint32_t stapleLen, int64_t now,
                          RevTarget* t, const char** who) {
    for (int i = 0; i < chain.pathLength; i++) {
        const Cert& c = chain.certs[chain.path[i]];
        *who = i ? "issuing authority" : "certificate";
        const PublicKey& key = i + 1 < chain.pathLength ? chain.certs[chain.path[i + 1]].key : chain.rootKey;
        if (c.serial.n > sizeof(t->serial) || c.issuer.n > sizeof(t->issuer) || key.len > sizeof(t->keyData)) return REV_NO_SOURCE;
        memcpy(t->serial, c.serial.p, c.serial.n); t->serialLen = c.serial.n;
        memcpy(t->issuer, c.issuer.p, c.issuer.n); t->issuerLen = c.issuer.n;
        memcpy(t->keyData, key.data, key.len);
        t->issuerKey = key;
        t->issuerKey.data = t->keyData;
        copySpan(t->ocspUrl, sizeof(t->ocspUrl), c.ocspUrl);
        copySpan(t->crlUrl, sizeof(t->crlUrl), c.crlUrl);
        t->isCa = c.isCa;

        const Known* k = recall(*t, now);
        if (!k && i == 0 && staple && !revocationApplyOcsp(*t, staple, stapleLen, now)) k = recall(*t, now);
        if (k) {
            if (k->revoked) return REV_REVOKED;
            continue;
        }
        // Certificates that live for days are exempt: they expire sooner than a
        // revocation would take effect (CA/Browser Forum: up to 10 days).
        if (c.notAfter - c.notBefore <= 10 * 86400) continue;
        return t->ocspUrl[0] || t->crlUrl[0] ? REV_NEED : REV_NO_SOURCE;
    }
    return REV_GOOD;
}
