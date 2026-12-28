// SPDX-License-Identifier: MIT
#pragma once
#include <furi.h>
#include <furi_hal.h>
#include <stdatomic.h>

// CDC0 remains reserved for the normal Flipper CLI/RPC service.
enum {
  SerialInput = 1,
  SerialReset = 2,
  SerialSent = 4,
  RadioInput = 8,
  SerialMax = 176
};
typedef struct {
  FuriEventFlag *events;
  FuriHalUsbInterface *previous;
  atomic_uint generation;
  uint32_t session, last_tick;
  uint16_t used, length;
  uint8_t state;
  uint8_t data[SerialMax];
} MeshSerial;

typedef void (*SerialCommand)(void *context, const uint8_t *frame,
                              size_t length);
bool serial_start(MeshSerial *s, FuriEventFlag *events);
void serial_stop(MeshSerial *s);
void serial_reset(MeshSerial *s);
void serial_receive(MeshSerial *s, SerialCommand command, void *context);
bool serial_reply(MeshSerial *s, const uint8_t *data, size_t length);
