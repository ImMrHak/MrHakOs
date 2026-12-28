#ifndef ONION_HPP
#define ONION_HPP

#include <tor.hpp>

// Onion services, version 3 (rend-spec-v3). The site's address is its public key:
// it is found through a hash table kept by relays, met at a relay we choose, and
// neither side learns where the other one is. No exit, no DNS.
bool isOnionHost(const char* host);
TorStream* onionConnect(const char* host, uint16_t port, char* why, uint32_t whyCap);
void onionPrepare();                        // load the big list in the background
bool onionUses(const TorCircuit* c);        // an open connection to a service
TorCircuit* onionCircuit(uint32_t site);    // of the tasks with this g_torSite; null = none
void onionForget(uint8_t owner, bool all = false);

#endif
