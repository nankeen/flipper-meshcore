// SPDX-License-Identifier: MIT
#pragma once
#include "ble.h"
#include "mesh/packet.h"
#include "phy/stream.h"
#include <furi.h>
#include <storage/storage.h>

typedef struct Companion Companion;
typedef struct {
  uint32_t generation, tx_epoch, token;
  bool ble, app;
  int8_t tx_power;
  uint8_t size, sf, cr;
  uint8_t bytes[255];
} RadioRequest;

Companion *companion_alloc(int32_t utc_offset);
void companion_free(Companion *c);
uint32_t companion_time(const Companion *c);
// Worker thread. All parsing, signing, SD writes and USB I/O happen here.
void companion_start(Companion *c, Storage *storage, FuriEventFlag *events);
void companion_stop(Companion *c);
void companion_poll(Companion *c, uint32_t flags);
void companion_receive(Companion *c, MeshPacket *packet, const uint8_t *data,
                       size_t len, uint32_t received, RxSf sf);
void companion_result(Companion *c, uint32_t token, bool complete);
void companion_tick(Companion *c);
// The RF thread owns the toggle and checks it again immediately before TX.
const char *companion_status(Companion *c);
RxSf companion_band(const Companion *c);
uint8_t companion_cr(const Companion *c);
void companion_rx_busy(Companion *c, bool busy);
bool companion_set_tx(Companion *c, bool enable);
bool companion_tx_enabled(const Companion *c);
bool companion_can_send(const Companion *c, const RadioRequest *request);
bool companion_take(Companion *c, RadioRequest *request);
