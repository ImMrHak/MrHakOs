// The heap of the kernel with random work: heap.cpp without a kernel. See heap.sh.
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <vector>
#include "heap.hpp"
#include "task.hpp"
void heapInit(bool high, uintptr_t start, uintptr_t end);
int g_noSwitch = 0;
void taskSlice() {}
struct Piece { uint8_t* p; size_t n; uint8_t mark; };
static void bad(const char* what) { printf("WRONG: %s\n", what); exit(1); }
int main() {
    const size_t ROOM = 256u << 20;
    uint8_t* room = static_cast<uint8_t*>(malloc(ROOM));
    heapInit(false, reinterpret_cast<uintptr_t>(room), reinterpret_cast<uintptr_t>(room + ROOM));
    const HeapStats before = heapStats();
    std::vector<Piece> held;
    srand(7);
    for (int i = 0; i < 1500000; i++) {
        if (held.size() < 40 || (held.size() < 1500 && rand() % 2)) {
            const int kind = rand() % 100;
            size_t n = kind < 70 ? rand() % 600 : kind < 95 ? rand() % 60000 : rand() % 3000000, align = 0;
            if (rand() % 6 == 0) align = 256u << rand() % 13;
            uint8_t* p = static_cast<uint8_t*>(align ? kmallocAligned(n, align) : kmallocAny(n));
            if (!p) continue;
            if (align && reinterpret_cast<uintptr_t>(p) % align) bad("not aligned");
            if (p < room || p + n > room + ROOM) bad("outside");
            const uint8_t mark = rand();
            const size_t ends = n < 64 ? n : 64;
            memset(p, mark, ends); if (n) memset(p + n - ends, mark, ends);
            held.push_back({p, n, mark});
        } else {
            const size_t k = rand() % held.size();
            Piece q = held[k];
            const size_t ends = q.n < 64 ? q.n : 64;
            for (size_t j = 0; j < ends; j++) if (q.p[j] != q.mark || q.p[q.n - 1 - j] != q.mark) bad("somebody else wrote there");
            if (rand() % 5 == 0) {
                const size_t n = q.n + rand() % 5000;
                uint8_t* p = static_cast<uint8_t*>(krealloc(q.p, n));
                if (p) { for (size_t j = 0; j < ends; j++) if (p[j] != q.mark) bad("lost while growing"); const size_t e = n < 64 ? n : 64; if (n) { memset(p, q.mark, e); memset(p + n - e, q.mark, e); } held[k] = {p, n, q.mark}; }
            } else { kfree(q.p); held[k] = held.back(); held.pop_back(); }
        }
    }
    for (Piece& q : held) kfree(q.p);
    const HeapStats after = heapStats();
    if (after.used != before.used || after.blocks != before.blocks) { printf("used %zu, blocks %u: ", after.used, after.blocks); bad("not everything came back"); }
    void* whole = kmallocAny(ROOM - 4096);
    if (!whole) bad("the pieces did not grow together again");
    puts("heap: 1.5 million steps, all right");
}
