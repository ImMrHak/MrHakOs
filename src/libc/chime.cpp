#include <chime.hpp>
#include <desktop.hpp>
#include <heap.hpp>
#include <interrupts.hpp>
#include <sound.hpp>
#include <string.hpp>
#include <task.hpp>

// Pitch in thousandths of a hertz, start in ms, side 0 (left) to 256 (right).
struct Note { int start; uint32_t pitch; int loud, side; };
static const int PADS = 6, BELLS = 8, PARTS = 3;
struct Song { int length, in, hold, out; Note pad[PADS], bell[BELLS]; }; // ms; the pad comes in, stays until hold and is away at out
static const Song SONGS[2] = {
    // D major with an added ninth, upwards.
    {6500, 1400, 3000, 6000, {{0, 73416, 2300, 128}, {0, 110000, 1700, 70}, {60, 146832, 1700, 186}, {160, 184997, 1150, 50}, {260, 220000, 1050, 206}, {420, 329628, 520, 128}},
     {{420, 293665, 3000, 90}, {760, 440000, 2900, 170}, {1100, 587330, 2800, 70}, {1440, 739989, 2500, 190}, {1860, 880000, 2300, 110}, {2420, 1174659, 1900, 160}, {2440, 659255, 1900, 80}, {2460, 293665, 1700, 128}}},
    // The same chord, downwards and home.
    {2600, 250, 900, 2400, {{0, 73416, 2300, 128}, {0, 110000, 1700, 70}, {0, 146832, 1700, 186}, {0, 184997, 1000, 50}, {0, 220000, 900, 206}, {0, 0, 0, 0}},
     {{0, 880000, 2300, 170}, {190, 739989, 2500, 80}, {380, 587330, 2700, 180}, {600, 440000, 2800, 90}, {860, 293665, 3100, 128}, {0, 0, 0, 0}, {0, 0, 0, 0}, {0, 0, 0, 0}}},
};
static const int NEAR = CHIME_RATE * 29 / 100, FAR = CHIME_RATE * 41 / 100; // the two echoes

struct Tone { uint32_t at, step; int32_t level; }; // level: of 1 << 30
struct Chime {
    const Song* song;
    int now, length, darkL, darkR;
    Tone pad[PADS][2], bell[BELLS][PARTS];
    int16_t left[NEAR], right[FAR];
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
        // Two echoes that feed each other and lose their brightness: a room.
        int16_t &a = c.left[c.now % NEAR], &b = c.right[c.now % FAR];
        c.darkL += (a - c.darkL) / 3;
        c.darkR += (b - c.darkR) / 3;
        int el = c.darkL, er = c.darkR;
        a = static_cast<int16_t>((l + r) / 4 + er * 45 / 100);
        b = static_cast<int16_t>((l + r) / 4 + el * 45 / 100);
        l += el * 6 / 10;
        r += er * 6 / 10;
        int end = c.length - c.now;
        if (end < CHIME_RATE / 2) { l = l * end / (CHIME_RATE / 2); r = r * end / (CHIME_RATE / 2); }
        l *= 2; r *= 2;
        out[2 * i] = static_cast<int16_t>(l > 32767 ? 32767 : l < -32768 ? -32768 : l);
        out[2 * i + 1] = static_cast<int16_t>(r > 32767 ? 32767 : r < -32768 ? -32768 : r);
    }
    return n;
}
#ifndef CHIME_ALONE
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
