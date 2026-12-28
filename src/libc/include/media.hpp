#pragma once
#include <stddef.h>
#include <stdint.h>

// Moving pictures and sound inside pages: H.264 and AAC in MP4 files.

struct VideoFrame {             // colours at half the size of the brightness
    uint8_t *y, *u, *v;
    int w, h, stride, half;     // half: bytes per line of u and v
    int64_t time;               // when to show it, in millionths of a second
    int held;                   // by who shows it; 0: may be drawn over once the decoder is done with it
};
struct H264;
H264* h264Open();
void h264Close(H264* d);
bool h264Setup(H264* d, const uint8_t* avcc, size_t n);              // the header from the file
VideoFrame* h264Decode(H264* d, const uint8_t* sample, size_t n, int64_t time); // one picture; nullptr: none came out. It comes with held = 1
void h264Flush(H264* d);                                             // before going on somewhere else: forget earlier pictures
const char* h264Problem(const H264* d);                              // why nothing comes
void videoToPixels(const VideoFrame& f, uint32_t* out, int w, int h, int stride); // in this size

struct Aac;
Aac* aacOpen(const uint8_t* config, size_t n);                       // nullptr: a kind this cannot play
void aacClose(Aac* a);
int aacRate(const Aac* a);
int aacChannels(const Aac* a);
int aacDecode(Aac* a, const uint8_t* d, size_t n, int16_t* out);     // out: room for 1024 * 2; always two channels; returns how many moments, or -1
void aacFlush(Aac* a);
