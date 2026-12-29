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

// Sound of any kind, in the pieces its file has: tune.cpp.
enum TuneKind : uint8_t { TUNE_AAC, TUNE_MP3, TUNE_FLAC, TUNE_WAVE };
struct Tune;
Tune* tuneOpen(TuneKind kind, const uint8_t* config, size_t n);      // nullptr: a kind this cannot play
void tuneClose(Tune* t);
int tuneRate(const Tune* t);
int tuneMost(const Tune* t);                                         // moments in a piece, at most
int tuneDecode(Tune* t, const uint8_t* d, size_t n, const int16_t** out); // always two channels; how many moments, or -1
void tuneFlush(Tune* t);

// Files that are nothing but sound, one piece after the other.
struct TuneFile {
    bool known;
    TuneKind kind;
    uint8_t config[64];
    size_t configLen, at;       // at: of the next piece
    int rate, most;             // most: moments in a piece
    int64_t total, skip;        // moments in all, 0: unknown; those at the start that are not part of the music
    int64_t next;               // the first moment of the next piece
    uint64_t end;               // of the sound in the file
};
struct TunePiece { size_t at; uint32_t size; int moments; };
int tuneLook(TuneFile& f, const uint8_t* d, size_t n, bool all);     // is it one? 1 yes, 0 no, -1 more is needed to tell
bool tuneNext(TuneFile& f, const uint8_t* d, size_t n, bool all, TunePiece* out); // false: nothing more, or not here yet
struct TuneTags { char title[128], artist[128], album[128]; size_t cover, coverLen; }; // coverLen 0: no picture
void tuneTags(const uint8_t* d, size_t n, TuneTags* out);            // of MP3, FLAC and MP4
