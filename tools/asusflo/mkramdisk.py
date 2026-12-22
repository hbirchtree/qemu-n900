#!/usr/bin/env python3
"""Make the emulator's copy of a stock flo boot ramdisk (Android 4.3/4.4):
  --eth           add DHCP services for eth0 (USB Ethernet on the OTG port);
                  Android starts "dhcpcd_eth0", which flo's init.rc lacks
  --adb-key FILE  start adbd on TCP port --adb-port (default 5555) with
                  FILE (an ADB public key, e.g. ~/.android/adbkey.pub) as
                  /adb_keys, so that this host is authorized at once
  --led-test      blink the notification light once boot completes
usage: mkramdisk.py [options] RAMDISK.gz OUT.gz
The key goes only into OUT; nothing else is written."""
import argparse
import gzip

ETH = b'''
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

LED = b'''
# LED test (emulator): blink the white light as Android's lights HAL does
# for a notification, 500 ms on in 3 s, once boot completes
on property:sys.boot_completed=1
    write /sys/class/leds/white/device/lock 1
    write /sys/class/leds/white/brightness 255
    write /sys/class/leds/white/device/grpfreq 60
    write /sys/class/leds/white/device/grppwm 42
    write /sys/class/leds/white/device/blink 1
    write /sys/class/leds/white/device/lock 0
'''


def entries(d):
    pos = 0
    while True:
        f = [int(d[pos + 6 + 8 * i:pos + 14 + 8 * i], 16) for i in range(13)]
        namesize, filesize = f[11], f[6]
        name_end = pos + 110 + namesize
        name = d[pos + 110:name_end - 1]
        start = (name_end + 3) & ~3
        yield f, name, d[start:start + filesize]
        pos = (start + filesize + 3) & ~3
        if name == b'TRAILER!!!':
            return


def entry(f, name, data):
    f = list(f)
    f[6], f[11] = len(data), len(name) + 1
    e = b'070701' + b''.join(b'%08X' % v for v in f) + name + b'\0'
    e += b'\0' * (-len(e) % 4)
    return e + data + b'\0' * (-len(data) % 4)


def main():
    p = argparse.ArgumentParser()
    p.add_argument('--eth', action='store_true')
    p.add_argument('--adb-key')
    p.add_argument('--adb-port', type=int, default=5555)
    p.add_argument('--led-test', action='store_true')
    p.add_argument('ramdisk')
    p.add_argument('out')
    a = p.parse_args()
    key = open(a.adb_key, 'rb').read() if a.adb_key else None

    out = bytearray()
    for f, name, data in entries(gzip.open(a.ramdisk).read()):
        if name == b'TRAILER!!!' and key:
            # /adb_keys: readable by adbd once it runs as the shell user
            out += entry([0x7f000001, 0o100644, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0,
                          0], b'adb_keys', key)
        if name == b'init.flo.rc':
            if a.eth:
                data += ETH
            if a.led_test:
                data += LED
        if name == b'default.prop' and key:
            # adbd on TCP: "mtp,adb" makes init.flo.usb.rc start it, and
            # service.adb.tcp.port makes it listen on TCP instead of USB
            lines = [l for l in data.split(b'\n')
                     if not l.startswith(b'persist.sys.usb.config=')]
            data = b'\n'.join(lines).rstrip(b'\n') + (
                b'\npersist.sys.usb.config=mtp,adb\n'
                b'service.adb.tcp.port=%d\n' % a.adb_port)
        out += entry(f, name, data)
    with gzip.open(a.out, 'wb') as g:
        g.write(out)


main()
