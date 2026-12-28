// SPDX-License-Identifier: MIT
#include "../app/mesh/identity.h"
#include "../app/mesh/packet.h"
#include <assert.h>
#include <string.h>

// RFC 8032 section 7.1, TEST 1. The matching public key starts at advert[2].
static const uint8_t seed[32] = {
    0x9d, 0x61, 0xb1, 0x9d, 0xef, 0xfd, 0x5a, 0x60, 0xba, 0x84, 0x4a,
    0xf4, 0x92, 0xec, 0x2c, 0xc4, 0x44, 0x49, 0xc5, 0x69, 0x7b, 0x32,
    0x69, 0x19, 0x70, 0x3b, 0xac, 0x03, 0x1c, 0xae, 0x7f, 0x60,
};

// Independent Node.js crypto.sign(null, message, privateKey) fixture.
// message = public key || LE32(1700000000) || 0x81 || "Hilltop".
static const uint8_t advert[] = {
    0x12, 0x00, 0xd7, 0x5a, 0x98, 0x01, 0x82, 0xb1, 0x0a, 0xb7, 0xd5,
    0x4b, 0xfe, 0xd3, 0xc9, 0x64, 0x07, 0x3a, 0x0e, 0xe1, 0x72, 0xf3,
    0xda, 0xa6, 0x23, 0x25, 0xaf, 0x02, 0x1a, 0x68, 0xf7, 0x07, 0x51,
    0x1a, 0x00, 0xf1, 0x53, 0x65, 0x0f, 0xf7, 0xfa, 0xcd, 0x24, 0x37,
    0x06, 0xe4, 0xa5, 0xcb, 0xb2, 0x77, 0x4a, 0x74, 0x1c, 0x75, 0x73,
    0x37, 0xb7, 0xaa, 0x84, 0x53, 0xb9, 0xd8, 0x64, 0x90, 0x00, 0xe8,
    0x0e, 0xc8, 0x09, 0xd4, 0x31, 0xbb, 0x86, 0xfa, 0x5d, 0x89, 0xfc,
    0x29, 0xbf, 0x74, 0x0f, 0x0c, 0xdf, 0xa2, 0xa8, 0x91, 0xc4, 0x52,
    0x54, 0x11, 0x09, 0x61, 0xfe, 0x6f, 0x7b, 0x6b, 0xf2, 0xe5, 0x0f,
    0x7c, 0x4a, 0x02, 0x81, 0x48, 0x69, 0x6c, 0x6c, 0x74, 0x6f, 0x70,
};

int main(void) {
  uint8_t key[32], out[255];
  mesh_identity_key(key, seed);
  assert(!memcmp(key, advert + 2, sizeof(key)));
  size_t n = mesh_advert_packet(out, seed, key, 1700000000, "Hilltop", NULL);
  assert(n == sizeof(advert) && !memcmp(out, advert, n));

  // The maximum name crosses a SHA-512 block boundary in the challenge.
  static const char names[] = "0123456789abcdefghijklmnopqrstuv";
  assert(!mesh_advert_packet(out, seed, key, 1, "", NULL));
  assert(!mesh_advert_packet(out, seed, key, 1, names, NULL));
  for (size_t len = 1; len <= 31; len += 30) {
    const char *name = names + 32 - len;
    n = mesh_advert_packet(out, seed, key, UINT32_MAX, name, NULL);
    assert(n == 103 + len);
    MeshPacket p;
    mesh_parse(&p, out, n);
    assert(p.verified && p.type == 4 && p.hops == 0);
    assert(p.timestamp == UINT32_MAX && !strcmp(p.text, name));
  }
  static const uint8_t location[8] = {1, 0, 0, 0, 0xff, 0xff, 0xff, 0xff};
  static const char *invalid_names[] = {
      "\x80\x80\x80\x80\x80\x80\x80\x80\x80\x80\x80\x80"
      "\x80\x80\x80\x80\x80\x80\x80\x80\x80\x80\x80\x80",
      "\xc0\x80", "\xe0\x80\x80", "\xed\xa0\x80",
      "\xf0\x80\x80\x80", "\xf4\x90\x80\x80", "\xf5\x80\x80\x80",
      "\xc3", "\xe2\x82", "\xf0\x9f\x92", "\xc3" "A",
  };
  for (size_t i = 0; i < sizeof(invalid_names) / sizeof(invalid_names[0]); ++i) {
    assert(!mesh_advert_packet(out, seed, key, 1, invalid_names[i], NULL));
    assert(!mesh_advert_packet(out, seed, key, 1, invalid_names[i], location));
  }
  n = mesh_advert_packet(out, seed, key, 1,
                         "012345678901234567890\xc3\xa9!", location);
  MeshPacket boundary;
  mesh_parse(&boundary, out, n);
  assert(boundary.verified && !strcmp(boundary.text,
                                      "012345678901234567890\xc3\xa9"));
  // The 23-byte allowance would split the UTF-8 name at the accent.
  n = mesh_advert_packet(out, seed, key, 1, "0123456789012345678901\xc3\xa9!",
                         location);
  MeshPacket p;
  mesh_parse(&p, out, n);
  assert(p.verified && p.latitude == 1 && p.longitude == UINT32_MAX);
  assert(!strcmp(p.text, "0123456789012345678901"));
  out[103] ^= 1;
  mesh_parse(&p, out, n);
  assert(!p.verified);
  return 0;
}
