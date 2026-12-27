// SPDX-License-Identifier: MIT
#include "identity.h"
#include "ed25519.h"
#include <string.h>

size_t mesh_advert_packet(uint8_t out[255], const uint8_t seed[32],
                          const uint8_t key[32], uint32_t timestamp,
                          const char *name) {
  size_t len = strlen(name);
  if (!len || len > 31)
    return 0;

  // MeshCore Mesh::createAdvert + sendZeroHop. The route and path are
  // outside the signed key || timestamp || application data.
  out[0] = 0x12; // Advert (4 << 2), direct (2)
  out[1] = 0;
  uint8_t *prefix = out + 2;
  memcpy(prefix, key, 32);
  for (unsigned i = 0; i < 4; ++i)
    prefix[32 + i] = (uint8_t)(timestamp >> (8 * i));

  uint8_t *signature = prefix + 36;
  uint8_t *app = signature + 64;
  app[0] = 0x81; // Chat node with name
  memcpy(app + 1, name, len);
  mesh_ed25519_sign_advert(signature, seed, prefix, app, 1 + len);
  return (size_t)(app - out) + 1 + len;
}
