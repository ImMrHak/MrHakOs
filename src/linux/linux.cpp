#include "linux_mem.hpp"
#include <cores.hpp>
#include <fence.hpp>
#include <cage.hpp>
#include <clock.hpp>
#include <stick.hpp>
#include <console.hpp>
#include <crypto.hpp>
#include <dns.hpp>
#include <interrupts.hpp>
#include <kernel.hpp>
#include <nettools.hpp>
#include <network.hpp>
#include <serial.hpp>
#include <shell.hpp>
#include <string.hpp>
#include <text.hpp>
#include <tormode.hpp>
#include <web.hpp>

#if defined(__x86_64__)
// The system calls of Linux for x86-64: processes, threads, signals, files, pipes and
// the terminal. A thread of a program is a task of the kernel (task.hpp) that spends
// its time in the unprivileged mode; the timer takes the processor away from it.
// References: the Linux man-pages (section 2), the System V ABI for AMD64 (start of a
// program, signal frames), Intel SDM volume 3 (syscall, iretq).

enum { EPERM = 1, ENOENT, ESRCH, EINTR, EIO, ENXIO, E2BIG, ENOEXEC, EBADF, ECHILD, EAGAIN, ENOMEM, EACCES, EFAULT, EBUSY = 16, EEXIST, EXDEV, ENOTDIR = 20, EISDIR, EINVAL, ENFILE, EMFILE, ENOTTY,
    EFBIG = 27, ENOSPC, ESPIPE, EROFS, EMLINK, EPIPE, ERANGE = 34, ENAMETOOLONG = 36, ENOSYS = 38, ENOTEMPTY, ELOOP, ENOTSOCK = 88, EAFNOSUPPORT = 97, ENETUNREACH = 101, ETIMEDOUT = 110, RESTART = 512 };
enum { SIGHUP = 1, SIGINT, SIGQUIT, SIGILL, SIGTRAP, SIGABRT, SIGBUS, SIGFPE, SIGKILL, SIGUSR1, SIGSEGV, SIGUSR2, SIGPIPE, SIGALRM, SIGTERM, SIGCHLD = 17, SIGCONT, SIGSTOP, SIGTSTP, SIGTTIN, SIGTTOU, SIGURG, SIGWINCH = 28 };

// ---------------------------------------------------------------------------
// What a program has
// ---------------------------------------------------------------------------
enum Kind : uint8_t { K_NODE, K_DIR, K_TTY, K_NULL, K_ZERO, K_FULL, K_RANDOM, K_PIPE_R, K_PIPE_W, K_PAIR, K_OUT, K_IN, K_SNAP, K_EVENT, K_EPOLL, K_SOCK };
struct Pipe { uint32_t id, head, len; int readers, writers; char data[65536]; };
struct Answer { Buffer b; Answer* next; };
struct Sock { bool stream, v6, on; TcpConn* tcp; TorStream* tor; IpAddr peer; uint16_t port; Answer* answers; uint8_t asked[4][24]; int asks; TcpListener* listens; uint16_t bound; };
struct Watch { int fd; uint32_t events; uint64_t data; struct File* file; Watch* next; };
struct File {
    int refs;
    Kind kind;
    int flags;                  // as given to open
    uint64_t pos;
    Node* node;
    Pipe *pipe, *back;          // back: what a pair writes to
    Buffer snap;                // of a generated file or a folder
    Stream to;                  // K_OUT: where the shell sent the output
    const Buffer* from;         // K_IN
    uint64_t count;             // K_EVENT
    Watch* watches;             // K_EPOLL
    Sock* sock;                 // K_SOCK
};
static const int FDS = 1024;
struct Files { int refs; File* at[FDS]; bool close[FDS]; };
struct Act { uint64_t handler, flags, restorer, mask; };
struct Thread;
struct Proc {
    int id, group, session;
    Proc *parent, *next;
    Thread* threads;
    Space* space;
    Files* files;
    Node* cwd;
    int umask;
    Act act[65];
    uint64_t pending;           // signals for whichever thread takes them
    Fence* fence;               // what it may reach; its children share it
    Cage* cage;                 // the browser: calls of its own instead of those of Linux (cage.cpp)
    bool exiting, zombie, stopped, told, waitsVfork, held; // told: the parent knows that it stopped
    int status;                 // as wait() gives it
    int stopSignal;
    char name[32], path[1024];  // of the program
    char* args; uint32_t argsLen;
    uint32_t alarmAt, alarmEvery; // timerMillis; 0: none
    struct { bool used; uint32_t at, every; int signal, thread; } timers[8];
    uint32_t usedMs, childMs;
    uint32_t startMs;
};
struct Thread {
    uint8_t fp[512] __attribute__((aligned(16))); // floating point registers while in the kernel
    Regs start;                 // the first registers
    int id;
    Proc* proc;
    Task* task;
    Thread* next;               // of the same program
    uint64_t fs, gs;
    uint64_t mask, pending, oldMask;
    bool hasOldMask;
    uint64_t altAt, altSize; int altFlags;
    uint64_t clearAt;           // written and woken at the end
};
static Proc* g_procs = nullptr;
#define LOW __attribute__((section(".bss.low"))) // there while a program runs, unlike the rest
extern "C" { LOW uint64_t linuxStack; LOW uint64_t linuxUserSp; }
uint16_t linuxKernelCode = 0;

static Thread* me() { return static_cast<Thread*>(taskCurrent()->linux); }
static void wrmsr(uint32_t n, uint64_t v) { asm volatile("wrmsr" : : "c"(n), "a"(static_cast<uint32_t>(v)), "d"(static_cast<uint32_t>(v >> 32))); }

extern "C" void linuxEntry();
extern "C" void linuxReturn(Regs* r) __attribute__((noreturn));
extern "C" void linuxSyscall(Regs* r);
// While a program runs, only the first 4 MB of the kernel (code, constants and .bss.low) are there, and nothing of its
// other memory. Both ways therefore lead over linuxDoor, a small stack in that part.
asm(".text\n.globl linuxEntry\nlinuxEntry:\n"
    "mov %rsp, linuxUserSp(%rip)\nmov %rax, linuxKeep(%rip)\nmov linuxKernelCr3(%rip), %rax\nmov %rax, %cr3\nmov linuxKeep(%rip), %rax\nmov linuxStack(%rip), %rsp\n"
    "pushq linuxUserSs(%rip)\npushq linuxUserSp(%rip)\npush %r11\npushq linuxUserCs(%rip)\npush %rcx\npush %rax\npushq $128\n"
    "push %rax\npush %rbx\npush %rcx\npush %rdx\npush %rsi\npush %rdi\npush %rbp\npush %r8\npush %r9\npush %r10\npush %r11\npush %r12\npush %r13\npush %r14\npush %r15\n"
    "sti\ncld\nmov %rsp, %rdi\ncall linuxSyscall\nmov %rsp, %rdi\n"
    ".globl linuxReturn\nlinuxReturn:\ncli\ncld\nmov %rdi, %rsi\nlea linuxDoor(%rip), %rdi\nmov %rdi, %rsp\nmov $22, %ecx\nrep movsq\n"
    "pop %r15\npop %r14\npop %r13\npop %r12\npop %r11\npop %r10\npop %r9\npop %r8\npop %rbp\npop %rdi\npop %rsi\npop %rdx\npop %rcx\npop %rbx\n"
    "mov linuxUserCr3(%rip), %rax\nmov %rax, %cr3\npop %rax\nadd $16, %rsp\niretq\n");
extern "C" { LOW uint64_t linuxUserSs, linuxUserCs, linuxKernelCr3, linuxUserCr3, linuxKeep; LOW uint64_t linuxDoor[64] __attribute__((aligned(16))); }

static void setup() { // once
    if (linuxUserCs) return;
    asm volatile("mov %%cr3, %0" : "=r"(linuxKernelCr3));
    faultStackFor(reinterpret_cast<uint64_t>(linuxDoor + 64));
    linuxUserSs = linuxKernelCode + 16u + 3;
    linuxUserCs = linuxKernelCode + 24u + 3;
    uint32_t a, d;
    asm volatile("rdmsr" : "=a"(a), "=d"(d) : "c"(0xC0000080));
    wrmsr(0xC0000080, static_cast<uint64_t>(d) << 32 | a | 1);          // EFER.SCE
    wrmsr(0xC0000081, static_cast<uint64_t>(linuxKernelCode) << 32);    // STAR; the way back is iretq
    wrmsr(0xC0000082, reinterpret_cast<uint64_t>(linuxEntry));
    wrmsr(0xC0000084, 0x47700);                                         // cleared on entry: IF, DF, TF, NT, AC
}
void linuxPrepare() { setup(); }
void linuxSwitched(Task* t) {
    Thread* th = static_cast<Thread*>(t->linux);
    if (!th) return;
    linuxUserCr3 = th->proc->space ? reinterpret_cast<uint64_t>(th->proc->space->pml4) : 0;
    linuxStack = (reinterpret_cast<uint64_t>(t->stack) + t->stackSize) & ~15ull;
    wrmsr(0xC0000100, th->fs);
    wrmsr(0xC0000101, th->gs);
}
// The memory of the running thread changed.
static void useSpace(Thread* t, Space* s) { t->proc->space = s; if (t == me()) linuxSwitched(t->task); }

static void kick() { for (Task* t = taskFirst(); t; t = t->next) if (t->linux) t->idle = false; } // something they may wait for has happened

// ---------------------------------------------------------------------------
// Signals
// ---------------------------------------------------------------------------
static uint64_t bit(int s) { return 1ull << (s - 1); }
static const uint64_t NEVER = 1ull << (SIGKILL - 1) | 1ull << (SIGSTOP - 1);
static bool ignoredByDefault(int s) { return s == SIGCHLD || s == SIGCONT || s == SIGURG || s == SIGWINCH; }
static bool stops(int s) { return s >= SIGSTOP && s <= SIGTTOU; }
static void parentLooks(Proc* p);
static void sendTo(Proc* p, Thread* t, int s) {
    if (!s || p->zombie) return;
    if (s == SIGCONT || s == SIGKILL) { if (p->stopped) { p->stopped = false; p->told = false; } p->pending &= ~(bit(SIGSTOP) | bit(SIGTSTP) | bit(SIGTTIN) | bit(SIGTTOU)); }
    if (s < 65 && (p->act[s].handler == 1 || (!p->act[s].handler && ignoredByDefault(s))) && !(NEVER & bit(s))) return;
    (t ? t->pending : p->pending) |= bit(s);
    kick();
}
static uint64_t due(Thread* t) { return (t->pending | t->proc->pending) & (~t->mask | NEVER); }
static void endAll(Proc* p, int status) { if (!p->exiting) { p->exiting = true; p->status = status; } kick(); }
static void alarms() { // of all programs
    uint32_t now = timerMillis();
    static uint32_t last = 0;
    if (now == last) return;
    last = now;
    for (Proc* p = g_procs; p; p = p->next) {
        if (p->alarmAt && static_cast<int32_t>(now - p->alarmAt) >= 0) { p->alarmAt = p->alarmEvery ? (now + p->alarmEvery) | 1 : 0; sendTo(p, nullptr, SIGALRM); }
        for (auto& m : p->timers) if (m.used && m.at && static_cast<int32_t>(now - m.at) >= 0) {
            m.at = m.every ? (now + m.every) | 1 : 0;
            Thread* t = nullptr;
            if (m.thread) for (Thread* k = p->threads; k; k = k->next) if (k->id == m.thread) t = k;
            if (m.signal && (t || !m.thread)) sendTo(p, t, m.signal);
        }
    }
}
// Wait a little. True: give up what the system call was doing.
static bool relax() {
    Thread* t = me();
    if (t->proc->exiting || taskCurrent()->killed || due(t)) return true;
    cpuRelax();
    alarms();
    return t->proc->exiting || taskCurrent()->killed || due(t);
}
// Programs reach those that came from the same start, not all others of the user.
static bool reaches(const Proc* from, const Proc* to) { return !from || from->fence == to->fence || from->fence->all; }
static int sendGroup(int group, int s, const Proc* from = nullptr) { int n = 0; for (Proc* p = g_procs; p; p = p->next) if (p->group == group && !p->zombie && reaches(from, p)) { sendTo(p, nullptr, s); n++; } return n; }

static void fpFresh(Thread* t) { memset(t->fp, 0, 512); t->fp[0] = 0x7F; t->fp[1] = 3; uint32_t m = 0x1F80; memcpy(t->fp + 24, &m, 4); }

struct SigFrame { // as Linux lays it out
    uint64_t back, flags, link, altAt; uint32_t altFlags, pad; uint64_t altSize;
    uint64_t r8, r9, r10, r11, r12, r13, r14, r15, di, si, bp, bx, dx, ax, cx, sp, ip, eflags; uint16_t cs, gs, fs, ss; uint64_t error, trap, oldMask, cr2, fpAt, rest[8];
    uint64_t mask;
    int32_t signo, err, code, pad2; int32_t pid, uid; uint64_t extra[13];
};
static uint64_t g_faultAt;
// Before going back to the program. orig: the number of the system call, or -1.
static void handleSignals(Thread* t, Regs* r, int64_t orig) {
    Proc* p = t->proc;
    if (taskCurrent()->killed) endAll(p, SIGTERM);
    for (;;) {
        if (p->exiting) return;
        while (p->stopped && !p->exiting) { if (taskCurrent()->killed) endAll(p, SIGTERM); if ((p->pending | t->pending) & bit(SIGKILL)) p->stopped = false; else cpuRelax(); }
        uint64_t s = due(t);
        int64_t back = static_cast<int64_t>(r->ax);
        if (!s) {
            if (orig >= 0 && back == -RESTART) { r->ax = static_cast<uint64_t>(orig); r->ip -= 2; }
            if (t->hasOldMask) { t->mask = t->oldMask; t->hasOldMask = false; }
            return;
        }
        int n = __builtin_ctzll(s) + 1;
        t->pending &= ~bit(n); p->pending &= ~bit(n);
        Act a = p->act[n];
        if (NEVER & bit(n)) a.handler = 0;
        if (a.handler == 1 || (!a.handler && ignoredByDefault(n))) continue;
        if (!a.handler) {
            if (stops(n)) { p->stopped = true; p->told = false; p->stopSignal = n; parentLooks(p); continue; }
            endAll(p, n);
            return;
        }
        if (orig >= 0 && back == -RESTART) {
            if (a.flags & 0x10000000) { r->ax = static_cast<uint64_t>(orig); r->ip -= 2; } else r->ax = static_cast<uint64_t>(-EINTR);
            orig = -1;
        }
        uint64_t sp = r->sp - 128;
        if (a.flags & 0x08000000 && t->altSize && !(sp >= t->altAt && sp < t->altAt + t->altSize)) sp = t->altAt + t->altSize;
        sp = (sp - 512) & ~15ull;
        uint64_t fpAt = sp;
        sp = ((sp - sizeof(SigFrame)) & ~15ull) - 8;
        SigFrame f = {};
        f.back = a.restorer;
        f.altAt = t->altAt; f.altSize = t->altSize; f.altFlags = static_cast<uint32_t>(t->altFlags);
        f.r8 = r->r8; f.r9 = r->r9; f.r10 = r->r10; f.r11 = r->r11; f.r12 = r->r12; f.r13 = r->r13; f.r14 = r->r14; f.r15 = r->r15; f.di = r->di; f.si = r->si; f.bp = r->bp; f.bx = r->bx; f.dx = r->dx; f.ax = r->ax; f.cx = r->cx;
        f.sp = r->sp; f.ip = r->ip; f.eflags = r->flags; f.cs = static_cast<uint16_t>(r->cs); f.ss = static_cast<uint16_t>(r->ss);
        f.cr2 = g_faultAt; f.fpAt = fpAt;
        f.mask = t->hasOldMask ? t->oldMask : t->mask;
        f.signo = n; f.code = n == SIGSEGV ? 1 : 0;
        if (n == SIGSEGV || n == SIGBUS || n == SIGFPE || n == SIGILL) memcpy(&f.pid, &g_faultAt, 8);
        t->hasOldMask = false;
        if (!copyOut(p->space, fpAt, t->fp, 512) || !copyOut(p->space, sp, &f, sizeof(f))) { endAll(p, SIGSEGV); return; }
        t->mask |= a.mask;
        if (!(a.flags & 0x40000000)) t->mask |= bit(n);
        if (a.flags & 0x80000000) p->act[n].handler = 0;
        r->di = static_cast<uint64_t>(n);
        r->si = sp + __builtin_offsetof(SigFrame, signo);
        r->dx = sp + 8;
        r->ax = 0;
        r->sp = sp;
        r->ip = a.handler;
        r->flags &= ~0x400ull;
        fpFresh(t);
        return;
    }
}
static void sigreturn(Thread* t, Regs* r) {
    SigFrame f;
    if (!copyIn(t->proc->space, &f, r->sp - 8, sizeof(f)) || !copyIn(t->proc->space, t->fp, f.fpAt, 512)) { endAll(t->proc, SIGSEGV); return; }
    t->fp[26] = t->fp[27] = 0; // reserved bits would be a fault of the kernel
    r->r8 = f.r8; r->r9 = f.r9; r->r10 = f.r10; r->r11 = f.r11; r->r12 = f.r12; r->r13 = f.r13; r->r14 = f.r14; r->r15 = f.r15; r->di = f.di; r->si = f.si; r->bp = f.bp; r->bx = f.bx; r->dx = f.dx; r->ax = f.ax; r->cx = f.cx;
    r->sp = f.sp; r->ip = f.ip;
    r->flags = (f.eflags & 0xCD5) | 0x202;
    t->mask = f.mask & ~NEVER;
}

// ---------------------------------------------------------------------------
// The terminal
// ---------------------------------------------------------------------------
enum { ICRNL = 0400, ISIG = 1, ICANON = 2, ECHO = 010, OPOST = 1, ONLCR = 4, NOFLSH = 0200 };
struct Tty { uint32_t in, out, control, local; uint8_t line, cc[19]; int group, session; char text[4096]; uint32_t len, at; bool ended; char keys[16]; uint8_t keyAt, keyLen; bool ready; };
static Tty* g_ttys; // one for each console; made by linuxRun()
static const uint8_t CC[19] = {3, 28, 127, 21, 4, 0, 1, 0, 17, 19, 26, 0, 18, 15, 23, 22, 0, 0, 0};
static Tty* tty() {
    long i = console() - g_consoles;
    return &g_ttys[i >= 0 && i < CONSOLES ? i : 0];
}
static void ttyFresh(Tty* t) { *t = Tty(); t->in = 0x500; t->out = OPOST | ONLCR; t->control = 0xBF; t->local = 0x8A3B; memcpy(t->cc, CC, 19); }
static bool pasting() { Console* c = console(); return c->paste && c->paste[c->pasteAt]; }
static void ttyWrite(const char* d, size_t n) {
    Tty* t = tty();
    if (t->out & OPOST || !n) { termWrite(d, n); return; }
    Console* c = console();
    size_t from = 0; // a line feed alone goes down and stays in its column
    for (size_t i = 0; i <= n; i++) if (i == n || d[i] == '\n') {
        if (i > from) termWrite(d + from, i - from);
        if (i < n) { int x = c->grid.x; termWrite("\n", 1); char go[16]; if (x > 0) { formatText(go, sizeof(go), "\033[%dC", x); termWrite(go, strlen(go)); } }
        from = i + 1;
    }
}
// Keys to the bytes that Linux programs expect from TERM=linux.
static void ttyKeys(Tty* t) {
    while (t->keyAt == t->keyLen && (keyWaiting() || pasting())) {
        t->keyAt = t->keyLen = 0;
        uint8_t k = static_cast<uint8_t>(getLastKey());
        const char* s = nullptr;
        switch (k) {
            case KEY_UP: s = "\033[A"; break;
            case KEY_DOWN: s = "\033[B"; break;
            case KEY_RIGHT: s = "\033[C"; break;
            case KEY_LEFT: s = "\033[D"; break;
            case KEY_HOME: s = "\033[1~"; break;
            case KEY_END: s = "\033[4~"; break;
            case KEY_PGUP: s = "\033[5~"; break;
            case KEY_PGDN: s = "\033[6~"; break;
            case KEY_DEL: s = "\033[3~"; break;
            case KEY_WORD_LEFT: s = "\033b"; break;
            case KEY_WORD_RIGHT: s = "\033f"; break;
            case KEY_RESIZED: sendGroup(t->group, SIGWINCH); continue;
            default: break;
        }
        if (s) { t->keyLen = static_cast<uint8_t>(strlen(s)); memcpy(t->keys, s, t->keyLen); continue; }
        char c = k == '\b' ? 127 : k == '\n' ? '\r' : k > KEY_CTRL && k <= KEY_CTRL + 26 ? static_cast<char>(k - KEY_CTRL) : static_cast<char>(k);
        if (k > KEY_CTRL + 26) continue;
        if (t->local & ISIG && (c == t->cc[0] || c == t->cc[1] || c == t->cc[10])) { // Ctrl+C, Ctrl+\, Ctrl+Z
            console()->interrupted = false;
            if (t->local & ECHO) ttyWrite(c == t->cc[0] ? "^C" : c == t->cc[10] ? "^Z" : "^\\", 2);
            if (!(t->local & NOFLSH)) t->len = t->at = 0;
            sendGroup(t->group, c == t->cc[0] ? SIGINT : c == t->cc[1] ? SIGQUIT : SIGTSTP);
            continue;
        }
        if (c == '\r' && t->in & ICRNL) c = '\n';
        t->keys[0] = c; t->keyLen = 1;
    }
}
// Collects a line while the program wants whole lines. True: something can be read.
static bool ttyReady(Tty* t) {
    pollKeyboard();
    Serial::pollConsole();
    if (!(t->local & ICANON)) { ttyKeys(t); return t->keyAt < t->keyLen || t->at < t->len; }
    while (!t->ready) {
        ttyKeys(t);
        if (t->keyAt == t->keyLen) return false;
        char c = t->keys[t->keyAt++];
        bool echo = t->local & ECHO;
        if (c == 127) { if (t->len) { while (t->len > 1 && (t->text[t->len - 1] & 0xC0) == 0x80) t->len--; t->len--; if (echo) ttyWrite("\b \b", 3); } continue; }
        if (c == 21) { while (t->len) { t->len--; if (echo) ttyWrite("\b \b", 3); } continue; }
        if (c == 4) { t->ready = true; t->ended = !t->len; break; }
        if (c == 27) { t->keyAt = t->keyLen; continue; }
        if (t->len + 1 < sizeof(t->text)) t->text[t->len++] = c;
        if (echo || c == '\n') ttyWrite(&c, 1);
        if (c == '\n') t->ready = true;
    }
    return true;
}
// Only what runs in front gets the keys. Others wait until they are fetched to the front, or they
// would hear the passwords that are typed for the shell.
static bool ttyMine() { const Task* front = me()->proc->fence->runner; return front && console()->foreground == front; }
static int64_t ttyRead(char* to, size_t n, bool wait) {
    Tty* t = tty();
    while (!ttyMine()) { if (!wait) return -EAGAIN; if (relax()) return -RESTART; }
    uint32_t from = timerMillis();
    while (!ttyMine() || !ttyReady(t)) {
        if (!wait) return -EAGAIN;
        if (!(t->local & ICANON) && !t->cc[6] && timerMillis() - from >= t->cc[5] * 100u) return 0;
        if (relax()) return -RESTART;
    }
    size_t k = 0;
    if (t->local & ICANON || t->at < t->len) {
        while (k < n && t->at < t->len) to[k++] = t->text[t->at++];
        if (t->at == t->len) { t->at = t->len = 0; t->ready = t->ended = false; }
        return static_cast<int64_t>(k);
    }
    while (k < n) { ttyKeys(t); if (t->keyAt == t->keyLen) break; to[k++] = t->keys[t->keyAt++]; }
    return static_cast<int64_t>(k);
}

// ---------------------------------------------------------------------------
// Files
// ---------------------------------------------------------------------------
static int errnoOf(const char* e) {
    static const struct { const char* text; int n; } ALL[] = {{"No such file or directory", ENOENT}, {"Not a directory", ENOTDIR}, {"Is a directory", EISDIR}, {"File exists", EEXIST}, {"Cannot allocate memory", ENOMEM}, {"File name too long", ENAMETOOLONG},
        {"Device or resource busy", EBUSY}, {"Operation not permitted", EPERM}, {"Permission denied", EACCES}, {"No space left on device", ENOSPC}, {"Directory not empty", ENOTEMPTY}};
    for (auto& a : ALL) if (!strcmp(a.text, e)) return a.n;
    return EINVAL;
}
static int64_t done(const char* e) { return e ? -errnoOf(e) : 0; }
static File* newFile(Kind kind, int flags) {
    File* f = static_cast<File*>(kmalloc(sizeof(File)));
    if (!f) return nullptr;
    memset(static_cast<void*>(f), 0, sizeof(File));
    f->refs = 1; f->kind = kind; f->flags = flags;
    f->snap.limit = 64u << 20;
    return f;
}
static void dropPipe(Pipe* p, bool reader) { if (reader) p->readers--; else p->writers--; if (!p->readers && !p->writers) kfree(p); kick(); }
// ---- The network ----
// Connections go over Tor while it is on; there is no other way out then. Programs
// ask for names with DNS packets of their own: these are not sent, the system's
// resolver answers them, encrypted or over Tor like all others.
static bool sockHas(const Sock* s) {
    if (s->listens) return s->listens->count > 0;
    if (s->tcp) return s->tcp->rxLen > s->tcp->rxUsed || !s->tcp->alive();
    if (s->tor) return s->tor->rx.len > s->tor->used || s->tor->state == TorStream::ENDED || !s->tor->circuit->alive();
    return s->answers != nullptr;
}
static void sockFree(Sock* s) {
    if (s->listens) s->listens->close();
    if (s->tcp) s->tcp->close();
    if (s->tor) torModeClose(s->tor);
    while (Answer* a = s->answers) { s->answers = a->next; a->b.release(); kfree(a); }
    kfree(s);
}
static bool sockLeaks(const Sock* s) { return s->tcp && torModeActive() && !ipIsLocal(s->peer); } // it was opened before Tor was switched on
static int64_t sockConnect(Sock* s, const IpAddr& to, uint16_t port) {
    if (s->tcp || s->tor) return -106;
    if (s->listens) return -EINVAL;
    if (s->stream && ipIsLocal(to)) { // a program on this computer. Those without network reach only their own
        const TcpListener* l = TcpListener::at(port);
        if (!l || (g_fence && g_fence->offline && l->owner != g_fence)) return -111;
        s->peer = to; s->port = port;
        s->tcp = TcpConn::open(to, port);
        s->on = s->tcp != nullptr;
        return s->on ? 0 : -111;
    }
    if (g_fence && g_fence->offline) { g_fence->wanted = true; return -ENETUNREACH; }
    s->peer = to; s->port = port;
    IpAddr from;
    if (!s->stream) { s->on = true; return torModeActive() || g_net->sourceFor(to, &from) ? 0 : -ENETUNREACH; }
    if (torModeActive()) {
        char why[128];
        g_torQuiet = true;
        s->tor = torModeConnect(ipText(to), port, false, true, why, sizeof(why));
        s->on = s->tor != nullptr;
        return s->on ? 0 : -111;
    }
    if (!g_net->sourceFor(to, &from)) return -ENETUNREACH;
    bool refused = false;
    s->tcp = TcpConn::open(to, port, &refused, 15000);
    s->on = s->tcp != nullptr;
    return s->on ? 0 : refused ? -111 : -ETIMEDOUT;
}
static int64_t sockAsk(Sock* s, const uint8_t* d, size_t n) { // one DNS question
    if (n < 17 || n > 512) return -EINVAL;
    if (g_fence && g_fence->offline) { g_fence->wanted = true; return -ENETUNREACH; }
    uint8_t h[32];
    sha256(d, static_cast<uint32_t>(n), h);
    for (auto& k : s->asked) if (!memcmp(k, h, 24)) return static_cast<int64_t>(n); // the same one, to another server
    memcpy(s->asked[s->asks++ & 3], h, 24);
    char name[256];
    size_t at = 12, k = 0;
    while (at < n && d[at]) {
        size_t m = d[at++];
        if (m > 63 || at + m >= n || k + m + 2 > sizeof(name)) return -EINVAL;
        if (k) name[k++] = '.';
        memcpy(name + k, d + at, m);
        k += m; at += m;
    }
    name[k] = '\0';
    if (at + 5 > n) return -EINVAL;
    at += 5;
    Answer* a = static_cast<Answer*>(kmalloc(sizeof(Answer)));
    if (!a) return -ENOMEM;
    a->b = Buffer();
    a->next = nullptr;
    DnsReply r = {};
    g_torQuiet = true;
    if (k && dnsQuery(name, static_cast<uint16_t>(d[at - 4] << 8 | d[at - 3]), nullptr, &r) && r.raw.len >= 12) { a->b = r.raw; r.raw = Buffer(); a->b.data[2] = static_cast<char>(a->b.data[2] & ~2); }
    else { r.raw.release(); a->b.append(d, at); a->b.data[2] = static_cast<char>(0x81); a->b.data[3] = static_cast<char>(0x82); memset(a->b.data + 6, 0, 6); } // the server failed
    memcpy(a->b.data, d, 2);
    Answer** end = &s->answers;
    while (*end) end = &(*end)->next;
    *end = a;
    return static_cast<int64_t>(n);
}
static int64_t sockWrite(Sock* s, const char* d, size_t n, bool wait) {
    const uint8_t* b = reinterpret_cast<const uint8_t*>(d);
    if (!s->stream) return s->port == 53 ? sockAsk(s, b, n) : -ENETUNREACH;
    if (!s->on) return -107;
    if (sockLeaks(s)) return -104;
    if (s->tcp && s->tcp->inside) { // both ends may be the same program
        while (n && !s->tcp->room()) { if (!wait) return -EAGAIN; if (relax()) return -RESTART; }
        if (n > s->tcp->room()) n = s->tcp->room();
    }
    if (s->tcp ? s->tcp->send(b, static_cast<uint32_t>(n)) : s->tor && s->tor->send(b, static_cast<uint32_t>(n))) return static_cast<int64_t>(n);
    if (!due(me())) sendTo(me()->proc, nullptr, SIGPIPE);
    return -EPIPE;
}
static int64_t sockRead(Sock* s, char* to, size_t n, bool wait) {
    if (s->stream && !s->on) return -107;
    while (!sockHas(s)) { if (!wait) return -EAGAIN; netTick(); if (relax()) return -RESTART; }
    if (sockLeaks(s)) return -104;
    if (s->tcp) { uint32_t k = s->tcp->readSome(reinterpret_cast<uint8_t*>(to), static_cast<uint32_t>(n), 1); return !k && s->tcp->reset ? -104 : k; }
    if (s->tor) return torModeReadSome(s->tor, reinterpret_cast<uint8_t*>(to), static_cast<uint32_t>(n), 1);
    Answer* a = s->answers;
    if (n > a->b.len) n = a->b.len;
    memcpy(to, a->b.data, n);
    s->answers = a->next;
    a->b.release(); kfree(a);
    return static_cast<int64_t>(n);
}
static void closeFile(File* f) {
    if (--f->refs) return;
    if (f->kind == K_SOCK) sockFree(f->sock);
    if (f->kind == K_PIPE_R) dropPipe(f->pipe, true);
    if (f->kind == K_PIPE_W) dropPipe(f->pipe, false);
    if (f->kind == K_PAIR) { dropPipe(f->pipe, true); dropPipe(f->back, false); }
    while (Watch* w = f->watches) { f->watches = w->next; kfree(w); }
    if (f->node) g_fs.drop(f->node);
    f->snap.release();
    kfree(f);
}
static int putFile(Files* t, File* f, bool close, int from = 0) {
    for (int i = from; i < FDS; i++) if (!t->at[i]) { t->at[i] = f; t->close[i] = close; return i; }
    closeFile(f);
    return -EMFILE;
}
static int closeFd(Files* t, int fd) {
    if (fd < 0 || fd >= FDS || !t->at[fd]) return -EBADF;
    File* f = t->at[fd];
    t->at[fd] = nullptr;
    for (File* e : t->at) if (e && e->kind == K_EPOLL) for (Watch** w = &e->watches; *w;) { if ((*w)->fd == fd && f->refs == 1) { Watch* x = *w; *w = x->next; kfree(x); } else w = &(*w)->next; }
    closeFile(f);
    return 0;
}
static File* fileAt(Thread* t, uint64_t fd) { return fd < static_cast<uint64_t>(FDS) ? t->proc->files->at[fd] : nullptr; }
static void dropFiles(Files* t) { if (--t->refs) return; for (int i = 0; i < FDS; i++) if (t->at[i]) closeFile(t->at[i]); kfree(t); }

static Proc* procOf(int id) { for (Proc* p = g_procs; p; p = p->next) if (p->id == id) return p; return nullptr; }
// The part of /proc that belongs to programs. 0: something else. 1: *out is a text; 2: *out is where a link points.
static int procFile(Thread* t, const char* path, Buffer* out) {
    if (!startsWith(path, "/proc/")) return 0;
    const char* s = path + 6;
    Proc* p = nullptr;
    if (startsWith(s, "self/")) { p = t->proc; s += 5; }
    else if (startsWith(s, "thread-self/")) { p = t->proc; s += 12; }
    else { int n = 0; const char* q = s; while (*q >= '0' && *q <= '9' && n < 100000000) n = n * 10 + *q++ - '0'; if (q != s && *q == '/') { p = procOf(n); s = q + 1; if (p && !reaches(t->proc, p)) p = nullptr; } }
    if (!p) return 0;
    char line[1200];
    if (!strcmp(s, "exe")) { out->append(p->path); return 2; }
    if (!strcmp(s, "cwd")) { g_fs.pathOf(p->cwd, line); out->append(line); return 2; }
    if (!strcmp(s, "root")) { out->append("/"); return 2; }
    if (startsWith(s, "fd/")) {
        uint32_t n = 0;
        File* f = parseNumber(s + 3, &n) && p->files && n < static_cast<uint32_t>(FDS) ? p->files->at[n] : nullptr;
        if (!f) return 0;
        if (f->node) { g_fs.pathOf(f->node, line); out->append(line); } else out->append(f->kind == K_TTY ? "/dev/tty" : f->kind == K_NULL ? "/dev/null" : "pipe:[1]");
        return 2;
    }
    if (!strcmp(s, "comm")) { out->append(p->name); out->append("\n"); return 1; }
    if (!strcmp(s, "cmdline")) { out->append(p->args, p->argsLen); return 1; }
    if (!strcmp(s, "mountinfo") || !strcmp(s, "mounts")) { out->append(s[5] == 's' ? "ram / tmpfs rw 0 0\n" : "1 0 0:1 / / rw - tmpfs ram rw\n"); return 1; }
    if (!strcmp(s, "maps")) {
        for (Vma* v = p->space ? p->space->vmas : nullptr; v; v = v->next) {
            formatText(line, sizeof(line), "%llx-%llx %s%s%s%s %llx 00:01 %u ", static_cast<unsigned long long>(v->from), static_cast<unsigned long long>(v->to), v->prot & 1 ? "r" : "-", v->prot & 2 ? "w" : "-", v->prot & 4 ? "x" : "-", v->shared ? "s" : "p", static_cast<unsigned long long>(v->off), v->file ? v->file->ino : 0);
            out->append(line);
            if (v->file) { g_fs.pathOf(v->file, line); out->append(line); }
            out->append("\n");
        }
        return 1;
    }
    if (!strcmp(s, "stat")) { formatText(line, sizeof(line), "%d (%s) %s %d %d %d 0 -1 0 0 0 0 0 %u 0 0 0 20 0 1 0 0 0 %u\n", p->id, p->name, p->zombie ? "Z" : p->stopped ? "T" : "R", p->parent ? p->parent->id : 1, p->group, p->session, p->usedMs / 10, p->space ? static_cast<uint32_t>(p->space->pages) : 0); out->append(line); return 1; }
    if (!strcmp(s, "statm")) { uint32_t n = p->space ? static_cast<uint32_t>(p->space->pages) : 0; formatText(line, sizeof(line), "%u %u 0 0 0 0 0\n", n, n); out->append(line); return 1; }
    if (!strcmp(s, "status")) { formatText(line, sizeof(line), "Name:\t%s\nPid:\t%d\nPPid:\t%d\nUid:\t%d\t%d\t%d\t%d\nVmRSS:\t%u kB\nThreads:\t1\n", p->name, p->id, p->parent ? p->parent->id : 1, g_cred.uid, g_cred.uid, g_cred.uid, g_cred.uid, p->space ? static_cast<uint32_t>(p->space->pages * 4) : 0); out->append(line); return 1; }
    return 0;
}
static void fullPath(const char* path, char* out, uint32_t cap) { // without . .. and links; only to recognise names
    if (path[0] == '/') { copyText(out, cap, path); return; }
    char dir[FileSystem::PATH_MAX_LEN];
    g_fs.pathOf(g_fs.cwd(), dir);
    formatText(out, cap, "%s%s%s", dir, dir[1] ? "/" : "", path);
}
static int64_t openPath(Thread* t, const char* path, int flags, int mode, int depth = 0) {
    char full[2048];
    fullPath(path, full, sizeof(full));
    static const struct { const char* name; Kind kind; } DEVICES[] = {{"/dev/null", K_NULL}, {"/dev/zero", K_ZERO}, {"/dev/full", K_FULL}, {"/dev/random", K_RANDOM}, {"/dev/urandom", K_RANDOM}, {"/dev/tty", K_TTY}, {"/dev/console", K_TTY}};
    const char* fd = startsWith(full, "/dev/fd/") ? full + 8 : startsWith(full, "/proc/self/fd/") ? full + 14 : !strcmp(full, "/dev/stdin") ? "0" : !strcmp(full, "/dev/stdout") ? "1" : !strcmp(full, "/dev/stderr") ? "2" : nullptr;
    Files* files = t->proc->files;
    bool close = flags & 0x80000;
    uint32_t n;
    if (fd && parseNumber(fd, &n)) { File* f = fileAt(t, n); if (!f) return -ENOENT; f->refs++; return putFile(files, f, close); }
    for (auto& d : DEVICES) if (!strcmp(d.name, full)) { File* f = newFile(d.kind, flags); return f ? putFile(files, f, close) : -ENOMEM; }
    Buffer text;
    if (int what = procFile(t, full, &text)) {
        if (what == 2) { int64_t r = depth < 5 ? openPath(t, text.text(), flags, mode, depth + 1) : -ELOOP; text.release(); return r; }
        File* f = newFile(K_SNAP, flags);
        if (!f) { text.release(); return -ENOMEM; }
        f->snap = text;
        return putFile(files, f, close);
    }
    Node* at = g_fs.find(path, !(flags & 0x20000));
    int want = (flags & 3) == 0 ? FileSystem::R : (flags & 3) == 1 ? FileSystem::W : FileSystem::R | FileSystem::W;
    if (flags & 0x400000 && at && at->dir) { // O_TMPFILE: a file without a name
        char name[64];
        static uint32_t count = 0;
        formatText(name, sizeof(name), "%s/.tmp-%u", path, ++count);
        int64_t r = openPath(t, name, (flags & ~0x410000) | 0100, mode, depth + 1);
        g_fs.remove(name, false);
        return r;
    }
    if (!at) {
        if (strcmp(g_fs.missing(), "No such file or directory") || !(flags & 0100)) return done(g_fs.missing());
        if (const char* e = g_fs.write(path, "", 0)) return done(e);
        at = g_fs.find(path);
        if (!at) return -ENOENT;
        at->mode = static_cast<uint16_t>(mode & ~t->proc->umask & 07777);
    } else {
        if ((flags & 0300) == 0300) return -EEXIST;
        if (at->link) return -ELOOP;
        if (at->dir && (want & FileSystem::W || flags & 0100)) return -EISDIR;
        if (!at->dir && flags & 0x10000) return -ENOTDIR;
        if (!(flags & 0x200000) && !FileSystem::may(at, want)) return -EACCES;
        if (stickOnly(at)) {            // it stays in memory while it is open
            if (flags & 01000 && want & FileSystem::W) stickFresh(at);
            else { FileSystem::hold(at); const char* e = stickLoad(at); const bool gone = at->gone; g_fs.drop(at); if (e || gone) return gone ? -ENOENT : -EIO; }
        }
        if (flags & 01000 && !at->dir && !at->special && want & FileSystem::W) { FileSystem::changed(at); at->data.clear(); at->mtime = clockUnixTime(); }
    }
    File* f = newFile(at->dir ? K_DIR : at->special ? K_SNAP : K_NODE, flags);
    if (!f) return -ENOMEM;
    f->node = at;
    FileSystem::hold(at);
    if (at->special && !at->dir && at->read && want & FileSystem::R) at->read(f->snap);
    return putFile(files, f, close);
}

// Was it opened for this? The rights were checked then, for just that. O_PATH opens for neither.
static bool canRead(const File* f) { return !(f->flags & 0x200000) && (f->flags & 3) != 1; }
static bool canWrite(const File* f) { return !(f->flags & 0x200000) && (f->flags & 3) != 0; }
static int64_t readFile(File* f, char* to, size_t n, int64_t at) { // at: -1 = where it stands
    if ((f->kind == K_NODE || f->kind == K_SNAP) && !canRead(f)) return -EBADF;
    bool wait = !(f->flags & 04000);
    uint64_t pos = at < 0 ? f->pos : static_cast<uint64_t>(at);
    const Buffer* b = nullptr;
    switch (f->kind) {
        case K_NODE: b = &f->node->data; break;
        case K_SNAP: b = &f->snap; break;
        case K_IN: b = f->from; break;
        case K_DIR: return -EISDIR;
        case K_TTY: return ttyRead(to, n, wait);
        case K_NULL: return 0;
        case K_ZERO: case K_FULL: memset(to, 0, n); return static_cast<int64_t>(n);
        case K_RANDOM: rng_bytes(reinterpret_cast<uint8_t*>(to), static_cast<uint32_t>(n)); return static_cast<int64_t>(n);
        case K_PIPE_R: case K_PAIR: {
            Pipe* p = f->pipe;
            while (!p->len) { if (!p->writers) return 0; if (!wait) return -EAGAIN; if (relax()) return -RESTART; }
            size_t k = 0;
            while (k < n && p->len) {
                size_t m = sizeof(p->data) - p->head;
                if (m > p->len) m = p->len;
                if (m > n - k) m = n - k;
                memcpy(to + k, p->data + p->head, m);
                p->head = static_cast<uint32_t>((p->head + m) % sizeof(p->data)); p->len -= static_cast<uint32_t>(m); k += m;
            }
            kick();
            return static_cast<int64_t>(k);
        }
        case K_SOCK: return sockRead(f->sock, to, n, wait);
        case K_EVENT: {
            if (n < 8) return -EINVAL;
            while (!f->count) { if (!wait) return -EAGAIN; if (relax()) return -RESTART; }
            memcpy(to, &f->count, 8); f->count = 0; kick();
            return 8;
        }
        default: return -EINVAL;
    }
    if (!b || pos >= b->len) return 0;
    if (n > b->len - pos) n = b->len - pos;
    memcpy(to, b->data + pos, n);
    if (at < 0) f->pos = pos + n;
    return static_cast<int64_t>(n);
}
static bool setSize(Node* n, uint64_t size) {
    FileSystem::changed(n);
    if (size <= n->data.len) { n->data.len = size; if (n->data.data) n->data.data[size] = '\0'; return true; }
    static const char ZEROS[4096] = {};
    while (n->data.len < size) { uint64_t k = size - n->data.len; if (!n->data.append(ZEROS, k < sizeof(ZEROS) ? k : sizeof(ZEROS))) return false; }
    return true;
}
static int64_t writeFile(File* f, const char* d, size_t n, int64_t at) {
    bool wait = !(f->flags & 04000);
    switch (f->kind) {
        case K_NODE: {
            if (!canWrite(f)) return -EBADF;
            Buffer& b = f->node->data;
            uint64_t pos = at >= 0 ? static_cast<uint64_t>(at) : f->flags & 02000 ? b.len : f->pos;
            FileSystem::changed(f->node);
            if (pos > b.len && !setSize(f->node, pos)) return -ENOSPC;
            size_t over = pos + n > b.len ? b.len - pos : n;
            if (over) memcpy(b.data + pos, d, over);
            if (n > over && !b.append(d + over, n - over)) return -ENOSPC;
            f->node->mtime = clockUnixTime();
            if (at < 0) f->pos = pos + n;
            return static_cast<int64_t>(n);
        }
        case K_SNAP: if (!canWrite(f)) return -EBADF; if (f->node && f->node->sink) f->node->sink(d, n); return static_cast<int64_t>(n);
        case K_TTY: ttyWrite(d, n); return static_cast<int64_t>(n);
        case K_OUT: streamWrite(f->to, d, n); return static_cast<int64_t>(n);
        case K_NULL: case K_ZERO: case K_RANDOM: return static_cast<int64_t>(n);
        case K_FULL: return -ENOSPC;
        case K_PIPE_W: case K_PAIR: {
            Pipe* p = f->kind == K_PAIR ? f->back : f->pipe;
            size_t k = 0;
            while (k < n) {
                if (!p->readers) { sendTo(me()->proc, nullptr, SIGPIPE); return k ? static_cast<int64_t>(k) : -EPIPE; }
                uint32_t room = static_cast<uint32_t>(sizeof(p->data)) - p->len;
                if (!room || (n <= 4096 && room < n)) { if (!wait) return k ? static_cast<int64_t>(k) : -EAGAIN; if (relax()) return k ? static_cast<int64_t>(k) : -RESTART; continue; }
                uint32_t tail = (p->head + p->len) % sizeof(p->data);
                size_t m = sizeof(p->data) - tail;
                if (m > room) m = room;
                if (m > n - k) m = n - k;
                memcpy(p->data + tail, d + k, m);
                p->len += static_cast<uint32_t>(m); k += m;
                kick();
            }
            return static_cast<int64_t>(k);
        }
        case K_SOCK: return sockWrite(f->sock, d, n, !(f->flags & 04000));
        case K_EVENT: { uint64_t v; if (n < 8) return -EINVAL; memcpy(&v, d, 8); f->count += v; kick(); return 8; }
        default: return -EBADF;
    }
}
// Between the memory of the program and a file, piece by piece.
static int64_t transfer(Thread* t, File* f, uint64_t at, uint64_t n, int64_t pos, bool write) {
    if (!f) return -EBADF;
    int64_t total = 0;
    if (n > 1u << 30) n = 1u << 30;
    if (!n) return f->kind == K_DIR ? -EISDIR : 0;
    while (n) {
        uint64_t k = PAGE - (at & (PAGE - 1));
        if (k > n) k = n;
        uint8_t* p = userByte(t->proc->space, at, !write);
        if (!p) return total ? total : -EFAULT;
        char own[PAGE]; // while it waits, another thread may give the page away
        if (write) memcpy(own, p, k);
        int64_t r = write ? writeFile(f, own, k, pos) : readFile(f, own, k, pos);
        if (r > 0 && !write && !copyOut(t->proc->space, at, own, static_cast<size_t>(r))) return -EFAULT;
        if (r < 0) return total && r != -EPIPE ? total : r;
        total += r;
        at += static_cast<uint64_t>(r); n -= static_cast<uint64_t>(r);
        if (pos >= 0) pos += r;
        if (static_cast<uint64_t>(r) < k) break;
        if (!write && (f->kind == K_TTY || ((f->kind == K_PIPE_R || f->kind == K_PAIR) && !f->pipe->len) || (f->kind == K_SOCK && !sockHas(f->sock)) || f->kind == K_EVENT)) break; // do not wait for more
    }
    return total;
}
static uint32_t readyFor(File* f, uint32_t want) { // POLLIN 1, POLLOUT 4, POLLERR 8, POLLHUP 16
    uint32_t r = 0;
    switch (f->kind) {
        case K_TTY: if (want & 1 && ttyMine() && ttyReady(tty())) r |= 1; r |= 4; break;
        case K_PIPE_R: if (f->pipe->len) r |= 1; if (!f->pipe->writers) r |= 16; break;
        case K_PIPE_W: if (sizeof(f->pipe->data) - f->pipe->len >= 4096) r |= 4; if (!f->pipe->readers) r |= 8; break;
        case K_PAIR: if (f->pipe->len || !f->pipe->writers) r |= 1; if (!f->pipe->writers) r |= 16; if (sizeof(f->back->data) - f->back->len >= 4096) r |= 4; break;
        case K_EVENT: if (f->count) r |= 1; r |= 4; break;
        case K_SOCK: netTick(); if (f->sock->listens) { if (sockHas(f->sock)) r |= 1; break; } if (f->sock->stream && !f->sock->on) { r |= 16; break; } if (sockHas(f->sock)) r |= 1; if (!f->sock->tcp || !f->sock->tcp->inside || f->sock->tcp->room()) r |= 4; break;
        case K_EPOLL: for (Watch* w = f->watches; w; w = w->next) if (readyFor(w->file, w->events)) r |= 1; break;
        default: r = 5;
    }
    return r & (want | 24);
}

// ---- What is known about a file ----
struct Info { uint64_t ino, size; uint32_t mode, uid, gid, links; int64_t mtime; uint64_t rdev; };
static uint32_t typeOf(const Node* n) { return n->dir ? 0040000 : n->link ? 0120000 : 0100000; }
static Info infoOf(const Node* n) { return {n->ino, fileSize(n), typeOf(n) | n->mode, n->uid, n->gid, n->gone ? 0u : n->dir ? 2u : 1u, n->mtime, 0}; }
static Info infoOf(const File* f) {
    if (f->node) return infoOf(f->node);
    uint32_t type = f->kind == K_TTY || (f->kind >= K_NULL && f->kind <= K_RANDOM) ? 0020666 : f->kind == K_SNAP || f->kind == K_IN ? 0100444 : f->kind == K_PAIR || f->kind == K_SOCK ? 0140777 : 0010600;
    uint64_t number = f->pipe ? 1000u + f->pipe->id : 10u + f->kind; // two pipes are not the same file
    return {number, f->kind == K_IN && f->from ? f->from->len : f->snap.len, type, g_cred.uid, g_cred.gid, 1, clockUnixTime(), f->kind == K_TTY ? 0x500u : f->kind == K_NULL ? 0x103u : 0};
}
static int64_t putStat(Thread* t, uint64_t at, const Info& i) {
    struct { uint64_t dev, ino, links; uint32_t mode, uid, gid, pad; uint64_t rdev; int64_t size, block, blocks; int64_t time[6]; int64_t rest[3]; } s = {1, i.ino, i.links, i.mode, i.uid, i.gid, 0, i.rdev, static_cast<int64_t>(i.size), 4096, static_cast<int64_t>((i.size + 511) / 512), {i.mtime, 0, i.mtime, 0, i.mtime, 0}, {}};
    return copyOut(t->proc->space, at, &s, sizeof(s)) ? 0 : -EFAULT;
}
static int64_t putStatx(Thread* t, uint64_t at, const Info& i) {
    struct Time { int64_t s; uint32_t ns, pad; };
    struct { uint32_t mask, block; uint64_t attr; uint32_t links, uid, gid; uint16_t mode, pad; uint64_t ino, size, blocks, attrMask; Time a, b, c, m; uint32_t rmajor, rminor, major, minor; uint64_t rest[14]; } s = {};
    static_assert(sizeof(s) == 256, "as Linux has it");
    s.mask = 0x7FF; s.block = 4096; s.links = i.links; s.uid = i.uid; s.gid = i.gid; s.mode = static_cast<uint16_t>(i.mode); s.ino = i.ino; s.size = i.size; s.blocks = (i.size + 511) / 512;
    s.a.s = s.b.s = s.c.s = s.m.s = i.mtime; s.minor = 1; s.rmajor = static_cast<uint32_t>(i.rdev >> 8); s.rminor = static_cast<uint32_t>(i.rdev & 255);
    return copyOut(t->proc->space, at, &s, sizeof(s)) ? 0 : -EFAULT;
}
static bool infoAt(Thread* t, const char* path, bool follow, Info* i, int64_t* error) {
    char full[2048];
    fullPath(path, full, sizeof(full));
    static const char* const DEVICES[] = {"/dev/null", "/dev/zero", "/dev/full", "/dev/random", "/dev/urandom", "/dev/tty"};
    for (const char* d : DEVICES) if (!strcmp(d, full)) { File f = {}; f.kind = !strcmp(d, "/dev/tty") ? K_TTY : K_NULL; *i = infoOf(&f); return true; }
    const char* fd = startsWith(full, "/dev/fd/") ? full + 8 : !strcmp(full, "/dev/stdin") ? "0" : !strcmp(full, "/dev/stdout") ? "1" : !strcmp(full, "/dev/stderr") ? "2" : startsWith(full, "/proc/self/fd/") && follow ? full + 14 : nullptr;
    uint32_t number;
    if (fd && parseNumber(fd, &number)) { File* f = fileAt(t, number); if (!f) { *error = -ENOENT; return false; } *i = infoOf(f); return true; }
    if (!strcmp(full, "/dev/fd")) { *i = {4, 0, 0040555, 0, 0, 2, clockUnixTime(), 0}; return true; }
    Buffer text;
    if (int what = procFile(t, full, &text)) {
        bool ok = true;
        if (what == 2 && follow) { Node* n = g_fs.find(text.text()); if (n) *i = infoOf(n); else *i = {5, 0, 0010600, 0, 0, 1, clockUnixTime(), 0}; }
        else *i = {5, 0, what == 2 ? 0120777u : 0100444u, 0, 0, 1, clockUnixTime(), 0};
        text.release();
        return ok;
    }
    if (uint32_t id; startsWith(full, "/proc/") && parseNumber(full + 6, &id)) if (const Proc* o = procOf(static_cast<int>(id)); o && reaches(t->proc, o)) { *i = {4, 0, 0040555, g_cred.uid, g_cred.gid, 2, clockUnixTime(), 0}; return true; }
    if (!strcmp(full, "/proc/self")) { *i = {4, 0, 0040555, 0, 0, 2, clockUnixTime(), 0}; return true; }
    Node* n = g_fs.find(path, follow);
    if (!n) { *error = done(g_fs.missing()); return false; }
    *i = infoOf(n);
    return true;
}

// A path of the program, seen from a folder: while this lives, relative names start there.
struct Path {
    char text[4096];
    int64_t error = 0;
    Node* keep;
    bool swapped = false;
    Path(Thread* t, uint64_t at, int64_t dir = -100) {
        keep = g_fs.cwdNode;
        text[0] = '\0';
        if (!textIn(t->proc->space, text, at, sizeof(text))) { error = userByte(t->proc->space, at, false) ? -ENAMETOOLONG : -EFAULT; return; }
        if (static_cast<int>(dir) != -100 && text[0] != '/') {
            File* f = fileAt(t, static_cast<uint64_t>(static_cast<int>(dir)));
            if (!f) error = -EBADF; else if (!f->node || !f->node->dir) { if (text[0]) error = -ENOTDIR; } else { g_fs.cwdNode = f->node; swapped = true; }
        }
    }
    ~Path() { if (swapped) g_fs.cwdNode = keep; }
};

// ---------------------------------------------------------------------------
// Loading a program
// ---------------------------------------------------------------------------
struct ElfHead { uint8_t id[16]; uint16_t type, machine; uint32_t version; uint64_t entry, segments, sections; uint32_t flags; uint16_t size, segSize, segCount, secSize, secCount, names; };
struct ElfPart { uint32_t type, flags; uint64_t off, at, physical, fileSize, size, align; };
bool linuxProgram(const Node* n) { return n && !n->dir && !n->link && n->data.len > sizeof(ElfHead) && !memcmp(n->data.data, "\177ELF\2\1\1", 7); }

static int loadElf(Space* s, Node* n, uint64_t base, uint64_t* entry, uint64_t* heads, uint16_t* count, uint64_t* end, char* interpreter) {
    ElfHead h;
    if (!linuxProgram(n)) return -ENOEXEC;
    memcpy(&h, n->data.data, sizeof(h));
    if (h.machine != 62 || (h.type != 2 && h.type != 3) || h.segSize != sizeof(ElfPart) || h.segments + h.segCount * sizeof(ElfPart) > n->data.len) return -ENOEXEC;
    if (h.type == 2) base = 0;
    *entry = base + h.entry;
    *count = h.segCount;
    for (int i = 0; i < h.segCount; i++) {
        ElfPart p;
        memcpy(&p, n->data.data + h.segments + static_cast<size_t>(i) * sizeof(p), sizeof(p));
        if (p.type == 3 && interpreter && p.fileSize < 256 && p.off + p.fileSize <= n->data.len) { memcpy(interpreter, n->data.data + p.off, p.fileSize); interpreter[p.fileSize] = '\0'; }
        if (p.type != 1 || !p.size) continue;
        if (p.fileSize > p.size || p.off + p.fileSize > n->data.len || (p.off ^ p.at) & (PAGE - 1)) return -ENOEXEC;
        int prot = (p.flags & 4 ? PROT_READ : 0) | (p.flags & 2 ? PROT_WRITE : 0) | (p.flags & 1 ? PROT_EXEC : 0);
        uint64_t at = base + p.at, from = at & ~(PAGE - 1), fileEnd = at + p.fileSize, filePages = (fileEnd + PAGE - 1) & ~(PAGE - 1), last = (at + p.size + PAGE - 1) & ~(PAGE - 1);
        if (at < USER_LOW) return -ENOEXEC; // made for a fixed place where our kernel lies
        if (p.fileSize && spaceMap(s, from, filePages - from, prot, true, false, n, p.off & ~(PAGE - 1)) < 0) return -ENOMEM;
        if (!p.fileSize) filePages = from;
        if (last > filePages && spaceMap(s, filePages, last - filePages, prot, true, false, nullptr, 0) < 0) return -ENOMEM;
        if (p.size > p.fileSize && fileEnd & (PAGE - 1) && p.fileSize) { uint8_t* z = userByte(s, fileEnd, true); if (!z) return -ENOEXEC; memset(z, 0, filePages - fileEnd); }
        if (h.segments >= p.off && h.segments < p.off + p.fileSize) *heads = at + (h.segments - p.off);
        if (at + p.size > *end) *end = at + p.size;
    }
    return 0;
}
struct Words { // arguments and environment, one after the other with zeros between
    Buffer text;
    int args = 0, env = 0;
    Words() { text.limit = 8u << 20; }
    ~Words() { text.release(); }
};
// Fills a new space with the program and gives the first registers.
static int prepare(const char* path, Words& w, Space** out, Regs* r, char* name, char* real, int depth = 0) {
    Node* n = g_fs.find(path);
    if (!n) return static_cast<int>(done(g_fs.missing()));
    if (n->dir || !FileSystem::may(n, FileSystem::X)) return -EACCES;
    if (n->data.len > 2 && n->data.data[0] == '#' && n->data.data[1] == '!') { // a script: its first line names the program for it
        if (depth > 4) return -ELOOP;
        char line[256];
        size_t k = 0;
        while (k + 1 < sizeof(line) && k + 2 < n->data.len && n->data.data[k + 2] != '\n') { line[k] = n->data.data[k + 2]; k++; }
        while (k && (line[k - 1] == ' ' || line[k - 1] == '\r')) k--;
        line[k] = '\0';
        char* s = line;
        while (*s == ' ') s++;
        char* a = s;
        while (*a && *a != ' ') a++;
        if (*a) { *a++ = '\0'; while (*a == ' ') a++; }
        Words more;
        more.args = 2 + (*a ? 1 : 0) + (w.args ? w.args - 1 : 0);
        more.env = w.env;
        more.text.append(s, strlen(s) + 1);
        if (*a) more.text.append(a, strlen(a) + 1);
        more.text.append(path, strlen(path) + 1);
        size_t skip = w.args ? strlen(w.text.text()) + 1 : 0;
        if (!more.text.append(w.text.text() + skip, w.text.len - skip)) return -E2BIG;
        char inner[256];
        copyText(inner, sizeof(inner), s);
        return prepare(inner, more, out, r, name, real, depth + 1);
    }
    if (!linuxProgram(n)) return -ENOEXEC;
    Space* s = spaceNew();
    if (!s) return -ENOMEM;
    char interpreter[256] = "";
    uint8_t random[24];
    rng_bytes(random, sizeof(random));
    uint64_t slide;
    memcpy(&slide, random + 16, 8);
    uint64_t base = 0x555555554000ull + ((slide & 0xFFFFFFF) << 12), entry = 0, heads = 0, end = 0, start, unused = 0, other = 0;
    uint16_t count = 0, count2 = 0;
    int e = loadElf(s, n, base, &entry, &heads, &count, &end, interpreter);
    start = entry;
    uint64_t loader = 0;
    if (!e && interpreter[0]) {
        Node* l = g_fs.find(interpreter);
        loader = 0x7FFF80000000ull;
        e = l ? loadElf(s, l, loader, &start, &unused, &count2, &other, nullptr) : -ENOENT;
    }
    const uint64_t top = USER_TOP - ((slide >> 32 & 0xFFFF) << 12), room = 64u << 20;
    if (!e && spaceMap(s, top - room, room, PROT_READ | PROT_WRITE, true, false, nullptr, 0) < 0) e = -ENOMEM;
    if (e) { spaceDrop(s); return e; }
    s->brk0 = s->brk = (end + PAGE - 1) & ~(PAGE - 1);
    // Strings at the top of the stack, then the table of values, the pointers and the count.
    uint64_t sp = top - 16;
    auto put = [&](const void* d, size_t k) { sp -= k; if (!copyOut(s, sp, d, k)) e = -ENOMEM; return sp; };
    uint64_t nameAt = put(path, strlen(path) + 1), platform = put("x86_64", 7), textAt = put(w.text.text(), w.text.len);
    sp &= ~15ull;
    uint64_t randomAt = put(random, 16);
    uint64_t aux[][2] = {{3, heads}, {4, sizeof(ElfPart)}, {5, count}, {6, PAGE}, {7, loader}, {8, 0}, {9, entry}, {11, g_cred.uid}, {12, g_cred.uid}, {13, g_cred.gid}, {14, g_cred.gid}, {15, platform}, {16, 0x178BFBFF}, {17, 100}, {23, 0}, {25, randomAt}, {31, nameAt}, {0, 0}};
    size_t cells = 1 + static_cast<size_t>(w.args) + 1 + static_cast<size_t>(w.env) + 1;
    if ((cells * 8 + sizeof(aux)) & 15) sp -= 8;
    put(aux, sizeof(aux));
    sp -= cells * 8;
    uint64_t at = sp, v = static_cast<uint64_t>(w.args), text = textAt;
    copyOut(s, at, &v, 8); at += 8;
    const char* k = w.text.text();
    for (int i = 0; i < w.args + w.env; i++) {
        if (i == w.args) { v = 0; copyOut(s, at, &v, 8); at += 8; }
        copyOut(s, at, &text, 8); at += 8;
        size_t len = strlen(k) + 1;
        k += len; text += len;
    }
    if (!w.env) { v = 0; copyOut(s, at, &v, 8); at += 8; }
    v = 0;
    if (!copyOut(s, at, &v, 8)) e = -ENOMEM;
    if (e) { spaceDrop(s); return e; }
    memset(r, 0, sizeof(Regs));
    r->ip = start; r->sp = sp; r->cs = linuxUserCs; r->ss = linuxUserSs; r->flags = 0x202;
    copyText(name, 32, FileSystem::baseName(path));
    g_fs.pathOf(n, real);
    *out = s;
    return 0;
}
static bool listIn(Thread* t, uint64_t at, Words& w, int* count) {
    for (; at; at += 8) {
        uint64_t s;
        if (!copyIn(t->proc->space, &s, at, 8)) return false;
        if (!s) break;
        for (;;) { // up to the zero, page by page
            const uint8_t* p = userByte(t->proc->space, s, false);
            if (!p) return false;
            size_t room = PAGE - (s & (PAGE - 1)), k = 0;
            while (k < room && p[k]) k++;
            if (!w.text.append(p, k < room ? k + 1 : k)) return false;
            s += k;
            if (k < room) break;
        }
        ++*count;
    }
    return true;
}
static void keepArgs(Proc* p, const Words& w) {
    size_t n = 0;
    for (int i = 0; i < w.args; i++) n += strlen(w.text.text() + n) + 1;
    kfree(p->args);
    p->args = static_cast<char*>(kmalloc(n + 1));
    p->argsLen = p->args ? static_cast<uint32_t>(n) : 0;
    if (p->args) memcpy(p->args, w.text.text(), n);
}

// ---------------------------------------------------------------------------
// Beginning and end
// ---------------------------------------------------------------------------
// Known by the address in its program and by the memory behind it: processes can share
// that at other addresses, and after a fork the first write moves a page elsewhere.
struct Waiter { Waiter* next; const uint8_t* key; Space* space; uint64_t at; uint32_t bits; bool woken; };
static Waiter* g_waiters = nullptr;
static bool waitsAt(const Waiter* w, const uint8_t* key, Space* s, uint64_t at) { return !w->woken && (w->key == key || (w->space == s && w->at == at)); }
static int wake(const uint8_t* key, Space* s, uint64_t at, int n, uint32_t bits = 0xFFFFFFFF) {
    int k = 0;
    for (Waiter* w = g_waiters; w && k < n; w = w->next) if (waitsAt(w, key, s, at) && w->bits & bits) { w->woken = true; k++; }
    if (k) kick();
    return k;
}
static void parentLooks(Proc* p) { if (p->parent) sendTo(p->parent, nullptr, SIGCHLD); kick(); }

static void threadEnd() __attribute__((noreturn));
static void threadEnd() {
    Task* task = taskCurrent();
    Thread* t = me();
    Proc* p = t->proc;
    if (t->clearAt && p->space && p->space->refs == 1) {
        uint32_t zero = 0;
        if (copyOut(p->space, t->clearAt, &zero, 4)) wake(userByte(p->space, t->clearAt, true), p->space, t->clearAt, 1);
    }
    for (Thread** at = &p->threads; *at; at = &(*at)->next) if (*at == t) { *at = t->next; break; }
    p->usedMs += taskMillis(task);
    if (p->cage && p->space) cageThreadGone(p->cage, p->space);
    if (!p->threads) {
        if (p->cage) cageGone(p->cage);
        Space* s = p->space;
        Files* f = p->files;
        useSpace(t, nullptr);
        p->files = nullptr;
        spaceDrop(s);
        if (f) dropFiles(f);
        p->cwd->users--;
        for (Proc* c = g_procs; c; c = c->next) if (c->parent == p) c->parent = nullptr;
        p->zombie = true;
        p->waitsVfork = false;
        kfree(p->args);
        p->args = nullptr; p->argsLen = 0;
        parentLooks(p);
    }
    task->linux = nullptr;
    linuxSwitched(task);
    kfree(t);
    kick();
    task->state = TASK_DONE;
    for (;;) taskYield();
}
static void forget(Proc* p) { for (Proc** at = &g_procs; *at; at = &(*at)->next) if (*at == p) { *at = p->next; break; } fenceDrop(p->fence); kfree(p); }
static void sweepProcs() { for (Proc* p = g_procs; p;) { Proc* n = p->next; if (p->zombie && !p->parent && !p->held) forget(p); p = n; } }

static void threadBegin(void* arg) {
    Thread* t = static_cast<Thread*>(arg);
    if (t->proc->cage) { cageTake(t->proc->cage); if (t->proc->exiting) threadEnd(); }
    asm volatile("cli");
    asm volatile("fxrstor (%0)" : : "r"(t->fp));
    linuxReturn(&t->start);
}
static Thread* newThread(Proc* p, const Regs& r, const Thread* like) {
    Thread* t = static_cast<Thread*>(kmalloc(sizeof(Thread)));
    if (!t) return nullptr;
    memset(static_cast<void*>(t), 0, sizeof(Thread));
    t->proc = p;
    t->start = r;
    if (like) { memcpy(t->fp, like->fp, 512); t->fs = like->fs; t->gs = like->gs; t->mask = like->mask; } else fpFresh(t);
    t->task = taskStart(threadBegin, t, p->name, 384u << 10);
    if (!t->task) { kfree(t); return nullptr; }
    t->task->linux = t;
    t->task->user = true;
    t->id = t->task->id;
    t->next = p->threads;
    p->threads = t;
    return t;
}
static Proc* newProc() {
    sweepProcs();
    Proc* p = static_cast<Proc*>(kmalloc(sizeof(Proc)));
    if (!p) return nullptr;
    memset(static_cast<void*>(p), 0, sizeof(Proc));
    p->startMs = timerMillis();
    return p;
}

static int64_t clone(Thread* t, Regs* r, uint64_t flags, uint64_t stack, uint64_t parentAt, uint64_t childAt, uint64_t tls) {
    Proc* p = t->proc;
    Regs n = *r;
    n.ax = 0;
    if (stack) n.sp = stack;
    if (flags & 0x10000) { // a thread
        Thread* c = newThread(p, n, t);
        if (!c) return -EAGAIN;
        if (flags & 0x80000) c->fs = tls;
        if (flags & 0x200000) c->clearAt = childAt;
        if (flags & 0x100000) copyOut(p->space, parentAt, &c->id, 4);
        if (flags & 0x1000000) copyOut(p->space, childAt, &c->id, 4);
        return c->id;
    }
    Proc* c = newProc();
    if (!c) return -ENOMEM;
    if (flags & 0x100) { c->space = p->space; p->space->refs++; } else c->space = spaceFork(p->space);
    c->files = static_cast<Files*>(kmalloc(sizeof(Files)));
    if (!c->space || !c->files) { if (c->space) spaceDrop(c->space); kfree(c->files); kfree(c); return -ENOMEM; }
    memcpy(static_cast<void*>(c->files), p->files, sizeof(Files));
    c->files->refs = 1;
    for (File* f : c->files->at) if (f) f->refs++;
    c->fence = p->fence; c->fence->refs++;
    c->parent = p; c->group = p->group; c->session = p->session; c->umask = p->umask;
    c->cwd = p->cwd; c->cwd->users++;
    memcpy(c->act, p->act, sizeof(c->act));
    copyText(c->name, sizeof(c->name), p->name);
    copyText(c->path, sizeof(c->path), p->path);
    if (p->args && (c->args = static_cast<char*>(kmalloc(p->argsLen + 1)))) { memcpy(c->args, p->args, p->argsLen); c->argsLen = p->argsLen; }
    bool vfork = flags & 0x4000;
    c->waitsVfork = vfork;
    Thread* k = newThread(c, n, t);
    if (!k) { spaceDrop(c->space); dropFiles(c->files); c->cwd->users--; kfree(c->args); fenceDrop(c->fence); kfree(c); return -EAGAIN; }
    k->altAt = t->altAt; k->altSize = t->altSize;
    if (flags & 0x80000) k->fs = tls;
    c->id = k->id;
    c->next = g_procs; g_procs = c;
    if (flags & 0x200000) k->clearAt = childAt;
    if (flags & 0x1000000) copyOut(c->space, childAt, &k->id, 4);
    if (flags & 0x100000) copyOut(p->space, parentAt, &k->id, 4);
    int id = c->id;
    if (vfork) while (c->waitsVfork && !p->exiting) cpuRelax(); // it uses our memory until it starts a program; a zombie stays until we ask for it
    return id;
}
static int64_t execute(Thread* t, Regs* r, const char* path, uint64_t argv, uint64_t envp) {
    Proc* p = t->proc;
    Words w;
    if (!listIn(t, argv, w, &w.args) || !listIn(t, envp, w, &w.env)) return -EFAULT;
    Space* s = nullptr;
    Regs n;
    char name[32], real[1024];
    int e = prepare(path, w, &s, &n, name, real);
    if (e) return e;
    if (p->threads != t || t->next) { // the other threads end
        while (p->threads != t || t->next) {
            for (Thread* o = p->threads; o; o = o->next) if (o != t) o->task->killed = true;
            kick();
            cpuRelax();
        }
        p->exiting = false;
    }
    Space* old = p->space;
    useSpace(t, s);
    spaceDrop(old);
    p->waitsVfork = false;
    for (int i = 0; i < FDS; i++) if (p->files->at[i] && p->files->close[i]) closeFd(p->files, i);
    for (Act& a : p->act) if (a.handler != 1) a = Act();
    copyText(p->name, sizeof(p->name), name);
    copyText(p->path, sizeof(p->path), real);
    keepArgs(p, w);
    t->fs = t->gs = 0; t->clearAt = 0; t->altSize = 0;
    t->task->name = p->name;
    fpFresh(t);
    linuxSwitched(t->task);
    *r = n;
    kick();
    return 0;
}

// ---------------------------------------------------------------------------
// System calls
// ---------------------------------------------------------------------------
struct TimeSpec { int64_t s, ns; };
static uint64_t cyclesNow() { uint32_t a, d; asm volatile("rdtsc" : "=a"(a), "=d"(d)); return static_cast<uint64_t>(d) << 32 | a; }
static TimeSpec clockAt(uint64_t which) {
    if (which == 2 || which == 3) { Thread* t = me(); uint64_t ms = taskMillis(t->task) + (which == 2 ? t->proc->usedMs : 0); return {static_cast<int64_t>(ms / 1000), static_cast<int64_t>(ms % 1000 * 1000000)}; }
    // Milliseconds from the timer, and what the processor counted since then.
    static uint64_t base = 0; static uint32_t baseMs = 0, last = 0; static uint64_t high = 0;
    uint32_t ms = timerMillis();
    if (ms != baseMs) { baseMs = ms; base = cyclesNow(); }
    uint64_t part = (cyclesNow() - base) * 1000000 / taskCyclesPerMs();
    if (part > 999999) part = 999999;
    if (ms < last) high += 1ull << 32;
    last = ms;
    if (which == 0 || which == 5) { int64_t u = clockUnixMillis(); return {u / 1000, u % 1000 * 1000000 + static_cast<int64_t>(part)}; }
    uint64_t all = high + ms;
    return {static_cast<int64_t>(all / 1000), static_cast<int64_t>(all % 1000 * 1000000 + part)};
}
static bool timeIn(Thread* t, uint64_t at, uint32_t* ms) { TimeSpec s; if (!copyIn(t->proc->space, &s, at, sizeof(s))) return false; uint64_t v = s.s < 0 ? 0 : static_cast<uint64_t>(s.s) * 1000 + static_cast<uint64_t>(s.ns + 999999) / 1000000; *ms = v > 0x7FFFFFFF ? 0x7FFFFFFF : static_cast<uint32_t>(v); return true; }

static int64_t futex(Thread* t, uint64_t at, int op, uint32_t val, uint64_t time, uint64_t at2, uint32_t val3) {
    Space* s = t->proc->space;
    uint8_t* key = userByte(s, at, true);
    if (!key || at & 3) return -EFAULT;
    int what = op & 127;
    switch (what) {
        case 0: case 9: {
            if (*reinterpret_cast<uint32_t*>(key) != val) return -EAGAIN;
            uint32_t limit = 0;
            bool timed = time != 0;
            if (timed && what == 0 && !timeIn(t, time, &limit)) return -EFAULT;
            if (timed && what == 9) { TimeSpec u; if (!copyIn(s, &u, time, sizeof(u))) return -EFAULT; TimeSpec n = clockAt(op & 256 ? 0 : 1); int64_t ms = (u.s - n.s) * 1000 + (u.ns - n.ns + 999999) / 1000000; limit = ms < 0 ? 0 : ms > 0x7FFFFFFF ? 0x7FFFFFFF : static_cast<uint32_t>(ms); }
            Waiter w = {g_waiters, key, s, at, what == 9 ? val3 : 0xFFFFFFFF, false};
            g_waiters = &w;
            uint32_t from = timerMillis();
            int64_t r = 0;
            while (!w.woken) { if (timed && timerMillis() - from >= limit) { r = -ETIMEDOUT; break; } if (relax()) { if (!w.woken) r = timed ? -EINTR : -RESTART; break; } }
            for (Waiter** a = &g_waiters; *a; a = &(*a)->next) if (*a == &w) { *a = w.next; break; }
            return r;
        }
        case 1: return wake(key, s, at, static_cast<int>(val));
        case 10: return wake(key, s, at, static_cast<int>(val), val3);
        case 3: case 4: {
            if (what == 4 && *reinterpret_cast<uint32_t*>(key) != val3) return -EAGAIN;
            int n = wake(key, s, at, static_cast<int>(val));
            uint8_t* to = userByte(s, at2, true);
            if (!to) return -EFAULT;
            int most = static_cast<int>(time);
            for (Waiter* w = g_waiters; w && most > 0; w = w->next) if (waitsAt(w, key, s, at)) { w->key = to; w->space = s; w->at = at2; most--; n++; }
            return n;
        }
        default: return -ENOSYS;
    }
}
static int64_t waitFor(Thread* t, int which, uint64_t statusAt, int options, uint64_t usageAt) {
    Proc* p = t->proc;
    for (;;) {
        bool any = false;
        for (Proc* c = g_procs; c; c = c->next) {
            if (c->parent != p || !(which == -1 || c->id == which || (which == 0 && c->group == p->group) || (which < -1 && c->group == -which))) continue;
            any = true;
            bool stop = c->stopped && !c->told && options & 2 && !c->zombie;
            if (!c->zombie && !stop) continue;
            int32_t status = stop ? c->stopSignal << 8 | 0x7F : c->status, id = c->id;
            uint32_t used = c->usedMs + c->childMs;
            if (statusAt && !copyOut(p->space, statusAt, &status, 4)) return -EFAULT;
            if (usageAt) { int64_t u[18] = {used / 1000, used % 1000 * 1000}; copyOut(p->space, usageAt, u, sizeof(u)); }
            if (stop) c->told = true; else { p->childMs += used; forget(c); }
            return id;
        }
        if (!any) return -ECHILD;
        if (options & 1) return 0;
        if (relax()) return -RESTART;
    }
}
static int64_t readDir(Thread* t, File* f, uint64_t at, uint64_t size) {
    if (!f || f->kind != K_DIR || f->flags & 0x200000) return f && f->kind != K_DIR ? -ENOTDIR : -EBADF;
    if (!f->pos) { // all names at once, so that deleting meanwhile does no harm
        f->snap.clear();
        auto add = [&](const char* name, uint32_t ino, int type) {
            uint8_t e[288] = {};
            uint16_t len = static_cast<uint16_t>((19 + strlen(name) + 1 + 7) & ~7u);
            uint64_t i = ino, off = f->snap.len + len;
            memcpy(e, &i, 8); memcpy(e + 8, &off, 8); memcpy(e + 16, &len, 2); e[18] = static_cast<uint8_t>(type);
            memcpy(e + 19, name, strlen(name));
            f->snap.append(e, len);
        };
        add(".", f->node->ino, 4); add("..", f->node->parent->ino, 4);
        for (Node* n = f->node->child; n; n = n->next) add(n->name, n->ino, n->dir ? 4 : n->link ? 10 : 8);
        if (f->node == g_fs.find("/proc")) for (const Proc* o = g_procs; o; o = o->next) if (reaches(t->proc, o)) { char id[16]; formatText(id, sizeof(id), "%d", o->id); add(id, 100000u + static_cast<uint32_t>(o->id), 4); }
    }
    uint64_t end = f->pos;
    while (end < f->snap.len) { uint16_t len; memcpy(&len, f->snap.data + end + 16, 2); if (end + len - f->pos > size) break; end += len; }
    if (end == f->pos) return f->pos < f->snap.len ? -EINVAL : 0;
    if (!copyOut(t->proc->space, at, f->snap.data + f->pos, end - f->pos)) return -EFAULT;
    int64_t n = static_cast<int64_t>(end - f->pos);
    f->pos = end;
    return n;
}
static int64_t control(Thread* t, File* f, uint64_t what, uint64_t at) { // ioctl
    if (!f) return -EBADF;
    Space* s = t->proc->space;
    if (what == 0x5421) { int32_t on; if (!copyIn(s, &on, at, 4)) return -EFAULT; if (on) f->flags |= 04000; else f->flags &= ~04000; return 0; }
    if (what == 0x541B) { int32_t n = f->kind == K_PIPE_R || f->kind == K_PAIR ? static_cast<int32_t>(f->pipe->len) : f->kind == K_NODE ? static_cast<int32_t>(f->node->data.len - f->pos) : f->kind == K_TTY && ttyMine() && ttyReady(tty()) ? 1 : 0; return copyOut(s, at, &n, 4) ? 0 : -EFAULT; }
    if (f->kind != K_TTY) return -ENOTTY;
    Tty* y = tty();
    switch (what) {
        case 0x5401: return copyOut(s, at, y, 36) ? 0 : -EFAULT;
        case 0x5404: y->keyAt = y->keyLen = 0; [[fallthrough]];
        case 0x5402: case 0x5403: { bool was = y->local & ICANON; if (!copyIn(s, y, at, 36)) return -EFAULT; if (was != !!(y->local & ICANON)) { y->ready = y->at < y->len; } return 0; }
        case 0x5413: { uint16_t w[4] = {static_cast<uint16_t>(g_termRows), static_cast<uint16_t>(g_termCols), 0, 0}; return copyOut(s, at, w, 8) ? 0 : -EFAULT; }
        case 0x540F: return copyOut(s, at, &y->group, 4) ? 0 : -EFAULT;
        case 0x5410: return copyIn(s, &y->group, at, 4) ? 0 : -EFAULT;
        case 0x5429: return copyOut(s, at, &y->session, 4) ? 0 : -EFAULT;
        case 0x540E: case 0x5414: case 0x5409: case 0x540B: case 0x540A: case 0x5422: return 0;
        default: return -EINVAL;
    }
}
static int64_t makePipe(Thread* t, uint64_t at, int flags, bool pair) {
    Pipe* a = static_cast<Pipe*>(kmallocAny(sizeof(Pipe)));
    Pipe* b = pair && a ? static_cast<Pipe*>(kmallocAny(sizeof(Pipe))) : nullptr;
    File* f = newFile(pair ? K_PAIR : K_PIPE_R, flags & 04000);
    File* g = newFile(pair ? K_PAIR : K_PIPE_W, (flags & 04000) | 1);
    if (!a || (pair && !b) || !f || !g) { kfree(a); kfree(b); kfree(f); kfree(g); return -ENOMEM; }
    static uint32_t number = 0;
    a->id = ++number;
    a->head = a->len = 0; a->readers = a->writers = 1;
    if (b) { b->id = ++number; b->head = b->len = 0; b->readers = b->writers = 1; }
    f->pipe = a; g->pipe = pair ? b : a;
    f->back = b; g->back = pair ? a : nullptr;
    int32_t fd[2] = {putFile(t->proc->files, f, flags & 0x80000), 0};
    if (fd[0] < 0) { closeFile(g); return fd[0]; }
    fd[1] = putFile(t->proc->files, g, flags & 0x80000);
    if (fd[1] < 0) { closeFd(t->proc->files, fd[0]); return fd[1]; }
    return copyOut(t->proc->space, at, fd, 8) ? 0 : -EFAULT;
}
static int64_t pollFiles(Thread* t, uint64_t at, uint64_t n, bool timed, uint32_t limit) {
    struct One { int32_t fd; int16_t events, got; };
    if (n > static_cast<uint64_t>(FDS)) return -EINVAL;
    One* l = static_cast<One*>(kmalloc(n * sizeof(One) + 1));
    if (!l) return -ENOMEM;
    int64_t r = copyIn(t->proc->space, l, at, n * sizeof(One)) ? 0 : -EFAULT;
    uint32_t from = timerMillis();
    while (!r) {
        for (uint64_t i = 0; i < n; i++) {
            File* f = l[i].fd < 0 ? nullptr : fileAt(t, static_cast<uint64_t>(l[i].fd));
            l[i].got = l[i].fd < 0 ? 0 : f ? static_cast<int16_t>(readyFor(f, static_cast<uint32_t>(l[i].events) & 5)) : 32;
            if (l[i].got) r++;
        }
        if (r || (timed && timerMillis() - from >= limit)) break;
        if (relax()) r = -EINTR;
    }
    if (r >= 0 && !copyOut(t->proc->space, at, l, n * sizeof(One))) r = -EFAULT;
    kfree(l);
    return r;
}
static int64_t selectFiles(Thread* t, int n, const uint64_t sets[3], bool timed, uint32_t limit) {
    uint64_t in[3][16] = {}, out[3][16];
    if (n < 0 || n > FDS) return -EINVAL;
    size_t bytes = static_cast<size_t>(n + 63) / 64 * 8;
    for (int k = 0; k < 3; k++) if (sets[k] && !copyIn(t->proc->space, in[k], sets[k], bytes)) return -EFAULT;
    uint32_t from = timerMillis();
    int64_t r = 0;
    for (;;) {
        memset(out, 0, sizeof(out));
        for (int fd = 0; fd < n; fd++) for (int k = 0; k < 2; k++) if (in[k][fd / 64] >> (fd % 64) & 1) {
            File* f = fileAt(t, static_cast<uint64_t>(fd));
            if (!f) return -EBADF;
            if (readyFor(f, k ? 4 : 1)) { out[k][fd / 64] |= 1ull << (fd % 64); r++; }
        }
        if (r || (timed && timerMillis() - from >= limit)) break;
        if (relax()) return -EINTR;
    }
    for (int k = 0; k < 3; k++) if (sets[k] && !copyOut(t->proc->space, sets[k], out[k], bytes)) return -EFAULT;
    return r;
}
static int64_t epollWait(Thread* t, File* e, uint64_t at, int most, int64_t limit) {
    if (!e || e->kind != K_EPOLL) return -EBADF;
    uint32_t from = timerMillis();
    for (;;) {
        int n = 0;
        for (Watch* w = e->watches; w && n < most; w = w->next) if (uint32_t got = w->events ? readyFor(w->file, w->events & 5) : 0) {
            struct { uint32_t events; uint64_t data; } __attribute__((packed)) o = {got, w->data};
            if (!copyOut(t->proc->space, at + static_cast<uint64_t>(n) * 12, &o, 12)) return -EFAULT;
            if (w->events & 1u << 30) w->events = 0;
            n++;
        }
        if (n || (limit >= 0 && timerMillis() - from >= static_cast<uint64_t>(limit))) return n;
        if (relax()) return -EINTR;
    }
}
static int64_t uTime(Thread* t, Node* n, uint64_t at) { // utimensat
    TimeSpec s[2] = {};
    if (at && !copyIn(t->proc->space, s, at, sizeof(s))) return -EFAULT;
    if (!n) return done(g_fs.missing());
    if (g_cred.uid && g_cred.uid != n->uid && !FileSystem::may(n, FileSystem::W)) return -EACCES;
    if (!fenceLets(n, FileSystem::W)) return -EACCES;
    if (!at || s[1].ns == 0x3FFFFFFF) n->mtime = clockUnixTime(); else if (s[1].ns != 0x3FFFFFFE) n->mtime = s[1].s;
    return 0;
}
static int64_t changeMode(Node* n, uint64_t mode) { return n ? done(g_fs.chmod(n, static_cast<uint16_t>(mode & 07777))) : done(g_fs.missing()); }
static int64_t changeOwner(Node* n, int uid, int gid) {
    if (!n) return done(g_fs.missing());
    if (g_cred.uid && ((uid >= 0 && uid != n->uid) || (gid >= 0 && gid != n->gid))) return -EPERM;
    if (!fenceLets(n, FileSystem::W)) return -EACCES;
    if (uid >= 0) n->uid = static_cast<uint16_t>(uid);
    if (gid >= 0) n->gid = static_cast<uint16_t>(gid);
    return 0;
}
static int64_t vectors(Thread* t, File* f, uint64_t at, uint64_t n, int64_t pos, bool write) {
    int64_t total = 0;
    if (!f) return -EBADF;
    for (uint64_t i = 0; i < n && i < 1024; i++) {
        uint64_t v[2];
        if (!copyIn(t->proc->space, v, at + i * 16, 16)) return -EFAULT;
        if (!v[1]) continue;
        if (!write && total && (f->kind == K_TTY || ((f->kind == K_PIPE_R || f->kind == K_PAIR) && !f->pipe->len) || (f->kind == K_SOCK && !sockHas(f->sock)))) break;
        int64_t r = transfer(t, f, v[0], v[1], pos < 0 ? -1 : pos + total, write);
        if (r < 0) return total ? total : r;
        total += r;
        if (static_cast<uint64_t>(r) < v[1]) break;
    }
    return total;
}

struct SockName { uint16_t family; uint8_t port[2]; uint8_t rest[24]; };
static int64_t nameIn(Thread* t, uint64_t at, uint64_t n, IpAddr* ip, uint16_t* port) {
    SockName a = {};
    if (n < 16 || !copyIn(t->proc->space, &a, at, n < 28 ? n : 28)) return -EINVAL;
    *port = static_cast<uint16_t>(a.port[0] << 8 | a.port[1]);
    if (a.family == 2) *ip = ipFrom4(static_cast<uint32_t>(a.rest[0]) << 24 | static_cast<uint32_t>(a.rest[1]) << 16 | static_cast<uint32_t>(a.rest[2]) << 8 | a.rest[3]);
    else if (a.family == 10 && n >= 28) memcpy(ip->b, a.rest + 4, 16);
    else return -EAFNOSUPPORT;
    return 0;
}
static int64_t nameOut(Thread* t, uint64_t at, uint64_t sizeAt, const Sock* q, const IpAddr& ip, uint16_t port) {
    uint32_t have, size = q->v6 ? 28 : 16;
    if (!at) return 0;
    if (!copyIn(t->proc->space, &have, sizeAt, 4)) return -EFAULT;
    SockName a = {static_cast<uint16_t>(q->v6 ? 10 : 2), {static_cast<uint8_t>(port >> 8), static_cast<uint8_t>(port)}, {}};
    if (q->v6) memcpy(a.rest + 4, ip.b, 16); else memcpy(a.rest, ip.b + 12, 4);
    return copyOut(t->proc->space, at, &a, have < size ? have : size) && copyOut(t->proc->space, sizeAt, &size, 4) ? 0 : -EFAULT;
}
static int64_t sockCall(Thread* t, Regs* r) {
    const uint64_t a = r->di, b = r->si, c = r->dx, d = r->r10, e = r->r8;
    Space* s = t->proc->space;
    if (r->ax == 41) {
        int type = static_cast<int>(b & 15);
        if (a != 2 && a != 10) return -EAFNOSUPPORT;
        if (type != 1 && type != 2) return -94;
        if (a == 10 && !haveIp6(true)) return -EAFNOSUPPORT;
        File* f = newFile(K_SOCK, 2 | static_cast<int>(b & 04000));
        Sock* q = f ? static_cast<Sock*>(kmalloc(sizeof(Sock))) : nullptr;
        if (!q) { kfree(f); return -ENOMEM; }
        memset(static_cast<void*>(q), 0, sizeof(Sock));
        q->stream = type == 1; q->v6 = a == 10;
        f->sock = q;
        return putFile(t->proc->files, f, b & 02000000);
    }
    File* f = fileAt(t, a);
    if (!f) return -EBADF;
    if (f->kind != K_SOCK && f->kind != K_PAIR) return -ENOTSOCK;
    Sock* q = f->kind == K_SOCK ? f->sock : nullptr;
    int old = f->flags;
    auto quick = [&](int64_t v) { f->flags = old; return v; };
    switch (r->ax) {
        case 42: {
            IpAddr ip;
            uint16_t port;
            if (!q) return -106;
            int64_t v = nameIn(t, b, c, &ip, &port);
            return v ? v : sockConnect(q, ip, port);
        }
        case 44: case 45: { // sendto, recvfrom
            bool out = r->ax == 44;
            if (q && out && e && !q->on) { int64_t v = nameIn(t, e, r->r9, &q->peer, &q->port); if (v) return v; }
            if (d & 0x40) f->flags |= 04000;
            if (!out && d & 2) { // look, but leave it there
                while (!(readyFor(f, 1) & 17)) { if (f->flags & 04000) return quick(-EAGAIN); if (relax()) return quick(-RESTART); }
                f->flags = old;
                const char* from = nullptr;
                size_t n = 0;
                if (q && q->tcp) { from = reinterpret_cast<char*>(q->tcp->rx) + q->tcp->rxUsed; n = q->tcp->rxLen - q->tcp->rxUsed; }
                else if (q && q->tor) { from = q->tor->rx.data + q->tor->used; n = q->tor->rx.len - q->tor->used; }
                else if (q && q->answers) { from = q->answers->b.data; n = q->answers->b.len; }
                if (n > c) n = c;
                return !n || copyOut(s, b, from, n) ? static_cast<int64_t>(n) : -EFAULT;
            }
            int64_t v = transfer(t, f, b, c, -1, out);
            f->flags = old;
            if (v >= 0 && !out && e && q) { int64_t w = nameOut(t, e, r->r9, q, q->peer, q->port); if (w) return w; }
            return v;
        }
        case 46: case 47: { // sendmsg, recvmsg
            struct { uint64_t name; uint32_t nameLen, pad; uint64_t iov, iovs, control, controlLen; uint32_t flags, pad2; } m;
            if (!copyIn(s, &m, b, sizeof(m))) return -EFAULT;
            bool out = r->ax == 46;
            if (q && out && m.name && !q->on) { int64_t v = nameIn(t, m.name, m.nameLen, &q->peer, &q->port); if (v) return v; }
            if (c & 0x40) f->flags |= 04000;
            int64_t v = vectors(t, f, m.iov, m.iovs, -1, out);
            f->flags = old;
            if (v >= 0 && !out) {
                if (m.name && q) { int64_t w = nameOut(t, m.name, b + 8, q, q->peer, q->port); if (w) return w; }
                uint64_t zero = 0;
                copyOut(s, b + 40, &zero, 8); copyOut(s, b + 48, &zero, 4);
            }
            return v;
        }
        case 48: case 54: return 0;
        case 49: { // bind
            IpAddr ip;
            uint16_t port;
            const int64_t v = q ? nameIn(t, b, c, &ip, &port) : -EINVAL;
            if (v || !q->stream) return v;
            if (port && port < 1024 && g_cred.uid) return -EACCES;
            if (q->listens || q->tcp || q->tor) return -EINVAL;
            if (port && TcpListener::at(port)) return -98;
            q->peer = ip; q->bound = port;
            return 0;
        }
        case 50: // listen: only programs on this computer can call
            if (!q || !q->stream || q->tcp || q->tor) return -EINVAL;
            if (!q->listens && !(q->listens = TcpListener::open(q->bound, t->proc->fence))) return -98;
            q->bound = q->listens->port;
            return 0;
        case 43: case 288: { // accept
            if (!q || !q->listens) return -EINVAL;
            while (!q->listens->count) { if (old & 04000) return -EAGAIN; if (relax()) return -RESTART; }
            const uint64_t how = r->ax == 288 ? d : 0;
            File* n = newFile(K_SOCK, 2 | static_cast<int>(how & 04000));
            Sock* k = n ? static_cast<Sock*>(kmalloc(sizeof(Sock))) : nullptr;
            if (!k) { kfree(n); return -ENOMEM; }
            memset(static_cast<void*>(k), 0, sizeof(Sock));
            k->stream = k->on = true; k->v6 = q->v6;
            k->tcp = q->listens->take();
            k->peer = k->tcp->remote; k->port = k->tcp->remotePort;
            n->sock = k;
            if (b) { const int64_t v = nameOut(t, b, c, k, k->peer, k->port); if (v) { closeFile(n); return v; } }
            return putFile(t->proc->files, n, how & 02000000);
        }
        case 51: { if (!q) return -95; if (q->listens || q->bound) return nameOut(t, b, c, q, q->peer, q->bound); IpAddr from = {}; if (q->tcp) from = q->tcp->local; else if (!torModeActive() && q->on) g_net->sourceFor(q->peer, &from); return nameOut(t, b, c, q, from, q->tcp ? q->tcp->localPort : 40000); }
        case 52: return !q || !q->on ? -107 : nameOut(t, b, c, q, q->peer, q->port);
        case 55: {
            uint32_t v = b == 1 && c == 30 ? (q && q->listens ? 1u : 0u) : b == 1 && c == 3 ? (q && !q->stream ? 2u : 1u) : b == 1 && (c == 7 || c == 8) ? 65536u : b == 6 && c == 2 ? 1460u : 0u, four = 4;
            return copyOut(s, d, &v, 4) && copyOut(s, e, &four, 4) ? 0 : -EFAULT;
        }
        default: return -ENOSYS;
    }
}
static int64_t call(Thread* t, Regs* r) {
    Proc* p = t->proc;
    Space* s = p->space;
    const uint64_t a = r->di, b = r->si, c = r->dx, d = r->r10, e = r->r8, f = r->r9;
    switch (r->ax) {
        case 0: return transfer(t, fileAt(t, a), b, c, -1, false);
        case 1: return transfer(t, fileAt(t, a), b, c, -1, true);
        case 2: { Path q(t, a); return q.error ? q.error : openPath(t, q.text, static_cast<int>(b), static_cast<int>(c)); }
        case 257: { Path q(t, b, static_cast<int64_t>(a)); return q.error ? q.error : openPath(t, q.text, static_cast<int>(c), static_cast<int>(d)); }
        case 85: { Path q(t, a); return q.error ? q.error : openPath(t, q.text, 01101, static_cast<int>(b)); }
        case 3: return closeFd(p->files, static_cast<int>(a));
        case 436: for (uint64_t i = a; i <= b && i < static_cast<uint64_t>(FDS); i++) if (p->files->at[i]) { if (c & 4) p->files->close[i] = true; else closeFd(p->files, static_cast<int>(i)); } return 0;
        case 4: case 6: { Path q(t, a); Info i; int64_t x = q.error; return !x && infoAt(t, q.text, r->ax == 4, &i, &x) ? putStat(t, b, i) : x; }
        case 5: { File* g = fileAt(t, a); return g ? putStat(t, b, infoOf(g)) : -EBADF; }
        case 262: case 332: {
            uint64_t flags = r->ax == 262 ? d : c, to = r->ax == 262 ? c : e;
            Path q(t, b, static_cast<int64_t>(a));
            Info i;
            int64_t x = q.error;
            if (x) return x;
            if (!q.text[0]) {
                if (!(flags & 0x1000)) return -ENOENT;
                if (static_cast<int>(a) == -100) i = infoOf(g_fs.cwd()); else { File* g = fileAt(t, static_cast<uint64_t>(static_cast<int>(a))); if (!g) return -EBADF; i = infoOf(g); }
            } else if (!infoAt(t, q.text, !(flags & 0x100), &i, &x)) return x;
            return r->ax == 262 ? putStat(t, to, i) : putStatx(t, to, i);
        }
        case 7: return pollFiles(t, a, b, static_cast<int>(c) >= 0, static_cast<uint32_t>(c));
        case 271: { uint32_t ms = 0; if (c && !timeIn(t, c, &ms)) return -EFAULT; if (d) { uint64_t m; if (!copyIn(s, &m, d, 8)) return -EFAULT; t->oldMask = t->mask; t->hasOldMask = true; t->mask = m & ~NEVER; } int64_t x = pollFiles(t, a, b, c != 0, ms); if (x != -EINTR && t->hasOldMask) { t->mask = t->oldMask; t->hasOldMask = false; } return x; }
        case 23: { int64_t v[2]; if (e && !copyIn(s, v, e, 16)) return -EFAULT; const uint64_t sets[3] = {b, c, d}; return selectFiles(t, static_cast<int>(a), sets, e != 0, e ? static_cast<uint32_t>(v[0] * 1000 + v[1] / 1000) : 0); }
        case 270: { uint32_t ms = 0; if (e && !timeIn(t, e, &ms)) return -EFAULT; const uint64_t sets[3] = {b, c, d}; uint64_t m[2] = {}, k; if (f && !copyIn(s, m, f, 16)) return -EFAULT; if (m[0] && copyIn(s, &k, m[0], 8)) { t->oldMask = t->mask; t->hasOldMask = true; t->mask = k & ~NEVER; } int64_t x = selectFiles(t, static_cast<int>(a), sets, e != 0, ms); if (x != -EINTR && t->hasOldMask) { t->mask = t->oldMask; t->hasOldMask = false; } return x; }
        case 8: {
            File* g = fileAt(t, a);
            if (!g) return -EBADF;
            if (g->kind != K_NODE && g->kind != K_SNAP && g->kind != K_IN && g->kind != K_DIR) return g->kind == K_NULL || g->kind == K_ZERO ? 0 : -ESPIPE;
            uint64_t size = g->kind == K_NODE ? g->node->data.len : g->kind == K_IN ? (g->from ? g->from->len : 0) : g->snap.len;
            if (c == 3) return b < size ? static_cast<int64_t>(b) : -ENXIO;
            if (c == 4) return b < size ? static_cast<int64_t>(size) : -ENXIO;
            int64_t v = static_cast<int64_t>(b) + (c == 1 ? static_cast<int64_t>(g->pos) : c == 2 ? static_cast<int64_t>(size) : 0);
            if (v < 0 || c > 4) return -EINVAL;
            g->pos = static_cast<uint64_t>(v);
            return v;
        }
        case 9: {
            Node* n = nullptr;
            bool readOnly = false;
            if (!(d & 32)) { File* g = fileAt(t, static_cast<uint64_t>(static_cast<int>(e))); if (!g) return -EBADF; if (g->kind == K_ZERO) n = nullptr; else if (g->kind != K_NODE) return -19; else n = g->node; if (n && (!canRead(g) || (d & 1 && c & PROT_WRITE && !canWrite(g)))) return -EACCES; readOnly = n && d & 1 && !canWrite(g); }
            if (d & 0x100000 && a && spaceAt(s, a)) return -EEXIST;
            return spaceMap(s, a, b, static_cast<int>(c & 7), d & 0x100010, d & 1, n, f, readOnly);
        }
        case 10: return a & (PAGE - 1) ? -EINVAL : spaceProtect(s, a, (a + b + PAGE - 1) & ~(PAGE - 1), static_cast<int>(c & 7));
        case 11: if (a & (PAGE - 1) || !b) return -EINVAL; if (a < USER_LOW || a + b > USER_TOP) return -EINVAL; spaceUnmap(s, a, (a + b + PAGE - 1) & ~(PAGE - 1)); return 0;
        case 12: {
            if (a < s->brk0 || a > s->brk0 + (1ull << 36)) return static_cast<int64_t>(s->brk);
            uint64_t from = (s->brk + PAGE - 1) & ~(PAGE - 1), to = (a + PAGE - 1) & ~(PAGE - 1);
            if (to < from) spaceUnmap(s, to, from);
            if (to > from) { for (uint64_t x = from; x < to; x += PAGE) if (spaceAt(s, x)) return static_cast<int64_t>(s->brk); if (spaceMap(s, from, to - from, 3, true, false, nullptr, 0) < 0) return static_cast<int64_t>(s->brk); }
            s->brk = a;
            return static_cast<int64_t>(a);
        }
        case 25: return spaceMove(s, a, b, c, d & 1, d & 2 ? e : 0);
        case 26: spaceSync(s, a, a + b); return 0;
        case 28: if (c == 4) { Vma* v = spaceAt(s, a); if (v && !v->file && !v->shared) { uint64_t to = a + b < v->to ? a + b : v->to; spaceMap(s, a, to - a, v->prot, true, false, nullptr, 0); } } return 0;
        case 27: case 149: case 150: case 151: case 152: case 325: return 0;
        case 13: {
            if (a < 1 || a > 64 || ((a == SIGKILL || a == SIGSTOP) && b)) return -EINVAL;
            Act old = p->act[a];
            if (b) { Act n; if (!copyIn(s, &n, b, 32)) return -EFAULT; n.mask &= ~NEVER; p->act[a] = n; if (n.handler == 1) { p->pending &= ~bit(static_cast<int>(a)); t->pending &= ~bit(static_cast<int>(a)); } }
            return !c || copyOut(s, c, &old, 32) ? 0 : -EFAULT;
        }
        case 14: {
            uint64_t old = t->mask, n;
            if (b) { if (!copyIn(s, &n, b, 8)) return -EFAULT; t->mask = (a == 0 ? old | n : a == 1 ? old & ~n : n) & ~NEVER; }
            return !c || copyOut(s, c, &old, 8) ? 0 : -EFAULT;
        }
        case 15: sigreturn(t, r); return static_cast<int64_t>(r->ax);
        case 127: { uint64_t v = (t->pending | p->pending) & t->mask; return copyOut(s, a, &v, 8) ? 0 : -EFAULT; }
        case 128: { // rt_sigtimedwait
            uint64_t want; uint32_t ms = 0, from = timerMillis();
            if (!copyIn(s, &want, a, 8) || (c && !timeIn(t, c, &ms))) return -EFAULT;
            for (;;) {
                if (uint64_t v = (t->pending | p->pending) & want) { int n = __builtin_ctzll(v) + 1; t->pending &= ~bit(n); p->pending &= ~bit(n); if (b) { int32_t info[32] = {n, 0, n == 32 ? -2 : 0}; copyOut(s, b, info, 128); } return n; }
                if (c && timerMillis() - from >= ms) return -EAGAIN;
                if (relax()) return -EINTR;
            }
        }
        case 130: { uint64_t m; if (!copyIn(s, &m, a, 8)) return -EFAULT; t->oldMask = t->mask; t->hasOldMask = true; t->mask = m & ~NEVER; while (!relax()) {} return -EINTR; }
        case 131: { struct { uint64_t at; int32_t flags, pad; uint64_t size; } n, old = {t->altAt, t->altSize ? 0 : 2, 0, t->altSize}; if (b && !copyOut(s, b, &old, 24)) return -EFAULT; if (a) { if (!copyIn(s, &n, a, 24)) return -EFAULT; t->altAt = n.at; t->altSize = n.flags & 2 ? 0 : n.size; } return 0; }
        case 222: {
            struct { uint64_t value; int32_t signal, notify, thread; char rest[44]; } v = {0, SIGALRM, 0, 0, {}};
            if (b && !copyIn(s, &v, b, 64)) return -EFAULT;
            for (int32_t i = 0; i < 8; i++) if (!p->timers[i].used) { p->timers[i] = {true, 0, 0, v.notify == 1 ? 0 : v.signal, v.notify == 4 ? v.thread : 0}; return copyOut(s, c, &i, 4) ? 0 : -EFAULT; }
            return -EAGAIN;
        }
        case 223: case 224: case 225: case 226: {
            if (a > 7 || !p->timers[a].used) return -EINVAL;
            auto& m = p->timers[a];
            if (r->ax == 226) { m.used = false; return 0; }
            if (r->ax == 225) return 0;
            uint32_t left = m.at ? m.at - timerMillis() : 0;
            int64_t old[4] = {m.every / 1000, m.every % 1000 * 1000000, left / 1000, left % 1000 * 1000000}, v[4];
            uint64_t to = r->ax == 224 ? b : d;
            if (to && !copyOut(s, to, old, 32)) return -EFAULT;
            if (r->ax == 224) return 0;
            if (!copyIn(s, v, c, 32)) return -EFAULT;
            int64_t ms = v[2] * 1000 + (v[3] + 999999) / 1000000;
            if (b & 1) { TimeSpec now = clockAt(1); ms -= now.s * 1000 + now.ns / 1000000; if (ms < 1) ms = 1; }
            m.every = static_cast<uint32_t>(v[0] * 1000 + (v[1] + 999999) / 1000000);
            m.at = v[2] || v[3] ? (timerMillis() + static_cast<uint32_t>(ms)) | 1 : 0;
            return 0;
        }
        case 34: while (!relax()) {} return -EINTR;
        case 16: return control(t, fileAt(t, a), b, c);
        case 17: case 18: { File* g = fileAt(t, a); if (g && g->kind != K_NODE && g->kind != K_SNAP && g->kind != K_IN) return -ESPIPE; return static_cast<int64_t>(d) < 0 ? -EINVAL : transfer(t, g, b, c, static_cast<int64_t>(d), r->ax == 18); }
        case 19: case 20: return vectors(t, fileAt(t, a), b, c, -1, r->ax == 20);
        case 295: case 296: case 327: case 328: return vectors(t, fileAt(t, a), b, c, static_cast<int64_t>(d), !(r->ax & 1) );
        case 21: case 269: case 439: {
            uint64_t at = r->ax == 21 ? a : b, mode = r->ax == 21 ? b : c;
            Path q(t, at, r->ax == 21 ? -100 : static_cast<int64_t>(a));
            Info i; int64_t x = q.error;
            if (x || !infoAt(t, q.text, true, &i, &x)) return x;
            Node* n = g_fs.find(q.text);
            return n && mode && !FileSystem::may(n, static_cast<int>(mode & 7)) ? -EACCES : 0;
        }
        case 22: return makePipe(t, a, 0, false);
        case 293: return makePipe(t, a, static_cast<int>(b), false);
        case 53: return a == 1 ? makePipe(t, d, static_cast<int>(b & 0x80800), true) : -EAFNOSUPPORT;
        case 32: { File* g = fileAt(t, a); if (!g) return -EBADF; g->refs++; return putFile(p->files, g, false); }
        case 33: case 292: {
            File* g = fileAt(t, a);
            if (!g || b >= static_cast<uint64_t>(FDS)) return -EBADF;
            if (a == b) return r->ax == 33 ? static_cast<int64_t>(b) : -EINVAL;
            g->refs++;
            closeFd(p->files, static_cast<int>(b));
            p->files->at[b] = g; p->files->close[b] = r->ax == 292 && c & 0x80000;
            return static_cast<int64_t>(b);
        }
        case 72: {
            File* g = fileAt(t, a);
            if (!g) return -EBADF;
            switch (b) {
                case 0: case 1030: if (c >= static_cast<uint64_t>(FDS)) return -EINVAL; g->refs++; return putFile(p->files, g, b == 1030, static_cast<int>(c));
                case 1: return p->files->close[a];
                case 2: p->files->close[a] = c & 1; return 0;
                case 3: return g->flags & ~0x80000;
                case 4: g->flags = static_cast<int>((g->flags & ~06000) | (c & 06000)); return 0;
                case 5: { uint16_t l[16]; if (!copyIn(s, l, c, 32)) return -EFAULT; l[0] = 2; return copyOut(s, c, l, 32) ? 0 : -EFAULT; }
                case 6: case 7: case 8: case 37: case 38: case 1033: return 0;
                case 9: return 0;
                case 1031: case 1032: return 65536;
                default: return -EINVAL;
            }
        }
        case 73: case 74: case 75: case 162: case 306: case 187: case 221: return 0;
        case 285: { File* g = fileAt(t, a); if (!g || g->kind != K_NODE || !canWrite(g)) return -EBADF; return b & 1 || c + d <= g->node->data.len || setSize(g->node, c + d) ? 0 : -ENOSPC; }
        case 77: { File* g = fileAt(t, a); if (!g || g->kind != K_NODE || !canWrite(g)) return -EINVAL; return setSize(g->node, b) ? 0 : -ENOSPC; }
        case 76: { Path q(t, a); if (q.error) return q.error; Node* n = g_fs.find(q.text); if (!n) return done(g_fs.missing()); if (n->dir) return -EISDIR; if (!FileSystem::may(n, FileSystem::W)) return -EACCES; if (stickOnly(n)) { if (b) { if (stickLoad(n)) return -EIO; n = g_fs.find(q.text); if (!n || stickOnly(n)) return -EIO; } else stickFresh(n); } return setSize(n, b) ? 0 : -ENOSPC; }
        case 217: return readDir(t, fileAt(t, a), b, c);
        case 79: { char q[FileSystem::PATH_MAX_LEN]; g_fs.pathOf(p->cwd, q); size_t n = strlen(q) + 1; return n > b ? -ERANGE : copyOut(s, a, q, n) ? static_cast<int64_t>(n) : -EFAULT; }
        case 80: case 81: {
            Node* n;
            if (r->ax == 81) { File* g = fileAt(t, a); if (!g) return -EBADF; n = g->node; } else { Path q(t, a); if (q.error) return q.error; n = g_fs.find(q.text); if (!n) return done(g_fs.missing()); }
            if (!n || !n->dir) return -ENOTDIR;
            if (!FileSystem::may(n, FileSystem::X)) return -EACCES;
            n->users++; p->cwd->users--; p->cwd = n;
            return 0;
        }
        case 82: { Path q(t, a), k(t, b); if (q.error || k.error) return q.error ? q.error : k.error; Node* to = g_fs.find(k.text, false); if (to && to->dir && g_fs.find(q.text, false) != to) { if (to->child) return -ENOTEMPTY; g_fs.rmdir(k.text); } return done(g_fs.move(q.text, k.text)); }
        case 264: case 316: {
            char from[FileSystem::PATH_MAX_LEN];
            { Path q(t, b, static_cast<int64_t>(a)); if (q.error) return q.error; Node* n = g_fs.find(q.text, false); if (!n) return done(g_fs.missing()); g_fs.pathOf(n, from); }
            Path k(t, d, static_cast<int64_t>(c));
            if (k.error) return k.error;
            Node* to = g_fs.find(k.text, false);
            if (to && r->ax == 316 && e & 1) return -EEXIST;
            if (e & 2 && r->ax == 316) return -EINVAL;
            if (to && to->dir && g_fs.find(from, false) != to) { if (to->child) return -ENOTEMPTY; g_fs.rmdir(k.text); }
            return done(g_fs.move(from, k.text));
        }
        case 83: case 258: { bool at = r->ax == 258; Path q(t, at ? b : a, at ? static_cast<int64_t>(a) : -100); if (q.error) return q.error; const char* x = g_fs.mkdir(q.text); if (!x) g_fs.find(q.text)->mode = static_cast<uint16_t>((at ? c : b) & ~static_cast<uint64_t>(p->umask) & 07777); return done(x); }
        case 84: { Path q(t, a); return q.error ? q.error : done(g_fs.rmdir(q.text)); }
        case 87: case 263: {
            bool at = r->ax == 263;
            Path q(t, at ? b : a, at ? static_cast<int64_t>(a) : -100);
            return q.error ? q.error : done(at && c & 0x200 ? g_fs.rmdir(q.text) : g_fs.remove(q.text, false));
        }
        case 86: case 265: { // a second name: here, a copy
            bool at = r->ax == 265;
            char from[FileSystem::PATH_MAX_LEN];
            { Path q(t, at ? b : a, at ? static_cast<int64_t>(a) : -100); if (q.error) return q.error; Node* n = g_fs.find(q.text, at && e & 0x400); if (!n) return done(g_fs.missing()); if (n->dir) return -EPERM; g_fs.pathOf(n, from); }
            Path k(t, at ? d : b, at ? static_cast<int64_t>(c) : -100);
            return k.error ? k.error : g_fs.find(k.text, false) ? -EEXIST : done(g_fs.copy(from, k.text, false));
        }
        case 88: case 266: { char target[4096]; if (!textIn(s, target, a, sizeof(target))) return -EFAULT; bool at = r->ax == 266; Path q(t, at ? c : b, at ? static_cast<int64_t>(b) : -100); return q.error ? q.error : done(g_fs.symlink(target, q.text)); }
        case 89: case 267: {
            bool at = r->ax == 267;
            Path q(t, at ? b : a, at ? static_cast<int64_t>(a) : -100);
            if (q.error) return q.error;
            uint64_t to = at ? c : b, room = at ? d : c;
            char full[2048];
            fullPath(q.text, full, sizeof(full));
            Buffer text;
            if (procFile(t, full, &text) != 2) {
                text.release();
                if (!strcmp(full, "/proc/self")) { char id[16]; formatText(id, sizeof(id), "%d", p->id); text.append(id); }
                else { Node* n = g_fs.find(q.text, false); if (!n) return done(g_fs.missing()); if (!n->link) return -EINVAL; text.append(n->data.text(), n->data.len); }
            }
            size_t n = text.len < room ? text.len : room;
            bool ok = copyOut(s, to, text.text(), n);
            text.release();
            return ok ? static_cast<int64_t>(n) : -EFAULT;
        }
        case 90: { Path q(t, a); return q.error ? q.error : changeMode(g_fs.find(q.text), b); }
        case 91: { File* g = fileAt(t, a); return g ? g->node ? changeMode(g->node, b) : 0 : -EBADF; }
        case 268: case 452: { Path q(t, b, static_cast<int64_t>(a)); return q.error ? q.error : changeMode(g_fs.find(q.text), c); }
        case 92: case 94: { Path q(t, a); return q.error ? q.error : changeOwner(g_fs.find(q.text, r->ax == 92), static_cast<int>(b), static_cast<int>(c)); }
        case 93: { File* g = fileAt(t, a); return g ? g->node ? changeOwner(g->node, static_cast<int>(b), static_cast<int>(c)) : 0 : -EBADF; }
        case 260: { Path q(t, b, static_cast<int64_t>(a)); if (q.error) return q.error; File* g = fileAt(t, static_cast<uint64_t>(static_cast<int>(a))); return changeOwner(!q.text[0] && g ? g->node : g_fs.find(q.text, !(e & 0x100)), static_cast<int>(c), static_cast<int>(d)); }
        case 95: { int old = p->umask; p->umask = static_cast<int>(a & 0777); return old; }
        case 280: { if (!b) { File* g = fileAt(t, static_cast<uint64_t>(static_cast<int>(a))); return g ? g->node ? uTime(t, g->node, c) : 0 : -EBADF; } Path q(t, b, static_cast<int64_t>(a)); return q.error ? q.error : uTime(t, g_fs.find(q.text, !(d & 0x100)), c); }
        case 137: case 138: { uint64_t v[15] = {0x01021994, 4096, heapStats().total / 4096, (heapStats().total - heapStats().used) / 4096, (heapStats().total - heapStats().used) / 4096, 1000000, 900000, 1, 255, 4096}; return copyOut(s, b, v, sizeof(v)) ? 0 : -EFAULT; }
        case 40: { // sendfile
            File *to = fileAt(t, a), *from = fileAt(t, b);
            if (!to || !from) return -EBADF;
            int64_t pos = -1, total = 0;
            if (c && !copyIn(s, &pos, c, 8)) return -EFAULT;
            char own[PAGE];
            while (static_cast<uint64_t>(total) < d) {
                uint64_t k = d - static_cast<uint64_t>(total);
                int64_t n = readFile(from, own, k < PAGE ? k : PAGE, pos);
                if (n <= 0) { if (!total) total = n; break; }
                if (pos >= 0) pos += n;
                int64_t m = writeFile(to, own, static_cast<size_t>(n), -1);
                if (m < 0) { if (!total) total = m; break; }
                total += m;
            }
            if (c) copyOut(s, c, &pos, 8);
            return total;
        }
        case 326: return -ENOSYS; // copy_file_range: programs fall back to reading and writing
        case 35: case 230: {
            uint64_t want = r->ax == 35 ? a : c, left = r->ax == 35 ? b : d;
            uint32_t ms, from = timerMillis();
            if (r->ax == 230 && b & 1) { TimeSpec u, n = clockAt(a); if (!copyIn(s, &u, want, 16)) return -EFAULT; int64_t k = (u.s - n.s) * 1000 + (u.ns - n.ns + 999999) / 1000000; ms = k < 0 ? 0 : k > 0x7FFFFFFF ? 0x7FFFFFFF : static_cast<uint32_t>(k); }
            else if (!timeIn(t, want, &ms)) return -EFAULT;
            while (timerMillis() - from < ms) if (relax()) { uint32_t n = ms - (timerMillis() - from); TimeSpec v = {n / 1000, static_cast<int64_t>(n % 1000) * 1000000}; if (left && timerMillis() - from < ms) copyOut(s, left, &v, 16); return -EINTR; }
            return 0;
        }
        case 228: { TimeSpec v = clockAt(a); return copyOut(s, b, &v, 16) ? 0 : -EFAULT; }
        case 229: { TimeSpec v = {0, 1000}; return !b || copyOut(s, b, &v, 16) ? 0 : -EFAULT; }
        case 96: { TimeSpec v = clockAt(0); v.ns /= 1000; return !a || copyOut(s, a, &v, 16) ? 0 : -EFAULT; }
        case 201: { int64_t v = clockUnixTime(); if (a) copyOut(s, a, &v, 8); return v; }
        case 100: { int64_t v[4] = {static_cast<int64_t>((p->usedMs + taskMillis(t->task)) / 10), 0, p->childMs / 10, 0}; if (a) copyOut(s, a, v, 32); return timerMillis() / 10; }
        case 98: { uint32_t ms = static_cast<int>(a) == -1 ? p->childMs : p->usedMs + taskMillis(t->task); int64_t v[18] = {ms / 1000, ms % 1000 * 1000, 0, 0, static_cast<int64_t>(s->pages * 4)}; return copyOut(s, b, v, sizeof(v)) ? 0 : -EFAULT; }
        case 99: { HeapStats h = heapStats(); struct { int64_t up; uint64_t load[3], total, free, shared, buffer, swap, swapFree; uint16_t procs, pad; uint64_t high, highFree; uint32_t unit; char rest[4]; } v = {timerMillis() / 1000, {}, h.total, h.total - h.used, 0, 0, 0, 0, 1, 0, 0, 0, 1, {}}; return copyOut(s, a, &v, 112) ? 0 : -EFAULT; }
        case 37: { uint32_t left = p->alarmAt ? (p->alarmAt - timerMillis() + 999) / 1000 : 0; p->alarmAt = a ? timerMillis() + static_cast<uint32_t>(a) * 1000 | 1 : 0; p->alarmEvery = 0; return left; }
        case 38: { int64_t v[4], old[4] = {p->alarmEvery / 1000, p->alarmEvery % 1000 * 1000, p->alarmAt ? (p->alarmAt - timerMillis()) / 1000 : 0, 0}; if (a) return -EINVAL; if (c) copyOut(s, c, old, 32); if (b) { if (!copyIn(s, v, b, 32)) return -EFAULT; uint32_t ms = static_cast<uint32_t>(v[2] * 1000 + (v[3] + 999) / 1000); p->alarmAt = ms ? (timerMillis() + ms) | 1 : 0; p->alarmEvery = static_cast<uint32_t>(v[0] * 1000 + (v[1] + 999) / 1000); } return 0; }
        case 36: { int64_t old[4] = {p->alarmEvery / 1000, 0, p->alarmAt ? (p->alarmAt - timerMillis()) / 1000 : 0, 0}; return copyOut(s, b, old, 32) ? 0 : -EFAULT; }
        case 39: return p->id;
        case 186: return t->id;
        case 110: return p->parent ? p->parent->id : 1;
        case 111: return p->group;
        case 121: { Proc* q = a ? procOf(static_cast<int>(a)) : p; return q ? q->group : -ESRCH; }
        case 109: { Proc* q = a ? procOf(static_cast<int>(a)) : p; if (!q || (q != p && q->parent != p)) return -ESRCH; q->group = b ? static_cast<int>(b) : q->id; return 0; }
        case 112: if (p->group == p->id) return -EPERM; p->group = p->session = p->id; return p->id;
        case 124: { Proc* q = a ? procOf(static_cast<int>(a)) : p; return q ? q->session : -ESRCH; }
        case 102: case 107: return g_cred.uid;
        case 104: case 108: return g_cred.gid;
        case 105: case 106: case 113: case 114: case 117: case 119: { if (g_cred.uid) return a == g_cred.uid || static_cast<int>(a) == -1 || r->ax == 106 || r->ax == 114 || r->ax == 119 ? 0 : -EPERM; bool gid = r->ax == 106 || r->ax == 114 || r->ax == 119; if (static_cast<int>(a) == -1) return 0; if (gid) g_cred.gid = static_cast<uint16_t>(a); else g_cred.uid = static_cast<uint16_t>(a); return 0; }
        case 118: case 120: { uint32_t v = r->ax == 118 ? g_cred.uid : g_cred.gid; return copyOut(s, a, &v, 4) && copyOut(s, b, &v, 4) && copyOut(s, c, &v, 4) ? 0 : -EFAULT; }
        case 122: case 123: return r->ax == 122 ? g_cred.uid : g_cred.gid;
        case 115: { uint32_t v = g_cred.gid; if (a) copyOut(s, b, &v, 4); return 1; }
        case 116: return g_cred.uid ? -EPERM : 0;
        case 125: { uint64_t v[3] = {}; if (b) copyOut(s, b, v, 24); return 0; }
        case 126: return -EPERM;
        case 56: return clone(t, r, a, b, c, d, e);
        case 57: return clone(t, r, 0, 0, 0, 0, 0);
        case 58: return clone(t, r, 0x4100, 0, 0, 0, 0);
        case 59: { Path q(t, a); return q.error ? q.error : execute(t, r, q.text, b, c); }
        case 322: { Path q(t, b, static_cast<int64_t>(a)); if (q.error) return q.error; if (!q.text[0]) { File* g = fileAt(t, a); if (!g || !g->node) return -EBADF; g_fs.pathOf(g->node, q.text); } return execute(t, r, q.text, c, d); }
        case 60: threadEnd();
        case 231: endAll(p, static_cast<int>(a & 255) << 8); return 0;
        case 61: return waitFor(t, static_cast<int>(a), b, static_cast<int>(c), d);
        case 62: {
            int id = static_cast<int>(a), sig = static_cast<int>(b);
            if (sig < 0 || sig > 64) return -EINVAL;
            if (id == 0) return sendGroup(p->group, sig, p) ? 0 : -ESRCH;
            if (id == -1) { for (Proc* q = g_procs; q; q = q->next) if (q != p && reaches(p, q)) sendTo(q, nullptr, sig); return 0; }
            if (id < 0) return sendGroup(-id, sig, p) ? 0 : -ESRCH;
            Proc* q = procOf(id);
            if (!q) return -ESRCH;
            if (!reaches(p, q)) return -EPERM;
            sendTo(q, nullptr, sig);
            return 0;
        }
        case 200: case 234: { int id = static_cast<int>(r->ax == 200 ? a : b), sig = static_cast<int>(r->ax == 200 ? b : c); for (Proc* q = g_procs; q; q = q->next) for (Thread* k = q->threads; k; k = k->next) if (k->id == id) { if (!reaches(p, q)) return -EPERM; sendTo(q, k, sig); return 0; } return -ESRCH; }
        case 63: { char v[6][65] = {}; copyText(v[0], 65, "Linux"); copyText(v[1], 65, "mrhakos"); copyText(v[2], 65, "6.12.0-mrhakos"); copyText(v[3], 65, "MrHakOS " MRHAKOS_VERSION); copyText(v[4], 65, "x86_64"); if (const char* n = shellGet("HOSTNAME")) if (*n) copyText(v[1], 65, n); return copyOut(s, a, v, sizeof(v)) ? 0 : -EFAULT; }
        case 97: case 302: {
            uint64_t which = r->ax == 97 ? a : b, to = r->ax == 97 ? b : d, inf = ~0ull;
            uint64_t v[2] = {inf, inf};
            if (which == 3) v[0] = 64u << 20; else if (which == 7) v[0] = v[1] = FDS; else if (which == 4) v[0] = 0; else if (which == 6) v[0] = v[1] = 1000;
            return !to || copyOut(s, to, v, 16) ? 0 : -EFAULT;
        }
        case 160: return 0;
        case 157: if (a == 15) { if (t->id == p->id) { textIn(s, p->name, b, 16); p->name[15] = '\0'; } return 0; } // the program keeps its name when a helper thread takes one if (a == 16) return copyOut(s, b, p->name, 16) ? 0 : -EFAULT; if (a == 3) return 1; return a == 38 || a == 1 || a == 4 || a == 36 ? 0 : -EINVAL;
        case 158: if (a == 0x1002) { t->fs = b; wrmsr(0xC0000100, b < USER_TOP ? b : 0); return 0; } if (a == 0x1001) { t->gs = b; wrmsr(0xC0000101, b < USER_TOP ? b : 0); return 0; } if (a == 0x1003) return copyOut(s, b, &t->fs, 8) ? 0 : -EFAULT; return -EINVAL;
        case 202: return futex(t, a, static_cast<int>(b), static_cast<uint32_t>(c), d, e, static_cast<uint32_t>(f));
        case 218: t->clearAt = a; return t->id;
        case 273: case 203: return 0;
        case 204: { uint64_t all = (2ull << coresReady()) - 1; return b < 8 ? -EINVAL : copyOut(s, c, &all, 8) ? 8 : -EFAULT; }
        case 309: { uint32_t zero = 0; if (a) copyOut(s, a, &zero, 4); if (b) copyOut(s, b, &zero, 4); return 0; }
        case 24: taskYield(); return 0;
        case 140: return 20;
        case 141: case 142: case 144: return 0;
        case 143: { uint32_t zero = 0; return copyOut(s, b, &zero, 4) ? 0 : -EFAULT; }
        case 145: return 0;
        case 146: case 147: return 0;
        case 318: { uint8_t v[256]; for (uint64_t i = 0; i < b;) { uint32_t k = b - i < 256 ? static_cast<uint32_t>(b - i) : 256; rng_bytes(v, k); if (!copyOut(s, a + i, v, k)) return -EFAULT; i += k; } return static_cast<int64_t>(b); }
        case 284: case 290: { File* g = newFile(K_EVENT, r->ax == 290 ? static_cast<int>(b & 04000) | 2 : 2); if (!g) return -ENOMEM; g->count = a; return putFile(p->files, g, r->ax == 290 && b & 0x80000); }
        case 213: case 291: { File* g = newFile(K_EPOLL, 0); return g ? putFile(p->files, g, r->ax == 291 && a & 0x80000) : -ENOMEM; }
        case 233: {
            File *g = fileAt(t, a), *w = fileAt(t, c);
            struct { uint32_t events; uint64_t data; } __attribute__((packed)) v = {};
            if (!g || g->kind != K_EPOLL || !w) return -EBADF;
            if (b != 2 && !copyIn(s, &v, d, 12)) return -EFAULT;
            if (w->kind == K_NODE || w->kind == K_DIR) return -EPERM;
            for (Watch** at = &g->watches; *at; at = &(*at)->next) if ((*at)->fd == static_cast<int>(c)) {
                if (b == 1) return -EEXIST;
                if (b == 2) { Watch* x = *at; *at = x->next; kfree(x); } else { (*at)->events = v.events; (*at)->data = v.data; }
                return 0;
            }
            if (b != 1) return -ENOENT;
            Watch* n = static_cast<Watch*>(kmalloc(sizeof(Watch)));
            if (!n) return -ENOMEM;
            *n = {static_cast<int>(c), v.events, v.data, w, g->watches};
            g->watches = n;
            return 0;
        }
        case 232: case 281: return epollWait(t, fileAt(t, a), b, static_cast<int>(c), static_cast<int>(d));
        case 319: { // memfd_create
            char name[64];
            static uint32_t count = 0;
            formatText(name, sizeof(name), "/tmp/.memfd-%u", ++count);
            int64_t x = openPath(t, name, 0102 | (b & 1 ? 0x80000 : 0), 0600);
            g_fs.remove(name, false);
            return x;
        }
        case 41: case 42: case 43: case 44: case 45: case 46: case 47: case 48: case 49: case 50: case 51: case 52: case 54: case 55: case 288: return sockCall(t, r);
        case 188: case 189: case 190: case 191: case 192: case 193: case 194: case 195: case 196: case 197: case 198: case 199: return -95; // no extra attributes of files
        case 324: case 334: case 435: case 332 + 1000: return -ENOSYS;
        default: break;
    }
    static uint32_t told[16];
    uint32_t n = static_cast<uint32_t>(r->ax);
    if (n < 512 && !(told[n / 32] >> (n % 32) & 1)) { told[n / 32] |= 1u << (n % 32); char line[80]; formatText(line, sizeof(line), "[linux] %s asked for system call %u, which is missing\n", p->name, n); Serial::writeString(line); }
    return -ENOSYS;
}

static void beforeReturn(Thread* t, Regs* r, int64_t orig) {
    Proc* p = t->proc;
    alarms();
    if (due(t) || p->stopped || t->hasOldMask || taskCurrent()->killed || static_cast<int64_t>(r->ax) == -RESTART) handleSignals(t, r, orig);
    if (p->exiting) threadEnd();
}
extern "C" void linuxSyscall(Regs* r) {
    Thread* t = me();
    asm volatile("fxsave (%0)" : : "r"(t->fp) : "memory");
    g_fs.cwdNode = t->proc->cwd;
    if (t->proc->cage) {
        const bool last = r->ax == CAGE_END;
        r->ax = static_cast<uint64_t>(cageCall(t->proc->cage, t->proc->space, r));
        if (last) threadEnd();
        beforeReturn(t, r, -1);
        asm volatile("fxrstor (%0)" : : "r"(t->fp));
        return;
    }
    int64_t number = static_cast<int64_t>(r->ax);
    int64_t v = call(t, r);
    if (number == 15 || (number == 59 && !v) || (number == 322 && !v)) number = -1; else r->ax = static_cast<uint64_t>(v);
    beforeReturn(t, r, number);
    asm volatile("fxrstor (%0)" : : "r"(t->fp));
}
static void faulted(Regs* r, uint64_t at);
// A program that computes goes on on another core, while this one does the rest. The task
// waits for it and then does what it came back for. False: no core is free.
static bool elsewhere(Thread* t, Regs* r) {
    if (!coresReady() || !t->proc->space) return false;
    Core* c = coreRun(r, t->fp, t->fs, t->gs, reinterpret_cast<uint64_t>(t->proc->space->pml4));
    if (!c) { coresTurn(); return false; }
    while (!coreDone(c)) {
        if (relax() || t->proc->stopped) coreRecall(c);
        coreCount(c);
    }
    const uint64_t at = coreEnd(c, r);
    asm volatile("fxrstor (%0)" : : "r"(t->fp));
    if (r->kind == 128) linuxSyscall(r);
    else if (r->kind < 32 && r->kind != 2) faulted(r, at);
    else { taskSlice(); beforeReturn(t, r, -1); asm volatile("fxrstor (%0)" : : "r"(t->fp)); }
    return true;
}
extern "C" void linuxTick(Regs* r) { // the timer interrupted a program
    Thread* t = me();
    if (!t) return;
    static uint32_t last = 0;
    if (timerMillis() == last) return;
    last = timerMillis();
    asm volatile("fxsave (%0)" : : "r"(t->fp) : "memory");
    asm volatile("sti");
    termTick();
    pollKeyboard();
    if (elsewhere(t, r)) return;        // the way back turns interrupts off
    taskSlice();
    beforeReturn(t, r, -1);
    asm volatile("fxrstor (%0)" : : "r"(t->fp));
    asm volatile("cli");
}
extern "C" void linuxFault(Regs* r) {
    uint64_t at;
    asm volatile("mov %%cr2, %0" : "=r"(at));
    asm volatile("sti");
    faulted(r, at);
}
static void faulted(Regs* r, uint64_t at) {
    Thread* t = me();
    int want = r->error & 16 ? PROT_EXEC : r->error & 2 ? PROT_WRITE : PROT_READ;
    if (r->kind == 14 && spaceFault(t->proc->space, at, want)) { asm volatile("cli"); return; }
    asm volatile("fxsave (%0)" : : "r"(t->fp) : "memory");
    int s = r->kind == 0 || r->kind == 16 || r->kind == 19 ? SIGFPE : r->kind == 6 ? SIGILL : r->kind == 14 && spaceAt(t->proc->space, at) && spaceAt(t->proc->space, at)->file ? SIGBUS : SIGSEGV;
    if (s == SIGBUS) { Vma* v = spaceAt(t->proc->space, at); if (v->off + (at - v->from) < v->file->data.len) s = SIGSEGV; }
    g_faultAt = r->kind == 14 ? at : r->ip;
    if (t->mask & bit(s) || t->proc->act[s].handler <= 1) { // nobody handles it
        char line[160];
        formatText(line, sizeof(line), "[linux] %s: signal %d at %llx, address %llx\n", t->proc->name, s, static_cast<unsigned long long>(r->ip), static_cast<unsigned long long>(at));
        Serial::writeString(line);
        t->proc->act[s].handler = 0; t->mask &= ~bit(s);
    }
    t->pending |= bit(s);
    beforeReturn(t, r, -1);
    asm volatile("fxrstor (%0)" : : "r"(t->fp));
    asm volatile("cli");
}

// ---------------------------------------------------------------------------
// For cage.cpp
// ---------------------------------------------------------------------------
bool cageEnding() { return me()->proc->exiting; }
void cageSelf(uint64_t fs) { me()->fs = fs; linuxSwitched(taskCurrent()); }
void cageExit(int status) {
    Proc* p = me()->proc;
    endAll(p, status << 8);
    for (Thread* t = p->threads; t; t = t->next) if (t->task) t->task->killed = true; // whatever it waits for ends
}
static Regs cageRegs(uint64_t entry, uint64_t stack, uint64_t arg, uint64_t low) {
    Regs r;
    memset(&r, 0, sizeof(r));
    r.ip = entry; r.sp = (stack & ~15ull) - 8; r.di = arg; r.si = low;
    r.cs = linuxUserCs; r.ss = linuxUserSs; r.flags = 0x202;
    return r;
}
bool cageThread(uint64_t entry, uint64_t stack, uint64_t arg, uint64_t low, uint64_t fs) {
    Thread* t = newThread(me()->proc, cageRegs(entry, stack, arg, low), nullptr);
    if (t) t->fs = fs;
    return t != nullptr;
}
int cageRun(Cage* cage, Space* s, uint64_t entry, uint64_t stack, uint64_t arg, uint64_t more, const char* name) {
    setup();
    Proc* p = newProc();
    if (!p) return -1;
    p->space = s;
    p->cage = cage;
    p->cwd = g_fs.cwd();
    p->cwd->users++;
    copyText(p->name, sizeof(p->name), name);
    copyText(p->path, sizeof(p->path), name);
    Thread* t = newThread(p, cageRegs(entry, stack, arg, more), nullptr);
    if (!t) { p->cwd->users--; kfree(p); return -1; }
    p->id = p->group = p->session = t->id;
    p->held = true;
    p->next = g_procs; g_procs = p;
    Console* c = console();
    Task* mine = taskCurrent();
    const bool front = c->foreground == mine;
    if (front) c->foreground = t->task;
    uint32_t since = 0;
    while (!p->zombie) {
        if (mine->killed || (c->closing && !cageAlone(cage)) || p->exiting) { // it sees that itself, unless it hangs
            if (!since) since = timerMillis() | 1;
            for (Thread* k = p->threads; k && p->exiting; k = k->next) if (k->task) k->task->killed = true;
            if (static_cast<int32_t>(timerMillis() - since) > (mine->killed ? 300 : 2500)) sendTo(p, nullptr, SIGKILL);
        }
        cpuRelax();
    }
    if (front) c->foreground = mine;
    const int status = p->status;
    forget(p);
    sweepProcs();
    return status;
}

// ---------------------------------------------------------------------------
// From the shell
// ---------------------------------------------------------------------------
bool linuxTask(const Task* t, uint32_t* kb, uint32_t* share) {
    if (!t->linux) return true;
    Proc* p = static_cast<const Thread*>(t->linux)->proc;
    if (!p || p->zombie || !p->threads || p->threads->task != t) return false;
    if (kb) *kb = p->space ? static_cast<uint32_t>(p->space->pages * 4) : 0;
    if (share) { *share = 0; for (Thread* k = p->threads; k; k = k->next) if (k->task) *share += k->task->share; }
    return true;
}
bool linuxSignal(int id, int signal) { Proc* p = procOf(id); if (!p || p->zombie) return false; sendTo(p, nullptr, signal); return true; }
const char* linuxEnd(Task* t) { Proc* p = t->linux ? static_cast<Thread*>(t->linux)->proc : nullptr; if (!p) return "It has already ended."; sendTo(p, nullptr, SIGKILL); return nullptr; }
bool linuxFind(const char* name, char* out, uint32_t cap) {
    static const char* const DIRS[] = {"/usr/local/bin", "/usr/bin", "/bin", "/usr/sbin", "/sbin", "/root/.cargo/bin"};
    for (const char* d : DIRS) {
        formatText(out, cap, "%s/%s", d, name);
        Node* n = g_fs.find(out);
        if (n && !n->dir && n->mode & 0111 && (linuxProgram(n) || (n->data.len > 2 && n->data.data[0] == '#' && n->data.data[1] == '!'))) return true;
    }
    return false;
}
int linuxRun(const char* path, int argc, char** argv, char** env, const char* as, const char** why) {
    if (!g_ttys) {
        g_ttys = static_cast<Tty*>(kmalloc(sizeof(Tty) * CONSOLES));
        if (!g_ttys) { *why = "not enough memory"; return -1; }
        memset(static_cast<void*>(g_ttys), 0, sizeof(Tty) * CONSOLES);
    }
    setup();
    Words w;
    for (int i = 0; i < argc; i++) w.text.append(argv[i], strlen(argv[i]) + 1);
    w.args = argc;
    for (; env && *env; env++, w.env++) w.text.append(*env, strlen(*env) + 1);
    Proc* p = newProc();
    Files* files = p ? static_cast<Files*>(kmalloc(sizeof(Files))) : nullptr;
    if (!files) { kfree(p); *why = "Cannot allocate memory"; return -1; }
    memset(static_cast<void*>(files), 0, sizeof(Files));
    files->refs = 1;
    Regs r;
    int e = prepare(path, w, &p->space, &r, p->name, p->path);
    if (e) {
        kfree(files); kfree(p);
        *why = e == -ENOENT ? "it needs something that is not installed" : e == -ENOEXEC ? "Exec format error" : e == -ENOMEM ? "Cannot allocate memory" : "Permission denied";
        return -1;
    }
    p->files = files;
    keepArgs(p, w);
    p->umask = 022;
    p->cwd = g_fs.cwd();
    p->cwd->users++;
    File* in = newFile(g_stdin ? K_IN : K_TTY, g_stdin ? 0 : 2);
    if (in) in->from = g_stdin;
    auto outFile = [](const Stream& s) { File* f = newFile(s.discard ? K_NULL : s.buffer ? K_OUT : K_TTY, s.buffer ? 1 : 2); if (f) f->to = s; return f; };
    files->at[0] = in; files->at[1] = outFile(g_stdout); files->at[2] = outFile(g_stderr);
    p->fence = fenceNew(as, argc, argv);
    Fence* outer = g_fence;
    g_fence = p->fence;             // its task begins with it, and all that come from it
    Thread* t = p->fence ? newThread(p, r, nullptr) : nullptr;
    g_fence = outer;
    if (!t) { fenceDrop(p->fence); spaceDrop(p->space); dropFiles(files); p->cwd->users--; kfree(p->args); kfree(p); *why = "Cannot allocate memory"; return -1; }
    p->id = p->group = p->session = t->id;
    p->held = true;                 // keeps it until its status was read
    p->next = g_procs; g_procs = p;
    int id = p->id;
    p->fence->runner = taskCurrent();
    Tty* y = tty();
    bool front = console()->foreground == taskCurrent();
    if (front) { ttyFresh(y); y->group = y->session = id; }
    while (!p->zombie) {
        Task* me_ = taskCurrent();
        if (me_->killed || console()->closing) for (Proc* q = g_procs; q; q = q->next) if (q->session == id || q == p) sendTo(q, nullptr, SIGKILL);
        if (front && console()->interrupted) { // Ctrl+C is also in the queue of keys: whoever reads them finds it there
            if (y->local & ISIG) { console()->interrupted = false; ttyReady(y); }
            else console()->interrupted = false;
        } else if (front && y->local & ISIG && keyWaiting()) {
            Console* c = console();
            if (static_cast<uint8_t>(c->keys[c->tail]) == KEY_CTRL + 26) ttyReady(y);
        }
        cpuRelax();
    }
    int status = p->status;
    p->fence->runner = nullptr;
    fenceReport(p->fence, as);
    for (Proc* q = g_procs; q; q = q->next) if (q != p && q->session == id && !q->zombie && front) sendTo(q, nullptr, SIGHUP);
    forget(p);
    sweepProcs();
    if (front) {
        console()->interrupted = false;
        consoleCalm();
    }
    int sig = status & 127;
    if (!sig) return status >> 8 & 255;
    static const char* const NAMES[] = {"", "Hangup", "", "Quit", "Illegal instruction", "Trace/breakpoint trap", "Aborted", "Bus error", "Floating point exception", "Killed", "", "Segmentation fault", "", "", "Alarm clock", "Terminated"};
    if (sig == SIGINT) out("\n"); else if (sig < 16 && NAMES[sig][0]) err("%s\n", NAMES[sig]);
    return 128 + sig;
}
#else
bool linuxProgram(const Node* n) { return n && !n->dir && n->data.len > 64 && !memcmp(n->data.data, "\177ELF", 4); }
bool linuxFind(const char*, char*, uint32_t) { return false; }
bool linuxTask(const Task*, uint32_t*, uint32_t*) { return true; }
bool linuxSignal(int, int) { return false; }
const char* linuxEnd(Task*) { return nullptr; }
int linuxRun(const char*, int, char**, char**, const char*, const char** why) { *why = "programs for Linux need the 64-bit system"; return -1; }
#endif
