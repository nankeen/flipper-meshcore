// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Engine Engine;
enum { EnginePathBytes = 64, EnginePathUnknown = 0xff };
typedef struct {
  uint32_t (*ms)(void *context);
  uint32_t (*utc)(void *context);
  void (*random)(void *context, uint8_t *bytes, size_t len);
  bool (*send)(void *context, const uint8_t *bytes, size_t len, bool app);
  void (*tx_finished)(void *context);
  bool (*tx_enabled)(void *context);
  bool (*rx_busy)(void *context);
  uint8_t (*sf)(void *context); // Selected 62.5 kHz radio profile: 7 or 8.
  uint8_t (*cr)(void *context); // LoRa coding-rate denominator: 5..8.
  bool (*channel)(void *context, unsigned slot, uint8_t *hash, uint8_t key[16]);
  void (*group)(void *context, unsigned slot, uint32_t timestamp, uint8_t path,
                const uint8_t *text, size_t len);
  bool (*peer)(void *context, unsigned slot, uint8_t hash, uint8_t key[32]);
  // Packed path length, or EnginePathUnknown. A zero-hop route is valid.
  uint8_t (*load_path)(void *context, const uint8_t key[32],
                       uint8_t path[EnginePathBytes]);
  void (*learn_path)(void *context, const uint8_t key[32], const uint8_t *path,
                     uint8_t length);
  bool (*message)(void *context, const uint8_t key[32], uint32_t timestamp,
                  uint8_t path, const uint8_t *text, size_t len);
  void (*ack)(void *context, uint32_t tag);
  void (*sent)(void *context, bool success);
} EngineHooks;

// Owned and polled only by the companion worker. Completed frames are copied;
// the stock-radio thread owns all CC1101 operations and reports TX completion.
Engine *engine_alloc(const uint8_t seed[32], const EngineHooks *hooks,
                     void *context);
void engine_free(Engine *engine);
void engine_loop(Engine *engine);
void engine_rx(Engine *engine, const uint8_t *data, size_t len);
void engine_tx_result(Engine *engine, bool success);
bool engine_group(Engine *engine, const uint8_t key[16], uint8_t hash,
                  uint32_t timestamp, const char *text);
bool engine_advert(Engine *engine, const uint8_t *app_data, size_t len);
bool engine_direct(Engine *engine, const uint8_t key[32], uint32_t timestamp,
                   uint8_t attempt, const uint8_t *text, size_t len,
                   uint32_t *tag, bool *flood);

#ifdef __cplusplus
}
#endif
