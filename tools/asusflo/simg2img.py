#!/usr/bin/env python3
"""Expand an Android sparse image.  usage: simg2img.py SPARSE OUT"""
import struct
import sys

f = open(sys.argv[1], 'rb')
magic, major, minor, fhs, chs, blksz, blocks, chunks, _ = struct.unpack(
    '<IHHHHIIII', f.read(28))
assert magic == 0xed26ff3a, 'not a sparse image'
f.seek(fhs)
out = open(sys.argv[2], 'wb')
for _ in range(chunks):
    ctype, _, cblocks, total = struct.unpack('<HHII', f.read(12))
    f.seek(chs - 12, 1)
    n = cblocks * blksz
    if ctype == 0xcac1:
        while n:
            d = f.read(min(n, 1 << 20))
            out.write(d)
            n -= len(d)
    elif ctype == 0xcac2:
        fill = f.read(4)
        out.write(fill * (n // 4))
    elif ctype == 0xcac3:
        out.seek(n, 1)
    elif ctype == 0xcac4:
        f.read(4)
    else:
        sys.exit('bad chunk 0x%x' % ctype)
out.truncate(blocks * blksz)
