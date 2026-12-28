#include <roots.hpp>
#include <clock.hpp>
#include <crypto.hpp>
#include <filesystem.hpp>
#include <interrupts.hpp>
#include <ntp.hpp>
#include <serial.hpp>
#include <string.hpp>
#include <text.hpp>
#include <web.hpp>

void RootSet::release() {
    kfree(roots); kfree(keys);
    roots = nullptr; keys = nullptr;
    count = keyBytes = skipped = 0;
    pem.release();
}

// One line of certdata.txt at a time.
struct Lines {
    const char* p;
    const char* end;
    const char* line;
    uint32_t len;
    bool next() {
        if (p >= end) return false;
        line = p;
        while (p < end && *p != '\n') p++;
        len = static_cast<uint32_t>(p - line);
        if (p < end) p++;
        return true;
    }
    bool is(const char* prefix) const {
        uint32_t i = 0;
        for (; prefix[i]; i++) if (i >= len || line[i] != prefix[i]) return false;
        return true;
    }
    // \ooo lines up to END
    bool octal(uint8_t* out, uint32_t cap, uint32_t* n) {
        *n = 0;
        while (next()) {
            if (is("END")) return true;
            for (uint32_t i = 0; i + 3 < len + 0u; i += 4) {
                if (line[i] != '\\' || *n >= cap) return false;
                uint32_t v = 0;
                for (int k = 1; k < 4; k++) { if (line[i + k] < '0' || line[i + k] > '7') return false; v = v * 8 + static_cast<uint32_t>(line[i + k] - '0'); }
                out[(*n)++] = static_cast<uint8_t>(v);
            }
        }
        return false;
    }
};

static void addPem(Buffer& b, const char* label, const uint8_t* der, uint32_t n) {
    static const char B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    appendFormat(b, "# %s\n-----BEGIN CERTIFICATE-----\n", label);
    char line[66];
    uint32_t at = 0;
    for (uint32_t i = 0; i < n; i += 3) {
        uint32_t left = n - i, v = static_cast<uint32_t>(der[i]) << 16;
        if (left > 1) v |= static_cast<uint32_t>(der[i + 1]) << 8;
        if (left > 2) v |= der[i + 2];
        line[at++] = B64[v >> 18]; line[at++] = B64[(v >> 12) & 63];
        line[at++] = left > 1 ? B64[(v >> 6) & 63] : '='; line[at++] = left > 2 ? B64[v & 63] : '=';
        if (at == 64 || left <= 3) { line[at++] = '\n'; b.append(line, at); at = 0; }
    }
    b.append("-----END CERTIFICATE-----\n");
}

static const uint32_t MAX_ROOTS = 400, DER_MAX = 8192;

const char* rootsParse(const char* text, uint32_t len, RootSet* out) {
    static const char* const BAD = "the downloaded list is damaged";
    struct Pending { uint8_t der[DER_MAX]; uint32_t derLen; char label[128]; int64_t distrust; uint8_t issuer[1024], serial[64]; uint32_t issuerLen, serialLen; bool ready; };
    Pending* c = static_cast<Pending*>(kmalloc(sizeof(Pending)));
    out->roots = static_cast<CaRoot*>(kmalloc(sizeof(CaRoot) * MAX_ROOTS));
    out->keys = static_cast<uint8_t*>(kmalloc(MAX_ROOTS * RSA_MAX_BYTES));
    if (!c || !out->roots || !out->keys) { kfree(c); return "not enough memory"; }
    c->ready = false;
    Lines l = {text, text + len, nullptr, 0};
    const char* problem = nullptr;
    bool inCert = false, inTrust = false, match = false;
    uint8_t field[1024];
    uint32_t n;
    while (!problem && l.next()) {
        if (l.is("CKA_CLASS CK_OBJECT_CLASS ")) {
            inCert = l.is("CKA_CLASS CK_OBJECT_CLASS CKO_CERTIFICATE");
            inTrust = l.is("CKA_CLASS CK_OBJECT_CLASS CKO_NSS_TRUST") || l.is("CKA_CLASS CK_OBJECT_CLASS CKO_TRUST");
            match = inTrust && c->ready;
            if (inCert) { c->ready = false; c->derLen = 0; c->distrust = 0; c->label[0] = '\0'; }
        } else if (inCert && l.is("CKA_LABEL UTF8 \"")) {
            uint32_t k = 0;
            for (uint32_t i = 16; i < l.len && l.line[i] != '"' && k + 1 < sizeof(c->label); i++) c->label[k++] = l.line[i];
            c->label[k] = '\0';
        } else if (inCert && l.is("CKA_VALUE MULTILINE_OCTAL")) {
            if (!l.octal(c->der, DER_MAX, &c->derLen)) problem = BAD;
        } else if (inCert && l.is("CKA_NSS_SERVER_DISTRUST_AFTER MULTILINE_OCTAL")) {
            Span t = {field + 2, 0};
            if (!l.octal(field + 2, 40, &n)) { problem = BAD; break; }
            field[0] = 0x17; field[1] = static_cast<uint8_t>(n);
            t.p = field; t.n = n + 2;
            if (!derTime(t, &c->distrust)) problem = BAD;
        } else if (l.is("CKA_ISSUER MULTILINE_OCTAL") || l.is("CKA_SERIAL_NUMBER MULTILINE_OCTAL")) {
            bool issuer = l.is("CKA_ISSUER");
            if (!l.octal(field, issuer ? sizeof(c->issuer) : sizeof(c->serial), &n)) { problem = BAD; break; }
            if (inCert) {
                memcpy(issuer ? c->issuer : c->serial, field, n);
                (issuer ? c->issuerLen : c->serialLen) = n;
                c->ready = true;
            } else if (match) {
                // The trust record must be about the certificate before it.
                match = issuer ? spanEqual(Span{field, n}, Span{c->issuer, c->issuerLen}) : spanEqual(Span{field, n}, Span{c->serial, c->serialLen});
            }
        } else if (match && l.is("CKA_TRUST_SERVER_AUTH CK_TRUST ")) {
            bool trusted = l.is("CKA_TRUST_SERVER_AUTH CK_TRUST CKT_NSS_TRUSTED_DELEGATOR") || l.is("CKA_TRUST_SERVER_AUTH CK_TRUST CKT_TRUST_ANCHOR");
            static Cert cert;
            if (!trusted) continue;
            if (!x509Parse(Span{c->der, c->derLen}, &cert)) { out->skipped++; continue; }
            if (cert.key.type == KEY_NONE) { out->skipped++; continue; }
            if (out->count == MAX_ROOTS) { problem = BAD; break; }
            CaRoot& r = out->roots[out->count++];
            sha256(cert.subject.p, cert.subject.n, r.nameHash);
            r.type = cert.key.type;
            r.len = static_cast<uint16_t>(cert.key.len);
            r.exponent = cert.key.type == KEY_RSA ? cert.key.exponent : 0;
            r.offset = out->keyBytes;
            r.distrustAfter = c->distrust;
            memcpy(out->keys + out->keyBytes, cert.key.data, cert.key.len);
            out->keyBytes += cert.key.len;
            addPem(out->pem, c->label, c->der, c->derLen);
        }
    }
    kfree(c);
    return problem;
}

static bool contains(const TrustStore& s, const CaRoot& r, const uint8_t* keys) {
    for (uint32_t i = 0; i < s.count; i++)
        if (s.roots[i].len == r.len && crypto_equal(s.roots[i].nameHash, r.nameHash, 32) && crypto_equal(s.keys + s.roots[i].offset, keys + r.offset, r.len)) return true;
    return false;
}

const char* rootsCheck(const RootSet& fresh, const TrustStore& current) {
    TrustStore f = {fresh.roots, fresh.keys, fresh.count};
    uint32_t kept = 0;
    for (uint32_t i = 0; i < current.count; i++) if (contains(f, current.roots[i], current.keys)) kept++;
    // Mozilla removes a few authorities a year, never a third at once.
    if (fresh.count < 80 || kept * 3 < current.count * 2) return "the downloaded list looks wrong, keeping the current one";
    return nullptr;
}

static RootSet g_active;
static int64_t g_updated = 0;
static uint32_t g_added = 0, g_removed = 0, g_triedMs = 0;
static bool g_tried = false;

const char* rootsUpdate() {
    static char why[256];
    g_tried = true;
    g_triedMs = timerMillis();
    WebRequest q;
    q.url = "https://raw.githubusercontent.com/mozilla-firefox/firefox/refs/heads/release/security/nss/lib/ckfw/builtins/certdata.txt";
    q.follow = false;
    WebResult r;
    RootSet fresh;
    const char* problem = nullptr;
    if (!webFetch(q, &r)) {
        if (interruptRequested()) g_tried = false; // a key was pressed: try again when idle
        copyText(why, sizeof(why), r.error); problem = why; }
    else if (r.status != 200) { formatText(why, sizeof(why), "the server answered with HTTP status %d", r.status); problem = why; }
    if (!problem) problem = rootsParse(r.body.text(), static_cast<uint32_t>(r.body.len), &fresh);
    r.release();
    if (!problem) problem = rootsCheck(fresh, x509Roots());
    if (problem) { fresh.release(); return problem; }

    TrustStore store = {fresh.roots, fresh.keys, fresh.count};
    const TrustStore& builtin = x509BuiltinRoots();
    g_added = g_removed = 0;
    for (uint32_t i = 0; i < fresh.count; i++) if (!contains(builtin, fresh.roots[i], fresh.keys)) g_added++;
    for (uint32_t i = 0; i < builtin.count; i++) if (!contains(store, builtin.roots[i], builtin.keys)) g_removed++;
    g_fs.mkdir("/etc/ssl/certs", true);
    g_fs.write("/etc/ssl/certs/ca-certificates.crt", fresh.pem.data, fresh.pem.len);
    fresh.pem.release();
    x509UseRoots(store);
    g_active.release();
    g_active = fresh;
    g_updated = clockUnixTime();
    Serial::writeString("[roots] authority list updated from Mozilla\n");
    return nullptr;
}

int64_t rootsUpdated() { return g_updated ? g_updated : buildTime() + 86400; }
bool rootsAreBuiltin() { return g_updated == 0; }
uint32_t rootsAdded() { return g_added; }
uint32_t rootsRemoved() { return g_removed; }
bool rootsUpdateDue() {
    int64_t age = clockUnixTime() - rootsUpdated();
    return age > 30 * 86400 && (!g_tried || timerMillis() - g_triedMs > 6u * 3600000u);
}
