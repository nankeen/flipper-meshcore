// SPDX-License-Identifier: MIT
#include "identity.h"
#include "ed25519.h"
#include <string.h>

size_t mesh_advert_data(uint8_t app[32], const char *name,
                        const uint8_t *location) {
  size_t len = strlen(name);
  if (!len || len > 31)
    return 0;
  app[0] = 0x81; // Chat node with name
  size_t pos = 1;
  if (location) {
    app[0] |= 0x10;
    memcpy(app + pos, location, 8);
    pos += 8;
    if (len > 32 - pos) {
      len = 32 - pos;
      while (((uint8_t)name[len] & 0xc0) == 0x80)
        --len;
    }
  }
  memcpy(app + pos, name, len);
  return pos + len;
}

size_t mesh_advert_packet(uint8_t out[255], const uint8_t seed[32],
                          const uint8_t key[32], uint32_t timestamp,
                          const char *name, const uint8_t *location) {
  uint8_t *prefix = out + 2, *signature = prefix + 36, *app = signature + 64;
  size_t n = mesh_advert_data(app, name, location);
  if (!n)
    return 0;
  out[0] = 0x12;
  out[1] = 0;
  memcpy(prefix, key, 32);
  for (unsigned i = 0; i < 4; ++i)
    prefix[32 + i] = (uint8_t)(timestamp >> (8 * i));
  mesh_ed25519_sign_advert(signature, seed, prefix, app, n);
  return (size_t)(app - out) + n;
}
