// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void mesh_crypto_sha256(uint8_t out[32], const uint8_t *data, size_t len);
void mesh_crypto_sha256_parts(uint8_t out[32], const uint8_t *first,
                              size_t first_len, const uint8_t *second,
                              size_t second_len);
void mesh_crypto_hmac_sha256_2(uint8_t tag[2], const uint8_t *key,
                               size_t key_len, const uint8_t *data, size_t len);
// In-place AES-128 ECB over complete blocks only.
void mesh_crypto_aes128_encrypt(uint8_t *data, size_t size, const uint8_t key[16]);
void mesh_crypto_aes128_decrypt(uint8_t *data, size_t size, const uint8_t key[16]);

#ifdef __cplusplus
}
#endif
