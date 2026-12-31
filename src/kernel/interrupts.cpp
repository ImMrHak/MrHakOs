#include <cage.hpp>
#include <sound.hpp>
#include <shell.hpp>
#include <console.hpp>
#include <desktop.hpp>
#include <task.hpp>
#include <usb.hpp>
#include <interrupts.hpp>
#include <cores.hpp>
#include <power.hpp>
#include <acpi.hpp>
#include <cpu.hpp>
#include <shell.hpp>
#include <stdint.h>
#include <io.hpp>
#include <serial.hpp>
#include <touch.hpp>
#include <memory.hpp>
#include <heap.hpp>

#if defined(__x86_64__)
// 64-bit IDT entry format
struct IDTEntry64 {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t  ist;
    uint8_t  type_attr;
    uint16_t offset_mid;
    uint32_t offset_high;
    uint32_t zero;
} __attribute__((packed));

struct IDTDesc64 {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

// Page-aligned and exactly one page long, so it can be sealed read-only alone.
static IDTEntry64 idt64[256] __attribute__((aligned(4096), section(".bss.low")));
static IDTDesc64 idtDesc64;
#else
// 32-bit IDT entry format
struct IDTEntry32 {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t  zero;
    uint8_t  type_attr;
    uint16_t offset_high;
} __attribute__((packed));

struct IDTDesc32 {
    uint16_t limit;
    uint32_t base;
} __attribute__((packed));

// Page-aligned and padded to a full page, so it can be sealed read-only alone.
static IDTEntry32 idt32[512] __attribute__((aligned(4096)));
static IDTDesc32 idtDesc32;
#endif

// Keyboard character queue and state. The queue prevents quick USB legacy
// bursts from overwriting the single previous key before the terminal loop runs.
// There is one queue for each terminal; see console.hpp.
static volatile bool alt_pressed = false;
volatile bool shift_pressed = false;
static volatile bool ctrl_pressed = false;
static volatile bool caps_lock = false, num_lock = true; // the number pad types numbers at the start
static volatile bool win_pressed = false, win_used = false; // the Windows key; it was part of a combination
static volatile bool tabbing = false;   // the list of windows is open until Alt is released
static volatile uint32_t g_typedMs = 0; // when a letter was typed last
static volatile bool g_lightHeard = false; // the keyboard took a byte
static bool g_background = false;
static volatile bool extended_scancode = false;
static volatile uint32_t g_keyboard_irq_scancodes = 0;
static volatile uint32_t g_keyboard_polled_scancodes = 0;
// Set once a real keyboard IRQ1 has been delivered. While true, pollKeyboard()
// becomes a no-op so the ISR is the single owner of the i8042 data port and we
// never enqueue the same scancode twice (the old duplicate-character bug).
static volatile bool g_keyboard_irq_seen = false;

// Keyboard scan code mapping (US layout) - Regular keys
const char scancode_to_ascii[128] = {
    0, 27, '1', '2', '3', '4', '5', '6', '7', '8', '9', '0', '-', '=', '\b',
    '\t', 'q', 'w', 'e', 'r', 't', 'y', 'u', 'i', 'o', 'p', '[', ']', '\n',
    0, 'a', 's', 'd', 'f', 'g', 'h', 'j', 'k', 'l', ';', '\'', '`',
    0, '\\', 'z', 'x', 'c', 'v', 'b', 'n', 'm', ',', '.', '/', 0,
    '*', 0, ' ', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    '-', 0, 0, 0, '+', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};

// Keyboard scan code mapping (US layout) - Shifted keys
const char scancode_to_ascii_shifted[128] = {
    0, 27, '!', '@', '#', '$', '%', '^', '&', '*', '(', ')', '_', '+', '\b',
    '\t', 'Q', 'W', 'E', 'R', 'T', 'Y', 'U', 'I', 'O', 'P', '{', '}', '\n',
    0, 'A', 'S', 'D', 'F', 'G', 'H', 'J', 'K', 'L', ':', '"', '~',
    0, '|', 'Z', 'X', 'C', 'V', 'B', 'N', 'M', '<', '>', '?', 0,
    '*', 0, ' ', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    '-', 0, 0, 0, '+', 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
};

// ISR symbols provided by assembly stubs
extern "C" void isr_timer();
extern "C" void isr_keyboard();
#if defined(__x86_64__)
extern "C" void isr_core();
extern "C" void isr_stray();
#endif

// Handlers array and APIs (shared interface)
typedef void (*handler_t)(void);
// Padded to its own page so seal() can make it read-only with the IDT.
handler_t irq_handlers[4096 / sizeof(handler_t)] __attribute__((aligned(4096))) = { 0 };
static volatile uint32_t g_timer_ticks = 0, g_tickMs = 1;
// Set true once we have observed the PIT IRQ0 advance g_timer_ticks. Until then
// idle paths must busy-wait instead of HLT, because a machine that never raises
// IRQ0 would otherwise HLT forever and appear frozen.
static volatile bool g_timer_live = false;
static const uint32_t PIT_HZ = 1000;
static uint16_t g_code_selector = 0x08;

static uint16_t currentCodeSelector() {
    uint16_t cs;
    asm volatile("mov %%cs, %0" : "=r"(cs));
    return cs;
}

Interrupts::Interrupts() {}

#if defined(__x86_64__)
static void setIDTEntry64(int index, void* handler, uint8_t flags) {
    uint64_t addr = (uint64_t)handler;
    idt64[index].offset_low  = (uint16_t)(addr & 0xFFFF);
    idt64[index].selector    = g_code_selector; // current kernel code segment
    idt64[index].ist         = 0;        // no IST
    idt64[index].type_attr   = flags;    // 0x8E: present, int gate
    idt64[index].offset_mid  = (uint16_t)((addr >> 16) & 0xFFFF);
    idt64[index].offset_high = (uint32_t)((addr >> 32) & 0xFFFFFFFF);
    idt64[index].zero        = 0;
}
#else
static void setIDTEntry32(int index, uint32_t handler, uint8_t flags) {
    idt32[index].offset_low  = (uint16_t)(handler & 0xFFFF);
    idt32[index].selector    = g_code_selector;
    idt32[index].zero        = 0;
    idt32[index].type_attr   = flags;    // 0x8E: present, int gate
    idt32[index].offset_high = (uint16_t)((handler >> 16) & 0xFFFF);
}
#endif

void Interrupts::setupIDT() {
#if defined(__x86_64__)
    for (int i = 0; i < 256; i++) {
        setIDTEntry64(i, nullptr, 0);
    }
    idtDesc64.limit = sizeof(idt64) - 1;
    idtDesc64.base  = (uint64_t)&idt64;
#else
    for (int i = 0; i < 256; i++) {
        setIDTEntry32(i, 0, 0);
    }
    idtDesc32.limit = 256 * sizeof(IDTEntry32) - 1;
    idtDesc32.base  = (uint32_t)&idt32;
#endif
}

void Interrupts::remapPIC() {
    outb(0x20, 0x11);
    outb(0xA0, 0x11);
    outb(0x21, 0x20);
    outb(0xA1, 0x28);
    outb(0x21, 0x04);
    outb(0xA1, 0x02);
    outb(0x21, 0x01);
    outb(0xA1, 0x01);
    // Enable IRQ0 (PIT timer) and IRQ1 (keyboard).
    outb(0x21, 0xFC);
    outb(0xA1, 0xFF);
}

void Interrupts::loadIDT() {
#if defined(__x86_64__)
    asm volatile("lidt %0" : : "m"(idtDesc64));
#else
    asm volatile("lidt %0" : : "m"(idtDesc32));
#endif
}

void Interrupts::enable() { asm volatile("sti"); }
void Interrupts::disable() { asm volatile("cli"); }

void Interrupts::registerHandler(uint8_t irq, void (*handler)(void)) {
    irq_handlers[irq] = handler;
}

bool Interrupts::seal() {
#if defined(__x86_64__)
    uintptr_t idt = reinterpret_cast<uintptr_t>(idt64);
#else
    uintptr_t idt = reinterpret_cast<uintptr_t>(idt32);
#endif
    uintptr_t table = reinterpret_cast<uintptr_t>(irq_handlers);
    bool ok = sealKernelPages(idt, idt + 4096) && sealKernelPages(table, table + 4096);
    if (ok) markIdtSealed();
    Serial::writeString(ok ? "[kernel] IDT and IRQ table sealed read-only\n"
                           : "[kernel] WARNING: could not seal IDT\n");
    return ok;
}

static void initPIT(uint32_t divisor = 1193182u / PIT_HZ) {
    outb(0x43, 0x36); // channel 0, low/high byte, mode 3 square wave
    outb(0x40, static_cast<uint8_t>(divisor & 0xFF));
    outb(0x40, static_cast<uint8_t>((divisor >> 8) & 0xFF));
}

void consolePush(Console* c, char key) {
    if (key == 0) return;
    uint8_t next = static_cast<uint8_t>(c->head + 1);
    if (next == c->tail) return; // full: drop the newest key
    c->keys[c->head] = key;
    c->head = next;
}
static void enqueueKey(char key) { consolePush(g_front, key); }

// Control characters 1-26 as key codes. Some already have a meaning as editing
// keys; the rest move up to KEY_CTRL so they never collide with SpecialKey.
static char controlKey(char c) {
    switch (c) {
        case 1: return KEY_HOME;          // ^A
        case 5: return KEY_END;           // ^E
        case 8: return '\b';
        case 9: return '\t';
        case 10: if (g_front->web) return static_cast<char>(KEY_CTRL + c); return '\n'; // ^J: a new line in a terminal, the downloads in the browser
        case 13: return '\n';
        default: return static_cast<char>(KEY_CTRL + c);
    }
}

bool keyCtrl() { return ctrl_pressed; }
bool keyShift() { return shift_pressed; }
bool keyCaps() { return caps_lock; }
uint8_t keyLights() { return static_cast<uint8_t>((num_lock ? 2 : 0) | (caps_lock ? 4 : 0)); }
uint32_t keyTyped() { return g_typedMs; }
void allowSuspend(bool on) { Console* c = console(); if (taskCurrent() == c->foreground) { c->maySuspend = on; c->suspend = false; } }
// Only where the task holds nothing that others need.
static void suspendIfAsked() {
    Task* t = taskCurrent();
    Console* c = console();
    if (!c->suspend || t != c->foreground || t->held || g_noSwitch) return;
    c->suspend = false;
    shellSuspend();
}

void pushKey(char key) {
    if (key == static_cast<char>(KEY_CTRL + 26) && g_front->maySuspend && !g_front->web) { g_front->suspend = true; return; }
    if (key == static_cast<char>(KEY_CTRL + 3)) g_front->interrupted = true;
    enqueueKey(key);
}
void serialKey(char c) {
    // Terminals send ESC [ A for arrows and so on.
    static uint8_t state = 0;
    static char number = 0;
    if (state == 1) { state = (c == '[' || c == 'O') ? 2 : 0; number = 0; if (state) return; }
    if (state == 2) {
        if (c >= '0' && c <= '9') { number = c; return; }
        state = 0;
        switch (c) {
            case 'A': pushKey(KEY_UP); return;
            case 'B': pushKey(KEY_DOWN); return;
            case 'C': pushKey(KEY_RIGHT); return;
            case 'D': pushKey(KEY_LEFT); return;
            case 'H': pushKey(KEY_HOME); return;
            case 'F': pushKey(KEY_END); return;
            case '~': if (number == '3') pushKey(KEY_DEL); if (number == '5') pushKey(KEY_PGUP); if (number == '6') pushKey(KEY_PGDN); return;
            default: return;
        }
    }
    if (c & 0x80) return; // not ASCII; would collide with KEY_CTRL codes
    if (c == 27) { state = 1; return; }
    if (c == 127) pushKey('\b');
    else if (c > 0 && c < 32) pushKey(controlKey(c));
    else pushKey(c);
}

static void mousePut(uint8_t b);
static void mousePoll();
static volatile bool g_mouse = false, g_mouseAsked = false; // it works; the task waits for answers
static uintptr_t keysOff();
static void keysOn(uintptr_t flags);
bool g_drawing = false;
bool interruptRequested() {
    if (g_drawing) return false;        // neither other tasks nor the screen in the middle of a picture
    static uint32_t looked = 0; // asking the hardware takes microseconds, and loops call this for every line
    if (!g_timer_live || timerMillis() != looked) {
        looked = timerMillis();
        TaskShut shut;
        termTick();
        pollKeyboard();
        Serial::pollConsole();
        if (g_timer_live) taskSlice();
    }
    { TaskShut shut; suspendIfAsked(); }
    Task* t = taskCurrent();
    if (t && t->killed) return true;
    Console* c = console();
    if (t != c->foreground) return false; // background jobs do not own the keyboard
    return c->interrupted || c->closing || (g_background && keyWaiting());
}
void clearInterruptRequest() { console()->interrupted = false; }
void setBackgroundWork(bool on) { g_background = on; }
bool keyWaiting() { const Console* c = console(); return c->head != c->tail || (c->paste && c->paste[c->pasteAt]); } // typed or pasted

// Arrows and the keys around them; the number pad has the same ones without Num Lock.
static char movingKey(uint8_t scancode) {
    switch (scancode) {
        case 0x48: return KEY_UP;
        case 0x50: return KEY_DOWN;
        case 0x4B: return alt_pressed ? static_cast<char>(KEY_BACK) : ctrl_pressed ? static_cast<char>(KEY_WORD_LEFT) : static_cast<char>(KEY_LEFT);
        case 0x4D: return alt_pressed ? static_cast<char>(KEY_FORWARD) : ctrl_pressed ? static_cast<char>(KEY_WORD_RIGHT) : static_cast<char>(KEY_RIGHT);
        case 0x47: return KEY_HOME;
        case 0x4F: return KEY_END;
        case 0x49: return KEY_PGUP;
        case 0x51: return KEY_PGDN;
        case 0x53: return KEY_DEL;
        default:   return 0;
    }
}
// Together with the Windows key. arrow: with the E0 prefix.
static bool windowsKey(uint8_t scancode, bool arrow) {
    static const struct { uint8_t code; bool arrow; uint8_t what; } MAP[] = {
        {0x4B, true, DESK_LEFT}, {0x4D, true, DESK_RIGHT}, {0x48, true, DESK_UP}, {0x50, true, DESK_DOWN}, {0x20, false, DESK_SHOW}, {0x0F, false, DESK_ALL},
        {0x12, false, DESK_FILES}, {0x26, false, DESK_LOCK}, {0x14, false, DESK_TERMINAL}, {0x13, false, DESK_TERMINAL}, {0x30, false, DESK_WEB}, {0x17, false, DESK_SETTINGS}, {0x2F, false, DESK_CLIPS}, {0x31, false, DESK_NEWS}};
    win_used = true;
    if (scancode == 0x1F && shift_pressed) return deskKey(DESK_SHOTPART);
    if (scancode == 0x0D || scancode == 0x0C || scancode == 0x4E || scancode == 0x4A) { powerLight(g_power.light + (scancode == 0x0D || scancode == 0x4E ? 10 : -10)); return true; } // + and -: the screen brighter, darker
    for (auto& m : MAP) if (m.code == scancode && m.arrow == arrow) return deskKey(m.what);
    return false;
}

static bool processKeyboardScancode(uint8_t scancode) {
    if (powerResting() && !(scancode & 0x80)) { powerWake(); return false; } // the key only wakes it up
    static uint8_t skip = 0, lock = 0;  // of the Pause key; the lock key that is held down
    if (scancode == 0xFA) { g_lightHeard = true; return false; } // no key has this number
    if (skip) { skip--; return false; }
    if (scancode == 0xE1) { skip = 2; return false; }
    if (scancode == 0xE0) {
        extended_scancode = true;
        return false;
    }

    // Extended (0xE0-prefixed) keys: arrows, navigation cluster, keypad nav.
    // Map the make codes to special sentinels; ignore the 0x80 release variants.
    if (extended_scancode) {
        extended_scancode = false;
        if (scancode == 0x1D || scancode == 0x9D) ctrl_pressed = scancode == 0x1D; // right Ctrl
        if (scancode == 0x5B || scancode == 0x5C) { if (!win_pressed) win_used = false; win_pressed = true; return false; }
        if (scancode == 0xDB || scancode == 0xDC) { if (win_pressed && !win_used) deskKey(DESK_MENU); win_pressed = false; return false; } // alone
        if (scancode == 0xB8) { alt_pressed = false; if (tabbing) { tabbing = false; deskKey(DESK_SWITCHED); } } // right Alt
        if (win_pressed && !(scancode & 0x80) && scancode != 0x2A && scancode != 0x36 && windowsKey(scancode, true)) return false;
        if (scancode == 0x5D) { deskKey(DESK_CONTEXT); return false; } // the Menu key
        if (scancode == 0x49 && shift_pressed) { deskKey(DESK_BACK); return false; }
        if (scancode == 0x51 && shift_pressed) { deskKey(DESK_FORWARD); return false; }
        if (scancode & 0x80) {
            return false;
        }
        char special = movingKey(scancode);
        if (!special) switch (scancode) {
            case 0x1C: special = '\n';      break; // keypad Enter
            case 0x35: special = '/';       break;
            case 0x37: deskKey(alt_pressed ? DESK_SHOTWIN : shift_pressed ? DESK_SHOTPART : DESK_SHOT); return false; // PrtSc
            case 0x30: soundVolume(g_volume + 5, false); return false; // the keys for loudness
            case 0x2E: soundVolume(g_volume - 5, g_mute); return false;
            case 0x20: soundVolume(g_volume, !g_mute); return false;
            case 0x22: deskKey(DESK_PLAY); return false; // the keys for music
            case 0x19: deskKey(DESK_SONG_NEXT); return false;
            case 0x10: deskKey(DESK_SONG_BEFORE); return false;
            case 0x24: deskKey(DESK_SONG_STOP); return false;
            case 0x54: powerLight(g_power.light + 5); return false; // brightness of USB keyboards: see hid.hpp
            case 0x55: powerLight(g_power.light - 5); return false;
            default:   return false;
        }
        enqueueKey(special);
        return true;
    }

    if (scancode == 0x2A || scancode == 0x36) {
        shift_pressed = true;
        return false;
    }
    if (scancode == 0xAA || scancode == 0xB6) {
        shift_pressed = false;
        return false;
    }
    if (scancode == 0x1D || scancode == 0x9D) {
        ctrl_pressed = scancode == 0x1D;
        return false;
    }
    if (scancode == 0x38 || scancode == 0xB8) {
        alt_pressed = scancode == 0x38;
        if (!alt_pressed && tabbing) { tabbing = false; deskKey(DESK_SWITCHED); }
        return false;
    }
    if (win_pressed && !(scancode & 0x80) && windowsKey(scancode, false)) return false;
    if (tabbing && scancode == 0x01) { tabbing = false; deskKey(DESK_UNSWITCH); return false; } // Alt+Tab, Esc
    if (scancode == 0x44 && shift_pressed) { deskKey(DESK_CONTEXT); return false; }  // Shift+F10
    if (scancode == 0x57) { deskKey(DESK_FULL); return false; }                       // F11
    if (ctrl_pressed && shift_pressed && scancode == 0x01 && deskKey(DESK_TASKS)) return false; // Ctrl+Shift+Esc
    if (ctrl_pressed && scancode == 0x0F && deskKey(shift_pressed ? DESK_BEFORE : DESK_NEXT)) return false; // Ctrl+Tab
    if (ctrl_pressed && scancode == 0x14 && deskKey(DESK_NEW)) return false;          // Ctrl+T
    if (ctrl_pressed && alt_pressed && scancode == 0x26 && deskKey(DESK_LOCK)) return false; // Ctrl+Alt+L
    if (alt_pressed && !ctrl_pressed && scancode >= 0x02 && scancode < 0x02 + CONSOLES && deskKey(DESK_TAB + scancode - 0x02)) return false;
    if (alt_pressed && scancode == 0x0F && deskKey(shift_pressed ? DESK_SWITCHBACK : DESK_SWITCH)) { tabbing = true; return false; } // Alt+Tab
    if (scancode == 0x54) { deskKey(DESK_SHOTWIN); return false; }                    // Alt+PrtSc
    if (alt_pressed && scancode == 0x3E && deskKey(DESK_CLOSE)) return false;         // Alt+F4
    if (scancode == 0x3C && g_front == &g_deskKeys) { enqueueKey(static_cast<char>(KEY_NAME)); return true; } // F2
    if (g_front->web && (scancode == 0x58 || (ctrl_pressed && shift_pressed && scancode == 0x17))) { enqueueKey(static_cast<char>(KEY_TOOLS)); return true; } // F12, Ctrl+Shift+I
    if (scancode == 0x3A || scancode == 0x45) { // a key held down repeats itself, the lock changes once
        if (lock != scancode) { if (scancode == 0x3A) caps_lock = !caps_lock; else num_lock = !num_lock; }
        lock = scancode;
        return false;
    }
    if (scancode == (lock | 0x80)) lock = 0;
    if (scancode & 0x80) {
        return false;
    }

    g_typedMs = timerMillis();
    char key = shift_pressed ? scancode_to_ascii_shifted[scancode]
                             : scancode_to_ascii[scancode];
    if (scancode >= 0x47 && scancode <= 0x53 && scancode != 0x4A && scancode != 0x4E) // the number pad
        key = num_lock && !shift_pressed ? "789-456+1230."[scancode - 0x47] : movingKey(scancode);
    if (ctrl_pressed && (scancode == 0x0D || scancode == 0x4E)) key = static_cast<char>(KEY_BIGGER);
    if (ctrl_pressed && (scancode == 0x0C || scancode == 0x4A)) key = static_cast<char>(KEY_SMALLER);
    if (ctrl_pressed && scancode == 0x0B) key = static_cast<char>(KEY_USUAL);
    char lower = static_cast<char>(key | 0x20);
    if (lower >= 'a' && lower <= 'z') {
        if (ctrl_pressed) {
            pushKey(controlKey(static_cast<char>(lower & 0x1F)));
            return true;
        }
        if (caps_lock) key = static_cast<char>(key ^ 0x20);
    }
    enqueueKey(key);
    return key != 0;
}

void Interrupts::init() {
    g_code_selector = currentCodeSelector();
    setupIDT();
    remapPIC();
#if defined(__x86_64__)
    bool own = faultStack();
    for (int i = 0; i < 32; i++) if (void* at = faultEntry(i)) { setIDTEntry64(i, at, 0x8E); if (own) idt64[i].ist = 1; }
    setIDTEntry64(0x20, (void*)isr_timer, 0x8E);
    setIDTEntry64(0x21, (void*)isr_keyboard, 0x8E);
    setIDTEntry64(WAKE_VECTOR, (void*)isr_core, 0x8E);
    setIDTEntry64(0xFF, (void*)isr_stray, 0x8E);
#else
    for (int i = 0; i < 32; i++) if (void* at = faultEntry(i)) setIDTEntry32(i, (uint32_t)at, 0x8E);
    setIDTEntry32(0x20, (uint32_t)isr_timer, 0x8E);
    setIDTEntry32(0x21, (uint32_t)isr_keyboard, 0x8E);
#endif
    initPIT();
    loadIDT();
    // Do not enable interrupts here; let kernel enable after terminal init
}

// C++ handlers invoked by the ISR stubs
extern "C" void isr_timer_handler() {
    const uint32_t before = g_timer_ticks;
    g_timer_ticks = before + g_tickMs;
#if defined(__x86_64__)
    if (g_cageClock) g_cageClock->ms = g_timer_ticks;
#endif
    // Re-arm kernel write-protection once per second (1000 Hz PIT) so a
    // transient ring-0 exploit that clears CR0.WP gets undone automatically.
    if ((g_timer_ticks ^ before) >> 10) {
        rearmKernelMemoryProtection();
    }
    if (irq_handlers[0]) irq_handlers[0]();
    soundTimer();
    cpuTimerDone();
    outb(0x20, 0x20);
}

static volatile int g_setupByte = -1;   // read by mousePort(); its interrupt comes later and finds the same byte again
extern "C" void isr_keyboard_handler() {
    // Keep the ISR minimal: read the scancode, enqueue any resulting key, ack.
    // All echoing/editing happens later in the main loop when it drains the
    // queue. Doing slow VGA/serial work here previously allowed reentrancy and
    // produced duplicate characters.
    uint8_t status = inb(0x64), scancode = inb(0x60);
    const int setup = g_setupByte;
    g_setupByte = -1;
    if (setup == scancode && !(status & 1)) {}                         // no key
    else if (status != 0xFF && (status & 0x21) == 0x21) mousePut(scancode); // the mouse was faster than the key
    else {
        g_keyboard_irq_scancodes++;
        g_keyboard_irq_seen = true;
        processKeyboardScancode(scancode);
    }
    outb(0x20, 0x20);
}

char getLastKey() {
    Console* c = console();
    if (c->head != c->tail) {
        char k = c->keys[c->tail];
        c->tail = static_cast<uint8_t>(c->tail + 1);
        return k;
    }
    if (c->paste) {
        if (char k = c->paste[c->pasteAt]) { c->pasteAt++; return k; }
        kfree(c->paste);
        c->paste = nullptr;
    }
    return 0;
}

void keyboardScancode(uint8_t code) { processKeyboardScancode(code); }

// The lights of a keyboard at the PS/2 port, also of those built into laptops: ED, then
// which ones; it confirms each byte with FA. One step at a time, nobody waits for it.
static void showLights() {
    static uint8_t shown = 0xFF, asked = 0, step = 0, failed = 0;
    static uint32_t since = 0;
    const uint8_t want = keyLights();
    if (step && g_lightHeard) {
        if (step == 2) { shown = asked; step = 0; failed = 0; return; }
    } else if (step) {
        if (timerMillis() - since < 300) return;
        step = 0;
        if (++failed >= 3) { failed = 0; shown = want; } // it has none
        return;
    } else if (want == shown || !g_timer_live) return;
    uintptr_t flags = keysOff();
    const uint8_t status = inb(0x64);
    if (status != 0xFF && !(status & 3)) {
        g_lightHeard = false;
        since = timerMillis();
        if (!step) asked = want;
        outb(0x60, step ? asked : 0xED);
        step++;
    } else if (status == 0xFF) { shown = want; step = 0; }
    keysOn(flags);
}

bool pollKeyboard() {
    usbPoll();
    mousePoll();
    if (!g_mouseAsked) showLights();
    // Once IRQ1 works, the ISR owns the data port; polling would double-read.
    if (g_keyboard_irq_seen) {
        return false;
    }

    bool handled = false;
    // Drain a small burst. USB legacy emulation can deposit several translated
    // Set-1 scancodes without reliably raising IRQ1 after a GRUB boot.
    for (int i = 0; i < 16; i++) {
        uint8_t status = inb(0x64);
        if ((status & 0x01) == 0) {
            break;
        }
        // If AUX is set, this byte belongs to a PS/2 mouse.
        if (status & 0x20) {
            mousePut(inb(0x60));
            continue;
        }
        uint8_t scancode = inb(0x60);
        g_keyboard_polled_scancodes++;
        if (processKeyboardScancode(scancode)) {
            handled = true;
        }
    }
    // The main loop drains the queue; do not process here.
    return handled;
}

// ---------------------------------------------------------------------------
// PS/2 mouse or touchpad. Its bytes are fetched by polling: there is always
// somebody waiting for keys, and the interrupt line stays off. Whoever reads the
// port puts them into g_mouseIn. A touchpad can be slow, busy with a finger or
// asleep when we first ask, so a task keeps asking until it answers.
// ---------------------------------------------------------------------------
static bool g_mouseWheel = false, g_mousePad = false; // g_mousePad: it tells where the fingers are
static volatile uint8_t g_mouseIn[64], g_mouseHead = 0, g_mouseTail = 0;
static uint8_t g_mousePart[4], g_mouseParts = 0;
static uint32_t g_mouseMs = 0;
static void taskSleep(uint32_t ms) { for (uint32_t t = timerMillis(); timerMillis() - t < ms;) cpuRelax(); }
static uintptr_t keysOff() {
    uintptr_t flags;
    asm volatile("pushf; pop %0; cli" : "=r"(flags) : : "memory"); // the key interrupt reads the same port
    return flags;
}
static void keysOn(uintptr_t flags) { if (flags & 0x200) asm volatile("sti" : : : "memory"); }
static void mousePut(uint8_t b) {
    uintptr_t flags = keysOff();
    uint8_t next = (g_mouseHead + 1) & 63;
    if (next != g_mouseTail) { g_mouseIn[g_mouseHead] = b; g_mouseHead = next; }
    keysOn(flags);
}
static int mouseTake() {
    uintptr_t flags = keysOff();
    int b = -1;
    if (g_mouseTail != g_mouseHead) { b = g_mouseIn[g_mouseTail]; g_mouseTail = (g_mouseTail + 1) & 63; }
    keysOn(flags);
    return b;
}
static void mouseByte(uint8_t b) {
    if (g_mousePad) {
        const bool strange = touchPs2Byte(b);
        g_mouseMs = timerMillis();
        if (g_mouseParts > 2) g_mouseParts = 0;
        if (strange && b == 0xAA) { g_mousePart[0] = b; g_mouseParts = 1; } // it starts anew?
        else if (g_mouseParts == 1 && !b) { g_mousePart[1] = b; g_mouseParts = 2; }
        else g_mouseParts = 0;
        return;
    }
    if (timerMillis() - g_mouseMs > 100) g_mouseParts = 0; // out of step: start again
    g_mouseMs = timerMillis();
    if (!g_mouseParts && !(b & 8)) return;
    g_mousePart[g_mouseParts++] = b;
    if (g_mouseParts < (g_mouseWheel ? 4 : 3)) return;
    g_mouseParts = 0;
    const uint8_t* p = g_mousePart;
    if (p[0] & 0xC0) return; // overflow
    int wheel = g_mouseWheel ? static_cast<int8_t>(static_cast<uint8_t>(p[3] << 4)) >> 4 : 0;
    deskMouse(p[1] - (p[0] & 0x10 ? 256 : 0), (p[0] & 0x20 ? 256 : 0) - p[2], p[0] & 7, -wheel);
}
static void mousePoll() {
    for (int i = 0; i < 16 && g_keyboard_irq_seen; i++) { // else pollKeyboard() does it
        uintptr_t flags = keysOff();
        uint8_t status = inb(0x64);
        bool mine = status != 0xFF && (status & 0x21) == 0x21;
        if (mine) mousePut(inb(0x60));
        keysOn(flags);
        if (!mine) break;
    }
    if (g_mouseAsked) return;
    touchTick();
    for (int b; (b = mouseTake()) >= 0;) if (g_mouse) mouseByte(static_cast<uint8_t>(b));
}
// The next byte from the mouse, or -1.
static int mouseHear(uint32_t ms) {
    for (uint32_t t = timerMillis();;) {
        pollKeyboard();
        int b = mouseTake();
        if (b >= 0) return b;
        if (timerMillis() - t >= ms) return -1;
        taskSleep(1);
    }
}
static bool portFree() { // it takes a byte within some 20 ms
    for (int i = 0; i < 20000; i++) if (!(inb(0x64) & 2)) return true;
    return false;
}
// Movements that were still on their way may come before the answer.
static bool mouseTell(uint8_t b) {
    for (int tries = 0; tries < 3; tries++) {
        while (mouseTake() >= 0) {}
        uintptr_t flags = keysOff();
        bool sent = portFree();
        if (sent) { outb(0x64, 0xD4); sent = portFree(); }
        if (sent) outb(0x60, b);
        keysOn(flags);
        if (!sent) return false;
        int a = -1;
        for (int i = 0; i < 40 && (a = mouseHear(250)) >= 0 && a != 0xFA && a != 0xFE; i++) {}
        if (a == 0xFA) return true;
        if (a < 0) return false;
    }
    return false;
}
// Switches the second port and its clock on.
static void mousePort() {
    uintptr_t flags = keysOff();
    if (portFree()) outb(0x64, 0xA8);
    int setup = -1;
    if (portFree() && !(inb(0x64) & 1)) { // a key that waits there would be taken for the answer
        outb(0x64, 0x20);
        for (int i = 0; i < 20000 && setup < 0; i++) {
            uint8_t s = inb(0x64);
            if (!(s & 1)) continue;
            uint8_t b = inb(0x60);
            if (s & 0x20) mousePut(b); else g_setupByte = setup = b;
        }
    }
    if (setup >= 0 && setup & 0x20 && portFree()) {
        outb(0x64, 0x60);
        if (portFree()) outb(0x60, static_cast<uint8_t>(setup & ~0x20));
    }
    keysOn(flags);
}
static bool mouseSetup(bool reset) {
    mousePort();
    if (reset) {
        if (!mouseTell(0xFF)) return false;
        int b;
        while ((b = mouseHear(1500)) >= 0 && b != 0xAA) {}
        if (b < 0) return false;
        mouseHear(100); // its number
    } else mouseTell(0xF5); // quiet, please
    if (!mouseTell(0xF6)) return false;
    static const Ps2 PORT = {mouseTell, mouseHear};
    if ((g_mousePad = touchPs2Start(PORT))) return true;
    if (!mouseTell(0xF6)) return false;
    static const uint8_t KNOCK[] = {0xF3, 200, 0xF3, 100, 0xF3, 80}; // asks for a wheel
    for (uint8_t k : KNOCK) mouseTell(k);
    g_mouseWheel = mouseTell(0xF2) && mouseHear(100) == 3;
    return mouseTell(0xF4);
}
static void mouseTask(void*) {
    for (uint32_t tries = 0;; tries++) {
        g_mouseAsked = true;
        bool ok = mouseSetup(tries & 1);
        g_mouseParts = 0;
        g_mouse = ok;
        g_mouseAsked = false;
        if (ok) {
            Serial::writeString(tries ? "[mouse] PS/2 mouse ready, not at the first try\n" : "[mouse] PS/2 mouse ready\n");
            // One that starts anew by itself says AA 00 and then is silent.
            while (!(g_mouseParts == 2 && g_mousePart[0] == 0xAA && !g_mousePart[1] && timerMillis() - g_mouseMs > 200)) taskSleep(500);
            Serial::writeString("[mouse] the mouse started anew\n");
            tries = 0;
        } else if (!tries) {
            Serial::writeString("[mouse] no answer from a PS/2 mouse yet; asking again\n");
        }
        taskSleep(tries < 6 ? 500 : 10000);
    }
}
void mouseStart() {
    if (!g_touchOff) touchI2cStart();
    if (!g_timer_live || inb(0x64) == 0xFF) { Serial::writeString("[mouse] this machine has no PS/2 port\n"); return; }
    taskStart(mouseTask, nullptr, "mouse", 16u << 10);
}

void rebootMachine() {
    AcpiPlan plan;
    acpiPlan(plan);
    resetComputer(plan);
}
void resetComputer(const AcpiPlan& plan) { // touches no variables: memory may be erased already
    asm volatile("cli");
    acpiReset(plan);
    for (int i = 0; i < 100000 && (inb(0x64) & 2); i++) {}
    outb(0x64, 0xFE);                    // keyboard controller reset line
    for (volatile int i = 0; i < 1000000; i = i + 1) {}
    outb(0xCF9, 0x06);                   // chipset reset
    for (;;) asm volatile("hlt");
}

uint32_t keyboardPolledScancodes() { return g_keyboard_polled_scancodes; }
uint32_t keyboardIrqScancodes() { return g_keyboard_irq_scancodes; }
uint32_t timerTicks() { return g_timer_ticks; }
uint32_t timerMillis() { return g_timer_ticks; }
void timerSlow(bool on) {
    const uint32_t ms = on ? 50 : 1;
    asm volatile("cli");
    if (!cpuTimerSlow(ms)) initPIT(1193182u * ms / 1000);
    g_tickMs = ms;
    asm volatile("sti");
}

bool timerInterruptsLive() { return g_timer_live; }

void calibrateTimerLiveness() {
    // Must run with interrupts enabled. Busy-wait a bounded number of PAUSE
    // spins and watch for the PIT IRQ0 to advance the tick counter. At 1000 Hz
    // a working timer ticks within ~1 ms, far inside this budget. If nothing
    // advances we leave g_timer_live false and keep busy-waiting everywhere.
    uint32_t start = g_timer_ticks;
    for (volatile uint32_t i = 0; i < 3000000u; ++i) {
        asm volatile("pause");
        if (g_timer_ticks != start) { g_timer_live = true; return; }
    }
    g_timer_live = cpuTimerStart();
}

void cpuRelax() {
    TaskShut shut;
    termTick();
    suspendIfAsked();
    if (g_timer_live) {
        // Let another task run, or sleep until the next interrupt (the PIT
        // fires every 1 ms) when all of them are waiting.
        taskPause();
    } else {
        taskYield();
        soundTimer();
        // No confirmed timer IRQ: keep polling responsive without a tight spin.
        for (volatile int spin = 0; spin < 2000; ++spin) {
            asm volatile("pause");
        }
    }
}

void pitSleepMs(uint32_t ms) {
    uint32_t start = timerMillis();
    if (g_timer_live) {
        // Timer IRQ confirmed: halt between ticks so a multi-second boot
        // animation costs ≈0% CPU instead of spinning a core flat out.
        while (timerMillis() - start < ms) {
            asm volatile("sti; hlt");
        }
        return;
    }
    // Fallback for boots that never deliver IRQ0 (some real UEFI/GRUB paths):
    // busy-wait with a guard so boot still progresses instead of freezing.
    uint32_t guard = 0;
    uint32_t max_guard = ms * 20u + 200u;
    while (timerMillis() - start < ms && guard < max_guard) {
        for (volatile uint32_t spin = 0; spin < 50000u; ++spin) {
            asm volatile("pause");
        }
        ++guard;
    }
}
