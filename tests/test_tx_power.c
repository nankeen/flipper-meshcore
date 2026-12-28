// SPDX-License-Identifier: MIT
#include "../app/phy/tx_power.h"
#include <assert.h>
#include <stdio.h>

int main(void) {
  static const TxPower levels[] = {
      {12, 0xc0}, {10, 0xc5},  {7, 0xcd},   {5, 0x86},   {0, 0x50},
      {-6, 0x37}, {-10, 0x26}, {-15, 0x1d}, {-20, 0x17}, {-30, 0x03},
  };
  for (unsigned i = 0; i < sizeof(levels) / sizeof(levels[0]); ++i) {
    TxPower selected = tx_power_at_most(levels[i].dbm);
    assert(selected.dbm == levels[i].dbm && selected.reg == levels[i].reg);
    if (i) {
      for (int request = levels[i].dbm; request < levels[i - 1].dbm;
           ++request) {
        selected = tx_power_at_most(request);
        assert(selected.dbm == levels[i].dbm && selected.reg == levels[i].reg);
        assert(selected.dbm <= request);
      }
    }
  }
  assert(BenchMinDbm == -30 && BenchMaxDbm == 12);
  for (int request = -128; request <= 127; ++request)
    assert(tx_power_valid(request) == (request >= -30 && request <= 12));
  puts("TX power: 868 MHz PA table and rounding boundaries passed");
  return 0;
}
