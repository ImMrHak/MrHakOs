#ifndef TEXT_HPP
#define TEXT_HPP

#include <stdarg.h>
#include <stdint.h>
#include <heap.hpp>

// Text helpers for everything that prints or parses.

// Small printf: %s %c %d %u %x %% with -, 0, width and .precision (for %s);
// %l prefixes 64-bit integers. Appends to b; false when b is full.
bool appendFormatV(Buffer& b, const char* fmt, va_list args);
bool appendFormat(Buffer& b, const char* fmt, ...) __attribute__((format(printf, 2, 3)));
// Same, into a fixed array. Always terminated.
void formatText(char* out, uint32_t cap, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
void formatTextV(char* out, uint32_t cap, const char* fmt, va_list args);

bool startsWith(const char* text, const char* prefix);
bool endsWith(const char* text, const char* suffix);
const char* findText(const char* hay, const char* needle);
bool sameNoCase(const char* a, const char* b);
char lowerChar(char c);
void copyText(char* out, uint32_t cap, const char* text);
// Whole-string decimal number up to max; false on anything else.
bool parseNumber(const char* text, uint32_t* out, uint32_t max = 0xFFFFFFFFu);
bool parseIpv4(const char* text, uint32_t* out);
bool parseIpv6Bytes(const char* text, uint8_t out[16]);
// "a.b.c.d" in one of eight rotating buffers, so several fit in one format call.
const char* ipText(uint32_t ip);

struct DateTime { int year, month, day, hour, minute, second, weekday; }; // month 1-12, 0 = Sunday
DateTime splitTime(int64_t unixTime);
int64_t joinTime(int year, int month, int day, int hour, int minute, int second);
extern const char* const WEEKDAYS[7];
extern const char* const MONTHS[12];

// 1536 -> "1.5K"
void humanSize(char* text, uint32_t cap, uint64_t bytes);

#endif
