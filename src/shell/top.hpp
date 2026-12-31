#ifndef TOP_HPP
#define TOP_HPP

#include <stdint.h>

// What the machine was doing during the last minutes, one sample a second.
struct History {
    static const int KEEP = 256;
    uint16_t cpu[KEEP], memory[KEEP];   // thousandths
    uint32_t received[KEEP], sent[KEEP]; // bytes a second
    int next, count;
    uint32_t number;                    // of samples so far
    int at(int back) const { return (next - 1 - back + 2 * KEEP) % KEEP; } // 0 = the newest
};
extern History g_load;
void sampleSystem();                    // from waiting loops; does nothing until a second has passed
struct Task;
int tasksCollect(Task** list, int most, int order); // by processor, time, name, where, memory; the threads of a program count as one
const char* taskLabel(const Task* t);
int cmdTop(int argc, char** argv);

#endif
