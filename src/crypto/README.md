# Cryptography

Written from the standards, without a library. TLS, Tor, Wi-Fi, Bluetooth, the encrypted storage and the signatures of updates use it.

**Start reading at** `crypto.hpp`, then SHA-256 in `crypto.cpp`.

| File | What it does |
|---|---|
| `crypto.cpp` | SHA-256, SHA-1, MD5, HMAC, AES, X25519, random numbers |
| `aead.cpp` | Hashes in pieces, AES-GCM, ChaCha20-Poly1305 and older ciphers for TLS |
| `pubkey.cpp` | RSA, and the curves P-256 and P-384 |
| `ed25519.cpp` | Ed25519 and SHA-3 |
| `argon2.cpp` | Argon2id: a key from a password |

## Good to know

- **Nobody has audited this.** Read it to learn, and use a known library for anything that matters.
- `crypto_self_test()` checks the basic functions against known answers. A new algorithm needs the examples of its standard, too.
- Compare secrets with `crypto_equal`, never with `memcmp`: the time of `memcmp` tells where the difference is. Overwrite keys when you are done.

---
[All folders](../README.md) · [Architecture](../../docs/ARCHITECTURE.md)
