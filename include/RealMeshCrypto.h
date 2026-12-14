#ifndef REALMESH_CRYPTO_H
#define REALMESH_CRYPTO_H

// Small crypto layer for encrypted direct messages: X25519 key agreement,
// SHA-256 and AES-128-CCM with an 8-byte tag. On the node it uses mbedTLS
// from ESP-IDF; the host tests build it against OpenSSL.

#include <stddef.h>
#include <stdint.h>

namespace RealMeshCrypto {
    static const size_t KEY_SIZE = 32;      // X25519 private and public keys
    static const size_t TAG_SIZE = 8;
    static const size_t NONCE_SIZE = 13;

    // 32 random bytes in, the matching public key out
    bool publicKey(const uint8_t privateKey[KEY_SIZE], uint8_t publicKeyOut[KEY_SIZE]);
    // X25519; refuses a result of all zeros (a bad peer key)
    bool sharedSecret(const uint8_t privateKey[KEY_SIZE], const uint8_t peerPublic[KEY_SIZE],
                      uint8_t secretOut[KEY_SIZE]);
    void sha256(const uint8_t* data, size_t length, uint8_t out[32]);
    // out gets length + TAG_SIZE bytes
    bool seal(const uint8_t key[16], const uint8_t nonce[NONCE_SIZE], const uint8_t* aad, size_t aadLength,
              const uint8_t* plain, size_t length, uint8_t* out);
    // in has length + TAG_SIZE bytes; plainOut gets length bytes
    bool open(const uint8_t key[16], const uint8_t nonce[NONCE_SIZE], const uint8_t* aad, size_t aadLength,
              const uint8_t* in, size_t length, uint8_t* plainOut);
    void randomBytes(uint8_t* out, size_t length);
}

#endif // REALMESH_CRYPTO_H
