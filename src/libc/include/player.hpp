#pragma once
#include <page.hpp>
#include <media.hpp>

// Plays one <video> or <audio>: takes MP4 files (and those that are only sound) apart, decodes in time, keeps
// picture and sound together. Knows neither the network nor the screen.

static const int MOST_AHEAD = 16;
static const int64_t FOREVER = 0x7FFFFFFFFFFFFFFFll;
struct MediaSample {
    uint8_t* own;               // its bytes; null: at `at` in the file
    uint64_t at;
    uint32_t size;
    int32_t span;               // how long, in millionths of a second, as all times here
    int64_t dts, pts;           // when to decode, when to show
    uint8_t set;                // of MediaTrack::sets
    bool key;                   // can be decoded without those before
};
struct MediaSet { uint8_t* d; uint32_t n; int w, h; TuneKind kind; }; // kind: of sound
struct MediaTrack {
    bool here, moved, needKey;  // moved: samples came or went, so `next` has to be found again
    List<MediaSample> s;        // by dts
    MediaSet sets[64];
    int setCount, set;          // set: the decoder is prepared for this one, -1: none
    int next;                   // to decode
    int64_t last;               // dts of what was decoded last
};
struct Coming { uint64_t at; MediaSample s; bool video; int64_t from, to; };
struct Feed {                   // where samples come from: the file, or a SourceBuffer
    bool used, file, broken, sequence;
    Buffer pend;                // not yet taken apart
    size_t base;                // of the file: taken apart up to here
    List<Coming> coming;        // announced, but their bytes are not here
    int waiting;                // the first of those that is not
    uint32_t id[2], scale[2], span[2], size[2], flags[2]; // of its video and its sound
    bool has[2], big;           // big: a mdat that goes on
    int set[2];
    int64_t offset, from, to, group; // timestampOffset, the append window, and where the next group goes in order
    int64_t shift[2];           // from the edit list
    bool looked;                // whether it is nothing but sound
    TuneFile tune;              // if it is
    uint64_t skip;              // bytes of a box nobody needs, still to come
};
struct Player {
    Player* next;
    Elem* owner;
    char* url;                  // the file to load; the browser fetches it
    bool asked;                 // that was started
    void* load;                 // of the browser
    void (*unload)(Player&);    // to end that
    int laidW, laidH;           // the size that the page knows
    int kept;                   // how loud it was before it was switched off
    bool touched;               // the user has started it once
    bool left;                  // it was played or moved: its poster is over
    // as wanted
    bool begun;                             // autoplay had its turn
    bool paused, loop, muted, stream;       // stream: fed by scripts
    int volume, rate;                       // 0..256; thousandths
    // as it is
    int ready;                              // as in HTML: 0 nothing, 1 what it is, 2 this moment, 3 a little, 4 enough
    bool seeking, ended, waiting, over, whole; // over: nothing more will come; whole: of the file
    const char* problem;
    int code;                               // MediaError
    int64_t duration, time;
    int w, h;
    const char* events[48];                 // for scripts
    int eventCount;
    // inside
    Buffer own;                             // the file, when scripts gave it whole
    const uint8_t* file;
    size_t fileLen;
    Feed feeds[4];
    MediaTrack video, sound;
    H264 *h264, *before;                    // before: of the size it had until now
    Tune* tune;
    struct Voice* voice;
    int voiceRate;
    int64_t written;                        // sound up to here was handed on
    VideoFrame* ahead[16];
    H264 *from[16], *showFrom;              // whose they are
    int aheadCount;
    VideoFrame* show;
    bool fresh;                             // `show` is not in `pic`
    Picture32* pic;
    uint32_t lastMs, tickMs;
    int shown, lost;                        // pictures
    size_t bytes;                           // held in samples
};
Player* playerNew(Elem* owner);
void playerFree(Player*& p);
Player* playerOf(Page& page, Elem* n);                          // of a <video> or <audio>, made on first use; null: no memory
void playerReset(Player& p);                                    // before another source
void playerFile(Player& p, const uint8_t* d, size_t n, bool all); // what has arrived so far
void playerFail(Player& p, int code, const char* why);
int playerFeed(Player& p);                                      // a new SourceBuffer; -1: too many
int playerAppend(Player& p, int feed, const uint8_t* d, size_t n); // 0 good, 1 broken, 2 full
void playerRemove(Player& p, int feed, int64_t from, int64_t to);
void playerAbort(Player& p, int feed);
void playerEnd(Player& p, bool over);                           // scripts have given all
void playerRanges(const Player& p, int feed, List<int64_t>& out); // from, to, from, to; feed -1: all of it
void playerPlay(Player& p);
void playerPause(Player& p);
void playerSeek(Player& p, int64_t to);
bool playerWork(Player& p, uint32_t ms);                        // a small piece; true: there is more to do now
Picture32* playerPicture(Player& p, int w, int h);              // of this moment, in this size
bool playerKnows(const char* type, bool file = true);           // a MIME type with codecs; file: not fed by scripts
