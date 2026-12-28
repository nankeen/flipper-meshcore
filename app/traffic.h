#pragma once

#include "companion.h"
#include <stdbool.h>
#include <stdint.h>

#define TRAFFIC_DIR "/ext/apps_data/meshcore_companion"
#define TRAFFIC_HISTORY 8

typedef struct Traffic Traffic;

typedef struct {
  int16_t rssi;
  uint8_t sf, length, cr, hops;
  const char *label;
  char text[241];
} TrafficEntry;

Traffic *traffic_start(void);
void traffic_stop(Traffic *traffic);
const char *traffic_check(Traffic *traffic);
uint32_t traffic_time(const Traffic *traffic);
bool traffic_receive(Traffic *traffic, const RxStream *rx, int rssi);
Companion *traffic_companion(Traffic *traffic);
void traffic_tx(Traffic *traffic, RxSf sf, uint8_t cr,
                const RadioRequest *request, const char *result, bool complete);
// Age zero means newest. Return number of entries and a consistent snapshot.
unsigned traffic_read(Traffic *traffic, unsigned age, TrafficEntry *entry,
                      bool *log_error);
