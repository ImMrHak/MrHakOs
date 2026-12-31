// The reader of fonts (src/browser/letters.cpp) with fonts that are damaged at random, on this
// computer and with the checks of the compiler. Usage: letters EAST.ttf EMOJI.ttf ROUNDS
#include <letters.hpp>
#include <page.hpp>
#include <cstdio>
#include <cstdlib>
#include <vector>

void* kmallocAny(size_t n) { return malloc(n); }
void kfree(void* p) { free(p); }
static long g_sum = 0;
Picture32* decodeImage(const uint8_t* d, size_t n, const char**) { for (size_t i = 0; i < n; i += 97) g_sum += d[i]; if (n) g_sum += d[n - 1]; return nullptr; }
Picture32* scaleImage(const Picture32*, int, int) { return nullptr; }
void freeImage(Picture32*& p) { p = nullptr; }

static std::vector<uint8_t> load(const char* path) {
    std::vector<uint8_t> v;
    FILE* f = fopen(path, "rb");
    if (!f) { perror(path); exit(2); }
    for (int c; (c = fgetc(f)) != EOF;) v.push_back(static_cast<uint8_t>(c));
    fclose(f);
    return v;
}
static int look() {
    static const uint32_t SIGNS[] = {0x4E2D, 0x6587, 0x3042, 0xAC00, 0xD55C, 0xFF01, 0x9F98, 0x1F600, 0x1F680, 0x2764, 0x2615, 0x10FFFF, flagOf(0x1F1F2, 0x1F1E6), flagOf(0x1F1FF, 0x1F1FF), inColour(0x2764)};
    int there = 0;
    for (uint32_t c : SIGNS) {
        if (letterAdvance(c) >= 0) there++;
        letterOutline(c, [](void*, int n, const int* x, const int* y, const bool* on) { for (int i = 0; i < n; i++) g_sum += x[i] + y[i] + on[i]; }, nullptr);
        free(letterPicture(c, 20));
    }
    return there;
}
int main(int argc, char** argv) {
    if (argc != 4) return 2;
    srand(1);
    const std::vector<uint8_t> good[2] = {load(argv[1]), load(argv[2])};
    for (int i = 0; i < 2; i++) lettersUse(i, good[i].data(), good[i].size());
    const int there = look();
    if (there < 12) { printf("letters: only %d of the signs are there\n", there); return 1; }
    for (int round = 0; round < atoi(argv[3]); round++) {
        const int which = round & 1;
        std::vector<uint8_t> bad = good[which];
        if (rand() % 4 == 0) bad.resize(static_cast<size_t>(rand()) % bad.size());
        bad.shrink_to_fit();
        if (bad.empty()) continue;
        for (int k = rand() % 40; k >= 0; k--) { // mostly in the tables that say where things are
            const size_t from = rand() % 3 ? 0 : static_cast<size_t>(rand()) % bad.size(), room = rand() % 2 ? 400 : 260000;
            const size_t at = from + static_cast<size_t>(rand()) % room;
            if (at < bad.size()) bad[at] = static_cast<uint8_t>(rand() % 3 ? rand() : 255);
        }
        lettersUse(which, bad.data(), bad.size());
        look();
        lettersUse(which, good[which].data(), good[which].size());
    }
    printf("letters: %d signs there, %s damaged fonts, all right\n", there, argv[3]);
}
