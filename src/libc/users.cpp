#include <fence.hpp>
#include <users.hpp>
#include <crypto.hpp>
#include <interrupts.hpp>
#include <keep.hpp>
#include <shell.hpp>
#include <string.hpp>
#include <text.hpp>

char DEFAULT_USER[32] = "user";
static char g_shownName[32] = "";

// Copy field n of a colon-separated line.
static void field(const char* line, int n, char* out, uint32_t cap) {
    for (; n && *line && *line != '\n'; line++) if (*line == ':') n--;
    uint32_t k = 0;
    for (; !n && *line && *line != ':' && *line != '\n' && k + 1 < cap; line++) out[k++] = *line;
    out[k] = '\0';
}
static bool findLine(const char* path, int key, const char* want, char* line, uint32_t cap) {
    AsRoot root;
    Buffer b;
    g_fs.read(path, b);
    bool hit = false;
    for (const char* p = b.text(); *p && !hit;) {
        char v[64];
        field(p, key, v, sizeof(v));
        const char* end = p;
        while (*end && *end != '\n') end++;
        if (strcmp(v, want) == 0 && static_cast<uint32_t>(end - p) < cap) { copyText(line, static_cast<uint32_t>(end - p) + 1, p); hit = true; }
        p = *end ? end + 1 : end;
    }
    b.release();
    return hit;
}
bool userFind(const char* name, User* u) {
    char line[256], v[128];
    uint32_t uid, gid;
    if (!*name || !findLine("/etc/passwd", 0, name, line, sizeof(line))) return false;
    memset(u, 0, sizeof(*u));
    field(line, 0, u->name, sizeof(u->name));
    field(line, 2, v, sizeof(v)); if (!parseNumber(v, &uid, 65534)) return false;
    field(line, 3, v, sizeof(v)); if (!parseNumber(v, &gid, 65534)) return false;
    field(line, 5, u->home, sizeof(u->home));
    u->uid = static_cast<uint16_t>(uid);
    u->gid = static_cast<uint16_t>(gid);
    u->sudoer = uid == 0;
    if (findLine("/etc/group", 0, "sudo", line, sizeof(line))) {
        field(line, 3, v, sizeof(v));
        for (char* p = v; *p;) {
            char* e = p;
            while (*e && *e != ',') e++;
            bool more = *e == ',';
            *e = '\0';
            if (strcmp(p, name) == 0) u->sudoer = true;
            p = more ? e + 1 : e;
        }
    }
    return true;
}
static const char* idName(const char* path, uint16_t id) {
    static char text[4][32];
    static int turn = 0;
    char* t = text[turn = (turn + 1) & 3], number[8], line[256];
    formatText(number, sizeof(number), "%u", id);
    if (findLine(path, 2, number, line, sizeof(line))) field(line, 0, t, 32); else copyText(t, 32, number);
    return t;
}
const char* userName(uint16_t uid) { return idName("/etc/passwd", uid); }
const char* groupName(uint16_t gid) { return idName("/etc/group", gid); }
bool needRoot(const char* command) {
    if (g_cred.uid == 0) return false;
    err("%s: Operation not permitted (only root can do this; use sudo)\n", command);
    return true;
}

// ---------------------------------------------------------------------------
// Passwords: PBKDF2-HMAC-SHA256, "$pbkdf2$ROUNDS$SALT$HASH" in /etc/shadow
// ---------------------------------------------------------------------------
static const uint32_t ROUNDS = 20000;
static void derive(const char* password, const uint8_t salt[16], uint32_t rounds, uint8_t key[32]) {
    uint8_t m[20], u[32];
    uint32_t len = static_cast<uint32_t>(strlen(password));
    const uint8_t* p = reinterpret_cast<const uint8_t*>(password);
    memcpy(m, salt, 16);
    m[16] = m[17] = m[18] = 0; m[19] = 1;
    hmac_sha256(p, len, m, 20, u);
    memcpy(key, u, 32);
    for (uint32_t i = 1; i < rounds; i++) {
        hmac_sha256(p, len, u, 32, u);
        for (int k = 0; k < 32; k++) key[k] ^= u[k];
    }
}
static void toHex(const uint8_t* d, int n, char* t) { for (int i = 0; i < n; i++) formatText(t + i * 2, 3, "%02x", d[i]); }
static bool shadowOf(const char* name, char* hash, uint32_t cap) {
    char line[256];
    if (!findLine("/etc/shadow", 0, name, line, sizeof(line))) return false;
    field(line, 1, hash, cap);
    return true;
}
static bool passwordOk(const char* name, const char* password) {
    char hash[160], again[65];
    if (!shadowOf(name, hash, sizeof(hash)) || !startsWith(hash, "$pbkdf2$")) return false;
    uint32_t rounds = 0;
    const char* p = hash + 8;
    while (*p >= '0' && *p <= '9' && rounds < 1000000) rounds = rounds * 10 + static_cast<uint32_t>(*p++ - '0');
    if (*p++ != '$' || strlen(p) != 32 + 1 + 64) return false;
    uint8_t salt[16], key[32];
    for (int i = 0; i < 32; i++) { int v = p[i] <= '9' ? p[i] - '0' : p[i] - 'a' + 10; salt[i / 2] = static_cast<uint8_t>(i % 2 ? salt[i / 2] | v : v << 4); }
    derive(password, salt, rounds, key);
    toHex(key, 32, again);
    return crypto_equal(reinterpret_cast<const uint8_t*>(again), reinterpret_cast<const uint8_t*>(p + 33), 64);
}
bool userPasswordOk(const char* name, const char* password) { return passwordOk(name, password); }
bool userHasPassword(const char* name) { char hash[160]; return shadowOf(name, hash, sizeof(hash)) && hash[0] == '$'; }
// Replace (or with null text remove, or append) the line that starts with name.
static const char* setLine(const char* path, const char* name, const char* text) {
    AsRoot root;
    Buffer b, n;
    const char* e = g_fs.read(path, b);
    bool done = false;
    for (const char* p = b.text(); *p;) {
        char v[64];
        field(p, 0, v, sizeof(v));
        const char* end = p;
        while (*end && *end != '\n') end++;
        if (strcmp(v, name)) { n.append(p, static_cast<size_t>(end - p)); n.append("\n"); }
        else if (text) { appendFormat(n, "%s\n", text); done = true; }
        p = *end ? end + 1 : end;
    }
    if (text && !done) appendFormat(n, "%s\n", text);
    if (!e) e = g_fs.write(path, n.data, n.len);
    b.release(); n.release();
    return e;
}
bool askPassword(const char* prompt, char* t, uint32_t cap) {
    uint32_t n = 0;
    err("%s", prompt);
    if (g_stdin) { shellReadLine(t, cap); err("\n"); return true; }
    for (;;) {
        char k = termReadKey();
        if (interruptRequested() || k == static_cast<char>(KEY_CTRL + 3)) { memset(t, 0, cap); return false; }
        if (k == '\n') break;
        if (k == '\b') { if (n) n--; }
        else if (k >= ' ' && k < 127 && n + 1 < cap) t[n++] = k;
    }
    t[n] = '\0';
    termWrite("\n", 1);
    return true;
}
static bool authenticate(const char* command, const char* name) {
    char prompt[64], word[128];
    formatText(prompt, sizeof(prompt), "Password for %s: ", name);
    for (int i = 0; i < 3; i++) {
        if (!askPassword(prompt, word, sizeof(word))) return false;
        bool ok = passwordOk(name, word);
        memset(word, 0, sizeof(word));
        if (ok) return true;
        err("%s: Authentication failure\n", command);
        if (g_stdin) break;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Commands
// ---------------------------------------------------------------------------
static int userShow(int, char**) {
    User u;
    if (!userFind(userName(g_cred.uid), &u)) return 1;
    outLabel("Name"); out("%s (number %u)\n", u.name, u.uid);
    outLabel("Rights"); out("%s\n", !u.uid ? "everything" : u.sudoer ? "own files; everything through sudo" : "own files only");
    outLabel("Home"); out("%s\n", u.home);
    return 0;
}
static int userList(int, char**) {
    Buffer b;
    g_fs.read("/etc/passwd", b);
    char line[256], name[40], home[96];
    uint32_t n = 0;
    for (const char* p = b.text(); *p; p++) {
        if (*p != '\n') { if (n + 1 < sizeof(line)) line[n++] = *p; continue; }
        line[n] = '\0';
        n = 0;
        User u;
        field(line, 0, name, sizeof(name));
        field(line, 5, home, sizeof(home));
        if (*name && userFind(name, &u)) out("%-16s %5u  %-20s %s\n", name, u.uid, home, !u.uid || u.sudoer ? "administrator" : "");
    }
    b.release();
    return 0;
}
static int cmdSudo(int argc, char** argv) {
    static uint16_t trusted = 0;        // who typed a password lately
    static uint32_t trustedMs = 0;
    User me;
    if (argc < 2) return usageError("sudo");
    const char* name = userName(g_cred.uid);
    char hash[160];
    if (g_cred.uid) {
        if (!g_cred.sudoer) { err("sudo: %s is not in the sudo group\n", name); return 1; }
        if (!userFind(name, &me) || !shadowOf(name, hash, sizeof(hash))) return 1;
        if (hash[0] && !(trusted == g_cred.uid && timerMillis() - trustedMs < 300000)) {
            if (!authenticate("sudo", name)) return 1;
            trusted = g_cred.uid;
            trustedMs = timerMillis();
        }
    }
    User root;
    if (!userFind("root", &root)) return 1;
    if (strcmp(argv[1], "-i") == 0 || strcmp(argv[1], "-s") == 0) return shellAs(root, nullptr);
    return shellSudo(argc - 1, argv + 1);
}
static int userSwitch(int argc, char** argv) {
    if (argc > 2) return usageError("user");
    const char* name = argc == 2 ? argv[1] : "root";
    User u;
    if (!userFind(name, &u)) { err("user: %s does not exist\n", name); return 1; }
    if (g_cred.uid) {
        char hash[160];
        if (shadowOf(name, hash, sizeof(hash)) && hash[0] == '!') { err("user: %s has no password; use `sudo -i`\n", name); return 1; }
        if (hash[0] && !authenticate("user", name)) return 1;
    }
    return shellAs(u, nullptr);
}
static const char* setPassword(const char* name, const char* word) {
    uint8_t salt[16], key[32];
    char s[33], k[65], line[256];
    rng_bytes(salt, 16);
    derive(word, salt, ROUNDS, key);
    toHex(salt, 16, s);
    toHex(key, 32, k);
    formatText(line, sizeof(line), "%s:$pbkdf2$%u$%s$%s", name, ROUNDS, s, k);
    return setLine("/etc/shadow", name, line);
}
const char* userShown() { return g_shownName[0] ? g_shownName : DEFAULT_USER; }
const char* userSetup(const char* shown, const char* password) {
    // The account has small letters, digits and dashes: "Anna Maria" is anna-maria.
    char name[32], line[256], from[64], to[64];
    uint32_t n = 0;
    for (const char* p = shown; *p && n < 30; p++) {
        char c = lowerChar(*p);
        if ((c >= 'a' && c <= 'z') || c == '_' || (n && c >= '0' && c <= '9')) name[n++] = c;
        else if (n && name[n - 1] != '-') name[n++] = '-';
    }
    while (n && name[n - 1] == '-') n--;
    name[n] = '\0';
    if (!n) return "The name needs a letter";
    User u;
    if (strcmp(name, DEFAULT_USER)) {
        if (userFind(name, &u) || findLine("/etc/group", 0, name, line, sizeof(line))) return "This name belongs to the system";
        AsRoot root;
        formatText(from, sizeof(from), "/home/%s", DEFAULT_USER);
        formatText(to, sizeof(to), "/home/%s", name);
        if (const char* e = g_fs.move(from, to)) return e;
        formatText(line, sizeof(line), "%s:x:1000:1000::%s:/bin/sh", name, to);
        const char* e = setLine("/etc/passwd", DEFAULT_USER, line);
        formatText(line, sizeof(line), "%s:x:1000:", name);
        if (!e) e = setLine("/etc/group", DEFAULT_USER, line);
        formatText(line, sizeof(line), "sudo:x:27:%s", name);
        if (!e) e = setLine("/etc/group", "sudo", line);
        formatText(line, sizeof(line), "%s:", name);
        if (!e) e = setLine("/etc/shadow", DEFAULT_USER, line);
        if (e) return e;
        copyText(DEFAULT_USER, sizeof(DEFAULT_USER), name);
    }
    copyText(g_shownName, sizeof(g_shownName), shown);
    return *password ? setPassword(DEFAULT_USER, password) : nullptr;
}
const char* userNewPassword(const char* now, const char* word) {
    if (userHasPassword(DEFAULT_USER) && !passwordOk(DEFAULT_USER, now)) return "The current password is wrong";
    if (const char* why = keepPassword(word)) return why;
    return setPassword(DEFAULT_USER, word);
}
const char* userSetPassword(const char* word) { return setPassword(DEFAULT_USER, word); }
void userRestore(const char* name, const char* shown) {
    User u;
    if (!userFind(name, &u)) return;
    copyText(DEFAULT_USER, sizeof(DEFAULT_USER), name);
    copyText(g_shownName, sizeof(g_shownName), shown);
}
static int userPassword(int argc, char** argv) {
    const char* self = userName(g_cred.uid);
    const char* name = argc > 1 ? argv[1] : self;
    char hash[160], word[128], again[128];
    if (strcmp(name, self) && needRoot("user")) return 1;
    if (!shadowOf(name, hash, sizeof(hash))) { err("user: %s does not exist\n", name); return 1; }
    if (g_cred.uid && hash[0] && !authenticate("user", name)) return 1;
    if (!askPassword("New password: ", word, sizeof(word)) || !askPassword("Retype new password: ", again, sizeof(again))) return 1;
    int status = 1;
    if (strcmp(word, again)) err("user: the passwords do not match; nothing changed\n");
    else if (!word[0]) err("user: no password given; nothing changed\n");
    else {
        const char* e = strcmp(name, DEFAULT_USER) ? nullptr : keepPassword(word);
        if (!e) e = setPassword(name, word);
        if (e) err("user: %s\n", e); else { out("Password changed\n"); status = 0; }
    }
    memset(word, 0, sizeof(word));
    memset(again, 0, sizeof(again));
    return status;
}
static int userAdd(int argc, char** argv) {
    bool admin = argc == 3 && strcmp(argv[2], "--admin") == 0;
    const char* name = argc == (admin ? 3 : 2) ? argv[1] : "";
    User u;
    uint16_t id = 1000;
    char line[256], number[8], home[96];
    for (const char* p = name; *p; p++) if (!((*p >= 'a' && *p <= 'z') || *p == '_' || (p > name && ((*p >= '0' && *p <= '9') || *p == '-'))) || p - name > 30) { err("user: invalid user name '%s'\n", name); return 3; }
    if (!*name) return usageError("user");
    if (userFind(name, &u)) { err("user: %s already exists\n", name); return 9; }
    for (;; id++) { formatText(number, sizeof(number), "%u", id); if (!findLine("/etc/passwd", 2, number, line, sizeof(line)) && !findLine("/etc/group", 2, number, line, sizeof(line))) break; }
    formatText(home, sizeof(home), "/home/%s", name);
    formatText(line, sizeof(line), "%s:x:%u:%u::%s:/bin/sh", name, id, id, home);
    const char* e = setLine("/etc/passwd", name, line);
    formatText(line, sizeof(line), "%s:x:%u:", name, id);
    if (!e) e = setLine("/etc/group", name, line);
    formatText(line, sizeof(line), "%s:!", name);
    if (!e) e = setLine("/etc/shadow", name, line);
    if (!e && admin && findLine("/etc/group", 0, "sudo", line, sizeof(line) - 34)) {
        uint32_t n = static_cast<uint32_t>(strlen(line));
        formatText(line + n, sizeof(line) - n, line[n - 1] == ':' ? "%s" : ",%s", name);
        e = setLine("/etc/group", "sudo", line);
    }
    if (!e && !g_fs.find(home)) e = g_fs.mkdir(home, true);
    if (!e) e = g_fs.chown(home, id, id);
    if (!e) g_fs.find(home)->mode = 0750;
    if (e) { err("user: %s\n", e); return 1; }
    out("Added %s (uid %u). `sudo user password %s` sets a password.\n", name, id, name);
    return 0;
}
static int userRemove(int argc, char** argv) {
    bool home = argc == 3 && strcmp(argv[2], "--files") == 0;
    User u;
    if (argc != (home ? 3 : 2)) return usageError("user");
    const char* name = argv[1];
    if (!userFind(name, &u)) { err("user: %s does not exist\n", name); return 6; }
    if (u.uid == 0 || strcmp(name, DEFAULT_USER) == 0) { err("user: the system needs %s\n", name); return 8; }
    static const char* const FILES[] = {"/etc/passwd", "/etc/shadow", "/etc/group"};
    for (const char* f : FILES) setLine(f, name, nullptr);
    char line[256], members[128], fresh[256];
    if (u.sudoer && findLine("/etc/group", 0, "sudo", line, sizeof(line))) {
        field(line, 3, members, sizeof(members));
        copyText(fresh, sizeof(fresh), "sudo:x:27:");
        for (char* p = members; *p;) {
            char* e = p;
            while (*e && *e != ',') e++;
            bool more = *e == ',';
            *e = '\0';
            uint32_t n = static_cast<uint32_t>(strlen(fresh));
            if (strcmp(p, name)) formatText(fresh + n, sizeof(fresh) - n, fresh[n - 1] == ':' ? "%s" : ",%s", p);
            p = more ? e + 1 : e;
        }
        setLine("/etc/group", "sudo", fresh);
    }
    if (home) if (const char* e = g_fs.remove(u.home, true)) { err("user: %s: %s\n", u.home, e); return 12; }
    return 0;
}

static int g_chownStatus; // no task switch while a chown runs
static void chownTree(Node* n, const char* path, int uid, int gid, bool deep) {
    if (const char* e = g_fs.chown(path, uid, gid)) { err("chown: %s: %s\n", path, e); g_chownStatus = 1; return; }
    for (Node* c = deep ? n->child : nullptr; c; c = c->next) {
        char sub[FileSystem::PATH_MAX_LEN];
        formatText(sub, sizeof(sub), "%s/%s", path, c->name);
        chownTree(c, sub, uid, gid, true);
    }
}
static int cmdChown(int argc, char** argv) {
    bool deep = argc > 1 && strcmp(argv[1], "-R") == 0;
    int first = deep ? 2 : 1, uid = -1, gid = -1;
    if (argc < first + 2) return usageError("chown");
    if (needRoot("chown")) return 1;
    char who[64], line[256], v[16];
    copyText(who, sizeof(who), argv[first]);
    char* colon = who;
    while (*colon && *colon != ':') colon++;
    bool group = *colon == ':';
    *colon = '\0';
    User u;
    uint32_t n;
    if (*who) {
        if (userFind(who, &u)) { uid = u.uid; if (group && !colon[1]) gid = u.gid; }
        else if (parseNumber(who, &n, 65534)) uid = static_cast<int>(n);
        else { err("chown: invalid user: '%s'\n", who); return 1; }
    }
    if (group && colon[1]) {
        if (findLine("/etc/group", 0, colon + 1, line, sizeof(line))) field(line, 2, v, sizeof(v)); else copyText(v, sizeof(v), colon + 1);
        if (!parseNumber(v, &n, 65534)) { err("chown: invalid group: '%s'\n", colon + 1); return 1; }
        gid = static_cast<int>(n);
    }
    g_chownStatus = 0;
    for (int i = first + 1; i < argc; i++) {
        Node* f = g_fs.find(argv[i]);
        if (!f) { err("chown: %s: %s\n", argv[i], g_fs.missing()); g_chownStatus = 1; }
        else chownTree(f, argv[i], uid, gid, deep);
    }
    return g_chownStatus;
}

static int cmdUser(int argc, char** argv) {
    static const SubCommand LIST[] = {{"list", userList, false}, {"add", userAdd, true}, {"remove", userRemove, true}, {"password", userPassword, false}, {"switch", userSwitch, false}, {nullptr, nullptr, false}};
    return argc == 1 ? userShow(argc, argv) : runSubCommand(LIST, argc, argv);
}

const Command USER_COMMANDS[] = {
    {"user", cmdUser, "user [list|add NAME [--admin]|remove NAME [--files]|password [NAME]|switch [NAME]]", "show, add, remove or become a user", G_SYSTEM},
    {"sudo", cmdSudo, "sudo COMMAND [ARG...] | sudo -i", "run a command, or a shell, as administrator (root)", G_SYSTEM},
    {"allow", cmdAllow, "allow [PROGRAM everything|offline|online|PLACE... | -d PROGRAM]", "what an installed program may reach; -d: back to the usual", G_SYSTEM},
    {"chown", cmdChown, "chown [-R] USER[:GROUP] FILE...", "change the owner of files", G_FILES},
    {nullptr, nullptr, nullptr, nullptr, nullptr},
};
