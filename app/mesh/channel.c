// SPDX-License-Identifier: MIT
// AES-128 ECB, SHA-256 and MeshCore channel HMAC adapted from Paul Timmins'
// Flipper-LoRa-Detect (app/mc_public.c and rx/app/protocol.c), MIT, 2026.
// Hashtag channels are public: anyone can derive the key from the name.
#include "channel.h"
#include "crypto_port.h"
#include "packet.h"
#include <string.h>

// MeshCore Public channel: known PSK, wire hash = SHA-256(PSK)[0].
const MeshChannel mesh_public_channel = {
    .key = {0x8b, 0x33, 0x87, 0xe9, 0xc5, 0xcd, 0xea, 0x6a, 0xc9, 0xe5, 0xed,
            0xba, 0xa1, 0x15, 0xcd, 0x72},
    .hash = 0x11,
};
// Hashtag PSK = SHA-256("#test")[:16], wire hash = SHA-256(PSK)[0].
const MeshChannel mesh_test_channel = {
    .key = {0x9c, 0xd8, 0xfc, 0xf2, 0x2a, 0x47, 0x33, 0x3b, 0x59, 0x1d, 0x96,
            0xa2, 0xb8, 0x48, 0xb7, 0x3f},
    .hash = 0xd9,
};
static const uint32_t k256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1,
    0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
    0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
    0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147,
    0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
    0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
    0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
    0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
    0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
static uint32_t rotr(uint32_t v, unsigned n) {
  return (v >> n) | (v << (32 - n));
}
static void sha256_block(uint32_t h[8], const uint8_t block[64]) {
  uint32_t w[64];
  for (unsigned i = 0; i < 16; ++i) {
    const uint8_t *p = block + 4 * i;
    w[i] = (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 |
           p[3];
  }
  for (unsigned i = 16; i < 64; ++i) {
    uint32_t a = w[i - 15], b = w[i - 2];
    w[i] = w[i - 16] + (rotr(a, 7) ^ rotr(a, 18) ^ (a >> 3)) + w[i - 7] +
           (rotr(b, 17) ^ rotr(b, 19) ^ (b >> 10));
  }
  uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6],
           hh = h[7];
  for (unsigned i = 0; i < 64; ++i) {
    uint32_t t1 = hh + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) +
                  ((e & f) ^ (~e & g)) + k256[i] + w[i];
    uint32_t t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) +
                  ((a & b) ^ (a & c) ^ (b & c));
    hh = g;
    g = f;
    f = e;
    e = d + t1;
    d = c;
    c = b;
    b = a;
    a = t1 + t2;
  }
  h[0] += a;
  h[1] += b;
  h[2] += c;
  h[3] += d;
  h[4] += e;
  h[5] += f;
  h[6] += g;
  h[7] += hh;
}

void mesh_crypto_sha256_parts(uint8_t out[32], const uint8_t *first,
                              size_t first_len, const uint8_t *second,
                              size_t second_len) {
  uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                   0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
  const uint64_t bits = ((uint64_t)first_len + second_len) * 8;
  while (first_len >= 64) {
    sha256_block(h, first);
    first += 64;
    first_len -= 64;
  }

  uint8_t block[64];
  size_t used = first_len;
  if (used)
    memcpy(block, first, used);
  if (used && second_len) {
    size_t take = second_len < 64 - used ? second_len : 64 - used;
    memcpy(block + used, second, take);
    second += take;
    second_len -= take;
    used += take;
    if (used == 64) {
      sha256_block(h, block);
      used = 0;
    }
  }
  while (second_len >= 64) {
    sha256_block(h, second);
    second += 64;
    second_len -= 64;
  }
  if (second_len) {
    memcpy(block + used, second, second_len);
    used += second_len;
  }
  block[used++] = 0x80;
  if (used > 56) {
    memset(block + used, 0, 64 - used);
    sha256_block(h, block);
    used = 0;
  }
  memset(block + used, 0, 56 - used);
  for (unsigned i = 0; i < 8; ++i)
    block[63 - i] = (uint8_t)(bits >> (8 * i));
  sha256_block(h, block);
  for (unsigned i = 0; i < 32; ++i)
    out[i] = h[i / 4] >> (24 - 8 * (i % 4));
}

void mesh_crypto_sha256(uint8_t out[32], const uint8_t *data, size_t len) {
  mesh_crypto_sha256_parts(out, data, len, NULL, 0);
}

static const uint8_t sbox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b,
    0xfe, 0xd7, 0xab, 0x76, 0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0,
    0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0, 0xb7, 0xfd, 0x93, 0x26,
    0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2,
    0xeb, 0x27, 0xb2, 0x75, 0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0,
    0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84, 0x53, 0xd1, 0x00, 0xed,
    0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f,
    0x50, 0x3c, 0x9f, 0xa8, 0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5,
    0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2, 0xcd, 0x0c, 0x13, 0xec,
    0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14,
    0xde, 0x5e, 0x0b, 0xdb, 0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c,
    0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79, 0xe7, 0xc8, 0x37, 0x6d,
    0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f,
    0x4b, 0xbd, 0x8b, 0x8a, 0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e,
    0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e, 0xe1, 0xf8, 0x98, 0x11,
    0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f,
    0xb0, 0x54, 0xbb, 0x16,
};
static uint8_t xt(uint8_t v) {
  return (uint8_t)((v << 1) ^ ((v & 128) ? 0x1b : 0));
}
static void aes_keys(uint8_t rk[176], const uint8_t key[16]) {
  uint8_t rc = 1;
  memcpy(rk, key, 16);
  for (unsigned i = 16; i < 176; i += 4) {
    uint8_t t[4];
    memcpy(t, rk + i - 4, 4);
    if (!(i % 16)) {
      uint8_t first = t[0];
      t[0] = sbox[t[1]] ^ rc;
      t[1] = sbox[t[2]];
      t[2] = sbox[t[3]];
      t[3] = sbox[first];
      rc = xt(rc);
    }
    for (unsigned j = 0; j < 4; ++j)
      rk[i + j] = rk[i + j - 16] ^ t[j];
  }
}
static uint8_t multiply(uint8_t a, uint8_t b) {
  uint8_t v = 0;
  while (b) {
    if (b & 1)
      v ^= a;
    a = xt(a);
    b >>= 1;
  }
  return v;
}
void mesh_crypto_aes128_encrypt(uint8_t *data, size_t size,
                                const uint8_t key[16]) {
  uint8_t rk[176];
  aes_keys(rk, key);
  for (size_t off = 0; off + 16 <= size; off += 16) {
    uint8_t *state = data + off;
    uint8_t shifted[16];
    for (unsigned i = 0; i < 16; ++i)
      state[i] ^= rk[i];
    for (unsigned round = 1; round <= 10; ++round) {
      for (unsigned col = 0; col < 4; ++col)
        for (unsigned row = 0; row < 4; ++row)
          shifted[4 * col + row] = sbox[state[4 * ((col + row) % 4) + row]];
      memcpy(state, shifted, 16);
      if (round < 10)
        for (unsigned col = 0; col < 4; ++col) {
          uint8_t *v = state + 4 * col;
          uint8_t sum = v[0] ^ v[1] ^ v[2] ^ v[3], first = v[0];
          v[0] ^= sum ^ xt(v[0] ^ v[1]);
          v[1] ^= sum ^ xt(v[1] ^ v[2]);
          v[2] ^= sum ^ xt(v[2] ^ v[3]);
          v[3] ^= sum ^ xt(v[3] ^ first);
        }
      for (unsigned i = 0; i < 16; ++i)
        state[i] ^= rk[16 * round + i];
    }
  }
}
void mesh_crypto_aes128_decrypt(uint8_t *data, size_t size,
                                const uint8_t key[16]) {
  uint8_t rk[176], inverse[256];
  aes_keys(rk, key);
  for (unsigned i = 0; i < 256; ++i)
    inverse[sbox[i]] = i;
  for (size_t off = 0; off + 16 <= size; off += 16) {
    uint8_t *state = data + off;
    uint8_t shifted[16];
    for (unsigned i = 0; i < 16; ++i)
      state[i] ^= rk[160 + i];
    for (int round = 9; round >= 0; --round) {
      for (unsigned col = 0; col < 4; ++col)
        for (unsigned row = 0; row < 4; ++row)
          shifted[4 * col + row] =
              inverse[state[4 * ((col + 4 - row) % 4) + row]];
      for (unsigned i = 0; i < 16; ++i)
        state[i] = shifted[i] ^ rk[16 * round + i];
      if (round)
        for (unsigned col = 0; col < 4; ++col) {
          uint8_t *v = state + 4 * col;
          uint8_t a = v[0], b = v[1], c = v[2], d = v[3];
          v[0] = multiply(a, 14) ^ multiply(b, 11) ^ multiply(c, 13) ^
                 multiply(d, 9);
          v[1] = multiply(a, 9) ^ multiply(b, 14) ^ multiply(c, 11) ^
                 multiply(d, 13);
          v[2] = multiply(a, 13) ^ multiply(b, 9) ^ multiply(c, 14) ^
                 multiply(d, 11);
          v[3] = multiply(a, 11) ^ multiply(b, 13) ^ multiply(c, 9) ^
                 multiply(d, 14);
        }
    }
  }
}

void mesh_channel_init(MeshChannel *channel, const uint8_t key[16]) {
  uint8_t digest[32];
  mesh_crypto_sha256(digest, key, sizeof(channel->key));
  memmove(channel->key, key, sizeof(channel->key));
  channel->hash = digest[0];
}

static bool channel_enabled(const MeshChannel *channel) {
  static const uint8_t disabled[16] = {0};
  return memcmp(channel->key, disabled, sizeof(disabled)) != 0;
}

void mesh_crypto_hmac_sha256_2(uint8_t tag[2], const uint8_t *key,
                               size_t key_len, const uint8_t *data,
                               size_t len) {
  uint8_t pad[64], digest[32];
  if (key_len > sizeof(pad)) {
    mesh_crypto_sha256(pad, key, key_len);
    key_len = 32;
  } else {
    memcpy(pad, key, key_len);
  }
  memset(pad + key_len, 0, sizeof(pad) - key_len);
  for (size_t i = 0; i < sizeof(pad); ++i)
    pad[i] ^= 0x36;
  mesh_crypto_sha256_parts(digest, pad, sizeof(pad), data, len);
  for (size_t i = 0; i < sizeof(pad); ++i)
    pad[i] ^= 0x36 ^ 0x5c;
  mesh_crypto_sha256_parts(digest, pad, sizeof(pad), digest, sizeof(digest));
  memcpy(tag, digest, 2);
}

// The 16-byte PSK and MeshCore's 32-byte zero extension give the same
// SHA-256 HMAC key block. Only the ciphertext is covered, not the route.
static void channel_mac(uint8_t tag[2], const uint8_t *cipher, size_t len,
                        const uint8_t key[16]) {
  mesh_crypto_hmac_sha256_2(tag, key, 16, cipher, len);
}

bool mesh_channel_open(uint8_t plain[MeshMaxCiphertext], const uint8_t *group,
                       size_t len, const MeshChannel *channel) {
  if (len < 19 || len > 3 + MeshMaxCiphertext || (len - 3) % 16 ||
      group[0] != channel->hash || !channel_enabled(channel))
    return false;
  len -= 3;
  uint8_t tag[2];
  channel_mac(tag, group + 3, len, channel->key);
  if ((tag[0] ^ group[1]) | (tag[1] ^ group[2]))
    return false;
  memcpy(plain, group + 3, len);
  mesh_crypto_aes128_decrypt(plain, len, channel->key);
  return true;
}

size_t mesh_channel_packet_for(uint8_t out[255], uint32_t timestamp,
                               const char *text, const MeshChannel *channel) {
  if (!channel_enabled(channel))
    return 0;
  size_t n = strlen(text);
  if (!n || n > MeshMaxCiphertext - 5)
    return 0;
  size_t size = (5 + n + 15) & ~(size_t)15;
  out[0] = 0x16; // v1, group text, direct
  out[1] = 0;    // no relay hashes
  out[2] = channel->hash;
  uint8_t *block = out + 5;
  for (unsigned i = 0; i < 4; ++i)
    block[i] = (uint8_t)(timestamp >> (8 * i));
  block[4] = 0; // Plain text, attempt zero.
  memcpy(block + 5, text, n);
  memset(block + 5 + n, 0, size - 5 - n);
  mesh_crypto_aes128_encrypt(block, size, channel->key);
  channel_mac(out + 3, block, size, channel->key);
  return size + 5;
}

size_t mesh_channel_packet(uint8_t out[255], uint32_t timestamp,
                           const char *text) {
  return mesh_channel_packet_for(out, timestamp, text, &mesh_test_channel);
}
