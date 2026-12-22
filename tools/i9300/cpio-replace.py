#!/usr/bin/env python3
# cpio-replace.py IN.cpio.gz OUT.cpio.gz NAME=HOSTFILE...  (newc archives)
import gzip, sys
src = gzip.open(sys.argv[1]).read()
repl = {}
for a in sys.argv[3:]:
    n, f = a.split('=', 1)
    repl[n] = open(f, 'rb').read()
out = bytearray()
off = 0
pad = lambda n: (4 - n % 4) % 4
while True:
    hdr = src[off:off + 110]
    assert hdr[:6] == b'070701', hdr[:6]
    f = [int(hdr[6 + 8 * i:14 + 8 * i], 16) for i in range(13)]
    namesize, filesize = f[11], f[6]
    name = src[off + 110:off + 110 + namesize - 1].decode()
    doff = off + 110 + namesize
    doff += pad(110 + namesize)
    data = src[doff:doff + filesize]
    nxt = doff + filesize + pad(filesize)
    if name in repl:
        data = repl.pop(name)
        f[6] = len(data)
        print('replaced', name)
    h = b'070701' + b''.join(b'%08X' % v for v in f)
    out += h + name.encode() + b'\0'
    out += b'\0' * pad(110 + namesize)
    out += data + b'\0' * pad(len(data))
    off = nxt
    if name == 'TRAILER!!!':
        break
assert not repl, repl
gzip.open(sys.argv[2], 'wb').write(bytes(out))
