// SPDX-License-Identifier: MIT
#include "bench.h"
#include <furi.h>
#include <furi/core/memmgr_heap.h>
#include <furi_hal.h>

// Async OOK preset from Paul Timmins' Flipper-LoRa-Detect tx_bench (MIT),
// lowest PA entry. This is not a spectrally clean LoRa modem. Shielded bench
// only.
static const uint8_t ook[] = {
    0x02, 0x0D, 0x03, 0x07, 0x08, 0x32, 0x0B, 0x06, 0x10, 0x0E, 0x11, 0x83,
    0x12, 0x30, 0x13, 0x00, 0x14, 0x00, 0x18, 0x18, 0x1D, 0x91, 0x21, 0xB6,
    0x22, 0x11, 0,    0,    0,    0x03, 0,    0,    0,    0,    0,    0};

static bool allowed(void) {
  // Check the carrier, desired upper band and the first mirror. Never
  // replace the firmware's region or assume tuning implies permission.
  return furi_hal_region_is_frequency_allowed(TX_CARRIER_HZ) &&
         furi_hal_region_is_frequency_allowed(TX_CARRIER_HZ - 72500) &&
         furi_hal_region_is_frequency_allowed(TX_CARRIER_HZ + 72500) &&
         furi_hal_region_is_frequency_allowed(869618000);
}

const char *bench_prepare(TxWave **wave, const uint8_t *packet, size_t len) {
  if (memmgr_heap_get_max_free_block() < sizeof(TxWave) + 1024 ||
      memmgr_get_free_heap() < sizeof(TxWave) + 8192)
    return "Low TX memory";
  TxWave *prepared = malloc(sizeof(*prepared));
  if (!tx_prepare(prepared, packet, len)) {
    free(prepared);
    return "Waveform failed";
  }
  if (!allowed()) {
    free(prepared);
    return "Wave OK; region blocks";
  }
  *wave = prepared;
  return NULL;
}

static LevelDuration next_pulse(void *context) {
  bool high;
  uint32_t us = tx_next(context, &high);
  return us ? level_duration_make(high, us) : level_duration_reset();
}

const char *bench_send(TxWave *wave, bool *complete) {
  *complete = false;
  if (!allowed())
    return "Region blocked";
  furi_hal_subghz_load_custom_preset(ook);
  uint32_t actual = furi_hal_subghz_set_frequency_and_path(TX_CARRIER_HZ);
  if (!furi_hal_region_is_frequency_allowed(actual))
    return "Region blocked";
  if (!furi_hal_subghz_start_async_tx(next_pulse, wave))
    return "TX start failed";
  uint32_t start = furi_get_tick();
  while (!furi_hal_subghz_is_async_tx_complete() &&
         furi_get_tick() - start < furi_ms_to_ticks(3000))
    furi_delay_tick(1);
  *complete = furi_hal_subghz_is_async_tx_complete();
  furi_hal_subghz_stop_async_tx();
  return *complete ? "TX done; no ACK" : "TX timed out";
}
