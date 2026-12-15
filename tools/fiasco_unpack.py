#!/usr/bin/env python3
"""Unpack Nokia FIASCO firmware images (N900 and friends).

The input is only ever opened for reading.

Layout: 0xb4, be32 header length, be32 block count, blocks {u8 id, u8 len, data},
then images. Each image is 'T', u8 (subheader count + 1), 5 fixed bytes,
be16 xor checksum, char[12] type, be32 size, be32 address,
subheaders {u8 id, u8 len, data}, u8 header checksum, data.
"""
import argparse
import os
import re
import struct
import sys

SUBHEADER_VERSION = 0x31


def xor16(path_or_data):
    data = path_or_data
    if len(data) % 2:
        data += b"\0"
    acc = 0
    for (word,) in struct.iter_unpack("<Q", data[: len(data) // 8 * 8]):
        acc ^= word
    acc = (acc ^ (acc >> 16) ^ (acc >> 32) ^ (acc >> 48)) & 0xFFFF
    for (word,) in struct.iter_unpack("<H", data[len(data) // 8 * 8:]):
        acc ^= word
    return acc


def read_exact(f, n):
    data = f.read(n)
    if len(data) != n:
        raise ValueError(f"truncated image: wanted {n} bytes, got {len(data)}")
    return data


def images(f):
    if read_exact(f, 1) != b"\xb4":
        raise ValueError("not a FIASCO image (bad magic)")
    (hdr_len,) = struct.unpack(">I", read_exact(f, 4))
    f.seek(5 + hdr_len)
    while True:
        tag = f.read(1)
        if tag != b"T":
            return
        count = read_exact(f, 1)[0]
        read_exact(f, 5)
        (checksum,) = struct.unpack(">H", read_exact(f, 2))
        kind = read_exact(f, 12).split(b"\0")[0].decode("ascii", "replace")
        size, _addr = struct.unpack(">II", read_exact(f, 8))
        version = ""
        for _ in range(count - 1):
            sub_id, sub_len = read_exact(f, 2)
            sub = read_exact(f, sub_len)
            if sub_id == SUBHEADER_VERSION:
                version = sub.split(b"\0")[0].decode("ascii", "replace")
        read_exact(f, 1)
        yield kind, version, checksum, read_exact(f, size)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("image")
    ap.add_argument("outdir", nargs="?", help="omit to only list contents")
    args = ap.parse_args()

    if args.outdir:
        os.makedirs(args.outdir, exist_ok=True)
    bad = 0
    with open(args.image, "rb") as f:
        for i, (kind, version, checksum, data) in enumerate(images(f)):
            ok = xor16(data) in (checksum, ((checksum & 0xFF) << 8) | checksum >> 8)
            bad += not ok
            name = re.sub(r"[^A-Za-z0-9_.+-]", "_", f"{i:02d}-{kind}-{version}")
            print(f"{kind:12} {len(data):>10} {'ok ' if ok else 'BAD'} "
                  f"{data[:8].hex()} {version}")
            if args.outdir:
                with open(os.path.join(args.outdir, name + ".bin"), "wb") as out:
                    out.write(data)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
