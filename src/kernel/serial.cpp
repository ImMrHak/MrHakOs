#include <serial.hpp>
#include <interrupts.hpp>
#include <io.hpp>

uint16_t Serial::basePort = 0x3F8;
bool Serial::initialized = false;
bool Serial::console = false;

// Ring buffer behind dmesg. Every line starts with a timestamp.
static const uint32_t LOG_SIZE = 32768;
static char g_log[LOG_SIZE];
static uint32_t g_logPos = 0;
static bool g_logWrapped = false, g_lineStart = true;
static void logPut(char c) {
    g_log[g_logPos++] = c;
    if (g_logPos == LOG_SIZE) { g_logPos = 0; g_logWrapped = true; }
}

static const char* HEX = "0123456789ABCDEF";

void Serial::init(uint16_t port) {
    basePort = port;

    // Disable interrupts while configuring COM1.
    outb(basePort + 1, 0x00);
    // Enable DLAB so divisor can be written.
    outb(basePort + 3, 0x80);
    // 38400 baud: divisor 3 for a 115200 baud base clock.
    outb(basePort + 0, 0x03);
    outb(basePort + 1, 0x00);
    // 8 data bits, no parity, one stop bit.
    outb(basePort + 3, 0x03);
    // Enable FIFO, clear RX/TX queues, 14-byte threshold.
    outb(basePort + 2, 0xC7);
    // IRQs enabled, RTS/DSR set.
    outb(basePort + 4, 0x0B);

    initialized = true;
    writeString("[serial] COM1 initialized\n");
}

bool Serial::isInitialized() {
    return initialized;
}

static bool serialTransmitEmpty(uint16_t port) {
    return (inb(port + 5) & 0x20) != 0;
}

void Serial::writeChar(char c) {
    if (g_lineStart) {
        char stamp[] = "[    0.000] ";
        uint32_t ms = timerMillis();
        for (int i = 9; i > 0; i--) {
            if (i == 6) continue;
            if (ms == 0 && i < 5) break;
            stamp[i] = static_cast<char>('0' + ms % 10);
            ms /= 10;
        }
        for (int i = 0; stamp[i]; i++) logPut(stamp[i]);
    }
    g_lineStart = c == '\n';
    logPut(c);
    // With a console on this port the log would be mixed into the session.
    if (initialized && !console) send(c);
}

void Serial::send(char c) {
    if (c == '\n') send('\r');
    static bool stuck = false; // nobody takes the letters at the other end: they are lost, but nobody waits for them
    for (uint32_t spin = 0; spin < (stuck ? 1u : 1000000u) && !serialTransmitEmpty(basePort); spin++) asm volatile("pause");
    stuck = !serialTransmitEmpty(basePort);
    if (!stuck) outb(basePort, static_cast<uint8_t>(c));
}

void Serial::rawWrite(const char* data, uint32_t len) { if (initialized) for (uint32_t i = 0; i < len; i++) send(data[i]); }
void Serial::consoleWrite(char c) { if (console) send(c); }

void Serial::pollConsole() {
    if (!initialized) return;
    for (int i = 0; i < 64; i++) {
        uint8_t status = inb(basePort + 5);
        if (status == 0xFF || !(status & 1)) return; // 0xFF: no such port
        char c = static_cast<char>(inb(basePort));
        if (!console) { console = true; }
        serialKey(c);
    }
}

void Serial::readLog(const char** a, uint32_t* aLen, const char** b, uint32_t* bLen) {
    *a = g_log + g_logPos; *aLen = g_logWrapped ? LOG_SIZE - g_logPos : 0;
    *b = g_log; *bLen = g_logPos;
}

void Serial::writeString(const char* str) {
    if (!str) {
        return;
    }
    for (int i = 0; str[i]; i++) {
        writeChar(str[i]);
    }
}

void Serial::writeHex8(uint8_t value) {
    writeChar(HEX[(value >> 4) & 0xF]);
    writeChar(HEX[value & 0xF]);
}

void Serial::writeHex16(uint16_t value) {
    writeHex8(static_cast<uint8_t>((value >> 8) & 0xFF));
    writeHex8(static_cast<uint8_t>(value & 0xFF));
}

void Serial::writeHex32(uint32_t value) {
    writeHex16(static_cast<uint16_t>((value >> 16) & 0xFFFF));
    writeHex16(static_cast<uint16_t>(value & 0xFFFF));
}
