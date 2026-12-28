#include <clock.hpp>
#include <interrupts.hpp>
#include <io.hpp>
#include <tor_verify.hpp>

static uint8_t cmos(uint8_t reg) {
    outb(0x70, reg);
    return inb(0x71);
}

static int64_t readRtc() {
    static const uint8_t regs[6] = {0x09, 0x08, 0x07, 0x04, 0x02, 0x00}; // y m d h m s
    uint8_t v[6], again[6];
    // Re-read until two passes agree, so an update in progress is never used.
    for (int attempt = 0; attempt < 50; attempt++) {
        for (int spin = 0; spin < 100000 && (cmos(0x0A) & 0x80); spin++) {}
        for (int i = 0; i < 6; i++) v[i] = cmos(regs[i]);
        for (int i = 0; i < 6; i++) again[i] = cmos(regs[i]);
        bool same = true;
        for (int i = 0; i < 6; i++) if (v[i] != again[i]) same = false;
        if (!same) continue;
        uint8_t mode = cmos(0x0B);
        bool pm = !(mode & 0x02) && (v[3] & 0x80);
        v[3] &= 0x7F;
        if (!(mode & 0x04)) for (int i = 0; i < 6; i++) v[i] = static_cast<uint8_t>((v[i] >> 4) * 10 + (v[i] & 0x0F));
        if (!(mode & 0x02)) v[3] = static_cast<uint8_t>(v[3] % 12 + (pm ? 12 : 0));
        char text[] = "2000-00-00 00:00:00";
        static const int at[6] = {2, 5, 8, 11, 14, 17};
        for (int i = 0; i < 6; i++) {
            text[at[i]] = static_cast<char>('0' + v[i] / 10 % 10);
            text[at[i] + 1] = static_cast<char>('0' + v[i] % 10);
        }
        return torParseTime(text);
    }
    return 0;
}

static int64_t g_base = 0;      // Unix milliseconds when timerMillis() was g_baseMs
static uint32_t g_baseMs = 0;
static ClockSource g_source = CLOCK_NONE;

int64_t clockUnixMillis() {
    if (g_source == CLOCK_NONE) {
        int64_t rtc = readRtc();
        if (!rtc) return 0;
        g_base = rtc * 1000;
        g_baseMs = timerMillis();
        g_source = CLOCK_RTC;
    }
    // Fold elapsed time in regularly: the millisecond counter wraps after 49 days.
    uint32_t now = timerMillis(), passed = now - g_baseMs;
    if (passed > 60000) { g_base += passed; g_baseMs = now; passed = 0; }
    return g_base + passed;
}
int64_t clockUnixTime() { return clockUnixMillis() / 1000; }

int g_clockZone = 0;
void clockSet(int64_t unixMillis, ClockSource source) {
    if (clockSource() == CLOCK_RTC && (source == CLOCK_NTP || source == CLOCK_TOR)) {
        int ahead = static_cast<int>((clockUnixMillis() - unixMillis) / 1000 / 60 > 0x7FFF ? 0x7FFF : (clockUnixMillis() - unixMillis) / 1000 / 60);
        int quarters = (ahead + (ahead < 0 ? -7 : 7)) / 15, off = ahead - quarters * 15;
        if (quarters >= -48 && quarters <= 56 && off >= -3 && off <= 3) g_clockZone = quarters * 15;
    }
    g_base = unixMillis;
    g_baseMs = timerMillis();
    g_source = source;
}
ClockSource clockSource() { clockUnixMillis(); return g_source; }
