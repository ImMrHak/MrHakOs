#ifndef TORMODE_HPP
#define TORMODE_HPP

#include <stdint.h>
#include <heap.hpp>
#include <tls.hpp>
#include <tor.hpp>

// Tor mode: circuits, exits and streams as the rest of the system sees them.
// While it is active every connection must go through here: there is no fallback
// to a direct one. Several streams, from several jobs, can be open at once.
extern bool g_torOnce;           // Tor for one command while the mode is off
bool torModeOn();                // switched on for the whole system, not only for one browser or command
extern bool g_torQuiet;          // task-local: no progress text on the terminal
// Not 0: use a circuit that only tasks with the same number use. The highest
// eight bits say who asks, for torModeForget().
extern uint32_t g_torSite;
void torModeForget(uint8_t owner);
void torModeBrowser(bool on);    // a browser opened or closed: keep a spare circuit ready
// For onion.cpp. The caller owns both: a new circuit of three hops, and one that
// only goes to the guard, for downloads that every client makes.
TorCircuit* torModeTake();
TorCircuit* torModeGuard();
bool torModeActive();
bool torModeReady();            // a circuit is up, so nothing has to wait for one

// Open a stream. fresh asks for a different exit than the current one; rotate
// applies `tor rotate`. When an exit does not answer quickly a second one is
// asked at the same time. Null with the reason in why.
TorStream* torModeConnect(const char* host, uint16_t port, bool fresh, bool rotate, char* why, uint32_t whyCap);
TlsTransport torModeTransport(TorStream* s);
uint32_t torModeReadSome(TorStream* s, uint8_t* out, uint32_t cap, uint32_t timeoutMs);
bool torModeEnded(const TorStream* s);      // the server finished normally
bool torModeAlive(const TorStream* s);
void torModeClose(TorStream* s);

// Control, for the tor command. The progress text goes to the screen.
void torModeSet(bool on);                   // off closes every circuit
bool torModeBuild(void (*progress)(const char* text));  // make sure a circuit is up
bool torModeNew(void (*progress)(const char* text));    // switch to another exit
static const uint32_t TOR_ROTATE_NEVER = 0xFFFFFFFFu;
void torModeRotate(uint32_t afterMs);       // 0 = every request
uint32_t torModeRotation();
bool torModePath(TorRelay path[3]);         // of the current circuit
int torModeSpares();
TorDirectory* torDirectory(void (*progress)(const char* text), bool reload = false); // null = none usable
void torDescribeRelay(const char* role, const TorRelay& relay, void (*print)(const char* text));

#endif
