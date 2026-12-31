#pragma once
#include <stddef.h>
#include <stdint.h>

// The cookies that all tabs without Tor have in common, as in any browser: a site that has let
// somebody in, or is satisfied that it has a person before it, does not ask again in the next
// tab. In memory only, until "New identity" or the end. Tabs with Tor keep theirs to themselves.
// To the kernel each one is a piece of data with a number; only the browser reads it.
static const uint32_t COOKIE_PIECE = 8192;
uint32_t cookiesVersion();                              // another number whenever something changed
void cookiesPut(uint64_t key, const uint8_t* d, uint32_t n); // takes the place of the one with this key. Key 0: all go
// The first piece that is newer than *since, which becomes its number; its length, 0: no more.
uint32_t cookiesNext(uint32_t* since, uint8_t* to, uint32_t room);
