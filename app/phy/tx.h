// SPDX-License-Identifier: MIT
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum {
    TxPhases = 10, // interleaved rotations of the same half-cycle run list
    TxHalfCycles = 338, // maximum (SF8)
    // SF7 uses up to 74 payload blocks of eight symbols. Store the SFD as one entry.
    TxMaxSymbols = 32 + 2 + 1 + 8 * (1 + (2 * 255 + 4 + 6) / 7),
};

typedef struct {
    uint8_t runs[TxHalfCycles * TxPhases]; // 2 us ticks per run
    uint8_t shifts[TxMaxSymbols];
    uint16_t run_count, symbol_ticks, sweep;
    uint16_t count, symbol, edge, remaining;
    bool high;
} TxWave;

// Prepare one 1..255 byte MeshCore narrow frame at SF7 or SF8, CR4/5..CR4/8.
bool tx_prepare(TxWave* wave, const uint8_t* packet, size_t len, uint8_t sf, uint8_t cr);
// Next high/low run in microseconds, or zero at end. No encoding during playback.
uint32_t tx_next(TxWave* wave, bool* level);
