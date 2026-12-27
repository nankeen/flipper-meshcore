// SPDX-License-Identifier: MIT
#pragma once
#include <furi.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Event flags shared by USB CDC, BLE, and the companion worker.
enum {
  BleInput = 16,
  BleReset = 32,
  BleMaxFrame = 176,
};

typedef struct MeshBle MeshBle;
typedef void (*BleCommand)(void *context, const uint8_t *data, size_t length);

MeshBle *ble_alloc(void);
void ble_free(MeshBle *ble);
bool ble_start(MeshBle *ble, FuriEventFlag *events, BleCommand command,
               void *context);
void ble_stop(MeshBle *ble);
void ble_poll(MeshBle *ble, uint32_t flags);
bool ble_send(MeshBle *ble, const uint8_t *data, size_t length);
bool ble_is_connected(const MeshBle *ble);
uint32_t ble_session(const MeshBle *ble);
