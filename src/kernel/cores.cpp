#include <cores.hpp>
bool g_coresNever = false;

#if defined(__x86_64__)
#include <acpi.hpp>
#include <cpu.hpp>
#include <power.hpp>
#include <erase.hpp>
#include <heap.hpp>
#include <interrupts.hpp>
#include <linux.hpp>
#include <memory.hpp>
#include <serial.hpp>
#include <string.hpp>
#include <task.hpp>
#include <text.hpp>

// References: Intel SDM volume 3, chapters 9.4 (waking other processors), 11 (local APIC),
// 6.14 (interrupts in 64-bit mode); ACPI 6.5 chapter 5.2.12 (the list of processors).
//
// A program that computes for longer than a tick of the clock is given to a free core
// (linuxTick in linux.cpp). There it runs in its own memory, exactly as on the first core. Any
// call, fault or interrupt brings that core back to coreMain, which keeps the registers and
// wakes the first core. The task of the program, which has waited there, goes on with them as
// if all had happened on the first core. No kernel code but this file runs on two cores.

static const int MOST = 15;
enum State : int { ABSENT, FREE, RUNNING, DONE, DEAD };
struct Core { // The entries below know the first ones by their place. All of it lies in the part of the kernel that is there while a program runs
    uint64_t kernelSp, userSp, userTables, kernelTables, doorTop;
    Core* self;
    Regs regs;
    volatile int state;
    uint32_t id;                        // of its local APIC
    uint8_t* fp;
    uint64_t fs, gs, address, since;
    Task* waits;                        // whose program it is
    uint64_t table[18];
    uint32_t tss[26];
    uint8_t door[1024] __attribute__((aligned(16)));
    uint8_t stack[8192] __attribute__((aligned(16)));
};
static_assert(__builtin_offsetof(Core, regs) == 48, "the entries below use it");
#define LOW __attribute__((section(".bss.low")))
static Core g_core[MOST] __attribute__((aligned(4096), section(".bss.low")));
LOW static uint64_t g_gates[512] __attribute__((aligned(4096)));
static int g_count = 0;                 // that answered
static bool g_stopped = false;
static uint64_t g_cr0, g_cr3, g_cr4, g_pat, g_efer;
static uint16_t g_taskState, g_tableSize;

static uint64_t rdmsr(uint32_t n) { uint32_t a, d; asm volatile("rdmsr" : "=a"(a), "=d"(d) : "c"(n)); return static_cast<uint64_t>(d) << 32 | a; }
static void wrmsr(uint32_t n, uint64_t v) { asm volatile("wrmsr" : : "c"(n), "a"(static_cast<uint32_t>(v)), "d"(static_cast<uint32_t>(v >> 32))); }

// ---------------------------------------------------------------------------
// The way into a program and out of it, on another core. While the kernel's code runs there,
// GS points to its Core; `swapgs` changes that with the GS of the program.
// ---------------------------------------------------------------------------
extern "C" void coreEnter(Core* c);
extern "C" void coreCall();
extern "C" char coreGates[];
extern "C" void coreOwnTrap(uint64_t kind);
#define GATE(kind, error) ".balign 16\n" error "pushq $" kind "\njmp coreTrap\n"
#define PLAIN "pushq $0\n"
asm(".text\n.globl coreEnter\ncoreEnter:\n"
    "push %rbp\npush %rbx\npush %r12\npush %r13\npush %r14\npush %r15\nmov %rsp, %gs:0\n"
    "cld\nlea 48(%rdi), %rsi\nmov 32(%rdi), %rdi\nsub $176, %rdi\nmov %rdi, %rsp\nmov $22, %ecx\nrep movsq\n"
    "pop %r15\npop %r14\npop %r13\npop %r12\npop %r11\npop %r10\npop %r9\npop %r8\npop %rbp\npop %rdi\npop %rsi\npop %rdx\npop %rcx\npop %rbx\n"
    "mov %gs:16, %rax\nmov %rax, %cr3\npop %rax\nadd $16, %rsp\nswapgs\niretq\n"
    // A system call: the processor changes neither the stack nor the memory.
    ".globl coreCall\ncoreCall:\nswapgs\nmov %rsp, %gs:8\nmov %gs:32, %rsp\n"
    "pushq linuxUserSs(%rip)\npushq %gs:8\npush %r11\npushq linuxUserCs(%rip)\npush %rcx\npush %rax\npushq $128\njmp 2f\n"
    "coreTrap:\ntestb $3, 24(%rsp)\njz 3f\nswapgs\n"
    "2: push %rax\npush %rbx\npush %rcx\npush %rdx\npush %rsi\npush %rdi\npush %rbp\npush %r8\npush %r9\npush %r10\npush %r11\npush %r12\npush %r13\npush %r14\npush %r15\n"
    "cld\nmov %gs:24, %rax\nmov %rax, %cr3\nmov %rsp, %rsi\nmov %gs:40, %rdi\nadd $48, %rdi\nmov $22, %ecx\nrep movsq\n"
    "mov %gs:0, %rsp\npop %r15\npop %r14\npop %r13\npop %r12\npop %rbx\npop %rbp\nret\n"
    // The core was in coreMain: it was woken, or that code is wrong.
    "3: push %rax\npush %rcx\npush %rdx\npush %rsi\npush %rdi\npush %r8\npush %r9\npush %r10\npush %r11\nmov 72(%rsp), %rdi\ncld\nmov %rsp, %rax\nand $-16, %rsp\npush %rax\npush %rax\ncall coreOwnTrap\npop %rax\nmov %rax, %rsp\n"
    "pop %r11\npop %r10\npop %r9\npop %r8\npop %rdi\npop %rsi\npop %rdx\npop %rcx\npop %rax\nadd $16, %rsp\niretq\n"
    ".balign 16\n.globl coreGates\ncoreGates:\n"
    GATE("0", PLAIN) GATE("1", PLAIN) GATE("2", PLAIN) GATE("3", PLAIN) GATE("4", PLAIN) GATE("5", PLAIN) GATE("6", PLAIN) GATE("7", PLAIN)
    GATE("8", "") GATE("9", PLAIN) GATE("10", "") GATE("11", "") GATE("12", "") GATE("13", "") GATE("14", "") GATE("15", PLAIN)
    GATE("16", PLAIN) GATE("17", "") GATE("18", PLAIN) GATE("19", PLAIN) GATE("0xF1", PLAIN) GATE("0xFF", PLAIN));
extern "C" uint64_t linuxUserSs, linuxUserCs;

extern "C" void coreOwnTrap(uint64_t kind) {
    if (kind == CALLED_BACK) { apicServed(); return; }
    if (kind == 0xFF) return;           // a stray one
    Core* c;
    asm volatile("mov %%gs:40, %0" : "=r"(c));
    c->state = DEAD;                    // whoever waits for it goes on without
    for (;;) asm volatile("cli\n hlt");
}

static void prepare(Core* c) { // on the new core
    struct { uint16_t limit; uint64_t base; } __attribute__((packed)) table = {static_cast<uint16_t>(g_tableSize - 1), reinterpret_cast<uint64_t>(c->table)}, gates = {4095, reinterpret_cast<uint64_t>(g_gates)};
    asm volatile("mov %0, %%cr3" : : "r"(g_cr3));
    asm volatile("mov %0, %%cr4" : : "r"(g_cr4));
    asm volatile("mov %0, %%cr0" : : "r"(g_cr0));
    asm volatile("lgdt %0" : : "m"(table));
    asm volatile("pushq %0\n lea 1f(%%rip), %%rax\n pushq %%rax\n lretq\n 1:" : : "r"(static_cast<uint64_t>(linuxKernelCode)) : "rax", "memory");
    asm volatile("mov %0, %%ds\n mov %0, %%es\n mov %0, %%ss\n mov %1, %%fs\n mov %1, %%gs" : : "r"(linuxKernelCode + 8), "r"(0));
    asm volatile("ltr %0" : : "r"(g_taskState));
    asm volatile("lidt %0" : : "m"(gates));
    wrmsr(0xC0000080, g_efer);
    wrmsr(0x277, g_pat);                // the same kinds of memory as on the first core
    wrmsr(0xC0000081, static_cast<uint64_t>(linuxKernelCode) << 32);
    wrmsr(0xC0000082, reinterpret_cast<uint64_t>(coreCall));
    wrmsr(0xC0000084, 0x47700);
    wrmsr(0xC0000101, reinterpret_cast<uint64_t>(c)); // GS
    wrmsr(0xC0000102, 0);
    asm volatile("fninit");
    apicForCore();
    cpuSameSpeed(false);
}
static void idle(Core* c) { // interrupts are off
    uint32_t hint;
    if (!powerDeep(&hint)) { asm volatile("sti\n hlt"); return; }
    asm volatile("monitor" : : "a"(&c->state), "c"(0), "d"(0));
    if (c->state == RUNNING) return;
    asm volatile("sti\n mwait" : : "a"(hint), "c"(0));
}
extern "C" void coreMain(Core* c) {
    prepare(c);
    __atomic_store_n(&c->state, static_cast<int>(FREE), __ATOMIC_RELEASE);
    for (;;) {
        asm volatile("cli");
        if (__atomic_load_n(&c->state, __ATOMIC_ACQUIRE) != RUNNING) { idle(c); continue; }
        wrmsr(0xC0000100, c->fs);
        wrmsr(0xC0000102, c->gs);
        asm volatile("fxrstor (%0)" : : "r"(c->fp) : "memory");
        coreEnter(c);
        asm volatile("fxsave (%0)" : : "r"(c->fp) : "memory");
        if (c->regs.kind == 14) asm volatile("mov %%cr2, %0" : "=r"(c->address));
        if (c->regs.kind == CALLED_BACK) apicServed();
        __atomic_store_n(&c->state, static_cast<int>(DONE), __ATOMIC_RELEASE);
        apicSend(apicFirst(), WAKE_VECTOR);
    }
}

// ---------------------------------------------------------------------------
// Waking them
// ---------------------------------------------------------------------------
extern "C" const uint8_t wakeCode[], wakeEnd[], wakeNumbers[], wakeTable[], wakeJump[];
static void rest(uint32_t ms) { for (uint32_t t = timerMillis(); timerMillis() - t < ms;) cpuRelax(); }
static bool isTable(uint64_t at) { // in use as a page table
    uint64_t cr3;
    asm volatile("mov %%cr3, %0" : "=r"(cr3));
    const uint64_t* top = reinterpret_cast<const uint64_t*>(cr3 & 0xFFFFFFFFF000ull);
    if (reinterpret_cast<uint64_t>(top) == at) return true;
    for (int i = 0; i < 512; i++) if (top[i] & 1) {
        const uint64_t* t = reinterpret_cast<const uint64_t*>(top[i] & 0xFFFFFFFFF000ull);
        if (reinterpret_cast<uint64_t>(t) == at) return true;
        for (int k = 0; k < 512; k++) if (t[k] & 1 && !(t[k] & 0x80) && (t[k] & 0xFFFFFFFFF000ull) == at) return true;
    }
    return false;
}
static uint8_t* lowPage() { // below 1 MB, memory that nobody uses
    static RamSpan s[SPANS];
    const int n = ramSpans(s);
    static const uint32_t TRY[] = {0x8000, 0x9000, 0x6000, 0x5000, 0x20000, 0x30000, 0x40000, 0x50000, 0x60000};
    for (uint32_t at : TRY) for (int i = 0; i < n; i++) if (s[i].from <= at && s[i].to >= at + 4096 && !isTable(at)) return reinterpret_cast<uint8_t*>(static_cast<uintptr_t>(at));
    return nullptr;
}
static void coresTask(void*) {
    rest(300);                          // the desktop first
    uint32_t ids[64];
    const int found = acpiCores(ids, 64);
    uint8_t* page = lowPage();
    if (found < 2 || !linuxKernelCode || !apicReady() || !page) { Serial::writeString("[cores] one core\n"); return; }
    linuxPrepare();
    // Page tables for the first steps, in which that low page may be executed.
    uint64_t* t = static_cast<uint64_t*>(kmallocAligned(3 * 4096, 4096));
    if (!t || reinterpret_cast<uint64_t>(t) >> 32) { kfree(t); return; }
    memset(t, 0, 3 * 4096);
    t[0] = reinterpret_cast<uint64_t>(t + 512) | 3;
    t[512] = reinterpret_cast<uint64_t>(t + 1024) | 3;
    for (uint64_t i = 0; i < 512; i++) t[1024 + i] = i << 21 | 0x83;

    asm volatile("mov %%cr0, %0" : "=r"(g_cr0));
    asm volatile("mov %%cr3, %0" : "=r"(g_cr3));
    asm volatile("mov %%cr4, %0" : "=r"(g_cr4));
    g_pat = rdmsr(0x277);
    g_efer = rdmsr(0xC0000080);
    cpuSameSpeed(true);
    struct { uint16_t limit; uint64_t base; } __attribute__((packed)) now;
    asm volatile("sgdt %0" : "=m"(now));
    asm volatile("str %0" : "=r"(g_taskState));
    g_tableSize = static_cast<uint16_t>(now.limit + 1);
    auto gate = [](int vector, int k) {
        const uint64_t at = reinterpret_cast<uint64_t>(coreGates) + static_cast<uint64_t>(k) * 16;
        g_gates[vector * 2] = (at & 0xFFFF) | static_cast<uint64_t>(linuxKernelCode) << 16 | (vector == 3 ? 0xEEull : 0x8Eull) << 40 | (at >> 16 & 0xFFFF) << 48;
        g_gates[vector * 2 + 1] = at >> 32;
    };
    for (int i = 0; i < 20; i++) gate(i, i);
    gate(static_cast<int>(CALLED_BACK), 20);
    gate(0xFF, 21);

    static uint8_t before[4096];
    memcpy(before, page, 4096);
    const uint32_t size = static_cast<uint32_t>(wakeEnd - wakeCode), low = static_cast<uint32_t>(reinterpret_cast<uintptr_t>(page));
    memcpy(page, wakeCode, size);
    auto word = [&](const uint8_t* at, int more, uint32_t add) { uint32_t v; memcpy(&v, page + (at - wakeCode) + more, 4); v += add; memcpy(page + (at - wakeCode) + more, &v, 4); };
    word(wakeTable, 2, low);
    word(wakeJump, 0, low);
    int count = 0;
    for (int i = 0; i < found && count < MOST && !g_stopped; i++) {
        if (ids[i] == apicFirst()) continue;
        Core* c = &g_core[count];
        memset(static_cast<void*>(c), 0, sizeof(Core));
        c->self = c; c->id = ids[i]; c->kernelTables = g_cr3;
        c->doorTop = reinterpret_cast<uint64_t>(c->door + sizeof(c->door));
        memcpy(c->table, reinterpret_cast<void*>(now.base), g_tableSize);
        const uint64_t tss = reinterpret_cast<uint64_t>(c->tss);
        c->tss[1] = static_cast<uint32_t>(c->doorTop); c->tss[2] = static_cast<uint32_t>(c->doorTop >> 32);
        c->tss[25] = sizeof(c->tss) << 16;
        c->table[g_taskState / 8] = (sizeof(c->tss) - 1) | (tss & 0xFFFFFF) << 16 | 0x89ull << 40 | (tss >> 24 & 0xFF) << 56;
        c->table[g_taskState / 8 + 1] = tss >> 32;
        struct { uint32_t tables, efer; uint64_t stack, argument, go; } n = {static_cast<uint32_t>(reinterpret_cast<uint64_t>(t)), static_cast<uint32_t>(g_efer & 0x900) | 0x100, reinterpret_cast<uint64_t>(c->stack + sizeof(c->stack)), reinterpret_cast<uint64_t>(c), reinterpret_cast<uint64_t>(coreMain)};
        memcpy(page + (wakeNumbers - wakeCode), &n, sizeof(n));
        asm volatile("wbinvd" ::: "memory");
        apicSend(c->id, 0x4500);        // INIT
        rest(10);
        for (int turn = 0; turn < 2 && c->state == ABSENT; turn++) {
            apicSend(c->id, 0x4600 | low >> 12); // begin there
            for (uint32_t w = timerMillis(); c->state == ABSENT && timerMillis() - w < (turn ? 100u : 5u);) cpuRelax();
        }
        if (__atomic_load_n(&c->state, __ATOMIC_ACQUIRE) == FREE) count++;
        else { apicSend(c->id, 0x4500); rest(2); } // it does not answer: back to waiting, and its place is for the next one
    }
    memcpy(page, before, 4096);
    kfree(t);
    g_count = count;
    char line[64];
    formatText(line, sizeof(line), "[cores] %d of %d in use\n", count + 1, found);
    Serial::writeString(line);
}
void coresStart() { if (!g_coresNever && timerInterruptsLive()) taskStart(coresTask, nullptr, "cores"); }
void coresStop() {
    g_stopped = true;
    const int n = g_count;
    g_count = 0;
    for (int i = 0; i < n; i++) apicSend(g_core[i].id, 0x4500); // INIT: they stop where they are and touch no memory
}
int coresReady() { return g_count; }

// ---------------------------------------------------------------------------
// Used by linux.cpp, on the first core
// ---------------------------------------------------------------------------
extern "C" void coresWoke() {
    apicServed();
    for (int i = 0; i < g_count; i++) if (g_core[i].state >= DONE && g_core[i].waits) g_core[i].waits->idle = false;
}
static uint64_t cycles() { uint32_t a, d; asm volatile("rdtsc" : "=a"(a), "=d"(d)); return static_cast<uint64_t>(d) << 32 | a; }
static uint64_t g_worked = 0;
uint64_t coresWorked() { return g_worked; }
void coreCount(Core* c) {
    const uint64_t now = cycles();
    taskCurrent()->cycles += now - c->since;
    g_worked += now - c->since;
    c->since = now;
}
void coresTurn() { // all are taken: whoever has had one for long lets another program have it
    static uint32_t last = 0;
    static int next = 0;
    if (!g_count || timerMillis() - last < 50) return;
    last = timerMillis();
    next = (next + 1) % g_count;
    coreRecall(&g_core[next]);
}
Core* coreRun(const Regs* r, uint8_t* fp, uint64_t fs, uint64_t gs, uint64_t tables) {
    for (int i = 0; i < g_count; i++) {
        Core* c = &g_core[i];
        if (c->state != FREE) continue;
        c->regs = *r;
        c->fp = fp; c->fs = fs; c->gs = gs; c->userTables = tables; c->address = 0;
        c->since = cycles();
        c->waits = taskCurrent();
        __atomic_store_n(&c->state, static_cast<int>(RUNNING), __ATOMIC_RELEASE);
        apicSend(c->id, CALLED_BACK);   // out of its sleep
        return c;
    }
    return nullptr;
}
bool coreDone(Core* c) { const int s = __atomic_load_n(&c->state, __ATOMIC_ACQUIRE); return s == DONE || s == DEAD; }
uint64_t coreEnd(Core* c, Regs* r) {
    c->waits = nullptr;
    if (c->state == DEAD) { r->kind = 13; return 0; } // nobody knows how far it came: it ends
    *r = c->regs;
    const uint64_t at = c->address;
    __atomic_store_n(&c->state, static_cast<int>(FREE), __ATOMIC_RELEASE);
    return at;
}
void coreRecall(Core* c) { if (c->state == RUNNING) apicSend(c->id, CALLED_BACK); }
void coresLeave(uint64_t tables) {
    for (int i = 0; i < g_count; i++) {
        Core* c = &g_core[i];
        if (c->state != RUNNING || c->userTables != tables) continue;
        for (uint32_t n = 0; !coreDone(c); n++) { if (!(n & 0xFFFF)) coreRecall(c); asm volatile("pause"); }
    }
}
#endif
