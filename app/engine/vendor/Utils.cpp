// SPDX-License-Identifier: MIT
// Adapted from MeshCore src/Utils.cpp, 0ec908371c9e3e6c9244edff323990cfcf794a88.
// Copyright (c) 2025 Scott Powell / rippleradios.com
#include "Utils.h"
#include "../../mesh/crypto_port.h"
#include <limits.h>
#include <string.h>

namespace mesh {

uint32_t RNG::nextInt(uint32_t min, uint32_t max) {
  if (max <= min) return min;
  uint32_t value;
  random(reinterpret_cast<uint8_t*>(&value), sizeof(value));
  return min + value % (max - min);
}

void Utils::sha256(uint8_t* hash, size_t hash_len, const uint8_t* msg, int msg_len) {
  sha256(hash, hash_len, msg, msg_len, nullptr, 0);
}

void Utils::sha256(uint8_t* hash, size_t hash_len, const uint8_t* first, int first_len,
                   const uint8_t* second, int second_len) {
  uint8_t digest[32];
  if (first_len < 0 || second_len < 0 || hash_len > sizeof(digest)) return;
  if (hash_len == sizeof(digest)) {
    mesh_crypto_sha256_parts(hash, first, first_len, second, second_len);
  } else if (hash_len) {
    mesh_crypto_sha256_parts(digest, first, first_len, second, second_len);
    memcpy(hash, digest, hash_len);
  }
}

int Utils::encrypt(const uint8_t* secret, uint8_t* dest, const uint8_t* src, int len) {
  if (len <= 0 || len > INT_MAX - CIPHER_BLOCK_SIZE + 1) return 0;
  const int padded = (len + (CIPHER_BLOCK_SIZE - 1)) & ~(CIPHER_BLOCK_SIZE - 1);
  if (dest != src) memmove(dest, src, len);
  if (padded != len) memset(dest + len, 0, padded - len);
  mesh_crypto_aes128_encrypt(dest, padded, secret);
  return padded;
}

int Utils::decrypt(const uint8_t* secret, uint8_t* dest, const uint8_t* src, int len) {
  if (len <= 0 || len % CIPHER_BLOCK_SIZE) return 0;
  if (dest != src) memmove(dest, src, len);
  mesh_crypto_aes128_decrypt(dest, len, secret);
  return len;
}

int Utils::encryptThenMAC(const uint8_t* secret, uint8_t* dest, const uint8_t* src, int len) {
  static_assert(CIPHER_MAC_SIZE == 2, "MeshCore MAC must be two bytes");
  uint8_t* cipher = dest + CIPHER_MAC_SIZE;
  const int size = encrypt(secret, cipher, src, len);
  mesh_crypto_hmac_sha256_2(dest, secret, PUB_KEY_SIZE, cipher, size);
  return CIPHER_MAC_SIZE + size;
}

int Utils::MACThenDecrypt(const uint8_t* secret, uint8_t* dest, const uint8_t* src, int len) {
  if (len <= CIPHER_MAC_SIZE || (len - CIPHER_MAC_SIZE) % CIPHER_BLOCK_SIZE) return 0;
  const uint8_t* cipher = src + CIPHER_MAC_SIZE;
  const int size = len - CIPHER_MAC_SIZE;
  uint8_t tag[CIPHER_MAC_SIZE];
  mesh_crypto_hmac_sha256_2(tag, secret, PUB_KEY_SIZE, cipher, size);
  if ((tag[0] ^ src[0]) | (tag[1] ^ src[1])) return 0;
  return decrypt(secret, dest, cipher, size);
}

void Utils::toHex(char* dest, const uint8_t* src, size_t len) {
  static constexpr char digits[] = "0123456789ABCDEF";
  while (len--) {
    const uint8_t byte = *src++;
    *dest++ = digits[byte >> 4];
    *dest++ = digits[byte & 15];
  }
  *dest = '\0';
}

static int hexVal(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

bool Utils::isHexChar(char c) { return hexVal(c) >= 0; }

bool Utils::fromHex(uint8_t* dest, int dest_size, const char* hex) {
  if (dest_size < 0 || strlen(hex) != static_cast<size_t>(dest_size) * 2) return false;
  for (int i = 0; i < dest_size; ++i) {
    const int hi = hexVal(*hex++);
    const int lo = hexVal(*hex++);
    if (hi < 0 || lo < 0) return false;
    *dest++ = uint8_t((hi << 4) | lo);
  }
  return true;
}

bool Utils::isZeroes(const uint8_t* buf, size_t len) {
  uint8_t combined = 0;
  while (len--) combined |= *buf++;
  return combined == 0;
}

int Utils::parseTextParts(char* text, const char* parts[], int max_num, char separator) {
  int count = 0;
  while (*text && count < max_num) {
    parts[count++] = text;
    while (*text && *text != separator) ++text;
    if (*text) *text++ = '\0';
  }
  return count;
}

}  // namespace mesh
