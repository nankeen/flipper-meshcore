// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
  const char *label;
  char text[241];
  uint32_t timestamp;
  uint8_t type, hops, path, advert_type;
  uint8_t key[32];
  // Verified signed body, borrowed from the input until that frame is released.
  const uint8_t *advert;
  uint8_t advert_size;
  uint32_t latitude, longitude;
  bool verified, channel_mac;
} MeshPacket;

// Only adverts are signed. The #test shared MAC cannot identify a sender.
// The outer type/path are not authenticated by either mechanism.
void mesh_parse(MeshPacket *out, const uint8_t *data, size_t len);
bool mesh_text_valid(const uint8_t *text, size_t len);
// Zero-hop #test payload. Returns zero rather than silently truncating text.
size_t mesh_channel_packet(uint8_t out[255], uint32_t timestamp,
                           const char *text);
