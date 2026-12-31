#pragma once
#include <cage.hpp>
#include <heap.hpp>
#include <player.hpp>
#include <task.hpp>

// The desktop's side of the decoders (cage.hpp): one closed program for each document, picture
// or film. On 64-bit systems helper.cpp offers the functions of pdf.hpp and player.hpp,
// decodeImage and tuneTags to the desktop, and lets such a program do the work.
#if defined(__x86_64__) && !defined(CAGE)
struct Helper {
    CageKind kind;
    const char* name;
    const uint8_t* file;        // lent to it: must stay until helperEnd
    size_t fileLen;
    Task *task, *waiter;
    CageNow* now;               // null: not running yet, or no more
    int status;
    volatile bool closing, gone;
    volatile bool posted, done;
    CageWork work;
    int64_t value;
    Buffer part[PARTS];
    uint32_t* pixels;           // where PART_PIXELS goes; null: into memory of its own
    size_t pixelBytes;
    bool painted;               // they are there
    // films
    Player* player;
    CageFilm film;
    uint32_t* frame;
    int frameW, frameH, wantW, wantH;
    bool newFrame;              // not shown yet
};
void helperTask(void* helper);  // cage.cpp
#endif
