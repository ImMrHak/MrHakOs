#include <bluetooth.hpp>
#include <chime.hpp>
#include <clock.hpp>
#include <desktop.hpp>
#include <dns.hpp>
#include <filesystem.hpp>
#include <interrupts.hpp>
#include <keep.hpp>
#include <kernel.hpp>
#include <network.hpp>
#include <power.hpp>
#include <sound.hpp>
#include <string.hpp>
#include <task.hpp>
#include <text.hpp>
#include <touch.hpp>
#include <ui.hpp>
#include <users.hpp>
#include <wireless.hpp>

// The choices of the user and the known Wi-Fi networks, as files that the encrypted
// storage keeps. While there is no storage they are nowhere but in memory.
static const char SETTINGS[] = "/etc/mrhakos/settings", NETWORKS[] = "/etc/mrhakos/wifi";
extern Wireless g_wireless;             // system.cpp

// ---- Settings: a line NAME=VALUE for each ----
static const struct { const char* name; int* number; bool* yes; int low, high; } ITEMS[] = {
    {"volume", &g_volume, nullptr, 0, 100}, {"silent", nullptr, &g_mute, 0, 1}, {"sounds", nullptr, &g_cues, 0, 1},
    {"animations", nullptr, &ui::g_animate, 0, 1}, {"pointer", &ui::g_pointerSpeed, nullptr, 0, 4}, {"left-hand", nullptr, &ui::g_swapButtons, 0, 1}, {"hold-menu", nullptr, &ui::g_holdMenu, 0, 1},
    {"tap", nullptr, &g_touchTap, 0, 1}, {"natural-scroll", nullptr, &g_touchNatural, 0, 1}, {"lid", &g_lidDoes, nullptr, 0, 2}, {"power-button", &g_buttonDoes, nullptr, 0, 2},
    {"browser-way", &g_browserWay, nullptr, 0, 2}, {"search", &g_searchWith, nullptr, 0, 3}, {"wifi-factory-address", nullptr, &g_wifiReal, 0, 1}, {"bluetooth", nullptr, &g_btOn, 0, 1}, {"zone", &g_clockZone, nullptr, -720, 840}};
static bool g_lookWaits = false, g_lookDark = true;
static int g_lookAccent = 0, g_lookTheme = 0;
static char g_lookPicture[256];
char g_wallPicture[256];                // the picture that is the background, "" if it is a painted one

static void replace(const char* path, const Buffer& b, uint16_t mode) { // only if it is different, or it would be saved again each time
    Node* n = g_fs.find(path);
    if (n && n->data.len == b.len && (!b.len || !memcmp(n->data.data, b.data, b.len))) return;
    if (!b.len && !n) return;
    g_fs.mkdir("/etc/mrhakos", true);
    if (!g_fs.write(path, b.text(), b.len)) g_fs.chmod(g_fs.find(path), mode);
}
void settingsWrite() {
    Buffer b;
    appendFormat(b, "user=%s\nshown=%s\n", DEFAULT_USER, userShown());
    for (auto& i : ITEMS) appendFormat(b, "%s=%d\n", i.name, i.number ? *i.number : *i.yes);
    appendFormat(b, "encrypted-names=%d\n", dnsEncrypted());
    if (g_lookWaits) appendFormat(b, "dark=%d\naccent=%d\nbackground=%d\npicture=%s\n", g_lookDark, g_lookAccent, g_lookTheme, g_lookPicture);
    else appendFormat(b, "dark=%d\naccent=%d\nbackground=%d\npicture=%s\n", ui::g_dark, ui::g_accent, ui::themeNow(), g_wallPicture);
    replace(SETTINGS, b, 0644);
    b.release();
}
static bool lineOf(const char* text, const char* name, char* to, uint32_t cap) {
    const size_t n = strlen(name);
    for (const char* p = text; *p;) {
        const char* end = p;
        while (*end && *end != '\n') end++;
        if (static_cast<size_t>(end - p) > n && !memcmp(p, name, n) && p[n] == '=') {
            uint32_t k = 0;
            for (p += n + 1; p < end && k + 1 < cap; p++) to[k++] = *p;
            to[k] = '\0';
            return true;
        }
        p = *end ? end + 1 : end;
    }
    return false;
}
static bool numberOf(const char* text, const char* name, int low, int high, int* to) {
    char t[16];
    uint32_t v;
    if (!lineOf(text, name, t, sizeof(t)) || !parseNumber(t + (t[0] == '-'), &v, 100000)) return false;
    const int n = t[0] == '-' ? -static_cast<int>(v) : static_cast<int>(v);
    if (n < low || n > high) return false;
    *to = n;
    return true;
}
void settingsRead() {
    btLoad();
    Buffer b;
    if (g_fs.read(SETTINGS, b)) return;
    const char* t = b.text();
    char name[32], shown[32];
    if (lineOf(t, "user", name, sizeof(name)) && lineOf(t, "shown", shown, sizeof(shown))) userRestore(name, shown);
    int v;
    for (auto& i : ITEMS) if (numberOf(t, i.name, i.low, i.high, &v)) { if (i.number) *i.number = v; else *i.yes = v; }
    soundVolume(g_volume, g_mute);
    if (numberOf(t, "encrypted-names", 0, 1, &v) && dnsEncrypted() != (v != 0)) dnsSetEncrypted(v);
    // How it looks is changed by the desktop itself, see settingsLook().
    g_lookDark = !numberOf(t, "dark", 0, 1, &v) || v;
    if (!numberOf(t, "accent", 0, ui::ACCENTS - 1, &g_lookAccent)) g_lookAccent = 0;
    if (!numberOf(t, "background", -1, ui::themeCount() - 1, &g_lookTheme)) g_lookTheme = 0;
    if (!lineOf(t, "picture", g_lookPicture, sizeof(g_lookPicture))) g_lookPicture[0] = '\0';
    g_lookWaits = true;
    b.release();
}
void settingsLook() { // from the task of the desktop
    if (!g_lookWaits) return;
    if (g_lookDark != ui::g_dark || g_lookAccent != ui::g_accent) ui::lookChange(g_lookDark, g_lookAccent);
    if (g_lookPicture[0]) ui::wallpaperFrom(g_lookPicture);
    else if (g_lookTheme >= 0 && g_lookTheme != ui::themeNow()) ui::themeSet(g_lookTheme);
    g_lookWaits = false;
}

// ---- Wi-Fi: a line NAME, tab, PASSWORD for each; only root can read it ----
static bool wifiLine(const char* p, const char* name) { const size_t n = strlen(name); return startsWith(p, name) && p[n] == '\t'; }
void wifiRemember(const char* name, const char* word) {
    const char* const both[] = {name, word};
    for (const char* t : both) for (const char* p = t; *p; p++) if (*p == '\t' || *p == '\n') return;
    if (!*name) return;
    AsRoot root;
    Buffer old, b;
    g_fs.read(NETWORKS, old);
    appendFormat(b, "%s\t%s\n", name, word); // the last one that was joined comes first
    for (const char* p = old.text(); *p;) {
        const char* end = p;
        while (*end && *end != '\n') end++;
        if (!wifiLine(p, name) && b.len < 16384) { b.append(p, static_cast<size_t>(end - p)); b.append("\n"); }
        p = *end ? end + 1 : end;
    }
    replace(NETWORKS, b, 0600);
    if (old.data) memset(old.data, 0, old.len);
    memset(b.data, 0, b.len);
    old.release(); b.release();
}
bool wifiKnown(const char* name, char* word, uint32_t cap) {
    AsRoot root;
    Buffer b;
    g_fs.read(NETWORKS, b);
    bool hit = false;
    for (const char* p = b.text(); *p && !hit;) {
        const char* end = p;
        while (*end && *end != '\n') end++;
        if (wifiLine(p, name)) {
            uint32_t k = 0;
            for (p += strlen(name) + 1; p < end && k + 1 < cap; p++) word[k++] = *p;
            if (cap) word[k] = '\0';
            hit = true;
        }
        p = *end ? end + 1 : end;
    }
    if (b.data) memset(b.data, 0, b.len);
    b.release();
    return hit;
}
int wifiKnownCount() {
    AsRoot root;
    const Node* n = g_fs.find(NETWORKS);
    int count = 0;
    for (size_t i = 0; n && i < n->data.len; i++) count += n->data.data[i] == '\n';
    return count;
}
void wifiForgetAll() { AsRoot root; if (Node* n = g_fs.find(NETWORKS)) { if (n->data.data) memset(n->data.data, 0, n->data.len); g_fs.remove(NETWORKS, false); } }
static void joinTask(void*) {
    if (!wifiKnownCount() || wifiProblem()) return;
    for (int turn = 0; turn < 3; turn++) {
        if (g_net->getInfo().ipAddress || wifiDo(WIFI_SCAN, "", "")) return;
        const AccessPoint* best = nullptr;
        for (uint8_t i = 0; i < g_wireless.apCount(); i++) {
            const AccessPoint* a = g_wireless.ap(i);
            if (a && a->ssid[0] && !a->refuse && (!best || a->rssi > best->rssi) && wifiKnown(a->ssid, nullptr, 0)) best = a;
        }
        if (best) {
            char name[33], word[65];
            copyText(name, sizeof(name), best->ssid);
            // An open network with the name of a protected one is somebody else's.
            const bool open = best->security == SEC_OPEN;
            if (!wifiKnown(name, word, sizeof(word)) || open != !word[0]) return;
            const char* why = wifiDo(WIFI_JOIN, name, word);
            memset(word, 0, sizeof(word));
            if (!why) { char t[64]; formatText(t, sizeof(t), "Connected to %s", name); deskSay(t); return; }
        }
        for (uint32_t t = timerMillis(); timerMillis() - t < 5000;) cpuRelax();
    }
}
void wifiJoinKnown() { taskStart(joinTask, nullptr, "wifi", 384u << 10); }
