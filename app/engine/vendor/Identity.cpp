// SPDX-License-Identifier: MIT
// Adapted from MeshCore src/Identity.cpp, 0ec908371c9e3e6c9244edff323990cfcf794a88.
// Copyright (c) 2025 Scott Powell / rippleradios.com
#include "Identity.h"
#include "../../mesh/ed25519.h"

namespace mesh {

static void wipe(uint8_t* bytes, size_t size) {
  volatile uint8_t* p = bytes;
  while (size--) *p++ = 0;
}

Identity::Identity(const char* pub_hex) {
  if (!Utils::fromHex(pub_key, PUB_KEY_SIZE, pub_hex))
    memset(pub_key, 0, sizeof(pub_key));
}

bool Identity::verify(const uint8_t* sig, const uint8_t* message, int msg_len) const {
  return msg_len >= 0 && mesh_ed25519_check(sig, pub_key, message, msg_len) == 0;
}

LocalIdentity::LocalIdentity(RNG* rng) {
  uint8_t seed[SEED_SIZE];
  rng->random(seed, sizeof(seed));
  loadSeed(seed);
  wipe(seed, sizeof(seed));
}

LocalIdentity::~LocalIdentity() {
  wipe(expanded_, sizeof(expanded_));
}

void LocalIdentity::loadSeed(const uint8_t seed[SEED_SIZE]) {
  mesh_ed25519_expand(expanded_, pub_key, seed);
  loaded_ = true;
}

void LocalIdentity::sign(uint8_t* sig, const uint8_t* message, int msg_len) const {
  if (loaded_ && msg_len >= 0) {
    mesh_ed25519_sign(sig, expanded_, pub_key, message, msg_len);
  } else {
    memset(sig, 0, SIGNATURE_SIZE);
  }
}

bool LocalIdentity::calcSharedSecret(uint8_t* secret, const uint8_t* peer) const {
  if (loaded_) return mesh_ed25519_exchange(secret, expanded_, peer) == 0;
  memset(secret, 0, PUB_KEY_SIZE);
  return false;
}

}  // namespace mesh
