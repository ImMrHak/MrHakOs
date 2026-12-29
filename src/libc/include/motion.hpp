#pragma once
#include <stdint.h>
#include <draw.hpp>
#include <vga.hpp>

// Windows and menus on the move (motion.cpp).
struct Motion { Rect all; uint32_t *old, *out; const uint32_t* now; int wide; int* steps; }; // all: what changes; out: the picture to show
int glide(int t, int length);                       // 0..1024
Rect between(const Rect& a, const Rect& b, int t);  // t of 1024
bool motionStart(Motion& m, const Rect& all, const uint32_t* canvas, int wide); // keeps what is there; false: no memory
void motionFrame(Motion& m, const Rect& from, const Rect& to, const Rect& at, int t, int solid);
void motionEnd(Motion& m);
