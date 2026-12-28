// SPDX-License-Identifier: MIT
#pragma once
#include "channel.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
  const char *label;
  char text[241];
  uint32_t timestamp;
  uint8_t type, hops, path, advert_type;
  uint8_t channel; // Configured slot index, valid only when channel_mac is set.
  uint8_t key[32];
  // Verified signed body, borrowed from the input until that frame is released.
  const uint8_t *advert;
  uint8_t advert_size;
  uint32_t latitude, longitude;
  bool verified, channel_mac;
} MeshPacket;

// Only adverts are signed. A shared channel MAC cannot identify a sender.
// The outer type/path are not authenticated by either mechanism.
void mesh_parse_channels(MeshPacket *out, const uint8_t *data, size_t len,
                         const MeshChannel *channels, size_t count);
// Standalone decoder using only the #test fixture.
void mesh_parse(MeshPacket *out, const uint8_t *data, size_t len);
bool mesh_text_valid(const uint8_t *text, size_t len);
// Zero-hop #test payload. Returns zero rather than silently truncating text.
size_t mesh_channel_packet(uint8_t out[255], uint32_t timestamp,
                           const char *text);
