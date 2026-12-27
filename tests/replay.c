#include "../app/phy/stream.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Read signed pulse durations or Flipper Sub-GHz RAW data on stdin.
int main(int argc, char **argv) {
  if (argc != 2 || (strcmp(argv[1], "7") && strcmp(argv[1], "8")))
    return 2;
  RxStream rx;
  rx_reset(&rx, argv[1][0] == '7' ? RxSf7 : RxSf8);
  char *line = NULL;
  size_t capacity = 0;
  while (getline(&line, &capacity, stdin) >= 0) {
    char *pos = line;
    if (!strncmp(pos, "RAW_Data:", 9))
      pos += 9;
    else if (strchr(pos, ':'))
      continue;
    for (;;) {
      char *next;
      long value = strtol(pos, &next, 10);
      if (next == pos)
        break;
      pos = next;
      if (value < -2147483647L || value > 2147483647L)
        return 2;
      RxEvent event = rx_feed(&rx, value > 0, (uint32_t)labs(value));
      if (event == RxPacket) {
        printf("SF%u CR4/%u ", (unsigned)rx.sf, rx.coding_rate);
        for (unsigned i = 0; i < rx.length; ++i)
          printf("%02x", rx.data[i]);
        putchar('\n');
      } else if (event == RxBadCrc)
        puts("bad crc");
      else if (event == RxBadHeader)
        puts("bad header");
    }
  }
  free(line);
  fprintf(stderr, "decoder: %zu bytes\n", sizeof(rx));
  return ferror(stdin) ? 1 : 0;
}
