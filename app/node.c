// SPDX-License-Identifier: MIT
#include "node.h"
#include "mesh/identity.h"
#include "traffic.h"
#include <furi_hal.h>
#include <furi_hal_crypto.h>
#include <string.h>
#include <toolbox/saved_struct.h>

#define NODE_FILE TRAFFIC_DIR "/identity.bin"
typedef struct {
  uint8_t iv[16], encrypted[32], key[32];
} StoredNode;

bool node_load(Node *node, Storage *storage) {
  StoredNode stored;
  FS_Error status = storage_common_stat(storage, NODE_FILE, NULL);
  bool create = status == FSE_NOT_EXIST;
  if (create) {
    furi_hal_random_fill_buf(stored.iv, sizeof(stored.iv));
    do {
      furi_hal_random_fill_buf(node->seed, sizeof(node->seed));
      mesh_identity_key(node->key, node->seed);
    } while (!node->key[0] || node->key[0] == 0xff);
    memcpy(stored.key, node->key, 32);
  } else if (status != FSE_OK ||
             !saved_struct_load(NODE_FILE, &stored, sizeof(stored), 0x4d, 1)) {
    // Never rotate identity on an I/O error or a corrupt SD card.
    return false;
  }
  const uint8_t slot = FURI_HAL_CRYPTO_ENCLAVE_UNIQUE_KEY_SLOT;
  if (!furi_hal_crypto_enclave_ensure_key(slot) ||
      !furi_hal_crypto_enclave_load_key(slot, stored.iv))
    return false;
  bool ok = create ? furi_hal_crypto_encrypt(node->seed, stored.encrypted, 32)
                   : furi_hal_crypto_decrypt(stored.encrypted, node->seed, 32);
  if (!furi_hal_crypto_enclave_unload_key(slot) || !ok)
    return false;
  if (create)
    return saved_struct_save(NODE_FILE, &stored, sizeof(stored), 0x4d, 1);
  mesh_identity_key(node->key, node->seed);
  return memcmp(node->key, stored.key, 32) == 0;
}

void node_clear(Node *node) {
  volatile uint8_t *p = node->seed;
  for (size_t i = 0; i < sizeof(node->seed); i++)
    p[i] = 0;
}
