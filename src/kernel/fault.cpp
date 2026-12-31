#include <crypto.hpp>
#include <erase.hpp>
#include <cpu.hpp>
#include <desktop.hpp>
#include <interrupts.hpp>
#include <linux.hpp>
#include <io.hpp>
#include <serial.hpp>
#include <string.hpp>
#include <task.hpp>
#include <shell.hpp>
#include <text.hpp>

// When the processor refuses an instruction: the program at fault is closed and
// the others go on. Only a mistake of the system itself stops the machine, and
// then the screen says so.
// References: Intel SDM volume 3, chapters 6 (exceptions) and 8 (task state).
extern "C" char msrReadAt[], msrWriteAt[];
static char g_what[160];
extern uint8_t __text_start, __text_end;
static bool isKernelCode(uintptr_t a) { return a > reinterpret_cast<uintptr_t>(&__text_start) && a < reinterpret_cast<uintptr_t>(&__text_end); }
static void hexText(char* to, uintptr_t v) {
    char t[17];
    int n = 0;
    do { t[n++] = "0123456789abcdef"[v & 15]; v >>= 4; } while (v);
    while (n) *to++ = t[--n];
    *to = '\0';
}

static const char* nameOf(uintptr_t kind) {
    return kind == 0 ? "division by zero" : kind == 6 ? "unknown instruction" : kind == 8 ? "double fault" : kind == 12 ? "stack fault" : kind == 13 ? "protection fault" : kind == 14 ? "wrong memory address" : kind == 16 || kind == 19 ? "arithmetic fault" : "processor fault";
}
// Functions that read data from strangers keep this number behind their buffers (WARY in the
// Makefile). If it has changed when they are done, something wrote too far: the program ends.
extern "C" { uintptr_t __stack_chk_guard = 0; void __stack_chk_fail() __attribute__((noreturn, used)); void __stack_chk_fail() { Serial::writeString("[fault] written past a buffer\n"); for (;;) asm volatile("ud2"); } }
void guardStacks() { // once, while nothing of that kind runs
    uintptr_t v; rng_bytes(reinterpret_cast<uint8_t*>(&v), sizeof(v)); __stack_chk_guard = v & ~static_cast<uintptr_t>(255); } // the zero stops text from giving it away
static void crashed() { // in the place of the instruction, on the stack of the task
    char what[sizeof(g_what)];
    copyText(what, sizeof(what), g_what);
    asm volatile("sti");
    g_noSwitch = 0;
    Task* t = taskCurrent();
    t->crashed = true;
    err("%s", what);
    shellCrashed();
    t->state = TASK_DONE;
    for (;;) taskYield();
}
void faultHang(uintptr_t* ip) { // from the timer: this task has let nobody run for too long
    Task* t = taskCurrent();
    char at[32];
    hexText(at, *ip);
    formatText(g_what, sizeof(g_what), "%s: it stopped answering and was closed (at %s)\n", t->name ? t->name : "system", at);
    Serial::writeString("[fault] ");
    Serial::writeString(g_what);
#if defined(__x86_64__)
    ip[3] = ((ip[3] - 256) & ~static_cast<uintptr_t>(15)) - 8; // its stack; without a change of level the 32-bit processor has not saved it
#endif
    *ip = reinterpret_cast<uintptr_t>(crashed);
}
extern "C" void faultHandler(Regs* r) {
    static int deep = 0;
    if (r->kind == 13 && (r->ip == reinterpret_cast<uintptr_t>(msrReadAt) || r->ip == reinterpret_cast<uintptr_t>(msrWriteAt))) { r->ip += 2; r->cx = static_cast<decltype(r->cx)>(-1); return; }
    uintptr_t address, sp;
    asm volatile("mov %%cr2, %0" : "=r"(address));
#if defined(__x86_64__)
    sp = r->sp;
#else
    sp = reinterpret_cast<uintptr_t>(r + 1);
#endif
    if (++deep > 2) rebootMachine();
    Task* t = taskCurrent();
    char at[32], to[32];
    hexText(at, r->ip); hexText(to, r->kind == 14 ? address : r->error);
    formatText(g_what, sizeof(g_what), "%s: stopped by a mistake in it (%s, %s at %s)\n", t && t->name ? t->name : "system", nameOf(r->kind), to, at);
    Serial::writeString("[fault] ");
    Serial::writeString(g_what);
    for (uintptr_t* v = reinterpret_cast<uintptr_t*>(r); v <= reinterpret_cast<uintptr_t*>(&r->ax); v++) { hexText(at, *v); Serial::writeString(" "); Serial::writeString(at); }
    Serial::writeString("\n");
    for (int i = 0, n = 0; i < 400 && n < 14; i++) { // who called: whatever looks like an address of the kernel's code
        uintptr_t v = reinterpret_cast<uintptr_t*>(sp & ~(sizeof(uintptr_t) - 1))[i];
        if (r->kind == 8 || !isKernelCode(v)) continue;
        hexText(at, v); Serial::writeString(" "); Serial::writeString(at); n++;
    }
    Serial::writeString("\n");
    bool own = t && t->stack && sp > reinterpret_cast<uintptr_t>(t->stack) + 4096 && sp <= reinterpret_cast<uintptr_t>(t->stack) + t->stackSize;
    if (own && r->flags & 0x200 && r->kind != 8) {
        deep = 0;
#if defined(__x86_64__)
        r->sp = ((sp - 256) & ~static_cast<uintptr_t>(15)) - 8;
#endif
        r->ip = reinterpret_cast<uintptr_t>(crashed);
        return;
    }
    deskGoodbye("MrHakOS made a mistake and has to restart");
    for (uint32_t i = 0; i < 12000000; i++) io_wait(); // about 12 seconds
    eraseMemory(false);
}

#define PLAIN(n) ".globl fault" #n "\nfault" #n ": " PUSH " $0\n" PUSH " $" #n "\njmp faultAll\n"
#define CODED(n) ".globl fault" #n "\nfault" #n ": " PUSH " $" #n "\njmp faultAll\n"
#if defined(__x86_64__)
#define PUSH "pushq"
asm(".text\n" PLAIN(0) PLAIN(6) PLAIN(7) CODED(8) CODED(10) CODED(11) CODED(12) CODED(13) CODED(14) PLAIN(16) CODED(17) PLAIN(19)
    "faultAll:\npush %rax\npush %rbx\npush %rcx\npush %rdx\npush %rsi\npush %rdi\npush %rbp\npush %r8\npush %r9\npush %r10\npush %r11\npush %r12\npush %r13\npush %r14\npush %r15\n"
    // From a program: go on with the stack of its task, where one may wait.
    "testb $3, 144(%rsp)\njz 1f\n"
    "mov linuxKernelCr3(%rip), %rax\nmov %rax, %cr3\n"
    "mov %rsp, %rsi\nmov linuxStack(%rip), %rdi\nsub $176, %rdi\nmov %rdi, %rsp\nmov $22, %ecx\ncld\nrep movsq\n"
    "mov %rsp, %rdi\ncall linuxFault\nmov %rsp, %rdi\njmp linuxReturn\n"
    "1: mov %rsp, %rdi\ncld\ncall faultHandler\n"
    "pop %r15\npop %r14\npop %r13\npop %r12\npop %r11\npop %r10\npop %r9\npop %r8\npop %rbp\npop %rdi\npop %rsi\npop %rdx\npop %rcx\npop %rbx\npop %rax\nadd $16, %rsp\niretq\n");
#else
#define PUSH "pushl"
asm(".text\n" PLAIN(0) PLAIN(6) PLAIN(7) CODED(8) CODED(10) CODED(11) CODED(12) CODED(13) CODED(14) PLAIN(16) CODED(17) PLAIN(19)
    "faultAll:\npusha\nmov %esp, %eax\nmov %esp, %ebx\nand $-16, %esp\nsub $12, %esp\npush %eax\ncld\ncall faultHandler\nmov %ebx, %esp\npopa\nadd $8, %esp\niret\n");
#endif
#define X(n) extern "C" void fault##n();
#define ALL X(0) X(6) X(7) X(8) X(10) X(11) X(12) X(13) X(14) X(16) X(17) X(19)
ALL
#undef X
void* faultEntry(int n) {
    switch (n) {
#define X(n) case n: return reinterpret_cast<void*>(fault##n);
        ALL
#undef X
    }
    return nullptr;
}
#if defined(__x86_64__)
// A stack of its own for these, as the one in use may be what is broken.
static uint8_t g_faultStack[8192] __attribute__((aligned(16), section(".bss.low"))); // .bss.low: there while a program runs
static uint32_t g_state[26] __attribute__((section(".bss.low")));                       // the task state: only its first interrupt stack counts
static uint64_t g_table[18] __attribute__((aligned(16), section(".bss.low")));
bool faultStack() {
    struct { uint16_t limit; uint64_t base; } __attribute__((packed)) now;
    asm volatile("sgdt %0" : "=m"(now));
    uint32_t n = (now.limit + 1u) / 8;
    if (n < 2 || n > 12) return false;
    memcpy(g_table, reinterpret_cast<void*>(now.base), n * 8);
    uint64_t top = reinterpret_cast<uint64_t>(g_faultStack) + sizeof(g_faultStack), at = reinterpret_cast<uint64_t>(g_state);
    g_state[9] = static_cast<uint32_t>(top); g_state[10] = static_cast<uint32_t>(top >> 32);
    g_state[25] = sizeof(g_state) << 16;            // no map of ports
    g_table[n] = (sizeof(g_state) - 1) | (at & 0xFFFFFF) << 16 | 0x89ull << 40 | (at >> 24 & 0xFF) << 56;
    g_table[n + 1] = at >> 32;
    g_table[n + 2] = 0x00AF9A000000FFFFull;         // the kernel's own pair again, side by side as `syscall` wants it
    g_table[n + 3] = 0x00AF92000000FFFFull;
    g_table[n + 4] = 0x00CFF2000000FFFFull;         // for programs: data, code
    g_table[n + 5] = 0x00AFFA000000FFFFull;
    linuxKernelCode = static_cast<uint16_t>((n + 2) * 8);
    now.limit = static_cast<uint16_t>((n + 6) * 8 - 1);
    now.base = reinterpret_cast<uint64_t>(g_table);
    asm volatile("lgdt %0\nltr %1" : : "m"(now), "r"(static_cast<uint16_t>(n * 8)));
    return true;
}
void faultStackFor(uint64_t top) { g_state[1] = static_cast<uint32_t>(top); g_state[2] = static_cast<uint32_t>(top >> 32); } // where interrupts of a program go
#endif
