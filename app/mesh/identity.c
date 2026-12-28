// SPDX-License-Identifier: MIT
#include "identity.h"
#include "ed25519.h"
#include <stdbool.h>
#include <string.h>

static bool valid_utf8(const char *name, size_t len) {
  const uint8_t *s = (const uint8_t *)name;
  for (size_t i = 0; i < len;) {
    uint8_t c = s[i++];
    if (c < 0x80)
      continue;
    unsigned extra;
    uint8_t lower = 0x80, upper = 0xbf;
    if (c >= 0xc2 && c <= 0xdf)
      extra = 1;
    else if (c >= 0xe0 && c <= 0xef) {
      extra = 2;
      if (c == 0xe0) lower = 0xa0;
      if (c == 0xed) upper = 0x9f;
    } else if (c >= 0xf0 && c <= 0xf4) {
      extra = 3;
      if (c == 0xf0) lower = 0x90;
      if (c == 0xf4) upper = 0x8f;
    } else
      return false;
    if (extra > len - i || s[i] < lower || s[i] > upper)
      return false;
    ++i;
    while (--extra)
      if (s[i] < 0x80 || s[i++] > 0xbf)
        return false;
  }
  return true;
}

size_t mesh_advert_data(uint8_t app[32], const char *name,
                        const uint8_t *location) {
  size_t len = strlen(name);
  if (!len || len > 31 || !valid_utf8(name, len))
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
