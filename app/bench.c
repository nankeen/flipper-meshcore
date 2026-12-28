// SPDX-License-Identifier: MIT
#include "bench.h"
#include "phy/profile.h"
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

int bench_power(int requested_dbm) {
  return tx_power_at_most(requested_dbm).dbm;
}

enum {
  DmaBytes = FURI_HAL_SUBGHZ_ASYNC_TX_BUFFER_FULL * sizeof(uint32_t),
  ServiceReserve = 3072,
};

static bool allowed(uint32_t carrier) {
  // Protect both the desired sideband and its first mirror.
  return furi_hal_region_is_frequency_allowed(carrier) &&
         furi_hal_region_is_frequency_allowed(carrier - RadioTxSidebandEdge) &&
         furi_hal_region_is_frequency_allowed(carrier + RadioTxSidebandEdge);
}

static bool power_allowed(uint32_t carrier, int dbm) {
  const FuriHalRegionBand *band =
      furi_hal_region_get_band(carrier - RadioTxSidebandEdge);
  if (!band || dbm > band->power_limit)
    return false;
  band = furi_hal_region_get_band(carrier);
  if (!band || dbm > band->power_limit)
    return false;
  band = furi_hal_region_get_band(carrier + RadioTxSidebandEdge);
  return band && dbm <= band->power_limit;
}

bool bench_tx_allowed(uint8_t sf) {
  uint32_t carrier = radio_tx_carrier(sf);
  return carrier && allowed(carrier);
}

const char *bench_prepare(TxWave **wave, const uint8_t *packet, size_t len,
                          uint8_t sf, uint8_t cr) {
  if (!bench_tx_allowed(sf))
    return "Region blocked";
  if (memmgr_heap_get_max_free_block() < sizeof(TxWave) + 64 ||
      memmgr_get_free_heap() < sizeof(TxWave) + DmaBytes + ServiceReserve)
    return "Low TX memory";
  TxWave *prepared = malloc(sizeof(*prepared));
  if (!tx_prepare(prepared, packet, len, sf, cr)) {
    free(prepared);
    return "Waveform failed";
  }
  *wave = prepared;
  return NULL;
}

static LevelDuration next_pulse(void *context) {
  bool high;
  uint32_t us = tx_next(context, &high);
  return us ? level_duration_make(high, us) : level_duration_reset();
}

const char *bench_send(TxWave *wave, uint8_t sf, int nominal_dbm,
                       bool *complete) {
  *complete = false;
  if (!bench_tx_allowed(sf))
    return "Region blocked";
  TxPower power = tx_power_at_most(nominal_dbm);
  if (!power_allowed(radio_tx_carrier(sf), power.dbm))
    return "Region power limit";
  if (memmgr_heap_get_max_free_block() < DmaBytes + 64 ||
      memmgr_get_free_heap() < DmaBytes + ServiceReserve)
    return "Low TX DMA memory";
  furi_hal_subghz_load_custom_preset(ook);
  const uint8_t pa[8] = {0, power.reg};
  furi_hal_subghz_load_patable(pa);
  uint32_t actual =
      furi_hal_subghz_set_frequency_and_path(radio_tx_carrier(sf));
  if (!allowed(actual))
    return "Region blocked";
  if (!power_allowed(actual, power.dbm))
    return "Region power limit";
  if (!furi_hal_subghz_start_async_tx(next_pulse, wave))
    return "TX start failed";
  uint32_t start = furi_get_tick();
  while (!furi_hal_subghz_is_async_tx_complete() &&
         furi_get_tick() - start < furi_ms_to_ticks(3000))
    furi_delay_tick(1);
  *complete = furi_hal_subghz_is_async_tx_complete();
  furi_hal_subghz_stop_async_tx();
  return *complete ? "TX complete" : "TX timed out";
}
