#include <x509.hpp>
#include <crypto.hpp>
#include <text.hpp>
#include <tor_verify.hpp> // torParseTime

#include "ca_roots.inc"
#ifdef X509_TEST_ROOT
#include X509_TEST_ROOT // tests only: replaces the root list
#define CA_KEY_DATA TEST_KEY_DATA
#define CA_ROOTS TEST_ROOTS
#endif

static const TrustStore BUILTIN = {CA_ROOTS, CA_KEY_DATA, sizeof(CA_ROOTS) / sizeof(CA_ROOTS[0])};
static TrustStore g_updated; // empty until an update is installed
const TrustStore& x509BuiltinRoots() { return BUILTIN; }
const TrustStore& x509Roots() { return g_updated.count ? g_updated : BUILTIN; }
void x509UseRoots(const TrustStore& store) { g_updated = store; }

static const int MAX_DEPTH = 6;       // certificates below the root
static const int MAX_SIGNATURES = 24; // bounds the work a hostile chain can cause

// ---------------------------------------------------------------------------
// DER
// ---------------------------------------------------------------------------
bool spanEqual(Span a, Span b) { return a.n == b.n && crypto_equal(a.p, b.p, a.n); }
template <uint32_t N> static bool isBytes(Span a, const uint8_t (&b)[N]) { return a.n == N && crypto_equal(a.p, b, N); }

// Take the next element. value = contents, whole (optional) = header included.
bool derTake(Span& in, uint8_t* tag, Span* value, Span* whole) {
    if (in.n < 2) return false;
    const uint8_t* start = in.p;
    uint32_t pos = 2, len = in.p[1];
    if ((in.p[0] & 0x1f) == 0x1f) return false; // multi-byte tags are not used
    if (len & 0x80) {
        uint32_t c = len & 0x7f;
        if (c == 0 || c > 3 || in.n < 2 + c) return false;
        len = 0;
        for (uint32_t i = 0; i < c; i++) len = (len << 8) | in.p[pos++];
        if (len < 0x80 || (c > 1 && len >> (8 * (c - 1)) == 0)) return false; // not minimal
    }
    if (in.n - pos < len) return false;
    *tag = in.p[0];
    value->p = in.p + pos;
    value->n = len;
    if (whole) { whole->p = start; whole->n = pos + len; }
    in.p += pos + len;
    in.n -= pos + len;
    return true;
}
bool derExpect(Span& in, uint8_t tag, Span* value, Span* whole) {
    uint8_t t;
    return derTake(in, &t, value, whole) && t == tag;
}

// ---------------------------------------------------------------------------
// Certificates
// ---------------------------------------------------------------------------
static const uint8_t OID_RSA[] = {0x2a,0x86,0x48,0x86,0xf7,0x0d,0x01,0x01,0x01};
static const uint8_t OID_RSA_SIG[] = {0x2a,0x86,0x48,0x86,0xf7,0x0d,0x01,0x01}; // + 0b/0c/0d
static const uint8_t OID_EC[] = {0x2a,0x86,0x48,0xce,0x3d,0x02,0x01};
static const uint8_t OID_EC_SIG[] = {0x2a,0x86,0x48,0xce,0x3d,0x04,0x03};       // + 02/03/04
static const uint8_t OID_P256[] = {0x2a,0x86,0x48,0xce,0x3d,0x03,0x01,0x07};
static const uint8_t OID_P384[] = {0x2b,0x81,0x04,0x00,0x22};
static const uint8_t OID_SERVER_AUTH[] = {0x2b,0x06,0x01,0x05,0x05,0x07,0x03,0x01};
static const uint8_t OID_OCSP_SIGNING[] = {0x2b,0x06,0x01,0x05,0x05,0x07,0x03,0x09};
static const uint8_t OID_AUTHORITY_INFO[] = {0x2b,0x06,0x01,0x05,0x05,0x07,0x01,0x01};
static const uint8_t OID_AD_OCSP[] = {0x2b,0x06,0x01,0x05,0x05,0x07,0x30,0x01};
static const uint8_t OID_ANY_EKU[] = {0x55,0x1d,0x25,0x00};

SigAlg derSigAlg(Span alg) {
    Span oid, param;
    if (!derExpect(alg, 0x06, &oid)) return SIG_UNKNOWN;
    if (oid.n == 9 && crypto_equal(oid.p, OID_RSA_SIG, 8)) {
        if (!derExpect(alg, 0x05, &param) || param.n || alg.n) return SIG_UNKNOWN;
        if (oid.p[8] == 0x0b) return SIG_RSA256;
        if (oid.p[8] == 0x0c) return SIG_RSA384;
        if (oid.p[8] == 0x0d) return SIG_RSA512;
    }
    if (oid.n == 8 && crypto_equal(oid.p, OID_EC_SIG, 7) && alg.n == 0) {
        if (oid.p[7] == 0x02) return SIG_EC256;
        if (oid.p[7] == 0x03) return SIG_EC384;
        if (oid.p[7] == 0x04) return SIG_EC512;
    }
    return SIG_UNKNOWN;
}

bool derTime(Span& in, int64_t* out) {
    uint8_t tag;
    Span v;
    if (!derTake(in, &tag, &v)) return false;
    char text[] = "0000-00-00 00:00:00";
    uint32_t i = 0;
    if (tag == 0x17 && v.n == 13) {              // UTCTime: 50..99 means 19xx
        text[0] = v.p[0] >= '5' ? '1' : '2';
        text[1] = v.p[0] >= '5' ? '9' : '0';
    } else if (tag == 0x18 && v.n == 15) {       // GeneralizedTime
        text[0] = static_cast<char>(v.p[0]);
        text[1] = static_cast<char>(v.p[1]);
        i = 2;
    } else return false;
    static const uint8_t at[12] = {2, 3, 5, 6, 8, 9, 11, 12, 14, 15, 17, 18};
    for (int k = 0; k < 12; k++) text[at[k]] = static_cast<char>(v.p[i++]);
    if (v.p[i] != 'Z') return false;
    for (int k = 0; k < 19; k++) if (text[k] == 0) return false;
    *out = torParseTime(text);
    return *out != 0;
}

static bool parseKey(Span spki, PublicKey* key) {
    Span alg, oid, bits;
    key->type = KEY_NONE;
    if (!derExpect(spki, 0x30, &alg) || !derExpect(spki, 0x03, &bits) || spki.n || !derExpect(alg, 0x06, &oid)) return false;
    if (bits.n < 2 || bits.p[0] != 0) return false;
    bits.p++; bits.n--;
    if (isBytes(oid, OID_RSA)) {
        Span seq, n, e;
        if (!derExpect(bits, 0x30, &seq) || !derExpect(seq, 0x02, &n) || !derExpect(seq, 0x02, &e) || seq.n) return false;
        if (n.n < 2 || (n.p[0] & 0x80) || e.n == 0 || e.n > 4 || (e.p[0] & 0x80)) return false;
        if (n.p[0] == 0) { n.p++; n.n--; }
        key->exponent = 0;
        for (uint32_t i = 0; i < e.n; i++) key->exponent = (key->exponent << 8) | e.p[i];
        if (n.n < 256 || n.n > RSA_MAX_BYTES) return true; // valid but unusable
        key->type = KEY_RSA;
        key->data = n.p;
        key->len = n.n;
    } else if (isBytes(oid, OID_EC)) {
        Span curve;
        if (!derExpect(alg, 0x06, &curve)) return false;
        uint32_t z = isBytes(curve, OID_P256) ? 32 : (isBytes(curve, OID_P384) ? 48 : 0);
        if (z == 0) return true;
        if (bits.n != 1 + 2 * z || bits.p[0] != 0x04) return false;
        key->type = z == 32 ? KEY_P256 : KEY_P384;
        key->data = bits.p + 1;
        key->len = 2 * z;
    }
    return true;
}

static bool isHttp(Span url) {
    static const char HTTP[] = "http://";
    return url.n > 7 && crypto_equal(url.p, reinterpret_cast<const uint8_t*>(HTTP), 7);
}

// authorityInfoAccess: SEQUENCE OF { method, location }. Informational, so
// anything odd is skipped rather than failing the certificate.
static void parseAuthorityInfo(Cert* c, Span v) {
    Span seq, item, oid, url;
    uint8_t tag;
    if (!derExpect(v, 0x30, &seq)) return;
    while (seq.n && derExpect(seq, 0x30, &item)) {
        if (derExpect(item, 0x06, &oid) && derTake(item, &tag, &url) && tag == 0x86 &&
            isBytes(oid, OID_AD_OCSP) && isHttp(url) && !c->ocspUrl.p) c->ocspUrl = url;
    }
}

// cRLDistributionPoints: take the first http address that covers all reasons.
static void parseCrlPoints(Cert* c, Span v) {
    Span seq, point, name, full, url;
    uint8_t tag;
    if (!derExpect(v, 0x30, &seq)) return;
    while (seq.n && derExpect(seq, 0x30, &point)) {
        if (!derExpect(point, 0xa0, &name) || point.n || !derExpect(name, 0xa0, &full)) continue;
        while (full.n && derTake(full, &tag, &url))
            if (tag == 0x86 && isHttp(url) && !c->crlUrl.p) c->crlUrl = url;
    }
}

static bool parseExtension(Cert* c, uint8_t id, bool critical, Span v) {
    Span seq, item;
    uint8_t tag;
    switch (id) {
        case 19: // basicConstraints
            if (!derExpect(v, 0x30, &seq) || v.n) return false;
            if (seq.n && seq.p[0] == 0x01) {
                if (!derExpect(seq, 0x01, &item) || item.n != 1) return false;
                c->isCa = item.p[0] == 0xff;
            }
            if (seq.n) {
                if (!derExpect(seq, 0x02, &item) || seq.n || item.n == 0 || (item.p[0] & 0x80)) return false;
                c->pathLen = item.n == 1 ? item.p[0] : 127;
            }
            return true;
        case 15: // keyUsage
            if (!derExpect(v, 0x03, &item) || v.n || item.n < 2 || item.p[0] > 7) return false;
            c->hasKeyUsage = true;
            c->digitalSignature = (item.p[1] & 0x80) != 0;
            c->certSign = (item.p[1] & 0x04) != 0;
            return true;
        case 37: // extendedKeyUsage
            if (!derExpect(v, 0x30, &seq) || v.n || seq.n == 0) return false;
            c->hasEku = true;
            while (seq.n) {
                if (!derExpect(seq, 0x06, &item)) return false;
                if (isBytes(item, OID_SERVER_AUTH) || isBytes(item, OID_ANY_EKU)) c->serverAuth = true;
                if (isBytes(item, OID_OCSP_SIGNING)) c->ocspSigning = true;
            }
            return true;
        case 17: // subjectAltName
            return derExpect(v, 0x30, &c->altNames) && v.n == 0;
        case 30: // nameConstraints
            if (!derExpect(v, 0x30, &seq) || v.n || seq.n == 0) return false;
            while (seq.n) {
                if (!derTake(seq, &tag, &item)) return false;
                if (tag == 0xa0 && !c->permitted.p) c->permitted = item;
                else if (tag == 0xa1 && !c->excluded.p) c->excluded = item;
                else return false;
            }
            return true;
        case 31:
            parseCrlPoints(c, v);
            return true;
        case 32: // certificatePolicies: informational here
            return true;
        default:
            if (critical) c->unknownCritical = true;
            return true;
    }
}

bool x509Parse(Span der, Cert* c) {
    Span cert, tbs, v, alg, outerAlg, validity, spki, exts;
    *c = Cert();
    c->pathLen = -1;
    if (!derExpect(der, 0x30, &cert) || der.n) return false;
    if (!derExpect(cert, 0x30, &tbs, &c->tbs) || !derExpect(cert, 0x30, &outerAlg) ||
        !derExpect(cert, 0x03, &c->signature) || cert.n) return false;
    if (c->signature.n < 2 || c->signature.p[0] != 0) return false;
    c->signature.p++; c->signature.n--;

    // Version 3 only: older ones cannot carry subjectAltName or CA rights.
    if (!derExpect(tbs, 0xa0, &v) || v.n != 3 || v.p[0] != 0x02 || v.p[1] != 1 || v.p[2] != 2) return false;
    if (!derExpect(tbs, 0x02, &c->serial) || !derExpect(tbs, 0x30, &alg) || !spanEqual(alg, outerAlg)) return false;
    c->alg = derSigAlg(alg);
    if (!derExpect(tbs, 0x30, &v, &c->issuer) || !derExpect(tbs, 0x30, &validity)) return false;
    if (!derTime(validity, &c->notBefore) || !derTime(validity, &c->notAfter) || validity.n) return false;
    if (!derExpect(tbs, 0x30, &v, &c->subject) || !derExpect(tbs, 0x30, &spki) || !parseKey(spki, &c->key)) return false;

    uint8_t seen[32];
    int seenCount = 0;
    while (tbs.n) {
        uint8_t tag;
        if (!derTake(tbs, &tag, &v)) return false;
        if (tag == 0x81 || tag == 0x82) continue; // unique identifiers, unused
        if (tag != 0xa3 || tbs.n || !derExpect(v, 0x30, &exts) || v.n) return false;
        while (exts.n) {
            Span ext, oid, value;
            bool critical = false;
            if (!derExpect(exts, 0x30, &ext) || !derExpect(ext, 0x06, &oid)) return false;
            if (ext.n && ext.p[0] == 0x01) {
                Span b;
                if (!derExpect(ext, 0x01, &b) || b.n != 1) return false;
                critical = b.p[0] != 0;
            }
            if (!derExpect(ext, 0x04, &value) || ext.n) return false;
            if (oid.n == 3 && oid.p[0] == 0x55 && oid.p[1] == 0x1d) {
                uint8_t id = oid.p[2];
                for (int i = 0; i < seenCount; i++) if (seen[i] == id) return false; // duplicate
                if (seenCount == 32) return false;
                seen[seenCount++] = id;
                if (!parseExtension(c, id, critical, value)) return false;
            } else if (isBytes(oid, OID_AUTHORITY_INFO)) {
                parseAuthorityInfo(c, value);
            } else if (critical) {
                c->unknownCritical = true;
            }
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// Names
// ---------------------------------------------------------------------------
static uint8_t lower(uint8_t c) { return c >= 'A' && c <= 'Z' ? static_cast<uint8_t>(c + 32) : c; }
static bool sameText(const uint8_t* a, const uint8_t* b, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) if (lower(a[i]) != lower(b[i])) return false;
    return true;
}

bool x509ParseIpv4(const char* s, uint8_t out[4]) {
    for (int i = 0; i < 4; i++) {
        uint32_t v = 0, digits = 0;
        while (*s >= '0' && *s <= '9' && digits < 4) { v = v * 10 + static_cast<uint32_t>(*s++ - '0'); digits++; }
        if (digits == 0 || digits > 3 || v > 255) return false;
        out[i] = static_cast<uint8_t>(v);
        if (i < 3 && *s++ != '.') return false;
    }
    return *s == '\0';
}

bool x509IsAddress(const char* host) {
    uint8_t ip[16];
    return x509ParseIpv4(host, ip) || parseIpv6Bytes(host, ip);
}

// The name being verified: a DNS name or an IP address.
struct HostName {
    Span dns;
    uint8_t ip[16];
    uint32_t ipLen;
    bool isIp;
};

static bool dnsMatches(Span pattern, Span host) {
    if (pattern.n == 0) return false;
    if (pattern.n > 2 && pattern.p[0] == '*' && pattern.p[1] == '.') {
        // "*" stands for exactly one whole leftmost label, and never for a
        // direct child of a top-level domain.
        uint32_t label = 0, dots = 0;
        while (label < host.n && host.p[label] != '.') label++;
        for (uint32_t i = 2; i < pattern.n; i++) {
            if (pattern.p[i] == '*') return false;
            if (pattern.p[i] == '.') dots++;
        }
        if (label == 0 || dots == 0) return false;
        Span rest = {pattern.p + 1, pattern.n - 1};
        return host.n - label == rest.n && sameText(host.p + label, rest.p, rest.n);
    }
    return pattern.n == host.n && sameText(pattern.p, host.p, host.n);
}

static bool certNamesHost(const Cert& c, const HostName& h) {
    Span names = c.altNames;
    while (names.n) {
        uint8_t tag;
        Span v;
        if (!derTake(names, &tag, &v)) return false;
        if (tag == 0x82 && !h.isIp && dnsMatches(v, h.dns)) return true;
        if (tag == 0x87 && h.isIp && v.n == h.ipLen && crypto_equal(v.p, h.ip, h.ipLen)) return true;
    }
    return false;
}

// Does the host fall in the subtree list? *any reports whether the list has
// entries of the host's kind. Returns false on malformed input via *ok.
static bool inSubtrees(Span list, const HostName& h, bool* any, bool* ok) {
    bool inside = false;
    while (list.n) {
        Span sub, v;
        uint8_t tag;
        if (!derExpect(list, 0x30, &sub) || !derTake(sub, &tag, &v) || sub.n) { *ok = false; return false; }
        if (tag == 0x82 && !h.isIp) {
            *any = true;
            if (v.n && v.p[0] == '.') { v.p++; v.n--; } // seen in practice
            if (v.n == 0) inside = true;
            else if (v.n <= h.dns.n && sameText(h.dns.p + h.dns.n - v.n, v.p, v.n) &&
                     (v.n == h.dns.n || h.dns.p[h.dns.n - v.n - 1] == '.')) inside = true;
        } else if (tag == 0x87 && h.isIp) {
            *any = true;
            if (v.n != 8 && v.n != 32) { *ok = false; return false; }
            bool match = v.n == 2 * h.ipLen;
            for (uint32_t i = 0; match && i < h.ipLen; i++) if ((h.ip[i] ^ v.p[i]) & v.p[h.ipLen + i]) match = false;
            if (match) inside = true;
        }
    }
    return inside;
}

// Constraints on other name types need no check: only the host name is relied on.
static bool constraintsAllow(const Cert& ca, const HostName& h) {
    bool any = false, ok = true;
    if (inSubtrees(ca.excluded, h, &any, &ok) || !ok) return false;
    any = false;
    bool inside = inSubtrees(ca.permitted, h, &any, &ok);
    return ok && (inside || !any);
}

// ---------------------------------------------------------------------------
// Chain building
// ---------------------------------------------------------------------------
bool x509Signed(Span m, SigAlg alg, Span s, const PublicKey& k) {
    switch (alg) {
        case SIG_RSA256: return rsa_pkcs1_verify(k, HASH_SHA256, m.p, m.n, s.p, s.n);
        case SIG_RSA384: return rsa_pkcs1_verify(k, HASH_SHA384, m.p, m.n, s.p, s.n);
        case SIG_RSA512: return rsa_pkcs1_verify(k, HASH_SHA512, m.p, m.n, s.p, s.n);
        case SIG_EC256:  return ecdsa_verify(k, HASH_SHA256, m.p, m.n, s.p, s.n);
        case SIG_EC384:  return ecdsa_verify(k, HASH_SHA384, m.p, m.n, s.p, s.n);
        case SIG_EC512:  return ecdsa_verify(k, HASH_SHA512, m.p, m.n, s.p, s.n);
        default:         return false;
    }
}
static bool signedBy(const Cert& c, const PublicKey& k) { return x509Signed(c.tbs, c.alg, c.signature, k); }

struct Search {
    CertChain& chain;
    int budget;
    int64_t now;
    HostName host;
    const char* reason; // the most telling failure so far
};

static const char* const R_UNTRUSTED = "was not issued by a trusted authority";

// Extend the path upwards from certs[i]; depth counts CA certificates below it.
static bool climb(Search& s, int i, int depth) {
    Cert* certs = s.chain.certs;
    const TrustStore& store = x509Roots();
    const Cert& c = certs[i];
    if (s.chain.pathLength == 8) return false;
    s.chain.path[s.chain.pathLength++] = i;
    uint8_t issuer[32];
    sha256(c.issuer.p, c.issuer.n, issuer);
    for (uint32_t r = 0; r < store.count; r++) {
        const CaRoot& root = store.roots[r];
        if (!crypto_equal(root.nameHash, issuer, 32)) continue;
        PublicKey k = {root.type, store.keys + root.offset, root.len, root.exponent};
        if (s.budget-- <= 0) break;
        if (!signedBy(c, k)) { s.reason = "has an invalid signature"; continue; }
        if (root.distrustAfter && certs[0].notBefore > root.distrustAfter) {
            s.reason = "comes from an authority that is no longer trusted";
            continue;
        }
        s.chain.rootKey = k;
        return true;
    }
    for (int j = 1; depth < MAX_DEPTH && j < s.chain.count; j++) {
        Cert& ca = certs[j];
        if (ca.used || !spanEqual(ca.subject, c.issuer)) continue;
        if (!ca.isCa || (ca.hasKeyUsage && !ca.certSign) || (ca.pathLen >= 0 && depth > ca.pathLen) ||
            ca.unknownCritical || (ca.hasEku && !ca.serverAuth)) {
            s.reason = "was signed by a certificate that may not issue others";
            continue;
        }
        if (s.now < ca.notBefore || s.now > ca.notAfter) { s.reason = "has an expired issuer (or this PC's clock is wrong)"; continue; }
        if (!constraintsAllow(ca, s.host)) { s.reason = "comes from an authority not allowed to cover this site"; continue; }
        if (s.budget-- <= 0) break;
        if (!signedBy(c, ca.key)) { s.reason = "has an invalid signature"; continue; }
        ca.used = true;
        // A CA that only re-issues itself does not count towards path length.
        if (climb(s, j, depth + (spanEqual(ca.subject, ca.issuer) ? 0 : 1))) return true;
        ca.used = false;
    }
    s.chain.pathLength--;
    return false;
}

static const char* const R_MALFORMED = "is malformed";

const char* x509ParseChain(const uint8_t* body, uint32_t len, bool tls13, CertChain* chain) {
    chain->count = 0;
    chain->pathLength = 0;
    chain->leafExtensions = nullptr;
    chain->leafExtensionsLen = 0;
    if (tls13) { // certificate_request_context, empty for servers
        if (len < 1 || body[0] != 0) return R_MALFORMED;
        body++;
        len--;
    }
    if (len < 3) return R_MALFORMED;
    uint32_t total = (static_cast<uint32_t>(body[0]) << 16) | (static_cast<uint32_t>(body[1]) << 8) | body[2];
    if (total != len - 3) return R_MALFORMED;
    for (uint32_t at = 3; at < len;) {
        if (len - at < 3) return R_MALFORMED;
        uint32_t n = (static_cast<uint32_t>(body[at]) << 16) | (static_cast<uint32_t>(body[at + 1]) << 8) | body[at + 2];
        at += 3;
        if (n == 0 || len - at < n) return R_MALFORMED;
        Span der = {body + at, n};
        bool leaf = der.p == body + 6;
        at += n;
        if (tls13) {
            if (len - at < 2) return R_MALFORMED;
            uint32_t ext = (static_cast<uint32_t>(body[at]) << 8) | body[at + 1];
            at += 2;
            if (len - at < ext) return R_MALFORMED;
            if (leaf) { chain->leafExtensions = body + at; chain->leafExtensionsLen = ext; }
            at += ext;
        }
        if (chain->count == CHAIN_MAX) continue;
        // Extra certificates that make no sense are ignored; the leaf must parse.
        if (x509Parse(der, &chain->certs[chain->count])) chain->count++;
        else if (leaf) return R_MALFORMED;
    }
    return chain->count ? nullptr : "is missing";
}

const char* x509VerifyServer(CertChain& chain, const char* host, int64_t now, PublicKey* leafKey) {
    Search s = {chain, MAX_SIGNATURES, now, HostName(), R_UNTRUSTED};
    leafKey->type = KEY_NONE;
    chain.pathLength = 0;

    uint32_t hostLen = 0;
    while (host[hostLen]) hostLen++;
    if (hostLen && host[hostLen - 1] == '.') hostLen--;
    if (hostLen == 0) return "cannot be checked without a site name";
    s.host.ipLen = x509ParseIpv4(host, s.host.ip) ? 4 : parseIpv6Bytes(host, s.host.ip) ? 16 : 0;
    s.host.isIp = s.host.ipLen != 0;
    s.host.dns.p = reinterpret_cast<const uint8_t*>(host);
    s.host.dns.n = hostLen;
    if (now == 0) return "cannot be checked: this PC's clock is not readable";

    const Cert& leaf = chain.certs[0];
    if (now < leaf.notBefore) return "is not valid yet (or this PC's clock is wrong)";
    if (now > leaf.notAfter) return "has expired (or this PC's clock is wrong)";
    if (!certNamesHost(leaf, s.host)) return "belongs to a different site";
    if (leaf.unknownCritical || (leaf.hasEku && !leaf.serverAuth) || (leaf.hasKeyUsage && !leaf.digitalSignature))
        return "is not meant for web sites";
    if (leaf.key.type == KEY_NONE) return "uses a weak or unsupported key";
    if (!climb(s, 0, 0)) return s.reason;
    *leafKey = leaf.key;
    return nullptr;
}

bool x509VerifyTlsSignature(const PublicKey& key, uint16_t scheme, bool tls12, const uint8_t* msg, uint32_t msgLen,
                            const uint8_t* sig, uint32_t sigLen) {
    bool ec = key.type == KEY_P256 || key.type == KEY_P384;
    switch (scheme) {
        // TLS 1.3 ties the hash to the curve; 1.2 allows any pairing.
        case 0x0403: return (tls12 ? ec : key.type == KEY_P256) && ecdsa_verify(key, HASH_SHA256, msg, msgLen, sig, sigLen);
        case 0x0503: return (tls12 ? ec : key.type == KEY_P384) && ecdsa_verify(key, HASH_SHA384, msg, msgLen, sig, sigLen);
        case 0x0804: return rsa_pss_verify(key, HASH_SHA256, msg, msgLen, sig, sigLen);
        case 0x0805: return rsa_pss_verify(key, HASH_SHA384, msg, msgLen, sig, sigLen);
        case 0x0806: return rsa_pss_verify(key, HASH_SHA512, msg, msgLen, sig, sigLen);
        // PKCS#1 v1.5 is forbidden for TLS 1.3 handshakes.
        case 0x0401: return tls12 && rsa_pkcs1_verify(key, HASH_SHA256, msg, msgLen, sig, sigLen);
        case 0x0501: return tls12 && rsa_pkcs1_verify(key, HASH_SHA384, msg, msgLen, sig, sigLen);
        case 0x0601: return tls12 && rsa_pkcs1_verify(key, HASH_SHA512, msg, msgLen, sig, sigLen);
        default:     return false;
    }
}
