#pragma once
#include <stddef.h>
#include <stdint.h>
#include <draw.hpp>
#include <vga.hpp>

// Windows and menus on the move (motion.cpp).
struct Motion { Rect all; uint32_t *old, *out, *other; const uint32_t* now; int wide; int* steps; }; // all: what changes; out: the picture to show; other: the one before, which the graphics card may still be copying, or null
int glide(int t, int length);                       // 0..1024
Rect between(const Rect& a, const Rect& b, int t);  // t of 1024
bool motionStart(Motion& m, const Rect& all, const uint32_t* canvas, int wide, bool two); // keeps what is there; false: no memory
void motionFrame(Motion& m, const Rect& from, const Rect& to, const Rect& at, int t, int solid);
void motionEnd(Motion& m);
// Many pixels at once. part: of b, 0 to 256.
void pixelsMix(uint32_t* to, const uint32_t* a, const uint32_t* b, size_t n, int part);
void pixelsOut(volatile uint32_t* to, const uint32_t* from, size_t n); // to the screen
