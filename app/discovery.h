// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>

// Cap unsolicited new-contact notifications and writes, not updates or imports.
enum { DiscoveryBurst = 8 };
typedef struct {
  uint32_t since;
  unsigned count;
} DiscoveryLimit;

static inline bool discovery_allow(DiscoveryLimit *limit, uint32_t now,
                                   uint32_t window) {
  if (!limit->count || now - limit->since >= window) {
    limit->since = now;
    limit->count = 0;
  }
  if (limit->count == DiscoveryBurst)
    return false;
  ++limit->count;
  return true;
}
