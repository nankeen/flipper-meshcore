// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>

// Derive the Ed25519 public key. The caller retains the secret seed.
void mesh_identity_key(uint8_t key[32], const uint8_t seed[32]);

// Signed direct, zero-hop chat advert. Pass the key derived from seed and a
// validated UTF-8 name (1..31 bytes). Optional location is 8 wire-format
// bytes; with a location, the advertised name is truncated to fit.
// Build the signed app body; used by the upstream engine's advert constructor.
size_t mesh_advert_data(uint8_t out[32], const char *name,
                        const uint8_t *location);

size_t mesh_advert_packet(uint8_t out[255], const uint8_t seed[32],
                          const uint8_t key[32], uint32_t timestamp,
                          const char *name, const uint8_t *location);
