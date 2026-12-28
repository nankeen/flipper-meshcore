// SPDX-License-Identifier: MIT
#include "../app/mesh/packet.h"
#include "../app/phy/profile.h"
#include "../app/phy/tx.h"
#include <stdio.h>

static bool emit(TxWave *wave, const uint8_t *packet, size_t len) {
  // Reuse the same iterator across SFs and rates, as when changing profiles.
  for (uint8_t sf = 8; sf >= 7; --sf) {
    for (uint8_t cr = 5; cr <= 8; ++cr) {
      if (!tx_prepare(wave, packet, len, sf, cr))
        return false;
      printf("%lu\n", (unsigned long)radio_airtime_us(sf, cr, len));
      bool level;
      uint32_t duration;
      while ((duration = tx_next(wave, &level)) != 0)
        printf("%s%lu ", level ? "" : "-", (unsigned long)duration);
      putchar('\n');
    }
  }
  return !ferror(stdout);
}

int main(void) {
  static TxWave wave;
  uint8_t packet[256] = {0};
  if (tx_prepare(&wave, packet, 1, 6, 8) || tx_prepare(&wave, packet, 1, 9, 8))
    return 1;
  if (radio_frequency(6) || radio_frequency(9) || radio_tx_carrier(6) ||
      radio_tx_carrier(9))
    return 1;
  for (uint8_t sf = 8; sf >= 7; --sf) {
    if (tx_prepare(&wave, packet, 1, sf, 0) ||
        tx_prepare(&wave, packet, 1, sf, 4) ||
        tx_prepare(&wave, packet, 1, sf, 9) ||
        tx_prepare(&wave, packet, 1, sf, 255))
      return 1;
    for (uint8_t cr = 5; cr <= 8; ++cr)
      if (tx_prepare(&wave, packet, 0, sf, cr) ||
          tx_prepare(&wave, packet, sizeof(packet), sf, cr))
        return 1;
    printf("%lu %lu\n", (unsigned long)radio_frequency(sf),
           (unsigned long)radio_tx_carrier(sf));
  }

  size_t len = mesh_channel_packet(packet, 0x67452301, "FZ: Test");
  if (len != 21 || !emit(&wave, packet, len))
    return 1;
  for (unsigned i = 0; i < sizeof(packet); ++i)
    packet[i] = (uint8_t)(73 * i + 37);
  static const uint8_t lengths[] = {1, 2, 3, 4, 5, 6, 7, 37, 53, 117, 255};
  for (unsigned i = 0; i < sizeof(lengths); ++i)
    if (!emit(&wave, packet, lengths[i]))
      return 1;
  return 0;
}
