// The tools `volume` and `play`.
#include <console.hpp>
#include <heap.hpp>
#include <interrupts.hpp>
#include <player.hpp>
#include <shell.hpp>
#include <sound.hpp>
#include <chime.hpp>
#include <string.hpp>
#include <text.hpp>

static int noChip() { out("No sound chip that this system knows was found.\n"); return 1; }
static int cmdVolume(int argc, char** argv) {
    uint32_t n = 0;
    if (argc > 2) return usageError(argv[0]);
    if (argc == 2) {
        const char* a = argv[1];
        if (strcmp(a, "up") == 0) soundVolume(g_volume + 10, false);
        else if (strcmp(a, "down") == 0) soundVolume(g_volume - 10, g_mute);
        else if (strcmp(a, "mute") == 0) soundVolume(g_volume, !g_mute);
        else if (parseNumber(a, &n, 100)) soundVolume(static_cast<int>(n), false);
        else return usageError(argv[0]);
    }
    if (!soundHere()) return noChip();
    char bar[64];
    int k = 0;
    for (int i = 0; i < 20; i++) { const char* c = i < g_volume / 5 ? "#" : "."; bar[k++] = *c; }
    bar[k] = '\0';
    out("%s  %d%%%s   %s\n", bar, g_volume, g_mute ? " (muted)" : "", soundName());
    return 0;
}
static bool put(Voice* v, const int16_t* d, int n) { // waits for room; false: Ctrl+C
    while (n > 0) {
        int k = soundRoom(v) - 64;
        if (k > n) k = n;
        if (k > 0) { soundWrite(v, d, k); d += 2 * k; n -= k; soundRun(v, true); }
        if (interruptRequested()) return false;
        if (n > 0) cpuRelax();
    }
    return true;
}
static int finish(Voice* v, bool good) {
    while (good && soundQueued(v) > 1) { if (interruptRequested()) good = false; cpuRelax(); }
    soundClose(v);
    return good ? 0 : 130;
}
static int playTest() { // three tones, first left, then right, then both
    Voice* v = soundOpen(48000);
    if (!v) return noChip();
    static const int STEP[3] = {262, 330, 392};
    bool good = true;
    for (int t = 0; t < 3 && good; t++) {
        int16_t d[480];
        // A sine by turning a pointer: no floating point here.
        int64_t c = 1 << 20, s = 0, w = static_cast<int64_t>(STEP[t]) * 137258 / 1000;
        for (int at = 0; at < 24000 && good; at += 240) {
            for (int i = 0; i < 240; i++) {
                s += c * w >> 20; c -= s * w >> 20;
                int k = at + i, loud = k < 600 ? k : k > 23400 ? 24000 - k : 600;
                int16_t o = static_cast<int16_t>((s * 9000 >> 20) * loud / 600);
                d[2 * i] = t == 1 ? static_cast<int16_t>(0) : o; d[2 * i + 1] = t == 0 ? static_cast<int16_t>(0) : o;
            }
            good = put(v, d, 240);
        }
    }
    return finish(v, good);
}
static int cmdPlay(int argc, char** argv) {
    if (argc != 2) return usageError(argv[0]);
    if (!soundHere()) return noChip();
    if (strcmp(argv[1], "test") == 0) return playTest();
    if (strcmp(argv[1], "chime") == 0) { chimePlay(); return 0; }
    if (strcmp(argv[1], "goodbye") == 0) { chimePlay(true); return 0; }
    for (int i = 0; i < CUES; i++) if (strcmp(argv[1], CUE_NAME[i]) == 0) {
        int n = 0;
        int16_t* d = cueMake(i, &n);
        Voice* v = d ? soundOpen(CHIME_RATE) : nullptr;
        bool good = v && put(v, d, n);
        kfree(d);
        return v ? finish(v, good) : 1;
    }
    Buffer data;
    data.limit = bigLimit();
    if (!readInput("play", argc, argv, 1, data)) { data.release(); return 1; }
    const uint8_t* d = reinterpret_cast<const uint8_t*>(data.text());
    int code = 0;
    if (Player* p = playerNew(nullptr)) {
        playerPlay(*p);
        playerFile(*p, d, data.len, true);
        while (!p->ended && !p->problem && !code) { while (playerWork(*p, timerMillis())) {} p->eventCount = 0; if (interruptRequested()) code = 130; cpuRelax(); }
        if (p->problem) { out("play: %s\n", p->problem); code = 1; }
        playerFree(p);
    }
    data.release();
    return code;
}
const Command SOUND_COMMANDS[] = {
    {"volume", cmdVolume, "volume [0-100|up|down|mute]", "show or change how loud the sound is", G_SYSTEM},
    {"play", cmdPlay, "play FILE|test|chime|goodbye|message|wrong|unlock|lock|trash|step", "play a sound file (MP3, FLAC, WAV, AAC, M4A), three test tones, or a sound of the system", G_SYSTEM},
    {nullptr, nullptr, nullptr, nullptr, nullptr},
};
