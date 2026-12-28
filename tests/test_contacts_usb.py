#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Opt-in integration test; requires pyserial and a running USB companion.

The test creates two fixture contacts and deletes them on success. It refuses to
modify either key if it already exists. A manual app restart is required midway;
no radio transmission is requested. Do not run against irreplaceable data.
"""
import argparse
import struct
import sys

import serial

# RFC 8032 test vectors: the first key has a real, independently signed advert.
ADVERT = bytes.fromhex(
    "1200d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a"
    "00f153650ff7facd243706e4a5cbb2774a741c757337b7aa8453b9d8649000e80e"
    "c809d431bb86fa5d89fc29bf740f0cdfa2a891c45254110961fe6f7b6bf2e50f7c"
    "4a028148696c6c746f70"
)
SIGNED_KEY = ADVERT[2:34]
PHONE_KEY = bytes.fromhex(
    "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c"
)


class Companion:
    def __init__(self, port):
        self.serial = serial.Serial(port, baudrate=115200, timeout=5, write_timeout=5)

    def close(self):
        self.serial.close()

    def read_exact(self, size):
        data = self.serial.read(size)
        if len(data) != size:
            raise RuntimeError("timed out reading companion response")
        return data

    def request(self, payload, pushes=None):
        self.serial.write(b"<" + struct.pack("<H", len(payload)) + payload)
        while True:
            if self.read_exact(1) != b">":
                raise RuntimeError("invalid companion frame marker")
            size = struct.unpack("<H", self.read_exact(2))[0]
            if not 0 < size <= 176:
                raise RuntimeError("invalid companion frame size")
            response = self.read_exact(size)
            if response[0] < 0x80:  # unsolicited notifications may interleave
                return response
            if pushes is not None:
                pushes.append(response)


def expect(actual, expected):
    if actual != expected:
        raise AssertionError(f"expected {expected.hex()}, got {actual.hex()}")


def contact(key, name, flags, path):
    frame = bytearray(148)
    frame[0] = 9
    frame[1:33] = key
    frame[33] = 1
    frame[34] = flags
    frame[35] = len(path)
    frame[36:36 + len(path)] = path
    frame[100:100 + len(name)] = name
    struct.pack_into("<Iii", frame, 132, 1700000100, 1234567, -2345678)
    return bytes(frame)


def get(device, key):
    return device.request(bytes([30]) + key)


def verify_contact(device, wanted):
    actual = get(device, wanted[1:33])
    if len(actual) != 148 or actual[0] != 3:
        raise AssertionError(f"bad contact response: {actual.hex()}")
    if actual[1:144] != wanted[1:144]:
        raise AssertionError("contact fields did not roundtrip")
    if struct.unpack_from("<I", actual, 144)[0] == 0:
        raise AssertionError("contact modification time is zero")
    return actual


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", help="USB companion serial port")
    args = parser.parse_args()
    device = Companion(args.port)
    created = []
    try:
        assert device.request(b"\x01" + bytes(7))[0] == 5
        for key in (SIGNED_KEY, PHONE_KEY):
            expect(get(device, key), bytes([1, 2]))  # NotFound
        created.append(SIGNED_KEY)
        expect(device.request(bytes([18]) + ADVERT), b"\x00")
        expect(device.request(bytes([17]) + SIGNED_KEY), bytes([11]) + ADVERT)

        phone = contact(PHONE_KEY, b"USB test", 0, b"\x21\x42")
        created.append(PHONE_KEY)
        expect(device.request(phone[:144]), b"\x00")  # 144-byte form
        verify_contact(device, phone)
        expect(device.request(bytes([17]) + PHONE_KEY), bytes([1, 2]))
        updated = contact(PHONE_KEY, b"USB updated", 1, b"\x34")
        expect(device.request(updated), b"\x00")
        before = verify_contact(device, updated)
        malformed = bytearray(updated)
        malformed[35] = 0xc0  # unsupported path-hash mode
        expect(device.request(malformed), bytes([1, 6]))  # Illegal
        verify_contact(device, updated)
        expect(device.request(updated[:100]), bytes([1, 6]))

        signed_update = contact(SIGNED_KEY, b"Signed updated", 0, b"")
        expect(device.request(signed_update), b"\x00")
        verify_contact(device, signed_update)
        expect(device.request(bytes([17]) + SIGNED_KEY), bytes([11]) + ADVERT)
        pushes = []
        expect(device.request(bytes([13]) + SIGNED_KEY, pushes), b"\x00")
        assert bytes([0x81]) + SIGNED_KEY in pushes
        reset = bytearray(signed_update)
        reset[35] = 0xff
        verify_contact(device, reset)

        device.close()
        device = None
        input("Restart the companion app without deleting its data, then press Enter: ")
        device = Companion(args.port)
        after = verify_contact(device, updated)
        expect(after, before)
        expect(device.request(bytes([17]) + PHONE_KEY), bytes([1, 2]))
        verify_contact(device, reset)
        expect(device.request(bytes([17]) + SIGNED_KEY), bytes([11]) + ADVERT)
        for key in reversed(created):
            expect(device.request(bytes([15]) + key), b"\x00")
            expect(get(device, key), bytes([1, 2]))
        created.clear()
        print("USB contact integration passed")
    finally:
        if device is not None:
            device.close()
        if created:
            print("Test contacts may remain; remove only these keys: " +
                  ", ".join(key.hex() for key in created), file=sys.stderr)


if __name__ == "__main__":
    main()
