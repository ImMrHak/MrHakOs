#pragma once
#include <stdint.h>

// Sound output: any number of voices, mixed into what the sound chip plays.
struct Voice;
bool soundHere();                                   // is there something that can play?
Voice* soundOpen(int rate);                         // two channels; starts paused; nullptr: no chip or no memory
void soundClose(Voice* v);
void soundRate(Voice* v, int rate);
int soundRoom(const Voice* v);                      // how many moments can be written now
void soundWrite(Voice* v, const int16_t* d, int n); // d null: silence
int soundQueued(const Voice* v);                    // moments that nobody has heard yet
void soundRun(Voice* v, bool on);
void soundClear(Voice* v);
void soundLoud(Voice* v, int part);                 // 0..256
void soundStart();                                  // look for a chip, in the background
void soundTimer();                                  // from the clock interrupt
const char* soundName();
void soundVolume(int percent, bool mute);           // of everything; tells the desktop
extern int g_volume;                                // of everything, 0..100
extern bool g_mute;
