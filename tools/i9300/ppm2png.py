#!/usr/bin/env python3
"""Convert a binary PPM (P6) to PNG, optionally downscaled by an integer.
usage: ppm2png.py in.ppm out.png [scale]"""
import struct, sys, zlib
data = open(sys.argv[1], 'rb').read()
parts = data.split(b'\n', 3)
assert parts[0] == b'P6'
w, h = map(int, parts[1].split())
pix = parts[3]
k = int(sys.argv[3]) if len(sys.argv) > 3 else 1
rows = []
for y in range(0, h, k):
    row = pix[y * w * 3:(y + 1) * w * 3]
    if k > 1:
        row = b''.join(row[x * 3:x * 3 + 3] for x in range(0, w, k))
    rows.append(b'\0' + row)
def chunk(t, d):
    return struct.pack('>I', len(d)) + t + d + struct.pack('>I', zlib.crc32(t + d))
png = b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', (w + k - 1) // k, (h + k - 1) // k, 8, 2, 0, 0, 0))
png += chunk(b'IDAT', zlib.compress(b''.join(rows), 9)) + chunk(b'IEND', b'')
open(sys.argv[2], 'wb').write(png)
