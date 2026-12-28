#include <cpu.hpp>
#include <interrupts.hpp>
#include <serial.hpp>
#include <string.hpp>
#include <task.hpp>

// Model-specific registers that may not exist: the fault is caught, and the
// instruction skipped with ecx = -1.
// References: Intel SDM volumes 3 and 4 (HWP, turbo ratios), AMD64 volume 2
// (CPPC, P-states).
extern "C" bool msrRead(uint32_t reg, uint32_t* low, uint32_t* high);
extern "C" bool msrWrite(uint32_t reg, uint32_t low, uint32_t high);
#if defined(__x86_64__)
asm(".text\n.globl msrRead\nmsrRead:\n"
    "mov %rdx, %r8\nmov %edi, %ecx\nxor %eax, %eax\nxor %edx, %edx\n"
    ".globl msrReadAt\nmsrReadAt: rdmsr\nmov %eax, (%rsi)\nmov %edx, (%r8)\ninc %ecx\nsetnz %al\nmovzbl %al, %eax\nret\n"
    ".globl msrWrite\nmsrWrite:\nmov %edi, %ecx\nmov %esi, %eax\n"
    ".globl msrWriteAt\nmsrWriteAt: wrmsr\ninc %ecx\nsetnz %al\nmovzbl %al, %eax\nret\n");
#else
asm(".text\n.globl msrRead\nmsrRead:\n"
    "push %esi\nmov 8(%esp), %ecx\nxor %eax, %eax\nxor %edx, %edx\n"
    ".globl msrReadAt\nmsrReadAt: rdmsr\nmov 12(%esp), %esi\nmov %eax, (%esi)\nmov 16(%esp), %esi\nmov %edx, (%esi)\npop %esi\ninc %ecx\nsetnz %al\nmovzbl %al, %eax\nret\n"
    ".globl msrWrite\nmsrWrite:\nmov 4(%esp), %ecx\nmov 8(%esp), %eax\nmov 12(%esp), %edx\n"
    ".globl msrWriteAt\nmsrWriteAt: wrmsr\ninc %ecx\nsetnz %al\nmovzbl %al, %eax\nret\n");
#endif

struct Id { uint32_t a, b, c, d; };
static Id cpuid(uint32_t leaf, uint32_t sub = 0) {
    Id r;
    asm volatile("cpuid" : "=a"(r.a), "=b"(r.b), "=c"(r.c), "=d"(r.d) : "a"(leaf), "c"(sub));
    return r;
}
static bool has(uint32_t leaf) { return cpuid(leaf & 0x80000000u).a >= leaf; }

const char* cpuName() {
    static char name[49];
    if (!name[0]) {
        if (!has(0x80000004)) return "unknown";
        for (uint32_t i = 0; i < 3; i++) { Id r = cpuid(0x80000002 + i); memcpy(name + i * 16, &r, 16); }
        char* p = name;
        while (*p == ' ') p++;
        size_t n = strlen(p);
        memmove(name, p, n + 1);
        while (n && name[n - 1] == ' ') name[--n] = '\0';
    }
    return name;
}
uint32_t cpuThreads() {
    if (has(0xB)) for (uint32_t i = 2; i-- > 0;) { uint32_t n = cpuid(0xB, i).b & 0xFFFF; if (n) return n; }
    Id r = cpuid(1);
    uint32_t n = r.d & (1u << 28) ? r.b >> 16 & 255 : 1;
    return n ? n : 1;
}
bool cpuIsVirtual() { return cpuid(1).c >> 31; }

static const char* g_control = "chosen by the computer";
const char* cpuSpeedControl() { return g_control; }
void cpuFullSpeed() {
    if (cpuIsVirtual()) { g_control = "chosen by the real computer around this virtual one"; return; }
    uint32_t low, high;
    Id vendor = cpuid(0), power = has(6) ? cpuid(6) : Id{0, 0, 0, 0};
    if (vendor.b == 0x756E6547) {                               // Intel
        if (cpuid(1).a >> 8 != 0 && (cpuid(1).a >> 8 & 15) == 6 && msrRead(0x1A0, &low, &high) && high & 1u << 6) msrWrite(0x1A0, low, high & ~(1u << 6)); // turbo was off
        if (power.a & 1u << 7) {                                // it picks its own speed within limits
            if (msrWrite(0x770, 1, 0) && msrRead(0x771, &low, &high) && msrWrite(0x774, (low >> 24 & 255) | (low & 255) << 8, 0)) g_control = "highest (Intel Speed Shift)";
        } else if (cpuid(1).c & 1u << 7) {
            uint32_t ratio = 0;
            if (msrRead(0xCE, &low, &high)) ratio = low >> 8 & 255;
            if (power.a & 2 && msrRead(0x1AD, &low, &high) && (low & 255) > ratio) ratio = low & 255;
            if (ratio && msrWrite(0x199, ratio << 8, 0)) g_control = "highest (Intel SpeedStep)";
        }
    } else if (vendor.b == 0x68747541 && has(0x80000008)) {     // AMD
        uint32_t top;
        if (cpuid(0x80000008).b & 1u << 27 && msrWrite(0xC00102B1, 1, 0) && msrRead(0xC00102B0, &low, &high)) {
            top = low >> 24;
            if (top && msrWrite(0xC00102B3, top | (low & 255) << 8, 0)) g_control = "highest (AMD CPPC)";
        } else if (cpuid(0x80000007).d & 1u << 7 && msrWrite(0xC0010062, 0, 0)) g_control = "highest (AMD P-state 0)";
    }
    Serial::writeString("[cpu] speed: ");
    Serial::writeString(g_control);
    Serial::writeString("\n");
}

uint32_t cpuSpeedMhz() {
    static uint32_t lastA = 0, lastM = 0, shown = 0;
    uint32_t base = taskCyclesPerMs() / 1000, a, m, high;       // the time stamp counter runs at the nominal speed
    // Two counters that only run while it works: at the real and at the nominal speed.
    if (!has(6) || !(cpuid(6).c & 1) || !msrRead(0xE8, &a, &high) || !msrRead(0xE7, &m, &high)) return base;
    uint32_t da = a - lastA, dm = m - lastM;
    if (dm < 100000) return shown ? shown : base;
    lastA = a; lastM = m;
    while (da > 0xFFFFF || dm > 0xFFFFF) { da >>= 1; dm >>= 1; }
    shown = dm ? base * (da >> 8) / ((dm >> 8) + !(dm >> 8)) : base;
    return shown;
}
