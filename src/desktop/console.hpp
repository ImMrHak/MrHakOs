#ifndef CONSOLE_HPP
#define CONSOLE_HPP

#include <stddef.h>
#include <stdint.h>
#include <task.hpp>
#include <vga.hpp>

// A tab that shows its own picture instead of text: the browser. It draws into
// px, says so with changed, and takes the mouse from events.
struct ViewEvent { uint8_t kind, value; int16_t x, y; }; // kind: 0 press, 1 release (value: button), 2 wheel (value - 128: up)
struct TabView {
    uint32_t* px;                   // 0x00RRGGBB
    int w, h;                       // of px
    int wantW, wantH, scale;        // what the window has room for; scale: 2 on fine screens
    bool changed;
    bool hand;                      // over something to click
    int mouseX, mouseY;             // -1: not inside
    ViewEvent events[32];
    uint8_t in, out;
};
// One terminal: a tab of the desktop, or the only one on a text screen. It has
// its own screen, keys and foreground command. Every task belongs to one.
struct Console {
    // Keyboard. The interrupt handler adds, the reader takes.
    volatile char keys[256];
    volatile uint8_t head, tail;
    volatile bool interrupted;      // Ctrl+C
    volatile bool suspend, maySuspend; // Ctrl+Z
    Task* foreground;               // owns the keyboard and receives Ctrl+C
    char* paste;                    // read as if typed, after the keys
    size_t pasteAt;

    // Screen
    Grid grid;
    uint8_t state;                  // of an escape sequence
    int arg[8], args;
    uint32_t code, more;            // of a UTF-8 character
    int fg, bg;
    bool bold, reverse;
    bool asked;                     // the sequence has a '?'
    bool lines;                     // letters stand for line drawing
    int keptX, keptY;               // ESC 7

    TabView* view;                     // null: text
    bool web;                       // a tab of the browser window
    bool open;                      // has a screen
    bool closing;                   // asked to end
    bool ended;                     // its shell is gone; the desktop clears up
    bool prompting;                 // waits for a command line
    char title[64];
};
static const int CONSOLES = 8;
extern Console g_consoles[CONSOLES];
extern Console g_deskKeys;          // for menus and the login screen
extern Console* volatile g_front;   // gets the keys
inline Console* console() { Task* t = taskCurrent(); return t && t->console ? t->console : &g_consoles[0]; }
bool consoleOpen(Console* c);       // terminal.cpp: false if out of memory
void consoleCalm();                 // after a full-screen program: everything as usual
void consolePush(Console* c, char key);

#endif
