#pragma once
#include <stdint.h>

// Touchpads. touch.cpp turns fingers into movements, clicks and gestures; the fingers come
// from pads at the PS/2 port (interrupts.cpp asks touchPs2...) or on an I2C bus (touch_i2c.cpp).
struct Finger { int id, x, y; };        // in hundredths of a millimetre, from the top left corner
struct Fingers {
    int count;                          // may be more than there are places for
    Finger at[5];
    bool left, right;                   // buttons; left is also the whole pad when it can be pressed
    bool corner;                        // the pad has no right button: its lower right corner is one
    int w, h;                           // size of the pad
};
void touchMoved(const Fingers& f);
void touchTick();                       // time goes by: often

extern bool g_touchTap, g_touchNatural; // a tap is a click; the page follows the fingers
extern bool g_touchOff;                 // start option: leave pads alone, they stay a plain mouse
extern const char* g_touchName;         // the pad that was found, or null

// A pad at the PS/2 port. say: sends a byte, true when it is taken; hear: the next byte of an answer or -1.
struct Ps2 { bool (*say)(uint8_t b); int (*hear)(uint32_t ms); };
bool touchPs2Start(const Ps2& port);    // is it a pad we know? Then it reports fingers from now on
bool touchPs2Byte(uint8_t b);           // true: the byte was wrong at this place
void touchI2cStart();                   // looks for one, as a task
// Pads at the I2C controllers of AMD, as the firmware describes them (touch_acpi.cpp).
struct PadPlace { uint64_t bus; int address, where; }; // the controller in memory; where its description begins, -1: not told
extern PadPlace g_padPlace[4];
extern volatile int g_padPlaces;        // -1: not known yet
void touchAskFirmware(bool works);      // by the task "power", once; false: its programs do not work
