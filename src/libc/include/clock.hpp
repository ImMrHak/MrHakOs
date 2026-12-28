#ifndef CLOCK_HPP
#define CLOCK_HPP
#include <stdint.h>

// System clock (UTC). It starts from the battery-backed PC clock and is then
// corrected from the network: see ntp.hpp, and torFetchDirectory for Tor mode.
enum ClockSource : uint8_t { CLOCK_NONE, CLOCK_RTC, CLOCK_TOR, CLOCK_NTP, CLOCK_MANUAL };
int64_t clockUnixTime();        // seconds; 0 if there is no usable clock
int64_t clockUnixMillis();
void clockSet(int64_t unixMillis, ClockSource source);
ClockSource clockSource();
// Minutes east of UTC, for showing times. Many PC clocks run in local time; once
// the network has told the real time, the difference is the time zone.
extern int g_clockZone;
inline int64_t clockLocal(int64_t unixTime) { return unixTime ? unixTime + g_clockZone * 60 : 0; }
#endif
