"""Offline TX test: actual high/low runs -> upper sideband -> SF8 -> #test.

Based on Paul Timmins' MIT Flipper-LoRa-Detect tests/check_transmit.py.
No RF device or C receiver involved.
"""
import binascii
import hashlib
import hmac
from pathlib import Path
import subprocess

import numpy as np

from vectors import symbols


BW = 62500
CHIPS = 256
PERIOD = CHIPS / BW


def upper_sideband(pulses, length):
    runs = np.fromstring(pulses, dtype=np.int64, sep=' ')
    durations = np.abs(runs)
    assert np.all(runs[1:] * runs[:-1] < 0), 'non-alternating runs'
    blocks = (2 * length + 3 + 7) // 8
    assert durations.sum() == (36 + 8 * (1 + blocks)) * 4096 + 1024, 'incorrect airtime'
    assert durations.min() >= 2 and not np.any(durations % 2), 'invalid timer pulse'
    # Half-cycles at 10..72.5 kHz, rounded to a 2 us grid. The frame can
    # begin and end partway through a half-cycle.
    assert durations[1:-1].min() >= 6 and durations.max() <= 50
    print(f'TX: {length} bytes, {len(runs)} runs, {durations.sum()} us, shortest {durations.min()} us')

    # The OOK envelope has conjugate sidebands. Isolate the positive one
    # before sampling the complex signal once per chip (eight timer ticks).
    samples = np.repeat(np.sign(runs), durations // 2)
    spectrum = np.fft.rfft(samples)
    freq = np.fft.rfftfreq(len(samples), 2e-6)
    spectrum[(freq < 8000) | (freq > 74500)] = 0
    return np.fft.ifft(spectrum, n=len(samples))[::8]


def dechirp(iq, down=False):
    t = np.arange(iq.shape[-1]) / BW
    start, slope = (72500, -BW) if down else (10000, BW)
    reference = np.exp(-2j * np.pi * (start * t + slope * t**2 / (2 * PERIOD)))
    bins = np.abs(np.fft.fft(iq * reference))
    assert np.all(bins.max(axis=-1) > 0.75 * np.abs(iq).sum(axis=-1)), 'weak chirp'
    return bins.argmax(axis=-1)


def decode_block(shifts, width):
    # Recover systematic data bits. The full eight columns, including every
    # parity bit, are checked below against the independent Python encoder.
    values = ((shifts - 1) % CHIPS) >> (8 - width)
    gray = values ^ (values >> 1)
    return [sum(((int(gray[i]) >> ((row - i) % width)) & 1) << i for i in range(4))
            for row in range(width)]


def decode(iq, length):
    pre, down, quarter, data = np.split(iq, [34 * CHIPS, 36 * CHIPS, 36 * CHIPS + CHIPS // 4])
    assert dechirp(pre.reshape(-1, CHIPS)).tolist() == [0] * 32 + [8, 16]
    assert dechirp(down.reshape(-1, CHIPS), down=True).tolist() == [0, 0]
    assert dechirp(quarter, down=True) == 0
    shifts = dechirp(data.reshape(-1, CHIPS))
    header = decode_block(shifts[:8], 6)
    assert header[:3] == [length >> 4, length & 15, 9], header  # CR4/8, CRC enabled
    nibbles = header[5:]
    for row in shifts[8:].reshape(-1, 8):
        nibbles.extend(decode_block(row, 8))
    raw = bytes(lo | (hi << 4) for lo, hi in zip(nibbles[::2], nibbles[1::2]))
    white = 255
    packet = bytearray()
    for byte in raw[:length]:
        packet.append(byte ^ white)
        white = ((white << 1) & 255) | ((white & 0xb8).bit_count() & 1)
    crc = binascii.crc_hqx(packet[:-2], 0) ^ int.from_bytes(packet[-2:], 'big')
    assert raw[length:length + 2] == crc.to_bytes(2, 'little'), 'bad LoRa CRC'
    assert shifts.tolist() == list(symbols(packet, 8, 8)), 'header, FEC or padding mismatch'
    return packet


host = Path(__file__).resolve().parents[1] / 'build' / 'tx_host'
carrier, channel, *frames = subprocess.check_output([host], text=True).splitlines()
assert int(carrier) + 10000 + BW // 2 == 869618000
packet = decode(upper_sideband(channel, 21), 21)
key = hashlib.sha256(b'#test').digest()[:16]
assert packet[:2] == b'\x16\x00' and packet[2] == hashlib.sha256(key).digest()[0]
assert packet[3:5] == hmac.digest(key, packet[5:], 'sha256')[:2]
# OpenSSL AES-128-ECB, no padding: LE32(0x67452301) + NUL + 'FZ: Test' + 3 NULs.
assert packet[5:] == bytes.fromhex('d69ecdee78b8018e0eeabc8d231fea74')
print('TX: private sync, SF8 CR4/8, exact 21-byte zero-hop #test message, PHY CRC and MAC OK')

for length, pulses in zip((1, 2, 3, 4, 37, 53, 117, 255), frames, strict=True):
    packet = decode(upper_sideband(pulses, length), length)
    assert packet == bytes((73 * i + 37) % 256 for i in range(length))
print('TX: variable lengths, explicit headers, payloads, PHY CRC, FEC and padding OK')
