"""Offline TX test: actual high/low runs -> upper sideband -> SF7/SF8 -> #test.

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
PROFILES = ((8, 869618000), (7, 869618000))
RATES = range(5, 9)


def upper_sideband(pulses, length, sf, cr, airtime_us):
    runs = np.fromstring(pulses, dtype=np.int64, sep=' ')
    durations = np.abs(runs)
    assert np.all(runs[1:] * runs[:-1] < 0), 'non-alternating runs'
    # Two nibbles per byte (including the PHY CRC). SF8 carries one of
    # these in the explicit header; SF7 fits only the header itself.
    payload_nibbles = 2 * (length + 2) - (sf - 7)
    blocks = (payload_nibbles + sf - 1) // sf
    symbol_us = ((1 << sf) * 1000000) // BW
    elapsed = durations.sum()
    assert elapsed == (36 + 8 + cr * blocks) * symbol_us + symbol_us // 4, 'incorrect airtime'
    assert elapsed == airtime_us, 'waveform and radio airtime estimate disagree'
    assert durations.min() >= 2 and not np.any(durations % 2), 'invalid timer pulse'
    # Half-cycles at 10..72.5 kHz, rounded to a 2 us grid. The frame can
    # begin and end partway through a half-cycle.
    assert durations[1:-1].min() >= 6 and durations.max() <= 50
    print(f'TX SF{sf} CR4/{cr}: {length} bytes, {len(runs)} runs, {elapsed} us, shortest {durations.min()} us')

    # The OOK envelope has conjugate sidebands. Isolate the positive one
    # before sampling the complex signal once per chip (eight timer ticks).
    samples = np.repeat(np.sign(runs), durations // 2)
    spectrum = np.fft.rfft(samples)
    freq = np.fft.rfftfreq(len(samples), 2e-6)
    spectrum[(freq < 8000) | (freq > 74500)] = 0
    return np.fft.ifft(spectrum, n=len(samples))[::8]


def dechirp(iq, chips, down=False):
    t = np.arange(iq.shape[-1]) / BW
    period = chips / BW
    start, slope = (72500, -BW) if down else (10000, BW)
    reference = np.exp(-2j * np.pi * (start * t + slope * t**2 / (2 * period)))
    bins = np.abs(np.fft.fft(iq * reference))
    assert np.all(bins.max(axis=-1) > 0.75 * np.abs(iq).sum(axis=-1)), 'weak chirp'
    return bins.argmax(axis=-1)


def decode_block(shifts, width, sf):
    # Recover systematic data bits. All transmitted columns, including parity,
    # are checked below against the independent Python encoder.
    values = ((shifts - 1) % (1 << sf)) >> (sf - width)
    gray = values ^ (values >> 1)
    return [sum(((int(gray[i]) >> ((row - i) % width)) & 1) << i for i in range(4))
            for row in range(width)]


def decode(iq, length, sf, cr):
    chips = 1 << sf
    pre, down, quarter, data = np.split(iq, [34 * chips, 36 * chips, 36 * chips + chips // 4])
    assert dechirp(pre.reshape(-1, chips), chips).tolist() == [0] * 32 + [8, 16]
    assert dechirp(down.reshape(-1, chips), chips, down=True).tolist() == [0, 0]
    assert dechirp(quarter, chips, down=True) == 0
    shifts = dechirp(data.reshape(-1, chips), chips)
    header = decode_block(shifts[:8], sf - 2, sf)
    assert header[:3] == [length >> 4, length & 15, 2 * (cr - 4) + 1], header
    nibbles = header[5:]
    for row in shifts[8:].reshape(-1, cr):
        nibbles.extend(decode_block(row, sf, sf))
    raw = bytes(lo | (hi << 4) for lo, hi in zip(nibbles[::2], nibbles[1::2]))
    white = 255
    packet = bytearray()
    for byte in raw[:length]:
        packet.append(byte ^ white)
        white = ((white << 1) & 255) | ((white & 0xb8).bit_count() & 1)
    crc = binascii.crc_hqx(packet[:-2], 0) ^ int.from_bytes(packet[-2:], 'big')
    assert raw[length:length + 2] == crc.to_bytes(2, 'little'), 'bad LoRa CRC'
    assert shifts.tolist() == list(symbols(packet, sf, cr)), 'header, FEC or padding mismatch'
    return packet


def decode_frame(lines, length, sf, cr):
    airtime_us = int(next(lines))
    return decode(upper_sideband(next(lines), length, sf, cr, airtime_us), length, sf, cr)


host = Path(__file__).resolve().parents[1] / 'build' / 'tx_host'
key = hashlib.sha256(b'#test').digest()[:16]
key_hash = hashlib.sha256(key).digest()[0]
expected = bytes((73 * i + 37) % 256 for i in range(255))
with subprocess.Popen([host], stdout=subprocess.PIPE, text=True) as proc:
    for sf, frequency in PROFILES:
        center, carrier = map(int, next(proc.stdout).split())
        assert center == frequency == carrier + 10000 + BW // 2, f'SF{sf} frequency mismatch'
    for sf, _ in PROFILES:
        for cr in RATES:
            packet = decode_frame(proc.stdout, 21, sf, cr)
            assert packet[:3] == bytes((0x16, 0, key_hash))
            assert packet[3:5] == hmac.digest(key, packet[5:], 'sha256')[:2]
            # OpenSSL AES-128-ECB, no padding: LE32(0x67452301) + NUL + 'FZ: Test' + 3 NULs.
            assert packet[5:] == bytes.fromhex('d69ecdee78b8018e0eeabc8d231fea74')
            print(f'TX SF{sf} CR4/{cr}: exact 21-byte zero-hop #test message, PHY CRC and MAC OK')
    for length in (1, 2, 3, 4, 5, 6, 7, 37, 53, 117, 255):
        for sf, _ in PROFILES:
            for cr in RATES:
                packet = decode_frame(proc.stdout, length, sf, cr)
                assert packet == expected[:length], f'SF{sf} CR4/{cr} {length}-byte payload mismatch'
    assert not proc.stdout.readline(), 'unexpected extra TX frame'
    assert proc.wait() == 0, 'TX host failed'
print('TX: variable lengths, explicit headers, payloads, PHY CRC, FEC and padding OK')
