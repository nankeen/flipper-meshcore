# Flipper-MeshCore

A MeshCore companion for the Flipper Zero using its stock CC1101 radio, with USB-C and BLE transports.

## ⚠️ Experimental transmit warning

**Transmit is experimental.** The stock CC1101 is not a native LoRa transceiver. The transmit path synthesizes an approximate LoRa waveform and its spectral/regulatory behaviour has not been characterised.

**Only transmit in a shielded RF test environment**, under appropriate authorization. Do not connect an external antenna or transmit over the air in a normal environment. TX is off by default and you need to explicitly enable it on-device.

## Installation

1. Install [uFBT](https://github.com/flipperdevices/flipperzero-ufbt) and connect
   the Flipper Zero over USB.
2. From the repository root, build the application:

   ```sh
   make firmware
   ```

   The resulting file is `app/dist/meshcore_companion.fap`.
3. Copy the FAP to `/ext/apps/Sub-GHz/meshcore_companion.fap` on the Flipper
   SD card using qFlipper or another Flipper file manager.
4. On the Flipper, open **Apps → Sub-GHz → MeshCore Companion**.

### Upgrading from MeshCore RX

Before starting the renamed application, move
`/ext/apps_data/meshcore_rx` to `/ext/apps_data/meshcore_companion` on the
Flipper SD card. This preserves the existing identity, contacts and inbox.
Starting with an empty data directory creates a new identity. After migrating,
remove the old `meshcore_rx.fap` from `/ext/apps/Sub-GHz/` to avoid a duplicate
app entry.

## Current scope

- MeshCore companion over USB-C serial and BLE Nordic UART Service.
- RX defaults to the UK/EU narrow profile (869.618 MHz, SF8, 62.5 kHz); US SF7 receive is also supported.
- 40 channel slots, including `Public` (slot 0) and `#test` (slot 1).
- 100-contact file-backed index stored on SD. Unsolicited new-contact discovery
  is limited to eight adverts per minute; known-contact updates and manual imports
  are not limited.
- 24-message persistent offline inbox.
- Upstream MeshCore routing engine for adverts, channel messages, direct messages, path discovery, and acknowledgements.
- No repeater forwarding and no native LoRa transmit backend.

## Credits

- Inspired by and builds on https://github.com/PaulTimmins/Flipper-LoRa-Detect
