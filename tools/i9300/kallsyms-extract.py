#!/usr/bin/env python3
"""Recover a System.map from the kallsyms tables of a decompressed 32-bit ARM
Linux Image (3.x layout: addresses, num_syms, names, markers, token_table,
token_index).  usage: kallsyms-extract.py Image > System.map"""
import struct
import sys

d = open(sys.argv[1], 'rb').read()


def u16(o):
    return struct.unpack_from('<H', d, o)[0]


def u32(o):
    return struct.unpack_from('<I', d, o)[0]


# kallsyms_token_index: 256 increasing u16 offsets starting at 0
idx_pos = None
for p in range(0, len(d) - 512, 4):
    if u16(p) != 0 or u16(p + 2) == 0:
        continue
    idx = [u16(p + 2 * i) for i in range(256)]
    if all(idx[i] < idx[i + 1] for i in range(255)) and idx[255] < 4096 \
            and all(idx[i + 1] - idx[i] < 32 for i in range(255)):
        # the token table must end right before it
        tlen = idx[255] + 1
        while d[p - (p % 4) - 1] == 0 and False:
            pass
        for t in range(p - tlen - 64, p - tlen + 1):
            if t < 0:
                continue
            if all(d[t + idx[i] - 1] == 0 for i in range(1, 256)) and \
                    d[t + idx[255]:t + idx[255] + 32].find(b'\0') > 0:
                idx_pos, tok_pos = p, t
                break
        if idx_pos:
            break
if not idx_pos:
    sys.exit('token index not found')
idx = [u16(idx_pos + 2 * i) for i in range(256)]
tokens = []
for i in range(256):
    e = d.index(b'\0', tok_pos + idx[i])
    tokens.append(d[tok_pos + idx[i]:e].decode('latin-1'))

# kallsyms_markers: increasing u32 offsets from 0, ending before the tokens
for mk in range(tok_pos - 8, tok_pos - 65536, -4):
    if u32(mk) == 0 and 100 < u32(mk + 4) < 65536 and \
            u32(mk + 4) < u32(mk + 8) < u32(mk + 12):
        break
else:
    sys.exit('markers not found')
nmark = 1
while mk + 4 * nmark < tok_pos and u32(mk + 4 * nmark) > u32(mk + 4 * (nmark - 1)):
    nmark += 1

# kallsyms_num_syms: the names after it end right before the markers
for p in range(mk - 4, max(0, mk - 4 * 1024 * 1024), -4):
    n = u32(p)
    if not (nmark - 1) * 256 < n <= nmark * 256:
        continue
    o, i = p + 4, 0
    while i < n and o < mk:
        o += 1 + d[o]
        i += 1
    if i != n or not mk - 256 <= o <= mk:
        continue
    o = p + 4
    names = []
    for i in range(n):
        ln = d[o]
        names.append(''.join(tokens[c] for c in d[o + 1:o + 1 + ln]))
        o += 1 + ln
    # The addresses end before num_syms, possibly with padding between:
    # line them up so that linux_banner is the "Linux version" string of
    # the Image, which runs at 0xc0008000
    a = p - 4 * n
    banner = d.find(b'Linux version ')
    short = [x[1:] for x in names]
    if banner >= 0 and 'linux_banner' in short:
        want = 0xc0008000 + banner
        b = short.index('linux_banner')
        for pad in range(0, 4096, 4):
            if u32(a - pad + 4 * b) == want:
                a -= pad
                break
        else:
            print('warning: linux_banner not lined up', file=sys.stderr)
    for i in range(n):
        name = names[i]
        print('%08x %s %s' % (u32(a + 4 * i), name[:1] or '?', name[1:]))
    break
else:
    sys.exit('symbol table not found')
