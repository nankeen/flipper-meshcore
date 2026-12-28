# Flipper-MeshCore

A MeshCore companion for the Flipper Zero using its stock CC1101 radio, with USB-C and BLE transports.

## ⚠️ Experimental transmit warning

**Transmit is experimental.** The stock CC1101 is not a native LoRa transceiver. The transmit path synthesizes an approximate LoRa waveform and its spectral/regulatory behaviour has not been characterised.

**Only transmit in a shielded RF test environment**, under appropriate authorization. Do not connect an external antenna or transmit over the air in a normal environment. TX is off by default and you need to explicitly enable it on-device.

The phone app can request nominal CC1101 power from −30 to +12 dBm; requests
between supported PA levels round down. The device starts at its saved setting
(or 0 dBm by default), and changing power turns TX off. These nominal values use
TI's 868 MHz reference matching network: actual sideband power, EIRP and
emissions are unmeasured. The firmware's region frequency and power limits
still apply; they do not establish regulatory compliance.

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
- RX and experimental TX support 869.618 MHz, 62.5 kHz, CR4/5 through CR4/8
  with SF7 or SF8. Select the coding rate and spreading factor in the connected
  MeshCore app's radio settings. Changing either turns TX off; the Flipper's
  region settings still apply.
- 40 channel slots, including `Public` (slot 0) and `#test` (slot 1).
- 100-contact file-backed index stored on SD. Unsolicited new-contact discovery
  is limited to eight adverts per minute; known-contact updates and manual imports
  are not limited.
- 24-message persistent offline inbox.
- Upstream MeshCore routing engine for adverts, channel messages, direct messages,
  path discovery, and acknowledgements. Learned routes are saved with contacts
  and reported to the connected app. Reset a contact's path in the MeshCore app
  to send by flood again.
- No repeater forwarding and no native LoRa transmit backend.

## Credits

- Inspired by and builds on https://github.com/PaulTimmins/Flipper-LoRa-Detect
