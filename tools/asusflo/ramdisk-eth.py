#!/usr/bin/env python3
"""Add DHCP services for eth0 (a USB Ethernet adapter on the OTG port) to
the init.flo.rc of a stock flo ramdisk.  Android 4.3's ConnectivityService
brings up eth0 but starts "dhcpcd_eth0", which flo's init.rc lacks.
usage: ramdisk-eth.py RAMDISK.gz OUT.gz"""
import gzip
import sys

ADD = b'''
# USB Ethernet on the OTG port (added for the emulator)
service dhcpcd_eth0 /system/bin/dhcpcd -ABKL
    class main
    disabled
    oneshot

service iprenew_eth0 /system/bin/dhcpcd -n
    class main
    disabled
    oneshot
'''

d = gzip.open(sys.argv[1]).read()
out = bytearray()
pos = 0
while True:
    hdr = d[pos:pos + 110]
    assert hdr[:6] == b'070701', 'not a newc cpio'
    f = [int(hdr[6 + 8 * i:14 + 8 * i], 16) for i in range(13)]
    namesize, filesize = f[11], f[6]
    name_end = pos + 110 + namesize
    name = d[pos + 110:name_end - 1]
    data_start = (name_end + 3) & ~3
    data = d[data_start:data_start + filesize]
    pos = (data_start + filesize + 3) & ~3
    if name == b'init.flo.rc':
        data = data + ADD
        f[6] = len(data)
    entry = b'070701' + b''.join(b'%08X' % v for v in f) + name + b'\0'
    entry += b'\0' * (-len(entry) % 4)
    entry += data + b'\0' * (-len(data) % 4)
    out += entry
    if name == b'TRAILER!!!':
        break
with gzip.open(sys.argv[2], 'wb') as g:
    g.write(out)
