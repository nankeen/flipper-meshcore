import itertools
import random
import subprocess
import sys
from vectors import BENCH_DATA, packet


def replay(sf, pulses):
    raw = 'Filetype: Flipper SubGhz RAW File\nRAW_Data: ' + ' '.join(map(str, pulses)) + '\n'
    result = subprocess.run([sys.argv[1], str(sf)], input=raw, text=True, capture_output=True)
    if result.returncode:
        raise RuntimeError(result.stderr)
    return result.stdout.splitlines()


rng = random.Random(42)
for sf in (7, 8):
    frames, expected = [], []
    for cr, size in itertools.product(range(5, 9), (2, 6, 21, 37, 53, 110, 255)):
        data = rng.randbytes(size)
        frames.extend(packet(data, sf, cr, ppm=120 if size % 2 else -170, jitter=2, wander=64))
        expected.append(f'SF{sf} CR4/{cr} {data.hex()}')
    got = replay(sf, frames)
    assert got == expected, (sf, [(i, a[:28], b[:28]) for i,(a,b) in enumerate(itertools.zip_longest(got, expected, fillvalue='missing')) if a != b][:5])
    print(f'SF{sf}: {len(got)} consecutive exact packets, CR4/5 through 4/8, drift, jitter and threshold movement')
    valid = list(packet(BENCH_DATA, sf, jitter=1, ppm=-60, wander=32))
    ok = [f'SF{sf} CR4/8 {BENCH_DATA.hex()}']
    assert replay(sf, packet(BENCH_DATA, sf, corrupt=True)) == ok
    assert replay(sf, packet(BENCH_DATA, sf, bad_header=True)) == ['bad header']
    assert replay(sf, packet(BENCH_DATA, sf, bad_crc=True)) == ['bad crc']
    assert replay(sf, packet(BENCH_DATA, sf, sync=(16, 88))) == []
    assert replay(sf, valid[:len(valid)//2]) == []
    assert replay(sf, valid[:128] + [0] + valid[128:] + valid) == ok
    assert replay(sf, valid[:128] + [-1000000] + valid) == ok
    assert replay(sf, [2048, -2048] * 100 + [0] + valid) == ok
    print(f'SF{sf}: FEC correction, header/CRC rejection, wrong sync, truncation and resynchronisation passed')
