// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

// Sign (public key || timestamp) and application bytes in place. The
// signature field must not overlap either part of the signed message.
void mesh_ed25519_sign_advert(uint8_t signature[64], const uint8_t seed[32],
                              const uint8_t prefix[36], const uint8_t *app,
                              size_t size);

// Returns zero only for a valid signature with a strict Ed25519 public key.
int mesh_ed25519_check(const uint8_t signature[64], const uint8_t public_key[32],
                       const uint8_t *msg, size_t msg_size);
