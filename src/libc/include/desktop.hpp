#ifndef DESKTOP_HPP
#define DESKTOP_HPP

#include <console.hpp>
#include <vga.hpp>

// The desktop: wallpaper, bar, the terminal window with its tabs, the menu, and
// the login screen. Only on graphical screens; a text screen has one terminal.
enum DeskKey { DESK_MENU, DESK_FULL, DESK_NEW, DESK_NEXT, DESK_BEFORE, DESK_LOCK, DESK_TASKS, DESK_BACK, DESK_FORWARD, DESK_TAB };

bool deskFits(const Vga* screen);   // is there room for it?
void deskRun(Vga* screen);          // never returns; the boot task becomes the desktop
bool deskActive();
bool deskFull();                    // the terminal or browser has the whole screen
bool deskKey(int key);              // from the keyboard; false = not used, treat it as a normal key
void deskMouse(int dx, int dy, int buttons, int wheel); // wheel: positive = up
void deskTick();                    // pointer and bar, a few times a second
void deskSay(const char* text);     // a short notice in the corner
TabView* deskView();                    // the picture of this tab, made on first use; null = no desktop
void deskViewEnd();
void deskBrowser(const char* url, bool direct = false); // open in a new tab; direct: without Tor
extern char* g_browserStart;        // what a new browser opens first; it frees it
void deskGoodbye(const char* text); // the last screen

#endif
