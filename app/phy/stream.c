// SPDX-License-Identifier: MIT
// PHY conventions and header masks adapted from Paul Timmins' Flipper-LoRa-Detect-RX
// 0e6fc52cf140e749b7b9903cbc72db6c370af24d (app/detector.c and app/payload.c).
#include "stream.h"
#include <string.h>

// 1 MHz timer, 16 us/chip. Keep sub-microsecond phase across symbols, not
// absolute fixed-point timestamps (which would overflow during idle listening).
enum { Q = 256, Chip = 16, MinPeriods = 6 };

void rx_reset(RxStream* rx, RxSf sf) {
    memset(rx, 0, sizeof(*rx));
    rx->sf = sf;
}

static bool near(int32_t delta, int32_t limit) {
    return delta >= -limit && delta <= limit;
}

// A falling edge marks a chirp wrap; the falling edges of the two sync
// symbols precede the regular grid by 8 and 16 chips respectively.
static bool acquire(RxStream* rx, uint32_t low_us) {
    const int32_t nominal = Chip << rx->sf;
    const uint32_t elapsed = rx->now_us - rx->last_us;
    if(rx->tracking && elapsed < 3u * (uint32_t)nominal) {
        const int32_t dt = (int32_t)elapsed * Q;
        if(low_us >= (unsigned)nominal / 8 && near(dt - rx->period_q8, 24 * Q)) {
            rx->last_us = rx->now_us;
            if(rx->periods == 64) {
                rx->first_us += (uint32_t)(rx->period_q8 * 32 / Q);
                rx->periods = 32;
            }
            ++rx->periods;
            rx->period_q8 = (int32_t)((rx->last_us - rx->first_us) * Q / rx->periods);
            rx->sync_one = false;
            return false;
        }
        if(rx->periods >= MinPeriods) {
            if(near(dt - rx->period_q8 + 8 * Chip * Q, 20 * Q)) rx->sync_one = true;
            if(rx->sync_one && near(dt - 2 * rx->period_q8 + 16 * Chip * Q, 20 * Q)) {
                // Two sync chirps, two downchirps and a quarter chirp.
                rx->phase_q8 = dt - 17 * rx->period_q8 / 4;
                rx->active = true;
                rx->tracking = false;
                rx->length = rx->column = rx->nibbles = 0;
                rx->wrap_width = 0;
                return true;
            }
        }
        if(dt < rx->period_q8 + 24 * Q || (rx->sync_one && dt < 2 * rx->period_q8))
            return false;
    }
    if(low_us >= (unsigned)nominal / 8) {
        rx->first_us = rx->last_us = rx->now_us;
        rx->periods = 0;
        rx->period_q8 = nominal * Q;
        rx->tracking = true;
        rx->sync_one = false;
    }
    return false;
}

static uint8_t parity(unsigned v) {
    return (0x6996u >> (v & 15)) & 1;
}

static uint8_t check_header(const uint8_t* n) {
    static const uint8_t masks[5][3] = {{15,0,0},{8,14,1},{4,9,10},{2,5,7},{1,2,15}};
    uint8_t check = 0;
    for(unsigned i = 0; i < 5; ++i) {
        unsigned v = (n[0] & masks[i][0]) ^ (n[1] & masks[i][1]) ^ (n[2] & masks[i][2]);
        check = (check << 1) | parity(v);
    }
    return check;
}

// Systematic data in the low nibble. CR 4/5 and 4/6 cannot uniquely correct
// a single bad bit; keep data bits there and let the packet CRC decide.
static uint8_t correct(uint8_t word, unsigned width) {
    unsigned n = word & 15;
    if(width < 7) return n;
    unsigned check = parity(n & 7) | (parity(n & 14) << 1) |
                     (parity(n & 11) << 2) | (parity(n & 13) << 3);
    unsigned syndrome = ((word >> 4) ^ check) & ((1u << (width - 4)) - 1);
    static const uint8_t columns[] = {13, 7, 11, 14};
    for(unsigned bit = 0; bit < 4; ++bit) {
        if(syndrome == (columns[bit] & (width == 7 ? 7u : 15u))) return n ^ (1u << bit);
    }
    return n;
}

static RxEvent finish(RxStream* rx) {
    uint8_t white = 0xff;
    uint16_t crc = 0;
    for(unsigned i = 0; i < rx->length; ++i) {
        uint8_t byte = rx->data[i] ^= white;
        white = (white << 1) | (((white >> 7) ^ (white >> 5) ^ (white >> 4) ^ (white >> 3)) & 1);
        if(i + 2 >= rx->length) continue;
        crc ^= (uint16_t)byte << 8;
        for(unsigned j = 0; j < 8; ++j)
            crc = (crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0);
    }
    const uint8_t* end = rx->data + rx->length;
    crc ^= end[-1] | (end[-2] << 8);
    return crc == (end[0] | (end[1] << 8)) ? RxPacket : RxBadCrc;
}

static RxEvent symbol(RxStream* rx) {
    const bool header = rx->length == 0;
    const unsigned rows = header ? rx->sf - 2 : rx->sf;
    const unsigned width = header ? 8 : rx->coding_rate;
    // A zero-shift chirp has no interior wrap. Boundary transitions between
    // unrelated symbols are not evidence of an interior wrap either.
    unsigned shift = rx->wrap_width ? rx->shift : 0;
    rx->wrap_width = 0;
    unsigned value = (shift - 1) & ((1u << rx->sf) - 1);
    if(header) value >>= 2;
    unsigned gray = value ^ (value >> 1);
    if(!rx->column) memset(rx->words, 0, sizeof(rx->words));
    for(unsigned bit = 0; bit < rows; ++bit)
        rx->words[(rx->column + bit) % rows] |= ((gray >> bit) & 1) << rx->column;
    if(++rx->column < width) return RxNone;
    rx->column = 0;
    for(unsigned i = 0; i < rows; ++i) rx->words[i] = correct(rx->words[i], width);
    const uint8_t* n = rx->words;
    if(header) {
        rx->length = (n[0] << 4) | n[1];
        rx->coding_rate = 4 + (n[2] >> 1);
        if(rx->length < 2 || !(n[2] & 1) || rx->coding_rate < 5 || rx->coding_rate > 8 ||
           check_header(n) != ((n[3] << 4) | n[4])) return RxBadHeader;
    }
    // SF8 carries the first payload nibble in the header itself.
    for(unsigned i = header ? 5 : 0; i < rows; ++i) {
        uint8_t* byte = &rx->data[rx->nibbles / 2];
        if(rx->nibbles & 1) *byte |= n[i] << 4;
        else *byte = n[i];
        if(++rx->nibbles == 2u * (rx->length + 2u)) return finish(rx);
    }
    return RxNone;
}

RxEvent rx_feed(RxStream* rx, bool high, uint32_t duration_us) {
    const unsigned nominal = Chip << rx->sf;
    if(!duration_us || (!rx->active && duration_us > 3 * nominal)) {
        rx_reset(rx, rx->sf);
        return RxNone;
    }
    RxEvent event = RxNone;
    if(!rx->active && !high && acquire(rx, duration_us)) event = RxSync;
    rx->now_us += duration_us;
    if(!rx->active) return event;

    // Longest credible low wins over short discriminator chatter. Ignore
    // falls within half a chip of a symbol boundary. Track fractional drift
    // only from selected interior wraps, not from level transitions.
    int32_t chip = rx->period_q8 >> rx->sf;
    if(!high && duration_us >= 6 && duration_us > rx->wrap_width &&
       rx->phase_q8 >= chip / 2 && rx->phase_q8 < rx->period_q8 - chip / 2) {
        rx->wrap_width = duration_us;
        rx->wrap_q8 = rx->phase_q8;
        rx->shift = (rx->period_q8 - rx->phase_q8 + chip / 2) / chip;
    }
    const bool gap = duration_us > 3 * nominal;
    rx->phase_q8 += (int32_t)(gap ? 3 * nominal : duration_us) * Q;
    while(rx->phase_q8 >= rx->period_q8) {
        rx->phase_q8 -= rx->period_q8;
        if(rx->wrap_width) {
            int32_t error = rx->wrap_q8 + rx->shift * chip - rx->period_q8;
            rx->phase_q8 -= error / 2;
        }
        event = symbol(rx);
        if(event != RxNone) {
            rx->active = false;
            return event;
        }
    }
    if(gap) rx_reset(rx, rx->sf);
    return event;
}
