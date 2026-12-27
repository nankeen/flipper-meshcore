// SPDX-License-Identifier: MIT
// Wire layouts: MeshCore examples/companion_radio/MyMesh.cpp. The USB worker
// is the only writer of the contact list, offline queue and protocol session.
#include "companion.h"
#include "mesh/channel.h"
#include "mesh/identity.h"
#include "node.h"
#include "serial.h"
#include "traffic.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <toolbox/saved_struct.h>

enum { MaxContacts = 16, InboxSize = 12, ContactSize = 148, MaxLine = 159 };
enum { Unsupported = 1, NotFound, Full, BadState, FileError, Illegal };
enum { Starting, Ready, Active, NoUsb, NoIdentity };
typedef struct {
  uint8_t key[32], type;
  char name[32];
  uint32_t timestamp, latitude, longitude, modified;
} Contact;
typedef struct {
  uint32_t modified;
  uint8_t size, data[134];
} Advert;
typedef struct {
  uint32_t timestamp;
  uint8_t path;
  char text[SerialMax - 11 + 1];
} Message;
struct Companion {
  MeshSerial usb;
  MeshBle *ble;
  Storage *storage;
  Node node;
  char name[32];
  atomic_uint offset, status, sf, arm_until;
  FuriMessageQueue *outbound;
  uint8_t version[2];
  atomic_bool usb_started, ble_started, ble_ready;
  bool sending, pending_ble, usb_ready;
  uint8_t origin;
  Contact contacts[MaxContacts];
  uint32_t lastmod;
  Message inbox[InboxSize];
  unsigned first, count;
};

static uint32_t get32(const uint8_t *b) {
  return b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) |
         ((uint32_t)b[3] << 24);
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
static void install(Companion *c, unsigned i, const MeshPacket *p,
                    uint32_t modified) {
  Contact *ct = &c->contacts[i];
  memcpy(ct->key, p->key, 32);
  ct->type = p->advert_type;
  memcpy(ct->name, p->text, sizeof(ct->name));
  ct->timestamp = p->timestamp;
  ct->latitude = p->latitude;
  ct->longitude = p->longitude;
  ct->modified = modified;
  if (modified > c->lastmod)
    c->lastmod = modified;
}
static int find(Companion *c, const uint8_t *key) {
  for (int i = 0; i < MaxContacts; i++) {
    Contact *ct = &c->contacts[i];
    if (key ? ct->modified && !memcmp(key, ct->key, 32) : !ct->modified)
      return i;
  }
  return -1;
}
static void contact_frame(uint8_t buf[ContactSize], const Contact *ct,
                          uint8_t code) {
  memset(buf, 0, ContactSize);
  buf[0] = code;
  memcpy(buf + 1, ct->key, 32);
  buf[33] = ct->type;
  buf[35] = 0xff; // unknown outbound path, never fabricate a route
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
static void broadcast_advert(Companion *c, const uint8_t *key) {
  uint8_t buf[33] = {0x80};
  memcpy(buf + 1, key, 32);
  if (c->usb_started)
    serial_reply(&c->usb, buf, sizeof(buf));
  if (c->ble_started)
    ble_send(c->ble, buf, sizeof(buf));
}
static void list_contacts(Companion *c, uint32_t since) {
  uint8_t buf[5] = {2};
  unsigned count = 0;
  for (unsigned i = 0; i < MaxContacts; i++)
    if (c->contacts[i].modified)
      count++;
  put32(buf + 1, count);
  if (!reply(c, buf, 5))
    return;
  for (unsigned i = 0; i < MaxContacts; i++) {
    Contact *ct = &c->contacts[i];
    if (ct->modified > since && !contact_reply(c, ct, 3))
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
  bool fresh = index < 0;
  if (fresh)
    index = find(c, NULL);
  if (index < 0) {
    if (notify)
      push(c, 0x90);
    return Full;
  }
  if (!fresh && c->contacts[index].timestamp >= p->timestamp)
    return 0;
  Advert a = {.modified = received > c->lastmod ? received : c->lastmod + 1,
              .size = p->advert_size + 2,
              .data = {0x12, 0}};
  memcpy(a.data + 2, p->advert, p->advert_size);
  char path[64];
  contact_path(path, index);
  if (!saved_struct_save(path, &a, sizeof(a), 0x41, 1))
    return FileError;
  install(c, index, p, a.modified);
  if (notify) {
    if (fresh)
      broadcast_contact(c, &c->contacts[index], 0x8a);
    else
      broadcast_advert(c, p->key);
  }
  return 0;
}
static bool load_advert(unsigned index, Advert *a) {
  char path[64];
  contact_path(path, index);
  return saved_struct_load(path, a, sizeof(*a), 0x41, 1) &&
         a->size <= sizeof(a->data) && a->modified;
}

void companion_receive(Companion *c, const MeshPacket *p, uint32_t received) {
  if (c->status == NoIdentity)
    return;
  if (p->verified) {
    learn(c, p, received, true);
  } else if (p->channel_mac) {
    size_t len = strlen(p->text);
    if (len >= sizeof(c->inbox[0].text))
      return;
    for (unsigned i = 0; i < InboxSize; i++) {
      const Message *m = &c->inbox[i];
      if (m->timestamp == p->timestamp && !strcmp(m->text, p->text))
        return;
    }
    Message *m = &c->inbox[(c->first + c->count) % InboxSize];
    if (c->count == InboxSize)
      c->first = (c->first + 1) % InboxSize;
    else
      c->count++;
    m->timestamp = p->timestamp;
    m->path = p->path;
    memcpy(m->text, p->text, len + 1);
    push(c, 0x83);
  }
}
static void next_message(Companion *c) {
  if (!c->count) {
    reply(c, (const uint8_t[]){10}, 1);
    return;
  }
  Message *m = &c->inbox[c->first];
  bool v3 = c->version[c->origin] >= 3;
  uint8_t buf[SerialMax] = {v3 ? 17 : 8};
  size_t start =
      v3 ? 4 : 1; // SNR unavailable on the CC1101; reserved fields zero
  buf[start + 1] = m->path;
  put32(buf + start + 3, m->timestamp);
  size_t len = strlen(m->text);
  memcpy(buf + start + 7, m->text, len);
  if (reply(c, buf, start + 7 + len)) {
    c->first = (c->first + 1) % InboxSize;
    c->count--;
  }
}

// Radio thread owns the CC1101. Do not acknowledge a send until the
// asynchronous hardware burst has finished in that same transport session.
static void submit(Companion *c, const uint8_t *cmd, size_t len) {
  RadioRequest r = {.ble = c->origin != 0};
  if (c->origin) {
    if (!c->ble_started || !ble_is_connected(c->ble))
      return status(c, BadState);
    r.generation = ble_session(c->ble);
  } else {
    if (!c->usb_started)
      return status(c, BadState);
    r.generation = c->usb.generation;
  }
  if (cmd[0] == 3) {
    if (len < 8 || cmd[1] || !mesh_text_valid(cmd + 7, len - 7))
      return status(c, Illegal);
    if (cmd[2])
      return status(c, NotFound);
    char line[MaxLine + 1];
    size_t n = strlen(c->name);
    if (n + 2 + len - 7 > MaxLine)
      return status(c, Illegal);
    memcpy(line, c->name, n);
    memcpy(line + n, ": ", 2);
    memcpy(line + n + 2, cmd + 7, len - 7);
    line[n + 2 + len - 7] = 0;
    r.size = mesh_channel_packet(r.bytes, get32(cmd + 3), line);
  } else {
    if (len > 2 || (len == 2 && cmd[1]))
      return status(c, Unsupported);
    if (!companion_armed(c))
      return status(c, BadState);
    r.size = mesh_advert_packet(r.bytes, c->node.seed, c->node.key,
                                companion_time(c), c->name);
  }
  bool session_ok =
      r.ble ? (ble_is_connected(c->ble) && r.generation == ble_session(c->ble))
            : r.generation == c->usb.generation;
  if (!r.size || !companion_armed(c) || c->sending || c->sf != RxSf8 ||
      !session_ok || companion_time(c) < 1704067200U ||
      furi_message_queue_put(c->outbound, &r, 0) != FuriStatusOk)
    return status(c, BadState);
  c->sending = true;
  c->pending_ble = r.ble;
}
void companion_result(Companion *c, uint32_t generation, bool complete,
                      bool ble) {
  bool same =
      ble ? (generation == ble_session(c->ble) && ble_is_connected(c->ble))
          : generation == c->usb.generation;
  if (same && c->sending && c->pending_ble == ble) {
    c->sending = false;
    uint8_t saved = c->origin;
    c->origin = ble ? 1 : 0;
    status(c, complete ? 0 : BadState);
    c->origin = saved;
  }
}
static void command(void *context, const uint8_t *cmd, size_t len) {
  Companion *c = context;
  uint8_t buf[256] = {0};
  switch (cmd[0]) {
  case 22: // DEVICE_QUERY: protocol v3, 16 contacts and one channel
    if (len < 2)
      break;
    c->version[c->origin] = cmd[1];
    buf[0] = 13;
    buf[1] = 3;
    buf[2] = MaxContacts / 2;
    buf[3] = 1;
    memcpy(buf + 8, __DATE__, 11);
    strcpy((char *)buf + 20, "Flipper Zero CC1101");
    strcpy((char *)buf + 60, "Flipper-MC 0.4.0");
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
    // The protocol uses unsigned dBm. Zero indicates no selectable gain.
    memcpy(buf + 4, c->node.key, 32);
    uint8_t sf = c->sf;
    put32(buf + 48, sf == RxSf8 ? 869618 : 910525);
    put32(buf + 52, 62500);
    buf[56] = sf;
    buf[57] = 8;
    size_t n = strlen(c->name);
    memcpy(buf + 58, c->name, n);
    reply(c, buf, 58 + n);
    if (c->count)
      reply(c, (const uint8_t[]){0x83}, 1);
    return;
  }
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
  case 10:
    next_message(c);
    return;
  case 15:
  case 30: {
    if (len != 33)
      break;
    int i = find(c, cmd + 1);
    if (i < 0)
      return status(c, NotFound);
    if (cmd[0] == 30) {
      contact_reply(c, &c->contacts[i], 3);
      return;
    }
    char path[64];
    contact_path(path, i);
    if (storage_common_remove(c->storage, path) != FSE_OK)
      return status(c, FileError);
    c->contacts[i].modified = 0;
    return status(c, 0);
  }
  case 17: {
    buf[0] = 11;
    if (len == 1 || (len == 33 && !memcmp(cmd + 1, c->node.key, 32))) {
      size_t n = mesh_advert_packet(buf + 1, c->node.seed, c->node.key,
                                    companion_time(c), c->name);
      if (!n)
        return status(c, BadState);
      buf[1] = 0x11; // export canonical advert, never transmit it here
      reply(c, buf, n + 1);
    } else if (len == 33) {
      int i = find(c, cmd + 1);
      if (i < 0)
        return status(c, NotFound);
      Advert a;
      if (!load_advert(i, &a))
        return status(c, FileError);
      memcpy(buf + 1, a.data, a.size);
      reply(c, buf, a.size + 1);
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
    if (cmd[1])
      return status(c, NotFound);
    buf[0] = 18;
    memcpy(buf + 2, "#test", 5);
    memcpy(buf + 34, mesh_channel_key(), 16);
    reply(c, buf, 50);
    return;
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
  uint32_t offset;
  if (saved_struct_load(TRAFFIC_DIR "/clock.bin", &offset, sizeof(offset), 0x43,
                        1) &&
      furi_hal_rtc_get_timestamp() + offset >= 1704067200U &&
      (furi_hal_rtc_get_timestamp() < 1704067200U ||
       (offset + 86400u) <= 172800u))
    c->offset = offset;
  for (unsigned i = 0; i < MaxContacts; i++) {
    Advert a;
    if (!load_advert(i, &a))
      continue;
    MeshPacket p;
    mesh_parse(&p, a.data, a.size);
    if (p.verified)
      install(c, i, &p, a.modified);
  }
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
  node_clear(&c->node);
}
void companion_poll(Companion *c, uint32_t flags) {
  if (flags & SerialReset) {
    serial_reset(&c->usb);
    c->usb_started = false;
    if (c->sending && !c->pending_ble) {
      c->sending = false;
      furi_message_queue_reset(c->outbound);
    }
    c->status = c->ble_started ? Active : Ready;
    c->version[0] = 0;
    if (!c->ble_started)
      c->arm_until = 0;
  }
  if (flags & BleReset) {
    c->ble_started = false;
    if (c->sending && c->pending_ble) {
      c->sending = false;
      furi_message_queue_reset(c->outbound);
    }
    c->status = c->usb_started ? Active : Ready;
    c->version[1] = 0;
    if (!c->usb_started)
      c->arm_until = 0;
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
void companion_band(Companion *c, RxSf sf) { c->sf = sf; }
bool companion_armed(Companion *c) {
  uint32_t until = c->arm_until;
  return until && (int32_t)(until - furi_get_tick()) > 0;
}
bool companion_arm(Companion *c, bool enable) {
  bool arm =
      enable && (c->status == Active || c->status == Ready) && c->sf == RxSf8;
  c->arm_until = arm ? furi_get_tick() + furi_ms_to_ticks(30000) : 0;
  return arm;
}
bool companion_take(Companion *c, RadioRequest *r) {
  if (furi_message_queue_get(c->outbound, r, 0) != FuriStatusOk)
    return false;
  bool session_ok = r->ble ? (ble_is_connected(c->ble) &&
                              r->generation == ble_session(c->ble))
                           : r->generation == c->usb.generation;
  if (!session_ok)
    return false;
  if (!companion_armed(c))
    r->size = 0;
  c->arm_until = 0;
  return true;
}
