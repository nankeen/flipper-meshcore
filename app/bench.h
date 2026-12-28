#pragma once
#include "phy/tx.h"
#include "phy/tx_power.h"
#include <stddef.h>
#include <stdint.h>

// Caller owns the idle CC1101 and frees the prepared wave after use or cancel.
// Preparation alone never enables the transmitter.
const char *bench_prepare(TxWave **wave, const uint8_t *packet, size_t len,
                          uint8_t sf, uint8_t cr);
int bench_power(int requested_dbm);
bool bench_tx_allowed(uint8_t sf);
const char *bench_send(TxWave *wave, uint8_t sf, int nominal_dbm,
                       bool *complete);
