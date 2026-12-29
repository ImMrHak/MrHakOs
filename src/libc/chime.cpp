#include <chime.hpp>
#include <desktop.hpp>
#include <heap.hpp>
#include <interrupts.hpp>
#include <sound.hpp>
#include <string.hpp>
#include <task.hpp>

// Pitch in thousandths of a hertz, start in ms, side 0 (left) to 256 (right).
struct Note { int start; uint32_t pitch; int loud, side; };
static const int PADS = 8, BELLS = 9, PARTS = 3;
struct Song { int length, in, hold, out; Note pad[PADS], bell[BELLS]; }; // ms; the pad comes in, stays until hold and is away at out
static const Song SONGS[2] = {
    // D major with an added ninth, upwards.
    {6500, 1400, 3000, 6000, {{0, 73416, 2300, 128}, {0, 110000, 1700, 70}, {60, 146832, 1700, 186}, {160, 184997, 1150, 50}, {260, 220000, 1050, 206}, {420, 329628, 520, 128}, {900, 440000, 420, 30}, {1300, 587330, 300, 226}},
     {{420, 293665, 3000, 90}, {760, 440000, 2900, 170}, {1100, 587330, 2800, 70}, {1440, 739989, 2500, 190}, {1860, 880000, 2300, 110}, {2420, 1174659, 1900, 160}, {2440, 659255, 1900, 80}, {2460, 293665, 1700, 128}, {2980, 1479978, 900, 200}}},
    // The same chord, downwards and home.
    {2600, 250, 900, 2400, {{0, 73416, 2300, 128}, {0, 110000, 1700, 70}, {0, 146832, 1700, 186}, {0, 184997, 1000, 50}, {0, 220000, 900, 206}, {0, 329628, 420, 128}, {0, 0, 0, 0}, {0, 0, 0, 0}},
     {{0, 880000, 2300, 170}, {190, 739989, 2500, 80}, {380, 587330, 2700, 180}, {600, 440000, 2800, 90}, {860, 293665, 3100, 128}, {880, 146832, 1500, 128}, {0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}}},
};
static const int LINES = 4, LINE[LINES] = {1423, 1789, 2137, 2539}; // the walls of the room: how long the sound is on its way

struct Tone { uint32_t at, step; int32_t level; }; // level: of 1 << 30
struct Chime {
    const Song* song;
    int now, length, dark[LINES];
    Tone pad[PADS][2], bell[BELLS][PARTS];
    int16_t line[LINES][2539];
};

// A sine from a turn of 2^32, by its series; +-32767, right to about 1 in 10000.
static int wave(uint32_t turn) {
    int32_t t = static_cast<int32_t>(turn);
    if (t > 0x40000000) t = static_cast<int32_t>(0x80000000u - static_cast<uint32_t>(t));
    else if (t < -0x40000000) t = static_cast<int32_t>(0x80000000u - static_cast<uint32_t>(t));
    int32_t z = t >> 15, q = (z * z) >> 15;                 // a quarter turn: 32768
    int32_t r = 2611 - ((q * 153) >> 15);
    r = 21167 - ((q * r) >> 15);
    r = 51472 - ((q * r) >> 15);
    int32_t v = static_cast<int32_t>((static_cast<int64_t>(z) * r) >> 15);
    return v > 32767 ? 32767 : v < -32767 ? -32767 : v;
}
static uint32_t stepOf(uint64_t pitch, uint32_t thousandths) { return static_cast<uint32_t>((pitch * thousandths / 1000 << 32) / (static_cast<uint64_t>(CHIME_RATE) * 1000)); }

Chime* chimeNew(bool bye) {
    Chime* c = static_cast<Chime*>(kmallocAny(sizeof(Chime)));
    if (!c) return nullptr;
    memset(static_cast<void*>(c), 0, sizeof(*c));
    const Song& s = SONGS[bye];
    c->song = &s;
    c->length = s.length * (CHIME_RATE / 1000);
    static const uint32_t PART[PARTS] = {1000, 2001, 3010};
    for (int i = 0; i < PADS; i++) for (int k = 0; k < 2; k++) c->pad[i][k].step = stepOf(s.pad[i].pitch, k ? 1002 : 999); // two, slightly apart: it breathes
    for (int i = 0; i < BELLS; i++) for (int k = 0; k < PARTS; k++) c->bell[i][k].step = stepOf(s.bell[i].pitch, PART[k]);
    return c;
}
static int padLevel(const Song& s, int ms) { // 0..1024
    if (ms < 0 || ms >= s.out) return 0;
    int v = ms < s.in ? ms * 1024 / s.in : ms > s.hold ? (s.out - ms) * 1024 / (s.out - s.hold) : 1024;
    return v * v / 1024 * (3072 - 2 * v) / 1024;            // without corners
}
int chimeMake(Chime& c, int16_t* out, int n) {
    const Song& s = *c.song;
    if (n > c.length - c.now) n = c.length - c.now;
    for (int i = 0; i < n; i++, c.now++) {
        int l = 0, r = 0;
        for (int k = 0; k < PADS; k++) {
            const Note& p = s.pad[k];
            // Finer than a millisecond, or the steps are heard.
            int at = c.now - p.start * (CHIME_RATE / 1000), ms = at / (CHIME_RATE / 1000), part = at % (CHIME_RATE / 1000);
            if (at < 0 || !p.loud) continue;
            int level = padLevel(s, ms) * (CHIME_RATE / 1000 - part) + padLevel(s, ms + 1) * part; // of 1024 * 24
            Tone *a = &c.pad[k][0], *b = &c.pad[k][1];
            int x = (wave(a->at) >> 3) * p.loud / 4096 * level / 24576, y = (wave(b->at) >> 3) * p.loud / 4096 * level / 24576;
            a->at += a->step; b->at += b->step;
            l += (x * (256 - p.side) + y * p.side) >> 8;
            r += (y * (256 - p.side) + x * p.side) >> 8;
        }
        for (int k = 0; k < BELLS; k++) {
            const Note& b = s.bell[k];
            int at = c.now - b.start * (CHIME_RATE / 1000);
            if (at < 0 || !b.loud) continue;
            static const int SHARE[PARTS] = {256, 70, 26}, FADE[PARTS] = {14, 13, 12}; // the high ones go first
            int sum = 0;
            for (int q = 0; q < PARTS; q++) {
                Tone& t = c.bell[k][q];
                if (!at) t.level = 1 << 30;
                t.level -= t.level >> FADE[q];
                sum += static_cast<int>(static_cast<int64_t>(wave(t.at)) * (t.level >> 15) >> 15) * SHARE[q] / 256;
                t.at += t.step;
            }
            if (at < 240) sum = sum * at / 240;             // 10 ms, or it clicks
            sum = sum * b.loud / 32768;
            l += sum * (256 - b.side) / 128 * 3 / 4;
            r += sum * b.side / 128 * 3 / 4;
        }
        // A room: four ways that feed each other, and every wall takes some of the brightness.
        int e[LINES], sum = 0;
        for (int k = 0; k < LINES; k++) { c.dark[k] += (c.line[k][c.now % LINE[k]] - c.dark[k]) / 2; sum += e[k] = c.dark[k]; }
        for (int k = 0; k < LINES; k++) {
            int v = (k & 1 ? r : l) / 3 + (sum / 2 - e[k]) * 82 / 100;
            c.line[k][c.now % LINE[k]] = static_cast<int16_t>(v > 32767 ? 32767 : v < -32768 ? -32768 : v);
        }
        l += (e[0] + e[2]) * 55 / 100;
        r += (e[1] + e[3]) * 55 / 100;
        int end = c.length - c.now;
        if (end < CHIME_RATE / 2) { l = l * end / (CHIME_RATE / 2); r = r * end / (CHIME_RATE / 2); }
        l *= 2; r *= 2;
        out[2 * i] = static_cast<int16_t>(l > 32767 ? 32767 : l < -32768 ? -32768 : l);
        out[2 * i + 1] = static_cast<int16_t>(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
    }
    return n;
}

// ---------------------------------------------------------------------------
// The short ones
// ---------------------------------------------------------------------------
const char* const CUE_NAME[CUES] = {"message", "wrong", "unlock", "lock", "trash", "step"};
struct Cue { int length, fade; Note note[3]; }; // ms; fade: larger = longer
static const Cue CUE[CUES] = {
    {620, 11, {{0, 880000, 2300, 110}, {95, 1174659, 2500, 160}, {0, 0, 0, 0}}},
    {460, 11, {{0, 277183, 3600, 120}, {120, 207652, 4000, 136}, {0, 0, 0, 0}}},
    {900, 12, {{0, 587330, 2200, 80}, {80, 880000, 2300, 128}, {170, 1174659, 2300, 180}}},
    {760, 12, {{0, 880000, 2200, 170}, {110, 587330, 2500, 90}, {0, 0, 0, 0}}},
    {330, 10, {{0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}}},
    {170, 10, {{0, 880000, 3200, 128}, {0, 0, 0, 0}, {0, 0, 0, 0}}},
};
int16_t* cueMake(int kind, int* count) {
    const Cue& q = CUE[kind];
    const int one = CHIME_RATE / 1000, n = q.length * one;
    int16_t* d = static_cast<int16_t*>(kmallocAny(static_cast<size_t>(n) * 4));
    if (!d) return nullptr;
    uint32_t dice = 0x2545F491;
    int32_t level[3] = {1 << 30, 1 << 30, 1 << 30}, high[3] = {1 << 30, 1 << 30, 1 << 30};
    int soft = 0, softer = 0;
    for (int i = 0; i < n; i++) {
        int l = 0, r = 0;
        for (int k = 0; k < 3; k++) {
            const Note& t = q.note[k];
            int at = i - t.start * one;
            if (at < 0 || !t.loud) continue;
            uint32_t turn = stepOf(t.pitch, 1000) * static_cast<uint32_t>(at);
            level[k] -= level[k] >> q.fade;
            high[k] -= high[k] >> (q.fade - 1);
            int v = static_cast<int>(static_cast<int64_t>(wave(turn)) * (level[k] >> 15) >> 15) + static_cast<int>(static_cast<int64_t>(wave(turn * 2)) * (high[k] >> 15) >> 15) / 4;
            if (at < 120) v = v * at / 120;                 // 5 ms, or it clicks
            v = v * t.loud / 32768;
            l += v * (256 - t.side) / 128;
            r += v * t.side / 128;
        }
        if (kind == CUE_TRASH) { // paper: soft noise in three crumples
            dice ^= dice << 13; dice ^= dice >> 17; dice ^= dice << 5;
            soft += (static_cast<int>(dice >> 17) - 16384 - soft) / 3;
            softer += (soft - softer) / 12;
            int ms = i / one, part = ms % 85, loud = (part < 8 ? part * 32 : (85 - part) * 256 / 77) * (330 - ms) / 330;
            l = (soft - softer) * loud / 256 * 5 / 8;
            r = l * 3 / 4;
        }
        // Two early echoes, crossed.
        const int a = 41 * one, b = 67 * one;
        if (kind != CUE_STEP && i >= b) { l += d[2 * (i - a) + 1] * 22 / 100; r += d[2 * (i - b)] * 22 / 100; }
        int left = n - i;
        if (left < 60 * one) { l = l * left / (60 * one); r = r * left / (60 * one); }
        d[2 * i] = static_cast<int16_t>(l > 32767 ? 32767 : l < -32768 ? -32768 : l);
        d[2 * i + 1] = static_cast<int16_t>(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
    }
    *count = n;
    return d;
}
#ifndef CHIME_ALONE
bool g_cues = true;
static Voice* g_cue = nullptr;
void cuePlay(int kind) { // the mixer does the rest from the clock interrupt
    if (!g_cues || g_mute || !g_volume || !soundHere() || !timerInterruptsLive()) return;
    int n = 0;
    int16_t* d = cueMake(kind, &n);
    if (d && !g_cue) g_cue = soundOpen(CHIME_RATE);
    if (d && g_cue) { soundClear(g_cue); soundWrite(g_cue, d, n); soundRun(g_cue, true); }
    kfree(d);
}
void cueTidy() { if (g_cue && soundQueued(g_cue) <= 0) { soundClose(g_cue); g_cue = nullptr; } }
void chimePlay(bool bye) {
    Voice* v = soundOpen(CHIME_RATE);
    Chime* c = v ? chimeNew(bye) : nullptr;
    int16_t part[512];
    auto stop = [] { return taskCurrent()->killed || interruptRequested(); };
    for (int n; c && !stop() && (n = chimeMake(*c, part, 256)) > 0;) {
        // More than a second is ready before it starts: the desktop is being painted meanwhile.
        while (soundRoom(v) < n && !stop()) { soundRun(v, true); cpuRelax(); }
        soundWrite(v, part, n);
    }
    while (c && soundQueued(v) > 0 && !stop()) cpuRelax();
    kfree(c);
    soundClose(v);
}
void chimeBye(const char* text) {
    Voice* v = g_mute || !g_volume || !timerInterruptsLive() ? nullptr : soundOpen(CHIME_RATE);
    Chime* c = v ? chimeNew(true) : nullptr;
    int16_t part[512];
    int n = 1;
    auto fill = [&] { while (c && n > 0 && soundRoom(v) >= 256) if ((n = chimeMake(*c, part, 256)) > 0) soundWrite(v, part, n); };
    fill();
    if (c) soundRun(v, true);
    deskGoodbye(text);                  // the light goes out meanwhile
    for (uint32_t t = timerMillis(); c && (n > 0 || soundQueued(v) > 0) && timerMillis() - t < 4000;) { fill(); cpuRelax(); }
    kfree(c);
    soundClose(v);
}
#endif
