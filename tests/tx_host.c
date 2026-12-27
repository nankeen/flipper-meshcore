// SPDX-License-Identifier: MIT
#include "../app/mesh/packet.h"
#include "../app/phy/tx.h"
#include <stdio.h>

static bool emit(TxWave* wave, const uint8_t* packet, size_t len) {
    if(!tx_prepare(wave, packet, len)) return false;
    bool level;
    uint32_t duration;
    while((duration = tx_next(wave, &level)) != 0)
        printf("%s%lu ", level ? "" : "-", (unsigned long)duration);
    putchar('\n');
    return !ferror(stdout);
}

int main(void) {
    static TxWave wave;
    uint8_t packet[255] = {0};
    if(tx_prepare(&wave, packet, 0) || tx_prepare(&wave, packet, 256)) return 1;

    printf("%lu\n", (unsigned long)TX_CARRIER_HZ);
    size_t len = mesh_channel_packet(packet, 0x67452301, "FZ: Test");
    if(len != 21 || !emit(&wave, packet, len)) return 1;
    for(unsigned i = 0; i < sizeof(packet); ++i)
        packet[i] = (uint8_t)(73 * i + 37);
    static const uint8_t lengths[] = {1, 2, 3, 4, 37, 53, 117, 255};
    for(unsigned i = 0; i < sizeof(lengths); ++i)
        if(!emit(&wave, packet, lengths[i])) return 1;
    return 0;
}
