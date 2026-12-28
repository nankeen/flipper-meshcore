// Derived from MeshCore src/Packet.cpp, revision 0ec908371c9e3e6c9244edff323990cfcf794a88.
// https://github.com/meshcore-dev/MeshCore
// Copyright (c) 2025 Scott Powell / rippleradios.com. MIT; see license.txt.

#include "Packet.h"
#include <string.h>

extern "C" void mesh_crypto_sha256(uint8_t out[32], const uint8_t* data, size_t len);

namespace mesh {

Packet::Packet() : header(0), payload_len(0), path_len(0), transport_codes{}, _snr(0) {}

bool Packet::isValidPathLen(uint8_t path_len) {
  uint8_t hash_count = path_len & 63;
  uint8_t hash_size = (path_len >> 6) + 1;
  if (hash_size == 4) return false;  // Reserved for future
  return hash_count*hash_size <= MAX_PATH_SIZE;
}

size_t Packet::writePath(uint8_t* dest, const uint8_t* src, uint8_t path_len) {
  uint8_t hash_count = path_len & 63;
  uint8_t hash_size = (path_len >> 6) + 1;
  size_t len = hash_count*hash_size;
  if (!isValidPathLen(path_len)) {
    MESH_DEBUG_PRINTLN("Packet::copyPath, invalid path_len=%d", (uint32_t)path_len);
    return 0;   // Error
  }
  if (len != 0) memcpy(dest, src, len);
  return len;
}

uint8_t Packet::copyPath(uint8_t* dest, const uint8_t* src, uint8_t path_len) {
  writePath(dest, src, path_len);
  return path_len;
}

int Packet::getRawLength() const {
  return 2 + getPathByteLen() + payload_len + (hasTransportCodes() ? 4 : 0);
}

void Packet::calculatePacketHash(uint8_t* hash) const {
  uint8_t data[1 + sizeof(path_len) + MAX_PACKET_PAYLOAD];
  size_t len = 0;
  const uint8_t type = getPayloadType();
  data[len++] = type;
  if (type == PAYLOAD_TYPE_TRACE) {
    // Match upstream's two-byte path_len hash input on little-endian targets.
    // TRACE packets may revisit the same node on the return path.
    data[len++] = static_cast<uint8_t>(path_len);
    data[len++] = static_cast<uint8_t>(path_len >> 8);
  }
  memcpy(data + len, payload, payload_len);
  uint8_t digest[32];
  mesh_crypto_sha256(digest, data, len + payload_len);
  memcpy(hash, digest, MAX_HASH_SIZE);
}

uint8_t Packet::writeTo(uint8_t dest[]) const {
  if (path_len > UINT8_MAX || !isValidPathLen(path_len) || payload_len > MAX_PACKET_PAYLOAD ||
      getPayloadVer() > PAYLOAD_VER_1 || getRawLength() > MAX_TRANS_UNIT) return 0;

  uint8_t i = 0;
  dest[i++] = header;
  if (hasTransportCodes()) {
    memcpy(&dest[i], &transport_codes[0], 2); i += 2;
    memcpy(&dest[i], &transport_codes[1], 2); i += 2;
  }
  dest[i++] = path_len;
  i += writePath(&dest[i], path, path_len);
  memcpy(&dest[i], payload, payload_len); i += payload_len;
  return i;
}

bool Packet::readFrom(const uint8_t src[], uint8_t len) {
  if (len < 2) return false;
  uint8_t i = 0;
  header = src[i++];
  if (getPayloadVer() > PAYLOAD_VER_1) return false;
  if (hasTransportCodes()) {
    if (len < 6) return false;
    memcpy(&transport_codes[0], &src[i], 2); i += 2;
    memcpy(&transport_codes[1], &src[i], 2); i += 2;
  } else {
    transport_codes[0] = transport_codes[1] = 0;
  }
  path_len = src[i++];
  if (!isValidPathLen(path_len)) return false;

  const uint8_t path_bytes = getPathByteLen();
  if (path_bytes > len - i || len - i - path_bytes > MAX_PACKET_PAYLOAD) return false;
  memcpy(path, src + i, path_bytes);
  i += path_bytes;
  payload_len = len - i;
  memcpy(payload, src + i, payload_len);
  return true;
}

}