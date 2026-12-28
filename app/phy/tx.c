// SPDX-License-Identifier: MIT
// Adapted from Paul Timmins' Flipper-LoRa-Detect app/transmit_wave.c.
#include "tx.h"
#include <string.h>

enum {
    SamplesPerChip = 8, // 500 ksample/s at 62.5 kHz bandwidth
    Preamble = 32,
    Down = Preamble + 2, // after the two private sync symbols
    HeaderNibbles = 5,
    CrcNibbles = 4,
    HeaderSymbols = 8, // explicit header always uses CR4/8
    Turn = 819200,
    Base = Turn / 50, // 10 kHz at 500 ksample/s
    Slot = Turn / (2 * TxPhases),
};

_Static_assert(sizeof(TxWave) < 4096, "TX heap budget");

// Phase at sample t is t*(Base + t*Sweep). Locate each 1/20-turn crossing
// to the nearest sample, then store the distance to the crossing half a
// turn later. Thus every tenth entry is the next run of the same chirp.
// Close the sweep at the nearest half-turn: 84.5 for SF7, 169 for SF8.
// The iterator carries polarity across the wrap, including SF7's odd half-cycle count.
static void make_runs(TxWave* wave) {
    uint8_t* runs = wave->runs;
    const unsigned run_count = wave->run_count;
    const unsigned sweep = wave->sweep;
    uint16_t previous[TxPhases];
    unsigned sample = 0;
    uint32_t midpoint = Base / 2 + sweep / 4; // phase at sample + 0.5
    for(unsigned edge = 0; edge < run_count; ++edge) {
        while(midpoint < edge * Slot) {
            ++sample;
            midpoint += Base + 2 * sample * sweep;
        }
        unsigned phase = edge % TxPhases;
        if(edge < TxPhases)
            runs[run_count - TxPhases + phase] = sample;
        else
            runs[edge - TxPhases] = sample - previous[phase];
        previous[phase] = sample;
    }
    for(unsigned i = 0; i < TxPhases; ++i)
        runs[run_count - TxPhases + i] += wave->symbol_ticks - previous[i];
}

static uint8_t hamming(uint8_t n, unsigned cr) {
    unsigned a = n & 1, b = (n >> 1) & 1, c = (n >> 2) & 1, d = n >> 3;
    if(cr == 5) return n | ((a ^ b ^ c ^ d) << 4);
    return n | ((a ^ b ^ c) << 4) | ((b ^ c ^ d) << 5) | ((a ^ b ^ d) << 6) |
           ((a ^ c ^ d) << 7);
}

static void block(
    uint8_t* shifts,
    const uint8_t* nibbles,
    unsigned rows,
    unsigned stride,
    unsigned mask,
    unsigned cr) {
    uint8_t words[8];
    for(unsigned i = 0; i < rows; ++i)
        words[i] = hamming(nibbles[i], cr);

    // Diagonal interleave, inverse Gray mapping, then LoRa's one-bin offset.
    for(unsigned i = 0; i < cr; ++i) {
        unsigned value = 0;
        for(unsigned j = 0; j < rows; ++j)
            value |= ((words[(i + j) % rows] >> i) & 1U) << j;
        value ^= value >> 1;
        value ^= value >> 2;
        value ^= value >> 4;
        shifts[i] = (value * stride + 1) & mask;
    }
}

bool tx_prepare(TxWave* wave, const uint8_t* packet, size_t len, uint8_t sf, uint8_t cr) {
    if(!wave || !packet || !len || len > 255 || (sf != 7 && sf != 8) || cr < 5 || cr > 8)
        return false;

    // Explicit header checksum columns for length and coding/CRC bits.
    // Use the run buffer as scratch until FEC is done.
    static const uint8_t columns[] = {6, 9, 10, 12, 17, 18, 20, 24};
    static const uint8_t coding_columns[] = {11, 7, 3, 5};
    const uint8_t coding = 2 * (cr - 4) + 1; // payload CR and CRC enabled
    uint8_t check = 0;
    for(unsigned i = 0; i < 8; ++i)
        if(len & (1U << i)) check ^= columns[i];
    for(unsigned i = 0; i < 4; ++i)
        if(coding & (1U << i)) check ^= coding_columns[i];
    uint8_t* nibbles = wave->runs;
    nibbles[0] = len >> 4;
    nibbles[1] = len & 15;
    nibbles[2] = coding;
    nibbles[3] = check >> 4;
    nibbles[4] = check & 15;
    uint8_t white = 0xff;
    for(unsigned i = 0; i < len; ++i) {
        uint8_t byte = packet[i] ^ white;
        nibbles[HeaderNibbles + 2 * i] = byte & 15;
        nibbles[HeaderNibbles + 2 * i + 1] = byte >> 4;
        white = (white << 1) |
                (((white >> 7) ^ (white >> 5) ^ (white >> 4) ^ (white >> 3)) & 1);
    }

    // LoRa XORs the final two bytes into the CRC, then sends it unwhitened.
    uint16_t crc = 0;
    for(unsigned i = 0; i + 2 < len; ++i) {
        crc ^= (uint16_t)packet[i] << 8;
        for(unsigned j = 0; j < 8; ++j)
            crc = (crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0);
    }
    crc ^= packet[len - 1];
    if(len > 1) crc ^= (uint16_t)packet[len - 2] << 8;
    for(unsigned i = 0; i < CrcNibbles; ++i)
        nibbles[HeaderNibbles + 2 * len + i] = (crc >> (4 * i)) & 15;

    // SF8 has room for one payload nibble in the header block; SF7 has none.
    const unsigned header_rows = sf - 2;
    const unsigned used = HeaderNibbles + 2 * len + CrcNibbles;
    const unsigned blocks = (used - header_rows + sf - 1) / sf;
    const unsigned chips = 1u << sf;
    memset(nibbles + used, 0, header_rows + blocks * sf - used);
    memset(wave->shifts, 0, Preamble);
    wave->shifts[Preamble] = 8; // private sync 0x12
    wave->shifts[Preamble + 1] = 16;
    wave->shifts[Down] = 0;
    uint8_t* shifts = wave->shifts + Down + 1;
    block(shifts, nibbles, header_rows, 4, chips - 1, HeaderSymbols);
    for(unsigned i = 0; i < blocks; ++i)
        block(
            shifts + HeaderSymbols + i * cr,
            nibbles + header_rows + i * sf,
            sf,
            1,
            chips - 1,
            cr);

    wave->symbol_ticks = chips * SamplesPerChip;
    wave->sweep = Turn / (SamplesPerChip * 2 * wave->symbol_ticks);
    wave->run_count = (TxHalfCycles * TxPhases) >> (8 - sf);
    make_runs(wave);
    wave->count = Down + 1 + HeaderSymbols + cr * blocks;
    wave->symbol = wave->edge = 0;
    wave->remaining = wave->symbol_ticks;
    wave->high = true;
    return true;
}

uint32_t tx_next(TxWave* wave, bool* level) {
    if(!wave->remaining) return 0;
    *level = wave->high;
    wave->high = !wave->high;

    unsigned edge = wave->edge;
    const unsigned run_count = wave->run_count;
    unsigned ticks;
    if(wave->symbol == Down) {
        // Play the same sweep backwards. Merge the last partial run of
        // the quarter-symbol into its neighbour rather than emit a runt.
        edge = (edge ? edge : run_count) - TxPhases;
        ticks = wave->runs[edge];
        if(wave->remaining < ticks + 3) ticks = wave->remaining;
    } else {
        ticks = wave->runs[edge];
        edge += TxPhases;
        if(edge >= run_count) edge -= run_count;
    }
    wave->remaining -= ticks;
    if(!wave->remaining && ++wave->symbol < wave->count) {
        // Rotate to the nearest template edge (at most one sample away).
        unsigned t = wave->shifts[wave->symbol] * SamplesPerChip;
        edge = (t * (Base + t * wave->sweep) + Slot / 2) / Slot;
        unsigned symbol_ticks = wave->symbol_ticks;
        wave->remaining = wave->symbol == Down ? 2 * symbol_ticks + symbol_ticks / 4 : symbol_ticks;
    }
    wave->edge = edge;
    return ticks * 2;
}
