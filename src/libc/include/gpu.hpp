#pragma once
#include <stddef.h>
#include <stdint.h>
#include <vga.hpp>

// Graphics cards (gpu.cpp). Every card shows the picture the firmware set up; the ones
// with a driver here also copy pictures to the screen by themselves.
struct GpuCard { uint16_t vendor, device; uint8_t bus, slot, function; bool shows; }; // shows: the screen hangs on it
void gpuStart(uintptr_t screen, uint32_t pitch, uint32_t width, uint32_t height);
int gpuCards(const GpuCard** list);
const char* gpuMaker(uint16_t vendor);
bool gpuWorks();                        // the card copies
const char* gpuState();                 // that, or why not, in words
// Start copying a piece of a picture to the screen. false: not possible, do it yourself.
// The picture must stay as it is until gpuWait() has returned.
bool gpuCopy(const Rect& to, const uint32_t* from, int stride);
void gpuWait();                         // until the screen shows it; quick when nothing is going on
