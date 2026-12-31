#ifndef UI_HPP
#define UI_HPP

#include <draw.hpp>
#include <heap.hpp>
#include <vga.hpp>

// What the desktop is drawn with: shapes, letters and icons (ui.cpp), and what
// its parts (desktop.cpp, files.cpp) want from each other.
namespace ui {

// The colours, by what they are for. There is a dark and a light set, and the accent
// can be chosen; see lookSet().
extern uint32_t BAR, TITLE, BODY, SIDE, FIELD, HOT, PANEL;  // surfaces: the bar, the head of a window, its inside, a list beside it, where one types, under the pointer, menus
extern uint32_t LINE, EDGE, KNOB;                           // between things, around windows, the empty part of a switch or slider
extern uint32_t STRONG, TEXT, SOFT, FAINT;                  // letters, from the clearest to those that cannot be chosen
extern uint32_t ACCENT, PICK, PICK_HOT;                     // marks and lines; what is chosen and buttons, with white letters
static const uint32_t WHITE = 0xFFFFFF, RED = 0xD9534F, RED_HOT = 0xE5655F, GREEN = 0x4FA66B, AMBER = 0xD99A2B;
static const int ACCENTS = 5;
extern bool g_dark;
extern int g_accent;
void lookSet(bool dark, int accent);
uint32_t accentSample(int i);

extern Vga* V;
extern int W, H, U, F;                  // screen, scale, height of the letters
void uiStart(Vga* screen);

inline bool inside(const Rect& r, int x, int y) { return x >= r.x && y >= r.y && x < r.x + r.w && y < r.y + r.h; }
inline bool meet(const Rect& a, const Rect& b) { return a.w > 0 && b.w > 0 && a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h; }
Rect around(const Rect& a, const Rect& b); // both; an empty one does not count
bool seen(const Rect& r);               // some of it is being drawn

// The wallpaper, soft and far away, under a layer of colour: what panels and the dock are made of.
void frostFrom(const uint32_t* wall);   // after each change of it; W x H
void frost(const Rect& r, int radius, uint32_t rgb, int tint, int corners = 15); // tint: how much of the colour, 0 to 256
// corners: 1 top left, 2 top right, 4 bottom left, 8 bottom right.
void box(int x, int y, int w, int h, int r, uint32_t rgb, int corners = 15, int alpha = 255);
inline void box(const Rect& r, int radius, uint32_t rgb, int corners = 15, int alpha = 255) { box(r.x, r.y, r.w, r.h, radius, rgb, corners, alpha); }
int cornerCover(int i, int j, int r);   // of a round corner: how much of a dot lies inside, 0 to 255
void panel(const Rect& r, int radius, uint32_t rgb); // with a thin edge
// A ring, or the part of it between two angles (0-1023, clockwise from the top).
// Sizes in half pixels.
void ring(int cx, int cy, int radius2, int thick2, uint32_t a, uint32_t b, int from = 0, int to = 1024);
void cross(int cx, int cy, int s, uint32_t rgb);
void shadow(const Rect& r);
void logo(int cx, int cy, int size, uint32_t rgb); // size: how wide
void powerIcon(int cx, int cy, int size, uint32_t rgb);

enum Size { NORMAL, BOLD, LARGE, CLOCK };
int width(const char* t, Size s = NORMAL);
int say(int x, int base, const char* t, uint32_t rgb, int limit = 1 << 20, Size s = NORMAL, int alpha = 255); // base: the line the letters stand on
int smallText(int x, int base, const char* t, void (*dot)(int x, int y, int cover)); // null: only measure
void sayIn(int x, int base, const char* t, uint32_t rgb, int room); // too long: ends in ...
void center(const char* t, int cx, int base, uint32_t rgb, Size s = NORMAL, int alpha = 255);
int baseIn(int y, int h);

enum Icon : uint8_t { I_NONE, I_FOLDER, I_HOME, I_DOCS, I_DOWN, I_PICS, I_DESK, I_MUSIC, I_FILE, I_TEXT, I_IMAGE, I_SOUND, I_FILM, I_WEB, I_TERM, I_TASKS, I_TRASH, I_TRASHFULL, I_DRIVE, I_USER, I_TOOLS, I_CODE, I_EDIT, I_PDF,
    G_LOGO, G_LOOK, G_SOUND, G_NET, G_SHIELD, G_MOUSE, G_CELL, G_CLOCK, G_USER, G_BOX, G_INFO, G_HOME, G_DESK, G_DOCS, G_DOWN, G_MUSIC, G_PICS, G_DRIVE, G_TRASH, G_FOLDER, G_PLAY, G_SAVE, G_FIND, G_PLUS, G_PAUSE, G_NEXT, G_BEFORE, G_AGAIN, G_LIST, G_WHOLE, G_NEAR, ICONS };
void glyph(Icon which, int x, int y, int size, uint32_t rgb, int alpha = 255); // the G_ ones: signs in one colour
void icon(Icon which, int x, int y, int size, int alpha = 255);

// ---------------------------------------------------------------------------
// desktop.cpp
// ---------------------------------------------------------------------------
struct MenuItem { const char* label; const char* hint; int act; uint8_t flags; };
enum { M_LINE = 1, M_OFF = 2, M_RED = 4 }; // a line above it; cannot be chosen now; dangerous
void popup(const MenuItem* items, int n, int x, int y);
struct Dialog { char title[64]; char text[8][2][96]; int lines; const char* yes; int act; Icon icon; }; // text: a name and what it is, or only the first
void openDialog(const Dialog& d);
void paint(const Rect& r);
extern bool g_animate;                  // windows and menus move
void runInTerminal(const char* command);
void openWeb(const char* address);
void openFolder(const char* path);
void openCode(const char* path);         // in the editor
const char* clipText();                 // what was copied last
void clipSet(const char* text, size_t n);
void openPicture(const char* path);
void openReader(const char* path);       // a PDF document
void openPlayer(const char* path);       // music or a film
void wholeScreen();                      // the window in front: all of the screen, and back
void nextWallpaper();
bool wallpaperFrom(const char* path);
void aboutThis();
enum { ACT_END = 900, ACT_LEAVE_TOR, ACT_LETTERS };                 // for a dialog: end the task chosen in the task manager
int themeCount();
int themeNow();                         // -1: a picture
const char* themeName(int i);
bool paleWall();                        // the background behind the icons is light: dark names
void themeSet(int i);
void themeSample(int i, const Rect& r);
void lookChange(bool dark, int accent);  // seen at once
void letters(int step);                 // of the terminal: smaller, the usual size, larger
void showAir();                         // the Wi-Fi panel
void lockNow();
void openSettings();
void settingsPage(int i);               // apps.cpp
const char* settingsName(int i);        // null: no more
Icon settingsIcon(int i);
bool pngMake(const uint32_t* px, int w, int h, int across, Buffer& out); // shot.cpp
extern int g_pointerSpeed;              // apps.cpp
extern bool g_swapButtons, g_holdMenu;

// ---------------------------------------------------------------------------
// apps.cpp: what is in the windows "Settings" and "Task manager"; the editor is in code.cpp
// ---------------------------------------------------------------------------
enum AppKind { APP_SETTINGS, APP_TASKS, APP_CODE, APP_READ, APP_PLAY };
void appDraw(AppKind app, const Rect& c, int hot);
int appAt(AppKind app, const Rect& c, int x, int y); // the control there, 0: none
void appPress(AppKind app, const Rect& c, int x, int y);
void appDrag(AppKind app, const Rect& c, int x, int y);
void appWheel(AppKind app, const Rect& c, int by, int x);
void appKey(AppKind app, char k);
void appClosed(AppKind app);
void endChosen();

// ---------------------------------------------------------------------------
// code.cpp: MrHakEditor
// ---------------------------------------------------------------------------
void codeOpen(const char* path);       // a folder: shown at the side
void codeDraw(const Rect& c, int hot);
int codeAt(const Rect& c, int x, int y);
void codePress(const Rect& c, int x, int y);
void codeDrag(const Rect& c, int x, int y);
void codeWheel(int by);
void codeKey(char k);

// ---------------------------------------------------------------------------
// reader.cpp: PDF documents
// ---------------------------------------------------------------------------
void readerOpen(const char* path);
void readerClosed();
bool readerNews();                      // something to show
void readerDraw(const Rect& c, int hot);
int readerAt(const Rect& c, int x, int y);
void readerPress(const Rect& c, int x, int y);
void readerDrag(const Rect& c, int x, int y);
void readerWheel(int by, int x);
void readerKey(char k);

// ---------------------------------------------------------------------------
// jukebox.cpp: music and films
// ---------------------------------------------------------------------------
void jukeOpen(const char* path);
void jukeClosed();
bool jukeNews(const Rect& c, Rect* what); // something of the window has to be painted
void jukeMoved();                       // the pointer
void jukeDraw(const Rect& c, int hot);
int jukeAt(const Rect& c, int x, int y);
void jukePress(const Rect& c, int x, int y);
void jukeDrag(const Rect& c, int x);
void jukeDrop();
void jukeWheel(const Rect& c, int by, int x);
void jukeKey(char k);
void jukeMedia(int what);               // 0 play or pause, 1 next, -1 before, 2 stop

bool codeFile(const char* name);        // a program or something like it, by its ending

void lookAgain();                       // files changed: every open folder shows it

// ---------------------------------------------------------------------------
// files.cpp: icons on the desktop and in windows
// ---------------------------------------------------------------------------
struct Item { char* name; Icon icon; bool dir, fixed, picked, cut; uint64_t size; int64_t time; int col, row; };
struct Folder {
    char path[1024];
    bool desk;                          // the one behind the windows
    const char* problem;                // it cannot be read
    Item* item;
    int count, room;
    uint32_t sum;                       // tells whether something changed
    int scroll, at;                     // at: for the keys, -1 none
    int naming;                         // this one is getting a new name, -1 none
    char typed[128];
    int typedLen, typedAt;              // typedAt: where the next letter goes
    bool typedAll;                      // the first letter replaces the name, but not its ending
    char* before[16];                   // folders seen earlier
    int befores;
    Rect area;
};
enum { FILE_ACTS = 1000 };              // menu numbers from here on belong to files.cpp

void filesStart();
Folder* folderOpen(const char* path, bool desk);
void folderClose(Folder* f);
bool folderGo(Folder& f, const char* path, bool remember = true);
void folderUp(Folder& f);
void folderBack(Folder& f);
bool folderLook(Folder& f);             // true: something changed
void folderDraw(Folder& f, bool active, int hot);
int folderAt(const Folder& f, int x, int y); // -1: none
Rect folderCell(const Folder& f, int i);
int folderHeight(const Folder& f);      // of everything in it
void folderPick(Folder& f, int i, bool more);
void folderBand(Folder& f, const Rect& r, bool more);
struct Found { char name[128]; char path[1024]; Icon icon; bool dir; int rank; };
int filesFind(const char* words, Found* list, int most); // in the home folder and on sticks, the best first
int matches(const char* name, const char* words); // 0: no; the more, the better
void fileOpen(const char* path);
const char* fileRead(const char* path, Buffer& out); // as the user of the desktop; null, or why not
const char* pictureSave(const char* name, const Buffer& data, char* path, uint32_t cap); // into Pictures, with the time in its name
void folderOpenItem(Folder& f, int i);
void folderKey(Folder& f, char k);
void folderMenu(Folder& f, int i, int x, int y);
void folderNamed(Folder& f, bool keep); // end of typing a name
void folderDrop(Folder& from, Folder& to, int on, int dx, int dy, bool copy); // on: this item of `to`, -1: the empty space; dx, dy: how far
void folderDropAt(Folder& from, const char* path, bool copy);
void folderTrash(Folder& f);
const char* folderTitle(const Folder& f);
int pickedCount(const Folder& f);
void fileAct(int act);
bool trashFull();
bool folderIsTrash(const Folder& f);
extern char HOME_DIR[64], TRASH_DIR[96];
void homeMoved();                       // the default user has another name
}
#endif
