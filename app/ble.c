// SPDX-License-Identifier: MIT
// Custom Nordic UART Service profile for MeshCore companion apps.
// GATT profile/event conventions mirror Flipper firmware 1.5.1
// targets/f7/ble_glue/services/serial_service.c and profiles/serial_profile.c.
#include "ble.h"
#include "traffic.h"
#include <ble/core/auto/ble_types.h>
#include <ble/core/ble_defs.h>
#include <ble/core/ble_std.h>
#include <bt/bt_service/bt.h>
#include <furi_ble/event_dispatcher.h>
#include <furi_ble/gatt.h>
#include <furi_ble/profile_interface.h>
#include <furi_hal_bt.h>
#include <furi_hal_version.h>
#include <gap.h>
#include <stdatomic.h>
#include <string.h>

enum {
  // BlueNRG vendor-specific event codes (ble_vs_codes.h).
  AciGapPairingComplete = 0x0401U,
  AciGattAttributeModified = 0x0C01U,
  BleSlots = 8,
};

typedef struct {
  uint8_t type;
  uint8_t data[1];
} __attribute__((packed)) MeshHciUart;

typedef struct {
  uint8_t evt;
  uint8_t plen;
  uint8_t data[1];
} __attribute__((packed)) MeshHciEvent;

typedef struct {
  uint16_t ecode;
  uint8_t data[1];
} __attribute__((packed)) MeshAciEvent;

typedef struct {
  uint32_t session;
  uint16_t length;
  uint8_t data[BleMaxFrame];
} BlePacket;

typedef struct {
  FuriHalBleProfileBase base;
  MeshBle *owner;
  uint16_t service;
  BleGattCharacteristicInstance rx;
  BleGattCharacteristicInstance tx;
  GapSvcEventHandler *event_handler;
} MeshBleProfile;

struct MeshBle {
  Bt *bt;
  MeshBleProfile *profile;
  FuriMutex *profile_mutex;
  atomic_uint rx_handle;
  atomic_uint tx_handle;
  FuriEventFlag *events;
  FuriMessageQueue *rx;
  BleCommand command;
  void *context;
  atomic_bool connected;
  atomic_bool notify;
  atomic_uint session;
};

static const uint8_t nus_service_uuid[16] = {
    0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
    0x93, 0xf3, 0xa3, 0xb5, 0x01, 0x00, 0x40, 0x6e,
};
static const uint8_t nus_rx_uuid[16] = {
    0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
    0x93, 0xf3, 0xa3, 0xb5, 0x02, 0x00, 0x40, 0x6e,
};
static const uint8_t nus_tx_uuid[16] = {
    0x9e, 0xca, 0xdc, 0x24, 0x0e, 0xe5, 0xa9, 0xe0,
    0x93, 0xf3, 0xa3, 0xb5, 0x03, 0x00, 0x40, 0x6e,
};

static void mark_disconnected(MeshBle *b) {
  b->notify = false;
  if (atomic_exchange(&b->connected, false)) {
    ++b->session;
    furi_event_flag_set(b->events, BleReset);
  }
}

static bool tx_data_callback(const void *context, const uint8_t **data,
                             uint16_t *length) {
  if (!data) {
    *length = BleMaxFrame;
    return false;
  }
  const BlePacket *packet = context;
  *data = packet->data;
  *length = packet->length;
  return false;
}

static BleEventAckStatus ble_event(void *event, void *context) {
  MeshBle *b = context;
  MeshHciUart *uart = event;
  MeshHciEvent *pckt = (MeshHciEvent *)uart->data;
  // Track the physical link here, not via the BT status callback delivered
  // later on the GUI service thread. Core2 requires authentication for RX.
  if (pckt->evt == HCI_LE_META_EVT_CODE && pckt->plen >= 2 &&
      pckt->data[0] == HCI_LE_CONNECTION_COMPLETE_SUBEVT_CODE &&
      pckt->data[1] == 0) {
    b->connected = true;
    FURI_LOG_D("MeshBle", "Link connected");
  } else if (pckt->evt == HCI_DISCONNECTION_COMPLETE_EVT_CODE) {
    mark_disconnected(b);
    FURI_LOG_D("MeshBle", "Link disconnected");
  }
  if (pckt->evt != HCI_VENDOR_SPECIFIC_DEBUG_EVT_CODE || pckt->plen < 2)
    return BleEventNotAck;
  MeshAciEvent *aci = (MeshAciEvent *)pckt->data;
  if (aci->ecode == AciGapPairingComplete &&
      pckt->plen >= 2 + sizeof(aci_gap_pairing_complete_event_rp0)) {
    const aci_gap_pairing_complete_event_rp0 *pair =
        (const aci_gap_pairing_complete_event_rp0 *)aci->data;
    if (pair->Status)
      FURI_LOG_W("MeshBle", "Pairing status=%u reason=0x%02x", pair->Status,
                 pair->Reason);
    return BleEventNotAck;
  }
  if (aci->ecode != AciGattAttributeModified ||
      pckt->plen <
          2 + offsetof(aci_gatt_attribute_modified_event_rp0, Attr_Data))
    return BleEventNotAck;
  aci_gatt_attribute_modified_event_rp0 *mod =
      (aci_gatt_attribute_modified_event_rp0 *)aci->data;
  size_t length = mod->Attr_Data_Length;
  size_t available = pckt->plen - 2 -
                     offsetof(aci_gatt_attribute_modified_event_rp0, Attr_Data);
  if (mod->Attr_Handle == atomic_load(&b->rx_handle) + 1) {
    if (length && length <= BleMaxFrame && length <= available &&
        !mod->Offset) {
      FURI_LOG_D("MeshBle", "RX command %u (%u B)", mod->Attr_Data[0],
                 (unsigned)length);
      BlePacket packet = {.session = b->session, .length = length};
      memcpy(packet.data, mod->Attr_Data, length);
      if (furi_message_queue_put(b->rx, &packet, 0) == FuriStatusOk)
        furi_event_flag_set(b->events, BleInput);
    }
    return BleEventAckFlowEnable;
  }
  // Core2 owns the CCCD, including restoring a bonded client's subscription.
  if (mod->Attr_Handle == atomic_load(&b->tx_handle) + 2) {
    if (length == 2 && length <= available) {
      b->notify = (mod->Attr_Data[0] & 1) != 0;
      FURI_LOG_D("MeshBle", "Notifications %s",
                 b->notify ? "enabled" : "disabled");
    }
    return BleEventAckFlowEnable;
  }
  return BleEventNotAck;
}

static const FuriHalBleProfileTemplate ble_profile_template;

static FuriHalBleProfileBase *profile_start(FuriHalBleProfileParams params) {
  MeshBle *b = params;
  MeshBleProfile *p = malloc(sizeof(*p));
  memset(p, 0, sizeof(*p));
  p->base.config = &ble_profile_template;
  p->owner = b;

  Service_UUID_t service = {0};
  memcpy(service.Service_UUID_128, nus_service_uuid, sizeof(nus_service_uuid));
  if (!ble_gatt_service_add(UUID_TYPE_128, &service, PRIMARY_SERVICE, 8,
                            &p->service)) {
    free(p);
    return NULL;
  }

  BleGattCharacteristicParams rx = {0};
  rx.name = "RX";
  rx.data_prop_type = FlipperGattCharacteristicDataFixed;
  rx.data.fixed.length = BleMaxFrame;
  memcpy(rx.uuid.Char_UUID_128, nus_rx_uuid, sizeof(nus_rx_uuid));
  rx.uuid_type = UUID_TYPE_128;
  rx.char_properties = CHAR_PROP_WRITE | CHAR_PROP_WRITE_WITHOUT_RESP;
  rx.security_permissions = ATTR_PERMISSION_AUTHEN_WRITE;
  rx.gatt_evt_mask = GATT_NOTIFY_ATTRIBUTE_WRITE;
  rx.is_variable = CHAR_VALUE_LEN_VARIABLE;
  ble_gatt_characteristic_init(p->service, &rx, &p->rx);

  BleGattCharacteristicParams tx = {0};
  tx.name = "TX";
  tx.data_prop_type = FlipperGattCharacteristicDataCallback;
  tx.data.callback.fn = tx_data_callback;
  tx.data.callback.context = NULL;
  memcpy(tx.uuid.Char_UUID_128, nus_tx_uuid, sizeof(nus_tx_uuid));
  tx.uuid_type = UUID_TYPE_128;
  tx.char_properties = CHAR_PROP_READ | CHAR_PROP_NOTIFY;
  // Require authentication for both value and CCCD writes. iOS otherwise
  // subscribes before pairing, and that subscription is not usable after
  // the link becomes authenticated.
  tx.security_permissions =
      ATTR_PERMISSION_AUTHEN_READ | ATTR_PERMISSION_AUTHEN_WRITE;
  tx.gatt_evt_mask = GATT_NOTIFY_ATTRIBUTE_WRITE;
  tx.is_variable = CHAR_VALUE_LEN_VARIABLE;
  ble_gatt_characteristic_init(p->service, &tx, &p->tx);

  atomic_store(&b->rx_handle, p->rx.handle);
  atomic_store(&b->tx_handle, p->tx.handle);
  p->event_handler = ble_event_dispatcher_register_svc_handler(ble_event, b);
  furi_check(furi_mutex_acquire(b->profile_mutex, FuriWaitForever) == FuriStatusOk);
  b->profile = p;
  furi_check(furi_mutex_release(b->profile_mutex) == FuriStatusOk);
  return &p->base;
}

static void profile_stop(FuriHalBleProfileBase *profile) {
  MeshBleProfile *p = (MeshBleProfile *)profile;
  if (!p)
    return;
  MeshBle *b = p->owner;
  furi_check(furi_mutex_acquire(b->profile_mutex, FuriWaitForever) == FuriStatusOk);
  if (b->profile == p)
    b->profile = NULL;
  furi_check(furi_mutex_release(b->profile_mutex) == FuriStatusOk);
  if (p->event_handler)
    ble_event_dispatcher_unregister_svc_handler(p->event_handler);
  ble_gatt_characteristic_delete(p->service, &p->tx);
  ble_gatt_characteristic_delete(p->service, &p->rx);
  ble_gatt_service_delete(p->service);
  free(p);
}

static void profile_get_config(GapConfig *config,
                               FuriHalBleProfileParams params) {
  (void)params;
  memset(config, 0, sizeof(*config));
  config->adv_service.UUID_Type = UUID_TYPE_128;
  memcpy(config->adv_service.Service_UUID_128, nus_service_uuid,
         sizeof(nus_service_uuid));
  config->bonding_mode = true;
  config->pairing_method = GapPairingPinCodeShow;
  config->conn_param.conn_int_min = 12;
  config->conn_param.conn_int_max = 36;
  config->conn_param.slave_latency = 0;
  config->conn_param.supervisor_timeout = 400;
  memcpy(config->mac_address, furi_hal_version_get_ble_mac(),
         sizeof(config->mac_address));
  // Separate the companion's bond and GATT cache from the default Flipper
  // profile. The public address is still derived from this device.
  config->mac_address[0] ^= 0x80;

  // Leave room in the legacy advertising packet for flags, TX power and NUS.
  // This hardware-derived label is independent of the MeshCore node name.
  config->adv_name[0] = AD_TYPE_COMPLETE_LOCAL_NAME;
  memcpy(config->adv_name + 1, "MC-", 3);
  const char *name = furi_hal_version_get_name_ptr();
  strlcpy(config->adv_name + 4, name ? name : "FZ", 3);
}

static const FuriHalBleProfileTemplate ble_profile_template = {
    .start = profile_start,
    .stop = profile_stop,
    .get_gap_config = profile_get_config,
};

MeshBle *ble_alloc(void) {
  MeshBle *b = malloc(sizeof(*b));
  memset(b, 0, sizeof(*b));
  b->profile_mutex = furi_mutex_alloc(FuriMutexTypeNormal);
  atomic_init(&b->rx_handle, 0);
  atomic_init(&b->tx_handle, 0);
  atomic_init(&b->connected, false);
  atomic_init(&b->notify, false);
  atomic_init(&b->session, 1);
  return b;
}

bool ble_start(MeshBle *b, FuriEventFlag *events, BleCommand command,
               void *context) {
  if (!b || b->bt)
    return false;
  b->events = events;
  b->command = command;
  b->context = context;
  b->connected = false;
  b->notify = false;
  b->session = 1;
  if (!furi_hal_bt_is_gatt_gap_supported())
    return false;
  b->rx = furi_message_queue_alloc(BleSlots, sizeof(BlePacket));
  if (!b->rx)
    return false;
  b->bt = furi_record_open(RECORD_BT);
  if (!b->bt) {
    furi_message_queue_free(b->rx);
    b->rx = NULL;
    return false;
  }
  bt_disconnect(b->bt);
  furi_delay_ms(200); // Let Core2 flush bonds before switching key stores.
  bt_keys_storage_set_storage_path(b->bt, TRAFFIC_DIR "/ble.keys");
  if (!bt_profile_start(b->bt, &ble_profile_template, b)) {
    ble_stop(b);
    return false;
  }
  furi_hal_bt_start_advertising();
  return true;
}

void ble_stop(MeshBle *b) {
  if (!b)
    return;
  if (b->bt) {
    bt_disconnect(b->bt);
    furi_delay_ms(200);
    bt_keys_storage_set_default_path(b->bt);
    furi_check(bt_profile_restore_default(b->bt));
    furi_record_close(RECORD_BT);
    b->bt = NULL;
  }
  if (b->rx) {
    furi_message_queue_free(b->rx);
    b->rx = NULL;
  }
  b->connected = false;
  b->notify = false;
}

void ble_poll(MeshBle *b, uint32_t flags) {
  if (!b || !b->rx)
    return;
  (void)flags;
  // Bound the work per wake so sustained BLE writes cannot starve USB or RF.
  for (unsigned i = 0; i < BleSlots; ++i) {
    BlePacket packet;
    if (furi_message_queue_get(b->rx, &packet, 0) != FuriStatusOk)
      break;
    if (packet.session == b->session && b->connected)
      b->command(b->context, packet.data, packet.length);
  }
  if (furi_message_queue_get_count(b->rx))
    furi_event_flag_set(b->events, BleInput);
}

bool ble_send(MeshBle *b, const uint8_t *data, size_t length) {
  if (!length || length > BleMaxFrame)
    return false;
  BlePacket packet = {.length = length};
  memcpy(packet.data, data, length);
  furi_check(furi_mutex_acquire(b->profile_mutex, FuriWaitForever) == FuriStatusOk);
  bool ok = false;
  if (b->profile && b->connected) {
    // The SDK consumes the callback data synchronously during this call.
    // ble_gatt_characteristic_update returns true on failure.
    ok = !ble_gatt_characteristic_update(b->profile->service,
                                         &b->profile->tx, &packet);
  }
  furi_check(furi_mutex_release(b->profile_mutex) == FuriStatusOk);
  FURI_LOG_D("MeshBle", "TX reply %u (%u B) connected=%d notify=%d: %s",
             data[0], (unsigned)length, (int)b->connected, (int)b->notify,
             ok ? "queued" : "controller rejected");
  return ok;
}

bool ble_is_connected(const MeshBle *b) { return b && b->connected; }
uint32_t ble_session(const MeshBle *b) { return b ? b->session : 0; }

void ble_free(MeshBle *b) {
  if (!b)
    return;
  ble_stop(b);
  furi_mutex_free(b->profile_mutex);
  free(b);
}
