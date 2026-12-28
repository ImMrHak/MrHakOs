#ifndef NTP_HPP
#define NTP_HPP

#include <stdint.h>

// Network time that cannot be forged on the way. NTP packets are authenticated
// with NTS (RFC 8915): keys come from a TLS 1.3 session with the time server.
// Where that port is blocked, the Date header of verified HTTPS sites is used,
// which is good to a second. Two servers must agree either way. In Tor mode only
// the second method is used, through the circuit.
struct NtpResult {
    int asked, answered, agreed;
    int64_t offsetMs;           // correction that was applied
    char server[40];
    bool https;                 // the fallback was used
    const char* error;          // null on success
};
bool ntpSync(NtpResult* result);
int64_t ntpLastSync();          // Unix time, 0 = never
int64_t buildTime();            // the clock can never truly be before this
// Set the clock now if that has not happened yet. Called before the first
// verified direct connection, so nothing is sent before the user goes online.
void timeEnsure();

#endif
