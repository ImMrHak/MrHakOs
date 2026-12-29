#include <task.hpp>
#include <console.hpp>
#include <heap.hpp>
#include <interrupts.hpp>
#include <linux.hpp>
#include <power.hpp>
#include <serial.hpp>
#include <string.hpp>

static const uint32_t CANARY = 0x5AFE57ACu;
static Task g_boot;
static Task* g_current = nullptr;
static uint32_t g_since = 0;        // when the current task was switched in
static uint64_t g_startCycles, g_sinceCycles, g_idleCycles;
static uint32_t g_startMs;
static int g_nextId = 2;
int g_noSwitch = 0;

struct Local { void* p; uint32_t n; };
static Local g_locals[64];
static int g_localCount = 0;
static uint32_t g_localBytes = 0;

static uint64_t cycles() { uint32_t a, d; asm volatile("rdtsc" : "=a"(a), "=d"(d)); return static_cast<uint64_t>(d) << 32 | a; }
static void account() { uint64_t now = cycles(); g_current->cycles += now - g_sinceCycles; g_sinceCycles = now; }
// Sleep until the next interrupt.
static void nap() {
    account();
    if (!powerNap()) asm volatile("sti; hlt");
    uint64_t now = cycles();
    g_idleCycles += now - g_sinceCycles;
    g_sinceCycles = now;
}
void taskTimes(uint64_t* all, uint64_t* idle) { account(); *all = g_sinceCycles - g_startCycles; *idle = g_idleCycles; }
uint32_t taskCyclesPerMs() {
    uint32_t ms = timerMillis() - g_startMs;
    uint32_t rate = ms ? static_cast<uint32_t>((cycles() - g_startCycles) / ms) : 0;
    return rate ? rate : 1;
}
uint32_t taskMillis(const Task* t) {
    return static_cast<uint32_t>(t->cycles / taskCyclesPerMs());
}

void taskInit() {
    g_startCycles = g_sinceCycles = cycles();
    g_startMs = timerMillis();
    g_boot.id = 1;
    g_boot.name = "kernel";
    g_boot.state = TASK_READY;
    g_boot.console = g_front = &g_consoles[0];
    g_current = g_front->foreground = &g_boot;
}
void taskLocal(void* p, size_t n) {
    if (g_localCount == static_cast<int>(sizeof(g_locals) / sizeof(g_locals[0]))) { Serial::writeString("[task] too many task locals\n"); return; }
    g_locals[g_localCount++] = {p, static_cast<uint32_t>(n)};
    g_localBytes += static_cast<uint32_t>(n);
}
static void saveLocals(Task* t) {
    uint8_t* at = t->locals;
    for (int i = 0; i < g_localCount; i++) { memcpy(at, g_locals[i].p, g_locals[i].n); at += g_locals[i].n; }
}
static void loadLocals(Task* t) {
    uint8_t* at = t->locals;
    for (int i = 0; i < g_localCount; i++) { memcpy(g_locals[i].p, at, g_locals[i].n); at += g_locals[i].n; }
}

// void switchStacks(void** saveSp, void* newSp): push the callee-saved
// registers, swap stacks, pop them again.
extern "C" void switchStacks(void** saveSp, void* newSp);
#if defined(__x86_64__)
asm(".text\n.globl switchStacks\nswitchStacks:\n"
    "push %rbp\npush %rbx\npush %r12\npush %r13\npush %r14\npush %r15\n"
    "mov %rsp, (%rdi)\nmov %rsi, %rsp\n"
    "pop %r15\npop %r14\npop %r13\npop %r12\npop %rbx\npop %rbp\nret\n");
static const int SAVED = 6;
#else
asm(".text\n.globl switchStacks\nswitchStacks:\n"
    "mov 4(%esp), %eax\nmov 8(%esp), %edx\n"
    "push %ebp\npush %ebx\npush %esi\npush %edi\n"
    "mov %esp, (%eax)\nmov %edx, %esp\n"
    "pop %edi\npop %esi\npop %ebx\npop %ebp\nret\n");
static const int SAVED = 4;
#endif

static void start() {
    loadLocals(g_current);
    linuxSwitched(g_current);
    g_current->entry(g_current->arg);
    g_current->state = TASK_DONE;
    for (;;) taskYield();
}

size_t taskStackLeft() {
    uint8_t here;
    return g_current->stack ? static_cast<size_t>(&here - g_current->stack) : 96u << 10;
}

Task* taskStart(void (*entry)(void*), void* arg, const char* name, size_t STACK) {
    if (!g_boot.locals) {
        g_boot.locals = static_cast<uint8_t*>(kmalloc(g_localBytes));
        if (!g_boot.locals) return nullptr;
    }
    Task* t = static_cast<Task*>(kmalloc(sizeof(Task)));
    uint8_t* stack = static_cast<uint8_t*>(kmalloc(STACK));
    uint8_t* locals = static_cast<uint8_t*>(kmalloc(g_localBytes));
    if (!t || !stack || !locals) { kfree(t); kfree(stack); kfree(locals); return nullptr; }
    memset(t, 0, sizeof(Task));
    t->id = g_nextId++;
    t->stack = stack;
    t->stackSize = STACK;
    t->locals = locals;
    t->entry = entry;
    t->arg = arg;
    t->name = name;
    t->console = g_current->console;
    t->startMs = timerMillis();
    saveLocals(t);
    *reinterpret_cast<uint32_t*>(stack) = CANARY;
    uintptr_t* sp = reinterpret_cast<uintptr_t*>((reinterpret_cast<uintptr_t>(stack) + STACK) & ~static_cast<uintptr_t>(15));
    *--sp = 0;                      // alignment as after a call
    *--sp = reinterpret_cast<uintptr_t>(&start);
    for (int i = 0; i < SAVED; i++) *--sp = 0;
    t->sp = sp;
    Task* last = &g_boot;
    while (last->next) last = last->next;
    last->next = t;
    return t;
}

Task* taskCurrent() { return g_current; }
Task* taskFirst() { return &g_boot; }

void taskReap(Task* t) {
    if (!t || !t->stack || t == g_current || t->state != TASK_DONE) return;
    for (Task* p = &g_boot; p; p = p->next) if (p->next == t) { p->next = t->next; break; }
    kfree(t->stack);
    kfree(t->locals);
    if (t->crashed && t->held) return; // its locks still name it
    kfree(t);
}

static void sweep() {
    for (Task* t = g_boot.next; t;) { Task* n = t->next; if (t->state == TASK_DONE && !t->keep) taskReap(t); t = n; }
}

static Task* nextReady(bool busyOnly) {
    Task* t = g_current;
    do {
        t = t->next ? t->next : &g_boot;
        if (t->state == TASK_READY && !(busyOnly && t->idle) && t != g_current) return t;
    } while (t != g_current);
    return nullptr;
}

static void switchTo(Task* to) {
    Task* from = g_current;
    uint32_t now = timerMillis();
    account();
    if (from->stack && *reinterpret_cast<uint32_t*>(from->stack) != CANARY) {
        Serial::writeString("[task] STACK OVERFLOW, stopping the machine\n");
        for (;;) asm volatile("cli; hlt");
    }
    saveLocals(from);
    g_current = to;
    g_since = now;
    switchStacks(&from->sp, to->sp);
    // Back again: whoever switched here has set g_current to us.
    loadLocals(g_current);
    linuxSwitched(g_current);
}

static void enter(Task* to) { if (g_boot.locals && !g_noSwitch) switchTo(to); }

void taskYield() {
    if (g_noSwitch) return;
    if (Task* t = nextReady(false)) enter(t);
}

void taskPause() {
    if (!g_current) { asm volatile("sti; hlt"); return; }
    // While one task is busy the CPU never sleeps; the waiting ones still have to
    // look every now and then whether their time has come.
    static uint32_t roundMs = 0;
    if (timerMillis() - roundMs >= 4) {
        roundMs = timerMillis();
        for (Task* k = &g_boot; k; k = k->next) k->idle = false;
    }
    g_current->idle = true;
    if (g_noSwitch) return;
    Task* t = nextReady(true);
    if (!t) { // everybody waits: sleep until the next interrupt, then all look again
        nap();
        sweep();
        for (Task* k = &g_boot; k; k = k->next) k->idle = false;
        g_current->idle = false;
        t = nextReady(false);
    }
    if (t) enter(t);
}

void taskSlice() {
    if (g_noSwitch || timerMillis() - g_since < 15) return;
    if (Task* t = nextReady(false)) enter(t);
    g_since = timerMillis();
}

void taskStopSelf() {
    g_current->state = TASK_STOPPED;
    while (g_current->state == TASK_STOPPED) {
        if (Task* t = nextReady(false)) enter(t);
        else nap();
    }
}

bool Mutex::lock(bool patient) {
    while (depth && owner != g_current) {
        if (owner->crashed) { depth = 0; break; }
        if (!patient && interruptRequested()) return false;
        cpuRelax();
    }
    owner = g_current;
    if (!depth++) g_current->held++;
    return true;
}
void Mutex::unlock() { if (--depth == 0) { owner->held--; owner = nullptr; } }
