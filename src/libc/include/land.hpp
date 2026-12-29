#ifndef LAND_HPP
#define LAND_HPP

#include <stdint.h>

// The background: a map of hills that do not exist, with a line at every height.
// The boot screen draws the lines of the same hills, so one turns into the other.
struct Land { const char* name; uint32_t low, high, line; }; // the lowest and the highest ground, and the lines
extern const Land LANDS[];
extern const int LAND_COUNT;
static const int LAND_STEPS = 20;       // lines

// One row of a map w wide and h high, of which each dot is `unit` dots of the screen.
// cover: how much of the line is on each dot (0-255); step: the height there, 0 to LAND_STEPS.
struct LandRow { int32_t *here, *next; uint8_t *cover, *step; };
bool landStart(LandRow& r, int w, int h);
void landRow(LandRow& r, int y, int w, int h, int thick); // thick: sixteenths of a dot; rows in order, from 0
void landEnd(LandRow& r);
void landPaint(const Land& l, uint32_t* out, int w, int h, int stride, int thick);
#endif
