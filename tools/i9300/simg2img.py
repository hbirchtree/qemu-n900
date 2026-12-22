#!/usr/bin/env python3
"""Convert an Android sparse image to a raw image (like simg2img).
usage: simg2img.py SPARSE.img RAW.img

The output is written sparsely: "don't care" chunks and zero fills become
holes.  Images that are not sparse are copied as they are.
"""
import shutil
import struct
import sys

MAGIC = 0xed26ff3a
RAW, FILL, DONT_CARE, CRC = 0xCAC1, 0xCAC2, 0xCAC3, 0xCAC4

src, dst = sys.argv[1], sys.argv[2]
with open(src, 'rb') as f:
    hdr = f.read(28)
    magic, major, minor, fhdr, chdr, blksz, nblk, nchunk, _ = \
        struct.unpack('<IHHHHIIII', hdr)
    if magic != MAGIC:
        f.close()
        shutil.copyfile(src, dst)
        print('not sparse, copied')
        sys.exit(0)
    f.seek(fhdr)
    with open(dst, 'wb') as out:
        out.truncate(nblk * blksz)
        pos = 0
        for _ in range(nchunk):
            ctype, _, csz, total = struct.unpack('<HHII', f.read(chdr))
            data_len = total - chdr
            if ctype == RAW:
                out.seek(pos * blksz)
                left = data_len
                while left:
                    buf = f.read(min(left, 1 << 20))
                    out.write(buf)
                    left -= len(buf)
            elif ctype == FILL:
                val = f.read(4)
                if val != b'\0\0\0\0':
                    out.seek(pos * blksz)
                    block = val * (blksz // 4)
                    for _ in range(csz):
                        out.write(block)
            elif ctype == DONT_CARE:
                pass
            elif ctype == CRC:
                f.read(data_len)
            else:
                sys.exit('unknown chunk type %#x' % ctype)
            pos += csz
print('%d blocks of %d bytes' % (nblk, blksz))
