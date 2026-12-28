// Derived from MeshCore src/Mesh.cpp, revision
// 0ec908371c9e3e6c9244edff323990cfcf794a88.
// https://github.com/meshcore-dev/MeshCore
// Copyright (c) 2025 Scott Powell / rippleradios.com. MIT; see license.txt.

#include "Mesh.h"

namespace mesh {

static constexpr uint8_t TRACE_HEADER_SIZE = 9;
static constexpr uint8_t ADVERT_HEADER_SIZE = PUB_KEY_SIZE + 4 + SIGNATURE_SIZE;

static bool hasEncryptedPayload(uint16_t len, uint8_t prefix_len) {
  const int ciphertext_len = len - prefix_len - CIPHER_MAC_SIZE;
  return ciphertext_len > 0 && ciphertext_len % CIPHER_BLOCK_SIZE == 0;
}

static size_t maxPlaintextLength(uint8_t prefix_len) {
  return (MAX_PACKET_PAYLOAD - prefix_len - CIPHER_MAC_SIZE) /
         CIPHER_BLOCK_SIZE * CIPHER_BLOCK_SIZE;
}

void Mesh::begin() { Dispatcher::begin(); }

void Mesh::loop() { Dispatcher::loop(); }

bool Mesh::allowPacketForward(const mesh::Packet *) {
  return false; // by default, Transport NOT enabled
}
uint32_t Mesh::getRetransmitDelay(const mesh::Packet *packet) {
  uint32_t t = (_radio->getEstAirtimeFor(packet->getRawLength()) * 52 / 50) / 2;

  return _rng->nextInt(0, 5) * t;
}
uint32_t Mesh::getDirectRetransmitDelay(const Packet *) {
  return 0; // by default, no delay
}
uint8_t Mesh::getExtraAckTransmitCount() const { return 0; }

uint32_t Mesh::getCADFailRetryDelay() const {
  return _rng->nextInt(1, 4) * 120;
}

int Mesh::searchPeersByHash(const uint8_t *) {
  return 0; // not found
}

int Mesh::searchChannelsByHash(const uint8_t *, GroupChannel[], int) {
  return 0; // not found
}

DispatcherAction Mesh::onRecvPacket(Packet *pkt) {
  if (pkt->isRouteDirect() && pkt->getPayloadType() == PAYLOAD_TYPE_TRACE) {
    if (pkt->payload_len < TRACE_HEADER_SIZE)
      return ACTION_RELEASE;
    const uint8_t flags = pkt->payload[8];
    const uint8_t hash_size = 1 << (flags & 3);
    const uint8_t len = pkt->payload_len - TRACE_HEADER_SIZE;
    const uint8_t hops = len / hash_size;
    // TRACE uses the wire path as one SNR byte per completed hop.
    if (len % hash_size != 0 || hops > 63 || pkt->path_len > hops)
      return ACTION_RELEASE;

    const uint8_t *path_hashes = pkt->payload + TRACE_HEADER_SIZE;
    if (pkt->path_len == hops) {
      uint32_t trace_tag, auth_code;
      memcpy(&trace_tag, pkt->payload, 4);
      memcpy(&auth_code, pkt->payload + 4, 4);
      onTraceRecv(pkt, trace_tag, auth_code, flags, pkt->path, path_hashes,
                  len);
    } else if (self_id.isHashMatch(path_hashes + pkt->path_len * hash_size,
                                   hash_size) &&
               allowPacketForward(pkt) && !_tables->wasSeen(pkt)) {
      _tables->markSeen(pkt);
      pkt->path[pkt->path_len++] = pkt->_snr;

      uint32_t d = getDirectRetransmitDelay(pkt);
      return ACTION_RETRANSMIT_DELAYED(5, d); // schedule with priority 5
    }
    return ACTION_RELEASE;
  }

  if (pkt->getPayloadType() == PAYLOAD_TYPE_ACK && pkt->payload_len < 4)
    return ACTION_RELEASE;
  if (pkt->getPayloadType() == PAYLOAD_TYPE_CONTROL && pkt->payload_len == 0)
    return ACTION_RELEASE;
  if (pkt->isRouteDirect() && pkt->getPayloadType() == PAYLOAD_TYPE_CONTROL &&
      (pkt->payload[0] & 0x80) != 0) {
    if (pkt->getPathHashCount() == 0) {
      onControlDataRecv(pkt);
    }
    // just zero-hop control packets allowed (for this subset of payloads)
    return ACTION_RELEASE;
  }

  if (pkt->isRouteDirect() && pkt->getPathHashCount() > 0) {
    // check for 'early received' ACK
    if (pkt->getPayloadType() == PAYLOAD_TYPE_ACK) {
      uint32_t ack_crc;
      memcpy(&ack_crc, pkt->payload, 4);
      onAckRecv(pkt, ack_crc);
    }

    if (self_id.isHashMatch(pkt->path, pkt->getPathHashSize()) &&
        allowPacketForward(pkt)) {
      uint32_t d = getDirectRetransmitDelay(pkt);
      if (pkt->getPayloadType() == PAYLOAD_TYPE_MULTIPART) {
        return forwardMultipartDirect(pkt, d);
      } else if (pkt->getPayloadType() == PAYLOAD_TYPE_ACK) {
        if (!_tables->wasSeen(pkt)) { // don't retransmit!
          _tables->markSeen(pkt);
          removeSelfFromPath(pkt);
          routeDirectRecvAcks(pkt, d);
        }
        return ACTION_RELEASE;
      }

      if (!_tables->wasSeen(pkt)) {
        _tables->markSeen(pkt);
        removeSelfFromPath(pkt);

        return ACTION_RETRANSMIT_DELAYED(
            0, d); // Routed traffic is HIGHEST priority
      }
    }
    return ACTION_RELEASE; // this node is NOT the next hop (OR this packet has
                           // already been forwarded), so discard.
  }

  if (pkt->isRouteFlood() && filterRecvFloodPacket(pkt))
    return ACTION_RELEASE;

  DispatcherAction action = ACTION_RELEASE;

  switch (pkt->getPayloadType()) {
  case PAYLOAD_TYPE_ACK: {
    if (!_tables->wasSeen(pkt)) {
      _tables->markSeen(pkt);
      uint32_t ack_crc;
      memcpy(&ack_crc, pkt->payload, 4);
      onAckRecv(pkt, ack_crc);
      action = routeRecvPacket(pkt);
    }
    break;
  }
  case PAYLOAD_TYPE_PATH:
  case PAYLOAD_TYPE_REQ:
  case PAYLOAD_TYPE_RESPONSE:
  case PAYLOAD_TYPE_TXT_MSG: {
    constexpr int prefix_len = 2 * PATH_HASH_SIZE;
    if (!hasEncryptedPayload(pkt->payload_len, prefix_len))
      break;
    if (!_tables->wasSeen(pkt)) {
      const uint8_t dest_hash = pkt->payload[0];
      const uint8_t src_hash = pkt->payload[PATH_HASH_SIZE];
      const uint8_t *macAndData = pkt->payload + prefix_len;
      _tables->markSeen(pkt);
      // NOTE: this is a 'first packet wins' impl. When receiving from multiple
      // paths, the first to arrive wins.
      //       For flood mode, the path may not be the 'best' in terms of hops.
      // FUTURE: could send back multiple paths, using createPathReturn(), and
      // let sender choose which to use(?)

      if (self_id.isHashMatch(&dest_hash)) {
        // scan contacts DB, for all matching hashes of 'src_hash' (max 4
        // matches supported ATM)
        int num = searchPeersByHash(&src_hash);
        // for each matching contact, try to decrypt data
        bool found = false;
        for (int j = 0; j < num; j++) {
          uint8_t secret[PUB_KEY_SIZE];
          getPeerSharedSecret(secret, j);

          // decrypt, checking MAC is valid
          uint8_t data[MAX_PACKET_PAYLOAD];
          int len = Utils::MACThenDecrypt(secret, data, macAndData,
                                          pkt->payload_len - prefix_len);
          if (len > 0) { // success!
            found = true;
            if (pkt->getPayloadType() == PAYLOAD_TYPE_PATH) {
              const uint8_t path_len = data[0];
              if (!Packet::isValidPathLen(path_len))
                break;
              const uint8_t hash_size = (path_len >> 6) + 1;
              const uint8_t hash_count = path_len & 63;
              uint8_t *path = data + 1;
              int k = 1 + hash_size * hash_count;
              if (k >= len)
                break; // require the extra type after the complete path
              uint8_t extra_type =
                  data[k++] & 0x0F; // upper 4 bits reserved for future use
              uint8_t *extra = &data[k];
              uint8_t extra_len =
                  len - k; // remainder of packet (may be padded with zeroes!)
              if (onPeerPathRecv(pkt, j, secret, path, path_len, extra_type,
                                 extra, extra_len)) {
                if (pkt->isRouteFlood()) {
                  // send a reciprocal return path to sender, but send DIRECTLY!
                  mesh::Packet *rpath = createPathReturn(
                      &src_hash, secret, pkt->path, pkt->path_len, 0, NULL, 0);
                  if (rpath)
                    sendDirect(rpath, path, path_len, 500);
                }
              }
            } else {
              onPeerDataRecv(pkt, pkt->getPayloadType(), j, secret, data, len);
            }
            break;
          }
        }
        if (found) {
          pkt->markDoNotRetransmit(); // packet was for this node, so don't
                                      // retransmit
        } else {
          MESH_DEBUG_PRINTLN("%s recv matches no peers, src_hash=%02X",
                             getLogDateTime(), (uint32_t)src_hash);
        }
      }
      action = routeRecvPacket(pkt);
    }
    break;
  }
  case PAYLOAD_TYPE_ANON_REQ: {
    constexpr int prefix_len = PATH_HASH_SIZE + PUB_KEY_SIZE;
    if (!hasEncryptedPayload(pkt->payload_len, prefix_len))
      break;
    if (!_tables->wasSeen(pkt)) {
      _tables->markSeen(pkt);
      if (self_id.isHashMatch(pkt->payload)) {
        Identity sender(pkt->payload + PATH_HASH_SIZE);
        uint8_t secret[PUB_KEY_SIZE];
        if (self_id.calcSharedSecret(secret, sender)) {
          // decrypt, checking MAC is valid
          uint8_t data[MAX_PACKET_PAYLOAD];
          int len =
              Utils::MACThenDecrypt(secret, data, pkt->payload + prefix_len,
                                    pkt->payload_len - prefix_len);
          if (len > 0) { // success!
            onAnonDataRecv(pkt, secret, sender, data, len);
            pkt->markDoNotRetransmit();
          }
        }
      }
      action = routeRecvPacket(pkt);
    }
    break;
  }
  case PAYLOAD_TYPE_GRP_DATA:
  case PAYLOAD_TYPE_GRP_TXT: {
    if (!hasEncryptedPayload(pkt->payload_len, PATH_HASH_SIZE))
      break;
    if (!_tables->wasSeen(pkt)) {
      _tables->markSeen(pkt);
      // scan channels DB, for all matching hashes of 'channel_hash' (max 4
      // matches supported ATM)
      GroupChannel channels[4];
      int num = searchChannelsByHash(pkt->payload, channels, 4);
      // for each matching channel, try to decrypt data
      for (int j = 0; j < num; j++) {
        // decrypt, checking MAC is valid
        uint8_t data[MAX_PACKET_PAYLOAD];
        int len = Utils::MACThenDecrypt(channels[j].secret, data,
                                        pkt->payload + PATH_HASH_SIZE,
                                        pkt->payload_len - PATH_HASH_SIZE);
        if (len > 0) { // success!
          onGroupDataRecv(pkt, pkt->getPayloadType(), channels[j], data, len);
          break;
        }
      }
      action = routeRecvPacket(pkt);
    }
    break;
  }
  case PAYLOAD_TYPE_ADVERT: {
    if (pkt->payload_len < ADVERT_HEADER_SIZE ||
        pkt->payload_len > ADVERT_HEADER_SIZE + MAX_ADVERT_DATA_SIZE)
      break;
    Identity id(pkt->payload);
    if (self_id.matches(id.pub_key)) {
      MESH_DEBUG_PRINTLN(
          "%s Mesh::onRecvPacket(): receiving SELF advert packet",
          getLogDateTime());
    } else if (!_tables->wasSeen(pkt)) {
      _tables->markSeen(pkt);
      uint32_t timestamp;
      memcpy(&timestamp, pkt->payload + PUB_KEY_SIZE, 4);
      const uint8_t *signature = pkt->payload + PUB_KEY_SIZE + 4;
      const uint8_t *app_data = pkt->payload + ADVERT_HEADER_SIZE;
      const int app_data_len = pkt->payload_len - ADVERT_HEADER_SIZE;

      // check that signature is valid
      bool is_ok;
      {
        uint8_t message[PUB_KEY_SIZE + 4 + MAX_ADVERT_DATA_SIZE];
        int msg_len = 0;
        memcpy(&message[msg_len], id.pub_key, PUB_KEY_SIZE);
        msg_len += PUB_KEY_SIZE;
        memcpy(&message[msg_len], &timestamp, 4);
        msg_len += 4;
        memcpy(&message[msg_len], app_data, app_data_len);
        msg_len += app_data_len;

        is_ok = id.verify(signature, message, msg_len);
      }
      if (is_ok) {
        MESH_DEBUG_PRINTLN(
            "%s Mesh::onRecvPacket(): valid advertisement received!",
            getLogDateTime());
        onAdvertRecv(pkt, id, timestamp, app_data, app_data_len);
        action = routeRecvPacket(pkt);
      } else {
        MESH_DEBUG_PRINTLN("%s Mesh::onRecvPacket(): received advertisement "
                           "with forged signature! (app_data_len=%d)",
                           getLogDateTime(), app_data_len);
      }
    }
    break;
  }
  case PAYLOAD_TYPE_RAW_CUSTOM: {
    if (pkt->isRouteDirect() && !_tables->wasSeen(pkt)) {
      _tables->markSeen(pkt);
      onRawDataRecv(pkt);
      // action = routeRecvPacket(pkt);    don't flood route these (yet)
    }
    break;
  }
  case PAYLOAD_TYPE_MULTIPART:
    if (pkt->payload_len >= 5) {
      uint8_t type = pkt->payload[0] & 0x0F;

      if (type == PAYLOAD_TYPE_ACK) {
        Packet tmp;
        tmp.header = pkt->header;
        tmp.path_len = Packet::copyPath(tmp.path, pkt->path, pkt->path_len);
        tmp.transport_codes[0] = pkt->transport_codes[0];
        tmp.transport_codes[1] = pkt->transport_codes[1];
        tmp._snr = pkt->_snr;
        tmp.payload_len = pkt->payload_len - 1;
        memcpy(tmp.payload, &pkt->payload[1], tmp.payload_len);

        if (!_tables->wasSeen(&tmp)) {
          _tables->markSeen(&tmp);
          uint32_t ack_crc;
          memcpy(&ack_crc, tmp.payload, 4);

          onAckRecv(&tmp, ack_crc);
          // action = routeRecvPacket(&tmp);  // NOTE: currently not needed, as
          // multipart ACKs not sent Flood
        }
      } else {
        // FUTURE: other multipart types??
      }
    }
    break;

  default:
    MESH_DEBUG_PRINTLN(
        "%s Mesh::onRecvPacket(): unknown payload type, header: %d",
        getLogDateTime(), (int)pkt->header);
    // Don't flood route unknown packet types!   action = routeRecvPacket(pkt);
    break;
  }
  return action;
}

void Mesh::removeSelfFromPath(Packet *pkt) {
  // remove our hash from 'path'
  pkt->setPathHashCount(pkt->getPathHashCount() - 1); // decrement the count

  uint8_t sz = pkt->getPathHashSize();
  memmove(pkt->path, pkt->path + sz, pkt->getPathByteLen());
}

DispatcherAction Mesh::routeRecvPacket(Packet *packet) {
  uint8_t n = packet->getPathHashCount();
  if (packet->isRouteFlood() && !packet->isMarkedDoNotRetransmit() && n < 63 &&
      (n + 1) * packet->getPathHashSize() <= MAX_PATH_SIZE &&
      allowPacketForward(packet)) {
    // append this node's hash to 'path'
    self_id.copyHashTo(&packet->path[n * packet->getPathHashSize()],
                       packet->getPathHashSize());
    packet->setPathHashCount(n + 1);

    uint32_t d = getRetransmitDelay(packet);
    // as this propagates outwards, give it lower and lower priority
    return ACTION_RETRANSMIT_DELAYED(
        packet->getPathHashCount(),
        d); // give priority to closer sources, than ones further away
  }
  return ACTION_RELEASE;
}

DispatcherAction Mesh::forwardMultipartDirect(Packet *pkt,
                                              uint32_t delay_millis) {
  if (pkt->payload_len < 5)
    return ACTION_RELEASE;
  uint8_t remaining =
      pkt->payload[0] >>
      4; // num of packets in this multipart sequence still to be sent
  uint8_t type = pkt->payload[0] & 0x0F;

  if (type == PAYLOAD_TYPE_ACK) {
    Packet tmp;
    tmp.header = pkt->header;
    tmp.path_len = Packet::copyPath(tmp.path, pkt->path, pkt->path_len);
    tmp.payload_len = pkt->payload_len - 1;
    memcpy(tmp.payload, &pkt->payload[1], tmp.payload_len);

    if (!_tables->wasSeen(&tmp)) { // don't retransmit!
      _tables->markSeen(&tmp);
      removeSelfFromPath(&tmp);
      routeDirectRecvAcks(
          &tmp,
          delay_millis + ((uint32_t)remaining + 1) *
                             300); // expect multipart ACKs 300ms apart (x2)
    }
  }
  return ACTION_RELEASE;
}

void Mesh::routeDirectRecvAcks(Packet *packet, uint32_t delay_millis) {
  if (!packet->isMarkedDoNotRetransmit()) {
    uint8_t extra = getExtraAckTransmitCount();
    while (extra > 0) {
      auto a1 = createMultiAck(packet->payload, packet->payload_len, extra);
      if (a1) {
        a1->path_len =
            Packet::copyPath(a1->path, packet->path, packet->path_len);
        a1->header &= ~PH_ROUTE_MASK;
        a1->header |= ROUTE_TYPE_DIRECT;
        sendPacket(a1, 0, delay_millis);
        delay_millis += 300;
      }
      extra--;
    }

    auto a2 = createAck(packet->payload, packet->payload_len);
    if (a2) {
      a2->path_len = Packet::copyPath(a2->path, packet->path, packet->path_len);
      a2->header &= ~PH_ROUTE_MASK;
      a2->header |= ROUTE_TYPE_DIRECT;
      sendPacket(a2, 0, delay_millis);
    }
  }
}

Packet *Mesh::createAdvert(const LocalIdentity &id, const uint8_t *app_data,
                           size_t app_data_len) {
  if (app_data_len > MAX_ADVERT_DATA_SIZE)
    return NULL;

  Packet *packet = obtainNewPacket();
  if (packet == NULL) {
    MESH_DEBUG_PRINTLN("%s Mesh::createAdvert(): error, packet pool empty",
                       getLogDateTime());
    return NULL;
  }

  packet->header =
      (PAYLOAD_TYPE_ADVERT << PH_TYPE_SHIFT); // ROUTE_TYPE_* is set later

  int len = 0;
  memcpy(&packet->payload[len], id.pub_key, PUB_KEY_SIZE);
  len += PUB_KEY_SIZE;

  uint32_t emitted_timestamp = _rtc->getCurrentTime();
  memcpy(&packet->payload[len], &emitted_timestamp, 4);
  len += 4;

  uint8_t *signature = &packet->payload[len];
  len += SIGNATURE_SIZE; // will fill this in later

  if (app_data_len != 0) {
    memcpy(&packet->payload[len], app_data, app_data_len);
    len += app_data_len;
  }

  packet->payload_len = len;

  {
    uint8_t message[PUB_KEY_SIZE + 4 + MAX_ADVERT_DATA_SIZE];
    int msg_len = 0;
    memcpy(&message[msg_len], id.pub_key, PUB_KEY_SIZE);
    msg_len += PUB_KEY_SIZE;
    memcpy(&message[msg_len], &emitted_timestamp, 4);
    msg_len += 4;
    if (app_data_len != 0) {
      memcpy(&message[msg_len], app_data, app_data_len);
      msg_len += app_data_len;
    }

    id.sign(signature, message, msg_len);
  }

  return packet;
}

Packet *Mesh::createPathReturn(const Identity &dest, const uint8_t *secret,
                               const uint8_t *path, uint8_t path_len,
                               uint8_t extra_type, const uint8_t *extra,
                               size_t extra_len) {
  uint8_t dest_hash[PATH_HASH_SIZE];
  dest.copyHashTo(dest_hash);
  return createPathReturn(dest_hash, secret, path, path_len, extra_type, extra,
                          extra_len);
}

Packet *Mesh::createPathReturn(const uint8_t *dest_hash, const uint8_t *secret,
                               const uint8_t *path, uint8_t path_len,
                               uint8_t extra_type, const uint8_t *extra,
                               size_t extra_len) {
  if (!Packet::isValidPathLen(path_len))
    return NULL;
  const size_t path_bytes = ((path_len >> 6) + 1) * (path_len & 63);
  const size_t max_extra =
      maxPlaintextLength(2 * PATH_HASH_SIZE) - 2 - path_bytes;
  if ((extra_len != 0 ? extra_len : 4) > max_extra)
    return NULL;

  Packet *packet = obtainNewPacket();
  if (packet == NULL) {
    MESH_DEBUG_PRINTLN("%s Mesh::createPathReturn(): error, packet pool empty",
                       getLogDateTime());
    return NULL;
  }
  packet->header =
      (PAYLOAD_TYPE_PATH << PH_TYPE_SHIFT); // ROUTE_TYPE_* set later

  int len = 0;
  memcpy(&packet->payload[len], dest_hash, PATH_HASH_SIZE);
  len += PATH_HASH_SIZE;                            // dest hash
  len += self_id.copyHashTo(&packet->payload[len]); // src hash

  {
    int data_len = 0;
    uint8_t data[MAX_PACKET_PAYLOAD];

    data[data_len++] = path_len;
    if (path_bytes != 0) {
      memcpy(&data[data_len], path, path_bytes);
      data_len += path_bytes;
    }
    if (extra_len > 0) {
      data[data_len++] = extra_type;
      memcpy(&data[data_len], extra, extra_len);
      data_len += extra_len;
    } else {
      // append a timestamp, or random blob (to make packet_hash unique)
      data[data_len++] = 0xFF; // dummy payload type
      getRNG()->random(&data[data_len], 4);
      data_len += 4;
    }

    len += Utils::encryptThenMAC(secret, &packet->payload[len], data, data_len);
  }

  packet->payload_len = len;

  return packet;
}

Packet *Mesh::createDatagram(uint8_t type, const Identity &dest,
                             const uint8_t *secret, const uint8_t *data,
                             size_t data_len) {
  if (type == PAYLOAD_TYPE_TXT_MSG || type == PAYLOAD_TYPE_REQ ||
      type == PAYLOAD_TYPE_RESPONSE) {
    if (data_len == 0 || data_len > maxPlaintextLength(2 * PATH_HASH_SIZE))
      return NULL;
  } else {
    return NULL; // invalid type
  }

  Packet *packet = obtainNewPacket();
  if (packet == NULL) {
    MESH_DEBUG_PRINTLN("%s Mesh::createDatagram(): error, packet pool empty",
                       getLogDateTime());
    return NULL;
  }
  packet->header = (type << PH_TYPE_SHIFT); // ROUTE_TYPE_* set later

  int len = 0;
  len += dest.copyHashTo(&packet->payload[len]);    // dest hash
  len += self_id.copyHashTo(&packet->payload[len]); // src hash
  len += Utils::encryptThenMAC(secret, &packet->payload[len], data, data_len);

  packet->payload_len = len;

  return packet;
}

Packet *Mesh::createAnonDatagram(uint8_t type, const LocalIdentity &sender,
                                 const Identity &dest, const uint8_t *secret,
                                 const uint8_t *data, size_t data_len) {
  if (type == PAYLOAD_TYPE_ANON_REQ) {
    if (data_len == 0 ||
        data_len > maxPlaintextLength(PATH_HASH_SIZE + PUB_KEY_SIZE))
      return NULL;
  } else {
    return NULL; // invalid type
  }

  Packet *packet = obtainNewPacket();
  if (packet == NULL) {
    MESH_DEBUG_PRINTLN(
        "%s Mesh::createAnonDatagram(): error, packet pool empty",
        getLogDateTime());
    return NULL;
  }
  packet->header = (type << PH_TYPE_SHIFT); // ROUTE_TYPE_* set later

  int len = 0;
  if (type == PAYLOAD_TYPE_ANON_REQ) {
    len += dest.copyHashTo(&packet->payload[len]); // dest hash
    memcpy(&packet->payload[len], sender.pub_key, PUB_KEY_SIZE);
    len += PUB_KEY_SIZE; // sender pub_key
  } else {
    // FUTURE:
  }
  len += Utils::encryptThenMAC(secret, &packet->payload[len], data, data_len);

  packet->payload_len = len;

  return packet;
}

Packet *Mesh::createGroupDatagram(uint8_t type, const GroupChannel &channel,
                                  const uint8_t *data, size_t data_len) {
  if (!(type == PAYLOAD_TYPE_GRP_TXT || type == PAYLOAD_TYPE_GRP_DATA))
    return NULL; // invalid type
  if (data_len == 0 || data_len > maxPlaintextLength(PATH_HASH_SIZE))
    return NULL;

  Packet *packet = obtainNewPacket();
  if (packet == NULL) {
    MESH_DEBUG_PRINTLN(
        "%s Mesh::createGroupDatagram(): error, packet pool empty",
        getLogDateTime());
    return NULL;
  }
  packet->header = (type << PH_TYPE_SHIFT); // ROUTE_TYPE_* set later

  int len = 0;
  memcpy(&packet->payload[len], channel.hash, PATH_HASH_SIZE);
  len += PATH_HASH_SIZE;
  len += Utils::encryptThenMAC(channel.secret, &packet->payload[len], data,
                               data_len);

  packet->payload_len = len;

  return packet;
}

Packet *Mesh::createAck(const uint8_t *ack, uint8_t len) {
  if (len < 4 || len > MAX_PACKET_PAYLOAD)
    return NULL;
  Packet *packet = obtainNewPacket();
  if (packet == NULL) {
    MESH_DEBUG_PRINTLN("%s Mesh::createAck(): error, packet pool empty",
                       getLogDateTime());
    return NULL;
  }
  packet->header =
      (PAYLOAD_TYPE_ACK << PH_TYPE_SHIFT); // ROUTE_TYPE_* set later

  memcpy(packet->payload, ack, len);
  packet->payload_len = len;

  return packet;
}

Packet *Mesh::createMultiAck(const uint8_t *ack, uint8_t len,
                             uint8_t remaining) {
  if (len < 4 || len >= MAX_PACKET_PAYLOAD || remaining > 15)
    return NULL;
  Packet *packet = obtainNewPacket();
  if (packet == NULL) {
    MESH_DEBUG_PRINTLN("%s Mesh::createMultiAck(): error, packet pool empty",
                       getLogDateTime());
    return NULL;
  }
  packet->header =
      (PAYLOAD_TYPE_MULTIPART << PH_TYPE_SHIFT); // ROUTE_TYPE_* set later

  packet->payload[0] = (remaining << 4) | PAYLOAD_TYPE_ACK;
  memcpy(&packet->payload[1], ack, len);
  packet->payload_len = 1 + len;

  return packet;
}

Packet *Mesh::createRawData(const uint8_t *data, size_t len) {
  if (len > sizeof(Packet::payload))
    return NULL; // invalid arg

  Packet *packet = obtainNewPacket();
  if (packet == NULL) {
    MESH_DEBUG_PRINTLN("%s Mesh::createRawData(): error, packet pool empty",
                       getLogDateTime());
    return NULL;
  }
  packet->header =
      (PAYLOAD_TYPE_RAW_CUSTOM << PH_TYPE_SHIFT); // ROUTE_TYPE_* set later

  if (len != 0)
    memcpy(packet->payload, data, len);
  packet->payload_len = len;

  return packet;
}

Packet *Mesh::createTrace(uint32_t tag, uint32_t auth_code, uint8_t flags) {
  Packet *packet = obtainNewPacket();
  if (packet == NULL) {
    MESH_DEBUG_PRINTLN("%s Mesh::createTrace(): error, packet pool empty",
                       getLogDateTime());
    return NULL;
  }
  packet->header =
      (PAYLOAD_TYPE_TRACE << PH_TYPE_SHIFT); // ROUTE_TYPE_* set later

  memcpy(packet->payload, &tag, 4);
  memcpy(&packet->payload[4], &auth_code, 4);
  packet->payload[8] = flags;
  packet->payload_len =
      TRACE_HEADER_SIZE; // NOTE: path will be appended to payload[] later

  return packet;
}

Packet *Mesh::createControlData(const uint8_t *data, size_t len) {
  if (len == 0 || len > sizeof(Packet::payload))
    return NULL;

  Packet *packet = obtainNewPacket();
  if (packet == NULL) {
    MESH_DEBUG_PRINTLN("%s Mesh::createControlData(): error, packet pool empty",
                       getLogDateTime());
    return NULL;
  }
  packet->header =
      (PAYLOAD_TYPE_CONTROL << PH_TYPE_SHIFT); // ROUTE_TYPE_* set later

  memcpy(packet->payload, data, len);
  packet->payload_len = len;

  return packet;
}

void Mesh::sendFlood(Packet *packet, uint32_t delay_millis,
                     uint8_t path_hash_size) {
  if (packet->getPayloadType() == PAYLOAD_TYPE_TRACE || path_hash_size == 0 ||
      path_hash_size > 3) {
    releasePacket(packet);
    return;
  }

  packet->header &= ~PH_ROUTE_MASK;
  packet->header |= ROUTE_TYPE_FLOOD;
  packet->setPathHashSizeAndCount(path_hash_size, 0);

  uint8_t pri;
  if (packet->getPayloadType() == PAYLOAD_TYPE_PATH) {
    pri = 2;
  } else if (packet->getPayloadType() == PAYLOAD_TYPE_ADVERT) {
    pri = 3; // de-prioritie these
  } else {
    pri = 1;
  }
  sendLocalPacket(packet, pri, delay_millis);
}

void Mesh::sendFlood(Packet *packet, uint16_t *transport_codes,
                     uint32_t delay_millis, uint8_t path_hash_size) {
  if (packet->getPayloadType() == PAYLOAD_TYPE_TRACE || path_hash_size == 0 ||
      path_hash_size > 3) {
    releasePacket(packet);
    return;
  }

  packet->header &= ~PH_ROUTE_MASK;
  packet->header |= ROUTE_TYPE_TRANSPORT_FLOOD;
  packet->transport_codes[0] = transport_codes[0];
  packet->transport_codes[1] = transport_codes[1];
  packet->setPathHashSizeAndCount(path_hash_size, 0);

  uint8_t pri;
  if (packet->getPayloadType() == PAYLOAD_TYPE_PATH) {
    pri = 2;
  } else if (packet->getPayloadType() == PAYLOAD_TYPE_ADVERT) {
    pri = 3; // de-prioritie these
  } else {
    pri = 1;
  }
  sendLocalPacket(packet, pri, delay_millis);
}

void Mesh::sendDirect(Packet *packet, const uint8_t *path, uint8_t path_len,
                      uint32_t delay_millis) {
  packet->header &= ~PH_ROUTE_MASK;
  packet->header |= ROUTE_TYPE_DIRECT;

  uint8_t pri;
  if (packet->getPayloadType() ==
      PAYLOAD_TYPE_TRACE) { // TRACE packets are different
    // For TRACE, path_len is a byte count; the hashes go in the payload.
    if (packet->payload_len != TRACE_HEADER_SIZE ||
        path_len > MAX_PACKET_PAYLOAD - TRACE_HEADER_SIZE) {
      releasePacket(packet);
      return;
    }
    const uint8_t hash_size = 1 << (packet->payload[8] & 3);
    if (path_len % hash_size != 0 || path_len / hash_size > 63) {
      releasePacket(packet);
      return;
    }
    if (path_len != 0)
      memcpy(&packet->payload[packet->payload_len], path, path_len);
    packet->payload_len += path_len;

    packet->path_len = 0;
    pri = 5; // maybe make this configurable
  } else {
    if (!Packet::isValidPathLen(path_len)) {
      releasePacket(packet);
      return;
    }
    packet->path_len = Packet::copyPath(packet->path, path, path_len);
    if (packet->getPayloadType() == PAYLOAD_TYPE_PATH) {
      pri = 1; // slightly less priority
    } else {
      pri = 0;
    }
  }
  sendLocalPacket(packet, pri, delay_millis);
}

void Mesh::sendZeroHop(Packet *packet, uint32_t delay_millis) {
  packet->header &= ~PH_ROUTE_MASK;
  packet->header |= ROUTE_TYPE_DIRECT;

  packet->path_len = 0; // path_len of zero means Zero Hop
  sendLocalPacket(packet, 0, delay_millis);
}

void Mesh::sendZeroHop(Packet *packet, uint16_t *transport_codes,
                       uint32_t delay_millis) {
  packet->header &= ~PH_ROUTE_MASK;
  packet->header |= ROUTE_TYPE_TRANSPORT_DIRECT;
  packet->transport_codes[0] = transport_codes[0];
  packet->transport_codes[1] = transport_codes[1];

  packet->path_len = 0; // path_len of zero means Zero Hop
  sendLocalPacket(packet, 0, delay_millis);
}

void Mesh::sendLocalPacket(Packet *packet, uint8_t priority,
                           uint32_t delay_millis) {
  if (packet->payload_len > MAX_PACKET_PAYLOAD || delay_millis > INT32_MAX) {
    releasePacket(packet);
    return;
  }
  _tables->markSeen(packet); // ignore a later rebroadcast of our own packet
  sendPacket(packet, priority, delay_millis);
}

} // namespace mesh