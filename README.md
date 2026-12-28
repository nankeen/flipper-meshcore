# Flipper-MeshCore

A MeshCore companion for the Flipper Zero using its stock CC1101 radio, with USB-C and BLE transports.

## ⚠️ Experimental transmit warning

**Transmit is experimental.** The stock CC1101 is not a native LoRa transceiver. The transmit path synthesizes an approximate LoRa waveform and its spectral/regulatory behaviour has not been characterised.

**Only transmit in a shielded RF test environment**, under appropriate authorization. Do not connect an external antenna or transmit over the air in a normal environment. TX is off by default and you need to explicitly enable it on-device.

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

- Inspired and builds on https://github.com/PaulTimmins/Flipper-LoRa-Detect
