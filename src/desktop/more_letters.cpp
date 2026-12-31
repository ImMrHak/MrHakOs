#include <letters.hpp>
#include <crypto.hpp>
#include <page.hpp>
#include <desktop.hpp>
#include <filesystem.hpp>
#include <heap.hpp>
#include <interrupts.hpp>
#include <keep.hpp>
#include <kernel.hpp>
#include <serial.hpp>
#include <shell.hpp>
#include <string.hpp>
#include <task.hpp>
#include <text.hpp>
#include <tormode.hpp>

// Fetches the two fonts of src/browser/letters.hpp from the packages of Alpine Linux, whose
// signature is checked (pkg.cpp), and keeps one copy in memory for all tabs. If the user keeps
// their files, the fonts are kept with them.
bool pkgFile(const char* package, const char* file, Buffer& out); // pkg.cpp

static const struct { const char *package, *file, *kept; } FROM[LETTER_FONTS] = {
    {"font-droid-nonlatin", "usr/share/fonts/droid-nonlatin/DroidSansFallback.ttf", "east.ttf"},
    {"font-twemoji", "usr/share/fonts/twemoji/Twemoji.ttf", "emoji.ttf"}};
static Buffer g_font[LETTER_FONTS];     // never moved or freed: closed programs see this memory
static uint32_t g_version = 0;
static bool g_asked = false, g_looked = false, g_works = false, g_throughTor = false;

// The names of files and tabs are drawn by the kernel, outside the closed program. There only this very
// file is read, the one of font-droid-nonlatin 20200215 that the reader was tried with: a file in the
// home folder may have been changed, and another version may surprise.
static void forDesktop() {
    static const uint8_t KNOWN[32] = {0x05, 0xD7, 0x1B, 0x17, 0x9E, 0xF9, 0x7B, 0x82, 0xCF, 0x1B, 0xB9, 0x1C, 0xEF, 0x29, 0x0C, 0x60, 0x0A, 0x51, 0x0F, 0x77, 0xF3, 0x9B, 0x49, 0x64, 0x35, 0x9E, 0x3E, 0xF8, 0x83, 0x78, 0xC7, 0x9D};
    const Buffer& f = g_font[LETTERS_EAST];
    uint8_t hash[32];
    if (!f.len) return;
    sha256(reinterpret_cast<const uint8_t*>(f.data), static_cast<uint32_t>(f.len), hash);
    if (memcmp(hash, KNOWN, 32)) { Serial::writeString("[letters] another version of the font: only the browser uses it\n"); return; }
    lettersUse(LETTERS_EAST, reinterpret_cast<const uint8_t*>(f.data), f.len);
    paintRelease();                     // the frames that stood for them
    deskRepaint();
}
static void placeFor(int i, char* out, uint32_t cap) { formatText(out, cap, "%s/.local/share/fonts/%s", shellGet("HOME"), FROM[i].kept); }
static void look() { // kept from another day
    if (g_looked || g_keep != KEEP_OPEN) return;
    g_looked = true;
    for (int i = 0; i < LETTER_FONTS; i++) {
        char path[256];
        placeFor(i, path, sizeof(path));
        if (g_font[i].len) continue;
        Buffer b;
        b.limit = 16u << 20;
        if (!g_fs.read(path, b) && b.len > 1024) { g_font[i] = b; g_version++; if (i == LETTERS_EAST) forDesktop(); } else b.release();
    }
}
uint32_t lettersVersion() { look(); return g_version; }
bool lettersData(int font, const uint8_t** d, size_t* n) {
    if (font < 0 || font >= LETTER_FONTS || !g_font[font].len) return false;
    *d = reinterpret_cast<const uint8_t*>(g_font[font].data);
    *n = g_font[font].len;
    return true;
}
static void getTask(void*) {
    int got = 0;
    for (int i = 0; i < LETTER_FONTS; i++) {
        if (g_font[i].len) { got++; continue; }
        Buffer b;
        if (!pkgFile(FROM[i].package, FROM[i].file, b)) { b.release(); break; }
        g_font[i] = b;
        g_version++;
        if (i == LETTERS_EAST) forDesktop();
        got++;
        if (g_keep != KEEP_OPEN) continue;
        char path[256];
        formatText(path, sizeof(path), "%s/.local/share/fonts", shellGet("HOME"));
        g_fs.mkdir(path, true);
        placeFor(i, path, sizeof(path));
        g_fs.write(path, b.data, b.len);
    }
    g_works = false;
    deskSay(got == LETTER_FONTS ? "The new letters are here" : "The letters could not be fetched");
    if (got != LETTER_FONTS) g_asked = false;
}
void lettersGet() { // the user has agreed
    if (g_works) return;
    const bool once = g_torOnce, quiet = g_torQuiet;
    g_torOnce = g_throughTor; g_torQuiet = true;
    g_works = taskStart(getTask, nullptr, "letters", 256u << 10) != nullptr;
    g_torOnce = once; g_torQuiet = quiet;
    if (g_works) deskSay("Fetching letters...");
}
void lettersAskFor(bool tor) {
    look();
    if (g_asked || g_works || (g_font[0].len && g_font[1].len)) return;
    g_asked = true;
    g_throughTor = tor;
    deskAskLetters();
}
void lettersLook() { // from the desktop: a name had letters that are not there
    if (!g_lettersMissed) return;
    g_lettersMissed = false;
    lettersAskFor(torModeActive());
}
void lettersAsk() { lettersAskFor(g_torOnce); }
