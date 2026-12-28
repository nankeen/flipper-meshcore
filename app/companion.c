// SPDX-License-Identifier: MIT
// Wire layouts: MeshCore examples/companion_radio/MyMesh.cpp. The USB worker
// is the only writer of the contact list, offline queue and protocol session.
#include "companion.h"
#include "bench.h"
#include "discovery.h"
#include "engine/engine.h"
#include "inbox.h"
#include "mesh/channel.h"
#include "mesh/crypto_port.h"
#include "mesh/identity.h"
#include "node.h"
#include "phy/profile.h"
#include "serial.h"
#include "traffic.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <toolbox/saved_struct.h>

enum {
  MaxContacts = 100,
  ContactSize = 148,
  MaxLine = 159,
  MaxChannels = 40,
  AckSlots = 8
};
enum { Unsupported = 1, NotFound, Full, BadState, FileError, Illegal };
enum { Starting, Ready, Active, NoUsb, NoIdentity };
typedef struct {
  uint8_t key[32], type, flags, path_len, path[EnginePathBytes];
  char name[32];
  uint32_t timestamp, latitude, longitude, modified;
} Contact;
typedef struct {
  uint32_t modified; // Zero marks an empty slot.
  uint8_t prefix[6];
  bool damaged;
} ContactIndexEntry;
typedef struct {
  uint32_t modified;
  uint8_t size, data[134];
} Advert;

// Two independently committed generations per slot. Legacy advert files are
// never overwritten; a tombstone prevents them reappearing after removal.
typedef struct {
  uint32_t generation;
  uint8_t active;
  Contact contact;
  Advert advert;
} ContactRecord;
typedef struct {
  uint32_t tag, since, generation;
  bool active;
} AckSlot;
struct Companion {
  MeshSerial usb;
  MeshBle *ble;
  Storage *storage;
  Node node;
  char name[32];
  uint8_t
      location[8]; // Signed little-endian microdegrees; sharing defaults off.
  uint8_t manual_contacts, share_location;
  atomic_uint offset, status, sf, cr, tx_epoch, live_token;
  uint32_t token_counter;
  atomic_bool tx_enabled, rx_busy;
  Engine *engine;
  int8_t tx_power;
  MeshChannel channels[MaxChannels];
  FuriMessageQueue *outbound;
  uint8_t version[2];
  atomic_bool usb_started, ble_started, ble_ready;
  bool sending, pending_ble, pending_direct, pending_flood, usb_ready;
  uint32_t pending_generation, pending_epoch, pending_tag;
  AckSlot ack[2][AckSlots];
  uint8_t ack_next[2];
  uint8_t origin;
  ContactIndexEntry contact_index[MaxContacts];
  uint32_t lastmod;
  unsigned inbox_count;
  bool inbox_ready;
  DiscoveryLimit discovery;
  uint8_t delivered_dm[InboxLimit][8];
  uint8_t delivered_count, delivered_head;
};

static uint32_t get32(const uint8_t *b) {
  return b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) |
         ((uint32_t)b[3] << 24);
}
static bool coordinate_valid(uint32_t value, uint32_t limit) {
  // Accept [-limit, limit] encoded in two's complement.
  return value <= limit || value >= (uint32_t)(0u - limit);
}

static bool location_valid(const uint8_t *location) {
  return coordinate_valid(get32(location), 90000000u) &&
         coordinate_valid(get32(location + 4), 180000000u);
}

static void put32(uint8_t *b, uint32_t x) {
  for (unsigned i = 0; i < 4; ++i)
    b[i] = x >> (8 * i);
}
static bool reply(Companion *c, const uint8_t *bytes, size_t len) {
  if (c->origin)
    return ble_send(c->ble, bytes, len);
  return serial_reply(&c->usb, bytes, len);
}
static void status(Companion *c, uint8_t error) {
  uint8_t buf[] = {error ? 1 : 0, error};
  reply(c, buf, error ? 2 : 1);
}
static void push(Companion *c, uint8_t code) {
  if (c->usb_started)
    serial_reply(&c->usb, &code, 1);
  if (c->ble_started)
    ble_send(c->ble, &code, 1);
}
uint32_t companion_time(const Companion *c) {
  return furi_hal_rtc_get_timestamp() + c->offset;
}

static void contact_path(char path[64], unsigned i) {
  snprintf(path, 64, TRAFFIC_DIR "/contact%02u.bin", i);
}
static void contact_from_advert(Contact *ct, const MeshPacket *p,
                                uint32_t modified) {
  memset(ct, 0, sizeof(*ct));
  ct->path_len = EnginePathUnknown;
  memcpy(ct->key, p->key, 32);
  ct->type = p->advert_type;
  memcpy(ct->name, p->text, sizeof(ct->name));
  ct->timestamp = p->timestamp;
  ct->latitude = p->latitude;
  ct->longitude = p->longitude;
  ct->modified = modified;
}

static void index_contact(Companion *c, unsigned i, const uint8_t key[32],
                          uint32_t modified) {
  ContactIndexEntry *entry = &c->contact_index[i];
  memcpy(entry->prefix, key, sizeof(entry->prefix));
  entry->modified = modified;
  if (modified > c->lastmod)
    c->lastmod = modified;
}

static void contact_generation_path(char path[64], unsigned index,
                                    unsigned copy) {
  snprintf(path, 64, TRAFFIC_DIR "/contact%02u.%c", index, 'a' + copy);
}

// Missing and unreadable are deliberately distinct: an unknown version or a
// failed read must never cause a slot to be reused or an old advert
// resurrected.
static int contact_file_state(const Companion *c, const char *path) {
  FS_Error error = storage_common_stat(c->storage, path, NULL);
  return error == FSE_OK ? 1 : error == FSE_NOT_EXIST ? 0 : -1;
}

static bool read_contact_record(const Companion *c, unsigned index,
                                ContactRecord *record) {
  ContactRecord candidate;
  bool have = false;
  memset(record, 0, sizeof(*record));
  for (unsigned copy = 0; copy < 2; ++copy) {
    char path[64];
    contact_generation_path(path, index, copy);
    int state = contact_file_state(c, path);
    if (state < 0)
      return false;
    if (!state)
      continue;
    if (!saved_struct_load(path, &candidate, sizeof(candidate), 0x48, 1) ||
        !candidate.generation || candidate.active > 1 ||
        (candidate.active && !candidate.contact.modified))
      return false;
    if (!have || candidate.generation > record->generation) {
      *record = candidate;
      have = true;
    } else if (candidate.generation == record->generation) {
      return false;
    }
  }
  if (have)
    return true;

  char path[64];
  contact_path(path, index);
  int state = contact_file_state(c, path);
  if (state <= 0)
    return state == 0;
  Advert advert;
  if (!saved_struct_load(path, &advert, sizeof(advert), 0x41, 1) ||
      advert.size < 103 || advert.size > sizeof(advert.data) ||
      !advert.modified || advert.data[0] != 0x12 || advert.data[1] != 0)
    return false;
  MeshPacket packet;
  mesh_parse(&packet, advert.data, advert.size);
  if (!packet.verified)
    return false;
  record->active = 1;
  record->advert = advert;
  contact_from_advert(&record->contact, &packet, advert.modified);
  return true;
}

static bool write_contact_record(const Companion *c, unsigned index,
                                 ContactRecord *record) {
  ContactRecord current, other;
  if (!read_contact_record(c, index, &current) ||
      current.generation == UINT32_MAX)
    return false;
  unsigned target = 0;
  char path[64];
  contact_generation_path(path, index, 0);
  int state = contact_file_state(c, path);
  if (state < 0)
    return false;
  if (state) {
    if (!saved_struct_load(path, &other, sizeof(other), 0x48, 1))
      return false;
    if (other.generation == current.generation)
      target = 1;
  }
  contact_generation_path(path, index, target);
  record->generation = current.generation + 1;
  return saved_struct_save(path, record, sizeof(*record), 0x48, 1);
}

static bool load_contact(const Companion *c, unsigned index, Contact *ct) {
  ContactRecord record;
  if (!read_contact_record(c, index, &record) || !record.active)
    return false;
  *ct = record.contact;
  return true;
}

static void contacts_index_load(Companion *c) {
  for (unsigned i = 0; i < MaxContacts; ++i) {
    ContactRecord record;
    if (!read_contact_record(c, i, &record)) {
      // Reserve unreadable slots; a later write must not destroy their data.
      c->contact_index[i].modified = UINT32_MAX;
      c->contact_index[i].damaged = true;
    } else if (record.active) {
      // Keep the legacy advert untouched until its versioned copy is committed.
      if (!record.generation && !write_contact_record(c, i, &record))
        FURI_LOG_W("MeshContact", "Legacy migration failed for slot %u", i);
      index_contact(c, i, record.contact.key, record.contact.modified);
    }
  }
}

static int find_record(const Companion *c, const uint8_t *key,
                       ContactRecord *record) {
  bool unreadable = false;
  for (int i = 0; i < MaxContacts; ++i) {
    const ContactIndexEntry *entry = &c->contact_index[i];
    if (!key) {
      if (!entry->modified)
        return i;
    } else if (entry->damaged) {
      unreadable = true;
    } else if (entry->modified &&
               !memcmp(key, entry->prefix, sizeof(entry->prefix))) {
      if (!read_contact_record(c, i, record) || !record->active)
        unreadable = true;
      else if (!memcmp(key, record->contact.key, 32))
        return i;
    }
  }
  return unreadable ? -2 : -1;
}

static int find(const Companion *c, const uint8_t *key) {
  ContactRecord record;
  return find_record(c, key, &record);
}

static size_t path_bytes(uint8_t length) {
  return (length & 63) * ((length >> 6) + 1);
}

static bool path_valid(uint8_t length) {
  return (length >> 6) < 3 && path_bytes(length) <= EnginePathBytes;
}

static void contact_frame(uint8_t buf[ContactSize], const Contact *ct,
                          uint8_t code) {
  memset(buf, 0, ContactSize);
  buf[0] = code;
  memcpy(buf + 1, ct->key, 32);
  buf[33] = ct->type;
  buf[34] = ct->flags;
  buf[35] = ct->path_len;
  memcpy(buf + 36, ct->path, 64);
  memcpy(buf + 100, ct->name, 32);
  put32(buf + 132, ct->timestamp);
  put32(buf + 136, ct->latitude);
  put32(buf + 140, ct->longitude);
  put32(buf + 144, ct->modified);
}
static bool contact_reply(Companion *c, const Contact *ct, uint8_t code) {
  uint8_t buf[ContactSize];
  contact_frame(buf, ct, code);
  return reply(c, buf, sizeof(buf));
}
static void broadcast_contact(Companion *c, const Contact *ct, uint8_t code) {
  uint8_t buf[ContactSize];
  contact_frame(buf, ct, code);
  if (c->usb_started)
    serial_reply(&c->usb, buf, sizeof(buf));
  if (c->ble_started)
    ble_send(c->ble, buf, sizeof(buf));
}
static void broadcast_peer(Companion *c, uint8_t code, const uint8_t *key) {
  uint8_t buf[33] = {code};
  memcpy(buf + 1, key, 32);
  if (c->usb_started)
    serial_reply(&c->usb, buf, sizeof(buf));
  if (c->ble_started)
    ble_send(c->ble, buf, sizeof(buf));
}
static uint8_t set_path(Companion *c, const uint8_t key[32],
                        const uint8_t *path, uint8_t length) {
  ContactRecord record;
  int i = find_record(c, key, &record);
  if (i < 0)
    return i == -2 ? FileError : NotFound;
  Contact *ct = &record.contact;
  size_t bytes = length == EnginePathUnknown ? 0 : path_bytes(length);
  if (ct->path_len == length && (!bytes || !memcmp(ct->path, path, bytes)))
    return 0;
  ct->path_len = length;
  memset(ct->path, 0, sizeof(ct->path));
  if (bytes)
    memcpy(ct->path, path, bytes);
  uint32_t now = companion_time(c);
  ct->modified = now > c->lastmod ? now : c->lastmod + 1;
  if (!ct->modified || !write_contact_record(c, i, &record))
    return FileError;
  index_contact(c, i, ct->key, ct->modified);
  broadcast_peer(c, 0x81,
                 ct->key); // PUSH_PATH_UPDATED, then client can GET_CONTACT.
  return 0;
}

static uint8_t engine_load_path(void *context, const uint8_t key[32],
                                uint8_t path[EnginePathBytes]) {
  ContactRecord record;
  if (find_record(context, key, &record) < 0 ||
      !path_valid(record.contact.path_len))
    return EnginePathUnknown;
  memcpy(path, record.contact.path, path_bytes(record.contact.path_len));
  return record.contact.path_len;
}

static void engine_learn_path(void *context, const uint8_t key[32],
                              const uint8_t *path, uint8_t length) {
  if (set_path(context, key, path, length))
    FURI_LOG_W("MeshContact", "Could not persist learned path");
}

static void list_contacts(Companion *c, uint32_t since) {
  uint8_t buf[5] = {2};
  unsigned count = 0;
  for (unsigned i = 0; i < MaxContacts; i++)
    if (c->contact_index[i].modified)
      count++;
  put32(buf + 1, count);
  if (!reply(c, buf, 5))
    return;
  for (unsigned i = 0; i < MaxContacts; i++) {
    if (c->contact_index[i].modified <= since)
      continue;
    Contact ct;
    if (!load_contact(c, i, &ct))
      return status(c, FileError);
    if (!contact_reply(c, &ct, 3))
      return;
  }
  buf[0] = 4;
  put32(buf + 1, c->lastmod);
  reply(c, buf, 5);
}
static uint8_t learn(Companion *c, const MeshPacket *p, uint32_t received,
                     bool notify) {
  if (!p->verified || !memcmp(p->key, c->node.key, 32))
    return Illegal;
  int index = find(c, p->key);
  if (index == -2)
    return FileError;
  bool fresh = index < 0;
  if (fresh && notify &&
      !discovery_allow(&c->discovery, furi_get_tick(), furi_ms_to_ticks(60000)))
    return 0;
  if (fresh && notify && c->manual_contacts) {
    Contact discovered;
    contact_from_advert(&discovered, p, received);
    broadcast_contact(c, &discovered, 0x8a);
    return 0;
  }
  if (fresh)
    index = find(c, NULL);
  if (index < 0) {
    if (notify)
      push(c, 0x90);
    return Full;
  }
  ContactRecord record;
  if (!read_contact_record(c, index, &record))
    return FileError;
  if (!fresh && record.contact.timestamp >= p->timestamp)
    return 0;
  Contact updated;
  uint32_t modified = received > c->lastmod ? received : c->lastmod + 1;
  if (!modified)
    return FileError;
  contact_from_advert(&updated, p, modified);
  if (!fresh) {
    updated.flags = record.contact.flags;
    updated.path_len = record.contact.path_len;
    memcpy(updated.path, record.contact.path, sizeof(updated.path));
  }
  record.active = 1;
  record.contact = updated;
  memset(&record.advert, 0, sizeof(record.advert));
  record.advert.modified = modified;
  record.advert.size = p->advert_size + 2;
  record.advert.data[0] = 0x12;
  memcpy(record.advert.data + 2, p->advert, p->advert_size);
  if (!write_contact_record(c, index, &record))
    return FileError;
  index_contact(c, index, p->key, modified);
  if (notify) {
    if (fresh)
      broadcast_contact(c, &updated, 0x8a);
    else
      broadcast_peer(c, 0x80, p->key);
  }
  return 0;
}

void companion_receive(Companion *c, MeshPacket *p, const uint8_t *data,
                       size_t len, uint32_t received, RxSf sf) {
  mesh_parse_channels(p, data, len, c->channels, MaxChannels);
  if (c->status == NoIdentity)
    return;
  // The companion handles adverts; the engine has no advert callback and
  // forwarding is disabled, so processing them there only repeats verification.
  if (p->type != 4 && sf == companion_band(c))
    engine_rx(c->engine, data, len);
  if (p->verified)
    learn(c, p, received, true);
}

static uint32_t engine_ms(void *context) {
  (void)context;
  return (uint64_t)furi_get_tick() * 1000u / furi_kernel_get_tick_frequency();
}

static uint32_t engine_utc(void *context) { return companion_time(context); }

static void engine_random(void *context, uint8_t *data, size_t len) {
  (void)context;
  furi_hal_random_fill_buf(data, len);
}

static bool engine_rx_busy(void *context) {
  return ((const Companion *)context)->rx_busy;
}

static bool channel_configured(const Companion *c, unsigned slot) {
  static const uint8_t zero[16] = {0};
  return slot < MaxChannels &&
         memcmp(c->channels[slot].key, zero, sizeof(zero)) != 0;
}

static bool engine_channel(void *context, unsigned slot, uint8_t *hash,
                           uint8_t key[16]) {
  Companion *c = context;
  if (!channel_configured(c, slot))
    return false;
  *hash = c->channels[slot].hash;
  memcpy(key, c->channels[slot].key, 16);
  return true;
}

static bool queue_message(Companion *c, const InboxMessage *m) {
  if (!c->inbox_ready || !inbox_push(c->storage, &c->inbox_count, m)) {
    FURI_LOG_W("MeshInbox", "Could not persist received message");
    return false;
  }
  push(c, 0x83);
  return true;
}

static void engine_group_recv(void *context, unsigned slot, uint32_t timestamp,
                              uint8_t path, const uint8_t *text, size_t len) {
  InboxMessage m = {.timestamp = timestamp, .path = path, .channel = slot};
  if (len >= sizeof(m.text) || !mesh_text_valid(text, len))
    return;
  memcpy(m.text, text, len);
  queue_message(context, &m);
}

static bool engine_peer(void *context, unsigned slot, uint8_t hash,
                        uint8_t key[32]) {
  Companion *c = context;
  if (slot >= MaxContacts)
    return false;
  const ContactIndexEntry *entry = &c->contact_index[slot];
  if (!entry->modified || entry->prefix[0] != hash)
    return false;
  Contact contact;
  if (!load_contact(c, slot, &contact) ||
      memcmp(entry->prefix, contact.key, sizeof(entry->prefix)))
    return false;
  memcpy(key, contact.key, 32);
  return true;
}

static void dm_fingerprint(uint8_t digest[32], const InboxMessage *m) {
  uint8_t header[10];
  put32(header, m->timestamp);
  memcpy(header + 4, m->peer, 6);
  mesh_crypto_sha256_parts(digest, header, sizeof(header),
                           (const uint8_t *)m->text, strlen(m->text));
}

static bool engine_message(void *context, const uint8_t key[32],
                           uint32_t timestamp, uint8_t path,
                           const uint8_t *text, size_t len) {
  Companion *c = context;
  InboxMessage m = {.timestamp = timestamp, .path = path, .direct = 1};
  if (len >= sizeof(m.text) || !mesh_text_valid(text, len))
    return false;
  memcpy(m.peer, key, sizeof(m.peer));
  memcpy(m.text, text, len);
  // A peer may retry after the app has already drained its message. Keep
  // only a short fingerprint of delivered DMs, not their plaintext.
  uint8_t digest[32];
  dm_fingerprint(digest, &m);
  for (unsigned i = 0; i < c->delivered_count; ++i)
    if (!memcmp(digest, c->delivered_dm[i], sizeof(c->delivered_dm[i])))
      return true;
  if (c->inbox_count && inbox_contains(c->storage, &m))
    return true;
  return queue_message(c, &m);
}

static void next_message(Companion *c) {
  if (!c->inbox_ready)
    return status(c, FileError);
  if (!c->inbox_count) {
    reply(c, (const uint8_t[]){10}, 1);
    return;
  }
  InboxMessage m;
  if (!inbox_peek(c->storage, &m))
    return status(c, FileError);
  bool v3 = c->version[c->origin] >= 3;
  uint8_t buf[SerialMax] = {m.direct ? (v3 ? 16 : 7) : (v3 ? 17 : 8)};
  size_t start =
      v3 ? 4 : 1; // SNR unavailable on the CC1101; reserved fields zero
  if (m.direct) {
    memcpy(buf + start, m.peer, 6);
    start += 6;
  } else {
    buf[start++] = m.channel;
  }
  buf[start++] = m.path;
  buf[start++] = 0; // Plain text.
  put32(buf + start, m.timestamp);
  start += 4;
  size_t len = strlen(m.text);
  memcpy(buf + start, m.text, len);
  if (!reply(c, buf, start + len))
    return;
  if (!inbox_pop(c->storage, &c->inbox_count)) {
    FURI_LOG_W("MeshInbox", "Delivered message remains queued");
  } else if (m.direct) {
    uint8_t digest[32];
    dm_fingerprint(digest, &m);
    memcpy(c->delivered_dm[c->delivered_head], digest,
           sizeof(c->delivered_dm[0]));
    c->delivered_head = (c->delivered_head + 1) % InboxLimit;
    if (c->delivered_count < InboxLimit)
      ++c->delivered_count;
  }
}

static size_t self_advert(Companion *c, uint8_t out[255]) {
  return mesh_advert_packet(out, c->node.seed, c->node.key, companion_time(c),
                            c->name, c->share_location ? c->location : NULL);
}

static void channel_path(char path[64], unsigned slot) {
  snprintf(path, 64, TRAFFIC_DIR "/channel%02u.bin", slot);
}

static bool channel_valid(const uint8_t record[48]) {
  const uint8_t *end = memchr(record, 0, 32);
  static const uint8_t zero[16] = {0};
  return end && (*record ? mesh_text_valid(record, end - record) &&
                               memcmp(record + 32, zero, 16) != 0
                         : memcmp(record + 32, zero, 16) == 0);
}

static bool load_channel(Companion *c, unsigned slot, uint8_t record[48]) {
  char path[64];
  channel_path(path, slot);
  if (saved_struct_load(path, record, 48, 0x47, 1) && channel_valid(record))
    return true;
  if (storage_common_stat(c->storage, path, NULL) != FSE_NOT_EXIST)
    return false;
  memset(record, 0, 48);
  if (slot < 2) {
    strcpy((char *)record, slot ? "#test" : "Public");
    memcpy(record + 32, slot ? mesh_test_channel.key : mesh_public_channel.key,
           16);
  }
  return true;
}

static uint32_t session(const Companion *c, bool ble) {
  return ble ? ble_session(c->ble) : c->usb.generation;
}

static bool attached(const Companion *c, bool ble) {
  return ble ? c->ble_started && ble_is_connected(c->ble) : c->usb_started;
}

static bool engine_enabled(void *context) {
  return companion_tx_enabled(context);
}

static uint8_t engine_sf(void *context) { return companion_band(context); }
static uint8_t engine_cr(void *context) { return companion_cr(context); }

static bool engine_send(void *context, const uint8_t *bytes, size_t len,
                        bool app) {
  Companion *c = context;
  if (!bytes || !len || len > sizeof(((RadioRequest *)0)->bytes))
    return false;
  RadioRequest r = {.app = app,
                    .tx_power = c->tx_power,
                    .size = len,
                    .sf = companion_band(c),
                    .cr = companion_cr(c),
                    .tx_epoch = app ? c->pending_epoch : c->tx_epoch};
  if (app) {
    r.ble = c->pending_ble;
    r.generation = c->pending_generation;
  }
  if (!companion_can_send(c, &r))
    return false;
  memcpy(r.bytes, bytes, len);
  if (!++c->token_counter)
    ++c->token_counter;
  r.token = c->token_counter;
  c->live_token = r.token;
  if (furi_message_queue_put(c->outbound, &r, 0) == FuriStatusOk)
    return true;
  c->live_token = 0;
  return false;
}

static void engine_tx_finished(void *context) {
  Companion *c = context;
  c->live_token = 0;
}

static void engine_ack(void *context, uint32_t tag) {
  Companion *c = context;
  uint32_t now = engine_ms(c);
  for (unsigned i = 0; i < 2; ++i) {
    if (!attached(c, i))
      continue;
    uint32_t generation = session(c, i);
    for (unsigned j = 0; j < AckSlots; ++j) {
      AckSlot *ack = &c->ack[i][j];
      if (!ack->active || ack->tag != tag || ack->generation != generation)
        continue;
      if (now - ack->since > 15000) {
        ack->active = false;
        continue;
      }
      ack->active = false;
      uint8_t buf[9] = {0x82};
      put32(buf + 1, tag);
      put32(buf + 5, now - ack->since);
      c->origin = i;
      reply(c, buf, sizeof(buf));
      return;
    }
  }
}

static void engine_sent(void *context, bool complete) {
  Companion *c = context;
  c->sending = false;
  if (!attached(c, c->pending_ble) ||
      c->pending_generation != session(c, c->pending_ble))
    return;
  c->origin = c->pending_ble;
  if (!complete || !c->pending_direct)
    return status(c, complete ? 0 : BadState);
  unsigned i = c->origin;
  unsigned slot = c->ack_next[i];
  c->ack_next[i] = (slot + 1) % AckSlots;
  c->ack[i][slot].tag = c->pending_tag;
  c->ack[i][slot].since = engine_ms(c);
  c->ack[i][slot].generation = c->pending_generation;
  c->ack[i][slot].active = true;
  uint8_t sent[10] = {6, c->pending_flood};
  put32(sent + 2, c->pending_tag);
  put32(sent + 6, 15000);
  reply(c, sent, sizeof(sent));
}

static const EngineHooks engine_hooks = {
    .ms = engine_ms,
    .utc = engine_utc,
    .random = engine_random,
    .send = engine_send,
    .tx_finished = engine_tx_finished,
    .tx_enabled = engine_enabled,
    .rx_busy = engine_rx_busy,
    .sf = engine_sf,
    .cr = engine_cr,
    .channel = engine_channel,
    .group = engine_group_recv,
    .peer = engine_peer,
    .load_path = engine_load_path,
    .learn_path = engine_learn_path,
    .message = engine_message,
    .ack = engine_ack,
    .sent = engine_sent,
};

static void submit(Companion *c, const uint8_t *cmd, size_t len) {
  if (!attached(c, c->origin) || !companion_tx_enabled(c) || c->sending ||
      companion_time(c) < 1704067200U)
    return status(c, BadState);

  bool queued;
  if (cmd[0] == 2) {
    if (len < 14 || cmd[1] || !mesh_text_valid(cmd + 13, len - 13))
      return status(c, Illegal);
    int peer = -1;
    for (unsigned i = 0; i < MaxContacts; ++i) {
      if (!c->contact_index[i].modified ||
          memcmp(c->contact_index[i].prefix, cmd + 7, 6))
        continue;
      if (peer >= 0)
        return status(c, Illegal); // ambiguous prefix
      peer = i;
    }
    if (peer < 0)
      return status(c, NotFound);
    Contact contact;
    if (!load_contact(c, peer, &contact) || memcmp(contact.key, cmd + 7, 6))
      return status(c, FileError);
    queued =
        engine_direct(c->engine, contact.key, get32(cmd + 3), cmd[2], cmd + 13,
                      len - 13, &c->pending_tag, &c->pending_flood);
  } else if (cmd[0] == 3) {
    if (len < 8 || cmd[1] || !mesh_text_valid(cmd + 7, len - 7))
      return status(c, Illegal);
    if (!channel_configured(c, cmd[2]))
      return status(c, NotFound);
    char line[MaxLine + 1];
    size_t n = strlen(c->name);
    if (n + 2 + len - 7 > MaxLine)
      return status(c, Illegal);
    memcpy(line, c->name, n);
    memcpy(line + n, ": ", 2);
    memcpy(line + n + 2, cmd + 7, len - 7);
    line[n + 2 + len - 7] = 0;
    const MeshChannel *channel = &c->channels[cmd[2]];
    queued = engine_group(c->engine, channel->key, channel->hash,
                          get32(cmd + 3), line);
  } else {
    if (len > 2 || (len == 2 && cmd[1]))
      return status(c, Unsupported);
    uint8_t app[32];
    size_t size =
        mesh_advert_data(app, c->name, c->share_location ? c->location : NULL);
    queued = size && engine_advert(c->engine, app, size);
  }
  if (!queued)
    return status(c, BadState);
  c->sending = true;
  c->pending_ble = c->origin;
  c->pending_generation = session(c, c->origin);
  c->pending_epoch = c->tx_epoch;
  c->pending_direct = cmd[0] == 2;
}

void companion_result(Companion *c, uint32_t token, bool complete) {
  if (token == c->live_token)
    engine_tx_result(c->engine, complete);
}
void companion_tick(Companion *c) { engine_loop(c->engine); }

static void command(void *context, const uint8_t *cmd, size_t len) {
  Companion *c = context;
  uint8_t buf[256] = {0};
  switch (cmd[0]) {
  case 22: // DEVICE_QUERY: the tested iOS app expects protocol v3 here.
    if (len < 2)
      break;
    c->version[c->origin] = cmd[1];
    buf[0] = 13;
    buf[1] = 3;
    buf[2] = MaxContacts / 2;
    buf[3] = MaxChannels;
    memcpy(buf + 8, __DATE__, 11);
    strcpy((char *)buf + 20, "Flipper Zero CC1101");
    strcpy((char *)buf + 60, "Flipper-MC 0.7.1");
    // Match the current wire size. Client repeat and path mode remain zero;
    // this companion does not advertise those newer capabilities.
    reply(c, buf, 82);
    return;
  case 1: { // APP_START
    if (len < 8)
      break;
    if (c->origin)
      c->ble_started = true;
    else
      c->usb_started = true;
    c->status = Active;
    buf[0] = 5;
    buf[1] = 1;
    buf[2] = (uint8_t)c->tx_power; // Signed dBm on the wire.
    buf[3] = BenchMaxDbm;
    memcpy(buf + 4, c->node.key, 32);
    memcpy(buf + 36, c->location, sizeof(c->location));
    buf[45] = c->share_location;
    buf[47] = c->manual_contacts;
    uint8_t sf = c->sf;
    put32(buf + 48, radio_frequency(sf) / 1000u);
    put32(buf + 52, 62500);
    buf[56] = sf;
    buf[57] = c->cr;
    size_t n = strlen(c->name);
    memcpy(buf + 58, c->name, n);
    reply(c, buf, 58 + n);
    if (c->inbox_count)
      reply(c, (const uint8_t[]){0x83}, 1);
    return;
  }
  case 2:
  case 3:
  case 7:
    submit(c, cmd, len);
    return;
  case 4:
    if (len != 1 && len != 5)
      break;
    list_contacts(c, len == 5 ? get32(cmd + 1) : 0);
    return;
  case 5:
    buf[0] = 9;
    put32(buf + 1, companion_time(c));
    reply(c, buf, 5);
    return;
  case 6: {
    if (len != 5 || get32(cmd + 1) < 1704067200U)
      break;
    uint32_t delta = get32(cmd + 1) - furi_hal_rtc_get_timestamp();
    if (!saved_struct_save(TRAFFIC_DIR "/clock.bin", &delta, sizeof(delta),
                           0x43, 1))
      return status(c, FileError);
    c->offset = delta;
    return status(c, 0);
  }
  case 8: {
    if (len < 2 || len > 32 || !mesh_text_valid(cmd + 1, len - 1))
      break;
    memcpy(buf, cmd + 1, len - 1);
    if (!saved_struct_save(TRAFFIC_DIR "/name.bin", buf, 32, 0x4e, 1))
      return status(c, FileError);
    memcpy(c->name, buf, 32);
    return status(c, 0);
  }
  case 9: { // ADD_UPDATE_CONTACT, with optional upstream last-modified time.
    if ((len != 144 && len != 148) ||
        (cmd[35] != EnginePathUnknown && !path_valid(cmd[35])) ||
        !location_valid(cmd + 136))
      break;
    static const uint8_t zero_key[32] = {0};
    if (!memcmp(cmd + 1, zero_key, 32) || !memcmp(cmd + 1, c->node.key, 32))
      break;
    int index = find(c, cmd + 1);
    if (index == -2)
      return status(c, FileError);
    if (index < 0)
      index = find(c, NULL);
    if (index < 0)
      return status(c, Full);
    ContactRecord record;
    if (!read_contact_record(c, index, &record))
      return status(c, FileError);
    uint32_t modified = companion_time(c);
    if (len == 148 && get32(cmd + 144) > modified)
      modified = get32(cmd + 144);
    if (modified <= c->lastmod)
      modified = c->lastmod + 1;
    if (!modified)
      return status(c, FileError);
    if (!record.active)
      memset(&record.advert, 0, sizeof(record.advert));
    record.active = 1;
    Contact *ct = &record.contact;
    memcpy(ct->key, cmd + 1, 32);
    ct->type = cmd[33];
    ct->flags = cmd[34];
    ct->path_len = cmd[35];
    memcpy(ct->path, cmd + 36, 64);
    memcpy(ct->name, cmd + 100, 32);
    ct->name[31] = '\0';
    ct->timestamp = get32(cmd + 132);
    ct->latitude = get32(cmd + 136);
    ct->longitude = get32(cmd + 140);
    ct->modified = modified;
    if (!write_contact_record(c, index, &record))
      return status(c, FileError);
    index_contact(c, index, ct->key, modified);
    return status(c, 0);
  }
  case 10:
    next_message(c);
    return;
  case 11: { // Tune to a supported CC1101 capture profile, never arbitrary RF.
    if ((len != 11 && len != 12) || (len == 12 && cmd[11]) ||
        get32(cmd + 5) != 62500 || cmd[10] < 5 || cmd[10] > 8)
      break;
    uint32_t freq = get32(cmd + 1);
    uint8_t sf = cmd[9];
    uint32_t profile = radio_frequency(sf);
    if (!profile || freq != profile / 1000u)
      break;
    uint8_t profile_data[] = {sf, cmd[10]};
    if (!saved_struct_save(TRAFFIC_DIR "/radio-v2.bin", profile_data,
                           sizeof(profile_data), 0x52, 2))
      return status(c, FileError);
    if (sf != c->sf || cmd[10] != c->cr) {
      companion_set_tx(c, false);
      c->sf = sf;
      c->cr = cmd[10];
    }
    return status(c, 0);
  }
  case 12: { // Select a nominal PA level without exceeding the request.
    if (len != 2)
      break;
    int requested = cmd[1] < 128 ? cmd[1] : (int)cmd[1] - 256;
    if (!tx_power_valid(requested))
      break;
    int8_t nominal = bench_power(requested);
    if (nominal != c->tx_power) {
      if (!saved_struct_save(TRAFFIC_DIR "/power.bin", &nominal,
                             sizeof(nominal), 0x57, 1))
        return status(c, FileError);
      companion_set_tx(c, false);
      c->tx_power = nominal;
    }
    return status(c, 0);
  }
  case 13: // RESET_PATH: fall back to flood for this contact.
    if (len != 33)
      break;
    return status(c, set_path(c, cmd + 1, NULL, EnginePathUnknown));
  case 14: // SET_ADVERT_LATLON; optional altitude is reserved upstream.
    if (len < 9 || !location_valid(cmd + 1))
      break;
    if (memcmp(c->location, cmd + 1, sizeof(c->location))) {
      if (!saved_struct_save(TRAFFIC_DIR "/location.bin", cmd + 1,
                             sizeof(c->location), 0x4c, 1))
        return status(c, FileError);
      memcpy(c->location, cmd + 1, sizeof(c->location));
    }
    return status(c, 0);
  case 15:
  case 30: {
    if (len != 33)
      break;
    int i = find(c, cmd + 1);
    if (i < 0)
      return status(c, i == -2 ? FileError : NotFound);
    if (cmd[0] == 30) {
      Contact ct;
      if (!load_contact(c, i, &ct))
        return status(c, FileError);
      contact_reply(c, &ct, 3);
      return;
    }
    ContactRecord record;
    if (!read_contact_record(c, i, &record))
      return status(c, FileError);
    record.active = 0;
    if (!write_contact_record(c, i, &record))
      return status(c, FileError);
    memset(&c->contact_index[i], 0, sizeof(c->contact_index[i]));
    return status(c, 0);
  }
  case 17: {
    buf[0] = 11;
    if (len == 1 || (len == 33 && !memcmp(cmd + 1, c->node.key, 32))) {
      size_t n = self_advert(c, buf + 1);
      if (!n)
        return status(c, BadState);
      buf[1] = 0x11; // export canonical advert, never transmit it here
      reply(c, buf, n + 1);
    } else if (len == 33) {
      int i = find(c, cmd + 1);
      if (i < 0)
        return status(c, i == -2 ? FileError : NotFound);
      ContactRecord record;
      if (!read_contact_record(c, i, &record) || !record.active)
        return status(c, FileError);
      if (record.advert.size < 103 ||
          record.advert.size > sizeof(record.advert.data))
        return status(c, NotFound);
      memcpy(buf + 1, record.advert.data, record.advert.size);
      reply(c, buf, record.advert.size + 1);
    } else
      break;
    return;
  }
  case 18: {
    MeshPacket p;
    mesh_parse(&p, cmd + 1, len - 1);
    return status(c, learn(c, &p, companion_time(c), false));
  }
  case 20: {
    uint64_t total, available;
    if (storage_common_fs_info(c->storage, TRAFFIC_DIR, &total, &available) !=
        FSE_OK)
      return status(c, FileError);
    unsigned mv = (unsigned)(1000 * furi_hal_power_get_battery_voltage(
                                        FuriHalPowerICFuelGauge));
    buf[0] = 12;
    buf[1] = mv;
    buf[2] = mv >> 8;
    put32(buf + 3, (total - available) / 1024);
    put32(buf + 7, total / 1024);
    reply(c, buf, 11);
    return;
  }
  case 23:
  case 24:
    reply(c, (const uint8_t[]){15}, 1);
    return; // private key access disabled
  case 31:
    if (len != 2)
      break;
    if (cmd[1] >= MaxChannels)
      return status(c, NotFound);
    buf[0] = 18;
    buf[1] = cmd[1];
    if (!load_channel(c, cmd[1], buf + 2))
      return status(c, FileError);
    reply(c, buf, 50);
    return;
  case 32: {
    if (len == 66)
      return status(c, Unsupported); // Upstream companion accepts 128-bit keys.
    if (len != 50 || !channel_valid(cmd + 2))
      break;
    if (cmd[1] >= MaxChannels)
      return status(c, NotFound);
    // Remove old-key messages first so they can never be shown in the new
    // channel.
    if (memcmp(c->channels[cmd[1]].key, cmd + 34, 16) &&
        (!c->inbox_ready ||
         (c->inbox_count &&
          !inbox_clear_channel(c->storage, &c->inbox_count, cmd[1]))))
      return status(c, FileError);
    char path[64];
    channel_path(path, cmd[1]);
    if (!saved_struct_save(path, cmd + 2, 48, 0x47, 1))
      return status(c, FileError);
    mesh_channel_init(&c->channels[cmd[1]], cmd + 34);
    return status(c, 0);
  }
  case 38: { // Contact discovery and location policy; no telemetry or
             // multi-ACK.
    if (len < 2 || len > 5 || cmd[1] > 1 || (len >= 3 && cmd[2]) ||
        (len >= 4 && cmd[3] > 1) || (len >= 5 && cmd[4]))
      break;
    uint8_t prefs[] = {cmd[1], len >= 4 ? cmd[3] : c->share_location};
    if ((prefs[0] != c->manual_contacts || prefs[1] != c->share_location) &&
        !saved_struct_save(TRAFFIC_DIR "/prefs.bin", prefs, sizeof(prefs), 0x50,
                           1))
      return status(c, FileError);
    c->manual_contacts = prefs[0];
    c->share_location = prefs[1];
    return status(c, 0);
  }
  default:
    return status(c, Unsupported);
  }
  status(c, Illegal);
}

static void ble_command(void *context, const uint8_t *data, size_t length) {
  Companion *c = context;
  uint8_t saved = c->origin;
  c->origin = 1;
  command(c, data, length);
  c->origin = saved;
}
Companion *companion_alloc(int32_t utc_offset) {
  Companion *c = malloc(sizeof(*c));
  memset(c, 0, sizeof(*c));
  c->offset = utc_offset;
  c->sf = RxSf8;
  c->cr = 8;
  c->tx_power = BenchMinDbm;
  c->ble = ble_alloc();
  c->outbound = furi_message_queue_alloc(1, sizeof(RadioRequest));
  return c;
}
void companion_free(Companion *c) {
  ble_free(c->ble);
  furi_message_queue_free(c->outbound);
  free(c);
}
void companion_start(Companion *c, Storage *storage, FuriEventFlag *events) {
  c->storage = storage;
  if (!node_load(&c->node, storage)) {
    c->status = NoIdentity;
    return;
  }
  if (!saved_struct_load(TRAFFIC_DIR "/name.bin", c->name, 32, 0x4e, 1) ||
      c->name[31] || !mesh_text_valid((uint8_t *)c->name, strlen(c->name)))
    strcpy(c->name, "FZ");
  if (!saved_struct_load(TRAFFIC_DIR "/location.bin", c->location,
                         sizeof(c->location), 0x4c, 1) ||
      !location_valid(c->location))
    memset(c->location, 0, sizeof(c->location));
  uint32_t offset;
  if (saved_struct_load(TRAFFIC_DIR "/clock.bin", &offset, sizeof(offset), 0x43,
                        1) &&
      furi_hal_rtc_get_timestamp() + offset >= 1704067200U &&
      (furi_hal_rtc_get_timestamp() < 1704067200U ||
       (offset + 86400u) <= 172800u))
    c->offset = offset;
  uint8_t prefs[2], sf;
  int8_t nominal;
  if (saved_struct_load(TRAFFIC_DIR "/power.bin", &nominal, sizeof(nominal),
                        0x57, 1) &&
      nominal >= BenchMinDbm && nominal <= BenchMaxDbm &&
      nominal == bench_power(nominal))
    c->tx_power = nominal;
  if (saved_struct_load(TRAFFIC_DIR "/prefs.bin", prefs, sizeof(prefs), 0x50,
                        1) &&
      prefs[0] <= 1 && prefs[1] <= 1) {
    c->manual_contacts = prefs[0];
    c->share_location = prefs[1];
  }
  uint8_t radio[2];
  if (saved_struct_load(TRAFFIC_DIR "/radio-v2.bin", radio, sizeof(radio), 0x52,
                        2) &&
      radio_frequency(radio[0]) && radio[1] >= 5 && radio[1] <= 8) {
    c->sf = radio[0];
    c->cr = radio[1];
  } else if (storage_common_stat(storage, TRAFFIC_DIR "/radio-v2.bin", NULL) ==
                 FSE_NOT_EXIST &&
             saved_struct_load(TRAFFIC_DIR "/radio.bin", &sf, sizeof(sf), 0x52,
                               1) &&
             radio_frequency(sf)) {
    c->sf = sf;
  }
  for (unsigned i = 0; i < MaxChannels; ++i) {
    uint8_t record[48];
    if (load_channel(c, i, record))
      mesh_channel_init(&c->channels[i], record + 32);
  }
  contacts_index_load(c);
  c->inbox_ready = inbox_open(storage, &c->inbox_count);
  c->engine = engine_alloc(c->node.seed, &engine_hooks, c);
  c->usb_ready = serial_start(&c->usb, events);
  c->ble_ready = ble_start(c->ble, events, ble_command, c);
  c->status = (c->usb_ready || c->ble_ready) ? Ready : NoUsb;
}
void companion_stop(Companion *c) {
  if (c->usb_ready)
    serial_stop(&c->usb);
  ble_stop(c->ble);
  c->usb_ready = c->ble_ready = false;
  c->usb_started = c->ble_started = false;
  engine_free(c->engine);
  c->engine = NULL;
  node_clear(&c->node);
}
void companion_poll(Companion *c, uint32_t flags) {
  if (flags & SerialReset) {
    serial_reset(&c->usb);
    c->usb_started = false;
    memset(c->ack[0], 0, sizeof(c->ack[0]));
    c->ack_next[0] = 0;
    c->status = c->ble_started ? Active : Ready;
    c->version[0] = 0;
  }
  if (flags & BleReset) {
    c->ble_started = false;
    memset(c->ack[1], 0, sizeof(c->ack[1]));
    c->ack_next[1] = 0;
    c->status = c->usb_started ? Active : Ready;
    c->version[1] = 0;
  }
  if (flags & BleInput)
    ble_poll(c->ble, flags);
  if (flags & SerialInput) {
    c->origin = 0;
    serial_receive(&c->usb, command, c);
  }
}
const char *companion_status(Companion *c) {
  static const char *const labels[] = {"...", "USB", "PC", "OFF", "KEY!"};
  if (c->status == NoIdentity)
    return labels[c->status];
  if (c->ble_started)
    return "BLE";
  if (c->usb_started)
    return "PC";
  if (c->ble_ready)
    return ble_is_connected(c->ble) ? "BT*" : "ADV";
  return labels[c->status];
}
RxSf companion_band(const Companion *c) { return c->sf; }
uint8_t companion_cr(const Companion *c) { return c->cr; }
void companion_rx_busy(Companion *c, bool busy) { c->rx_busy = busy; }
bool companion_tx_enabled(const Companion *c) { return c->tx_enabled; }
bool companion_set_tx(Companion *c, bool enable) {
  bool on = enable && (c->status == Active || c->status == Ready) && c->engine;
  if (!on && atomic_exchange(&c->tx_enabled, false))
    ++c->tx_epoch;
  if (on)
    c->tx_enabled = true;
  return on;
}
bool companion_can_send(const Companion *c, const RadioRequest *r) {
  return companion_tx_enabled(c) && r->tx_epoch == c->tx_epoch &&
         r->sf == companion_band(c) && r->cr == companion_cr(c) &&
         (!r->token || r->token == c->live_token) &&
         (!r->app ||
          (attached(c, r->ble) && r->generation == session(c, r->ble)));
}
bool companion_take(Companion *c, RadioRequest *r) {
  if (furi_message_queue_get(c->outbound, r, 0) != FuriStatusOk)
    return false;
  if (!companion_can_send(c, r))
    r->size = 0;
  return true;
}
