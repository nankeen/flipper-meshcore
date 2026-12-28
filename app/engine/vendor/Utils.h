// SPDX-License-Identifier: MIT
// Adapted from MeshCore src/Utils.h, 0ec908371c9e3e6c9244edff323990cfcf794a88.
// Copyright (c) 2025 Scott Powell / rippleradios.com
#pragma once

#include "MeshCore.h"

namespace mesh {

class RNG {
public:
  virtual void random(uint8_t* dest, size_t sz) = 0;
  uint32_t nextInt(uint32_t min, uint32_t max);
};

class Utils {
public:
  static void sha256(uint8_t* hash, size_t hash_len, const uint8_t* msg, int msg_len);
  static void sha256(uint8_t* hash, size_t hash_len, const uint8_t* first, int first_len,
                     const uint8_t* second, int second_len);
  static int encrypt(const uint8_t* secret, uint8_t* dest, const uint8_t* src, int len);
  static int decrypt(const uint8_t* secret, uint8_t* dest, const uint8_t* src, int len);
  static int encryptThenMAC(const uint8_t* secret, uint8_t* dest, const uint8_t* src, int len);
  static int MACThenDecrypt(const uint8_t* secret, uint8_t* dest, const uint8_t* src, int len);
  static void toHex(char* dest, const uint8_t* src, size_t len);
  static bool fromHex(uint8_t* dest, int dest_size, const char* hex);
  static int parseTextParts(char* text, const char* parts[], int max_num, char separator = ',');
  static bool isHexChar(char c);
  static bool isZeroes(const uint8_t* buf, size_t len);
};

}  // namespace mesh
