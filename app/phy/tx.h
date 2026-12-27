// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The upper OOK sideband spans +10 to +72.5 kHz, centred on 869.618 MHz.
#define TX_CARRIER_HZ 869576750UL

enum {
    TxPhases = 10, // interleaved rotations of the same half-cycle run list
    TxHalfCycles = 338,
    TxMaxSymbols = 32 + 2 + 1 + 8 * (1 + 65), // count the entire SFD as one entry
};

typedef struct {
    uint8_t runs[TxHalfCycles * TxPhases]; // 2 us ticks per run
    uint8_t shifts[TxMaxSymbols];
    uint16_t count, symbol, edge, remaining;
    bool high;
} TxWave;

// Prepare one 1..255 byte MeshCore narrow frame and rewind its run iterator.
bool tx_prepare(TxWave* wave, const uint8_t* packet, size_t len);
// Next high/low run in microseconds, or zero at end. No encoding during playback.
uint32_t tx_next(TxWave* wave, bool* level);
