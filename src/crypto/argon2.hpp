#ifndef ARGON2_HPP
#define ARGON2_HPP

#include <stdint.h>

// Argon2id with one lane (RFC 9106): a key from a password, made slow and hungry for
// memory on purpose, so that guessing passwords with special hardware gets expensive.
// kib: memory in KiB, a multiple of 4. False: not enough memory.
bool argon2id(const char* password, const uint8_t* salt, uint32_t saltLen, uint32_t kib, uint32_t passes, uint8_t key[32]);

#endif
