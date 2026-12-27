// SPDX-License-Identifier: MIT
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Input: channel hash, two-byte MAC, then complete AES blocks.
enum { MeshMaxCiphertext = 240 };
const uint8_t *mesh_channel_key(void);
bool mesh_channel_open(uint8_t plain[MeshMaxCiphertext], const uint8_t *group,
                       size_t len);
