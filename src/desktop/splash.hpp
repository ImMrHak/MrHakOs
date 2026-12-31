#ifndef SPLASH_HPP
#define SPLASH_HPP

#include <vga.hpp>

// The boot animation. It runs from termTick(), so whatever waits keeps it moving.
void splashStart(Vga* screen);
void splashFrame();
void splashTimer();             // from the timer interrupt
void splashStage(const char* next); // one more part of the start is done; what comes now
void splashEnd(bool keep);      // finishes the movement; keep: leaves the picture for the desktop

#endif
