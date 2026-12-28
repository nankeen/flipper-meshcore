// SPDX-License-Identifier: MIT
#include "../app/phy/stream.h"
#include <assert.h>

int main(void) {
  RxStream rx;
  rx_reset(&rx, RxSf8);
  rx.active = true;
  rx.period_q8 = (16 << 8) * 256;
  // An interior wrap at half a chip rounds to shift 256, not zero.
  rx.phase_q8 = (16 * 256) / 2;
  assert(rx_feed(&rx, false, 6) == RxNone);
  assert(rx.shift == 256);
  // On the symbol boundary, timing correction must retain that full shift.
  assert(rx_feed(&rx, true, 4096) == RxNone);
  assert(rx.phase_q8 >= 0 && rx.phase_q8 < rx.period_q8);
  return 0;
}
