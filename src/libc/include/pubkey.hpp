#ifndef PUBKEY_HPP
#define PUBKEY_HPP

#include <stdint.h>

// Signature verification for certificates, TLS and the Tor consensus, plus
// ephemeral ECDH on the NIST curves (X25519 lives in crypto.hpp).

enum KeyType : uint8_t { KEY_NONE, KEY_RSA, KEY_P256, KEY_P384 };
enum HashAlg : uint8_t { HASH_SHA256, HASH_SHA384, HASH_SHA512, HASH_MD5SHA1 }; // the last: TLS 1.0/1.1 only

static const uint32_t RSA_MAX_BYTES = 512; // 4096 bits; the minimum is 2048

struct PublicKey {
    KeyType type;
    const uint8_t* data; // RSA: modulus without leading zeros. EC: X || Y.
    uint32_t len;
    uint32_t exponent;   // RSA only
};

// Returns the digest length.
uint32_t hash_digest(HashAlg alg, const uint8_t* data, uint32_t len, uint8_t out[64]);

// SHA-512 core, for incremental hashing (aead.hpp).
void sha512_block(uint64_t state[8], const uint8_t block[128]);
void sha384_init(uint64_t state[8]);

// type is KEY_P256 or KEY_P384 (32- or 48-byte numbers); points are X || Y.
// ecdh_public fails on an unusable scalar: draw another. ecdh_shared fails if
// peer is not a valid point.
bool ecdh_public(KeyType type, const uint8_t* scalar, uint8_t* point);
bool ecdh_shared(KeyType type, const uint8_t* scalar, const uint8_t* peer, uint8_t* secret);

// Raw RSA public-key operation out = sig^e mod n, big-endian, nLen bytes each.
bool rsa_public(const uint8_t* n, uint32_t nLen, uint32_t e, const uint8_t* sig, uint8_t* out);

// out = base^exponent mod p for finite-field Diffie-Hellman. p must be 2048 to
// 4096 bits with its top bit set. False for a base that gives no secrecy.
bool dh_power(const uint8_t* p, uint32_t pLen, const uint8_t* base, uint32_t baseLen, const uint8_t exponent[32], uint8_t* out);
// PKCS#1 v1.5 encryption of a short message; out holds k.len bytes.
bool rsa_encrypt(const PublicKey& k, const uint8_t* msg, uint32_t len, uint8_t* out);
// TLS 1.0/1.1 signature: the 36-byte MD5+SHA-1 digest without an identifier.
bool rsa_legacy_verify(const PublicKey& k, const uint8_t digest[36], const uint8_t* sig, uint32_t sigLen);

bool rsa_pkcs1_verify(const PublicKey& k, HashAlg alg, const uint8_t* msg, uint32_t msgLen,
                      const uint8_t* sig, uint32_t sigLen);
bool rsa_pss_verify(const PublicKey& k, HashAlg alg, const uint8_t* msg, uint32_t msgLen,
                    const uint8_t* sig, uint32_t sigLen);
// sig is a DER ECDSA-Sig-Value.
bool ecdsa_verify(const PublicKey& k, HashAlg alg, const uint8_t* msg, uint32_t msgLen,
                  const uint8_t* sig, uint32_t sigLen);

#endif
