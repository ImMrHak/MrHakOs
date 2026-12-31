#ifndef DESKTOP_HPP
#define DESKTOP_HPP

#include <console.hpp>
#include <vga.hpp>

// The desktop: wallpaper, bar, dock, icons, windows, menus and the login screen. Only on graphical screens; a text screen has one terminal.
enum DeskKey { DESK_MENU, DESK_FULL, DESK_NEW, DESK_NEXT, DESK_BEFORE, DESK_LOCK, DESK_TASKS, DESK_BACK, DESK_FORWARD, DESK_SWITCH, DESK_CLOSE, DESK_CONTEXT,
    DESK_SWITCHBACK, DESK_SWITCHED, DESK_UNSWITCH, DESK_ALL, DESK_SHOW, // the list of windows: the other way, take this one, never mind, keep it open; the empty desktop
    DESK_LEFT, DESK_RIGHT, DESK_UP, DESK_DOWN, DESK_FILES, DESK_TERMINAL, DESK_WEB, DESK_SETTINGS,
    DESK_SHOT, DESK_SHOTWIN, DESK_SHOTPART, DESK_CLIPS, DESK_NEWS, DESK_PLAY, DESK_SONG_NEXT, DESK_SONG_BEFORE, DESK_SONG_STOP, DESK_TAB }; // pictures of the screen, the window, a part of it; what was copied; the notices

bool deskMeasure(uint32_t us[3]);         // how long showing a whole picture takes; false: no desktop
bool deskFits(const Vga* screen);   // is there room for it?
void deskPrepare(Vga* screen);      // the wallpaper, while the boot animation still runs
bool deskStart();                   // as a task; false: out of memory
bool deskActive();
bool deskFull();                    // the terminal or browser has the whole screen
bool deskKey(int key);              // from the keyboard; false = not used, treat it as a normal key
void deskMouse(int dx, int dy, int buttons, int wheel); // wheel: positive = up
void deskScroll(int by);            // the same without touching the buttons
void deskTick();                    // pointer and bar, a few times a second
bool deskEdit(const char* path);        // opens it in MrHakEditor; false: there is no desktop
void deskSay(const char* text);     // a short notice in the corner; kept in the list at the clock
void deskPaste(bool lines);                  // what was copied goes to the program that asks, as if it was typed
TabView* deskView();                    // the picture of this tab, made on first use; null = no desktop
void deskViewEnd();
void deskOpen(const char* path); // a file or folder with the window that shows such ones
extern int g_searchWith;            // the search of the browser: 0 Startpage, 1 Google, 2 DuckDuckGo, 3 Bing
extern int g_browserWay;            // how the browser opens: 0 not chosen yet (then through Tor), 1 through Tor, 2 without
void deskBrowser(const char* url, bool direct = g_browserWay == 2); // a new tab in the browser window; direct: without Tor
void deskAskLetters();             // asks whether to fetch letters that a page needs (more_letters.cpp)
void lettersAskFor(bool tor);
void lettersGet();
void lettersLook();
void deskRepaint();                 // everything, soon
void deskLeaveTor(const char* url); // asks the user whether to open this without Tor. The question is the system's own, so no page can fake it
bool deskWebTab();                  // this program runs in such a tab
extern char* g_browserStart;        // what a new browser opens first; it frees it
void deskOff();                     // as if somebody chose "Switch off": saves first
void deskGoodbye(const char* text); // the last screen
void systemOff() __attribute__((noreturn)); // system.cpp: these two with their sound, and memory is erased
void restartNow() __attribute__((noreturn));
enum { WIFI_SCAN = 1, WIFI_JOIN, WIFI_LEAVE };
const char* wifiProblem();          // why there is no Wi-Fi here, or null
const char* wifiDo(int job, const char* name, const char* word); // takes its time; null, or why it failed

#endif
