// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

static inline uint32_t radio_frequency(uint8_t sf) {
  return sf == 7 || sf == 8 ? 869618000u : 0;
}

enum { RadioTxSidebandEdge = 72500 };

// The OOK upper sideband spans +10 to +72.5 kHz around the carrier.
static inline uint32_t radio_tx_carrier(uint8_t sf) {
  uint32_t center = radio_frequency(sf);
  return center ? center - 41250u : 0;
}

static inline uint32_t radio_airtime_us(uint8_t sf, uint8_t cr, unsigned len) {
  // 32 preamble, 2 sync, 2.25 downchirps, 8 header symbols, then CR4/cr blocks.
  uint32_t symbol = 16u << sf; // 62.5 kHz, SF7 or SF8.
  return (44u + cr * ((2u * len + 10u) / sf)) * symbol + symbol / 4u;
}
