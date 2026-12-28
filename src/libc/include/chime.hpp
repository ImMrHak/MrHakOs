#pragma once
#include <stdint.h>

// The sound of the start: a soft chord that swells while bells climb over it.
// Worked out while it plays; there is no recording.
static const int CHIME_RATE = 24000;
struct Chime;
Chime* chimeNew(bool bye);                      // bye: the short one for switching off; nullptr: no memory
int chimeMake(Chime& c, int16_t* out, int n);   // two channels; how many moments, 0 at the end
void chimePlay(bool bye = false);               // all of it; needs a task of its own or a command
void chimeBye(const char* text);                // the last screen with its sound; returns when that has ended
