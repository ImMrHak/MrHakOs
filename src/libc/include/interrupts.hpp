#ifndef _LIBC_INTERRUPTS_H
#define _LIBC_INTERRUPTS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

class Interrupts{
    private:
    public:
    // Constructor
    Interrupts();

    // Interrupts methods
    void init();
    void remapPIC();
    void loadIDT();
    void setupIDT();
    void enable();
    void disable();
    // Make the IDT and IRQ handler table read-only. Call once every handler is
    // registered; a later registerHandler() would fault.
    bool seal();
    void registerHandler(uint8_t irq, void (*handler)(void));
};

// Special (non-ASCII) key codes delivered through the keyboard queue. They use
// otherwise-unused control byte values so they never collide with typed text.
enum SpecialKey {
    KEY_UP    = 0x11,
    KEY_DOWN  = 0x12,
    KEY_LEFT  = 0x13,
    KEY_RIGHT = 0x14,
    KEY_HOME  = 0x15,
    KEY_END   = 0x16,
    KEY_PGUP  = 0x17,
    KEY_PGDN  = 0x18,
    KEY_DEL   = 0x7F,
    KEY_CTRL  = 0x80, // KEY_CTRL + n is Ctrl plus the n-th letter
    KEY_BIGGER = 0xA1, KEY_SMALLER, KEY_USUAL, // Ctrl with + - 0
    KEY_WORD_LEFT, KEY_WORD_RIGHT,             // Ctrl with an arrow
    KEY_BACK, KEY_FORWARD,                     // Alt with an arrow
    KEY_RESIZED,                               // the terminal has another size: draw again
    KEY_NAME,                                  // F2, only for the desktop
    KEY_TOOLS                                  // F12, only for the browser
};

char getLastKey();
bool keyWaiting();
void pushKey(char key);
void keyboardScancode(uint8_t code); // PC set 1, from any kind of keyboard
void serialKey(char c); // one byte from the serial console
// True once Ctrl+C was pressed. Long operations check this and give up.
bool interruptRequested();
extern bool g_drawing;                      // the desktop is being drawn: interruptRequested() does nothing
void clearInterruptRequest();
// While on, Ctrl+Z stops the foreground command instead of being a key.
void allowSuspend(bool on);
// While on, any key press also counts as an interrupt, so that work done while
// the prompt is idle never makes the user wait.
void setBackgroundWork(bool on);
uint8_t keyLights();                // which locks are on, as a PS/2 keyboard wants to hear it: 2 Num, 4 Caps
uint32_t keyTyped();                // when a letter was typed last
void mouseStart();                  // look for a PS/2 mouse
void rebootMachine() __attribute__((noreturn)); // at once, for a system that is broken; else eraseMemory
struct AcpiPlan;
void resetComputer(const AcpiPlan& plan) __attribute__((noreturn));
// Poll the i8042/8042-compatible keyboard data port. This is important on
// real hardware/GRUB boots where USB legacy keyboard emulation may place USB
// HID keystrokes in the PS/2-compatible controller but IRQ1 is not delivered.
// No-op once a real IRQ1 has been seen, so the ISR and poller never both drain
// the same scancode (which previously produced duplicate characters).
bool pollKeyboard();
uint32_t keyboardPolledScancodes();
uint32_t keyboardIrqScancodes();
uint32_t timerTicks();
uint32_t timerMillis();
void timerSlow(bool on); // 20 interrupts a second instead of 1000, while the computer sleeps
void pitSleepMs(uint32_t ms);

// One-time probe (run after interrupts are enabled) that checks whether the PIT
// IRQ0 actually advances the tick counter on this machine. Some real UEFI/GRUB
// boots never deliver legacy IRQ0, in which case HLT-based idling would freeze.
void calibrateTimerLiveness();
// True once calibrateTimerLiveness() has confirmed IRQ0 is being delivered.
bool timerInterruptsLive();
// Idle hand-off for spin loops: halts the CPU until the next interrupt when the
// timer IRQ is live (≈0% CPU), or falls back to a short PAUSE spin otherwise so
// keyboard polling stays responsive on machines without a working IRQ0.
void cpuRelax();

#ifdef __cplusplus
}
#endif

#endif // _LIBC_INTERRUPTS_H