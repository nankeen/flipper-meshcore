// SPDX-License-Identifier: MIT
// Adapted from Paul Timmins' Flipper-LoRa-Detect app/transmit_wave.c.
#include "tx.h"
#include <string.h>

enum {
    SamplesPerChip = 8, // 500 ksample/s at 62.5 kHz bandwidth
    Symbol = 256 * SamplesPerChip,
    Preamble = 32,
    Down = Preamble + 2, // after the two private sync symbols
    RunCount = TxHalfCycles * TxPhases,
    Turn = 819200,
    Base = Turn / 50, // 10 kHz at 500 ksample/s
    Sweep = Turn / (SamplesPerChip * 2 * Symbol),
    Slot = Turn / (2 * TxPhases),
};

_Static_assert(sizeof(TxWave) < 4096, "TX heap budget");

// Phase at sample t is t*(Base + t*Sweep). Locate each 1/20-turn crossing
// to the nearest sample, then store the distance to the crossing half a
// turn later. Thus every tenth entry is the next run of the same chirp.
// Closing the 168.96-turn sweep at 169 turns resets phase by 0.04 turn
// at the frequency wrap without changing the sweep rate or symbol time.
static void make_runs(uint8_t* runs) {
    uint16_t previous[TxPhases];
    unsigned sample = 0;
    uint32_t midpoint = Base / 2 + Sweep / 4; // phase at sample + 0.5
    for(unsigned edge = 0; edge < RunCount; ++edge) {
        while(midpoint < edge * Slot) {
            ++sample;
            midpoint += Base + 2 * sample * Sweep;
        }
        unsigned phase = edge % TxPhases;
        if(edge < TxPhases)
            runs[RunCount - TxPhases + phase] = sample;
        else
            runs[edge - TxPhases] = sample - previous[phase];
        previous[phase] = sample;
    }
    for(unsigned i = 0; i < TxPhases; ++i)
        runs[RunCount - TxPhases + i] += Symbol - previous[i];
}

static uint8_t hamming(uint8_t n) {
    unsigned a = n & 1, b = (n >> 1) & 1, c = (n >> 2) & 1, d = n >> 3;
    return n | ((a ^ b ^ c) << 4) | ((b ^ c ^ d) << 5) | ((a ^ b ^ d) << 6) |
           ((a ^ c ^ d) << 7);
}

static void block(uint8_t* shifts, const uint8_t* nibbles, unsigned width) {
    uint8_t words[8];
    for(unsigned i = 0; i < width; ++i)
        words[i] = hamming(nibbles[i]);

    // Diagonal interleave, inverse Gray mapping, then LoRa's one-bin offset.
    for(unsigned i = 0; i < 8; ++i) {
        unsigned value = 0;
        for(unsigned j = 0; j < width; ++j)
            value |= ((words[(i + j) % width] >> i) & 1U) << j;
        value ^= value >> 1;
        value ^= value >> 2;
        value ^= value >> 4;
        shifts[i] = (value * (width == 6 ? 4 : 1) + 1) % 256;
    }
}

bool tx_prepare(TxWave* wave, const uint8_t* packet, size_t len) {
    if(!wave || !packet || !len || len > 255) return false;

    // Explicit header checksum columns for length bits 0..7; CR4/8 + CRC
    // contributes 0x0e. Use the run buffer as scratch until FEC is done.
    static const uint8_t columns[] = {6, 9, 10, 12, 17, 18, 20, 24};
    uint8_t check = 0x0e;
    for(unsigned i = 0; i < 8; ++i)
        if(len & (1U << i)) check ^= columns[i];
    uint8_t* nibbles = wave->runs;
    nibbles[0] = len >> 4;
    nibbles[1] = len & 15;
    nibbles[2] = 9;
    nibbles[3] = check >> 4;
    nibbles[4] = check & 15;
    uint8_t white = 0xff;
    for(unsigned i = 0; i < len; ++i) {
        uint8_t byte = packet[i] ^ white;
        nibbles[5 + 2 * i] = byte & 15;
        nibbles[6 + 2 * i] = byte >> 4;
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
    for(unsigned i = 0; i < 4; ++i)
        nibbles[5 + 2 * len + i] = (crc >> (4 * i)) & 15;

    // The sixth header nibble carries the first whitened payload nibble.
    unsigned blocks = (2 * len + 4 - 1 + 7) / 8;
    unsigned used = 5 + 2 * len + 4;
    memset(nibbles + used, 0, 6 + blocks * 8 - used);
    memset(wave->shifts, 0, Preamble);
    wave->shifts[Preamble] = 8; // private sync 0x12
    wave->shifts[Preamble + 1] = 16;
    wave->shifts[Down] = 0;
    block(wave->shifts + Down + 1, nibbles, 6);
    for(unsigned i = 0; i < blocks; ++i)
        block(wave->shifts + Down + 9 + i * 8, nibbles + 6 + i * 8, 8);

    make_runs(wave->runs);
    wave->count = Down + 1 + 8 * (1 + blocks);
    wave->symbol = wave->edge = 0;
    wave->remaining = Symbol;
    wave->high = true;
    return true;
}

uint32_t tx_next(TxWave* wave, bool* level) {
    if(!wave->remaining) return 0;
    *level = wave->high;
    wave->high = !wave->high;

    unsigned edge = wave->edge;
    unsigned ticks;
    if(wave->symbol == Down) {
        // Play the same sweep backwards. Merge the last partial run of
        // the quarter-symbol into its neighbour rather than emit a runt.
        edge = (edge ? edge : RunCount) - TxPhases;
        ticks = wave->runs[edge];
        if(wave->remaining < ticks + 3) ticks = wave->remaining;
    } else {
        ticks = wave->runs[edge];
        edge += TxPhases;
        if(edge >= RunCount) edge -= RunCount;
    }
    wave->remaining -= ticks;
    if(!wave->remaining && ++wave->symbol < wave->count) {
        // Rotate to the nearest template edge (at most one sample away).
        unsigned t = wave->shifts[wave->symbol] * SamplesPerChip;
        edge = (t * (Base + t * Sweep) + Slot / 2) / Slot;
        wave->remaining = wave->symbol == Down ? 2 * Symbol + Symbol / 4 : Symbol;
    }
    wave->edge = edge;
    return ticks * 2;
}
