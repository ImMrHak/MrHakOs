// The readers for pictures from scanners, on this computer and with the checks of the compiler:
// scans DIR NAME...  compares each page of jbig2_make.py with what has to come out, then damages it.
#include <scans.hpp>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

void* kmallocAny(size_t n) { return malloc(n); }
void* kmalloc(size_t n) { return malloc(n); }
void kfree(void* p) { free(p); }
bool Buffer::append(const void* d, size_t n) { // the kernel's lives in string.cpp
    if (len + n > limit) return false;
    char* p = static_cast<char*>(realloc(data, len + n + 1));
    if (!p) return false;
    if (n) memcpy(p + len, d, n);
    data = p; len += n; cap = len + 1; data[len] = 0;
    return true;
}
void faxRows(const uint8_t*, size_t, int, int, int, bool, bool, Buffer&) {}

static std::vector<uint8_t> load(const std::string& path) {
    std::vector<uint8_t> v;
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) { perror(path.c_str()); exit(2); }
    for (int c; (c = fgetc(f)) != EOF;) v.push_back(static_cast<uint8_t>(c));
    fclose(f);
    return v;
}
// jpeg2000: files named on the command line, damaged at random; what comes out is compared by hand
// (the reader was checked against opj_decompress of OpenJPEG).
static int damaged2000(int argc, char** argv) {
    int read = 0;
    for (int i = 2; i < argc; i++) {
        const std::vector<uint8_t> good = load(argv[i]);
        Samples s;
        if (jpeg2000(good.data(), good.size(), false, s)) read++; else printf("scans: %s cannot be read\n", argv[i]);
        kfree(s.px);
        for (int round = 0; round < 150; round++) {
            std::vector<uint8_t> bad = good;
            for (int k = rand() % 8; k >= 0; k--) bad[static_cast<size_t>(rand()) % (rand() & 1 ? bad.size() : bad.size() < 260 ? bad.size() : 260)] = static_cast<uint8_t>(rand());
            if (rand() % 5 == 0) bad.resize(static_cast<size_t>(rand()) % bad.size() + 1);
            bad.shrink_to_fit();
            jpeg2000(bad.data(), bad.size(), rand() & 1, s);
            kfree(s.px);
        }
    }
    printf("scans: %d of %d JPEG 2000 files read, damaged ones did no harm\n", read, argc - 2);
    return read != argc - 2;
}
int main(int argc, char** argv) {
    int wrong = 0;
    srand(1);
    if (argc > 2 && !strcmp(argv[1], "-2000")) return damaged2000(argc, argv);
    for (int i = 2; i < argc; i++) {
        const std::string base = std::string(argv[1]) + "/" + argv[i];
        const std::vector<uint8_t> shared = load(base + ".shared"), page = load(base + ".page"), want = load(base + ".pbm");
        int w = 0, h = 0, head = 0;
        sscanf(reinterpret_cast<const char*>(want.data()), "P4\n%d %d\n%n", &w, &h, &head);
        Buffer out;
        out.limit = 1u << 28;
        bool ok = jbig2(shared.data(), shared.size(), page.data(), page.size(), w, h, out) && out.len == want.size() - static_cast<size_t>(head);
        const size_t across = static_cast<size_t>(w + 7) / 8;
        for (size_t k = 0; ok && k < out.len; k++) { const int use = (k + 1) % across || w % 8 == 0 ? 255 : 255 << (8 - w % 8) & 255; if ((~out.data[k] & use) != (want[static_cast<size_t>(head) + k] & use)) ok = false; }
        if (!ok) { printf("scans: %s is wrong\n", argv[i]); wrong++; }
        out.release();
        for (int round = 0; round < 100; round++) {
            std::vector<uint8_t> a = shared, b = page;
            std::vector<uint8_t>& bad = !a.empty() && rand() & 1 ? a : b;
            for (int k = rand() % 6; k >= 0; k--) bad[static_cast<size_t>(rand()) % (rand() & 1 ? bad.size() : bad.size() < 70 ? bad.size() : 70)] = static_cast<uint8_t>(rand());
            if (rand() % 5 == 0) bad.resize(static_cast<size_t>(rand()) % bad.size());
            bad.shrink_to_fit();
            Buffer o;
            o.limit = 1u << 24;
            jbig2(a.data(), a.size(), b.data(), b.size(), w, h, o);
            o.release();
        }
    }
    printf("scans: %d pages, %d wrong\n", argc - 2, wrong);
    return wrong != 0;
}
