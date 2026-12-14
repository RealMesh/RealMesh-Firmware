#include "RealMeshCrypto.h"
#include <string.h>

#ifdef REALMESH_HOST
// ---------------------------------------------------------------- OpenSSL
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

namespace RealMeshCrypto {

bool publicKey(const uint8_t privateKey[KEY_SIZE], uint8_t publicKeyOut[KEY_SIZE]) {
    EVP_PKEY* key = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, privateKey, KEY_SIZE);
    if (!key) return false;
    size_t length = KEY_SIZE;
    bool ok = EVP_PKEY_get_raw_public_key(key, publicKeyOut, &length) == 1 && length == KEY_SIZE;
    EVP_PKEY_free(key);
    return ok;
}

bool sharedSecret(const uint8_t privateKey[KEY_SIZE], const uint8_t peerPublic[KEY_SIZE],
                  uint8_t secretOut[KEY_SIZE]) {
    EVP_PKEY* own = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, nullptr, privateKey, KEY_SIZE);
    EVP_PKEY* peer = EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, nullptr, peerPublic, KEY_SIZE);
    EVP_PKEY_CTX* ctx = own ? EVP_PKEY_CTX_new(own, nullptr) : nullptr;
    size_t length = KEY_SIZE;
    bool ok = ctx && peer && EVP_PKEY_derive_init(ctx) == 1 && EVP_PKEY_derive_set_peer(ctx, peer) == 1 &&
              EVP_PKEY_derive(ctx, secretOut, &length) == 1 && length == KEY_SIZE;
    EVP_PKEY_CTX_free(ctx);
    EVP_PKEY_free(peer);
    EVP_PKEY_free(own);
    if (!ok) return false;
    uint8_t any = 0;
    for (size_t i = 0; i < KEY_SIZE; i++) any |= secretOut[i];
    return any != 0;
}

void sha256(const uint8_t* data, size_t length, uint8_t out[32]) {
    SHA256(data, length, out);
}

static bool ccm(bool encrypt, const uint8_t key[16], const uint8_t nonce[NONCE_SIZE], const uint8_t* aad,
                size_t aadLength, const uint8_t* in, size_t length, uint8_t* out, uint8_t* tag) {
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    int n = 0;
    bool ok = ctx &&
        EVP_CipherInit_ex(ctx, EVP_aes_128_ccm(), nullptr, nullptr, nullptr, encrypt) == 1 &&
        EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_CCM_SET_IVLEN, NONCE_SIZE, nullptr) == 1 &&
        EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_CCM_SET_TAG, TAG_SIZE, encrypt ? nullptr : tag) == 1 &&
        EVP_CipherInit_ex(ctx, nullptr, nullptr, key, nonce, encrypt) == 1 &&
        EVP_CipherUpdate(ctx, nullptr, &n, nullptr, (int)length) == 1 &&
        (aadLength == 0 || EVP_CipherUpdate(ctx, nullptr, &n, aad, (int)aadLength) == 1) &&
        EVP_CipherUpdate(ctx, out, &n, in, (int)length) == 1;
    if (ok && encrypt) ok = EVP_CIPHER_CTX_ctrl(ctx, EVP_CTRL_CCM_GET_TAG, TAG_SIZE, tag) == 1;
    EVP_CIPHER_CTX_free(ctx);
    return ok;
}

bool seal(const uint8_t key[16], const uint8_t nonce[NONCE_SIZE], const uint8_t* aad, size_t aadLength,
          const uint8_t* plain, size_t length, uint8_t* out) {
    return ccm(true, key, nonce, aad, aadLength, plain, length, out, out + length);
}

bool open(const uint8_t key[16], const uint8_t nonce[NONCE_SIZE], const uint8_t* aad, size_t aadLength,
          const uint8_t* in, size_t length, uint8_t* plainOut) {
    uint8_t tag[TAG_SIZE];
    memcpy(tag, in + length, TAG_SIZE);
    return ccm(false, key, nonce, aad, aadLength, in, length, plainOut, tag);
}

void randomBytes(uint8_t* out, size_t length) {
    RAND_bytes(out, (int)length);
}

}  // namespace RealMeshCrypto

#else
// ---------------------------------------------------------------- mbedTLS
#include <esp_random.h>
#include <mbedtls/ccm.h>
#include <mbedtls/ecp.h>
#include <mbedtls/sha256.h>

namespace RealMeshCrypto {

static int rng(void*, unsigned char* out, size_t length) {
    esp_fill_random(out, length);
    return 0;
}

static void clamp(uint8_t k[KEY_SIZE]) {
    k[0] &= 248;
    k[31] &= 127;
    k[31] |= 64;
}

// X25519 scalar multiplication: out = scalar * point (point = base if null)
static bool x25519(const uint8_t privateKey[KEY_SIZE], const uint8_t* peerPublic, uint8_t out[KEY_SIZE]) {
    uint8_t scalar[KEY_SIZE];
    memcpy(scalar, privateKey, KEY_SIZE);
    clamp(scalar);

    mbedtls_ecp_group group;
    mbedtls_ecp_point point, result;
    mbedtls_mpi d;
    mbedtls_ecp_group_init(&group);
    mbedtls_ecp_point_init(&point);
    mbedtls_ecp_point_init(&result);
    mbedtls_mpi_init(&d);

    size_t length = 0;
    bool ok = mbedtls_ecp_group_load(&group, MBEDTLS_ECP_DP_CURVE25519) == 0 &&
              mbedtls_mpi_read_binary_le(&d, scalar, KEY_SIZE) == 0;
    if (ok && peerPublic) {
        uint8_t u[KEY_SIZE];
        memcpy(u, peerPublic, KEY_SIZE);
        u[31] &= 127;   // RFC 7748: ignore the top bit
        ok = mbedtls_ecp_point_read_binary(&group, &point, u, KEY_SIZE) == 0;
    } else if (ok) {
        ok = mbedtls_ecp_copy(&point, &group.G) == 0;
    }
    ok = ok && mbedtls_ecp_mul(&group, &result, &d, &point, rng, nullptr) == 0 &&
         mbedtls_ecp_point_write_binary(&group, &result, MBEDTLS_ECP_PF_UNCOMPRESSED, &length, out, KEY_SIZE) == 0 &&
         length == KEY_SIZE;

    mbedtls_mpi_free(&d);
    mbedtls_ecp_point_free(&result);
    mbedtls_ecp_point_free(&point);
    mbedtls_ecp_group_free(&group);
    memset(scalar, 0, sizeof(scalar));
    return ok;
}

bool publicKey(const uint8_t privateKey[KEY_SIZE], uint8_t publicKeyOut[KEY_SIZE]) {
    return x25519(privateKey, nullptr, publicKeyOut);
}

bool sharedSecret(const uint8_t privateKey[KEY_SIZE], const uint8_t peerPublic[KEY_SIZE],
                  uint8_t secretOut[KEY_SIZE]) {
    if (!x25519(privateKey, peerPublic, secretOut)) return false;
    uint8_t any = 0;
    for (size_t i = 0; i < KEY_SIZE; i++) any |= secretOut[i];
    return any != 0;
}

void sha256(const uint8_t* data, size_t length, uint8_t out[32]) {
    mbedtls_sha256_ret(data, length, out, 0);
}

bool seal(const uint8_t key[16], const uint8_t nonce[NONCE_SIZE], const uint8_t* aad, size_t aadLength,
          const uint8_t* plain, size_t length, uint8_t* out) {
    mbedtls_ccm_context ctx;
    mbedtls_ccm_init(&ctx);
    bool ok = mbedtls_ccm_setkey(&ctx, MBEDTLS_CIPHER_ID_AES, key, 128) == 0 &&
              mbedtls_ccm_encrypt_and_tag(&ctx, length, nonce, NONCE_SIZE, aad, aadLength,
                                          plain, out, out + length, TAG_SIZE) == 0;
    mbedtls_ccm_free(&ctx);
    return ok;
}

bool open(const uint8_t key[16], const uint8_t nonce[NONCE_SIZE], const uint8_t* aad, size_t aadLength,
          const uint8_t* in, size_t length, uint8_t* plainOut) {
    mbedtls_ccm_context ctx;
    mbedtls_ccm_init(&ctx);
    bool ok = mbedtls_ccm_setkey(&ctx, MBEDTLS_CIPHER_ID_AES, key, 128) == 0 &&
              mbedtls_ccm_auth_decrypt(&ctx, length, nonce, NONCE_SIZE, aad, aadLength,
                                       in, plainOut, in + length, TAG_SIZE) == 0;
    mbedtls_ccm_free(&ctx);
    return ok;
}

void randomBytes(uint8_t* out, size_t length) {
    esp_fill_random(out, length);
}

}  // namespace RealMeshCrypto
#endif
