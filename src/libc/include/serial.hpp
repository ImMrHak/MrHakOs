#ifndef SERIAL_HPP
#define SERIAL_HPP

#include <stdint.h>

class Serial {
public:
    static void init(uint16_t port = 0x3F8);
    static bool isInitialized();
    static void writeChar(char c);
    static void writeString(const char* str);
    // Kernel log kept in memory for dmesg: oldest text first, in two pieces.
    static void readLog(const char** a, uint32_t* aLen, const char** b, uint32_t* bLen);
    // Serial console. It wakes up when the first byte arrives, so an unused or
    // missing port costs nothing.
    static void pollConsole();
    static bool consoleActive() { return console; }
    static void consoleWrite(char c);
    static void rawWrite(const char* data, uint32_t len); // /dev/ttyS0: no timestamp, not in the log
    static void writeHex8(uint8_t value);
    static void writeHex16(uint16_t value);
    static void writeHex32(uint32_t value);

private:
    static uint16_t basePort;
    static bool initialized, console;
    static void send(char c);
};

#endif // SERIAL_HPP
