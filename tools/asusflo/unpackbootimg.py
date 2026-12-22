#!/usr/bin/env python3
"""Unpack an Android boot image (header v0).  usage: unpackbootimg.py boot.img outdir"""
import os, struct, sys
d = open(sys.argv[1], 'rb').read()
out = sys.argv[2]
os.makedirs(out, exist_ok=True)
assert d[:8] == b'ANDROID!'
(ksz, kaddr, rsz, raddr, ssz, saddr, tags, page, hv, osv) = struct.unpack('<10I', d[8:48])
name = d[48:64].rstrip(b'\0').decode()
cmdline = d[64:576].rstrip(b'\0').decode()
def pages(n): return (n + page - 1) // page
off = page
open(os.path.join(out, 'kernel'), 'wb').write(d[off:off + ksz]); off += pages(ksz) * page
open(os.path.join(out, 'ramdisk'), 'wb').write(d[off:off + rsz]); off += pages(rsz) * page
if ssz:
    open(os.path.join(out, 'second'), 'wb').write(d[off:off + ssz])
info = dict(kernel_size=ksz, kernel_addr=hex(kaddr), ramdisk_size=rsz, ramdisk_addr=hex(raddr),
            second_size=ssz, tags_addr=hex(tags), page_size=page, name=name, cmdline=cmdline)
for k, v in info.items():
    print('%s=%s' % (k, v))
open(os.path.join(out, 'info.txt'), 'w').write(''.join('%s=%s\n' % kv for kv in info.items()))
