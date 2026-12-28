#ifndef ED25519_HPP
#define ED25519_HPP

#include <stdint.h>

// What version 3 onion services need: SHA-3, SHAKE and Ed25519 for public data
// only (checking signatures, blinding a public key). Nothing here is secret, so
// the arithmetic need not take constant time.
struct Sha3Ctx { uint64_t st[25]; uint32_t at, rate; };
void sha3_init(Sha3Ctx* c, uint32_t rate = 136);    // 136: SHA3-256 and SHAKE256
void sha3_update(Sha3Ctx* c, const void* data, uint32_t len);
void sha3_final(Sha3Ctx* c, uint8_t* out, uint32_t len, uint8_t pad = 0x06); // 0x1F: SHAKE
void sha3_256(const void* data, uint32_t len, uint8_t out[32]);
void shake256(const void* data, uint32_t len, uint8_t* out, uint32_t outLen);

bool ed25519_verify(const uint8_t key[32], const uint8_t* msg, uint32_t len, const uint8_t sig[64]);
// out = scalar * point; false if point is none. scalar is little-endian.
bool ed25519_multiply(uint8_t out[32], const uint8_t scalar[32], const uint8_t point[32]);

#endif
