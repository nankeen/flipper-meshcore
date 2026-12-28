// SPDX-License-Identifier: MIT
// Adapted from MeshCore src/Identity.h, 0ec908371c9e3e6c9244edff323990cfcf794a88.
// Copyright (c) 2025 Scott Powell / rippleradios.com
#pragma once

#include "Utils.h"
#include <string.h>

namespace mesh {

class Identity {
public:
  uint8_t pub_key[PUB_KEY_SIZE]{};

  Identity() = default;
  Identity(const char* pub_hex);
  Identity(const uint8_t* pub) { memcpy(pub_key, pub, PUB_KEY_SIZE); }

  int copyHashTo(uint8_t* dest) const { return copyHashTo(dest, PATH_HASH_SIZE); }
  int copyHashTo(uint8_t* dest, uint8_t len) const {
    memcpy(dest, pub_key, len);
    return len;
  }
  bool isHashMatch(const uint8_t* hash) const { return isHashMatch(hash, PATH_HASH_SIZE); }
  bool isHashMatch(const uint8_t* hash, uint8_t len) const {
    return memcmp(hash, pub_key, len) == 0;
  }
  bool matches(const Identity& other) const { return matches(other.pub_key); }
  bool matches(const uint8_t* other) const { return memcmp(pub_key, other, PUB_KEY_SIZE) == 0; }
  bool verify(const uint8_t* sig, const uint8_t* message, int msg_len) const;
};

class LocalIdentity : public Identity {
  uint8_t expanded_[PRV_KEY_SIZE]{};
  bool loaded_ = false;

public:
  LocalIdentity() = default;
  LocalIdentity(RNG* rng);
  ~LocalIdentity();

  // Import the persisted 32-byte Ed25519 seed; no storage is modified.
  void loadSeed(const uint8_t seed[SEED_SIZE]);
  void sign(uint8_t* sig, const uint8_t* message, int msg_len) const;

  // On false, secret is zeroed and must not be used for any operation.
  [[nodiscard]] bool calcSharedSecret(uint8_t* secret, const uint8_t* peer) const;
  [[nodiscard]] bool calcSharedSecret(uint8_t* secret, const Identity& other) const {
    return calcSharedSecret(secret, other.pub_key);
  }
};

}  // namespace mesh
