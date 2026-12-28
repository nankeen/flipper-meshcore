// SPDX-License-Identifier: MIT
#include "serial.h"
#include <furi_hal_usb_cdc.h>
#include <string.h>

enum { Port = 1 };
static void sent(void *context) {
  MeshSerial *s = context;
  furi_event_flag_set(s->events, SerialSent);
}
static void received(void *context) {
  MeshSerial *s = context;
  furi_event_flag_set(s->events, SerialInput);
}
static void disconnected(MeshSerial *s) {
  ++s->generation;
  furi_event_flag_set(s->events, SerialReset | SerialSent);
}
static void state_changed(void *context, CdcState state) {
  if (state == CdcStateDisconnected)
    disconnected(context);
}
static void control_changed(void *context, CdcCtrlLine lines) {
  if (!(lines & CdcCtrlLineDTR))
    disconnected(context);
}
static CdcCallbacks callbacks = {
    .tx_ep_callback = sent,
    .rx_ep_callback = received,
    .state_callback = state_changed,
    .ctrl_line_callback = control_changed,
};

bool serial_start(MeshSerial *s, FuriEventFlag *events) {
  atomic_init(&s->generation, 0);
  s->events = events;
  s->previous = furi_hal_usb_get_config();
  // Do not displace an active USB app or bypass a firmware USB lock.
  if (s->previous == &usb_cdc_dual) {
    // Recover from an app terminated before restoring USB.
    s->previous = &usb_cdc_single;
  } else if (s->previous != &usb_cdc_single ||
             !furi_hal_usb_set_config(&usb_cdc_dual, NULL)) {
    return false;
  }
  furi_hal_cdc_set_callbacks(Port, &callbacks, s);
  return true;
}

void serial_stop(MeshSerial *s) {
  furi_hal_cdc_set_callbacks(Port, NULL, NULL);
  if (furi_hal_usb_get_config() == &usb_cdc_dual)
    furi_hal_usb_set_config(s->previous, NULL);
}

void serial_reset(MeshSerial *s) {
  s->session = s->generation;
  s->state = 0;
}

// ArduinoSerialInterface: '<' + LE16 length + body. Discard an oversized
// body in full: embedded '<' bytes in it must never execute as commands.
void serial_receive(MeshSerial *s, SerialCommand command, void *context) {
  uint8_t buf[CDC_DATA_SZ];
  int32_t n = furi_hal_cdc_receive(Port, buf, sizeof(buf));
  if (n > 0)
    FURI_LOG_D("MeshSerial", "RX %ld B", (long)n);
  uint32_t now = furi_get_tick();
  if (now - s->last_tick > furi_ms_to_ticks(1000))
    s->state = 0;
  s->last_tick = now;
  for (int32_t i = 0; i < n && s->session == s->generation; i++) {
    uint8_t b = buf[i];
    switch (s->state) {
    case 0:
      if (b == '<')
        s->state = 1;
      break;
    case 1:
      s->length = b;
      s->state = 2;
      break;
    case 2:
      s->length |= (uint16_t)b << 8;
      s->used = 0;
      s->state = s->length ? 3 : 0;
      break;
    case 3:
      if (s->length <= SerialMax)
        s->data[s->used] = b;
      if (++s->used == s->length) {
        s->state = 0;
        if (s->length <= SerialMax)
          command(context, s->data, s->length);
        else
          serial_reply(s, (const uint8_t[]){1, 6}, 2);
      }
      break;
    }
  }
}

bool serial_reply(MeshSerial *s, const uint8_t *data, size_t length) {
  uint8_t buf[SerialMax + 3] = {'>', (uint8_t)length, 0};
  if (!length || length > SerialMax)
    return false;
  memcpy(buf + 3, data, length);
  // A full final USB packet needs a zero-length terminator.
  size_t remaining = length + 3, size;
  do {
    if (s->session != s->generation)
      return false;
    size = remaining > CDC_DATA_SZ ? CDC_DATA_SZ : remaining;
    furi_event_flag_clear(s->events, SerialSent);
    furi_hal_cdc_send(Port, buf + length + 3 - remaining, size);
    uint32_t completed = furi_event_flag_wait(
        s->events, SerialSent, FuriFlagWaitAny, furi_ms_to_ticks(200));
    if ((completed & FuriFlagError) || !(completed & SerialSent) ||
        s->session != s->generation) {
      FURI_LOG_D("MeshSerial", "CDC reply not completed");
      return false;
    }
    remaining -= size;
  } while (size == CDC_DATA_SZ);
  return true;
}
