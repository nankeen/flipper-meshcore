// SPDX-License-Identifier: MIT
#pragma once
#include "ble.h"
#include "mesh/packet.h"
#include "phy/stream.h"
#include <furi.h>
#include <storage/storage.h>

typedef struct Companion Companion;
typedef struct {
  uint32_t generation;
  bool ble;
  uint8_t size;
  uint8_t bytes[255];
} RadioRequest;

Companion *companion_alloc(int32_t utc_offset);
void companion_free(Companion *c);
uint32_t companion_time(const Companion *c);
// Worker thread. All parsing, signing, SD writes and USB I/O happen here.
void companion_start(Companion *c, Storage *storage, FuriEventFlag *events);
void companion_stop(Companion *c);
void companion_poll(Companion *c, uint32_t flags);
void companion_receive(Companion *c, const MeshPacket *packet,
                       uint32_t received);
void companion_result(Companion *c, uint32_t generation, bool complete,
                      bool ble);
// RF thread. The physical arm expires after one send or 30 seconds.
const char *companion_status(Companion *c);
void companion_band(Companion *c, RxSf sf);
bool companion_arm(Companion *c, bool enable);
bool companion_armed(Companion *c);
bool companion_take(Companion *c, RadioRequest *request);
