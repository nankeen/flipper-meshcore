// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>
#include <storage/storage.h>

typedef struct {
  uint8_t seed[32], key[32];
} Node;

bool node_load(Node *node, Storage *storage);
void node_clear(Node *node);
