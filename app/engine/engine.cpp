// SPDX-License-Identifier: MIT
#include "engine.h"
#include "../phy/profile.h"
#include "vendor/Mesh.h"
#include <new>
#include <stdlib.h>
#include <string.h>

namespace {
struct Platform : mesh::MillisecondClock, mesh::RTCClock, mesh::RNG {
  const EngineHooks &io;
  void *ctx;
  Platform(const EngineHooks &hooks, void *context) : io(hooks), ctx(context) {}
  unsigned long getMillis() override { return io.ms(ctx); }
  uint32_t getCurrentTime() override { return io.utc(ctx); }
  void setCurrentTime(uint32_t) override {
  } // Clock writes belong to the companion.
  void random(uint8_t *dst, size_t len) override { io.random(ctx, dst, len); }
};

enum {
  PoolSize = 8,
  MaxContacts = 100,
  MatchSlots = 8,
  AckDelay = 200,
  MaxChannels = 40
};
struct Pool : mesh::PacketManager {
  enum State { Free, Taken, In, Out };
  struct Slot {
    mesh::Packet packet;
    uint32_t due;
    uint8_t priority;
    State state;
  } slots[PoolSize]{};
  Slot *find(const mesh::Packet *packet) {
    for (auto &slot : slots)
      if (&slot.packet == packet)
        return &slot;
    return nullptr;
  }
  static bool ready(uint32_t now, uint32_t due) {
    return uint32_t(now - due) < 0x80000000u;
  }
  mesh::Packet *allocNew() override {
    for (auto &slot : slots)
      if (slot.state == Free) {
        slot.state = Taken;
        return &slot.packet;
      }
    return nullptr;
  }
  void free(mesh::Packet *packet) override { find(packet)->state = Free; }
  void queueOutbound(mesh::Packet *packet, uint8_t priority,
                     uint32_t due) override {
    auto &slot = *find(packet);
    slot.due = due;
    slot.priority = priority;
    slot.state = Out;
  }
  void queueInbound(mesh::Packet *packet, uint32_t due) override {
    auto &slot = *find(packet);
    slot.due = due;
    slot.priority = 0;
    slot.state = In;
  }
  int getOutboundCount(uint32_t now) const override {
    int n = 0;
    for (const auto &slot : slots)
      if (slot.state == Out && ready(now, slot.due))
        ++n;
    return n;
  }
  int count(State state) const {
    int n = 0;
    for (const auto &slot : slots)
      if (slot.state == state)
        ++n;
    return n;
  }
  int getOutboundTotal() const override { return count(Out); }
  int getFreeCount() const override { return count(Free); }
  mesh::Packet *getOutboundByIdx(int n) override {
    for (auto &slot : slots)
      if (slot.state == Out && n-- == 0)
        return &slot.packet;
    return nullptr;
  }
  mesh::Packet *removeOutboundByIdx(int n) override {
    auto *packet = getOutboundByIdx(n);
    if (packet)
      find(packet)->state = Taken;
    return packet;
  }
  mesh::Packet *next(State state, uint32_t now) {
    Slot *best = nullptr;
    for (auto &slot : slots)
      if (slot.state == state && ready(now, slot.due)) {
        if (!best || slot.priority < best->priority ||
            (slot.priority == best->priority &&
             (now - slot.due) > (now - best->due)))
          best = &slot;
      }
    if (!best)
      return nullptr;
    best->state = Taken;
    return &best->packet;
  }
  mesh::Packet *getNextInbound(uint32_t now) override { return next(In, now); }
  mesh::Packet *getNextOutbound(uint32_t now) override {
    return next(Out, now);
  }
};

struct Seen : mesh::MeshTables {
  struct Entry {
    uint8_t hash[MAX_HASH_SIZE];
    bool valid;
  } entries[64]{};
  unsigned head = 0;
  Entry *find(const mesh::Packet *packet) {
    uint8_t hash[MAX_HASH_SIZE];
    packet->calculatePacketHash(hash);
    for (auto &entry : entries)
      if (entry.valid && !memcmp(entry.hash, hash, sizeof(hash)))
        return &entry;
    return nullptr;
  }
  bool wasSeen(const mesh::Packet *packet) override {
    return find(packet) != nullptr;
  }
  void markSeen(const mesh::Packet *packet) override {
    auto &e = entries[head];
    packet->calculatePacketHash(e.hash);
    e.valid = true;
    head = (head + 1) % 64;
  }
  void clear(const mesh::Packet *packet) override {
    if (auto *e = find(packet))
      e->valid = false;
  }
};

struct Bridge : mesh::Radio {
  Platform &p;
  // Peer matching runs only after recvRaw has copied out the frame: the stock
  // scorer never queues delayed RX. A frame waiting on TX can use these bytes.
  struct Match {
    uint8_t key[32], secret[32];
  } matches[MatchSlots];
  static_assert(sizeof(matches) >= MAX_TRANS_UNIT);
  const void *incoming = nullptr;
  uint8_t size = 0;
  bool app = false, transmitting = false, sent = false;
  explicit Bridge(Platform &platform) : p(platform) {}
  int recvRaw(uint8_t *data, int capacity) override {
    const int n = size;
    const void *frame = incoming;
    size = 0;
    incoming = nullptr;
    if (!n || n > capacity)
      return 0;
    memcpy(data, frame, n);
    return n;
  }
  uint32_t getEstAirtimeFor(int len) override {
    return (radio_airtime_us(p.io.sf(p.ctx), p.io.cr(p.ctx), len) + 999u) /
           1000u;
  }
  float packetScore(float, int) override { return 1.0f; } // No SNR estimator.
  bool startSendRaw(const uint8_t *data, int len) override {
    sent = false;
    return transmitting =
               p.io.tx_enabled(p.ctx) && p.io.send(p.ctx, data, len, app);
  }
  bool isSendComplete() override { return sent; }
  bool isInRecvMode() const override { return !transmitting; }
  bool isReceiving() override { return p.io.rx_busy(p.ctx); }
  void onSendFinished() override {
    transmitting = sent = false;
    p.io.tx_finished(p.ctx);
  }
};

static void put32(uint8_t *out, uint32_t value) {
  for (unsigned i = 0; i < 4; ++i)
    out[i] = static_cast<uint8_t>(value >> (8 * i));
}
static uint32_t get32(const uint8_t *p) {
  return p[0] | uint32_t(p[1]) << 8 | uint32_t(p[2]) << 16 |
         uint32_t(p[3]) << 24;
}
} // namespace

struct Engine final : Platform, Bridge, Pool, Seen, mesh::Mesh {
  static_assert(EnginePathBytes == MAX_PATH_SIZE);
  mesh::Packet *app_packet = nullptr;
  // The earliest due packet is chosen by the Dispatcher. Inform the radio
  // whether it will send an app request or an autonomous response.
  mesh::Packet *getNextOutbound(uint32_t now) override {
    auto *packet = Pool::getNextOutbound(now);
    app = packet && packet == app_packet;
    return packet;
  }
  Engine(const EngineHooks &hooks, void *context, const uint8_t seed[32])
      : Platform(hooks, context), Bridge(static_cast<Platform &>(*this)),
        Mesh(static_cast<Bridge &>(*this), static_cast<Platform &>(*this),
             static_cast<Platform &>(*this), static_cast<Platform &>(*this),
             static_cast<Pool &>(*this), static_cast<Seen &>(*this)) {
    self_id.loadSeed(seed);
    Mesh::begin();
  }
  bool allowPacketForward(const mesh::Packet *) override { return false; }
  float getAirtimeBudgetFactor() const override { return 99.0f; }
  void finish(mesh::Packet *packet, bool ok) {
    if (packet == app_packet) {
      app_packet = nullptr;
      io.sent(ctx, ok);
    }
  }
  void logTx(mesh::Packet *packet, int) override { finish(packet, true); }
  void logTxFail(mesh::Packet *packet, int) override { finish(packet, false); }
  void poll() {
    if (!io.tx_enabled(ctx)) {
      while (auto *packet = removeOutboundByIdx(0)) {
        finish(packet, false);
        Pool::free(packet);
      }
    }
    Mesh::loop();
  }
  int searchPeersByHash(const uint8_t *hash) override {
    int matched = 0;
    for (unsigned i = 0; i < MaxContacts && matched < MatchSlots; ++i) {
      auto &m = matches[matched];
      if (io.peer(ctx, i, *hash, m.key) &&
          self_id.calcSharedSecret(m.secret, m.key))
        ++matched;
    }
    return matched;
  }
  void getPeerSharedSecret(uint8_t *secret, int index) override {
    memcpy(secret, matches[index].secret, PUB_KEY_SIZE);
  }
  int searchChannelsByHash(const uint8_t *hash, mesh::GroupChannel channels[],
                           int max_matches) override {
    int n = 0;
    for (unsigned i = 0; i < MaxChannels && n < max_matches; ++i) {
      uint8_t id, key[16];
      if (!io.channel(ctx, i, &id, key) || id != *hash)
        continue;
      channels[n].hash[0] = id;
      memcpy(channels[n].secret, key, sizeof(key));
      memset(channels[n].secret + sizeof(key), 0, PUB_KEY_SIZE - sizeof(key));
      ++n;
    }
    return n;
  }

  void onGroupDataRecv(mesh::Packet *packet, uint8_t type,
                       const mesh::GroupChannel &channel, uint8_t *data,
                       size_t len) override {
    if (type != PAYLOAD_TYPE_GRP_TXT || len <= 5 || (data[4] >> 2))
      return;
    while (len > 5 && !data[len - 1])
      --len;
    if (len == 5)
      return;
    for (unsigned i = 0; i < MaxChannels; ++i) {
      uint8_t id, key[16];
      if (io.channel(ctx, i, &id, key) && id == channel.hash[0] &&
          !memcmp(key, channel.secret, sizeof(key))) {
        io.group(ctx, i, get32(data),
                 packet->isRouteFlood() ? packet->path_len : 0xff, data + 5,
                 len - 5);
        return;
      }
    }
  }

  void onAckRecv(mesh::Packet *, uint32_t tag) override { io.ack(ctx, tag); }
  bool onPeerPathRecv(mesh::Packet *, int index, const uint8_t *, uint8_t *path,
                      uint8_t length, uint8_t type, uint8_t *extra,
                      uint8_t extra_len) override {
    if (!mesh::Packet::isValidPathLen(length))
      return false;
    const uint8_t *key = matches[index].key;
    io.learn_path(ctx, key, path, length);
    if (type == PAYLOAD_TYPE_ACK && extra_len >= 4)
      io.ack(ctx, get32(extra));
    // The vendor responds to a flood PATH with one direct reciprocal PATH.
    // A direct PATH never generates another response.
    return io.tx_enabled(ctx);
  }
  void onPeerDataRecv(mesh::Packet *packet, uint8_t type, int index,
                      const uint8_t *secret, uint8_t *data,
                      size_t len) override {
    if (type != PAYLOAD_TYPE_TXT_MSG || len <= 5 || (data[4] >> 2))
      return;
    size_t end = len;
    const uint8_t *terminator =
        static_cast<const uint8_t *>(memchr(data + 5, 0, len - 5));
    if (terminator)
      end = terminator - data;
    const uint8_t *key = matches[index].key;
    if (end == 5 ||
        !io.message(ctx, key, get32(data),
                    packet->isRouteFlood() ? packet->path_len : 0xff, data + 5,
                    end - 5) ||
        !io.tx_enabled(ctx))
      return;
    // Keep the 4-byte delivery tag. The extended attempt and a random byte
    // distinguish ACK packets when a retry repeats the same delivery tag.
    uint8_t tag[6];
    mesh::Utils::sha256(tag, 4, data, static_cast<int>(end), key, PUB_KEY_SIZE);
    tag[4] = end + 1 < len ? data[end + 1] : 0;
    io.random(ctx, tag + 5, 1);
    mesh::Identity peer;
    memcpy(peer.pub_key, key, 32);
    if (packet->isRouteFlood()) {
      if (auto *answer =
              createPathReturn(peer, secret, packet->path, packet->path_len,
                               PAYLOAD_TYPE_ACK, tag, sizeof(tag)))
        sendFlood(answer, AckDelay, packet->getPathHashSize());
    } else if (auto *answer = createAck(tag, sizeof(tag))) {
      uint8_t path[EnginePathBytes];
      uint8_t length = io.load_path(ctx, key, path);
      if (mesh::Packet::isValidPathLen(length))
        sendDirect(answer, path, length, AckDelay);
      else
        sendFlood(answer, AckDelay);
    }
  }
  bool start(mesh::Packet *packet, const uint8_t *path = nullptr,
             uint8_t length = EnginePathUnknown) {
    if (!packet)
      return false;
    app_packet = packet;
    if (mesh::Packet::isValidPathLen(length))
      sendDirect(packet, path, length);
    else
      sendFlood(packet);
    // The vendor send methods release rejected packets synchronously.
    if (Pool::find(packet)->state == Free) {
      app_packet = nullptr;
      return false;
    }
    return true;
  }
  bool available() const { return !app_packet && io.tx_enabled(ctx); }
};

Engine *engine_alloc(const uint8_t seed[32], const EngineHooks *hooks,
                     void *context) {
  void *mem = malloc(sizeof(Engine));
  return mem ? new (mem) Engine(*hooks, context, seed) : nullptr;
}
void engine_free(Engine *e) {
  if (e) {
    e->~Engine();
    volatile uint8_t *bytes = reinterpret_cast<volatile uint8_t *>(e);
    for (size_t i = 0; i < sizeof(Engine); ++i)
      bytes[i] = 0;
    free(e);
  }
}
void engine_loop(Engine *e) {
  if (e)
    e->poll();
}
void engine_rx(Engine *e, const uint8_t *data, size_t len) {
  if (!e || !len || len > MAX_TRANS_UNIT)
    return;
  e->poll();
  if (e->size)
    return; // Only one frame can wait for an in-progress TX.
  e->incoming = data;
  e->size = static_cast<uint8_t>(len);
  e->poll();
  if (e->size) {
    // The dispatcher is still waiting on TX; the caller owns data.
    memcpy(e->matches, data, len);
    e->incoming = e->matches;
  }
}
void engine_tx_result(Engine *e, bool success) {
  if (e && e->transmitting) {
    e->sent = success;
    e->poll();
  }
}
bool engine_advert(Engine *e, const uint8_t *data, size_t len) {
  return e && e->available() &&
         e->start(e->createAdvert(e->self_id, data, len));
}
bool engine_group(Engine *e, const uint8_t key[16], uint8_t hash,
                  uint32_t timestamp, const char *text) {
  if (!e || !e->available())
    return false;
  uint8_t data[5 + MAX_GROUP_DATA_LENGTH];
  size_t n = strlen(text);
  if (!n || n > MAX_GROUP_DATA_LENGTH - 5)
    return false;
  put32(data, timestamp);
  data[4] = 0;
  memcpy(data + 5, text, n);
  mesh::GroupChannel channel{};
  channel.hash[0] = hash;
  memcpy(channel.secret, key, 16);
  return e->start(
      e->createGroupDatagram(PAYLOAD_TYPE_GRP_TXT, channel, data, n + 5));
}
bool engine_direct(Engine *e, const uint8_t key[32], uint32_t timestamp,
                   uint8_t attempt, const uint8_t *text, size_t len,
                   uint32_t *tag, bool *flood) {
  if (!e || !e->available() || !len || len > (attempt > 3 ? 157u : 159u))
    return false;
  mesh::Identity peer;
  memcpy(peer.pub_key, key, 32);
  uint8_t secret[32], data[164];
  if (!e->self_id.calcSharedSecret(secret, key))
    return false;
  put32(data, timestamp);
  data[4] = attempt & 3;
  memcpy(data + 5, text, len);
  uint8_t digest[4];
  size_t size = len + 5;
  mesh::Utils::sha256(digest, sizeof(digest), data, size, e->self_id.pub_key,
                      PUB_KEY_SIZE);
  *tag = get32(digest);
  if (attempt > 3) {
    data[size++] = 0;
    data[size++] = attempt;
  }
  uint8_t path[EnginePathBytes];
  uint8_t length = e->io.load_path(e->ctx, key, path);
  *flood = !mesh::Packet::isValidPathLen(length);
  return e->start(
      e->createDatagram(PAYLOAD_TYPE_TXT_MSG, peer, secret, data, size), path,
      length);
}
