#ifndef AEAD_HPP
#define AEAD_HPP

#include <stdint.h>
#include <crypto.hpp>
#include <pubkey.hpp>

// Algorithm-independent building blocks for TLS 1.2 and 1.3: hashing with
// SHA-256 or SHA-384, HMAC/HKDF/PRF on top, and authenticated encryption.

struct Sha512Ctx {
    uint64_t state[8];
    uint64_t length;        // bytes so far
    uint8_t buffer[128];
};

struct HashCtx {
    HashAlg alg;            // HASH_SHA256, HASH_SHA384 or HASH_MD5SHA1
    union { Sha256Ctx s256; Sha512Ctx s512; struct { Md5Ctx md5; Sha1Ctx sha1; } old; };
};
void hash_init(HashCtx* c, HashAlg alg);
void hash_update(HashCtx* c, const uint8_t* data, uint32_t len);
uint32_t hash_final(HashCtx* c, uint8_t out[48]);   // returns 32, 48 or 36
uint32_t hash_size(HashAlg alg);

// HMAC over up to three concatenated parts (null parts are skipped).
struct Part { const uint8_t* data; uint32_t len; };
void hmac_parts(HashAlg alg, const uint8_t* key, uint32_t keyLen, const Part* parts, int count, uint8_t out[48]);
void hkdf_expand(HashAlg alg, const uint8_t* prk, const uint8_t* info, uint32_t infoLen, uint8_t* out, uint32_t outLen);
// TLS 1.2 PRF (RFC 5246); the seed is given in two parts.
void tls12_prf(HashAlg alg, const uint8_t* secret, uint32_t secretLen, const char* label,
               Part seed1, Part seed2, uint8_t* out, uint32_t outLen);

enum AeadAlg : uint8_t { AEAD_AES128_GCM, AEAD_AES256_GCM, AEAD_CHACHA20_POLY1305 };

struct AeadKey {
    AeadAlg alg;
    uint8_t rounds;
    uint8_t roundKey[240];          // AES schedule
    uint64_t ghash[16][2];          // multiples of H, for 4-bit GHASH
    uint32_t chacha[8];
};
uint32_t aead_key_size(AeadAlg alg);
void aead_init(AeadKey* k, AeadAlg alg, const uint8_t* key);
// In-place operation (in == out) is allowed. open() writes nothing on failure.
void aead_seal(const AeadKey* k, const uint8_t nonce[12], const uint8_t* aad, uint32_t aadLen,
               const uint8_t* in, uint32_t len, uint8_t* out, uint8_t tag[16]);
bool aead_open(const AeadKey* k, const uint8_t nonce[12], const uint8_t* aad, uint32_t aadLen,
               const uint8_t* in, uint32_t len, const uint8_t tag[16], uint8_t* out);

// TLS 1.2 and older: AES-CBC with a separate HMAC. Kept for servers that offer
// nothing newer.
enum MacAlg : uint8_t { MAC_NONE, MAC_SHA1, MAC_SHA256, MAC_SHA384 };
uint32_t mac_size(MacAlg alg);
void mac_parts(MacAlg alg, const uint8_t* key, const Part* parts, int count, uint8_t out[48]);
struct CbcKey {
    MacAlg mac;
    uint8_t rounds;
    uint8_t roundKey[240];
    uint8_t macKey[48];
};
void cbc_init(CbcKey* k, MacAlg mac, const uint8_t* key, uint32_t keyLen, const uint8_t* macKey);
// In place; len is a multiple of 16. iv is replaced by the last cipher block.
void cbc_encrypt(const CbcKey* k, uint8_t iv[16], uint8_t* data, uint32_t len);
void cbc_decrypt(const CbcKey* k, uint8_t iv[16], const uint8_t* in, uint8_t* out, uint32_t len);

#endif
