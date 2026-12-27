#pragma once
#include "phy/tx.h"
#include <stddef.h>
#include <stdint.h>

// Caller owns the idle CC1101 and frees the prepared wave after use or cancel.
// Preparation alone never enables the transmitter.
const char *bench_prepare(TxWave **wave, const uint8_t *packet, size_t len);
const char *bench_send(TxWave *wave, bool *complete);
