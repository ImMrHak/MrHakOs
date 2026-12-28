#include <tor_verify.hpp>

// v3 identity fingerprints from Tor's src/app/config/auth_dirs.inc.
static const char* const AUTHORITY_IDS[TOR_AUTHORITY_TOTAL] = {
    "F533C81CEF0BC0267857C99B2F471ADF249FA232", // moria1
    "2F3DF9CA0E5D36F2685A2DA67184EB8DCB8CBA8C", // tor26
    "E8A9C45EDE6D711294FADF8E7951F4DE6CA56B58", // dizum
    "ED03BB616EB2F60BEC80151114BB25CEF515B226", // gabelmoo
    "0232AF901C31A04EE9848595AF9BB7620D4C5B2E", // dannenberg
    "49015F787433103580E3B66A1707A00E60F2D15B", // maatuska
    "23D15D965BC35114467363C165C4F724B64B4F66", // longclaw
    "70849B868D606BAECFB6128C5E3D782029AA394F", // faravahar
    "E30CF7B3DFA63FBDC5FC9E46EC75C543AB6D7403", // sekhmet
};

// ---------------------------------------------------------------------------
// Text helpers
// ---------------------------------------------------------------------------
static uint32_t length(const char* s) { uint32_t n = 0; while (s[n]) n++; return n; }
static bool prefix(const char* s, const char* p) { while (*p) if (*s++ != *p++) return false; return true; }

// Find a line beginning with `key` in [from, end); null if absent.
static const char* findLine(const char* from, const char* end, const char* key) {
    uint32_t n = length(key);
    for (const char* p = from; p + n <= end;) {
        if (prefix(p, key)) return p;
        while (p < end && *p != '\n') p++;
        p++;
    }
    return nullptr;
}

static int hexVal(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}
static bool hex20(const char* s, uint8_t out[20]) {
    for (int i = 0; i < 20; i++) {
        int hi = hexVal(s[2 * i]);
        int lo = hi < 0 ? -1 : hexVal(s[2 * i + 1]);
        if (lo < 0) return false;
        out[i] = static_cast<uint8_t>(hi << 4 | lo);
    }
    return true;
}

// Decode the PEM object that must start exactly at p. Returns its length or 0.
static uint32_t pemDecode(const char* p, const char* end, uint8_t* out, uint32_t cap) {
    if (end - p < 11 || !prefix(p, "-----BEGIN ")) return 0;
    while (p < end && *p != '\n') p++;
    uint32_t acc = 0, bits = 0, n = 0;
    for (; p < end && *p != '-'; p++) {
        int v;
        char c = *p;
        if (c >= 'A' && c <= 'Z') v = c - 'A';
        else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
        else if (c >= '0' && c <= '9') v = c - '0' + 52;
        else if (c == '+') v = 62;
        else if (c == '/') v = 63;
        else if (c == '=' || c == '\n' || c == '\r') continue;
        else return 0;
        acc = (acc << 6) | static_cast<uint32_t>(v);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n >= cap) return 0;
            out[n++] = static_cast<uint8_t>(acc >> bits);
        }
    }
    return p < end ? n : 0;
}

int64_t torParseTime(const char* s) {
    static const char shape[] = "dddd-dd-dd dd:dd:dd";
    for (int i = 0; shape[i]; i++) {
        if (shape[i] == 'd' ? (s[i] < '0' || s[i] > '9') : s[i] != shape[i]) return 0;
    }
    int f[6]; const int at[6] = {0, 5, 8, 11, 14, 17};
    for (int i = 0; i < 6; i++) {
        f[i] = 0;
        for (int j = 0; j < (i ? 2 : 4); j++) f[i] = f[i] * 10 + (s[at[i] + j] - '0');
    }
    if (f[1] < 1 || f[1] > 12 || f[2] < 1 || f[2] > 31) return 0;
    // Days since 1970-01-01 in the proleptic Gregorian calendar.
    int y = f[0] - (f[1] <= 2);
    int era = y / 400, yoe = y - era * 400;
    int doy = (153 * (f[1] + (f[1] > 2 ? -3 : 9)) + 2) / 5 + f[2] - 1;
    int64_t days = static_cast<int64_t>(era) * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
    return days * 86400 + f[3] * 3600 + f[4] * 60 + f[5];
}

// ---------------------------------------------------------------------------
// Keys and signatures
// ---------------------------------------------------------------------------
struct RsaKey {
    uint8_t der[600];
    uint32_t derLen;
    const uint8_t* n;
    uint32_t nLen;
    uint32_t e;
    uint8_t digest[20]; // SHA-1 of the DER encoding, how Tor names keys
};

static bool derItem(const uint8_t*& p, const uint8_t* end, uint8_t tag, uint32_t* len) {
    if (end - p < 2 || *p++ != tag) return false;
    uint32_t l = *p++;
    if (l & 0x80) {
        uint32_t c = l & 0x7f;
        if (c == 0 || c > 2 || end - p < static_cast<int>(c)) return false;
        l = 0;
        while (c--) l = (l << 8) | *p++;
    }
    if (static_cast<uint32_t>(end - p) < l) return false;
    *len = l;
    return true;
}

static bool parseKey(const char* pem, const char* end, RsaKey* k) {
    k->derLen = pemDecode(pem, end, k->der, sizeof(k->der));
    if (!k->derLen) return false;
    const uint8_t* p = k->der; const uint8_t* stop = p + k->derLen;
    uint32_t l;
    if (!derItem(p, stop, 0x30, &l) || !derItem(p, stop, 0x02, &l)) return false;
    k->n = p; k->nLen = l; p += l;
    if (k->nLen && k->n[0] == 0) { k->n++; k->nLen--; }
    if (!derItem(p, stop, 0x02, &l) || l == 0 || l > 4) return false;
    k->e = 0;
    while (l--) k->e = (k->e << 8) | *p++;
    sha1(k->der, k->derLen, k->digest);
    return true;
}

// Tor signs a bare digest with PKCS#1 v1.5 padding and no DigestInfo. Compare
// the whole block: 00 01 FF..FF 00 digest.
static bool checkSignature(const RsaKey& k, const char* pem, const char* end, const uint8_t* digest, uint32_t size = 20) {
    uint8_t sig[RSA_MAX_BYTES], em[RSA_MAX_BYTES];
    uint32_t len = pemDecode(pem, end, sig, sizeof(sig));
    if (!len || len != k.nLen || !rsa_public(k.n, k.nLen, k.e, sig, em)) return false;
    if (len < size + 11) return false;
    uint32_t pad = len - size - 1;
    uint8_t bad = em[0] | (em[1] ^ 1) | em[pad];
    for (uint32_t i = 2; i < pad; i++) bad |= em[i] ^ 0xff;
    for (uint32_t i = 0; i < size; i++) bad |= em[pad + 1 + i] ^ digest[i];
    return bad == 0;
}

static const char* nextLine(const char* p, const char* end) {
    while (p < end && *p != '\n') p++;
    return p < end ? p + 1 : end;
}

// Find a valid certificate binding identity -> signing key, and load that key.
static bool findSigningKey(const char* certs, const uint8_t identity[20], const uint8_t keyDigest[20],
                           int64_t now, RsaKey* signing) {
    static RsaKey idKey;
    static const char START[] = "dir-key-certificate-version ";
    const char* all = certs + length(certs);
    const char* c = findLine(certs, all, START);
    while (c) {
        const char* next = findLine(nextLine(c, all), all, START);
        const char* end = next ? next : all;
        const char* fp = findLine(c, end, "fingerprint ");
        const char* exp = findLine(c, end, "dir-key-expires ");
        const char* ik = findLine(c, end, "dir-identity-key\n");
        const char* sk = findLine(c, end, "dir-signing-key\n");
        const char* cs = findLine(c, end, "dir-key-certification\n");
        uint8_t claimed[20];
        if (fp && exp && ik && sk && cs && hex20(fp + 12, claimed) && crypto_equal(claimed, identity, 20) &&
            torParseTime(exp + 16) > now &&
            parseKey(nextLine(ik, end), end, &idKey) && crypto_equal(idKey.digest, identity, 20) &&
            parseKey(nextLine(sk, end), end, signing) && crypto_equal(signing->digest, keyDigest, 20)) {
            uint8_t digest[20];
            const char* body = nextLine(cs, end);
            sha1(reinterpret_cast<const uint8_t*>(c), static_cast<uint32_t>(body - c), digest);
            if (checkSignature(idKey, body, end, digest)) return true;
        }
        c = next;
    }
    return false;
}

static const char SIG_LINE[] = "directory-signature ";
static const uint32_t SIG_LINE_LEN = sizeof(SIG_LINE) - 1;

static void hashMore(ConsensusHasher* h, const uint8_t* d, uint32_t n) { if (h->micro) sha256_update(&h->sha256, d, n); else sha1_update(&h->sha1, d, n); }
void consensusHashInit(ConsensusHasher* h, bool micro) {
    h->micro = micro;
    sha1_init(&h->sha1);
    sha256_init(&h->sha256);
    h->sealed = false;
    h->overflow = false;
    h->matched = 0;
    h->lineStart = true;
    h->tailLen = 0;
    h->tail[0] = '\0';
}

// The signed text runs up to and including the space after the first
// "directory-signature" keyword.
void consensusHashFeed(ConsensusHasher* h, const uint8_t* data, uint32_t len) {
    uint32_t from = 0;
    for (uint32_t i = 0; i < len; i++) {
        char ch = static_cast<char>(data[i]);
        if (h->sealed) {
            if (h->tailLen < sizeof(h->tail) - 1) h->tail[h->tailLen++] = ch;
            else h->overflow = true;
            continue;
        }
        if (h->lineStart && ch == SIG_LINE[h->matched]) {
            if (++h->matched == SIG_LINE_LEN) {
                hashMore(h, data + from, i + 1 - from);
                if (h->micro) sha256_final(&h->sha256, h->digest); else sha1_final(&h->sha1, h->digest);
                h->sealed = true;
                for (uint32_t j = 0; j < SIG_LINE_LEN; j++) h->tail[h->tailLen++] = SIG_LINE[j];
            }
            continue;
        }
        h->matched = 0;
        h->lineStart = (ch == '\n');
    }
    if (!h->sealed) hashMore(h, data + from, len - from);
    h->tail[h->tailLen] = '\0';
}

int consensusCountSignatures(const ConsensusHasher* h, const char* certs, int64_t now) {
    static RsaKey key;
    if (!h->sealed || h->overflow) return 0;
    bool counted[TOR_AUTHORITY_TOTAL] = {};
    int good = 0;
    const char* end = h->tail + h->tailLen;
    for (const char* p = findLine(h->tail, end, SIG_LINE); p; p = findLine(nextLine(p, end), end, SIG_LINE)) {
        const char* f = p + SIG_LINE_LEN;
        if (h->micro) { if (!prefix(f, "sha256 ")) continue; f += 7; }
        uint8_t id[20], keyDigest[20];
        // "IDENTITY KEYDIGEST" means SHA-1; other algorithms name themselves first.
        if (end - f < 82 || !hex20(f, id) || f[40] != ' ' || !hex20(f + 41, keyDigest) || f[81] != '\n') continue;
        for (int a = 0; a < TOR_AUTHORITY_TOTAL; a++) {
            uint8_t known[20];
            hex20(AUTHORITY_IDS[a], known);
            if (counted[a] || !crypto_equal(known, id, 20)) continue;
            if (findSigningKey(certs, id, keyDigest, now, &key) && checkSignature(key, f + 82, end, h->digest, h->micro ? 32 : 20)) {
                counted[a] = true;
                good++;
            }
        }
    }
    return good;
}
