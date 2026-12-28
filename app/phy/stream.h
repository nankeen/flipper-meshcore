#pragma once

#include <stdbool.h>
#include <stdint.h>

// MeshCore narrow: explicit LoRa header, 62.5 kHz, private sync 0x12.
typedef enum { RxSf7 = 7, RxSf8 = 8 } RxSf;
typedef enum { RxNone, RxSync, RxBadHeader, RxBadCrc, RxPacket } RxEvent;

typedef struct {
    RxSf sf;
    uint32_t now_us, first_us, last_us;
    uint16_t periods;
    bool tracking, sync_one, active;
    int32_t period_q8, phase_q8;
    uint32_t wrap_width;
    int32_t wrap_q8;
    uint16_t shift;
    uint8_t column, words[8];
    uint16_t nibbles;
    uint8_t length, coding_rate; // bytes excluding CRC, and denominator (5..8)
    uint8_t data[255 + 2];
} RxStream;

// Initialise or discard all timing state on a retune or lost samples.
void rx_reset(RxStream* rx, RxSf sf);
// One completed high/low run in chronological order. Zero duration signals loss.
// Only RxPacket exposes a valid data[0..length); consume before the next feed.
RxEvent rx_feed(RxStream* rx, bool high, uint32_t duration_us);
