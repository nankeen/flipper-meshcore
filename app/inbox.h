// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <storage/storage.h>

enum { InboxLimit = 24 };

typedef struct {
  uint32_t timestamp;
  uint8_t path, channel, peer[6], direct;
  char text[161];
} InboxMessage;

// Serialize calls on the companion worker. Count is updated only on success.
// Push at capacity evicts the oldest record; peek and pop return false when empty.
bool inbox_open(Storage *storage, unsigned *count);
bool inbox_push(Storage *storage, unsigned *count, const InboxMessage *message);
bool inbox_peek(Storage *storage, InboxMessage *message);
bool inbox_pop(Storage *storage, unsigned *count);
bool inbox_clear_channel(Storage *storage, unsigned *count, uint8_t channel);
// False also covers a missing/unreadable inbox; push independently checks it.
bool inbox_contains(Storage *storage, const InboxMessage *message);
