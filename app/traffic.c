// SPDX-License-Identifier: MIT
#include "traffic.h"
#include "../tests/mesh_vectors.h"
#include "mesh/packet.h"
#include "phy/profile.h"
#include "serial.h"
#include <furi.h>
#include <furi_hal.h>
#include <stdio.h>
#include <stdlib.h>
#include <storage/storage.h>
#include <string.h>

typedef struct {
  uint32_t timestamp;
  int16_t rssi;
  uint8_t sf, cr, length;
  const char *tx_result;
  bool app_tx, complete, ble;
  uint32_t token;
  FuriSemaphore *check;
  uint8_t data[255];
} Frame;

struct Traffic {
  FuriThread *worker;
  FuriMessageQueue *queue;
  FuriMutex *lock;
  TrafficEntry history[TRAFFIC_HISTORY];
  unsigned head, count;
  bool log_error;
  const char *check_result;
  Companion *companion;
  FuriEventFlag *events;
};

// On a device with an unset RTC, use an optional decimal UTC correction in
// seconds. Ignore the correction once the user has set the system clock.
static int32_t clock_offset(File *file) {
  if (furi_hal_rtc_get_timestamp() >= 1704067200U)
    return 0;
  char s[16] = {0};
  if (storage_file_open(file, TRAFFIC_DIR "/utc_offset.txt", FSAM_READ,
                        FSOM_OPEN_EXISTING))
    storage_file_read(file, s, sizeof(s) - 1);
  storage_file_close(file);
  char *end;
  long seconds = strtol(s, &end, 10);
  return (*end == '\0' || *end == '\n') && seconds > 0 && seconds < 1500000000
             ? seconds
             : 0;
}

uint32_t traffic_time(const Traffic *t) { return companion_time(t->companion); }

Companion *traffic_companion(Traffic *t) { return t->companion; }

static bool enqueue(Traffic *t, const Frame *frame, uint32_t timeout) {
  if (furi_message_queue_put(t->queue, frame, timeout) != FuriStatusOk)
    return false;
  furi_event_flag_set(t->events, RadioInput);
  return true;
}

// Never keep a handle open between packets: the USB file browser can read
// the log while radio reception continues. Never write chat plaintext or GPS.
static bool append(File *file, const Frame *frame, const MeshPacket *packet) {
  char line[512];
  int n;
  unsigned long frequency = radio_frequency(frame->sf);
  if (frame->tx_result) {
    n = snprintf(line, sizeof(line), "%lu TX %lu SF%u CR4/%u local %s%s | %s\n",
                 (unsigned long)frame->timestamp, frequency, frame->sf,
                 frame->cr, frame->app_tx ? (frame->ble ? "BLE " : "USB ") : "",
                 frame->token ? "mesh packet" : "#test FZ: Test",
                 frame->tx_result);
  } else {
    n = snprintf(line, sizeof(line),
                 "%lu RX %lu SF%u CR4/%u %d dBm %uB hdr=%02X hops=%u "
                 "mesh_time=%lu sig=%u channel_mac=%u | %s | %s\n",
                 (unsigned long)frame->timestamp, frequency, frame->sf,
                 frame->cr, frame->rssi, frame->length, frame->data[0],
                 packet->hops, (unsigned long)packet->timestamp,
                 packet->verified, packet->channel_mac, packet->label,
                 packet->channel_mac ? "" : packet->text);
  }
  if (n < 0 || (size_t)n >= sizeof(line))
    return false;
  bool ok = storage_file_open(file, TRAFFIC_DIR "/traffic.txt", FSAM_WRITE,
                              FSOM_OPEN_APPEND) &&
            storage_file_write(file, line, n) == (size_t)n;
  return storage_file_close(file) && ok;
}

// Exercise both crypto paths on the same worker/stack as a received frame.
// Synthetic names and messages must never appear in live traffic or history.
static const char *selftest(File *file, uint32_t timestamp) {
  MeshPacket p;
  mesh_parse(&p, test_advert, sizeof(test_advert));
  if (!p.verified || strcmp(p.text, "Hilltop"))
    return "Advert check failed";
  mesh_parse(&p, test_channel, sizeof(test_channel));
  if (!p.channel_mac || strcmp(p.text, "Ada: Hello from MeshCore"))
    return "#test check failed";
  char line[80];
  int n = snprintf(line, sizeof(line), "%lu SELFTEST advert=Hilltop #test=%s\n",
                   (unsigned long)timestamp, p.text);
  bool written = storage_file_open(file, TRAFFIC_DIR "/selftest.txt",
                                   FSAM_WRITE, FSOM_CREATE_ALWAYS) &&
                 storage_file_write(file, line, n) == (size_t)n;
  return storage_file_close(file) && written ? "Sig + #test + SD OK"
                                             : "SD check failed";
}

const char *traffic_check(Traffic *t) {
  Frame frame = {.sf = RxSf8,
                 .timestamp = traffic_time(t),
                 .check = furi_semaphore_alloc(1, 0)};
  enqueue(t, &frame, FuriWaitForever);
  furi_semaphore_acquire(frame.check, FuriWaitForever);
  furi_semaphore_free(frame.check);
  return t->check_result;
}

static int32_t consume(void *context) {
  Traffic *t = context;
  Storage *storage = furi_record_open(RECORD_STORAGE);
  File *file = storage_file_alloc(storage);
  companion_start(t->companion, storage, t->events);
  Frame frame;
  for (;;) {
    uint32_t flags = furi_event_flag_wait(
        t->events, RadioInput | SerialInput | SerialReset | BleInput | BleReset,
        FuriFlagWaitAny, furi_ms_to_ticks(10));
    if (!(flags & FuriFlagError))
      companion_poll(t->companion, flags);
    companion_tick(t->companion);
    if (furi_message_queue_get(t->queue, &frame, 0) != FuriStatusOk)
      continue;
    if (furi_message_queue_get_count(t->queue))
      furi_event_flag_set(t->events, RadioInput);
    if (!frame.sf)
      break;
    if (frame.check) {
      t->check_result = selftest(file, frame.timestamp);
      furi_semaphore_release(frame.check);
      continue;
    }
    MeshPacket packet = {0};
    if (!frame.tx_result) {
      companion_receive(t->companion, &packet, frame.data, frame.length,
                        frame.timestamp, frame.sf);
    } else if (frame.token) {
      companion_result(t->companion, frame.token, frame.complete);
    }
    bool saved = append(file, &frame, &packet);
    furi_mutex_acquire(t->lock, FuriWaitForever);
    t->log_error |= !saved;
    if (!frame.tx_result) {
      TrafficEntry *entry = &t->history[t->head];
      entry->sf = frame.sf;
      entry->rssi = frame.rssi;
      entry->length = frame.length;
      entry->cr = frame.cr;
      entry->hops = packet.hops;
      entry->label = packet.label;
      // The Flipper's stock secondary font is ASCII. Preserve UTF-8 in the log.
      unsigned i = 0;
      for (; packet.text[i]; ++i) {
        unsigned char c = packet.text[i];
        entry->text[i] = c >= 32 && c < 127 ? c : '?';
      }
      entry->text[i] = '\0';
      t->head = (t->head + 1) % TRAFFIC_HISTORY;
      if (t->count < TRAFFIC_HISTORY)
        ++t->count;
    }
    furi_mutex_release(t->lock);
  }
  companion_stop(t->companion);
  storage_file_free(file);
  furi_record_close(RECORD_STORAGE);
  return 0;
}

Traffic *traffic_start(void) {
  Traffic *t = malloc(sizeof(*t));
  memset(t, 0, sizeof(*t));
  Storage *storage = furi_record_open(RECORD_STORAGE);
  t->log_error = !storage_simply_mkdir(storage, TRAFFIC_DIR);
  File *file = storage_file_alloc(storage);
  t->companion = companion_alloc(clock_offset(file));
  t->events = furi_event_flag_alloc();
  storage_file_free(file);
  furi_record_close(RECORD_STORAGE);
  t->lock = furi_mutex_alloc(FuriMutexTypeNormal);
  t->queue = furi_message_queue_alloc(8, sizeof(Frame));
  t->worker = furi_thread_alloc_ex("MeshPackets", 8192, consume, t);
  furi_thread_set_priority(t->worker, FuriThreadPriorityNormal);
  furi_thread_start(t->worker);
  return t;
}

void traffic_stop(Traffic *t) {
  const Frame stop = {0};
  enqueue(t, &stop, FuriWaitForever);
  furi_thread_join(t->worker);
  furi_thread_free(t->worker);
  furi_event_flag_free(t->events);
  companion_free(t->companion);
  furi_message_queue_free(t->queue);
  furi_mutex_free(t->lock);
  free(t);
}

bool traffic_receive(Traffic *t, const RxStream *rx, int rssi) {
  Frame frame = {.timestamp = traffic_time(t),
                 .sf = rx->sf,
                 .cr = rx->coding_rate,
                 .rssi = rssi,
                 .length = rx->length};
  memcpy(frame.data, rx->data, rx->length);
  return enqueue(t, &frame, 0);
}

void traffic_tx(Traffic *t, RxSf sf, uint8_t cr, const RadioRequest *request,
                const char *result, bool complete) {
  Frame frame = {.timestamp = traffic_time(t),
                 .sf = sf,
                 .cr = cr,
                 .tx_result = result,
                 .token = request ? request->token : 0,
                 .app_tx = request != NULL && request->app,
                 .complete = complete,
                 .ble = request != NULL && request->ble};
  enqueue(t, &frame, FuriWaitForever);
}

unsigned traffic_read(Traffic *t, unsigned age, TrafficEntry *entry,
                      bool *log_error) {
  furi_mutex_acquire(t->lock, FuriWaitForever);
  unsigned count = t->count;
  if (age < count)
    *entry =
        t->history[(t->head + TRAFFIC_HISTORY - age - 1) % TRAFFIC_HISTORY];
  *log_error = t->log_error;
  furi_mutex_release(t->lock);
  return count;
}
