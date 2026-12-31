#include <filesystem.hpp>
#include <crypto.hpp>
#include <interrupts.hpp>
#include <linux.hpp>
#include <nettools.hpp>
#include <page.hpp>
#include <pubkey.hpp>
#include <shell.hpp>
#include <string.hpp>
#include <text.hpp>
#include <users.hpp>
#include <web.hpp>
#include "pkg_key.inc"

// Installs programs made for Linux from the package servers of Alpine Linux: the real
// GCC, Python, Rust and so on. The list of packages is signed; it holds a checksum of
// each package's description, and that one of the files. Nothing unchecked is unpacked.
// Reference: the Alpine wiki on the apk format (three gzip parts: signature, control, data).

static const char SOURCE[] = "https://dl-cdn.alpinelinux.org/alpine/v3.25";
static const char HOME[] = "/var/lib/pkg";
static const char* const PARTS[] = {"main", "community"};
struct Pkg { const char *name, *version, *needs, *gives, *about, *sum; uint32_t size, room, nameLen, versionLen; uint8_t part, rank; bool in, wanted, asked; };
static Buffer g_lists[2];
static Pkg* g_all = nullptr;
static uint32_t g_count = 0;
static uint32_t* g_hash = nullptr;      // names and what packages give, to 1 + the package
struct Give { const char* text; uint32_t len, pkg; };
static Give* g_gives = nullptr;
static uint32_t g_giveCount = 0;
static const uint32_t SLOTS = 1u << 18;

static uint32_t wordLen(const char* s) { uint32_t n = 0; while (s[n] && s[n] != '\n' && s[n] != ' ' && s[n] != '=' && s[n] != '<' && s[n] != '>' && s[n] != '~') n++; return n; }
static uint32_t lineLen(const char* s) { uint32_t n = 0; while (s[n] && s[n] != '\n') n++; return n; }
static uint32_t hashOf(const char* s, uint32_t n) { uint32_t h = 2166136261u; while (n--) h = (h ^ static_cast<uint8_t>(*s++)) * 16777619u; return h; }
static void note(const char* s, uint32_t n, uint32_t pkg) {
    uint32_t at = hashOf(s, n) & (SLOTS - 1);
    while (g_hash[at]) at = (at + 1) & (SLOTS - 1);
    g_gives[g_giveCount] = {s, n, pkg};
    g_hash[at] = ++g_giveCount;
}
static Pkg* findPkg(const char* s, uint32_t n) { // by its name first, then by what it gives
    Pkg* best = nullptr;
    if (n == 7 && !memcmp(s, "/bin/sh", 7)) { s = "bash-binsh"; n = 10; }
    for (uint32_t at = hashOf(s, n) & (SLOTS - 1); g_hash[at]; at = (at + 1) & (SLOTS - 1)) {
        const Give& g = g_gives[g_hash[at] - 1];
        if (g.len != n || memcmp(g.text, s, n)) continue;
        Pkg* p = &g_all[g.pkg];
        if (p->nameLen == n && !memcmp(p->name, s, n)) return p;
        auto better = [](const Pkg* a, const Pkg* b) { return a->in != b->in ? a->in : a->wanted != b->wanted ? a->wanted : a->rank > b->rank; };
        if (!best || better(p, best)) best = p;
    }
    return best;
}

static bool fetch(const char* path, Buffer& out, uint32_t most, bool show);
static void sourceOf(char* out, uint32_t cap) {
    Buffer b;
    if (!g_fs.read("/etc/pkg.conf", b) && b.len > 7) { b.data[lineLen(b.data)] = '\0'; copyText(out, cap, b.data); } else copyText(out, cap, SOURCE);
    b.release();
}
static uint32_t g_shown = 0;
static const char* g_label = "";
static void showProgress(uint32_t got, uint32_t total) {
    if (!outIsTerminal() || timerMillis() - g_shown < 150) return;
    g_shown = timerMillis();
    if (total) out("\r%s  %u of %u MB (%u%%)\033[K", g_label, got >> 20, total >> 20, static_cast<uint32_t>(static_cast<uint64_t>(got) * 100 / total));
    else out("\r%s  %u MB\033[K", g_label, got >> 20);
}
static Mutex g_pkgLock;                 // the lists and the session belong to one at a time
static WebSession* g_session = nullptr;
static bool fetch(const char* path, Buffer& to, uint32_t most, bool show) {
    char url[512], base[256];
    sourceOf(base, sizeof(base));
    formatText(url, sizeof(url), "%s/%s", base, path);
    WebRequest q;
    q.url = url;
    q.maxBytes = most;
    q.follow = true;
    q.timeoutMs = 30000;
    q.session = g_session;
    if (show) q.progress = showProgress;
    WebResult* r = new WebResult;
    if (!r) return false;
    bool ok = webFetch(q, r) && r->status == 200;
    if (!ok) err("\r\033[Kpkg: %s: %s\n", url, r->error[0] ? r->error : r->status ? "the server does not have it" : "no answer");
    if (ok) { to.release(); to = r->body; r->body = Buffer(); }
    r->release();
    delete r;
    return ok;
}
static bool signedByAlpine(const uint8_t* sig, uint32_t sigLen, const uint8_t* text, size_t n) { // RSA with SHA-1, as apk does
    static const uint8_t KIND[] = {0x30, 0x21, 0x30, 0x09, 0x06, 0x05, 0x2B, 0x0E, 0x03, 0x02, 0x1A, 0x05, 0x00, 0x04, 0x14};
    if (sigLen != 512) return false;
    uint8_t* p = static_cast<uint8_t*>(kmalloc(512));
    uint8_t h[20];
    if (!p) return false;
    sha1(text, static_cast<uint32_t>(n), h);
    bool ok = rsa_public(KEY, 512, 65537, sig, p) && p[0] == 0 && p[1] == 1 && p[512 - 36] == 0 && !memcmp(p + 512 - 35, KIND, 15) && !memcmp(p + 512 - 20, h, 20);
    for (int i = 2; ok && i < 512 - 36; i++) if (p[i] != 0xFF) ok = false;
    kfree(p);
    return ok;
}

// ---- tar ----
struct TarItem { char path[512], link[512]; char type; const uint8_t* data; size_t size; uint32_t mode, uid, gid; int64_t time; };
static uint64_t octal(const uint8_t* s, int n) { uint64_t v = 0; for (; n-- && *s; s++) if (*s >= '0' && *s <= '7') v = v * 8 + *s - '0'; return v; }
static bool nextItem(const uint8_t* d, size_t n, size_t* at, TarItem* t) {
    char longPath[512] = "", longLink[512] = "";
    for (;;) {
        if (*at + 512 > n || !d[*at]) return false;
        const uint8_t* h = d + *at;
        t->size = octal(h + 124, 12);
        t->data = h + 512;
        t->type = static_cast<char>(h[156]);
        if (t->size > n - *at - 512) return false;
        *at += 512 + ((t->size + 511) & ~static_cast<size_t>(511));
        if (t->type == 'x') { // longer names: "LENGTH key=value\n"
            const char* s = reinterpret_cast<const char*>(t->data), *end = s + t->size;
            while (s < end) {
                uint32_t len = 0;
                const char* k = s;
                while (k < end && *k >= '0' && *k <= '9') len = len * 10 + static_cast<uint32_t>(*k++ - '0');
                if (!len || len > static_cast<size_t>(end - s) || k >= end) break;
                k++;
                char* to = startsWith(k, "path=") ? longPath : startsWith(k, "linkpath=") ? longLink : nullptr;
                if (to) { while (*k != '=') k++; k++; size_t m = static_cast<size_t>(s + len - 1 - k); if (m < 512) { memcpy(to, k, m); to[m] = '\0'; } }
                s += len;
            }
            continue;
        }
        if (t->type == 'g') continue;
        char prefix[156], name[101];
        memcpy(name, h, 100); name[100] = '\0';
        memcpy(prefix, h + 345, 155); prefix[155] = '\0';
        if (longPath[0]) copyText(t->path, sizeof(t->path), longPath); else formatText(t->path, sizeof(t->path), "%s%s%s", prefix, prefix[0] ? "/" : "", name);
        memcpy(t->link, h + 157, 100); t->link[100] = '\0';
        if (longLink[0]) copyText(t->link, sizeof(t->link), longLink);
        t->mode = static_cast<uint32_t>(octal(h + 100, 8) & 07777); t->uid = static_cast<uint32_t>(octal(h + 108, 8)); t->gid = static_cast<uint32_t>(octal(h + 116, 8)); t->time = static_cast<int64_t>(octal(h + 136, 12));
        return true;
    }
}
static bool goodPath(const char* p) { // stays inside the system
    for (const char* s = p; *s; s++) if ((s == p || s[-1] == '/') && s[0] == '.' && s[1] == '.' && (!s[2] || s[2] == '/')) return false;
    return p[0] && p[0] != '/';
}
static bool unpack(const uint8_t* d, size_t n, Buffer& names) {
    TarItem* t = new TarItem;
    if (!t) return false;
    size_t at = 0;
    bool ok = true;
    int work = 0;
    while (ok && nextItem(d, n, &at, t)) {
        if ((++work & 63) == 0) interruptRequested();
        if (t->path[0] == '.' && t->path[1] != '/' && !findText(t->path, "/")) continue; // .PKGINFO and the like
        size_t len = strlen(t->path);
        while (len && t->path[len - 1] == '/') t->path[--len] = '\0';
        if (!goodPath(t->path)) continue;
        char full[520];
        formatText(full, sizeof(full), "/%s", t->path);
        if (t->type == '5') { if (!g_fs.find(full)) { if (g_fs.mkdir(full, true)) ok = false; else g_fs.find(full)->mode = static_cast<uint16_t>(t->mode); } continue; }
        char dir[520];
        copyText(dir, sizeof(dir), full);
        for (size_t i = strlen(dir); i-- > 1;) if (dir[i] == '/') { dir[i] = '\0'; if (!g_fs.find(dir)) g_fs.mkdir(dir, true); break; }
        Node* old = g_fs.find(full, false);
        if (old && (old->special || old->dir)) continue;
        if (startsWith(full, "/etc/") && old && !old->link) continue; // settings stay as they are
        if (old) g_fs.remove(full, false);
        if (t->type == '2') { if (g_fs.symlink(t->link, full)) ok = false; }
        else if (t->type == '1') { if (!goodPath(t->link)) continue; char from[520]; formatText(from, sizeof(from), "/%s", t->link); if (g_fs.copy(from, full, false)) ok = false; }
        else if (t->type == '0' || !t->type) {
            if (g_fs.write(full, "", 0)) { ok = false; break; }
            Node* f = g_fs.find(full);
            if (t->size) {
                f->data.release();
                f->data.data = static_cast<char*>(kmallocAny(t->size + 1)); // exactly: they are large and stay as they are
                if (!f->data.data) { ok = false; break; }
                memcpy(f->data.data, t->data, t->size);
                f->data.data[t->size] = '\0';
                f->data.len = t->size; f->data.cap = t->size + 1;
            }
            f->mode = static_cast<uint16_t>(t->mode); f->mtime = t->time;
        } else continue;
        names.append(full); names.append("\n");
    }
    delete t;
    return ok;
}

// ---- The list of packages ----
static void readList(int part) {
    char* s = g_lists[part].data;
    while (s && *s) {
        Pkg p = {};
        p.part = static_cast<uint8_t>(part);
        while (*s && *s != '\n') {
            char k = *s;
            char* v = s + 2;
            uint32_t n = lineLen(v), num = 0;
            for (uint32_t i = 0; i < n && v[i] >= '0' && v[i] <= '9'; i++) num = num * 10 + static_cast<uint32_t>(v[i] - '0');
            switch (k) {
                case 'P': p.name = v; p.nameLen = n; break;
                case 'V': p.version = v; p.versionLen = n; break;
                case 'D': p.needs = v; break;
                case 'p': p.gives = v; break;
                case 'T': p.about = v; break;
                case 'C': p.sum = v; break;
                case 'S': p.size = num; break;
                case 'k': p.rank = static_cast<uint8_t>(num > 255 ? 255 : num); break;
                case 'I': p.room = num; break;
                default: break;
            }
            s = v + n + (v[n] ? 1 : 0);
        }
        if (*s) s++;
        if (p.name && p.version) g_all[g_count++] = p;
    }
}
static bool index() {
    if (g_all) return true;
    uint32_t most = 0;
    for (Buffer& b : g_lists) for (size_t i = 0; i + 1 < b.len; i++) if (b.data[i] == '\n' && b.data[i + 1] == 'P') most++;
    most += 4;
    g_all = static_cast<Pkg*>(kmallocAny(most * sizeof(Pkg)));
    g_gives = static_cast<Give*>(kmallocAny((most * 2 + SLOTS / 2) * sizeof(Give)));
    g_hash = static_cast<uint32_t*>(kmallocAny(SLOTS * 4));
    if (!g_all || !g_gives || !g_hash) { kfree(g_all); kfree(g_gives); kfree(g_hash); g_all = nullptr; g_gives = nullptr; g_hash = nullptr; return false; }
    memset(g_hash, 0, SLOTS * 4);
    g_count = g_giveCount = 0;
    readList(0); readList(1);
    for (uint32_t i = 0; i < g_count && g_giveCount < SLOTS / 2; i++) {
        note(g_all[i].name, g_all[i].nameLen, i);
        for (const char* s = g_all[i].gives; s && *s && *s != '\n' && g_giveCount < SLOTS / 2;) { uint32_t n = wordLen(s); note(s, n, i); while (*s && *s != ' ' && *s != '\n') s++; while (*s == ' ') s++; }
    }
    Buffer b;
    char path[64];
    formatText(path, sizeof(path), "%s/installed", HOME);
    if (!g_fs.read(path, b)) for (const char* s = b.text(); *s;) { uint32_t n = wordLen(s); if (Pkg* p = findPkg(s, n)) p->in = p->nameLen == n; s += lineLen(s); if (*s) s++; }
    b.release();
    return true;
}
static void forgetLists() { kfree(g_all); kfree(g_gives); kfree(g_hash); g_all = nullptr; g_gives = nullptr; g_hash = nullptr; g_count = 0; for (Buffer& b : g_lists) b.release(); }
static bool loadLists(bool anew) {
    if (g_all && !anew) return true;
    forgetLists();
    for (int i = 0; i < 2; i++) {
        char path[64];
        formatText(path, sizeof(path), "%s/x86_64/APKINDEX.tar.gz", PARTS[i]);
        g_label = "Reading the list of packages";
        g_lists[i].limit = 64u << 20;
        Buffer got, sig, text;
        text.limit = 64u << 20;
        if (!fetch(path, got, 16u << 20, true)) { forgetLists(); return false; }
        const uint8_t* d = reinterpret_cast<const uint8_t*>(got.data);
        size_t first = gunzipPart(d, got.len, sig, 1u << 20), at = 0;
        TarItem* t = new TarItem;
        bool ok = t && first && nextItem(reinterpret_cast<const uint8_t*>(sig.data), sig.len, &at, t) && startsWith(t->path, ".SIGN.RSA.") && signedByAlpine(t->data, static_cast<uint32_t>(t->size), d + first, got.len - first);
        if (!ok) err("\r\033[Kpkg: the list of packages is not signed by Alpine Linux; it is not used\n");
        if (ok) ok = gunzipPart(d + first, got.len - first, text, 64u << 20);
        at = 0;
        bool found = false;
        while (ok && !found && nextItem(reinterpret_cast<const uint8_t*>(text.data), text.len, &at, t)) if (!strcmp(t->path, "APKINDEX")) found = g_lists[i].append("\n") && g_lists[i].append(t->data, t->size);
        delete t;
        got.release(); sig.release(); text.release();
        if (!found) { if (ok) err("pkg: the list of packages is damaged\n"); forgetLists(); return false; }
        memmove(g_lists[i].data, g_lists[i].data + 1, g_lists[i].len); // the first line has a break before it only while copying
        g_lists[i].len--;
    }
    if (outIsTerminal()) out("\r\033[K");
    if (!index()) { err("pkg: not enough memory\n"); forgetLists(); return false; }
    return true;
}

static bool want(Pkg* p, int depth = 0) { // with everything it needs
    if (p->in || p->wanted) return true;
    p->wanted = true;
    for (const char* s = p->needs; s && *s && *s != '\n';) {
        uint32_t n = wordLen(s);
        if (*s != '!' && n) {
            Pkg* q = findPkg(s, n);
            if (!q) { char t[80]; copyText(t, n < 79 ? n + 1 : 80, s); err("pkg: nothing offers %s\n", t); return false; }
            if (depth > 60 || !want(q, depth + 1)) return false;
        }
        while (*s && *s != ' ' && *s != '\n') s++;
        while (*s == ' ') s++;
    }
    return true;
}
static void hexOf(const uint8_t* d, int n, char* to) { for (int i = 0; i < n; i++) { *to++ = "0123456789abcdef"[d[i] >> 4]; *to++ = "0123456789abcdef"[d[i] & 15]; } *to = '\0'; }
static void base64Of(const uint8_t* d, char* to) { // of 20 bytes
    static const char L[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (int i = 0; i < 20; i += 3) { uint32_t v = static_cast<uint32_t>(d[i]) << 16 | (i + 1 < 20 ? d[i + 1] << 8 : 0) | (i + 2 < 20 ? d[i + 2] : 0); *to++ = L[v >> 18]; *to++ = L[v >> 12 & 63]; *to++ = i + 1 < 20 ? L[v >> 6 & 63] : '='; *to++ = i + 2 < 20 ? L[v & 63] : '='; }
    *to = '\0';
}
// The package as it came, checked: its files, unpacked from gzip but still one tar.
static bool filesOf(Pkg* p, const char* name, const char* version, const char* label, Buffer& files);
static bool filesOf(Pkg* p, const char* name, const char* version, const char* label, Buffer& files) {
    char path[256];
    formatText(path, sizeof(path), "%s/x86_64/%s-%s.apk", PARTS[p->part], name, version);
    Buffer got, info;
    if (!fetch(path, got, 512u << 20, true)) return false;
    const uint8_t* d = reinterpret_cast<const uint8_t*>(got.data);
    Buffer sig;
    size_t first = gunzipPart(d, got.len, sig, 1u << 20);
    sig.release();
    size_t second = first ? gunzipPart(d + first, got.len - first, info, 4u << 20) : 0;
    bool ok = second != 0;
    uint8_t h[32];
    char text[80];
    if (ok) { sha1(d + first, static_cast<uint32_t>(second), h); base64Of(h, text); ok = p->sum && p->sum[0] == 'Q' && p->sum[1] == '1' && !memcmp(p->sum + 2, text, 28); }
    if (ok) { // the description is genuine: what does it say about the files?
        sha256(d + first + second, static_cast<uint32_t>(got.len - first - second), h);
        hexOf(h, 32, text);
        const char* s = findText(info.text(), "datahash = ");
        for (size_t i = 0; !s && i + 12 < info.len; i++) if (!memcmp(info.data + i, "datahash = ", 11)) s = info.data + i;
        ok = s && !memcmp(s + 11, text, 64);
    }
    info.release();
    if (!ok) { err("\r\033[Kpkg: %s: the file is damaged or not genuine; it was not installed\n", name); got.release(); return false; }
    if (outIsTerminal()) out("\r%s  unpacking\033[K", label);
    size_t pos = first + second;
    uint32_t size;
    memcpy(&size, d + got.len - 4, 4); // the last four bytes say how much comes out
    if (size && size < 1u << 30) { files.data = static_cast<char*>(kmallocAny(static_cast<size_t>(size) + 1024)); if (files.data) files.cap = static_cast<size_t>(size) + 1024; }
    while (ok && pos < got.len) { size_t n = gunzipPart(d + pos, got.len - pos, files, 1u << 30); if (!n) ok = false; pos += n; }
    got.release();
    if (!ok) { files.release(); err("\r\033[Kpkg: %s: not enough memory to unpack it\n", name); }
    return ok;
}
static bool installOne(Pkg* p, int at, int all) {
    char name[96], version[64], label[256];
    copyText(name, p->nameLen < 95 ? p->nameLen + 1 : 96, p->name);
    copyText(version, p->versionLen < 63 ? p->versionLen + 1 : 64, p->version);
    formatText(label, sizeof(label), "(%d/%d) %s %s", at, all, name, version);
    g_label = label;
    if (outIsTerminal()) out("\r%s\033[K", label);
    Buffer files;
    if (!filesOf(p, name, version, label, files)) return false;
    bool ok = true;
    Buffer names;
    if (ok) ok = unpack(reinterpret_cast<const uint8_t*>(files.data), files.len, names);
    files.release();
    if (!ok) { err("\r\033[Kpkg: %s: not enough memory to unpack it\n", name); names.release(); return false; }
    if (!strcmp(name, "busybox")) { // one program with a few hundred names
        Buffer b;
        if (!g_fs.read("/etc/busybox-paths.d/busybox", b)) for (char* s = b.data; s && *s;) {
            uint32_t n = lineLen(s);
            bool more = s[n];
            s[n] = '\0';
            char full[160];
            formatText(full, sizeof(full), "/%s", s);
            if (n && goodPath(s) && !g_fs.find(full, false) && !g_fs.symlink("/bin/busybox", full)) { names.append(full); names.append("\n"); }
            s += n + (more ? 1 : 0);
        }
        b.release();
    }
    char list[160];
    formatText(list, sizeof(list), "%s/files", HOME);
    g_fs.mkdir(list, true);
    formatText(list, sizeof(list), "%s/files/%s", HOME, name);
    g_fs.write(list, names.text(), names.len);
    names.release();
    formatText(list, sizeof(list), "%s/installed", HOME);
    Buffer line;
    appendFormat(line, "%s %s%s\n", name, version, p->asked ? " asked" : "");
    g_fs.write(list, line.text(), line.len, true);
    line.release();
    p->in = true;
    out(outIsTerminal() ? "\r%s\033[K\n" : "%s\n", label);
    return true;
}
// One file of a package, without installing it. For the system itself.
bool pkgFile(const char* package, const char* file, Buffer& out) {
    Locked lock(g_pkgLock);
    if (!lock.ok) return false;
    const bool had = g_all != nullptr;
    WebSession* const was = g_session;
    g_session = webSessionCreate();    // of its own: it may go through Tor
    bool found = false;
    if (loadLists(false)) if (Pkg* p = findPkg(package, static_cast<uint32_t>(strlen(package)))) {
        char name[96], version[64];
        copyText(name, p->nameLen < 95 ? p->nameLen + 1 : 96, p->name);
        copyText(version, p->versionLen < 63 ? p->versionLen + 1 : 64, p->version);
        Buffer files;
        files.limit = 64u << 20;
        TarItem* t = new TarItem;
        size_t at = 0;
        if (t && filesOf(p, name, version, name, files)) while (!found && nextItem(reinterpret_cast<const uint8_t*>(files.data), files.len, &at, t)) if (!strcmp(t->path, file) && t->size) {
            out.data = static_cast<char*>(kmallocAny(t->size + 1));
            if (!out.data) break;
            memcpy(out.data, t->data, t->size);
            out.data[t->size] = '\0';
            out.len = t->size; out.cap = t->size + 1;
            found = true;
        }
        delete t;
        files.release();
    }
    webSessionFree(g_session);
    g_session = was;
    if (!had) forgetLists();
    return found;
}
static const char* realName(const char* n) { // what people call it here and elsewhere
    static const char* const OTHER[][2] = {{"python", "python3"}, {"c++", "g++"}, {"cc", "gcc"}, {"pip", "py3-pip"}, {"pip3", "py3-pip"}, {"rustc", "rust"}, {"node", "nodejs"}, {"java", "openjdk21"}, {"ruby", "ruby"}, {"build-essential", "build-base"}};
    for (auto& o : OTHER) if (!strcmp(o[0], n)) return o[1];
    return n;
}
static int install(int argc, char** argv) {
    if (argc < 2) return usageError("pkg");
    if (needRoot("pkg") || !netReady("pkg")) return 1;
    if (!g_session) g_session = webSessionCreate();
    if (!loadLists(false)) return 1;
    for (uint32_t i = 0; i < g_count; i++) g_all[i].wanted = g_all[i].asked = false;
    bool bad = false;
    auto add = [&](const char* name) {
        Pkg* p = findPkg(name, static_cast<uint32_t>(strlen(name)));
        if (!p) { char t[128]; formatText(t, sizeof(t), "cmd:%s", name); p = findPkg(t, static_cast<uint32_t>(strlen(t))); }
        if (!p) { err("pkg: there is no package named %s. Look for it with: pkg search WORD\n", name); bad = true; return; }
        p->asked = true;
        if (!want(p)) bad = true;
    };
    for (int i = 1; i < argc; i++) {
        const char* n = realName(argv[i]);
        add(n);
        if (!strcmp(n, "gcc") || !strcmp(n, "g++") || !strcmp(n, "rust") || !strcmp(n, "clang") || !strcmp(n, "tcc") || !strcmp(n, "cargo")) add("musl-dev"); // useless without the headers and start files
        if (!strcmp(n, "rust") || !strcmp(n, "cargo")) add("gcc");                // which links for it
    }
    // What speaks TLS needs the list of authorities; Alpine makes it with a script after installing.
    if (Pkg* tls = findPkg("libssl3", 7)) if (tls->wanted && !g_fs.find("/etc/ssl/certs/ca-certificates.crt")) add("ca-certificates-bundle");
    int all = 0, k = 0;
    uint64_t size = 0, room = 0;
    for (uint32_t i = 0; i < g_count; i++) if (g_all[i].wanted) { all++; size += g_all[i].size; room += g_all[i].room; }
    if (bad) return 1;
    if (!all) { out("Everything is installed already.\n"); return 0; }
    HeapStats h = heapStats();
    out("%d package%s: %u MB to download, %u MB of memory when installed\n", all, all == 1 ? "" : "s", static_cast<uint32_t>(size >> 20), static_cast<uint32_t>(room >> 20));
    if (room + size * 2 > h.total - h.used) { err("pkg: there is not enough free memory: %u MB\n", static_cast<uint32_t>((h.total - h.used) >> 20)); return 1; }
    for (uint32_t i = 0; i < g_count; i++) if (g_all[i].wanted) {
        if (interruptRequested()) { err("\npkg: stopped\n"); return 130; }
        if (!installOne(&g_all[i], ++k, all)) return 1;
    }
    if (g_fs.find("/usr/bin/python3") && !g_fs.find("/usr/bin/python")) g_fs.symlink("python3", "/usr/bin/python");
    if (Node* jvm = g_fs.find("/usr/lib/jvm")) for (Node* v = jvm->child; v; v = v->next) { // the newest one gives the commands, as Alpine's script does
        char bin[160], to[200], at[120];
        formatText(bin, sizeof(bin), "/usr/lib/jvm/%s/bin", v->name);
        Node* b = v->dir ? g_fs.find(bin) : nullptr;
        if (!b || !b->dir) continue;
        if (!g_fs.find("/usr/lib/jvm/default-jvm", false)) { g_fs.symlink(v->name, "/usr/lib/jvm/default-jvm"); }
        for (Node* f = b->child; f; f = f->next) { formatText(at, sizeof(at), "/usr/bin/%s", f->name); formatText(to, sizeof(to), "%s/%s", bin, f->name); if (!g_fs.find(at, false)) g_fs.symlink(to, at); }
        break;
    }
    out("Done.\n");
    return 0;
}
static int search(int argc, char** argv) {
    if (argc != 2) return usageError("pkg");
    if (!netReady("pkg") || !loadLists(false)) return 1;
    int n = 0;
    for (uint32_t i = 0; i < g_count; i++) {
        const Pkg& p = g_all[i];
        char name[96], about[160];
        copyText(name, p.nameLen < 95 ? p.nameLen + 1 : 96, p.name);
        uint32_t k = p.about ? lineLen(p.about) : 0;
        copyText(about, k < 159 ? k + 1 : 160, p.about ? p.about : "");
        if (!findText(name, argv[1]) || !*findText(name, argv[1])) continue;
        out("%s%-28s\033[0m %s%s\n", p.in ? "\033[92m" : "\033[0m", name, about, p.in ? " (installed)" : "");
        n++;
    }
    if (!n) out("Nothing found.\n");
    return !n;
}
static int list(int, char**) {
    char path[64];
    formatText(path, sizeof(path), "%s/installed", HOME);
    Buffer b;
    if (g_fs.read(path, b) || !b.len) out("Nothing is installed yet. Try: sudo pkg install gcc\n"); else out("%s", b.text());
    b.release();
    return 0;
}
static int removeSome(int argc, char** argv) {
    if (argc < 2) return usageError("pkg");
    if (needRoot("pkg")) return 1;
    int bad = 0;
    for (int i = 1; i < argc; i++) {
        const char* name = realName(argv[i]);
        char path[200];
        formatText(path, sizeof(path), "%s/files/%s", HOME, name);
        Buffer b, all, left;
        if (findText(name, "/") || g_fs.read(path, b)) { err("pkg: %s is not installed\n", name); bad = 1; continue; }
        for (char* s = b.data; s && *s;) { uint32_t n = lineLen(s); bool more = s[n]; s[n] = '\0'; g_fs.remove(s, false); s += n + (more ? 1 : 0); }
        g_fs.remove(path, false);
        formatText(path, sizeof(path), "%s/installed", HOME);
        g_fs.read(path, all);
        for (const char* s = all.text(); *s;) { uint32_t n = lineLen(s), w = wordLen(s); if (w != strlen(name) || memcmp(s, name, w)) { left.append(s, n); left.append("\n"); } s += n; if (*s) s++; }
        g_fs.write(path, left.text(), left.len);
        if (g_all) if (Pkg* p = findPkg(name, static_cast<uint32_t>(strlen(name)))) p->in = false;
        b.release(); all.release(); left.release();
        out("Removed %s.\n", name);
    }
    return bad;
}
static int refresh(int, char**) { if (needRoot("pkg") || !netReady("pkg") || !loadLists(true)) return 1; out("%u packages are available.\n", g_count); return 0; }
int cmdPkg(int argc, char** argv) {
#if !defined(__x86_64__)
    (void)argc; (void)argv;
    err("pkg: programs for Linux need the 64-bit system\n");
    return 1;
#else
    static const SubCommand SUB[] = {{"install", install, false}, {"add", install, false}, {"remove", removeSome, false}, {"del", removeSome, false}, {"search", search, false}, {"list", list, false}, {"update", refresh, false}, {nullptr, nullptr, false}};
    Locked lock(g_pkgLock);
    return lock.ok ? runSubCommand(SUB, argc, argv) : 1;
#endif
}
const char* pkgHint(const char* command) {
    static const char* const KNOWN[][2] = {{"gcc", "gcc"}, {"cc", "gcc"}, {"g++", "g++"}, {"c++", "g++"}, {"python", "python3"}, {"python3", "python3"}, {"rustc", "rust"}, {"cargo", "cargo"}, {"bash", "bash"}, {"make", "make"}, {"cmake", "cmake"}, {"gdb", "gdb"}, {"clang", "clang"}, {"clang++", "clang"}, {"go", "go"}, {"perl", "perl"}, {"lua", "lua5.4"},
        {"ruby", "ruby"}, {"node", "nodejs"}, {"npm", "npm"}, {"php", "php84"}, {"java", "openjdk21"}, {"javac", "openjdk21"}, {"git", "git"}, {"vim", "vim"}, {"vi", "vim"}, {"tcc", "tcc"}, {"nasm", "nasm"}, {"ld", "binutils"}, {"objdump", "binutils"}, {"as", "binutils"}, {"awk", "gawk"}, {"gawk", "gawk"}, {"tar", "tar"}, {"gzip", "gzip"}, {"zip", "zip"}, {"unzip", "unzip"}, {"xz", "xz"},
        {"bc", "bc"}, {"diff", "diffutils"}, {"cmp", "diffutils"}, {"patch", "patch"}, {"file", "file"}, {"tree", "tree"}, {"sqlite3", "sqlite"}, {"zsh", "zsh"}, {"fish", "fish"}, {"busybox", "busybox"}, {"man", "man-db"}, {"strace", "strace"}, {"ghc", "ghc"}, {"ocaml", "ocaml"}, {"zig", "zig"}, {"rg", "ripgrep"}, {"jq", "jq"}, {"figlet", "figlet"}, {"cowsay", "cowsay"}};
    for (auto& k : KNOWN) if (!strcmp(k[0], command)) return k[1];
    if (g_all) { char t[128]; formatText(t, sizeof(t), "cmd:%s", command); static char name[96]; if (Pkg* p = findPkg(t, static_cast<uint32_t>(strlen(t)))) { copyText(name, p->nameLen < 95 ? p->nameLen + 1 : 96, p->name); return name; } }
    return nullptr;
}
