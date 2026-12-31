#ifndef TASK_HPP
#define TASK_HPP

#include <stddef.h>
#include <stdint.h>

// Cooperative tasks: background jobs of the shell and helpers such as spare Tor
// circuits. A task gives up the CPU only inside cpuRelax() (it waits for
// something) or interruptRequested() (it has run for a while), so code between
// those calls never sees another task's changes. Anything held across them needs
// a Mutex. Two exceptions, both from the timer: inside a TaskOpen the others get
// their turn at any instruction, and a task that lets nobody run for HANG_MS is closed.
struct Console;                 // console.hpp
enum TaskState : uint8_t { TASK_READY, TASK_STOPPED, TASK_DONE };

struct Task {
    int id;
    TaskState state;
    bool idle;              // called cpuRelax() since the CPU last slept
    bool crashed;           // closed by the processor (fault.cpp)
    bool killed;            // interruptRequested() stays true from now on
    void* sp;               // saved stack pointer while not running
    uint8_t* stack;         // null for the boot task
    size_t stackSize;
    uint8_t* locals;        // saved copies of everything given to taskLocal()
    void (*entry)(void*);
    void* arg;
    bool user;              // belongs to a shell, not to the system
    int open;               // TaskOpen: the timer may let others run here
    int held;               // mutexes it holds; it must not be stopped then
    bool keep;              // somebody will taskReap() it; else it goes by itself
    const char* name;       // for ps; must outlive the task
    uint32_t startMs;
    uint64_t cycles, seenCycles; // of the processor: used so far, and at the last sample
    uint16_t share;         // of the last second, in thousandths
    Console* console;       // the terminal it belongs to; new tasks inherit it
    void* linux;            // the thread of a Linux program that it runs (linux.cpp)
    Task* next;
};

void taskInit();
void taskTimes(uint64_t* all, uint64_t* idle);   // processor cycles since the start
uint32_t taskCyclesPerMs();
uint32_t taskMillis(const Task* t);             // processor time used
// Register a global that every task has its own copy of. A new task starts with
// the values its creator had. Only during boot, before the first taskStart().
void taskLocal(void* p, size_t n);
// Null if out of memory. The task runs at the caller's next wait.
Task* taskStart(void (*entry)(void*), void* arg, const char* name, size_t stack = 128u << 10);
size_t taskStackLeft();
Task* taskCurrent();
Task* taskFirst();              // walk with ->next; for ps
void taskReap(Task* t);         // free a finished task
void taskYield();               // let the others run once
struct TaskHold { char name[24]; uint32_t since, ms; uintptr_t at; }; // the longest times without a turn for the others
const TaskHold* taskHolds();    // 16 of them, ms 0: unused
void taskPause();               // nothing to do: used by cpuRelax()
void taskSlice();               // yield if this task has run for long
void taskWaitUntil(uint32_t ms);  // the others run; at that time this one goes first
void taskStopSelf();            // sleep until somebody sets TASK_READY
// Around long calculations on memory that no other task uses. Allocating is fine
// (heap.cpp holds g_noSwitch meanwhile); files, windows and other shared things are not.
struct TaskOpen {
    TaskOpen() { if (Task* t = taskCurrent()) t->open++; }
    ~TaskOpen() { if (Task* t = taskCurrent()) t->open--; }
};
struct TaskShut { // the opposite, inside: things of the whole system follow
    Task* t; int was;
    TaskShut() : t(taskCurrent()), was(t ? t->open : 0) { if (t) t->open = 0; }
    ~TaskShut() { if (t) t->open = was; }
};
// No task switch while held; used around the packet receive path.
extern int g_noSwitch;

// Recursive lock. Waiting ends early (returning false) when interrupted.
struct Mutex {
    Task* owner;
    int depth;
    bool lock(bool patient = false);    // patient: wait even when interrupted
    void unlock();
};
struct Locked {
    Mutex& m;
    bool ok;
    explicit Locked(Mutex& mutex) : m(mutex), ok(mutex.lock()) {}
    ~Locked() { if (ok) m.unlock(); }
};

#endif
