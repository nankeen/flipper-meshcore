// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { MeshMaxCiphertext = 240 };

typedef struct {
  uint8_t key[16];
  uint8_t hash;
} MeshChannel;

// Derive the on-air hash from the stored key. An all-zero key disables a slot.
void mesh_channel_init(MeshChannel *channel, const uint8_t key[16]);

// Input: channel hash, two-byte MAC, then complete AES blocks.
bool mesh_channel_open(uint8_t plain[MeshMaxCiphertext], const uint8_t *group,
                       size_t len, const MeshChannel *channel);

// Zero-hop group text. Returns zero for a disabled channel or invalid length.
size_t mesh_channel_packet_for(uint8_t out[255], uint32_t timestamp,
                               const char *text, const MeshChannel *channel);

// Canonical MeshCore "Public" channel (PSK base64 izOH6cXN6mrJ5e26oRXNcg==).
extern const MeshChannel mesh_public_channel;
// Standalone #test fixture, not a configured slot.
extern const MeshChannel mesh_test_channel;

#ifdef __cplusplus
}
#endif
