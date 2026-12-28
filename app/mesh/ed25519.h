// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Private representation is MeshCore's SHA-512-expanded, clamped seed.
void mesh_ed25519_expand(uint8_t expanded[64], uint8_t public_key[32],
                         const uint8_t seed[32]);
void mesh_ed25519_sign(uint8_t signature[64], const uint8_t expanded[64],
                       const uint8_t public_key[32], const uint8_t *msg,
                       size_t msg_size);

// Returns zero on success. On failure, shared_secret is zeroed.
int mesh_ed25519_exchange(uint8_t shared_secret[32], const uint8_t expanded[64],
                          const uint8_t public_key[32]);

// Sign (public key || timestamp) and application bytes in place. The
// signature field must not overlap either part of the signed message.
void mesh_ed25519_sign_advert(uint8_t signature[64], const uint8_t seed[32],
                              const uint8_t prefix[36], const uint8_t *app,
                              size_t size);

// Returns zero only for a valid signature with a strict Ed25519 public key.
int mesh_ed25519_check(const uint8_t signature[64], const uint8_t public_key[32],
                       const uint8_t *msg, size_t msg_size);

#ifdef __cplusplus
}
#endif
