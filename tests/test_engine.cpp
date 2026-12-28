// SPDX-License-Identifier: MIT
#include "../app/engine/engine.h"
extern "C" {
#include "../app/mesh/identity.h"
#include "../app/mesh/packet.h"
}
#include <assert.h>
#include <stdio.h>
#include <string.h>

struct Endpoint {
  Engine *engine;
  uint32_t now;
  uint8_t peer[32];
  uint8_t raw[255];
  size_t size;
  unsigned delivered, groups, completed, failed, acks;
  uint32_t ack, group_timestamp;
  bool on, reject_send;
  uint8_t sf, cr, path_len = EnginePathUnknown;
  uint8_t path[EnginePathBytes];
};

static uint32_t ms(void *p) { return static_cast<Endpoint *>(p)->now; }
static uint32_t utc(void *) { return 1700000000; }
static void random_bytes(void *, uint8_t *data, size_t len) {
  memset(data, 1, len);
}
static bool send(void *p, const uint8_t *data, size_t len, bool) {
  auto &e = *static_cast<Endpoint *>(p);
  assert(e.on && !e.size && len <= sizeof(e.raw));
  if (e.reject_send)
    return false;
  memcpy(e.raw, data, len);
  e.size = len;
  return true;
}
static void finished(void *) {}
static bool enabled(void *p) { return static_cast<Endpoint *>(p)->on; }
static bool busy(void *) { return false; }
static uint8_t spreading_factor(void *p) {
  return static_cast<Endpoint *>(p)->sf;
}
static uint8_t coding_rate(void *p) { return static_cast<Endpoint *>(p)->cr; }
static bool channel(void *, unsigned slot, uint8_t *hash, uint8_t key[16]) {
  if (slot != 3)
    return false;
  *hash = mesh_test_channel.hash;
  memcpy(key, mesh_test_channel.key, 16);
  return true;
}
static void group(void *p, unsigned slot, uint32_t timestamp, uint8_t,
                  const uint8_t *text, size_t len) {
  auto &e = *static_cast<Endpoint *>(p);
  assert(slot == 3 && timestamp == e.group_timestamp);
  assert(len == 8 && !memcmp(text, "FZ: Test", len));
  ++e.groups;
}
static bool peer(void *p, unsigned slot, uint8_t hash, uint8_t key[32]) {
  const uint8_t *candidate = static_cast<Endpoint *>(p)->peer;
  if (slot != 99 || candidate[0] != hash)
    return false;
  memcpy(key, candidate, 32);
  return true;
}
static size_t path_bytes(uint8_t length) {
  return (length & 63) * ((length >> 6) + 1);
}
static uint8_t load_path(void *p, const uint8_t key[32], uint8_t *path) {
  auto &e = *static_cast<Endpoint *>(p);
  assert(!memcmp(e.peer, key, 32));
  if (e.path_len != EnginePathUnknown)
    memcpy(path, e.path, path_bytes(e.path_len));
  return e.path_len;
}
static void learn_path(void *p, const uint8_t key[32], const uint8_t *path,
                       uint8_t length) {
  auto &e = *static_cast<Endpoint *>(p);
  assert(!memcmp(e.peer, key, 32));
  memcpy(e.path, path, path_bytes(length));
  e.path_len = length;
}
static bool message(void *p, const uint8_t key[32], uint32_t stamp, uint8_t,
                    const uint8_t *text, size_t len) {
  auto &e = *static_cast<Endpoint *>(p);
  assert(!memcmp(e.peer, key, 32));
  assert(stamp >= 1700000000 && len == 4 && !memcmp(text, "test", 4));
  ++e.delivered;
  return true;
}
static void ack(void *p, uint32_t tag) {
  auto &e = *static_cast<Endpoint *>(p);
  e.ack = tag;
  ++e.acks;
}
static void sent(void *p, bool ok) {
  auto &e = *static_cast<Endpoint *>(p);
  if (ok)
    ++e.completed;
  else
    ++e.failed;
}
static const EngineHooks hooks = {
    ms,      utc,  random_bytes,     send,        finished,
    enabled, busy, spreading_factor, coding_rate, channel,
    group,   peer, load_path,        learn_path,  message,
    ack,     sent,
};

static void move(Endpoint &from, Endpoint &to) {
  assert(from.size);
  engine_tx_result(from.engine, true);
  engine_rx(to.engine, from.raw, from.size);
  from.size = 0;
}

static void roundtrip(uint8_t sf, uint8_t cr) {
  Endpoint a{}, b{};
  a.sf = b.sf = sf;
  a.cr = b.cr = cr;
  b.group_timestamp = 1700000000;
  a.group_timestamp = b.group_timestamp + 1;
  uint8_t sa[32] = {1}, sb[32] = {2};
  a.now = b.now =
      0xffffff00u; // exercise deadline wrap as part of the round trip
  mesh_identity_key(a.peer, sb);
  mesh_identity_key(b.peer, sa);
  a.engine = engine_alloc(sa, &hooks, &a);
  b.engine = engine_alloc(sb, &hooks, &b);
  assert(a.engine && b.engine);
  const uint8_t text[] = {'t', 'e', 's', 't'};
  uint32_t expected;
  bool flood;
  assert(!engine_direct(a.engine, a.peer, utc(nullptr), 0, text, sizeof(text),
                        &expected, &flood));
  a.on = true;
  assert(engine_direct(a.engine, a.peer, utc(nullptr), 0, text, sizeof(text),
                       &expected, &flood) &&
         flood);
  a.on = false; // disable before the dispatcher can hand off the first burst
  engine_loop(a.engine);
  assert(!a.size && a.failed == 1);
  a.on = b.on = true;
  assert(engine_direct(a.engine, a.peer, utc(nullptr), 0, text, sizeof(text),
                       &expected, &flood) &&
         flood);
  engine_loop(a.engine);
  move(a, b);
  assert(a.completed == 1 && b.delivered == 1);
  b.now += 300;
  a.now += 300;
  engine_loop(b.engine);
  move(b, a);
  assert(a.acks == 1 && a.ack == expected && a.path_len == 0);
  assert(engine_direct(a.engine, a.peer, utc(nullptr) + 1, 0, text,
                       sizeof(text), &expected, &flood) &&
         !flood);
  engine_loop(a.engine);
  move(a, b);
  b.now += 200;
  a.now += 200;
  engine_loop(b.engine);
  assert(b.size && (b.raw[0] & 3) == 1); // no route back: ACK must flood
  move(b, a);
  assert(a.acks == 2 && a.ack == expected && b.delivered == 2);

  a.now += 350;
  b.now = a.now;
  engine_loop(a.engine);
  assert(a.size && (a.raw[0] & 3) == 2);
  move(a, b);
  assert(b.path_len == 0); // reciprocal path learned by the original recipient
  engine_free(b.engine);
  b.engine = engine_alloc(sb, &hooks, &b);
  assert(b.engine);
  // A retry can carry the same delivery tag but a different extended attempt.
  // Both replies must survive the sender's duplicate filter.
  uint32_t original = 0;
  const uint8_t attempts[] = {0, 4};
  for (uint8_t attempt : attempts) {
    assert(engine_direct(a.engine, a.peer, utc(nullptr) + 2, attempt, text,
                         sizeof(text), &expected, &flood) &&
           !flood);
    if (!attempt)
      original = expected;
    else
      assert(expected == original);
    engine_loop(a.engine);
    move(a, b);
    a.now += 300;
    b.now = a.now;
    engine_loop(b.engine);
    assert(b.size == 8 && (b.raw[0] & 3) == 2 && b.raw[6] == attempt);
    move(b, a);
    assert(a.ack == original && a.acks == (attempt ? 4u : 3u));
  }
  assert(engine_group(a.engine, mesh_test_channel.key, mesh_test_channel.hash,
                      1700000000, "FZ: Test"));
  engine_loop(a.engine);
  MeshPacket decoded;
  mesh_parse(&decoded, a.raw, a.size);
  assert(decoded.channel_mac && !strcmp(decoded.text, "FZ: Test"));
  move(a, b);
  uint8_t app[32];
  size_t size = mesh_advert_data(app, "Alice", nullptr);
  assert(engine_advert(a.engine, app, size));
  engine_loop(a.engine);
  mesh_parse(&decoded, a.raw, a.size);
  assert(decoded.verified && !strcmp(decoded.text, "Alice"));
  move(a, b);
  assert(a.completed == 6 && b.groups == 1 && !b.size);

  // A live TX can defer one receive. The caller's scratch packet may be
  // reused immediately, and a second frame must not replace the first.
  assert(engine_advert(a.engine, app, size));
  engine_loop(a.engine);
  assert(a.size);
  uint8_t incoming[255];
  size_t n = mesh_channel_packet(incoming, a.group_timestamp, "FZ: Test");
  engine_rx(a.engine, incoming, n);
  assert(!a.groups);
  n = mesh_channel_packet(incoming, a.group_timestamp + 1, "FZ: Test");
  engine_rx(a.engine, incoming, n);
  memset(incoming, 0, sizeof(incoming));
  engine_tx_result(a.engine, true);
  engine_loop(a.engine);
  assert(a.completed == 7 && a.groups == 1);

  // A radio handoff failure releases the packet and allows a later request.
  Endpoint c{};
  c.sf = sf;
  c.cr = cr;
  c.on = true;
  c.reject_send = true;
  c.engine = engine_alloc(sa, &hooks, &c);
  assert(c.engine);
  assert(engine_advert(c.engine, app, size));
  engine_loop(c.engine);
  assert(c.failed == 1 && !c.completed && !c.size);
  c.reject_send = false;
  assert(engine_advert(c.engine, app, size));
  engine_loop(c.engine);
  assert(c.size);
  engine_tx_result(c.engine, true);
  assert(c.completed == 1 && c.failed == 1);
  engine_free(c.engine);

  engine_free(a.engine);
  engine_free(b.engine);
}

int main() {
  for (uint8_t sf = 7; sf <= 8; ++sf)
    for (uint8_t cr = 5; cr <= 8; ++cr)
      roundtrip(sf, cr);
  puts("Engine SF7/SF8: TX toggle, stock-radio bridge, flood DM, path return, "
       "routed DM, ACK, group and signed advert passed");
}
