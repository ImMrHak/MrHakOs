#pragma once
#include <stdint.h>

// What a laptop has and a desktop computer has not: battery, charger, lid, a screen that can
// be dimmed; and sleeping. The task "power" asks the firmware's programs (aml.cpp) and
// keeps what it learned here.
struct PowerState {
    bool ready;                         // the task has looked
    bool battery;                       // there is one, or more
    bool plugged, charging;
    int percent;                        // of all batteries together; -1: unknown
    int minutes;                        // until empty or full; -1: unknown
    int light;                          // of the screen, percent; -1: cannot be changed
    bool lid, closed;                   // there is a lid; it is closed
};
extern PowerState g_power;
extern bool g_powerNever;               // boot option: leave the firmware alone
enum { DOES_NOTHING, DOES_SLEEP, DOES_OFF };
extern int g_lidDoes, g_buttonDoes;     // closing the lid, pressing the power button

void powerStart();
void powerLight(int percent);           // the screen brighter or darker
void powerSleep();                      // soon; comes back at once
void powerWake();                       // somebody pressed a key
bool powerResting();                    // the computer sleeps: draw nothing, take no keys
bool powerNap();                        // instead of HLT while it sleeps, deeper; false: use HLT
bool powerDeep(uint32_t* hint);         // for MWAIT, if the processor knows deeper sleep than HLT
int cmdPower(int argc, char** argv);
