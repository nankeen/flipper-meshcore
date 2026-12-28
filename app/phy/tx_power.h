// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>

// TI CC1101 datasheet, table 37: 868 MHz, wire-wound reference matching.
// Output levels are nominal carrier power, not measured sideband or EIRP.
enum { BenchMinDbm = -30, BenchMaxDbm = 12 };

typedef struct {
  int8_t dbm;
  uint8_t reg;
} TxPower;

static inline bool tx_power_valid(int requested_dbm) {
  return requested_dbm >= BenchMinDbm && requested_dbm <= BenchMaxDbm;
}

static inline TxPower tx_power_at_most(int requested_dbm) {
  static const TxPower levels[] = {
      {12, 0xc0}, {10, 0xc5},  {7, 0xcd},   {5, 0x86},   {0, 0x50},
      {-6, 0x37}, {-10, 0x26}, {-15, 0x1d}, {-20, 0x17}, {-30, 0x03},
  };
  unsigned i = 0;
  while (i + 1 < sizeof(levels) / sizeof(levels[0]) &&
         levels[i].dbm > requested_dbm)
    ++i;
  return levels[i];
}
